"""
Slice 10D-2 — ``synth_macros_v1`` Sidecar Schema, Pure-Python Pydantic Model,
16 Apollo Studio Presets, and Additive AI Catalog Summary Tests.
"""

from __future__ import annotations

import ast
import hashlib
import json
import re
from pathlib import Path
from typing import Any, Dict

import pytest
from pydantic import ValidationError

from apollo_colab_kit.schemas import (
    PRESET_ID_PATTERN,
    SYNTH_MACRO_KEYS,
    SYNTH_MACROS_SCHEMA_VERSION,
    SynthMacrosV1,
    TrackRefV1,
    TrackSynthMacrosV1,
    export_synth_macros_json_schema,
    validate_synth_macros,
)
from multimodal_gen.instrument_catalog import (
    APOLLO_SYNTH_MACRO_KEYS,
    CANONICAL_FAMILIES,
    InstrumentCatalog,
    get_all_built_in_synth_presets,
    get_apollo_analog_presets,
    get_apollo_studio_presets,
    is_item_playable,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
SCHEMA_JSON_PATH = REPO_ROOT / "docs" / "muse-specs" / "schemas" / "synth_macros.v1.schema.json"

EXPECTED_STUDIO_IDS = [
    "studio:808_sub_glide",
    "studio:rhodes_mk1",
    "studio:wurlitzer_200a",
    "studio:clavinet_d6",
    "studio:fm_solid_bass",
    "studio:crystal_dx_bell",
    "studio:acoustic_guitar",
    "studio:upright_acoustic_bass",
    "studio:ethiopian_krar",
    "studio:concert_harp",
    "studio:gm_808_drum_kit",
    "studio:gm_acoustic_drum_kit",
    "studio:warm_string_ensemble",
    "studio:section_brass_horns",
    "studio:vocal_choir_pad",
    "studio:airy_flute_washint",
]


def _sample_valid_payload() -> Dict[str, Any]:
    return {
        "schema_version": "synth_macros_v1",
        "plan_hash": "a" * 64,
        "tracks": [
            {
                "track_ref": {"index": 3, "role": "lead", "name": "Whine Lead"},
                "preset": "analog:gfunk_whine_lead",
                "macros": {
                    "tone": 0.424,
                    "glide": 0.651,
                    "breath": 0.549,
                    "space": 0.3,
                },
                "source": "ai",
                "confidence": 0.82,
                "rationale": "Smooth West Coast sine-saw glide lead with subtle breath",
            },
            {
                "track_ref": {"role": "keys"},
                "preset": "studio:rhodes_mk1",
                "macros": {"tone": 0.6, "drive": 0.25},
                "source": "ai+user",
            },
        ],
    }


# ---------------------------------------------------------------------------
# 1. SynthMacrosV1 Pydantic Model Validation, Quantization & Determinism
# ---------------------------------------------------------------------------


def test_synth_macros_v1_valid_defaults_and_quantization() -> None:
    assert SYNTH_MACROS_SCHEMA_VERSION == "synth_macros_v1"
    assert SYNTH_MACRO_KEYS == (
        "tone",
        "resonance",
        "drive",
        "attack",
        "release",
        "glide",
        "breath",
        "space",
    )

    model = validate_synth_macros(_sample_valid_payload())
    assert isinstance(model, SynthMacrosV1)
    assert model.schema_version == "synth_macros_v1"
    assert model.plan_hash == "a" * 64
    assert len(model.tracks) == 2

    t0 = model.tracks[0]
    assert t0.track_ref == TrackRefV1(index=3, role="lead", name="Whine Lead")
    assert t0.preset == "analog:gfunk_whine_lead"
    # Quantized deterministically to 0.01
    assert t0.macros == {
        "breath": 0.55,
        "glide": 0.65,
        "space": 0.3,
        "tone": 0.42,
    }
    assert t0.source == "ai"
    assert t0.confidence == 0.82

    # Defaults on second track
    t1 = model.tracks[1]
    assert t1.source == "ai+user"
    assert t1.confidence == 0.7
    assert t1.rationale == ""

    # User preset and zero/one boundaries + -0.0 normalization
    t_user = TrackSynthMacrosV1(
        track_ref=TrackRefV1(name="Custom Sub"),
        preset="user:my_custom_808",
        macros={"tone": 0.0, "drive": 1.0, "glide": -0.001 + 0.001},
        source="user",
    )
    assert t_user.macros["tone"] == 0.0
    assert t_user.macros["drive"] == 1.0
    assert t_user.macros["glide"] == 0.0


def test_synth_macros_v1_deterministic_canonical_json_and_hash() -> None:
    p1 = {
        "schema_version": "synth_macros_v1",
        "plan_hash": "deadbeef",
        "tracks": [
            {
                "track_ref": {"name": "Lead", "index": 1, "role": "lead"},
                "preset": "analog:gfunk_whine_lead",
                "macros": {"space": 0.304, "tone": 0.421, "glide": 0.649},
                "source": "ai",
                "confidence": 0.7,
                "rationale": "Classic glide",
            }
        ],
    }
    # Different key insertion order + values that quantize to identical 0.01 grid
    p2 = {
        "tracks": [
            {
                "rationale": "Classic glide",
                "confidence": 0.7,
                "source": "ai",
                "macros": {"tone": 0.424, "glide": 0.651, "space": 0.296},
                "preset": "analog:gfunk_whine_lead",
                "track_ref": {"role": "lead", "name": "Lead", "index": 1},
            }
        ],
        "plan_hash": "deadbeef",
        "schema_version": "synth_macros_v1",
    }

    m1 = SynthMacrosV1.model_validate(p1)
    m2 = SynthMacrosV1.model_validate(p2)

    assert m1.canonical_json() == m2.canonical_json()
    assert m1.canonical_hash() == m2.canonical_hash()
    assert len(m1.canonical_hash()) == 64
    assert (
        m1.canonical_hash()
        == hashlib.sha256(m1.canonical_json().encode("utf-8")).hexdigest()
    )
    # Keys in canonical_json must be sorted
    parsed = json.loads(m1.canonical_json())
    assert list(parsed.keys()) == sorted(parsed.keys())
    assert list(parsed["tracks"][0]["macros"].keys()) == ["glide", "space", "tone"]


def test_synth_macros_v1_rejects_bool_values() -> None:
    # bool in macros
    for bad_bool in (True, False):
        with pytest.raises(ValidationError):
            TrackSynthMacrosV1(
                track_ref=TrackRefV1(index=0),
                preset="analog:moog_sub_bass",
                macros={"tone": bad_bool},  # type: ignore[dict-item]
            )

    # bool in confidence
    with pytest.raises(ValidationError):
        TrackSynthMacrosV1(
            track_ref=TrackRefV1(index=0),
            preset="analog:moog_sub_bass",
            macros={"tone": 0.5},
            confidence=True,  # type: ignore[arg-type]
        )

    # bool in track_ref.index
    with pytest.raises(ValidationError):
        TrackRefV1(index=False)  # type: ignore[arg-type]


@pytest.mark.parametrize("bad_val", [-0.01, -1.0, 1.001, 2.0, float("nan"), float("inf"), float("-inf")])
def test_synth_macros_v1_rejects_out_of_bounds_and_non_finite(bad_val: float) -> None:
    with pytest.raises(ValidationError):
        TrackSynthMacrosV1(
            track_ref=TrackRefV1(role="bass"),
            preset="studio:808_sub_glide",
            macros={"drive": bad_val},
        )

    with pytest.raises(ValidationError):
        TrackSynthMacrosV1(
            track_ref=TrackRefV1(role="bass"),
            preset="studio:808_sub_glide",
            macros={"drive": 0.5},
            confidence=bad_val,
        )


def test_synth_macros_v1_rejects_unknown_macro_keys_and_extra_fields() -> None:
    with pytest.raises(ValidationError):
        TrackSynthMacrosV1.model_validate(
            {
                "track_ref": {"index": 0},
                "preset": "studio:rhodes_mk1",
                "macros": {"cutoff": 0.5},
            }
        )

    with pytest.raises(ValidationError):
        SynthMacrosV1.model_validate(
            {
                "schema_version": "synth_macros_v1",
                "tracks": [],
                "unexpected_root_field": 123,
            }
        )

    with pytest.raises(ValidationError):
        TrackRefV1.model_validate({"index": 0, "channel": 1})


@pytest.mark.parametrize(
    "bad_preset",
    [
        "",
        "gfunk_whine_lead",
        "vst3:vital",
        "sf2:fluid_gm",
        "analog:",
        "studio:RhodesMk1",
        "analog:moog-sub",
        "user:my preset",
        "other:patch_1",
    ],
)
def test_synth_macros_v1_rejects_invalid_preset_regex(bad_preset: str) -> None:
    with pytest.raises(ValidationError):
        TrackSynthMacrosV1(
            track_ref=TrackRefV1(role="lead"),
            preset=bad_preset,
            macros={"tone": 0.5},
        )


def test_synth_macros_v1_rationale_length_and_source_literal() -> None:
    ok_120 = "x" * 120
    t_ok = TrackSynthMacrosV1(
        track_ref=TrackRefV1(role="pad"),
        preset="studio:vocal_choir_pad",
        macros={"space": 0.8},
        rationale=ok_120,
    )
    assert len(t_ok.rationale) == 120

    with pytest.raises(ValidationError):
        TrackSynthMacrosV1(
            track_ref=TrackRefV1(role="pad"),
            preset="studio:vocal_choir_pad",
            macros={"space": 0.8},
            rationale="x" * 121,
        )

    with pytest.raises(ValidationError):
        TrackSynthMacrosV1.model_validate(
            {
                "track_ref": {"role": "pad"},
                "preset": "studio:vocal_choir_pad",
                "macros": {},
                "source": "robot",
            }
        )


# ---------------------------------------------------------------------------
# 2. JSON Schema File Contract Alignment
# ---------------------------------------------------------------------------


def test_json_schema_file_loads_and_matches_pydantic_model() -> None:
    assert SCHEMA_JSON_PATH.is_file(), f"Missing schema file: {SCHEMA_JSON_PATH}"
    schema = json.loads(SCHEMA_JSON_PATH.read_text(encoding="utf-8"))

    assert schema["$schema"] == "http://json-schema.org/draft-07/schema#"
    assert schema["additionalProperties"] is False
    assert schema["properties"]["schema_version"]["const"] == SYNTH_MACROS_SCHEMA_VERSION
    assert set(schema["required"]) == {"schema_version", "tracks"}

    track_def = schema["definitions"]["TrackSynthMacrosV1"]
    assert track_def["additionalProperties"] is False
    assert track_def["properties"]["preset"]["pattern"] == PRESET_ID_PATTERN
    assert track_def["properties"]["rationale"]["maxLength"] == 120
    assert track_def["properties"]["source"]["enum"] == ["ai", "user", "ai+user"]
    assert track_def["properties"]["confidence"]["minimum"] == 0.0
    assert track_def["properties"]["confidence"]["maximum"] == 1.0

    macro_map_def = schema["definitions"]["SynthMacroMapV1"]
    assert macro_map_def["additionalProperties"] is False
    assert set(macro_map_def["properties"].keys()) == set(SYNTH_MACRO_KEYS)
    for key in SYNTH_MACRO_KEYS:
        prop = macro_map_def["properties"][key]
        assert prop["type"] == "number"
        assert prop["minimum"] == 0.0
        assert prop["maximum"] == 1.0

    # Pydantic model JSON schema export also aligns cleanly
    pyd_schema = export_synth_macros_json_schema()
    assert pyd_schema["additionalProperties"] is False
    assert "tracks" in pyd_schema["properties"]

    # If jsonschema is installed, run real Draft-07 validation against serialized model
    try:
        import jsonschema  # type: ignore[import-untyped]
    except ImportError:
        return

    validator = jsonschema.Draft7Validator(schema)
    model = validate_synth_macros(_sample_valid_payload())
    assert list(validator.iter_errors(model.to_schema_dict())) == []

    # Invalid payloads rejected by JSON Schema
    bad_unknown_macro = {
        "schema_version": "synth_macros_v1",
        "tracks": [
            {
                "track_ref": {"index": 0},
                "preset": "studio:rhodes_mk1",
                "macros": {"not_a_macro": 0.5},
            }
        ],
    }
    assert list(validator.iter_errors(bad_unknown_macro)) != []

    bad_preset = {
        "schema_version": "synth_macros_v1",
        "tracks": [
            {
                "track_ref": {"index": 0},
                "preset": "vst3:vital",
                "macros": {"tone": 0.5},
            }
        ],
    }
    assert list(validator.iter_errors(bad_preset)) != []

    bad_rationale = {
        "schema_version": "synth_macros_v1",
        "tracks": [
            {
                "track_ref": {"index": 0},
                "preset": "studio:rhodes_mk1",
                "macros": {"tone": 0.5},
                "rationale": "z" * 121,
            }
        ],
    }
    assert list(validator.iter_errors(bad_rationale)) != []


# ---------------------------------------------------------------------------
# 3. Instrument Catalog: 8 Analog + 16 Studio = 24 Built-In Synth Presets
# ---------------------------------------------------------------------------


def test_instrument_catalog_remains_stdlib_only() -> None:
    module_path = REPO_ROOT / "multimodal_gen" / "instrument_catalog.py"
    tree = ast.parse(module_path.read_text(encoding="utf-8"))
    forbidden = {
        "librosa",
        "scipy",
        "numpy",
        "torch",
        "pydantic",
        "mido",
        "soundfile",
        "pygame",
        "apollo_colab_kit",
    }
    imported: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                imported.add(alias.name.split(".")[0])
        elif isinstance(node, ast.ImportFrom) and node.module:
            imported.add(node.module.split(".")[0])

    assert imported.isdisjoint(forbidden), f"Forbidden non-stdlib imports: {imported & forbidden}"


def test_builtin_analog_8_studio_16_and_all_24_presets() -> None:
    analog = get_apollo_analog_presets()
    studio = get_apollo_studio_presets()
    all_presets = get_all_built_in_synth_presets()

    assert len(analog) == 8
    assert len(studio) == 16
    assert len(all_presets) == 24

    assert all(p.source_type == "apollo_analog" for p in analog)
    assert all(p.pack_name == "Apollo Analog" for p in analog)

    assert [p.id for p in studio] == EXPECTED_STUDIO_IDS
    assert all(p.source_type == "apollo_studio" for p in studio)
    assert all(p.pack_name == "Apollo Studio" for p in studio)
    assert all(p.family in CANONICAL_FAMILIES for p in all_presets)
    assert all(is_item_playable(p) for p in all_presets)

    # Every built-in preset ID must satisfy synth_macros_v1 preset regex
    preset_re = re.compile(PRESET_ID_PATTERN)
    for preset in all_presets:
        assert preset_re.match(preset.id), f"Preset ID failed regex: {preset.id}"

    # All 24 IDs are unique
    assert len({p.id for p in all_presets}) == 24
    assert APOLLO_SYNTH_MACRO_KEYS == SYNTH_MACRO_KEYS


def test_ai_catalog_summary_includes_additive_engine_and_macro_keys(tmp_path: Path) -> None:
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    # Baseline catalog remains 8 items for Slice 10A/10B zero-regression
    assert len(cat.items) == 8

    # Register a VST3 plugin to verify non-Apollo entries do NOT gain engine/macro_keys
    cat.upsert_vst3_plugins(
        [
            {
                "id": "vst3:vital_synth",
                "display_name": "Vital",
                "manufacturer": "Matt Tytel",
                "category": "Instrument|Synth",
                "file_or_identifier": "C:/VST3/Vital.vst3",
            }
        ],
        save=False,
    )

    # Seed the 16 Apollo Studio presets opt-in and verify summary metadata on both types
    added = cat.seed_apollo_studio_presets(save=False)
    assert added == 16
    assert len(cat.items) == 24 + 1

    summary = cat.get_ai_catalog_summary(max_per_family=12)
    flat_entries = [
        entry
        for fam_list in summary["families"].values()
        for entry in fam_list
    ]
    by_id = {entry["id"]: entry for entry in flat_entries}

    # Analog item
    whine = by_id["analog:gfunk_whine_lead"]
    assert whine["source_type"] == "apollo_analog"
    assert whine["engine"] == "virtual_analog"
    assert whine["macro_keys"] == list(SYNTH_MACRO_KEYS)

    # Studio items across all 5 engines
    assert by_id["studio:808_sub_glide"]["engine"] == "virtual_analog"
    assert by_id["studio:rhodes_mk1"]["engine"] == "fm_electric_piano"
    assert by_id["studio:ethiopian_krar"]["engine"] == "waveguide_pluck"
    assert by_id["studio:gm_808_drum_kit"]["engine"] == "physical_drum_kit"
    assert by_id["studio:warm_string_ensemble"]["engine"] == "formant_ensemble"

    for studio_id in EXPECTED_STUDIO_IDS:
        assert studio_id in by_id
        assert by_id[studio_id]["source_type"] == "apollo_studio"
        assert by_id[studio_id]["macro_keys"] == list(SYNTH_MACRO_KEYS)
        assert isinstance(by_id[studio_id]["engine"], str) and by_id[studio_id]["engine"]

    # Non-Apollo VST3 entry remains clean without synth macro metadata
    vital = by_id["vst3:vital_synth"]
    assert vital["source_type"] == "vst3"
    assert "engine" not in vital
    assert "macro_keys" not in vital
