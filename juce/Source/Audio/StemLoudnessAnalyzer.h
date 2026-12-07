/*
  ==============================================================================

    StemLoudnessAnalyzer.h

    Header-only, zero-allocation, headless-testable loudness and auto-level
    analyzer for Audio and Neural Stem buffers in Apollo.

    Computes:
    - Sample peak (linear & dBFS) across channels
    - 100 ms gated stereo RMS (blocks above -60 dBFS) and approximate LUFS
    - Idempotent auto-level gain recommendation (deadband avoids double-boosting
      stems already calibrated by the neural stem server)
    - Explicit one-click normalization gain (NORM -16)

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <cmath>
#include <cstddef>

namespace mmg
{

//==============================================================================
struct StemLoudnessMetrics
{
    float peakLinear = 0.0f;
    float peakDbfs = -120.0f;
    float gatedRmsDbfs = -120.0f;
    float approxLufs = -120.0f;
    float recommendedGainDb = 0.0f;
    bool isSilent = true;
};

//==============================================================================
class StemLoudnessAnalyzer
{
public:
    static constexpr float kSilenceDbfs = -120.0f;
    static constexpr float kGateThresholdDbfs = -60.0f;
    static constexpr float kAutoLevelDeadbandRmsDbfs = -21.0f;
    static constexpr float kAutoLevelDeadbandPeakDbfs = -4.0f;

    /** Analyze an audio buffer using 100 ms gated stereo RMS (blocks above -60 dBFS)
        and sample peak max(|L|, |R|).

        If peakDbfs < minFloorDbfs, returns isSilent = true and recommendedGainDb = 0.0f.
        Applies the idempotent auto-level deadband so already-calibrated stems
        (gatedRmsDbfs >= -21.0 dBFS or peakDbfs >= -4.0 dBFS) receive 0.0 dB. */
    static StemLoudnessMetrics analyzeBuffer(const juce::AudioBuffer<float>& buffer,
                                             double sampleRate,
                                             float targetRmsDbfs = -18.0f,
                                             float peakCeilingDbfs = -3.0f,
                                             float maxBoostDb = 24.0f,
                                             float minFloorDbfs = -65.0f) noexcept
    {
        StemLoudnessMetrics metrics;

        const int numChannels = buffer.getNumChannels();
        const int numSamples = buffer.getNumSamples();
        if (numChannels <= 0 || numSamples <= 0)
            return metrics;

        const double safeSr = (sampleRate > 0.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
        const int blockSamples = juce::jmax(1, static_cast<int>(std::llround(safeSr * 0.1))); // 100 ms

        // 1. Measure sample peak across all channels (for stereo: max(|L|, |R|))
        float peakLin = 0.0f;
        for (int ch = 0; ch < numChannels; ++ch)
        {
            const float* ptr = buffer.getReadPointer(ch);
            if (ptr == nullptr)
                continue;
            for (int i = 0; i < numSamples; ++i)
            {
                const float s = ptr[i];
                if (std::isfinite(s))
                {
                    const float mag = std::abs(s);
                    if (mag > peakLin)
                        peakLin = mag;
                }
            }
        }

        metrics.peakLinear = peakLin;
        if (peakLin > 1e-6f)
            metrics.peakDbfs = juce::jmax(kSilenceDbfs, 20.0f * std::log10(peakLin));
        else
            metrics.peakDbfs = kSilenceDbfs;

        // 2. Compute 100 ms gated stereo RMS (blocks above -60 dBFS => meanSq >= 1e-6)
        constexpr double kGateThresholdMeanSq = 1.0e-6; // 10^(-60 / 10)
        const int rmsChannels = juce::jmin(2, numChannels);
        const float* ch0 = buffer.getReadPointer(0);
        const float* ch1 = (rmsChannels >= 2) ? buffer.getReadPointer(1) : nullptr;

        double gatedSumSq = 0.0;
        int64_t gatedSamples = 0;
        double totalSumSq = 0.0;
        int64_t totalSamples = 0;

        for (int start = 0; start < numSamples; start += blockSamples)
        {
            const int len = juce::jmin(blockSamples, numSamples - start);
            if (len <= 0)
                continue;

            double blockSumSq = 0.0;
            if (ch1 != nullptr)
            {
                for (int i = 0; i < len; ++i)
                {
                    const float l = ch0[start + i];
                    const float r = ch1[start + i];
                    const double dl = std::isfinite(l) ? static_cast<double>(l) : 0.0;
                    const double dr = std::isfinite(r) ? static_cast<double>(r) : 0.0;
                    blockSumSq += 0.5 * (dl * dl + dr * dr);
                }
            }
            else if (ch0 != nullptr)
            {
                for (int i = 0; i < len; ++i)
                {
                    const float l = ch0[start + i];
                    const double dl = std::isfinite(l) ? static_cast<double>(l) : 0.0;
                    blockSumSq += dl * dl;
                }
            }

            const double blockMeanSq = blockSumSq / static_cast<double>(len);
            totalSumSq += blockSumSq;
            totalSamples += len;

            if (blockMeanSq >= kGateThresholdMeanSq)
            {
                gatedSumSq += blockSumSq;
                gatedSamples += len;
            }
        }

        double effectiveMeanSq = 0.0;
        if (gatedSamples > 0)
            effectiveMeanSq = gatedSumSq / static_cast<double>(gatedSamples);
        else if (totalSamples > 0)
            effectiveMeanSq = totalSumSq / static_cast<double>(totalSamples);

        if (effectiveMeanSq > 1.0e-12)
        {
            const float rmsDb = static_cast<float>(10.0 * std::log10(effectiveMeanSq));
            metrics.gatedRmsDbfs = juce::jmax(kSilenceDbfs, rmsDb);
            metrics.approxLufs = juce::jlimit(kSilenceDbfs, 0.0f, metrics.gatedRmsDbfs - 0.691f);
        }
        else
        {
            metrics.gatedRmsDbfs = kSilenceDbfs;
            metrics.approxLufs = kSilenceDbfs;
        }

        // 3. Silence floor guard
        if (!std::isfinite(metrics.peakDbfs) || metrics.peakDbfs < minFloorDbfs)
        {
            metrics.isSilent = true;
            metrics.recommendedGainDb = 0.0f;
            return metrics;
        }

        metrics.isSilent = false;

        // 4. Idempotent auto-level deadband (no double-boost if server already calibrated)
        if (metrics.gatedRmsDbfs >= kAutoLevelDeadbandRmsDbfs
            || metrics.peakDbfs >= kAutoLevelDeadbandPeakDbfs)
        {
            metrics.recommendedGainDb = 0.0f;
            return metrics;
        }

        const float safeMaxBoost = juce::jmax(0.0f, std::isfinite(maxBoostDb) ? maxBoostDb : 24.0f);
        const float rmsDeltaDb = targetRmsDbfs - metrics.gatedRmsDbfs;
        const float peakHeadroomDb = peakCeilingDbfs - metrics.peakDbfs;
        const float rawGainDb = juce::jmin(rmsDeltaDb, peakHeadroomDb);

        metrics.recommendedGainDb = std::isfinite(rawGainDb)
            ? juce::jlimit(-24.0f, safeMaxBoost, rawGainDb)
            : 0.0f;
        return metrics;
    }

    /** Compute idempotent non-destructive auto-level gain in dB for imported/generated stems.
        Returns 0.0f if silent or already within the deadband (gatedRms >= -21 dBFS or peak >= -4 dBFS). */
    static float computeAutoLevelGainDb(const juce::AudioBuffer<float>& buffer,
                                        double sampleRate,
                                        float targetRmsDbfs = -18.0f,
                                        float peakCeilingDbfs = -3.0f,
                                        float maxBoostDb = 24.0f,
                                        float minFloorDbfs = -65.0f) noexcept
    {
        return analyzeBuffer(buffer,
                             sampleRate,
                             targetRmsDbfs,
                             peakCeilingDbfs,
                             maxBoostDb,
                             minFloorDbfs).recommendedGainDb;
    }

    /** Compute explicit one-click normalization gain in dB (e.g. NORM -16).
        Always computes exact gain delta (no auto-level deadband), clamped to [-24.0f, +24.0f].
        Returns 0.0f only if buffer is silent (peak < -65 dBFS). */
    static float computeNormalizeGainDb(const juce::AudioBuffer<float>& buffer,
                                        double sampleRate,
                                        float targetRmsDbfs = -16.0f,
                                        float peakCeilingDbfs = -2.0f) noexcept
    {
        const auto metrics = analyzeBuffer(buffer,
                                           sampleRate,
                                           targetRmsDbfs,
                                           peakCeilingDbfs,
                                           24.0f,
                                           -65.0f);
        if (metrics.isSilent)
            return 0.0f;

        const float rmsDeltaDb = targetRmsDbfs - metrics.gatedRmsDbfs;
        const float peakHeadroomDb = peakCeilingDbfs - metrics.peakDbfs;
        const float rawGainDb = juce::jmin(rmsDeltaDb, peakHeadroomDb);
        return std::isfinite(rawGainDb) ? juce::jlimit(-24.0f, 24.0f, rawGainDb) : 0.0f;
    }
};

} // namespace mmg
