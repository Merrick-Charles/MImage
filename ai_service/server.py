"""Authenticated loopback-only sidecar server."""
from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import socket
import threading
from contextlib import asynccontextmanager
from pathlib import Path

from fastapi import Depends, FastAPI, Header, HTTPException
from pydantic import BaseModel, Field

from .engine import (
    BgeReranker,
    ChineseClipEncoder,
    DinoEncoder,
    PotionEncoder,
    Sidecar,
    resolve_device,
    resolve_weight_file,
    source_revision,
)


class Item(BaseModel):
    item_id: int = Field(gt=0)
    path: str
    revision: str = Field(min_length=1, max_length=512)
    meta_text: str | None = None


class Batch(BaseModel):
    items: list[Item] = Field(max_length=500)


class DeleteBatch(BaseModel):
    item_ids: list[int] = Field(max_length=500)


class Search(BaseModel):
    item_id: int = Field(gt=0)
    top_k: int = Field(default=20, ge=1, le=1000)
    allowed_ids: list[int] | None = None


class ImageSearch(BaseModel):
    path: str
    top_k: int = Field(default=20, ge=1, le=1000)
    allowed_ids: list[int] | None = None


class TextSearch(BaseModel):
    query: str = Field(min_length=1, max_length=512)
    top_k: int = Field(default=200, ge=1, le=500)
    mode: str = Field(default="hybrid", pattern="^(hybrid|clip|meta)$")
    allowed_ids: list[int] | None = None


def make_app(sidecar: Sidecar, token: str, *, device_requested: str = "cpu") -> FastAPI:
    if len(token) < 32:
        raise ValueError("AI_SERVICE_TOKEN must be at least 32 characters")
    stop = threading.Event()
    wake = threading.Event()

    def worker():
        while not stop.is_set():
            try:
                processed = sidecar.process_batch()
            except Exception:
                # Database errors should not create a tight retry loop.
                processed = 0
            if processed <= 0:
                if sidecar.bge_reranker is not None:
                    try:
                        sidecar.bge_reranker.maybe_unload_idle()
                    except Exception:
                        pass
                wake.wait(1)
                wake.clear()

    @asynccontextmanager
    async def lifespan(app):
        thread = threading.Thread(target=worker, name="mimage-ai-index", daemon=True)
        thread.start()
        yield
        stop.set()
        wake.set()
        thread.join(timeout=30)
        # If inference is still finishing, do not close a connection in use.
        if not thread.is_alive():
            sidecar.close()

    def authenticate(authorization: str = Header(default="")):
        if not hmac.compare_digest(authorization, "Bearer " + token):
            raise HTTPException(status_code=401, detail="unauthorized")

    def check_catalog(x_mimage_catalog_fingerprint: str | None = Header(default=None)):
        expected = hashlib.sha256(sidecar.catalog_id.encode("utf-8")).hexdigest()
        if x_mimage_catalog_fingerprint is not None:
            candidate = x_mimage_catalog_fingerprint
            if (
                len(candidate) != 64
                or any(c not in "0123456789abcdef" for c in candidate)
                or not hmac.compare_digest(candidate, expected)
            ):
                raise HTTPException(status_code=409, detail="catalog identity changed")

    app = FastAPI(
        lifespan=lifespan,
        docs_url=None,
        redoc_url=None,
        openapi_url=None,
        dependencies=[Depends(authenticate), Depends(check_catalog)],
    )

    @app.get("/health")
    def health():
        return {"service": "mimagenew-ai", "version": 1, "catalog_guard_version": 1}

    @app.get("/status")
    def status():
        data = sidecar.status()
        data["device_requested"] = device_requested
        return data

    @app.post("/jobs/pause")
    def pause():
        sidecar.set_paused(True)
        return {"paused": True}

    @app.post("/jobs/resume")
    def resume():
        sidecar.set_paused(False)
        wake.set()
        return {"paused": False}

    @app.post("/jobs/retry-failed")
    def retry_failed():
        count = sidecar.retry_failed()
        wake.set()
        return {"retried": count}

    @app.post("/items/batch-upsert")
    def upsert(batch: Batch):
        outcomes = sidecar.enqueue_batch(
            [
                {
                    "item_id": item.item_id,
                    "path": item.path,
                    "revision": item.revision,
                    "meta_text": item.meta_text,
                }
                for item in batch.items
            ]
        )
        wake.set()
        return {"items": outcomes}

    @app.post("/items/batch-delete")
    def delete(batch: DeleteBatch):
        deleted = sidecar.delete_batch(batch.item_ids)
        return {"deleted": deleted}

    @app.post("/search/item")
    def search(request: Search):
        try:
            hits = sidecar.search_item(request.item_id, request.top_k, request.allowed_ids)
            return {"catalog_id": sidecar.catalog_id, "profile": sidecar.encoder.profile, "hits": hits}
        except KeyError as exc:
            raise HTTPException(status_code=404, detail=str(exc)) from exc

    @app.post("/search/image")
    def search_image(request: ImageSearch):
        from PIL import Image, ImageOps

        path = Path(request.path)
        if not path.is_absolute():
            raise HTTPException(status_code=400, detail="absolute image path required")
        try:
            stamp = source_revision(path)
            encoder = sidecar.encoder
            if hasattr(encoder, "encode"):
                vector = encoder.encode(path)
            else:
                with Image.open(path) as image:
                    rgb = ImageOps.exif_transpose(image).convert("RGB")
                vector = encoder.encode_pil_batch([rgb])[0]
            if source_revision(path) != stamp:
                raise ValueError("image changed during encoding")
            hits = sidecar.search_vector(vector, request.top_k, request.allowed_ids)
            return {"catalog_id": sidecar.catalog_id, "profile": encoder.profile, "hits": hits}
        except Image.DecompressionBombError as exc:
            raise HTTPException(status_code=413, detail=str(exc)) from exc
        except (KeyError, OSError, ValueError) as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc

    @app.post("/search/text")
    def search_text(request: TextSearch):
        try:
            result = sidecar.search_text(request.query, request.top_k, request.mode, request.allowed_ids)
            return {"catalog_id": sidecar.catalog_id, **result}
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc)) from exc

    return app


def _has_weights(model_dir: Path | None) -> bool:
    if model_dir is None or not model_dir.is_dir():
        return False
    try:
        resolve_weight_file(model_dir)
        return True
    except FileNotFoundError:
        return False


def build_argument_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser()
    parser.add_argument("--catalog-id", required=True)
    parser.add_argument("--sidecar", type=Path, required=True)
    parser.add_argument("--model-dir", type=Path, default=None)
    parser.add_argument("--projection-dir", type=Path, default=None)
    parser.add_argument("--clip-model-dir", type=Path, default=None)
    parser.add_argument("--potion-model-dir", type=Path, default=None)
    parser.add_argument("--bge-model-dir", type=Path, default=None)
    parser.add_argument("--legacy-ai-root", type=Path, default=None)
    parser.add_argument("--device", choices=("auto", "cpu", "cuda"), default="cpu")
    parser.add_argument("--port", type=int, default=0)
    parser.add_argument("--ready-json", action="store_true", help="announce the bound loopback port on stdout")
    return parser


def main():
    parser = build_argument_parser()
    args = parser.parse_args()
    token = os.environ.get("AI_SERVICE_TOKEN", "")
    if len(token) < 32:
        parser.error("set AI_SERVICE_TOKEN to a random secret of at least 32 characters")
    os.environ.update(HF_HUB_OFFLINE="1", TRANSFORMERS_OFFLINE="1", TOKENIZERS_PARALLELISM="false")

    active_device = resolve_device(args.device)
    has_dino = _has_weights(args.model_dir)
    if has_dino and (
        args.projection_dir is None
        or not (args.projection_dir / "image-projection-weight.npy").is_file()
        or not (args.projection_dir / "image-projection-bias.npy").is_file()
    ):
        parser.error("--projection-dir with image projection weights is required when --model-dir has DINO weights")
    dino = DinoEncoder(args.model_dir, args.projection_dir, active_device) if has_dino else None
    clip = ChineseClipEncoder(args.clip_model_dir, active_device) if _has_weights(args.clip_model_dir) else None
    potion = PotionEncoder(args.potion_model_dir) if _has_weights(args.potion_model_dir) else None
    bge = BgeReranker(args.bge_model_dir, active_device) if _has_weights(args.bge_model_dir) else None
    if dino is None and clip is None and potion is None:
        parser.error("at least one valid model (--model-dir, --clip-model-dir, or --potion-model-dir) is required")

    # Sidecar opens WAL DB, migrates legacy vectors, and hydrates FAISS BEFORE heavy model weights load lazily.
    sidecar = Sidecar(
        args.sidecar,
        args.catalog_id,
        dino,
        clip_encoder=clip,
        potion_encoder=potion,
        bge_reranker=bge,
        device=active_device,
        legacy_ai_root=args.legacy_ai_root,
    )
    import uvicorn

    app = make_app(sidecar, token, device_requested=args.device)
    primary = dino or clip or potion
    # Bind the requested port in this process so there is no free-port reservation race.
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
        listener.bind(("127.0.0.1", args.port))
        listener.listen(128)
        if args.ready_json:
            print(
                "MIMAGE_AI_READY "
                + json.dumps(
                    {
                        "port": listener.getsockname()[1],
                        "catalog_id": args.catalog_id,
                        "profile": primary.profile,
                        "device_requested": args.device,
                        "device_active": active_device,
                    }
                ),
                flush=True,
            )
        uvicorn.Server(uvicorn.Config(app, log_level="info")).run(sockets=[listener])


if __name__ == "__main__":
    main()
