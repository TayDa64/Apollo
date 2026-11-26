/*
  ==============================================================================

    TonalBalanceEQProcessor.cpp

    Implementation of the 6-band Parametric + Dynamic EQ processor.

  ==============================================================================
*/

#include "TonalBalanceEQProcessor.h"
#include <algorithm>

namespace Audio
{

namespace
{
constexpr double kPi = 3.14159265358979323846;

inline float clampFrequency(float freqHz, double sampleRate) noexcept
{
    const float nyquistLimit = static_cast<float>(std::max(1000.0, sampleRate * 0.46));
    return juce::jlimit(20.0f, std::min(20000.0f, nyquistLimit), freqHz);
}
} // namespace

//==============================================================================
TonalBalanceEQProcessor::TonalBalanceEQProcessor()
{
    resetAllBands();
}

void TonalBalanceEQProcessor::resetAllBands()
{
    const std::array<BandParams, numBands> defaults {{
        { true, FilterType::LowShelf,   80.0f,   0.0f, 0.71f, false, -18.0f, -3.0f, 15.0f, 140.0f },
        { true, FilterType::Bell,      250.0f,   0.0f, 1.10f, false, -18.0f, -3.0f, 15.0f, 140.0f },
        { true, FilterType::Bell,      800.0f,   0.0f, 1.00f, false, -18.0f, -3.0f, 15.0f, 140.0f },
        { true, FilterType::Bell,     2500.0f,   0.0f, 1.10f, false, -18.0f, -3.0f, 12.0f, 120.0f },
        { true, FilterType::Bell,     6000.0f,   0.0f, 1.20f, false, -20.0f, -3.0f, 10.0f, 100.0f },
        { true, FilterType::HighShelf,12000.0f,  0.0f, 0.71f, false, -20.0f, -3.0f, 10.0f, 100.0f }
    }};

    for (int i = 0; i < numBands; ++i)
        setBandParams(i, defaults[static_cast<size_t>(i)]);
}

void TonalBalanceEQProcessor::prepare(double sampleRate, int /*maxBlockSize*/)
{
    const double validSr = (sampleRate > 8000.0) ? sampleRate : 44100.0;
    currentSampleRate.store(validSr, std::memory_order_relaxed);
    reset();
}

void TonalBalanceEQProcessor::reset()
{
    for (int i = 0; i < numBands; ++i)
    {
        dspStates[static_cast<size_t>(i)].reset();
        dspStates[static_cast<size_t>(i)].lastSampleRate = 0.0; // force coeff recompute
        bands[static_cast<size_t>(i)].currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
        bands[static_cast<size_t>(i)].currentEffectiveGainDb.store(
            bands[static_cast<size_t>(i)].gainDb.load(std::memory_order_relaxed),
            std::memory_order_relaxed);
        bands[static_cast<size_t>(i)].currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
    }
}

//==============================================================================
void TonalBalanceEQProcessor::setBypassed(bool shouldBypass)
{
    bypassed.store(shouldBypass, std::memory_order_relaxed);
    if (shouldBypass)
    {
        for (int i = 0; i < numBands; ++i)
        {
            auto& b = bands[static_cast<size_t>(i)];
            b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentEffectiveGainDb.store(b.gainDb.load(std::memory_order_relaxed), std::memory_order_relaxed);
            b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
        }
    }
}

void TonalBalanceEQProcessor::setBandParams(int bandIndex, const BandParams& params)
{
    if (bandIndex < 0 || bandIndex >= numBands)
        return;

    auto& b = bands[static_cast<size_t>(bandIndex)];
    const float clampedGain = juce::jlimit(-12.0f, 12.0f, params.gainDb);
    const bool supportsDyn = (params.type == FilterType::Bell
                              || params.type == FilterType::LowShelf
                              || params.type == FilterType::HighShelf);
    const bool effDyn = params.dynamicEnabled && supportsDyn;

    b.enabled.store(params.enabled, std::memory_order_relaxed);
    b.type.store(static_cast<int>(params.type), std::memory_order_relaxed);
    b.frequencyHz.store(juce::jlimit(20.0f, 20000.0f, params.frequencyHz), std::memory_order_relaxed);
    b.gainDb.store(clampedGain, std::memory_order_relaxed);
    b.q.store(juce::jlimit(0.3f, 10.0f, params.q), std::memory_order_relaxed);
    b.dynamicEnabled.store(effDyn, std::memory_order_relaxed);
    b.thresholdDb.store(juce::jlimit(-48.0f, 0.0f, params.thresholdDb), std::memory_order_relaxed);
    b.dynamicRangeDb.store(juce::jlimit(-12.0f, 12.0f, params.dynamicRangeDb), std::memory_order_relaxed);
    b.attackMs.store(juce::jlimit(2.0f, 100.0f, params.attackMs), std::memory_order_relaxed);
    b.releaseMs.store(juce::jlimit(20.0f, 500.0f, params.releaseMs), std::memory_order_relaxed);

    if (!params.enabled || !effDyn)
    {
        b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
        b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
        b.currentEffectiveGainDb.store(params.enabled ? clampedGain : 0.0f, std::memory_order_relaxed);
    }
}

TonalBalanceEQProcessor::BandParams TonalBalanceEQProcessor::getBandParams(int bandIndex) const
{
    BandParams p;
    if (bandIndex < 0 || bandIndex >= numBands)
        return p;

    const auto& b = bands[static_cast<size_t>(bandIndex)];
    p.enabled = b.enabled.load(std::memory_order_relaxed);
    p.type = static_cast<FilterType>(b.type.load(std::memory_order_relaxed));
    p.frequencyHz = b.frequencyHz.load(std::memory_order_relaxed);
    p.gainDb = b.gainDb.load(std::memory_order_relaxed);
    p.q = b.q.load(std::memory_order_relaxed);
    p.dynamicEnabled = b.dynamicEnabled.load(std::memory_order_relaxed);
    p.thresholdDb = b.thresholdDb.load(std::memory_order_relaxed);
    p.dynamicRangeDb = b.dynamicRangeDb.load(std::memory_order_relaxed);
    p.attackMs = b.attackMs.load(std::memory_order_relaxed);
    p.releaseMs = b.releaseMs.load(std::memory_order_relaxed);
    return p;
}

void TonalBalanceEQProcessor::setBandEnabled(int bandIndex, bool enabled)
{
    if (bandIndex >= 0 && bandIndex < numBands)
    {
        auto& b = bands[static_cast<size_t>(bandIndex)];
        b.enabled.store(enabled, std::memory_order_relaxed);
        if (!enabled)
        {
            b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentEffectiveGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
        }
    }
}

void TonalBalanceEQProcessor::setBandType(int bandIndex, FilterType type)
{
    if (bandIndex >= 0 && bandIndex < numBands)
    {
        auto& b = bands[static_cast<size_t>(bandIndex)];
        b.type.store(static_cast<int>(type), std::memory_order_relaxed);
        if (type == FilterType::HighPass || type == FilterType::LowPass)
        {
            b.dynamicEnabled.store(false, std::memory_order_relaxed);
            b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
            b.currentEffectiveGainDb.store(0.0f, std::memory_order_relaxed);
        }
    }
}

void TonalBalanceEQProcessor::setBandFrequency(int bandIndex, float frequencyHz)
{
    if (bandIndex >= 0 && bandIndex < numBands)
        bands[static_cast<size_t>(bandIndex)].frequencyHz.store(juce::jlimit(20.0f, 20000.0f, frequencyHz), std::memory_order_relaxed);
}

void TonalBalanceEQProcessor::setBandGain(int bandIndex, float gainDb)
{
    if (bandIndex >= 0 && bandIndex < numBands)
    {
        auto& b = bands[static_cast<size_t>(bandIndex)];
        const float clamped = juce::jlimit(-12.0f, 12.0f, gainDb);
        b.gainDb.store(clamped, std::memory_order_relaxed);
        if (!b.dynamicEnabled.load(std::memory_order_relaxed))
            b.currentEffectiveGainDb.store(clamped, std::memory_order_relaxed);
    }
}

void TonalBalanceEQProcessor::setBandQ(int bandIndex, float q)
{
    if (bandIndex >= 0 && bandIndex < numBands)
        bands[static_cast<size_t>(bandIndex)].q.store(juce::jlimit(0.3f, 10.0f, q), std::memory_order_relaxed);
}

void TonalBalanceEQProcessor::setBandDynamicEnabled(int bandIndex, bool dynamicEnabled)
{
    if (bandIndex >= 0 && bandIndex < numBands)
    {
        auto& b = bands[static_cast<size_t>(bandIndex)];
        const auto type = static_cast<FilterType>(b.type.load(std::memory_order_relaxed));
        const bool allowed = (type == FilterType::Bell
                              || type == FilterType::LowShelf
                              || type == FilterType::HighShelf);
        const bool effDyn = dynamicEnabled && allowed;
        b.dynamicEnabled.store(effDyn, std::memory_order_relaxed);
        if (!effDyn)
        {
            b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
            b.currentEffectiveGainDb.store(b.gainDb.load(std::memory_order_relaxed), std::memory_order_relaxed);
        }
    }
}

void TonalBalanceEQProcessor::setBandThresholdDb(int bandIndex, float thresholdDb)
{
    if (bandIndex >= 0 && bandIndex < numBands)
        bands[static_cast<size_t>(bandIndex)].thresholdDb.store(juce::jlimit(-48.0f, 0.0f, thresholdDb), std::memory_order_relaxed);
}

void TonalBalanceEQProcessor::setBandDynamicRangeDb(int bandIndex, float rangeDb)
{
    if (bandIndex >= 0 && bandIndex < numBands)
        bands[static_cast<size_t>(bandIndex)].dynamicRangeDb.store(juce::jlimit(-12.0f, 12.0f, rangeDb), std::memory_order_relaxed);
}

void TonalBalanceEQProcessor::setBandAttackMs(int bandIndex, float attackMs)
{
    if (bandIndex >= 0 && bandIndex < numBands)
        bands[static_cast<size_t>(bandIndex)].attackMs.store(juce::jlimit(2.0f, 100.0f, attackMs), std::memory_order_relaxed);
}

void TonalBalanceEQProcessor::setBandReleaseMs(int bandIndex, float releaseMs)
{
    if (bandIndex >= 0 && bandIndex < numBands)
        bands[static_cast<size_t>(bandIndex)].releaseMs.store(juce::jlimit(20.0f, 500.0f, releaseMs), std::memory_order_relaxed);
}

float TonalBalanceEQProcessor::getCurrentDynamicGainDb(int bandIndex) const
{
    if (bandIndex < 0 || bandIndex >= numBands)
        return 0.0f;
    return bands[static_cast<size_t>(bandIndex)].currentDynamicGainDb.load(std::memory_order_relaxed);
}

float TonalBalanceEQProcessor::getCurrentEffectiveGainDb(int bandIndex) const
{
    if (bandIndex < 0 || bandIndex >= numBands)
        return 0.0f;
    return bands[static_cast<size_t>(bandIndex)].currentEffectiveGainDb.load(std::memory_order_relaxed);
}

float TonalBalanceEQProcessor::getCurrentDetectorLevelDb(int bandIndex) const
{
    if (bandIndex < 0 || bandIndex >= numBands)
        return -90.0f;
    return bands[static_cast<size_t>(bandIndex)].currentDetectorLevelDb.load(std::memory_order_relaxed);
}

//==============================================================================
// Exact RBJ Audio EQ Cookbook biquad coefficient formulas
TonalBalanceEQProcessor::BiquadCoeffs TonalBalanceEQProcessor::computeFilterCoeffs(
    FilterType type,
    double sampleRate,
    float freqHz,
    float gainDb,
    float q)
{
    BiquadCoeffs c;
    const double sr = (sampleRate > 8000.0) ? sampleRate : 44100.0;
    const double f0 = static_cast<double>(clampFrequency(freqHz, sr));
    const double Q = static_cast<double>(juce::jlimit(0.25f, 12.0f, q));
    const double w0 = 2.0 * kPi * f0 / sr;
    const double cosW0 = std::cos(w0);
    const double sinW0 = std::sin(w0);
    const double alpha = sinW0 / (2.0 * Q);
    const double A = std::pow(10.0, static_cast<double>(juce::jlimit(-24.0f, 24.0f, gainDb)) / 40.0);

    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a0 = 1.0, a1 = 0.0, a2 = 0.0;

    switch (type)
    {
        case FilterType::Bell:
        {
            if (std::abs(gainDb) < 1.0e-4f)
                return c;
            b0 = 1.0 + alpha * A;
            b1 = -2.0 * cosW0;
            b2 = 1.0 - alpha * A;
            a0 = 1.0 + alpha / A;
            a1 = -2.0 * cosW0;
            a2 = 1.0 - alpha / A;
            break;
        }
        case FilterType::LowShelf:
        {
            if (std::abs(gainDb) < 1.0e-4f)
                return c;
            const double sqrtA = std::sqrt(A);
            const double shelfAlpha = sinW0 * 0.5 * std::sqrt(std::max(0.01, (A + 1.0 / A) * (1.0 / std::min(Q, 2.0) - 1.0) + 2.0));
            const double twoSqrtAAlpha = 2.0 * sqrtA * shelfAlpha;
            b0 = A * ((A + 1.0) - (A - 1.0) * cosW0 + twoSqrtAAlpha);
            b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cosW0);
            b2 = A * ((A + 1.0) - (A - 1.0) * cosW0 - twoSqrtAAlpha);
            a0 = (A + 1.0) + (A - 1.0) * cosW0 + twoSqrtAAlpha;
            a1 = -2.0 * ((A - 1.0) + (A + 1.0) * cosW0);
            a2 = (A + 1.0) + (A - 1.0) * cosW0 - twoSqrtAAlpha;
            break;
        }
        case FilterType::HighShelf:
        {
            if (std::abs(gainDb) < 1.0e-4f)
                return c;
            const double sqrtA = std::sqrt(A);
            const double shelfAlpha = sinW0 * 0.5 * std::sqrt(std::max(0.01, (A + 1.0 / A) * (1.0 / std::min(Q, 2.0) - 1.0) + 2.0));
            const double twoSqrtAAlpha = 2.0 * sqrtA * shelfAlpha;
            b0 = A * ((A + 1.0) + (A - 1.0) * cosW0 + twoSqrtAAlpha);
            b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosW0);
            b2 = A * ((A + 1.0) + (A - 1.0) * cosW0 - twoSqrtAAlpha);
            a0 = (A + 1.0) - (A - 1.0) * cosW0 + twoSqrtAAlpha;
            a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosW0);
            a2 = (A + 1.0) - (A - 1.0) * cosW0 - twoSqrtAAlpha;
            break;
        }
        case FilterType::HighPass:
        {
            b0 = (1.0 + cosW0) * 0.5;
            b1 = -(1.0 + cosW0);
            b2 = (1.0 + cosW0) * 0.5;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosW0;
            a2 = 1.0 - alpha;
            break;
        }
        case FilterType::LowPass:
        {
            b0 = (1.0 - cosW0) * 0.5;
            b1 = 1.0 - cosW0;
            b2 = (1.0 - cosW0) * 0.5;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cosW0;
            a2 = 1.0 - alpha;
            break;
        }
    }

    if (std::abs(a0) < 1.0e-12)
        return c;

    const double invA0 = 1.0 / a0;
    c.b0 = static_cast<float>(b0 * invA0);
    c.b1 = static_cast<float>(b1 * invA0);
    c.b2 = static_cast<float>(b2 * invA0);
    c.a1 = static_cast<float>(a1 * invA0);
    c.a2 = static_cast<float>(a2 * invA0);
    return c;
}

TonalBalanceEQProcessor::BiquadCoeffs TonalBalanceEQProcessor::computeBandpassDetectorCoeffs(
    double sampleRate,
    float freqHz,
    float q)
{
    BiquadCoeffs c;
    const double sr = (sampleRate > 8000.0) ? sampleRate : 44100.0;
    const double f0 = static_cast<double>(clampFrequency(freqHz, sr));
    const double Q = static_cast<double>(juce::jlimit(0.65f, 8.0f, q));
    const double w0 = 2.0 * kPi * f0 / sr;
    const double cosW0 = std::cos(w0);
    const double sinW0 = std::sin(w0);
    const double alpha = sinW0 / (2.0 * Q);

    // Constant 0 dB peak gain bandpass (RBJ BPF)
    const double b0 = alpha;
    const double b1 = 0.0;
    const double b2 = -alpha;
    const double a0 = 1.0 + alpha;
    const double a1 = -2.0 * cosW0;
    const double a2 = 1.0 - alpha;

    const double invA0 = 1.0 / a0;
    c.b0 = static_cast<float>(b0 * invA0);
    c.b1 = static_cast<float>(b1 * invA0);
    c.b2 = static_cast<float>(b2 * invA0);
    c.a1 = static_cast<float>(a1 * invA0);
    c.a2 = static_cast<float>(a2 * invA0);
    return c;
}

TonalBalanceEQProcessor::BiquadCoeffs TonalBalanceEQProcessor::computeDetectorCoeffs(
    FilterType type,
    double sampleRate,
    float freqHz,
    float q)
{
    // For shelves, sense the full shelf passband (LPF for LowShelf, HPF for HighShelf);
    // for Bell bands, sense the focused frequency neighborhood via RBJ bandpass.
    if (type == FilterType::LowShelf)
        return computeFilterCoeffs(FilterType::LowPass, sampleRate, freqHz, 0.0f, 0.707f);
    if (type == FilterType::HighShelf)
        return computeFilterCoeffs(FilterType::HighPass, sampleRate, freqHz, 0.0f, 0.707f);
    return computeBandpassDetectorCoeffs(sampleRate, freqHz, std::max(0.7f, q));
}

float TonalBalanceEQProcessor::evaluateBiquadMagnitudeDb(const BiquadCoeffs& c,
                                                         double sampleRate,
                                                         float freqHz)
{
    const double sr = (sampleRate > 8000.0) ? sampleRate : 44100.0;
    const double w = 2.0 * kPi * static_cast<double>(juce::jlimit(10.0f, static_cast<float>(sr * 0.49), freqHz)) / sr;
    const double cosW = std::cos(w);
    const double sinW = std::sin(w);
    const double cos2W = std::cos(2.0 * w);
    const double sin2W = std::sin(2.0 * w);

    const double numRe = static_cast<double>(c.b0) + static_cast<double>(c.b1) * cosW + static_cast<double>(c.b2) * cos2W;
    const double numIm = -static_cast<double>(c.b1) * sinW - static_cast<double>(c.b2) * sin2W;
    const double denRe = 1.0 + static_cast<double>(c.a1) * cosW + static_cast<double>(c.a2) * cos2W;
    const double denIm = -static_cast<double>(c.a1) * sinW - static_cast<double>(c.a2) * sin2W;

    const double numMagSq = numRe * numRe + numIm * numIm;
    const double denMagSq = std::max(1.0e-18, denRe * denRe + denIm * denIm);
    const double mag = std::sqrt(std::max(1.0e-18, numMagSq / denMagSq));
    return static_cast<float>(20.0 * std::log10(mag));
}

float TonalBalanceEQProcessor::getBandMagnitudeResponseDb(int bandIndex,
                                                          float frequencyHz,
                                                          bool includeDynamic) const
{
    if (bandIndex < 0 || bandIndex >= numBands)
        return 0.0f;

    const auto p = getBandParams(bandIndex);
    if (!p.enabled)
        return 0.0f;

    const float dynOffset = (includeDynamic && p.dynamicEnabled)
                                ? getCurrentDynamicGainDb(bandIndex)
                                : 0.0f;
    const float effectiveGain = juce::jlimit(-18.0f, 18.0f, p.gainDb + dynOffset);
    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const auto coeffs = computeFilterCoeffs(p.type, sr, p.frequencyHz, effectiveGain, p.q);
    return evaluateBiquadMagnitudeDb(coeffs, sr, frequencyHz);
}

float TonalBalanceEQProcessor::getMagnitudeResponseDb(float frequencyHz,
                                                      bool includeDynamic,
                                                      bool ignoreBypass) const
{
    if (!ignoreBypass && bypassed.load(std::memory_order_relaxed))
        return 0.0f;

    float totalDb = 0.0f;
    for (int i = 0; i < numBands; ++i)
        totalDb += getBandMagnitudeResponseDb(i, frequencyHz, includeDynamic);
    return totalDb;
}

//==============================================================================
void TonalBalanceEQProcessor::processBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples)
{
    if (numSamples <= 0 || buffer.getNumChannels() <= 0 || startSample < 0 || startSample >= buffer.getNumSamples())
        return;

    numSamples = std::min(numSamples, buffer.getNumSamples() - startSample);
    if (numSamples <= 0)
        return;

    if (bypassed.load(std::memory_order_relaxed))
    {
        for (int i = 0; i < numBands; ++i)
        {
            dspStates[static_cast<size_t>(i)].reset();
            bands[static_cast<size_t>(i)].currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            bands[static_cast<size_t>(i)].currentEffectiveGainDb.store(
                bands[static_cast<size_t>(i)].gainDb.load(std::memory_order_relaxed),
                std::memory_order_relaxed);
            bands[static_cast<size_t>(i)].currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
        }
        return;
    }

    const double sr = currentSampleRate.load(std::memory_order_relaxed);
    const int numChannels = buffer.getNumChannels();
    float* left = buffer.getWritePointer(0, startSample);
    float* right = (numChannels > 1) ? buffer.getWritePointer(1, startSample) : nullptr;

    constexpr int subBlockSize = 32;

    for (int bIdx = 0; bIdx < numBands; ++bIdx)
    {
        auto& b = bands[static_cast<size_t>(bIdx)];
        auto& st = dspStates[static_cast<size_t>(bIdx)];

        if (!b.enabled.load(std::memory_order_relaxed))
        {
            st.reset();
            b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentEffectiveGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);
            continue;
        }

        const int typeInt = b.type.load(std::memory_order_relaxed);
        const auto filterType = static_cast<FilterType>(typeInt);
        const float freqHz = b.frequencyHz.load(std::memory_order_relaxed);
        const float staticGainDb = b.gainDb.load(std::memory_order_relaxed);
        const float qVal = b.q.load(std::memory_order_relaxed);
        const bool dynOn = b.dynamicEnabled.load(std::memory_order_relaxed)
                           && (filterType == FilterType::Bell
                               || filterType == FilterType::LowShelf
                               || filterType == FilterType::HighShelf);

        const bool baseGeomChanged = (st.lastType != typeInt)
                                     || (std::abs(st.lastFreq - freqHz) > 0.05f)
                                     || (std::abs(st.lastQ - qVal) > 0.002f)
                                     || (std::abs(st.lastSampleRate - sr) > 1.0);

        if (baseGeomChanged)
        {
            st.detectorCoeffs = computeDetectorCoeffs(filterType, sr, freqHz, qVal);
            st.lastType = typeInt;
            st.lastFreq = freqHz;
            st.lastQ = qVal;
            st.lastSampleRate = sr;
            st.lastEffectiveGain = 999.0f; // force filter coeff update
        }

        if (!dynOn)
        {
            st.smoothedDynamicGainDb *= 0.85f;
            if (std::abs(st.smoothedDynamicGainDb) < 0.01f)
                st.smoothedDynamicGainDb = 0.0f;

            const float effGain = staticGainDb;
            const bool isUnity = (filterType == FilterType::Bell
                                  || filterType == FilterType::LowShelf
                                  || filterType == FilterType::HighShelf)
                                 && std::abs(effGain) < 0.01f;

            b.currentDynamicGainDb.store(0.0f, std::memory_order_relaxed);
            b.currentEffectiveGainDb.store(effGain, std::memory_order_relaxed);
            b.currentDetectorLevelDb.store(-90.0f, std::memory_order_relaxed);

            if (isUnity)
            {
                st.filterL.reset();
                st.filterR.reset();
                continue;
            }

            if (std::abs(st.lastEffectiveGain - effGain) > 0.005f)
            {
                st.filterCoeffs = computeFilterCoeffs(filterType, sr, freqHz, effGain, qVal);
                st.lastEffectiveGain = effGain;
            }

            if (right != nullptr)
            {
                for (int i = 0; i < numSamples; ++i)
                {
                    left[i] = st.filterL.processSample(left[i], st.filterCoeffs);
                    right[i] = st.filterR.processSample(right[i], st.filterCoeffs);
                }
            }
            else
            {
                for (int i = 0; i < numSamples; ++i)
                    left[i] = st.filterL.processSample(left[i], st.filterCoeffs);
            }
            continue;
        }

        // Dynamic EQ active: process in 32-sample sub-blocks for silky gain modulation
        const float threshDb = b.thresholdDb.load(std::memory_order_relaxed);
        const float dynRangeDb = b.dynamicRangeDb.load(std::memory_order_relaxed);
        const float attackMs = b.attackMs.load(std::memory_order_relaxed);
        const float releaseMs = b.releaseMs.load(std::memory_order_relaxed);

        const float envAttackCoeff = std::exp(-1000.0f / (std::max(1.0f, attackMs) * static_cast<float>(sr)));
        const float envReleaseCoeff = std::exp(-1000.0f / (std::max(5.0f, releaseMs) * static_cast<float>(sr)));
        const float subRate = static_cast<float>(sr) / static_cast<float>(subBlockSize);
        const float gainAttackCoeff = std::exp(-1000.0f / (std::max(2.0f, attackMs) * subRate));
        const float gainReleaseCoeff = std::exp(-1000.0f / (std::max(10.0f, releaseMs) * subRate));

        float lastDetectorDb = -90.0f;

        for (int offset = 0; offset < numSamples; offset += subBlockSize)
        {
            const int count = std::min(subBlockSize, numSamples - offset);

            // 1. Run stereo-linked sidechain detector (RMS-linked so wide/anti-phase stereo never cancels!)
            for (int i = 0; i < count; ++i)
            {
                const int idx = offset + i;
                const float bandL = st.detectorL.processSample(left[idx], st.detectorCoeffs);
                float detMag = std::abs(bandL);
                if (right != nullptr)
                {
                    const float bandR = st.detectorR.processSample(right[idx], st.detectorCoeffs);
                    detMag = std::sqrt(0.5f * (bandL * bandL + bandR * bandR));
                }
                const float coeff = (detMag > st.detectorEnvelope) ? envAttackCoeff : envReleaseCoeff;
                st.detectorEnvelope = coeff * st.detectorEnvelope + (1.0f - coeff) * detMag;
            }

            if (st.detectorEnvelope < 1.0e-12f)
                st.detectorEnvelope = 0.0f;

            // Approximate RMS-like dBFS from rectified envelope (~+3 dB peak-to-RMS scaling)
            lastDetectorDb = (st.detectorEnvelope > 1.0e-6f)
                                 ? (20.0f * std::log10(st.detectorEnvelope))
                                 : -120.0f;

            // Soft-knee proportional dynamic offset over a 12 dB drive window above threshold
            constexpr float kneeWidthDb = 4.0f;
            const float overDb = lastDetectorDb - threshDb;
            float drive01 = 0.0f;
            if (overDb > -kneeWidthDb * 0.5f)
            {
                float effectiveOver = overDb;
                if (overDb < kneeWidthDb * 0.5f)
                {
                    const float t = overDb + kneeWidthDb * 0.5f;
                    effectiveOver = (t * t) / (2.0f * kneeWidthDb);
                }
                drive01 = juce::jlimit(0.0f, 1.0f, effectiveOver / 12.0f);
            }

            const float targetDynGainDb = dynRangeDb * drive01;
            const bool engaging = std::abs(targetDynGainDb) > std::abs(st.smoothedDynamicGainDb);
            const float gCoeff = engaging ? gainAttackCoeff : gainReleaseCoeff;
            st.smoothedDynamicGainDb = gCoeff * st.smoothedDynamicGainDb + (1.0f - gCoeff) * targetDynGainDb;

            const float effGainDb = juce::jlimit(-18.0f, 18.0f, staticGainDb + st.smoothedDynamicGainDb);
            if (std::abs(st.lastEffectiveGain - effGainDb) > 0.02f)
            {
                st.filterCoeffs = computeFilterCoeffs(filterType, sr, freqHz, effGainDb, qVal);
                st.lastEffectiveGain = effGainDb;
            }

            if (right != nullptr)
            {
                for (int i = 0; i < count; ++i)
                {
                    const int idx = offset + i;
                    left[idx] = st.filterL.processSample(left[idx], st.filterCoeffs);
                    right[idx] = st.filterR.processSample(right[idx], st.filterCoeffs);
                }
            }
            else
            {
                for (int i = 0; i < count; ++i)
                {
                    const int idx = offset + i;
                    left[idx] = st.filterL.processSample(left[idx], st.filterCoeffs);
                }
            }
        }

        b.currentDynamicGainDb.store(st.smoothedDynamicGainDb, std::memory_order_relaxed);
        b.currentEffectiveGainDb.store(juce::jlimit(-18.0f, 18.0f, staticGainDb + st.smoothedDynamicGainDb),
                                       std::memory_order_relaxed);
        b.currentDetectorLevelDb.store(lastDetectorDb, std::memory_order_relaxed);
    }
}

} // namespace Audio
