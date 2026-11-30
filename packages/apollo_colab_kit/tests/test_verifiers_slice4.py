"""Comprehensive Slice 4 Pillar B tests: Pure-Python MIR Verifiers & All 4 Loopholes Closed."""

from __future__ import annotations

import ast
import json
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

import mido
import pytest

from apollo_colab_kit.genre_packs import resolve_genre_pack
from apollo_colab_kit.schemas.rsi_records import VerifierDiagnosticV1
from apollo_colab_kit.verifiers import (
    HARD_GATE_FAIL_CAP,
    UNKNOWN_GENRE_SCORE_CAP,
    GenreRulesEngine,
    QualityValidator,
    RuleSeverity,
    compute_4bar_repeat_rate,
    compute_batch_novelty_penalty,
    compute_bkas,
    compute_empty_bar_ratio,
    compute_groove_pattern_similarity,
    compute_per_track_empty_bar_ratio,
    compute_pitch_class_entropy,
    compute_pitch_class_entropy_windows,
    compute_polyphony_rate,
    compute_repetition_penalty,
    compute_role_polyphony_rates,
    compute_scale_consistency,
    compute_syncopation_index,
    compute_vlc,
    composite_grpo_reward,
    critics_reward,
    evaluate_with_diagnostics,
    extract_mir_features_from_midi,
    extract_plan_fingerprint,
    genre_rules_reward,
    grpo_batch_reward_func,
    harmonic_structure_reward,
    instrumentation_diversity_reward,
    plan_fidelity_reward,
    resolve_scale_intervals,
    score_triangular_band,
)


# =============================================================================
# HELPERS
# =============================================================================


def _valid_plan(
    *,
    genre: str = "g_funk",
    bpm: float = 92,
    key: str = "A",
    mode: str = "minor",
    time_signature: Tuple[int, int] = (4, 4),
    tracks: Optional[Sequence[Dict[str, Any]]] = None,
    chord_map: Optional[Sequence[Dict[str, Any]]] = None,
    sections: Optional[Sequence[Dict[str, Any]]] = None,
    tension_curve: Optional[Sequence[float]] = None,
    prompt: Optional[str] = None,
) -> Dict[str, Any]:
    sec_list: List[Dict[str, Any]] = list(sections) if sections is not None else [
        {"name": "intro", "type": "intro", "bars": 4, "energy": 0.35, "tension": 0.25},
        {"name": "verse", "type": "verse", "bars": 8, "energy": 0.72, "tension": 0.68},
        {"name": "chorus", "type": "chorus", "bars": 4, "energy": 0.90, "tension": 0.88},
    ]
    total_bars = sum(int(s["bars"]) for s in sec_list)
    chords = list(chord_map) if chord_map is not None else [
        {"bar": 1, "chord": "Am7"},
        {"bar": 3, "chord": "D7"},
        {"bar": 5, "chord": "Am7"},
        {"bar": 7, "chord": "G7"},
        {"bar": 9, "chord": "Fmaj7"},
        {"bar": 11, "chord": "E7"},
        {"bar": 13, "chord": "Dm7"},
        {"bar": 15, "chord": "E7"},
    ]
    tr_list = list(tracks) if tracks is not None else [
        {"role": "drums", "instrument": "kick", "pattern_hint": "boom_clap_pocket"},
        {"role": "drums", "instrument": "snare", "pattern_hint": "boom_clap_pocket"},
        {"role": "drums", "instrument": "hihat"},
        {"role": "bass", "instrument": "synth_bass", "pattern_hint": "bouncy_moog_funk_bass"},
        {"role": "keys", "instrument": "rhodes", "pattern_hint": "pfunk_skank"},
        {"role": "lead", "instrument": "whine_lead", "pattern_hint": "portamento_whine_lead"},
    ]
    return {
        "schema_version": "score_plan_v1",
        "prompt": prompt or f"Cruising {genre} groove at {int(bpm)} BPM in {key} {mode}",
        "bpm": bpm,
        "key": key,
        "mode": mode,
        "time_signature": list(time_signature),
        "genre": genre,
        "duration_bars": total_bars,
        "sections": sec_list,
        "chord_map": chords,
        "tension_curve": list(tension_curve) if tension_curve is not None else [0.25, 0.45, 0.70, 0.90],
        "tracks": tr_list,
    }


def _write_multitrack_midi(
    path: Path,
    *,
    include_kicks: bool = True,
    include_chords: bool = True,
    bars: int = 4,
    time_signature: Tuple[int, int] = (4, 4),
    scale_pcs: Sequence[int] = (0, 2, 3, 5, 7, 8, 10),
    root_pc: int = 9,
    bass_on_kick: bool = True,
    empty_middle_bar: bool = False,
) -> Path:
    tpb = 480
    mid = mido.MidiFile(ticks_per_beat=tpb)
    num, den = time_signature
    tpbar = int(round(tpb * float(num) * (4.0 / float(den))))
    bar_indices = [b for b in range(bars) if not (empty_middle_bar and b == bars // 2)]

    def _add_abs_notes(track: mido.MidiTrack, notes: List[Tuple[int, int, int, int, int]]) -> None:
        # notes: (start, dur, pitch, vel, channel)
        events: List[Tuple[int, int, int, int, int]] = []
        for s, d, p, v, ch in notes:
            events.append((s, 1, p, v, ch))
            events.append((s + max(d, 1), 0, p, 0, ch))
        events.sort(key=lambda e: (e[0], e[1]))
        prev = 0
        for tick, is_on, p, v, ch in events:
            dt = max(0, tick - prev)
            if is_on:
                track.append(mido.Message("note_on", channel=ch, note=p, velocity=v, time=dt))
            else:
                track.append(mido.Message("note_off", channel=ch, note=p, velocity=0, time=dt))
            prev = tick

    # Track 1: Rhodes chords (polyphony ~4.0)
    if include_chords:
        chords_tr = mido.MidiTrack()
        chords_tr.append(mido.MetaMessage("track_name", name="Rhodes Chords", time=0))
        ch_notes: List[Tuple[int, int, int, int, int]] = []
        for b in bar_indices:
            base_tick = b * tpbar
            deg_shift = b % len(scale_pcs)
            voicing = [
                60 + ((root_pc + scale_pcs[(deg_shift + k) % len(scale_pcs)]) % 12)
                for k in range(4)
            ]
            for p in voicing:
                ch_notes.append((base_tick, tpbar - 60, p, 84 + (b % 3) * 6, 0))
        _add_abs_notes(chords_tr, ch_notes)
        mid.tracks.append(chords_tr)

    # Track 2: Lead (monophonic ~1.0)
    lead_tr = mido.MidiTrack()
    lead_tr.append(mido.MetaMessage("track_name", name="Lead Sax", time=0))
    lead_notes: List[Tuple[int, int, int, int, int]] = []
    for b in bar_indices:
        base_tick = b * tpbar
        for step in range(4):
            pc = (root_pc + scale_pcs[(b + step) % len(scale_pcs)]) % 12
            lead_notes.append((base_tick + step * (tpbar // 4), (tpbar // 4) - 40, 72 + pc, 92 - step * 4, 1))
    _add_abs_notes(lead_tr, lead_notes)
    mid.tracks.append(lead_tr)

    # Track 3: Bass
    bass_tr = mido.MidiTrack()
    bass_tr.append(mido.MetaMessage("track_name", name="Bass", time=0))
    bass_notes: List[Tuple[int, int, int, int, int]] = []
    for b in bar_indices:
        base_tick = b * tpbar
        offset = 0 if bass_on_kick else tpbar // 4
        bass_notes.append((base_tick + offset, tpbar // 2, 36 + root_pc, 100, 2))
        bass_notes.append((base_tick + tpbar // 2 + offset // 2, tpbar // 3, 36 + ((root_pc + scale_pcs[min(2, len(scale_pcs) - 1)]) % 12), 95, 2))
    _add_abs_notes(bass_tr, bass_notes)
    mid.tracks.append(bass_tr)

    # Track 4: Drums
    drum_tr = mido.MidiTrack()
    drum_tr.append(mido.MetaMessage("track_name", name="Drums", time=0))
    d_notes: List[Tuple[int, int, int, int, int]] = []
    for b in bar_indices:
        base_tick = b * tpbar
        if include_kicks:
            d_notes.append((base_tick, 120, 36, 112, 9))
            d_notes.append((base_tick + tpbar // 2, 120, 36, 108, 9))
        # Snare / hihat
        d_notes.append((base_tick + tpbar // 4, 120, 38, 100, 9))
        d_notes.append((base_tick + (3 * tpbar) // 4, 120, 42, 76, 9))
    _add_abs_notes(drum_tr, d_notes)
    mid.tracks.append(drum_tr)

    mid.save(str(path))
    return path


# =============================================================================
# 1. PURE-PYTHON MIR FEATURES & TRIANGULAR BAND SCORER
# =============================================================================


def test_triangular_band_scorer_exact_behavior():
    assert score_triangular_band(0.5, 0.2, 0.5, 0.8) == pytest.approx(1.0)
    assert score_triangular_band(0.35, 0.2, 0.5, 0.8) == pytest.approx(0.5)
    assert score_triangular_band(0.65, 0.2, 0.5, 0.8) == pytest.approx(0.5)
    assert score_triangular_band(0.2, 0.2, 0.5, 0.8) == pytest.approx(0.0)
    assert score_triangular_band(0.8, 0.2, 0.5, 0.8) == pytest.approx(0.0)
    assert score_triangular_band(0.1, 0.2, 0.5, 0.8) == 0.0
    assert score_triangular_band(0.9, 0.2, 0.5, 0.8) == 0.0
    assert score_triangular_band(float("nan"), 0.2, 0.5, 0.8) == 0.0


def test_exact_ethiopian_qenet_scale_consistency():
    pack = resolve_genre_pack("tezeta_6_8")
    assert pack is not None
    scale_name, intervals = resolve_scale_intervals("minor", genre_pack=pack)
    assert scale_name == "tizita_minor"
    assert intervals == [0, 2, 3, 7, 8]

    # Pure A Tizita Minor notes: A(9), B(11), C(0), E(4), F(5)
    pure_tizita = [(i * 240, 200, 69 + iv, 90) for i, iv in enumerate([0, 2, 3, 7, 8] * 2)]
    assert compute_scale_consistency(pure_tizita, "A", intervals) == pytest.approx(1.0)

    # Inject D (interval 5) and G (interval 10) — valid in Western A minor, INVALID in A Tizita Minor!
    leaked_western_minor = pure_tizita + [(2400, 200, 69 + 5, 90), (2640, 200, 69 + 10, 90)]
    sc_qenet = compute_scale_consistency(leaked_western_minor, "A", intervals)
    sc_western = compute_scale_consistency(leaked_western_minor, "A", [0, 2, 3, 5, 7, 8, 10])
    assert sc_western == pytest.approx(1.0)
    assert sc_qenet == pytest.approx(10.0 / 12.0, abs=1e-4)
    assert sc_qenet < 0.88  # Below tezeta_6_8 hard invariant floor!


def test_meter_aware_syncopation_6_8_vs_4_4_and_gps():
    tpb = 480
    # 4/4 straight quarter-note grid (0, 4, 8, 12) -> zero syncopation
    straight_4_4 = [(b * 1920 + beat * 480, 240, 36, 100) for b in range(4) for beat in range(4)]
    assert compute_syncopation_index(straight_4_4, ticks_per_beat=tpb, time_signature=(4, 4)) == 0.0
    assert compute_groove_pattern_similarity(straight_4_4, ticks_per_beat=tpb, time_signature=(4, 4)) == pytest.approx(1.0)

    # 4/4 offbeat house groove (steps 2, 6, 10, 14) -> clear positive syncopation
    offbeat_4_4 = [(b * 1920 + (beat * 480 + 240), 180, 42, 90) for b in range(4) for beat in range(4)]
    sync_4_4 = compute_syncopation_index(offbeat_4_4, ticks_per_beat=tpb, time_signature=(4, 4))
    assert 0.35 <= sync_4_4 <= 0.60

    # 6/8 compound meter (12 steps/bar, tpbar = 1440, step = 120 ticks):
    # Afro-bell timeline E(7,12,0) = steps [0, 2, 4, 5, 7, 9, 11]
    bell_steps = [0, 2, 4, 5, 7, 9, 11]
    bell_6_8 = [(b * 1440 + s * 120, 100, 56, 95) for b in range(4) for s in bell_steps]
    sync_6_8 = compute_syncopation_index(bell_6_8, ticks_per_beat=tpb, time_signature=(6, 8))
    # Blueprint §3.4 tezeta_6_8 target SYNC is 0.25-0.62
    assert 0.25 <= sync_6_8 <= 0.62

    # Evaluating the same tick pattern under 4/4 vs 6/8 produces distinct meter-aware indices
    sync_wrong_meter = compute_syncopation_index(bell_6_8, ticks_per_beat=tpb, time_signature=(4, 4))
    assert sync_6_8 != sync_wrong_meter

    # Exemplar GPS match
    gps_match = compute_groove_pattern_similarity(
        bell_6_8,
        ticks_per_beat=tpb,
        time_signature=(6, 8),
        exemplar_grid="X.x.xX.x.x.x",
    )
    assert gps_match == pytest.approx(1.0)
    # Degenerate empty input returns 0.0
    assert compute_groove_pattern_similarity([], ticks_per_beat=tpb) == 0.0


def test_pce_eb_poly_prep_pdup_metrics(tmp_path: Path):
    # PCE: monotonous 2-note trap riff < rich 6-note jazz/amapiano progression
    sparse_notes = [(i * 480, 400, 60 if i % 2 == 0 else 61, 90) for i in range(16)]
    rich_notes = [(i * 240, 220, 60 + [0, 2, 3, 5, 7, 9, 10][i % 7], 90) for i in range(32)]
    pce_sparse = compute_pitch_class_entropy_windows(sparse_notes)
    pce_rich = compute_pitch_class_entropy_windows(rich_notes)
    assert pce_sparse["pce_4bar"] < pce_rich["pce_4bar"]
    assert pce_sparse["pce_1bar"] == pytest.approx(1.0, abs=0.05)
    assert pce_rich["pce_4bar"] > 2.5

    # Empty-Bar ratio with breakdown exclusion
    # Active bars 0, 1, 3; bar 2 empty (e.g. breakdown)
    notes_with_gap = [
        (0, 480, 60, 90),
        (1920, 480, 62, 90),
        (5760, 480, 64, 90),
    ]
    assert compute_empty_bar_ratio(notes_with_gap, total_bars=4) == pytest.approx(0.25)
    assert compute_empty_bar_ratio(notes_with_gap, total_bars=4, exclude_bars=[2]) == pytest.approx(0.0)

    # Polyphony Rate: 4-note chord vs monophonic lead
    midi_path = _write_multitrack_midi(tmp_path / "poly.mid", bars=4)
    mir = extract_mir_features_from_midi(midi_path, root="A", scale_intervals=[0, 2, 3, 5, 7, 8, 10])
    assert mir.polyphony_chords == pytest.approx(4.0, abs=0.15)
    assert mir.polyphony_lead == pytest.approx(1.0, abs=0.15)
    assert mir.empty_bar_ratio == 0.0

    # Anti-repetition P_rep: exact 4-bar copy-paste repeated 4 times (16 bars)
    loop_16bars = [
        (b * 1920 + beat * 480, 400, 60 + (b % 4) * 2 + beat, 90)
        for b in range(16)
        for beat in range(2)
    ]
    rep_rate = compute_4bar_repeat_rate(loop_16bars, total_bars=16)
    assert rep_rate >= 0.75
    assert compute_repetition_penalty(rep_rate, tau_genre=0.50) >= 0.25

    # Batch novelty P_dup: identical plan fingerprints incur > 0 penalty
    p1 = _valid_plan(genre="g_funk")
    fp1 = extract_plan_fingerprint(p1)
    assert compute_batch_novelty_penalty(fp1, [fp1]) == pytest.approx(0.15)
    p2 = _valid_plan(
        genre="dark_trap",
        bpm=140,
        key="F",
        mode="phrygian",
        chord_map=[{"bar": i * 2 + 1, "chord": c} for i, c in enumerate(["Fm", "Gb", "Fm", "C", "Fm", "Db", "Gb", "C"])],
        tracks=[
            {"role": "drums", "instrument": "kick"},
            {"role": "drums", "instrument": "snare"},
            {"role": "drums", "instrument": "hihat"},
            {"role": "bass", "instrument": "808"},
            {"role": "keys", "instrument": "piano"},
        ],
    )
    fp2 = extract_plan_fingerprint(p2)
    assert compute_batch_novelty_penalty(fp2, [fp1]) == 0.0


# =============================================================================
# 2. LOOPHOLE #1 CLOSED: UNKNOWN GENRES CAP <= 0.50 & MANDATORY INSTRUMENTS -> ERROR
# =============================================================================


def test_loophole1_unknown_genre_caps_at_0_50_and_missing_mandatory_is_error():
    engine = GenreRulesEngine()

    # Unknown / unregistered genre MUST cap at 0.50 (NOT 1.0!)
    unk_res = engine.validate_elements("martian_polka_xyz", ["piano"], [])
    assert unk_res.genre_pack_resolved is False
    assert unk_res.score_cap == UNKNOWN_GENRE_SCORE_CAP == 0.50
    assert unk_res.compute_score() <= 0.50
    assert any(f.gate_id == "genre_pack_unregistered" for f in unk_res.diagnostic_faults)

    unk_plan = _valid_plan(genre="martian_polka_xyz")
    assert genre_rules_reward(unk_plan) <= 0.50
    unk_breakdown = composite_grpo_reward(unk_plan)
    assert unk_breakdown.total_reward <= 0.50
    assert unk_breakdown.diagnostics["genre_pack_resolved"] is False

    # Previously unregistered genres now resolve via GenrePack v1 and catch drumless piano-only plans!
    for drum_genre in ("rock", "jazz", "ethio_jazz", "neo_soul", "pop", "amapiano", "tezeta_6_8", "dark_trap", "classic_rock", "grunge"):
        res = engine.validate_elements(drum_genre, ["piano"], [])
        assert res.genre_pack_resolved is True, f"{drum_genre} must resolve to GenrePackV1"
        assert res.valid is False, f"Drumless piano-only plan must FAIL hard gate on {drum_genre}"
        assert any(v.severity == RuleSeverity.ERROR and v.rule_type == "missing_mandatory" for v in res.violations)
        assert any(f.gate_id in ("missing_mandatory_instrument", "missing_mandatory_drums") and f.severity == "error" for f in res.diagnostic_faults)

        # In composite_grpo_reward, missing mandatory instruments fail G_hard -> capped <= 0.25!
        bad_plan = _valid_plan(
            genre=drum_genre,
            tracks=[{"role": "keys", "instrument": "piano"}, {"role": "pad", "instrument": "pad"}],
        )
        bd = composite_grpo_reward(bad_plan)
        assert bd.hard_gate_passed is False
        assert bd.total_reward <= HARD_GATE_FAIL_CAP


# =============================================================================
# 3. LOOPHOLE #2 CLOSED: TEXT-ONLY DEGENERATE PLANS CANNOT SCORE 1.0 (CAP <= 0.25)
# =============================================================================


def test_loophole2_degenerate_text_only_plan_capped_at_0_25():
    # Degenerate 1-section / 1-track / empty-chord / no-tension plan
    degenerate_plan = {
        "schema_version": "score_plan_v1",
        "prompt": "G-Funk beat at 92 BPM in A minor",
        "bpm": 92,
        "key": "A",
        "mode": "minor",
        "genre": "g_funk",
        "sections": [{"name": "loop", "type": "verse", "bars": 4}],
        "tracks": [{"role": "keys", "instrument": "rhodes"}],
    }
    bd = composite_grpo_reward(degenerate_plan)
    assert bd.schema_reward == 1.0  # Schema-valid JSON, yet musically degenerate!
    assert bd.hard_gate_passed is False
    assert bd.hard_gates["non_degenerate"] is False
    assert bd.total_reward <= HARD_GATE_FAIL_CAP

    # Even with all instruments present, an empty chord_map + flat tension_curve fails G_hard!
    empty_chord_plan = _valid_plan(
        genre="g_funk",
        chord_map=[],
        tension_curve=[0.5, 0.5, 0.5, 0.5],
    )
    bd2 = composite_grpo_reward(empty_chord_plan)
    assert bd2.hard_gate_passed is False
    assert bd2.hard_gates["non_degenerate"] is False
    assert bd2.total_reward <= HARD_GATE_FAIL_CAP
    assert harmonic_structure_reward(empty_chord_plan) < 0.5

    # Compare against a valid, non-degenerate G-Funk plan
    good = _valid_plan(genre="g_funk")
    bd_good = composite_grpo_reward(good)
    assert bd_good.hard_gate_passed is True
    assert plan_fidelity_reward(good) == 1.0
    assert harmonic_structure_reward(good) == 1.0
    assert instrumentation_diversity_reward(good) == 1.0
    assert bd_good.total_reward > 0.90


# =============================================================================
# 4. LOOPHOLE #3 CLOSED: EMPTY KICK BKAS=0.0, LOCK VS INTERWEAVE, <2 VOICINGS VLC FAIL
# =============================================================================


def test_loophole3_bkas_empty_kick_and_lock_vs_interweave_and_vlc_degenerate(tmp_path: Path):
    # Empty kick_ticks on drum-requiring genre -> BKAS = 0.0, passed = False, degenerate = True
    empty_kick = compute_bkas([{"tick": 0}, {"tick": 480}], [], require_drums=True)
    assert empty_kick.value == 0.0
    assert empty_kick.score == 0.0
    assert empty_kick.passed is False
    assert empty_kick.degenerate is True

    # Drumless genre explicitly passes when require_drums=False
    ambient_ok = compute_bkas([{"tick": 0}], [], require_drums=False)
    assert ambient_ok.passed is True
    assert ambient_ok.degenerate is False

    # Lock mode (Dark Trap / G-Funk): 100% locked passes, 40% fails
    kicks = [0, 480, 960, 1440, 1920]
    locked_bass = [{"tick": t} for t in kicks]
    interwoven_bass = [{"tick": 0}, {"tick": 960}, {"tick": 240}, {"tick": 720}, {"tick": 1200}]  # 2/5 = 0.40 aligned

    lock_good = compute_bkas(locked_bass, kicks, mode="lock", threshold=0.78)
    lock_bad = compute_bkas(interwoven_bass, kicks, mode="lock", threshold=0.78)
    assert lock_good.passed is True and lock_good.score == pytest.approx(1.0)
    assert lock_bad.passed is False

    # Interweave mode (Amapiano band [0.20, 0.40, 0.60]): 0.40 scores 1.0, 1.0 over-locked fails!
    iw_good = compute_bkas(interwoven_bass, kicks, mode="interweave", band=(0.20, 0.40, 0.60))
    iw_overlocked = compute_bkas(locked_bass, kicks, mode="interweave", band=(0.20, 0.40, 0.60))
    assert iw_good.passed is True and iw_good.score == pytest.approx(1.0)
    assert iw_overlocked.passed is False and iw_overlocked.score == 0.0

    # VLC with <2 voicings MUST fail with score=0.0, degenerate=True
    vlc_zero = compute_vlc([])
    vlc_one = compute_vlc([[60, 64, 67]])
    assert vlc_zero.passed is False and vlc_zero.score == 0.0 and vlc_zero.degenerate is True
    assert vlc_one.passed is False and vlc_one.score == 0.0 and vlc_one.degenerate is True

    # critics_reward returns 0.0 for VLC & BKAS components when both are degenerate
    c_degen = critics_reward(voicings=[], bass_notes=[], kick_ticks=[], tension_curve=[], note_density_per_beat=[])
    assert c_degen == 0.0

    # End-to-end MIDI without kicks on drum-requiring genre caps composite reward at <= 0.25!
    no_kick_midi = _write_multitrack_midi(tmp_path / "no_kicks.mid", include_kicks=False, bars=4)
    bd_no_kick = composite_grpo_reward(_valid_plan(genre="g_funk"), midi_path=no_kick_midi)
    assert bd_no_kick.hard_gate_passed is False
    assert bd_no_kick.hard_gates["non_degenerate"] is False
    assert bd_no_kick.total_reward <= HARD_GATE_FAIL_CAP

    # End-to-end MIDI without chords (<2 voicings) caps composite reward at <= 0.25!
    no_chord_midi = _write_multitrack_midi(tmp_path / "no_chords.mid", include_chords=False, bars=4)
    bd_no_chord = composite_grpo_reward(_valid_plan(genre="g_funk"), midi_path=no_chord_midi)
    assert bd_no_chord.hard_gate_passed is False
    assert bd_no_chord.total_reward <= HARD_GATE_FAIL_CAP


# =============================================================================
# 5. LOOPHOLE #4, DIAGNOSTICS, BATCH NOVELTY, QUALITY VALIDATOR & ZERO HEAVY DEPS
# =============================================================================


def test_evaluate_with_diagnostics_and_batch_novelty(tmp_path: Path):
    plan = _valid_plan(genre="g_funk")
    midi_path = _write_multitrack_midi(tmp_path / "good_gfunk.mid", bars=4, root_pc=9)

    score, diags = evaluate_with_diagnostics(plan, midi_path=midi_path, plan_id="plan-001")
    assert isinstance(score, float)
    assert 0.25 < score <= 1.0
    assert isinstance(diags, list) and len(diags) == 1
    diag = diags[0]
    assert isinstance(diag, VerifierDiagnosticV1)
    assert diag.schema_version == "apollo_diag_v1"
    assert diag.genre_id == "g_funk"
    assert diag.genre_pack_resolved is True
    assert diag.hard_gate_passed is True
    assert diag.plan_id == "plan-001"
    assert "SC" in diag.raw_metrics
    assert "PCE" in diag.raw_metrics
    assert "SYNC" in diag.raw_metrics
    assert "EB" in diag.raw_metrics

    # Duplicate completions in grpo_batch_reward_func incur P_dup penalty on the second copy
    plan_json = json.dumps(plan)
    batch_scores = grpo_batch_reward_func([plan_json, plan_json], genres=["g_funk", "g_funk"])
    assert len(batch_scores) == 2
    assert batch_scores[0] > batch_scores[1]

    # Empty-bar failure emits structured DiagnosticFaultV1
    dead_air_midi = _write_multitrack_midi(tmp_path / "dead_air.mid", bars=4, empty_middle_bar=True)
    score_dead, diags_dead = evaluate_with_diagnostics(plan, midi_path=dead_air_midi)
    assert score_dead <= HARD_GATE_FAIL_CAP
    assert diags_dead[0].hard_gate_passed is False
    assert any(f.gate_id == "excessive_empty_bars" for f in diags_dead[0].faults)


def test_quality_validator_uses_genre_pack_exact_intervals_and_soft_targets():
    qv = QualityValidator()
    # A Tizita Minor notes in 6/8
    tizita_notes = [
        (b * 1440 + i * 240, 200, 69 + [0, 2, 3, 7, 8][i % 5], 80 + (i % 3) * 10)
        for b in range(4)
        for i in range(6)
    ]
    report = qv.validate(
        tizita_notes,
        genre="tezeta_6_8",
        key="A",
        scale="minor",  # Frozen ScorePlanV1 fallback -> resolves to tizita_minor [0,2,3,7,8]!
        tempo=104,
        ticks_per_beat=480,
    )
    sc_metric = next(m for m in report.metrics if m.name == "Scale Adherence")
    assert "tizita_minor" in sc_metric.details
    assert sc_metric.value == pytest.approx(1.0)
    assert any(m.name == "Pitch-Class Entropy (PCE)" for m in report.metrics)
    assert any(m.name == "Groove Pattern Similarity (GPS)" for m in report.metrics)
    assert any(m.name == "Empty-Bar Ratio (EB)" for m in report.metrics)
    assert any(m.name == "Polyphony Rate (POLY)" for m in report.metrics)


def test_verifiers_source_has_zero_heavy_or_multimodal_gen_imports():
    verifiers_dir = Path(__file__).resolve().parents[1] / "src" / "apollo_colab_kit" / "verifiers"
    forbidden = {
        "multimodal_gen",
        "numpy",
        "scipy",
        "librosa",
        "torch",
        "pygame",
        "soundfile",
        "numba",
        "llvmlite",
        "fluidsynth",
    }
    for py_file in sorted(verifiers_dir.glob("*.py")):
        tree = ast.parse(py_file.read_text(encoding="utf-8"), filename=str(py_file))
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                for alias in node.names:
                    top = alias.name.split(".")[0]
                    assert top not in forbidden, f"Forbidden import {alias.name!r} in {py_file.name}"
            elif isinstance(node, ast.ImportFrom) and node.module:
                top = node.module.split(".")[0]
                assert top not in forbidden, f"Forbidden import from {node.module!r} in {py_file.name}"
