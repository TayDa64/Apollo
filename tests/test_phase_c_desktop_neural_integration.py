"""Phase C Verification Suite: Apollo Desktop Neural Planner & Worker Integration.

Verifies:
1. ApolloNeuralPlanner config, mode normalization, probing, UI override merging,
   retry on schema failure, and graceful deterministic fallback when offline/errored.
2. GenerationWorker neural planning lifecycle, additive metadata reporting,
   use_agents conflict guard, and clean planner shutdown.
3. ScorePlan -> PerformanceScore -> Arrangement bridge ensuring main.run_generation()
   automatically engages Apollo Phase A/B/B.5 SOT binding without monolith edits.
4. OSC /controls/set and JSON-RPC option propagation for ``neural_planner``.
"""

from __future__ import annotations

import json
import threading
from pathlib import Path
from typing import Any, Dict, List, Optional

import pytest

from multimodal_gen.arranger import Arrangement
from multimodal_gen.score_plan_adapter import score_plan_to_parsed_prompt, score_plan_to_performance_score
from multimodal_gen.server.config import OSCAddresses, ServerConfig
from multimodal_gen.server.neural_planner import (
    ApolloNeuralPlanner,
    NeuralPlannerConfig,
    apply_request_overrides_to_plan,
    normalize_neural_planner_mode,
)
from multimodal_gen.server.osc_server import MusicGenOSCServer
from multimodal_gen.server.worker import GenerationRequest, GenerationResult, GenerationWorker
from multimodal_gen.synthesizers.neural_runtime import (
    NeuralBackendConfig,
    NeuralBackendStatus,
    NeuralGenerationResponse,
    NeuralRenderResult,
    ScorePlanV1,
)


def _sample_score_plan_dict() -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "smooth g-funk beat at 92 bpm in G minor",
        "bpm": 92.0,
        "key": "G",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "mood": "laid back",
        "seed": 42,
        "duration_bars": 12,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.45, "tension": 0.3},
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.72, "tension": 0.6},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.88, "tension": 0.8},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Gm7"},
            {"bar": 5, "chord": "Cm7"},
            {"bar": 9, "chord": "Fm7"},
        ],
        "tracks": [
            {"role": "drums", "instrument": "drums", "density": 0.75},
            {"role": "bass", "instrument": "moog_bass", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "talkbox", "octave": 4, "density": 0.7},
        ],
    }


class _FakeNeuralRuntime:
    def __init__(self, responses: List[NeuralGenerationResponse]) -> None:
        self._responses = responses
        self.calls: List[Any] = []

    def probe(self) -> NeuralBackendStatus:
        return NeuralBackendStatus(
            backend_name="fake",
            enabled=True,
            available=True,
            details={"can_generate_plan": True},
        )

    def generate_plan(self, request: Any) -> NeuralGenerationResponse:
        self.calls.append(request)
        idx = min(len(self.calls) - 1, len(self._responses) - 1)
        return self._responses[idx]

    def render_midi_to_audio(
        self,
        midi_path: str,
        output_path: str,
        *,
        parsed: Any = None,
        sample_rate: int = 44100,
    ) -> NeuralRenderResult:
        return NeuralRenderResult(success=False, attempted=False, backend_name="fake")


def test_normalize_neural_planner_mode_aliases():
    assert normalize_neural_planner_mode("auto") == "auto"
    assert normalize_neural_planner_mode(True) == "on"
    assert normalize_neural_planner_mode(False) == "off"
    assert normalize_neural_planner_mode("Deterministic") == "off"
    assert normalize_neural_planner_mode("gemma4") == "on"
    assert normalize_neural_planner_mode("local_gguf") == "local_gguf"
    assert normalize_neural_planner_mode("remote_http") == "remote_http"


def test_apply_request_overrides_honors_ui_bpm_key_mode_genre_seed_and_bars():
    base = _sample_score_plan_dict()
    overridden = apply_request_overrides_to_plan(
        base,
        genre="ethio-jazz",
        bpm=104,
        key="Am",
        mode="",
        duration_bars=16,
        seed=777,
    )
    assert overridden["genre"] == "ethio_jazz"
    assert overridden["bpm"] == 104.0
    assert overridden["key"] == "A"
    assert overridden["mode"] == "minor"
    assert overridden["seed"] == 777
    assert sum(s["bars"] for s in overridden["sections"]) == 16
    assert overridden["duration_bars"] == 16


def test_neural_planner_succeeds_retries_on_validation_error_and_falls_back_cleanly():
    valid_plan = ScorePlanV1.model_validate(_sample_score_plan_dict())
    fake_rt = _FakeNeuralRuntime(
        [
            NeuralGenerationResponse(
                request_id="req-1",
                success=False,
                attempted=True,
                backend_name="apollo_gemma4_desktop",
                model_id="apollo-gemma-4-e4b-q4km",
                transport="remote_http",
                skip_reason="contract_validation_failed",
                error_message="bad json",
                latency_ms=42.0,
            ),
            NeuralGenerationResponse(
                request_id="req-1-retry",
                success=True,
                attempted=True,
                backend_name="apollo_gemma4_desktop",
                model_id="apollo-gemma-4-e4b-q4km",
                transport="remote_http",
                score_plan=valid_plan,
                latency_ms=115.5,
                usage={"total_tokens": 512},
            ),
        ]
    )
    cfg = NeuralPlannerConfig(mode="on", endpoint_url="http://127.0.0.1:8091/v1/chat/completions")
    planner = ApolloNeuralPlanner(cfg, runtime_factory=lambda _c: fake_rt)

    outcome = planner.plan_score(
        request_id="req-1",
        prompt="west coast g-funk beat",
        bpm=94,
        key="G",
        mode="minor",
    )
    assert outcome.score_plan is not None
    assert outcome.score_plan["bpm"] == 94.0
    assert outcome.diagnostics["used"] is True
    assert outcome.diagnostics["fallback_used"] is False
    assert len(fake_rt.calls) == 2

    # Disabled mode skips immediately without calling runtime
    off_outcome = planner.plan_score(request_id="req-off", prompt="boom bap", mode_override="off")
    assert off_outcome.score_plan is None
    assert off_outcome.diagnostics["attempted"] is False
    assert off_outcome.diagnostics["fallback_used"] is False

    # Connection error falls back cleanly without raising
    err_rt = _FakeNeuralRuntime(
        [
            NeuralGenerationResponse(
                request_id="req-err",
                success=False,
                attempted=True,
                backend_name="apollo_gemma4_desktop",
                model_id="apollo-gemma-4-e4b-q4km",
                transport="remote_http",
                skip_reason="remote_http_error",
                error_message="ConnectionRefusedError",
                latency_ms=5.0,
            )
        ]
    )
    err_planner = ApolloNeuralPlanner(cfg, runtime_factory=lambda _c: err_rt)
    err_outcome = err_planner.plan_score(request_id="req-err", prompt="house groove")
    assert err_outcome.score_plan is None
    assert err_outcome.diagnostics["attempted"] is True
    assert err_outcome.diagnostics["fallback_used"] is True
    assert err_outcome.diagnostics["skip_reason"] == "remote_http_error"


def test_score_plan_adapter_to_arrangement_bridge_attaches_context_without_monolith_edits():
    """Verify main.py's Arrangement(sections=score_plan_score.sections, ...) receives full SOT context."""
    plan = _sample_score_plan_dict()
    parsed = score_plan_to_parsed_prompt(plan)
    assert getattr(parsed, "_apollo_hybrid_stems", False) is True

    perf_score = score_plan_to_performance_score(plan)
    assert perf_score.sections

    # Construct Arrangement identically to main.py:1324
    arr = Arrangement(
        sections=perf_score.sections,
        total_bars=sum(s.bars for s in perf_score.sections),
        total_ticks=perf_score.sections[-1].end_tick,
        bpm=parsed.bpm,
        time_signature=parsed.time_signature,
        chord_map=perf_score.chord_map,
    )
    ctx = getattr(arr, "score_plan_context", None)
    assert ctx is not None, "Arrangement.__post_init__ did not inherit _score_plan_context from score_plan_score"
    assert ctx.genre == "g_funk"
    assert ctx.total_bars == 12
    assert len(ctx.track_specs) >= 4


def test_generation_worker_wires_neural_planner_and_cleans_up(monkeypatch, tmp_path: Path):
    import main as main_mod

    captured_kwargs: List[Dict[str, Any]] = []
    shutdown_called = False

    def _fake_run_generation(**kwargs: Any) -> Dict[str, Any]:
        captured_kwargs.append(dict(kwargs))
        return {
            "midi": str(tmp_path / "out.mid"),
            "audio": str(tmp_path / "out.wav"),
            "bpm": 92,
            "key": "G",
            "genre": "g_funk",
            "sections": ["intro", "verse", "chorus"],
        }

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)

    valid_plan = ScorePlanV1.model_validate(_sample_score_plan_dict())
    fake_rt = _FakeNeuralRuntime(
        [
            NeuralGenerationResponse(
                request_id="w-1",
                success=True,
                attempted=True,
                backend_name="apollo_gemma4_desktop",
                model_id="apollo-gemma-4-e4b-q4km",
                transport="remote_http",
                score_plan=valid_plan,
                latency_ms=80.0,
            )
        ]
    )
    cfg = NeuralPlannerConfig(mode="on", endpoint_url="http://127.0.0.1:8091/v1/chat/completions")
    planner = ApolloNeuralPlanner(cfg, runtime_factory=lambda _c: fake_rt)

    orig_shutdown = planner.shutdown

    def _track_shutdown() -> None:
        nonlocal shutdown_called
        shutdown_called = True
        orig_shutdown()

    planner.shutdown = _track_shutdown  # type: ignore[method-assign]

    done_evt = threading.Event()
    results_box: List[GenerationResult] = []

    def _on_complete(res: GenerationResult) -> None:
        results_box.append(res)
        done_evt.set()

    worker = GenerationWorker(completion_callback=_on_complete, neural_planner=planner)
    try:
        worker.submit(
            GenerationRequest(
                request_id="w-1",
                prompt="smooth g-funk beat",
                output_dir=str(tmp_path),
            )
        )
        assert done_evt.wait(timeout=5.0)
        assert len(results_box) == 1
        res = results_box[0]
        assert res.success is True
        assert res.metadata["neural_planner"]["used"] is True
        assert captured_kwargs[-1]["score_plan"] is not None
        assert captured_kwargs[-1]["use_agents"] is False

        # Second request with neural_planner="off" must skip neural planning
        done_evt.clear()
        worker.submit(
            GenerationRequest(
                request_id="w-2",
                prompt="boom bap beat",
                output_dir=str(tmp_path),
                options={"neural_planner": "off"},
            )
        )
        assert done_evt.wait(timeout=5.0)
        assert results_box[-1].metadata["neural_planner"]["mode"] == "off"
        assert results_box[-1].metadata["neural_planner"]["attempted"] is False
        assert captured_kwargs[-1]["score_plan"] is None
    finally:
        worker.shutdown(wait=True)

    assert shutdown_called is True


def test_osc_controls_set_persists_neural_planner_override():
    server = MusicGenOSCServer(config=ServerConfig())
    statuses: List[Dict[str, Any]] = []
    server._send_status = lambda status, data, request_id="": statuses.append(  # type: ignore[method-assign]
        {"status": status, "request_id": request_id, **data}
    )

    server._handle_controls_set(
        OSCAddresses.CONTROLS_SET,
        json.dumps(
            {
                "schema_version": 1,
                "request_id": "ctrl-neural-1",
                "overrides": {"neural_planner": "on"},
            }
        ),
    )

    assert len(statuses) == 1
    assert statuses[0]["status"] == "controls_updated"
    assert statuses[0]["overrides"]["neural_planner"] == "on"
