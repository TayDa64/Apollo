"""Pure-Python Pydantic v2 contract for ``neural_stem_v1``.

Strict, frozen I/O models for Apollo's audio-native neural stem generation
subsystem (Local GPU / Colab Apache-2.0 ACE-Step HTTP endpoints, BYOK Cloud
Audio APIs, and deterministic callback test adapters).

Zero heavy dependencies: stdlib + Pydantic v2 only.
"""

from __future__ import annotations

import hashlib
import json
import math
from typing import Any, Dict, Literal, Mapping, Optional, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator


NEURAL_STEM_CONTRACT_VERSION: Literal["neural_stem_v1"] = "neural_stem_v1"

STEM_ROLES: Tuple[str, ...] = (
    "lead",
    "strings",
    "pad",
    "brass",
    "vocal_texture",
    "guitar",
    "solo",
)

STEM_BACKENDS: Tuple[str, ...] = (
    "disabled",
    "local_gpu_http",
    "colab_tunnel",
    "byok_cloud_api",
    "callback",
)

STEM_STATUSES: Tuple[str, ...] = ("ok", "unavailable", "error")

StemRoleLiteral = Literal[
    "lead",
    "strings",
    "pad",
    "brass",
    "vocal_texture",
    "guitar",
    "solo",
]

StemBackendLiteral = Literal[
    "disabled",
    "local_gpu_http",
    "colab_tunnel",
    "byok_cloud_api",
    "callback",
]

StemStatusLiteral = Literal["ok", "unavailable", "error"]

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


def _validate_finite_number(value: Any, field_name: str) -> Any:
    _reject_bool(value, field_name)
    if isinstance(value, (int, float)) and not math.isfinite(float(value)):
        raise ValueError(f"{field_name} must be finite, got {value!r}")
    return value


def _validate_strict_int(value: Any, field_name: str) -> Any:
    _reject_bool(value, field_name)
    if isinstance(value, float):
        raise ValueError(f"{field_name} must be an integer, not float")
    return value


class NeuralStemRequestV1(BaseModel):
    """Strict input contract for bar-aligned neural stem generation (``neural_stem_v1``)."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["neural_stem_v1"] = NEURAL_STEM_CONTRACT_VERSION
    request_id: str = Field(default="", max_length=128)
    role: StemRoleLiteral
    prompt: str = Field(..., min_length=1, max_length=2000)
    genre: str = Field(default="", max_length=128)
    bpm: float = Field(default=120.0, ge=30.0, le=240.0)
    key: str = Field(default="C", min_length=1, max_length=16)
    mode: str = Field(default="minor", min_length=1, max_length=32)
    start_bar: int = Field(default=1, ge=1)
    duration_bars: int = Field(default=8, ge=1, le=128)
    duration_seconds: float = Field(default=16.0, gt=0.0, le=600.0)
    conditioning_audio_path: Optional[str] = None
    conditioning_audio_base64: Optional[str] = None
    conditioning_mix_level: float = Field(default=0.7, ge=0.0, le=1.0)
    seed: Optional[int] = None
    sample_rate: int = Field(default=44100, ge=8000, le=192000)
    guidance_scale: float = Field(default=7.5, ge=0.0, le=30.0)

    @model_validator(mode="before")
    @classmethod
    def _derive_duration_seconds_if_omitted(cls, data: Any) -> Any:
        if not isinstance(data, Mapping):
            return data
        if "duration_seconds" in data and data["duration_seconds"] is not None:
            return data
        raw_bars = data.get("duration_bars", 8)
        raw_bpm = data.get("bpm", 120.0)
        if (
            not isinstance(raw_bars, bool)
            and isinstance(raw_bars, int)
            and raw_bars >= 1
            and not isinstance(raw_bpm, bool)
            and isinstance(raw_bpm, (int, float))
            and math.isfinite(float(raw_bpm))
            and float(raw_bpm) > 0.0
        ):
            updated = dict(data)
            updated["duration_seconds"] = round(float(raw_bars) * 4.0 * 60.0 / float(raw_bpm), 4)
            return updated
        return data

    @field_validator(
        "bpm",
        "duration_seconds",
        "conditioning_mix_level",
        "guidance_scale",
        mode="before",
    )
    @classmethod
    def _validate_float_fields(cls, v: Any, info: Any) -> Any:
        return _validate_finite_number(v, str(info.field_name))

    @field_validator("start_bar", "duration_bars", "sample_rate", mode="before")
    @classmethod
    def _validate_int_fields(cls, v: Any, info: Any) -> Any:
        return _validate_strict_int(v, str(info.field_name))

    @field_validator("seed", mode="before")
    @classmethod
    def _validate_optional_seed(cls, v: Any) -> Any:
        if v is None:
            return None
        return _validate_strict_int(v, "seed")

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


class NeuralStemResponseV1(BaseModel):
    """Strict output contract for bar-aligned neural stem generation (``neural_stem_v1``)."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["neural_stem_v1"] = NEURAL_STEM_CONTRACT_VERSION
    request_id: str = Field(default="", max_length=128)
    status: StemStatusLiteral
    role: StemRoleLiteral
    audio_path: str = ""
    sample_rate: int = Field(default=44100, ge=8000, le=192000)
    duration_seconds: float = Field(default=0.0, ge=0.0)
    bpm: float = Field(default=120.0, ge=30.0, le=240.0)
    start_bar: int = Field(default=1, ge=1)
    backend: StemBackendLiteral = "disabled"
    model_id: str = ""
    license_id: str = ""
    latency_ms: float = Field(default=0.0, ge=0.0)
    error_message: str = ""

    @field_validator("duration_seconds", "bpm", "latency_ms", mode="before")
    @classmethod
    def _validate_float_fields(cls, v: Any, info: Any) -> Any:
        return _validate_finite_number(v, str(info.field_name))

    @field_validator("sample_rate", "start_bar", mode="before")
    @classmethod
    def _validate_int_fields(cls, v: Any, info: Any) -> Any:
        return _validate_strict_int(v, str(info.field_name))

    @model_validator(mode="after")
    def _validate_ok_has_audio_path(self) -> "NeuralStemResponseV1":
        if self.status == "ok" and not self.audio_path.strip():
            raise ValueError("NeuralStemResponseV1 with status='ok' requires a non-empty audio_path")
        return self

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-schema-compliant dict omitting unset optional fields."""
        return self.model_dump(mode="json", exclude_none=True)


class NeuralStemProbeV1(BaseModel):
    """Strict capability probe snapshot for a neural stem provider (``neural_stem_v1``)."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["neural_stem_v1"] = NEURAL_STEM_CONTRACT_VERSION
    available: bool
    backend: StemBackendLiteral
    endpoint_url: str = ""
    model_id: str = ""
    license_id: str = ""
    device: str = ""
    api_key_set: bool = False
    reason: str = ""

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize to a JSON-schema-compliant dict omitting unset optional fields."""
        return self.model_dump(mode="json", exclude_none=True)


class NeuralStemContractV1(BaseModel):
    """Root envelope bundling request, response, and probe schemas for ``neural_stem_v1``."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["neural_stem_v1"] = NEURAL_STEM_CONTRACT_VERSION
    request: NeuralStemRequestV1
    response: NeuralStemResponseV1
    probe: NeuralStemProbeV1


def validate_neural_stem_request(
    data: Union[NeuralStemRequestV1, Dict[str, Any]],
) -> NeuralStemRequestV1:
    """Validate a dict or ``NeuralStemRequestV1`` strictly against ``neural_stem_v1``."""
    if isinstance(data, NeuralStemRequestV1):
        return data
    return NeuralStemRequestV1.model_validate(data)


def validate_neural_stem_response(
    data: Union[NeuralStemResponseV1, Dict[str, Any]],
) -> NeuralStemResponseV1:
    """Validate a dict or ``NeuralStemResponseV1`` strictly against ``neural_stem_v1``."""
    if isinstance(data, NeuralStemResponseV1):
        return data
    return NeuralStemResponseV1.model_validate(data)


def validate_neural_stem_probe(
    data: Union[NeuralStemProbeV1, Dict[str, Any]],
) -> NeuralStemProbeV1:
    """Validate a dict or ``NeuralStemProbeV1`` strictly against ``neural_stem_v1``."""
    if isinstance(data, NeuralStemProbeV1):
        return data
    return NeuralStemProbeV1.model_validate(data)


def export_neural_stem_json_schema() -> Dict[str, Any]:
    """Export a Draft-07 compatible JSON Schema dict for ``neural_stem_v1``."""
    return {
        "$schema": "http://json-schema.org/draft-07/schema#",
        "$id": "muse://schemas/neural-stem.v1.json",
        "title": "Apollo Neural Stem v1",
        "description": (
            "Strict I/O contract for bar-aligned audio-native neural stem generation "
            "(Local GPU / Colab Apache-2.0 ACE-Step HTTP, BYOK Cloud Audio API, and callback adapters)."
        ),
        "type": "object",
        "additionalProperties": False,
        "required": ["schema_version", "request", "response", "probe"],
        "properties": {
            "schema_version": {
                "type": "string",
                "const": NEURAL_STEM_CONTRACT_VERSION,
                "enum": [NEURAL_STEM_CONTRACT_VERSION],
            },
            "request": {"$ref": "#/definitions/NeuralStemRequestV1"},
            "response": {"$ref": "#/definitions/NeuralStemResponseV1"},
            "probe": {"$ref": "#/definitions/NeuralStemProbeV1"},
        },
        "definitions": {
            "NeuralStemRequestV1": {
                "type": "object",
                "additionalProperties": False,
                "required": ["role", "prompt"],
                "properties": {
                    "schema_version": {
                        "type": "string",
                        "const": NEURAL_STEM_CONTRACT_VERSION,
                        "enum": [NEURAL_STEM_CONTRACT_VERSION],
                        "default": NEURAL_STEM_CONTRACT_VERSION,
                    },
                    "request_id": {"type": "string", "maxLength": 128, "default": ""},
                    "role": {"type": "string", "enum": list(STEM_ROLES)},
                    "prompt": {"type": "string", "minLength": 1, "maxLength": 2000},
                    "genre": {"type": "string", "maxLength": 128, "default": ""},
                    "bpm": {"type": "number", "minimum": 30.0, "maximum": 240.0, "default": 120.0},
                    "key": {"type": "string", "minLength": 1, "maxLength": 16, "default": "C"},
                    "mode": {"type": "string", "minLength": 1, "maxLength": 32, "default": "minor"},
                    "start_bar": {"type": "integer", "minimum": 1, "default": 1},
                    "duration_bars": {"type": "integer", "minimum": 1, "maximum": 128, "default": 8},
                    "duration_seconds": {
                        "type": "number",
                        "exclusiveMinimum": 0.0,
                        "maximum": 600.0,
                        "default": 16.0,
                    },
                    "conditioning_audio_path": {"type": ["string", "null"], "default": None},
                    "conditioning_audio_base64": {"type": ["string", "null"], "default": None},
                    "conditioning_mix_level": {
                        "type": "number",
                        "minimum": 0.0,
                        "maximum": 1.0,
                        "default": 0.7,
                    },
                    "seed": {"type": ["integer", "null"], "default": None},
                    "sample_rate": {
                        "type": "integer",
                        "minimum": 8000,
                        "maximum": 192000,
                        "default": 44100,
                    },
                    "guidance_scale": {
                        "type": "number",
                        "minimum": 0.0,
                        "maximum": 30.0,
                        "default": 7.5,
                    },
                },
            },
            "NeuralStemResponseV1": {
                "type": "object",
                "additionalProperties": False,
                "required": ["status", "role"],
                "properties": {
                    "schema_version": {
                        "type": "string",
                        "const": NEURAL_STEM_CONTRACT_VERSION,
                        "enum": [NEURAL_STEM_CONTRACT_VERSION],
                        "default": NEURAL_STEM_CONTRACT_VERSION,
                    },
                    "request_id": {"type": "string", "maxLength": 128, "default": ""},
                    "status": {"type": "string", "enum": list(STEM_STATUSES)},
                    "role": {"type": "string", "enum": list(STEM_ROLES)},
                    "audio_path": {"type": "string", "default": ""},
                    "sample_rate": {
                        "type": "integer",
                        "minimum": 8000,
                        "maximum": 192000,
                        "default": 44100,
                    },
                    "duration_seconds": {"type": "number", "minimum": 0.0, "default": 0.0},
                    "bpm": {"type": "number", "minimum": 30.0, "maximum": 240.0, "default": 120.0},
                    "start_bar": {"type": "integer", "minimum": 1, "default": 1},
                    "backend": {
                        "type": "string",
                        "enum": list(STEM_BACKENDS),
                        "default": "disabled",
                    },
                    "model_id": {"type": "string", "default": ""},
                    "license_id": {"type": "string", "default": ""},
                    "latency_ms": {"type": "number", "minimum": 0.0, "default": 0.0},
                    "error_message": {"type": "string", "default": ""},
                },
            },
            "NeuralStemProbeV1": {
                "type": "object",
                "additionalProperties": False,
                "required": ["available", "backend"],
                "properties": {
                    "schema_version": {
                        "type": "string",
                        "const": NEURAL_STEM_CONTRACT_VERSION,
                        "enum": [NEURAL_STEM_CONTRACT_VERSION],
                        "default": NEURAL_STEM_CONTRACT_VERSION,
                    },
                    "available": {"type": "boolean"},
                    "backend": {"type": "string", "enum": list(STEM_BACKENDS)},
                    "endpoint_url": {"type": "string", "default": ""},
                    "model_id": {"type": "string", "default": ""},
                    "license_id": {"type": "string", "default": ""},
                    "device": {"type": "string", "default": ""},
                    "api_key_set": {"type": "boolean", "default": False},
                    "reason": {"type": "string", "default": ""},
                },
            },
        },
    }


__all__ = [
    "NEURAL_STEM_CONTRACT_VERSION",
    "STEM_ROLES",
    "STEM_BACKENDS",
    "STEM_STATUSES",
    "StemRoleLiteral",
    "StemBackendLiteral",
    "StemStatusLiteral",
    "NeuralStemRequestV1",
    "NeuralStemResponseV1",
    "NeuralStemProbeV1",
    "NeuralStemContractV1",
    "validate_neural_stem_request",
    "validate_neural_stem_response",
    "validate_neural_stem_probe",
    "export_neural_stem_json_schema",
]
