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
import inspect
import io
import math
import os
import secrets
import struct
import tempfile
import time
import wave
from pathlib import Path
from typing import Any, Dict, Literal, Optional, Tuple


NEURAL_STEM_CONTRACT_VERSION = "neural_stem_v1"
DEFAULT_MODEL_ID = "ace-step-v1"
DEFAULT_CHECKPOINT_REPO = "ACE-Step/ACE-Step-v1-3.5B"
DEFAULT_LICENSE_ID = "Apache-2.0"

DEFAULT_NEGATIVE_PROMPT = (
    "drums, drum kit, kick drum, snare, hi-hat, percussion, "
    "bassline, sub bass, full band mix, rhythm section, crowd noise"
)

ROLE_STRENGTH_BANDS: Dict[str, Tuple[float, float]] = {
    "pad": (0.28, 0.35),
    "strings": (0.28, 0.35),
    "lead": (0.30, 0.40),
    "solo": (0.30, 0.40),
    "vocal_texture": (0.30, 0.40),
    "guitar": (0.38, 0.45),
    "brass": (0.38, 0.45),
}

STEM_ROLE_STYLE_HINTS: Dict[str, str] = {
    "lead": (
        "isolated solo lead stem only, expressive solo lead melody, clear front-of-mix articulation, "
        "musical phrasing with rests, no drums, no percussion, no bass, no rhythm section"
    ),
    "strings": (
        "isolated solo strings stem only, lush acoustic orchestral string section swell, "
        "warm bowing dynamics, natural room air, no drums, no percussion, no bass, no rhythm section"
    ),
    "pad": (
        "isolated solo pad stem only, evolving lush atmospheric pad texture, wide stereo warmth, "
        "smooth harmonic glue, no drums, no percussion, no bass, no rhythm section"
    ),
    "brass": (
        "isolated solo brass stem only, authentic warm studio brass horn section stabs and swells, "
        "crisp breath articulation, no drums, no percussion, no bass, no rhythm section"
    ),
    "vocal_texture": (
        "isolated solo vocal texture stem only, ethereal wordless vocal chop texture and airy choir "
        "harmonies, soulful ambience, no drums, no percussion, no bass, no rhythm section"
    ),
    "guitar": (
        "isolated solo guitar stem only, organic expressive guitar phrasing, realistic fret and pick "
        "nuance, locked pocket, no drums, no percussion, no bass, no rhythm section"
    ),
    "solo": (
        "isolated solo instrumental stem only, virtuosic expressive instrumental solo improvisation, "
        "dynamic phrasing, spotlight tone, no drums, no percussion, no bass, no rhythm section"
    ),
}


def map_conditioning_strength(role: str, conditioning_mix_level: float = 0.7) -> float:
    """Map user ``conditioning_mix_level`` [0..1] into role-calibrated ACE-Step strength [0.18..0.52].

    Default ``0.7`` lands cleanly inside each role's low-bleed sweet spot:
    - ``pad`` / ``strings`` -> ``0.28..0.35``
    - ``lead`` / ``solo`` / ``vocal_texture`` -> ``0.30..0.40``
    - ``guitar`` / ``brass`` -> ``0.38..0.45``
    """
    lo, hi = ROLE_STRENGTH_BANDS.get(str(role or "").strip().lower(), (0.30, 0.40))
    mid = 0.5 * (lo + hi)
    try:
        mix = float(conditioning_mix_level)
        if not math.isfinite(mix):
            mix = 0.7
    except (TypeError, ValueError):
        mix = 0.7
    mix = max(0.0, min(1.0, mix))
    mapped = mid + (mix - 0.7) * 0.35
    return round(max(0.18, min(0.52, mapped)), 4)


def _inspect_wav_header(wav_bytes: bytes) -> Tuple[int, int, int, int]:
    """Return ``(nchannels, sampwidth, sample_rate, nframes)`` from WAV bytes."""
    with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
        return (
            reader.getnchannels(),
            reader.getsampwidth(),
            reader.getframerate(),
            reader.getnframes(),
        )


def _decode_pcm_float(raw_frames: bytes, sampwidth: int, sample_count: int) -> list[float]:
    if sampwidth == 2:
        vals = struct.unpack(f"<{sample_count}h", raw_frames[: sample_count * 2])
        return [v / 32768.0 for v in vals]
    if sampwidth == 4:
        vals = struct.unpack(f"<{sample_count}i", raw_frames[: sample_count * 4])
        return [v / 2147483648.0 for v in vals]
    if sampwidth == 3:
        mv = memoryview(raw_frames)
        return [
            int.from_bytes(mv[idx : idx + 3], byteorder="little", signed=True) / 8388608.0
            for idx in range(0, sample_count * 3, 3)
        ]
    if sampwidth == 1:
        return [(b - 128) / 128.0 for b in raw_frames[:sample_count]]
    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def _encode_pcm_float(samples: list[float], sampwidth: int) -> bytes:
    if sampwidth == 2:
        clamped = [max(-32767, min(32767, int(round(s * 32767.0)))) for s in samples]
        return struct.pack(f"<{len(clamped)}h", *clamped)
    if sampwidth == 4:
        max_i32 = 2147483647
        clamped = [max(-max_i32, min(max_i32, int(round(s * max_i32)))) for s in samples]
        return struct.pack(f"<{len(clamped)}i", *clamped)
    if sampwidth == 3:
        max_i24 = 8388607
        out = bytearray(len(samples) * 3)
        pos = 0
        for s in samples:
            val = max(-max_i24, min(max_i24, int(round(s * max_i24))))
            out[pos : pos + 3] = val.to_bytes(3, byteorder="little", signed=True)
            pos += 3
        return bytes(out)
    if sampwidth == 1:
        return bytes(max(0, min(255, int(round(s * 127.0)) + 128)) for s in samples)
    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def _conform_wav_rate_and_duration(
    wav_bytes: bytes,
    *,
    target_sample_rate: int,
    target_duration_seconds: float,
) -> Tuple[bytes, int, float]:
    """Ensure WAV matches ``target_sample_rate`` and ``target_duration_seconds``.

    Uses lazy optional ``scipy.signal.resample_poly`` / ``torchaudio.functional.resample``
    for rate conversion when installed, with a pure-stdlib linear interpolation fallback.
    """
    with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
        nchannels = reader.getnchannels()
        sampwidth = reader.getsampwidth()
        actual_sr = reader.getframerate()
        nframes = reader.getnframes()
        raw_frames = reader.readframes(nframes)

    frame_size = nchannels * sampwidth
    actual_frames = len(raw_frames) // frame_size
    if actual_frames <= 0:
        return wav_bytes, actual_sr, 0.0

    raw_frames = raw_frames[: actual_frames * frame_size]
    target_sr = int(target_sample_rate) if int(target_sample_rate) >= 8000 else actual_sr
    target_frames = (
        max(1, int(round(float(target_duration_seconds) * target_sr)))
        if math.isfinite(float(target_duration_seconds)) and float(target_duration_seconds) > 0.0
        else actual_frames
    )

    if actual_sr == target_sr and actual_frames == target_frames:
        return wav_bytes, actual_sr, actual_frames / float(actual_sr)

    if actual_sr != target_sr:
        resampled_frames = _resample_pcm_frames(
            raw_frames,
            nchannels=nchannels,
            sampwidth=sampwidth,
            src_sr=actual_sr,
            dst_sr=target_sr,
        )
        raw_frames = resampled_frames
        actual_frames = len(raw_frames) // frame_size
        actual_sr = target_sr

    if actual_frames > target_frames:
        raw_frames = raw_frames[: target_frames * frame_size]
        actual_frames = target_frames
    elif actual_frames < target_frames:
        missing = target_frames - actual_frames
        pad_byte = b"\x80" if sampwidth == 1 else b"\x00"
        raw_frames = raw_frames + (pad_byte * (missing * frame_size))
        actual_frames = target_frames

    out_buf = io.BytesIO()
    with wave.open(out_buf, "wb") as writer:
        writer.setnchannels(nchannels)
        writer.setsampwidth(sampwidth)
        writer.setframerate(actual_sr)
        writer.writeframes(raw_frames)

    return out_buf.getvalue(), actual_sr, actual_frames / float(actual_sr)


def _resample_pcm_frames(
    raw_frames: bytes,
    *,
    nchannels: int,
    sampwidth: int,
    src_sr: int,
    dst_sr: int,
) -> bytes:
    """Resample interleaved PCM frames from ``src_sr`` to ``dst_sr``."""
    frame_size = nchannels * sampwidth
    src_frames = len(raw_frames) // frame_size
    if src_frames <= 1 or src_sr == dst_sr:
        return raw_frames

    dst_frames = max(1, int(round(src_frames * float(dst_sr) / float(src_sr))))
    floats = _decode_pcm_float(raw_frames, sampwidth, src_frames * nchannels)

    # Prefer polyphase sinc resampling when scipy + numpy are installed in GPU runtime.
    try:
        import numpy as np  # type: ignore[import-not-found]
        from scipy.signal import resample_poly  # type: ignore[import-not-found]

        arr = np.asarray(floats, dtype=np.float32).reshape(src_frames, nchannels)
        gcd = math.gcd(int(src_sr), int(dst_sr))
        up = int(dst_sr) // gcd
        down = int(src_sr) // gcd
        out_arr = resample_poly(arr, up, down, axis=0)
        return _encode_pcm_float(out_arr.reshape(-1).tolist(), sampwidth)
    except Exception:
        pass

    # Pure-stdlib linear interpolation fallback (zero heavy dependencies).
    ratio = float(src_sr) / float(dst_sr)
    out_floats = [0.0] * (dst_frames * nchannels)
    last_src = src_frames - 1
    for out_i in range(dst_frames):
        src_pos = out_i * ratio
        idx0 = int(src_pos)
        if idx0 >= last_src:
            base0 = last_src * nchannels
            out_base = out_i * nchannels
            for ch in range(nchannels):
                out_floats[out_base + ch] = floats[base0 + ch]
        else:
            frac = src_pos - idx0
            one_minus = 1.0 - frac
            base0 = idx0 * nchannels
            base1 = (idx0 + 1) * nchannels
            out_base = out_i * nchannels
            for ch in range(nchannels):
                out_floats[out_base + ch] = (
                    floats[base0 + ch] * one_minus + floats[base1 + ch] * frac
                )
    return _encode_pcm_float(out_floats, sampwidth)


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
    parts.append("clean isolated single-instrument studio stem, no drums, no percussion, no bass, tempo locked")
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
        isolate_stem: str = "auto",
    ) -> None:
        self.model_id = model_id or DEFAULT_MODEL_ID
        self.checkpoint_dir = checkpoint_dir
        self.dtype = dtype
        self.cpu_offload = cpu_offload
        self.infer_steps = max(8, int(infer_steps))
        self.isolate_stem = isolate_stem if isolate_stem in ("auto", "demucs", "off") else "auto"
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
        import importlib.util

        if importlib.util.find_spec("torch") is None:
            return "PyTorch is not installed. Install torch with CUDA support."
        if importlib.util.find_spec("acestep") is None:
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
            # torchaudio >= 2.10 defaults load/save to torchcodec; wrap with a
            # zero-dependency soundfile fallback when torchcodec is absent.
            try:
                import importlib.util as _imp_util

                if _imp_util.find_spec("torchcodec") is None:
                    import soundfile as _sf  # type: ignore[import-not-found]
                    import torch as _torch  # type: ignore[import-not-found]
                    import torchaudio as _ta  # type: ignore[import-not-found]

                    def _sf_load(uri: Any, *args: Any, **kwargs: Any) -> Any:
                        data, sr = _sf.read(str(uri), dtype="float32", always_2d=True)
                        return _torch.from_numpy(data.T.copy()), int(sr)

                    def _sf_save(uri: Any, src: Any, sample_rate: int, *args: Any, **kwargs: Any) -> None:
                        arr = src.detach().cpu().float().numpy()
                        if arr.ndim == 2:
                            arr = arr.T
                        _sf.write(str(uri), arr, int(sample_rate))

                    _ta.load = _sf_load  # type: ignore[assignment]
                    _ta.save = _sf_save  # type: ignore[assignment]
            except Exception:
                pass

            from acestep.pipeline_ace_step import ACEStepPipeline  # type: ignore[import-not-found]

            self._pipeline = ACEStepPipeline(
                checkpoint_dir=self.checkpoint_dir or None,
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

    def _pipeline_call_params(self) -> set[str]:
        if self._pipeline is None:
            return set()
        try:
            return set(inspect.signature(self._pipeline.__call__).parameters.keys())
        except (TypeError, ValueError, AttributeError):
            return set()

    def _maybe_isolate_stem(self, wav_bytes: bytes, role: str) -> bytes:
        """Optionally isolate the target stem with lazy-imported Demucs on GPU.

        Always falls back cleanly to ``wav_bytes`` if ``demucs`` is unavailable or
        ``self.isolate_stem == "off"``. For melodic roles, falls back from ``other``
        to ``raw_mix - drums - bass`` if ``other`` drops > 18 dB in energy.
        """
        if self.isolate_stem == "off":
            return wav_bytes

        try:
            import torch  # type: ignore[import-not-found]
            import demucs.api  # type: ignore[import-not-found]
        except ImportError:
            return wav_bytes

        norm_role = str(role or "lead").strip().lower()
        model_name = "htdemucs_6s" if norm_role == "guitar" else "htdemucs"
        try:
            nchannels, sampwidth, sample_rate, nframes = _inspect_wav_header(wav_bytes)
            with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
                raw_frames = reader.readframes(nframes)
            floats = _decode_pcm_float(raw_frames, sampwidth, nframes * nchannels)
            wav_tensor = torch.tensor(floats, dtype=torch.float32).reshape(nframes, nchannels).T
            if wav_tensor.shape[0] == 1:
                wav_tensor = wav_tensor.repeat(2, 1)

            separator = demucs.api.Separator(model=model_name)
            _, separated = separator.separate_tensor(wav_tensor, sr=sample_rate)

            if norm_role == "vocal_texture" and "vocals" in separated:
                chosen = separated["vocals"]
            elif norm_role == "guitar" and "guitar" in separated:
                chosen = separated["guitar"]
            else:
                other = separated.get("other")
                drums = separated.get("drums")
                bass = separated.get("bass")
                if other is None:
                    return wav_bytes
                raw_rms = float(torch.sqrt(torch.mean(wav_tensor * wav_tensor)).item())
                other_rms = float(torch.sqrt(torch.mean(other * other)).item())
                # 18 dB drop threshold: 10 ** (-18 / 20) ~= 0.12589
                if (
                    raw_rms > 1e-6
                    and other_rms < raw_rms * (10.0 ** (-18.0 / 20.0))
                    and drums is not None
                    and bass is not None
                ):
                    chosen = wav_tensor - drums - bass
                else:
                    chosen = other

            if nchannels == 1 and chosen.shape[0] > 1:
                chosen = chosen.mean(dim=0, keepdim=True)
            out_pcm = _encode_pcm_float(chosen.T.contiguous().reshape(-1).tolist(), sampwidth)
            out_buf = io.BytesIO()
            with wave.open(out_buf, "wb") as writer:
                writer.setnchannels(nchannels)
                writer.setsampwidth(sampwidth)
                writer.setframerate(sample_rate)
                writer.writeframes(out_pcm)
            return out_buf.getvalue()
        except Exception:
            if self.isolate_stem == "demucs":
                raise
            return wav_bytes

    def generate_wav_bytes(self, payload: Dict[str, Any]) -> bytes:
        """Run ACE-Step inference and return verified PCM WAV bytes."""
        if self._pipeline is None:
            self.load()
        if self._pipeline is None:
            raise RuntimeError(self._load_error or "ACE-Step pipeline is not available.")

        role = str(payload.get("role", "lead")).strip().lower()
        caption = build_ace_step_caption(payload)
        duration_seconds = float(payload.get("duration_seconds", 16.0))
        target_sample_rate = int(payload.get("sample_rate", 44100))
        guidance_scale = float(payload.get("guidance_scale", 7.5))
        seed_raw = payload.get("seed")
        if seed_raw is None:
            digest = hashlib.sha256(f"{caption}:{duration_seconds}".encode("utf-8")).hexdigest()
            seed = int(digest[:8], 16)
        else:
            seed = int(seed_raw)

        cond_b64 = payload.get("conditioning_audio_base64")
        mix_level = float(payload.get("conditioning_mix_level", 0.7))
        sig_params = self._pipeline_call_params()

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
            if "negative_prompt" in sig_params:
                kwargs["negative_prompt"] = DEFAULT_NEGATIVE_PROMPT
            if "cfg_type" in sig_params:
                kwargs["cfg_type"] = "apg"
            if "use_erg_tag" in sig_params:
                kwargs["use_erg_tag"] = True

            if cond_wav_path is not None:
                # Audio-to-audio rhythmic & harmonic conditioning against Apollo's bed WAV.
                strength = map_conditioning_strength(role, mix_level)
                if "audio2audio_enable" in sig_params:
                    kwargs["audio2audio_enable"] = True
                    if "task" in sig_params:
                        kwargs["task"] = "text2music"
                else:
                    kwargs["task"] = "audio2audio"
                kwargs["ref_audio_input"] = cond_wav_path
                kwargs["ref_audio_strength"] = strength

            result = self._pipeline(**kwargs)

            raw_wav: Optional[bytes] = None
            if out_wav.is_file() and out_wav.stat().st_size >= 44:
                raw_wav = out_wav.read_bytes()
            elif isinstance(result, (list, tuple)) and result:
                candidate = Path(str(result[0]))
                if candidate.is_file():
                    raw_wav = candidate.read_bytes()

            if raw_wav is None:
                raise RuntimeError("ACE-Step pipeline completed without producing a WAV file.")

            isolated_wav = self._maybe_isolate_stem(raw_wav, role)
            conformed_wav, _, _ = _conform_wav_rate_and_duration(
                isolated_wav,
                target_sample_rate=target_sample_rate,
                target_duration_seconds=duration_seconds,
            )
            return conformed_wav


def create_app(
    runtime: AceStepRuntime,
    *,
    expected_api_key: str = "",
) -> Any:
    """Create the FastAPI application speaking ``neural_stem_v1``."""
    from fastapi import Body, FastAPI, Header, HTTPException  # type: ignore[import-not-found]
    from pydantic import BaseModel, ConfigDict, Field, ValidationError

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
        raw_body: Dict[str, Any] = Body(...),
        authorization: Optional[str] = Header(default=None),
    ) -> Dict[str, Any]:
        _check_auth(authorization)
        try:
            body = StemGenerateBody.model_validate(raw_body)
        except ValidationError as exc:
            raise HTTPException(status_code=422, detail=exc.errors()) from exc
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
            try:
                _, _, actual_sr, actual_frames = _inspect_wav_header(wav_bytes)
                actual_duration = round(actual_frames / float(actual_sr), 4) if actual_sr > 0 else body.duration_seconds
            except (wave.Error, EOFError, OSError):
                actual_sr = body.sample_rate
                actual_duration = body.duration_seconds
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "ok",
                "role": body.role,
                "audio_wav_base64": base64.b64encode(wav_bytes).decode("ascii"),
                "sample_rate": actual_sr,
                "duration_seconds": actual_duration,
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
    parser.add_argument(
        "--isolate-stem",
        default="auto",
        choices=("auto", "demucs", "off"),
        help="Post-isolation mode for bleed removal: auto (use demucs if installed), demucs, or off.",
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
        isolate_stem=args.isolate_stem,
    )
    if args.preload:
        runtime.load()

    app = create_app(runtime, expected_api_key=str(args.api_key or "").strip())
    uvicorn.run(app, host=args.host, port=int(args.port), log_level="info")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
