"""
Sectional MIDI & Audio Regenerator.

Performs true bar-range and optional track-scoped regeneration on an existing
MIDI arrangement without replacing the rest of the song or silently falling
back to unrelated defaults (e.g. trap_soul / 87 BPM).
"""

from __future__ import annotations

import json
import math
import random
import re
from datetime import datetime
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple

import mido

from ..arranger import Arrangement, SECTION_CONFIGS, SectionType, SongSection
from ..prompt_parser import ParsedPrompt, PromptParser
from ..utils import ScaleType, TICKS_PER_BEAT, get_scale_notes, normalize_genre

ProgressCallback = Callable[[str, float, str], None]

_ETHIOPIAN_GENRES = {"ethiopian", "ethio_jazz", "ethiopian_traditional", "eskista"}

_AUTO_GENRE_VALUES = {
    "",
    "auto",
    "auto-detect",
    "auto_detect",
    "auto (from prompt)",
    "auto_from_prompt",
}

_SCALE_NAME_MAP: Dict[str, ScaleType] = {
    "major": ScaleType.MAJOR,
    "maj": ScaleType.MAJOR,
    "minor": ScaleType.MINOR,
    "min": ScaleType.MINOR,
    "m": ScaleType.MINOR,
    "dorian": ScaleType.DORIAN,
    "phrygian": ScaleType.PHRYGIAN,
    "lydian": ScaleType.LYDIAN,
    "mixolydian": ScaleType.MIXOLYDIAN,
    "locrian": ScaleType.LOCRIAN,
    "harmonic_minor": ScaleType.HARMONIC_MINOR,
    "harmonicminor": ScaleType.HARMONIC_MINOR,
    "melodic_minor": ScaleType.MELODIC_MINOR,
    "melodicminor": ScaleType.MELODIC_MINOR,
    "pentatonic_major": ScaleType.PENTATONIC_MAJOR,
    "pentatonicmajor": ScaleType.PENTATONIC_MAJOR,
    "pentatonic_minor": ScaleType.PENTATONIC_MINOR,
    "pentatonicminor": ScaleType.PENTATONIC_MINOR,
    "pentatonic": ScaleType.PENTATONIC_MINOR,
    "blues": ScaleType.BLUES,
    "tizita": ScaleType.TIZITA_MAJOR,
    "tizita_major": ScaleType.TIZITA_MAJOR,
    "tizitamajor": ScaleType.TIZITA_MAJOR,
    "tezeta": ScaleType.TIZITA_MAJOR,
    "ambassel": ScaleType.AMBASSEL,
}

# Canonical filename regex:
#   <genre>_<bpm>bpm_<key><scale>[_regen_bX-Y]_<YYYYMMDD>_<HHMMSS>
_FILENAME_RE = re.compile(
    r"^(?P<genre>[a-z0-9_]+?)_(?P<bpm>\d{2,3})bpm_"
    r"(?P<key>[A-Ga-g](?:sharp|flat|[#b])?)(?P<scale>[A-Za-z_]+?)"
    r"(?:_regen_b\d+-\d+)?(?:_\d{8}_\d{6})?(?:_\d+)?$",
    re.IGNORECASE,
)


def _clean_genre(value: Any) -> str:
    text = str(value).strip() if value is not None else ""
    if text.lower() in _AUTO_GENRE_VALUES:
        return ""
    try:
        return normalize_genre(text)
    except Exception:
        return text.lower().replace(" ", "_").replace("-", "_")


def _positive_bpm(value: Any) -> int:
    try:
        bpm = int(round(float(value)))
        return bpm if 20 <= bpm <= 300 else 0
    except (TypeError, ValueError):
        return 0


def _resolve_scale_type(mode_text: str, fallback: ScaleType = ScaleType.MINOR) -> ScaleType:
    key = (mode_text or "").strip().lower().replace(" ", "_").replace("-", "_")
    if key in _SCALE_NAME_MAP:
        return _SCALE_NAME_MAP[key]
    for candidate_name, scale in _SCALE_NAME_MAP.items():
        if candidate_name and candidate_name in key:
            return scale
    return fallback


def _normalize_key_token(raw_key: str) -> str:
    token = (raw_key or "").strip()
    if not token:
        return ""
    token = re.sub(r"sharp$", "#", token, flags=re.IGNORECASE)
    token = re.sub(r"flat$", "b", token, flags=re.IGNORECASE)
    return token[0].upper() + token[1:]


def _parse_context_from_filename(midi_path: Path) -> Dict[str, Any]:
    """Extract genre/bpm/key/mode from canonical Apollo/MUSE MIDI filenames."""
    stem = midi_path.stem
    match = _FILENAME_RE.match(stem)
    if not match:
        return {}

    genre = _clean_genre(match.group("genre"))
    bpm = _positive_bpm(match.group("bpm"))
    key = _normalize_key_token(match.group("key"))
    raw_scale = (match.group("scale") or "").strip().lower()
    mode = ""
    if raw_scale:
        scale_key = raw_scale.replace("-", "_")
        if scale_key in _SCALE_NAME_MAP:
            mode = _SCALE_NAME_MAP[scale_key].name.lower()
        else:
            mode = raw_scale

    ctx: Dict[str, Any] = {}
    if genre:
        ctx["genre"] = genre
    if bpm > 0:
        ctx["bpm"] = bpm
    if key:
        ctx["key"] = key
    if mode:
        ctx["mode"] = mode
    return ctx


def _find_project_metadata_entry(midi_path: Path) -> Optional[Dict[str, Any]]:
    """Find matching entry in sibling project_metadata.json (current + generation_history)."""
    meta_file = midi_path.parent / "project_metadata.json"
    if not meta_file.exists() or not meta_file.is_file():
        return None

    try:
        data = json.loads(meta_file.read_text(encoding="utf-8"))
    except Exception:
        return None

    if not isinstance(data, dict):
        return None

    target_name = midi_path.name.lower()

    def _matches(entry: Any) -> bool:
        if not isinstance(entry, dict):
            return False
        outputs = entry.get("outputs")
        if not isinstance(outputs, dict):
            return False
        midi_val = str(outputs.get("midi") or "").strip()
        return bool(midi_val) and Path(midi_val).name.lower() == target_name

    current = data.get("current")
    if _matches(current):
        return current  # type: ignore[return-value]

    for hist_key in ("generation_history", "history"):
        history = data.get(hist_key)
        if isinstance(history, list):
            for entry in reversed(history):
                if _matches(entry):
                    return entry  # type: ignore[return-value]

    return None


def _read_render_report(midi_path: Path) -> Optional[Dict[str, Any]]:
    report_path = midi_path.with_name(f"{midi_path.stem}_render_report.json")
    if not report_path.exists() or not report_path.is_file():
        return None
    try:
        data = json.loads(report_path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else None
    except Exception:
        return None


def _inspect_midi_timing(midi_file: mido.MidiFile) -> Dict[str, Any]:
    """Extract BPM, time signature, ticks_per_bar, and total bars from a MidiFile."""
    tpb = int(midi_file.ticks_per_beat or TICKS_PER_BEAT)
    tempo_us = 500000  # 120 BPM default
    found_tempo = False
    ts_num = 4
    ts_den = 4
    found_ts = False
    max_tick = 0

    for track in midi_file.tracks:
        abs_tick = 0
        for msg in track:
            abs_tick += int(msg.time)
            if msg.type == "set_tempo" and not found_tempo:
                tempo_us = int(msg.tempo)
                found_tempo = True
            elif msg.type == "time_signature" and not found_ts:
                ts_num = int(msg.numerator)
                ts_den = int(msg.denominator)
                found_ts = True
        if abs_tick > max_tick:
            max_tick = abs_tick

    bpm = int(round(60_000_000.0 / max(1, tempo_us)))
    ticks_per_bar = max(1, int(round(tpb * ts_num * (4.0 / max(1, ts_den)))))
    total_bars = max(1, int(math.ceil(max_tick / float(ticks_per_bar))))

    return {
        "ticks_per_beat": tpb,
        "bpm": bpm,
        "time_signature": (ts_num, ts_den),
        "ticks_per_bar": ticks_per_bar,
        "total_ticks": max_tick,
        "total_bars": total_bars,
    }


def infer_song_context_from_midi(source_midi: str | Path) -> Dict[str, Any]:
    """Recover authoritative song context (prompt, genre, bpm, key, mode, soundfont)
    from an existing MIDI file and its sibling metadata/render report.
    """
    midi_path = Path(source_midi)
    ctx: Dict[str, Any] = {
        "source_midi": str(midi_path),
        "prompt": "",
        "genre": "",
        "bpm": 0,
        "key": "",
        "mode": "",
        "soundfont": "",
        "instrument_patches": [],
        "instruments_used": [],
        "total_bars": 0,
        "time_signature": (4, 4),
    }

    if not midi_path.exists() or not midi_path.is_file():
        return ctx

    # 1. project_metadata.json (highest fidelity: preserves original user prompt + parsed context)
    meta_entry = _find_project_metadata_entry(midi_path)
    if meta_entry:
        prompt_val = str(meta_entry.get("prompt") or "").strip()
        if prompt_val:
            ctx["prompt"] = prompt_val
        parsed = meta_entry.get("parsed")
        if isinstance(parsed, dict):
            g = _clean_genre(parsed.get("genre"))
            if g:
                ctx["genre"] = g
            b = _positive_bpm(parsed.get("bpm"))
            if b:
                ctx["bpm"] = b
            k = _normalize_key_token(str(parsed.get("key") or ""))
            if k:
                ctx["key"] = k
            m = str(parsed.get("scale") or parsed.get("mode") or "").strip().lower()
            if m:
                ctx["mode"] = m
        outputs = meta_entry.get("outputs")
        if isinstance(outputs, dict):
            if isinstance(outputs.get("instrument_patches"), list):
                ctx["instrument_patches"] = outputs["instrument_patches"]
            if isinstance(outputs.get("instruments_used"), list):
                ctx["instruments_used"] = outputs["instruments_used"]

    # 2. Sibling *_render_report.json (authoritative even when project_metadata.json was pruned)
    report = _read_render_report(midi_path)
    if report:
        prompt_meta = report.get("prompt_meta")
        if not isinstance(prompt_meta, dict):
            prompt_meta = {}
        if not ctx["genre"]:
            ctx["genre"] = _clean_genre(
                report.get("genre_normalized") or prompt_meta.get("genre")
            )
        if not ctx["bpm"]:
            ctx["bpm"] = _positive_bpm(prompt_meta.get("bpm"))
        if not ctx["key"]:
            ctx["key"] = _normalize_key_token(str(prompt_meta.get("key") or ""))
        if not ctx["soundfont"]:
            sf = str(report.get("soundfont_path") or "").strip()
            if sf:
                ctx["soundfont"] = sf
        if not ctx["instrument_patches"] and isinstance(report.get("instrument_patches"), list):
            ctx["instrument_patches"] = report["instrument_patches"]

    # 3. Canonical filename pattern (<genre>_<bpm>bpm_<key><scale>_...)
    fn_ctx = _parse_context_from_filename(midi_path)
    if not ctx["genre"] and fn_ctx.get("genre"):
        ctx["genre"] = fn_ctx["genre"]
    if not ctx["bpm"] and fn_ctx.get("bpm"):
        ctx["bpm"] = fn_ctx["bpm"]
    if not ctx["key"] and fn_ctx.get("key"):
        ctx["key"] = fn_ctx["key"]
    if not ctx["mode"] and fn_ctx.get("mode"):
        ctx["mode"] = fn_ctx["mode"]

    # 4. Direct MIDI file inspection (always authoritative for actual tempo/bars/time signature)
    try:
        mf = mido.MidiFile(str(midi_path))
        timing = _inspect_midi_timing(mf)
        ctx["total_bars"] = timing["total_bars"]
        ctx["time_signature"] = timing["time_signature"]
        if not ctx["bpm"]:
            ctx["bpm"] = timing["bpm"]
    except Exception:
        pass

    return ctx


# =============================================================================
# TRACK CLASSIFICATION & MATCHING
# =============================================================================

_INSTRUMENT_KEYWORDS = (
    "krar",
    "washint",
    "masenqo",
    "begena",
    "kebero",
    "rhodes",
    "piano",
    "clavinet",
    "clav",
    "organ",
    "moog",
    "808",
    "sub",
    "synth_bass",
    "bass",
    "drum",
    "perc",
    "kit",
    "hihat",
    "guitar",
    "violin",
    "cello",
    "string",
    "brass",
    "horn",
    "trumpet",
    "sax",
    "flute",
    "pad",
    "choir",
    "lead",
    "melody",
    "chord",
    "key",
    "synth",
)


def _extract_track_profile(track: mido.MidiTrack) -> Dict[str, Any]:
    """Summarize a MIDI track's name, channel, program, note count, and semantic role."""
    name = (track.name or "").strip()
    lowered = name.lower()
    channels: Dict[int, int] = {}
    programs: List[int] = []
    note_count = 0

    for msg in track:
        if msg.type == "program_change":
            programs.append(int(msg.program))
            channels.setdefault(int(msg.channel), 0)
        elif msg.type == "note_on" and msg.velocity > 0:
            note_count += 1
            ch = int(msg.channel)
            channels[ch] = channels.get(ch, 0) + 1

    primary_channel = max(channels.items(), key=lambda kv: kv[1])[0] if channels else 0
    primary_program = programs[0] if programs else None

    is_drum = (
        primary_channel == 9
        or any(k in lowered for k in ("drum", "perc", "kebero", "kit", "hat", "snare", "kick"))
    )
    if is_drum:
        role = "drums"
    elif any(k in lowered for k in ("bass", "808", "sub")) or (
        primary_program is not None and 32 <= primary_program <= 39
    ):
        role = "bass"
    elif any(k in lowered for k in ("key", "rhodes", "piano", "chord", "organ", "clav", "pad", "ep")) or (
        primary_program is not None and (0 <= primary_program <= 23 or 88 <= primary_program <= 95)
    ):
        role = "chords"
    elif any(k in lowered for k in ("string", "brass", "horn", "orchestra", "choir")) or (
        primary_program is not None and 40 <= primary_program <= 63
    ):
        role = "strings_brass"
    else:
        role = "melody"

    keywords = [kw for kw in _INSTRUMENT_KEYWORDS if kw in lowered]

    return {
        "name": name,
        "lowered": lowered,
        "channel": primary_channel,
        "program": primary_program,
        "note_count": note_count,
        "role": role,
        "keywords": keywords,
    }


def _normalize_track_token(text: str) -> str:
    return re.sub(r"[\s\-]+", "_", (text or "").strip().lower()).strip("_")


def _track_matches_filter(profile: Dict[str, Any], target_tracks: Sequence[str]) -> bool:
    """Return True if a track should be regenerated given target_tracks (empty = all).

    Supports both raw MIDI track names (e.g. ``"Lead: krar [plucked_rhythmic_motif]"``),
    role tokens (``"drums"``, ``"bass"``, ``"keys"``, ``"melody"``), and JUCE display
    names produced by ``ProjectState::parseImportedTrackIdentity`` such as
    ``"Krar (Lead)"``, ``"Washint (Lead)"``, ``"Rhodes (Keys)"``, or ``"Electric Piano (Keys)"``.
    """
    if not target_tracks:
        return True
    name_low = profile["lowered"]
    name_norm = _normalize_track_token(name_low)
    role = profile["role"]
    keywords = set(profile["keywords"])

    _ALIAS_EXPANSIONS: Dict[str, Tuple[str, ...]] = {
        "electric_piano": ("epiano", "e_piano", "rhodes", "electric_piano"),
        "808_bass": ("808", "sub", "bass"),
        "synth_bass": ("synth_bass", "bass"),
        "synth_lead": ("synth_lead", "synth", "lead"),
    }

    def _matches_single(token: str) -> bool:
        if not token:
            return False
        token_norm = _normalize_track_token(token)
        if token == name_low or token in name_low or name_low in token:
            return True
        if token_norm and (token_norm == name_norm or token_norm in name_norm or name_norm in token_norm):
            return True
        if token == role or token_norm == role or token in keywords or token_norm in keywords:
            return True
        for expanded in _ALIAS_EXPANSIONS.get(token_norm, ()):
            if expanded in name_norm or expanded in keywords:
                return True
        # Role alias matching (only when token itself is a generic role/category)
        if token_norm in ("keys", "chords", "pad") and role == "chords":
            return True
        if token_norm in ("lead", "melody") and role == "melody":
            return True
        if token_norm in ("drums", "drum", "percussion", "perc", "kebero") and role == "drums":
            return True
        if token_norm in ("bass", "sub") and role == "bass":
            return True
        return False

    for raw in target_tracks:
        token = str(raw or "").strip().lower()
        if not token or token == "all":
            return True
        if _matches_single(token):
            return True

        # Handle JUCE prettified "Instrument (Role)" format, e.g. "Krar (Lead)", "Rhodes (Keys)".
        # Match against the specific instrument name first so "Krar (Lead)" does NOT match
        # sibling lead tracks like "Washint (Lead)" or "Masenqo (Lead)".
        paren_match = re.match(r"^(.*?)\s*\(([^)]+)\)\s*$", token)
        if paren_match:
            primary = paren_match.group(1).strip()
            paren_role = paren_match.group(2).strip()
            if primary and _matches_single(primary):
                return True
            if (not primary or re.match(r"^track\s*\d+$", primary)) and _matches_single(paren_role):
                return True
    return False


# =============================================================================
# MIDI EVENT EXTRACTION & SPLICING
# =============================================================================

def _extract_notes_and_controls(
    track: mido.MidiTrack,
) -> Tuple[List[Tuple[int, int, int, int, int]], List[Tuple[int, mido.Message | mido.MetaMessage]]]:
    """Split a track into paired notes (start, end, channel, note, velocity) and non-note events."""
    notes: List[Tuple[int, int, int, int, int]] = []
    controls: List[Tuple[int, mido.Message | mido.MetaMessage]] = []
    active: Dict[Tuple[int, int], List[Tuple[int, int]]] = {}

    abs_tick = 0
    for msg in track:
        abs_tick += int(msg.time)
        if msg.type == "end_of_track":
            continue
        if msg.type == "note_on" and msg.velocity > 0:
            key = (int(msg.channel), int(msg.note))
            active.setdefault(key, []).append((abs_tick, int(msg.velocity)))
        elif msg.type == "note_off" or (msg.type == "note_on" and msg.velocity == 0):
            key = (int(msg.channel), int(msg.note))
            stack = active.get(key)
            if stack:
                start_t, vel = stack.pop(0)
                end_t = max(start_t + 1, abs_tick)
                notes.append((start_t, end_t, key[0], key[1], vel))
        else:
            controls.append((abs_tick, msg.copy(time=0)))

    # Close any unclosed notes defensively
    for (ch, note_num), stack in active.items():
        for start_t, vel in stack:
            notes.append((start_t, start_t + TICKS_PER_BEAT // 2, ch, note_num, vel))

    notes.sort(key=lambda n: (n[0], n[3]))
    return notes, controls


def _build_track_from_events(
    notes: Sequence[Tuple[int, int, int, int, int]],
    controls: Sequence[Tuple[int, mido.Message | mido.MetaMessage]],
) -> mido.MidiTrack:
    """Reassemble a valid delta-timed mido.MidiTrack from absolute-tick notes and control events."""
    # Sort order at identical ticks: meta/program/control (0) -> note_off (1) -> note_on (2)
    timeline: List[Tuple[int, int, int, mido.Message | mido.MetaMessage]] = []
    seq = 0
    for tick, msg in controls:
        msg_type = getattr(msg, "type", "")
        priority = 0 if getattr(msg, "is_meta", False) or msg_type == "program_change" else 1
        timeline.append((max(0, int(tick)), priority, seq, msg.copy(time=0)))
        seq += 1

    for start_t, end_t, ch, note_num, vel in notes:
        s = max(0, int(start_t))
        e = max(s + 1, int(end_t))
        c = max(0, min(15, int(ch)))
        n = max(0, min(127, int(note_num)))
        v = max(1, min(127, int(vel)))
        timeline.append((s, 3, seq, mido.Message("note_on", channel=c, note=n, velocity=v, time=0)))
        seq += 1
        timeline.append((e, 2, seq, mido.Message("note_off", channel=c, note=n, velocity=0, time=0)))
        seq += 1

    timeline.sort(key=lambda item: (item[0], item[1], item[2]))

    out_track = mido.MidiTrack()
    prev_tick = 0
    for abs_tick, _prio, _seq, msg in timeline:
        delta = max(0, abs_tick - prev_tick)
        out_track.append(msg.copy(time=delta))
        prev_tick = abs_tick

    out_track.append(mido.MetaMessage("end_of_track", time=0))
    return out_track


def _create_scale_locked_variation(
    source_notes: Sequence[Tuple[int, int, int, int, int]],
    start_tick: int,
    end_tick: int,
    channel: int,
    is_drum: bool,
    key: str,
    scale_type: ScaleType,
    rng: random.Random,
    ticks_per_beat: int,
) -> List[Tuple[int, int, int, int, int]]:
    """Fallback variation generator if a custom track has no matching candidate track."""
    window_len = max(1, end_tick - start_tick)
    window_notes = [n for n in source_notes if start_tick <= n[0] < end_tick]
    if not window_notes and source_notes:
        # Borrow motif from an earlier bar window of the same track
        earliest = source_notes[0][0]
        window_notes = [
            (
                start_tick + ((n[0] - earliest) % window_len),
                min(end_tick, start_tick + ((n[0] - earliest) % window_len) + max(1, n[1] - n[0])),
                channel,
                n[3],
                n[4],
            )
            for n in source_notes
            if n[0] < earliest + window_len
        ]

    if not window_notes:
        return []

    if is_drum:
        step = max(1, ticks_per_beat // 4)
        varied: List[Tuple[int, int, int, int, int]] = []
        for s, e, _ch, pitch, vel in window_notes:
            shift = rng.choice([-step, 0, 0, step])
            ns = max(start_tick, min(end_tick - 1, s + shift))
            ne = min(end_tick, max(ns + 1, ns + (e - s)))
            nv = max(35, min(127, vel + rng.randint(-12, 12)))
            varied.append((ns, ne, channel, pitch, nv))
        return varied

    scale_notes = sorted(set(get_scale_notes(key or "C", scale_type, octave=1, num_octaves=7)))
    if not scale_notes:
        scale_notes = list(range(36, 96))

    step = max(1, ticks_per_beat // 2)
    varied = []
    for s, e, _ch, pitch, vel in window_notes:
        nearest_idx = min(range(len(scale_notes)), key=lambda idx: abs(scale_notes[idx] - pitch))
        degree_shift = rng.choice([-2, -1, 0, 1, 2])
        new_idx = max(0, min(len(scale_notes) - 1, nearest_idx + degree_shift))
        new_pitch = scale_notes[new_idx]
        time_shift = rng.choice([-step // 2, 0, 0, step // 2])
        ns = max(start_tick, min(end_tick - 1, s + time_shift))
        ne = min(end_tick, max(ns + 1, ns + (e - s)))
        nv = max(40, min(122, vel + rng.randint(-10, 12)))
        varied.append((ns, ne, channel, new_pitch, nv))
    return varied


def _select_candidate_track_for_source(
    src_profile: Dict[str, Any],
    candidate_entries: List[Tuple[Dict[str, Any], List[Tuple[int, int, int, int, int]]]],
    used_candidate_indices: set[int],
) -> Optional[Tuple[int, List[Tuple[int, int, int, int, int]]]]:
    """Match a source track to the best non-empty candidate track."""
    best_idx: Optional[int] = None
    best_score = -1

    src_keywords = set(src_profile["keywords"])
    src_role = src_profile["role"]
    src_prog = src_profile["program"]

    for idx, (cand_profile, cand_notes) in enumerate(candidate_entries):
        if not cand_notes:
            continue

        # Never cross drums <-> pitched melodic tracks
        if (src_role == "drums") != (cand_profile["role"] == "drums"):
            continue

        score = 0
        cand_keywords = set(cand_profile["keywords"])
        shared_kw = src_keywords & cand_keywords
        if shared_kw:
            score += 100 + 25 * len(shared_kw)
        if src_prog is not None and cand_profile["program"] == src_prog:
            score += 60
        if src_role == cand_profile["role"]:
            score += 40
        elif src_role in ("melody", "chords", "strings_brass") and cand_profile["role"] in (
            "melody",
            "chords",
            "strings_brass",
        ):
            score += 10
        else:
            continue

        if idx not in used_candidate_indices:
            score += 15

        if score > best_score:
            best_score = score
            best_idx = idx

    if best_idx is None:
        return None
    used_candidate_indices.add(best_idx)
    return best_idx, candidate_entries[best_idx][1]


def splice_section_into_midi(
    source_midi: mido.MidiFile,
    candidate_midi: mido.MidiFile,
    start_bar: int,
    end_bar: int,
    target_tracks: Sequence[str] = (),
    key: str = "C",
    scale_type: ScaleType = ScaleType.MINOR,
    seed: int = 0,
) -> mido.MidiFile:
    """Splice freshly generated candidate MIDI into `[start_bar, end_bar)` of `source_midi`.

    Guarantees:
    - Exact track count, track names, MIDI channels, program changes, and meta track preserved.
    - All notes outside `[start_tick, end_tick)` preserved bit-for-bit.
    - Notes crossing `start_tick` are cleanly terminated at `start_tick` (no stuck notes).
    - Non-target tracks are completely untouched when `target_tracks` is non-empty.
    """
    timing = _inspect_midi_timing(source_midi)
    src_tpb = timing["ticks_per_beat"]
    ticks_per_bar = timing["ticks_per_bar"]
    start_tick = max(0, int(start_bar)) * ticks_per_bar
    end_tick = max(start_bar + 1, int(end_bar)) * ticks_per_bar
    section_ticks = end_tick - start_tick

    cand_tpb = int(candidate_midi.ticks_per_beat or src_tpb)
    tick_scale = float(src_tpb) / float(max(1, cand_tpb))

    candidate_entries: List[Tuple[Dict[str, Any], List[Tuple[int, int, int, int, int]]]] = []
    for cand_track in candidate_midi.tracks:
        profile = _extract_track_profile(cand_track)
        if profile["note_count"] == 0:
            continue
        raw_notes, _ = _extract_notes_and_controls(cand_track)
        scaled_notes: List[Tuple[int, int, int, int, int]] = []
        for s, e, ch, pitch, vel in raw_notes:
            ss = int(round(s * tick_scale))
            ee = int(round(e * tick_scale))
            if ss >= section_ticks:
                continue
            ee = min(section_ticks, max(ss + 1, ee))
            scaled_notes.append((ss, ee, ch, pitch, vel))
        if scaled_notes:
            candidate_entries.append((profile, scaled_notes))

    rng = random.Random(seed)
    used_candidates: set[int] = set()

    out_midi = mido.MidiFile(type=source_midi.type, ticks_per_beat=src_tpb)

    for track in source_midi.tracks:
        profile = _extract_track_profile(track)
        if profile["note_count"] == 0 or not _track_matches_filter(profile, target_tracks):
            # Meta track or non-target track: copy verbatim
            out_midi.tracks.append(track.copy())
            continue

        src_notes, src_controls = _extract_notes_and_controls(track)
        target_ch = profile["channel"]

        # Keep all notes outside [start_tick, end_tick); clamp boundary-crossing notes at start_tick
        kept_notes: List[Tuple[int, int, int, int, int]] = []
        for s, e, ch, pitch, vel in src_notes:
            if s < start_tick:
                clamped_e = min(e, start_tick) if e > start_tick else e
                if clamped_e > s:
                    kept_notes.append((s, clamped_e, ch, pitch, vel))
            elif s >= end_tick:
                kept_notes.append((s, e, ch, pitch, vel))
            # Notes with start_tick <= s < end_tick are replaced

        matched = _select_candidate_track_for_source(profile, candidate_entries, used_candidates)
        if matched is not None:
            _cand_idx, cand_notes = matched
            injected_notes = [
                (
                    start_tick + s,
                    min(end_tick, max(start_tick + s + 1, start_tick + e)),
                    target_ch,
                    pitch,
                    vel,
                )
                for (s, e, _ch, pitch, vel) in cand_notes
            ]
        else:
            injected_notes = _create_scale_locked_variation(
                source_notes=src_notes,
                start_tick=start_tick,
                end_tick=end_tick,
                channel=target_ch,
                is_drum=(profile["role"] == "drums"),
                key=key,
                scale_type=scale_type,
                rng=rng,
                ticks_per_beat=src_tpb,
            )

        merged_notes = kept_notes + injected_notes
        merged_notes.sort(key=lambda n: (n[0], n[3]))
        out_midi.tracks.append(_build_track_from_events(merged_notes, src_controls))

    return out_midi


# =============================================================================
# FULL SECTION REGENERATION PIPELINE
# =============================================================================

def _choose_section_type(start_bar: int, end_bar: int, total_bars: int) -> SectionType:
    """Pick an appropriate section energy profile for the highlighted bar window."""
    if total_bars <= 0:
        return SectionType.CHORUS
    if start_bar == 0 and end_bar <= max(4, total_bars // 4):
        return SectionType.VERSE
    if end_bar >= total_bars and start_bar >= max(4, (total_bars * 3) // 4):
        return SectionType.OUTRO
    # Middle section (e.g. Chorus / Hook / Drop): full musical energy with melody + chords + bass + drums
    return SectionType.CHORUS


def _generate_candidate_section_midi(
    parsed: ParsedPrompt,
    section_bars: int,
    section_type: SectionType,
    time_signature: Tuple[int, int],
    seed: int,
) -> mido.MidiFile:
    """Generate fresh candidate MIDI material for `section_bars` bars in the song's exact style."""
    from ..midi_generator import MidiGenerator

    random.seed(seed)
    try:
        import numpy as np  # type: ignore

        np.random.seed(seed % (2**32))
    except Exception:
        pass

    ts_num, ts_den = time_signature
    ticks_per_bar = max(1, int(round(TICKS_PER_BEAT * ts_num * (4.0 / max(1, ts_den)))))
    total_ticks = max(1, section_bars) * ticks_per_bar

    section_cfg = SECTION_CONFIGS.get(section_type, SECTION_CONFIGS[SectionType.CHORUS])
    section = SongSection(
        section_type=section_type,
        start_tick=0,
        end_tick=total_ticks,
        bars=section_bars,
        config=section_cfg,
        variation_seed=seed,
        pattern_variation=abs(seed) % 4,
    )
    arrangement = Arrangement(
        sections=[section],
        total_bars=section_bars,
        total_ticks=total_ticks,
        bpm=float(parsed.bpm),
        time_signature=time_signature,
    )

    midi_gen = MidiGenerator()
    candidate_midi = midi_gen.generate(arrangement, parsed)

    # For Ethiopian-family genres, also run OfflineConductor so authentic Krar / Washint /
    # Masenqo / Kebero agent performances are available for matching & splicing.
    if normalize_genre(parsed.genre) in _ETHIOPIAN_GENRES:
        try:
            from ..agents import OfflineConductor

            conductor = OfflineConductor()
            style_intel = conductor.research_style(parsed)
            create_score_from_arr = getattr(conductor, "create_score_from_arrangement", None)
            if callable(create_score_from_arr):
                score: Any = create_score_from_arr(arrangement, parsed, style_intel)
            else:
                score = conductor.create_score(parsed, style_intel)
            ensemble = conductor.assemble_ensemble(parsed, style_intel)
            performances = conductor.conduct_performance(score, ensemble)
            if performances:
                _append_agent_performances(
                    candidate_midi,
                    performances,
                    total_ticks,
                    ticks_per_bar=ticks_per_bar,
                )
        except Exception:
            pass

    return candidate_midi


_AGENT_DEFAULT_PROGRAM: Dict[str, Tuple[int, int]] = {
    "krar": (0, 110),
    "masenqo": (2, 111),
    "masinko": (2, 111),
    "washint": (1, 112),
    "begena": (5, 105),
    "kebero": (9, 0),
    "atamo": (9, 0),
}


def _append_agent_performances(
    midi_file: mido.MidiFile,
    performances: Any,
    max_ticks: int,
    ticks_per_bar: int = TICKS_PER_BEAT * 4,
) -> None:
    """Append OfflineConductor agent performances as MIDI tracks for role-matched splicing."""
    if isinstance(performances, dict):
        items = list(performances.items())
    elif isinstance(performances, list):
        items = [(getattr(p, "role", f"agent_{i}"), p) for i, p in enumerate(performances)]
    else:
        return

    bar_ticks = max(1, int(ticks_per_bar))

    for role_name, perf in items:
        if isinstance(perf, (list, tuple)):
            raw_notes = perf
        else:
            raw_notes = getattr(perf, "notes", None)
            if raw_notes is None and isinstance(perf, dict):
                raw_notes = perf.get("notes")
        if not raw_notes:
            continue

        agent_name = str(
            getattr(perf, "agent_name", None)
            or (perf.get("agent_name") if isinstance(perf, dict) else None)
            or role_name
        )
        role_low = agent_name.strip().lower()
        default_ch, default_prog = (0, 0)
        for kw, (ch_val, prog_val) in _AGENT_DEFAULT_PROGRAM.items():
            if kw in role_low:
                default_ch, default_prog = (ch_val, prog_val)
                break

        raw_ch = getattr(perf, "channel", None)
        if raw_ch is None and isinstance(perf, dict):
            raw_ch = perf.get("channel", None)
        channel = int(raw_ch) if raw_ch is not None else default_ch

        raw_prog = getattr(perf, "program", None)
        if raw_prog is None and isinstance(perf, dict):
            raw_prog = perf.get("program", None)
        program = int(raw_prog) if raw_prog is not None else default_prog

        parsed_events: List[Tuple[int, int, int, int, int]] = []
        for n in raw_notes:
            if isinstance(n, dict):
                s = int(n.get("start_tick", n.get("tick", 0)))
                d = int(n.get("duration_ticks", n.get("duration", 240)))
                p = int(n.get("pitch", n.get("note", 60)))
                v = int(n.get("velocity", 90))
                ch = int(n.get("channel", channel))
            else:
                s = int(getattr(n, "start_tick", getattr(n, "tick", 0)))
                d = int(getattr(n, "duration_ticks", getattr(n, "duration", 240)))
                p = int(getattr(n, "pitch", getattr(n, "note", 60)))
                v = int(getattr(n, "velocity", 90))
                ch = int(getattr(n, "channel", channel))
            if s >= 0:
                parsed_events.append((s, max(1, d), ch, p, v))

        if not parsed_events:
            continue

        # Prefer notes already in [0, max_ticks); if the agent entered later in a full-song
        # score (e.g. Washint/Kebero entering at Chorus), extract its densest bar-aligned
        # `max_ticks` window and shift it to start at tick 0.
        notes: List[Tuple[int, int, int, int, int]] = [
            (s, min(max_ticks, s + d), ch, p, v)
            for (s, d, ch, p, v) in parsed_events
            if 0 <= s < max_ticks
        ]
        if not notes:
            bar_starts = sorted({(s // bar_ticks) * bar_ticks for s, _, _, _, _ in parsed_events})
            best_start = bar_starts[0]
            best_count = -1
            for cand_start in bar_starts:
                cand_end = cand_start + max_ticks
                count = sum(1 for s, _, _, _, _ in parsed_events if cand_start <= s < cand_end)
                if count > best_count:
                    best_count = count
                    best_start = cand_start
            notes = [
                (s - best_start, min(max_ticks, (s - best_start) + d), ch, p, v)
                for (s, d, ch, p, v) in parsed_events
                if best_start <= s < best_start + max_ticks
            ]

        if not notes:
            continue

        effective_ch = notes[0][2] if default_ch == 9 or notes[0][2] == 9 else channel
        controls: List[Tuple[int, mido.Message | mido.MetaMessage]] = [
            (0, mido.MetaMessage("track_name", name=agent_name, time=0)),
        ]
        if effective_ch != 9:
            controls.append((0, mido.Message("program_change", channel=effective_ch, program=program, time=0)))
        midi_file.tracks.append(_build_track_from_events(notes, controls))


def regenerate_section(
    source_midi_path: str | Path,
    start_bar: int,
    end_bar: int,
    output_dir: str | Path,
    target_tracks: Sequence[str] = (),
    prompt: str = "",
    genre: str = "",
    bpm: int = 0,
    key: str = "",
    mode: str = "",
    seed: Optional[int] = None,
    soundfont_path: str = "",
    render_audio: bool = True,
    progress_callback: Optional[ProgressCallback] = None,
) -> Dict[str, Any]:
    """Regenerate `[start_bar, end_bar)` of `source_midi_path`, splice into the full
    arrangement, optionally render mastered WAV, and persist truthful project metadata.
    """
    def _progress(step: str, pct: float, msg: str) -> None:
        if progress_callback:
            progress_callback(step, pct, msg)

    src_path = Path(source_midi_path)
    if not src_path.exists() or not src_path.is_file():
        raise FileNotFoundError(f"Source MIDI not found for sectional regeneration: {src_path}")

    start_bar = max(0, int(start_bar))
    end_bar = max(start_bar + 1, int(end_bar))

    out_dir = Path(output_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    _progress("parsing", 0.1, "Inspecting source song context...")
    inferred = infer_song_context_from_midi(src_path)

    source_midi = mido.MidiFile(str(src_path))
    timing = _inspect_midi_timing(source_midi)

    resolved_genre = _clean_genre(genre) or inferred["genre"]
    if not resolved_genre and "ethiopian" in src_path.stem.lower():
        resolved_genre = "ethiopian"
    resolved_bpm = _positive_bpm(bpm) or inferred["bpm"] or timing["bpm"] or 120
    resolved_key = _normalize_key_token(key) or inferred["key"] or "C"
    resolved_mode = (mode or "").strip().lower() or inferred["mode"] or "minor"
    resolved_prompt = (prompt or "").strip() or inferred["prompt"]

    if not resolved_prompt:
        parts = []
        if resolved_genre:
            parts.append(resolved_genre.replace("_", " "))
        if resolved_bpm:
            parts.append(f"{resolved_bpm} bpm")
        if resolved_key:
            parts.append(f"in {resolved_key} {resolved_mode}".strip())
        resolved_prompt = " ".join(parts).strip() or "regenerate section"

    parser = PromptParser()
    parsed = parser.parse(resolved_prompt)
    if resolved_genre:
        parsed.genre = normalize_genre(resolved_genre)
        parsed._apply_genre_intelligence()
    else:
        resolved_genre = normalize_genre(parsed.genre)

    parsed.bpm = float(resolved_bpm)
    parsed.key = resolved_key
    parsed.scale_type = _resolve_scale_type(resolved_mode, fallback=parsed.scale_type)
    parsed.time_signature = timing["time_signature"]

    section_bars = max(1, int(end_bar) - int(start_bar))
    beats_per_bar = timing["time_signature"][0]
    parsed.target_bars = section_bars
    parsed.target_duration_seconds = (section_bars * beats_per_bar * 60.0) / max(30.0, float(resolved_bpm))

    if seed is None:
        import time

        seed = int(time.time() * 1000) % (2**31)

    _progress(
        "arranging",
        0.25,
        f"Regenerating bars {start_bar + 1}-{end_bar} ({parsed.genre} @ {resolved_bpm} BPM in {resolved_key} {parsed.scale_type.name.lower()})...",
    )
    section_type = _choose_section_type(start_bar, end_bar, timing["total_bars"])
    candidate_midi = _generate_candidate_section_midi(
        parsed=parsed,
        section_bars=section_bars,
        section_type=section_type,
        time_signature=timing["time_signature"],
        seed=seed,
    )

    _progress("generating_midi", 0.5, "Splicing regenerated section into arrangement...")
    spliced_midi = splice_section_into_midi(
        source_midi=source_midi,
        candidate_midi=candidate_midi,
        start_bar=start_bar,
        end_bar=end_bar,
        target_tracks=target_tracks,
        key=resolved_key,
        scale_type=parsed.scale_type,
        seed=seed,
    )

    timestamp = datetime.now().strftime("%Y%m%d_%H%M%S")
    safe_key = resolved_key.replace("#", "sharp").replace("b", "flat")
    scale_label = parsed.scale_type.name.lower()
    base_name = f"{parsed.genre}_{resolved_bpm}bpm_{safe_key}{scale_label}_regen_b{start_bar + 1}-{end_bar}_{timestamp}"
    project_name = base_name
    suffix = 2
    while (out_dir / f"{project_name}.mid").exists():
        project_name = f"{base_name}_{suffix}"
        suffix += 1
    out_midi_path = out_dir / f"{project_name}.mid"
    spliced_midi.save(str(out_midi_path))

    results: Dict[str, Any] = {
        "midi": str(out_midi_path),
        "audio": "",
        "bpm": resolved_bpm,
        "key": resolved_key,
        "genre": parsed.genre,
        "sections": [
            {
                "name": f"regen_bars_{start_bar + 1}_{end_bar}",
                "bars": section_bars,
            }
        ],
        "samples": [],
        "instruments_used": inferred.get("instruments_used", []),
        "instrument_patches": inferred.get("instrument_patches", []),
        "render_report": "",
        "regeneration": {
            "source_midi": str(src_path),
            "start_bar": start_bar,
            "end_bar": end_bar,
            "tracks": list(target_tracks),
            "total_bars": max(timing["total_bars"], end_bar),
        },
    }

    if render_audio:
        _progress("rendering_audio", 0.75, "Rendering updated arrangement to mastered audio...")
        effective_sf = (soundfont_path or "").strip() or inferred.get("soundfont", "") or ""
        if effective_sf and not Path(effective_sf).exists():
            # Try resolving relative to repo root
            repo_sf = Path(__file__).resolve().parent.parent.parent / effective_sf
            if repo_sf.exists():
                effective_sf = str(repo_sf)
            else:
                effective_sf = ""
        if not effective_sf:
            default_sf = Path(__file__).resolve().parent.parent.parent / "assets" / "soundfonts" / "FluidR3_GM.sf2"
            if default_sf.exists():
                effective_sf = str(default_sf)

        try:
            from ..audio_renderer import AudioRenderer

            renderer = AudioRenderer(
                soundfont_path=effective_sf or None,
                genre=parsed.genre,
                mood=parsed.mood,
                parsed_instruments=list(parsed.instruments) + list(parsed.drum_elements),
                prefer_ethiopian_samples=(parsed.genre in _ETHIOPIAN_GENRES),
            )
            out_wav_path = out_dir / f"{project_name}.wav"
            if renderer.render_midi_file(str(out_midi_path), str(out_wav_path), parsed) and out_wav_path.exists():
                results["audio"] = str(out_wav_path)
            report = renderer.get_last_render_report() if hasattr(renderer, "get_last_render_report") else None
            if isinstance(report, dict):
                if not str(report.get("genre_normalized") or "").strip():
                    report["genre_normalized"] = parsed.genre
                if not isinstance(report.get("prompt_meta"), dict):
                    report["prompt_meta"] = {}
                report["prompt_meta"].setdefault("genre", parsed.genre)
                report["prompt_meta"].setdefault("bpm", resolved_bpm)
                report["prompt_meta"].setdefault("key", resolved_key)
                report_path = out_dir / f"{project_name}_render_report.json"
                report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
                results["render_report"] = str(report_path)
        except Exception:
            # Keep spliced MIDI available even if audio rendering encounters an error
            pass

    # Persist truthful project metadata so subsequent loads & regenerations retain exact song context
    try:
        import sys

        repo_root = str(Path(__file__).resolve().parent.parent.parent)
        if repo_root not in sys.path:
            sys.path.insert(0, repo_root)
        from main import save_project_metadata

        metadata_path = save_project_metadata(
            output_dir=out_dir,
            prompt=resolved_prompt,
            results=results,
            parsed=parsed,
            seed=seed,
        )
        results["project_metadata"] = str(metadata_path)
    except Exception:
        pass

    _progress("complete", 1.0, f"Regenerated bars {start_bar + 1}-{end_bar} complete!")
    return results
