import hashlib
import json
import socket
import sqlite3
import tempfile
import threading
import time
import unittest
import urllib.error
import urllib.request
from pathlib import Path
from unittest import mock

import numpy as np
from PIL import Image
import uvicorn

from ai_service.engine import (
    BgeReranker,
    ChineseClipEncoder,
    DinoEncoder,
    PotionEncoder,
    Sidecar,
    VectorIndex,
    resolve_device,
    resolve_weight_file,
    source_revision,
    unit_matrix,
)
from ai_service.test_engine import FakeEncoder


class EncoderContractTests(unittest.TestCase):
    def test_resolve_device_honors_explicit_and_auto(self):
        self.assertEqual(resolve_device("cpu"), "cpu")
        with mock.patch("torch.cuda.is_available", return_value=False):
            self.assertEqual(resolve_device("auto"), "cpu")
        with mock.patch("torch.cuda.is_available", return_value=True):
            self.assertEqual(resolve_device("auto"), "cuda")
            self.assertEqual(resolve_device("cpu"), "cpu")

    def test_resolve_weight_file_accepts_bin_or_safetensors(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            with self.assertRaises(FileNotFoundError):
                resolve_weight_file(d)
            bin_file = d / "pytorch_model.bin"
            bin_file.write_bytes(b"bin")
            self.assertEqual(resolve_weight_file(d), bin_file)
            sf_file = d / "model.safetensors"
            sf_file.write_bytes(b"sf")
            self.assertEqual(resolve_weight_file(d), sf_file)

    def test_encoder_profiles_and_lazy_state(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dino_dir = root / "dino"
            proj_dir = root / "proj"
            clip_dir = root / "clip"
            potion_dir = root / "potion"
            bge_dir = root / "bge"
            for d in (dino_dir, proj_dir, clip_dir, potion_dir, bge_dir):
                d.mkdir()
            (dino_dir / "model.safetensors").write_bytes(b"d")
            (dino_dir / "config.json").write_text("{}")
            np.save(proj_dir / "image-projection-weight.npy", np.eye(384, dtype=np.float32))
            np.save(proj_dir / "image-projection-bias.npy", np.zeros(384, dtype=np.float32))
            (clip_dir / "pytorch_model.bin").write_bytes(b"c")
            (clip_dir / "config.json").write_text("{}")
            (clip_dir / "vocab.txt").write_text("mountain\n")
            (potion_dir / "model.safetensors").write_bytes(b"p")
            (potion_dir / "config.json").write_text("{}")
            (potion_dir / "tokenizer.json").write_text("{}")
            (bge_dir / "model.safetensors").write_bytes(b"b")
            (bge_dir / "config.json").write_text("{}")

            dino = DinoEncoder(dino_dir, proj_dir, device="cpu")
            clip = ChineseClipEncoder(clip_dir, device="cpu")
            potion = PotionEncoder(potion_dir)
            bge = BgeReranker(bge_dir, device="cpu", idle_unload_sec=0.01)

            self.assertEqual((dino.slot, dino.dimension), ("dino", 384))
            self.assertEqual((clip.slot, clip.dimension), ("clip", 512))
            self.assertEqual((potion.slot, potion.dimension), ("potion", 128))
            self.assertEqual(bge.slot, "bge")
            self.assertFalse(dino.is_loaded)
            self.assertFalse(clip.is_loaded)
            self.assertFalse(potion.is_loaded)
            self.assertFalse(bge.is_loaded)
            self.assertEqual(len(clip.profile), 64)
            self.assertEqual(len(potion.profile), 64)
            self.assertNotEqual(dino.profile, clip.profile)

            bge._model = object()
            bge._tokenizer = object()
            bge._last_used = time.monotonic() - 1.0
            self.assertTrue(bge.maybe_unload_idle())
            self.assertFalse(bge.is_loaded)

    def test_unit_matrix(self):
        mat = unit_matrix([[3.0, 4.0], [1.0, 0.0]], dim=2)
        self.assertEqual(mat.shape, (2, 2))
        self.assertEqual(mat.dtype, np.dtype("<f4"))
        self.assertTrue(mat.flags.c_contiguous)
        np.testing.assert_allclose(mat[0], [0.6, 0.8], rtol=1e-5)
        np.testing.assert_allclose(mat[1], [1.0, 0.0], rtol=1e-5)

        single = unit_matrix([0.0, 5.0], dim=2)
        self.assertEqual(single.shape, (1, 2))
        np.testing.assert_allclose(single[0], [0.0, 1.0], rtol=1e-5)

        with self.assertRaises(ValueError):
            unit_matrix([0.0, 0.0], dim=2)
        with self.assertRaises(ValueError):
            unit_matrix([[1.0, 2.0, 3.0]], dim=2)
        with self.assertRaises(ValueError):
            unit_matrix([[float("nan"), 1.0]], dim=2)

    def test_resolve_device_invalid_raises(self):
        with self.assertRaises(ValueError):
            resolve_device("tpu")

    def test_chinese_clip_encode_text_avoids_get_text_features(self):
        clip = ChineseClipEncoder.__new__(ChineseClipEncoder)
        clip.device = "cpu"
        clip.dimension = 512
        clip._encode_lock = threading.Lock()

        mock_proc = mock.MagicMock()
        mock_model = mock.MagicMock()
        mock_model.get_text_features.side_effect = RuntimeError("must not call get_text_features")

        import torch
        dummy_tensor = torch.zeros((1, 10), dtype=torch.long)
        mock_proc.return_value = {"input_ids": dummy_tensor}

        text_out = mock.MagicMock()
        text_out.last_hidden_state = torch.ones((1, 10, 512), dtype=torch.float32)
        mock_model.text_model.return_value = text_out
        mock_model.text_projection.return_value = torch.ones((1, 512), dtype=torch.float32)

        clip._processor = mock_proc
        clip._model = mock_model

        vec = clip.encode_text("mountain")
        self.assertEqual(vec.shape, (512,))
        np.testing.assert_allclose(np.linalg.norm(vec), 1.0, rtol=1e-5)
        mock_model.get_text_features.assert_not_called()
        mock_model.text_model.assert_called_once()
        mock_model.text_projection.assert_called_once()

    def test_chinese_clip_encode_text_empty_raises(self):
        clip = ChineseClipEncoder.__new__(ChineseClipEncoder)
        with self.assertRaises(ValueError):
            clip.encode_text("   ")

    def test_empty_batches(self):
        dino = DinoEncoder.__new__(DinoEncoder)
        dino.dimension = 384
        res_dino = dino.encode_pil_batch([])
        self.assertEqual(res_dino.shape, (0, 384))
        self.assertEqual(res_dino.dtype, np.dtype("<f4"))

        clip = ChineseClipEncoder.__new__(ChineseClipEncoder)
        clip.dimension = 512
        res_clip = clip.encode_pil_batch([])
        self.assertEqual(res_clip.shape, (0, 512))
        self.assertEqual(res_clip.dtype, np.dtype("<f4"))

        potion = PotionEncoder.__new__(PotionEncoder)
        potion.dimension = 128
        res_potion = potion.encode_texts([])
        self.assertEqual(res_potion.shape, (0, 128))
        self.assertEqual(res_potion.dtype, np.dtype("<f4"))

        bge = BgeReranker.__new__(BgeReranker)
        self.assertEqual(bge.rerank("q", []), [])

    def test_bge_reranker_maybe_unload_idle_conditions(self):
        bge = BgeReranker.__new__(BgeReranker)
        bge.device = "cuda"
        self.assertFalse(bge.maybe_unload_idle())

        bge.device = "cpu"
        bge._lock = threading.Lock()
        bge._model = None
        self.assertFalse(bge.maybe_unload_idle())

        bge._model = object()
        bge._tokenizer = object()
        bge.idle_unload_sec = 300.0
        bge._last_used = time.monotonic()
        self.assertFalse(bge.maybe_unload_idle())
        # With explicit idle_seconds parameter override
        self.assertTrue(bge.maybe_unload_idle(idle_seconds=-1.0))
        self.assertFalse(bge.is_loaded)

    def test_dino_encode_pil_batch_handles_non_rgb(self):
        dino = DinoEncoder.__new__(DinoEncoder)
        dino.dimension = 384
        dino.device = "cpu"
        dino._encode_lock = threading.Lock()
        dino._ensure_loaded = lambda: None

        mock_model = mock.MagicMock()
        mock_output = mock.MagicMock()
        import torch
        mock_output.pooler_output = torch.ones((2, 384), dtype=torch.float32)
        mock_model.return_value = mock_output
        dino._model = mock_model
        dino._weight = torch.eye(384, dtype=torch.float32)
        dino._bias = torch.zeros(384, dtype=torch.float32)

        rgba_img = Image.new("RGBA", (100, 100), (255, 0, 0, 128))
        l_img = Image.new("L", (100, 100), 128)

        vecs = dino.encode_pil_batch([rgba_img, l_img])
        self.assertEqual(vecs.shape, (2, 384))
        call_kwargs = mock_model.call_args[1]
        self.assertEqual(call_kwargs["pixel_values"].shape, (2, 3, 224, 224))

    def test_bge_reranker_extreme_negative_logits_no_overflow(self):
        bge = BgeReranker.__new__(BgeReranker)
        bge.device = "cpu"
        bge._lock = threading.Lock()
        bge._ensure_loaded = lambda: None

        mock_tokenizer = mock.MagicMock()
        import torch
        mock_tokenizer.return_value = {"input_ids": torch.zeros((2, 10), dtype=torch.long)}
        mock_model = mock.MagicMock()
        mock_out = mock.MagicMock()
        mock_out.logits = torch.tensor([-1000.0, 10.0])
        mock_model.return_value = mock_out

        bge._tokenizer = mock_tokenizer
        bge._model = mock_model

        scores = bge.rerank("query", ["doc1", "doc2"])
        self.assertEqual(len(scores), 2)
        self.assertAlmostEqual(scores[0], 0.0, places=5)
        self.assertGreater(scores[1], 0.99)


class FakeClipEncoder:
    slot = "clip"
    dimension = 4
    profile = "fake-clip-v1"
    is_loaded = True

    def __init__(self):
        self.encoded_calls = 0

    def encode_pil_batch(self, images):
        self.encoded_calls += len(images)
        out = []
        for img in images:
            r, g, b = img.getpixel((0, 0))[:3]
            out.append([float(r), float(g), float(b), 1.0])
        return np.asarray([v / np.linalg.norm(v) for v in out], dtype="<f4")

    def encode_text(self, text: str):
        if "mountain" in text.lower() or "山" in text:
            v = np.array([10.0, 2.0, 1.0, 1.0], dtype=np.float32)
        elif "absent" in text.lower() or "食物" in text:
            v = np.array([1.0, 1.0, 1.0, 0.2], dtype=np.float32)
        else:
            v = np.array([0.0, 10.0, 0.0, 1.0], dtype=np.float32)
        return np.ascontiguousarray(v / np.linalg.norm(v), dtype="<f4")


class FakePotionEncoder:
    slot = "potion"
    dimension = 4
    profile = "fake-potion-v1"
    is_loaded = True

    def encode_texts(self, texts: list[str]):
        out = []
        for t in texts:
            if "mountain" in t.lower() or "山" in t:
                v = [1.0, 0.0, 0.0, 0.0]
            else:
                v = [0.0, 1.0, 0.0, 0.0]
            arr = np.asarray(v, dtype=np.float32)
            out.append(arr / np.linalg.norm(arr))
        return np.ascontiguousarray(np.stack(out), dtype="<f4")


class FakeBgeReranker:
    slot = "bge"
    device = "cpu"
    is_loaded = True

    def rerank(self, query: str, docs: list[str], max_pairs: int = 40):
        return [0.92 if ("mountain" in d.lower() or "山" in d) else 0.12 for d in docs[:max_pairs]]

    def maybe_unload_idle(self):
        return False


class VectorIndexTests(unittest.TestCase):
    def test_vector_index_lifecycle_and_search(self):
        idx = VectorIndex(dim=4)
        self.assertEqual(idx.ntotal, 0)
        self.assertIsNone(idx.reconstruct(1))

        # load_rows
        vec1 = np.array([1.0, 0.0, 0.0, 0.0], dtype="<f4")
        vec2 = np.array([0.0, 1.0, 0.0, 0.0], dtype="<f4")
        count = idx.load_rows([(1, vec1.tobytes()), (2, vec2.tobytes())])
        self.assertEqual(count, 2)
        self.assertEqual(idx.ntotal, 2)

        rec = idx.reconstruct(1)
        self.assertIsNotNone(rec)
        np.testing.assert_allclose(rec, vec1)

        # search without filter
        hits = idx.search(vec1, top_k=2)
        self.assertEqual(len(hits), 2)
        self.assertEqual(hits[0][0], 1)
        self.assertAlmostEqual(hits[0][1], 1.0, places=5)

        # search with allowed_ids
        hits_filtered = idx.search(vec1, top_k=2, allowed_ids=[2])
        self.assertEqual(len(hits_filtered), 1)
        self.assertEqual(hits_filtered[0][0], 2)

        # upsert_batch (updates id 1, adds id 3)
        vec3 = np.array([0.0, 0.0, 1.0, 0.0], dtype="<f4")
        idx.upsert_batch([1, 3], np.stack([vec2, vec3]))
        self.assertEqual(idx.ntotal, 3)
        np.testing.assert_allclose(idx.reconstruct(1), vec2)

        # sample_scores
        scores = idx.sample_scores(vec2, sample_size=10)
        self.assertEqual(len(scores), 3)

        # remove_ids
        idx.remove_ids([1, 3])
        self.assertEqual(idx.ntotal, 1)
        self.assertIsNone(idx.reconstruct(1))
        self.assertIsNotNone(idx.reconstruct(2))


class SidecarV2Tests(unittest.TestCase):
    def _make_rgb(self, path: Path, rgb: tuple[int, int, int]):
        img = Image.new("RGB", (32, 32), rgb)
        img.save(path, format="JPEG")

    def test_v1_upgrade_and_dual_stamp_isolation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            db_path = root / "index.db"
            img_path = root / "p1.jpg"
            self._make_rgb(img_path, (200, 20, 10))

            # Build legacy v1 schema manually
            con = sqlite3.connect(str(db_path))
            con.executescript("""
                CREATE TABLE identity (key TEXT PRIMARY KEY, value TEXT NOT NULL);
                CREATE TABLE jobs (item_id INTEGER PRIMARY KEY, path TEXT NOT NULL,
                    revision TEXT NOT NULL, profile TEXT NOT NULL, state TEXT NOT NULL,
                    error TEXT NOT NULL DEFAULT '', job_token TEXT NOT NULL, source_stamp TEXT);
                CREATE TABLE vectors (item_id INTEGER PRIMARY KEY, revision TEXT NOT NULL,
                    profile TEXT NOT NULL, value BLOB NOT NULL);
                INSERT INTO identity VALUES ('catalog', 'cat-v1'), ('paused', '0');
                INSERT INTO jobs VALUES (5, 'X:\\placeholder.jpg', 'rev1', 'test-v1', 'done', '', 'tok', '1:1');
                INSERT INTO vectors VALUES (5, 'rev1', 'test-v1', X'0000803F0000000000000000');
            """)
            con.close()

            clip = FakeClipEncoder()
            potion = FakePotionEncoder()
            sidecar = Sidecar(db_path, "cat-v1", FakeEncoder(), clip_encoder=clip, potion_encoder=potion)
            try:
                hits = sidecar.search_item(5, 1)
                self.assertEqual(hits[0]["item_id"], 5)
                row = sidecar.db.execute("SELECT slot FROM jobs WHERE item_id=5").fetchone()
                self.assertEqual(row[0], "dino")

                # Enqueue item 10 with both visual + metadata
                res = sidecar.enqueue_batch([{
                    "item_id": 10, "path": str(img_path), "revision": "r1", "meta_text": "holiday portrait"
                }])
                self.assertTrue(res[0]["accepted"])
                while sidecar.process_batch() > 0:
                    pass
                prev_clip_calls = clip.encoded_calls
                self.assertEqual(prev_clip_calls, 1)

                # Metadata edit ONLY -> must update meta_docs/potion without touching clip or dino!
                sidecar.enqueue_batch([{
                    "item_id": 10, "path": str(img_path), "revision": "r1", "meta_text": "alpine mountain peak"
                }])
                while sidecar.process_batch() > 0:
                    pass
                self.assertEqual(clip.encoded_calls, prev_clip_calls)
                self.assertIn("alpine mountain peak", sidecar.db.execute(
                    "SELECT meta_text FROM meta_docs WHERE item_id=10").fetchone()[0])
            finally:
                sidecar.close()

    def test_legacy_3folder_migration_rescues_deduped_dino(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            legacy_root = root / "ai"
            f_old = legacy_root / "mimage-old"
            f_new = legacy_root / "mimage-new"
            f_old.mkdir(parents=True)
            f_new.mkdir(parents=True)

            vec_old = np.array([0.0, 1.0, 0.0], dtype="<f4").tobytes()
            vec_new = np.array([1.0, 0.0, 0.0], dtype="<f4").tobytes()
            for idx, (folder, item_id, vec) in enumerate(((f_old, 1, vec_old), (f_old, 2, vec_old), (f_new, 1, vec_new))):
                con = sqlite3.connect(str(folder / "index.db"))
                con.executescript("""
                    CREATE TABLE IF NOT EXISTS identity (key TEXT PRIMARY KEY, value TEXT NOT NULL);
                    CREATE TABLE IF NOT EXISTS jobs (item_id INTEGER PRIMARY KEY, path TEXT NOT NULL,
                        revision TEXT NOT NULL, profile TEXT NOT NULL, state TEXT NOT NULL,
                        error TEXT NOT NULL DEFAULT '', job_token TEXT NOT NULL, source_stamp TEXT);
                    CREATE TABLE IF NOT EXISTS vectors (item_id INTEGER PRIMARY KEY, revision TEXT NOT NULL,
                        profile TEXT NOT NULL, value BLOB NOT NULL);
                """)
                con.execute("INSERT OR REPLACE INTO jobs VALUES (?, ?, 'r', 'test-v1', 'done', '', 't', '1:1')",
                            (item_id, str(root / f"{item_id}.jpg")))
                con.execute("INSERT OR REPLACE INTO vectors VALUES (?, 'r', 'test-v1', ?)", (item_id, vec))
                con.commit()
                con.close()

            target = Sidecar(root / "target" / "index.db", "cat-merged", FakeEncoder(), legacy_ai_root=legacy_root)
            try:
                # Item 1 should come from newest DB (`vec_new` = [1,0,0]), item 2 from older DB (`vec_old`)
                res = target.search_item(1, 2)
                self.assertEqual([h["item_id"] for h in res], [1, 2])
                self.assertAlmostEqual(res[0]["score"], 1.0, places=5)
                self.assertAlmostEqual(res[1]["score"], 0.0, places=5)
            finally:
                target.close()

    def test_search_text_relevance_gating_and_allowed_ids_and_delete_batch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p_mtn = root / "mtn.jpg"
            p_bg = root / "bg.jpg"
            self._make_rgb(p_mtn, (250, 50, 25))
            self._make_rgb(p_bg, (10, 220, 10))
            sidecar = Sidecar(
                root / "index.db", "cat-search", FakeEncoder(),
                clip_encoder=FakeClipEncoder(), potion_encoder=FakePotionEncoder(),
                bge_reranker=FakeBgeReranker(),
            )
            try:
                sidecar.enqueue_batch([
                    {"item_id": 1, "path": str(p_mtn), "revision": "1", "meta_text": "mountain sunset"},
                    {"item_id": 2, "path": str(p_bg), "revision": "1", "meta_text": "green forest"},
                ])
                while sidecar.process_batch() > 0:
                    pass
                ok_res = sidecar.search_text("mountain", top_k=10, mode="hybrid")
                self.assertEqual(ok_res["hits"][0]["item_id"], 1)
                self.assertGreater(ok_res["hits"][0]["score"], 0.0)

                restricted = sidecar.search_text("mountain", top_k=10, mode="hybrid", allowed_ids=[2])
                self.assertEqual([h["item_id"] for h in restricted["hits"] if h["item_id"] != 2], [])

                self.assertEqual(sidecar.delete_batch([1]), 1)
                after_del = sidecar.search_text("mountain", top_k=10, mode="hybrid")
                self.assertTrue(all(h["item_id"] != 1 for h in after_del["hits"]))
            finally:
                sidecar.close()

    def test_search_text_empty_and_whitespace_guards(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            clip = mock.MagicMock()
            clip.profile = "mock-clip-profile"
            clip.dimension = 4
            clip.slot = "clip"
            sidecar = Sidecar(
                root / "index.db", "cat-empty-guard", FakeEncoder(),
                clip_encoder=clip, potion_encoder=FakePotionEncoder(),
            )
            try:
                # Add a dummy vector so clip_idx.ntotal > 0
                dummy_v = np.array([1.0, 0.0, 0.0, 0.0], dtype="<f4")
                sidecar._indexes["clip"].load_rows([(1, dummy_v.tobytes())])
                for q in ("", "   ", "\t\n"):
                    res = sidecar.search_text(q)
                    self.assertEqual(res, {"hits": [], "clip_count": 0, "meta_count": 0, "reranked": False})
                clip.encode_text.assert_not_called()
            finally:
                sidecar.close()

    def test_clearing_meta_text_cleans_meta_vectors_and_faiss(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p_img = root / "p.jpg"
            self._make_rgb(p_img, (100, 100, 100))
            sidecar = Sidecar(
                root / "index.db", "cat-clear-meta", FakeEncoder(),
                clip_encoder=FakeClipEncoder(), potion_encoder=FakePotionEncoder(),
            )
            try:
                # 1. Enqueue item 1 with metadata
                sidecar.enqueue_batch([{"item_id": 1, "path": str(p_img), "revision": "1", "meta_text": "mountain summit"}])
                while sidecar.process_batch() > 0:
                    pass
                row = sidecar.db.execute("SELECT item_id FROM meta_vectors WHERE item_id=1").fetchone()
                self.assertIsNotNone(row)
                self.assertIsNotNone(sidecar._indexes["potion"].reconstruct(1))

                # 2. Enqueue item 1 with empty meta_text
                sidecar.enqueue_batch([{"item_id": 1, "path": str(p_img), "revision": "1", "meta_text": ""}])
                row_cleared = sidecar.db.execute("SELECT item_id FROM meta_vectors WHERE item_id=1").fetchone()
                self.assertIsNone(row_cleared, "meta_vectors row should be deleted when meta_text is cleared")
                self.assertIsNone(sidecar._indexes["potion"].reconstruct(1), "FAISS potion index entry should be removed")
            finally:
                sidecar.close()

    def test_meta_tensor_failed_jobs_recover_to_pending_on_startup(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p_img = root / "p.jpg"
            self._make_rgb(p_img, (100, 100, 100))
            sidecar = Sidecar(
                root / "index.db", "cat-meta-recover", FakeEncoder(),
                clip_encoder=FakeClipEncoder(), potion_encoder=FakePotionEncoder(),
            )
            try:
                sidecar.enqueue_batch([
                    {"item_id": 1, "path": str(p_img), "revision": "1"},
                    {"item_id": 2, "path": str(p_img), "revision": "1"},
                ])
                with sidecar.lock, sidecar.db:
                    sidecar.db.execute(
                        "UPDATE jobs SET state='failed', error=? WHERE item_id=1 AND slot='clip'",
                        ("NotImplementedError: Cannot copy out of meta tensor; no data!",),
                    )
                    sidecar.db.execute(
                        "UPDATE jobs SET state='failed', error=? WHERE item_id=2 AND slot='clip'",
                        ("OSError: corrupt file",),
                    )
            finally:
                sidecar.close()

            reopened = Sidecar(
                root / "index.db", "cat-meta-recover", FakeEncoder(),
                clip_encoder=FakeClipEncoder(), potion_encoder=FakePotionEncoder(),
            )
            try:
                rows = dict(
                    reopened.db.execute(
                        "SELECT item_id, state || '|' || error FROM jobs WHERE slot='clip' ORDER BY item_id"
                    ).fetchall()
                )
                self.assertEqual(rows[1], "pending|")
                self.assertEqual(rows[2], "failed|OSError: corrupt file")
            finally:
                reopened.close()

    def test_concurrent_delete_or_update_during_encode_texts_does_not_resurrect(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p_img = root / "p.jpg"
            self._make_rgb(p_img, (100, 100, 100))

            class HookedPotionEncoder(FakePotionEncoder):
                def __init__(self, sidecar_ref):
                    super().__init__()
                    self.sidecar_ref = sidecar_ref
                    self.hook_called = False

                def encode_texts(self, texts):
                    if not self.hook_called and self.sidecar_ref[0] is not None:
                        self.hook_called = True
                        s = self.sidecar_ref[0]
                        s.delete(1)
                        s.enqueue_batch([{"item_id": 2, "path": str(p_img), "revision": "1", "meta_text": "updated text"}])
                    return super().encode_texts(texts)

            sidecar_ref = [None]
            potion = HookedPotionEncoder(sidecar_ref)
            sidecar = Sidecar(
                root / "index.db", "cat-race", FakeEncoder(),
                potion_encoder=potion,
            )
            sidecar_ref[0] = sidecar
            try:
                sidecar.enqueue_batch([
                    {"item_id": 1, "path": str(p_img), "revision": "1", "meta_text": "mountain view"},
                    {"item_id": 2, "path": str(p_img), "revision": "1", "meta_text": "initial text"},
                ])
                sidecar._process_metadata_batch()

                self.assertIsNone(sidecar.db.execute("SELECT item_id FROM meta_vectors WHERE item_id=1").fetchone())
                self.assertIsNone(sidecar._indexes["potion"].reconstruct(1))

                mv_row = sidecar.db.execute("SELECT meta_hash FROM meta_vectors WHERE item_id=2").fetchone()
                initial_hash = hashlib.sha256("initial text".encode("utf-8")).hexdigest()
                if mv_row is not None:
                    self.assertNotEqual(mv_row[0], initial_hash)
            finally:
                sidecar.close()

    def test_non_encode_pil_batch_primary_does_not_strand_siblings_in_running(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # Primary visual slot is clip (priority 0), and lacks encode_pil_batch
            class NonBatchClip:
                slot = "clip"
                dimension = 4
                profile = "non-batch-clip-v1"
                def encode(self, path):
                    return np.array([1.0, 0.0, 0.0, 0.0], dtype=np.float32)

            class SecondaryDino:
                slot = "dino"
                dimension = 3
                profile = "sec-dino-v1"
                def encode(self, path):
                    return np.array([0.0, 1.0, 0.0], dtype=np.float32)

            sidecar = Sidecar(
                root / "index.db", "cat-non-batch", SecondaryDino(),
                clip_encoder=NonBatchClip(),
            )
            try:
                img_path = root / "img.jpg"
                self._make_rgb(img_path, (50, 50, 50))
                sidecar.enqueue_batch([{"item_id": 1, "path": str(img_path), "revision": "1"}])

                # Process first batch: primary slot (clip) is processed
                sidecar.process_batch()

                clip_state = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='clip'").fetchone()[0]
                self.assertEqual(clip_state, "done")

                # Secondary slot (dino) MUST NOT be stranded in 'running'! It should be 'pending' (or 'done' if processed)
                dino_state = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='dino'").fetchone()[0]
                self.assertNotEqual(dino_state, "running", "Sibling job must not be stranded in 'running'")
                self.assertIn(dino_state, ("pending", "done"))
            finally:
                sidecar.close()

    def test_thumbnail_path_substitution_preserves_done_jobs_and_vectors(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            photo_path = root / "photo.jpg"
            thumb_path = root / "thumb_abcd.jpg"
            self._make_rgb(photo_path, (120, 150, 180))
            self._make_rgb(thumb_path, (120, 150, 180))

            clip = FakeClipEncoder()
            class FakeDino(FakeEncoder):
                slot = "dino"
                dimension = 4
                profile = "fake-dino-v1"
                def encode_pil_batch(self, images):
                    out = []
                    for img in images:
                        r, g, b = img.getpixel((0, 0))[:3]
                        out.append([float(r), float(g), float(b), 1.0])
                    return np.asarray([v / np.linalg.norm(v) for v in out], dtype="<f4")

            dino = FakeDino()
            sidecar = Sidecar(
                root / "index.db", "cat-thumb-test", dino,
                clip_encoder=clip,
            )
            try:
                # 1. Index photo.jpg with revision="2026:100:1"
                sidecar.enqueue_batch([{
                    "item_id": 1,
                    "path": str(photo_path),
                    "revision": "2026:100:1",
                }])
                while sidecar.process_batch() > 0:
                    pass

                # Verify both jobs are 'done' and vectors exist
                clip_state = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='clip'").fetchone()[0]
                dino_state = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='dino'").fetchone()[0]
                self.assertEqual(clip_state, "done")
                self.assertEqual(dino_state, "done")
                self.assertEqual(len(sidecar.db.execute("SELECT slot FROM vectors WHERE item_id=1").fetchall()), 2)
                self.assertIsNotNone(sidecar._indexes["clip"].reconstruct(1))
                self.assertIsNotNone(sidecar._indexes["dino"].reconstruct(1))

                # 2. Upsert thumbnail path with the SAME revision="2026:100:1"
                sidecar.enqueue_batch([{
                    "item_id": 1,
                    "path": str(thumb_path),
                    "revision": "2026:100:1",
                }])

                # Both clip and dino jobs must stay 'done'
                clip_state2 = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='clip'").fetchone()[0]
                dino_state2 = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='dino'").fetchone()[0]
                self.assertEqual(clip_state2, "done")
                self.assertEqual(dino_state2, "done")

                # Vectors must remain intact and process_batch() == 0
                self.assertEqual(len(sidecar.db.execute("SELECT slot FROM vectors WHERE item_id=1").fetchall()), 2)
                self.assertIsNotNone(sidecar._indexes["clip"].reconstruct(1))
                self.assertIsNotNone(sidecar._indexes["dino"].reconstruct(1))
                self.assertEqual(sidecar.process_batch(), 0)

                # 3. Modify bytes at the SAME photo.jpg path
                time.sleep(0.01)
                self._make_rgb(photo_path, (255, 0, 0))

                # Upserting photo.jpg again must re-queue 'pending'
                sidecar.enqueue_batch([{
                    "item_id": 1,
                    "path": str(photo_path),
                    "revision": "2026:100:1",
                }])

                clip_state3 = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='clip'").fetchone()[0]
                dino_state3 = sidecar.db.execute("SELECT state FROM jobs WHERE item_id=1 AND slot='dino'").fetchone()[0]
                self.assertEqual(clip_state3, "pending")
                self.assertEqual(dino_state3, "pending")
            finally:
                sidecar.close()



from ai_service.server import make_app


class MultimodalHttpTests(unittest.TestCase):
    def test_search_text_batch_upsert_delete_and_status(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p1 = root / "mountain.jpg"
            p2 = root / "forest.jpg"
            Image.new("RGB", (24, 24), (240, 40, 20)).save(p1, format="JPEG")
            Image.new("RGB", (24, 24), (20, 240, 20)).save(p2, format="JPEG")
            token = "t" * 40
            sidecar = Sidecar(
                root / "index.db",
                "http-multi",
                FakeEncoder(),
                clip_encoder=FakeClipEncoder(),
                potion_encoder=FakePotionEncoder(),
                bge_reranker=FakeBgeReranker(),
            )
            sock = socket.socket()
            sock.bind(("127.0.0.1", 0))
            sock.listen(128)
            port = sock.getsockname()[1]
            try:
                server = uvicorn.Server(uvicorn.Config(make_app(sidecar, token, device_requested="auto"), log_level="error"))
                thread = threading.Thread(target=lambda: server.run(sockets=[sock]))
                thread.start()
                try:
                    for _ in range(100):
                        if server.started:
                            break
                        time.sleep(0.05)
                    self.assertTrue(server.started)
                    url = f"http://127.0.0.1:{port}"

                    def call(path, body=None, auth=token, fingerprint=None):
                        headers = {"Content-Type": "application/json"}
                        if auth:
                            headers["Authorization"] = "Bearer " + auth
                        if fingerprint:
                            headers["X-MImage-Catalog-Fingerprint"] = fingerprint
                        req = urllib.request.Request(
                            url + path,
                            data=None if body is None else json.dumps(body).encode(),
                            headers=headers,
                        )
                        with urllib.request.urlopen(req, timeout=5) as r:
                            return json.load(r)

                    # Auth & fingerprint tests
                    with self.assertRaises(urllib.error.HTTPError) as err:
                        call("/search/text", {"query": "山"}, auth="wrong" * 8)
                    self.assertEqual(err.exception.code, 401)

                    with self.assertRaises(urllib.error.HTTPError) as err:
                        call("/search/text", {"query": "山"}, fingerprint="0" * 64)
                    self.assertEqual(err.exception.code, 409)

                    # Validation test (invalid mode)
                    with self.assertRaises(urllib.error.HTTPError) as err:
                        call("/search/text", {"query": "山", "mode": "unsupported_mode"})
                    self.assertEqual(err.exception.code, 422)

                    res = call(
                        "/items/batch-upsert",
                        {
                            "items": [
                                {"item_id": 11, "path": str(p1), "revision": "1", "meta_text": "mountain dawn"},
                                {"item_id": 12, "path": str(p2), "revision": "1", "meta_text": "green woods"},
                            ]
                        },
                    )
                    self.assertTrue(all(x["accepted"] for x in res["items"]))
                    for _ in range(100):
                        st = call("/status")
                        if st.get("profiles", {}).get("clip", {}).get("jobs", {}).get("done") == 2 and st.get("profiles", {}).get("potion", {}).get("indexed") == 2:
                            break
                        time.sleep(0.05)
                    self.assertEqual(st["device_requested"], "auto")
                    self.assertIn("clip", st["profiles"])

                    search_res = call("/search/text", {"query": "山", "top_k": 10, "mode": "hybrid"})
                    self.assertEqual(search_res["hits"][0]["item_id"], 11)
                    self.assertEqual(call("/items/batch-delete", {"item_ids": [11]})["deleted"], 1)
                finally:
                    server.should_exit = True
                    thread.join(35)
                    sock.close()
            finally:
                sidecar.close()

    def test_clip_only_sidecar_and_http_without_dino(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p1 = root / "mountain.jpg"
            p2 = root / "forest.jpg"
            p3 = root / "query.jpg"
            Image.new("RGB", (24, 24), (240, 40, 20)).save(p1, format="JPEG")
            Image.new("RGB", (24, 24), (20, 240, 20)).save(p2, format="JPEG")
            Image.new("RGB", (24, 24), (240, 40, 20)).save(p3, format="JPEG")

            legacy_root = root / "legacy"
            (legacy_root / "mimage-old").mkdir(parents=True)
            legacy_db = sqlite3.connect(str(legacy_root / "mimage-old" / "index.db"))
            legacy_db.execute("CREATE TABLE vectors (item_id INTEGER, slot TEXT, revision TEXT, profile TEXT, value BLOB)")
            legacy_db.execute("CREATE TABLE jobs (item_id INTEGER, slot TEXT, path TEXT, revision TEXT, profile TEXT, state TEXT, source_stamp TEXT)")
            legacy_db.commit()
            legacy_db.close()

            with self.assertRaises(ValueError):
                Sidecar(root / "empty.db", "cat-empty", None)

            sidecar_db = root / "index.db"
            # Pre-seed an inactive 'dino' pending row to ensure CLIP-only does not KeyError or starve.
            pre = Sidecar(sidecar_db, "http-clip-only", FakeEncoder(), clip_encoder=FakeClipEncoder())
            try:
                pre.enqueue(99, str(p1), "1")
            finally:
                pre.close()

            class FakeVisualClipEncoder(FakeClipEncoder):
                def encode(self, path: Path):
                    with Image.open(path) as im:
                        return self.encode_pil_batch([im.convert("RGB")])[0]

            sidecar = Sidecar(
                sidecar_db,
                "http-clip-only",
                None,
                clip_encoder=FakeVisualClipEncoder(),
                legacy_ai_root=legacy_root,
            )
            self.assertEqual(sidecar.encoder.slot, "clip")
            self.assertIsNone(
                sidecar.db.execute("SELECT value FROM identity WHERE key='migrated_legacy_v1'").fetchone()
            )
            sock = socket.socket()
            sock.bind(("127.0.0.1", 0))
            sock.listen(128)
            port = sock.getsockname()[1]
            token = "t" * 40
            try:
                server = uvicorn.Server(uvicorn.Config(make_app(sidecar, token, device_requested="auto"), log_level="error"))
                thread = threading.Thread(target=lambda: server.run(sockets=[sock]))
                thread.start()
                try:
                    for _ in range(100):
                        if server.started:
                            break
                        time.sleep(0.05)
                    self.assertTrue(server.started)
                    url = f"http://127.0.0.1:{port}"

                    def call(path, body=None):
                        headers = {
                            "Content-Type": "application/json",
                            "Authorization": "Bearer " + token,
                        }
                        req = urllib.request.Request(
                            url + path,
                            data=None if body is None else json.dumps(body).encode(),
                            headers=headers,
                        )
                        with urllib.request.urlopen(req, timeout=5) as r:
                            return json.load(r)

                    res = call(
                        "/items/batch-upsert",
                        {
                            "items": [
                                {"item_id": 11, "path": str(p1), "revision": "1"},
                                {"item_id": 12, "path": str(p2), "revision": "1"},
                            ]
                        },
                    )
                    self.assertTrue(all(x["accepted"] for x in res["items"]))
                    for _ in range(100):
                        st = call("/status")
                        if st.get("profiles", {}).get("clip", {}).get("jobs", {}).get("done") == 3:
                            break
                        time.sleep(0.05)

                    self.assertEqual(st["profile"], "fake-clip-v1")
                    self.assertNotIn("dino", st["profiles"])
                    self.assertIn("clip", st["profiles"])
                    self.assertEqual(st["profiles"]["clip"]["indexed"], 3)
                    self.assertEqual(st["jobs"].get("pending", 0), 0)

                    text_res = call("/search/text", {"query": "山", "top_k": 10, "mode": "hybrid"})
                    self.assertIn(text_res["hits"][0]["item_id"], (11, 99))

                    item_res = call("/search/item", {"item_id": 11, "top_k": 5})
                    self.assertEqual(item_res["profile"], "fake-clip-v1")
                    self.assertEqual(item_res["hits"][0]["item_id"], 11)

                    img_res = call("/search/image", {"path": str(p3), "top_k": 5})
                    self.assertEqual(img_res["profile"], "fake-clip-v1")
                    self.assertIn(img_res["hits"][0]["item_id"], (11, 99))
                finally:
                    server.should_exit = True
                    thread.join(35)
                    sock.close()
            finally:
                sidecar.close()

    def test_server_parser_accepts_clip_without_dino(self):
        from ai_service.server import build_argument_parser

        parser = build_argument_parser()
        args = parser.parse_args([
            "--catalog-id", "cat-clip",
            "--sidecar", "index.db",
            "--clip-model-dir", "models/chinese-clip-vit-base-patch16",
            "--device", "cpu",
            "--ready-json",
        ])
        self.assertIsNone(args.model_dir)
        self.assertIsNone(args.projection_dir)
        self.assertEqual(args.clip_model_dir, Path("models/chinese-clip-vit-base-patch16"))

    def test_clip_only_excludes_inactive_dino_failures_and_supports_batch_search_image(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p1 = root / "mountain.jpg"
            p2 = root / "query.jpg"
            Image.new("RGB", (24, 24), (240, 40, 20)).save(p1, format="JPEG")
            Image.new("RGB", (24, 24), (240, 40, 20)).save(p2, format="JPEG")

            sidecar_db = root / "index.db"
            pre = Sidecar(sidecar_db, "cat-err-filter", FakeEncoder(), clip_encoder=FakeClipEncoder())
            try:
                pre.enqueue_batch([
                    {"item_id": 1, "path": str(p1), "revision": "1"},
                    {"item_id": 2, "path": str(root / "missing.jpg"), "revision": "1"},
                ])
                with pre.lock, pre.db:
                    pre.db.execute(
                        "UPDATE jobs SET state='failed', error='dino failed' WHERE item_id=2 AND slot='dino'"
                    )
                    pre.db.execute(
                        "UPDATE jobs SET state='failed', error='clip failed' WHERE item_id=2 AND slot='clip'"
                    )
            finally:
                pre.close()

            # FakeClipEncoder does not define .encode(path), exercising server.py's encode_pil_batch fallback.
            sidecar = Sidecar(sidecar_db, "cat-err-filter", None, clip_encoder=FakeClipEncoder())
            self.assertFalse(hasattr(sidecar.encoder, "encode"))
            sock = socket.socket()
            sock.bind(("127.0.0.1", 0))
            sock.listen(128)
            port = sock.getsockname()[1]
            token = "t" * 40
            try:
                st0 = sidecar.status()
                self.assertEqual([e["error"] for e in st0["errors"]], ["clip failed"])
                self.assertEqual(sidecar.retry_failed(), 1)
                dino_state = sidecar.db.execute(
                    "SELECT state FROM jobs WHERE item_id=2 AND slot='dino'"
                ).fetchone()[0]
                self.assertEqual(dino_state, "failed")

                server = uvicorn.Server(uvicorn.Config(make_app(sidecar, token, device_requested="cpu"), log_level="error"))
                thread = threading.Thread(target=lambda: server.run(sockets=[sock]))
                thread.start()
                try:
                    for _ in range(100):
                        if server.started:
                            break
                        time.sleep(0.05)
                    self.assertTrue(server.started)
                    url = f"http://127.0.0.1:{port}"

                    def call(path, body=None):
                        req = urllib.request.Request(
                            url + path,
                            data=None if body is None else json.dumps(body).encode(),
                            headers={"Content-Type": "application/json", "Authorization": "Bearer " + token},
                        )
                        with urllib.request.urlopen(req, timeout=5) as r:
                            return json.load(r)

                    sidecar.enqueue_batch([{"item_id": 1, "path": str(p1), "revision": "1"}])
                    for _ in range(100):
                        st = call("/status")
                        if st["profiles"]["clip"]["indexed"] >= 1:
                            break
                        time.sleep(0.05)

                    img_res = call("/search/image", {"path": str(p2), "top_k": 5})
                    self.assertEqual(img_res["profile"], "fake-clip-v1")
                    self.assertEqual(img_res["hits"][0]["item_id"], 1)
                finally:
                    server.should_exit = True
                    thread.join(35)
                    sock.close()
            finally:
                sidecar.close()

    def test_potion_only_sidecar_search_and_visual_guard_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p1 = root / "mountain.jpg"
            Image.new("RGB", (24, 24), (200, 50, 20)).save(p1, format="JPEG")
            sidecar = Sidecar(root / "potion.db", "cat-potion-only", None, potion_encoder=FakePotionEncoder())
            sock = socket.socket()
            sock.bind(("127.0.0.1", 0))
            sock.listen(128)
            port = sock.getsockname()[1]
            token = "t" * 40
            try:
                self.assertEqual(sidecar.retry_failed(), 0)
                st = sidecar.status()
                self.assertEqual(st["profile"], "fake-potion-v1")
                self.assertEqual(st["jobs"], {})

                server = uvicorn.Server(uvicorn.Config(make_app(sidecar, token, device_requested="cpu"), log_level="error"))
                thread = threading.Thread(target=lambda: server.run(sockets=[sock]))
                thread.start()
                try:
                    for _ in range(100):
                        if server.started:
                            break
                        time.sleep(0.05)
                    self.assertTrue(server.started)
                    url = f"http://127.0.0.1:{port}"

                    def call(path, body=None):
                        req = urllib.request.Request(
                            url + path,
                            data=None if body is None else json.dumps(body).encode(),
                            headers={"Content-Type": "application/json", "Authorization": "Bearer " + token},
                        )
                        with urllib.request.urlopen(req, timeout=5) as r:
                            return json.load(r)

                    call("/items/batch-upsert", {"items": [{"item_id": 1, "path": str(p1), "revision": "1", "meta_text": "mountain peak"}]})
                    for _ in range(100):
                        st2 = call("/status")
                        if st2["profiles"]["potion"]["indexed"] == 1:
                            break
                        time.sleep(0.05)

                    text_res = call("/search/text", {"query": "山", "top_k": 5, "mode": "meta"})
                    self.assertEqual(text_res["hits"][0]["item_id"], 1)

                    with self.assertRaises(urllib.error.HTTPError) as err_item:
                        call("/search/item", {"item_id": 1, "top_k": 5})
                    self.assertEqual(err_item.exception.code, 404)

                    with self.assertRaises(urllib.error.HTTPError) as err_img:
                        call("/search/image", {"path": str(p1), "top_k": 5})
                    self.assertEqual(err_img.exception.code, 400)
                finally:
                    server.should_exit = True
                    thread.join(35)
                    sock.close()
            finally:
                sidecar.close()


if __name__ == "__main__":
    unittest.main()
