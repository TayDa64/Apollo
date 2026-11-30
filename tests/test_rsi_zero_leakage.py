"""CI test suite for Slice 6 Pillar A:
- Hybrid Human MIDI Anchor (``midi_anchor.py``)
- 3-Source Gerstgrasser Distillation Exporter & Zero Golden Leakage (``distill_export.py``)
- Offline Cross-Family LLM-as-a-Judge Calibration Harness (``verifiers/judge_calibration.py``)
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
from typing import Any, Dict, List, Tuple

import mido
import pytest

from apollo_colab_kit.distill_export import (
    ManifestConstraintError,
    check_golden_prompt_leakage,
    compute_structural_plan_hash,
    export_rsi_distill_bundle,
)
from apollo_colab_kit.midi_anchor import (
    AnchorManifestV1,
    get_builtin_anchor_manifest,
    load_human_midi_anchor,
    parse_midi_file_to_anchor_record,
    validate_anchor_corpus,
)
from apollo_colab_kit.schemas.rsi_records import RsiBundleManifestV1
from apollo_colab_kit.schemas.score_plan import ScorePlanV1
from apollo_colab_kit.verifiers.judge_calibration import (
    MAX_JUDGE_GAMMA,
    calibrate_judge,
    combine_calibrated_reward,
    compute_cohens_kappa,
    compute_position_flip_rate,
)

REPO_ROOT = Path(__file__).resolve().parents[1]
GOLDEN_PROMPTS_PATH = REPO_ROOT / "tests" / "fixtures" / "golden_prompts.json"


# =============================================================================
# TEST HELPERS (PURE PYTHON + MIDO)
# =============================================================================


def _synthesize_midi_file(
    path: Path,
    *,
    bpm: float = 104.0,
    time_signature: Tuple[int, int] = (4, 4),
    key_sig: str = "Am",
    bars: int = 8,
    bass_notes: Tuple[int, ...] = (45, 45, 41, 43),
    chord_roots: Tuple[int, ...] = (57, 57, 53, 55),
    lead_notes: Tuple[int, ...] = (69, 71, 72, 76, 74, 72, 71, 69),
    include_drums: bool = True,
) -> Path:
    """Synthesize a clean multi-track MIDI file using pure-Python ``mido``."""
    tpb = 480
    mid = mido.MidiFile(ticks_per_beat=tpb)
    beats_per_bar = int(round(time_signature[0] * (4.0 / time_signature[1])))
    ticks_per_bar = max(tpb, int(round(tpb * time_signature[0] * (4.0 / time_signature[1]))))

    # Track 0: Meta (tempo, time sig, key sig)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
    meta.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(bpm), time=0))
    meta.append(
        mido.MetaMessage(
            "time_signature",
            numerator=time_signature[0],
            denominator=time_signature[1],
            time=0,
        )
    )
    meta.append(mido.MetaMessage("key_signature", key=key_sig, time=0))
    meta.append(mido.MetaMessage("end_of_track", time=0))
    mid.tracks.append(meta)

    # Track 1: Drums (channel 9)
    if include_drums:
        drums = mido.MidiTrack()
        drums.append(mido.MetaMessage("track_name", name="Drums", time=0))
        events: List[Tuple[int, int, int, int]] = []  # (tick, is_on, note, vel)
        step = tpb // 2
        steps_per_bar = max(4, ticks_per_bar // step)
        for b in range(bars):
            base = b * ticks_per_bar
            for s in range(steps_per_bar):
                t = base + s * step
                # Hi-hat on every 8th
                events.append((t, 1, 42, 72))
                events.append((t + step // 2, 0, 42, 0))
                # Kick on beat 1 and syncopated
                if s in (0, steps_per_bar // 2):
                    events.append((t, 1, 36, 108))
                    events.append((t + step // 2, 0, 36, 0))
                # Snare on backbeats
                if s in (steps_per_bar // 4, (3 * steps_per_bar) // 4):
                    events.append((t, 1, 38, 96))
                    events.append((t + step // 2, 0, 38, 0))
        events.sort(key=lambda e: (e[0], e[1]))
        prev_t = 0
        for t, is_on, note, vel in events:
            dt = max(0, t - prev_t)
            drums.append(
                mido.Message(
                    "note_on" if is_on else "note_off",
                    channel=9,
                    note=note,
                    velocity=vel,
                    time=dt,
                )
            )
            prev_t = t
        drums.append(mido.MetaMessage("end_of_track", time=0))
        mid.tracks.append(drums)

    # Track 2: Bass (GM 33 Electric Finger Bass)
    bass = mido.MidiTrack()
    bass.append(mido.MetaMessage("track_name", name="Bass", time=0))
    bass.append(mido.Message("program_change", channel=0, program=33, time=0))
    for b in range(bars):
        note = bass_notes[b % len(bass_notes)]
        half = ticks_per_bar // 2
        bass.append(mido.Message("note_on", channel=0, note=note, velocity=95, time=0))
        bass.append(mido.Message("note_off", channel=0, note=note, velocity=0, time=half))
        bass.append(mido.Message("note_on", channel=0, note=note + 7, velocity=85, time=0))
        bass.append(mido.Message("note_off", channel=0, note=note + 7, velocity=0, time=ticks_per_bar - half))
    bass.append(mido.MetaMessage("end_of_track", time=0))
    mid.tracks.append(bass)

    # Track 3: Rhodes / Keys Chords (GM 4 Electric Piano)
    keys = mido.MidiTrack()
    keys.append(mido.MetaMessage("track_name", name="Rhodes Chords", time=0))
    keys.append(mido.Message("program_change", channel=1, program=4, time=0))
    for b in range(bars):
        root = chord_roots[b % len(chord_roots)]
        voicing = [root, root + 3, root + 7, root + 10]
        for idx, p in enumerate(voicing):
            keys.append(mido.Message("note_on", channel=1, note=p, velocity=82, time=0))
        for idx, p in enumerate(voicing):
            keys.append(
                mido.Message(
                    "note_off",
                    channel=1,
                    note=p,
                    velocity=0,
                    time=ticks_per_bar if idx == 0 else 0,
                )
            )
    keys.append(mido.MetaMessage("end_of_track", time=0))
    mid.tracks.append(keys)

    # Track 4: Lead (GM 65 Alto Sax)
    lead = mido.MidiTrack()
    lead.append(mido.MetaMessage("track_name", name="Sax Lead", time=0))
    lead.append(mido.Message("program_change", channel=2, program=65, time=0))
    dur = max(tpb // 2, ticks_per_bar // max(2, beats_per_bar))
    for b in range(bars):
        n_per_bar = max(2, ticks_per_bar // dur)
        for i in range(n_per_bar):
            p = lead_notes[(b * n_per_bar + i) % len(lead_notes)]
            lead.append(mido.Message("note_on", channel=2, note=p, velocity=90, time=0))
            lead.append(mido.Message("note_off", channel=2, note=p, velocity=0, time=dur))
    lead.append(mido.MetaMessage("end_of_track", time=0))
    mid.tracks.append(lead)

    path.parent.mkdir(parents=True, exist_ok=True)
    mid.save(str(path))
    return path


def _make_clean_score_plan(
    *,
    prompt: str,
    genre: str = "boom_bap",
    bpm: float = 88.0,
    key: str = "D",
    mode: str = "dorian",
    bars: int = 16,
    chords: Tuple[str, ...] = ("Dm7", "G7", "Dm7", "Am7"),
    tracks: List[Dict[str, Any]] | None = None,
) -> Dict[str, Any]:
    plan_tracks = tracks or [
        {"role": "drums", "instrument": "kick"},
        {"role": "drums", "instrument": "snare"},
        {"role": "drums", "instrument": "hihat"},
        {"role": "bass", "instrument": "bass", "octave": 2},
        {"role": "keys", "instrument": "rhodes", "octave": 4},
        {"role": "lead", "instrument": "sax", "octave": 5},
    ]
    half = bars // 2
    plan = ScorePlanV1.model_validate(
        {
            "schema_version": "score_plan_v1",
            "prompt": prompt,
            "bpm": bpm,
            "key": key,
            "mode": mode,
            "time_signature": [4, 4],
            "genre": genre,
            "duration_bars": bars,
            "sections": [
                {"name": "Verse", "type": "verse", "bars": half, "energy": 0.55, "tension": 0.45},
                {"name": "Chorus", "type": "chorus", "bars": bars - half, "energy": 0.85, "tension": 0.80},
            ],
            "chord_map": [
                {"bar": 1 + idx * 2, "chord": chords[idx % len(chords)]}
                for idx in range(max(4, bars // 2))
            ],
            "tension_curve": [0.35 + 0.50 * (i / float(max(1, bars - 1))) for i in range(bars)],
            "tracks": plan_tracks,
        }
    )
    return plan.to_schema_dict()


def _make_synthetic_record(
    rec_id: str,
    *,
    source: str,
    genre: str = "amapiano",
    bpm: float = 113.0,
    key: str = "Eb",
    mode: str = "dorian",
    synthetic_depth: int = 1,
    r_det: float = 0.91,
    hard_gate_passed: bool = True,
    prompt: str | None = None,
    chords: Tuple[str, ...] = ("Ebm9", "Ab13", "Dbmaj9", "Bbm9"),
) -> Dict[str, Any]:
    eff_prompt = prompt or (
        f"Original studio composition {rec_id} in {genre} style at {int(bpm)} bpm "
        f"centered on {key} {mode} with layered polyrhythms"
    )
    plan = _make_clean_score_plan(
        prompt=eff_prompt,
        genre=genre,
        bpm=bpm,
        key=key,
        mode=mode,
        chords=chords,
    )
    return {
        "record_id": rec_id,
        "source": source,
        "synthetic_depth": synthetic_depth,
        "genre": genre,
        "prompt": eff_prompt,
        "score_plan": plan,
        "r_det": r_det,
        "hard_gate_passed": hard_gate_passed,
        "plan_hash": compute_structural_plan_hash(plan),
    }


# =============================================================================
# 1. CI GOLDEN FIXTURE ZERO-LEAKAGE TESTS (EXACT + JACCARD >= 0.60 + HASH)
# =============================================================================


def test_golden_leakage_detects_exact_jaccard_and_structural_hash():
    golden_entries = json.loads(GOLDEN_PROMPTS_PATH.read_text(encoding="utf-8"))
    assert len(golden_entries) == 22

    # (a) Exact text match against a real golden prompt (different casing/punctuation)
    exact_prompt = golden_entries[0]["prompt"].upper() + "!!!"
    exact_rec = _make_synthetic_record("leak_exact", source="frontier_teacher", prompt=exact_prompt)

    # (b) Token-set Jaccard >= 0.60 paraphrase of golden entry #6 ("dark trap beat 140 bpm in F minor with rolling hi-hats and heavy 808")
    jaccard_prompt = "dark trap beat 140 bpm in F minor with rolling hi-hats heavy 808 energy"
    jaccard_rec = _make_synthetic_record("leak_jaccard", source="frontier_teacher", prompt=jaccard_prompt)

    # (c1) Structural constraint hash match against phase6_exact_1990s_rock_band_16bar
    #      with a COMPLETELY different prompt (low Jaccard < 0.20)
    rock_clone_plan = _make_clean_score_plan(
        prompt="completely unrelated studio sketch alpha zeta omega",
        genre="rock",
        bpm=100.0,
        key="E",
        mode="minor",
        bars=16,
        tracks=[
            {"role": "drums", "instrument": "kick"},
            {"role": "drums", "instrument": "snare"},
            {"role": "drums", "instrument": "hihat"},
            {"role": "bass", "instrument": "bass", "octave": 2},
            {"role": "keys", "instrument": "guitar", "octave": 4},
        ],
    )
    struct_sig_rec = {
        "record_id": "leak_structural_sig",
        "source": "frontier_teacher",
        "synthetic_depth": 1,
        "genre": "rock",
        "prompt": "completely unrelated studio sketch alpha zeta omega",
        "score_plan": rock_clone_plan,
        "r_det": 0.92,
        "hard_gate_passed": True,
    }

    # (c2) Explicit structural plan hash match via golden_structural_hashes
    explicit_hash_rec = _make_synthetic_record(
        "leak_explicit_hash",
        source="frontier_teacher",
        genre="amapiano",
        bpm=115.0,
        key="Bb",
        mode="dorian",
        prompt="totally novel nocturnal percussion canvas",
    )
    explicit_hash = compute_structural_plan_hash(explicit_hash_rec["score_plan"])

    # Clean non-leaking control record
    clean_rec = _make_synthetic_record(
        "clean_control",
        source="human_midi",
        synthetic_depth=0,
        genre="amapiano",
        bpm=114.0,
        key="Eb",
        mode="dorian",
        prompt="midnight johannesburg shaker polyrhythm with velvet chord swells",
    )

    report = check_golden_prompt_leakage(
        [exact_rec, jaccard_rec, struct_sig_rec, explicit_hash_rec, clean_rec],
        golden_prompts_path=GOLDEN_PROMPTS_PATH,
        jaccard_threshold=0.60,
        golden_structural_hashes=[explicit_hash],
    )

    assert report.checked_records == 5
    assert report.golden_count == 22
    assert report.zero_leakage is False
    assert report.overlap_count == 4
    expected_sha = hashlib.sha256(GOLDEN_PROMPTS_PATH.read_bytes()).hexdigest()
    assert report.golden_prompts_sha256 == expected_sha

    by_id = {m.record_id: m for m in report.matches}
    assert by_id["leak_exact"].reason == "exact_text"
    assert by_id["leak_jaccard"].reason == "token_jaccard"
    assert by_id["leak_jaccard"].jaccard >= 0.60
    assert by_id["leak_structural_sig"].reason == "structural_hash"
    assert by_id["leak_explicit_hash"].reason == "structural_hash"
    assert "clean_control" not in by_id


def test_export_blocks_golden_leakage_in_raise_and_filter_modes(tmp_path: Path):
    golden_entries = json.loads(GOLDEN_PROMPTS_PATH.read_text(encoding="utf-8"))
    leaking_frontier = _make_synthetic_record(
        "front_leak",
        source="frontier_teacher",
        prompt=golden_entries[2]["prompt"],
    )
    humans = [
        _make_synthetic_record(
            f"hum_{i}",
            source="human_midi",
            synthetic_depth=0,
            genre="amapiano",
            bpm=112.0 + i,
            key="Eb",
            mode="dorian",
            prompt=f"curated acoustic session motif number {i} in pretoria style",
        )
        for i in range(4)
    ]
    clean_frontier = _make_synthetic_record(
        "front_clean",
        source="frontier_teacher",
        genre="tezeta_6_8",
        bpm=104.0,
        key="A",
        mode="minor",
        prompt="addis ababa brass counterline over compound swing pulse",
    )

    # strict_leakage_mode="raise" MUST raise ManifestConstraintError
    with pytest.raises(ManifestConstraintError, match="Golden fixture leakage detected"):
        export_rsi_distill_bundle(
            tmp_path / "bundle_raise",
            human_midi_records=humans,
            frontier_teacher_records=[leaking_frontier, clean_frontier],
            golden_prompts_path=GOLDEN_PROMPTS_PATH,
            strict_leakage_mode="raise",
        )

    # strict_leakage_mode="filter" MUST strip leaking record & verify 0 overlap
    res = export_rsi_distill_bundle(
        tmp_path / "bundle_filter",
        human_midi_records=humans,
        frontier_teacher_records=[leaking_frontier, clean_frontier],
        golden_prompts_path=GOLDEN_PROMPTS_PATH,
        strict_leakage_mode="filter",
    )
    assert res["zero_golden_leakage_verified"] is True
    assert res["counts"]["leakage_filtered"] == 1
    assert res["counts"]["frontier_teacher"] == 1
    assert res["manifest"].golden_overlap_count == 0
    assert res["manifest"].golden_leakage_checked is True


# =============================================================================
# 2. GERSTGRASSER ANTI-COLLAPSE INVARIANT ENFORCEMENT TESTS
# =============================================================================


def test_manifest_constraint_errors_on_mix_and_lineage_violations(tmp_path: Path):
    def make_humans(n: int) -> List[Dict[str, Any]]:
        return [
            _make_synthetic_record(
                f"h_{i}",
                source="human_midi",
                synthetic_depth=0,
                genre="amapiano",
                bpm=112.0 + (i % 5),
                key="Eb",
                mode="dorian",
                prompt=f"real studio midi recording {i} velvet groove",
            )
            for i in range(n)
        ]

    def make_frontiers(n: int) -> List[Dict[str, Any]]:
        keys = ("C", "D", "Eb", "F", "G", "A", "Bb", "E", "Ab", "Db")
        genres = ("tezeta_6_8", "amapiano", "g_funk", "trap", "boom_bap")
        return [
            _make_synthetic_record(
                f"f_{i}",
                source="frontier_teacher",
                synthetic_depth=1,
                genre=genres[i % len(genres)],
                bpm=90.0 + i * 3.0,
                key=keys[i % len(keys)],
                mode="dorian",
                chords=(f"{keys[i % len(keys)]}m7", "G7", "Cmaj7", "Am7"),
                prompt=f"verified frontier teacher example {i} unique orchestration",
            )
            for i in range(n)
        ]

    def make_studio(n: int) -> List[Dict[str, Any]]:
        return [
            _make_synthetic_record(
                f"s_{i}",
                source="studio_feedback",
                synthetic_depth=1,
                genre="g_funk",
                bpm=91.0 + i,
                key="Bb",
                mode="dorian",
                prompt=f"producer kept studio clip {i} warm funk pocket",
            )
            for i in range(n)
        ]

    def make_self(n: int) -> List[Dict[str, Any]]:
        return [
            _make_synthetic_record(
                f"sl_{i}",
                source="self_local_synthetic",
                synthetic_depth=1,
                genre="boom_bap",
                bpm=88.0 + i,
                key="D",
                mode="dorian",
                prompt=f"local backfill sample {i} crisp drum swing",
            )
            for i in range(n)
        ]

    # (a) human_midi < 0.30 (2/10 = 0.20) -> ManifestConstraintError
    with pytest.raises(ManifestConstraintError, match="human_midi_ratio"):
        export_rsi_distill_bundle(
            tmp_path / "fail_human_floor",
            human_midi_records=make_humans(2),
            frontier_teacher_records=make_frontiers(5),
            studio_feedback_records=make_studio(2),
            self_local_records=make_self(1),
            golden_prompts_path=GOLDEN_PROMPTS_PATH,
        )

    # (b) frontier > 0.50 (6/10 = 0.60) -> ManifestConstraintError
    with pytest.raises(ManifestConstraintError, match="frontier_distill_ratio"):
        export_rsi_distill_bundle(
            tmp_path / "fail_frontier_cap",
            human_midi_records=make_humans(4),
            frontier_teacher_records=make_frontiers(6),
            golden_prompts_path=GOLDEN_PROMPTS_PATH,
        )

    # (c) self_local > 0.10 (2/10 = 0.20) -> ManifestConstraintError
    with pytest.raises(ManifestConstraintError, match="self_local_synthetic_ratio"):
        export_rsi_distill_bundle(
            tmp_path / "fail_self_cap",
            human_midi_records=make_humans(4),
            frontier_teacher_records=make_frontiers(4),
            self_local_records=make_self(2),
            golden_prompts_path=GOLDEN_PROMPTS_PATH,
        )

    # (d) studio_feedback > 0.20 (3/10 = 0.30) -> ManifestConstraintError
    with pytest.raises(ManifestConstraintError, match="studio_pref_ratio"):
        export_rsi_distill_bundle(
            tmp_path / "fail_studio_cap",
            human_midi_records=make_humans(4),
            frontier_teacher_records=make_frontiers(3),
            studio_feedback_records=make_studio(3),
            golden_prompts_path=GOLDEN_PROMPTS_PATH,
        )

    # (e) synthetic_depth > 1 -> ManifestConstraintError
    bad_depth = make_frontiers(1)
    bad_depth[0]["synthetic_depth"] = 2
    with pytest.raises(ManifestConstraintError, match="synthetic_depth"):
        export_rsi_distill_bundle(
            tmp_path / "fail_depth",
            human_midi_records=make_humans(4),
            frontier_teacher_records=bad_depth,
            golden_prompts_path=GOLDEN_PROMPTS_PATH,
        )


# =============================================================================
# 3. HYBRID HUMAN MIDI ANCHOR + FULL 3-SOURCE END-TO-END EXPORT TESTS
# =============================================================================


def test_builtin_anchor_manifest_is_valid_and_multi_genre():
    manifest = get_builtin_anchor_manifest()
    assert isinstance(manifest, AnchorManifestV1)
    genres = {e.genre_id for e in manifest.entries}
    for required in ("ethio_jazz", "g_funk", "trap", "amapiano", "rock", "boom_bap"):
        assert required in genres
    collections = {e.source_collection for e in manifest.entries}
    assert "lakh_cc0_subset" in collections
    assert "metamidi_cc_subset" in collections


def test_mido_anchor_parse_and_full_3_source_distill_export(tmp_path: Path):
    anchor_dir = tmp_path / "midi_anchor"

    # Synthesize 4 distinct multi-genre human MIDI files via mido
    m1 = _synthesize_midi_file(
        anchor_dir / "ethio_jazz" / "tezeta_6_8_session.mid",
        bpm=104.0,
        time_signature=(6, 8),
        key_sig="Am",
        bars=8,
    )
    _synthesize_midi_file(
        anchor_dir / "g_funk" / "g_funk_westcoast_demo.mid",
        bpm=92.0,
        time_signature=(4, 4),
        key_sig="Dm",
        bars=8,
        bass_notes=(38, 38, 43, 41),
        chord_roots=(50, 50, 55, 53),
    )
    _synthesize_midi_file(
        anchor_dir / "amapiano" / "amapiano_sunset_log.mid",
        bpm=114.0,
        time_signature=(4, 4),
        key_sig="Gm",
        bars=8,
        bass_notes=(43, 43, 48, 46),
        chord_roots=(55, 55, 60, 58),
    )
    _synthesize_midi_file(
        anchor_dir / "boom_bap" / "boom_bap_jazzy_crate.mid",
        bpm=89.0,
        time_signature=(4, 4),
        key_sig="Cm",
        bars=8,
        bass_notes=(36, 36, 41, 43),
        chord_roots=(48, 48, 53, 55),
    )

    # Verify single-file parse_midi_file_to_anchor_record
    single = parse_midi_file_to_anchor_record(m1, genre_hint="tezeta_6_8")
    assert single["source"] == "human_midi"
    assert single["synthetic_depth"] == 0
    assert single["genre"] == "tezeta_6_8"
    assert single["time_signature"] == [6, 8]
    assert single["bpm"] == pytest.approx(104.0, abs=0.5)
    assert single["bars"] >= 8
    assert "drums" in single["track_roles"]
    assert "bass" in single["track_roles"]
    assert 0.0 <= single["r_det"] <= 1.0
    ScorePlanV1.model_validate(single["score_plan"])

    # Load full anchor directory & validate corpus stats
    anchors = load_human_midi_anchor(anchor_dir)
    assert len(anchors) == 4
    corpus_stats = validate_anchor_corpus(anchors)
    assert corpus_stats["total_records"] == 4
    assert corpus_stats["valid_ratio"] == 1.0
    assert corpus_stats["genre_coverage"] == 4
    assert corpus_stats["genre_entropy_bits"] == pytest.approx(2.0, abs=1e-4)
    assert corpus_stats["all_synthetic_depth_zero"] is True

    # Build a balanced 10-record Gerstgrasser bundle:
    # 4 human_midi (0.40 >= 0.30)
    # 4 frontier_teacher (0.40 <= 0.50; plus 1 low-reward filtered + 1 duplicate filtered)
    # 1 studio_feedback DPO + 1 studio_feedback KTO -> 2 studio (0.20 <= 0.20)
    # 0 self_local (<= 0.10)
    frontiers = [
        _make_synthetic_record(
            "fr_1",
            source="frontier_teacher",
            genre="dark_trap",
            bpm=142.0,
            key="C",
            mode="phrygian",
            chords=("Cm", "Db", "Cm", "G7"),
            prompt="nocturnal phrygian sub architecture at 142 bpm with sparse bells",
        ),
        _make_synthetic_record(
            "fr_2",
            source="frontier_teacher",
            genre="amapiano",
            bpm=115.0,
            key="Bb",
            mode="dorian",
            chords=("Bbm9", "Eb13", "Abmaj9", "Fm9"),
            prompt="sunlit soweto chord progression with warm shaker pulse",
        ),
        _make_synthetic_record(
            "fr_3",
            source="frontier_teacher",
            genre="g_funk",
            bpm=91.0,
            key="Eb",
            mode="dorian",
            chords=("Ebm7", "Ab7", "Ebm7", "Db7"),
            prompt="long beach sunset synth funk groove with clavinet stabs",
        ),
        _make_synthetic_record(
            "fr_4",
            source="frontier_teacher",
            genre="tezeta_6_8",
            bpm=106.0,
            key="D",
            mode="minor",
            chords=("Dm", "Dm", "Bbmaj7", "Asus4"),
            prompt="compound six-eight addis horn section over kebero hand drums",
        ),
        # Should be filtered by R_det < 0.85
        _make_synthetic_record(
            "fr_low_r",
            source="frontier_teacher",
            genre="trap",
            bpm=138.0,
            key="G",
            mode="minor",
            r_det=0.62,
            prompt="underperforming frontier draft below threshold",
        ),
        # Exact structural duplicate of fr_1 -> should be filtered by novelty dedup
        _make_synthetic_record(
            "fr_dup",
            source="frontier_teacher",
            genre="dark_trap",
            bpm=142.0,
            key="C",
            mode="phrygian",
            chords=("Cm", "Db", "Cm", "G7"),
            prompt="near duplicate phrygian sub architecture at 142 bpm",
        ),
    ]

    chosen_plan = _make_clean_score_plan(
        prompt="studio chosen take warm rhodes pocket in Bb dorian",
        genre="neo_soul",
        bpm=86.0,
        key="Bb",
        mode="dorian",
    )
    rejected_plan = _make_clean_score_plan(
        prompt="studio chosen take warm rhodes pocket in Bb dorian",
        genre="neo_soul",
        bpm=86.0,
        key="Bb",
        mode="major",
        chords=("Bb", "Bb", "Bb", "Bb"),
    )
    studio_records: List[Dict[str, Any]] = [
        {
            "record_id": "studio_dpo_1",
            "source": "multi_take",
            "objective": "dpo",
            "synthetic_depth": 1,
            "genre": "neo_soul",
            "prompt": "studio chosen take warm rhodes pocket in Bb dorian",
            "chosen_plan": chosen_plan,
            "rejected_plan": rejected_plan,
            "chosen_reward": 0.92,
            "rejected_reward": 0.65,
            "reward_margin": 0.27,
        },
        {
            "record_id": "studio_kto_1",
            "source": "studio_binary",
            "objective": "kto",
            "synthetic_depth": 1,
            "genre": "boom_bap",
            "prompt": "producer undone dusty snare bounce in A dorian",
            "kto_plan": _make_clean_score_plan(
                prompt="producer undone dusty snare bounce in A dorian",
                genre="boom_bap",
                bpm=90.0,
                key="A",
                mode="dorian",
            ),
            "kto_label": False,
        },
    ]

    bundle_dir = tmp_path / "exported_bundle"
    result = export_rsi_distill_bundle(
        bundle_dir,
        human_anchor_dir=anchor_dir,
        frontier_teacher_records=frontiers,
        studio_feedback_records=studio_records,
        golden_prompts_path=GOLDEN_PROMPTS_PATH,
        strict_leakage_mode="raise",
    )

    assert result["zero_golden_leakage_verified"] is True
    assert result["counts"]["human_midi"] == 4
    assert result["counts"]["frontier_teacher"] == 4
    assert result["counts"]["frontier_filtered_quality"] == 1
    assert result["counts"]["frontier_filtered_novelty"] == 1
    assert result["counts"]["studio_feedback"] == 2
    assert result["counts"]["total_records"] == 10
    assert result["ratios"]["human_midi_ratio"] == pytest.approx(0.40)
    assert result["ratios"]["frontier_distill_ratio"] == pytest.approx(0.40)
    assert result["ratios"]["studio_pref_ratio"] == pytest.approx(0.20)
    assert result["ratios"]["self_local_synthetic_ratio"] == pytest.approx(0.0)

    # Verify all 4 JSONL shards + RsiBundleManifestV1 on disk
    for shard_key in ("sft", "dpo", "kto", "grpo_prompts"):
        shard_path = Path(result["shard_paths"][shard_key])
        assert shard_path.is_file()
        lines = [ln for ln in shard_path.read_text(encoding="utf-8").splitlines() if ln.strip()]
        assert len(lines) >= 1
        for ln in lines:
            json.loads(ln)

    manifest_path = Path(result["manifest_path"])
    assert manifest_path.is_file()
    loaded_manifest = RsiBundleManifestV1.model_validate(
        json.loads(manifest_path.read_text(encoding="utf-8"))
    )
    assert loaded_manifest.golden_leakage_checked is True
    assert loaded_manifest.golden_overlap_count == 0
    assert loaded_manifest.human_midi_ratio >= 0.30
    assert loaded_manifest.max_synthetic_depth == 1


# =============================================================================
# 4. OFFLINE CROSS-FAMILY LLM-AS-A-JUDGE CALIBRATION TESTS
# =============================================================================


def test_judge_calibration_metrics_gates_and_auto_disable():
    # Perfect agreement -> kappa = 1.0, flip_rate = 0.0
    ab = ["A", "B", "A", "B", "A", "B", "A", "B", "A", "B"] * 2
    ba = list(ab)
    ref = [1, 0, 1, 0, 1, 0, 1, 0, 1, 0] * 2
    judge = list(ref)

    assert compute_cohens_kappa(judge, ref) == pytest.approx(1.0)
    assert compute_position_flip_rate(ab, ba) == pytest.approx(0.0)

    # Positional slot mode check ("first" in AB == "second" in BA -> 0 flips)
    assert compute_position_flip_rate(
        ["first", "second", "tie", "first"],
        ["second", "first", "tie", "second"],
        votes_are_positional=True,
    ) == pytest.approx(0.0)

    # Passing cross-family calibration with requested_gamma=0.40 -> capped at 0.15!
    cal_ok = calibrate_judge(
        ab,
        ba,
        judge,
        ref,
        requested_gamma=0.40,
        judge_family="claude-3.7-sonnet",
        generator_family="gemma-4-E4B",
    )
    assert cal_ok.enabled is True
    assert cal_ok.cross_family_verified is True
    assert cal_ok.effective_gamma == pytest.approx(MAX_JUDGE_GAMMA)
    assert combine_calibrated_reward(0.80, 1.00, cal_ok) == pytest.approx(
        0.85 * 0.80 + 0.15 * 1.00, abs=1e-5
    )

    # Failing Cohen's kappa (< 0.75) -> auto-disabled (effective_gamma == 0.0)
    noisy_judge = [1, 1, 0, 0, 1, 1, 0, 0, 1, 0] * 2
    cal_low_kappa = calibrate_judge(ab, ba, noisy_judge, ref, requested_gamma=0.15)
    assert cal_low_kappa.cohens_kappa < 0.75
    assert cal_low_kappa.enabled is False
    assert cal_low_kappa.effective_gamma == 0.0
    assert combine_calibrated_reward(0.72, 1.00, cal_low_kappa) == pytest.approx(0.72)

    # Failing position flip rate (> 0.05: 2/20 = 0.10) -> auto-disabled
    ba_flipped = list(ab)
    ba_flipped[0] = "B"
    ba_flipped[1] = "A"
    cal_high_flip = calibrate_judge(ab, ba_flipped, judge, ref, requested_gamma=0.15)
    assert cal_high_flip.position_flip_rate == pytest.approx(0.10)
    assert cal_high_flip.enabled is False
    assert cal_high_flip.effective_gamma == 0.0
    assert combine_calibrated_reward(0.65, 0.99, cal_high_flip) == pytest.approx(0.65)

    # Failing cross-family check (gemma judging gemma) -> auto-disabled
    cal_same_family = calibrate_judge(
        ab,
        ba,
        judge,
        ref,
        requested_gamma=0.15,
        judge_family="gemma-4-27b",
        generator_family="gemma-4-e4b",
    )
    assert cal_same_family.cross_family_verified is False
    assert cal_same_family.enabled is False
    assert cal_same_family.effective_gamma == 0.0
