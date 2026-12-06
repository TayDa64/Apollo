"""Pure-Python Pydantic v2 sidecar schema for ``custom_motifs_v1``.

Additive sidecar contract for per-role AI/user musical motifs that realize
section-aware melodies, basslines, keys, pads, or custom drum hooks without
modifying frozen ``score_plan.v1.schema.json``. Zero heavy dependencies
(stdlib + Pydantic v2 only).
"""

from __future__ import annotations

import hashlib
import json
import math
from typing import Any, Dict, List, Literal, Optional, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator


CUSTOM_MOTIFS_SCHEMA_VERSION: Literal["custom_motifs_v1"] = "custom_motifs_v1"

MOTIF_ROLES: Tuple[str, ...] = ("lead", "bass", "keys", "pad", "drums")
MOTIF_SOURCES: Tuple[str, ...] = ("ai", "user", "fallback")
MOTIF_ARTICULATIONS: Tuple[str, ...] = ("normal", "legato", "glide", "staccato", "accent")

MotifRoleLiteral = Literal["lead", "bass", "keys", "pad", "drums"]
MotifSourceLiteral = Literal["ai", "user", "fallback"]
MotifArticulationLiteral = Literal["normal", "legato", "glide", "staccato", "accent"]

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


def _validate_strict_int(
    value: Any,
    field_name: str,
    *,
    minimum: int,
    maximum: int,
) -> int:
    _reject_bool(value, field_name)
    if not isinstance(value, int):
        raise ValueError(f"{field_name} must be an integer in [{minimum}, {maximum}], got {value!r}")
    if value < minimum or value > maximum:
        raise ValueError(f"{field_name} must be in [{minimum}, {maximum}], got {value!r}")
    return value


def _validate_finite_float(
    value: Any,
    field_name: str,
    *,
    minimum: float,
    maximum: Optional[float] = None,
    exclusive_minimum: bool = False,
) -> float:
    _reject_bool(value, field_name)
    if not isinstance(value, (int, float)):
        raise ValueError(f"{field_name} must be a finite number, got {value!r}")
    fval = float(value)
    if not math.isfinite(fval):
        raise ValueError(f"{field_name} must be finite, got {value!r}")
    if exclusive_minimum:
        if fval <= minimum:
            raise ValueError(f"{field_name} must be > {minimum}, got {value!r}")
    else:
        if fval < minimum:
            raise ValueError(f"{field_name} must be >= {minimum}, got {value!r}")
    if maximum is not None and fval > maximum:
        raise ValueError(f"{field_name} must be <= {maximum}, got {value!r}")
    # Normalize -0.0 to 0.0 for deterministic canonical JSON serialization
    return 0.0 if fval == 0.0 else fval


class MotifEventV1(BaseModel):
    """Single beat-indexed musical event within a ``TrackMotifV1`` phrase."""

    model_config = _STRICT_CONFIG

    beat: float = Field(..., ge=0.0)
    duration: float = Field(..., gt=0.0, le=16.0)
    velocity: int = Field(default=88, ge=1, le=127)
    midi_note: Optional[int] = Field(default=None, ge=0, le=127)
    scale_degree: Optional[int] = Field(default=None, ge=-14, le=21)
    octave_offset: int = Field(default=0, ge=-2, le=2)
    articulation: MotifArticulationLiteral = "normal"

    @field_validator("beat", mode="before")
    @classmethod
    def _validate_beat(cls, v: Any) -> float:
        return _validate_finite_float(v, "beat", minimum=0.0)

    @field_validator("duration", mode="before")
    @classmethod
    def _validate_duration(cls, v: Any) -> float:
        return _validate_finite_float(
            v,
            "duration",
            minimum=0.0,
            maximum=16.0,
            exclusive_minimum=True,
        )

    @field_validator("velocity", mode="before")
    @classmethod
    def _validate_velocity(cls, v: Any) -> int:
        return _validate_strict_int(v, "velocity", minimum=1, maximum=127)

    @field_validator("midi_note", mode="before")
    @classmethod
    def _validate_midi_note(cls, v: Any) -> Optional[int]:
        if v is None:
            return None
        return _validate_strict_int(v, "midi_note", minimum=0, maximum=127)

    @field_validator("scale_degree", mode="before")
    @classmethod
    def _validate_scale_degree(cls, v: Any) -> Optional[int]:
        if v is None:
            return None
        return _validate_strict_int(v, "scale_degree", minimum=-14, maximum=21)

    @field_validator("octave_offset", mode="before")
    @classmethod
    def _validate_octave_offset(cls, v: Any) -> int:
        return _validate_strict_int(v, "octave_offset", minimum=-2, maximum=2)

    @model_validator(mode="after")
    def _require_pitch_spec(self) -> "MotifEventV1":
        if self.midi_note is None and self.scale_degree is None:
            raise ValueError("MotifEventV1 requires at least one of 'midi_note' or 'scale_degree'")
        return self

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-schema-compliant dict omitting unset optional fields."""
        return self.model_dump(mode="json", exclude_none=True)


class TrackMotifV1(BaseModel):
    """Per-role musical motif pattern (1..8 bars, max 64 events)."""

    model_config = _STRICT_CONFIG

    role: MotifRoleLiteral
    bars: int = Field(default=2, ge=1, le=8)
    events: List[MotifEventV1] = Field(default_factory=list, max_length=64)
    source: MotifSourceLiteral = "ai"
    rationale: str = Field(default="", max_length=120)

    @field_validator("bars", mode="before")
    @classmethod
    def _validate_bars(cls, v: Any) -> int:
        return _validate_strict_int(v, "bars", minimum=1, maximum=8)

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-schema-compliant dict omitting unset optional fields."""
        return self.model_dump(mode="json", exclude_none=True)

    def canonical_json(self) -> str:
        """Return deterministic, sorted-key compact JSON representation."""
        return json.dumps(
            self.to_schema_dict(),
            sort_keys=True,
            separators=(",", ":"),
            ensure_ascii=True,
        )

    def canonical_hash(self) -> str:
        """Return SHA-256 hex digest of ``canonical_json()``."""
        return hashlib.sha256(self.canonical_json().encode("utf-8")).hexdigest()


class CustomMotifsV1(BaseModel):
    """Frozen Pydantic v2 contract matching ``docs/muse-specs/schemas/custom_motifs.v1.schema.json``."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["custom_motifs_v1"] = CUSTOM_MOTIFS_SCHEMA_VERSION
    plan_hash: str = ""
    motifs: List[TrackMotifV1] = Field(default_factory=list)

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-schema-compliant dict omitting unset optional fields."""
        return self.model_dump(mode="json", exclude_none=True)

    def canonical_json(self) -> str:
        """Return deterministic, sorted-key compact JSON representation."""
        return json.dumps(
            self.to_schema_dict(),
            sort_keys=True,
            separators=(",", ":"),
            ensure_ascii=True,
        )

    def canonical_hash(self) -> str:
        """Return SHA-256 hex digest of ``canonical_json()``."""
        return hashlib.sha256(self.canonical_json().encode("utf-8")).hexdigest()


def validate_custom_motifs(payload: Union[CustomMotifsV1, Dict[str, Any]]) -> CustomMotifsV1:
    """Validate a dict or ``CustomMotifsV1`` strictly against ``custom_motifs_v1``."""
    if isinstance(payload, CustomMotifsV1):
        return payload
    return CustomMotifsV1.model_validate(payload)


def export_custom_motifs_json_schema() -> Dict[str, Any]:
    """Export the Pydantic-generated JSON Schema for ``CustomMotifsV1``."""
    return CustomMotifsV1.model_json_schema()


__all__ = [
    "CUSTOM_MOTIFS_SCHEMA_VERSION",
    "MOTIF_ROLES",
    "MOTIF_SOURCES",
    "MOTIF_ARTICULATIONS",
    "MotifRoleLiteral",
    "MotifSourceLiteral",
    "MotifArticulationLiteral",
    "MotifEventV1",
    "TrackMotifV1",
    "CustomMotifsV1",
    "validate_custom_motifs",
    "export_custom_motifs_json_schema",
]
