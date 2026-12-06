"""
Slice 11 — ``custom_motifs_v1`` Pure-Python Schema, Smart MIR Guardrails
(``motif_verifier.py``), ContextVar Sidecar, and Section-Aware Motif Realization
in ``score_plan_binder.py``.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
from typing import Any, Dict, List, Tuple

import pytest
from mido import MidiTrack
from pydantic import ValidationError

from apollo_colab_kit.schemas import (
    CUSTOM_MOTIFS_SCHEMA_VERSION,
    MOTIF_ARTICULATIONS,
    MOTIF_ROLES,
    MOTIF_SOURCES,
    CustomMotifsV1,
    MotifEventV1,
    TrackMotifV1,
    export_custom_motifs_json_schema,
    validate_custom_motifs,
)
from apollo_colab_kit.verifiers import (
    MIN_MELODIC_REST_RATIO,
    ROLE_PITCH_RANGES,
    resolve_motif_event_pitch,
    verify_and_repair_motifs,
)
from multimodal_gen.prompt_parser import PromptParser
from multimodal_gen.score_plan_binder import (
    build_arrangement_from_plan,
    generate_score_plan_midi,
    get_active_custom_motifs,
    set_active_custom_motifs,
    use_custom_motifs,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
SCHEMA_JSON_PATH = REPO_ROOT / "docs" / "muse-specs" / "schemas" / "custom_motifs.v1.schema.json"


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _sample_score_plan() -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "West Coast g-funk groove in C minor with whining synth lead and bouncy bass",
        "genre": "g_funk",
        "bpm": 96.0,
        "key": "C",
        "mode": "minor",
        "time_signature": [4, 4],
        "seed": 1102026,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.45},
            {"name": "Verse 1", "type": "verse", "bars": 4, "energy": 0.65},
            {"name": "Chorus 1", "type": "chorus", "bars": 4, "energy": 0.85},
            {"name": "Solo", "type": "bridge", "bars": 4, "energy": 0.88},
            {"name": "Final Chorus", "type": "chorus", "bars": 4, "energy": 0.95},
            {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.40},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Cm7"},
            {"bar": 2, "chord": "Fm7"},
            {"bar": 3, "chord": "Abmaj7"},
            {"bar": 4, "chord": "G7"},
            {"bar": 5, "chord": "Cm7"},
            {"bar": 6, "chord": "Fm7"},
            {"bar": 7, "chord": "Abmaj7"},
            {"bar": 8, "chord": "G7"},
            {"bar": 9, "chord": "Cm7"},
            {"bar": 10, "chord": "Fm7"},
            {"bar": 11, "chord": "Abmaj7"},
            {"bar": 12, "chord": "G7"},
            {"bar": 13, "chord": "Cm7"},
            {"bar": 14, "chord": "Fm7"},
            {"bar": 15, "chord": "Abmaj7"},
            {"bar": 16, "chord": "G7"},
            {"bar": 17, "chord": "Cm7"},
            {"bar": 18, "chord": "Fm7"},
            {"bar": 19, "chord": "Abmaj7"},
            {"bar": 20, "chord": "G7"},
            {"bar": 21, "chord": "Cm7"},
            {"bar": 22, "chord": "Fm7"},
            {"bar": 23, "chord": "Abmaj7"},
            {"bar": 24, "chord": "Cm7"},
        ],
        "tracks": [
            {"role": "drums", "instrument": "drums", "density": 0.72},
            {"role": "bass", "instrument": "moog_bass", "octave": 2, "density": 0.70},
            {"role": "keys", "instrument": "rhodes", "octave": 4, "density": 0.60},
            {"role": "lead", "instrument": "whine_lead", "octave": 4, "density": 0.75},
        ],
    }


def _sample_custom_motifs_payload() -> Dict[str, Any]:
    return {
        "schema_version": "custom_motifs_v1",
        "plan_hash": "b" * 64,
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "source": "ai",
                "rationale": "Syncopated West Coast glide hook with breathing tail",
                "events": [
                    {"beat": 0.0, "duration": 0.75, "midi_note": 72, "velocity": 96, "articulation": "accent"},
                    {"beat": 1.0, "duration": 0.75, "midi_note": 75, "velocity": 88, "articulation": "glide"},
                    {"beat": 2.5, "duration": 0.5, "midi_note": 74, "velocity": 84, "articulation": "staccato"},
                    {"beat": 4.0, "duration": 1.0, "midi_note": 70, "velocity": 92, "articulation": "legato"},
                    {"beat": 5.5, "duration": 0.5, "midi_note": 72, "velocity": 86, "articulation": "normal"},
                    {"beat": 6.25, "duration": 0.5, "midi_note": 75, "velocity": 90, "articulation": "glide"},
                ],
            },
            {
                "role": "bass",
                "bars": 2,
                "source": "ai",
                "rationale": "Bouncy Moog bass ostinato following chord roots",
                "events": [
                    {"beat": 0.0, "duration": 0.75, "scale_degree": 0, "velocity": 100, "articulation": "accent"},
                    {"beat": 1.5, "duration": 0.5, "scale_degree": 4, "velocity": 88, "articulation": "staccato"},
                    {"beat": 2.5, "duration": 0.75, "scale_degree": 2, "velocity": 90, "articulation": "normal"},
                    {"beat": 4.0, "duration": 1.0, "scale_degree": 0, "velocity": 98, "articulation": "legato"},
                    {"beat": 6.0, "duration": 0.5, "scale_degree": 6, "velocity": 86, "articulation": "glide"},
                ],
            },
        ],
    }


def _extract_track_notes(track: MidiTrack, tpb: int) -> List[Tuple[float, float, int, int]]:
    """Return list of ``(start_beat, dur_beats, pitch, velocity)`` from a MidiTrack."""
    abs_tick = 0
    active: Dict[int, Tuple[int, int]] = {}
    notes: List[Tuple[float, float, int, int]] = []
    for msg in track:
        abs_tick += int(getattr(msg, "time", 0))
        if getattr(msg, "is_meta", False):
            continue
        mtype = getattr(msg, "type", "")
        if mtype == "note_on" and int(getattr(msg, "velocity", 0)) > 0:
            pitch = int(getattr(msg, "note", 0))
            vel = int(getattr(msg, "velocity", 0))
            prev = active.pop(pitch, None)
            if prev is not None:
                notes.append((prev[0] / float(tpb), max(1, abs_tick - prev[0]) / float(tpb), pitch, prev[1]))
            active[pitch] = (abs_tick, vel)
        elif mtype == "note_off" or (mtype == "note_on" and int(getattr(msg, "velocity", 0)) == 0):
            pitch = int(getattr(msg, "note", 0))
            prev = active.pop(pitch, None)
            if prev is not None:
                notes.append((prev[0] / float(tpb), max(1, abs_tick - prev[0]) / float(tpb), pitch, prev[1]))
    notes.sort(key=lambda x: (x[0], x[2]))
    return notes


def _find_track(mid: Any, prefix: str) -> MidiTrack:
    for tr in mid.tracks:
        if (tr.name or "").lower().startswith(prefix.lower()):
            return tr
    raise AssertionError(f"Track starting with {prefix!r} not found in {[t.name for t in mid.tracks]}")


# ---------------------------------------------------------------------------
# 1. CustomMotifsV1 Schema Validation, Bool Rejection, Determinism & Draft-07
# ---------------------------------------------------------------------------


def test_custom_motifs_v1_valid_midi_note_and_scale_degree() -> None:
    assert CUSTOM_MOTIFS_SCHEMA_VERSION == "custom_motifs_v1"
    assert MOTIF_ROLES == ("lead", "bass", "keys", "pad", "drums")
    assert MOTIF_SOURCES == ("ai", "user", "fallback")
    assert MOTIF_ARTICULATIONS == ("normal", "legato", "glide", "staccato", "accent")

    ev_midi = MotifEventV1(beat=0.0, duration=1.0, midi_note=72)
    assert ev_midi.velocity == 88
    assert ev_midi.octave_offset == 0
    assert ev_midi.articulation == "normal"
    assert ev_midi.scale_degree is None

    ev_deg = MotifEventV1(beat=1.5, duration=0.5, scale_degree=-7, octave_offset=1, articulation="glide")
    assert ev_deg.midi_note is None
    assert ev_deg.scale_degree == -7
    assert ev_deg.octave_offset == 1
    assert ev_deg.articulation == "glide"

    ev_both = MotifEventV1(beat=2.0, duration=0.5, midi_note=60, scale_degree=0, velocity=100)
    assert ev_both.midi_note == 60
    assert ev_both.scale_degree == 0

    model = validate_custom_motifs(_sample_custom_motifs_payload())
    assert isinstance(model, CustomMotifsV1)
    assert model.schema_version == "custom_motifs_v1"
    assert len(model.motifs) == 2
    assert validate_custom_motifs(model) is model


def test_custom_motifs_v1_requires_midi_note_or_scale_degree() -> None:
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, velocity=90)


def test_custom_motifs_v1_rejects_bool_on_all_numeric_fields() -> None:
    for bad_bool in (True, False):
        with pytest.raises(ValidationError):
            MotifEventV1(beat=bad_bool, duration=1.0, midi_note=60)  # type: ignore[arg-type]
        with pytest.raises(ValidationError):
            MotifEventV1(beat=0.0, duration=bad_bool, midi_note=60)  # type: ignore[arg-type]
        with pytest.raises(ValidationError):
            MotifEventV1(beat=0.0, duration=1.0, velocity=bad_bool, midi_note=60)  # type: ignore[arg-type]
        with pytest.raises(ValidationError):
            MotifEventV1(beat=0.0, duration=1.0, midi_note=bad_bool)  # type: ignore[arg-type]
        with pytest.raises(ValidationError):
            MotifEventV1(beat=0.0, duration=1.0, scale_degree=bad_bool)  # type: ignore[arg-type]
        with pytest.raises(ValidationError):
            MotifEventV1(beat=0.0, duration=1.0, midi_note=60, octave_offset=bad_bool)  # type: ignore[arg-type]
        with pytest.raises(ValidationError):
            TrackMotifV1(role="lead", bars=bad_bool, events=[])  # type: ignore[arg-type]


def test_custom_motifs_v1_bounds_and_strict_extra_forbid() -> None:
    # Out-of-bounds duration, velocity, midi_note, scale_degree, octave_offset, bars, events count, rationale
    with pytest.raises(ValidationError):
        MotifEventV1(beat=-0.1, duration=1.0, midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=0.0, midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=16.5, midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=float("nan"), midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=float("inf"), duration=1.0, midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, velocity=0, midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, velocity=128, midi_note=60)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, midi_note=128)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, scale_degree=-15)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, scale_degree=22)
    with pytest.raises(ValidationError):
        MotifEventV1(beat=0.0, duration=1.0, midi_note=60, octave_offset=3)
    with pytest.raises(ValidationError):
        TrackMotifV1(role="lead", bars=9, events=[])
    with pytest.raises(ValidationError):
        TrackMotifV1(
            role="lead",
            bars=2,
            events=[MotifEventV1(beat=0.0, duration=0.25, midi_note=60) for _ in range(65)],
        )
    with pytest.raises(ValidationError):
        TrackMotifV1(role="lead", bars=2, events=[], rationale="a" * 121)
    with pytest.raises(ValidationError):
        CustomMotifsV1.model_validate(
            {"schema_version": "custom_motifs_v1", "motifs": [], "extra_key": 1}
        )


def test_custom_motifs_v1_deterministic_canonical_json_and_hash() -> None:
    p1 = {
        "schema_version": "custom_motifs_v1",
        "plan_hash": "deadbeef",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "source": "ai",
                "rationale": "Signature hook",
                "events": [
                    {"beat": -0.0, "duration": 0.5, "midi_note": 72, "velocity": 88, "articulation": "glide"}
                ],
            }
        ],
    }
    p2 = {
        "motifs": [
            {
                "events": [
                    {"articulation": "glide", "velocity": 88, "midi_note": 72, "duration": 0.5, "beat": 0.0}
                ],
                "rationale": "Signature hook",
                "source": "ai",
                "bars": 2,
                "role": "lead",
            }
        ],
        "plan_hash": "deadbeef",
        "schema_version": "custom_motifs_v1",
    }

    m1 = validate_custom_motifs(p1)
    m2 = validate_custom_motifs(p2)
    assert m1.canonical_json() == m2.canonical_json()
    assert m1.canonical_hash() == m2.canonical_hash()
    assert len(m1.canonical_hash()) == 64
    assert m1.canonical_hash() == hashlib.sha256(m1.canonical_json().encode("utf-8")).hexdigest()


def test_custom_motifs_draft07_json_schema_alignment() -> None:
    assert SCHEMA_JSON_PATH.is_file(), f"Missing schema file: {SCHEMA_JSON_PATH}"
    schema = json.loads(SCHEMA_JSON_PATH.read_text(encoding="utf-8"))

    assert schema["$schema"] == "http://json-schema.org/draft-07/schema#"
    assert schema["additionalProperties"] is False
    assert schema["properties"]["schema_version"]["const"] == CUSTOM_MOTIFS_SCHEMA_VERSION
    assert set(schema["required"]) == {"schema_version", "motifs"}

    ev_def = schema["definitions"]["MotifEventV1"]
    assert ev_def["additionalProperties"] is False
    assert ev_def["properties"]["duration"]["exclusiveMinimum"] == 0.0
    assert ev_def["properties"]["duration"]["maximum"] == 16.0
    assert ev_def["properties"]["articulation"]["enum"] == list(MOTIF_ARTICULATIONS)

    tm_def = schema["definitions"]["TrackMotifV1"]
    assert tm_def["additionalProperties"] is False
    assert tm_def["properties"]["role"]["enum"] == list(MOTIF_ROLES)
    assert tm_def["properties"]["bars"]["minimum"] == 1
    assert tm_def["properties"]["bars"]["maximum"] == 8
    assert tm_def["properties"]["events"]["maxItems"] == 64
    assert tm_def["properties"]["rationale"]["maxLength"] == 120

    pyd_schema = export_custom_motifs_json_schema()
    assert pyd_schema["additionalProperties"] is False
    assert "motifs" in pyd_schema["properties"]

    try:
        import jsonschema  # type: ignore[import-untyped]
    except ImportError:
        return

    validator = jsonschema.Draft7Validator(schema)
    model = validate_custom_motifs(_sample_custom_motifs_payload())
    assert list(validator.iter_errors(model.to_schema_dict())) == []

    # Missing both midi_note and scale_degree must fail Draft-07 anyOf
    bad_no_pitch = {
        "schema_version": "custom_motifs_v1",
        "motifs": [{"role": "lead", "events": [{"beat": 0.0, "duration": 0.5}]}],
    }
    assert list(validator.iter_errors(bad_no_pitch)) != []


# ---------------------------------------------------------------------------
# 2. Smart MIR Guardrails (motif_verifier.py)
# ---------------------------------------------------------------------------


def test_motif_verifier_preserves_short_offbeat_blues_passing_tone() -> None:
    payload = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "events": [
                    {"beat": 0.0, "duration": 1.0, "midi_note": 72},  # C5 (chord tone)
                    {"beat": 1.5, "duration": 0.5, "midi_note": 66},  # F#4 (b5 blues passing tone on off-beat!)
                    {"beat": 2.0, "duration": 1.0, "midi_note": 67},  # G4 (chord tone)
                    {"beat": 4.5, "duration": 0.25, "midi_note": 73}, # Db5 (chromatic off-beat approach!)
                    {"beat": 5.0, "duration": 1.0, "midi_note": 72},  # C5
                ],
            }
        ],
    }

    repaired, report = verify_and_repair_motifs(
        payload,
        key="C",
        mode="minor",
        chord_symbols=["Cm7", "Cm7"],
        genre="g_funk",
    )

    assert report["accepted_roles"] == ["lead"]
    assert report["fallback_roles"] == []
    assert report["repaired_events_count"] == 0
    assert report["preserved_passing_tones_count"] == 2
    pitches = [ev.midi_note for ev in repaired.motifs[0].events]
    assert pitches == [72, 66, 67, 73, 72]


def test_motif_verifier_folds_out_of_range_shrieks_and_mud() -> None:
    payload = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "events": [
                    {"beat": 0.0, "duration": 1.0, "midi_note": 108},  # C8 shriek -> fold to 84
                    {"beat": 2.0, "duration": 1.0, "midi_note": 75},   # Eb5 valid
                ],
            },
            {
                "role": "bass",
                "bars": 2,
                "events": [
                    {"beat": 0.0, "duration": 1.0, "midi_note": 12},   # C0 sub-mud -> fold to 36
                    {"beat": 2.0, "duration": 1.0, "midi_note": 79},   # G5 way too high -> fold to 55
                ],
            },
        ],
    }

    repaired, report = verify_and_repair_motifs(
        payload,
        key="C",
        mode="minor",
        chord_symbols=["Cm7", "Cm7"],
    )

    assert set(report["accepted_roles"]) == {"lead", "bass"}
    assert report["repaired_events_count"] >= 3

    lead_low, lead_high = ROLE_PITCH_RANGES["lead"]
    lead_pitches = [resolve_motif_event_pitch(e, role="lead", key="C", mode="minor") for e in repaired.motifs[0].events]
    assert lead_pitches[0] == 84
    assert all(lead_low <= p <= lead_high for p in lead_pitches)

    bass_low, bass_high = ROLE_PITCH_RANGES["bass"]
    bass_pitches = [resolve_motif_event_pitch(e, role="bass", key="C", mode="minor") for e in repaired.motifs[1].events]
    assert all(bass_low <= p <= bass_high for p in bass_pitches)
    assert bass_pitches == [36, 55]


def test_motif_verifier_repairs_sustained_downbeat_tritone_and_minor_second_clashes() -> None:
    payload = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "events": [
                    {"beat": 0.0, "duration": 1.0, "midi_note": 66},  # F#4 sustained tritone over Cm7 -> nudge to G4 (67)
                    {"beat": 2.0, "duration": 1.0, "midi_note": 73},  # Db5 sustained minor-2nd over Cm7 -> nudge to C5 (72)
                    {"beat": 4.0, "duration": 1.0, "midi_note": 72},  # C5 clean chord tone
                ],
            }
        ],
    }

    repaired, report = verify_and_repair_motifs(
        payload,
        key="C",
        mode="minor",
        chord_symbols=["Cm7", "Cm7"],
    )

    assert report["accepted_roles"] == ["lead"]
    assert report["repaired_events_count"] >= 2
    pitches = [e.midi_note for e in repaired.motifs[0].events]
    # Cm7 chord pitch classes: C(0), Eb(3), G(7), Bb(10)
    assert pitches[0] == 67
    assert pitches[1] == 72
    assert pitches[2] == 72


def test_motif_verifier_enforces_breathing_rest_ratio_on_lead_and_pad() -> None:
    # Wall-to-wall 8 beats of contiguous 1-beat notes -> 0% rest ratio!
    wall_to_wall_events = [
        {"beat": float(i), "duration": 1.0, "midi_note": 72 if i % 2 == 0 else 75, "velocity": 80 + i}
        for i in range(8)
    ]
    payload = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {"role": "lead", "bars": 2, "events": wall_to_wall_events},
            {
                "role": "pad",
                "bars": 2,
                "events": [
                    {"beat": 0.0, "duration": 4.0, "midi_note": 60, "velocity": 76},
                    {"beat": 4.0, "duration": 4.0, "midi_note": 63, "velocity": 76},
                ],
            },
        ],
    }

    repaired, report = verify_and_repair_motifs(
        payload,
        key="C",
        mode="minor",
        chord_symbols=["Cm7", "Cm7"],
    )

    assert set(report["accepted_roles"]) == {"lead", "pad"}
    assert report["repaired_events_count"] >= 2
    assert report["rest_ratios"]["lead"] >= MIN_MELODIC_REST_RATIO
    assert report["rest_ratios"]["pad"] >= MIN_MELODIC_REST_RATIO
    assert len(repaired.motifs) == 2


def test_motif_verifier_empty_role_falls_back_cleanly() -> None:
    payload = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {"role": "lead", "bars": 2, "events": []},
            {
                "role": "bass",
                "bars": 2,
                "events": [{"beat": 0.0, "duration": 1.0, "scale_degree": 0}],
            },
        ],
    }

    repaired, report = verify_and_repair_motifs(payload, key="C", mode="minor")
    assert report["accepted_roles"] == ["bass"]
    assert report["fallback_roles"] == ["lead"]
    assert [m.role for m in repaired.motifs] == ["bass"]


# ---------------------------------------------------------------------------
# 3. ContextVar Sidecar & Section-Aware Motif Realization in score_plan_binder
# ---------------------------------------------------------------------------


def test_contextvar_use_custom_motifs_scopes_and_resets_cleanly() -> None:
    assert get_active_custom_motifs() is None
    payload = _sample_custom_motifs_payload()

    with use_custom_motifs(payload) as active:
        assert active is not None
        assert get_active_custom_motifs() == active
        assert active["schema_version"] == "custom_motifs_v1"

    assert get_active_custom_motifs() is None

    # Exception safety: ContextVar always resets cleanly
    with pytest.raises(RuntimeError):
        with use_custom_motifs(payload):
            assert get_active_custom_motifs() is not None
            raise RuntimeError("boom")
    assert get_active_custom_motifs() is None

    # Direct set/reset helper
    tok = set_active_custom_motifs(payload)
    try:
        assert get_active_custom_motifs() is not None
    finally:
        set_active_custom_motifs(None)
    assert tok is not None
    assert get_active_custom_motifs() is None


def test_section_aware_motif_realization_and_backward_compatibility() -> None:
    plan = _sample_score_plan()
    parser = PromptParser()
    parsed_base = parser.parse(plan["prompt"])
    parsed_motif = parser.parse(plan["prompt"])
    parsed_ctx = parser.parse(plan["prompt"])

    arr_base = build_arrangement_from_plan(plan, parsed_base)
    arr_motif = build_arrangement_from_plan(plan, parsed_motif)
    arr_ctx = build_arrangement_from_plan(plan, parsed_ctx)

    # 1) Baseline without custom_motifs stays 100% deterministic and unchanged
    mid_base = generate_score_plan_midi(arr_base, parsed_base)
    mid_base_again = generate_score_plan_midi(build_arrangement_from_plan(plan, parser.parse(plan["prompt"])), parser.parse(plan["prompt"]))
    assert _extract_track_notes(_find_track(mid_base, "Lead:"), mid_base.ticks_per_beat) == _extract_track_notes(
        _find_track(mid_base_again, "Lead:"), mid_base_again.ticks_per_beat
    )

    # 2) Direct custom_motifs parameter vs ContextVar sidecar produce identical realized motifs
    motifs_payload = _sample_custom_motifs_payload()
    mid_direct = generate_score_plan_midi(arr_motif, parsed_motif, custom_motifs=motifs_payload)
    with use_custom_motifs(motifs_payload):
        mid_via_ctx = generate_score_plan_midi(arr_ctx, parsed_ctx)

    lead_base = _extract_track_notes(_find_track(mid_base, "Lead:"), mid_base.ticks_per_beat)
    lead_direct = _extract_track_notes(_find_track(mid_direct, "Lead:"), mid_direct.ticks_per_beat)
    lead_ctx = _extract_track_notes(_find_track(mid_via_ctx, "Lead:"), mid_via_ctx.ticks_per_beat)

    # ContextVar path == Direct parameter path
    assert lead_direct == lead_ctx
    assert len(lead_direct) > 0

    # AI motif generates genuinely distinct pitch/rhythm sequence from deterministic templates!
    assert [(round(s, 2), p) for s, _, p, _ in lead_direct] != [(round(s, 2), p) for s, _, p, _ in lead_base]

    # Drums were NOT customized -> remain identical to genre-authentic drum groove engine!
    drums_base = _extract_track_notes(_find_track(mid_base, "Drums:"), mid_base.ticks_per_beat)
    drums_motif = _extract_track_notes(_find_track(mid_direct, "Drums:"), mid_direct.ticks_per_beat)
    assert drums_motif == drums_base

    # Section beat boundaries (each section is 4 bars = 16 beats):
    # Intro: [0, 16), Verse 1: [16, 32), Chorus 1: [32, 48), Solo: [48, 64), Final Chorus: [64, 80), Outro: [80, 96)
    intro_notes = [n for n in lead_direct if 0.0 <= n[0] < 16.0]
    verse_notes = [n for n in lead_direct if 16.0 <= n[0] < 32.0]
    chorus_notes = [n for n in lead_direct if 32.0 <= n[0] < 48.0]
    solo_notes = [n for n in lead_direct if 48.0 <= n[0] < 64.0]
    final_chorus_notes = [n for n in lead_direct if 64.0 <= n[0] < 80.0]
    outro_notes = [n for n in lead_direct if 80.0 <= n[0] < 96.0]

    assert len(chorus_notes) > 0
    assert len(verse_notes) > 0
    assert len(solo_notes) > 0
    assert len(intro_notes) > 0
    assert len(outro_notes) > 0

    # Verse breathes with strictly lower note density than Chorus
    assert len(verse_notes) < len(chorus_notes)
    # Intro & Outro provide sparse foreshadowing / resolution
    assert len(intro_notes) < len(chorus_notes)
    assert len(outro_notes) < len(chorus_notes)

    # Solo lifts register cleanly above Chorus while staying inside canonical lead bounds [60..86]
    chorus_mean_pitch = sum(n[2] for n in chorus_notes) / float(len(chorus_notes))
    solo_mean_pitch = sum(n[2] for n in solo_notes) / float(len(solo_notes))
    assert solo_mean_pitch > chorus_mean_pitch + 2.5
    assert all(60 <= n[2] <= 86 for n in solo_notes)

    # Final Chorus lifts energy/velocity (and/or safe octave) cleanly over Chorus 1
    chorus_mean_vel = sum(n[3] for n in chorus_notes) / float(len(chorus_notes))
    final_mean_vel = sum(n[3] for n in final_chorus_notes) / float(len(final_chorus_notes))
    assert final_mean_vel >= chorus_mean_vel

    # Glide articulation emits CC65=127, CC5=44, AND smooth non-zero pitchwheel approach!
    lead_track = _find_track(mid_direct, "Lead:")
    cc_msgs = [m for m in lead_track if not getattr(m, "is_meta", False) and m.type == "control_change"]
    pw_msgs = [m for m in lead_track if not getattr(m, "is_meta", False) and m.type == "pitchwheel"]

    assert any(m.control == 65 and m.value == 127 for m in cc_msgs), "Missing Portamento On CC65=127 for glide"
    assert any(m.control == 5 and m.value == 44 for m in cc_msgs), "Missing Portamento Time CC5=44 for glide"
    assert any(m.pitch != 0 for m in pw_msgs), "Missing non-zero pitchwheel glide approach"


def test_articulation_shaping_staccato_legato_accent() -> None:
    plan = _sample_score_plan()
    plan["sections"] = [{"name": "Chorus", "type": "chorus", "bars": 2, "energy": 0.8}]
    plan["chord_map"] = [{"bar": 1, "chord": "Cm7"}, {"bar": 2, "chord": "Cm7"}]

    parser = PromptParser()
    parsed = parser.parse(plan["prompt"])
    arr = build_arrangement_from_plan(plan, parsed)

    motifs = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": 2,
                "events": [
                    {"beat": 0.0, "duration": 1.0, "midi_note": 72, "velocity": 85, "articulation": "staccato"},
                    {"beat": 2.0, "duration": 1.0, "midi_note": 75, "velocity": 85, "articulation": "normal"},
                    {"beat": 4.0, "duration": 1.0, "midi_note": 74, "velocity": 85, "articulation": "legato"},
                    {"beat": 5.5, "duration": 1.0, "midi_note": 72, "velocity": 85, "articulation": "accent"},
                ],
            }
        ],
    }

    mid = generate_score_plan_midi(arr, parsed, custom_motifs=motifs)
    lead_notes = _extract_track_notes(_find_track(mid, "Lead:"), mid.ticks_per_beat)
    assert len(lead_notes) == 4

    dur_staccato = lead_notes[0][1]
    dur_normal = lead_notes[1][1]
    dur_legato = lead_notes[2][1]
    vel_normal = lead_notes[1][3]
    vel_accent = lead_notes[3][3]

    assert dur_staccato < dur_normal * 0.70
    assert dur_legato > dur_normal
    assert vel_accent >= vel_normal + 10
