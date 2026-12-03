"""Performance and acoustic accuracy tests for the vectorized DSP mastering pipeline.

Covers the 4 Slice 7.5 vectorized mastering modules:
1. multimodal_gen.multiband_dynamics
2. multimodal_gen.true_peak_limiter
3. multimodal_gen.spectral_processing (ResonanceSuppressor, DynamicEQ, STFTProcessor)
4. multimodal_gen.auto_gain_staging (LUFSMeter, AutoGainStaging, TruePeakLimiter)
"""

from __future__ import annotations

import time
import numpy as np
import pytest

from multimodal_gen.multiband_dynamics import (
    BandCompressor,
    BandParams,
    MULTIBAND_PRESETS,
    MultibandDynamics,
    MultibandDynamicsParams,
    multiband_compress,
)
from multimodal_gen.true_peak_limiter import (
    TruePeakLimiter,
    TruePeakLimiterParams,
    linear_to_db,
    measure_true_peak,
)
from multimodal_gen.spectral_processing import (
    DynamicEQ,
    DynamicEQBand,
    DynamicEQParams,
    ResonanceSuppressor,
    ResonanceSuppressorParams,
    SPECTRAL_PRESETS,
    STFTProcessor,
    apply_spectral_preset,
)
from multimodal_gen.auto_gain_staging import (
    AutoGainStaging,
    GainStagingParams,
    LUFSMeter,
    TruePeakLimiter as GainStagingLimiter,
)


SR = 44100


def _make_stereo_program(duration_s: float = 5.0, seed: int = 42) -> np.ndarray:
    """Create a realistic broadband stereo test signal with bass, mids, highs, and transients."""
    rng = np.random.default_rng(seed)
    n = int(SR * duration_s)
    t = np.arange(n, dtype=np.float64) / SR
    # Modulated multi-band program material
    burst = 0.6 + 0.4 * np.sin(2.0 * np.pi * 1.25 * t)
    sig_l = burst * (
        0.35 * np.sin(2.0 * np.pi * 90.0 * t)
        + 0.25 * np.sin(2.0 * np.pi * 850.0 * t)
        + 0.15 * np.sin(2.0 * np.pi * 4200.0 * t)
        + 0.08 * rng.standard_normal(n)
    )
    sig_r = burst * (
        0.34 * np.sin(2.0 * np.pi * 90.0 * t + 0.08)
        + 0.24 * np.sin(2.0 * np.pi * 880.0 * t + 0.15)
        + 0.14 * np.sin(2.0 * np.pi * 4200.0 * t + 0.2)
        + 0.08 * rng.standard_normal(n)
    )
    return np.column_stack([sig_l, sig_r]).astype(np.float64)


class TestMasteringSpeedGate:
    """Assert 5-second stereo mastering stages run well under 1.0s total (down from ~6.7s)."""

    def test_5s_stereo_all_four_stages_under_1s(self) -> None:
        audio = _make_stereo_program(duration_s=5.0, seed=42)

        # Warm one tiny call so cached FIR coefficients are initialized cleanly
        _ = measure_true_peak(audio[:256], oversampling=4)

        t0 = time.perf_counter()
        mb_out = multiband_compress(audio, preset="mastering_glue", sample_rate=SR)
        t_mb = time.perf_counter() - t0

        rs = ResonanceSuppressor(SPECTRAL_PRESETS["harsh_tamer"], sample_rate=SR)
        t0 = time.perf_counter()
        rs_out = rs.process(mb_out)
        t_rs = time.perf_counter() - t0

        ags = AutoGainStaging(
            GainStagingParams(target_lufs=-14.0, target_true_peak=-1.0),
            sample_rate=SR,
        )
        t0 = time.perf_counter()
        ags_out = ags.process(rs_out)
        t_ags = time.perf_counter() - t0

        tpl = TruePeakLimiter(TruePeakLimiterParams(ceiling_dbtp=-1.0), sample_rate=SR)
        t0 = time.perf_counter()
        final_out = tpl.process(ags_out)
        t_tpl = time.perf_counter() - t0

        total = t_mb + t_rs + t_ags + t_tpl

        # Finite stereo output invariants
        for stage_name, arr in [
            ("multiband_compress", mb_out),
            ("resonance_suppressor", rs_out),
            ("auto_gain_staging", ags_out),
            ("true_peak_limiter", final_out),
        ]:
            assert arr.shape == audio.shape, f"{stage_name} changed shape"
            assert np.all(np.isfinite(arr)), f"{stage_name} produced NaN/Inf"

        # True peak ceiling compliance
        final_tp_dbtp = linear_to_db(measure_true_peak(final_out, oversampling=4))
        assert final_tp_dbtp <= -1.0 + 0.15, (
            f"Final true peak {final_tp_dbtp:.2f} dBTP exceeded ceiling -1.0 dBTP"
        )
        report = tpl.get_compliance_report()
        assert report["compliant"] is True

        # Integrated loudness within reasonable tolerance of -14 LUFS target
        measured_lufs = LUFSMeter(sample_rate=SR).measure_integrated(ags_out)
        assert abs(measured_lufs - (-14.0)) <= 1.0, (
            f"AutoGainStaging integrated LUFS {measured_lufs:.2f} drifted from -14.0 LUFS"
        )

        # Speed gate: total across all 4 stages must be < 1.0s (down from ~6.7s)
        assert total < 1.0, (
            f"5s stereo 4-stage total {total:.3f}s exceeded 1.0s gate "
            f"(mb={t_mb:.3f}s, rs={t_rs:.3f}s, ags={t_ags:.3f}s, tpl={t_tpl:.3f}s)"
        )


class TestTruePeakLimiterAccuracy:
    """Verify strict true-peak ceiling, ISP catching, passthrough, and edge cases."""

    @pytest.mark.parametrize("ceiling_dbtp", [-1.0, -0.3, -3.0])
    def test_hot_stereo_honors_ceiling(self, ceiling_dbtp: float) -> None:
        audio = _make_stereo_program(duration_s=1.0, seed=7) * 3.0
        limiter = TruePeakLimiter(
            TruePeakLimiterParams(ceiling_dbtp=ceiling_dbtp), sample_rate=SR
        )
        limited = limiter.process(audio)
        assert limited.shape == audio.shape
        assert np.all(np.isfinite(limited))

        out_tp_db = linear_to_db(measure_true_peak(limited, oversampling=4))
        assert out_tp_db <= ceiling_dbtp + 0.15
        assert limiter.get_compliance_report()["compliant"] is True

    def test_intersample_peak_stress_wave_caught(self) -> None:
        # Classic +3 dB ISP waveform: [0, +0.99, +0.99, 0, -0.99, -0.99, ...]
        pattern = np.array([0.0, 0.99, 0.99, 0.0, -0.99, -0.99], dtype=np.float64)
        mono = np.tile(pattern, 2000)
        in_tp_db = linear_to_db(measure_true_peak(mono, oversampling=4))
        assert in_tp_db > 0.0, "Stress signal should contain >0 dBTP intersample peaks"

        limiter = TruePeakLimiter(TruePeakLimiterParams(ceiling_dbtp=-1.0), sample_rate=SR)
        limited = limiter.process(mono)
        out_tp_db = linear_to_db(measure_true_peak(limited, oversampling=4))
        assert out_tp_db <= -1.0 + 0.15
        assert limiter.get_compliance_report()["compliant"] is True

    def test_quiet_passthrough_and_short_arrays(self) -> None:
        quiet = _make_stereo_program(duration_s=0.2, seed=9) * 0.1
        limiter = TruePeakLimiter(TruePeakLimiterParams(ceiling_dbtp=-1.0), sample_rate=SR)
        out = limiter.process(quiet)
        assert np.allclose(out, quiet, atol=1e-12)

        for n in [0, 1, 4, 16]:
            arr = np.ones((n, 2), dtype=np.float64) * 1.5
            res = limiter.process(arr)
            assert res.shape == arr.shape
            assert np.all(np.isfinite(res))


class TestMultibandDynamicsAccuracy:
    """Verify vectorized multiband compressor curve, metering, and presets."""

    def test_gain_reduction_array_matches_scalar(self) -> None:
        bp = BandParams(
            threshold_db=-18.0,
            ratio=4.0,
            expander_threshold_db=-55.0,
            expander_ratio=2.5,
        )
        comp = BandCompressor(bp, sample_rate=SR)
        levels = np.linspace(-80.0, 0.0, 401)
        vec_gr = comp._calculate_gain_reduction_array(levels)
        scalar_gr = np.array([comp._calculate_gain_reduction(float(x)) for x in levels])
        assert np.allclose(vec_gr, scalar_gr, atol=1e-12)

    def test_compression_reduces_loud_signal_and_populates_meters(self) -> None:
        t = np.arange(SR, dtype=np.float64) / SR
        loud = np.column_stack([
            0.8 * np.sin(2.0 * np.pi * 200.0 * t) + 0.6 * np.sin(2.0 * np.pi * 1500.0 * t),
            0.8 * np.sin(2.0 * np.pi * 200.0 * t) + 0.6 * np.sin(2.0 * np.pi * 1500.0 * t),
        ])
        params = MultibandDynamicsParams(
            crossover_freqs=(100.0, 500.0, 4000.0),
            band_params=[
                BandParams(threshold_db=-24.0, ratio=4.0, makeup_gain_db=0.0)
                for _ in range(4)
            ],
            link_bands=True,
        )
        proc = MultibandDynamics(params, sample_rate=SR)
        out = proc.process(loud)
        assert out.shape == loud.shape
        assert np.all(np.isfinite(out))
        assert np.sqrt(np.mean(out ** 2)) < np.sqrt(np.mean(loud ** 2))
        meters = proc.get_band_meters()
        assert len(meters) == 4
        assert any(m["gain_reduction_db"] > 0.5 for m in meters.values())

    @pytest.mark.parametrize("preset_name", list(MULTIBAND_PRESETS.keys()))
    def test_all_presets_run_cleanly(self, preset_name: str) -> None:
        audio = _make_stereo_program(duration_s=0.5, seed=3)
        out = multiband_compress(audio, preset=preset_name, sample_rate=SR)
        assert out.shape == audio.shape
        assert np.all(np.isfinite(out))


class TestSpectralProcessingAccuracy:
    """Verify ResonanceSuppressor, DynamicEQ, and STFTProcessor vectorized accuracy."""

    def test_resonance_suppressor_attenuates_harsh_4khz_peak(self) -> None:
        n = SR * 2
        t = np.arange(n, dtype=np.float64) / SR
        rng = np.random.default_rng(11)
        base = 0.08 * rng.standard_normal(n) + 0.15 * np.sin(2.0 * np.pi * 220.0 * t)
        # 4500 Hz sits cleanly inside the [4000, 5040] Hz analysis band
        harsh_tone = 0.55 * np.sin(2.0 * np.pi * 4500.0 * t)
        stereo = np.column_stack([base + harsh_tone, base + harsh_tone])

        params = ResonanceSuppressorParams(
            sensitivity=0.8,
            max_reduction_db=12.0,
            frequency_range=(2000.0, 8000.0),
            num_bands=6,
        )
        suppressor = ResonanceSuppressor(params, sample_rate=SR)
        out = suppressor.process(stereo)

        assert out.shape == stereo.shape
        assert np.all(np.isfinite(out))

        # Measure energy around 4.5 kHz before vs after suppression
        freqs = np.fft.rfftfreq(n, 1.0 / SR)
        in_spec = np.abs(np.fft.rfft(stereo[:, 0]))
        out_spec = np.abs(np.fft.rfft(out[:, 0]))
        idx_res = int(np.argmin(np.abs(freqs - 4500.0)))
        assert out_spec[idx_res] < in_spec[idx_res] * 0.75, (
            f"Expected >=25% attenuation at 4.5kHz resonance, got "
            f"{out_spec[idx_res]:.1f} vs {in_spec[idx_res]:.1f}"
        )

    def test_stft_processor_cola_reconstruction(self) -> None:
        t = np.arange(SR, dtype=np.float64) / SR
        mono = 0.5 * np.sin(2.0 * np.pi * 440.0 * t) + 0.3 * np.sin(2.0 * np.pi * 1320.0 * t)
        proc = STFTProcessor(fft_size=2048, hop_size=512, sample_rate=SR)
        out = proc.process(mono)
        assert out.shape == mono.shape
        # Check steady-state interior (away from Hann boundary fade-in/out)
        interior_err = np.max(np.abs(out[2048:-2048] - mono[2048:-2048]))
        assert interior_err < 1e-10

    def test_dynamic_eq_and_presets_finite(self) -> None:
        audio = _make_stereo_program(duration_s=0.5, seed=5)
        eq = DynamicEQ(
            DynamicEQParams(bands=[DynamicEQBand(frequency=3000.0, threshold_db=-24.0, ratio=4.0)]),
            sample_rate=SR,
        )
        out = eq.process(audio)
        assert out.shape == audio.shape
        assert np.all(np.isfinite(out))

        for preset in ("de_esser", "harsh_tamer", "master_air", "radio_ready"):
            p_out = apply_spectral_preset(audio, preset, sample_rate=SR)
            assert p_out.shape == audio.shape
            assert np.all(np.isfinite(p_out))


class TestAutoGainStagingAccuracy:
    """Verify vectorized LUFS metering and AutoGainStaging accuracy."""

    def test_lufs_meter_matches_reference_sine_and_silence(self) -> None:
        meter = LUFSMeter(sample_rate=SR)
        # Silence
        assert meter.measure_integrated(np.zeros((SR, 2), dtype=np.float64)) == -np.inf

        # 1 kHz stereo sine at -20 dBFS per channel:
        # K-weighting at 1 kHz is ~0 dB; stereo sum of two -20 dBFS sines (RMS -23 dBFS each)
        # gives 2 * (0.1^2 / 2) = 0.01 -> -0.691 + 10*log10(0.01) = -20.69 LUFS (+ slight K-shelf ~+0.7 dB -> ~-20.0)
        t = np.arange(SR * 2, dtype=np.float64) / SR
        amp = 10.0 ** (-20.0 / 20.0)
        sine = np.column_stack([amp * np.sin(2.0 * np.pi * 1000.0 * t)] * 2)
        lufs = meter.measure_integrated(sine)
        assert isinstance(lufs, float)
        assert -21.5 < lufs < -18.5

        analysis = meter.get_full_analysis(sine)
        assert np.isfinite(analysis["integrated_lufs"])
        assert np.isfinite(analysis["momentary_max_lufs"])
        assert np.isfinite(analysis["true_peak_dbtp"])
        assert analysis["loudness_range_lu"] >= 0.0

    def test_auto_gain_staging_hits_target_and_internal_limiter_protects_peaks(self) -> None:
        audio = _make_stereo_program(duration_s=2.0, seed=19) * 0.25
        ags = AutoGainStaging(
            GainStagingParams(target_lufs=-14.0, target_true_peak=-1.0, use_limiter=True),
            sample_rate=SR,
        )
        out = ags.process(audio)
        assert out.shape == audio.shape
        assert np.all(np.isfinite(out))

        out_lufs = LUFSMeter(sample_rate=SR).measure_integrated(out)
        assert abs(out_lufs - (-14.0)) <= 0.6

        # Test internal limiter on hot signal directly
        lim = GainStagingLimiter(ceiling_dbtp=-1.0, release_ms=80.0, sample_rate=SR)
        hot = _make_stereo_program(duration_s=1.0, seed=21) * 3.0
        limited = lim.process(hot)
        assert np.max(np.abs(limited)) <= 10.0 ** (-1.0 / 20.0) + 1e-3
