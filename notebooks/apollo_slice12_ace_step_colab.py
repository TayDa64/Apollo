#!/usr/bin/env python3
"""Apollo Slice 12 — Apache-2.0 ACE-Step Neural Stem Server (Colab Pro / Local NVIDIA GPU).

Exposes an HTTP server speaking Apollo's frozen ``neural_stem_v1`` contract:
  - ``GET  /health``             -> truthful device, model, license & readiness probe
  - ``POST /v1/stems/generate``  -> bar-aligned, BPM-locked audio stem generation

Commercial-safe weights:
  - ACE-Step v1 (``ACE-Step/ACE-Step-v1-3.5B``) is released under **Apache-2.0**.

---------------------------------------------------------------------------
Quickstart 1 — Local NVIDIA GPU (8 GB+ VRAM recommended)
---------------------------------------------------------------------------
    pip install fastapi uvicorn pydantic soundfile
    pip install git+https://github.com/ace-step/ACE-Step.git
    python notebooks/apollo_slice12_ace_step_colab.py --host 127.0.0.1 --port 8790

Then in Apollo Desktop -> Setup -> Neural Stems:
    Backend:      Local GPU (ACE-Step)
    Endpoint URL: http://127.0.0.1:8790
    Model ID:     ace-step-v1

---------------------------------------------------------------------------
Quickstart 2 — Google Colab Pro GPU (T4 / L4 / A100) + Tunnel
---------------------------------------------------------------------------
In a Colab GPU runtime cell:

    !pip -q install fastapi uvicorn pydantic soundfile pyngrok
    !pip -q install git+https://github.com/ace-step/ACE-Step.git

Option A (cloudflared — no account required):
    !wget -q https://github.com/cloudflare/cloudflared/releases/latest/download/cloudflared-linux-amd64 -O /usr/local/bin/cloudflared
    !chmod +x /usr/local/bin/cloudflared
    # Run server in background, then expose port 8790:
    !python apollo_slice12_ace_step_colab.py --host 0.0.0.0 --port 8790 --api-key "my-secret-token" &
    !cloudflared tunnel --url http://127.0.0.1:8790

Option B (ngrok):
    from pyngrok import ngrok
    ngrok.set_auth_token("YOUR_NGROK_TOKEN")
    public_url = ngrok.connect(8790).public_url
    print("Paste into Apollo Setup -> Neural Stems -> Endpoint URL:", public_url)

Then in Apollo Desktop -> Setup -> Neural Stems:
    Backend:      Colab Tunnel (ACE-Step)
    Endpoint URL: https://<your-tunnel-url>
    API Key:      my-secret-token   (optional, matches --api-key)
    Model ID:     ace-step-v1
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import os
import secrets
import tempfile
import time
from pathlib import Path
from typing import Any, Dict, Literal, Optional


NEURAL_STEM_CONTRACT_VERSION = "neural_stem_v1"
DEFAULT_MODEL_ID = "ace-step-v1"
DEFAULT_CHECKPOINT_REPO = "ACE-Step/ACE-Step-v1-3.5B"
DEFAULT_LICENSE_ID = "Apache-2.0"

STEM_ROLE_STYLE_HINTS: Dict[str, str] = {
    "lead": "expressive solo lead melody, clear front-of-mix articulation, musical phrasing with rests",
    "strings": "lush acoustic orchestral string section swell, warm bowing dynamics, natural room air",
    "pad": "evolving lush atmospheric pad texture, wide stereo warmth, smooth harmonic glue",
    "brass": "authentic warm studio brass horn section stabs and swells, crisp breath articulation",
    "vocal_texture": "ethereal wordless vocal chop texture and airy choir harmonies, soulful ambience",
    "guitar": "organic expressive guitar phrasing, realistic fret and pick nuance, locked pocket",
    "solo": "virtuosic expressive instrumental solo improvisation, dynamic phrasing, spotlight tone",
}


def build_ace_step_caption(payload: Dict[str, Any]) -> str:
    """Compose a musical, BPM/key-locked ACE-Step conditioning prompt from ``neural_stem_v1``."""
    role = str(payload.get("role", "lead")).strip()
    user_prompt = str(payload.get("prompt", "")).strip()
    genre = str(payload.get("genre", "")).strip()
    bpm = float(payload.get("bpm", 120.0))
    key = str(payload.get("key", "C")).strip()
    mode = str(payload.get("mode", "minor")).strip()
    role_hint = STEM_ROLE_STYLE_HINTS.get(role, f"isolated {role} stem")

    parts = [
        f"isolated {role} instrumental stem",
        role_hint,
        user_prompt,
    ]
    if genre:
        parts.append(f"{genre} style")
    parts.append(f"{bpm:.1f} BPM")
    parts.append(f"key of {key} {mode}")
    parts.append("clean dry-to-studio mix, no drums unless requested, tempo locked")
    return ", ".join(p for p in parts if p)


class AceStepRuntime:
    """Lazy wrapper around Apache-2.0 ``ACEStepPipeline`` with truthful availability reporting."""

    def __init__(
        self,
        *,
        model_id: str = DEFAULT_MODEL_ID,
        checkpoint_dir: str = "",
        dtype: str = "bfloat16",
        cpu_offload: bool = False,
        infer_steps: int = 27,
    ) -> None:
        self.model_id = model_id or DEFAULT_MODEL_ID
        self.checkpoint_dir = checkpoint_dir
        self.dtype = dtype
        self.cpu_offload = cpu_offload
        self.infer_steps = max(8, int(infer_steps))
        self.license_id = DEFAULT_LICENSE_ID
        self._pipeline: Any = None
        self._load_error: str = ""
        self._device: str = self._detect_device()

    def _detect_device(self) -> str:
        try:
            import torch  # type: ignore[import-not-found]

            if torch.cuda.is_available():
                name = torch.cuda.get_device_name(0)
                return f"cuda:0 ({name})"
            if hasattr(torch.backends, "mps") and torch.backends.mps.is_available():
                return "mps"
            return "cpu"
        except Exception:
            return "unavailable"

    def _check_packages(self) -> Optional[str]:
        try:
            import torch  # type: ignore[import-not-found]  # noqa: F401
        except ImportError:
            return "PyTorch is not installed. Install torch with CUDA support."
        try:
            import acestep.pipeline_ace_step  # type: ignore[import-not-found]  # noqa: F401
        except ImportError:
            return (
                "ACE-Step package is not installed. Run: "
                "pip install git+https://github.com/ace-step/ACE-Step.git"
            )
        return None

    def load(self) -> None:
        """Load the ACE-Step pipeline into GPU/CPU memory."""
        missing = self._check_packages()
        if missing:
            self._load_error = missing
            return
        try:
            from acestep.pipeline_ace_step import ACEStepPipeline  # type: ignore[import-not-found]

            self._pipeline = ACEStepPipeline(
                checkpoint_dir=self.checkpoint_dir,
                dtype=self.dtype,
                torch_compile=False,
                cpu_offload=self.cpu_offload,
            )
            if hasattr(self._pipeline, "load_checkpoint"):
                self._pipeline.load_checkpoint(self.checkpoint_dir or None)
            self._load_error = ""
        except Exception as exc:
            self._pipeline = None
            self._load_error = f"Failed to initialize ACEStepPipeline: {exc}"

    def health_dict(self) -> Dict[str, Any]:
        missing = self._check_packages()
        if missing:
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "status": "unavailable",
                "available": False,
                "model_id": self.model_id,
                "license_id": self.license_id,
                "device": self._device,
                "reason": missing,
            }
        if self._load_error:
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "status": "unavailable",
                "available": False,
                "model_id": self.model_id,
                "license_id": self.license_id,
                "device": self._device,
                "reason": self._load_error,
            }
        return {
            "schema_version": NEURAL_STEM_CONTRACT_VERSION,
            "status": "ok",
            "available": True,
            "model_id": self.model_id,
            "license_id": self.license_id,
            "device": self._device,
            "reason": (
                "ACE-Step pipeline loaded and ready."
                if self._pipeline is not None
                else "ACE-Step packages verified; pipeline will initialize on first request."
            ),
        }

    def generate_wav_bytes(self, payload: Dict[str, Any]) -> bytes:
        """Run ACE-Step inference and return verified PCM WAV bytes."""
        if self._pipeline is None:
            self.load()
        if self._pipeline is None:
            raise RuntimeError(self._load_error or "ACE-Step pipeline is not available.")

        caption = build_ace_step_caption(payload)
        duration_seconds = float(payload.get("duration_seconds", 16.0))
        guidance_scale = float(payload.get("guidance_scale", 7.5))
        seed_raw = payload.get("seed")
        if seed_raw is None:
            digest = hashlib.sha256(f"{caption}:{duration_seconds}".encode("utf-8")).hexdigest()
            seed = int(digest[:8], 16)
        else:
            seed = int(seed_raw)

        cond_b64 = payload.get("conditioning_audio_base64")
        mix_level = float(payload.get("conditioning_mix_level", 0.7))

        with tempfile.TemporaryDirectory(prefix="apollo_acestep_") as tmp_dir:
            out_wav = Path(tmp_dir) / "generated_stem.wav"
            cond_wav_path: Optional[str] = None
            if isinstance(cond_b64, str) and cond_b64.strip():
                cond_file = Path(tmp_dir) / "conditioning_bed.wav"
                cond_file.write_bytes(base64.b64decode(cond_b64))
                cond_wav_path = str(cond_file)

            kwargs: Dict[str, Any] = {
                "audio_duration": duration_seconds,
                "prompt": caption,
                "lyrics": "[instrumental]",
                "infer_step": self.infer_steps,
                "guidance_scale": guidance_scale,
                "manual_seeds": [seed],
                "save_path": str(out_wav),
            }
            if cond_wav_path is not None:
                # Audio-to-audio rhythmic & harmonic conditioning against Apollo's bed WAV.
                kwargs["task"] = "audio2audio"
                kwargs["ref_audio_input"] = cond_wav_path
                kwargs["ref_audio_strength"] = max(0.1, min(0.95, mix_level))

            result = self._pipeline(**kwargs)

            if out_wav.is_file() and out_wav.stat().st_size >= 44:
                return out_wav.read_bytes()

            # Some ACE-Step versions return a list of saved output paths.
            if isinstance(result, (list, tuple)) and result:
                candidate = Path(str(result[0]))
                if candidate.is_file():
                    return candidate.read_bytes()

            raise RuntimeError("ACE-Step pipeline completed without producing a WAV file.")


def create_app(
    runtime: AceStepRuntime,
    *,
    expected_api_key: str = "",
) -> Any:
    """Create the FastAPI application speaking ``neural_stem_v1``."""
    from fastapi import FastAPI, Header, HTTPException  # type: ignore[import-not-found]
    from pydantic import BaseModel, ConfigDict, Field

    class StemGenerateBody(BaseModel):
        model_config = ConfigDict(extra="forbid")

        schema_version: Literal["neural_stem_v1"] = NEURAL_STEM_CONTRACT_VERSION
        request_id: str = Field(default="", max_length=128)
        role: Literal["lead", "strings", "pad", "brass", "vocal_texture", "guitar", "solo"]
        prompt: str = Field(..., min_length=1, max_length=2000)
        genre: str = Field(default="", max_length=128)
        bpm: float = Field(default=120.0, ge=30.0, le=240.0)
        key: str = Field(default="C", min_length=1, max_length=16)
        mode: str = Field(default="minor", min_length=1, max_length=32)
        start_bar: int = Field(default=1, ge=1)
        duration_bars: int = Field(default=8, ge=1, le=128)
        duration_seconds: float = Field(default=16.0, gt=0.0, le=600.0)
        conditioning_audio_path: Optional[str] = None
        conditioning_audio_base64: Optional[str] = None
        conditioning_mix_level: float = Field(default=0.7, ge=0.0, le=1.0)
        seed: Optional[int] = None
        sample_rate: int = Field(default=44100, ge=8000, le=192000)
        guidance_scale: float = Field(default=7.5, ge=0.0, le=30.0)

    def _check_auth(authorization: Optional[str]) -> None:
        if not expected_api_key:
            return
        token = ""
        if authorization and authorization.lower().startswith("bearer "):
            token = authorization[7:].strip()
        if not token or not secrets.compare_digest(token, expected_api_key):
            raise HTTPException(status_code=401, detail="Invalid or missing Bearer API key.")

    app = FastAPI(
        title="Apollo Slice 12 — ACE-Step Neural Stem Server",
        version="1.0.0",
        description="Apache-2.0 ACE-Step server speaking Apollo neural_stem_v1.",
    )

    @app.get("/health")
    def health(authorization: Optional[str] = Header(default=None)) -> Dict[str, Any]:
        _check_auth(authorization)
        return runtime.health_dict()

    @app.post("/v1/stems/generate")
    def generate_stem(
        body: StemGenerateBody,
        authorization: Optional[str] = Header(default=None),
    ) -> Dict[str, Any]:
        _check_auth(authorization)
        t0 = time.perf_counter()
        health_info = runtime.health_dict()
        if not health_info.get("available"):
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "unavailable",
                "role": body.role,
                "bpm": body.bpm,
                "start_bar": body.start_bar,
                "model_id": runtime.model_id,
                "license_id": runtime.license_id,
                "latency_ms": round((time.perf_counter() - t0) * 1000.0, 2),
                "error_message": str(health_info.get("reason") or "ACE-Step runtime unavailable."),
            }

        try:
            wav_bytes = runtime.generate_wav_bytes(body.model_dump(mode="python"))
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "ok",
                "role": body.role,
                "audio_wav_base64": base64.b64encode(wav_bytes).decode("ascii"),
                "sample_rate": body.sample_rate,
                "duration_seconds": body.duration_seconds,
                "bpm": body.bpm,
                "start_bar": body.start_bar,
                "model_id": runtime.model_id,
                "license_id": runtime.license_id,
                "latency_ms": round((time.perf_counter() - t0) * 1000.0, 2),
                "error_message": "",
            }
        except Exception as exc:
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "error",
                "role": body.role,
                "bpm": body.bpm,
                "start_bar": body.start_bar,
                "model_id": runtime.model_id,
                "license_id": runtime.license_id,
                "latency_ms": round((time.perf_counter() - t0) * 1000.0, 2),
                "error_message": str(exc),
            }

    return app


def parse_args(argv: Optional[list[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run Apollo's Apache-2.0 ACE-Step neural_stem_v1 HTTP server (Colab / Local GPU)."
    )
    parser.add_argument("--host", default="127.0.0.1", help="Bind address (use 0.0.0.0 on Colab).")
    parser.add_argument("--port", type=int, default=8790, help="HTTP port (default: 8790).")
    parser.add_argument("--model-id", default=DEFAULT_MODEL_ID, help="Reported model_id.")
    parser.add_argument(
        "--checkpoint-dir",
        default=os.environ.get("ACE_STEP_CHECKPOINT_DIR", ""),
        help="Optional local directory for ACE-Step weights (downloads HuggingFace Apache-2.0 weights if empty).",
    )
    parser.add_argument(
        "--dtype",
        default="bfloat16",
        choices=("bfloat16", "float16", "float32"),
        help="Inference precision (default: bfloat16).",
    )
    parser.add_argument(
        "--infer-steps",
        type=int,
        default=27,
        help="Diffusion steps (27 is fast & crisp on T4/L4/RTX).",
    )
    parser.add_argument(
        "--cpu-offload",
        action="store_true",
        help="Enable CPU offload for 8 GB GPUs.",
    )
    parser.add_argument(
        "--preload",
        action="store_true",
        help="Load ACE-Step checkpoint eagerly at startup instead of on first request.",
    )
    parser.add_argument(
        "--api-key",
        default=os.environ.get("APOLLO_STEM_SERVER_API_KEY", ""),
        help="Optional Bearer token required on /health and /v1/stems/generate.",
    )
    return parser.parse_args(argv)


def main(argv: Optional[list[str]] = None) -> int:
    args = parse_args(argv)
    try:
        import uvicorn  # type: ignore[import-not-found]
    except ImportError:
        print("Missing uvicorn/fastapi. Install with: pip install fastapi uvicorn pydantic")
        return 1

    runtime = AceStepRuntime(
        model_id=args.model_id,
        checkpoint_dir=args.checkpoint_dir,
        dtype=args.dtype,
        cpu_offload=bool(args.cpu_offload),
        infer_steps=args.infer_steps,
    )
    if args.preload:
        runtime.load()

    app = create_app(runtime, expected_api_key=str(args.api_key or "").strip())
    uvicorn.run(app, host=args.host, port=int(args.port), log_level="info")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
