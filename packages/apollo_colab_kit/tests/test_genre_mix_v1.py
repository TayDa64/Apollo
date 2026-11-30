"""Pure-Python unit tests for Role-Slot Genre Mixing (``GenreMixRecipeV1``)."""

from __future__ import annotations

import copy
import subprocess
import sys

import pytest
from pydantic import ValidationError

from apollo_colab_kit import (
    GENRE_MIX_SCHEMA_VERSION,
    GenreMixRecipeV1,
    GenreMixSlotsV1,
    compile_tier0_local_brief,
    compile_tier1_frontier_brief,
    compile_tier2_runtime_spec,
    compose_genre_mix,
    resolve_genre_pack,
)
from apollo_colab_kit.genre_packs import GenrePackNotFoundError
from apollo_colab_kit.schemas.genre_pack import GenrePackV1
from apollo_colab_kit.verifiers.rewards import genre_rules_reward


def test_role_slot_mix_trap_rhythm_ethio_harmony_gfunk_bass():
    recipe = GenreMixRecipeV1(
        base_genre="ethio_jazz",
        slots=GenreMixSlotsV1(
            rhythm="trap",
            harmony="ethio_jazz",
            bass="g_funk",
        ),
        display_name="Addis Trap G-Funk",
        mix_id="mix_addis_trap_gfunk",
    )

    trap_pack = resolve_genre_pack("trap", strict=True)
    ethio_pack = resolve_genre_pack("ethio_jazz", strict=True)
    gfunk_pack = resolve_genre_pack("g_funk", strict=True)
    assert trap_pack is not None and ethio_pack is not None and gfunk_pack is not None

    # Snapshot source packs before composing to verify strict immutability
    trap_before = copy.deepcopy(trap_pack.to_schema_dict())
    ethio_before = copy.deepcopy(ethio_pack.to_schema_dict())
    gfunk_before = copy.deepcopy(gfunk_pack.to_schema_dict())

    mixed = compose_genre_mix(recipe)
    assert isinstance(mixed, GenrePackV1)
    assert mixed.id == "mix_addis_trap_gfunk"
    assert mixed.display_name == "Addis Trap G-Funk"
    assert mixed.extends == "ethio_jazz"
    assert set(mixed.mixins) == {"trap", "g_funk"}

    # Rhythm slot inherited from trap
    assert mixed.rhythm.feel == "half_time"
    assert mixed.rhythm.hihat_rolls is True
    assert mixed.rhythm.half_time_snare is True
    assert mixed.rhythm.bpm_range == trap_pack.rhythm.bpm_range
    assert mixed.rhythm.timelines == trap_pack.rhythm.timelines

    # Harmony slot inherited from ethio_jazz
    assert mixed.harmony.voicing.style == ethio_pack.harmony.voicing.style
    assert mixed.harmony.grammar.qenet_mode == ethio_pack.harmony.grammar.qenet_mode
    assert mixed.primary_scale.name == ethio_pack.primary_scale.name

    # Bass role inherited from g_funk
    assert mixed.roles.role_specs["bass"].default_instrument == gfunk_pack.roles.role_specs["bass"].default_instrument
    assert mixed.roles.role_specs["bass"].pattern_hints == gfunk_pack.roles.role_specs["bass"].pattern_hints

    # Cross-slot forbidden conflicts are resolved fairly:
    # trap uses hihat_roll while ethio_jazz & g_funk forbid it -> hybrid must NOT forbid hihat_roll!
    assert "hihat_roll" not in mixed.roles.forbidden_drums
    assert "trap_hihat_roll" not in mixed.roles.forbidden_drums
    assert "trap_hihat_roll" not in mixed.roles.forbidden_instruments

    # Mandatory instruments reflect chosen slots (trap drums + g_funk synth_bass + ethio_jazz organ)
    mand_low = {m.lower() for m in mixed.roles.mandatory_instruments}
    assert {"kick", "snare", "hihat"}.issubset(mand_low)
    assert gfunk_pack.roles.role_specs["bass"].default_instrument.lower() in mand_low
    assert ethio_pack.roles.role_specs["keys"].default_instrument.lower() in mand_low

    # Verifiers merge harmony metrics from ethio_jazz and widen BKAS fairly
    assert mixed.verifiers.soft_targets["SC"] == ethio_pack.verifiers.soft_targets["SC"]
    assert mixed.verifiers.soft_targets["VLC"] == ethio_pack.verifiers.soft_targets["VLC"]
    assert "BKAS" in mixed.verifiers.soft_targets

    # Deterministic verifier evaluates a compliant hybrid fairly (high score, zero false conflicts)
    hybrid_score = genre_rules_reward(
        list(mixed.roles.mandatory_instruments),
        genre=mixed.id,
        drum_elements=["kick", "snare", "hihat", "hihat_roll"],
        genre_pack=mixed,
    )
    assert hybrid_score >= 0.85

    # 3-Tier compilers consume the composed GenrePackV1 cleanly
    t0 = compile_tier0_local_brief(mixed)
    t1 = compile_tier1_frontier_brief(mixed)
    t2 = compile_tier2_runtime_spec(mixed)
    assert "[GENRE: mix_addis_trap_gfunk" in t0
    assert "ROLES" in t1
    assert t2["id"] == "mix_addis_trap_gfunk"
    assert t2["rhythm"]["half_time_snare"] is True

    # Source packs remain 100% pure and immutable
    assert resolve_genre_pack("trap", strict=True).to_schema_dict() == trap_before  # type: ignore[union-attr]
    assert resolve_genre_pack("ethio_jazz", strict=True).to_schema_dict() == ethio_before  # type: ignore[union-attr]
    assert resolve_genre_pack("g_funk", strict=True).to_schema_dict() == gfunk_before  # type: ignore[union-attr]


def test_macro_blend_weights_normalization_and_numeric_interpolation():
    gfunk = resolve_genre_pack("g_funk", strict=True)
    neosoul = resolve_genre_pack("neo_soul", strict=True)
    assert gfunk is not None and neosoul is not None

    recipe_norm = GenreMixRecipeV1(
        base_genre="g_funk",
        blend_weights={"g_funk": 0.7, "neo_soul": 0.3},
    )
    recipe_unnorm = {
        "schema_version": GENRE_MIX_SCHEMA_VERSION,
        "base_genre": "g-funk",  # alias support
        "blend_weights": {"g-funk": 7.0, "neo soul": 3.0},
    }

    pack_a = compose_genre_mix(recipe_norm)
    pack_b = compose_genre_mix(recipe_unnorm)

    assert pack_a.rhythm.bpm_range == pack_b.rhythm.bpm_range
    assert pack_a.rhythm.default_bpm == pack_b.rhythm.default_bpm
    assert pack_a.rhythm.swing_range == pack_b.rhythm.swing_range

    expected_bpm = round(0.7 * gfunk.rhythm.default_bpm + 0.3 * neosoul.rhythm.default_bpm, 2)
    assert pack_a.rhythm.default_bpm == pytest.approx(expected_bpm, abs=0.05)

    expected_swing = round(0.7 * gfunk.rhythm.default_swing + 0.3 * neosoul.rhythm.default_swing, 4)
    assert pack_a.rhythm.default_swing == pytest.approx(expected_swing, abs=0.002)

    # Role densities also blended cleanly
    gf_dens = gfunk.roles.role_specs["keys"].density_range
    ns_dens = neosoul.roles.role_specs["keys"].density_range
    exp_lo = round(0.7 * gf_dens[0] + 0.3 * ns_dens[0], 3)
    exp_hi = round(0.7 * gf_dens[1] + 0.3 * ns_dens[1], 3)
    assert pack_a.roles.role_specs["keys"].density_range == pytest.approx((exp_lo, exp_hi), abs=0.005)


def test_recipe_validation_rejects_extra_and_invalid_fields():
    with pytest.raises(ValidationError):
        GenreMixRecipeV1.model_validate({"base_genre": "trap", "unknown_field": 123})

    with pytest.raises(ValidationError):
        GenreMixRecipeV1(base_genre="trap", mix_id="INVALID ID!")

    with pytest.raises(ValidationError):
        GenreMixRecipeV1(base_genre="trap", blend_weights={"trap": -0.5, "lofi": 1.0})

    with pytest.raises(ValidationError):
        GenreMixRecipeV1(base_genre="trap", blend_weights={"trap": 0.0})

    with pytest.raises(GenrePackNotFoundError):
        compose_genre_mix({"base_genre": "nonexistent_genre_xyz"})


def test_genre_mix_pure_python_zero_heavy_deps():
    code = (
        "import sys\n"
        "from apollo_colab_kit import GenreMixRecipeV1, GenreMixSlotsV1, compose_genre_mix\n"
        "p = compose_genre_mix({'base_genre': 'trap', 'slots': {'harmony': 'neo_soul'}})\n"
        "assert p.id.startswith('mix_')\n"
        "forbidden = ('multimodal_gen', 'numpy', 'scipy', 'torch', 'librosa', 'pygame', 'soundfile')\n"
        "loaded = [m for m in forbidden if any(k == m or k.startswith(m + '.') for k in sys.modules)]\n"
        "assert not loaded, f'Heavy modules loaded: {loaded}'\n"
        "print('GENRE_MIX_PURE_OK')\n"
    )
    proc = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, check=False)
    assert proc.returncode == 0, f"stderr={proc.stderr}\nstdout={proc.stdout}"
    assert "GENRE_MIX_PURE_OK" in proc.stdout
