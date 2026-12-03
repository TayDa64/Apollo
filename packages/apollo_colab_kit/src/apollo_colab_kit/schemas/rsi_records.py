"""Additive pure-Python Pydantic v2 schemas for Apollo's 3-Speed RSI Engine.

Zero breaking changes to frozen ``score_plan.v1.schema.json`` or
``neural_runtime.v1.schema.json``. All models use ``extra="forbid"`` and
``frozen=True`` with zero heavy dependencies (stdlib + Pydantic v2 only).

Schemas:
- ``VerifierDiagnosticV1`` (``apollo_diag_v1``): structured bar/track faults & repair hints
- ``ProducerFeedbackV1`` (``apollo_feedback_v1``): local-only, zero-PII studio feedback log
- ``PreferenceRecordV1`` (``apollo_pref_v1``): unified DPO / KTO alignment record
- ``RsiBundleManifestV1`` (``apollo_rsi_manifest_v1``): Gerstgrasser accumulation & zero-leakage proof
"""

from __future__ import annotations

from typing import Any, Dict, List, Literal, Optional, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator

DIAGNOSTIC_SCHEMA_VERSION = "apollo_diag_v1"
FEEDBACK_SCHEMA_VERSION = "apollo_feedback_v1"
PREFERENCE_SCHEMA_VERSION = "apollo_pref_v1"
RSI_MANIFEST_SCHEMA_VERSION = "apollo_rsi_manifest_v1"

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)

DiagnosticSeverityLiteral = Literal["error", "warning", "info"]
FeedbackSignalLiteral = Literal[
    "kept",
    "exported",
    "undone",
    "regenerated",
    "take_selected",
    "manual_edit",
    "reference_analysis",
]
PreferenceObjectiveLiteral = Literal["dpo", "kto"]
PreferenceSourceLiteral = Literal[
    "multi_take",
    "frontier_vs_local",
    "studio_binary",
    "verifier_pair",
]


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


# =============================================================================
# 1. VERIFIER DIAGNOSTIC V1 (apollo_diag_v1)
# =============================================================================


class DiagnosticFaultV1(BaseModel):
    """Single actionable bar/track fault emitted by the deterministic verifier suite."""

    model_config = _STRICT_CONFIG

    gate_id: str = Field(..., min_length=1)
    severity: DiagnosticSeverityLiteral = "error"
    message: str = Field(..., min_length=1)
    bar_indices: List[int] = Field(default_factory=list)
    track_role: Optional[str] = None
    metric_name: Optional[str] = None
    measured_value: Optional[float] = None
    expected_range: Optional[Tuple[float, float]] = None
    suggested_repair_tool: Optional[str] = None
    repair_params: Dict[str, Any] = Field(default_factory=dict)

    @field_validator("measured_value", mode="before")
    @classmethod
    def _no_bool_measured(cls, v: Any) -> Any:
        if v is not None:
            _reject_bool(v, "measured_value")
        return v

    @field_validator("bar_indices", mode="before")
    @classmethod
    def _validate_bars(cls, v: Any) -> List[int]:
        if v is None:
            return []
        out: List[int] = []
        for idx, b in enumerate(v):
            b = _reject_bool(b, f"bar_indices[{idx}]")
            if not isinstance(b, int) or b < 1:
                raise ValueError("bar_indices must contain 1-based positive integers")
            out.append(int(b))
        return out

    @field_validator("expected_range", mode="before")
    @classmethod
    def _validate_expected_range(cls, v: Any) -> Optional[Tuple[float, float]]:
        if v is None:
            return None
        if not isinstance(v, (list, tuple)) or len(v) != 2:
            raise ValueError("expected_range must be a 2-element numeric sequence [low, high]")
        lo = float(_reject_bool(v[0], "expected_range[0]"))
        hi = float(_reject_bool(v[1], "expected_range[1]"))
        if lo > hi:
            raise ValueError("expected_range low must be <= high")
        return (lo, hi)


class VerifierDiagnosticV1(BaseModel):
    """Structured diagnostic payload emitted by ``apollo_colab_kit.verifiers``."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["apollo_diag_v1"] = DIAGNOSTIC_SCHEMA_VERSION
    genre_id: str = Field(..., min_length=1)
    genre_pack_resolved: bool = True
    hard_gate_passed: bool
    composite_reward: float = Field(..., ge=0.0, le=1.0)
    hard_gates: Dict[str, bool] = Field(default_factory=dict)
    metric_scores: Dict[str, float] = Field(default_factory=dict)
    raw_metrics: Dict[str, float] = Field(default_factory=dict)
    penalties: Dict[str, float] = Field(default_factory=dict)
    faults: List[DiagnosticFaultV1] = Field(default_factory=list)
    repair_hints: List[str] = Field(default_factory=list)
    plan_id: Optional[str] = None
    verifier_version: str = "1.0.0"

    @field_validator("composite_reward", mode="before")
    @classmethod
    def _no_bool_reward(cls, v: Any) -> Any:
        return _reject_bool(v, "composite_reward")

    def to_schema_dict(self) -> Dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


# =============================================================================
# 2. PRODUCER FEEDBACK V1 (apollo_feedback_v1)
# =============================================================================


class ProducerEditDeltaV1(BaseModel):
    """Compact, zero-PII structural delta capturing a producer's manual DAW fix."""

    model_config = _STRICT_CONFIG

    target_role: Optional[str] = None
    octave_shift: Optional[int] = Field(default=None, ge=-4, le=4)
    density_ratio: Optional[float] = Field(default=None, ge=0.0, le=4.0)
    swing_delta: Optional[float] = Field(default=None, ge=-0.5, le=0.5)
    bpm_delta: Optional[float] = Field(default=None, ge=-100.0, le=100.0)
    instrument_from: Optional[str] = None
    instrument_to: Optional[str] = None
    bar_range: Optional[Tuple[int, int]] = None
    notes: Optional[str] = None

    @field_validator("octave_shift", "density_ratio", "swing_delta", "bpm_delta", mode="before")
    @classmethod
    def _no_bool_deltas(cls, v: Any) -> Any:
        if v is not None:
            _reject_bool(v, "edit_delta numeric field")
        return v

    @field_validator("bar_range", mode="before")
    @classmethod
    def _validate_bar_range(cls, v: Any) -> Optional[Tuple[int, int]]:
        if v is None:
            return None
        if not isinstance(v, (list, tuple)) or len(v) != 2:
            raise ValueError("bar_range must be a 2-element integer sequence [start_bar, end_bar]")
        a = _reject_bool(v[0], "bar_range[0]")
        b = _reject_bool(v[1], "bar_range[1]")
        if not isinstance(a, int) or not isinstance(b, int) or a < 1 or b < a:
            raise ValueError("bar_range must satisfy 1 <= start_bar <= end_bar")
        return (int(a), int(b))


class ProducerFeedbackV1(BaseModel):
    """Local-only, zero-PII studio telemetry capturing kept/undone/take/edit signals."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["apollo_feedback_v1"] = FEEDBACK_SCHEMA_VERSION
    feedback_id: str = Field(..., min_length=1)
    session_id: str = Field(..., min_length=1)
    timestamp_utc: str = Field(..., min_length=1)
    genre_id: str = Field(..., min_length=1)
    signal_type: FeedbackSignalLiteral
    binary_label: Optional[Literal[-1, 1]] = None
    plan_hash: Optional[str] = None
    chosen_plan_hash: Optional[str] = None
    rejected_plan_hash: Optional[str] = None
    dwell_seconds: Optional[float] = Field(default=None, ge=0.0)
    edit_deltas: List[ProducerEditDeltaV1] = Field(default_factory=list)
    verifier_reward: Optional[float] = Field(default=None, ge=0.0, le=1.0)
    provider_tag: Optional[str] = None
    opinion_markdown: Optional[str] = None
    highlighted_sections: List[str] = Field(default_factory=list)
    highlighted_bar_ranges: List[Tuple[int, int]] = Field(default_factory=list)
    highlighted_tracks: List[str] = Field(default_factory=list)

    @field_validator("dwell_seconds", "verifier_reward", mode="before")
    @classmethod
    def _no_bool_feedback_nums(cls, v: Any) -> Any:
        if v is not None:
            _reject_bool(v, "producer_feedback numeric field")
        return v

    @field_validator("highlighted_bar_ranges", mode="before")
    @classmethod
    def _validate_highlighted_bar_ranges(cls, v: Any) -> List[Tuple[int, int]]:
        if v is None:
            return []
        if not isinstance(v, (list, tuple)):
            raise ValueError("highlighted_bar_ranges must be a sequence of [start_bar, end_bar] pairs")
        out: List[Tuple[int, int]] = []
        for idx, item in enumerate(v):
            if not isinstance(item, (list, tuple)) or len(item) != 2:
                raise ValueError(
                    f"highlighted_bar_ranges[{idx}] must be a 2-element integer sequence [start_bar, end_bar]"
                )
            a = _reject_bool(item[0], f"highlighted_bar_ranges[{idx}][0]")
            b = _reject_bool(item[1], f"highlighted_bar_ranges[{idx}][1]")
            if not isinstance(a, int) or not isinstance(b, int) or a < 0 or b < a:
                raise ValueError(
                    f"highlighted_bar_ranges[{idx}] must satisfy 0 <= start_bar <= end_bar"
                )
            out.append((int(a), int(b)))
        return out

    def to_schema_dict(self) -> Dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


# =============================================================================
# 3. PREFERENCE RECORD V1 (apollo_pref_v1)
# =============================================================================


class PreferenceRecordV1(BaseModel):
    """Unified DPO (pairwise) or KTO (unpaired binary) preference alignment record."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["apollo_pref_v1"] = PREFERENCE_SCHEMA_VERSION
    record_id: str = Field(..., min_length=1)
    objective: PreferenceObjectiveLiteral
    prompt: str = Field(..., min_length=1)
    genre_id: str = Field(..., min_length=1)
    source: PreferenceSourceLiteral
    provider: Optional[str] = None
    chosen_plan: Optional[Dict[str, Any]] = None
    rejected_plan: Optional[Dict[str, Any]] = None
    kto_plan: Optional[Dict[str, Any]] = None
    kto_label: Optional[bool] = None
    chosen_reward: Optional[float] = Field(default=None, ge=0.0, le=1.0)
    rejected_reward: Optional[float] = Field(default=None, ge=0.0, le=1.0)
    reward_margin: Optional[float] = Field(default=None, ge=-1.0, le=1.0)
    synthetic_depth: int = Field(default=1, ge=0, le=1)

    @field_validator("chosen_reward", "rejected_reward", "reward_margin", "synthetic_depth", mode="before")
    @classmethod
    def _no_bool_pref_nums(cls, v: Any) -> Any:
        if v is not None:
            _reject_bool(v, "preference numeric field")
        return v

    @model_validator(mode="after")
    def _validate_objective_fields(self) -> "PreferenceRecordV1":
        if self.objective == "dpo":
            if self.chosen_plan is None or self.rejected_plan is None:
                raise ValueError("DPO preference records require both chosen_plan and rejected_plan")
        elif self.objective == "kto":
            if self.kto_plan is None or self.kto_label is None:
                raise ValueError("KTO preference records require both kto_plan and kto_label")
        return self

    def to_schema_dict(self) -> Dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


# =============================================================================
# 4. RSI BUNDLE MANIFEST V1 (apollo_rsi_manifest_v1)
# =============================================================================


class RsiBundleManifestV1(BaseModel):
    """Gerstgrasser accumulation mix, zero-leakage proof, and lineage manifest."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["apollo_rsi_manifest_v1"] = RSI_MANIFEST_SCHEMA_VERSION
    bundle_id: str = Field(..., min_length=1)
    created_utc: str = Field(..., min_length=1)
    total_records: int = Field(..., ge=1)
    human_midi_ratio: float = Field(..., ge=0.30, le=1.0)
    frontier_distill_ratio: float = Field(..., ge=0.0, le=0.50)
    studio_pref_ratio: float = Field(..., ge=0.0, le=0.20)
    self_local_synthetic_ratio: float = Field(..., ge=0.0, le=0.10)
    max_synthetic_depth: int = Field(default=1, ge=0, le=1)
    golden_prompts_sha256: str = Field(..., pattern=r"^[a-fA-F0-9]{64}$")
    golden_leakage_checked: bool = True
    golden_overlap_count: int = Field(default=0, ge=0)
    genre_counts: Dict[str, int] = Field(default_factory=dict)
    genre_entropy_bits: float = Field(default=0.0, ge=0.0)
    genre_pack_versions: Dict[str, str] = Field(default_factory=dict)
    base_checkpoint_id: Optional[str] = None
    parent_bundle_id: Optional[str] = None

    @field_validator(
        "total_records",
        "human_midi_ratio",
        "frontier_distill_ratio",
        "studio_pref_ratio",
        "self_local_synthetic_ratio",
        "max_synthetic_depth",
        "golden_overlap_count",
        "genre_entropy_bits",
        mode="before",
    )
    @classmethod
    def _no_bool_manifest_nums(cls, v: Any) -> Any:
        return _reject_bool(v, "rsi_manifest numeric field")

    @model_validator(mode="after")
    def _validate_accumulation_and_leakage(self) -> "RsiBundleManifestV1":
        total_ratio = (
            self.human_midi_ratio
            + self.frontier_distill_ratio
            + self.studio_pref_ratio
            + self.self_local_synthetic_ratio
        )
        if not (0.999 <= total_ratio <= 1.001):
            raise ValueError(
                f"Accumulation mix ratios must sum to 1.0 (+/- 0.001), got {total_ratio:.4f}"
            )
        if not self.golden_leakage_checked:
            raise ValueError("golden_leakage_checked must be True for every RSI training bundle")
        if self.golden_overlap_count != 0:
            raise ValueError(
                f"Golden fixture leakage detected: golden_overlap_count={self.golden_overlap_count} (must be 0)"
            )
        return self

    def to_schema_dict(self) -> Dict[str, Any]:
        return self.model_dump(mode="json", exclude_none=True)


# =============================================================================
# VALIDATION HELPERS
# =============================================================================


def validate_verifier_diagnostic(
    data: Union[VerifierDiagnosticV1, Dict[str, Any]],
) -> VerifierDiagnosticV1:
    if isinstance(data, VerifierDiagnosticV1):
        return data
    return VerifierDiagnosticV1.model_validate(data)


def validate_producer_feedback(
    data: Union[ProducerFeedbackV1, Dict[str, Any]],
) -> ProducerFeedbackV1:
    if isinstance(data, ProducerFeedbackV1):
        return data
    return ProducerFeedbackV1.model_validate(data)


def validate_preference_record(
    data: Union[PreferenceRecordV1, Dict[str, Any]],
) -> PreferenceRecordV1:
    if isinstance(data, PreferenceRecordV1):
        return data
    return PreferenceRecordV1.model_validate(data)


def validate_rsi_bundle_manifest(
    data: Union[RsiBundleManifestV1, Dict[str, Any]],
) -> RsiBundleManifestV1:
    if isinstance(data, RsiBundleManifestV1):
        return data
    return RsiBundleManifestV1.model_validate(data)


__all__ = [
    "DIAGNOSTIC_SCHEMA_VERSION",
    "FEEDBACK_SCHEMA_VERSION",
    "PREFERENCE_SCHEMA_VERSION",
    "RSI_MANIFEST_SCHEMA_VERSION",
    "DiagnosticSeverityLiteral",
    "FeedbackSignalLiteral",
    "PreferenceObjectiveLiteral",
    "PreferenceSourceLiteral",
    "DiagnosticFaultV1",
    "VerifierDiagnosticV1",
    "ProducerEditDeltaV1",
    "ProducerFeedbackV1",
    "PreferenceRecordV1",
    "RsiBundleManifestV1",
    "validate_verifier_diagnostic",
    "validate_producer_feedback",
    "validate_preference_record",
    "validate_rsi_bundle_manifest",
]
