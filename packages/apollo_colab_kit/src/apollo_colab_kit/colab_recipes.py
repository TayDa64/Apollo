"""Pure-Python 3-Stage Colab QLoRA Training Recipes & Verifiable Math Helpers.

Strictly pure Python (stdlib + Pydantic v2 + ``apollo_colab_kit.schemas`` only —
ZERO ``torch``, ``transformers``, ``trl``, ``peft``, ``unsloth``, ``numpy``,
``scipy``, or ``multimodal_gen`` imports at module import time).

Implements the 3-stage Slow-Loop post-training recipe from the Apollo RSI Blueprint (§5.3):
- **Stage 1 — Verified SFT (ReST^EM)**: Rank-bounded LoRA (``r in [16, 32]``),
  frozen Gemma 4 base weights, 100% schema-valid accumulation records.
- **Stage 2 — Preference Alignment (DPO + KTO)**:
  - DPO (``beta=0.1``, ``min_reward_margin=0.15``) on pairwise multi-take / Frontier-vs-Local shards.
  - KTO (Ethayarajh et al., 2024; ``beta=0.1``, ``lambda_undesirable=1.33 > lambda_desirable=1.0``)
    on unpaired binary kept/undone studio telemetry.
- **Stage 3 — Online RLVR (Dr. GRPO + DAPO)**:
  - DAPO Dynamic Sampling: drops zero/low-variance groups (``Var(R) < 1e-4``) and
    all-failed groups (``max(R) < 0.25``).
  - Dr. GRPO Unbiased Advantage: ``A_i = R_i - mean(R)`` (NO division by ``std(R)``).
  - Asymmetric Clip-Higher: ``eps_low=0.20``, ``eps_high=0.28``, ``beta_kl in [0.02, 0.05]``,
    GGUF export (``Q4_K_M`` or ``Q8_0``).
"""

from __future__ import annotations

import math
from typing import Any, Dict, List, Literal, Mapping, Sequence, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator

from .schemas.rsi_records import RsiBundleManifestV1, validate_rsi_bundle_manifest
from .schemas.score_plan import _reject_bool

COLAB_CONFIG_SCHEMA_VERSION: Literal["apollo_colab_training_config_v1"] = (
    "apollo_colab_training_config_v1"
)
COLAB_RUN_MANIFEST_SCHEMA_VERSION: Literal["apollo_colab_run_manifest_v1"] = (
    "apollo_colab_run_manifest_v1"
)

GgufQuantLiteral = Literal["Q4_K_M", "Q8_0"]

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)
_EPS: float = 1e-12


# =============================================================================
# PYDANTIC V2 TRAINING CONFIGURATION SCHEMAS (extra="forbid", frozen=True)
# =============================================================================


class Stage1SftConfigV1(BaseModel):
    """Stage 1 — Verified SFT (ReST^EM) with rank-bounded LoRA & frozen Gemma 4 base."""

    model_config = _STRICT_CONFIG

    lora_r: int = Field(default=16, ge=16, le=32)
    lora_alpha: int = Field(default=32, ge=16, le=64)
    lora_dropout: float = Field(default=0.05, ge=0.0, le=0.5)
    target_modules: Tuple[str, ...] = (
        "q_proj",
        "k_proj",
        "v_proj",
        "o_proj",
        "gate_proj",
        "up_proj",
        "down_proj",
    )
    freeze_base_weights: Literal[True] = True
    require_schema_valid_records: Literal[True] = True
    learning_rate: float = Field(default=2e-4, gt=0.0, le=1e-2)
    num_epochs: int = Field(default=2, ge=1, le=20)
    batch_size: int = Field(default=4, ge=1, le=128)
    grad_accum_steps: int = Field(default=4, ge=1, le=128)
    max_seq_length: int = Field(default=4096, ge=512, le=32768)

    @field_validator(
        "lora_r",
        "lora_alpha",
        "lora_dropout",
        "learning_rate",
        "num_epochs",
        "batch_size",
        "grad_accum_steps",
        "max_seq_length",
        mode="before",
    )
    @classmethod
    def _reject_bool_sft_nums(cls, v: Any) -> Any:
        return _reject_bool(v, "stage1_sft numeric field")


class Stage2PreferenceConfigV1(BaseModel):
    """Stage 2 — Preference Alignment (DPO + Kahneman-Tversky KTO)."""

    model_config = _STRICT_CONFIG

    dpo_beta: float = Field(default=0.1, gt=0.0, le=2.0)
    dpo_min_reward_margin: float = Field(default=0.15, ge=0.0, le=1.0)
    kto_beta: float = Field(default=0.1, gt=0.0, le=2.0)
    kto_lambda_desirable: float = Field(default=1.0, gt=0.0, le=10.0)
    kto_lambda_undesirable: float = Field(default=1.33, gt=0.0, le=10.0)
    learning_rate: float = Field(default=5e-5, gt=0.0, le=1e-2)
    num_epochs: int = Field(default=1, ge=1, le=10)
    batch_size: int = Field(default=2, ge=1, le=64)
    grad_accum_steps: int = Field(default=4, ge=1, le=128)

    @field_validator(
        "dpo_beta",
        "dpo_min_reward_margin",
        "kto_beta",
        "kto_lambda_desirable",
        "kto_lambda_undesirable",
        "learning_rate",
        "num_epochs",
        "batch_size",
        "grad_accum_steps",
        mode="before",
    )
    @classmethod
    def _reject_bool_pref_nums(cls, v: Any) -> Any:
        return _reject_bool(v, "stage2_preference numeric field")

    @model_validator(mode="after")
    def _enforce_loss_aversion(self) -> "Stage2PreferenceConfigV1":
        if self.kto_lambda_undesirable <= self.kto_lambda_desirable:
            raise ValueError(
                f"KTO requires loss aversion (kto_lambda_undesirable={self.kto_lambda_undesirable} "
                f"must exceed kto_lambda_desirable={self.kto_lambda_desirable})"
            )
        return self


class Stage3RlvrConfigV1(BaseModel):
    """Stage 3 — Online RLVR (Dr. GRPO + DAPO Clip-Higher + GGUF Export)."""

    model_config = _STRICT_CONFIG

    algorithm: Literal["dr_grpo_dapo"] = "dr_grpo_dapo"
    eps_low: float = Field(default=0.20, gt=0.0, lt=1.0)
    eps_high: float = Field(default=0.28, gt=0.0, lt=1.0)
    beta_kl: float = Field(default=0.03, ge=0.02, le=0.05)
    min_group_var: float = Field(default=1e-4, gt=0.0, le=1.0)
    min_group_max_reward: float = Field(default=0.25, ge=0.0, le=1.0)
    group_size: int = Field(default=8, ge=2, le=64)
    normalize_advantage_by_std: Literal[False] = False
    learning_rate: float = Field(default=1e-5, gt=0.0, le=1e-2)
    max_steps: int = Field(default=200, ge=1, le=100000)
    gguf_quant: GgufQuantLiteral = "Q4_K_M"

    @field_validator(
        "eps_low",
        "eps_high",
        "beta_kl",
        "min_group_var",
        "min_group_max_reward",
        "group_size",
        "learning_rate",
        "max_steps",
        mode="before",
    )
    @classmethod
    def _reject_bool_rlvr_nums(cls, v: Any) -> Any:
        return _reject_bool(v, "stage3_rlvr numeric field")

    @model_validator(mode="after")
    def _enforce_clip_higher(self) -> "Stage3RlvrConfigV1":
        if self.eps_high <= self.eps_low:
            raise ValueError(
                f"DAPO Clip-Higher requires eps_high ({self.eps_high}) > eps_low ({self.eps_low})"
            )
        return self


class ColabTrainingConfigV1(BaseModel):
    """Complete 3-stage QLoRA + RLVR + GGUF Colab recipe configuration."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["apollo_colab_training_config_v1"] = COLAB_CONFIG_SCHEMA_VERSION
    base_model_id: str = Field(default="google/gemma-4-E4B-it", min_length=1)
    output_model_name: str = Field(default="apollo-gemma4-rsi", min_length=1)
    seed: int = Field(default=42, ge=0)
    use_4bit_qlora: bool = True
    stage1_sft: Stage1SftConfigV1 = Field(default_factory=Stage1SftConfigV1)
    stage2_preference: Stage2PreferenceConfigV1 = Field(default_factory=Stage2PreferenceConfigV1)
    stage3_rlvr: Stage3RlvrConfigV1 = Field(default_factory=Stage3RlvrConfigV1)

    @field_validator("seed", mode="before")
    @classmethod
    def _reject_bool_seed(cls, v: Any) -> Any:
        return _reject_bool(v, "seed")

    def to_schema_dict(self) -> Dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


# =============================================================================
# PURE-PYTHON VERIFIABLE MATH HELPERS (ZERO TORCH / NUMPY DEPS)
# =============================================================================


def _to_finite_float(value: Any, name: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ValueError(f"{name} must be a finite numeric value, got {value!r}")
    fval = float(value)
    if not math.isfinite(fval):
        raise ValueError(f"{name} must be finite, got {value!r}")
    return fval


def _stable_sigmoid(x: float) -> float:
    """Overflow-safe logistic sigmoid in pure Python."""
    if x >= 0.0:
        z = math.exp(-x)
        return 1.0 / (1.0 + z)
    z = math.exp(x)
    return z / (1.0 + z)


def filter_dapo_groups(
    groups: Sequence[Sequence[float]],
    *,
    min_var: float = 1e-4,
    min_max_reward: float = 0.25,
) -> Tuple[List[int], Dict[str, int]]:
    """DAPO Dynamic Sampling filter (Yu et al., Mar 2025).

    Drops rollout groups that provide zero/degenerate policy gradient signal:
    - Empty groups
    - Groups containing non-finite rewards
    - Zero- or low-variance groups: ``Var(R) < min_var`` (default ``1e-4``)
    - All-failed groups: ``max(R) < min_max_reward`` (default ``0.25``)

    Returns ``(kept_indices, dropped_stats)``.
    """
    min_var_f = _to_finite_float(min_var, "min_var")
    min_max_f = _to_finite_float(min_max_reward, "min_max_reward")
    if min_var_f < 0.0:
        raise ValueError("min_var must be >= 0.0")

    kept_indices: List[int] = []
    dropped_empty = 0
    dropped_non_finite = 0
    dropped_low_variance = 0
    dropped_all_failed = 0
    dropped_both = 0
    dropped_total = 0

    for idx, group in enumerate(groups):
        if len(group) == 0:
            dropped_empty += 1
            dropped_total += 1
            continue

        parsed: List[float] = []
        valid = True
        for val in group:
            if isinstance(val, bool) or not isinstance(val, (int, float)) or not math.isfinite(float(val)):
                valid = False
                break
            parsed.append(float(val))

        if not valid:
            dropped_non_finite += 1
            dropped_total += 1
            continue

        mean_r = sum(parsed) / float(len(parsed))
        var_r = sum((r - mean_r) ** 2 for r in parsed) / float(len(parsed))
        max_r = max(parsed)

        is_low_var = var_r < min_var_f
        is_all_failed = max_r < min_max_f

        if is_low_var or is_all_failed:
            if is_low_var:
                dropped_low_variance += 1
            if is_all_failed:
                dropped_all_failed += 1
            if is_low_var and is_all_failed:
                dropped_both += 1
            dropped_total += 1
            continue

        kept_indices.append(idx)

    dropped_stats: Dict[str, int] = {
        "total": len(groups),
        "kept": len(kept_indices),
        "dropped_total": dropped_total,
        "dropped_empty": dropped_empty,
        "dropped_non_finite": dropped_non_finite,
        "dropped_low_variance": dropped_low_variance,
        "dropped_all_failed": dropped_all_failed,
        "dropped_both": dropped_both,
    }
    return kept_indices, dropped_stats


def compute_dr_grpo_advantages(rewards: Sequence[float]) -> List[float]:
    """Dr. GRPO unbiased group advantages (Liu et al., Mar 2025).

    Computes ``A_i = R_i - mean(R)`` strictly **without** dividing by ``std(R)``,
    eliminating easy-prompt gradient spikes and length-bias distortion.
    """
    if len(rewards) == 0:
        return []
    parsed = [_to_finite_float(r, f"rewards[{i}]") for i, r in enumerate(rewards)]
    mean_r = sum(parsed) / float(len(parsed))
    return [r - mean_r for r in parsed]


def compute_kto_loss(
    log_ratios: Sequence[float],
    labels: Sequence[Union[bool, int]],
    *,
    beta: float = 0.1,
    z_ref: float = 0.0,
    lambda_desirable: float = 1.0,
    lambda_undesirable: float = 1.33,
) -> float:
    """Compute Kahneman-Tversky Optimization (KTO) loss (Ethayarajh et al., 2024).

    Formula:
        ``L_KTO = mean_i [ lambda(s_i) * (1 - sigmoid(s_i * beta * (log_ratio_i - z_ref))) ]``
    where ``s_i = +1`` for desirable samples (``True`` / ``1``) with weight
    ``lambda_desirable`` (default ``1.0``) and ``s_i = -1`` for undesirable samples
    (``False`` / ``0`` / ``-1``) with loss-aversion weight ``lambda_undesirable``
    (default ``1.33``).
    """
    if len(log_ratios) == 0:
        raise ValueError("log_ratios must be non-empty")
    if len(log_ratios) != len(labels):
        raise ValueError(
            f"log_ratios length ({len(log_ratios)}) must match labels length ({len(labels)})"
        )

    beta_f = _to_finite_float(beta, "beta")
    z_ref_f = _to_finite_float(z_ref, "z_ref")
    lam_d = _to_finite_float(lambda_desirable, "lambda_desirable")
    lam_u = _to_finite_float(lambda_undesirable, "lambda_undesirable")

    if beta_f <= 0.0:
        raise ValueError("beta must be > 0.0")
    if lam_d <= 0.0 or lam_u <= 0.0:
        raise ValueError("lambda_desirable and lambda_undesirable must be > 0.0")

    losses: List[float] = []
    for idx, (lr_raw, lbl) in enumerate(zip(log_ratios, labels)):
        lr = _to_finite_float(lr_raw, f"log_ratios[{idx}]")
        if lbl is True or (isinstance(lbl, int) and not isinstance(lbl, bool) and lbl == 1):
            sign = 1.0
            weight = lam_d
        elif lbl is False or (isinstance(lbl, int) and not isinstance(lbl, bool) and lbl in (0, -1)):
            sign = -1.0
            weight = lam_u
        else:
            raise ValueError(
                f"labels[{idx}] must be bool or in {{-1, 0, 1}}, got {lbl!r}"
            )
        margin = sign * beta_f * (lr - z_ref_f)
        losses.append(weight * (1.0 - _stable_sigmoid(margin)))

    return sum(losses) / float(len(losses))


def filter_dpo_pairs(
    records: Sequence[Mapping[str, Any]],
    *,
    min_margin: float = 0.15,
) -> List[Dict[str, Any]]:
    """Filter pairwise DPO records enforcing ``reward_margin >= min_margin`` and lineage safety.

    Accepts ``PreferenceRecordV1`` dicts (``chosen_plan`` / ``rejected_plan``) or
    generic pairwise dicts (``chosen`` / ``rejected``). Drops non-DPO records,
    records missing pairs, records with ``synthetic_depth > 1``, and records whose
    margin falls below ``min_margin``.
    """
    min_margin_f = _to_finite_float(min_margin, "min_margin")
    kept: List[Dict[str, Any]] = []

    for rec in records:
        if not isinstance(rec, Mapping):
            continue
        objective = rec.get("objective")
        if objective is not None and str(objective).strip().lower() != "dpo":
            continue

        chosen = rec.get("chosen_plan") if rec.get("chosen_plan") is not None else rec.get("chosen")
        rejected = (
            rec.get("rejected_plan") if rec.get("rejected_plan") is not None else rec.get("rejected")
        )
        if chosen is None or rejected is None:
            continue

        depth = rec.get("synthetic_depth")
        if depth is not None:
            if isinstance(depth, bool) or not isinstance(depth, int) or depth > 1 or depth < 0:
                continue

        raw_margin = rec.get("reward_margin")
        margin: float
        if (
            raw_margin is not None
            and not isinstance(raw_margin, bool)
            and isinstance(raw_margin, (int, float))
            and math.isfinite(float(raw_margin))
        ):
            margin = float(raw_margin)
        else:
            c_rew = rec.get("chosen_reward")
            r_rew = rec.get("rejected_reward")
            if (
                c_rew is None
                or r_rew is None
                or isinstance(c_rew, bool)
                or isinstance(r_rew, bool)
                or not isinstance(c_rew, (int, float))
                or not isinstance(r_rew, (int, float))
            ):
                continue
            c_f = float(c_rew)
            r_f = float(r_rew)
            if not (math.isfinite(c_f) and math.isfinite(r_f)):
                continue
            margin = c_f - r_f

        if margin + _EPS < min_margin_f:
            continue

        out = dict(rec)
        out["reward_margin"] = round(margin, 6)
        kept.append(out)

    return kept


def build_colab_run_manifest(
    bundle_manifest: Union[RsiBundleManifestV1, Mapping[str, Any]],
    config: Union[ColabTrainingConfigV1, Mapping[str, Any]],
) -> Dict[str, Any]:
    """Validate an RSI bundle manifest + Colab training config and emit a run manifest.

    Raises ``pydantic.ValidationError`` if anti-collapse invariants fail (e.g.,
    ``human_midi_ratio < 0.30``, golden leakage, ``self_local_synthetic_ratio > 0.10``,
    or invalid LoRA/RLVR hyperparameters).
    """
    validated_bundle = validate_rsi_bundle_manifest(
        bundle_manifest
        if isinstance(bundle_manifest, RsiBundleManifestV1)
        else dict(bundle_manifest)
    )
    validated_config = (
        config
        if isinstance(config, ColabTrainingConfigV1)
        else ColabTrainingConfigV1.model_validate(dict(config))
    )

    return {
        "schema_version": COLAB_RUN_MANIFEST_SCHEMA_VERSION,
        "bundle_id": validated_bundle.bundle_id,
        "created_utc": validated_bundle.created_utc,
        "base_model_id": validated_config.base_model_id,
        "output_model_name": validated_config.output_model_name,
        "seed": validated_config.seed,
        "use_4bit_qlora": validated_config.use_4bit_qlora,
        "gguf_quant": validated_config.stage3_rlvr.gguf_quant,
        "total_records": validated_bundle.total_records,
        "golden_prompts_sha256": validated_bundle.golden_prompts_sha256,
        "zero_golden_leakage_verified": (
            validated_bundle.golden_leakage_checked and validated_bundle.golden_overlap_count == 0
        ),
        "mix_ratios": {
            "human_midi_ratio": validated_bundle.human_midi_ratio,
            "frontier_distill_ratio": validated_bundle.frontier_distill_ratio,
            "studio_pref_ratio": validated_bundle.studio_pref_ratio,
            "self_local_synthetic_ratio": validated_bundle.self_local_synthetic_ratio,
        },
        "stages": [
            {
                "stage_id": "stage1_verified_sft",
                "shard": "sft.jsonl",
                "lora_r": validated_config.stage1_sft.lora_r,
                "lora_alpha": validated_config.stage1_sft.lora_alpha,
                "freeze_base_weights": validated_config.stage1_sft.freeze_base_weights,
                "require_schema_valid_records": validated_config.stage1_sft.require_schema_valid_records,
                "num_epochs": validated_config.stage1_sft.num_epochs,
            },
            {
                "stage_id": "stage2_dpo_kto",
                "dpo_shard": "dpo.jsonl",
                "kto_shard": "kto.jsonl",
                "dpo_beta": validated_config.stage2_preference.dpo_beta,
                "dpo_min_reward_margin": validated_config.stage2_preference.dpo_min_reward_margin,
                "kto_beta": validated_config.stage2_preference.kto_beta,
                "kto_lambda_desirable": validated_config.stage2_preference.kto_lambda_desirable,
                "kto_lambda_undesirable": validated_config.stage2_preference.kto_lambda_undesirable,
            },
            {
                "stage_id": "stage3_dr_grpo_dapo",
                "prompts_shard": "grpo_prompts.jsonl",
                "algorithm": validated_config.stage3_rlvr.algorithm,
                "eps_low": validated_config.stage3_rlvr.eps_low,
                "eps_high": validated_config.stage3_rlvr.eps_high,
                "beta_kl": validated_config.stage3_rlvr.beta_kl,
                "min_group_var": validated_config.stage3_rlvr.min_group_var,
                "min_group_max_reward": validated_config.stage3_rlvr.min_group_max_reward,
                "normalize_advantage_by_std": validated_config.stage3_rlvr.normalize_advantage_by_std,
            },
            {
                "stage_id": "stage4_gguf_and_eval_gate",
                "gguf_quant": validated_config.stage3_rlvr.gguf_quant,
                "promotion_harness": "apollo_colab_kit.eval_gate.evaluate_candidate_checkpoint",
            },
        ],
        "training_config": validated_config.to_schema_dict(),
        "bundle_manifest": validated_bundle.to_schema_dict(),
    }


__all__ = [
    "COLAB_CONFIG_SCHEMA_VERSION",
    "COLAB_RUN_MANIFEST_SCHEMA_VERSION",
    "GgufQuantLiteral",
    "Stage1SftConfigV1",
    "Stage2PreferenceConfigV1",
    "Stage3RlvrConfigV1",
    "ColabTrainingConfigV1",
    "filter_dapo_groups",
    "compute_dr_grpo_advantages",
    "compute_kto_loss",
    "filter_dpo_pairs",
    "build_colab_run_manifest",
]
