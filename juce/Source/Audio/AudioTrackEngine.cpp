/*
  ==============================================================================

    AudioTrackEngine.cpp

    Implementation of Apollo's decoupled, headless-testable linear Audio Track
    engine (playback, per-track DSP, multi-track 24-bit WAV recording, and
    sample-accurate audio-thread metronome click).

  ==============================================================================
*/

#include "AudioTrackEngine.h"

#include "Processors/EQProcessor.h"
#include "Processors/CompressorProcessor.h"
#include "Processors/ReverbProcessor.h"
#include "Processors/DelayProcessor.h"
#include "Processors/SaturationProcessor.h"
#include "Processors/LimiterProcessor.h"
#include "Processors/GainProcessor.h"
#include "Processors/PanProcessor.h"
#include "Processors/MSProcessor.h"
#include "Processors/ClipperProcessor.h"
#include "Processors/TransientShaperProcessor.h"
#include "Processors/MultibandProcessor.h"

#include <juce_dsp/juce_dsp.h>
#include <algorithm>
#include <cmath>
#include <limits>

namespace mmg
{

namespace
{
constexpr double kSqrt2 = 1.4142135623730950488;
constexpr double kInvSqrt2 = 0.7071067811865475244;

bool detectVocalTrackHint(const juce::String& trackName)
{
    const auto lower = trackName.toLowerCase();
    return lower.contains("vocal")
        || lower.contains("vox")
        || lower.contains("voice")
        || lower.contains("sing")
        || lower.contains("lead")
        || lower.contains("mic");
}

juce::String sanitizeFilenameToken(const juce::String& raw)
{
    juce::String out;
    for (int i = 0; i < raw.length(); ++i)
    {
        const auto c = raw[i];
        if (juce::CharacterFunctions::isLetterOrDigit(c) || c == '-' || c == '_')
            out << c;
        else if (c == ' ')
            out << '_';
    }
    return out.isNotEmpty() ? out.substring(0, 32) : juce::String("AudioTrack");
}

bool canonicalPathsEqual(const juce::String& a, const juce::String& b)
{
    if (a == b)
        return true;
    if (a.isEmpty() || b.isEmpty())
        return false;
    if (juce::File::isAbsolutePath(a) && juce::File::isAbsolutePath(b))
    {
        const auto fa = juce::File(a).getFullPathName().replaceCharacter('\\', '/');
        const auto fb = juce::File(b).getFullPathName().replaceCharacter('\\', '/');
       #if JUCE_WINDOWS || JUCE_MAC
        return fa.equalsIgnoreCase(fb);
       #else
        return fa == fb;
       #endif
    }
    return false;
}

inline float catmullRomSample(const float* samples, int numSamples, double pos)
{
    if (numSamples <= 0)
        return 0.0f;

    const int i1 = static_cast<int>(std::floor(pos));
    const double frac = pos - static_cast<double>(i1);

    if (i1 < 0 || i1 >= numSamples)
        return 0.0f;

    if (frac <= 1e-7)
        return samples[i1];

    const int i0 = juce::jmax(0, i1 - 1);
    const int i2 = juce::jmin(numSamples - 1, i1 + 1);
    const int i3 = juce::jmin(numSamples - 1, i1 + 2);

    const float y0 = samples[i0];
    const float y1 = samples[i1];
    const float y2 = samples[i2];
    const float y3 = samples[i3];

    const float t = static_cast<float>(frac);
    const float t2 = t * t;
    const float t3 = t2 * t;

    return 0.5f * ((2.0f * y1)
                   + (-y0 + y2) * t
                   + (2.0f * y0 - 5.0f * y1 + 4.0f * y2 - y3) * t2
                   + (-y0 + 3.0f * y1 - 3.0f * y2 + y3) * t3);
}

inline float sanitizeGainTrimDb(float db) noexcept
{
    return std::isfinite(db) ? juce::jlimit(-24.0f, 24.0f, db) : 0.0f;
}

inline float sanitizeHpfCutoffHz(float hz) noexcept
{
    if (!std::isfinite(hz) || hz <= 0.0f)
        return 0.0f;
    return juce::jlimit(20.0f, 2000.0f, hz);
}

inline float sanitizeLpfCutoffHz(float hz) noexcept
{
    if (!std::isfinite(hz))
        return 20000.0f;
    return juce::jlimit(400.0f, 20000.0f, hz);
}

inline void sanitizeLoopletFracs(float& startFrac, float& endFrac) noexcept
{
    startFrac = std::isfinite(startFrac) ? juce::jlimit(0.0f, 0.99f, startFrac) : 0.0f;
    endFrac = std::isfinite(endFrac) ? juce::jlimit(0.01f, 1.0f, endFrac) : 1.0f;
    if (endFrac <= startFrac + 0.005f)
    {
        endFrac = juce::jmin(1.0f, startFrac + 0.01f);
        if (endFrac <= startFrac + 0.005f)
        {
            startFrac = 0.0f;
            endFrac = 1.0f;
        }
    }
}

inline bool stringMatchesDecimalInt(const juce::String& s, int value) noexcept
{
    if (s.isEmpty() || value < 0)
        return false;
    int parsed = 0;
    for (auto ptr = s.getCharPointer(); !ptr.isEmpty(); ++ptr)
    {
        const auto ch = *ptr;
        if (ch < '0' || ch > '9')
            return false;
        if (parsed > 214748364)
            return false;
        parsed = parsed * 10 + static_cast<int>(ch - '0');
    }
    return parsed == value;
}

// Lightweight stereo SVF low-pass filter processor for per-track "filter" inserts
class AudioTrackFilterProcessor : public Audio::ProcessorBase
{
public:
    AudioTrackFilterProcessor()
        : Audio::ProcessorBase(BusesProperties()
            .withInput("Input", juce::AudioChannelSet::stereo(), true)
            .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        filter.setType(juce::dsp::StateVariableTPTFilterType::lowpass);
    }

    const juce::String getName() const override { return "Filter"; }

    void prepareToPlay(double sampleRate, int samplesPerBlock) override
    {
        currentSampleRate = (std::isfinite(sampleRate) && sampleRate >= 8000.0) ? sampleRate : 44100.0;
        preparedBlockSize = juce::jmax(64, samplesPerBlock > 0 ? samplesPerBlock : 512);
        juce::dsp::ProcessSpec spec;
        spec.sampleRate = currentSampleRate;
        spec.maximumBlockSize = static_cast<juce::uint32>(preparedBlockSize);
        spec.numChannels = 2;
        filter.prepare(spec);
        dryScratch.setSize(2, preparedBlockSize, false, true, false);
        updateFilter();
        dirty.store(false, std::memory_order_release);
        prepared = true;
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (!prepared)
            return;

        const float curMix = mix.load(std::memory_order_relaxed);
        if (curMix <= 0.001f)
            return;
        const int totalSamples = buffer.getNumSamples();
        const int numCh = juce::jmin(2, buffer.getNumChannels());
        if (totalSamples <= 0 || numCh <= 0)
            return;

        if (dirty.exchange(false, std::memory_order_acq_rel))
            updateFilter();

        const int maxChunk = juce::jmax(1, juce::jmin(preparedBlockSize,
                                                      dryScratch.getNumSamples() > 0 ? dryScratch.getNumSamples() : preparedBlockSize));
        const bool blendDry = (curMix < 0.999f)
                              && (dryScratch.getNumChannels() >= numCh)
                              && (dryScratch.getNumSamples() >= maxChunk);

        for (int offset = 0; offset < totalSamples; offset += maxChunk)
        {
            const int chunkLen = juce::jmin(maxChunk, totalSamples - offset);

            for (int ch = 0; ch < numCh; ++ch)
            {
                float* data = buffer.getWritePointer(ch, offset);
                for (int i = 0; i < chunkLen; ++i)
                {
                    if (!std::isfinite(data[i]))
                        data[i] = 0.0f;
                }
            }

            if (blendDry)
            {
                for (int ch = 0; ch < numCh; ++ch)
                    dryScratch.copyFrom(ch, 0, buffer, ch, offset, chunkLen);
            }

            auto block = juce::dsp::AudioBlock<float>(buffer)
                .getSubsetChannelBlock(0, static_cast<size_t>(numCh))
                .getSubBlock(static_cast<size_t>(offset), static_cast<size_t>(chunkLen));
            juce::dsp::ProcessContextReplacing<float> context(block);
            filter.process(context);

            bool hadNonFinite = false;
            for (int ch = 0; ch < numCh; ++ch)
            {
                float* dst = buffer.getWritePointer(ch, offset);
                for (int i = 0; i < chunkLen; ++i)
                {
                    if (!std::isfinite(dst[i]))
                    {
                        dst[i] = 0.0f;
                        hadNonFinite = true;
                    }
                }
            }
            if (hadNonFinite)
                filter.reset();

            if (blendDry)
            {
                const float dry = 1.0f - curMix;
                for (int ch = 0; ch < numCh; ++ch)
                {
                    float* dst = buffer.getWritePointer(ch, offset);
                    const float* dryPtr = dryScratch.getReadPointer(ch);
                    for (int i = 0; i < chunkLen; ++i)
                        dst[i] = dryPtr[i] * dry + dst[i] * curMix;
                }
            }
        }
    }

    void reset() override
    {
        if (prepared)
            filter.reset();
    }

    void setCutoffNormalizedOrHz(float val) noexcept
    {
        if (val > 1.5f)
        {
            cutoffIsHz.store(true, std::memory_order_relaxed);
            cutoffRawParam.store(juce::jlimit(40.0f, 18000.0f, val), std::memory_order_relaxed);
            cutoffHz.store(juce::jlimit(40.0f, 18000.0f, val), std::memory_order_relaxed);
        }
        else
        {
            const float t = juce::jlimit(0.0f, 1.0f, val);
            cutoffIsHz.store(false, std::memory_order_relaxed);
            cutoffRawParam.store(t, std::memory_order_relaxed);
            cutoffHz.store(60.0f * std::pow(300.0f, t), std::memory_order_relaxed); // 60 Hz .. 18 kHz
        }
        dirty.store(true, std::memory_order_release);
    }

    void setResonance(float res) noexcept
    {
        resonance.store(juce::jlimit(0.0f, 0.95f, res), std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    void setMix(float m) noexcept { mix.store(juce::jlimit(0.0f, 1.0f, m), std::memory_order_relaxed); }

    bool setParameterByName(const juce::String& key, float value) noexcept override
    {
        if (!std::isfinite(value))
            return false;
        if (key == "cutoff")    { setCutoffNormalizedOrHz(value); return true; }
        if (key == "resonance") { setResonance(value);            return true; }
        if (key == "mix")       { setMix(value);                  return true; }
        return false;
    }

    void writeParametersToObject(juce::DynamicObject& obj) const override
    {
        obj.setProperty("cutoff",    static_cast<double>(cutoffRawParam.load(std::memory_order_relaxed)));
        obj.setProperty("resonance", static_cast<double>(resonance.load(std::memory_order_relaxed)));
        obj.setProperty("mix",       static_cast<double>(mix.load(std::memory_order_relaxed)));
    }

private:
    void updateFilter() noexcept
    {
        const float nyquistGuard = juce::jmax(40.0f, static_cast<float>(currentSampleRate * 0.45));
        filter.setCutoffFrequency(juce::jlimit(40.0f, nyquistGuard, cutoffHz.load(std::memory_order_relaxed)));
        filter.setResonance(0.707f + resonance.load(std::memory_order_relaxed) * 6.0f);
    }

    juce::dsp::StateVariableTPTFilter<float> filter;
    juce::AudioBuffer<float> dryScratch;
    double currentSampleRate = 44100.0;
    int preparedBlockSize = 512;
    bool prepared = false;
    std::atomic<float> cutoffHz { 8000.0f };
    std::atomic<float> cutoffRawParam { 0.7f };
    std::atomic<bool> cutoffIsHz { false };
    std::atomic<float> resonance { 0.25f };
    std::atomic<float> mix { 1.0f };
    std::atomic<bool> dirty { false };
};

// Lightweight stereo Chorus processor for per-track "chorus" inserts
class AudioTrackChorusProcessor : public Audio::ProcessorBase
{
public:
    AudioTrackChorusProcessor()
        : Audio::ProcessorBase(BusesProperties()
            .withInput("Input", juce::AudioChannelSet::stereo(), true)
            .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        chorus.setCentreDelay(7.0f);
        chorus.setFeedback(0.1f);
        updateParams();
    }

    const juce::String getName() const override { return "Chorus"; }

    void prepareToPlay(double sampleRate, int samplesPerBlock) override
    {
        const double safeSr = (std::isfinite(sampleRate) && sampleRate >= 8000.0) ? sampleRate : 44100.0;
        preparedBlockSize = juce::jmax(64, samplesPerBlock > 0 ? samplesPerBlock : 512);
        juce::dsp::ProcessSpec spec;
        spec.sampleRate = safeSr;
        spec.maximumBlockSize = static_cast<juce::uint32>(preparedBlockSize);
        spec.numChannels = 2;
        chorus.prepare(spec);
        stereoScratch.setSize(2, preparedBlockSize, false, true, false);
        updateParams();
        dirty.store(false, std::memory_order_release);
        prepared = true;
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        if (!prepared || mix.load(std::memory_order_relaxed) <= 0.001f)
            return;

        const int totalSamples = buffer.getNumSamples();
        const int numCh = juce::jmin(2, buffer.getNumChannels());
        if (totalSamples <= 0 || numCh <= 0)
            return;

        if (dirty.exchange(false, std::memory_order_acq_rel))
            updateParams();

        const int maxChunk = juce::jmax(1, preparedBlockSize);

        if (numCh == 1)
        {
            if (stereoScratch.getNumChannels() < 2 || stereoScratch.getNumSamples() <= 0)
                return;
            const int monoChunk = juce::jmin(maxChunk, stereoScratch.getNumSamples());

            for (int offset = 0; offset < totalSamples; offset += monoChunk)
            {
                const int chunkLen = juce::jmin(monoChunk, totalSamples - offset);
                const float* src = buffer.getReadPointer(0, offset);
                float* dstL = stereoScratch.getWritePointer(0);
                float* dstR = stereoScratch.getWritePointer(1);
                for (int i = 0; i < chunkLen; ++i)
                {
                    const float s = std::isfinite(src[i]) ? src[i] : 0.0f;
                    dstL[i] = s;
                    dstR[i] = s;
                }

                auto subBlock = juce::dsp::AudioBlock<float>(stereoScratch)
                    .getSubBlock(0, static_cast<size_t>(chunkLen));
                juce::dsp::ProcessContextReplacing<float> context(subBlock);
                chorus.process(context);

                float* outPtr = buffer.getWritePointer(0, offset);
                const float* wetPtr = stereoScratch.getReadPointer(0);
                bool hadNonFinite = false;
                for (int i = 0; i < chunkLen; ++i)
                {
                    if (std::isfinite(wetPtr[i]))
                    {
                        outPtr[i] = wetPtr[i];
                    }
                    else
                    {
                        outPtr[i] = 0.0f;
                        hadNonFinite = true;
                    }
                }
                if (hadNonFinite)
                    chorus.reset();
            }
            return;
        }

        for (int offset = 0; offset < totalSamples; offset += maxChunk)
        {
            const int chunkLen = juce::jmin(maxChunk, totalSamples - offset);
            for (int ch = 0; ch < 2; ++ch)
            {
                float* data = buffer.getWritePointer(ch, offset);
                for (int i = 0; i < chunkLen; ++i)
                {
                    if (!std::isfinite(data[i]))
                        data[i] = 0.0f;
                }
            }

            auto block = juce::dsp::AudioBlock<float>(buffer)
                .getSubsetChannelBlock(0, 2)
                .getSubBlock(static_cast<size_t>(offset), static_cast<size_t>(chunkLen));
            juce::dsp::ProcessContextReplacing<float> context(block);
            chorus.process(context);

            bool hadNonFinite = false;
            for (int ch = 0; ch < 2; ++ch)
            {
                float* data = buffer.getWritePointer(ch, offset);
                for (int i = 0; i < chunkLen; ++i)
                {
                    if (!std::isfinite(data[i]))
                    {
                        data[i] = 0.0f;
                        hadNonFinite = true;
                    }
                }
            }
            if (hadNonFinite)
                chorus.reset();
        }
    }

    void reset() override
    {
        if (prepared)
            chorus.reset();
    }

    void setRate(float hz) noexcept
    {
        rateHz.store(juce::jlimit(0.05f, 10.0f, hz), std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    void setDepth(float d) noexcept
    {
        depth.store(juce::jlimit(0.0f, 1.0f, d), std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    void setMix(float m) noexcept
    {
        mix.store(juce::jlimit(0.0f, 1.0f, m), std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    bool setParameterByName(const juce::String& key, float value) noexcept override
    {
        if (!std::isfinite(value))
            return false;
        if (key == "rate")  { setRate(value);  return true; }
        if (key == "depth") { setDepth(value); return true; }
        if (key == "mix")   { setMix(value);   return true; }
        return false;
    }

    void writeParametersToObject(juce::DynamicObject& obj) const override
    {
        obj.setProperty("rate",  static_cast<double>(rateHz.load(std::memory_order_relaxed)));
        obj.setProperty("depth", static_cast<double>(depth.load(std::memory_order_relaxed)));
        obj.setProperty("mix",   static_cast<double>(mix.load(std::memory_order_relaxed)));
    }

private:
    void updateParams() noexcept
    {
        chorus.setRate(rateHz.load(std::memory_order_relaxed));
        chorus.setDepth(depth.load(std::memory_order_relaxed));
        chorus.setMix(mix.load(std::memory_order_relaxed));
    }

    juce::dsp::Chorus<float> chorus;
    juce::AudioBuffer<float> stereoScratch;
    int preparedBlockSize = 512;
    bool prepared = false;
    std::atomic<float> rateHz { 1.2f };
    std::atomic<float> depth { 0.45f };
    std::atomic<float> mix { 0.35f };
    std::atomic<bool> dirty { false };
};
} // namespace

//==============================================================================
// AudioClipMath (Pure Non-Destructive Clip Editing Helpers)
//==============================================================================

void AudioClipMath::clampFades(double durationSeconds,
                               double& fadeInSeconds,
                               double& fadeOutSeconds,
                               bool prioritizeFadeIn)
{
    const double safeDur = juce::jmax(0.0, durationSeconds);
    fadeInSeconds = juce::jlimit(0.0, safeDur, fadeInSeconds);
    fadeOutSeconds = juce::jlimit(0.0, safeDur, fadeOutSeconds);

    if (fadeInSeconds + fadeOutSeconds > safeDur)
    {
        if (prioritizeFadeIn)
            fadeOutSeconds = juce::jmax(0.0, safeDur - fadeInSeconds);
        else
            fadeInSeconds = juce::jmax(0.0, safeDur - fadeOutSeconds);
    }
}

void AudioClipMath::trimLeftEdge(AudioClipData& clip,
                                 double targetStartBeats,
                                 double songBpm,
                                 double maxSourceDurationSeconds,
                                 double minDurationSeconds)
{
    const double safeBpm = juce::jlimit(20.0, 320.0, songBpm > 0.0 ? songBpm : 120.0);
    const double secPerBeat = 60.0 / safeBpm;
    const double minDur = juce::jmax(0.005, minDurationSeconds);
    const double curDur = juce::jmax(minDur, clip.durationSeconds);

    const double requestedDeltaSec = (targetStartBeats - clip.startBeats) * secPerBeat;
    // Left edge cannot move earlier than startBeats == 0.0 or sourceOffsetSeconds == 0.0
    const double minDeltaSec = -juce::jmin(clip.startBeats * secPerBeat, juce::jmax(0.0, clip.sourceOffsetSeconds));
    // Left edge cannot push duration below minDur
    const double maxDeltaSec = juce::jmax(0.0, curDur - minDur);
    double clampedDeltaSec = juce::jlimit(minDeltaSec, maxDeltaSec, requestedDeltaSec);

    double newSourceOffset = juce::jmax(0.0, clip.sourceOffsetSeconds + clampedDeltaSec);
    double newDuration = juce::jmax(minDur, curDur - clampedDeltaSec);
    if (maxSourceDurationSeconds > 0.0)
        newDuration = juce::jmin(newDuration, juce::jmax(minDur, maxSourceDurationSeconds - newSourceOffset));

    clip.startBeats = juce::jmax(0.0, clip.startBeats + clampedDeltaSec / secPerBeat);
    clip.sourceOffsetSeconds = newSourceOffset;
    clip.durationSeconds = newDuration;
    clampFades(clip.durationSeconds, clip.fadeInSeconds, clip.fadeOutSeconds, true);
}

void AudioClipMath::trimRightEdge(AudioClipData& clip,
                                  double targetDurationSeconds,
                                  double maxSourceDurationSeconds,
                                  double minDurationSeconds)
{
    const double minDur = juce::jmax(0.005, minDurationSeconds);
    double maxDur = juce::jmax(minDur, targetDurationSeconds);
    if (maxSourceDurationSeconds > 0.0)
    {
        const double avail = juce::jmax(minDur, maxSourceDurationSeconds - juce::jmax(0.0, clip.sourceOffsetSeconds));
        maxDur = juce::jmin(maxDur, avail);
    }

    clip.durationSeconds = juce::jmax(minDur, maxDur);
    clampFades(clip.durationSeconds, clip.fadeInSeconds, clip.fadeOutSeconds, false);
}

AudioClipMath::SplitResult AudioClipMath::splitAtBeat(const AudioClipData& clip,
                                                      double splitBeat,
                                                      double songBpm,
                                                      double minDurationSeconds)
{
    SplitResult res;
    const double safeBpm = juce::jlimit(20.0, 320.0, songBpm > 0.0 ? songBpm : 120.0);
    const double secPerBeat = 60.0 / safeBpm;
    const double minDur = juce::jmax(0.005, minDurationSeconds);

    const double splitOffsetSec = (splitBeat - clip.startBeats) * secPerBeat;
    const double rightDurationSec = clip.durationSeconds - splitOffsetSec;

    if (splitOffsetSec < minDur || rightDurationSec < minDur)
        return res;

    res.left = clip;
    res.left.durationSeconds = splitOffsetSec;
    res.left.fadeOutSeconds = 0.0;
    clampFades(res.left.durationSeconds, res.left.fadeInSeconds, res.left.fadeOutSeconds, true);

    res.right = clip;
    res.right.id = juce::Uuid().toString();
    res.right.startBeats = splitBeat;
    res.right.sourceOffsetSeconds = juce::jmax(0.0, clip.sourceOffsetSeconds) + splitOffsetSec;
    res.right.durationSeconds = rightDurationSec;
    res.right.fadeInSeconds = 0.0;
    clampFades(res.right.durationSeconds, res.right.fadeInSeconds, res.right.fadeOutSeconds, false);

    res.valid = true;
    return res;
}

//==============================================================================
// ButterworthHpf2
//==============================================================================

void AudioTrackEngine::ButterworthHpf2::reset()
{
    z1[0] = z1[1] = 0.0;
    z2[0] = z2[1] = 0.0;
}

void AudioTrackEngine::ButterworthHpf2::updateCoefficients(double sampleRate, AudioHpfMode mode)
{
    if (mode == cachedMode && std::abs(sampleRate - cachedSampleRate) < 1e-6)
        return;

    const bool wasOff = (cachedMode == AudioHpfMode::Off);
    cachedMode = mode;
    cachedSampleRate = sampleRate;

    if (mode == AudioHpfMode::Off || sampleRate <= 0.0)
    {
        b0 = 1.0; b1 = 0.0; b2 = 0.0;
        a1 = 0.0; a2 = 0.0;
        reset();
        return;
    }

    if (wasOff)
        reset();

    const double cutoffHz = (mode == AudioHpfMode::Hz120) ? 120.0 : 80.0;
    const double fc = juce::jlimit(10.0, sampleRate * 0.45, cutoffHz);
    const double w0 = juce::MathConstants<double>::twoPi * fc / sampleRate;
    const double cosw0 = std::cos(w0);
    const double sinw0 = std::sin(w0);
    const double alpha = sinw0 / (2.0 * kInvSqrt2);

    const double a0 = 1.0 + alpha;
    b0 = ((1.0 + cosw0) * 0.5) / a0;
    b1 = (-(1.0 + cosw0)) / a0;
    b2 = ((1.0 + cosw0) * 0.5) / a0;
    a1 = (-2.0 * cosw0) / a0;
    a2 = (1.0 - alpha) / a0;
}

void AudioTrackEngine::ButterworthHpf2::processBlock(juce::AudioBuffer<float>& buffer,
                                                     int numSamples,
                                                     double sampleRate,
                                                     AudioHpfMode mode)
{
    updateCoefficients(sampleRate, mode);
    if (mode == AudioHpfMode::Off || sampleRate <= 0.0)
        return;

    const int numCh = juce::jmin(2, buffer.getNumChannels());
    for (int ch = 0; ch < numCh; ++ch)
    {
        float* data = buffer.getWritePointer(ch);
        double s1 = z1[ch];
        double s2 = z2[ch];
        for (int i = 0; i < numSamples; ++i)
        {
            const double x = static_cast<double>(data[i]);
            const double y = b0 * x + s1;
            s1 = b1 * x - a1 * y + s2;
            s2 = b2 * x - a2 * y;
            data[i] = static_cast<float>(y);
        }
        // Flush subnormals
        z1[ch] = (std::abs(s1) < 1e-24) ? 0.0 : s1;
        z2[ch] = (std::abs(s2) < 1e-24) ? 0.0 : s2;
    }
}

//==============================================================================
// StereoTptSvf2 (Zero-Alloc 2nd-Order Butterworth TPT SVF)
//==============================================================================

void AudioTrackEngine::StereoTptSvf2::reset() noexcept
{
    ic1eq[0] = ic1eq[1] = 0.0;
    ic2eq[0] = ic2eq[1] = 0.0;
    wasActive = false;
}

void AudioTrackEngine::StereoTptSvf2::updateCoefficients(double sampleRate, double cutoffHz) noexcept
{
    const double fc = juce::jlimit(10.0, sampleRate * 0.45, cutoffHz);
    if (std::abs(sampleRate - cachedSampleRate) < 1e-6 && std::abs(fc - cachedCutoffHz) < 1e-4)
        return;

    cachedSampleRate = sampleRate;
    cachedCutoffHz = fc;
    constexpr double k = kSqrt2; // 1 / Q for 2nd-order Butterworth (Q = 1 / sqrt(2))
    g = std::tan(juce::MathConstants<double>::pi * fc / sampleRate);
    a1 = 1.0 / (1.0 + g * (g + k));
    a2 = g * a1;
    a3 = g * a2;
}

void AudioTrackEngine::StereoTptSvf2::processBlock(juce::AudioBuffer<float>& buffer,
                                                   int numSamples,
                                                   double sampleRate,
                                                   double cutoffHz,
                                                   bool isHighpass) noexcept
{
    if (sampleRate <= 0.0 || numSamples <= 0)
        return;

    if (!wasActive)
    {
        ic1eq[0] = ic1eq[1] = 0.0;
        ic2eq[0] = ic2eq[1] = 0.0;
        wasActive = true;
    }

    updateCoefficients(sampleRate, cutoffHz);
    constexpr double k = kSqrt2;
    const int numCh = juce::jmin(2, buffer.getNumChannels());

    for (int ch = 0; ch < numCh; ++ch)
    {
        float* data = buffer.getWritePointer(ch);
        double s1 = ic1eq[ch];
        double s2 = ic2eq[ch];
        for (int i = 0; i < numSamples; ++i)
        {
            const double v0 = std::isfinite(data[i]) ? static_cast<double>(data[i]) : 0.0;
            const double v3 = v0 - s2;
            const double v1 = a1 * s1 + a2 * v3;
            const double v2 = s2 + a2 * s1 + a3 * v3;
            s1 = 2.0 * v1 - s1;
            s2 = 2.0 * v2 - s2;
            const double y = isHighpass ? (v0 - k * v1 - v2) : v2;
            data[i] = std::isfinite(y) ? static_cast<float>(y) : 0.0f;
        }
        ic1eq[ch] = (!std::isfinite(s1) || std::abs(s1) < 1e-24) ? 0.0 : s1;
        ic2eq[ch] = (!std::isfinite(s2) || std::abs(s2) < 1e-24) ? 0.0 : s2;
    }
}

//==============================================================================
// TrackNode Helpers
//==============================================================================

void AudioTrackEngine::TrackNode::setNameLocked(const juce::String& newName)
{
    {
        const juce::SpinLock::ScopedLockType sl(nameLock);
        name = newName;
    }
    vocalTrackHint.store(detectVocalTrackHint(newName), std::memory_order_relaxed);
}

juce::String AudioTrackEngine::TrackNode::getNameCopy()
{
    const juce::SpinLock::ScopedLockType sl(nameLock);
    return name;
}

AudioTrackEngine::ClipListPtr AudioTrackEngine::TrackNode::getClipsSnapshot()
{
    const juce::SpinLock::ScopedLockType sl(clipsLock);
    return clipsSnapshot;
}

void AudioTrackEngine::TrackNode::setClipsSnapshot(ClipListPtr next)
{
    const juce::SpinLock::ScopedLockType sl(clipsLock);
    clipsSnapshot = std::move(next);
}

AudioTrackEngine::TrackFxChainPtr AudioTrackEngine::TrackNode::getFxChainSnapshot()
{
    const juce::SpinLock::ScopedLockType sl(fxChainLock);
    return fxChainSnapshot;
}

AudioTrackEngine::TrackFxChainPtr AudioTrackEngine::TrackNode::swapFxChainSnapshot(TrackFxChainPtr next)
{
    const juce::SpinLock::ScopedLockType sl(fxChainLock);
    TrackFxChainPtr previous = std::move(fxChainSnapshot);
    fxChainSnapshot = std::move(next);
    return previous;
}

//==============================================================================
// TrackFxChain (Real-Time Audio-Thread Runner)
//==============================================================================

bool AudioTrackEngine::TrackFxChain::hasActiveFx() const noexcept
{
    for (const auto& slot : slots)
    {
        if (slot.enabled && slot.processor != nullptr)
            return true;
    }
    return false;
}

bool AudioTrackEngine::TrackFxChain::hasActiveReverb() const noexcept
{
    for (const auto& slot : slots)
    {
        if (slot.enabled && slot.processor != nullptr
            && (slot.type == "reverb" || slot.type == "rev"))
        {
            return true;
        }
    }
    return false;
}

bool AudioTrackEngine::TrackFxChain::updateSlotParameter(const juce::String& slotId,
                                                         const juce::String& paramKey,
                                                         float value) noexcept
{
    if (slotId.isEmpty() || paramKey.isEmpty() || !std::isfinite(value))
        return false;

    for (auto& slot : slots)
    {
        if (slot.id != slotId)
            continue;

        if (paramKey == "routing")
        {
            const int r = juce::jlimit(0, 2, static_cast<int>(std::lround(value)));
            slot.routing.store(r, std::memory_order_relaxed);
            liveParamsMutated.store(true, std::memory_order_release);
            return true;
        }

        if ((slot.type == "compressor" || slot.type == "comp") && paramKey == "makeup")
        {
            const float db = juce::jlimit(-12.0f, 24.0f, value);
            slot.postGainLinear.store(juce::Decibels::decibelsToGain(db), std::memory_order_relaxed);
            liveParamsMutated.store(true, std::memory_order_release);
            return true;
        }

        if ((slot.type == "saturation" || slot.type == "sat"
             || slot.type == "distortion" || slot.type == "tape")
            && (paramKey == "output" || paramKey == "output_db"))
        {
            const float db = juce::jlimit(-12.0f, 12.0f, value);
            slot.postGainLinear.store(juce::Decibels::decibelsToGain(db), std::memory_order_relaxed);
            liveParamsMutated.store(true, std::memory_order_release);
            return true;
        }

        if ((slot.type == "limiter" || slot.type == "lim") && paramKey == "gain")
        {
            const float db = juce::jlimit(0.0f, 18.0f, value);
            slot.preGainLinear.store(juce::Decibels::decibelsToGain(db), std::memory_order_relaxed);
            liveParamsMutated.store(true, std::memory_order_release);
            return true;
        }

        if (auto* base = dynamic_cast<Audio::ProcessorBase*>(slot.processor.get()))
        {
            if (base->setParameterByName(paramKey, value))
            {
                liveParamsMutated.store(true, std::memory_order_release);
                return true;
            }
        }
        return false;
    }

    return false;
}

juce::String AudioTrackEngine::TrackFxChain::exportCurrentJson() const
{
    if (sourceJson.isEmpty())
        return {};

    if (!liveParamsMutated.load(std::memory_order_acquire))
        return sourceJson;

    juce::var parsed = juce::JSON::parse(sourceJson);
    auto* arr = parsed.getArray();
    if (arr == nullptr)
        return sourceJson;

    for (const auto& slot : slots)
    {
        juce::DynamicObject* slotObj = nullptr;

        if (slot.sourceJsonIndex >= 0 && slot.sourceJsonIndex < arr->size())
        {
            slotObj = arr->getReference(slot.sourceJsonIndex).getDynamicObject();
        }
        if (slotObj == nullptr)
        {
            for (int i = 0; i < arr->size(); ++i)
            {
                auto* cand = arr->getReference(i).getDynamicObject();
                if (cand != nullptr && cand->getProperty("id").toString() == slot.id)
                {
                    slotObj = cand;
                    break;
                }
            }
        }
        if (slotObj == nullptr)
            continue;

        juce::var paramsVar = slotObj->getProperty("parameters");
        auto* paramsObj = paramsVar.getDynamicObject();
        if (paramsObj == nullptr)
        {
            auto newParams = new juce::DynamicObject();
            slotObj->setProperty("parameters", juce::var(newParams));
            paramsObj = newParams;
        }

        if (const auto* base = dynamic_cast<const Audio::ProcessorBase*>(slot.processor.get()))
            base->writeParametersToObject(*paramsObj);

        const int routingVal = slot.routing.load(std::memory_order_relaxed);
        if (routingVal != 0 || paramsObj->hasProperty("routing"))
            paramsObj->setProperty("routing", static_cast<double>(routingVal));

        if (slot.type == "compressor" || slot.type == "comp")
        {
            const float postLin = slot.postGainLinear.load(std::memory_order_relaxed);
            if (paramsObj->hasProperty("makeup") || std::abs(postLin - 1.0f) > 1e-5f)
                paramsObj->setProperty("makeup", static_cast<double>(juce::Decibels::gainToDecibels(postLin)));
        }
        else if (slot.type == "saturation" || slot.type == "sat"
                 || slot.type == "distortion" || slot.type == "tape")
        {
            const float postLin = slot.postGainLinear.load(std::memory_order_relaxed);
            if (paramsObj->hasProperty("output") || std::abs(postLin - 1.0f) > 1e-5f)
                paramsObj->setProperty("output", static_cast<double>(juce::Decibels::gainToDecibels(postLin)));
        }
        else if (slot.type == "limiter" || slot.type == "lim")
        {
            const float preLin = slot.preGainLinear.load(std::memory_order_relaxed);
            if (paramsObj->hasProperty("gain") || std::abs(preLin - 1.0f) > 1e-5f)
                paramsObj->setProperty("gain", static_cast<double>(juce::Decibels::gainToDecibels(preLin)));
        }
    }

    return juce::JSON::toString(parsed, true);
}

void AudioTrackEngine::TrackFxChain::process(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    const int numCh = buffer.getNumChannels();

    for (auto& slot : slots)
    {
        if (!slot.enabled || !slot.processor)
            continue;

        const float preGain = slot.preGainLinear.load(std::memory_order_relaxed);
        const float postGain = slot.postGainLinear.load(std::memory_order_relaxed);
        const auto routing = static_cast<TrackFxSlot::SlotRouting>(
            juce::jlimit(0, 2, slot.routing.load(std::memory_order_relaxed)));

        if (routing == TrackFxSlot::SlotRouting::Stereo || numCh < 2 || msScratch.getNumSamples() <= 0)
        {
            if (std::abs(preGain - 1.0f) > 1e-5f)
                buffer.applyGain(0, numSamples, preGain);

            slot.processor->processBlock(buffer, midi);

            if (std::abs(postGain - 1.0f) > 1e-5f)
                buffer.applyGain(0, numSamples, postGain);
        }
        else
        {
            // Zero-alloc MidOnly or SideOnly slot wrapper using pre-allocated msScratch
            const int maxChunk = juce::jmax(1, msScratch.getNumSamples());
            float* baseL = buffer.getWritePointer(0);
            float* baseR = buffer.getWritePointer(1);
            float* scratchPreserved = msScratch.getWritePointer(
                routing == TrackFxSlot::SlotRouting::MidOnly ? 1 : 0);

            for (int offset = 0; offset < numSamples; offset += maxChunk)
            {
                const int chunkLen = juce::jmin(maxChunk, numSamples - offset);
                float* chL = baseL + offset;
                float* chR = baseR + offset;

                if (routing == TrackFxSlot::SlotRouting::MidOnly)
                {
                    for (int i = 0; i < chunkLen; ++i)
                    {
                        const float l = chL[i];
                        const float r = chR[i];
                        const float m = 0.5f * (l + r);
                        scratchPreserved[i] = 0.5f * (l - r); // Preserve untouched Side
                        chL[i] = m;
                        chR[i] = m;
                    }
                }
                else // SideOnly
                {
                    for (int i = 0; i < chunkLen; ++i)
                    {
                        const float l = chL[i];
                        const float r = chR[i];
                        scratchPreserved[i] = 0.5f * (l + r); // Preserve untouched Mid
                        const float s = 0.5f * (l - r);
                        chL[i] = s;
                        chR[i] = s;
                    }
                }

                float* subPtrs[2] = { chL, chR };
                juce::AudioBuffer<float> subView(subPtrs, 2, chunkLen);

                if (std::abs(preGain - 1.0f) > 1e-5f)
                    subView.applyGain(0, chunkLen, preGain);

                slot.processor->processBlock(subView, midi);

                if (std::abs(postGain - 1.0f) > 1e-5f)
                    subView.applyGain(0, chunkLen, postGain);

                if (routing == TrackFxSlot::SlotRouting::MidOnly)
                {
                    for (int i = 0; i < chunkLen; ++i)
                    {
                        const float mPrime = 0.5f * (chL[i] + chR[i]);
                        const float s = scratchPreserved[i];
                        chL[i] = mPrime + s;
                        chR[i] = mPrime - s;
                    }
                }
                else // SideOnly
                {
                    for (int i = 0; i < chunkLen; ++i)
                    {
                        const float m = scratchPreserved[i];
                        const float sPrime = 0.5f * (chL[i] + chR[i]);
                        chL[i] = m + sPrime;
                        chR[i] = m - sPrime;
                    }
                }
            }
        }
    }

    // Final audio-thread NaN/Inf sanitization firewall
    for (int ch = 0; ch < numCh; ++ch)
    {
        float* dst = buffer.getWritePointer(ch);
        for (int i = 0; i < numSamples; ++i)
        {
            if (!std::isfinite(dst[i]))
                dst[i] = 0.0f;
        }
    }
}

void AudioTrackEngine::TrackFxChain::processChunked(juce::AudioBuffer<float>& buffer,
                                                    int startSample,
                                                    int numSamples,
                                                    juce::MidiBuffer& scratchMidi)
{
    if (numSamples <= 0 || startSample < 0 || buffer.getNumChannels() <= 0
        || startSample >= buffer.getNumSamples() || !hasActiveFx())
    {
        return;
    }

    const int availSamples = juce::jmin(numSamples, buffer.getNumSamples() - startSample);
    if (availSamples <= 0)
        return;

    const int viewCh = juce::jmin(2, buffer.getNumChannels());
    const int maxChunk = juce::jmax(1, preparedBlockSize);
    float* baseCh0 = buffer.getWritePointer(0, startSample);
    float* baseCh1 = (viewCh >= 2) ? buffer.getWritePointer(1, startSample) : nullptr;

    for (int offset = 0; offset < availSamples; offset += maxChunk)
    {
        const int chunkLen = juce::jmin(maxChunk, availSamples - offset);
        float* fxChPtrs[2] = { baseCh0 + offset, (baseCh1 != nullptr) ? (baseCh1 + offset) : nullptr };
        juce::AudioBuffer<float> fxView(fxChPtrs, viewCh, chunkLen);
        scratchMidi.clear();
        process(fxView, scratchMidi);
    }
}

void AudioTrackEngine::TrackFxChain::reset()
{
    for (auto& slot : slots)
    {
        if (slot.processor)
            slot.processor->reset();
    }
}

//==============================================================================
// ActiveRecordingSession
//==============================================================================

void AudioTrackEngine::ActiveRecordingSession::pushSamplesForPeaks(const float* ch0,
                                                                   const float* ch1,
                                                                   int numSamples)
{
    for (int i = 0; i < numSamples; ++i)
    {
        float mag = (ch0 != nullptr) ? std::abs(ch0[i]) : 0.0f;
        if (ch1 != nullptr)
            mag = juce::jmax(mag, std::abs(ch1[i]));

        currentPeakAccum = juce::jmax(currentPeakAccum, mag);
        ++currentPeakSamples;

        if (currentPeakSamples >= samplesPerPeak)
        {
            const int idx = peakCount.load(std::memory_order_relaxed);
            if (idx < kMaxLivePeaks)
            {
                peakRing[(size_t)idx] = currentPeakAccum;
                peakCount.store(idx + 1, std::memory_order_release);
            }
            currentPeakAccum = 0.0f;
            currentPeakSamples = 0;
        }
    }
}

//==============================================================================
// AudioTrackEngine Lifecycle
//==============================================================================

AudioTrackEngine::AudioTrackEngine()
{
    localFormatManager.registerBasicFormats();
    const int initBlock = preparedBlockSize.load(std::memory_order_relaxed);
    trackMixScratch.setSize(2, initBlock, false, true, false);
    inputScratch.setSize(2, initBlock, false, true, false);
}

AudioTrackEngine::~AudioTrackEngine()
{
    if (isRecording())
        finishRecording(false);
    recordingThread.stopThread(2000);
    collectRetiredAssets();
}

void AudioTrackEngine::prepareToPlay(double sampleRate, int maxBlockSize)
{
    double sr = preparedSampleRate.load(std::memory_order_acquire);
    int bs = preparedBlockSize.load(std::memory_order_acquire);
    if (sampleRate > 0.0)
    {
        sr = sampleRate;
        preparedSampleRate.store(sr, std::memory_order_release);
    }
    if (maxBlockSize > 0)
    {
        bs = maxBlockSize;
        preparedBlockSize.store(bs, std::memory_order_release);
    }

    const int scratchLen = juce::jmax(512, bs * 2);
    trackMixScratch.setSize(2, scratchLen, false, true, true);
    inputScratch.setSize(2, scratchLen, false, true, true);

    auto snapshot = getTracksSnapshot();
    if (snapshot)
    {
        for (const auto& t : *snapshot)
        {
            if (!t)
                continue;
            t->hpf.reset();
            t->continuousHpf.reset();
            t->continuousLpf.reset();
            t->smoothedGainTrim.reset(sr, 0.005);
            t->smoothedGainTrimSampleRate = sr;
            t->smoothedGainTrim.setCurrentAndTargetValue(
                juce::Decibels::decibelsToGain(sanitizeGainTrimDb(t->gainTrimDb.load(std::memory_order_relaxed))));
            t->trackSmoothersInitialized = false;
            t->trackSmoothersSampleRate = 0.0;
            t->hadClipSignalPrevBlock = false;
            if (auto clips = t->getClipsSnapshot())
            {
                for (const auto& entry : *clips)
                    entry.lastLinearGain.store(-1.0f);
            }
            t->fxStateDirty = false;
            t->dspResetRequested.store(false, std::memory_order_relaxed);

            if (auto curFx = t->getFxChainSnapshot())
            {
                const bool needsRebuild = std::abs(curFx->preparedSampleRate - sr) > 0.5
                                          || curFx->preparedBlockSize < bs;
                if (needsRebuild && curFx->sourceJson.isNotEmpty())
                {
                    auto rebuilt = buildPreparedFxChain(juce::JSON::parse(curFx->exportCurrentJson()),
                                                        sr,
                                                        bs);
                    if (auto old = t->swapFxChainSnapshot(std::move(rebuilt)))
                        retireFxChain(std::move(old));
                }
                else
                {
                    curFx->reset();
                }
            }
        }
    }

    resetClickPhase();
    collectRetiredAssets();
}

void AudioTrackEngine::releaseResources()
{
    auto snapshot = getTracksSnapshot();
    if (snapshot)
    {
        for (const auto& t : *snapshot)
        {
            if (t)
            {
                t->hpf.reset();
                t->continuousHpf.reset();
                t->continuousLpf.reset();
                t->trackSmoothersInitialized = false;
                t->trackSmoothersSampleRate = 0.0;
                t->hadClipSignalPrevBlock = false;
                if (auto fx = t->getFxChainSnapshot())
                    fx->reset();
                t->inputPeak.store(0.0f, std::memory_order_relaxed);
                t->inputRms.store(0.0f, std::memory_order_relaxed);
                t->outputPeak.store(0.0f, std::memory_order_relaxed);
                t->outputRms.store(0.0f, std::memory_order_relaxed);
                t->inputPeakL.store(0.0f, std::memory_order_relaxed);
                t->inputPeakR.store(0.0f, std::memory_order_relaxed);
                t->inputRmsL.store(0.0f, std::memory_order_relaxed);
                t->inputRmsR.store(0.0f, std::memory_order_relaxed);
                t->outputPeakL.store(0.0f, std::memory_order_relaxed);
                t->outputPeakR.store(0.0f, std::memory_order_relaxed);
                t->outputRmsL.store(0.0f, std::memory_order_relaxed);
                t->outputRmsR.store(0.0f, std::memory_order_relaxed);
            }
        }
    }
    resetClickPhase();
    collectRetiredAssets();
}

//==============================================================================
// Track Management
//==============================================================================

AudioTrackEngine::TrackListPtr AudioTrackEngine::getTracksSnapshot() const
{
    const juce::SpinLock::ScopedLockType sl(tracksLock);
    return tracksSnapshot;
}

AudioTrackEngine::TrackPtr AudioTrackEngine::findTrack(int trackId) const
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return nullptr;

    for (const auto& t : *snapshot)
    {
        if (t && t->trackId == trackId)
            return t;
    }
    return nullptr;
}

int AudioTrackEngine::addTrack(const juce::String& name, int requestedTrackId)
{
    const juce::SpinLock::ScopedLockType sl(tracksLock);

    int assignedId = requestedTrackId;
    if (assignedId <= 0)
    {
        assignedId = nextAutoTrackId.fetch_add(1, std::memory_order_relaxed);
    }
    else
    {
        // Keep auto-id strictly above any manually assigned ID
        int cur = nextAutoTrackId.load(std::memory_order_relaxed);
        while (cur <= assignedId && !nextAutoTrackId.compare_exchange_weak(cur, assignedId + 1)) {}

        // If already exists, update name and return existing id
        if (tracksSnapshot)
        {
            for (const auto& existing : *tracksSnapshot)
            {
                if (existing && existing->trackId == assignedId)
                {
                    if (name.isNotEmpty())
                        existing->setNameLocked(name);
                    return assignedId;
                }
            }
        }
    }

    auto node = std::make_shared<TrackNode>();
    node->trackId = assignedId;
    node->setNameLocked(name.isNotEmpty() ? name : ("Audio " + juce::String(assignedId)));

    auto nextList = std::make_shared<TrackList>(tracksSnapshot ? *tracksSnapshot : TrackList{});
    nextList->push_back(std::move(node));
    tracksSnapshot = std::move(nextList);

    return assignedId;
}

void AudioTrackEngine::addOrUpdateTrack(const AudioTrackConfig& config)
{
    const int id = addTrack(config.name, config.trackId);
    auto track = findTrack(id);
    if (!track)
        return;

    if (config.name.isNotEmpty())
        track->setNameLocked(config.name);
    track->volume.store(juce::jlimit(0.0f, kMaxLinearGain, config.volume), std::memory_order_relaxed);
    track->pan.store(juce::jlimit(-1.0f, 1.0f, config.pan), std::memory_order_relaxed);
    track->muted.store(config.muted, std::memory_order_relaxed);
    track->soloed.store(config.soloed, std::memory_order_relaxed);
    track->armed.store(config.armed, std::memory_order_relaxed);
    track->inputTrimDb.store(juce::jlimit(-24.0f, 24.0f, config.inputTrimDb), std::memory_order_relaxed);
    track->gainTrimDb.store(sanitizeGainTrimDb(config.gainTrimDb), std::memory_order_relaxed);
    track->phaseInvert.store(config.phaseInvert, std::memory_order_relaxed);
    track->hpfMode.store(static_cast<int>(config.hpfMode), std::memory_order_relaxed);
    track->hpfCutoffHz.store(sanitizeHpfCutoffHz(config.hpfCutoffHz), std::memory_order_relaxed);
    track->lpfCutoffHz.store(sanitizeLpfCutoffHz(config.lpfCutoffHz), std::memory_order_relaxed);
    track->inputChannelIndex.store(juce::jmax(0, config.inputChannelIndex), std::memory_order_relaxed);
    track->isStereoInput.store(config.isStereoInput, std::memory_order_relaxed);
    track->monitorMode.store(static_cast<int>(config.monitorMode), std::memory_order_relaxed);
    track->sendA.store(juce::jlimit(0.0f, 1.0f, config.sendA), std::memory_order_relaxed);
    track->sendB.store(juce::jlimit(0.0f, 1.0f, config.sendB), std::memory_order_relaxed);
}

bool AudioTrackEngine::removeTrack(int trackId)
{
    TrackPtr removedTrack;
    {
        const juce::SpinLock::ScopedLockType sl(tracksLock);
        if (!tracksSnapshot)
            return false;

        auto nextList = std::make_shared<TrackList>();
        nextList->reserve(tracksSnapshot->size());

        for (const auto& t : *tracksSnapshot)
        {
            if (t && t->trackId == trackId)
                removedTrack = t;
            else if (t)
                nextList->push_back(t);
        }

        if (removedTrack)
            tracksSnapshot = std::move(nextList);
    }

    if (removedTrack)
        retireTrackAssets(removedTrack);

    return removedTrack != nullptr;
}

void AudioTrackEngine::clearAllTracks()
{
    if (isRecording())
        finishRecording(false);

    TrackListPtr oldTracks;
    {
        const juce::SpinLock::ScopedLockType sl(tracksLock);
        oldTracks = std::move(tracksSnapshot);
        tracksSnapshot = std::make_shared<TrackList>();
        nextAutoTrackId.store(1, std::memory_order_relaxed);
    }

    if (oldTracks)
    {
        for (const auto& t : *oldTracks)
            retireTrackAssets(t);
    }
}

bool AudioTrackEngine::hasTrack(int trackId) const
{
    return findTrack(trackId) != nullptr;
}

int AudioTrackEngine::getNumTracks() const
{
    auto snapshot = getTracksSnapshot();
    return snapshot ? static_cast<int>(snapshot->size()) : 0;
}

std::vector<int> AudioTrackEngine::getTrackIds() const
{
    std::vector<int> ids;
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return ids;

    ids.reserve(snapshot->size());
    for (const auto& t : *snapshot)
    {
        if (t)
            ids.push_back(t->trackId);
    }
    return ids;
}

bool AudioTrackEngine::getTrackConfig(int trackId, AudioTrackConfig& outConfig) const
{
    auto t = findTrack(trackId);
    if (!t)
        return false;

    outConfig.trackId = t->trackId;
    outConfig.name = t->getNameCopy();
    outConfig.volume = t->volume.load(std::memory_order_relaxed);
    outConfig.pan = t->pan.load(std::memory_order_relaxed);
    outConfig.muted = t->muted.load(std::memory_order_relaxed);
    outConfig.soloed = t->soloed.load(std::memory_order_relaxed);
    outConfig.armed = t->armed.load(std::memory_order_relaxed);
    outConfig.inputTrimDb = t->inputTrimDb.load(std::memory_order_relaxed);
    outConfig.gainTrimDb = t->gainTrimDb.load(std::memory_order_relaxed);
    outConfig.phaseInvert = t->phaseInvert.load(std::memory_order_relaxed);
    outConfig.hpfMode = static_cast<AudioHpfMode>(t->hpfMode.load(std::memory_order_relaxed));
    outConfig.hpfCutoffHz = t->hpfCutoffHz.load(std::memory_order_relaxed);
    outConfig.lpfCutoffHz = t->lpfCutoffHz.load(std::memory_order_relaxed);
    outConfig.inputChannelIndex = t->inputChannelIndex.load(std::memory_order_relaxed);
    outConfig.isStereoInput = t->isStereoInput.load(std::memory_order_relaxed);
    outConfig.monitorMode = static_cast<AudioMonitorMode>(t->monitorMode.load(std::memory_order_relaxed));
    outConfig.sendA = t->sendA.load(std::memory_order_relaxed);
    outConfig.sendB = t->sendB.load(std::memory_order_relaxed);
    return true;
}

//==============================================================================
// Per-Track Controls
//==============================================================================

void AudioTrackEngine::setTrackName(int trackId, const juce::String& name)
{
    if (auto t = findTrack(trackId))
        t->setNameLocked(name);
}

void AudioTrackEngine::setTrackVolume(int trackId, float volume)
{
    if (auto t = findTrack(trackId))
        t->volume.store(juce::jlimit(0.0f, kMaxLinearGain, volume), std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackPan(int trackId, float pan)
{
    if (auto t = findTrack(trackId))
        t->pan.store(juce::jlimit(-1.0f, 1.0f, pan), std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackMute(int trackId, bool muted)
{
    if (auto t = findTrack(trackId))
        t->muted.store(muted, std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackSolo(int trackId, bool soloed)
{
    if (auto t = findTrack(trackId))
        t->soloed.store(soloed, std::memory_order_relaxed);
}

std::vector<AudioTrackEngine::TrackMuteSoloSnapshot> AudioTrackEngine::snapshotTrackMuteSoloForWindow(
    double windowStartBeats,
    double windowEndBeats,
    double effectiveBpm) const
{
    std::vector<TrackMuteSoloSnapshot> result;
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return result;

    result.reserve(snapshot->size());
    const bool validWindow = (windowEndBeats > windowStartBeats);

    for (const auto& t : *snapshot)
    {
        if (!t)
            continue;

        TrackMuteSoloSnapshot item;
        item.trackId = t->trackId;
        item.name = t->getNameCopy();
        item.muted = t->muted.load(std::memory_order_relaxed);
        item.soloed = t->soloed.load(std::memory_order_relaxed);
        item.hasClipsInWindow = false;

        if (validWindow)
        {
            if (auto clips = t->getClipsSnapshot())
            {
                for (const auto& entry : *clips)
                {
                    const auto& clip = entry.data;
                    if (clip.muted || !entry.asset || !entry.asset->buffer
                        || entry.asset->numSamples <= 0 || entry.asset->sampleRate <= 0.0)
                    {
                        continue;
                    }

                    const double srcOffsetSec = juce::jmax(0.0, clip.sourceOffsetSeconds);
                    const double totalAssetSec = static_cast<double>(entry.asset->numSamples) / entry.asset->sampleRate;
                    const double maxAvailSec = juce::jmax(0.0, totalAssetSec - srcOffsetSec);
                    const double durSec = (clip.durationSeconds > 0.0)
                        ? (clip.loopEnabled ? clip.durationSeconds : juce::jmin(clip.durationSeconds, maxAvailSec))
                        : maxAvailSec;
                    if (durSec <= 0.0)
                        continue;

                    const double bpm = (effectiveBpm > 0.0)
                        ? juce::jlimit(20.0, 320.0, effectiveBpm)
                        : juce::jlimit(20.0, 320.0, clip.recordedBpm > 0.0 ? clip.recordedBpm : 120.0);
                    const double clipStartBeats = juce::jmax(0.0, clip.startBeats);
                    const double clipEndBeats = clipStartBeats + durSec * (bpm / 60.0);

                    if (clipEndBeats > windowStartBeats && clipStartBeats < windowEndBeats)
                    {
                        item.hasClipsInWindow = true;
                        break;
                    }
                }
            }
        }

        result.push_back(std::move(item));
    }

    return result;
}

void AudioTrackEngine::restoreTrackMuteSolo(const std::vector<TrackMuteSoloSnapshot>& snap)
{
    for (const auto& item : snap)
    {
        if (auto t = findTrack(item.trackId))
        {
            t->muted.store(item.muted, std::memory_order_relaxed);
            t->soloed.store(item.soloed, std::memory_order_relaxed);
        }
    }
}

void AudioTrackEngine::setTrackArmed(int trackId, bool armed)
{
    if (auto t = findTrack(trackId))
        t->armed.store(armed, std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackInputTrimDb(int trackId, float trimDb)
{
    if (auto t = findTrack(trackId))
        t->inputTrimDb.store(juce::jlimit(-24.0f, 24.0f, trimDb), std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackGainTrimDb(int trackId, float trimDb)
{
    if (auto t = findTrack(trackId))
        t->gainTrimDb.store(sanitizeGainTrimDb(trimDb), std::memory_order_relaxed);
}

float AudioTrackEngine::getTrackGainTrimDb(int trackId) const
{
    if (auto t = findTrack(trackId))
        return t->gainTrimDb.load(std::memory_order_relaxed);
    return 0.0f;
}

void AudioTrackEngine::setTrackPhaseInvert(int trackId, bool inverted)
{
    if (auto t = findTrack(trackId))
        t->phaseInvert.store(inverted, std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackHpfMode(int trackId, AudioHpfMode mode)
{
    if (auto t = findTrack(trackId))
        t->hpfMode.store(static_cast<int>(mode), std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackHpfCutoffHz(int trackId, float hz)
{
    if (auto t = findTrack(trackId))
        t->hpfCutoffHz.store(sanitizeHpfCutoffHz(hz), std::memory_order_relaxed);
}

float AudioTrackEngine::getTrackHpfCutoffHz(int trackId) const
{
    if (auto t = findTrack(trackId))
        return t->hpfCutoffHz.load(std::memory_order_relaxed);
    return 0.0f;
}

void AudioTrackEngine::setTrackLpfCutoffHz(int trackId, float hz)
{
    if (auto t = findTrack(trackId))
        t->lpfCutoffHz.store(sanitizeLpfCutoffHz(hz), std::memory_order_relaxed);
}

float AudioTrackEngine::getTrackLpfCutoffHz(int trackId) const
{
    if (auto t = findTrack(trackId))
        return t->lpfCutoffHz.load(std::memory_order_relaxed);
    return 20000.0f;
}

void AudioTrackEngine::setTrackInputChannel(int trackId, int inputChannelIndex, bool isStereoInput)
{
    if (auto t = findTrack(trackId))
    {
        t->inputChannelIndex.store(juce::jmax(0, inputChannelIndex), std::memory_order_relaxed);
        t->isStereoInput.store(isStereoInput, std::memory_order_relaxed);
    }
}

void AudioTrackEngine::setTrackMonitorMode(int trackId, AudioMonitorMode mode)
{
    if (auto t = findTrack(trackId))
        t->monitorMode.store(static_cast<int>(mode), std::memory_order_relaxed);
}

void AudioTrackEngine::setTrackAuxSend(int trackId, int busIndex, float level)
{
    if (auto t = findTrack(trackId))
    {
        const float clamped = juce::jlimit(0.0f, 1.0f, level);
        if (busIndex == 0)
            t->sendA.store(clamped, std::memory_order_relaxed);
        else if (busIndex == 1)
            t->sendB.store(clamped, std::memory_order_relaxed);
    }
}

float AudioTrackEngine::getTrackAuxSend(int trackId, int busIndex) const
{
    if (auto t = findTrack(trackId))
    {
        if (busIndex == 0)
            return t->sendA.load(std::memory_order_relaxed);
        if (busIndex == 1)
            return t->sendB.load(std::memory_order_relaxed);
    }
    return 0.0f;
}

bool AudioTrackEngine::hasAnyActiveAuxSend(int busIndex) const
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return false;

    for (const auto& t : *snapshot)
    {
        if (!t || t->muted.load(std::memory_order_relaxed))
            continue;
        const float level = (busIndex == 0)
            ? t->sendA.load(std::memory_order_relaxed)
            : (busIndex == 1 ? t->sendB.load(std::memory_order_relaxed) : 0.0f);
        if (level > 1.0e-4f)
            return true;
    }
    return false;
}

//==============================================================================
// Per-Track Live FX Inserts (Off-Thread Prepare + Lock-Free Atomic Swap)
//==============================================================================

AudioTrackEngine::TrackFxChainPtr AudioTrackEngine::buildPreparedFxChain(const juce::var& chainJson,
                                                                         double sampleRate,
                                                                         int maxBlockSize)
{
    auto* chainArray = chainJson.getArray();
    if (chainArray == nullptr || chainArray->isEmpty())
        return nullptr;

    const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
    const int bs = juce::jmax(64, maxBlockSize > 0 ? maxBlockSize : 512);

    auto chain = std::make_shared<TrackFxChain>();
    chain->preparedSampleRate = sr;
    chain->preparedBlockSize = bs;
    chain->sourceJson = juce::JSON::toString(chainJson, true);
    chain->msScratch.setSize(2, bs, false, true, false);
    chain->slots.reserve(static_cast<size_t>(chainArray->size()));

    for (int jsonIdx = 0; jsonIdx < chainArray->size(); ++jsonIdx)
    {
        const auto& fxVar = chainArray->getReference(jsonIdx);
        const juce::String rawType = fxVar.getProperty("type", "").toString().trim().toLowerCase();
        if (rawType.isEmpty())
            continue;

        const bool enabled = static_cast<bool>(fxVar.getProperty("enabled", true));
        const juce::String fxId = fxVar.getProperty("id", "").toString();
        auto* paramsObj = fxVar.getProperty("parameters", juce::var()).getDynamicObject();

        auto getParam = [paramsObj](const juce::String& key, float fallback) -> float
        {
            if (paramsObj != nullptr && paramsObj->hasProperty(juce::Identifier(key)))
                return static_cast<float>(paramsObj->getProperty(juce::Identifier(key)));
            return fallback;
        };
        auto hasParam = [paramsObj](const juce::String& key) -> bool
        {
            return paramsObj != nullptr && paramsObj->hasProperty(juce::Identifier(key));
        };

        TrackFxSlot slot;
        slot.id = fxId.isNotEmpty() ? fxId : juce::Uuid().toString();
        slot.type = rawType;
        slot.enabled = enabled;
        slot.sourceJsonIndex = jsonIdx;
        slot.routing.store(juce::jlimit(0, 2, static_cast<int>(std::lround(getParam("routing", 0.0f)))),
                           std::memory_order_relaxed);

        if (rawType == "eq" || rawType == "equalizer")
        {
            auto eq = std::make_unique<Audio::EQProcessor>();
            eq->setPlayConfigDetails(2, 2, sr, bs);
            eq->setLowFreq(getParam("low_freq", 200.0f));
            eq->setHighFreq(getParam("high_freq", 5000.0f));
            eq->setLowGain(getParam("low_gain", 0.0f));
            eq->setMidGain(getParam("mid_gain", 0.0f));
            eq->setHighGain(getParam("high_gain", 0.0f));
            eq->setEnabled(enabled);
            eq->prepareToPlay(sr, bs);
            slot.processor = std::move(eq);
        }
        else if (rawType == "compressor" || rawType == "comp")
        {
            auto comp = std::make_unique<Audio::CompressorProcessor>();
            comp->setPlayConfigDetails(2, 2, sr, bs);
            comp->setThreshold(getParam("threshold", -18.0f));
            comp->setRatio(getParam("ratio", 4.0f));
            comp->setAttack(getParam("attack", 12.0f));
            comp->setRelease(getParam("release", 140.0f));
            comp->setEnabled(enabled);
            comp->prepareToPlay(sr, bs);
            const float makeupDb = juce::jlimit(-12.0f, 24.0f, getParam("makeup", 0.0f));
            slot.postGainLinear.store(juce::Decibels::decibelsToGain(makeupDb), std::memory_order_relaxed);
            slot.processor = std::move(comp);
        }
        else if (rawType == "reverb" || rawType == "rev")
        {
            auto rev = std::make_unique<Audio::ReverbProcessor>();
            rev->setPlayConfigDetails(2, 2, sr, bs);
            const bool hasSize = hasParam("room_size");
            const bool hasDecay = hasParam("decay");
            if (hasSize)
                rev->setRoomSize(getParam("room_size", 0.55f));
            if (hasDecay)
                rev->setDecaySeconds(getParam("decay", 2.2f));
            if (!hasSize && !hasDecay)
                rev->setRoomSize(0.55f);
            rev->setDamping(getParam("damping", 0.45f));
            if (hasParam("wet") || hasParam("dry"))
            {
                rev->setWetLevel(getParam("wet", 0.30f));
                rev->setDryLevel(getParam("dry", 0.70f));
            }
            else
            {
                rev->setMix(getParam("mix", 0.28f));
            }
            rev->setWidth(getParam("width", 1.0f));
            rev->setEnabled(enabled);
            rev->prepareToPlay(sr, bs);
            slot.hasTail = true;
            slot.processor = std::move(rev);
        }
        else if (rawType == "delay")
        {
            auto dly = std::make_unique<Audio::DelayProcessor>();
            dly->setPlayConfigDetails(2, 2, sr, bs);
            float timeMs = 280.0f;
            if (hasParam("time_ms")) timeMs = getParam("time_ms", 280.0f);
            else if (hasParam("time")) timeMs = getParam("time", 280.0f);
            else if (hasParam("delay_time")) timeMs = getParam("delay_time", 280.0f);
            dly->setDelayTime(timeMs);
            dly->setFeedback(getParam("feedback", 0.38f));
            if (hasParam("wet") || hasParam("dry"))
            {
                dly->setWetLevel(getParam("wet", 0.30f));
                dly->setDryLevel(getParam("dry", 1.0f));
            }
            else
            {
                dly->setMix(getParam("mix", 0.30f));
            }
            dly->setEnabled(enabled);
            dly->prepareToPlay(sr, bs);
            slot.hasTail = true;
            slot.processor = std::move(dly);
        }
        else if (rawType == "saturation" || rawType == "sat" || rawType == "distortion" || rawType == "tape")
        {
            auto sat = std::make_unique<Audio::SaturationProcessor>();
            sat->setPlayConfigDetails(2, 2, sr, bs);
            sat->setParameterByName("drive", getParam("drive", 0.35f));
            sat->setMix(getParam("mix", 0.5f));
            sat->setEnabled(enabled);
            sat->prepareToPlay(sr, bs);
            const float outDb = juce::jlimit(-12.0f, 12.0f,
                hasParam("output") ? getParam("output", 0.0f) : getParam("output_db", 0.0f));
            slot.postGainLinear.store(juce::Decibels::decibelsToGain(outDb), std::memory_order_relaxed);
            slot.processor = std::move(sat);
        }
        else if (rawType == "limiter" || rawType == "lim")
        {
            auto lim = std::make_unique<Audio::LimiterProcessor>();
            lim->setPlayConfigDetails(2, 2, sr, bs);
            const float ceilingDb = hasParam("ceiling")
                ? getParam("ceiling", -1.0f)
                : getParam("threshold", -1.0f);
            lim->setThreshold(ceilingDb);
            lim->setRelease(getParam("release", 80.0f));
            lim->setEnabled(enabled);
            lim->prepareToPlay(sr, bs);
            const float inputDriveDb = juce::jlimit(0.0f, 18.0f, getParam("gain", 0.0f));
            slot.preGainLinear.store(juce::Decibels::decibelsToGain(inputDriveDb), std::memory_order_relaxed);
            slot.processor = std::move(lim);
        }
        else if (rawType == "clipper" || rawType == "clip")
        {
            auto clip = std::make_unique<Audio::ClipperProcessor>();
            clip->setPlayConfigDetails(2, 2, sr, bs);
            clip->setDriveDb(hasParam("drive_db") ? getParam("drive_db", 0.0f) : getParam("drive", 0.0f));
            clip->setCeilingDb(hasParam("ceiling_db") ? getParam("ceiling_db", -0.3f) : getParam("ceiling", -0.3f));
            clip->setKnee(getParam("knee", 0.35f));
            clip->setMix(getParam("mix", 1.0f));
            clip->setOutputDb(hasParam("output_db") ? getParam("output_db", 0.0f) : getParam("output", 0.0f));
            const float deltaVal = hasParam("delta") ? getParam("delta", 0.0f) : getParam("delta_mode", 0.0f);
            clip->setDelta(deltaVal >= 0.5f);
            clip->setOversample(getParam("oversample", 0.0f) >= 0.5f);
            clip->setEnabled(enabled);
            clip->prepareToPlay(sr, bs);
            slot.processor = std::move(clip);
        }
        else if (rawType == "transient" || rawType == "tran" || rawType == "transient_shaper")
        {
            auto tran = std::make_unique<Audio::TransientShaperProcessor>();
            tran->setPlayConfigDetails(2, 2, sr, bs);
            tran->setAttackDb(hasParam("attack_db") ? getParam("attack_db", 0.0f) : getParam("attack", 0.0f));
            tran->setSustainDb(hasParam("sustain_db") ? getParam("sustain_db", 0.0f) : getParam("sustain", 0.0f));
            tran->setSidechainHpfHz(getParam("sc_hpf_hz", 20.0f));
            tran->setSensitivityMs(getParam("sensitivity_ms", 15.0f));
            tran->setMix(getParam("mix", 1.0f));
            tran->setOutputDb(hasParam("output_db") ? getParam("output_db", 0.0f) : getParam("output", 0.0f));
            tran->setEnabled(enabled);
            tran->prepareToPlay(sr, bs);
            slot.processor = std::move(tran);
        }
        else if (rawType == "multiband" || rawType == "xover" || rawType == "mb")
        {
            auto mb = std::make_unique<Audio::MultibandProcessor>();
            mb->setPlayConfigDetails(2, 2, sr, bs);
            mb->setXoverLowHz(hasParam("xover_low_hz") ? getParam("xover_low_hz", 180.0f) : getParam("xo1_hz", 180.0f));
            mb->setXoverHighHz(hasParam("xover_high_hz") ? getParam("xover_high_hz", 3200.0f) : getParam("xo2_hz", 3200.0f));
            mb->setLowGainDb(hasParam("low_gain_db") ? getParam("low_gain_db", 0.0f) : getParam("low_gain", 0.0f));
            mb->setMidGainDb(hasParam("mid_gain_db") ? getParam("mid_gain_db", 0.0f) : getParam("mid_gain", 0.0f));
            mb->setHighGainDb(hasParam("high_gain_db") ? getParam("high_gain_db", 0.0f) : getParam("high_gain", 0.0f));
            mb->setLowWidth(getParam("low_width", 1.0f));
            mb->setMidWidth(getParam("mid_width", 1.0f));
            mb->setHighWidth(getParam("high_width", 1.0f));
            const float soloVal = hasParam("band_solo") ? getParam("band_solo", 0.0f) : getParam("solo", 0.0f);
            mb->setBandSolo(static_cast<int>(std::lround(soloVal)));
            mb->setLowMute(getParam("low_mute", 0.0f) >= 0.5f);
            mb->setMidMute(getParam("mid_mute", 0.0f) >= 0.5f);
            mb->setHighMute(getParam("high_mute", 0.0f) >= 0.5f);
            mb->setEnabled(enabled);
            mb->prepareToPlay(sr, bs);
            slot.processor = std::move(mb);
        }
        else if (rawType == "gain")
        {
            auto gain = std::make_unique<Audio::GainProcessor>();
            gain->setPlayConfigDetails(2, 2, sr, bs);
            gain->prepareToPlay(sr, bs);
            if (hasParam("gain_linear"))
                gain->setGainLinear(juce::jlimit(0.0f, 4.0f, getParam("gain_linear", 1.0f)));
            else if (hasParam("gain_db"))
                gain->setGainDecibels(juce::jlimit(-60.0f, 24.0f, getParam("gain_db", 0.0f)));
            else
                gain->setGainDecibels(juce::jlimit(-60.0f, 24.0f, getParam("gain", 0.0f)));
            gain->reset(); // Apply immediately without startup ramp lag
            slot.processor = std::move(gain);
        }
        else if (rawType == "pan")
        {
            auto panProc = std::make_unique<Audio::PanProcessor>();
            panProc->setPlayConfigDetails(2, 2, sr, bs);
            panProc->prepareToPlay(sr, bs);
            panProc->setPan(getParam("pan", 0.0f));
            panProc->reset(); // Apply immediately without startup ramp lag
            slot.processor = std::move(panProc);
        }
        else if (rawType == "ms" || rawType == "midside" || rawType == "mid_side"
                 || rawType == "stereowidth" || rawType == "stereo_width" || rawType == "width")
        {
            auto ms = std::make_unique<Audio::MSProcessor>();
            ms->setPlayConfigDetails(2, 2, sr, bs);
            ms->setWidth(getParam("width", 1.0f));
            ms->setMidGain(hasParam("mid_gain") ? getParam("mid_gain", 0.0f) : getParam("mid_gain_db", 0.0f));
            ms->setSideGain(hasParam("side_gain") ? getParam("side_gain", 0.0f) : getParam("side_gain_db", 0.0f));
            ms->setXoverHz(hasParam("xover_hz") ? getParam("xover_hz", 0.0f) : getParam("bass_mono_hz", 0.0f));
            ms->setEnabled(enabled);
            ms->prepareToPlay(sr, bs);
            ms->reset();
            slot.processor = std::move(ms);
        }
        else if (rawType == "filter")
        {
            auto flt = std::make_unique<AudioTrackFilterProcessor>();
            flt->setPlayConfigDetails(2, 2, sr, bs);
            flt->setCutoffNormalizedOrHz(getParam("cutoff", 0.7f));
            flt->setResonance(getParam("resonance", 0.25f));
            flt->setMix(getParam("mix", 1.0f));
            flt->prepareToPlay(sr, bs);
            slot.processor = std::move(flt);
        }
        else if (rawType == "chorus")
        {
            auto chr = std::make_unique<AudioTrackChorusProcessor>();
            chr->setPlayConfigDetails(2, 2, sr, bs);
            chr->setRate(getParam("rate", 1.2f));
            chr->setDepth(getParam("depth", 0.45f));
            chr->setMix(getParam("mix", 0.35f));
            chr->prepareToPlay(sr, bs);
            slot.hasTail = true;
            slot.processor = std::move(chr);
        }

        if (slot.processor)
        {
            if (slot.enabled && slot.hasTail)
                chain->hasAnyTail = true;
            chain->slots.push_back(std::move(slot));
        }
    }

    if (chain->slots.empty())
        return nullptr;

    return chain;
}

bool AudioTrackEngine::setTrackFXChain(int trackId, const juce::var& chainJson)
{
    auto track = findTrack(trackId);
    if (!track)
        return false;

    const auto* arr = chainJson.getArray();
    const bool isEmptyRequest = (arr == nullptr || arr->isEmpty());
    auto curChain = track->getFxChainSnapshot();

    if (isEmptyRequest)
    {
        if (!curChain)
            return true; // Already empty - zero-churn no-op
        if (auto oldChain = track->swapFxChainSnapshot(nullptr))
            retireFxChain(std::move(oldChain));
        return true;
    }

    const double sr = preparedSampleRate.load(std::memory_order_acquire);
    const int bs = preparedBlockSize.load(std::memory_order_acquire);
    const juce::String normalizedJson = juce::JSON::toString(chainJson, true);
    if (curChain
        && !curChain->liveParamsMutated.load(std::memory_order_acquire)
        && curChain->sourceJson == normalizedJson
        && std::abs(curChain->preparedSampleRate - sr) < 0.5
        && curChain->preparedBlockSize >= bs)
    {
        return true; // Identical chain already prepared at current rate -- preserve live reverb/delay tails!
    }

    auto nextChain = buildPreparedFxChain(chainJson, sr, bs);
    auto oldChain = track->swapFxChainSnapshot(std::move(nextChain));
    if (oldChain)
        retireFxChain(std::move(oldChain));
    return true;
}

bool AudioTrackEngine::setTrackFXChainFromJsonString(int trackId, const juce::String& jsonText)
{
    if (jsonText.trim().isEmpty())
    {
        clearTrackFXChain(trackId);
        return hasTrack(trackId);
    }
    return setTrackFXChain(trackId, juce::JSON::parse(jsonText));
}

bool AudioTrackEngine::setTrackFXParameterLive(int trackId,
                                               const juce::String& slotId,
                                               const juce::String& paramKey,
                                               float value) noexcept
{
    auto track = findTrack(trackId);
    if (!track)
        return false;
    auto fx = track->getFxChainSnapshot();
    if (!fx)
        return false;
    return fx->updateSlotParameter(slotId, paramKey, value);
}

void AudioTrackEngine::clearTrackFXChain(int trackId)
{
    if (auto track = findTrack(trackId))
    {
        if (auto oldChain = track->swapFxChainSnapshot(nullptr))
            retireFxChain(std::move(oldChain));
    }
}

juce::String AudioTrackEngine::getTrackFXChainJson(int trackId) const
{
    if (auto track = findTrack(trackId))
    {
        if (auto fx = track->getFxChainSnapshot())
            return fx->exportCurrentJson();
    }
    return {};
}

int AudioTrackEngine::getTrackFXCount(int trackId) const
{
    if (auto track = findTrack(trackId))
    {
        if (auto fx = track->getFxChainSnapshot())
            return static_cast<int>(fx->slots.size());
    }
    return 0;
}

void AudioTrackEngine::resetAllTrackDspStates()
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return;

    const double sr = preparedSampleRate.load(std::memory_order_acquire);
    for (const auto& t : *snapshot)
    {
        if (!t)
            continue;
        t->hpf.reset();
        t->continuousHpf.reset();
        t->continuousLpf.reset();
        const double safeSr = (sr > 0.0) ? sr : 44100.0;
        t->smoothedGainTrim.reset(safeSr, 0.005);
        t->smoothedGainTrimSampleRate = safeSr;
        t->smoothedGainTrim.setCurrentAndTargetValue(
            juce::Decibels::decibelsToGain(sanitizeGainTrimDb(t->gainTrimDb.load(std::memory_order_relaxed))));
        t->trackSmoothersInitialized = false;
        t->trackSmoothersSampleRate = 0.0;
        t->hadClipSignalPrevBlock = false;
        if (auto clips = t->getClipsSnapshot())
        {
            for (const auto& entry : *clips)
                entry.lastLinearGain.store(-1.0f);
        }
        t->fxStateDirty = false;
        t->dspResetRequested.store(false, std::memory_order_relaxed);
        if (auto fx = t->getFxChainSnapshot())
            fx->reset();
        t->inputPeak.store(0.0f, std::memory_order_relaxed);
        t->inputRms.store(0.0f, std::memory_order_relaxed);
        t->outputPeak.store(0.0f, std::memory_order_relaxed);
        t->outputRms.store(0.0f, std::memory_order_relaxed);
        t->inputPeakL.store(0.0f, std::memory_order_relaxed);
        t->inputPeakR.store(0.0f, std::memory_order_relaxed);
        t->inputRmsL.store(0.0f, std::memory_order_relaxed);
        t->inputRmsR.store(0.0f, std::memory_order_relaxed);
        t->outputPeakL.store(0.0f, std::memory_order_relaxed);
        t->outputPeakR.store(0.0f, std::memory_order_relaxed);
        t->outputRmsL.store(0.0f, std::memory_order_relaxed);
        t->outputRmsR.store(0.0f, std::memory_order_relaxed);
    }
}

void AudioTrackEngine::requestAllTrackDspReset()
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return;

    for (const auto& t : *snapshot)
    {
        if (t)
            t->dspResetRequested.store(true, std::memory_order_release);
    }
}

AudioTrackMeters AudioTrackEngine::getTrackMeters(int trackId) const
{
    AudioTrackMeters m;
    if (auto t = findTrack(trackId))
    {
        m.inputPeak = t->inputPeak.load(std::memory_order_relaxed);
        m.inputRms = t->inputRms.load(std::memory_order_relaxed);
        m.outputPeak = t->outputPeak.load(std::memory_order_relaxed);
        m.outputRms = t->outputRms.load(std::memory_order_relaxed);
        m.inputPeakL = t->inputPeakL.load(std::memory_order_relaxed);
        m.inputPeakR = t->inputPeakR.load(std::memory_order_relaxed);
        m.inputRmsL = t->inputRmsL.load(std::memory_order_relaxed);
        m.inputRmsR = t->inputRmsR.load(std::memory_order_relaxed);
        m.outputPeakL = t->outputPeakL.load(std::memory_order_relaxed);
        m.outputPeakR = t->outputPeakR.load(std::memory_order_relaxed);
        m.outputRmsL = t->outputRmsL.load(std::memory_order_relaxed);
        m.outputRmsR = t->outputRmsR.load(std::memory_order_relaxed);
    }
    return m;
}

//==============================================================================
// Clip Management & Decoding
//==============================================================================

std::shared_ptr<const AudioTrackEngine::DecodedAudioAsset>
AudioTrackEngine::decodeAudioFile(const juce::File& file,
                                  juce::AudioFormatManager* externalFormatManager)
{
    if (!file.existsAsFile())
        return nullptr;

    std::unique_ptr<juce::AudioFormatReader> reader;
    if (externalFormatManager != nullptr)
    {
        reader.reset(externalFormatManager->createReaderFor(file));
    }
    else
    {
        const juce::ScopedLock sl(decodeLock);
        reader.reset(localFormatManager.createReaderFor(file));
    }

    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
        return nullptr;

    // Cap single clip decode at 30 minutes to guard against corrupt headers
    const int64_t maxSamples = static_cast<int64_t>(reader->sampleRate * 1800.0);
    const int numSamples = static_cast<int>(juce::jmin(reader->lengthInSamples, maxSamples));
    if (numSamples <= 0)
        return nullptr;

    auto decodedBuf = std::make_shared<juce::AudioBuffer<float>>(2, numSamples);
    decodedBuf->clear();

    if (reader->numChannels == 1)
    {
        reader->read(decodedBuf.get(), 0, numSamples, 0, true, false);
        decodedBuf->copyFrom(1, 0, *decodedBuf, 0, 0, numSamples);
    }
    else
    {
        reader->read(decodedBuf.get(), 0, numSamples, 0, true, true);
    }

    auto asset = std::make_shared<DecodedAudioAsset>();
    asset->buffer = std::move(decodedBuf);
    asset->sampleRate = reader->sampleRate;
    asset->numSamples = numSamples;
    asset->sourceChannels = (reader->numChannels >= 2) ? 2 : 1;
    return asset;
}

juce::String AudioTrackEngine::addClip(int trackId,
                                       const AudioClipData& clipIn,
                                       juce::AudioFormatManager* externalFormatManager)
{
    auto track = findTrack(trackId);
    if (!track)
        return {};

    AudioClipData clip = clipIn;
    if (clip.id.isEmpty())
        clip.id = juce::Uuid().toString();
    if (clip.recordedBpm <= 0.0)
        clip.recordedBpm = 120.0;
    clip.sourceOffsetSeconds = juce::jmax(0.0, clip.sourceOffsetSeconds);
    clip.startBeats = juce::jmax(0.0, clip.startBeats);
    clip.fadeInSeconds = juce::jmax(0.0, clip.fadeInSeconds);
    clip.fadeOutSeconds = juce::jmax(0.0, clip.fadeOutSeconds);
    clip.gainDb = juce::jlimit(-60.0f, 24.0f, clip.gainDb);
    sanitizeLoopletFracs(clip.loopStartFrac, clip.loopEndFrac);

    auto curClips = track->getClipsSnapshot();

    // Reuse already-decoded asset when updating an existing clip with the same canonical path
    std::shared_ptr<const DecodedAudioAsset> asset;
    if (curClips)
    {
        for (const auto& existing : *curClips)
        {
            if (existing.data.id == clip.id && existing.asset
                && (clip.filePath.isEmpty() || canonicalPathsEqual(existing.data.filePath, clip.filePath)))
            {
                asset = existing.asset;
                break;
            }
        }
    }

    if (!asset && clip.filePath.isNotEmpty() && juce::File::isAbsolutePath(clip.filePath))
        asset = decodeAudioFile(juce::File(clip.filePath), externalFormatManager);

    if (asset && clip.durationSeconds <= 0.0)
    {
        const double totalFileSec = static_cast<double>(asset->numSamples) / asset->sampleRate;
        clip.durationSeconds = juce::jmax(0.0, totalFileSec - clip.sourceOffsetSeconds);
    }

    if (clip.name.isEmpty() && clip.filePath.isNotEmpty())
        clip.name = juce::File(clip.filePath).getFileNameWithoutExtension();

    auto nextClips = std::make_shared<ClipList>(curClips ? *curClips : ClipList{});

    // Replace if same clipId already exists
    bool replaced = false;
    for (auto& existing : *nextClips)
    {
        if (existing.data.id == clip.id)
        {
            const auto prevPath = existing.data.filePath;
            existing.data = clip;
            if (!asset && existing.asset && !juce::File::isAbsolutePath(clip.filePath) && prevPath.isNotEmpty())
                existing.data.filePath = prevPath;
            if (asset)
                existing.asset = asset;
            if (!existing.liveGainDb)
                existing.liveGainDb = std::make_shared<std::atomic<float>>(clip.gainDb);
            else
                existing.liveGainDb->store(clip.gainDb, std::memory_order_relaxed);
            replaced = true;
            break;
        }
    }
    if (!replaced)
    {
        ClipEntry newEntry;
        newEntry.data = clip;
        newEntry.asset = std::move(asset);
        newEntry.liveGainDb = std::make_shared<std::atomic<float>>(clip.gainDb);
        newEntry.lastLinearGain.store(-1.0f);
        nextClips->push_back(std::move(newEntry));
    }

    track->setClipsSnapshot(std::move(nextClips));
    return clip.id;
}

juce::String AudioTrackEngine::addClipFromBuffer(int trackId,
                                                 const AudioClipData& clipIn,
                                                 std::shared_ptr<const juce::AudioBuffer<float>> buffer,
                                                 double bufferSampleRate)
{
    auto track = findTrack(trackId);
    if (!track || !buffer || buffer->getNumSamples() <= 0 || bufferSampleRate <= 0.0)
        return {};

    // Normalize to 2-channel stereo asset so playback path is uniform
    const int origChannels = (buffer->getNumChannels() >= 2) ? 2 : 1;
    std::shared_ptr<const juce::AudioBuffer<float>> stereoBuf;
    if (buffer->getNumChannels() >= 2)
    {
        stereoBuf = std::move(buffer);
    }
    else
    {
        auto promoted = std::make_shared<juce::AudioBuffer<float>>(2, buffer->getNumSamples());
        promoted->copyFrom(0, 0, *buffer, 0, 0, buffer->getNumSamples());
        promoted->copyFrom(1, 0, *buffer, 0, 0, buffer->getNumSamples());
        stereoBuf = std::move(promoted);
    }

    auto asset = std::make_shared<DecodedAudioAsset>();
    asset->numSamples = stereoBuf->getNumSamples();
    asset->sampleRate = bufferSampleRate;
    asset->buffer = std::move(stereoBuf);
    asset->sourceChannels = origChannels;

    AudioClipData clip = clipIn;
    if (clip.id.isEmpty())
        clip.id = juce::Uuid().toString();
    if (clip.recordedBpm <= 0.0)
        clip.recordedBpm = 120.0;
    clip.sourceOffsetSeconds = juce::jmax(0.0, clip.sourceOffsetSeconds);
    clip.startBeats = juce::jmax(0.0, clip.startBeats);
    clip.fadeInSeconds = juce::jmax(0.0, clip.fadeInSeconds);
    clip.fadeOutSeconds = juce::jmax(0.0, clip.fadeOutSeconds);
    clip.gainDb = juce::jlimit(-60.0f, 24.0f, clip.gainDb);
    sanitizeLoopletFracs(clip.loopStartFrac, clip.loopEndFrac);

    if (clip.durationSeconds <= 0.0)
    {
        const double totalSec = static_cast<double>(asset->numSamples) / asset->sampleRate;
        clip.durationSeconds = juce::jmax(0.0, totalSec - clip.sourceOffsetSeconds);
    }

    auto curClips = track->getClipsSnapshot();
    auto nextClips = std::make_shared<ClipList>(curClips ? *curClips : ClipList{});
    bool replaced = false;
    for (auto& existing : *nextClips)
    {
        if (existing.data.id == clip.id)
        {
            existing.data = clip;
            existing.asset = asset;
            if (!existing.liveGainDb)
                existing.liveGainDb = std::make_shared<std::atomic<float>>(clip.gainDb);
            else
                existing.liveGainDb->store(clip.gainDb, std::memory_order_relaxed);
            replaced = true;
            break;
        }
    }
    if (!replaced)
    {
        ClipEntry newEntry;
        newEntry.data = clip;
        newEntry.asset = std::move(asset);
        newEntry.liveGainDb = std::make_shared<std::atomic<float>>(clip.gainDb);
        newEntry.lastLinearGain.store(-1.0f);
        nextClips->push_back(std::move(newEntry));
    }
    track->setClipsSnapshot(std::move(nextClips));
    return clip.id;
}

bool AudioTrackEngine::updateClip(int trackId, const AudioClipData& clip)
{
    auto track = findTrack(trackId);
    if (!track || clip.id.isEmpty())
        return false;

    auto curClips = track->getClipsSnapshot();
    if (!curClips)
        return false;

    auto nextClips = std::make_shared<ClipList>(*curClips);
    bool updated = false;

    for (auto& entry : *nextClips)
    {
        if (entry.data.id == clip.id)
        {
            const juce::String prevPath = entry.data.filePath;
            const bool hasNewAbsPath = clip.filePath.isNotEmpty() && juce::File::isAbsolutePath(clip.filePath);
            const bool pathChanged = hasNewAbsPath && !canonicalPathsEqual(prevPath, clip.filePath);

            entry.data = clip;
            entry.data.startBeats = juce::jmax(0.0, entry.data.startBeats);
            entry.data.sourceOffsetSeconds = juce::jmax(0.0, entry.data.sourceOffsetSeconds);
            entry.data.fadeInSeconds = juce::jmax(0.0, entry.data.fadeInSeconds);
            entry.data.fadeOutSeconds = juce::jmax(0.0, entry.data.fadeOutSeconds);
            entry.data.gainDb = juce::jlimit(-60.0f, 24.0f, entry.data.gainDb);
            sanitizeLoopletFracs(entry.data.loopStartFrac, entry.data.loopEndFrac);
            if (!entry.liveGainDb)
                entry.liveGainDb = std::make_shared<std::atomic<float>>(entry.data.gainDb);
            else
                entry.liveGainDb->store(entry.data.gainDb, std::memory_order_relaxed);

            if (pathChanged)
            {
                if (auto decoded = decodeAudioFile(juce::File(clip.filePath), nullptr))
                {
                    if (entry.asset)
                        retireAsset(entry.asset);
                    entry.asset = std::move(decoded);
                }
                else if (entry.asset && prevPath.isNotEmpty())
                    entry.data.filePath = prevPath; // Preserve valid decoded asset if new path is unreadable
            }
            else if (!hasNewAbsPath && entry.asset && prevPath.isNotEmpty())
            {
                // Never overwrite a valid decoded clip's resolved absolute path with an unresolved relative path
                entry.data.filePath = prevPath;
            }
            updated = true;
            break;
        }
    }

    if (updated)
        track->setClipsSnapshot(std::move(nextClips));

    return updated;
}

bool AudioTrackEngine::setClipGainDbLive(int trackId, const juce::String& clipId, float gainDb) noexcept
{
    if (clipId.isEmpty())
        return false;

    auto track = findTrack(trackId);
    if (!track)
        return false;

    auto clips = track->getClipsSnapshot();
    if (!clips)
        return false;

    const float clamped = std::isfinite(gainDb) ? juce::jlimit(-60.0f, 24.0f, gainDb) : 0.0f;
    for (const auto& entry : *clips)
    {
        if (entry.data.id == clipId && entry.liveGainDb)
        {
            entry.liveGainDb->store(clamped, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool AudioTrackEngine::setClipGainDbLive(int trackId, int clipId, float gainDb) noexcept
{
    if (clipId < 0)
        return false;

    auto track = findTrack(trackId);
    if (!track)
        return false;

    auto clips = track->getClipsSnapshot();
    if (!clips || clips->empty())
        return false;

    const float clamped = std::isfinite(gainDb) ? juce::jlimit(-60.0f, 24.0f, gainDb) : 0.0f;
    for (const auto& entry : *clips)
    {
        if (stringMatchesDecimalInt(entry.data.id, clipId) && entry.liveGainDb)
        {
            entry.liveGainDb->store(clamped, std::memory_order_relaxed);
            return true;
        }
    }

    if (static_cast<size_t>(clipId) < clips->size())
    {
        const auto& entry = (*clips)[static_cast<size_t>(clipId)];
        if (entry.liveGainDb)
        {
            entry.liveGainDb->store(clamped, std::memory_order_relaxed);
            return true;
        }
    }
    return false;
}

bool AudioTrackEngine::removeClip(int trackId, const juce::String& clipId)
{
    auto track = findTrack(trackId);
    if (!track || clipId.isEmpty())
        return false;

    auto curClips = track->getClipsSnapshot();
    if (!curClips)
        return false;

    auto nextClips = std::make_shared<ClipList>();
    nextClips->reserve(curClips->size());
    bool removed = false;

    for (const auto& entry : *curClips)
    {
        if (entry.data.id == clipId)
        {
            removed = true;
            if (entry.asset)
                retireAsset(entry.asset);
        }
        else
        {
            nextClips->push_back(entry);
        }
    }

    if (removed)
        track->setClipsSnapshot(std::move(nextClips));

    return removed;
}

bool AudioTrackEngine::moveClipToTrack(int fromTrackId,
                                       int toTrackId,
                                       const juce::String& clipId,
                                       double newStartBeats)
{
    auto srcTrack = findTrack(fromTrackId);
    auto dstTrack = findTrack(toTrackId);
    if (!srcTrack || !dstTrack || clipId.isEmpty())
        return false;

    auto srcClips = srcTrack->getClipsSnapshot();
    if (!srcClips)
        return false;

    if (fromTrackId == toTrackId)
    {
        auto nextClips = std::make_shared<ClipList>(*srcClips);
        for (auto& entry : *nextClips)
        {
            if (entry.data.id == clipId)
            {
                entry.data.startBeats = juce::jmax(0.0, newStartBeats);
                srcTrack->setClipsSnapshot(std::move(nextClips));
                return true;
            }
        }
        return false;
    }

    ClipEntry movedEntry;
    bool found = false;
    auto nextSrc = std::make_shared<ClipList>();
    nextSrc->reserve(srcClips->size());

    for (const auto& entry : *srcClips)
    {
        if (entry.data.id == clipId)
        {
            movedEntry = entry;
            movedEntry.data.startBeats = juce::jmax(0.0, newStartBeats);
            found = true;
        }
        else
        {
            nextSrc->push_back(entry);
        }
    }

    if (!found)
        return false;

    auto dstClips = dstTrack->getClipsSnapshot();
    auto nextDst = std::make_shared<ClipList>(dstClips ? *dstClips : ClipList{});
    nextDst->push_back(std::move(movedEntry));

    srcTrack->setClipsSnapshot(std::move(nextSrc));
    dstTrack->setClipsSnapshot(std::move(nextDst));
    return true;
}

void AudioTrackEngine::clearTrackClips(int trackId)
{
    if (auto track = findTrack(trackId))
    {
        if (auto curClips = track->getClipsSnapshot())
        {
            for (const auto& entry : *curClips)
                if (entry.asset)
                    retireAsset(entry.asset);
        }
        track->setClipsSnapshot(std::make_shared<ClipList>());
    }
}

void AudioTrackEngine::retireAsset(std::shared_ptr<const DecodedAudioAsset> asset)
{
    if (!asset)
        return;
    const juce::SpinLock::ScopedLockType sl(retiredAssetsLock);
    retiredAssets.push_back(std::move(asset));
}

void AudioTrackEngine::retireFxChain(TrackFxChainPtr chain)
{
    if (!chain)
        return;
    const juce::SpinLock::ScopedLockType sl(retiredFxChainsLock);
    retiredFxChains.push_back(std::move(chain));
}

void AudioTrackEngine::retireTrackAssets(const TrackPtr& track)
{
    if (!track)
        return;
    if (auto clips = track->getClipsSnapshot())
    {
        const juce::SpinLock::ScopedLockType sl(retiredAssetsLock);
        for (const auto& entry : *clips)
        {
            if (entry.asset)
                retiredAssets.push_back(entry.asset);
        }
    }
    if (auto oldFx = track->swapFxChainSnapshot(nullptr))
        retireFxChain(std::move(oldFx));
}

int AudioTrackEngine::collectRetiredAssets()
{
    std::vector<std::shared_ptr<const DecodedAudioAsset>> readyToFree;
    {
        const juce::SpinLock::ScopedLockType sl(retiredAssetsLock);
        if (!retiredAssets.empty())
        {
            std::vector<std::shared_ptr<const DecodedAudioAsset>> stillInUse;
            stillInUse.reserve(retiredAssets.size());
            for (auto& asset : retiredAssets)
            {
                if (!asset)
                    continue;
                // Only destroy buffers whose refcount dropped to 1 (solely owned by retiredAssets),
                // guaranteeing any in-flight audio-thread block has released its reference first.
                if (asset.use_count() <= 1)
                    readyToFree.push_back(std::move(asset));
                else
                    stillInUse.push_back(std::move(asset));
            }
            retiredAssets = std::move(stillInUse);
        }
    }

    std::vector<TrackFxChainPtr> fxReadyToFree;
    {
        const juce::SpinLock::ScopedLockType sl(retiredFxChainsLock);
        if (!retiredFxChains.empty())
        {
            std::vector<TrackFxChainPtr> fxStillInUse;
            fxStillInUse.reserve(retiredFxChains.size());
            for (auto& chain : retiredFxChains)
            {
                if (!chain)
                    continue;
                if (chain.use_count() <= 1)
                    fxReadyToFree.push_back(std::move(chain));
                else
                    fxStillInUse.push_back(std::move(chain));
            }
            retiredFxChains = std::move(fxStillInUse);
        }
    }

    const int freedCount = static_cast<int>(readyToFree.size() + fxReadyToFree.size());
    readyToFree.clear();   // Free large AudioBuffers outside all locks on message/UI thread
    fxReadyToFree.clear(); // Free retired DSP processor chains outside all locks on message/UI thread
    return freedCount;
}

size_t AudioTrackEngine::getRetiredAssetCount() const
{
    const juce::SpinLock::ScopedLockType sl(retiredAssetsLock);
    return retiredAssets.size();
}

size_t AudioTrackEngine::getRetiredFxChainCount() const
{
    const juce::SpinLock::ScopedLockType sl(retiredFxChainsLock);
    return retiredFxChains.size();
}

bool AudioTrackEngine::getClipDecodedView(int trackId, const juce::String& clipId, DecodedClipView& outView) const
{
    auto track = findTrack(trackId);
    if (!track || clipId.isEmpty())
        return false;

    auto clips = track->getClipsSnapshot();
    if (!clips)
        return false;

    for (const auto& entry : *clips)
    {
        if (entry.data.id == clipId && entry.asset && entry.asset->buffer && entry.asset->numSamples > 0)
        {
            outView.buffer = entry.asset->buffer;
            outView.sampleRate = entry.asset->sampleRate;
            outView.numSamples = entry.asset->numSamples;
            outView.sourceChannels = entry.asset->sourceChannels;
            return true;
        }
    }
    return false;
}

std::vector<AudioClipData> AudioTrackEngine::getTrackClips(int trackId) const
{
    std::vector<AudioClipData> result;
    auto track = findTrack(trackId);
    if (!track)
        return result;

    auto clips = track->getClipsSnapshot();
    if (!clips)
        return result;

    result.reserve(clips->size());
    for (const auto& entry : *clips)
    {
        AudioClipData d = entry.data;
        if (entry.liveGainDb)
            d.gainDb = entry.liveGainDb->load(std::memory_order_relaxed);
        result.push_back(std::move(d));
    }

    return result;
}

bool AudioTrackEngine::hasAnyClips() const
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return false;

    for (const auto& t : *snapshot)
    {
        if (!t)
            continue;
        auto clips = t->getClipsSnapshot();
        if (clips && !clips->empty())
            return true;
    }
    return false;
}

bool AudioTrackEngine::hasAnyArmedTrack() const
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return false;

    for (const auto& t : *snapshot)
    {
        if (t && t->armed.load(std::memory_order_relaxed))
            return true;
    }
    return false;
}

int AudioTrackEngine::getRequiredInputChannelsForArmedTracks() const
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return 1;

    int required = 1;
    for (const auto& t : *snapshot)
    {
        if (!t || !t->armed.load(std::memory_order_relaxed))
            continue;
        const int ch = juce::jmax(0, t->inputChannelIndex.load(std::memory_order_relaxed));
        const int width = t->isStereoInput.load(std::memory_order_relaxed) ? 2 : 1;
        required = juce::jmax(required, ch + width);
    }
    return juce::jlimit(1, 16, required);
}

AudioTrackEngine::RecordingSessionListPtr AudioTrackEngine::getRecordingsSnapshot() const
{
    const juce::SpinLock::ScopedLockType sl(recordingSnapshotLock);
    return activeRecordingsSnapshot;
}

bool AudioTrackEngine::hasAnySoloedTrack() const
{
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return false;

    for (const auto& t : *snapshot)
    {
        if (t && t->soloed.load(std::memory_order_relaxed))
            return true;
    }
    return false;
}

double AudioTrackEngine::getTotalDurationSeconds(double nativeBpm, double playbackRateRatio) const
{
    const double safeBpm = juce::jlimit(20.0, 320.0, nativeBpm > 0.0 ? nativeBpm : 120.0);
    const double safeRatio = juce::jlimit(0.25, 4.0, playbackRateRatio > 0.0 ? playbackRateRatio : 1.0);
    const double nativeSecPerBeat = 60.0 / safeBpm;

    double maxEndSec = 0.0;
    auto snapshot = getTracksSnapshot();
    if (!snapshot)
        return 0.0;

    for (const auto& t : *snapshot)
    {
        if (!t)
            continue;
        auto clips = t->getClipsSnapshot();
        if (!clips)
            continue;
        for (const auto& entry : *clips)
        {
            double clipDurSec = entry.data.durationSeconds;
            if (clipDurSec <= 0.0 && entry.asset && entry.asset->sampleRate > 0.0)
            {
                const double assetSec = static_cast<double>(entry.asset->numSamples) / entry.asset->sampleRate;
                clipDurSec = juce::jmax(0.0, assetSec - entry.data.sourceOffsetSeconds);
            }
            if (clipDurSec <= 0.0)
                continue;

            // Beat-anchored start in native seconds + original-speed duration mapped into native timeline seconds
            const double startNativeSec = juce::jmax(0.0, entry.data.startBeats) * nativeSecPerBeat;
            const double endNativeSec = startNativeSec + clipDurSec * safeRatio;
            maxEndSec = juce::jmax(maxEndSec, endNativeSec);
        }
    }

    return maxEndSec;
}

//==============================================================================
// Multi-Track Lock-Free 24-Bit WAV Recording
//==============================================================================

bool AudioTrackEngine::startRecording(const juce::File& recordingsDir,
                                      double startBeats,
                                      double recordedBpm,
                                      double sampleRate,
                                      int roundTripLatencySamples)
{
    if (isRecording())
        return false;

    const double sr = (sampleRate > 0.0) ? sampleRate : preparedSampleRate.load(std::memory_order_acquire);
    if (sr <= 0.0)
        return false;

    auto tracks = getTracksSnapshot();
    if (!tracks || tracks->empty())
        return false;

    std::vector<TrackPtr> armedTracks;
    for (const auto& t : *tracks)
    {
        if (t && t->armed.load(std::memory_order_relaxed))
            armedTracks.push_back(t);
    }

    if (armedTracks.empty())
        return false;

    juce::File targetDir = recordingsDir;
    if (targetDir == juce::File())
    {
        targetDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                        .getChildFile("Apollo")
                        .getChildFile("Recordings");
    }
    if (!targetDir.createDirectory())
        return false;

    if (!recordingThread.isThreadRunning())
        recordingThread.startThread(juce::Thread::Priority::normal);

    const double safeBpm = juce::jlimit(20.0, 320.0, recordedBpm > 0.0 ? recordedBpm : 120.0);
    const juce::String stamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
    const int takeNum = takeCounter.fetch_add(1, std::memory_order_relaxed);

    juce::WavAudioFormat wavFormat;
    auto newSessions = std::make_shared<RecordingSessionList>();
    newSessions->reserve(armedTracks.size());

    for (const auto& t : armedTracks)
    {
        const juce::String trackName = t->getNameCopy();
        const juce::String safeStem = sanitizeFilenameToken(trackName);
        const int numCh = t->isStereoInput.load(std::memory_order_relaxed) ? 2 : 1;

        juce::File wavFile = targetDir.getChildFile(
            safeStem + "_take" + juce::String(takeNum) + "_" + stamp + "_t" + juce::String(t->trackId) + ".wav");
        int collisionIdx = 1;
        while (wavFile.existsAsFile())
        {
            wavFile = targetDir.getChildFile(
                safeStem + "_take" + juce::String(takeNum) + "_" + stamp + "_t" + juce::String(t->trackId)
                + "_" + juce::String(collisionIdx++) + ".wav");
        }

        std::unique_ptr<juce::FileOutputStream> outStream(wavFile.createOutputStream());
        if (!outStream || !outStream->openedOk())
            continue;

        std::unique_ptr<juce::AudioFormatWriter> wavWriter(
            wavFormat.createWriterFor(outStream.get(), sr, static_cast<unsigned int>(numCh), 24, {}, 0));
        if (!wavWriter)
            continue;

        outStream.release(); // wavWriter now owns outStream

        auto session = std::make_shared<ActiveRecordingSession>();
        session->trackId = t->trackId;
        session->trackName = trackName;
        session->outputFile = wavFile;
        session->startBeats = juce::jmax(0.0, startBeats);
        session->recordedBpm = safeBpm;
        session->sampleRate = sr;
        session->numChannels = numCh;
        session->roundTripLatencySamples = juce::jmax(0, roundTripLatencySamples);
        session->samplesPerPeak = juce::jmax(256, static_cast<int>(std::round(sr * 0.02))); // ~50 peaks/sec
        session->writer = std::make_unique<juce::AudioFormatWriter::ThreadedWriter>(
            wavWriter.release(), recordingThread, 262144);

        newSessions->push_back(std::move(session));
    }

    if (newSessions->empty())
        return false;

    {
        const juce::SpinLock::ScopedLockType sl(recordingSnapshotLock);
        activeRecordingsSnapshot = std::move(newSessions);
        recordingActive.store(true, std::memory_order_release);
    }

    return true;
}

std::vector<std::pair<int, AudioClipData>> AudioTrackEngine::finishRecording(bool autoAddClipsToTracks)
{
    RecordingSessionListPtr finishedSessions;
    {
        const juce::SpinLock::ScopedLockType sl(recordingSnapshotLock);
        recordingActive.store(false, std::memory_order_release);
        finishedSessions = std::move(activeRecordingsSnapshot);
        activeRecordingsSnapshot.reset();
    }

    if (!finishedSessions || finishedSessions->empty())
        return {};

    // Ensure any in-flight audio-thread writer->write() call has exited before tearing down ThreadedWriters.
    // Move writers out under recordingWriterLock, then destroy them outside the lock so FIFO flush never holds any lock.
    std::vector<std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter>> writersToFlush;
    writersToFlush.reserve(finishedSessions->size());
    {
        const juce::SpinLock::ScopedLockType wl(recordingWriterLock);
        for (const auto& session : *finishedSessions)
        {
            if (session && session->writer)
                writersToFlush.push_back(std::move(session->writer));
        }
    }
    // Destroy ThreadedWriters outside all locks so background FIFO flushes & finalizes WAV headers cleanly
    writersToFlush.clear();

    std::vector<std::pair<int, AudioClipData>> createdClips;
    createdClips.reserve(finishedSessions->size());

    for (const auto& session : *finishedSessions)
    {
        if (!session)
            continue;

        const int64_t totalWritten = session->samplesWritten.load(std::memory_order_acquire);
        if (totalWritten <= 0 || !session->outputFile.existsAsFile())
        {
            if (session->outputFile.existsAsFile())
                session->outputFile.deleteFile();
            continue;
        }

        // Non-destructive round-trip latency compensation via sourceOffsetSeconds
        const int64_t latencySamples = (session->roundTripLatencySamples > 0
                                        && totalWritten > static_cast<int64_t>(session->roundTripLatencySamples))
            ? static_cast<int64_t>(session->roundTripLatencySamples)
            : 0;

        const double sourceOffsetSec = static_cast<double>(latencySamples) / session->sampleRate;
        const double durationSec = static_cast<double>(totalWritten - latencySamples) / session->sampleRate;

        AudioClipData clip;
        clip.id = juce::Uuid().toString();
        clip.name = session->outputFile.getFileNameWithoutExtension();
        clip.filePath = session->outputFile.getFullPathName();
        clip.startBeats = session->startBeats;
        clip.recordedBpm = session->recordedBpm;
        clip.sourceOffsetSeconds = sourceOffsetSec;
        clip.durationSeconds = durationSec;
        clip.gainDb = 0.0f;
        clip.fadeInSeconds = 0.0;
        clip.fadeOutSeconds = 0.0;
        clip.muted = false;
        clip.colour = session->colour;

        if (autoAddClipsToTracks)
            addClip(session->trackId, clip);

        createdClips.emplace_back(session->trackId, std::move(clip));
    }

    return createdClips;
}

std::vector<LiveRecordingSnapshot> AudioTrackEngine::getLiveRecordingSnapshots() const
{
    std::vector<LiveRecordingSnapshot> snapshots;
    // O(1) snapshot grab - NEVER holds any lock across heap allocations or peak copying,
    // so 30-60 Hz UI waveform polling NEVER contends with audio-thread WAV recording!
    auto sessions = getRecordingsSnapshot();
    if (!sessions || sessions->empty())
        return snapshots;

    snapshots.reserve(sessions->size());
    for (const auto& s : *sessions)
    {
        if (!s)
            continue;

        LiveRecordingSnapshot snap;
        snap.trackId = s->trackId;
        snap.startBeats = s->startBeats;
        snap.recordedBpm = s->recordedBpm;
        const int64_t written = s->samplesWritten.load(std::memory_order_acquire);
        snap.durationSeconds = (s->sampleRate > 0.0) ? (static_cast<double>(written) / s->sampleRate) : 0.0;

        const int count = juce::jlimit(0, ActiveRecordingSession::kMaxLivePeaks,
                                       s->peakCount.load(std::memory_order_acquire));
        snap.peakEnvelope.assign(s->peakRing.begin(), s->peakRing.begin() + count);
        snapshots.push_back(std::move(snap));
    }

    return snapshots;
}

//==============================================================================
// Metronome Click & Count-In
//==============================================================================

void AudioTrackEngine::resetClickPhase()
{
    clickPhaseResetRequested.store(true, std::memory_order_release);
}

void AudioTrackEngine::startCountIn(int bars, double bpm)
{
    const int clampedBars = juce::jlimit(1, 4, bars);
    const int beatsPerBar = timeSigNumerator.load(std::memory_order_relaxed);
    countInBpm.store(juce::jlimit(20.0, 320.0, bpm > 0.0 ? bpm : 120.0), std::memory_order_relaxed);
    countInTotalBeats.store(static_cast<double>(clampedBars * beatsPerBar), std::memory_order_relaxed);
    countInElapsedBeats.store(0.0, std::memory_order_relaxed);
    countInFinishedFlag.store(false, std::memory_order_relaxed);
    clickPhaseResetRequested.store(true, std::memory_order_release);
    countingIn.store(true, std::memory_order_release);
}

void AudioTrackEngine::cancelCountIn()
{
    countingIn.store(false, std::memory_order_release);
    countInFinishedFlag.store(false, std::memory_order_release);
    countInElapsedBeats.store(0.0, std::memory_order_relaxed);
    countInTotalBeats.store(0.0, std::memory_order_relaxed);
}

double AudioTrackEngine::getRemainingCountInBeats() const
{
    if (!countingIn.load(std::memory_order_acquire))
        return 0.0;
    return juce::jmax(0.0,
                      countInTotalBeats.load(std::memory_order_relaxed)
                      - countInElapsedBeats.load(std::memory_order_relaxed));
}

void AudioTrackEngine::triggerClickVoice(bool accent, int sampleOffset)
{
    clickVoiceActive = true;
    clickVoiceAccent = accent;
    clickVoicePhase = 0.0;
    clickVoiceEnv = 1.0;
    clickVoiceDelaySamples = juce::jmax(0, sampleOffset);
}

void AudioTrackEngine::renderMetronomeClick(const RenderContext& ctx,
                                            juce::AudioBuffer<float>& outputBuffer,
                                            int outputStartSample)
{
    const bool isCountIn = countingIn.load(std::memory_order_acquire);
    const bool clickOn = clickEnabled.load(std::memory_order_relaxed);

    if (clickPhaseResetRequested.exchange(false, std::memory_order_acq_rel))
    {
        lastTriggeredTransportBeat = -1;
        lastTriggeredCountInBeat = -1;
    }

    if (!isCountIn && (!clickOn || !ctx.transportPlaying))
    {
        clickVoiceActive = false;
        lastTriggeredTransportBeat = -1;
        return;
    }

    const double sr = ctx.sampleRate;
    const int numSamples = ctx.numSamples;
    if (sr <= 0.0 || numSamples <= 0)
        return;

    const int beatsPerBar = juce::jmax(1, timeSigNumerator.load(std::memory_order_relaxed));
    const float vol = clickVolume.load(std::memory_order_relaxed);
    const double blockSec = static_cast<double>(numSamples) / sr;

    // Determine beat crossing(s) in this block
    if (isCountIn)
    {
        const double ciBpm = countInBpm.load(std::memory_order_relaxed);
        const double totalBeats = countInTotalBeats.load(std::memory_order_relaxed);
        const double b0 = countInElapsedBeats.load(std::memory_order_relaxed);
        const double beatsInBlock = blockSec * (ciBpm / 60.0);
        const double b1 = b0 + beatsInBlock;

        const int64_t nextBeat = static_cast<int64_t>(std::ceil(b0 - 1e-9));
        if (nextBeat >= 0 && static_cast<double>(nextBeat) < b1 - 1e-9
            && static_cast<double>(nextBeat) < totalBeats - 1e-9
            && nextBeat != lastTriggeredCountInBeat)
        {
            const double frac = (beatsInBlock > 1e-12)
                ? juce::jlimit(0.0, 1.0, (static_cast<double>(nextBeat) - b0) / beatsInBlock)
                : 0.0;
            const int sampleOffset = juce::jlimit(0, numSamples - 1,
                                                  static_cast<int>(std::llround(frac * static_cast<double>(numSamples))));
            triggerClickVoice((nextBeat % beatsPerBar) == 0, sampleOffset);
            lastTriggeredCountInBeat = nextBeat;
        }

        countInElapsedBeats.store(b1, std::memory_order_relaxed);
        if (b1 >= totalBeats - 1e-9)
        {
            countingIn.store(false, std::memory_order_release);
            countInFinishedFlag.store(true, std::memory_order_release);
        }
    }
    else if (clickOn && ctx.transportPlaying)
    {
        const double nativeBpm = juce::jlimit(20.0, 320.0, ctx.nativeBpm > 0.0 ? ctx.nativeBpm : 120.0);
        const double ratio = juce::jlimit(0.25, 4.0, ctx.playbackRateRatio > 0.0 ? ctx.playbackRateRatio : 1.0);
        const double effectiveBpm = nativeBpm * ratio;

        const double b0 = juce::jmax(0.0, ctx.blockStartSeconds) * (nativeBpm / 60.0);
        const double beatsInBlock = blockSec * (effectiveBpm / 60.0);
        const double b1 = b0 + beatsInBlock;

        // If transport looped backward, reset lastTriggeredTransportBeat
        if (lastTriggeredTransportBeat >= 0 && b0 < static_cast<double>(lastTriggeredTransportBeat) - 0.5)
            lastTriggeredTransportBeat = -1;

        const int64_t nextBeat = static_cast<int64_t>(std::ceil(b0 - 1e-9));
        if (nextBeat >= 0 && static_cast<double>(nextBeat) < b1 - 1e-9
            && nextBeat != lastTriggeredTransportBeat)
        {
            const double frac = (beatsInBlock > 1e-12)
                ? juce::jlimit(0.0, 1.0, (static_cast<double>(nextBeat) - b0) / beatsInBlock)
                : 0.0;
            const int sampleOffset = juce::jlimit(0, numSamples - 1,
                                                  static_cast<int>(std::llround(frac * static_cast<double>(numSamples))));
            triggerClickVoice((nextBeat % beatsPerBar) == 0, sampleOffset);
            lastTriggeredTransportBeat = nextBeat;
        }
    }

    if (!clickVoiceActive || vol <= 0.0001f)
        return;

    const double baseFreq = clickVoiceAccent ? 1500.0 : 1000.0;
    const double decayTimeSec = clickVoiceAccent ? 0.018 : 0.014;
    const double phaseInc = juce::MathConstants<double>::twoPi * baseFreq / sr;
    const double decayMult = std::exp(-1.0 / (decayTimeSec * sr));
    const float amp = (clickVoiceAccent ? 0.55f : 0.38f) * vol;

    const int numOutCh = outputBuffer.getNumChannels();
    float* outL = (numOutCh > 0) ? outputBuffer.getWritePointer(0, outputStartSample) : nullptr;
    float* outR = (numOutCh > 1) ? outputBuffer.getWritePointer(1, outputStartSample) : nullptr;

    for (int i = 0; i < numSamples; ++i)
    {
        if (clickVoiceDelaySamples > 0)
        {
            --clickVoiceDelaySamples;
            continue;
        }

        if (!clickVoiceActive)
            break;

        // Crisp woodblock/sine-pip with subtle 2nd harmonic click transient
        const float fundamental = static_cast<float>(std::sin(clickVoicePhase));
        const float harmonic = static_cast<float>(std::sin(clickVoicePhase * 2.0)) * 0.25f;
        const float sample = (fundamental + harmonic) * static_cast<float>(clickVoiceEnv) * amp;

        if (outL != nullptr) outL[i] += sample;
        if (outR != nullptr) outR[i] += sample;

        clickVoicePhase += phaseInc;
        if (clickVoicePhase >= juce::MathConstants<double>::twoPi)
            clickVoicePhase -= juce::MathConstants<double>::twoPi;

        clickVoiceEnv *= decayMult;
        if (clickVoiceEnv < 1e-4)
        {
            clickVoiceActive = false;
            clickVoiceEnv = 0.0;
        }
    }
}

//==============================================================================
// Clip Playback Rendering (Beat-Anchored Start, Original Pitch & Speed)
//==============================================================================

bool AudioTrackEngine::renderClipToBuffer(const ClipEntry& entry,
                                          double blockStartBeat,
                                          double effectiveBpm,
                                          double deviceSampleRate,
                                          juce::AudioBuffer<float>& destBuffer,
                                          int numSamples)
{
    const auto& clip = entry.data;
    if (clip.muted || !entry.asset || !entry.asset->buffer || entry.asset->numSamples <= 0
        || entry.asset->sampleRate <= 0.0 || deviceSampleRate <= 0.0 || effectiveBpm <= 0.0)
    {
        return false;
    }

    const auto& asset = *entry.asset;
    const double secPerBeat = 60.0 / effectiveBpm;

    // Real elapsed seconds since clip's anchored startBeats (always advances at 1.0x real speed!)
    const double clipElapsedAtBlockStart = (blockStartBeat - clip.startBeats) * secPerBeat;
    const double blockRealDurSec = static_cast<double>(numSamples) / deviceSampleRate;
    const double clipElapsedAtBlockEnd = clipElapsedAtBlockStart + blockRealDurSec;

    const double srcOffsetSec = juce::jmax(0.0, clip.sourceOffsetSeconds);
    const double totalAssetSec = static_cast<double>(asset.numSamples) / asset.sampleRate;
    const double maxAvailableSec = juce::jmax(0.0, totalAssetSec - srcOffsetSec);
    const double effectiveDurSec = (clip.durationSeconds > 0.0)
        ? (clip.loopEnabled ? clip.durationSeconds : juce::jmin(clip.durationSeconds, maxAvailableSec))
        : maxAvailableSec;

    if (effectiveDurSec <= 0.0 || maxAvailableSec <= 0.0
        || clipElapsedAtBlockEnd <= 0.0 || clipElapsedAtBlockStart >= effectiveDurSec)
    {
        return false;
    }

    const int firstSample = (clipElapsedAtBlockStart < 0.0)
        ? juce::jmax(0, static_cast<int>(std::ceil(-clipElapsedAtBlockStart * deviceSampleRate - 1e-9)))
        : 0;
    const int endSample = juce::jmin(
        numSamples,
        static_cast<int>(std::ceil((effectiveDurSec - clipElapsedAtBlockStart) * deviceSampleRate - 1e-9)));

    if (firstSample >= endSample)
        return false;

    const float rawGainDb = entry.liveGainDb
        ? entry.liveGainDb->load(std::memory_order_relaxed)
        : clip.gainDb;
    const float targetClipGain = juce::Decibels::decibelsToGain(
        std::isfinite(rawGainDb) ? juce::jlimit(-60.0f, 24.0f, rawGainDb) : 0.0f);
    float prevClipGain = entry.lastLinearGain.load();
    if (prevClipGain < 0.0f || !std::isfinite(prevClipGain))
        prevClipGain = targetClipGain;

    const int activeSamples = endSample - firstSample;
    const bool shouldRampGain = (std::abs(targetClipGain - prevClipGain) > 1e-4f) && (activeSamples > 1);
    const int rampSamples = shouldRampGain ? juce::jmin(64, activeSamples) : 0;
    const float gainStep = (rampSamples > 0)
        ? (targetClipGain - prevClipGain) / static_cast<float>(rampSamples)
        : 0.0f;

    const double fadeInSec = juce::jlimit(0.0, effectiveDurSec, clip.fadeInSeconds);
    const double fadeOutSec = juce::jlimit(0.0, effectiveDurSec, clip.fadeOutSeconds);
    const double invDeviceSr = 1.0 / deviceSampleRate;
    const double maxSrcSamplePos = static_cast<double>(asset.numSamples - 1);

    const bool useLoop = clip.loopEnabled;
    const bool useReverse = clip.reverse;

    const float* srcL = asset.buffer->getReadPointer(0);
    const float* srcR = (asset.buffer->getNumChannels() > 1) ? asset.buffer->getReadPointer(1) : srcL;
    float* dstL = destBuffer.getWritePointer(0);
    float* dstR = (destBuffer.getNumChannels() > 1) ? destBuffer.getWritePointer(1) : nullptr;

    // Precompute Looplet region with zero-crossing snap (+/-256 samples) & 6 ms equal-power raised-cosine crossfade
    double loopStartSec = srcOffsetSec;
    double loopEndSec = srcOffsetSec + maxAvailableSec;
    double loopLenSec = maxAvailableSec;
    double xfadeSec = 0.0;
    double periodSec = maxAvailableSec;
    if (useLoop)
    {
        float sFrac = clip.loopStartFrac;
        float eFrac = clip.loopEndFrac;
        sanitizeLoopletFracs(sFrac, eFrac);

        const int64_t clipSrcStart = juce::jlimit<int64_t>(
            0, juce::jmax<int64_t>(0, static_cast<int64_t>(asset.numSamples) - 1),
            static_cast<int64_t>(std::llround(srcOffsetSec * asset.sampleRate)));
        const int64_t clipSrcEnd = static_cast<int64_t>(asset.numSamples);
        const int64_t maxAvailSamples = juce::jmax<int64_t>(0, clipSrcEnd - clipSrcStart);

        int64_t loopStartSample = clipSrcStart + static_cast<int64_t>(
            std::llround(static_cast<double>(sFrac) * static_cast<double>(maxAvailSamples)));
        int64_t loopEndSample = clipSrcStart + static_cast<int64_t>(
            std::llround(static_cast<double>(eFrac) * static_cast<double>(maxAvailSamples)));
        loopStartSample = juce::jlimit<int64_t>(clipSrcStart, juce::jmax(clipSrcStart, clipSrcEnd - 1), loopStartSample);
        loopEndSample = juce::jlimit<int64_t>(juce::jmin(clipSrcEnd, loopStartSample + 1), clipSrcEnd, loopEndSample);

        auto snapBoundary = [&](int64_t targetSample, int64_t minSample, int64_t maxSample) noexcept -> int64_t
        {
            if (srcL == nullptr || asset.numSamples <= 1 || minSample >= maxSample)
                return juce::jlimit(minSample, maxSample, targetSample);

            const int64_t loBound = juce::jmax<int64_t>(0, minSample);
            const int64_t hiBound = juce::jmin<int64_t>(static_cast<int64_t>(asset.numSamples) - 1, maxSample);
            if (loBound >= hiBound)
                return loBound;

            const int64_t center = juce::jlimit(loBound, hiBound, targetSample);
            constexpr int64_t kRadius = 256;
            const int64_t lo = juce::jmax(loBound, center - kRadius);
            const int64_t hi = juce::jmin(hiBound, center + kRadius);

            auto monoAt = [srcL, srcR](int64_t idx) noexcept -> float
            {
                const int sIdx = static_cast<int>(idx);
                return (srcR != srcL) ? 0.5f * (srcL[sIdx] + srcR[sIdx]) : srcL[sIdx];
            };

            int64_t bestIdx = -1;
            int64_t bestDist = std::numeric_limits<int64_t>::max();
            float bestMag = std::numeric_limits<float>::max();

            for (int64_t sIdx = juce::jmax(loBound + 1, lo); sIdx <= hi; ++sIdx)
            {
                const float prev = monoAt(sIdx - 1);
                const float curr = monoAt(sIdx);
                const bool crosses = (prev < 0.0f && curr >= 0.0f)
                                  || (prev > 0.0f && curr <= 0.0f)
                                  || (prev == 0.0f && curr != 0.0f)
                                  || (curr == 0.0f && prev != 0.0f);
                if (!crosses)
                    continue;

                const int64_t candidate = (std::abs(prev) < std::abs(curr) && (sIdx - 1) >= lo) ? (sIdx - 1) : sIdx;
                const int64_t dist = std::abs(candidate - center);
                const float mag = std::abs(monoAt(candidate));
                if (dist < bestDist || (dist == bestDist && mag < bestMag))
                {
                    bestDist = dist;
                    bestMag = mag;
                    bestIdx = candidate;
                }
            }

            if (bestIdx >= 0)
                return bestIdx;

            int64_t minMagIdx = center;
            float minMag = std::abs(monoAt(center));
            bool anyNonZero = (minMag > 0.0f);
            for (int64_t sIdx = lo; sIdx <= hi; ++sIdx)
            {
                const float m = std::abs(monoAt(sIdx));
                if (m > 0.0f)
                    anyNonZero = true;
                if (m < minMag || (m == minMag && std::abs(sIdx - center) < std::abs(minMagIdx - center)))
                {
                    minMag = m;
                    minMagIdx = sIdx;
                }
            }
            return anyNonZero ? minMagIdx : center;
        };

        constexpr int64_t kMinLoopSamples = 64;
        if (maxAvailSamples >= kMinLoopSamples)
        {
            if (loopEndSample - loopStartSample < kMinLoopSamples)
            {
                loopEndSample = juce::jmin(clipSrcEnd, loopStartSample + kMinLoopSamples);
                if (loopEndSample - loopStartSample < kMinLoopSamples)
                    loopStartSample = juce::jmax(clipSrcStart, loopEndSample - kMinLoopSamples);
            }

            const int64_t snappedStart = snapBoundary(
                loopStartSample,
                clipSrcStart,
                juce::jmax(clipSrcStart, loopEndSample - kMinLoopSamples));
            const int64_t endSearchMin = juce::jmin(clipSrcEnd - 1, snappedStart + kMinLoopSamples);
            const int64_t endTarget = juce::jmin(clipSrcEnd - 1, loopEndSample);
            const int64_t snappedEnd = snapBoundary(
                endTarget,
                endSearchMin,
                juce::jmax(endSearchMin, clipSrcEnd - 1));

            loopStartSample = juce::jlimit(clipSrcStart, juce::jmax(clipSrcStart, clipSrcEnd - kMinLoopSamples), snappedStart);
            loopEndSample = juce::jlimit(juce::jmin(clipSrcEnd, loopStartSample + kMinLoopSamples), clipSrcEnd, snappedEnd);
        }

        loopStartSec = static_cast<double>(loopStartSample) / asset.sampleRate;
        loopEndSec = static_cast<double>(loopEndSample) / asset.sampleRate;
        loopLenSec = juce::jmax(1.0 / asset.sampleRate, loopEndSec - loopStartSec);
        xfadeSec = juce::jmin(0.006, loopLenSec * 0.25);
        periodSec = juce::jmax(1.0 / asset.sampleRate, loopLenSec - xfadeSec);
    }

    auto readStereoAtTime = [&](double srcTimeSec, float& outL, float& outR) noexcept
    {
        const double srcPos = juce::jlimit(0.0, maxSrcSamplePos, srcTimeSec * asset.sampleRate);
        outL = catmullRomSample(srcL, asset.numSamples, srcPos);
        outR = (srcR != srcL) ? catmullRomSample(srcR, asset.numSamples, srcPos) : outL;
        if (!std::isfinite(outL)) outL = 0.0f;
        if (!std::isfinite(outR)) outR = 0.0f;
    };

    for (int i = firstSample; i < endSample; ++i)
    {
        const double t = clipElapsedAtBlockStart + static_cast<double>(i) * invDeviceSr;
        if (t < 0.0 || t >= effectiveDurSec)
            continue;

        float sampleL = 0.0f;
        float sampleR = 0.0f;

        if (!useLoop)
        {
            const double srcTimeSec = useReverse
                ? (srcOffsetSec + (effectiveDurSec - t))
                : (srcOffsetSec + t);
            readStereoAtTime(srcTimeSec, sampleL, sampleR);
        }
        else if (t < periodSec || xfadeSec <= 1e-6)
        {
            const double u = (periodSec > 1e-9) ? std::fmod(t, periodSec) : 0.0;
            const double srcTimeSec = useReverse ? (loopEndSec - u) : (loopStartSec + u);
            readStereoAtTime(srcTimeSec, sampleL, sampleR);
        }
        else
        {
            double posInPeriod = std::fmod(t, periodSec);
            if (posInPeriod < 0.0)
                posInPeriod += periodSec;

            if (posInPeriod < xfadeSec)
            {
                // Seamless 6 ms equal-power raised-cosine crossfade across loop wrap boundary
                const double alpha = juce::jlimit(0.0, 1.0, posInPeriod / xfadeSec);
                const double angle = 0.5 * juce::MathConstants<double>::pi * alpha;
                const float wHead = static_cast<float>(std::sin(angle));
                const float wTail = static_cast<float>(std::cos(angle));

                const double uHead = posInPeriod;
                const double uTail = juce::jmin(loopLenSec, periodSec + posInPeriod);

                const double headTime = useReverse ? (loopEndSec - uHead) : (loopStartSec + uHead);
                const double tailTime = useReverse ? (loopEndSec - uTail) : (loopStartSec + uTail);

                float headL = 0.0f, headR = 0.0f;
                float tailL = 0.0f, tailR = 0.0f;
                readStereoAtTime(headTime, headL, headR);
                readStereoAtTime(tailTime, tailL, tailR);

                sampleL = headL * wHead + tailL * wTail;
                sampleR = headR * wHead + tailR * wTail;
            }
            else
            {
                const double srcTimeSec = useReverse
                    ? (loopEndSec - posInPeriod)
                    : (loopStartSec + posInPeriod);
                readStereoAtTime(srcTimeSec, sampleL, sampleR);
            }
        }

        float currentClipGain = targetClipGain;
        if (shouldRampGain)
        {
            const int rampIdx = i - firstSample;
            if (rampIdx < rampSamples)
                currentClipGain = prevClipGain + gainStep * static_cast<float>(rampIdx + 1);
        }

        float env = currentClipGain;
        if (fadeInSec > 0.0 && t < fadeInSec)
            env *= static_cast<float>(t / fadeInSec);
        if (fadeOutSec > 0.0)
        {
            const double rem = effectiveDurSec - t;
            if (rem < fadeOutSec)
                env *= static_cast<float>(juce::jmax(0.0, rem) / fadeOutSec);
        }

        dstL[i] += sampleL * env;
        if (dstR != nullptr)
            dstR[i] += sampleR * env;
    }

    entry.lastLinearGain.store(targetClipGain);
    return true;
}

//==============================================================================
// Main Audio-Thread Render Block
//==============================================================================

void AudioTrackEngine::renderNextBlock(const RenderContext& ctx,
                                       juce::AudioBuffer<float>& outputBuffer,
                                       int outputStartSample,
                                       float* outVocalRmsSqSum,
                                       juce::AudioBuffer<float>* auxSendABuf,
                                       juce::AudioBuffer<float>* auxSendBBuf)
{
    if (outVocalRmsSqSum != nullptr)
        *outVocalRmsSqSum = 0.0f;

    juce::AudioBuffer<float>* effectiveAuxSendA = (auxSendABuf != nullptr) ? auxSendABuf : ctx.auxSendABuffer;
    juce::AudioBuffer<float>* effectiveAuxSendB = (auxSendBBuf != nullptr) ? auxSendBBuf : ctx.auxSendBBuffer;

    const int numSamples = ctx.numSamples;
    const double sr = (ctx.sampleRate > 0.0) ? ctx.sampleRate : preparedSampleRate.load(std::memory_order_acquire);
    if (numSamples <= 0 || sr <= 0.0)
        return;

    // Ensure scratch buffers are large enough (only allocates if host increased block size unexpectedly)
    if (trackMixScratch.getNumSamples() < numSamples)
    {
        trackMixScratch.setSize(2, numSamples, false, false, true);
        inputScratch.setSize(2, numSamples, false, false, true);
    }

    auto tracks = getTracksSnapshot();

    // Unified global solo check (external MIDI solo OR any Audio Track solo)
    bool anyAudioSolo = false;
    if (tracks)
    {
        for (const auto& t : *tracks)
        {
            if (t && t->soloed.load(std::memory_order_relaxed))
            {
                anyAudioSolo = true;
                break;
            }
        }
    }
    const bool anyGlobalSolo = ctx.anySoloExternal || anyAudioSolo;

    const double nativeBpm = juce::jlimit(20.0, 320.0, ctx.nativeBpm > 0.0 ? ctx.nativeBpm : 120.0);
    const double ratio = juce::jlimit(0.25, 4.0, ctx.playbackRateRatio > 0.0 ? ctx.playbackRateRatio : 1.0);
    const double effectiveBpm = nativeBpm * ratio;
    const double blockStartBeat = juce::jmax(0.0, ctx.blockStartSeconds) * (nativeBpm / 60.0);

    const bool isRecActive = recordingActive.load(std::memory_order_acquire) && ctx.audioRecordingActive;
    RecordingSessionListPtr recSessions = isRecActive ? getRecordingsSnapshot() : nullptr;
    float vocalRmsSqSum = 0.0f;

    const bool hasValidInputBuffer = (ctx.inputBuffer != nullptr
                                      && ctx.inputBuffer->getNumChannels() > 0
                                      && ctx.inputStartSample >= 0
                                      && ctx.inputStartSample < ctx.inputBuffer->getNumSamples());
    const int availInSamples = hasValidInputBuffer
        ? juce::jmin(numSamples, ctx.inputBuffer->getNumSamples() - ctx.inputStartSample)
        : 0;

    if (tracks && !tracks->empty())
    {
        for (const auto& track : *tracks)
        {
            if (!track)
                continue;

            const bool armed = track->armed.load(std::memory_order_relaxed);
            const auto monMode = static_cast<AudioMonitorMode>(track->monitorMode.load(std::memory_order_relaxed));
            const bool trackMuted = track->muted.load(std::memory_order_relaxed);
            const bool trackSoloed = track->soloed.load(std::memory_order_relaxed);
            const bool silencedByMix = trackMuted || (anyGlobalSolo && !trackSoloed);

            const bool shouldReadInput = hasValidInputBuffer && availInSamples > 0
                && (armed || monMode == AudioMonitorMode::In || monMode == AudioMonitorMode::Auto);
            const bool shouldMonitor = hasValidInputBuffer && availInSamples > 0
                && (monMode == AudioMonitorMode::In
                    || (monMode == AudioMonitorMode::Auto && armed && (!ctx.transportPlaying || ctx.audioRecordingActive)));

            // 1. Extract hardware input + apply Input Trim (-24..+24 dB) + meter input
            bool hasLiveInputAudio = false;
            if (shouldReadInput)
            {
                const int inChIdx = track->inputChannelIndex.load(std::memory_order_relaxed);
                const bool stereoIn = track->isStereoInput.load(std::memory_order_relaxed);
                const int availInCh = ctx.inputBuffer->getNumChannels();
                const float trimGain = juce::Decibels::decibelsToGain(
                    juce::jlimit(-24.0f, 24.0f, track->inputTrimDb.load(std::memory_order_relaxed)));

                inputScratch.clear(0, numSamples);

                if (inChIdx >= 0 && inChIdx < availInCh)
                {
                    inputScratch.copyFrom(0, 0, *ctx.inputBuffer, inChIdx, ctx.inputStartSample, availInSamples);
                    if (stereoIn && (inChIdx + 1) < availInCh)
                        inputScratch.copyFrom(1, 0, *ctx.inputBuffer, inChIdx + 1, ctx.inputStartSample, availInSamples);
                    else
                        inputScratch.copyFrom(1, 0, inputScratch, 0, 0, availInSamples);

                    if (std::abs(trimGain - 1.0f) > 1e-5f)
                    {
                        inputScratch.applyGain(0, 0, numSamples, trimGain);
                        inputScratch.applyGain(1, 0, numSamples, trimGain);
                    }
                    hasLiveInputAudio = true;
                }

                // Input Peak & RMS metering (active even when transport is stopped!)
                const float peakL = inputScratch.getMagnitude(0, 0, numSamples);
                const float peakR = inputScratch.getMagnitude(1, 0, numSamples);
                const float rmsL = inputScratch.getRMSLevel(0, 0, numSamples);
                const float rmsR = inputScratch.getRMSLevel(1, 0, numSamples);
                track->inputPeak.store(juce::jmax(peakL, peakR), std::memory_order_relaxed);
                track->inputRms.store(0.5f * (rmsL + rmsR), std::memory_order_relaxed);
                track->inputPeakL.store(peakL, std::memory_order_relaxed);
                track->inputPeakR.store(peakR, std::memory_order_relaxed);
                track->inputRmsL.store(rmsL, std::memory_order_relaxed);
                track->inputRmsR.store(rmsR, std::memory_order_relaxed);

                // 2. Lock-free multi-track 24-bit WAV recording write.
                // recordingWriterLock is NEVER held by UI polling (getLiveRecordingSnapshots),
                // only briefly by finishRecording() during teardown, guaranteeing zero dropped blocks.
                if (recSessions && armed)
                {
                    const juce::SpinLock::ScopedTryLockType wl(recordingWriterLock);
                    if (wl.isLocked())
                    {
                        for (const auto& recSession : *recSessions)
                        {
                            if (recSession && recSession->trackId == track->trackId && recSession->writer)
                            {
                                const float* chPtrs[2] = {
                                    inputScratch.getReadPointer(0),
                                    inputScratch.getReadPointer(1)
                                };
                                if (recSession->writer->write(chPtrs, numSamples))
                                {
                                    recSession->samplesWritten.fetch_add(numSamples, std::memory_order_release);
                                    recSession->pushSamplesForPeaks(
                                        chPtrs[0],
                                        (recSession->numChannels > 1) ? chPtrs[1] : nullptr,
                                        numSamples);
                                }
                                break;
                            }
                        }
                    }
                }
            }
            else
            {
                track->inputPeak.store(0.0f, std::memory_order_relaxed);
                track->inputRms.store(0.0f, std::memory_order_relaxed);
                track->inputPeakL.store(0.0f, std::memory_order_relaxed);
                track->inputPeakR.store(0.0f, std::memory_order_relaxed);
                track->inputRmsL.store(0.0f, std::memory_order_relaxed);
                track->inputRmsR.store(0.0f, std::memory_order_relaxed);
            }

            auto fxChain = track->getFxChainSnapshot();
            if (track->dspResetRequested.exchange(false, std::memory_order_acq_rel))
            {
                track->hpf.reset();
                track->continuousHpf.reset();
                track->continuousLpf.reset();
                track->smoothedGainTrim.reset(sr, 0.005);
                track->smoothedGainTrimSampleRate = sr;
                track->smoothedGainTrim.setCurrentAndTargetValue(
                    juce::Decibels::decibelsToGain(sanitizeGainTrimDb(track->gainTrimDb.load(std::memory_order_relaxed))));
                track->trackSmoothersInitialized = false;
                track->trackSmoothersSampleRate = 0.0;
                track->hadClipSignalPrevBlock = false;
                if (fxChain)
                    fxChain->reset();
                track->fxStateDirty = false;
            }

            // Compute lock-free 12 ms control smoother targets (Mute/Solo gate, Vol/Pan, Sends, Phase Invert)
            const float targetMixGate = silencedByMix ? 0.0f : 1.0f;
            const float vol = track->volume.load(std::memory_order_relaxed);
            const float pan = juce::jlimit(-1.0f, 1.0f, track->pan.load(std::memory_order_relaxed));
            float targetGainL = vol;
            float targetGainR = vol;
            if (std::abs(pan) > 0.001f)
            {
                // Equal-power pan law (0 dB center, matching AudioEngine::Track)
                const float angle = (pan + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);
                targetGainL = vol * std::cos(angle) * static_cast<float>(kSqrt2);
                targetGainR = vol * std::sin(angle) * static_cast<float>(kSqrt2);
            }
            const float targetSendA = track->sendA.load(std::memory_order_relaxed);
            const float targetSendB = track->sendB.load(std::memory_order_relaxed);
            const float targetPhaseSign = track->phaseInvert.load(std::memory_order_relaxed) ? -1.0f : 1.0f;

            constexpr double kTrackControlRampSeconds = 0.012;
            if (!track->trackSmoothersInitialized || std::abs(track->trackSmoothersSampleRate - sr) > 0.5)
            {
                track->smoothedMixGate.reset(sr, kTrackControlRampSeconds);
                track->smoothedMixGate.setCurrentAndTargetValue(targetMixGate);
                track->smoothedGainL.reset(sr, kTrackControlRampSeconds);
                track->smoothedGainL.setCurrentAndTargetValue(targetGainL);
                track->smoothedGainR.reset(sr, kTrackControlRampSeconds);
                track->smoothedGainR.setCurrentAndTargetValue(targetGainR);
                track->smoothedSendA.reset(sr, kTrackControlRampSeconds);
                track->smoothedSendA.setCurrentAndTargetValue(targetSendA);
                track->smoothedSendB.reset(sr, kTrackControlRampSeconds);
                track->smoothedSendB.setCurrentAndTargetValue(targetSendB);
                track->smoothedPhaseSign.reset(sr, kTrackControlRampSeconds);
                track->smoothedPhaseSign.setCurrentAndTargetValue(targetPhaseSign);
                track->trackSmoothersSampleRate = sr;
                track->trackSmoothersInitialized = true;
            }
            else if (!ctx.transportPlaying)
            {
                track->smoothedMixGate.setCurrentAndTargetValue(targetMixGate);
                track->smoothedGainL.setCurrentAndTargetValue(targetGainL);
                track->smoothedGainR.setCurrentAndTargetValue(targetGainR);
                track->smoothedSendA.setCurrentAndTargetValue(targetSendA);
                track->smoothedSendB.setCurrentAndTargetValue(targetSendB);
                track->smoothedPhaseSign.setCurrentAndTargetValue(targetPhaseSign);
            }
            else
            {
                track->smoothedMixGate.setTargetValue(targetMixGate);
                track->smoothedGainL.setTargetValue(targetGainL);
                track->smoothedGainR.setTargetValue(targetGainR);
                track->smoothedSendA.setTargetValue(targetSendA);
                track->smoothedSendB.setTargetValue(targetSendB);
                track->smoothedPhaseSign.setTargetValue(targetPhaseSign);
            }

            const bool mixGateFullyClosed = !track->smoothedMixGate.isSmoothing()
                                         && track->smoothedMixGate.getCurrentValue() <= 1.0e-6f;
            if (silencedByMix && mixGateFullyClosed)
            {
                track->hpf.reset();
                track->continuousHpf.reset();
                track->continuousLpf.reset();
                track->hadClipSignalPrevBlock = false;
                if (track->fxStateDirty && fxChain)
                    fxChain->reset();
                track->fxStateDirty = false;
                track->smoothedGainL.setCurrentAndTargetValue(targetGainL);
                track->smoothedGainR.setCurrentAndTargetValue(targetGainR);
                track->smoothedSendA.setCurrentAndTargetValue(targetSendA);
                track->smoothedSendB.setCurrentAndTargetValue(targetSendB);
                track->smoothedPhaseSign.setCurrentAndTargetValue(targetPhaseSign);
                track->outputPeak.store(0.0f, std::memory_order_relaxed);
                track->outputRms.store(0.0f, std::memory_order_relaxed);
                track->outputPeakL.store(0.0f, std::memory_order_relaxed);
                track->outputPeakR.store(0.0f, std::memory_order_relaxed);
                track->outputRmsL.store(0.0f, std::memory_order_relaxed);
                track->outputRmsR.store(0.0f, std::memory_order_relaxed);
                continue;
            }

            // 3. Mix track sources: timeline clips -> pre-fader gainTrimDb -> + monitored inputScratch
            trackMixScratch.clear(0, numSamples);
            bool hasTrackSignal = false;
            bool renderedAnyClipThisBlock = false;

            if (ctx.transportPlaying)
            {
                auto clips = track->getClipsSnapshot();
                if (clips && !clips->empty())
                {
                    for (const auto& entry : *clips)
                    {
                        if (renderClipToBuffer(entry, blockStartBeat, effectiveBpm, sr, trackMixScratch, numSamples))
                            renderedAnyClipThisBlock = true;
                    }
                    hasTrackSignal = true;
                }
            }

            // Apply pre-fader timeline gainTrimDb (-24..+24 dB) BEFORE summing monitored hardware input
            const float targetTrimDb = sanitizeGainTrimDb(track->gainTrimDb.load(std::memory_order_relaxed));
            const float targetTrimLinear = juce::Decibels::decibelsToGain(targetTrimDb);
            if (std::abs(track->smoothedGainTrimSampleRate - sr) > 0.5)
            {
                track->smoothedGainTrim.reset(sr, 0.005);
                track->smoothedGainTrimSampleRate = sr;
                track->smoothedGainTrim.setCurrentAndTargetValue(targetTrimLinear);
            }

            if (!track->hadClipSignalPrevBlock)
                track->smoothedGainTrim.setCurrentAndTargetValue(targetTrimLinear);
            else
                track->smoothedGainTrim.setTargetValue(targetTrimLinear);

            if (renderedAnyClipThisBlock)
            {
                if (track->smoothedGainTrim.isSmoothing())
                {
                    float* ch0 = trackMixScratch.getWritePointer(0);
                    float* ch1 = trackMixScratch.getWritePointer(1);
                    for (int i = 0; i < numSamples; ++i)
                    {
                        const float g = track->smoothedGainTrim.getNextValue();
                        ch0[i] *= g;
                        ch1[i] *= g;
                    }
                }
                else
                {
                    const float g = track->smoothedGainTrim.getCurrentValue();
                    if (std::abs(g - 1.0f) > 1e-6f)
                    {
                        trackMixScratch.applyGain(0, 0, numSamples, g);
                        trackMixScratch.applyGain(1, 0, numSamples, g);
                    }
                }
            }
            else
            {
                track->smoothedGainTrim.setCurrentAndTargetValue(targetTrimLinear);
            }
            track->hadClipSignalPrevBlock = renderedAnyClipThisBlock;

            if (shouldMonitor && hasLiveInputAudio)
            {
                trackMixScratch.addFrom(0, 0, inputScratch, 0, 0, numSamples);
                trackMixScratch.addFrom(1, 0, inputScratch, 1, 0, numSamples);
                hasTrackSignal = true;
            }

            if (!hasTrackSignal)
            {
                track->hpf.reset();
                track->continuousHpf.reset();
                track->continuousLpf.reset();
                track->hadClipSignalPrevBlock = false;
                if (track->fxStateDirty && fxChain)
                    fxChain->reset();
                track->fxStateDirty = false;
                track->smoothedMixGate.setCurrentAndTargetValue(targetMixGate);
                track->smoothedGainL.setCurrentAndTargetValue(targetGainL);
                track->smoothedGainR.setCurrentAndTargetValue(targetGainR);
                track->smoothedSendA.setCurrentAndTargetValue(targetSendA);
                track->smoothedSendB.setCurrentAndTargetValue(targetSendB);
                track->smoothedPhaseSign.setCurrentAndTargetValue(targetPhaseSign);
                track->outputPeak.store(0.0f, std::memory_order_relaxed);
                track->outputRms.store(0.0f, std::memory_order_relaxed);
                track->outputPeakL.store(0.0f, std::memory_order_relaxed);
                track->outputPeakR.store(0.0f, std::memory_order_relaxed);
                track->outputRmsL.store(0.0f, std::memory_order_relaxed);
                track->outputRmsR.store(0.0f, std::memory_order_relaxed);
                continue;
            }

            // 4. Channel strip DSP: HPF/LPF ->
            //    Per-Track Live FX Inserts (audible during BOTH live monitoring & clip playback) ->
            //    Smoothed Phase Invert * Mute/Solo Gate * Volume/Equal-Power Pan
            const float contHpfHz = track->hpfCutoffHz.load(std::memory_order_relaxed);
            if (contHpfHz >= 20.0f)
            {
                track->hpf.reset();
                track->continuousHpf.processBlock(trackMixScratch, numSamples, sr, static_cast<double>(contHpfHz), true);
            }
            else
            {
                track->continuousHpf.reset();
                const auto hpfMode = static_cast<AudioHpfMode>(track->hpfMode.load(std::memory_order_relaxed));
                track->hpf.processBlock(trackMixScratch, numSamples, sr, hpfMode);
            }

            const float contLpfHz = track->lpfCutoffHz.load(std::memory_order_relaxed);
            if (contLpfHz < 19900.0f)
            {
                track->continuousLpf.processBlock(trackMixScratch, numSamples, sr, static_cast<double>(contLpfHz), false);
            }
            else
            {
                track->continuousLpf.reset();
            }

            if (fxChain && fxChain->hasActiveFx())
            {
                fxChain->processChunked(trackMixScratch, 0, numSamples, emptyFxMidi);
                track->fxStateDirty = true;
            }

            const bool anyChannelSmoothing = track->smoothedPhaseSign.isSmoothing()
                                          || track->smoothedMixGate.isSmoothing()
                                          || track->smoothedGainL.isSmoothing()
                                          || track->smoothedGainR.isSmoothing();
            if (anyChannelSmoothing)
            {
                float* ch0 = trackMixScratch.getWritePointer(0);
                float* ch1 = trackMixScratch.getWritePointer(1);
                for (int i = 0; i < numSamples; ++i)
                {
                    const float signGate = track->smoothedPhaseSign.getNextValue()
                                         * track->smoothedMixGate.getNextValue();
                    const float gL = signGate * track->smoothedGainL.getNextValue();
                    const float gR = signGate * track->smoothedGainR.getNextValue();
                    ch0[i] *= gL;
                    ch1[i] *= gR;
                }
            }
            else
            {
                const float signGate = track->smoothedPhaseSign.getCurrentValue()
                                     * track->smoothedMixGate.getCurrentValue();
                const float gL = signGate * track->smoothedGainL.getCurrentValue();
                const float gR = signGate * track->smoothedGainR.getCurrentValue();
                if (std::abs(gL) <= 1.0e-6f && std::abs(gR) <= 1.0e-6f)
                {
                    trackMixScratch.clear(0, numSamples);
                }
                else
                {
                    if (std::abs(gL - 1.0f) > 1.0e-6f)
                        trackMixScratch.applyGain(0, 0, numSamples, gL);
                    if (std::abs(gR - 1.0f) > 1.0e-6f)
                        trackMixScratch.applyGain(1, 0, numSamples, gR);
                }
            }

            // 5. Output metering & vocal RMS contribution
            const float outPeakL = trackMixScratch.getMagnitude(0, 0, numSamples);
            const float outPeakR = trackMixScratch.getMagnitude(1, 0, numSamples);
            const float outRmsL = trackMixScratch.getRMSLevel(0, 0, numSamples);
            const float outRmsR = trackMixScratch.getRMSLevel(1, 0, numSamples);
            const float outRms = 0.5f * (outRmsL + outRmsR);

            track->outputPeak.store(juce::jmax(outPeakL, outPeakR), std::memory_order_relaxed);
            track->outputRms.store(outRms, std::memory_order_relaxed);
            track->outputPeakL.store(outPeakL, std::memory_order_relaxed);
            track->outputPeakR.store(outPeakR, std::memory_order_relaxed);
            track->outputRmsL.store(outRmsL, std::memory_order_relaxed);
            track->outputRmsR.store(outRmsR, std::memory_order_relaxed);

            if (track->vocalTrackHint.load(std::memory_order_relaxed))
                vocalRmsSqSum += outRms * outRms;

            // Tap post-FX / post-fader / post-pan signal into Aux Send A (Reverb) & Send B (Delay) buses with 12 ms smoothing
            if (effectiveAuxSendA != nullptr
                && effectiveAuxSendA->getNumChannels() >= 2
                && effectiveAuxSendA->getNumSamples() >= numSamples)
            {
                if (track->smoothedSendA.isSmoothing())
                {
                    const float* s0 = trackMixScratch.getReadPointer(0);
                    const float* s1 = trackMixScratch.getReadPointer(1);
                    float* d0 = effectiveAuxSendA->getWritePointer(0);
                    float* d1 = effectiveAuxSendA->getWritePointer(1);
                    for (int i = 0; i < numSamples; ++i)
                    {
                        const float sA = track->smoothedSendA.getNextValue();
                        d0[i] += s0[i] * sA;
                        d1[i] += s1[i] * sA;
                    }
                }
                else
                {
                    const float sA = track->smoothedSendA.getCurrentValue();
                    if (sA > 1.0e-5f)
                    {
                        effectiveAuxSendA->addFrom(0, 0, trackMixScratch, 0, 0, numSamples, sA);
                        effectiveAuxSendA->addFrom(1, 0, trackMixScratch, 1, 0, numSamples, sA);
                    }
                }
            }
            else
            {
                track->smoothedSendA.setCurrentAndTargetValue(targetSendA);
            }

            if (effectiveAuxSendB != nullptr
                && effectiveAuxSendB->getNumChannels() >= 2
                && effectiveAuxSendB->getNumSamples() >= numSamples)
            {
                if (track->smoothedSendB.isSmoothing())
                {
                    const float* s0 = trackMixScratch.getReadPointer(0);
                    const float* s1 = trackMixScratch.getReadPointer(1);
                    float* d0 = effectiveAuxSendB->getWritePointer(0);
                    float* d1 = effectiveAuxSendB->getWritePointer(1);
                    for (int i = 0; i < numSamples; ++i)
                    {
                        const float sB = track->smoothedSendB.getNextValue();
                        d0[i] += s0[i] * sB;
                        d1[i] += s1[i] * sB;
                    }
                }
                else
                {
                    const float sB = track->smoothedSendB.getCurrentValue();
                    if (sB > 1.0e-5f)
                    {
                        effectiveAuxSendB->addFrom(0, 0, trackMixScratch, 0, 0, numSamples, sB);
                        effectiveAuxSendB->addFrom(1, 0, trackMixScratch, 1, 0, numSamples, sB);
                    }
                }
            }
            else
            {
                track->smoothedSendB.setCurrentAndTargetValue(targetSendB);
            }

            // 6. Sum into master output buffer
            const int outChannels = outputBuffer.getNumChannels();
            if (outChannels >= 2)
            {
                outputBuffer.addFrom(0, outputStartSample, trackMixScratch, 0, 0, numSamples);
                outputBuffer.addFrom(1, outputStartSample, trackMixScratch, 1, 0, numSamples);
            }
            else if (outChannels == 1)
            {
                outputBuffer.addFrom(0, outputStartSample, trackMixScratch, 0, 0, numSamples, 0.5f);
                outputBuffer.addFrom(0, outputStartSample, trackMixScratch, 1, 0, numSamples, 0.5f);
            }

            // Reset filters/FX & zero meters ONLY after the 12 ms mute/solo gate reaches exact 0.0f
            if (silencedByMix
                && !track->smoothedMixGate.isSmoothing()
                && track->smoothedMixGate.getCurrentValue() <= 1.0e-6f)
            {
                track->hpf.reset();
                track->continuousHpf.reset();
                track->continuousLpf.reset();
                track->hadClipSignalPrevBlock = false;
                if (track->fxStateDirty && fxChain)
                    fxChain->reset();
                track->fxStateDirty = false;
                track->outputPeak.store(0.0f, std::memory_order_relaxed);
                track->outputRms.store(0.0f, std::memory_order_relaxed);
                track->outputPeakL.store(0.0f, std::memory_order_relaxed);
                track->outputPeakR.store(0.0f, std::memory_order_relaxed);
                track->outputRmsL.store(0.0f, std::memory_order_relaxed);
                track->outputRmsR.store(0.0f, std::memory_order_relaxed);
            }
        }
    }

    if (outVocalRmsSqSum != nullptr)
        *outVocalRmsSqSum = vocalRmsSqSum;

    // 7. Audio-thread Metronome Click (independent of track Mute/Solo; skipped during offline bounce)
    if (ctx.renderMetronome)
        renderMetronomeClick(ctx, outputBuffer, outputStartSample);
}

void AudioTrackEngine::renderMetronomeOnly(const RenderContext& ctx,
                                           juce::AudioBuffer<float>& outputBuffer,
                                           int outputStartSample)
{
    renderMetronomeClick(ctx, outputBuffer, outputStartSample);
}

} // namespace mmg
