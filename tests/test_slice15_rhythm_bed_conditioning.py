"""Slice 15 -- Rhythm-Bed Pre-Windowed Handler, Return-Stem Conditioning & Hygiene Tests (Gate G15-4).

Verifies:
- (a) Pre-windowed 8-bar bed WAV @ 120 BPM with ``start_bar=5`` and
  ``conditioning_prewindowed=True`` passes through byte-identically with its
  non-zero marker intact; mismatched-length pre-windowed beds trim/pad from
  ``t=0`` (preserving the marker at ``t=0``) and clean up temp files.
- (b) Control: omitted ``conditioning_prewindowed`` takes the legacy ``start_bar``
  slice path, leaves 0 ``_cond_*`` files in ``output_dir``, and cleans up
  ``_runtime/stem_beds/`` in ``finally:`` on both success and error.
- (c) Pure-stdlib ``condition_stem_pcm`` and ``validate_and_normalize_wav_bytes``
  across 16-bit, 24-bit, and 32-bit signed PCM: DC removal (``|mean| < 1e-4``),
  10 ms raised-cosine head/tail ramps (start/end within ``1e-3`` of ``0``),
  attenuate-only ``DEFAULT_RETURN_STEM_CEILING_LINEAR`` (``0.841``), quiet stem
  not boosted (RMS within ``0.1 dB``), long stem trimmed, ``<= 0.5 s`` shortfall
  padded, and intentionally short ``1.5 s`` clip on ``10.0 s`` request preserved.
- (d) ``notebooks/apollo_slice12_ace_step_colab.py`` syntax, zero top-level heavy
  imports, role-calibrated ``map_conditioning_strength``, upstream pipeline
  signature kwarg detection, sample-rate/duration conformance, and ``--isolate-stem``
  CLI + fallback behavior.
"""

from __future__ import annotations

import ast
import base64
import importlib.util
import io
import math
import struct
import wave
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import pytest

from multimodal_gen.server.config import ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.synthesizers.neural_stem import (
    DEFAULT_PEAK_CEILING_LINEAR,
    DEFAULT_RETURN_STEM_CEILING_LINEAR,
    NeuralStemProvider,
    StemProviderConfig,
    condition_stem_pcm,
    prepare_prewindowed_conditioning_wav,
    validate_and_normalize_wav_bytes,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
COLAB_SCRIPT_PATH = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"


# ---------------------------------------------------------------------------
# Pure-stdlib PCM / WAV test helpers (16 / 24 / 32-bit signed)
# ---------------------------------------------------------------------------


def _full_scale(sampwidth: int) -> float:
    if sampwidth == 2:
        return 32768.0
    if sampwidth == 3:
        return 8388608.0
    if sampwidth == 4:
        return 2147483648.0
    raise ValueError(f"Unsupported sampwidth: {sampwidth}")


def _max_int(sampwidth: int) -> int:
    if sampwidth == 2:
        return 32767
    if sampwidth == 3:
        return 8388607
    if sampwidth == 4:
        return 2147483647
    raise ValueError(f"Unsupported sampwidth: {sampwidth}")


def _encode_pcm(samples: List[float], sampwidth: int) -> bytes:
    max_i = _max_int(sampwidth)
    if sampwidth == 2:
        ints = [max(-max_i, min(max_i, int(round(s * max_i)))) for s in samples]
        return struct.pack(f"<{len(ints)}h", *ints)
    if sampwidth == 4:
        ints = [max(-max_i, min(max_i, int(round(s * max_i)))) for s in samples]
        return struct.pack(f"<{len(ints)}i", *ints)
    if sampwidth == 3:
        out = bytearray(len(samples) * 3)
        pos = 0
        for s in samples:
            val = max(-max_i, min(max_i, int(round(s * max_i))))
            out[pos : pos + 3] = val.to_bytes(3, byteorder="little", signed=True)
            pos += 3
        return bytes(out)
    raise ValueError(f"Unsupported sampwidth: {sampwidth}")


def _decode_pcm(raw_frames: bytes, sampwidth: int) -> List[float]:
    scale = _full_scale(sampwidth)
    if sampwidth == 2:
        count = len(raw_frames) // 2
        return [v / scale for v in struct.unpack(f"<{count}h", raw_frames[: count * 2])]
    if sampwidth == 4:
        count = len(raw_frames) // 4
        return [v / scale for v in struct.unpack(f"<{count}i", raw_frames[: count * 4])]
    if sampwidth == 3:
        count = len(raw_frames) // 3
        mv = memoryview(raw_frames)
        return [
            int.from_bytes(mv[idx : idx + 3], byteorder="little", signed=True) / scale
            for idx in range(0, count * 3, 3)
        ]
    raise ValueError(f"Unsupported sampwidth: {sampwidth}")


def _pack_wav(
    pcm_bytes: bytes,
    *,
    sample_rate: int = 44100,
    nchannels: int = 1,
    sampwidth: int = 2,
) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(nchannels)
        wf.setsampwidth(sampwidth)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm_bytes)
    return buf.getvalue()


def _make_sine_pcm(
    *,
    duration_sec: float,
    sample_rate: int = 44100,
    nchannels: int = 1,
    sampwidth: int = 2,
    freq_hz: float = 440.0,
    amplitude: float = 0.5,
    dc_offset: float = 0.0,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples: List[float] = []
    for i in range(nframes):
        val = amplitude * math.sin(2.0 * math.pi * freq_hz * i / sample_rate) + dc_offset
        if nchannels == 1:
            samples.append(val)
        else:
            for ch in range(nchannels):
                # Slight per-channel phase/DC variation to exercise per-channel DC removal
                ch_dc = dc_offset * (1.0 if ch == 0 else -0.8)
                ch_val = amplitude * math.sin(2.0 * math.pi * freq_hz * i / sample_rate + ch * 0.25) + ch_dc
                samples.append(ch_val)
    return _encode_pcm(samples, sampwidth)


def _make_marker_bed_wav(
    *,
    duration_sec: float,
    sample_rate: int = 16000,
    marker_start_sec: float = 0.0,
    marker_duration_sec: float = 0.5,
    marker_freq_hz: float = 440.0,
    marker_amp: float = 0.6,
) -> bytes:
    """Create a 16-bit mono WAV containing a non-zero tone marker in one window and silence elsewhere."""
    nframes = max(1, int(round(duration_sec * sample_rate)))
    m_start = max(0, int(round(marker_start_sec * sample_rate)))
    m_end = min(nframes, m_start + max(1, int(round(marker_duration_sec * sample_rate))))

    out = bytearray(nframes * 2)
    for i in range(m_start, m_end):
        val = int(round(marker_amp * 32767.0 * math.sin(2.0 * math.pi * marker_freq_hz * i / sample_rate)))
        struct.pack_into("<h", out, i * 2, val)
    return _pack_wav(bytes(out), sample_rate=sample_rate, nchannels=1, sampwidth=2)


def _window_rms(wav_bytes: bytes, start_sec: float, duration_sec: float) -> float:
    with wave.open(io.BytesIO(wav_bytes), "rb") as wf:
        sr = wf.getframerate()
        sw = wf.getsampwidth()
        nch = wf.getnchannels()
        total = wf.getnframes()
        start_f = min(total, max(0, int(round(start_sec * sr))))
        count_f = min(total - start_f, max(1, int(round(duration_sec * sr))))
        wf.setpos(start_f)
        raw = wf.readframes(count_f)
    floats = _decode_pcm(raw, sw)
    if not floats:
        return 0.0
    return math.sqrt(sum(x * x for x in floats) / float(len(floats)))


def _rms(values: List[float]) -> float:
    if not values:
        return 0.0
    return math.sqrt(sum(v * v for v in values) / float(len(values)))


def _load_colab_module() -> Any:
    spec = importlib.util.spec_from_file_location("apollo_slice12_ace_step_colab_s15", COLAB_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# ---------------------------------------------------------------------------
# Gate G15-4 (a): Pre-windowed bed WAV pass-through & mismatched-length clamp/pad
# ---------------------------------------------------------------------------


def test_g15_4a_prewindowed_bed_passthrough_byte_identical(tmp_path: Path) -> None:
    """8-bar @ 120 BPM (16s) pre-windowed bed with start_bar=5 passes through byte-identically."""
    # 8 bars @ 120 BPM (4/4) = 16.0 s; non-zero marker sits at t=0.0..0.5s
    bed_bytes = _make_marker_bed_wav(
        duration_sec=16.0,
        sample_rate=16000,
        marker_start_sec=0.0,
        marker_duration_sec=0.5,
        marker_amp=0.6,
    )
    runtime_beds = tmp_path / "output" / "_runtime" / "stem_beds"
    runtime_beds.mkdir(parents=True, exist_ok=True)
    bed_path = runtime_beds / "rhythm_bed_bar5_8bars.wav"
    bed_path.write_bytes(bed_bytes)

    stems_dir = tmp_path / "output" / "stems"
    captured: List[Dict[str, Any]] = []

    def _cb(req: Any) -> bytes:
        received_path = Path(req.conditioning_audio_path)
        captured.append(
            {
                "path": received_path,
                "path_bytes": received_path.read_bytes(),
                "b64_bytes": base64.b64decode(req.conditioning_audio_base64),
                "start_bar": req.start_bar,
                "duration_bars": req.duration_bars,
            }
        )
        return _pack_wav(_make_sine_pcm(duration_sec=1.0, sample_rate=16000, amplitude=0.4), sample_rate=16000)

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1", license_id="Apache-2.0"),
        callback=_cb,
    )
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(stems_dir)),
        neural_stem_provider=provider,
    )

    resp = srv.dispatch(
        "stems/generate",
        {
            "role": "lead",
            "prompt": "silky g-funk glide lead",
            "bpm": 120.0,
            "start_bar": 5,
            "duration_bars": 8,
            "conditioning_audio_path": str(bed_path),
            "conditioning_prewindowed": True,
            "output_dir": str(stems_dir),
        },
        req_id=101,
    )
    assert "result" in resp
    assert resp["result"]["ok"] is True
    assert resp["result"]["status"] == "ok"
    assert len(captured) == 1

    # Byte-identical pass-through (never sliced at start_bar=5!)
    assert captured[0]["path"] == bed_path
    assert captured[0]["path_bytes"] == bed_bytes
    assert captured[0]["b64_bytes"] == bed_bytes
    assert _window_rms(captured[0]["b64_bytes"], 0.0, 0.5) > 0.3

    # Output stems dir stays completely clean of temp _cond_* files
    assert list(stems_dir.glob("_cond_*")) == []


@pytest.mark.parametrize("bed_duration_sec", [12.0, 20.0])
def test_g15_4a_prewindowed_mismatched_length_trims_or_pads_from_t0(
    tmp_path: Path,
    bed_duration_sec: float,
) -> None:
    """Mismatched-length pre-windowed bed (shorter 6-bar or longer 10-bar) trims/pads from t=0."""
    bed_bytes = _make_marker_bed_wav(
        duration_sec=bed_duration_sec,
        sample_rate=16000,
        marker_start_sec=0.0,
        marker_duration_sec=0.5,
        marker_amp=0.55,
    )
    bed_path = tmp_path / f"prewin_{int(bed_duration_sec)}s.wav"
    bed_path.write_bytes(bed_bytes)

    stems_dir = tmp_path / "output" / "stems"
    bed_temp_dir = stems_dir.parent / "_runtime" / "stem_beds"
    captured_bytes: List[bytes] = []
    captured_paths: List[Path] = []

    def _cb(req: Any) -> bytes:
        captured_paths.append(Path(req.conditioning_audio_path))
        captured_bytes.append(base64.b64decode(req.conditioning_audio_base64))
        return _pack_wav(_make_sine_pcm(duration_sec=1.0, sample_rate=16000, amplitude=0.4), sample_rate=16000)

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1", license_id="Apache-2.0"),
        callback=_cb,
    )
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(stems_dir)),
        neural_stem_provider=provider,
    )

    resp = srv.dispatch(
        "stems/generate",
        {
            "role": "strings",
            "prompt": "warm legato strings",
            "bpm": 120.0,
            "start_bar": 5,
            "duration_bars": 8,
            "conditioning_audio_path": str(bed_path),
            "conditioning_prewindowed": True,
            "output_dir": str(stems_dir),
        },
        req_id=102,
    )
    assert resp["result"]["ok"] is True
    assert len(captured_bytes) == 1

    # Exact 8-bar (16.0 s) window with marker preserved at t=0 (never sliced at start_bar=5)
    with wave.open(io.BytesIO(captured_bytes[0]), "rb") as wf:
        assert wf.getnframes() == int(round(16.0 * wf.getframerate()))
    assert _window_rms(captured_bytes[0], 0.0, 0.5) > 0.3

    # Temp file lived in _runtime/stem_beds and was removed in finally:
    assert captured_paths[0].parent == bed_temp_dir
    assert not captured_paths[0].exists()
    assert list(stems_dir.glob("_cond_*")) == []
    assert list(bed_temp_dir.glob("_cond_*")) == []


def test_prepare_prewindowed_conditioning_wav_unit(tmp_path: Path) -> None:
    """Direct unit check on prepare_prewindowed_conditioning_wav pass-through vs trim/pad."""
    exact_wav = tmp_path / "exact_4bars.wav"
    exact_wav.write_bytes(_make_marker_bed_wav(duration_sec=8.0, sample_rate=16000))
    temp_out = tmp_path / "tmp_slice.wav"

    path_used, created = prepare_prewindowed_conditioning_wav(
        source_wav_path=exact_wav,
        duration_bars=4,
        bpm=120.0,
        temp_output_path=temp_out,
    )
    assert path_used == exact_wav
    assert created is False
    assert not temp_out.exists()

    short_wav = tmp_path / "short_2bars.wav"
    short_wav.write_bytes(_make_marker_bed_wav(duration_sec=4.0, sample_rate=16000, marker_start_sec=0.0))
    path_used2, created2 = prepare_prewindowed_conditioning_wav(
        source_wav_path=short_wav,
        duration_bars=4,
        bpm=120.0,
        temp_output_path=temp_out,
    )
    assert path_used2 == temp_out
    assert created2 is True
    assert temp_out.is_file()
    with wave.open(str(temp_out), "rb") as wf:
        assert wf.getnframes() == int(round(8.0 * 16000))
    assert _window_rms(temp_out.read_bytes(), 0.0, 0.5) > 0.3


# ---------------------------------------------------------------------------
# Gate G15-4 (b & e & g): Legacy start_bar control + _runtime/stem_beds hygiene
# ---------------------------------------------------------------------------


def test_g15_4b_legacy_slice_control_and_temp_hygiene_on_success_and_error(tmp_path: Path) -> None:
    """Omitted conditioning_prewindowed takes legacy start_bar slice, leaves 0 _cond_* in output_dir, and cleans _runtime/stem_beds on success AND error."""
    # Full 8-bar @ 120 BPM (16s) song with non-zero marker ONLY at bar 5 (t=8.0..8.5s)
    full_song_bytes = _make_marker_bed_wav(
        duration_sec=16.0,
        sample_rate=16000,
        marker_start_sec=8.0,
        marker_duration_sec=0.5,
        marker_amp=0.6,
    )
    full_song_path = tmp_path / "full_song.wav"
    full_song_path.write_bytes(full_song_bytes)

    stems_dir = tmp_path / "output" / "stems"
    bed_temp_dir = stems_dir.parent / "_runtime" / "stem_beds"
    captured_bytes: List[bytes] = []
    captured_paths: List[Path] = []

    def _ok_cb(req: Any) -> bytes:
        captured_paths.append(Path(req.conditioning_audio_path))
        captured_bytes.append(base64.b64decode(req.conditioning_audio_base64))
        return _pack_wav(_make_sine_pcm(duration_sec=1.0, sample_rate=16000, amplitude=0.4), sample_rate=16000)

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1", license_id="Apache-2.0"),
        callback=_ok_cb,
    )
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(stems_dir)),
        neural_stem_provider=provider,
    )

    resp = srv.dispatch(
        "stems/generate",
        {
            "role": "pad",
            "prompt": "warm analog pad",
            "bpm": 120.0,
            "start_bar": 5,
            "duration_bars": 2,
            "conditioning_audio_path": str(full_song_path),
            "output_dir": str(stems_dir),
        },
        req_id=201,
    )
    assert resp["result"]["ok"] is True
    assert len(captured_bytes) == 1

    # Legacy slice extracted bars 5..6 (4.0 s), so the bar-5 marker lands at t=0.0..0.5s!
    with wave.open(io.BytesIO(captured_bytes[0]), "rb") as wf:
        assert wf.getnframes() == int(round(4.0 * wf.getframerate()))
    assert _window_rms(captured_bytes[0], 0.0, 0.5) > 0.3

    # Hygiene: temp slice was routed to _runtime/stem_beds/ (NEVER out_dir) and deleted in finally:
    assert captured_paths[0].parent == bed_temp_dir
    assert not captured_paths[0].exists()
    assert list(stems_dir.glob("_cond_*")) == []
    assert list(bed_temp_dir.glob("_cond_*")) == []

    # Error path: callback raises -> temp slice is STILL deleted in finally:
    def _boom_cb(_req: Any) -> bytes:
        raise RuntimeError("simulated provider crash")

    err_provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1", license_id="Apache-2.0"),
        callback=_boom_cb,
    )
    err_srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(stems_dir)),
        neural_stem_provider=err_provider,
    )
    err_resp = err_srv.dispatch(
        "stems/generate",
        {
            "role": "pad",
            "prompt": "warm analog pad",
            "bpm": 120.0,
            "start_bar": 5,
            "duration_bars": 2,
            "conditioning_audio_path": str(full_song_path),
            "output_dir": str(stems_dir),
        },
        req_id=202,
    )
    assert err_resp["result"]["ok"] is False
    assert err_resp["result"]["status"] == "error"
    assert list(stems_dir.glob("_cond_*")) == []
    assert list(bed_temp_dir.glob("_cond_*")) == []


# ---------------------------------------------------------------------------
# Gate G15-4 (c): Pure-stdlib condition_stem_pcm across 16 / 24 / 32-bit PCM
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("sampwidth", [2, 3, 4])
@pytest.mark.parametrize("nchannels", [1, 2])
def test_g15_4c_condition_stem_pcm_dc_fades_and_ceiling_across_bit_depths(
    tmp_path: Path,
    sampwidth: int,
    nchannels: int,
) -> None:
    sr = 22050
    dur = 0.6

    # 1. DC offset (+0.05) + 10 ms raised-cosine head/tail ramps
    raw_dc_pcm = _make_sine_pcm(
        duration_sec=dur,
        sample_rate=sr,
        nchannels=nchannels,
        sampwidth=sampwidth,
        freq_hz=220.0,
        amplitude=0.4,
        dc_offset=0.05,
    )
    cond_pcm, cond_frames = condition_stem_pcm(
        raw_dc_pcm,
        nchannels=nchannels,
        sampwidth=sampwidth,
        sample_rate=sr,
        expected_duration_seconds=dur,
        fade_ms=10.0,
    )
    assert cond_frames == int(round(dur * sr))
    decoded = _decode_pcm(cond_pcm, sampwidth)

    # Per-channel DC mean < 1e-4
    for ch in range(nchannels):
        ch_samples = decoded[ch::nchannels]
        ch_mean = sum(ch_samples) / float(len(ch_samples))
        assert abs(ch_mean) < 1e-4, f"DC mean too high for sw={sampwidth}, ch={ch}: {ch_mean}"

        # Head and tail samples within 1e-3 of 0.0
        assert abs(ch_samples[0]) < 1e-3
        assert abs(ch_samples[-1]) < 1e-3
        # Mid-region stays strong (not crushed by fades)
        mid = len(ch_samples) // 2
        assert max(abs(x) for x in ch_samples[mid - 200 : mid + 200]) > 0.35

    # 2. Hot stem (> 0.841) -> peak <= DEFAULT_RETURN_STEM_CEILING_LINEAR + 0.002
    hot_wav = _pack_wav(
        _make_sine_pcm(
            duration_sec=dur,
            sample_rate=sr,
            nchannels=nchannels,
            sampwidth=sampwidth,
            freq_hz=330.0,
            amplitude=0.95,
            dc_offset=0.04,
        ),
        sample_rate=sr,
        nchannels=nchannels,
        sampwidth=sampwidth,
    )
    hot_path, out_sr, out_dur = validate_and_normalize_wav_bytes(
        hot_wav,
        tmp_path / f"hot_sw{sampwidth}_ch{nchannels}.wav",
        ceiling_linear=DEFAULT_RETURN_STEM_CEILING_LINEAR,
        condition=True,
        expected_duration_seconds=dur,
    )
    assert out_sr == sr
    assert out_dur == pytest.approx(dur, abs=1e-3)
    with wave.open(str(hot_path), "rb") as wf:
        hot_samples = _decode_pcm(wf.readframes(wf.getnframes()), sampwidth)
    hot_peak = max(abs(x) for x in hot_samples)
    assert hot_peak <= DEFAULT_RETURN_STEM_CEILING_LINEAR + 0.002
    assert hot_peak >= DEFAULT_RETURN_STEM_CEILING_LINEAR - 0.02

    # 3. Quiet stem below ceiling -> NOT boosted (interior RMS ratio within 0.1 dB)
    quiet_pcm = _make_sine_pcm(
        duration_sec=dur,
        sample_rate=sr,
        nchannels=nchannels,
        sampwidth=sampwidth,
        freq_hz=220.0,
        amplitude=0.25,
        dc_offset=0.0,
    )
    quiet_wav = _pack_wav(quiet_pcm, sample_rate=sr, nchannels=nchannels, sampwidth=sampwidth)
    quiet_path, _, _ = validate_and_normalize_wav_bytes(
        quiet_wav,
        tmp_path / f"quiet_sw{sampwidth}_ch{nchannels}.wav",
        ceiling_linear=DEFAULT_RETURN_STEM_CEILING_LINEAR,
        condition=True,
        expected_duration_seconds=dur,
    )
    with wave.open(str(quiet_path), "rb") as wf:
        quiet_out = _decode_pcm(wf.readframes(wf.getnframes()), sampwidth)
    quiet_in = _decode_pcm(quiet_pcm, sampwidth)

    # Compare interior (excluding 20 ms margin at head/tail)
    margin = int(round(0.020 * sr)) * nchannels
    rms_in = _rms(quiet_in[margin:-margin])
    rms_out = _rms(quiet_out[margin:-margin])
    db_diff = abs(20.0 * math.log10(max(1e-12, rms_out) / max(1e-12, rms_in)))
    assert db_diff < 0.1


def test_g15_4c_condition_stem_pcm_trim_small_pad_and_short_clip_guard() -> None:
    sr = 16000

    # Long stem (2.3s for 2.0s expected) -> exact trim to 2.0s
    long_pcm = _make_sine_pcm(duration_sec=2.3, sample_rate=sr, amplitude=0.5)
    trimmed_pcm, trimmed_frames = condition_stem_pcm(
        long_pcm,
        nchannels=1,
        sampwidth=2,
        sample_rate=sr,
        expected_duration_seconds=2.0,
    )
    assert trimmed_frames == int(round(2.0 * sr))
    assert len(trimmed_pcm) == trimmed_frames * 2

    # Small shortfall <= 0.5s (1.75s for 2.0s expected) -> zero-padded to exact 2.0s
    shortfall_pcm = _make_sine_pcm(duration_sec=1.75, sample_rate=sr, amplitude=0.5)
    padded_pcm, padded_frames = condition_stem_pcm(
        shortfall_pcm,
        nchannels=1,
        sampwidth=2,
        sample_rate=sr,
        expected_duration_seconds=2.0,
    )
    assert padded_frames == int(round(2.0 * sr))
    assert len(padded_pcm) == padded_frames * 2

    # Large shortfall > 0.5s (1.5s mock clip on 10.0s request) -> NEVER expanded
    mock_short_pcm = _make_sine_pcm(duration_sec=1.5, sample_rate=sr, amplitude=0.5)
    kept_pcm, kept_frames = condition_stem_pcm(
        mock_short_pcm,
        nchannels=1,
        sampwidth=2,
        sample_rate=sr,
        expected_duration_seconds=10.0,
    )
    assert kept_frames == int(round(1.5 * sr))
    assert len(kept_pcm) == kept_frames * 2


def test_g15_4c_backward_compat_and_provider_finalize_ceiling(tmp_path: Path) -> None:
    """Direct validate_and_normalize_wav_bytes defaults stay untouched; provider _finalize uses 0.841 + condition=True."""
    assert DEFAULT_PEAK_CEILING_LINEAR == pytest.approx(0.891, abs=1e-6)
    assert DEFAULT_RETURN_STEM_CEILING_LINEAR == pytest.approx(0.841, abs=1e-6)

    sr = 22050
    hot_with_dc = _pack_wav(
        _make_sine_pcm(duration_sec=0.5, sample_rate=sr, amplitude=0.92, dc_offset=0.05),
        sample_rate=sr,
    )

    # Direct caller with condition=False preserves original -1.0 dBFS ceiling and DC
    direct_path, _, _ = validate_and_normalize_wav_bytes(hot_with_dc, tmp_path / "direct.wav")
    with wave.open(str(direct_path), "rb") as wf:
        direct_samples = _decode_pcm(wf.readframes(wf.getnframes()), 2)
    assert max(abs(x) for x in direct_samples) == pytest.approx(DEFAULT_PEAK_CEILING_LINEAR, abs=0.01)
    assert abs(sum(direct_samples) / len(direct_samples)) > 0.02

    # NeuralStemProvider._finalize_wav_response uses condition=True and 0.841 ceiling
    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1", license_id="Apache-2.0"),
        callback=lambda _req: hot_with_dc,
    )
    resp = provider.generate_stem(
        {"request_id": "s15-fin", "role": "lead", "prompt": "smooth lead", "bpm": 120.0, "duration_bars": 4},
        output_dir=tmp_path / "out",
    )
    assert resp.status == "ok"
    # 0.5s clip on 8.0s request is NOT padded (> 0.5s shortfall)
    assert resp.duration_seconds == pytest.approx(0.5, abs=1e-3)
    with wave.open(resp.audio_path, "rb") as wf:
        fin_samples = _decode_pcm(wf.readframes(wf.getnframes()), 2)
    assert max(abs(x) for x in fin_samples) <= DEFAULT_RETURN_STEM_CEILING_LINEAR + 0.002
    assert abs(sum(fin_samples) / len(fin_samples)) < 1e-4
    assert abs(fin_samples[0]) < 1e-3
    assert abs(fin_samples[-1]) < 1e-3


# ---------------------------------------------------------------------------
# Gate G15-4 (d): Colab ACE-Step script syntax, strength map, anti-bleed & zero heavy imports
# ---------------------------------------------------------------------------


def test_g15_4d_colab_script_syntax_zero_heavy_imports_and_strength_map() -> None:
    assert COLAB_SCRIPT_PATH.is_file()
    source = COLAB_SCRIPT_PATH.read_text(encoding="utf-8")
    tree = ast.parse(source)

    # Zero top-level heavy imports
    forbidden_top_level = {
        "torch",
        "torchaudio",
        "numpy",
        "scipy",
        "librosa",
        "soundfile",
        "demucs",
        "fastapi",
        "uvicorn",
        "acestep",
    }
    for node in tree.body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                root = alias.name.split(".")[0]
                assert root not in forbidden_top_level, f"Heavy top-level import found: {alias.name}"
        elif isinstance(node, ast.ImportFrom) and node.module:
            root = node.module.split(".")[0]
            assert root not in forbidden_top_level, f"Heavy top-level import found: {node.module}"

    mod = _load_colab_module()

    # Role-calibrated map_conditioning_strength at default 0.7 lands in exact sweet spots
    for role in ("pad", "strings"):
        s = mod.map_conditioning_strength(role, 0.7)
        assert 0.28 <= s <= 0.35, f"{role} default strength out of range: {s}"
    for role in ("lead", "solo", "vocal_texture"):
        s = mod.map_conditioning_strength(role, 0.7)
        assert 0.30 <= s <= 0.40, f"{role} default strength out of range: {s}"
    for role in ("guitar", "brass"):
        s = mod.map_conditioning_strength(role, 0.7)
        assert 0.38 <= s <= 0.45, f"{role} default strength out of range: {s}"

    # Clamped within [0.18, 0.52] across extreme mix levels
    for role in ("pad", "strings", "lead", "solo", "vocal_texture", "guitar", "brass"):
        lo_val = mod.map_conditioning_strength(role, 0.0)
        hi_val = mod.map_conditioning_strength(role, 1.0)
        assert 0.18 <= lo_val <= hi_val <= 0.52

    # CLI flag --isolate-stem supports auto | demucs | off
    assert mod.parse_args([]).isolate_stem == "auto"
    assert mod.parse_args(["--isolate-stem", "demucs"]).isolate_stem == "demucs"
    assert mod.parse_args(["--isolate-stem", "off"]).isolate_stem == "off"


def test_g15_4d_colab_pipeline_signature_detection_and_resampling() -> None:
    mod = _load_colab_module()

    cond_wav = _pack_wav(_make_sine_pcm(duration_sec=0.25, sample_rate=16000, amplitude=0.3), sample_rate=16000)
    cond_b64 = base64.b64encode(cond_wav).decode("ascii")

    # 1. Upstream ACE-Step signature (supports audio2audio_enable, negative_prompt, cfg_type, use_erg_tag)
    #    Outputs 48000 Hz WAV -> runtime conforms to requested 44100 Hz & exact duration!
    recorded_upstream: List[Dict[str, Any]] = []

    class _UpstreamAceStepStub:
        def __call__(
            self,
            *,
            audio_duration: float,
            prompt: str,
            lyrics: str,
            infer_step: int,
            guidance_scale: float,
            manual_seeds: List[int],
            save_path: str,
            task: str = "text2music",
            audio2audio_enable: bool = False,
            ref_audio_input: Optional[str] = None,
            ref_audio_strength: float = 0.5,
            negative_prompt: str = "",
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            recorded_upstream.append(
                {
                    "task": task,
                    "audio2audio_enable": audio2audio_enable,
                    "ref_audio_input": ref_audio_input,
                    "ref_audio_strength": ref_audio_strength,
                    "negative_prompt": negative_prompt,
                    "cfg_type": cfg_type,
                    "use_erg_tag": use_erg_tag,
                }
            )
            # Emit 48 kHz WAV slightly longer than requested 0.25 s
            out_bytes = _pack_wav(
                _make_sine_pcm(duration_sec=0.30, sample_rate=48000, amplitude=0.4),
                sample_rate=48000,
            )
            Path(save_path).write_bytes(out_bytes)
            return [save_path]

    rt = mod.AceStepRuntime(isolate_stem="off")
    rt._pipeline = _UpstreamAceStepStub()

    wav_out = rt.generate_wav_bytes(
        {
            "role": "pad",
            "prompt": "warm evolving synth pad",
            "bpm": 120.0,
            "key": "C",
            "mode": "minor",
            "duration_seconds": 0.25,
            "sample_rate": 44100,
            "conditioning_audio_base64": cond_b64,
            "conditioning_mix_level": 0.7,
        }
    )
    assert len(recorded_upstream) == 1
    call = recorded_upstream[0]
    assert call["audio2audio_enable"] is True
    assert call["task"] == "text2music"
    assert 0.28 <= call["ref_audio_strength"] <= 0.35
    assert call["negative_prompt"]
    assert call["cfg_type"] == "apg"
    assert call["use_erg_tag"] is True

    with wave.open(io.BytesIO(wav_out), "rb") as wf:
        assert wf.getframerate() == 44100
        assert wf.getnframes() == int(round(0.25 * 44100))

    # 2. Legacy signature without audio2audio_enable -> falls back to task="audio2audio"
    recorded_legacy: List[Dict[str, Any]] = []

    class _LegacyAceStepStub:
        def __call__(
            self,
            *,
            audio_duration: float,
            prompt: str,
            lyrics: str,
            infer_step: int,
            guidance_scale: float,
            manual_seeds: List[int],
            save_path: str,
            task: str = "audio2audio",
            ref_audio_input: Optional[str] = None,
            ref_audio_strength: float = 0.5,
        ) -> List[str]:
            recorded_legacy.append(
                {
                    "task": task,
                    "ref_audio_strength": ref_audio_strength,
                }
            )
            out_bytes = _pack_wav(
                _make_sine_pcm(duration_sec=0.25, sample_rate=44100, amplitude=0.4),
                sample_rate=44100,
            )
            Path(save_path).write_bytes(out_bytes)
            return [save_path]

    rt_legacy = mod.AceStepRuntime(isolate_stem="auto")
    rt_legacy._pipeline = _LegacyAceStepStub()
    wav_out2 = rt_legacy.generate_wav_bytes(
        {
            "role": "guitar",
            "prompt": "clean funk rhythm guitar",
            "bpm": 110.0,
            "duration_seconds": 0.25,
            "sample_rate": 44100,
            "conditioning_audio_base64": cond_b64,
            "conditioning_mix_level": 0.7,
        }
    )
    assert len(recorded_legacy) == 1
    assert recorded_legacy[0]["task"] == "audio2audio"
    assert 0.38 <= recorded_legacy[0]["ref_audio_strength"] <= 0.45
    with wave.open(io.BytesIO(wav_out2), "rb") as wf:
        assert wf.getframerate() == 44100
        assert wf.getnframes() == int(round(0.25 * 44100))
