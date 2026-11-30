"""Comprehensive unit tests for Slice 6 Pillar B:
- 4-Gate Automated Checkpoint Promotion Harness (``eval_gate.py``)
- Pure-Python 3-Stage Colab QLoRA Recipes & Verifiable Math (``colab_recipes.py``)
- Colab Training Script ``--dry-run`` & Zero Heavy Dependency Isolation
"""

from __future__ import annotations

import json
import math
import subprocess
import sys
from copy import deepcopy
from pathlib import Path
from typing import Any, Dict, List, Mapping, Optional

import pytest
from pydantic import ValidationError

from apollo_colab_kit.colab_recipes import (
    COLAB_CONFIG_SCHEMA_VERSION,
    COLAB_RUN_MANIFEST_SCHEMA_VERSION,
    ColabTrainingConfigV1,
    build_colab_run_manifest,
    compute_dr_grpo_advantages,
    compute_kto_loss,
    filter_dapo_groups,
    filter_dpo_pairs,
)
from apollo_colab_kit.eval_gate import (
    DEFAULT_LATENCY_BUDGET_MS,
    PROMO_VERDICT_SCHEMA_VERSION,
    RARE_LONG_TAIL_GENRES,
    EvalGateConfigV1,
    GateResultV1,
    PromotionVerdictV1,
    compute_mean_inter_sample_jaccard,
    compute_p95,
    evaluate_candidate_checkpoint,
    resolve_default_golden_prompts_path,
    validate_promotion_verdict,
)
from apollo_colab_kit.schemas.neural_io import NeuralGenerationResponse
from apollo_colab_kit.schemas.rsi_records import RsiBundleManifestV1


# =============================================================================
# TEST FIXTURE BUILDERS (USING REAL 22 PROMPTS IN tests/fixtures/golden_prompts.json)
# =============================================================================

_ALLOWED_SECTION_TYPES = {
    "intro",
    "verse",
    "pre_chorus",
    "chorus",
    "drop",
    "bridge",
    "breakdown",
    "outro",
}


def _load_real_golden_prompts() -> List[Dict[str, Any]]:
    path = resolve_default_golden_prompts_path()
    data = json.loads(path.read_text(encoding="utf-8"))
    assert isinstance(data, list) and len(data) == 22
    return data


def _build_compliant_golden_output(gp: Mapping[str, Any], idx: int) -> Dict[str, Any]:
    """Construct a strictly valid ScorePlanV1 + NeuralGenerationResponse for a golden prompt."""
    genre = str(gp.get("expected_genre") or "trap")
    bpm = float(gp.get("expected_bpm") or (88 + (idx % 7) * 8))
    key = str(gp.get("expected_key") or ["C", "D", "E", "F", "G", "A", "B"][idx % 7])
    mode = str(gp.get("expected_scale") or "minor")
    if mode not in {"major", "minor", "dorian", "phrygian", "lydian", "mixolydian", "locrian"}:
        mode = "minor"

    target_bars = int(gp.get("expected_target_bars") or gp.get("expected_total_bars") or 16)
    sec_names = gp.get("expected_section_names")
    if isinstance(sec_names, list) and sec_names:
        per_sec = max(1, target_bars // len(sec_names))
        sections = []
        used = 0
        for s_idx, s_name in enumerate(sec_names):
            bars = target_bars - used if s_idx == len(sec_names) - 1 else per_sec
            used += bars
            s_type = s_name if s_name in _ALLOWED_SECTION_TYPES else "verse"
            sections.append({"name": str(s_name), "type": s_type, "bars": bars, "energy": 0.7})
    else:
        half = max(1, target_bars // 2)
        sections = [
            {"name": "verse", "type": "verse", "bars": half, "energy": 0.55},
            {"name": "chorus", "type": "chorus", "bars": target_bars - half, "energy": 0.85},
        ]

    req_drums = list(gp.get("expected_drums_include") or ["kick", "snare", "hihat"])
    req_insts = list(gp.get("expected_instruments_include") or [])
    exc_insts = {str(x).lower() for x in (gp.get("expected_instruments_exclude") or [])}
    exc_drums = {str(x).lower() for x in (gp.get("expected_drums_exclude") or [])}

    clean_drums = [d for d in req_drums if str(d).lower() not in exc_drums]
    if not clean_drums:
        clean_drums = ["kick", "snare"]

    tracks: List[Dict[str, Any]] = [
        {
            "role": "drums",
            "instrument": f"{genre}_kit",
            "pattern_hint": ",".join(clean_drums),
        },
        {
            "role": "bass",
            "instrument": "808_bass" if "808" in req_insts else "electric_bass",
            "pattern_hint": f"bass_groove_{idx}",
        },
    ]

    role_cycle = ["keys", "lead", "strings", "pad"]
    for i_idx, inst in enumerate(req_insts):
        low = str(inst).lower()
        if low in exc_insts or low in ("bass", "808"):
            continue
        tracks.append(
            {
                "role": role_cycle[i_idx % len(role_cycle)],
                "instrument": str(inst),
                "pattern_hint": f"motif_{idx}_{i_idx}",
            }
        )
    if len(tracks) < 3:
        tracks.append(
            {
                "role": "keys",
                "instrument": f"rhodes_v{idx}" if "rhodes" not in exc_insts else f"synth_pad_v{idx}",
                "pattern_hint": f"comp_{idx}",
            }
        )

    plan = {
        "schema_version": "score_plan_v1",
        "prompt": str(gp["prompt"]),
        "bpm": bpm,
        "key": key,
        "mode": mode,
        "genre": genre,
        "duration_bars": target_bars,
        "sections": sections,
        "chord_map": [
            {"bar": 1, "chord": f"{key}m7"},
            {"bar": 5, "chord": f"{key}m9"},
            {"bar": 9, "chord": f"{key}sus4"},
            {"bar": 13, "chord": f"{key}7"},
        ],
        "tracks": tracks,
    }

    response = NeuralGenerationResponse(
        request_id=f"req-{gp['id']}",
        success=True,
        attempted=True,
        backend_name="apollo_local_gguf",
        model_id="gemma-4-E4B-it-rsi",
        transport="local_gguf",
        score_plan=plan,  # type: ignore[arg-type]
        latency_ms=1200.0 + float((idx % 5) * 200),
    )
    return {
        "id": str(gp["id"]),
        "score_plan": plan,
        "drums": clean_drums,
        "neural_response": response.model_dump(mode="json"),
        "latency_ms": response.latency_ms,
    }


def _build_diverse_rare_eval_samples(
    r_det_by_genre: Mapping[str, float],
    *,
    pce: float,
    rhythmic_entropy: float,
    latency_ms: float = 1800.0,
    identical_plans: bool = False,
) -> List[Dict[str, Any]]:
    """Build structurally diverse ScorePlanV1 eval samples covering all 6 rare genres."""
    keys = ["A", "D", "E", "G", "F", "C"]
    modes = ["minor", "dorian", "phrygian", "mixolydian", "major", "minor"]
    bpms = [104.0, 112.0, 126.0, 92.0, 114.0, 86.0]
    chords_by_idx = [
        ["Am", "Fmaj7", "Esus4", "Am"],
        ["Dm7", "G13", "Cmaj7", "A7alt"],
        ["Em", "C", "D", "Bm7"],
        ["Gm7", "C7", "Fmaj7", "D7"],
        ["Fm9", "Bb13", "Ebmaj9", "Cm9"],
        ["Cm9", "Abmaj7", "Fm11", "G7b9"],
    ]
    inst_sets = [
        [("drums", "kebero_6_8", "compound_3_3"), ("bass", "upright_bass", "ostinato"), ("lead", "tenor_sax", "qenet_legato")],
        [("drums", "jazz_brush_kit", "swing_ride"), ("bass", "walking_bass", "quarter_walk"), ("keys", "farfisa_organ", "shell_comp")],
        [("drums", "kebero_eskista", "shoulder_bounce"), ("lead", "washint_flute", "bright_trills"), ("strings", "masenqo", "call_response")],
        [("drums", "west_coast_kit", "laid_back_clap"), ("bass", "moog_sub", "g_funk_bounce"), ("lead", "whine_synth", "portamento")],
        [("drums", "amapiano_shaker", "log_drum_weave"), ("bass", "log_drum", "syncopated_sub"), ("keys", "lush_rhodes", "drop2_ninths")],
        [("drums", "dilla_pocket_kit", "unquantized_snare"), ("bass", "p_bass_flat", "warm_pocket"), ("keys", "wurlitzer", "neo_soul_voicing")],
    ]

    samples: List[Dict[str, Any]] = []
    for idx, genre in enumerate(RARE_LONG_TAIL_GENRES):
        ref_idx = 0 if identical_plans else idx
        key = keys[ref_idx]
        mode = modes[ref_idx]
        bpm = bpms[ref_idx]
        chords = chords_by_idx[ref_idx]
        insts = inst_sets[ref_idx]

        plan = {
            "schema_version": "score_plan_v1",
            "prompt": f"Compose authentic {genre} piece #{idx}",
            "bpm": bpm,
            "key": key,
            "mode": mode,
            "genre": genre if not identical_plans else "trap",
            "duration_bars": 16 + (0 if identical_plans else idx * 4),
            "sections": [
                {"name": "intro", "type": "intro", "bars": 4, "energy": 0.4},
                {"name": "verse", "type": "verse", "bars": 8, "energy": 0.65},
                {"name": "chorus", "type": "chorus", "bars": 4 + (0 if identical_plans else idx * 4), "energy": 0.9},
            ],
            "chord_map": [
                {"bar": 1 + c_i * 4, "chord": ch} for c_i, ch in enumerate(chords)
            ],
            "tracks": [
                {"role": role, "instrument": inst, "pattern_hint": hint}
                for role, inst, hint in insts
            ],
        }
        resp = NeuralGenerationResponse(
            request_id=f"eval-{genre}",
            success=True,
            attempted=True,
            backend_name="apollo_local_gguf",
            model_id="gemma-4-E4B-it-rsi",
            transport="local_gguf",
            score_plan=plan,  # type: ignore[arg-type]
            latency_ms=latency_ms + float(idx * 50),
        )
        samples.append(
            {
                "genre": genre,
                "r_det": float(r_det_by_genre[genre]),
                "score_plan": plan,
                "pitch_class_entropy": pce,
                "rhythmic_entropy": rhythmic_entropy,
                "neural_response": resp.model_dump(mode="json"),
                "latency_ms": resp.latency_ms,
            }
        )
    return samples


def _make_passing_pair() -> tuple[Dict[str, Any], Dict[str, Any]]:
    golden = _load_real_golden_prompts()
    base_golden = {gp["id"]: _build_compliant_golden_output(gp, i) for i, gp in enumerate(golden)}
    cand_golden = deepcopy(base_golden)

    base_r_det = {
        "tezeta_6_8": 0.78,
        "ethio_jazz": 0.79,
        "eskista": 0.76,
        "g_funk": 0.82,
        "amapiano": 0.80,
        "neo_soul": 0.81,
    }
    cand_r_det = {
        "tezeta_6_8": 0.83,
        "ethio_jazz": 0.82,
        "eskista": 0.81,
        "g_funk": 0.85,
        "amapiano": 0.84,
        "neo_soul": 0.83,
    }

    baseline = {
        "version": "gemma4-rsi-v1.0.0",
        "golden_outputs": base_golden,
        "eval_samples": _build_diverse_rare_eval_samples(
            base_r_det, pce=2.60, rhythmic_entropy=2.40, latency_ms=2100.0
        ),
    }
    candidate = {
        "version": "gemma4-rsi-v1.1.0",
        "sha256": "a" * 64,
        "golden_outputs": cand_golden,
        "eval_samples": _build_diverse_rare_eval_samples(
            cand_r_det, pce=2.55, rhythmic_entropy=2.36, latency_ms=1900.0
        ),
    }
    return candidate, baseline


# =============================================================================
# 4-GATE EVALUATION HARNESS TESTS
# =============================================================================


def test_eval_gate_approves_passing_candidate_across_all_4_gates() -> None:
    candidate, baseline = _make_passing_pair()
    verdict = evaluate_candidate_checkpoint(candidate, baseline)

    assert isinstance(verdict, PromotionVerdictV1)
    assert verdict.schema_version == PROMO_VERDICT_SCHEMA_VERSION
    assert verdict.approved is True
    assert verdict.recommended_action == "promote"
    assert verdict.candidate_version == "gemma4-rsi-v1.1.0"
    assert verdict.candidate_sha256 == "a" * 64
    assert verdict.baseline_version == "gemma4-rsi-v1.0.0"
    assert verdict.blocking_reasons == []
    assert set(verdict.gates.keys()) == {
        "golden_regression",
        "long_tail_genre",
        "diversity_anti_collapse",
        "runtime_contract",
    }
    for gate in verdict.gates.values():
        assert isinstance(gate, GateResultV1)
        assert gate.passed is True

    assert verdict.gates["golden_regression"].metrics["golden_total"] == 22.0
    assert verdict.gates["golden_regression"].metrics["golden_pass_rate"] == 1.0
    assert verdict.summary_metrics["r_det_delta"] >= 0.02
    assert verdict.summary_metrics["mean_inter_sample_jaccard"] <= 0.45
    assert verdict.summary_metrics["neural_io_pass_rate"] == 1.0
    assert verdict.summary_metrics["p95_latency_ms"] <= DEFAULT_LATENCY_BUDGET_MS

    # Round-trip schema validation
    roundtrip = validate_promotion_verdict(verdict.to_schema_dict())
    assert roundtrip == verdict


def test_gate1_rejects_invalid_score_plan_on_golden_prompt() -> None:
    candidate, baseline = _make_passing_pair()
    candidate["golden_outputs"]["trap_808_dark"]["score_plan"]["bpm"] = 999.0  # out of ScorePlanV1 range

    verdict = evaluate_candidate_checkpoint(candidate, baseline)
    assert verdict.approved is False
    assert verdict.recommended_action == "reject"
    assert verdict.gates["golden_regression"].passed is False
    assert verdict.gates["long_tail_genre"].passed is True
    assert verdict.gates["diversity_anti_collapse"].passed is True
    assert verdict.gates["runtime_contract"].passed is True
    assert any("trap_808_dark" in r and "invalid ScorePlanV1" in r for r in verdict.blocking_reasons)


def test_gate1_rejects_golden_bpm_key_instrument_drum_and_bar_regressions() -> None:
    # BPM mismatch
    cand, base = _make_passing_pair()
    cand["golden_outputs"]["phase6_neo_soul_rhodes_warm_bass"]["score_plan"]["bpm"] = 128.0
    v_bpm = evaluate_candidate_checkpoint(cand, base)
    assert v_bpm.approved is False
    assert any("bpm mismatch" in r for r in v_bpm.blocking_reasons)

    # Excluded drum/instrument present
    cand, base = _make_passing_pair()
    cand["golden_outputs"]["phase6_neo_soul_rhodes_warm_bass"]["drums"].append("808")
    v_exc = evaluate_candidate_checkpoint(cand, base)
    assert v_exc.approved is False
    assert any("excluded" in r and "808" in r for r in v_exc.blocking_reasons)

    # Bar count mismatch on 16-bar rock golden fixture
    cand, base = _make_passing_pair()
    cand["golden_outputs"]["phase6_exact_1990s_rock_band_16bar"]["score_plan"]["duration_bars"] = 32
    v_bars = evaluate_candidate_checkpoint(cand, base)
    assert v_bars.approved is False
    assert any("bar count mismatch" in r for r in v_bars.blocking_reasons)

    # Missing golden prompt
    cand, base = _make_passing_pair()
    del cand["golden_outputs"]["ethio_jazz_qenet"]
    v_missing = evaluate_candidate_checkpoint(cand, base)
    assert v_missing.approved is False
    assert any("ethio_jazz_qenet" in r and "missing" in r for r in v_missing.blocking_reasons)


def test_gate2_rejects_insufficient_mean_r_det_gain() -> None:
    candidate, baseline = _make_passing_pair()
    # Give candidate only +0.01 gain (< +0.02 required)
    for sample in candidate["eval_samples"]:
        sample["r_det"] = next(
            b["r_det"] + 0.01 for b in baseline["eval_samples"] if b["genre"] == sample["genre"]
        )

    verdict = evaluate_candidate_checkpoint(candidate, baseline)
    assert verdict.approved is False
    assert verdict.recommended_action == "reject"
    assert verdict.gates["golden_regression"].passed is True
    assert verdict.gates["long_tail_genre"].passed is False
    assert any("mean R_det" in r for r in verdict.blocking_reasons)


def test_gate2_rejects_rare_genre_regression_above_0_03() -> None:
    candidate, baseline = _make_passing_pair()
    # Boost other genres so overall mean R_det gains +0.04, but drop tezeta_6_8 by 0.05 (> 0.03)!
    for sample in candidate["eval_samples"]:
        if sample["genre"] == "tezeta_6_8":
            sample["r_det"] = 0.73  # baseline is 0.78 -> drop of 0.05
        else:
            sample["r_det"] = 0.89

    verdict = evaluate_candidate_checkpoint(candidate, baseline)
    assert verdict.approved is False
    assert verdict.gates["long_tail_genre"].passed is False
    assert verdict.summary_metrics["r_det_delta"] >= 0.02
    assert any("tezeta_6_8" in r and "regressed" in r for r in verdict.blocking_reasons)


def test_gate3_rejects_jaccard_mode_collapse() -> None:
    candidate, baseline = _make_passing_pair()
    cand_r_det = {s["genre"]: s["r_det"] for s in candidate["eval_samples"]}
    candidate["eval_samples"] = _build_diverse_rare_eval_samples(
        cand_r_det,
        pce=2.58,
        rhythmic_entropy=2.38,
        identical_plans=True,  # Jaccard == 1.0 >> 0.45!
    )

    verdict = evaluate_candidate_checkpoint(candidate, baseline)
    assert verdict.approved is False
    assert verdict.gates["diversity_anti_collapse"].passed is False
    assert verdict.summary_metrics["mean_inter_sample_jaccard"] > 0.45
    assert any("Jaccard" in r for r in verdict.blocking_reasons)


def test_gate3_rejects_pitch_class_and_rhythmic_entropy_collapse() -> None:
    # Pitch-class entropy drop > 5% (2.60 -> 2.40 is ~7.7% drop)
    cand, base = _make_passing_pair()
    for s in cand["eval_samples"]:
        s["pitch_class_entropy"] = 2.40
    v_pce = evaluate_candidate_checkpoint(cand, base)
    assert v_pce.approved is False
    assert v_pce.gates["diversity_anti_collapse"].passed is False
    assert any("pitch_class_entropy" in r for r in v_pce.blocking_reasons)

    # Rhythmic entropy drop > 5% (2.40 -> 2.20 is ~8.3% drop)
    cand, base = _make_passing_pair()
    for s in cand["eval_samples"]:
        s["rhythmic_entropy"] = 2.20
    v_re = evaluate_candidate_checkpoint(cand, base)
    assert v_re.approved is False
    assert v_re.gates["diversity_anti_collapse"].passed is False
    assert any("rhythmic_entropy" in r for r in v_re.blocking_reasons)


def test_gate4_rejects_neural_io_contract_failure_and_latency_overrun() -> None:
    # neural_io_v1 failure (success=False)
    cand, base = _make_passing_pair()
    cand["eval_samples"][0]["neural_response"]["success"] = False
    cand["eval_samples"][0]["neural_response"]["error_message"] = "malformed json"
    v_contract = evaluate_candidate_checkpoint(cand, base)
    assert v_contract.approved is False
    assert v_contract.gates["runtime_contract"].passed is False
    assert any("runtime_contract" in r for r in v_contract.blocking_reasons)

    # Latency exceeds default 4500ms budget
    cand, base = _make_passing_pair()
    cand["eval_samples"][-1]["neural_response"]["latency_ms"] = 5100.0
    v_lat = evaluate_candidate_checkpoint(cand, base)
    assert v_lat.approved is False
    assert v_lat.gates["runtime_contract"].passed is False
    assert v_lat.summary_metrics["p95_latency_ms"] > DEFAULT_LATENCY_BUDGET_MS
    assert any("p95_latency_ms" in r for r in v_lat.blocking_reasons)


def test_promotion_verdict_schema_strictness() -> None:
    good_gate = GateResultV1(gate_id="golden_regression", passed=True)
    bad_gate = GateResultV1(gate_id="runtime_contract", passed=False, blocking_reasons=["slow"])

    # Inconsistent approved=True with failed gate must raise ValidationError
    with pytest.raises(ValidationError):
        PromotionVerdictV1(
            approved=True,
            candidate_version="v2",
            candidate_sha256="b" * 64,
            baseline_version="v1",
            gates={"golden_regression": good_gate, "runtime_contract": bad_gate},
            recommended_action="promote",
        )

    # extra="forbid"
    with pytest.raises(ValidationError):
        EvalGateConfigV1.model_validate({"unknown_key": 123})

    assert compute_p95([100.0, 200.0, 300.0, 400.0, 5000.0]) == 5000.0
    assert compute_mean_inter_sample_jaccard([{"a", "b"}, {"c", "d"}]) == 0.0


# =============================================================================
# COLAB RECIPES & VERIFIABLE MATH HELPER TESTS
# =============================================================================


def test_colab_training_config_defaults_and_invariants() -> None:
    cfg = ColabTrainingConfigV1()
    assert cfg.schema_version == COLAB_CONFIG_SCHEMA_VERSION
    assert 16 <= cfg.stage1_sft.lora_r <= 32
    assert cfg.stage1_sft.freeze_base_weights is True
    assert cfg.stage1_sft.require_schema_valid_records is True
    assert cfg.stage2_preference.dpo_beta == 0.1
    assert cfg.stage2_preference.dpo_min_reward_margin == 0.15
    assert cfg.stage2_preference.kto_lambda_undesirable == 1.33
    assert cfg.stage2_preference.kto_lambda_desirable == 1.0
    assert cfg.stage3_rlvr.eps_low == 0.20
    assert cfg.stage3_rlvr.eps_high == 0.28
    assert 0.02 <= cfg.stage3_rlvr.beta_kl <= 0.05
    assert cfg.stage3_rlvr.normalize_advantage_by_std is False
    assert cfg.stage3_rlvr.gguf_quant == "Q4_K_M"

    # Rejects LoRA rank outside [16, 32]
    with pytest.raises(ValidationError):
        ColabTrainingConfigV1.model_validate({"stage1_sft": {"lora_r": 64}})

    # Rejects Clip-Higher violation (eps_high <= eps_low)
    with pytest.raises(ValidationError):
        ColabTrainingConfigV1.model_validate({"stage3_rlvr": {"eps_low": 0.28, "eps_high": 0.20}})

    # Rejects KL outside [0.02, 0.05]
    with pytest.raises(ValidationError):
        ColabTrainingConfigV1.model_validate({"stage3_rlvr": {"beta_kl": 0.10}})

    # Rejects KTO loss-aversion inversion
    with pytest.raises(ValidationError):
        ColabTrainingConfigV1.model_validate(
            {"stage2_preference": {"kto_lambda_desirable": 1.5, "kto_lambda_undesirable": 1.0}}
        )

    # Rejects unknown fields (extra="forbid")
    with pytest.raises(ValidationError):
        ColabTrainingConfigV1.model_validate({"extra_field": True})


def test_filter_dapo_groups_drops_zero_variance_and_all_failed() -> None:
    groups = [
        [0.80, 0.80, 0.80, 0.80],       # 0: zero variance -> drop
        [0.05, 0.12, 0.18, 0.24],       # 1: all failed (max < 0.25) -> drop
        [0.10, 0.10, 0.10, 0.10],       # 2: both zero var & all failed -> drop
        [0.30, 0.60, 0.85, 0.92],       # 3: healthy -> keep
        [],                             # 4: empty -> drop
        [0.45, 0.72, 0.88, 0.51],       # 5: healthy -> keep
        [0.50, 0.5001, 0.5002, 0.50],   # 6: variance ~ 6.9e-9 < 1e-4 -> drop
    ]
    kept, stats = filter_dapo_groups(groups, min_var=1e-4, min_max_reward=0.25)

    assert kept == [3, 5]
    assert stats["total"] == 7
    assert stats["kept"] == 2
    assert stats["dropped_total"] == 5
    assert stats["dropped_empty"] == 1
    assert stats["dropped_all_failed"] == 2
    assert stats["dropped_low_variance"] == 3
    assert stats["dropped_both"] == 1


def test_compute_dr_grpo_advantages_unbiased_and_no_std_distortion() -> None:
    rewards = [0.2, 0.5, 0.8, 0.9]
    advs = compute_dr_grpo_advantages(rewards)
    mean_r = sum(rewards) / len(rewards)

    # Exact formula A_i = R_i - mean(R)
    assert len(advs) == len(rewards)
    assert math.isclose(sum(advs), 0.0, abs_tol=1e-12)
    for r, a in zip(rewards, advs):
        assert math.isclose(a, r - mean_r, abs_tol=1e-12)

    # Proof of NO std division: scaling rewards by 0.1x scales advantages by 0.1x!
    # (Standard GRPO with / std(R) would yield identical advantages regardless of scale.)
    small_rewards = [0.5 + 0.1 * (r - mean_r) for r in rewards]
    small_advs = compute_dr_grpo_advantages(small_rewards)
    for a_big, a_small in zip(advs, small_advs):
        assert math.isclose(a_small, 0.1 * a_big, abs_tol=1e-12)

    assert compute_dr_grpo_advantages([]) == []


def test_compute_kto_loss_enforces_loss_aversion_asymmetry() -> None:
    # At log_ratio == z_ref == 0.0, sigmoid(0) == 0.5, so loss == 0.5 * lambda(s)
    loss_desirable = compute_kto_loss(
        [0.0], [True], beta=0.1, z_ref=0.0, lambda_desirable=1.0, lambda_undesirable=1.33
    )
    loss_undesirable = compute_kto_loss(
        [0.0], [False], beta=0.1, z_ref=0.0, lambda_desirable=1.0, lambda_undesirable=1.33
    )

    assert math.isclose(loss_desirable, 0.50, abs_tol=1e-12)
    assert math.isclose(loss_undesirable, 0.665, abs_tol=1e-12)
    assert loss_undesirable > loss_desirable
    assert math.isclose(loss_undesirable / loss_desirable, 1.33, abs_tol=1e-12)

    # Positive log_ratio lowers desirable loss and increases undesirable loss
    loss_good_d = compute_kto_loss([2.0], [1], beta=0.5, z_ref=0.0)
    loss_bad_d = compute_kto_loss([-2.0], [1], beta=0.5, z_ref=0.0)
    assert loss_good_d < loss_bad_d

    # Overflow safety on extreme log ratios
    extreme_loss = compute_kto_loss([1000.0, -1000.0], [True, False], beta=0.1)
    assert math.isfinite(extreme_loss) and extreme_loss >= 0.0


def test_filter_dpo_pairs_margin_and_lineage_filtering() -> None:
    records = [
        {
            "record_id": "keep_explicit",
            "objective": "dpo",
            "chosen_plan": {"a": 1},
            "rejected_plan": {"a": 2},
            "reward_margin": 0.22,
            "synthetic_depth": 1,
        },
        {
            "record_id": "keep_computed",
            "objective": "dpo",
            "chosen_plan": {"b": 1},
            "rejected_plan": {"b": 2},
            "chosen_reward": 0.90,
            "rejected_reward": 0.72,
        },
        {
            "record_id": "drop_small_margin",
            "objective": "dpo",
            "chosen_plan": {"c": 1},
            "rejected_plan": {"c": 2},
            "reward_margin": 0.10,
        },
        {
            "record_id": "drop_kto",
            "objective": "kto",
            "kto_plan": {"d": 1},
            "kto_label": True,
            "reward_margin": 0.50,
        },
        {
            "record_id": "drop_depth_2",
            "objective": "dpo",
            "chosen_plan": {"e": 1},
            "rejected_plan": {"e": 2},
            "reward_margin": 0.30,
            "synthetic_depth": 2,
        },
    ]

    kept = filter_dpo_pairs(records, min_margin=0.15)
    assert [r["record_id"] for r in kept] == ["keep_explicit", "keep_computed"]
    assert math.isclose(kept[1]["reward_margin"], 0.18, abs_tol=1e-6)


def test_build_colab_run_manifest_enforces_bundle_anti_collapse() -> None:
    valid_bundle = RsiBundleManifestV1(
        bundle_id="rsi-bundle-001",
        created_utc="2026-11-30T00:00:00Z",
        total_records=100,
        human_midi_ratio=0.35,
        frontier_distill_ratio=0.45,
        studio_pref_ratio=0.15,
        self_local_synthetic_ratio=0.05,
        max_synthetic_depth=1,
        golden_prompts_sha256="f" * 64,
        golden_leakage_checked=True,
        golden_overlap_count=0,
    )
    run_manifest = build_colab_run_manifest(valid_bundle, ColabTrainingConfigV1())
    assert run_manifest["schema_version"] == COLAB_RUN_MANIFEST_SCHEMA_VERSION
    assert run_manifest["zero_golden_leakage_verified"] is True
    assert len(run_manifest["stages"]) == 4
    assert run_manifest["gguf_quant"] == "Q4_K_M"

    # Rejects bundle with < 30% human MIDI floor
    with pytest.raises(ValidationError):
        build_colab_run_manifest(
            {
                **valid_bundle.to_schema_dict(),
                "human_midi_ratio": 0.20,
                "frontier_distill_ratio": 0.50,
                "studio_pref_ratio": 0.20,
                "self_local_synthetic_ratio": 0.10,
            },
            ColabTrainingConfigV1(),
        )


def test_zero_heavy_deps_and_colab_script_dry_run(tmp_path: Path) -> None:
    # 1. Fresh interpreter import isolation for eval_gate + colab_recipes
    forbidden = (
        "multimodal_gen",
        "torch",
        "transformers",
        "trl",
        "peft",
        "unsloth",
        "numpy",
        "scipy",
        "librosa",
        "pygame",
        "fluidsynth",
        "soundfile",
    )
    code = (
        "import sys\n"
        "import apollo_colab_kit.eval_gate\n"
        "import apollo_colab_kit.colab_recipes\n"
        f"forbidden = {forbidden!r}\n"
        "loaded = [m for m in forbidden if any(k == m or k.startswith(m + '.') for k in sys.modules)]\n"
        "assert not loaded, f'Forbidden modules loaded: {loaded}'\n"
        "print('SLICE6_PURE_PYTHON_OK')\n"
    )
    proc = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=False)
    assert proc.returncode == 0, f"stderr={proc.stderr}\nstdout={proc.stdout}"
    assert "SLICE6_PURE_PYTHON_OK" in proc.stdout

    # 2. Colab script --dry-run on a minimal valid bundle in tmp_path (zero GPU/torch needed)
    bundle_dir = tmp_path / "bundle"
    out_dir = tmp_path / "out"
    bundle_dir.mkdir()

    manifest = RsiBundleManifestV1(
        bundle_id="dryrun-bundle-01",
        created_utc="2026-11-30T00:00:00Z",
        total_records=10,
        human_midi_ratio=0.40,
        frontier_distill_ratio=0.40,
        studio_pref_ratio=0.15,
        self_local_synthetic_ratio=0.05,
        golden_prompts_sha256="c" * 64,
        golden_leakage_checked=True,
        golden_overlap_count=0,
    )
    (bundle_dir / "rsi_bundle_manifest.json").write_text(
        json.dumps(manifest.to_schema_dict()), encoding="utf-8"
    )

    sample_plan = {
        "schema_version": "score_plan_v1",
        "prompt": "g-funk west coast bounce at 92 bpm in G minor",
        "bpm": 92.0,
        "key": "G",
        "mode": "minor",
        "genre": "g_funk",
        "duration_bars": 16,
        "sections": [{"name": "verse", "type": "verse", "bars": 16, "energy": 0.7}],
        "tracks": [{"role": "drums", "instrument": "west_coast_kit", "pattern_hint": "kick,snare"}],
    }
    (bundle_dir / "sft.jsonl").write_text(
        json.dumps({"prompt": sample_plan["prompt"], "score_plan": sample_plan}) + "\n",
        encoding="utf-8",
    )
    (bundle_dir / "dpo.jsonl").write_text(
        json.dumps(
            {
                "objective": "dpo",
                "prompt": sample_plan["prompt"],
                "chosen_plan": sample_plan,
                "rejected_plan": sample_plan,
                "reward_margin": 0.25,
            }
        )
        + "\n",
        encoding="utf-8",
    )
    (bundle_dir / "kto.jsonl").write_text(
        json.dumps({"objective": "kto", "prompt": sample_plan["prompt"], "kto_plan": sample_plan, "kto_label": True})
        + "\n",
        encoding="utf-8",
    )
    (bundle_dir / "grpo_prompts.jsonl").write_text(
        json.dumps({"prompt": sample_plan["prompt"], "genre": "g_funk"}) + "\n",
        encoding="utf-8",
    )

    script_path = Path(__file__).resolve().parents[1] / "notebooks" / "apollo_slice6_rsi_colab.py"
    dry_proc = subprocess.run(
        [
            sys.executable,
            str(script_path),
            "--bundle-dir",
            str(bundle_dir),
            "--output-dir",
            str(out_dir),
            "--dry-run",
        ],
        capture_output=True,
        text=True,
        check=False,
    )
    assert dry_proc.returncode == 0, f"stderr={dry_proc.stderr}\nstdout={dry_proc.stdout}"
    summary = json.loads(dry_proc.stdout)
    assert summary["mode"] == "dry_run"
    assert summary["sft_valid_count"] == 1
    assert summary["dpo_kept_count"] == 1
    assert (out_dir / "colab_run_manifest.json").is_file()
