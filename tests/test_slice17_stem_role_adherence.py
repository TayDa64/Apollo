"""Slice 17C — ACE-Step Instrument-Role & Brass Adherence Gates (G17-ROLE-1..3).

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
import importlib.util
import io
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

    # 6. Non-A2A (prompt_only) keeps base infer_step and caller guidance_scale untouched
    t2m = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=False,
    )
    assert t2m["effective_infer_step"] == 27
    assert t2m["effective_guidance_scale"] == pytest.approx(7.5)
    assert t2m["effective_ref_audio_strength"] is None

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
    assert low.startswith("solo brass horn section, trumpet, trombone, french horn")
    assert "brass ensemble only" in low
    genre_idx = low.index("g_funk")
    bpm_idx = low.index("90.0 bpm")
    for token in ("trumpet", "trombone", "french horn", "brass"):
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
