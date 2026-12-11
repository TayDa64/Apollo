"""Slice 20B Automated Verification Suite (`G20B-1` .. `G20B-5`).

Verifies end-to-end `ScorePlanV1` deep binding, full-symphony orchestration and
stereo seating, 6-genre live offline FluidSynth + Hybrid spectral & loudness
authenticity (plus procedural fallback), genre rules & `worker.py` override
reconciliation, and frozen schema contract integrity.
"""

from __future__ import annotations

import copy
import json
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import mido
import numpy as np
import pytest
import soundfile as sf

from apollo_colab_kit.schemas.score_plan import ScorePlanV1
from multimodal_gen.audio_renderer import AudioRenderer, find_soundfont
from multimodal_gen.auto_gain_staging import measure_lufs
from multimodal_gen.fluidsynth_runtime import probe_fluidsynth
from multimodal_gen.genre_harmony import generate_section_chord_map
from multimodal_gen.genre_rules import GenreRulesEngine
from multimodal_gen.hybrid_stem_renderer import (
    GENRE_HYBRID_PROFILES,
    parse_apollo_mastering_meta,
    parse_midi_orchestral_stage_profile,
    parse_orchestral_stage_meta,
)
from multimodal_gen.instrument_resolution import InstrumentResolutionService
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.prompt_parser import PromptParser
from multimodal_gen.score_plan_adapter import (
    build_arrangement_from_plan,
    score_plan_to_parsed_prompt,
)
from multimodal_gen.server.worker import reconcile_score_plan_overrides
from multimodal_gen.true_peak_limiter import TruePeakLimiter, TruePeakLimiterParams

REPO_ROOT = Path(__file__).resolve().parent.parent
FIXTURE_5GENRES_PATH = Path(__file__).parent / "fixtures" / "golden_score_plans_5genres.json"
DOCS_SCHEMA_PATH = REPO_ROOT / "docs" / "muse-specs" / "schemas" / "score_plan.v1.schema.json"
PKG_SCHEMA_PATH = (
    REPO_ROOT
    / "packages"
    / "apollo_colab_kit"
    / "src"
    / "apollo_colab_kit"
    / "schemas"
    / "data"
    / "score_plan.v1.schema.json"
)

SIX_GENRES: Tuple[str, ...] = (
    "g_funk",
    "boom_bap",
    "ethio_jazz",
    "trap_soul",
    "house",
    "cinematic",
)

# Authentic genre spectral centroid bounds (Hz) — always strictly < 4500 Hz
GENRE_CENTROID_BOUNDS: Dict[str, Tuple[float, float]] = {
    "g_funk": (800.0, 3800.0),
    "boom_bap": (650.0, 3500.0),
    "ethio_jazz": (650.0, 3500.0),
    "trap_soul": (750.0, 3800.0),
    "house": (900.0, 4200.0),
    "cinematic": (500.0, 3200.0),
}

# Explicit ScorePlanV1 mastering targets for G20B-3 verification
GENRE_MASTERING_TARGETS: Dict[str, Dict[str, Any]] = {
    "g_funk": {
        "target_lufs": -13.0,
        "master_ceiling_db": -1.0,
        "warmth_target": 0.65,
        "brightness_target": 0.55,
    },
    "boom_bap": {
        "target_lufs": -14.0,
        "master_ceiling_db": -1.0,
        "warmth_target": 0.72,
        "brightness_target": 0.45,
    },
    "ethio_jazz": {
        "target_lufs": -14.5,
        "master_ceiling_db": -1.0,
        "warmth_target": 0.68,
        "brightness_target": 0.50,
    },
    "trap_soul": {
        "target_lufs": -13.5,
        "master_ceiling_db": -1.0,
        "warmth_target": 0.70,
        "brightness_target": 0.48,
    },
    "house": {
        "target_lufs": -12.5,
        "master_ceiling_db": -1.0,
        "warmth_target": 0.55,
        "brightness_target": 0.62,
    },
    "cinematic": {
        "target_lufs": -15.5,
        "master_ceiling_db": -1.5,
        "warmth_target": 0.68,
        "brightness_target": 0.48,
        "production_preset": "symphonic_hall",
    },
}


def _fluidsynth_ready() -> bool:
    _, available, _ = probe_fluidsynth()
    return bool(available and find_soundfont())


def _load_5genre_fixtures() -> Dict[str, Dict[str, Any]]:
    return json.loads(FIXTURE_5GENRES_PATH.read_text(encoding="utf-8"))


def _build_symphony_plan(
    *,
    genre: str = "cinematic",
    stage_preset: str = "epic",
    mastering: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    plan: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": (
            "Epic cinematic orchestral symphony in D minor with timpani, driving cello ostinato, "
            "violin, choir, french horn, and flute"
        ),
        "bpm": 84.0,
        "key": "D",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": genre,
        "mood": "epic",
        "seed": 20260520,
        "duration_bars": 16,
        "influences": [f"orchestral_stage:{stage_preset}"],
        "sections": [
            {"name": "Exposition", "type": "intro", "bars": 4, "energy": 0.32, "tension": 0.22},
            {"name": "Development", "type": "verse", "bars": 4, "energy": 0.62, "tension": 0.58},
            {"name": "Climax", "type": "chorus", "bars": 4, "energy": 0.95, "tension": 0.94},
            {"name": "Resolution", "type": "outro", "bars": 4, "energy": 0.36, "tension": 0.20},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Dm"},
            {"bar": 5, "chord": "Bb"},
            {"bar": 9, "chord": "F"},
            {"bar": 13, "chord": "A7"},
        ],
        "tracks": [
            {"role": "drums", "instrument": "timpani", "octave": 2, "density": 0.70},
            {
                "role": "bass",
                "instrument": "cello",
                "pattern_hint": "ostinato",
                "octave": 2,
                "density": 0.85,
            },
            {"role": "strings", "instrument": "violin", "octave": 4, "density": 0.78},
            {"role": "pad", "instrument": "choir", "octave": 4, "density": 0.60},
            {"role": "lead", "instrument": "french_horn", "octave": 4, "density": 0.75},
            {"role": "lead", "instrument": "flute", "octave": 5, "density": 0.65},
        ],
        "constraints": {
            "avoid_drums": ["hihat", "snare", "kick", "clap"],
        },
        "cue_points": [
            {"bar": 8, "type": "build", "intensity": 0.85},
            {"bar": 9, "type": "drop", "intensity": 0.95},
            {"bar": 12, "type": "fill", "intensity": 0.80},
        ],
        "mastering": mastering
        if mastering is not None
        else dict(GENRE_MASTERING_TARGETS["cinematic"]),
    }
    ScorePlanV1.model_validate(plan)
    return plan


def _build_6genre_plan(genre: str) -> Dict[str, Any]:
    if genre == "cinematic":
        return _build_symphony_plan(genre="cinematic", stage_preset="epic")

    plans = _load_5genre_fixtures()
    plan = copy.deepcopy(plans[genre])
    if genre == "ethio_jazz":
        # Gemma-style ethio_jazz ScorePlan: role="drums", instrument="kebero"
        plan["tracks"][0] = {"role": "drums", "instrument": "kebero", "density": 0.72}
    plan["mastering"] = dict(GENRE_MASTERING_TARGETS[genre])
    ScorePlanV1.model_validate(plan)
    return plan


def _generate_midi_from_plan(plan: Dict[str, Any]) -> Tuple[Any, Any, mido.MidiFile]:
    parsed = score_plan_to_parsed_prompt(plan)
    arrangement = build_arrangement_from_plan(plan, parsed)
    midi = MidiGenerator().generate(arrangement, parsed)
    return parsed, arrangement, midi


def _track_note_ons(track: mido.MidiTrack) -> List[Tuple[int, int, int, int]]:
    """Return list of (abs_tick, channel, note, velocity) for note_on velocity > 0."""
    cur = 0
    out: List[Tuple[int, int, int, int]] = []
    for msg in track:
        cur += int(getattr(msg, "time", 0))
        if getattr(msg, "type", "") == "note_on":
            vel = int(getattr(msg, "velocity", 0))
            if vel > 0:
                out.append(
                    (
                        cur,
                        int(getattr(msg, "channel", 0)),
                        int(getattr(msg, "note", 0)),
                        vel,
                    )
                )
    return out


def _track_ccs(track: mido.MidiTrack, control: int) -> List[Tuple[int, int]]:
    """Return list of (abs_tick, value) for a given MIDI CC number."""
    cur = 0
    out: List[Tuple[int, int]] = []
    for msg in track:
        cur += int(getattr(msg, "time", 0))
        if getattr(msg, "type", "") == "control_change" and int(getattr(msg, "control", -1)) == control:
            out.append((cur, int(getattr(msg, "value", 0))))
    return out


def _track_program(track: mido.MidiTrack) -> Optional[int]:
    for msg in track:
        if getattr(msg, "type", "") == "program_change":
            return int(getattr(msg, "program", 0))
    return None


def _spectral_centroid_hz(audio: np.ndarray, sr: int) -> float:
    mono = audio.mean(axis=1) if audio.ndim == 2 else audio
    mono_f = np.asarray(mono, dtype=np.float64)
    if mono_f.size < 256:
        return 0.0
    spec = np.abs(np.fft.rfft(mono_f))
    freqs = np.fft.rfftfreq(mono_f.size, 1.0 / float(sr))
    denom = float(np.sum(spec))
    if denom <= 1e-12:
        return 0.0
    return float(np.sum(freqs * spec) / denom)


# =============================================================================
# G20B-1: ScorePlanV1 Deep Binding & Sparse chord_map Gate
# =============================================================================


def test_g20b1_sparse_chord_map_preserved_without_template_overwrite() -> None:
    """Sparse bar-anchored chord_map (bars 1, 5, 9, 13 of 16) must hold each anchor chord."""
    plan = _build_symphony_plan()
    parsed = score_plan_to_parsed_prompt(plan)
    arrangement = build_arrangement_from_plan(plan, parsed)

    assert arrangement.total_bars == 16
    assert len(arrangement.chord_map) == 16
    ticks_per_bar = 1920
    for bar in range(1, 5):
        assert arrangement.chord_map[(bar - 1) * ticks_per_bar] == "Dm", (
            f"Bar {bar} clobbered: {arrangement.chord_map}"
        )
    for bar in range(5, 9):
        assert arrangement.chord_map[(bar - 1) * ticks_per_bar] == "Bb", (
            f"Bar {bar} clobbered: {arrangement.chord_map}"
        )
    for bar in range(9, 13):
        assert arrangement.chord_map[(bar - 1) * ticks_per_bar] == "F", (
            f"Bar {bar} clobbered: {arrangement.chord_map}"
        )
    for bar in range(13, 17):
        assert arrangement.chord_map[(bar - 1) * ticks_per_bar] == "A7", (
            f"Bar {bar} clobbered: {arrangement.chord_map}"
        )

    # Direct genre_harmony check on a sparse 4-anchor progression in another genre
    sparse = {1: "Gm7", 5: "Ebmaj7", 9: "Cm9", 13: "D7"}
    expanded = generate_section_chord_map(
        genre="boom_bap",
        key="G",
        mode="minor",
        sections=[("intro", 4), ("verse", 4), ("chorus", 4), ("outro", 4)],
        existing_chord_map=sparse,
        seed=20260520,
    )
    assert len(expanded) == 16
    assert all(expanded[b] == "Gm7" for b in range(1, 5))
    assert all(expanded[b] == "Ebmaj7" for b in range(5, 9))
    assert all(expanded[b] == "Cm9" for b in range(9, 13))
    assert all(expanded[b] == "D7" for b in range(13, 17))


def test_g20b1_track_density_and_tension_curve_produce_measurable_midi_deltas() -> None:
    """tracks[].density and sections[].tension / tension_curve must drive note count, velocity & CC11/CC74."""
    base_plan: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": "soulful boom bap groove in D minor with rhodes, electric bass, and tenor sax",
        "bpm": 92.0,
        "key": "D",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "boom_bap",
        "mood": "soulful",
        "seed": 20260521,
        "duration_bars": 8,
        "sections": [
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.65, "tension": 0.50},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.70, "tension": 0.50},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Dm9"},
            {"bar": 3, "chord": "Gm7"},
            {"bar": 5, "chord": "Bbmaj7"},
            {"bar": 7, "chord": "A7"},
        ],
        "tracks": [
            {"role": "drums", "instrument": "drums", "density": 0.60},
            {"role": "bass", "instrument": "electric_bass", "octave": 2, "density": 0.60},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.60},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.60},
        ],
    }

    # 1. Track density delta: low (0.20) vs high (0.95)
    low_density = copy.deepcopy(base_plan)
    high_density = copy.deepcopy(base_plan)
    for t in low_density["tracks"]:
        t["density"] = 0.20
    for t in high_density["tracks"]:
        t["density"] = 0.95

    ScorePlanV1.model_validate(low_density)
    ScorePlanV1.model_validate(high_density)
    _, _, mid_low_d = _generate_midi_from_plan(low_density)
    _, _, mid_high_d = _generate_midi_from_plan(high_density)

    total_notes_low = sum(len(_track_note_ons(t)) for t in mid_low_d.tracks)
    total_notes_high = sum(len(_track_note_ons(t)) for t in mid_high_d.tracks)
    assert total_notes_high > total_notes_low, (
        f"High density ({total_notes_high}) did not exceed low density ({total_notes_low})"
    )

    keys_low = len(_track_note_ons(next(t for t in mid_low_d.tracks if t.name.lower().startswith("keys:"))))
    keys_high = len(_track_note_ons(next(t for t in mid_high_d.tracks if t.name.lower().startswith("keys:"))))
    assert keys_high > keys_low, f"Harmony track ignored density: low={keys_low}, high={keys_high}"

    # 2. Tension & tension_curve delta: low (0.12) vs high (0.95) with identical energy & density
    low_tension = copy.deepcopy(base_plan)
    high_tension = copy.deepcopy(base_plan)
    for sec in low_tension["sections"]:
        sec["tension"] = 0.12
    for sec in high_tension["sections"]:
        sec["tension"] = 0.95
    low_tension["tension_curve"] = [0.12] * 8
    high_tension["tension_curve"] = [0.95] * 8

    ScorePlanV1.model_validate(low_tension)
    ScorePlanV1.model_validate(high_tension)
    _, _, mid_low_t = _generate_midi_from_plan(low_tension)
    _, _, mid_high_t = _generate_midi_from_plan(high_tension)

    vels_low = [v for t in mid_low_t.tracks for _, _, _, v in _track_note_ons(t)]
    vels_high = [v for t in mid_high_t.tracks for _, _, _, v in _track_note_ons(t)]
    assert float(np.mean(vels_high)) > float(np.mean(vels_low)) + 3.0, (
        f"Tension did not lift velocity: low={np.mean(vels_low):.2f}, high={np.mean(vels_high):.2f}"
    )

    cc11_low = [v for t in mid_low_t.tracks for _, v in _track_ccs(t, 11)]
    cc11_high = [v for t in mid_high_t.tracks for _, v in _track_ccs(t, 11)]
    cc74_low = [v for t in mid_low_t.tracks for _, v in _track_ccs(t, 74)]
    cc74_high = [v for t in mid_high_t.tracks for _, v in _track_ccs(t, 74)]
    assert cc11_low and cc11_high, "Expected CC11 expression messages"
    assert cc74_low and cc74_high, "Expected CC74 brightness messages"
    assert float(np.mean(cc11_high)) > float(np.mean(cc11_low)), (
        f"Tension did not lift CC11: low={np.mean(cc11_low):.2f}, high={np.mean(cc11_high):.2f}"
    )
    assert float(np.mean(cc74_high)) > float(np.mean(cc74_low)), (
        f"Tension did not lift CC74: low={np.mean(cc74_low):.2f}, high={np.mean(cc74_high):.2f}"
    )


def test_g20b1_cue_points_honor_avoid_drums_with_zero_channel9_leak() -> None:
    """All cue_point types (fill, build, drop, breakdown) must honor constraints.avoid_drums with 0 leaks."""
    plan = copy.deepcopy(_load_5genre_fixtures()["boom_bap"])
    plan["cue_points"] = [
        {"bar": 2, "type": "fill", "intensity": 0.85},
        {"bar": 6, "type": "build", "intensity": 0.90},
        {"bar": 7, "type": "drop", "intensity": 0.95},
        {"bar": 10, "type": "breakdown", "intensity": 0.40},
    ]
    plan["constraints"] = {
        "avoid_drums": ["snare", "hihat", "kick"],
        "avoid_instruments": ["808_distorted"],
    }
    ScorePlanV1.model_validate(plan)
    _, _, mid = _generate_midi_from_plan(plan)

    forbidden_ch9_pitches = {35, 36, 37, 38, 40, 42, 44, 46}
    leaked: List[Tuple[str, int, int]] = []
    for track in mid.tracks:
        for tick, ch, note, vel in _track_note_ons(track):
            if ch == 9 and note in forbidden_ch9_pitches:
                leaked.append((track.name, tick, note))
    assert not leaked, f"Leaked forbidden Ch 9 drum notes across cue bars: {leaked[:10]}"

    # Partial avoid_drums: forbid snare + hihat, keep kick allowed
    partial_plan = copy.deepcopy(plan)
    partial_plan["constraints"]["avoid_drums"] = ["snare", "hihat"]
    ScorePlanV1.model_validate(partial_plan)
    _, _, partial_mid = _generate_midi_from_plan(partial_plan)
    partial_ch9_notes = {
        note
        for track in partial_mid.tracks
        for _, ch, note, _ in _track_note_ons(track)
        if ch == 9
    }
    assert not (partial_ch9_notes & {37, 38, 40, 42, 44, 46}), (
        f"Snare/hihat leaked under partial avoid_drums: {sorted(partial_ch9_notes)}"
    )
    assert partial_ch9_notes & {35, 36}, "Kick should remain active when only snare/hihat are avoided"


def test_g20b1_apollo_mastering_meta_emitted_and_honored_by_hybrid_renderer(tmp_path: Path) -> None:
    """apollo_mastering:<json> meta must be emitted on Track 0 and shape LUFS, ceiling, and warmth/brightness."""
    base = copy.deepcopy(_load_5genre_fixtures()["boom_bap"])
    base["duration_bars"] = 6
    base["sections"] = [
        {"name": "Intro", "type": "intro", "bars": 2, "energy": 0.50, "tension": 0.35},
        {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.78, "tension": 0.65},
    ]
    base["chord_map"] = base["chord_map"][:6]
    base["cue_points"] = [{"bar": 2, "type": "fill", "intensity": 0.65}]

    warm_quiet = copy.deepcopy(base)
    warm_quiet["mastering"] = {
        "target_lufs": -18.0,
        "master_ceiling_db": -2.0,
        "warmth_target": 0.90,
        "brightness_target": 0.12,
        "production_preset": "warm_vinyl",
    }

    bright_loud = copy.deepcopy(base)
    bright_loud["mastering"] = {
        "target_lufs": -12.0,
        "master_ceiling_db": -1.0,
        "warmth_target": 0.10,
        "brightness_target": 0.92,
        "production_preset": "modern_bright",
    }

    ScorePlanV1.model_validate(warm_quiet)
    ScorePlanV1.model_validate(bright_loud)

    parsed_w, _, mid_w = _generate_midi_from_plan(warm_quiet)
    parsed_b, _, mid_b = _generate_midi_from_plan(bright_loud)

    # Verify Track 0 apollo_mastering:<json> meta emission & parsing
    meta_w = parse_apollo_mastering_meta(mid_w)
    meta_b = parse_apollo_mastering_meta(mid_b)
    assert meta_w["target_lufs"] == pytest.approx(-18.0)
    assert meta_w["master_ceiling_db"] == pytest.approx(-2.0)
    assert meta_w["warmth_target"] == pytest.approx(0.90)
    assert meta_w["brightness_target"] == pytest.approx(0.12)
    assert meta_w["production_preset"] == "warm_vinyl"
    assert meta_b["target_lufs"] == pytest.approx(-12.0)
    assert meta_b["brightness_target"] == pytest.approx(0.92)

    # Render both via hybrid_stem_renderer and verify real acoustic LUFS, ceiling & tonal deltas
    midi_w_path = tmp_path / "warm_quiet.mid"
    wav_w_path = tmp_path / "warm_quiet.wav"
    midi_b_path = tmp_path / "bright_loud.mid"
    wav_b_path = tmp_path / "bright_loud.wav"
    mid_w.save(str(midi_w_path))
    mid_b.save(str(midi_b_path))

    use_fs = _fluidsynth_ready()
    r_w = AudioRenderer(use_fluidsynth=use_fs, genre="boom_bap", enable_hybrid_stems=True)
    r_b = AudioRenderer(use_fluidsynth=use_fs, genre="boom_bap", enable_hybrid_stems=True)
    assert r_w.render_midi_file(str(midi_w_path), str(wav_w_path), parsed_w) is True
    assert r_b.render_midi_file(str(midi_b_path), str(wav_b_path), parsed_b) is True

    audio_w, sr_w = sf.read(str(wav_w_path))
    audio_b, sr_b = sf.read(str(wav_b_path))
    lufs_w = measure_lufs(audio_w, sr_w)
    lufs_b = measure_lufs(audio_b, sr_b)
    tp_w = TruePeakLimiter(TruePeakLimiterParams(ceiling_dbtp=-2.0), sample_rate=sr_w).measure_true_peak_db(audio_w)
    tp_b = TruePeakLimiter(TruePeakLimiterParams(ceiling_dbtp=-1.0), sample_rate=sr_b).measure_true_peak_db(audio_b)

    assert abs(lufs_w - (-18.0)) <= 1.5, f"Warm/quiet LUFS {lufs_w:.2f} outside -18.0 +/- 1.5"
    assert abs(lufs_b - (-12.0)) <= 1.5, f"Bright/loud LUFS {lufs_b:.2f} outside -12.0 +/- 1.5"
    assert lufs_b > lufs_w + 3.5, f"Expected bright/loud LUFS ({lufs_b:.2f}) >> warm/quiet ({lufs_w:.2f})"
    assert tp_w <= -2.0 + 0.15, f"Warm/quiet true peak {tp_w:.2f} dBTP exceeded ceiling -2.0"
    assert tp_b <= -1.0 + 0.15, f"Bright/loud true peak {tp_b:.2f} dBTP exceeded ceiling -1.0"

    centroid_w = _spectral_centroid_hz(audio_w, sr_w)
    centroid_b = _spectral_centroid_hz(audio_b, sr_b)
    assert centroid_b > centroid_w + 50.0, (
        f"Brightness/warmth targets had insufficient tonal delta: warm={centroid_w:.1f}Hz, bright={centroid_b:.1f}Hz"
    )


# =============================================================================
# G20B-2: Full Symphony Orchestration & Stereo Stage Gate
# =============================================================================


def test_g20b2_full_symphony_orchestration_timpani_ostinato_stage_and_climax() -> None:
    """Multi-movement symphony must route melodic GM 47 timpani, diatonic cello ostinato,
    orchestral stereo stage seating, and >= 20% climax velocity/CC11 lift over exposition."""
    plan = _build_symphony_plan(genre="cinematic", stage_preset="epic")
    _, arrangement, mid = _generate_midi_from_plan(plan)

    # 1. Timpani on melodic channel (!= 9) with GM Program 47, ZERO Ch 9 drum kit leaks
    timpani_tracks = [t for t in mid.tracks if "timpani" in t.name.lower()]
    assert len(timpani_tracks) == 1, f"Expected 1 timpani track, got {[t.name for t in mid.tracks]}"
    timpani_tr = timpani_tracks[0]
    assert _track_program(timpani_tr) == 47, f"Timpani program must be GM 47, got {_track_program(timpani_tr)}"
    timpani_notes = _track_note_ons(timpani_tr)
    assert len(timpani_notes) >= 8, f"Timpani track too sparse: {len(timpani_notes)} notes"
    assert all(ch != 9 for _, ch, _, _ in timpani_notes), "Timpani must NOT use Ch 9 drum channel"

    ch9_notes = [
        (t.name, note)
        for t in mid.tracks
        for _, ch, note, _ in _track_note_ons(t)
        if ch == 9
    ]
    assert not ch9_notes, f"Full symphony leaked Ch 9 percussion notes: {ch9_notes[:10]}"

    # 2. Cello ostinato: 100% diatonic in D minor (+ harmonic minor leading tone C# for A7) & >= 8th-note motion
    cello_tr = next(t for t in mid.tracks if "cello" in t.name.lower())
    cello_notes = _track_note_ons(cello_tr)
    # D natural + harmonic minor pitch classes: D(2), E(4), F(5), G(7), A(9), Bb(10), C(0), C#(1)
    d_minor_diatonic_pcs = {0, 1, 2, 4, 5, 7, 9, 10}
    out_of_scale = [n for _, _, n, _ in cello_notes if (n % 12) not in d_minor_diatonic_pcs]
    assert not out_of_scale, f"Cello ostinato emitted non-diatonic chromatic pitches: {out_of_scale[:10]}"
    # >= 8th-note motion across 16 bars -> at least 8 notes/bar average (>= 128 notes)
    assert len(cello_notes) >= 128, (
        f"Cello ostinato lacked >= 8th-note motion: got {len(cello_notes)} notes across 16 bars"
    )

    # 3. orchestral_stage:<profile>:<role> meta + CC10 stereo seating spread
    assert parse_midi_orchestral_stage_profile(mid) == "epic"
    stage_by_name: Dict[str, Tuple[Optional[str], Optional[str], List[int]]] = {}
    for tr in mid.tracks:
        if tr.name == "Meta":
            continue
        prof, role = parse_orchestral_stage_meta(tr)
        pans = [v for _, v in _track_ccs(tr, 10)]
        stage_by_name[tr.name.lower()] = (prof, role, pans)

    violin_key = next(k for k in stage_by_name if "violin" in k)
    cello_key = next(k for k in stage_by_name if "cello" in k)
    horn_key = next(k for k in stage_by_name if "french_horn" in k)
    flute_key = next(k for k in stage_by_name if "flute" in k)
    timpani_key = next(k for k in stage_by_name if "timpani" in k)

    for key in (violin_key, cello_key, horn_key, flute_key, timpani_key):
        prof, role, pans = stage_by_name[key]
        assert prof == "epic", f"{key} missing orchestral_stage profile: {prof}"
        assert role is not None, f"{key} missing orchestral_stage role"
        assert pans, f"{key} missing CC10 pan control"

    # Strings seated left (< 54), winds/timpani center (54..74), brass/horns right (> 74)
    assert stage_by_name[violin_key][2][0] < 54, f"Violin pan not left: {stage_by_name[violin_key]}"
    assert stage_by_name[cello_key][2][0] < 54, f"Cello pan not left: {stage_by_name[cello_key]}"
    assert 54 <= stage_by_name[flute_key][2][0] <= 74, f"Flute pan not center: {stage_by_name[flute_key]}"
    assert 54 <= stage_by_name[timpani_key][2][0] <= 74, f"Timpani pan not center: {stage_by_name[timpani_key]}"
    assert stage_by_name[horn_key][2][0] > 74, f"French horn pan not right: {stage_by_name[horn_key]}"

    # 4. Climax section (section index 2: bars 8..11) exceeds Exposition (section index 0: bars 0..3) by >= 20%
    expo_start, expo_end = arrangement.sections[0].start_tick, arrangement.sections[0].end_tick
    climax_start, climax_end = arrangement.sections[2].start_tick, arrangement.sections[2].end_tick

    expo_vels: List[int] = []
    climax_vels: List[int] = []
    expo_cc11: List[int] = []
    climax_cc11: List[int] = []

    for tr in mid.tracks:
        for tick, _, _, vel in _track_note_ons(tr):
            if expo_start <= tick < expo_end:
                expo_vels.append(vel)
            elif climax_start <= tick < climax_end:
                climax_vels.append(vel)
        for tick, val in _track_ccs(tr, 11):
            if expo_start <= tick < expo_end:
                expo_cc11.append(val)
            elif climax_start <= tick < climax_end:
                climax_cc11.append(val)

    assert expo_vels and climax_vels
    assert expo_cc11 and climax_cc11
    vel_ratio = float(np.mean(climax_vels)) / float(np.mean(expo_vels))
    cc11_ratio = float(np.mean(climax_cc11)) / float(np.mean(expo_cc11))
    assert vel_ratio >= 1.20, (
        f"Climax velocity lift {vel_ratio:.2f}x < 1.20x "
        f"(expo={np.mean(expo_vels):.1f}, climax={np.mean(climax_vels):.1f})"
    )
    assert cc11_ratio >= 1.20, (
        f"Climax CC11 lift {cc11_ratio:.2f}x < 1.20x "
        f"(expo={np.mean(expo_cc11):.1f}, climax={np.mean(climax_cc11):.1f})"
    )

    # 5. Classical symphony variant also stays strictly Ch 9-free
    classical_plan = _build_symphony_plan(genre="classical", stage_preset="concert")
    _, _, classical_mid = _generate_midi_from_plan(classical_plan)
    assert parse_midi_orchestral_stage_profile(classical_mid) == "concert"
    classical_ch9 = [
        note
        for t in classical_mid.tracks
        for _, ch, note, _ in _track_note_ons(t)
        if ch == 9
    ]
    assert not classical_ch9, f"Classical symphony leaked Ch 9 drums: {classical_ch9[:10]}"


def test_g20b2_prompt_parser_orchestral_gfunk_separation_and_timpani_guard() -> None:
    """prompt_parser must separate orchestral/G-Funk instruments and prevent timpani from enabling default drums."""
    parser = PromptParser()

    orch = parser.parse(
        "cinematic orchestral symphony with timpani, cello, violin, bassoon, french horn, and flute in D minor"
    )
    assert orch.genre == "cinematic"
    for expected in ("violin", "cello", "bassoon", "timpani", "french_horn", "flute"):
        assert expected in orch.instruments, f"Missing {expected} in {orch.instruments}"
    assert orch.allow_default_drums is False, (
        f"'timpani' should NOT flip allow_default_drums=True in orchestral genres (got {orch.allow_default_drums})"
    )

    gfunk = parser.parse("classic g-funk groove with clavinet, talkbox, and moog bass at 92 bpm")
    assert gfunk.genre == "g_funk"
    for expected in ("clavinet", "talkbox", "moog_bass"):
        assert expected in gfunk.instruments, f"Missing {expected} in {gfunk.instruments}"


def test_g20b2_instrument_resolution_resolves_all_15_orchestral_and_gfunk_gm_programs() -> None:
    """InstrumentResolutionService must resolve all 15 orchestral & G-Funk GM programs accurately."""
    svc = InstrumentResolutionService()
    expected_gm_programs: Dict[str, int] = {
        # 15 newly verified orchestral & G-Funk GM programs
        "pizzicato_strings": 45,
        "celesta": 8,
        "glockenspiel": 9,
        "tubular_bells": 14,
        "clavinet": 7,
        "wurlitzer": 5,
        "talkbox": 87,
        "whine_lead": 79,
        "moog_bass": 38,
        "tremolo_strings": 44,
        "slow_strings": 49,
        "english_horn": 69,
        "bassoon": 70,
        "tuba": 58,
        "piccolo": 72,
        # Core symphony voices
        "timpani": 47,
        "violin": 40,
        "cello": 42,
        "french_horn": 60,
        "flute": 73,
        "choir": 52,
    }
    for name, expected_prog in expected_gm_programs.items():
        resolved = svc.resolve_instrument(name)
        assert resolved.program == expected_prog, (
            f"{name}: expected GM program {expected_prog}, got {resolved.program} ({resolved.name})"
        )


# =============================================================================
# G20B-3: 6-Genre Live Offline FluidSynth + Hybrid Spectral Benchmark Gate
# =============================================================================


@pytest.mark.skipif(
    not _fluidsynth_ready(),
    reason="FluidSynth + SoundFont not provisioned in this environment",
)
@pytest.mark.parametrize("genre", SIX_GENRES)
def test_g20b3_6genre_live_fluidsynth_hybrid_spectral_and_loudness_benchmark(
    genre: str,
    tmp_path: Path,
) -> None:
    """Real offline FluidSynth + Hybrid benchmark across all 6 genres (including ethio_jazz kebero & cinematic symphony)."""
    plan = _build_6genre_plan(genre)
    parsed, _, midi = _generate_midi_from_plan(plan)

    midi_path = tmp_path / f"{genre}_hybrid.mid"
    wav_path = tmp_path / f"{genre}_hybrid.wav"
    midi.save(str(midi_path))

    renderer = AudioRenderer(use_fluidsynth=True, genre=genre, enable_hybrid_stems=True)
    ok = renderer.render_midi_file(str(midi_path), str(wav_path), parsed)
    assert ok is True
    assert wav_path.is_file()

    report = renderer.get_last_render_report()
    assert report is not None
    assert report["renderer_path"] in ("hybrid", "fluidsynth")
    assert report["fluidsynth"]["success"] is True

    analysis = report.get("audio_analysis") or {}
    assert analysis.get("passed") is True, (
        f"{genre} (hybrid) failed OutputAnalyzer: score={analysis.get('genre_match_score')} "
        f"issues={analysis.get('issues')}"
    )

    spectral = analysis.get("spectral") or {}
    drums = analysis.get("drums") or {}
    centroid_hz = float(spectral["centroid_hz"])
    flatness = float(spectral["flatness"])
    percussive_ratio = float(drums["percussive_ratio"])

    lo_c, hi_c = GENRE_CENTROID_BOUNDS[genre]
    assert lo_c <= centroid_hz <= hi_c and centroid_hz < 4500.0, (
        f"{genre} centroid {centroid_hz:.1f}Hz out of authentic bounds [{lo_c}, {hi_c}]"
    )
    assert flatness <= 0.15, f"{genre} spectral flatness {flatness:.4f} > 0.15"
    if genre == "ethio_jazz":
        assert percussive_ratio >= 0.10, (
            f"ethio_jazz (kebero) percussive_ratio {percussive_ratio:.3f} < 0.10"
        )

    # Verify ScorePlanV1.mastering target_lufs (+/- 1.5 LUFS) and true peak <= ceiling
    audio, sr = sf.read(str(wav_path))
    measured_lufs = measure_lufs(audio, sr)
    target_lufs = float(plan["mastering"]["target_lufs"])
    ceiling_db = float(plan["mastering"]["master_ceiling_db"])
    tp_db = TruePeakLimiter(
        TruePeakLimiterParams(ceiling_dbtp=ceiling_db),
        sample_rate=sr,
    ).measure_true_peak_db(audio)

    assert abs(measured_lufs - target_lufs) <= 1.5, (
        f"{genre} LUFS {measured_lufs:.2f} drifted beyond {target_lufs:.1f} +/- 1.5 LUFS"
    )
    assert tp_db <= ceiling_db + 0.15, (
        f"{genre} true peak {tp_db:.2f} dBTP exceeded master_ceiling_db {ceiling_db:.1f}"
    )


@pytest.mark.parametrize("genre", SIX_GENRES)
def test_g20b3_6genre_procedural_fallback_passes_quality_gate(
    genre: str,
    tmp_path: Path,
) -> None:
    """Procedural-only offline fallback (use_fluidsynth=False) must pass across all 6 genres."""
    plan = _build_6genre_plan(genre)
    parsed, _, midi = _generate_midi_from_plan(plan)

    midi_path = tmp_path / f"{genre}_proc.mid"
    wav_path = tmp_path / f"{genre}_proc.wav"
    midi.save(str(midi_path))

    renderer = AudioRenderer(use_fluidsynth=False, genre=genre, enable_hybrid_stems=True)
    ok = renderer.render_midi_file(str(midi_path), str(wav_path), parsed)
    assert ok is True
    assert wav_path.is_file()

    report = renderer.get_last_render_report()
    assert report is not None
    assert report["renderer_path"] == "procedural"
    analysis = report.get("audio_analysis") or {}
    assert analysis.get("passed") is True, (
        f"{genre} (procedural) failed OutputAnalyzer: score={analysis.get('genre_match_score')} "
        f"issues={analysis.get('issues')}"
    )
    spectral = analysis.get("spectral") or {}
    drums = analysis.get("drums") or {}
    assert float(spectral["centroid_hz"]) < 4500.0
    assert float(spectral["flatness"]) <= 0.15
    if genre == "ethio_jazz":
        assert float(drums["percussive_ratio"]) >= 0.10


# =============================================================================
# G20B-4: Genre Rules & worker.py Override Reconciliation Gate
# =============================================================================


def test_g20b4_genre_rules_cover_orchestral_ethio_and_core_genres() -> None:
    """genre_rules.py must define authentic rulesets for cinematic, classical, ethio_jazz, and core genres."""
    engine = GenreRulesEngine()
    required_genres = (
        "cinematic",
        "classical",
        "ethio_jazz",
        "g_funk",
        "boom_bap",
        "trap_soul",
        "house",
    )
    for genre in required_genres:
        rs = engine.get_ruleset(genre)
        assert rs is not None, f"Missing GenreRuleset for {genre}"
        assert rs.genre == genre
        assert len(rs.mandatory_patterns) >= 2, f"{genre} missing mandatory_patterns"
        assert len(rs.forbidden_signatures) >= 2, f"{genre} missing forbidden_signatures"
        assert len(rs.mix_rules) >= 1, f"{genre} missing mix_rules"

    # Verify orchestral & ethio_jazz forbid electronic/808/trap clichés
    cinematic_rs = engine.get_ruleset("cinematic")
    classical_rs = engine.get_ruleset("classical")
    ethio_rs = engine.get_ruleset("ethio_jazz")
    assert cinematic_rs is not None and classical_rs is not None and ethio_rs is not None

    assert any("808" in k for k in cinematic_rs.forbidden_signatures)
    assert any("drum" in k or "hihat" in k for k in cinematic_rs.forbidden_signatures)
    assert any("808" in k for k in classical_rs.forbidden_signatures)
    assert any("drum" in k for k in classical_rs.forbidden_signatures)
    assert any("808" in k for k in ethio_rs.forbidden_signatures)
    assert any("hihat" in k or "trap" in k for k in ethio_rs.forbidden_signatures)

    # Also verify hybrid renderer defines classical & cinematic symphonic profiles
    assert "classical" in GENRE_HYBRID_PROFILES
    assert "cinematic" in GENRE_HYBRID_PROFILES


def test_g20b4_worker_reconcile_score_plan_overrides_non_mutating_and_schema_valid() -> None:
    """reconcile_score_plan_overrides must reconcile overrides onto a non-mutated ScorePlanV1-valid copy."""
    original = _build_symphony_plan(genre="cinematic", stage_preset="epic")
    snapshot = copy.deepcopy(original)

    reconciled = reconcile_score_plan_overrides(
        original,
        genre_override="classical",
        bpm_override=76.5,
        key_override="F# minor",
        orchestral_stage_preset="concert",
    )

    # Original plan MUST NOT be mutated
    assert original == snapshot
    assert reconciled is not original

    # Overridden fields reconciled cleanly
    assert reconciled["genre"] == "classical"
    assert reconciled["bpm"] == 76.5
    assert reconciled["key"] == "F#"
    assert reconciled["mode"] == "minor"
    stage_tags = [
        inf for inf in reconciled.get("influences", []) if str(inf).startswith("orchestral_stage:")
    ]
    assert stage_tags == ["orchestral_stage:concert"]

    # Frozen ScorePlanV1 (additionalProperties: false) validates 100%
    validated = ScorePlanV1.model_validate(reconciled)
    assert validated.genre == "classical"
    assert validated.bpm == 76.5
    assert validated.key == "F#"
    assert validated.mode == "minor"

    # Edge cases: BPM clamping (235 -> 220), shorthand key ("Bb" -> major, "Cm" -> minor), auto sentinel ignored
    edge = reconcile_score_plan_overrides(
        original,
        genre_override="auto",
        bpm_override=235,
        key_override="Cm",
        orchestral_stage_preset="chamber",
    )
    assert edge["genre"] == "cinematic"  # "auto" sentinel ignored
    assert edge["bpm"] == 220
    assert edge["key"] == "C"
    assert edge["mode"] == "minor"
    assert "orchestral_stage:chamber" in edge["influences"]
    ScorePlanV1.model_validate(edge)


# =============================================================================
# G20B-5: Frozen Contract & Zero-Monolith Integrity Gate
# =============================================================================


def test_g20b5_frozen_score_plan_schema_exact_byte_parity() -> None:
    """docs/ and packages/apollo_colab_kit/ score_plan.v1.schema.json must be a 1:1 byte match."""
    assert DOCS_SCHEMA_PATH.is_file(), f"Missing {DOCS_SCHEMA_PATH}"
    assert PKG_SCHEMA_PATH.is_file(), f"Missing {PKG_SCHEMA_PATH}"

    docs_bytes = DOCS_SCHEMA_PATH.read_bytes()
    pkg_bytes = PKG_SCHEMA_PATH.read_bytes()
    assert docs_bytes == pkg_bytes, "Frozen score_plan.v1.schema.json diverged between docs/ and apollo_colab_kit/"

    schema_obj = json.loads(docs_bytes.decode("utf-8"))
    assert schema_obj.get("additionalProperties") is False
    assert schema_obj["properties"]["schema_version"]["enum"] == ["score_plan_v1"]
