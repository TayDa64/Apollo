"""Pure-Python Pydantic v2 contract for Apollo ``GenrePack v1`` (``genre_pack_v1``).

Cleanly modularized by musical slot (``rhythm``, ``harmony``, ``roles``,
``form``, ``verifiers``, ``exemplars``) so Slice 4 single-genre packs and
Slice 5+ Role-Slot Genre Mixing plug together with zero schema churn.

Zero heavy dependencies: stdlib + Pydantic v2 only.
"""

from __future__ import annotations

import re
from typing import Any, Dict, List, Literal, Optional, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator

from .score_plan import ScaleModeLiteral, SectionTypeLiteral

GENRE_PACK_SCHEMA_VERSION = "genre_pack_v1"
GENRE_ARCHETYPE_SCHEMA_VERSION = "genre_archetype_v1"

_KEY_NAME_RE = re.compile(r"^[A-G](#|b)?$")

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)

ProvenanceSourceLiteral = Literal["builtin", "community", "ai_proposed", "studio_learned"]
ProvenanceStatusLiteral = Literal["draft", "verified", "promoted"]
SubdivisionGridLiteral = Literal["8th", "16th", "12_compound", "16th_triplet"]
GrooveFeelLiteral = Literal[
    "straight",
    "half_time",
    "double_time",
    "swing",
    "compound_3_3",
    "afro_shaker",
    "rubato",
]
GrooveResolutionLiteral = Literal[6, 8, 12, 16, 24]
VoicingStyleLiteral = Literal[
    "close",
    "open",
    "drop2",
    "rootless_shell",
    "quartal",
    "power",
    "dyad_sparse",
    "modal_pad",
]
BassKickModeLiteral = Literal["lock", "interweave", "independent", "walking", "drone"]
RuleSeverityLiteral = Literal["error", "warning", "info"]
RepairActionLiteral = Literal["remove", "replace", "modify"]
PhraseUnitBarsLiteral = Literal[2, 4, 8, 12, 16]


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


def _validate_float_pair(
    v: Any,
    field_name: str,
    *,
    min_val: Optional[float] = None,
    max_val: Optional[float] = None,
) -> Tuple[float, float]:
    if not isinstance(v, (list, tuple)) or len(v) != 2:
        raise ValueError(f"{field_name} must be a 2-element numeric sequence [low, high]")
    lo = float(_reject_bool(v[0], f"{field_name}[0]"))
    hi = float(_reject_bool(v[1], f"{field_name}[1]"))
    if lo > hi:
        raise ValueError(f"{field_name} low ({lo}) must be <= high ({hi})")
    if min_val is not None and lo < min_val:
        raise ValueError(f"{field_name} low ({lo}) must be >= {min_val}")
    if max_val is not None and hi > max_val:
        raise ValueError(f"{field_name} high ({hi}) must be <= {max_val}")
    return (lo, hi)


def _validate_int_pair(
    v: Any,
    field_name: str,
    *,
    min_val: Optional[int] = None,
    max_val: Optional[int] = None,
) -> Tuple[int, int]:
    if not isinstance(v, (list, tuple)) or len(v) != 2:
        raise ValueError(f"{field_name} must be a 2-element integer sequence [low, high]")
    a = _reject_bool(v[0], f"{field_name}[0]")
    b = _reject_bool(v[1], f"{field_name}[1]")
    if not isinstance(a, int) or not isinstance(b, int):
        raise ValueError(f"{field_name} entries must be integers")
    if a > b:
        raise ValueError(f"{field_name} low ({a}) must be <= high ({b})")
    if min_val is not None and a < min_val:
        raise ValueError(f"{field_name} low ({a}) must be >= {min_val}")
    if max_val is not None and b > max_val:
        raise ValueError(f"{field_name} high ({b}) must be <= {max_val}")
    return (int(a), int(b))


def _validate_meter(v: Any, field_name: str = "meter") -> Tuple[int, int]:
    if not isinstance(v, (list, tuple)) or len(v) != 2:
        raise ValueError(f"{field_name} must be a 2-element integer sequence [numerator, denominator]")
    num = _reject_bool(v[0], f"{field_name}[0]")
    den = _reject_bool(v[1], f"{field_name}[1]")
    if not isinstance(num, int) or not isinstance(den, int) or num < 1 or den < 1:
        raise ValueError(f"{field_name} entries must be positive integers")
    return (int(num), int(den))


# =============================================================================
# META / PROVENANCE
# =============================================================================


class GenrePackProvenanceV1(BaseModel):
    model_config = _STRICT_CONFIG

    source: ProvenanceSourceLiteral = "builtin"
    status: ProvenanceStatusLiteral = "promoted"
    author: str = "apollo"


# =============================================================================
# SLOT 1: RHYTHM
# =============================================================================


class GrooveTemplateSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    resolution: GrooveResolutionLiteral = 16
    timing_offsets_ticks: List[int] = Field(default_factory=list)
    velocity_accents: List[float] = Field(default_factory=list)
    humanize_timing_ms: float = Field(default=3.0, ge=0.0, le=30.0)
    humanize_velocity_std: float = Field(default=0.10, ge=0.0, le=0.5)
    role_pocket_ms: Dict[str, float] = Field(default_factory=dict)
    limb_pocket_ms: Dict[str, float] = Field(default_factory=dict)

    @field_validator("humanize_timing_ms", "humanize_velocity_std", mode="before")
    @classmethod
    def _no_bool_humanize(cls, v: Any) -> Any:
        return _reject_bool(v, "groove_template numeric field")


class TimelinePatternV1(BaseModel):
    model_config = _STRICT_CONFIG

    name: str = Field(..., min_length=1)
    role: str = Field(..., min_length=1)
    euclidean: Optional[Tuple[int, int, int]] = None
    step_grid: Optional[str] = Field(default=None, pattern=r"^[xXoO\.\-\s]+$")
    mandatory: bool = False

    @field_validator("euclidean", mode="before")
    @classmethod
    def _validate_euclidean(cls, v: Any) -> Any:
        if v is None:
            return None
        if not isinstance(v, (list, tuple)) or len(v) != 3:
            raise ValueError("euclidean must be a 3-element integer tuple [k, n, rotation]")
        vals = []
        for idx, item in enumerate(v):
            item = _reject_bool(item, f"euclidean[{idx}]")
            if not isinstance(item, int):
                raise ValueError("euclidean entries must be integers")
            vals.append(int(item))
        k, n, r = vals
        if n < 1 or k < 0 or k > n or r < 0:
            raise ValueError("euclidean [k, n, r] must satisfy 0 <= k <= n, n >= 1, r >= 0")
        return (k, n, r)


class GenrePackRhythmV1(BaseModel):
    model_config = _STRICT_CONFIG

    bpm_range: Tuple[float, float] = (85.0, 130.0)
    default_bpm: float = Field(default=105.0, ge=30.0, le=220.0)
    allowed_meters: List[Tuple[int, int]] = Field(default_factory=lambda: [(4, 4)])
    default_meter: Tuple[int, int] = (4, 4)
    subdivision_grid: SubdivisionGridLiteral = "16th"
    feel: GrooveFeelLiteral = "straight"
    swing_range: Tuple[float, float] = (0.0, 0.08)
    default_swing: float = Field(default=0.0, ge=0.0, le=0.5)
    backbeat_beats: List[float] = Field(default_factory=lambda: [2.0, 4.0])
    hihat_density: str = "8th"
    hihat_rolls: bool = False
    half_time_snare: bool = False
    groove_template: GrooveTemplateSpecV1 = Field(default_factory=GrooveTemplateSpecV1)
    timelines: List[TimelinePatternV1] = Field(default_factory=list)

    @field_validator("bpm_range", mode="before")
    @classmethod
    def _validate_bpm_range(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "bpm_range", min_val=30.0, max_val=220.0)

    @field_validator("swing_range", mode="before")
    @classmethod
    def _validate_swing_range(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "swing_range", min_val=0.0, max_val=0.5)

    @field_validator("default_bpm", "default_swing", mode="before")
    @classmethod
    def _no_bool_scalars(cls, v: Any) -> Any:
        return _reject_bool(v, "rhythm numeric field")

    @field_validator("default_meter", mode="before")
    @classmethod
    def _validate_default_meter(cls, v: Any) -> Tuple[int, int]:
        return _validate_meter(v, "default_meter")

    @field_validator("allowed_meters", mode="before")
    @classmethod
    def _validate_allowed_meters(cls, v: Any) -> List[Tuple[int, int]]:
        if not isinstance(v, (list, tuple)) or len(v) < 1:
            raise ValueError("allowed_meters must be a non-empty list of [num, den] pairs")
        return [_validate_meter(m, f"allowed_meters[{i}]") for i, m in enumerate(v)]

    @model_validator(mode="after")
    def _validate_defaults_in_range(self) -> "GenrePackRhythmV1":
        lo, hi = self.bpm_range
        if not (lo <= self.default_bpm <= hi):
            raise ValueError(f"default_bpm ({self.default_bpm}) must be within bpm_range {self.bpm_range}")
        s_lo, s_hi = self.swing_range
        if not (s_lo <= self.default_swing <= s_hi):
            raise ValueError(
                f"default_swing ({self.default_swing}) must be within swing_range {self.swing_range}"
            )
        if self.default_meter not in self.allowed_meters:
            raise ValueError(
                f"default_meter {self.default_meter} must be included in allowed_meters {self.allowed_meters}"
            )
        return self


# =============================================================================
# SLOT 2: HARMONY
# =============================================================================


class ScaleSystemSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    name: str = Field(..., min_length=1)
    score_plan_mode_fallback: ScaleModeLiteral
    intervals: List[int] = Field(..., min_length=3, max_length=12)
    weight: float = Field(default=1.0, ge=0.0, le=10.0)

    @field_validator("intervals", mode="before")
    @classmethod
    def _validate_intervals(cls, v: Any) -> List[int]:
        if not isinstance(v, (list, tuple)) or len(v) < 3:
            raise ValueError("intervals must be a list of at least 3 integers in 0..11")
        out: List[int] = []
        for idx, item in enumerate(v):
            item = _reject_bool(item, f"intervals[{idx}]")
            if not isinstance(item, int) or item < 0 or item > 11:
                raise ValueError(f"intervals[{idx}]={item!r} must be an integer in 0..11")
            out.append(int(item))
        if len(set(out)) != len(out):
            raise ValueError("intervals must contain unique pitch classes")
        if 0 not in out:
            raise ValueError("intervals must include tonic 0")
        return out


class VoicingSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    style: VoicingStyleLiteral = "close"
    voices_range: Tuple[int, int] = (3, 4)
    extensions: List[str] = Field(default_factory=lambda: ["7", "9"])
    allow_secondary_dominants: bool = False
    allow_tritone_sub: bool = False
    allow_modal_interchange: bool = True

    @field_validator("voices_range", mode="before")
    @classmethod
    def _validate_voices(cls, v: Any) -> Tuple[int, int]:
        return _validate_int_pair(v, "voices_range", min_val=1, max_val=8)


class HarmonyGrammarSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    section_cycles: Dict[str, List[List[str]]] = Field(default_factory=dict)
    cadence_turnarounds: List[List[str]] = Field(default_factory=list)
    qenet_mode: Optional[str] = None


class GenrePackHarmonyV1(BaseModel):
    model_config = _STRICT_CONFIG

    preferred_keys: List[str] = Field(default_factory=lambda: ["C", "A", "D", "G"])
    scale_systems: List[ScaleSystemSpecV1] = Field(
        default_factory=lambda: [
            ScaleSystemSpecV1(
                name="natural_minor",
                score_plan_mode_fallback="minor",
                intervals=[0, 2, 3, 5, 7, 8, 10],
                weight=1.0,
            )
        ],
        min_length=1,
    )
    harmonic_rhythm_bars: List[float] = Field(default_factory=lambda: [1.0, 2.0])
    voicing: VoicingSpecV1 = Field(default_factory=VoicingSpecV1)
    grammar: HarmonyGrammarSpecV1 = Field(default_factory=HarmonyGrammarSpecV1)


# =============================================================================
# SLOT 3: ROLES & INSTRUMENTATION (Role-Slot Mixable)
# =============================================================================


class ForbiddenSignatureSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    id: str = Field(..., min_length=1)
    severity: RuleSeverityLiteral = "error"
    description: str = ""
    elements: List[str] = Field(default_factory=list)
    patterns: List[str] = Field(default_factory=list)
    repair_action: RepairActionLiteral = "remove"
    replacement: Optional[str] = None


class RoleSlotSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    default_instrument: str = Field(..., min_length=1)
    allowed_instruments: List[str] = Field(default_factory=list)
    midi_range: Tuple[int, int] = (36, 84)
    default_octave: Optional[int] = Field(default=None, ge=0, le=8)
    articulations: List[str] = Field(default_factory=list)
    density_range: Tuple[float, float] = (0.3, 0.8)
    pattern_hints: List[str] = Field(default_factory=list)
    voicing_override: Optional[VoicingStyleLiteral] = None

    @field_validator("midi_range", mode="before")
    @classmethod
    def _validate_midi_range(cls, v: Any) -> Tuple[int, int]:
        return _validate_int_pair(v, "midi_range", min_val=0, max_val=127)

    @field_validator("density_range", mode="before")
    @classmethod
    def _validate_density_range(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "density_range", min_val=0.0, max_val=1.0)

    @field_validator("default_octave", mode="before")
    @classmethod
    def _no_bool_octave(cls, v: Any) -> Any:
        if v is not None:
            _reject_bool(v, "default_octave")
        return v


class GenrePackRolesV1(BaseModel):
    model_config = _STRICT_CONFIG

    requires_drums: bool = True
    bass_kick_mode: BassKickModeLiteral = "lock"
    mandatory_roles: List[str] = Field(default_factory=lambda: ["drums", "bass"])
    optional_roles: List[str] = Field(default_factory=lambda: ["keys", "lead", "pad"])
    forbidden_roles: List[str] = Field(default_factory=list)
    mandatory_instruments: List[str] = Field(default_factory=list)
    recommended_instruments: List[str] = Field(default_factory=list)
    forbidden_instruments: List[str] = Field(default_factory=list)
    forbidden_drums: List[str] = Field(default_factory=list)
    forbidden_signatures: List[ForbiddenSignatureSpecV1] = Field(default_factory=list)
    role_specs: Dict[str, RoleSlotSpecV1] = Field(default_factory=dict)


# =============================================================================
# SLOT 4: FORM & MIX TARGETS
# =============================================================================


class FormSectionTemplateV1(BaseModel):
    model_config = _STRICT_CONFIG

    name: str = Field(..., min_length=1)
    type: SectionTypeLiteral
    bars: int = Field(..., ge=1, le=64)
    energy_range: Tuple[float, float] = (0.4, 0.8)
    tension_range: Tuple[float, float] = (0.3, 0.8)

    @field_validator("bars", mode="before")
    @classmethod
    def _no_bool_bars(cls, v: Any) -> Any:
        return _reject_bool(v, "bars")

    @field_validator("energy_range", "tension_range", mode="before")
    @classmethod
    def _validate_unit_ranges(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "section energy/tension range", min_val=0.0, max_val=1.0)


class MixTargetsSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    production_preset: Optional[str] = None
    target_lufs_range: Tuple[float, float] = (-14.0, -10.0)
    brightness_range: Tuple[float, float] = (0.35, 0.70)
    warmth_range: Tuple[float, float] = (0.45, 0.85)
    sub_bass_presence: Tuple[float, float] = (0.30, 0.80)
    spectral_centroid_hz_range: Optional[Tuple[float, float]] = None
    min_dynamic_range_db: float = Field(default=5.0, ge=0.0, le=30.0)
    allowed_fx: List[str] = Field(default_factory=list)
    forbidden_fx: List[str] = Field(default_factory=list)

    @field_validator("target_lufs_range", mode="before")
    @classmethod
    def _validate_lufs(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "target_lufs_range", min_val=-30.0, max_val=-4.0)

    @field_validator("brightness_range", "warmth_range", "sub_bass_presence", mode="before")
    @classmethod
    def _validate_unit_mix(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "mix unit range", min_val=0.0, max_val=1.0)

    @field_validator("spectral_centroid_hz_range", mode="before")
    @classmethod
    def _validate_centroid(cls, v: Any) -> Optional[Tuple[float, float]]:
        if v is None:
            return None
        return _validate_float_pair(v, "spectral_centroid_hz_range", min_val=100.0, max_val=16000.0)


class GenrePackFormV1(BaseModel):
    model_config = _STRICT_CONFIG

    phrase_unit_bars: PhraseUnitBarsLiteral = 4
    default_total_bars: int = Field(default=32, ge=4, le=256)
    sections: List[FormSectionTemplateV1] = Field(default_factory=list)
    length_scaling_profiles: Dict[str, List[FormSectionTemplateV1]] = Field(default_factory=dict)
    energy_bounds: Tuple[float, float] = (0.20, 0.95)
    tension_bounds: Tuple[float, float] = (0.15, 0.95)
    mix_targets: MixTargetsSpecV1 = Field(default_factory=MixTargetsSpecV1)

    @field_validator("energy_bounds", "tension_bounds", mode="before")
    @classmethod
    def _validate_bounds(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "form energy/tension bounds", min_val=0.0, max_val=1.0)


# =============================================================================
# SLOT 5: VERIFIERS
# =============================================================================


class MetricBandV1(BaseModel):
    """Genre-calibrated scoring band ``[min, ideal, max]`` for deterministic MIR metrics."""

    model_config = _STRICT_CONFIG

    min: float
    ideal: float
    max: float
    weight: float = Field(default=1.0, ge=0.0, le=10.0)

    @field_validator("min", "ideal", "max", "weight", mode="before")
    @classmethod
    def _no_bool_band(cls, v: Any) -> Any:
        return _reject_bool(v, "metric band numeric field")

    @model_validator(mode="after")
    def _validate_ordering(self) -> "MetricBandV1":
        if not (self.min <= self.ideal <= self.max):
            raise ValueError(
                f"MetricBandV1 requires min <= ideal <= max, got ({self.min}, {self.ideal}, {self.max})"
            )
        return self


class HardInvariantsSpecV1(BaseModel):
    model_config = _STRICT_CONFIG

    require_drums: bool = True
    max_empty_bar_ratio: float = Field(default=0.08, ge=0.0, le=1.0)
    min_scale_consistency: float = Field(default=0.78, ge=0.0, le=1.0)
    min_chord_changes: int = Field(default=2, ge=0, le=64)
    min_tension_std: float = Field(default=0.05, ge=0.0, le=0.5)
    forbid_error_signatures: bool = True
    require_mandatory_instruments: bool = True
    bpm_tolerance: float = Field(default=8.0, ge=0.0, le=40.0)

    @field_validator(
        "max_empty_bar_ratio",
        "min_scale_consistency",
        "min_chord_changes",
        "min_tension_std",
        "bpm_tolerance",
        mode="before",
    )
    @classmethod
    def _no_bool_invariants(cls, v: Any) -> Any:
        return _reject_bool(v, "hard_invariants numeric field")


class GenrePackVerifiersV1(BaseModel):
    model_config = _STRICT_CONFIG

    hard_invariants: HardInvariantsSpecV1 = Field(default_factory=HardInvariantsSpecV1)
    soft_targets: Dict[str, MetricBandV1] = Field(default_factory=dict)
    wasm_custom_verifier: Optional[str] = None


# =============================================================================
# SLOT 6: EXEMPLARS
# =============================================================================


class GenrePackExemplarV1(BaseModel):
    model_config = _STRICT_CONFIG

    name: str = Field(..., min_length=1)
    description: str = ""
    meter: Tuple[int, int] = (4, 4)
    bpm: float = Field(default=100.0, ge=30.0, le=220.0)
    key: str = Field(default="C", pattern=r"^[A-G](#|b)?$")
    scale: str = "minor"
    chords: List[str] = Field(default_factory=list)
    step_grids: Dict[str, str] = Field(default_factory=dict)
    pattern_hints: Dict[str, str] = Field(default_factory=dict)

    @field_validator("meter", mode="before")
    @classmethod
    def _validate_ex_meter(cls, v: Any) -> Tuple[int, int]:
        return _validate_meter(v, "exemplar.meter")

    @field_validator("bpm", mode="before")
    @classmethod
    def _no_bool_bpm(cls, v: Any) -> Any:
        return _reject_bool(v, "exemplar.bpm")


# =============================================================================
# TOP-LEVEL GENRE PACK V1
# =============================================================================


class GenrePackV1(BaseModel):
    """Canonical resolved ``GenrePack v1`` (``genre_pack_v1``) contract."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["genre_pack_v1"] = GENRE_PACK_SCHEMA_VERSION
    id: str = Field(..., pattern=r"^[a-z][a-z0-9_]{1,47}$")
    version: str = Field(..., pattern=r"^\d+\.\d+\.\d+$")
    display_name: str = Field(..., min_length=1)
    abstract: bool = False
    extends: Optional[str] = None
    mixins: List[str] = Field(default_factory=list)
    aliases: List[str] = Field(default_factory=list)
    family: Optional[str] = None
    description: str = ""
    provenance: GenrePackProvenanceV1 = Field(default_factory=GenrePackProvenanceV1)

    # Cleanly modularized musical slots (ready for Slice 5 Role-Slot Genre Mixing)
    rhythm: GenrePackRhythmV1 = Field(default_factory=GenrePackRhythmV1)
    harmony: GenrePackHarmonyV1 = Field(default_factory=GenrePackHarmonyV1)
    roles: GenrePackRolesV1 = Field(default_factory=GenrePackRolesV1)
    form: GenrePackFormV1 = Field(default_factory=GenrePackFormV1)
    verifiers: GenrePackVerifiersV1 = Field(default_factory=GenrePackVerifiersV1)
    exemplars: List[GenrePackExemplarV1] = Field(default_factory=list, max_length=4)

    @property
    def primary_scale(self) -> ScaleSystemSpecV1:
        """Return the highest-weight (or first) scale system in this pack."""
        return max(self.harmony.scale_systems, key=lambda s: s.weight)

    @property
    def default_score_plan_mode(self) -> ScaleModeLiteral:
        """Return the frozen ``ScorePlanV1`` mode fallback for the primary scale."""
        return self.primary_scale.score_plan_mode_fallback

    @property
    def all_scale_intervals(self) -> Dict[str, Tuple[int, ...]]:
        """Map scale system names to immutable semitone interval tuples."""
        return {s.name: tuple(s.intervals) for s in self.harmony.scale_systems}

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-schema-compliant dict."""
        return self.model_dump(mode="json")


def validate_genre_pack(data: Union[GenrePackV1, Dict[str, Any]]) -> GenrePackV1:
    """Validate a dict or ``GenrePackV1`` strictly against ``genre_pack_v1``."""
    if isinstance(data, GenrePackV1):
        return data
    return GenrePackV1.model_validate(data)


def export_genre_pack_json_schema() -> Dict[str, Any]:
    """Export canonical JSON Schema (Draft 2020-12) for ``GenrePackV1``."""
    schema = GenrePackV1.model_json_schema()
    schema["$schema"] = "https://json-schema.org/draft/2020-12/schema"
    schema["$id"] = "apollo://schemas/genre-pack.v1.json"
    schema["title"] = "Apollo GenrePack v1"
    return schema


# =============================================================================
# DECLARATIVE GENRE ARCHETYPE V1 (SUB-STYLE & INSTRUMENT PALETTE ROTATION)
# =============================================================================


class GenreArchetypeV1(BaseModel):
    """Declarative sub-style & instrument palette archetype for a ``GenrePackV1``.

    Stored separately from frozen ``genre_pack_v1`` YAML files under
    ``configs/genre_packs/archetypes/<genre_id>.yaml`` (and user drop-ins under
    ``~/.apollo/genre_packs/archetypes/*.yaml``) so ``genre_pack.v1.schema.json``
    remains 100% untouched.
    """

    model_config = _STRICT_CONFIG

    schema_version: Literal["genre_archetype_v1"] = GENRE_ARCHETYPE_SCHEMA_VERSION
    id: str = Field(..., pattern=r"^[a-z][a-z0-9_]{1,63}$")
    name: str = Field(..., min_length=1)
    genre_id: str = Field(..., pattern=r"^[a-z][a-z0-9_]{1,47}$")
    description: str = ""
    bpm_range: Tuple[float, float] = (86.0, 98.0)
    default_bpm: float = Field(default=92.0, ge=30.0, le=220.0)
    swing_range: Tuple[float, float] = (0.0, 0.25)
    default_swing: float = Field(default=0.16, ge=0.0, le=0.5)
    preferred_keys: List[str] = Field(default_factory=lambda: ["G", "C"], min_length=1)
    primary_scale: str = Field(default="dorian", min_length=1)
    role_instruments: Dict[str, str] = Field(default_factory=dict)
    pattern_hints: Dict[str, str] = Field(default_factory=dict)
    drum_accents: Dict[str, Any] = Field(default_factory=dict)
    melody_motif_family: str = Field(default="genre_idiomatic", min_length=1)
    section_cycles: Dict[str, List[List[str]]] = Field(default_factory=dict)
    prompt_keywords: List[str] = Field(default_factory=list)
    max_lead_tracks: int = Field(default=1, ge=1, le=4)
    section_activation: Dict[str, List[str]] = Field(default_factory=dict)

    @field_validator("max_lead_tracks", mode="before")
    @classmethod
    def _no_bool_max_lead_tracks(cls, v: Any) -> Any:
        return _reject_bool(v, "max_lead_tracks")

    @field_validator("bpm_range", mode="before")
    @classmethod
    def _validate_arch_bpm_range(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "bpm_range", min_val=30.0, max_val=220.0)

    @field_validator("swing_range", mode="before")
    @classmethod
    def _validate_arch_swing_range(cls, v: Any) -> Tuple[float, float]:
        return _validate_float_pair(v, "swing_range", min_val=0.0, max_val=0.5)

    @field_validator("default_bpm", "default_swing", mode="before")
    @classmethod
    def _no_bool_arch_scalars(cls, v: Any) -> Any:
        return _reject_bool(v, "archetype numeric field")

    @field_validator("preferred_keys", mode="before")
    @classmethod
    def _validate_preferred_keys(cls, v: Any) -> List[str]:
        if not isinstance(v, (list, tuple)) or len(v) < 1:
            raise ValueError("preferred_keys must be a non-empty list of musical key names")
        out: List[str] = []
        for idx, item in enumerate(v):
            if not isinstance(item, str) or not _KEY_NAME_RE.match(item.strip()):
                raise ValueError(
                    f"preferred_keys[{idx}]={item!r} must match musical key pattern ^[A-G](#|b)?$"
                )
            out.append(item.strip())
        return out

    @model_validator(mode="after")
    def _validate_arch_defaults_in_range(self) -> "GenreArchetypeV1":
        lo, hi = self.bpm_range
        if not (lo <= self.default_bpm <= hi):
            raise ValueError(
                f"default_bpm ({self.default_bpm}) must be within bpm_range {self.bpm_range}"
            )
        s_lo, s_hi = self.swing_range
        if not (s_lo <= self.default_swing <= s_hi):
            raise ValueError(
                f"default_swing ({self.default_swing}) must be within swing_range {self.swing_range}"
            )
        return self

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-safe dictionary."""
        return self.model_dump(mode="json")


def validate_genre_archetype(
    data: Union[GenreArchetypeV1, Dict[str, Any]],
) -> GenreArchetypeV1:
    """Validate a dict or ``GenreArchetypeV1`` strictly against ``genre_archetype_v1``."""
    if isinstance(data, GenreArchetypeV1):
        return data
    return GenreArchetypeV1.model_validate(data)


__all__ = [
    "GENRE_PACK_SCHEMA_VERSION",
    "GENRE_ARCHETYPE_SCHEMA_VERSION",
    "ProvenanceSourceLiteral",
    "ProvenanceStatusLiteral",
    "SubdivisionGridLiteral",
    "GrooveFeelLiteral",
    "GrooveResolutionLiteral",
    "VoicingStyleLiteral",
    "BassKickModeLiteral",
    "RuleSeverityLiteral",
    "RepairActionLiteral",
    "PhraseUnitBarsLiteral",
    "GenrePackProvenanceV1",
    "GrooveTemplateSpecV1",
    "TimelinePatternV1",
    "GenrePackRhythmV1",
    "ScaleSystemSpecV1",
    "VoicingSpecV1",
    "HarmonyGrammarSpecV1",
    "GenrePackHarmonyV1",
    "ForbiddenSignatureSpecV1",
    "RoleSlotSpecV1",
    "GenrePackRolesV1",
    "FormSectionTemplateV1",
    "MixTargetsSpecV1",
    "GenrePackFormV1",
    "MetricBandV1",
    "HardInvariantsSpecV1",
    "GenrePackVerifiersV1",
    "GenrePackExemplarV1",
    "GenrePackV1",
    "validate_genre_pack",
    "export_genre_pack_json_schema",
    "GenreArchetypeV1",
    "validate_genre_archetype",
]
