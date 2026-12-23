import ctypes
import gc
import json
import os
import tempfile
import unittest
import warnings
from pathlib import Path

from PIL import Image, ImageDraw
import psutil
import torch

from ai_service.engine import (
    BgeReranker,
    ChineseClipEncoder,
    DinoEncoder,
    PotionEncoder,
    Sidecar,
    resolve_device,
)


def _find_dir(local: Path, roaming: Path) -> Path:
    return local if local.is_dir() else roaming


class RealModelSmokeTests(unittest.TestCase):
    def setUp(self):
        warnings.simplefilter("ignore", category=DeprecationWarning)
        warnings.simplefilter("ignore", category=ResourceWarning)
    def test_real_clip_potion_bge_pipeline(self):
        root = Path(__file__).resolve().parent.parent
        eagle = Path(os.environ.get("APPDATA", "")) / "Eagle" / "Plugins" / "ai-search" / "models"
        dino_dir = _find_dir(root / "models" / "facebook-dinov3-vitb16", eagle / "facebook-dinov3-vitb16")
        clip_dir = _find_dir(root / "models" / "chinese-clip-vit-base-patch16", eagle / "chinese-clip-vit-base-patch16")
        potion_dir = _find_dir(root / "models" / "potion-multilingual-128M", eagle / "potion-multilingual-128M")
        bge_dir = _find_dir(root / "models" / "bge-reranker-base", eagle / "bge-reranker-base")
        for d in (dino_dir, clip_dir, potion_dir, bge_dir):
            if not d.is_dir():
                self.skipTest(f"missing model dir: {d}")

        device = resolve_device("auto")
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            p_mtn = tmp_dir / "mountain_view.jpg"
            im = Image.new("RGB", (336, 336), (135, 190, 240))
            draw = ImageDraw.Draw(im)
            draw.polygon([(20, 320), (168, 70), (316, 320)], fill=(70, 90, 105))
            draw.polygon([(125, 145), (168, 70), (210, 145)], fill=(248, 250, 255))
            im.save(p_mtn, format="JPEG")

            p_flat = tmp_dir / "blank_doc.jpg"
            Image.new("RGB", (336, 336), (245, 245, 245)).save(p_flat, format="JPEG")

            sidecar = Sidecar(
                tmp_dir / "index.db",
                "smoke-catalog",
                DinoEncoder(dino_dir, root / "ai_service" / "assets", device=device),
                clip_encoder=ChineseClipEncoder(clip_dir, device=device),
                potion_encoder=PotionEncoder(potion_dir),
                bge_reranker=BgeReranker(bge_dir, device=device),
                device=device,
            )
            try:
                sidecar.enqueue_batch([
                    {"item_id": 1, "path": str(p_mtn), "revision": "1", "meta_text": "snow mountain peak alpine"},
                    {"item_id": 2, "path": str(p_flat), "revision": "1", "meta_text": "white background scan"},
                ])
                while sidecar.process_batch() > 0:
                    pass

                # 1. Positive retrieval for "mountain" and "山"
                res_en = sidecar.search_text("mountain", top_k=5, mode="hybrid")
                res_zh = sidecar.search_text("山", top_k=5, mode="hybrid")
                self.assertEqual(res_en["hits"][0]["item_id"], 1)
                self.assertEqual(res_zh["hits"][0]["item_id"], 1)
                self.assertIn("clip", res_en["hits"][0]["sources"])
                self.assertIn("meta", res_en["hits"][0]["sources"])
                self.assertTrue(res_en["reranked"])

                # 2. Absent-query rejection (unrelated query returns empty or excluded in meta/hybrid)
                res_absent_en = sidecar.search_text("submarine", top_k=5, mode="meta")
                res_absent_zh = sidecar.search_text("潜水艇", top_k=5, mode="meta")
                self.assertEqual(res_absent_en["hits"], [])
                self.assertEqual(res_absent_zh["hits"], [])
                res_absent_hybrid = sidecar.search_text("submarine", top_k=5, mode="hybrid")
                self.assertFalse(res_absent_hybrid["reranked"])
                self.assertEqual(res_absent_hybrid["meta_count"], 0)

                # 3. CPU vs CUDA compatibility verification and memory bounds
                gc.collect()
                if os.name == "nt":
                    try:
                        k32 = ctypes.windll.kernel32
                        psapi = ctypes.windll.psapi
                        k32.GetCurrentProcess.restype = ctypes.c_void_p
                        psapi.EmptyWorkingSet.argtypes = [ctypes.c_void_p]
                        psapi.EmptyWorkingSet(k32.GetCurrentProcess())
                    except Exception:
                        pass
                rss_mb = psutil.Process().memory_info().rss / (1024 * 1024)
                self.assertLess(rss_mb, 2600.0)
                if torch.cuda.is_available():
                    self.assertEqual(device, "cuda")
                    self.assertLess(torch.cuda.memory_allocated() / (1024 * 1024), 3000.0)
            finally:
                sidecar.close()

    def test_bge_cpu_fallback(self):
        root = Path(__file__).resolve().parent.parent
        eagle = Path(os.environ.get("APPDATA", "")) / "Eagle" / "Plugins" / "ai-search" / "models"
        bge_dir = _find_dir(root / "models" / "bge-reranker-base", eagle / "bge-reranker-base")
        if not bge_dir.is_dir():
            self.skipTest(f"missing bge model dir: {bge_dir}")

        bge_cpu = BgeReranker(bge_dir, device="cpu")
        scores = bge_cpu.rerank("mountain", ["snow mountain peak alpine", "white background scan"])
        self.assertEqual(len(scores), 2)
        self.assertGreater(scores[0], scores[1])
        self.assertGreater(scores[0], 0.85)
        self.assertLess(scores[1], 0.15)


if __name__ == "__main__":
    unittest.main()
