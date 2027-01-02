"""Pluggable audio-native Neural Stem Provider engine (``neural_stem_v1``).

Provides:
- ``StemProviderConfig`` persistence at ``~/.apollo/stem_provider.json`` with
  environment variable overrides (``APOLLO_STEM_BACKEND``, ``APOLLO_STEM_ENDPOINT``,
  ``APOLLO_STEM_API_KEY``, ``APOLLO_STEM_MODEL``) and strict API-key redaction.
- ``extract_conditioning_bed_wav``: stdlib ``wave`` bar-aligned WAV window slicer
  that clamps safely to source bounds and pads silence tails so neural stem
  models receive exact BPM-locked rhythm conditioning.
- ``validate_and_normalize_wav_bytes``: RIFF/WAVE verification and gentle peak
  normalization (default ceiling ``0.891`` ~ ``-1.0 dBFS``) with atomic writes.
- ``NeuralStemProvider``: supports ``disabled``, ``local_gpu_http``,
  ``colab_tunnel``, ``byok_cloud_api``, and ``callback`` adapters.

Zero heavy dependencies: stdlib + Pydantic / ``apollo_colab_kit.schemas.neural_stem``
only (no ``torch``, ``librosa``, or ``numpy`` required at import time).

Truthfulness guarantee:
- NEVER fabricates neural audio when the backend is ``disabled`` or unreachable.
- Always reports truthful ``status="unavailable"`` / ``probe().available == False``
  with a clear diagnostic reason.
"""

from __future__ import annotations

import base64
import io
import json
import math
import os
import re
import struct
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import uuid
import wave
from dataclasses import dataclass, field
from pathlib import Path
from typing import TYPE_CHECKING, Any, Callable, Dict, Optional, Tuple, Union, cast

from apollo_colab_kit.schemas.neural_stem import (
    NEURAL_STEM_CONTRACT_VERSION,
    STEM_BACKENDS,
    NeuralStemProbeV1,
    NeuralStemRequestV1,
    NeuralStemResponseV1,
    StemBackendLiteral,
    validate_neural_stem_request,
    validate_neural_stem_response,
)

if TYPE_CHECKING:
    from .stem_purity import (
        StemPurityReport,
        analyze_stem_purity,
        clean_stem_bleed_wav_bytes,
    )
else:
    try:
        from .stem_purity import (
            StemPurityReport,
            analyze_stem_purity,
            clean_stem_bleed_wav_bytes,
        )
    except ImportError:
        import importlib.util as _importlib_util
        import sys as _sys

        _purity_path = Path(__file__).with_name("stem_purity.py")
        _purity_spec = _importlib_util.spec_from_file_location("apollo_stem_purity_local", _purity_path)
        if _purity_spec is None or _purity_spec.loader is None:
            raise
        _purity_mod = _importlib_util.module_from_spec(_purity_spec)
        _sys.modules[_purity_spec.name] = _purity_mod
        _purity_spec.loader.exec_module(_purity_mod)
        StemPurityReport = _purity_mod.StemPurityReport
        analyze_stem_purity = _purity_mod.analyze_stem_purity
        clean_stem_bleed_wav_bytes = _purity_mod.clean_stem_bleed_wav_bytes


DEFAULT_STEM_CONFIG_PATH = Path.home() / ".apollo" / "stem_provider.json"
DEFAULT_STEM_MODEL_ID = "ace-step-v1"
DEFAULT_STEM_LICENSE_ID = "Apache-2.0"
DEFAULT_PROBE_TIMEOUT_SECONDS = 3.0
DEFAULT_GENERATE_TIMEOUT_SECONDS = 120.0
DEFAULT_PEAK_CEILING_LINEAR = 0.891  # ~ -1.0 dBFS
DEFAULT_RETURN_STEM_CEILING_LINEAR = 0.841  # ~ -1.5 dBFS (attenuate-only)
DEFAULT_RETURN_STEM_FADE_MS = 10.0
MAX_SHORTFALL_PAD_SECONDS = 0.5
HTTP_SILENCE_PEAK_LINEAR = 1e-3  # ~ -60 dBFS defensive silent-WAV threshold for HTTP responses

_VALID_BACKENDS = frozenset(STEM_BACKENDS)
_SAFE_FILENAME_RE = re.compile(r"[^a-zA-Z0-9._-]+")

StemCallback = Callable[
    [NeuralStemRequestV1],
    Union[bytes, Dict[str, Any], NeuralStemResponseV1],
]


def _normalize_backend(raw: Any) -> StemBackendLiteral:
    text = str(raw or "").strip().lower()
    if text in _VALID_BACKENDS:
        return cast(StemBackendLiteral, text)
    return "disabled"


def _scrub_secret(text: str, secret: str) -> str:
    if secret and secret in text:
        return text.replace(secret, "[REDACTED]")
    return text


def _safe_slug(value: str, fallback: str = "stem") -> str:
    cleaned = _SAFE_FILENAME_RE.sub("_", value.strip()).strip("_.")
    return cleaned or fallback


def _atomic_write_bytes(target_path: Path, data: bytes, *, restrict_permissions: bool = False) -> Path:
    target_path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{target_path.name}.", suffix=".tmp", dir=str(target_path.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
            try:
                os.fsync(handle.fileno())
            except OSError:
                pass
        if restrict_permissions and os.name != "nt":
            try:
                os.chmod(tmp_path, 0o600)
            except OSError:
                pass
        os.replace(tmp_path, target_path)
    except Exception:
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        raise
    return target_path


# =============================================================================
# Provider Configuration Persistence
# =============================================================================


@dataclass
class StemProviderConfig:
    """Configuration for ``NeuralStemProvider`` persisted at ``~/.apollo/stem_provider.json``."""

    backend: StemBackendLiteral = "disabled"
    endpoint_url: str = ""
    api_key: str = field(default="", repr=False)
    model_id: str = DEFAULT_STEM_MODEL_ID
    license_id: str = DEFAULT_STEM_LICENSE_ID
    timeout_seconds: float = DEFAULT_GENERATE_TIMEOUT_SECONDS
    probe_timeout_seconds: float = DEFAULT_PROBE_TIMEOUT_SECONDS

    def __post_init__(self) -> None:
        self.backend = _normalize_backend(self.backend)
        self.endpoint_url = str(self.endpoint_url or "").strip()
        self.api_key = str(self.api_key or "").strip()
        self.model_id = str(self.model_id or "").strip() or DEFAULT_STEM_MODEL_ID
        self.license_id = str(self.license_id or "").strip()
        if not self.license_id:
            if self.backend in ("local_gpu_http", "colab_tunnel", "callback"):
                self.license_id = DEFAULT_STEM_LICENSE_ID
            elif self.backend == "byok_cloud_api":
                self.license_id = "BYOK"
        try:
            timeout_val = float(self.timeout_seconds)
            self.timeout_seconds = timeout_val if math.isfinite(timeout_val) and timeout_val > 0.0 else DEFAULT_GENERATE_TIMEOUT_SECONDS
        except (TypeError, ValueError):
            self.timeout_seconds = DEFAULT_GENERATE_TIMEOUT_SECONDS
        try:
            probe_val = float(self.probe_timeout_seconds)
            self.probe_timeout_seconds = probe_val if math.isfinite(probe_val) and probe_val > 0.0 else DEFAULT_PROBE_TIMEOUT_SECONDS
        except (TypeError, ValueError):
            self.probe_timeout_seconds = DEFAULT_PROBE_TIMEOUT_SECONDS

    @property
    def api_key_set(self) -> bool:
        return bool(self.api_key)

    def to_redacted_dict(self) -> Dict[str, Any]:
        """Return a JSON-safe configuration summary that NEVER exposes ``api_key``."""
        return {
            "schema_version": NEURAL_STEM_CONTRACT_VERSION,
            "backend": self.backend,
            "endpoint_url": self.endpoint_url,
            "model_id": self.model_id,
            "license_id": self.license_id,
            "timeout_seconds": self.timeout_seconds,
            "probe_timeout_seconds": self.probe_timeout_seconds,
            "api_key_set": self.api_key_set,
        }

    def to_storage_dict(self) -> Dict[str, Any]:
        """Serialize full configuration for local user-private disk persistence."""
        return {
            "schema_version": NEURAL_STEM_CONTRACT_VERSION,
            "backend": self.backend,
            "endpoint_url": self.endpoint_url,
            "api_key": self.api_key,
            "model_id": self.model_id,
            "license_id": self.license_id,
            "timeout_seconds": self.timeout_seconds,
            "probe_timeout_seconds": self.probe_timeout_seconds,
        }


def load_stem_provider_config(
    config_path: Optional[Union[str, Path]] = None,
    *,
    apply_env_overrides: bool = True,
) -> StemProviderConfig:
    """Load ``StemProviderConfig`` from disk and apply ``APOLLO_STEM_*`` env overrides."""
    path = Path(config_path) if config_path is not None else DEFAULT_STEM_CONFIG_PATH
    data: Dict[str, Any] = {}
    if path.is_file():
        try:
            parsed = json.loads(path.read_text(encoding="utf-8"))
            if isinstance(parsed, dict):
                data = parsed
        except (OSError, ValueError):
            data = {}

    backend = _normalize_backend(data.get("backend", "disabled"))
    endpoint_url = str(data.get("endpoint_url", "") or "").strip()
    api_key = str(data.get("api_key", "") or "").strip()
    model_id = str(data.get("model_id", DEFAULT_STEM_MODEL_ID) or DEFAULT_STEM_MODEL_ID).strip()
    license_id = str(data.get("license_id", "") or "").strip()
    timeout_seconds = data.get("timeout_seconds", DEFAULT_GENERATE_TIMEOUT_SECONDS)
    probe_timeout_seconds = data.get("probe_timeout_seconds", DEFAULT_PROBE_TIMEOUT_SECONDS)

    if apply_env_overrides:
        env_backend = os.environ.get("APOLLO_STEM_BACKEND", "").strip()
        if env_backend:
            backend = _normalize_backend(env_backend)
        env_endpoint = os.environ.get("APOLLO_STEM_ENDPOINT", "").strip()
        if env_endpoint:
            endpoint_url = env_endpoint
        env_api_key = os.environ.get("APOLLO_STEM_API_KEY", "").strip()
        if env_api_key:
            api_key = env_api_key
        env_model = os.environ.get("APOLLO_STEM_MODEL", "").strip()
        if env_model:
            model_id = env_model

    return StemProviderConfig(
        backend=backend,
        endpoint_url=endpoint_url,
        api_key=api_key,
        model_id=model_id,
        license_id=license_id,
        timeout_seconds=float(timeout_seconds),
        probe_timeout_seconds=float(probe_timeout_seconds),
    )


def save_stem_provider_config(
    config: StemProviderConfig,
    config_path: Optional[Union[str, Path]] = None,
) -> Path:
    """Atomically persist ``StemProviderConfig`` to ``~/.apollo/stem_provider.json``."""
    path = Path(config_path) if config_path is not None else DEFAULT_STEM_CONFIG_PATH
    payload = json.dumps(config.to_storage_dict(), indent=2, ensure_ascii=True) + "\n"
    return _atomic_write_bytes(path, payload.encode("utf-8"), restrict_permissions=True)


# =============================================================================
# Bar-Aligned Conditioning WAV Slicer & Peak-Safe WAV Validator
# =============================================================================


def extract_conditioning_bed_wav(
    source_wav_path: Union[str, Path],
    start_bar: int,
    duration_bars: int,
    bpm: float,
    output_wav_path: Union[str, Path],
    beats_per_bar: int = 4,
) -> Optional[Path]:
    """Slice an exact bar-aligned WAV window from ``source_wav_path``.

    Safely clamps reads to the source length and zero-pads any trailing tail so
    the output WAV matches ``duration_bars * beats_per_bar * 60 / bpm`` seconds
    to the exact sample. Returns ``None`` if ``source_wav_path`` is missing or
    unreadable as PCM WAV.
    """
    src = Path(source_wav_path)
    dst = Path(output_wav_path)

    if not src.is_file():
        return None
    if isinstance(start_bar, bool) or start_bar < 1:
        raise ValueError(f"start_bar must be an integer >= 1, got {start_bar!r}")
    if isinstance(duration_bars, bool) or duration_bars < 1:
        raise ValueError(f"duration_bars must be an integer >= 1, got {duration_bars!r}")
    if isinstance(beats_per_bar, bool) or beats_per_bar < 1:
        raise ValueError(f"beats_per_bar must be an integer >= 1, got {beats_per_bar!r}")
    if isinstance(bpm, bool) or not math.isfinite(float(bpm)) or float(bpm) <= 0.0:
        raise ValueError(f"bpm must be finite and > 0, got {bpm!r}")

    try:
        with wave.open(str(src), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            framerate = reader.getframerate()
            total_frames = reader.getnframes()

            if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or framerate < 8000:
                return None

            seconds_per_bar = float(beats_per_bar) * 60.0 / float(bpm)
            start_sec = float(start_bar - 1) * seconds_per_bar
            duration_sec = float(duration_bars) * seconds_per_bar

            start_frame = max(0, int(round(start_sec * framerate)))
            target_frames = max(1, int(round(duration_sec * framerate)))
            frame_bytes = nchannels * sampwidth

            if start_frame >= total_frames:
                pcm_bytes = b""
                frames_read = 0
            else:
                reader.setpos(start_frame)
                readable_frames = min(target_frames, total_frames - start_frame)
                pcm_bytes = reader.readframes(readable_frames)
                frames_read = len(pcm_bytes) // frame_bytes

            missing_frames = max(0, target_frames - frames_read)
            if missing_frames > 0:
                pad_byte = b"\x80" if sampwidth == 1 else b"\x00"
                pcm_bytes = pcm_bytes + (pad_byte * (missing_frames * frame_bytes))
            elif len(pcm_bytes) > target_frames * frame_bytes:
                pcm_bytes = pcm_bytes[: target_frames * frame_bytes]
    except (wave.Error, OSError, EOFError):
        return None

    buf = io.BytesIO()
    with wave.open(buf, "wb") as writer:
        writer.setnchannels(nchannels)
        writer.setsampwidth(sampwidth)
        writer.setframerate(framerate)
        writer.writeframes(pcm_bytes)

    return _atomic_write_bytes(dst, buf.getvalue())


def prepare_prewindowed_conditioning_wav(
    source_wav_path: Union[str, Path],
    duration_bars: int,
    bpm: float,
    temp_output_path: Union[str, Path],
    beats_per_bar: int = 4,
) -> Tuple[Path, bool]:
    """Prepare an already-windowed (``t=0`` = ``start_bar``) conditioning bed WAV.

    Returns ``(path_to_use, created_temp_file)``:
    - If ``source_wav_path`` already matches the requested bar window within
      ``+/- 1`` sample frame, returns ``(Path(source_wav_path), False)`` with
      zero re-encoding (byte-identical pass-through).
    - Otherwise trims or zero-pads strictly from ``start_bar=1`` (``t=0``) into
      ``temp_output_path`` and returns ``(temp_output_path, True)``.
    """
    src = Path(source_wav_path)
    dst = Path(temp_output_path)

    if isinstance(duration_bars, bool) or duration_bars < 1:
        raise ValueError(f"duration_bars must be an integer >= 1, got {duration_bars!r}")
    if isinstance(beats_per_bar, bool) or beats_per_bar < 1:
        raise ValueError(f"beats_per_bar must be an integer >= 1, got {beats_per_bar!r}")
    if isinstance(bpm, bool) or not math.isfinite(float(bpm)) or float(bpm) <= 0.0:
        raise ValueError(f"bpm must be finite and > 0, got {bpm!r}")

    if not src.is_file():
        return src, False

    try:
        with wave.open(str(src), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            framerate = reader.getframerate()
            total_frames = reader.getnframes()
    except (wave.Error, OSError, EOFError):
        return src, False

    if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or framerate < 8000:
        return src, False

    duration_sec = float(duration_bars) * float(beats_per_bar) * 60.0 / float(bpm)
    target_frames = max(1, int(round(duration_sec * framerate)))
    if abs(total_frames - target_frames) <= 1:
        return src, False

    sliced = extract_conditioning_bed_wav(
        source_wav_path=src,
        start_bar=1,
        duration_bars=duration_bars,
        bpm=bpm,
        output_wav_path=dst,
        beats_per_bar=beats_per_bar,
    )
    if sliced is not None:
        return sliced, True
    return src, False


def _decode_signed_pcm(raw_frames: bytes, sampwidth: int, sample_count: int) -> list[int]:
    """Decode signed 16/24/32-bit (or unsigned 8-bit centered) PCM bytes to integers."""
    if sampwidth == 2:
        return list(struct.unpack(f"<{sample_count}h", raw_frames[: sample_count * 2]))
    if sampwidth == 4:
        return list(struct.unpack(f"<{sample_count}i", raw_frames[: sample_count * 4]))
    if sampwidth == 3:
        mv = memoryview(raw_frames)
        return [
            int.from_bytes(mv[idx : idx + 3], byteorder="little", signed=True)
            for idx in range(0, sample_count * 3, 3)
        ]
    if sampwidth == 1:
        return [b - 128 for b in raw_frames[:sample_count]]
    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def _encode_signed_pcm(samples: list[float], sampwidth: int) -> bytes:
    """Encode float sample values back into little-endian PCM bytes."""
    if sampwidth == 2:
        clamped = [max(-32767, min(32767, int(round(s)))) for s in samples]
        return struct.pack(f"<{len(clamped)}h", *clamped)
    if sampwidth == 4:
        max_i32 = 2147483647
        clamped = [max(-max_i32, min(max_i32, int(round(s)))) for s in samples]
        return struct.pack(f"<{len(clamped)}i", *clamped)
    if sampwidth == 3:
        max_i24 = 8388607
        out = bytearray(len(samples) * 3)
        pos = 0
        for s in samples:
            val = max(-max_i24, min(max_i24, int(round(s))))
            out[pos : pos + 3] = val.to_bytes(3, byteorder="little", signed=True)
            pos += 3
        return bytes(out)
    if sampwidth == 1:
        return bytes(max(0, min(255, int(round(s)) + 128)) for s in samples)
    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def condition_stem_pcm(
    raw_frames: bytes,
    *,
    nchannels: int,
    sampwidth: int,
    sample_rate: int,
    expected_duration_seconds: Optional[float] = None,
    fade_ms: float = DEFAULT_RETURN_STEM_FADE_MS,
) -> Tuple[bytes, int]:
    """Pure-stdlib return-stem DSP conditioning for 16/24/32-bit PCM frames.

    Applies in order:
    1. Exact trim if ``actual_frames > target_frames`` (when ``expected_duration_seconds > 0``);
       zero-pads ONLY small rounding shortfalls (``<= 0.5 s``) so intentionally short clips
       are never expanded.
    2. Per-channel DC mean subtraction (zero-phase, drives ``|mean| < 1e-4``).
    3. Raised-cosine anti-click head & tail micro-fades (default ``10.0 ms``).

    Returns ``(conditioned_pcm_bytes, frame_count)``.
    """
    if nchannels < 1:
        raise ValueError(f"nchannels must be >= 1, got {nchannels!r}")
    if sampwidth not in (1, 2, 3, 4):
        raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")
    if sample_rate < 1:
        raise ValueError(f"sample_rate must be >= 1, got {sample_rate!r}")

    frame_size = nchannels * sampwidth
    actual_frames = len(raw_frames) // frame_size
    if actual_frames <= 0:
        return b"", 0

    pcm = raw_frames[: actual_frames * frame_size]

    # 1. Exact trim overshoot; zero-pad ONLY small rounding shortfalls (<= 0.5 s)
    if (
        expected_duration_seconds is not None
        and not isinstance(expected_duration_seconds, bool)
        and math.isfinite(float(expected_duration_seconds))
        and float(expected_duration_seconds) > 0.0
    ):
        target_frames = max(1, int(round(float(expected_duration_seconds) * sample_rate)))
        max_pad_frames = int(round(MAX_SHORTFALL_PAD_SECONDS * sample_rate))
        if actual_frames > target_frames:
            pcm = pcm[: target_frames * frame_size]
            actual_frames = target_frames
        elif 0 < (target_frames - actual_frames) <= max_pad_frames:
            missing_frames = target_frames - actual_frames
            pad_byte = b"\x80" if sampwidth == 1 else b"\x00"
            pcm = pcm + (pad_byte * (missing_frames * frame_size))
            actual_frames = target_frames

    sample_count = actual_frames * nchannels
    decoded = _decode_signed_pcm(pcm, sampwidth, sample_count)

    # 2. Per-channel DC mean subtraction
    inv_frames = 1.0 / float(actual_frames)
    if nchannels == 1:
        mean0 = sum(decoded) * inv_frames
        work: list[float] = [s - mean0 for s in decoded]
    else:
        work = [float(s) for s in decoded]
        for ch in range(nchannels):
            ch_slice = decoded[ch::nchannels]
            ch_mean = sum(ch_slice) * inv_frames
            work[ch::nchannels] = [s - ch_mean for s in ch_slice]

    # 3. Raised-cosine anti-click micro-fades on head & tail
    if not isinstance(fade_ms, bool) and math.isfinite(float(fade_ms)) and float(fade_ms) > 0.0:
        fade_frames = min(
            actual_frames // 2,
            int(round((float(fade_ms) / 1000.0) * sample_rate)),
        )
        if fade_frames > 0:
            denom = float(max(1, fade_frames))
            for i in range(fade_frames):
                gain = 0.5 * (1.0 - math.cos(math.pi * i / denom))
                head_base = i * nchannels
                tail_base = (actual_frames - 1 - i) * nchannels
                for ch in range(nchannels):
                    work[head_base + ch] *= gain
                    work[tail_base + ch] *= gain

    return _encode_signed_pcm(work, sampwidth), actual_frames


def _assert_http_wav_not_silent(wav_bytes: bytes) -> None:
    """Reject dead-silent HTTP stem WAV responses (``peak_linear < 1e-3``, i.e. ``< -60 dBFS``)."""
    if not isinstance(wav_bytes, (bytes, bytearray)) or len(wav_bytes) < 44:
        return
    raw = bytes(wav_bytes)
    if raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        return
    try:
        with wave.open(io.BytesIO(raw), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            nframes = reader.getnframes()
            if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or nframes <= 0:
                return
            frames = reader.readframes(nframes)
    except (wave.Error, EOFError, OSError):
        return

    frame_size = nchannels * sampwidth
    actual_frames = len(frames) // frame_size if frame_size > 0 else 0
    sample_count = actual_frames * nchannels
    if sample_count <= 0:
        return

    full_scale = {1: 128.0, 2: 32768.0, 3: 8388608.0, 4: 2147483648.0}[sampwidth]
    decoded = _decode_signed_pcm(frames, sampwidth, sample_count)
    peak_int = max((abs(s) for s in decoded), default=0)
    peak_linear = peak_int / full_scale
    if peak_linear < HTTP_SILENCE_PEAK_LINEAR:
        peak_dbfs = -120.0 if peak_linear <= 1e-6 else 20.0 * math.log10(peak_linear)
        raise ValueError(
            f"Neural stem server returned silent audio "
            f"(peak={peak_dbfs:.1f} dBFS, linear={peak_linear:.6f})"
        )


def _normalize_pcm_frames(
    raw_frames: bytes,
    sampwidth: int,
    ceiling_linear: float,
) -> bytes:
    """Scale PCM frames gently down only if peak exceeds ``ceiling_linear``."""
    if not raw_frames or ceiling_linear <= 0.0:
        return raw_frames

    if sampwidth == 2:
        sample_count = len(raw_frames) // 2
        if sample_count == 0:
            return raw_frames
        samples = struct.unpack(f"<{sample_count}h", raw_frames[: sample_count * 2])
        peak_int = max(abs(s) for s in samples)
        peak_linear = peak_int / 32768.0
        if peak_linear <= ceiling_linear or peak_linear == 0.0:
            return raw_frames
        scale = ceiling_linear / peak_linear
        scaled = [max(-32767, min(32767, int(round(s * scale)))) for s in samples]
        return struct.pack(f"<{sample_count}h", *scaled)

    if sampwidth == 4:
        sample_count = len(raw_frames) // 4
        if sample_count == 0:
            return raw_frames
        samples = struct.unpack(f"<{sample_count}i", raw_frames[: sample_count * 4])
        peak_int = max(abs(s) for s in samples)
        peak_linear = peak_int / 2147483648.0
        if peak_linear <= ceiling_linear or peak_linear == 0.0:
            return raw_frames
        scale = ceiling_linear / peak_linear
        max_i32 = 2147483647
        scaled = [max(-max_i32, min(max_i32, int(round(s * scale)))) for s in samples]
        return struct.pack(f"<{sample_count}i", *scaled)

    if sampwidth == 3:
        sample_count = len(raw_frames) // 3
        if sample_count == 0:
            return raw_frames
        decoded = []
        peak_int = 0
        for idx in range(0, sample_count * 3, 3):
            val = int.from_bytes(raw_frames[idx : idx + 3], byteorder="little", signed=True)
            decoded.append(val)
            aval = abs(val)
            if aval > peak_int:
                peak_int = aval
        peak_linear = peak_int / 8388608.0
        if peak_linear <= ceiling_linear or peak_linear == 0.0:
            return raw_frames
        scale = ceiling_linear / peak_linear
        max_i24 = 8388607
        out = bytearray(sample_count * 3)
        pos = 0
        for val in decoded:
            clamped = max(-max_i24, min(max_i24, int(round(val * scale))))
            out[pos : pos + 3] = clamped.to_bytes(3, byteorder="little", signed=True)
            pos += 3
        return bytes(out)

    if sampwidth == 1:
        peak_int = max(abs(b - 128) for b in raw_frames)
        peak_linear = peak_int / 128.0
        if peak_linear <= ceiling_linear or peak_linear == 0.0:
            return raw_frames
        scale = ceiling_linear / peak_linear
        return bytes(max(0, min(255, int(round((b - 128) * scale)) + 128)) for b in raw_frames)

    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def validate_and_normalize_wav_bytes(
    wav_bytes: bytes,
    target_path: Union[str, Path],
    ceiling_linear: float = DEFAULT_PEAK_CEILING_LINEAR,
    condition: bool = False,
    expected_duration_seconds: Optional[float] = None,
) -> Tuple[Path, int, float]:
    """Verify RIFF/WAVE header, optionally condition PCM, peak-normalize above ``ceiling_linear``, and write atomically.

    When ``condition=False`` (default), preserves byte-identical backward-compatible behavior.
    When ``condition=True``, runs ``condition_stem_pcm`` (trim/shortfall-pad, per-channel DC
    removal, and 10 ms raised-cosine head/tail anti-click fades) prior to attenuate-only peak
    normalization.

    Returns ``(saved_path, sample_rate, duration_seconds)``.
    """
    if not isinstance(wav_bytes, (bytes, bytearray)):
        raise ValueError("wav_bytes must be bytes")
    raw = bytes(wav_bytes)
    if len(raw) < 44 or raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise ValueError("Invalid WAV data: missing RIFF/WAVE header")
    if isinstance(ceiling_linear, bool) or not math.isfinite(float(ceiling_linear)) or not (0.0 < float(ceiling_linear) <= 1.0):
        raise ValueError(f"ceiling_linear must be in (0.0, 1.0], got {ceiling_linear!r}")

    try:
        with wave.open(io.BytesIO(raw), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            sample_rate = reader.getframerate()
            nframes = reader.getnframes()
            frames = reader.readframes(nframes)
    except (wave.Error, EOFError, OSError) as exc:
        raise ValueError(f"Corrupt WAV payload: {exc}") from exc

    if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or sample_rate < 8000:
        raise ValueError(
            f"Unsupported WAV format: channels={nchannels}, sampwidth={sampwidth}, sample_rate={sample_rate}"
        )
    frame_size = nchannels * sampwidth
    actual_frames = len(frames) // frame_size
    if actual_frames <= 0:
        raise ValueError("WAV payload contains zero audio frames")

    frames = frames[: actual_frames * frame_size]
    if condition:
        frames, actual_frames = condition_stem_pcm(
            frames,
            nchannels=nchannels,
            sampwidth=sampwidth,
            sample_rate=sample_rate,
            expected_duration_seconds=expected_duration_seconds,
        )
    normalized_frames = _normalize_pcm_frames(frames, sampwidth, float(ceiling_linear))

    out_buf = io.BytesIO()
    with wave.open(out_buf, "wb") as writer:
        writer.setnchannels(nchannels)
        writer.setsampwidth(sampwidth)
        writer.setframerate(sample_rate)
        writer.writeframes(normalized_frames)

    saved_path = _atomic_write_bytes(Path(target_path), out_buf.getvalue())
    duration_sec = actual_frames / float(sample_rate)
    return saved_path, sample_rate, duration_sec


# =============================================================================
# Pluggable NeuralStemProvider
# =============================================================================


class NeuralStemProvider:
    """Pluggable provider for bar-aligned audio-native neural stem generation."""

    def __init__(
        self,
        config: Optional[StemProviderConfig] = None,
        *,
        callback: Optional[StemCallback] = None,
        enable_purity_cleanup: bool = True,
    ) -> None:
        self.config = config if config is not None else StemProviderConfig()
        self._callback = callback
        self.enable_purity_cleanup = bool(enable_purity_cleanup)
        self.last_purity_report: Optional[StemPurityReport] = None
        self.last_purity_cleanup_actions: list[str] = []

    @classmethod
    def from_saved_config(
        cls,
        config_path: Optional[Union[str, Path]] = None,
        *,
        apply_env_overrides: bool = True,
        callback: Optional[StemCallback] = None,
    ) -> "NeuralStemProvider":
        """Instantiate ``NeuralStemProvider`` from ``~/.apollo/stem_provider.json`` + env."""
        cfg = load_stem_provider_config(
            config_path=config_path,
            apply_env_overrides=apply_env_overrides,
        )
        return cls(config=cfg, callback=callback)

    def _build_headers(self, *, include_auth: bool = True) -> Dict[str, str]:
        headers: Dict[str, str] = {
            "Accept": "application/json, audio/wav",
            "User-Agent": "Apollo-NeuralStemProvider/1.0",
        }
        if self.config.model_id:
            headers["X-Apollo-Model-Id"] = self.config.model_id
        if include_auth and self.config.api_key_set:
            headers["Authorization"] = f"Bearer {self.config.api_key}"
        return headers

    def _health_url(self) -> str:
        base = self.config.endpoint_url.rstrip("/")
        if base.endswith("/v1/stems/generate"):
            base = base[: -len("/v1/stems/generate")]
        if base.endswith("/health"):
            return base
        return f"{base}/health"

    def _generate_url(self) -> str:
        base = self.config.endpoint_url.rstrip("/")
        if base.endswith("/v1/stems/generate"):
            return base
        return f"{base}/v1/stems/generate"

    def probe(self) -> NeuralStemProbeV1:
        """Return a truthful capability snapshot for the configured backend."""
        cfg = self.config

        if cfg.backend == "disabled":
            return NeuralStemProbeV1(
                available=False,
                backend="disabled",
                endpoint_url=cfg.endpoint_url,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                device="",
                api_key_set=cfg.api_key_set,
                reason="Neural stem provider is disabled. Configure a Local GPU / Colab ACE-Step endpoint or BYOK Cloud Audio API in Setup.",
            )

        if cfg.backend == "callback":
            if self._callback is None:
                return NeuralStemProbeV1(
                    available=False,
                    backend="callback",
                    endpoint_url="",
                    model_id=cfg.model_id,
                    license_id=cfg.license_id or DEFAULT_STEM_LICENSE_ID,
                    device="callback",
                    api_key_set=cfg.api_key_set,
                    reason="Callback backend selected but no callback callable was provided.",
                )
            return NeuralStemProbeV1(
                available=True,
                backend="callback",
                endpoint_url="",
                model_id=cfg.model_id or "callback-stem-test",
                license_id=cfg.license_id or DEFAULT_STEM_LICENSE_ID,
                device="in-process-callback",
                api_key_set=cfg.api_key_set,
                reason="In-process callback adapter ready.",
            )

        if not cfg.endpoint_url:
            return NeuralStemProbeV1(
                available=False,
                backend=cfg.backend,
                endpoint_url="",
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                device="",
                api_key_set=cfg.api_key_set,
                reason=f"No endpoint_url configured for backend '{cfg.backend}'.",
            )

        if cfg.backend == "byok_cloud_api" and not cfg.api_key_set:
            return NeuralStemProbeV1(
                available=False,
                backend="byok_cloud_api",
                endpoint_url=cfg.endpoint_url,
                model_id=cfg.model_id,
                license_id=cfg.license_id or "BYOK",
                device="cloud",
                api_key_set=False,
                reason="API key is not configured for BYOK Cloud Audio API.",
            )

        health_url = self._health_url()
        req = urllib.request.Request(
            health_url,
            method="GET",
            headers=self._build_headers(include_auth=True),
        )
        try:
            with urllib.request.urlopen(req, timeout=cfg.probe_timeout_seconds) as resp:
                status_code = getattr(resp, "status", 200)
                body_bytes = resp.read()
        except urllib.error.HTTPError as exc:
            detail = _scrub_secret(f"HTTP {exc.code} from {health_url}", cfg.api_key)
            return NeuralStemProbeV1(
                available=False,
                backend=cfg.backend,
                endpoint_url=cfg.endpoint_url,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                device="",
                api_key_set=cfg.api_key_set,
                reason=f"Health probe failed: {detail}",
            )
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            detail = _scrub_secret(str(exc), cfg.api_key)
            return NeuralStemProbeV1(
                available=False,
                backend=cfg.backend,
                endpoint_url=cfg.endpoint_url,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                device="",
                api_key_set=cfg.api_key_set,
                reason=f"Endpoint unreachable ({health_url}): {detail}",
            )

        if status_code < 200 or status_code >= 300:
            return NeuralStemProbeV1(
                available=False,
                backend=cfg.backend,
                endpoint_url=cfg.endpoint_url,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                device="",
                api_key_set=cfg.api_key_set,
                reason=f"Health endpoint returned HTTP {status_code}.",
            )

        try:
            payload = json.loads(body_bytes.decode("utf-8")) if body_bytes else {}
        except ValueError:
            payload = {}

        if not isinstance(payload, dict):
            payload = {}

        remote_available = payload.get("available")
        remote_status = str(payload.get("status", "ok")).strip().lower()
        is_ok = (
            bool(remote_available)
            if isinstance(remote_available, bool)
            else remote_status in ("ok", "healthy", "ready", "true")
        )
        model_id = str(payload.get("model_id") or cfg.model_id)
        license_id = str(payload.get("license_id") or cfg.license_id)
        device = str(payload.get("device") or ("cloud" if cfg.backend == "byok_cloud_api" else ""))
        reason = str(payload.get("reason") or ("Connected" if is_ok else "Remote server reported unavailable."))

        return NeuralStemProbeV1(
            available=is_ok,
            backend=cfg.backend,
            endpoint_url=cfg.endpoint_url,
            model_id=model_id,
            license_id=license_id,
            device=device,
            api_key_set=cfg.api_key_set,
            reason=reason,
        )

    def _prepare_outbound_request(self, req: NeuralStemRequestV1) -> NeuralStemRequestV1:
        """Ensure request_id is populated and embed conditioning WAV as base64 when present."""
        updates: Dict[str, Any] = {}
        if not req.request_id.strip():
            updates["request_id"] = f"stem_{uuid.uuid4().hex[:12]}"
        if not req.conditioning_audio_base64 and req.conditioning_audio_path:
            cond_path = Path(req.conditioning_audio_path)
            if cond_path.is_file():
                encoded = base64.b64encode(cond_path.read_bytes()).decode("ascii")
                updates["conditioning_audio_base64"] = encoded
        if not updates:
            return req
        merged = req.model_dump(mode="python")
        merged.update(updates)
        return NeuralStemRequestV1.model_validate(merged)

    def _download_audio_url(self, audio_url: str) -> bytes:
        parsed_target = urllib.parse.urlparse(audio_url)
        parsed_endpoint = urllib.parse.urlparse(self.config.endpoint_url)
        same_origin = (
            parsed_target.scheme == parsed_endpoint.scheme
            and parsed_target.netloc == parsed_endpoint.netloc
        )
        req = urllib.request.Request(
            audio_url,
            method="GET",
            headers=self._build_headers(include_auth=same_origin),
        )
        with urllib.request.urlopen(req, timeout=self.config.timeout_seconds) as resp:
            return resp.read()

    def _target_wav_path(self, output_dir: Path, req: NeuralStemRequestV1) -> Path:
        role_slug = _safe_slug(req.role, "stem")
        id_slug = _safe_slug(req.request_id, "req")
        return output_dir / f"neural_stem_{role_slug}_bar{req.start_bar}_{id_slug}.wav"

    def _finalize_wav_response(
        self,
        wav_bytes: bytes,
        req: NeuralStemRequestV1,
        output_dir: Path,
        *,
        t0: float,
        model_id: str = "",
        license_id: str = "",
    ) -> NeuralStemResponseV1:
        effective_wav = wav_bytes
        if self.enable_purity_cleanup:
            cleaned_wav, _before, after_report, actions = clean_stem_bleed_wav_bytes(
                wav_bytes, req.role
            )
            effective_wav = cleaned_wav
            self.last_purity_report = after_report
            self.last_purity_cleanup_actions = list(actions)
        else:
            self.last_purity_report = analyze_stem_purity(wav_bytes, req.role)
            self.last_purity_cleanup_actions = []

        target_path = self._target_wav_path(output_dir, req)
        saved_path, sample_rate, duration_sec = validate_and_normalize_wav_bytes(
            effective_wav,
            target_path,
            ceiling_linear=DEFAULT_RETURN_STEM_CEILING_LINEAR,
            condition=True,
            expected_duration_seconds=req.duration_seconds,
        )
        latency_ms = round((time.perf_counter() - t0) * 1000.0, 2)
        return NeuralStemResponseV1(
            request_id=req.request_id,
            status="ok",
            role=req.role,
            audio_path=str(saved_path),
            sample_rate=sample_rate,
            duration_seconds=round(duration_sec, 4),
            bpm=req.bpm,
            start_bar=req.start_bar,
            backend=self.config.backend,
            model_id=model_id or self.config.model_id,
            license_id=license_id or self.config.license_id,
            latency_ms=latency_ms,
            error_message="",
        )

    def generate_stem(
        self,
        request: Union[NeuralStemRequestV1, Dict[str, Any]],
        output_dir: Union[str, Path],
        conditioning_mode: Optional[str] = None,
    ) -> NeuralStemResponseV1:
        """Generate a bar-aligned neural audio stem using the configured adapter."""
        t0 = time.perf_counter()
        validated_req = validate_neural_stem_request(request)
        req = self._prepare_outbound_request(validated_req)
        out_dir = Path(output_dir)
        cfg = self.config

        if cfg.backend == "disabled":
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="unavailable",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend="disabled",
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message="Neural stem backend is disabled. Configure a Local GPU / Colab ACE-Step server or BYOK Cloud Audio API in Setup.",
            )

        if cfg.backend == "callback":
            return self._generate_via_callback(req, out_dir, t0)

        if not cfg.endpoint_url:
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="unavailable",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend=cfg.backend,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message=f"No endpoint_url configured for backend '{cfg.backend}'.",
            )

        if cfg.backend == "byok_cloud_api" and not cfg.api_key_set:
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="unavailable",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend="byok_cloud_api",
                model_id=cfg.model_id,
                license_id=cfg.license_id or "BYOK",
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message="API key is required for BYOK Cloud Audio API.",
            )

        return self._generate_via_http(
            req,
            out_dir,
            t0,
            conditioning_mode=conditioning_mode,
        )

    def _generate_via_callback(
        self,
        req: NeuralStemRequestV1,
        output_dir: Path,
        t0: float,
    ) -> NeuralStemResponseV1:
        if self._callback is None:
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="unavailable",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend="callback",
                model_id=self.config.model_id,
                license_id=self.config.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message="Callback backend selected but no callback callable is registered.",
            )
        try:
            result = self._callback(req)
            if isinstance(result, NeuralStemResponseV1):
                return result
            if isinstance(result, (bytes, bytearray)):
                return self._finalize_wav_response(bytes(result), req, output_dir, t0=t0)
            if isinstance(result, dict):
                status = str(result.get("status", "ok")).strip().lower()
                if status in ("unavailable", "error"):
                    return NeuralStemResponseV1(
                        request_id=req.request_id,
                        status="unavailable" if status == "unavailable" else "error",
                        role=req.role,
                        bpm=req.bpm,
                        start_bar=req.start_bar,
                        backend="callback",
                        model_id=str(result.get("model_id") or self.config.model_id),
                        license_id=str(result.get("license_id") or self.config.license_id),
                        latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                        error_message=str(result.get("error_message") or "Callback reported failure."),
                    )
                if "audio_bytes" in result and isinstance(result["audio_bytes"], (bytes, bytearray)):
                    return self._finalize_wav_response(
                        bytes(result["audio_bytes"]),
                        req,
                        output_dir,
                        t0=t0,
                        model_id=str(result.get("model_id") or ""),
                        license_id=str(result.get("license_id") or ""),
                    )
                b64_payload = result.get("audio_wav_base64") or result.get("audio_base64")
                if isinstance(b64_payload, str) and b64_payload.strip():
                    wav_bytes = base64.b64decode(b64_payload)
                    return self._finalize_wav_response(
                        wav_bytes,
                        req,
                        output_dir,
                        t0=t0,
                        model_id=str(result.get("model_id") or ""),
                        license_id=str(result.get("license_id") or ""),
                    )
                return validate_neural_stem_response(result)
            raise ValueError(f"Unsupported callback return type: {type(result).__name__}")
        except Exception as exc:
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="error",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend="callback",
                model_id=self.config.model_id,
                license_id=self.config.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message=_scrub_secret(str(exc), self.config.api_key),
            )

    def _generate_via_http(
        self,
        req: NeuralStemRequestV1,
        output_dir: Path,
        t0: float,
        conditioning_mode: Optional[str] = None,
    ) -> NeuralStemResponseV1:
        cfg = self.config
        url = self._generate_url()
        body_bytes = json.dumps(req.to_schema_dict(), ensure_ascii=True).encode("utf-8")
        headers = self._build_headers(include_auth=True)
        headers["Content-Type"] = "application/json"
        if conditioning_mode is not None:
            cleaned_mode = str(conditioning_mode).strip()
            if cleaned_mode:
                headers["X-Apollo-Conditioning-Mode"] = cleaned_mode

        http_req = urllib.request.Request(
            url,
            data=body_bytes,
            method="POST",
            headers=headers,
        )

        try:
            with urllib.request.urlopen(http_req, timeout=cfg.timeout_seconds) as resp:
                content_type = str(resp.headers.get("Content-Type", "")).lower()
                raw_body = resp.read()
        except urllib.error.HTTPError as exc:
            err_body = ""
            try:
                err_body = exc.read().decode("utf-8", errors="replace")[:300]
            except Exception:
                pass
            detail = _scrub_secret(f"HTTP {exc.code}: {err_body}".strip(), cfg.api_key)
            status_val: str = "unavailable" if exc.code in (502, 503, 504) else "error"
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="unavailable" if status_val == "unavailable" else "error",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend=cfg.backend,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message=detail,
            )
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            detail = _scrub_secret(f"Stem endpoint unreachable ({url}): {exc}", cfg.api_key)
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="unavailable",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend=cfg.backend,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message=detail,
            )

        try:
            if raw_body[:4] == b"RIFF" or "audio/wav" in content_type or "audio/x-wav" in content_type:
                _assert_http_wav_not_silent(raw_body)
                return self._finalize_wav_response(raw_body, req, output_dir, t0=t0)

            payload = json.loads(raw_body.decode("utf-8"))
            if not isinstance(payload, dict):
                raise ValueError("Stem server returned non-object JSON payload.")

            remote_status = str(payload.get("status", "ok")).strip().lower()
            model_id = str(payload.get("model_id") or cfg.model_id)
            license_id = str(payload.get("license_id") or cfg.license_id)

            if remote_status in ("unavailable", "error"):
                return NeuralStemResponseV1(
                    request_id=req.request_id,
                    status="unavailable" if remote_status == "unavailable" else "error",
                    role=req.role,
                    bpm=req.bpm,
                    start_bar=req.start_bar,
                    backend=cfg.backend,
                    model_id=model_id,
                    license_id=license_id,
                    latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                    error_message=_scrub_secret(
                        str(payload.get("error_message") or "Remote neural stem endpoint failed."),
                        cfg.api_key,
                    ),
                )

            wav_bytes: Optional[bytes] = None
            b64_data = payload.get("audio_wav_base64") or payload.get("audio_base64")
            if isinstance(b64_data, str) and b64_data.strip():
                wav_bytes = base64.b64decode(b64_data)
            else:
                audio_url = payload.get("audio_url")
                if isinstance(audio_url, str) and audio_url.strip():
                    wav_bytes = self._download_audio_url(audio_url.strip())

            if wav_bytes is None:
                raise ValueError(
                    "Stem server response did not contain 'audio_wav_base64', 'audio_base64', or 'audio_url'."
                )

            _assert_http_wav_not_silent(wav_bytes)
            return self._finalize_wav_response(
                wav_bytes,
                req,
                output_dir,
                t0=t0,
                model_id=model_id,
                license_id=license_id,
            )
        except Exception as exc:
            return NeuralStemResponseV1(
                request_id=req.request_id,
                status="error",
                role=req.role,
                bpm=req.bpm,
                start_bar=req.start_bar,
                backend=cfg.backend,
                model_id=cfg.model_id,
                license_id=cfg.license_id,
                latency_ms=round((time.perf_counter() - t0) * 1000.0, 2),
                error_message=_scrub_secret(str(exc), cfg.api_key),
            )


__all__ = [
    "DEFAULT_STEM_CONFIG_PATH",
    "DEFAULT_STEM_MODEL_ID",
    "DEFAULT_STEM_LICENSE_ID",
    "DEFAULT_PROBE_TIMEOUT_SECONDS",
    "DEFAULT_GENERATE_TIMEOUT_SECONDS",
    "DEFAULT_PEAK_CEILING_LINEAR",
    "DEFAULT_RETURN_STEM_CEILING_LINEAR",
    "DEFAULT_RETURN_STEM_FADE_MS",
    "MAX_SHORTFALL_PAD_SECONDS",
    "StemCallback",
    "StemProviderConfig",
    "load_stem_provider_config",
    "save_stem_provider_config",
    "extract_conditioning_bed_wav",
    "prepare_prewindowed_conditioning_wav",
    "condition_stem_pcm",
    "validate_and_normalize_wav_bytes",
    "NeuralStemProvider",
]
