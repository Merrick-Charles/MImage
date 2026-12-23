"""Offline image embeddings and a catalog-scoped, recoverable sidecar index."""
from __future__ import annotations

import gc
import hashlib
import importlib.metadata
import json
import math
import os
import sqlite3
import threading
import time
import uuid
import warnings
from pathlib import Path

import numpy as np
import faiss


def file_sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def source_revision(path: Path) -> str:
    stat = path.stat()
    return f"{stat.st_size}:{stat.st_mtime_ns}"


def unit_vector(value, dim: int) -> np.ndarray:
    v = np.asarray(value, dtype=np.float32).reshape(-1)
    if v.size != dim or not np.isfinite(v).all():
        raise ValueError("invalid embedding shape or values")
    norm = float(np.linalg.norm(v))
    if not np.isfinite(norm) or norm <= 1e-12:
        raise ValueError("zero or non-finite embedding")
    return np.ascontiguousarray(v / norm, dtype="<f4")


def resolve_device(requested: str = "cpu") -> str:
    req = (requested or "cpu").strip().lower()
    if req == "auto":
        try:
            import torch
            return "cuda" if torch.cuda.is_available() else "cpu"
        except Exception:
            return "cpu"
    if req in ("cpu", "cuda"):
        return req
    raise ValueError(f"unsupported device: {requested}")


def resolve_weight_file(model_dir: Path) -> Path:
    for name in ("model.safetensors", "pytorch_model.bin"):
        candidate = model_dir / name
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(f"no model weights in {model_dir}")


def unit_matrix(values, dim: int) -> np.ndarray:
    arr = np.asarray(values, dtype=np.float32)
    if arr.ndim == 1:
        arr = arr.reshape(1, -1)
    if arr.ndim != 2 or arr.shape[1] != dim or not np.isfinite(arr).all():
        raise ValueError("invalid embedding batch shape or values")
    norms = np.linalg.norm(arr, axis=1, keepdims=True)
    if not np.isfinite(norms).all() or (norms <= 1e-12).any():
        raise ValueError("zero or non-finite embedding in batch")
    return np.ascontiguousarray(arr / norms, dtype="<f4")


class DinoEncoder:
    slot = "dino"
    dimension = 384

    def __init__(self, model_dir: Path, projection_dir: Path, device: str = "cpu"):
        self.model_dir = model_dir.resolve()
        self.weight_path = projection_dir / "image-projection-weight.npy"
        self.bias_path = projection_dir / "image-projection-bias.npy"
        self.device = resolve_device(device)
        components = [
            resolve_weight_file(self.model_dir),
            self.model_dir / "config.json",
            self.weight_path,
            self.bias_path,
        ]
        identity = {p.name: file_sha256(p) for p in components}
        identity.update({
            "implementation": "dino-rgb-bilinear224-imagenet-exif-v1",
            "dimension": self.dimension,
            "versions": {
                name: importlib.metadata.version(name)
                for name in ("torch", "transformers", "Pillow", "numpy")
            },
        })
        self.profile = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()
        self._model = None
        self._weight = None
        self._bias = None
        self._encode_lock = threading.Lock()

    @property
    def is_loaded(self) -> bool:
        return self._model is not None

    def _ensure_loaded(self):
        import torch
        from transformers import AutoModel

        if self._model is None:
            if self.device == "cpu":
                torch.set_num_threads(2)
            dtype = torch.float16 if self.device == "cuda" else torch.float32
            self._model = AutoModel.from_pretrained(
                str(self.model_dir), local_files_only=True, dtype=dtype, low_cpu_mem_usage=False
            ).eval().to(self.device)
            self._weight = torch.from_numpy(np.load(self.weight_path)).float().to(self.device)
            self._bias = torch.from_numpy(np.load(self.bias_path)).float().to(self.device)

    def encode_pil_batch(self, images: list) -> np.ndarray:
        if not images:
            return np.empty((0, self.dimension), dtype="<f4")
        import torch
        from PIL import Image

        with self._encode_lock:
            self._ensure_loaded()
            mean = np.array([0.485, 0.456, 0.406], dtype=np.float32)
            std = np.array([0.229, 0.224, 0.225], dtype=np.float32)
            batch = []
            for image in images:
                if image.mode != "RGB":
                    image = image.convert("RGB")
                resized = image.resize((224, 224), Image.Resampling.BILINEAR)
                pixels = np.asarray(resized, dtype=np.float32) / 255.0
                pixels = (pixels - mean) / std
                batch.append(pixels.transpose(2, 0, 1))
            dtype = torch.float16 if self.device == "cuda" else torch.float32
            tensor = torch.from_numpy(np.stack(batch)).to(device=self.device, dtype=dtype)
            with torch.inference_mode():
                raw = self._model(pixel_values=tensor).pooler_output.float()
                projected = torch.nn.functional.linear(raw, self._weight, self._bias).cpu().numpy()
            return unit_matrix(projected, self.dimension)

    def encode(self, path: Path) -> np.ndarray:
        from PIL import Image, ImageOps

        with Image.open(path) as image:
            rgb = ImageOps.exif_transpose(image).convert("RGB")
        return self.encode_pil_batch([rgb])[0]


class ChineseClipEncoder:
    slot = "clip"
    dimension = 512

    def __init__(self, model_dir: Path, device: str = "cpu"):
        self.model_dir = model_dir.resolve()
        self.device = resolve_device(device)
        components = [
            resolve_weight_file(self.model_dir),
            self.model_dir / "config.json",
            self.model_dir / "vocab.txt",
        ]
        identity = {p.name: file_sha256(p) for p in components}
        identity.update({
            "implementation": "chinese-clip-vitb16-v1",
            "dimension": self.dimension,
            "versions": {
                name: importlib.metadata.version(name)
                for name in ("torch", "transformers", "Pillow", "numpy")
            },
        })
        self.profile = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()
        self._model = None
        self._processor = None
        self._encode_lock = threading.Lock()

    @property
    def is_loaded(self) -> bool:
        return self._model is not None

    def _ensure_loaded(self):
        import torch
        from transformers import ChineseCLIPModel, ChineseCLIPProcessor

        if self._model is None:
            if self.device == "cpu":
                torch.set_num_threads(2)
            dtype = torch.float16 if self.device == "cuda" else torch.float32
            self._processor = ChineseCLIPProcessor.from_pretrained(str(self.model_dir), local_files_only=True, use_fast=False)
            self._model = ChineseCLIPModel.from_pretrained(
                str(self.model_dir), local_files_only=True, dtype=dtype, low_cpu_mem_usage=False
            ).eval().to(self.device)

    def encode_pil_batch(self, images: list) -> np.ndarray:
        if not images:
            return np.empty((0, self.dimension), dtype="<f4")
        import torch

        with self._encode_lock:
            self._ensure_loaded()
            inputs = self._processor(images=images, return_tensors="pt")
            dtype = torch.float16 if self.device == "cuda" else torch.float32
            pixel_values = inputs["pixel_values"].to(device=self.device, dtype=dtype)
            with torch.inference_mode():
                feats = self._model.get_image_features(pixel_values=pixel_values).float().cpu().numpy()
            return unit_matrix(feats, self.dimension)

    def encode(self, path: Path) -> np.ndarray:
        from PIL import Image, ImageOps

        with Image.open(path) as image:
            rgb = ImageOps.exif_transpose(image).convert("RGB")
        return self.encode_pil_batch([rgb])[0]

    def encode_text(self, text: str) -> np.ndarray:
        import torch

        cleaned = (text or "").strip()
        if not cleaned:
            raise ValueError("empty query text")
        with self._encode_lock:
            self._ensure_loaded()
            inputs = self._processor(text=[cleaned], padding=True, truncation=True, max_length=64, return_tensors="pt")
            inputs = {k: v.to(self.device) for k, v in inputs.items()}
            with torch.inference_mode():
                text_out = self._model.text_model(**inputs)
                projected = self._model.text_projection(text_out.last_hidden_state[:, 0, :]).float().cpu().numpy()
            return unit_matrix(projected, self.dimension)[0]


class PotionEncoder:
    slot = "potion"
    dimension = 128

    def __init__(self, model_dir: Path):
        self.model_dir = model_dir.resolve()
        self.dimension = self.__class__.dimension
        try:
            with (self.model_dir / "config.json").open("r", encoding="utf-8") as f:
                cfg = json.load(f)
            if "hidden_dim" in cfg:
                self.dimension = int(cfg["hidden_dim"])
        except Exception:
            pass
        components = [
            resolve_weight_file(self.model_dir),
            self.model_dir / "config.json",
            self.model_dir / "tokenizer.json",
        ]
        identity = {p.name: file_sha256(p) for p in components}
        identity.update({
            "implementation": "potion-multilingual-128m-v1",
            "dimension": self.dimension,
            "versions": {"model2vec": importlib.metadata.version("model2vec"), "numpy": importlib.metadata.version("numpy")},
        })
        self.profile = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()
        self._model = None
        self._encode_lock = threading.Lock()

    @property
    def is_loaded(self) -> bool:
        return self._model is not None

    def _ensure_loaded(self):
        if self._model is None:
            from model2vec import StaticModel
            self._model = StaticModel.from_pretrained(str(self.model_dir))

    def encode_texts(self, texts: list[str]) -> np.ndarray:
        if not texts:
            return np.empty((0, self.dimension), dtype="<f4")
        with self._encode_lock:
            self._ensure_loaded()
            vecs = self._model.encode(texts, show_progress_bar=False)
            return unit_matrix(vecs, self.dimension)


class BgeReranker:
    slot = "bge"

    def __init__(self, model_dir: Path, device: str = "cpu", idle_unload_sec: float = 300.0):
        self.model_dir = model_dir.resolve()
        self.device = resolve_device(device)
        self.idle_unload_sec = idle_unload_sec
        self._model = None
        self._tokenizer = None
        self._last_used = 0.0
        self._lock = threading.Lock()

    @property
    def is_loaded(self) -> bool:
        return self._model is not None

    def _ensure_loaded(self):
        import torch
        from transformers import AutoModelForSequenceClassification, AutoTokenizer

        if self._model is None:
            self._tokenizer = AutoTokenizer.from_pretrained(str(self.model_dir), local_files_only=True)
            if self.device == "cuda":
                self._model = AutoModelForSequenceClassification.from_pretrained(
                    str(self.model_dir), local_files_only=True, dtype=torch.float16, low_cpu_mem_usage=False
                ).eval().to("cuda")
            else:
                torch.set_num_threads(2)
                base = AutoModelForSequenceClassification.from_pretrained(
                    str(self.model_dir), local_files_only=True, low_cpu_mem_usage=False
                ).eval()
                with warnings.catch_warnings():
                    warnings.simplefilter("ignore", category=DeprecationWarning)
                    self._model = torch.ao.quantization.quantize_dynamic(base, {torch.nn.Linear}, dtype=torch.qint8)

    def rerank(self, query: str, docs: list[str], max_pairs: int = 40) -> list[float]:
        if not docs:
            return []
        import torch

        pairs = [(query, doc) for doc in docs[:max_pairs]]
        with self._lock:
            self._ensure_loaded()
            self._last_used = time.monotonic()
            inputs = self._tokenizer(pairs, padding=True, truncation=True, max_length=128, return_tensors="pt")
            if self.device == "cuda":
                inputs = {k: v.to("cuda") for k, v in inputs.items()}
            with torch.inference_mode():
                probs = torch.sigmoid(self._model(**inputs).logits.view(-1)).float().cpu().tolist()
            return probs

    def maybe_unload_idle(self, idle_seconds: float | None = None) -> bool:
        if self.device != "cpu":
            return False
        with self._lock:
            if self._model is None:
                return False
            threshold = getattr(self, "idle_unload_sec", 300.0) if idle_seconds is None else idle_seconds
            if (time.monotonic() - self._last_used) < threshold:
                return False
            self._model = None
            self._tokenizer = None
            gc.collect()
            return True


def normalize_meta_text(text: str | None) -> str | None:
    if text is None:
        return None
    return " ".join(text.strip().split())


def _is_thumb_cache_path(p: str | None) -> bool:
    if not p:
        return False
    try:
        return Path(p).name.startswith("thumb_")
    except Exception:
        return False


class VectorIndex:
    """Thread-safe in-memory FAISS IndexIDMap2(IndexFlatIP) store per model slot."""

    def __init__(self, dimension: int | None = None, *, dim: int | None = None):
        d = dimension if dimension is not None else dim
        if d is None:
            raise ValueError("dimension is required")
        self.dimension = int(d)
        self._lock = threading.RLock()
        self._index = faiss.IndexIDMap2(faiss.IndexFlatIP(self.dimension))

    @property
    def ntotal(self) -> int:
        with self._lock:
            return int(self._index.ntotal)

    def load_rows(self, rows: list[tuple[int, bytes]]) -> int:
        ids_list: list[int] = []
        vecs_list: list[np.ndarray] = []
        for item_id, blob in rows:
            vec = np.frombuffer(blob, dtype="<f4")
            if vec.size == self.dimension and np.isfinite(vec).all():
                ids_list.append(int(item_id))
                vecs_list.append(vec.astype(np.float32, copy=True))
        with self._lock:
            self._index.reset()
            if ids_list:
                self._index.add_with_ids(
                    np.ascontiguousarray(np.stack(vecs_list), dtype=np.float32),
                    np.ascontiguousarray(ids_list, dtype=np.int64),
                )
            return int(self._index.ntotal)

    def upsert_batch(self, item_ids: list[int], vectors: np.ndarray) -> None:
        if not item_ids:
            return
        ids_arr = np.ascontiguousarray(item_ids, dtype=np.int64)
        vecs_arr = np.ascontiguousarray(vectors, dtype=np.float32)
        with self._lock:
            if self._index.ntotal > 0:
                self._index.remove_ids(faiss.IDSelectorBatch(ids_arr))
            self._index.add_with_ids(vecs_arr, ids_arr)

    def remove_ids(self, item_ids: list[int]) -> None:
        if not item_ids:
            return
        ids_arr = np.ascontiguousarray(item_ids, dtype=np.int64)
        with self._lock:
            if self._index.ntotal > 0:
                self._index.remove_ids(faiss.IDSelectorBatch(ids_arr))

    def reconstruct(self, item_id: int) -> np.ndarray | None:
        with self._lock:
            if self._index.ntotal == 0:
                return None
            try:
                return np.asarray(self._index.reconstruct(int(item_id)), dtype="<f4")
            except RuntimeError:
                return None

    def search(self, query_vec: np.ndarray, top_k: int, allowed_ids=None) -> list[tuple[int, float]]:
        q = np.ascontiguousarray(np.asarray(query_vec, dtype=np.float32).reshape(1, self.dimension))
        if allowed_ids is not None:
            allowed_arr = np.ascontiguousarray(sorted({int(i) for i in allowed_ids if int(i) > 0}), dtype=np.int64)
            if allowed_arr.size == 0:
                return []
        else:
            allowed_arr = None

        with self._lock:
            total = int(self._index.ntotal)
            if total == 0:
                return []
            k = min(int(top_k), total)
            if k <= 0:
                return []
            if allowed_arr is not None:
                k = min(k, int(allowed_arr.size))
                sel = faiss.IDSelectorBatch(allowed_arr)
                dists, ids = self._index.search(q, k, params=faiss.SearchParameters(sel=sel))
            else:
                dists, ids = self._index.search(q, k)

        hits: list[tuple[int, float]] = []
        for idx_val, dist_val in zip(ids[0].tolist(), dists[0].tolist()):
            if idx_val < 0 or not math.isfinite(dist_val):
                continue
            hits.append((int(idx_val), float(dist_val)))
        return hits

    def sample_scores(self, query_vec: np.ndarray, sample_size: int = 256) -> np.ndarray:
        with self._lock:
            total = int(self._index.ntotal)
            if total == 0:
                return np.empty(0, dtype=np.float32)
            k = min(int(sample_size), total)
            q = np.ascontiguousarray(np.asarray(query_vec, dtype=np.float32).reshape(1, self.dimension))
            dists, ids = self._index.search(q, k)
        vals = [float(d) for i, d in zip(ids[0].tolist(), dists[0].tolist()) if i >= 0 and math.isfinite(d)]
        return np.asarray(vals, dtype=np.float32)


class Sidecar:
    """One catalog per database. Host must send explicit upserts and deletes."""

    _VISUAL_PRIORITY = {"clip": 0, "dino": 2}

    def __init__(
        self,
        db_path: Path,
        catalog_id: str,
        encoder=None,
        *,
        clip_encoder=None,
        potion_encoder=None,
        bge_reranker=None,
        device: str = "cpu",
        legacy_ai_root: Path | None = None,
        batch_size: int | None = None,
    ):
        if not catalog_id or len(catalog_id) > 256:
            raise ValueError("invalid catalog id")
        self.db_path = db_path
        self.catalog_id = catalog_id
        self.device = resolve_device(device)
        self.batch_size = batch_size or (16 if self.device == "cuda" else 4)
        self._encoders: dict[str, object] = {}
        if encoder is not None:
            self._encoders["dino"] = encoder
        if clip_encoder is not None:
            self._encoders["clip"] = clip_encoder
        if not self._encoders and potion_encoder is None:
            raise ValueError("at least one encoder (dino, clip, or potion) is required")
        self.potion_encoder = potion_encoder
        self.bge_reranker = bge_reranker
        self._batches_since_checkpoint = 0
        self.lock = threading.RLock()
        db_path.parent.mkdir(parents=True, exist_ok=True)

        self._owner_file = (Path(str(db_path) + ".lock")).open("a+b")
        try:
            if os.name == "nt":
                import msvcrt
                self._owner_file.seek(0, 2)
                if self._owner_file.tell() == 0:
                    self._owner_file.write(b"0")
                    self._owner_file.flush()
                self._owner_file.seek(0)
                msvcrt.locking(self._owner_file.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(self._owner_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            self._owner_file.close()
            raise RuntimeError("sidecar is already owned by another service") from exc

        try:
            self.db = sqlite3.connect(str(db_path), timeout=10, check_same_thread=False)
        except Exception:
            self._owner_file.close()
            raise

        try:
            self.db.execute("PRAGMA journal_mode=WAL")
            self.db.execute("PRAGMA synchronous=NORMAL")
            self.db.execute("PRAGMA temp_store=MEMORY")
            self.db.execute("PRAGMA cache_size=-32000")
            self.db.execute("PRAGMA busy_timeout=10000")
            self._init_or_upgrade_schema()
            self._migrate_legacy_sidecars(legacy_ai_root)
            self._invalidate_profiles()
            self._indexes: dict[str, VectorIndex] = {}
            self._hydrate_indexes()
        except Exception:
            self.db.close()
            self._owner_file.close()
            raise

    def _primary_visual_slot(self) -> str | None:
        if "dino" in self._encoders:
            return "dino"
        if "clip" in self._encoders:
            return "clip"
        return None

    @property
    def encoder(self):
        slot = self._primary_visual_slot()
        if slot is None:
            raise KeyError("no visual encoder configured")
        return self._encoders[slot]

    @encoder.setter
    def encoder(self, value):
        slot = getattr(value, "slot", None)
        if slot in ("dino", "clip"):
            self._encoders[slot] = value
        else:
            self._encoders["dino"] = value

    def _init_or_upgrade_schema(self):
        with self.db:
            self.db.execute("CREATE TABLE IF NOT EXISTS identity (key TEXT PRIMARY KEY, value TEXT NOT NULL)")
            existing = self.db.execute("SELECT value FROM identity WHERE key='catalog'").fetchone()
            if existing and existing[0] != self.catalog_id:
                raise ValueError("sidecar belongs to another catalog")
            ver_row = self.db.execute("SELECT value FROM identity WHERE key='schema_version'").fetchone()
            schema_ver = int(ver_row[0]) if ver_row else 1

            has_old_jobs = self.db.execute(
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name='jobs'"
            ).fetchone() is not None
            cols = [r[1] for r in self.db.execute("PRAGMA table_info(jobs)")] if has_old_jobs else []

            if schema_ver < 2 and has_old_jobs and "slot" not in cols:
                self.db.executescript("""
                    CREATE TABLE jobs_v2 (
                        item_id      INTEGER NOT NULL,
                        slot         TEXT    NOT NULL DEFAULT 'dino',
                        path         TEXT    NOT NULL,
                        revision     TEXT    NOT NULL,
                        profile      TEXT    NOT NULL,
                        state        TEXT    NOT NULL,
                        error        TEXT    NOT NULL DEFAULT '',
                        job_token    TEXT    NOT NULL,
                        source_stamp TEXT,
                        priority     INTEGER NOT NULL DEFAULT 1,
                        PRIMARY KEY (item_id, slot)
                    );
                    INSERT INTO jobs_v2(item_id, slot, path, revision, profile, state, error, job_token, source_stamp, priority)
                        SELECT item_id, 'dino', path, revision, profile, state, error, job_token, source_stamp, 2 FROM jobs;
                    DROP TABLE jobs;
                    ALTER TABLE jobs_v2 RENAME TO jobs;

                    CREATE TABLE vectors_v2 (
                        item_id  INTEGER NOT NULL,
                        slot     TEXT    NOT NULL DEFAULT 'dino',
                        revision TEXT    NOT NULL,
                        profile  TEXT    NOT NULL,
                        value    BLOB    NOT NULL,
                        PRIMARY KEY (item_id, slot)
                    );
                    INSERT INTO vectors_v2(item_id, slot, revision, profile, value)
                        SELECT item_id, 'dino', revision, profile, value FROM vectors;
                    DROP TABLE vectors;
                    ALTER TABLE vectors_v2 RENAME TO vectors;
                """)
            else:
                self.db.executescript("""
                    CREATE TABLE IF NOT EXISTS jobs (
                        item_id      INTEGER NOT NULL,
                        slot         TEXT    NOT NULL DEFAULT 'dino',
                        path         TEXT    NOT NULL,
                        revision     TEXT    NOT NULL,
                        profile      TEXT    NOT NULL,
                        state        TEXT    NOT NULL,
                        error        TEXT    NOT NULL DEFAULT '',
                        job_token    TEXT    NOT NULL,
                        source_stamp TEXT,
                        priority     INTEGER NOT NULL DEFAULT 1,
                        PRIMARY KEY (item_id, slot)
                    );
                    CREATE TABLE IF NOT EXISTS vectors (
                        item_id  INTEGER NOT NULL,
                        slot     TEXT    NOT NULL DEFAULT 'dino',
                        revision TEXT    NOT NULL,
                        profile  TEXT    NOT NULL,
                        value    BLOB    NOT NULL,
                        PRIMARY KEY (item_id, slot)
                    );
                """)

            self.db.executescript("""
                CREATE INDEX IF NOT EXISTS idx_jobs_sched ON jobs(state, priority, slot, item_id);
                CREATE TABLE IF NOT EXISTS meta_docs (
                    item_id   INTEGER PRIMARY KEY,
                    meta_text TEXT    NOT NULL,
                    meta_hash TEXT    NOT NULL
                );
                CREATE TABLE IF NOT EXISTS meta_vectors (
                    item_id   INTEGER PRIMARY KEY,
                    meta_hash TEXT    NOT NULL,
                    profile   TEXT    NOT NULL,
                    value     BLOB    NOT NULL
                );
            """)
            self.db.execute("INSERT OR IGNORE INTO identity VALUES ('catalog', ?)", (self.catalog_id,))
            self.db.execute("INSERT OR IGNORE INTO identity VALUES ('paused', '0')")
            self.db.execute("INSERT OR REPLACE INTO identity VALUES ('schema_version', '2')")
            self.db.execute("UPDATE jobs SET state='pending' WHERE state='running'")
            self.db.execute(
                "UPDATE jobs SET state='pending', error='' WHERE state='failed' AND error LIKE '%Cannot copy out of meta tensor%'"
            )

    def _migrate_legacy_sidecars(self, legacy_ai_root: Path | None):
        if legacy_ai_root is None or not legacy_ai_root.is_dir() or "dino" not in self._encoders:
            return
        with self.lock, self.db:
            already = self.db.execute(
                "SELECT value FROM identity WHERE key='migrated_legacy_v1'"
            ).fetchone()
            if already and already[0] == "1":
                return
            dino_profile = self._encoders["dino"].profile
            candidates: list[tuple[float, Path]] = []
            for entry in legacy_ai_root.iterdir():
                if not entry.is_dir() or not entry.name.startswith("mimage-"):
                    continue
                idx_db = entry / "index.db"
                if not idx_db.is_file() or idx_db.resolve() == self.db_path.resolve():
                    continue
                candidates.append((idx_db.stat().st_mtime, idx_db))
            candidates.sort(key=lambda item: item[0], reverse=True)

            had_error = False
            for _, src_path in candidates:
                src = None
                try:
                    src = sqlite3.connect(f"{src_path.resolve().as_uri()}?mode=ro", uri=True, timeout=2)
                    vcols = [r[1] for r in src.execute("PRAGMA table_info(vectors)")]
                    jcols = [r[1] for r in src.execute("PRAGMA table_info(jobs)")]
                    v_sql = (
                        "SELECT item_id, revision, profile, value FROM vectors WHERE slot='dino' AND profile=?"
                        if "slot" in vcols
                        else "SELECT item_id, revision, profile, value FROM vectors WHERE profile=?"
                    )
                    j_sql = (
                        "SELECT item_id, path, revision, profile, source_stamp FROM jobs WHERE slot='dino' AND profile=? AND state='done'"
                        if "slot" in jcols
                        else "SELECT item_id, path, revision, profile, source_stamp FROM jobs WHERE profile=? AND state='done'"
                    )
                    vec_rows = src.execute(v_sql, (dino_profile,)).fetchall()
                    job_rows = src.execute(j_sql, (dino_profile,)).fetchall()
                    if vec_rows:
                        self.db.executemany(
                            "INSERT OR IGNORE INTO vectors(item_id, slot, revision, profile, value) VALUES (?, 'dino', ?, ?, ?)",
                            vec_rows,
                        )
                    if job_rows:
                        self.db.executemany(
                            """INSERT OR IGNORE INTO jobs(item_id, slot, path, revision, profile, state, error, job_token, source_stamp, priority)
                               VALUES (?, 'dino', ?, ?, ?, 'done', '', ?, ?, 2)""",
                            [(r[0], r[1], r[2], r[3], uuid.uuid4().hex, r[4]) for r in job_rows],
                        )
                except Exception:
                    had_error = True
                    continue
                finally:
                    if src is not None:
                        src.close()
            if not had_error:
                self.db.execute("INSERT OR REPLACE INTO identity VALUES ('migrated_legacy_v1', '1')")

    def _invalidate_profiles(self):
        with self.lock, self.db:
            for slot, enc in self._encoders.items():
                self.db.execute(
                    "UPDATE jobs SET profile=?, state='pending', error='' WHERE slot=? AND profile<>?",
                    (enc.profile, slot, enc.profile),
                )
            if self.potion_encoder is not None:
                self.db.execute(
                    "DELETE FROM meta_vectors WHERE profile<>?",
                    (self.potion_encoder.profile,),
                )

    def _hydrate_indexes(self):
        for slot, enc in self._encoders.items():
            idx = VectorIndex(enc.dimension)
            rows = self.db.execute(
                "SELECT item_id, value FROM vectors WHERE slot=? AND profile=?",
                (slot, enc.profile),
            ).fetchall()
            idx.load_rows(rows)
            self._indexes[slot] = idx
        if self.potion_encoder is not None:
            p_idx = VectorIndex(self.potion_encoder.dimension)
            rows = self.db.execute(
                "SELECT item_id, value FROM meta_vectors WHERE profile=?",
                (self.potion_encoder.profile,),
            ).fetchall()
            p_idx.load_rows(rows)
            self._indexes["potion"] = p_idx

    def enqueue(self, item_id: int, path: str, revision: str, meta_text: str | None = None):
        outcomes = self.enqueue_batch([{
            "item_id": item_id, "path": path, "revision": revision, "meta_text": meta_text
        }])
        if outcomes and not outcomes[0]["accepted"]:
            raise ValueError(outcomes[0]["error"])

    def enqueue_batch(self, items: list[dict]) -> list[dict]:
        prepared = []
        outcomes: list[dict] = []
        for item in items:
            item_id = int(item["item_id"])
            path = str(item["path"])
            revision = str(item["revision"])
            meta_raw = item.get("meta_text")
            if item_id <= 0 or not Path(path).is_absolute() or not revision:
                outcomes.append({
                    "item_id": item_id,
                    "accepted": False,
                    "error": "positive item_id, absolute path and revision are required",
                })
                continue
            try:
                stamp = source_revision(Path(path))
            except OSError:
                stamp = None
            norm_meta = normalize_meta_text(meta_raw) if meta_raw is not None else None
            meta_hash = hashlib.sha256(norm_meta.encode("utf-8")).hexdigest() if norm_meta is not None else None
            prepared.append((item_id, path, revision, stamp, norm_meta, meta_hash))
            outcomes.append({"item_id": item_id, "accepted": True})

        if not prepared:
            return outcomes

        visual_slots = list(self._encoders.items())
        with self.lock, self.db:
            ids_tuple = tuple(p[0] for p in prepared)
            existing_jobs: dict[tuple[int, str], tuple[str, str, str, str, str | None]] = {}
            for chunk_start in range(0, len(ids_tuple), 400):
                chunk = ids_tuple[chunk_start:chunk_start + 400]
                placeholders = ",".join("?" for _ in chunk)
                for jid, slot, jpath, jrev, jprof, jstate, jstamp in self.db.execute(
                    f"SELECT item_id, slot, path, revision, profile, state, source_stamp FROM jobs WHERE item_id IN ({placeholders})",
                    chunk,
                ):
                    existing_jobs[(jid, slot)] = (jpath, jrev, jprof, jstate, jstamp)

            stale_vector_keys: list[tuple[int, str]] = []
            upsert_jobs: list[tuple] = []
            meta_upserts: list[tuple] = []
            cleared_meta_ids: list[int] = []

            for item_id, path, revision, stamp, norm_meta, meta_hash in prepared:
                for slot, enc in visual_slots:
                    old = existing_jobs.get((item_id, slot))
                    job_path = path
                    job_stamp = stamp
                    if old is not None:
                        old_path, old_rev, old_prof, old_state, old_stamp = old
                        is_thumb_sub = (
                            old_state == "done"
                            and old_rev == revision
                            and old_prof == enc.profile
                            and old_path != path
                            and (_is_thumb_cache_path(old_path) or _is_thumb_cache_path(path))
                        )
                        if is_thumb_sub:
                            job_path = old_path
                            job_stamp = old_stamp
                        else:
                            if (old_path != path) or (old_stamp != stamp) or (old_rev != revision) or (old_prof != enc.profile):
                                stale_vector_keys.append((item_id, slot))
                    upsert_jobs.append((
                        item_id,
                        slot,
                        job_path,
                        revision,
                        enc.profile,
                        uuid.uuid4().hex,
                        job_stamp,
                        self._VISUAL_PRIORITY.get(slot, 1),
                    ))
                if norm_meta is not None:
                    if norm_meta == "":
                        cleared_meta_ids.append(item_id)
                    meta_upserts.append((item_id, norm_meta, meta_hash))

            if stale_vector_keys:
                self.db.executemany("DELETE FROM vectors WHERE item_id=? AND slot=?", stale_vector_keys)
                for iid, slot in stale_vector_keys:
                    if slot in self._indexes:
                        self._indexes[slot].remove_ids([iid])

            self.db.executemany(
                """INSERT INTO jobs(item_id, slot, path, revision, profile, state, error, job_token, source_stamp, priority)
                   VALUES(?, ?, ?, ?, ?, 'pending', '', ?, ?, ?)
                   ON CONFLICT(item_id, slot) DO UPDATE SET
                     path=excluded.path,
                     revision=excluded.revision,
                     profile=excluded.profile,
                     state=CASE WHEN jobs.path=excluded.path AND jobs.revision=excluded.revision
                                AND jobs.profile=excluded.profile AND jobs.source_stamp IS excluded.source_stamp
                                AND jobs.state='done' THEN 'done' ELSE 'pending' END,
                     error='',
                     job_token=excluded.job_token,
                     source_stamp=excluded.source_stamp,
                     priority=excluded.priority""",
                upsert_jobs,
            )
            for slot, enc in visual_slots:
                deleted_ids = []
                for p in prepared:
                    cur = self.db.execute(
                        "DELETE FROM vectors WHERE item_id=? AND slot=? AND (revision<>? OR profile<>?) RETURNING item_id",
                        (p[0], slot, p[2], enc.profile),
                    ).fetchall()
                    for r in cur:
                        deleted_ids.append(r[0])
                if deleted_ids and slot in self._indexes:
                    self._indexes[slot].remove_ids(deleted_ids)

            if meta_upserts:
                self.db.executemany(
                    "INSERT OR REPLACE INTO meta_docs(item_id, meta_text, meta_hash) VALUES (?, ?, ?)",
                    meta_upserts,
                )
            if cleared_meta_ids:
                self.db.executemany("DELETE FROM meta_vectors WHERE item_id=?", [(i,) for i in cleared_meta_ids])
                if "potion" in self._indexes:
                    self._indexes["potion"].remove_ids(cleared_meta_ids)
        return outcomes

    def delete(self, item_id: int):
        self.delete_batch([item_id])

    def delete_batch(self, item_ids: list[int]) -> int:
        clean_ids = [int(i) for i in item_ids if int(i) > 0]
        if not clean_ids:
            return 0
        with self.lock, self.db:
            params = [(i,) for i in clean_ids]
            self.db.executemany("DELETE FROM jobs WHERE item_id=?", params)
            self.db.executemany("DELETE FROM vectors WHERE item_id=?", params)
            self.db.executemany("DELETE FROM meta_docs WHERE item_id=?", params)
            self.db.executemany("DELETE FROM meta_vectors WHERE item_id=?", params)
        for idx in self._indexes.values():
            idx.remove_ids(clean_ids)
        return len(clean_ids)

    def _process_metadata_batch(self) -> int:
        if self.potion_encoder is None:
            return 0
        with self.lock:
            if self.db.execute("SELECT value FROM identity WHERE key='paused'").fetchone()[0] == "1":
                return 0
            rows = self.db.execute(
                """SELECT d.item_id, d.meta_text, d.meta_hash
                   FROM meta_docs d
                   LEFT JOIN meta_vectors mv ON mv.item_id = d.item_id
                   WHERE d.meta_text <> ''
                     AND (mv.item_id IS NULL OR mv.meta_hash <> d.meta_hash OR mv.profile <> ?)
                   ORDER BY d.item_id LIMIT 64""",
                (self.potion_encoder.profile,),
            ).fetchall()
        if not rows:
            return 0
        item_ids = [int(r[0]) for r in rows]
        texts = [str(r[1]) for r in rows]
        hashes = [str(r[2]) for r in rows]
        vecs = self.potion_encoder.encode_texts(texts)
        with self.lock, self.db:
            placeholders = ",".join("?" for _ in item_ids)
            current_docs = dict(
                self.db.execute(
                    f"SELECT item_id, meta_hash FROM meta_docs WHERE item_id IN ({placeholders}) AND meta_text <> ''",
                    item_ids,
                ).fetchall()
            )
            valid_ids: list[int] = []
            valid_vecs: list[np.ndarray] = []
            insert_rows = []
            for i, iid in enumerate(item_ids):
                current_hash = current_docs.get(iid)
                if current_hash is not None and current_hash == hashes[i]:
                    valid_ids.append(iid)
                    valid_vecs.append(vecs[i])
                    insert_rows.append((iid, hashes[i], self.potion_encoder.profile, vecs[i].tobytes()))
            if insert_rows:
                self.db.executemany(
                    "INSERT OR REPLACE INTO meta_vectors(item_id, meta_hash, profile, value) VALUES (?, ?, ?, ?)",
                    insert_rows,
                )
        if valid_ids and "potion" in self._indexes:
            self._indexes["potion"].upsert_batch(valid_ids, np.stack(valid_vecs))
        return len(valid_ids)

    def _run_visual_batch(self, limit: int) -> int:
        active_slots = list(self._encoders.keys())
        if not active_slots:
            return 0
        slot_placeholders = ",".join("?" for _ in active_slots)
        with self.lock, self.db:
            if self.db.execute("SELECT value FROM identity WHERE key='paused'").fetchone()[0] == "1":
                return 0
            lead = self.db.execute(
                f"SELECT slot FROM jobs WHERE state='pending' AND slot IN ({slot_placeholders}) ORDER BY priority ASC, item_id ASC LIMIT 1",
                active_slots,
            ).fetchone()
            if not lead:
                return 0
            primary_slot = lead[0]
            claimed = self.db.execute(
                """SELECT item_id, path, revision, profile, job_token, source_stamp
                   FROM jobs WHERE state='pending' AND slot=?
                   ORDER BY item_id ASC LIMIT ?""",
                (primary_slot, limit),
            ).fetchall()
            if not claimed:
                return 0
            claimed_map = {int(r[0]): (r[1], r[5]) for r in claimed}
            claimed_ids = list(claimed_map.keys())
            primary_enc = self._encoders[primary_slot]
            matched_siblings: list[tuple] = []
            if hasattr(primary_enc, "encode_pil_batch"):
                siblings: dict[tuple[int, str], tuple] = {}
                other_slots = [s for s in self._encoders if s != primary_slot]
                if other_slots:
                    placeholders = ",".join("?" for _ in claimed_ids)
                    for other_slot in other_slots:
                        for s_row in self.db.execute(
                            f"""SELECT item_id, slot, path, revision, profile, job_token, source_stamp
                                FROM jobs WHERE state='pending' AND slot=? AND item_id IN ({placeholders})""",
                            [other_slot, *claimed_ids],
                        ).fetchall():
                            siblings[(int(s_row[0]), str(s_row[1]))] = s_row

                running_keys = [(primary_slot, iid) for iid in claimed_ids]
                for (iid, slot_name), s_row in siblings.items():
                    p_path, p_stamp = claimed_map[iid]
                    if s_row[2] == p_path and s_row[6] == p_stamp:
                        running_keys.append((slot_name, iid))
                        matched_siblings.append(s_row)
                self.db.executemany("UPDATE jobs SET state='running' WHERE slot=? AND item_id=?", running_keys)
            else:
                self.db.executemany(
                    "UPDATE jobs SET state='running' WHERE slot=? AND item_id=?",
                    [(primary_slot, iid) for iid in claimed_ids],
                )

        if not hasattr(primary_enc, "encode_pil_batch"):
            for item_id, name, revision, profile, job_token, expected_stamp in claimed:
                try:
                    path = Path(name)
                    before = source_revision(path)
                    if expected_stamp is not None and before != expected_stamp:
                        raise ValueError("source changed since submission; resubmit with a new revision")
                    vector = unit_vector(primary_enc.encode(path), primary_enc.dimension)
                    if source_revision(path) != before:
                        raise ValueError("source changed during encoding; resubmit with a new revision")
                    error = ""
                except Exception as exc:
                    error = f"{type(exc).__name__}: {exc}"[:1000]
                    vector = None
                self._commit_slot_results(primary_slot, [(item_id, name, revision, profile, job_token, vector, error)])
            return len(claimed)

        from PIL import Image, ImageOps
        decoded: list[tuple[int, Image.Image, str]] = []
        decode_errors: dict[int, str] = {}
        stamps_before: dict[int, str] = {}
        for item_id, name, revision, profile, job_token, expected_stamp in claimed:
            try:
                path = Path(name)
                before = source_revision(path)
                if expected_stamp is not None and before != expected_stamp:
                    raise ValueError("source changed since submission; resubmit with a new revision")
                stamps_before[item_id] = before
                with Image.open(path) as im:
                    rgb = ImageOps.exif_transpose(im).convert("RGB")
                decoded.append((item_id, rgb, name))
            except Exception as exc:
                decode_errors[item_id] = f"{type(exc).__name__}: {exc}"[:1000]

        slot_jobs: dict[str, list[tuple]] = {primary_slot: list(claimed)}
        for s_row in matched_siblings:
            slot_jobs.setdefault(s_row[1], []).append((s_row[0], s_row[2], s_row[3], s_row[4], s_row[5], s_row[6]))

        slot_vectors: dict[tuple[str, int], np.ndarray] = {}
        slot_errors: dict[tuple[str, int], str] = {}
        if decoded:
            for slot, job_list in slot_jobs.items():
                enc = self._encoders[slot]
                if not job_list:
                    continue
                target_ids = {j[0] for j in job_list}
                sub_decoded = [d for d in decoded if d[0] in target_ids]
                if not sub_decoded:
                    continue
                try:
                    if hasattr(enc, "encode_pil_batch"):
                        vecs = enc.encode_pil_batch([d[1] for d in sub_decoded])
                    else:
                        vecs = [unit_vector(enc.encode(Path(name)), enc.dimension) for _, _, name in sub_decoded]
                    for idx_i, (iid, _, name) in enumerate(sub_decoded):
                        if source_revision(Path(name)) != stamps_before[iid]:
                            slot_errors[(slot, iid)] = "ValueError: source changed during encoding; resubmit with a new revision"
                        else:
                            slot_vectors[(slot, iid)] = vecs[idx_i]
                except Exception as exc:
                    err_msg = f"{type(exc).__name__}: {exc}"[:1000]
                    for iid, _, _ in sub_decoded:
                        slot_errors[(slot, iid)] = err_msg

        for slot, job_list in slot_jobs.items():
            rows_to_commit = []
            for item_id, name, revision, profile, job_token, _ in job_list:
                err = decode_errors.get(item_id) or slot_errors.get((slot, item_id), "")
                vec = None if err else slot_vectors.get((slot, item_id))
                rows_to_commit.append((item_id, name, revision, profile, job_token, vec, err))
            self._commit_slot_results(slot, rows_to_commit)

        return len(claimed)

    def _commit_slot_results(self, slot: str, rows: list[tuple]):
        vec_inserts: list[tuple] = []
        done_updates: list[tuple] = []
        fail_updates: list[tuple] = []
        faiss_ids: list[int] = []
        faiss_vecs: list[np.ndarray] = []

        with self.lock, self.db:
            for item_id, name, revision, profile, job_token, vec, error in rows:
                current = self.db.execute(
                    "SELECT path, revision, profile, state, job_token FROM jobs WHERE item_id=? AND slot=?",
                    (item_id, slot),
                ).fetchone()
                if current != (name, revision, profile, "running", job_token):
                    continue
                if error or vec is None:
                    fail_updates.append((error or "encoding failed", item_id, slot))
                else:
                    vec_inserts.append((item_id, slot, revision, profile, vec.tobytes()))
                    done_updates.append((item_id, slot))
                    faiss_ids.append(int(item_id))
                    faiss_vecs.append(vec)
            if vec_inserts:
                self.db.executemany(
                    "INSERT OR REPLACE INTO vectors(item_id, slot, revision, profile, value) VALUES (?, ?, ?, ?, ?)",
                    vec_inserts,
                )
            if done_updates:
                self.db.executemany("UPDATE jobs SET state='done', error='' WHERE item_id=? AND slot=?", done_updates)
            if fail_updates:
                self.db.executemany("UPDATE jobs SET state='failed', error=? WHERE item_id=? AND slot=?", fail_updates)

        if faiss_ids and slot in self._indexes:
            self._indexes[slot].upsert_batch(faiss_ids, np.stack(faiss_vecs))

    def process_one(self) -> bool:
        return self._run_visual_batch(1) > 0

    def maybe_checkpoint(self):
        with self.lock:
            self._batches_since_checkpoint = 0
            try:
                self.db.execute("PRAGMA wal_checkpoint(PASSIVE)")
            except Exception:
                pass

    def process_batch(self) -> int:
        processed = self._process_metadata_batch()
        processed += self._run_visual_batch(self.batch_size)
        if processed > 0:
            self._batches_since_checkpoint += 1
            if self._batches_since_checkpoint >= 10:
                self.maybe_checkpoint()
        return processed

    def status(self):
        with self.lock:
            active_slots = list(self._encoders.keys())
            if active_slots:
                placeholders = ",".join("?" for _ in active_slots)
                counts = dict(
                    self.db.execute(
                        f"SELECT state, count(*) FROM jobs WHERE slot IN ({placeholders}) GROUP BY state",
                        active_slots,
                    )
                )
                errors = [
                    {"item_id": item_id, "error": error}
                    for item_id, error in self.db.execute(
                        f"SELECT item_id, error FROM jobs WHERE state='failed' AND slot IN ({placeholders}) ORDER BY item_id LIMIT 20",
                        active_slots,
                    )
                ]
            else:
                counts = {}
                errors = []
            paused = self.db.execute("SELECT value FROM identity WHERE key='paused'").fetchone()[0] == "1"
            profiles = {}
            for slot, enc in self._encoders.items():
                slot_counts = dict(
                    self.db.execute("SELECT state, count(*) FROM jobs WHERE slot=? GROUP BY state", (slot,))
                )
                profiles[slot] = {
                    "profile": enc.profile,
                    "dim": enc.dimension,
                    "indexed": self._indexes[slot].ntotal if slot in self._indexes else 0,
                    "jobs": slot_counts,
                }
            if self.potion_encoder is not None:
                profiles["potion"] = {
                    "profile": self.potion_encoder.profile,
                    "dim": self.potion_encoder.dimension,
                    "indexed": self._indexes["potion"].ntotal if "potion" in self._indexes else 0,
                }
            models_loaded = [s for s, enc in self._encoders.items() if getattr(enc, "is_loaded", False)]
            if self.potion_encoder is not None and getattr(self.potion_encoder, "is_loaded", False):
                models_loaded.append("potion")
            if self.bge_reranker is not None and getattr(self.bge_reranker, "is_loaded", False):
                models_loaded.append("bge")
            primary_slot = self._primary_visual_slot()
            primary_encoder = self._encoders[primary_slot] if primary_slot is not None else self.potion_encoder
            return {
                "catalog_id": self.catalog_id,
                "catalog_fingerprint": hashlib.sha256(self.catalog_id.encode("utf-8")).hexdigest(),
                "profile": primary_encoder.profile if primary_encoder is not None else "",
                "device_active": self.device,
                "profiles": profiles,
                "models_loaded": models_loaded,
                "jobs": counts,
                "paused": paused,
                "errors": errors,
            }

    def set_paused(self, paused: bool):
        with self.lock, self.db:
            self.db.execute("UPDATE identity SET value=? WHERE key='paused'", ("1" if paused else "0",))

    def retry_failed(self):
        active_slots = list(self._encoders.keys())
        if not active_slots:
            return 0
        placeholders = ",".join("?" for _ in active_slots)
        with self.lock, self.db:
            result = self.db.execute(
                f"UPDATE jobs SET state='pending', error='' WHERE state='failed' AND slot IN ({placeholders})",
                active_slots,
            )
            return result.rowcount

    def _visual_search_slot(self) -> str:
        slot = self._primary_visual_slot()
        if slot is None or slot not in self._indexes:
            raise KeyError("no visual encoder is available for similarity search")
        return slot

    def search_item(self, item_id: int, top_k: int, allowed_ids=None):
        slot = self._visual_search_slot()
        query = self._indexes[slot].reconstruct(item_id)
        if query is None:
            raise KeyError("item is not indexed for current model")
        return self.search_vector(query, top_k, allowed_ids)

    def search_vector(self, query, top_k: int, allowed_ids=None):
        if not 1 <= top_k <= 1000:
            raise ValueError("top_k must be between 1 and 1000")
        slot = self._visual_search_slot()
        q = unit_vector(query, self._encoders[slot].dimension)
        hits = self._indexes[slot].search(q, top_k, allowed_ids)
        hits.sort(key=lambda h: (-h[1], h[0]))
        return [{"item_id": iid, "score": score} for iid, score in hits[:top_k]]

    def search_text(self, query: str, top_k: int = 200, mode: str = "hybrid", allowed_ids=None) -> dict:
        if not 1 <= top_k <= 500:
            raise ValueError("top_k must be between 1 and 500")
        if not query or not query.strip():
            return {"hits": [], "clip_count": 0, "meta_count": 0, "reranked": False}
        allowed_set = None if allowed_ids is None else {int(i) for i in allowed_ids if int(i) > 0}
        if allowed_set is not None and not allowed_set:
            return {"hits": [], "clip_count": 0, "meta_count": 0, "reranked": False}

        clip_hits: list[tuple[int, float]] = []
        clip_enc = self._encoders.get("clip")
        clip_idx = self._indexes.get("clip")
        if mode in ("hybrid", "clip") and clip_enc is not None and clip_idx is not None and clip_idx.ntotal > 0:
            q_vec = clip_enc.encode_text(query)
            candidate_k = min(max(top_k * 3, 250), clip_idx.ntotal)
            raw = clip_idx.search(q_vec, candidate_k, allowed_ids=allowed_set)
            if raw:
                sample_vals = np.array([s for _, s in raw], dtype=np.float32)
                if sample_vals.size < 50:
                    sample_vals = clip_idx.sample_scores(q_vec, sample_size=256)
                top_score = raw[0][1]
                mean_val = float(sample_vals.mean()) if sample_vals.size else 0.0
                std_val = float(sample_vals.std()) if sample_vals.size else 0.0
                spread_ok = sample_vals.size < 50 or top_score >= 0.40
                for iid, score in raw:
                    if score < 0.25 or score < (top_score - 0.06):
                        continue
                    if not spread_ok and score < (mean_val + 1.5 * std_val):
                        continue
                    clip_hits.append((iid, score))
                clip_hits = clip_hits[:top_k]

        meta_hits: list[tuple[int, float, float | None]] = []
        reranked = False
        potion_idx = self._indexes.get("potion")
        if mode in ("hybrid", "meta") and self.potion_encoder is not None and potion_idx is not None and potion_idx.ntotal > 0:
            p_vec = self.potion_encoder.encode_texts([query])[0]
            candidate_k = min(max(top_k, 60), potion_idx.ntotal)
            raw_meta = [(iid, s) for iid, s in potion_idx.search(p_vec, candidate_k, allowed_ids=allowed_set) if s >= 0.25]
            if raw_meta:
                max_potion = raw_meta[0][1]
                use_bge = (
                    self.bge_reranker is not None
                    and (getattr(self.bge_reranker, "device", "cpu") == "cuda" or max_potion >= 0.30)
                )
                if use_bge:
                    top_m = raw_meta[:40]
                    placeholders = ",".join("?" for _ in top_m)
                    with self.lock:
                        doc_map = dict(
                            self.db.execute(
                                f"SELECT item_id, meta_text FROM meta_docs WHERE item_id IN ({placeholders})",
                                [iid for iid, _ in top_m],
                            ).fetchall()
                        )
                    rerank_items = [(iid, p_score, doc_map.get(iid, "")) for iid, p_score in top_m if doc_map.get(iid)]
                    if rerank_items:
                        bge_scores = self.bge_reranker.rerank(query, [x[2] for x in rerank_items], max_pairs=40)
                        reranked = True
                        for (iid, p_score, _), b_score in zip(rerank_items, bge_scores):
                            if b_score >= 0.35:
                                meta_hits.append((iid, p_score, b_score))
                        meta_hits.sort(key=lambda x: (-(x[2] or 0.0), -x[1], x[0]))
                else:
                    for iid, p_score in raw_meta:
                        if p_score >= 0.38:
                            meta_hits.append((iid, p_score, None))

        fused: dict[int, dict] = {}
        for rank, (iid, c_score) in enumerate(clip_hits, start=1):
            entry = fused.setdefault(
                iid, {"item_id": iid, "score": 0.0, "clip_score": None, "meta_score": None, "rerank_score": None, "sources": []}
            )
            entry["score"] += 1.0 / (60.0 + rank)
            entry["clip_score"] = c_score
            entry["sources"].append("clip")
        for rank, (iid, m_score, r_score) in enumerate(meta_hits, start=1):
            entry = fused.setdefault(
                iid, {"item_id": iid, "score": 0.0, "clip_score": None, "meta_score": None, "rerank_score": None, "sources": []}
            )
            entry["score"] += 1.0 / (60.0 + rank)
            entry["meta_score"] = m_score
            entry["rerank_score"] = r_score
            entry["sources"].append("meta")

        ordered = sorted(
            fused.values(),
            key=lambda h: (-h["score"], -(h["clip_score"] or 0.0), -(h["rerank_score"] or 0.0), h["item_id"]),
        )[:top_k]
        return {
            "hits": ordered,
            "clip_count": len(clip_hits),
            "meta_count": len(meta_hits),
            "reranked": reranked,
        }

    def close(self):
        with self.lock:
            self.db.close()
            self._owner_file.close()
