"""Track C Pillar 1 — Single-Instrument Neural Stem Purity Gates (TC1-01..06).

Verifies:
- TC1-01: Zero heavy top-level imports in ``stem_purity.py`` and ``apollo_slice12_ace_step_colab.py``.
- TC1-02: Generalized 14-role competing-instrument prompt scrubber (preserves target role & mood).
- TC1-03: Pure-stdlib ``analyze_stem_purity`` accurately scores clean stems vs sub-bass, high-band,
          percussive drum-transient, and DC-offset contamination across roles.
- TC1-04: Zero-VRAM ``clean_stem_bleed_wav_bytes`` is zero-copy pass-through on clean stems,
          cleans real sub-bass / high-band / transient / DC bleed cleanly, and enforces the
          strict non-collapse safety guard.
- TC1-05: ``AceStepRuntime`` conditional ``prompt_only`` Demucs bleed gate (0 extra overhead on
          clean stems; activates Demucs on bleed-flagged ``prompt_only`` stems) and 1-shot
          clean-seed purity retry on severe unresolved bleed.
- TC1-06: End-to-end ``NeuralStemProvider`` + frozen ``NeuralStemResponseV1`` strictness +
          JSON-RPC ``stems.generate`` additive ``purity`` diagnostics.
"""

from __future__ import annotations

import ast
import importlib.util
import io
import math
import struct
import sys
import types
import wave
from pathlib import Path
from typing import Any, Dict, List, Tuple

import pytest

from apollo_colab_kit.schemas.neural_stem import validate_neural_stem_response
from multimodal_gen.server.config import ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.synthesizers.neural_stem import NeuralStemProvider, StemProviderConfig
from multimodal_gen.synthesizers.stem_purity import (
    ROLE_PURITY_PROFILES,
    STEM_PURITY_VERSION,
    analyze_stem_purity,
    clean_stem_bleed_wav_bytes,
    strip_competing_instruments_for_role,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
PURITY_MODULE_PATH = REPO_ROOT / "multimodal_gen" / "synthesizers" / "stem_purity.py"
COLAB_SCRIPT_PATH = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"


def _load_colab_module(name: str = "apollo_slice12_ace_step_colab_tc1") -> Any:
    spec = importlib.util.spec_from_file_location(name, COLAB_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _make_wav_from_mono(
    mono: List[float],
    *,
    sample_rate: int = 44100,
    nchannels: int = 2,
) -> bytes:
    interleaved: List[int] = []
    for x in mono:
        clamped = max(-1.0, min(1.0, x))
        val = max(-32767, min(32767, int(round(clamped * 32767.0))))
        for _ in range(nchannels):
            interleaved.append(val)
    pcm = struct.pack(f"<{len(interleaved)}h", *interleaved)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(nchannels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


def _make_tone_wav(
    freqs_amps: List[Tuple[float, float]],
    *,
    duration_sec: float = 0.6,
    sample_rate: int = 44100,
    dc_offset: float = 0.0,
    nchannels: int = 2,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    two_pi = 2.0 * math.pi
    mono: List[float] = [dc_offset] * nframes
    for freq, amp in freqs_amps:
        inc = two_pi * freq / float(sample_rate)
        for i in range(nframes):
            mono[i] += amp * math.sin(inc * i)
    return _make_wav_from_mono(mono, sample_rate=sample_rate, nchannels=nchannels)


def _make_strings_with_drum_spikes_wav(
    *,
    duration_sec: float = 1.0,
    sample_rate: int = 22050,
    spike_amp: float = 0.72,
) -> bytes:
    """Create a smooth sustained 330 Hz bowed bed contaminated with sharp periodic drum hits."""
    nframes = int(round(duration_sec * sample_rate))
    two_pi = 2.0 * math.pi
    mono = [0.08 * math.sin(two_pi * 330.0 * i / sample_rate) for i in range(nframes)]
    spike_len = int(round(0.010 * sample_rate))  # 10 ms sharp drum transient
    # Inject 4 crisp drum-like impulses spaced 220 ms apart
    for beat_idx in range(4):
        start = int(round((0.12 + beat_idx * 0.22) * sample_rate))
        for k in range(spike_len):
            idx = start + k
            if idx >= nframes:
                break
            env = math.exp(-k / max(1.0, 0.003 * sample_rate))
            # Deterministic pseudo-noise burst + punchy snap
            burst = math.sin(two_pi * 1750.0 * k / sample_rate) * 0.6 + math.sin(two_pi * 3100.0 * k / sample_rate) * 0.4
            mono[idx] += spike_amp * env * burst
    return _make_wav_from_mono(mono, sample_rate=sample_rate, nchannels=2)


# ---------------------------------------------------------------------------
# TC1-01: Zero Heavy Top-Level Imports (AST Check)
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("path", [PURITY_MODULE_PATH, COLAB_SCRIPT_PATH])
def test_tc1_01_zero_heavy_top_level_imports(path: Path) -> None:
    forbidden = {
        "torch",
        "torchaudio",
        "diffusers",
        "acestep",
        "demucs",
        "soundfile",
        "scipy",
        "numpy",
        "librosa",
        "fastapi",
        "uvicorn",
    }
    tree = ast.parse(path.read_text(encoding="utf-8"))
    found: List[str] = []
    for node in tree.body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                root = alias.name.split(".")[0]
                if root in forbidden:
                    found.append(root)
        elif isinstance(node, ast.ImportFrom) and node.module:
            root = node.module.split(".")[0]
            if root in forbidden:
                found.append(root)
    assert not found, f"Forbidden top-level heavy imports in {path.name}: {found}"


# ---------------------------------------------------------------------------
# TC1-02: Generalized 14-Role Competing-Instrument Prompt Scrubber
# ---------------------------------------------------------------------------


def test_tc1_02_generalized_14_role_prompt_scrubber() -> None:
    assert len(ROLE_PURITY_PROFILES) == 14

    # Strings stem inherits boom-bap full-band prompt -> scrubs drums, piano, 808 bass, horns; keeps mood & strings
    cleaned_strings = strip_competing_instruments_for_role(
        "emotional cinematic strings with punchy drums, dusty rhodes piano, 808 bass, and trumpets",
        "strings",
    )
    low_str = cleaned_strings.lower()
    assert "strings" in low_str and "cinematic" in low_str and "emotional" in low_str
    for forbidden in ("drums", "rhodes", "piano", "808 bass", "trumpets"):
        assert forbidden not in low_str

    # Guitar stem scrubs piano, brass, strings, drums; preserves acoustic guitar & groove mood
    cleaned_guitar = strip_competing_instruments_for_role(
        "warm acoustic guitar fingerpicking over snare drums, grand piano, and saxophones",
        "guitar",
    )
    low_gtr = cleaned_guitar.lower()
    assert "acoustic guitar" in low_gtr and "fingerpicking" in low_gtr
    for forbidden in ("snare", "drums", "piano", "saxophones"):
        assert forbidden not in low_gtr

    # Bass stem scrubs kick/snare/hi-hat/piano/guitar; keeps upright bass & jazzy feel
    cleaned_bass = strip_competing_instruments_for_role(
        "warm jazzy upright bass walking groove with brushed snare, hi-hat, and piano chords",
        "bass",
    )
    low_bass = cleaned_bass.lower()
    assert "upright bass" in low_bass and "jazzy" in low_bass
    for forbidden in ("snare", "hi-hat", "piano"):
        assert forbidden not in low_bass

    # Verify apollo_slice12_ace_step_colab.build_stem_caption delegates cleanly for all roles
    mod = _load_colab_module("apollo_slice12_ace_step_colab_tc1_02")
    cap_woodwinds = mod.build_stem_caption(
        "woodwinds",
        "airy flute melody with heavy 808 bass and electric guitar",
        genre="jazz",
        bpm=96.0,
        key="D",
        mode="dorian",
    ).lower()
    assert "flute" in cap_woodwinds
    assert "808 bass" not in cap_woodwinds
    assert "electric guitar" not in cap_woodwinds


# ---------------------------------------------------------------------------
# TC1-03: Pure-Stdlib Purity Analyzer Accuracy
# ---------------------------------------------------------------------------


def test_tc1_03_purity_analyzer_scores_clean_vs_bleed_stems() -> None:
    # 1. Clean solo brass (440 Hz + 880 Hz) -> high purity, zero bleed flags
    clean_brass = _make_tone_wav([(440.0, 0.25), (880.0, 0.12)], duration_sec=0.5)
    rep_clean = analyze_stem_purity(clean_brass, "brass")
    assert rep_clean.purity_score >= 0.95
    assert rep_clean.bleed_flags == ()
    assert rep_clean.needs_bleed_strip is False
    assert rep_clean.needs_spectral_cleanup is False
    assert rep_clean.purity_version == STEM_PURITY_VERSION

    # 2. Brass contaminated with loud 55 Hz kick/808 sub-bass bleed
    muddy_brass = _make_tone_wav([(55.0, 0.35), (440.0, 0.22)], duration_sec=0.6)
    rep_muddy = analyze_stem_purity(muddy_brass, "brass")
    assert "sub_bass_bleed" in rep_muddy.bleed_flags
    assert rep_muddy.sub_bass_ratio > 0.40
    assert rep_muddy.purity_score < 0.72
    assert rep_muddy.needs_bleed_strip is True
    assert rep_muddy.needs_spectral_cleanup is True

    # 3. Bass contaminated with bright 6500 Hz hi-hat/cymbal bleed
    bright_bass = _make_tone_wav([(65.0, 0.30), (6500.0, 0.24)], duration_sec=0.5)
    rep_bass = analyze_stem_purity(bright_bass, "bass")
    assert "high_band_bleed" in rep_bass.bleed_flags
    assert rep_bass.high_band_ratio > 0.25
    assert rep_bass.needs_spectral_cleanup is True

    # 4. Sustained strings contaminated with sharp percussive drum hits
    spiky_strings = _make_strings_with_drum_spikes_wav(duration_sec=1.0, spike_amp=0.72)
    rep_strings = analyze_stem_purity(spiky_strings, "strings")
    assert "percussive_drum_bleed" in rep_strings.bleed_flags
    assert rep_strings.percussive_transient_ratio > 0.09
    assert rep_strings.needs_spectral_cleanup is True

    # 5. DC offset contamination
    dc_brass = _make_tone_wav([(440.0, 0.22)], duration_sec=0.4, dc_offset=0.06)
    rep_dc = analyze_stem_purity(dc_brass, "brass")
    assert "dc_offset" in rep_dc.bleed_flags
    assert rep_dc.needs_spectral_cleanup is True


# ---------------------------------------------------------------------------
# TC1-04: Zero-VRAM Spectral Cleanup + Zero-Copy Pass-Through + Non-Collapse Guard
# ---------------------------------------------------------------------------


def test_tc1_04_spectral_cleanup_zero_copy_and_non_collapse_guard() -> None:
    # 1. Clean brass stem -> exact zero-copy pass-through
    clean_brass = _make_tone_wav([(440.0, 0.28), (880.0, 0.10)], duration_sec=0.5)
    out_clean, b_clean, a_clean, acts_clean = clean_stem_bleed_wav_bytes(clean_brass, "brass")
    assert out_clean is clean_brass
    assert acts_clean == []
    assert b_clean.purity_score == a_clean.purity_score >= 0.95

    # 2. Muddy brass (55 Hz kick + 440 Hz horn) -> sub-bass HPF strips 55 Hz bleed cleanly
    muddy_brass = _make_tone_wav([(55.0, 0.35), (440.0, 0.22)], duration_sec=0.6)
    out_brass, b_brass, a_brass, acts_brass = clean_stem_bleed_wav_bytes(muddy_brass, "brass")
    assert any(a.startswith("sub_bass_hpf_") for a in acts_brass)
    assert a_brass.sub_bass_ratio < 0.04
    assert a_brass.purity_score > b_brass.purity_score + 0.30
    assert "sub_bass_bleed" not in a_brass.bleed_flags
    assert out_brass != muddy_brass

    # 3. Bass with 6500 Hz cymbal bleed -> LPF strips high-band bleed while keeping 65 Hz fundamental
    bright_bass = _make_tone_wav([(65.0, 0.30), (6500.0, 0.24)], duration_sec=0.5)
    out_bass, b_bass, a_bass, acts_bass = clean_stem_bleed_wav_bytes(bright_bass, "bass")
    assert any(a.startswith("high_band_lpf_") for a in acts_bass)
    assert a_bass.high_band_ratio < 0.04
    assert a_bass.purity_score > b_bass.purity_score + 0.20
    assert a_bass.rms_dbfs > -22.0

    # 4. Sustained strings with percussive drum spikes -> transient tamer lowers spike ratio
    spiky_strings = _make_strings_with_drum_spikes_wav(duration_sec=1.0, spike_amp=0.72)
    _, b_str, a_str, acts_str = clean_stem_bleed_wav_bytes(spiky_strings, "strings")
    assert "transient_bleed_tamer" in acts_str
    assert a_str.percussive_transient_ratio < b_str.percussive_transient_ratio
    assert a_str.purity_score >= b_str.purity_score

    # 5. Strict non-collapse guard: pure 45 Hz signal on "brass" would drop > 12 dB under 105 Hz HPF -> rejected
    sub_only = _make_tone_wav([(45.0, 0.30)], duration_sec=0.5)
    out_sub, b_sub, a_sub, acts_sub = clean_stem_bleed_wav_bytes(sub_only, "brass")
    assert out_sub is sub_only
    assert acts_sub == []
    assert a_sub.rms_dbfs == b_sub.rms_dbfs


# ---------------------------------------------------------------------------
# TC1-05: AceStepRuntime Conditional prompt_only Demucs Gate & 1-Shot Purity Retry
# ---------------------------------------------------------------------------


def _install_fake_demucs_cleaner(monkeypatch: pytest.MonkeyPatch, clean_wav_samples: List[float]) -> List[str]:
    calls: List[str] = []

    class _FakeTensor:
        def __init__(self, rows: List[List[float]]) -> None:
            self._rows = rows

        @property
        def shape(self) -> Tuple[int, int]:
            return (len(self._rows), len(self._rows[0]) if self._rows else 0)

        @property
        def T(self) -> "_FakeTensor":
            if not self._rows:
                return _FakeTensor([])
            cols = len(self._rows[0])
            return _FakeTensor([[r[c] for r in self._rows] for c in range(cols)])

        def contiguous(self) -> "_FakeTensor":
            return self

        def reshape(self, *dims: int) -> "_FakeTensor":
            flat = [x for row in self._rows for x in row]
            if len(dims) < 2 or dims[0] == -1:
                return _FakeTensor([flat])
            r = dims[0]
            c = dims[1]
            return _FakeTensor([flat[i * c : (i + 1) * c] for i in range(r)])

        def tolist(self) -> List[float]:
            if len(self._rows) == 1:
                return list(self._rows[0])
            return [x for row in self._rows for x in row]

        def repeat(self, ch: int, _n: int) -> "_FakeTensor":
            return _FakeTensor([list(self._rows[0]) for _ in range(ch)])

        def mean(self, dim: int = 0, keepdim: bool = False) -> "_FakeTensor":
            _ = dim, keepdim
            n = len(self._rows[0])
            avg = [sum(r[i] for r in self._rows) / len(self._rows) for i in range(n)]
            return _FakeTensor([avg])

        def detach(self) -> "_FakeTensor":
            return self

        def cpu(self) -> "_FakeTensor":
            return self

        def item(self) -> float:
            return float(self._rows[0][0])

        def __mul__(self, other: Any) -> "_FakeTensor":
            if isinstance(other, _FakeTensor):
                return _FakeTensor(
                    [[a * b for a, b in zip(r1, r2)] for r1, r2 in zip(self._rows, other._rows)]
                )
            s = float(other)
            return _FakeTensor([[a * s for a in r] for r in self._rows])

        def __sub__(self, other: "_FakeTensor") -> "_FakeTensor":
            return _FakeTensor(
                [[a - b for a, b in zip(r1, r2)] for r1, r2 in zip(self._rows, other._rows)]
            )

    fake_torch = types.ModuleType("torch")
    fake_torch.float32 = "float32"  # type: ignore[attr-defined]
    fake_torch.tensor = lambda data, dtype=None: _FakeTensor([list(data)])  # type: ignore[attr-defined]
    fake_torch.mean = lambda t: _FakeTensor([[sum(t.tolist()) / max(1, len(t.tolist()))]])  # type: ignore[attr-defined]
    fake_torch.sqrt = lambda t: _FakeTensor([[math.sqrt(max(0.0, t.item()))]])  # type: ignore[attr-defined]

    class _FakeSeparator:
        def __init__(self, model: str = "htdemucs_6s") -> None:
            self.model = model
            self.samplerate = 22050

        def separate_tensor(self, wav_tensor: _FakeTensor, sr: int = 22050) -> Tuple[_FakeTensor, Dict[str, _FakeTensor]]:
            _ = sr
            calls.append(self.model)
            n = wav_tensor.shape[1]
            clean_slice = (clean_wav_samples * ((n // max(1, len(clean_wav_samples))) + 1))[:n]
            other = _FakeTensor([list(clean_slice), list(clean_slice)])
            zeros = _FakeTensor([[0.0] * n, [0.0] * n])
            return wav_tensor, {
                "other": other,
                "drums": zeros,
                "bass": zeros,
                "piano": zeros,
                "guitar": other,
                "vocals": other,
            }

    fake_demucs = types.ModuleType("demucs")
    fake_demucs_api = types.ModuleType("demucs.api")
    fake_demucs_api.Separator = _FakeSeparator  # type: ignore[attr-defined]
    fake_demucs.api = fake_demucs_api  # type: ignore[attr-defined]

    monkeypatch.setitem(sys.modules, "torch", fake_torch)
    monkeypatch.setitem(sys.modules, "demucs", fake_demucs)
    monkeypatch.setitem(sys.modules, "demucs.api", fake_demucs_api)
    return calls


def test_tc1_05_runtime_conditional_prompt_only_demucs_and_purity_retry(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_tc1_05")
    sr = 22050
    clean_wav = _make_tone_wav([(440.0, 0.28)], duration_sec=0.5, sample_rate=sr)
    muddy_wav = _make_tone_wav([(55.0, 0.38), (440.0, 0.22)], duration_sec=0.5, sample_rate=sr)
    clean_mono = [0.28 * math.sin(2.0 * math.pi * 440.0 * i / sr) for i in range(int(0.5 * sr))]

    demucs_calls = _install_fake_demucs_cleaner(monkeypatch, clean_mono)

    # 1. Clean prompt_only stem -> 0 Demucs calls, 0 spectral cleanup, 0 purity retry
    rt = mod.AceStepRuntime(isolate_stem="auto", target_lufs="off")
    pipe_calls: List[Dict[str, Any]] = []

    class _CleanStub:
        def __call__(self, *, save_path: str, **kwargs: Any) -> List[str]:
            pipe_calls.append(dict(kwargs))
            Path(save_path).write_bytes(clean_wav)
            return [save_path]

    rt._pipeline = _CleanStub()
    _, meta_clean = rt.generate_wav_with_metadata(
        {
            "role": "brass",
            "prompt": "solo trumpet fanfare",
            "bpm": 100.0,
            "key": "C",
            "mode": "minor",
            "duration_seconds": 0.5,
            "sample_rate": sr,
        }
    )
    assert len(pipe_calls) == 1
    assert len(demucs_calls) == 0, "Clean prompt_only stem must skip Demucs for zero extra latency"
    assert meta_clean["demucs_bleed_stripped"] is False
    assert meta_clean["spectral_cleanup_applied"] is False
    assert meta_clean["purity_retry_triggered"] is False
    assert meta_clean["role_adherence_version"] == "17C"
    assert meta_clean["stem_purity_version"] == STEM_PURITY_VERSION
    assert meta_clean["purity_score_final"] >= 0.95

    # /health reports both role_adherence_version == "17C" and stem_purity_version == "24A"
    monkeypatch.setattr(rt, "_check_packages", lambda: None)
    health = rt.health_dict()
    assert health["role_adherence_version"] == "17C"
    assert health["stem_purity_version"] == STEM_PURITY_VERSION

    # 2. Muddy prompt_only stem -> isolate_stem="auto" triggers htdemucs_6s bleed strip cleanly!
    class _MuddyStub:
        def __call__(self, *, save_path: str, **_kwargs: Any) -> List[str]:
            Path(save_path).write_bytes(muddy_wav)
            return [save_path]

    rt._pipeline = _MuddyStub()
    _, meta_muddy = rt.generate_wav_with_metadata(
        {
            "role": "brass",
            "prompt": "solo trumpet fanfare",
            "bpm": 100.0,
            "key": "C",
            "mode": "minor",
            "duration_seconds": 0.5,
            "sample_rate": sr,
        }
    )
    assert len(demucs_calls) == 1
    assert meta_muddy["demucs_bleed_stripped"] is True
    assert "sub_bass_bleed" in meta_muddy["purity_bleed_flags_raw"]
    assert meta_muddy["purity_score_final"] > meta_muddy["purity_score_raw"] + 0.30

    # 3. Severe unresolved bleed (Demucs off, sub-only collapsed cleanup rejected) -> 1-shot purity retry rescues it
    rt_retry = mod.AceStepRuntime(isolate_stem="off", target_lufs="off", purity_retry_enabled=True)
    sub_only_wav = _make_tone_wav([(45.0, 0.35)], duration_sec=0.5, sample_rate=sr)
    retry_attempts: List[int] = []

    class _RetryRescuesStub:
        def __call__(self, *, save_path: str, manual_seeds: List[int], **_kwargs: Any) -> List[str]:
            retry_attempts.append(manual_seeds[0])
            Path(save_path).write_bytes(sub_only_wav if len(retry_attempts) == 1 else clean_wav)
            return [save_path]

    rt_retry._pipeline = _RetryRescuesStub()
    _, meta_retry = rt_retry.generate_wav_with_metadata(
        {
            "role": "brass",
            "prompt": "solo horn theme",
            "bpm": 96.0,
            "key": "D",
            "mode": "minor",
            "duration_seconds": 0.5,
            "sample_rate": sr,
            "seed": 42,
        }
    )
    assert len(retry_attempts) == 2
    assert retry_attempts[0] == 42
    assert retry_attempts[1] != 42
    assert meta_retry["purity_retry_triggered"] is True
    assert meta_retry["purity_score_final"] >= 0.95


# ---------------------------------------------------------------------------
# TC1-06: NeuralStemProvider + Frozen NeuralStemResponseV1 + JSON-RPC Purity Telemetry
# ---------------------------------------------------------------------------


def test_tc1_06_provider_and_jsonrpc_preserve_frozen_v1_and_report_purity(tmp_path: Path) -> None:
    muddy_brass = _make_tone_wav([(55.0, 0.36), (440.0, 0.24)], duration_sec=0.5, sample_rate=44100)

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1"),
        callback=lambda _req: muddy_brass,
    )
    resp = provider.generate_stem(
        {
            "request_id": "tc1-06-cb",
            "role": "brass",
            "prompt": "warm solo trumpet phrase",
            "bpm": 100.0,
            "duration_seconds": 0.5,
        },
        output_dir=tmp_path / "out_cb",
    )
    assert resp.status == "ok"
    # Strictly validates against frozen neural_stem_v1 contract (extra="forbid")
    validated = validate_neural_stem_response(resp.to_schema_dict())
    assert validated.status == "ok"
    assert provider.last_purity_report is not None
    assert provider.last_purity_report.purity_score >= 0.90
    assert any(a.startswith("sub_bass_hpf_") for a in provider.last_purity_cleanup_actions)

    # Verify JSON-RPC _handle_stems_generate surfaces additive purity dict
    server = MusicGenJSONRPCServer(ServerConfig(default_output_dir=str(tmp_path / "rpc_out")))
    server._neural_stem_provider = provider  # type: ignore[attr-defined]
    rpc_result = server._handle_stems_generate(
        {
            "request_id": "tc1-06-rpc",
            "role": "brass",
            "prompt": "warm solo trumpet phrase",
            "bpm": 100.0,
            "duration_seconds": 0.5,
        }
    )
    assert rpc_result["ok"] is True
    assert rpc_result["status"] == "ok"
    assert "purity" in rpc_result
    assert rpc_result["purity"]["purity_version"] == STEM_PURITY_VERSION
    assert rpc_result["purity"]["purity_score"] >= 0.90
    assert any(a.startswith("sub_bass_hpf_") for a in rpc_result["purity"]["cleanup_actions"])
