"""Per-track Hybrid Stem Renderer for Apollo.

Combines FluidSynth SoundFont (.sf2/.sf3) rendering for standard GM acoustic &
ensemble tracks with sculpted ``InstrumentPatchV1`` DSP voices (``patch_voice_synth``)
and Ethiopian / custom-sample stems, applying deterministic per-role bus gain
staging so both Hybrid and Procedural-only renders naturally satisfy
``OutputAnalyzer`` spectral and drum-presence targets.
"""

from __future__ import annotations

import logging
import os
import tempfile
from dataclasses import dataclass, field
from typing import Any, Callable, Dict, List, Optional, Tuple

import mido
import numpy as np
from scipy import signal as scipy_signal

from .patch_voice_synth import synthesize_patch_note
from .utils import SAMPLE_RATE

logger = logging.getLogger(__name__)

try:
    import soundfile as sf

    HAS_SOUNDFILE = True
except ImportError:  # pragma: no cover
    HAS_SOUNDFILE = False
    sf = None  # type: ignore


# Ethiopian custom MIDI program numbers (matching midi_generator.py & audio_renderer.py)
ETHIOPIAN_PROGRAMS = frozenset({110, 111, 112, 113})
ETHIOPIAN_TRACK_TOKENS = ("krar", "masenqo", "washint", "begena", "kebero", "atamo")
PATCH_LEAD_TOKENS = ("talkbox", "talk_box", "whine_lead", "clean_whine_lead", "gfunk_lead", "portamento_lead")
PATCH_BASS_TOKENS = ("moog_bass", "moog", "funky_syncopated_bass", "funky_bass", "808", "sub_808", "rolling_808")


@dataclass
class TrackRoute:
    """Routing decision for a single MIDI track."""

    track_index: int
    track_name: str
    role: str  # "drums" | "bass" | "chords" | "lead" | "ethio"
    backend: str  # "fluidsynth" | "patch_voice" | "procedural"
    patch_family: Optional[str] = None
    pattern_hint: Optional[str] = None
    programs: Tuple[int, ...] = ()
    is_drums: bool = False
    note_count: int = 0


@dataclass
class HybridMixProfile:
    """Genre-calibrated relative bus RMS weights and spectral hygiene cutoffs."""

    drums_weight: float = 0.72
    bass_weight: float = 0.70
    chords_weight: float = 0.58
    lead_weight: float = 0.52
    ethio_weight: float = 0.56
    master_lowpass_hz: float = 9500.0
    drum_highpass_hz: float = 35.0
    drum_lowpass_hz: float = 9000.0
    chords_highpass_hz: float = 130.0
    chords_lowpass_hz: float = 4200.0
    lead_highpass_hz: float = 180.0
    lead_lowpass_hz: float = 4800.0
    bass_lowpass_hz: float = 480.0
    bass_sub_boost_db: float = 0.0
    target_peak: float = 0.88


GENRE_HYBRID_PROFILES: Dict[str, HybridMixProfile] = {
    "g_funk": HybridMixProfile(
        drums_weight=1.45,
        bass_weight=0.82,
        chords_weight=0.56,
        lead_weight=0.46,
        master_lowpass_hz=9600.0,
        drum_lowpass_hz=9200.0,
        chords_lowpass_hz=3800.0,
        lead_lowpass_hz=4000.0,
        bass_lowpass_hz=420.0,
        bass_sub_boost_db=2.0,
    ),
    "boom_bap": HybridMixProfile(
        drums_weight=1.48,
        bass_weight=0.72,
        chords_weight=0.60,
        lead_weight=0.45,
        master_lowpass_hz=8800.0,
        drum_lowpass_hz=8400.0,
        chords_lowpass_hz=3400.0,
        lead_lowpass_hz=3600.0,
        bass_lowpass_hz=360.0,
        bass_sub_boost_db=1.5,
    ),
    "ethio_jazz": HybridMixProfile(
        drums_weight=1.30,
        bass_weight=0.45,
        chords_weight=0.68,
        lead_weight=0.60,
        ethio_weight=0.50,
        master_lowpass_hz=8800.0,
        drum_highpass_hz=115.0,
        drum_lowpass_hz=8200.0,
        chords_highpass_hz=160.0,
        chords_lowpass_hz=4200.0,
        lead_highpass_hz=200.0,
        lead_lowpass_hz=4200.0,
        bass_lowpass_hz=400.0,
        bass_sub_boost_db=-6.5,
    ),
    "trap_soul": HybridMixProfile(
        drums_weight=1.32,
        bass_weight=0.78,
        chords_weight=0.64,
        lead_weight=0.48,
        master_lowpass_hz=9800.0,
        drum_lowpass_hz=9600.0,
        chords_lowpass_hz=4200.0,
        lead_lowpass_hz=4400.0,
        bass_lowpass_hz=320.0,
        bass_sub_boost_db=1.5,
    ),
    "house": HybridMixProfile(
        drums_weight=1.65,
        bass_weight=0.74,
        chords_weight=0.60,
        lead_weight=0.50,
        master_lowpass_hz=10800.0,
        drum_lowpass_hz=10400.0,
        chords_lowpass_hz=4800.0,
        lead_lowpass_hz=5000.0,
        bass_lowpass_hz=420.0,
        bass_sub_boost_db=1.0,
    ),
}

DEFAULT_HYBRID_PROFILE = HybridMixProfile()


def _normalize_genre_key(genre: Optional[str]) -> str:
    return str(genre or "").strip().lower().replace("-", "_").replace(" ", "_")


def _extract_hint_from_track_name(name: str) -> Optional[str]:
    if "[" in name and "]" in name:
        start = name.find("[") + 1
        end = name.find("]", start)
        if end > start:
            return name[start:end].strip().lower()
    return None


def _sos_filter(audio: np.ndarray, cutoff_hz: float, sample_rate: int, btype: str = "low", order: int = 2) -> np.ndarray:
    if audio.size < 32 or cutoff_hz <= 0:
        return audio
    nyq = 0.5 * float(sample_rate)
    norm = max(1e-4, min(0.95, float(cutoff_hz) / nyq))
    sos = scipy_signal.butter(order, norm, btype=btype, output="sos")
    if audio.ndim == 2:
        out = np.empty_like(audio, dtype=np.float64)
        for ch in range(audio.shape[1]):
            out[:, ch] = scipy_signal.sosfilt(sos, audio[:, ch])
        return out
    return np.asarray(scipy_signal.sosfilt(sos, audio), dtype=np.float64)


def _apply_low_shelf(audio: np.ndarray, cutoff_hz: float, gain_db: float, sample_rate: int) -> np.ndarray:
    if abs(gain_db) < 0.1 or audio.size < 32:
        return audio
    low = _sos_filter(audio, cutoff_hz, sample_rate, btype="low", order=2)
    scale = (10.0 ** (gain_db / 20.0)) - 1.0
    return audio + low * scale


def compute_musical_end_tick(midi: mido.MidiFile) -> int:
    """Return the last active note tick across all tracks, ignoring padded meta tails."""
    last_note_tick = 0
    for track in midi.tracks:
        tick = 0
        for msg in track:
            tick += msg.time
            if msg.type in ("note_on", "note_off"):
                if tick > last_note_tick:
                    last_note_tick = tick
    return last_note_tick


def classify_midi_tracks(
    midi: mido.MidiFile,
    *,
    genre: Optional[str] = None,
    fluidsynth_available: bool = False,
    custom_drums_loaded: int = 0,
    avoid_instruments: Optional[List[str]] = None,
) -> List[TrackRoute]:
    """Classify each musical MIDI track into FluidSynth, PatchVoice, or Procedural."""
    genre_key = _normalize_genre_key(genre)
    avoid_set = {str(a).strip().lower().replace("-", "_").replace(" ", "_") for a in (avoid_instruments or [])}
    avoid_808 = any("808" in a for a in avoid_set)

    routes: List[TrackRoute] = []
    for idx, track in enumerate(midi.tracks):
        notes = [m for m in track if m.type == "note_on" and m.velocity > 0]
        if not notes:
            continue
        name = str(track.name or f"Track {idx}")
        name_low = name.lower().replace("-", "_").replace(" ", "_")
        hint = _extract_hint_from_track_name(name)
        progs = tuple(dict.fromkeys(int(m.program) for m in track if m.type == "program_change"))
        is_drums = any(getattr(m, "channel", 0) == 9 for m in notes)

        # Role inference
        if is_drums or "drum" in name_low or "kebero" in name_low or "perc" in name_low:
            role = "drums"
        elif any(t in name_low for t in ETHIOPIAN_TRACK_TOKENS) or any(p in ETHIOPIAN_PROGRAMS for p in progs):
            role = "ethio"
        elif "bass" in name_low or "808" in name_low or any(32 <= p <= 39 for p in progs):
            role = "bass"
        elif (
            any(k in name_low for k in ("lead", "melody", "talkbox", "whine", "sax", "brass", "horn", "flute"))
            or any(56 <= p <= 87 for p in progs)
        ):
            role = "lead"
        else:
            role = "chords"

        # Backend & patch selection
        has_ethio_prog = any(p in ETHIOPIAN_PROGRAMS for p in progs)
        has_ethio_token = any(t in name_low for t in ETHIOPIAN_TRACK_TOKENS)
        has_kebero_notes = is_drums and any(m.note in (60, 61, 62, 63, 64, 70) for m in notes) and genre_key in {
            "ethio_jazz",
            "ethiopian",
            "ethiopian_traditional",
            "eskista",
        }

        patch_family: Optional[str] = None
        if has_ethio_prog or has_ethio_token:
            backend = "procedural"
        elif role == "drums":
            if has_kebero_notes and not fluidsynth_available:
                backend = "procedural"
            elif custom_drums_loaded > 0 and genre_key not in {"rock", "classic_rock"}:
                backend = "procedural"
            elif fluidsynth_available:
                # For ethio_jazz we can render acoustic jazz kit via FluidSynth
                # while keeping kebero percussion if split onto its own track.
                backend = "procedural" if "kebero" in name_low else "fluidsynth"
            else:
                backend = "procedural"
        elif any(tok in name_low for tok in PATCH_LEAD_TOKENS) or (
            hint and any(tok in hint for tok in ("whine", "talkbox", "portamento"))
        ):
            backend = "patch_voice"
            if "talkbox" in name_low or (hint and "talkbox" in hint):
                patch_family = "talkbox"
            elif "whine" in name_low or (hint and "whine" in hint):
                patch_family = "whine_lead"
            else:
                patch_family = "talkbox" if "talkbox" in name_low else "whine_lead"
        elif any(tok in name_low for tok in PATCH_BASS_TOKENS) or (
            hint and any(tok in hint for tok in ("moog", "funky", "808"))
        ):
            backend = "patch_voice"
            if ("808" in name_low or (hint and "808" in hint)) and not avoid_808:
                patch_family = "sub_808"
            else:
                patch_family = "moog_bass"
        elif role == "bass" and any(p in (38, 39) for p in progs):
            backend = "patch_voice"
            patch_family = "sub_808" if (genre_key in {"trap", "trap_soul"} and not avoid_808) else "moog_bass"
        elif role == "lead" and genre_key == "g_funk" and any(80 <= p <= 87 for p in progs):
            backend = "patch_voice"
            patch_family = "whine_lead"
        elif fluidsynth_available:
            backend = "fluidsynth"
        else:
            # Pure offline fallback: route Rhodes, Sax, Pads, Synth Leads, and Synth Bass to sculpted patch_voice
            if any(4 <= p <= 7 for p in progs) or "rhodes" in name_low or "electric_piano" in name_low:
                backend = "patch_voice"
                patch_family = "rhodes"
            elif any(64 <= p <= 71 for p in progs) or "sax" in name_low:
                backend = "patch_voice"
                patch_family = "sax"
            elif any(88 <= p <= 95 for p in progs) or "pad" in name_low:
                backend = "patch_voice"
                patch_family = "pad"
            elif any(80 <= p <= 87 for p in progs):
                backend = "patch_voice"
                patch_family = "whine_lead" if genre_key == "g_funk" else "synth"
            else:
                backend = "procedural"

        routes.append(
            TrackRoute(
                track_index=idx,
                track_name=name,
                role=role,
                backend=backend,
                patch_family=patch_family,
                pattern_hint=hint,
                programs=progs,
                is_drums=is_drums,
                note_count=len(notes),
            )
        )
    return routes


def should_use_hybrid_renderer(
    routes: List[TrackRoute],
    *,
    fluidsynth_available: bool,
) -> bool:
    """Return True when tracks span multiple backends or benefit from per-role stem staging."""
    if not routes:
        return False
    backends = {r.backend for r in routes}
    if fluidsynth_available and "fluidsynth" in backends:
        # Use hybrid stem mixing whenever FluidSynth is mixed with patch_voice/procedural
        # OR when we have both drums and melodic tracks to balance cleanly per role.
        if len(backends) > 1:
            return True
        roles = {r.role for r in routes}
        if "drums" in roles and len(roles) >= 2:
            return True
    return False


def _render_subset_with_fluidsynth(
    midi: mido.MidiFile,
    track_indices: List[int],
    *,
    render_fs_fn: Callable[..., bool],
    soundfont_path: str,
    sample_rate: int,
    fluidsynth_executable: Optional[str],
    total_samples: int,
) -> Optional[np.ndarray]:
    """Render a subset of tracks from *midi* using FluidSynth into a stereo float64 array."""
    if not HAS_SOUNDFILE or sf is None:
        return None

    sub = mido.MidiFile(ticks_per_beat=midi.ticks_per_beat)
    # Include tempo / time-signature meta messages from track 0 (and any meta-only track)
    meta_track = mido.MidiTrack()
    if midi.tracks:
        abs_events: List[Tuple[int, mido.MetaMessage]] = []
        tick = 0
        for msg in midi.tracks[0]:
            tick += msg.time
            if msg.is_meta and msg.type in ("set_tempo", "time_signature", "key_signature"):
                abs_events.append((tick, msg.copy(time=0)))
        abs_events.sort(key=lambda x: x[0])
        prev = 0
        for ev_tick, ev_msg in abs_events:
            meta_track.append(ev_msg.copy(time=max(0, ev_tick - prev)))
            prev = ev_tick
    sub.tracks.append(meta_track)

    for idx in track_indices:
        if 0 <= idx < len(midi.tracks):
            cloned = mido.MidiTrack()
            for msg in midi.tracks[idx]:
                cloned.append(msg.copy())
            sub.tracks.append(cloned)

    with tempfile.TemporaryDirectory(prefix="apollo_stem_") as tmpdir:
        sub_mid = os.path.join(tmpdir, "stem.mid")
        sub_wav = os.path.join(tmpdir, "stem.wav")
        sub.save(sub_mid)
        ok = render_fs_fn(
            sub_mid,
            sub_wav,
            soundfont_path,
            sample_rate,
            fluidsynth_executable=fluidsynth_executable,
        )
        if not ok or not os.path.exists(sub_wav):
            return None
        audio, sr = sf.read(sub_wav, dtype="float64")
        if int(sr) != sample_rate:
            import librosa

            if audio.ndim == 2:
                audio = np.stack(
                    [librosa.resample(audio[:, ch], orig_sr=int(sr), target_sr=sample_rate) for ch in range(audio.shape[1])],
                    axis=1,
                )
            else:
                audio = librosa.resample(audio, orig_sr=int(sr), target_sr=sample_rate)

    if audio.ndim == 1:
        audio = np.stack([audio, audio], axis=1)
    elif audio.shape[1] > 2:
        audio = audio[:, :2]

    out = np.zeros((total_samples, 2), dtype=np.float64)
    copy_len = min(total_samples, audio.shape[0])
    out[:copy_len] = audio[:copy_len]
    return out


def _render_track_patch_voice(
    track: mido.MidiTrack,
    tempo_map: Any,
    *,
    route: TrackRoute,
    total_samples: int,
    sample_rate: int,
    genre: Optional[str],
) -> np.ndarray:
    """Render a MIDI track using sculpted InstrumentPatchV1 voices with portamento."""
    buf = np.zeros(total_samples, dtype=np.float64)
    current_tick = 0
    pending: Dict[Tuple[int, int], List[Tuple[int, int]]] = {}
    collected: List[Tuple[int, int, int, float]] = []

    for msg in track:
        current_tick += msg.time
        if msg.type == "note_on" and msg.velocity > 0:
            ch = getattr(msg, "channel", 0)
            pending.setdefault((ch, msg.note), []).append((current_tick, msg.velocity))
        elif msg.type == "note_off" or (msg.type == "note_on" and msg.velocity == 0):
            ch = getattr(msg, "channel", 0)
            stack = pending.get((ch, msg.note))
            if stack:
                start_tick, vel = stack.pop(0)
                if not stack:
                    pending.pop((ch, msg.note), None)
                start_sample = tempo_map.tick_to_sample(start_tick, sample_rate)
                dur_samples = max(128, tempo_map.tick_delta_to_samples(start_tick, current_tick, sample_rate))
                collected.append((start_sample, dur_samples, msg.note, vel / 127.0))

    collected.sort(key=lambda item: (item[0], item[2]))
    prev_freq: Optional[float] = None
    prev_end_sample = -1
    patch_name = route.patch_family or route.track_name

    for start_sample, dur_samples, pitch, velocity in collected:
        if start_sample >= total_samples:
            continue
        freq = 440.0 * (2.0 ** ((pitch - 69) / 12.0))
        duration = dur_samples / float(sample_rate)
        # Apply portamento glide only for monophonic-style consecutive notes within 0.25s
        use_prev = (
            prev_freq
            if (prev_freq is not None and start_sample - prev_end_sample <= int(0.25 * sample_rate))
            else None
        )
        note_audio = synthesize_patch_note(
            patch_name,
            freq,
            duration,
            velocity,
            sample_rate,
            prev_freq=use_prev,
            genre=genre,
            pattern_hint=route.pattern_hint,
        )
        end_sample = min(total_samples, start_sample + note_audio.size)
        if end_sample > start_sample:
            buf[start_sample:end_sample] += note_audio[: end_sample - start_sample]
        prev_freq = freq
        prev_end_sample = start_sample + dur_samples

    return buf


def _to_stereo(audio: np.ndarray, pan: float = 0.0) -> np.ndarray:
    """Convert mono or stereo buffer to stereo float64 with constant-power pan (-1..+1)."""
    if audio.ndim == 2:
        if abs(pan) < 1e-3:
            return audio.astype(np.float64, copy=False)
        angle = (pan + 1.0) * 0.25 * np.pi
        out = audio.astype(np.float64, copy=True)
        out[:, 0] *= np.cos(angle) * np.sqrt(2.0)
        out[:, 1] *= np.sin(angle) * np.sqrt(2.0)
        return out
    angle = (max(-1.0, min(1.0, pan)) + 1.0) * 0.25 * np.pi
    return np.stack([audio * np.cos(angle), audio * np.sin(angle)], axis=1)


def _rms_active(audio: np.ndarray) -> float:
    """Compute RMS over active frames so sparse leads/stabs are not over-amplified."""
    if audio.size == 0:
        return 0.0
    mono = audio.mean(axis=1) if audio.ndim == 2 else audio
    abs_m = np.abs(mono)
    peak = float(np.max(abs_m))
    if peak < 1e-7:
        return 0.0
    active = mono[abs_m > peak * 0.04]
    if active.size < 64:
        return float(np.sqrt(np.mean(mono * mono)))
    # Blend full RMS and active RMS for balanced natural dynamics
    full_rms = float(np.sqrt(np.mean(mono * mono)))
    act_rms = float(np.sqrt(np.mean(active * active)))
    return 0.55 * full_rms + 0.45 * act_rms


def render_hybrid_stems(
    midi_path: str,
    *,
    sample_rate: int,
    tail_seconds: float,
    genre: Optional[str],
    soundfont_path: Optional[str],
    fluidsynth_executable: Optional[str],
    fluidsynth_available: bool,
    render_fs_fn: Callable[..., bool],
    render_procedural_track_fn: Callable[..., Optional[np.ndarray]],
    tempo_map_cls: Any,
    custom_drums_loaded: int = 0,
    avoid_instruments: Optional[List[str]] = None,
) -> Tuple[Optional[np.ndarray], List[Dict[str, Any]], str]:
    """Render a MIDI file via per-track hybrid FluidSynth + PatchVoice + Procedural stems.

    Returns ``(stereo_mix_float64, track_diagnostics, renderer_path_label)``.
    """
    midi = mido.MidiFile(midi_path)
    tempo_map = tempo_map_cls.from_midi_file(midi)
    genre_key = _normalize_genre_key(genre)
    profile = GENRE_HYBRID_PROFILES.get(genre_key, DEFAULT_HYBRID_PROFILE)

    routes = classify_midi_tracks(
        midi,
        genre=genre_key,
        fluidsynth_available=bool(fluidsynth_available and soundfont_path),
        custom_drums_loaded=custom_drums_loaded,
        avoid_instruments=avoid_instruments,
    )
    if not routes:
        return None, [], "none"

    last_note_tick = compute_musical_end_tick(midi)
    musical_samples = tempo_map.tick_to_sample(last_note_tick, sample_rate)
    bounded_tail = min(max(0.4, float(tail_seconds)), 1.5)
    total_samples = max(sample_rate, musical_samples + int(bounded_tail * sample_rate))

    # Group FluidSynth tracks by role so drums, bass, chords, and leads get clean bus gain staging
    fs_role_groups: Dict[str, List[TrackRoute]] = {}
    non_fs_routes: List[TrackRoute] = []
    for route in routes:
        if route.backend == "fluidsynth" and soundfont_path:
            fs_role_groups.setdefault(route.role, []).append(route)
        else:
            non_fs_routes.append(route)

    role_buffers: Dict[str, List[Tuple[np.ndarray, float]]] = {
        "drums": [],
        "bass": [],
        "chords": [],
        "lead": [],
        "ethio": [],
    }
    diagnostics: List[Dict[str, Any]] = []
    used_backends: set[str] = set()

    # 1. Render FluidSynth role stems
    for role, group_routes in fs_role_groups.items():
        indices = [r.track_index for r in group_routes]
        stem = _render_subset_with_fluidsynth(
            midi,
            indices,
            render_fs_fn=render_fs_fn,
            soundfont_path=str(soundfont_path),
            sample_rate=sample_rate,
            fluidsynth_executable=fluidsynth_executable,
            total_samples=total_samples,
        )
        if stem is not None and float(np.max(np.abs(stem))) > 1e-6:
            role_buffers[role].append((stem, 0.0))
            used_backends.add("fluidsynth")
            for r in group_routes:
                diagnostics.append(
                    {
                        "track": r.track_name,
                        "role": r.role,
                        "backend": "fluidsynth",
                        "programs": list(r.programs),
                        "notes": r.note_count,
                    }
                )
        else:
            # Graceful per-track fallback if FluidSynth failed for a role
            for r in group_routes:
                fallback_route = TrackRoute(
                    track_index=r.track_index,
                    track_name=r.track_name,
                    role=r.role,
                    backend="procedural",
                    patch_family=r.patch_family,
                    pattern_hint=r.pattern_hint,
                    programs=r.programs,
                    is_drums=r.is_drums,
                    note_count=r.note_count,
                )
                non_fs_routes.append(fallback_route)

    # 2. Render PatchVoice and Procedural/Ethiopian tracks
    lead_pan_slots = [-0.18, 0.18, -0.28, 0.28]
    lead_idx = 0
    for route in non_fs_routes:
        track = midi.tracks[route.track_index]
        if route.backend == "patch_voice":
            mono = _render_track_patch_voice(
                track,
                tempo_map,
                route=route,
                total_samples=total_samples,
                sample_rate=sample_rate,
                genre=genre_key,
            )
            pan = 0.0
            if route.role == "lead":
                pan = lead_pan_slots[lead_idx % len(lead_pan_slots)]
                lead_idx += 1
            elif route.role == "chords":
                pan = 0.06
            role_buffers[route.role].append((_to_stereo(mono, pan=pan), pan))
            used_backends.add("patch_voice")
            diagnostics.append(
                {
                    "track": route.track_name,
                    "role": route.role,
                    "backend": "patch_voice",
                    "patch_family": route.patch_family,
                    "pattern_hint": route.pattern_hint,
                    "programs": list(route.programs),
                    "notes": route.note_count,
                }
            )
        else:
            mono = render_procedural_track_fn(
                track,
                midi.ticks_per_beat,
                total_samples,
                tempo_map=tempo_map,
            )
            if mono is not None and float(np.max(np.abs(mono))) > 1e-6:
                pan = 0.14 if route.role == "ethio" else (0.0 if route.role in ("drums", "bass") else -0.08)
                role_buffers[route.role].append((_to_stereo(np.asarray(mono, dtype=np.float64), pan=pan), pan))
                used_backends.add("procedural")
                diagnostics.append(
                    {
                        "track": route.track_name,
                        "role": route.role,
                        "backend": "procedural",
                        "programs": list(route.programs),
                        "notes": route.note_count,
                    }
                )

    # 3. Bus filtering & genre-calibrated RMS staging
    base_bus_rms = 0.14
    role_weights = {
        "drums": profile.drums_weight,
        "bass": profile.bass_weight,
        "chords": profile.chords_weight,
        "lead": profile.lead_weight,
        "ethio": profile.ethio_weight,
    }

    mix = np.zeros((total_samples, 2), dtype=np.float64)
    has_any_audio = False

    for role, stems in role_buffers.items():
        if not stems:
            continue
        bus = np.zeros((total_samples, 2), dtype=np.float64)
        for stem_audio, _ in stems:
            # Normalize individual sub-stems inside the same role gently so dual leads sit evenly
            s_rms = _rms_active(stem_audio)
            if s_rms > 1e-5:
                bus += stem_audio * (base_bus_rms / max(s_rms, 1e-4))
        if float(np.max(np.abs(bus))) < 1e-6:
            continue

        # Spectral hygiene per bus
        if role == "drums":
            bus = _sos_filter(bus, profile.drum_highpass_hz, sample_rate, btype="high", order=2)
            bus = _sos_filter(bus, profile.drum_lowpass_hz, sample_rate, btype="low", order=2)
        elif role == "bass":
            bass_hp = 82.0 if genre_key == "ethio_jazz" else 28.0
            bus = _sos_filter(bus, bass_hp, sample_rate, btype="high", order=2)
            bus = _sos_filter(bus, profile.bass_lowpass_hz, sample_rate, btype="low", order=2)
            bus = _apply_low_shelf(bus, 120.0, profile.bass_sub_boost_db, sample_rate)
        elif role == "chords":
            bus = _sos_filter(bus, profile.chords_highpass_hz, sample_rate, btype="high", order=2)
            bus = _sos_filter(bus, profile.chords_lowpass_hz, sample_rate, btype="low", order=2)
        elif role == "lead":
            bus = _sos_filter(bus, profile.lead_highpass_hz, sample_rate, btype="high", order=2)
            bus = _sos_filter(bus, profile.lead_lowpass_hz, sample_rate, btype="low", order=2)
        elif role == "ethio":
            bus = _sos_filter(bus, 150.0, sample_rate, btype="high", order=2)
            bus = _sos_filter(bus, 4400.0, sample_rate, btype="low", order=2)

        # For impulsive drums use full-track RMS so kick/snare/hat punch isn't squashed
        if role == "drums":
            bus_rms = float(np.sqrt(np.mean(bus * bus)))
        else:
            bus_rms = _rms_active(bus)
        if bus_rms > 1e-5:
            target = base_bus_rms * role_weights.get(role, 0.55)
            bus = bus * (target / bus_rms)
            mix += bus
            has_any_audio = True

    if not has_any_audio:
        return None, diagnostics, "none"

    # Master bus hygiene: DC remove, gentle top-end rolloff, soft peak limiting preserving dynamic range
    mix = mix - np.mean(mix, axis=0, keepdims=True)
    mix = _sos_filter(mix, 26.0, sample_rate, btype="high", order=2)
    mix = _sos_filter(mix, profile.master_lowpass_hz, sample_rate, btype="low", order=2)

    # Gentle soft-clip headroom + peak normalize to preserve >= 8 dB dynamic range
    peak = float(np.max(np.abs(mix)))
    if peak > 1e-6:
        mix = mix * (profile.target_peak / peak)
        mix = np.tanh(mix * 1.08) / np.tanh(1.08) * profile.target_peak

    # 15ms fade-out at end to avoid clicks
    fade_n = min(int(0.015 * sample_rate), total_samples // 4)
    if fade_n > 1:
        fade = np.linspace(1.0, 0.0, fade_n)[:, None]
        mix[-fade_n:] *= fade

    if "fluidsynth" in used_backends and len(used_backends) > 1:
        renderer_label = "hybrid"
    elif "fluidsynth" in used_backends:
        renderer_label = "fluidsynth"
    else:
        renderer_label = "procedural"

    return mix, diagnostics, renderer_label


__all__ = [
    "TrackRoute",
    "HybridMixProfile",
    "GENRE_HYBRID_PROFILES",
    "compute_musical_end_tick",
    "classify_midi_tracks",
    "should_use_hybrid_renderer",
    "render_hybrid_stems",
]
