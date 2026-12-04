"""Sculpted DSP Voice Synthesizer driven by InstrumentPatchV1 contracts.

Provides warm, band-limited, velocity-sensitive voices for Apollo's hybrid
per-track stem renderer and offline procedural fallback path:
- Warm Rhodes / Electric Piano (replaces raw FM pluck on GM 4-7)
- Moog / Funk Synth Bass (replaces 808-kick routing on GM 38-39)
- West Coast P-Funk / Moog Analog Lead (detuned saw + triangle, dynamic LPF, zero vowel formants)
- G-Funk Whine Lead (band-limited portamento sine + subtle harmonics)
- Warm Jazz/Ethio-Jazz Saxophone (reed formant harmonics on GM 64-71)
- Warm Velocity-Sensitive Pad (GM 88-95)
- Controlled 808 Sub Bass (for trap_soul / trap when not avoided)
- Generic SynthesisVoice renderer for any InstrumentPatch entry
"""

from __future__ import annotations

import math
from typing import Optional, Union

import numpy as np
from scipy import signal as scipy_signal

from .instrument_patch import InstrumentPatch, SynthesisVoice, get_instrument_patch
from .utils import SAMPLE_RATE


def _butter_filter(
    audio: np.ndarray,
    cutoff_hz: float,
    sample_rate: int,
    *,
    btype: str = "low",
    order: int = 2,
) -> np.ndarray:
    if audio.size < 16:
        return audio
    nyq = 0.5 * float(sample_rate)
    norm = max(1e-4, min(0.95, float(cutoff_hz) / nyq))
    sos = scipy_signal.butter(order, norm, btype=btype, output="sos")
    return np.asarray(scipy_signal.sosfilt(sos, audio), dtype=np.float64)


def _bandpass_formant(
    audio: np.ndarray,
    center_hz: float,
    q_factor: float,
    sample_rate: int,
) -> np.ndarray:
    if audio.size < 16:
        return audio
    nyq = 0.5 * float(sample_rate)
    low = max(40.0, center_hz - center_hz / max(1.0, q_factor))
    high = min(nyq * 0.92, center_hz + center_hz / max(1.0, q_factor))
    if high <= low + 10.0:
        return audio
    sos = scipy_signal.butter(2, [low / nyq, high / nyq], btype="bandpass", output="sos")
    return np.asarray(scipy_signal.sosfilt(sos, audio), dtype=np.float64)


def _adsr_envelope(
    num_samples: int,
    sample_rate: int,
    *,
    attack_ms: float = 10.0,
    decay_ms: float = 120.0,
    sustain_level: float = 0.65,
    release_ms: float = 120.0,
    note_off_sample: Optional[int] = None,
) -> np.ndarray:
    if num_samples <= 0:
        return np.zeros(0, dtype=np.float64)
    sr = float(sample_rate)
    a_n = max(1, int(attack_ms * sr / 1000.0))
    d_n = max(1, int(decay_ms * sr / 1000.0))
    r_n = max(1, int(release_ms * sr / 1000.0))

    gate_n = (
        max(1, min(num_samples, int(note_off_sample)))
        if note_off_sample is not None
        else num_samples
    )
    total_env = np.ones(num_samples, dtype=np.float64) * sustain_level
    # Attack
    a_end = min(gate_n, a_n)
    total_env[:a_end] = np.linspace(0.0, 1.0, a_end, endpoint=False)
    # Decay
    if a_end < gate_n:
        d_end = min(gate_n, a_end + d_n)
        d_len = d_end - a_end
        if d_len > 0:
            t_d = np.linspace(0.0, 1.0, d_len, endpoint=False)
            total_env[a_end:d_end] = sustain_level + (1.0 - sustain_level) * np.exp(-3.5 * t_d)
    # Post-note_off release tail (decays strictly AFTER note_off when tail is allocated)
    if note_off_sample is not None and gate_n < num_samples:
        rel_start = float(total_env[gate_n - 1])
        tail_len = num_samples - gate_n
        r_curve = np.linspace(1.0, 0.0, tail_len, endpoint=True) ** 1.4
        total_env[gate_n:] = rel_start * r_curve
    else:
        r_len = min(num_samples, max(16, min(r_n, num_samples // 3 + 1)))
        if r_len > 0:
            r_curve = np.linspace(1.0, 0.0, r_len, endpoint=True) ** 1.4
            total_env[num_samples - r_len :] *= r_curve
    return total_env


def _allocate_note_samples(
    duration: float,
    release_ms: float,
    sample_rate: int,
    *,
    min_duration: float = 0.08,
) -> tuple[int, int]:
    """Return (note_off_samples, total_samples) including a post-note_off release tail."""
    dur = max(min_duration, float(duration))
    note_off_n = max(32, int(round(dur * sample_rate)))
    release_tail_s = min(0.18, max(0.012, float(release_ms) / 1000.0))
    tail_n = max(16, int(round(release_tail_s * sample_rate)))
    return note_off_n, note_off_n + tail_n


def _bandlimited_saw(phase: np.ndarray, freq_hz: float, sample_rate: int, max_harmonics: int = 12) -> np.ndarray:
    nyq = 0.42 * float(sample_rate)
    n_harm = max(1, min(max_harmonics, int(nyq / max(20.0, freq_hz))))
    out = np.zeros_like(phase, dtype=np.float64)
    for k in range(1, n_harm + 1):
        out += ((-1.0) ** (k + 1)) * np.sin(k * phase) / float(k)
    return out * (2.0 / math.pi)


def _bandlimited_triangle(phase: np.ndarray, freq_hz: float, sample_rate: int, max_harmonics: int = 9) -> np.ndarray:
    nyq = 0.42 * float(sample_rate)
    max_odd = max(1, min(max_harmonics, int(nyq / max(20.0, freq_hz))))
    out = np.zeros_like(phase, dtype=np.float64)
    sign = 1.0
    for k in range(1, max_odd + 1, 2):
        out += sign * np.sin(k * phase) / float(k * k)
        sign = -sign
    return out * (8.0 / (math.pi * math.pi))


def _bandlimited_pulse(
    phase: np.ndarray,
    freq_hz: float,
    sample_rate: int,
    duty: float = 0.4,
    max_harmonics: int = 10,
) -> np.ndarray:
    nyq = 0.42 * float(sample_rate)
    n_harm = max(1, min(max_harmonics, int(nyq / max(20.0, freq_hz))))
    out = np.zeros_like(phase, dtype=np.float64)
    for k in range(1, n_harm + 1):
        amp = (2.0 / (k * math.pi)) * math.sin(k * math.pi * duty)
        out += amp * np.cos(k * phase)
    return out


def _fit_curve_length(curve: np.ndarray, num_samples: int) -> np.ndarray:
    arr = np.asarray(curve, dtype=np.float64).reshape(-1)
    if arr.size == num_samples:
        return arr
    if arr.size == 0:
        return np.zeros(num_samples, dtype=np.float64)
    if arr.size > num_samples:
        return arr[:num_samples]
    pad = np.full(num_samples - arr.size, float(arr[-1]), dtype=np.float64)
    return np.concatenate([arr, pad])


def _freq_trajectory(
    freq_hz: float,
    num_samples: int,
    sample_rate: int,
    *,
    prev_freq: Optional[float] = None,
    glide_ms: float = 45.0,
    vibrato_hz: float = 0.0,
    vibrato_depth: float = 0.0,
    note_duration_s: Optional[float] = None,
    vibrato_delay_s: float = 0.18,
    vibrato_ramp_s: float = 0.18,
    vibrato_min_duration_s: float = 0.50,
    pitch_bend_semitones: Optional[np.ndarray] = None,
    mod_wheel: Optional[Union[float, np.ndarray]] = None,
) -> np.ndarray:
    t = np.arange(num_samples, dtype=np.float64) / float(sample_rate)
    freqs = np.full(num_samples, float(freq_hz), dtype=np.float64)

    pb_curve: Optional[np.ndarray] = None
    has_onset_pb = False
    if pitch_bend_semitones is not None:
        pb_curve = _fit_curve_length(pitch_bend_semitones, num_samples)
        has_onset_pb = abs(float(pb_curve[0])) >= 0.15

    # Smooth exponential portamento in pitch space when pitchwheel is not already gliding onset
    if (
        not has_onset_pb
        and prev_freq is not None
        and prev_freq > 20.0
        and abs(prev_freq - freq_hz) > 0.5
    ):
        glide_sec = max(0.005, float(glide_ms) / 1000.0)
        glide_tau = max(0.004, glide_sec / 2.2)
        ratio = max(0.25, min(4.0, float(prev_freq) / max(20.0, float(freq_hz))))
        freqs = float(freq_hz) * (ratio ** np.exp(-t / glide_tau))

    if pb_curve is not None and float(np.max(np.abs(pb_curve))) > 1e-4:
        freqs = freqs * (2.0 ** (pb_curve / 12.0))

    # Restrained vibrato: delayed 180ms + 180ms ramp, engaged ONLY on sustained notes (>= 0.50s) or via CC1
    if vibrato_hz > 0.0 and vibrato_depth > 0.0:
        eff_dur = float(note_duration_s) if note_duration_s is not None else (num_samples / float(sample_rate))
        if mod_wheel is not None:
            if isinstance(mod_wheel, np.ndarray):
                mw_curve = _fit_curve_length(mod_wheel, num_samples)
                mw_scale = np.clip(mw_curve / 0.30, 0.0, 1.8)
            else:
                mw_scale = float(np.clip(float(mod_wheel) / 0.30, 0.0, 1.8))
            vib_env = np.clip((t - vibrato_delay_s) / max(0.02, vibrato_ramp_s), 0.0, 1.0)
            freqs = freqs * (1.0 + vibrato_depth * mw_scale * vib_env * np.sin(2.0 * math.pi * vibrato_hz * t))
        elif eff_dur >= vibrato_min_duration_s:
            vib_env = np.clip((t - vibrato_delay_s) / max(0.02, vibrato_ramp_s), 0.0, 1.0)
            freqs = freqs * (1.0 + vibrato_depth * vib_env * np.sin(2.0 * math.pi * vibrato_hz * t))
    return freqs


def _soft_saturate(audio: np.ndarray, drive: float = 0.12, mix: float = 0.2) -> np.ndarray:
    if drive <= 0.0 or mix <= 0.0:
        return audio
    gain = 1.0 + 4.0 * float(drive)
    wet = np.tanh(audio * gain) / math.tanh(gain)
    return (1.0 - mix) * audio + mix * wet


def _finalize(audio: np.ndarray, velocity: float, target_peak: float = 0.78) -> np.ndarray:
    if audio.size == 0:
        return np.zeros(0, dtype=np.float32)
    audio = audio - float(np.mean(audio))
    peak = float(np.max(np.abs(audio)))
    if peak > 1e-8:
        vel = max(0.08, min(1.0, float(velocity)))
        audio = audio * (target_peak * (0.35 + 0.65 * vel) / peak)
    # 2ms anti-click edge fades
    fade = min(48, audio.size // 4)
    if fade > 1:
        audio[:fade] *= np.linspace(0.0, 1.0, fade)
        audio[-fade:] *= np.linspace(1.0, 0.0, fade)
    return np.asarray(audio, dtype=np.float32)


def synthesize_rhodes_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.75,
    sample_rate: int = SAMPLE_RATE,
    voice: Optional[SynthesisVoice] = None,
) -> np.ndarray:
    """Warm Fender Rhodes electric piano with soft tine attack and bell decay."""
    dur = max(0.08, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 160.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate)
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    # Fundamental warm reed + gentle FM tine bell (decays fast)
    tine_env = np.exp(-t / 0.09)
    fm_index = (0.28 + 0.55 * vel) * tine_env
    carrier_phase = 2.0 * math.pi * freq_hz * t
    mod_phase = 2.0 * math.pi * (freq_hz * 3.0) * t
    fundamental = np.sin(carrier_phase + fm_index * np.sin(mod_phase))
    second = 0.22 * np.sin(2.0 * carrier_phase) * np.exp(-t / 0.35)
    tine_ping = 0.14 * vel * np.sin(2.0 * math.pi * min(freq_hz * 7.0, 4200.0) * t) * np.exp(-t / 0.025)

    raw = fundamental + second + tine_ping
    # Natural electric piano decay + gentle tremolo
    body_env = np.exp(-t / max(0.45, dur * 1.15))
    env = _adsr_envelope(
        n,
        sample_rate,
        attack_ms=5.0,
        decay_ms=260.0,
        sustain_level=0.45,
        release_ms=release_ms,
        note_off_sample=note_off_n,
    )
    tremolo = 1.0 - 0.06 * (0.5 + 0.5 * np.sin(2.0 * math.pi * 4.2 * t))
    sig = raw * env * body_env * tremolo

    base_cut = voice.filter.cutoff_hz if (voice and voice.filter) else 2200.0
    cutoff = min(3400.0, max(900.0, base_cut * (0.65 + 0.55 * vel)))
    sig = _butter_filter(sig, cutoff, sample_rate, btype="low", order=2)
    sig = _soft_saturate(sig, drive=0.08, mix=0.16)
    return _finalize(sig, vel, target_peak=0.72)


def synthesize_moog_bass_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.8,
    sample_rate: int = SAMPLE_RATE,
    prev_freq: Optional[float] = None,
    voice: Optional[SynthesisVoice] = None,
    pitch_bend_semitones: Optional[np.ndarray] = None,
) -> np.ndarray:
    """Warm Minimoog-style funky analog synth bass (NOT an 808 kick)."""
    dur = max(0.08, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 100.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    freqs = _freq_trajectory(
        freq_hz,
        n,
        sample_rate,
        prev_freq=prev_freq,
        glide_ms=40.0,
        note_duration_s=dur,
        pitch_bend_semitones=pitch_bend_semitones,
    )
    phase = 2.0 * math.pi * np.cumsum(freqs) / float(sample_rate)
    phase_det = 2.0 * math.pi * np.cumsum(freqs * 1.0035) / float(sample_rate)

    sub = 0.55 * np.sin(phase)
    saw1 = 0.35 * _bandlimited_saw(phase, freq_hz, sample_rate, max_harmonics=10)
    saw2 = 0.22 * _bandlimited_saw(phase_det, freq_hz, sample_rate, max_harmonics=8)
    raw = sub + saw1 + saw2

    # Two-band dynamic low-pass + resonant Minimoog "bwow" filter peak (P-Funk rubbery punch)
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    bright_cutoff = min(1550.0, max(480.0, (720.0 + 540.0 * vel)))
    warm_cutoff = min(520.0, max(190.0, freq_hz * 3.8))
    if voice and voice.filter:
        warm_cutoff = min(650.0, max(180.0, voice.filter.cutoff_hz))

    sig_bright = _butter_filter(raw, bright_cutoff, sample_rate, btype="low", order=3)
    sig_warm = _butter_filter(raw, warm_cutoff, sample_rate, btype="low", order=3)
    # Resonant analog filter quack on attack (adds Bernie Worrell / P-Funk bite without harshness)
    res_peak = _bandpass_formant(raw, min(1100.0, max(280.0, freq_hz * 5.2)), 2.8, sample_rate)
    filt_env = np.exp(-t / 0.12)
    sig = sig_warm * (1.0 - 0.60 * filt_env) + sig_bright * (0.60 * filt_env) + res_peak * (0.28 * vel * filt_env)

    env = _adsr_envelope(
        n,
        sample_rate,
        attack_ms=4.0,
        decay_ms=150.0,
        sustain_level=0.72,
        release_ms=release_ms,
        note_off_sample=note_off_n,
    )
    sig = _soft_saturate(sig * env, drive=0.16, mix=0.26)
    return _finalize(sig, vel, target_peak=0.86)


def synthesize_pfunk_lead_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.8,
    sample_rate: int = SAMPLE_RATE,
    prev_freq: Optional[float] = None,
    voice: Optional[SynthesisVoice] = None,
    pitch_bend_semitones: Optional[np.ndarray] = None,
    mod_wheel: Optional[Union[float, np.ndarray]] = None,
) -> np.ndarray:
    """Warm non-vocal West Coast P-Funk / Moog analog synth lead.

    Detuned band-limited saw + triangle (+6 cents), dynamic 2nd-order LPF
    (1400 -> 2600 Hz), gentle 420 Hz low-mid body shelf, and 12 dB/oct rolloff
    at 2800 Hz with zero vowel-formant vocalization.
    """
    dur = max(0.08, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 140.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    freqs = _freq_trajectory(
        freq_hz,
        n,
        sample_rate,
        prev_freq=prev_freq,
        glide_ms=115.0,
        vibrato_hz=5.2,
        vibrato_depth=0.0065,
        note_duration_s=dur,
        vibrato_delay_s=0.18,
        vibrato_ramp_s=0.18,
        vibrato_min_duration_s=0.50,
        pitch_bend_semitones=pitch_bend_semitones,
        mod_wheel=mod_wheel,
    )
    detune_ratio = 2.0 ** (6.0 / 1200.0)  # +6 cents analog warmth
    phase = 2.0 * math.pi * np.cumsum(freqs) / float(sample_rate)
    phase_det = 2.0 * math.pi * np.cumsum(freqs * detune_ratio) / float(sample_rate)

    saw = _bandlimited_saw(phase, freq_hz, sample_rate, max_harmonics=12)
    tri = _bandlimited_triangle(phase_det, freq_hz * detune_ratio, sample_rate, max_harmonics=9)
    carrier = 0.62 * saw + 0.38 * tri

    # Dynamic 2nd-order low-pass sweep: 1400 Hz -> up to 2600 Hz (zero vowel formants)
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    filt_env = (1.0 - np.exp(-t / 0.035)) * (0.45 + 0.55 * np.exp(-t / 0.24))
    sig_warm = _butter_filter(carrier, 1400.0, sample_rate, btype="low", order=2)
    sig_bright = _butter_filter(carrier, min(2600.0, 2100.0 + 500.0 * vel), sample_rate, btype="low", order=2)
    sig = sig_warm * (1.0 - filt_env) + sig_bright * filt_env

    # Gentle 420 Hz analog body shelf + 12 dB/oct (2nd-order) rolloff at 2800 Hz
    body_shelf = _butter_filter(sig, 420.0, sample_rate, btype="low", order=1)
    sig = sig + 0.30 * body_shelf
    sig = _butter_filter(sig, 2800.0, sample_rate, btype="low", order=2)

    env = _adsr_envelope(
        n,
        sample_rate,
        attack_ms=14.0,
        decay_ms=110.0,
        sustain_level=0.80,
        release_ms=release_ms,
        note_off_sample=note_off_n,
    )
    sig = _soft_saturate(sig * env, drive=0.12, mix=0.20)
    return _finalize(sig, vel, target_peak=0.68)


def synthesize_talkbox_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.8,
    sample_rate: int = SAMPLE_RATE,
    prev_freq: Optional[float] = None,
    voice: Optional[SynthesisVoice] = None,
    pitch_bend_semitones: Optional[np.ndarray] = None,
    mod_wheel: Optional[Union[float, np.ndarray]] = None,
) -> np.ndarray:
    """Backward-compatible alias routing G-Funk lead to non-vocal P-Funk analog synth."""
    return synthesize_pfunk_lead_tone(
        freq_hz,
        duration,
        velocity,
        sample_rate,
        prev_freq=prev_freq,
        voice=voice,
        pitch_bend_semitones=pitch_bend_semitones,
        mod_wheel=mod_wheel,
    )


synthesize_moog_lead_tone = synthesize_pfunk_lead_tone


def synthesize_whine_lead_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.78,
    sample_rate: int = SAMPLE_RATE,
    prev_freq: Optional[float] = None,
    voice: Optional[SynthesisVoice] = None,
    pitch_bend_semitones: Optional[np.ndarray] = None,
    mod_wheel: Optional[Union[float, np.ndarray]] = None,
) -> np.ndarray:
    """Classic G-Funk smooth high sine/portamento whine lead."""
    dur = max(0.08, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 150.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    freqs = _freq_trajectory(
        freq_hz,
        n,
        sample_rate,
        prev_freq=prev_freq,
        glide_ms=120.0,
        vibrato_hz=5.3,
        vibrato_depth=0.0065,
        note_duration_s=dur,
        vibrato_delay_s=0.18,
        vibrato_ramp_s=0.18,
        vibrato_min_duration_s=0.50,
        pitch_bend_semitones=pitch_bend_semitones,
        mod_wheel=mod_wheel,
    )
    phase = 2.0 * math.pi * np.cumsum(freqs) / float(sample_rate)
    phase_chorus = 2.0 * math.pi * np.cumsum(freqs * (2.0 ** (4.0 / 1200.0))) / float(sample_rate)
    # Silky G-Funk Minimoog whine: pure sine core + subtle detuned triangle warmth + gentle body
    sig = (
        0.76 * np.sin(phase)
        + 0.14 * _bandlimited_triangle(phase_chorus, freq_hz, sample_rate, max_harmonics=7)
        + 0.08 * np.sin(2.0 * phase)
        + 0.03 * np.sin(0.5 * phase)
    )
    cutoff = voice.filter.cutoff_hz if (voice and voice.filter) else 3200.0
    sig = _butter_filter(sig, min(3400.0, max(1600.0, cutoff)), sample_rate, btype="low", order=2)
    env = _adsr_envelope(
        n,
        sample_rate,
        attack_ms=16.0,
        decay_ms=110.0,
        sustain_level=0.84,
        release_ms=release_ms,
        note_off_sample=note_off_n,
    )
    sig = _soft_saturate(sig * env, drive=0.08, mix=0.16)
    return _finalize(sig, vel, target_peak=0.64)


def synthesize_sax_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.75,
    sample_rate: int = SAMPLE_RATE,
    prev_freq: Optional[float] = None,
    voice: Optional[SynthesisVoice] = None,
    pitch_bend_semitones: Optional[np.ndarray] = None,
    mod_wheel: Optional[Union[float, np.ndarray]] = None,
) -> np.ndarray:
    """Warm jazz / Ethio-jazz saxophone voice with reed harmonics & formant body."""
    dur = max(0.08, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 130.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    freqs = _freq_trajectory(
        freq_hz,
        n,
        sample_rate,
        prev_freq=prev_freq,
        glide_ms=22.0,
        vibrato_hz=5.0,
        vibrato_depth=0.0085,
        note_duration_s=dur,
        vibrato_delay_s=0.18,
        vibrato_ramp_s=0.18,
        vibrato_min_duration_s=0.50,
        pitch_bend_semitones=pitch_bend_semitones,
        mod_wheel=mod_wheel,
    )
    phase = 2.0 * math.pi * np.cumsum(freqs) / float(sample_rate)
    # Saxophone harmonic rolloff (strong 1-4th harmonics, soft upper partials)
    sig = (
        0.55 * np.sin(phase)
        + 0.34 * np.sin(2.0 * phase)
        + 0.22 * np.sin(3.0 * phase)
        + 0.14 * np.sin(4.0 * phase)
        + 0.08 * np.sin(5.0 * phase)
        + 0.04 * np.sin(6.0 * phase)
    )
    formant = _bandpass_formant(sig, 780.0, 2.4, sample_rate) * 0.45 + _bandpass_formant(
        sig, 1550.0, 2.8, sample_rate
    ) * 0.30
    sig = 0.55 * sig + formant

    # Soft breath onset (band-limited 700-2200 Hz, very low level so flatness stays low)
    rng = np.random.default_rng(int(freq_hz * 100) & 0xFFFFFFFF)
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    breath = _bandpass_formant(rng.standard_normal(n), 1400.0, 2.0, sample_rate)
    breath *= 0.025 * vel * np.exp(-t / 0.07)

    cutoff = min(2800.0, 1450.0 + 1000.0 * vel)
    sig = _butter_filter(sig + breath, cutoff, sample_rate, btype="low", order=2)
    env = _adsr_envelope(
        n,
        sample_rate,
        attack_ms=30.0,
        decay_ms=130.0,
        sustain_level=0.76,
        release_ms=release_ms,
        note_off_sample=note_off_n,
    )
    sig = _soft_saturate(sig * env, drive=0.09, mix=0.18)
    return _finalize(sig, vel, target_peak=0.70)


def synthesize_warm_pad_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.7,
    sample_rate: int = SAMPLE_RATE,
    voice: Optional[SynthesisVoice] = None,
) -> np.ndarray:
    """Lush velocity-sensitive low-passed warm synth pad."""
    dur = max(0.12, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 180.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate, min_duration=0.12)
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    p0 = 2.0 * math.pi * freq_hz * t
    p1 = 2.0 * math.pi * (freq_hz * 1.004) * t
    p2 = 2.0 * math.pi * (freq_hz * 0.996) * t
    sig = (
        0.50 * np.sin(p0)
        + 0.25 * _bandlimited_saw(p1, freq_hz, sample_rate, max_harmonics=6)
        + 0.25 * _bandlimited_saw(p2, freq_hz, sample_rate, max_harmonics=6)
    )
    cutoff = voice.filter.cutoff_hz if (voice and voice.filter) else 1600.0
    sig = _butter_filter(sig, min(2200.0, max(700.0, cutoff * (0.7 + 0.4 * vel))), sample_rate, btype="low", order=2)
    env = _adsr_envelope(
        n,
        sample_rate,
        attack_ms=85.0,
        decay_ms=260.0,
        sustain_level=0.72,
        release_ms=release_ms,
        note_off_sample=note_off_n,
    )
    return _finalize(sig * env, vel, target_peak=0.58)


def synthesize_clean_808_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.85,
    sample_rate: int = SAMPLE_RATE,
    *,
    distorted: bool = False,
) -> np.ndarray:
    """Controlled warm 808 sub bass with gentle pitch attack and clean low-pass."""
    dur = max(0.12, float(duration))
    n = max(32, int(dur * sample_rate))
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    # Tight punchy pitch drop from 2.2x -> fundamental in 22ms
    pitch = freq_hz * (1.0 + 1.2 * np.exp(-t / 0.022))
    phase = 2.0 * math.pi * np.cumsum(pitch) / float(sample_rate)
    sig = 0.88 * np.sin(phase) + 0.12 * np.sin(2.0 * phase) * np.exp(-t / 0.18)

    env = np.exp(-t / max(0.28, dur * 0.85))
    attack = np.clip(t / 0.004, 0.0, 1.0)
    sig = sig * env * attack
    sig = _soft_saturate(sig, drive=0.28 if distorted else 0.10, mix=0.35 if distorted else 0.18)
    sig = _butter_filter(sig, 420.0 if distorted else 260.0, sample_rate, btype="low", order=2)
    return _finalize(sig, vel, target_peak=0.86)


def synthesize_warm_krar_tone(
    freq_hz: float,
    duration: float,
    velocity: float = 0.75,
    sample_rate: int = SAMPLE_RATE,
) -> np.ndarray:
    """Warm, naturally ringing nylon/gut Ethiopian krar bowl-lyre tone.

    Unlike raw short-truncated Karplus-Strong plucks, this enforces a natural
    open-string acoustic ring (>= 1.15s) with warm wooden-bowl body formants
    (340 Hz & 720 Hz) and smooth low-pass damping so plucks sound organic & lush.
    """
    # Open lyre strings ring naturally even when MIDI note_off arrives early!
    ring_dur = max(1.15, float(duration) + 0.45)
    n = max(64, int(ring_dur * sample_rate))
    t = np.arange(n, dtype=np.float64) / float(sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))

    # Nylon/gut plucked string harmonics (strong warm fundamental + 2nd/3rd, fast high-harmonic decay)
    p = 2.0 * math.pi * freq_hz * t
    sig = (
        0.58 * np.sin(p) * np.exp(-t / 0.72)
        + 0.28 * np.sin(2.0 * p) * np.exp(-t / 0.42)
        + 0.14 * np.sin(3.0 * p) * np.exp(-t / 0.24)
        + 0.07 * np.sin(4.0 * p) * np.exp(-t / 0.14)
        + 0.03 * np.sin(5.0 * p) * np.exp(-t / 0.08)
    )
    # Soft finger/plectrum thumb attack transient (warm, band-limited 400-1800 Hz — zero harsh buzz)
    rng = np.random.default_rng(int(freq_hz * 100) & 0xFFFFFFFF)
    pluck = _bandpass_formant(rng.standard_normal(n), 950.0, 1.8, sample_rate)
    pluck *= 0.12 * vel * np.exp(-t / 0.014)

    # Goatskin-covered wooden bowl resonance (warm midrange body)
    body = _bandpass_formant(sig, 360.0, 2.2, sample_rate) * 0.32 + _bandpass_formant(
        sig, 740.0, 2.5, sample_rate
    ) * 0.20
    raw = (sig + body + pluck) * np.clip(t / 0.005, 0.0, 1.0)
    raw = _butter_filter(raw, 1950.0 + 650.0 * vel, sample_rate, btype="low", order=2)
    raw = _soft_saturate(raw, drive=0.07, mix=0.14)
    return _finalize(raw, vel, target_peak=0.66)


def synthesize_warm_kebero_hit(
    pitch: int,
    velocity: float = 0.8,
    sample_rate: int = SAMPLE_RATE,
) -> np.ndarray:
    """Warm organic goatskin Ethiopian kebero drum (deep doom 63/50 or warm hand slap 62/51)."""
    vel = max(0.1, min(1.0, float(velocity)))
    is_slap = pitch in (51, 52, 60, 62)
    dur = 0.24 if is_slap else 0.44
    n = max(64, int(dur * sample_rate))
    t = np.arange(n, dtype=np.float64) / float(sample_rate)

    if is_slap:
        # Warm dry goatskin hand slap (NO harsh >3kHz white-noise hiss)
        f_env = 220.0 + 180.0 * np.exp(-t / 0.016)
        phase = 2.0 * math.pi * np.cumsum(f_env) / float(sample_rate)
        skin = np.sin(phase) * np.exp(-t / 0.065)
        rng = np.random.default_rng((pitch * 997 + int(vel * 100)) & 0xFFFFFFFF)
        palm = _bandpass_formant(rng.standard_normal(n), 1050.0, 1.6, sample_rate) * np.exp(-t / 0.022)
        sig = 0.65 * skin + 0.35 * palm
        sig = _butter_filter(sig, 2400.0, sample_rate, btype="low", order=2)
    else:
        # Deep resonant kebero large goatskin head ("doom", ~96-145 Hz — warm & woody, not sub-808)
        f_env = 96.0 + 68.0 * np.exp(-t / 0.026)
        phase = 2.0 * math.pi * np.cumsum(f_env) / float(sample_rate)
        body = (0.78 * np.sin(phase) + 0.22 * np.sin(1.58 * phase) * np.exp(-t / 0.09)) * np.exp(-t / 0.16)
        rng = np.random.default_rng((pitch * 997 + int(vel * 100)) & 0xFFFFFFFF)
        thump = _bandpass_formant(rng.standard_normal(n), 320.0, 1.5, sample_rate) * np.exp(-t / 0.018)
        sig = body + 0.22 * thump
        sig = _butter_filter(sig, 1200.0, sample_rate, btype="low", order=2)

    sig *= np.clip(t / 0.0025, 0.0, 1.0)
    return _finalize(sig, vel, target_peak=0.80)


def synthesize_patch_note(
    patch_or_name: Union[InstrumentPatch, str],
    freq_hz: float,
    duration: float,
    velocity: float = 0.78,
    sample_rate: int = SAMPLE_RATE,
    *,
    prev_freq: Optional[float] = None,
    genre: Optional[str] = None,
    pattern_hint: Optional[str] = None,
    pitch_bend_semitones: Optional[np.ndarray] = None,
    mod_wheel: Optional[Union[float, np.ndarray]] = None,
) -> np.ndarray:
    """Synthesize a single note from an InstrumentPatch or family/hint name."""
    patch: Optional[InstrumentPatch]
    if isinstance(patch_or_name, InstrumentPatch):
        patch = patch_or_name
        family = patch.patch_profile.family
    else:
        patch = get_instrument_patch(patch_or_name, genre=genre, pattern_hint=pattern_hint)
        family = patch.patch_profile.family if patch is not None else str(patch_or_name).strip().lower()

    voice = patch.synthesis_voice if patch is not None else None

    if family in ("talkbox", "pfunk_lead", "moog_lead", "pfunk_synth_lead"):
        return synthesize_pfunk_lead_tone(
            freq_hz,
            duration,
            velocity,
            sample_rate,
            prev_freq=prev_freq,
            voice=voice,
            pitch_bend_semitones=pitch_bend_semitones,
            mod_wheel=mod_wheel,
        )
    if family in ("whine_lead", "sine_whistle", "smooth_whistle", "whistle_lead"):
        return synthesize_whine_lead_tone(
            freq_hz,
            duration,
            velocity,
            sample_rate,
            prev_freq=prev_freq,
            voice=voice,
            pitch_bend_semitones=pitch_bend_semitones,
            mod_wheel=mod_wheel,
        )
    if family == "moog_bass":
        return synthesize_moog_bass_tone(
            freq_hz,
            duration,
            velocity,
            sample_rate,
            prev_freq=prev_freq,
            voice=voice,
            pitch_bend_semitones=pitch_bend_semitones,
        )
    if family == "rhodes":
        return synthesize_rhodes_tone(freq_hz, duration, velocity, sample_rate, voice=voice)
    if family == "sax":
        return synthesize_sax_tone(
            freq_hz,
            duration,
            velocity,
            sample_rate,
            prev_freq=prev_freq,
            voice=voice,
            pitch_bend_semitones=pitch_bend_semitones,
            mod_wheel=mod_wheel,
        )
    if family == "sub_808":
        return synthesize_clean_808_tone(freq_hz, duration, velocity, sample_rate, distorted=False)
    if family == "pad":
        return synthesize_warm_pad_tone(freq_hz, duration, velocity, sample_rate, voice=voice)
    if family in ("krar", "krar_warm"):
        return synthesize_warm_krar_tone(freq_hz, duration, velocity, sample_rate)

    # Generic SynthesisVoice path
    dur = max(0.08, float(duration))
    release_ms = voice.amp_envelope.release_ms if (voice and voice.amp_envelope) else 120.0
    note_off_n, n = _allocate_note_samples(dur, release_ms, sample_rate)
    vel = max(0.1, min(1.0, float(velocity)))
    freqs = _freq_trajectory(
        freq_hz,
        n,
        sample_rate,
        prev_freq=prev_freq,
        glide_ms=18.0,
        note_duration_s=dur,
        pitch_bend_semitones=pitch_bend_semitones,
        mod_wheel=mod_wheel,
    )
    phase = 2.0 * math.pi * np.cumsum(freqs) / float(sample_rate)

    sig = np.zeros(n, dtype=np.float64)
    oscs = voice.oscillators if (voice and voice.oscillators) else []
    if not oscs:
        sig = np.sin(phase)
    else:
        for osc in oscs:
            detune = 2.0 ** (osc.detune_cents / 1200.0)
            p = phase * detune + osc.phase_offset
            alg = osc.algorithm
            if alg == "sine":
                sig += osc.level * np.sin(p)
            elif alg == "triangle":
                sig += osc.level * _bandlimited_triangle(p, freq_hz * detune, sample_rate, max_harmonics=9)
            elif alg == "saw":
                sig += osc.level * _bandlimited_saw(p, freq_hz * detune, sample_rate, max_harmonics=10)
            elif alg in ("square", "pulse"):
                sig += osc.level * _bandlimited_pulse(p, freq_hz * detune, sample_rate, duty=osc.duty_cycle)
            else:
                sig += osc.level * np.sin(p)

    if voice and voice.amp_envelope:
        ae = voice.amp_envelope
        env = _adsr_envelope(
            n,
            sample_rate,
            attack_ms=ae.attack_ms,
            decay_ms=ae.decay_ms,
            sustain_level=ae.sustain_level,
            release_ms=ae.release_ms,
            note_off_sample=note_off_n,
        )
    else:
        env = _adsr_envelope(n, sample_rate, release_ms=release_ms, note_off_sample=note_off_n)
    sig *= env

    if voice and voice.filter:
        vmap_delta = voice.velocity_map.cutoff_delta_hz if voice.velocity_map else 0.0
        cutoff = max(180.0, min(6000.0, voice.filter.cutoff_hz + vmap_delta * (vel - 0.5)))
        btype = "high" if voice.filter.mode == "highpass" else "low"
        sig = _butter_filter(sig, cutoff, sample_rate, btype=btype, order=2)
    else:
        sig = _butter_filter(sig, 3200.0, sample_rate, btype="low", order=2)

    if voice and voice.saturation and voice.saturation.model != "none":
        sig = _soft_saturate(sig, drive=voice.saturation.drive, mix=voice.saturation.mix)

    return _finalize(sig, vel, target_peak=0.72)


__all__ = [
    "synthesize_rhodes_tone",
    "synthesize_moog_bass_tone",
    "synthesize_pfunk_lead_tone",
    "synthesize_moog_lead_tone",
    "synthesize_talkbox_tone",
    "synthesize_whine_lead_tone",
    "synthesize_sax_tone",
    "synthesize_warm_pad_tone",
    "synthesize_clean_808_tone",
    "synthesize_warm_krar_tone",
    "synthesize_warm_kebero_hit",
    "synthesize_patch_note",
]
