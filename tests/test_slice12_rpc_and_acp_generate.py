"""Slice 12 — JSON-RPC ``stems/*`` Endpoints & ACP ``Generate`` Provider Routing Tests.

Verifies:
1. JSON-RPC ``stems/probe``, ``stems/configure`` (persisting & redacting ``api_key``,
   preserving key when omitted, clearing when ``clear_api_key=True``), and
   ``stems/generate`` (validating ``NeuralStemRequestV1``, bar-aligned conditioning WAV
   slicing, and callback-adapter WAV creation on disk).
2. OSC ``/generate`` forwarding ``planner_provider`` and ``planner_provider_label``
   from top-level or ``options`` cleanly into ``GenerationRequest.options``.
3. ``plan_score_with_provider`` Frontier one-shot authoring (including provider alias
   resolution, timeout safety, and clean ``None`` fallback when offline).
4. ``GenerationWorker`` Frontier provider routing & truthful progress:
   - Emits ``"Planning score with Antigravity CLI (ACP)..."`` (NEVER ``"Apollo Gemma 4"``!)
   - Binds Frontier-authored ``score_plan`` + ``custom_motifs`` + ``synth_macros`` and
     skips local Gemma 4 planning
   - Emits truthful fallback progress ``"Frontier provider unavailable; falling back to Apollo Local..."``
     when Frontier is unavailable
   - Reports ``"Planning score with Apollo Local..."`` cleanly when running locally without
     a loaded GGUF / remote HTTP Gemma 4 backend.
"""

from __future__ import annotations

import base64
import io
import json
import math
import struct
import time
import wave
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import pytest

from multimodal_gen.agent_bridge import (
    AgentBridgeRegistry,
    plan_score_with_provider,
)
from multimodal_gen.agent_runtime.contracts import (
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    StreamCallback,
)
from multimodal_gen.score_plan_binder import get_active_custom_motifs
from multimodal_gen.server.config import SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.jsonrpc_server import (
    JSONRPC_INVALID_PARAMS,
    MusicGenJSONRPCServer,
)
from multimodal_gen.server.neural_planner import ApolloNeuralPlanner, NeuralPlannerConfig
from multimodal_gen.server.osc_server import MusicGenOSCServer
from multimodal_gen.server.worker import (
    GenerationRequest,
    GenerationResult,
    GenerationWorker,
)
from multimodal_gen.synthesizers.neural_stem import (
    NeuralStemProvider,
    StemProviderConfig,
    load_stem_provider_config,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _make_sine_wav_bytes(
    duration_sec: float = 1.0,
    sample_rate: int = 44100,
    freq_hz: float = 440.0,
    amplitude: float = 0.5,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples = [
        int(round(amplitude * 32767.0 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate)))
        for i in range(nframes)
    ]
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(struct.pack(f"<{nframes}h", *samples))
    return buf.getvalue()


def _sample_score_plan() -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "silky west coast g-funk beat at 92 bpm in G minor",
        "bpm": 92.0,
        "key": "G",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "duration_bars": 8,
        "sections": [
            {"name": "Verse 1", "type": "verse", "bars": 4, "energy": 0.62, "tension": 0.45},
            {"name": "Chorus 1", "type": "chorus", "bars": 4, "energy": 0.88, "tension": 0.84},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Gm7"},
            {"bar": 3, "chord": "Cm7"},
            {"bar": 5, "chord": "EbMaj7"},
            {"bar": 7, "chord": "D7"},
        ],
        "tension_curve": [0.42, 0.46, 0.50, 0.54, 0.82, 0.86, 0.88, 0.90],
        "tracks": [
            {"role": "drums", "instrument": "drum_kit"},
            {"role": "bass", "instrument": "moog_bass"},
            {"role": "keys", "instrument": "rhodes"},
            {"role": "lead", "instrument": "whine_lead"},
        ],
    }


def _sample_custom_motifs() -> Dict[str, Any]:
    return {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "source": "ai",
                "rationale": "Frontier ACP West Coast gliding hook",
                "events": [
                    {"beat": 0.0, "duration": 1.0, "velocity": 96, "scale_degree": 0, "articulation": "glide"},
                    {"beat": 1.5, "duration": 0.5, "velocity": 90, "scale_degree": 2, "articulation": "legato"},
                    {"beat": 2.0, "duration": 1.0, "velocity": 100, "scale_degree": 4, "articulation": "glide"},
                ],
            }
        ],
    }


def _sample_synth_macros() -> Dict[str, Any]:
    return {
        "schema_version": "synth_macros_v1",
        "tracks": [
            {
                "track_ref": {"index": 3, "role": "lead", "name": "Whine Lead"},
                "preset": "analog:gfunk_whine_lead",
                "macros": {"tone": 0.48, "glide": 0.72, "space": 0.35},
                "source": "ai",
                "confidence": 0.9,
                "rationale": "Frontier ACP smooth portamento lead",
            }
        ],
    }


class _CapturingWorker:
    """Minimal worker stub for verifying OSC ``/generate`` request forwarding."""

    def __init__(self) -> None:
        self.submitted: List[GenerationRequest] = []

    def is_busy(self) -> bool:
        return False

    def submit(self, request: GenerationRequest) -> str:
        self.submitted.append(request)
        return "task_capture_01"

    def shutdown(self, wait: bool = True, timeout: float = 10.0) -> None:
        return None


class _MockFrontierAdapter(AgentProviderAdapter):
    """In-process Frontier ACP adapter for testing ``plan_score_with_provider``."""

    driver_kind = "acp_stdio"
    auth_mode = "subscription_acp"
    transport = "acp_stdio"

    def __init__(
        self,
        provider_id: str = "antigravity_cli",
        display_name: str = "Antigravity CLI (ACP)",
        *,
        available: bool = True,
        auth_state: str = "ready",
        delay_sec: float = 0.0,
        emit_plan: bool = True,
    ) -> None:
        self.provider_id = provider_id
        self.display_name = display_name
        self.acp_host_id = provider_id
        self.command = "agy acp"
        self._available = available
        self._auth_state = auth_state
        self._delay_sec = delay_sec
        self._emit_plan = emit_plan
        self.calls: List[AgentTurnRequest] = []

    def is_available(self) -> bool:
        return self._available

    def auth_status(self) -> str:
        return self._auth_state

    def status_detail(self) -> str:
        return "Ready" if self._available else "Offline"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        return self.run_turn_stream(request, on_chunk=None, context_bundle=None)

    def run_turn_stream(
        self,
        request: AgentTurnRequest,
        on_chunk: Optional[StreamCallback] = None,
        context_bundle: Optional[Dict[str, Any]] = None,
    ) -> AgentTurnResponse:
        self.calls.append(request)
        if self._delay_sec > 0.0:
            time.sleep(self._delay_sec)
        if not self._emit_plan:
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                actual_provider_id="apollo_local",
                fallback_used=True,
                fallback_reason="offline",
                reply_text="Offline fallback",
                status="error",
            )
        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id=self.provider_id,
            actual_model_id="antigravity-frontier-v1",
            fallback_used=False,
            reply_text="Authored West Coast G-Funk ScorePlanV1 with custom lead motif and synth macros.",
            daw_actions=[
                {
                    "tool_name": "author_score_plan",
                    "params": {
                        "score_plan": _sample_score_plan(),
                        "custom_motifs": _sample_custom_motifs(),
                        "synth_macros": _sample_synth_macros(),
                    },
                }
            ],
            status="ok",
        )


# ---------------------------------------------------------------------------
# 1. JSON-RPC `stems/probe`, `stems/configure`, `stems/generate`
# ---------------------------------------------------------------------------


def test_jsonrpc_stems_probe_disabled_and_callback(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    for env_key in ("APOLLO_STEM_BACKEND", "APOLLO_STEM_ENDPOINT", "APOLLO_STEM_API_KEY", "APOLLO_STEM_MODEL"):
        monkeypatch.delenv(env_key, raising=False)

    cfg_path = tmp_path / "stem_provider.json"
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path)),
        stem_config_path=cfg_path,
    )

    resp = srv.dispatch("stems/probe", {}, req_id=1)
    assert "result" in resp
    res = resp["result"]
    assert res["ok"] is True
    assert res["available"] is False
    assert res["backend"] == "disabled"
    assert res["schema_version"] == "neural_stem_v1"

    cb_provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-test", license_id="Apache-2.0"),
        callback=lambda _req: _make_sine_wav_bytes(0.5),
    )
    srv_cb = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path)),
        neural_stem_provider=cb_provider,
    )
    resp_cb = srv_cb.dispatch("stems/probe", {}, req_id=2)
    res_cb = resp_cb["result"]
    assert res_cb["ok"] is True
    assert res_cb["available"] is True
    assert res_cb["backend"] == "callback"
    assert res_cb["model_id"] == "ace-step-test"


def test_jsonrpc_stems_configure_persists_preserves_and_redacts_api_key(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    for env_key in ("APOLLO_STEM_BACKEND", "APOLLO_STEM_ENDPOINT", "APOLLO_STEM_API_KEY", "APOLLO_STEM_MODEL"):
        monkeypatch.delenv(env_key, raising=False)

    cfg_path = tmp_path / "stem_provider.json"
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path)),
        stem_config_path=cfg_path,
    )

    secret = "sk-apollo-secret-stem-key-999"
    resp1 = srv.dispatch(
        "stems/configure",
        {
            "backend": "byok_cloud_api",
            "endpoint_url": "http://127.0.0.1:9",
            "api_key": secret,
            "model_id": "ace-step-v1-pro",
        },
        req_id=10,
    )
    assert "result" in resp1
    res1 = resp1["result"]
    assert res1["ok"] is True
    assert res1["config"]["backend"] == "byok_cloud_api"
    assert res1["config"]["model_id"] == "ace-step-v1-pro"
    assert res1["config"]["api_key_set"] is True
    assert "api_key" not in res1["config"]
    assert secret not in json.dumps(resp1)

    saved1 = load_stem_provider_config(cfg_path, apply_env_overrides=False)
    assert saved1.api_key == secret
    assert saved1.backend == "byok_cloud_api"

    # Re-configure with omitted/empty api_key -> MUST preserve existing api_key
    resp2 = srv.dispatch(
        "stems/configure",
        {
            "backend": "byok_cloud_api",
            "endpoint_url": "http://127.0.0.1:9",
            "api_key": "",
            "model_id": "ace-step-v1-ultra",
        },
        req_id=11,
    )
    res2 = resp2["result"]
    assert res2["ok"] is True
    assert res2["config"]["api_key_set"] is True
    assert res2["config"]["model_id"] == "ace-step-v1-ultra"
    assert secret not in json.dumps(resp2)
    saved2 = load_stem_provider_config(cfg_path, apply_env_overrides=False)
    assert saved2.api_key == secret

    # Re-configure with clear_api_key=True -> MUST clear api_key
    resp3 = srv.dispatch(
        "stems/configure",
        {
            "backend": "disabled",
            "clear_api_key": True,
        },
        req_id=12,
    )
    res3 = resp3["result"]
    assert res3["ok"] is True
    assert res3["config"]["api_key_set"] is False
    assert res3["probe"]["available"] is False
    saved3 = load_stem_provider_config(cfg_path, apply_env_overrides=False)
    assert saved3.api_key == ""

    # Invalid backend -> JSON-RPC -32602
    bad_resp = srv.dispatch("stems/configure", {"backend": "not_a_backend"}, req_id=13)
    assert bad_resp["error"]["code"] == JSONRPC_INVALID_PARAMS


def test_jsonrpc_stems_generate_with_callback_and_conditioning_slice(tmp_path: Path) -> None:
    # Write a 4-bar 120 BPM (8.0s) source conditioning WAV
    cond_source = tmp_path / "mix_bed.wav"
    cond_source.write_bytes(_make_sine_wav_bytes(duration_sec=8.0, sample_rate=44100, freq_hz=220.0))

    captured_reqs: List[Any] = []

    def _cb(req: Any) -> bytes:
        captured_reqs.append(req)
        return _make_sine_wav_bytes(duration_sec=4.0, sample_rate=44100, freq_hz=330.0)

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="ace-step-v1", license_id="Apache-2.0"),
        callback=_cb,
    )
    out_dir = tmp_path / "generated_stems"
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(out_dir)),
        neural_stem_provider=provider,
    )

    resp = srv.dispatch(
        "stems/generate",
        {
            "role": "strings",
            "prompt": "expressive soulful acoustic strings swell with warm room air",
            "genre": "g_funk",
            "bpm": 120.0,
            "key": "G",
            "mode": "minor",
            "start_bar": 3,
            "duration_bars": 2,
            "conditioning_audio_path": str(cond_source),
            "output_dir": str(out_dir),
            "seed": 42,
        },
        req_id=20,
    )
    assert "result" in resp
    res = resp["result"]
    assert res["ok"] is True
    assert res["status"] == "ok"
    assert res["role"] == "strings"
    assert res["start_bar"] == 3
    assert res["bpm"] == 120.0
    assert res["backend"] == "callback"
    assert res["sample_rate"] == 44100
    assert res["duration_seconds"] == pytest.approx(4.0, abs=0.05)

    wav_path = Path(res["audio_path"])
    assert wav_path.is_file()
    with wave.open(str(wav_path), "rb") as wf:
        assert wf.getframerate() == 44100
        assert wf.getnframes() > 0

    # Verify bar-aligned conditioning WAV was sliced to 2 bars @ 120 BPM (4.0s) and base64-encoded
    assert len(captured_reqs) == 1
    sent_req = captured_reqs[0]
    assert sent_req.conditioning_audio_base64
    cond_bytes = base64.b64decode(sent_req.conditioning_audio_base64)
    with wave.open(io.BytesIO(cond_bytes), "rb") as cwf:
        cond_dur = cwf.getnframes() / float(cwf.getframerate())
        assert cond_dur == pytest.approx(4.0, abs=0.02)

    # Validation error -> JSON-RPC -32602
    invalid = srv.dispatch("stems/generate", {"role": "kazoo_invalid", "prompt": "hi"}, req_id=21)
    assert invalid["error"]["code"] == JSONRPC_INVALID_PARAMS


# ---------------------------------------------------------------------------
# 2. OSC `/generate` Forwarding `planner_provider` & `planner_provider_label`
# ---------------------------------------------------------------------------


def test_osc_generate_forwards_planner_provider_and_label() -> None:
    worker_stub = _CapturingWorker()
    osc = MusicGenOSCServer(config=ServerConfig(), worker=worker_stub)  # type: ignore[arg-type]
    sent: List[Tuple[str, Any]] = []
    osc._send_message = lambda addr, payload: sent.append((addr, payload))  # type: ignore[method-assign]

    payload_top = json.dumps(
        {
            "request_id": "req-acp-top",
            "schema_version": SCHEMA_VERSION,
            "prompt": "West coast G-funk beat at 92 bpm",
            "genre": "g_funk",
            "bpm": 92,
            "planner_provider": "antigravity_acp",
            "planner_provider_label": "Antigravity CLI (ACP)",
        }
    )
    osc._handle_generate("/generate", payload_top)

    assert len(worker_stub.submitted) == 1
    req1 = worker_stub.submitted[0]
    assert req1.options["planner_provider"] == "antigravity_acp"
    assert req1.options["planner_provider_label"] == "Antigravity CLI (ACP)"

    payload_nested = json.dumps(
        {
            "request_id": "req-acp-nested",
            "schema_version": SCHEMA_VERSION,
            "prompt": "Boom bap beat at 90 bpm",
            "options": {
                "planner_provider": "claude",
                "planner_provider_label": "Claude Code (ACP)",
            },
        }
    )
    osc._handle_generate("/generate", payload_nested)

    assert len(worker_stub.submitted) == 2
    req2 = worker_stub.submitted[1]
    assert req2.options["planner_provider"] == "claude"
    assert req2.options["planner_provider_label"] == "Claude Code (ACP)"


# ---------------------------------------------------------------------------
# 3. `plan_score_with_provider` Helper in `agent_bridge.py`
# ---------------------------------------------------------------------------


def test_plan_score_with_provider_resolves_alias_and_handles_offline_timeout(tmp_path: Path) -> None:
    registry = AgentBridgeRegistry(config_dir=tmp_path / "agent_cfg")
    mock_acp = _MockFrontierAdapter(provider_id="antigravity_cli", display_name="Antigravity CLI (ACP)")
    registry.register(mock_acp)

    result = plan_score_with_provider(
        "antigravity_acp",
        "silky west coast g-funk beat at 92 bpm in G minor",
        genre="g_funk",
        bpm=92,
        key="Gm",
        duration_bars=8,
        timeout_sec=10.0,
        registry=registry,
    )
    assert result is not None
    assert result["provider"] == "antigravity_acp"
    assert isinstance(result["score_plan"], dict)
    assert result["score_plan"]["genre"] == "g_funk"
    assert isinstance(result["custom_motifs"], dict)
    assert isinstance(result["synth_macros"], dict)
    assert len(mock_acp.calls) == 1

    # Local provider returns None cleanly
    assert plan_score_with_provider("apollo_local", "test beat", registry=registry) is None

    # Offline / unavailable adapter returns None cleanly
    offline_acp = _MockFrontierAdapter(
        provider_id="offline_acp",
        display_name="Offline ACP",
        available=False,
        auth_state="not_installed",
    )
    registry.register(offline_acp)
    assert plan_score_with_provider("offline_acp", "test beat", registry=registry) is None

    # Timed-out adapter returns None cleanly without crashing
    slow_acp = _MockFrontierAdapter(
        provider_id="slow_acp",
        display_name="Slow ACP",
        delay_sec=1.5,
    )
    registry.register(slow_acp)
    assert plan_score_with_provider("slow_acp", "test beat", timeout_sec=0.15, registry=registry) is None


# ---------------------------------------------------------------------------
# 4. `GenerationWorker` Frontier Routing & Truthful Progress
# ---------------------------------------------------------------------------


def _make_stub_run_generation(
    tmp_path: Path,
    captured_kwargs: List[Dict[str, Any]],
    captured_motifs: List[Any],
) -> Any:
    midi_file = tmp_path / "stub_out.mid"
    wav_file = tmp_path / "stub_out.wav"
    midi_file.write_bytes(b"MThd\x00\x00\x00\x06\x00\x01\x00\x01\x01\xe0")
    wav_file.write_bytes(_make_sine_wav_bytes(0.25))

    def _fake_run_generation(**kwargs: Any) -> Dict[str, Any]:
        captured_kwargs.append(dict(kwargs))
        captured_motifs.append(get_active_custom_motifs())
        return {
            "midi": str(midi_file),
            "audio": str(wav_file),
            "bpm": 92,
            "key": "Gm",
            "genre": "g_funk",
            "sections": [
                {"name": "Verse 1", "type": "verse", "start_bar": 1, "end_bar": 4, "bars": 4},
                {"name": "Chorus 1", "type": "chorus", "start_bar": 5, "end_bar": 8, "bars": 4},
            ],
        }

    return _fake_run_generation


def test_worker_frontier_acp_generate_truthful_progress_and_sidecars(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import main as main_mod

    captured_kwargs: List[Dict[str, Any]] = []
    captured_motifs: List[Any] = []
    monkeypatch.setattr(
        main_mod,
        "run_generation",
        _make_stub_run_generation(tmp_path, captured_kwargs, captured_motifs),
    )

    progress_events: List[Tuple[str, float, str]] = []
    completed: List[GenerationResult] = []
    local_planner_called: List[bool] = []

    class _FailIfCalledLocalPlanner(ApolloNeuralPlanner):
        def __init__(self) -> None:
            super().__init__(
                config=NeuralPlannerConfig(
                    mode="off",
                    model_path=str(tmp_path / "missing.gguf"),
                    llama_server_bin=str(tmp_path / "missing_server"),
                )
            )

        def plan_score(self, *args: Any, **kwargs: Any) -> Any:
            local_planner_called.append(True)
            raise AssertionError("Local Gemma 4 planner should be skipped when Frontier ACP succeeds!")

    def _fake_frontier(
        provider_id: str,
        prompt: str,
        *,
        genre: str = "",
        bpm: Optional[int] = None,
        key: str = "",
        duration_bars: Optional[int] = None,
    ) -> Optional[Dict[str, Any]]:
        assert provider_id == "antigravity_acp"
        return {
            "score_plan": _sample_score_plan(),
            "custom_motifs": _sample_custom_motifs(),
            "synth_macros": _sample_synth_macros(),
            "provider": provider_id,
        }

    worker = GenerationWorker(
        max_workers=1,
        progress_callback=lambda step, pct, msg: progress_events.append((step, pct, msg)),
        completion_callback=lambda res: completed.append(res),
        neural_planner=_FailIfCalledLocalPlanner(),
        frontier_planner_fn=_fake_frontier,
    )
    try:
        req = GenerationRequest(
            prompt="silky west coast g-funk beat at 92 bpm in G minor",
            request_id="req-frontier-ok",
            genre="g_funk",
            bpm=92,
            key="G",
            mode="minor",
            duration_bars=8,
            output_dir=str(tmp_path),
            options={
                "planner_provider": "antigravity_acp",
                "planner_provider_label": "Antigravity CLI (ACP)",
            },
        )
        task_id = worker.submit(req)
        deadline = time.monotonic() + 10.0
        while worker.get_result(task_id) is None and time.monotonic() < deadline:
            time.sleep(0.02)
        result = worker.get_result(task_id)
    finally:
        worker.shutdown(wait=True)

    assert result is not None
    assert result.success is True
    assert not local_planner_called

    messages = [m for _, _, m in progress_events]
    assert any("Planning score with Antigravity CLI (ACP)..." in m for m in messages)
    assert all("Apollo Gemma 4" not in m for m in messages)

    # Verify Frontier score_plan + custom_motifs + synth_macros were bound
    assert len(captured_kwargs) == 1
    assert captured_kwargs[0]["score_plan"]["genre"] == "g_funk"
    assert captured_motifs[0] is not None
    assert captured_motifs[0]["motifs"][0]["role"] == "lead"
    assert result.synth_macros is not None
    assert result.synth_macros["tracks"][0]["preset"] == "analog:gfunk_whine_lead"
    assert result.metadata["neural_planner"]["mode"] == "frontier_provider"
    assert result.metadata["neural_planner"]["provider"] == "antigravity_acp"


def test_worker_frontier_unavailable_fallback_and_apollo_local_truthful_progress(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import main as main_mod

    captured_kwargs: List[Dict[str, Any]] = []
    captured_motifs: List[Any] = []
    monkeypatch.setattr(
        main_mod,
        "run_generation",
        _make_stub_run_generation(tmp_path, captured_kwargs, captured_motifs),
    )

    progress_events: List[Tuple[str, float, str]] = []
    offline_local_planner = ApolloNeuralPlanner(
        config=NeuralPlannerConfig(
            mode="auto",
            model_path=str(tmp_path / "no_gemma4.gguf"),
            llama_server_bin=str(tmp_path / "no_llama_server"),
            endpoint_url=None,
        )
    )

    worker = GenerationWorker(
        max_workers=1,
        progress_callback=lambda step, pct, msg: progress_events.append((step, pct, msg)),
        neural_planner=offline_local_planner,
        frontier_planner_fn=lambda *args, **kwargs: None,
    )
    try:
        # 1. Frontier ACP selected but offline -> truthful planning + truthful fallback + Apollo Local
        req_fb = GenerationRequest(
            prompt="west coast g-funk beat at 92 bpm",
            request_id="req-frontier-fb",
            genre="g_funk",
            bpm=92,
            output_dir=str(tmp_path),
            options={
                "planner_provider": "antigravity_acp",
                "planner_provider_label": "Antigravity CLI (ACP)",
            },
        )
        tid1 = worker.submit(req_fb)
        deadline = time.monotonic() + 10.0
        while worker.get_result(tid1) is None and time.monotonic() < deadline:
            time.sleep(0.02)
        res1 = worker.get_result(tid1)

        assert res1 is not None
        assert res1.success is True
        msgs1 = [m for _, _, m in progress_events]
        assert any("Planning score with Antigravity CLI (ACP)..." in m for m in msgs1)
        assert any("Antigravity CLI (ACP) unavailable; falling back to Apollo Local..." in m for m in msgs1)
        assert all("Apollo Gemma 4" not in m for m in msgs1)
        assert res1.metadata["neural_planner"]["frontier_fallback"] is True

        # 2. Pure apollo_local mode with no Gemma 4 loaded -> truthful "Apollo Local" progress
        progress_events.clear()
        req_local = GenerationRequest(
            prompt="lofi chill beat at 82 bpm",
            request_id="req-apollo-local",
            genre="lofi",
            bpm=82,
            output_dir=str(tmp_path),
            options={
                "planner_provider": "apollo_local",
                "planner_provider_label": "Apollo Local",
            },
        )
        tid2 = worker.submit(req_local)
        deadline = time.monotonic() + 10.0
        while worker.get_result(tid2) is None and time.monotonic() < deadline:
            time.sleep(0.02)
        res2 = worker.get_result(tid2)

        assert res2 is not None
        assert res2.success is True
        msgs2 = [m for _, _, m in progress_events]
        assert any("Planning score with Apollo Local..." in m for m in msgs2)
        assert all("Apollo Gemma 4" not in m for m in msgs2)
    finally:
        worker.shutdown(wait=True)


def test_frontier_raw_json_sanitization_and_stream_progress(tmp_path: Path) -> None:
    """Frontier ACP raw fenced JSON with benign model quirks validates into strict ScorePlanV1 + CustomMotifsV1."""
    from multimodal_gen.agent_bridge import StreamChunkEvent, plan_score_with_provider

    class _RawJsonFrontierAdapter(_MockFrontierAdapter):
        def run_turn_stream(
            self,
            request: AgentTurnRequest,
            on_chunk: Optional[StreamCallback] = None,
            context_bundle: Optional[Dict[str, Any]] = None,
        ) -> AgentTurnResponse:
            self.calls.append(request)
            if on_chunk is not None:
                on_chunk(
                    StreamChunkEvent(
                        request_id=request.request_id,
                        thread_id=request.thread_id,
                        provider_id=self.provider_id,
                        seq=1,
                        kind="thought",
                        delta="Structuring G-Funk party anthem...",
                        done=False,
                    )
                )
                on_chunk(
                    StreamChunkEvent(
                        request_id=request.request_id,
                        thread_id=request.thread_id,
                        provider_id=self.provider_id,
                        seq=2,
                        kind="text",
                        delta="```json\n{...}\n```",
                        done=False,
                    )
                )
            quirky_json = json.dumps(
                {
                    "score_plan": {
                        "schema_version": "score_plan_v1",
                        "prompt": "upbeat bouncy classic G-Funk party anthem",
                        "genre": "g_funk",
                        "bpm": 90,
                        "key": "Gm",
                        "sections": [
                            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.5},
                            {"name": "Hook 1", "type": "hook", "bars": 8, "energy": 0.9},
                            {"name": "Solo", "type": "solo", "bars": 4, "energy": 0.75},
                        ],
                        "chord_map": [
                            {"bar": 1, "chord": "Gm7", "beats": 4},
                            {"bar": 5, "chord": "C9", "beats": 4},
                        ],
                        "tracks": [
                            {"role": "drums", "instrument": "g_funk_kit", "density": 0.8},
                            {"role": "guitar", "instrument": "wah_guitar", "density": 0.6},
                            {"role": "lead", "instrument": "whine_lead", "density": 0.65},
                        ],
                    },
                    "custom_motifs": {
                        "schema_version": "custom_motifs_v1",
                        "motifs": [
                            {
                                "role": "guitar",
                                "bars": 2,
                                "events": [
                                    {"beat": 0.5, "duration": 0.25, "velocity": 88, "midi_note": 67, "articulation": "ghost"},
                                    {"beat": 1.5, "duration": 0.25, "velocity": 94, "midi_note": 70, "articulation": "accent"},
                                ],
                            }
                        ],
                    },
                }
            )
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                actual_provider_id=self.provider_id,
                fallback_used=False,
                reply_text=f"```json\n{quirky_json}\n```",
                status="ok",
            )

    reg = AgentBridgeRegistry(config_dir=tmp_path / "bridge_quirky")
    adapter = _RawJsonFrontierAdapter()
    reg.register(adapter)

    progress_log: List[Tuple[str, float, str]] = []
    res = plan_score_with_provider(
        "antigravity_acp",
        "upbeat bouncy classic G-Funk party anthem",
        genre="g_funk",
        bpm=90,
        duration_bars=16,
        registry=reg,
        progress_callback=lambda s, p, m: progress_log.append((s, p, m)),
        provider_label="Antigravity CLI (ACP)",
    )
    assert res is not None
    assert res["score_plan"]["key"] == "G"
    assert res["score_plan"]["mode"] == "minor"
    assert res["score_plan"]["sections"][1]["type"] == "chorus"
    assert res["score_plan"]["sections"][2]["type"] == "bridge"
    assert all("beats" not in cm for cm in res["score_plan"]["chord_map"])
    assert any(t["role"] == "keys" and t["instrument"] == "wah_guitar" for t in res["score_plan"]["tracks"])
    assert res["custom_motifs"] is not None
    assert res["custom_motifs"]["motifs"][0]["role"] == "keys"
    assert res["custom_motifs"]["motifs"][0]["events"][0]["articulation"] == "staccato"
    assert any("Antigravity CLI (ACP) composing arrangement" in m for _, _, m in progress_log)
    assert any("Antigravity CLI (ACP) writing score plan" in m for _, _, m in progress_log)


def test_worker_frontier_fallback_preserves_prefix_when_local_gemma_loaded(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """When Frontier ACP fails and local Gemma 4 IS loaded, progress explains the fallback explicitly."""
    import main as main_mod
    from multimodal_gen.server.neural_planner import NeuralPlanOutcome

    captured_kwargs: List[Dict[str, Any]] = []
    captured_motifs: List[Any] = []
    monkeypatch.setattr(
        main_mod,
        "run_generation",
        _make_stub_run_generation(tmp_path, captured_kwargs, captured_motifs),
    )

    class _LoadedGemmaStub(ApolloNeuralPlanner):
        def __init__(self) -> None:
            pass

        def probe(self, mode_override: Optional[str] = None) -> Dict[str, Any]:
            return {"ready": True, "transport": "local_llama_server", "reason": None}

        def plan_score(self, *args: Any, **kwargs: Any) -> NeuralPlanOutcome:
            cb = kwargs.get("progress_callback")
            if cb:
                cb("planning", 0.03, "Planning score with Apollo Gemma 4 (local_llama_server)...")
            return NeuralPlanOutcome(
                score_plan=_sample_score_plan(),
                diagnostics={"mode": "auto", "attempted": True, "used": True, "transport": "local_llama_server"},
            )

    progress_events: List[Tuple[str, float, str]] = []
    worker = GenerationWorker(
        max_workers=1,
        progress_callback=lambda step, pct, msg: progress_events.append((step, pct, msg)),
        neural_planner=_LoadedGemmaStub(),
        frontier_planner_fn=lambda *args, **kwargs: None,
    )
    try:
        req = GenerationRequest(
            prompt="west coast g-funk beat at 92 bpm",
            request_id="req-frontier-fb-gemma",
            genre="g_funk",
            bpm=92,
            output_dir=str(tmp_path),
            options={
                "planner_provider": "antigravity_acp",
                "planner_provider_label": "Antigravity CLI (ACP)",
            },
        )
        tid = worker.submit(req)
        deadline = time.monotonic() + 10.0
        while worker.get_result(tid) is None and time.monotonic() < deadline:
            time.sleep(0.02)
        res = worker.get_result(tid)
        assert res is not None and res.success is True
        msgs = [m for _, _, m in progress_events]
        assert any("Planning score with Antigravity CLI (ACP)..." in m for m in msgs)
        assert any(
            "Antigravity CLI (ACP) unavailable; falling back to Apollo Gemma 4 (local_llama_server)..." in m
            for m in msgs
        )
    finally:
        worker.shutdown(wait=True)
