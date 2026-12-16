"""
Output Analyzer Module — Gives the AI System "Ears"

Post-render audio analysis that compares the generated WAV against genre
expectations. Detects issues like:
  - Drums present in classical/acoustic genres
  - Synthetic vs acoustic piano timbre
  - Genre mismatch (spectral features outside expected range)
  - Dynamic range / loudness problems

Uses librosa (already installed) + scipy for all analysis. No external
dependencies beyond what the project already has.

Architecture:
  OutputSpectralAnalyzer  → Extract spectral features from rendered WAV
  InstrumentDetector      → Detect drums, piano type, harmonic/percussive ratio
  GenreMatchScorer        → Score features against AUDIO_GENRE_TARGETS
  OutputAnalysisReport    → Result dataclass with score, issues, corrections
"""

import logging
import numpy as np
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Tuple, cast

logger = logging.getLogger(__name__)

try:
    import librosa

    HAS_LIBROSA = True
except ImportError:
    HAS_LIBROSA = False

try:
    from scipy import fft as scipy_fft
    from scipy import ndimage as scipy_ndimage
    from scipy import signal as scipy_signal

    HAS_SCIPY = True
except ImportError:
    HAS_SCIPY = False

try:
    import soundfile as sf

    HAS_SOUNDFILE = True
except ImportError:
    HAS_SOUNDFILE = False

from .utils import SAMPLE_RATE
from .genre_pack_adapter import (
    get_runtime_spec as _get_genre_pack_runtime_spec,
    is_rock_family_genre as _is_rock_family_genre,
)


# =============================================================================
# AUDIO GENRE TARGETS — Expected rendered-output characteristics per genre
# =============================================================================

AUDIO_GENRE_TARGETS: Dict[str, Dict[str, Any]] = {
    "neo_soul": {
        "spectral_centroid_range": (900, 3200),
        "spectral_rolloff_max": 9500,
        "spectral_flatness_max": 0.10,
        "harmonic_ratio_min": 0.58,
        "drum_presence_range": (0.08, 0.28),
        "onset_density_range": (1.2, 4.0),
        "dynamic_range_min_db": 8,
        "expected_timbres": ["acoustic_piano", "piano"],
        "forbidden_timbres": ["electronic_drums", "808"],
    },
    "rnb_neosoul": {
        "spectral_centroid_range": (900, 3200),
        "spectral_rolloff_max": 9500,
        "spectral_flatness_max": 0.10,
        "harmonic_ratio_min": 0.58,
        "drum_presence_range": (0.08, 0.28),
        "onset_density_range": (1.2, 4.0),
        "dynamic_range_min_db": 8,
        "expected_timbres": ["acoustic_piano", "piano"],
        "forbidden_timbres": ["electronic_drums", "808"],
    },
    "rnb": {
        "spectral_centroid_range": (900, 3600),
        "spectral_rolloff_max": 10500,
        "spectral_flatness_max": 0.12,
        "harmonic_ratio_min": 0.52,
        "drum_presence_range": (0.10, 0.35),
        "onset_density_range": (1.4, 4.8),
        "dynamic_range_min_db": 7,
        "expected_timbres": ["acoustic_piano", "piano"],
    },
    "trap_soul": {
        "spectral_centroid_range": (1000, 3600),
        "spectral_rolloff_max": 11000,
        "spectral_flatness_max": 0.14,
        "harmonic_ratio_min": 0.45,
        "drum_presence_range": (0.12, 0.40),
        "onset_density_range": (1.8, 5.5),
        "dynamic_range_min_db": 5,
    },
    "classical": {
        "spectral_centroid_range": (600, 2500),
        "spectral_rolloff_max": 8000,
        "spectral_flatness_max": 0.05,
        "onset_strength_max": 0.4,
        "harmonic_ratio_min": 0.70,
        "drum_presence_max": 0.10,
        "dynamic_range_min_db": 12,
        "expected_timbres": ["acoustic_piano", "strings"],
        "forbidden_timbres": ["synth_piano", "electronic_drums", "808"],
    },
    "cinematic": {
        "spectral_centroid_range": (700, 3000),
        "spectral_rolloff_max": 10000,
        "spectral_flatness_max": 0.08,
        "harmonic_ratio_min": 0.55,
        "drum_presence_max": 0.25,
        "dynamic_range_min_db": 10,
        "expected_timbres": ["piano", "strings", "brass"],
        "forbidden_timbres": ["808", "electronic_drums"],
    },
    "g_funk": {
        "spectral_centroid_range": (1000, 3500),
        "spectral_rolloff_max": 12000,
        "spectral_flatness_max": 0.15,
        "harmonic_ratio_min": 0.40,
        "drum_presence_range": (0.15, 0.60),
        "sub_bass_energy_min": 0.15,
        "dynamic_range_min_db": 6,
    },
    "trap": {
        "spectral_centroid_range": (1500, 4000),
        "spectral_flatness_max": 0.20,
        "harmonic_ratio_min": 0.30,
        "sub_bass_energy_min": 0.30,
        "drum_presence_range": (0.20, 0.70),
        "dynamic_range_min_db": 4,
    },
    "lofi": {
        "spectral_centroid_range": (500, 2500),
        "spectral_rolloff_max": 8000,
        "spectral_flatness_max": 0.10,
        "harmonic_ratio_min": 0.50,
        "drum_presence_range": (0.10, 0.40),
        "dynamic_range_min_db": 6,
    },
    "boom_bap": {
        "spectral_centroid_range": (800, 3000),
        "spectral_flatness_max": 0.12,
        "harmonic_ratio_min": 0.40,
        "drum_presence_range": (0.20, 0.55),
        "dynamic_range_min_db": 6,
    },
    "jazz": {
        "spectral_centroid_range": (600, 2800),
        "spectral_rolloff_max": 10000,
        "spectral_flatness_max": 0.06,
        "harmonic_ratio_min": 0.60,
        "drum_presence_range": (0.05, 0.30),
        "dynamic_range_min_db": 10,
    },
    "pop": {
        "spectral_centroid_range": (1000, 4000),
        "spectral_rolloff_max": 14000,
        "spectral_flatness_max": 0.15,
        "harmonic_ratio_min": 0.40,
        "drum_presence_range": (0.15, 0.50),
        "dynamic_range_min_db": 4,
    },
    "rock": {
        "spectral_centroid_range": (1000, 4500),
        "spectral_rolloff_max": 14000,
        "spectral_flatness_max": 0.18,
        "harmonic_ratio_min": 0.42,
        "drum_presence_range": (0.12, 0.50),
        "onset_density_range": (1.5, 6.5),
        "dynamic_range_min_db": 5,
        "expected_timbres": ["electric_guitar", "bass_guitar", "live_drums"],
        "forbidden_timbres": ["808", "sub_bass", "trap_kit"],
        "sub_bass_energy_max": 0.16,
        "required_drum_parts": ["kick", "snare_or_clap", "hihats"],
    },
    "classic_rock": {
        "spectral_centroid_range": (800, 3800),
        "spectral_rolloff_max": 12500,
        "spectral_flatness_max": 0.14,
        "harmonic_ratio_min": 0.50,
        "drum_presence_range": (0.10, 0.42),
        "onset_density_range": (1.2, 5.2),
        "dynamic_range_min_db": 8,
        "expected_timbres": ["electric_guitar", "bass_guitar", "live_drums"],
        "forbidden_timbres": ["808", "sub_bass", "trap_kit"],
        "sub_bass_energy_max": 0.12,
        "required_drum_parts": ["kick", "snare_or_clap", "hihats"],
    },
    "alternative_rock": {
        "spectral_centroid_range": (1000, 4600),
        "spectral_rolloff_max": 14500,
        "spectral_flatness_max": 0.18,
        "harmonic_ratio_min": 0.42,
        "drum_presence_range": (0.12, 0.50),
        "onset_density_range": (1.4, 6.2),
        "dynamic_range_min_db": 6,
        "expected_timbres": ["electric_guitar", "bass_guitar", "live_drums"],
        "forbidden_timbres": ["808", "sub_bass", "trap_kit"],
        "sub_bass_energy_max": 0.16,
        "required_drum_parts": ["kick", "snare_or_clap", "hihats"],
    },
    "grunge": {
        "spectral_centroid_range": (900, 4400),
        "spectral_rolloff_max": 14000,
        "spectral_flatness_max": 0.20,
        "harmonic_ratio_min": 0.38,
        "drum_presence_range": (0.12, 0.55),
        "onset_density_range": (1.4, 6.0),
        "dynamic_range_min_db": 6,
        "expected_timbres": ["electric_guitar", "bass_guitar", "live_drums"],
        "forbidden_timbres": ["808", "sub_bass", "trap_kit"],
        "sub_bass_energy_max": 0.18,
        "required_drum_parts": ["kick", "snare_or_clap", "hihats"],
    },
    "punk_rock": {
        "spectral_centroid_range": (1200, 5000),
        "spectral_rolloff_max": 15000,
        "spectral_flatness_max": 0.20,
        "harmonic_ratio_min": 0.35,
        "drum_presence_range": (0.15, 0.60),
        "onset_density_range": (2.0, 8.0),
        "dynamic_range_min_db": 5,
        "expected_timbres": ["electric_guitar", "bass_guitar", "live_drums"],
        "forbidden_timbres": ["808", "sub_bass", "trap_kit"],
        "sub_bass_energy_max": 0.15,
        "required_drum_parts": ["kick", "snare_or_clap", "hihats"],
    },
    "indie_rock": {
        "spectral_centroid_range": (800, 4200),
        "spectral_rolloff_max": 13000,
        "spectral_flatness_max": 0.16,
        "harmonic_ratio_min": 0.45,
        "drum_presence_range": (0.10, 0.45),
        "onset_density_range": (1.2, 5.5),
        "dynamic_range_min_db": 7,
        "expected_timbres": ["electric_guitar", "bass_guitar", "live_drums"],
        "forbidden_timbres": ["808", "sub_bass", "trap_kit"],
        "sub_bass_energy_max": 0.14,
        "required_drum_parts": ["kick", "snare_or_clap", "hihats"],
    },
    "house": {
        "spectral_centroid_range": (1200, 4200),
        "spectral_rolloff_max": 13000,
        "spectral_flatness_max": 0.18,
        "harmonic_ratio_min": 0.35,
        "drum_presence_range": (0.18, 0.55),
        "onset_density_range": (2.5, 6.5),
        "dynamic_range_min_db": 4,
    },
    "ambient": {
        "spectral_centroid_range": (400, 2600),
        "spectral_rolloff_max": 9000,
        "spectral_flatness_max": 0.12,
        "harmonic_ratio_min": 0.55,
        "drum_presence_max": 0.18,
        "onset_density_range": (0.0, 2.0),
        "dynamic_range_min_db": 9,
    },
    "ethiopian": {
        "spectral_centroid_range": (700, 3200),
        "spectral_rolloff_max": 10500,
        "spectral_flatness_max": 0.09,
        "harmonic_ratio_min": 0.55,
        "drum_presence_range": (0.08, 0.38),
        "onset_density_range": (1.2, 5.0),
        "dynamic_range_min_db": 8,
    },
    "ethio_jazz": {
        "spectral_centroid_range": (800, 3400),
        "spectral_rolloff_max": 11000,
        "spectral_flatness_max": 0.10,
        "harmonic_ratio_min": 0.52,
        "drum_presence_range": (0.10, 0.35),
        "onset_density_range": (1.4, 4.8),
        "dynamic_range_min_db": 8,
        "expected_timbres": ["piano", "brass"],
        "sub_bass_energy_max": 0.16,
        "required_drum_parts": ["kick", "snare_or_clap"],
    },
    "eskista": {
        "spectral_centroid_range": (900, 3600),
        "spectral_rolloff_max": 11500,
        "spectral_flatness_max": 0.12,
        "harmonic_ratio_min": 0.45,
        "drum_presence_range": (0.16, 0.45),
        "onset_density_range": (2.2, 6.0),
        "dynamic_range_min_db": 6,
    },
    "ethiopian_traditional": {
        "spectral_centroid_range": (600, 2800),
        "spectral_rolloff_max": 9500,
        "spectral_flatness_max": 0.08,
        "harmonic_ratio_min": 0.60,
        "drum_presence_range": (0.10, 0.32),
        "onset_density_range": (1.0, 4.2),
        "dynamic_range_min_db": 8,
    },
}


# =============================================================================
# DATA CLASSES
# =============================================================================


@dataclass
class SpectralFeatures:
    """Spectral features extracted from the rendered output."""

    centroid_hz: float = 0.0
    rolloff_hz: float = 0.0
    bandwidth_hz: float = 0.0
    flatness: float = 0.0
    zero_crossing_rate: float = 0.0
    mfcc_mean: List[float] = field(default_factory=list)
    mfcc_variance: float = 0.0
    spectral_contrast: List[float] = field(default_factory=list)
    rms_mean: float = 0.0
    rms_max: float = 0.0
    dynamic_range_db: float = 0.0
    sub_bass_energy_ratio: float = 0.0
    integrated_lufs: Optional[float] = None
    silence_ratio: Optional[float] = None
    peak_dbfs: Optional[float] = None
    clipping_ratio: Optional[float] = None
    stereo_width: Optional[float] = None


@dataclass
class DrumDetection:
    """Results from drum detection in the output."""

    drums_present: bool = False
    percussive_ratio: float = 0.0
    has_kick: bool = False
    has_snare_or_clap: bool = False
    has_hihats: bool = False
    onset_density: float = 0.0


@dataclass
class PianoTypeDetection:
    """Results from piano type detection."""

    piano_detected: bool = False
    piano_type: str = "unknown"  # "acoustic", "synthetic", "unknown"
    confidence: float = 0.0
    inharmonicity_score: float = 0.0
    attack_noisiness: float = 0.0
    mfcc_temporal_variance: float = 0.0


@dataclass
class AnalysisIssue:
    """A single issue detected in the output."""

    severity: str = "warning"  # "info", "warning", "error"
    category: str = ""  # "drums", "timbre", "genre", "dynamics"
    message: str = ""
    metric_name: str = ""
    actual_value: float = 0.0
    expected_range: str = ""


@dataclass
class CorrectionSuggestion:
    """A suggested correction for a detected issue."""

    action: str = ""  # "mute_drums", "swap_instrument", "adjust_eq", "re_render"
    target: str = ""  # "drums", "piano", "bass", etc.
    detail: str = ""  # Human-readable description
    priority: int = 0  # 0=highest


@dataclass
class OutputAnalysisReport:
    """Complete analysis report for a rendered audio file."""

    audio_path: str = ""
    target_genre: str = ""
    genre_match_score: float = 0.0
    spectral: Optional[SpectralFeatures] = None
    drums: Optional[DrumDetection] = None
    piano: Optional[PianoTypeDetection] = None
    issues: List[AnalysisIssue] = field(default_factory=list)
    corrections: List[CorrectionSuggestion] = field(default_factory=list)
    passed: bool = False
    analysis_error: str = ""
    genre_pack_mix_audit: Optional[Dict[str, Any]] = None

    def to_dict(self) -> Dict[str, Any]:
        """Serialize to dictionary for render report / JSON-RPC."""
        result: Dict[str, Any] = {
            "audio_path": self.audio_path,
            "target_genre": self.target_genre,
            "genre_match_score": round(self.genre_match_score, 3),
            "passed": self.passed,
        }
        if self.spectral:
            spectral_dict: Dict[str, Any] = {
                "centroid_hz": round(self.spectral.centroid_hz, 1),
                "rolloff_hz": round(self.spectral.rolloff_hz, 1),
                "bandwidth_hz": round(self.spectral.bandwidth_hz, 1),
                "flatness": round(self.spectral.flatness, 4),
                "dynamic_range_db": round(self.spectral.dynamic_range_db, 1),
                "sub_bass_energy_ratio": round(
                    self.spectral.sub_bass_energy_ratio, 4
                ),
                "mfcc_variance": round(self.spectral.mfcc_variance, 2),
            }
            if self.spectral.integrated_lufs is not None:
                spectral_dict["integrated_lufs"] = round(
                    float(self.spectral.integrated_lufs), 2
                )
            if self.spectral.silence_ratio is not None:
                spectral_dict["silence_ratio"] = round(
                    float(self.spectral.silence_ratio), 4
                )
            if self.spectral.peak_dbfs is not None:
                spectral_dict["peak_dbfs"] = round(
                    float(self.spectral.peak_dbfs), 2
                )
            if self.spectral.clipping_ratio is not None:
                spectral_dict["clipping_ratio"] = round(
                    float(self.spectral.clipping_ratio), 6
                )
            if self.spectral.stereo_width is not None:
                spectral_dict["stereo_width"] = round(
                    float(self.spectral.stereo_width), 4
                )
            result["spectral"] = spectral_dict
        if self.drums:
            result["drums"] = {
                "drums_present": self.drums.drums_present,
                "percussive_ratio": round(self.drums.percussive_ratio, 3),
                "has_kick": self.drums.has_kick,
                "has_snare_or_clap": self.drums.has_snare_or_clap,
                "has_hihats": self.drums.has_hihats,
                "onset_density": round(self.drums.onset_density, 2),
            }
        if self.piano:
            result["piano"] = {
                "piano_detected": self.piano.piano_detected,
                "piano_type": self.piano.piano_type,
                "confidence": round(self.piano.confidence, 3),
                "inharmonicity_score": round(self.piano.inharmonicity_score, 4),
                "attack_noisiness": round(self.piano.attack_noisiness, 4),
                "mfcc_temporal_variance": round(
                    self.piano.mfcc_temporal_variance, 2
                ),
            }
        if self.issues:
            result["issues"] = [
                {
                    "severity": i.severity,
                    "category": i.category,
                    "message": i.message,
                }
                for i in self.issues
            ]
        if self.corrections:
            result["corrections"] = [
                {
                    "action": c.action,
                    "target": c.target,
                    "detail": c.detail,
                    "priority": c.priority,
                }
                for c in self.corrections
            ]
        if self.analysis_error:
            result["analysis_error"] = self.analysis_error
        if self.genre_pack_mix_audit is not None:
            result["genre_pack_mix_audit"] = dict(self.genre_pack_mix_audit)
        return result


# =============================================================================
# SPECTRAL ANALYZER
# =============================================================================


class OutputSpectralAnalyzer:
    """Extract spectral features from a rendered WAV file."""

    def __init__(self, sr: int = SAMPLE_RATE):
        self.sr = sr

    def analyze(self, audio: np.ndarray, sr: int) -> SpectralFeatures:
        """Analyze audio array and return spectral features."""
        if not HAS_LIBROSA:
            logger.warning("librosa not available — spectral analysis skipped")
            return SpectralFeatures()

        features = SpectralFeatures()

        # Ensure mono
        if len(audio.shape) > 1:
            audio = np.mean(audio, axis=1)

        # Spectral centroid (perceived brightness)
        centroid = librosa.feature.spectral_centroid(y=audio, sr=sr)
        features.centroid_hz = float(np.mean(centroid))

        # Spectral rolloff (high-freq cutoff)
        rolloff = librosa.feature.spectral_rolloff(y=audio, sr=sr)
        features.rolloff_hz = float(np.mean(rolloff))

        # Spectral bandwidth
        bw = librosa.feature.spectral_bandwidth(y=audio, sr=sr)
        features.bandwidth_hz = float(np.mean(bw))

        # Spectral flatness (noise vs tonal: 0=tonal, 1=noise)
        flatness = librosa.feature.spectral_flatness(y=audio)
        features.flatness = float(np.mean(flatness))

        # Zero crossing rate (percussiveness indicator)
        zcr = librosa.feature.zero_crossing_rate(y=audio)
        features.zero_crossing_rate = float(np.mean(zcr))

        # MFCCs for timbral fingerprint
        mfccs = librosa.feature.mfcc(y=audio, sr=sr, n_mfcc=13)
        features.mfcc_mean = np.mean(mfccs, axis=1).tolist()
        features.mfcc_variance = float(np.mean(np.var(mfccs, axis=1)))

        # Spectral contrast (peak-valley ratio per octave band)
        contrast = librosa.feature.spectral_contrast(y=audio, sr=sr)
        features.spectral_contrast = np.mean(contrast, axis=1).tolist()

        # RMS energy and dynamic range
        rms = librosa.feature.rms(y=audio)[0]
        features.rms_mean = float(np.mean(rms))
        features.rms_max = float(np.max(rms))
        rms_nonzero = rms[rms > 1e-10]
        if len(rms_nonzero) > 0:
            features.dynamic_range_db = float(
                20.0 * np.log10(np.max(rms_nonzero) / np.min(rms_nonzero))
            )

        # Silence ratio: fraction of frames below -60 dBFS (RMS < 1e-3)
        if len(rms) > 0:
            features.silence_ratio = float(np.mean(rms < 1e-3))
        else:
            features.silence_ratio = 1.0

        # Integrated loudness estimate (ITU-R BS.1770 K-weighted approximation in LUFS)
        audio_f64 = np.asarray(audio, dtype=np.float64)
        audio_energy = float(np.sum(audio_f64 ** 2))
        if audio_energy > 1e-12 and len(audio_f64) > 0:
            weighted: np.ndarray = audio_f64
            if HAS_SCIPY and sr > 1000:
                try:
                    nyq = sr / 2.0
                    hp_b, hp_a = cast(
                        Tuple[Any, Any],
                        scipy_signal.butter(
                            2, min(0.99, 38.0 / nyq), btype="high", output="ba"
                        ),
                    )
                    filtered = scipy_signal.lfilter(hp_b, hp_a, weighted)
                    if isinstance(filtered, tuple):
                        filtered = filtered[0]
                    weighted = np.asarray(filtered, dtype=np.float64)
                except Exception:
                    weighted = audio_f64
            mean_sq = float(np.mean(weighted ** 2))
            if mean_sq > 1e-12:
                est_lufs = -0.691 + 10.0 * float(np.log10(mean_sq))
                features.integrated_lufs = float(np.clip(est_lufs, -70.0, 0.0))
            else:
                features.integrated_lufs = -70.0
        else:
            features.integrated_lufs = -70.0

        # Sub-bass / 808 energy ratio: frequency-domain energy below ~90 Hz
        # divided by total spectral energy. Silence and near-silence fail open.
        if audio_energy > 1e-12 and len(audio) > 0:
            spectrum = np.fft.rfft(audio)
            power = np.abs(spectrum) ** 2
            total_power = float(np.sum(power))
            if total_power > 1e-12:
                freqs = np.fft.rfftfreq(len(audio), d=1.0 / sr)
                sub_power = float(np.sum(power[freqs < 90.0]))
                features.sub_bass_energy_ratio = float(
                    np.clip(sub_power / total_power, 0.0, 1.0)
                )

        return features


# =============================================================================
# INSTRUMENT DETECTOR
# =============================================================================


class InstrumentDetector:
    """Detect presence and type of instruments in rendered audio."""

    def detect_drums(self, audio: np.ndarray, sr: int) -> DrumDetection:
        """Detect drums using harmonic-percussive source separation."""
        if not HAS_LIBROSA:
            return DrumDetection()

        result = DrumDetection()

        # Mono
        if len(audio.shape) > 1:
            audio = np.mean(audio, axis=1)

        # HPSS — separate harmonic and percussive components
        harmonic, percussive = librosa.effects.hpss(audio)

        total_energy = float(np.sum(audio**2)) + 1e-10
        perc_energy = float(np.sum(percussive**2))
        result.percussive_ratio = perc_energy / total_energy
        result.drums_present = result.percussive_ratio > 0.12

        # Onset density (onsets per second)
        onset_env = librosa.onset.onset_strength(y=audio, sr=sr)
        onsets = librosa.onset.onset_detect(
            y=audio, sr=sr, onset_envelope=onset_env
        )
        duration_sec = len(audio) / sr
        result.onset_density = len(onsets) / max(duration_sec, 0.1)

        if not HAS_SCIPY:
            return result

        # Kick detection — low-frequency transients (< 200 Hz)
        nyq = sr / 2.0
        if nyq > 200:
            b, a = cast(
                Tuple[Any, Any],
                scipy_signal.butter(4, 200 / nyq, btype="low", output="ba"),
            )
            low_pass = scipy_signal.filtfilt(b, a, audio)
            low_onsets = librosa.onset.onset_detect(y=low_pass, sr=sr)
            result.has_kick = len(low_onsets) > 2

        # Hi-hat detection — high-frequency transients (> 5000 Hz)
        if nyq > 5000:
            b, a = cast(
                Tuple[Any, Any],
                scipy_signal.butter(4, 5000 / nyq, btype="high", output="ba"),
            )
            high_pass = scipy_signal.filtfilt(b, a, percussive)
            high_onsets = librosa.onset.onset_detect(y=high_pass, sr=sr)
            high_onset_density = len(high_onsets) / max(duration_sec, 0.1)
            result.has_hihats = high_onset_density > 3.0

        # Snare/clap — mid-frequency percussive energy (200–5000 Hz)
        if nyq > 5000:
            b, a = cast(
                Tuple[Any, Any],
                scipy_signal.butter(
                    4, [200 / nyq, 5000 / nyq], btype="band", output="ba"
                ),
            )
            mid_band = scipy_signal.filtfilt(b, a, percussive)
            mid_energy = float(np.sum(mid_band**2))
            snare_energy_ratio = mid_energy / (perc_energy + 1e-10)
            result.has_snare_or_clap = snare_energy_ratio > 0.3

            # GM/SoundFont rock kits can have very bright cymbal tails and
            # strong kick lows.  In those mixes, aggregate mid-band energy can
            # fall below the historical 0.30 ratio even when a clear backbeat
            # snare is present.  Add an audio-only transient fallback: count
            # mid-band onsets whose local percussive window is neither kick-
            # dominated nor pure hi-hat/air.  This preserves the old aggregate
            # gate and avoids using MIDI metadata as a shortcut.
            if not result.has_snare_or_clap and result.drums_present:
                try:
                    mid_onset_env = librosa.onset.onset_strength(
                        y=mid_band, sr=sr
                    )
                    mid_onsets = librosa.onset.onset_detect(
                        y=mid_band, sr=sr, onset_envelope=mid_onset_env
                    )

                    if len(mid_onsets) > 0:
                        b, a = cast(
                            Tuple[Any, Any],
                            scipy_signal.butter(
                                4, 200 / nyq, btype="low", output="ba"
                            ),
                        )
                        low_band = scipy_signal.filtfilt(b, a, percussive)

                        b, a = cast(
                            Tuple[Any, Any],
                            scipy_signal.butter(
                                4, 5000 / nyq, btype="high", output="ba"
                            ),
                        )
                        high_band = scipy_signal.filtfilt(b, a, percussive)

                        onset_samples = librosa.frames_to_samples(mid_onsets)
                        pre_samples = int(sr * 0.015)
                        post_samples = int(sr * 0.110)
                        qualifying_mid_transients = 0

                        for onset_sample in onset_samples:
                            start = max(0, int(onset_sample) - pre_samples)
                            end = min(len(percussive), int(onset_sample) + post_samples)
                            if end <= start:
                                continue

                            low_energy = float(np.sum(low_band[start:end] ** 2))
                            local_mid_energy = float(np.sum(mid_band[start:end] ** 2))
                            high_energy = float(np.sum(high_band[start:end] ** 2))
                            local_total = low_energy + local_mid_energy + high_energy + 1e-10

                            mid_share = local_mid_energy / local_total
                            low_share = low_energy / local_total
                            high_share = high_energy / local_total

                            if (
                                mid_share >= 0.26
                                and low_share <= 0.80
                                and high_share <= 0.70
                            ):
                                qualifying_mid_transients += 1

                        qualifying_density = qualifying_mid_transients / max(
                            duration_sec, 0.1
                        )
                        result.has_snare_or_clap = (
                            qualifying_mid_transients >= 4
                            and qualifying_density >= 0.35
                        )
                except Exception as exc:
                    logger.debug("Snare transient fallback failed: %s", exc)

        return result

    def detect_piano_type(
        self, audio: np.ndarray, sr: int
    ) -> PianoTypeDetection:
        """Detect whether piano sounds acoustic or synthetic.

        Acoustic pianos have:
          - Inharmonic partials (strings are stiff → partials drift sharp)
          - Noisy attack transient (hammer + felt + string)
          - Timbre that evolves over time (MFCC variance is high)

        Synthetic pianos have:
          - Perfectly harmonic partials
          - Clean, uniform attack
          - Static timbre (MFCC variance is low)
        """
        if not HAS_LIBROSA:
            return PianoTypeDetection()

        result = PianoTypeDetection()

        # Mono
        if len(audio.shape) > 1:
            audio = np.mean(audio, axis=1)

        # --- 1. Inharmonicity analysis ---
        # Use YIN pitch estimation to find fundamental
        f0 = librosa.yin(
            audio, fmin=50, fmax=2000, sr=sr, frame_length=4096
        )
        voiced = f0[f0 > 0]
        if len(voiced) < 5:
            # Not enough pitched content to analyze piano
            result.piano_detected = False
            return result

        result.piano_detected = True
        fundamental = float(np.median(voiced))

        # Measure inharmonicity: deviation of partials from integer multiples
        n_fft = 4096
        spectrum = np.abs(librosa.stft(audio, n_fft=n_fft))
        avg_spectrum = np.mean(spectrum, axis=1)
        freqs = librosa.fft_frequencies(sr=sr, n_fft=n_fft)

        inharmonicity_scores: List[float] = []
        for n in range(2, min(8, int((sr / 2) / fundamental))):
            expected = fundamental * n
            # Search within ±3% of expected frequency
            search_lo = expected * 0.97
            search_hi = expected * 1.03
            mask = (freqs >= search_lo) & (freqs <= search_hi)
            if not np.any(mask):
                continue
            masked_spectrum = avg_spectrum.copy()
            masked_spectrum[~mask] = 0
            peak_idx = np.argmax(masked_spectrum)
            if masked_spectrum[peak_idx] < 1e-8:
                continue
            actual = freqs[peak_idx]
            deviation = abs(actual - expected) / expected
            inharmonicity_scores.append(deviation)

        if inharmonicity_scores:
            result.inharmonicity_score = float(np.mean(inharmonicity_scores))

        # --- 2. Attack transient noisiness ---
        onsets_frames = librosa.onset.onset_detect(
            y=audio, sr=sr, units="samples"
        )
        if len(onsets_frames) > 0:
            onset_sample = int(onsets_frames[0])
            attack_end = min(len(audio), onset_sample + int(sr * 0.030))
            attack_region = audio[onset_sample:attack_end]
            if len(attack_region) > 64:
                attack_flatness = librosa.feature.spectral_flatness(
                    y=attack_region
                )
                result.attack_noisiness = float(np.mean(attack_flatness))

        # --- 3. MFCC temporal variance (timbre evolution) ---
        mfccs = librosa.feature.mfcc(y=audio, sr=sr, n_mfcc=13)
        result.mfcc_temporal_variance = float(np.mean(np.var(mfccs, axis=1)))

        # --- 4. Composite classification ---
        # Acoustic evidence scoring
        acoustic_score = 0.0

        # Inharmonicity: acoustic > 0.003, synth < 0.002
        if result.inharmonicity_score > 0.004:
            acoustic_score += 0.35
        elif result.inharmonicity_score > 0.002:
            acoustic_score += 0.15

        # Attack noise: acoustic > 0.08, synth < 0.05
        if result.attack_noisiness > 0.10:
            acoustic_score += 0.25
        elif result.attack_noisiness > 0.06:
            acoustic_score += 0.10

        # MFCC variance: acoustic > 15, synth < 8
        if result.mfcc_temporal_variance > 15.0:
            acoustic_score += 0.25
        elif result.mfcc_temporal_variance > 10.0:
            acoustic_score += 0.10

        # Spectral contrast variation (body resonance indicator)
        contrast = librosa.feature.spectral_contrast(y=audio, sr=sr)
        contrast_var = float(np.mean(np.var(contrast, axis=1)))
        if contrast_var > 50.0:
            acoustic_score += 0.15
        elif contrast_var > 20.0:
            acoustic_score += 0.05

        if acoustic_score >= 0.50:
            result.piano_type = "acoustic"
            result.confidence = min(1.0, acoustic_score)
        else:
            result.piano_type = "synthetic"
            result.confidence = min(1.0, 1.0 - acoustic_score)

        return result


# =============================================================================
# TIER-B GENRE PACK MIX-TARGET AUDIT (GenrePack.form.mix_targets)
# =============================================================================


def _resolve_pack_centroid_range(
    mix_targets: Dict[str, Any],
) -> Optional[Tuple[float, float]]:
    """Resolve expected spectral centroid Hz band from GenrePack mix_targets."""
    explicit = mix_targets.get("spectral_centroid_hz_range")
    if isinstance(explicit, (list, tuple)) and len(explicit) == 2:
        return (float(explicit[0]), float(explicit[1]))
    brightness = mix_targets.get("brightness_range")
    if isinstance(brightness, (list, tuple)) and len(brightness) == 2:
        b_lo = max(0.0, min(1.0, float(brightness[0])))
        b_hi = max(b_lo, min(1.0, float(brightness[1])))
        lo_hz = round(250.0 + b_lo * 2200.0, 1)
        hi_hz = round(600.0 + b_hi * 5500.0, 1)
        return (lo_hz, max(lo_hz + 400.0, hi_hz))
    return None


def _build_legacy_target_from_genre_pack(
    genre: str,
    runtime_spec: Dict[str, Any],
) -> Dict[str, Any]:
    """Synthesize a ``GenreMatchScorer`` target dict from a resolved ``GenrePackV1`` spec."""
    form = runtime_spec.get("form") or {}
    mix_targets = form.get("mix_targets") or {}
    roles = runtime_spec.get("roles") or {}
    target: Dict[str, Any] = {}

    centroid = _resolve_pack_centroid_range(mix_targets)
    if centroid is not None:
        target["spectral_centroid_range"] = centroid

    min_dr = mix_targets.get("min_dynamic_range_db")
    if isinstance(min_dr, (int, float)) and not isinstance(min_dr, bool):
        target["dynamic_range_min_db"] = float(min_dr)

    requires_drums = bool(roles.get("requires_drums", True))
    if not requires_drums:
        target["drum_presence_max"] = 0.18
        target["harmonic_ratio_min"] = 0.55
    else:
        target["drum_presence_range"] = (0.08, 0.65)
        target["harmonic_ratio_min"] = 0.30

    sub_presence = mix_targets.get("sub_bass_presence")
    if (
        _is_rock_family_genre(genre, runtime_spec)
        and isinstance(sub_presence, (list, tuple))
        and len(sub_presence) == 2
    ):
        target["sub_bass_energy_max"] = min(0.20, round(float(sub_presence[1]) * 0.30, 3))

    return target


def audit_genre_pack_mix_targets(
    genre: str,
    spectral: SpectralFeatures,
    *,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> Optional[Dict[str, Any]]:
    """Audit rendered audio spectral/loudness/silence metrics against ``GenrePack.form.mix_targets``.

    Checks:
    - Spectral centroid (Hz)
    - Sub-bass energy ratio
    - Integrated LUFS (when measured)
    - Dynamic range (dB)
    - Silence ratio (when measured)

    Returns ``None`` when no ``GenrePack v1`` matches ``genre`` so callers
    cleanly fall back to legacy behavior.
    """
    spec = runtime_spec if runtime_spec is not None else _get_genre_pack_runtime_spec(genre)
    if not isinstance(spec, dict) or not spec:
        return None

    form = spec.get("form") or {}
    mix_targets = form.get("mix_targets") or {}
    if not isinstance(mix_targets, dict):
        return None

    pack_id = str(spec.get("id") or genre)
    scores: List[float] = []
    checks: Dict[str, Dict[str, Any]] = {}
    issues: List[AnalysisIssue] = []
    hard_fail = False

    # 1. Spectral centroid
    centroid_band = _resolve_pack_centroid_range(mix_targets)
    if centroid_band is not None:
        lo, hi = centroid_band
        val = float(spectral.centroid_hz)
        if lo <= val <= hi:
            s = 1.0
            ok = True
        else:
            dist = min(abs(val - lo), abs(val - hi))
            s = max(0.0, 1.0 - dist / 2000.0)
            ok = False
            issues.append(
                AnalysisIssue(
                    severity="warning",
                    category="genre",
                    message=(
                        f"GenrePack {pack_id} spectral centroid {val:.0f} Hz "
                        f"outside mix_targets {lo:.0f}-{hi:.0f} Hz"
                    ),
                    metric_name="spectral_centroid",
                    actual_value=val,
                    expected_range=f"{lo:.0f}-{hi:.0f}",
                )
            )
        scores.append(s)
        checks["spectral_centroid_hz"] = {
            "actual": round(val, 1),
            "expected": [round(lo, 1), round(hi, 1)],
            "score": round(s, 4),
            "passed": ok,
        }

    # 2. Sub-bass ratio
    sub_presence = mix_targets.get("sub_bass_presence")
    if isinstance(sub_presence, (list, tuple)) and len(sub_presence) == 2:
        p_lo, p_hi = float(sub_presence[0]), float(sub_presence[1])
        is_rock = _is_rock_family_genre(pack_id, spec)
        sub_max = min(0.20, round(p_hi * 0.30, 3)) if is_rock else min(1.0, round(p_hi * 0.70, 3))
        sub_min = 0.0 if is_rock else (round(p_lo * 0.30, 3) if p_lo >= 0.55 else 0.0)
        actual_sub = float(spectral.sub_bass_energy_ratio)
        if sub_min <= actual_sub <= sub_max:
            s = 1.0
            ok = True
        elif actual_sub > sub_max:
            excess = actual_sub - sub_max
            s = max(0.0, 1.0 - (excess / max(sub_max, 0.08)) * 1.5)
            ok = False
            issues.append(
                AnalysisIssue(
                    severity="error" if is_rock else "warning",
                    category="bass",
                    message=(
                        f"GenrePack {pack_id} sub-bass ratio {actual_sub:.3f} "
                        f"exceeds mix_targets ceiling {sub_max:.2f}"
                    ),
                    metric_name="sub_bass_energy_ratio",
                    actual_value=actual_sub,
                    expected_range=f"{sub_min:.2f}-{sub_max:.2f}",
                )
            )
        else:
            deficit = sub_min - actual_sub
            s = max(0.0, 1.0 - (deficit / max(sub_min, 0.08)) * 1.5)
            ok = False
            issues.append(
                AnalysisIssue(
                    severity="warning",
                    category="bass",
                    message=(
                        f"GenrePack {pack_id} sub-bass ratio {actual_sub:.3f} "
                        f"below mix_targets floor {sub_min:.2f}"
                    ),
                    metric_name="sub_bass_energy_ratio",
                    actual_value=actual_sub,
                    expected_range=f"{sub_min:.2f}-{sub_max:.2f}",
                )
            )
        scores.append(s)
        checks["sub_bass_energy_ratio"] = {
            "actual": round(actual_sub, 4),
            "expected": [round(sub_min, 3), round(sub_max, 3)],
            "score": round(s, 4),
            "passed": ok,
        }

    # 3. Integrated LUFS (only when measured or explicitly populated)
    lufs_range = mix_targets.get("target_lufs_range")
    if (
        spectral.integrated_lufs is not None
        and isinstance(lufs_range, (list, tuple))
        and len(lufs_range) == 2
    ):
        l_lo, l_hi = float(lufs_range[0]), float(lufs_range[1])
        actual_lufs = float(spectral.integrated_lufs)
        if l_lo <= actual_lufs <= l_hi:
            s = 1.0
            ok = True
        else:
            dist = min(abs(actual_lufs - l_lo), abs(actual_lufs - l_hi))
            s = max(0.0, 1.0 - dist / 12.0)
            ok = dist <= 2.0
            if not ok:
                direction = "above" if actual_lufs > l_hi else "below"
                issues.append(
                    AnalysisIssue(
                        severity="warning",
                        category="loudness",
                        message=(
                            f"GenrePack {pack_id} integrated loudness {actual_lufs:.1f} LUFS "
                            f"is {direction} target range {l_lo:.1f} to {l_hi:.1f} LUFS"
                        ),
                        metric_name="integrated_lufs",
                        actual_value=actual_lufs,
                        expected_range=f"{l_lo:.1f}..{l_hi:.1f}",
                    )
                )
        scores.append(s)
        checks["integrated_lufs"] = {
            "actual": round(actual_lufs, 2),
            "expected": [round(l_lo, 1), round(l_hi, 1)],
            "score": round(s, 4),
            "passed": ok,
        }

    # 4. Dynamic range (dB)
    min_dr = mix_targets.get("min_dynamic_range_db")
    if isinstance(min_dr, (int, float)) and not isinstance(min_dr, bool):
        min_dr_f = float(min_dr)
        actual_dr = float(spectral.dynamic_range_db)
        if actual_dr >= min_dr_f:
            s = 1.0
            ok = True
        else:
            s = max(0.0, actual_dr / max(min_dr_f, 1.0))
            ok = actual_dr >= min_dr_f * 0.85
            if not ok:
                issues.append(
                    AnalysisIssue(
                        severity="warning",
                        category="dynamics",
                        message=(
                            f"GenrePack {pack_id} dynamic range {actual_dr:.1f} dB "
                            f"below mix_targets min {min_dr_f:.1f} dB"
                        ),
                        metric_name="dynamic_range_db",
                        actual_value=actual_dr,
                        expected_range=f">{min_dr_f:.1f}",
                    )
                )
        scores.append(s)
        checks["dynamic_range_db"] = {
            "actual": round(actual_dr, 2),
            "expected_min": round(min_dr_f, 1),
            "score": round(s, 4),
            "passed": ok,
        }

    # 5. Silence / dead-air check (only when measured or explicitly populated)
    if spectral.silence_ratio is not None:
        sil = max(0.0, min(1.0, float(spectral.silence_ratio)))
        if sil >= 0.95:
            s = 0.0
            ok = False
            hard_fail = True
            issues.append(
                AnalysisIssue(
                    severity="error",
                    category="silence",
                    message=f"Rendered audio is silent or near-silent (silence_ratio={sil:.2%})",
                    metric_name="silence_ratio",
                    actual_value=sil,
                    expected_range="0.00-0.35",
                )
            )
        elif sil > 0.35:
            s = max(0.0, 1.0 - (sil - 0.35) / 0.65)
            ok = False
            issues.append(
                AnalysisIssue(
                    severity="warning",
                    category="silence",
                    message=f"Excessive silence detected in rendered audio (silence_ratio={sil:.2%})",
                    metric_name="silence_ratio",
                    actual_value=sil,
                    expected_range="0.00-0.35",
                )
            )
        else:
            s = 1.0
            ok = True
        scores.append(s)
        checks["silence_ratio"] = {
            "actual": round(sil, 4),
            "expected_max": 0.35,
            "score": round(s, 4),
            "passed": ok,
        }

    audit_score = float(np.mean(scores)) if scores else 1.0
    if hard_fail:
        audit_score = 0.0
    audit_passed = (not hard_fail) and (audit_score >= 0.60) and not any(
        i.severity == "error" for i in issues
    )

    return {
        "genre_pack_id": pack_id,
        "production_preset": mix_targets.get("production_preset"),
        "score": round(audit_score, 4),
        "passed": audit_passed,
        "checks": checks,
        "issues": [
            {
                "severity": i.severity,
                "category": i.category,
                "metric_name": i.metric_name,
                "message": i.message,
                "actual_value": i.actual_value,
                "expected_range": i.expected_range,
            }
            for i in issues
        ],
    }


# =============================================================================
# GENRE MATCH SCORER
# =============================================================================


class GenreMatchScorer:
    """Score how well rendered audio matches genre expectations."""

    DRUM_PRESENCE_LOW_TOLERANCE_RATIO = 0.10
    ONSET_DENSITY_NEAR_TOLERANCE_RATIO = 0.10

    def __init__(self, targets: Optional[Dict[str, Dict]] = None):
        self.targets = targets or AUDIO_GENRE_TARGETS

    @staticmethod
    def _has_required_drum_parts(
        required_parts: List[str], drums: DrumDetection
    ) -> bool:
        part_flags = {
            "kick": drums.has_kick,
            "snare_or_clap": drums.has_snare_or_clap,
            "hihats": drums.has_hihats,
        }
        return all(part_flags.get(part, False) for part in required_parts)

    @classmethod
    def _onset_density_in_or_near_range(
        cls, onset_density_range: Optional[Tuple[float, float]], drums: DrumDetection
    ) -> bool:
        if not onset_density_range:
            return True
        lo, hi = onset_density_range
        slack = max((hi - lo) * cls.ONSET_DENSITY_NEAR_TOLERANCE_RATIO, 0.2)
        return (lo - slack) <= drums.onset_density <= (hi + slack)

    def score(
        self,
        genre: str,
        spectral: SpectralFeatures,
        drums: DrumDetection,
        piano: Optional[PianoTypeDetection] = None,
    ) -> Tuple[float, List[AnalysisIssue]]:
        """Return (score, issues) where score is 0.0–1.0."""
        genre_key = genre.lower().replace("-", "_").replace(" ", "_")
        target = self.targets.get(genre_key)
        if target is None:
            pack_spec = _get_genre_pack_runtime_spec(genre)
            if pack_spec is not None:
                target = _build_legacy_target_from_genre_pack(genre, pack_spec)
            else:
                # Unknown genre — pass with neutral score (legacy fallback)
                return 0.75, []

        scores: List[float] = []
        score_caps: List[float] = []
        issues: List[AnalysisIssue] = []
        required_parts = target.get("required_drum_parts", [])
        onset_density_range = target.get("onset_density_range")

        # --- Spectral centroid ---
        centroid_range = target.get("spectral_centroid_range")
        if centroid_range:
            lo, hi = centroid_range
            if lo <= spectral.centroid_hz <= hi:
                scores.append(1.0)
            else:
                dist = min(
                    abs(spectral.centroid_hz - lo),
                    abs(spectral.centroid_hz - hi),
                )
                s = max(0.0, 1.0 - dist / 2000.0)
                scores.append(s)
                issues.append(
                    AnalysisIssue(
                        severity="warning",
                        category="genre",
                        message=(
                            f"Spectral centroid {spectral.centroid_hz:.0f} Hz "
                            f"outside expected {lo}–{hi} Hz"
                        ),
                        metric_name="spectral_centroid",
                        actual_value=spectral.centroid_hz,
                        expected_range=f"{lo}-{hi}",
                    )
                )

        # --- Spectral rolloff ---
        rolloff_max = target.get("spectral_rolloff_max")
        if rolloff_max is not None:
            if spectral.rolloff_hz <= rolloff_max:
                scores.append(1.0)
            else:
                s = max(
                    0.0,
                    1.0 - (spectral.rolloff_hz - rolloff_max) / 5000.0,
                )
                scores.append(s)
                issues.append(
                    AnalysisIssue(
                        severity="warning",
                        category="genre",
                        message=(
                            f"Spectral rolloff {spectral.rolloff_hz:.0f} Hz "
                            f"exceeds max {rolloff_max} Hz"
                        ),
                        metric_name="spectral_rolloff",
                        actual_value=spectral.rolloff_hz,
                        expected_range=f"<{rolloff_max}",
                    )
                )

        # --- Spectral flatness ---
        flatness_max = target.get("spectral_flatness_max")
        if flatness_max is not None:
            if spectral.flatness <= flatness_max:
                scores.append(1.0)
            else:
                s = max(
                    0.0,
                    1.0 - (spectral.flatness - flatness_max) / 0.2,
                )
                scores.append(s)
                issues.append(
                    AnalysisIssue(
                        severity="info",
                        category="genre",
                        message=(
                            f"Spectral flatness {spectral.flatness:.4f} "
                            f"above threshold {flatness_max}"
                        ),
                        metric_name="spectral_flatness",
                        actual_value=spectral.flatness,
                        expected_range=f"<{flatness_max}",
                    )
                )

        # --- Drum presence ---
        drum_max = target.get("drum_presence_max")
        drum_range = target.get("drum_presence_range")
        if drum_max is not None:
            if drums.percussive_ratio <= drum_max:
                scores.append(1.0)
            else:
                scores.append(0.2)
                issues.append(
                    AnalysisIssue(
                        severity="error",
                        category="drums",
                        message=(
                            f"Drum presence {drums.percussive_ratio:.3f} "
                            f"exceeds max {drum_max} for {genre}"
                        ),
                        metric_name="percussive_ratio",
                        actual_value=drums.percussive_ratio,
                        expected_range=f"<{drum_max}",
                    )
                )
        elif drum_range:
            lo, hi = drum_range
            if lo <= drums.percussive_ratio <= hi:
                scores.append(1.0)
            else:
                dist = min(
                    abs(drums.percussive_ratio - lo),
                    abs(drums.percussive_ratio - hi),
                )
                scores.append(max(0.0, 1.0 - dist / 0.3))
                if drums.percussive_ratio < lo:
                    if target.get("required_drum_parts"):
                        tolerance_floor = lo * (
                            1.0 - self.DRUM_PRESENCE_LOW_TOLERANCE_RATIO
                        )
                        live_drums_measured = (
                            self._has_required_drum_parts(required_parts, drums)
                            and self._onset_density_in_or_near_range(
                                onset_density_range, drums
                            )
                        )
                        if (
                            drums.percussive_ratio >= tolerance_floor
                            and live_drums_measured
                        ):
                            issues.append(
                                AnalysisIssue(
                                    severity="warning",
                                    category="drums",
                                    message=(
                                        f"Live drum presence slightly below expected: "
                                        f"percussive ratio {drums.percussive_ratio:.3f} "
                                        f"below expected {lo:.2f} for {genre}; "
                                        "required drum parts detected"
                                    ),
                                    metric_name="percussive_ratio",
                                    actual_value=drums.percussive_ratio,
                                    expected_range=f"{lo}-{hi}",
                                )
                            )
                        else:
                            score_caps.append(0.58)
                            issues.append(
                                AnalysisIssue(
                                    severity="error",
                                    category="drums",
                                    message=(
                                        f"Missing/low live drum presence: "
                                        f"percussive ratio {drums.percussive_ratio:.3f} "
                                        f"below expected {lo:.2f} for {genre}"
                                    ),
                                    metric_name="percussive_ratio",
                                    actual_value=drums.percussive_ratio,
                                    expected_range=f"{lo}-{hi}",
                                )
                            )
                    else:
                        issues.append(
                            AnalysisIssue(
                                severity="warning",
                                category="drums",
                                message=(
                                    f"Drum presence {drums.percussive_ratio:.3f} "
                                    f"below expected {lo:.2f} for {genre}"
                                ),
                                metric_name="percussive_ratio",
                                actual_value=drums.percussive_ratio,
                                expected_range=f"{lo}-{hi}",
                            )
                        )
                else:
                    issues.append(
                        AnalysisIssue(
                            severity="warning",
                            category="drums",
                            message=(
                                f"Live drum presence {drums.percussive_ratio:.3f} "
                                f"above expected {hi:.2f} for {genre}"
                            ),
                            metric_name="percussive_ratio",
                            actual_value=drums.percussive_ratio,
                            expected_range=f"{lo}-{hi}",
                        )
                    )

        # --- Sub-bass / 808 energy ceiling for guitar/live-band genres ---
        sub_bass_max = target.get("sub_bass_energy_max")
        if sub_bass_max is not None:
            actual_sub = spectral.sub_bass_energy_ratio
            if actual_sub <= sub_bass_max:
                scores.append(1.0)
            else:
                excess = actual_sub - sub_bass_max
                scores.append(
                    max(0.0, 1.0 - (excess / max(sub_bass_max, 0.05)) * 2.0)
                )
                score_caps.append(0.55 if actual_sub >= sub_bass_max * 1.5 else 0.68)
                issues.append(
                    AnalysisIssue(
                        severity="error",
                        category="bass",
                        message=(
                            f"Sub-bass/808 energy {actual_sub:.3f} exceeds max "
                            f"{sub_bass_max:.2f} for {genre}"
                        ),
                        metric_name="sub_bass_energy_ratio",
                        actual_value=actual_sub,
                        expected_range=f"<{sub_bass_max}",
                    )
                )

        # --- Required live drum parts for rock-family targets ---
        if required_parts:
            part_flags = {
                "kick": drums.has_kick,
                "snare_or_clap": drums.has_snare_or_clap,
                "hihats": drums.has_hihats,
            }
            missing_parts = [
                part for part in required_parts if not part_flags.get(part, False)
            ]
            if missing_parts:
                present_ratio = (
                    (len(required_parts) - len(missing_parts)) / len(required_parts)
                )
                scores.append(max(0.0, present_ratio))
                score_caps.append(0.58)
                issues.append(
                    AnalysisIssue(
                        severity="error",
                        category="drums",
                        message=(
                            "Missing required live drum parts for "
                            f"{genre}: {', '.join(missing_parts)}"
                        ),
                        metric_name="required_drum_parts",
                        actual_value=present_ratio,
                        expected_range=",".join(required_parts),
                    )
                )
            else:
                scores.append(1.0)

        if onset_density_range:
            lo, hi = onset_density_range
            if lo <= drums.onset_density <= hi:
                scores.append(1.0)
            else:
                dist = min(
                    abs(drums.onset_density - lo),
                    abs(drums.onset_density - hi),
                )
                s = max(0.0, 1.0 - dist / max(hi - lo, 1.0))
                scores.append(s)
                issues.append(
                    AnalysisIssue(
                        severity="info",
                        category="rhythm",
                        message=(
                            f"Onset density {drums.onset_density:.2f} outside expected "
                            f"{lo:.1f}–{hi:.1f} for {genre}"
                        ),
                        metric_name="onset_density",
                        actual_value=drums.onset_density,
                        expected_range=f"{lo}-{hi}",
                    )
                )

        # --- Dynamic range ---
        dr_min = target.get("dynamic_range_min_db")
        if dr_min is not None:
            if spectral.dynamic_range_db >= dr_min:
                scores.append(1.0)
            else:
                s = spectral.dynamic_range_db / max(dr_min, 1.0)
                scores.append(max(0.0, s))
                if spectral.dynamic_range_db < dr_min * 0.7:
                    issues.append(
                        AnalysisIssue(
                            severity="warning",
                            category="dynamics",
                            message=(
                                f"Dynamic range {spectral.dynamic_range_db:.1f} dB "
                                f"below minimum {dr_min} dB for {genre}"
                            ),
                            metric_name="dynamic_range_db",
                            actual_value=spectral.dynamic_range_db,
                            expected_range=f">{dr_min}",
                        )
                    )

        # --- Harmonic ratio ---
        # We compute this from percussive ratio: harmonic ≈ 1 - percussive
        h_ratio_min = target.get("harmonic_ratio_min")
        if h_ratio_min is not None:
            harmonic_ratio = 1.0 - drums.percussive_ratio
            if harmonic_ratio >= h_ratio_min:
                scores.append(1.0)
            else:
                scores.append(harmonic_ratio / h_ratio_min)

        # --- Piano timbre check (for genres that expect acoustic piano) ---
        forbidden = target.get("forbidden_timbres", [])
        expected = target.get("expected_timbres", [])
        if piano and piano.piano_detected:
            if piano.piano_type == "synthetic" and "synth_piano" in forbidden:
                scores.append(0.3)
                issues.append(
                    AnalysisIssue(
                        severity="error",
                        category="timbre",
                        message=(
                            f"Piano sounds synthetic (confidence "
                            f"{piano.confidence:.2f}) but {genre} "
                            f"expects acoustic piano"
                        ),
                        metric_name="piano_type",
                        actual_value=piano.confidence,
                        expected_range="acoustic",
                    )
                )
            elif piano.piano_type == "acoustic" and "acoustic_piano" in expected:
                scores.append(1.0)

        if not scores:
            return 0.75, issues

        score = float(np.mean(scores))
        if score_caps:
            score = min(score, min(score_caps))

        return score, issues


# =============================================================================
# CORRECTION ENGINE
# =============================================================================


def generate_corrections(
    issues: List[AnalysisIssue],
) -> List[CorrectionSuggestion]:
    """Map analysis issues to actionable corrections."""
    corrections: List[CorrectionSuggestion] = []
    DRUM_LIGHT_ONSET_DENSITY_MAX = 2.0

    def _parse_expected_range(range_text: str) -> Optional[Tuple[float, float]]:
        if not range_text:
            return None
        try:
            normalized = range_text.replace("–", "-")
            if "-" not in normalized:
                return None
            lo_text, hi_text = normalized.split("-", 1)
            return float(lo_text), float(hi_text)
        except (TypeError, ValueError):
            return None

    for issue in issues:
        if issue.category == "bass" and issue.metric_name == "sub_bass_energy_ratio":
            corrections.append(
                CorrectionSuggestion(
                    action="swap_instrument",
                    target="bass",
                    detail="Sub-bass/808 energy is too high for this genre. "
                    "Replace 808/sub-bass with bass guitar or reduce sub-90 Hz energy.",
                    priority=0,
                )
            )

        elif issue.category == "drums" and (
            issue.metric_name == "required_drum_parts"
            or "missing/low live drum presence" in issue.message.lower()
        ):
            corrections.append(
                CorrectionSuggestion(
                    action="re_render",
                    target="drums",
                    detail="Re-render with a live drum performance including kick, snare/clap, "
                    "and hihat parts.",
                    priority=0,
                )
            )

        elif issue.category == "drums" and "exceeds" in issue.message:
            corrections.append(
                CorrectionSuggestion(
                    action="mute_drums",
                    target="drums",
                    detail="Drums detected in a genre that expects minimal drums. "
                    "Mute drum tracks and re-render.",
                    priority=0,
                )
            )

        elif issue.metric_name == "onset_density":
            expected_range = _parse_expected_range(issue.expected_range)
            if expected_range is not None:
                _, hi = expected_range
                if (
                    issue.actual_value > hi
                    and hi <= DRUM_LIGHT_ONSET_DENSITY_MAX
                ):
                    corrections.append(
                        CorrectionSuggestion(
                            action="mute_drums",
                            target="drums",
                            detail="Onset density is too high for a drum-light render. "
                            "Mute drum tracks and re-render.",
                            priority=0,
                        )
                    )

        elif issue.category == "timbre" and "synthetic" in issue.message:
            corrections.append(
                CorrectionSuggestion(
                    action="swap_instrument",
                    target="piano",
                    detail="Piano timbre detected as synthetic. Try a different "
                    "piano sample or apply warmth/resonance processing.",
                    priority=1,
                )
            )

        elif issue.category == "genre" and "centroid" in issue.message.lower():
            if issue.actual_value > 0 and "outside" in issue.message:
                detail = (
                    f"Spectral centroid at {issue.actual_value:.0f} Hz "
                    f"is outside genre range. Apply corrective EQ."
                )
                expected_range = _parse_expected_range(issue.expected_range)
                if expected_range is not None:
                    lo, hi = expected_range
                    if issue.actual_value > hi:
                        detail = (
                            f"Spectral centroid at {issue.actual_value:.0f} Hz "
                            f"is above genre range ({lo:.0f}-{hi:.0f} Hz): "
                            "render is too bright / top-end too hot. "
                            "Reduce brightness with gentle high-end EQ."
                        )
                    elif issue.actual_value < lo:
                        detail = (
                            f"Spectral centroid at {issue.actual_value:.0f} Hz "
                            f"is below genre range ({lo:.0f}-{hi:.0f} Hz): "
                            "render is too dark / dull. "
                            "Increase brightness with gentle presence/air EQ."
                        )
                corrections.append(
                    CorrectionSuggestion(
                        action="adjust_eq",
                        target="master",
                        detail=detail,
                        priority=2,
                    )
                )

        elif issue.category == "dynamics":
            corrections.append(
                CorrectionSuggestion(
                    action="adjust_dynamics",
                    target="master",
                    detail="Dynamic range too narrow. Reduce compression "
                    "or increase velocity variation.",
                    priority=2,
                )
            )

        elif issue.category == "loudness":
            corrections.append(
                CorrectionSuggestion(
                    action="adjust_loudness",
                    target="master",
                    detail=issue.message
                    or "Integrated loudness outside GenrePack target LUFS range.",
                    priority=1,
                )
            )

        elif issue.category == "silence":
            corrections.append(
                CorrectionSuggestion(
                    action="re_render",
                    target="master",
                    detail=issue.message
                    or "Rendered audio contains excessive silence; re-render arrangement.",
                    priority=0,
                )
            )

    # Remove duplicate actions
    seen = set()
    unique: List[CorrectionSuggestion] = []
    for c in corrections:
        key = (c.action, c.target)
        if key not in seen:
            seen.add(key)
            unique.append(c)

    unique.sort(key=lambda c: c.priority)
    return unique


# =============================================================================
# FAST POST-RENDER ANALYSIS HELPERS (SLICE 22.2)
# =============================================================================

DEFAULT_FAST_MAX_DURATION_SECONDS = 35.0
_FAST_FRAME_LEN = 2048
_FAST_HOP_LEN = 1024


def _to_channels_last_2d(
    audio: np.ndarray, *, from_librosa: bool = False
) -> np.ndarray:
    """Normalize 1D/2D audio array to float32 shape ``(n_samples, n_channels)``."""
    arr = np.asarray(audio, dtype=np.float32)
    if arr.ndim == 1:
        return arr[:, None]
    if arr.ndim == 2:
        if from_librosa:
            return np.ascontiguousarray(arr.T, dtype=np.float32)
        if arr.shape[0] <= 8 and arr.shape[1] > arr.shape[0]:
            return np.ascontiguousarray(arr.T, dtype=np.float32)
        return np.ascontiguousarray(arr, dtype=np.float32)
    flat = arr.reshape(-1)
    return flat[:, None]


def _compute_full_file_stats(
    audio_2d: np.ndarray, sr: int
) -> Tuple[np.ndarray, np.ndarray, Dict[str, float]]:
    """Compute true full-file peak, clipping, stereo width, RMS, dynamic range,
    silence ratio, and K-weighted integrated LUFS in pure numpy/scipy (~50-200ms
    for a 2-3 minute stereo WAV).

    Returns ``(mono_f32, frame_rms_f64, stats_dict)``.
    """
    n_samples = int(audio_2d.shape[0]) if audio_2d.ndim >= 1 else 0
    n_channels = int(audio_2d.shape[1]) if audio_2d.ndim >= 2 else 1

    if n_samples == 0:
        empty = np.zeros(0, dtype=np.float32)
        return empty, np.zeros(0, dtype=np.float64), {
            "peak_dbfs": -120.0,
            "clipping_ratio": 0.0,
            "stereo_width": 0.0,
            "rms_mean": 0.0,
            "rms_max": 0.0,
            "dynamic_range_db": 0.0,
            "silence_ratio": 1.0,
            "integrated_lufs": -70.0,
        }

    abs_audio = np.abs(audio_2d)
    peak_linear = float(np.max(abs_audio))
    peak_dbfs = (
        float(20.0 * np.log10(peak_linear)) if peak_linear > 1e-6 else -120.0
    )
    clipping_ratio = float(np.mean(abs_audio >= 0.999))

    if n_channels >= 2:
        left = audio_2d[:, 0]
        right = audio_2d[:, 1]
        mid = 0.5 * (left + right)
        side = 0.5 * (left - right)
        mid_rms = float(np.sqrt(np.mean(mid.astype(np.float64) ** 2)))
        side_rms = float(np.sqrt(np.mean(side.astype(np.float64) ** 2)))
        denom = mid_rms + side_rms
        stereo_width = (
            float(np.clip(side_rms / denom, 0.0, 1.0)) if denom > 1e-12 else 0.0
        )
        mono = (
            mid.astype(np.float32, copy=False)
            if n_channels == 2
            else np.mean(audio_2d, axis=1, dtype=np.float32)
        )
    else:
        mono = audio_2d[:, 0].astype(np.float32, copy=False)
        stereo_width = 0.0

    # Frame RMS over the entire file
    n_full = n_samples // _FAST_FRAME_LEN
    if n_full > 0:
        frames = mono[: n_full * _FAST_FRAME_LEN].reshape(
            n_full, _FAST_FRAME_LEN
        )
        rms = np.sqrt(np.mean(frames.astype(np.float64) ** 2, axis=1))
        rem = n_samples - n_full * _FAST_FRAME_LEN
        if rem >= 64:
            tail_rms = float(
                np.sqrt(np.mean(mono[n_full * _FAST_FRAME_LEN :].astype(np.float64) ** 2))
            )
            rms = np.append(rms, tail_rms)
    else:
        rms = np.array(
            [float(np.sqrt(np.mean(mono.astype(np.float64) ** 2)))],
            dtype=np.float64,
        )

    rms_mean = float(np.mean(rms)) if len(rms) > 0 else 0.0
    rms_max = float(np.max(rms)) if len(rms) > 0 else 0.0
    rms_nonzero = rms[rms > 1e-10]
    if len(rms_nonzero) > 0:
        dynamic_range_db = float(
            20.0 * np.log10(float(np.max(rms_nonzero)) / float(np.min(rms_nonzero)))
        )
    else:
        dynamic_range_db = 0.0
    silence_ratio = float(np.mean(rms < 1e-3)) if len(rms) > 0 else 1.0

    # Full-file integrated loudness estimate (ITU-R BS.1770 K-weighted HPF approximation)
    mono_f64 = mono.astype(np.float64, copy=False)
    audio_energy = float(np.sum(mono_f64 * mono_f64))
    if audio_energy > 1e-12:
        weighted = mono_f64
        if HAS_SCIPY and sr > 1000:
            try:
                nyq = sr / 2.0
                hp_b, hp_a = cast(
                    Tuple[Any, Any],
                    scipy_signal.butter(
                        2, min(0.99, 38.0 / nyq), btype="high", output="ba"
                    ),
                )
                filtered = scipy_signal.lfilter(hp_b, hp_a, weighted)
                if isinstance(filtered, tuple):
                    filtered = filtered[0]
                weighted = np.asarray(filtered, dtype=np.float64)
            except Exception:
                weighted = mono_f64
        mean_sq = float(np.mean(weighted * weighted))
        if mean_sq > 1e-12:
            integrated_lufs = float(
                np.clip(-0.691 + 10.0 * float(np.log10(mean_sq)), -70.0, 0.0)
            )
        else:
            integrated_lufs = -70.0
    else:
        integrated_lufs = -70.0

    return mono, rms, {
        "peak_dbfs": peak_dbfs,
        "clipping_ratio": clipping_ratio,
        "stereo_width": stereo_width,
        "rms_mean": rms_mean,
        "rms_max": rms_max,
        "dynamic_range_db": dynamic_range_db,
        "silence_ratio": silence_ratio,
        "integrated_lufs": integrated_lufs,
    }


def _select_active_body_slice(
    mono: np.ndarray,
    frame_rms: np.ndarray,
    sr: int,
    max_duration_seconds: Optional[float],
) -> np.ndarray:
    """Return a contiguous bounded slice up to ``max_duration_seconds`` centered on
    the highest-energy active body of the track. Returns ``mono`` unchanged if
    already within the duration cap or if no cap is requested.
    """
    if max_duration_seconds is None or max_duration_seconds <= 0.0:
        return mono
    max_samples = max(int(sr), int(round(float(max_duration_seconds) * sr)))
    if len(mono) <= max_samples:
        return mono

    win_frames = max(1, max_samples // _FAST_FRAME_LEN)
    if len(frame_rms) > win_frames:
        frame_energy = frame_rms.astype(np.float64) ** 2
        csum = np.concatenate(([0.0], np.cumsum(frame_energy)))
        win_energy = csum[win_frames:] - csum[:-win_frames]
        best_frame = int(np.argmax(win_energy))
        if float(win_energy[best_frame]) <= 1e-12:
            start_sample = max(0, (len(mono) - max_samples) // 2)
        else:
            start_sample = min(len(mono) - max_samples, best_frame * _FAST_FRAME_LEN)
    else:
        start_sample = 0

    return mono[start_sample : start_sample + max_samples]


def _analyze_fast_spectral_and_drums(
    audio_slice: np.ndarray,
    sr: int,
    full_stats: Dict[str, float],
) -> Tuple[SpectralFeatures, DrumDetection]:
    """Compute spectral features & percussive drum cues in pure numpy/scipy from a
    single STFT on a bounded active-body slice (skipping slow full-song
    ``librosa.effects.hpss`` and ``librosa.yin`` while preserving full-file
    peak/clipping/RMS/LUFS/silence/stereo-width stats).
    """
    features = SpectralFeatures(
        rms_mean=full_stats["rms_mean"],
        rms_max=full_stats["rms_max"],
        dynamic_range_db=full_stats["dynamic_range_db"],
        integrated_lufs=full_stats["integrated_lufs"],
        silence_ratio=full_stats["silence_ratio"],
        peak_dbfs=full_stats["peak_dbfs"],
        clipping_ratio=full_stats["clipping_ratio"],
        stereo_width=full_stats["stereo_width"],
    )
    drums = DrumDetection()

    if len(audio_slice) == 0:
        return features, drums

    slice_energy = float(np.sum(audio_slice.astype(np.float64) ** 2))
    if slice_energy <= 1e-12:
        features.mfcc_mean = [0.0] * 13
        features.spectral_contrast = [0.0] * 7
        return features, drums

    n_fft = _FAST_FRAME_LEN
    hop_len = _FAST_HOP_LEN
    win = np.asarray(scipy_signal.get_window("hann", n_fft, fftbins=True), dtype=np.float64)
    win_sum = float(np.sum(win))
    freqs, _, zxx = scipy_signal.stft(
        audio_slice,
        fs=sr,
        window="hann",
        nperseg=n_fft,
        noverlap=n_fft - hop_len,
        boundary="zeros",
        padded=True,
    )
    mag = (np.abs(zxx) * win_sum).astype(np.float32)
    power = mag * mag
    total_power = float(np.sum(power))
    if total_power <= 1e-12 or mag.shape[1] == 0:
        features.mfcc_mean = [0.0] * 13
        features.spectral_contrast = [0.0] * 7
        return features, drums

    # --- Spectral centroid, rolloff, bandwidth, flatness, ZCR, sub-bass ---
    mag_sum = np.sum(mag, axis=0)
    nz = mag_sum > 1e-10
    mag_safe = np.where(nz, mag_sum, 1.0)
    cent_frames = np.sum(freqs[:, None] * mag, axis=0) / mag_safe
    features.centroid_hz = float(np.mean(np.where(nz, cent_frames, 0.0)))

    cumsum = np.cumsum(mag, axis=0)
    roll_idx = np.argmax(cumsum >= 0.85 * mag_sum[None, :], axis=0)
    features.rolloff_hz = float(np.mean(np.where(nz, freqs[roll_idx], 0.0)))

    bw_frames = np.sqrt(
        np.sum(
            ((freqs[:, None] - cent_frames[None, :]) ** 2) * (mag / mag_safe[None, :]),
            axis=0,
        )
    )
    features.bandwidth_hz = float(np.mean(np.where(nz, bw_frames, 0.0)))

    power_floor = np.maximum(1e-10, power)
    flat_frames = np.exp(np.mean(np.log(power_floor), axis=0)) / np.mean(
        power_floor, axis=0
    )
    features.flatness = float(np.mean(flat_frames))

    if len(audio_slice) > 1:
        features.zero_crossing_rate = float(
            np.mean(np.abs(np.diff(np.signbit(audio_slice))))
        )

    sub_power = float(np.sum(power[freqs < 90.0]))
    features.sub_bass_energy_ratio = float(
        np.clip(sub_power / total_power, 0.0, 1.0)
    )

    # --- 64-band Mel + 13 MFCCs (pure numpy + scipy.fft.dct) ---
    n_mels = 64
    nyq = sr / 2.0
    mel_max = 2595.0 * np.log10(1.0 + nyq / 700.0)
    mel_pts = np.linspace(0.0, mel_max, n_mels + 2)
    hz_pts = 700.0 * (10.0 ** (mel_pts / 2595.0) - 1.0)
    fb = np.zeros((n_mels, len(freqs)), dtype=np.float32)
    for m in range(n_mels):
        lo_hz, ctr_hz, hi_hz = hz_pts[m], hz_pts[m + 1], hz_pts[m + 2]
        up = (freqs - lo_hz) / max(ctr_hz - lo_hz, 1e-6)
        dn = (hi_hz - freqs) / max(hi_hz - ctr_hz, 1e-6)
        fb[m] = np.maximum(0.0, np.minimum(up, dn))
    mel_spec = fb @ power
    log_mel = 10.0 * np.log10(np.maximum(mel_spec, 1e-10))
    mfccs = cast(np.ndarray, scipy_fft.dct(log_mel, type=2, axis=0, norm="ortho"))[:13]
    features.mfcc_mean = [float(x) for x in np.mean(mfccs, axis=1)]
    features.mfcc_variance = float(np.mean(np.var(mfccs, axis=1)))

    # --- 7-band octave spectral contrast ---
    band_edges = [0.0, 200.0, 400.0, 800.0, 1600.0, 3200.0, 6400.0, nyq + 1.0]
    contrast_vals: List[float] = []
    for b_idx in range(len(band_edges) - 1):
        b_mask = (freqs >= band_edges[b_idx]) & (freqs < band_edges[b_idx + 1])
        band_mag = mag[b_mask]
        if band_mag.shape[0] == 0:
            contrast_vals.append(0.0)
            continue
        sorted_band = np.sort(band_mag, axis=0)
        q_cnt = max(1, int(round(0.02 * sorted_band.shape[0])))
        valley = np.mean(sorted_band[:q_cnt], axis=0)
        peak = np.mean(sorted_band[-q_cnt:], axis=0)
        c_db = 10.0 * np.log10(np.maximum(peak, 1e-10)) - 10.0 * np.log10(
            np.maximum(valley, 1e-10)
        )
        contrast_vals.append(float(np.mean(c_db)))
    features.spectral_contrast = contrast_vals

    # --- Fast pooled linear-STFT HPSS & band onset estimation (zero iSTFT) ---
    n_pool_bins = (mag.shape[0] // 8) * 8
    if n_pool_bins >= 16 and mag.shape[1] >= 3:
        pool_rows = n_pool_bins // 8
        mag_pool = mag[:n_pool_bins].reshape(pool_rows, 8, -1).mean(axis=1)
        harm_pool = scipy_ndimage.median_filter(mag_pool, size=(1, 17))
        perc_pool = scipy_ndimage.median_filter(mag_pool, size=(15, 1))
        mask_p_pool = (perc_pool * perc_pool) / (
            harm_pool * harm_pool + perc_pool * perc_pool + 1e-10
        )
        mask_p = np.empty_like(mag)
        mask_p[:n_pool_bins] = np.repeat(mask_p_pool, 8, axis=0)
        if mag.shape[0] > n_pool_bins:
            mask_p[n_pool_bins:] = mask_p_pool[-1:]
        perc_power = power * (mask_p * mask_p)
        perc_energy = float(np.sum(perc_power))
        drums.percussive_ratio = float(
            np.clip(perc_energy / (total_power + 1e-10), 0.0, 1.0)
        )
        drums.drums_present = drums.percussive_ratio > 0.12

        hop_sec = float(hop_len) / float(sr)
        dur_sec = max(float(len(audio_slice)) / float(sr), 0.1)

        def _count_band_onsets(
            band_pow: np.ndarray, k_std: float = 0.6, min_dist_s: float = 0.05
        ) -> int:
            if band_pow.shape[0] == 0 or band_pow.shape[1] < 3:
                return 0
            env = np.mean(
                np.maximum(
                    0.0,
                    np.diff(np.log1p(10.0 * np.sqrt(np.maximum(band_pow, 0.0))), axis=1),
                ),
                axis=0,
            )
            if float(np.max(env)) < 1e-3:
                return 0
            thresh = max(0.015, float(np.mean(env) + k_std * np.std(env)))
            peaks, _ = scipy_signal.find_peaks(
                env,
                height=thresh,
                distance=max(1, int(min_dist_s / hop_sec)),
            )
            return int(len(peaks))

        drums.onset_density = _count_band_onsets(power, k_std=0.6) / dur_sec
        low_mask = freqs < 200.0
        mid_mask = (freqs >= 200.0) & (freqs <= 5000.0)
        high_mask = freqs > 5000.0

        drums.has_kick = _count_band_onsets(power[low_mask], k_std=0.6) > 2
        if drums.percussive_ratio > 0.02 and perc_energy > 1e-6:
            hi_density = (
                _count_band_onsets(perc_power[high_mask], k_std=0.35, min_dist_s=0.035)
                / dur_sec
            )
            drums.has_hihats = hi_density > 3.0

            mid_energy = float(np.sum(perc_power[mid_mask]))
            snare_ratio = mid_energy / (perc_energy + 1e-10)
            drums.has_snare_or_clap = snare_ratio > 0.30

            if not drums.has_snare_or_clap and drums.drums_present:
                low_f = np.sum(perc_power[low_mask], axis=0)
                mid_f = np.sum(perc_power[mid_mask], axis=0)
                high_f = np.sum(perc_power[high_mask], axis=0)
                mid_env = np.mean(
                    np.maximum(
                        0.0,
                        np.diff(
                            np.log1p(10.0 * np.sqrt(np.maximum(perc_power[mid_mask], 0.0))),
                            axis=1,
                        ),
                    ),
                    axis=0,
                )
                if float(np.max(mid_env)) >= 1e-3:
                    m_thresh = max(0.015, float(np.mean(mid_env) + 0.6 * np.std(mid_env)))
                    m_peaks, _ = scipy_signal.find_peaks(
                        mid_env,
                        height=m_thresh,
                        distance=max(1, int(0.06 / hop_sec)),
                    )
                    qualifying = 0
                    for pk in m_peaks:
                        st = max(0, int(pk))
                        en = min(len(mid_f), int(pk) + 5)
                        le = float(np.sum(low_f[st:en]))
                        me = float(np.sum(mid_f[st:en]))
                        he = float(np.sum(high_f[st:en]))
                        tot = le + me + he + 1e-10
                        if (
                            (me / tot) >= 0.26
                            and (le / tot) <= 0.80
                            and (he / tot) <= 0.70
                        ):
                            qualifying += 1
                    drums.has_snare_or_clap = (
                        qualifying >= 4 and (qualifying / dur_sec) >= 0.35
                    )

    return features, drums


# =============================================================================
# MAIN ANALYZER FACADE
# =============================================================================


class OutputAnalyzer:
    """Analyze a rendered WAV and produce an OutputAnalysisReport.

    Usage::

        analyzer = OutputAnalyzer()
        report = analyzer.analyze("output/song.wav", target_genre="classical")
        if not report.passed:
            for issue in report.issues:
                print(issue.message)
    """

    PASS_THRESHOLD = 0.60  # Conservative — avoids false positive re-renders
    DEFAULT_FAST_MAX_DURATION_SECONDS = DEFAULT_FAST_MAX_DURATION_SECONDS

    def __init__(
        self,
        sr: int = SAMPLE_RATE,
        pass_threshold: float = 0.60,
    ):
        self.sr = sr
        self.pass_threshold = pass_threshold
        self._spectral_analyzer = OutputSpectralAnalyzer(sr=sr)
        self._instrument_detector = InstrumentDetector()
        self._scorer = GenreMatchScorer()

    def _finalize_report(
        self,
        report: OutputAnalysisReport,
        target_genre: str,
    ) -> OutputAnalysisReport:
        assert report.spectral is not None and report.drums is not None
        score, issues = self._scorer.score(
            target_genre, report.spectral, report.drums, report.piano
        )
        report.genre_match_score = score
        report.issues = issues

        # --- Tier-B GenrePack.form.mix_targets audit (additive) ---
        mix_audit = audit_genre_pack_mix_targets(target_genre, report.spectral)
        report.genre_pack_mix_audit = mix_audit
        hard_silence_fail = False
        if isinstance(mix_audit, dict):
            sil_check = (mix_audit.get("checks") or {}).get("silence_ratio")
            if isinstance(sil_check, dict) and float(sil_check.get("actual", 0.0)) >= 0.95:
                hard_silence_fail = True
                report.issues.append(
                    AnalysisIssue(
                        severity="error",
                        category="silence",
                        message=(
                            f"Rendered audio is silent or near-silent "
                            f"(silence_ratio={float(sil_check['actual']):.2%})"
                        ),
                        metric_name="silence_ratio",
                        actual_value=float(sil_check["actual"]),
                        expected_range="0.00-0.35",
                    )
                )

        # --- Generate corrections ---
        report.corrections = generate_corrections(report.issues)

        # --- Pass/fail ---
        report.passed = (not hard_silence_fail) and (score >= self.pass_threshold)
        return report

    def analyze(
        self,
        audio_path: str,
        target_genre: str = "pop",
        fast_post_render: bool = False,
        max_duration_seconds: Optional[float] = None,
    ) -> OutputAnalysisReport:
        """Analyze a rendered WAV file against genre expectations.

        Args:
            audio_path: Path to the rendered WAV file.
            target_genre: The intended genre.
            fast_post_render: Opt-in fast post-render audit mode. Computes true
                full-file peak/clipping/RMS/LUFS/silence/stereo-width stats and
                evaluates spectral balance & percussive cues on a bounded
                active-body slice without slow full-song ``librosa.effects.hpss``
                or ``librosa.yin``.
            max_duration_seconds: Optional duration cap (in seconds) for the
                representative active-body analysis slice. Defaults to ``35.0``
                when ``fast_post_render=True`` and ``None`` (uncapped) otherwise.

        Returns:
            OutputAnalysisReport with score, issues, and corrections.
        """
        report = OutputAnalysisReport(
            audio_path=audio_path,
            target_genre=target_genre,
        )

        if not fast_post_render and not HAS_LIBROSA:
            report.analysis_error = "librosa not installed — cannot analyze"
            report.passed = True  # Don't block rendering
            return report
        if fast_post_render and not HAS_SCIPY and not HAS_LIBROSA:
            report.analysis_error = "scipy/librosa not installed — cannot analyze"
            report.passed = True
            return report

        effective_max_dur: Optional[float] = None
        if max_duration_seconds is not None and float(max_duration_seconds) > 0.0:
            effective_max_dur = float(max_duration_seconds)
        elif fast_post_render:
            effective_max_dur = float(self.DEFAULT_FAST_MAX_DURATION_SECONDS)

        # Load audio (prefer zero-JIT soundfile in fast/bounded mode; fall back to librosa)
        audio_2d: Optional[np.ndarray] = None
        sr = int(self.sr)
        if (fast_post_render or effective_max_dur is not None) and HAS_SOUNDFILE:
            try:
                raw_data, raw_sr = sf.read(
                    audio_path, dtype="float32", always_2d=True
                )
                audio_2d = np.asarray(raw_data, dtype=np.float32)
                sr = int(raw_sr)
            except Exception:
                audio_2d = None

        if audio_2d is None:
            if not HAS_LIBROSA:
                report.analysis_error = "Failed to load audio: soundfile failed and librosa unavailable"
                report.passed = True
                return report
            try:
                audio_raw, sr_raw = librosa.load(audio_path, sr=self.sr, mono=False)
                sr = int(sr_raw)
                audio_2d = _to_channels_last_2d(audio_raw, from_librosa=True)
            except Exception as e:
                report.analysis_error = f"Failed to load audio: {e}"
                report.passed = True
                return report

        audio_mono, frame_rms, full_stats = _compute_full_file_stats(audio_2d, sr)

        if len(audio_mono) < sr:
            report.analysis_error = "Audio too short for meaningful analysis"
            report.passed = True
            return report

        analysis_slice = _select_active_body_slice(
            audio_mono, frame_rms, sr, effective_max_dur
        )
        was_sliced = len(analysis_slice) < len(audio_mono)

        # --- Extract features ---
        logger.info(
            "Analyzing output: %s (genre=%s, fast_post_render=%s, max_dur=%s)",
            audio_path,
            target_genre,
            fast_post_render,
            effective_max_dur,
        )

        if fast_post_render and HAS_SCIPY:
            report.spectral, report.drums = _analyze_fast_spectral_and_drums(
                analysis_slice, sr, full_stats
            )
            report.piano = PianoTypeDetection()
        else:
            report.spectral = self._spectral_analyzer.analyze(analysis_slice, sr)
            report.spectral.peak_dbfs = full_stats["peak_dbfs"]
            report.spectral.clipping_ratio = full_stats["clipping_ratio"]
            report.spectral.stereo_width = full_stats["stereo_width"]
            if was_sliced:
                report.spectral.rms_mean = full_stats["rms_mean"]
                report.spectral.rms_max = full_stats["rms_max"]
                report.spectral.dynamic_range_db = full_stats["dynamic_range_db"]
                report.spectral.silence_ratio = full_stats["silence_ratio"]
                report.spectral.integrated_lufs = full_stats["integrated_lufs"]
            if fast_post_render:
                report.drums = DrumDetection()
                report.piano = PianoTypeDetection()
            else:
                report.drums = self._instrument_detector.detect_drums(
                    analysis_slice, sr
                )
                report.piano = self._instrument_detector.detect_piano_type(
                    analysis_slice, sr
                )

        self._finalize_report(report, target_genre)

        logger.info(
            "Output analysis complete: score=%.3f passed=%s issues=%d",
            report.genre_match_score,
            report.passed,
            len(report.issues),
        )
        if report.issues:
            for issue in report.issues:
                logger.info(
                    "  [%s] %s: %s", issue.severity, issue.category, issue.message
                )

        return report

    def analyze_audio_array(
        self,
        audio: np.ndarray,
        sr: int,
        target_genre: str = "pop",
        fast_post_render: bool = False,
        max_duration_seconds: Optional[float] = None,
    ) -> OutputAnalysisReport:
        """Analyze an in-memory audio array (skips file I/O).

        Useful for analyzing audio before it's saved to disk, or for
        testing with synthetic signals.
        """
        report = OutputAnalysisReport(
            audio_path="<in-memory>",
            target_genre=target_genre,
        )

        if not fast_post_render and not HAS_LIBROSA:
            report.analysis_error = "librosa not installed"
            report.passed = True
            return report
        if fast_post_render and not HAS_SCIPY and not HAS_LIBROSA:
            report.analysis_error = "scipy/librosa not installed"
            report.passed = True
            return report

        effective_max_dur: Optional[float] = None
        if max_duration_seconds is not None and float(max_duration_seconds) > 0.0:
            effective_max_dur = float(max_duration_seconds)
        elif fast_post_render:
            effective_max_dur = float(self.DEFAULT_FAST_MAX_DURATION_SECONDS)

        audio_2d = _to_channels_last_2d(audio, from_librosa=False)
        audio_mono, frame_rms, full_stats = _compute_full_file_stats(audio_2d, sr)

        if len(audio_mono) < sr:
            report.analysis_error = "Audio too short"
            report.passed = True
            return report

        analysis_slice = _select_active_body_slice(
            audio_mono, frame_rms, sr, effective_max_dur
        )
        was_sliced = len(analysis_slice) < len(audio_mono)

        if fast_post_render and HAS_SCIPY:
            report.spectral, report.drums = _analyze_fast_spectral_and_drums(
                analysis_slice, sr, full_stats
            )
            report.piano = PianoTypeDetection()
        else:
            report.spectral = self._spectral_analyzer.analyze(analysis_slice, sr)
            report.spectral.peak_dbfs = full_stats["peak_dbfs"]
            report.spectral.clipping_ratio = full_stats["clipping_ratio"]
            report.spectral.stereo_width = full_stats["stereo_width"]
            if was_sliced:
                report.spectral.rms_mean = full_stats["rms_mean"]
                report.spectral.rms_max = full_stats["rms_max"]
                report.spectral.dynamic_range_db = full_stats["dynamic_range_db"]
                report.spectral.silence_ratio = full_stats["silence_ratio"]
                report.spectral.integrated_lufs = full_stats["integrated_lufs"]
            if fast_post_render:
                report.drums = DrumDetection()
                report.piano = PianoTypeDetection()
            else:
                report.drums = self._instrument_detector.detect_drums(
                    analysis_slice, sr
                )
                report.piano = self._instrument_detector.detect_piano_type(
                    analysis_slice, sr
                )

        return self._finalize_report(report, target_genre)
