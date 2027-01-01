"""Tests for Apollo Hybrid Instrument Patch v1 (.apollo_inst) contract, factory bank & persistence."""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from multimodal_gen.synthesizers.apollo_instrument import (
    SCHEMA_VERSION,
    ApolloInstrumentPatchV1,
    build_patch_from_agent_params,
    find_factory_hybrid_patch,
    get_factory_hybrid_patches,
    list_user_instrument_patches,
    load_instrument_patch,
    resolve_instrument_patch,
    save_instrument_patch,
    tweak_patch_with_agent_params,
)

SCHEMA_PATH = Path(__file__).resolve().parents[1] / "docs" / "muse-specs" / "schemas" / "apollo_instrument.v1.schema.json"


def test_schema_file_exists_and_declares_v1_contract() -> None:
    assert SCHEMA_PATH.is_file(), "Missing apollo_instrument.v1.schema.json"
    schema = json.loads(SCHEMA_PATH.read_text(encoding="utf-8"))
    assert schema["properties"]["schema_version"]["const"] == SCHEMA_VERSION
    assert schema["properties"]["layers"]["minItems"] == 1
    assert schema["properties"]["layers"]["maxItems"] == 4
    art_props = schema["definitions"]["ArticulationSpecV1"]["properties"]
    for key in ("legato_mode", "portamento_ms", "vibrato_depth_cents", "release_noise_type", "round_robin_depth"):
        assert key in art_props


def test_all_8_factory_archetypes_valid_and_unique() -> None:
    patches = get_factory_hybrid_patches()
    assert len(patches) == 8
    ids = [p.id for p in patches]
    assert len(set(ids)) == 8
    expected_ids = {
        "hybrid:concert_grand_piano",
        "hybrid:rhodes_mk1_stage",
        "hybrid:bowed_chamber_strings",
        "hybrid:acoustic_guitar_hybrid",
        "hybrid:warm_upright_bass",
        "hybrid:studio_brass_section",
        "hybrid:analog_poly_lead",
        "hybrid:world_krar_pluck",
    }
    assert set(ids) == expected_ids

    # Every factory patch must round-trip cleanly and define real multi-layer timbre + expression
    for p in patches:
        assert p.schema_version == SCHEMA_VERSION
        assert len(p.layers) >= 2
        assert p.body_resonator.preset != "off"
        assert p.body_resonator.mix > 0.0
        assert p.articulation.round_robin_depth > 0.0
        reloaded = ApolloInstrumentPatchV1.model_validate(p.model_dump(exclude_none=True))
        assert reloaded == p


def test_save_load_and_atomic_catalog_registration(tmp_path: Path) -> None:
    inst_dir = tmp_path / "instruments"
    cat_file = tmp_path / "instrument_catalog.json"

    base = find_factory_hybrid_patch("hybrid:concert_grand_piano")
    assert base is not None
    custom = base.model_copy(deep=True)
    custom.id = "user_inst:warm_felt_grand"
    custom.display_name = "Warm Felt Grand"
    custom.articulation.release_noise_level = 0.55

    saved_path = save_instrument_patch(custom, instruments_dir=inst_dir, catalog_file=cat_file)
    assert saved_path.is_file()
    assert saved_path.name == "warm_felt_grand.apollo_inst"

    loaded = load_instrument_patch(saved_path)
    assert loaded.id == "user_inst:warm_felt_grand"
    assert loaded.articulation.release_noise_level == pytest.approx(0.55)

    listed = list_user_instrument_patches(instruments_dir=inst_dir)
    assert [p.id for p in listed] == ["user_inst:warm_felt_grand"]
    assert resolve_instrument_patch("user_inst:warm_felt_grand", instruments_dir=inst_dir) is not None
    assert resolve_instrument_patch("hybrid:rhodes_mk1_stage", instruments_dir=inst_dir) is not None

    cat_data = json.loads(cat_file.read_text(encoding="utf-8"))
    assert cat_data["format"] == "apollo_catalog_v1"
    matching = [item for item in cat_data["items"] if item["id"] == "user_inst:warm_felt_grand"]
    assert len(matching) == 1
    assert matching[0]["source_type"] == "apollo_inst"
    assert matching[0]["family"] == "Keys"


def test_agent_create_and_tweak_clamps_bounds() -> None:
    created = build_patch_from_agent_params(
        {
            "base_template": "hybrid:bowed_chamber_strings",
            "display_name": "Silky Solo Cello",
            "articulation": {
                "legato_mode": "legato",
                "portamento_ms": 99999.0,  # clamped to 1000
                "vibrato_depth_cents": 24.0,
                "release_noise_type": "bow_air",
                "release_noise_level": 0.48,
                "round_robin_depth": 0.75,
            },
            "body_resonator": {"preset": "wooden_bass", "mix": 0.62},
            "layer_tweaks": [{"layer_index": 0, "filter_cutoff_hz": 4200.0, "level_db": 2.0}],
        }
    )
    assert created.id == "user_inst:silky_solo_cello"
    assert created.articulation.portamento_ms == pytest.approx(1000.0)
    assert created.articulation.vibrato_depth_cents == pytest.approx(24.0)
    assert created.body_resonator.preset == "wooden_bass"
    assert created.layers[0].filter_cutoff_hz == pytest.approx(4200.0)

    tweaked = tweak_patch_with_agent_params(
        created,
        {
            "articulation": {"vibrato_rate_hz": 6.1, "round_robin_pitch_cents": 99.0},
            "master_gain_db": -3.0,
        },
    )
    assert tweaked.articulation.vibrato_rate_hz == pytest.approx(6.1)
    assert tweaked.articulation.round_robin_pitch_cents == pytest.approx(15.0)
    assert tweaked.master_gain_db == pytest.approx(-3.0)


def test_daw_tools_validate_hybrid_instrument_actions() -> None:
    from multimodal_gen.agent_runtime.daw_tools import validate_daw_actions

    validated, events = validate_daw_actions(
        [
            {
                "tool_name": "create_hybrid_instrument",
                "params": {
                    "display_name": "Velvet Felt Piano",
                    "base_template": "hybrid:concert_grand_piano",
                    "track": "Keys",
                    "articulation": {
                        "release_noise_type": "piano_damper",
                        "release_noise_level": 0.45,
                        "round_robin_depth": 0.6,
                    },
                },
            },
            {
                "tool_name": "tweak_hybrid_instrument",
                "params": {
                    "track": "Strings",
                    "articulation": {"legato_mode": "legato", "portamento_ms": 110.0, "vibrato_depth_cents": 22.0},
                    "body_resonator": {"preset": "chamber_hall", "mix": 0.52},
                },
            },
            {
                "tool_name": "assign_hybrid_instrument",
                "params": {"track": "Bass", "patch_id": "hybrid:warm_upright_bass"},
            },
            {
                "tool_name": "assign_hybrid_instrument",
                "params": {"track": "Bass", "patch_id": "invalid_prefix"},
            },
        ]
    )
    assert len(validated) == 3
    error_events = [ev for ev in events if ev.status == "error"]
    assert len(error_events) == 1
    assert validated[0]["tool_name"] == "create_hybrid_instrument"
    assert validated[0]["params"]["id"] == "user_inst:velvet_felt_piano"
    assert validated[1]["tool_name"] == "tweak_hybrid_instrument"
    assert validated[1]["params"]["articulation"]["legato_mode"] == "legato"
    assert validated[2]["tool_name"] == "assign_hybrid_instrument"
    assert validated[2]["params"]["patch_id"] == "hybrid:warm_upright_bass"

