"""
Slice 11 — Full AI Co-Producer Wiring Tests across Frontier ACP, Apollo Local,
GenerationWorker ContextVar binding, and OSC `/complete` transport for both
``custom_motifs_v1`` and ``synth_macros_v1``.
"""

from __future__ import annotations

import json
import threading
from pathlib import Path
from typing import Any, Dict, List, Optional

import pytest

from apollo_colab_kit.schemas.custom_motifs import validate_custom_motifs
from apollo_colab_kit.schemas.score_plan import ScorePlanV1
from apollo_colab_kit.schemas.synth_macros import SYNTH_MACRO_KEYS, validate_synth_macros
from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime.contracts import (
    AgencyMode,
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    StreamCallback,
)
from multimodal_gen.agent_runtime.daw_tools import (
    DAW_TOOL_SPECS,
    build_daw_tools_prompt_instructions,
    execute_author_score_plan,
    execute_server_tool,
)
from multimodal_gen.score_plan_binder import get_active_custom_motifs
from multimodal_gen.server.config import OSCAddresses, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.neural_planner import (
    ApolloNeuralPlanner,
    NeuralPlannerConfig,
    build_coproducer_system_prompt,
    parse_neural_coproducer_payload,
    synthesize_default_synth_macros,
    synthesize_prompt_driven_motifs,
)
from multimodal_gen.server.osc_server import MusicGenOSCServer
from multimodal_gen.server.worker import GenerationRequest, GenerationResult, GenerationWorker
from multimodal_gen.synthesizers.neural_runtime import (
    NeuralBackendStatus,
    NeuralGenerationResponse,
    NeuralRenderResult,
    ScorePlanV1 as RuntimeScorePlanV1,
)


def _sample_score_plan() -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "silky portamento g-funk lead over warm rhodes",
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


def _sample_valid_custom_motifs() -> Dict[str, Any]:
    return {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "source": "ai",
                "rationale": "West Coast gliding hook",
                "events": [
                    {"beat": 0.0, "duration": 1.0, "velocity": 96, "scale_degree": 0, "articulation": "glide"},
                    {"beat": 1.5, "duration": 0.5, "velocity": 88, "scale_degree": 2, "articulation": "legato"},
                    {"beat": 2.0, "duration": 1.0, "velocity": 100, "scale_degree": 4, "articulation": "glide"},
                    {"beat": 4.0, "duration": 1.5, "velocity": 92, "scale_degree": 3, "articulation": "normal"},
                ],
            },
            {
                "role": "bass",
                "bars": 2,
                "source": "ai",
                "rationale": "Bouncy sub pocket",
                "events": [
                    {"beat": 0.0, "duration": 0.75, "velocity": 104, "scale_degree": 0, "articulation": "accent"},
                    {"beat": 2.5, "duration": 0.5, "velocity": 90, "scale_degree": 4, "articulation": "staccato"},
                    {"beat": 4.0, "duration": 1.0, "velocity": 102, "scale_degree": 0, "articulation": "normal"},
                ],
            },
        ],
    }


def _sample_valid_synth_macros() -> Dict[str, Any]:
    return {
        "schema_version": "synth_macros_v1",
        "tracks": [
            {
                "track_ref": {"index": 3, "role": "lead", "name": "Whine Lead"},
                "preset": "analog:gfunk_whine_lead",
                "macros": {
                    "tone": 0.48,
                    "glide": 0.68,
                    "breath": 0.56,
                    "space": 0.34,
                },
                "source": "ai",
                "confidence": 0.85,
                "rationale": "Silky G-Funk portamento lead",
            },
            {
                "track_ref": {"index": 2, "role": "keys", "name": "Rhodes"},
                "preset": "studio:rhodes_mk1",
                "macros": {
                    "tone": 0.38,
                    "drive": 0.32,
                    "space": 0.44,
                },
                "source": "ai",
                "confidence": 0.8,
                "rationale": "Warm suitcase Rhodes bed",
            },
        ],
    }


# ---------------------------------------------------------------------------
# 1. Frontier ACP (`daw_tools.py` & `agent_bridge.py`)
# ---------------------------------------------------------------------------


def test_author_score_plan_spec_and_prompt_document_sidecars() -> None:
    spec = DAW_TOOL_SPECS["author_score_plan"]
    assert "custom_motifs_v1" in spec.description
    assert "synth_macros_v1" in spec.description

    prompt_block = build_daw_tools_prompt_instructions(enabled_tool_ids=["author_score_plan"])
    assert "custom_motifs?" in prompt_block
    assert "synth_macros?" in prompt_block


def test_execute_author_score_plan_accepts_valid_custom_motifs_and_synth_macros() -> None:
    res = execute_author_score_plan(
        {
            "score_plan": _sample_score_plan(),
            "custom_motifs": _sample_valid_custom_motifs(),
            "synth_macros": _sample_valid_synth_macros(),
        }
    )
    assert res["status"] == "ok"
    assert "score_plan" in res
    assert "custom_motifs" not in res["score_plan"]
    assert "synth_macros" not in res["score_plan"]
    # Frozen ScorePlanV1 still validates strictly
    ScorePlanV1.model_validate(res["score_plan"])

    # Validated sidecars returned cleanly
    cm_model = validate_custom_motifs(res["custom_motifs"])
    assert len(cm_model.motifs) == 2
    assert res["motif_diagnostics"]["accepted_roles"] == ["lead", "bass"]

    sm_model = validate_synth_macros(res["synth_macros"])
    assert len(sm_model.tracks) == 2
    assert sm_model.tracks[0].preset == "analog:gfunk_whine_lead"
    assert sm_model.tracks[0].macros["glide"] == 0.68
    assert "warnings" not in res


def test_execute_author_score_plan_drops_malformed_sidecars_without_failing_score_plan() -> None:
    malformed_cm = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "invalid_role",
                "bars": 99,
                "events": [{"beat": -5, "duration": 0}],
            }
        ],
    }
    malformed_sm = {
        "schema_version": "synth_macros_v1",
        "tracks": [
            {
                "track_ref": {"role": "lead"},
                "preset": "vst3:not_allowed",
                "macros": {"tone": 42.0, "unknown_knob": 0.5},
            }
        ],
    }

    res = execute_author_score_plan(
        {
            "prompt": "smooth g-funk beat at 92 bpm",
            "genre": "g_funk",
            "custom_motifs": malformed_cm,
            "synth_macros": malformed_sm,
        }
    )
    assert res["status"] == "ok"
    ScorePlanV1.model_validate(res["score_plan"])
    assert "custom_motifs" not in res
    assert "synth_macros" not in res
    assert isinstance(res.get("warnings"), list) and len(res["warnings"]) >= 2

    # Also test server tool dispatcher with partial valid + invalid tracks
    partial_sm = {
        "schema_version": "synth_macros_v1",
        "tracks": [
            _sample_valid_synth_macros()["tracks"][0],
            {"track_ref": {"role": "bass"}, "preset": "BAD_PRESET", "macros": {"tone": 9.0}},
        ],
    }
    dispatched = execute_server_tool(
        "author_score_plan",
        {
            "score_plan": _sample_score_plan(),
            "custom_motifs": "{bad json",
            "synth_macros": partial_sm,
        },
    )
    assert dispatched["status"] == "ok"
    assert "custom_motifs" not in dispatched
    assert len(dispatched["synth_macros"]["tracks"]) == 1
    assert dispatched["synth_macros"]["tracks"][0]["preset"] == "analog:gfunk_whine_lead"
    assert dispatched.get("warnings")


class _MockFrontierAcpAdapter(AgentProviderAdapter):
    provider_id = "mock_frontier_acp"
    display_name = "Mock Frontier ACP"
    auth_mode = "subscription_acp"
    transport = "acp_stdio"
    driver_kind = "acp_stdio"

    def is_available(self) -> bool:
        return True

    def status_detail(self) -> str:
        return "Mock Frontier ACP ready"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        return self.run_turn_stream(request, on_chunk=None, context_bundle=None)

    def run_turn_stream(
        self,
        request: AgentTurnRequest,
        on_chunk: Optional[StreamCallback] = None,
        context_bundle: Optional[Dict[str, Any]] = None,
    ) -> AgentTurnResponse:
        from multimodal_gen.agent_runtime.contracts import AgentActionCard

        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id=self.provider_id,
            agency_mode=request.agency_mode,
            reply_text="Authored full G-Funk co-producer plan with lead motif and synth macros.",
            suggested_prompt="silky portamento g-funk lead over warm rhodes",
            suggested_action="generate",
            suggested_genre="g_funk",
            suggested_bpm=92,
            suggested_bars=8,
            daw_actions=[
                {
                    "tool_name": "author_score_plan",
                    "params": {
                        "score_plan": _sample_score_plan(),
                        "custom_motifs": _sample_valid_custom_motifs(),
                        "synth_macros": _sample_valid_synth_macros(),
                    },
                    "summary": "Author ScorePlanV1 + motifs + synth macros",
                }
            ],
            action_cards=[
                AgentActionCard(
                    action_type="generate",
                    label="Generate This",
                    description="Render 8 bars at 92 BPM",
                    params={
                        "prompt": "silky portamento g-funk lead over warm rhodes",
                        "genre": "g_funk",
                        "bpm": 92,
                        "bars": 8,
                    },
                )
            ],
            status="ok",
        )


def test_agent_bridge_forwards_authored_custom_motifs_and_synth_macros_into_generation_options(
    tmp_path: Path,
) -> None:
    bridge = AgentBridgeRegistry(config_dir=tmp_path)
    bridge.register(_MockFrontierAcpAdapter())

    turn_out = bridge.handle_turn(
        {
            "request_id": "req-acp-11",
            "provider_id": "mock_frontier_acp",
            "agency_mode": AgencyMode.ONE_CLICK.value,
            "message": "Make a silky portamento g-funk beat with warm rhodes",
        }
    )

    assert turn_out["status"] == "ok"
    assert "score_plan" in turn_out
    assert "custom_motifs" in turn_out
    assert "synth_macros" in turn_out
    assert "motif_diagnostics" in turn_out
    assert turn_out["generation_options"]["custom_motifs"]["schema_version"] == "custom_motifs_v1"
    assert turn_out["generation_options"]["synth_macros"]["schema_version"] == "synth_macros_v1"

    gen_cards = [c for c in turn_out["action_cards"] if c["action_type"] == "generate"]
    assert len(gen_cards) == 1
    card_opts = gen_cards[0]["params"]["options"]
    assert card_opts["custom_motifs"]["schema_version"] == "custom_motifs_v1"
    assert card_opts["synth_macros"]["schema_version"] == "synth_macros_v1"
    assert gen_cards[0]["params"]["score_plan"]["schema_version"] == "score_plan_v1"


# ---------------------------------------------------------------------------
# 2. Apollo Local (`neural_planner.py`)
# ---------------------------------------------------------------------------


def test_synthesize_default_synth_macros_responds_to_prompt_timbre_cues() -> None:
    # 1) "dusty warm late-night rhodes"
    rhodes_sm = synthesize_default_synth_macros(
        "dusty warm late-night rhodes",
        "lofi",
        [{"role": "keys", "instrument": "rhodes", "name": "Rhodes"}],
    )
    rhodes_model = validate_synth_macros(rhodes_sm)
    assert len(rhodes_model.tracks) == 1
    rhodes_tr = rhodes_model.tracks[0]
    assert rhodes_tr.preset == "studio:rhodes_mk1"
    assert set(rhodes_tr.macros.keys()) == set(SYNTH_MACRO_KEYS)
    assert rhodes_tr.macros["tone"] < 0.45
    assert 0.14 <= rhodes_tr.macros["drive"] <= 0.24
    assert rhodes_tr.macros["space"] >= 0.40

    # 2) "bright punchy funky bass"
    bass_sm = synthesize_default_synth_macros(
        "bright punchy funky bass",
        "funk",
        [{"role": "bass", "instrument": "synth_bass", "name": "Funk Bass"}],
    )
    bass_model = validate_synth_macros(bass_sm)
    bass_tr = bass_model.tracks[0]
    assert bass_tr.preset == "studio:fm_solid_bass"
    assert bass_tr.macros["tone"] >= 0.65
    assert bass_tr.macros["attack"] <= 0.15
    assert 0.22 <= bass_tr.macros["drive"] <= 0.28
    assert bass_tr.macros["space"] <= 0.25

    # 3) "silky portamento g-funk lead"
    lead_sm = synthesize_default_synth_macros(
        "silky portamento g-funk lead",
        "g_funk",
        [{"role": "lead", "instrument": "whine_lead", "name": "Whine Lead"}],
    )
    lead_model = validate_synth_macros(lead_sm)
    lead_tr = lead_model.tracks[0]
    assert lead_tr.preset == "analog:gfunk_whine_lead"
    assert lead_tr.macros["glide"] >= 0.55
    assert lead_tr.macros["breath"] >= 0.45

    # Wet/spacious vs dry contrast + strict determinism
    wet_sm = synthesize_default_synth_macros("wide spacious wet ambient pad", "ambient", [{"role": "pad", "instrument": "warm_pad"}])
    dry_sm = synthesize_default_synth_macros("dry intimate close pad", "pop", [{"role": "pad", "instrument": "warm_pad"}])
    assert wet_sm["tracks"][0]["macros"]["space"] > dry_sm["tracks"][0]["macros"]["space"] + 0.4

    rhodes_sm_2 = synthesize_default_synth_macros(
        "dusty warm late-night rhodes",
        "lofi",
        [{"role": "keys", "instrument": "rhodes", "name": "Rhodes"}],
    )
    assert validate_synth_macros(rhodes_sm).canonical_hash() == validate_synth_macros(rhodes_sm_2).canonical_hash()


def test_coproducer_system_prompt_and_parser_extract_sidecars_without_polluting_score_plan() -> None:
    sys_prompt = build_coproducer_system_prompt(genre="g_funk")
    assert "custom_motifs" in sys_prompt
    assert "synth_macros" in sys_prompt
    assert "analog:gfunk_whine_lead" in sys_prompt
    assert "studio:rhodes_mk1" in sys_prompt

    # Case A: Wrapped JSON envelope with markdown fence
    envelope_json = "```json\n" + json.dumps(
        {
            "score_plan": _sample_score_plan(),
            "custom_motifs": _sample_valid_custom_motifs(),
            "synth_macros": _sample_valid_synth_macros(),
        }
    ) + "\n```"
    parsed_env = parse_neural_coproducer_payload(envelope_json)
    ScorePlanV1.model_validate(parsed_env["score_plan"])
    assert "custom_motifs" not in parsed_env["score_plan"]
    assert "synth_macros" not in parsed_env["score_plan"]
    assert validate_custom_motifs(parsed_env["custom_motifs"]).motifs
    assert validate_synth_macros(parsed_env["synth_macros"]).tracks
    assert parsed_env["motif_diagnostics"]["accepted_roles"] == ["lead", "bass"]

    # Case B: Flat payload with sidecar keys next to ScorePlanV1 fields
    flat_payload = {
        **_sample_score_plan(),
        "custom_motifs": _sample_valid_custom_motifs(),
        "synth_macros": _sample_valid_synth_macros(),
    }
    parsed_flat = parse_neural_coproducer_payload(flat_payload)
    ScorePlanV1.model_validate(parsed_flat["score_plan"])
    assert "custom_motifs" not in parsed_flat["score_plan"]
    assert "synth_macros" not in parsed_flat["score_plan"]
    assert parsed_flat["custom_motifs"] is not None
    assert parsed_flat["synth_macros"] is not None

    # Case C: Malformed sidecars dropped gracefully while ScorePlanV1 stays green
    bad_sidecars_env = {
        "score_plan": _sample_score_plan(),
        "custom_motifs": {"motifs": "not-a-list"},
        "synth_macros": {"tracks": [{"preset": "invalid", "track_ref": {}}]},
    }
    parsed_bad = parse_neural_coproducer_payload(bad_sidecars_env)
    ScorePlanV1.model_validate(parsed_bad["score_plan"])
    assert parsed_bad["custom_motifs"] is None
    assert parsed_bad["synth_macros"] is None
    assert len(parsed_bad["warnings"]) >= 2


class _FakeCoProducerRuntime:
    def __init__(self, responses: List[NeuralGenerationResponse]) -> None:
        self._responses = list(responses)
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
        return self._responses.pop(0)

    def render_midi_to_audio(self, midi_path: str, output_path: str, *, parsed: Any = None, sample_rate: int = 44100) -> NeuralRenderResult:
        return NeuralRenderResult(success=False, attempted=False, skip_reason="unsupported")


def test_apollo_neural_planner_attaches_sidecars_to_diagnostics_and_synthesizes_fallback() -> None:
    valid_plan = RuntimeScorePlanV1.model_validate(_sample_score_plan())
    rt_with_sidecars = _FakeCoProducerRuntime(
        [
            NeuralGenerationResponse(
                request_id="np-1",
                success=True,
                attempted=True,
                backend_name="apollo_gemma4_desktop",
                model_id="apollo-gemma-4-e4b-q4km",
                transport="remote_http",
                score_plan=valid_plan,
                latency_ms=45.0,
                details={
                    "custom_motifs": _sample_valid_custom_motifs(),
                    "synth_macros": _sample_valid_synth_macros(),
                },
            )
        ]
    )
    cfg = NeuralPlannerConfig(
        mode="on",
        endpoint_url="http://127.0.0.1:8091/v1/chat/completions",
        rsi_fast_loop_enabled=False,
    )
    planner = ApolloNeuralPlanner(cfg, runtime_factory=lambda _c: rt_with_sidecars)  # type: ignore[arg-type]
    outcome = planner.plan_score(
        request_id="np-1",
        prompt="silky portamento g-funk lead over warm rhodes",
        genre="g_funk",
    )
    assert outcome.score_plan is not None
    ScorePlanV1.model_validate(outcome.score_plan)
    assert "custom_motifs" not in outcome.score_plan
    assert "synth_macros" not in outcome.score_plan
    assert validate_custom_motifs(outcome.diagnostics["custom_motifs"]).motifs
    assert validate_synth_macros(outcome.diagnostics["synth_macros"]).tracks
    assert outcome.diagnostics["motif_diagnostics"]["accepted_roles"] == ["lead", "bass"]

    # When local model omits synth_macros, deterministic prompt-aware fallback populates it
    rt_no_macros = _FakeCoProducerRuntime(
        [
            NeuralGenerationResponse(
                request_id="np-2",
                success=True,
                attempted=True,
                backend_name="apollo_gemma4_desktop",
                model_id="apollo-gemma-4-e4b-q4km",
                transport="remote_http",
                score_plan=valid_plan,
                latency_ms=30.0,
                details={},
            )
        ]
    )
    planner_fb = ApolloNeuralPlanner(cfg, runtime_factory=lambda _c: rt_no_macros)  # type: ignore[arg-type]
    outcome_fb = planner_fb.plan_score(
        request_id="np-2",
        prompt="silky portamento g-funk lead",
        genre="g_funk",
    )
    assert outcome_fb.score_plan is not None
    ScorePlanV1.model_validate(outcome_fb.score_plan)
    fb_sm = validate_synth_macros(outcome_fb.diagnostics["synth_macros"])
    lead_tracks = [t for t in fb_sm.tracks if t.track_ref.role == "lead"]
    assert lead_tracks and lead_tracks[0].preset == "analog:gfunk_whine_lead"
    assert lead_tracks[0].macros["glide"] >= 0.55


# ---------------------------------------------------------------------------
# 3. Worker ContextVar Binding & OSC `/complete` Serialization
# ---------------------------------------------------------------------------


def test_worker_wraps_run_generation_with_custom_motifs_and_attaches_result_metadata(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    import main as main_mod

    observed_motifs_during_run: List[Optional[Dict[str, Any]]] = []

    def _fake_run_generation(**kwargs: Any) -> Dict[str, Any]:
        observed_motifs_during_run.append(get_active_custom_motifs())
        return {
            "midi": str(tmp_path / "song.mid"),
            "audio": str(tmp_path / "song.wav"),
            "bpm": 92,
            "key": "G",
            "genre": "g_funk",
            "sections": [{"name": "Verse 1", "type": "verse", "bars": 4}],
        }

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)

    done_evt = threading.Event()
    results_box: List[GenerationResult] = []

    def _on_complete(res: GenerationResult) -> None:
        results_box.append(res)
        done_evt.set()

    worker = GenerationWorker(
        completion_callback=_on_complete,
        neural_planner=ApolloNeuralPlanner(NeuralPlannerConfig(mode="off")),
    )
    try:
        worker.submit(
            GenerationRequest(
                request_id="w-s11-acp",
                prompt="silky portamento g-funk lead",
                genre="g_funk",
                output_dir=str(tmp_path),
                score_plan=_sample_score_plan(),
                options={
                    "custom_motifs": _sample_valid_custom_motifs(),
                    "synth_macros": _sample_valid_synth_macros(),
                },
            )
        )
        assert done_evt.wait(timeout=5.0)
        assert len(results_box) == 1
        res = results_box[0]
        assert res.success is True

        # ContextVar was active strictly inside run_generation and cleanly reset afterward
        assert len(observed_motifs_during_run) == 1
        assert observed_motifs_during_run[0] is not None
        assert observed_motifs_during_run[0]["schema_version"] == "custom_motifs_v1"
        assert get_active_custom_motifs() is None

        # Result carries synth_macros & motif_diagnostics both in metadata and top-level to_dict()
        assert res.synth_macros is not None
        assert res.metadata["synth_macros"]["schema_version"] == "synth_macros_v1"
        assert res.metadata["motif_diagnostics"]["accepted_roles"] == ["lead", "bass"]
        d = res.to_dict()
        assert d["schema_version"] == SCHEMA_VERSION
        assert d["synth_macros"]["schema_version"] == "synth_macros_v1"
        assert d["motif_diagnostics"]["accepted_roles"] == ["lead", "bass"]
    finally:
        worker.shutdown(wait=True)


def test_osc_complete_payload_serializes_synth_macros_and_motif_diagnostics() -> None:
    server = MusicGenOSCServer(config=ServerConfig(verbose=False))
    sent_messages: List[tuple[str, tuple[Any, ...]]] = []
    server._send_message = lambda address, *args: sent_messages.append((address, args))  # type: ignore[method-assign]

    sm = _sample_valid_synth_macros()
    md = {
        "accepted_roles": ["lead", "bass"],
        "fallback_roles": [],
        "repaired_events_count": 0,
        "preserved_passing_tones_count": 1,
    }
    res = GenerationResult(
        task_id="t-osc-11",
        request_id="req-osc-11",
        success=True,
        midi_path="/tmp/test.mid",
        audio_path="/tmp/test.wav",
        metadata={
            "bpm": 92,
            "key": "G",
            "genre": "g_funk",
            "synth_macros": sm,
            "motif_diagnostics": md,
        },
        synth_macros=sm,
        motif_diagnostics=md,
    )

    server._on_generation_complete(res)

    assert len(sent_messages) == 1
    addr, args = sent_messages[0]
    assert addr == OSCAddresses.COMPLETE
    payload = json.loads(args[0])
    assert payload["schema_version"] == SCHEMA_VERSION
    assert validate_synth_macros(payload["synth_macros"]).tracks[0].preset == "analog:gfunk_whine_lead"
    assert payload["motif_diagnostics"] == md
    assert payload["metadata"]["synth_macros"]["schema_version"] == "synth_macros_v1"
    assert payload["metadata"]["motif_diagnostics"] == md

    # Backward compatibility: result without sidecars omits top-level synth_macros / motif_diagnostics
    sent_messages.clear()
    bare_res = GenerationResult(
        task_id="t-osc-legacy",
        request_id="req-osc-legacy",
        success=True,
        midi_path="/tmp/legacy.mid",
    )
    server._on_generation_complete(bare_res)
    legacy_payload = json.loads(sent_messages[0][1][0])
    assert legacy_payload["schema_version"] == SCHEMA_VERSION
    assert "synth_macros" not in legacy_payload
    assert "motif_diagnostics" not in legacy_payload


def test_osc_handle_generate_forwards_top_level_custom_motifs_and_synth_macros() -> None:
    captured_requests: List[GenerationRequest] = []

    class _CapturingWorker:
        def is_busy(self) -> bool:
            return False

        def submit(self, req: GenerationRequest) -> str:
            captured_requests.append(req)
            return "task-s11-osc"

    server = MusicGenOSCServer(
        config=ServerConfig(verbose=False),
        worker=_CapturingWorker(),  # type: ignore[arg-type]
    )
    server._send_message = lambda *_args: None  # type: ignore[method-assign]

    gen_payload = {
        "request_id": "req-gen-11",
        "schema_version": SCHEMA_VERSION,
        "prompt": "silky portamento g-funk lead",
        "genre": "g_funk",
        "custom_motifs": _sample_valid_custom_motifs(),
        "synth_macros": _sample_valid_synth_macros(),
    }
    server._handle_generate(OSCAddresses.GENERATE, json.dumps(gen_payload))

    assert len(captured_requests) == 1
    req = captured_requests[0]
    assert req.options["custom_motifs"]["schema_version"] == "custom_motifs_v1"
    assert req.options["synth_macros"]["schema_version"] == "synth_macros_v1"


# ---------------------------------------------------------------------------
# 4. Slice 11.1 — Prompt-Driven Local Motifs & Clean Funk/G-Funk Drive Staging
# ---------------------------------------------------------------------------


def _motif_by_role(payload: Dict[str, Any], role: str) -> Dict[str, Any]:
    for m in payload["motifs"]:
        if m["role"] == role:
            return m
    raise AssertionError(f"Role {role!r} missing from motifs")


def _events_signature(motif: Dict[str, Any]) -> List[tuple[Any, ...]]:
    return [
        (
            round(float(e["beat"]), 3),
            round(float(e["duration"]), 3),
            e.get("scale_degree"),
            e.get("midi_note"),
            e.get("articulation"),
        )
        for e in motif["events"]
    ]


def _rest_ratio_of_motif(motif: Dict[str, Any]) -> float:
    total_beats = float(motif["bars"]) * 4.0
    intervals = sorted(
        (max(0.0, float(e["beat"])), min(total_beats, float(e["beat"]) + float(e["duration"])))
        for e in motif["events"]
    )
    if not intervals:
        return 1.0
    merged: List[List[float]] = [[intervals[0][0], intervals[0][1]]]
    for s, e in intervals[1:]:
        if s <= merged[-1][1] + 1e-6:
            merged[-1][1] = max(merged[-1][1], e)
        else:
            merged.append([s, e])
    covered = sum(e - s for s, e in merged)
    return max(0.0, 1.0 - covered / total_beats)


def test_synthesize_prompt_driven_motifs_distinct_valid_and_keyword_responsive() -> None:
    chords = ["Gm7", "Cm7", "EbMaj7", "D7"]
    p_silky = "dusty warm late-night G-Funk with silky portamento whine lead"
    p_bouncy = "upbeat bouncy classic G-Funk party anthem"
    p_dark = "dark moody cinematic G-Funk noir"
    p_blank = ""

    cm_silky = synthesize_prompt_driven_motifs(
        p_silky, "g_funk", key="G", mode="minor", chord_symbols=chords, seed=42
    )
    cm_silky_again = synthesize_prompt_driven_motifs(
        p_silky, "g_funk", key="G", mode="minor", chord_symbols=chords, seed=42
    )
    cm_bouncy = synthesize_prompt_driven_motifs(
        p_bouncy, "g_funk", key="G", mode="minor", chord_symbols=chords, seed=42
    )
    cm_dark = synthesize_prompt_driven_motifs(
        p_dark, "g_funk", key="G", mode="minor", chord_symbols=chords, seed=42
    )
    cm_blank = synthesize_prompt_driven_motifs(
        p_blank, "g_funk", key="G", mode="minor", chord_symbols=chords, seed=42
    )

    m_silky = validate_custom_motifs(cm_silky)
    m_silky_again = validate_custom_motifs(cm_silky_again)
    m_bouncy = validate_custom_motifs(cm_bouncy)
    m_dark = validate_custom_motifs(cm_dark)
    m_blank = validate_custom_motifs(cm_blank)

    # Strict determinism for identical inputs
    assert m_silky.canonical_hash() == m_silky_again.canonical_hash()

    # All 4 prompts produce strictly distinct hashes AND distinct lead/bass/keys events
    hashes = {
        m_silky.canonical_hash(),
        m_bouncy.canonical_hash(),
        m_dark.canonical_hash(),
        m_blank.canonical_hash(),
    }
    assert len(hashes) == 4

    for cm in (cm_silky, cm_bouncy, cm_dark, cm_blank):
        roles = [m["role"] for m in cm["motifs"]]
        assert roles == ["lead", "bass", "keys"]
        for m in cm["motifs"]:
            assert m["source"] == "ai"
            assert m["bars"] in (2, 4)
            assert len(m["events"]) >= 3

    for role in ("lead", "bass", "keys"):
        assert _events_signature(_motif_by_role(cm_silky, role)) != _events_signature(
            _motif_by_role(cm_bouncy, role)
        )
        assert _events_signature(_motif_by_role(cm_silky, role)) != _events_signature(
            _motif_by_role(cm_blank, role)
        )
        assert _events_signature(_motif_by_role(cm_bouncy, role)) != _events_signature(
            _motif_by_role(cm_blank, role)
        )

    # Silky portamento + late-night dusty: glide articulations, >=30% (and 40-55%) breathing rest, soft velocities
    silky_lead = _motif_by_role(cm_silky, "lead")
    silky_arts = [e["articulation"] for e in silky_lead["events"]]
    assert "glide" in silky_arts
    silky_rest = _rest_ratio_of_motif(silky_lead)
    assert 0.38 <= silky_rest <= 0.56
    assert all(68 <= int(e["velocity"]) <= 86 for e in silky_lead["events"])

    # Bouncy party anthem: punchy accented/staccato rhythms, higher velocities than late-night silky
    bouncy_lead = _motif_by_role(cm_bouncy, "lead")
    bouncy_bass = _motif_by_role(cm_bouncy, "bass")
    assert any(e["articulation"] in ("accent", "staccato") for e in bouncy_lead["events"])
    assert any(e["articulation"] == "staccato" for e in bouncy_bass["events"])
    mean_silky_vel = sum(int(e["velocity"]) for e in silky_lead["events"]) / len(silky_lead["events"])
    mean_bouncy_vel = sum(int(e["velocity"]) for e in bouncy_lead["events"]) / len(bouncy_lead["events"])
    assert mean_bouncy_vel > mean_silky_vel + 8.0

    # Dark moody cinematic: dramatic rests >= 42% and off-beat chromatic b2 tension preserved
    dark_lead = _motif_by_role(cm_dark, "lead")
    assert _rest_ratio_of_motif(dark_lead) >= 0.42
    assert any(e.get("midi_note") is not None for e in dark_lead["events"])


def test_worker_resolve_coproducer_sidecars_populates_apollo_local_and_prioritizes_acp() -> None:
    worker = GenerationWorker(neural_planner=ApolloNeuralPlanner(NeuralPlannerConfig(mode="off")))
    try:
        plan = _sample_score_plan()

        # 1) Apollo Local (empty options & empty neural_diag): populates verified prompt-driven motifs!
        req_silky = GenerationRequest(
            request_id="s111-local-1",
            prompt="dusty warm late-night G-Funk with silky portamento whine lead",
            genre="g_funk",
            key="G",
            mode="minor",
            options={"seed": 77},
        )
        req_bouncy = GenerationRequest(
            request_id="s111-local-2",
            prompt="upbeat bouncy classic G-Funk party anthem",
            genre="g_funk",
            key="G",
            mode="minor",
            options={"seed": 77},
        )
        cm1, sm1, diag1 = worker._resolve_coproducer_sidecars(
            req_silky,
            score_plan=plan,
            neural_diag={},
            effective_genre="g_funk",
            is_sectional_regen=False,
        )
        cm2, sm2, diag2 = worker._resolve_coproducer_sidecars(
            req_bouncy,
            score_plan=plan,
            neural_diag={},
            effective_genre="g_funk",
            is_sectional_regen=False,
        )
        assert cm1 is not None and cm2 is not None
        assert sm1 is not None and sm2 is not None
        assert diag1 is not None and diag2 is not None
        assert diag1["accepted_roles"] == ["lead", "bass", "keys"]
        assert diag2["accepted_roles"] == ["lead", "bass", "keys"]
        assert validate_custom_motifs(cm1).canonical_hash() != validate_custom_motifs(cm2).canonical_hash()
        assert any(e["articulation"] == "glide" for e in _motif_by_role(cm1, "lead")["events"])

        # 2) Blank prompt or sectional regen does not synthesize full-song motifs
        cm_blank, _, _ = worker._resolve_coproducer_sidecars(
            GenerationRequest(request_id="s111-blank", prompt="   ", genre="g_funk"),
            score_plan=plan,
            neural_diag={},
            effective_genre="g_funk",
            is_sectional_regen=False,
        )
        assert cm_blank is None

        cm_regen, _, _ = worker._resolve_coproducer_sidecars(
            req_silky,
            score_plan=plan,
            neural_diag={},
            effective_genre="g_funk",
            is_sectional_regen=True,
        )
        assert cm_regen is None

        # 3) Frontier ACP explicit options["custom_motifs"] takes strict priority over local fallback & neural_diag
        acp_motifs = _sample_valid_custom_motifs()
        req_acp = GenerationRequest(
            request_id="s111-acp",
            prompt="upbeat bouncy classic G-Funk party anthem",
            genre="g_funk",
            key="G",
            mode="minor",
            options={"custom_motifs": acp_motifs},
        )
        cm_acp, _, diag_acp = worker._resolve_coproducer_sidecars(
            req_acp,
            score_plan=plan,
            neural_diag={"custom_motifs": cm1},
            effective_genre="g_funk",
            is_sectional_regen=False,
        )
        assert cm_acp is not None and diag_acp is not None
        assert diag_acp["accepted_roles"] == ["lead", "bass"]
        assert _motif_by_role(cm_acp, "lead")["rationale"] == "West Coast gliding hook"
    finally:
        worker.shutdown(wait=True)


def test_synthesize_default_synth_macros_clean_gfunk_drive_vs_gritty_distortion() -> None:
    gfunk_tracks = [
        {"role": "drums", "instrument": "drum_kit", "name": "Drums"},
        {"role": "bass", "instrument": "moog_bass", "name": "Moog Bass"},
        {"role": "keys", "instrument": "rhodes", "name": "Rhodes"},
        {"role": "lead", "instrument": "whine_lead", "name": "Whine Lead"},
        {"role": "pad", "instrument": "warm_pad", "name": "Warm Pad"},
    ]
    gfunk_sm = synthesize_default_synth_macros(
        "dusty warm late-night G-Funk with silky portamento whine lead and wide space",
        "g_funk",
        gfunk_tracks,
    )
    gfunk_model = validate_synth_macros(gfunk_sm)
    by_role = {t.track_ref.role: t for t in gfunk_model.tracks}

    # Zero fuzz on clean dusty/warm G-Funk tracks!
    assert by_role["keys"].macros["drive"] <= 0.24
    assert by_role["lead"].macros["drive"] <= 0.24
    assert by_role["pad"].macros["drive"] <= 0.24
    assert by_role["bass"].macros["drive"] <= 0.28
    assert by_role["drums"].macros["drive"] <= 0.28
    # Musical warmth, glide, and wide space still actively shaped
    assert by_role["keys"].macros["tone"] < 0.45
    assert by_role["keys"].macros["space"] >= 0.45
    assert by_role["lead"].macros["glide"] >= 0.55

    # Explicit distortion keywords unlock high drive cleanly!
    gritty_sm = synthesize_default_synth_macros(
        "gritty distorted overdrive fuzz bass",
        "funk",
        [
            {"role": "bass", "instrument": "moog_bass", "name": "Fuzz Bass"},
            {"role": "keys", "instrument": "rhodes", "name": "Dirty Rhodes"},
        ],
    )
    gritty_model = validate_synth_macros(gritty_sm)
    gritty_by_role = {t.track_ref.role: t for t in gritty_model.tracks}
    assert 0.45 <= gritty_by_role["bass"].macros["drive"] <= 0.75
    assert 0.45 <= gritty_by_role["keys"].macros["drive"] <= 0.75

