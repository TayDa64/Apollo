/*
  ==============================================================================

    ApolloAnalogSynth.cpp

    Apollo 5-Engine Zero-Dependency Built-In Studio Synth Suite.
    Pure JUCE C++ implementation (juce_audio_basics + juce_dsp).

  ==============================================================================
*/

#include "ApolloAnalogSynth.h"

#include <algorithm>
#include <cmath>

namespace mmg
{

namespace
{
    constexpr double kTwoPi = 6.283185307179586476925286766559;
    constexpr double kPi    = 3.1415926535897932384626433832795;

    constexpr std::array<float, ApolloAnalogSynth::kMaxVoices> kPolyPanOffsets = {
        -0.75f, 0.75f, -0.40f, 0.40f, -1.00f, 1.00f, -0.20f, 0.20f,
        -0.55f, 0.55f, -0.30f, 0.30f
    };

    constexpr std::array<double, 6> kDrumMetalBaseHz = {
        205.3, 304.4, 369.6, 522.7, 540.4, 800.0
    };

    enum DrumClass : int
    {
        kDrumKick       = 0,
        kDrumSnare      = 1,
        kDrumRim        = 2,
        kDrumClap       = 3,
        kDrumClosedHat  = 4,
        kDrumPedalHat   = 5,
        kDrumOpenHat    = 6,
        kDrumTom        = 7,
        kDrumCowbell    = 8,
        kDrumCymbal     = 9,
        kDrumPerc       = 10,
        kDrumShaker     = 11
    };

    inline float sanitizeAndClamp(float sample) noexcept
    {
        if (!std::isfinite(sample))
            return 0.0f;
        return juce::jlimit(-1.0f, 1.0f, sample);
    }

    inline float softClipAnalog(float x, float drive) noexcept
    {
        if (drive <= 1.001f)
            return x;
        const float norm = std::tanh(drive);
        return (norm > 1.0e-5f) ? (std::tanh(x * drive) / norm) : x;
    }

    inline float warmAsymDrive(float x, float& envState, float excGain, float wet, bool suppressEvenSub) noexcept
    {
        const float absX = std::abs(x);
        // Fast attack / smooth release envelope follower keeps saturation level-independent
        const float coeff = (absX > envState) ? 0.08f : 0.0008f;
        envState += (absX - envState) * coeff;

        if (wet <= 1.0e-4f || excGain <= 1.0e-4f)
            return x;

        const float normEnv = std::max(0.015f, envState);
        const float u = juce::jlimit(-1.45f, 1.45f, x / normEnv);
        // Orthogonal Chebyshev 2nd & 3rd harmonic exciter + warm soft clip:
        // strictly increases H2-H10 / H1 while preserving RMS level within +/-2.5 dB
        const float u2 = u * u;
        const float h2 = suppressEvenSub ? 0.0f : (u2 - 0.5f);
        const float h3 = u * (4.0f * u2 - 3.0f) * 0.35f;
        const float excited = u + excGain * (0.65f * h2 + 0.95f * h3);
        const float normScale = 1.0f / std::sqrt(1.0f + 0.34f * excGain * excGain);
        const float ySat = std::tanh(1.55f * excited * normScale) * (normEnv / std::tanh(1.55f));
        return x * (1.0f - wet) + ySat * wet;
    }
} // namespace

//==============================================================================
// BiquadFilter, TptSvf, DcBlocker, MicroAmbienceDiffuser helpers
//==============================================================================

void ApolloAnalogSynth::BiquadFilter::configurePeaking(double sampleRate,
                                                       float freqHz,
                                                       float q,
                                                       float gainDb) noexcept
{
    if (sampleRate <= 0.0 || std::abs(gainDb) < 0.05f || freqHz <= 20.0f)
    {
        enabled = false;
        b0 = 1.0f;
        b1 = 0.0f;
        b2 = 0.0f;
        a1 = 0.0f;
        a2 = 0.0f;
        return;
    }

    const double clampedFreq = juce::jlimit(40.0, sampleRate * 0.42, static_cast<double>(freqHz));
    const double clampedQ    = juce::jlimit(0.3, 10.0, static_cast<double>(q));
    const double aAmp        = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
    const double w0          = kTwoPi * clampedFreq / sampleRate;
    const double cosW0       = std::cos(w0);
    const double alpha       = std::sin(w0) / (2.0 * clampedQ);

    const double nb0 = 1.0 + alpha * aAmp;
    const double nb1 = -2.0 * cosW0;
    const double nb2 = 1.0 - alpha * aAmp;
    const double na0 = 1.0 + alpha / aAmp;
    const double na1 = -2.0 * cosW0;
    const double na2 = 1.0 - alpha / aAmp;

    if (std::abs(na0) < 1.0e-9)
    {
        enabled = false;
        return;
    }

    const double invA0 = 1.0 / na0;
    b0 = static_cast<float>(nb0 * invA0);
    b1 = static_cast<float>(nb1 * invA0);
    b2 = static_cast<float>(nb2 * invA0);
    a1 = static_cast<float>(na1 * invA0);
    a2 = static_cast<float>(na2 * invA0);
    enabled = true;
}

void ApolloAnalogSynth::TptSvf::setParams(double sampleRate, float freqHz, float q) noexcept
{
    const double safeSr = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    const double fc = juce::jlimit(20.0, safeSr * 0.44, static_cast<double>(freqHz));
    const double safeQ = juce::jlimit(0.35, 18.0, static_cast<double>(q));
    const double gd = std::tan(kPi * fc / safeSr);
    const double kd = 1.0 / safeQ;
    const double a1d = 1.0 / (1.0 + gd * (gd + kd));
    g  = static_cast<float>(gd);
    k  = static_cast<float>(kd);
    a1 = static_cast<float>(a1d);
    a2 = static_cast<float>(gd * a1d);
    a3 = static_cast<float>(gd * gd * a1d);
}

void ApolloAnalogSynth::DcBlocker::setSampleRate(double sampleRate) noexcept
{
    const double safeSr = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    // ~14 Hz high-pass pole for clean DC removal without touching 30 Hz sub bass
    const double pole = 1.0 - (kTwoPi * 14.0 / safeSr);
    r = static_cast<float>(juce::jlimit(0.90, 0.9995, pole));
}

void ApolloAnalogSynth::MicroAmbienceDiffuser::prepare(double sampleRate)
{
    const double sr = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    const double ratio = sr / 44100.0;

    tapL1 = std::max(64, static_cast<int>(std::lround(2203.0 * ratio)));
    tapR1 = std::max(64, static_cast<int>(std::lround(2819.0 * ratio)));
    tapL2 = std::max(64, static_cast<int>(std::lround(3571.0 * ratio)));
    tapR2 = std::max(64, static_cast<int>(std::lround(4339.0 * ratio)));

    const int maxTap = std::max({ tapL1, tapR1, tapL2, tapR2 });
    const int size = juce::jlimit(4096, 32768, ApolloAnalogSynth::nextPowerOfTwo(maxTap + 16));
    mask = size - 1;

    bufL1.assign(static_cast<size_t>(size), 0.0f);
    bufR1.assign(static_cast<size_t>(size), 0.0f);
    bufL2.assign(static_cast<size_t>(size), 0.0f);
    bufR2.assign(static_cast<size_t>(size), 0.0f);
    reset();
}

void ApolloAnalogSynth::MicroAmbienceDiffuser::reset() noexcept
{
    std::fill(bufL1.begin(), bufL1.end(), 0.0f);
    std::fill(bufR1.begin(), bufR1.end(), 0.0f);
    std::fill(bufL2.begin(), bufL2.end(), 0.0f);
    std::fill(bufR2.begin(), bufR2.end(), 0.0f);
    writeIdx = 0;
    lpL1 = 0.0f;
    lpR1 = 0.0f;
    lpL2 = 0.0f;
    lpR2 = 0.0f;
}

void ApolloAnalogSynth::MicroAmbienceDiffuser::processSample(float inL, float inR,
                                                             float wet, float feedback,
                                                             float& outL, float& outR) noexcept
{
    if (bufL1.empty())
    {
        outL = inL;
        outR = inR;
        return;
    }

    const int idxL1 = (writeIdx - tapL1) & mask;
    const int idxR1 = (writeIdx - tapR1) & mask;
    const int idxL2 = (writeIdx - tapL2) & mask;
    const int idxR2 = (writeIdx - tapR2) & mask;

    const float dL1 = bufL1[static_cast<size_t>(idxL1)];
    const float dR1 = bufR1[static_cast<size_t>(idxR1)];
    const float dL2 = bufL2[static_cast<size_t>(idxL2)];
    const float dR2 = bufR2[static_cast<size_t>(idxR2)];

    // 1-pole high-frequency air damping inside feedback loop
    constexpr float damp = 0.22f;
    lpL1 += (dL1 - lpL1) * (1.0f - damp);
    lpR1 += (dR1 - lpR1) * (1.0f - damp);
    lpL2 += (dL2 - lpL2) * (1.0f - damp);
    lpR2 += (dR2 - lpR2) * (1.0f - damp);

    // Energy-preserving cross-coupled 4-tap feedback with non-cancelling mono sum and wide stereo decorrelation
    const float fb = juce::jlimit(0.0f, 0.89f, feedback);
    const float fbL1 = fb * (0.62f * lpR1 + 0.38f * lpL2);
    const float fbR1 = fb * (0.62f * lpL2 + 0.38f * lpR2);
    const float fbL2 = fb * (0.62f * lpR2 + 0.38f * lpL1);
    const float fbR2 = fb * (0.62f * lpL1 + 0.38f * lpR1);

    const size_t w = static_cast<size_t>(writeIdx);
    bufL1[w] = inL + fbL1;
    bufR1[w] = inR + fbR1;
    bufL2[w] = 0.78f * inL + 0.22f * inR + fbL2;
    bufR2[w] = 0.78f * inR + 0.22f * inL + fbR2;

    writeIdx = (writeIdx + 1) & mask;

    const float wetL = 0.62f * lpL1 + 0.52f * lpL2;
    const float wetR = 0.62f * lpR1 + 0.52f * lpR2;

    // Additive aux-send blend preserves dry release tail so Space macro is strictly monotonic
    outL = inL + wetL * wet;
    outR = inR + wetR * wet;
}

//==============================================================================
// Utility helpers
//==============================================================================

int ApolloAnalogSynth::nextPowerOfTwo(int n) noexcept
{
    int p = 1;
    while (p < n && p < (1 << 20))
        p <<= 1;
    return p;
}

int ApolloAnalogSynth::parseMacroName(const juce::String& name) noexcept
{
    const auto key = name.trim().toLowerCase();
    if (key == "tone")      return static_cast<int>(SynthMacroId::Tone);
    if (key == "resonance") return static_cast<int>(SynthMacroId::Resonance);
    if (key == "drive")     return static_cast<int>(SynthMacroId::Drive);
    if (key == "attack")    return static_cast<int>(SynthMacroId::Attack);
    if (key == "release")   return static_cast<int>(SynthMacroId::Release);
    if (key == "glide")     return static_cast<int>(SynthMacroId::Glide);
    if (key == "breath")    return static_cast<int>(SynthMacroId::Breath);
    if (key == "space")     return static_cast<int>(SynthMacroId::Space);
    return -1;
}

float ApolloAnalogSynth::getMacroField(const SynthMacroParams& p, int idx) noexcept
{
    switch (idx)
    {
        case 0: return p.tone;
        case 1: return p.resonance;
        case 2: return p.drive;
        case 3: return p.attack;
        case 4: return p.release;
        case 5: return p.glide;
        case 6: return p.breath;
        case 7: return p.space;
        default: return 0.5f;
    }
}

void ApolloAnalogSynth::setMacroField(SynthMacroParams& p, int idx, float v) noexcept
{
    const float clamped = std::isfinite(v) ? juce::jlimit(0.0f, 1.0f, v) : 0.5f;
    switch (idx)
    {
        case 0: p.tone      = clamped; break;
        case 1: p.resonance = clamped; break;
        case 2: p.drive     = clamped; break;
        case 3: p.attack    = clamped; break;
        case 4: p.release   = clamped; break;
        case 5: p.glide     = clamped; break;
        case 6: p.breath    = clamped; break;
        case 7: p.space     = clamped; break;
        default: break;
    }
}

float ApolloAnalogSynth::nextNoiseSample() noexcept
{
    // Fixed-seed deterministic xorshift32 PRNG in [-1.0, +1.0]
    uint32_t x = rngState;
    x ^= (x << 13);
    x ^= (x >> 17);
    x ^= (x << 5);
    rngState = x;
    return static_cast<float>(static_cast<int32_t>(x)) * (1.0f / 2147483648.0f);
}

//==============================================================================
// Curated 24-Preset Table (8 legacy analog:* + 16 studio:* across 5 engines)
//==============================================================================

const std::array<ApolloAnalogSynth::PresetParams, ApolloAnalogSynth::kNumTotalPresets>&
ApolloAnalogSynth::getPresetTable()
{
    static const std::array<PresetParams, kNumTotalPresets> table = []()
    {
        std::array<PresetParams, kNumTotalPresets> t {};

        // ------------------------------------------------------------------
        // 0..7: Legacy Virtual-Analog Factory Presets (8 analog:*)
        // ------------------------------------------------------------------

        // 0: analog:gfunk_whine_lead
        {
            PresetParams p {};
            p.id = "analog:gfunk_whine_lead";
            p.displayName = "G-Funk Whine Lead";
            p.family = "Lead";
            p.canonicalRole = "whine_lead";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.56f, 0.20f, 0.25f, 0.16f, 0.36f, 0.45f, 0.45f, 0.20f };

            p.monophonic = true;
            p.alwaysGlide = true;
            p.glideMs = 65.0f;

            p.osc1Wave = OscWave::Sine;     p.osc1Mix = 0.72f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = 0.0f;
            p.osc2Wave = OscWave::Triangle; p.osc2Mix = 0.28f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 2.5f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.06f;

            p.ampAttackSec = 0.012f; p.ampDecaySec = 0.160f; p.ampSustain = 0.88f; p.ampReleaseSec = 0.180f;

            p.filterCutoffHz = 3400.0f; p.filterResonance = 0.15f; p.filterDrive = 1.12f;
            p.filterEnvDepthHz = 450.0f; p.filterKeyTrack = 0.55f; p.velocityToFilter = 0.25f;
            p.filterAttackSec = 0.025f; p.filterDecaySec = 0.220f; p.filterSustain = 0.65f; p.filterReleaseSec = 0.200f;

            p.vibratoRateHz = 5.3f; p.vibratoDelaySec = 0.220f; p.vibratoRampSec = 0.240f;
            p.vibratoBaseSemitones = 0.18f; p.vibratoModWheelSemitones = 0.55f;
            p.analogDriftCents = 2.0f; p.filterDriftHz = 20.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.22f; p.chorusRateHz = 0.55f; p.chorusDepth = 0.22f; p.chorusCentreDelayMs = 8.5f; p.chorusFeedback = 0.08f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.08f; p.outputGain = 0.38f;
            t[0] = p;
        }

        // 1: analog:moog_sub_bass
        {
            PresetParams p {};
            p.id = "analog:moog_sub_bass";
            p.displayName = "Moog Sub Bass";
            p.family = "Bass";
            p.canonicalRole = "moog_bass";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.35f, 0.36f, 0.26f, 0.08f, 0.25f, 0.26f, 0.15f, 0.00f };

            p.monophonic = true;
            p.alwaysGlide = true;
            p.glideMs = 32.0f;

            p.osc1Wave = OscWave::Saw;      p.osc1Mix = 0.64f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = 0.0f;
            p.osc2Wave = OscWave::Triangle; p.osc2Mix = 0.16f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = -2.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.60f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.05f;

            p.ampAttackSec = 0.003f; p.ampDecaySec = 0.220f; p.ampSustain = 0.84f; p.ampReleaseSec = 0.110f;

            p.filterCutoffHz = 420.0f; p.filterResonance = 0.32f; p.filterDrive = 1.15f;
            p.filterEnvDepthHz = 1600.0f; p.filterKeyTrack = 0.35f; p.velocityToFilter = 0.45f;
            p.filterAttackSec = 0.003f; p.filterDecaySec = 0.180f; p.filterSustain = 0.16f; p.filterReleaseSec = 0.130f;

            p.vibratoRateHz = 4.8f; p.vibratoDelaySec = 0.450f; p.vibratoRampSec = 0.300f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.25f;
            p.analogDriftCents = 1.5f; p.filterDriftHz = 12.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.15f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.12f; p.outputGain = 0.30f;
            t[1] = p;
        }

        // 2: analog:warm_analog_pad
        {
            PresetParams p {};
            p.id = "analog:warm_analog_pad";
            p.displayName = "Warm Analog Pad";
            p.family = "Pad";
            p.canonicalRole = "warm_pad";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.48f, 0.22f, 0.28f, 0.65f, 0.72f, 0.00f, 0.45f, 0.42f };

            p.monophonic = false;
            p.alwaysGlide = false;
            p.glideMs = 0.0f;

            p.osc1Wave = OscWave::Saw;      p.osc1Mix = 0.52f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -6.0f;
            p.osc2Wave = OscWave::Triangle; p.osc2Mix = 0.48f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 6.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.05f;

            p.ampAttackSec = 0.280f; p.ampDecaySec = 0.450f; p.ampSustain = 0.82f; p.ampReleaseSec = 0.650f;

            p.filterCutoffHz = 1650.0f; p.filterResonance = 0.18f; p.filterDrive = 1.18f;
            p.filterEnvDepthHz = 950.0f; p.filterKeyTrack = 0.40f; p.velocityToFilter = 0.30f;
            p.filterAttackSec = 0.420f; p.filterDecaySec = 0.800f; p.filterSustain = 0.55f; p.filterReleaseSec = 0.700f;

            p.vibratoRateHz = 4.6f; p.vibratoDelaySec = 0.500f; p.vibratoRampSec = 0.400f;
            p.vibratoBaseSemitones = 0.06f; p.vibratoModWheelSemitones = 0.35f;
            p.analogDriftCents = 4.5f; p.filterDriftHz = 45.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.42f; p.chorusRateHz = 0.45f; p.chorusDepth = 0.45f; p.chorusCentreDelayMs = 11.0f; p.chorusFeedback = 0.14f;
            p.stereoSpread = 0.40f; p.saturationDrive = 1.15f; p.outputGain = 0.46f;
            t[2] = p;
        }

        // 3: analog:poly_synth_brass
        {
            PresetParams p {};
            p.id = "analog:poly_synth_brass";
            p.displayName = "Poly Synth Brass";
            p.family = "Brass";
            p.canonicalRole = "brass_stabs";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.54f, 0.28f, 0.35f, 0.22f, 0.40f, 0.00f, 0.35f, 0.28f };

            p.monophonic = false;
            p.alwaysGlide = false;
            p.glideMs = 0.0f;

            p.osc1Wave = OscWave::Saw; p.osc1Mix = 0.56f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -8.0f;
            p.osc2Wave = OscWave::Saw; p.osc2Mix = 0.52f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 8.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.05f;

            p.ampAttackSec = 0.012f; p.ampDecaySec = 0.260f; p.ampSustain = 0.78f; p.ampReleaseSec = 0.240f;

            p.filterCutoffHz = 850.0f; p.filterResonance = 0.24f; p.filterDrive = 1.32f;
            p.filterEnvDepthHz = 2800.0f; p.filterKeyTrack = 0.50f; p.velocityToFilter = 0.55f;
            p.filterAttackSec = 0.028f; p.filterDecaySec = 0.240f; p.filterSustain = 0.45f; p.filterReleaseSec = 0.220f;

            p.vibratoRateHz = 5.2f; p.vibratoDelaySec = 0.350f; p.vibratoRampSec = 0.250f;
            p.vibratoBaseSemitones = 0.04f; p.vibratoModWheelSemitones = 0.35f;
            p.analogDriftCents = 3.5f; p.filterDriftHz = 30.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.28f; p.chorusRateHz = 0.62f; p.chorusDepth = 0.28f; p.chorusCentreDelayMs = 9.0f; p.chorusFeedback = 0.10f;
            p.stereoSpread = 0.34f; p.saturationDrive = 1.26f; p.outputGain = 0.44f;
            t[3] = p;
        }

        // 4: analog:talkbox_lead
        {
            PresetParams p {};
            p.id = "analog:talkbox_lead";
            p.displayName = "Talkbox Lead";
            p.family = "Lead";
            p.canonicalRole = "talkbox_lead";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.58f, 0.52f, 0.44f, 0.16f, 0.34f, 0.40f, 0.55f, 0.18f };

            p.monophonic = true;
            p.alwaysGlide = true;
            p.glideMs = 55.0f;

            p.osc1Wave = OscWave::Pulse; p.osc1Mix = 0.56f; p.osc1PulseWidth = 0.36f; p.osc1DetuneCents = -3.0f;
            p.osc2Wave = OscWave::Saw;   p.osc2Mix = 0.44f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 3.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.05f;

            p.ampAttackSec = 0.010f; p.ampDecaySec = 0.160f; p.ampSustain = 0.86f; p.ampReleaseSec = 0.170f;

            p.filterCutoffHz = 1950.0f; p.filterResonance = 0.46f; p.filterDrive = 1.55f;
            p.filterEnvDepthHz = 1450.0f; p.filterKeyTrack = 0.55f; p.velocityToFilter = 0.40f;
            p.filterAttackSec = 0.018f; p.filterDecaySec = 0.260f; p.filterSustain = 0.58f; p.filterReleaseSec = 0.180f;

            p.vibratoRateHz = 5.6f; p.vibratoDelaySec = 0.160f; p.vibratoRampSec = 0.200f;
            p.vibratoBaseSemitones = 0.20f; p.vibratoModWheelSemitones = 0.65f;
            p.analogDriftCents = 2.5f; p.filterDriftHz = 25.0f;

            p.presenceFreqHz = 1150.0f; p.presenceGainDb = 4.2f; p.presenceQ = 1.6f;
            p.chorusMix = 0.18f; p.chorusRateHz = 0.60f; p.chorusDepth = 0.20f; p.chorusCentreDelayMs = 7.5f; p.chorusFeedback = 0.06f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.45f; p.outputGain = 0.50f;
            t[4] = p;
        }

        // 5: analog:classic_saw_lead
        {
            PresetParams p {};
            p.id = "analog:classic_saw_lead";
            p.displayName = "Classic Saw Lead";
            p.family = "Lead";
            p.canonicalRole = "synth_lead";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.68f, 0.28f, 0.34f, 0.12f, 0.35f, 0.32f, 0.38f, 0.26f };

            p.monophonic = true;
            p.alwaysGlide = true;
            p.glideMs = 40.0f;

            p.osc1Wave = OscWave::Saw; p.osc1Mix = 0.56f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -5.0f;
            p.osc2Wave = OscWave::Saw; p.osc2Mix = 0.50f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 5.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.05f;

            p.ampAttackSec = 0.006f; p.ampDecaySec = 0.180f; p.ampSustain = 0.85f; p.ampReleaseSec = 0.180f;

            p.filterCutoffHz = 2800.0f; p.filterResonance = 0.24f; p.filterDrive = 1.30f;
            p.filterEnvDepthHz = 2400.0f; p.filterKeyTrack = 0.60f; p.velocityToFilter = 0.45f;
            p.filterAttackSec = 0.008f; p.filterDecaySec = 0.240f; p.filterSustain = 0.55f; p.filterReleaseSec = 0.180f;

            p.vibratoRateHz = 5.4f; p.vibratoDelaySec = 0.200f; p.vibratoRampSec = 0.220f;
            p.vibratoBaseSemitones = 0.14f; p.vibratoModWheelSemitones = 0.55f;
            p.analogDriftCents = 2.5f; p.filterDriftHz = 22.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.30f; p.chorusRateHz = 0.70f; p.chorusDepth = 0.30f; p.chorusCentreDelayMs = 8.5f; p.chorusFeedback = 0.12f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.28f; p.outputGain = 0.58f;
            t[5] = p;
        }

        // 6: analog:funk_clav_synth
        {
            PresetParams p {};
            p.id = "analog:funk_clav_synth";
            p.displayName = "Funk Clav Synth";
            p.family = "Keys";
            p.canonicalRole = "clav";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.60f, 0.38f, 0.34f, 0.05f, 0.20f, 0.00f, 0.15f, 0.00f };

            p.monophonic = false;
            p.alwaysGlide = false;
            p.glideMs = 0.0f;

            p.osc1Wave = OscWave::Pulse;    p.osc1Mix = 0.68f; p.osc1PulseWidth = 0.22f; p.osc1DetuneCents = 0.0f;
            p.osc2Wave = OscWave::Triangle; p.osc2Mix = 0.32f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 2.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.04f;

            p.ampAttackSec = 0.002f; p.ampDecaySec = 0.220f; p.ampSustain = 0.28f; p.ampReleaseSec = 0.095f;

            p.filterCutoffHz = 520.0f; p.filterResonance = 0.34f; p.filterDrive = 1.38f;
            p.filterEnvDepthHz = 4200.0f; p.filterKeyTrack = 0.50f; p.velocityToFilter = 0.65f;
            p.filterAttackSec = 0.002f; p.filterDecaySec = 0.160f; p.filterSustain = 0.12f; p.filterReleaseSec = 0.090f;

            p.vibratoRateHz = 5.0f; p.vibratoDelaySec = 0.400f; p.vibratoRampSec = 0.250f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.28f;
            p.analogDriftCents = 1.5f; p.filterDriftHz = 15.0f;

            p.presenceFreqHz = 1800.0f; p.presenceGainDb = 2.2f; p.presenceQ = 1.2f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.15f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.10f; p.saturationDrive = 1.25f; p.outputGain = 0.36f;
            t[6] = p;
        }

        // 7: analog:lofi_warm_keys
        {
            PresetParams p {};
            p.id = "analog:lofi_warm_keys";
            p.displayName = "Lo-Fi Warm Keys";
            p.family = "Keys";
            p.canonicalRole = "electric_piano";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.46f, 0.16f, 0.26f, 0.10f, 0.52f, 0.00f, 0.42f, 0.30f };

            p.monophonic = false;
            p.alwaysGlide = false;
            p.glideMs = 0.0f;

            p.osc1Wave = OscWave::Sine;     p.osc1Mix = 0.64f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -2.0f;
            p.osc2Wave = OscWave::Triangle; p.osc2Mix = 0.36f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 2.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.18f; p.bellDecaySec = 0.075f;

            p.ampAttackSec = 0.005f; p.ampDecaySec = 0.680f; p.ampSustain = 0.42f; p.ampReleaseSec = 0.380f;

            p.filterCutoffHz = 2100.0f; p.filterResonance = 0.12f; p.filterDrive = 1.15f;
            p.filterEnvDepthHz = 1100.0f; p.filterKeyTrack = 0.45f; p.velocityToFilter = 0.50f;
            p.filterAttackSec = 0.004f; p.filterDecaySec = 0.380f; p.filterSustain = 0.32f; p.filterReleaseSec = 0.320f;

            p.vibratoRateHz = 4.2f; p.vibratoDelaySec = 0.450f; p.vibratoRampSec = 0.350f;
            p.vibratoBaseSemitones = 0.05f; p.vibratoModWheelSemitones = 0.32f;
            p.analogDriftCents = 4.0f; p.filterDriftHz = 28.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.32f; p.chorusRateHz = 0.48f; p.chorusDepth = 0.34f; p.chorusCentreDelayMs = 10.5f; p.chorusFeedback = 0.10f;
            p.stereoSpread = 0.28f; p.saturationDrive = 1.14f; p.outputGain = 0.40f;
            t[7] = p;
        }

        // ------------------------------------------------------------------
        // 8..23: 16 New Studio Presets (studio:*) Across All 5 Engines
        // ------------------------------------------------------------------

        // 8: studio:808_sub_glide (VirtualAnalog)
        {
            PresetParams p {};
            p.id = "studio:808_sub_glide";
            p.displayName = "808 Glide Sub Bass";
            p.family = "Bass";
            p.canonicalRole = "808_bass";
            p.engineType = SynthEngineType::VirtualAnalog;
            p.defaultMacros = { 0.34f, 0.18f, 0.42f, 0.05f, 0.46f, 0.38f, 0.15f, 0.00f };

            p.monophonic = true;
            p.alwaysGlide = true;
            p.glideMs = 48.0f;

            p.osc1Wave = OscWave::Sine;     p.osc1Mix = 0.86f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = 0.0f;
            p.osc2Wave = OscWave::Triangle; p.osc2Mix = 0.22f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 0.0f; p.osc2SemitoneOffset = 0.0f;
            p.subSineMix = 0.0f; p.bellTransientMix = 0.0f; p.bellDecaySec = 0.03f;

            p.ampAttackSec = 0.002f; p.ampDecaySec = 0.850f; p.ampSustain = 0.52f; p.ampReleaseSec = 0.220f;

            p.filterCutoffHz = 360.0f; p.filterResonance = 0.12f; p.filterDrive = 1.50f;
            p.filterEnvDepthHz = 700.0f; p.filterKeyTrack = 0.30f; p.velocityToFilter = 0.55f;
            p.filterAttackSec = 0.002f; p.filterDecaySec = 0.140f; p.filterSustain = 0.15f; p.filterReleaseSec = 0.180f;

            p.vibratoRateHz = 4.5f; p.vibratoDelaySec = 0.500f; p.vibratoRampSec = 0.300f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.18f;
            p.analogDriftCents = 0.8f; p.filterDriftHz = 6.0f;

            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.15f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.48f; p.outputGain = 0.64f;

            p.pitchDropSemitones = 13.0f;
            p.pitchDropTauSec = 0.011f;
            t[8] = p;
        }

        // 9: studio:rhodes_mk1 (FmElectricPiano)
        {
            PresetParams p {};
            p.id = "studio:rhodes_mk1";
            p.displayName = "Suitcase Rhodes MkI";
            p.family = "Keys";
            p.canonicalRole = "rhodes";
            p.engineType = SynthEngineType::FmElectricPiano;
            p.defaultMacros = { 0.52f, 0.30f, 0.22f, 0.06f, 0.45f, 0.00f, 0.36f, 0.24f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.002f; p.ampDecaySec = 1.850f; p.ampSustain = 0.16f; p.ampReleaseSec = 0.320f;
            p.filterCutoffHz = 6500.0f; p.filterResonance = 0.15f; p.filterDrive = 1.15f;
            p.vibratoRateHz = 4.2f; p.vibratoDelaySec = 0.30f; p.vibratoRampSec = 0.30f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.22f;
            p.analogDriftCents = 1.2f; p.filterDriftHz = 0.0f;
            p.presenceFreqHz = 1200.0f; p.presenceGainDb = 1.6f; p.presenceQ = 1.1f;
            p.chorusMix = 0.20f; p.chorusRateHz = 0.52f; p.chorusDepth = 0.26f; p.chorusCentreDelayMs = 9.5f; p.chorusFeedback = 0.06f;
            p.stereoSpread = 0.26f; p.saturationDrive = 1.06f; p.outputGain = 0.21f;

            p.fmMod1Ratio     = 1.0f;
            p.fmMod1BaseIndex = 0.12f;
            p.fmMod1VelIndex  = 1.95f;
            p.fmMod1DecaySec  = 0.90f;
            p.fmMod1Feedback  = 0.10f;
            p.fmMod2Ratio     = 7.47f;
            p.fmMod2BaseIndex = 0.05f;
            p.fmMod2VelIndex  = 2.65f;
            p.fmMod2DecaySec  = 0.038f;
            p.fmPair2Mix      = 0.52f;
            p.fmTineBellMix   = 0.78f;
            p.fmTremoloRateHz = 4.2f;
            p.fmTremoloDepth  = 0.22f;
            p.fmAutoPan       = true;
            p.fmKeyOffThump   = false;
            p.fmAsymBark      = 0.22f;
            t[9] = p;
        }

        // 10: studio:wurlitzer_200a (FmElectricPiano)
        {
            PresetParams p {};
            p.id = "studio:wurlitzer_200a";
            p.displayName = "Wurlitzer 200A EP";
            p.family = "Keys";
            p.canonicalRole = "wurlitzer";
            p.engineType = SynthEngineType::FmElectricPiano;
            p.defaultMacros = { 0.56f, 0.38f, 0.36f, 0.05f, 0.36f, 0.00f, 0.42f, 0.18f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.002f; p.ampDecaySec = 1.350f; p.ampSustain = 0.18f; p.ampReleaseSec = 0.240f;
            p.filterCutoffHz = 6200.0f; p.filterResonance = 0.20f; p.filterDrive = 1.25f;
            p.vibratoRateHz = 5.8f; p.vibratoDelaySec = 0.25f; p.vibratoRampSec = 0.25f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.25f;
            p.analogDriftCents = 1.4f; p.filterDriftHz = 0.0f;
            p.presenceFreqHz = 1150.0f; p.presenceGainDb = 2.8f; p.presenceQ = 1.4f;
            p.chorusMix = 0.12f; p.chorusRateHz = 0.55f; p.chorusDepth = 0.20f; p.chorusCentreDelayMs = 8.0f; p.chorusFeedback = 0.04f;
            p.stereoSpread = 0.20f; p.saturationDrive = 1.12f; p.outputGain = 0.21f;

            p.fmMod1Ratio     = 2.0f;
            p.fmMod1BaseIndex = 0.04f;
            p.fmMod1VelIndex  = 2.85f;
            p.fmMod1DecaySec  = 0.26f;
            p.fmMod1Feedback  = 0.34f;
            p.fmMod2Ratio     = 7.47f;
            p.fmMod2BaseIndex = 0.04f;
            p.fmMod2VelIndex  = 3.05f;
            p.fmMod2DecaySec  = 0.036f;
            p.fmPair2Mix      = 0.52f;
            p.fmTineBellMix   = 0.48f;
            p.fmTremoloRateHz = 5.8f;
            p.fmTremoloDepth  = 0.24f;
            p.fmAutoPan       = false;
            p.fmKeyOffThump   = false;
            p.fmAsymBark      = 0.28f;
            t[10] = p;
        }

        // 11: studio:clavinet_d6 (FmElectricPiano)
        {
            PresetParams p {};
            p.id = "studio:clavinet_d6";
            p.displayName = "Funk Clavinet D6";
            p.family = "Keys";
            p.canonicalRole = "clavinet";
            p.engineType = SynthEngineType::FmElectricPiano;
            p.defaultMacros = { 0.64f, 0.42f, 0.38f, 0.04f, 0.18f, 0.00f, 0.18f, 0.00f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.0015f; p.ampDecaySec = 0.480f; p.ampSustain = 0.12f; p.ampReleaseSec = 0.095f;
            p.filterCutoffHz = 7800.0f; p.filterResonance = 0.28f; p.filterDrive = 1.32f;
            p.vibratoRateHz = 5.0f; p.vibratoDelaySec = 0.35f; p.vibratoRampSec = 0.25f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.24f;
            p.analogDriftCents = 1.0f; p.filterDriftHz = 0.0f;
            p.presenceFreqHz = 2100.0f; p.presenceGainDb = 3.2f; p.presenceQ = 1.5f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.15f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.12f; p.saturationDrive = 1.30f; p.outputGain = 0.40f;

            p.fmMod1Ratio     = 1.0f;
            p.fmMod1BaseIndex = 0.18f;
            p.fmMod1VelIndex  = 2.65f;
            p.fmMod1DecaySec  = 0.24f;
            p.fmMod1Feedback  = 0.46f;
            p.fmMod2Ratio     = 3.0f;
            p.fmMod2BaseIndex = 0.08f;
            p.fmMod2VelIndex  = 2.80f;
            p.fmMod2DecaySec  = 0.034f;
            p.fmPair2Mix      = 0.54f;
            p.fmTineBellMix   = 0.32f;
            p.fmTremoloRateHz = 0.0f;
            p.fmTremoloDepth  = 0.0f;
            p.fmAutoPan       = false;
            p.fmKeyOffThump   = true;
            p.fmAsymBark      = 0.26f;
            t[11] = p;
        }

        // 12: studio:fm_solid_bass (FmElectricPiano)
        {
            PresetParams p {};
            p.id = "studio:fm_solid_bass";
            p.displayName = "FM Solid Bass";
            p.family = "Bass";
            p.canonicalRole = "synth_bass";
            p.engineType = SynthEngineType::FmElectricPiano;
            p.defaultMacros = { 0.46f, 0.34f, 0.38f, 0.05f, 0.22f, 0.18f, 0.12f, 0.00f };

            p.monophonic = true; p.alwaysGlide = false; p.glideMs = 18.0f;
            p.ampAttackSec = 0.002f; p.ampDecaySec = 0.420f; p.ampSustain = 0.46f; p.ampReleaseSec = 0.120f;
            p.filterCutoffHz = 4200.0f; p.filterResonance = 0.20f; p.filterDrive = 1.35f;
            p.vibratoRateHz = 4.8f; p.vibratoDelaySec = 0.40f; p.vibratoRampSec = 0.25f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.20f;
            p.analogDriftCents = 0.8f; p.filterDriftHz = 0.0f;
            p.presenceFreqHz = 0.0f; p.presenceGainDb = 0.0f; p.presenceQ = 1.0f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.15f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.32f; p.outputGain = 0.58f;

            p.fmMod1Ratio     = 1.0f;
            p.fmMod1BaseIndex = 0.05f;
            p.fmMod1VelIndex  = 3.45f;
            p.fmMod1DecaySec  = 0.21f;
            p.fmMod1Feedback  = 0.52f;
            p.fmMod2Ratio     = 2.0f;
            p.fmMod2BaseIndex = 0.04f;
            p.fmMod2VelIndex  = 2.40f;
            p.fmMod2DecaySec  = 0.042f;
            p.fmPair2Mix      = 0.44f;
            p.fmTineBellMix   = 0.12f;
            p.fmTremoloRateHz = 0.0f;
            p.fmTremoloDepth  = 0.0f;
            p.fmAutoPan       = false;
            p.fmKeyOffThump   = false;
            p.fmAsymBark      = 0.20f;
            t[12] = p;
        }

        // 13: studio:crystal_dx_bell (FmElectricPiano)
        {
            PresetParams p {};
            p.id = "studio:crystal_dx_bell";
            p.displayName = "Crystal FM Bells";
            p.family = "Keys";
            p.canonicalRole = "keys";
            p.engineType = SynthEngineType::FmElectricPiano;
            p.defaultMacros = { 0.68f, 0.35f, 0.22f, 0.06f, 0.68f, 0.00f, 0.32f, 0.42f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.002f; p.ampDecaySec = 1.900f; p.ampSustain = 0.06f; p.ampReleaseSec = 0.720f;
            p.filterCutoffHz = 11000.0f; p.filterResonance = 0.14f; p.filterDrive = 1.08f;
            p.vibratoRateHz = 5.0f; p.vibratoDelaySec = 0.45f; p.vibratoRampSec = 0.35f;
            p.vibratoBaseSemitones = 0.04f; p.vibratoModWheelSemitones = 0.28f;
            p.analogDriftCents = 1.2f; p.filterDriftHz = 0.0f;
            p.presenceFreqHz = 3200.0f; p.presenceGainDb = 1.8f; p.presenceQ = 1.2f;
            p.chorusMix = 0.26f; p.chorusRateHz = 0.46f; p.chorusDepth = 0.32f; p.chorusCentreDelayMs = 10.5f; p.chorusFeedback = 0.10f;
            p.stereoSpread = 0.42f; p.saturationDrive = 1.10f; p.outputGain = 0.42f;

            p.fmMod1Ratio     = 3.5f;
            p.fmMod1BaseIndex = 0.25f;
            p.fmMod1VelIndex  = 2.10f;
            p.fmMod1DecaySec  = 0.52f;
            p.fmMod1Feedback  = 0.08f;
            p.fmMod2Ratio     = 7.47f;
            p.fmMod2BaseIndex = 0.12f;
            p.fmMod2VelIndex  = 2.50f;
            p.fmMod2DecaySec  = 0.052f;
            p.fmPair2Mix      = 0.48f;
            p.fmTineBellMix   = 0.62f;
            p.fmTremoloRateHz = 3.8f;
            p.fmTremoloDepth  = 0.10f;
            p.fmAutoPan       = true;
            p.fmKeyOffThump   = false;
            p.fmAsymBark      = 0.0f;
            t[13] = p;
        }

        // 14: studio:acoustic_guitar (WaveguidePluck)
        {
            PresetParams p {};
            p.id = "studio:acoustic_guitar";
            p.displayName = "Acoustic & Pluck Guitar";
            p.family = "Guitar";
            p.canonicalRole = "guitar";
            p.engineType = SynthEngineType::WaveguidePluck;
            p.defaultMacros = { 0.56f, 0.38f, 0.24f, 0.05f, 0.44f, 0.00f, 0.22f, 0.24f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.001f; p.ampDecaySec = 2.60f; p.ampSustain = 1.0f; p.ampReleaseSec = 0.140f;
            p.vibratoRateHz = 5.2f; p.vibratoDelaySec = 0.40f; p.vibratoRampSec = 0.30f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.28f;
            p.chorusMix = 0.10f; p.chorusRateHz = 0.48f; p.chorusDepth = 0.18f; p.chorusCentreDelayMs = 8.5f; p.chorusFeedback = 0.04f;
            p.stereoSpread = 0.28f; p.saturationDrive = 1.12f; p.outputGain = 0.54f;

            p.wgBaseDampingS = 0.28f;
            p.wgT60Sec       = 2.60f;
            p.wgMuteT60Sec   = 0.12f;
            p.wgPickPosition = 0.16f;
            p.wgBody1FreqHz  = 98.0f;
            p.wgBody1GainDb  = 4.5f;
            p.wgBody1Q       = 2.6f;
            p.wgBody2FreqHz  = 245.0f;
            p.wgBody2GainDb  = 3.2f;
            p.wgBody2Q       = 3.0f;
            p.wgBridgeBuzz   = 0.0f;
            t[14] = p;
        }

        // 15: studio:upright_acoustic_bass (WaveguidePluck)
        {
            PresetParams p {};
            p.id = "studio:upright_acoustic_bass";
            p.displayName = "Upright Acoustic Bass";
            p.family = "Bass";
            p.canonicalRole = "acoustic_bass";
            p.engineType = SynthEngineType::WaveguidePluck;
            p.defaultMacros = { 0.40f, 0.42f, 0.28f, 0.08f, 0.38f, 0.12f, 0.18f, 0.08f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.003f; p.ampDecaySec = 2.20f; p.ampSustain = 1.0f; p.ampReleaseSec = 0.120f;
            p.vibratoRateHz = 4.6f; p.vibratoDelaySec = 0.45f; p.vibratoRampSec = 0.30f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.20f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.45f; p.chorusDepth = 0.12f; p.chorusCentreDelayMs = 7.5f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.0f; p.saturationDrive = 1.22f; p.outputGain = 0.62f;

            p.wgBaseDampingS = 0.36f;
            p.wgT60Sec       = 2.20f;
            p.wgMuteT60Sec   = 0.11f;
            p.wgPickPosition = 0.25f;
            p.wgBody1FreqHz  = 72.0f;
            p.wgBody1GainDb  = 5.0f;
            p.wgBody1Q       = 2.4f;
            p.wgBody2FreqHz  = 195.0f;
            p.wgBody2GainDb  = 3.0f;
            p.wgBody2Q       = 2.8f;
            p.wgBridgeBuzz   = 0.03f;
            t[15] = p;
        }

        // 16: studio:ethiopian_krar (WaveguidePluck)
        {
            PresetParams p {};
            p.id = "studio:ethiopian_krar";
            p.displayName = "Ethiopian Krar (Lyre)";
            p.family = "Guitar";
            p.canonicalRole = "guitar";
            p.engineType = SynthEngineType::WaveguidePluck;
            p.defaultMacros = { 0.62f, 0.45f, 0.30f, 0.04f, 0.38f, 0.00f, 0.46f, 0.22f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.001f; p.ampDecaySec = 2.00f; p.ampSustain = 1.0f; p.ampReleaseSec = 0.130f;
            p.vibratoRateHz = 5.4f; p.vibratoDelaySec = 0.35f; p.vibratoRampSec = 0.25f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.30f;
            p.chorusMix = 0.08f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.16f; p.chorusCentreDelayMs = 8.0f; p.chorusFeedback = 0.04f;
            p.stereoSpread = 0.24f; p.saturationDrive = 1.18f; p.outputGain = 0.54f;

            p.wgBaseDampingS = 0.24f;
            p.wgT60Sec       = 2.10f;
            p.wgMuteT60Sec   = 0.11f;
            p.wgPickPosition = 0.14f;
            p.wgBody1FreqHz  = 185.0f;
            p.wgBody1GainDb  = 4.2f;
            p.wgBody1Q       = 3.0f;
            p.wgBody2FreqHz  = 340.0f;
            p.wgBody2GainDb  = 3.2f;
            p.wgBody2Q       = 3.2f;
            p.wgBridgeBuzz   = 0.14f;
            t[16] = p;
        }

        // 17: studio:concert_harp (WaveguidePluck)
        {
            PresetParams p {};
            p.id = "studio:concert_harp";
            p.displayName = "Concert Harp";
            p.family = "Strings";
            p.canonicalRole = "strings";
            p.engineType = SynthEngineType::WaveguidePluck;
            p.defaultMacros = { 0.60f, 0.34f, 0.18f, 0.05f, 0.62f, 0.00f, 0.20f, 0.30f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.ampAttackSec = 0.001f; p.ampDecaySec = 3.40f; p.ampSustain = 1.0f; p.ampReleaseSec = 0.350f;
            p.vibratoRateHz = 4.8f; p.vibratoDelaySec = 0.50f; p.vibratoRampSec = 0.30f;
            p.vibratoBaseSemitones = 0.0f; p.vibratoModWheelSemitones = 0.20f;
            p.chorusMix = 0.22f; p.chorusRateHz = 0.42f; p.chorusDepth = 0.26f; p.chorusCentreDelayMs = 10.0f; p.chorusFeedback = 0.08f;
            p.stereoSpread = 0.38f; p.saturationDrive = 1.08f; p.outputGain = 0.50f;

            p.wgBaseDampingS = 0.22f;
            p.wgT60Sec       = 3.40f;
            p.wgMuteT60Sec   = 0.20f;
            p.wgPickPosition = 0.33f;
            p.wgBody1FreqHz  = 130.0f;
            p.wgBody1GainDb  = 3.5f;
            p.wgBody1Q       = 2.2f;
            p.wgBody2FreqHz  = 310.0f;
            p.wgBody2GainDb  = 2.8f;
            p.wgBody2Q       = 2.6f;
            p.wgBridgeBuzz   = 0.0f;
            t[17] = p;
        }

        // 18: studio:gm_808_drum_kit (PhysicalDrumKit)
        {
            PresetParams p {};
            p.id = "studio:gm_808_drum_kit";
            p.displayName = "Apollo 808/909 Drum Kit";
            p.family = "Drums";
            p.canonicalRole = "drum_kit";
            p.engineType = SynthEngineType::PhysicalDrumKit;
            p.defaultMacros = { 0.50f, 0.32f, 0.34f, 0.05f, 0.38f, 0.36f, 0.25f, 0.08f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.10f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.16f; p.saturationDrive = 1.12f; p.outputGain = 0.36f;
            p.drumAcousticStyle = false;
            t[18] = p;
        }

        // 19: studio:gm_acoustic_drum_kit (PhysicalDrumKit)
        {
            PresetParams p {};
            p.id = "studio:gm_acoustic_drum_kit";
            p.displayName = "Apollo Studio Acoustic Kit";
            p.family = "Drums";
            p.canonicalRole = "drum_kit";
            p.engineType = SynthEngineType::PhysicalDrumKit;
            p.defaultMacros = { 0.54f, 0.36f, 0.30f, 0.06f, 0.34f, 0.32f, 0.38f, 0.20f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.chorusMix = 0.0f; p.chorusRateHz = 0.50f; p.chorusDepth = 0.10f; p.chorusCentreDelayMs = 7.0f; p.chorusFeedback = 0.0f;
            p.stereoSpread = 0.26f; p.saturationDrive = 1.10f; p.outputGain = 0.36f;
            p.drumAcousticStyle = true;
            t[19] = p;
        }

        // 20: studio:warm_string_ensemble (FormantEnsemble)
        {
            PresetParams p {};
            p.id = "studio:warm_string_ensemble";
            p.displayName = "Warm String Ensemble";
            p.family = "Strings";
            p.canonicalRole = "strings";
            p.engineType = SynthEngineType::FormantEnsemble;
            p.defaultMacros = { 0.52f, 0.44f, 0.18f, 0.56f, 0.62f, 0.00f, 0.42f, 0.34f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.osc1Wave = OscWave::Saw; p.osc1Mix = 0.58f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -6.5f;
            p.osc2Wave = OscWave::Saw; p.osc2Mix = 0.52f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 6.5f; p.osc2SemitoneOffset = 0.0f;

            p.ampAttackSec = 0.220f; p.ampDecaySec = 0.350f; p.ampSustain = 0.86f; p.ampReleaseSec = 0.520f;
            p.filterAttackSec = 0.260f; p.filterDecaySec = 0.600f; p.filterSustain = 0.68f; p.filterReleaseSec = 0.500f;

            p.vibratoRateHz = 5.2f; p.vibratoDelaySec = 0.300f; p.vibratoRampSec = 0.320f;
            p.vibratoBaseSemitones = 0.10f; p.vibratoModWheelSemitones = 0.38f;
            p.analogDriftCents = 3.5f; p.filterDriftHz = 25.0f;

            p.chorusMix = 0.38f; p.chorusRateHz = 0.44f; p.chorusDepth = 0.42f; p.chorusCentreDelayMs = 10.5f; p.chorusFeedback = 0.12f;
            p.stereoSpread = 0.44f; p.saturationDrive = 1.12f; p.outputGain = 0.82f;

            p.formantF1Hz = 280.0f; p.formantF2Hz = 880.0f; p.formantF3Hz = 2450.0f;
            p.formantQ1   = 4.8f;   p.formantQ2   = 5.4f;   p.formantQ3   = 5.8f;
            p.formantG1   = 1.00f;  p.formantG2   = 0.90f;  p.formantG3   = 0.72f;
            p.formantBodyMix      = 0.08f;
            p.formantBreathMix    = 0.08f;
            p.formantBreathFreqHz = 2200.0f;
            p.formantEnvSweep     = 0.16f;
            t[20] = p;
        }

        // 21: studio:section_brass_horns (FormantEnsemble)
        {
            PresetParams p {};
            p.id = "studio:section_brass_horns";
            p.displayName = "Section Brass Horns";
            p.family = "Brass";
            p.canonicalRole = "brass_stabs";
            p.engineType = SynthEngineType::FormantEnsemble;
            p.defaultMacros = { 0.58f, 0.46f, 0.34f, 0.36f, 0.38f, 0.00f, 0.34f, 0.30f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.osc1Wave = OscWave::Saw;   p.osc1Mix = 0.62f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -7.0f;
            p.osc2Wave = OscWave::Pulse; p.osc2Mix = 0.46f; p.osc2PulseWidth = 0.38f; p.osc2DetuneCents = 7.0f; p.osc2SemitoneOffset = 0.0f;

            p.ampAttackSec = 0.125f; p.ampDecaySec = 0.280f; p.ampSustain = 0.82f; p.ampReleaseSec = 0.260f;
            p.filterAttackSec = 0.140f; p.filterDecaySec = 0.320f; p.filterSustain = 0.62f; p.filterReleaseSec = 0.240f;

            p.vibratoRateHz = 5.0f; p.vibratoDelaySec = 0.340f; p.vibratoRampSec = 0.260f;
            p.vibratoBaseSemitones = 0.06f; p.vibratoModWheelSemitones = 0.35f;
            p.analogDriftCents = 3.0f; p.filterDriftHz = 20.0f;

            p.chorusMix = 0.28f; p.chorusRateHz = 0.54f; p.chorusDepth = 0.30f; p.chorusCentreDelayMs = 9.0f; p.chorusFeedback = 0.08f;
            p.stereoSpread = 0.38f; p.saturationDrive = 1.24f; p.outputGain = 0.78f;

            p.formantF1Hz = 350.0f; p.formantF2Hz = 1180.0f; p.formantF3Hz = 2750.0f;
            p.formantQ1   = 4.5f;   p.formantQ2   = 5.2f;    p.formantQ3   = 5.6f;
            p.formantG1   = 1.00f;  p.formantG2   = 0.96f;   p.formantG3   = 0.80f;
            p.formantBodyMix      = 0.07f;
            p.formantBreathMix    = 0.06f;
            p.formantBreathFreqHz = 1900.0f;
            p.formantEnvSweep     = 0.22f;
            t[21] = p;
        }

        // 22: studio:vocal_choir_pad (FormantEnsemble)
        {
            PresetParams p {};
            p.id = "studio:vocal_choir_pad";
            p.displayName = "Vocal & Choir Pad";
            p.family = "Pad";
            p.canonicalRole = "warm_pad";
            p.engineType = SynthEngineType::FormantEnsemble;
            p.defaultMacros = { 0.50f, 0.56f, 0.20f, 0.66f, 0.68f, 0.00f, 0.52f, 0.48f };

            p.monophonic = false; p.alwaysGlide = false; p.glideMs = 0.0f;
            p.osc1Wave = OscWave::Saw;   p.osc1Mix = 0.56f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -5.5f;
            p.osc2Wave = OscWave::Pulse; p.osc2Mix = 0.48f; p.osc2PulseWidth = 0.42f; p.osc2DetuneCents = 5.5f; p.osc2SemitoneOffset = 0.0f;

            p.ampAttackSec = 0.240f; p.ampDecaySec = 0.450f; p.ampSustain = 0.86f; p.ampReleaseSec = 0.620f;
            p.filterAttackSec = 0.300f; p.filterDecaySec = 0.700f; p.filterSustain = 0.65f; p.filterReleaseSec = 0.600f;

            p.vibratoRateHz = 5.1f; p.vibratoDelaySec = 0.320f; p.vibratoRampSec = 0.340f;
            p.vibratoBaseSemitones = 0.09f; p.vibratoModWheelSemitones = 0.40f;
            p.analogDriftCents = 4.0f; p.filterDriftHz = 28.0f;

            p.chorusMix = 0.44f; p.chorusRateHz = 0.40f; p.chorusDepth = 0.46f; p.chorusCentreDelayMs = 11.5f; p.chorusFeedback = 0.14f;
            p.stereoSpread = 0.48f; p.saturationDrive = 1.12f; p.outputGain = 0.58f;

            p.formantF1Hz = 620.0f; p.formantF2Hz = 1350.0f; p.formantF3Hz = 2850.0f;
            p.formantQ1   = 6.4f;   p.formantQ2   = 7.0f;    p.formantQ3   = 7.4f;
            p.formantG1   = 1.00f;  p.formantG2   = 0.88f;   p.formantG3   = 0.66f;
            p.formantBodyMix      = 0.04f;
            p.formantBreathMix    = 0.14f;
            p.formantBreathFreqHz = 2400.0f;
            p.formantEnvSweep     = 0.14f;
            t[22] = p;
        }

        // 23: studio:airy_flute_washint (FormantEnsemble)
        {
            PresetParams p {};
            p.id = "studio:airy_flute_washint";
            p.displayName = "Airy Flute / Washint";
            p.family = "Lead";
            p.canonicalRole = "synth_lead";
            p.engineType = SynthEngineType::FormantEnsemble;
            p.defaultMacros = { 0.56f, 0.42f, 0.20f, 0.40f, 0.42f, 0.24f, 0.62f, 0.34f };

            p.monophonic = true; p.alwaysGlide = false; p.glideMs = 28.0f;
            p.osc1Wave = OscWave::Triangle; p.osc1Mix = 0.62f; p.osc1PulseWidth = 0.50f; p.osc1DetuneCents = -2.0f;
            p.osc2Wave = OscWave::Saw;      p.osc2Mix = 0.40f; p.osc2PulseWidth = 0.50f; p.osc2DetuneCents = 2.0f; p.osc2SemitoneOffset = 0.0f;

            p.ampAttackSec = 0.105f; p.ampDecaySec = 0.220f; p.ampSustain = 0.85f; p.ampReleaseSec = 0.240f;
            p.filterAttackSec = 0.120f; p.filterDecaySec = 0.300f; p.filterSustain = 0.72f; p.filterReleaseSec = 0.220f;

            p.vibratoRateHz = 4.9f; p.vibratoDelaySec = 0.260f; p.vibratoRampSec = 0.280f;
            p.vibratoBaseSemitones = 0.14f; p.vibratoModWheelSemitones = 0.48f;
            p.analogDriftCents = 2.4f; p.filterDriftHz = 16.0f;

            p.chorusMix = 0.24f; p.chorusRateHz = 0.48f; p.chorusDepth = 0.26f; p.chorusCentreDelayMs = 9.2f; p.chorusFeedback = 0.08f;
            p.stereoSpread = 0.22f; p.saturationDrive = 1.10f; p.outputGain = 1.25f;

            p.formantF1Hz = 440.0f; p.formantF2Hz = 1420.0f; p.formantF3Hz = 2900.0f;
            p.formantQ1   = 4.8f;   p.formantQ2   = 5.4f;    p.formantQ3   = 6.0f;
            p.formantG1   = 1.00f;  p.formantG2   = 0.82f;   p.formantG3   = 0.58f;
            p.formantBodyMix      = 0.08f;
            p.formantBreathMix    = 0.24f;
            p.formantBreathFreqHz = 1850.0f;
            p.formantEnvSweep     = 0.12f;
            t[23] = p;
        }

        return t;
    }();

    return table;
}

int ApolloAnalogSynth::findPresetIndexById(const juce::String& presetId)
{
    const auto normalized = presetId.trim().toLowerCase();
    if (normalized.isEmpty())
        return -1;

    const auto& table = getPresetTable();
    for (int i = 0; i < kNumTotalPresets; ++i)
    {
        if (normalized == table[static_cast<size_t>(i)].id)
            return i;
    }
    return -1;
}

//==============================================================================
// Static Preset Discovery & Role Matching
//==============================================================================

bool ApolloAnalogSynth::isApolloAnalogId(const juce::String& instrumentId)
{
    const auto normalized = instrumentId.trim().toLowerCase();
    return normalized.startsWith("analog:") && normalized.length() > 7;
}

bool ApolloAnalogSynth::isApolloStudioSynthId(const juce::String& instrumentId)
{
    const auto normalized = instrumentId.trim().toLowerCase();
    return (normalized.startsWith("analog:") && normalized.length() > 7)
        || (normalized.startsWith("studio:") && normalized.length() > 7);
}

std::vector<ApolloAnalogSynth::PresetInfo> ApolloAnalogSynth::getFactoryPresets()
{
    const auto& table = getPresetTable();
    std::vector<PresetInfo> result;
    result.reserve(static_cast<size_t>(kNumFactoryPresets));

    for (int i = 0; i < kNumFactoryPresets; ++i)
    {
        const auto& p = table[static_cast<size_t>(i)];
        result.push_back(PresetInfo{
            juce::String(p.id),
            juce::String(p.displayName),
            juce::String(p.family),
            juce::String(p.canonicalRole),
            p.engineType
        });
    }
    return result;
}

std::vector<ApolloAnalogSynth::PresetInfo> ApolloAnalogSynth::getStudioPresets()
{
    const auto& table = getPresetTable();
    std::vector<PresetInfo> result;
    result.reserve(static_cast<size_t>(kNumStudioPresets));

    for (int i = kNumFactoryPresets; i < kNumTotalPresets; ++i)
    {
        const auto& p = table[static_cast<size_t>(i)];
        result.push_back(PresetInfo{
            juce::String(p.id),
            juce::String(p.displayName),
            juce::String(p.family),
            juce::String(p.canonicalRole),
            p.engineType
        });
    }
    return result;
}

std::vector<ApolloAnalogSynth::PresetInfo> ApolloAnalogSynth::getAllBuiltInPresets()
{
    const auto& table = getPresetTable();
    std::vector<PresetInfo> result;
    result.reserve(static_cast<size_t>(kNumTotalPresets));

    for (int i = 0; i < kNumTotalPresets; ++i)
    {
        const auto& p = table[static_cast<size_t>(i)];
        result.push_back(PresetInfo{
            juce::String(p.id),
            juce::String(p.displayName),
            juce::String(p.family),
            juce::String(p.canonicalRole),
            p.engineType
        });
    }
    return result;
}

SynthEngineType ApolloAnalogSynth::getEngineTypeForPreset(const juce::String& presetId)
{
    const int idx = findPresetIndexById(presetId);
    if (idx >= 0)
        return getPresetTable()[static_cast<size_t>(idx)].engineType;
    return SynthEngineType::VirtualAnalog;
}

SynthMacroParams ApolloAnalogSynth::getPresetDefaultMacros(const juce::String& presetId)
{
    const int idx = findPresetIndexById(presetId);
    if (idx >= 0)
        return getPresetTable()[static_cast<size_t>(idx)].defaultMacros;
    return SynthMacroParams{};
}

juce::String ApolloAnalogSynth::getEngineDisplayName(SynthEngineType engine)
{
    switch (engine)
    {
        case SynthEngineType::VirtualAnalog:   return "Analog";
        case SynthEngineType::FmElectricPiano: return "FM-Tine";
        case SynthEngineType::WaveguidePluck:  return "Pluck";
        case SynthEngineType::PhysicalDrumKit: return "Drums";
        case SynthEngineType::FormantEnsemble: return "Ensemble";
    }
    return "Analog";
}

const char* ApolloAnalogSynth::getDeepParamKey(SynthDeepParamId id) noexcept
{
    static constexpr std::array<const char*, kNumDeepParams> kKeys = {
        "osc1Wave",
        "osc1Mix",
        "osc1PulseWidth",
        "osc2Wave",
        "osc2Mix",
        "osc2SemitoneOffset",
        "osc2DetuneCents",
        "subSineMix",
        "monophonic",
        "glideMs",
        "filterMode",
        "filterCutoffHz",
        "filterResonance",
        "filterDrive",
        "filterEnvDepthHz",
        "filterKeyTrack",
        "velToFilter",
        "ampAttackSec",
        "ampDecaySec",
        "ampSustain",
        "ampReleaseSec",
        "filterAttackSec",
        "filterDecaySec",
        "filterSustain",
        "filterReleaseSec",
        "lfoRateHz",
        "lfoDepth",
        "vibratoDelaySec",
        "analogDriftCents",
        "pitchDropSemitones",
        "stereoSpread",
        "chorusMix",
        "fmMod1Ratio",
        "fmMod1Index",
        "fmFeedback",
        "fmMod1DecaySec",
        "fmMod2Ratio",
        "fmMod2Index",
        "fmTineMix",
        "fmBarkMix",
        "fmTremRateHz",
        "fmTremDepth",
        "wgDampingS",
        "wgT60Sec",
        "wgPickPos",
        "wgBody1Hz",
        "wgBody1Db",
        "wgBuzzMix",
        "formantF1Hz",
        "formantF2Hz",
        "formantQ",
        "formantBodyMix",
        "formantBreathMix"
    };

    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kNumDeepParams)
        return "";
    return kKeys[static_cast<size_t>(idx)];
}

std::optional<SynthDeepParamId> ApolloAnalogSynth::findDeepParamByKey(const juce::String& key) noexcept
{
    const auto normalized = key.trim().toLowerCase();
    if (normalized.isEmpty())
        return std::nullopt;

    for (int i = 0; i < kNumDeepParams; ++i)
    {
        const auto id = static_cast<SynthDeepParamId>(i);
        if (normalized == juce::String(getDeepParamKey(id)).toLowerCase())
            return id;
    }

    // Aliases for schema / UI nomenclature compatibility
    if (normalized == "filtertype")             return SynthDeepParamId::FilterMode;
    if (normalized == "velocitytofilter")       return SynthDeepParamId::VelToFilter;
    if (normalized == "vibratoratehz")          return SynthDeepParamId::LfoRateHz;
    if (normalized == "vibratobasesemitones")   return SynthDeepParamId::LfoDepth;
    if (normalized == "fmmod1baseindex")        return SynthDeepParamId::FmMod1Index;
    if (normalized == "fmmod2baseindex")        return SynthDeepParamId::FmMod2Index;
    if (normalized == "fmmod1feedback")         return SynthDeepParamId::FmFeedback;
    if (normalized == "fmtinebellmix")          return SynthDeepParamId::FmTineMix;
    if (normalized == "fmasymbark")             return SynthDeepParamId::FmBarkMix;
    if (normalized == "fmtremoloratehz")        return SynthDeepParamId::FmTremRateHz;
    if (normalized == "fmtremolodepth")         return SynthDeepParamId::FmTremDepth;
    if (normalized == "wgbasedampings")         return SynthDeepParamId::WgDampingS;
    if (normalized == "wgpickposition")         return SynthDeepParamId::WgPickPos;
    if (normalized == "wgbody1freqhz")          return SynthDeepParamId::WgBody1Hz;
    if (normalized == "wgbody1gaindb")          return SynthDeepParamId::WgBody1Db;
    if (normalized == "wgbridgebuzz")           return SynthDeepParamId::WgBuzzMix;
    if (normalized == "formantq1")              return SynthDeepParamId::FormantQ;

    return std::nullopt;
}

const char* ApolloAnalogSynth::getDrumCategoryKey(DrumSynthCategory cat) noexcept
{
    switch (cat)
    {
        case DrumSynthCategory::Kick:    return "kick";
        case DrumSynthCategory::Snare:   return "snare";
        case DrumSynthCategory::Clap:    return "clap";
        case DrumSynthCategory::Hat:     return "hat";
        case DrumSynthCategory::Tom:     return "tom";
        case DrumSynthCategory::CymPerc: return "cym";
        case DrumSynthCategory::Count:   break;
    }
    return "";
}

juce::String ApolloAnalogSynth::getCanonicalPresetIdForEngine(SynthEngineType engine)
{
    switch (engine)
    {
        case SynthEngineType::VirtualAnalog:   return "analog:classic_saw_lead";
        case SynthEngineType::FmElectricPiano: return "studio:rhodes_mk1";
        case SynthEngineType::WaveguidePluck:  return "studio:acoustic_guitar";
        case SynthEngineType::PhysicalDrumKit: return "studio:gm_808_drum_kit";
        case SynthEngineType::FormantEnsemble: return "studio:warm_string_ensemble";
    }
    return "analog:classic_saw_lead";
}

float ApolloAnalogSynth::sanitizeDeepParamValue(SynthDeepParamId id, float value) noexcept
{
    const float v = std::isfinite(value) ? value : 0.0f;
    switch (id)
    {
        case SynthDeepParamId::Osc1Wave:           return static_cast<float>(juce::jlimit(0, 3, static_cast<int>(std::lround(v))));
        case SynthDeepParamId::Osc1Mix:            return juce::jlimit(0.0f, 1.5f, v);
        case SynthDeepParamId::Osc1PulseWidth:     return juce::jlimit(0.08f, 0.92f, v);
        case SynthDeepParamId::Osc2Wave:           return static_cast<float>(juce::jlimit(0, 3, static_cast<int>(std::lround(v))));
        case SynthDeepParamId::Osc2Mix:            return juce::jlimit(0.0f, 1.5f, v);
        case SynthDeepParamId::Osc2SemitoneOffset: return juce::jlimit(-24.0f, 24.0f, v);
        case SynthDeepParamId::Osc2DetuneCents:    return juce::jlimit(-50.0f, 50.0f, v);
        case SynthDeepParamId::SubSineMix:         return juce::jlimit(0.0f, 1.5f, v);
        case SynthDeepParamId::Monophonic:         return (v >= 0.5f) ? 1.0f : 0.0f;
        case SynthDeepParamId::GlideMs:            return juce::jlimit(0.0f, 1000.0f, v);
        case SynthDeepParamId::FilterMode:         return static_cast<float>(juce::jlimit(0, 3, static_cast<int>(std::lround(v))));
        case SynthDeepParamId::FilterCutoffHz:     return juce::jlimit(20.0f, 20000.0f, v);
        case SynthDeepParamId::FilterResonance:    return juce::jlimit(0.0f, 0.95f, v);
        case SynthDeepParamId::FilterDrive:        return juce::jlimit(1.0f, 4.0f, v);
        case SynthDeepParamId::FilterEnvDepthHz:   return juce::jlimit(-8000.0f, 12000.0f, v);
        case SynthDeepParamId::FilterKeyTrack:     return juce::jlimit(0.0f, 1.5f, v);
        case SynthDeepParamId::VelToFilter:        return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::AmpAttackSec:       return juce::jlimit(0.001f, 2.5f, v);
        case SynthDeepParamId::AmpDecaySec:        return juce::jlimit(0.005f, 4.0f, v);
        case SynthDeepParamId::AmpSustain:         return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::AmpReleaseSec:      return juce::jlimit(0.010f, 5.0f, v);
        case SynthDeepParamId::FilterAttackSec:    return juce::jlimit(0.001f, 2.5f, v);
        case SynthDeepParamId::FilterDecaySec:     return juce::jlimit(0.005f, 4.0f, v);
        case SynthDeepParamId::FilterSustain:      return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::FilterReleaseSec:   return juce::jlimit(0.010f, 5.0f, v);
        case SynthDeepParamId::LfoRateHz:          return juce::jlimit(0.05f, 20.0f, v);
        case SynthDeepParamId::LfoDepth:           return juce::jlimit(0.0f, 2.0f, v);
        case SynthDeepParamId::VibratoDelaySec:    return juce::jlimit(0.0f, 2.0f, v);
        case SynthDeepParamId::AnalogDriftCents:   return juce::jlimit(0.0f, 25.0f, v);
        case SynthDeepParamId::PitchDropSemitones: return juce::jlimit(0.0f, 36.0f, v);
        case SynthDeepParamId::StereoSpread:       return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::ChorusMix:          return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::FmMod1Ratio:        return juce::jlimit(0.25f, 16.0f, v);
        case SynthDeepParamId::FmMod1Index:        return juce::jlimit(0.0f, 8.0f, v);
        case SynthDeepParamId::FmFeedback:         return juce::jlimit(0.0f, 0.85f, v);
        case SynthDeepParamId::FmMod1DecaySec:     return juce::jlimit(0.01f, 4.0f, v);
        case SynthDeepParamId::FmMod2Ratio:        return juce::jlimit(0.5f, 16.0f, v);
        case SynthDeepParamId::FmMod2Index:        return juce::jlimit(0.0f, 8.0f, v);
        case SynthDeepParamId::FmTineMix:          return juce::jlimit(0.0f, 1.5f, v);
        case SynthDeepParamId::FmBarkMix:          return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::FmTremRateHz:       return juce::jlimit(0.0f, 16.0f, v);
        case SynthDeepParamId::FmTremDepth:        return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::WgDampingS:         return juce::jlimit(0.02f, 0.48f, v);
        case SynthDeepParamId::WgT60Sec:           return juce::jlimit(0.10f, 8.0f, v);
        case SynthDeepParamId::WgPickPos:          return juce::jlimit(0.05f, 0.50f, v);
        case SynthDeepParamId::WgBody1Hz:          return juce::jlimit(50.0f, 500.0f, v);
        case SynthDeepParamId::WgBody1Db:          return juce::jlimit(-12.0f, 12.0f, v);
        case SynthDeepParamId::WgBuzzMix:          return juce::jlimit(0.0f, 0.50f, v);
        case SynthDeepParamId::FormantF1Hz:        return juce::jlimit(160.0f, 1600.0f, v);
        case SynthDeepParamId::FormantF2Hz:        return juce::jlimit(520.0f, 3200.0f, v);
        case SynthDeepParamId::FormantQ:           return juce::jlimit(1.5f, 14.0f, v);
        case SynthDeepParamId::FormantBodyMix:     return juce::jlimit(0.0f, 1.0f, v);
        case SynthDeepParamId::FormantBreathMix:   return juce::jlimit(0.0f, 0.60f, v);
        case SynthDeepParamId::Count:              break;
    }
    return 0.0f;
}

float ApolloAnalogSynth::readPresetDeepParam(const PresetParams& p, SynthDeepParamId id) noexcept
{
    switch (id)
    {
        case SynthDeepParamId::Osc1Wave:           return static_cast<float>(p.osc1Wave);
        case SynthDeepParamId::Osc1Mix:            return p.osc1Mix;
        case SynthDeepParamId::Osc1PulseWidth:     return p.osc1PulseWidth;
        case SynthDeepParamId::Osc2Wave:           return static_cast<float>(p.osc2Wave);
        case SynthDeepParamId::Osc2Mix:            return p.osc2Mix;
        case SynthDeepParamId::Osc2SemitoneOffset: return p.osc2SemitoneOffset;
        case SynthDeepParamId::Osc2DetuneCents:    return p.osc2DetuneCents;
        case SynthDeepParamId::SubSineMix:         return p.subSineMix;
        case SynthDeepParamId::Monophonic:         return p.monophonic ? 1.0f : 0.0f;
        case SynthDeepParamId::GlideMs:            return p.glideMs;
        case SynthDeepParamId::FilterMode:         return 0.0f;
        case SynthDeepParamId::FilterCutoffHz:     return p.filterCutoffHz;
        case SynthDeepParamId::FilterResonance:    return p.filterResonance;
        case SynthDeepParamId::FilterDrive:        return p.filterDrive;
        case SynthDeepParamId::FilterEnvDepthHz:   return p.filterEnvDepthHz;
        case SynthDeepParamId::FilterKeyTrack:     return p.filterKeyTrack;
        case SynthDeepParamId::VelToFilter:        return p.velocityToFilter;
        case SynthDeepParamId::AmpAttackSec:       return p.ampAttackSec;
        case SynthDeepParamId::AmpDecaySec:        return p.ampDecaySec;
        case SynthDeepParamId::AmpSustain:         return p.ampSustain;
        case SynthDeepParamId::AmpReleaseSec:      return p.ampReleaseSec;
        case SynthDeepParamId::FilterAttackSec:    return p.filterAttackSec;
        case SynthDeepParamId::FilterDecaySec:     return p.filterDecaySec;
        case SynthDeepParamId::FilterSustain:      return p.filterSustain;
        case SynthDeepParamId::FilterReleaseSec:   return p.filterReleaseSec;
        case SynthDeepParamId::LfoRateHz:          return p.vibratoRateHz;
        case SynthDeepParamId::LfoDepth:           return p.vibratoBaseSemitones;
        case SynthDeepParamId::VibratoDelaySec:    return p.vibratoDelaySec;
        case SynthDeepParamId::AnalogDriftCents:   return p.analogDriftCents;
        case SynthDeepParamId::PitchDropSemitones: return p.pitchDropSemitones;
        case SynthDeepParamId::StereoSpread:       return p.stereoSpread;
        case SynthDeepParamId::ChorusMix:          return p.chorusMix;
        case SynthDeepParamId::FmMod1Ratio:        return p.fmMod1Ratio;
        case SynthDeepParamId::FmMod1Index:        return p.fmMod1BaseIndex;
        case SynthDeepParamId::FmFeedback:         return p.fmMod1Feedback;
        case SynthDeepParamId::FmMod1DecaySec:     return p.fmMod1DecaySec;
        case SynthDeepParamId::FmMod2Ratio:        return p.fmMod2Ratio;
        case SynthDeepParamId::FmMod2Index:        return p.fmMod2BaseIndex;
        case SynthDeepParamId::FmTineMix:          return p.fmTineBellMix;
        case SynthDeepParamId::FmBarkMix:          return p.fmAsymBark;
        case SynthDeepParamId::FmTremRateHz:       return p.fmTremoloRateHz;
        case SynthDeepParamId::FmTremDepth:        return p.fmTremoloDepth;
        case SynthDeepParamId::WgDampingS:         return p.wgBaseDampingS;
        case SynthDeepParamId::WgT60Sec:           return p.wgT60Sec;
        case SynthDeepParamId::WgPickPos:          return p.wgPickPosition;
        case SynthDeepParamId::WgBody1Hz:          return p.wgBody1FreqHz;
        case SynthDeepParamId::WgBody1Db:          return p.wgBody1GainDb;
        case SynthDeepParamId::WgBuzzMix:          return p.wgBridgeBuzz;
        case SynthDeepParamId::FormantF1Hz:        return p.formantF1Hz;
        case SynthDeepParamId::FormantF2Hz:        return p.formantF2Hz;
        case SynthDeepParamId::FormantQ:           return p.formantQ1;
        case SynthDeepParamId::FormantBodyMix:     return p.formantBodyMix;
        case SynthDeepParamId::FormantBreathMix:   return p.formantBreathMix;
        case SynthDeepParamId::Count:              break;
    }
    return 0.0f;
}

DrumSynthCategory ApolloAnalogSynth::mapMidiNoteToDrumCategory(int normalizedMidiNote) noexcept
{
    if (normalizedMidiNote == 35 || normalizedMidiNote == 36)
        return DrumSynthCategory::Kick;
    if (normalizedMidiNote == 38 || normalizedMidiNote == 40)
        return DrumSynthCategory::Snare;
    if (normalizedMidiNote == 39)
        return DrumSynthCategory::Clap;
    if (normalizedMidiNote == 42 || normalizedMidiNote == 44 || normalizedMidiNote == 46)
        return DrumSynthCategory::Hat;
    if (normalizedMidiNote == 41 || normalizedMidiNote == 43 || normalizedMidiNote == 45
        || normalizedMidiNote == 47 || normalizedMidiNote == 48 || normalizedMidiNote == 50)
        return DrumSynthCategory::Tom;
    return DrumSynthCategory::CymPerc;
}

juce::dsp::LadderFilterMode ApolloAnalogSynth::toLadderFilterMode(int modeIdx) noexcept
{
    switch (modeIdx)
    {
        case 1:  return juce::dsp::LadderFilterMode::LPF12;
        case 2:  return juce::dsp::LadderFilterMode::BPF12;
        case 3:  return juce::dsp::LadderFilterMode::HPF12;
        case 0:
        default: return juce::dsp::LadderFilterMode::LPF24;
    }
}

juce::String ApolloAnalogSynth::suggestPresetForRole(const juce::String& roleOrTrackName,
                                                     const juce::String& genre)
{
    const auto raw = roleOrTrackName.trim();
    if (raw.isEmpty())
        return {};

    // Direct analog preset ID pass-through (legacy 8 only)
    const int directIdx = findPresetIndexById(raw);
    if (directIdx >= 0 && directIdx < kNumFactoryPresets)
        return juce::String(getPresetTable()[static_cast<size_t>(directIdx)].id);

    const auto role = raw.toLowerCase();
    const auto g = genre.trim().toLowerCase();

    // Never hijack drums, percussion, vocals, acoustic guitar, or orchestral strings
    if (role.contains("drum") || role.contains("kick") || role.contains("snare")
        || role.contains("hat") || role.contains("clap") || role.contains("perc")
        || role.contains("cymbal") || role.contains("tom") || role.contains("808_kit")
        || role.contains("vocal") || role.contains("vox") || role.contains("choir")
        || role.contains("guitar") || role.contains("violin") || role.contains("cello")
        || role.contains("acoustic_piano") || role.contains("grand_piano")
        || role.contains("acoustic_bass") || role.contains("upright"))
    {
        return {};
    }

    // G-Funk Whine Lead
    if (role.contains("whine") || role.contains("gfunk") || role.contains("g-funk")
        || role.contains("g_funk") || role.contains("west_coast") || role.contains("westcoast"))
    {
        return "analog:gfunk_whine_lead";
    }

    // Talkbox Lead
    if (role.contains("talkbox") || role.contains("talk_box") || role.contains("vocoder"))
    {
        return "analog:talkbox_lead";
    }

    // Funk Clav Synth
    if (role.contains("clav") || role.contains("funk_key") || role.contains("synth_pluck"))
    {
        return "analog:funk_clav_synth";
    }

    // Poly Synth Brass
    if (role.contains("brass") || role.contains("stab") || role.contains("horn")
        || role.contains("polysynth"))
    {
        return "analog:poly_synth_brass";
    }

    // Warm Analog Pad
    if (role.contains("pad") || role.contains("atmosphere") || role.contains("ambient")
        || role.contains("drone") || role.contains("swell") || role.contains("texture"))
    {
        return "analog:warm_analog_pad";
    }

    // Moog Sub Bass
    if (role.contains("moog") || role.contains("synth_bass") || role.contains("synthbass")
        || role.contains("sub_bass") || role.contains("subbass") || role.contains("analog_bass")
        || role.contains("bass_synth") || role.contains("funk_bass") || role == "sub"
        || role.contains("bass"))
    {
        return "analog:moog_sub_bass";
    }

    // Leads (genre-aware selection between G-Funk Whine and Classic Saw)
    if (role.contains("lead") || role.contains("melody") || role.contains("solo"))
    {
        if (g.contains("g_funk") || g.contains("gfunk") || g.contains("g-funk")
            || g.contains("west") || g.contains("funk"))
        {
            return "analog:gfunk_whine_lead";
        }
        return "analog:classic_saw_lead";
    }

    // Lo-Fi Warm Keys / Electric Piano / Warm Keys
    if (role.contains("lofi") || role.contains("lo-fi") || role.contains("lo_fi")
        || role.contains("warm_key") || role.contains("analog_key") || role.contains("synth_key")
        || role.contains("electric_piano") || role.contains("epiano") || role.contains("rhodes")
        || role.contains("wurlitzer") || role == "ep" || role == "keys")
    {
        return "analog:lofi_warm_keys";
    }

    return {};
}

juce::String ApolloAnalogSynth::suggestStudioPresetForRole(const juce::String& roleOrTrackName,
                                                           const juce::String& genre)
{
    const auto raw = roleOrTrackName.trim();
    if (raw.isEmpty())
        return {};

    // Direct pass-through for all 24 analog:* and studio:* IDs
    const int directIdx = findPresetIndexById(raw);
    if (directIdx >= 0)
        return juce::String(getPresetTable()[static_cast<size_t>(directIdx)].id);

    const auto role = raw.toLowerCase();
    const auto g = genre.trim().toLowerCase();

    const bool acousticGenre = g.contains("boom") || g.contains("jazz") || g.contains("rock")
                            || g.contains("lofi") || g.contains("lo_fi") || g.contains("ethio")
                            || g.contains("classical") || g.contains("indie") || g.contains("acoustic");

    // 1. Drums & Percussion
    if (role.contains("drum") || role.contains("kick") || role.contains("snare")
        || role.contains("hat") || role.contains("clap") || role.contains("perc")
        || role.contains("cymbal") || role.contains("tom") || role.contains("808_kit")
        || role.contains("kebero") || role.contains("kit"))
    {
        if (role.contains("808") || role.contains("909") || role.contains("trap") || role.contains("electronic"))
            return "studio:gm_808_drum_kit";
        if (role.contains("acoustic") || role.contains("live") || role.contains("jazz") || acousticGenre)
            return "studio:gm_acoustic_drum_kit";
        return "studio:gm_808_drum_kit";
    }

    // 2. Ethiopian & World Specific
    if (role.contains("krar") || role.contains("lyre"))
        return "studio:ethiopian_krar";

    if (role.contains("washint") || role.contains("flute") || role.contains("woodwind")
        || role.contains("bamboo") || role.contains("oboe") || role.contains("clarinet"))
    {
        return "studio:airy_flute_washint";
    }

    if (role.contains("masenqo") || role.contains("masinko") || role.contains("violin")
        || role.contains("viola") || role.contains("cello") || role.contains("string")
        || role.contains("orchestra") || role.contains("bowed"))
    {
        if (role.contains("harp"))
            return "studio:concert_harp";
        return "studio:warm_string_ensemble";
    }

    if (role.contains("harp"))
        return "studio:concert_harp";

    if (role.contains("begena") || role.contains("upright") || role.contains("acoustic_bass")
        || role.contains("double_bass") || role.contains("contrabass"))
    {
        return "studio:upright_acoustic_bass";
    }

    // 3. Acoustic Guitar & Pluck
    if (role.contains("guitar") || role.contains("nylon") || role.contains("pluck"))
        return "studio:acoustic_guitar";

    // 4. Vocal & Choir
    if (role.contains("vocal") || role.contains("vox") || role.contains("choir")
        || role.contains("voice") || role.contains("choral"))
    {
        return "studio:vocal_choir_pad";
    }

    // 5. Electric Piano, Clavinet, Bells, Keys
    if (role.contains("wurlitzer") || role.contains("wurli"))
        return "studio:wurlitzer_200a";

    if (role.contains("clavinet") || role.contains("clav"))
        return "studio:clavinet_d6";

    if (role.contains("rhodes") || role.contains("suitcase") || role.contains("electric_piano")
        || role.contains("epiano") || role == "ep")
    {
        return "studio:rhodes_mk1";
    }

    if (role.contains("bell") || role.contains("celesta") || role.contains("glock")
        || role.contains("vibe") || role.contains("marimba") || role.contains("mallet")
        || role.contains("chime") || role.contains("dx"))
    {
        return "studio:crystal_dx_bell";
    }

    if (role.contains("lofi") || role.contains("lo-fi") || role.contains("lo_fi")
        || role.contains("warm_key") || role.contains("analog_key"))
    {
        return "analog:lofi_warm_keys";
    }

    if (role.contains("piano") || role.contains("keys") || role == "key" || role.contains("organ"))
        return "studio:rhodes_mk1";

    // 6. Brass & Horns
    if (role.contains("horn") || role.contains("trumpet") || role.contains("sax")
        || role.contains("trombone") || role.contains("section_brass"))
    {
        return "studio:section_brass_horns";
    }

    if (role.contains("brass") || role.contains("stab") || role.contains("polysynth"))
    {
        if (g.contains("ethio") || g.contains("jazz") || g.contains("boom")
            || g.contains("cinematic") || g.contains("classical"))
        {
            return "studio:section_brass_horns";
        }
        return "analog:poly_synth_brass";
    }

    // 7. Bass (808, FM, Moog, Upright)
    if (role.contains("808") || role.contains("sub_glide") || role.contains("trap_bass")
        || role.contains("drill_bass"))
    {
        return "studio:808_sub_glide";
    }

    if (role.contains("fm_bass") || role.contains("solid_bass") || role.contains("house_bass")
        || role.contains("lately"))
    {
        return "studio:fm_solid_bass";
    }

    if (role.contains("moog") || role.contains("analog_bass") || role.contains("funk_bass"))
        return "analog:moog_sub_bass";

    if (role.contains("bass") || role == "sub")
    {
        if (g.contains("trap") || g.contains("drill"))
            return "studio:808_sub_glide";
        if (g.contains("house"))
            return "studio:fm_solid_bass";
        if (g.contains("jazz") || g.contains("ethio"))
            return "studio:upright_acoustic_bass";
        return "analog:moog_sub_bass";
    }

    // 8. Leads & Pads
    if (role.contains("whine") || role.contains("gfunk") || role.contains("g-funk")
        || role.contains("g_funk") || role.contains("west_coast"))
    {
        return "analog:gfunk_whine_lead";
    }

    if (role.contains("talkbox") || role.contains("talk_box") || role.contains("vocoder"))
        return "analog:talkbox_lead";

    if (role.contains("pad") || role.contains("atmosphere") || role.contains("ambient")
        || role.contains("drone") || role.contains("swell") || role.contains("texture"))
    {
        return "analog:warm_analog_pad";
    }

    if (role.contains("lead") || role.contains("melody") || role.contains("solo"))
    {
        if (g.contains("g_funk") || g.contains("gfunk") || g.contains("g-funk")
            || g.contains("west") || g.contains("funk"))
        {
            return "analog:gfunk_whine_lead";
        }
        if (g.contains("ethio"))
            return "studio:airy_flute_washint";
        return "analog:classic_saw_lead";
    }

    return {};
}

//==============================================================================
// Construction & Lifecycle
//==============================================================================

ApolloAnalogSynth::ApolloAnalogSynth()
{
    const auto& defaultPreset = getPresetTable()[0];
    for (int m = 0; m < kNumMacros; ++m)
    {
        const float v = getMacroField(defaultPreset.defaultMacros, m);
        macroAtomics[static_cast<size_t>(m)].store(v, std::memory_order_relaxed);
        macroSmoothed[static_cast<size_t>(m)] = v;
    }
    for (int d = 0; d < kNumDeepParams; ++d)
        deepParamAtomics[static_cast<size_t>(d)].store(0.0f, std::memory_order_relaxed);

    requestedPresetIndex.store(0, std::memory_order_release);
    prepare(44100.0, kInternalBlockSize);
}

void ApolloAnalogSynth::prepare(double sampleRate, int maxBlockSize)
{
    currentSampleRate = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    preparedMaxBlockSize = std::max(kInternalBlockSize, std::max(1, maxBlockSize));

    // ~10ms exponential smoothing coefficient for macros, pitch bend, mod wheel, volume, expression, CC74
    controlSmootherCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (0.010 * currentSampleRate)));

    // Pre-allocate waveguide delay buffers (nextPow2(ceil(sr/24.0) + 16), clamped [4096, 8192])
    const int minSamples = static_cast<int>(std::ceil(currentSampleRate / 24.0)) + 16;
    wgDelaySize = juce::jlimit(4096, 8192, nextPowerOfTwo(minSamples));
    wgDelayMask = wgDelaySize - 1;

    juce::dsp::ProcessSpec monoSpec;
    monoSpec.sampleRate = currentSampleRate;
    monoSpec.maximumBlockSize = static_cast<juce::uint32>(kInternalBlockSize);
    monoSpec.numChannels = 1;

    for (int i = 0; i < kMaxVoices; ++i)
    {
        auto& v = voices[static_cast<size_t>(i)];
        v.ampEnv.setSampleRate(currentSampleRate);
        v.filterEnv.setSampleRate(currentSampleRate);
        v.filter.prepare(monoSpec);
        v.filter.setMode(juce::dsp::LadderFilterMode::LPF24);

        if (i < kMaxMelodicVoices)
            v.wgDelay.assign(static_cast<size_t>(wgDelaySize), 0.0f);
        else
            v.wgDelay.clear();
    }

    chorusL.prepare(monoSpec);
    chorusR.prepare(monoSpec);
    diffuser.prepare(currentSampleRate);

    busToneL.setParams(currentSampleRate, 16000.0f, 0.707f);
    busToneR.setParams(currentSampleRate, 16000.0f, 0.707f);

    dcBlockerL.setSampleRate(currentSampleRate);
    dcBlockerR.setSampleRate(currentSampleRate);

    const int idx = juce::jlimit(0, kNumTotalPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    applyPresetParameters(idx);
    resetAudioStateInternal();
}

void ApolloAnalogSynth::reset()
{
    pitchWheelAtomic.store(8192, std::memory_order_relaxed);
    modWheelAtomic.store(0, std::memory_order_relaxed);
    expressionAtomic.store(127, std::memory_order_relaxed);
    sustainAtomic.store(false, std::memory_order_relaxed);
    portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
    portamentoTimeAtomic.store(-1, std::memory_order_relaxed);
    cutoffCcAtomic.store(64, std::memory_order_relaxed);
    aftertouchAtomic.store(0.0f, std::memory_order_relaxed);

    enqueueEvent(EventKind::Reset, 0, 0.0f);
}

bool ApolloAnalogSynth::loadPresetById(const juce::String& presetId,
                                       bool preserveMacros,
                                       bool preserveDeepOverrides)
{
    const int idx = findPresetIndexById(presetId);
    if (idx < 0)
        return false;

    if (!preserveMacros)
    {
        const auto& defaults = getPresetTable()[static_cast<size_t>(idx)].defaultMacros;
        for (int m = 0; m < kNumMacros; ++m)
            macroAtomics[static_cast<size_t>(m)].store(getMacroField(defaults, m), std::memory_order_relaxed);
    }

    if (!preserveDeepOverrides)
    {
        clearDeepParamOverrides();
        clearDrumCategoryOverrides();
    }

    requestedPresetIndex.store(idx, std::memory_order_release);
    return true;
}

juce::String ApolloAnalogSynth::getCurrentPresetId() const
{
    const int idx = juce::jlimit(0, kNumTotalPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    return juce::String(getPresetTable()[static_cast<size_t>(idx)].id);
}

ApolloAnalogSynth::PresetInfo ApolloAnalogSynth::getCurrentPresetInfo() const
{
    const int idx = juce::jlimit(0, kNumTotalPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    const auto& p = getPresetTable()[static_cast<size_t>(idx)];
    return PresetInfo{
        juce::String(p.id),
        juce::String(p.displayName),
        juce::String(p.family),
        juce::String(p.canonicalRole),
        p.engineType
    };
}

//==============================================================================
// Lock-Free 8-Macro Controls
//==============================================================================

bool ApolloAnalogSynth::setSynthMacro(SynthMacroId id, float value01) noexcept
{
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kNumMacros)
        return false;

    const float clamped = std::isfinite(value01) ? juce::jlimit(0.0f, 1.0f, value01) : 0.5f;
    macroAtomics[static_cast<size_t>(idx)].store(clamped, std::memory_order_relaxed);
    return true;
}

bool ApolloAnalogSynth::setSynthMacro(const juce::String& name, float value01) noexcept
{
    const int idx = parseMacroName(name);
    if (idx < 0)
        return false;
    return setSynthMacro(static_cast<SynthMacroId>(idx), value01);
}

float ApolloAnalogSynth::getSynthMacro(SynthMacroId id) const noexcept
{
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kNumMacros)
        return 0.5f;
    return macroAtomics[static_cast<size_t>(idx)].load(std::memory_order_relaxed);
}

float ApolloAnalogSynth::getSynthMacro(const juce::String& name) const noexcept
{
    const int idx = parseMacroName(name);
    if (idx < 0)
        return 0.5f;
    return getSynthMacro(static_cast<SynthMacroId>(idx));
}

void ApolloAnalogSynth::setSynthMacros(const SynthMacroParams& params) noexcept
{
    for (int m = 0; m < kNumMacros; ++m)
    {
        const float raw = getMacroField(params, m);
        const float clamped = std::isfinite(raw) ? juce::jlimit(0.0f, 1.0f, raw) : 0.5f;
        macroAtomics[static_cast<size_t>(m)].store(clamped, std::memory_order_relaxed);
    }
}

SynthMacroParams ApolloAnalogSynth::getSynthMacros() const noexcept
{
    SynthMacroParams params {};
    for (int m = 0; m < kNumMacros; ++m)
        setMacroField(params, m, macroAtomics[static_cast<size_t>(m)].load(std::memory_order_relaxed));
    return params;
}

void ApolloAnalogSynth::resetSynthMacrosToPreset() noexcept
{
    const int idx = juce::jlimit(0, kNumTotalPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    setSynthMacros(getPresetTable()[static_cast<size_t>(idx)].defaultMacros);
}

//==============================================================================
// Lock-Free Deep Synth Parameters & Per-Category Drum Overrides (Slice 16C)
//==============================================================================

void ApolloAnalogSynth::setDeepParam(SynthDeepParamId id, float value) noexcept
{
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kNumDeepParams)
        return;

    const float sanitized = sanitizeDeepParamValue(id, value);
    deepParamAtomics[static_cast<size_t>(idx)].store(sanitized, std::memory_order_relaxed);
    deepParamOverrideMask.fetch_or(1ull << static_cast<uint64_t>(idx), std::memory_order_release);
    deepParamGeneration.fetch_add(1u, std::memory_order_release);
}

float ApolloAnalogSynth::getDeepParam(SynthDeepParamId id) const noexcept
{
    const int idx = static_cast<int>(id);
    if (idx < 0 || idx >= kNumDeepParams)
        return 0.0f;

    const uint64_t mask = deepParamOverrideMask.load(std::memory_order_acquire);
    if ((mask & (1ull << static_cast<uint64_t>(idx))) != 0ull)
        return deepParamAtomics[static_cast<size_t>(idx)].load(std::memory_order_relaxed);

    const int presetIdx = juce::jlimit(0, kNumTotalPresets - 1,
                                       requestedPresetIndex.load(std::memory_order_acquire));
    return readPresetDeepParam(getPresetTable()[static_cast<size_t>(presetIdx)], id);
}

uint64_t ApolloAnalogSynth::getDeepParamOverrideMask() const noexcept
{
    return deepParamOverrideMask.load(std::memory_order_acquire);
}

void ApolloAnalogSynth::clearDeepParamOverrides() noexcept
{
    deepParamOverrideMask.store(0ull, std::memory_order_release);
    deepParamGeneration.fetch_add(1u, std::memory_order_release);
}

void ApolloAnalogSynth::setDrumCategoryOverride(DrumSynthCategory cat, const DrumCategoryOverride& ov) noexcept
{
    const int c = static_cast<int>(cat);
    if (c < 0 || c >= kNumDrumCategories)
        return;

    DrumCategoryOverride clean {};
    clean.model      = (ov.model < 0) ? -1 : juce::jlimit(0, 2, ov.model);
    clean.tuneSemi   = std::isfinite(ov.tuneSemi) ? juce::jlimit(-24.0f, 24.0f, ov.tuneSemi) : 0.0f;
    clean.decayScale = std::isfinite(ov.decayScale) ? juce::jlimit(0.15f, 4.0f, ov.decayScale) : 1.0f;
    clean.snapAmt    = (!std::isfinite(ov.snapAmt) || ov.snapAmt < 0.0f)
                           ? -1.0f : juce::jlimit(0.0f, 1.0f, ov.snapAmt);
    clean.toneOffset = std::isfinite(ov.toneOffset) ? juce::jlimit(-1.0f, 1.0f, ov.toneOffset) : 0.0f;
    clean.levelDb    = std::isfinite(ov.levelDb) ? juce::jlimit(-24.0f, 12.0f, ov.levelDb) : 0.0f;
    clean.pan        = (!std::isfinite(ov.pan) || ov.pan > 1.5f)
                           ? 2.0f : juce::jlimit(-1.0f, 1.0f, ov.pan);

    auto& dst = drumCategoryAtomics[static_cast<size_t>(c)];
    dst.model.store(clean.model, std::memory_order_relaxed);
    dst.tuneSemi.store(clean.tuneSemi, std::memory_order_relaxed);
    dst.decayScale.store(clean.decayScale, std::memory_order_relaxed);
    dst.snapAmt.store(clean.snapAmt, std::memory_order_relaxed);
    dst.toneOffset.store(clean.toneOffset, std::memory_order_relaxed);
    dst.levelDb.store(clean.levelDb, std::memory_order_relaxed);
    dst.pan.store(clean.pan, std::memory_order_relaxed);

    const uint32_t bit = 1u << static_cast<uint32_t>(c);
    if (clean.isIdentityDefault())
        drumCategoryOverrideMask.fetch_and(~bit, std::memory_order_release);
    else
        drumCategoryOverrideMask.fetch_or(bit, std::memory_order_release);
}

DrumCategoryOverride ApolloAnalogSynth::getDrumCategoryOverride(DrumSynthCategory cat) const noexcept
{
    DrumCategoryOverride ov {};
    const int c = static_cast<int>(cat);
    if (c < 0 || c >= kNumDrumCategories)
        return ov;

    const uint32_t mask = drumCategoryOverrideMask.load(std::memory_order_acquire);
    if ((mask & (1u << static_cast<uint32_t>(c))) == 0u)
        return ov;

    const auto& src = drumCategoryAtomics[static_cast<size_t>(c)];
    ov.model      = src.model.load(std::memory_order_relaxed);
    ov.tuneSemi   = src.tuneSemi.load(std::memory_order_relaxed);
    ov.decayScale = src.decayScale.load(std::memory_order_relaxed);
    ov.snapAmt    = src.snapAmt.load(std::memory_order_relaxed);
    ov.toneOffset = src.toneOffset.load(std::memory_order_relaxed);
    ov.levelDb    = src.levelDb.load(std::memory_order_relaxed);
    ov.pan        = src.pan.load(std::memory_order_relaxed);
    return ov;
}

void ApolloAnalogSynth::clearDrumCategoryOverrides() noexcept
{
    for (int c = 0; c < kNumDrumCategories; ++c)
    {
        auto& dst = drumCategoryAtomics[static_cast<size_t>(c)];
        dst.model.store(-1, std::memory_order_relaxed);
        dst.tuneSemi.store(0.0f, std::memory_order_relaxed);
        dst.decayScale.store(1.0f, std::memory_order_relaxed);
        dst.snapAmt.store(-1.0f, std::memory_order_relaxed);
        dst.toneOffset.store(0.0f, std::memory_order_relaxed);
        dst.levelDb.store(0.0f, std::memory_order_relaxed);
        dst.pan.store(2.0f, std::memory_order_relaxed);
    }
    drumCategoryOverrideMask.store(0u, std::memory_order_release);
}

juce::String ApolloAnalogSynth::exportDeepParamsToJson() const
{
    const uint64_t paramMask = deepParamOverrideMask.load(std::memory_order_acquire);
    const uint32_t drumMask  = drumCategoryOverrideMask.load(std::memory_order_acquire);
    if (paramMask == 0ull && drumMask == 0u)
        return {};

    auto* rootObj = new juce::DynamicObject();
    juce::var rootVar(rootObj);

    if (paramMask != 0ull)
    {
        auto* paramsObj = new juce::DynamicObject();
        for (int i = 0; i < kNumDeepParams; ++i)
        {
            if ((paramMask & (1ull << static_cast<uint64_t>(i))) != 0ull)
            {
                const auto id = static_cast<SynthDeepParamId>(i);
                const float val = deepParamAtomics[static_cast<size_t>(i)].load(std::memory_order_relaxed);
                paramsObj->setProperty(getDeepParamKey(id), static_cast<double>(val));
            }
        }
        if (paramsObj->getProperties().size() > 0)
            rootObj->setProperty("params", juce::var(paramsObj));
        else
            delete paramsObj;
    }

    if (drumMask != 0u)
    {
        auto* drumsObj = new juce::DynamicObject();
        for (int c = 0; c < kNumDrumCategories; ++c)
        {
            if ((drumMask & (1u << static_cast<uint32_t>(c))) != 0u)
            {
                const auto cat = static_cast<DrumSynthCategory>(c);
                const auto ov = getDrumCategoryOverride(cat);
                if (ov.isIdentityDefault())
                    continue;

                auto* catObj = new juce::DynamicObject();
                if (ov.model != -1)
                    catObj->setProperty("model", ov.model);
                if (std::abs(ov.tuneSemi) >= 1.0e-4f)
                    catObj->setProperty("tuneSemi", static_cast<double>(ov.tuneSemi));
                if (std::abs(ov.decayScale - 1.0f) >= 1.0e-4f)
                    catObj->setProperty("decayScale", static_cast<double>(ov.decayScale));
                if (ov.snapAmt >= 0.0f)
                    catObj->setProperty("snapAmt", static_cast<double>(ov.snapAmt));
                if (std::abs(ov.toneOffset) >= 1.0e-4f)
                    catObj->setProperty("toneOffset", static_cast<double>(ov.toneOffset));
                if (std::abs(ov.levelDb) >= 1.0e-4f)
                    catObj->setProperty("levelDb", static_cast<double>(ov.levelDb));
                if (ov.pan <= 1.5f)
                    catObj->setProperty("pan", static_cast<double>(ov.pan));

                if (catObj->getProperties().size() > 0)
                    drumsObj->setProperty(getDrumCategoryKey(cat), juce::var(catObj));
                else
                    delete catObj;
            }
        }
        if (drumsObj->getProperties().size() > 0)
            rootObj->setProperty("drums", juce::var(drumsObj));
        else
            delete drumsObj;
    }

    if (rootObj->getProperties().size() == 0)
        return {};

    return juce::JSON::toString(rootVar, true);
}

void ApolloAnalogSynth::applyDeepParamsFromJson(const juce::String& jsonStr) noexcept
{
    try
    {
        clearDeepParamOverrides();
        clearDrumCategoryOverrides();

        const auto trimmed = jsonStr.trim();
        if (trimmed.isEmpty())
            return;

        const juce::var parsed = juce::JSON::parse(trimmed);
        auto* rootObj = parsed.getDynamicObject();
        if (rootObj == nullptr)
            return;

        auto applyParamMap = [this](const juce::DynamicObject* obj)
        {
            if (obj == nullptr)
                return;
            for (const auto& kv : obj->getProperties())
            {
                const auto keyStr = kv.name.toString();
                if (keyStr == "params" || keyStr == "drums")
                    continue;
                if (const auto optId = findDeepParamByKey(keyStr))
                {
                    if (kv.value.isInt() || kv.value.isInt64() || kv.value.isDouble() || kv.value.isBool())
                        setDeepParam(*optId, static_cast<float>(static_cast<double>(kv.value)));
                }
            }
        };

        if (rootObj->hasProperty("params"))
            applyParamMap(rootObj->getProperty("params").getDynamicObject());

        // Also gracefully accept top-level deep param keys if provided directly
        applyParamMap(rootObj);

        if (rootObj->hasProperty("drums"))
        {
            if (auto* drumsObj = rootObj->getProperty("drums").getDynamicObject())
            {
                for (int c = 0; c < kNumDrumCategories; ++c)
                {
                    const auto cat = static_cast<DrumSynthCategory>(c);
                    const juce::Identifier catKey(getDrumCategoryKey(cat));
                    if (!drumsObj->hasProperty(catKey))
                        continue;

                    if (auto* catObj = drumsObj->getProperty(catKey).getDynamicObject())
                    {
                        DrumCategoryOverride ov {};
                        if (catObj->hasProperty("model"))
                            ov.model = static_cast<int>(catObj->getProperty("model"));
                        if (catObj->hasProperty("tuneSemi"))
                            ov.tuneSemi = static_cast<float>(static_cast<double>(catObj->getProperty("tuneSemi")));
                        if (catObj->hasProperty("decayScale"))
                            ov.decayScale = static_cast<float>(static_cast<double>(catObj->getProperty("decayScale")));
                        if (catObj->hasProperty("snapAmt"))
                            ov.snapAmt = static_cast<float>(static_cast<double>(catObj->getProperty("snapAmt")));
                        if (catObj->hasProperty("toneOffset"))
                            ov.toneOffset = static_cast<float>(static_cast<double>(catObj->getProperty("toneOffset")));
                        if (catObj->hasProperty("levelDb"))
                            ov.levelDb = static_cast<float>(static_cast<double>(catObj->getProperty("levelDb")));
                        if (catObj->hasProperty("pan"))
                            ov.pan = static_cast<float>(static_cast<double>(catObj->getProperty("pan")));
                        setDrumCategoryOverride(cat, ov);
                    }
                }
            }
        }
    }
    catch (...)
    {
        // noexcept boundary
    }
}

//==============================================================================
// Public Lock-Free MIDI & Parameter Entry Points
//==============================================================================

void ApolloAnalogSynth::noteOn(int midiNote, float velocity)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    const float clampedVel = juce::jlimit(0.0f, 1.0f, std::isfinite(velocity) ? velocity : 0.0f);
    if (clampedVel <= 0.0f)
    {
        noteOff(clampedNote);
        return;
    }
    enqueueEvent(EventKind::NoteOn, clampedNote, clampedVel);
}

void ApolloAnalogSynth::noteOff(int midiNote)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    enqueueEvent(EventKind::NoteOff, clampedNote, 0.0f);
}

void ApolloAnalogSynth::chokeNote(int midiNote)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    enqueueEvent(EventKind::ChokeNote, clampedNote, 0.0f);
}

void ApolloAnalogSynth::setAftertouch(float pressure01)
{
    const float clamped = std::isfinite(pressure01) ? juce::jlimit(0.0f, 1.0f, pressure01) : 0.0f;
    aftertouchAtomic.store(clamped, std::memory_order_relaxed);
    enqueueEvent(EventKind::Aftertouch, 0, clamped);
}

void ApolloAnalogSynth::allNotesOff()
{
    sustainAtomic.store(false, std::memory_order_relaxed);
    enqueueEvent(EventKind::AllNotesOff, 0, 0.0f);
}

void ApolloAnalogSynth::allSoundOff()
{
    sustainAtomic.store(false, std::memory_order_relaxed);
    enqueueEvent(EventKind::AllSoundOff, 0, 0.0f);
}

void ApolloAnalogSynth::setPitchBend(int pitchWheelValue14Bit)
{
    const int clamped = juce::jlimit(0, 16383, pitchWheelValue14Bit);
    pitchWheelAtomic.store(clamped, std::memory_order_relaxed);

    const float bipolar = (clamped >= 8192)
        ? (static_cast<float>(clamped - 8192) / 8191.0f)
        : (static_cast<float>(clamped - 8192) / 8192.0f);
    enqueueEvent(EventKind::PitchBend, clamped, juce::jlimit(-1.0f, 1.0f, bipolar));
}

void ApolloAnalogSynth::setPitchBendNormalized(float bipolarValue)
{
    const float clamped = juce::jlimit(-1.0f, 1.0f, std::isfinite(bipolarValue) ? bipolarValue : 0.0f);
    const int raw14 = (clamped >= 0.0f)
        ? juce::jlimit(8192, 16383, 8192 + static_cast<int>(std::lround(clamped * 8191.0f)))
        : juce::jlimit(0, 8192, 8192 + static_cast<int>(std::lround(clamped * 8192.0f)));
    pitchWheelAtomic.store(raw14, std::memory_order_relaxed);
    enqueueEvent(EventKind::PitchBend, raw14, clamped);
}

void ApolloAnalogSynth::setPitchBendRange(float semitones)
{
    const float clamped = juce::jlimit(0.0f, 24.0f, std::isfinite(semitones) ? semitones : 2.0f);
    pitchRangeAtomic.store(clamped, std::memory_order_relaxed);
    enqueueEvent(EventKind::PitchRange, 0, clamped);
}

void ApolloAnalogSynth::setController(int ccNumber, int ccValue)
{
    const int cc = juce::jlimit(0, 127, ccNumber);
    const int val = juce::jlimit(0, 127, ccValue);

    switch (cc)
    {
        case 1:   modWheelAtomic.store(val, std::memory_order_relaxed); break;
        case 5:   portamentoTimeAtomic.store(val, std::memory_order_relaxed); break;
        case 11:  expressionAtomic.store(val, std::memory_order_relaxed); break;
        case 64:  sustainAtomic.store(val >= 64, std::memory_order_relaxed); break;
        case 65:  portamentoEnabledAtomic.store(val >= 64, std::memory_order_relaxed); break;
        case 74:  cutoffCcAtomic.store(val, std::memory_order_relaxed); break;
        case 120:
        case 123: sustainAtomic.store(false, std::memory_order_relaxed); break;
        case 121:
            pitchWheelAtomic.store(8192, std::memory_order_relaxed);
            modWheelAtomic.store(0, std::memory_order_relaxed);
            expressionAtomic.store(127, std::memory_order_relaxed);
            sustainAtomic.store(false, std::memory_order_relaxed);
            portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
            portamentoTimeAtomic.store(-1, std::memory_order_relaxed);
            cutoffCcAtomic.store(64, std::memory_order_relaxed);
            aftertouchAtomic.store(0.0f, std::memory_order_relaxed);
            break;
        default: break;
    }

    enqueueEvent(EventKind::ControlChange, cc, static_cast<float>(val));
}

void ApolloAnalogSynth::setGain(float newGain) noexcept
{
    const float safe = std::isfinite(newGain) ? juce::jlimit(0.0f, 4.0f, newGain) : 1.0f;
    masterGainAtomic.store(safe, std::memory_order_relaxed);
}

//==============================================================================
// Lock-Free Ring Buffer
//==============================================================================

void ApolloAnalogSynth::enqueueEvent(EventKind kind, int param1, float param2) noexcept
{
    const uint32_t write = eventWriteIdx.load(std::memory_order_relaxed);
    const uint32_t read  = eventReadIdx.load(std::memory_order_acquire);
    const uint32_t next  = (write + 1u) & kEventQueueMask;

    if (next == read)
        return;

    eventQueue[write] = PendingEvent{ kind, param1, param2 };
    eventWriteIdx.store(next, std::memory_order_release);
}

void ApolloAnalogSynth::drainPendingEvents() noexcept
{
    uint32_t read = eventReadIdx.load(std::memory_order_relaxed);
    const uint32_t write = eventWriteIdx.load(std::memory_order_acquire);

    while (read != write)
    {
        const PendingEvent ev = eventQueue[read];
        read = (read + 1u) & kEventQueueMask;
        eventReadIdx.store(read, std::memory_order_release);

        switch (ev.kind)
        {
            case EventKind::NoteOn:
                triggerNoteOnAudio(ev.param1, ev.param2);
                break;
            case EventKind::NoteOff:
                triggerNoteOffAudio(ev.param1);
                break;
            case EventKind::AllNotesOff:
                triggerAllNotesOffAudio();
                break;
            case EventKind::AllSoundOff:
                triggerAllSoundOffAudio();
                break;
            case EventKind::PitchBend:
                pitchBendTarget = juce::jlimit(-1.0f, 1.0f, ev.param2);
                break;
            case EventKind::PitchRange:
                pitchRangeSemitones = juce::jlimit(0.0f, 24.0f, ev.param2);
                break;
            case EventKind::ControlChange:
                handleControlChangeAudio(ev.param1, static_cast<int>(ev.param2));
                break;
            case EventKind::Reset:
                resetAudioStateInternal();
                break;
            case EventKind::ChokeNote:
                triggerChokeNoteAudio(ev.param1);
                break;
            case EventKind::Aftertouch:
                aftertouchTarget = juce::jlimit(0.0f, 1.0f, ev.param2);
                break;
        }
    }
}

void ApolloAnalogSynth::handleMidiMessage(const juce::MidiMessage& msg) noexcept
{
    if (msg.isNoteOn())
    {
        const float vel = msg.getFloatVelocity();
        if (vel > 0.0f)
            triggerNoteOnAudio(msg.getNoteNumber(), vel);
        else
            triggerNoteOffAudio(msg.getNoteNumber());
    }
    else if (msg.isNoteOff())
    {
        if (msg.getChannel() == 2)
            triggerChokeNoteAudio(msg.getNoteNumber());
        else
            triggerNoteOffAudio(msg.getNoteNumber());
    }
    else if (msg.isPitchWheel())
    {
        const int raw = juce::jlimit(0, 16383, msg.getPitchWheelValue());
        pitchWheelAtomic.store(raw, std::memory_order_relaxed);
        pitchBendTarget = (raw >= 8192)
            ? (static_cast<float>(raw - 8192) / 8191.0f)
            : (static_cast<float>(raw - 8192) / 8192.0f);
    }
    else if (msg.isChannelPressure())
    {
        const float p = juce::jlimit(0.0f, 1.0f, static_cast<float>(msg.getChannelPressureValue()) / 127.0f);
        aftertouchAtomic.store(p, std::memory_order_relaxed);
        aftertouchTarget = p;
    }
    else if (msg.isAftertouch())
    {
        const float p = juce::jlimit(0.0f, 1.0f, static_cast<float>(msg.getAfterTouchValue()) / 127.0f);
        aftertouchAtomic.store(p, std::memory_order_relaxed);
        aftertouchTarget = p;
    }
    else if (msg.isController())
    {
        const int cc = msg.getControllerNumber();
        const int val = msg.getControllerValue();
        switch (cc)
        {
            case 1:   modWheelAtomic.store(val, std::memory_order_relaxed); break;
            case 5:   portamentoTimeAtomic.store(val, std::memory_order_relaxed); break;
            case 11:  expressionAtomic.store(val, std::memory_order_relaxed); break;
            case 64:  sustainAtomic.store(val >= 64, std::memory_order_relaxed); break;
            case 65:  portamentoEnabledAtomic.store(val >= 64, std::memory_order_relaxed); break;
            case 74:  cutoffCcAtomic.store(val, std::memory_order_relaxed); break;
            case 120:
            case 123: sustainAtomic.store(false, std::memory_order_relaxed); break;
            default: break;
        }
        handleControlChangeAudio(cc, val);
    }
    else if (msg.isAllNotesOff())
    {
        sustainAtomic.store(false, std::memory_order_relaxed);
        triggerAllNotesOffAudio();
    }
    else if (msg.isAllSoundOff())
    {
        sustainAtomic.store(false, std::memory_order_relaxed);
        triggerAllSoundOffAudio();
    }
}

//==============================================================================
// Preset Sync & Internal Reset (Audio Thread, Zero Allocations)
//==============================================================================

void ApolloAnalogSynth::syncPresetOnAudioThread() noexcept
{
    const int reqIdx = juce::jlimit(0, kNumTotalPresets - 1,
                                    requestedPresetIndex.load(std::memory_order_acquire));
    if (reqIdx != activePresetIndex)
    {
        applyPresetParameters(reqIdx);
        return;
    }
    syncDeepParamsOnAudioThread(false);
}

void ApolloAnalogSynth::syncDeepParamsOnAudioThread(bool forceReapply) noexcept
{
    const uint32_t gen = deepParamGeneration.load(std::memory_order_acquire);
    if (!forceReapply && gen == lastSyncedDeepGeneration)
        return;

    lastSyncedDeepGeneration = gen;
    const uint64_t mask = deepParamOverrideMask.load(std::memory_order_acquire);
    const uint64_t prevMask = activeDeepParamMask;

    if (!forceReapply && mask == 0ull && prevMask == 0ull)
        return;

    const bool prevMono = activePreset.monophonic;
    const float prevSpread = activePreset.stereoSpread;
    const juce::dsp::LadderFilterMode prevFilterMode = activeFilterMode;

    activePreset = basePreset;
    activeFilterMode = juce::dsp::LadderFilterMode::LPF24;
    activeDeepParamMask = mask;

    auto readBit = [this, mask](SynthDeepParamId id, float& outVal) noexcept -> bool
    {
        const int idx = static_cast<int>(id);
        if ((mask & (1ull << static_cast<uint64_t>(idx))) == 0ull)
            return false;
        outVal = deepParamAtomics[static_cast<size_t>(idx)].load(std::memory_order_relaxed);
        return true;
    };

    if (mask != 0ull)
    {
        float v = 0.0f;
        if (readBit(SynthDeepParamId::Osc1Wave, v))
            activePreset.osc1Wave = static_cast<OscWave>(juce::jlimit(0, 3, static_cast<int>(std::lround(v))));
        if (readBit(SynthDeepParamId::Osc1Mix, v))            activePreset.osc1Mix = v;
        if (readBit(SynthDeepParamId::Osc1PulseWidth, v))     activePreset.osc1PulseWidth = v;
        if (readBit(SynthDeepParamId::Osc2Wave, v))
            activePreset.osc2Wave = static_cast<OscWave>(juce::jlimit(0, 3, static_cast<int>(std::lround(v))));
        if (readBit(SynthDeepParamId::Osc2Mix, v))            activePreset.osc2Mix = v;
        if (readBit(SynthDeepParamId::Osc2SemitoneOffset, v)) activePreset.osc2SemitoneOffset = v;
        if (readBit(SynthDeepParamId::Osc2DetuneCents, v))    activePreset.osc2DetuneCents = v;
        if (readBit(SynthDeepParamId::SubSineMix, v))         activePreset.subSineMix = v;
        if (readBit(SynthDeepParamId::Monophonic, v))         activePreset.monophonic = (v >= 0.5f);
        if (readBit(SynthDeepParamId::GlideMs, v))            activePreset.glideMs = v;
        if (readBit(SynthDeepParamId::FilterMode, v))
            activeFilterMode = toLadderFilterMode(static_cast<int>(std::lround(v)));
        if (readBit(SynthDeepParamId::FilterCutoffHz, v))     activePreset.filterCutoffHz = v;
        if (readBit(SynthDeepParamId::FilterResonance, v))    activePreset.filterResonance = v;
        if (readBit(SynthDeepParamId::FilterDrive, v))        activePreset.filterDrive = v;
        if (readBit(SynthDeepParamId::FilterEnvDepthHz, v))   activePreset.filterEnvDepthHz = v;
        if (readBit(SynthDeepParamId::FilterKeyTrack, v))     activePreset.filterKeyTrack = v;
        if (readBit(SynthDeepParamId::VelToFilter, v))        activePreset.velocityToFilter = v;
        if (readBit(SynthDeepParamId::AmpAttackSec, v))       activePreset.ampAttackSec = v;
        if (readBit(SynthDeepParamId::AmpDecaySec, v))        activePreset.ampDecaySec = v;
        if (readBit(SynthDeepParamId::AmpSustain, v))         activePreset.ampSustain = v;
        if (readBit(SynthDeepParamId::AmpReleaseSec, v))      activePreset.ampReleaseSec = v;
        if (readBit(SynthDeepParamId::FilterAttackSec, v))    activePreset.filterAttackSec = v;
        if (readBit(SynthDeepParamId::FilterDecaySec, v))     activePreset.filterDecaySec = v;
        if (readBit(SynthDeepParamId::FilterSustain, v))      activePreset.filterSustain = v;
        if (readBit(SynthDeepParamId::FilterReleaseSec, v))   activePreset.filterReleaseSec = v;
        if (readBit(SynthDeepParamId::LfoRateHz, v))          activePreset.vibratoRateHz = v;
        if (readBit(SynthDeepParamId::LfoDepth, v))           activePreset.vibratoBaseSemitones = v;
        if (readBit(SynthDeepParamId::VibratoDelaySec, v))    activePreset.vibratoDelaySec = v;
        if (readBit(SynthDeepParamId::AnalogDriftCents, v))   activePreset.analogDriftCents = v;
        if (readBit(SynthDeepParamId::PitchDropSemitones, v)) activePreset.pitchDropSemitones = v;
        if (readBit(SynthDeepParamId::StereoSpread, v))       activePreset.stereoSpread = v;
        if (readBit(SynthDeepParamId::ChorusMix, v))          activePreset.chorusMix = v;
        if (readBit(SynthDeepParamId::FmMod1Ratio, v))        activePreset.fmMod1Ratio = v;
        if (readBit(SynthDeepParamId::FmMod1Index, v))        activePreset.fmMod1BaseIndex = v;
        if (readBit(SynthDeepParamId::FmFeedback, v))         activePreset.fmMod1Feedback = v;
        if (readBit(SynthDeepParamId::FmMod1DecaySec, v))     activePreset.fmMod1DecaySec = v;
        if (readBit(SynthDeepParamId::FmMod2Ratio, v))        activePreset.fmMod2Ratio = v;
        if (readBit(SynthDeepParamId::FmMod2Index, v))        activePreset.fmMod2BaseIndex = v;
        if (readBit(SynthDeepParamId::FmTineMix, v))          activePreset.fmTineBellMix = v;
        if (readBit(SynthDeepParamId::FmBarkMix, v))          activePreset.fmAsymBark = v;
        if (readBit(SynthDeepParamId::FmTremRateHz, v))       activePreset.fmTremoloRateHz = v;
        if (readBit(SynthDeepParamId::FmTremDepth, v))        activePreset.fmTremoloDepth = v;
        if (readBit(SynthDeepParamId::WgDampingS, v))         activePreset.wgBaseDampingS = v;
        if (readBit(SynthDeepParamId::WgT60Sec, v))           activePreset.wgT60Sec = v;
        if (readBit(SynthDeepParamId::WgPickPos, v))          activePreset.wgPickPosition = v;
        if (readBit(SynthDeepParamId::WgBody1Hz, v))          activePreset.wgBody1FreqHz = v;
        if (readBit(SynthDeepParamId::WgBody1Db, v))          activePreset.wgBody1GainDb = v;
        if (readBit(SynthDeepParamId::WgBuzzMix, v))          activePreset.wgBridgeBuzz = v;
        if (readBit(SynthDeepParamId::FormantF1Hz, v))        activePreset.formantF1Hz = v;
        if (readBit(SynthDeepParamId::FormantF2Hz, v))        activePreset.formantF2Hz = v;
        if (readBit(SynthDeepParamId::FormantQ, v))
        {
            const float r2 = (basePreset.formantQ1 > 0.1f) ? (basePreset.formantQ2 / basePreset.formantQ1) : 1.0f;
            const float r3 = (basePreset.formantQ1 > 0.1f) ? (basePreset.formantQ3 / basePreset.formantQ1) : 1.0f;
            activePreset.formantQ1 = v;
            activePreset.formantQ2 = juce::jlimit(1.5f, 14.0f, v * r2);
            activePreset.formantQ3 = juce::jlimit(1.5f, 14.0f, v * r3);
        }
        if (readBit(SynthDeepParamId::FormantBodyMix, v))     activePreset.formantBodyMix = v;
        if (readBit(SynthDeepParamId::FormantBreathMix, v))   activePreset.formantBreathMix = v;
    }

    const uint64_t changedMask = mask | prevMask;

    if (activeFilterMode != prevFilterMode || forceReapply)
    {
        for (int i = 0; i < kMaxVoices; ++i)
            voices[static_cast<size_t>(i)].filter.setMode(activeFilterMode);
    }

    constexpr uint64_t kAdsrBits =
        (1ull << static_cast<uint64_t>(SynthDeepParamId::AmpAttackSec))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::AmpDecaySec))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::AmpSustain))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::AmpReleaseSec))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterAttackSec))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterDecaySec))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterSustain))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterReleaseSec));

    if ((changedMask & kAdsrBits) != 0ull)
    {
        for (int i = 0; i < kMaxMelodicVoices; ++i)
            updateVoiceAdsrForMacros(voices[static_cast<size_t>(i)]);
    }

    constexpr uint64_t kWgBodyBits =
        (1ull << static_cast<uint64_t>(SynthDeepParamId::WgBody1Hz))
      | (1ull << static_cast<uint64_t>(SynthDeepParamId::WgBody1Db));

    if (activePreset.engineType == SynthEngineType::WaveguidePluck && (changedMask & kWgBodyBits) != 0ull)
    {
        const float resDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Resonance)]
                             - activePreset.defaultMacros.resonance;
        const float bodyGainScale = std::pow(2.0f, resDelta * 1.1f);
        for (int i = 0; i < kMaxMelodicVoices; ++i)
        {
            voices[static_cast<size_t>(i)].bodyEq1.configurePeaking(
                currentSampleRate, activePreset.wgBody1FreqHz,
                activePreset.wgBody1Q, activePreset.wgBody1GainDb * bodyGainScale);
        }
    }

    if (prevMono != activePreset.monophonic)
    {
        monoStackCount = 0;
        if (activePreset.monophonic)
        {
            for (int i = 1; i < kMaxVoices; ++i)
            {
                auto& voice = voices[static_cast<size_t>(i)];
                voice.active = false;
                voice.sustainedByPedal = false;
                voice.released = false;
                voice.choking = false;
                voice.midiNote = -1;
                voice.ampEnv.reset();
                voice.filterEnv.reset();
            }
            updateActiveVoiceCountAtomic();
        }
    }

    if (activePreset.engineType != SynthEngineType::PhysicalDrumKit
        && (prevMono != activePreset.monophonic || std::abs(prevSpread - activePreset.stereoSpread) > 1.0e-4f))
    {
        for (int i = 0; i < kMaxMelodicVoices; ++i)
        {
            auto& voice = voices[static_cast<size_t>(i)];
            if (activePreset.monophonic || activePreset.stereoSpread <= 0.001f)
            {
                voice.panL = 0.70710678f;
                voice.panR = 0.70710678f;
            }
            else
            {
                const float pan = juce::jlimit(-0.85f, 0.85f,
                                               kPolyPanOffsets[static_cast<size_t>(i)] * activePreset.stereoSpread);
                const float angle = (pan + 1.0f) * static_cast<float>(kPi * 0.25);
                voice.panL = std::cos(angle);
                voice.panR = std::sin(angle);
            }
        }
    }
}

void ApolloAnalogSynth::updateVoiceAdsrForMacros(Voice& v) noexcept
{
    const float attDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Attack)]
                         - activePreset.defaultMacros.attack;
    const float relDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Release)]
                         - activePreset.defaultMacros.release;

    const float attScale = std::pow(2.0f, attDelta * 4.0f);
    const float relScale = std::pow(2.0f, relDelta * 4.0f);

    juce::ADSR::Parameters ampParams;
    ampParams.attack  = juce::jlimit(0.001f, 2.5f, activePreset.ampAttackSec * attScale);
    ampParams.decay   = juce::jlimit(0.010f, 4.0f, activePreset.ampDecaySec);
    ampParams.sustain = juce::jlimit(0.0f, 1.0f, activePreset.ampSustain);
    ampParams.release = juce::jlimit(0.015f, 4.0f, activePreset.ampReleaseSec * relScale);
    v.ampEnv.setParameters(ampParams);

    juce::ADSR::Parameters filtParams;
    filtParams.attack  = juce::jlimit(0.001f, 2.5f, activePreset.filterAttackSec * attScale);
    filtParams.decay   = juce::jlimit(0.010f, 4.0f, activePreset.filterDecaySec);
    filtParams.sustain = juce::jlimit(0.0f, 1.0f, activePreset.filterSustain);
    filtParams.release = juce::jlimit(0.015f, 4.0f, activePreset.filterReleaseSec * relScale);
    v.filterEnv.setParameters(filtParams);
}

void ApolloAnalogSynth::applyPresetParameters(int presetIdx) noexcept
{
    const int clampedIdx = juce::jlimit(0, kNumTotalPresets - 1, presetIdx);
    const auto& nextPreset = getPresetTable()[static_cast<size_t>(clampedIdx)];
    const bool switchingEngine = (activePresetIndex >= 0) && (activePreset.engineType != nextPreset.engineType);
    const bool switchingMode = (activePresetIndex >= 0) && (activePreset.monophonic != nextPreset.monophonic);

    activePresetIndex = clampedIdx;
    basePreset = nextPreset;
    activePreset = nextPreset;
    activeFilterMode = juce::dsp::LadderFilterMode::LPF24;
    activeDeepParamMask = 0ull;

    // Snap smoothed macros to current atomic targets when changing presets
    for (int m = 0; m < kNumMacros; ++m)
        macroSmoothed[static_cast<size_t>(m)] = macroAtomics[static_cast<size_t>(m)].load(std::memory_order_relaxed);

    const float safeRes   = juce::jlimit(0.0f, 0.88f, activePreset.filterResonance);
    const float safeDrive = juce::jlimit(1.0f, 3.5f, activePreset.filterDrive);

    for (int i = 0; i < kMaxVoices; ++i)
    {
        auto& v = voices[static_cast<size_t>(i)];
        updateVoiceAdsrForMacros(v);
        v.filter.setMode(juce::dsp::LadderFilterMode::LPF24);
        v.filter.setResonance(safeRes);
        v.filter.setDrive(safeDrive);

        if (activePreset.engineType == SynthEngineType::WaveguidePluck)
        {
            v.bodyEq1.configurePeaking(currentSampleRate, activePreset.wgBody1FreqHz,
                                       activePreset.wgBody1Q, activePreset.wgBody1GainDb);
            v.bodyEq2.configurePeaking(currentSampleRate, activePreset.wgBody2FreqHz,
                                       activePreset.wgBody2Q, activePreset.wgBody2GainDb);
            v.bodyEq1.reset();
            v.bodyEq2.reset();
        }
        else
        {
            v.bodyEq1.enabled = false;
            v.bodyEq2.enabled = false;
        }

        if (activePreset.monophonic || activePreset.stereoSpread <= 0.001f)
        {
            v.panL = 0.70710678f;
            v.panR = 0.70710678f;
        }
        else
        {
            const float pan = juce::jlimit(-0.85f, 0.85f,
                                           kPolyPanOffsets[static_cast<size_t>(i)] * activePreset.stereoSpread);
            const float angle = (pan + 1.0f) * static_cast<float>(kPi * 0.25);
            v.panL = std::cos(angle);
            v.panR = std::sin(angle);
        }

        if (switchingEngine || (switchingMode && activePreset.monophonic && i > 0))
        {
            v.active = false;
            v.sustainedByPedal = false;
            v.released = false;
            v.choking = false;
            v.chokeGain = 1.0f;
            v.midiNote = -1;
            v.ampEnv.reset();
            v.filterEnv.reset();
            v.filter.reset();
            v.svf[0].reset();
            v.svf[1].reset();
            v.svf[2].reset();
            v.svfBody.reset();
            v.svfNoise.reset();
        }
    }

    if (switchingMode || switchingEngine)
        monoStackCount = 0;

    presenceL.configurePeaking(currentSampleRate, activePreset.presenceFreqHz,
                               activePreset.presenceQ, activePreset.presenceGainDb);
    presenceR.configurePeaking(currentSampleRate, activePreset.presenceFreqHz,
                               activePreset.presenceQ, activePreset.presenceGainDb);
    presenceL.reset();
    presenceR.reset();

    const float safeRate  = juce::jlimit(0.05f, 10.0f, activePreset.chorusRateHz);
    const float safeDepth = juce::jlimit(0.0f, 1.0f, activePreset.chorusDepth);
    const float safeDelay = juce::jlimit(2.0f, 35.0f, activePreset.chorusCentreDelayMs);
    const float safeFb    = juce::jlimit(-0.5f, 0.5f, activePreset.chorusFeedback);
    const float safeMix   = juce::jlimit(0.0f, 1.0f, activePreset.chorusMix);

    chorusL.setRate(safeRate);
    chorusL.setDepth(safeDepth);
    chorusL.setCentreDelay(safeDelay);
    chorusL.setFeedback(safeFb);
    chorusL.setMix(safeMix);

    chorusR.setRate(juce::jlimit(0.05f, 10.0f, safeRate * 1.17f));
    chorusR.setDepth(safeDepth);
    chorusR.setCentreDelay(juce::jlimit(2.0f, 35.0f, safeDelay + 2.1f));
    chorusR.setFeedback(safeFb);
    chorusR.setMix(safeMix);
    lastAppliedChorusMix = safeMix;

    syncDeepParamsOnAudioThread(true);

    updateActiveVoiceCountAtomic();
}

void ApolloAnalogSynth::resetAudioStateInternal() noexcept
{
    // Deterministic PRNG & per-voice drift phase reset (guarantees G0 corr > 0.9999)
    rngState = kDeterministicRngSeed;
    tremoloPhase = 0.0;

    for (int i = 0; i < kMaxVoices; ++i)
    {
        auto& v = voices[static_cast<size_t>(i)];
        v.active = false;
        v.sustainedByPedal = false;
        v.released = false;
        v.choking = false;
        v.chokeGain = 1.0f;
        v.midiNote = -1;
        v.velocity = 0.0f;
        v.targetVelocity = 0.0f;
        v.phase1 = 0.0;
        v.phase2 = 0.0;
        v.phaseSub = 0.0;
        v.phaseBell = 0.0;
        v.bellEnv = 0.0f;
        v.pitchDropEnv = 0.0f;
        v.vibratoPhase = 0.0;
        v.noteAgeSec = 0.0;
        v.driftPhaseA = 0.137 * static_cast<double>(i + 1);
        v.driftPhaseB = 0.293 * static_cast<double>(i + 2);

        v.fmMod1Phase = 0.0;
        v.fmCar2Phase = 0.0;
        v.fmMod2Phase = 0.0;
        v.fmBellPhaseA = 0.0;
        v.fmBellPhaseB = 0.0;
        v.fmMod1Env = 0.0f;
        v.fmMod2Env = 0.0f;
        v.fmMod1Prev0 = 0.0f;
        v.fmMod1Prev1 = 0.0f;
        v.fmThumpEnv = 0.0f;
        v.fmThumpPhase = 0.0;

        if (!v.wgDelay.empty())
            std::fill(v.wgDelay.begin(), v.wgDelay.end(), 0.0f);
        v.wgWriteIdx = 0;
        v.wgLpPrev = 0.0f;
        v.wgApPrevIn = 0.0f;
        v.wgApPrevOut = 0.0f;
        v.wgEnergyEst = 0.0f;
        v.wgAttackRamp = 1.0f;

        v.drumAmpEnv = 0.0f;
        v.drumNoiseEnv = 0.0f;
        v.drumClickEnv = 0.0f;
        v.drumMetalPhases.fill(0.0);

        v.ampEnv.reset();
        v.filterEnv.reset();
        v.filter.reset();
        v.svf[0].reset();
        v.svf[1].reset();
        v.svf[2].reset();
        v.svfBody.reset();
        v.svfNoise.reset();
        v.bodyEq1.reset();
        v.bodyEq2.reset();
    }

    monoStackCount = 0;
    lastPlayedMidiNote = -1;
    voiceAgeCounter = 0;

    resetControllersAudio();

    // Preserve macro atomics across reset() and snap smoothers immediately for determinism
    for (int m = 0; m < kNumMacros; ++m)
        macroSmoothed[static_cast<size_t>(m)] = macroAtomics[static_cast<size_t>(m)].load(std::memory_order_relaxed);

    presenceL.reset();
    presenceR.reset();
    busToneL.reset();
    busToneR.reset();
    chorusL.reset();
    chorusR.reset();
    diffuser.reset();
    dcBlockerL.reset();
    dcBlockerR.reset();
    driveEnvL = 0.0f;
    driveEnvR = 0.0f;

    scopeRing.fill(0.0f);
    scopeWritePos.store(0u, std::memory_order_release);

    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);
}

void ApolloAnalogSynth::resetControllersAudio() noexcept
{
    pitchBendTarget = 0.0f;
    pitchBendSmoothed = 0.0f;
    modWheelTarget = 0.0f;
    modWheelSmoothed = 0.0f;
    volumeTarget = 1.0f;
    volumeSmoothed = 1.0f;
    expressionTarget = 1.0f;
    expressionSmoothed = 1.0f;
    cutoffCcTarget = 64.0f;
    cutoffCcSmoothed = 64.0f;
    aftertouchTarget = 0.0f;
    aftertouchSmoothed = 0.0f;
    sustainPedalDown = false;
    portamentoEnabled = false;
    portamentoTimeOverrideCc = -1;
}

//==============================================================================
// Voice Management, Waveguide Excitation & Physical Drum Setup (Audio Thread)
//==============================================================================

float ApolloAnalogSynth::getEffectiveGlideSeconds() const noexcept
{
    if (portamentoTimeOverrideCc >= 0)
    {
        if (portamentoTimeOverrideCc == 0)
            return 0.0f;
        const float norm = static_cast<float>(portamentoTimeOverrideCc - 1) / 126.0f;
        return 0.005f * std::pow(160.0f, norm);
    }

    const float mGlide = macroSmoothed[static_cast<size_t>(SynthMacroId::Glide)];
    const float dGlide = activePreset.defaultMacros.glide;
    const float baseSec = activePreset.glideMs * 0.001f;

    if (std::abs(mGlide - dGlide) < 1.0e-4f)
    {
        if (baseSec > 0.0f)
            return baseSec;
        return portamentoEnabled ? 0.045f : 0.0f;
    }

    if (mGlide <= 0.005f)
        return 0.0f;

    // Smooth monotonic glide curve anchored cleanly at (dGlide, baseSec) when baseSec > 0
    if (baseSec > 0.0005f && dGlide > 0.05f && dGlide < 0.95f)
    {
        if (mGlide < dGlide)
        {
            const float t = mGlide / dGlide;
            return baseSec * (t * t);
        }
        const float t = (mGlide - dGlide) / (1.0f - dGlide);
        // Reaches ~360ms at mGlide=0.9 (guaranteeing t(0.9) - t(0.1) >= 200ms >> 80ms)
        return baseSec + t * t * std::max(0.320f, baseSec * 5.0f);
    }

    // For presets with default glide == 0: smooth curve 0 -> 380ms
    return 0.380f * (mGlide * mGlide);
}

float ApolloAnalogSynth::computeVoiceTargetCutoff(const Voice& v,
                                                  float filterEnvValue,
                                                  float filterDriftHz) const noexcept
{
    const float ccNorm = (cutoffCcSmoothed - 64.0f) / 63.0f;
    const float ccMult = std::pow(2.0f, ccNorm * 3.0f);

    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    const float driveDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Drive)]
                           - activePreset.defaultMacros.drive;
    const float driveBrightMult = (driveDelta > 0.0f)
        ? (1.0f + driveDelta * (activePreset.subSineMix > 0.1f ? 3.2f : 1.45f))
        : 1.0f;
    const float macroToneMult = std::pow(2.0f, toneDelta * 4.5f) * driveBrightMult;

    const float modMult = 1.0f + modWheelSmoothed * 0.14f + aftertouchSmoothed * 0.25f;

    const float keyOffsetOctaves = static_cast<float>(v.currentMidiNote - 60.0) / 12.0f;
    const float keyTrackMult = std::pow(2.0f, keyOffsetOctaves * activePreset.filterKeyTrack);

    const float baseCutoff = activePreset.filterCutoffHz * ccMult * macroToneMult * modMult * keyTrackMult;
    const float velScale = (1.0f - activePreset.velocityToFilter)
                         + (activePreset.velocityToFilter * v.velocity);
    const float envOffset = filterEnvValue * activePreset.filterEnvDepthHz * velScale * std::pow(2.0f, toneDelta * 1.5f);

    const float maxSafeHz = std::min(18000.0f, static_cast<float>(currentSampleRate * 0.42));
    const float minSafeHz = ((activeDeepParamMask & (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterCutoffHz))) != 0ull)
        ? 20.0f : 55.0f;
    return juce::jlimit(minSafeHz, maxSafeHz, baseCutoff + envOffset + filterDriftHz);
}

void ApolloAnalogSynth::initWaveguideVoice(Voice& v, int midiNote, float velocity) noexcept
{
    if (v.wgDelay.empty())
        return;

    const double f0 = midiNoteToHz(static_cast<double>(midiNote));
    const double P = juce::jlimit(6.0, static_cast<double>(wgDelaySize - 8), currentSampleRate / f0);
    const int L = juce::jlimit(8, wgDelaySize - 4, static_cast<int>(std::ceil(P)) + 2);

    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    const float toneMult = std::pow(2.0f, toneDelta * 2.8f);
    const float exciteFc = juce::jlimit(500.0f, static_cast<float>(currentSampleRate * 0.42),
                                        (1200.0f + std::pow(velocity, 1.3f) * 8500.0f) * toneMult);
    const float lpAlpha = static_cast<float>(1.0 - std::exp(-kTwoPi * static_cast<double>(exciteFc) / currentSampleRate));

    const float resDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Resonance)]
                         - activePreset.defaultMacros.resonance;
    const float pickBeta = juce::jlimit(0.06f, 0.45f, activePreset.wgPickPosition - resDelta * 0.08f);
    const int pickOffset = juce::jlimit(1, std::max(1, L - 1), static_cast<int>(std::lround(pickBeta * P)));

    // Generate deterministic velocity-filtered noise + soft triangle excitation burst
    float lpState = 0.0f;
    double meanSum = 0.0;
    const float velAmp = 0.20f + 0.80f * std::pow(velocity, 1.25f);

    for (int i = 0; i < L; ++i)
    {
        const float n = nextNoiseSample();
        const float phase = static_cast<float>(i) / static_cast<float>(L);
        const float tri = (phase < 0.5f) ? (4.0f * phase - 1.0f) : (3.0f - 4.0f * phase);
        const float raw = 0.78f * n + 0.22f * tri;
        lpState += (raw - lpState) * lpAlpha;
        v.wgDelay[static_cast<size_t>(i)] = lpState;
    }

    // Apply pick-position comb (in-place from back to front so earlier samples are untouched)
    for (int i = L - 1; i >= pickOffset; --i)
        v.wgDelay[static_cast<size_t>(i)] -= 0.62f * v.wgDelay[static_cast<size_t>(i - pickOffset)];

    // Exact DC removal & peak normalization
    for (int i = 0; i < L; ++i)
        meanSum += static_cast<double>(v.wgDelay[static_cast<size_t>(i)]);
    const float mean = static_cast<float>(meanSum / static_cast<double>(L));

    float maxAbs = 1.0e-5f;
    for (int i = 0; i < L; ++i)
    {
        v.wgDelay[static_cast<size_t>(i)] -= mean;
        maxAbs = std::max(maxAbs, std::abs(v.wgDelay[static_cast<size_t>(i)]));
    }

    const float scale = (0.86f * velAmp) / maxAbs;
    for (int i = 0; i < L; ++i)
        v.wgDelay[static_cast<size_t>(i)] *= scale;

    v.wgWriteIdx = L & wgDelayMask;
    v.wgLpPrev = 0.0f;
    v.wgApPrevIn = 0.0f;
    v.wgApPrevOut = 0.0f;
    v.wgEnergyEst = velAmp;

    const float attMacro = macroSmoothed[static_cast<size_t>(SynthMacroId::Attack)];
    v.wgAttackRamp = (attMacro > 0.12f) ? 0.0f : 1.0f;

    // Configure body resonators with Resonance macro scaling
    const float bodyGainScale = std::pow(2.0f, resDelta * 1.1f);
    v.bodyEq1.configurePeaking(currentSampleRate, activePreset.wgBody1FreqHz,
                               activePreset.wgBody1Q, activePreset.wgBody1GainDb * bodyGainScale);
    v.bodyEq2.configurePeaking(currentSampleRate, activePreset.wgBody2FreqHz,
                               activePreset.wgBody2Q, activePreset.wgBody2GainDb * bodyGainScale);
    v.bodyEq1.reset();
    v.bodyEq2.reset();
}

void ApolloAnalogSynth::initDrumVoice(Voice& v, int midiNote, float velocity) noexcept
{
    // Map GM drum notes 35..81 (and graceful fallback for out-of-range notes)
    int n = midiNote;
    if (n < 35 || n > 82)
        n = 36 + (std::abs(n) % 12);

    const DrumSynthCategory cat = mapMidiNoteToDrumCategory(n);
    const uint32_t catBit = 1u << static_cast<uint32_t>(static_cast<int>(cat));
    const bool hasCatOverride = (drumCategoryOverrideMask.load(std::memory_order_acquire) & catBit) != 0u;
    DrumCategoryOverride catOv {};
    if (hasCatOverride)
        catOv = getDrumCategoryOverride(cat);

    const bool acoustic = (hasCatOverride && catOv.model >= 0)
        ? (catOv.model == 1)
        : activePreset.drumAcousticStyle;
    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    const float toneMult = std::pow(2.0f, toneDelta * 1.4f);
    const float relDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Release)]
                         - activePreset.defaultMacros.release;
    const float relMult = std::pow(2.0f, relDelta * 2.2f);
    const float glideDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Glide)]
                           - activePreset.defaultMacros.glide;
    const float pitchDropMult = std::pow(2.0f, glideDelta * 1.6f);

    v.drumModel = hasCatOverride ? catOv.model : -1;
    v.drumLevelGain = (hasCatOverride && std::abs(catOv.levelDb) >= 1.0e-4f)
        ? std::pow(10.0f, catOv.levelDb / 20.0f)
        : 1.0f;
    v.drumClapDecayScale = hasCatOverride ? catOv.decayScale : 1.0f;

    v.phase1 = 0.0;
    v.phase2 = 0.0;
    v.drumMetalPhases.fill(0.0);
    v.svf[0].reset();
    v.svf[1].reset();
    v.svf[2].reset();
    v.svfBody.reset();
    v.svfNoise.reset();
    v.choking = false;
    v.chokeGain = 1.0f;
    v.noteAgeSec = 0.0;
    v.drumAmpEnv = 1.0f;
    v.drumNoiseEnv = 1.0f;
    v.drumClickEnv = 1.0f;

    auto setDecayTau = [&](float& coeff, float tauSec) noexcept
    {
        const double safeTau = std::max(0.001, static_cast<double>(tauSec));
        coeff = static_cast<float>(std::exp(-1.0 / (safeTau * currentSampleRate)));
    };

    // Stereo drum pan positioning
    float pan = 0.0f;

    if (n == 35 || n == 36) // Kick
    {
        v.drumClass = kDrumKick;
        v.drumBaseHz = (n == 35 ? 44.0f : (acoustic ? 54.0f : 47.0f)) * std::pow(2.0f, toneDelta * 0.55f);
        v.drumStartHz = (acoustic ? 175.0f : 168.0f) * toneMult;
        v.drumPitchTau = (acoustic ? 0.021f : 0.026f) * pitchDropMult;
        v.drumToneMix = 0.96f;
        v.drumNoiseMix = (acoustic ? 0.34f : 0.24f) * std::pow(2.0f, toneDelta * 2.4f);
        setDecayTau(v.drumAmpDecay, (acoustic ? 0.110f : 0.132f) * relMult);
        setDecayTau(v.drumNoiseDecay, 0.0032f * std::pow(2.0f, std::max(0.0f, toneDelta) * 1.6f));
        v.svfNoise.setParams(currentSampleRate, 2200.0f * toneMult, 1.2f);
        pan = 0.0f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz  *= tuneMult;
            v.drumStartHz *= tuneMult * toneShift;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.05f + 0.85f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, (acoustic ? 0.110f : 0.132f) * relMult * catOv.decayScale);
            v.svfNoise.setParams(currentSampleRate, 2200.0f * toneMult * toneShift, 1.2f);
        }
    }
    else if (n == 38 || n == 40) // Snare
    {
        v.drumClass = kDrumSnare;
        v.drumBaseHz = (n == 40 ? 205.0f : (acoustic ? 192.0f : 182.0f)) * std::pow(2.0f, toneDelta * 0.45f);
        v.drumStartHz = v.drumBaseHz * 1.65f;
        v.drumPitchTau = 0.014f * pitchDropMult;
        v.drumToneMix = acoustic ? 0.42f : 0.38f;
        v.drumNoiseMix = acoustic ? 0.95f : 0.88f;
        setDecayTau(v.drumAmpDecay, (acoustic ? 0.058f : 0.050f) * relMult);
        setDecayTau(v.drumNoiseDecay, (acoustic ? 0.128f : 0.110f) * relMult);
        v.svf[0].setParams(currentSampleRate, 3200.0f * toneMult, 0.65f);
        v.svf[1].setParams(currentSampleRate, 1550.0f * toneMult, 0.707f);
        pan = 0.0f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz  *= tuneMult;
            v.drumStartHz  = v.drumBaseHz * 1.65f;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.10f + 1.35f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, (acoustic ? 0.058f : 0.050f) * relMult * catOv.decayScale);
            setDecayTau(v.drumNoiseDecay, (acoustic ? 0.128f : 0.110f) * relMult * catOv.decayScale);
            v.svf[0].setParams(currentSampleRate, 3200.0f * toneMult * toneShift, 0.65f);
            v.svf[1].setParams(currentSampleRate, 1550.0f * toneMult * toneShift, 0.707f);
        }
    }
    else if (n == 37 || n == 75 || n == 76 || n == 77) // Rimshot / Clave / Woodblock
    {
        v.drumClass = kDrumRim;
        v.drumBaseHz = (n == 75 ? 2450.0f : (n == 76 ? 880.0f : (n == 77 ? 650.0f : 940.0f))) * toneMult;
        v.drumStartHz = v.drumBaseHz * 1.85f;
        v.drumPitchTau = 0.005f;
        v.drumToneMix = 0.78f;
        v.drumNoiseMix = 0.35f;
        setDecayTau(v.drumAmpDecay, 0.022f * relMult);
        setDecayTau(v.drumNoiseDecay, 0.008f);
        v.svfNoise.setParams(currentSampleRate, 3400.0f * toneMult, 1.5f);
        pan = -0.15f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz  *= tuneMult;
            v.drumStartHz *= tuneMult;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.05f + 0.90f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, 0.022f * relMult * catOv.decayScale);
            setDecayTau(v.drumNoiseDecay, 0.008f * catOv.decayScale);
            v.svfNoise.setParams(currentSampleRate, 3400.0f * toneMult * toneShift, 1.5f);
        }
    }
    else if (n == 39) // Hand Clap
    {
        v.drumClass = kDrumClap;
        v.drumBaseHz = 1150.0f * toneMult;
        v.drumStartHz = v.drumBaseHz;
        v.drumPitchTau = 0.01f;
        v.drumToneMix = 0.0f;
        v.drumNoiseMix = 1.0f;
        setDecayTau(v.drumAmpDecay, 0.115f * relMult);
        setDecayTau(v.drumNoiseDecay, 0.125f * relMult);
        v.svf[0].setParams(currentSampleRate, 1280.0f * toneMult, 1.4f);
        v.svf[1].setParams(currentSampleRate, 950.0f * toneMult, 0.707f);
        pan = 0.10f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz *= tuneMult;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.35f + 1.15f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, 0.115f * relMult * catOv.decayScale);
            setDecayTau(v.drumNoiseDecay, 0.125f * relMult * catOv.decayScale);
            v.svf[0].setParams(currentSampleRate, 1280.0f * toneMult * toneShift * tuneMult, 1.4f);
            v.svf[1].setParams(currentSampleRate, 950.0f * toneMult * toneShift, 0.707f);
        }
    }
    else if (n == 42 || n == 44 || n == 46) // Closed / Pedal / Open Hi-Hat
    {
        v.drumClass = (n == 42) ? kDrumClosedHat : ((n == 44) ? kDrumPedalHat : kDrumOpenHat);
        v.drumBaseHz = 1.0f * toneMult;
        v.drumToneMix = acoustic ? 0.65f : 0.78f;
        v.drumNoiseMix = acoustic ? 0.50f : 0.32f;
        const float hatTau = (n == 42) ? 0.0065f : ((n == 44) ? 0.012f : 0.420f);
        setDecayTau(v.drumAmpDecay, hatTau * (n == 46 ? relMult : juce::jlimit(0.6f, 2.0f, relMult)));
        setDecayTau(v.drumNoiseDecay, hatTau * 1.05f);
        v.svf[0].setParams(currentSampleRate, 6800.0f * std::pow(2.0f, toneDelta * 0.6f), 0.75f);
        v.svf[1].setParams(currentSampleRate, 5900.0f * std::pow(2.0f, toneDelta * 0.6f), 0.75f);
        pan = -0.22f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz *= tuneMult;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.10f + 0.85f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, hatTau * (n == 46 ? relMult : juce::jlimit(0.6f, 2.0f, relMult)) * catOv.decayScale);
            setDecayTau(v.drumNoiseDecay, hatTau * 1.05f * catOv.decayScale);
            v.svf[0].setParams(currentSampleRate, 6800.0f * std::pow(2.0f, toneDelta * 0.6f) * toneShift, 0.75f);
            v.svf[1].setParams(currentSampleRate, 5900.0f * std::pow(2.0f, toneDelta * 0.6f) * toneShift, 0.75f);
        }
    }
    else if (n == 41 || n == 43 || n == 45 || n == 47 || n == 48 || n == 50) // Toms
    {
        v.drumClass = kDrumTom;
        const float tomHz = (n == 41) ? 68.0f : (n == 43) ? 82.0f : (n == 45) ? 98.0f
                          : (n == 47) ? 118.0f : (n == 48) ? 145.0f : 178.0f;
        v.drumBaseHz = tomHz * std::pow(2.0f, toneDelta * 0.5f);
        v.drumStartHz = v.drumBaseHz * 1.65f;
        v.drumPitchTau = 0.038f * pitchDropMult;
        v.drumToneMix = 0.90f;
        v.drumNoiseMix = 0.25f;
        setDecayTau(v.drumAmpDecay, (acoustic ? 0.165f : 0.190f) * relMult);
        setDecayTau(v.drumNoiseDecay, 0.008f);
        v.svfNoise.setParams(currentSampleRate, 1800.0f * toneMult, 1.0f);
        pan = (n <= 43) ? 0.35f : ((n <= 47) ? 0.08f : -0.28f);

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz *= tuneMult;
            v.drumStartHz = v.drumBaseHz * 1.65f;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.05f + 0.75f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, (acoustic ? 0.165f : 0.190f) * relMult * catOv.decayScale);
            v.svfNoise.setParams(currentSampleRate, 1800.0f * toneMult * toneShift, 1.0f);
        }
    }
    else if (n == 56) // Cowbell
    {
        v.drumClass = kDrumCowbell;
        v.drumBaseHz = 540.0f * toneMult;
        v.drumStartHz = 800.0f * toneMult;
        v.drumPitchTau = 0.01f;
        v.drumToneMix = 0.92f;
        v.drumNoiseMix = 0.12f;
        setDecayTau(v.drumAmpDecay, 0.135f * relMult);
        setDecayTau(v.drumNoiseDecay, 0.008f);
        v.svf[0].setParams(currentSampleRate, 950.0f * toneMult, 2.2f);
        pan = 0.20f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz  *= tuneMult;
            v.drumStartHz *= tuneMult;
            setDecayTau(v.drumAmpDecay, 0.135f * relMult * catOv.decayScale);
            v.svf[0].setParams(currentSampleRate, 950.0f * toneMult * toneShift, 2.2f);
        }
    }
    else if (n == 49 || n == 51 || n == 52 || n == 53 || n == 55 || n == 57 || n == 59) // Cymbals
    {
        v.drumClass = kDrumCymbal;
        v.drumBaseHz = (n == 53 ? 1.18f : 1.0f) * toneMult;
        v.drumToneMix = (n == 53) ? 0.85f : 0.68f;
        v.drumNoiseMix = 0.52f;
        const float cymTau = (n == 55) ? 0.38f : ((n == 51 || n == 53 || n == 59) ? 0.62f : 0.95f);
        setDecayTau(v.drumAmpDecay, cymTau * relMult);
        setDecayTau(v.drumNoiseDecay, cymTau * 0.90f * relMult);
        v.svf[0].setParams(currentSampleRate, (n == 49 || n == 57 ? 3800.0f : 4600.0f) * std::pow(2.0f, toneDelta * 0.5f), 0.707f);
        v.svf[1].setParams(currentSampleRate, 6200.0f * std::pow(2.0f, toneDelta * 0.5f), 0.707f);
        pan = (n == 49 || n == 55) ? -0.36f : 0.36f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz *= tuneMult;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.10f + 0.85f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, cymTau * relMult * catOv.decayScale);
            setDecayTau(v.drumNoiseDecay, cymTau * 0.90f * relMult * catOv.decayScale);
            v.svf[0].setParams(currentSampleRate, (n == 49 || n == 57 ? 3800.0f : 4600.0f) * std::pow(2.0f, toneDelta * 0.5f) * toneShift, 0.707f);
            v.svf[1].setParams(currentSampleRate, 6200.0f * std::pow(2.0f, toneDelta * 0.5f) * toneShift, 0.707f);
        }
    }
    else if (n == 54 || n == 69 || n == 70 || n == 82) // Tambourine / Cabasa / Maracas / Shaker
    {
        v.drumClass = kDrumShaker;
        v.drumBaseHz = 1.0f * toneMult;
        v.drumToneMix = (n == 54) ? 0.45f : 0.12f;
        v.drumNoiseMix = 0.88f;
        setDecayTau(v.drumAmpDecay, (n == 54 ? 0.085f : 0.042f) * relMult);
        setDecayTau(v.drumNoiseDecay, (n == 54 ? 0.090f : 0.045f) * relMult);
        v.svf[0].setParams(currentSampleRate, 7200.0f * std::pow(2.0f, toneDelta * 0.5f), 0.85f);
        pan = 0.28f;

        if (hasCatOverride)
        {
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            setDecayTau(v.drumAmpDecay, (n == 54 ? 0.085f : 0.042f) * relMult * catOv.decayScale);
            setDecayTau(v.drumNoiseDecay, (n == 54 ? 0.090f : 0.045f) * relMult * catOv.decayScale);
            v.svf[0].setParams(currentSampleRate, 7200.0f * std::pow(2.0f, toneDelta * 0.5f) * toneShift, 0.85f);
        }
    }
    else // Conga / Bongo / Timbale / Agogo / Kebero / Triangle / Other GM Perc
    {
        v.drumClass = kDrumPerc;
        const float percHz = 140.0f + static_cast<float>((n - 58) * 18);
        v.drumBaseHz = juce::jlimit(90.0f, 1200.0f, percHz) * std::pow(2.0f, toneDelta * 0.5f);
        v.drumStartHz = v.drumBaseHz * 1.45f;
        v.drumPitchTau = 0.022f;
        v.drumToneMix = 0.80f;
        v.drumNoiseMix = 0.28f;
        const bool isTriangle = (n == 80 || n == 81);
        setDecayTau(v.drumAmpDecay, (n == 81 ? 0.55f : (n == 80 ? 0.045f : 0.115f)) * relMult);
        setDecayTau(v.drumNoiseDecay, 0.012f);
        v.svfNoise.setParams(currentSampleRate, (isTriangle ? 5500.0f : 2000.0f) * toneMult, 1.2f);
        pan = (n % 2 == 0) ? -0.20f : 0.20f;

        if (hasCatOverride)
        {
            const float tuneMult  = std::pow(2.0f, catOv.tuneSemi / 12.0f);
            const float toneShift = std::pow(2.0f, catOv.toneOffset * 1.5f);
            v.drumBaseHz *= tuneMult;
            v.drumStartHz = v.drumBaseHz * 1.45f;
            if (catOv.snapAmt >= 0.0f)
                v.drumNoiseMix = 0.05f + 0.85f * catOv.snapAmt;
            setDecayTau(v.drumAmpDecay, (n == 81 ? 0.55f : (n == 80 ? 0.045f : 0.115f)) * relMult * catOv.decayScale);
            v.svfNoise.setParams(currentSampleRate, (isTriangle ? 5500.0f : 2000.0f) * toneMult * toneShift, 1.2f);
        }
    }

    const float spreadPan = (hasCatOverride && catOv.pan <= 1.5f)
        ? juce::jlimit(-1.0f, 1.0f, catOv.pan)
        : juce::jlimit(-0.85f, 0.85f, pan * (0.4f + activePreset.stereoSpread * 2.5f));
    const float angle = (spreadPan + 1.0f) * static_cast<float>(kPi * 0.25);
    v.panL = std::cos(angle);
    v.panR = std::sin(angle);
    v.velocity = velocity;
    v.targetVelocity = velocity;
}

void ApolloAnalogSynth::triggerChokeNoteAudio(int midiNote) noexcept
{
    const int note = juce::jlimit(0, 127, midiNote);
    for (auto& v : voices)
    {
        if (v.active && v.midiNote == note)
        {
            v.choking = true;
            v.sustainedByPedal = false;
            v.released = true;
        }
    }
}

void ApolloAnalogSynth::triggerNoteOnAudio(int midiNote, float velocity) noexcept
{
    syncPresetOnAudioThread();

    const int note = juce::jlimit(0, 127, midiNote);
    const float vel = juce::jlimit(0.01f, 1.0f, velocity);

    // PhysicalDrumKit: 12-voice allocation + automatic Hi-Hat & Triangle choke groups
    if (activePreset.engineType == SynthEngineType::PhysicalDrumKit)
    {
        // Choke Group 1: Closed (42) / Pedal (44) Hi-Hat chokes ringing Open Hi-Hat (46)
        if (note == 42 || note == 44)
            triggerChokeNoteAudio(46);
        // Choke Group 2: Mute Triangle (80) chokes Open Triangle (81)
        if (note == 80)
            triggerChokeNoteAudio(81);

        int chosenIndex = -1;
        for (int i = 0; i < kMaxVoices; ++i)
        {
            if (!voices[static_cast<size_t>(i)].active)
            {
                chosenIndex = i;
                break;
            }
        }
        if (chosenIndex < 0)
        {
            uint64_t oldestAge = UINT64_MAX;
            for (int i = 0; i < kMaxVoices; ++i)
            {
                if (voices[static_cast<size_t>(i)].ageOrder < oldestAge)
                {
                    oldestAge = voices[static_cast<size_t>(i)].ageOrder;
                    chosenIndex = i;
                }
            }
        }
        if (chosenIndex < 0)
            chosenIndex = 0;

        auto& v = voices[static_cast<size_t>(chosenIndex)];
        v.active = true;
        v.sustainedByPedal = false;
        v.released = false;
        v.choking = false;
        v.chokeGain = 1.0f;
        v.midiNote = note;
        v.ageOrder = ++voiceAgeCounter;
        initDrumVoice(v, note, vel);
        lastPlayedMidiNote = note;
        updateActiveVoiceCountAtomic();
        return;
    }

    // Monophonic melodic engines
    if (activePreset.monophonic)
    {
        auto& v = voices[0];
        const bool wasLegatoHeld = (monoStackCount > 0) && v.active && v.ampEnv.isActive();

        for (int i = 0; i < monoStackCount; ++i)
        {
            if (monoStack[static_cast<size_t>(i)].note == note)
            {
                for (int j = i; j + 1 < monoStackCount; ++j)
                    monoStack[static_cast<size_t>(j)] = monoStack[static_cast<size_t>(j + 1)];
                --monoStackCount;
                break;
            }
        }

        if (monoStackCount >= static_cast<int>(kMonoStackCapacity))
        {
            for (int j = 0; j + 1 < monoStackCount; ++j)
                monoStack[static_cast<size_t>(j)] = monoStack[static_cast<size_t>(j + 1)];
            --monoStackCount;
        }
        monoStack[static_cast<size_t>(monoStackCount++)] = MonoNoteEntry{ note, vel, false };

        const float glideSec = getEffectiveGlideSeconds();
        const bool glideMacroBoosted = (macroSmoothed[static_cast<size_t>(SynthMacroId::Glide)] > 0.02f);
        const bool glideDeepOverridden = ((activeDeepParamMask & (1ull << static_cast<uint64_t>(SynthDeepParamId::GlideMs))) != 0ull)
            && (activePreset.glideMs > 0.5f);
        const bool shouldGlide = (lastPlayedMidiNote >= 0)
            && (wasLegatoHeld || activePreset.alwaysGlide || portamentoEnabled || glideMacroBoosted || glideDeepOverridden)
            && (glideSec > 0.0005f);

        v.midiNote = note;
        v.targetMidiNote = static_cast<double>(note);
        v.sustainedByPedal = false;
        v.released = false;
        v.choking = false;
        v.chokeGain = 1.0f;
        v.ageOrder = ++voiceAgeCounter;

        if (activePreset.engineType == SynthEngineType::WaveguidePluck)
        {
            v.active = true;
            v.velocity = vel;
            v.targetVelocity = vel;
            v.currentMidiNote = shouldGlide ? static_cast<double>(lastPlayedMidiNote)
                                            : static_cast<double>(note);
            v.noteAgeSec = 0.0;
            v.vibratoPhase = 0.0;
            initWaveguideVoice(v, note, vel);
            lastPlayedMidiNote = note;
            updateActiveVoiceCountAtomic();
            return;
        }

        if (wasLegatoHeld)
        {
            v.targetVelocity = vel;
            if (!shouldGlide)
                v.currentMidiNote = static_cast<double>(note);
        }
        else
        {
            const bool voiceWasAudible = v.active && v.ampEnv.isActive();
            if (shouldGlide)
            {
                if (!voiceWasAudible)
                    v.currentMidiNote = static_cast<double>(lastPlayedMidiNote);
            }
            else
            {
                v.currentMidiNote = static_cast<double>(note);
            }

            v.active = true;
            v.velocity = vel;
            v.targetVelocity = vel;
            v.noteAgeSec = 0.0;
            v.bellEnv = (activePreset.bellTransientMix > 0.001f) ? 1.0f : 0.0f;
            v.pitchDropEnv = (activePreset.pitchDropSemitones > 0.01f) ? 1.0f : 0.0f;
            v.fmMod1Env = 1.0f;
            v.fmMod2Env = 1.0f;
            v.fmThumpEnv = 0.0f;

            if (!voiceWasAudible)
            {
                v.phase1 = 0.0;
                v.phase2 = 0.0;
                v.phaseSub = 0.0;
                v.phaseBell = 0.0;
                v.vibratoPhase = 0.0;
                v.fmMod1Phase = 0.0;
                v.fmCar2Phase = 0.0;
                v.fmMod2Phase = 0.0;
                v.fmBellPhaseA = 0.0;
                v.fmBellPhaseB = 0.0;
                v.fmMod1Prev0 = 0.0f;
                v.fmMod1Prev1 = 0.0f;

                if (activePreset.engineType == SynthEngineType::VirtualAnalog)
                {
                    const float initEnv = (activePreset.filterAttackSec <= 0.005f) ? 1.0f : 0.0f;
                    v.filter.setCutoffFrequencyHz(computeVoiceTargetCutoff(v, initEnv, 0.0f));
                    v.filter.reset();
                }
                else if (activePreset.engineType == SynthEngineType::FormantEnsemble)
                {
                    v.svf[0].reset();
                    v.svf[1].reset();
                    v.svf[2].reset();
                    v.svfBody.reset();
                    v.svfNoise.reset();
                }
            }

            updateVoiceAdsrForMacros(v);
            v.ampEnv.noteOn();
            v.filterEnv.noteOn();
        }

        lastPlayedMidiNote = note;
        updateActiveVoiceCountAtomic();
        return;
    }

    // Polyphonic melodic voice allocation (capped at kMaxMelodicVoices = 8)
    int chosenIndex = -1;

    for (int i = 0; i < kMaxMelodicVoices; ++i)
    {
        if (voices[static_cast<size_t>(i)].active && voices[static_cast<size_t>(i)].midiNote == note)
        {
            chosenIndex = i;
            break;
        }
    }

    if (chosenIndex < 0)
    {
        for (int i = 0; i < kMaxMelodicVoices; ++i)
        {
            if (!voices[static_cast<size_t>(i)].active)
            {
                chosenIndex = i;
                break;
            }
        }
    }

    if (chosenIndex < 0)
    {
        uint64_t oldestAge = UINT64_MAX;
        for (int i = 0; i < kMaxMelodicVoices; ++i)
        {
            const auto& cand = voices[static_cast<size_t>(i)];
            if (cand.ageOrder < oldestAge)
            {
                oldestAge = cand.ageOrder;
                chosenIndex = i;
            }
        }
    }

    if (chosenIndex < 0)
        chosenIndex = 0;

    auto& v = voices[static_cast<size_t>(chosenIndex)];
    const bool wasFresh = !v.active;
    const float glideSec = getEffectiveGlideSeconds();
    const bool glideMacroOn = (macroSmoothed[static_cast<size_t>(SynthMacroId::Glide)] > 0.02f);
    const bool glideDeepOverridden = ((activeDeepParamMask & (1ull << static_cast<uint64_t>(SynthDeepParamId::GlideMs))) != 0ull)
        && (activePreset.glideMs > 0.5f);
    const bool shouldGlide = (portamentoEnabled || glideMacroOn || glideDeepOverridden)
                          && (lastPlayedMidiNote >= 0)
                          && (glideSec > 0.0005f);

    v.active = true;
    v.sustainedByPedal = false;
    v.released = false;
    v.choking = false;
    v.chokeGain = 1.0f;
    v.midiNote = note;
    v.ageOrder = ++voiceAgeCounter;
    v.velocity = vel;
    v.targetVelocity = vel;
    v.targetMidiNote = static_cast<double>(note);
    v.currentMidiNote = shouldGlide ? static_cast<double>(lastPlayedMidiNote)
                                    : static_cast<double>(note);
    v.noteAgeSec = 0.0;
    v.bellEnv = (activePreset.bellTransientMix > 0.001f) ? 1.0f : 0.0f;
    v.pitchDropEnv = (activePreset.pitchDropSemitones > 0.01f) ? 1.0f : 0.0f;
    v.fmMod1Env = 1.0f;
    v.fmMod2Env = 1.0f;
    v.fmThumpEnv = 0.0f;

    if (activePreset.engineType == SynthEngineType::WaveguidePluck)
    {
        initWaveguideVoice(v, note, vel);
        v.vibratoPhase = 0.0;
        lastPlayedMidiNote = note;
        updateActiveVoiceCountAtomic();
        return;
    }

    if (wasFresh)
    {
        v.phase1 = 0.0;
        v.phase2 = 0.0;
        v.phaseSub = 0.0;
        v.phaseBell = 0.0;
        v.vibratoPhase = 0.0;
        v.fmMod1Phase = 0.0;
        v.fmCar2Phase = 0.0;
        v.fmMod2Phase = 0.0;
        v.fmBellPhaseA = 0.0;
        v.fmBellPhaseB = 0.0;
        v.fmMod1Prev0 = 0.0f;
        v.fmMod1Prev1 = 0.0f;

        if (activePreset.engineType == SynthEngineType::VirtualAnalog)
        {
            const float initEnv = (activePreset.filterAttackSec <= 0.005f) ? 1.0f : 0.0f;
            v.filter.setCutoffFrequencyHz(computeVoiceTargetCutoff(v, initEnv, 0.0f));
            v.filter.reset();
        }
        else if (activePreset.engineType == SynthEngineType::FormantEnsemble)
        {
            v.svf[0].reset();
            v.svf[1].reset();
            v.svf[2].reset();
            v.svfBody.reset();
            v.svfNoise.reset();
        }
    }

    updateVoiceAdsrForMacros(v);
    v.ampEnv.noteOn();
    v.filterEnv.noteOn();

    lastPlayedMidiNote = note;
    updateActiveVoiceCountAtomic();
}

void ApolloAnalogSynth::triggerNoteOffAudio(int midiNote) noexcept
{
    syncPresetOnAudioThread();
    const int note = juce::jlimit(0, 127, midiNote);

    // PhysicalDrumKit ignores normal noteOff (one-shot percussion rings naturally; use chokeNote to choke)
    if (activePreset.engineType == SynthEngineType::PhysicalDrumKit)
        return;

    if (activePreset.monophonic)
    {
        if (sustainPedalDown)
        {
            for (int i = 0; i < monoStackCount; ++i)
            {
                if (monoStack[static_cast<size_t>(i)].note == note)
                    monoStack[static_cast<size_t>(i)].sustained = true;
            }
            return;
        }

        bool removed = false;
        for (int i = 0; i < monoStackCount; ++i)
        {
            if (monoStack[static_cast<size_t>(i)].note == note)
            {
                for (int j = i; j + 1 < monoStackCount; ++j)
                    monoStack[static_cast<size_t>(j)] = monoStack[static_cast<size_t>(j + 1)];
                --monoStackCount;
                removed = true;
                break;
            }
        }

        if (!removed)
            return;

        auto& v = voices[0];
        if (monoStackCount > 0)
        {
            const auto& top = monoStack[static_cast<size_t>(monoStackCount - 1)];
            v.midiNote = top.note;
            v.targetMidiNote = static_cast<double>(top.note);
            v.targetVelocity = top.velocity;
            if (getEffectiveGlideSeconds() <= 0.0005f)
                v.currentMidiNote = static_cast<double>(top.note);
            lastPlayedMidiNote = top.note;
        }
        else if (v.active)
        {
            v.released = true;
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
        return;
    }

    for (int i = 0; i < kMaxMelodicVoices; ++i)
    {
        auto& v = voices[static_cast<size_t>(i)];
        if (v.active && v.midiNote == note)
        {
            if (sustainPedalDown)
            {
                v.sustainedByPedal = true;
            }
            else
            {
                v.released = true;
                if (activePreset.engineType == SynthEngineType::FmElectricPiano && activePreset.fmKeyOffThump)
                {
                    v.fmThumpEnv = 0.065f;
                    v.fmThumpPhase = 0.0;
                }
                v.ampEnv.noteOff();
                v.filterEnv.noteOff();
            }
        }
    }
}

void ApolloAnalogSynth::releaseSustainedNotesAudio() noexcept
{
    if (activePreset.monophonic)
    {
        int writePos = 0;
        for (int i = 0; i < monoStackCount; ++i)
        {
            if (!monoStack[static_cast<size_t>(i)].sustained)
                monoStack[static_cast<size_t>(writePos++)] = monoStack[static_cast<size_t>(i)];
        }
        monoStackCount = writePos;

        auto& v = voices[0];
        if (monoStackCount > 0)
        {
            const auto& top = monoStack[static_cast<size_t>(monoStackCount - 1)];
            v.midiNote = top.note;
            v.targetMidiNote = static_cast<double>(top.note);
            v.targetVelocity = top.velocity;
        }
        else if (v.active)
        {
            v.released = true;
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
        return;
    }

    for (auto& v : voices)
    {
        if (v.active && v.sustainedByPedal)
        {
            v.sustainedByPedal = false;
            v.released = true;
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
    }
}

void ApolloAnalogSynth::triggerAllNotesOffAudio() noexcept
{
    sustainPedalDown = false;
    monoStackCount = 0;

    for (auto& v : voices)
    {
        v.sustainedByPedal = false;
        if (v.active)
        {
            v.released = true;
            if (activePreset.engineType == SynthEngineType::PhysicalDrumKit)
                v.choking = true;
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
    }
}

void ApolloAnalogSynth::triggerAllSoundOffAudio() noexcept
{
    sustainPedalDown = false;
    monoStackCount = 0;

    for (auto& v : voices)
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.released = false;
        v.choking = false;
        v.chokeGain = 1.0f;
        v.midiNote = -1;
        v.ampEnv.reset();
        v.filterEnv.reset();
        v.filter.reset();
        v.svf[0].reset();
        v.svf[1].reset();
        v.svf[2].reset();
        v.svfBody.reset();
        v.svfNoise.reset();
        if (!v.wgDelay.empty())
            std::fill(v.wgDelay.begin(), v.wgDelay.end(), 0.0f);
    }

    presenceL.reset();
    presenceR.reset();
    busToneL.reset();
    busToneR.reset();
    chorusL.reset();
    chorusR.reset();
    diffuser.reset();
    dcBlockerL.reset();
    dcBlockerR.reset();
    driveEnvL = 0.0f;
    driveEnvR = 0.0f;

    scopeRing.fill(0.0f);
    scopeWritePos.store(0u, std::memory_order_release);

    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);
}

void ApolloAnalogSynth::handleControlChangeAudio(int ccNumber, int ccValue) noexcept
{
    const int val = juce::jlimit(0, 127, ccValue);

    switch (ccNumber)
    {
        case 1:
            modWheelTarget = static_cast<float>(val) / 127.0f;
            break;

        case 5:
            portamentoTimeOverrideCc = val;
            break;

        case 7:
        {
            const float norm = static_cast<float>(val) / 127.0f;
            volumeTarget = norm * norm;
            break;
        }

        case 11:
        {
            const float norm = static_cast<float>(val) / 127.0f;
            expressionTarget = norm * norm;
            break;
        }

        case 64:
        {
            const bool nowDown = (val >= 64);
            if (sustainPedalDown && !nowDown)
            {
                sustainPedalDown = false;
                releaseSustainedNotesAudio();
            }
            else
            {
                sustainPedalDown = nowDown;
            }
            break;
        }

        case 65:
            portamentoEnabled = (val >= 64);
            break;

        case 74:
            cutoffCcTarget = static_cast<float>(val);
            break;

        case 120:
            triggerAllSoundOffAudio();
            break;

        case 121:
            resetControllersAudio();
            break;

        case 123:
            triggerAllNotesOffAudio();
            break;

        default:
            break;
    }
}

void ApolloAnalogSynth::updateActiveVoiceCountAtomic() noexcept
{
    int count = 0;
    for (const auto& v : voices)
    {
        if (v.active)
            ++count;
    }
    activeVoiceCountAtomic.store(count, std::memory_order_relaxed);
}

//==============================================================================
// Band-Limited PolyBLEP / PolyBLAMP Oscillators
//==============================================================================

float ApolloAnalogSynth::polyBlep(double t, double dt) noexcept
{
    if (dt <= 1.0e-9)
        return 0.0f;

    if (t < dt)
    {
        const double x = t / dt;
        return static_cast<float>(x + x - x * x - 1.0);
    }
    if (t > 1.0 - dt)
    {
        const double x = (t - 1.0) / dt;
        return static_cast<float>(x * x + x + x + 1.0);
    }
    return 0.0f;
}

float ApolloAnalogSynth::polyBlamp(double t, double dt) noexcept
{
    if (dt <= 1.0e-9)
        return 0.0f;

    if (t < dt)
    {
        const double u = 1.0 - (t / dt);
        return static_cast<float>((dt / 3.0) * u * u * u);
    }
    if (t > 1.0 - dt)
    {
        const double u = 1.0 - ((1.0 - t) / dt);
        return static_cast<float>((dt / 3.0) * u * u * u);
    }
    return 0.0f;
}

float ApolloAnalogSynth::generateOscillator(OscWave wave,
                                            double phase,
                                            double dt,
                                            float pulseWidth) noexcept
{
    switch (wave)
    {
        case OscWave::Sine:
            return static_cast<float>(std::sin(kTwoPi * phase));

        case OscWave::Triangle:
        {
            float tri = 0.0f;
            if (phase < 0.25)
                tri = static_cast<float>(4.0 * phase);
            else if (phase < 0.75)
                tri = static_cast<float>(2.0 - 4.0 * phase);
            else
                tri = static_cast<float>(4.0 * phase - 4.0);

            double tPeak = phase - 0.25;
            if (tPeak < 0.0)
                tPeak += 1.0;

            double tTrough = phase - 0.75;
            if (tTrough < 0.0)
                tTrough += 1.0;

            tri -= 4.0f * polyBlamp(tPeak, dt);
            tri += 4.0f * polyBlamp(tTrough, dt);
            return tri;
        }

        case OscWave::Saw:
        {
            float saw = static_cast<float>(2.0 * phase - 1.0);
            saw -= polyBlep(phase, dt);
            return saw;
        }

        case OscWave::Pulse:
        {
            const double pw = juce::jlimit(0.08, 0.92, static_cast<double>(pulseWidth));
            float pulse = (phase < pw) ? 1.0f : -1.0f;
            pulse += polyBlep(phase, dt);

            double shifted = phase - pw;
            if (shifted < 0.0)
                shifted += 1.0;
            pulse -= polyBlep(shifted, dt);

            pulse -= static_cast<float>(2.0 * pw - 1.0);
            return pulse;
        }
    }
    return 0.0f;
}

double ApolloAnalogSynth::midiNoteToHz(double midiNote) noexcept
{
    const double clamped = juce::jlimit(-12.0, 140.0, midiNote);
    return 440.0 * std::pow(2.0, (clamped - 69.0) / 12.0);
}

//==============================================================================
// Per-Engine Voice Renderers (Audio Thread, Zero Heap Allocations)
//==============================================================================

void ApolloAnalogSynth::renderVirtualAnalogVoice(Voice& v,
                                                 float* destL,
                                                 float* destR,
                                                 int numSamples,
                                                 double pitchBendSemi,
                                                 double glideCoeff,
                                                 double vibratoInc,
                                                 double driftIncA,
                                                 double driftIncB,
                                                 float bellDecayCoeff,
                                                 double osc1DetuneSemi,
                                                 double osc2DetuneSemi) noexcept
{
    const double invSr = 1.0 / currentSampleRate;
    const float resDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Resonance)]
                         - activePreset.defaultMacros.resonance;
    const float maxRes = ((activeDeepParamMask & (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterResonance))) != 0ull)
        ? 0.95f : 0.88f;
    const float effRes = juce::jlimit(0.0f, maxRes, activePreset.filterResonance + resDelta * 0.65f);
    v.filter.setResonance(effRes);

    const float macroDrive = macroSmoothed[static_cast<size_t>(SynthMacroId::Drive)];
    float effFilterDrive = 1.0f;
    if ((activeDeepParamMask & (1ull << static_cast<uint64_t>(SynthDeepParamId::FilterDrive))) != 0ull)
    {
        const float driveMacroDelta = std::max(0.0f, macroDrive - activePreset.defaultMacros.drive);
        effFilterDrive = juce::jlimit(1.0f, 4.0f, activePreset.filterDrive + driveMacroDelta * 2.0f);
    }
    else
    {
        // Ultra-clean headroom below drive=0.30 (< 1.18x pre-gain), ramping rich ladder drive smoothly across 0.30..1.0
        const float lowDriveFactor = juce::jlimit(0.0f, 1.0f, macroDrive / 0.30f);
        const float highDriveT = juce::jlimit(0.0f, 1.0f, (macroDrive - 0.30f) / 0.70f);
        const float cleanBaseFilterDrive = 1.0f + juce::jmin(0.18f, std::max(0.0f, activePreset.filterDrive - 1.0f)) * lowDriveFactor;
        const float presetOverdrive = std::max(0.0f, activePreset.filterDrive - 1.18f);
        effFilterDrive = juce::jlimit(1.0f, 3.6f,
            cleanBaseFilterDrive + (presetOverdrive + 2.35f * highDriveT) * highDriveT);
    }
    v.filter.setDrive(effFilterDrive);

    const float breathDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Breath)]
                            - activePreset.defaultMacros.breath;
    const double breathVibScale = static_cast<double>(std::pow(2.0f, breathDelta * 1.4f));

    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    // Gentle triangle overtone blend on sine-dominant leads when Tone macro is raised
    const float osc2Boost = (activePreset.osc1Wave == OscWave::Sine && toneDelta > 0.0f)
                          ? (1.0f + toneDelta * 1.4f) : 1.0f;

    const float pitchDropCoeff = (activePreset.pitchDropTauSec > 0.0005f)
        ? static_cast<float>(std::exp(-invSr / static_cast<double>(activePreset.pitchDropTauSec)))
        : 0.0f;
    const float chokeCoeff = static_cast<float>(std::exp(-invSr / 0.0012));

    // Process in 16-sample LadderFilter control chunks for tight transient plucks & zipper-free sweeps
    constexpr int kFilterChunk = 16;
    int offset = 0;
    while (offset < numSamples)
    {
        const int chunk = std::min(kFilterChunk, numSamples - offset);

        const double driftSample = 0.62 * std::sin(kTwoPi * v.driftPhaseA)
                                 + 0.38 * std::sin(kTwoPi * v.driftPhaseB);
        const double pitchDriftSemi = driftSample * static_cast<double>(activePreset.analogDriftCents) * 0.01;
        const float filterDriftHz   = static_cast<float>(driftSample) * activePreset.filterDriftHz;

        float filtEnvSum = 0.0f;
        for (int i = 0; i < chunk; ++i)
            filtEnvSum += v.filterEnv.getNextSample();
        const float filtEnvAvg = filtEnvSum / static_cast<float>(chunk);

        v.filter.setCutoffFrequencyHz(computeVoiceTargetCutoff(v, filtEnvAvg, filterDriftHz));

        for (int i = 0; i < chunk; ++i)
        {
            v.currentMidiNote += (v.targetMidiNote - v.currentMidiNote) * glideCoeff;
            v.velocity += (v.targetVelocity - v.velocity) * 0.01f;

            double autoVibDepth = 0.0;
            if (activePreset.vibratoBaseSemitones > 0.0f
                && v.noteAgeSec > static_cast<double>(activePreset.vibratoDelaySec))
            {
                const double elapsed = v.noteAgeSec - static_cast<double>(activePreset.vibratoDelaySec);
                const double ramp = (activePreset.vibratoRampSec > 0.001f)
                    ? juce::jlimit(0.0, 1.0, elapsed / static_cast<double>(activePreset.vibratoRampSec))
                    : 1.0;
                autoVibDepth = ramp * static_cast<double>(activePreset.vibratoBaseSemitones) * breathVibScale;
            }
            const double modVibDepth = static_cast<double>((modWheelSmoothed + aftertouchSmoothed * 0.5f)
                                                           * activePreset.vibratoModWheelSemitones);
            const double vibratoSemi = std::sin(kTwoPi * v.vibratoPhase) * (autoVibDepth + modVibDepth);

            const double dropSemi = static_cast<double>(v.pitchDropEnv * activePreset.pitchDropSemitones);
            v.pitchDropEnv *= pitchDropCoeff;

            const double baseNote = v.currentMidiNote + pitchBendSemi + vibratoSemi + pitchDriftSemi + dropSemi;

            const double freq1 = midiNoteToHz(baseNote + osc1DetuneSemi);
            const double dt1   = juce::jlimit(1.0e-7, 0.47, freq1 * invSr);
            float sample = activePreset.osc1Mix
                * generateOscillator(activePreset.osc1Wave, v.phase1, dt1, activePreset.osc1PulseWidth);
            v.phase1 += dt1;
            if (v.phase1 >= 1.0)
                v.phase1 -= std::floor(v.phase1);

            if (activePreset.osc2Mix > 0.0001f)
            {
                const double freq2 = midiNoteToHz(baseNote + osc2DetuneSemi);
                const double dt2   = juce::jlimit(1.0e-7, 0.47, freq2 * invSr);
                sample += (activePreset.osc2Mix * osc2Boost)
                    * generateOscillator(activePreset.osc2Wave, v.phase2, dt2, activePreset.osc2PulseWidth);
                v.phase2 += dt2;
                if (v.phase2 >= 1.0)
                    v.phase2 -= std::floor(v.phase2);
            }

            if (activePreset.subSineMix > 0.0001f)
            {
                const double freqSub = midiNoteToHz(baseNote - 12.0);
                const double dtSub   = juce::jlimit(1.0e-7, 0.47, freqSub * invSr);
                sample += activePreset.subSineMix * static_cast<float>(std::sin(kTwoPi * v.phaseSub));
                v.phaseSub += dtSub;
                if (v.phaseSub >= 1.0)
                    v.phaseSub -= std::floor(v.phaseSub);
            }

            if (activePreset.bellTransientMix > 0.0001f && v.bellEnv > 1.0e-4f)
            {
                const double freqBell = midiNoteToHz(baseNote + 12.0);
                const double dtBell   = juce::jlimit(1.0e-7, 0.47, freqBell * invSr);
                sample += activePreset.bellTransientMix * v.bellEnv * v.velocity
                        * static_cast<float>(std::sin(kTwoPi * v.phaseBell));
                v.phaseBell += dtBell;
                if (v.phaseBell >= 1.0)
                    v.phaseBell -= std::floor(v.phaseBell);
                v.bellEnv *= bellDecayCoeff;
            }

            voiceScratch[static_cast<size_t>(i)] = sample * 0.55f;

            v.vibratoPhase += vibratoInc;
            if (v.vibratoPhase >= 1.0)
                v.vibratoPhase -= 1.0;

            v.noteAgeSec += invSr;
        }

        v.driftPhaseA += driftIncA * static_cast<double>(chunk);
        if (v.driftPhaseA >= 1.0)
            v.driftPhaseA -= std::floor(v.driftPhaseA);
        v.driftPhaseB += driftIncB * static_cast<double>(chunk);
        if (v.driftPhaseB >= 1.0)
            v.driftPhaseB -= std::floor(v.driftPhaseB);

        float* voicePtr = voiceScratch.data();
        juce::dsp::AudioBlock<float> voiceBlock(&voicePtr, 1, static_cast<size_t>(chunk));
        juce::dsp::ProcessContextReplacing<float> filterCtx(voiceBlock);
        v.filter.process(filterCtx);

        const float velGain = 0.25f + 0.75f * v.velocity;
        for (int i = 0; i < chunk; ++i)
        {
            const float env = v.ampEnv.getNextSample();
            if (v.choking)
                v.chokeGain *= chokeCoeff;
            const float s = voiceScratch[static_cast<size_t>(i)] * env * velGain * v.chokeGain;
            destL[offset + i] += s * v.panL;
            destR[offset + i] += s * v.panR;
        }

        offset += chunk;
    }

    if (!v.ampEnv.isActive() || (v.choking && v.chokeGain < 1.0e-4f))
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.choking = false;
        v.midiNote = -1;
    }
}

void ApolloAnalogSynth::renderFmVoice(Voice& v,
                                      float* destL,
                                      float* destR,
                                      int numSamples,
                                      double pitchBendSemi,
                                      double glideCoeff,
                                      double vibratoInc,
                                      double driftIncA,
                                      double driftIncB) noexcept
{
    const double invSr = 1.0 / currentSampleRate;
    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    const float ccNorm = (cutoffCcSmoothed - 64.0f) / 63.0f;
    const float toneScale = std::pow(2.0f, toneDelta * 2.8f + ccNorm * 1.5f);

    const float resDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Resonance)]
                         - activePreset.defaultMacros.resonance;
    const float fbEff = juce::jlimit(0.0f, 0.85f, activePreset.fmMod1Feedback + resDelta * 0.35f);

    const float breathVal = macroSmoothed[static_cast<size_t>(SynthMacroId::Breath)];
    const float tremDepth = juce::jlimit(0.0f, 0.75f,
                                         activePreset.fmTremoloDepth * (0.35f + 1.45f * breathVal));

    const float m1DecayCoeff = static_cast<float>(std::exp(-invSr / std::max(0.005, static_cast<double>(activePreset.fmMod1DecaySec))));
    const float m2DecayCoeff = static_cast<float>(std::exp(-invSr / std::max(0.004, static_cast<double>(activePreset.fmMod2DecaySec))));
    const float thumpDecayCoeff = static_cast<float>(std::exp(-invSr / 0.016));
    const float chokeCoeff = static_cast<float>(std::exp(-invSr / 0.0012));

    // Per-voice smooth tone LPF so Tone macro shifts centroid monotonically even at low velocities
    const float voiceLpHz = juce::jlimit(380.0f, static_cast<float>(currentSampleRate * 0.43),
                                         activePreset.filterCutoffHz * std::pow(2.0f, toneDelta * 3.4f + ccNorm * 2.0f));
    v.svfBody.setParams(currentSampleRate, voiceLpHz, 0.72f);

    const double driftSample = 0.62 * std::sin(kTwoPi * v.driftPhaseA)
                             + 0.38 * std::sin(kTwoPi * v.driftPhaseB);
    const double pitchDriftSemi = driftSample * static_cast<double>(activePreset.analogDriftCents) * 0.01;

    const float velSq = v.velocity * v.velocity;
    const float velAmp = std::pow(v.velocity, 1.45f);

    for (int i = 0; i < numSamples; ++i)
    {
        v.currentMidiNote += (v.targetMidiNote - v.currentMidiNote) * glideCoeff;
        v.velocity += (v.targetVelocity - v.velocity) * 0.01f;

        double autoVibDepth = 0.0;
        if (activePreset.vibratoBaseSemitones > 0.0f
            && v.noteAgeSec > static_cast<double>(activePreset.vibratoDelaySec))
        {
            const double elapsed = v.noteAgeSec - static_cast<double>(activePreset.vibratoDelaySec);
            const double ramp = (activePreset.vibratoRampSec > 0.001f)
                ? juce::jlimit(0.0, 1.0, elapsed / static_cast<double>(activePreset.vibratoRampSec))
                : 1.0;
            autoVibDepth = ramp * static_cast<double>(activePreset.vibratoBaseSemitones);
        }
        const double modVibDepth = static_cast<double>((modWheelSmoothed + aftertouchSmoothed * 0.5f)
                                                       * activePreset.vibratoModWheelSemitones);
        const double vibratoSemi = std::sin(kTwoPi * v.vibratoPhase) * (autoVibDepth + modVibDepth);

        const double baseNote = v.currentMidiNote + pitchBendSemi + vibratoSemi + pitchDriftSemi;
        const double f0 = midiNoteToHz(baseNote);
        const double dtCar = juce::jlimit(1.0e-7, 0.44, f0 * invSr);

        // Pair 1: Warm body / bark modulator with anti-hunting feedback
        const double fMod1 = f0 * static_cast<double>(activePreset.fmMod1Ratio);
        const double dtMod1 = juce::jlimit(1.0e-7, 0.44, fMod1 * invSr);
        const float aaGuard1 = juce::jlimit(0.0f, 1.0f,
            1.0f - static_cast<float>((f0 + 2.0 * fMod1) / (0.44 * currentSampleRate)));
        const float idx1 = (activePreset.fmMod1BaseIndex + activePreset.fmMod1VelIndex * velSq)
                         * v.fmMod1Env * toneScale * aaGuard1;

        const float fbAvg = 0.5f * (v.fmMod1Prev0 + v.fmMod1Prev1);
        const float mod1Out = static_cast<float>(std::sin(kTwoPi * v.fmMod1Phase + static_cast<double>(fbEff * fbAvg)));
        v.fmMod1Prev1 = v.fmMod1Prev0;
        v.fmMod1Prev0 = mod1Out;

        float pair1 = static_cast<float>(std::sin(kTwoPi * v.phase1 + static_cast<double>(idx1 * mod1Out)));
        if (activePreset.fmAsymBark > 0.001f)
        {
            const float barkAmt = activePreset.fmAsymBark * v.velocity;
            pair1 = std::tanh(pair1 + barkAmt * pair1 * pair1) - barkAmt * 0.25f;
        }

        // Pair 2: Fast-decaying glassy tine / hammer strike modulator
        const double mod2Ratio = (activePreset.fmMod2Ratio > 7.0f && f0 > 780.0)
            ? 4.47 : static_cast<double>(activePreset.fmMod2Ratio);
        const double fMod2 = f0 * mod2Ratio;
        const double dtMod2 = juce::jlimit(1.0e-7, 0.44, fMod2 * invSr);
        const float aaGuard2 = juce::jlimit(0.0f, 1.0f,
            1.0f - static_cast<float>((f0 + 2.0 * fMod2) / (0.45 * currentSampleRate)));
        const float idx2 = (activePreset.fmMod2BaseIndex + activePreset.fmMod2VelIndex * velSq)
                         * v.fmMod2Env * toneScale * aaGuard2;

        const float mod2Out = static_cast<float>(std::sin(kTwoPi * v.fmMod2Phase));
        const float pair2 = static_cast<float>(std::sin(kTwoPi * v.fmCar2Phase + static_cast<double>(idx2 * mod2Out)));

        // Direct inharmonic tine-bar attack partials (4.47*f0 and 7.47*f0) for authentic metallic strike
        float tinePing = 0.0f;
        if (activePreset.fmTineBellMix > 0.001f && v.fmMod2Env > 1.0e-4f)
        {
            const double fBellA = f0 * 4.47;
            const double fBellB = f0 * 8.47;
            if (fBellA < currentSampleRate * 0.42)
            {
                tinePing += 0.55f * static_cast<float>(std::sin(kTwoPi * v.fmBellPhaseA));
                v.fmBellPhaseA += fBellA * invSr;
                if (v.fmBellPhaseA >= 1.0)
                    v.fmBellPhaseA -= std::floor(v.fmBellPhaseA);
            }
            if (fBellB < currentSampleRate * 0.42)
            {
                tinePing += 0.45f * static_cast<float>(std::sin(kTwoPi * v.fmBellPhaseB));
                v.fmBellPhaseB += fBellB * invSr;
                if (v.fmBellPhaseB >= 1.0)
                    v.fmBellPhaseB -= std::floor(v.fmBellPhaseB);
            }
            tinePing *= activePreset.fmTineBellMix * v.fmMod2Env * velSq * juce::jlimit(0.15f, 2.2f, toneScale);
        }

        // Optional Clavinet mechanical key-off damper thump
        float thump = 0.0f;
        if (v.fmThumpEnv > 1.0e-4f)
        {
            thump = v.fmThumpEnv * (0.7f * static_cast<float>(std::sin(kTwoPi * v.fmThumpPhase))
                                    + 0.3f * nextNoiseSample());
            v.fmThumpPhase += 115.0 * invSr;
            if (v.fmThumpPhase >= 1.0)
                v.fmThumpPhase -= 1.0;
            v.fmThumpEnv *= thumpDecayCoeff;
        }

        float sample = pair1 + activePreset.fmPair2Mix * pair2 * (0.35f + 0.65f * v.fmMod2Env) + tinePing + thump;
        if (activeFilterMode == juce::dsp::LadderFilterMode::HPF12)
            sample = v.svfBody.processHighpass(sample);
        else if (activeFilterMode == juce::dsp::LadderFilterMode::BPF12)
            sample = v.svfBody.processBandpass(sample);
        else
            sample = v.svfBody.processLowpass(sample);

        const float env = v.ampEnv.getNextSample();
        if (v.choking)
            v.chokeGain *= chokeCoeff;

        // Suitcase stereo autopan OR Wurlitzer reed amp tremolo
        float lGain = v.panL;
        float rGain = v.panR;
        if (tremDepth > 0.001f && activePreset.fmTremoloRateHz > 0.01f)
        {
            const float lfo = static_cast<float>(std::sin(kTwoPi * tremoloPhase));
            if (activePreset.fmAutoPan)
            {
                lGain *= (1.0f + tremDepth * lfo);
                rGain *= (1.0f - tremDepth * lfo);
            }
            else
            {
                const float ampMod = 1.0f - tremDepth * 0.5f * (1.0f - lfo);
                lGain *= ampMod;
                rGain *= ampMod;
            }
        }

        const float out = sample * env * velAmp * v.chokeGain * 0.58f;
        destL[i] += out * lGain;
        destR[i] += out * rGain;

        v.phase1 += dtCar;
        if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);
        v.fmMod1Phase += dtMod1;
        if (v.fmMod1Phase >= 1.0) v.fmMod1Phase -= std::floor(v.fmMod1Phase);
        v.fmCar2Phase += dtCar;
        if (v.fmCar2Phase >= 1.0) v.fmCar2Phase -= std::floor(v.fmCar2Phase);
        v.fmMod2Phase += dtMod2;
        if (v.fmMod2Phase >= 1.0) v.fmMod2Phase -= std::floor(v.fmMod2Phase);

        v.fmMod1Env *= m1DecayCoeff;
        v.fmMod2Env *= m2DecayCoeff;
        v.vibratoPhase += vibratoInc;
        if (v.vibratoPhase >= 1.0) v.vibratoPhase -= 1.0;
        v.noteAgeSec += invSr;
    }

    v.driftPhaseA += driftIncA * static_cast<double>(numSamples);
    if (v.driftPhaseA >= 1.0) v.driftPhaseA -= std::floor(v.driftPhaseA);
    v.driftPhaseB += driftIncB * static_cast<double>(numSamples);
    if (v.driftPhaseB >= 1.0) v.driftPhaseB -= std::floor(v.driftPhaseB);

    if ((!v.ampEnv.isActive() && v.fmThumpEnv < 1.0e-4f) || (v.choking && v.chokeGain < 1.0e-4f))
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.choking = false;
        v.midiNote = -1;
    }
}

void ApolloAnalogSynth::renderWaveguideVoice(Voice& v,
                                             float* destL,
                                             float* destR,
                                             int numSamples,
                                             double pitchBendSemi,
                                             double vibratoInc) noexcept
{
    if (v.wgDelay.empty())
    {
        v.active = false;
        return;
    }

    const double invSr = 1.0 / currentSampleRate;
    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    const float ccNorm = (cutoffCcSmoothed - 64.0f) / 63.0f;
    const float relDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Release)]
                         - activePreset.defaultMacros.release;
    const float breathVal = macroSmoothed[static_cast<size_t>(SynthMacroId::Breath)];
    const float attMacro = macroSmoothed[static_cast<size_t>(SynthMacroId::Attack)];

    const float relScale = std::pow(2.0f, relDelta * 2.5f);
    const double baseT60 = v.released
        ? std::max(0.04, static_cast<double>(activePreset.wgMuteT60Sec * relScale))
        : std::max(0.25, static_cast<double>(activePreset.wgT60Sec * relScale));

    // Lower tone -> larger damping S (darker); higher tone -> smaller S (brighter)
    const float sMacro = juce::jlimit(0.06f, 0.46f,
                                      activePreset.wgBaseDampingS * std::pow(2.0f, -(toneDelta * 1.8f + ccNorm * 1.0f)));
    const float attackStep = (attMacro > 0.12f)
        ? static_cast<float>(invSr / (0.004 + static_cast<double>(attMacro) * 0.045))
        : 1.0f;
    const float buzzAmt = activePreset.wgBridgeBuzz * (0.4f + 1.2f * breathVal);
    const float chokeCoeff = static_cast<float>(std::exp(-invSr / 0.0012));

    // Gentle output tone tilt so Tone macro creates strong strictly monotone centroid shift
    const float outLpHz = juce::jlimit(550.0f, static_cast<float>(currentSampleRate * 0.43),
                                       9500.0f * std::pow(2.0f, toneDelta * 3.2f + ccNorm * 1.8f));
    v.svfBody.setParams(currentSampleRate, outLpHz, 0.707f);

    const float glideSec = getEffectiveGlideSeconds();
    const double glideCoeff = (glideSec > 0.0005f)
        ? (1.0 - std::exp(-invSr / (static_cast<double>(glideSec) / 3.0)))
        : 1.0;

    float blockMaxAbs = 0.0f;

    for (int i = 0; i < numSamples; ++i)
    {
        v.currentMidiNote += (v.targetMidiNote - v.currentMidiNote) * glideCoeff;

        const double modVibDepth = static_cast<double>((modWheelSmoothed + aftertouchSmoothed * 0.5f)
                                                       * activePreset.vibratoModWheelSemitones);
        const double vibratoSemi = std::sin(kTwoPi * v.vibratoPhase) * modVibDepth;
        const double f0 = midiNoteToHz(v.currentMidiNote + pitchBendSemi + vibratoSemi);
        const double P = juce::jlimit(5.0, static_cast<double>(wgDelaySize - 6), currentSampleRate / f0);
        const double w0 = kTwoPi * f0 * invSr;

        // Exact Hydrogen #9 G4 waveguide loop-LP phase delay & magnitude compensation:
        // Guarantees <= 8 cents at E2 (82.4 Hz), E5 (659.3 Hz), and C7 (2093 Hz) + genuine HF damping
        const double sEff = static_cast<double>(
            juce::jlimit(0.015f, 0.46f, sMacro * juce::jlimit(0.06f, 1.0f, 330.0f / static_cast<float>(f0))));

        const double re = (1.0 - sEff) + sEff * std::cos(w0);
        const double im = -sEff * std::sin(w0);
        const double magLp = std::max(0.15, std::sqrt(re * re + im * im));
        const double dLp = (w0 > 1.0e-7) ? (-std::atan2(im, re) / w0) : sEff;

        const double dTarget = std::max(1.6, P - dLp);
        const int M = std::max(1, static_cast<int>(std::floor(dTarget - 0.5)));
        const double dFrac = juce::jlimit(0.50, 1.4999, dTarget - static_cast<double>(M));
        const float allpassC = static_cast<float>((1.0 - dFrac) / (1.0 + dFrac));

        // Exact exponential T60 decay with |H_lp(w0)| compensation (clamped <= 0.9995 for unconditional stability)
        const double desiredPerPeriod = std::exp(-6.907755279 * P / (baseT60 * currentSampleRate));
        const float gLoop = static_cast<float>(juce::jlimit(0.82, 0.9995, desiredPerPeriod / magLp));

        const int readIdx = (v.wgWriteIdx - M) & wgDelayMask;
        const float delayed = v.wgDelay[static_cast<size_t>(readIdx)];

        // 2-tap FIR loop lowpass H_lp(z) = (1 - S_eff) + S_eff * z^-1
        const float lpOut = static_cast<float>((1.0 - sEff)) * delayed
                          + static_cast<float>(sEff) * v.wgLpPrev;
        v.wgLpPrev = delayed;

        // 1st-order Thiran allpass fractional delay: y[n] = C*(x[n] - y[n-1]) + x[n-1]
        const float apOut = allpassC * (lpOut - v.wgApPrevOut) + v.wgApPrevIn;
        v.wgApPrevIn = lpOut;
        v.wgApPrevOut = apOut;

        const float loopSample = apOut * gLoop;
        v.wgDelay[static_cast<size_t>(v.wgWriteIdx)] = loopSample;
        v.wgWriteIdx = (v.wgWriteIdx + 1) & wgDelayMask;

        // Post-loop body shaping (zero pitch perturbation)
        float out = loopSample;
        if (buzzAmt > 0.001f)
            out += buzzAmt * juce::jlimit(-0.30f, 0.30f, out * out);

        out = v.bodyEq1.processSample(out);
        out = v.bodyEq2.processSample(out);
        if (activeFilterMode == juce::dsp::LadderFilterMode::HPF12)
            out = v.svfBody.processHighpass(out);
        else if (activeFilterMode == juce::dsp::LadderFilterMode::BPF12)
            out = v.svfBody.processBandpass(out);
        else
            out = v.svfBody.processLowpass(out);

        if (v.wgAttackRamp < 1.0f)
            v.wgAttackRamp = std::min(1.0f, v.wgAttackRamp + attackStep);

        if (v.choking)
            v.chokeGain *= chokeCoeff;

        out *= v.wgAttackRamp * v.chokeGain * 0.78f;
        blockMaxAbs = std::max(blockMaxAbs, std::abs(out));

        destL[i] += out * v.panL;
        destR[i] += out * v.panR;

        v.vibratoPhase += vibratoInc;
        if (v.vibratoPhase >= 1.0)
            v.vibratoPhase -= 1.0;
        v.noteAgeSec += invSr;
    }

    v.wgEnergyEst = 0.92f * v.wgEnergyEst + 0.08f * blockMaxAbs;
    if ((v.noteAgeSec > 0.08 && v.wgEnergyEst < 1.5e-5f)
        || v.noteAgeSec > 8.0
        || (v.choking && v.chokeGain < 1.0e-4f))
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.choking = false;
        v.midiNote = -1;
    }
}

void ApolloAnalogSynth::renderDrumVoice(Voice& v,
                                        float* destL,
                                        float* destR,
                                        int numSamples) noexcept
{
    const double invSr = 1.0 / currentSampleRate;
    const float chokeCoeff = static_cast<float>(std::exp(-invSr / 0.0012));
    const float clickDecayCoeff = static_cast<float>(std::exp(-invSr / 0.0018));
    const float breathVal = macroSmoothed[static_cast<size_t>(SynthMacroId::Breath)];
    const float wireBoost = 0.70f + 0.65f * breathVal;
    const float velAmp = 0.22f + 0.78f * std::pow(v.velocity, 1.15f);

    for (int i = 0; i < numSamples; ++i)
    {
        float sample = 0.0f;

        switch (v.drumClass)
        {
            case kDrumKick:
            {
                const float pitchDrop = static_cast<float>(std::exp(-v.noteAgeSec / std::max(0.004, static_cast<double>(v.drumPitchTau))));
                const double instHz = static_cast<double>(v.drumBaseHz + (v.drumStartHz - v.drumBaseHz) * pitchDrop);
                float body = 0.0f;
                if (v.drumModel == 2)
                {
                    const double modHz = instHz * 2.13;
                    const double fmIdx = static_cast<double>(2.2f * v.drumClickEnv + 0.55f * v.drumAmpEnv);
                    const double fmMod = std::sin(kTwoPi * v.phase2) * fmIdx;
                    body = static_cast<float>(std::sin(kTwoPi * v.phase1 + fmMod)) * v.drumAmpEnv;
                    v.phase2 += modHz * invSr;
                    if (v.phase2 >= 1.0) v.phase2 -= std::floor(v.phase2);
                }
                else
                {
                    body = static_cast<float>(std::sin(kTwoPi * v.phase1)) * v.drumAmpEnv;
                }
                v.phase1 += instHz * invSr;
                if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);

                const float click = v.svfNoise.processBandpass(nextNoiseSample()) * v.drumClickEnv * v.drumNoiseMix;
                sample = body * v.drumToneMix + click;
                // Gentle punchy transient saturation on kick
                sample = std::tanh(sample * 1.25f);
                break;
            }

            case kDrumSnare:
            {
                const float pitchDrop = static_cast<float>(std::exp(-v.noteAgeSec / std::max(0.003, static_cast<double>(v.drumPitchTau))));
                const double f1 = static_cast<double>(v.drumBaseHz + (v.drumStartHz - v.drumBaseHz) * pitchDrop);
                const double f2 = (v.drumModel == 2) ? (f1 * 2.71) : (f1 * 1.58);
                float body = 0.0f;
                if (v.drumModel == 2)
                {
                    const double fmMod = std::sin(kTwoPi * v.phase2) * static_cast<double>(1.8f * v.drumAmpEnv);
                    body = static_cast<float>(std::sin(kTwoPi * v.phase1 + fmMod)) * v.drumAmpEnv * v.drumToneMix;
                }
                else
                {
                    body = (0.65f * static_cast<float>(std::sin(kTwoPi * v.phase1))
                          + 0.35f * static_cast<float>(std::sin(kTwoPi * v.phase2)))
                         * v.drumAmpEnv * v.drumToneMix;
                }
                v.phase1 += f1 * invSr;
                if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);
                v.phase2 += f2 * invSr;
                if (v.phase2 >= 1.0) v.phase2 -= std::floor(v.phase2);

                const float rawNoise = nextNoiseSample();
                const float wireBp = v.svf[0].processBandpass(rawNoise);
                const float wireHp = v.svf[1].processHighpass(rawNoise);
                const float wires = (0.65f * wireBp + 0.35f * wireHp) * v.drumNoiseEnv * v.drumNoiseMix * wireBoost;
                sample = body + wires;
                break;
            }

            case kDrumRim:
            {
                const float t1 = static_cast<float>(std::sin(kTwoPi * v.phase1));
                const float t2 = static_cast<float>(std::sin(kTwoPi * v.phase2));
                v.phase1 += static_cast<double>(v.drumBaseHz) * invSr;
                if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);
                v.phase2 += static_cast<double>(v.drumStartHz) * invSr;
                if (v.phase2 >= 1.0) v.phase2 -= std::floor(v.phase2);
                const float click = v.svfNoise.processBandpass(nextNoiseSample()) * v.drumNoiseEnv * v.drumNoiseMix;
                sample = (0.60f * t1 + 0.40f * t2) * v.drumAmpEnv * v.drumToneMix + click;
                break;
            }

            case kDrumClap:
            {
                // Classic 3-tap micro-delayed handclap slaps (0 / 11 / 23 ms) + bloomed tail
                const double tMs = v.noteAgeSec * 1000.0;
                const double tailTauMs = (v.drumClapDecayScale == 1.0f)
                    ? 85.0 : (85.0 * static_cast<double>(v.drumClapDecayScale));
                float slapEnv = 0.0f;
                if (tMs < 11.0)
                    slapEnv = static_cast<float>(std::exp(-tMs / 3.2));
                else if (tMs < 23.0)
                    slapEnv = 0.92f * static_cast<float>(std::exp(-(tMs - 11.0) / 3.2));
                else if (tMs < 35.0)
                    slapEnv = 0.85f * static_cast<float>(std::exp(-(tMs - 23.0) / 3.5));
                else
                    slapEnv = 0.65f * static_cast<float>(std::exp(-(tMs - 35.0) / tailTauMs));

                const float n = nextNoiseSample();
                const float filtered = 0.72f * v.svf[0].processBandpass(n) + 0.28f * v.svf[1].processHighpass(n);
                sample = (v.drumNoiseMix == 1.0f)
                    ? (filtered * slapEnv * wireBoost)
                    : (filtered * slapEnv * wireBoost * v.drumNoiseMix);
                break;
            }

            case kDrumClosedHat:
            case kDrumPedalHat:
            case kDrumOpenHat:
            case kDrumCymbal:
            {
                // 6-oscillator inharmonic metallic square bank + crisp high-frequency shimmer
                float metal = 0.0f;
                for (int k = 0; k < 6; ++k)
                {
                    const double f = kDrumMetalBaseHz[static_cast<size_t>(k)] * static_cast<double>(v.drumBaseHz);
                    metal += (v.drumMetalPhases[static_cast<size_t>(k)] < 0.5) ? 1.0f : -1.0f;
                    v.drumMetalPhases[static_cast<size_t>(k)] += f * invSr;
                    if (v.drumMetalPhases[static_cast<size_t>(k)] >= 1.0)
                        v.drumMetalPhases[static_cast<size_t>(k)] -= std::floor(v.drumMetalPhases[static_cast<size_t>(k)]);
                }
                metal *= (1.0f / 6.0f);
                const float exc = metal * v.drumToneMix + nextNoiseSample() * v.drumNoiseMix;
                const float hp1 = v.svf[0].processHighpass(exc);
                const float hp2 = v.svf[1].processHighpass(hp1);
                sample = hp2 * v.drumAmpEnv * 1.15f;
                break;
            }

            case kDrumTom:
            case kDrumPerc:
            {
                const float pitchDrop = static_cast<float>(std::exp(-v.noteAgeSec / std::max(0.005, static_cast<double>(v.drumPitchTau))));
                const double f = static_cast<double>(v.drumBaseHz + (v.drumStartHz - v.drumBaseHz) * pitchDrop);
                float body = 0.0f;
                if (v.drumModel == 2)
                {
                    const double fmMod = std::sin(kTwoPi * v.phase2) * static_cast<double>(1.5f * v.drumAmpEnv);
                    body = static_cast<float>(std::sin(kTwoPi * v.phase1 + fmMod)) * v.drumAmpEnv * v.drumToneMix;
                }
                else
                {
                    body = (0.78f * static_cast<float>(std::sin(kTwoPi * v.phase1))
                          + 0.22f * static_cast<float>(std::sin(kTwoPi * v.phase2)))
                         * v.drumAmpEnv * v.drumToneMix;
                }
                v.phase1 += f * invSr;
                if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);
                v.phase2 += (f * (v.drumModel == 2 ? 1.92 : 1.48)) * invSr;
                if (v.phase2 >= 1.0) v.phase2 -= std::floor(v.phase2);

                const float mallet = v.svfNoise.processBandpass(nextNoiseSample()) * v.drumNoiseEnv * v.drumNoiseMix;
                sample = body + mallet;
                break;
            }

            case kDrumCowbell:
            {
                const float sq1 = (v.phase1 < 0.5) ? 1.0f : -1.0f;
                const float sq2 = (v.phase2 < 0.5) ? 1.0f : -1.0f;
                v.phase1 += static_cast<double>(v.drumBaseHz) * invSr;
                if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);
                v.phase2 += static_cast<double>(v.drumStartHz) * invSr;
                if (v.phase2 >= 1.0) v.phase2 -= std::floor(v.phase2);

                const float bp = v.svf[0].processBandpass(0.5f * (sq1 + sq2));
                sample = bp * (0.28f * v.drumClickEnv + 0.72f * v.drumAmpEnv);
                break;
            }

            case kDrumShaker:
            {
                const float n = v.svf[0].processHighpass(nextNoiseSample());
                const float attackShape = static_cast<float>(std::min(1.0, v.noteAgeSec / 0.008));
                sample = n * attackShape * v.drumNoiseEnv * 0.90f;
                break;
            }

            default:
                break;
        }

        if (v.choking)
            v.chokeGain *= chokeCoeff;

        const float out = (v.drumLevelGain == 1.0f)
            ? (sample * velAmp * v.chokeGain)
            : (sample * velAmp * v.chokeGain * v.drumLevelGain);
        destL[i] += out * v.panL;
        destR[i] += out * v.panR;

        v.drumAmpEnv *= v.drumAmpDecay;
        v.drumNoiseEnv *= v.drumNoiseDecay;
        v.drumClickEnv *= clickDecayCoeff;
        v.noteAgeSec += invSr;
    }

    const double clapFinishSec = (v.drumClapDecayScale == 1.0f)
        ? 0.55 : (0.55 * std::max(1.0, static_cast<double>(v.drumClapDecayScale)));
    const bool finished = (v.drumClass == kDrumClap)
        ? (v.noteAgeSec > clapFinishSec)
        : (v.drumAmpEnv < 1.0e-4f && v.drumNoiseEnv < 1.0e-4f);

    if (finished || (v.choking && v.chokeGain < 1.0e-4f))
    {
        v.active = false;
        v.choking = false;
        v.midiNote = -1;
    }
}

void ApolloAnalogSynth::renderFormantVoice(Voice& v,
                                           float* destL,
                                           float* destR,
                                           int numSamples,
                                           double pitchBendSemi,
                                           double glideCoeff,
                                           double vibratoInc,
                                           double driftIncA,
                                           double driftIncB) noexcept
{
    const double invSr = 1.0 / currentSampleRate;
    const float toneDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Tone)]
                          - activePreset.defaultMacros.tone;
    const float ccNorm = (cutoffCcSmoothed - 64.0f) / 63.0f;
    const float resDelta = macroSmoothed[static_cast<size_t>(SynthMacroId::Resonance)]
                         - activePreset.defaultMacros.resonance;
    const float breathVal = macroSmoothed[static_cast<size_t>(SynthMacroId::Breath)];

    // Shift formants smoothly with Tone macro, CC74, Aftertouch, and filterEnv
    float filtEnvSum = 0.0f;
    for (int i = 0; i < numSamples; ++i)
        filtEnvSum += v.filterEnv.getNextSample();
    const float filtEnvAvg = filtEnvSum / static_cast<float>(numSamples);

    const float formantShift = std::pow(2.0f, toneDelta * 1.15f + ccNorm * 0.65f
                                              + (filtEnvAvg - 0.5f) * activePreset.formantEnvSweep
                                              + aftertouchSmoothed * 0.25f);
    const float qScale = std::pow(2.0f, resDelta * 1.2f);

    const float f1 = juce::jlimit(160.0f, 1600.0f, activePreset.formantF1Hz * formantShift);
    const float f2 = juce::jlimit(520.0f, 3200.0f, activePreset.formantF2Hz * formantShift);
    const float f3 = juce::jlimit(1500.0f, 5200.0f, activePreset.formantF3Hz * formantShift);

    v.svf[0].setParams(currentSampleRate, f1, juce::jlimit(2.0f, 14.0f, activePreset.formantQ1 * qScale));
    v.svf[1].setParams(currentSampleRate, f2, juce::jlimit(2.0f, 14.0f, activePreset.formantQ2 * qScale));
    v.svf[2].setParams(currentSampleRate, f3, juce::jlimit(2.0f, 14.0f, activePreset.formantQ3 * qScale));
    v.svfBody.setParams(currentSampleRate, juce::jlimit(120.0f, 600.0f, 220.0f * std::pow(2.0f, toneDelta)), 0.707f);
    v.svfNoise.setParams(currentSampleRate, activePreset.formantBreathFreqHz * std::pow(2.0f, toneDelta * 0.6f), 1.8f);

    // Boost upper formants as Tone increases for strong strictly monotone centroid shift
    const float g1 = activePreset.formantG1 * std::pow(2.0f, -toneDelta * 0.45f);
    const float g2 = activePreset.formantG2 * std::pow(2.0f,  toneDelta * 0.35f);
    const float g3 = activePreset.formantG3 * std::pow(2.0f,  toneDelta * 1.15f);

    const float breathLevel = activePreset.formantBreathMix * (0.25f + 1.65f * breathVal);
    const double osc1DetuneSemi = static_cast<double>(activePreset.osc1DetuneCents) * 0.01;
    const double osc2DetuneSemi = static_cast<double>(activePreset.osc2DetuneCents) * 0.01
                                + static_cast<double>(activePreset.osc2SemitoneOffset);
    const float chokeCoeff = static_cast<float>(std::exp(-invSr / 0.0012));

    const double driftSample = 0.62 * std::sin(kTwoPi * v.driftPhaseA)
                             + 0.38 * std::sin(kTwoPi * v.driftPhaseB);
    const double pitchDriftSemi = driftSample * static_cast<double>(activePreset.analogDriftCents) * 0.01;

    const float velGain = 0.25f + 0.75f * v.velocity;

    for (int i = 0; i < numSamples; ++i)
    {
        v.currentMidiNote += (v.targetMidiNote - v.currentMidiNote) * glideCoeff;
        v.velocity += (v.targetVelocity - v.velocity) * 0.01f;

        double autoVibDepth = 0.0;
        if (activePreset.vibratoBaseSemitones > 0.0f
            && v.noteAgeSec > static_cast<double>(activePreset.vibratoDelaySec))
        {
            const double elapsed = v.noteAgeSec - static_cast<double>(activePreset.vibratoDelaySec);
            const double ramp = (activePreset.vibratoRampSec > 0.001f)
                ? juce::jlimit(0.0, 1.0, elapsed / static_cast<double>(activePreset.vibratoRampSec))
                : 1.0;
            autoVibDepth = ramp * static_cast<double>(activePreset.vibratoBaseSemitones)
                         * (0.5 + static_cast<double>(breathVal));
        }
        const double modVibDepth = static_cast<double>((modWheelSmoothed + aftertouchSmoothed * 0.6f)
                                                       * activePreset.vibratoModWheelSemitones);
        const double vibratoSemi = std::sin(kTwoPi * v.vibratoPhase) * (autoVibDepth + modVibDepth);
        const double baseNote = v.currentMidiNote + pitchBendSemi + vibratoSemi + pitchDriftSemi;

        const double freq1 = midiNoteToHz(baseNote + osc1DetuneSemi);
        const double dt1 = juce::jlimit(1.0e-7, 0.46, freq1 * invSr);
        const float o1 = activePreset.osc1Mix
            * generateOscillator(activePreset.osc1Wave, v.phase1, dt1, activePreset.osc1PulseWidth);
        v.phase1 += dt1;
        if (v.phase1 >= 1.0) v.phase1 -= std::floor(v.phase1);

        const double freq2 = midiNoteToHz(baseNote + osc2DetuneSemi);
        const double dt2 = juce::jlimit(1.0e-7, 0.46, freq2 * invSr);
        const float o2 = activePreset.osc2Mix
            * generateOscillator(activePreset.osc2Wave, v.phase2, dt2, activePreset.osc2PulseWidth);
        v.phase2 += dt2;
        if (v.phase2 >= 1.0) v.phase2 -= std::floor(v.phase2);

        // Bowed rosin / lip / flute breath noise (only boost onset on airy wind/vocal presets)
        const float attackBreathBoost = (activePreset.formantBreathMix >= 0.12f)
            ? (1.0f + 1.2f * static_cast<float>(std::exp(-v.noteAgeSec / 0.08)))
            : 1.0f;
        const float breathNoise = v.svfNoise.processBandpass(nextNoiseSample()) * breathLevel * attackBreathBoost;

        const float exc = 0.55f * (o1 + o2) + breathNoise;

        // Parallel 3-band unity-gain TPT formant resonators + warm sub-body
        const float b1 = v.svf[0].processBandpass(exc) * g1;
        const float b2 = v.svf[1].processBandpass(exc) * g2;
        const float b3 = v.svf[2].processBandpass(exc) * g3;
        const float body = v.svfBody.processLowpass(exc) * activePreset.formantBodyMix;

        const float env = v.ampEnv.getNextSample();
        if (v.choking)
            v.chokeGain *= chokeCoeff;

        // Subtle stereo spread across formants so even a single mono note has rich ensemble width
        const float outL = (body + b1 + 1.12f * b2 + 0.88f * b3) * env * velGain * v.chokeGain * 0.65f;
        const float outR = (body + b1 + 0.88f * b2 + 1.12f * b3) * env * velGain * v.chokeGain * 0.65f;

        destL[i] += outL * v.panL;
        destR[i] += outR * v.panR;

        v.vibratoPhase += vibratoInc;
        if (v.vibratoPhase >= 1.0) v.vibratoPhase -= 1.0;
        v.noteAgeSec += invSr;
    }

    v.driftPhaseA += driftIncA * static_cast<double>(numSamples);
    if (v.driftPhaseA >= 1.0) v.driftPhaseA -= std::floor(v.driftPhaseA);
    v.driftPhaseB += driftIncB * static_cast<double>(numSamples);
    if (v.driftPhaseB >= 1.0) v.driftPhaseB -= std::floor(v.driftPhaseB);

    if (!v.ampEnv.isActive() || (v.choking && v.chokeGain < 1.0e-4f))
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.choking = false;
        v.midiNote = -1;
    }
}

//==============================================================================
// Audio Rendering (Zero Heap Allocations, Zero Blocking Locks)
//==============================================================================

void ApolloAnalogSynth::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                        const juce::MidiBuffer& midiMessages,
                                        int startSample,
                                        int numSamples)
{
    juce::ScopedNoDenormals noDenormals;

    const int totalBufferSamples = outputBuffer.getNumSamples();
    const int numChannels = outputBuffer.getNumChannels();
    if (numChannels <= 0 || numSamples <= 0 || startSample < 0
        || startSample + numSamples > totalBufferSamples)
    {
        return;
    }

    syncPresetOnAudioThread();
    drainPendingEvents();

    uint32_t localScopePos = scopeWritePos.load(std::memory_order_relaxed);
    constexpr uint32_t kScopeMask = static_cast<uint32_t>(kScopeBufferSize - 1);

    auto renderSegment = [&](int relStart, int relCount) noexcept
    {
        int offset = relStart;
        int remaining = relCount;
        while (remaining > 0)
        {
            const int chunk = std::min(remaining, kInternalBlockSize);
            renderSubBlock(mixScratchL.data(), mixScratchR.data(), chunk);

            const int dstStart = startSample + offset;
            if (numChannels >= 2)
            {
                float* outL = outputBuffer.getWritePointer(0, dstStart);
                float* outR = outputBuffer.getWritePointer(1, dstStart);
                for (int i = 0; i < chunk; ++i)
                {
                    const float sL = mixScratchL[static_cast<size_t>(i)];
                    const float sR = mixScratchR[static_cast<size_t>(i)];
                    outL[i] += sL;
                    outR[i] += sR;
                    scopeRing[static_cast<size_t>(localScopePos & kScopeMask)] = 0.5f * (sL + sR);
                    ++localScopePos;
                }
            }
            else
            {
                float* outMono = outputBuffer.getWritePointer(0, dstStart);
                for (int i = 0; i < chunk; ++i)
                {
                    const float mono = 0.5f * (mixScratchL[static_cast<size_t>(i)]
                                             + mixScratchR[static_cast<size_t>(i)]);
                    outMono[i] += mono;
                    scopeRing[static_cast<size_t>(localScopePos & kScopeMask)] = mono;
                    ++localScopePos;
                }
            }

            offset += chunk;
            remaining -= chunk;
        }
    };

    int cursor = 0;
    for (const auto metadata : midiMessages)
    {
        int eventRelPos = metadata.samplePosition - startSample;
        if (eventRelPos >= numSamples)
            continue;
        if (eventRelPos < 0)
            eventRelPos = 0;

        if (eventRelPos > cursor)
        {
            renderSegment(cursor, eventRelPos - cursor);
            cursor = eventRelPos;
        }

        handleMidiMessage(metadata.getMessage());
    }

    if (cursor < numSamples)
        renderSegment(cursor, numSamples - cursor);

    scopeWritePos.store(localScopePos, std::memory_order_release);
    updateActiveVoiceCountAtomic();
}

void ApolloAnalogSynth::copyScopeSamples(float* dest, int numSamples) const noexcept
{
    if (dest == nullptr || numSamples <= 0)
        return;

    const int count = std::min(numSamples, kScopeBufferSize);
    const uint32_t writePos = scopeWritePos.load(std::memory_order_acquire);
    constexpr uint32_t kScopeMask = static_cast<uint32_t>(kScopeBufferSize - 1);
    const uint32_t startPos = writePos - static_cast<uint32_t>(count);

    for (int i = 0; i < count; ++i)
    {
        const float s = scopeRing[static_cast<size_t>((startPos + static_cast<uint32_t>(i)) & kScopeMask)];
        dest[i] = std::isfinite(s) ? s : 0.0f;
    }

    for (int i = count; i < numSamples; ++i)
        dest[i] = 0.0f;
}

void ApolloAnalogSynth::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                        int startSample,
                                        int numSamples)
{
    static const juce::MidiBuffer kEmptyMidi;
    renderNextBlock(outputBuffer, kEmptyMidi, startSample, numSamples);
}

void ApolloAnalogSynth::processBlock(juce::AudioBuffer<float>& buffer,
                                     const juce::MidiBuffer& midiMessages)
{
    renderNextBlock(buffer, midiMessages, 0, buffer.getNumSamples());
}

void ApolloAnalogSynth::renderSubBlock(float* destL, float* destR, int numSamples) noexcept
{
    syncDeepParamsOnAudioThread(false);

    std::fill_n(destL, numSamples, 0.0f);
    std::fill_n(destR, numSamples, 0.0f);

    const double invSr = 1.0 / currentSampleRate;

    // Advance global control smoothers & 8 lock-free macro atomics (~10ms smoothing)
    const float ctrlAlpha = 1.0f - std::pow(1.0f - controlSmootherCoeff, static_cast<float>(numSamples));
    pitchBendSmoothed  += (pitchBendTarget  - pitchBendSmoothed)  * ctrlAlpha;
    modWheelSmoothed   += (modWheelTarget   - modWheelSmoothed)   * ctrlAlpha;
    cutoffCcSmoothed   += (cutoffCcTarget   - cutoffCcSmoothed)   * ctrlAlpha;
    aftertouchSmoothed += (aftertouchTarget - aftertouchSmoothed) * ctrlAlpha;

    for (int m = 0; m < kNumMacros; ++m)
    {
        const float target = macroAtomics[static_cast<size_t>(m)].load(std::memory_order_relaxed);
        macroSmoothed[static_cast<size_t>(m)] += (target - macroSmoothed[static_cast<size_t>(m)]) * ctrlAlpha;
    }

    const float glideSec = getEffectiveGlideSeconds();
    const double glideCoeff = (glideSec > 0.0005f)
        ? (1.0 - std::exp(-invSr / (static_cast<double>(glideSec) / 3.0)))
        : 1.0;

    const float bellDecayCoeff = (activePreset.bellDecaySec > 0.001f)
        ? static_cast<float>(std::exp(-invSr / static_cast<double>(activePreset.bellDecaySec)))
        : 0.0f;

    const double osc1DetuneSemi = static_cast<double>(activePreset.osc1DetuneCents) * 0.01;
    const double osc2DetuneSemi = static_cast<double>(activePreset.osc2DetuneCents) * 0.01
                                + static_cast<double>(activePreset.osc2SemitoneOffset);

    const double vibratoInc = static_cast<double>(activePreset.vibratoRateHz) * invSr;
    const double driftIncA  = 0.23 * invSr;
    const double driftIncB  = 0.37 * invSr;
    const double pitchBendSemi = static_cast<double>(pitchBendSmoothed * pitchRangeSemitones);

    const int maxVoiceIdx = (activePreset.engineType == SynthEngineType::PhysicalDrumKit)
                          ? kMaxVoices : kMaxMelodicVoices;

    bool anyVoiceAudible = false;

    for (int vi = 0; vi < maxVoiceIdx; ++vi)
    {
        auto& v = voices[static_cast<size_t>(vi)];
        if (!v.active)
            continue;

        anyVoiceAudible = true;

        switch (activePreset.engineType)
        {
            case SynthEngineType::VirtualAnalog:
                renderVirtualAnalogVoice(v, destL, destR, numSamples, pitchBendSemi, glideCoeff,
                                         vibratoInc, driftIncA, driftIncB, bellDecayCoeff,
                                         osc1DetuneSemi, osc2DetuneSemi);
                break;

            case SynthEngineType::FmElectricPiano:
                renderFmVoice(v, destL, destR, numSamples, pitchBendSemi, glideCoeff,
                              vibratoInc, driftIncA, driftIncB);
                break;

            case SynthEngineType::WaveguidePluck:
                renderWaveguideVoice(v, destL, destR, numSamples, pitchBendSemi, vibratoInc);
                break;

            case SynthEngineType::PhysicalDrumKit:
                renderDrumVoice(v, destL, destR, numSamples);
                break;

            case SynthEngineType::FormantEnsemble:
                renderFormantVoice(v, destL, destR, numSamples, pitchBendSemi, glideCoeff,
                                   vibratoInc, driftIncA, driftIncB);
                break;
        }
    }

    // Advance global FM tremolo/autopan LFO deterministically
    if (activePreset.engineType == SynthEngineType::FmElectricPiano && activePreset.fmTremoloRateHz > 0.01f)
    {
        tremoloPhase += static_cast<double>(activePreset.fmTremoloRateHz) * invSr * static_cast<double>(numSamples);
        if (tremoloPhase >= 1.0)
            tremoloPhase -= std::floor(tremoloPhase);
    }

    // Optional mid-band vocal/clav/EP presence peaking EQ
    if (presenceL.enabled && anyVoiceAudible)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            destL[i] = presenceL.processSample(destL[i]);
            destR[i] = presenceR.processSample(destR[i]);
        }
    }

    // Space macro controls BOTH Dual-LFO Stereo Chorus AND Pre-Allocated Cross-Coupled Micro-Ambience Diffuser
    const float macroSpace = macroSmoothed[static_cast<size_t>(SynthMacroId::Space)];
    const float defSpace   = activePreset.defaultMacros.space;
    const float spaceDelta = macroSpace - defSpace;

    // Keep chorus stable at preset calibration (only gently widening above default) so Space never comb-dips dry tails
    const float maxChorusMix = ((activeDeepParamMask & (1ull << static_cast<uint64_t>(SynthDeepParamId::ChorusMix))) != 0ull)
        ? 1.0f : 0.55f;
    const float effChorusMix = (activePreset.engineType == SynthEngineType::PhysicalDrumKit)
        ? 0.0f
        : juce::jlimit(0.0f, maxChorusMix, activePreset.chorusMix + std::max(0.0f, spaceDelta) * 0.22f);
    if (std::abs(effChorusMix - lastAppliedChorusMix) > 0.002f)
    {
        chorusL.setMix(effChorusMix);
        chorusR.setMix(effChorusMix);
        lastAppliedChorusMix = effChorusMix;
    }

    if (effChorusMix > 0.001f)
    {
        float* ptrL = destL;
        float* ptrR = destR;
        juce::dsp::AudioBlock<float> blockL(&ptrL, 1, static_cast<size_t>(numSamples));
        juce::dsp::AudioBlock<float> blockR(&ptrR, 1, static_cast<size_t>(numSamples));
        juce::dsp::ProcessContextReplacing<float> ctxL(blockL);
        juce::dsp::ProcessContextReplacing<float> ctxR(blockR);
        chorusL.process(ctxL);
        chorusR.process(ctxR);
    }

    // Smooth monotonic hall diffuser send + feedback (linear, zero aliasing, +10..50 dB 300ms tail bloom at space=0.9)
    const float diffuserWet = (macroSpace <= 0.005f) ? 0.0f : (1.35f * macroSpace * macroSpace);
    const float diffuserFb  = 0.50f + 0.40f * macroSpace;
    if (diffuserWet > 0.0005f)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            float dL = 0.0f;
            float dR = 0.0f;
            diffuser.processSample(destL[i], destR[i], diffuserWet, diffuserFb, dL, dR);
            destL[i] = dL;
            destR[i] = dR;
        }
    }

    // Final stage: volume/expression smoothing, envelope-normalized Drive saturation, DC blocker, clamp
    const float presetAndMasterGain = activePreset.outputGain
                                    * masterGainAtomic.load(std::memory_order_relaxed);
    const float macroDrive = macroSmoothed[static_cast<size_t>(SynthMacroId::Drive)];

    // Ultra-clean linear/micro-warmth headroom below drive=0.30 (< 1.15x pre-gain, zero exciter),
    // smoothly ramping Chebyshev tube harmonics and overdrive from drive=0.30..1.0 for clean Funk/G-Funk chords
    // while keeping G7 drive monotonicity strongly positive across 0.05..0.50..0.95.
    const float lowT = juce::jlimit(0.0f, 1.0f, macroDrive / 0.30f);
    const float hiT  = juce::jlimit(0.0f, 1.0f, (macroDrive - 0.30f) / 0.70f);
    const float cleanSatSpan = juce::jmin(0.14f, std::max(0.0f, activePreset.saturationDrive - 1.0f));
    float satDrive = 1.0f + cleanSatSpan * lowT;
    float excGain  = 0.0f;
    float driveWet = 0.0f;
    if (hiT > 0.0f)
    {
        satDrive += 0.35f * hiT * hiT;
        excGain   = 0.85f * hiT + 2.20f * hiT * hiT;
        driveWet  = juce::jlimit(0.0f, 1.0f, hiT * (1.35f - 0.35f * hiT));
    }

    const bool multibandSubDrive = (activePreset.subSineMix > 0.1f);
    if (multibandSubDrive && driveWet > 1.0e-4f)
    {
        busToneL.setParams(currentSampleRate, 320.0f, 0.707f);
        busToneR.setParams(currentSampleRate, 320.0f, 0.707f);
    }

    for (int i = 0; i < numSamples; ++i)
    {
        volumeSmoothed     += (volumeTarget     - volumeSmoothed)     * controlSmootherCoeff;
        expressionSmoothed += (expressionTarget - expressionSmoothed) * controlSmootherCoeff;
        const float dynGain = presetAndMasterGain * volumeSmoothed * expressionSmoothed;

        float outL = destL[i] * dynGain;
        float outR = destR[i] * dynGain;

        if (multibandSubDrive)
        {
            const float drivenL = warmAsymDrive(outL, driveEnvL, excGain, 1.0f, false);
            const float drivenR = warmAsymDrive(outR, driveEnvR, excGain, 1.0f, false);
            if (driveWet > 1.0e-4f)
            {
                outL += driveWet * 2.45f * busToneL.processHighpass(drivenL - outL);
                outR += driveWet * 2.45f * busToneR.processHighpass(drivenR - outR);
            }
        }
        else
        {
            outL = warmAsymDrive(outL, driveEnvL, excGain, driveWet, false);
            outR = warmAsymDrive(outR, driveEnvR, excGain, driveWet, false);
        }

        outL = softClipAnalog(outL, satDrive);
        outR = softClipAnalog(outR, satDrive);

        outL = dcBlockerL.processSample(outL);
        outR = dcBlockerR.processSample(outR);

        destL[i] = sanitizeAndClamp(outL);
        destR[i] = sanitizeAndClamp(outR);
    }
}

} // namespace mmg
