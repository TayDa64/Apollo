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

from .patch_voice_synth import synthesize_patch_note, synthesize_warm_kebero_hit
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
    reverb_wet: float = 0.10  # Subtle genre acoustic space on chords/leads/ethio
    reverb_decay_s: float = 0.65
    sidechain_depth: float = 0.0  # Kick-triggered ducking on chords/pads (e.g., house)


GENRE_HYBRID_PROFILES: Dict[str, HybridMixProfile] = {
    "g_funk": HybridMixProfile(
        drums_weight=1.42,
        bass_weight=0.82,
        chords_weight=0.58,
        lead_weight=0.48,
        master_lowpass_hz=9600.0,
        drum_lowpass_hz=9200.0,
        chords_lowpass_hz=3800.0,
        lead_lowpass_hz=4000.0,
        bass_lowpass_hz=420.0,
        bass_sub_boost_db=2.0,
        reverb_wet=0.11,
        reverb_decay_s=0.55,
    ),
    "boom_bap": HybridMixProfile(
        drums_weight=1.45,
        bass_weight=0.72,
        chords_weight=0.60,
        lead_weight=0.45,
        master_lowpass_hz=7600.0,
        drum_lowpass_hz=7400.0,
        chords_lowpass_hz=3200.0,
        lead_lowpass_hz=3400.0,
        bass_lowpass_hz=360.0,
        bass_sub_boost_db=1.5,
        reverb_wet=0.08,
        reverb_decay_s=0.40,
    ),
    "ethio_jazz": HybridMixProfile(
        drums_weight=1.24,
        bass_weight=0.52,
        chords_weight=0.72,
        lead_weight=0.74,
        ethio_weight=0.44,
        master_lowpass_hz=6800.0,
        drum_highpass_hz=105.0,
        drum_lowpass_hz=5800.0,
        chords_highpass_hz=160.0,
        chords_lowpass_hz=3200.0,
        lead_highpass_hz=200.0,
        lead_lowpass_hz=3600.0,
        bass_lowpass_hz=380.0,
        bass_sub_boost_db=-6.5,
        reverb_wet=0.20,
        reverb_decay_s=1.05,
    ),
    "ethiopian_traditional": HybridMixProfile(
        drums_weight=1.02,
        bass_weight=0.48,
        chords_weight=0.68,
        lead_weight=0.78,
        ethio_weight=0.68,
        master_lowpass_hz=6200.0,
        drum_highpass_hz=75.0,
        drum_lowpass_hz=3600.0,
        chords_highpass_hz=150.0,
        chords_lowpass_hz=3000.0,
        lead_highpass_hz=200.0,
        lead_lowpass_hz=3400.0,
        bass_lowpass_hz=360.0,
        bass_sub_boost_db=-4.0,
        reverb_wet=0.22,
        reverb_decay_s=1.10,
    ),
    "eskista": HybridMixProfile(
        drums_weight=1.24,
        bass_weight=0.52,
        chords_weight=0.66,
        lead_weight=0.74,
        ethio_weight=0.64,
        master_lowpass_hz=7400.0,
        drum_highpass_hz=75.0,
        drum_lowpass_hz=5600.0,
        chords_highpass_hz=150.0,
        chords_lowpass_hz=3400.0,
        lead_highpass_hz=200.0,
        lead_lowpass_hz=3800.0,
        bass_lowpass_hz=380.0,
        bass_sub_boost_db=-3.0,
        reverb_wet=0.16,
        reverb_decay_s=0.75,
    ),
    "trap_soul": HybridMixProfile(
        drums_weight=1.22,
        bass_weight=0.78,
        chords_weight=0.66,
        lead_weight=0.48,
        master_lowpass_hz=9800.0,
        drum_lowpass_hz=9600.0,
        chords_lowpass_hz=4200.0,
        lead_lowpass_hz=4400.0,
        bass_lowpass_hz=320.0,
        bass_sub_boost_db=1.5,
        reverb_wet=0.22,
        reverb_decay_s=1.25,
    ),
    "house": HybridMixProfile(
        drums_weight=1.38,
        bass_weight=0.76,
        chords_weight=0.66,
        lead_weight=0.52,
        master_lowpass_hz=10800.0,
        drum_lowpass_hz=10400.0,
        chords_lowpass_hz=4800.0,
        lead_lowpass_hz=5000.0,
        bass_lowpass_hz=420.0,
        bass_sub_boost_db=1.0,
        reverb_wet=0.13,
        reverb_decay_s=0.70,
        sidechain_depth=0.28,
    ),
    "lofi": HybridMixProfile(
        drums_weight=1.15,
        bass_weight=0.68,
        chords_weight=0.70,
        lead_weight=0.48,
        master_lowpass_hz=6200.0,
        drum_lowpass_hz=5800.0,
        chords_lowpass_hz=2600.0,
        lead_lowpass_hz=2800.0,
        bass_lowpass_hz=340.0,
        reverb_wet=0.16,
        reverb_decay_s=0.70,
    ),
    "jazz": HybridMixProfile(
        drums_weight=1.12,
        bass_weight=0.52,
        chords_weight=0.68,
        lead_weight=0.62,
        master_lowpass_hz=8600.0,
        drum_highpass_hz=95.0,
        drum_lowpass_hz=8200.0,
        chords_lowpass_hz=4000.0,
        lead_lowpass_hz=4200.0,
        bass_lowpass_hz=380.0,
        bass_sub_boost_db=-4.0,
        reverb_wet=0.16,
        reverb_decay_s=0.80,
    ),
    "neo_soul": HybridMixProfile(
        drums_weight=1.18,
        bass_weight=0.68,
        chords_weight=0.72,
        lead_weight=0.52,
        master_lowpass_hz=8200.0,
        drum_lowpass_hz=7600.0,
        chords_lowpass_hz=3400.0,
        lead_lowpass_hz=3800.0,
        bass_lowpass_hz=360.0,
        reverb_wet=0.16,
        reverb_decay_s=0.85,
    ),
    "rnb": HybridMixProfile(
        drums_weight=1.22,
        bass_weight=0.72,
        chords_weight=0.68,
        lead_weight=0.52,
        master_lowpass_hz=9200.0,
        drum_lowpass_hz=8800.0,
        chords_lowpass_hz=3800.0,
        lead_lowpass_hz=4200.0,
        bass_lowpass_hz=360.0,
        reverb_wet=0.18,
        reverb_decay_s=0.95,
    ),
    "ambient": HybridMixProfile(
        drums_weight=0.40,
        bass_weight=0.45,
        chords_weight=0.78,
        lead_weight=0.55,
        master_lowpass_hz=6800.0,
        chords_lowpass_hz=2800.0,
        lead_lowpass_hz=3200.0,
        reverb_wet=0.30,
        reverb_decay_s=1.60,
    ),
    "cinematic": HybridMixProfile(
        drums_weight=0.85,
        bass_weight=0.58,
        chords_weight=0.76,
        lead_weight=0.66,
        master_lowpass_hz=9200.0,
        chords_lowpass_hz=4400.0,
        lead_lowpass_hz=4800.0,
        reverb_wet=0.25,
        reverb_decay_s=1.40,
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
        is_ethio_genre = genre_key in {"ethio_jazz", "ethiopian", "ethiopian_traditional", "eskista"}
        if has_ethio_prog or has_ethio_token:
            if is_ethio_genre and ("krar" in name_low or 110 in progs):
                backend = "patch_voice"
                patch_family = "krar_warm"
            else:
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
    """Render a MIDI track using sculpted InstrumentPatchV1 voices with CC11/CC64/pitchwheel."""
    buf = np.zeros(total_samples, dtype=np.float64)
    current_tick = 0
    pending: Dict[Tuple[int, int], List[Tuple[int, int]]] = {}
    collected: List[Tuple[int, int, int, float]] = []
    cc11_points: List[Tuple[int, float]] = []
    pitch_bends: List[Tuple[int, float]] = []
    pedal_down = False
    pedal_held: List[Tuple[int, int, int, int]] = []  # (start_tick, note, vel, ch)

    for msg in track:
        current_tick += msg.time
        if msg.type == "control_change":
            if msg.control == 11:
                cc11_points.append((tempo_map.tick_to_sample(current_tick, sample_rate), max(0.25, msg.value / 127.0)))
            elif msg.control == 64:
                was_down = pedal_down
                pedal_down = msg.value >= 64
                if was_down and not pedal_down and pedal_held:
                    for st_t, note_p, vel_p, _ in pedal_held:
                        st_s = tempo_map.tick_to_sample(st_t, sample_rate)
                        dur_s = max(128, tempo_map.tick_delta_to_samples(st_t, current_tick, sample_rate))
                        collected.append((st_s, dur_s, note_p, vel_p / 127.0))
                    pedal_held.clear()
        elif msg.type == "pitchwheel":
            # Standard +/- 2 semitones over +/- 8192
            pitch_bends.append((tempo_map.tick_to_sample(current_tick, sample_rate), (msg.pitch / 8192.0) * 2.0))
        elif msg.type == "note_on" and msg.velocity > 0:
            ch = getattr(msg, "channel", 0)
            pending.setdefault((ch, msg.note), []).append((current_tick, msg.velocity))
        elif msg.type == "note_off" or (msg.type == "note_on" and msg.velocity == 0):
            ch = getattr(msg, "channel", 0)
            stack = pending.get((ch, msg.note))
            if stack:
                start_tick, vel = stack.pop(0)
                if not stack:
                    pending.pop((ch, msg.note), None)
                if pedal_down:
                    pedal_held.append((start_tick, msg.note, vel, ch))
                else:
                    start_sample = tempo_map.tick_to_sample(start_tick, sample_rate)
                    dur_samples = max(128, tempo_map.tick_delta_to_samples(start_tick, current_tick, sample_rate))
                    collected.append((start_sample, dur_samples, msg.note, vel / 127.0))

    if pedal_held:
        for st_t, note_p, vel_p, _ in pedal_held:
            st_s = tempo_map.tick_to_sample(st_t, sample_rate)
            dur_s = max(128, tempo_map.tick_delta_to_samples(st_t, current_tick, sample_rate))
            collected.append((st_s, dur_s, note_p, vel_p / 127.0))

    collected.sort(key=lambda item: (item[0], item[2]))
    prev_freq: Optional[float] = None
    prev_end_sample = -1
    patch_name = route.patch_family or route.track_name

    for start_sample, dur_samples, pitch, velocity in collected:
        if start_sample >= total_samples:
            continue
        freq = 440.0 * (2.0 ** ((pitch - 69) / 12.0))
        duration = dur_samples / float(sample_rate)

        # Check for a pitchwheel slide approach right at note onset
        bend_start_freq: Optional[float] = None
        for pb_s, pb_semi in pitch_bends:
            if abs(pb_s - start_sample) <= int(0.015 * sample_rate) and abs(pb_semi) >= 0.25:
                bend_start_freq = freq * (2.0 ** (pb_semi / 12.0))
                break

        use_prev = bend_start_freq
        if use_prev is None and prev_freq is not None and start_sample - prev_end_sample <= int(0.25 * sample_rate):
            use_prev = prev_freq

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

    # Apply smooth interpolated CC11 expression curve across track when present
    if len(cc11_points) >= 2:
        cc11_points.sort(key=lambda item: item[0])
        xs = np.array([p[0] for p in cc11_points], dtype=np.float64)
        ys = np.array([p[1] for p in cc11_points], dtype=np.float64)
        env = np.interp(np.arange(total_samples, dtype=np.float64), xs, ys)
        buf *= env

    return buf


def _render_track_warm_kebero(
    track: mido.MidiTrack,
    tempo_map: Any,
    *,
    total_samples: int,
    sample_rate: int,
) -> np.ndarray:
    """Render an Ethiopian kebero percussion track with warm goatskin synthesis."""
    buf = np.zeros(total_samples, dtype=np.float64)
    current_tick = 0
    for msg in track:
        current_tick += msg.time
        if msg.type == "note_on" and msg.velocity > 0:
            start_sample = tempo_map.tick_to_sample(current_tick, sample_rate)
            if start_sample >= total_samples:
                continue
            hit = synthesize_warm_kebero_hit(msg.note, msg.velocity / 127.0, sample_rate)
            end_sample = min(total_samples, start_sample + hit.size)
            if end_sample > start_sample:
                buf[start_sample:end_sample] += hit[: end_sample - start_sample]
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


def _apply_genre_reverb(
    stereo: np.ndarray,
    *,
    sample_rate: int,
    wet: float,
    decay_s: float,
) -> np.ndarray:
    """Apply warm, band-limited stereo acoustic room/spring/hall cohesion."""
    if wet <= 0.01 or stereo.shape[0] < 256:
        return stereo
    ir_len = max(512, min(int(decay_s * sample_rate), int(1.8 * sample_rate)))
    t = np.arange(ir_len, dtype=np.float64) / float(sample_rate)
    rng = np.random.default_rng(1337)
    decay = np.exp(-6.2 * t / max(0.2, decay_s))
    ir_l = rng.standard_normal(ir_len) * decay
    ir_r = rng.standard_normal(ir_len) * decay
    # Early reflections + warm low-pass damping so reverb never adds high-end hiss
    for tap_ms, gain in ((14.0, 0.45), (27.0, 0.32), (43.0, 0.22)):
        idx = int(tap_ms * sample_rate / 1000.0)
        if idx < ir_len:
            ir_l[idx] += gain
            ir_r[min(ir_len - 1, idx + 45)] += gain * 0.92
    ir_l = _sos_filter(ir_l, 3200.0, sample_rate, btype="low", order=2)
    ir_r = _sos_filter(ir_r, 3200.0, sample_rate, btype="low", order=2)
    ir_l = _sos_filter(ir_l, 180.0, sample_rate, btype="high", order=2)
    ir_r = _sos_filter(ir_r, 180.0, sample_rate, btype="high", order=2)
    norm_l = float(np.sqrt(np.sum(ir_l * ir_l))) + 1e-9
    norm_r = float(np.sqrt(np.sum(ir_r * ir_r))) + 1e-9
    ir_l /= norm_l
    ir_r /= norm_r

    wet_l = scipy_signal.fftconvolve(stereo[:, 0], ir_l, mode="full")[: stereo.shape[0]]
    wet_r = scipy_signal.fftconvolve(stereo[:, 1], ir_r, mode="full")[: stereo.shape[0]]
    wet_sig = np.stack([wet_l, wet_r], axis=1)
    return (1.0 - wet * 0.4) * stereo + wet * wet_sig


def _apply_drum_sidechain(
    target_bus: np.ndarray,
    drum_bus: np.ndarray,
    *,
    sample_rate: int,
    depth: float,
) -> np.ndarray:
    """Gentle kick-band sidechain ducking for club/house pumping cohesion."""
    if depth <= 0.01 or drum_bus.shape[0] != target_bus.shape[0]:
        return target_bus
    kick_band = _sos_filter(drum_bus.mean(axis=1), 140.0, sample_rate, btype="low", order=2)
    env = np.abs(kick_band)
    # Fast low-pass envelope smoother (~18 Hz = ~55ms release pump)
    env = _sos_filter(env, 12.0, sample_rate, btype="low", order=1)
    peak = float(np.max(env))
    if peak < 1e-6:
        return target_bus
    norm_env = np.clip(env / peak, 0.0, 1.0)
    gain = 1.0 - min(0.45, depth) * norm_env
    return target_bus * gain[:, None]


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
            is_warm_kebero = (
                route.role == "drums"
                and "kebero" in route.track_name.lower()
                and genre_key in {"ethio_jazz", "ethiopian", "ethiopian_traditional", "eskista"}
            )
            if is_warm_kebero:
                mono = _render_track_warm_kebero(
                    track,
                    tempo_map,
                    total_samples=total_samples,
                    sample_rate=sample_rate,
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
                        "patch_family": "kebero_warm" if is_warm_kebero else None,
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
    staged_buses: Dict[str, np.ndarray] = {}

    for role, stems in role_buffers.items():
        if not stems:
            continue
        bus = np.zeros((total_samples, 2), dtype=np.float64)
        for stem_audio, _ in stems:
            s_rms = _rms_active(stem_audio)
            if s_rms > 1e-5:
                bus += stem_audio * (base_bus_rms / max(s_rms, 1e-4))
        if float(np.max(np.abs(bus))) < 1e-6:
            continue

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
            ethio_lp = (
                3200.0
                if genre_key in {"ethio_jazz", "ethiopian", "ethiopian_traditional", "eskista"}
                else 4400.0
            )
            bus = _sos_filter(bus, 150.0, sample_rate, btype="high", order=2)
            bus = _sos_filter(bus, ethio_lp, sample_rate, btype="low", order=2)

        # Genre acoustic space on melodic/ethio stems (keeps drums & sub bass tight and focused)
        if role in ("chords", "lead", "ethio") and profile.reverb_wet > 0.01:
            bus = _apply_genre_reverb(
                bus,
                sample_rate=sample_rate,
                wet=profile.reverb_wet,
                decay_s=profile.reverb_decay_s,
            )

        if role == "drums":
            bus_rms = float(np.sqrt(np.mean(bus * bus)))
        else:
            bus_rms = _rms_active(bus)
        if bus_rms > 1e-5:
            target = base_bus_rms * role_weights.get(role, 0.55)
            staged_buses[role] = bus * (target / bus_rms)
            has_any_audio = True

    if not has_any_audio:
        return None, diagnostics, "none"

    # Optional kick-triggered sidechain pumping on chords/pads (e.g., house)
    drum_ref = staged_buses.get("drums")
    if drum_ref is not None and profile.sidechain_depth > 0.01:
        for sc_role in ("chords", "lead"):
            if sc_role in staged_buses:
                staged_buses[sc_role] = _apply_drum_sidechain(
                    staged_buses[sc_role],
                    drum_ref,
                    sample_rate=sample_rate,
                    depth=profile.sidechain_depth,
                )

    for bus_audio in staged_buses.values():
        mix += bus_audio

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
