"""
Slice 6 Pillar C Tests:
1. Local versioned GGUF checkpoint registry (promotion verdict gate, SHA-256 check,
   previous_stable rotation, 1-click manual rollback, rolling 25-turn auto-rollback watchdog)
2. Strictly opt-in local-only Frontier distillation harvester (opt-in OFF default,
   per-provider ToS allowlist, daily budget cap, G_hard & R_det >= 0.85 gates,
   zero-PII scrubbing, deduplication, atomic JSONL persistence)
3. Neural runtime additive active-checkpoint resolution & local schema watchdog wiring
4. All 5 additive SCHEMA_VERSION = 1 JSON-RPC methods in AgentBridgeRegistry +
   strictly opt-in Frontier harvest hook on author_score_plan + verify_score_plan_and_midi
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Dict, List

import mido
import pytest

from apollo_colab_kit.eval_gate import GateResultV1, PromotionVerdictV1
from apollo_colab_kit.schemas.rsi_records import VerifierDiagnosticV1

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime.contracts import (
    AgencyMode,
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    TokenUsageRecord,
)
from multimodal_gen.agent_runtime.frontier_harvester import (
    harvest_frontier_generation,
    load_frontier_harvest_records,
    strip_pii_tokens,
)
from multimodal_gen.agent_runtime.model_registry import (
    CheckpointPromotionError,
    ModelCheckpointRegistry,
    compute_file_sha256,
    get_active_checkpoint_path,
    get_registry_status,
    promote_checkpoint,
    record_local_turn_outcome,
    rollback_checkpoint,
)
from multimodal_gen.agent_runtime.settings import RsiSettingsConfig
from multimodal_gen.agent_runtime.usage import AgentUsageTracker
from multimodal_gen.synthesizers.neural_runtime import (
    LocalGGUFNeuralAdapter,
    NeuralBackendConfig,
    NeuralGenerationRequest,
)


# =============================================================================
# Test Helpers
# =============================================================================


def _make_verdict(
    *,
    approved: bool,
    candidate_version: str = "1.0.0",
    candidate_sha256: str = "0" * 64,
    baseline_version: str = "0.9.0",
) -> PromotionVerdictV1:
    gates = {
        "golden_regression": GateResultV1(gate_id="golden_regression", passed=approved),
        "long_tail_genre": GateResultV1(gate_id="long_tail_genre", passed=approved),
        "diversity_anti_collapse": GateResultV1(gate_id="diversity_anti_collapse", passed=True),
        "runtime_contract": GateResultV1(gate_id="runtime_contract", passed=True),
    }
    return PromotionVerdictV1(
        approved=approved,
        candidate_version=candidate_version,
        candidate_sha256=candidate_sha256,
        baseline_version=baseline_version,
        gates=gates,
        blocking_reasons=[] if approved else ["gate_failed: golden_regression"],
        summary_metrics={"mean_r_det": 0.91 if approved else 0.52, "p95_latency_ms": 1100.0},
        recommended_action="promote" if approved else "reject",
    )


def _valid_score_plan(
    prompt: str = "Laid back sunlit west coast synth groove with warm rhodes at 92 BPM in A minor",
    genre: str = "g_funk",
) -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": prompt,
        "bpm": 92.0,
        "key": "A",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": genre,
        "duration_bars": 16,
        "sections": [
            {"name": "intro", "type": "intro", "bars": 4, "energy": 0.35, "tension": 0.25},
            {"name": "verse", "type": "verse", "bars": 8, "energy": 0.72, "tension": 0.65},
            {"name": "chorus", "type": "chorus", "bars": 4, "energy": 0.90, "tension": 0.82},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Am7"},
            {"bar": 5, "chord": "D9"},
            {"bar": 9, "chord": "Am7"},
            {"bar": 13, "chord": "G7"},
        ],
        "tracks": [
            {"role": "drums", "instrument": "kick", "pattern_hint": "boom_clap_pocket"},
            {"role": "bass", "instrument": "synth_bass", "pattern_hint": "west_coast_bounce"},
            {"role": "keys", "instrument": "rhodes", "pattern_hint": "pfunk_skank"},
            {"role": "lead", "instrument": "whine_lead", "pattern_hint": "whine"},
        ],
    }


def _write_minimal_midi(path: Path, bpm: int = 94) -> Path:
    mid = mido.MidiFile(ticks_per_beat=480)
    tempo_track = mido.MidiTrack()
    tempo_track.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(bpm), time=0))
    tempo_track.append(mido.MetaMessage("time_signature", numerator=4, denominator=4, time=0))
    mid.tracks.append(tempo_track)

    drum_track = mido.MidiTrack()
    drum_track.append(mido.MetaMessage("track_name", name="Drums", time=0))
    for bar in range(4):
        for beat in range(4):
            note = 36 if beat in (0, 2) else 38
            drum_track.append(mido.Message("note_on", channel=9, note=note, velocity=100, time=0))
            drum_track.append(mido.Message("note_off", channel=9, note=note, velocity=0, time=480))
    mid.tracks.append(drum_track)

    bass_track = mido.MidiTrack()
    bass_track.append(mido.MetaMessage("track_name", name="Bass", time=0))
    bass_track.append(mido.Message("program_change", channel=1, program=38, time=0))
    for note in (45, 45, 50, 48, 45, 45, 43, 45):
        bass_track.append(mido.Message("note_on", channel=1, note=note, velocity=95, time=0))
        bass_track.append(mido.Message("note_off", channel=1, note=note, velocity=0, time=960))
    mid.tracks.append(bass_track)

    keys_track = mido.MidiTrack()
    keys_track.append(mido.MetaMessage("track_name", name="Rhodes", time=0))
    keys_track.append(mido.Message("program_change", channel=2, program=4, time=0))
    for chord in ((57, 60, 64, 67), (62, 66, 69, 72), (57, 60, 64, 67), (55, 59, 62, 65)):
        for n in chord:
            keys_track.append(mido.Message("note_on", channel=2, note=n, velocity=80, time=0))
        for idx, n in enumerate(chord):
            keys_track.append(mido.Message("note_off", channel=2, note=n, velocity=0, time=1920 if idx == 0 else 0))
    mid.tracks.append(keys_track)

    path.parent.mkdir(parents=True, exist_ok=True)
    mid.save(str(path))
    return path


class _MockFrontierAdapter(AgentProviderAdapter):
    """Deterministic Frontier BYOK adapter emitting author_score_plan + verify_score_plan_and_midi."""

    driver_kind = "byok_http"
    provider_preset = "gemini_api"
    transport = "byok_http"
    auth_mode = "api_key"
    requires_api_key = True

    def __init__(self, provider_id: str, plan: Dict[str, Any]) -> None:
        self.provider_id = provider_id
        self.display_name = f"Mock {provider_id}"
        self.acp_host_id = provider_id
        self.model_id = "gemini-2.5-pro"
        self._plan = plan

    def is_available(self) -> bool:
        return True

    def status_detail(self) -> str:
        return "Ready (Mock Frontier BYOK)"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id=self.provider_id,
            actual_model_id=self.model_id,
            fallback_used=False,
            agency_mode=request.agency_mode,
            reply_text="Authored and verified your west coast groove.",
            daw_actions=[
                {
                    "action_id": "daw_1",
                    "tool_name": "author_score_plan",
                    "category": "planning",
                    "target": "g_funk",
                    "summary": "Author ScorePlan",
                    "params": {
                        "prompt": self._plan["prompt"],
                        "genre": self._plan["genre"],
                        "bpm": self._plan["bpm"],
                        "key": self._plan["key"],
                        "mode": self._plan["mode"],
                        "duration_bars": self._plan["duration_bars"],
                    },
                },
                {
                    "action_id": "daw_2",
                    "tool_name": "verify_score_plan_and_midi",
                    "category": "analysis",
                    "target": "g_funk",
                    "summary": "Verify ScorePlan",
                    "params": {
                        "genre": self._plan["genre"],
                    },
                },
            ],
            usage=TokenUsageRecord(
                provider_id=self.provider_id,
                acp_host_id=self.provider_id,
                model_id=self.model_id,
                input_tokens=400,
                output_tokens=300,
                total_tokens=700,
                estimated_cost_usd=0.01,
            ),
            status="ok",
        )


# =============================================================================
# 1. Model Registry: Promotion, SHA-256 Verification, Rollback & 25-Turn Watchdog
# =============================================================================


def test_checkpoint_promotion_rejects_failed_verdict_and_sha_mismatch(tmp_path: Path):
    reg_path = tmp_path / "checkpoints" / "registry.json"
    gguf = tmp_path / "gemma4_v1.gguf"
    gguf.write_bytes(b"GGUF-V1-WEIGHTS")
    actual_sha = compute_file_sha256(gguf)

    # 1. Rejects failed PromotionVerdictV1
    failed_verdict = _make_verdict(approved=False, candidate_version="1.0.0", candidate_sha256=actual_sha)
    with pytest.raises(CheckpointPromotionError, match="not approved"):
        promote_checkpoint("1.0.0", gguf, failed_verdict, registry_path=reg_path)
    assert get_active_checkpoint_path(registry_path=reg_path) is None

    # 2. Rejects failed verdict dict
    with pytest.raises(CheckpointPromotionError, match="not approved"):
        promote_checkpoint("1.0.0", gguf, {"approved": False}, registry_path=reg_path)

    # 3. Rejects SHA-256 mismatch
    passing_verdict = _make_verdict(approved=True, candidate_version="1.0.0", candidate_sha256=actual_sha)
    with pytest.raises(CheckpointPromotionError, match="SHA-256 mismatch"):
        promote_checkpoint(
            "1.0.0",
            gguf,
            passing_verdict,
            expected_sha256="f" * 64,
            registry_path=reg_path,
        )

    # 4. Rejects missing file
    with pytest.raises(CheckpointPromotionError, match="does not exist"):
        promote_checkpoint("1.0.0", tmp_path / "missing.gguf", passing_verdict, registry_path=reg_path)

    # 5. Promotes cleanly with passing verdict & exact SHA-256
    res = promote_checkpoint(
        "1.0.0",
        gguf,
        passing_verdict,
        base_model="gemma4",
        expected_sha256=actual_sha,
        registry_path=reg_path,
    )
    assert res["promoted"] is True
    assert res["version"] == "1.0.0"
    assert res["sha256"] == actual_sha
    assert Path(get_active_checkpoint_path(registry_path=reg_path) or "") == gguf.resolve()


def test_checkpoint_manual_rollback_and_previous_stable_pointer(tmp_path: Path):
    reg_path = tmp_path / "registry.json"
    v1_file = tmp_path / "gemma4_v1.gguf"
    v2_file = tmp_path / "gemma4_v2.gguf"
    v1_file.write_bytes(b"GGUF-V1")
    v2_file.write_bytes(b"GGUF-V2")
    sha1 = compute_file_sha256(v1_file)
    sha2 = compute_file_sha256(v2_file)

    promote_checkpoint("1.0.0", v1_file, _make_verdict(approved=True, candidate_version="1.0.0", candidate_sha256=sha1), registry_path=reg_path)
    # No previous_stable yet -> manual rollback reports cleanly
    no_prev = rollback_checkpoint(reason="manual", registry_path=reg_path)
    assert no_prev["rolled_back"] is False
    assert no_prev["reason"] == "no_previous_stable_checkpoint"

    # Promote v2 -> v1 becomes previous_stable
    res2 = promote_checkpoint("1.1.0", v2_file, _make_verdict(approved=True, candidate_version="1.1.0", candidate_sha256=sha2), registry_path=reg_path)
    assert res2["previous_stable_version"] == "1.0.0"
    assert Path(get_active_checkpoint_path(registry_path=reg_path) or "") == v2_file.resolve()

    # 1-click manual rollback restores v1
    rb = rollback_checkpoint(reason="manual_user_click", registry_path=reg_path)
    assert rb["rolled_back"] is True
    assert rb["from_version"] == "1.1.0"
    assert rb["restored_version"] == "1.0.0"
    assert Path(get_active_checkpoint_path(registry_path=reg_path) or "") == v1_file.resolve()

    status = get_registry_status(registry_path=reg_path)
    assert status["active_version"] == "1.0.0"
    assert len(status["rollback_history"]) == 1
    assert status["rollback_history"][0]["reason"] == "manual_user_click"
    assert status["rollback_history"][0]["trigger"] == "manual"
    by_ver = {c["version"]: c for c in status["checkpoints"]}
    assert by_ver["1.0.0"]["status"] == "active"
    assert by_ver["1.1.0"]["status"] == "rolled_back"


def test_rolling_25_turn_watchdog_auto_rollback_on_over_2_percent_failure(tmp_path: Path):
    reg_path = tmp_path / "registry.json"
    v1_file = tmp_path / "gemma4_v1.gguf"
    v2_file = tmp_path / "gemma4_v2.gguf"
    v1_file.write_bytes(b"GGUF-STABLE-V1")
    v2_file.write_bytes(b"GGUF-CANDIDATE-V2")
    sha1 = compute_file_sha256(v1_file)
    sha2 = compute_file_sha256(v2_file)

    reg = ModelCheckpointRegistry(registry_path=reg_path)
    reg.promote_checkpoint("1.0.0", v1_file, _make_verdict(approved=True, candidate_version="1.0.0", candidate_sha256=sha1))
    reg.promote_checkpoint("1.1.0", v2_file, _make_verdict(approved=True, candidate_version="1.1.0", candidate_sha256=sha2))

    # 25 consecutive valid turns stay at 0% failure rate -> no rollback
    for idx in range(25):
        out = record_local_turn_outcome(True, turn_id=f"ok_{idx}", registry_path=reg_path)
        assert out["auto_rolled_back"] is False
        assert out["failure_rate"] == 0.0

    # 1 schema failure pushes rolling 25-turn failure rate to 1/25 = 4% > 2% -> auto-rollback!
    trip = record_local_turn_outcome(False, turn_id="bad_26", registry_path=reg_path)
    assert trip["auto_rolled_back"] is True
    assert trip["failure_rate"] == pytest.approx(0.04, abs=1e-6)
    assert trip["restored_version"] == "1.0.0"
    assert "auto_rollback_schema_failure_rate_exceeded" in trip["reason"]
    assert Path(get_active_checkpoint_path(registry_path=reg_path) or "") == v1_file.resolve()

    # Early-trip test: promoting v3 and failing on the VERY FIRST turn (1/25 = 0.04 > 0.02)
    # immediately auto-rolls back without bleeding 24 additional failed turns!
    v3_file = tmp_path / "gemma4_v3.gguf"
    v3_file.write_bytes(b"GGUF-BROKEN-V3")
    sha3 = compute_file_sha256(v3_file)
    promote_checkpoint("1.2.0", v3_file, _make_verdict(approved=True, candidate_version="1.2.0", candidate_sha256=sha3), registry_path=reg_path)

    early = record_local_turn_outcome(False, turn_id="early_bad_1", registry_path=reg_path)
    assert early["auto_rolled_back"] is True
    assert early["restored_version"] == "1.0.0"
    assert early["failure_rate"] == pytest.approx(0.04, abs=1e-6)
    assert Path(get_active_checkpoint_path(registry_path=reg_path) or "") == v1_file.resolve()


# =============================================================================
# 2. Strictly Opt-In Zero-PII Frontier Distillation Harvester
# =============================================================================


def test_frontier_harvester_opt_in_allowlist_budget_and_verifier_gates(tmp_path: Path):
    harvest_path = tmp_path / "rsi" / "frontier_harvest.jsonl"
    usage_tracker = AgentUsageTracker(storage_path=tmp_path / "agent_usage.json")
    plan = _valid_score_plan()
    passing_diag = VerifierDiagnosticV1(
        genre_id="g_funk",
        genre_pack_resolved=True,
        hard_gate_passed=True,
        composite_reward=0.91,
    )

    # 1. Default settings (opt-in OFF) -> immediately refuses, writes nothing
    default_cfg = RsiSettingsConfig()
    assert default_cfg.rsi_frontier_distill_opt_in is False
    res_off = harvest_frontier_generation(
        "gemini_api",
        plan["prompt"],
        plan,
        passing_diag,
        settings=default_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
    )
    assert res_off == {"harvested": False, "reason": "opt_in_disabled"}
    assert not harvest_path.exists()

    # 2. Opt-in ON, but provider NOT in ToS allowlist -> refuses
    no_allow_cfg = RsiSettingsConfig(
        rsi_frontier_distill_opt_in=True,
        rsi_distill_provider_allowlist={"anthropic_api": False},
    )
    res_unlisted = harvest_frontier_generation(
        "gemini_api",
        plan["prompt"],
        plan,
        passing_diag,
        settings=no_allow_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
    )
    assert res_unlisted["harvested"] is False
    assert res_unlisted["reason"] == "provider_not_allowlisted"
    assert not harvest_path.exists()

    # 3. Opt-in ON + provider allowlisted, but G_hard == 0 -> refuses
    allow_cfg = RsiSettingsConfig(
        rsi_frontier_distill_opt_in=True,
        rsi_distill_provider_allowlist={"gemini_api": True},
        rsi_daily_usd_cap=1.0,
        rsi_daily_token_cap=50_000,
    )
    bad_gate_diag = VerifierDiagnosticV1(
        genre_id="g_funk",
        hard_gate_passed=False,
        composite_reward=0.95,
    )
    res_gate = harvest_frontier_generation(
        "gemini_api",
        plan["prompt"],
        plan,
        bad_gate_diag,
        settings=allow_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
    )
    assert res_gate["harvested"] is False
    assert res_gate["reason"] == "hard_gate_failed"

    # 4. Opt-in ON + allowlisted + G_hard == 1, but R_det < 0.85 -> refuses
    low_reward_diag = VerifierDiagnosticV1(
        genre_id="g_funk",
        hard_gate_passed=True,
        composite_reward=0.84,
    )
    res_low = harvest_frontier_generation(
        "gemini_api",
        plan["prompt"],
        plan,
        low_reward_diag,
        settings=allow_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
    )
    assert res_low["harvested"] is False
    assert res_low["reason"] == "reward_below_threshold"

    # 5. Opt-in ON + allowlisted + R_det >= 0.85 + PII in prompt -> strips PII & harvests!
    pii_prompt = (
        "Contact producer@example.com about C:\\Users\\tay\\Desktop\\ref.wav and "
        "/Users/tay/session.mid using sk-live1234567890abcd for a warm g-funk beat at 92 BPM"
    )
    pii_plan = _valid_score_plan(prompt=pii_prompt)
    pii_plan["request_id"] = "user-secret-session-42"

    res_ok = harvest_frontier_generation(
        "gemini_api",
        pii_prompt,
        pii_plan,
        passing_diag,
        settings=allow_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
    )
    assert res_ok["harvested"] is True
    assert res_ok["record"]["source"] == "frontier_teacher"
    assert res_ok["record"]["synthetic_depth"] == 1
    assert res_ok["record"]["r_det"] == pytest.approx(0.91, abs=1e-6)
    saved_blob = harvest_path.read_text(encoding="utf-8")
    assert "producer@example.com" not in saved_blob
    assert "C:\\Users\\tay" not in saved_blob
    assert "/Users/tay" not in saved_blob
    assert "sk-live1234567890abcd" not in saved_blob
    assert "user-secret-session-42" not in saved_blob
    assert "warm g-funk beat at 92 BPM" in saved_blob

    # 6. Duplicate normalized prompt + structural plan hash is deduplicated
    res_dup = harvest_frontier_generation(
        "gemini_api",
        pii_prompt.upper() + "   ",
        pii_plan,
        passing_diag,
        settings=allow_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
    )
    assert res_dup["harvested"] is False
    assert res_dup["reason"] == "duplicate_record"
    assert len(load_frontier_harvest_records(harvest_path)) == 1

    # 7. Daily budget cap exceeded -> refuses
    usage_tracker.record_rsi_repair_usage("gemini_api", 1.0, 5_000)
    res_budget = harvest_frontier_generation(
        "gemini_api",
        "Brand new ethio jazz horn groove in D minor",
        _valid_score_plan(prompt="Brand new ethio jazz horn groove in D minor", genre="ethio_jazz"),
        passing_diag,
        settings=allow_cfg,
        usage_tracker=usage_tracker,
        harvest_path=harvest_path,
        estimated_usd=0.05,
    )
    assert res_budget["harvested"] is False
    assert "daily_budget_exceeded" in res_budget["reason"]
    assert strip_pii_tokens("Email a@b.com at https://secret.local/x") == "Email at"


# =============================================================================
# 3. Neural Runtime Active Checkpoint Resolution & Watchdog Auto-Rollback
# =============================================================================


def test_neural_runtime_active_checkpoint_resolution_and_watchdog_rollback(tmp_path: Path):
    reg_path = tmp_path / "models" / "checkpoints" / "registry.json"
    v1_gguf = tmp_path / "gemma4_v1.gguf"
    v2_gguf = tmp_path / "gemma4_v2.gguf"
    v1_gguf.write_bytes(b"GGUF-V1")
    v2_gguf.write_bytes(b"GGUF-V2")

    # Empty registry + model_path=None falls back seamlessly to missing_model_path
    cfg = NeuralBackendConfig(
        backend_name="gemma4_gguf",
        transport="local_gguf",
        enabled=True,
        model_path=None,
    )
    loaded_paths: List[str] = []

    class _ModeSwitchingLlama:
        def __init__(self, model_path: str) -> None:
            self.model_path = model_path
            loaded_paths.append(model_path)

        def create_chat_completion(self, **kwargs: Any) -> Dict[str, Any]:
            # v2 emits invalid schema JSON; v1 emits valid ScorePlanV1 JSON!
            if Path(self.model_path).name == "gemma4_v2.gguf":
                content = json.dumps({"schema_version": "score_plan_v1", "bogus_invalid_key": True})
            else:
                content = json.dumps(_valid_score_plan())
            return {
                "choices": [{"message": {"content": content}}],
                "usage": {"prompt_tokens": 40, "completion_tokens": 90},
            }

    empty_adapter = LocalGGUFNeuralAdapter(cfg, llama_factory=_ModeSwitchingLlama, registry_path=reg_path)
    assert empty_adapter.probe().skip_reason == "missing_model_path"
    assert empty_adapter.probe().details["can_generate_plan"] is False

    # Promote v1 then v2 into registry
    sha1 = compute_file_sha256(v1_gguf)
    sha2 = compute_file_sha256(v2_gguf)
    promote_checkpoint("1.0.0", v1_gguf, _make_verdict(approved=True, candidate_version="1.0.0", candidate_sha256=sha1), registry_path=reg_path)
    promote_checkpoint("1.1.0", v2_gguf, _make_verdict(approved=True, candidate_version="1.1.0", candidate_sha256=sha2), registry_path=reg_path)

    adapter = LocalGGUFNeuralAdapter(cfg, llama_factory=_ModeSwitchingLlama, registry_path=reg_path)
    probe = adapter.probe()
    assert probe.details["can_generate_plan"] is True
    assert probe.details["model_path_source"] == "checkpoint_registry"
    assert Path(probe.model_path or "") == v2_gguf.resolve()

    # Turn 1 on broken v2 fails schema validation -> watchdog auto-rolls back to v1!
    resp_fail = adapter.generate_plan(NeuralGenerationRequest(request_id="t1", prompt="G-Funk groove"))
    assert resp_fail.success is False
    assert resp_fail.skip_reason == "contract_validation_failed"
    assert resp_fail.details["watchdog"]["auto_rolled_back"] is True
    assert resp_fail.details["watchdog"]["restored_version"] == "1.0.0"

    # Turn 2 seamlessly reloads restored v1 and succeeds!
    resp_ok = adapter.generate_plan(NeuralGenerationRequest(request_id="t2", prompt="G-Funk groove"))
    assert resp_ok.success is True
    assert resp_ok.score_plan is not None
    assert Path(resp_ok.details["model_path"]) == v1_gguf.resolve()
    assert Path(loaded_paths[-1]) == v1_gguf.resolve()

    # Explicit model_path override always wins over registry
    explicit_cfg = NeuralBackendConfig(
        backend_name="gemma4_gguf",
        transport="local_gguf",
        enabled=True,
        model_path=str(v2_gguf),
    )
    explicit_adapter = LocalGGUFNeuralAdapter(explicit_cfg, llama_factory=_ModeSwitchingLlama, registry_path=reg_path)
    exp_probe = explicit_adapter.probe()
    assert exp_probe.details["model_path_source"] == "explicit_config"
    assert Path(exp_probe.model_path or "") == v2_gguf.resolve()


# =============================================================================
# 4. AgentBridgeRegistry: 5 Additive Slice 6 JSON-RPC Methods + Harvest Hook
# =============================================================================


def test_agent_bridge_five_slice6_jsonrpc_methods_and_frontier_harvest_hook(tmp_path: Path):
    bridge = AgentBridgeRegistry(config_dir=tmp_path)

    # 1. rsi/model_status (empty initial state)
    st0 = bridge.handle_jsonrpc("rsi/model_status", {})
    assert st0["schema_version"] == 1
    assert st0["status"] == "ok"
    assert st0["active_version"] is None
    assert st0["rolling_failure_rate"] == 0.0

    # 2. rsi/promote_checkpoint (rejects failing verdict, promotes passing v1 & v2)
    v1_gguf = tmp_path / "ckpt_v1.gguf"
    v2_gguf = tmp_path / "ckpt_v2.gguf"
    v1_gguf.write_bytes(b"CKPT-V1")
    v2_gguf.write_bytes(b"CKPT-V2")
    sha1 = compute_file_sha256(v1_gguf)
    sha2 = compute_file_sha256(v2_gguf)

    bad_prom = bridge.handle_jsonrpc(
        "rsi/promote_checkpoint",
        {
            "version": "1.0.0",
            "gguf_path": str(v1_gguf),
            "verdict": _make_verdict(approved=False, candidate_version="1.0.0", candidate_sha256=sha1).to_schema_dict(),
        },
    )
    assert bad_prom["schema_version"] == 1
    assert bad_prom["status"] == "error"
    assert bad_prom["promoted"] is False

    ok_prom1 = bridge.handle_jsonrpc(
        "rsi/promote_checkpoint",
        {
            "version": "1.0.0",
            "gguf_path": str(v1_gguf),
            "verdict": _make_verdict(approved=True, candidate_version="1.0.0", candidate_sha256=sha1).to_schema_dict(),
        },
    )
    assert ok_prom1["status"] == "ok"
    assert ok_prom1["promoted"] is True
    assert ok_prom1["version"] == "1.0.0"

    ok_prom2 = bridge.handle_jsonrpc(
        "rsi/promote_checkpoint",
        {
            "version": "1.1.0",
            "gguf_path": str(v2_gguf),
            "verdict": _make_verdict(approved=True, candidate_version="1.1.0", candidate_sha256=sha2).to_schema_dict(),
        },
    )
    assert ok_prom2["status"] == "ok"
    assert ok_prom2["previous_stable_version"] == "1.0.0"

    # 3. rsi/rollback_checkpoint (1-click manual rollback)
    rb = bridge.handle_jsonrpc("rsi/rollback_checkpoint", {"reason": "user_clicked_rollback"})
    assert rb["schema_version"] == 1
    assert rb["status"] == "ok"
    assert rb["rolled_back"] is True
    assert rb["restored_version"] == "1.0.0"

    st1 = bridge.handle_jsonrpc("rsi/model_status", {})
    assert st1["active_version"] == "1.0.0"
    assert len(st1["rollback_history"]) == 1

    # 4. Frontier harvest hook is strictly NO-OP when opt-in is OFF (default)
    plan = _valid_score_plan(
        prompt="Silky sunset cruise g-funk groove with talkbox flavor in G dorian at 92 BPM",
        genre="g_funk",
    )
    plan["key"] = "G"
    plan["mode"] = "dorian"
    mock_frontier = _MockFrontierAdapter("gemini_api", plan)
    bridge.register(mock_frontier)

    turn_off = bridge.handle_turn({
        "request_id": "req-off",
        "thread_id": "th-1",
        "provider_id": "gemini_api",
        "agency_mode": AgencyMode.ONE_CLICK.value,
        "message": plan["prompt"],
        "genre": "g_funk",
    })
    assert "frontier_harvest" not in turn_off
    assert not bridge.frontier_harvest_path.exists()

    # 5. rsi/set_distill_opt_in enables opt-in + allowlists gemini_api
    opt_res = bridge.handle_jsonrpc(
        "rsi/set_distill_opt_in",
        {
            "rsi_frontier_distill_opt_in": True,
            "rsi_distill_provider_allowlist": {"gemini_api": True, "anthropic_api": False},
        },
    )
    assert opt_res["schema_version"] == 1
    assert opt_res["status"] == "ok"
    assert opt_res["updated"] is True
    assert opt_res["rsi_frontier_distill_opt_in"] is True
    assert opt_res["rsi_distill_provider_allowlist"]["gemini_api"] is True

    # Now a Frontier turn with author_score_plan + verify_score_plan_and_midi harvests!
    turn_on = bridge.handle_turn({
        "request_id": "req-on",
        "thread_id": "th-1",
        "provider_id": "gemini_api",
        "agency_mode": AgencyMode.ONE_CLICK.value,
        "message": plan["prompt"],
        "genre": "g_funk",
    })
    assert "frontier_harvest" in turn_on
    assert turn_on["verifier_diagnostic"]["hard_gate_passed"] is True
    assert turn_on["verifier_diagnostic"]["composite_reward"] >= 0.85
    assert turn_on["frontier_harvest"]["harvested"] is True
    assert len(load_frontier_harvest_records(bridge.frontier_harvest_path)) == 1

    # 6. rsi/export_distill_bundle delegates to apollo_colab_kit.distill_export cleanly
    _write_minimal_midi(bridge.midi_anchor_dir / "g_funk" / "anchor_1.mid", bpm=92)
    _write_minimal_midi(bridge.midi_anchor_dir / "g_funk" / "anchor_2.mid", bpm=94)

    bundle_out_dir = tmp_path / "exported_bundle"
    exp = bridge.handle_jsonrpc(
        "rsi/export_distill_bundle",
        {
            "output_dir": str(bundle_out_dir),
        },
    )
    assert exp["schema_version"] == 1
    assert exp["status"] == "ok", f"Unexpected export error: {exp}"
    assert exp["exported"] is True
    assert exp["zero_golden_leakage_verified"] is True
    assert exp["ratios"]["human_midi_ratio"] >= 0.30
    assert exp["counts"]["human_midi"] >= 2
    assert exp["counts"]["frontier_teacher"] >= 1
    assert Path(exp["manifest_path"]).is_file()
    assert Path(exp["shard_paths"]["sft"]).is_file()
    # Ensure entire JSON-RPC payload is strictly JSON-serializable
    json.dumps(exp)
