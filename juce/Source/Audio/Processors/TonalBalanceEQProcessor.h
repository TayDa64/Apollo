/*
  ==============================================================================

    TonalBalanceEQProcessor.h

    6-band stereo Parametric + Dynamic EQ processor for the Apollo Spectrum /
    Tonal Balance Control suite.

    Features:
    - Real-time safe (zero heap allocations on the audio thread)
    - Supports Bell, Low Shelf, High Shelf, High-Pass, and Low-Pass filters
    - Per-band Dynamic EQ mode with sidechain bandpass detector, threshold,
      dynamic range (cut or boost), and attack/release envelope ballistics
    - Accurate composite magnitude response evaluation (static + live dynamic)
      for real-time UI visualization
    - Gentle auto-suggest corrective EQ helper against a target curve

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <array>
#include <atomic>
#include <cmath>

namespace Audio
{

class TonalBalanceEQProcessor
{
public:
    static constexpr int numBands = 6;

    enum class FilterType : int
    {
        LowShelf = 0,
        Bell = 1,
        HighShelf = 2,
        HighPass = 3,
        LowPass = 4
    };

    struct BandParams
    {
        bool enabled = true;
        FilterType type = FilterType::Bell;
        float frequencyHz = 1000.0f;
        float gainDb = 0.0f;
        float q = 1.0f;

        // Dynamic EQ parameters
        bool dynamicEnabled = false;
        float thresholdDb = -18.0f;      // -48 .. 0 dBFS
        float dynamicRangeDb = -3.0f;    // -12 .. +12 dB (negative = dynamic cut, positive = dynamic boost)
        float attackMs = 15.0f;          // 2 .. 100 ms
        float releaseMs = 140.0f;        // 20 .. 500 ms
    };

    TonalBalanceEQProcessor();

    //==========================================================================
    // Audio lifecycle
    void prepare(double sampleRate, int maxBlockSize);
    void reset();

    /** Process a stereo/mono slice in place. Lock-free and allocation-free. */
    void processBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples);

    //==========================================================================
    // Parameter setters/getters (thread-safe via atomics)
    void setBypassed(bool shouldBypass);
    bool isBypassed() const { return bypassed.load(std::memory_order_relaxed); }

    void setBandParams(int bandIndex, const BandParams& params);
    BandParams getBandParams(int bandIndex) const;

    void setBandEnabled(int bandIndex, bool enabled);
    void setBandType(int bandIndex, FilterType type);
    void setBandFrequency(int bandIndex, float frequencyHz);
    void setBandGain(int bandIndex, float gainDb);
    void setBandQ(int bandIndex, float q);
    void setBandDynamicEnabled(int bandIndex, bool dynamicEnabled);
    void setBandThresholdDb(int bandIndex, float thresholdDb);
    void setBandDynamicRangeDb(int bandIndex, float rangeDb);
    void setBandAttackMs(int bandIndex, float attackMs);
    void setBandReleaseMs(int bandIndex, float releaseMs);

    /** Reset all bands back to neutral 0 dB default studio layout. */
    void resetAllBands();

    //==========================================================================
    // Real-time metering / visualization readbacks
    /** Current dynamic gain offset applied to band (in dB, 0 if static/below threshold). */
    float getCurrentDynamicGainDb(int bandIndex) const;

    /** Current effective gain (static + dynamic) for band in dB. */
    float getCurrentEffectiveGainDb(int bandIndex) const;

    /** Current sidechain detector level for band in dBFS. */
    float getCurrentDetectorLevelDb(int bandIndex) const;

    /** Evaluate exact composite EQ magnitude response in dB at frequencyHz.
        When ignoreBypass is true, returns the static/dynamic preview curve even while bypassed. */
    float getMagnitudeResponseDb(float frequencyHz,
                                 bool includeDynamic = true,
                                 bool ignoreBypass = false) const;

    /** Evaluate single band magnitude response in dB at frequencyHz. */
    float getBandMagnitudeResponseDb(int bandIndex, float frequencyHz, bool includeDynamic = true) const;

    double getSampleRate() const { return currentSampleRate.load(std::memory_order_relaxed); }

    //==========================================================================
    // Public biquad math helpers (also directly unit-testable)
    struct BiquadCoeffs
    {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
    };

    static BiquadCoeffs computeFilterCoeffs(FilterType type,
                                            double sampleRate,
                                            float freqHz,
                                            float gainDb,
                                            float q);

    static BiquadCoeffs computeBandpassDetectorCoeffs(double sampleRate,
                                                      float freqHz,
                                                      float q);

    static BiquadCoeffs computeDetectorCoeffs(FilterType type,
                                              double sampleRate,
                                              float freqHz,
                                              float q);

    static float evaluateBiquadMagnitudeDb(const BiquadCoeffs& c,
                                           double sampleRate,
                                           float freqHz);

private:
    struct AtomicBandParams
    {
        std::atomic<bool> enabled { true };
        std::atomic<int> type { static_cast<int>(FilterType::Bell) };
        std::atomic<float> frequencyHz { 1000.0f };
        std::atomic<float> gainDb { 0.0f };
        std::atomic<float> q { 1.0f };
        std::atomic<bool> dynamicEnabled { false };
        std::atomic<float> thresholdDb { -18.0f };
        std::atomic<float> dynamicRangeDb { -3.0f };
        std::atomic<float> attackMs { 15.0f };
        std::atomic<float> releaseMs { 140.0f };

        // Audio-thread -> UI readbacks
        std::atomic<float> currentDynamicGainDb { 0.0f };
        std::atomic<float> currentEffectiveGainDb { 0.0f };
        std::atomic<float> currentDetectorLevelDb { -90.0f };
    };

    struct BiquadState
    {
        float z1 = 0.0f;
        float z2 = 0.0f;

        void reset() noexcept { z1 = 0.0f; z2 = 0.0f; }

        inline float processSample(float x, const BiquadCoeffs& c) noexcept
        {
            const float y = c.b0 * x + z1;
            z1 = c.b1 * x - c.a1 * y + z2;
            z2 = c.b2 * x - c.a2 * y;
            // Flush subnormals
            if (std::abs(z1) < 1.0e-20f) z1 = 0.0f;
            if (std::abs(z2) < 1.0e-20f) z2 = 0.0f;
            return y;
        }
    };

    struct BandDSPState
    {
        BiquadState filterL;
        BiquadState filterR;
        BiquadState detectorL;
        BiquadState detectorR;
        BiquadCoeffs filterCoeffs;
        BiquadCoeffs detectorCoeffs;

        float detectorEnvelope = 0.0f;
        float smoothedDynamicGainDb = 0.0f;

        // Cached values for dirty detection
        int lastType = -1;
        float lastFreq = -1.0f;
        float lastQ = -1.0f;
        float lastEffectiveGain = 999.0f;
        double lastSampleRate = 0.0;

        void reset() noexcept
        {
            filterL.reset();
            filterR.reset();
            detectorL.reset();
            detectorR.reset();
            detectorEnvelope = 0.0f;
            smoothedDynamicGainDb = 0.0f;
        }
    };

    std::array<AtomicBandParams, numBands> bands;
    std::array<BandDSPState, numBands> dspStates;
    std::atomic<bool> bypassed { false };
    std::atomic<double> currentSampleRate { 44100.0 };
};

} // namespace Audio
