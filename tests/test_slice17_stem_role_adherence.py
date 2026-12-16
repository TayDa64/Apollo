"""Slice 17C & 19A — ACE-Step Instrument-Role, Demucs 4.1.0 Safety & Colab T4 Sync Gates (G17-ROLE-1..3, G19A-4..5).

Verifies:
- **G17-ROLE-1**: ``compute_ace_step_a2a_params`` enforces ``guidance_interval == 1.0``
  in A2A, compensates ``infer_step`` for A2A start-timestep truncation (``>= 40`` for
  ``base=27, strength=0.415`` and capped ``<= 60``), enforces APG guidance floors
  (``>= 13.5`` for melodic/timbral solo roles like ``brass``/``strings`` and ``>= 12.0``
  for general A2A while respecting higher user-requested values), builds role-tailored
  anti-bleed negative prompts, and supports ``"drums_bass_only"`` in
  ``map_conditioning_strength`` with full Slice 15 backward compatibility.
- **G17-ROLE-2**: ``normalize_key_and_mode`` cleanly splits and deduplicates compound
  key strings (``"G dorian" + "minor" -> ("G", "dorian")``, ``"F# phrygian" + "minor" ->
  ("F#", "phrygian")``, ``"C minor" + "minor" -> ("C", "minor")``); ``build_stem_caption``
  and ``build_ace_step_caption`` front-load concrete instrument timbral nouns (especially
  for ``brass``) before genre/tempo/key with zero duplicated mode tokens and zero
  repeated ``"no drums"`` negation-leakage soup.
- **G17-ROLE-3**: Mock-pipeline ``POST /v1/generate-stem`` & ``POST /v1/stems/generate``
  against BOTH stock ACE-Step v1 signature (no ``negative_prompt`` kwarg, HAS
  ``guidance_interval``) and extended signature (with ``negative_prompt``) verify exact
  kwargs passed to ``pipeline(...)`` (zero ``TypeError``, ``guidance_interval=1.0``,
  compensated ``infer_step``, ``"drums_bass_only"`` support, telemetry metadata with
  ``role_adherence_version == "17C"``), plus AST zero-top-level-heavy-imports check and
  ``strip_bleed_with_demucs`` graceful no-op when Demucs is absent.
"""

from __future__ import annotations

import ast
import base64
import builtins
import importlib.machinery
import importlib.util
import io
import json
import math
import struct
import sys
import types
import wave
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

import pytest


REPO_ROOT = Path(__file__).resolve().parents[1]
COLAB_SCRIPT_PATH = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"
COLAB_T4_NOTEBOOK_PATH = REPO_ROOT / "notebooks" / "apollo_ace_step_colab_t4.ipynb"


def _load_colab_module(name: str = "apollo_slice12_ace_step_colab_s17c") -> Any:
    spec = importlib.util.spec_from_file_location(name, COLAB_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _make_sine_wav_bytes(
    *,
    duration_sec: float = 0.25,
    sample_rate: int = 16000,
    nchannels: int = 1,
    freq_hz: float = 440.0,
    amplitude: float = 0.4,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples: List[int] = []
    for i in range(nframes):
        val = int(round(amplitude * 32767.0 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate)))
        val = max(-32767, min(32767, val))
        for _ in range(nchannels):
            samples.append(val)
    pcm = struct.pack(f"<{len(samples)}h", *samples)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(nchannels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


# ---------------------------------------------------------------------------
# Lightweight FastAPI shim (used only when fastapi is absent in stdlib .venv)
# ---------------------------------------------------------------------------


class _FakeHTTPException(Exception):
    def __init__(self, status_code: int, detail: Any = "") -> None:
        super().__init__(str(detail))
        self.status_code = int(status_code)
        self.detail = detail


class _FakeResponse:
    def __init__(
        self,
        content: Any = b"",
        *,
        status_code: int = 200,
        headers: Optional[Dict[str, str]] = None,
        media_type: str = "application/octet-stream",
    ) -> None:
        self.status_code = int(status_code)
        self.headers = dict(headers or {})
        self.media_type = media_type
        self.content = content


class _FakeClient:
    def __init__(self, host: str = "127.0.0.1") -> None:
        self.host = host


class _FakeRequest:
    def __init__(self, client_host: str = "127.0.0.1") -> None:
        self.client = _FakeClient(client_host)


class _FakeFastAPI:
    def __init__(self, **kwargs: Any) -> None:
        self.meta = kwargs
        self.routes: Dict[Tuple[str, str], Callable[..., Any]] = {}

    def get(self, path: str) -> Callable[[Callable[..., Any]], Callable[..., Any]]:
        def _dec(fn: Callable[..., Any]) -> Callable[..., Any]:
            self.routes[("GET", path)] = fn
            return fn

        return _dec

    def post(self, path: str) -> Callable[[Callable[..., Any]], Callable[..., Any]]:
        def _dec(fn: Callable[..., Any]) -> Callable[..., Any]:
            self.routes[("POST", path)] = fn
            return fn

        return _dec


def _install_fake_fastapi(monkeypatch: pytest.MonkeyPatch) -> None:
    if importlib.util.find_spec("fastapi") is not None:
        return
    fa_mod = types.ModuleType("fastapi")
    fa_mod.Body = lambda default=...: default  # type: ignore[attr-defined]
    fa_mod.FastAPI = _FakeFastAPI  # type: ignore[attr-defined]
    fa_mod.Header = lambda default=None, alias=None: default  # type: ignore[attr-defined]
    fa_mod.HTTPException = _FakeHTTPException  # type: ignore[attr-defined]
    fa_mod.Request = _FakeRequest  # type: ignore[attr-defined]
    fa_mod.Response = _FakeResponse  # type: ignore[attr-defined]

    resp_mod = types.ModuleType("fastapi.responses")
    resp_mod.HTMLResponse = _FakeResponse  # type: ignore[attr-defined]
    resp_mod.JSONResponse = _FakeResponse  # type: ignore[attr-defined]

    monkeypatch.setitem(sys.modules, "fastapi", fa_mod)
    monkeypatch.setitem(sys.modules, "fastapi.responses", resp_mod)


# ---------------------------------------------------------------------------
# Gate G17-ROLE-1: A2A Diffusion Parameter Compensation, Guidance Floors & Negatives
# ---------------------------------------------------------------------------


def test_g17_role_1_compute_a2a_params_guidance_steps_and_floors() -> None:
    mod = _load_colab_module()

    # 1. Brass A2A with default 27 steps, strength=0.415, schema default guidance=7.5
    brass_params = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=True,
        effective_strength=0.415,
    )
    assert brass_params["guidance_interval"] == pytest.approx(1.0)
    assert 40 <= brass_params["effective_infer_step"] <= 60
    assert brass_params["effective_infer_step"] == 46
    # Verify actual executed steps int((1 - strength) * infer_step) stays near 27 (not 15!)
    assert int((1.0 - 0.415) * brass_params["effective_infer_step"]) >= 26
    assert brass_params["effective_guidance_scale"] >= 13.5
    assert brass_params["role_adherence_version"] == "17C"

    # 2. High-strength compensation caps cleanly at <= 60
    capped = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=True,
        effective_strength=0.75,
    )
    assert capped["effective_infer_step"] == 60
    assert capped["guidance_interval"] == pytest.approx(1.0)

    # 3. Melodic/timbral solo roles enforce >= 13.5 APG floor
    for role in ("brass", "strings", "synth_lead", "guitar", "woodwinds", "vocal_texture", "choir"):
        p = mod.compute_ace_step_a2a_params(
            role=role,
            base_infer_step=27,
            guidance_scale=7.5,
            audio2audio_enable=True,
            effective_strength=0.35,
        )
        assert p["effective_guidance_scale"] >= 13.5, f"{role} APG floor not enforced: {p}"
        assert p["guidance_interval"] == pytest.approx(1.0)

    # 4. General A2A roles enforce >= 12.0 floor
    for role in ("pad", "drums", "bass", "percussion", "keys"):
        p = mod.compute_ace_step_a2a_params(
            role=role,
            base_infer_step=27,
            guidance_scale=7.5,
            audio2audio_enable=True,
            effective_strength=0.32,
        )
        assert p["effective_guidance_scale"] >= 12.0, f"{role} general A2A floor not enforced: {p}"
        assert p["guidance_interval"] == pytest.approx(1.0)

    # 5. Higher caller-requested guidance_scale is preserved verbatim
    high_cfg = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=16.5,
        audio2audio_enable=True,
        effective_strength=0.415,
    )
    assert high_cfg["effective_guidance_scale"] == pytest.approx(16.5)

    high_general = mod.compute_ace_step_a2a_params(
        role="pad",
        base_infer_step=27,
        guidance_scale=14.2,
        audio2audio_enable=True,
        effective_strength=0.315,
    )
    assert high_general["effective_guidance_scale"] == pytest.approx(14.2)

    # 6. Non-A2A (prompt_only): non-melodic roles keep base infer_step & caller guidance untouched;
    #    melodic solo roles (Slice 21.3) use acoustic sweet spot guidance_interval=0.65 & APG [9.0..10.5] (default 9.5).
    t2m_pad = mod.compute_ace_step_a2a_params(
        role="pad",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=False,
    )
    assert t2m_pad["effective_infer_step"] == 27
    assert t2m_pad["effective_guidance_scale"] == pytest.approx(7.5)
    assert t2m_pad["guidance_interval"] == pytest.approx(0.5)
    assert t2m_pad["effective_ref_audio_strength"] is None

    t2m_brass = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=False,
        cfg_type="apg",
    )
    assert t2m_brass["effective_infer_step"] == 27
    assert t2m_brass["effective_guidance_scale"] == pytest.approx(9.5)
    assert t2m_brass["guidance_interval"] == pytest.approx(0.65)
    assert t2m_brass["effective_ref_audio_strength"] is None

    # 7. Role-tailored anti-bleed negative prompts & drums_bass_only strength mapping
    brass_neg = mod.build_ace_step_negative_prompt("brass").lower()
    for excluded in ("piano", "electric piano", "rhodes", "keyboard", "organ", "drums", "bass"):
        assert excluded in brass_neg, f"Expected '{excluded}' in brass negative prompt: {brass_neg}"
    for role in mod.ROLE_PROMPTS:
        assert mod.build_ace_step_negative_prompt(role).strip()

    # drums_bass_only maps cleanly inside [0.18, 0.52] and reduces default brass anchor vs rhythm_bed
    s_default_brass = mod.map_conditioning_strength("brass", 0.7)
    s_db_brass = mod.map_conditioning_strength("brass", 0.7, conditioning_mode="drums_bass_only")
    assert 0.38 <= s_default_brass <= 0.45
    assert 0.18 <= s_db_brass < s_default_brass <= 0.45


# ---------------------------------------------------------------------------
# Gate G17-ROLE-2: Key/Mode Deduplication & Front-Loaded Concrete Captions
# ---------------------------------------------------------------------------


@pytest.mark.parametrize(
    "raw_key,raw_mode,expected",
    [
        ("G dorian", "minor", ("G", "dorian")),
        ("F# phrygian", "minor", ("F#", "phrygian")),
        ("C minor", "minor", ("C", "minor")),
        ("Bb major", "minor", ("Bb", "major")),
        ("A mixolydian", "major", ("A", "mixolydian")),
        ("D harmonic minor", "minor", ("D", "harmonic minor")),
        ("Am", "minor", ("A", "minor")),
        ("F#m", "minor", ("F#", "minor")),
        ("C", "minor", ("C", "minor")),
        ("g dorian", "MINOR", ("G", "dorian")),
        ("G dorian minor", "minor", ("G", "dorian")),
    ],
)
def test_g17_role_2_normalize_key_and_mode(
    raw_key: str,
    raw_mode: str,
    expected: Tuple[str, str],
) -> None:
    mod = _load_colab_module()
    assert mod.normalize_key_and_mode(raw_key, raw_mode) == expected


def test_g17_role_2_front_loaded_brass_and_all_role_captions() -> None:
    mod = _load_colab_module()

    brass_cap = mod.build_stem_caption(
        "brass",
        "punchy west coast horn stabs",
        genre="g_funk",
        bpm=90.0,
        key="G dorian",
        mode="minor",
    )
    low = brass_cap.lower()

    # Front-loaded concrete brass instrument terms appear at the very start before genre/BPM/key
    assert low.startswith("solo studio brass section, punchy trumpet and trombone riffs")
    assert "solo brass only" in low
    assert "swells" not in low
    assert "breath" not in low
    genre_idx = low.index("g_funk")
    bpm_idx = low.index("90.0 bpm")
    for token in ("trumpet", "trombone", "horn", "brass"):
        assert low.index(token) < genre_idx < bpm_idx

    # Zero duplicated mode tokens and zero repeated "no drums" negation leakage
    assert "key of g dorian" in low
    assert "g dorian minor" not in low
    assert "dorian minor" not in low
    assert "minor minor" not in low
    assert low.count("no drums") <= 1

    # build_ace_step_caption delegates cleanly to build_stem_caption
    payload_cap = mod.build_ace_step_caption(
        {
            "role": "brass",
            "prompt": "punchy west coast horn stabs",
            "genre": "g_funk",
            "bpm": 90.0,
            "key": "G dorian",
            "mode": "minor",
        }
    )
    assert payload_cap == brass_cap

    # Every required Slice 17C role has a concrete front-loaded prompt
    required_roles = (
        "brass",
        "strings",
        "synth_lead",
        "guitar",
        "woodwinds",
        "vocal_texture",
        "choir",
        "drums",
        "bass",
        "percussion",
        "keys",
        "pad",
        "lead",
        "solo",
    )
    for role in required_roles:
        assert role in mod.ROLE_PROMPTS, f"Missing ROLE_PROMPTS entry for '{role}'"
        assert role in mod.ROLE_NEGATIVE_PROMPTS, f"Missing ROLE_NEGATIVE_PROMPTS entry for '{role}'"
        cap = mod.build_stem_caption(role, "studio take", bpm=105.0, key="F# phrygian", mode="minor")
        assert cap.lower().startswith("solo ")
        assert "key of f# phrygian" in cap.lower()
        assert "phrygian minor" not in cap.lower()


# ---------------------------------------------------------------------------
# Gate G17-ROLE-3: Mock Pipeline Endpoint, Stock vs Extended Signature, AST & Demucs No-Op
# ---------------------------------------------------------------------------


def test_g17_role_3_endpoint_stock_and_extended_signatures_and_telemetry(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    _install_fake_fastapi(monkeypatch)
    mod = _load_colab_module()

    cond_wav = _make_sine_wav_bytes(duration_sec=0.25, sample_rate=16000, amplitude=0.35)
    cond_b64 = base64.b64encode(cond_wav).decode("ascii")

    # 1. Stock ACE-Step v1 signature (NO negative_prompt, HAS guidance_interval)
    stock_calls: List[Dict[str, Any]] = []

    class _StockAceStepV1Stub:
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
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            stock_calls.append(
                {
                    "prompt": prompt,
                    "infer_step": infer_step,
                    "guidance_scale": guidance_scale,
                    "task": task,
                    "audio2audio_enable": audio2audio_enable,
                    "ref_audio_input": ref_audio_input,
                    "ref_audio_strength": ref_audio_strength,
                    "guidance_interval": guidance_interval,
                    "cfg_type": cfg_type,
                    "use_erg_tag": use_erg_tag,
                }
            )
            Path(save_path).write_bytes(
                _make_sine_wav_bytes(duration_sec=0.25, sample_rate=44100, amplitude=0.4)
            )
            return [save_path]

    rt_stock = mod.AceStepRuntime(infer_steps=27, isolate_stem="off", target_lufs="off")
    rt_stock._pipeline = _StockAceStepV1Stub()
    monkeypatch.setattr(rt_stock, "_check_packages", lambda: None)
    app_stock = mod.create_app(rt_stock)

    req_body: Dict[str, Any] = {
        "request_id": "s17c-stock-brass",
        "role": "brass",
        "prompt": "bold funk brass stabs",
        "genre": "g_funk",
        "bpm": 90.0,
        "key": "G dorian",
        "mode": "minor",
        "duration_bars": 1,
        "duration_seconds": 0.25,
        "sample_rate": 44100,
        "conditioning_audio_base64": cond_b64,
        "conditioning_mix_level": 0.7,
        "conditioning_mode": "drums_bass_only",
        "guidance_scale": 7.5,
    }

    if isinstance(app_stock, _FakeFastAPI):
        assert ("POST", "/v1/generate-stem") in app_stock.routes
        assert ("POST", "/v1/stems/generate") in app_stock.routes
        resp = app_stock.routes[("POST", "/v1/generate-stem")](raw_body=req_body, authorization=None)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        client = TestClient(app_stock)
        http_resp = client.post("/v1/generate-stem", json=req_body)
        assert http_resp.status_code == 200
        resp = http_resp.json()

    assert resp["status"] == "ok"
    assert len(stock_calls) == 1
    call = stock_calls[0]
    assert call["audio2audio_enable"] is True
    assert call["guidance_interval"] == pytest.approx(1.0)
    assert call["guidance_scale"] >= 13.5
    assert call["cfg_type"] == "apg"
    assert call["use_erg_tag"] is True
    assert 35 <= call["infer_step"] <= 60
    assert int((1.0 - call["ref_audio_strength"]) * call["infer_step"]) >= 25
    assert "key of g dorian" in call["prompt"].lower()
    assert "g dorian minor" not in call["prompt"].lower()

    meta = resp["metadata"]
    assert meta["effective_infer_step"] == call["infer_step"]
    assert meta["effective_guidance_scale"] == pytest.approx(call["guidance_scale"])
    assert meta["guidance_interval"] == pytest.approx(1.0)
    assert meta["effective_ref_audio_strength"] == pytest.approx(call["ref_audio_strength"])
    assert meta["normalized_key"] == "G"
    assert meta["normalized_mode"] == "dorian"
    assert meta["conditioning_mode"] == "drums_bass_only"
    assert meta["negative_prompt_supported"] is False
    assert meta["role_adherence_version"] == "17C"

    # Low JUCE mix level (0.22) keeps ref_audio_strength <= 0.30 even on default rhythm_bed
    low_mix_body = dict(req_body)
    low_mix_body["conditioning_mix_level"] = 0.22
    low_mix_body.pop("conditioning_mode", None)
    if isinstance(app_stock, _FakeFastAPI):
        resp_low = app_stock.routes[("POST", "/v1/stems/generate")](raw_body=low_mix_body, authorization=None)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        resp_low = TestClient(app_stock).post("/v1/stems/generate", json=low_mix_body).json()
    assert resp_low["status"] == "ok"
    assert stock_calls[-1]["ref_audio_strength"] <= 0.30

    # 2. Extended ACE-Step signature (WITH negative_prompt AND guidance_interval)
    ext_calls: List[Dict[str, Any]] = []

    class _ExtendedAceStepStub:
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
            guidance_interval: float = 0.5,
            negative_prompt: str = "",
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            ext_calls.append(
                {
                    "infer_step": infer_step,
                    "guidance_scale": guidance_scale,
                    "guidance_interval": guidance_interval,
                    "negative_prompt": negative_prompt,
                    "ref_audio_strength": ref_audio_strength,
                }
            )
            Path(save_path).write_bytes(
                _make_sine_wav_bytes(duration_sec=0.25, sample_rate=44100, amplitude=0.4)
            )
            return [save_path]

    rt_ext = mod.AceStepRuntime(infer_steps=27, isolate_stem="off", target_lufs="off")
    rt_ext._pipeline = _ExtendedAceStepStub()
    monkeypatch.setattr(rt_ext, "_check_packages", lambda: None)
    app_ext = mod.create_app(rt_ext)

    ext_body = dict(req_body)
    ext_body["request_id"] = "s17c-ext-brass"
    ext_body.pop("conditioning_mode", None)
    if isinstance(app_ext, _FakeFastAPI):
        resp_ext = app_ext.routes[("POST", "/v1/generate-stem")](raw_body=ext_body, authorization=None)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        resp_ext = TestClient(app_ext).post("/v1/generate-stem", json=ext_body).json()

    assert resp_ext["status"] == "ok"
    assert len(ext_calls) == 1
    assert ext_calls[0]["guidance_interval"] == pytest.approx(1.0)
    assert ext_calls[0]["infer_step"] == 46
    assert ext_calls[0]["guidance_scale"] >= 13.5
    assert "piano" in ext_calls[0]["negative_prompt"].lower()
    assert "rhodes" in ext_calls[0]["negative_prompt"].lower()
    assert resp_ext["metadata"]["negative_prompt_supported"] is True
    assert resp_ext["metadata"]["role_adherence_version"] == "17C"


def test_g17_role_3_ast_zero_heavy_top_level_imports_and_demucs_noop(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    # 1. Strict AST check for zero top-level heavy imports
    source = COLAB_SCRIPT_PATH.read_text(encoding="utf-8")
    tree = ast.parse(source)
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
    for node in tree.body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                root = alias.name.split(".")[0]
                assert root not in forbidden, f"Heavy top-level import found: {alias.name}"
        elif isinstance(node, ast.ImportFrom) and node.module:
            root = node.module.split(".")[0]
            assert root not in forbidden, f"Heavy top-level import found: {node.module}"

    # 2. strip_bleed_with_demucs gracefully no-ops with zero error when demucs is absent
    mod = _load_colab_module()
    sample_wav = _make_sine_wav_bytes(duration_sec=0.2, sample_rate=16000, nchannels=2, amplitude=0.3)

    real_import = builtins.__import__

    def _no_demucs_import(name: str, *args: Any, **kwargs: Any) -> Any:
        if name == "demucs" or name.startswith("demucs."):
            raise ImportError("simulated missing demucs")
        return real_import(name, *args, **kwargs)

    monkeypatch.setattr(builtins, "__import__", _no_demucs_import)

    out_wav, applied = mod.strip_bleed_with_demucs(
        sample_wav,
        role="brass",
        audio2audio_enabled=True,
        enabled=True,
    )
    assert applied is False
    assert out_wav == sample_wav

    # Non-target roles and disabled / non-A2A calls also no-op cleanly
    for role, a2a, en in [
        ("keys", True, True),
        ("drums", True, True),
        ("brass", False, True),
        ("brass", True, False),
    ]:
        noop_wav, noop_applied = mod.strip_bleed_with_demucs(
            sample_wav,
            role=role,
            audio2audio_enabled=a2a,
            enabled=en,
        )
        assert noop_applied is False
        assert noop_wav == sample_wav


# ---------------------------------------------------------------------------
# Gate G19A-4: Demucs 4.1.0 htdemucs_6s Sample-Rate (48k->44.1k) & Device Safety
# ---------------------------------------------------------------------------


class _FakeTorchTensor:
    """Minimal 2D tensor stub enforcing strict shape, device, and detach checks."""

    def __init__(
        self,
        rows: List[List[float]],
        *,
        device: str = "cpu",
        requires_grad: bool = False,
    ) -> None:
        self._rows: List[List[float]] = [[float(x) for x in row] for row in rows]
        self.device = device
        self.requires_grad = requires_grad

    @property
    def shape(self) -> Tuple[int, int]:
        if not self._rows:
            return (0, 0)
        return (len(self._rows), len(self._rows[0]))

    @property
    def T(self) -> "_FakeTorchTensor":
        if not self._rows:
            return _FakeTorchTensor([], device=self.device, requires_grad=self.requires_grad)
        n_rows, n_cols = self.shape
        transposed = [[self._rows[r][c] for r in range(n_rows)] for c in range(n_cols)]
        return _FakeTorchTensor(transposed, device=self.device, requires_grad=self.requires_grad)

    def detach(self) -> "_FakeTorchTensor":
        return _FakeTorchTensor(self._rows, device=self.device, requires_grad=False)

    def cpu(self) -> "_FakeTorchTensor":
        return _FakeTorchTensor(self._rows, device="cpu", requires_grad=self.requires_grad)

    def contiguous(self) -> "_FakeTorchTensor":
        return self

    def repeat(self, mult_r: int, mult_c: int) -> "_FakeTorchTensor":
        out = [row * int(mult_c) for _ in range(int(mult_r)) for row in self._rows]
        return _FakeTorchTensor(out, device=self.device, requires_grad=self.requires_grad)

    def mean(self, dim: Optional[int] = None, keepdim: bool = False) -> "_FakeTorchTensor":
        if dim == 0:
            n_rows, n_cols = self.shape
            avg = [sum(self._rows[r][c] for r in range(n_rows)) / float(max(1, n_rows)) for c in range(n_cols)]
            return _FakeTorchTensor([avg], device=self.device, requires_grad=self.requires_grad)
        flat = [v for row in self._rows for v in row]
        val = sum(flat) / float(max(1, len(flat)))
        return _FakeTorchTensor([[val]], device=self.device, requires_grad=self.requires_grad)

    def reshape(self, *dims: int) -> Any:
        flat = [v for row in self._rows for v in row]
        if len(dims) == 1 and dims[0] == -1:
            return _FakeFlatTensor(flat, device=self.device, requires_grad=self.requires_grad)
        if len(dims) == 2:
            r, c = dims
            if r == -1:
                r = len(flat) // c
            elif c == -1:
                c = len(flat) // r
            rows = [flat[i * c : (i + 1) * c] for i in range(r)]
            return _FakeTorchTensor(rows, device=self.device, requires_grad=self.requires_grad)
        raise ValueError(f"Unsupported reshape dims: {dims}")

    def item(self) -> float:
        return float(self._rows[0][0])

    def _check_compat(self, other: "_FakeTorchTensor") -> None:
        if self.device != other.device:
            raise RuntimeError(
                f"Expected all tensors to be on the same device, got {self.device} and {other.device}"
            )
        if self.shape != other.shape:
            raise RuntimeError(f"Tensor shape mismatch: {self.shape} vs {other.shape}")

    def __sub__(self, other: "_FakeTorchTensor") -> "_FakeTorchTensor":
        self._check_compat(other)
        out = [
            [a - b for a, b in zip(r1, r2)]
            for r1, r2 in zip(self._rows, other._rows)
        ]
        return _FakeTorchTensor(out, device=self.device, requires_grad=self.requires_grad or other.requires_grad)

    def __mul__(self, other: Any) -> "_FakeTorchTensor":
        if isinstance(other, _FakeTorchTensor):
            self._check_compat(other)
            out = [
                [a * b for a, b in zip(r1, r2)]
                for r1, r2 in zip(self._rows, other._rows)
            ]
            return _FakeTorchTensor(
                out,
                device=self.device,
                requires_grad=self.requires_grad or other.requires_grad,
            )
        scale = float(other)
        out = [[a * scale for a in row] for row in self._rows]
        return _FakeTorchTensor(out, device=self.device, requires_grad=self.requires_grad)


class _FakeFlatTensor:
    def __init__(self, values: List[float], *, device: str = "cpu", requires_grad: bool = False) -> None:
        self._values = values
        self.device = device
        self.requires_grad = requires_grad

    def tolist(self) -> List[float]:
        if self.device != "cpu":
            raise RuntimeError(f"Cannot convert non-CPU tensor ({self.device}) directly to PCM")
        if self.requires_grad:
            raise RuntimeError("Cannot convert tensor requiring grad directly to PCM")
        return list(self._values)


def _install_fake_torch_and_demucs(
    monkeypatch: pytest.MonkeyPatch,
    *,
    other_scale: float,
    sep_samplerate: int = 44100,
) -> List[Dict[str, Any]]:
    """Install lightweight torch + demucs.api stubs returning CUDA 44.1 kHz tensors."""
    calls: List[Dict[str, Any]] = []

    torch_mod = types.ModuleType("torch")
    torch_mod.__spec__ = importlib.machinery.ModuleSpec("torch", loader=None)
    torch_mod.float32 = "float32"  # type: ignore[attr-defined]
    torch_mod.tensor = lambda data, dtype=None: _FakeTorchTensor([list(data)], device="cpu")  # type: ignore[attr-defined]
    torch_mod.mean = lambda t: t.mean()  # type: ignore[attr-defined]
    torch_mod.sqrt = lambda t: _FakeTorchTensor([[math.sqrt(max(0.0, t.item()))]], device=t.device)  # type: ignore[attr-defined]

    class _FakeSeparator:
        def __init__(self, model: str = "htdemucs_6s") -> None:
            self.model = model
            self.samplerate = sep_samplerate

        def separate_tensor(
            self,
            wav_tensor: _FakeTorchTensor,
            sr: Optional[int] = None,
        ) -> Tuple[_FakeTorchTensor, Dict[str, _FakeTorchTensor]]:
            in_sr = int(sr or sep_samplerate)
            in_channels, in_frames = wav_tensor.shape
            out_frames = max(1, int(round(in_frames * float(sep_samplerate) / float(in_sr))))
            calls.append(
                {
                    "model": self.model,
                    "in_sr": in_sr,
                    "in_frames": in_frames,
                    "out_sr": sep_samplerate,
                    "out_frames": out_frames,
                }
            )
            # Generate 44.1 kHz stereo origin & stems on simulated CUDA with requires_grad=True
            origin_rows = [
                [0.4 * math.sin(2.0 * math.pi * 440.0 * i / float(sep_samplerate)) for i in range(out_frames)]
                for _ in range(max(2, in_channels))
            ]
            origin = _FakeTorchTensor(origin_rows, device="cuda:0", requires_grad=True)
            separated = {
                "other": origin * other_scale,
                "drums": origin * 0.15,
                "bass": origin * 0.10,
                "piano": origin * 0.20,
                "vocals": origin * 0.05,
                "guitar": origin * 0.30,
            }
            return origin, separated

    demucs_mod = types.ModuleType("demucs")
    demucs_mod.__spec__ = importlib.machinery.ModuleSpec("demucs", loader=None)
    demucs_api_mod = types.ModuleType("demucs.api")
    demucs_api_mod.__spec__ = importlib.machinery.ModuleSpec("demucs.api", loader=None)
    demucs_api_mod.Separator = _FakeSeparator  # type: ignore[attr-defined]
    demucs_mod.api = demucs_api_mod  # type: ignore[attr-defined]

    monkeypatch.setitem(sys.modules, "torch", torch_mod)
    monkeypatch.setitem(sys.modules, "demucs", demucs_mod)
    monkeypatch.setitem(sys.modules, "demucs.api", demucs_api_mod)
    return calls


@pytest.mark.parametrize("mode_label,other_scale", [("other_direct", 0.85), ("fallback_18db", 0.02)])
def test_g19a_4_demucs_48k_to_44k1_samplerate_and_device_safety(
    monkeypatch: pytest.MonkeyPatch,
    mode_label: str,
    other_scale: float,
) -> None:
    mod = _load_colab_module()
    calls = _install_fake_torch_and_demucs(monkeypatch, other_scale=other_scale, sep_samplerate=44100)

    # 48 kHz stereo input (ACE-Step native rate) -> 0.25 s == 12000 frames
    in_duration = 0.25
    in_wav_48k = _make_sine_wav_bytes(duration_sec=in_duration, sample_rate=48000, nchannels=2, amplitude=0.4)

    # 1. strip_bleed_with_demucs (A2A melodic bleed stripping via htdemucs_6s)
    stripped_wav, stripped_ok = mod.strip_bleed_with_demucs(
        in_wav_48k,
        role="brass",
        audio2audio_enabled=True,
        enabled=True,
    )
    assert stripped_ok is True, f"strip_bleed_with_demucs failed on {mode_label}"
    ch1, sw1, sr1, nf1 = mod._inspect_wav_header(stripped_wav)
    assert ch1 == 2
    assert sw1 == 2
    # Must write Separator's 44100 Hz header (zero +8.8% pitch-shift / speedup)
    assert sr1 == 44100
    assert nf1 == int(round(in_duration * 44100))
    assert (nf1 / float(sr1)) == pytest.approx(in_duration, abs=1e-3)

    # Downstream _conform_wav_rate_and_duration cleanly restores exact 48 kHz & duration
    conformed_wav, conf_sr, conf_dur = mod._conform_wav_rate_and_duration(
        stripped_wav,
        target_sample_rate=48000,
        target_duration_seconds=in_duration,
    )
    assert conf_sr == 48000
    assert conf_dur == pytest.approx(in_duration, abs=1e-4)
    _, _, conf_hdr_sr, conf_hdr_nf = mod._inspect_wav_header(conformed_wav)
    assert conf_hdr_sr == 48000
    assert conf_hdr_nf == int(round(in_duration * 48000))

    # 2. AceStepRuntime._maybe_isolate_stem direct path (non-A2A so it exercises _maybe_isolate_stem's own Demucs block)
    rt = mod.AceStepRuntime(isolate_stem="demucs", target_lufs="off")
    iso_wav, iso_ok = rt._maybe_isolate_stem(in_wav_48k, role="strings", audio2audio_enabled=False)
    assert iso_ok is True, f"_maybe_isolate_stem failed on {mode_label}"
    ch2, sw2, sr2, nf2 = mod._inspect_wav_header(iso_wav)
    assert ch2 == 2
    assert sw2 == 2
    assert sr2 == 44100
    assert nf2 == int(round(in_duration * 44100))

    conformed_iso, iso_conf_sr, iso_conf_dur = mod._conform_wav_rate_and_duration(
        iso_wav,
        target_sample_rate=48000,
        target_duration_seconds=in_duration,
    )
    assert iso_conf_sr == 48000
    assert iso_conf_dur == pytest.approx(in_duration, abs=1e-4)
    _, _, iso_hdr_sr, iso_hdr_nf = mod._inspect_wav_header(conformed_iso)
    assert iso_hdr_sr == 48000
    assert iso_hdr_nf == int(round(in_duration * 48000))
    assert len(calls) == 2
    assert all(c["in_sr"] == 48000 and c["out_sr"] == 44100 for c in calls)

    # Also verify /health exposes Slice 17C role_adherence_version
    assert rt.health_dict()["role_adherence_version"] == "17C"


def test_g19a_4_absent_demucs_noop_on_both_paths(monkeypatch: pytest.MonkeyPatch) -> None:
    mod = _load_colab_module()
    in_wav_48k = _make_sine_wav_bytes(duration_sec=0.2, sample_rate=48000, nchannels=2, amplitude=0.35)
    real_import = builtins.__import__

    def _block_demucs(name: str, *args: Any, **kwargs: Any) -> Any:
        if name == "demucs" or name.startswith("demucs."):
            raise ImportError("demucs not installed")
        return real_import(name, *args, **kwargs)

    monkeypatch.setattr(builtins, "__import__", _block_demucs)

    out1, applied1 = mod.strip_bleed_with_demucs(
        in_wav_48k,
        role="brass",
        audio2audio_enabled=True,
        enabled=True,
    )
    assert applied1 is False
    assert out1 == in_wav_48k

    rt = mod.AceStepRuntime(isolate_stem="auto", target_lufs="off")
    out2, applied2 = rt._maybe_isolate_stem(in_wav_48k, role="strings", audio2audio_enabled=False)
    assert applied2 is False
    assert out2 == in_wav_48k


# ---------------------------------------------------------------------------
# Gate G19A-5: Colab T4 Backup Launcher Notebook Sync Contract
# ---------------------------------------------------------------------------


def test_g19a_5_colab_t4_notebook_sync_contract() -> None:
    assert COLAB_T4_NOTEBOOK_PATH.is_file(), f"Missing Colab T4 notebook: {COLAB_T4_NOTEBOOK_PATH}"
    nb = json.loads(COLAB_T4_NOTEBOOK_PATH.read_text(encoding="utf-8"))

    assert isinstance(nb, dict)
    assert int(nb.get("nbformat", 0)) >= 4
    cells = nb.get("cells")
    assert isinstance(cells, list) and len(cells) >= 4

    code_sources: List[str] = []
    all_sources: List[str] = []
    for cell in cells:
        src_raw = cell.get("source", [])
        src = "".join(src_raw) if isinstance(src_raw, list) else str(src_raw)
        all_sources.append(src)
        if cell.get("cell_type") == "code":
            code_sources.append(src)
            # Every code cell must be valid Python (no raw shell magic drift)
            ast.parse(src)

    combined_code = "\n".join(code_sources)
    combined_all = "\n".join(all_sources)

    # Zero duplicated server classes or prompt/DSP functions
    for forbidden_def in (
        "class AceStepRuntime",
        "class StemGenerateBody",
        "class IdlePolicyBody",
        "def create_app(",
        "def strip_bleed_with_demucs(",
        "def build_stem_caption(",
    ):
        assert forbidden_def not in combined_all, f"Notebook must not duplicate server definition: {forbidden_def}"

    # References canonical server script without duplication
    assert "apollo_slice12_ace_step_colab.py" in combined_code
    assert "notebooks/apollo_slice12_ace_step_colab.py" in combined_all

    # Installs demucs (4.1.0), ACE-Step, fastapi & uvicorn
    assert "demucs==4.1.0" in combined_code
    assert "ACE-Step" in combined_code
    assert "fastapi" in combined_code
    assert "uvicorn" in combined_code

    # Passes Slice 16A / 16.2 / 17C server flags + Bearer auth
    for required_flag in (
        "--host",
        "0.0.0.0",
        "--port",
        "--dtype",
        "auto",
        "--isolate-stem",
        "--idle-offload-seconds",
        "--target-lufs",
        "--api-key",
    ):
        assert required_flag in combined_code, f"Missing required launcher flag/value: {required_flag}"

    # Starts HTTPS tunnel & verifies /health with role_adherence_version == "17C"
    assert "cloudflared" in combined_code
    assert "/health" in combined_code
    assert "role_adherence_version" in combined_code
    assert "17C" in combined_code


# ---------------------------------------------------------------------------
# Gate G21.1-C1: Demucs Non-Silence & Collapse Guard + prompt_only Auto-Bypass
# ---------------------------------------------------------------------------


def _make_dbfs_wav_bytes(
    *,
    peak_dbfs: float,
    duration_sec: float = 0.5,
    sample_rate: int = 48000,
    nchannels: int = 2,
    freq_hz: float = 220.0,
) -> bytes:
    """Synthesize a deterministic 16-bit PCM sine WAV at an exact target peak dBFS."""
    amp = 0.0 if peak_dbfs <= -120.0 else (10.0 ** (peak_dbfs / 20.0))
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples: List[int] = []
    for i in range(nframes):
        val = int(round(amp * 32767.0 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate)))
        val = max(-32767, min(32767, val))
        for _ in range(nchannels):
            samples.append(val)
    pcm = struct.pack(f"<{len(samples)}h", *samples)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(nchannels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


def _install_collapsing_fake_demucs(
    monkeypatch: pytest.MonkeyPatch,
    *,
    scenario: str,
    sep_samplerate: int = 44100,
) -> List[Dict[str, Any]]:
    """Install fake torch + demucs.api where htdemucs_6s collapses an audible stem."""
    calls: List[Dict[str, Any]] = []

    torch_mod = types.ModuleType("torch")
    torch_mod.__spec__ = importlib.machinery.ModuleSpec("torch", loader=None)
    torch_mod.float32 = "float32"  # type: ignore[attr-defined]
    torch_mod.tensor = lambda data, dtype=None: _FakeTorchTensor([list(data)], device="cpu")  # type: ignore[attr-defined]
    torch_mod.mean = lambda t: t.mean()  # type: ignore[attr-defined]
    torch_mod.sqrt = lambda t: _FakeTorchTensor([[math.sqrt(max(0.0, t.item()))]], device=t.device)  # type: ignore[attr-defined]

    class _CollapsingSeparator:
        def __init__(self, model: str = "htdemucs_6s") -> None:
            self.model = model
            self.samplerate = sep_samplerate

        def separate_tensor(
            self,
            wav_tensor: _FakeTorchTensor,
            sr: Optional[int] = None,
        ) -> Tuple[_FakeTorchTensor, Dict[str, _FakeTorchTensor]]:
            in_sr = int(sr or sep_samplerate)
            in_channels, in_frames = wav_tensor.shape
            out_frames = max(1, int(round(in_frames * float(sep_samplerate) / float(in_sr))))
            calls.append({"model": self.model, "in_sr": in_sr, "out_sr": sep_samplerate, "scenario": scenario})
            amp = 10.0 ** ((-38.0 if scenario == "direct_other_collapse" else -14.0) / 20.0)
            origin_rows = [
                [amp * math.sin(2.0 * math.pi * 220.0 * i / float(sep_samplerate)) for i in range(out_frames)]
                for _ in range(max(2, in_channels))
            ]
            origin = _FakeTorchTensor(origin_rows, device="cuda:0", requires_grad=True)
            if scenario == "all_in_bass":
                # 100% routed to bass -> both `other` and `origin - drums - bass - piano*(1-atten)` collapse to ~-90 dBFS
                separated = {
                    "other": origin * 0.0002,
                    "drums": origin * 0.0,
                    "bass": origin * 0.9998,
                    "piano": origin * 0.0,
                    "vocals": origin * 0.0001,
                    "guitar": origin * 0.0001,
                }
            elif scenario == "drums_bass_piano_cancel":
                # Split across drums + bass + piano -> fallback subtraction cancels the audible stem
                separated = {
                    "other": origin * 0.0002,
                    "drums": origin * 0.45,
                    "bass": origin * 0.45,
                    "piano": origin * 0.1144,  # 0.1144 * 0.8741 ~= 0.10 -> total subtracted ~= 1.0
                    "vocals": origin * 0.0001,
                    "guitar": origin * 0.0001,
                }
            elif scenario == "direct_vocals_collapse":
                # Direct `vocals` stem branch collapses to ~-88 dBFS
                separated = {
                    "other": origin * 0.8,
                    "drums": origin * 0.05,
                    "bass": origin * 0.05,
                    "piano": origin * 0.05,
                    "vocals": origin * 0.0002,
                    "guitar": origin * 0.05,
                }
            else:
                # Direct `other` branch (`0.15` = -16.5 dB, stays on `chosen = other`) drops -38 dBFS stem below -50 dBFS peak
                separated = {
                    "other": origin * 0.15,
                    "drums": origin * 0.25,
                    "bass": origin * 0.25,
                    "piano": origin * 0.25,
                    "vocals": origin * 0.05,
                    "guitar": origin * 0.05,
                }
            return origin, separated

    demucs_mod = types.ModuleType("demucs")
    demucs_mod.__spec__ = importlib.machinery.ModuleSpec("demucs", loader=None)
    demucs_api_mod = types.ModuleType("demucs.api")
    demucs_api_mod.__spec__ = importlib.machinery.ModuleSpec("demucs.api", loader=None)
    demucs_api_mod.Separator = _CollapsingSeparator  # type: ignore[attr-defined]
    demucs_mod.api = demucs_api_mod  # type: ignore[attr-defined]

    monkeypatch.setitem(sys.modules, "torch", torch_mod)
    monkeypatch.setitem(sys.modules, "demucs", demucs_mod)
    monkeypatch.setitem(sys.modules, "demucs.api", demucs_api_mod)
    return calls


@pytest.mark.parametrize(
    "scenario,role,input_peak_dbfs",
    [
        ("all_in_bass", "brass", -14.0),
        ("drums_bass_piano_cancel", "brass", -14.0),
        ("direct_vocals_collapse", "vocal_texture", -14.0),
        ("direct_other_collapse", "brass", -38.0),
    ],
)
def test_g21_1_c1_demucs_non_silence_collapse_guard_and_prompt_only_bypass(
    monkeypatch: pytest.MonkeyPatch,
    scenario: str,
    role: str,
    input_peak_dbfs: float,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21_1_c1")

    # 0. Pure-stdlib _measure_wav_peak_and_rms_dbfs sanity checks
    assert mod._measure_wav_peak_and_rms_dbfs(b"") == (-120.0, -120.0)
    assert mod._measure_wav_peak_and_rms_dbfs(_make_dbfs_wav_bytes(peak_dbfs=-120.0, duration_sec=0.1)) == (
        -120.0,
        -120.0,
    )

    audible_wav_48k = _make_dbfs_wav_bytes(
        peak_dbfs=input_peak_dbfs, duration_sec=0.25, sample_rate=48000, nchannels=2
    )
    orig_peak, orig_rms = mod._measure_wav_peak_and_rms_dbfs(audible_wav_48k)
    assert orig_peak == pytest.approx(input_peak_dbfs, abs=0.25)
    assert orig_rms == pytest.approx(input_peak_dbfs - 3.01, abs=0.35)

    calls = _install_collapsing_fake_demucs(monkeypatch, scenario=scenario, sep_samplerate=44100)

    # 1. strip_bleed_with_demucs MUST reject collapsed Demucs output and preserve original audio
    strip_status: Dict[str, Any] = {}
    out_strip, applied_strip = mod.strip_bleed_with_demucs(
        audible_wav_48k,
        role=role,
        audio2audio_enabled=True,
        enabled=True,
        status_out=strip_status,
    )
    assert applied_strip is False
    assert out_strip == audible_wav_48k
    assert strip_status.get("demucs_rejected_silence") is True
    out_pk, out_rms = mod._measure_wav_peak_and_rms_dbfs(out_strip)
    assert out_pk == pytest.approx(orig_peak, abs=0.1)
    assert out_rms == pytest.approx(orig_rms, abs=0.1)

    # 2. AceStepRuntime(isolate_stem="demucs")._maybe_isolate_stem MUST also reject collapsed output
    rt_demucs = mod.AceStepRuntime(isolate_stem="demucs", target_lufs="off")
    iso_non_a2a, applied_non_a2a = rt_demucs._maybe_isolate_stem(
        audible_wav_48k, role=role, audio2audio_enabled=False
    )
    assert applied_non_a2a is False
    assert iso_non_a2a == audible_wav_48k
    assert rt_demucs._last_demucs_rejected_silence is True

    iso_a2a, applied_a2a = rt_demucs._maybe_isolate_stem(
        audible_wav_48k, role=role, audio2audio_enabled=True
    )
    assert applied_a2a is False
    assert iso_a2a == audible_wav_48k
    assert rt_demucs._last_demucs_rejected_silence is True

    # Verify calls count before prompt_only bypass check
    calls_before_auto = len(calls)
    assert calls_before_auto == 3

    # 3. AceStepRuntime(isolate_stem="auto") MUST bypass Demucs completely when audio2audio_enabled=False
    rt_auto = mod.AceStepRuntime(isolate_stem="auto", target_lufs="off")
    auto_out, auto_applied = rt_auto._maybe_isolate_stem(
        audible_wav_48k, role=role, audio2audio_enabled=False
    )
    assert auto_applied is False
    assert auto_out == audible_wav_48k
    assert rt_auto._last_demucs_rejected_silence is False
    assert len(calls) == calls_before_auto, "isolate_stem='auto' must skip Demucs in prompt_only mode"

    # 4. End-to-end generate_wav_with_metadata records demucs_rejected_silence=True and preserves audible WAV
    class _AudibleStub:
        def __call__(self, *, save_path: str, **_kwargs: Any) -> List[str]:
            Path(save_path).write_bytes(audible_wav_48k)
            return [save_path]

    rt_demucs._pipeline = _AudibleStub()
    final_wav, meta = rt_demucs.generate_wav_with_metadata(
        {
            "role": role,
            "prompt": "orchestral horn swell",
            "bpm": 88.0,
            "key": "D",
            "mode": "minor",
            "duration_seconds": 0.25,
            "sample_rate": 48000,
        }
    )
    assert meta["demucs_rejected_silence"] is True
    assert meta["demucs_bleed_stripped"] is False
    assert meta["silence_fallback_triggered"] is False
    assert meta["final_peak_dbfs"] == pytest.approx(orig_peak, abs=0.5)
    final_pk, _ = mod._measure_wav_peak_and_rms_dbfs(final_wav)
    assert final_pk == pytest.approx(orig_peak, abs=0.5)


# ---------------------------------------------------------------------------
# Gate G21.1-C2: A2A Silence-Collapse Auto-Fallback, Server Non-Silence & HTTP Client Guard
# ---------------------------------------------------------------------------


def test_g21_1_c2_a2a_silence_auto_fallback_and_non_silence_contract(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    import http.server
    import threading
    from multimodal_gen.synthesizers.neural_stem import NeuralStemProvider, StemProviderConfig

    _install_fake_fastapi(monkeypatch)
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21_1_c2")

    cond_wav = _make_dbfs_wav_bytes(peak_dbfs=-18.0, duration_sec=0.25, sample_rate=16000, nchannels=2)
    cond_b64 = base64.b64encode(cond_wav).decode("ascii")

    # 1. Stub writes -85 dBFS silence on A2A and audible -12 dBFS brass sine on prompt_only retry
    retry_calls: List[Dict[str, Any]] = []

    class _A2ACollapseThenRecoverStub:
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
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            retry_calls.append(
                {
                    "audio2audio_enable": audio2audio_enable,
                    "guidance_scale": guidance_scale,
                    "infer_step": infer_step,
                    "guidance_interval": guidance_interval,
                    "ref_audio_input": ref_audio_input,
                    "task": task,
                }
            )
            if audio2audio_enable:
                # Simulate RTX 3080 sparse-cello A2A silence collapse (~-85 dBFS)
                Path(save_path).write_bytes(
                    _make_dbfs_wav_bytes(peak_dbfs=-85.0, duration_sec=0.5, sample_rate=44100, nchannels=2)
                )
            else:
                # Audible -12 dBFS brass sine on prompt_only fallback
                Path(save_path).write_bytes(
                    _make_dbfs_wav_bytes(peak_dbfs=-12.0, duration_sec=0.5, sample_rate=44100, nchannels=2)
                )
            return [save_path]

    rt_recover = mod.AceStepRuntime(infer_steps=27, isolate_stem="auto", target_lufs="auto")
    rt_recover._pipeline = _A2ACollapseThenRecoverStub()
    monkeypatch.setattr(rt_recover, "_check_packages", lambda: None)
    app_recover = mod.create_app(rt_recover)

    req_body: Dict[str, Any] = {
        "request_id": "g21-1-c2-recover",
        "role": "brass",
        "prompt": "orchestral french horn fanfare",
        "genre": "cinematic",
        "bpm": 88.0,
        "key": "D",
        "mode": "minor",
        "duration_bars": 1,
        "duration_seconds": 0.5,
        "sample_rate": 44100,
        "conditioning_audio_base64": cond_b64,
        "conditioning_mix_level": 0.25,
        "conditioning_mode": "drums_bass_only",
        "guidance_scale": 13.5,
    }

    if isinstance(app_recover, _FakeFastAPI):
        resp = app_recover.routes[("POST", "/v1/stems/generate")](raw_body=req_body, authorization=None)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        resp = TestClient(app_recover).post("/v1/stems/generate", json=req_body).json()

    assert resp["status"] == "ok"
    assert len(retry_calls) == 2
    assert retry_calls[0]["audio2audio_enable"] is True
    assert retry_calls[1]["audio2audio_enable"] is False
    assert retry_calls[1]["ref_audio_input"] is None
    assert retry_calls[1]["guidance_scale"] == pytest.approx(10.0)
    assert retry_calls[1]["infer_step"] == 27
    assert retry_calls[1]["guidance_interval"] == pytest.approx(0.65)

    meta = resp["metadata"]
    assert meta["silence_fallback_triggered"] is True
    assert meta["audio2audio_enable"] is False
    assert meta["demucs_rejected_silence"] is False
    assert meta["raw_peak_dbfs"] > -20.0
    assert meta["final_peak_dbfs"] > -20.0
    assert meta["final_rms_dbfs"] > -25.0

    recovered_wav = base64.b64decode(resp["audio_wav_base64"])
    rec_peak, rec_rms = mod._measure_wav_peak_and_rms_dbfs(recovered_wav)
    assert rec_peak > -20.0
    assert rec_rms == pytest.approx(-16.0, abs=2.5)

    # 2. Always-silent stub -> server MUST return truthful status="error" (never status="ok" with dead WAV)
    always_silent_calls: List[bool] = []

    class _AlwaysSilentStub:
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
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            always_silent_calls.append(bool(audio2audio_enable))
            Path(save_path).write_bytes(
                _make_dbfs_wav_bytes(peak_dbfs=-90.0, duration_sec=0.5, sample_rate=44100, nchannels=2)
            )
            return [save_path]

    rt_silent = mod.AceStepRuntime(infer_steps=27, isolate_stem="auto", target_lufs="auto")
    rt_silent._pipeline = _AlwaysSilentStub()
    monkeypatch.setattr(rt_silent, "_check_packages", lambda: None)
    app_silent = mod.create_app(rt_silent)

    if isinstance(app_silent, _FakeFastAPI):
        err_resp = app_silent.routes[("POST", "/v1/stems/generate")](raw_body=req_body, authorization=None)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        err_resp = TestClient(app_silent).post("/v1/stems/generate", json=req_body).json()

    assert err_resp["status"] == "error"
    assert "silent" in err_resp["error_message"].lower()
    assert always_silent_calls == [True, False]

    # 3. Client-side NeuralStemProvider._generate_via_http rejects mocked -90 dBFS WAV as status="error"
    silent_wav_90 = _make_dbfs_wav_bytes(peak_dbfs=-90.0, duration_sec=0.5, sample_rate=44100, nchannels=2)
    silent_b64 = base64.b64encode(silent_wav_90).decode("ascii")
    response_mode = {"raw_binary": False}

    class _SilentHttpHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
            return

        def do_POST(self) -> None:  # noqa: N802
            length = int(self.headers.get("Content-Length", "0"))
            body = json.loads(self.rfile.read(length).decode("utf-8"))
            if response_mode["raw_binary"]:
                self.send_response(200)
                self.send_header("Content-Type", "audio/wav")
                self.send_header("Content-Length", str(len(silent_wav_90)))
                self.end_headers()
                self.wfile.write(silent_wav_90)
                return
            payload = json.dumps(
                {
                    "schema_version": "neural_stem_v1",
                    "request_id": body.get("request_id", ""),
                    "status": "ok",
                    "role": body.get("role", "brass"),
                    "audio_wav_base64": silent_b64,
                    "model_id": "ace-step-v1",
                    "license_id": "Apache-2.0",
                }
            ).encode("utf-8")
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _SilentHttpHandler)
    srv_thread = threading.Thread(target=srv.serve_forever, daemon=True)
    srv_thread.start()
    try:
        host, port = srv.server_address[:2]
        provider = NeuralStemProvider(
            StemProviderConfig(
                backend="local_gpu_http",
                endpoint_url=f"http://{host}:{port}",
                model_id="ace-step-v1",
                license_id="Apache-2.0",
            )
        )
        out_dir = tmp_path / "silent_http_out"

        # JSON base64 silent WAV -> rejected with status="error"
        response_mode["raw_binary"] = False
        json_res = provider.generate_stem(
            {"request_id": "silent-json", "role": "brass", "prompt": "brass fanfare", "bpm": 88.0, "duration_bars": 1},
            output_dir=out_dir,
        )
        assert json_res.status == "error"
        assert "silent" in json_res.error_message.lower()
        assert json_res.audio_path == ""
        assert list(out_dir.glob("*.wav")) == [] if out_dir.exists() else True

        # Raw audio/wav silent WAV -> also rejected with status="error"
        response_mode["raw_binary"] = True
        bin_res = provider.generate_stem(
            {"request_id": "silent-bin", "role": "brass", "prompt": "brass fanfare", "bpm": 88.0, "duration_bars": 1},
            output_dir=out_dir,
        )
        assert bin_res.status == "error"
        assert "silent" in bin_res.error_message.lower()
        assert bin_res.audio_path == ""
        assert list(out_dir.glob("*.wav")) == [] if out_dir.exists() else True
    finally:
        srv.shutdown()
        srv.server_close()

