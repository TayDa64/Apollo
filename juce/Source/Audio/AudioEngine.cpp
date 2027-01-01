/*
  ==============================================================================
    AudioEngine.cpp
    
    Implementation of the central audio engine.
    
    Task 0.3: JUCE Audio Architecture Prototype
    Task 0.4: MIDI Playback Integration
  ==============================================================================
*/

#include "AudioEngine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <initializer_list>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <propsys.h>
#endif

namespace mmg
{

namespace
{
using LinearSmoother = juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear>;
constexpr double kControlRampSeconds = 0.012;
constexpr double kModeSwitchRampSeconds = 0.015;
constexpr float  kSqrt2F = 1.4142135623730950488f;

inline void computeEqualPowerStereoGains(float vol, float pan, float& outL, float& outR) noexcept
{
    const float p = juce::jlimit(-1.0f, 1.0f, pan);
    if (std::abs(p) > 0.001f)
    {
        const float angle = (p + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);
        outL = vol * std::cos(angle) * kSqrt2F;
        outR = vol * std::sin(angle) * kSqrt2F;
    }
    else
    {
        outL = vol;
        outR = vol;
    }
}

inline void applySmoothedGainToBuffer(LinearSmoother& smoother,
                                      juce::AudioBuffer<float>& buf,
                                      int startSample,
                                      int numSamples) noexcept
{
    const int numCh = buf.getNumChannels();
    if (numCh <= 0 || numSamples <= 0)
        return;

    if (smoother.isSmoothing())
    {
        float* ch0 = buf.getWritePointer(0, startSample);
        float* ch1 = (numCh >= 2) ? buf.getWritePointer(1, startSample) : nullptr;
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = smoother.getNextValue();
            ch0[i] *= g;
            if (ch1 != nullptr)
                ch1[i] *= g;
            for (int ch = 2; ch < numCh; ++ch)
                buf.getWritePointer(ch, startSample)[i] *= g;
        }
    }
    else
    {
        const float g = smoother.getCurrentValue();
        if (g <= 1.0e-6f)
            buf.clear(startSample, numSamples);
        else if (std::abs(g - 1.0f) > 1.0e-6f)
            buf.applyGain(startSample, numSamples, g);
    }
}

inline void applySmoothedStereoGainToBuffer(LinearSmoother& gainL,
                                            LinearSmoother& gainR,
                                            LinearSmoother& gate,
                                            juce::AudioBuffer<float>& buf,
                                            int numSamples) noexcept
{
    const int numCh = buf.getNumChannels();
    if (numCh <= 0 || numSamples <= 0)
        return;

    if (gainL.isSmoothing() || gainR.isSmoothing() || gate.isSmoothing())
    {
        float* ch0 = buf.getWritePointer(0);
        float* ch1 = (numCh >= 2) ? buf.getWritePointer(1) : nullptr;
        for (int i = 0; i < numSamples; ++i)
        {
            const float gGate = gate.getNextValue();
            const float gL = gainL.getNextValue() * gGate;
            const float gR = gainR.getNextValue() * gGate;
            ch0[i] *= gL;
            if (ch1 != nullptr)
                ch1[i] *= gR;
        }
    }
    else
    {
        const float gGate = gate.getCurrentValue();
        const float gL = gainL.getCurrentValue() * gGate;
        const float gR = gainR.getCurrentValue() * gGate;
        if (gL <= 1.0e-6f && gR <= 1.0e-6f)
        {
            buf.clear(0, numSamples);
        }
        else
        {
            if (std::abs(gL - 1.0f) > 1.0e-6f)
                buf.applyGain(0, 0, numSamples, gL);
            if (numCh >= 2 && std::abs(gR - 1.0f) > 1.0e-6f)
                buf.applyGain(1, 0, numSamples, gR);
        }
    }
}

inline void addSmoothedAuxSend(juce::AudioBuffer<float>& destAux,
                               const juce::AudioBuffer<float>& src,
                               int numSamples,
                               LinearSmoother& sendSmoother) noexcept
{
    if (numSamples <= 0 || src.getNumChannels() <= 0 || destAux.getNumChannels() < 2
        || destAux.getNumSamples() < numSamples)
        return;

    const int srcCh1 = (src.getNumChannels() >= 2) ? 1 : 0;
    if (sendSmoother.isSmoothing())
    {
        const float* s0 = src.getReadPointer(0);
        const float* s1 = src.getReadPointer(srcCh1);
        float* d0 = destAux.getWritePointer(0);
        float* d1 = destAux.getWritePointer(1);
        for (int i = 0; i < numSamples; ++i)
        {
            const float g = sendSmoother.getNextValue();
            d0[i] += s0[i] * g;
            d1[i] += s1[i] * g;
        }
    }
    else
    {
        const float g = sendSmoother.getCurrentValue();
        if (g > 1.0e-5f)
        {
            destAux.addFrom(0, 0, src, 0, 0, numSamples, g);
            destAux.addFrom(1, 0, src, srcCh1, 0, numSamples, g);
        }
    }
}
} // namespace

//==============================================================================
// Default Synth ("Default (Sine)")
//==============================================================================
struct DefaultSynthSound : public juce::SynthesiserSound
{
    bool appliesToNote (int) override { return true; }
    bool appliesToChannel (int) override { return true; }
};

struct DefaultSynthVoice : public juce::SynthesiserVoice
{
    explicit DefaultSynthVoice(mmg::AudioEngine::Track::DefaultSynthState& state)
        : synthState(state)
    {
    }

    bool canPlaySound (juce::SynthesiserSound* sound) override
    {
        return dynamic_cast<DefaultSynthSound*> (sound) != nullptr;
    }

    void startNote (int midiNoteNumber, float velocity,
                    juce::SynthesiserSound*, int /*currentPitchWheelPosition*/) override
    {
        phase = 0.0;
        lfoPhase = 0.0;
        currentFreqHz = juce::MidiMessage::getMidiNoteInHertz(midiNoteNumber);
        noteVelocityNormalized = juce::jlimit(0.0f, 1.0f, velocity);
        // Clean per-voice headroom so multi-track polyphonic chords never clip the master bus
        level = noteVelocityNormalized * 0.22;
        lpLast = 0.0f;

        juce::ADSR::Parameters envParams;
        envParams.attack = juce::jlimit(0.0f, 10.0f, synthState.attackSeconds.load());
        envParams.decay = juce::jlimit(0.0f, 10.0f, synthState.decaySeconds.load());
        envParams.sustain = juce::jlimit(0.0f, 1.0f, synthState.sustainLevel.load());
        envParams.release = juce::jlimit(0.001f, 30.0f, synthState.releaseSeconds.load());

        envelope.setSampleRate(getSampleRate());
        envelope.setParameters(envParams);
        envelope.noteOn();
    }

    void stopNote (float /*velocity*/, bool allowTailOff) override
    {
        if (allowTailOff)
        {
            envelope.noteOff();
        }
        else
        {
            envelope.reset();
            clearCurrentNote();
        }
    }

    void pitchWheelMoved (int) override {}
    void controllerMoved (int, int) override {}

    void renderNextBlock (juce::AudioBuffer<float>& outputBuffer, int startSample, int numSamples) override
    {
        const double sampleRate = getSampleRate();
        if (sampleRate <= 0.0)
            return;

        const int waveform = synthState.waveform.load();
        const float baseCutoffHz = juce::jlimit(40.0f, 20000.0f, synthState.cutoffHz.load());
        const float cutoffVelocityDeltaHz = juce::jlimit(-20000.0f, 20000.0f,
                                 synthState.cutoffVelocityDeltaHz.load());
        // Bounded velocity-to-cutoff support for the default-synth low-pass only.
        const float cutoffHz = juce::jlimit(40.0f, 20000.0f,
                            baseCutoffHz + noteVelocityNormalized * cutoffVelocityDeltaHz);
        const float lfoRateHz = juce::jlimit(0.0f, 40.0f, synthState.lfoRateHz.load());
        const float lfoDepth = juce::jlimit(0.0f, 1.0f, synthState.lfoDepth.load());

        // One-pole lowpass coefficient
        const float alpha = std::exp(-2.0f * (float)juce::MathConstants<double>::pi * cutoffHz / (float)sampleRate);

        while (--numSamples >= 0)
        {
            const float env = envelope.getNextSample();
            if (!envelope.isActive())
            {
                clearCurrentNote();
                break;
            }

            // Oscillator
            float osc = 0.0f;
            const float phaseNorm = (float)(phase / (2.0 * juce::MathConstants<double>::pi));
            const float frac = phaseNorm - std::floor(phaseNorm);

            switch (waveform)
            {
                case (int)mmg::AudioEngine::DefaultSynthWaveform::Triangle:
                {
                    // Triangle in [-1,1]
                    osc = 4.0f * std::fabs(frac - 0.5f) - 1.0f;
                    break;
                }
                case (int)mmg::AudioEngine::DefaultSynthWaveform::Saw:
                {
                    osc = 2.0f * frac - 1.0f;
                    break;
                }
                case (int)mmg::AudioEngine::DefaultSynthWaveform::Square:
                {
                    osc = (frac < 0.5f) ? 1.0f : -1.0f;
                    break;
                }
                case (int)mmg::AudioEngine::DefaultSynthWaveform::Sine:
                default:
                {
                    osc = std::sin((float)phase);
                    break;
                }
            }

            // Simple amplitude LFO (tremolo)
            float lfo = 1.0f;
            if (lfoRateHz > 0.0f && lfoDepth > 0.0f)
            {
                const float lfoSin = std::sin((float)lfoPhase);
                lfo = 1.0f - lfoDepth + lfoDepth * (0.5f * (lfoSin + 1.0f));
            }

            float sample = osc * (float)level * env * lfo;

            // One-pole lowpass
            lpLast = (1.0f - alpha) * sample + alpha * lpLast;
            sample = lpLast;

            for (auto i = outputBuffer.getNumChannels(); --i >= 0;)
                outputBuffer.addSample(i, startSample, sample);

            phase += (2.0 * juce::MathConstants<double>::pi * currentFreqHz) / sampleRate;
            if (phase >= 2.0 * juce::MathConstants<double>::pi)
                phase -= 2.0 * juce::MathConstants<double>::pi;

            if (lfoRateHz > 0.0f)
            {
                lfoPhase += (2.0 * juce::MathConstants<double>::pi * (double)lfoRateHz) / sampleRate;
                if (lfoPhase >= 2.0 * juce::MathConstants<double>::pi)
                    lfoPhase -= 2.0 * juce::MathConstants<double>::pi;
            }

            ++startSample;
        }
    }

    mmg::AudioEngine::Track::DefaultSynthState& synthState;
    juce::ADSR envelope;

    double currentFreqHz = 440.0;
    double phase = 0.0;
    double lfoPhase = 0.0;
    double level = 0.0;
    float noteVelocityNormalized = 0.0f;
    float lpLast = 0.0f;
};

//==============================================================================
// AudioEngine::Track Implementation
//==============================================================================

AudioEngine::Track::Track(int id, const juce::String& name, juce::AudioFormatManager& formatMgr)
    : id(id), name(name), formatManager(formatMgr)
{
    setName(name);
    // Setup simple sine synth as fallback
    simpleSynth.clearVoices();
    for (int i = 0; i < 8; ++i)
        simpleSynth.addVoice(new DefaultSynthVoice(defaultSynth));
        
    simpleSynth.clearSounds();
    simpleSynth.addSound(new DefaultSynthSound());
    
    activeInstrumentType = InstrumentType::SimpleSynth;
    for (auto& m : cachedSynthMacros)
        m.store(0.5f, std::memory_order_relaxed);
    midiBuffer.ensureSize(4096);
    hostedMidiScratch.ensureSize(8192);
    renderTempBuffer.setSize(2, 2048, false, true, true);
}

AudioTrackEngine::TrackFxChainPtr AudioEngine::Track::getFxChainSnapshot() const
{
    const juce::SpinLock::ScopedLockType sl(fxChainLock);
    return fxChainSnapshot;
}

AudioTrackEngine::TrackFxChainPtr AudioEngine::Track::swapFxChainSnapshot(AudioTrackEngine::TrackFxChainPtr next)
{
    const juce::SpinLock::ScopedLockType sl(fxChainLock);
    auto previous = std::move(fxChainSnapshot);
    fxChainSnapshot = std::move(next);
    return previous;
}

void AudioEngine::Track::updateInferredBusGroup()
{
    const juce::ScopedLock sl(trackLock);
    const juce::String group = AudioEngine::classifyTrackBusGroup(id, name, currentInstrumentId);
    const int idx = AudioEngine::parseTrackBusGroupIndex(group);
    inferredBusGroup.store(idx >= 0 ? idx : AudioEngine::kLiveFxBusMelodic, std::memory_order_relaxed);
}

void AudioEngine::Track::updateMetersFromBuffer(const juce::AudioBuffer<float>& buffer, int numSamples) noexcept
{
    if (numSamples <= 0)
        return;

    const int numChannels = buffer.getNumChannels();
    if (numChannels <= 0)
        return;

    const float rmsL = buffer.getRMSLevel(0, 0, numSamples);
    const float peakL = buffer.getMagnitude(0, 0, numSamples);
    const float rmsR = (numChannels >= 2) ? buffer.getRMSLevel(1, 0, numSamples) : rmsL;
    const float peakR = (numChannels >= 2) ? buffer.getMagnitude(1, 0, numSamples) : peakL;

    rmsLevelL.store(rmsL, std::memory_order_relaxed);
    rmsLevelR.store(rmsR, std::memory_order_relaxed);
    peakLevelL.store(peakL, std::memory_order_relaxed);
    peakLevelR.store(peakR, std::memory_order_relaxed);
    rmsLevel.store(0.5f * (rmsL + rmsR), std::memory_order_relaxed);
    peakLevel.store(juce::jmax(peakL, peakR), std::memory_order_relaxed);
}

void AudioEngine::Track::setDefaultSynthWaveform(DefaultSynthWaveform waveform)
{
    defaultSynth.waveform.store((int)waveform);
}

AudioEngine::DefaultSynthWaveform AudioEngine::Track::getDefaultSynthWaveform() const noexcept
{
    const int raw = juce::jlimit(0, 3, defaultSynth.waveform.load(std::memory_order_relaxed));
    return static_cast<DefaultSynthWaveform>(raw);
}

void AudioEngine::Track::setDefaultSynthParam(DefaultSynthParam param, float value)
{
    switch (param)
    {
        case DefaultSynthParam::AttackSeconds:
            defaultSynth.attackSeconds.store(value);
            break;
        case DefaultSynthParam::DecaySeconds:
            defaultSynth.decaySeconds.store(value);
            break;
        case DefaultSynthParam::SustainLevel:
            defaultSynth.sustainLevel.store(value);
            break;
        case DefaultSynthParam::ReleaseSeconds:
            defaultSynth.releaseSeconds.store(value);
            break;
        case DefaultSynthParam::CutoffHz:
            defaultSynth.cutoffHz.store(value);
            break;
        case DefaultSynthParam::CutoffVelocityDeltaHz:
            defaultSynth.cutoffVelocityDeltaHz.store(value);
            break;
        case DefaultSynthParam::LfoRateHz:
            defaultSynth.lfoRateHz.store(value);
            break;
        case DefaultSynthParam::LfoDepth:
            defaultSynth.lfoDepth.store(value);
            break;
        default:
            break;
    }
}

float AudioEngine::Track::getDefaultSynthParam(DefaultSynthParam param) const noexcept
{
    switch (param)
    {
        case DefaultSynthParam::AttackSeconds:         return defaultSynth.attackSeconds.load(std::memory_order_relaxed);
        case DefaultSynthParam::DecaySeconds:          return defaultSynth.decaySeconds.load(std::memory_order_relaxed);
        case DefaultSynthParam::SustainLevel:          return defaultSynth.sustainLevel.load(std::memory_order_relaxed);
        case DefaultSynthParam::ReleaseSeconds:        return defaultSynth.releaseSeconds.load(std::memory_order_relaxed);
        case DefaultSynthParam::CutoffHz:              return defaultSynth.cutoffHz.load(std::memory_order_relaxed);
        case DefaultSynthParam::CutoffVelocityDeltaHz: return defaultSynth.cutoffVelocityDeltaHz.load(std::memory_order_relaxed);
        case DefaultSynthParam::LfoRateHz:             return defaultSynth.lfoRateHz.load(std::memory_order_relaxed);
        case DefaultSynthParam::LfoDepth:              return defaultSynth.lfoDepth.load(std::memory_order_relaxed);
        default:                                       return 0.0f;
    }
}

AudioEngine::Track::~Track()
{
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    fastAnalogSynth.store(nullptr, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    fastHybridInstrument.store(nullptr, std::memory_order_release);
}

void AudioEngine::Track::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    if (sampleRate > 0.0)
        currentSampleRate = sampleRate;
    if (samplesPerBlock > 0)
        currentBufferSize = samplesPerBlock;

    midiBuffer.ensureSize(4096);
    hostedMidiScratch.ensureSize(8192);
    const int targetFrames = juce::jmax(currentBufferSize, 2048);
    if (renderTempBuffer.getNumChannels() < 2 || renderTempBuffer.getNumSamples() < targetFrames)
        renderTempBuffer.setSize(2, targetFrames, false, true, true);

    simpleSynth.setCurrentPlaybackSampleRate(currentSampleRate);
    if (sampler)
        sampler->prepareToPlay(currentSampleRate, currentBufferSize);
    
    if (sf2Instrument)
        sf2Instrument->prepareToPlay(currentSampleRate, currentBufferSize);
    if (sfzInstrument)
        sfzInstrument->setSampleRate(currentSampleRate);
    if (analogSynth)
        analogSynth->prepare(currentSampleRate, currentBufferSize);
    if (hybridInstrument)
        hybridInstrument->prepare(currentSampleRate, currentBufferSize);
    if (hostedPlugin)
        hostedPlugin->prepare(currentSampleRate, currentBufferSize);

    snapSmoothersOnNextBlock();
}

void AudioEngine::Track::snapSmoothersOnNextBlock() noexcept
{
    smoothersResetRequested.store(true, std::memory_order_release);
}

bool AudioEngine::Track::isMixGateFullyClosed() const noexcept
{
    return smoothersInitialized
        && !smoothersResetRequested.load(std::memory_order_acquire)
        && !mixGateGain.isSmoothing()
        && mixGateGain.getCurrentValue() <= 1.0e-6f;
}

bool AudioEngine::Track::isAuxSendAActive() const noexcept
{
    return sendA.load(std::memory_order_relaxed) > 1.0e-4f
        || (smoothersInitialized && (smoothedSendA.isSmoothing() || smoothedSendA.getCurrentValue() > 1.0e-4f));
}

void AudioEngine::Track::addSmoothedAuxSendsFromBuffer(const juce::AudioBuffer<float>& sourceBuffer,
                                                       int numSamples,
                                                       juce::AudioBuffer<float>* auxSendABuffer,
                                                       juce::AudioBuffer<float>* auxSendBBuffer) noexcept
{
    if (numSamples <= 0 || sourceBuffer.getNumChannels() <= 0)
        return;

    if (auxSendABuffer != nullptr
        && auxSendABuffer->getNumChannels() >= 2
        && auxSendABuffer->getNumSamples() >= numSamples)
    {
        smoothedSendA.setTargetValue(sendA.load(std::memory_order_relaxed));
        addSmoothedAuxSend(*auxSendABuffer, sourceBuffer, numSamples, smoothedSendA);
    }
    if (auxSendBBuffer != nullptr
        && auxSendBBuffer->getNumChannels() >= 2
        && auxSendBBuffer->getNumSamples() >= numSamples)
    {
        smoothedSendB.setTargetValue(sendB.load(std::memory_order_relaxed));
        addSmoothedAuxSend(*auxSendBBuffer, sourceBuffer, numSamples, smoothedSendB);
    }
}

void AudioEngine::Track::allNotesOff(bool allowTailOff)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, allowTailOff);
    if (sampler)
        sampler->allNotesOff(0, allowTailOff);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
    {
        if (allowTailOff)
            analogSynth->allNotesOff();
        else
            analogSynth->reset();
    }
    if (hybridInstrument)
    {
        if (allowTailOff)
            hybridInstrument->allNotesOff();
        else
            hybridInstrument->reset();
    }
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        if (!allowTailOff)
            hostedPlugin->reset();
    }
    if (!allowTailOff && attachedPadSampler != nullptr)
        attachedPadSampler->allNotesOff();
}

void AudioEngine::Track::resetMeters() noexcept
{
    rmsLevel.store(0.0f, std::memory_order_relaxed);
    peakLevel.store(0.0f, std::memory_order_relaxed);
    rmsLevelL.store(0.0f, std::memory_order_relaxed);
    rmsLevelR.store(0.0f, std::memory_order_relaxed);
    peakLevelL.store(0.0f, std::memory_order_relaxed);
    peakLevelR.store(0.0f, std::memory_order_relaxed);
}

void AudioEngine::Track::discardPendingMidiAndSilence()
{
    resetMeters();

    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    if (!wasSilencedByMix)
    {
        simpleSynth.allNotesOff(0, false);
        if (sampler)
            sampler->allNotesOff(0, false);
        if (sf2Instrument)
            sf2Instrument->allNotesOff();
        if (sfzInstrument)
            sfzInstrument->allNotesOff();
        if (analogSynth)
            analogSynth->reset();
        if (hostedPlugin)
        {
            hostedPlugin->allNotesOff();
            hostedPlugin->reset();
        }
        if (attachedPadSampler != nullptr)
            attachedPadSampler->allNotesOff();
        wasSilencedByMix = true;
    }
}

void AudioEngine::Track::enqueueExpressiveEvent(ExpressiveKind kind, int value1, int value2, int sampleOffset) noexcept
{
    const juce::SpinLock::ScopedLockType sl(expressiveWriteLock);
    const uint32_t w = expressiveWriteIdx.load(std::memory_order_relaxed);
    const uint32_t nextW = (w + 1u) & kExpressiveQueueMask;
    if (nextW == expressiveReadIdx.load(std::memory_order_acquire))
        return;

    expressiveQueue[w] = ExpressiveMidiEvent { kind, value1, value2, juce::jmax(0, sampleOffset) };
    expressiveWriteIdx.store(nextW, std::memory_order_release);
}

bool AudioEngine::Track::hasPendingExpressiveEvents() const noexcept
{
    const uint32_t r = expressiveResetRequested.load(std::memory_order_acquire)
        ? expressiveResetTargetWriteIdx.load(std::memory_order_acquire)
        : expressiveReadIdx.load(std::memory_order_acquire);
    return r != expressiveWriteIdx.load(std::memory_order_acquire);
}

int AudioEngine::Track::drainExpressiveEvents(ExpressiveMidiEvent* dest, int maxCount) noexcept
{
    uint32_t r = expressiveReadIdx.load(std::memory_order_relaxed);
    const uint32_t w = expressiveWriteIdx.load(std::memory_order_acquire);
    if (expressiveResetRequested.exchange(false, std::memory_order_acq_rel))
    {
        r = expressiveResetTargetWriteIdx.load(std::memory_order_acquire);
        expressiveReadIdx.store(r, std::memory_order_release);
    }

    int count = 0;
    while (r != w && count < maxCount)
    {
        dest[count++] = expressiveQueue[r];
        r = (r + 1u) & kExpressiveQueueMask;
    }
    expressiveReadIdx.store(r, std::memory_order_release);
    return count;
}

void AudioEngine::Track::clearExpressiveQueueAndResetState() noexcept
{
    {
        const juce::SpinLock::ScopedLockType sl(expressiveWriteLock);
        expressiveResetTargetWriteIdx.store(expressiveWriteIdx.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
        expressiveResetRequested.store(true, std::memory_order_release);
    }
    lastPitchWheel.store(8192, std::memory_order_relaxed);
    lastModWheel.store(0, std::memory_order_relaxed);
    lastExpression.store(127, std::memory_order_relaxed);
    lastSustainActive.store(false, std::memory_order_relaxed);
    lastPortamentoEnabled.store(false, std::memory_order_relaxed);
    lastPortamentoTime.store(0, std::memory_order_relaxed);
    lastBrightness.store(64, std::memory_order_relaxed);
    lastPitchRangeSemitones.store(2.0f, std::memory_order_relaxed);
    lastAftertouch.store(0.0f, std::memory_order_relaxed);
    trackRpnMsb.store(127, std::memory_order_relaxed);
    trackRpnLsb.store(127, std::memory_order_relaxed);
    trackRpnDataMsb.store(2, std::memory_order_relaxed);
}

void AudioEngine::Track::setPitchWheel(int pitchWheelValue, int sampleOffset) noexcept
{
    const int clamped = juce::jlimit(0, 16383, pitchWheelValue);
    lastPitchWheel.store(clamped, std::memory_order_relaxed);
    enqueueExpressiveEvent(ExpressiveKind::PitchWheel, clamped, 0, sampleOffset);
}

void AudioEngine::Track::handleControlChange(int controllerNumber, int controllerValue, int sampleOffset) noexcept
{
    const int cc = juce::jlimit(0, 127, controllerNumber);
    const int val = juce::jlimit(0, 127, controllerValue);

    switch (cc)
    {
        case 1:
            lastModWheel.store(val, std::memory_order_relaxed);
            break;
        case 5:
            lastPortamentoTime.store(val, std::memory_order_relaxed);
            break;
        case 11:
            lastExpression.store(val, std::memory_order_relaxed);
            break;
        case 64:
            lastSustainActive.store(val >= 64, std::memory_order_relaxed);
            break;
        case 65:
            lastPortamentoEnabled.store(val >= 64, std::memory_order_relaxed);
            break;
        case 74:
            lastBrightness.store(val, std::memory_order_relaxed);
            break;
        case 101:
            trackRpnMsb.store(val, std::memory_order_relaxed);
            break;
        case 100:
            trackRpnLsb.store(val, std::memory_order_relaxed);
            break;
        case 98:
        case 99:
            trackRpnMsb.store(127, std::memory_order_relaxed);
            trackRpnLsb.store(127, std::memory_order_relaxed);
            break;
        case 6:
            if (trackRpnMsb.load(std::memory_order_relaxed) == 0
                && trackRpnLsb.load(std::memory_order_relaxed) == 0)
            {
                trackRpnDataMsb.store(val, std::memory_order_relaxed);
                lastPitchRangeSemitones.store(juce::jlimit(0.0f, 24.0f, static_cast<float>(val)),
                                              std::memory_order_relaxed);
            }
            break;
        case 38:
            if (trackRpnMsb.load(std::memory_order_relaxed) == 0
                && trackRpnLsb.load(std::memory_order_relaxed) == 0)
            {
                const float range = juce::jlimit(
                    0.0f, 24.0f,
                    static_cast<float>(trackRpnDataMsb.load(std::memory_order_relaxed))
                        + 0.01f * static_cast<float>(val));
                lastPitchRangeSemitones.store(range, std::memory_order_relaxed);
            }
            break;
        case 121:
            lastPitchWheel.store(8192, std::memory_order_relaxed);
            lastModWheel.store(0, std::memory_order_relaxed);
            lastExpression.store(127, std::memory_order_relaxed);
            lastSustainActive.store(false, std::memory_order_relaxed);
            lastPortamentoEnabled.store(false, std::memory_order_relaxed);
            lastPortamentoTime.store(0, std::memory_order_relaxed);
            lastBrightness.store(64, std::memory_order_relaxed);
            lastPitchRangeSemitones.store(2.0f, std::memory_order_relaxed);
            trackRpnMsb.store(127, std::memory_order_relaxed);
            trackRpnLsb.store(127, std::memory_order_relaxed);
            trackRpnDataMsb.store(2, std::memory_order_relaxed);
            break;
        default:
            break;
    }

    enqueueExpressiveEvent(ExpressiveKind::ControlChange, cc, val, sampleOffset);
}

void AudioEngine::Track::setAftertouch(float pressure01, int sampleOffset) noexcept
{
    const float clamped = std::isfinite(pressure01) ? juce::jlimit(0.0f, 1.0f, pressure01) : 0.0f;
    lastAftertouch.store(clamped, std::memory_order_relaxed);
    const int midiVal = juce::jlimit(0, 127, juce::roundToInt(clamped * 127.0f));
    enqueueExpressiveEvent(ExpressiveKind::Aftertouch, midiVal, 0, sampleOffset);
}

void AudioEngine::Track::releaseResources() 
{
    allNotesOff(false);
    if (sampler)
        sampler->releaseResources();
}

void AudioEngine::Track::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                         int startSample,
                                         int numSamples,
                                         const MpcRepeatBlockEvent* repeatEvents,
                                         int numRepeatEvents,
                                         juce::AudioBuffer<float>* auxSendABuffer,
                                         juce::AudioBuffer<float>* auxSendBBuffer,
                                         bool silencedByMix)
{
    const int outChannels = outputBuffer.getNumChannels();
    if (outChannels <= 0 || numSamples <= 0)
        return;

    const bool effectivelySilenced = silencedByMix || muted.load();
    const double sr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const float vol = volume.load();
    const float p = juce::jlimit(-1.0f, 1.0f, pan.load());
    float targetGainL = vol;
    float targetGainR = vol;
    if (outChannels >= 2)
        computeEqualPowerStereoGains(vol, p, targetGainL, targetGainR);
    const float targetGate = effectivelySilenced ? 0.0f : 1.0f;

    const bool needSnap = smoothersResetRequested.exchange(false, std::memory_order_acq_rel)
                       || !smoothersInitialized
                       || std::abs(smootherSampleRate - sr) > 0.5;
    if (needSnap)
    {
        mixGateGain.reset(sr, kControlRampSeconds);
        mixGateGain.setCurrentAndTargetValue(targetGate);
        smoothedGainL.reset(sr, kControlRampSeconds);
        smoothedGainL.setCurrentAndTargetValue(targetGainL);
        smoothedGainR.reset(sr, kControlRampSeconds);
        smoothedGainR.setCurrentAndTargetValue(targetGainR);
        smoothedSendA.reset(sr, kControlRampSeconds);
        smoothedSendA.setCurrentAndTargetValue(sendA.load(std::memory_order_relaxed));
        smoothedSendB.reset(sr, kControlRampSeconds);
        smoothedSendB.setCurrentAndTargetValue(sendB.load(std::memory_order_relaxed));
        smootherSampleRate = sr;
        smoothersInitialized = true;
    }
    else
    {
        mixGateGain.setTargetValue(targetGate);
        smoothedGainL.setTargetValue(targetGainL);
        smoothedGainR.setTargetValue(targetGainR);
    }

    if (effectivelySilenced && !mixGateGain.isSmoothing() && mixGateGain.getCurrentValue() <= 1.0e-6f)
    {
        discardPendingMidiAndSilence();
        return;
    }

    if (!effectivelySilenced)
        wasSilencedByMix = false;
        
    // Render synth to a pre-allocated temp buffer (zero heap allocation in normal audio blocks)
    juce::AudioBuffer<float> fallbackTempBuffer;
    juce::AudioBuffer<float>* backingBuf = nullptr;
    if (outChannels <= renderTempBuffer.getNumChannels() && numSamples <= renderTempBuffer.getNumSamples())
    {
        renderTempBuffer.clear(0, numSamples);
        backingBuf = &renderTempBuffer;
    }
    else
    {
        fallbackTempBuffer.setSize(outChannels, numSamples, false, true, true);
        backingBuf = &fallbackTempBuffer;
    }
    juce::AudioBuffer<float> tempBuffer(backingBuf->getArrayOfWritePointers(), outChannels, numSamples);

    // Drain lock-free expressive MIDI events onto stack (zero locks, zero heap allocations)
    std::array<ExpressiveMidiEvent, kExpressiveQueueCapacity> drainedEvents {};
    const int numDrained = drainExpressiveEvents(drainedEvents.data(), static_cast<int>(kExpressiveQueueCapacity));

    // Stable insertion sort by sampleOffset (preserves exact arrival order for identical offsets)
    for (int i = 1; i < numDrained; ++i)
    {
        const ExpressiveMidiEvent key = drainedEvents[(size_t)i];
        int j = i - 1;
        while (j >= 0 && drainedEvents[(size_t)j].sampleOffset > key.sampleOffset)
        {
            drainedEvents[(size_t)(j + 1)] = drainedEvents[(size_t)j];
            --j;
        }
        drainedEvents[(size_t)(j + 1)] = key;
    }
    
    bool isMpcSample = false;
    {
        const juce::ScopedLock sl(trackLock);
        isMpcSample = (activeInstrumentType == InstrumentType::MpcSampleTrack);
        
        switch (activeInstrumentType)
        {
            case InstrumentType::SF2:
                if (sf2Instrument && sf2Instrument->isLoaded())
                {
                    if (midiBuffer.isEmpty() && numDrained == 0)
                    {
                        sf2Instrument->renderNextBlock(tempBuffer, 0, numSamples);
                    }
                    else
                    {
                        int cursor = 0;
                        auto it = midiBuffer.begin();
                        const auto end = midiBuffer.end();
                        int eIdx = 0;

                        while (it != end || eIdx < numDrained)
                        {
                            const int midiPos = (it != end)
                                ? juce::jlimit(cursor, numSamples, (*it).samplePosition)
                                : (numSamples + 1);
                            const int exprPos = (eIdx < numDrained)
                                ? juce::jlimit(cursor, numSamples, drainedEvents[(size_t)eIdx].sampleOffset)
                                : (numSamples + 1);
                            const int nextPos = juce::jmin(midiPos, exprPos);

                            if (nextPos > cursor && nextPos <= numSamples)
                            {
                                sf2Instrument->renderNextBlock(tempBuffer, cursor, nextPos - cursor);
                                cursor = nextPos;
                            }

                            struct DeferredNoteOn
                            {
                                int note;
                                float velocity;
                            };
                            std::array<DeferredNoteOn, 64> deferredNoteOns {};
                            int numDeferredNoteOns = 0;

                            // Priority 0: note-off and choke events at nextPos
                            while (it != end && juce::jlimit(cursor, numSamples, (*it).samplePosition) == nextPos)
                            {
                                const auto msg = (*it).getMessage();
                                if (msg.isNoteOn() && msg.getVelocity() > 0)
                                {
                                    if (numDeferredNoteOns < static_cast<int>(deferredNoteOns.size()))
                                        deferredNoteOns[(size_t)numDeferredNoteOns++] = { msg.getNoteNumber(), msg.getFloatVelocity() };
                                    else
                                        sf2Instrument->noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
                                }
                                else if (msg.isNoteOff() && msg.getChannel() == 2)
                                {
                                    sf2Instrument->chokeNote(msg.getNoteNumber());
                                }
                                else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
                                {
                                    sf2Instrument->noteOff(msg.getNoteNumber());
                                }
                                ++it;
                            }

                            // Priority 1: expressive pitchwheel & CC events at nextPos (exact arrival order)
                            while (eIdx < numDrained
                                   && juce::jlimit(cursor, numSamples, drainedEvents[(size_t)eIdx].sampleOffset) == nextPos)
                            {
                                const auto& ev = drainedEvents[(size_t)eIdx++];
                                if (ev.kind == ExpressiveKind::PitchWheel)
                                    sf2Instrument->setPitchWheel(ev.value1);
                                else if (ev.kind == ExpressiveKind::ControlChange)
                                    sf2Instrument->handleMidiControlChange(ev.value1, ev.value2);
                            }

                            // Priority 2: note-on events at nextPos (inherit updated pitchwheel/CC state)
                            for (int i = 0; i < numDeferredNoteOns; ++i)
                                sf2Instrument->noteOn(deferredNoteOns[(size_t)i].note, deferredNoteOns[(size_t)i].velocity);
                        }

                        if (cursor < numSamples)
                            sf2Instrument->renderNextBlock(tempBuffer, cursor, numSamples - cursor);
                    }
                }
                break;
                
            case InstrumentType::SFZ:
                if (sfzInstrument && sfzInstrument->isLoaded())
                {
                    if (midiBuffer.isEmpty())
                    {
                        sfzInstrument->renderNextBlock(tempBuffer, 0, numSamples);
                    }
                    else
                    {
                        int cursor = 0;
                        for (const auto metadata : midiBuffer)
                        {
                            const int evPos = juce::jlimit(cursor, numSamples, metadata.samplePosition);
                            if (evPos > cursor)
                            {
                                sfzInstrument->renderNextBlock(tempBuffer, cursor, evPos - cursor);
                                cursor = evPos;
                            }
                            const auto msg = metadata.getMessage();
                            if (msg.isNoteOn() && msg.getVelocity() > 0)
                                sfzInstrument->noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
                            else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
                                sfzInstrument->noteOff(msg.getNoteNumber());
                        }
                        if (cursor < numSamples)
                            sfzInstrument->renderNextBlock(tempBuffer, cursor, numSamples - cursor);
                    }
                }
                break;
                
            case InstrumentType::ExpansionSampler:
                if (sampler && sampler->isLoaded())
                {
                    for (int i = 0; i < numDrained; ++i)
                    {
                        const auto& ev = drainedEvents[(size_t)i];
                        const int pos = juce::jlimit(0, juce::jmax(0, numSamples - 1), ev.sampleOffset);
                        if (ev.kind == ExpressiveKind::PitchWheel)
                            midiBuffer.addEvent(juce::MidiMessage::pitchWheel(1, ev.value1), pos);
                        else if (ev.kind == ExpressiveKind::ControlChange)
                            midiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, ev.value1, ev.value2), pos);
                        else if (ev.kind == ExpressiveKind::Aftertouch)
                            midiBuffer.addEvent(juce::MidiMessage::channelPressureChange(1, ev.value1), pos);
                    }
                    sampler->renderNextBlock(tempBuffer, midiBuffer, 0, numSamples);
                }
                break;
                
            case InstrumentType::ApolloAnalog:
                if (analogSynth)
                {
                    analogSynth->setPitchBendRange(lastPitchRangeSemitones.load(std::memory_order_relaxed));

                    if (midiBuffer.isEmpty() && numDrained == 0)
                    {
                        analogSynth->renderNextBlock(tempBuffer, 0, numSamples);
                    }
                    else
                    {
                        int cursor = 0;
                        auto it = midiBuffer.begin();
                        const auto end = midiBuffer.end();
                        int eIdx = 0;

                        while (it != end || eIdx < numDrained)
                        {
                            const int midiPos = (it != end)
                                ? juce::jlimit(cursor, numSamples, (*it).samplePosition)
                                : (numSamples + 1);
                            const int exprPos = (eIdx < numDrained)
                                ? juce::jlimit(cursor, numSamples, drainedEvents[(size_t)eIdx].sampleOffset)
                                : (numSamples + 1);
                            const int nextPos = juce::jmin(midiPos, exprPos);

                            if (nextPos > cursor && nextPos <= numSamples)
                            {
                                analogSynth->renderNextBlock(tempBuffer, cursor, nextPos - cursor);
                                cursor = nextPos;
                            }

                            struct DeferredAnalogNoteOn
                            {
                                int note;
                                float velocity;
                            };
                            std::array<DeferredAnalogNoteOn, 64> deferredNoteOns {};
                            int numDeferredNoteOns = 0;

                            // Priority 0: note-off events at nextPos
                            while (it != end && juce::jlimit(cursor, numSamples, (*it).samplePosition) == nextPos)
                            {
                                const auto msg = (*it).getMessage();
                                if (msg.isNoteOn() && msg.getVelocity() > 0)
                                {
                                    if (numDeferredNoteOns < static_cast<int>(deferredNoteOns.size()))
                                        deferredNoteOns[(size_t)numDeferredNoteOns++] = { msg.getNoteNumber(), msg.getFloatVelocity() };
                                    else
                                        analogSynth->noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
                                }
                                else if (msg.isNoteOff() && msg.getChannel() == 2)
                                {
                                    analogSynth->chokeNote(msg.getNoteNumber());
                                }
                                else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
                                {
                                    analogSynth->noteOff(msg.getNoteNumber());
                                }
                                ++it;
                            }

                            // Priority 1: expressive pitchwheel, CC & aftertouch events at nextPos (exact arrival order)
                            while (eIdx < numDrained
                                   && juce::jlimit(cursor, numSamples, drainedEvents[(size_t)eIdx].sampleOffset) == nextPos)
                            {
                                const auto& ev = drainedEvents[(size_t)eIdx++];
                                if (ev.kind == ExpressiveKind::PitchWheel)
                                    analogSynth->setPitchBend(ev.value1);
                                else if (ev.kind == ExpressiveKind::ControlChange)
                                    analogSynth->setController(ev.value1, ev.value2);
                                else if (ev.kind == ExpressiveKind::Aftertouch)
                                    analogSynth->setAftertouch(juce::jlimit(0.0f, 1.0f, ev.value1 / 127.0f));
                            }

                            // Priority 2: note-on events at nextPos (inherit updated pitchwheel/CC state)
                            for (int i = 0; i < numDeferredNoteOns; ++i)
                                analogSynth->noteOn(deferredNoteOns[(size_t)i].note, deferredNoteOns[(size_t)i].velocity);
                        }

                        if (cursor < numSamples)
                            analogSynth->renderNextBlock(tempBuffer, cursor, numSamples - cursor);
                    }
                }
                break;

            case InstrumentType::HybridInstrument:
                if (hybridInstrument)
                {
                    hybridInstrument->setPitchBendRange(lastPitchRangeSemitones.load(std::memory_order_relaxed));

                    if (midiBuffer.isEmpty() && numDrained == 0)
                    {
                        hybridInstrument->renderNextBlock(tempBuffer, 0, numSamples);
                    }
                    else
                    {
                        int cursor = 0;
                        auto it = midiBuffer.begin();
                        const auto end = midiBuffer.end();
                        int eIdx = 0;

                        while (it != end || eIdx < numDrained)
                        {
                            const int midiPos = (it != end)
                                ? juce::jlimit(cursor, numSamples, (*it).samplePosition)
                                : (numSamples + 1);
                            const int exprPos = (eIdx < numDrained)
                                ? juce::jlimit(cursor, numSamples, drainedEvents[(size_t)eIdx].sampleOffset)
                                : (numSamples + 1);
                            const int nextPos = juce::jmin(midiPos, exprPos);

                            if (nextPos > cursor && nextPos <= numSamples)
                            {
                                hybridInstrument->renderNextBlock(tempBuffer, cursor, nextPos - cursor);
                                cursor = nextPos;
                            }

                            struct DeferredHybridNoteOn
                            {
                                int note;
                                float velocity;
                            };
                            std::array<DeferredHybridNoteOn, 64> deferredNoteOns {};
                            int numDeferredNoteOns = 0;

                            while (it != end && juce::jlimit(cursor, numSamples, (*it).samplePosition) == nextPos)
                            {
                                const auto msg = (*it).getMessage();
                                if (msg.isNoteOn() && msg.getVelocity() > 0)
                                {
                                    if (numDeferredNoteOns < static_cast<int>(deferredNoteOns.size()))
                                        deferredNoteOns[(size_t)numDeferredNoteOns++] = { msg.getNoteNumber(), msg.getFloatVelocity() };
                                    else
                                        hybridInstrument->noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
                                }
                                else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
                                {
                                    hybridInstrument->noteOff(msg.getNoteNumber());
                                }
                                ++it;
                            }

                            while (eIdx < numDrained
                                   && juce::jlimit(cursor, numSamples, drainedEvents[(size_t)eIdx].sampleOffset) == nextPos)
                            {
                                const auto& ev = drainedEvents[(size_t)eIdx++];
                                if (ev.kind == ExpressiveKind::PitchWheel)
                                    hybridInstrument->setPitchWheel(ev.value1);
                                else if (ev.kind == ExpressiveKind::ControlChange)
                                    hybridInstrument->handleControlChange(ev.value1, ev.value2);
                            }

                            for (int i = 0; i < numDeferredNoteOns; ++i)
                                hybridInstrument->noteOn(deferredNoteOns[(size_t)i].note, deferredNoteOns[(size_t)i].velocity);
                        }

                        if (cursor < numSamples)
                            hybridInstrument->renderNextBlock(tempBuffer, cursor, numSamples - cursor);
                    }
                }
                break;

            case InstrumentType::HostedPlugin:
                if (hostedPlugin)
                {
                    hostedMidiScratch.clear();
                    const int maxSamplePos = juce::jmax(0, numSamples - 1);

                    if (!midiBuffer.isEmpty() || numDrained > 0)
                    {
                        auto it = midiBuffer.begin();
                        const auto end = midiBuffer.end();
                        int eIdx = 0;

                        while (it != end || eIdx < numDrained)
                        {
                            const int midiPos = (it != end)
                                ? juce::jlimit(0, maxSamplePos, (*it).samplePosition)
                                : (maxSamplePos + 1);
                            const int exprPos = (eIdx < numDrained)
                                ? juce::jlimit(0, maxSamplePos, drainedEvents[(size_t)eIdx].sampleOffset)
                                : (maxSamplePos + 1);
                            const int nextPos = juce::jmin(midiPos, exprPos);

                            struct DeferredHostedNoteOn
                            {
                                int note;
                                float velocity;
                            };
                            std::array<DeferredHostedNoteOn, 64> deferredNoteOns {};
                            int numDeferredNoteOns = 0;

                            // Priority 0: NoteOff events at nextPos
                            while (it != end && juce::jlimit(0, maxSamplePos, (*it).samplePosition) == nextPos)
                            {
                                const auto msg = (*it).getMessage();
                                if (msg.isNoteOn() && msg.getVelocity() > 0)
                                {
                                    if (numDeferredNoteOns < static_cast<int>(deferredNoteOns.size()))
                                        deferredNoteOns[(size_t)numDeferredNoteOns++] = { msg.getNoteNumber(), msg.getFloatVelocity() };
                                    else
                                        hostedMidiScratch.addEvent(juce::MidiMessage::noteOn(1, msg.getNoteNumber(), msg.getFloatVelocity()), nextPos);
                                }
                                else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
                                {
                                    hostedMidiScratch.addEvent(juce::MidiMessage::noteOff(1, msg.getNoteNumber()), nextPos);
                                }
                                else
                                {
                                    hostedMidiScratch.addEvent(msg, nextPos);
                                }
                                ++it;
                            }

                            // Priority 1: PitchWheel and ControlChange events at nextPos
                            while (eIdx < numDrained
                                   && juce::jlimit(0, maxSamplePos, drainedEvents[(size_t)eIdx].sampleOffset) == nextPos)
                            {
                                const auto& ev = drainedEvents[(size_t)eIdx++];
                                if (ev.kind == ExpressiveKind::PitchWheel)
                                    hostedMidiScratch.addEvent(juce::MidiMessage::pitchWheel(1, ev.value1), nextPos);
                                else if (ev.kind == ExpressiveKind::ControlChange)
                                    hostedMidiScratch.addEvent(juce::MidiMessage::controllerEvent(1, ev.value1, ev.value2), nextPos);
                                else if (ev.kind == ExpressiveKind::Aftertouch)
                                    hostedMidiScratch.addEvent(juce::MidiMessage::channelPressureChange(1, ev.value1), nextPos);
                            }

                            // Priority 2: NoteOn events at nextPos
                            for (int i = 0; i < numDeferredNoteOns; ++i)
                            {
                                hostedMidiScratch.addEvent(
                                    juce::MidiMessage::noteOn(1,
                                                              deferredNoteOns[(size_t)i].note,
                                                              deferredNoteOns[(size_t)i].velocity),
                                    nextPos);
                            }
                        }
                    }

                    hostedPlugin->renderNextBlock(tempBuffer, hostedMidiScratch, 0, numSamples);
                }
                break;

            case InstrumentType::MpcSampleTrack:
                // Dedicated MPC Sample Track: rendered exclusively by attachedPadSampler below - never emit Default Sine!
                break;

            case InstrumentType::SimpleSynth:
            case InstrumentType::None:
            default:
                for (int i = 0; i < numDrained; ++i)
                {
                    const auto& ev = drainedEvents[(size_t)i];
                    const int pos = juce::jlimit(0, juce::jmax(0, numSamples - 1), ev.sampleOffset);
                    if (ev.kind == ExpressiveKind::PitchWheel)
                        midiBuffer.addEvent(juce::MidiMessage::pitchWheel(1, ev.value1), pos);
                    else if (ev.kind == ExpressiveKind::ControlChange)
                        midiBuffer.addEvent(juce::MidiMessage::controllerEvent(1, ev.value1, ev.value2), pos);
                    else if (ev.kind == ExpressiveKind::Aftertouch)
                        midiBuffer.addEvent(juce::MidiMessage::channelPressureChange(1, ev.value1), pos);
                }
                simpleSynth.renderNextBlock(tempBuffer, midiBuffer, 0, numSamples);
                if (usingSingleSample)
                    tempBuffer.applyGain(0.45f);
                break;
        }
        midiBuffer.clear();
    }

    // Render this track's independent 16-pad sampler through per-track Volume, Pan, Meters, FX & Group Bus
    if (attachedPadSampler != nullptr && numSamples > 0)
    {
        bool hasTrackCustomRepeatEvents = false;
        if (repeatEvents != nullptr && numRepeatEvents > 0)
        {
            for (int e = 0; e < numRepeatEvents; ++e)
            {
                if (repeatEvents[e].isCustomSample && repeatEvents[e].targetTrackIndex == id)
                {
                    hasTrackCustomRepeatEvents = true;
                    break;
                }
            }
        }

        if (hasTrackCustomRepeatEvents)
        {
            int cursor = 0;
            for (int e = 0; e < numRepeatEvents; ++e)
            {
                const auto& ev = repeatEvents[e];
                if (!ev.isCustomSample || ev.targetTrackIndex != id)
                    continue;

                const int off = juce::jlimit(cursor, numSamples, ev.sampleOffset);
                if (off > cursor)
                {
                    attachedPadSampler->renderNextBlock(tempBuffer, cursor, off - cursor);
                    cursor = off;
                }
                if (ev.isNoteOn)
                    attachedPadSampler->triggerPad(ev.sourcePadIndex, ev.velocity, ev.voiceOverride);
                else
                    attachedPadSampler->releasePad(ev.sourcePadIndex);
            }
            if (cursor < numSamples)
                attachedPadSampler->renderNextBlock(tempBuffer, cursor, numSamples - cursor);
        }
        else if (isMpcSample
                 || attachedPadSampler->hasActiveVoicesAtomic()
                 || attachedPadSampler->isChopPreviewPlaying())
        {
            attachedPadSampler->renderNextBlock(tempBuffer, 0, numSamples);
        }
    }
    
    // Apply smoothed volume, equal-power stereo pan (0 dB center), and 12 ms mute/solo gate
    applySmoothedStereoGainToBuffer(smoothedGainL, smoothedGainR, mixGateGain, tempBuffer, numSamples);
    
    // Compute stereo L/R and mono RMS and peak for metering
    {
        const int numChannels = tempBuffer.getNumChannels();
        if (numChannels > 0 && numSamples > 0)
        {
            const float rmsL = tempBuffer.getRMSLevel(0, 0, numSamples);
            const float peakL = tempBuffer.getMagnitude(0, 0, numSamples);
            const float rmsR = (numChannels >= 2) ? tempBuffer.getRMSLevel(1, 0, numSamples) : rmsL;
            const float peakR = (numChannels >= 2) ? tempBuffer.getMagnitude(1, 0, numSamples) : peakL;

            rmsLevelL.store(rmsL, std::memory_order_relaxed);
            rmsLevelR.store(rmsR, std::memory_order_relaxed);
            peakLevelL.store(peakL, std::memory_order_relaxed);
            peakLevelR.store(peakR, std::memory_order_relaxed);
            rmsLevel.store(0.5f * (rmsL + rmsR), std::memory_order_relaxed);
            peakLevel.store(juce::jmax(peakL, peakR), std::memory_order_relaxed);
        }
        else
        {
            rmsLevelL.store(0.0f, std::memory_order_relaxed);
            rmsLevelR.store(0.0f, std::memory_order_relaxed);
            peakLevelL.store(0.0f, std::memory_order_relaxed);
            peakLevelR.store(0.0f, std::memory_order_relaxed);
            rmsLevel.store(0.0f, std::memory_order_relaxed);
            peakLevel.store(0.0f, std::memory_order_relaxed);
        }
    }

    // Tap post-fader / post-pan signal into Aux Send A (Reverb) & Send B (Delay) buses with 12 ms smoothing
    if (auxSendABuffer != nullptr || auxSendBBuffer != nullptr)
        addSmoothedAuxSendsFromBuffer(tempBuffer, numSamples, auxSendABuffer, auxSendBBuffer);
    
    // Mix into output
    for (int ch = 0; ch < outputBuffer.getNumChannels(); ++ch)
    {
        outputBuffer.addFrom(ch, startSample, tempBuffer, ch, 0, numSamples);
    }

    // Kill sustaining voices & zero meters ONLY after the 12 ms mute/solo gate reaches exact 0.0f
    if (effectivelySilenced && !mixGateGain.isSmoothing() && mixGateGain.getCurrentValue() <= 1.0e-6f)
        discardPendingMidiAndSilence();
}

void AudioEngine::Track::noteOn(int note, float velocity, int sampleOffset)
{
    const juce::ScopedLock sl(trackLock);
    const int clampedOffset = juce::jmax(0, sampleOffset);
    
    switch (activeInstrumentType)
    {
        case InstrumentType::SF2:
            if (sf2Instrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty() || hasPendingExpressiveEvents())
                    midiBuffer.addEvent(juce::MidiMessage::noteOn(1, note, velocity), clampedOffset);
                else
                    sf2Instrument->noteOn(note, velocity);
            }
            break;
            
        case InstrumentType::SFZ:
            if (sfzInstrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty())
                    midiBuffer.addEvent(juce::MidiMessage::noteOn(1, note, velocity), clampedOffset);
                else
                    sfzInstrument->noteOn(note, velocity);
            }
            break;
            
        case InstrumentType::MpcSampleTrack:
            // Dedicated MPC Sample Track: MpcPadSampler owns all voices; ignore Track synth notes
            break;

        default:
            midiBuffer.addEvent(juce::MidiMessage::noteOn(1, note, velocity), clampedOffset);
            break;
    }
}

void AudioEngine::Track::noteOff(int note, int sampleOffset)
{
    const juce::ScopedLock sl(trackLock);
    const int clampedOffset = juce::jmax(0, sampleOffset);
    
    switch (activeInstrumentType)
    {
        case InstrumentType::SF2:
            if (sf2Instrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty() || hasPendingExpressiveEvents())
                    midiBuffer.addEvent(juce::MidiMessage::noteOff(1, note), clampedOffset);
                else
                    sf2Instrument->noteOff(note);
            }
            break;
            
        case InstrumentType::SFZ:
            if (sfzInstrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty())
                    midiBuffer.addEvent(juce::MidiMessage::noteOff(1, note), clampedOffset);
                else
                    sfzInstrument->noteOff(note);
            }
            break;
            
        case InstrumentType::MpcSampleTrack:
            break;

        default:
            midiBuffer.addEvent(juce::MidiMessage::noteOff(1, note), clampedOffset);
            break;
    }
}

void AudioEngine::Track::chokeNote(int note, int sampleOffset)
{
    const juce::ScopedLock sl(trackLock);
    const int clampedOffset = juce::jmax(0, sampleOffset);

    switch (activeInstrumentType)
    {
        case InstrumentType::SF2:
            if (sf2Instrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty() || hasPendingExpressiveEvents())
                    midiBuffer.addEvent(juce::MidiMessage::noteOff(2, note), clampedOffset);
                else
                    sf2Instrument->chokeNote(note);
            }
            break;

        case InstrumentType::SFZ:
            if (sfzInstrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty())
                    midiBuffer.addEvent(juce::MidiMessage::noteOff(1, note), clampedOffset);
                else
                    sfzInstrument->noteOff(note);
            }
            break;

        case InstrumentType::ApolloAnalog:
            if (analogSynth)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty() || hasPendingExpressiveEvents())
                    midiBuffer.addEvent(juce::MidiMessage::noteOff(2, note), clampedOffset);
                else
                    analogSynth->chokeNote(note);
            }
            break;

        case InstrumentType::HybridInstrument:
            if (hybridInstrument)
            {
                if (clampedOffset > 0 || !midiBuffer.isEmpty() || hasPendingExpressiveEvents())
                    midiBuffer.addEvent(juce::MidiMessage::noteOff(1, note), clampedOffset);
                else
                    hybridInstrument->noteOff(note);
            }
            break;

        case InstrumentType::MpcSampleTrack:
            break;

        default:
            midiBuffer.addEvent(juce::MidiMessage::noteOff(1, note), clampedOffset);
            break;
    }
}

void AudioEngine::Track::handleProgramChange(int programNumber, int bankNumber)
{
    const juce::ScopedLock sl(trackLock);

    if (activeInstrumentType != InstrumentType::SF2 || sf2Instrument == nullptr || !sf2Instrument->isLoaded())
        return;

    // MIDI channel 10 (0-based track index 9) uses GM Drum Bank 128 by default.
    const int effectiveBank = (id == 9 && bankNumber == 0) ? 128 : bankNumber;
    const int safeProg = usingStandardGmSf2
        ? AudioEngine::remapNonGmEthiopianProgram(programNumber, effectiveBank)
        : programNumber;
    int presetIndex = sf2Instrument->findPreset(effectiveBank, safeProg);
    if (presetIndex < 0 && effectiveBank == 128)
        presetIndex = sf2Instrument->findPreset(128, 0);
    if (presetIndex < 0 && effectiveBank != 0)
        presetIndex = sf2Instrument->findPreset(0, safeProg);

    if (presetIndex < 0)
    {
        DBG("Track " << id << ": SF2 preset not found for bank " << effectiveBank
            << " program " << safeProg << " - keeping current preset");
        return;
    }

    if (presetIndex == sf2Instrument->getActivePreset())
        return;

    // Silence active voices on preset change without firing CC121 Reset All Controllers
    // so per-track Stage Pan (CC10), Volume/Expression (CC7/CC11), Sustain (CC64),
    // and Brightness (CC74) survive intact.
    sf2Instrument->silenceActiveVoicesPreservingControllers();
    sf2Instrument->setActivePreset(presetIndex);

    auto presetInfo = sf2Instrument->getPresetInfo(presetIndex);
    if (presetInfo.name.isNotEmpty())
        currentInstrumentName = presetInfo.name;

    DBG("Track " << id << ": Program change switched SF2 preset to index " << presetIndex
        << " (bank=" << effectiveBank << ", program=" << safeProg << ")");
}

void AudioEngine::Track::setVolume(float newVolume) { volume = juce::jlimit(0.0f, AudioEngine::kMaxLinearGain, newVolume); }
void AudioEngine::Track::setPan(float newPan) { pan = juce::jlimit(-1.0f, 1.0f, newPan); }
void AudioEngine::Track::setMute(bool shouldMute) { muted = shouldMute; }
void AudioEngine::Track::setSolo(bool shouldSolo) { soloed = shouldSolo; }

bool AudioEngine::Track::loadInstrument(const InstrumentDefinition& definition,
                                        juce::AudioFormatManager& fmtManager,
                                        const juce::String& explicitInstrumentId)
{
    auto candidate = std::make_unique<SamplerInstrument>();
    if (!candidate->loadFromDefinition(definition, fmtManager)
        || !candidate->isLoaded()
        || candidate->getNumLoadedSounds() <= 0)
    {
        DBG("Track " << id << ": Failed to load instrument definition " << definition.id);
        return false;
    }

    const juce::ScopedLock sl(trackLock);
    if (currentSampleRate > 0.0)
        candidate->prepareToPlay(currentSampleRate, currentBufferSize);

    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
    {
        analogSynth->allSoundOff();
        analogSynth->reset();
    }
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    sampler = std::move(candidate);
    currentInstrumentId = explicitInstrumentId.isNotEmpty() ? explicitInstrumentId : definition.id;
    currentInstrumentName = definition.name.isNotEmpty() ? definition.name : currentInstrumentId;
    useSimpleSynth = false;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    activeInstrumentType = InstrumentType::ExpansionSampler;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    updateInferredBusGroup();

    DBG("Track " << id << ": Loaded " << currentInstrumentName << " (" << currentInstrumentId << ")");
    return true;
}

bool AudioEngine::Track::loadInstrumentById(const juce::String& instrumentId, 
                                            const ExpansionInstrumentLoader& loader,
                                            juce::AudioFormatManager& fmtManager)
{
    InstrumentDefinition definition;
    if (!loader.getInstrumentCopy(instrumentId, definition))
    {
        DBG("Track " << id << ": Instrument not found: " << instrumentId);
        return false;
    }

    return loadInstrument(definition, fmtManager, instrumentId);
}

bool AudioEngine::Track::loadSF2(const juce::File& sf2File, int preset, const juce::String& explicitInstrumentId)
{
    if (!sf2File.existsAsFile())
    {
        DBG("Track " << id << ": SF2 file does not exist: " << sf2File.getFullPathName());
        return false;
    }

    double sr = 44100.0;
    int bs = 512;
    {
        const juce::ScopedLock sl(trackLock);
        sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
        bs = currentBufferSize > 0 ? currentBufferSize : 512;
    }

    auto candidate = std::make_unique<SF2Instrument>();
    candidate->prepareToPlay(sr, bs);

    if (!candidate->load(sf2File) || !candidate->isLoaded() || candidate->getNumPresets() <= 0)
    {
        DBG("Track " << id << ": Failed to load SF2 " << sf2File.getFileName());
        return false;
    }

    const juce::ScopedLock sl(trackLock);
    if (currentSampleRate > 0.0)
        candidate->prepareToPlay(currentSampleRate, currentBufferSize);

    candidate->handleMidiControlChange(121, 0);

    const int effectivePreset = (preset >= 0 && preset < candidate->getNumPresets()) ? preset : 0;
    candidate->setActivePreset(effectivePreset);

    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
    {
        analogSynth->allSoundOff();
        analogSynth->reset();
    }
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    sf2Instrument = std::move(candidate);

    currentInstrumentId = explicitInstrumentId.isNotEmpty()
        ? explicitInstrumentId
        : ("sf2:" + sf2File.getFullPathName());
    currentInstrumentName = sf2File.getFileNameWithoutExtension();

    if (effectivePreset >= 0 && sf2Instrument->getNumPresets() > effectivePreset)
    {
        auto presetInfo = sf2Instrument->getPresetInfo(effectivePreset);
        if (presetInfo.name.isNotEmpty())
            currentInstrumentName = presetInfo.name;
    }

    activeInstrumentType = InstrumentType::SF2;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    useSimpleSynth = false;
    updateInferredBusGroup();
    usingSingleSample = false;
    usingStandardGmSf2 = sf2File.getFileName().toLowerCase().contains("fluidr3_gm");

    DBG("Track " << id << ": Loaded SF2 " << sf2File.getFileName() << " preset " << effectivePreset);
    return true;
}

bool AudioEngine::Track::loadSharedSF2(const SF2Instrument& masterSf2, int bank, int program)
{
    if (!masterSf2.isLoaded() || masterSf2.getNumPresets() <= 0)
        return false;

    const juce::ScopedLock sl(trackLock);

    // Reuse existing shared SoundFont clone if already attached to the same SF2 file,
    // otherwise stage a fresh clone before clearing prior active instrument state.
    const bool reuseExisting = (sf2Instrument != nullptr
                                && sf2Instrument->isLoaded()
                                && sf2Instrument->getFilePath() == masterSf2.getFilePath());

    std::unique_ptr<SF2Instrument> stagedSf2;
    if (!reuseExisting)
    {
        stagedSf2 = std::make_unique<SF2Instrument>();
        if (!stagedSf2->loadFromShared(masterSf2) || !stagedSf2->isLoaded())
            return false;

        if (currentSampleRate > 0.0)
            stagedSf2->prepareToPlay(currentSampleRate, currentBufferSize);
    }

    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
    {
        sampler->allNotesOff(0, false);
        sampler->clear();
    }
    if (sfzInstrument)
    {
        sfzInstrument->allNotesOff();
        sfzInstrument.reset();
    }
    // Disarm lock-free Apollo Analog fast-path BEFORE silencing/resetting;
    // keep analogSynth alive until ~Track() per AudioEngine.h invariant.
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    if (analogSynth)
    {
        analogSynth->allSoundOff();
        analogSynth->reset();
    }
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    if (reuseExisting)
        sf2Instrument->allNotesOff();
    else
        sf2Instrument = std::move(stagedSf2);

    sf2Instrument->handleMidiControlChange(121, 0);

    const int effectiveBank = (id == 9 && bank == 0) ? 128 : bank;
    const int rawProg = juce::jlimit(0, 127, program >= 0 ? program : 0);
    const int safeProg = AudioEngine::remapNonGmEthiopianProgram(rawProg, effectiveBank);
    int presetIndex = sf2Instrument->findPreset(effectiveBank, safeProg);
    if (presetIndex < 0 && effectiveBank == 128)
        presetIndex = sf2Instrument->findPreset(128, 0);
    if (presetIndex < 0)
        presetIndex = sf2Instrument->findPreset(0, safeProg);
    if (presetIndex < 0)
        presetIndex = 0;

    sf2Instrument->setActivePreset(presetIndex);

    currentInstrumentId = (effectiveBank == 128)
        ? "midi:drums"
        : ("gm_program:" + juce::String(safeProg));
    auto presetInfo = sf2Instrument->getPresetInfo(presetIndex);
    currentInstrumentName = presetInfo.name.isNotEmpty() ? presetInfo.name : juce::String("GM Program " + juce::String(safeProg));

    activeInstrumentType = InstrumentType::SF2;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    useSimpleSynth = false;
    usingSingleSample = false;
    usingStandardGmSf2 = true;
    updateInferredBusGroup();
    return true;
}

bool AudioEngine::Track::loadSFZ(const juce::File& sfzFile, const juce::String& explicitInstrumentId)
{
    if (!sfzFile.existsAsFile())
    {
        DBG("Track " << id << ": SFZ file does not exist: " << sfzFile.getFullPathName());
        return false;
    }

    auto candidate = std::make_unique<SFZInstrument>();
    if (!candidate->loadFromFile(sfzFile) || !candidate->isLoaded() || candidate->getNumRegions() <= 0)
    {
        DBG("Track " << id << ": Failed to load SFZ " << sfzFile.getFileName()
            << ": " << candidate->getLastError());
        return false;
    }

    const juce::ScopedLock sl(trackLock);
    if (currentSampleRate > 0.0)
        candidate->setSampleRate(currentSampleRate);

    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
    {
        analogSynth->allSoundOff();
        analogSynth->reset();
    }
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    sfzInstrument = std::move(candidate);
    currentInstrumentId = explicitInstrumentId.isNotEmpty()
        ? explicitInstrumentId
        : ("sfz:" + sfzFile.getFullPathName());
    currentInstrumentName = sfzFile.getFileNameWithoutExtension();
    activeInstrumentType = InstrumentType::SFZ;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    useSimpleSynth = false;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    updateInferredBusGroup();

    DBG("Track " << id << ": Loaded SFZ " << sfzFile.getFileName()
        << " with " << sfzInstrument->getNumRegions() << " regions");
    return true;
}

bool AudioEngine::Track::loadApolloAnalogPreset(const juce::String& presetId,
                                                bool preserveCachedMacros,
                                                bool preserveCachedDeepParams)
{
    if (!ApolloAnalogSynth::isApolloStudioSynthId(presetId))
        return false;

    const juce::ScopedLock sl(trackLock);

    const bool isSamePreset = (activeInstrumentType == InstrumentType::ApolloAnalog
                               && currentInstrumentId.equalsIgnoreCase(presetId.trim()));
    const bool shouldReapplyMacros = hasCachedSynthMacros.load(std::memory_order_relaxed)
                                     && (preserveCachedMacros || isSamePreset);
    const bool shouldPreserveDeep = preserveCachedDeepParams || isSamePreset;
    const bool shouldReapplyCachedDeep = hasCachedDeepParams.load(std::memory_order_acquire)
                                         && shouldPreserveDeep;

    if (!analogSynth)
    {
        analogSynth = std::make_unique<ApolloAnalogSynth>();
        fastAnalogSynth.store(analogSynth.get(), std::memory_order_release);
    }

    auto* candidate = analogSynth.get();
    const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
    const int bs = currentBufferSize > 0 ? currentBufferSize : 512;
    candidate->prepare(sr, bs);

    if (!candidate->loadPresetById(presetId, false, shouldPreserveDeep && !shouldReapplyCachedDeep))
    {
        DBG("Track " << id << ": Unknown Apollo Studio/Analog preset " << presetId);
        return false;
    }

    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    candidate->reset();
    const auto info = candidate->getCurrentPresetInfo();

    if (shouldReapplyMacros)
    {
        SynthMacroParams restored;
        restored.tone      = cachedSynthMacros[0].load(std::memory_order_relaxed);
        restored.resonance = cachedSynthMacros[1].load(std::memory_order_relaxed);
        restored.drive     = cachedSynthMacros[2].load(std::memory_order_relaxed);
        restored.attack    = cachedSynthMacros[3].load(std::memory_order_relaxed);
        restored.release   = cachedSynthMacros[4].load(std::memory_order_relaxed);
        restored.glide     = cachedSynthMacros[5].load(std::memory_order_relaxed);
        restored.breath    = cachedSynthMacros[6].load(std::memory_order_relaxed);
        restored.space     = cachedSynthMacros[7].load(std::memory_order_relaxed);
        candidate->setSynthMacros(restored);
    }
    else
    {
        const auto defaults = ApolloAnalogSynth::getPresetDefaultMacros(info.id);
        cachedSynthMacros[0].store(defaults.tone, std::memory_order_relaxed);
        cachedSynthMacros[1].store(defaults.resonance, std::memory_order_relaxed);
        cachedSynthMacros[2].store(defaults.drive, std::memory_order_relaxed);
        cachedSynthMacros[3].store(defaults.attack, std::memory_order_relaxed);
        cachedSynthMacros[4].store(defaults.release, std::memory_order_relaxed);
        cachedSynthMacros[5].store(defaults.glide, std::memory_order_relaxed);
        cachedSynthMacros[6].store(defaults.breath, std::memory_order_relaxed);
        cachedSynthMacros[7].store(defaults.space, std::memory_order_relaxed);
        hasCachedSynthMacros.store(false, std::memory_order_relaxed);
    }

    if (shouldReapplyCachedDeep)
    {
        juce::String stagedJson;
        {
            const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
            stagedJson = cachedDeepParamsJson;
        }
        candidate->applyDeepParamsFromJson(stagedJson);
    }
    else if (!shouldPreserveDeep)
    {
        candidate->clearDeepParamOverrides();
        candidate->clearDrumCategoryOverrides();
        {
            const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
            cachedDeepParamsJson.clear();
        }
        hasCachedDeepParams.store(false, std::memory_order_release);
    }

    currentInstrumentId = info.id;
    currentInstrumentName = info.displayName;
    activeInstrumentType = InstrumentType::ApolloAnalog;
    fastHybridActive.store(false, std::memory_order_release);
    if (hybridInstrument)
        hybridInstrument->reset();
    fastApolloAnalogActive.store(true, std::memory_order_release);
    useSimpleSynth = false;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    updateInferredBusGroup();

    DBG("Track " << id << ": Loaded Apollo Studio/Analog preset " << info.id << " (" << info.displayName << ")");
    return true;
}

bool AudioEngine::Track::loadHybridInstrument(const HybridInstrumentPatch& patch,
                                              const SF2Instrument* sharedMasterSf2)
{
    const juce::ScopedLock sl(trackLock);

    if (!hybridInstrument)
    {
        hybridInstrument = std::make_unique<HybridInstrument>();
        fastHybridInstrument.store(hybridInstrument.get(), std::memory_order_release);
    }

    const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
    const int bs = currentBufferSize > 0 ? currentBufferSize : 512;
    hybridInstrument->prepare(sr, bs);

    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
        analogSynth->allSoundOff();
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    if (!hybridInstrument->loadPatch(patch, sharedMasterSf2))
        return false;

    currentInstrumentId = hybridInstrument->getCurrentPatchId();
    currentInstrumentName = hybridInstrument->getCurrentPatchName();
    activeInstrumentType = InstrumentType::HybridInstrument;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(true, std::memory_order_release);
    useSimpleSynth = false;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    updateInferredBusGroup();

    DBG("Track " << id << ": Loaded Hybrid Instrument " << currentInstrumentId << " (" << currentInstrumentName << ")");
    return true;
}

bool AudioEngine::Track::updateHybridInstrument(const HybridInstrumentPatch& patch,
                                                const SF2Instrument* sharedMasterSf2)
{
    const juce::ScopedLock sl(trackLock);
    if (activeInstrumentType != InstrumentType::HybridInstrument || !hybridInstrument)
        return loadHybridInstrument(patch, sharedMasterSf2);

    if (!hybridInstrument->updatePatch(patch, sharedMasterSf2))
        return false;

    currentInstrumentId = hybridInstrument->getCurrentPatchId();
    currentInstrumentName = hybridInstrument->getCurrentPatchName();
    return true;
}

std::optional<HybridInstrumentPatch> AudioEngine::Track::getHybridInstrumentPatch() const
{
    const juce::ScopedLock sl(trackLock);
    if (activeInstrumentType != InstrumentType::HybridInstrument || !hybridInstrument)
        return std::nullopt;
    return hybridInstrument->getCurrentPatch();
}

bool AudioEngine::Track::setSynthMacro(int macroIndex, float value01)
{
    if (macroIndex < 0 || macroIndex >= ApolloAnalogSynth::kNumMacros)
        return false;

    const float clamped = std::isfinite(value01) ? juce::jlimit(0.0f, 1.0f, value01) : 0.5f;
    cachedSynthMacros[static_cast<size_t>(macroIndex)].store(clamped, std::memory_order_relaxed);
    hasCachedSynthMacros.store(true, std::memory_order_relaxed);

    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        return synth->setSynthMacro(static_cast<SynthMacroId>(macroIndex), clamped);
    return true;
}

bool AudioEngine::Track::setSynthMacro(const juce::String& name, float value01)
{
    const auto key = name.trim().toLowerCase();
    int idx = -1;
    if (key == "tone")           idx = 0;
    else if (key == "resonance") idx = 1;
    else if (key == "drive")     idx = 2;
    else if (key == "attack")    idx = 3;
    else if (key == "release")   idx = 4;
    else if (key == "glide")     idx = 5;
    else if (key == "breath")    idx = 6;
    else if (key == "space")     idx = 7;

    if (idx < 0)
        return false;
    return setSynthMacro(idx, value01);
}

float AudioEngine::Track::getSynthMacro(int macroIndex) const
{
    if (macroIndex < 0 || macroIndex >= ApolloAnalogSynth::kNumMacros)
        return 0.5f;
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        return synth->getSynthMacro(static_cast<SynthMacroId>(macroIndex));
    return cachedSynthMacros[static_cast<size_t>(macroIndex)].load(std::memory_order_relaxed);
}

float AudioEngine::Track::getSynthMacro(const juce::String& name) const
{
    const auto key = name.trim().toLowerCase();
    if (key == "tone")      return getSynthMacro(0);
    if (key == "resonance") return getSynthMacro(1);
    if (key == "drive")     return getSynthMacro(2);
    if (key == "attack")    return getSynthMacro(3);
    if (key == "release")   return getSynthMacro(4);
    if (key == "glide")     return getSynthMacro(5);
    if (key == "breath")    return getSynthMacro(6);
    if (key == "space")     return getSynthMacro(7);
    return 0.5f;
}

SynthMacroParams AudioEngine::Track::getSynthMacros() const
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        return synth->getSynthMacros();

    SynthMacroParams params;
    params.tone      = cachedSynthMacros[0].load(std::memory_order_relaxed);
    params.resonance = cachedSynthMacros[1].load(std::memory_order_relaxed);
    params.drive     = cachedSynthMacros[2].load(std::memory_order_relaxed);
    params.attack    = cachedSynthMacros[3].load(std::memory_order_relaxed);
    params.release   = cachedSynthMacros[4].load(std::memory_order_relaxed);
    params.glide     = cachedSynthMacros[5].load(std::memory_order_relaxed);
    params.breath    = cachedSynthMacros[6].load(std::memory_order_relaxed);
    params.space     = cachedSynthMacros[7].load(std::memory_order_relaxed);
    return params;
}

void AudioEngine::Track::setSynthMacros(const SynthMacroParams& params)
{
    const float vals[ApolloAnalogSynth::kNumMacros] = {
        params.tone, params.resonance, params.drive, params.attack,
        params.release, params.glide, params.breath, params.space
    };
    SynthMacroParams clean;
    float* dst[ApolloAnalogSynth::kNumMacros] = {
        &clean.tone, &clean.resonance, &clean.drive, &clean.attack,
        &clean.release, &clean.glide, &clean.breath, &clean.space
    };
    for (int i = 0; i < ApolloAnalogSynth::kNumMacros; ++i)
    {
        const float clamped = std::isfinite(vals[i]) ? juce::jlimit(0.0f, 1.0f, vals[i]) : 0.5f;
        *dst[i] = clamped;
        cachedSynthMacros[static_cast<size_t>(i)].store(clamped, std::memory_order_relaxed);
    }
    hasCachedSynthMacros.store(true, std::memory_order_relaxed);

    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        synth->setSynthMacros(clean);
}

void AudioEngine::Track::resetSynthMacrosToPreset()
{
    SynthMacroParams defaults {};
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
    {
        synth->resetSynthMacrosToPreset();
        defaults = synth->getSynthMacros();
    }
    else
    {
        const juce::ScopedLock sl(trackLock);
        defaults = ApolloAnalogSynth::getPresetDefaultMacros(currentInstrumentId);
    }

    cachedSynthMacros[0].store(defaults.tone, std::memory_order_relaxed);
    cachedSynthMacros[1].store(defaults.resonance, std::memory_order_relaxed);
    cachedSynthMacros[2].store(defaults.drive, std::memory_order_relaxed);
    cachedSynthMacros[3].store(defaults.attack, std::memory_order_relaxed);
    cachedSynthMacros[4].store(defaults.release, std::memory_order_relaxed);
    cachedSynthMacros[5].store(defaults.glide, std::memory_order_relaxed);
    cachedSynthMacros[6].store(defaults.breath, std::memory_order_relaxed);
    cachedSynthMacros[7].store(defaults.space, std::memory_order_relaxed);
    hasCachedSynthMacros.store(false, std::memory_order_relaxed);
}

void AudioEngine::Track::setSynthDeepParam(SynthDeepParamId paramId, float value)
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
    {
        synth->setDeepParam(paramId, value);
        return;
    }

    const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
    juce::var rootVar = cachedDeepParamsJson.isNotEmpty()
        ? juce::JSON::parse(cachedDeepParamsJson) : juce::var();
    auto* rootObj = rootVar.getDynamicObject();
    if (rootObj == nullptr)
    {
        rootObj = new juce::DynamicObject();
        rootVar = juce::var(rootObj);
    }
    auto* paramsObj = rootObj->getProperty("params").getDynamicObject();
    if (paramsObj == nullptr)
    {
        paramsObj = new juce::DynamicObject();
        rootObj->setProperty("params", juce::var(paramsObj));
    }
    const char* key = ApolloAnalogSynth::getDeepParamKey(paramId);
    if (key != nullptr && key[0] != '\0')
    {
        paramsObj->setProperty(key, static_cast<double>(value));
        cachedDeepParamsJson = juce::JSON::toString(rootVar, true);
        hasCachedDeepParams.store(true, std::memory_order_release);
    }
}

float AudioEngine::Track::getSynthDeepParam(SynthDeepParamId paramId) const
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        return synth->getDeepParam(paramId);
    return 0.0f;
}

void AudioEngine::Track::clearSynthDeepParams()
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
    {
        synth->clearDeepParamOverrides();
        synth->clearDrumCategoryOverrides();
    }
    {
        const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
        cachedDeepParamsJson.clear();
    }
    hasCachedDeepParams.store(false, std::memory_order_release);
}

void AudioEngine::Track::setDrumCategoryOverride(DrumSynthCategory cat, const DrumCategoryOverride& ov)
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
    {
        synth->setDrumCategoryOverride(cat, ov);
        return;
    }

    const char* catKey = ApolloAnalogSynth::getDrumCategoryKey(cat);
    if (catKey == nullptr || catKey[0] == '\0')
        return;

    const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
    juce::var rootVar = cachedDeepParamsJson.isNotEmpty()
        ? juce::JSON::parse(cachedDeepParamsJson) : juce::var();
    auto* rootObj = rootVar.getDynamicObject();
    if (rootObj == nullptr)
    {
        rootObj = new juce::DynamicObject();
        rootVar = juce::var(rootObj);
    }
    auto* drumsObj = rootObj->getProperty("drums").getDynamicObject();
    if (drumsObj == nullptr)
    {
        drumsObj = new juce::DynamicObject();
        rootObj->setProperty("drums", juce::var(drumsObj));
    }
    if (ov.isIdentityDefault())
    {
        drumsObj->removeProperty(catKey);
    }
    else
    {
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
        drumsObj->setProperty(catKey, juce::var(catObj));
    }
    cachedDeepParamsJson = juce::JSON::toString(rootVar, true);
    hasCachedDeepParams.store(cachedDeepParamsJson.isNotEmpty(), std::memory_order_release);
}

DrumCategoryOverride AudioEngine::Track::getDrumCategoryOverride(DrumSynthCategory cat) const
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        return synth->getDrumCategoryOverride(cat);
    return {};
}

juce::String AudioEngine::Track::exportSynthDeepParamsJson() const
{
    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        return synth->exportDeepParamsToJson();

    const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
    return cachedDeepParamsJson;
}

void AudioEngine::Track::applySynthDeepParamsJson(const juce::String& jsonStr)
{
    const auto trimmed = jsonStr.trim();
    {
        const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
        cachedDeepParamsJson = trimmed;
    }
    hasCachedDeepParams.store(trimmed.isNotEmpty(), std::memory_order_release);

    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
        synth->applyDeepParamsFromJson(trimmed);
}

bool AudioEngine::Track::copySynthScopeSamples(float* dest, int numSamples) const noexcept
{
    if (dest == nullptr || numSamples <= 0)
        return false;

    if (auto* hybrid = fastHybridInstrument.load(std::memory_order_acquire))
    {
        if (fastHybridActive.load(std::memory_order_acquire))
        {
            return hybrid->copyScopeSamples(dest, numSamples);
        }
    }

    if (auto* synth = fastAnalogSynth.load(std::memory_order_acquire))
    {
        if (fastApolloAnalogActive.load(std::memory_order_acquire))
        {
            synth->copyScopeSamples(dest, numSamples);
            return true;
        }
    }

    std::fill_n(dest, numSamples, 0.0f);
    return false;
}

bool AudioEngine::Track::loadHostedInstrument(std::unique_ptr<IHostedInstrument> plugin,
                                              const juce::String& pluginId,
                                              const juce::String& base64State)
{
    if (!plugin)
        return false;

    const juce::ScopedLock sl(trackLock);

    midiBuffer.clear();
    hostedMidiScratch.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
        analogSynth->allSoundOff();
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
    const int bs = currentBufferSize > 0 ? currentBufferSize : 512;
    plugin->prepare(sr, bs);
    if (base64State.isNotEmpty())
        plugin->loadStateBase64(base64State);

    hostedPlugin = std::move(plugin);
    currentInstrumentId = pluginId.isNotEmpty() ? pluginId : hostedPlugin->getPluginId();
    currentInstrumentName = hostedPlugin->getPluginName().isNotEmpty()
        ? hostedPlugin->getPluginName()
        : currentInstrumentId;
    activeInstrumentType = InstrumentType::HostedPlugin;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    useSimpleSynth = false;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    updateInferredBusGroup();

    DBG("Track " << id << ": Loaded hosted plugin " << currentInstrumentId << " (" << currentInstrumentName << ")");
    return true;
}

juce::String AudioEngine::Track::saveHostedPluginStateBase64() const
{
    const juce::ScopedLock sl(trackLock);
    if (hostedPlugin != nullptr)
        return hostedPlugin->saveStateBase64();
    return {};
}

bool AudioEngine::Track::loadHostedPluginStateBase64(const juce::String& base64State)
{
    const juce::ScopedLock sl(trackLock);
    if (hostedPlugin != nullptr && base64State.isNotEmpty())
        return hostedPlugin->loadStateBase64(base64State);
    return false;
}

void AudioEngine::Track::unloadHostedInstrument()
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    hostedMidiScratch.clear();
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }
    if (activeInstrumentType == InstrumentType::HostedPlugin)
    {
        useSimpleSynth = true;
        usingSingleSample = false;
        usingStandardGmSf2 = false;
        activeInstrumentType = InstrumentType::SimpleSynth;
        currentInstrumentId = "default_sine";
        currentInstrumentName = "Default (Sine)";
        updateInferredBusGroup();
    }
}

void AudioEngine::Track::setHostedPluginNonRealtime(bool isNonRealtime)
{
    const juce::ScopedLock sl(trackLock);
    if (hostedPlugin != nullptr)
        hostedPlugin->setNonRealtime(isNonRealtime);
}

void AudioEngine::Track::resetToDefaultSynth()
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    hostedMidiScratch.clear();
    clearExpressiveQueueAndResetState();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
    {
        sampler->allNotesOff(0, false);
        sampler->clear();
    }
    if (sf2Instrument)
    {
        sf2Instrument->allNotesOff();
        sf2Instrument->handleMidiControlChange(121, 0);
    }
    if (sfzInstrument)
    {
        sfzInstrument->allNotesOff();
        sfzInstrument.reset();
    }
    if (analogSynth)
    {
        analogSynth->allNotesOff();
        analogSynth->allSoundOff();
        analogSynth->clearDeepParamOverrides();
        analogSynth->clearDrumCategoryOverrides();
        analogSynth->reset();
    }
    if (hybridInstrument)
        hybridInstrument->reset();
    for (auto& m : cachedSynthMacros)
        m.store(0.5f, std::memory_order_relaxed);
    hasCachedSynthMacros.store(false, std::memory_order_relaxed);
    {
        const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
        cachedDeepParamsJson.clear();
    }
    hasCachedDeepParams.store(false, std::memory_order_release);
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin->reset();
        hostedPlugin.reset();
    }

    simpleSynth.clearSounds();
    simpleSynth.clearVoices();
    for (int i = 0; i < 8; ++i)
        simpleSynth.addVoice(new DefaultSynthVoice(defaultSynth));
    simpleSynth.addSound(new DefaultSynthSound());
    if (currentSampleRate > 0.0)
        simpleSynth.setCurrentPlaybackSampleRate(currentSampleRate);

    useSimpleSynth = true;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    activeInstrumentType = InstrumentType::SimpleSynth;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    currentInstrumentId = "default_sine";
    currentInstrumentName = "Default (Sine)";
    updateInferredBusGroup();
}

void AudioEngine::Track::resetToCleanState()
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    hostedMidiScratch.clear();
    clearExpressiveQueueAndResetState();

    simpleSynth.allNotesOff(0, false);
    if (sampler)
    {
        sampler->allNotesOff(0, false);
        sampler->clear();
    }

    if (sf2Instrument)
    {
        sf2Instrument->allNotesOff();
        sf2Instrument->handleMidiControlChange(121, 0);
    }
    if (sfzInstrument)
    {
        sfzInstrument->allNotesOff();
        sfzInstrument.reset();
    }
    if (analogSynth)
    {
        analogSynth->allNotesOff();
        analogSynth->allSoundOff();
        analogSynth->clearDeepParamOverrides();
        analogSynth->clearDrumCategoryOverrides();
        analogSynth->reset();
    }
    if (hybridInstrument)
        hybridInstrument->reset();
    for (auto& m : cachedSynthMacros)
        m.store(0.5f, std::memory_order_relaxed);
    hasCachedSynthMacros.store(false, std::memory_order_relaxed);
    {
        const juce::SpinLock::ScopedLockType dsl(cachedDeepParamsLock);
        cachedDeepParamsJson.clear();
    }
    hasCachedDeepParams.store(false, std::memory_order_release);
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin->reset();
        hostedPlugin.reset();
    }

    defaultSynth.waveform.store(static_cast<int>(DefaultSynthWaveform::Sine));
    defaultSynth.attackSeconds.store(0.001f);
    defaultSynth.decaySeconds.store(0.0f);
    defaultSynth.sustainLevel.store(1.0f);
    defaultSynth.releaseSeconds.store(0.2f);
    defaultSynth.cutoffHz.store(16000.0f);
    defaultSynth.cutoffVelocityDeltaHz.store(0.0f);
    defaultSynth.lfoRateHz.store(5.0f);
    defaultSynth.lfoDepth.store(0.0f);

    simpleSynth.clearSounds();
    simpleSynth.clearVoices();
    for (int i = 0; i < 8; ++i)
        simpleSynth.addVoice(new DefaultSynthVoice(defaultSynth));
    simpleSynth.addSound(new DefaultSynthSound());
    if (currentSampleRate > 0.0)
        simpleSynth.setCurrentPlaybackSampleRate(currentSampleRate);

    useSimpleSynth = true;
    usingSingleSample = false;
    usingStandardGmSf2 = false;
    wasSilencedByMix = false;
    activeInstrumentType = InstrumentType::SimpleSynth;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    currentInstrumentId.clear();
    currentInstrumentName = "Default (Sine)";
    explicitBusGroup.store(-1, std::memory_order_relaxed);
    updateInferredBusGroup();

    volume.store(0.8f);
    pan.store(0.0f);
    muted.store(false);
    soloed.store(false);
    sendA.store(0.0f, std::memory_order_relaxed);
    sendB.store(0.0f, std::memory_order_relaxed);
    rmsLevel.store(0.0f);
    peakLevel.store(0.0f);
    rmsLevelL.store(0.0f, std::memory_order_relaxed);
    rmsLevelR.store(0.0f, std::memory_order_relaxed);
    peakLevelL.store(0.0f, std::memory_order_relaxed);
    peakLevelR.store(0.0f, std::memory_order_relaxed);
    snapSmoothersOnNextBlock();
}

void AudioEngine::Track::setMpcSampleTrack(bool enabled)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, false);
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
        analogSynth->allSoundOff();
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    if (enabled)
    {
        useSimpleSynth = false;
        usingSingleSample = false;
        usingStandardGmSf2 = false;
        activeInstrumentType = InstrumentType::MpcSampleTrack;
        fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
        currentInstrumentId = "mpc_pads";
        currentInstrumentName = "Sample Pad Track";
        updateInferredBusGroup();
    }
    else if (activeInstrumentType == InstrumentType::MpcSampleTrack)
    {
        useSimpleSynth = true;
        usingSingleSample = false;
        usingStandardGmSf2 = false;
        activeInstrumentType = InstrumentType::SimpleSynth;
        currentInstrumentId = "default_sine";
        currentInstrumentName = "Default (Sine)";
        updateInferredBusGroup();
    }
}

namespace
{
// Parse a trailing musical note name like "C1", "F#2", "Bb3", "A0" from a sample filename
// (using C3 = 60 convention common in MPC/DAW expansions). Returns 60 if none found.
int inferRootNoteFromSampleName(const juce::String& fileNameWithoutExt)
{
    auto tokens = juce::StringArray::fromTokens(fileNameWithoutExt, " _-.", "");
    for (int i = tokens.size() - 1; i >= 0; --i)
    {
        auto tok = tokens[i].trim();
        if (tok.length() < 2 || tok.length() > 4)
            continue;

        const juce::juce_wchar letter = juce::CharacterFunctions::toUpperCase(tok[0]);
        int semitone = -1;
        switch (letter)
        {
            case 'C': semitone = 0; break;
            case 'D': semitone = 2; break;
            case 'E': semitone = 4; break;
            case 'F': semitone = 5; break;
            case 'G': semitone = 7; break;
            case 'A': semitone = 9; break;
            case 'B': semitone = 11; break;
            default: break;
        }
        if (semitone < 0)
            continue;

        int pos = 1;
        if (pos < tok.length() && (tok[pos] == '#' || tok[pos] == 's' || tok[pos] == 'S'))
        {
            semitone += 1;
            ++pos;
        }
        else if (pos < tok.length() && (tok[pos] == 'b' || tok[pos] == 'B'))
        {
            semitone -= 1;
            ++pos;
        }

        auto octaveStr = tok.substring(pos);
        if (octaveStr.isEmpty())
            continue;

        bool validOctave = true;
        for (int c = 0; c < octaveStr.length(); ++c)
        {
            if (c == 0 && octaveStr[c] == '-' && octaveStr.length() > 1)
                continue;
            if (!juce::CharacterFunctions::isDigit(octaveStr[c]))
            {
                validOctave = false;
                break;
            }
        }
        if (!validOctave)
            continue;

        const int octave = octaveStr.getIntValue();
        if (octave < -2 || octave > 8)
            continue;

        // C3 = MIDI 60 (C0 = 24, C1 = 36, C2 = 48, C3 = 60, C4 = 72)
        const int midiNote = (octave + 2) * 12 + semitone;
        if (midiNote >= 12 && midiNote <= 108)
            return midiNote;
    }
    return 60;
}
} // namespace

bool AudioEngine::Track::loadSampleFile(const juce::File& file,
                                        juce::AudioFormatManager& fmtManager,
                                        const juce::String& explicitInstrumentId)
{
    if (!file.existsAsFile())
    {
        DBG("Track " << id << ": Sample file does not exist: " << file.getFullPathName());
        return false;
    }

    std::unique_ptr<juce::AudioFormatReader> reader(fmtManager.createReaderFor(file));
    if (!reader || reader->lengthInSamples <= 0)
    {
        DBG("Track " << id << ": Failed to load sample " << file.getFileName());
        return false;
    }

    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    clearExpressiveQueueAndResetState();
    if (sampler)
        sampler->allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    if (analogSynth)
        analogSynth->allSoundOff();
    if (hostedPlugin)
    {
        hostedPlugin->allNotesOff();
        hostedPlugin.reset();
    }

    simpleSynth.clearSounds();
    simpleSynth.clearVoices();

    // Map to all notes
    juce::BigInteger allNotes;
    allNotes.setRange(0, 128, true);

    const int rootNote = inferRootNoteFromSampleName(file.getFileNameWithoutExtension());
    // Create SamplerSound (anti-click 2ms attack, 120ms release, max length 10s)
    simpleSynth.addSound(new juce::SamplerSound("Sample", *reader, allNotes, rootNote, 0.002, 0.12, 10.0));

    // Add SamplerVoices
    for (int i = 0; i < 8; ++i)
        simpleSynth.addVoice(new juce::SamplerVoice());
    if (currentSampleRate > 0.0)
        simpleSynth.setCurrentPlaybackSampleRate(currentSampleRate);

    useSimpleSynth = true;
    usingSingleSample = true;
    usingStandardGmSf2 = false;
    activeInstrumentType = InstrumentType::SimpleSynth;
    fastApolloAnalogActive.store(false, std::memory_order_release);
    fastHybridActive.store(false, std::memory_order_release);
    currentInstrumentId = explicitInstrumentId.isNotEmpty()
        ? explicitInstrumentId
        : ("sample:" + file.getFullPathName());
    currentInstrumentName = file.getFileNameWithoutExtension();
    updateInferredBusGroup();

    DBG("Track " << id << ": Loaded sample " << file.getFileName() << " (rootNote=" << rootNote << ")");
    return true;
}

void AudioEngine::Track::loadSample(const juce::File& file, juce::AudioFormatManager& fmtManager)
{
    loadSampleFile(file, fmtManager);
}

//==============================================================================
// Lookahead Soft-Knee Brickwall Limiter & Live Mix Room Polish Helpers
//==============================================================================

AudioEngine::LookaheadBrickwallLimiter::LookaheadBrickwallLimiter()
{
    prepare(44100.0, 2048);
}

void AudioEngine::LookaheadBrickwallLimiter::prepare(double sampleRate, int maxBlockSize)
{
    const double sr = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    sampleRateHz = sr;
    lookaheadLen = juce::jlimit(2, kMaxLookahead - 1,
                                static_cast<int>(std::lround(kLookaheadSeconds * sr)));
    invLookaheadLen = 1.0 / static_cast<double>(lookaheadLen);
    releaseCoeff = std::exp(-1.0f / static_cast<float>(kReleaseSeconds * sr));

    const size_t targetCapacity = static_cast<size_t>(juce::jmax(2048, maxBlockSize));
    if (futureMinGainBuf.size() < targetCapacity)
        futureMinGainBuf.assign(targetCapacity, 1.0f);

    reset();
}

void AudioEngine::LookaheadBrickwallLimiter::reset() noexcept
{
    avgBuf.fill(1.0f);
    avgPos = 0;
    avgSum = static_cast<double>(lookaheadLen);
    envGain = 1.0f;
}

float AudioEngine::LookaheadBrickwallLimiter::computeSoftKneeTargetGain(float samplePeak) noexcept
{
    if (!std::isfinite(samplePeak))
        return 0.0f;

    // Soft knee begins -3.0 dB below the -1.0 dBFS ceiling (-4.0 dBFS ~= 0.63096 linear).
    constexpr float kKneeStartLinear = 0.63095734f;
    if (samplePeak <= kKneeStartLinear)
        return 1.0f;

    constexpr float kKneeStartDb = kCeilingDb - 0.5f * kKneeWidthDb; // -4.0 dBFS
    constexpr float kKneeEndDb   = kCeilingDb + 0.5f * kKneeWidthDb; // +2.0 dBFS

    const float xDb = 20.0f * std::log10(samplePeak);
    if (xDb >= kKneeEndDb)
        return juce::jlimit(0.0f, 1.0f, kCeilingLinear / samplePeak);

    const float delta = xDb - kKneeStartDb;
    const float gainReductionDb = -(delta * delta) / (2.0f * kKneeWidthDb);
    const float linearGain = std::pow(10.0f, gainReductionDb * 0.05f);
    return juce::jlimit(0.0f, 1.0f, linearGain);
}

float AudioEngine::LookaheadBrickwallLimiter::applyTruePeakSafetyGuard(float sample) noexcept
{
    if (!std::isfinite(sample))
        return 0.0f;

    constexpr float kGuardKnee = kCeilingLinear;                      // 0.891f
    constexpr float kGuardHeadroom = kHardCapLinear - kCeilingLinear; // 0.009f
    const float ax = std::abs(sample);
    if (ax <= kGuardKnee)
        return sample;

    const float shaped = kGuardKnee + kGuardHeadroom * std::tanh((ax - kGuardKnee) / kGuardHeadroom);
    return (sample >= 0.0f) ? shaped : -shaped;
}

void AudioEngine::LookaheadBrickwallLimiter::processBlock(juce::AudioBuffer<float>& buffer,
                                                          int startSample,
                                                          int numSamples) noexcept
{
    const int numCh = buffer.getNumChannels();
    if (numCh <= 0 || numSamples <= 0)
        return;

    const int maxChunk = static_cast<int>(futureMinGainBuf.size());
    if (maxChunk <= 0)
        return;

    float* baseL = buffer.getWritePointer(0, startSample);
    float* baseR = (numCh > 1) ? buffer.getWritePointer(1, startSample) : nullptr;

    int offset = 0;
    while (offset < numSamples)
    {
        const int chunkLen = juce::jmin(maxChunk, numSamples - offset);
        const int scanEnd = juce::jmin(numSamples, offset + chunkLen + lookaheadLen - 1);

        // Pass 1 (Backward O(N) monotonic deque): compute future minimum soft-knee target gain
        // over the 1.5 ms lookahead window [i, min(numSamples - 1, i + lookaheadLen - 1)] with ZERO audio delay.
        int dqHead = 0;
        int dqTail = 0;
        int dqCount = 0;

        for (int idx = scanEnd - 1; idx >= offset; --idx)
        {
            const float inL = std::isfinite(baseL[idx]) ? baseL[idx] : 0.0f;
            const float inR = (baseR != nullptr && std::isfinite(baseR[idx])) ? baseR[idx] : inL;
            const float samplePeak = juce::jmax(std::abs(inL), std::abs(inR));
            const float gRaw = computeSoftKneeTargetGain(samplePeak);

            while (dqCount > 0 && (dqIndex[(size_t)dqHead] - idx) >= lookaheadLen)
            {
                dqHead = (dqHead + 1) % kMaxLookahead;
                --dqCount;
            }

            while (dqCount > 0)
            {
                const int backIdx = (dqTail - 1 + kMaxLookahead) % kMaxLookahead;
                if (dqVal[(size_t)backIdx] >= gRaw)
                {
                    dqTail = backIdx;
                    --dqCount;
                }
                else
                {
                    break;
                }
            }

            dqVal[(size_t)dqTail] = gRaw;
            dqIndex[(size_t)dqTail] = idx;
            dqTail = (dqTail + 1) % kMaxLookahead;
            ++dqCount;

            if (idx < offset + chunkLen)
                futureMinGainBuf[(size_t)(idx - offset)] = (dqCount > 0) ? dqVal[(size_t)dqHead] : 1.0f;
        }

        // Pass 2 (Forward O(N)): smooth 1.5 ms attack ramp via moving average + 85 ms exponential release
        // + gentle tanh true-peak safety guard ensuring |out| <= 0.90f with zero hard-clip buzz.
        for (int i = 0; i < chunkLen; ++i)
        {
            const int idx = offset + i;
            const float gFutureMin = futureMinGainBuf[(size_t)i];

            if (gFutureMin < envGain)
                envGain = gFutureMin;
            else
                envGain = gFutureMin + releaseCoeff * (envGain - gFutureMin);

            avgSum -= static_cast<double>(avgBuf[(size_t)avgPos]);
            avgBuf[(size_t)avgPos] = envGain;
            avgSum += static_cast<double>(envGain);
            ++avgPos;
            if (avgPos >= lookaheadLen)
            {
                avgPos = 0;
                double exactSum = 0.0;
                for (int k = 0; k < lookaheadLen; ++k)
                    exactSum += static_cast<double>(avgBuf[(size_t)k]);
                avgSum = exactSum;
            }

            const float smoothGain = juce::jlimit(0.0f, 1.0f, static_cast<float>(avgSum * invLookaheadLen));

            const float inL = std::isfinite(baseL[idx]) ? baseL[idx] : 0.0f;
            baseL[idx] = applyTruePeakSafetyGuard(inL * smoothGain);
            if (baseR != nullptr)
            {
                const float inR = std::isfinite(baseR[idx]) ? baseR[idx] : 0.0f;
                baseR[idx] = applyTruePeakSafetyGuard(inR * smoothGain);
            }
        }

        offset += chunkLen;
    }
}

juce::Reverb::Parameters AudioEngine::getLiveMixRoomReverbParams() noexcept
{
    juce::Reverb::Parameters params;
    params.roomSize   = 0.32f;
    params.damping    = 0.65f;
    params.wetLevel   = 0.08f;
    params.dryLevel   = 0.96f;
    params.width      = 0.75f;
    params.freezeMode = 0.0f;
    return params;
}

bool AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(int midiProgram,
                                                         int midiChannel,
                                                         const juce::String& trackName,
                                                         const juce::String& genre,
                                                         const juce::String& candidatePresetId) noexcept
{
    try
    {
        const juce::String candLower = candidatePresetId.trim().toLowerCase();
        // Only guard auto-routed procedural presets (studio:* / analog:*). Allow explicit non-synth
        // targets (e.g. sampled expansions, SFZ, VST3) through if passed.
        if (candLower.isNotEmpty()
            && !candLower.startsWith("studio:")
            && !candLower.startsWith("analog:"))
        {
            return false;
        }

        const juce::String nameLower = trackName.trim().toLowerCase();
        const juce::String genreLower = genre.trim().toLowerCase();

        const bool isOrchestralGenre = genreLower.contains("cinematic")
            || genreLower.contains("classical")
            || genreLower.contains("orchestral")
            || genreLower.contains("film_score")
            || genreLower.contains("film score")
            || genreLower.contains("symphon");

        const bool isTimpaniOrOrchPerc = (midiProgram == 47)
            || nameLower.contains("timpani")
            || nameLower.contains("tympani")
            || nameLower.contains("kettledrum");

        // Orchestral pitched percussion (e.g. Timpani GM 47 or "Timpani (Drums)" on Ch 9)
        // always prefers sampled FluidR3_GM.sf2 over procedural drum kits.
        if (isTimpaniOrOrchPerc)
            return true;

        // Genuine 808 / Moog / Sub synth bass roles should use procedural analog/studio synths
        const bool isExplicit808 = nameLower.contains("808")
            || nameLower.contains("909")
            || candLower == "studio:808_sub_glide"
            || candLower.contains("gm_808");
        if (isExplicit808)
            return false;

        // GM Ch 9 (1-based Ch 10) Drum channel policy:
        // Preserve FluidR3_GM Bank 128 for explicit acoustic/GM drum kits across all genres (so Live Mix
        // matches FluidSynth Master WAV), and for orchestral/jazz/rock/acoustic genres; allow procedural
        // synth kits for explicit electronic kits or generic drum tracks in electronic/trap/hip-hop genres.
        if (midiChannel == 9)
        {
            const bool isExplicitElectronicKit = nameLower.contains("808")
                || nameLower.contains("909")
                || nameLower.contains("trap")
                || nameLower.contains("electronic")
                || nameLower.contains("synth")
                || nameLower.contains("edm")
                || nameLower.contains("techno")
                || nameLower.contains("house")
                || candLower.contains("808")
                || candLower.contains("909")
                || candLower.contains("trap")
                || candLower.contains("electronic");
            if (isExplicitElectronicKit)
                return false;

            const bool isExplicitAcousticGmKit = nameLower.contains("gm_acoustic")
                || nameLower.contains("gm acoustic")
                || nameLower.contains("studio gm")
                || nameLower.contains("acoustic drum")
                || nameLower.contains("acoustic kit")
                || nameLower.contains("standard kit")
                || nameLower.contains("jazz kit")
                || nameLower.contains("brush kit");
            if (isExplicitAcousticGmKit)
                return true;

            const bool isElectronicBeatGenre = genreLower.contains("trap")
                || genreLower.contains("drill")
                || genreLower.contains("house")
                || genreLower.contains("edm")
                || genreLower.contains("techno")
                || genreLower.contains("dubstep")
                || genreLower.contains("electronic")
                || genreLower.contains("synthwave")
                || genreLower.contains("g_funk")
                || genreLower.contains("gfunk")
                || genreLower.contains("boom_bap")
                || genreLower.contains("hip_hop")
                || genreLower.contains("hiphop")
                || genreLower.contains("lofi")
                || genreLower.contains("lo_fi")
                || genreLower.contains("rnb")
                || genreLower.contains("neo_soul");

            if (isOrchestralGenre
                || genreLower.contains("jazz")
                || genreLower.contains("rock")
                || genreLower.contains("acoustic")
                || genreLower.contains("folk")
                || genreLower.contains("blues")
                || genreLower.contains("country")
                || genreLower.contains("traditional")
                || genreLower.contains("latin")
                || genreLower.contains("reggae"))
            {
                return true;
            }

            if (!isElectronicBeatGenre
                && (candLower == "studio:gm_acoustic_drum_kit"
                    || candLower == "studio:acoustic_drum_kit"))
            {
                return true;
            }

            return false;
        }

        // Genuine GM Synth Bass (38-39) or explicit Moog/Sub/Reese synth bass cues
        if (midiProgram == 38 || midiProgram == 39)
            return false;
        if (!isOrchestralGenre
            && (candLower == "analog:moog_sub_bass" || candLower == "analog:acid_303_bass")
            && (nameLower.contains("moog") || nameLower.contains("sub") || nameLower.contains("synth")
                || nameLower.contains("reese") || nameLower.contains("303") || nameLower.contains("acid")))
        {
            return false;
        }

        // Genuine GM Synth Brass (62-63) or explicit synth brass in non-orchestral genres
        if (midiProgram == 62 || midiProgram == 63)
            return false;
        if (!isOrchestralGenre && nameLower.contains("synth") && nameLower.contains("brass"))
            return false;

        // Genuine GM Synth Leads (80-87) or explicit whine/talkbox/saw lead cues in non-orchestral genres
        if (midiProgram >= 80 && midiProgram <= 87)
            return false;
        if (!isOrchestralGenre
            && (nameLower.contains("whine") || nameLower.contains("talkbox")
                || nameLower.contains("synth lead") || nameLower.contains("saw lead")
                || candLower == "analog:gfunk_whine_lead" || candLower == "analog:talkbox_lead"))
        {
            return false;
        }

        // GM Synth Pads (88-95): allow analog pad in non-orchestral genres, preserve GM SF2 in orchestral genres
        if (midiProgram >= 88 && midiProgram <= 95)
            return isOrchestralGenre;

        // Acoustic, orchestral, and sampled GM program ranges:
        // 0..37  (Piano, Chromatic Perc, Organ, Guitar, Acoustic/Electric/Slap Bass)
        // 40..61 (Strings, Ensemble, Choir, Timpani 47, Acoustic Brass 56..61)
        // 64..79 (Reeds, Saxophones, Woodwinds, Pipes/Flutes)
        // 105..119 (Ethnic & Sampled Percussion)
        const bool isAcousticGmProgram =
            (midiProgram >= 0 && midiProgram <= 37)
            || (midiProgram >= 40 && midiProgram <= 61)
            || (midiProgram >= 64 && midiProgram <= 79)
            || (midiProgram >= 105 && midiProgram <= 119);
        if (isAcousticGmProgram)
            return true;

        // Unknown program (< 0): preserve GM SF2 for orchestral genres or clearly acoustic track names
        if (midiProgram < 0)
        {
            const bool hasExplicitSynthCue = nameLower.contains("synth")
                || nameLower.contains("moog")
                || nameLower.contains("303")
                || nameLower.contains("whine")
                || nameLower.contains("talkbox")
                || nameLower.contains("supersaw");
            if (hasExplicitSynthCue)
                return false;

            if (isOrchestralGenre)
                return true;

            if (nameLower.contains("violin") || nameLower.contains("viola")
                || nameLower.contains("cello") || nameLower.contains("contrabass")
                || nameLower.contains("string") || nameLower.contains("choir")
                || nameLower.contains("horn") || nameLower.contains("trumpet")
                || nameLower.contains("trombone") || nameLower.contains("tuba")
                || nameLower.contains("flute") || nameLower.contains("oboe")
                || nameLower.contains("clarinet") || nameLower.contains("bassoon")
                || nameLower.contains("harp") || nameLower.contains("piano")
                || nameLower.contains("guitar") || nameLower.contains("sax"))
            {
                return true;
            }
        }

        return false;
    }
    catch (...)
    {
        return false;
    }
}

void AudioEngine::applyAuxBusSoftCeiling(juce::AudioBuffer<float>& buf, int numSamples) noexcept
{
    const int numCh = buf.getNumChannels();
    const int n = (numSamples >= 0) ? juce::jmin(numSamples, buf.getNumSamples()) : buf.getNumSamples();
    if (numCh <= 0 || n <= 0)
        return;

    // Unity gain below 0.75f (~-2.5 dBFS); C1-continuous tanh soft knee saturating strictly
    // below 0.945f (< 0.95f, < LevelMeter::kClipThresholdLinear 1.0f).
    constexpr float kThreshold = 0.75f;
    constexpr float kCeiling = 0.945f;
    constexpr float kHeadroom = kCeiling - kThreshold;
    constexpr float kInvHeadroom = 1.0f / kHeadroom;

    for (int ch = 0; ch < numCh; ++ch)
    {
        float* ptr = buf.getWritePointer(ch);
        if (ptr == nullptr)
            continue;

        for (int i = 0; i < n; ++i)
        {
            const float x = ptr[i];
            if (!std::isfinite(x))
            {
                ptr[i] = 0.0f;
                continue;
            }
            const float absX = std::abs(x);
            if (absX > kThreshold)
            {
                const float shaped = kThreshold + kHeadroom * std::tanh((absX - kThreshold) * kInvHeadroom);
                ptr[i] = (x >= 0.0f) ? shaped : -shaped;
            }
        }
    }
}

bool AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(int midiProgram,
                                                             int midiChannel,
                                                             const juce::String& trackName,
                                                             const juce::String& genre,
                                                             const juce::String& sourceType,
                                                             const juce::String& itemFamily,
                                                             const juce::String& itemCanonicalRole) noexcept
{
    try
    {
        const juce::String srcLower = sourceType.trim().toLowerCase();
        const bool isExpansionCandidate = (srcLower == "xpm"
            || srcLower == "sfz"
            || srcLower == "sf2"
            || srcLower == "multisample"
            || srcLower == "multisample_folder"
            || srcLower == "audio"
            || srcLower == "sample");
        if (!isExpansionCandidate)
            return false;

        const juce::String nameLower = trackName.trim().toLowerCase();
        const juce::String genreLower = genre.trim().toLowerCase();
        juce::String genreNorm = genreLower;
        genreNorm = genreNorm.replaceCharacter('-', '_');
        genreNorm = genreNorm.replaceCharacter(' ', '_');
        genreNorm = genreNorm.replaceCharacter('\t', '_');
        genreNorm = genreNorm.replaceCharacter('/', '_');
        while (genreNorm.contains("__"))
            genreNorm = genreNorm.replace("__", "_");
        const juce::String famLower = itemFamily.trim().toLowerCase();
        const juce::String roleLower = itemCanonicalRole.trim().toLowerCase();

        // 1. Orchestral pitched percussion (GM 47 Timpani, GM 8..15 Chromatic Percussion,
        //    or timpani/kettledrum/mallet names) ALWAYS preserves GM SF2 in ANY genre.
        const bool isOrchPitchedPerc = (midiProgram == 47)
            || (midiProgram >= 8 && midiProgram <= 15)
            || nameLower.contains("timpani")
            || nameLower.contains("tympani")
            || nameLower.contains("kettledrum")
            || nameLower.contains("tubular")
            || nameLower.contains("glockenspiel")
            || nameLower.contains("marimba")
            || nameLower.contains("vibraphone")
            || nameLower.contains("xylophone")
            || nameLower.contains("celesta")
            || nameLower.contains("celeste")
            || nameLower.contains("chimes")
            || nameLower.contains("gong")
            || nameLower.contains("tamtam");
        if (isOrchPitchedPerc)
            return true;

        // 2. Orchestral / classical / cinematic / film-score / symphonic genres preserve
        //    FluidR3_GM.sf2 over unpinned expansion kits across all tracks.
        const bool isOrchestralGenre = genreNorm.contains("cinematic")
            || genreNorm.contains("classical")
            || genreNorm.contains("orchestral")
            || genreNorm.contains("film_score")
            || genreNorm.contains("symphon");
        if (isOrchestralGenre)
            return true;

        // 3. Non-orchestral drum kits: preserve FluidR3_GM.sf2 Bank 128 for explicit acoustic/GM
        //    drum kits across all genres (e.g. "Drums: studio_gm_acoustic_drum_kit", "Jazz Kit"),
        //    for generic drum tracks in acoustic/live drum genres (jazz, rock, acoustic, folk,
        //    blues, country, traditional, latin, reggae), and (v1.0.1) for generic drum tracks in
        //    beat genres (trap, hip_hop, boom_bap, lofi and normalized hyphen/space/case variants)
        //    so Live Mix matches FluidSynth Master WAV instead of remapping GM notes onto an
        //    unpinned 16-pad MPC expansion kit. Explicit electronic/MPC/expansion kits (e.g.
        //    "Trap 808 Drums", "MPC Expansion Pad Kit") and generic drum tracks in non-beat
        //    electronic genres (e.g. edm, house, techno) continue auto-routing to expansion kits.
        const bool isDrumKitTrack = (midiChannel == 9)
            || (famLower == "drums")
            || (roleLower == "drum_kit");
        if (isDrumKitTrack)
        {
            const bool isExplicitElectronicOrMpcKit = nameLower.contains("808")
                || nameLower.contains("909")
                || nameLower.contains("trap")
                || nameLower.contains("electronic")
                || nameLower.contains("synth")
                || nameLower.contains("edm")
                || nameLower.contains("techno")
                || nameLower.contains("house")
                || nameLower.contains("mpc")
                || nameLower.contains("xpm")
                || nameLower.contains("expansion")
                || nameLower.contains("pad kit")
                || nameLower.contains("sample pad");

            const bool isExplicitAcousticGmKit = !isExplicitElectronicOrMpcKit
                && (nameLower.contains("gm_acoustic")
                    || nameLower.contains("gm acoustic")
                    || nameLower.contains("studio gm")
                    || nameLower.contains("acoustic drum")
                    || nameLower.contains("acoustic kit")
                    || nameLower.contains("standard kit")
                    || nameLower.contains("jazz kit")
                    || nameLower.contains("brush kit")
                    || nameLower.contains("gm drum")
                    || nameLower.contains("general midi"));

            if (isExplicitAcousticGmKit)
                return true;

            const bool isAcousticDrumGenre = genreNorm.contains("jazz")
                || genreNorm.contains("rock")
                || genreNorm.contains("acoustic")
                || genreNorm.contains("folk")
                || genreNorm.contains("blues")
                || genreNorm.contains("country")
                || genreNorm.contains("traditional")
                || genreNorm.contains("latin")
                || genreNorm.contains("reggae");

            const bool isBeatDrumParityGenre = genreNorm.contains("trap")
                || genreNorm.contains("hip_hop")
                || genreNorm.contains("hiphop")
                || genreNorm.contains("boom_bap")
                || genreNorm.contains("boombap")
                || genreNorm.contains("lofi")
                || genreNorm.contains("lo_fi");

            if (!isExplicitElectronicOrMpcKit && (isAcousticDrumGenre || isBeatDrumParityGenre))
                return true;

            return false;
        }

        // 4. Genuine synth / 808 / electronic roles in non-orchestral genres are free to use expansions.
        if (midiProgram == 38 || midiProgram == 39
            || midiProgram == 62 || midiProgram == 63
            || (midiProgram >= 80 && midiProgram <= 95)
            || nameLower.contains("808")
            || nameLower.contains("909")
            || nameLower.contains("synth")
            || nameLower.contains("moog")
            || nameLower.contains("303")
            || nameLower.contains("whine")
            || nameLower.contains("talkbox")
            || nameLower.contains("supersaw"))
        {
            return false;
        }

        // 5. Acoustic / orchestral GM programs on melodic channels preserve GM SF2 over unpinned kits.
        const bool isAcousticGmProgram =
            (midiProgram >= 0 && midiProgram <= 37)
            || (midiProgram >= 40 && midiProgram <= 61)
            || (midiProgram >= 64 && midiProgram <= 79)
            || (midiProgram >= 105 && midiProgram <= 119);
        if (isAcousticGmProgram)
            return true;

        // 6. Unknown program (< 0): preserve GM SF2 for clearly acoustic/orchestral track names.
        if (midiProgram < 0)
        {
            if (nameLower.contains("violin") || nameLower.contains("viola")
                || nameLower.contains("cello") || nameLower.contains("contrabass")
                || nameLower.contains("double bass") || nameLower.contains("string")
                || nameLower.contains("choir") || nameLower.contains("horn")
                || nameLower.contains("trumpet") || nameLower.contains("trombone")
                || nameLower.contains("tuba") || nameLower.contains("flute")
                || nameLower.contains("oboe") || nameLower.contains("clarinet")
                || nameLower.contains("bassoon") || nameLower.contains("harp")
                || nameLower.contains("piano") || nameLower.contains("guitar")
                || nameLower.contains("sax"))
            {
                return true;
            }
        }

        return false;
    }
    catch (...)
    {
        return false;
    }
}

AudioEngine::AuxReverbBusParams AudioEngine::computeDefaultAuxReverbBusParams(const juce::String& genre) noexcept
{
    AuxReverbBusParams params;
    try
    {
        const juce::String g = genre.trim().toLowerCase();

        if (g.contains("cinematic") || g.contains("classical") || g.contains("orchestral")
            || g.contains("film_score") || g.contains("film score") || g.contains("symphon"))
        {
            params.roomSize = 0.78f;
            params.damping = 0.42f;
            return params;
        }

        if (g.contains("ambient") || g.contains("trap_soul") || g.contains("trap soul"))
        {
            params.roomSize = 0.76f;
            params.damping = 0.40f;
            return params;
        }

        if (g.contains("jazz") || g.contains("rnb") || g.contains("r_b")
            || g.contains("neo_soul") || g.contains("neo soul")
            || g.contains("lofi") || g.contains("lo_fi")
            || g.contains("ethiopian"))
        {
            params.roomSize = 0.58f;
            params.damping = 0.48f;
            return params;
        }

        // g_funk / boom_bap / trap / house / default
        params.roomSize = 0.50f;
        params.damping = 0.52f;
        return params;
    }
    catch (...)
    {
        return params;
    }
}

float AudioEngine::computeDefaultAuxReverbSeed(const juce::String& genre,
                                               const juce::String& trackName,
                                               int midiProgram,
                                               int midiChannel) noexcept
{
    try
    {
        const juce::String g = genre.trim().toLowerCase();
        const juce::String n = trackName.trim().toLowerCase();

        const bool isTimpani = (midiProgram == 47)
            || n.contains("timpani")
            || n.contains("tympani")
            || n.contains("kettledrum");

        const bool isDrum = !isTimpani
            && (midiChannel == 9
                || n.contains("drum")
                || n.contains("kick")
                || n.contains("snare")
                || n.contains("hihat")
                || n.contains("hat")
                || n.contains("perc")
                || n.contains("kit")
                || n.contains("808")
                || n.contains("909"));

        const bool isBass = !isTimpani && !isDrum
            && ((midiProgram >= 32 && midiProgram <= 39)
                || midiProgram == 43
                || n.contains("bass")
                || n.contains("sub"));

        const bool isStringsChoirPad = !isTimpani && !isDrum && !isBass
            && ((midiProgram >= 40 && midiProgram <= 42)
                || (midiProgram >= 44 && midiProgram <= 46)
                || (midiProgram >= 48 && midiProgram <= 54)
                || (midiProgram >= 88 && midiProgram <= 95)
                || n.contains("string")
                || n.contains("violin")
                || n.contains("viola")
                || n.contains("cello")
                || n.contains("choir")
                || n.contains("vocal")
                || n.contains("vox")
                || n.contains("pad")
                || n.contains("harp"));

        const bool isBrassWindsLead = !isTimpani && !isDrum && !isBass && !isStringsChoirPad
            && ((midiProgram >= 56 && midiProgram <= 87)
                || n.contains("brass")
                || n.contains("horn")
                || n.contains("trumpet")
                || n.contains("trombone")
                || n.contains("tuba")
                || n.contains("flute")
                || n.contains("oboe")
                || n.contains("clarinet")
                || n.contains("bassoon")
                || n.contains("woodwind")
                || n.contains("wind")
                || n.contains("sax")
                || n.contains("lead")
                || n.contains("melody")
                || n.contains("solo"));

        // 1. Orchestral / Cinematic / Classical / Film Score
        if (g.contains("cinematic") || g.contains("classical") || g.contains("orchestral")
            || g.contains("film_score") || g.contains("film score") || g.contains("symphon"))
        {
            if (isTimpani)
                return 0.15f;
            if (isBass || isDrum)
                return 0.06f;
            if (isStringsChoirPad)
                return 0.32f;
            if (isBrassWindsLead)
                return 0.26f;
            return 0.25f;
        }

        // 2. Ambient / Trap Soul
        if (g.contains("ambient") || g.contains("trap_soul") || g.contains("trap soul"))
        {
            if (isDrum || isBass)
                return 0.0f;
            if (isTimpani)
                return 0.12f;
            if (isStringsChoirPad)
                return 0.32f;
            return 0.28f;
        }

        // 3. Jazz / Ethio-Jazz / RnB / Neo-Soul / Lo-Fi / Ethiopian Traditional
        if (g.contains("jazz") || g.contains("rnb") || g.contains("r_b")
            || g.contains("neo_soul") || g.contains("neo soul")
            || g.contains("lofi") || g.contains("lo_fi")
            || g.contains("ethiopian"))
        {
            if (isDrum || isBass)
                return 0.0f;
            if (isTimpani)
                return 0.08f;
            if (isStringsChoirPad)
                return 0.22f;
            if (isBrassWindsLead)
                return 0.20f;
            return 0.18f;
        }

        // 4. G-Funk / Boom Bap / Trap / House / Other
        if (isDrum || isBass)
            return 0.0f;
        if (isTimpani)
            return 0.08f;
        if (isStringsChoirPad)
            return 0.14f;
        return 0.12f;
    }
    catch (...)
    {
        return 0.0f;
    }
}

int AudioEngine::remapNonGmEthiopianProgram(int program, int bank) noexcept
{
    if (bank == 128)
        return program;

    switch (program)
    {
        case 110: return 46; // Krar -> Orchestral Harp
        case 111: return 40; // Masenqo -> Violin
        case 112: return 73; // Washint -> Flute
        case 113: return 32; // Begena -> Acoustic Bass
        default:  return program;
    }
}

//==============================================================================
AudioEngine::AudioEngine()
{
    // Register audio format readers (WAV, AIFF, etc.) - CRITICAL for sample loading!
    formatManager.registerBasicFormats();
    DBG("AudioEngine: Registered " << formatManager.getNumKnownFormats() << " audio formats");

    // Pre-initialize master lookahead limiter and subtle Live Mix room reverb for 44.1 kHz default
    masterLimiter.prepare(44100.0, 2048);
    liveMixRoomReverb.setSampleRate(44100.0);
    liveMixRoomReverb.setParameters(getLiveMixRoomReverbParams());
    liveMixRoomReverb.reset();
    liveMixRoomReverbDirty = false;

    // Pre-allocate stereo scratch buffers for zero-allocation Live Mix FX routing & MIDI playback
    midiPlayerScratch.setSize(2, 2048, false, true, false);
    midiTrackFxScratch.setSize(2, 2048, false, true, false);
    drumsBusScratch.setSize(2, 2048, false, true, false);
    bassBusScratch.setSize(2, 2048, false, true, false);
    melodicBusScratch.setSize(2, 2048, false, true, false);
    auxSendABuffer.setSize(2, 2048, false, true, false);
    auxSendBBuffer.setSize(2, 2048, false, true, false);
    roomPolishDryScratch.setSize(2, 2048, false, true, false);

    // Pre-configure 100% wet Aux Send A (Reverb) & Send B (Delay) processors for 44.1 kHz default
    auxReverbProcessor.setRoomSize(auxReverbSize.load(std::memory_order_relaxed));
    auxReverbProcessor.setDamping(auxReverbDamping.load(std::memory_order_relaxed));
    auxReverbProcessor.setWetLevel(kAuxReverbUnityWetLevel);
    auxReverbProcessor.setDryLevel(0.0f);
    auxReverbProcessor.setWidth(1.0f);
    auxReverbProcessor.prepareToPlay(44100.0, 2048);

    auxDelayProcessor.setDelayTime(auxDelayTimeMs.load(std::memory_order_relaxed));
    auxDelayProcessor.setFeedback(auxDelayFeedback.load(std::memory_order_relaxed));
    auxDelayProcessor.setWetLevel(1.0f);
    auxDelayProcessor.setDryLevel(0.0f);
    auxDelayProcessor.prepareToPlay(44100.0, 2048);
    
    // Register as listener for device changes
    deviceManager->addChangeListener(this);
    
    // Register as MIDI listener to route notes to Track instruments
    midiPlayer.setMidiListener(this);
    // We have per-track instruments (including a sine fallback), so keep MidiPlayer's
    // internal synth muted to avoid masking/doubling.
    midiPlayer.setRenderInternalSynth(false);
    
    // Initialize visualization listeners and fast lock-free track slots to nullptr
    for (auto& listener : visualizationListeners)
        listener.store(nullptr);
    for (auto& slot : fastTrackSlots)
        slot.store(nullptr, std::memory_order_relaxed);

    activeMpcPadTrackNotes.fill(-1);
    activeMpcPadTrackIndices.fill(-1);
    activeMpcPadSourceIndices.fill(-1);
    activeMpcPadSamplerTracks.fill(-1);
    lastMpcPadTrackNotes.fill(-1);
    lastMpcPadTrackIndices.fill(-1);
    lastMpcPadSourceIndices.fill(-1);
    activeMpcPadAutoReleaseTokens.fill(0);
        
    // Initialize 16 tracks (covering all 16 MIDI channels including Ch 10 Drums)
    for (int i = 0; i < 16; ++i)
    {
        addTrack("Track " + juce::String(i + 1));
    }

    // Load unified instant instrument catalog (catalog.v1, <5ms JSON load; always seeds Apollo Analog)
    instrumentCatalog.loadFromDisk();

    // Load cached VST3 plugin descriptions (<5ms XML load; zero blocking scan at startup)
    pluginHostManager.loadKnownPluginsFromDisk();
    pluginHostManager.loadCustomSearchPathsFromDisk();

    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        startTimer(10);
}

AudioEngine::~AudioEngine()
{
    stopTimer();
    pluginHostManager.cancelAsyncScan();
    if (aliveToken)
        aliveToken->store(false);
    shuttingDown.store(true);
    for (auto& slot : fastTrackSlots)
        slot.store(nullptr, std::memory_order_release);
    waitForDefaultGmPreloadIfNeeded();

    shutdown();
    clearAllLiveFxChains();
    collectRetiredLiveFxChains();
    {
        std::vector<std::unique_ptr<Track>> tracksToFree;
        {
            const juce::SpinLock::ScopedLockType sl(retiredTracksLock);
            tracksToFree.swap(retiredTracks);
        }
        tracksToFree.clear();
    }
    if (deviceManager != nullptr)
    {
        deviceManager->removeChangeListener(this);
       #if JUCE_WINDOWS
        // On Windows, Akai's WinMM driver (MPC Studio Mk2) can intermittently stall
        // indefinitely inside midiInClose() during ~AudioDeviceManager(), leaving a
        // windowless zombie Apollo.exe that blocks single-instance relaunch. Tear down
        // deviceManager on a bounded worker thread (audio device & MPC LEDs are already closed).
        auto done = std::make_shared<std::promise<void>>();
        auto fut = done->get_future();
        auto dm = std::move(deviceManager);
        std::thread closer([dm = std::move(dm), done]() mutable {
            dm.reset();
            try { done->set_value(); } catch (...) {}
        });
        if (fut.wait_for(std::chrono::milliseconds(400)) == std::future_status::ready)
            closer.join();
        else
            closer.detach();
       #else
        deviceManager.reset();
       #endif
    }
}

//==============================================================================
// Initialization
//==============================================================================

namespace
{
#if JUCE_WINDOWS
juce::String probeWindowsWasapiCaptureResponsive(const juce::String& targetDeviceName, int timeoutMs);
#endif
} // namespace

juce::String AudioEngine::initialise(const juce::XmlElement* savedAudioState)
{
    if (initialised.load())
        return {}; // Already initialized
    if (deviceManager == nullptr)
        deviceManager = std::make_unique<juce::AudioDeviceManager>();
    
    // Safe (0, 2) output-only default boot unless saved preferences explicitly request duplex
    juce::String result;
    if (savedAudioState != nullptr && savedAudioState->hasTagName("DEVICESETUP"))
    {
        const juce::String savedCombinedDev = savedAudioState->getStringAttribute("audioDeviceName");
        const juce::String savedInputDev = savedCombinedDev.isNotEmpty()
            ? savedCombinedDev
            : savedAudioState->getStringAttribute("audioInputDeviceName");
        const bool hasExplicitInChans = savedAudioState->hasAttribute("audioDeviceInChans");
        const juce::String savedInChans = savedAudioState->getStringAttribute("audioDeviceInChans");
        const juce::String savedDeviceType = savedAudioState->getStringAttribute("deviceType");
        const bool isSavedAsio = savedDeviceType.equalsIgnoreCase("ASIO");
        const bool requestsInputs = savedInputDev.isNotEmpty()
            && (!hasExplicitInChans || savedInChans.containsChar('1'));

        bool inputProbeOk = true;
       #if JUCE_WINDOWS
        if (requestsInputs && !isSavedAsio)
        {
            const juce::String probeErr = probeWindowsWasapiCaptureResponsive(savedInputDev, 1500);
            if (probeErr.isNotEmpty())
            {
                inputProbeOk = false;
                result = probeErr;
                DBG("AudioEngine: Saved duplex input probe failed (" + probeErr + "); falling back to safe (0, 2)");
            }
        }
       #endif

        if (inputProbeOk)
        {
            // Never pass selectDefaultDeviceOnFailure=true with 16 inputs; handle fallback explicitly to (0, 2)
            result = deviceManager->initialise(requestsInputs ? 16 : 0, 2, savedAudioState, false);
        }

        if (result.isNotEmpty() || deviceManager->getCurrentAudioDevice() == nullptr)
        {
            DBG("AudioEngine: Saved audio state failed (" + result + "); falling back to safe (0, 2)");
            result = deviceManager->initialiseWithDefaultDevices(0, 2);
        }
    }
    else
    {
        result = deviceManager->initialiseWithDefaultDevices(0, 2);
    }
    
    if (result.isNotEmpty())
    {
        DBG("AudioEngine: Failed to initialize: " + result);
        return result;
    }
    
    // Register full-duplex AudioIODeviceCallback directly on AudioDeviceManager
    deviceManager->addAudioCallback(this);

    // Register hardware MIDI input listener and enable connected MIDI controllers
    deviceManager->addMidiInputDeviceCallback({}, this);
    refreshMidiInputDevices();
    
    // Get initial audio settings & latency
    if (auto* device = deviceManager->getCurrentAudioDevice())
    {
        currentSampleRate = device->getCurrentSampleRate();
        currentBufferSize = device->getCurrentBufferSizeSamples();
        cachedInputLatencySamples.store(juce::jmax(0, device->getInputLatencyInSamples()));
        cachedOutputLatencySamples.store(juce::jmax(0, device->getOutputLatencyInSamples()));
        
        DBG("AudioEngine: Initialized successfully");
        DBG("  Sample Rate: " << currentSampleRate);
        DBG("  Buffer Size: " << currentBufferSize);
        DBG("  Device: " << device->getName());
    }
    
    initialised = true;
    if (!isTimerRunning() && juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        startTimer(10);
    preloadDefaultGmSoundFontAsync();
    return {};
}

void AudioEngine::shutdown()
{
    if (audioRecordingActive.load())
        stopAudioRecording(false);

    // Always stop independent capture BEFORE closing AudioDeviceManager
    independentAudioInput.stop();

    if (!initialised.load())
        return;

    stop();

    // Mark uninitialized BEFORE tearing down device callbacks so any late WinMM MIDI
    // packet immediately returns from handleIncomingMidiMessage().
    initialised = false;

    mpcController.shutdown();
    if (deviceManager != nullptr)
    {
        // Always release audio hardware callbacks & close WASAPI/ASIO immediately.
        deviceManager->removeAudioCallback(this);
        deviceManager->closeAudioDevice();

       #if !JUCE_WINDOWS
        deviceManager->removeMidiInputDeviceCallback({}, this);
       #else
        // On Windows, Akai's WinMM driver (MPC Studio Mk2) can hang indefinitely inside
        // midiInClose() triggered by removeMidiInputDeviceCallback(). Leave WinMM handle
        // teardown to ~AudioEngine()'s bounded 400 ms worker thread (handleIncomingMidiMessage
        // already no-ops while initialised == false / shuttingDown == true).
       #endif
    }

    DBG("AudioEngine: Shutdown complete");
}

//==============================================================================
// On-Demand Full-Duplex Windows WASAPI Activation & Latency Queries
//==============================================================================

namespace
{
#if JUCE_WINDOWS
// Bounded Windows WASAPI capture health probe. Some USB audio / Bluetooth HFP drivers
// can wedge indefinitely inside IAudioClient::Initialize/Start; probing on a detached
// worker thread with a hard timeout ensures Apollo's UI thread & (0, 2) stereo output
// never freeze when an input endpoint is stalled.
juce::String probeWindowsWasapiCaptureResponsive(const juce::String& targetDeviceName, int timeoutMs)
{
    auto prom = std::make_shared<std::promise<juce::String>>();
    auto fut = prom->get_future();

    std::thread worker([targetDeviceName, prom]()
    {
        juce::String result;
        const HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool comInitHere = SUCCEEDED(hrCom);

        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* captureDevice = nullptr;
        IAudioClient* audioClient = nullptr;
        WAVEFORMATEX* mixFormat = nullptr;

        do
        {
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
            if (FAILED(hr) || enumerator == nullptr)
            {
                result = "WASAPI enumerator unavailable";
                break;
            }

            // PKEY_Device_FriendlyName (defined inline to avoid extra propsys GUID lib linkage)
            static constexpr PROPERTYKEY kPkeyFriendlyName = {
                { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14
            };

            if (targetDeviceName.isNotEmpty())
            {
                IMMDeviceCollection* col = nullptr;
                if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col)) && col != nullptr)
                {
                    UINT count = 0;
                    col->GetCount(&count);
                    for (UINT i = 0; i < count; ++i)
                    {
                        IMMDevice* dev = nullptr;
                        if (SUCCEEDED(col->Item(i, &dev)) && dev != nullptr)
                        {
                            IPropertyStore* store = nullptr;
                            if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store != nullptr)
                            {
                                PROPVARIANT var;
                                PropVariantInit(&var);
                                if (SUCCEEDED(store->GetValue(kPkeyFriendlyName, &var))
                                    && var.vt == VT_LPWSTR && var.pwszVal != nullptr)
                                {
                                    if (juce::String(var.pwszVal).equalsIgnoreCase(targetDeviceName))
                                    {
                                        captureDevice = dev;
                                        dev = nullptr;
                                    }
                                }
                                PropVariantClear(&var);
                                store->Release();
                            }
                            if (dev != nullptr)
                                dev->Release();
                            if (captureDevice != nullptr)
                                break;
                        }
                    }
                    col->Release();
                }
            }

            if (captureDevice == nullptr)
            {
                hr = enumerator->GetDefaultAudioEndpoint(eCapture, eMultimedia, &captureDevice);
                if (FAILED(hr) || captureDevice == nullptr)
                {
                    result = "No active Windows audio capture endpoint";
                    break;
                }
            }

            hr = captureDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void**>(&audioClient));
            if (FAILED(hr) || audioClient == nullptr)
            {
                result = "Could not activate WASAPI capture client";
                break;
            }

            hr = audioClient->GetMixFormat(&mixFormat);
            if (FAILED(hr) || mixFormat == nullptr)
            {
                result = "Could not query WASAPI capture mix format";
                break;
            }

            hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 200000, 0, mixFormat, nullptr);
            if (FAILED(hr))
            {
                result = "WASAPI capture initialize failed (hr=0x" + juce::String::toHexString(static_cast<int>(hr)) + ")";
                break;
            }

            hr = audioClient->Start();
            if (FAILED(hr))
            {
                result = "WASAPI capture start failed (hr=0x" + juce::String::toHexString(static_cast<int>(hr)) + ")";
                break;
            }

            audioClient->Stop();
        } while (false);

        if (mixFormat != nullptr) CoTaskMemFree(mixFormat);
        if (audioClient != nullptr) audioClient->Release();
        if (captureDevice != nullptr) captureDevice->Release();
        if (enumerator != nullptr) enumerator->Release();
        if (comInitHere) CoUninitialize();

        try { prom->set_value(result); } catch (...) {}
    });

    if (fut.wait_for(std::chrono::milliseconds(timeoutMs)) == std::future_status::ready)
    {
        worker.join();
        return fut.get();
    }

    worker.detach();
    return "Audio input device '" + targetDeviceName + "' did not respond within "
         + juce::String(timeoutMs) + " ms (Windows capture driver stalled)";
}
#endif
} // namespace

void AudioEngine::clearFailedAudioInputProbeCache()
{
    const juce::ScopedLock sl(audioInputStatusLock);
    failedWasapiProbeCache.clear();
}

std::vector<CaptureDeviceInfo> AudioEngine::getAvailableIndependentInputDevices() const
{
    juce::StringArray skipAsioDrivers;
    if (deviceManager != nullptr)
    {
        if (auto* curDevice = deviceManager->getCurrentAudioDevice())
        {
            const juce::String curName = curDevice->getName().trim();
            if (curName.isNotEmpty())
                skipAsioDrivers.add(curName);

            // CRITICAL: On Windows, calling IASIO::init() on the SAME USB hardware interface's
            // ASIO driver while its WDM/WASAPI output stream is open (e.g. Focusrite USB ASIO
            // while Speakers (Focusrite USB Audio) WASAPI is active) invalidates the active
            // WASAPI render client! Skip probing any ASIO driver sharing the active output's
            // hardware interface token (users can switch the main Audio Device Type to ASIO
            // directly in Audio Settings for same-device ASIO duplex).
            const int openParen = curName.lastIndexOfChar('(');
            const int closeParen = curName.lastIndexOfChar(')');
            if (openParen >= 0 && closeParen > openParen + 2)
            {
                juce::String iface = curName.substring(openParen + 1, closeParen).trim();
                // Strip Windows numeric USB port prefix such as "2- Focusrite USB Audio" -> "Focusrite USB Audio"
                const int dashIdx = iface.indexOfChar('-');
                if (dashIdx > 0 && dashIdx <= 3 && iface.substring(0, dashIdx).containsOnly("0123456789"))
                    iface = iface.substring(dashIdx + 1).trim();

                if (iface.isNotEmpty())
                    skipAsioDrivers.addIfNotAlreadyThere(iface);
                const juce::String vendorToken = iface.upToFirstOccurrenceOf(" ", false, false).trim();
                if (vendorToken.length() >= 4)
                    skipAsioDrivers.addIfNotAlreadyThere(vendorToken);
            }
        }
    }
    return IndependentAudioInput::enumerateWindowsCaptureDevices(
        IndependentAudioInput::kDefaultStartupTimeoutMs, skipAsioDrivers);
}

bool AudioEngine::isLikelyBluetoothDeviceName(const juce::String& deviceName)
{
    return IndependentAudioInput::isLikelyBluetoothDeviceName(deviceName);
}

juce::String AudioEngine::getSelectedIndependentInputId() const
{
    const juce::ScopedLock sl(audioInputStatusLock);
    return selectedIndependentInputId;
}

bool AudioEngine::isUsingIndependentInput() const
{
    return independentAudioInput.isActive();
}

bool AudioEngine::isUsingAsioIndependentInput() const
{
    return independentAudioInput.isUsingAsio();
}

juce::String AudioEngine::getActiveInputDeviceName() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getActiveDeviceName();

    if (deviceManager != nullptr)
    {
        if (auto* device = deviceManager->getCurrentAudioDevice())
        {
            if (device->getActiveInputChannels().countNumberOfSetBits() > 0)
            {
                const auto setup = deviceManager->getAudioDeviceSetup();
                return setup.inputDeviceName.isNotEmpty() ? setup.inputDeviceName : device->getName();
            }
        }
    }
    return {};
}

double AudioEngine::getActiveInputSampleRate() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getNativeSampleRate();

    if (deviceManager != nullptr)
    {
        if (auto* device = deviceManager->getCurrentAudioDevice())
        {
            if (device->getActiveInputChannels().countNumberOfSetBits() > 0)
                return device->getCurrentSampleRate();
        }
    }
    return 0.0;
}

int AudioEngine::getActiveInputChannelCount() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getNumChannels();

    if (deviceManager != nullptr)
    {
        if (auto* device = deviceManager->getCurrentAudioDevice())
            return device->getActiveInputChannels().countNumberOfSetBits();
    }
    return 0;
}

float AudioEngine::getLiveInputPeakLevel() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getLiveInputPeak();
    return duplexInputPeak.load(std::memory_order_relaxed);
}

float AudioEngine::getLiveInputRmsLevel() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getLiveInputRms();
    return duplexInputRms.load(std::memory_order_relaxed);
}

int AudioEngine::getLiveInputPeakChannel() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getActivePeakChannelIndex();
    return duplexInputPeakChannel.load(std::memory_order_relaxed);
}

juce::String AudioEngine::setIndependentInputDevice(const juce::String& deviceIdOrName)
{
    const juce::String target = deviceIdOrName.trim();

    if (target.isEmpty())
    {
        independentAudioInput.stop();
        independentAudioInput.clearLastError();
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            selectedIndependentInputId.clear();
            suspendedIndepAsioId.clear();
            lastAudioInputError.clear();
        }
        notifyListeners([](Listener* l) { l->audioDeviceChanged(); });
        return {};
    }

    // Stop any existing independent stream before mutating AudioDeviceManager or opening the next driver
    independentAudioInput.stop();

    {
        const juce::ScopedLock sl(audioInputStatusLock);
        selectedIndependentInputId = target;
        suspendedIndepAsioId.clear();
    }

    // Keep AudioDeviceManager safely on output-only (0, 2) via setAudioDeviceSetup()
    // (NEVER initialise(), preserving open Akai MPC WinMM MIDI handles and avoiding Bluetooth HFP).
    if (deviceManager != nullptr)
    {
        if (auto* curDevice = deviceManager->getCurrentAudioDevice())
        {
            const bool isAsioMain = curDevice->getTypeName().equalsIgnoreCase("ASIO");
            if (curDevice->getActiveInputChannels().countNumberOfSetBits() > 0)
            {
                auto safeSetup = deviceManager->getAudioDeviceSetup();
                if (!isAsioMain)
                    safeSetup.inputDeviceName.clear();
                safeSetup.inputChannels.clear();
                safeSetup.useDefaultInputChannels = false;
                if (safeSetup.outputChannels.countNumberOfSetBits() == 0)
                {
                    safeSetup.useDefaultOutputChannels = false;
                    safeSetup.outputChannels.setRange(0, 2, true);
                }
                inSetIndependentInput.store(true, std::memory_order_release);
                struct FlagGuard
                {
                    std::atomic<bool>& flag;
                    ~FlagGuard() noexcept { flag.store(false, std::memory_order_release); }
                } guard { inSetIndependentInput };
                deviceManager->setAudioDeviceSetup(safeSetup, true);
            }
        }
    }

    const juce::String err = independentAudioInput.start(target, IndependentAudioInput::kDefaultStartupTimeoutMs);
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        lastAudioInputError = err;
    }

    if (err.isEmpty())
    {
        const double destSr = (currentSampleRate > 0.0) ? currentSampleRate : 48000.0;
        cachedInputLatencySamples.store(independentAudioInput.getEstimatedInputLatencySamples(destSr));
        DBG("AudioEngine::setIndependentInputDevice: Active on " << independentAudioInput.getActiveDeviceName()
            << " (" << independentAudioInput.getNativeSampleRate() << " Hz, "
            << independentAudioInput.getNumChannels() << " ch -> engine " << destSr << " Hz)");
    }

    notifyListeners([](Listener* l) { l->audioDeviceChanged(); });
    return err;
}

juce::String AudioEngine::tryFallbackIndependentInput(const juce::String& deviceIdOrName)
{
    juce::String prevSelected;
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        prevSelected = selectedIndependentInputId;
    }

    const juce::String err = setIndependentInputDevice(deviceIdOrName);
    if (err.isNotEmpty())
    {
        // Never leave selectedIndependentInputId polluted by a failed automatic fallback candidate
        const juce::ScopedLock sl(audioInputStatusLock);
        selectedIndependentInputId = prevSelected;
    }
    return err;
}

juce::String AudioEngine::ensureAudioInputOpen(int minInputChannels, bool forceRetry)
{
    const int reqInputs = juce::jlimit(1, 16, minInputChannels);
    if (forceRetry)
        clearFailedAudioInputProbeCache();

    // 1. If independent cross-device capture is already running, we're ready immediately
    if (independentAudioInput.isRunning())
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        lastAudioInputError.clear();
        return {};
    }

    // 2. If user explicitly selected an independent capture device, open/retry it without touching output.
    //    If that previously selected device was physically unplugged / is no longer present, clear the
    //    stale selection and fall through cleanly to same-device duplex so the user isn't trapped!
    juce::String explicitIndepId;
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        explicitIndepId = selectedIndependentInputId;
    }
    if (explicitIndepId.isNotEmpty())
    {
        const juce::String indepErr = setIndependentInputDevice(explicitIndepId);
        if (indepErr.isEmpty())
            return {};

        const juce::String lowerErr = indepErr.toLowerCase();
        const bool likelyUnplugged = lowerErr.contains("not found")
                                  || lowerErr.contains("disconnected")
                                  || lowerErr.contains("could not activate")
                                  || lowerErr.contains("could not initialize")
                                  || lowerErr.contains("no active");
        if (!likelyUnplugged)
            return indepErr;

        {
            const juce::ScopedLock sl(audioInputStatusLock);
            if (selectedIndependentInputId == explicitIndepId)
                selectedIndependentInputId.clear();
        }
    }

    if (deviceManager == nullptr)
    {
        const juce::String err = "Audio device manager is unavailable.";
        const juce::ScopedLock sl(audioInputStatusLock);
        lastAudioInputError = err;
        return err;
    }

    if (auto* curDevice = deviceManager->getCurrentAudioDevice())
    {
        const int activeIn = curDevice->getActiveInputChannels().countNumberOfSetBits();
        const int activeOut = curDevice->getActiveOutputChannels().countNumberOfSetBits();
        if (activeIn >= reqInputs && activeOut >= 1)
        {
            cachedInputLatencySamples.store(juce::jmax(0, curDevice->getInputLatencyInSamples()));
            cachedOutputLatencySamples.store(juce::jmax(0, curDevice->getOutputLatencyInSamples()));
            const juce::ScopedLock sl(audioInputStatusLock);
            lastAudioInputError.clear();
            return {};
        }
    }

    auto restoreSafeOutputOnly = [&](const juce::AudioDeviceManager::AudioDeviceSetup& prevSetup,
                                     const juce::String& reason,
                                     bool recordError) -> juce::String
    {
        // IMPORTANT: Use setAudioDeviceSetup() -- NEVER initialise()/initialiseWithDefaultDevices() --
        // so open WinMM MIDI input handles (e.g., Akai MPC Studio Mk2) are never torn down mid-session.
        auto safeSetup = prevSetup;
        safeSetup.inputDeviceName.clear();
        safeSetup.inputChannels.clear();
        safeSetup.useDefaultInputChannels = false;
        if (safeSetup.outputChannels.countNumberOfSetBits() == 0)
        {
            safeSetup.useDefaultOutputChannels = false;
            safeSetup.outputChannels.setRange(0, 2, true);
        }

        deviceManager->setAudioDeviceSetup(safeSetup, true);

        if (auto* dev = deviceManager->getCurrentAudioDevice())
        {
            currentSampleRate = dev->getCurrentSampleRate();
            currentBufferSize = dev->getCurrentBufferSizeSamples();
            cachedInputLatencySamples.store(juce::jmax(0, dev->getInputLatencyInSamples()));
            cachedOutputLatencySamples.store(juce::jmax(0, dev->getOutputLatencyInSamples()));
        }

        const juce::String msg = "Could not open audio input (" + reason + "). Reverted to stereo output.";
        if (recordError)
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            lastAudioInputError = msg;
            DBG("AudioEngine::ensureAudioInputOpen: " << msg);
        }
        return msg;
    };

    const auto prevSetup = deviceManager->getAudioDeviceSetup();

    // 3. Bluetooth output protection: NEVER force same-device duplex on a Bluetooth playback endpoint
    //    (opening the headset mic causes Windows to degrade stereo A2DP to muffled 16 kHz HFP mono!).
    //    Instead, keep Bluetooth strictly output-only and capture from the best wired/USB mic independently.
    if (isLikelyBluetoothDeviceName(prevSetup.outputDeviceName))
    {
       #if JUCE_WINDOWS
        const auto captureDevices = getAvailableIndependentInputDevices();
        for (const auto& dev : captureDevices)
        {
            if (dev.isBluetoothHint)
                continue;
            if (dev.isAsio && dev.name.toLowerCase().contains("realtek"))
                continue;
            const juce::String indepErr = tryFallbackIndependentInput(dev.id.isNotEmpty() ? dev.id : dev.name);
            if (indepErr.isEmpty())
                return {};
        }
       #endif
        const juce::String btErr = "Bluetooth output kept at stereo A2DP (avoiding 16 kHz HFP). "
                                   "Connect or select a wired/USB microphone in Audio Settings.";
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            lastAudioInputError = btErr;
        }
        return btErr;
    }

    auto* devType = deviceManager->getCurrentDeviceTypeObject();
    if (devType == nullptr)
        return restoreSafeOutputOnly(prevSetup, "No audio driver type available", true);

    const bool isAsioDeviceType = devType->getTypeName().equalsIgnoreCase("ASIO");

    auto tryDuplexSetup = [&](const juce::String& inputDevName, int numInCh, bool autoRate) -> juce::String
    {
        auto duplexSetup = prevSetup;
        duplexSetup.inputDeviceName = inputDevName;
        duplexSetup.useDefaultInputChannels = false;
        duplexSetup.inputChannels.clear();
        duplexSetup.inputChannels.setRange(0, juce::jlimit(1, 16, numInCh), true);
        if (duplexSetup.outputChannels.countNumberOfSetBits() == 0)
        {
            duplexSetup.useDefaultOutputChannels = false;
            duplexSetup.outputChannels.setRange(0, 2, true);
        }
        if (autoRate)
        {
            duplexSetup.sampleRate = 0.0;
            duplexSetup.bufferSize = 0;
        }

        const juce::String err = deviceManager->setAudioDeviceSetup(duplexSetup, true);
        if (err.isNotEmpty())
            return err;

        auto* dev = deviceManager->getCurrentAudioDevice();
        if (dev == nullptr
            || dev->getActiveInputChannels().countNumberOfSetBits() < 1
            || dev->getActiveOutputChannels().countNumberOfSetBits() < 1)
        {
            return "Audio device opened without active input and output channels";
        }
        return {};
    };

    // 4. Native ASIO main device path: open input channels on the active ASIO interface directly
    //    (NEVER run WASAPI capture probes against an ASIO driver!).
    if (isAsioDeviceType)
    {
        auto* curDev = deviceManager->getCurrentAudioDevice();
        const juce::String asioDevName = prevSetup.outputDeviceName.isNotEmpty()
            ? prevSetup.outputDeviceName
            : (curDev != nullptr ? curDev->getName() : juce::String());
        const int availAsioIn = (curDev != nullptr) ? curDev->getInputChannelNames().size() : 0;
        const int desiredAsioIn = juce::jlimit(reqInputs, 16,
            (availAsioIn > 0) ? availAsioIn : juce::jmax(reqInputs, 2));

        juce::String asioErr;
        if (asioDevName.isNotEmpty())
        {
            asioErr = tryDuplexSetup(asioDevName, desiredAsioIn, false);
            if (asioErr.isNotEmpty() && desiredAsioIn != reqInputs)
                asioErr = tryDuplexSetup(asioDevName, reqInputs, false);
        }
        else
        {
            asioErr = "No ASIO device selected";
        }

        auto* reopened = deviceManager->getCurrentAudioDevice();
        if (asioErr.isEmpty() && reopened != nullptr
            && reopened->getActiveInputChannels().countNumberOfSetBits() >= 1)
        {
            currentSampleRate = reopened->getCurrentSampleRate();
            currentBufferSize = reopened->getCurrentBufferSizeSamples();
            cachedInputLatencySamples.store(juce::jmax(0, reopened->getInputLatencyInSamples()));
            cachedOutputLatencySamples.store(juce::jmax(0, reopened->getOutputLatencyInSamples()));
            {
                const juce::ScopedLock sl(audioInputStatusLock);
                lastAudioInputError.clear();
            }
            DBG("AudioEngine::ensureAudioInputOpen: ASIO duplex active on " << reopened->getName()
                << " (" << reopened->getActiveInputChannels().countNumberOfSetBits() << " in / "
                << reopened->getActiveOutputChannels().countNumberOfSetBits() << " out)");
            return {};
        }

        // If main ASIO output device has no inputs, fall back to any live independent capture device
       #if JUCE_WINDOWS
        const auto indepDevices = getAvailableIndependentInputDevices();
        for (const auto& dev : indepDevices)
        {
            if (dev.isBluetoothHint)
                continue;
            if (dev.isAsio && dev.name.toLowerCase().contains("realtek"))
                continue;
            const juce::String indepErr = tryFallbackIndependentInput(dev.id.isNotEmpty() ? dev.id : dev.name);
            if (indepErr.isEmpty())
                return {};
            asioErr = indepErr;
        }
       #endif

        return restoreSafeOutputOnly(prevSetup, asioErr.isNotEmpty() ? asioErr : "ASIO input unavailable", true);
    }

    devType->scanForDevices();
    const auto inputDevices = devType->getDeviceNames(true);
    if (inputDevices.isEmpty())
    {
       #if JUCE_WINDOWS
        // Even when no WASAPI capture endpoint is active (e.g. Tascam Portacapture X8 using ASIO-only driver),
        // check for live Windows ASIO capture interfaces via IndependentAudioInput!
        const auto indepDevices = getAvailableIndependentInputDevices();
        for (const auto& dev : indepDevices)
        {
            if (dev.isBluetoothHint)
                continue;
            // Never auto-probe onboard Realtek ASIO while a WASAPI output is running
            // (its init can disrupt active WASAPI streams; users can still pick it manually in Audio Settings).
            if (dev.isAsio && dev.name.toLowerCase().contains("realtek"))
                continue;
            const juce::String indepErr = tryFallbackIndependentInput(dev.id.isNotEmpty() ? dev.id : dev.name);
            if (indepErr.isEmpty())
                return {};
        }
       #endif
        return restoreSafeOutputOnly(prevSetup, "No microphone or line-in device detected", true);
    }

    // Helper: detect if capture endpoint belongs to the same hardware audio interface as output
    auto isSameHardwareInterface = [](const juce::String& outName, const juce::String& inName) -> bool
    {
        const int openParen = outName.lastIndexOfChar('(');
        if (openParen < 0)
            return false;
        const auto ifaceSuffix = outName.substring(openParen).trim();
        return ifaceSuffix.length() >= 4 && inName.endsWithIgnoreCase(ifaceSuffix);
    };

    // Build ordered candidate input devices:
    //   1. Same hardware interface as active output (e.g. Speakers (2- Focusrite USB Audio)
    //      -> Analogue 1 + 2 (2- Focusrite USB Audio)) so "Same as Output" truly picks the
    //      matching interface FIRST instead of an unrelated/unplugged OS default mic!
    //   2. Existing selection
    //   3. OS default capture device
    //   4. First available capture device
    juce::StringArray candidates;
    auto addCandidate = [&](const juce::String& name)
    {
        if (name.isNotEmpty() && inputDevices.contains(name) && !candidates.contains(name))
            candidates.add(name);
    };

    for (const auto& inName : inputDevices)
    {
        if (isSameHardwareInterface(prevSetup.outputDeviceName, inName))
            addCandidate(inName);
    }
    addCandidate(prevSetup.inputDeviceName);
    const int defaultInIdx = devType->getDefaultDeviceIndex(true);
    if (defaultInIdx >= 0 && defaultInIdx < inputDevices.size())
        addCandidate(inputDevices[defaultInIdx]);
    addCandidate(inputDevices[0]);

    juce::String lastErr;
    bool opened = false;
    juce::StringArray responsiveCrossDeviceCandidates;

    for (const auto& candidate : candidates)
    {
       #if JUCE_WINDOWS
        const juce::String cacheKey = candidate.toLowerCase();
        const juce::int64 nowMs = juce::Time::currentTimeMillis();
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            auto it = failedWasapiProbeCache.find(cacheKey);
            if (it != failedWasapiProbeCache.end())
            {
                const juce::int64 elapsed = nowMs - it->second.first;
                if (elapsed >= 0 && elapsed < kAudioInputProbeCooldownMs)
                {
                    const int waitSec = juce::jmax(1, (int)((kAudioInputProbeCooldownMs - elapsed + 999) / 1000));
                    lastErr = it->second.second + " (cooldown " + juce::String(waitSec) + "s; retry via Audio Settings)";
                    continue;
                }
                failedWasapiProbeCache.erase(it);
            }
        }

        // Bounded driver health probe BEFORE touching AudioDeviceManager so a stalled
        // Windows capture driver never freezes the UI thread or interrupts (0, 2) output.
        const juce::String probeErr = probeWindowsWasapiCaptureResponsive(candidate, 1500);
        if (probeErr.isNotEmpty())
        {
            {
                const juce::ScopedLock sl(audioInputStatusLock);
                failedWasapiProbeCache[cacheKey] = { juce::Time::currentTimeMillis(), probeErr };
            }
            lastErr = probeErr;
            continue;
        }
        else
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            failedWasapiProbeCache.erase(cacheKey);
        }
       #endif

        const bool sameInterface = isSameHardwareInterface(prevSetup.outputDeviceName, candidate);
        if (!sameInterface)
            responsiveCrossDeviceCandidates.addIfNotAlreadyThere(candidate);

        // Open at least stereo (2 ch) first so both In 1 and In 2 of interfaces like Focusrite
        // Analogue 1 + 2 are immediately active and metered; fall back to mono if 2 ch fails.
        const int preferredInCh = juce::jmax(reqInputs, 2);
        lastErr = tryDuplexSetup(candidate, preferredInCh, false);
        if (lastErr.isEmpty()) { opened = true; break; }

        if (reqInputs < preferredInCh)
        {
            lastErr = tryDuplexSetup(candidate, reqInputs, false);
            if (lastErr.isEmpty()) { opened = true; break; }
        }

        if (sameInterface)
        {
            // Safe to renegotiate sample rate only when input and output share the same hardware interface
            lastErr = tryDuplexSetup(candidate, preferredInCh, true);
            if (lastErr.isEmpty()) { opened = true; break; }
        }
        else
        {
            // Cross-device duplex failed (typically sample-rate mismatch, e.g. Focusrite 48 kHz +
            // Tascam Portacapture X8 96 kHz): restore safe (0, 2) output and immediately fall back
            // to Independent Cross-Sample-Rate Capture at the input device's native mix format!
            restoreSafeOutputOnly(prevSetup, lastErr, false);
            const juce::String indepErr = independentAudioInput.start(
                candidate, IndependentAudioInput::kDefaultStartupTimeoutMs);
            if (indepErr.isEmpty())
            {
                const double destSr = (currentSampleRate > 0.0) ? currentSampleRate : 48000.0;
                cachedInputLatencySamples.store(independentAudioInput.getEstimatedInputLatencySamples(destSr));
                {
                    const juce::ScopedLock sl(audioInputStatusLock);
                    lastAudioInputError.clear();
                }
                DBG("AudioEngine::ensureAudioInputOpen: Cross-device independent input active on "
                    << independentAudioInput.getActiveDeviceName() << " ("
                    << independentAudioInput.getNativeSampleRate() << " Hz -> " << destSr << " Hz)");
                notifyListeners([](Listener* l) { l->audioDeviceChanged(); });
                return {};
            }
            lastErr = indepErr;
        }
    }

    auto* newDevice = deviceManager->getCurrentAudioDevice();
    if (!opened || newDevice == nullptr)
    {
        // Final fallback: restore safe (0, 2) output and try Independent Capture (WASAPI or ASIO)
        restoreSafeOutputOnly(prevSetup,
                              lastErr.isNotEmpty() ? lastErr : "Input device could not start in duplex mode",
                              false);

       #if JUCE_WINDOWS
        for (const auto& candidate : candidates)
        {
            const juce::String cacheKey = candidate.toLowerCase();
            bool inCooldown = false;
            {
                const juce::ScopedLock sl(audioInputStatusLock);
                auto it = failedWasapiProbeCache.find(cacheKey);
                if (it != failedWasapiProbeCache.end()
                    && (juce::Time::currentTimeMillis() - it->second.first) < kAudioInputProbeCooldownMs)
                {
                    inCooldown = true;
                }
            }
            if (inCooldown)
                continue;

            const juce::String indepErr = independentAudioInput.start(
                candidate, IndependentAudioInput::kDefaultStartupTimeoutMs);
            if (indepErr.isEmpty())
            {
                const double destSr = (currentSampleRate > 0.0) ? currentSampleRate : 48000.0;
                cachedInputLatencySamples.store(independentAudioInput.getEstimatedInputLatencySamples(destSr));
                {
                    const juce::ScopedLock sl(audioInputStatusLock);
                    lastAudioInputError.clear();
                }
                notifyListeners([](Listener* l) { l->audioDeviceChanged(); });
                return {};
            }
            lastErr = indepErr;
        }

        // Also check live independent ASIO capture interfaces (e.g. Portacapture X8)
        const auto indepDevices = getAvailableIndependentInputDevices();
        for (const auto& dev : indepDevices)
        {
            if (!dev.isAsio || dev.isBluetoothHint || dev.name.toLowerCase().contains("realtek"))
                continue;
            const juce::String indepErr = tryFallbackIndependentInput(dev.id.isNotEmpty() ? dev.id : dev.name);
            if (indepErr.isEmpty())
                return {};
            lastErr = indepErr;
        }
       #endif

        return restoreSafeOutputOnly(prevSetup,
                                     lastErr.isNotEmpty() ? lastErr : "Input device could not start in duplex mode",
                                     true);
    }

    currentSampleRate = newDevice->getCurrentSampleRate();
    currentBufferSize = newDevice->getCurrentBufferSizeSamples();
    cachedInputLatencySamples.store(juce::jmax(0, newDevice->getInputLatencyInSamples()));
    cachedOutputLatencySamples.store(juce::jmax(0, newDevice->getOutputLatencyInSamples()));

    independentAudioInput.clearLastError();
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        lastAudioInputError.clear();
    }

    DBG("AudioEngine::ensureAudioInputOpen: Full-duplex active on " << newDevice->getName()
        << " (" << newDevice->getActiveInputChannels().countNumberOfSetBits() << " in / "
        << newDevice->getActiveOutputChannels().countNumberOfSetBits() << " out)");
    return {};
}

juce::StringArray AudioEngine::getAvailableInputChannelNames() const
{
    if (independentAudioInput.isActive())
        return independentAudioInput.getChannelNames();

    if (deviceManager == nullptr)
        return {};

    if (auto* device = deviceManager->getCurrentAudioDevice())
    {
        auto names = device->getInputChannelNames();
        if (!names.isEmpty())
            return names;
    }

    return {};
}

int AudioEngine::getInputLatencySamples() const
{
    const int sim = simulatedInputLatencySamples.load(std::memory_order_relaxed);
    if (sim >= 0)
        return sim;

    if (independentAudioInput.isActive())
    {
        const double destSr = (currentSampleRate > 0.0) ? currentSampleRate : 48000.0;
        return independentAudioInput.getEstimatedInputLatencySamples(destSr);
    }

    if (deviceManager != nullptr)
    {
        if (auto* device = deviceManager->getCurrentAudioDevice())
            return juce::jmax(0, device->getInputLatencyInSamples());
    }
    return cachedInputLatencySamples.load(std::memory_order_relaxed);
}

int AudioEngine::getOutputLatencySamples() const
{
    const int sim = simulatedOutputLatencySamples.load(std::memory_order_relaxed);
    if (sim >= 0)
        return sim;

    if (deviceManager != nullptr)
    {
        if (auto* device = deviceManager->getCurrentAudioDevice())
            return juce::jmax(0, device->getOutputLatencyInSamples());
    }
    return cachedOutputLatencySamples.load(std::memory_order_relaxed);
}

double AudioEngine::getRoundTripLatencyMs() const
{
    const double sr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const int totalSamples = getInputLatencySamples() + getOutputLatencySamples();
    return (static_cast<double>(totalSamples) / sr) * 1000.0;
}

juce::String AudioEngine::getLastAudioInputError() const
{
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        if (lastAudioInputError.isNotEmpty())
            return lastAudioInputError;
    }
    return independentAudioInput.getLastError();
}

void AudioEngine::setSimulatedLatencyForTesting(int inputSamples, int outputSamples)
{
    simulatedInputLatencySamples.store(inputSamples, std::memory_order_relaxed);
    simulatedOutputLatencySamples.store(outputSamples, std::memory_order_relaxed);
}

void AudioEngine::setLiveRecordLatencyOverrideForTest(double seconds) noexcept
{
    if (seconds < 0.0 || !std::isfinite(seconds))
        liveRecordLatencyOverrideSeconds.store(-1.0, std::memory_order_release);
    else
        liveRecordLatencyOverrideSeconds.store(seconds, std::memory_order_release);
}

double AudioEngine::getLiveRecordLatencyCompensationSeconds() const noexcept
{
    const double overrideSec = liveRecordLatencyOverrideSeconds.load(std::memory_order_acquire);
    if (overrideSec >= 0.0)
        return overrideSec;
    return juce::jlimit(0.0, 0.08, liveOutputLatencySeconds.load(std::memory_order_acquire));
}

double AudioEngine::getLiveRecordBeatPosition() const noexcept
{
    const double compensationSec = isPlaying() ? getLiveRecordLatencyCompensationSeconds() : 0.0;
    const double posSec = getPlaybackPosition() - compensationSec;
    const double bpm = juce::jmax(30.0, getNativeBpm());
    return juce::jmax(0.0, posSec * (bpm / 60.0));
}

bool AudioEngine::hasPlayableContent() const
{
    return audioFileLoaded.load()
        || midiPlayer.hasMidiLoaded()
        || audioTrackEngine.hasAnyClips()
        || audioTrackEngine.hasAnyArmedTrack()
        || audioRecordingActive.load();
}

bool AudioEngine::startAudioRecording(const juce::File& recordingsDir)
{
    if (audioRecordingActive.load())
        return true;

    if (!audioTrackEngine.hasAnyArmedTrack())
        return false;

    // When running against live audio hardware, activate duplex input on demand
    // with enough channels to cover the highest armed track's mono/stereo input routing
    if (initialised.load())
    {
        const int requiredInCh = audioTrackEngine.getRequiredInputChannelsForArmedTracks();
        const auto err = ensureAudioInputOpen(requiredInCh);
        if (err.isNotEmpty())
            return false;
    }

    const double sr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const double bpm = juce::jlimit(30.0, 300.0, nativeAudioBpm.load() > 0.0 ? nativeAudioBpm.load() : 120.0);
    const double startBeats = juce::jmax(0.0, getPlaybackPosition()) * (bpm / 60.0);
    const int rtLatencySamples = getInputLatencySamples() + getOutputLatencySamples();

    if (!audioTrackEngine.startRecording(recordingsDir, startBeats, bpm, sr, rtLatencySamples))
        return false;

    // Independent of MIDI recordingArmed -- NEVER switches Master WAV into Live MIDI Mix!
    audioRecordingActive.store(true);

    if (!isPlaying())
        play();

    notifyListeners([](Listener* l) {
        l->audioRecordingStateChanged(true);
    });
    return true;
}

std::vector<std::pair<int, AudioClipData>> AudioEngine::stopAudioRecording(bool autoAddClips)
{
    const bool wasRecording = audioRecordingActive.exchange(false);
    auto clips = audioTrackEngine.finishRecording(autoAddClips);

    if (wasRecording)
    {
        notifyListeners([](Listener* l) {
            l->audioRecordingStateChanged(false);
        });
    }
    return clips;
}

//==============================================================================
// Transport Controls
//==============================================================================

void AudioEngine::play()
{
    DBG("AudioEngine::play() called");
    DBG("  initialised: " << (initialised.load() ? "YES" : "NO"));
    DBG("  hasMidiLoaded: " << (midiPlayer.hasMidiLoaded() ? "YES" : "NO"));
    DBG("  hasAudioFileLoaded: " << (audioFileLoaded.load() ? "YES" : "NO"));
    DBG("  hasAudioClips: " << (audioTrackEngine.hasAnyClips() ? "YES" : "NO"));
    DBG("  testToneEnabled: " << (testToneEnabled.load() ? "YES" : "NO"));
    
    if (!initialised.load() && currentSampleRate <= 0.0)
    {
        DBG("  ABORT: not initialised");
        return;
    }

    endOfStreamStopQueued.store(false, std::memory_order_release);
    eosAsyncStopPosted.store(false, std::memory_order_release);
    eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);
    declickTailPending.store(false, std::memory_order_release);
    declickCancelPending.store(true, std::memory_order_release);
    pendingLoopWrapNotify.store(false, std::memory_order_release);
    if (!isTimerRunning() && juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        startTimer(10);
    audioTrackEngine.resetClickPhase();

    const double loopStart = loopRegionStart.load();
    const double loopEnd = loopRegionEnd.load();
    const bool hasActiveLoopRegion = looping.load() && loopStart >= 0.0 && loopEnd > loopStart;
    const double overallTotalDur = getTotalDuration();
        
    if (isUsingAudioFilePlayback())
    {
        const double wavLen = audioTransportSource.getLengthInSeconds();
        const double curPos = getPlaybackPosition();

        if (hasActiveLoopRegion && (curPos < loopStart - 0.01 || curPos >= loopEnd - 0.01))
        {
            usingFreeRunningClock.store(false);
            freeRunningPositionSeconds.store(loopStart);
            audioTransportSource.setPosition(juce::jmin(loopStart, wavLen));
            audioResamplingSource.flushBuffers();
            midiPlayer.setPosition(loopStart);
            audioTransportSource.start();
        }
        else if (!audioRecordingActive.load() && overallTotalDur > 0.0 && curPos >= overallTotalDur - 0.05)
        {
            usingFreeRunningClock.store(false);
            freeRunningPositionSeconds.store(0.0);
            audioTransportSource.setPosition(0.0);
            audioResamplingSource.flushBuffers();
            midiPlayer.setPosition(0.0);
            audioTransportSource.start();
        }
        else if (curPos >= wavLen - 0.01 && (audioRecordingActive.load() || overallTotalDur > wavLen + 0.02))
        {
            // Playhead is past Master WAV end while Audio Clips or live recording continue
            usingFreeRunningClock.store(true);
            freeRunningPositionSeconds.store(curPos);
        }
        else
        {
            usingFreeRunningClock.store(false);
            if (wavLen > 0.0 && audioTransportSource.hasStreamFinished() && curPos < wavLen - 0.05)
            {
                audioTransportSource.setPosition(curPos);
                audioResamplingSource.flushBuffers();
            }
            freeRunningPositionSeconds.store(audioTransportSource.getCurrentPosition());
            audioTransportSource.start();
        }
    }
    else
    {
        if (!midiPlayer.hasMidiLoaded() && recordingArmed.load())
            ensureBlankMidiSeededForRecording();

        if (midiPlayer.hasMidiLoaded())
        {
            if (defaultGmSf2Loading.load() || pendingGmPresetApplication.load())
                applyDefaultGmPresetsForLoadedMidi(true, true);

            const double midiLen = midiPlayer.getTotalDuration();
            const double curPos = getPlaybackPosition();
            if (hasActiveLoopRegion && (curPos < loopStart - 0.01 || curPos >= loopEnd - 0.01))
            {
                usingFreeRunningClock.store(false);
                freeRunningPositionSeconds.store(loopStart);
                midiPlayer.setPosition(loopStart);
                if (audioFileLoaded.load())
                    audioTransportSource.setPosition(loopStart);
                midiPlayer.setPlaying(true);
            }
            else if (!recordingArmed.load() && !audioRecordingActive.load()
                     && overallTotalDur > 0.0 && curPos >= overallTotalDur - 0.05)
            {
                usingFreeRunningClock.store(false);
                freeRunningPositionSeconds.store(0.0);
                midiPlayer.setPosition(0.0);
                if (audioFileLoaded.load())
                    audioTransportSource.setPosition(0.0);
                midiPlayer.setPlaying(true);
            }
            else if (curPos >= midiLen - 0.01 && (audioRecordingActive.load() || overallTotalDur > midiLen + 0.02))
            {
                usingFreeRunningClock.store(true);
                freeRunningPositionSeconds.store(curPos);
            }
            else
            {
                usingFreeRunningClock.store(false);
                freeRunningPositionSeconds.store(midiPlayer.getPosition());
                midiPlayer.setPlaying(true);
            }
        }
        else
        {
            // Audio-only free-running sample-accurate transport clock
            usingFreeRunningClock.store(true);
            const double curPos = freeRunningPositionSeconds.load();
            if (hasActiveLoopRegion && (curPos < loopStart - 0.01 || curPos >= loopEnd - 0.01))
                freeRunningPositionSeconds.store(loopStart);
            else if (!audioRecordingActive.load() && !recordingArmed.load()
                     && overallTotalDur > 0.0 && curPos >= overallTotalDur - 0.05)
                freeRunningPositionSeconds.store(0.0);
        }
    }

    setTransportState(TransportState::Starting);
    setTransportState(TransportState::Playing);
    DBG("  Transport state set to Playing");
}

void AudioEngine::pause()
{
    if (!initialised.load() && currentSampleRate <= 0.0)
        return;
        
    const auto state = transportState.load();
    if (state == TransportState::Playing || state == TransportState::Starting)
    {
        const int prevEos = eosFadeState.load(std::memory_order_acquire);

        if (prevEos != static_cast<int>(EosFadeState::MutedWaitingForStop))
        {
            declickCancelPending.store(false, std::memory_order_release);
            declickTailPending.store(true, std::memory_order_release);
        }

        transportStoppedSinceLastBlock.store(true, std::memory_order_release);
        seekOrLoopDeclickPending.store(false, std::memory_order_release);
        setTransportState(TransportState::Pausing);
        freeRunningPositionSeconds.store(getPlaybackPosition());
        if (audioFileLoaded.load())
        {
            audioTransportSource.stop();
            audioResamplingSource.flushBuffers();
        }
        midiPlayer.setPlaying(false);
        allTracksNotesOff(false);
        masterBusDspResetPending.store(true, std::memory_order_release);
        setTransportState(TransportState::Paused);

        eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);
        endOfStreamStopQueued.store(false, std::memory_order_release);
        eosAsyncStopPosted.store(false, std::memory_order_release);
    }
}

void AudioEngine::stop()
{
    if (!initialised.load() && currentSampleRate <= 0.0)
        return;

    const auto currentState = transportState.load();
    const bool wasPlayingOrStarting = (currentState == TransportState::Playing
                                       || currentState == TransportState::Starting);
    // Keep eosFadeState latched (e.g. MutedWaitingForStop) until transport teardown
    // completes and TransportState::Stopped is published so the audio thread can never
    // leak a raw block during rewind and hard-cut to zero.
    const int prevEos = eosFadeState.load(std::memory_order_acquire);
    const bool hadNonZeroPos = getPlaybackPosition() > 0.001;

    if (audioRecordingActive.load())
        stopAudioRecording(true);

    if (currentState != TransportState::Stopped || hadNonZeroPos)
    {
        if (wasPlayingOrStarting
            && prevEos != static_cast<int>(EosFadeState::MutedWaitingForStop))
        {
            declickCancelPending.store(false, std::memory_order_release);
            declickTailPending.store(true, std::memory_order_release);
        }

        transportStoppedSinceLastBlock.store(true, std::memory_order_release);
        seekOrLoopDeclickPending.store(false, std::memory_order_release);
        masterWavSoloGateResetRequested.store(true, std::memory_order_release);
        masterSmoothersResetRequested.store(true, std::memory_order_release);
        roomPolishResetRequested.store(true, std::memory_order_release);

        if (currentState != TransportState::Stopped)
            setTransportState(TransportState::Stopping);

        // Stop any always-on sources (e.g., test tone)
        setTestToneEnabled(false);

        // Stop audio & MIDI playback, flush resampler tail, and rewind to start
        audioTransportSource.stop();
        audioTransportSource.setPosition(0.0);
        audioResamplingSource.flushBuffers();
        midiPlayer.setPlaying(false);
        midiPlayer.setPosition(0.0);
        freeRunningPositionSeconds.store(0.0);
        usingFreeRunningClock.store(false);
        audioTrackEngine.resetClickPhase();
        audioTrackEngine.requestAllTrackDspReset();
        masterBusDspResetPending.store(true, std::memory_order_release);

        // Immediately silence any sustaining track voices and MPC pads
        allTracksNotesOff(false);
        {
            const juce::ScopedLock sl(tracksLock);
            for (auto& track : tracks)
            {
                if (track)
                    track->snapSmoothersOnNextBlock();
            }
        }
        clearAllTrackSynthAuditionState();
        allMpcPadSamplersNotesOff();
        mpcNoteRepeatEngine.clearAllHeldPads();
        {
            const juce::ScopedLock sl(tracksLock);
            activeMpcPadTrackNotes.fill(-1);
            activeMpcPadTrackIndices.fill(-1);
            activeMpcPadSourceIndices.fill(-1);
            activeMpcPadSamplerTracks.fill(-1);
            lastMpcPadTrackNotes.fill(-1);
            lastMpcPadTrackIndices.fill(-1);
            lastMpcPadSourceIndices.fill(-1);
            for (auto& tok : activeMpcPadAutoReleaseTokens)
                ++tok;
        }

        // Reset test tone
        testTonePhase = 0.0;

        setTransportState(TransportState::Stopped);

        // Only clear EOS latch flags AFTER TransportState::Stopped is published
        eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);
        endOfStreamStopQueued.store(false, std::memory_order_release);
        eosAsyncStopPosted.store(false, std::memory_order_release);
        pendingLoopWrapNotify.store(false, std::memory_order_release);

        notifyListeners([](Listener* l) {
            l->playbackPositionChanged(0.0);
        });
    }
    else
    {
        eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);
        endOfStreamStopQueued.store(false, std::memory_order_release);
        eosAsyncStopPosted.store(false, std::memory_order_release);
        pendingLoopWrapNotify.store(false, std::memory_order_release);
    }
}

void AudioEngine::allTracksNotesOff(bool allowTailOff)
{
    const juce::ScopedLock sl(tracksLock);
    for (auto& track : tracks)
    {
        if (track)
            track->allNotesOff(allowTailOff);
    }
}

void AudioEngine::setTransportState(TransportState newState)
{
    if (transportState.load() != newState)
    {
        transportState = newState;
        const bool nowPlaying = (newState == TransportState::Playing || newState == TransportState::Starting);
        mpcController.setTransportPlaying(nowPlaying);
        
        // Notify listeners on message thread
        notifyListeners([newState](Listener* l) {
            l->transportStateChanged(newState);
        });
    }
}

//==============================================================================
// Test Tone
//==============================================================================

void AudioEngine::setTestToneEnabled(bool shouldBeEnabled)
{
    testToneEnabled = shouldBeEnabled;
    
    if (shouldBeEnabled)
    {
        testTonePhase = 0.0;
        DBG("AudioEngine: Test tone enabled (440 Hz)");
    }
    else
    {
        DBG("AudioEngine: Test tone disabled");
    }
}

void AudioEngine::ensureBlankMidiSeededForRecording()
{
    if (midiPlayer.hasMidiLoaded())
        return;

    // Seed a minimal empty tempo-bearing MIDI sequence so Play + Rec / Overdub runs freely on blank tracks
    juce::MidiFile blankMidi;
    blankMidi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence seq;
    const double bpm = juce::jlimit(30.0, 300.0, nativeAudioBpm.load());
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(juce::jmax(1, (int)std::round(60000000.0 / bpm))), 0.0);
    blankMidi.addTrack(seq);
    midiPlayer.setMidiData(blankMidi);
}

void AudioEngine::setRecordingArmed(bool armed)
{
    recordingArmed.store(armed);
    midiPlayer.setExtendBeyondEnd(armed);

    if (armed)
    {
        // When a Master WAV is loaded alongside MIDI, switch to Live Tracks Mix so
        // overdubbing / recording live TrackNote & Note Repeat hits is always audible
        // alongside previously recorded tracks.
        if (audioFileLoaded.load() && midiPlayer.hasMidiLoaded() && !preferLiveTracksMix.load())
            setPreferLiveTracksMix(true);

        if (!isUsingAudioFilePlayback())
        {
            const bool seededNow = !midiPlayer.hasMidiLoaded();
            ensureBlankMidiSeededForRecording();
            if (isPlaying() && (seededNow || !midiPlayer.isPlaying()))
                midiPlayer.setPlaying(true);
        }
    }
}

void AudioEngine::setLooping(bool shouldLoop)
{
    looping = shouldLoop;
    DBG("AudioEngine: Looping " << (shouldLoop ? "enabled" : "disabled"));

    if (shouldLoop && isPlaying())
    {
        const double loopStart = loopRegionStart.load();
        const double loopEnd = loopRegionEnd.load();
        if (loopStart >= 0.0 && loopEnd > loopStart)
        {
            const double curPos = getPlaybackPosition();
            if (curPos < loopStart - 0.01 || curPos >= loopEnd - 0.01)
                setPlaybackPosition(loopStart);
        }
    }
}

void AudioEngine::setPreferLiveTracksMix(bool preferLive)
{
    if (preferLiveTracksMix.load() == preferLive)
        return;

    const double pos = getPlaybackPosition();
    const bool wasPlaying = isPlaying();

    // Align both playback sources BEFORE flipping preferLiveTracksMix so the audio thread
    // never renders a stale block from position 0.0 during the handoff.
    if (preferLive)
    {
        // If FluidR3_GM.sf2 was still preloading in the background during song load,
        // wait briefly and finish applying GM presets before starting Live Mix playback.
        if (midiPlayer.hasMidiLoaded() && (defaultGmSf2Loading.load() || pendingGmPresetApplication.load()))
            applyDefaultGmPresetsForLoadedMidi(true, true);

        if (midiPlayer.hasMidiLoaded())
            midiPlayer.setPlaying(false);

        allTracksNotesOff(false);
        {
            const juce::ScopedLock sl(tracksLock);
            for (auto& track : tracks)
            {
                if (track)
                    track->snapSmoothersOnNextBlock();
            }
        }

        if (midiPlayer.hasMidiLoaded())
        {
            const double midiLen = midiPlayer.getTotalDuration();
            const bool pastMidiEnd = (!recordingArmed.load() && midiLen <= 0.0)
                                  || (midiLen > 0.0 && pos >= midiLen - 0.005);

            if (pos > 1e-6)
            {
                if (wasPlaying && !pastMidiEnd)
                    midiPlayer.seekWithStateChase(pos);
                else
                    midiPlayer.chaseControllersToPosition(pos);
            }
            else
            {
                midiPlayer.setPosition(0.0);
            }

            if (wasPlaying && !pastMidiEnd)
                midiPlayer.setPlaying(true);
            usingFreeRunningClock.store(pastMidiEnd);
            preferLiveTracksMix.store(true);
            audioTransportSource.stop();
        }
        else
        {
            usingFreeRunningClock.store(true);
            preferLiveTracksMix.store(true);
            audioTransportSource.stop();
        }

        if (!wasPlaying)
            masterBusDspResetPending.store(true, std::memory_order_release);
    }
    else
    {
        const bool hasWav = audioFileLoaded.load();
        bool pastWavEnd = false;
        if (hasWav)
        {
            const double wavLen = audioTransportSource.getLengthInSeconds();
            const double clampedWavPos = (wavLen > 0.0) ? juce::jmin(pos, wavLen) : pos;
            pastWavEnd = (wavLen > 0.0 && pos >= wavLen - 0.005);
            audioTransportSource.setPosition(clampedWavPos);
            audioResamplingSource.flushBuffers();
            if (wasPlaying && !pastWavEnd)
                audioTransportSource.start();
            usingFreeRunningClock.store(pastWavEnd);
        }

        preferLiveTracksMix.store(false);
        midiPlayer.setPlaying(false);
        allTracksNotesOff(false);
        {
            const juce::ScopedLock sl(tracksLock);
            for (auto& track : tracks)
            {
                if (track)
                    track->resetMeters();
            }
        }
        auxReturnMeterA.reset();
        auxReturnMeterB.reset();

        if (!wasPlaying)
            masterBusDspResetPending.store(true, std::memory_order_release);
    }

    DBG("AudioEngine: Playback source switched to "
        << (isUsingAudioFilePlayback() ? "Master WAV" : "Live Tracks Mix"));
}

void AudioEngine::setLoopRegion(double startSeconds, double endSeconds)
{
    if (startSeconds < 0 || endSeconds < 0 || endSeconds <= startSeconds)
    {
        // Clear loop region
        loopRegionStart = -1.0;
        loopRegionEnd = -1.0;
        DBG("AudioEngine: Loop region cleared");
    }
    else
    {
        loopRegionStart = startSeconds;
        loopRegionEnd = endSeconds;
        DBG("AudioEngine: Loop region set: " << startSeconds << "s - " << endSeconds << "s");
    }
}

//==============================================================================
// AudioSource & AudioIODeviceCallback Implementation
//==============================================================================

void AudioEngine::prepareToPlay(int samplesPerBlockExpected, double sampleRate)
{
    currentSampleRate = sampleRate;
    currentBufferSize = samplesPerBlockExpected;
    const double fxSr = sampleRate > 0.0 ? sampleRate : 44100.0;
    const int fxBs = juce::jmax(64, samplesPerBlockExpected > 0 ? samplesPerBlockExpected : 512);
    preparedFxSampleRate.store(fxSr, std::memory_order_release);
    preparedFxBlockSize.store(fxBs, std::memory_order_release);

    double computedLatencySec = 0.0;
    if (sampleRate > 0.0 && samplesPerBlockExpected > 0)
    {
        computedLatencySec = static_cast<double>(samplesPerBlockExpected) / sampleRate;
        if (deviceManager != nullptr)
        {
            if (auto* dev = deviceManager->getCurrentAudioDevice())
            {
                const int devOutSamples = dev->getOutputLatencyInSamples();
                if (devOutSamples > 0 && static_cast<double>(devOutSamples) / sampleRate <= 0.25)
                    computedLatencySec += static_cast<double>(devOutSamples) / sampleRate;
            }
        }
        computedLatencySec = juce::jlimit(0.0, 0.08, computedLatencySec);
    }
    liveOutputLatencySeconds.store(computedLatencySec, std::memory_order_release);

    const int scratchLen = juce::jmax(2048, samplesPerBlockExpected * 2);
    callbackInputScratch.setSize(16, scratchLen, false, true, true);
    callbackOutputScratch.setSize(2, scratchLen, false, true, true);
    midiPlayerScratch.setSize(2, scratchLen, false, true, true);
    midiTrackFxScratch.setSize(2, scratchLen, false, true, true);
    drumsBusScratch.setSize(2, scratchLen, false, true, true);
    bassBusScratch.setSize(2, scratchLen, false, true, true);
    melodicBusScratch.setSize(2, scratchLen, false, true, true);
    auxSendABuffer.setSize(2, scratchLen, false, true, true);
    auxSendBBuffer.setSize(2, scratchLen, false, true, true);
    roomPolishDryScratch.setSize(2, scratchLen, false, true, true);
    
    // Prepare MIDI player
    midiPlayer.prepareToPlay(sampleRate, samplesPerBlockExpected);

    // Prepare audio-file transport + tempo resampling wrapper
    audioTransportSource.prepareToPlay(samplesPerBlockExpected, sampleRate);
    audioResamplingSource.prepareToPlay(samplesPerBlockExpected, sampleRate);

    // Prepare linear Audio Track engine
    audioTrackEngine.prepareToPlay(sampleRate, samplesPerBlockExpected);
    
    // Prepare Mixer, Tonal Balance live bus EQ, Master Lookahead Limiter, Aux Returns & Live Mix Room Polish
    mixerGraph.prepareToPlay(sampleRate, samplesPerBlockExpected);
    tonalBalanceEQ.prepare(sampleRate, samplesPerBlockExpected);
    masterLimiter.prepare(sampleRate, juce::jmax(2048, samplesPerBlockExpected * 2));
    liveMixRoomReverb.setSampleRate(sampleRate > 0.0 ? sampleRate : 44100.0);
    liveMixRoomReverb.setParameters(getLiveMixRoomReverbParams());
    liveMixRoomReverb.reset();
    liveMixRoomReverbDirty = false;

    auxReverbProcessor.setRoomSize(auxReverbSize.load(std::memory_order_relaxed));
    auxReverbProcessor.setDamping(auxReverbDamping.load(std::memory_order_relaxed));
    auxReverbProcessor.setWetLevel(kAuxReverbUnityWetLevel);
    auxReverbProcessor.setDryLevel(0.0f);
    auxReverbProcessor.setWidth(1.0f);
    auxReverbProcessor.prepareToPlay(fxSr, scratchLen);
    auxReverbProcessor.reset();

    auxDelayProcessor.setDelayTime(auxDelayTimeMs.load(std::memory_order_relaxed));
    auxDelayProcessor.setFeedback(auxDelayFeedback.load(std::memory_order_relaxed));
    auxDelayProcessor.setWetLevel(1.0f);
    auxDelayProcessor.setDryLevel(0.0f);
    auxDelayProcessor.prepareToPlay(fxSr, scratchLen);
    auxDelayProcessor.reset();

    auxReturnADirty = false;
    auxReturnBDirty = false;
    auxReturnASilentTailSamples = 0;
    auxReturnBSilentTailSamples = 0;
    auxReturnMeterA.reset();
    auxReturnMeterB.reset();
    masterStereoMeters.reset();
    masterBusDspResetPending.store(false, std::memory_order_release);
    endOfStreamStopQueued.store(false, std::memory_order_release);
    eosAsyncStopPosted.store(false, std::memory_order_release);
    eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);
    eosFadeSamplesRemaining = 0;
    eosFadeTotalSamples = 0;
    declickTailPending.store(false, std::memory_order_release);
    declickCancelPending.store(false, std::memory_order_release);
    declickSamplesRemaining = 0;
    declickTotalSamples = 0;
    declickStartL = 0.0f;
    declickStartR = 0.0f;
    lastRenderedOutL.store(0.0f, std::memory_order_relaxed);
    lastRenderedOutR.store(0.0f, std::memory_order_relaxed);
    lastBlockRenderedAudioFile = false;
    lastBlockWasPlaying = false;
    continuousAudioTrackSec = 0.0;
    audioTrackClockValid = false;
    crossfadeInRemaining = 0;
    crossfadeInTotal = 0;
    crossfadeOutRemaining = 0;
    crossfadeOutTotal = 0;
    crossfadeStartL = 0.0f;
    crossfadeStartR = 0.0f;
    seekOrLoopDeclickPending.store(false, std::memory_order_release);
    transportStoppedSinceLastBlock.store(true, std::memory_order_release);
    masterWavSoloGateInitialized = false;
    masterWavSoloGateSampleRate = 0.0;
    masterWavSoloGateResetRequested.store(true, std::memory_order_release);
    masterSmoothersInitialized = false;
    masterSmoothersSampleRate = 0.0;
    masterSmoothersResetRequested.store(true, std::memory_order_release);
    roomPolishSmootherInitialized = false;
    roomPolishSampleRate = 0.0;
    roomPolishResetRequested.store(true, std::memory_order_release);

    // Rebuild or reset bus FX chains (drums, bass, melodic, master) at the new sample rate / block size
    for (int busIdx = 0; busIdx < kNumLiveFxBuses; ++busIdx)
    {
        if (auto curFx = getBusFxChainSnapshot(busIdx))
        {
            const bool needsRebuild = std::abs(curFx->preparedSampleRate - fxSr) > 0.5
                                      || curFx->preparedBlockSize < fxBs;
            if (needsRebuild && curFx->sourceJson.isNotEmpty())
            {
                auto rebuilt = AudioTrackEngine::buildPreparedFxChain(
                    juce::JSON::parse(curFx->exportCurrentJson()), fxSr, fxBs);
                if (auto old = swapBusFxChainSnapshot(busIdx, std::move(rebuilt)))
                    retireLiveFxChain(std::move(old));
            }
            else
            {
                curFx->reset();
            }
        }
    }
    
    // Prepare Tracks & rebuild/reset per-MIDI-track live FX chains
    {
        struct TrackFxRebuildItem
        {
            size_t index = 0;
            int trackId = -1;
            juce::String json;
        };
        std::vector<TrackFxRebuildItem> trackFxToRebuild;
        {
            const juce::ScopedLock sl(tracksLock);
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                auto& track = tracks[i];
                if (!track)
                    continue;
                track->prepareToPlay(sampleRate, samplesPerBlockExpected);
                if (auto curFx = track->getFxChainSnapshot())
                {
                    const bool needsRebuild = std::abs(curFx->preparedSampleRate - fxSr) > 0.5
                                              || curFx->preparedBlockSize < fxBs;
                    if (needsRebuild && curFx->sourceJson.isNotEmpty())
                        trackFxToRebuild.push_back({ i, track->getId(), curFx->exportCurrentJson() });
                    else
                        curFx->reset();
                }
            }
        }
        for (const auto& item : trackFxToRebuild)
        {
            auto rebuilt = AudioTrackEngine::buildPreparedFxChain(
                juce::JSON::parse(item.json), fxSr, fxBs);
            AudioTrackEngine::TrackFxChainPtr old;
            {
                const juce::ScopedLock sl(tracksLock);
                if (item.index < tracks.size()
                    && tracks[item.index]
                    && tracks[item.index]->getId() == item.trackId)
                {
                    old = tracks[item.index]->swapFxChainSnapshot(std::move(rebuilt));
                }
            }
            if (old)
                retireLiveFxChain(std::move(old));
        }
    }

    collectRetiredLiveFxChains();

    // Prepare all 16 per-track MPC 16-Pad Samplers, Chop Preview Sampler & Note Repeat Engine
    for (auto& padSampler : perTrackPadSamplers)
        padSampler.prepareToPlay(sampleRate, samplesPerBlockExpected);
    chopPreviewSampler.prepareToPlay(sampleRate, samplesPerBlockExpected);
    mpcNoteRepeatEngine.prepareToPlay(sampleRate);
    
    DBG("AudioEngine::prepareToPlay - SR: " << sampleRate << ", Block: " << samplesPerBlockExpected);
}

void AudioEngine::releaseResources()
{
    audioResamplingSource.releaseResources();
    audioTransportSource.releaseResources();
    midiPlayer.releaseResources();
    audioTrackEngine.releaseResources();
    mixerGraph.releaseResources();
    tonalBalanceEQ.reset();
    masterLimiter.reset();
    liveMixRoomReverb.reset();
    liveMixRoomReverbDirty = false;
    auxReverbProcessor.reset();
    auxDelayProcessor.reset();
    auxReturnADirty = false;
    auxReturnBDirty = false;
    auxReturnASilentTailSamples = 0;
    auxReturnBSilentTailSamples = 0;
    auxReturnMeterA.reset();
    auxReturnMeterB.reset();
    masterStereoMeters.reset();
    endOfStreamStopQueued.store(false, std::memory_order_release);
    eosAsyncStopPosted.store(false, std::memory_order_release);
    eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);
    eosFadeSamplesRemaining = 0;
    eosFadeTotalSamples = 0;
    declickTailPending.store(false, std::memory_order_release);
    declickCancelPending.store(false, std::memory_order_release);
    declickSamplesRemaining = 0;
    declickTotalSamples = 0;
    declickStartL = 0.0f;
    declickStartR = 0.0f;
    lastRenderedOutL.store(0.0f, std::memory_order_relaxed);
    lastRenderedOutR.store(0.0f, std::memory_order_relaxed);
    lastBlockRenderedAudioFile = false;
    lastBlockWasPlaying = false;
    continuousAudioTrackSec = 0.0;
    audioTrackClockValid = false;
    crossfadeInRemaining = 0;
    crossfadeInTotal = 0;
    crossfadeOutRemaining = 0;
    crossfadeOutTotal = 0;
    crossfadeStartL = 0.0f;
    crossfadeStartR = 0.0f;
    seekOrLoopDeclickPending.store(false, std::memory_order_release);
    transportStoppedSinceLastBlock.store(true, std::memory_order_release);
    masterWavSoloGateInitialized = false;
    masterWavSoloGateSampleRate = 0.0;
    masterWavSoloGateResetRequested.store(true, std::memory_order_release);
    masterSmoothersInitialized = false;
    masterSmoothersSampleRate = 0.0;
    masterSmoothersResetRequested.store(true, std::memory_order_release);
    roomPolishSmootherInitialized = false;
    roomPolishSampleRate = 0.0;
    roomPolishResetRequested.store(true, std::memory_order_release);
    resetAllLiveFxDspStates();
    collectRetiredLiveFxChains();
    for (auto& padSampler : perTrackPadSamplers)
        padSampler.releaseResources();
    chopPreviewSampler.releaseResources();
    DBG("AudioEngine::releaseResources");
}

void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    if (device == nullptr)
        return;

    const double sr = device->getCurrentSampleRate();
    const int bs = device->getCurrentBufferSizeSamples();
    cachedInputLatencySamples.store(juce::jmax(0, device->getInputLatencyInSamples()));
    cachedOutputLatencySamples.store(juce::jmax(0, device->getOutputLatencyInSamples()));

    // If main AudioDeviceManager just opened an ASIO device or enabled duplex input channels,
    // discard any suspended independent ASIO capture so JUCE owns ASIO/duplex cleanly.
    const bool isAsioMain = device->getTypeName().equalsIgnoreCase("ASIO");
    const int activeIn = device->getActiveInputChannels().countNumberOfSetBits();
    if (isAsioMain || activeIn > 0)
    {
        const juce::ScopedLock sl(audioInputStatusLock);
        if (suspendedIndepAsioId.isNotEmpty())
        {
            suspendedIndepAsioId.clear();
            selectedIndependentInputId.clear();
        }
    }

    prepareToPlay(bs, sr);
}

void AudioEngine::audioDeviceStopped()
{
    releaseResources();

    // SYNCHRONOUSLY release any active Independent ASIO capture before JUCE opens the
    // next audio device (e.g., when switching AudioDeviceManager from WASAPI to ASIO or
    // selecting the same ASIO driver in Audio Settings). If the user only changed WASAPI
    // buffer size / sample rate / speakers with 0 duplex inputs, changeListenerCallback()
    // will automatically resume suspendedIndepAsioId.
    if (!shuttingDown.load(std::memory_order_acquire)
        && !inSetIndependentInput.load(std::memory_order_acquire)
        && independentAudioInput.isUsingAsio())
    {
        const juce::String activeAsioId = independentAudioInput.getActiveDeviceId();
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            suspendedIndepAsioId = activeAsioId.isNotEmpty() ? activeAsioId : selectedIndependentInputId;
        }
        independentAudioInput.stop();
    }
}

void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                   int numInputChannels,
                                                   float* const* outputChannelData,
                                                   int numOutputChannels,
                                                   int numSamples,
                                                   const juce::AudioIODeviceCallbackContext& /*context*/)
{
    if (numSamples <= 0)
        return;

    auto clearOutputs = [&]()
    {
        if (outputChannelData == nullptr)
            return;
        for (int ch = 0; ch < numOutputChannels; ++ch)
        {
            if (outputChannelData[ch] != nullptr)
                juce::FloatVectorOperations::clear(outputChannelData[ch], numSamples);
        }
    };

    if (offlineRendering.load(std::memory_order_acquire))
    {
        clearOutputs();
        return;
    }

    activeAudioCallbacks.fetch_add(1, std::memory_order_acq_rel);
    struct CallbackCountGuard
    {
        std::atomic<int>& counter;
        ~CallbackCountGuard() { counter.fetch_sub(1, std::memory_order_release); }
    } callbackGuard { activeAudioCallbacks };

    if (offlineRendering.load(std::memory_order_acquire))
    {
        clearOutputs();
        return;
    }

    // Pull active hardware input (either Independent Cross-Device WASAPI/ASIO Capture or same-device duplex)
    // into pre-allocated callbackInputScratch and wrap an exact-channel non-owning view.
    float* activeInPtrs[16] {};
    juce::AudioBuffer<float> inputViewStorage;
    const juce::AudioBuffer<float>* inputView = nullptr;

    if (independentAudioInput.isActive())
    {
        if (callbackInputScratch.getNumChannels() < IndependentAudioInput::kMaxChannels
            || callbackInputScratch.getNumSamples() < numSamples)
        {
            callbackInputScratch.setSize(IndependentAudioInput::kMaxChannels,
                                         juce::jmax(numSamples, 1024), false, false, true);
        }
        const double destSr = (currentSampleRate > 0.0) ? currentSampleRate : 48000.0;
        const int indepCh = independentAudioInput.pullResampledBlock(callbackInputScratch, numSamples, destSr);
        if (indepCh > 0)
        {
            const int clampedCh = juce::jmin(16, indepCh);
            for (int ch = 0; ch < clampedCh; ++ch)
                activeInPtrs[ch] = callbackInputScratch.getWritePointer(ch);
            inputViewStorage.setDataToReferTo(activeInPtrs, clampedCh, juce::jmin(numSamples, callbackInputScratch.getNumSamples()));
            inputView = &inputViewStorage;
        }
        duplexInputPeak.store(0.0f, std::memory_order_relaxed);
        duplexInputRms.store(0.0f, std::memory_order_relaxed);
        duplexInputPeakChannel.store(-1, std::memory_order_relaxed);
    }
    else if (inputChannelData != nullptr && numInputChannels > 0)
    {
        const int clampedInCh = juce::jmin(16, numInputChannels);
        if (callbackInputScratch.getNumChannels() < clampedInCh || callbackInputScratch.getNumSamples() < numSamples)
            callbackInputScratch.setSize(clampedInCh, numSamples, false, false, true);

        float peak = 0.0f;
        int bestCh = -1;
        float rmsAccum = 0.0f;
        for (int ch = 0; ch < clampedInCh; ++ch)
        {
            if (inputChannelData[ch] != nullptr)
                callbackInputScratch.copyFrom(ch, 0, inputChannelData[ch], numSamples);
            else
                callbackInputScratch.clear(ch, 0, numSamples);
            activeInPtrs[ch] = callbackInputScratch.getWritePointer(ch);
            const float chPeak = callbackInputScratch.getMagnitude(ch, 0, numSamples);
            if (chPeak > peak)
            {
                peak = chPeak;
                bestCh = ch;
            }
            rmsAccum += callbackInputScratch.getRMSLevel(ch, 0, numSamples);
        }
        duplexInputPeak.store(peak, std::memory_order_relaxed);
        duplexInputRms.store(rmsAccum / static_cast<float>(clampedInCh), std::memory_order_relaxed);
        duplexInputPeakChannel.store((peak > 1e-5f) ? bestCh : -1, std::memory_order_relaxed);

        inputViewStorage.setDataToReferTo(activeInPtrs, clampedInCh, numSamples);
        inputView = &inputViewStorage;
    }
    else
    {
        duplexInputPeak.store(0.0f, std::memory_order_relaxed);
        duplexInputRms.store(0.0f, std::memory_order_relaxed);
        duplexInputPeakChannel.store(-1, std::memory_order_relaxed);
    }

    // Zero any extra output channels (> 2)
    for (int ch = 2; ch < numOutputChannels; ++ch)
    {
        if (outputChannelData != nullptr && outputChannelData[ch] != nullptr)
            juce::FloatVectorOperations::clear(outputChannelData[ch], numSamples);
    }

    // Fast path: directly wrap stereo hardware output buffers when both L & R pointers are valid
    if (outputChannelData != nullptr && numOutputChannels >= 2
        && outputChannelData[0] != nullptr && outputChannelData[1] != nullptr)
    {
        float* stereoPtrs[2] = { outputChannelData[0], outputChannelData[1] };
        juce::AudioBuffer<float> outputWrapper(stereoPtrs, 2, numSamples);
        juce::AudioSourceChannelInfo info(&outputWrapper, 0, numSamples);
        processAudioBlock(inputView, 0, info);
        return;
    }

    // Fallback for mono or sparse output channel layouts
    if (callbackOutputScratch.getNumSamples() < numSamples)
        callbackOutputScratch.setSize(2, numSamples, false, false, true);
    juce::AudioSourceChannelInfo info(&callbackOutputScratch, 0, numSamples);
    processAudioBlock(inputView, 0, info);

    if (outputChannelData != nullptr && numOutputChannels > 0)
    {
        if (numOutputChannels == 1 && outputChannelData[0] != nullptr)
        {
            const float* srcL = callbackOutputScratch.getReadPointer(0);
            const float* srcR = callbackOutputScratch.getReadPointer(1);
            float* dst = outputChannelData[0];
            for (int i = 0; i < numSamples; ++i)
                dst[i] = 0.5f * (srcL[i] + srcR[i]);
        }
        else
        {
            for (int ch = 0; ch < juce::jmin(2, numOutputChannels); ++ch)
            {
                if (outputChannelData[ch] != nullptr)
                    juce::FloatVectorOperations::copy(outputChannelData[ch],
                                                      callbackOutputScratch.getReadPointer(ch),
                                                      numSamples);
            }
        }
    }
}

void AudioEngine::getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill)
{
    processAudioBlock(nullptr, 0, bufferToFill);
}

namespace
{
thread_local bool gInVisualizationCallbackOnThisThread = false;

struct AtomicCounterScopeGuard
{
    std::atomic<int>& counter;
    explicit AtomicCounterScopeGuard(std::atomic<int>& c) noexcept : counter(c)
    {
        counter.fetch_add(1, std::memory_order_seq_cst);
    }
    ~AtomicCounterScopeGuard() noexcept
    {
        counter.fetch_sub(1, std::memory_order_release);
    }
};
} // namespace

void AudioEngine::processAudioBlock(const juce::AudioBuffer<float>* inputBuffer,
                                    int inputStartSample,
                                    const juce::AudioSourceChannelInfo& bufferToFill)
{
    AtomicCounterScopeGuard processBlockCallbackGuard(activeAudioCallbacks);
    AtomicCounterScopeGuard fastTrackReaderGuard(activeFastTrackReaders);

    // Clear the buffer first
    bufferToFill.clearActiveBufferRegion();

    // Snapshot bus FX chains once per block (O(1) SpinLock copy, zero allocations)
    auto drumsBusFx   = getBusFxChainSnapshot(kLiveFxBusDrums);
    auto bassBusFx    = getBusFxChainSnapshot(kLiveFxBusBass);
    auto melodicBusFx = getBusFxChainSnapshot(kLiveFxBusMelodic);
    auto masterBusFx  = getBusFxChainSnapshot(kLiveFxBusMaster);

    auto resetMasterAndAuxDsp = [&]() noexcept
    {
        masterLimiter.reset();
        liveMixRoomReverb.reset();
        liveMixRoomReverbDirty = false;
        roomPolishSmootherInitialized = false;
        auxReverbProcessor.reset();
        auxDelayProcessor.reset();
        auxReturnADirty = false;
        auxReturnBDirty = false;
        auxReturnASilentTailSamples = 0;
        auxReturnBSilentTailSamples = 0;
        auxReturnMeterA.reset();
        auxReturnMeterB.reset();
        if (drumsBusFx)   drumsBusFx->reset();
        if (bassBusFx)    bassBusFx->reset();
        if (melodicBusFx) melodicBusFx->reset();
        if (masterBusFx)  masterBusFx->reset();
        for (auto& slot : fastTrackSlots)
        {
            if (auto* t = slot.load(std::memory_order_seq_cst))
            {
                if (auto tfx = t->getFxChainSnapshot())
                    tfx->reset();
            }
        }
    };

    if (masterBusDspResetPending.exchange(false, std::memory_order_acq_rel))
        resetMasterAndAuxDsp();

    const bool hadActiveDeclickAtBlockStart = (declickSamplesRemaining > 0);
    if (declickCancelPending.exchange(false, std::memory_order_acq_rel))
    {
        declickSamplesRemaining = 0;
        declickTotalSamples = 0;
    }

    int curEosState = eosFadeState.load(std::memory_order_acquire);
    if (curEosState == static_cast<int>(EosFadeState::Inactive))
    {
        eosFadeSamplesRemaining = 0;
        eosFadeTotalSamples = 0;
    }
    const bool eosFadingInitial = (curEosState == static_cast<int>(EosFadeState::FadingOut));
    const bool eosMuted = (curEosState == static_cast<int>(EosFadeState::MutedWaitingForStop));
    const bool eosSuppressPlayback = eosFadingInitial || eosMuted
                                     || endOfStreamStopQueued.load(std::memory_order_acquire);
    
    const bool isTransportPlaying = transportState.load() == TransportState::Playing;
    const bool testToneOn = testToneEnabled.load();
    const bool audioRecActive = audioRecordingActive.load();
    const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
    const double ratio = playbackRateRatio.load();
    const double blockAdvanceNativeSec = (static_cast<double>(bufferToFill.numSamples) / sr) * ratio;

    auto triggerEosFadeOut = [&]() noexcept
    {
        if (!endOfStreamStopQueued.exchange(true, std::memory_order_acq_rel))
        {
            const int fadeLen = juce::jlimit(64, 4096, static_cast<int>(std::lround(sr * 0.020)));
            eosFadeTotalSamples = fadeLen;
            eosFadeSamplesRemaining = fadeLen;
            eosAsyncStopPosted.store(false, std::memory_order_release);
            eosFadeState.store(static_cast<int>(EosFadeState::FadingOut), std::memory_order_release);
            curEosState = static_cast<int>(EosFadeState::FadingOut);
        }
    };

    const bool anyAudioSolo = audioTrackEngine.hasAnySoloedTrack();
    const bool usingFreeClock = usingFreeRunningClock.load();
    const bool nowUsingAudioFile = isUsingAudioFilePlayback();

    const bool shouldRenderAudioFile = isTransportPlaying && nowUsingAudioFile && !testToneOn && !usingFreeClock && !eosSuppressPlayback;
    const bool shouldRenderMidiTrack = !shouldRenderAudioFile && isTransportPlaying && midiPlayer.hasMidiLoaded() && !testToneOn && !usingFreeClock && !eosSuppressPlayback;

    // Capture transport position BEFORE audioResamplingSource / midiPlayer / free-running clock advance it
    const double blockStartTransportSec = getPlaybackPosition();

    // Detect authoritative audio-thread mode cutover, seek/loop wrap, or mid-waveform start
    // Always consume transportStoppedSinceLastBlock unconditionally (avoid && short-circuit skipping block 0!).
    const bool stoppedSinceLastBlock = transportStoppedSinceLastBlock.exchange(false, std::memory_order_acq_rel);
    const bool wasPlayingPrevBlock = lastBlockWasPlaying && !stoppedSinceLastBlock;
    const bool modeFlippedLive = isTransportPlaying && wasPlayingPrevBlock
                              && (nowUsingAudioFile != lastBlockRenderedAudioFile)
                              && !testToneOn && !eosSuppressPlayback;
    const bool seekDeclick = isTransportPlaying
                          && seekOrLoopDeclickPending.exchange(false, std::memory_order_acq_rel)
                          && !testToneOn && !eosSuppressPlayback;
    const bool startFromMidWave = isTransportPlaying && !wasPlayingPrevBlock
                               && (blockStartTransportSec > 0.005 || hadActiveDeclickAtBlockStart)
                               && !testToneOn && !eosSuppressPlayback;

    bool checkStartFromMidWaveCrossfade = false;
    if (!isTransportPlaying || eosMuted || testToneOn)
    {
        crossfadeInRemaining = 0;
        crossfadeInTotal = 0;
        crossfadeOutRemaining = 0;
        crossfadeOutTotal = 0;
    }
    else if (modeFlippedLive)
    {
        resetMasterAndAuxDsp();
        if (nowUsingAudioFile)
            masterWavSoloGateResetRequested.store(true, std::memory_order_release);

        const int fadeSamples = juce::jlimit(64, 4096, static_cast<int>(std::lround(sr * kModeSwitchRampSeconds)));
        crossfadeInTotal = fadeSamples;
        crossfadeInRemaining = fadeSamples;
        crossfadeOutTotal = fadeSamples;
        crossfadeOutRemaining = fadeSamples;
        crossfadeStartL = lastRenderedOutL.load(std::memory_order_relaxed);
        crossfadeStartR = lastRenderedOutR.load(std::memory_order_relaxed);
    }
    else if (seekDeclick)
    {
        const int fadeSamples = juce::jlimit(64, 4096, static_cast<int>(std::lround(sr * kControlRampSeconds)));
        crossfadeInTotal = fadeSamples;
        crossfadeInRemaining = fadeSamples;
        crossfadeStartL = lastRenderedOutL.load(std::memory_order_relaxed);
        crossfadeStartR = lastRenderedOutR.load(std::memory_order_relaxed);
        if (std::abs(crossfadeStartL) > 1.0e-5f || std::abs(crossfadeStartR) > 1.0e-5f)
        {
            crossfadeOutTotal = fadeSamples;
            crossfadeOutRemaining = fadeSamples;
        }
        else
        {
            crossfadeOutTotal = 0;
            crossfadeOutRemaining = 0;
        }
    }
    else if (startFromMidWave)
    {
        checkStartFromMidWaveCrossfade = true;
    }

    // Lazy-initialize Master & Aux Return 12 ms smoothers on first block after prepareToPlay/stop
    const bool resetMasterSmoothers = masterSmoothersResetRequested.exchange(false, std::memory_order_acq_rel)
                                   || !masterSmoothersInitialized
                                   || std::abs(masterSmoothersSampleRate - sr) > 0.5;
    if (resetMasterSmoothers)
    {
        smoothedMasterGain.reset(sr, kControlRampSeconds);
        smoothedMasterGain.setCurrentAndTargetValue(masterMuted.load() ? 0.0f : masterGain.load());
        smoothedAuxReturnAGain.reset(sr, kControlRampSeconds);
        smoothedAuxReturnAGain.setCurrentAndTargetValue(
            auxReturnAMuted.load(std::memory_order_relaxed) ? 0.0f : auxReturnALevel.load(std::memory_order_relaxed));
        smoothedAuxReturnBGain.reset(sr, kControlRampSeconds);
        smoothedAuxReturnBGain.setCurrentAndTargetValue(
            auxReturnBMuted.load(std::memory_order_relaxed) ? 0.0f : auxReturnBLevel.load(std::memory_order_relaxed));
        masterSmoothersSampleRate = sr;
        masterSmoothersInitialized = true;
    }

    if (shouldRenderAudioFile)
    {
        audioResamplingSource.getNextAudioBlock(bufferToFill);

        // Smoothly gate Master WAV over 12 ms when any Audio Track is soloed while keeping transport advancing
        const float targetWavGate = anyAudioSolo ? 0.0f : 1.0f;
        const bool resetWavGate = masterWavSoloGateResetRequested.exchange(false, std::memory_order_acq_rel)
                               || !masterWavSoloGateInitialized
                               || std::abs(masterWavSoloGateSampleRate - sr) > 0.5;
        if (resetWavGate)
        {
            masterWavSoloGateGain.reset(sr, kControlRampSeconds);
            masterWavSoloGateGain.setCurrentAndTargetValue(targetWavGate);
            masterWavSoloGateSampleRate = sr;
            masterWavSoloGateInitialized = true;
        }
        else
        {
            masterWavSoloGateGain.setTargetValue(targetWavGate);
        }

        if (masterWavSoloGateGain.isSmoothing())
        {
            applySmoothedGainToBuffer(masterWavSoloGateGain,
                                      *bufferToFill.buffer,
                                      bufferToFill.startSample,
                                      bufferToFill.numSamples);
        }
        else if (masterWavSoloGateGain.getCurrentValue() <= 1.0e-6f)
        {
            bufferToFill.clearActiveBufferRegion();
        }

        if (looping.load())
        {
            const double loopStart = loopRegionStart.load();
            const double loopEnd = loopRegionEnd.load();
            const double curPos = audioTransportSource.getCurrentPosition();
            if (loopStart >= 0.0 && loopEnd > loopStart
                && (curPos < loopStart - 0.02 || curPos >= loopEnd))
            {
                audioTransportSource.setPosition(loopStart);
                audioResamplingSource.flushBuffers();
                audioTransportSource.start();
                audioTrackEngine.resetClickPhase();
                seekOrLoopDeclickPending.store(true, std::memory_order_release);
                pendingLoopWrapNotify.store(true, std::memory_order_release);
            }
        }

        const double wavPos = audioTransportSource.getCurrentPosition();
        freeRunningPositionSeconds.store(wavPos);

        if (audioTransportSource.hasStreamFinished())
        {
            const double wavLen = audioTransportSource.getLengthInSeconds();
            const double overallDur = getTotalDuration();
            if (looping.load() && !audioRecActive && overallDur <= wavLen + 0.02)
            {
                double loopStart = loopRegionStart.load();
                audioTransportSource.setPosition(loopStart >= 0.0 ? loopStart : 0.0);
                audioResamplingSource.flushBuffers();
                audioTransportSource.start();
                audioTrackEngine.resetClickPhase();
                seekOrLoopDeclickPending.store(true, std::memory_order_release);
                pendingLoopWrapNotify.store(true, std::memory_order_release);
            }
            else if (audioRecActive || overallDur > wavLen + 0.02)
            {
                // Suppress Master WAV EOS auto-stop while audio recording is active or Audio Clips extend past WAV
                freeRunningPositionSeconds.store(juce::jmax(wavLen, blockStartTransportSec + blockAdvanceNativeSec));
                usingFreeRunningClock.store(true);
            }
            else
            {
                triggerEosFadeOut();
            }
        }
    }
    else
    {
        masterWavSoloGateInitialized = false;
    }

    // MIDI playback (renders to buffer) - fallback only when no audio file is driving
    if (shouldRenderMidiTrack)
    {
        const int outCh = bufferToFill.buffer != nullptr ? bufferToFill.buffer->getNumChannels() : 0;
        const int numSamples = bufferToFill.numSamples;
        if (outCh > 0 && numSamples > 0)
        {
            if (midiPlayerScratch.getNumChannels() < outCh || midiPlayerScratch.getNumSamples() < numSamples)
                midiPlayerScratch.setSize(juce::jmax(2, outCh), juce::jmax(2048, numSamples), false, false, true);

            // Non-owning view into pre-allocated scratch (zero heap allocations on audio thread)
            juce::AudioBuffer<float> midiView(midiPlayerScratch.getArrayOfWritePointers(), outCh, numSamples);
            midiView.clear();

            midiPlayer.setPlaying(true);
            midiPlayer.renderNextBlock(midiView, numSamples);

            // Copy MIDI output to the main buffer
            for (int ch = 0; ch < outCh; ++ch)
            {
                auto* src = midiView.getReadPointer(ch);
                auto* dst = bufferToFill.buffer->getWritePointer(ch, bufferToFill.startSample);
                juce::FloatVectorOperations::copy(dst, src, numSamples);
            }
        }
        else
        {
            midiPlayer.setPlaying(true);
        }

        freeRunningPositionSeconds.store(midiPlayer.getPosition());
        
        // Check if playback finished
        if (!midiPlayer.isPlaying())
        {
            const double midiLen = midiPlayer.getTotalDuration();
            const double overallDur = getTotalDuration();
            if (looping.load() && !audioRecActive && overallDur <= midiLen + 0.02)
            {
                double loopStart = loopRegionStart.load();
                double loopEnd = loopRegionEnd.load();
                const double wrapTarget = (loopStart >= 0 && loopEnd > loopStart) ? loopStart : 0.0;
                midiPlayer.setPosition(wrapTarget);
                midiPlayer.setPlaying(true);
                freeRunningPositionSeconds.store(wrapTarget);
                audioTrackEngine.resetClickPhase();
                seekOrLoopDeclickPending.store(true, std::memory_order_release);
                pendingLoopWrapNotify.store(true, std::memory_order_release);
            }
            else if (audioRecActive || overallDur > midiLen + 0.02)
            {
                freeRunningPositionSeconds.store(juce::jmax(midiLen, blockStartTransportSec + blockAdvanceNativeSec));
                usingFreeRunningClock.store(true);
            }
            else
            {
                triggerEosFadeOut();
            }
        }
        else if (looping.load())
        {
            double loopStart = loopRegionStart.load();
            double loopEnd = loopRegionEnd.load();
            if (loopStart >= 0 && loopEnd > loopStart)
            {
                double currentPos = midiPlayer.getPosition();
                if (currentPos < loopStart - 0.02 || currentPos >= loopEnd)
                {
                    midiPlayer.setPosition(loopStart);
                    freeRunningPositionSeconds.store(loopStart);
                    audioTrackEngine.resetClickPhase();
                    seekOrLoopDeclickPending.store(true, std::memory_order_release);
                    pendingLoopWrapNotify.store(true, std::memory_order_release);
                }
            }
        }
    }

    // Free-running sample-accurate transport clock (Audio-only projects or continuation past WAV/MIDI end)
    if (!shouldRenderAudioFile && !shouldRenderMidiTrack && isTransportPlaying && !testToneOn && !eosSuppressPlayback)
    {
        usingFreeRunningClock.store(true);
        double nextPos = blockStartTransportSec + blockAdvanceNativeSec;

        if (looping.load())
        {
            const double loopStart = loopRegionStart.load();
            const double loopEnd = loopRegionEnd.load();
            if (loopStart >= 0.0 && loopEnd > loopStart)
            {
                if (nextPos < loopStart - 0.02 || nextPos >= loopEnd)
                {
                    nextPos = loopStart;
                    audioTrackEngine.resetClickPhase();
                    seekOrLoopDeclickPending.store(true, std::memory_order_release);
                    pendingLoopWrapNotify.store(true, std::memory_order_release);
                    if (isUsingAudioFilePlayback() && loopStart < audioTransportSource.getLengthInSeconds())
                    {
                        usingFreeRunningClock.store(false);
                        audioTransportSource.setPosition(loopStart);
                        audioResamplingSource.flushBuffers();
                        audioTransportSource.start();
                    }
                    else if (midiPlayer.hasMidiLoaded() && loopStart < midiPlayer.getTotalDuration())
                    {
                        usingFreeRunningClock.store(false);
                        midiPlayer.setPosition(loopStart);
                        midiPlayer.setPlaying(true);
                    }
                }
            }
            else
            {
                const double overallDur = getTotalDuration();
                if (overallDur > 0.0 && nextPos >= overallDur)
                {
                    nextPos = 0.0;
                    audioTrackEngine.resetClickPhase();
                    seekOrLoopDeclickPending.store(true, std::memory_order_release);
                    pendingLoopWrapNotify.store(true, std::memory_order_release);
                    if (isUsingAudioFilePlayback())
                    {
                        usingFreeRunningClock.store(false);
                        audioTransportSource.setPosition(0.0);
                        audioResamplingSource.flushBuffers();
                        audioTransportSource.start();
                    }
                    else if (midiPlayer.hasMidiLoaded())
                    {
                        usingFreeRunningClock.store(false);
                        midiPlayer.setPosition(0.0);
                        midiPlayer.setPlaying(true);
                    }
                }
            }
        }
        else if (!audioRecActive && !recordingArmed.load())
        {
            const double overallDur = getTotalDuration();
            const bool auxTailActive =
                (auxReturnADirty && !auxReturnAMuted.load(std::memory_order_relaxed)
                 && auxReturnALevel.load(std::memory_order_relaxed) > 1.0e-5f)
                || (auxReturnBDirty && !auxReturnBMuted.load(std::memory_order_relaxed)
                    && auxReturnBLevel.load(std::memory_order_relaxed) > 1.0e-5f);
            const double effectiveEosDur = (auxTailActive && overallDur > 0.0)
                ? (overallDur + 2.0)
                : overallDur;
            if (overallDur > 0.0 && nextPos >= effectiveEosDur)
            {
                nextPos = overallDur;
                triggerEosFadeOut();
            }
        }

        freeRunningPositionSeconds.store(nextPos);
    }
    
    // Run sample-accurate MPC Note Repeat Engine BEFORE the tracks loop so sub-block
    // triggers & gate-offs land at exact sample offsets inside both tracks and mpcPadSampler.
    std::array<MpcRepeatBlockEvent, MpcNoteRepeatEngine::kMaxEventsPerBlock> repeatEvents;
    int numRepeatEvents = 0;
    if (currentSampleRate > 0.0 && bufferToFill.numSamples > 0)
    {
        const double nativeBpmVal = nativeAudioBpm.load();
        MpcNoteRepeatEngine::BlockClockContext repeatCtx;
        repeatCtx.sampleRate = currentSampleRate;
        repeatCtx.numSamples = bufferToFill.numSamples;
        repeatCtx.useTransportClock = shouldRenderAudioFile || shouldRenderMidiTrack || (isTransportPlaying && usingFreeRunningClock.load());
        repeatCtx.transportPosSeconds = blockStartTransportSec;
        repeatCtx.stoppedRecordAnchorBeat = juce::jmax(0.0, blockStartTransportSec) * (juce::jlimit(30.0, 300.0, nativeBpmVal > 0.0 ? nativeBpmVal : 120.0) / 60.0);
        repeatCtx.nativeBpm = nativeBpmVal;
        repeatCtx.playbackRateRatio = ratio;
        repeatCtx.fullLevelEnabled = mpcFullLevelEnabled.load();
        repeatCtx.recordEnabled = recordingArmed.load();

        numRepeatEvents = mpcNoteRepeatEngine.processBlock(repeatCtx,
                                                           repeatEvents.data(),
                                                           MpcNoteRepeatEngine::kMaxEventsPerBlock);
    }

    // Dispatch TrackNote repeat events (and cross-pad chokes) into tracks BEFORE track rendering
    if (numRepeatEvents > 0 && !shouldRenderAudioFile)
    {
        const juce::ScopedLock sl(tracksLock);
        for (int e = 0; e < numRepeatEvents; ++e)
        {
            const auto& ev = repeatEvents[(size_t)e];
            if (ev.isNoteOn)
                chokeMpcTrackPadsLocked(ev.sourcePadIndex, ev.physicalPadIndex, ev.sampleOffset, !ev.isCustomSample, ev.targetTrackIndex);

            if (ev.isCustomSample)
                continue;
            if (ev.targetTrackIndex >= 0 && ev.targetTrackIndex < (int)tracks.size())
            {
                auto* track = tracks[(size_t)ev.targetTrackIndex].get();
                if (track != nullptr)
                {
                    if (ev.isNoteOn)
                    {
                        track->noteOn(ev.midiNote, ev.velocity, ev.sampleOffset);
                        if (ev.physicalPadIndex >= 0 && ev.physicalPadIndex < MpcPadSampler::numPads)
                        {
                            lastMpcPadSourceIndices[(size_t)ev.physicalPadIndex] = ev.sourcePadIndex;
                            lastMpcPadTrackIndices[(size_t)ev.physicalPadIndex] = ev.targetTrackIndex;
                            lastMpcPadTrackNotes[(size_t)ev.physicalPadIndex] = ev.midiNote;
                        }
                    }
                    else
                    {
                        track->noteOff(ev.midiNote, ev.sampleOffset);
                    }
                }
            }
        }
    }

    // Prepare pre-allocated stereo Aux Send A (Reverb) & Send B (Delay) buses for this block
    const int blockNumSamples = bufferToFill.numSamples;
    if (!testToneOn && blockNumSamples > 0)
    {
        if (auxSendABuffer.getNumChannels() < 2 || auxSendABuffer.getNumSamples() < blockNumSamples)
            auxSendABuffer.setSize(2, juce::jmax(2048, blockNumSamples), false, true, true);
        if (auxSendBBuffer.getNumChannels() < 2 || auxSendBBuffer.getNumSamples() < blockNumSamples)
            auxSendBBuffer.setSize(2, juce::jmax(2048, blockNumSamples), false, true, true);
        auxSendABuffer.clear(0, blockNumSamples);
        auxSendBBuffer.clear(0, blockNumSamples);
    }

    // Check MIDI solo state (unified with AudioTrackEngine solo)
    const bool nowEosFading = (curEosState == static_cast<int>(EosFadeState::FadingOut));
    bool anyMidiSolo = false;
    float midiVocalRmsSqSum = 0.0f;
    uint32_t padSamplersRenderedInOverlayMask = 0;
    if (!shouldRenderAudioFile && !eosMuted && !(nowEosFading && isUsingAudioFilePlayback()))
    {
        const juce::ScopedLock sl(tracksLock);
        
        for (auto& track : tracks)
            if (track->isSoloed()) { anyMidiSolo = true; break; }

        const bool anyGlobalSolo = anyMidiSolo || anyAudioSolo;
        const int numSamples = bufferToFill.numSamples;
        const int outCh = bufferToFill.buffer->getNumChannels();
        bool anyMidiAuxSendA = false;

        const bool drumsFxActive   = (drumsBusFx != nullptr && drumsBusFx->hasActiveFx());
        const bool bassFxActive    = (bassBusFx != nullptr && bassBusFx->hasActiveFx());
        const bool melodicFxActive = (melodicBusFx != nullptr && melodicBusFx->hasActiveFx());
        const bool anyBusFxActive  = drumsFxActive || bassFxActive || melodicFxActive;

        auto prepareScratchBuffer = [numSamples](juce::AudioBuffer<float>& buf)
        {
            if (buf.getNumChannels() < 2 || buf.getNumSamples() < numSamples)
                buf.setSize(2, juce::jmax(2048, numSamples), false, true, true);
            buf.clear(0, numSamples);
        };

        if (numSamples > 0)
        {
            if (drumsFxActive)   prepareScratchBuffer(drumsBusScratch);
            if (bassFxActive)    prepareScratchBuffer(bassBusScratch);
            if (melodicFxActive) prepareScratchBuffer(melodicBusScratch);
        }

        for (size_t trackIdx = 0; trackIdx < tracks.size(); ++trackIdx)
        {
            auto& track = tracks[trackIdx];
            bool isAuditionRendering = false;
            if (trackIdx < static_cast<size_t>(kMaxFastTrackSlots))
            {
                auto& audSlot = trackSynthAuditionSlots[trackIdx];
                const bool audActive = audSlot.active.load(std::memory_order_acquire);
                int audTail = audSlot.tailSamplesRemaining.load(std::memory_order_acquire);
                if (!audActive && audTail > 0)
                {
                    audTail = juce::jmax(0, audTail - numSamples);
                    if (!audSlot.active.load(std::memory_order_acquire))
                        audSlot.tailSamplesRemaining.store(audTail, std::memory_order_release);
                }
                isAuditionRendering = audActive || (audTail > 0);
            }

            const bool trackSilencedByMix = track->isMuted()
                                         || (anyGlobalSolo && !track->isSoloed() && !isAuditionRendering);
            if (trackSilencedByMix && track->isMixGateFullyClosed())
            {
                // Drain queued MIDI and silence voices so un-soloing never blasts stacked notes
                track->discardPendingMidiAndSilence();
                continue;
            }

            if (!trackSilencedByMix && track->isAuxSendAActive())
                anyMidiAuxSendA = true;

            auto trackFx = track->getFxChainSnapshot();
            const bool trackFxActive = (trackFx != nullptr && trackFx->hasActiveFx());

            // Bit-identical zero-overhead fast path when no per-track FX and no group bus FX are active
            if (!trackFxActive && !anyBusFxActive)
            {
                track->renderNextBlock(*bufferToFill.buffer, bufferToFill.startSample, numSamples,
                                       repeatEvents.data(), numRepeatEvents,
                                       testToneOn ? nullptr : &auxSendABuffer,
                                       testToneOn ? nullptr : &auxSendBBuffer,
                                       trackSilencedByMix);
                if (!trackSilencedByMix && track->isVocalTrackHint())
                {
                    const float r = track->getRmsLevel();
                    midiVocalRmsSqSum += r * r;
                }
                continue;
            }

            juce::AudioBuffer<float>* targetBusScratch = nullptr;
            if (anyBusFxActive)
            {
                const int busIdx = track->getEffectiveBusGroupIndex();
                if (busIdx == kLiveFxBusDrums && drumsFxActive)
                    targetBusScratch = &drumsBusScratch;
                else if (busIdx == kLiveFxBusBass && bassFxActive)
                    targetBusScratch = &bassBusScratch;
                else if (busIdx == kLiveFxBusMelodic && melodicFxActive)
                    targetBusScratch = &melodicBusScratch;
            }

            if (!trackFxActive)
            {
                if (targetBusScratch != nullptr)
                    track->renderNextBlock(*targetBusScratch, 0, numSamples,
                                           repeatEvents.data(), numRepeatEvents,
                                           testToneOn ? nullptr : &auxSendABuffer,
                                           testToneOn ? nullptr : &auxSendBBuffer,
                                           trackSilencedByMix);
                else
                    track->renderNextBlock(*bufferToFill.buffer, bufferToFill.startSample, numSamples,
                                           repeatEvents.data(), numRepeatEvents,
                                           testToneOn ? nullptr : &auxSendABuffer,
                                           testToneOn ? nullptr : &auxSendBBuffer,
                                           trackSilencedByMix);
            }
            else if (numSamples > 0)
            {
                prepareScratchBuffer(midiTrackFxScratch);
                track->renderNextBlock(midiTrackFxScratch, 0, numSamples,
                                       repeatEvents.data(), numRepeatEvents,
                                       nullptr, nullptr, trackSilencedByMix);
                if (trackSilencedByMix && track->isMixGateFullyClosed()
                    && midiTrackFxScratch.getMagnitude(0, 0, numSamples) <= 1.0e-7f)
                {
                    continue;
                }
                trackFx->processChunked(midiTrackFxScratch, 0, numSamples, liveFxScratchMidi);
                if (trackSilencedByMix && track->isMixGateFullyClosed())
                    track->resetMeters();
                else
                    track->updateMetersFromBuffer(midiTrackFxScratch, numSamples);

                if (!testToneOn)
                {
                    track->addSmoothedAuxSendsFromBuffer(midiTrackFxScratch, numSamples,
                                                         &auxSendABuffer, &auxSendBBuffer);
                }

                if (targetBusScratch != nullptr)
                {
                    targetBusScratch->addFrom(0, 0, midiTrackFxScratch, 0, 0, numSamples);
                    targetBusScratch->addFrom(1, 0, midiTrackFxScratch, 1, 0, numSamples);
                }
                else if (outCh >= 2)
                {
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, midiTrackFxScratch, 0, 0, numSamples);
                    bufferToFill.buffer->addFrom(1, bufferToFill.startSample, midiTrackFxScratch, 1, 0, numSamples);
                }
                else if (outCh == 1)
                {
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, midiTrackFxScratch, 0, 0, numSamples, 0.5f);
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, midiTrackFxScratch, 1, 0, numSamples, 0.5f);
                }
            }

            if (!trackSilencedByMix && track->isVocalTrackHint())
            {
                const float r = track->getRmsLevel();
                midiVocalRmsSqSum += r * r;
            }
        }

        // Process active group buses (drums, bass, melodic) and sum into master mix buffer
        if (anyBusFxActive && numSamples > 0)
        {
            auto processAndSumBus = [&](juce::AudioBuffer<float>& busBuf,
                                        const AudioTrackEngine::TrackFxChainPtr& busFx)
            {
                busFx->processChunked(busBuf, 0, numSamples, liveFxScratchMidi);
                if (outCh >= 2)
                {
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, busBuf, 0, 0, numSamples);
                    bufferToFill.buffer->addFrom(1, bufferToFill.startSample, busBuf, 1, 0, numSamples);
                }
                else if (outCh == 1)
                {
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, busBuf, 0, 0, numSamples, 0.5f);
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, busBuf, 1, 0, numSamples, 0.5f);
                }
            };

            if (drumsFxActive)
                processAndSumBus(drumsBusScratch, drumsBusFx);
            if (bassFxActive)
                processAndSumBus(bassBusScratch, bassBusFx);
            if (melodicFxActive)
                processAndSumBus(melodicBusScratch, melodicBusFx);
        }

        // Subtle Room Polish Guard: skip default room reverb when user has active reverb on master, any group bus, or Aux Send A
        const bool userReverbActive = (masterBusFx != nullptr && masterBusFx->hasActiveReverb())
                                   || (drumsBusFx != nullptr && drumsBusFx->hasActiveReverb())
                                   || (bassBusFx != nullptr && bassBusFx->hasActiveReverb())
                                   || (melodicBusFx != nullptr && melodicBusFx->hasActiveReverb())
                                   || anyMidiAuxSendA
                                   || audioTrackEngine.hasAnyActiveAuxSend(0);

        // Apply subtle zero-allocation stereo room polish ONLY to the Live Mix MIDI bus
        // with 12 ms dry/wet crossfade smoothing (never double-reverb Master WAV, never wet-process Audio Tracks).
        const bool wantRoomPolish = !testToneOn && isTransportPlaying && midiPlayer.hasMidiLoaded()
                                 && numSamples > 0 && !userReverbActive;
        const float targetRoomMix = wantRoomPolish ? 1.0f : 0.0f;
        const bool resetRoomSmoother = roomPolishResetRequested.exchange(false, std::memory_order_acq_rel)
                                    || !roomPolishSmootherInitialized
                                    || std::abs(roomPolishSampleRate - sr) > 0.5;
        if (resetRoomSmoother)
        {
            smoothedRoomPolishMix.reset(sr, kControlRampSeconds);
            smoothedRoomPolishMix.setCurrentAndTargetValue(targetRoomMix);
            roomPolishSampleRate = sr;
            roomPolishSmootherInitialized = true;
        }
        else
        {
            smoothedRoomPolishMix.setTargetValue(targetRoomMix);
        }

        if (!smoothedRoomPolishMix.isSmoothing() && smoothedRoomPolishMix.getCurrentValue() <= 1.0e-6f)
        {
            if (liveMixRoomReverbDirty)
            {
                liveMixRoomReverb.reset();
                liveMixRoomReverbDirty = false;
            }
        }
        else if (numSamples > 0 && outCh > 0)
        {
            if (smoothedRoomPolishMix.isSmoothing())
            {
                if (roomPolishDryScratch.getNumChannels() < 2 || roomPolishDryScratch.getNumSamples() < numSamples)
                    roomPolishDryScratch.setSize(2, juce::jmax(2048, numSamples), false, true, true);

                roomPolishDryScratch.copyFrom(0, 0, *bufferToFill.buffer, 0, bufferToFill.startSample, numSamples);
                if (outCh >= 2)
                    roomPolishDryScratch.copyFrom(1, 0, *bufferToFill.buffer, 1, bufferToFill.startSample, numSamples);

                if (outCh >= 2)
                {
                    liveMixRoomReverb.processStereo(
                        bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample),
                        bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample),
                        numSamples);
                }
                else
                {
                    liveMixRoomReverb.processMono(
                        bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample),
                        numSamples);
                }
                liveMixRoomReverbDirty = true;

                float* wetL = bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample);
                float* wetR = (outCh >= 2) ? bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample) : nullptr;
                const float* dryL = roomPolishDryScratch.getReadPointer(0);
                const float* dryR = (outCh >= 2) ? roomPolishDryScratch.getReadPointer(1) : nullptr;
                for (int i = 0; i < numSamples; ++i)
                {
                    const float m = smoothedRoomPolishMix.getNextValue();
                    const float dry = 1.0f - m;
                    wetL[i] = dry * dryL[i] + m * wetL[i];
                    if (wetR != nullptr)
                        wetR[i] = dry * dryR[i] + m * wetR[i];
                }

                if (!smoothedRoomPolishMix.isSmoothing()
                    && smoothedRoomPolishMix.getCurrentValue() <= 1.0e-6f
                    && liveMixRoomReverbDirty)
                {
                    liveMixRoomReverb.reset();
                    liveMixRoomReverbDirty = false;
                }
            }
            else if (outCh >= 2)
            {
                liveMixRoomReverb.processStereo(
                    bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample),
                    bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample),
                    numSamples);
                liveMixRoomReverbDirty = true;
            }
            else if (outCh == 1)
            {
                liveMixRoomReverb.processMono(
                    bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample),
                    numSamples);
                liveMixRoomReverbDirty = true;
            }
        }
    }
    else if (!testToneOn
             && (activeSynthAuditionMask.load(std::memory_order_acquire) != 0
                 || anySynthAuditionTailActive.load(std::memory_order_acquire)))
    {
        // Master WAV playback overlay: render actively auditioning (or release-tailing)
        // track synths directly on top so synth knob tweaks are always immediately audible.
        const juce::ScopedLock sl(tracksLock);
        const int numSamples = bufferToFill.numSamples;
        const int outCh = bufferToFill.buffer->getNumChannels();
        const size_t limit = juce::jmin(tracks.size(), static_cast<size_t>(kMaxFastTrackSlots));
        bool anyTailRemaining = false;

        for (size_t trackIdx = 0; trackIdx < limit; ++trackIdx)
        {
            auto& audSlot = trackSynthAuditionSlots[trackIdx];
            const bool audActive = audSlot.active.load(std::memory_order_acquire);
            int audTail = audSlot.tailSamplesRemaining.load(std::memory_order_acquire);
            if (!audActive && audTail <= 0)
                continue;

            if (!audActive && audTail > 0)
            {
                audTail = juce::jmax(0, audTail - numSamples);
                if (!audSlot.active.load(std::memory_order_acquire))
                    audSlot.tailSamplesRemaining.store(audTail, std::memory_order_release);
                if (audTail > 0)
                    anyTailRemaining = true;
            }

            auto& track = tracks[trackIdx];
            if (!track || track->isMuted())
                continue;

            auto trackFx = track->getFxChainSnapshot();
            const bool trackFxActive = (trackFx != nullptr && trackFx->hasActiveFx());
            padSamplersRenderedInOverlayMask |= (1u << static_cast<uint32_t>(trackIdx));
            if (!trackFxActive)
            {
                track->renderNextBlock(*bufferToFill.buffer, bufferToFill.startSample, numSamples,
                                       repeatEvents.data(), numRepeatEvents,
                                       &auxSendABuffer, &auxSendBBuffer);
            }
            else if (numSamples > 0)
            {
                if (midiTrackFxScratch.getNumChannels() < 2 || midiTrackFxScratch.getNumSamples() < numSamples)
                    midiTrackFxScratch.setSize(2, juce::jmax(2048, numSamples), false, true, true);
                midiTrackFxScratch.clear(0, numSamples);
                track->renderNextBlock(midiTrackFxScratch, 0, numSamples,
                                       repeatEvents.data(), numRepeatEvents);
                trackFx->processChunked(midiTrackFxScratch, 0, numSamples, liveFxScratchMidi);
                track->updateMetersFromBuffer(midiTrackFxScratch, numSamples);
                track->addSmoothedAuxSendsFromBuffer(midiTrackFxScratch, numSamples,
                                                     &auxSendABuffer, &auxSendBBuffer);

                if (outCh >= 2)
                {
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, midiTrackFxScratch, 0, 0, numSamples);
                    bufferToFill.buffer->addFrom(1, bufferToFill.startSample, midiTrackFxScratch, 1, 0, numSamples);
                }
                else if (outCh == 1)
                {
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, midiTrackFxScratch, 0, 0, numSamples, 0.5f);
                    bufferToFill.buffer->addFrom(0, bufferToFill.startSample, midiTrackFxScratch, 1, 0, numSamples, 0.5f);
                }
            }
        }

        if (!anyTailRemaining && activeSynthAuditionMask.load(std::memory_order_acquire) == 0)
            anySynthAuditionTailActive.store(false, std::memory_order_release);
    }

    // ALWAYS render linear Audio Tracks simultaneously alongside Master WAV & Live MIDI Mix
    // (feeds into tonalBalanceEQ -> Master Gain/Limiter -> visualizationListeners).
    // Metronome Click is intentionally deferred until AFTER visualizationListeners so live
    // headphone click never leaks into MPC Resample, Spectrum, Tonal Balance, or Master Limiter.
    float audioVocalRmsSqSum = 0.0f;
    float* pulledInPtrs[16] {};
    juce::AudioBuffer<float> pulledInView;
    const juce::AudioBuffer<float>* effectiveInputBuffer = inputBuffer;
    int effectiveInputStartSample = inputStartSample;
    AudioTrackEngine::RenderContext audioCtx;
    audioCtx.sampleRate = sr;
    audioCtx.numSamples = bufferToFill.numSamples;
    audioCtx.transportPlaying = isTransportPlaying && !eosMuted;
    // Keep linear Audio Tracks sample-accurately phase-locked across ResamplingAudioSource's
    // Block-0 lookahead priming (+3..6 samples) and cross-rate integer-sample block jitter,
    // while snapping instantaneously on seek / loop-wrap / mode-cutover (> 5 ms jump).
    double audioTrackBlockStartSec = blockStartTransportSec;
    if (isTransportPlaying && !eosMuted)
    {
        const bool canContinueClock = audioTrackClockValid && wasPlayingPrevBlock
                                   && !modeFlippedLive && !seekDeclick
                                   && std::abs(blockStartTransportSec - continuousAudioTrackSec) <= 0.005;
        audioTrackBlockStartSec = canContinueClock ? continuousAudioTrackSec : blockStartTransportSec;
        continuousAudioTrackSec = audioTrackBlockStartSec + blockAdvanceNativeSec;
        audioTrackClockValid = true;
    }
    else
    {
        audioTrackClockValid = false;
    }
    audioCtx.blockStartSeconds = audioTrackBlockStartSec;
    audioCtx.nativeBpm = nativeAudioBpm.load();
    audioCtx.playbackRateRatio = ratio;
    audioCtx.anySoloExternal = anyMidiSolo;
    audioCtx.audioRecordingActive = audioRecActive;
    audioCtx.renderMetronome = false;

    if (!testToneOn && !eosMuted)
    {
        // Support pulling IndependentAudioInput directly when called via getNextAudioBlock()
        // (e.g. headless unit tests exercising synthetic cross-rate input without live hardware callbacks).
        if (effectiveInputBuffer == nullptr
            && independentAudioInput.isActive()
            && !offlineRendering.load(std::memory_order_acquire)
            && callbackInputScratch.getNumChannels() > 0
            && callbackInputScratch.getNumSamples() >= bufferToFill.numSamples)
        {
            const int pulledCh = independentAudioInput.pullResampledBlock(
                callbackInputScratch, bufferToFill.numSamples, sr);
            if (pulledCh > 0)
            {
                const int clampedCh = juce::jmin(16, pulledCh);
                for (int ch = 0; ch < clampedCh; ++ch)
                    pulledInPtrs[ch] = callbackInputScratch.getWritePointer(ch);
                pulledInView.setDataToReferTo(pulledInPtrs, clampedCh, bufferToFill.numSamples);
                effectiveInputBuffer = &pulledInView;
                effectiveInputStartSample = 0;
            }
        }

        audioCtx.inputBuffer = effectiveInputBuffer;
        audioCtx.inputStartSample = effectiveInputStartSample;
        audioCtx.auxSendABuffer = &auxSendABuffer;
        audioCtx.auxSendBBuffer = &auxSendBBuffer;

        audioTrackEngine.renderNextBlock(audioCtx, *bufferToFill.buffer, bufferToFill.startSample, &audioVocalRmsSqSum);
    }

    directVocalTrackRms.store(std::sqrt(midiVocalRmsSqSum + audioVocalRmsSqSum), std::memory_order_relaxed);

    // Global tail sampler rendering:
    // - When !shouldRenderAudioFile (Live Mix / Stopped), each track's perTrackPadSamplers[t]
    //   has ALREADY rendered through Track::renderNextBlock (Vol/Pan/Mute/Solo/Meters/FX/Group Bus),
    //   so only chopPreviewSampler renders here (zero double-render!).
    // - When shouldRenderAudioFile (Master WAV mode), render any per-track pad sampler with active
    //   voices or Note Repeat custom-sample events (skipping tracks already rendered in the synth
    //   audition overlay) plus chopPreviewSampler so live pad finger-drumming still sounds over Master WAV.
    if (shouldRenderAudioFile && bufferToFill.numSamples > 0)
    {
        for (int t = 0; t < kMaxFastTrackSlots; ++t)
        {
            if ((padSamplersRenderedInOverlayMask & (1u << static_cast<uint32_t>(t))) != 0u)
                continue;

            auto& padSampler = perTrackPadSamplers[static_cast<size_t>(t)];
            bool hasTrackRepeatEvents = false;
            for (int e = 0; e < numRepeatEvents; ++e)
            {
                if (repeatEvents[(size_t)e].isCustomSample
                    && juce::jlimit(0, kMaxFastTrackSlots - 1, repeatEvents[(size_t)e].targetTrackIndex) == t)
                {
                    hasTrackRepeatEvents = true;
                    break;
                }
            }

            if (hasTrackRepeatEvents)
            {
                int cursor = 0;
                for (int e = 0; e < numRepeatEvents; ++e)
                {
                    const auto& ev = repeatEvents[(size_t)e];
                    if (!ev.isCustomSample
                        || juce::jlimit(0, kMaxFastTrackSlots - 1, ev.targetTrackIndex) != t)
                        continue;

                    const int off = juce::jlimit(cursor, bufferToFill.numSamples, ev.sampleOffset);
                    if (off > cursor)
                    {
                        padSampler.renderNextBlock(*bufferToFill.buffer,
                                                   bufferToFill.startSample + cursor,
                                                   off - cursor);
                        cursor = off;
                    }
                    if (ev.isNoteOn)
                        padSampler.triggerPad(ev.sourcePadIndex, ev.velocity, ev.voiceOverride);
                    else
                        padSampler.releasePad(ev.sourcePadIndex);
                }
                if (cursor < bufferToFill.numSamples)
                {
                    padSampler.renderNextBlock(*bufferToFill.buffer,
                                               bufferToFill.startSample + cursor,
                                               bufferToFill.numSamples - cursor);
                }
            }
            else if (padSampler.hasActiveVoicesAtomic() || padSampler.isChopPreviewPlaying())
            {
                padSampler.renderNextBlock(*bufferToFill.buffer,
                                           bufferToFill.startSample,
                                           bufferToFill.numSamples);
            }
        }
    }

    if (bufferToFill.numSamples > 0
        && (chopPreviewSampler.isChopPreviewPlaying() || chopPreviewSampler.hasActiveVoicesAtomic()))
    {
        chopPreviewSampler.renderNextBlock(*bufferToFill.buffer,
                                           bufferToFill.startSample,
                                           bufferToFill.numSamples);
    }
    
    // Test tone generation (for verification) - only if no MIDI or test tone enabled
    if (testToneEnabled.load() && currentSampleRate > 0)
    {
        auto* leftChannel = bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample);
        auto* rightChannel = bufferToFill.buffer->getNumChannels() > 1
                           ? bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample)
                           : nullptr;
        
        const double phaseIncrement = juce::MathConstants<double>::twoPi 
                                    * testToneFrequency / currentSampleRate;
        
        for (int sample = 0; sample < bufferToFill.numSamples; ++sample)
        {
            const float sampleValue = static_cast<float>(std::sin(testTonePhase) * testToneAmplitude);
            
            leftChannel[sample] = sampleValue;
            if (rightChannel != nullptr)
                rightChannel[sample] = sampleValue;
            
            testTonePhase += phaseIncrement;
            
            // Keep phase in valid range to prevent precision loss
            if (testTonePhase >= juce::MathConstants<double>::twoPi)
                testTonePhase -= juce::MathConstants<double>::twoPi;
        }
    }
    
    // Process real-time Aux Return A (Reverb) & Return B (Delay) buses pre-Master FX / EQ / Gain / Limiter
    // Zero-allocation non-owning views; skips DSP cleanly when input & tail are silent.
    if (!testToneOn && !eosMuted && blockNumSamples > 0 && bufferToFill.buffer != nullptr && bufferToFill.buffer->getNumChannels() > 0)
    {
        const int outCh = bufferToFill.buffer->getNumChannels();

        // Aux Return A: 100% wet Studio Hall Reverb
        {
            const float inMagA = juce::jmax(auxSendABuffer.getMagnitude(0, 0, blockNumSamples),
                                            auxSendABuffer.getMagnitude(1, 0, blockNumSamples));
            if (inMagA > 1.0e-7f)
            {
                auxReturnADirty = true;
                auxReturnASilentTailSamples = 0;
            }

            if (auxReturnADirty)
            {
                juce::AudioBuffer<float> auxAView(auxSendABuffer.getArrayOfWritePointers(), 2, blockNumSamples);
                auxScratchMidi.clear();
                auxReverbProcessor.processBlock(auxAView, auxScratchMidi);

                const float rawOutMagA = juce::jmax(auxAView.getMagnitude(0, 0, blockNumSamples),
                                                    auxAView.getMagnitude(1, 0, blockNumSamples));
                if (inMagA <= 1.0e-7f && rawOutMagA <= 1.0e-6f)
                {
                    auxReturnASilentTailSamples += blockNumSamples;
                    if (auxReturnASilentTailSamples >= static_cast<int>(sr * 0.25))
                    {
                        auxReverbProcessor.reset();
                        auxReturnADirty = false;
                        auxReturnASilentTailSamples = 0;
                    }
                }
                else if (rawOutMagA > 1.0e-6f)
                {
                    auxReturnASilentTailSamples = 0;
                }

                const float targetRetGainA = auxReturnAMuted.load(std::memory_order_relaxed)
                    ? 0.0f
                    : auxReturnALevel.load(std::memory_order_relaxed);
                smoothedAuxReturnAGain.setTargetValue(targetRetGainA);
                if (!smoothedAuxReturnAGain.isSmoothing() && smoothedAuxReturnAGain.getCurrentValue() <= 1.0e-5f)
                {
                    auxReturnMeterA.reset();
                }
                else
                {
                    applySmoothedGainToBuffer(smoothedAuxReturnAGain, auxAView, 0, blockNumSamples);

                    applyAuxBusSoftCeiling(auxAView, blockNumSamples);

                    if (auxReturnAMuted.load(std::memory_order_relaxed)
                        && !smoothedAuxReturnAGain.isSmoothing()
                        && smoothedAuxReturnAGain.getCurrentValue() <= 1.0e-5f)
                    {
                        auxReturnMeterA.reset();
                    }
                    else
                    {
                        auxReturnMeterA.store(auxAView.getRMSLevel(0, 0, blockNumSamples),
                                              auxAView.getRMSLevel(1, 0, blockNumSamples),
                                              auxAView.getMagnitude(0, 0, blockNumSamples),
                                              auxAView.getMagnitude(1, 0, blockNumSamples));
                    }

                    if (outCh >= 2)
                    {
                        bufferToFill.buffer->addFrom(0, bufferToFill.startSample, auxAView, 0, 0, blockNumSamples);
                        bufferToFill.buffer->addFrom(1, bufferToFill.startSample, auxAView, 1, 0, blockNumSamples);
                    }
                    else
                    {
                        bufferToFill.buffer->addFrom(0, bufferToFill.startSample, auxAView, 0, 0, blockNumSamples, 0.5f);
                        bufferToFill.buffer->addFrom(0, bufferToFill.startSample, auxAView, 1, 0, blockNumSamples, 0.5f);
                    }
                }
            }
            else
            {
                const float targetRetGainA = auxReturnAMuted.load(std::memory_order_relaxed)
                    ? 0.0f
                    : auxReturnALevel.load(std::memory_order_relaxed);
                smoothedAuxReturnAGain.setCurrentAndTargetValue(targetRetGainA);
                auxReturnMeterA.reset();
            }
        }

        // Aux Return B: 100% wet Stereo Delay
        {
            const float inMagB = juce::jmax(auxSendBBuffer.getMagnitude(0, 0, blockNumSamples),
                                            auxSendBBuffer.getMagnitude(1, 0, blockNumSamples));
            if (inMagB > 1.0e-7f)
            {
                auxReturnBDirty = true;
                auxReturnBSilentTailSamples = 0;
            }

            if (auxReturnBDirty)
            {
                juce::AudioBuffer<float> auxBView(auxSendBBuffer.getArrayOfWritePointers(), 2, blockNumSamples);
                auxScratchMidi.clear();
                auxDelayProcessor.processBlock(auxBView, auxScratchMidi);

                const float rawOutMagB = juce::jmax(auxBView.getMagnitude(0, 0, blockNumSamples),
                                                    auxBView.getMagnitude(1, 0, blockNumSamples));
                const double delaySec = static_cast<double>(auxDelayTimeMs.load(std::memory_order_relaxed)) * 0.001;
                const int minSilentSamples = static_cast<int>(sr * juce::jmax(0.5, delaySec + 0.25));
                if (inMagB <= 1.0e-7f && rawOutMagB <= 1.0e-6f)
                {
                    auxReturnBSilentTailSamples += blockNumSamples;
                    if (auxReturnBSilentTailSamples >= minSilentSamples)
                    {
                        auxDelayProcessor.reset();
                        auxReturnBDirty = false;
                        auxReturnBSilentTailSamples = 0;
                    }
                }
                else if (rawOutMagB > 1.0e-6f)
                {
                    auxReturnBSilentTailSamples = 0;
                }

                const float targetRetGainB = auxReturnBMuted.load(std::memory_order_relaxed)
                    ? 0.0f
                    : auxReturnBLevel.load(std::memory_order_relaxed);
                smoothedAuxReturnBGain.setTargetValue(targetRetGainB);
                if (!smoothedAuxReturnBGain.isSmoothing() && smoothedAuxReturnBGain.getCurrentValue() <= 1.0e-5f)
                {
                    auxReturnMeterB.reset();
                }
                else
                {
                    applySmoothedGainToBuffer(smoothedAuxReturnBGain, auxBView, 0, blockNumSamples);

                    applyAuxBusSoftCeiling(auxBView, blockNumSamples);

                    if (auxReturnBMuted.load(std::memory_order_relaxed)
                        && !smoothedAuxReturnBGain.isSmoothing()
                        && smoothedAuxReturnBGain.getCurrentValue() <= 1.0e-5f)
                    {
                        auxReturnMeterB.reset();
                    }
                    else
                    {
                        auxReturnMeterB.store(auxBView.getRMSLevel(0, 0, blockNumSamples),
                                              auxBView.getRMSLevel(1, 0, blockNumSamples),
                                              auxBView.getMagnitude(0, 0, blockNumSamples),
                                              auxBView.getMagnitude(1, 0, blockNumSamples));
                    }

                    if (outCh >= 2)
                    {
                        bufferToFill.buffer->addFrom(0, bufferToFill.startSample, auxBView, 0, 0, blockNumSamples);
                        bufferToFill.buffer->addFrom(1, bufferToFill.startSample, auxBView, 1, 0, blockNumSamples);
                    }
                    else
                    {
                        bufferToFill.buffer->addFrom(0, bufferToFill.startSample, auxBView, 0, 0, blockNumSamples, 0.5f);
                        bufferToFill.buffer->addFrom(0, bufferToFill.startSample, auxBView, 1, 0, blockNumSamples, 0.5f);
                    }
                }
            }
            else
            {
                const float targetRetGainB = auxReturnBMuted.load(std::memory_order_relaxed)
                    ? 0.0f
                    : auxReturnBLevel.load(std::memory_order_relaxed);
                smoothedAuxReturnBGain.setCurrentAndTargetValue(targetRetGainB);
                auxReturnMeterB.reset();
            }
        }
    }
    else
    {
        auxReturnMeterA.reset();
        auxReturnMeterB.reset();
    }

    // Apply Master Bus live FX chain right before Tonal Balance EQ -> Master Gain -> Master Limiter
    // (applies to both Live Mix and Master WAV playback; zero-cost no-op when empty or bypassed)
    if (!testToneEnabled.load() && masterBusFx != nullptr && masterBusFx->hasActiveFx())
        masterBusFx->processChunked(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples, liveFxScratchMidi);

    // Apply live Tonal Balance 6-band Parametric + Dynamic EQ on the playback bus
    // (skip when dry test tone is active so hardware calibration tone stays unaltered)
    if (!testToneEnabled.load())
        tonalBalanceEQ.processBlock(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples);

    // Apply smoothed master output gain / mute (12 ms) + 1.5 ms lookahead stereo-linked soft-knee brickwall limiter
    {
        const float targetMasterGain = masterMuted.load() ? 0.0f : masterGain.load();
        smoothedMasterGain.setTargetValue(targetMasterGain);
        if (!smoothedMasterGain.isSmoothing() && smoothedMasterGain.getCurrentValue() <= 1.0e-5f)
        {
            bufferToFill.clearActiveBufferRegion();
            masterLimiter.reset();
        }
        else
        {
            applySmoothedGainToBuffer(smoothedMasterGain,
                                      *bufferToFill.buffer,
                                      bufferToFill.startSample,
                                      bufferToFill.numSamples);

            if (!testToneOn)
            {
                masterLimiter.processBlock(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples);
            }
            else
            {
                const int numCh = bufferToFill.buffer->getNumChannels();
                for (int ch = 0; ch < numCh; ++ch)
                {
                    float* ptr = bufferToFill.buffer->getWritePointer(ch, bufferToFill.startSample);
                    for (int i = 0; i < bufferToFill.numSamples; ++i)
                        ptr[i] = LookaheadBrickwallLimiter::applyTruePeakSafetyGuard(ptr[i]);
                }
            }
        }
    }

    // Lock-free overlapping raised-cosine crossfade for Master WAV <-> Live Mix cutover,
    // live seek/loop-wrap, and mid-waveform start (applied right after masterLimiter).
    if (checkStartFromMidWaveCrossfade
        && bufferToFill.buffer != nullptr
        && bufferToFill.buffer->getNumChannels() > 0
        && bufferToFill.numSamples > 0)
    {
        const float firstL = bufferToFill.buffer->getSample(0, bufferToFill.startSample);
        const float firstR = (bufferToFill.buffer->getNumChannels() >= 2)
            ? bufferToFill.buffer->getSample(1, bufferToFill.startSample)
            : firstL;
        const float prevL = hadActiveDeclickAtBlockStart ? lastRenderedOutL.load(std::memory_order_relaxed) : 0.0f;
        const float prevR = hadActiveDeclickAtBlockStart ? lastRenderedOutR.load(std::memory_order_relaxed) : 0.0f;
        if (hadActiveDeclickAtBlockStart
            || std::abs(firstL - prevL) > 0.02f
            || std::abs(firstR - prevR) > 0.02f)
        {
            const int fadeSamples = juce::jlimit(64, 4096, static_cast<int>(std::lround(sr * kControlRampSeconds)));
            crossfadeInTotal = fadeSamples;
            crossfadeInRemaining = fadeSamples;
            crossfadeStartL = prevL;
            crossfadeStartR = prevR;
            if (std::abs(prevL) > 1.0e-5f || std::abs(prevR) > 1.0e-5f)
            {
                crossfadeOutTotal = fadeSamples;
                crossfadeOutRemaining = fadeSamples;
            }
            else
            {
                crossfadeOutTotal = 0;
                crossfadeOutRemaining = 0;
            }
        }
    }

    if (crossfadeInRemaining > 0 || crossfadeOutRemaining > 0)
    {
        const int numCh = bufferToFill.buffer != nullptr ? bufferToFill.buffer->getNumChannels() : 0;
        const int n = bufferToFill.numSamples;
        if (numCh > 0 && n > 0)
        {
            const int inTotal = juce::jmax(1, crossfadeInTotal);
            const int outTotal = juce::jmax(1, crossfadeOutTotal);
            float* chL = bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample);
            float* chR = (numCh >= 2) ? bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample) : nullptr;

            for (int i = 0; i < n && (crossfadeInRemaining > 0 || crossfadeOutRemaining > 0); ++i)
            {
                float gIn = 1.0f;
                if (crossfadeInRemaining > 0)
                {
                    const int k = inTotal - crossfadeInRemaining;
                    gIn = 0.5f * (1.0f - std::cos(
                        juce::MathConstants<float>::pi * static_cast<float>(k) / static_cast<float>(inTotal)));
                    --crossfadeInRemaining;
                }

                float gOut = 0.0f;
                if (crossfadeOutRemaining > 0)
                {
                    const int k = outTotal - crossfadeOutRemaining;
                    gOut = 0.5f * (1.0f + std::cos(
                        juce::MathConstants<float>::pi * static_cast<float>(k + 1) / static_cast<float>(outTotal)));
                    --crossfadeOutRemaining;
                }

                chL[i] = chL[i] * gIn + crossfadeStartL * gOut;
                if (chR != nullptr)
                    chR[i] = chR[i] * gIn + crossfadeStartR * gOut;
                for (int ch = 2; ch < numCh; ++ch)
                    bufferToFill.buffer->getWritePointer(ch, bufferToFill.startSample)[i] *= gIn;
            }
        }
        else
        {
            crossfadeInRemaining = juce::jmax(0, crossfadeInRemaining - n);
            crossfadeOutRemaining = juce::jmax(0, crossfadeOutRemaining - n);
        }
    }

    // Slice 21.1: Lock-free 20 ms raised-cosine EOS fade-out (zero step pop, zero Bar-1 re-trigger)
    if (curEosState == static_cast<int>(EosFadeState::FadingOut))
    {
        const int numCh = bufferToFill.buffer != nullptr ? bufferToFill.buffer->getNumChannels() : 0;
        const int n = bufferToFill.numSamples;
        const int total = juce::jmax(1, eosFadeTotalSamples);

        if (numCh > 0 && n > 0)
        {
            for (int i = 0; i < n; ++i)
            {
                float gain = 0.0f;
                if (eosFadeSamplesRemaining > 0)
                {
                    const int pos = total - eosFadeSamplesRemaining;
                    const float t = static_cast<float>(pos) / static_cast<float>(total);
                    gain = 0.5f * (1.0f + std::cos(juce::MathConstants<float>::pi * t));
                    --eosFadeSamplesRemaining;
                }
                for (int ch = 0; ch < numCh; ++ch)
                    bufferToFill.buffer->getWritePointer(ch, bufferToFill.startSample)[i] *= gain;
            }
        }
        else
        {
            eosFadeSamplesRemaining = juce::jmax(0, eosFadeSamplesRemaining - n);
        }

        if (eosFadeSamplesRemaining <= 0)
        {
            resetMasterAndAuxDsp();
            eosFadeState.store(static_cast<int>(EosFadeState::MutedWaitingForStop), std::memory_order_release);
            curEosState = static_cast<int>(EosFadeState::MutedWaitingForStop);

            if (!eosAsyncStopPosted.exchange(true, std::memory_order_acq_rel)
                && juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            {
                auto alive = aliveToken;
                juce::MessageManager::callAsync([this, alive]() {
                    if (!alive || !alive->load() || shuttingDown.load())
                        return;
                    if (endOfStreamStopQueued.exchange(false, std::memory_order_acq_rel))
                        stop();
                });
            }
        }
    }
    else if (curEosState == static_cast<int>(EosFadeState::MutedWaitingForStop))
    {
        bufferToFill.clearActiveBufferRegion();
    }

    // Slice 21.1: Lock-free raised-cosine de-click tail for synchronous manual stop() / pause()
    if (declickTailPending.exchange(false, std::memory_order_acq_rel))
    {
        declickStartL = lastRenderedOutL.load(std::memory_order_relaxed);
        declickStartR = lastRenderedOutR.load(std::memory_order_relaxed);
        if (std::abs(declickStartL) > 1.0e-5f || std::abs(declickStartR) > 1.0e-5f)
        {
            declickTotalSamples = juce::jlimit(64, 4096, static_cast<int>(std::lround(sr * 0.018)));
            declickSamplesRemaining = declickTotalSamples;
        }
        else
        {
            declickSamplesRemaining = 0;
            declickTotalSamples = 0;
        }
    }

    if (declickSamplesRemaining > 0)
    {
        const int numCh = bufferToFill.buffer != nullptr ? bufferToFill.buffer->getNumChannels() : 0;
        const int n = bufferToFill.numSamples;
        const bool mutedNow = masterMuted.load() || masterGain.load() <= 0.0001f;
        if (mutedNow || numCh <= 0 || n <= 0)
        {
            declickSamplesRemaining = 0;
            declickTotalSamples = 0;
        }
        else
        {
            const int total = juce::jmax(1, declickTotalSamples);
            float* chL = bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample);
            float* chR = (numCh >= 2) ? bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample) : nullptr;
            for (int i = 0; i < n && declickSamplesRemaining > 0; ++i)
            {
                const int step = total - declickSamplesRemaining + 1;
                const float env = 0.5f * (1.0f + std::cos(
                    juce::MathConstants<float>::pi * static_cast<float>(step) / static_cast<float>(total)));
                chL[i] += declickStartL * env;
                if (chR != nullptr)
                    chR[i] += declickStartR * env;
                --declickSamplesRemaining;
            }
        }
    }

    // Track last rendered stereo sample and playback mode for click-free crossfade & stop()/pause() de-click
    if (bufferToFill.buffer != nullptr && bufferToFill.buffer->getNumChannels() > 0 && bufferToFill.numSamples > 0)
    {
        const int lastIdx = bufferToFill.startSample + bufferToFill.numSamples - 1;
        const float endL = bufferToFill.buffer->getSample(0, lastIdx);
        const float endR = (bufferToFill.buffer->getNumChannels() >= 2)
            ? bufferToFill.buffer->getSample(1, lastIdx)
            : endL;
        lastRenderedOutL.store(std::isfinite(endL) ? endL : 0.0f, std::memory_order_relaxed);
        lastRenderedOutR.store(std::isfinite(endR) ? endR : 0.0f, std::memory_order_relaxed);
    }
    else
    {
        lastRenderedOutL.store(0.0f, std::memory_order_relaxed);
        lastRenderedOutR.store(0.0f, std::memory_order_relaxed);
    }
    lastBlockRenderedAudioFile = nowUsingAudioFile;
    lastBlockWasPlaying = isTransportPlaying && !eosMuted;

    // Compute master bus stereo L/R and mono RMS and peak for metering
    // (When masterMuted is active, report 0 immediately on meters while audio ramps cleanly over 12 ms)
    {
        const bool isMasterMutedNow = masterMuted.load();
        const int numChannels = bufferToFill.buffer != nullptr ? bufferToFill.buffer->getNumChannels() : 0;
        if (!isMasterMutedNow && numChannels > 0 && bufferToFill.numSamples > 0)
        {
            const float rmsL = bufferToFill.buffer->getRMSLevel(0, bufferToFill.startSample, bufferToFill.numSamples);
            const float peakL = bufferToFill.buffer->getMagnitude(0, bufferToFill.startSample, bufferToFill.numSamples);
            const float rmsR = (numChannels >= 2)
                ? bufferToFill.buffer->getRMSLevel(1, bufferToFill.startSample, bufferToFill.numSamples)
                : rmsL;
            const float peakR = (numChannels >= 2)
                ? bufferToFill.buffer->getMagnitude(1, bufferToFill.startSample, bufferToFill.numSamples)
                : peakL;

            masterStereoMeters.store(rmsL, rmsR, peakL, peakR);
            masterRmsLevel.store(0.5f * (rmsL + rmsR));
            masterPeakLevel.store(juce::jmax(peakL, peakR));
        }
        else
        {
            masterStereoMeters.reset();
            masterRmsLevel.store(0.0f);
            masterPeakLevel.store(0.0f);
        }
    }
    
    // Send clean click-free master audio + live hardware input to visualization/resample listeners (lock-free)
    if (bufferToFill.buffer != nullptr && bufferToFill.buffer->getNumChannels() > 0 && bufferToFill.numSamples > 0)
    {
        AtomicCounterScopeGuard vizCallbackGuard(activeVisualizationCallbacks);
        const bool prevInViz = gInVisualizationCallbackOnThisThread;
        gInVisualizationCallbackOnThisThread = true;

        auto* leftChannel = bufferToFill.buffer->getReadPointer(0, bufferToFill.startSample);
        auto* rightChannel = bufferToFill.buffer->getNumChannels() > 1
                           ? bufferToFill.buffer->getReadPointer(1, bufferToFill.startSample)
                           : leftChannel;
        
        for (auto& listenerPtr : visualizationListeners)
        {
            if (auto* listener = listenerPtr.load(std::memory_order_seq_cst))
            {
                listener->audioSamplesAndInputReady(leftChannel,
                                                    rightChannel,
                                                    effectiveInputBuffer,
                                                    effectiveInputStartSample,
                                                    bufferToFill.numSamples);
            }
        }

        gInVisualizationCallbackOnThisThread = prevInViz;
    }

    // Mix Metronome Click / Count-In strictly post-tap for live headphone monitoring
    // (never baked into MPC Resample, Spectrum, Tonal Balance, or offline WAV bounce).
    if (!testToneOn && !offlineRendering.load(std::memory_order_acquire))
        audioTrackEngine.renderMetronomeOnly(audioCtx, *bufferToFill.buffer, bufferToFill.startSample);
}

//==============================================================================
// ChangeListener Implementation
//==============================================================================

void AudioEngine::changeListenerCallback(juce::ChangeBroadcaster* source)
{
    if (deviceManager != nullptr && source == deviceManager.get())
    {
        juce::String asioToResume;

        // Audio device changed - update our cached values
        if (auto* device = deviceManager->getCurrentAudioDevice())
        {
            currentSampleRate = device->getCurrentSampleRate();
            currentBufferSize = device->getCurrentBufferSizeSamples();
            cachedOutputLatencySamples.store(juce::jmax(0, device->getOutputLatencyInSamples()));

            const bool isAsioMain = device->getTypeName().equalsIgnoreCase("ASIO");
            const int activeDuplexIn = device->getActiveInputChannels().countNumberOfSetBits();

            // If user explicitly enabled same-device duplex input via AudioDeviceSelectorComponent,
            // stop independent capture so both paths never double-capture.
            if (activeDuplexIn > 0 && independentAudioInput.isRunning())
            {
                independentAudioInput.stop();
                const juce::ScopedLock sl(audioInputStatusLock);
                selectedIndependentInputId.clear();
                suspendedIndepAsioId.clear();
            }

            // If an independent ASIO input was suspended synchronously in audioDeviceStopped()
            // during a main device reconfiguration: resume it automatically when the main device
            // stayed non-ASIO with 0 duplex inputs (e.g. WASAPI buffer size / speaker change),
            // or discard it cleanly if the user switched to ASIO or enabled duplex inputs.
            {
                const juce::ScopedLock sl(audioInputStatusLock);
                if (suspendedIndepAsioId.isNotEmpty())
                {
                    if (!isAsioMain && activeDuplexIn == 0 && !shuttingDown.load(std::memory_order_acquire))
                        asioToResume = suspendedIndepAsioId;
                    else
                        selectedIndependentInputId.clear();
                    suspendedIndepAsioId.clear();
                }
            }

            if (independentAudioInput.isActive())
                cachedInputLatencySamples.store(independentAudioInput.getEstimatedInputLatencySamples(
                    currentSampleRate > 0.0 ? currentSampleRate : 48000.0));
            else
                cachedInputLatencySamples.store(juce::jmax(0, device->getInputLatencyInSamples()));
            
            DBG("AudioEngine: Device changed");
            DBG("  Sample Rate: " << currentSampleRate);
            DBG("  Buffer Size: " << currentBufferSize);
            DBG("  Device: " << device->getName());
        }
        else
        {
            const juce::ScopedLock sl(audioInputStatusLock);
            suspendedIndepAsioId.clear();
        }

        if (asioToResume.isNotEmpty())
        {
            setIndependentInputDevice(asioToResume);
            return;
        }
        
        notifyListeners([](Listener* l) {
            l->audioDeviceChanged();
        });
    }
}

//==============================================================================
// MidiInputCallback Implementation (hardware MIDI controllers / pad decks)
//==============================================================================

void AudioEngine::handleIncomingMidiMessage(juce::MidiInput* source,
                                            const juce::MidiMessage& message)
{
    if (shuttingDown.load() || !initialised.load())
        return;

    // Enforce the user's MIDI Input selector filter here so we never need to synchronously
    // close Akai MPC WinMM input handles on Windows when toggling "MIDI: Off" or switching ports.
    {
        const juce::ScopedLock sl(midiInputLock);
        if (selectedMidiInputId == "none")
            return;
        if (selectedMidiInputId.isNotEmpty()
            && source != nullptr
            && source->getIdentifier() != selectedMidiInputId)
        {
            return;
        }
    }

    const juce::String sourceName = (source != nullptr) ? source->getName() : juce::String{};
    const bool fromMpcControlPort = AkaiMpcController::isMpcControlPortName(sourceName);

    // =========================================================================
    // PATH 1: Dedicated Akai MPC Studio Control Surface (e.g. "MPC Studio mk2 Public")
    //   - Channel 10: 16 velocity-sensitive physical pads -> mapped 1:1 to Apollo pads A01..A16
    //   - Channel 1 : Hardware control buttons & jog wheel -> Apollo transport/deck actions + LEDs
    //   - NEVER leaks hardware control button presses into the selected track synthesizer!
    // =========================================================================
    if (fromMpcControlPort)
    {
        const auto model = AkaiMpcController::detectModelFromPortName(sourceName);
        const int channel = message.getChannel(); // 1..16

        // ---------------------------------------------------------------------
        // Channel 10: Physical 16 Pads + Polyphonic & Channel Aftertouch
        // ---------------------------------------------------------------------
        if (channel == 10)
        {
            const int activeTrack = resolveLegacyActiveMpcTrackIndex();
            auto& activeSampler = getMpcPadSamplerForTrack(activeTrack);

            if (message.isAftertouch())
            {
                const int rawNote = message.getNoteNumber();
                int padIdx = AkaiMpcController::mapHardwarePadNoteToPadIndex(rawNote, model);
                if (padIdx < 0)
                    padIdx = activeSampler.findPadIndexForMidiNote(rawNote);
                if (padIdx >= 0 && padIdx < MpcPadSampler::numPads)
                {
                    const float pressure = juce::jlimit(0.05f, 1.0f, (float)message.getAfterTouchValue() / 127.0f);
                    mpcNoteRepeatEngine.setPadPressure(padIdx, pressure);
                }
                return;
            }

            if (message.isChannelPressure())
            {
                const float pressure = juce::jlimit(0.05f, 1.0f, (float)message.getChannelPressureValue() / 127.0f);
                mpcNoteRepeatEngine.setChannelPressure(pressure);
                return;
            }

            const bool isNoteOn = message.isNoteOn() && message.getVelocity() > 0;
            const bool isNoteOff = message.isNoteOff() || (message.isNoteOn() && message.getVelocity() == 0);
            if (!isNoteOn && !isNoteOff)
                return;

            const int rawNote = message.getNoteNumber();
            const float rawVel = isNoteOn ? message.getFloatVelocity() : 0.0f;

            int padIdx = AkaiMpcController::mapHardwarePadNoteToPadIndex(rawNote, model);
            if (padIdx < 0)
                padIdx = activeSampler.findPadIndexForMidiNote(rawNote);

            if (midiLearnActive.load())
            {
                if (isNoteOn)
                {
                    // On Akai MPC Studio, raw hardware pad notes (e.g. Pad 1=37, Pad 4=82) are fixed
                    // firmware codes rather than musical drum notes; pass the pad's musical note so
                    // tapping an MPC pad during MIDI Learn never corrupts Pad A01 Kick (36) to 37/82.
                    const int learnNote = (padIdx >= 0 && padIdx < MpcPadSampler::numPads)
                        ? activeSampler.getPadConfig(padIdx).midiNote
                        : rawNote;
                    const float learnVel = mpcFullLevelEnabled.load() ? 1.0f : rawVel;
                    notifyListeners([learnNote, learnVel](Listener* l) {
                        l->hardwareMidiNoteReceived(learnNote, learnVel, true);
                    });
                }
                return;
            }

            if (padIdx < 0 || padIdx >= MpcPadSampler::numPads)
                return;

            // Priority 1: Lazy Chop mode (Sample Chop Editor) -- physical pad taps drop slice markers live
            if (mpcLazyChopMode.load())
            {
                mpcController.setPadHitFlash(padIdx, isNoteOn ? 1.0f : 0.0f, isNoteOn);
                if (isNoteOn)
                {
                    notifyListeners([padIdx](Listener* l) {
                        l->mpcLazyChopPadTapped(padIdx);
                    });
                }
                return;
            }

            // Priority 2: Live Pad Mute mode (MPC Studio Mk2 PAD MUTE button) -- pad taps toggle per-track mute
            if (mpcPadMuteMode.load())
            {
                if (isNoteOn)
                {
                    const bool nowMuted = !isMpcPadMutedForTrack(activeTrack, padIdx);
                    setMpcPadMutedForTrack(activeTrack, padIdx, nowMuted);
                    notifyListeners([padIdx, nowMuted](Listener* l) {
                        l->mpcPadMuteToggled(padIdx, nowMuted);
                    });
                }
                return;
            }

            int sourcePad = padIdx;
            int resolvedNote = 36;
            float effectiveVel = 0.0f;
            MpcVoiceOverride voiceOverride;
            bool useSixteenLevelVel = false;
            resolveMpcPadPerformanceParams(padIdx,
                                           isNoteOn ? rawVel : 0.0f,
                                           sourcePad,
                                           resolvedNote,
                                           effectiveVel,
                                           voiceOverride,
                                           useSixteenLevelVel,
                                           activeTrack);
            if (!isNoteOn)
                effectiveVel = 0.0f;

            if (isNoteOn && isMpcPadMutedForTrack(activeTrack, sourcePad))
                return;

            // Instant hardware RGB LED hit flash / release restore on the struck physical pad
            mpcController.setPadHitFlash(padIdx, effectiveVel, isNoteOn);

            const bool hasCustomSample = activeSampler.hasCustomSample(sourcePad);

            if (isNoteOn)
            {
                mpcNoteRepeatEngine.setPadPressure(padIdx, rawVel);

                const int targetTrack = activeTrack;

                if (mpcNoteRepeatEngine.isActive())
                {
                    // Hand off to sample-accurate audio-thread Note Repeat Engine
                    // (usable simultaneously with 16-Level Velocity/Tune/Decay/Filter & Aftertouch)
                    mpcNoteRepeatEngine.notePadPressed(padIdx,
                                                       sourcePad,
                                                       resolvedNote,
                                                       rawVel,
                                                       hasCustomSample,
                                                       targetTrack,
                                                       voiceOverride,
                                                       useSixteenLevelVel,
                                                       effectiveVel);
                    {
                        const juce::ScopedLock sl(tracksLock);
                        activeMpcPadSourceIndices[(size_t)padIdx] = sourcePad;
                        activeMpcPadSamplerTracks[(size_t)padIdx] = targetTrack;
                    }
                }
                else
                {
                    const bool playedCustomSample = activeSampler.triggerPad(sourcePad, effectiveVel, voiceOverride);
                    {
                        const juce::ScopedLock sl(tracksLock);
                        // If triggerPad() just started a custom sample voice, startVoiceLocked() ALREADY
                        // choked prior matching sampler voices BEFORE allocating the new voice; never
                        // call chokeMatchingPads() afterward or Mono / Choke-Group pads choke themselves!
                        chokeMpcTrackPadsLocked(sourcePad, padIdx, 0, !playedCustomSample, targetTrack);
                        if (playedCustomSample)
                        {
                            activeMpcPadSourceIndices[(size_t)padIdx] = sourcePad;
                            activeMpcPadSamplerTracks[(size_t)padIdx] = targetTrack;
                            activeMpcPadTrackIndices[(size_t)padIdx] = -1;
                            activeMpcPadTrackNotes[(size_t)padIdx] = -1;
                            lastMpcPadSourceIndices[(size_t)padIdx] = sourcePad;
                            lastMpcPadTrackIndices[(size_t)padIdx] = -1;
                            lastMpcPadTrackNotes[(size_t)padIdx] = -1;
                        }
                        else if (targetTrack >= 0 && targetTrack < (int)tracks.size() && tracks[(size_t)targetTrack] != nullptr)
                        {
                            // Release any previously held note on this physical pad before retriggering
                            const int prevTrack = activeMpcPadTrackIndices[(size_t)padIdx];
                            const int prevNote = activeMpcPadTrackNotes[(size_t)padIdx];
                            if (prevTrack >= 0 && prevTrack < (int)tracks.size() && prevNote >= 0 && tracks[(size_t)prevTrack] != nullptr)
                                tracks[(size_t)prevTrack]->noteOff(prevNote);

                            tracks[(size_t)targetTrack]->noteOn(resolvedNote, effectiveVel);
                            activeMpcPadSourceIndices[(size_t)padIdx] = sourcePad;
                            activeMpcPadSamplerTracks[(size_t)padIdx] = targetTrack;
                            activeMpcPadTrackIndices[(size_t)padIdx] = targetTrack;
                            activeMpcPadTrackNotes[(size_t)padIdx] = resolvedNote;
                            lastMpcPadSourceIndices[(size_t)padIdx] = sourcePad;
                            lastMpcPadTrackIndices[(size_t)padIdx] = targetTrack;
                            lastMpcPadTrackNotes[(size_t)padIdx] = resolvedNote;
                        }
                    }
                }
            }
            else
            {
                mpcNoteRepeatEngine.notePadReleased(padIdx);

                int releaseSourcePad = sourcePad;
                int releaseSamplerTrack = activeTrack;
                {
                    const juce::ScopedLock sl(tracksLock);
                    if (activeMpcPadSourceIndices[(size_t)padIdx] >= 0)
                        releaseSourcePad = activeMpcPadSourceIndices[(size_t)padIdx];
                    if (activeMpcPadSamplerTracks[(size_t)padIdx] >= 0)
                        releaseSamplerTrack = activeMpcPadSamplerTracks[(size_t)padIdx];

                    const int heldTrack = activeMpcPadTrackIndices[(size_t)padIdx];
                    const int heldNote = activeMpcPadTrackNotes[(size_t)padIdx];
                    if (heldTrack >= 0 && heldTrack < (int)tracks.size() && heldNote >= 0 && tracks[(size_t)heldTrack] != nullptr)
                        tracks[(size_t)heldTrack]->noteOff(heldNote);
                    activeMpcPadTrackIndices[(size_t)padIdx] = -1;
                    activeMpcPadTrackNotes[(size_t)padIdx] = -1;
                    activeMpcPadSourceIndices[(size_t)padIdx] = -1;
                    activeMpcPadSamplerTracks[(size_t)padIdx] = -1;
                }
                getMpcPadSamplerForTrack(releaseSamplerTrack).releasePad(releaseSourcePad);
            }

            notifyListeners([padIdx, resolvedNote, effectiveVel, isNoteOn](Listener* l) {
                l->mpcHardwarePadTriggered(padIdx, resolvedNote, effectiveVel, isNoteOn);
            });
            return;
        }

        // ---------------------------------------------------------------------
        // Channel 1: Hardware Control Buttons, Jog Wheel & Touch Strip (NEVER plays synth!)
        // ---------------------------------------------------------------------
        if (channel == 1)
        {
            if (message.isController())
            {
                const int ccNum = message.getControllerNumber();
                const int ccVal = message.getControllerValue();

                if (ccNum == AkaiMpcController::kCcJogWheel)
                {
                    const int delta = AkaiMpcController::decodeJogWheelDelta(ccVal);
                    if (delta != 0)
                    {
                        notifyListeners([delta](Listener* l) {
                            l->mpcHardwareActionReceived(MpcHardwareAction::JogWheelDelta, delta, true);
                        });
                    }
                }
                else if (ccNum == AkaiMpcController::kCcTouchStripValue)
                {
                    // Live Touch Strip Note Repeat division scrubbing when Note Repeat is held or latched.
                    // Ignore spring-return CC values sent after finger lift (Note 78 OFF) on hardware.
                    const bool stripTouched = mpcTouchStripTouched.load();
                    if (mpcNoteRepeatEngine.isActive()
                        && (stripTouched || !mpcTouchStripSeenTouchEvent.load()))
                    {
                        mpcNoteRepeatEngine.setDivision(MpcNoteRepeatEngine::mapTouchStripToDivision(ccVal));
                    }

                    notifyListeners([ccVal, stripTouched](Listener* l) {
                        l->mpcHardwareActionReceived(MpcHardwareAction::TouchStripValue, ccVal, stripTouched);
                    });
                }
                return;
            }

            const bool isPressed = message.isNoteOn() && message.getVelocity() > 0;
            const bool isReleased = message.isNoteOff() || (message.isNoteOn() && message.getVelocity() == 0);
            if (!isPressed && !isReleased)
                return;

            const int btnNote = message.getNoteNumber();
            const auto action = AkaiMpcController::mapChannel1NoteToAction(btnNote);

            int actionValue = btnNote;
            if (action == MpcHardwareAction::Shift)
            {
                mpcShiftHeld.store(isPressed);
            }
            else if (action == MpcHardwareAction::TouchStripTouch)
            {
                mpcTouchStripSeenTouchEvent.store(true);
                mpcTouchStripTouched.store(isPressed);
            }
            else if (action == MpcHardwareAction::NoteRepeat)
            {
                if (isPressed && mpcShiftHeld.load())
                {
                    mpcNoteRepeatEngine.toggleLatch();
                }
                else if (isPressed && mpcNoteRepeatEngine.isLatched())
                {
                    mpcNoteRepeatEngine.setLatched(false);
                    mpcNoteRepeatEngine.setHeld(true);
                }
                else
                {
                    mpcNoteRepeatEngine.setHeld(isPressed);
                }
                mpcNoteRepeatHeld.store(mpcNoteRepeatEngine.isActive());
            }
            else if (action == MpcHardwareAction::PadMute && isPressed)
            {
                if (mpcShiftHeld.load())
                {
                    // Authoritatively unmute all pads on the active track here so listener order never causes
                    // VisualizationPanel to also toggle Track Solo after MpcPadDeckComponent unmutes,
                    // while preserving other tracks' independent pad mutes!
                    const int activeTrack = resolveLegacyActiveMpcTrackIndex();
                    auto& activeSampler = getMpcPadSamplerForTrack(activeTrack);
                    bool unmutedAny = (getMpcTrackPadMuteMask(activeTrack) != 0);
                    setMpcTrackPadMuteMask(activeTrack, 0);
                    for (int p = 0; p < MpcPadSampler::numPads; ++p)
                    {
                        if (activeSampler.isPadMuted(p))
                        {
                            activeSampler.setPadMuted(p, false);
                            unmutedAny = true;
                        }
                    }
                    actionValue = unmutedAny ? 1 : 0;
                }
                else
                {
                    const bool nextMode = !mpcPadMuteMode.load();
                    mpcPadMuteMode.store(nextMode);
                    actionValue = nextMode ? 1 : 0;
                }
            }

            // Instant tactile hardware LED feedback on the pressed/released button
            if (action != MpcHardwareAction::TouchStripTouch)
                mpcController.pulseButtonLed(btnNote, isPressed);

            // Handle core transport actions directly on message thread so Play/Stop/PlayStart/Locate
            // work even when the MPC Pad Deck is closed or Arrange view is active.
            if (isPressed && (action == MpcHardwareAction::Play
                              || action == MpcHardwareAction::PlayStart
                              || action == MpcHardwareAction::Stop
                              || action == MpcHardwareAction::Locate))
            {
                auto alive = aliveToken;
                juce::MessageManager::callAsync([this, alive, action]()
                {
                    if (!alive || !alive->load() || shuttingDown.load())
                        return;

                    if (action == MpcHardwareAction::Play)
                    {
                        if (isPlaying())
                            pause();
                        else
                            play();
                    }
                    else if (action == MpcHardwareAction::PlayStart)
                    {
                        setPlaybackPosition(0.0);
                        play();
                    }
                    else if (action == MpcHardwareAction::Stop)
                    {
                        stop();
                    }
                    else if (action == MpcHardwareAction::Locate)
                    {
                        setPlaybackPosition(0.0);
                    }
                });
            }

            notifyListeners([action, actionValue, isPressed](Listener* l) {
                l->mpcHardwareActionReceived(action, actionValue, isPressed);
            });
            return;
        }

        // Ignore any other channel/SysEx/touch-strip message from MPC control port
        return;
    }

    // =========================================================================
    // PATH 2: Standard MIDI Keyboard / External MIDI Controller
    // (e.g. Focusrite USB MIDI, USB MIDI Keyboard, or MPC 3.5mm TRS "MIDI Port")
    // =========================================================================
    const bool isNoteOn = message.isNoteOn() && message.getVelocity() > 0;
    const bool isNoteOff = message.isNoteOff() || (message.isNoteOn() && message.getVelocity() == 0);
    if (!isNoteOn && !isNoteOff)
        return;

    const int noteNum = message.getNoteNumber();
    const float velocity = isNoteOn ? message.getFloatVelocity() : 0.0f;

    // Ultra-low-latency audio trigger directly on MIDI input thread (bypassed during MIDI Learn).
    // Only route keyboard notes to custom MPC pad samples when the active focus track IS the
    // MPC kit track -- otherwise the external MIDI keyboard plays the selected instrument across
    // all octaves without notes 36..51 being hijacked by a drum kit on another track!
    if (!midiLearnActive.load())
    {
        const int targetTrack = resolveLegacyActiveMpcTrackIndex();
        auto& targetSampler = getMpcPadSamplerForTrack(targetTrack);
        const int kitTrack = mpcPadPlaybackTrack.load();
        const bool sampleOnlyTrack = isTrackMpcSampleOnly(targetTrack);
        const bool hasTrackKit = targetSampler.hasAnyCustomSamples();
        const bool routeKeyboardToCustomKit = sampleOnlyTrack || hasTrackKit || (kitTrack >= 0 && targetTrack == kitTrack);
        const bool padMuteApplies = routeKeyboardToCustomKit || (kitTrack < 0);

        if (isNoteOn)
        {
            const bool blockedByMutedPad = padMuteApplies && isMpcMidiNoteMutedForTrack(targetTrack, noteNum);
            if (!blockedByMutedPad)
            {
                const bool playedPadSample = routeKeyboardToCustomKit && targetSampler.triggerByMidiNote(noteNum, velocity);
                if (!playedPadSample && !sampleOnlyTrack)
                {
                    const juce::ScopedLock sl(tracksLock);
                    if (targetTrack >= 0 && targetTrack < (int)tracks.size() && tracks[(size_t)targetTrack] != nullptr
                        && !tracks[(size_t)targetTrack]->isMpcSampleTrack())
                    {
                        tracks[(size_t)targetTrack]->noteOn(noteNum, velocity);
                    }
                }
            }
        }
        else
        {
            if (routeKeyboardToCustomKit)
                targetSampler.releaseByMidiNote(noteNum);
            const juce::ScopedLock sl(tracksLock);
            if (targetTrack >= 0 && targetTrack < (int)tracks.size() && tracks[(size_t)targetTrack] != nullptr)
                tracks[(size_t)targetTrack]->noteOff(noteNum);
        }
    }

    // Notify UI on message thread (pad glow, MIDI Learn, optional Step Rec)
    notifyListeners([noteNum, velocity, isNoteOn](Listener* l) {
        l->hardwareMidiNoteReceived(noteNum, velocity, isNoteOn);
    });
}

//==============================================================================
// MidiPlayerListener Implementation (for routing MIDI to Tracks)
//==============================================================================

void AudioEngine::midiNoteOn(int channel, int note, float velocity)
{
    midiNoteOnAtOffset(channel, note, velocity, 0);
}

void AudioEngine::midiNoteOnAtOffset(int channel, int note, float velocity, int sampleOffset)
{
    // Slice 21.1 Bar-1 re-trigger guard: ignore late/rewound MIDI Note-Ons once real-time EOS
    // fade-out is queued (never blocks offline bounce).
    if (endOfStreamStopQueued.load(std::memory_order_acquire)
        && !offlineRendering.load(std::memory_order_acquire))
    {
        return;
    }

    // Route MIDI note-on to the appropriate Track, skipping muted or solo-bypassed
    // tracks so SF2/SFZ/Sampler voices never pile up and explode on unmute/unsolo.
    const juce::ScopedLock sl(tracksLock);
    if (channel < 0 || channel >= (int)tracks.size())
        return;

    auto* track = tracks[(size_t)channel].get();
    if (track == nullptr || track->isMuted())
        return;

    bool anySolo = audioTrackEngine.hasAnySoloedTrack();
    if (!anySolo)
    {
        for (const auto& t : tracks)
        {
            if (t && t->isSoloed())
            {
                anySolo = true;
                break;
            }
        }
    }
    if (anySolo && !track->isSoloed())
        return;

    // Route per-track 16-pad sampler choke groups & custom sample playback independently per channel
    auto& trackSampler = getMpcPadSamplerForTrack(channel);
    const bool isSampleTrack = track->isMpcSampleTrack();
    const bool hasTrackKit = trackSampler.hasAnyCustomSamples();
    const int kitTrack = mpcPadPlaybackTrack.load();
    const int activeMpcTrack = mpcPadMidiTrack.load();
    if (isSampleTrack || hasTrackKit || (kitTrack >= 0 && channel == kitTrack) || channel == activeMpcTrack)
    {
        const int mappedPad = trackSampler.findPadIndexForMidiNote(note);
        if (mappedPad >= 0)
        {
            const auto srcCfg = trackSampler.getPadConfig(mappedPad);
            if (srcCfg.muteGroup > 0 || srcCfg.polyphonyMode == MpcPadPolyphonyMode::Mono)
            {
                trackSampler.chokeMatchingPads(mappedPad);
                for (int p = 0; p < MpcPadSampler::numPads; ++p)
                {
                    if (p == mappedPad && srcCfg.polyphonyMode != MpcPadPolyphonyMode::Mono)
                        continue;
                    const auto otherCfg = trackSampler.getPadConfig(p);
                    const bool sameGroup = (srcCfg.muteGroup > 0 && otherCfg.muteGroup == srcCfg.muteGroup);
                    bool targeted = false;
                    for (int mt : srcCfg.muteTargets)
                    {
                        if (mt == p) { targeted = true; break; }
                    }
                    if (sameGroup || targeted || (p == mappedPad && srcCfg.polyphonyMode == MpcPadPolyphonyMode::Mono))
                        track->chokeNote(otherCfg.midiNote, sampleOffset);
                }
            }
        }
    }

    if (isSampleTrack)
    {
        // Dedicated Sample Track exclusively uses its own per-track sampler; never leaks Default Sine
        if (!isMpcMidiNoteMutedForTrack(channel, note))
            trackSampler.triggerByMidiNote(note, velocity);
        return;
    }

    if (hasTrackKit || (kitTrack >= 0 && channel == kitTrack))
    {
        if (isMpcMidiNoteMutedForTrack(channel, note))
            return;
        if (trackSampler.triggerByMidiNote(note, velocity))
            return;
    }
    else if (kitTrack < 0 && channel == activeMpcTrack)
    {
        // Live Pad Mute also suppresses sequenced TrackNote pads when no custom WAV kit is bound
        if (isMpcMidiNoteMutedForTrack(channel, note))
            return;
    }

    track->noteOn(note, velocity, sampleOffset);
}

void AudioEngine::midiNoteOff(int channel, int note)
{
    midiNoteOffAtOffset(channel, note, 0);
}

void AudioEngine::midiNoteOffAtOffset(int channel, int note, int sampleOffset)
{
    // Release gated NoteOn custom pad voices on this channel's independent sampler (O(1) idle skip)
    if (channel >= 0 && channel < kMaxFastTrackSlots)
    {
        auto& trackSampler = perTrackPadSamplers[static_cast<size_t>(channel)];
        if (trackSampler.hasActiveVoicesAtomic())
            trackSampler.releaseByMidiNote(note);
    }

    // Route MIDI note-off to the appropriate Track
    if (auto* track = getTrack(channel))
    {
        track->noteOff(note, sampleOffset);
    }
}

void AudioEngine::midiPitchWheel(int channel, int pitchWheelValue, int sampleOffset)
{
    // Lock-free, zero-allocation audio-thread dispatch via fastTrackSlots
    if (channel < 0 || channel >= kMaxFastTrackSlots)
        return;

    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    if (auto* track = fastTrackSlots[(size_t)channel].load(std::memory_order_seq_cst))
        track->setPitchWheel(pitchWheelValue, sampleOffset);
}

void AudioEngine::midiControlChange(int channel, int controllerNumber, int controllerValue, int sampleOffset)
{
    // Lock-free, zero-allocation audio-thread dispatch via fastTrackSlots
    if (channel < 0 || channel >= kMaxFastTrackSlots)
        return;

    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    if (auto* track = fastTrackSlots[(size_t)channel].load(std::memory_order_seq_cst))
        track->handleControlChange(controllerNumber, controllerValue, sampleOffset);
}

void AudioEngine::midiAftertouch(int channel, float pressure01, int sampleOffset)
{
    // Lock-free, zero-allocation audio-thread dispatch via fastTrackSlots
    if (channel < 0 || channel >= kMaxFastTrackSlots)
        return;

    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    if (auto* track = fastTrackSlots[(size_t)channel].load(std::memory_order_seq_cst))
        track->setAftertouch(pressure01, sampleOffset);
}

void AudioEngine::midiProgramChange(int channel, int program, int bank)
{
    if (auto* track = getTrack(channel))
    track->handleProgramChange(program, bank);
}

//==============================================================================
// Listener Management
//==============================================================================

void AudioEngine::addListener(Listener* listener)
{
    listeners.add(listener);
}

void AudioEngine::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

void AudioEngine::addVisualizationListener(VisualizationListener* listener)
{
    if (listener == nullptr)
        return;

    // Avoid duplicate registration
    for (auto& slot : visualizationListeners)
    {
        if (slot.load(std::memory_order_acquire) == listener)
            return;
    }

    // Find an empty slot (lock-free for audio thread safety)
    for (auto& slot : visualizationListeners)
    {
        VisualizationListener* expected = nullptr;
        if (slot.compare_exchange_strong(expected, listener,
                                         std::memory_order_seq_cst,
                                         std::memory_order_acquire))
            return;
    }
    DBG("AudioEngine: Warning - max visualization listeners reached!");
}

void AudioEngine::removeVisualizationListener(VisualizationListener* listener)
{
    if (listener == nullptr)
        return;

    // Clear all matching slots before waiting for any in-flight audio callback
    bool removed = false;
    for (auto& slot : visualizationListeners)
    {
        VisualizationListener* expected = listener;
        if (slot.compare_exchange_strong(expected, nullptr,
                                         std::memory_order_seq_cst,
                                         std::memory_order_acquire))
        {
            removed = true;
        }
    }

    // Ensure no audio thread is still mid-call on `listener` before returning
    if (removed && !gInVisualizationCallbackOnThisThread)
    {
        while (activeVisualizationCallbacks.load(std::memory_order_seq_cst) > 0)
            std::this_thread::yield();
    }
}

void AudioEngine::timerCallback()
{
    if (shuttingDown.load(std::memory_order_acquire))
        return;

    if (pendingLoopWrapNotify.exchange(false, std::memory_order_acq_rel))
    {
        notifyListeners([](Listener* l) {
            l->transportLoopWrapped();
        });
    }
}

void AudioEngine::notifyListeners(std::function<void(Listener*)> callback)
{
    if (shuttingDown.load())
        return;

    // Ensure we're on the message thread for listener callbacks
    if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
    {
        if (mm->isThisTheMessageThread())
        {
            for (int i = listeners.size(); --i >= 0;)
                if (auto* l = listeners.getListeners()[i])
                    callback(l);
        }
        else
        {
            auto alive = aliveToken;
            juce::MessageManager::callAsync([this, alive, callback]() {
                if (!alive || !alive->load() || shuttingDown.load())
                    return;
                for (int i = listeners.size(); --i >= 0;)
                    if (auto* l = listeners.getListeners()[i])
                        callback(l);
            });
        }
    }
}

//==============================================================================
// MIDI Playback
//==============================================================================

void AudioEngine::resetAllTracksToCleanState()
{
    clearAllLiveFxChains();
    clearAllTrackSynthAuditionState();
    resetAllMpcPadSamplersToDefaults();

    {
        const juce::ScopedLock sl(tracksLock);
        for (auto& track : tracks)
        {
            if (track)
                track->resetToCleanState();
        }
    }

    masterRmsLevel.store(0.0f);
    masterPeakLevel.store(0.0f);
    masterStereoMeters.reset();
    auxReturnMeterA.reset();
    auxReturnMeterB.reset();
    directVocalTrackRms.store(0.0f);

    masterBusDspResetPending.store(true, std::memory_order_release);
    if ((!initialised.load(std::memory_order_acquire) || offlineRendering.load(std::memory_order_acquire))
        && activeAudioCallbacks.load(std::memory_order_acquire) == 0)
    {
        masterLimiter.reset();
        liveMixRoomReverb.reset();
        liveMixRoomReverbDirty = false;
        roomPolishSmootherInitialized = false;
        auxReverbProcessor.reset();
        auxDelayProcessor.reset();
        auxReturnADirty = false;
        auxReturnBDirty = false;
        auxReturnASilentTailSamples = 0;
        auxReturnBSilentTailSamples = 0;
    }
    collectRetiredLiveFxChains();
}

bool AudioEngine::loadMidiFile(const juce::File& midiFile)
{
    DBG("AudioEngine::loadMidiFile - " << midiFile.getFullPathName());
    
    // Stop playback and reset all 16 MIDI tracks to a clean slate before loading the new song
    stop();
    clearLoadedAudioFile();
    preferLiveTracksMix = false;
    resetAllTracksToCleanState();
    
    bool success = midiPlayer.loadMidiFile(midiFile);
    
    if (success)
    {
        // Non-blocking: apply GM SoundFont presets immediately if already preloaded,
        // otherwise queue application for when background FluidR3_GM.sf2 preload completes.
        applyDefaultGmPresetsForLoadedMidi(false, false);
        DBG("AudioEngine: Loaded MIDI file - " << midiFile.getFileName());
        DBG("  Duration: " << midiPlayer.getTotalDuration() << "s");
        DBG("  BPM: " << midiPlayer.getBPM());
        DBG("  hasMidiLoaded now: " << (midiPlayer.hasMidiLoaded() ? "YES" : "NO"));
    }
    else
    {
        DBG("AudioEngine: FAILED to load MIDI file!");
    }
    
    return success;
}

bool AudioEngine::loadAudioFile(const juce::File& audioFile)
{
    DBG("AudioEngine::loadAudioFile - " << audioFile.getFullPathName());

    stop();
    clearLoadedAudioFile();

    if (!audioFile.existsAsFile())
    {
        DBG("AudioEngine: Audio file does not exist: " << audioFile.getFullPathName());
        return false;
    }

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(audioFile));
    if (reader == nullptr)
    {
        DBG("AudioEngine: Failed to create audio reader for " << audioFile.getFileName());
        return false;
    }

    const double sourceSampleRate = reader->sampleRate;
    auto newReaderSource = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);

    audioReaderSource = std::move(newReaderSource);
    audioTransportSource.setSource(audioReaderSource.get(), 0, nullptr, sourceSampleRate);
    audioTransportSource.setPosition(0.0);

    if (currentSampleRate > 0.0 && currentBufferSize > 0)
    {
        audioTransportSource.prepareToPlay(currentBufferSize, currentSampleRate);
        audioResamplingSource.prepareToPlay(currentBufferSize, currentSampleRate);
    }
    audioResamplingSource.setResamplingRatio(playbackRateRatio.load());
    audioResamplingSource.flushBuffers();

    audioFileLoaded = true;
    {
        const juce::ScopedLock sl(midiInputLock);
        loadedAudioFile = audioFile;
    }
    preferLiveTracksMix = false;
    masterWavSoloGateResetRequested.store(true, std::memory_order_release);
    transportStoppedSinceLastBlock.store(true, std::memory_order_release);
    seekOrLoopDeclickPending.store(false, std::memory_order_release);
    {
        const juce::ScopedLock sl(tracksLock);
        for (auto& track : tracks)
        {
            if (track)
                track->resetMeters();
        }
    }
    auxReturnMeterA.reset();
    auxReturnMeterB.reset();

    DBG("AudioEngine: Loaded audio file - " << audioFile.getFileName()
        << " (" << audioTransportSource.getLengthInSeconds() << "s)");
    return true;
}

void AudioEngine::loadMidiData(const juce::MidiFile& midi, bool resetTracks)
{
    stop();
    clearLoadedAudioFile();
    if (resetTracks)
        resetAllTracksToCleanState();
    midiPlayer.setMidiData(midi);
    DBG("AudioEngine: Loaded MIDI data from memory (resetTracks=" << (resetTracks ? "true" : "false") << ")");
}

void AudioEngine::updateMidiDataPreservingTransport(const juce::MidiFile& midi)
{
    const bool wasPlaying = (transportState.load() == TransportState::Playing);
    midiPlayer.setMidiDataPreservingPosition(midi, recordingArmed.load());

    if (wasPlaying && !isUsingAudioFilePlayback() && !midiPlayer.isPlaying())
        midiPlayer.setPlaying(true);

    DBG("AudioEngine: Updated MIDI data in place (preserving WAV & live playhead @ "
        << midiPlayer.getPosition() << "s)");
}

void AudioEngine::clearMidiFile()
{
    stop();
    midiPlayer.clearMidiFile();
}

void AudioEngine::clearLoadedAudioFile()
{
    audioTransportSource.stop();
    audioTransportSource.setSource(nullptr);
    audioResamplingSource.flushBuffers();
    audioReaderSource.reset();
    audioFileLoaded = false;
    masterWavSoloGateResetRequested.store(true, std::memory_order_release);
    {
        const juce::ScopedLock sl(midiInputLock);
        loadedAudioFile = juce::File();
    }
}

bool AudioEngine::hasMidiLoaded() const
{
    return midiPlayer.hasMidiLoaded();
}

juce::String AudioEngine::getPlaybackDebugStatus() const
{
    juce::String status;
    auto state = transportState.load();
    status += (state == TransportState::Playing) ? "PLAY " : "STOP ";
    status += testToneEnabled.load() ? "TT " : "";
    status += audioFileLoaded.load() ? "AUDIO " : "";
    status += "E:" + juce::String(midiPlayer.getNumEvents()) + " ";
    status += "L:" + juce::String(midiPlayer.getLastMaxSample(), 3) + " ";
    status += juce::String(getPlaybackPosition(), 1) + "s";
    return status;
}

bool AudioEngine::renderToWavFile(const juce::File& outputFile, double sampleRate, int bitDepth)
{
    if (outputFile == juce::File())
    {
        DBG("AudioEngine::renderToWavFile - Empty output file path");
        return false;
    }

    if (audioRecordingActive.load())
    {
        DBG("AudioEngine::renderToWavFile - Cannot bounce while audio recording is active");
        return false;
    }

    const juce::ScopedLock renderLock(offlineRenderLock);

    // Pause live audio device callbacks safely while we run deterministic offline DSP
    offlineRendering.store(true, std::memory_order_release);
    const juce::int64 waitStartMs = juce::Time::getMillisecondCounter();
    while (activeAudioCallbacks.load(std::memory_order_acquire) > 0
           && (juce::Time::getMillisecondCounter() - waitStartMs) < 500)
    {
        std::this_thread::yield();
    }

    // Snapshot all live playback/transport/DSP state and guarantee restoration on ANY exit path
    const TransportState savedTransportState = transportState.load();
    const double savedSampleRate = currentSampleRate;
    const int savedBufferSize = currentBufferSize;
    const bool savedUsingFreeClock = usingFreeRunningClock.load();
    const double savedFreeRunningPos = freeRunningPositionSeconds.load();
    const bool savedMidiPlaying = midiPlayer.isPlaying();
    const double savedMidiPosition = midiPlayer.getPosition();
    const bool savedMidiExtendBeyondEnd = midiPlayer.isExtendBeyondEnd();
    const double savedRateRatio = playbackRateRatio.load();
    const double savedNativeBpm = nativeAudioBpm.load();

    struct LiveStateRestorer
    {
        AudioEngine& engine;
        TransportState transportState;
        double sampleRate;
        int bufferSize;
        bool usingFreeClock;
        double freeRunningPos;
        bool midiPlaying;
        double midiPosition;
        bool midiExtendBeyondEnd;
        double rateRatio;
        bool needsDspRestore = false;

        ~LiveStateRestorer()
        {
            if (needsDspRestore)
            {
                engine.allTracksNotesOff(false);
                engine.allMpcPadSamplersNotesOff();
                engine.audioTrackEngine.resetAllTrackDspStates();
                engine.audioTrackEngine.resetClickPhase();
                engine.tonalBalanceEQ.reset();
                engine.masterLimiter.reset();
                engine.liveMixRoomReverb.reset();
                engine.liveMixRoomReverbDirty = false;
                engine.masterWavSoloGateResetRequested.store(true, std::memory_order_release);
                engine.masterSmoothersResetRequested.store(true, std::memory_order_release);
                engine.roomPolishResetRequested.store(true, std::memory_order_release);
                engine.resetAllLiveFxDspStates();

                {
                    const juce::ScopedLock sl(engine.tracksLock);
                    for (auto& track : engine.tracks)
                    {
                        if (track)
                        {
                            track->setHostedPluginNonRealtime(false);
                            track->snapSmoothersOnNextBlock();
                        }
                    }
                }

                if (sampleRate > 0.0 && bufferSize > 0)
                {
                    engine.midiPlayer.prepareToPlay(sampleRate, bufferSize);
                    {
                        const juce::ScopedLock sl(engine.tracksLock);
                        for (auto& track : engine.tracks)
                        {
                            if (track)
                                track->prepareToPlay(sampleRate, bufferSize);
                        }
                    }
                    for (auto& padSampler : engine.perTrackPadSamplers)
                        padSampler.prepareToPlay(sampleRate, bufferSize);
                    engine.chopPreviewSampler.prepareToPlay(sampleRate, bufferSize);
                    engine.audioTrackEngine.prepareToPlay(sampleRate, bufferSize);
                    engine.tonalBalanceEQ.prepare(sampleRate, bufferSize);
                    engine.masterLimiter.prepare(sampleRate, juce::jmax(2048, bufferSize * 2));
                    engine.liveMixRoomReverb.setSampleRate(sampleRate);
                    engine.liveMixRoomReverb.setParameters(AudioEngine::getLiveMixRoomReverbParams());
                    engine.liveMixRoomReverb.reset();
                }
                else
                {
                    const juce::ScopedLock sl(engine.tracksLock);
                    for (auto& track : engine.tracks)
                    {
                        if (track && track->isUsingHostedPlugin())
                            track->prepareToPlay(44100.0, 512);
                    }
                }

                engine.midiPlayer.setExtendBeyondEnd(midiExtendBeyondEnd);
                engine.midiPlayer.setTempoMultiplier(rateRatio);
                engine.midiPlayer.setPosition(midiPosition);
                engine.midiPlayer.setPlaying(midiPlaying);
                engine.usingFreeRunningClock.store(usingFreeClock);
                engine.freeRunningPositionSeconds.store(freeRunningPos);
                engine.transportState.store(transportState);
            }
            engine.offlineRendering.store(false, std::memory_order_release);
        }
    } restorer {
        *this,
        savedTransportState,
        savedSampleRate,
        savedBufferSize,
        savedUsingFreeClock,
        savedFreeRunningPos,
        savedMidiPlaying,
        savedMidiPosition,
        savedMidiExtendBeyondEnd,
        savedRateRatio,
        false
    };

    const double renderSr = (sampleRate > 0.0)
        ? sampleRate
        : (savedSampleRate > 0.0 ? savedSampleRate : 44100.0);
    const int clampedBits = (bitDepth == 16 || bitDepth == 24 || bitDepth == 32) ? bitDepth : 24;
    const double safeRatio = juce::jlimit(0.25, 4.0, savedRateRatio > 0.0 ? savedRateRatio : 1.0);
    const double safeBpm = juce::jlimit(20.0, 320.0, savedNativeBpm > 0.0 ? savedNativeBpm : 120.0);

    const bool useMasterWav = isUsingAudioFilePlayback();
    const bool useMidi = !useMasterWav && midiPlayer.hasMidiLoaded();
    const bool hasClips = audioTrackEngine.hasAnyClips();

    if (!useMasterWav && !useMidi && !hasClips)
    {
        DBG("AudioEngine::renderToWavFile - No playable content (Master WAV, MIDI, or Audio Clips)");
        return false;
    }

    // Ensure GM SoundFont presets finish loading before offline MIDI mixdown so we never fall back to sine
    if (useMidi && (defaultGmSf2Loading.load() || pendingGmPresetApplication.load()))
        applyDefaultGmPresetsForLoadedMidi(true, true);

    // Prepare dedicated offline Master WAV reader (never touches live audioTransportSource!)
    std::unique_ptr<juce::AudioFormatReaderSource> offlineWavSource;
    std::unique_ptr<juce::ResamplingAudioSource> offlineWavResampler;
    double offlineWavWallDurationSec = 0.0;
    if (useMasterWav)
    {
        const juce::File wavFile = getLoadedAudioFile();
        if (wavFile.existsAsFile())
        {
            std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(wavFile));
            if (reader != nullptr && reader->lengthInSamples > 0 && reader->sampleRate > 0.0)
            {
                const double srcSr = reader->sampleRate;
                const double srcLenSec = static_cast<double>(reader->lengthInSamples) / srcSr;
                offlineWavWallDurationSec = srcLenSec / safeRatio;

                offlineWavSource = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
                offlineWavSource->setLooping(false);
                offlineWavResampler = std::make_unique<juce::ResamplingAudioSource>(offlineWavSource.get(), false, 2);
                offlineWavResampler->setResamplingRatio((srcSr / renderSr) * safeRatio);
                offlineWavResampler->prepareToPlay(512, renderSr);
            }
        }

        if (offlineWavResampler == nullptr && !hasClips)
        {
            DBG("AudioEngine::renderToWavFile - Backing Master WAV is missing or unreadable and no Audio Clips exist");
            return false;
        }
    }

    const double nativeDurationSec = getTotalDuration();
    const double wallContentDurationSec = nativeDurationSec / safeRatio;
    if (wallContentDurationSec <= 0.0001)
    {
        DBG("AudioEngine::renderToWavFile - Zero total duration");
        return false;
    }

    // Snapshot and build fresh offline clones of active Live Mix FX chains at (renderSr, kBlockSize)
    // so offline bounce has 100% parity with live playback and zero shared state with live callbacks.
    constexpr int kBlockSize = 512;

    auto cloneChainForOffline = [renderSr, kBlockSize](const AudioTrackEngine::TrackFxChainPtr& src) -> AudioTrackEngine::TrackFxChainPtr
    {
        if (!src || !src->hasActiveFx() || src->sourceJson.isEmpty())
            return nullptr;
        const juce::String currentJson = src->exportCurrentJson();
        if (currentJson.isEmpty())
            return nullptr;
        return AudioTrackEngine::buildPreparedFxChain(juce::JSON::parse(currentJson), renderSr, kBlockSize);
    };

    AudioTrackEngine::TrackFxChainPtr offlineMasterFx = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusMaster));
    AudioTrackEngine::TrackFxChainPtr offlineDrumsFx;
    AudioTrackEngine::TrackFxChainPtr offlineBassFx;
    AudioTrackEngine::TrackFxChainPtr offlineMelodicFx;
    std::vector<AudioTrackEngine::TrackFxChainPtr> offlineTrackFx;

    bool hasAnyLiveFxTail = (offlineMasterFx != nullptr && offlineMasterFx->hasAnyTail);
    bool hasAnyAuxSendA = audioTrackEngine.hasAnyActiveAuxSend(0);
    bool hasAnyAuxSendB = audioTrackEngine.hasAnyActiveAuxSend(1);

    if (!useMasterWav)
    {
        offlineDrumsFx   = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusDrums));
        offlineBassFx    = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusBass));
        offlineMelodicFx = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusMelodic));

        if ((offlineDrumsFx != nullptr && offlineDrumsFx->hasAnyTail)
            || (offlineBassFx != nullptr && offlineBassFx->hasAnyTail)
            || (offlineMelodicFx != nullptr && offlineMelodicFx->hasAnyTail))
        {
            hasAnyLiveFxTail = true;
        }

        std::vector<juce::String> trackFxJsons;
        {
            const juce::ScopedLock sl(tracksLock);
            trackFxJsons.resize(tracks.size());
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                if (tracks[i])
                {
                    if (!tracks[i]->isMuted())
                    {
                        if (tracks[i]->getAuxSendLevel(0) > 1.0e-4f)
                            hasAnyAuxSendA = true;
                        if (tracks[i]->getAuxSendLevel(1) > 1.0e-4f)
                            hasAnyAuxSendB = true;
                    }
                    if (auto tfx = tracks[i]->getFxChainSnapshot())
                    {
                        if (tfx->hasActiveFx() && tfx->sourceJson.isNotEmpty())
                            trackFxJsons[i] = tfx->exportCurrentJson();
                    }
                }
            }
        }

        offlineTrackFx.resize(trackFxJsons.size());
        for (size_t i = 0; i < trackFxJsons.size(); ++i)
        {
            if (trackFxJsons[i].isNotEmpty())
            {
                offlineTrackFx[i] = AudioTrackEngine::buildPreparedFxChain(
                    juce::JSON::parse(trackFxJsons[i]), renderSr, kBlockSize);
                if (offlineTrackFx[i] != nullptr && offlineTrackFx[i]->hasAnyTail)
                    hasAnyLiveFxTail = true;
            }
        }
    }

    if (hasAnyAuxSendA || hasAnyAuxSendB)
        hasAnyLiveFxTail = true;

    const bool offlineDrumsFxActive   = (offlineDrumsFx != nullptr && offlineDrumsFx->hasActiveFx());
    const bool offlineBassFxActive    = (offlineBassFx != nullptr && offlineBassFx->hasActiveFx());
    const bool offlineMelodicFxActive = (offlineMelodicFx != nullptr && offlineMelodicFx->hasActiveFx());
    const bool offlineAnyBusFxActive  = offlineDrumsFxActive || offlineBassFxActive || offlineMelodicFxActive;
    const bool offlineUserReverbActive = (offlineMasterFx != nullptr && offlineMasterFx->hasActiveReverb())
                                      || (offlineDrumsFx != nullptr && offlineDrumsFx->hasActiveReverb())
                                      || (offlineBassFx != nullptr && offlineBassFx->hasActiveReverb())
                                      || (offlineMelodicFx != nullptr && offlineMelodicFx->hasActiveReverb())
                                      || hasAnyAuxSendA;

    // Add clean 1.0 s reverb/release tail (extended to 2.0 s when live reverb/delay/chorus tail FX are active)
    const double kTailSeconds = hasAnyLiveFxTail ? 2.0 : 1.0;
    const int64_t totalRenderSamples = static_cast<int64_t>(std::ceil((wallContentDurationSec + kTailSeconds) * renderSr));
    if (totalRenderSamples <= 0)
        return false;

    DBG("AudioEngine::renderToWavFile - Full mixdown " << wallContentDurationSec << "s (+"
        << kTailSeconds << "s tail) @ " << renderSr << " Hz / " << clampedBits
        << "-bit to " << outputFile.getFullPathName());

    // Prepare output file & streaming WAV writer before touching DSP state
    outputFile.getParentDirectory().createDirectory();
    outputFile.deleteFile();
    std::unique_ptr<juce::FileOutputStream> outStream(outputFile.createOutputStream());
    if (outStream == nullptr || !outStream->openedOk())
    {
        DBG("AudioEngine::renderToWavFile - Could not create output file");
        return false;
    }

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(outStream.get(), renderSr, 2, clampedBits, {}, 0));
    if (writer == nullptr)
    {
        DBG("AudioEngine::renderToWavFile - Could not create WAV writer");
        return false;
    }
    outStream.release(); // writer now owns outStream

    // Prepare all live engine DSP modules cleanly for deterministic offline bounce at renderSr
    restorer.needsDspRestore = true;

    allTracksNotesOff(false);
    allMpcPadSamplersNotesOff();
    audioTrackEngine.resetAllTrackDspStates();
    tonalBalanceEQ.reset();

    midiPlayer.prepareToPlay(renderSr, kBlockSize);
    {
        const juce::ScopedLock sl(tracksLock);
        for (auto& track : tracks)
        {
            if (track)
            {
                track->setHostedPluginNonRealtime(true);
                track->prepareToPlay(renderSr, kBlockSize);
            }
        }
    }
    for (auto& padSampler : perTrackPadSamplers)
        padSampler.prepareToPlay(renderSr, kBlockSize);
    chopPreviewSampler.prepareToPlay(renderSr, kBlockSize);
    audioTrackEngine.prepareToPlay(renderSr, kBlockSize);
    tonalBalanceEQ.prepare(renderSr, kBlockSize);

    if (useMidi)
    {
        midiPlayer.setExtendBeyondEnd(false);
        midiPlayer.setTempoMultiplier(safeRatio);
        midiPlayer.setPosition(0.0);
        midiPlayer.setPlaying(true);
    }

    const bool anyAudioSolo = audioTrackEngine.hasAnySoloedTrack();
    bool anyMidiSolo = false;
    if (!useMasterWav)
    {
        const juce::ScopedLock sl(tracksLock);
        for (const auto& track : tracks)
        {
            if (track && track->isSoloed())
            {
                anyMidiSolo = true;
                break;
            }
        }
    }
    const bool anyGlobalSolo = anyAudioSolo || anyMidiSolo;

    juce::AudioBuffer<float> blockBuffer(2, kBlockSize);
    juce::AudioBuffer<float> midiScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineTrackFxScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineDrumsScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineBassScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineMelodicScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineAuxSendA(2, kBlockSize);
    juce::AudioBuffer<float> offlineAuxSendB(2, kBlockSize);
    juce::MidiBuffer offlineFxMidi;
    juce::MidiBuffer offlineAuxMidi;
    LookaheadBrickwallLimiter bounceLimiter;
    bounceLimiter.prepare(renderSr, kBlockSize);
    juce::Reverb bounceRoomReverb;
    bounceRoomReverb.setSampleRate(renderSr);
    bounceRoomReverb.setParameters(getLiveMixRoomReverbParams());
    bounceRoomReverb.reset();

    Audio::ReverbProcessor offlineAuxReverb;
    offlineAuxReverb.setRoomSize(auxReverbSize.load(std::memory_order_relaxed));
    offlineAuxReverb.setDamping(auxReverbDamping.load(std::memory_order_relaxed));
    offlineAuxReverb.setWetLevel(kAuxReverbUnityWetLevel);
    offlineAuxReverb.setDryLevel(0.0f);
    offlineAuxReverb.setWidth(1.0f);
    offlineAuxReverb.prepareToPlay(renderSr, kBlockSize);
    offlineAuxReverb.reset();

    Audio::DelayProcessor offlineAuxDelay;
    offlineAuxDelay.setDelayTime(auxDelayTimeMs.load(std::memory_order_relaxed));
    offlineAuxDelay.setFeedback(auxDelayFeedback.load(std::memory_order_relaxed));
    offlineAuxDelay.setWetLevel(1.0f);
    offlineAuxDelay.setDryLevel(0.0f);
    offlineAuxDelay.prepareToPlay(renderSr, kBlockSize);
    offlineAuxDelay.reset();

    const float offlineAuxRetGainA = auxReturnAMuted.load(std::memory_order_relaxed)
        ? 0.0f
        : auxReturnALevel.load(std::memory_order_relaxed);
    const float offlineAuxRetGainB = auxReturnBMuted.load(std::memory_order_relaxed)
        ? 0.0f
        : auxReturnBLevel.load(std::memory_order_relaxed);

    double wallElapsedSec = 0.0;
    double blockStartNativeSec = 0.0;
    bool midiReleasedForTail = false;
    bool writeOk = true;

    for (int64_t samplePos = 0; samplePos < totalRenderSamples; samplePos += kBlockSize)
    {
        const int numSamples = static_cast<int>(juce::jmin<int64_t>(kBlockSize, totalRenderSamples - samplePos));
        blockBuffer.clear(0, numSamples);
        offlineAuxSendA.clear(0, numSamples);
        offlineAuxSendB.clear(0, numSamples);

        // 1. Active Backing Source: Master WAV OR Live MIDI Tracks + MPC Pad Sampler
        if (useMasterWav)
        {
            if (offlineWavResampler != nullptr && wallElapsedSec < offlineWavWallDurationSec + (2.0 / renderSr))
            {
                juce::AudioSourceChannelInfo info(&blockBuffer, 0, numSamples);
                offlineWavResampler->getNextAudioBlock(info);

                // Hard-zero any samples past the exact Master WAV end so tail is pure reverb/clips
                const double blockEndWallSec = wallElapsedSec + static_cast<double>(numSamples) / renderSr;
                if (blockEndWallSec > offlineWavWallDurationSec)
                {
                    const int validSamples = juce::jlimit(
                        0, numSamples,
                        static_cast<int>(std::floor((offlineWavWallDurationSec - wallElapsedSec) * renderSr)));
                    if (validSamples < numSamples)
                        blockBuffer.clear(validSamples, numSamples - validSamples);
                }

                // Honor Audio Track solo: silence Master WAV if an Audio Track is soloed
                if (anyAudioSolo)
                    blockBuffer.clear(0, numSamples);
            }
        }
        else
        {
            if (useMidi)
            {
                if (midiPlayer.isPlaying())
                {
                    midiScratch.clear(0, numSamples);
                    midiPlayer.renderNextBlock(midiScratch, numSamples);
                    for (int ch = 0; ch < 2; ++ch)
                        blockBuffer.addFrom(ch, 0, midiScratch, ch, 0, numSamples);
                }
                else if (!midiReleasedForTail)
                {
                    // Release sustaining MIDI notes cleanly when entering tail / Audio-clip-only continuation
                    allTracksNotesOff(true);
                    midiReleasedForTail = true;
                }
            }

            {
                const juce::ScopedLock sl(tracksLock);
                if (offlineDrumsFxActive)   offlineDrumsScratch.clear(0, numSamples);
                if (offlineBassFxActive)    offlineBassScratch.clear(0, numSamples);
                if (offlineMelodicFxActive) offlineMelodicScratch.clear(0, numSamples);

                for (size_t i = 0; i < tracks.size(); ++i)
                {
                    auto& track = tracks[i];
                    if (!track)
                        continue;
                    if (anyGlobalSolo && !track->isSoloed())
                    {
                        track->discardPendingMidiAndSilence();
                        continue;
                    }

                    const AudioTrackEngine::TrackFxChainPtr& trackFx = (i < offlineTrackFx.size())
                        ? offlineTrackFx[i]
                        : AudioTrackEngine::TrackFxChainPtr{};
                    const bool trackFxActive = (trackFx != nullptr && trackFx->hasActiveFx());

                    if (!trackFxActive && !offlineAnyBusFxActive)
                    {
                        track->renderNextBlock(blockBuffer, 0, numSamples,
                                               nullptr, 0,
                                               &offlineAuxSendA, &offlineAuxSendB);
                        continue;
                    }

                    if (track->isMuted())
                    {
                        track->discardPendingMidiAndSilence();
                        continue;
                    }

                    juce::AudioBuffer<float>* targetBusScratch = nullptr;
                    if (offlineAnyBusFxActive)
                    {
                        const int busIdx = track->getEffectiveBusGroupIndex();
                        if (busIdx == kLiveFxBusDrums && offlineDrumsFxActive)
                            targetBusScratch = &offlineDrumsScratch;
                        else if (busIdx == kLiveFxBusBass && offlineBassFxActive)
                            targetBusScratch = &offlineBassScratch;
                        else if (busIdx == kLiveFxBusMelodic && offlineMelodicFxActive)
                            targetBusScratch = &offlineMelodicScratch;
                    }

                    if (!trackFxActive)
                    {
                        if (targetBusScratch != nullptr)
                            track->renderNextBlock(*targetBusScratch, 0, numSamples,
                                                   nullptr, 0,
                                                   &offlineAuxSendA, &offlineAuxSendB);
                        else
                            track->renderNextBlock(blockBuffer, 0, numSamples,
                                                   nullptr, 0,
                                                   &offlineAuxSendA, &offlineAuxSendB);
                    }
                    else if (numSamples > 0)
                    {
                        offlineTrackFxScratch.clear(0, numSamples);
                        track->renderNextBlock(offlineTrackFxScratch, 0, numSamples);
                        trackFx->processChunked(offlineTrackFxScratch, 0, numSamples, offlineFxMidi);

                        const float sA = track->getAuxSendLevel(0);
                        if (sA > 1.0e-5f)
                        {
                            offlineAuxSendA.addFrom(0, 0, offlineTrackFxScratch, 0, 0, numSamples, sA);
                            offlineAuxSendA.addFrom(1, 0, offlineTrackFxScratch, 1, 0, numSamples, sA);
                        }
                        const float sB = track->getAuxSendLevel(1);
                        if (sB > 1.0e-5f)
                        {
                            offlineAuxSendB.addFrom(0, 0, offlineTrackFxScratch, 0, 0, numSamples, sB);
                            offlineAuxSendB.addFrom(1, 0, offlineTrackFxScratch, 1, 0, numSamples, sB);
                        }

                        if (targetBusScratch != nullptr)
                        {
                            targetBusScratch->addFrom(0, 0, offlineTrackFxScratch, 0, 0, numSamples);
                            targetBusScratch->addFrom(1, 0, offlineTrackFxScratch, 1, 0, numSamples);
                        }
                        else
                        {
                            blockBuffer.addFrom(0, 0, offlineTrackFxScratch, 0, 0, numSamples);
                            blockBuffer.addFrom(1, 0, offlineTrackFxScratch, 1, 0, numSamples);
                        }
                    }
                }

                if (offlineAnyBusFxActive && numSamples > 0)
                {
                    if (offlineDrumsFxActive)
                    {
                        offlineDrumsFx->processChunked(offlineDrumsScratch, 0, numSamples, offlineFxMidi);
                        blockBuffer.addFrom(0, 0, offlineDrumsScratch, 0, 0, numSamples);
                        blockBuffer.addFrom(1, 0, offlineDrumsScratch, 1, 0, numSamples);
                    }
                    if (offlineBassFxActive)
                    {
                        offlineBassFx->processChunked(offlineBassScratch, 0, numSamples, offlineFxMidi);
                        blockBuffer.addFrom(0, 0, offlineBassScratch, 0, 0, numSamples);
                        blockBuffer.addFrom(1, 0, offlineBassScratch, 1, 0, numSamples);
                    }
                    if (offlineMelodicFxActive)
                    {
                        offlineMelodicFx->processChunked(offlineMelodicScratch, 0, numSamples, offlineFxMidi);
                        blockBuffer.addFrom(0, 0, offlineMelodicScratch, 0, 0, numSamples);
                        blockBuffer.addFrom(1, 0, offlineMelodicScratch, 1, 0, numSamples);
                    }
                }
            }

            // Apply the exact same subtle Live Mix MIDI room polish guard as real-time processAudioBlock
            // (Per-track MPC 16-Pad Samplers have already rendered through Track::renderNextBlock above!)
            if (useMidi && numSamples > 0 && !offlineUserReverbActive)
            {
                bounceRoomReverb.processStereo(blockBuffer.getWritePointer(0),
                                               blockBuffer.getWritePointer(1),
                                               numSamples);
            }
        }

        // 2. All Linear Audio Tracks (clips, fades, gain, Trim/Phase/HPF, per-track live FX inserts,
        //    Vol/Pan, unified Mute/Solo -- NEVER live mic input and NEVER metronome click!)
        {
            AudioTrackEngine::RenderContext audioCtx;
            audioCtx.sampleRate = renderSr;
            audioCtx.numSamples = numSamples;
            audioCtx.transportPlaying = true;
            audioCtx.blockStartSeconds = blockStartNativeSec;
            audioCtx.nativeBpm = safeBpm;
            audioCtx.playbackRateRatio = safeRatio;
            audioCtx.anySoloExternal = anyMidiSolo;
            audioCtx.audioRecordingActive = false;
            audioCtx.renderMetronome = false;
            audioCtx.inputBuffer = nullptr;
            audioCtx.inputStartSample = 0;
            audioCtx.auxSendABuffer = &offlineAuxSendA;
            audioCtx.auxSendBBuffer = &offlineAuxSendB;

            audioTrackEngine.renderNextBlock(audioCtx, blockBuffer, 0, nullptr);
        }

        // 2b. Offline Aux Return A (Reverb) & Return B (Delay) Buses (pre-Master FX / EQ / Gain / Limiter)
        if (hasAnyAuxSendA && numSamples > 0)
        {
            juce::AudioBuffer<float> auxAView(offlineAuxSendA.getArrayOfWritePointers(), 2, numSamples);
            offlineAuxMidi.clear();
            offlineAuxReverb.processBlock(auxAView, offlineAuxMidi);
            if (offlineAuxRetGainA > 1.0e-5f)
            {
                if (std::abs(offlineAuxRetGainA - 1.0f) > 1.0e-5f)
                    auxAView.applyGain(offlineAuxRetGainA);
                applyAuxBusSoftCeiling(auxAView, numSamples);
                blockBuffer.addFrom(0, 0, auxAView, 0, 0, numSamples);
                blockBuffer.addFrom(1, 0, auxAView, 1, 0, numSamples);
            }
        }
        if (hasAnyAuxSendB && numSamples > 0)
        {
            juce::AudioBuffer<float> auxBView(offlineAuxSendB.getArrayOfWritePointers(), 2, numSamples);
            offlineAuxMidi.clear();
            offlineAuxDelay.processBlock(auxBView, offlineAuxMidi);
            if (offlineAuxRetGainB > 1.0e-5f)
            {
                if (std::abs(offlineAuxRetGainB - 1.0f) > 1.0e-5f)
                    auxBView.applyGain(offlineAuxRetGainB);
                applyAuxBusSoftCeiling(auxBView, numSamples);
                blockBuffer.addFrom(0, 0, auxBView, 0, 0, numSamples);
                blockBuffer.addFrom(1, 0, auxBView, 1, 0, numSamples);
            }
        }

        // 3. Master Bus Live FX -> Live Tonal Balance Control 3 6-band Parametric + Dynamic EQ
        if (offlineMasterFx != nullptr && offlineMasterFx->hasActiveFx())
            offlineMasterFx->processChunked(blockBuffer, 0, numSamples, offlineFxMidi);

        tonalBalanceEQ.processBlock(blockBuffer, 0, numSamples);

        // 4. Master Gain / Mute + 1.5 ms Lookahead Stereo-Linked Soft-Knee Brickwall Limiter
        const float effectiveGain = masterMuted.load() ? 0.0f : masterGain.load();
        if (effectiveGain <= 0.0001f)
        {
            blockBuffer.clear(0, numSamples);
            bounceLimiter.reset();
        }
        else
        {
            if (std::abs(effectiveGain - 1.0f) > 0.0001f)
                blockBuffer.applyGain(0, numSamples, effectiveGain);

            bounceLimiter.processBlock(blockBuffer, 0, numSamples);
        }

        if (!writer->writeFromAudioSampleBuffer(blockBuffer, 0, numSamples))
        {
            DBG("AudioEngine::renderToWavFile - Failed to write audio block");
            writeOk = false;
            break;
        }

        const double blockWallSec = static_cast<double>(numSamples) / renderSr;
        wallElapsedSec += blockWallSec;
        blockStartNativeSec += blockWallSec * safeRatio;
    }

    writer.reset(); // Flush & finalize WAV RIFF header cleanly
    if (!writeOk)
    {
        outputFile.deleteFile();
        return false;
    }

    DBG("AudioEngine::renderToWavFile - Successfully rendered full mixdown to " << outputFile.getFullPathName());
    return true;
}

bool AudioEngine::doesTrackMatchStemRole(const juce::String& trackName,
                                         const juce::String& instrumentId,
                                         const juce::String& stemRole)
{
    const juce::String role = stemRole.trim().toLowerCase();
    if (role != "lead"
        && role != "synth_lead"
        && role != "solo"
        && role != "vocal_texture"
        && role != "choir"
        && role != "strings"
        && role != "pad"
        && role != "brass"
        && role != "guitar"
        && role != "woodwinds")
    {
        return false;
    }

    auto appendCamelAndWordTokens = [](const juce::String& text, juce::StringArray& outTokens)
    {
        const int len = text.length();
        juce::String cur;
        auto flushCur = [&]()
        {
            if (cur.isNotEmpty())
            {
                outTokens.add(cur.toLowerCase());
                cur.clear();
            }
        };

        for (int i = 0; i < len; ++i)
        {
            const juce::juce_wchar c = text[i];
            const bool isUpper = (c >= 'A' && c <= 'Z');
            const bool isLower = (c >= 'a' && c <= 'z');
            const bool isDigit = (c >= '0' && c <= '9');

            if (!isUpper && !isLower && !isDigit)
            {
                flushCur();
                continue;
            }

            if (cur.isNotEmpty() && isUpper)
            {
                const juce::juce_wchar prev = text[i - 1];
                const bool prevIsLower = (prev >= 'a' && prev <= 'z');
                const bool prevIsDigit = (prev >= '0' && prev <= '9');
                const bool prevIsUpper = (prev >= 'A' && prev <= 'Z');
                const bool nextIsLower = (i + 1 < len) && (text[i + 1] >= 'a' && text[i + 1] <= 'z');

                if (prevIsLower || prevIsDigit || (prevIsUpper && nextIsLower))
                    flushCur();
            }

            cur += c;
        }
        flushCur();
    };

    juce::StringArray tokens;
    appendCamelAndWordTokens(trackName, tokens);
    appendCamelAndWordTokens(instrumentId, tokens);

    auto hasAnyToken = [&tokens](std::initializer_list<const char*> candidates) -> bool
    {
        for (const char* cand : candidates)
        {
            if (tokens.contains(cand))
                return true;
        }
        return false;
    };

    auto hasLdDigitsToken = [&tokens]() -> bool
    {
        for (const auto& tok : tokens)
        {
            if (tok.length() >= 3 && tok[0] == 'l' && tok[1] == 'd')
            {
                bool allDigits = true;
                for (int i = 2; i < tok.length(); ++i)
                {
                    if (tok[i] < '0' || tok[i] > '9')
                    {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits)
                    return true;
            }
        }
        return false;
    };

    const juce::String instLower = instrumentId.trim().toLowerCase();
    int gmProg = -1;
    if (instLower.startsWith("gm_program:"))
    {
        const juce::String suffix = instLower.fromFirstOccurrenceOf("gm_program:", false, false).trim();
        if (suffix.isNotEmpty())
        {
            bool allDigits = true;
            for (int i = 0; i < suffix.length(); ++i)
            {
                if (suffix[i] < '0' || suffix[i] > '9')
                {
                    allDigits = false;
                    break;
                }
            }
            if (allDigits)
            {
                const int parsed = suffix.getIntValue();
                if (parsed >= 0 && parsed <= 127)
                    gmProg = parsed;
            }
        }
    }

    const juce::String busGroup = classifyTrackBusGroup(-1, trackName, instrumentId);

    // Hard Rhythm-Section Guard 1: NEVER match Drums
    if (busGroup == "drums"
        || instLower == "mpc_pads"
        || instLower == "gm_program:drums"
        || instLower == "midi:drums"
        || hasAnyToken({ "drum", "drums", "drumkit", "kit", "kits", "kick", "snare",
                         "hihat", "hat", "hats", "clap", "perc", "percussion",
                         "cymbal", "tom", "toms", "kebero", "atamo", "timpani" }))
    {
        return false;
    }

    // Hard Rhythm-Section Guard 2: NEVER match Bass (prevents "Bass Guitar" matching "guitar"),
    // while allowing woodwind "Bassoon" (GM 70) whose substring starts with "bass".
    const bool isBassoonWoodwind = (gmProg == 70) || hasAnyToken({ "bassoon", "bassoons" });
    if ((busGroup == "bass" && !isBassoonWoodwind)
        || (gmProg >= 32 && gmProg <= 39)
        || instLower == "studio:upright_acoustic_bass"
        || instLower == "studio:fm_solid_bass"
        || instLower == "studio:808_sub_glide"
        || instLower == "analog:moog_sub_bass"
        || hasAnyToken({ "bass", "basses", "sub", "subbass", "moog", "reese", "808" }))
    {
        return false;
    }

    // Hard Rhythm-Section Guard 3: NEVER match Keys / Chords / Organ / Clav
    if ((gmProg >= 0 && gmProg <= 23)
        || hasAnyToken({ "keys", "key", "piano", "epiano", "rhodes", "rhds",
                         "wurli", "wurlitzer", "clav", "clavinet", "organ",
                         "hammond", "harpsichord", "celesta", "chords", "chord" }))
    {
        return false;
    }

    // Vocal Guard
    const bool hasVocals = hasAnyToken({ "vocal", "vocals", "vox", "voice", "voices", "choir",
                                         "sing", "singer", "singing", "chant", "acapella",
                                         "adlib", "adlibs" })
                        && !hasAnyToken({ "talkbox", "vocoder" });

    if (role == "lead" || role == "synth_lead")
    {
        if (hasVocals)
            return false;

        return hasAnyToken({ "lead", "leads", "solo", "solos", "whine",
                             "talkbox", "vocoder", "melody", "washint" })
            || hasLdDigitsToken()
            || (gmProg >= 80 && gmProg <= 87)
            || instLower == "studio:airy_flute_washint";
    }

    if (role == "solo")
    {
        if (hasVocals)
            return false;

        return hasAnyToken({ "solo", "solos", "lead", "leads", "whine",
                             "talkbox", "vocoder", "melody" })
            || hasLdDigitsToken()
            || (gmProg >= 80 && gmProg <= 87);
    }

    if (role == "vocal_texture" || role == "choir")
    {
        return hasVocals
            || hasAnyToken({ "aahs", "oohs" })
            || (gmProg >= 52 && gmProg <= 54)
            || instLower == "studio:vocal_choir_pad";
    }

    if (role == "strings")
    {
        if (hasVocals || hasAnyToken({ "pad", "pads", "guitar", "gtr" }))
            return false;

        return hasAnyToken({ "string", "strings", "str", "violin", "viola", "cello",
                             "contrabass", "fiddle", "masenqo", "masinko", "orchestra",
                             "orchestral", "pizzicato", "pizz", "harp" })
            || (gmProg >= 40 && gmProg <= 46)
            || (gmProg >= 48 && gmProg <= 51)
            || gmProg == 110;
    }

    if (role == "pad")
    {
        const bool isVocalTexture = hasAnyToken({ "vocal_texture" })
            || (hasAnyToken({ "vocal", "vocals" }) && hasAnyToken({ "texture" }));
        if (isVocalTexture)
            return false;
        if (hasVocals && !hasAnyToken({ "pad", "pads" }))
            return false;

        return hasAnyToken({ "pad", "pads", "warm_pad", "polysynth",
                             "atmos", "atmosphere", "ambient", "drone", "swell" })
            || (gmProg >= 88 && gmProg <= 95);
    }

    if (role == "brass")
    {
        if (hasVocals)
            return false;

        return hasAnyToken({ "brass", "brs", "horn", "horns", "trumpet", "trp",
                             "trombone", "tuba", "flugel", "flugelhorn",
                             "sax", "saxophone", "brass_stabs" })
            || (gmProg >= 56 && gmProg <= 67);
    }

    if (role == "guitar")
    {
        if (hasVocals)
            return false;

        return hasAnyToken({ "guitar", "guitars", "gtr", "strat", "tele", "lespaul",
                             "nylon", "ukulele", "banjo", "mandolin",
                             "sitar", "oud", "krar", "lyre" })
            || instLower == "studio:acoustic_guitar"
            || instLower == "studio:ethiopian_krar"
            || (gmProg >= 24 && gmProg <= 31);
    }

    if (role == "woodwinds")
    {
        if (hasVocals)
            return false;

        return hasAnyToken({ "woodwind", "woodwinds", "flute", "flutes", "piccolo",
                             "oboe", "oboes", "clarinet", "clarinets", "bassoon", "bassoons",
                             "recorder", "panflute", "shakuhachi", "ocarina", "washint",
                             "englishhorn", "coranglais", "reed", "reeds", "winds" })
            || instLower == "studio:airy_flute_washint"
            || (gmProg >= 68 && gmProg <= 79);
    }

    return false;
}

bool AudioEngine::isTrackPureRhythmSection(const juce::String& trackName,
                                           const juce::String& instrumentId,
                                           int midiChannel) noexcept
{
    try
    {
        auto appendCamelAndWordTokens = [](const juce::String& text, juce::StringArray& outTokens)
        {
            const int len = text.length();
            juce::String cur;
            auto flushCur = [&]()
            {
                if (cur.isNotEmpty())
                {
                    outTokens.add(cur.toLowerCase());
                    cur.clear();
                }
            };

            for (int i = 0; i < len; ++i)
            {
                const juce::juce_wchar c = text[i];
                const bool isUpper = (c >= 'A' && c <= 'Z');
                const bool isLower = (c >= 'a' && c <= 'z');
                const bool isDigit = (c >= '0' && c <= '9');

                if (!isUpper && !isLower && !isDigit)
                {
                    flushCur();
                    continue;
                }

                if (cur.isNotEmpty() && isUpper)
                {
                    const juce::juce_wchar prev = text[i - 1];
                    const bool prevIsLower = (prev >= 'a' && prev <= 'z');
                    const bool prevIsDigit = (prev >= '0' && prev <= '9');
                    const bool prevIsUpper = (prev >= 'A' && prev <= 'Z');
                    const bool nextIsLower = (i + 1 < len) && (text[i + 1] >= 'a' && text[i + 1] <= 'z');

                    if (prevIsLower || prevIsDigit || (prevIsUpper && nextIsLower))
                        flushCur();
                }

                cur += c;
            }
            flushCur();
        };

        juce::StringArray tokens;
        appendCamelAndWordTokens(trackName, tokens);
        appendCamelAndWordTokens(instrumentId, tokens);

        auto hasAnyToken = [&tokens](std::initializer_list<const char*> candidates) -> bool
        {
            for (const char* cand : candidates)
            {
                if (tokens.contains(cand))
                    return true;
            }
            return false;
        };

        const juce::String instLower = instrumentId.trim().toLowerCase();
        int gmProg = -1;
        if (instLower.startsWith("gm_program:"))
        {
            const juce::String suffix = instLower.fromFirstOccurrenceOf("gm_program:", false, false).trim();
            if (suffix.isNotEmpty())
            {
                bool allDigits = true;
                for (int i = 0; i < suffix.length(); ++i)
                {
                    if (suffix[i] < '0' || suffix[i] > '9')
                    {
                        allDigits = false;
                        break;
                    }
                }
                if (allDigits)
                {
                    const int parsed = suffix.getIntValue();
                    if (parsed >= 0 && parsed <= 127)
                        gmProg = parsed;
                }
            }
        }

        // Slice 21C: Exclude orchestral pitched percussion (Timpani, Kettledrums, Tubular Bells,
        // Chimes, Gong, Glockenspiel, Marimba, Vibraphone, Xylophone, Celesta) even if the track
        // name contains "Drums" (e.g. "Timpani (Drums)") or uses midiChannel == 9.
        if (gmProg == 47
            || (gmProg >= 8 && gmProg <= 15)
            || hasAnyToken({ "timpani", "timpanis", "tympani",
                             "kettledrum", "kettledrums",
                             "tubular", "chime", "chimes", "gong", "gongs", "tamtam",
                             "glockenspiel", "marimba", "vibraphone", "xylophone",
                             "celesta", "celeste" }))
        {
            return false;
        }

        if (midiChannel == 9)
            return true;

        // Strict Drums / Percussion / Kit / 808 check
        if (instLower == "mpc_pads"
            || instLower == "gm_program:drums"
            || instLower == "midi:drums"
            || instLower.contains("drum_kit")
            || instLower.contains("gm_808")
            || hasAnyToken({ "drum", "drums", "drumkit", "kit", "kits", "kick", "kicks",
                             "snare", "snares", "hihat", "hihats", "hat", "hats",
                             "clap", "claps", "perc", "percussion", "cymbal", "cymbals",
                             "tom", "toms", "rim", "rimshot", "shaker", "conga", "bongo",
                             "tambourine", "cowbell", "kebero", "atamo",
                             "808", "909", "707" }))
        {
            return true;
        }

        // Slice 21.1: Exclude orchestral bowed strings, ensembles, brass, and woodwinds
        // (e.g. "Bass: cello", "Bass: contrabass", "Bass: double bass", "Bass: bassoon",
        // "Bass: tuba") BEFORE matching generic "bass" so orchestral symphonies never
        // falsely trigger drums_bass_only conditioning on a sparse bowed bass line.
        const juce::String nameLower = trackName.trim().toLowerCase();
        if ((gmProg >= 40 && gmProg <= 46)
            || (gmProg >= 48 && gmProg <= 79)
            || nameLower.contains("double bass")
            || instLower.contains("double_bass")
            || instLower.contains("double bass")
            || hasAnyToken({ "cello", "cellos", "violoncello",
                             "contrabass", "doublebass",
                             "bassoon", "bassoons",
                             "tuba", "tubas",
                             "violin", "violins", "viola", "violas",
                             "strings", "string", "harp", "choir",
                             "horn", "horns", "trombone", "trombones", "trumpet", "trumpets",
                             "flute", "flutes", "oboe", "oboes", "clarinet", "clarinets" }))
        {
            return false;
        }

        // Strict Bass / Sub check (never matches Rhodes, Piano, Keys, Organ, Clav, Pad, Brass, Strings, Guitar, Lead, Synth, Choir, Vocal, Audio Stems)
        if ((gmProg >= 32 && gmProg <= 39)
            || instLower == "studio:upright_acoustic_bass"
            || instLower == "studio:fm_solid_bass"
            || instLower == "studio:808_sub_glide"
            || instLower == "analog:moog_sub_bass"
            || hasAnyToken({ "bass", "basses", "bassline", "sub", "subbass", "reese" }))
        {
            return true;
        }

        if (hasAnyToken({ "moog" })
            && !hasAnyToken({ "lead", "leads", "solo", "pad", "pads", "keys", "key",
                              "piano", "epiano", "rhodes", "organ", "clav", "brass",
                              "horn", "strings", "string", "guitar", "vocal", "vocals", "choir" }))
        {
            return true;
        }

        return false;
    }
    catch (...)
    {
        return false;
    }
}

bool AudioEngine::renderConditioningBedWav(const juce::File& outputFile,
                                           int startBar,
                                           int durationBars,
                                           const juce::String& excludeStemRole,
                                           ConditioningBedResult* outResult,
                                           double sampleRate,
                                           int bitDepth,
                                           double bpmOverride,
                                           bool strictDrumsBassOnly)
{
    ConditioningBedResult result;
    struct ResultPublisher
    {
        ConditioningBedResult* out;
        ConditioningBedResult& res;
        ~ResultPublisher()
        {
            if (out != nullptr)
                *out = res;
        }
    } publisher { outResult, result };

    if (outputFile == juce::File())
    {
        DBG("AudioEngine::renderConditioningBedWav - Empty output file path");
        return false;
    }

    if (audioRecordingActive.load())
    {
        DBG("AudioEngine::renderConditioningBedWav - Cannot bounce while audio recording is active");
        return false;
    }

    const juce::ScopedLock renderLock(offlineRenderLock);

    // Pause live audio device callbacks safely while we run deterministic offline DSP
    offlineRendering.store(true, std::memory_order_release);
    const juce::int64 waitStartMs = juce::Time::getMillisecondCounter();
    while (activeAudioCallbacks.load(std::memory_order_acquire) > 0
           && (juce::Time::getMillisecondCounter() - waitStartMs) < 500)
    {
        std::this_thread::yield();
    }

    struct MidiTrackSavedState
    {
        size_t index = 0;
        juce::String name;
        juce::String instrumentId;
        bool muted = false;
        bool soloed = false;
        int sf2Preset = -1;
    };

    const TransportState savedTransportState = transportState.load();
    const double savedSampleRate = currentSampleRate;
    const int savedBufferSize = currentBufferSize;
    const bool savedUsingFreeClock = usingFreeRunningClock.load();
    const double savedFreeRunningPos = freeRunningPositionSeconds.load();
    const bool savedMidiPlaying = midiPlayer.isPlaying();
    const double savedMidiPosition = midiPlayer.getPosition();
    const bool savedMidiExtendBeyondEnd = midiPlayer.isExtendBeyondEnd();
    const double savedRateRatio = playbackRateRatio.load();
    const double savedNativeBpm = nativeAudioBpm.load();

    std::vector<MidiTrackSavedState> savedMidiTrackStates;
    {
        const juce::ScopedLock sl(tracksLock);
        savedMidiTrackStates.reserve(tracks.size());
        for (size_t i = 0; i < tracks.size(); ++i)
        {
            if (tracks[i])
            {
                MidiTrackSavedState st;
                st.index = i;
                st.name = tracks[i]->getName();
                st.instrumentId = tracks[i]->getInstrumentId();
                st.muted = tracks[i]->isMuted();
                st.soloed = tracks[i]->isSoloed();
                st.sf2Preset = tracks[i]->getActiveSf2Preset();
                savedMidiTrackStates.push_back(std::move(st));
            }
        }
    }

    const double renderSr = (sampleRate > 0.0)
        ? sampleRate
        : (savedSampleRate > 0.0 ? savedSampleRate : 44100.0);
    const int clampedBits = (bitDepth == 16 || bitDepth == 24 || bitDepth == 32) ? bitDepth : 16;
    const double safeRatio = juce::jlimit(0.25, 4.0, savedRateRatio > 0.0 ? savedRateRatio : 1.0);
    const double safeBpm = juce::jlimit(
        20.0, 320.0,
        savedNativeBpm > 0.0 ? savedNativeBpm : (midiPlayer.getBPM() > 0.0 ? midiPlayer.getBPM() : 120.0));
    const double effectiveBpm = (bpmOverride > 0.0)
        ? juce::jlimit(20.0, 320.0, bpmOverride)
        : (safeBpm * safeRatio);

    const int rawBeatsPerBar = midiPlayer.hasMidiLoaded()
        ? midiPlayer.getTimeSignatureNumerator()
        : audioTrackEngine.getTimeSignatureNumerator();
    const int beatsPerBar = (rawBeatsPerBar > 0 && rawBeatsPerBar <= 16) ? rawBeatsPerBar : 4;

    const int safeStartBar = juce::jmax(1, startBar);
    const int safeDurationBars = juce::jmax(1, durationBars);
    const double windowStartBeats = static_cast<double>(safeStartBar - 1) * static_cast<double>(beatsPerBar);
    const double windowBeats = static_cast<double>(safeDurationBars) * static_cast<double>(beatsPerBar);
    const double windowEndBeats = windowStartBeats + windowBeats;

    const auto savedAudioTracks = audioTrackEngine.snapshotTrackMuteSoloForWindow(
        windowStartBeats, windowEndBeats, effectiveBpm);

    struct BedBounceStateRestorer
    {
        AudioEngine& engine;
        TransportState transportState;
        double sampleRate;
        int bufferSize;
        bool usingFreeClock;
        double freeRunningPos;
        bool midiPlaying;
        double midiPosition;
        bool midiExtendBeyondEnd;
        double rateRatio;
        const std::vector<MidiTrackSavedState>& midiTrackStates;
        const std::vector<AudioTrackEngine::TrackMuteSoloSnapshot>& audioTrackStates;
        bool needsTrackMuteRestore = false;
        bool needsDspRestore = false;

        ~BedBounceStateRestorer()
        {
            if (needsTrackMuteRestore)
            {
                {
                    const juce::ScopedLock sl(engine.tracksLock);
                    for (const auto& st : midiTrackStates)
                    {
                        if (st.index < engine.tracks.size() && engine.tracks[st.index])
                        {
                            engine.tracks[st.index]->setMute(st.muted);
                            engine.tracks[st.index]->setSolo(st.soloed);
                        }
                    }
                }
                engine.audioTrackEngine.restoreTrackMuteSolo(audioTrackStates);
            }

            if (needsDspRestore)
            {
                engine.allTracksNotesOff(false);
                engine.allMpcPadSamplersNotesOff();
                engine.audioTrackEngine.resetAllTrackDspStates();
                engine.audioTrackEngine.resetClickPhase();
                engine.tonalBalanceEQ.reset();
                engine.masterLimiter.reset();
                engine.liveMixRoomReverb.reset();
                engine.liveMixRoomReverbDirty = false;
                engine.masterWavSoloGateResetRequested.store(true, std::memory_order_release);
                engine.masterSmoothersResetRequested.store(true, std::memory_order_release);
                engine.roomPolishResetRequested.store(true, std::memory_order_release);
                engine.resetAllLiveFxDspStates();

                {
                    const juce::ScopedLock sl(engine.tracksLock);
                    for (const auto& st : midiTrackStates)
                    {
                        if (st.index < engine.tracks.size() && engine.tracks[st.index])
                        {
                            if (st.sf2Preset >= 0)
                                engine.tracks[st.index]->setActiveSf2Preset(st.sf2Preset);
                        }
                    }
                    for (auto& track : engine.tracks)
                    {
                        if (track)
                        {
                            track->setHostedPluginNonRealtime(false);
                            track->snapSmoothersOnNextBlock();
                        }
                    }
                }

                if (sampleRate > 0.0 && bufferSize > 0)
                {
                    engine.midiPlayer.prepareToPlay(sampleRate, bufferSize);
                    {
                        const juce::ScopedLock sl(engine.tracksLock);
                        for (auto& track : engine.tracks)
                        {
                            if (track)
                                track->prepareToPlay(sampleRate, bufferSize);
                        }
                    }
                    for (auto& padSampler : engine.perTrackPadSamplers)
                        padSampler.prepareToPlay(sampleRate, bufferSize);
                    engine.chopPreviewSampler.prepareToPlay(sampleRate, bufferSize);
                    engine.audioTrackEngine.prepareToPlay(sampleRate, bufferSize);
                    engine.tonalBalanceEQ.prepare(sampleRate, bufferSize);
                    engine.masterLimiter.prepare(sampleRate, juce::jmax(2048, bufferSize * 2));
                    engine.liveMixRoomReverb.setSampleRate(sampleRate);
                    engine.liveMixRoomReverb.setParameters(AudioEngine::getLiveMixRoomReverbParams());
                    engine.liveMixRoomReverb.reset();
                }
                else
                {
                    const juce::ScopedLock sl(engine.tracksLock);
                    for (auto& track : engine.tracks)
                    {
                        if (track && track->isUsingHostedPlugin())
                            track->prepareToPlay(44100.0, 512);
                    }
                }

                engine.midiPlayer.setExtendBeyondEnd(midiExtendBeyondEnd);
                engine.midiPlayer.setTempoMultiplier(rateRatio);
                engine.midiPlayer.setPosition(midiPosition);
                engine.midiPlayer.setPlaying(midiPlaying);
                engine.usingFreeRunningClock.store(usingFreeClock);
                engine.freeRunningPositionSeconds.store(freeRunningPos);
                engine.transportState.store(transportState);
            }

            engine.offlineRendering.store(false, std::memory_order_release);
        }
    } restorer {
        *this,
        savedTransportState,
        savedSampleRate,
        savedBufferSize,
        savedUsingFreeClock,
        savedFreeRunningPos,
        savedMidiPlaying,
        savedMidiPosition,
        savedMidiExtendBeyondEnd,
        savedRateRatio,
        savedMidiTrackStates,
        savedAudioTracks,
        false,
        false
    };

    const double wallStartSec = windowStartBeats * (60.0 / effectiveBpm);
    const double wallDurationSec = windowBeats * (60.0 / effectiveBpm);
    const int64_t exactFrames = std::llround(wallDurationSec * renderSr);
    if (exactFrames <= 0 || exactFrames > static_cast<int64_t>(renderSr * 3600.0))
    {
        DBG("AudioEngine::renderConditioningBedWav - Invalid window frame count");
        return false;
    }

    // Master WAV override rule: prefer Live MIDI when MIDI is loaded (without ever mutating preferLiveTracksMix)
    const bool useMidi = midiPlayer.hasMidiLoaded();
    const bool useMasterWav = !useMidi && audioFileLoaded.load();
    const bool hasClips = audioTrackEngine.hasAnyClips();

    if (!useMasterWav && !useMidi && !hasClips)
    {
        DBG("AudioEngine::renderConditioningBedWav - No playable content (Master WAV, MIDI, or Audio Clips)");
        return false;
    }

    if (useMidi && !isPreferLiveTracksMix())
        result.usedLiveTracksOverride = true;
    if (useMasterWav)
        result.usedMasterWavFallback = true;

    // Ensure GM SoundFont presets finish loading if they were preloading in background
    if (useMidi && (defaultGmSf2Loading.load() || pendingGmPresetApplication.load()))
        applyDefaultGmPresetsForLoadedMidi(true, true);

    // Re-capture instrument IDs in case GM preset application updated any track
    if (useMidi)
    {
        const juce::ScopedLock sl(tracksLock);
        for (auto& st : savedMidiTrackStates)
        {
            if (st.index < tracks.size() && tracks[st.index])
            {
                st.name = tracks[st.index]->getName();
                st.instrumentId = tracks[st.index]->getInstrumentId();
            }
        }
    }

    const double midiBpm = (midiPlayer.getBPM() > 0.0) ? midiPlayer.getBPM() : safeBpm;
    const double midiTempoMult = effectiveBpm / midiBpm;
    const double audioRatio = effectiveBpm / safeBpm;
    const double midiWindowStartSec = windowStartBeats * (60.0 / midiBpm);
    const double midiWindowEndSec = windowEndBeats * (60.0 / midiBpm);

    // Role-exclusion / Strict Drums+Bass Bed + Active-Content Single-Track Safety Guard
    const juce::String trimmedRole = excludeStemRole.trim();
    if (strictDrumsBassOnly || trimmedRole.isNotEmpty())
    {
        const uint16_t activeMidiMask = useMidi
            ? midiPlayer.getActiveNoteChannelMask(midiWindowStartSec, midiWindowEndSec)
            : 0;
        const uint16_t strictMidiMask = (useMidi && strictDrumsBassOnly)
            ? midiPlayer.getActiveNoteChannelMask(0.0, midiWindowEndSec)
            : 0;

        int totalActiveContentTracks = useMasterWav ? 1 : 0;
        int matchedActiveContentTracks = 0;

        std::vector<size_t> matchedMidiIndices;
        std::vector<size_t> matchedAudioIndices;

        if (useMidi)
        {
            for (const auto& st : savedMidiTrackStates)
            {
                if (st.muted)
                    continue;

                const bool hasNotes = (st.index < 16)
                    && ((activeMidiMask & static_cast<uint16_t>(1u << st.index)) != 0);
                const bool hasAnyNotesUpToWindowEnd = (st.index < 16)
                    && ((strictMidiMask & static_cast<uint16_t>(1u << st.index)) != 0);
                const bool matches = strictDrumsBassOnly
                    ? (hasAnyNotesUpToWindowEnd && !isTrackPureRhythmSection(st.name, st.instrumentId, static_cast<int>(st.index)))
                    : doesTrackMatchStemRole(st.name, st.instrumentId, trimmedRole);

                if (hasNotes)
                {
                    ++totalActiveContentTracks;
                    if (matches)
                        ++matchedActiveContentTracks;
                }

                if (matches)
                    matchedMidiIndices.push_back(st.index);
            }
        }

        for (size_t i = 0; i < savedAudioTracks.size(); ++i)
        {
            const auto& at = savedAudioTracks[i];
            if (at.muted)
                continue;

            const bool matches = strictDrumsBassOnly
                ? (at.hasClipsInWindow && !isTrackPureRhythmSection(at.name, {}, -1))
                : doesTrackMatchStemRole(at.name, {}, trimmedRole);
            if (at.hasClipsInWindow)
            {
                ++totalActiveContentTracks;
                if (matches)
                    ++matchedActiveContentTracks;
            }

            if (matches)
                matchedAudioIndices.push_back(i);
        }

        if (!strictDrumsBassOnly && totalActiveContentTracks > 0 && matchedActiveContentTracks >= totalActiveContentTracks)
        {
            // Single-track / all-tracks-matched safety guard: NEVER produce dead silence in rhythm_bed mode
            result.allTracksMatchedGuard = true;
            result.fellBackToFullMix = true;
        }
        else if (matchedMidiIndices.empty() && matchedAudioIndices.empty())
        {
            result.fellBackToFullMix = !strictDrumsBassOnly;
        }
        else
        {
            restorer.needsTrackMuteRestore = true;
            {
                const juce::ScopedLock sl(tracksLock);
                for (size_t idx : matchedMidiIndices)
                {
                    if (idx < tracks.size() && tracks[idx])
                    {
                        tracks[idx]->setMute(true);
                        if (tracks[idx]->isSoloed())
                            tracks[idx]->setSolo(false);
                        ++result.matchedMidiTrackCount;
                        result.mutedTrackNames.add(tracks[idx]->getName());
                    }
                }
            }

            for (size_t aIdx : matchedAudioIndices)
            {
                const auto& at = savedAudioTracks[aIdx];
                audioTrackEngine.setTrackMute(at.trackId, true);
                if (at.soloed)
                    audioTrackEngine.setTrackSolo(at.trackId, false);
                ++result.matchedAudioTrackCount;
                result.mutedTrackNames.add(at.name);
            }
        }
    }

    // Prepare dedicated offline Master WAV reader (only when Master-WAV-only fallback is active)
    constexpr int kBlockSize = 512;
    std::unique_ptr<juce::AudioFormatReader> directWavReader;
    int64_t directWavStartSample = 0;
    int64_t directWavLengthSamples = 0;
    std::unique_ptr<juce::AudioFormatReaderSource> offlineWavSource;
    std::unique_ptr<juce::ResamplingAudioSource> offlineWavResampler;
    double offlineWavWallDurationSec = 0.0;

    if (useMasterWav)
    {
        const juce::File wavFile = getLoadedAudioFile();
        if (wavFile.existsAsFile())
        {
            std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(wavFile));
            if (reader != nullptr && reader->lengthInSamples > 0 && reader->sampleRate > 0.0)
            {
                const double srcSr = reader->sampleRate;
                const int64_t srcLenSamples = reader->lengthInSamples;
                const double srcLenSec = static_cast<double>(srcLenSamples) / srcSr;
                const double resampleRatio = (srcSr / renderSr) * audioRatio;
                offlineWavWallDurationSec = srcLenSec / audioRatio;

                if (std::abs(resampleRatio - 1.0) < 1e-9)
                {
                    // Direct bit-exact slice path (avoids ResamplingAudioSource's 2-sample Lagrange delay)
                    directWavStartSample = std::llround(wallStartSec * srcSr);
                    directWavLengthSamples = srcLenSamples;
                    directWavReader = std::move(reader);
                }
                else
                {
                    const int64_t srcStartSample = juce::jlimit<int64_t>(
                        0, srcLenSamples, std::llround(wallStartSec * audioRatio * srcSr));
                    offlineWavSource = std::make_unique<juce::AudioFormatReaderSource>(reader.release(), true);
                    offlineWavSource->setLooping(false);
                    offlineWavSource->setNextReadPosition(srcStartSample);
                    offlineWavResampler = std::make_unique<juce::ResamplingAudioSource>(offlineWavSource.get(), false, 2);
                    offlineWavResampler->setResamplingRatio(resampleRatio);
                    offlineWavResampler->prepareToPlay(kBlockSize, renderSr);
                }
            }
        }

        if (directWavReader == nullptr && offlineWavResampler == nullptr && !hasClips)
        {
            DBG("AudioEngine::renderConditioningBedWav - Backing Master WAV missing/unreadable and no Audio Clips");
            return false;
        }
    }

    // Clone active Live Mix FX chains at (renderSr, kBlockSize) for offline parity
    auto cloneChainForOffline = [renderSr, kBlockSize](const AudioTrackEngine::TrackFxChainPtr& src) -> AudioTrackEngine::TrackFxChainPtr
    {
        if (!src || !src->hasActiveFx() || src->sourceJson.isEmpty())
            return nullptr;
        const juce::String currentJson = src->exportCurrentJson();
        if (currentJson.isEmpty())
            return nullptr;
        return AudioTrackEngine::buildPreparedFxChain(juce::JSON::parse(currentJson), renderSr, kBlockSize);
    };

    AudioTrackEngine::TrackFxChainPtr offlineMasterFx = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusMaster));
    AudioTrackEngine::TrackFxChainPtr offlineDrumsFx;
    AudioTrackEngine::TrackFxChainPtr offlineBassFx;
    AudioTrackEngine::TrackFxChainPtr offlineMelodicFx;
    std::vector<AudioTrackEngine::TrackFxChainPtr> offlineTrackFx;

    if (!useMasterWav)
    {
        offlineDrumsFx   = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusDrums));
        offlineBassFx    = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusBass));
        offlineMelodicFx = cloneChainForOffline(getBusFxChainSnapshot(kLiveFxBusMelodic));

        std::vector<juce::String> trackFxJsons;
        {
            const juce::ScopedLock sl(tracksLock);
            trackFxJsons.resize(tracks.size());
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                if (tracks[i])
                {
                    if (auto tfx = tracks[i]->getFxChainSnapshot())
                    {
                        if (tfx->hasActiveFx() && tfx->sourceJson.isNotEmpty())
                            trackFxJsons[i] = tfx->exportCurrentJson();
                    }
                }
            }
        }

        offlineTrackFx.resize(trackFxJsons.size());
        for (size_t i = 0; i < trackFxJsons.size(); ++i)
        {
            if (trackFxJsons[i].isNotEmpty())
            {
                offlineTrackFx[i] = AudioTrackEngine::buildPreparedFxChain(
                    juce::JSON::parse(trackFxJsons[i]), renderSr, kBlockSize);
            }
        }
    }

    const bool offlineDrumsFxActive   = (offlineDrumsFx != nullptr && offlineDrumsFx->hasActiveFx());
    const bool offlineBassFxActive    = (offlineBassFx != nullptr && offlineBassFx->hasActiveFx());
    const bool offlineMelodicFxActive = (offlineMelodicFx != nullptr && offlineMelodicFx->hasActiveFx());
    const bool offlineAnyBusFxActive  = offlineDrumsFxActive || offlineBassFxActive || offlineMelodicFxActive;
    const bool offlineUserReverbActive = (offlineMasterFx != nullptr && offlineMasterFx->hasActiveReverb())
                                      || (offlineDrumsFx != nullptr && offlineDrumsFx->hasActiveReverb())
                                      || (offlineBassFx != nullptr && offlineBassFx->hasActiveReverb())
                                      || (offlineMelodicFx != nullptr && offlineMelodicFx->hasActiveReverb());

    // Prepare DSP cleanly for offline render at renderSr
    restorer.needsDspRestore = true;

    allTracksNotesOff(false);
    allMpcPadSamplersNotesOff();
    audioTrackEngine.resetAllTrackDspStates();
    tonalBalanceEQ.reset();

    midiPlayer.prepareToPlay(renderSr, kBlockSize);
    {
        const juce::ScopedLock sl(tracksLock);
        for (auto& track : tracks)
        {
            if (track)
            {
                track->setHostedPluginNonRealtime(true);
                track->prepareToPlay(renderSr, kBlockSize);
            }
        }
    }
    for (auto& padSampler : perTrackPadSamplers)
        padSampler.prepareToPlay(renderSr, kBlockSize);
    chopPreviewSampler.prepareToPlay(renderSr, kBlockSize);
    audioTrackEngine.prepareToPlay(renderSr, kBlockSize);
    tonalBalanceEQ.prepare(renderSr, kBlockSize);

    // Recompute solo state AFTER temporary role-exclusion mute/solo adjustments
    const bool anyAudioSolo = audioTrackEngine.hasAnySoloedTrack();
    bool anyMidiSolo = false;
    if (!useMasterWav)
    {
        const juce::ScopedLock sl(tracksLock);
        for (const auto& track : tracks)
        {
            if (track && track->isSoloed())
            {
                anyMidiSolo = true;
                break;
            }
        }
    }
    const bool anyGlobalSolo = anyAudioSolo || anyMidiSolo;

    // Acoustic pre-roll for startBar > 1 so sustaining pads, envelopes, and FX reach steady state
    const int64_t preRollSamples = (safeStartBar > 1 && (useMidi || hasClips))
        ? std::llround(juce::jmin(0.5, wallStartSec * 0.9) * renderSr)
        : 0;

    if (useMidi)
    {
        midiPlayer.setExtendBeyondEnd(true);
        midiPlayer.setTempoMultiplier(midiTempoMult);
        if (preRollSamples > 0)
        {
            const double preRollMidiDurSec = (static_cast<double>(preRollSamples) / renderSr) * midiTempoMult;
            const double preRollStartMidiSec = juce::jmax(0.0, midiWindowStartSec - preRollMidiDurSec - 1e-7);
            midiPlayer.seekWithStateChase(preRollStartMidiSec);
        }
        else
        {
            midiPlayer.setPosition(0.0);
        }
        midiPlayer.setPlaying(true);
    }

    juce::AudioBuffer<float> blockBuffer(2, kBlockSize);
    juce::AudioBuffer<float> midiScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineTrackFxScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineDrumsScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineBassScratch(2, kBlockSize);
    juce::AudioBuffer<float> offlineMelodicScratch(2, kBlockSize);
    juce::MidiBuffer offlineFxMidi;

    juce::Reverb bounceRoomReverb;
    bounceRoomReverb.setSampleRate(renderSr);
    bounceRoomReverb.setParameters(getLiveMixRoomReverbParams());
    bounceRoomReverb.reset();

    auto renderOneBlock = [&](int numSamples, double blockStartNativeSec, bool isPreRoll, int64_t windowSamplePos)
    {
        blockBuffer.clear(0, numSamples);

        if (useMasterWav)
        {
            if (!isPreRoll)
            {
                if (directWavReader != nullptr)
                {
                    const int64_t readPos = directWavStartSample + windowSamplePos;
                    if (readPos >= 0 && readPos < directWavLengthSamples)
                    {
                        const int toRead = static_cast<int>(
                            juce::jmin<int64_t>(numSamples, directWavLengthSamples - readPos));
                        if (toRead > 0)
                            directWavReader->read(&blockBuffer, 0, toRead, readPos, true, true);
                    }
                }
                else if (offlineWavResampler != nullptr)
                {
                    const double blockWallStartSec = wallStartSec + static_cast<double>(windowSamplePos) / renderSr;
                    if (blockWallStartSec < offlineWavWallDurationSec + (2.0 / renderSr))
                    {
                        juce::AudioSourceChannelInfo info(&blockBuffer, 0, numSamples);
                        offlineWavResampler->getNextAudioBlock(info);

                        const double blockWallEndSec = blockWallStartSec + static_cast<double>(numSamples) / renderSr;
                        if (blockWallEndSec > offlineWavWallDurationSec)
                        {
                            const int validSamples = juce::jlimit(
                                0, numSamples,
                                static_cast<int>(std::floor((offlineWavWallDurationSec - blockWallStartSec) * renderSr)));
                            if (validSamples < numSamples)
                                blockBuffer.clear(validSamples, numSamples - validSamples);
                        }
                    }
                }

                if (anyAudioSolo)
                    blockBuffer.clear(0, numSamples);
            }
        }
        else
        {
            if (useMidi && midiPlayer.isPlaying())
            {
                midiScratch.clear(0, numSamples);
                midiPlayer.renderNextBlock(midiScratch, numSamples);
                for (int ch = 0; ch < 2; ++ch)
                    blockBuffer.addFrom(ch, 0, midiScratch, ch, 0, numSamples);
            }

            {
                const juce::ScopedLock sl(tracksLock);
                if (offlineDrumsFxActive)   offlineDrumsScratch.clear(0, numSamples);
                if (offlineBassFxActive)    offlineBassScratch.clear(0, numSamples);
                if (offlineMelodicFxActive) offlineMelodicScratch.clear(0, numSamples);

                for (size_t i = 0; i < tracks.size(); ++i)
                {
                    auto& track = tracks[i];
                    if (!track)
                        continue;
                    if (anyGlobalSolo && !track->isSoloed())
                    {
                        track->discardPendingMidiAndSilence();
                        continue;
                    }

                    const AudioTrackEngine::TrackFxChainPtr& trackFx = (i < offlineTrackFx.size())
                        ? offlineTrackFx[i]
                        : AudioTrackEngine::TrackFxChainPtr{};
                    const bool trackFxActive = (trackFx != nullptr && trackFx->hasActiveFx());

                    if (!trackFxActive && !offlineAnyBusFxActive)
                    {
                        track->renderNextBlock(blockBuffer, 0, numSamples);
                        continue;
                    }

                    if (track->isMuted())
                    {
                        track->discardPendingMidiAndSilence();
                        continue;
                    }

                    juce::AudioBuffer<float>* targetBusScratch = nullptr;
                    if (offlineAnyBusFxActive)
                    {
                        const int busIdx = track->getEffectiveBusGroupIndex();
                        if (busIdx == kLiveFxBusDrums && offlineDrumsFxActive)
                            targetBusScratch = &offlineDrumsScratch;
                        else if (busIdx == kLiveFxBusBass && offlineBassFxActive)
                            targetBusScratch = &offlineBassScratch;
                        else if (busIdx == kLiveFxBusMelodic && offlineMelodicFxActive)
                            targetBusScratch = &offlineMelodicScratch;
                    }

                    if (!trackFxActive)
                    {
                        if (targetBusScratch != nullptr)
                            track->renderNextBlock(*targetBusScratch, 0, numSamples);
                        else
                            track->renderNextBlock(blockBuffer, 0, numSamples);
                    }
                    else if (numSamples > 0)
                    {
                        offlineTrackFxScratch.clear(0, numSamples);
                        track->renderNextBlock(offlineTrackFxScratch, 0, numSamples);
                        trackFx->processChunked(offlineTrackFxScratch, 0, numSamples, offlineFxMidi);

                        if (targetBusScratch != nullptr)
                        {
                            targetBusScratch->addFrom(0, 0, offlineTrackFxScratch, 0, 0, numSamples);
                            targetBusScratch->addFrom(1, 0, offlineTrackFxScratch, 1, 0, numSamples);
                        }
                        else
                        {
                            blockBuffer.addFrom(0, 0, offlineTrackFxScratch, 0, 0, numSamples);
                            blockBuffer.addFrom(1, 0, offlineTrackFxScratch, 1, 0, numSamples);
                        }
                    }
                }

                if (offlineAnyBusFxActive && numSamples > 0)
                {
                    if (offlineDrumsFxActive)
                    {
                        offlineDrumsFx->processChunked(offlineDrumsScratch, 0, numSamples, offlineFxMidi);
                        blockBuffer.addFrom(0, 0, offlineDrumsScratch, 0, 0, numSamples);
                        blockBuffer.addFrom(1, 0, offlineDrumsScratch, 1, 0, numSamples);
                    }
                    if (offlineBassFxActive)
                    {
                        offlineBassFx->processChunked(offlineBassScratch, 0, numSamples, offlineFxMidi);
                        blockBuffer.addFrom(0, 0, offlineBassScratch, 0, 0, numSamples);
                        blockBuffer.addFrom(1, 0, offlineBassScratch, 1, 0, numSamples);
                    }
                    if (offlineMelodicFxActive)
                    {
                        offlineMelodicFx->processChunked(offlineMelodicScratch, 0, numSamples, offlineFxMidi);
                        blockBuffer.addFrom(0, 0, offlineMelodicScratch, 0, 0, numSamples);
                        blockBuffer.addFrom(1, 0, offlineMelodicScratch, 1, 0, numSamples);
                    }
                }
            }

            if (useMidi && numSamples > 0 && !offlineUserReverbActive)
            {
                bounceRoomReverb.processStereo(blockBuffer.getWritePointer(0),
                                               blockBuffer.getWritePointer(1),
                                               numSamples);
            }
        }

        // Linear Audio Tracks (never live mic input, never metronome click)
        {
            AudioTrackEngine::RenderContext audioCtx;
            audioCtx.sampleRate = renderSr;
            audioCtx.numSamples = numSamples;
            audioCtx.transportPlaying = true;
            audioCtx.blockStartSeconds = blockStartNativeSec;
            audioCtx.nativeBpm = safeBpm;
            audioCtx.playbackRateRatio = audioRatio;
            audioCtx.anySoloExternal = anyMidiSolo;
            audioCtx.audioRecordingActive = false;
            audioCtx.renderMetronome = false;
            audioCtx.inputBuffer = nullptr;
            audioCtx.inputStartSample = 0;

            audioTrackEngine.renderNextBlock(audioCtx, blockBuffer, 0, nullptr);
        }

        if (offlineMasterFx != nullptr && offlineMasterFx->hasActiveFx())
            offlineMasterFx->processChunked(blockBuffer, 0, numSamples, offlineFxMidi);

        tonalBalanceEQ.processBlock(blockBuffer, 0, numSamples);

        // Apply master gain/mute without bounceLimiter (zero nonlinear pumping)
        const float effectiveGain = masterMuted.load() ? 0.0f : masterGain.load();
        if (effectiveGain <= 0.0001f)
            blockBuffer.clear(0, numSamples);
        else if (std::abs(effectiveGain - 1.0f) > 0.0001f)
            blockBuffer.applyGain(0, numSamples, effectiveGain);
    };

    // 1. Acoustic pre-roll warm-up (render & discard)
    if (preRollSamples > 0)
    {
        const double preRollWallSec = static_cast<double>(preRollSamples) / renderSr;
        double preRollNativeSec = juce::jmax(0.0, (wallStartSec - preRollWallSec) * audioRatio);

        for (int64_t p = 0; p < preRollSamples; p += kBlockSize)
        {
            const int numSamples = static_cast<int>(juce::jmin<int64_t>(kBlockSize, preRollSamples - p));
            renderOneBlock(numSamples, preRollNativeSec, true, 0);
            preRollNativeSec += (static_cast<double>(numSamples) / renderSr) * audioRatio;
        }

        if (useMidi)
            midiPlayer.advancePositionWithoutReset(juce::jmax(0.0, midiWindowStartSec - 5e-8));
    }

    // 2. Render exactFrames stereo float32 conditioning bed (zero tail frames appended)
    const int numFrames = static_cast<int>(exactFrames);
    juce::AudioBuffer<float> bedBuffer(2, numFrames);
    bedBuffer.clear();

    double blockStartNativeSec = wallStartSec * audioRatio;
    for (int64_t samplePos = 0; samplePos < exactFrames; samplePos += kBlockSize)
    {
        const int numSamples = static_cast<int>(juce::jmin<int64_t>(kBlockSize, exactFrames - samplePos));
        renderOneBlock(numSamples, blockStartNativeSec, false, samplePos);

        const int dstOffset = static_cast<int>(samplePos);
        bedBuffer.copyFrom(0, dstOffset, blockBuffer, 0, 0, numSamples);
        bedBuffer.copyFrom(1, dstOffset, blockBuffer, 1, 0, numSamples);

        blockStartNativeSec += (static_cast<double>(numSamples) / renderSr) * audioRatio;
    }

    // 3. Post-process bedBuffer:
    //    (a) Flush NaN/Inf to 0.0f and subtract per-channel DC mean
    for (int ch = 0; ch < 2; ++ch)
    {
        float* data = bedBuffer.getWritePointer(ch);
        double sum = 0.0;
        for (int i = 0; i < numFrames; ++i)
        {
            if (!std::isfinite(data[i]))
                data[i] = 0.0f;
            sum += static_cast<double>(data[i]);
        }
        const float mean = static_cast<float>(sum / static_cast<double>(numFrames));
        if (std::abs(mean) > 1e-9f)
        {
            for (int i = 0; i < numFrames; ++i)
                data[i] -= mean;
        }
    }

    //    (b) Uniform attenuate-only -3.0 dBFS peak cap (0.7079f); NEVER boost quiet beds
    constexpr float kBedPeakCeiling = 0.7079f;
    float preCapPeak = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        preCapPeak = juce::jmax(preCapPeak, bedBuffer.getMagnitude(ch, 0, numFrames));
    if (preCapPeak > kBedPeakCeiling)
        bedBuffer.applyGain(0, numFrames, kBedPeakCeiling / preCapPeak);

    //    (c) ZERO head fade (Bar startBar Beat 1 transient lands at sample 0..1)
    //        2 ms raised-cosine tail fade ONLY
    const int fadeOutSamples = static_cast<int>(
        juce::jmin<int64_t>(exactFrames, std::llround(0.002 * renderSr)));
    if (fadeOutSamples > 1)
    {
        const int fadeStart = numFrames - fadeOutSamples;
        const double denom = static_cast<double>(fadeOutSamples - 1);
        float* chL = bedBuffer.getWritePointer(0);
        float* chR = bedBuffer.getWritePointer(1);
        for (int i = 0; i < fadeOutSamples; ++i)
        {
            const float gain = static_cast<float>(
                0.5 * (1.0 + std::cos(juce::MathConstants<double>::pi * static_cast<double>(i) / denom)));
            chL[fadeStart + i] *= gain;
            chR[fadeStart + i] *= gain;
        }
    }
    else if (fadeOutSamples == 1 && numFrames >= 1)
    {
        bedBuffer.getWritePointer(0)[numFrames - 1] = 0.0f;
        bedBuffer.getWritePointer(1)[numFrames - 1] = 0.0f;
    }

    //    (d) Measure final post-processed peak and RMS
    float finalPeak = 0.0f;
    double sumSq = 0.0;
    for (int ch = 0; ch < 2; ++ch)
    {
        const float* data = bedBuffer.getReadPointer(ch);
        for (int i = 0; i < numFrames; ++i)
        {
            const float s = data[i];
            const float a = std::abs(s);
            if (a > finalPeak)
                finalPeak = a;
            sumSq += static_cast<double>(s) * static_cast<double>(s);
        }
    }
    const float finalRms = static_cast<float>(
        std::sqrt(sumSq / static_cast<double>(static_cast<int64_t>(numFrames) * 2)));

    // 4. Write exactFrames stereo WAV
    outputFile.getParentDirectory().createDirectory();
    outputFile.deleteFile();
    std::unique_ptr<juce::FileOutputStream> outStream(outputFile.createOutputStream());
    if (outStream == nullptr || !outStream->openedOk())
    {
        DBG("AudioEngine::renderConditioningBedWav - Could not create output file");
        return false;
    }

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(outStream.get(), renderSr, 2, clampedBits, {}, 0));
    if (writer == nullptr)
    {
        DBG("AudioEngine::renderConditioningBedWav - Could not create WAV writer");
        return false;
    }
    outStream.release(); // writer now owns outStream

    const bool writeOk = writer->writeFromAudioSampleBuffer(bedBuffer, 0, numFrames);
    writer.reset(); // Flush & finalize WAV RIFF header cleanly
    if (!writeOk)
    {
        outputFile.deleteFile();
        DBG("AudioEngine::renderConditioningBedWav - Failed to write WAV frames");
        return false;
    }

    result.ok = true;
    result.numFramesWritten = exactFrames;
    result.peakLinear = finalPeak;
    result.rmsLinear = finalRms;

    DBG("AudioEngine::renderConditioningBedWav - Wrote " << exactFrames
        << " frames @ " << renderSr << " Hz / " << clampedBits << "-bit"
        << " (peak=" << finalPeak << ", rms=" << finalRms
        << ", mutedMidi=" << result.matchedMidiTrackCount
        << ", mutedAudio=" << result.matchedAudioTrackCount << ")");
    return true;
}

double AudioEngine::getPlaybackPosition() const
{
    if (usingFreeRunningClock.load())
        return freeRunningPositionSeconds.load();

    if (isUsingAudioFilePlayback())
        return audioTransportSource.getCurrentPosition();

    if (midiPlayer.hasMidiLoaded())
        return midiPlayer.getPosition();

    return freeRunningPositionSeconds.load();
}

void AudioEngine::setPlaybackPosition(double positionSeconds, bool silenceVoices)
{
    double clamped = juce::jmax(0.0, positionSeconds);
    if (!audioRecordingActive.load() && !recordingArmed.load())
    {
        const double totalDur = getTotalDuration();
        if (totalDur > 0.0)
            clamped = juce::jmin(clamped, totalDur);
    }

    freeRunningPositionSeconds.store(clamped);
    audioTrackEngine.resetClickPhase();

    if (audioFileLoaded.load())
    {
        const double audioLen = audioTransportSource.getLengthInSeconds();
        const double audioPos = (audioLen > 0.0) ? juce::jmin(clamped, audioLen) : clamped;
        audioTransportSource.setPosition(audioPos);
        audioResamplingSource.flushBuffers();
        if (isUsingAudioFilePlayback())
            usingFreeRunningClock.store(audioLen > 0.0 && clamped >= audioLen - 0.005);
    }
    else
    {
        audioResamplingSource.flushBuffers();
    }

    if (midiPlayer.hasMidiLoaded())
    {
        midiPlayer.setPosition(clamped);
        if (!isUsingAudioFilePlayback())
        {
            const double midiLen = midiPlayer.getTotalDuration();
            usingFreeRunningClock.store((!recordingArmed.load() && midiLen <= 0.0)
                                        || (midiLen > 0.0 && clamped >= midiLen - 0.005));
        }
    }
    else if (!isUsingAudioFilePlayback())
    {
        usingFreeRunningClock.store(true);
    }

    endOfStreamStopQueued.store(false, std::memory_order_release);
    eosAsyncStopPosted.store(false, std::memory_order_release);
    eosFadeState.store(static_cast<int>(EosFadeState::Inactive), std::memory_order_release);

    // Silence all sustaining track voices so scrubbing never leaves hanging notes or stacked distortion
    if (silenceVoices)
    {
        allTracksNotesOff(false);
        audioTrackEngine.requestAllTrackDspReset();
        masterBusDspResetPending.store(true, std::memory_order_release);
        if (midiPlayer.hasMidiLoaded() && !isUsingAudioFilePlayback() && clamped > 1e-6)
            midiPlayer.chaseControllersToPosition(clamped);
    }
    if (isPlaying())
        seekOrLoopDeclickPending.store(true, std::memory_order_release);

    notifyListeners([clamped](Listener* l) {
        l->playbackPositionChanged(clamped);
    });
}

void AudioEngine::setNativeBpm(double bpm)
{
    const double clampedBpm = juce::jlimit(30.0, 300.0, bpm > 0.0 ? bpm : 120.0);
    nativeAudioBpm.store(clampedBpm);
    playbackRateRatio.store(1.0);
    midiPlayer.setTempoMultiplier(1.0);
    audioResamplingSource.setResamplingRatio(1.0);
}

void AudioEngine::setPlaybackBpm(double targetBpm)
{
    double baseBpm = nativeAudioBpm.load();
    if (baseBpm <= 0.0)
        baseBpm = midiPlayer.getBPM() > 0.0 ? midiPlayer.getBPM() : 120.0;

    const double clampedTarget = juce::jlimit(30.0, 300.0, targetBpm);
    const double ratio = juce::jlimit(0.5, 2.0, clampedTarget / baseBpm);
    playbackRateRatio.store(ratio);
    midiPlayer.setTempoMultiplier(ratio);
    audioResamplingSource.setResamplingRatio(ratio);
}

double AudioEngine::getTotalDuration() const
{
    double baseDuration = 0.0;
    if (isUsingAudioFilePlayback())
    {
        const double audioLength = audioTransportSource.getLengthInSeconds();
        if (audioLength > 0.0)
            baseDuration = audioLength;
    }
    else if (midiPlayer.hasMidiLoaded())
    {
        baseDuration = midiPlayer.getTotalDuration();
    }

    const double audioTracksDuration = audioTrackEngine.getTotalDurationSeconds(
        nativeAudioBpm.load(), playbackRateRatio.load());

    return juce::jmax(baseDuration, audioTracksDuration);
}

AudioEngine::Track* AudioEngine::addTrack(const juce::String& name)
{
    const juce::ScopedLock sl(tracksLock);
    int id = (int)tracks.size(); // Simple ID generation
    auto newTrack = std::make_unique<Track>(id, name, formatManager);
    if (id >= 0 && id < kMaxFastTrackSlots)
        newTrack->setAttachedPadSampler(&perTrackPadSamplers[(size_t)id]);
    if (currentSampleRate > 0)
        newTrack->prepareToPlay(currentSampleRate, currentBufferSize);
    
    auto* ptr = newTrack.get();
    tracks.push_back(std::move(newTrack));
    if (id >= 0 && id < kMaxFastTrackSlots)
        fastTrackSlots[(size_t)id].store(ptr, std::memory_order_release);
    return ptr;
}

void AudioEngine::removeTrack(int index)
{
    std::unique_ptr<Track> retiredTrack;
    {
        const juce::ScopedLock sl(tracksLock);
        if (index >= 0 && index < (int)tracks.size())
        {
            if (tracks[(size_t)index])
            {
                if (auto oldFx = tracks[(size_t)index]->swapFxChainSnapshot(nullptr))
                    retireLiveFxChain(std::move(oldFx));
            }

            // Publish updated fastTrackSlots BEFORE removing the Track from `tracks`
            // so no lock-free audio-thread reader can ever observe a freed Track*.
            for (int i = 0; i < kMaxFastTrackSlots; ++i)
            {
                Track* slotPtr = nullptr;
                if (i < index)
                    slotPtr = tracks[(size_t)i].get();
                else if (i + 1 < (int)tracks.size())
                    slotPtr = tracks[(size_t)(i + 1)].get();
                fastTrackSlots[(size_t)i].store(slotPtr, std::memory_order_seq_cst);
            }

            retiredTrack = std::move(tracks[(size_t)index]);
            tracks.erase(tracks.begin() + index);
        }
    }

    if (retiredTrack)
    {
        {
            const juce::SpinLock::ScopedLockType rsl(retiredTracksLock);
            retiredTracks.push_back(std::move(retiredTrack));
        }
        collectRetiredTracks();
    }
}

void AudioEngine::collectRetiredTracks()
{
    if (activeAudioCallbacks.load(std::memory_order_seq_cst) > 0
        || activeFastTrackReaders.load(std::memory_order_seq_cst) > 0)
        return;

    std::vector<std::unique_ptr<Track>> readyToFree;
    {
        const juce::SpinLock::ScopedLockType sl(retiredTracksLock);
        if (retiredTracks.empty())
            return;
        if (activeAudioCallbacks.load(std::memory_order_seq_cst) > 0
            || activeFastTrackReaders.load(std::memory_order_seq_cst) > 0)
            return;
        readyToFree.swap(retiredTracks);
    }
    readyToFree.clear(); // Destroy retired Track instances outside all locks
}

//==============================================================================
// Live Mix Per-MIDI-Track, Group Bus (drums/bass/melodic), and Master FX
//==============================================================================

int AudioEngine::parseLiveFxBusIndex(const juce::String& busName) noexcept
{
    const juce::String lower = busName.trim().toLowerCase();
    if (lower == "drums")   return kLiveFxBusDrums;
    if (lower == "bass")    return kLiveFxBusBass;
    if (lower == "melodic") return kLiveFxBusMelodic;
    if (lower == "master")  return kLiveFxBusMaster;
    return -1;
}

int AudioEngine::parseTrackBusGroupIndex(const juce::String& busGroup) noexcept
{
    const juce::String lower = busGroup.trim().toLowerCase();
    if (lower == "drums")   return kLiveFxBusDrums;
    if (lower == "bass")    return kLiveFxBusBass;
    if (lower == "melodic") return kLiveFxBusMelodic;
    return -1;
}

juce::String AudioEngine::trackBusGroupIndexToString(int busIndex)
{
    switch (busIndex)
    {
        case kLiveFxBusDrums: return "drums";
        case kLiveFxBusBass:  return "bass";
        default:              return "melodic";
    }
}

AudioEngine::Track* AudioEngine::getFastTrackPointer(int trackIndex) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
        return fastTrackSlots[(size_t)trackIndex].load(std::memory_order_seq_cst);

    const juce::ScopedLock sl(tracksLock);
    if (trackIndex >= 0 && trackIndex < (int)tracks.size())
        return tracks[(size_t)trackIndex].get();
    return nullptr;
}

AudioTrackEngine::TrackFxChainPtr AudioEngine::getBusFxChainSnapshot(int busIndex) const
{
    if (busIndex < 0 || busIndex >= kNumLiveFxBuses)
        return nullptr;
    const juce::SpinLock::ScopedLockType sl(busFxLocks[(size_t)busIndex]);
    return busFxChains[(size_t)busIndex];
}

AudioTrackEngine::TrackFxChainPtr AudioEngine::swapBusFxChainSnapshot(int busIndex,
                                                                      AudioTrackEngine::TrackFxChainPtr next)
{
    if (busIndex < 0 || busIndex >= kNumLiveFxBuses)
        return nullptr;
    const juce::SpinLock::ScopedLockType sl(busFxLocks[(size_t)busIndex]);
    auto previous = std::move(busFxChains[(size_t)busIndex]);
    busFxChains[(size_t)busIndex] = std::move(next);
    return previous;
}

void AudioEngine::retireLiveFxChain(AudioTrackEngine::TrackFxChainPtr chain)
{
    if (!chain)
        return;
    const juce::SpinLock::ScopedLockType sl(retiredLiveFxChainsLock);
    retiredLiveFxChains.push_back(std::move(chain));
}

void AudioEngine::resetAllLiveFxDspStates()
{
    for (int busIdx = 0; busIdx < kNumLiveFxBuses; ++busIdx)
    {
        if (auto fx = getBusFxChainSnapshot(busIdx))
            fx->reset();
    }

    const juce::ScopedLock sl(tracksLock);
    for (auto& track : tracks)
    {
        if (track)
        {
            if (auto fx = track->getFxChainSnapshot())
                fx->reset();
        }
    }
}

juce::String AudioEngine::classifyTrackBusGroup(int trackIndex,
                                                const juce::String& trackName,
                                                const juce::String& instrumentId)
{
    if (trackIndex == 9)
        return "drums";

    const juce::String combined = (trackName + " " + instrumentId).toLowerCase();

    const bool isClearlyKit = combined.contains("drum")
                           || combined.contains("kit")
                           || combined.contains("perc")
                           || combined.contains("hat")
                           || combined.contains("snare")
                           || combined.contains("kick");

    const bool isBass = combined.contains("bass")
                     || combined.contains("sub_bass")
                     || combined.contains("808_sub")
                     || combined.contains("moog_sub")
                     || combined.contains("upright");

    const bool isDrumToken = isClearlyKit
                          || combined.contains("gm_808")
                          || combined.contains("gm_acoustic");

    if (isDrumToken && (!isBass || isClearlyKit))
        return "drums";

    if (isBass)
        return "bass";

    return "melodic";
}

void AudioEngine::setTrackBusGroup(int trackIndex, const juce::String& busGroup)
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    Track* track = getFastTrackPointer(trackIndex);
    if (track == nullptr)
        return;

    const juce::String lower = busGroup.trim().toLowerCase();
    if (lower.isEmpty() || lower == "auto")
    {
        track->setExplicitBusGroup(-1);
        return;
    }

    const int idx = parseTrackBusGroupIndex(lower);
    if (idx >= 0)
        track->setExplicitBusGroup(idx);
}

juce::String AudioEngine::getTrackBusGroup(int trackIndex) const
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    Track* track = getFastTrackPointer(trackIndex);
    if (track == nullptr)
        return "melodic";
    return trackBusGroupIndexToString(track->getEffectiveBusGroupIndex());
}

bool AudioEngine::setMidiTrackFXChain(int trackIndex, const juce::var& chainJson)
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    Track* track = getFastTrackPointer(trackIndex);
    if (track == nullptr)
        return false;

    const auto* arr = chainJson.getArray();
    const bool isEmptyRequest = (arr == nullptr || arr->isEmpty());
    auto curChain = track->getFxChainSnapshot();

    if (isEmptyRequest)
    {
        if (!curChain)
            return true;
        if (auto oldChain = track->swapFxChainSnapshot(nullptr))
            retireLiveFxChain(std::move(oldChain));
        return true;
    }

    const double sr = preparedFxSampleRate.load(std::memory_order_acquire);
    const int bs = preparedFxBlockSize.load(std::memory_order_acquire);
    const juce::String normalizedJson = juce::JSON::toString(chainJson, true);
    if (curChain
        && !curChain->liveParamsMutated.load(std::memory_order_acquire)
        && curChain->sourceJson == normalizedJson
        && std::abs(curChain->preparedSampleRate - sr) < 0.5
        && curChain->preparedBlockSize >= bs)
    {
        return true;
    }

    auto nextChain = AudioTrackEngine::buildPreparedFxChain(chainJson, sr, bs);
    if (auto oldChain = track->swapFxChainSnapshot(std::move(nextChain)))
        retireLiveFxChain(std::move(oldChain));
    return true;
}

bool AudioEngine::setMidiTrackFXChainFromJsonString(int trackIndex, const juce::String& jsonText)
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    Track* track = getFastTrackPointer(trackIndex);
    if (track == nullptr)
        return false;

    if (jsonText.trim().isEmpty())
    {
        clearMidiTrackFXChain(trackIndex);
        return true;
    }
    return setMidiTrackFXChain(trackIndex, juce::JSON::parse(jsonText));
}

bool AudioEngine::setMidiTrackFXParameterLive(int trackIndex,
                                              const juce::String& slotId,
                                              const juce::String& paramKey,
                                              float value) noexcept
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    Track* track = getFastTrackPointer(trackIndex);
    if (track == nullptr)
        return false;
    auto fx = track->getFxChainSnapshot();
    if (!fx)
        return false;
    return fx->updateSlotParameter(slotId, paramKey, value);
}

void AudioEngine::clearMidiTrackFXChain(int trackIndex)
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    if (Track* track = getFastTrackPointer(trackIndex))
    {
        if (auto oldChain = track->swapFxChainSnapshot(nullptr))
            retireLiveFxChain(std::move(oldChain));
    }
}

juce::String AudioEngine::getMidiTrackFXChainJson(int trackIndex) const
{
    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    if (Track* track = getFastTrackPointer(trackIndex))
    {
        if (auto fx = track->getFxChainSnapshot())
            return fx->exportCurrentJson();
    }
    return {};
}

bool AudioEngine::setBusFXChain(const juce::String& busName, const juce::var& chainJson)
{
    const int busIdx = parseLiveFxBusIndex(busName);
    if (busIdx < 0)
        return false;

    const auto* arr = chainJson.getArray();
    const bool isEmptyRequest = (arr == nullptr || arr->isEmpty());
    auto curChain = getBusFxChainSnapshot(busIdx);

    if (isEmptyRequest)
    {
        if (!curChain)
            return true;
        if (auto oldChain = swapBusFxChainSnapshot(busIdx, nullptr))
            retireLiveFxChain(std::move(oldChain));
        return true;
    }

    const double sr = preparedFxSampleRate.load(std::memory_order_acquire);
    const int bs = preparedFxBlockSize.load(std::memory_order_acquire);
    const juce::String normalizedJson = juce::JSON::toString(chainJson, true);
    if (curChain
        && !curChain->liveParamsMutated.load(std::memory_order_acquire)
        && curChain->sourceJson == normalizedJson
        && std::abs(curChain->preparedSampleRate - sr) < 0.5
        && curChain->preparedBlockSize >= bs)
    {
        return true;
    }

    auto nextChain = AudioTrackEngine::buildPreparedFxChain(chainJson, sr, bs);
    if (auto oldChain = swapBusFxChainSnapshot(busIdx, std::move(nextChain)))
        retireLiveFxChain(std::move(oldChain));
    return true;
}

bool AudioEngine::setBusFXChainFromJsonString(const juce::String& busName, const juce::String& jsonText)
{
    const int busIdx = parseLiveFxBusIndex(busName);
    if (busIdx < 0)
        return false;

    if (jsonText.trim().isEmpty())
    {
        clearBusFXChain(busName);
        return true;
    }
    return setBusFXChain(busName, juce::JSON::parse(jsonText));
}

bool AudioEngine::setBusFXParameterLive(const juce::String& busName,
                                        const juce::String& slotId,
                                        const juce::String& paramKey,
                                        float value) noexcept
{
    const int busIdx = parseLiveFxBusIndex(busName);
    if (busIdx < 0)
        return false;
    auto fx = getBusFxChainSnapshot(busIdx);
    if (!fx)
        return false;
    return fx->updateSlotParameter(slotId, paramKey, value);
}

void AudioEngine::clearBusFXChain(const juce::String& busName)
{
    const int busIdx = parseLiveFxBusIndex(busName);
    if (busIdx < 0)
        return;

    if (auto oldChain = swapBusFxChainSnapshot(busIdx, nullptr))
        retireLiveFxChain(std::move(oldChain));
}

void AudioEngine::clearAllLiveFxChains()
{
    for (int busIdx = 0; busIdx < kNumLiveFxBuses; ++busIdx)
    {
        if (auto oldChain = swapBusFxChainSnapshot(busIdx, nullptr))
            retireLiveFxChain(std::move(oldChain));
    }

    const juce::ScopedLock sl(tracksLock);
    for (auto& track : tracks)
    {
        if (track)
        {
            if (auto oldChain = track->swapFxChainSnapshot(nullptr))
                retireLiveFxChain(std::move(oldChain));
        }
    }
}

juce::String AudioEngine::getBusFXChainJson(const juce::String& busName) const
{
    const int busIdx = parseLiveFxBusIndex(busName);
    if (busIdx < 0)
        return {};

    if (auto fx = getBusFxChainSnapshot(busIdx))
        return fx->exportCurrentJson();
    return {};
}

int AudioEngine::collectRetiredLiveFxChains()
{
    std::vector<AudioTrackEngine::TrackFxChainPtr> readyToFree;
    {
        const juce::SpinLock::ScopedLockType sl(retiredLiveFxChainsLock);
        if (!retiredLiveFxChains.empty())
        {
            std::vector<AudioTrackEngine::TrackFxChainPtr> stillInUse;
            stillInUse.reserve(retiredLiveFxChains.size());
            for (auto& chain : retiredLiveFxChains)
            {
                if (!chain)
                    continue;
                if (chain.use_count() <= 1)
                    readyToFree.push_back(std::move(chain));
                else
                    stillInUse.push_back(std::move(chain));
            }
            retiredLiveFxChains = std::move(stillInUse);
        }
    }

    const int freedCount = static_cast<int>(readyToFree.size());
    readyToFree.clear(); // Free retired DSP processor chains outside all locks on message/UI thread
    collectRetiredTracks();
    return freedCount;
}

size_t AudioEngine::getRetiredLiveFxChainCount() const
{
    const juce::SpinLock::ScopedLockType sl(retiredLiveFxChainsLock);
    return retiredLiveFxChains.size();
}

AudioEngine::Track* AudioEngine::getTrack(int index)
{
    const juce::ScopedLock sl(tracksLock);
    if (index >= 0 && index < tracks.size())
        return tracks[index].get();
    return nullptr;
}

int AudioEngine::getNumTracks() const
{
    const juce::ScopedLock sl(tracksLock);
    return (int)tracks.size();
}

void AudioEngine::playNote(int trackIndex, int noteNumber, float velocity, float durationSeconds)
{
    const float effectiveDurationSeconds = (durationSeconds > 0.0f ? durationSeconds : 0.25f);
    const int delayMs = juce::jlimit(1, 60 * 1000, (int)std::round(effectiveDurationSeconds * 1000.0f));

    // If auditioning on an MPC Sample / Kit track, play that track's custom pad sample (and never leak Default Sine on muted pads!)
    const int clampedTrack = juce::jlimit(0, kMaxFastTrackSlots - 1, trackIndex);
    auto& trackSampler = getMpcPadSamplerForTrack(clampedTrack);
    const int kitTrack = mpcPadPlaybackTrack.load();
    const bool sampleOnlyTrack = isTrackMpcSampleOnly(clampedTrack);
    const bool hasTrackKit = trackSampler.hasAnyCustomSamples();
    if (sampleOnlyTrack || hasTrackKit || (kitTrack >= 0 && trackIndex == kitTrack))
    {
        if (isMpcMidiNoteMutedForTrack(clampedTrack, noteNumber))
            return;

        if (trackSampler.triggerByMidiNote(noteNumber, velocity))
        {
            auto alive = aliveToken;
            juce::Timer::callAfterDelay(delayMs, [this, alive, clampedTrack, noteNumber]() {
                if (!alive || !alive->load() || shuttingDown.load() || !initialised.load())
                    return;
                getMpcPadSamplerForTrack(clampedTrack).releaseByMidiNote(noteNumber);
            });
            return;
        }

        if (sampleOnlyTrack)
            return;
    }

    if (auto* track = getTrack(trackIndex))
        track->noteOn(noteNumber, velocity);

    // Fire-and-forget preview notes must be turned off, otherwise they can sustain indefinitely.
    // If durationSeconds isn't provided, use a short default so clicks on keys/notes don't stick.
    auto alive = aliveToken;
    juce::Timer::callAfterDelay(delayMs, [this, alive, trackIndex, noteNumber]() {
        if (!alive || !alive->load() || shuttingDown.load() || !initialised.load())
            return;

        if (auto* track = getTrack(trackIndex))
            track->noteOff(noteNumber);
    });
}

void AudioEngine::startLiveKeyNote(int audioTrackIndex, int noteNumber, float velocity)
{
    if (audioTrackIndex < 0 || audioTrackIndex >= kMaxFastTrackSlots)
        return;

    const int clampedTrack = audioTrackIndex;
    const int clampedNote = juce::jlimit(0, 127, noteNumber);
    const float clampedVel = juce::jlimit(0.05f, 1.0f, velocity);

    auto& trackSampler = getMpcPadSamplerForTrack(clampedTrack);
    const bool sampleOnlyTrack = isTrackMpcSampleOnly(clampedTrack);
    const int mappedPad = trackSampler.findPadIndexForMidiNote(clampedNote);
    const bool hasCustomPadForNote = (mappedPad >= 0 && trackSampler.hasCustomSample(mappedPad));
    const int kitTrack = mpcPadPlaybackTrack.load();
    const bool checkMpcRoute = sampleOnlyTrack
        || hasCustomPadForNote
        || (kitTrack >= 0 && clampedTrack == kitTrack && trackSampler.hasAnyCustomSamples());

    if (checkMpcRoute)
    {
        if (isMpcMidiNoteMutedForTrack(clampedTrack, clampedNote))
            return;

        if (trackSampler.triggerByMidiNote(clampedNote, clampedVel))
        {
            if (mappedPad >= 0)
                mpcController.setPadHitFlash(mappedPad, clampedVel, true);
            return;
        }

        if (sampleOnlyTrack)
            return;
    }

    triggerTrackSynthAudition(clampedTrack, clampedNote, clampedVel, false);
}

void AudioEngine::stopLiveKeyNote(int audioTrackIndex, int noteNumber)
{
    if (audioTrackIndex < 0 || audioTrackIndex >= kMaxFastTrackSlots)
        return;

    const int clampedTrack = audioTrackIndex;
    const int clampedNote = juce::jlimit(0, 127, noteNumber);

    auto& trackSampler = getMpcPadSamplerForTrack(clampedTrack);
    const bool sampleOnlyTrack = isTrackMpcSampleOnly(clampedTrack);
    const int mappedPad = trackSampler.findPadIndexForMidiNote(clampedNote);
    const bool hasCustomPadForNote = (mappedPad >= 0 && trackSampler.hasCustomSample(mappedPad));
    const int kitTrack = mpcPadPlaybackTrack.load();
    const bool checkMpcRoute = sampleOnlyTrack
        || hasCustomPadForNote
        || (kitTrack >= 0 && clampedTrack == kitTrack && trackSampler.hasAnyCustomSamples());

    if (checkMpcRoute)
    {
        trackSampler.releaseByMidiNote(clampedNote);
        if (mappedPad >= 0)
            mpcController.setPadHitFlash(mappedPad, 0.0f, false);

        if (sampleOnlyTrack || hasCustomPadForNote)
            return;
    }

    stopTrackSynthAudition(clampedTrack);
}

//==============================================================================
// Live Track Synth Audition (Slice 16.2)
//==============================================================================

void AudioEngine::clearAllTrackSynthAuditionState() noexcept
{
    const juce::SpinLock::ScopedLockType sl(synthAuditionLock);
    for (auto& slot : trackSynthAuditionSlots)
    {
        slot.active.store(false, std::memory_order_release);
        slot.tailSamplesRemaining.store(0, std::memory_order_release);
        slot.activeNotes.fill(-1);
        slot.numActiveNotes = 0;
    }
    activeSynthAuditionMask.store(0, std::memory_order_release);
    anySynthAuditionTailActive.store(false, std::memory_order_release);
}

void AudioEngine::triggerTrackSynthAudition(int audioTrackIndex,
                                            int midiNote,
                                            float velocity,
                                            bool chordMode)
{
    if (audioTrackIndex < 0 || audioTrackIndex >= kMaxFastTrackSlots)
        return;

    auto* track = getTrack(audioTrackIndex);
    if (track == nullptr)
        return;

    const int rootNote = juce::jlimit(0, 127, midiNote);
    const float clampedVel = juce::jlimit(0.05f, 1.0f, velocity);

    std::array<int, kMaxAuditionNotesPerTrack> prevNotes {};
    int numPrevNotes = 0;

    std::array<int, kMaxAuditionNotesPerTrack> nextNotes { -1, -1, -1, -1 };
    int numNextNotes = 0;
    nextNotes[static_cast<size_t>(numNextNotes++)] = rootNote;
    if (chordMode)
    {
        if (rootNote + 3 <= 127)
            nextNotes[static_cast<size_t>(numNextNotes++)] = rootNote + 3;
        if (rootNote + 7 <= 127)
            nextNotes[static_cast<size_t>(numNextNotes++)] = rootNote + 7;
    }

    {
        const juce::SpinLock::ScopedLockType sl(synthAuditionLock);
        auto& slot = trackSynthAuditionSlots[static_cast<size_t>(audioTrackIndex)];
        numPrevNotes = juce::jlimit(0, kMaxAuditionNotesPerTrack, slot.numActiveNotes);
        for (int i = 0; i < numPrevNotes; ++i)
            prevNotes[static_cast<size_t>(i)] = slot.activeNotes[static_cast<size_t>(i)];

        slot.activeNotes = nextNotes;
        slot.numActiveNotes = numNextNotes;
        slot.tailSamplesRemaining.store(0, std::memory_order_release);
        slot.active.store(true, std::memory_order_release);
        activeSynthAuditionMask.fetch_or(1u << static_cast<uint32_t>(audioTrackIndex),
                                         std::memory_order_acq_rel);
    }

    const bool isMpcSampleOnly = track->isMpcSampleTrack();
    auto& trackSampler = getMpcPadSamplerForTrack(audioTrackIndex);

    // Cleanly release prior audition notes before triggering new ones (zero voice buildup)
    for (int i = 0; i < numPrevNotes; ++i)
    {
        const int prevNote = prevNotes[static_cast<size_t>(i)];
        if (prevNote >= 0 && prevNote <= 127)
        {
            if (isMpcSampleOnly)
                trackSampler.releaseByMidiNote(prevNote);
            else
                track->noteOff(prevNote);
        }
    }

    for (int i = 0; i < numNextNotes; ++i)
    {
        const int note = nextNotes[static_cast<size_t>(i)];
        if (note >= 0 && note <= 127)
        {
            if (isMpcSampleOnly)
                trackSampler.triggerByMidiNote(note, clampedVel);
            else
                track->noteOn(note, clampedVel);
        }
    }
}

void AudioEngine::stopTrackSynthAudition(int audioTrackIndex)
{
    if (audioTrackIndex < 0)
    {
        for (int idx = 0; idx < kMaxFastTrackSlots; ++idx)
            stopTrackSynthAudition(idx);
        return;
    }

    if (audioTrackIndex >= kMaxFastTrackSlots)
        return;

    std::array<int, kMaxAuditionNotesPerTrack> prevNotes {};
    int numPrevNotes = 0;
    const double sr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const int releaseTailSamples = static_cast<int>(sr * 2.5);

    {
        const juce::SpinLock::ScopedLockType sl(synthAuditionLock);
        auto& slot = trackSynthAuditionSlots[static_cast<size_t>(audioTrackIndex)];
        numPrevNotes = juce::jlimit(0, kMaxAuditionNotesPerTrack, slot.numActiveNotes);
        for (int i = 0; i < numPrevNotes; ++i)
            prevNotes[static_cast<size_t>(i)] = slot.activeNotes[static_cast<size_t>(i)];

        slot.activeNotes.fill(-1);
        slot.numActiveNotes = 0;
        slot.active.store(false, std::memory_order_release);
        activeSynthAuditionMask.fetch_and(~(1u << static_cast<uint32_t>(audioTrackIndex)),
                                          std::memory_order_acq_rel);

        if (numPrevNotes > 0)
        {
            slot.tailSamplesRemaining.store(releaseTailSamples, std::memory_order_release);
            anySynthAuditionTailActive.store(true, std::memory_order_release);
        }
    }

    if (numPrevNotes > 0)
    {
        if (auto* track = getTrack(audioTrackIndex))
        {
            const bool isMpcSampleOnly = track->isMpcSampleTrack();
            auto& trackSampler = getMpcPadSamplerForTrack(audioTrackIndex);
            for (int i = 0; i < numPrevNotes; ++i)
            {
                const int prevNote = prevNotes[static_cast<size_t>(i)];
                if (prevNote >= 0 && prevNote <= 127)
                {
                    if (isMpcSampleOnly)
                        trackSampler.releaseByMidiNote(prevNote);
                    else
                        track->noteOff(prevNote);
                }
            }
        }
    }
}

bool AudioEngine::isTrackSynthAuditionActive(int audioTrackIndex) const noexcept
{
    if (audioTrackIndex < 0 || audioTrackIndex >= kMaxFastTrackSlots)
        return false;
    return trackSynthAuditionSlots[static_cast<size_t>(audioTrackIndex)].active.load(std::memory_order_acquire);
}

//==============================================================================
// Akai MPC 16-Pad Sampler & Hardware MIDI Input Helpers
//==============================================================================

int AudioEngine::resolveLegacyActiveMpcTrackIndex() const noexcept
{
    const int midiTrack = mpcPadMidiTrack.load();
    if (midiTrack >= 0 && midiTrack < kMaxFastTrackSlots)
        return midiTrack;
    const int playbackTrack = mpcPadPlaybackTrack.load();
    if (playbackTrack >= 0 && playbackTrack < kMaxFastTrackSlots)
        return playbackTrack;
    return 0;
}

void AudioEngine::allMpcPadSamplersNotesOff()
{
    for (auto& padSampler : perTrackPadSamplers)
        padSampler.allNotesOff();
    chopPreviewSampler.allNotesOff();
}

MpcPadSampler& AudioEngine::getMpcPadSamplerForTrack(int audioTrackIndex)
{
    const int idx = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    return perTrackPadSamplers[static_cast<size_t>(idx)];
}

const MpcPadSampler& AudioEngine::getMpcPadSamplerForTrack(int audioTrackIndex) const
{
    const int idx = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    return perTrackPadSamplers[static_cast<size_t>(idx)];
}

void AudioEngine::setMpcPadPlaybackTrack(int audioTrackIndex)
{
    const int prevTrack = mpcPadPlaybackTrack.load();
    mpcPadPlaybackTrack.store(audioTrackIndex);

    if (audioTrackIndex < 0 || audioTrackIndex >= kMaxFastTrackSlots)
        return;

    auto& dstSampler = perTrackPadSamplers[static_cast<size_t>(audioTrackIndex)];
    if (dstSampler.hasAnyCustomSamples())
        return;

    // Legacy single-kit test/caller compatibility: if the target track's sampler has no custom
    // samples while the previous playback track (or active MIDI track when unbound) holds custom
    // samples and is NOT a dedicated mpcSampleOnly track, shallow-copy its pad slots (zero PCM copy)
    // without ever overwriting a distinct mpcSampleOnly track.
    int srcTrack = prevTrack;
    if (srcTrack < 0 || srcTrack >= kMaxFastTrackSlots)
        srcTrack = mpcPadMidiTrack.load();
    if (srcTrack >= 0 && srcTrack < kMaxFastTrackSlots && srcTrack != audioTrackIndex)
    {
        if (!isTrackMpcSampleOnly(srcTrack)
            && perTrackPadSamplers[static_cast<size_t>(srcTrack)].hasAnyCustomSamples())
        {
            dstSampler.copyPadSlotsFrom(perTrackPadSamplers[static_cast<size_t>(srcTrack)]);
        }
    }
}

bool AudioEngine::loadMpcPadSampleForTrack(int audioTrackIndex,
                                           int padIndex,
                                           const juce::File& audioFile,
                                           const juce::String& customName,
                                           int customRootNote)
{
    const int clampedTrack = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    const bool ok = getMpcPadSamplerForTrack(clampedTrack).loadSampleForPad(
        padIndex, audioFile, formatManager, customName, customRootNote);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(clampedTrack);
    return ok;
}

bool AudioEngine::loadMpcPadSharedSampleForTrack(int audioTrackIndex,
                                                 int padIndex,
                                                 std::shared_ptr<const MpcPadSampleData> sharedSample,
                                                 int64_t sliceStartSample,
                                                 int64_t sliceEndSample,
                                                 const juce::String& customName,
                                                 int customRootNote)
{
    const int clampedTrack = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    const bool ok = getMpcPadSamplerForTrack(clampedTrack).loadSharedSampleForPad(
        padIndex,
        std::move(sharedSample),
        sliceStartSample,
        sliceEndSample,
        customName,
        customRootNote);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(clampedTrack);
    return ok;
}

bool AudioEngine::loadMpcPadInstrumentForTrack(int audioTrackIndex,
                                               int padIndex,
                                               const InstrumentDefinition& def,
                                               const juce::String& customName,
                                               int customRootNote)
{
    const int clampedTrack = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    const bool ok = getMpcPadSamplerForTrack(clampedTrack).loadInstrumentForPad(
        padIndex, def, formatManager, customName, customRootNote);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(clampedTrack);
    return ok;
}

bool AudioEngine::loadMpcPadInstrumentForTrack(int audioTrackIndex,
                                               int padIndex,
                                               const juce::String& instrumentId)
{
    const int clampedTrack = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    const bool ok = getMpcPadSamplerForTrack(clampedTrack).loadInstrumentForPad(
        padIndex, instrumentId, expansionLoader, formatManager);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(clampedTrack);
    return ok;
}

MpcXpmLoadResult AudioEngine::loadMpcPadXpmKitForTrack(int audioTrackIndex, const juce::File& xpmFile)
{
    const int clampedTrack = juce::jlimit(0, kMaxFastTrackSlots - 1, audioTrackIndex);
    auto res = getMpcPadSamplerForTrack(clampedTrack).loadXpmKit(xpmFile, formatManager);
    if (res.success && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(clampedTrack);
    return res;
}

void AudioEngine::resetAllMpcPadSamplersToDefaults()
{
    for (auto& padSampler : perTrackPadSamplers)
        padSampler.resetAllPadsToDefaults();
    chopPreviewSampler.resetAllPadsToDefaults();
    clearAllMpcTrackPadMutes();
    mpcPadPlaybackTrack.store(-1);
}

bool AudioEngine::loadMpcPadSample(int padIndex,
                                   const juce::File& audioFile,
                                   const juce::String& customName,
                                   int customRootNote)
{
    return loadMpcPadSampleForTrack(resolveLegacyActiveMpcTrackIndex(),
                                    padIndex,
                                    audioFile,
                                    customName,
                                    customRootNote);
}

bool AudioEngine::loadMpcPadSharedSample(int padIndex,
                                         std::shared_ptr<const MpcPadSampleData> sharedSample,
                                         int64_t sliceStartSample,
                                         int64_t sliceEndSample,
                                         const juce::String& customName,
                                         int customRootNote)
{
    return loadMpcPadSharedSampleForTrack(resolveLegacyActiveMpcTrackIndex(),
                                          padIndex,
                                          std::move(sharedSample),
                                          sliceStartSample,
                                          sliceEndSample,
                                          customName,
                                          customRootNote);
}

bool AudioEngine::loadMpcPadInstrument(int padIndex, const juce::String& instrumentId)
{
    return loadMpcPadInstrumentForTrack(resolveLegacyActiveMpcTrackIndex(), padIndex, instrumentId);
}

MpcXpmLoadResult AudioEngine::loadMpcPadXpmKit(const juce::File& xpmFile)
{
    return loadMpcPadXpmKitForTrack(resolveLegacyActiveMpcTrackIndex(), xpmFile);
}

void AudioEngine::resolveMpcPadPerformanceParams(int physicalPadIndex,
                                                 float rawVelocity,
                                                 int& outSourcePadIndex,
                                                 int& outResolvedMidiNote,
                                                 float& outEffectiveVelocity,
                                                 MpcVoiceOverride& outVoiceOverride,
                                                 bool& outUseSixteenLevelVelocity,
                                                 int targetAudioTrackIndex) const
{
    const int padIdx = juce::jlimit(0, MpcPadSampler::numPads - 1, physicalPadIndex);
    const bool sixteenLevel = mpcSixteenLevelEnabled.load();
    const auto mode = getMpcSixteenLevelMode();

    outSourcePadIndex = sixteenLevel
        ? juce::jlimit(0, MpcPadSampler::numPads - 1, mpcSixteenLevelPadIndex.load())
        : padIdx;

    outVoiceOverride = MpcVoiceOverride{};
    outUseSixteenLevelVelocity = false;

    if (sixteenLevel)
    {
        switch (mode)
        {
            case MpcSixteenLevelMode::Velocity:
                outUseSixteenLevelVelocity = true;
                outEffectiveVelocity = AkaiMpcController::computeSixteenLevelVelocity(padIdx);
                break;

            case MpcSixteenLevelMode::Tune:
                outVoiceOverride.tuneSemitonesOffset = AkaiMpcController::computeSixteenLevelTuneSemitones(padIdx);
                outEffectiveVelocity = mpcFullLevelEnabled.load() ? 1.0f : juce::jlimit(0.05f, 1.0f, rawVelocity);
                break;

            case MpcSixteenLevelMode::Decay:
                outVoiceOverride.decayMsOverride = AkaiMpcController::computeSixteenLevelDecayMs(padIdx);
                outEffectiveVelocity = mpcFullLevelEnabled.load() ? 1.0f : juce::jlimit(0.05f, 1.0f, rawVelocity);
                break;

            case MpcSixteenLevelMode::Filter:
                outVoiceOverride.filterCutoffHzOverride = AkaiMpcController::computeSixteenLevelFilterCutoffHz(padIdx);
                outEffectiveVelocity = mpcFullLevelEnabled.load() ? 1.0f : juce::jlimit(0.05f, 1.0f, rawVelocity);
                break;
        }
    }
    else
    {
        outEffectiveVelocity = mpcFullLevelEnabled.load() ? 1.0f : juce::jlimit(0.05f, 1.0f, rawVelocity);
    }

    const int resolvedTrack = (targetAudioTrackIndex >= 0)
        ? juce::jlimit(0, kMaxFastTrackSlots - 1, targetAudioTrackIndex)
        : resolveLegacyActiveMpcTrackIndex();
    const auto& targetSampler = getMpcPadSamplerForTrack(resolvedTrack);
    const auto cfg = targetSampler.getPadConfig(outSourcePadIndex);
    const bool hasCustomSample = targetSampler.hasCustomSample(outSourcePadIndex);
    const int bankOffset = AkaiMpcController::bankIndexToTransposeSemitones(mpcPadBank.load());

    if (hasCustomSample)
    {
        // Custom sample pads keep their mapped MIDI note across banks so recorded notes play back accurately
        outResolvedMidiNote = cfg.midiNote;
    }
    else
    {
        const int tuneShift = (sixteenLevel && mode == MpcSixteenLevelMode::Tune)
            ? (int)std::round(outVoiceOverride.tuneSemitonesOffset)
            : 0;
        outResolvedMidiNote = juce::jlimit(0, 127, cfg.midiNote + bankOffset + tuneShift);
    }
}

void AudioEngine::chokeMpcTrackPadsLocked(int triggeredSourcePad,
                                          int triggeredPhysicalPad,
                                          int sampleOffset,
                                          bool chokeSamplerVoices,
                                          int targetTrackIndex)
{
    if (triggeredSourcePad < 0 || triggeredSourcePad >= MpcPadSampler::numPads)
        return;

    const int resolvedTrack = (targetTrackIndex >= 0)
        ? juce::jlimit(0, kMaxFastTrackSlots - 1, targetTrackIndex)
        : resolveLegacyActiveMpcTrackIndex();
    auto& targetSampler = getMpcPadSamplerForTrack(resolvedTrack);

    // Cross-choke TrackNote -> WAV only when MpcPadSampler did not just start a voice itself
    // (startVoiceLocked() already chokes prior matching sampler voices BEFORE allocating the new voice).
    if (chokeSamplerVoices)
        targetSampler.chokeMatchingPads(triggeredSourcePad);

    const auto srcCfg = targetSampler.getPadConfig(triggeredSourcePad);
    const int mg = srcCfg.muteGroup;
    const bool isMono = (srcCfg.polyphonyMode == MpcPadPolyphonyMode::Mono);
    bool hasTargets = false;
    for (int t : srcCfg.muteTargets)
    {
        if (t >= 0) { hasTargets = true; break; }
    }

    if (mg <= 0 && !isMono && !hasTargets)
        return;

    auto shouldChokeOtherSource = [&](int otherSourcePad, int otherPhysicalPad) -> bool
    {
        if (otherSourcePad < 0 || otherSourcePad >= MpcPadSampler::numPads)
            return false;
        if (otherPhysicalPad == triggeredPhysicalPad)
            return isMono;
        if (mg > 0 && targetSampler.getPadConfig(otherSourcePad).muteGroup == mg)
            return true;
        if (hasTargets)
        {
            for (int t : srcCfg.muteTargets)
            {
                if (t == otherSourcePad)
                    return true;
            }
        }
        return false;
    };

    for (int j = 0; j < MpcPadSampler::numPads; ++j)
    {
        // 1. Check currently held TrackNote pad
        const int activeTrack = activeMpcPadTrackIndices[(size_t)j];
        const int activeNote = activeMpcPadTrackNotes[(size_t)j];
        const int activeSrc = (activeMpcPadSourceIndices[(size_t)j] >= 0) ? activeMpcPadSourceIndices[(size_t)j] : j;
        if (activeTrack >= 0 && activeTrack < (int)tracks.size() && activeNote >= 0
            && tracks[(size_t)activeTrack] != nullptr
            && shouldChokeOtherSource(activeSrc, j))
        {
            tracks[(size_t)activeTrack]->chokeNote(activeNote, sampleOffset);
            activeMpcPadTrackIndices[(size_t)j] = -1;
            activeMpcPadTrackNotes[(size_t)j] = -1;
            activeMpcPadSourceIndices[(size_t)j] = -1;
            ++activeMpcPadAutoReleaseTokens[(size_t)j];
        }

        // 2. Check last-triggered ringing TrackNote pad (covers tap-then-tap drum chokes after key-up!)
        const int lastTrack = lastMpcPadTrackIndices[(size_t)j];
        const int lastNote = lastMpcPadTrackNotes[(size_t)j];
        const int lastSrc = (lastMpcPadSourceIndices[(size_t)j] >= 0) ? lastMpcPadSourceIndices[(size_t)j] : j;
        if (lastTrack >= 0 && lastTrack < (int)tracks.size() && lastNote >= 0
            && tracks[(size_t)lastTrack] != nullptr
            && shouldChokeOtherSource(lastSrc, j))
        {
            tracks[(size_t)lastTrack]->chokeNote(lastNote, sampleOffset);
            lastMpcPadTrackIndices[(size_t)j] = -1;
            lastMpcPadTrackNotes[(size_t)j] = -1;
            lastMpcPadSourceIndices[(size_t)j] = -1;
            ++activeMpcPadAutoReleaseTokens[(size_t)j];
        }
    }
}

void AudioEngine::triggerMpcPad(int padIndex,
                                float velocity,
                                int fallbackAudioTrackIndex,
                                bool autoReleaseTrackNote)
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    const int targetTrack = (fallbackAudioTrackIndex >= 0)
        ? juce::jlimit(0, kMaxFastTrackSlots - 1, fallbackAudioTrackIndex)
        : resolveLegacyActiveMpcTrackIndex();

    int sourcePad = padIndex;
    int resolvedNote = 36;
    float effectiveVel = 0.9f;
    MpcVoiceOverride voiceOverride;
    bool useSixteenLevelVel = false;
    resolveMpcPadPerformanceParams(padIndex,
                                   velocity,
                                   sourcePad,
                                   resolvedNote,
                                   effectiveVel,
                                   voiceOverride,
                                   useSixteenLevelVel,
                                   targetTrack);

    if (isMpcPadMutedForTrack(targetTrack, sourcePad))
        return;

    mpcController.setPadHitFlash(padIndex, effectiveVel, true);

    auto& targetSampler = getMpcPadSamplerForTrack(targetTrack);
    const bool hasCustomSample = targetSampler.hasCustomSample(sourcePad);

    if (mpcNoteRepeatEngine.isActive())
    {
        mpcNoteRepeatEngine.notePadPressed(padIndex,
                                           sourcePad,
                                           resolvedNote,
                                           juce::jlimit(0.05f, 1.0f, velocity),
                                           hasCustomSample,
                                           targetTrack,
                                           voiceOverride,
                                           useSixteenLevelVel,
                                           effectiveVel);
        const juce::ScopedLock sl(tracksLock);
        activeMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
        activeMpcPadSamplerTracks[(size_t)padIndex] = targetTrack;
        return;
    }

    if (targetSampler.triggerPad(sourcePad, effectiveVel, voiceOverride))
    {
        const juce::ScopedLock sl(tracksLock);
        // startVoiceLocked() already choked prior matching sampler voices BEFORE starting this voice;
        // pass chokeSamplerVoices=false so we only cross-choke Track synth notes and never choke ourselves!
        chokeMpcTrackPadsLocked(sourcePad, padIndex, 0, false, targetTrack);
        activeMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
        activeMpcPadSamplerTracks[(size_t)padIndex] = targetTrack;
        activeMpcPadTrackIndices[(size_t)padIndex] = -1;
        activeMpcPadTrackNotes[(size_t)padIndex] = -1;
        lastMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
        lastMpcPadTrackIndices[(size_t)padIndex] = -1;
        lastMpcPadTrackNotes[(size_t)padIndex] = -1;
        return;
    }

    uint32_t releaseToken = 0;
    {
        const juce::ScopedLock sl(tracksLock);
        chokeMpcTrackPadsLocked(sourcePad, padIndex, 0, true, targetTrack);
        if (targetTrack >= 0 && targetTrack < (int)tracks.size() && tracks[(size_t)targetTrack] != nullptr)
        {
            const int prevTrack = activeMpcPadTrackIndices[(size_t)padIndex];
            const int prevNote = activeMpcPadTrackNotes[(size_t)padIndex];
            if (prevTrack >= 0 && prevTrack < (int)tracks.size() && prevNote >= 0 && tracks[(size_t)prevTrack] != nullptr)
                tracks[(size_t)prevTrack]->noteOff(prevNote);

            tracks[(size_t)targetTrack]->noteOn(resolvedNote, effectiveVel);
            activeMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
            activeMpcPadSamplerTracks[(size_t)padIndex] = targetTrack;
            activeMpcPadTrackIndices[(size_t)padIndex] = targetTrack;
            activeMpcPadTrackNotes[(size_t)padIndex] = resolvedNote;
            lastMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
            lastMpcPadTrackIndices[(size_t)padIndex] = targetTrack;
            lastMpcPadTrackNotes[(size_t)padIndex] = resolvedNote;
            releaseToken = ++activeMpcPadAutoReleaseTokens[(size_t)padIndex];
        }
    }

    if (autoReleaseTrackNote && releaseToken != 0)
    {
        auto alive = aliveToken;
        juce::Timer::callAfterDelay(280, [this, alive, padIndex, targetTrack, resolvedNote, releaseToken]()
        {
            if (!alive || !alive->load() || shuttingDown.load())
                return;
            const juce::ScopedLock sl(tracksLock);
            if (activeMpcPadAutoReleaseTokens[(size_t)padIndex] != releaseToken)
                return;
            if (targetTrack >= 0 && targetTrack < (int)tracks.size() && tracks[(size_t)targetTrack] != nullptr)
                tracks[(size_t)targetTrack]->noteOff(resolvedNote);
            activeMpcPadTrackIndices[(size_t)padIndex] = -1;
            activeMpcPadTrackNotes[(size_t)padIndex] = -1;
            activeMpcPadSourceIndices[(size_t)padIndex] = -1;
            activeMpcPadSamplerTracks[(size_t)padIndex] = -1;
        });
    }
}

void AudioEngine::releaseMpcPad(int padIndex, int fallbackAudioTrackIndex)
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    mpcNoteRepeatEngine.notePadReleased(padIndex);
    mpcController.setPadHitFlash(padIndex, 0.0f, false);

    int releaseSourcePad = mpcSixteenLevelEnabled.load()
        ? juce::jlimit(0, MpcPadSampler::numPads - 1, mpcSixteenLevelPadIndex.load())
        : padIndex;
    int releaseSamplerTrack = (fallbackAudioTrackIndex >= 0)
        ? juce::jlimit(0, kMaxFastTrackSlots - 1, fallbackAudioTrackIndex)
        : resolveLegacyActiveMpcTrackIndex();
    {
        const juce::ScopedLock sl(tracksLock);
        if (activeMpcPadSourceIndices[(size_t)padIndex] >= 0)
            releaseSourcePad = activeMpcPadSourceIndices[(size_t)padIndex];
        if (activeMpcPadSamplerTracks[(size_t)padIndex] >= 0)
            releaseSamplerTrack = activeMpcPadSamplerTracks[(size_t)padIndex];

        const int heldTrack = activeMpcPadTrackIndices[(size_t)padIndex];
        const int heldNote = activeMpcPadTrackNotes[(size_t)padIndex];
        if (heldTrack >= 0 && heldTrack < (int)tracks.size() && heldNote >= 0 && tracks[(size_t)heldTrack] != nullptr)
            tracks[(size_t)heldTrack]->noteOff(heldNote);

        activeMpcPadTrackIndices[(size_t)padIndex] = -1;
        activeMpcPadTrackNotes[(size_t)padIndex] = -1;
        activeMpcPadSourceIndices[(size_t)padIndex] = -1;
        activeMpcPadSamplerTracks[(size_t)padIndex] = -1;
    }

    getMpcPadSamplerForTrack(releaseSamplerTrack).releasePad(releaseSourcePad);
}

void AudioEngine::setMpcPadMuted(int padIndex, bool muted)
{
    setMpcPadMutedForTrack(resolveLegacyActiveMpcTrackIndex(), padIndex, muted);
}

void AudioEngine::setMpcPadMutedForTrack(int trackIndex, int padIndex, bool muted)
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    const int tIdx = juce::jlimit(0, kMaxFastTrackSlots - 1, trackIndex);
    auto& trackSampler = getMpcPadSamplerForTrack(tIdx);
    const uint16_t bit = static_cast<uint16_t>(1u << padIndex);
    if (muted)
        perTrackPadMuteMasks[(size_t)tIdx].fetch_or(bit, std::memory_order_relaxed);
    else
        perTrackPadMuteMasks[(size_t)tIdx].fetch_and(static_cast<uint16_t>(~bit), std::memory_order_relaxed);

    // Clear any legacy per-pad mute flag on unmute so per-track mask stays authoritative
    if (!muted && trackSampler.isPadMuted(padIndex))
        trackSampler.setPadMuted(padIndex, false);

    if (muted)
    {
        mpcNoteRepeatEngine.notePadReleased(padIndex);
        trackSampler.chokePadVoices(padIndex);
        const int padNote = trackSampler.getPadConfig(padIndex).midiNote;
        const juce::ScopedLock sl(tracksLock);
        if (tIdx >= 0 && tIdx < (int)tracks.size() && tracks[(size_t)tIdx] != nullptr)
            tracks[(size_t)tIdx]->chokeNote(padNote);
    }
}

bool AudioEngine::isMpcPadMutedForTrack(int trackIndex, int padIndex) const
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return false;
    const int tIdx = juce::jlimit(0, kMaxFastTrackSlots - 1, trackIndex);
    const uint16_t bit = static_cast<uint16_t>(1u << padIndex);
    if ((perTrackPadMuteMasks[(size_t)tIdx].load(std::memory_order_relaxed) & bit) != 0)
        return true;
    return getMpcPadSamplerForTrack(tIdx).isPadMuted(padIndex);
}

bool AudioEngine::isMpcMidiNoteMutedForTrack(int trackIndex, int midiNote) const
{
    const int tIdx = juce::jlimit(0, kMaxFastTrackSlots - 1, trackIndex);
    const auto& trackSampler = getMpcPadSamplerForTrack(tIdx);
    const uint16_t mask = perTrackPadMuteMasks[(size_t)tIdx].load(std::memory_order_relaxed);
    bool foundMuted = false;
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        const auto cfg = trackSampler.getPadConfig(i);
        if (cfg.midiNote != midiNote)
            continue;
        const bool muted = ((mask & static_cast<uint16_t>(1u << i)) != 0) || cfg.padMuted;
        if (!muted && trackSampler.hasCustomSample(i))
            return false;
        if (muted)
            foundMuted = true;
    }
    return foundMuted;
}

void AudioEngine::setMpcTrackPadMuteMask(int trackIndex, uint16_t mask)
{
    const int tIdx = juce::jlimit(0, 15, trackIndex);
    perTrackPadMuteMasks[(size_t)tIdx].store(mask, std::memory_order_relaxed);
}

uint16_t AudioEngine::getMpcTrackPadMuteMask(int trackIndex) const
{
    const int tIdx = juce::jlimit(0, 15, trackIndex);
    return perTrackPadMuteMasks[(size_t)tIdx].load(std::memory_order_relaxed);
}

void AudioEngine::clearAllMpcTrackPadMutes()
{
    for (auto& m : perTrackPadMuteMasks)
        m.store(0, std::memory_order_relaxed);
}

void AudioEngine::syncMpcHardwareLeds(int selectedPadIndex,
                                      bool stepRecordEnabled,
                                      int midiLearnPadIndex,
                                      bool forceFullRefresh,
                                      bool overdubEnabled,
                                      int lazyChopAssignedCount)
{
    MpcLedSurfaceState state;
    const int activeTrack = resolveLegacyActiveMpcTrackIndex();
    const auto& activeSampler = getMpcPadSamplerForTrack(activeTrack);
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        const auto cfg = activeSampler.getPadConfig(i);
        state.padSourceTypes[(size_t)i] = cfg.sourceType;
        state.padHasCustomSample[(size_t)i] = activeSampler.hasCustomSample(i);
        state.padMuted[(size_t)i] = isMpcPadMutedForTrack(activeTrack, i);
        state.padLazyChopAssigned[(size_t)i] = (i < lazyChopAssignedCount);
    }
    state.selectedPadIndex = juce::jlimit(0, MpcPadSampler::numPads - 1, selectedPadIndex);
    state.midiLearnPadIndex = midiLearnPadIndex;
    state.activeBank = mpcPadBank.load();
    state.isPlaying = isPlaying();
    state.isRecording = stepRecordEnabled;
    state.isOverdubbing = overdubEnabled;
    state.isFullLevel = mpcFullLevelEnabled.load();
    state.isSixteenLevel = mpcSixteenLevelEnabled.load();
    state.sixteenLevelMode = getMpcSixteenLevelMode();
    state.sixteenLevelPadIndex = mpcSixteenLevelPadIndex.load();
    state.isShiftHeld = mpcShiftHeld.load();
    state.isNoteRepeatHeld = mpcNoteRepeatEngine.isHeld();
    state.isNoteRepeatLatched = mpcNoteRepeatEngine.isLatched();
    state.isQuantizeEnabled = mpcNoteRepeatEngine.isQuantizeEnabled();
    state.isPadMuteMode = mpcPadMuteMode.load();
    state.isLazyChopMode = mpcLazyChopMode.load();

    mpcController.updateSurfaceState(state, forceFullRefresh);
}

void AudioEngine::flashMpcHardwarePad(int padIndex, float velocity, bool active)
{
    mpcController.setPadHitFlash(padIndex, velocity, active);
}

void AudioEngine::stopAllLiveNotes()
{
    mpcNoteRepeatEngine.clearAllHeldPads();
    allTracksNotesOff(false);
    clearAllTrackSynthAuditionState();
    allMpcPadSamplersNotesOff();
    {
        const juce::ScopedLock sl(tracksLock);
        activeMpcPadTrackNotes.fill(-1);
        activeMpcPadTrackIndices.fill(-1);
        activeMpcPadSourceIndices.fill(-1);
        activeMpcPadSamplerTracks.fill(-1);
        lastMpcPadTrackNotes.fill(-1);
        lastMpcPadTrackIndices.fill(-1);
        lastMpcPadSourceIndices.fill(-1);
        for (auto& tok : activeMpcPadAutoReleaseTokens)
            ++tok;
    }
    mpcController.clearHeldPadsAndRefresh();
}

juce::Array<juce::MidiDeviceInfo> AudioEngine::getAvailableMidiInputDevices() const
{
    return juce::MidiInput::getAvailableDevices();
}

juce::String AudioEngine::getSelectedMidiInputId() const
{
    const juce::ScopedLock sl(midiInputLock);
    return selectedMidiInputId;
}

void AudioEngine::setSelectedMidiInputId(const juce::String& deviceId)
{
    {
        const juce::ScopedLock sl(midiInputLock);
        selectedMidiInputId = deviceId;
    }
    refreshMidiInputDevices();
}

void AudioEngine::refreshMidiInputDevices()
{
    juce::String targetId;
    {
        const juce::ScopedLock sl(midiInputLock);
        targetId = selectedMidiInputId;
    }

    bool allowMpcLedOutput = (targetId != "none") && targetId.isEmpty();
    const auto devices = juce::MidiInput::getAvailableDevices();
    for (const auto& dev : devices)
    {
        const bool shouldEnable = (targetId != "none")
            && (targetId.isEmpty() || dev.identifier == targetId);

        const bool isMpcPort = AkaiMpcController::isMpcControlPortName(dev.name);
        if (shouldEnable && isMpcPort)
            allowMpcLedOutput = true;

        if (deviceManager == nullptr)
            continue;
        const bool isEnabled = deviceManager->isMidiInputDeviceEnabled(dev.identifier);
        if (shouldEnable && !isEnabled)
        {
            deviceManager->setMidiInputDeviceEnabled(dev.identifier, true);
        }
        else if (!shouldEnable && isEnabled)
        {
           #if JUCE_WINDOWS
            // On Windows, closing an Akai MPC WinMM input port synchronously on the UI thread
            // can intermittently stall inside midiInClose(). Keep MPC ports open while attached
            // and enforce selectedMidiInputId cleanly inside handleIncomingMidiMessage().
            if (!isMpcPort)
                deviceManager->setMidiInputDeviceEnabled(dev.identifier, false);
           #else
            deviceManager->setMidiInputDeviceEnabled(dev.identifier, false);
           #endif
        }
    }

    const bool wasConnected = mpcController.isConnected();
    const juce::String prevName = mpcController.getConnectedDeviceName();
    const bool nowConnected = mpcController.refreshOutputDevice(allowMpcLedOutput);
    const juce::String nowName = mpcController.getConnectedDeviceName();

    if (wasConnected != nowConnected || prevName != nowName)
    {
        notifyListeners([nowConnected, nowName](Listener* l) {
            l->mpcHardwareConnectionChanged(nowConnected, nowName);
        });
    }
}

void AudioEngine::loadInstrument(int trackIndex, const juce::File& sampleFile, const juce::String& instrumentName)
{
    if (auto* track = getTrack(trackIndex))
    {
        track->loadSample(sampleFile, formatManager);
        if (instrumentName.isNotEmpty())
            track->setName(instrumentName);
    }
}

//==============================================================================
// Expansion Instruments
//==============================================================================

int AudioEngine::scanExpansions(const juce::File& expansionsDir)
{
    DBG("AudioEngine: Scanning expansions at " << expansionsDir.getFullPathName());
    return expansionLoader.scanExpansionsDirectory(expansionsDir);
}

namespace
{

bool looksLikeDrumHint(const juce::String& text)
{
    const juce::String lower = text.trim().toLowerCase();
    if (lower.isEmpty())
        return false;

    if (lower.contains("drum") || lower.contains("perc") || lower.contains("kick")
        || lower.contains("snare") || lower.contains("hihat") || lower.contains("hi-hat")
        || lower.contains("hi_hat") || lower.contains("cymbal") || lower.contains("808_kit"))
        return true;

    juce::StringArray tokens;
    tokens.addTokens(lower, " _-:/\\.,()[]{}", "");
    for (const auto& tok : tokens)
    {
        if (tok == "kit" || tok == "kits" || tok == "hat" || tok == "hats"
            || tok == "clap" || tok == "tom" || tok == "toms")
            return true;
    }
    return false;
}

bool looksLikeBassHint(const juce::String& text)
{
    const juce::String lower = text.trim().toLowerCase();
    if (lower.isEmpty())
        return false;

    return lower.contains("bass") || lower.contains("moog")
        || lower.contains("sub_bass") || lower.contains("subbass") || lower == "sub";
}

bool isGenericTrackPlaceholderName(const juce::String& name)
{
    const juce::String trimmed = name.trim().toLowerCase();
    if (trimmed.isEmpty())
        return true;
    if (trimmed.startsWith("track "))
    {
        const juce::String tail = trimmed.substring(6).trim();
        if (tail.isNotEmpty() && tail.containsOnly("0123456789"))
            return true;
    }
    return false;
}

int suggestGmProgramFromRoleHint(const juce::String& roleText)
{
    const juce::String lower = roleText.trim().toLowerCase();
    if (lower.isEmpty())
        return -1;

    if (lower.contains("rhodes") || lower.contains("rhds")
        || lower.contains("wurlitzer") || lower.contains("wurli")
        || lower.contains("epiano") || lower.contains("electric_piano")
        || lower.contains("electric piano") || lower == "ep")
        return 4;
    if (lower.contains("clav"))
        return 7;
    if (lower.contains("organ") || lower.contains("hammond") || lower.contains("b3"))
        return 16;
    if (lower.contains("piano") || lower.contains("pno") || lower.contains("keys") || lower.contains("chords"))
        return 0;
    if (lower.contains("bass") || lower.contains("moog") || lower.contains("sub"))
        return 33;
    if (lower.contains("guitar") || lower.contains("gtr") || lower.contains("pluck"))
        return 25;
    if (lower.contains("string") || lower.contains("violin") || lower.contains("cello") || lower.contains("orch"))
        return 48;
    if (lower.contains("brass") || lower.contains("horn") || lower.contains("trumpet") || lower.contains("sax"))
        return 61;
    if (lower.contains("pad") || lower.contains("atmos") || lower.contains("ambient"))
        return 89;
    if (lower.contains("lead") || lower.contains("synth") || lower.contains("melody"))
        return 80;

    return -1;
}

} // namespace

bool AudioEngine::loadTrackInstrument(int trackIndex,
                                      const juce::String& instrumentId,
                                      const juce::String& roleHint,
                                      const juce::String& genreHint)
{
    auto* track = getTrack(trackIndex);
    if (track == nullptr)
        return false;

    const juce::String trimmedId = instrumentId.trim();

    // Explicit "" or "default_sine" intentionally selects SimpleSynth sine (preserves user choice & G0)
    if (trimmedId.isEmpty() || trimmedId.equalsIgnoreCase("default_sine"))
    {
        track->resetToDefaultSynth();
        return true;
    }

    // Explicit "mpc_pads" selects MpcSampleTrack
    if (trimmedId.equalsIgnoreCase("mpc_pads"))
    {
        track->setMpcSampleTrack(true);
        if (mpcPadPlaybackTrack.load() < 0
            && trackIndex >= 0 && trackIndex < kMaxFastTrackSlots
            && perTrackPadSamplers[static_cast<size_t>(trackIndex)].hasAnyCustomSamples())
        {
            mpcPadPlaybackTrack.store(trackIndex);
        }
        return true;
    }

    const CatalogItem* catItem = instrumentCatalog.findById(trimmedId);
    const juce::String trackName = track->getName().trim();

    // Compute effective role and drum classification for fallback routing
    juce::String effectiveRole = roleHint.trim();
    if (effectiveRole.isEmpty() && catItem != nullptr)
    {
        if (catItem->canonicalRole.isNotEmpty() && !catItem->canonicalRole.equalsIgnoreCase("unknown"))
            effectiveRole = catItem->canonicalRole;
        else if (catItem->family.isNotEmpty() && !catItem->family.equalsIgnoreCase("Unknown"))
            effectiveRole = catItem->family;
        else if (catItem->displayName.isNotEmpty())
            effectiveRole = catItem->displayName;
    }
    if (effectiveRole.isEmpty() && !isGenericTrackPlaceholderName(trackName))
        effectiveRole = trackName;
    if (effectiveRole.isEmpty())
        effectiveRole = trimmedId;

    const bool isDrumTrack = (trackIndex == 9)
        || looksLikeDrumHint(roleHint)
        || looksLikeDrumHint(trimmedId)
        || (catItem != nullptr && (catItem->family.equalsIgnoreCase("Drums")
                                   || looksLikeDrumHint(catItem->canonicalRole)
                                   || looksLikeDrumHint(catItem->displayName)))
        || (!isGenericTrackPlaceholderName(trackName) && looksLikeDrumHint(trackName));

    // -------------------------------------------------------------------------
    // Tier 1: Requested Target (Transactional - succeeds only on playable load)
    // -------------------------------------------------------------------------
    if (trimmedId.equalsIgnoreCase("midi:drums"))
    {
        if (restoreTrackGmInstrument(trackIndex, 0, 128))
            return true;
    }
    else if (trimmedId.startsWithIgnoreCase("gm_program:"))
    {
        const juce::String progStr = trimmedId.substring(11).trim();
        bool loadedGm = false;
        if (progStr.equalsIgnoreCase("drums"))
            loadedGm = restoreTrackGmInstrument(trackIndex, 0, 128);
        else if (progStr.isNotEmpty() && progStr.containsOnly("0123456789"))
            loadedGm = restoreTrackGmInstrument(trackIndex, juce::jlimit(0, 127, progStr.getIntValue()), -1);
        else
            loadedGm = restoreTrackGmInstrument(trackIndex);

        if (loadedGm)
            return true;
    }
    else if (trimmedId.startsWithIgnoreCase("midi:"))
    {
        if (restoreTrackGmInstrument(trackIndex))
            return true;
    }
    else if (HybridInstrumentPatch::isHybridInstrumentId(trimmedId))
    {
        if (auto resolved = HybridInstrumentPatch::resolveById(trimmedId))
        {
            if (loadTrackHybridInstrument(trackIndex, *resolved))
                return true;
        }
    }
    else if (ApolloAnalogSynth::isApolloStudioSynthId(trimmedId))
    {
        if (track->loadApolloAnalogPreset(trimmedId))
            return true;
    }
    else if (PluginHostManager::isVst3Id(trimmedId))
    {
        const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
        const int bs = currentBufferSize > 0 ? currentBufferSize : 512;
        juce::String err;
        auto plugin = pluginHostManager.createHostedInstrument(trimmedId, sr, bs, err);
        if (plugin != nullptr && track->loadHostedInstrument(std::move(plugin), trimmedId))
            return true;
        DBG("AudioEngine::loadTrackInstrument - Tier 1 VST3 failed for " << trimmedId << ": " << err);
    }
    else
    {
        // Direct sf2:, sfz:, sample:, or xpm: file paths (fall through to catalog if ID is a catalog key)
        if (trimmedId.startsWithIgnoreCase("sf2:"))
        {
            const juce::String rawPath = trimmedId.substring(4).trim();
            const juce::File sf2File(rawPath);
            if (rawPath.isNotEmpty() && sf2File.existsAsFile() && track->loadSF2(sf2File, 0, trimmedId))
                return true;
        }
        else if (trimmedId.startsWithIgnoreCase("sfz:"))
        {
            const juce::String rawPath = trimmedId.substring(4).trim();
            const juce::File sfzFile(rawPath);
            if (rawPath.isNotEmpty() && sfzFile.existsAsFile() && track->loadSFZ(sfzFile, trimmedId))
                return true;
        }
        else if (trimmedId.startsWithIgnoreCase("sample:"))
        {
            const juce::String rawPath = trimmedId.substring(7).trim();
            const juce::File sampleFile(rawPath);
            if (rawPath.isNotEmpty() && sampleFile.existsAsFile()
                && track->loadSampleFile(sampleFile, formatManager, trimmedId))
                return true;
        }
        else if (trimmedId.startsWithIgnoreCase("xpm:"))
        {
            const juce::String rawPath = trimmedId.substring(4).trim();
            const juce::File xpmFile(rawPath);
            if (rawPath.isNotEmpty() && xpmFile.existsAsFile())
            {
                InstrumentDefinition def;
                if (expansionLoader.loadXpmFileDirectly(xpmFile, def)
                    && track->loadInstrument(def, formatManager, trimmedId))
                    return true;
            }
        }

        // Catalog item lookup
        if (catItem != nullptr)
        {
            if (catItem->sourceType == "apollo_inst")
            {
                std::optional<HybridInstrumentPatch> patch;
                if (catItem->path.trim().isNotEmpty())
                    patch = HybridInstrumentPatch::loadFromFile(juce::File(catItem->path));
                if (!patch.has_value())
                    patch = HybridInstrumentPatch::resolveById(catItem->id);
                if (patch.has_value() && loadTrackHybridInstrument(trackIndex, *patch))
                    return true;
            }
            else if (catItem->sourceType == "apollo_analog" || catItem->sourceType == "apollo_studio")
            {
                if (track->loadApolloAnalogPreset(catItem->id))
                    return true;
            }
            else if (catItem->sourceType == "vst3")
            {
                const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
                const int bs = currentBufferSize > 0 ? currentBufferSize : 512;
                juce::String err;
                auto plugin = pluginHostManager.createHostedInstrument(catItem->id, sr, bs, err);
                if (plugin != nullptr && track->loadHostedInstrument(std::move(plugin), catItem->id))
                    return true;
                DBG("AudioEngine::loadTrackInstrument - Tier 1 catalog VST3 failed for " << catItem->id << ": " << err);
            }
            else
            {
                const juce::File assetFile(catItem->path);
                if (catItem->sourceType == "sfz")
                {
                    if (assetFile.existsAsFile() && track->loadSFZ(assetFile, trimmedId))
                        return true;
                }
                else if (catItem->sourceType == "sf2")
                {
                    if (assetFile.existsAsFile() && track->loadSF2(assetFile, 0, trimmedId))
                        return true;
                }
                else if (catItem->sourceType == "xpm")
                {
                    if (assetFile.existsAsFile())
                    {
                        InstrumentDefinition def;
                        if (expansionLoader.loadXpmFileDirectly(assetFile, def)
                            && track->loadInstrument(def, formatManager, trimmedId))
                            return true;
                    }
                }
                else if (catItem->sourceType == "audio" || catItem->sourceType == "sample")
                {
                    if (assetFile.existsAsFile() && track->loadSampleFile(assetFile, formatManager, trimmedId))
                        return true;
                }
            }
        }
        else
        {
            // Legacy expansion lookup by expansion instrument ID
            if (track->loadInstrumentById(trimmedId, expansionLoader, formatManager))
                return true;
        }
    }

    // -------------------------------------------------------------------------
    // Tier 2: Apollo Built-In Studio/Analog Synth Role Match (0 ms, 0 disk deps)
    // -------------------------------------------------------------------------
    {
        juce::String suggestedPreset = ApolloAnalogSynth::suggestStudioPresetForRole(effectiveRole, genreHint);
        if (suggestedPreset.isEmpty() && roleHint.trim().isNotEmpty())
            suggestedPreset = ApolloAnalogSynth::suggestStudioPresetForRole(roleHint, genreHint);
        if (suggestedPreset.isEmpty() && catItem != nullptr)
            suggestedPreset = ApolloAnalogSynth::suggestStudioPresetForRole(catItem->displayName + " " + catItem->family, genreHint);
        if (suggestedPreset.isEmpty() && !isGenericTrackPlaceholderName(trackName))
            suggestedPreset = ApolloAnalogSynth::suggestStudioPresetForRole(trackName, genreHint);
        if (suggestedPreset.isEmpty() && isDrumTrack)
            suggestedPreset = ApolloAnalogSynth::suggestStudioPresetForRole("Drums", genreHint);

        if (suggestedPreset.isNotEmpty() && track->loadApolloAnalogPreset(suggestedPreset))
        {
            DBG("AudioEngine::loadTrackInstrument - Tier 2 Apollo Studio fallback for track "
                << trackIndex << " (" << trimmedId << " -> " << suggestedPreset << ")");
            return true;
        }
    }

    // -------------------------------------------------------------------------
    // Tier 3: Shared GM SF2 (Synchronous Awaited Preload)
    // -------------------------------------------------------------------------
    if (ensureDefaultGmSoundFontLoaded())
    {
        int gmProg = 0;
        const int gmBank = isDrumTrack ? 128 : 0;
        if (!isDrumTrack)
        {
            const int midiProg = midiPlayer.getInitialChannelProgram(trackIndex);
            if (midiProg >= 0)
            {
                gmProg = juce::jlimit(0, 127, midiProg);
            }
            else
            {
                int hintedProg = suggestGmProgramFromRoleHint(effectiveRole);
                if (hintedProg < 0 && roleHint.trim().isNotEmpty())
                    hintedProg = suggestGmProgramFromRoleHint(roleHint);
                if (hintedProg < 0 && !isGenericTrackPlaceholderName(trackName))
                    hintedProg = suggestGmProgramFromRoleHint(trackName);
                if (hintedProg < 0)
                    hintedProg = suggestGmProgramFromRoleHint(trimmedId);
                gmProg = (hintedProg >= 0) ? hintedProg : 0;
            }
        }

        if (restoreTrackGmInstrument(trackIndex, gmProg, gmBank))
        {
            DBG("AudioEngine::loadTrackInstrument - Tier 3 GM SF2 fallback for track "
                << trackIndex << " (" << trimmedId << " -> bank=" << gmBank << " prog=" << gmProg << ")");
            return true;
        }
    }

    // -------------------------------------------------------------------------
    // Tier 4: Emergency SF2-less Safety Net (NEVER silently drops to bare sine)
    // -------------------------------------------------------------------------
    const bool useBassSafetyNet = !isDrumTrack
        && (looksLikeBassHint(effectiveRole) || looksLikeBassHint(roleHint) || looksLikeBassHint(trimmedId));
    const juce::String emergencyPreset = isDrumTrack
        ? juce::String("studio:gm_808_drum_kit")
        : (useBassSafetyNet
            ? juce::String("analog:moog_sub_bass")
            : juce::String("analog:lofi_warm_keys"));

    if (track->loadApolloAnalogPreset(emergencyPreset))
    {
        DBG("AudioEngine::loadTrackInstrument - Tier 4 emergency fallback for track "
            << trackIndex << " (" << trimmedId << " -> " << emergencyPreset << ")");
        return true;
    }

    return false;
}

juce::String AudioEngine::getTrackInstrumentId(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return {};
    return tracks[(size_t)trackIndex]->getInstrumentId();
}

bool AudioEngine::isTrackUsingApolloAnalog(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isUsingApolloAnalog();
}

bool AudioEngine::isTrackUsingHybridInstrument(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isUsingHybridInstrument();
}

bool AudioEngine::loadTrackHybridInstrument(int trackIndex, const HybridInstrumentPatch& patch)
{
    bool needsSf2 = false;
    for (const auto& l : patch.layers)
    {
        if (l.enabled && l.sourceKind == HybridSourceKind::Sf2Gm)
        {
            needsSf2 = true;
            break;
        }
    }

    if (needsSf2 && !hasDefaultGmSoundFontLoaded())
        ensureDefaultGmSoundFontLoaded();

    const juce::ScopedLock sl(tracksLock);
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;

    const juce::ScopedLock sf2Lock(defaultGmSf2Lock);
    const SF2Instrument* master = (defaultGmSf2 && defaultGmSf2->isLoaded()) ? defaultGmSf2.get() : nullptr;
    return tracks[(size_t)trackIndex]->loadHybridInstrument(patch, master);
}

bool AudioEngine::updateTrackHybridInstrument(int trackIndex, const HybridInstrumentPatch& patch)
{
    bool needsSf2 = false;
    for (const auto& l : patch.layers)
    {
        if (l.enabled && l.sourceKind == HybridSourceKind::Sf2Gm)
        {
            needsSf2 = true;
            break;
        }
    }

    if (needsSf2 && !hasDefaultGmSoundFontLoaded())
        ensureDefaultGmSoundFontLoaded();

    const juce::ScopedLock sl(tracksLock);
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;

    const juce::ScopedLock sf2Lock(defaultGmSf2Lock);
    const SF2Instrument* master = (defaultGmSf2 && defaultGmSf2->isLoaded()) ? defaultGmSf2.get() : nullptr;
    return tracks[(size_t)trackIndex]->updateHybridInstrument(patch, master);
}

std::optional<HybridInstrumentPatch> AudioEngine::getTrackHybridInstrumentPatch(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return std::nullopt;
    return tracks[(size_t)trackIndex]->getHybridInstrumentPatch();
}

bool AudioEngine::isTrackUsingSF2(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isUsingSF2();
}

bool AudioEngine::isTrackUsingSFZ(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isUsingSFZ();
}

bool AudioEngine::isTrackUsingExpansionSampler(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isUsingExpansionSampler();
}

bool AudioEngine::isTrackUsingDefaultSynth(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isUsingDefaultSynth();
}

bool AudioEngine::loadTrackHostedInstrument(int trackIndex,
                                            std::unique_ptr<IHostedInstrument> customPlugin,
                                            const juce::String& pluginId,
                                            const juce::String& base64State)
{
    if (auto* track = getTrack(trackIndex))
        return track->loadHostedInstrument(std::move(customPlugin), pluginId, base64State);
    return false;
}

IHostedInstrument* AudioEngine::getTrackHostedInstrument(int trackIndex) const
{
    const juce::ScopedLock sl(tracksLock);
    if (trackIndex >= 0 && trackIndex < (int)tracks.size() && tracks[(size_t)trackIndex])
        return tracks[(size_t)trackIndex]->getHostedInstrument();
    return nullptr;
}

juce::String AudioEngine::saveTrackPluginStateBase64(int trackIndex) const
{
    const juce::ScopedLock sl(tracksLock);
    if (trackIndex >= 0 && trackIndex < (int)tracks.size() && tracks[(size_t)trackIndex])
        return tracks[(size_t)trackIndex]->saveHostedPluginStateBase64();
    return {};
}

bool AudioEngine::loadTrackPluginStateBase64(int trackIndex, const juce::String& base64State)
{
    if (auto* track = getTrack(trackIndex))
        return track->loadHostedPluginStateBase64(base64State);
    return false;
}

void AudioEngine::unloadTrackHostedInstrument(int trackIndex)
{
    if (auto* track = getTrack(trackIndex))
        track->unloadHostedInstrument();
}

juce::File AudioEngine::findDefaultGmSoundFontFile()
{
    auto envPath = juce::SystemStats::getEnvironmentVariable("APOLLO_SOUNDFONT_PATH", "").trim();
    if (envPath.isNotEmpty())
    {
        juce::File envFile(envPath);
        if (envFile.existsAsFile())
            return envFile;
    }

    auto searchFromRoot = [](juce::File dir, int maxDepth) -> juce::File
    {
        for (int i = 0; i < maxDepth && dir.exists(); ++i)
        {
            auto candidate = dir.getChildFile("assets").getChildFile("soundfonts").getChildFile("FluidR3_GM.sf2");
            if (candidate.existsAsFile())
                return candidate;
            auto parent = dir.getParentDirectory();
            if (parent == dir)
                break;
            dir = parent;
        }
        return {};
    };

    if (auto found = searchFromRoot(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory(), 7);
        found.existsAsFile())
        return found;

    return searchFromRoot(juce::File::getCurrentWorkingDirectory(), 5);
}

void AudioEngine::preloadDefaultGmSoundFontAsync()
{
    if (shuttingDown.load() || defaultGmSf2Ready.load())
        return;

    if (defaultGmSf2SearchAttempted.exchange(true))
        return;

    auto sf2File = findDefaultGmSoundFontFile();
    if (!sf2File.existsAsFile())
    {
        DBG("AudioEngine: Default GM SoundFont (FluidR3_GM.sf2) not found; Live Mix will use Default Synth.");
        return;
    }

    const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
    const int bs = currentBufferSize > 0 ? currentBufferSize : 512;

    const juce::ScopedLock threadSl(defaultGmThreadLock);
    if (shuttingDown.load())
        return;

    const auto token = aliveToken;
    {
        const juce::ScopedLock sfSl(defaultGmSf2Lock);
        defaultGmSf2Loading.store(true);
    }
    defaultGmPreloadThread = std::thread([this, token, sf2File, sr, bs]()
    {
        auto master = std::make_unique<SF2Instrument>();
        master->prepareToPlay(sr, bs);

        const bool ok = !shuttingDown.load() && master->load(sf2File);
        bool loadedOk = false;
        bool shouldApplyPendingAsync = false;
        {
            const juce::ScopedLock sfSl(defaultGmSf2Lock);
            if (ok && !shuttingDown.load())
            {
                defaultGmSf2 = std::move(master);
                defaultGmSf2Ready.store(true);
                loadedOk = true;
            }
            defaultGmSf2Loading.store(false);
            shouldApplyPendingAsync = loadedOk && !shuttingDown.load() && pendingGmPresetApplication.load();
        }

        if (loadedOk)
        {
            DBG("AudioEngine: Preloaded shared default GM SoundFont on background thread: "
                << sf2File.getFullPathName());
        }
        else if (!shuttingDown.load())
        {
            DBG("AudioEngine: Failed to load default GM SoundFont: " << sf2File.getFullPathName());
        }

        if (shouldApplyPendingAsync)
        {
            if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            {
                juce::MessageManager::callAsync([this, token]()
                {
                    if (token && token->load() && !shuttingDown.load() && pendingGmPresetApplication.exchange(false))
                        applyDefaultGmPresetsForLoadedMidi(false, true);
                });
            }
        }
    });
}

void AudioEngine::waitForDefaultGmPreloadIfNeeded()
{
    const juce::ScopedLock threadSl(defaultGmThreadLock);
    if (defaultGmPreloadThread.joinable()
        && defaultGmPreloadThread.get_id() != std::this_thread::get_id())
    {
        defaultGmPreloadThread.join();
    }
}

bool AudioEngine::ensureDefaultGmSoundFontLoaded()
{
    if (defaultGmSf2Ready.load())
        return true;

    preloadDefaultGmSoundFontAsync();
    waitForDefaultGmPreloadIfNeeded();
    return defaultGmSf2Ready.load();
}

bool AudioEngine::hasDefaultGmSoundFontLoaded() const
{
    return defaultGmSf2Ready.load();
}

bool AudioEngine::isDefaultGmSoundFontAvailableOrLoading() const
{
    return defaultGmSf2Ready.load() || defaultGmSf2Loading.load();
}

void AudioEngine::applyDefaultGmPresetsForLoadedMidi(bool waitForLoad, bool onlyDefaultSynthTracks)
{
    preloadDefaultGmSoundFontAsync();
    if (waitForLoad)
        waitForDefaultGmPreloadIfNeeded();

    const juce::ScopedLock sl(tracksLock);
    const juce::ScopedLock sfSl(defaultGmSf2Lock);

    const bool hasGm = (defaultGmSf2 != nullptr && defaultGmSf2->isLoaded());
    if (!hasGm && defaultGmSf2Loading.load())
    {
        pendingGmPresetApplication.store(true);
        if (onlyDefaultSynthTracks)
            return;

        for (auto& trackPtr : tracks)
        {
            if (trackPtr)
                trackPtr->resetToDefaultSynth();
        }
        return;
    }

    pendingGmPresetApplication.store(false);

    for (int ch = 0; ch < (int)tracks.size(); ++ch)
    {
        auto* track = tracks[(size_t)ch].get();
        if (!track)
            continue;

        if (onlyDefaultSynthTracks && !track->isUsingDefaultSynth())
            continue;

        if (hasGm)
        {
            const int prog = midiPlayer.getInitialChannelProgram(ch);
            const int bank = midiPlayer.getInitialChannelBank(ch);
            track->loadSharedSF2(*defaultGmSf2, bank, prog >= 0 ? prog : 0);
        }
        else if (!onlyDefaultSynthTracks)
        {
            track->resetToDefaultSynth();
        }
    }
}

bool AudioEngine::restoreTrackGmInstrument(int trackIndex, int explicitProgram, int explicitBank)
{
    if (getTrack(trackIndex) == nullptr)
        return false;

    if (!ensureDefaultGmSoundFontLoaded())
        return false;

    const juce::ScopedLock sl(tracksLock);
    const juce::ScopedLock sfSl(defaultGmSf2Lock);
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || !tracks[(size_t)trackIndex])
        return false;

    int targetProgram = explicitProgram;
    if (targetProgram < 0)
        targetProgram = midiPlayer.getInitialChannelProgram(trackIndex);
    if (targetProgram < 0)
        targetProgram = 0;
    targetProgram = juce::jlimit(0, 127, targetProgram);

    int targetBank = explicitBank;
    if (targetBank < 0)
        targetBank = (trackIndex == 9) ? 128 : juce::jmax(0, midiPlayer.getInitialChannelBank(trackIndex));
    else if (trackIndex == 9 && targetBank == 0)
        targetBank = 128;

    return tracks[(size_t)trackIndex]->loadSharedSF2(*defaultGmSf2, targetBank, targetProgram);
}

void AudioEngine::setTrackDefaultSynthWaveform(int trackIndex, DefaultSynthWaveform waveform)
{
    if (auto* track = getTrack(trackIndex))
        track->setDefaultSynthWaveform(waveform);
}

AudioEngine::DefaultSynthWaveform AudioEngine::getTrackDefaultSynthWaveform(int trackIndex) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getDefaultSynthWaveform();
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return DefaultSynthWaveform::Sine;
    return tracks[static_cast<size_t>(trackIndex)]->getDefaultSynthWaveform();
}

void AudioEngine::setTrackDefaultSynthParam(int trackIndex, DefaultSynthParam param, float value)
{
    if (auto* track = getTrack(trackIndex))
        track->setDefaultSynthParam(param, value);
}

float AudioEngine::getTrackDefaultSynthParam(int trackIndex, DefaultSynthParam param) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getDefaultSynthParam(param);
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return 0.0f;
    return tracks[static_cast<size_t>(trackIndex)]->getDefaultSynthParam(param);
}

bool AudioEngine::setTrackSynthMacro(int trackIndex, int macroIndex, float value01)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->setSynthMacro(macroIndex, value01);
    }
    if (auto* track = getTrack(trackIndex))
        return track->setSynthMacro(macroIndex, value01);
    return false;
}

bool AudioEngine::setTrackSynthMacro(int trackIndex, const juce::String& name, float value01)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->setSynthMacro(name, value01);
    }
    if (auto* track = getTrack(trackIndex))
        return track->setSynthMacro(name, value01);
    return false;
}

float AudioEngine::getTrackSynthMacro(int trackIndex, int macroIndex) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getSynthMacro(macroIndex);
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return 0.5f;
    return tracks[static_cast<size_t>(trackIndex)]->getSynthMacro(macroIndex);
}

float AudioEngine::getTrackSynthMacro(int trackIndex, const juce::String& name) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getSynthMacro(name);
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return 0.5f;
    return tracks[static_cast<size_t>(trackIndex)]->getSynthMacro(name);
}

SynthMacroParams AudioEngine::getTrackSynthMacros(int trackIndex) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getSynthMacros();
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return {};
    return tracks[static_cast<size_t>(trackIndex)]->getSynthMacros();
}

void AudioEngine::setTrackSynthMacros(int trackIndex, const SynthMacroParams& params)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
        {
            track->setSynthMacros(params);
            return;
        }
    }
    if (auto* track = getTrack(trackIndex))
        track->setSynthMacros(params);
}

void AudioEngine::resetTrackSynthMacrosToPreset(int trackIndex)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
        {
            track->resetSynthMacrosToPreset();
            return;
        }
    }
    if (auto* track = getTrack(trackIndex))
        track->resetSynthMacrosToPreset();
}

void AudioEngine::setTrackSynthDeepParam(int trackIndex, SynthDeepParamId id, float value)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
        {
            track->setSynthDeepParam(id, value);
            return;
        }
    }
    if (auto* track = getTrack(trackIndex))
        track->setSynthDeepParam(id, value);
}

float AudioEngine::getTrackSynthDeepParam(int trackIndex, SynthDeepParamId id) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getSynthDeepParam(id);
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return 0.0f;
    return tracks[static_cast<size_t>(trackIndex)]->getSynthDeepParam(id);
}

void AudioEngine::clearTrackSynthDeepParams(int trackIndex)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
        {
            track->clearSynthDeepParams();
            return;
        }
    }
    if (auto* track = getTrack(trackIndex))
        track->clearSynthDeepParams();
}

void AudioEngine::setTrackDrumCategoryOverride(int trackIndex, DrumSynthCategory cat, const DrumCategoryOverride& ov)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
        {
            track->setDrumCategoryOverride(cat, ov);
            return;
        }
    }
    if (auto* track = getTrack(trackIndex))
        track->setDrumCategoryOverride(cat, ov);
}

DrumCategoryOverride AudioEngine::getTrackDrumCategoryOverride(int trackIndex, DrumSynthCategory cat) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->getDrumCategoryOverride(cat);
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return {};
    return tracks[static_cast<size_t>(trackIndex)]->getDrumCategoryOverride(cat);
}

juce::String AudioEngine::exportTrackSynthDeepParamsJson(int trackIndex) const
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
            return track->exportSynthDeepParamsJson();
    }
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size()) || tracks[static_cast<size_t>(trackIndex)] == nullptr)
        return {};
    return tracks[static_cast<size_t>(trackIndex)]->exportSynthDeepParamsJson();
}

void AudioEngine::applyTrackSynthDeepParamsJson(int trackIndex, const juce::String& jsonStr)
{
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_acquire))
        {
            track->applySynthDeepParamsJson(jsonStr);
            return;
        }
    }
    if (auto* track = getTrack(trackIndex))
        track->applySynthDeepParamsJson(jsonStr);
}

bool AudioEngine::copyTrackSynthScopeSamples(int trackIndex, float* dest, int numSamples) const
{
    if (dest == nullptr || numSamples <= 0)
        return false;

    AtomicCounterScopeGuard readerGuard(activeFastTrackReaders);
    if (trackIndex >= 0 && trackIndex < kMaxFastTrackSlots)
    {
        if (auto* track = fastTrackSlots[static_cast<size_t>(trackIndex)].load(std::memory_order_seq_cst))
            return track->copySynthScopeSamples(dest, numSamples);
    }

    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= static_cast<int>(tracks.size())
        || tracks[static_cast<size_t>(trackIndex)] == nullptr)
    {
        std::fill_n(dest, numSamples, 0.0f);
        return false;
    }
    return tracks[static_cast<size_t>(trackIndex)]->copySynthScopeSamples(dest, numSamples);
}

void AudioEngine::setTrackMpcSampleOnly(int trackIndex, bool enabled)
{
    if (trackIndex < 0)
        return;

    while (enabled && getNumTracks() <= trackIndex)
        addTrack("Track " + juce::String(getNumTracks() + 1));

    if (auto* track = getTrack(trackIndex))
        track->setMpcSampleTrack(enabled);
}

bool AudioEngine::isTrackMpcSampleOnly(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size())
        return false;
    return tracks[(size_t)trackIndex] != nullptr && tracks[(size_t)trackIndex]->isMpcSampleTrack();
}

float AudioEngine::getTrackVolume(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return 0.0f;
    return tracks[(size_t)trackIndex]->getVolume();
}

float AudioEngine::getTrackPan(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return 0.0f;
    return tracks[(size_t)trackIndex]->getPan();
}

bool AudioEngine::isTrackSolo(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isSoloed();
}

bool AudioEngine::isTrackMute(int trackIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return false;
    return tracks[(size_t)trackIndex]->isMuted();
}

void AudioEngine::setTrackAuxSend(int trackIndex, int busIndex, float level)
{
    const juce::ScopedLock sl(tracksLock);
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return;
    tracks[(size_t)trackIndex]->setAuxSendLevel(busIndex, level);
}

float AudioEngine::getTrackAuxSend(int trackIndex, int busIndex) const
{
    const juce::ScopedLock sl(const_cast<juce::CriticalSection&>(tracksLock));
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || tracks[(size_t)trackIndex] == nullptr)
        return 0.0f;
    return tracks[(size_t)trackIndex]->getAuxSendLevel(busIndex);
}

void AudioEngine::setAuxReturnLevel(int busIndex, float linearGain)
{
    const float clamped = juce::jlimit(0.0f, kMaxLinearGain, linearGain);
    if (busIndex == 0)
        auxReturnALevel.store(clamped, std::memory_order_relaxed);
    else if (busIndex == 1)
        auxReturnBLevel.store(clamped, std::memory_order_relaxed);
}

float AudioEngine::getAuxReturnLevel(int busIndex) const noexcept
{
    if (busIndex == 0)
        return auxReturnALevel.load(std::memory_order_relaxed);
    if (busIndex == 1)
        return auxReturnBLevel.load(std::memory_order_relaxed);
    return 0.0f;
}

void AudioEngine::setAuxReturnMuted(int busIndex, bool muted)
{
    if (busIndex == 0)
        auxReturnAMuted.store(muted, std::memory_order_relaxed);
    else if (busIndex == 1)
        auxReturnBMuted.store(muted, std::memory_order_relaxed);
}

bool AudioEngine::isAuxReturnMuted(int busIndex) const noexcept
{
    if (busIndex == 0)
        return auxReturnAMuted.load(std::memory_order_relaxed);
    if (busIndex == 1)
        return auxReturnBMuted.load(std::memory_order_relaxed);
    return false;
}

void AudioEngine::setAuxReverbSize(float size)
{
    const float clamped = juce::jlimit(0.0f, 1.0f, size);
    auxReverbSize.store(clamped, std::memory_order_relaxed);
    auxReverbProcessor.setRoomSize(clamped);
}

void AudioEngine::setAuxReverbDamping(float damping)
{
    const float clamped = juce::jlimit(0.0f, 1.0f, damping);
    auxReverbDamping.store(clamped, std::memory_order_relaxed);
    auxReverbProcessor.setDamping(clamped);
}

void AudioEngine::setAuxDelayTimeMs(float ms)
{
    const float clamped = juce::jlimit(1.0f, 2000.0f, ms);
    auxDelayTimeMs.store(clamped, std::memory_order_relaxed);
    auxDelayProcessor.setDelayTime(clamped);
}

void AudioEngine::setAuxDelayFeedback(float fb)
{
    const float clamped = juce::jlimit(0.0f, 0.95f, fb);
    auxDelayFeedback.store(clamped, std::memory_order_relaxed);
    auxDelayProcessor.setFeedback(clamped);
}

const InstrumentDefinition* AudioEngine::getInstrumentDefinition(const juce::String& instrumentId) const
{
    return expansionLoader.getInstrument(instrumentId);
}

std::map<juce::String, std::vector<const InstrumentDefinition*>> AudioEngine::getInstrumentsByCategory() const
{
    return expansionLoader.getInstrumentsByCategory();
}

juce::StringArray AudioEngine::getInstrumentCategories() const
{
    return expansionLoader.getCategories();
}

} // namespace mmg
