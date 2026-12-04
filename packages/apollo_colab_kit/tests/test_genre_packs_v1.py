"""Comprehensive pure-Python unit tests for Apollo ``GenrePack v1`` & RSI additive schemas."""

from __future__ import annotations

import json
from pathlib import Path

import pytest
import yaml
from pydantic import ValidationError

from apollo_colab_kit import (
    GENRE_ARCHETYPE_SCHEMA_VERSION,
    GenreArchetypeV1,
    GenrePackRegistry,
    compile_genre_prompt,
    compile_tier0_local_brief,
    compile_tier1_frontier_brief,
    compile_tier2_runtime_spec,
    get_all_genre_aliases,
    list_genre_archetypes,
    list_genre_packs,
    resolve_genre_pack,
    select_genre_archetype,
    validate_genre_archetype,
)
from apollo_colab_kit.genre_packs import (
    GenrePackCycleError,
    GenrePackDepthError,
    GenrePackNotFoundError,
    find_builtin_genre_packs_dir,
    load_genre_pack_registry,
)
from apollo_colab_kit.prompt_sweep import GENRE_SWEEP_PROFILES
from apollo_colab_kit.schemas import (
    DIAGNOSTIC_SCHEMA_VERSION,
    FEEDBACK_SCHEMA_VERSION,
    GENRE_PACK_SCHEMA_VERSION,
    PREFERENCE_SCHEMA_VERSION,
    RSI_MANIFEST_SCHEMA_VERSION,
    DiagnosticFaultV1,
    GenrePackV1,
    PreferenceRecordV1,
    ProducerEditDeltaV1,
    ProducerFeedbackV1,
    RsiBundleManifestV1,
    VerifierDiagnosticV1,
    export_genre_pack_json_schema,
    load_bundled_schema,
    validate_genre_pack,
)

REPO_ROOT = Path(__file__).resolve().parents[3]
CANONICAL_SCHEMA_PATH = REPO_ROOT / "docs" / "muse-specs" / "schemas" / "genre_pack.v1.schema.json"
GOLDEN_PROMPTS_PATH = REPO_ROOT / "tests" / "fixtures" / "golden_prompts.json"
LEGACY_GENRES_JSON_PATH = REPO_ROOT / "multimodal_gen" / "genres.json"

AUTHORITATIVE_QENET_INTERVALS = {
    "tizita_major": [0, 2, 4, 7, 9],
    "tizita_minor": [0, 2, 3, 7, 8],
    "bati_major": [0, 4, 5, 7, 11],
    "bati_minor": [0, 3, 5, 7, 10],
    "ambassel": [0, 1, 5, 7, 8],
    "anchihoye": [0, 1, 5, 6, 9],
}


# =============================================================================
# 1. CANONICAL JSON SCHEMA & YAML PARITY
# =============================================================================


def test_canonical_and_bundled_json_schema_parity():
    assert CANONICAL_SCHEMA_PATH.is_file(), "Canonical genre_pack.v1.schema.json missing"
    canonical = json.loads(CANONICAL_SCHEMA_PATH.read_text(encoding="utf-8"))
    bundled = load_bundled_schema("genre_pack.v1.schema.json")
    exported = export_genre_pack_json_schema()

    assert canonical == bundled
    assert canonical == exported
    assert canonical["$id"] == "apollo://schemas/genre-pack.v1.json"


def test_all_builtin_yaml_packs_load_and_validate():
    builtin_dir = find_builtin_genre_packs_dir()
    assert builtin_dir is not None and builtin_dir.is_dir()

    reg = load_genre_pack_registry(search_dirs=[builtin_dir], include_user_dir=False)
    concrete = reg.list_packs(include_abstract=False)
    all_packs = reg.list_packs(include_abstract=True)

    assert len(concrete) >= 29
    assert len(all_packs) >= 40

    try:
        import jsonschema  # type: ignore
    except ImportError:
        jsonschema = None

    schema = load_bundled_schema("genre_pack.v1.schema.json")
    for pack in all_packs:
        assert isinstance(pack, GenrePackV1)
        assert pack.schema_version == GENRE_PACK_SCHEMA_VERSION
        payload = pack.to_schema_dict()
        # Round-trip Pydantic strict validation
        assert validate_genre_pack(payload) == pack
        if jsonschema is not None:
            jsonschema.validate(instance=payload, schema=schema)


# =============================================================================
# 2. FULL PARITY: GOLDEN PROMPTS, PROMPT SWEEP, GENRES.JSON, ROCK & NEW PACKS
# =============================================================================


def test_every_golden_prompt_genre_resolves():
    golden = json.loads(GOLDEN_PROMPTS_PATH.read_text(encoding="utf-8"))
    assert len(golden) >= 20
    for entry in golden:
        expected_genre = entry["expected_genre"]
        pack = resolve_genre_pack(expected_genre, include_user_dir=False)
        assert pack is not None, f"Golden prompt genre {expected_genre!r} failed to resolve"
        assert not pack.abstract


def test_prompt_sweep_and_legacy_genres_json_full_parity():
    for profile in GENRE_SWEEP_PROFILES:
        pack = resolve_genre_pack(profile.genre, include_user_dir=False)
        assert pack is not None, f"prompt_sweep genre {profile.genre!r} failed to resolve"

    legacy_data = json.loads(LEGACY_GENRES_JSON_PATH.read_text(encoding="utf-8"))
    for legacy_genre in legacy_data["genres"].keys():
        pack = resolve_genre_pack(legacy_genre, include_user_dir=False)
        assert pack is not None, f"genres.json genre {legacy_genre!r} failed to resolve"


def test_headline_slice4_genres_and_aliases():
    required_ids = (
        "tezeta_6_8",
        "amapiano",
        "dark_trap",
        "g_funk",
        "classic_rock",
        "grunge",
        "punk_rock",
        "indie_rock",
        "alternative_rock",
        "rock",
        "ethio_jazz",
        "ethiopian_traditional",
        "eskista",
        "ethiopian",
        "trap",
        "trap_soul",
        "boom_bap",
        "lofi",
        "drill",
        "rnb",
        "neo_soul",
        "jazz",
        "house",
        "pop",
        "cinematic",
        "classical",
        "ambient",
    )
    for gid in required_ids:
        pack = resolve_genre_pack(gid, include_user_dir=False)
        assert pack is not None and pack.id == gid, f"Expected exact pack id {gid!r}"

    alias_cases = {
        "g-funk": "g_funk",
        "gfunk": "g_funk",
        "lo-fi": "lofi",
        "lo fi": "lofi",
        "r&b": "rnb",
        "r n b": "rnb",
        "alt-rock": "alternative_rock",
        "90's rock": "rock",
        "uk drill": "drill",
        "tizita 6 8": "tezeta_6_8",
        "ama-piano": "amapiano",
        "ethio-jazz": "ethio_jazz",
        "film score": "cinematic",
    }
    aliases = get_all_genre_aliases(include_user_dir=False)
    assert len(aliases) >= 100
    for raw_alias, canonical_id in alias_cases.items():
        resolved = resolve_genre_pack(raw_alias, include_user_dir=False)
        assert resolved is not None and resolved.id == canonical_id, (
            f"Alias {raw_alias!r} resolved to {resolved.id if resolved else None!r}, expected {canonical_id!r}"
        )


def test_unknown_genre_resolution_behavior():
    assert resolve_genre_pack("totally_unknown_genre_xyz", include_user_dir=False) is None
    with pytest.raises(GenrePackNotFoundError):
        resolve_genre_pack("totally_unknown_genre_xyz", include_user_dir=False, strict=True)


# =============================================================================
# 3. MUSICOLOGY & ETHIOPIAN QENET EXACT INTERVAL PARITY
# =============================================================================


def test_ethiopian_qenet_intervals_match_ethiopian_sot():
    for gid in ("ethio_jazz", "tezeta_6_8", "ethiopian", "ethiopian_traditional"):
        pack = resolve_genre_pack(gid, include_user_dir=False, strict=True)
        assert pack is not None
        intervals = {s.name: list(s.intervals) for s in pack.harmony.scale_systems}
        for qenet_name, expected in AUTHORITATIVE_QENET_INTERVALS.items():
            assert intervals.get(qenet_name) == expected, (
                f"{gid}: qenet {qenet_name} intervals={intervals.get(qenet_name)}, expected={expected}"
            )

    tezeta = resolve_genre_pack("tezeta_6_8", include_user_dir=False, strict=True)
    assert tezeta is not None
    assert tezeta.rhythm.default_meter == (6, 8)
    assert tezeta.rhythm.feel == "compound_3_3"
    assert tezeta.primary_scale.name == "tizita_minor"
    assert list(tezeta.primary_scale.intervals) == [0, 2, 3, 7, 8]
    assert tezeta.default_score_plan_mode == "minor"
    timeline_names = {t.name for t in tezeta.rhythm.timelines}
    assert {"kebero_6_8", "afro_bell"}.issubset(timeline_names)

    eskista = resolve_genre_pack("eskista", include_user_dir=False, strict=True)
    assert eskista is not None
    assert eskista.primary_scale.name == "bati_minor"
    assert list(eskista.primary_scale.intervals) == [0, 3, 5, 7, 10]


def test_blueprint_four_showcase_genres_and_rock_subgenres():
    # Amapiano: bass-kick interweave & drop-2 lush chords
    amapiano = resolve_genre_pack("amapiano", include_user_dir=False, strict=True)
    assert amapiano is not None
    assert amapiano.roles.bass_kick_mode == "interweave"
    assert amapiano.verifiers.soft_targets["BKAS"].min == pytest.approx(0.20)
    assert amapiano.verifiers.soft_targets["BKAS"].max == pytest.approx(0.60)
    assert amapiano.verifiers.soft_targets["VLC"].max <= 2.2
    assert amapiano.verifiers.soft_targets["POLY"].min >= 3.5

    # Dark Trap: Phrygian + tight BKAS lock
    dark_trap = resolve_genre_pack("dark_trap", include_user_dir=False, strict=True)
    assert dark_trap is not None
    assert dark_trap.extends == "trap"
    assert dark_trap.rhythm.feel == "half_time"
    assert dark_trap.primary_scale.name == "phrygian"
    assert dark_trap.roles.bass_kick_mode == "lock"
    assert dark_trap.verifiers.soft_targets["BKAS"].min >= 0.78

    # G-Funk: west_coast + pfunk_synth_lead mixin with $add patch
    gfunk = resolve_genre_pack("g_funk", include_user_dir=False, strict=True)
    assert gfunk is not None
    assert gfunk.extends == "west_coast"
    assert "pfunk_synth_lead" in gfunk.mixins
    assert "whine_lead" in gfunk.roles.mandatory_instruments
    assert "pfunk_skank" in gfunk.roles.role_specs["keys"].pattern_hints
    assert "talk_box" in gfunk.roles.recommended_instruments
    assert "synth_bass" in gfunk.roles.recommended_instruments  # inherited from west_coast

    # All 5 rock subgenres inherit live-band guitar identity (never pop!)
    for sub in ("classic_rock", "grunge", "punk_rock", "indie_rock", "alternative_rock"):
        rp = resolve_genre_pack(sub, include_user_dir=False, strict=True)
        assert rp is not None
        assert rp.family == "rock"
        assert rp.extends == "rock"
        assert "guitar" in rp.roles.mandatory_instruments
        assert "808" in rp.roles.forbidden_drums
        assert "clap" in rp.roles.forbidden_drums

    # Drumless genres
    for gid in ("ambient", "cinematic", "classical"):
        p = resolve_genre_pack(gid, include_user_dir=False, strict=True)
        assert p is not None
        assert p.roles.requires_drums is False
        assert p.verifiers.hard_invariants.require_drums is False


# =============================================================================
# 4. DAG INHERITANCE, MIXINS, LIST PATCHING, CYCLES & DEPTH GUARDS
# =============================================================================


def test_dag_list_patch_add_and_remove():
    raw_docs = {
        "base_a": {
            "schema_version": "genre_pack_v1",
            "id": "base_a",
            "version": "1.0.0",
            "display_name": "Base A",
            "abstract": True,
            "roles": {
                "forbidden_instruments": ["808", "supersaw"],
                "recommended_instruments": ["piano", "bass"],
            },
        },
        "child_a": {
            "schema_version": "genre_pack_v1",
            "id": "child_a",
            "version": "1.0.0",
            "display_name": "Child A",
            "extends": "base_a",
            "roles": {
                "forbidden_instruments": {"$add": ["kazoo"], "$remove": ["supersaw"]},
                "recommended_instruments": {"$add": ["rhodes"]},
            },
        },
    }
    reg = GenrePackRegistry(raw_docs)
    child = reg.resolve("child_a")
    assert child.roles.forbidden_instruments == ["808", "kazoo"]
    assert child.roles.recommended_instruments == ["piano", "bass", "rhodes"]
    assert child.abstract is False


def test_dag_cycle_detection_extends_and_mixins():
    extends_cycle = {
        "pack_a": {"id": "pack_a", "version": "1.0.0", "display_name": "A", "extends": "pack_b"},
        "pack_b": {"id": "pack_b", "version": "1.0.0", "display_name": "B", "extends": "pack_a"},
    }
    with pytest.raises(GenrePackCycleError):
        GenrePackRegistry(extends_cycle)

    mixin_cycle = {
        "mix_a": {"id": "mix_a", "version": "1.0.0", "display_name": "MA", "mixins": ["mix_b"]},
        "mix_b": {"id": "mix_b", "version": "1.0.0", "display_name": "MB", "mixins": ["mix_a"]},
    }
    with pytest.raises(GenrePackCycleError):
        GenrePackRegistry(mixin_cycle)


def test_dag_depth_limit_enforced():
    # Chain of depth 7 (0 -> 1 -> 2 -> 3 -> 4 -> 5 -> 6 -> 7) exceeds MAX_INHERITANCE_DEPTH=6
    docs = {
        "lvl_0": {"id": "lvl_0", "version": "1.0.0", "display_name": "L0", "abstract": True}
    }
    for i in range(1, 8):
        docs[f"lvl_{i}"] = {
            "id": f"lvl_{i}",
            "version": "1.0.0",
            "display_name": f"L{i}",
            "extends": f"lvl_{i - 1}",
        }
    with pytest.raises(GenrePackDepthError):
        GenrePackRegistry(docs)


# =============================================================================
# 5. LOCAL DROP-IN OVERRIDE & BRAND-NEW GENRE DISCOVERY
# =============================================================================


def test_local_dropin_override_and_custom_genre(tmp_path: Path):
    builtin_dir = find_builtin_genre_packs_dir()
    assert builtin_dir is not None

    user_dropin = tmp_path / "user_genre_packs"
    user_dropin.mkdir()

    # 1. Override an existing built-in pack (trap) with custom default_bpm
    override_trap = {
        "schema_version": "genre_pack_v1",
        "id": "trap",
        "version": "1.1.0",
        "display_name": "Studio Custom Trap",
        "extends": "base_hiphop",
        "provenance": {"source": "studio_learned", "status": "promoted", "author": "producer"},
        "rhythm": {
            "bpm_range": [132, 158],
            "default_bpm": 148,
            "swing_range": [0.0, 0.04],
            "default_swing": 0.0,
        },
    }
    (user_dropin / "trap.yaml").write_text(yaml.safe_dump(override_trap), encoding="utf-8")

    # 2. Drop in a brand-new genre extending built-in base_jazz
    bossa = {
        "schema_version": "genre_pack_v1",
        "id": "bossa_nova",
        "version": "1.0.0",
        "display_name": "Bossa Nova",
        "extends": "base_jazz",
        "mixins": ["jazz_extended_voicings"],
        "aliases": ["bossa", "brazilian_jazz"],
        "provenance": {"source": "community", "status": "verified", "author": "community"},
        "rhythm": {
            "bpm_range": [110, 140],
            "default_bpm": 126,
            "feel": "straight",
            "swing_range": [0.0, 0.05],
            "default_swing": 0.02,
        },
    }
    (user_dropin / "bossa_nova.yaml").write_text(yaml.safe_dump(bossa), encoding="utf-8")

    reg = load_genre_pack_registry(
        search_dirs=[builtin_dir],
        include_user_dir=True,
        user_dir=user_dropin,
    )

    trap_custom = reg.resolve("trap")
    assert trap_custom.display_name == "Studio Custom Trap"
    assert trap_custom.rhythm.default_bpm == 148.0
    assert trap_custom.provenance.source == "studio_learned"

    bossa_pack = reg.resolve("brazilian_jazz")
    assert bossa_pack.id == "bossa_nova"
    assert bossa_pack.harmony.voicing.style == "drop2"  # from jazz_extended_voicings mixin
    assert bossa_pack.rhythm.default_bpm == 126.0


# =============================================================================
# 6. 3-TIER PROMPT & RUNTIME COMPILER
# =============================================================================


def test_three_tier_compiler_across_all_concrete_packs():
    packs = list_genre_packs(include_user_dir=False)
    assert len(packs) >= 29

    for pack in packs:
        t0 = compile_tier0_local_brief(pack)
        t1 = compile_tier1_frontier_brief(pack)
        t2 = compile_tier2_runtime_spec(pack)

        # Tier-0: compact (~130-220 tokens -> ~480-950 chars) & lossless key headers
        assert f"[GENRE: {pack.id}" in t0
        assert "METER:" in t0
        assert "SCALE:" in t0
        assert "ScorePlan mode=" in t0
        assert "HARMONY:" in t0
        assert "REQ_INST:" in t0
        assert "HINTS:" in t0
        assert "TARGETS:" in t0
        assert 350 <= len(t0) <= 950, f"Tier-0 brief out of budget for {pack.id}: {len(t0)} chars"

        # Tier-1: rich Frontier brief strictly extends Tier-0
        assert t1.startswith(t0)
        assert "HARMONIC GRAMMAR & SCALES:" in t1
        assert "ROLES (" in t1
        assert "MIX TARGETS:" in t1
        assert len(t1) > len(t0) * 2

        # Tier-2: structured runtime dict for binder / phrase_composer / groove_clock / strategy
        assert isinstance(t2, dict)
        assert t2["id"] == pack.id
        assert "groove_clock_grid" in t2["rhythm"]
        assert "swing_ratio" in t2["rhythm"]
        assert "scale_intervals" in t2["harmony"]
        assert "pattern_hints_by_role" in t2["roles"]
        assert "bass_kick_mode" in t2["roles"]
        assert "hard_invariants" in t2["verifiers"]
        assert "soft_targets" in t2["verifiers"]

        # Dispatcher parity
        assert compile_genre_prompt(pack, tier=0) == t0
        assert compile_genre_prompt(pack, tier=1) == t1
        assert compile_genre_prompt(pack, tier=2) == t2


# =============================================================================
# 7. RSI ADDITIVE SCHEMAS (extra="forbid" + GUARDRAILS)
# =============================================================================


def test_rsi_additive_schemas_valid_and_strict():
    diag = VerifierDiagnosticV1(
        genre_id="tezeta_6_8",
        hard_gate_passed=False,
        composite_reward=0.22,
        hard_gates={"schema_valid": True, "non_degenerate": False},
        metric_scores={"SC": 0.94, "BKAS": 0.0},
        raw_metrics={"SC": 0.94, "BKAS": 0.0},
        faults=[
            DiagnosticFaultV1(
                gate_id="non_degenerate_drums",
                severity="error",
                message="Zero kick/kebero events found in bars 1-4",
                bar_indices=[1, 2, 3, 4],
                track_role="drums",
                metric_name="BKAS",
                measured_value=0.0,
                expected_range=(0.40, 0.80),
                suggested_repair_tool="regenerate_section",
                repair_params={"bars": [1, 2, 3, 4]},
            )
        ],
        repair_hints=["Restore kebero_6_8 pattern in bars 1-4"],
    )
    assert diag.schema_version == DIAGNOSTIC_SCHEMA_VERSION
    assert diag.to_schema_dict()["genre_id"] == "tezeta_6_8"

    fb = ProducerFeedbackV1(
        feedback_id="fb_001",
        session_id="sess_abc",
        timestamp_utc="2026-11-30T12:00:00Z",
        genre_id="amapiano",
        signal_type="manual_edit",
        binary_label=1,
        dwell_seconds=95.0,
        edit_deltas=[
            ProducerEditDeltaV1(
                target_role="bass",
                octave_shift=-1,
                density_ratio=0.8,
                bar_range=(1, 8),
            )
        ],
    )
    assert fb.schema_version == FEEDBACK_SCHEMA_VERSION

    dpo = PreferenceRecordV1(
        record_id="pref_dpo_1",
        objective="dpo",
        prompt="amapiano log drum groove 114 bpm in D dorian",
        genre_id="amapiano",
        source="multi_take",
        chosen_plan={"genre": "amapiano"},
        rejected_plan={"genre": "house"},
        chosen_reward=0.91,
        rejected_reward=0.62,
        reward_margin=0.29,
    )
    assert dpo.schema_version == PREFERENCE_SCHEMA_VERSION

    kto = PreferenceRecordV1(
        record_id="pref_kto_1",
        objective="kto",
        prompt="dark trap 140 bpm F phrygian",
        genre_id="dark_trap",
        source="studio_binary",
        kto_plan={"genre": "dark_trap"},
        kto_label=True,
    )
    assert kto.kto_label is True

    # Missing required DPO/KTO fields must fail
    with pytest.raises(ValidationError):
        PreferenceRecordV1(
            record_id="bad_dpo",
            objective="dpo",
            prompt="test",
            genre_id="trap",
            source="multi_take",
            chosen_plan={"a": 1},
        )
    with pytest.raises(ValidationError):
        PreferenceRecordV1(
            record_id="bad_kto",
            objective="kto",
            prompt="test",
            genre_id="trap",
            source="studio_binary",
            kto_plan={"a": 1},
        )

    # Extra unknown fields forbidden
    with pytest.raises(ValidationError):
        VerifierDiagnosticV1.model_validate(
            {
                "genre_id": "trap",
                "hard_gate_passed": True,
                "composite_reward": 0.9,
                "unexpected_field": 123,
            }
        )

    # RSI Bundle Manifest Gerstgrasser accumulation & zero-leakage invariants
    sha = "a" * 64
    manifest = RsiBundleManifestV1(
        bundle_id="rsi_bundle_001",
        created_utc="2026-11-30T12:00:00Z",
        total_records=1000,
        human_midi_ratio=0.35,
        frontier_distill_ratio=0.45,
        studio_pref_ratio=0.15,
        self_local_synthetic_ratio=0.05,
        max_synthetic_depth=1,
        golden_prompts_sha256=sha,
        golden_leakage_checked=True,
        golden_overlap_count=0,
        genre_counts={"tezeta_6_8": 120, "amapiano": 140},
        genre_entropy_bits=3.8,
    )
    assert manifest.schema_version == RSI_MANIFEST_SCHEMA_VERSION

    # Violating human MIDI >= 0.30 floor must fail
    with pytest.raises(ValidationError):
        RsiBundleManifestV1(
            bundle_id="bad_floor",
            created_utc="2026-11-30T12:00:00Z",
            total_records=1000,
            human_midi_ratio=0.20,
            frontier_distill_ratio=0.50,
            studio_pref_ratio=0.20,
            self_local_synthetic_ratio=0.10,
            golden_prompts_sha256=sha,
        )

    # Violating zero golden overlap must fail
    with pytest.raises(ValidationError):
        RsiBundleManifestV1(
            bundle_id="bad_leak",
            created_utc="2026-11-30T12:00:00Z",
            total_records=1000,
            human_midi_ratio=0.40,
            frontier_distill_ratio=0.40,
            studio_pref_ratio=0.15,
            self_local_synthetic_ratio=0.05,
            golden_prompts_sha256=sha,
            golden_overlap_count=1,
        )


# =============================================================================
# 8. SLICE 8: UNIFIED G-FUNK CONSOLIDATION & DECLARATIVE ARCHETYPES
# =============================================================================


def test_unified_gfunk_consolidation_hides_abstract_west_coast():
    concrete = list_genre_packs(include_abstract=False, include_user_dir=False)
    concrete_ids = [p.id for p in concrete]
    assert "g_funk" in concrete_ids
    assert "west_coast" not in concrete_ids
    assert all(p.display_name != "West Coast Hip-Hop" for p in concrete)

    all_packs = list_genre_packs(include_abstract=True, include_user_dir=False)
    wc_matches = [p for p in all_packs if p.id == "west_coast"]
    assert len(wc_matches) == 1
    assert wc_matches[0].abstract is True

    gfunk = resolve_genre_pack("g_funk", include_user_dir=False, strict=True)
    assert gfunk is not None
    assert gfunk.id == "g_funk"
    assert gfunk.display_name == "G-Funk"
    assert gfunk.extends == "west_coast"

    for alias in (
        "west_coast",
        "westcoast",
        "west_coast_hip_hop",
        "la_hip_hop",
        "california_hip_hop",
        "gfunk",
        "g-funk",
        "g funk",
        "gangsta_funk",
        "90s_g_funk",
        "dr_dre",
        "snoop",
    ):
        resolved = resolve_genre_pack(alias, include_user_dir=False, strict=True)
        assert resolved is not None and resolved.id == "g_funk", (
            f"Expected {alias!r} to resolve to 'g_funk', got {resolved.id if resolved else None!r}"
        )


def test_gfunk_four_archetypes_load_validate_and_are_distinct():
    archetypes = list_genre_archetypes("g_funk", include_user_dir=False)
    assert len(archetypes) == 4

    # Alias lookup works identically
    assert [a.id for a in list_genre_archetypes("west_coast", include_user_dir=False)] == [
        a.id for a in archetypes
    ]
    assert [a.id for a in list_genre_archetypes("g-funk", include_user_dir=False)] == [
        a.id for a in archetypes
    ]

    expected_ids = [
        "chronic_moog_whine",
        "pfunk_talkbox_bounce",
        "smooth_whistle_cruiser",
        "dogg_pound_pocket",
    ]
    assert [a.id for a in archetypes] == expected_ids

    # All 4 have distinct tempos, primary keys, motif families, and lead pattern hints
    assert len({a.default_bpm for a in archetypes}) == 4
    assert len({a.preferred_keys[0] for a in archetypes}) == 4
    assert len({a.melody_motif_family for a in archetypes}) == 4
    assert len({a.pattern_hints["lead"] for a in archetypes}) == 4

    for arch in archetypes:
        assert isinstance(arch, GenreArchetypeV1)
        assert arch.schema_version == GENRE_ARCHETYPE_SCHEMA_VERSION
        assert arch.genre_id == "g_funk"
        assert arch.primary_scale == "dorian"
        assert validate_genre_archetype(arch.to_schema_dict()) == arch
        assert 86.0 <= arch.default_bpm <= 98.0
        assert 0.08 <= arch.default_swing <= 0.16
        assert arch.max_lead_tracks == 1
        assert "lead" in arch.section_activation
        assert "intro" not in arch.section_activation["lead"]
        assert "outro" not in arch.section_activation["lead"]
        assert "solo" in arch.section_activation["lead"]
        assert {"drums", "bass", "keys", "lead"}.issubset(arch.role_instruments.keys())
        assert {"drums", "bass", "keys", "lead"}.issubset(arch.pattern_hints.keys())
        assert arch.drum_accents
        assert "swing_pct" in arch.drum_accents
        assert "mpc_swing_pct" not in arch.drum_accents
        assert "mpc" not in arch.description.lower()
        assert arch.prompt_keywords

    # Zero "MPC" wording in G-Funk YAML files
    for rel in (
        "configs/genre_packs/archetypes/g_funk.yaml",
        "configs/genre_packs/genres/g_funk.yaml",
        "configs/genre_packs/genres/west_coast.yaml",
    ):
        raw_yaml = (REPO_ROOT / rel).read_text(encoding="utf-8")
        assert "mpc" not in raw_yaml.lower(), f"Found unexpected 'MPC' wording in {rel}"

    # Strict Pydantic v2 validation: extra fields & out-of-range defaults rejected
    with pytest.raises(ValidationError):
        GenreArchetypeV1.model_validate(
            {
                "id": "bad_extra",
                "name": "Bad Extra",
                "genre_id": "g_funk",
                "unexpected_key": True,
            }
        )
    with pytest.raises(ValidationError):
        GenreArchetypeV1.model_validate(
            {
                "id": "bad_bpm",
                "name": "Bad BPM",
                "genre_id": "g_funk",
                "bpm_range": [88, 96],
                "default_bpm": 120,
            }
        )
    with pytest.raises(ValidationError):
        GenreArchetypeV1.model_validate(
            {
                "id": "bad_key",
                "name": "Bad Key",
                "genre_id": "g_funk",
                "preferred_keys": ["H#"],
            }
        )


def test_select_genre_archetype_keywords_rotation_and_dropin(tmp_path: Path):
    # 1. Explicit prompt keywords override default order & seed
    keyword_cases = {
        "laid back g-funk with expressive talkbox lead": "pfunk_talkbox_bounce",
        "smooth sine whistle cruiser beat": "smooth_whistle_cruiser",
        "parliament clavinet skank groove": "pfunk_talkbox_bounce",
        "90s chronic moog whine lead": "chronic_moog_whine",
        "dogg pound chorus with punchy brass stabs": "dogg_pound_pocket",
    }
    for prompt_text, expected_id in keyword_cases.items():
        chosen = select_genre_archetype("g_funk", seed=0, prompt=prompt_text, include_user_dir=False)
        assert chosen is not None and chosen.id == expected_id, (
            f"Prompt {prompt_text!r} selected {chosen.id if chosen else None!r}, expected {expected_id!r}"
        )

    # 2. Sequential seeds hit all 4 archetypes deterministically
    by_seed = [
        select_genre_archetype("g_funk", seed=s, include_user_dir=False)
        for s in range(4)
    ]
    assert all(a is not None for a in by_seed)
    assert len({a.id for a in by_seed if a is not None}) == 4
    assert select_genre_archetype("g_funk", seed=2, include_user_dir=False) == by_seed[2]

    # 3. Consecutive avoid_ids rotation covers all 4 with zero repeats & wrap avoids last
    seen: list[str] = []
    for _ in range(4):
        picked = select_genre_archetype(
            "g_funk",
            seed=42,
            avoid_ids=seen,
            include_user_dir=False,
        )
        assert picked is not None
        assert picked.id not in seen
        seen.append(picked.id)
    assert len(set(seen)) == 4

    wrapped = select_genre_archetype(
        "g_funk",
        seed=42,
        avoid_ids=seen,
        include_user_dir=False,
    )
    assert wrapped is not None
    assert wrapped.id != seen[-1]

    # 4. Genre without archetypes returns None cleanly
    assert list_genre_archetypes("unknown_genre_xyz", include_user_dir=False) == []
    assert select_genre_archetype("unknown_genre_xyz", include_user_dir=False) is None

    # 5. User drop-in ~/.apollo/genre_packs/archetypes/*.yaml overrides & extends
    builtin_dir = find_builtin_genre_packs_dir()
    assert builtin_dir is not None
    user_dropin = tmp_path / "user_genre_packs"
    arch_dir = user_dropin / "archetypes"
    arch_dir.mkdir(parents=True)
    custom_arch_doc = {
        "schema_version": "genre_archetype_v1",
        "genre_id": "g_funk",
        "archetypes": [
            {
                "id": "custom_lowrider_organ",
                "name": "Custom Lowrider Organ",
                "genre_id": "g_funk",
                "bpm_range": [86, 94],
                "default_bpm": 90,
                "swing_range": [0.16, 0.20],
                "default_swing": 0.18,
                "preferred_keys": ["Eb", "Ab"],
                "primary_scale": "dorian",
                "role_instruments": {
                    "drums": "g_funk_kit",
                    "bass": "moog_bass",
                    "keys": "hammond_organ",
                    "lead": "whine_lead",
                },
                "pattern_hints": {
                    "drums": "boom_clap_pocket",
                    "bass": "bouncy_moog_funk_bass",
                    "keys": "gospel_funk_organ",
                    "lead": "portamento_whine_lead",
                },
                "drum_accents": {"cowbell_808": True, "rimshot": True},
                "melody_motif_family": "portamento_whine",
                "prompt_keywords": ["lowrider", "hammond"],
            }
        ],
    }
    (arch_dir / "custom_gfunk.yaml").write_text(yaml.safe_dump(custom_arch_doc), encoding="utf-8")

    merged_archs = list_genre_archetypes(
        "g_funk",
        search_dirs=[builtin_dir],
        include_user_dir=True,
        user_dir=user_dropin,
    )
    assert len(merged_archs) == 5
    picked_custom = select_genre_archetype(
        "g_funk",
        prompt="slow lowrider hammond vibe",
        search_dirs=[builtin_dir],
        include_user_dir=True,
        user_dir=user_dropin,
    )
    assert picked_custom is not None and picked_custom.id == "custom_lowrider_organ"


def test_compile_tier2_runtime_spec_merges_archetype_cleanly():
    gfunk = resolve_genre_pack("g_funk", include_user_dir=False, strict=True)
    assert gfunk is not None

    base_spec = compile_tier2_runtime_spec(gfunk)
    assert base_spec["archetype"] is None
    assert base_spec["rhythm"]["drum_accents"] == {}
    assert base_spec["roles"]["melody_motif_family"] is None

    talkbox = select_genre_archetype(
        "g_funk",
        prompt="clavinet talkbox bounce",
        include_user_dir=False,
    )
    assert talkbox is not None and talkbox.id == "pfunk_talkbox_bounce"

    spec = compile_tier2_runtime_spec(gfunk, archetype=talkbox)
    assert spec["archetype"]["id"] == "pfunk_talkbox_bounce"
    assert spec["archetype"]["name"] == "P-Funk Synth Bounce"
    assert spec["rhythm"]["default_bpm"] == 96.0
    assert spec["rhythm"]["bpm_range"] == [92.0, 98.0]
    assert spec["rhythm"]["default_swing"] == 0.10
    assert spec["rhythm"]["swing_ratio"] == pytest.approx(0.55)
    assert spec["rhythm"]["drum_accents"]["clap_layer"] is True
    assert spec["rhythm"]["drum_accents"]["hihat_16th_velocity"] == "sculpted"
    assert spec["rhythm"]["drum_accents"]["swing_pct"] == 55
    assert spec["harmony"]["preferred_keys"] == ["C", "F"]
    assert spec["harmony"]["section_cycles"]["verse"] == talkbox.section_cycles["verse"]
    assert spec["roles"]["default_instruments_by_role"]["keys"] == "clavinet"
    assert spec["roles"]["default_instruments_by_role"]["lead"] == "moog_lead"
    assert spec["roles"]["default_instruments_by_role"]["guitar"] == "wah_guitar"
    assert spec["roles"]["role_specs"]["keys"]["default_instrument"] == "clavinet"
    assert spec["roles"]["pattern_hints_by_role"]["bass"][0] == "rubbery_octave_bass"
    assert spec["roles"]["pattern_hints_by_role"]["lead"][0] == "pfunk_synth_lead"
    assert spec["roles"]["melody_motif_family"] == "pfunk_synth_lead"

    # Tier-0 & Tier-1 compilers also accept archetype cleanly
    t0 = compile_tier0_local_brief(gfunk, archetype=talkbox)
    t1 = compile_tier1_frontier_brief(gfunk, archetype=talkbox)
    assert "ARCHETYPE: pfunk_talkbox_bounce" in t0
    assert 350 <= len(t0) <= 950
    assert t1.startswith(t0)
    assert "ACTIVE ARCHETYPE:" in t1
    assert compile_genre_prompt(gfunk, tier=2, archetype=talkbox) == spec
