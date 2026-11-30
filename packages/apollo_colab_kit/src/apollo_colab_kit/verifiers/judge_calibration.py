"""Offline cross-family, position-swapped LLM-as-a-Judge calibration harness.

Implements Apollo's Blueprint §4.4 & §5.5 LLM-as-a-Judge safety guardrails:
- Pure Python (stdlib + Pydantic v2 ONLY; zero heavy deps).
- Deterministic verifiers own 100% of hard gates; optional LLM judge is strictly
  offline, cross-family, position-swapped, and weight-capped at ``gamma <= 0.15``.
- Auto-disables (``effective_gamma = 0.0``) whenever:
  * judge and generator belong to the same model family (self-judging),
  * position-swapped flip rate exceeds ``0.05`` (5%), OR
  * Cohen's kappa against human + deterministic reference ratings is ``< 0.75``.
- Calibrated reward formula: ``R_cal = (1 - gamma) * R_det + gamma * R_judge``.
"""

from __future__ import annotations

import math
import re
from collections import Counter
from typing import Any, List, Optional, Sequence

from pydantic import BaseModel, ConfigDict, Field, field_validator

MAX_JUDGE_GAMMA = 0.15
MIN_COHENS_KAPPA = 0.75
MAX_POSITION_FLIP_RATE = 0.05

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)

_KNOWN_FAMILIES = (
    "gemma",
    "gemini",
    "claude",
    "anthropic",
    "gpt",
    "openai",
    "o1",
    "o3",
    "o4",
    "codex",
    "llama",
    "qwen",
    "mistral",
    "deepseek",
    "phi",
)

_POSITIONAL_INVERSE = {
    "a": "b",
    "b": "a",
    "first": "second",
    "second": "first",
    "left": "right",
    "right": "left",
    "1": "2",
    "2": "1",
    "0": "1",
}


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


def _clamp01(value: float) -> float:
    if not math.isfinite(value):
        return 0.0
    return max(0.0, min(1.0, float(value)))


def _normalize_family(raw: Optional[str]) -> str:
    cleaned = re.sub(r"[^a-z0-9]+", " ", str(raw or "").strip().lower()).strip()
    if not cleaned:
        return ""
    tokens = cleaned.split()
    joined = "".join(tokens)
    for fam in _KNOWN_FAMILIES:
        if fam in tokens or joined.startswith(fam):
            if fam == "anthropic":
                return "claude"
            if fam in ("openai", "codex", "o1", "o3", "o4"):
                return "gpt"
            return fam
    return tokens[0]


def _normalize_vote(vote: Any) -> str:
    if isinstance(vote, bool):
        return "true" if vote else "false"
    return str(vote).strip().lower()


class JudgeCalibrationResult(BaseModel):
    """Strict Pydantic v2 result of offline LLM-as-a-Judge calibration."""

    model_config = _STRICT_CONFIG

    enabled: bool
    effective_gamma: float = Field(..., ge=0.0, le=MAX_JUDGE_GAMMA)
    requested_gamma: float = Field(..., ge=0.0, le=1.0)
    cohens_kappa: float = Field(..., ge=-1.0, le=1.0)
    position_flip_rate: float = Field(..., ge=0.0, le=1.0)
    cross_family_verified: bool = True
    judge_family: Optional[str] = None
    generator_family: Optional[str] = None
    sample_count: int = Field(..., ge=0)
    reasons: List[str] = Field(default_factory=list)

    @field_validator(
        "effective_gamma",
        "requested_gamma",
        "cohens_kappa",
        "position_flip_rate",
        "sample_count",
        mode="before",
    )
    @classmethod
    def _no_bool_nums(cls, v: Any) -> Any:
        return _reject_bool(v, "judge calibration numeric field")

    def to_schema_dict(self) -> dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


def compute_cohens_kappa(
    rater_a: Sequence[Any],
    rater_b: Sequence[Any],
) -> float:
    """Compute unweighted Cohen's kappa between two equal-length label sequences.

    Returns a float in ``[-1.0, 1.0]``.
    """
    if len(rater_a) != len(rater_b):
        raise ValueError(
            f"rater_a and rater_b must have equal length, got {len(rater_a)} vs {len(rater_b)}"
        )
    n = len(rater_a)
    if n == 0:
        raise ValueError("Cannot compute Cohen's kappa on empty sequences")

    norm_a = [_normalize_vote(x) for x in rater_a]
    norm_b = [_normalize_vote(x) for x in rater_b]

    agree = sum(1 for a, b in zip(norm_a, norm_b) if a == b)
    p_o = agree / float(n)

    counts_a = Counter(norm_a)
    counts_b = Counter(norm_b)
    categories = set(counts_a.keys()) | set(counts_b.keys())
    p_e = sum((counts_a[c] / float(n)) * (counts_b[c] / float(n)) for c in categories)

    denom = 1.0 - p_e
    if abs(denom) <= 1e-12:
        return 1.0 if abs(p_o - 1.0) <= 1e-12 else 0.0

    kappa = (p_o - p_e) / denom
    return round(max(-1.0, min(1.0, kappa)), 6)


def compute_position_flip_rate(
    ab_votes: Sequence[Any],
    ba_votes: Sequence[Any],
    *,
    votes_are_positional: bool = False,
) -> float:
    """Compute position-swapped flip rate in ``[0.0, 1.0]``.

    Args:
        ab_votes: Judge decisions for presentation order ``(A, B)``.
        ba_votes: Judge decisions for swapped presentation order ``(B, A)``.
        votes_are_positional:
            - When ``False`` (default), votes represent candidate identity (e.g.
              ``"A"`` means candidate A in both ``ab_votes`` and ``ba_votes``), so
              a flip occurs whenever ``ab_votes[i] != ba_votes[i]``.
            - When ``True``, votes represent raw presentation slot (e.g. ``"first"``
              / ``"second"`` or raw ``"A"``/``"B"`` slot), so ``ba_votes`` is
              slot-inverted before comparing consistency (ties remain ties).
    """
    if len(ab_votes) != len(ba_votes):
        raise ValueError(
            f"ab_votes and ba_votes must have equal length, got {len(ab_votes)} vs {len(ba_votes)}"
        )
    n = len(ab_votes)
    if n == 0:
        raise ValueError("Cannot compute position flip rate on empty sequences")

    flips = 0
    for raw_ab, raw_ba in zip(ab_votes, ba_votes):
        va = _normalize_vote(raw_ab)
        vb = _normalize_vote(raw_ba)
        if votes_are_positional:
            vb = _POSITIONAL_INVERSE.get(vb, vb)
        if va != vb:
            flips += 1

    return round(flips / float(n), 6)


def calibrate_judge(
    ab_votes: Sequence[Any],
    ba_votes: Sequence[Any],
    judge_labels: Sequence[Any],
    reference_labels: Sequence[Any],
    requested_gamma: float = MAX_JUDGE_GAMMA,
    *,
    judge_family: Optional[str] = None,
    generator_family: Optional[str] = None,
    min_kappa: float = MIN_COHENS_KAPPA,
    max_flip_rate: float = MAX_POSITION_FLIP_RATE,
    max_gamma: float = MAX_JUDGE_GAMMA,
    votes_are_positional: bool = False,
    require_explicit_families: bool = False,
) -> JudgeCalibrationResult:
    """Validate an offline LLM-as-a-Judge against cross-family, flip-rate, and kappa gates.

    Hard invariants:
    - Cross-family check: judge family must differ from generator family.
    - ``position_flip_rate <= max_flip_rate`` (default ``0.05``).
    - ``cohens_kappa >= min_kappa`` (default ``0.75``).
    - ``effective_gamma`` is hard-capped at ``min(max_gamma, 0.15)``.
    - If ANY check fails, auto-disables with ``enabled=False`` and ``effective_gamma=0.0``.
    """
    req_gamma = float(_reject_bool(requested_gamma, "requested_gamma"))
    if not math.isfinite(req_gamma) or req_gamma < 0.0:
        raise ValueError(f"requested_gamma must be finite and >= 0.0, got {requested_gamma}")
    req_gamma_clamped = min(1.0, req_gamma)
    hard_cap = min(MAX_JUDGE_GAMMA, max(0.0, float(max_gamma)))

    flip_rate = compute_position_flip_rate(
        ab_votes, ba_votes, votes_are_positional=votes_are_positional
    )
    kappa = compute_cohens_kappa(judge_labels, reference_labels)

    norm_judge = _normalize_family(judge_family)
    norm_gen = _normalize_family(generator_family)

    reasons: List[str] = []
    cross_family_ok = True
    if require_explicit_families and (not norm_judge or not norm_gen):
        cross_family_ok = False
        reasons.append("missing_explicit_model_family")
    elif norm_judge and norm_gen and norm_judge == norm_gen:
        cross_family_ok = False
        reasons.append(
            f"same_model_family_blocked: judge='{norm_judge}' matches generator='{norm_gen}'"
        )

    if flip_rate > float(max_flip_rate):
        reasons.append(
            f"position_flip_rate_exceeded: {flip_rate:.4f} > {float(max_flip_rate):.4f}"
        )

    if kappa < float(min_kappa):
        reasons.append(
            f"cohens_kappa_below_threshold: {kappa:.4f} < {float(min_kappa):.4f}"
        )

    enabled = len(reasons) == 0 and req_gamma_clamped > 0.0
    effective_gamma = round(min(req_gamma_clamped, hard_cap), 6) if enabled else 0.0
    if enabled and req_gamma_clamped > hard_cap:
        reasons.append(
            f"requested_gamma_capped: {req_gamma_clamped:.4f} -> {effective_gamma:.4f}"
        )

    return JudgeCalibrationResult(
        enabled=enabled,
        effective_gamma=effective_gamma,
        requested_gamma=round(req_gamma_clamped, 6),
        cohens_kappa=kappa,
        position_flip_rate=flip_rate,
        cross_family_verified=cross_family_ok,
        judge_family=norm_judge or None,
        generator_family=norm_gen or None,
        sample_count=len(judge_labels),
        reasons=reasons,
    )


def combine_calibrated_reward(
    r_det: float,
    r_judge: float,
    calibration: JudgeCalibrationResult,
) -> float:
    """Compute ``R_cal = (1 - gamma) * R_det + gamma * R_judge`` with hard safety cap.

    When calibration is disabled (or ``effective_gamma == 0.0``), returns ``R_det`` unchanged.
    """
    det = _clamp01(float(_reject_bool(r_det, "r_det")))
    judge = _clamp01(float(_reject_bool(r_judge, "r_judge")))

    if not calibration.enabled or calibration.effective_gamma <= 0.0:
        return round(det, 6)

    gamma = min(MAX_JUDGE_GAMMA, max(0.0, float(calibration.effective_gamma)))
    combined = (1.0 - gamma) * det + gamma * judge
    return round(_clamp01(combined), 6)


__all__ = [
    "MAX_JUDGE_GAMMA",
    "MIN_COHENS_KAPPA",
    "MAX_POSITION_FLIP_RATE",
    "JudgeCalibrationResult",
    "compute_cohens_kappa",
    "compute_position_flip_rate",
    "calibrate_judge",
    "combine_calibrated_reward",
]
