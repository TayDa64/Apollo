"""Slice 16A — Local GPU Stem Server Lifecycle, Status Page & Loudness Calibration Tests (G16-STEM-1..5).

Covers:
- G16-STEM-1: Zero top-level heavy imports in ``apollo_slice12_ace_step_colab.py`` and
  pure-stdlib ``stem_server_manager.py``; CLI & PowerShell defaults (420s idle offload,
  ``--dtype auto``, ``--target-lufs auto``).
- G16-STEM-2: ``GET /`` HTML/JSON content negotiation, HTML escaping, auth & path
  redaction (never leaks ``api_key``, ``control_token``, or full checkpoint path),
  auto-refresh meta only during ``starting``/``loading_weights``, ``GET /favicon.ico`` 204,
  and ``/health`` 401 enforcement when Bearer key configured.
- G16-STEM-3: Server-side float32 loudness calibrator ``_calibrate_stem_loudness_pcm``
  lifting ``-21 dBFS`` peak / ``-41 dBFS`` RMS stereo strings to ``-18.0 +/- 1.5 LUFS``
  with peak ``<= 0.795`` (strictly ``< 0.841``), silence guard (``0 dB``), ``--target-lufs off``,
  and stdlib fallback parity.
- G16-STEM-4: Idle VRAM offload (default 420s) + live ``idle_policy`` extend/override;
  ``LocalStemServerManager`` reuse-first, TCP port-conflict fail-fast, 4-thread concurrent
  start deduplication + atomic lockfile creation/pruning, non-loopback safety, JSON-RPC
  ``stems/server_status`` / ``stems/start_local`` / ``stems/offload_vram`` /
  ``stems/set_idle_policy`` / ``stems/stop_local`` + transparent auto-start in
  ``stems/generate`` + clean managed shutdown in ``MusicGenJSONRPCServer.stop()``.
- G16-STEM-5: Parent-PID orphan watchdog exits cleanly with code ``0`` within ``<= 8 s``
  after parent process terminates.
"""

from __future__ import annotations

import ast
import base64
import builtins
import http.server
import importlib.util
import io
import json
import math
import os
import socket
import struct
import subprocess
import sys
import threading
import time
import types
import wave
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

import pytest

from multimodal_gen.server.config import ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.synthesizers.stem_server_manager import (
    DEFAULT_IDLE_OFFLOAD_SECONDS,
    LocalStemServerManager,
    is_pid_alive,
    parse_loopback_endpoint,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
COLAB_SCRIPT_PATH = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"
MANAGER_MODULE_PATH = REPO_ROOT / "multimodal_gen" / "synthesizers" / "stem_server_manager.py"
PS1_SCRIPT_PATH = REPO_ROOT / "scripts" / "start_stem_server.ps1"


def _load_colab_module(name: str = "apollo_slice12_ace_step_colab_s16a") -> Any:
    spec = importlib.util.spec_from_file_location(name, COLAB_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _free_ephemeral_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _pack_wav(
    samples: List[float],
    *,
    sample_rate: int = 44100,
    nchannels: int = 2,
    sampwidth: int = 2,
) -> bytes:
    assert sampwidth == 2
    ints = [max(-32767, min(32767, int(round(s * 32767.0)))) for s in samples]
    pcm = struct.pack(f"<{len(ints)}h", *ints)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(nchannels)
        wf.setsampwidth(sampwidth)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


def _decode_wav_floats(wav_bytes: bytes) -> Tuple[List[float], int, int]:
    with wave.open(io.BytesIO(wav_bytes), "rb") as wf:
        sr = wf.getframerate()
        nch = wf.getnchannels()
        nf = wf.getnframes()
        raw = wf.readframes(nf)
    count = len(raw) // 2
    vals = struct.unpack(f"<{count}h", raw)
    return [v / 32768.0 for v in vals], sr, nch


def _make_high_crest_strings_wav(
    *,
    duration_sec: float = 2.0,
    sample_rate: int = 22050,
    rms_dbfs: float = -41.0,
    peak_dbfs: float = -21.0,
) -> bytes:
    """Synthesize a stereo WAV matching the empirical RTX 3080 quiet strings profile (-41 dBFS RMS / -21 dBFS peak)."""
    nframes = int(round(duration_sec * sample_rate))
    # Continuous body sine amplitude giving ~rms_dbfs (-41 dBFS RMS -> amp = sqrt(2) * 10^(-41/20))
    body_amp = math.sqrt(2.0) * (10.0 ** (rms_dbfs / 20.0))
    peak_amp = 10.0 ** (peak_dbfs / 20.0)
    samples: List[float] = []
    # Inject sparse short bowed swells reaching peak_amp (~10 ms bursts every 0.5 s)
    burst_len = max(1, int(0.010 * sample_rate))
    burst_period = max(1, int(0.500 * sample_rate))
    for i in range(nframes):
        phase = 2.0 * math.pi * 220.0 * i / sample_rate
        val_l = body_amp * math.sin(phase)
        val_r = body_amp * math.sin(phase + 0.3)
        pos_in_period = i % burst_period
        if pos_in_period < burst_len:
            env = math.sin(math.pi * pos_in_period / float(burst_len))
            val_l = (peak_amp * env) * math.sin(2.0 * math.pi * 440.0 * i / sample_rate)
            val_r = (peak_amp * env) * math.sin(2.0 * math.pi * 440.0 * i / sample_rate + 0.15)
        samples.append(val_l)
        samples.append(val_r)
    return _pack_wav(samples, sample_rate=sample_rate, nchannels=2, sampwidth=2)


# ---------------------------------------------------------------------------
# Lightweight in-process FastAPI shim for testing create_app() in stdlib .venv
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
        self.text = content if isinstance(content, str) else ""

    def json(self) -> Any:
        if isinstance(self.content, (dict, list)):
            return self.content
        return json.loads(self.text)


class _FakeHTMLResponse(_FakeResponse):
    def __init__(self, content: str, status_code: int = 200, headers: Optional[Dict[str, str]] = None) -> None:
        super().__init__(content, status_code=status_code, headers=headers, media_type="text/html")


class _FakeJSONResponse(_FakeResponse):
    def __init__(self, content: Any, status_code: int = 200, headers: Optional[Dict[str, str]] = None) -> None:
        super().__init__(content, status_code=status_code, headers=headers, media_type="application/json")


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
    """Install minimal fastapi/fastapi.responses modules if fastapi is not in .venv."""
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
    resp_mod.HTMLResponse = _FakeHTMLResponse  # type: ignore[attr-defined]
    resp_mod.JSONResponse = _FakeJSONResponse  # type: ignore[attr-defined]

    monkeypatch.setitem(sys.modules, "fastapi", fa_mod)
    monkeypatch.setitem(sys.modules, "fastapi.responses", resp_mod)


# ---------------------------------------------------------------------------
# G16-STEM-1: Zero top-level heavy imports & CLI / PS1 defaults
# ---------------------------------------------------------------------------


def test_g16_stem_1_zero_heavy_imports_and_cli_ps1_defaults() -> None:
    forbidden_colab = {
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
    colab_tree = ast.parse(COLAB_SCRIPT_PATH.read_text(encoding="utf-8"))
    for node in colab_tree.body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert alias.name.split(".")[0] not in forbidden_colab
        elif isinstance(node, ast.ImportFrom) and node.module:
            assert node.module.split(".")[0] not in forbidden_colab

    # stem_server_manager.py must be strictly pure stdlib (not even pydantic or multimodal_gen)
    forbidden_manager = forbidden_colab | {"pydantic", "apollo_colab_kit", "multimodal_gen", "mido", "yaml"}
    mgr_tree = ast.parse(MANAGER_MODULE_PATH.read_text(encoding="utf-8"))
    for node in mgr_tree.body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert alias.name.split(".")[0] not in forbidden_manager
        elif isinstance(node, ast.ImportFrom) and node.module:
            assert node.module.split(".")[0] not in forbidden_manager

    mod = _load_colab_module()
    args = mod.parse_args([])
    assert args.idle_offload_seconds == 420
    assert args.parent_pid == 0
    assert args.control_token == ""
    assert args.target_lufs == "auto"
    assert args.dtype == "auto"
    assert DEFAULT_IDLE_OFFLOAD_SECONDS == 420

    custom = mod.parse_args(
        [
            "--idle-offload-seconds",
            "0",
            "--parent-pid",
            "12345",
            "--control-token",
            "tok-abc",
            "--target-lufs",
            "off",
            "--dtype",
            "float16",
        ]
    )
    assert custom.idle_offload_seconds == 0
    assert custom.parent_pid == 12345
    assert custom.control_token == "tok-abc"
    assert custom.target_lufs == "off"
    assert custom.dtype == "float16"

    # PowerShell helper defaults
    ps1_text = PS1_SCRIPT_PATH.read_text(encoding="utf-8")
    assert '[string]$Dtype = "auto"' in ps1_text
    assert "[int]$IdleOffloadSeconds = 420" in ps1_text
    assert '[string]$TargetLufs = "auto"' in ps1_text
    assert '"--idle-offload-seconds"' in ps1_text
    assert '"--target-lufs"' in ps1_text


# ---------------------------------------------------------------------------
# G16-STEM-2: GET / HTML & JSON, Auth/Path Redaction, Escaping, /favicon.ico
# ---------------------------------------------------------------------------


def test_g16_stem_2_root_status_page_redaction_and_control_auth(monkeypatch: pytest.MonkeyPatch) -> None:
    _install_fake_fastapi(monkeypatch)
    mod = _load_colab_module()

    secret_api_key = "super-secret-api-key-999"
    secret_ctrl_token = "ephemeral-ctrl-nonce-777"
    full_ckpt_path = r"C:\Users\PrivateUser\.apollo\models\ace-step-v1"

    rt = mod.AceStepRuntime(
        model_id="ace-step-v1",
        checkpoint_dir=full_ckpt_path,
        dtype="float16",
        isolate_stem="off",
    )
    # Inject XSS-like device string & mock packages present
    rt._device = 'cuda:0 (<script>alert("xss")</script>)'
    monkeypatch.setattr(rt, "_check_packages", lambda: None)

    shutdown_called = threading.Event()
    app = mod.create_app(
        rt,
        expected_api_key=secret_api_key,
        control_token=secret_ctrl_token,
        shutdown_callback=lambda: shutdown_called.set(),
    )

    if isinstance(app, _FakeFastAPI):
        # 1. GET / with text/html (no Bearer required)
        resp_html = app.routes[("GET", "/")](accept="text/html,application/xhtml+xml")
        assert resp_html.status_code == 200
        assert "text/html" in resp_html.media_type
        assert "ace-step-v1" in resp_html.text
        assert "Apache-2.0" in resp_html.text
        assert 'href="/health"' in resp_html.text
        assert 'href="/docs"' in resp_html.text
        # XSS escaped
        assert "<script>" not in resp_html.text
        assert "&lt;script&gt;" in resp_html.text
        # No secret or full checkpoint path leaked
        assert secret_api_key not in resp_html.text
        assert secret_ctrl_token not in resp_html.text
        assert "PrivateUser" not in resp_html.text
        assert "ace-step-v1" in resp_html.text
        # Auto-refresh NOT present in idle_cold
        assert 'http-equiv="refresh"' not in resp_html.text

        # Auto-refresh IS present while loading_weights
        rt.state = "loading_weights"
        rt.progress = 0.55
        resp_loading = app.routes[("GET", "/")](accept="text/html")
        assert 'http-equiv="refresh"' in resp_loading.text
        assert "LOADING WEIGHTS (55%)" in resp_loading.text
        rt.state = "idle_cold"

        # 2. GET / with Accept: application/json
        resp_json = app.routes[("GET", "/")](accept="application/json")
        assert resp_json.status_code == 200
        data = resp_json.json()
        assert data["schema_version"] == "neural_stem_v1"
        assert data["auth_required"] is True
        assert data["endpoints"]["health"] == "/health"
        assert data["endpoints"]["docs"] == "/docs"
        serialized = json.dumps(data)
        assert secret_api_key not in serialized
        assert secret_ctrl_token not in serialized
        assert "PrivateUser" not in serialized

        # 3. GET /favicon.ico -> 204
        fav = app.routes[("GET", "/favicon.ico")]()
        assert fav.status_code == 204

        # 4. GET /health without Bearer -> 401; with Bearer -> 200 + additive keys
        with pytest.raises(_FakeHTTPException) as exc_info:
            app.routes[("GET", "/health")](authorization=None)
        assert exc_info.value.status_code == 401

        ok_health = app.routes[("GET", "/health")](authorization=f"Bearer {secret_api_key}")
        assert ok_health["available"] is True
        assert ok_health["idle_offload_seconds"] == 420
        assert "vram_mb" in ok_health
        assert "uptime_seconds" in ok_health
        assert "pid" in ok_health

        # 5. Control endpoint rejects missing/wrong token or non-loopback client
        with pytest.raises(_FakeHTTPException) as exc_ctrl:
            app.routes[("POST", "/v1/internal/offload")](
                _FakeRequest("127.0.0.1"), x_apollo_control_token="wrong"
            )
        assert exc_ctrl.value.status_code == 403

        with pytest.raises(_FakeHTTPException) as exc_remote:
            app.routes[("POST", "/v1/internal/offload")](
                _FakeRequest("192.168.1.50"), x_apollo_control_token=secret_ctrl_token
            )
        assert exc_remote.value.status_code == 403

        # Valid control token succeeds
        idle_res = app.routes[("POST", "/v1/internal/idle_policy")](
            _FakeRequest("127.0.0.1"),
            raw_body={"idle_offload_seconds": 900, "extend_seconds": 600},
            x_apollo_control_token=secret_ctrl_token,
        )
        assert idle_res["ok"] is True
        assert idle_res["idle_offload_seconds"] == 900

        shut_res = app.routes[("POST", "/v1/internal/shutdown")](
            _FakeRequest("127.0.0.1"), x_apollo_control_token=secret_ctrl_token
        )
        assert shut_res["shutting_down"] is True
        assert shutdown_called.wait(timeout=2.0)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        client = TestClient(app)
        r_html = client.get("/", headers={"Accept": "text/html"})
        assert r_html.status_code == 200
        assert "text/html" in r_html.headers["content-type"]
        assert "<script>" not in r_html.text
        assert secret_api_key not in r_html.text
        assert secret_ctrl_token not in r_html.text
        assert "PrivateUser" not in r_html.text
        assert 'http-equiv="refresh"' not in r_html.text

        r_json = client.get("/", headers={"Accept": "application/json"})
        assert r_json.status_code == 200
        assert r_json.json()["schema_version"] == "neural_stem_v1"

        assert client.get("/favicon.ico").status_code == 204
        assert client.get("/health").status_code == 401
        assert client.get("/health", headers={"Authorization": f"Bearer {secret_api_key}"}).status_code == 200


# ---------------------------------------------------------------------------
# G16-STEM-3: Server-Side Float32 Loudness Calibration & Stdlib Fallback
# ---------------------------------------------------------------------------


def test_g16_stem_3_loudness_calibration_strings_lead_silence_and_off(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mod = _load_colab_module()

    # 1. Empirical -21 dBFS peak / -41 dBFS RMS stereo strings -> -18.0 +/- 1.5 LUFS, peak <= 0.795 (< 0.841)
    quiet_strings = _make_high_crest_strings_wav(
        duration_sec=2.0,
        sample_rate=22050,
        rms_dbfs=-41.0,
        peak_dbfs=-21.0,
    )
    in_samples, sr, nch = _decode_wav_floats(quiet_strings)
    in_lufs, in_peak = mod._measure_gated_loudness_stdlib(in_samples, nchannels=nch, sample_rate=sr)
    assert -43.0 <= in_lufs <= -38.0
    assert 0.075 <= in_peak <= 0.095

    cal_strings = mod._calibrate_stem_loudness_pcm(quiet_strings, "strings", "auto")
    out_samples, out_sr, out_nch = _decode_wav_floats(cal_strings)
    out_lufs, out_peak = mod._measure_gated_loudness_stdlib(out_samples, nchannels=out_nch, sample_rate=out_sr)
    assert -19.5 <= out_lufs <= -16.5, f"Calibrated strings LUFS out of target band: {out_lufs:.2f}"
    assert out_peak <= 0.795, f"Calibrated strings peak exceeded -2.0 dBFS ceiling: {out_peak:.4f}"
    assert out_peak < 0.841

    # 2. Lead role targets -16.0 +/- 1.5 LUFS with peak <= 0.795
    quiet_lead = _make_high_crest_strings_wav(
        duration_sec=1.5,
        sample_rate=22050,
        rms_dbfs=-30.0,
        peak_dbfs=-14.0,
    )
    cal_lead = mod._calibrate_stem_loudness_pcm(quiet_lead, "lead", "auto")
    lead_samples, lead_sr, lead_nch = _decode_wav_floats(cal_lead)
    lead_lufs, lead_peak = mod._measure_gated_loudness_stdlib(lead_samples, nchannels=lead_nch, sample_rate=lead_sr)
    assert -17.5 <= lead_lufs <= -14.5, f"Calibrated lead LUFS out of target band: {lead_lufs:.2f}"
    assert lead_peak <= 0.795

    # 3. Dead silence (-90 dBFS) -> 0 dB applied (noise floor NOT amplified)
    silence_amp = 10.0 ** (-90.0 / 20.0)
    silence_wav = _pack_wav(
        [silence_amp * math.sin(2.0 * math.pi * 100.0 * i / 16000) for i in range(16000 * 2)],
        sample_rate=16000,
        nchannels=2,
    )
    cal_silence = mod._calibrate_stem_loudness_pcm(silence_wav, "strings", "auto")
    assert cal_silence == silence_wav

    # 4. --target-lufs off -> untouched pass-through
    cal_off = mod._calibrate_stem_loudness_pcm(quiet_strings, "strings", "off")
    assert cal_off == quiet_strings

    # 5. Pure-stdlib fallback matches numpy path when numpy import fails
    real_import = builtins.__import__

    def _no_numpy_import(name: str, *args: Any, **kwargs: Any) -> Any:
        if name == "numpy" or name.startswith("numpy."):
            raise ImportError("simulated missing numpy")
        return real_import(name, *args, **kwargs)

    monkeypatch.setattr(builtins, "__import__", _no_numpy_import)
    cal_stdlib = mod._calibrate_stem_loudness_pcm(quiet_strings, "strings", "auto")
    std_samples, std_sr, std_nch = _decode_wav_floats(cal_stdlib)
    std_lufs, std_peak = mod._measure_gated_loudness_stdlib(std_samples, nchannels=std_nch, sample_rate=std_sr)
    assert -19.5 <= std_lufs <= -16.5
    assert std_peak <= 0.795
    assert abs(std_lufs - out_lufs) < 0.25


# ---------------------------------------------------------------------------
# G16-STEM-4: Idle Offload Policy + LocalStemServerManager & JSON-RPC Lifecycle
# ---------------------------------------------------------------------------


def test_g16_stem_4_idle_offload_default_420_and_live_extend(monkeypatch: pytest.MonkeyPatch) -> None:
    mod = _load_colab_module()
    rt = mod.AceStepRuntime(isolate_stem="off")
    monkeypatch.setattr(rt, "_check_packages", lambda: None)

    assert rt.idle_offload_seconds == 420
    # Simulate loaded warm pipeline
    rt._pipeline = object()
    rt.state = "ready"
    rt._idle_deadline_ts = time.monotonic() + 420.0

    h0 = rt.health_dict()
    assert h0["available"] is True
    assert h0["warm"] is True
    assert h0["state"] == "ready"
    assert h0["idle_offload_seconds"] == 420
    assert h0["idle_remaining_seconds"] is not None
    assert 410.0 <= h0["idle_remaining_seconds"] <= 421.0

    # User extends idle timer live by +600s (+10m)
    h_ext = rt.set_idle_policy(extend_seconds=600)
    assert h_ext["idle_remaining_seconds"] is not None
    assert h_ext["idle_remaining_seconds"] >= 1000.0

    # User switches policy to 0 (Never offload) -> maybe_idle_offload does NOT offload
    h_never = rt.set_idle_policy(idle_offload_seconds=0)
    assert h_never["idle_offload_seconds"] == 0
    assert h_never["idle_remaining_seconds"] is None
    assert rt.maybe_idle_offload() is False
    assert rt._pipeline is not None

    # User sets short timeout and deadline expires -> offloads cleanly while /health stays available=True
    rt.set_idle_policy(idle_offload_seconds=5)
    rt._idle_deadline_ts = time.monotonic() - 1.0
    assert rt.maybe_idle_offload() is True
    assert rt._pipeline is None

    h_off = rt.health_dict()
    assert h_off["status"] == "ok"
    assert h_off["available"] is True
    assert h_off["warm"] is False
    assert h_off["state"] == "offloaded"
    assert h_off["vram_mb"] == 0.0


def _write_mock_stem_server_script(script_path: Path) -> None:
    """Write a fast pure-stdlib HTTP mock server implementing the Slice 16A ACE-Step endpoints."""
    script_path.write_text(
        '''
import argparse
import base64
import http.server
import io
import json
import math
import os
import struct
import threading
import time
import wave

def _make_wav_b64(dur=0.25, sr=16000):
    n = max(1, int(dur * sr))
    vals = [int(round(0.35 * 32767 * math.sin(2.0 * math.pi * 440.0 * i / sr))) for i in range(n)]
    pcm = struct.pack(f"<{n}h", *vals)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm)
    return base64.b64encode(buf.getvalue()).decode("ascii")

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8790)
    p.add_argument("--dtype", default="auto")
    p.add_argument("--isolate-stem", default="auto")
    p.add_argument("--checkpoint-dir", default="")
    p.add_argument("--cpu-offload", action="store_true")
    p.add_argument("--idle-offload-seconds", type=int, default=420)
    p.add_argument("--parent-pid", type=int, default=0)
    p.add_argument("--control-token", default="")
    p.add_argument("--api-key", default="")
    args, _ = p.parse_known_args()

    state = {
        "state": "idle_cold",
        "warm": False,
        "progress": 0.0,
        "vram_mb": 0.0,
        "idle_offload_seconds": args.idle_offload_seconds,
        "idle_remaining_seconds": None,
        "started_at": time.time(),
    }

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *a):
            pass

        def _send(self, code, obj):
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def _health_payload(self):
            return {
                "schema_version": "neural_stem_v1",
                "status": "ok",
                "available": True,
                "model_id": "ace-step-v1",
                "license_id": "Apache-2.0",
                "device": "cuda:0 (Mock GPU)",
                "reason": "Mock ACE-Step server ready.",
                "state": state["state"],
                "warm": state["warm"],
                "progress": state["progress"],
                "stage_detail": f"state={state['state']}",
                "vram_mb": state["vram_mb"],
                "uptime_seconds": round(time.time() - state["started_at"], 1),
                "idle_offload_seconds": state["idle_offload_seconds"],
                "idle_remaining_seconds": state["idle_remaining_seconds"],
                "pid": os.getpid(),
            }

        def do_GET(self):
            if self.path == "/health":
                self._send(200, self._health_payload())
                return
            self._send(404, {"error": "not found"})

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(n) if n > 0 else b"{}"
            body = json.loads(raw.decode("utf-8") or "{}")
            tok = self.headers.get("X-Apollo-Control-Token", "")
            if self.path.startswith("/v1/internal/") and args.control_token and tok != args.control_token:
                self._send(403, {"error": "bad token"})
                return
            if self.path == "/v1/internal/warmup":
                state["state"] = "ready"
                state["warm"] = True
                state["progress"] = 1.0
                state["vram_mb"] = 4096.0
                state["idle_remaining_seconds"] = float(state["idle_offload_seconds"]) if state["idle_offload_seconds"] > 0 else None
                self._send(200, {"ok": True, **self._health_payload()})
                return
            if self.path == "/v1/internal/offload":
                state["state"] = "offloaded"
                state["warm"] = False
                state["progress"] = 0.0
                state["vram_mb"] = 0.0
                state["idle_remaining_seconds"] = None
                self._send(200, {"ok": True, "offloaded": True, **self._health_payload()})
                return
            if self.path == "/v1/internal/idle_policy":
                if body.get("idle_offload_seconds") is not None:
                    state["idle_offload_seconds"] = int(body["idle_offload_seconds"])
                    state["idle_remaining_seconds"] = float(state["idle_offload_seconds"]) if (state["idle_offload_seconds"] > 0 and state["warm"]) else None
                if body.get("extend_seconds") is not None and state["idle_offload_seconds"] > 0:
                    base = state["idle_remaining_seconds"] or float(state["idle_offload_seconds"])
                    state["idle_remaining_seconds"] = base + float(body["extend_seconds"])
                self._send(200, {"ok": True, **self._health_payload()})
                return
            if self.path == "/v1/internal/shutdown":
                self._send(200, {"ok": True, "shutting_down": True})
                threading.Thread(target=self.server.shutdown, daemon=True).start()
                return
            if self.path == "/v1/stems/generate":
                self._send(200, {
                    "schema_version": "neural_stem_v1",
                    "request_id": body.get("request_id", ""),
                    "status": "ok",
                    "role": body.get("role", "strings"),
                    "audio_wav_base64": _make_wav_b64(),
                    "sample_rate": 16000,
                    "duration_seconds": 0.25,
                    "bpm": float(body.get("bpm", 120.0)),
                    "start_bar": int(body.get("start_bar", 1)),
                    "model_id": "ace-step-v1",
                    "license_id": "Apache-2.0",
                    "latency_ms": 5.0,
                    "error_message": "",
                })
                return
            self._send(404, {"error": "not found"})

    srv = http.server.ThreadingHTTPServer((args.host, args.port), Handler)
    print('[APOLLO_STEM_STAGE] {"state": "starting", "progress": 0.2, "detail": "Mock server listening"}', flush=True)
    try:
        srv.serve_forever()
    finally:
        srv.server_close()

if __name__ == "__main__":
    main()
'''.lstrip(),
        encoding="utf-8",
    )


def test_g16_stem_4_manager_reuse_port_conflict_and_non_loopback(tmp_path: Path) -> None:
    # 1. Reuse existing external neural_stem_v1 server -> 0 spawns, shutdown_if_managed leaves alive!
    ext_port = _free_ephemeral_port()

    class _ExtHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *a: Any) -> None:
            pass

        def do_GET(self) -> None:
            if self.path == "/health":
                payload = json.dumps(
                    {
                        "schema_version": "neural_stem_v1",
                        "status": "ok",
                        "available": True,
                        "model_id": "ace-step-v1",
                        "license_id": "Apache-2.0",
                        "device": "cuda:0 (External)",
                        "state": "ready",
                        "warm": True,
                    }
                ).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

    ext_srv = http.server.ThreadingHTTPServer(("127.0.0.1", ext_port), _ExtHandler)
    ext_thread = threading.Thread(target=ext_srv.serve_forever, daemon=True)
    ext_thread.start()
    try:
        spawn_calls: List[List[str]] = []
        cfg_path = tmp_path / "stem_provider.json"
        cfg_path.write_text(
            json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{ext_port}"}),
            encoding="utf-8",
        )
        mgr = LocalStemServerManager(
            config_path=cfg_path,
            runtime_dir=tmp_path / "_runtime",
            prefs_path=tmp_path / "stem_server_prefs.json",
            popen_factory=lambda cmd, lp: spawn_calls.append(cmd),
        )
        res = mgr.ensure_started(preload=False)
        assert res["ok"] is True
        assert res["available"] is True
        assert res["managed_by_apollo"] is False
        assert len(spawn_calls) == 0

        # stop_local(force=False) refuses externally managed server
        refuse = mgr.stop_local(force=False)
        assert refuse["ok"] is False
        assert refuse["stopped"] is False

        # shutdown_if_managed() leaves external server alive
        mgr.shutdown_if_managed()
        still_up = mgr.get_status()
        assert still_up["available"] is True
    finally:
        ext_srv.shutdown()
        ext_srv.server_close()

    # 2. Port conflict (raw non-Apollo TCP socket) -> fails fast, 0 spawns
    conflict_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    conflict_sock.bind(("127.0.0.1", 0))
    conflict_sock.listen(1)
    conflict_port = int(conflict_sock.getsockname()[1])
    try:
        conflict_spawns: List[List[str]] = []
        cfg2 = tmp_path / "stem_conflict.json"
        cfg2.write_text(
            json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{conflict_port}"}),
            encoding="utf-8",
        )
        mgr2 = LocalStemServerManager(
            config_path=cfg2,
            runtime_dir=tmp_path / "_runtime2",
            prefs_path=tmp_path / "prefs2.json",
            popen_factory=lambda cmd, lp: conflict_spawns.append(cmd),
        )
        res2 = mgr2.ensure_started()
        assert res2["ok"] is False
        assert "already in use by another process" in res2["error"].lower()
        assert len(conflict_spawns) == 0
    finally:
        conflict_sock.close()

    # 3. Non-loopback & cloud backend safety -> NEVER spawns
    for bad_cfg in (
        {"backend": "colab_tunnel", "endpoint_url": "https://demo.trycloudflare.com"},
        {"backend": "byok_cloud_api", "endpoint_url": "https://api.example.com"},
        {"backend": "local_gpu_http", "endpoint_url": "http://192.168.1.50:8790"},
    ):
        bad_spawns: List[List[str]] = []
        mgr_bad = LocalStemServerManager(
            runtime_dir=tmp_path / "_runtime_bad",
            prefs_path=tmp_path / "prefs_bad.json",
            popen_factory=lambda cmd, lp: bad_spawns.append(cmd),
        )
        r_bad = mgr_bad.ensure_started(config=bad_cfg)
        assert r_bad["ok"] is False
        assert len(bad_spawns) == 0

    is_lb, host, port, _ = parse_loopback_endpoint("http://localhost:8799")
    assert (is_lb, host, port) == (True, "localhost", 8799)


def test_g16_stem_4_concurrent_dedup_jsonrpc_lifecycle_and_autostart(tmp_path: Path) -> None:
    port = _free_ephemeral_port()
    mock_script = tmp_path / "mock_acestep_server.py"
    _write_mock_stem_server_script(mock_script)

    ckpt_dir = tmp_path / "ace-step-v1"
    ckpt_dir.mkdir(parents=True, exist_ok=True)
    (ckpt_dir / "config.json").write_text("{}", encoding="utf-8")

    cfg_path = tmp_path / "stem_provider.json"
    cfg_path.write_text(
        json.dumps(
            {
                "backend": "local_gpu_http",
                "endpoint_url": f"http://127.0.0.1:{port}",
                "model_id": "ace-step-v1",
                "license_id": "Apache-2.0",
            }
        ),
        encoding="utf-8",
    )
    runtime_dir = tmp_path / "_runtime"
    prefs_path = tmp_path / "stem_server_prefs.json"

    spawn_count = 0
    spawn_lock = threading.Lock()
    real_popen = subprocess.Popen

    def _counting_popen(cmd: List[str], _log_path: Path) -> Any:
        nonlocal spawn_count
        with spawn_lock:
            spawn_count += 1
        return real_popen(
            cmd,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )

    mgr = LocalStemServerManager(
        config_path=cfg_path,
        runtime_dir=runtime_dir,
        prefs_path=prefs_path,
        venv_python=sys.executable,
        checkpoint_dir=ckpt_dir,
        server_script=mock_script,
        popen_factory=_counting_popen,
    )
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path / "stems")),
        stem_config_path=cfg_path,
        stem_server_manager=mgr,
    )

    try:
        # 1. Initial server_status reports stopped + local_install_detected=True
        st0 = srv.dispatch("stems/server_status", {}, req_id=1)["result"]
        assert st0["state"] == "stopped"
        assert st0["local_install_detected"] is True
        assert st0["idle_offload_seconds"] == 420

        # 2. 4 threads call ensure_started() simultaneously -> EXACTLY 1 subprocess spawned!
        results: List[Dict[str, Any]] = []
        barrier = threading.Barrier(4)

        def _worker() -> None:
            barrier.wait()
            results.append(mgr.ensure_started(preload=True, wait_for_http_seconds=10.0))

        threads = [threading.Thread(target=_worker) for _ in range(4)]
        for t in threads:
            t.start()
        for t in threads:
            t.join(timeout=15.0)

        assert len(results) == 4
        assert all(r["ok"] is True and r["available"] is True for r in results)
        assert spawn_count == 1

        lockfile = runtime_dir / f"stem_server_{port}.lock"
        assert lockfile.is_file()

        # 3. stems/server_status shows ready + warm
        st1 = srv.dispatch("stems/server_status", {}, req_id=2)["result"]
        assert st1["state"] == "ready"
        assert st1["warm"] is True
        assert st1["managed_by_apollo"] is True

        # 4. stems/set_idle_policy persists preference + updates running server live
        pol = srv.dispatch(
            "stems/set_idle_policy",
            {"idle_offload_seconds": 900, "extend_seconds": 600},
            req_id=3,
        )["result"]
        assert pol["ok"] is True
        assert pol["idle_offload_seconds"] == 900
        assert pol["idle_remaining_seconds"] >= 1490.0
        assert json.loads(prefs_path.read_text(encoding="utf-8"))["idle_offload_seconds"] == 900

        # 5. stems/offload_vram sets state="offloaded" while /health stays available=True
        off = srv.dispatch("stems/offload_vram", {}, req_id=4)["result"]
        assert off["ok"] is True
        assert off["state"] == "offloaded"
        assert off["available"] is True
        assert off["warm"] is False
        assert off["vram_mb"] == 0.0

        # 6. MusicGenJSONRPCServer.stop() cleanly terminates managed child & prunes lockfile
        srv.stop()
        assert not lockfile.exists()
        st2 = srv.dispatch("stems/server_status", {}, req_id=5)["result"]
        assert st2["state"] == "stopped"
        assert st2["managed_by_apollo"] is False

        # 7. Transparent auto-start inside stems/generate when local server is stopped!
        gen = srv.dispatch(
            "stems/generate",
            {
                "role": "strings",
                "prompt": "lush warm strings",
                "bpm": 120.0,
                "start_bar": 1,
                "duration_bars": 2,
                "output_dir": str(tmp_path / "stems"),
            },
            req_id=6,
        )["result"]
        assert gen["ok"] is True
        assert gen["status"] == "ok"
        assert Path(gen["audio_path"]).is_file()
        assert spawn_count == 2
    finally:
        srv.stop()


# ---------------------------------------------------------------------------
# G16-STEM-5: Parent-PID Orphan Watchdog Self-Exit
# ---------------------------------------------------------------------------


def test_g16_stem_5_parent_pid_orphan_watchdog_exits_cleanly(tmp_path: Path) -> None:
    """Spawn a short-lived parent and child running AceStepRuntime.start_parent_watchdog; kill parent -> exit 0 <= 8s."""
    parent_proc = subprocess.Popen(
        [sys.executable, "-c", "import time; time.sleep(30)"],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    child_code = f"""
import importlib.util, threading, time
spec = importlib.util.spec_from_file_location("colab_wd", {str(COLAB_SCRIPT_PATH)!r})
mod = importlib.util.module_from_spec(spec)
spec.loader.exec_module(mod)
rt = mod.AceStepRuntime(isolate_stem="off")
done = threading.Event()
rt.start_parent_watchdog({parent_proc.pid}, on_orphan=lambda: done.set(), poll_interval=0.5)
print("WATCHDOG_READY", flush=True)
ok = done.wait(timeout=15.0)
rt.stop_background_threads()
raise SystemExit(0 if ok else 2)
"""
    child_proc = subprocess.Popen(
        [sys.executable, "-u", "-c", child_code],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    try:
        assert child_proc.stdout is not None
        ready_line = child_proc.stdout.readline().strip()
        assert ready_line == "WATCHDOG_READY"

        # Kill parent process; child watchdog must detect orphan and exit cleanly with code 0 within <= 8s
        t0 = time.monotonic()
        parent_proc.terminate()
        parent_proc.wait(timeout=5.0)

        rc = child_proc.wait(timeout=8.0)
        elapsed = time.monotonic() - t0
        assert rc == 0, f"Orphan watchdog exited with unexpected code {rc}"
        assert elapsed <= 8.0
    finally:
        if parent_proc.poll() is None:
            parent_proc.kill()
        if child_proc.poll() is None:
            child_proc.kill()


# ---------------------------------------------------------------------------
# G16.1: Windows Exclusive Port Binding (Stale Gateway Prevention)
# ---------------------------------------------------------------------------


def test_g161_jsonrpc_http_exclusive_port_bind(tmp_path: Path) -> None:
    """Binding a second MusicGenJSONRPCServer on an active port must raise OSError."""
    from multimodal_gen.server.jsonrpc_server import _ExclusiveThreadingHTTPServer

    assert _ExclusiveThreadingHTTPServer.allow_reuse_address is (sys.platform != "win32")

    srv1 = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path / "gw1")),
        host="127.0.0.1",
        port=0,
    )
    srv2: Optional[MusicGenJSONRPCServer] = None
    try:
        srv1.start_async()
        bound_port = srv1.port
        assert bound_port > 0
        assert srv1._httpd is not None
        assert isinstance(srv1._httpd, _ExclusiveThreadingHTTPServer)

        srv2 = MusicGenJSONRPCServer(
            config=ServerConfig(default_output_dir=str(tmp_path / "gw2")),
            host="127.0.0.1",
            port=bound_port,
        )
        with pytest.raises(OSError):
            srv2.start_async()
    finally:
        if srv2 is not None:
            srv2.stop()
            try:
                srv2._worker.shutdown(wait=False, timeout=2.0)
            except Exception:
                pass
        srv1.stop()
        try:
            srv1._worker.shutdown(wait=False, timeout=2.0)
        except Exception:
            pass


def test_g161_stale_lockfile_pruned_when_child_dead_even_if_owner_pid_recycled(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """When child GPU server PID is dead, prune lockfile even if Windows recycled managed_by_pid."""
    import multimodal_gen.synthesizers.stem_server_manager as mgr_mod

    runtime_dir = tmp_path / "_runtime"
    runtime_dir.mkdir(parents=True, exist_ok=True)
    lock_path = runtime_dir / "stem_server_8790.lock"
    lock_path.write_text(
        json.dumps(
            {
                "pid": 999991,
                "port": 8790,
                "managed_by_pid": 999992,
                "started_at": time.time(),
            }
        ),
        encoding="utf-8",
    )

    monkeypatch.setattr(mgr_mod, "is_pid_alive", lambda pid: int(pid) == 999992)
    manager = LocalStemServerManager(runtime_dir=runtime_dir)
    assert manager._prune_stale_lockfile(lock_path) is True
    assert not lock_path.exists()


# ---------------------------------------------------------------------------
# G16.2: FastAPI Route Annotations + No Missing Query `request` HTTP 422
# ---------------------------------------------------------------------------


def test_g162_fastapi_routes_no_query_request_422(monkeypatch: pytest.MonkeyPatch) -> None:
    """Verify no route leaves unresolved string Request/Response annotations or requires query `request` (HTTP 422)."""
    import inspect
    import typing

    _install_fake_fastapi(monkeypatch)
    import fastapi  # type: ignore[import-not-found]

    mod = _load_colab_module("apollo_slice12_ace_step_colab_s162")
    rt = mod.AceStepRuntime(model_id="ace-step-v1", dtype="float16", isolate_stem="off")
    monkeypatch.setattr(rt, "_check_packages", lambda: None)
    monkeypatch.setattr(rt, "start_warmup_async", lambda: rt.health_dict())

    shutdown_called = threading.Event()
    ctrl_tok = "s162-ctrl-token"
    app = mod.create_app(
        rt,
        expected_api_key="",
        control_token=ctrl_tok,
        shutdown_callback=lambda: shutdown_called.set(),
    )

    if isinstance(app, _FakeFastAPI):
        # 1. GET / must not take a `request` parameter at all
        root_fn = app.routes[("GET", "/")]
        root_sig = inspect.signature(root_fn)
        assert "request" not in root_sig.parameters
        assert "accept" in root_sig.parameters

        # 2. Every route handler must resolve cleanly via typing.get_type_hints()
        #    (which evaluates string annotations against module globals, exactly like FastAPI)
        for (method, path), fn in app.routes.items():
            raw_ann = getattr(fn, "__annotations__", {})
            assert raw_ann.get("request") != "Request", f"Unresolved string Request annotation on {method} {path}"
            assert raw_ann.get("return") != "Response", f"Unresolved string Response annotation on {method} {path}"
            hints = typing.get_type_hints(fn)
            if "request" in inspect.signature(fn).parameters:
                assert hints["request"] is fastapi.Request, f"Expected resolved Request class on {method} {path}"

        # 3. Smoke-call all affected endpoints directly
        r_html = root_fn(accept="text/html")
        assert r_html.status_code == 200 and "text/html" in r_html.media_type
        r_json = root_fn(accept="application/json")
        assert r_json.status_code == 200 and r_json.json()["schema_version"] == "neural_stem_v1"
        assert app.routes[("GET", "/favicon.ico")]().status_code == 204
        assert app.routes[("POST", "/v1/internal/warmup")](
            _FakeRequest("127.0.0.1"), x_apollo_control_token=ctrl_tok
        )["ok"] is True
        assert app.routes[("POST", "/v1/internal/offload")](
            _FakeRequest("127.0.0.1"), x_apollo_control_token=ctrl_tok
        )["ok"] is True
        assert app.routes[("POST", "/v1/internal/idle_policy")](
            _FakeRequest("127.0.0.1"), raw_body=None, x_apollo_control_token=ctrl_tok
        )["ok"] is True
        assert app.routes[("POST", "/v1/internal/shutdown")](
            _FakeRequest("127.0.0.1"), x_apollo_control_token=ctrl_tok
        )["shutting_down"] is True
        assert shutdown_called.wait(timeout=2.0)
    else:
        from fastapi.testclient import TestClient  # type: ignore[import-not-found]

        # 1. OpenAPI schema must generate cleanly and NEVER include query param `request`
        schema = app.openapi()
        for path, methods in schema.get("paths", {}).items():
            for method, op in methods.items():
                for param in op.get("parameters", []):
                    assert not (
                        param.get("in") == "query" and param.get("name") == "request"
                    ), f"Route {method.upper()} {path} erroneously exposes query param 'request'"

        # 2. Real ASGI HTTP calls via TestClient
        client = TestClient(app)
        r_html = client.get("/", headers={"Accept": "text/html"})
        assert r_html.status_code == 200
        assert "text/html" in r_html.headers["content-type"]
        assert "Apollo ACE-Step" in r_html.text

        r_json = client.get("/", headers={"Accept": "application/json"})
        assert r_json.status_code == 200
        assert r_json.json()["schema_version"] == "neural_stem_v1"

        assert client.get("/favicon.ico").status_code == 204
        assert client.get("/openapi.json").status_code == 200

        ctrl_headers = {"X-Apollo-Control-Token": ctrl_tok}
        r_warm = client.post("/v1/internal/warmup", headers=ctrl_headers)
        assert r_warm.status_code == 200 and r_warm.json()["ok"] is True

        r_off = client.post("/v1/internal/offload", headers=ctrl_headers)
        assert r_off.status_code == 200 and r_off.json()["ok"] is True

        r_idle_empty = client.post("/v1/internal/idle_policy", headers=ctrl_headers)
        assert r_idle_empty.status_code == 200 and r_idle_empty.json()["ok"] is True

        r_idle = client.post("/v1/internal/idle_policy", json={"idle_offload_seconds": 600}, headers=ctrl_headers)
        assert r_idle.status_code == 200 and r_idle.json()["idle_offload_seconds"] == 600

        remote_client = TestClient(app, client=("192.168.1.50", 54321))
        assert remote_client.post("/v1/internal/offload", headers=ctrl_headers).status_code == 403

        r_shut = client.post("/v1/internal/shutdown", headers=ctrl_headers)
        assert r_shut.status_code == 200 and r_shut.json()["shutting_down"] is True
        assert shutdown_called.wait(timeout=2.0)


# ---------------------------------------------------------------------------
# G22.4-C1: Process-Tree Termination, Lockfile-Managed Stop & Truthful Status
# ---------------------------------------------------------------------------


def _write_rejecting_child_server_script(script_path: Path) -> None:
    """Write a pure-stdlib mock server that reports its real PID on /health and rejects /v1/internal/shutdown."""
    script_path.write_text(
        '''
import argparse
import http.server
import json
import os

def main():
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, required=True)
    args = p.parse_args()

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *a):
            pass

        def _send(self, code, obj):
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self):
            if self.path == "/health":
                self._send(200, {
                    "schema_version": "neural_stem_v1",
                    "status": "ok",
                    "available": True,
                    "model_id": "ace-step-v1",
                    "license_id": "Apache-2.0",
                    "device": "cuda:0 (Mock GPU)",
                    "state": "loading_weights",
                    "warm": False,
                    "progress": 0.55,
                    "pid": os.getpid(),
                })
                return
            self._send(404, {"error": "not found"})

        def do_POST(self):
            if self.path == "/v1/internal/shutdown":
                # Simulate rejected/stalled shutdown so stop_local must fall back to PID-tree kill
                self._send(403, {"error": "busy_or_bad_token"})
                return
            self._send(404, {"error": "not found"})

    srv = http.server.ThreadingHTTPServer((args.host, args.port), Handler)
    try:
        srv.serve_forever()
    finally:
        srv.server_close()

if __name__ == "__main__":
    main()
'''.lstrip(),
        encoding="utf-8",
    )


def _wait_for_mock_health(port: int, timeout: float = 8.0) -> Dict[str, Any]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        h = LocalStemServerManager._probe_health("127.0.0.1", port, timeout=0.5)
        if h is not None:
            return h
        time.sleep(0.1)
    raise AssertionError(f"Mock server on port {port} did not become healthy within {timeout}s")


def test_g224_c1_stop_local_process_tree_lockfile_and_truthful_port_check(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
) -> None:
    """G22.4-C1: stop_local kills real child PID != launcher_pid, handles lockfile-only stop, and reports busy port."""
    import multimodal_gen.synthesizers.stem_server_manager as mgr_mod

    child_script = tmp_path / "rejecting_child_server.py"
    _write_rejecting_child_server_script(child_script)

    # 1. Windows venv launcher-stub topology: launcher_proc (stub) spawns real child server (different PID).
    #    When /v1/internal/shutdown fails (403), stop_local MUST kill BOTH real child PID and launcher stub.
    port1 = _free_ephemeral_port()
    launcher_script = tmp_path / "venv_stub_launcher.py"
    launcher_script.write_text(
        f"""
import subprocess, sys, time
child = subprocess.Popen(
    [sys.executable, "-u", {str(child_script)!r}, "--host", "127.0.0.1", "--port", "{port1}"],
    stdin=subprocess.DEVNULL,
    stdout=subprocess.DEVNULL,
    stderr=subprocess.DEVNULL,
)
while True:
    time.sleep(0.2)
""".lstrip(),
        encoding="utf-8",
    )
    runtime_dir1 = tmp_path / "_runtime_c1_tree"
    runtime_dir1.mkdir(parents=True, exist_ok=True)
    cfg1 = tmp_path / "stem_provider_c1_tree.json"
    cfg1.write_text(
        json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{port1}"}),
        encoding="utf-8",
    )
    launcher_proc = subprocess.Popen(
        [sys.executable, "-u", str(launcher_script)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    real_child_pid = 0
    try:
        health1 = _wait_for_mock_health(port1)
        real_child_pid = int(health1["pid"])
        assert real_child_pid > 0
        assert real_child_pid != launcher_proc.pid
        assert is_pid_alive(real_child_pid)
        assert is_pid_alive(launcher_proc.pid)

        lock1 = runtime_dir1 / f"stem_server_{port1}.lock"
        lock1.write_text(
            json.dumps(
                {
                    "pid": real_child_pid,
                    "launcher_pid": launcher_proc.pid,
                    "port": port1,
                    "managed_by_pid": os.getpid(),
                    "started_at": time.time(),
                    "control_token": "tok-c1",
                }
            ),
            encoding="utf-8",
        )

        mgr1 = LocalStemServerManager(
            config_path=cfg1,
            runtime_dir=runtime_dir1,
            prefs_path=tmp_path / "prefs_c1_tree.json",
        )
        mgr1._proc = launcher_proc
        mgr1._proc_host = "127.0.0.1"
        mgr1._proc_port = port1
        mgr1._lockfile_path = lock1

        res1 = mgr1.stop_local(force=False)
        assert res1["ok"] is True
        assert res1["stopped"] is True
        assert res1["state"] == "stopped"
        assert not mgr1._is_tcp_port_open("127.0.0.1", port1)
        assert not is_pid_alive(real_child_pid)
        assert not is_pid_alive(launcher_proc.pid)
        assert not lock1.exists()
    finally:
        if real_child_pid > 0 and is_pid_alive(real_child_pid):
            mgr_mod._terminate_pid_tree(real_child_pid)
        if launcher_proc.poll() is None:
            launcher_proc.kill()
            launcher_proc.wait(timeout=3.0)

    # 2. Lockfile-managed server when self._proc is None (e.g., Apollo restarted or launcher stub died).
    #    stop_local(force=False) MUST recognize lockfile ownership, kill the server, and clean up lockfile.
    port2 = _free_ephemeral_port()
    runtime_dir2 = tmp_path / "_runtime_c1_lock"
    runtime_dir2.mkdir(parents=True, exist_ok=True)
    cfg2 = tmp_path / "stem_provider_c1_lock.json"
    cfg2.write_text(
        json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{port2}"}),
        encoding="utf-8",
    )
    orphan_proc = subprocess.Popen(
        [sys.executable, "-u", str(child_script), "--host", "127.0.0.1", "--port", str(port2)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    orphan_pid = 0
    try:
        health2 = _wait_for_mock_health(port2)
        orphan_pid = int(health2["pid"])
        assert orphan_pid > 0
        lock2 = runtime_dir2 / f"stem_server_{port2}.lock"
        lock2.write_text(
            json.dumps(
                {
                    "pid": orphan_pid,
                    "launcher_pid": 999991,  # dead stub PID
                    "port": port2,
                    "managed_by_pid": 999992,  # previous Apollo session PID
                    "started_at": time.time() - 60.0,
                    "control_token": "tok-c1-old",
                }
            ),
            encoding="utf-8",
        )

        mgr2 = LocalStemServerManager(
            config_path=cfg2,
            runtime_dir=runtime_dir2,
            prefs_path=tmp_path / "prefs_c1_lock.json",
        )
        assert mgr2._proc is None

        res2 = mgr2.stop_local(force=False)
        assert res2["ok"] is True
        assert res2["stopped"] is True
        assert res2["state"] == "stopped"
        assert not is_pid_alive(orphan_pid)
        assert not mgr2._is_tcp_port_open("127.0.0.1", port2)
        assert not lock2.exists()
    finally:
        if orphan_pid > 0 and is_pid_alive(orphan_pid):
            mgr_mod._terminate_pid_tree(orphan_pid)
        if orphan_proc.poll() is None:
            orphan_proc.kill()
            orphan_proc.wait(timeout=3.0)

    # 3. Truthful failure status when port remains occupied after stop attempt.
    sticky_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sticky_sock.bind(("127.0.0.1", 0))
    sticky_sock.listen(1)
    port3 = int(sticky_sock.getsockname()[1])
    try:
        runtime_dir3 = tmp_path / "_runtime_c1_busy"
        runtime_dir3.mkdir(parents=True, exist_ok=True)
        cfg3 = tmp_path / "stem_provider_c1_busy.json"
        cfg3.write_text(
            json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{port3}"}),
            encoding="utf-8",
        )
        fake_child_pid = 888881
        fake_stub_pid = 888882
        lock3 = runtime_dir3 / f"stem_server_{port3}.lock"
        lock3.write_text(
            json.dumps(
                {
                    "pid": fake_child_pid,
                    "launcher_pid": fake_stub_pid,
                    "port": port3,
                    "managed_by_pid": os.getpid(),
                    "started_at": time.time(),
                    "control_token": "tok-c1-busy",
                }
            ),
            encoding="utf-8",
        )

        killed_pids: List[int] = []
        monkeypatch.setattr(mgr_mod, "is_pid_alive", lambda pid: int(pid) in (fake_child_pid, fake_stub_pid))
        monkeypatch.setattr(
            mgr_mod,
            "_terminate_pid_tree",
            lambda pid: (killed_pids.append(int(pid)), False)[1],
        )

        mgr3 = LocalStemServerManager(
            config_path=cfg3,
            runtime_dir=runtime_dir3,
            prefs_path=tmp_path / "prefs_c1_busy.json",
        )
        monkeypatch.setattr(
            mgr3,
            "_probe_health",
            lambda h, p, api_key="", timeout=0.8: {
                "schema_version": "neural_stem_v1",
                "status": "ok",
                "available": True,
                "state": "loading_weights",
                "warm": False,
                "pid": fake_child_pid,
            },
        )
        monkeypatch.setattr(
            mgr3,
            "_post_control",
            lambda *a, **kw: (False, None, "simulated timeout"),
        )
        monkeypatch.setattr(
            mgr3,
            "_wait_for_port_release",
            lambda h, p, timeout_seconds=5.0: not mgr3._is_tcp_port_open(h, p),
        )

        res3 = mgr3.stop_local(force=False)
        assert fake_child_pid in killed_pids
        assert fake_stub_pid in killed_pids
        assert res3["stopped"] is False
        assert res3["ok"] is False
        assert f"Port {port3} remained busy after stop attempt." in res3["error"]
    finally:
        sticky_sock.close()


# ---------------------------------------------------------------------------
# G22.4-C2: Accurate Progress Milestones, Non-Blocking Offload & RAM Cleanup
# ---------------------------------------------------------------------------


def test_g224_c2_progress_milestones_nonblocking_offload_and_ram_cleanup(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """G22.4-C2: Verify 0.55 before load_checkpoint / 0.92 after, non-blocking busy offload, and attr cleanup."""
    _install_fake_fastapi(monkeypatch)
    mod = _load_colab_module("apollo_slice12_ace_step_colab_s224c2")

    rt = mod.AceStepRuntime(model_id="ace-step-v1", dtype="float16", isolate_stem="off")
    monkeypatch.setattr(rt, "_check_packages", lambda: None)

    timeline: List[Tuple[str, float, str]] = []
    orig_emit = rt._emit_stage

    def _recording_emit(state: str, progress: float, detail: str) -> None:
        timeline.append(("stage", float(progress), str(detail)))
        orig_emit(state, progress, detail)

    monkeypatch.setattr(rt, "_emit_stage", _recording_emit)

    class _FakeACEStepPipeline:
        def __init__(self, **kwargs: Any) -> None:
            timeline.append(("pipeline_init", float(rt.progress), str(rt.stage_detail)))
            self.ace_step_transformer: Any = None
            self.music_dcae: Any = None
            self.text_encoder: Any = None
            self.text_tokenizer: Any = None
            self.vocoder: Any = None

        def load_checkpoint(self, checkpoint_dir: Optional[str] = None) -> None:
            timeline.append(("load_checkpoint", float(rt.progress), str(rt.stage_detail)))
            self.ace_step_transformer = object()
            self.music_dcae = object()
            self.text_encoder = object()
            self.text_tokenizer = object()
            self.vocoder = object()

    acestep_pkg = types.ModuleType("acestep")
    acestep_pipe_mod = types.ModuleType("acestep.pipeline_ace_step")
    acestep_pipe_mod.ACEStepPipeline = _FakeACEStepPipeline  # type: ignore[attr-defined]
    monkeypatch.setitem(sys.modules, "acestep", acestep_pkg)
    monkeypatch.setitem(sys.modules, "acestep.pipeline_ace_step", acestep_pipe_mod)

    # 1. Verify accurate progress milestones around ACEStepPipeline() and load_checkpoint()
    rt.load()
    assert rt._pipeline is not None
    assert rt.state == "ready"
    assert rt.progress == 1.0

    stage_progresses = [p for kind, p, _ in timeline if kind == "stage"]
    assert stage_progresses == [0.15, 0.35, 0.55, 0.92, 1.0]

    init_idx = next(i for i, item in enumerate(timeline) if item[0] == "pipeline_init")
    ckpt_idx = next(i for i, item in enumerate(timeline) if item[0] == "load_checkpoint")
    p35_idx = next(i for i, item in enumerate(timeline) if item[0] == "stage" and item[1] == 0.35)
    p55_idx = next(i for i, item in enumerate(timeline) if item[0] == "stage" and item[1] == 0.55)
    p92_idx = next(i for i, item in enumerate(timeline) if item[0] == "stage" and item[1] == 0.92)

    assert p35_idx < init_idx
    assert timeline[init_idx][1] == 0.35
    assert p55_idx < ckpt_idx < p92_idx
    assert timeline[ckpt_idx][1] == 0.55
    assert "8.3 GB" in timeline[p55_idx][2]

    # 2. Verify /v1/internal/offload returns busy=True, offloaded=False immediately when _pipeline_lock is held
    ctrl_tok = "c2-ctrl-token"
    app = mod.create_app(rt, expected_api_key="", control_token=ctrl_tok)

    lock_acquired = threading.Event()
    release_lock = threading.Event()

    def _hold_pipeline_lock() -> None:
        with rt._pipeline_lock:
            lock_acquired.set()
            release_lock.wait(timeout=5.0)

    holder_thread = threading.Thread(target=_hold_pipeline_lock, daemon=True)
    holder_thread.start()
    assert lock_acquired.wait(timeout=2.0)
    try:
        t0 = time.monotonic()
        if isinstance(app, _FakeFastAPI):
            busy_resp = app.routes[("POST", "/v1/internal/offload")](
                _FakeRequest("127.0.0.1"),
                x_apollo_control_token=ctrl_tok,
            )
        else:
            from fastapi.testclient import TestClient  # type: ignore[import-not-found]

            client = TestClient(app)
            http_resp = client.post(
                "/v1/internal/offload",
                headers={"X-Apollo-Control-Token": ctrl_tok},
            )
            assert http_resp.status_code == 200
            busy_resp = http_resp.json()
        elapsed = time.monotonic() - t0
        assert elapsed < 1.0, f"Non-blocking /v1/internal/offload stalled for {elapsed:.2f}s"
        assert busy_resp["ok"] is False
        assert busy_resp["offloaded"] is False
        assert busy_resp["busy"] is True
        assert "busy" in str(busy_resp.get("detail", "")).lower()
    finally:
        release_lock.set()
        holder_thread.join(timeout=3.0)

    # 3. Verify offload() breaks heavy pipeline submodule refs and transitions cleanly to offloaded
    pipe_ref = rt._pipeline
    for attr in ("ace_step_transformer", "music_dcae", "text_encoder", "text_tokenizer", "vocoder"):
        assert getattr(pipe_ref, attr) is not None

    assert rt.offload(reason="manual", blocking=False) is True
    assert rt._pipeline is None
    for attr in ("ace_step_transformer", "music_dcae", "text_encoder", "text_tokenizer", "vocoder"):
        assert getattr(pipe_ref, attr) is None, f"Expected {attr} to be cleared on offload()"

    health_after = rt.health_dict()
    assert health_after["available"] is True
    assert health_after["warm"] is False
    assert health_after["state"] == "offloaded"
    assert health_after["vram_mb"] == 0.0

    # 4. Verify uvicorn shutdown callback sets should_exit=True and triggers bounded hard-exit timer
    class _FakeUvicornServer:
        should_exit = False

    fake_srv = _FakeUvicornServer()
    holder: Dict[str, Any] = {"server": fake_srv}
    exit_codes: List[int] = []
    exit_event = threading.Event()
    shutdown_cb = mod._make_uvicorn_shutdown_callback(
        rt,
        holder,
        force_exit_seconds=0.05,
        exit_fn=lambda code: (exit_codes.append(int(code)), exit_event.set()),
    )
    shutdown_cb()
    assert fake_srv.should_exit is True
    assert exit_event.wait(timeout=1.0)
    assert exit_codes == [0]




