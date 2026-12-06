"""Pure-Python Pydantic v2 sidecar schema for ``synth_macros_v1``.

Additive sidecar contract for per-track Apollo Studio Synth preset selection
and normalized 8-macro overrides. Keeps frozen ``score_plan.v1.schema.json``
completely untouched and has zero heavy dependencies (stdlib + Pydantic v2 only).
"""

from __future__ import annotations

import hashlib
import json
import math
from typing import Any, Dict, List, Literal, Mapping, Optional, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator


SYNTH_MACROS_SCHEMA_VERSION: Literal["synth_macros_v1"] = "synth_macros_v1"

# Canonical 8-macro key order aligned with JUCE SynthMacroId (0..7)
SYNTH_MACRO_KEYS: Tuple[str, ...] = (
    "tone",
    "resonance",
    "drive",
    "attack",
    "release",
    "glide",
    "breath",
    "space",
)
_SYNTH_MACRO_KEY_SET = frozenset(SYNTH_MACRO_KEYS)

SynthMacroKeyLiteral = Literal[
    "tone",
    "resonance",
    "drive",
    "attack",
    "release",
    "glide",
    "breath",
    "space",
]
SynthMacroSourceLiteral = Literal["ai", "user", "ai+user"]

PRESET_ID_PATTERN = r"^(analog|studio|user):[a-z0-9_]+$"

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


def _validate_unit_float(value: Any, field_name: str) -> float:
    _reject_bool(value, field_name)
    if not isinstance(value, (int, float)):
        raise ValueError(f"{field_name} must be a finite number in [0.0, 1.0]")
    fval = float(value)
    if not math.isfinite(fval) or fval < 0.0 or fval > 1.0:
        raise ValueError(f"{field_name} must be in [0.0, 1.0], got {value!r}")
    return fval


def _quantize_macro_value(value: float) -> float:
    quantized = round(value, 2)
    # Normalize -0.0 to 0.0 for deterministic canonical JSON serialization
    return 0.0 if quantized == 0.0 else quantized


class TrackRefV1(BaseModel):
    """Reference locating a track in a companion ScorePlan (index -> name -> role)."""

    model_config = _STRICT_CONFIG

    index: Optional[int] = Field(default=None, ge=0)
    role: Optional[str] = None
    name: Optional[str] = None

    @field_validator("index", mode="before")
    @classmethod
    def _validate_index_not_bool(cls, v: Any) -> Any:
        if v is not None:
            _reject_bool(v, "track_ref.index")
            if not isinstance(v, int):
                raise ValueError("track_ref.index must be an integer >= 0")
        return v


class TrackSynthMacrosV1(BaseModel):
    """Per-track synth preset and normalized 0..1 macro overrides."""

    model_config = _STRICT_CONFIG

    track_ref: TrackRefV1
    preset: str = Field(..., pattern=PRESET_ID_PATTERN)
    macros: Dict[SynthMacroKeyLiteral, float] = Field(default_factory=dict)
    source: SynthMacroSourceLiteral = "ai"
    confidence: float = Field(default=0.7, ge=0.0, le=1.0)
    rationale: str = Field(default="", max_length=120)

    @field_validator("macros", mode="before")
    @classmethod
    def _validate_and_quantize_macros(cls, v: Any) -> Dict[str, float]:
        if v is None:
            return {}
        if not isinstance(v, Mapping):
            raise ValueError("macros must be a mapping of canonical macro key -> float in [0.0, 1.0]")
        validated: Dict[str, float] = {}
        for raw_key in sorted(v.keys(), key=str):
            if not isinstance(raw_key, str) or raw_key not in _SYNTH_MACRO_KEY_SET:
                raise ValueError(
                    f"Unknown synth macro key {raw_key!r}; allowed keys: {SYNTH_MACRO_KEYS}"
                )
            fval = _validate_unit_float(v[raw_key], f"macros.{raw_key}")
            validated[raw_key] = _quantize_macro_value(fval)
        return validated

    @field_validator("confidence", mode="before")
    @classmethod
    def _validate_confidence(cls, v: Any) -> float:
        return _validate_unit_float(v, "confidence")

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


class SynthMacrosV1(BaseModel):
    """Frozen Pydantic v2 contract matching ``docs/muse-specs/schemas/synth_macros.v1.schema.json``."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["synth_macros_v1"] = SYNTH_MACROS_SCHEMA_VERSION
    plan_hash: Optional[str] = None
    tracks: List[TrackSynthMacrosV1] = Field(default_factory=list)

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


def validate_synth_macros(data: Union[SynthMacrosV1, Dict[str, Any]]) -> SynthMacrosV1:
    """Validate a dict or ``SynthMacrosV1`` strictly against ``synth_macros_v1``."""
    if isinstance(data, SynthMacrosV1):
        return data
    return SynthMacrosV1.model_validate(data)


def export_synth_macros_json_schema() -> Dict[str, Any]:
    """Export the Pydantic-generated JSON Schema for ``SynthMacrosV1``."""
    return SynthMacrosV1.model_json_schema()


__all__ = [
    "SYNTH_MACROS_SCHEMA_VERSION",
    "SYNTH_MACRO_KEYS",
    "PRESET_ID_PATTERN",
    "SynthMacroKeyLiteral",
    "SynthMacroSourceLiteral",
    "TrackRefV1",
    "TrackSynthMacrosV1",
    "SynthMacrosV1",
    "validate_synth_macros",
    "export_synth_macros_json_schema",
]
