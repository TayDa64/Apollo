"""Slice 12 — ``neural_stem_v1`` contract, bar-aligned conditioning slicer,
``NeuralStemProvider`` adapters, and Colab ACE-Step server script tests.
"""

from __future__ import annotations

import ast
import base64
import http.server
import importlib.util
import io
import json
import math
import struct
import subprocess
import sys
import threading
import wave
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import pytest
from pydantic import ValidationError

from apollo_colab_kit.schemas import (
    NEURAL_STEM_CONTRACT_VERSION,
    STEM_BACKENDS,
    STEM_ROLES,
    NeuralStemContractV1,
    NeuralStemProbeV1,
    NeuralStemRequestV1,
    NeuralStemResponseV1,
    export_neural_stem_json_schema,
    validate_neural_stem_probe,
    validate_neural_stem_request,
    validate_neural_stem_response,
)
from multimodal_gen.synthesizers.neural_stem import (
    DEFAULT_PEAK_CEILING_LINEAR,
    NeuralStemProvider,
    StemProviderConfig,
    extract_conditioning_bed_wav,
    load_stem_provider_config,
    save_stem_provider_config,
    validate_and_normalize_wav_bytes,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
SCHEMA_PATH = REPO_ROOT / "docs" / "muse-specs" / "schemas" / "neural_stem.v1.schema.json"
COLAB_SCRIPT_PATH = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"


# ---------------------------------------------------------------------------
# Pure-stdlib WAV synthesis helpers for tests
# ---------------------------------------------------------------------------


def _make_sine_wav_bytes(
    *,
    duration_sec: float = 1.0,
    sample_rate: int = 44100,
    channels: int = 1,
    freq_hz: float = 440.0,
    amplitude: float = 0.5,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples: List[int] = []
    for i in range(nframes):
        val = int(round(amplitude * 32767.0 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate)))
        val = max(-32767, min(32767, val))
        for _ in range(channels):
            samples.append(val)
    pcm = struct.pack(f"<{len(samples)}h", *samples)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


def _wav_stats(wav_path: Path) -> Tuple[int, int, int, float]:
    """Return ``(sample_rate, channels, nframes, peak_linear)`` for a 16-bit WAV file."""
    with wave.open(str(wav_path), "rb") as wf:
        sr = wf.getframerate()
        ch = wf.getnchannels()
        nf = wf.getnframes()
        raw = wf.readframes(nf)
    count = len(raw) // 2
    samples = struct.unpack(f"<{count}h", raw) if count else ()
    peak = max((abs(s) for s in samples), default=0) / 32768.0
    return sr, ch, nf, peak


# ---------------------------------------------------------------------------
# 1. Schema Contract, Bool Rejection, Draft-07 Alignment & Zero Heavy Deps
# ---------------------------------------------------------------------------


def test_neural_stem_request_and_response_validation() -> None:
    req = validate_neural_stem_request(
        {
            "request_id": "req-001",
            "role": "strings",
            "prompt": "warm acoustic string swell in C minor",
            "genre": "neo_soul",
            "bpm": 96.0,
            "key": "C",
            "mode": "minor",
            "start_bar": 5,
            "duration_bars": 4,
        }
    )
    assert req.schema_version == NEURAL_STEM_CONTRACT_VERSION
    assert req.role == "strings"
    # Auto-derived duration_seconds = 4 bars * 4 beats * 60 / 96 = 10.0 s
    assert req.duration_seconds == pytest.approx(10.0, abs=1e-4)

    # Frozen immutability
    with pytest.raises(ValidationError):
        req.bpm = 120.0  # type: ignore[misc]

    # Extra fields forbidden
    with pytest.raises(ValidationError):
        validate_neural_stem_request(
            {
                "role": "lead",
                "prompt": "soulful lead",
                "unexpected_extra": 123,
            }
        )

    # Invalid role rejected
    with pytest.raises(ValidationError):
        validate_neural_stem_request({"role": "banjo_orchestra", "prompt": "twang"})

    # Response with status="ok" must include audio_path
    with pytest.raises(ValidationError):
        validate_neural_stem_response({"status": "ok", "role": "strings"})

    ok_resp = validate_neural_stem_response(
        {
            "status": "ok",
            "role": "strings",
            "audio_path": "/tmp/strings.wav",
            "sample_rate": 44100,
            "duration_seconds": 10.0,
            "bpm": 96.0,
            "start_bar": 5,
            "backend": "local_gpu_http",
            "model_id": "ace-step-v1",
            "license_id": "Apache-2.0",
            "latency_ms": 420.5,
        }
    )
    assert ok_resp.status == "ok"
    assert ok_resp.audio_path == "/tmp/strings.wav"

    unavail_resp = validate_neural_stem_response(
        {
            "status": "unavailable",
            "role": "strings",
            "backend": "disabled",
            "error_message": "Disabled",
        }
    )
    assert unavail_resp.status == "unavailable"

    probe = validate_neural_stem_probe(
        {
            "available": True,
            "backend": "colab_tunnel",
            "endpoint_url": "https://example.trycloudflare.com",
            "model_id": "ace-step-v1",
            "license_id": "Apache-2.0",
            "device": "cuda:0 (L4)",
            "api_key_set": True,
            "reason": "Connected",
        }
    )
    assert probe.available is True
    assert probe.backend == "colab_tunnel"


@pytest.mark.parametrize(
    "bad_field,bad_value",
    [
        ("bpm", True),
        ("bpm", float("nan")),
        ("start_bar", True),
        ("start_bar", 1.5),
        ("duration_bars", False),
        ("duration_seconds", True),
        ("duration_seconds", 0.0),
        ("conditioning_mix_level", True),
        ("seed", True),
        ("sample_rate", False),
        ("guidance_scale", True),
    ],
)
def test_neural_stem_request_rejects_bool_and_invalid_numbers(
    bad_field: str,
    bad_value: Any,
) -> None:
    payload: Dict[str, Any] = {
        "role": "lead",
        "prompt": "expressive lead solo",
        "bpm": 100.0,
        "duration_bars": 4,
        "duration_seconds": 9.6,
    }
    payload[bad_field] = bad_value
    with pytest.raises(ValidationError):
        validate_neural_stem_request(payload)


def test_neural_stem_response_rejects_bool_numbers() -> None:
    for field_name in ("sample_rate", "duration_seconds", "bpm", "start_bar", "latency_ms"):
        payload: Dict[str, Any] = {
            "status": "unavailable",
            "role": "pad",
            field_name: True,
        }
        with pytest.raises(ValidationError):
            validate_neural_stem_response(payload)


def test_draft07_json_schema_alignment() -> None:
    assert SCHEMA_PATH.is_file(), f"Missing schema file: {SCHEMA_PATH}"
    disk_schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
    exported_schema = export_neural_stem_json_schema()

    assert disk_schema["$schema"] == "http://json-schema.org/draft-07/schema#"
    assert disk_schema == exported_schema

    defs = disk_schema["definitions"]
    assert set(defs.keys()) == {"NeuralStemRequestV1", "NeuralStemResponseV1", "NeuralStemProbeV1"}
    assert set(defs["NeuralStemRequestV1"]["properties"]["role"]["enum"]) == set(STEM_ROLES)
    assert set(defs["NeuralStemProbeV1"]["properties"]["backend"]["enum"]) == set(STEM_BACKENDS)

    envelope = NeuralStemContractV1(
        request=NeuralStemRequestV1(role="strings", prompt="lush cinematic strings", bpm=90.0),
        response=NeuralStemResponseV1(
            status="ok",
            role="strings",
            audio_path="/tmp/strings.wav",
            bpm=90.0,
            duration_seconds=21.3333,
            backend="local_gpu_http",
        ),
        probe=NeuralStemProbeV1(available=True, backend="local_gpu_http", model_id="ace-step-v1"),
    )
    envelope_dict = envelope.model_dump(mode="json")

    try:
        import jsonschema  # type: ignore[import-not-found]
    except ImportError:
        jsonschema = None

    if jsonschema is not None:
        jsonschema.Draft7Validator.check_schema(disk_schema)
        jsonschema.Draft7Validator(disk_schema).validate(envelope_dict)


def test_zero_heavy_deps_for_schema_and_provider_imports() -> None:
    forbidden = ("multimodal_gen", "torch", "librosa", "numpy", "scipy", "soundfile", "pygame", "numba")
    provider_file = str(REPO_ROOT / "multimodal_gen" / "synthesizers" / "neural_stem.py")
    code = (
        "import importlib.util, sys\n"
        "import apollo_colab_kit.schemas\n"
        "import apollo_colab_kit.schemas.neural_stem\n"
        f"spec = importlib.util.spec_from_file_location('neural_stem_isolated', {provider_file!r})\n"
        "assert spec is not None and spec.loader is not None\n"
        "mod = importlib.util.module_from_spec(spec)\n"
        "sys.modules['neural_stem_isolated'] = mod\n"
        "spec.loader.exec_module(mod)\n"
        f"forbidden = {forbidden!r}\n"
        "loaded = [m for m in forbidden if any(k == m or k.startswith(m + '.') for k in sys.modules)]\n"
        "assert not loaded, f'Heavy/MUSE modules loaded: {loaded}'\n"
        "print('SLICE12_ZERO_HEAVY_OK')\n"
    )
    proc = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=False)
    assert proc.returncode == 0, f"stderr={proc.stderr}\nstdout={proc.stdout}"
    assert "SLICE12_ZERO_HEAVY_OK" in proc.stdout


# ---------------------------------------------------------------------------
# 2. Bar-Aligned Conditioning WAV Slicer & Peak-Safe WAV Normalization
# ---------------------------------------------------------------------------


def test_extract_conditioning_bed_wav_exact_bar_window_and_padding(tmp_path: Path) -> None:
    # 8 bars at 120 BPM (4/4): 1 bar = 2.0 s -> total 16.0 s
    bpm = 120.0
    sr = 22050
    src_wav = tmp_path / "full_mix.wav"
    src_wav.write_bytes(_make_sine_wav_bytes(duration_sec=16.0, sample_rate=sr, channels=2, amplitude=0.4))

    # Slice bars 3..6 (start_bar=3, duration_bars=4 -> 8.0 seconds exact)
    sliced = tmp_path / "cond_bars_3_6.wav"
    out = extract_conditioning_bed_wav(src_wav, start_bar=3, duration_bars=4, bpm=bpm, output_wav_path=sliced)
    assert out == sliced
    assert sliced.is_file()
    out_sr, out_ch, out_frames, out_peak = _wav_stats(sliced)
    assert out_sr == sr
    assert out_ch == 2
    assert out_frames == int(round(8.0 * sr))
    assert out_peak > 0.35

    # Slice extending past source EOF (start_bar=7, duration_bars=4 -> 2 bars audio + 2 bars silence = 8.0 s)
    padded = tmp_path / "cond_padded.wav"
    out_pad = extract_conditioning_bed_wav(src_wav, start_bar=7, duration_bars=4, bpm=bpm, output_wav_path=padded)
    assert out_pad == padded
    _, _, pad_frames, _ = _wav_stats(padded)
    assert pad_frames == int(round(8.0 * sr))
    # Verify tail half is silence
    with wave.open(str(padded), "rb") as wf:
        wf.setpos(int(round(4.5 * sr)))
        tail = wf.readframes(int(round(1.0 * sr)))
    assert all(b == 0 for b in tail)

    # Start beyond EOF -> pure silence of exact requested duration
    beyond = tmp_path / "cond_beyond.wav"
    out_beyond = extract_conditioning_bed_wav(src_wav, start_bar=20, duration_bars=2, bpm=bpm, output_wav_path=beyond)
    assert out_beyond == beyond
    _, _, beyond_frames, beyond_peak = _wav_stats(beyond)
    assert beyond_frames == int(round(4.0 * sr))
    assert beyond_peak == 0.0

    # Missing source returns None cleanly
    assert extract_conditioning_bed_wav(tmp_path / "does_not_exist.wav", 1, 4, bpm, tmp_path / "x.wav") is None


def test_validate_and_normalize_wav_bytes_peak_safety(tmp_path: Path) -> None:
    # Reject invalid header
    with pytest.raises(ValueError, match="RIFF/WAVE"):
        validate_and_normalize_wav_bytes(b"NOT_A_WAV_FILE_AT_ALL" * 4, tmp_path / "bad.wav")

    # Quiet WAV stays unchanged
    quiet_bytes = _make_sine_wav_bytes(duration_sec=0.5, sample_rate=44100, amplitude=0.45)
    quiet_path, sr_q, dur_q = validate_and_normalize_wav_bytes(quiet_bytes, tmp_path / "quiet.wav")
    assert sr_q == 44100
    assert dur_q == pytest.approx(0.5, abs=1e-3)
    _, _, _, peak_q = _wav_stats(quiet_path)
    assert peak_q == pytest.approx(0.45, abs=0.01)

    # Hot WAV (> -1.0 dBFS / 0.891) gets peak-normalized cleanly
    hot_bytes = _make_sine_wav_bytes(duration_sec=0.5, sample_rate=44100, amplitude=0.995)
    hot_path, sr_h, dur_h = validate_and_normalize_wav_bytes(hot_bytes, tmp_path / "hot.wav")
    assert sr_h == 44100
    assert dur_h == pytest.approx(0.5, abs=1e-3)
    _, _, _, peak_h = _wav_stats(hot_path)
    assert peak_h <= DEFAULT_PEAK_CEILING_LINEAR + 0.002
    assert peak_h >= DEFAULT_PEAK_CEILING_LINEAR - 0.02


# ---------------------------------------------------------------------------
# 3. Config Persistence, Redaction & Env Overrides
# ---------------------------------------------------------------------------


def test_save_and_load_stem_provider_config_and_env_overrides(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    cfg_path = tmp_path / "stem_provider.json"
    secret = "sk-apollo-super-secret-key-999"

    cfg = StemProviderConfig(
        backend="byok_cloud_api",
        endpoint_url="https://audio.example.com",
        api_key=secret,
        model_id="cloud-stem-v2",
        license_id="BYOK",
    )
    assert secret not in repr(cfg)
    redacted = cfg.to_redacted_dict()
    assert redacted["api_key_set"] is True
    assert "api_key" not in redacted
    assert secret not in json.dumps(redacted)

    saved = save_stem_provider_config(cfg, cfg_path)
    assert saved == cfg_path

    # Clear env vars to test pure disk reload
    for var in ("APOLLO_STEM_BACKEND", "APOLLO_STEM_ENDPOINT", "APOLLO_STEM_API_KEY", "APOLLO_STEM_MODEL"):
        monkeypatch.delenv(var, raising=False)

    reloaded = load_stem_provider_config(cfg_path)
    assert reloaded.backend == "byok_cloud_api"
    assert reloaded.endpoint_url == "https://audio.example.com"
    assert reloaded.api_key == secret
    assert reloaded.model_id == "cloud-stem-v2"

    # Env overrides take precedence
    monkeypatch.setenv("APOLLO_STEM_BACKEND", "colab_tunnel")
    monkeypatch.setenv("APOLLO_STEM_ENDPOINT", "https://override.trycloudflare.com")
    monkeypatch.setenv("APOLLO_STEM_MODEL", "ace-step-v1-turbo")
    overridden = load_stem_provider_config(cfg_path)
    assert overridden.backend == "colab_tunnel"
    assert overridden.endpoint_url == "https://override.trycloudflare.com"
    assert overridden.model_id == "ace-step-v1-turbo"


# ---------------------------------------------------------------------------
# 4. NeuralStemProvider: Disabled, Callback, HTTP (Local/Colab) & BYOK Cloud
# ---------------------------------------------------------------------------


def test_disabled_provider_truthfulness(tmp_path: Path) -> None:
    provider = NeuralStemProvider(StemProviderConfig(backend="disabled"))
    probe = provider.probe()
    assert probe.available is False
    assert probe.backend == "disabled"
    assert "disabled" in probe.reason.lower()

    resp = provider.generate_stem(
        {"role": "strings", "prompt": "lush cello swell", "bpm": 92.0, "duration_bars": 4},
        output_dir=tmp_path,
    )
    assert resp.status == "unavailable"
    assert resp.audio_path == ""
    assert list(tmp_path.glob("*.wav")) == []


def test_callback_provider_e2e_and_peak_normalization(tmp_path: Path) -> None:
    seen_requests: List[NeuralStemRequestV1] = []

    def _callback(req: NeuralStemRequestV1) -> bytes:
        seen_requests.append(req)
        # Return deliberately loud 0.99 WAV to verify peak safety normalization
        return _make_sine_wav_bytes(duration_sec=1.0, sample_rate=44100, amplitude=0.99)

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="callback-ace-test", license_id="Apache-2.0"),
        callback=_callback,
    )
    probe = provider.probe()
    assert probe.available is True
    assert probe.backend == "callback"

    resp = provider.generate_stem(
        {
            "request_id": "cb-1",
            "role": "solo",
            "prompt": "expressive electric guitar solo",
            "genre": "neo_soul",
            "bpm": 96.0,
            "start_bar": 9,
            "duration_bars": 4,
        },
        output_dir=tmp_path,
    )
    assert resp.status == "ok"
    assert resp.backend == "callback"
    assert resp.model_id == "callback-ace-test"
    assert resp.license_id == "Apache-2.0"
    assert len(seen_requests) == 1
    out_path = Path(resp.audio_path)
    assert out_path.is_file()
    sr, _, _, peak = _wav_stats(out_path)
    assert sr == 44100
    assert peak <= DEFAULT_PEAK_CEILING_LINEAR + 0.002


class _MockStemServerState:
    def __init__(self, required_bearer: str = "", return_url: bool = False) -> None:
        self.required_bearer = required_bearer
        self.return_url = return_url
        self.health_headers: List[Dict[str, str]] = []
        self.generate_headers: List[Dict[str, str]] = []
        self.generate_payloads: List[Dict[str, Any]] = []
        self.wav_bytes: bytes = _make_sine_wav_bytes(duration_sec=1.5, sample_rate=44100, amplitude=0.96)


def _start_mock_stem_server(
    state: _MockStemServerState,
) -> Tuple[http.server.ThreadingHTTPServer, str]:
    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
            return

        def _check_auth(self) -> bool:
            if not state.required_bearer:
                return True
            auth = self.headers.get("Authorization", "")
            return auth == f"Bearer {state.required_bearer}"

        def _send_json(self, code: int, obj: Dict[str, Any]) -> None:
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self) -> None:  # noqa: N802
            if self.path == "/health":
                state.health_headers.append(dict(self.headers.items()))
                if not self._check_auth():
                    self._send_json(401, {"status": "error", "reason": "Unauthorized"})
                    return
                self._send_json(
                    200,
                    {
                        "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                        "status": "ok",
                        "available": True,
                        "model_id": "ace-step-v1-3.5b",
                        "license_id": "Apache-2.0",
                        "device": "cuda:0 (Mock L4)",
                        "reason": "Mock ACE-Step ready",
                    },
                )
                return
            if self.path == "/artifacts/generated.wav":
                if not self._check_auth():
                    self._send_json(401, {"status": "error"})
                    return
                self.send_response(200)
                self.send_header("Content-Type", "audio/wav")
                self.send_header("Content-Length", str(len(state.wav_bytes)))
                self.end_headers()
                self.wfile.write(state.wav_bytes)
                return
            self._send_json(404, {"error": "not found"})

        def do_POST(self) -> None:  # noqa: N802
            if self.path != "/v1/stems/generate":
                self._send_json(404, {"error": "not found"})
                return
            state.generate_headers.append(dict(self.headers.items()))
            if not self._check_auth():
                self._send_json(401, {"status": "error", "error_message": "Unauthorized"})
                return
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length)
            body = json.loads(raw.decode("utf-8"))
            state.generate_payloads.append(body)

            if state.return_url:
                port = server.server_port
                self._send_json(
                    200,
                    {
                        "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                        "request_id": body.get("request_id", ""),
                        "status": "ok",
                        "role": body["role"],
                        "audio_url": f"http://127.0.0.1:{port}/artifacts/generated.wav",
                        "model_id": "ace-step-v1-3.5b",
                        "license_id": "Apache-2.0",
                    },
                )
            else:
                self._send_json(
                    200,
                    {
                        "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                        "request_id": body.get("request_id", ""),
                        "status": "ok",
                        "role": body["role"],
                        "audio_wav_base64": base64.b64encode(state.wav_bytes).decode("ascii"),
                        "model_id": "ace-step-v1-3.5b",
                        "license_id": "Apache-2.0",
                    },
                )

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    host, port = server.server_address[:2]
    return server, f"http://{host}:{port}"


@pytest.mark.parametrize("backend", ["local_gpu_http", "colab_tunnel"])
def test_http_adapters_probe_and_generate_with_conditioning_wav(
    backend: Any,
    tmp_path: Path,
) -> None:
    state = _MockStemServerState()
    server, base_url = _start_mock_stem_server(state)
    try:
        # Prepare a real conditioning WAV on disk
        cond_wav = tmp_path / "bed_slice.wav"
        cond_bytes = _make_sine_wav_bytes(duration_sec=0.5, sample_rate=22050, amplitude=0.3)
        cond_wav.write_bytes(cond_bytes)

        provider = NeuralStemProvider(
            StemProviderConfig(
                backend=backend,
                endpoint_url=base_url,
                model_id="ace-step-v1",
                license_id="Apache-2.0",
            )
        )

        probe = provider.probe()
        assert probe.available is True
        assert probe.backend == backend
        assert probe.model_id == "ace-step-v1-3.5b"
        assert probe.license_id == "Apache-2.0"
        assert "Mock L4" in probe.device

        resp = provider.generate_stem(
            {
                "request_id": f"http-{backend}",
                "role": "strings",
                "prompt": "soulful warm orchestral string swell",
                "genre": "neo_soul",
                "bpm": 96.0,
                "key": "C",
                "mode": "minor",
                "start_bar": 5,
                "duration_bars": 4,
                "conditioning_audio_path": str(cond_wav),
            },
            output_dir=tmp_path / "out",
        )
        assert resp.status == "ok"
        assert resp.backend == backend
        assert resp.model_id == "ace-step-v1-3.5b"
        assert resp.sample_rate == 44100
        assert resp.duration_seconds == pytest.approx(1.5, abs=1e-3)

        # Verify server received base64 conditioning WAV
        assert len(state.generate_payloads) == 1
        sent = state.generate_payloads[0]
        assert sent["schema_version"] == NEURAL_STEM_CONTRACT_VERSION
        assert base64.b64decode(sent["conditioning_audio_base64"]) == cond_bytes

        # Verify saved WAV exists and was peak-normalized from 0.96 -> <= 0.891
        saved = Path(resp.audio_path)
        assert saved.is_file()
        _, _, _, peak = _wav_stats(saved)
        assert peak <= DEFAULT_PEAK_CEILING_LINEAR + 0.002
    finally:
        server.shutdown()
        server.server_close()


def test_byok_cloud_api_bearer_auth_and_audio_url_download(tmp_path: Path) -> None:
    secret_token = "byok-live-token-xyz123"
    state = _MockStemServerState(required_bearer=secret_token, return_url=True)
    server, base_url = _start_mock_stem_server(state)
    try:
        # Missing API key -> truthful unavailable
        no_key_provider = NeuralStemProvider(
            StemProviderConfig(backend="byok_cloud_api", endpoint_url=base_url, api_key="")
        )
        assert no_key_provider.probe().available is False
        assert no_key_provider.generate_stem(
            {"role": "brass", "prompt": "warm horn section stabs"},
            output_dir=tmp_path / "no_key",
        ).status == "unavailable"

        # Valid Bearer API key -> probe + generate via audio_url succeed
        byok_provider = NeuralStemProvider(
            StemProviderConfig(
                backend="byok_cloud_api",
                endpoint_url=base_url,
                api_key=secret_token,
                model_id="byok-brass-pro",
            )
        )
        probe = byok_provider.probe()
        assert probe.available is True
        assert probe.api_key_set is True
        assert state.health_headers[-1].get("Authorization") == f"Bearer {secret_token}"

        resp = byok_provider.generate_stem(
            {"request_id": "byok-1", "role": "brass", "prompt": "punchy warm jazz horns", "bpm": 105.0},
            output_dir=tmp_path / "byok_out",
        )
        assert resp.status == "ok"
        assert resp.backend == "byok_cloud_api"
        assert state.generate_headers[-1].get("Authorization") == f"Bearer {secret_token}"
        assert Path(resp.audio_path).is_file()

        # Wrong Bearer key -> truthful failure without leaking secret
        wrong_secret = "wrong-secret-never-leak"
        bad_provider = NeuralStemProvider(
            StemProviderConfig(backend="byok_cloud_api", endpoint_url=base_url, api_key=wrong_secret)
        )
        bad_probe = bad_provider.probe()
        assert bad_probe.available is False
        assert wrong_secret not in bad_probe.reason
        bad_resp = bad_provider.generate_stem(
            {"role": "brass", "prompt": "horns"},
            output_dir=tmp_path / "bad_out",
        )
        assert bad_resp.status == "error"
        assert wrong_secret not in bad_resp.error_message
    finally:
        server.shutdown()
        server.server_close()


def test_unreachable_http_endpoint_reports_truthful_unavailable(tmp_path: Path) -> None:
    # Bind & immediately close a local port so connection is reliably refused
    sock_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), http.server.BaseHTTPRequestHandler)
    dead_port = sock_server.server_port
    sock_server.server_close()

    provider = NeuralStemProvider(
        StemProviderConfig(
            backend="local_gpu_http",
            endpoint_url=f"http://127.0.0.1:{dead_port}",
            probe_timeout_seconds=1.0,
            timeout_seconds=1.0,
        )
    )
    probe = provider.probe()
    assert probe.available is False
    assert "unreachable" in probe.reason.lower()

    resp = provider.generate_stem(
        {"role": "pad", "prompt": "dreamy ambient pad"},
        output_dir=tmp_path / "unreachable",
    )
    assert resp.status == "unavailable"
    assert resp.audio_path == ""


# ---------------------------------------------------------------------------
# 5. Colab / Local GPU ACE-Step Server Script Sanity Check
# ---------------------------------------------------------------------------


def test_colab_ace_step_script_syntax_and_helpers() -> None:
    assert COLAB_SCRIPT_PATH.is_file()
    source = COLAB_SCRIPT_PATH.read_text(encoding="utf-8")
    ast.parse(source)

    spec = importlib.util.spec_from_file_location("apollo_slice12_ace_step_colab", COLAB_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)

    caption = mod.build_ace_step_caption(
        {
            "role": "strings",
            "prompt": "soaring warm legato cello and violin swell",
            "genre": "neo_soul",
            "bpm": 96.0,
            "key": "C",
            "mode": "minor",
        }
    )
    assert "strings" in caption
    assert "96.0 BPM" in caption
    assert "C minor" in caption

    args = mod.parse_args(["--port", "8790", "--host", "127.0.0.1"])
    assert args.port == 8790
    assert args.host == "127.0.0.1"

    runtime = mod.AceStepRuntime(model_id="ace-step-v1")
    health = runtime.health_dict()
    assert health["schema_version"] == NEURAL_STEM_CONTRACT_VERSION
    assert health["license_id"] == "Apache-2.0"
    assert isinstance(health["available"], bool)
