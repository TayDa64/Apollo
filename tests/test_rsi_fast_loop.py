"""Slice 5A Pillar A Test Suite: Fast-Loop Monotonic Verify-Repair, Local Planner & Tier-B Mix Audit.

Covers:
1. Monotonic Accept / Reject Rule (G_hard, strict R_det improvement, zero individual hard-gate regressions).
2. Apollo Local policy (Best-of-N with N=2 + max 1 surgical repair pass) & ApolloNeuralPlanner wiring.
3. Frontier ACP/BYOK policy (single-shot + hard-gate-only repair + daily USD/token budget-cap downgrade to Ask/1-Click).
4. Pre-DAW ScorePlanV1 surgical fault repair (BPM, meter, key/mode fallback, mandatory/forbidden instruments,
   chord density, tension curve, section bar sums) preserving frozen score_plan.v1 contract.
5. In-DAW repair dispatcher (section_regenerator delegation with monotonic check + allowlisted DawToolExecutor <=16 micro-batch).
6. Optional offline (net=0) unkernel Wasm custom pack verifier hook.
7. Tier-B output_analyzer.py & server/worker.py GenrePack.form.mix_targets post-render WAV audit.
"""

from __future__ import annotations

import threading
import wave
from pathlib import Path
from typing import Any, Dict, List

import mido
import numpy as np
import pytest

from apollo_colab_kit.genre_packs import resolve_genre_pack
from apollo_colab_kit.schemas.rsi_records import DiagnosticFaultV1, VerifierDiagnosticV1
from apollo_colab_kit.schemas.score_plan import ScorePlanV1
from apollo_colab_kit.verifiers.rewards import evaluate_with_diagnostics

from multimodal_gen.agent_runtime.rsi_fast_loop import (
    RsiFastLoopConfig,
    RsiFastLoopEngine,
    build_in_daw_repair_dispatch,
    dispatch_in_daw_repair,
    repair_score_plan_from_diagnostic,
    run_wasm_custom_verifier,
    should_accept_repair,
)
from multimodal_gen.agent_runtime.settings import AgentSettingsStore
from multimodal_gen.agent_runtime.usage import AgentUsageTracker
from multimodal_gen.output_analyzer import (
    DrumDetection,
    GenreMatchScorer,
    OutputAnalyzer,
    OutputSpectralAnalyzer,
    SpectralFeatures,
    audit_genre_pack_mix_targets,
)
from multimodal_gen.server.config import SCHEMA_VERSION
from multimodal_gen.server.neural_planner import ApolloNeuralPlanner, NeuralPlannerConfig
from multimodal_gen.server.worker import (
    GenerationRequest,
    GenerationResult,
    GenerationWorker,
    run_post_render_audio_audit,
)
from multimodal_gen.synthesizers.neural_runtime import (
    NeuralBackendStatus,
    NeuralGenerationResponse,
    NeuralRenderResult,
    ScorePlanV1 as NeuralScorePlanV1,
)


# =============================================================================
# HELPERS
# =============================================================================


def _valid_gfunk_plan(*, bpm: float = 92.0, seed: int = 42) -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "West coast g-funk cruising beat at 92 bpm in G minor",
        "bpm": bpm,
        "key": "G",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "seed": seed,
        "duration_bars": 12,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.40, "tension": 0.28},
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.72, "tension": 0.58},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.90, "tension": 0.86},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Gm7"},
            {"bar": 3, "chord": "C7"},
            {"bar": 5, "chord": "Gm7"},
            {"bar": 7, "chord": "F7"},
            {"bar": 9, "chord": "Gm7"},
            {"bar": 11, "chord": "C7"},
        ],
        "tension_curve": [0.25, 0.30, 0.35, 0.42, 0.55, 0.60, 0.65, 0.72, 0.82, 0.88, 0.90, 0.78],
        "tracks": [
            {"role": "drums", "instrument": "drums", "density": 0.75},
            {"role": "bass", "instrument": "synth_bass", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "whine_lead", "octave": 4, "density": 0.68},
        ],
    }


def _broken_gfunk_plan() -> Dict[str, Any]:
    """Fails G_hard across multiple axes: BPM, forbidden 808_distorted, missing mandatory, 1 section, empty chords, flat tension."""
    return {
        "schema_version": "score_plan_v1",
        "prompt": "West coast g-funk beat at 92 bpm in G minor",
        "bpm": 170.0,
        "key": "C",
        "mode": "major",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "duration_bars": 16,
        "sections": [
            {"name": "Loop", "type": "verse", "bars": 4, "energy": 0.5, "tension": 0.5},
        ],
        "chord_map": [],
        "tension_curve": [0.5, 0.5, 0.5, 0.5],
        "tracks": [
            {"role": "bass", "instrument": "808_distorted", "pattern_hint": "trap_hihat_16th", "octave": 2},
        ],
    }


def _soft_warning_gfunk_plan() -> Dict[str, Any]:
    """Passes G_hard==1 (all hard gates True) but has a soft BPM drift warning (101 BPM vs 86-98, tol 8)."""
    plan = _valid_gfunk_plan(bpm=101.0)
    plan["prompt"] = "West coast g-funk cruising beat in G minor"
    return plan


def _write_test_wav(path: Path, audio: np.ndarray, sr: int = 44100) -> None:
    clipped = np.clip(audio, -1.0, 1.0)
    pcm16 = (clipped * 32767.0).astype(np.int16)
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm16.tobytes())


def _write_minimal_midi(path: Path, *, include_kick: bool = True, include_chords: bool = True) -> None:
    mf = mido.MidiFile(ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(92), time=0))
    meta.append(mido.MetaMessage("time_signature", numerator=4, denominator=4, time=0))
    meta.append(mido.MetaMessage("end_of_track", time=0))
    mf.tracks.append(meta)

    drums = mido.MidiTrack()
    drums.append(mido.MetaMessage("track_name", name="Drums", time=0))
    if include_kick:
        for bar in range(4):
            for beat in (0, 2):
                tick = bar * 1920 + beat * 480
                delta = 0 if (bar == 0 and beat == 0) else 720
                drums.append(mido.Message("note_on", channel=9, note=36, velocity=100, time=delta if tick > 0 else 0))
                drums.append(mido.Message("note_off", channel=9, note=36, velocity=0, time=240))
    drums.append(mido.MetaMessage("end_of_track", time=0))
    mf.tracks.append(drums)

    bass = mido.MidiTrack()
    bass.append(mido.MetaMessage("track_name", name="Bass", time=0))
    for bar in range(4):
        for beat in (0, 2):
            delta = 0 if (bar == 0 and beat == 0) else 480
            note = 43 if bar % 2 == 0 else 48
            bass.append(mido.Message("note_on", channel=1, note=note, velocity=95, time=delta))
            bass.append(mido.Message("note_off", channel=1, note=note, velocity=0, time=480))
    bass.append(mido.MetaMessage("end_of_track", time=0))
    mf.tracks.append(bass)

    keys = mido.MidiTrack()
    keys.append(mido.MetaMessage("track_name", name="Rhodes", time=0))
    if include_chords:
        voicings = [(55, 58, 62, 65), (60, 63, 67, 70), (55, 58, 62, 65), (53, 57, 60, 63)]
        for bar, chord in enumerate(voicings):
            for idx, p in enumerate(chord):
                keys.append(mido.Message("note_on", channel=2, note=p, velocity=80, time=0 if idx > 0 or bar == 0 else 0))
            for idx, p in enumerate(chord):
                keys.append(mido.Message("note_off", channel=2, note=p, velocity=0, time=1920 if idx == 0 else 0))
    keys.append(mido.MetaMessage("end_of_track", time=0))
    mf.tracks.append(keys)

    mf.save(str(path))


class _FakePlannerRuntime:
    def __init__(self, responses: List[NeuralGenerationResponse]) -> None:
        self._responses = responses
        self.calls: List[Any] = []

    def probe(self) -> NeuralBackendStatus:
        return NeuralBackendStatus(
            backend_name="fake_local_gguf",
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
        return NeuralRenderResult(success=False, attempted=False, backend_name="fake_local_gguf")


# =============================================================================
# 1. MONOTONIC ACCEPT / REJECT RULE
# =============================================================================


class TestMonotonicAcceptRule:
    def test_accepts_strict_improvement_without_gate_regression(self):
        before = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=False,
            composite_reward=0.25,
            hard_gates={"schema_valid": True, "non_degenerate": False, "zero_error_forbidden": True},
        )
        after = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=True,
            composite_reward=0.88,
            hard_gates={"schema_valid": True, "non_degenerate": True, "zero_error_forbidden": True},
        )
        dec = should_accept_repair(before, after)
        assert dec.accepted is True
        assert dec.reason == "monotonic_improvement"
        assert dec.reward_delta > 0.60
        assert dec.regressed_gates == []

    def test_rejects_non_improving_or_equal_reward(self):
        before = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=True,
            composite_reward=0.85,
            hard_gates={"schema_valid": True, "non_degenerate": True},
        )
        same = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=True,
            composite_reward=0.85,
            hard_gates={"schema_valid": True, "non_degenerate": True},
        )
        worse = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=True,
            composite_reward=0.79,
            hard_gates={"schema_valid": True, "non_degenerate": True},
        )
        assert should_accept_repair(before, same).accepted is False
        assert should_accept_repair(before, worse).accepted is False

    def test_rejects_overall_hard_gate_regression(self):
        before = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=True,
            composite_reward=0.70,
            hard_gates={"schema_valid": True, "non_degenerate": True},
        )
        after = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=False,
            composite_reward=0.75,
            hard_gates={"schema_valid": True, "non_degenerate": False},
        )
        dec = should_accept_repair(before, after)
        assert dec.accepted is False
        assert dec.reason == "hard_gate_regressed"

    def test_rejects_individual_passing_hard_gate_regression(self):
        before = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=False,
            composite_reward=0.20,
            hard_gates={
                "schema_valid": True,
                "non_degenerate": False,
                "zero_error_forbidden": True,
            },
        )
        after = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=False,
            composite_reward=0.24,
            hard_gates={
                "schema_valid": True,
                "non_degenerate": True,
                "zero_error_forbidden": False,  # Regressed!
            },
        )
        dec = should_accept_repair(before, after)
        assert dec.accepted is False
        assert "zero_error_forbidden" in dec.regressed_gates


# =============================================================================
# 2. PRE-DAW SCOREPLANV1 SURGICAL FAULT REPAIR
# =============================================================================


class TestPreDawScorePlanRepair:
    def test_repairs_broken_gfunk_plan_and_passes_frozen_contract(self):
        broken = _broken_gfunk_plan()
        score_before, diags_before = evaluate_with_diagnostics(broken, genre="g_funk")
        diag_before = diags_before[0]
        assert diag_before.hard_gate_passed is False
        assert score_before <= 0.25

        repaired, notes = repair_score_plan_from_diagnostic(broken, diag_before)
        # Strictly validates against frozen score_plan.v1 contract
        validated = ScorePlanV1.model_validate(repaired)
        assert validated.schema_version == "score_plan_v1"
        assert validated.bpm == 92.0
        assert validated.key == "G"
        assert validated.mode == "minor"
        assert sum(s.bars for s in validated.sections) == validated.duration_bars
        assert len(validated.sections) >= 2
        assert validated.chord_map is not None and len(validated.chord_map) >= 4
        assert validated.tension_curve is not None and len(validated.tension_curve) >= 4
        assert all(t.instrument != "808_distorted" for t in validated.tracks)
        assert notes

        score_after, diags_after = evaluate_with_diagnostics(repaired, genre="g_funk")
        diag_after = diags_after[0]
        assert diag_after.hard_gate_passed is True
        assert score_after > score_before
        assert should_accept_repair(diag_before, diag_after).accepted is True

    def test_repairs_tezeta_6_8_meter_mode_fallback_and_mandatory_instruments(self):
        broken_tezeta: Dict[str, Any] = {
            "schema_version": "score_plan_v1",
            "prompt": "Soulful tezeta ethio-jazz groove",
            "bpm": 155.0,
            "key": "A",
            "mode": "lydian",
            "time_signature": [4, 4],
            "genre": "tezeta_6_8",
            "duration_bars": 8,
            "sections": [
                {"name": "Verse", "type": "verse", "bars": 4},
                {"name": "Chorus", "type": "chorus", "bars": 4},
            ],
            "tracks": [
                {"role": "bass", "instrument": "808_distorted"},
            ],
        }
        score_before, diags_before = evaluate_with_diagnostics(broken_tezeta, genre="tezeta_6_8")
        assert diags_before[0].hard_gate_passed is False

        repaired, _notes = repair_score_plan_from_diagnostic(broken_tezeta, diags_before[0])
        validated = ScorePlanV1.model_validate(repaired)
        assert validated.time_signature == (6, 8)
        assert validated.mode in ("minor", "major")
        assert 92.0 <= validated.bpm <= 116.0
        assert all(t.instrument != "808_distorted" for t in validated.tracks)

        score_after, diags_after = evaluate_with_diagnostics(repaired, genre="tezeta_6_8")
        assert diags_after[0].hard_gate_passed is True
        assert score_after > score_before


# =============================================================================
# 3. APOLLO LOCAL (N=2 + MAX 1 REPAIR) & FRONTIER HARD-GATE + BUDGET CAP
# =============================================================================


class TestFastLoopPolicies:
    def test_local_best_of_n2_selects_stronger_and_repairs_max_1(self):
        engine = RsiFastLoopEngine(RsiFastLoopConfig())
        broken = _broken_gfunk_plan()
        soft = _soft_warning_gfunk_plan()

        res = engine.run_plan_loop([broken, soft], provider_kind="local")
        assert res.candidates_evaluated == 2
        assert res.selected_candidate_index == 1  # Valid soft plan beat broken plan
        assert res.repairs_attempted <= 1
        assert res.diagnostic.hard_gate_passed is True
        assert res.diagnostic.composite_reward >= res.initial_diagnostic.composite_reward

        # When both candidates fail hard gates, max 1 repair pass repairs monotonically
        res_broken = engine.run_plan_loop([broken, broken], provider_kind="local")
        assert res_broken.candidates_evaluated == 2
        assert res_broken.repairs_attempted == 1
        assert res_broken.repairs_accepted == 1
        assert res_broken.diagnostic.hard_gate_passed is True
        assert res_broken.diagnostic.composite_reward > res_broken.initial_diagnostic.composite_reward

    def test_frontier_skips_auto_repair_when_hard_gate_passes_and_recommends_ask(self):
        engine = RsiFastLoopEngine(RsiFastLoopConfig())
        soft = _soft_warning_gfunk_plan()
        # Pass 2 candidates to verify Frontier strictly evaluates single-shot (N=1)
        res = engine.run_plan_loop([soft, _valid_gfunk_plan()], provider_kind="frontier", provider_id="claude_acp")

        assert res.candidates_evaluated == 1
        assert res.repairs_attempted == 0
        assert res.diagnostic.hard_gate_passed is True
        assert res.diagnostic.faults  # Soft BPM warning exists
        assert res.repair_status == "skipped_hard_gate_passed"
        assert res.ask_one_click_recommended is True

    def test_frontier_runs_max_1_repair_on_hard_gate_fail_and_tracks_usage(self, tmp_path: Path):
        tracker = AgentUsageTracker(storage_path=tmp_path / "usage.json")
        store = AgentSettingsStore(storage_path=tmp_path / "settings.json")
        cfg = RsiFastLoopConfig.from_settings(store)
        assert cfg.local_best_of_n == 2
        assert cfg.local_max_repairs == 1
        assert cfg.frontier_max_repairs == 1
        assert cfg.frontier_hard_gate_only is True

        engine = RsiFastLoopEngine(cfg, usage_tracker=tracker)
        broken = _broken_gfunk_plan()
        cb_calls = 0

        def _frontier_repair_cb(plan: Dict[str, Any], diag: VerifierDiagnosticV1) -> Dict[str, Any]:
            nonlocal cb_calls
            cb_calls += 1
            repaired, _ = repair_score_plan_from_diagnostic(plan, diag)
            return repaired

        res = engine.run_plan_loop(
            [broken],
            provider_kind="frontier",
            provider_id="openai_api",
            repair_callback=_frontier_repair_cb,
        )
        assert cb_calls == 1
        assert res.repairs_attempted == 1
        assert res.repairs_accepted == 1
        assert res.diagnostic.hard_gate_passed is True
        assert res.diagnostic.composite_reward > res.initial_diagnostic.composite_reward
        daily = tracker.get_rsi_daily_usage()
        assert daily["repairs"] == 1
        assert daily["usd"] > 0.0
        assert daily["tokens"] > 0

    def test_frontier_downgrades_to_ask_when_daily_budget_capped(self, tmp_path: Path):
        tracker = AgentUsageTracker(storage_path=tmp_path / "usage.json")
        # Exhaust today's $2.00 cap
        tracker.record_rsi_repair_usage("claude_acp", usd=2.0, tokens=1000)

        engine = RsiFastLoopEngine(RsiFastLoopConfig(daily_usd_cap=2.0), usage_tracker=tracker)
        broken = _broken_gfunk_plan()
        cb_called = False

        def _should_not_run(_p: Dict[str, Any], _d: VerifierDiagnosticV1) -> Dict[str, Any]:
            nonlocal cb_called
            cb_called = True
            return _valid_gfunk_plan()

        res = engine.run_plan_loop(
            [broken],
            provider_kind="frontier",
            provider_id="claude_acp",
            repair_callback=_should_not_run,
        )
        assert cb_called is False
        assert res.repairs_attempted == 0
        assert res.repair_status == "budget_capped_ask"
        assert res.ask_one_click_recommended is True
        assert res.budget_reason and "daily_usd_cap_exceeded" in res.budget_reason
        assert res.diagnostic.hard_gate_passed is False

    def test_rejects_regressing_repair_callback_and_keeps_original(self):
        engine = RsiFastLoopEngine(RsiFastLoopConfig())
        soft = _soft_warning_gfunk_plan()

        # Callback deliberately returns a worse/broken plan -> MUST be rejected monotonically
        res = engine.run_plan_loop(
            [soft],
            provider_kind="local",
            repair_callback=lambda _p, _d: _broken_gfunk_plan(),
        )
        assert res.repairs_attempted == 1
        assert res.repairs_accepted == 0
        assert res.repair_status.startswith("repair_rejected:")
        assert res.diagnostic.hard_gate_passed is True
        assert res.score_plan["bpm"] == 101.0


# =============================================================================
# 4. APOLLO NEURAL PLANNER FAST-LOOP WIRING
# =============================================================================


class TestNeuralPlannerFastLoopIntegration:
    def test_local_gguf_samples_best_of_n2_and_repairs_broken_plan(self, tmp_path: Path):
        fake_model = tmp_path / "gemma.gguf"
        fake_model.write_bytes(b"GGUF")

        broken_model = NeuralScorePlanV1.model_validate(_broken_gfunk_plan())
        better_model = NeuralScorePlanV1.model_validate(_soft_warning_gfunk_plan())
        fake_rt = _FakePlannerRuntime(
            [
                NeuralGenerationResponse(
                    request_id="loc-1",
                    success=True,
                    attempted=True,
                    backend_name="apollo_local_gguf",
                    model_id="apollo-gemma-4-e4b-q4km",
                    transport="local_gguf",
                    score_plan=broken_model,
                    latency_ms=40.0,
                    usage={"total_tokens": 300},
                ),
                NeuralGenerationResponse(
                    request_id="loc-1-cand1",
                    success=True,
                    attempted=True,
                    backend_name="apollo_local_gguf",
                    model_id="apollo-gemma-4-e4b-q4km",
                    transport="local_gguf",
                    score_plan=better_model,
                    latency_ms=45.0,
                    usage={"total_tokens": 310},
                ),
            ]
        )

        cfg = NeuralPlannerConfig(
            mode="local_gguf",
            model_path=str(fake_model),
            llama_server_bin=str(tmp_path / "missing_llama_server.exe"),
        )
        planner = ApolloNeuralPlanner(cfg, runtime_factory=lambda _c: fake_rt)

        outcome = planner.plan_score(
            request_id="loc-1",
            prompt="West coast g-funk cruising beat in G minor",
            genre="g_funk",
            key="G",
            mode="minor",
        )
        assert outcome.score_plan is not None
        # Local transport sampled N=2 candidates
        assert len(fake_rt.calls) == 2
        assert outcome.diagnostics["used"] is True
        assert "verifier_diagnostic" in outcome.diagnostics
        assert outcome.diagnostics["verifier_diagnostic"]["hard_gate_passed"] is True
        assert outcome.diagnostics["rsi_fast_loop"]["candidates_evaluated"] == 2
        assert outcome.diagnostics["rsi_fast_loop"]["selected_candidate_index"] == 1
        assert outcome.diagnostics["usage"]["total_tokens"] == 610


# =============================================================================
# 5. IN-DAW BAR/TRACK REPAIR DISPATCHER & DAW MICRO-BATCH
# =============================================================================


class TestInDawRepairDispatcher:
    def test_builds_section_regen_and_allowlisted_daw_micro_batch(self):
        diag = VerifierDiagnosticV1(
            genre_id="g_funk",
            hard_gate_passed=False,
            composite_reward=0.25,
            hard_gates={"schema_valid": True, "non_degenerate": False},
            faults=[
                DiagnosticFaultV1(
                    gate_id="empty_kick_ticks",
                    severity="error",
                    message="No kick drum hits found in bars 5-6",
                    bar_indices=[5, 6],
                    track_role="drums",
                    suggested_repair_tool="regenerate_section",
                    repair_params={"track_role": "drums"},
                ),
                DiagnosticFaultV1(
                    gate_id="bpm_soft_drift",
                    severity="warning",
                    message="BPM drifted to 101",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"target_bpm": 92},
                ),
                DiagnosticFaultV1(
                    gate_id="instrument_range_violation",
                    severity="warning",
                    message="Lead too high",
                    track_role="lead",
                    repair_params={"semitones": -12},
                ),
            ],
        )

        audio_issues = [
            {
                "severity": "error",
                "category": "bass",
                "metric_name": "sub_bass_energy_ratio",
                "message": "Sub-bass exceeds ceiling",
            }
        ]
        dispatch = build_in_daw_repair_dispatch(diag, total_bars=12, audio_issues=audio_issues)
        assert dispatch.mode == "hybrid"
        assert dispatch.regeneration_plan is not None
        assert dispatch.regeneration_plan.start_bar == 4  # 1-based bar 5 -> 0-based 4
        assert dispatch.regeneration_plan.end_bar == 6
        assert dispatch.regeneration_plan.target_tracks == ["drums"]
        assert 1 <= len(dispatch.daw_actions) <= 16
        tool_names = {a["tool_name"] for a in dispatch.daw_actions}
        assert {"set_bpm", "transpose_track_notes", "set_track_volume"}.issubset(tool_names)
        assert dispatch.action_card is not None
        assert dispatch.action_card.undoable is True

    def test_dispatch_executes_section_regenerator_and_verifies_monotonically(self, tmp_path: Path):
        plan = _valid_gfunk_plan()
        bad_midi = tmp_path / "bad.mid"
        good_midi = tmp_path / "good.mid"
        _write_minimal_midi(bad_midi, include_kick=False, include_chords=True)
        _write_minimal_midi(good_midi, include_kick=True, include_chords=True)

        _bad_score, bad_diags = evaluate_with_diagnostics(plan, midi_path=bad_midi, genre="g_funk")
        assert bad_diags[0].hard_gate_passed is False

        regen_calls: List[Dict[str, Any]] = []

        def _fake_regen(**kwargs: Any) -> Dict[str, Any]:
            regen_calls.append(kwargs)
            return {"midi": str(good_midi), "audio": ""}

        res = dispatch_in_daw_repair(
            plan,
            bad_diags[0],
            source_midi_path=bad_midi,
            output_dir=tmp_path,
            execute_section_regen=True,
            regenerator_fn=_fake_regen,
        )
        assert len(regen_calls) == 1
        assert res.executed is True
        assert res.accepted is True
        assert res.regenerated_midi_path == str(good_midi)
        assert res.post_diagnostic is not None
        assert res.post_diagnostic.composite_reward > bad_diags[0].composite_reward


# =============================================================================
# 6. OPTIONAL OFFLINE UNKERNEL WASM CUSTOM PACK VERIFIER HOOK
# =============================================================================


class TestWasmCustomVerifierHook:
    def test_skips_when_unconfigured_or_no_runner(self):
        pack = resolve_genre_pack("g_funk")
        assert pack is not None
        plan = _valid_gfunk_plan()

        # Default pack has wasm_custom_verifier=None -> skips cleanly
        res_unconf = run_wasm_custom_verifier(pack, plan, sandbox_runner=lambda _p: {"passed": False})
        assert res_unconf.invoked is False
        assert res_unconf.status == "skipped_not_configured"

        # Configured pack without runner -> skips cleanly
        pack_with_wasm = pack.model_copy(
            update={
                "verifiers": pack.verifiers.model_copy(
                    update={"wasm_custom_verifier": "python3 /mnt/verifiers/kebero_autocorr.py"}
                )
            }
        )
        res_no_runner = run_wasm_custom_verifier(pack_with_wasm, plan, sandbox_runner=None)
        assert res_no_runner.invoked is False
        assert res_no_runner.status == "skipped_no_runner"

    def test_invokes_offline_net0_runner_and_merges_into_diagnostic(self):
        pack = resolve_genre_pack("g_funk")
        assert pack is not None
        pack_with_wasm = pack.model_copy(
            update={
                "verifiers": pack.verifiers.model_copy(
                    update={"wasm_custom_verifier": "sh -c 'echo ok'"}
                )
            }
        )
        captured_payloads: List[Dict[str, Any]] = []

        def _fake_sandbox_runner(payload: Dict[str, Any]) -> Dict[str, Any]:
            captured_payloads.append(payload)
            return {
                "passed": False,
                "score": 0.20,
                "faults": [
                    {
                        "gate_id": "wasm_groove_pocket_fail",
                        "severity": "error",
                        "message": "Custom Wasm groove check failed",
                        "track_role": "drums",
                    }
                ],
            }

        engine = RsiFastLoopEngine(RsiFastLoopConfig(local_max_repairs=0), sandbox_runner=_fake_sandbox_runner)
        res = engine.run_plan_loop([_valid_gfunk_plan()], provider_kind="local", genre_pack=pack_with_wasm)

        assert len(captured_payloads) == 1
        assert captured_payloads[0]["network"] == "offline"
        assert captured_payloads[0]["net"] == 0
        assert res.wasm_verifier is not None
        assert res.wasm_verifier.invoked is True
        assert res.wasm_verifier.passed is False
        assert res.diagnostic.hard_gates.get("wasm_custom_verifier") is False
        assert res.diagnostic.hard_gate_passed is False
        assert any(f.gate_id == "wasm_groove_pocket_fail" for f in res.diagnostic.faults)


# =============================================================================
# 7. TIER-B OUTPUT_ANALYZER & WORKER GENREPACK MIX_TARGETS AUDIT
# =============================================================================


class TestTierBOutputAnalyzerAndWorkerAudit:
    def test_spectral_analyzer_measures_lufs_and_silence_ratio(self):
        sr = 44100
        t = np.arange(sr * 2, dtype=np.float32) / sr
        tone = (0.25 * np.sin(2.0 * np.pi * 1000.0 * t)).astype(np.float32)
        silence = np.zeros(sr * 2, dtype=np.float32)

        spec = OutputSpectralAnalyzer(sr=sr)
        f_tone = spec.analyze(tone, sr)
        f_sil = spec.analyze(silence, sr)

        assert f_tone.integrated_lufs is not None and -25.0 < f_tone.integrated_lufs < -5.0
        assert f_tone.silence_ratio is not None and f_tone.silence_ratio < 0.05
        assert f_sil.integrated_lufs is not None and f_sil.integrated_lufs <= -69.0
        assert f_sil.silence_ratio is not None and f_sil.silence_ratio >= 0.99

    def test_audit_genre_pack_mix_targets_classic_rock_and_amapiano_and_unknown(self):
        # Classic rock pack has explicit spectral_centroid_hz_range (1300-3200), LUFS (-12..-8.5), min_dr 6.0
        good_rock = SpectralFeatures(
            centroid_hz=2200.0,
            sub_bass_energy_ratio=0.10,
            dynamic_range_db=9.0,
            integrated_lufs=-10.5,
            silence_ratio=0.02,
        )
        audit_ok = audit_genre_pack_mix_targets("classic_rock", good_rock)
        assert audit_ok is not None
        assert audit_ok["genre_pack_id"] == "classic_rock"
        assert audit_ok["passed"] is True
        assert audit_ok["score"] >= 0.95

        bad_rock = SpectralFeatures(
            centroid_hz=6000.0,
            sub_bass_energy_ratio=0.45,
            dynamic_range_db=2.0,
            integrated_lufs=-4.0,
            silence_ratio=0.02,
        )
        audit_bad = audit_genre_pack_mix_targets("classic_rock", bad_rock)
        assert audit_bad is not None
        assert audit_bad["passed"] is False
        metrics_flagged = {i["metric_name"] for i in audit_bad["issues"]}
        assert {"spectral_centroid", "sub_bass_energy_ratio", "integrated_lufs", "dynamic_range_db"}.issubset(
            metrics_flagged
        )

        # Amapiano is in GenrePack v1 but NOT in legacy AUDIO_GENRE_TARGETS -> resolves via genre_pack_adapter!
        scorer = GenreMatchScorer()
        ama_score, _ama_issues = scorer.score(
            "amapiano",
            SpectralFeatures(centroid_hz=2000.0, dynamic_range_db=8.0, sub_bass_energy_ratio=0.35),
            DrumDetection(drums_present=True, percussive_ratio=0.25),
        )
        assert ama_score > 0.75

        # Unknown genre still returns None for mix audit & neutral 0.75 for legacy scorer
        assert audit_genre_pack_mix_targets("alien_martian_polka_xyz", good_rock) is None
        unk_score, unk_issues = scorer.score("alien_martian_polka_xyz", good_rock, DrumDetection())
        assert unk_score == 0.75
        assert unk_issues == []

    def test_output_analyzer_fails_pure_silence_wav(self):
        sr = 44100
        silence = np.zeros(sr * 2, dtype=np.float32)
        report = OutputAnalyzer(sr=sr).analyze_audio_array(silence, sr, target_genre="g_funk")
        assert report.passed is False
        assert report.genre_pack_mix_audit is not None
        assert report.genre_pack_mix_audit["passed"] is False
        assert any(i.category == "silence" for i in report.issues)

    def test_worker_post_render_audio_audit_and_schema_v1_metadata(self, monkeypatch, tmp_path: Path):
        import main as main_mod

        wav_path = tmp_path / "render.wav"
        sr = 44100
        t = np.arange(sr * 2, dtype=np.float32) / sr
        audio = (0.25 * np.sin(2.0 * np.pi * 1500.0 * t) + 0.1 * np.sin(2.0 * np.pi * 220.0 * t)).astype(np.float32)
        _write_test_wav(wav_path, audio, sr=sr)

        direct_audit = run_post_render_audio_audit(str(wav_path), "classic_rock")
        assert direct_audit is not None
        assert direct_audit["genre_pack_id"] == "classic_rock"
        assert "spectral" in direct_audit
        assert "integrated_lufs" in direct_audit["spectral"]

        # End-to-end GenerationWorker additive metadata check preserving SCHEMA_VERSION = 1
        def _fake_run_generation(**_kwargs: Any) -> Dict[str, Any]:
            return {
                "midi": str(tmp_path / "out.mid"),
                "audio": str(wav_path),
                "bpm": 92,
                "key": "G",
                "genre": "g_funk",
                "sections": ["intro", "verse", "chorus"],
            }

        monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)
        valid_plan = NeuralScorePlanV1.model_validate(_valid_gfunk_plan())
        fake_rt = _FakePlannerRuntime(
            [
                NeuralGenerationResponse(
                    request_id="w-audit-1",
                    success=True,
                    attempted=True,
                    backend_name="apollo_gemma4_desktop",
                    model_id="apollo-gemma-4-e4b-q4km",
                    transport="remote_http",
                    score_plan=valid_plan,
                    latency_ms=50.0,
                )
            ]
        )
        planner = ApolloNeuralPlanner(
            NeuralPlannerConfig(mode="on", endpoint_url="http://127.0.0.1:8091/v1/chat/completions"),
            runtime_factory=lambda _c: fake_rt,
        )

        done_evt = threading.Event()
        results_box: List[GenerationResult] = []

        def _on_complete(res: GenerationResult) -> None:
            results_box.append(res)
            done_evt.set()

        worker = GenerationWorker(
            completion_callback=_on_complete,
            neural_planner=planner,
        )
        try:
            worker.submit(
                GenerationRequest(
                    request_id="w-audit-1",
                    prompt="West coast g-funk cruising beat at 92 bpm in G minor",
                    output_dir=str(tmp_path),
                )
            )
            assert done_evt.wait(timeout=10.0)
            res = results_box[0]
            payload = res.to_dict()
            assert payload["schema_version"] == SCHEMA_VERSION == 1
            assert res.success is True
            assert "verifier_diagnostic" in res.metadata
            assert res.metadata["verifier_diagnostic"]["schema_version"] == "apollo_diag_v1"
            assert res.metadata["verifier_diagnostic"]["hard_gate_passed"] is True
            assert "audio_audit" in res.metadata
            assert res.metadata["audio_audit"]["genre_pack_id"] == "g_funk"
        finally:
            worker.shutdown(wait=True)
