"""4-Gate Automated Checkpoint Promotion Harness for Apollo Local (Gemma 4 GGUF).

Strictly pure Python (stdlib + Pydantic v2 + ``apollo_colab_kit`` only — zero
``torch``, ``numpy``, ``scipy``, ``librosa``, or ``multimodal_gen`` imports).

Enforces all 4 mandatory promotion gates from the Apollo RSI Blueprint (§5.3):
1. **Gate 1 — Frozen Golden Regression** (``tests/fixtures/golden_prompts.json``):
   100% ``ScorePlanV1`` validity + zero regression on all 22 golden prompts
   (BPM, key, scale/mode, genre, required/excluded instruments & drums, bar count,
   and section names).
2. **Gate 2 — Long-Tail Genre Adherence**:
   ``candidate_mean_r_det >= baseline_mean_r_det + 0.02`` AND zero per-genre
   regression ``> 0.03`` on rare styles
   (``tezeta_6_8``, ``ethio_jazz``, ``eskista``, ``g_funk``, ``amapiano``, ``neo_soul``).
3. **Gate 3 — Diversity & Anti-Collapse**:
   Mean inter-sample structural Jaccard ``<= 0.45`` AND pitch-class & rhythmic
   entropy drop ``<= 5%`` vs. prior promoted checkpoint.
4. **Gate 4 — Runtime Contract**:
   100% strict ``neural_io_v1`` pass rate AND ``p95_latency_ms <= budget_ms``
   (default ``4500.0`` ms).
"""

from __future__ import annotations

import json
import math
import re
from collections import defaultdict
from pathlib import Path
from typing import Any, Dict, Iterable, List, Literal, Mapping, Optional, Sequence, Set, Tuple, TypeGuard, Union

from pydantic import BaseModel, ConfigDict, Field, ValidationError, field_validator, model_validator

from .schemas.neural_io import NeuralGenerationResponse
from .schemas.score_plan import ScorePlanV1, _reject_bool, validate_score_plan
from .verifiers.midi_features import extract_plan_fingerprint, jaccard_similarity

PROMO_VERDICT_SCHEMA_VERSION: Literal["apollo_promo_verdict_v1"] = "apollo_promo_verdict_v1"

RARE_LONG_TAIL_GENRES: Tuple[str, ...] = (
    "tezeta_6_8",
    "ethio_jazz",
    "eskista",
    "g_funk",
    "amapiano",
    "neo_soul",
)

DEFAULT_LATENCY_BUDGET_MS: float = 4500.0

_EPS: float = 1e-9
_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)
_TOKEN_SPLIT_RE = re.compile(r"[^a-z0-9]+")

RecommendedActionLiteral = Literal["promote", "reject"]


# =============================================================================
# PYDANTIC V2 SCHEMAS (extra="forbid", frozen=True)
# =============================================================================


class GateResultV1(BaseModel):
    """Per-gate structured pass/fail result inside ``PromotionVerdictV1``."""

    model_config = _STRICT_CONFIG

    gate_id: str = Field(..., min_length=1)
    passed: bool
    details: str = ""
    metrics: Dict[str, float] = Field(default_factory=dict)
    blocking_reasons: List[str] = Field(default_factory=list)


class PromotionVerdictV1(BaseModel):
    """Automated 4-gate checkpoint promotion verdict (``apollo_promo_verdict_v1``)."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["apollo_promo_verdict_v1"] = PROMO_VERDICT_SCHEMA_VERSION
    approved: bool
    candidate_version: str = Field(..., min_length=1)
    candidate_sha256: str = Field(..., min_length=1)
    baseline_version: str = Field(..., min_length=1)
    gates: Dict[str, GateResultV1] = Field(..., min_length=1)
    blocking_reasons: List[str] = Field(default_factory=list)
    summary_metrics: Dict[str, float] = Field(default_factory=dict)
    recommended_action: RecommendedActionLiteral

    @model_validator(mode="after")
    def _validate_verdict_consistency(self) -> "PromotionVerdictV1":
        expected_action: RecommendedActionLiteral = "promote" if self.approved else "reject"
        if self.recommended_action != expected_action:
            raise ValueError(
                f"recommended_action={self.recommended_action!r} conflicts with approved={self.approved}"
            )
        all_gates_passed = all(gate.passed for gate in self.gates.values())
        if self.approved and not all_gates_passed:
            raise ValueError("approved=True is forbidden when one or more gates failed")
        if self.approved and self.blocking_reasons:
            raise ValueError("approved=True is forbidden when blocking_reasons is non-empty")
        return self

    def to_schema_dict(self) -> Dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


class EvalGateConfigV1(BaseModel):
    """Configuration thresholds for the 4-gate checkpoint promotion harness."""

    model_config = _STRICT_CONFIG

    candidate_version: str = Field(default="candidate", min_length=1)
    candidate_sha256: str = Field(default="0" * 64, min_length=1)
    baseline_version: str = Field(default="baseline", min_length=1)
    min_r_det_gain: float = Field(default=0.02, ge=0.0, le=1.0)
    max_rare_genre_regression: float = Field(default=0.03, ge=0.0, le=1.0)
    rare_genres: Tuple[str, ...] = RARE_LONG_TAIL_GENRES
    max_inter_sample_jaccard: float = Field(default=0.45, ge=0.0, le=1.0)
    max_entropy_drop_pct: float = Field(default=0.05, ge=0.0, le=1.0)
    latency_budget_ms: float = Field(default=DEFAULT_LATENCY_BUDGET_MS, gt=0.0)
    require_all_golden_prompts: bool = True
    bpm_tolerance: float = Field(default=2.0, ge=0.0)

    @field_validator(
        "min_r_det_gain",
        "max_rare_genre_regression",
        "max_inter_sample_jaccard",
        "max_entropy_drop_pct",
        "latency_budget_ms",
        "bpm_tolerance",
        mode="before",
    )
    @classmethod
    def _reject_bool_thresholds(cls, v: Any) -> Any:
        return _reject_bool(v, "eval_gate numeric threshold")


def validate_promotion_verdict(
    data: Union[PromotionVerdictV1, Mapping[str, Any]],
) -> PromotionVerdictV1:
    """Strictly validate a ``PromotionVerdictV1`` instance or dictionary."""
    if isinstance(data, PromotionVerdictV1):
        return data
    return PromotionVerdictV1.model_validate(data)


# =============================================================================
# PURE-PYTHON MATH & NORMALIZATION HELPERS
# =============================================================================


def _norm_id(value: Optional[str]) -> str:
    if not value:
        return ""
    tokens = [tok for tok in _TOKEN_SPLIT_RE.split(str(value).strip().lower()) if tok]
    return "_".join(tokens)


def _extract_tokens(values: Iterable[Optional[str]]) -> Set[str]:
    out: Set[str] = set()
    for val in values:
        if not val:
            continue
        raw = str(val).strip().lower()
        norm = _norm_id(raw)
        if norm:
            out.add(norm)
        for piece in _TOKEN_SPLIT_RE.split(raw):
            if piece:
                out.add(piece)
    return out


def _matches_item_token(expected: str, observed_tokens: Set[str], observed_raw: Sequence[str]) -> bool:
    exp_norm = _norm_id(expected)
    if not exp_norm:
        return True
    if exp_norm in observed_tokens:
        return True
    exp_parts = [p for p in exp_norm.split("_") if p]
    if exp_parts and all(p in observed_tokens for p in exp_parts):
        return True
    for raw in observed_raw:
        raw_norm = _norm_id(raw)
        if not raw_norm:
            continue
        if exp_norm == raw_norm or exp_norm in raw_norm.split("_"):
            return True
        if len(exp_norm) >= 3 and exp_norm in raw_norm:
            return True
    return False


def _is_finite_number(value: Any) -> TypeGuard[Union[int, float]]:
    return (
        isinstance(value, (int, float))
        and not isinstance(value, bool)
        and math.isfinite(float(value))
    )


def compute_p95(values: Sequence[float]) -> float:
    """Compute deterministic nearest-rank 95th percentile in pure Python."""
    clean = sorted(float(v) for v in values if _is_finite_number(v))
    if not clean:
        return 0.0
    rank = max(1, math.ceil(0.95 * len(clean)))
    idx = min(len(clean) - 1, rank - 1)
    return round(clean[idx], 6)


def compute_mean_inter_sample_jaccard(fingerprints: Sequence[Set[str]]) -> float:
    """Compute mean pairwise Jaccard similarity across all pairs ``i < j``."""
    n = len(fingerprints)
    if n < 2:
        return 0.0
    total = 0.0
    pairs = 0
    for i in range(n):
        fp_i = fingerprints[i]
        for j in range(i + 1, n):
            total += jaccard_similarity(fp_i, fingerprints[j])
            pairs += 1
    if pairs == 0:
        return 0.0
    return round(total / float(pairs), 6)


def resolve_default_golden_prompts_path() -> Path:
    """Locate ``tests/fixtures/golden_prompts.json`` walking up from this module."""
    here = Path(__file__).resolve()
    for parent in here.parents:
        candidate = parent / "tests" / "fixtures" / "golden_prompts.json"
        if candidate.is_file():
            return candidate
    raise FileNotFoundError(
        "Could not locate tests/fixtures/golden_prompts.json; pass golden_prompts_path explicitly."
    )


def _load_golden_prompts(golden_prompts_path: Optional[Union[str, Path]]) -> List[Dict[str, Any]]:
    path = Path(golden_prompts_path) if golden_prompts_path is not None else resolve_default_golden_prompts_path()
    raw = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(raw, list) or not raw:
        raise ValueError(f"Golden prompts file {path} must contain a non-empty JSON list")
    return [dict(item) for item in raw if isinstance(item, Mapping)]


def _index_golden_outputs(bundle: Mapping[str, Any]) -> Dict[str, Any]:
    raw = bundle.get("golden_outputs")
    if isinstance(raw, Mapping):
        return {str(k): v for k, v in raw.items()}
    if isinstance(raw, Sequence) and not isinstance(raw, (str, bytes)):
        indexed: Dict[str, Any] = {}
        for item in raw:
            if isinstance(item, Mapping):
                pid = item.get("id") or item.get("prompt_id")
                if pid:
                    indexed[str(pid)] = item
        return indexed
    return {}


def _unwrap_plan_and_meta(entry: Any) -> Tuple[Optional[Any], Dict[str, Any]]:
    """Extract raw ``score_plan`` candidate and sidecar metadata from an output entry."""
    if isinstance(entry, ScorePlanV1):
        return entry, {}
    if isinstance(entry, NeuralGenerationResponse):
        return entry.score_plan, {"neural_response": entry, "latency_ms": entry.latency_ms}
    if isinstance(entry, Mapping):
        if "score_plan" in entry:
            return entry.get("score_plan"), dict(entry)
        if "neural_response" in entry and isinstance(entry["neural_response"], Mapping):
            nested = entry["neural_response"]
            return nested.get("score_plan"), dict(entry)
        if "schema_version" in entry and entry.get("schema_version") == "score_plan_v1":
            return entry, dict(entry)
        if "sections" in entry and "tracks" in entry:
            return entry, dict(entry)
        return None, dict(entry)
    return None, {}


def _check_single_golden_prompt(
    golden: Mapping[str, Any],
    entry: Any,
    *,
    bpm_tolerance: float,
) -> Tuple[bool, bool, List[str]]:
    """Return ``(schema_valid, constraints_passed, reasons)`` for one golden prompt."""
    pid = str(golden.get("id") or "unknown_golden_prompt")
    if entry is None:
        return False, False, [f"golden[{pid}]: missing candidate output"]

    raw_plan, meta = _unwrap_plan_and_meta(entry)
    if raw_plan is None:
        return False, False, [f"golden[{pid}]: missing ScorePlanV1 payload"]

    try:
        plan = validate_score_plan(raw_plan)
    except (ValidationError, ValueError, TypeError) as exc:
        return False, False, [f"golden[{pid}]: invalid ScorePlanV1 ({exc})"]

    reasons: List[str] = []

    expected_genre = golden.get("expected_genre")
    if isinstance(expected_genre, str) and expected_genre.strip():
        if _norm_id(plan.genre) != _norm_id(expected_genre):
            reasons.append(
                f"golden[{pid}]: genre mismatch expected={expected_genre!r} got={plan.genre!r}"
            )

    expected_bpm = golden.get("expected_bpm")
    if _is_finite_number(expected_bpm):
        if abs(float(plan.bpm) - float(expected_bpm)) > bpm_tolerance + _EPS:
            reasons.append(
                f"golden[{pid}]: bpm mismatch expected={float(expected_bpm):.1f}±{bpm_tolerance:.1f} got={plan.bpm:.1f}"
            )

    expected_key = golden.get("expected_key")
    if isinstance(expected_key, str) and expected_key.strip():
        if plan.key.strip().upper() != expected_key.strip().upper():
            reasons.append(
                f"golden[{pid}]: key mismatch expected={expected_key!r} got={plan.key!r}"
            )

    expected_scale = golden.get("expected_scale")
    if isinstance(expected_scale, str) and expected_scale.strip():
        if _norm_id(plan.mode) != _norm_id(expected_scale):
            reasons.append(
                f"golden[{pid}]: scale/mode mismatch expected={expected_scale!r} got={plan.mode!r}"
            )

    # Bar count checks
    section_bars_sum = sum(sec.bars for sec in plan.sections)
    effective_bars = plan.duration_bars if plan.duration_bars is not None else section_bars_sum
    for bar_key in ("expected_target_bars", "expected_total_bars"):
        expected_bars = golden.get(bar_key)
        if _is_finite_number(expected_bars):
            target_b = int(expected_bars)
            if effective_bars != target_b or section_bars_sum != target_b:
                reasons.append(
                    f"golden[{pid}]: bar count mismatch expected={target_b} "
                    f"got duration_bars={plan.duration_bars} section_sum={section_bars_sum}"
                )
                break

    expected_sections = golden.get("expected_section_names")
    if isinstance(expected_sections, list) and expected_sections:
        expected_sec_norm = [_norm_id(s) for s in expected_sections]
        actual_names = [_norm_id(sec.name) for sec in plan.sections]
        actual_types = [_norm_id(sec.type) for sec in plan.sections]
        if actual_names != expected_sec_norm and actual_types != expected_sec_norm:
            reasons.append(
                f"golden[{pid}]: section sequence mismatch expected={expected_sec_norm} "
                f"got_names={actual_names} got_types={actual_types}"
            )

    # Collect active instruments & drum tokens
    inst_raw: List[str] = []
    drum_raw: List[str] = []
    for tr in plan.tracks:
        inst_raw.append(tr.instrument)
        if tr.role != "drums":
            inst_raw.append(tr.role)
        if tr.pattern_hint:
            inst_raw.append(tr.pattern_hint)
        if tr.role == "drums":
            drum_raw.append(tr.instrument)
            if tr.pattern_hint:
                drum_raw.append(tr.pattern_hint)

    meta_instruments = meta.get("instruments")
    if isinstance(meta_instruments, Sequence) and not isinstance(meta_instruments, (str, bytes)):
        inst_raw.extend(str(x) for x in meta_instruments if x)

    meta_drums = meta.get("drums")
    if isinstance(meta_drums, Sequence) and not isinstance(meta_drums, (str, bytes)):
        drum_raw.extend(str(x) for x in meta_drums if x)
        inst_raw.extend(str(x) for x in meta_drums if x)

    inst_tokens = _extract_tokens(inst_raw)
    drum_tokens = _extract_tokens(drum_raw)

    # Also allow instrument names matching drum elements (e.g. "808", "timpani")
    drum_and_inst_tokens = drum_tokens | inst_tokens
    drum_and_inst_raw = list(drum_raw) + list(inst_raw)

    req_instruments = golden.get("expected_instruments_include")
    if isinstance(req_instruments, list):
        for req in req_instruments:
            if not _matches_item_token(str(req), inst_tokens, inst_raw):
                reasons.append(f"golden[{pid}]: missing required instrument {req!r}")

    exc_instruments = golden.get("expected_instruments_exclude")
    if isinstance(exc_instruments, list):
        for exc in exc_instruments:
            if _matches_item_token(str(exc), inst_tokens, inst_raw):
                reasons.append(f"golden[{pid}]: contains excluded instrument {exc!r}")

    req_drums = golden.get("expected_drums_include")
    if isinstance(req_drums, list):
        for req_d in req_drums:
            if not _matches_item_token(str(req_d), drum_and_inst_tokens, drum_and_inst_raw):
                reasons.append(f"golden[{pid}]: missing required drum element {req_d!r}")

    exc_drums = golden.get("expected_drums_exclude")
    if isinstance(exc_drums, list):
        for exc_d in exc_drums:
            if _matches_item_token(str(exc_d), drum_tokens, drum_raw):
                reasons.append(f"golden[{pid}]: contains excluded drum element {exc_d!r}")

    return True, len(reasons) == 0, reasons


# =============================================================================
# GATE EVALUATORS
# =============================================================================


def _evaluate_gate1_golden(
    candidate_results: Mapping[str, Any],
    baseline_results: Mapping[str, Any],
    golden_prompts: Sequence[Mapping[str, Any]],
    cfg: EvalGateConfigV1,
) -> GateResultV1:
    cand_map = _index_golden_outputs(candidate_results)
    base_map = _index_golden_outputs(baseline_results)

    total = len(golden_prompts)
    valid_count = 0
    passed_count = 0
    regression_count = 0
    reasons: List[str] = []

    for gp in golden_prompts:
        pid = str(gp.get("id") or "")
        cand_entry = cand_map.get(pid)
        if cand_entry is None and not cfg.require_all_golden_prompts:
            continue

        cand_valid, cand_ok, cand_reasons = _check_single_golden_prompt(
            gp, cand_entry, bpm_tolerance=cfg.bpm_tolerance
        )
        if cand_valid:
            valid_count += 1
        if cand_ok:
            passed_count += 1
        else:
            base_entry = base_map.get(pid)
            if base_entry is not None:
                _b_valid, base_ok, _b_reasons = _check_single_golden_prompt(
                    gp, base_entry, bpm_tolerance=cfg.bpm_tolerance
                )
                if base_ok:
                    regression_count += 1
                    reasons.append(f"golden[{pid}]: regression vs baseline ({'; '.join(cand_reasons)})")
                else:
                    reasons.extend(cand_reasons)
            else:
                reasons.extend(cand_reasons)

    evaluated = total if cfg.require_all_golden_prompts else len(cand_map)
    valid_rate = (valid_count / float(evaluated)) if evaluated > 0 else 0.0
    pass_rate = (passed_count / float(evaluated)) if evaluated > 0 else 0.0

    if evaluated == 0:
        reasons.append("golden_regression: zero golden prompts evaluated")

    passed = len(reasons) == 0 and valid_rate >= 1.0 - _EPS and pass_rate >= 1.0 - _EPS
    return GateResultV1(
        gate_id="golden_regression",
        passed=passed,
        details=(
            f"Golden prompts: {passed_count}/{evaluated} passed "
            f"(ScorePlanV1 validity {valid_rate * 100.0:.1f}%, regressions={regression_count})."
        ),
        metrics={
            "golden_total": float(evaluated),
            "golden_valid_count": float(valid_count),
            "golden_passed_count": float(passed_count),
            "golden_valid_rate": round(valid_rate, 6),
            "golden_pass_rate": round(pass_rate, 6),
            "golden_regression_count": float(regression_count),
        },
        blocking_reasons=reasons,
    )


def _collect_samples(bundle: Mapping[str, Any]) -> List[Dict[str, Any]]:
    samples: List[Dict[str, Any]] = []
    raw_eval = bundle.get("eval_samples")
    if isinstance(raw_eval, Sequence) and not isinstance(raw_eval, (str, bytes)):
        for item in raw_eval:
            if isinstance(item, Mapping):
                samples.append(dict(item))
    if not samples:
        golden_map = _index_golden_outputs(bundle)
        for item in golden_map.values():
            if isinstance(item, Mapping):
                samples.append(dict(item))
    return samples


def _extract_r_det_stats(
    bundle: Mapping[str, Any],
) -> Tuple[Optional[float], Dict[str, float]]:
    samples = _collect_samples(bundle)
    all_scores: List[float] = []
    per_genre_scores: Dict[str, List[float]] = defaultdict(list)

    for sample in samples:
        score = sample.get("r_det")
        if score is None:
            score = sample.get("composite_reward")
        if not _is_finite_number(score):
            continue
        fscore = float(score)
        all_scores.append(fscore)

        genre = sample.get("genre") or sample.get("genre_id")
        if not genre:
            raw_plan, _ = _unwrap_plan_and_meta(sample)
            if isinstance(raw_plan, ScorePlanV1):
                genre = raw_plan.genre
            elif isinstance(raw_plan, Mapping):
                genre = raw_plan.get("genre")
        norm_g = _norm_id(str(genre)) if genre else ""
        if norm_g:
            per_genre_scores[norm_g].append(fscore)

    per_genre_means: Dict[str, float] = {
        g: round(sum(vals) / float(len(vals)), 6)
        for g, vals in per_genre_scores.items()
        if vals
    }

    explicit_per_genre = bundle.get("per_genre_r_det")
    if isinstance(explicit_per_genre, Mapping):
        for g, val in explicit_per_genre.items():
            norm_g = _norm_id(str(g))
            if norm_g and _is_finite_number(val) and norm_g not in per_genre_means:
                per_genre_means[norm_g] = round(float(val), 6)

    mean_r_det: Optional[float] = None
    if all_scores:
        mean_r_det = round(sum(all_scores) / float(len(all_scores)), 6)
    elif _is_finite_number(bundle.get("mean_r_det")):
        mean_r_det = round(float(bundle["mean_r_det"]), 6)
    elif per_genre_means:
        mean_r_det = round(sum(per_genre_means.values()) / float(len(per_genre_means)), 6)

    return mean_r_det, per_genre_means


def _evaluate_gate2_long_tail(
    candidate_results: Mapping[str, Any],
    baseline_results: Mapping[str, Any],
    cfg: EvalGateConfigV1,
) -> GateResultV1:
    cand_mean, cand_per_genre = _extract_r_det_stats(candidate_results)
    base_mean, base_per_genre = _extract_r_det_stats(baseline_results)

    reasons: List[str] = []
    if cand_mean is None:
        reasons.append("long_tail_genre: candidate mean R_det is missing")
    if base_mean is None:
        reasons.append("long_tail_genre: baseline mean R_det is missing")

    r_det_delta = 0.0
    if cand_mean is not None and base_mean is not None:
        r_det_delta = round(cand_mean - base_mean, 6)
        required = round(base_mean + cfg.min_r_det_gain, 6)
        if cand_mean + _EPS < base_mean + cfg.min_r_det_gain:
            reasons.append(
                f"long_tail_genre: mean R_det {cand_mean:.4f} < baseline+gain {required:.4f} "
                f"(baseline={base_mean:.4f}, delta={r_det_delta:+.4f}, required=+{cfg.min_r_det_gain:.4f})"
            )

    max_rare_drop = 0.0
    metrics: Dict[str, float] = {
        "candidate_mean_r_det": cand_mean if cand_mean is not None else 0.0,
        "baseline_mean_r_det": base_mean if base_mean is not None else 0.0,
        "r_det_delta": r_det_delta,
    }

    for rare_genre in cfg.rare_genres:
        rg = _norm_id(rare_genre)
        if rg not in base_per_genre:
            continue
        base_val = base_per_genre[rg]
        if rg not in cand_per_genre:
            reasons.append(f"long_tail_genre: rare genre '{rg}' missing from candidate evaluation")
            max_rare_drop = max(max_rare_drop, base_val)
            continue
        cand_val = cand_per_genre[rg]
        drop = round(base_val - cand_val, 6)
        metrics[f"rare_{rg}_delta"] = round(cand_val - base_val, 6)
        if drop > max_rare_drop:
            max_rare_drop = drop
        if drop > cfg.max_rare_genre_regression + _EPS:
            reasons.append(
                f"long_tail_genre: rare genre '{rg}' regressed by {drop:.4f} "
                f"(baseline={base_val:.4f} -> candidate={cand_val:.4f}, max_allowed={cfg.max_rare_genre_regression:.4f})"
            )

    metrics["max_rare_genre_drop"] = round(max_rare_drop, 6)
    passed = len(reasons) == 0
    return GateResultV1(
        gate_id="long_tail_genre",
        passed=passed,
        details=(
            f"Mean R_det delta={r_det_delta:+.4f} (min required +{cfg.min_r_det_gain:.4f}); "
            f"max rare-genre drop={max_rare_drop:.4f} (max allowed {cfg.max_rare_genre_regression:.4f})."
        ),
        metrics=metrics,
        blocking_reasons=reasons,
    )


def _extract_fingerprints(bundle: Mapping[str, Any]) -> List[Set[str]]:
    fps: List[Set[str]] = []
    for sample in _collect_samples(bundle):
        raw_fp = sample.get("fingerprint")
        if isinstance(raw_fp, (set, frozenset, list, tuple)):
            fp_set = {str(tok) for tok in raw_fp if tok is not None and str(tok)}
            if fp_set:
                fps.append(fp_set)
                continue
        raw_plan, _ = _unwrap_plan_and_meta(sample)
        if isinstance(raw_plan, ScorePlanV1):
            fp = extract_plan_fingerprint(raw_plan.to_schema_dict())
            if fp:
                fps.append(fp)
        elif isinstance(raw_plan, Mapping):
            fp = extract_plan_fingerprint(raw_plan)
            if fp:
                fps.append(fp)
    return fps


def _extract_mean_metric(
    bundle: Mapping[str, Any],
    sample_keys: Tuple[str, ...],
    top_keys: Tuple[str, ...],
) -> Optional[float]:
    vals: List[float] = []
    for sample in _collect_samples(bundle):
        for k in sample_keys:
            v = sample.get(k)
            if _is_finite_number(v):
                vals.append(float(v))
                break
    if vals:
        return round(sum(vals) / float(len(vals)), 6)
    for k in top_keys:
        v = bundle.get(k)
        if _is_finite_number(v):
            return round(float(v), 6)
    return None


def _evaluate_gate3_diversity(
    candidate_results: Mapping[str, Any],
    baseline_results: Mapping[str, Any],
    cfg: EvalGateConfigV1,
) -> GateResultV1:
    reasons: List[str] = []

    fps = _extract_fingerprints(candidate_results)
    if len(fps) >= 2:
        mean_jaccard = compute_mean_inter_sample_jaccard(fps)
    elif _is_finite_number(candidate_results.get("mean_inter_sample_jaccard")):
        mean_jaccard = round(float(candidate_results["mean_inter_sample_jaccard"]), 6)
    else:
        mean_jaccard = None

    if mean_jaccard is None:
        reasons.append("diversity_anti_collapse: unable to compute mean_inter_sample_jaccard (need >=2 samples)")
    elif mean_jaccard > cfg.max_inter_sample_jaccard + _EPS:
        reasons.append(
            f"diversity_anti_collapse: mean inter-sample structural Jaccard {mean_jaccard:.4f} "
            f"> max_allowed {cfg.max_inter_sample_jaccard:.4f}"
        )

    cand_pce = _extract_mean_metric(
        candidate_results,
        ("pitch_class_entropy", "pce"),
        ("pitch_class_entropy", "mean_pitch_class_entropy", "pce"),
    )
    base_pce = _extract_mean_metric(
        baseline_results,
        ("pitch_class_entropy", "pce"),
        ("pitch_class_entropy", "mean_pitch_class_entropy", "pce"),
    )

    cand_re = _extract_mean_metric(
        candidate_results,
        ("rhythmic_entropy", "rhythm_entropy"),
        ("rhythmic_entropy", "mean_rhythmic_entropy", "rhythm_entropy"),
    )
    base_re = _extract_mean_metric(
        baseline_results,
        ("rhythmic_entropy", "rhythm_entropy"),
        ("rhythmic_entropy", "mean_rhythmic_entropy", "rhythm_entropy"),
    )

    pce_drop_pct = 0.0
    if base_pce is not None and base_pce > _EPS:
        if cand_pce is None:
            reasons.append("diversity_anti_collapse: candidate pitch_class_entropy missing")
        else:
            pce_drop_pct = round((base_pce - cand_pce) / base_pce, 6)
            if pce_drop_pct > cfg.max_entropy_drop_pct + _EPS:
                reasons.append(
                    f"diversity_anti_collapse: pitch_class_entropy dropped {pce_drop_pct * 100.0:.2f}% "
                    f"(baseline={base_pce:.4f} -> candidate={cand_pce:.4f}, max_drop={cfg.max_entropy_drop_pct * 100.0:.1f}%)"
                )
    elif cand_pce is None:
        reasons.append("diversity_anti_collapse: pitch_class_entropy missing for both candidate and baseline")

    re_drop_pct = 0.0
    if base_re is not None and base_re > _EPS:
        if cand_re is None:
            reasons.append("diversity_anti_collapse: candidate rhythmic_entropy missing")
        else:
            re_drop_pct = round((base_re - cand_re) / base_re, 6)
            if re_drop_pct > cfg.max_entropy_drop_pct + _EPS:
                reasons.append(
                    f"diversity_anti_collapse: rhythmic_entropy dropped {re_drop_pct * 100.0:.2f}% "
                    f"(baseline={base_re:.4f} -> candidate={cand_re:.4f}, max_drop={cfg.max_entropy_drop_pct * 100.0:.1f}%)"
                )
    elif cand_re is None:
        reasons.append("diversity_anti_collapse: rhythmic_entropy missing for both candidate and baseline")

    passed = len(reasons) == 0
    return GateResultV1(
        gate_id="diversity_anti_collapse",
        passed=passed,
        details=(
            f"Mean Jaccard={mean_jaccard if mean_jaccard is not None else -1.0:.4f} "
            f"(max {cfg.max_inter_sample_jaccard:.4f}); "
            f"PCE drop={pce_drop_pct * 100.0:.2f}%, rhythmic entropy drop={re_drop_pct * 100.0:.2f}% "
            f"(max {cfg.max_entropy_drop_pct * 100.0:.1f}%)."
        ),
        metrics={
            "mean_inter_sample_jaccard": mean_jaccard if mean_jaccard is not None else 1.0,
            "candidate_pitch_class_entropy": cand_pce if cand_pce is not None else 0.0,
            "baseline_pitch_class_entropy": base_pce if base_pce is not None else 0.0,
            "pce_drop_pct": pce_drop_pct,
            "candidate_rhythmic_entropy": cand_re if cand_re is not None else 0.0,
            "baseline_rhythmic_entropy": base_re if base_re is not None else 0.0,
            "rhythmic_entropy_drop_pct": re_drop_pct,
        },
        blocking_reasons=reasons,
    )


def _evaluate_gate4_runtime(
    candidate_results: Mapping[str, Any],
    cfg: EvalGateConfigV1,
) -> GateResultV1:
    reasons: List[str] = []
    responses: List[Any] = []
    latencies: List[float] = []

    raw_runtime = candidate_results.get("runtime_responses")
    if isinstance(raw_runtime, Sequence) and not isinstance(raw_runtime, (str, bytes)):
        responses.extend(raw_runtime)

    if not responses:
        for sample in _collect_samples(candidate_results):
            if "neural_response" in sample and sample["neural_response"] is not None:
                responses.append(sample["neural_response"])
            elif isinstance(sample.get("latency_ms"), (int, float)) and not isinstance(
                sample.get("latency_ms"), bool
            ):
                latencies.append(float(sample["latency_ms"]))

    total_checked = 0
    valid_count = 0

    if responses:
        for idx, resp in enumerate(responses):
            total_checked += 1
            try:
                validated = (
                    resp
                    if isinstance(resp, NeuralGenerationResponse)
                    else NeuralGenerationResponse.model_validate(resp)
                )
            except (ValidationError, ValueError, TypeError) as exc:
                reasons.append(f"runtime_contract: response[{idx}] failed neural_io_v1 validation ({exc})")
                continue

            if not validated.success:
                reasons.append(
                    f"runtime_contract: response[{idx}] has success=False "
                    f"(error={validated.error_message!r})"
                )
                continue

            valid_count += 1
            if validated.latency_ms is not None and _is_finite_number(validated.latency_ms):
                latencies.append(float(validated.latency_ms))

        pass_rate = valid_count / float(total_checked)
    else:
        # Check sample-level neural_io_valid flags or top-level summary
        flag_samples = [
            s for s in _collect_samples(candidate_results) if isinstance(s.get("neural_io_valid"), bool)
        ]
        if flag_samples:
            total_checked = len(flag_samples)
            valid_count = sum(1 for s in flag_samples if s["neural_io_valid"] is True)
            pass_rate = valid_count / float(total_checked)
            if pass_rate < 1.0 - _EPS:
                reasons.append(
                    f"runtime_contract: neural_io_v1 pass rate {pass_rate * 100.0:.2f}% < 100.0% "
                    f"({valid_count}/{total_checked})"
                )
        elif _is_finite_number(candidate_results.get("neural_io_pass_rate")):
            pass_rate = float(candidate_results["neural_io_pass_rate"])
            total_checked = 1
            valid_count = 1 if pass_rate >= 1.0 - _EPS else 0
            if pass_rate < 1.0 - _EPS:
                reasons.append(
                    f"runtime_contract: neural_io_v1 pass rate {pass_rate * 100.0:.2f}% < 100.0%"
                )
        else:
            pass_rate = 0.0
            reasons.append("runtime_contract: no neural_io_v1 responses or pass rate provided")

    # Collect any extra latency_ms from candidate_results["latencies_ms"] or samples
    raw_latencies = candidate_results.get("latencies_ms")
    if not latencies and isinstance(raw_latencies, Sequence) and not isinstance(raw_latencies, (str, bytes)):
        latencies = [float(v) for v in raw_latencies if _is_finite_number(v)]

    if latencies:
        p95_latency = compute_p95(latencies)
    elif _is_finite_number(candidate_results.get("p95_latency_ms")):
        p95_latency = round(float(candidate_results["p95_latency_ms"]), 6)
    else:
        p95_latency = None

    if p95_latency is None:
        reasons.append("runtime_contract: p95_latency_ms missing (no latency measurements provided)")
    elif p95_latency > cfg.latency_budget_ms + _EPS:
        reasons.append(
            f"runtime_contract: p95_latency_ms {p95_latency:.2f}ms exceeds budget {cfg.latency_budget_ms:.2f}ms"
        )

    passed = len(reasons) == 0 and pass_rate >= 1.0 - _EPS
    return GateResultV1(
        gate_id="runtime_contract",
        passed=passed,
        details=(
            f"neural_io_v1 pass rate={pass_rate * 100.0:.1f}% ({valid_count}/{total_checked}); "
            f"p95_latency_ms={p95_latency if p95_latency is not None else -1.0:.1f}ms "
            f"(budget {cfg.latency_budget_ms:.1f}ms)."
        ),
        metrics={
            "neural_io_checked": float(total_checked),
            "neural_io_valid": float(valid_count),
            "neural_io_pass_rate": round(pass_rate, 6),
            "p95_latency_ms": p95_latency if p95_latency is not None else -1.0,
            "latency_budget_ms": round(cfg.latency_budget_ms, 6),
        },
        blocking_reasons=reasons,
    )


# =============================================================================
# PUBLIC ENTRYPOINT
# =============================================================================


def evaluate_candidate_checkpoint(
    candidate_results: Mapping[str, Any],
    baseline_results: Mapping[str, Any],
    *,
    golden_prompts_path: Optional[Union[str, Path]] = None,
    config: Optional[Union[EvalGateConfigV1, Mapping[str, Any]]] = None,
) -> PromotionVerdictV1:
    """Evaluate a candidate GGUF checkpoint against all 4 mandatory promotion gates.

    Returns a strictly-typed ``PromotionVerdictV1`` with ``approved=True`` and
    ``recommended_action="promote"`` iff ALL 4 gates pass.
    """
    if config is None:
        cfg_dict: Dict[str, Any] = {}
    elif isinstance(config, EvalGateConfigV1):
        cfg_dict = config.model_dump()
    else:
        cfg_dict = dict(config)

    # Allow candidate_results / baseline_results metadata to populate version/sha defaults
    if "candidate_version" not in cfg_dict and candidate_results.get("version"):
        cfg_dict["candidate_version"] = str(candidate_results["version"])
    if "candidate_sha256" not in cfg_dict and candidate_results.get("sha256"):
        cfg_dict["candidate_sha256"] = str(candidate_results["sha256"])
    if "baseline_version" not in cfg_dict and baseline_results.get("version"):
        cfg_dict["baseline_version"] = str(baseline_results["version"])

    cfg = EvalGateConfigV1.model_validate(cfg_dict)
    golden_prompts = _load_golden_prompts(golden_prompts_path)

    gate1 = _evaluate_gate1_golden(candidate_results, baseline_results, golden_prompts, cfg)
    gate2 = _evaluate_gate2_long_tail(candidate_results, baseline_results, cfg)
    gate3 = _evaluate_gate3_diversity(candidate_results, baseline_results, cfg)
    gate4 = _evaluate_gate4_runtime(candidate_results, cfg)

    gates: Dict[str, GateResultV1] = {
        "golden_regression": gate1,
        "long_tail_genre": gate2,
        "diversity_anti_collapse": gate3,
        "runtime_contract": gate4,
    }

    blocking_reasons: List[str] = []
    for gate in gates.values():
        blocking_reasons.extend(gate.blocking_reasons)

    approved = all(gate.passed for gate in gates.values()) and not blocking_reasons
    recommended_action: RecommendedActionLiteral = "promote" if approved else "reject"

    summary_metrics: Dict[str, float] = {
        "golden_valid_rate": gate1.metrics.get("golden_valid_rate", 0.0),
        "golden_pass_rate": gate1.metrics.get("golden_pass_rate", 0.0),
        "candidate_mean_r_det": gate2.metrics.get("candidate_mean_r_det", 0.0),
        "baseline_mean_r_det": gate2.metrics.get("baseline_mean_r_det", 0.0),
        "r_det_delta": gate2.metrics.get("r_det_delta", 0.0),
        "max_rare_genre_drop": gate2.metrics.get("max_rare_genre_drop", 0.0),
        "mean_inter_sample_jaccard": gate3.metrics.get("mean_inter_sample_jaccard", 1.0),
        "pce_drop_pct": gate3.metrics.get("pce_drop_pct", 0.0),
        "rhythmic_entropy_drop_pct": gate3.metrics.get("rhythmic_entropy_drop_pct", 0.0),
        "neural_io_pass_rate": gate4.metrics.get("neural_io_pass_rate", 0.0),
        "p95_latency_ms": gate4.metrics.get("p95_latency_ms", -1.0),
    }

    return PromotionVerdictV1(
        schema_version=PROMO_VERDICT_SCHEMA_VERSION,
        approved=approved,
        candidate_version=cfg.candidate_version,
        candidate_sha256=cfg.candidate_sha256,
        baseline_version=cfg.baseline_version,
        gates=gates,
        blocking_reasons=blocking_reasons,
        summary_metrics=summary_metrics,
        recommended_action=recommended_action,
    )


__all__ = [
    "PROMO_VERDICT_SCHEMA_VERSION",
    "RARE_LONG_TAIL_GENRES",
    "DEFAULT_LATENCY_BUDGET_MS",
    "RecommendedActionLiteral",
    "GateResultV1",
    "PromotionVerdictV1",
    "EvalGateConfigV1",
    "validate_promotion_verdict",
    "compute_p95",
    "compute_mean_inter_sample_jaccard",
    "resolve_default_golden_prompts_path",
    "evaluate_candidate_checkpoint",
]
