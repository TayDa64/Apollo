/*
  ==============================================================================

    TonalBalanceAnalyzer.h

    Tonal Balance Control 3-inspired DSP analysis engine, curated genre target
    curves, Target Blender, Reference Curve capture/profiling, and Enhanced
    Metering (Vocal Balance, Dynamics / Crest Factor, Spectral Stereo Width).

    Pure DSP & data module (no GUI dependencies) for deterministic headless
    unit testing and clean separation from SpectrumComponent.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <vector>

namespace Audio
{

//==============================================================================
struct TonalTargetCurve
{
    static constexpr int numFineBands = 31;   // ISO 1/3-octave: 20 Hz .. 20 kHz
    static constexpr int numBroadBands = 4;   // Low, Low-Mid, High-Mid, High

    juce::String id;
    juce::String name;
    juce::String category;
    bool isCustom = false;

    // Tilt-normalized (pink-noise-flat) relative dB targets around 0 dB mean
    std::array<float, numFineBands> centerDb {};
    std::array<float, numFineBands> minDb {};
    std::array<float, numFineBands> maxDb {};

    // 4-band broad view envelopes
    std::array<float, numBroadBands> broadCenterDb {};
    std::array<float, numBroadBands> broadMinDb {};
    std::array<float, numBroadBands> broadMaxDb {};

    // Target low-end crest factor sweet spot (dB, e.g. 9.0 Hip-Hop .. 14.0 Jazz)
    float targetLowEndCrestDb = 11.0f;

    /** Recompute the 4 broad bands from the 31 fine bands. */
    void recomputeBroadBandsFromFine();

    /** Serialize to/from JSON var for custom reference persistence. */
    juce::var toJson() const;
    static bool fromJson(const juce::var& json, TonalTargetCurve& outCurve);
};

//==============================================================================
class TonalTargetLibrary
{
public:
    static const std::array<float, TonalTargetCurve::numFineBands>& getFineBandFrequencies();
    static const std::array<float, TonalTargetCurve::numBroadBands + 1>& getBroadBandEdgesHz();
    static const char* getBroadBandLabel(int index);

    /** Built-in TBC 3-inspired genre target curves. */
    static std::vector<TonalTargetCurve> createBuiltInCurves();

    /** Morph smoothly between Target A (mix01=0) and Target B (mix01=1). */
    static TonalTargetCurve blendCurves(const TonalTargetCurve& a,
                                        const TonalTargetCurve& b,
                                        float mix01);

    /** Map an Apollo genre string (e.g. "trap_soul", "boom_bap") to a built-in curve id. */
    static juce::String matchGenreCurveId(const juce::String& genreName);

    /** Persist / load custom target curves as JSON files in directory. */
    static bool saveCustomCurve(const TonalTargetCurve& curve, const juce::File& directory);
    static std::vector<TonalTargetCurve> loadCustomCurves(const juce::File& directory);
};

//==============================================================================
struct EnhancedMixMetrics
{
    bool hasSignal = false;
    float inputRmsDb = -90.0f;

    // 1. Vocal Balance (relative dB around ideal pocket 0 dB; negative = buried, positive = forward)
    float vocalBalanceDb = 0.0f;
    float vocalProminenceNormalized = 0.5f;   // 0 = buried (-12dB), 0.5 = balanced (0dB), 1 = forward (+12dB)
    bool usingDirectVocalStem = false;

    // 2. Dynamics Meter (Punch vs Density / Crest Factor)
    float crestFactorDb = 10.0f;              // Full-band short-term peak-to-RMS (dB)
    float lowEndCrestDb = 10.0f;              // 20–250 Hz low-end crest factor (dB)
    float punchToDensity01 = 0.5f;            // 0 = Dense (brickwalled), 0.5 = Balanced, 1 = Punchy (high crest)
    float shortTermPeakDb = -90.0f;

    // 3. Stereo Width Meter (Spectral M/S width & phase correlation)
    float overallWidth01 = 0.0f;              // 0 = pure mono, 0.5..0.85 = healthy stereo, 1.0 = ultra-wide
    float phaseCorrelation = 1.0f;            // -1.0 (out of phase) .. +1.0 (mono coherent)
    std::array<float, TonalTargetCurve::numBroadBands> bandWidth01 {};       // Per broad band (0..1)
    std::array<float, TonalTargetCurve::numBroadBands> bandCorrelation {{ 1.0f, 1.0f, 1.0f, 1.0f }};
};

//==============================================================================
class TonalBalanceAnalyzer
{
public:
    static constexpr int fftOrder = 12;              // 4096-point FFT (~10.8 Hz bin resolution at 44.1kHz)
    static constexpr int fftSize = 1 << fftOrder;
    static constexpr int classicBands = 64;

    enum class AveragingMode
    {
        RealTime = 0,   // ~0.35s responsive
        Short2s  = 1,   // ~2.0s
        Medium5s = 2,   // ~5.0s
        Long10s  = 3,   // ~10.0s
        Infinite = 4    // Cumulative mean since reset
    };

    TonalBalanceAnalyzer();

    //==========================================================================
    // Audio input (lock-free, safe to call from audio thread or WASAPI capture thread)
    void pushStereoSamples(const float* left,
                           const float* right,
                           int numSamples,
                           double sampleRate);

    /** Optional direct vocal stem RMS from live tracks (Clearance 2). */
    void setDirectVocalTrackRms(float rmsLinear)
    {
        directVocalTrackRms.store(juce::jmax(0.0f, rmsLinear), std::memory_order_relaxed);
    }

    //==========================================================================
    // Processing & Configuration (called on UI timer thread or directly in tests)
    /** Drain queued stereo frames, run FFT + enhanced meters. Returns true if new frame processed. */
    bool processPendingSamples();

    /** Lock-free consumer-side discard of queued FIFO samples (safe while audio thread pushes). */
    void discardPendingSamples();

    void reset();
    void resetAverage();

    void setAveragingMode(AveragingMode mode);
    AveragingMode getAveragingMode() const { return averagingMode; }

    //==========================================================================
    // Analysis readouts
    const std::array<float, TonalTargetCurve::numFineBands>& getFineCurveDb() const { return fineCurveRelativeDb; }
    const std::array<float, TonalTargetCurve::numBroadBands>& getBroadCurveDb() const { return broadCurveRelativeDb; }
    const std::array<float, classicBands>& getClassicSpectrum01() const { return classicSpectrum01; }
    const std::array<float, classicBands>& getClassicPeakHold01() const { return classicPeakHold01; }
    const EnhancedMixMetrics& getMetrics() const { return metrics; }
    bool hasValidSpectrum() const { return hasActiveSpectrum; }
    double getCurrentSampleRate() const { return currentSampleRate; }

    //==========================================================================
    // Live Reference Curve Capture (from Apollo mix or WASAPI external loopback)
    void beginReferenceCapture();
    void cancelReferenceCapture();
    bool isCapturingReference() const { return capturingReference; }
    double getCaptureElapsedSeconds() const { return captureFramesAccumulated * (static_cast<double>(hopSize) / juce::jmax(8000.0, currentSampleRate)); }
    int getCaptureFrameCount() const { return captureFramesAccumulated; }

    /** Finish capture and build a normalized TonalTargetCurve with natural tolerance corridor. */
    bool finishReferenceCapture(const juce::String& curveName, TonalTargetCurve& outCurve);

    //==========================================================================
    // Offline Reference Audio Profiling (WAV / MP3 / FLAC / AIFF / OGG)
    static bool profileAudioBuffer(const juce::AudioBuffer<float>& buffer,
                                   double sampleRate,
                                   const juce::String& curveName,
                                   TonalTargetCurve& outCurve);

    static bool profileAudioFile(const juce::File& audioFile,
                                 const juce::String& curveName,
                                 TonalTargetCurve& outCurve,
                                 juce::String* errorMessage = nullptr);

    //==========================================================================
    // Auto-Suggest Corrective EQ helper (gentle +/- 3.5 dB nudges toward target)
    static std::array<float, 6> computeSuggestedEQGains(
        const std::array<float, TonalTargetCurve::numFineBands>& liveCurveDb,
        const TonalTargetCurve& targetCurve,
        const std::array<float, 6>& bandFrequenciesHz,
        float maxCorrectionDb = 3.5f);

private:
    static constexpr int ringCapacity = 32768;
    static constexpr int hopSize = fftSize / 2; // 50% overlap (2048 samples)

    void analyzeCurrentFrame();
    void updateTimeDomainDynamics(const float* left, const float* right, int count);
    void computeFineAndBroadBands(std::array<float, TonalTargetCurve::numFineBands>& outFineRawDb,
                                  std::array<float, TonalTargetCurve::numBroadBands>& outBroadWidth,
                                  std::array<float, TonalTargetCurve::numBroadBands>& outBroadCorr,
                                  float& outOverallWidth,
                                  float& outOverallCorr,
                                  float& outVocalBandMidPower,
                                  float& outTotalPower);

    // Lock-free stereo FIFO (single producer -> single consumer)
    juce::AbstractFifo fifo { ringCapacity };
    std::vector<float> fifoLeft;
    std::vector<float> fifoRight;
    std::atomic<double> incomingSampleRate { 44100.0 };
    std::atomic<float> directVocalTrackRms { 0.0f };

    // Staging window buffers (consumer thread only)
    std::array<float, fftSize> windowLeft {};
    std::array<float, fftSize> windowRight {};
    int stagedSamples = 0;
    double currentSampleRate = 44100.0;

    // FFT processors
    juce::dsp::FFT fft { fftOrder };
    juce::dsp::WindowingFunction<float> hannWindow { fftSize, juce::dsp::WindowingFunction<float>::hann };
    std::array<float, fftSize * 2> fftBufL {};
    std::array<float, fftSize * 2> fftBufR {};

    // Averaging state (linear power domain for accurate spectral integration)
    AveragingMode averagingMode = AveragingMode::Short2s;
    std::array<double, TonalTargetCurve::numFineBands> avgFinePower {};
    int infiniteFrameCount = 0;
    bool hasActiveSpectrum = false;
    int silentFrameStreak = 0;
    int idlePollStreak = 0;

    // Relative display curves (mean-centered around 0 dB for apples-to-apples comparison)
    std::array<float, TonalTargetCurve::numFineBands> fineCurveRelativeDb {};
    std::array<float, TonalTargetCurve::numBroadBands> broadCurveRelativeDb {};
    std::array<float, classicBands> classicSpectrum01 {};
    std::array<float, classicBands> classicPeakHold01 {};
    std::array<int, classicBands> classicPeakCountdown {};

    // Time-domain dynamics state (full-band + 250 Hz Butterworth low-pass for Low-End Crest)
    double lowPassZ1 = 0.0;
    double lowPassZ2 = 0.0;
    double lowPassSampleRate = 0.0;
    double lpB0 = 0.0, lpB1 = 0.0, lpB2 = 0.0, lpA1 = 0.0, lpA2 = 0.0;
    void updateLowEndFilterCoeffs(double sr);

    double dynSumSqFull = 0.0;
    double dynPeakFull = 0.0;
    double dynSumSqLow = 0.0;
    double dynPeakLow = 0.0;
    int dynSampleCount = 0;

    // Enhanced metrics output
    EnhancedMixMetrics metrics;

    // Reference capture accumulation state
    bool capturingReference = false;
    std::array<double, TonalTargetCurve::numFineBands> captureSumDb {};
    std::array<double, TonalTargetCurve::numFineBands> captureSumSqDb {};
    double captureLowEndCrestSum = 0.0;
    int captureFramesAccumulated = 0;
};

} // namespace Audio
