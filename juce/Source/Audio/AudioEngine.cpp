/*
  ==============================================================================
    AudioEngine.cpp
    
    Implementation of the central audio engine.
    
    Task 0.3: JUCE Audio Architecture Prototype
    Task 0.4: MIDI Playback Integration
  ==============================================================================
*/

#include "AudioEngine.h"

#include <chrono>
#include <cmath>
#include <future>

namespace mmg
{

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
}

void AudioEngine::Track::setDefaultSynthWaveform(DefaultSynthWaveform waveform)
{
    defaultSynth.waveform.store((int)waveform);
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

AudioEngine::Track::~Track() {}

void AudioEngine::Track::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    if (sampleRate > 0.0)
        currentSampleRate = sampleRate;
    if (samplesPerBlock > 0)
        currentBufferSize = samplesPerBlock;

    simpleSynth.setCurrentPlaybackSampleRate(currentSampleRate);
    sampler.prepareToPlay(currentSampleRate, currentBufferSize);
    
    if (sf2Instrument)
        sf2Instrument->prepareToPlay(currentSampleRate, currentBufferSize);
    if (sfzInstrument)
        sfzInstrument->setSampleRate(currentSampleRate);
}

void AudioEngine::Track::allNotesOff(bool allowTailOff)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, allowTailOff);
    sampler.allNotesOff(0, allowTailOff);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
}

void AudioEngine::Track::discardPendingMidiAndSilence()
{
    rmsLevel.store(0.0f);
    peakLevel.store(0.0f);

    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    if (!wasSilencedByMix)
    {
        simpleSynth.allNotesOff(0, false);
        sampler.allNotesOff(0, false);
        if (sf2Instrument)
            sf2Instrument->allNotesOff();
        if (sfzInstrument)
            sfzInstrument->allNotesOff();
        wasSilencedByMix = true;
    }
}

void AudioEngine::Track::releaseResources() 
{
    allNotesOff(false);
    sampler.releaseResources();
}

void AudioEngine::Track::renderNextBlock(juce::AudioBuffer<float>& outputBuffer, int startSample, int numSamples)
{
    if (muted.load())
    {
        discardPendingMidiAndSilence();
        return;
    }

    wasSilencedByMix = false;
        
    // Render synth to a temp buffer
    juce::AudioBuffer<float> tempBuffer(outputBuffer.getNumChannels(), numSamples);
    tempBuffer.clear();
    
    {
        const juce::ScopedLock sl(trackLock);
        
        switch (activeInstrumentType)
        {
            case InstrumentType::SF2:
                if (sf2Instrument && sf2Instrument->isLoaded())
                {
                    if (midiBuffer.isEmpty())
                    {
                        sf2Instrument->renderNextBlock(tempBuffer, 0, numSamples);
                    }
                    else
                    {
                        int cursor = 0;
                        for (const auto metadata : midiBuffer)
                        {
                            const int evPos = juce::jlimit(cursor, numSamples, metadata.samplePosition);
                            if (evPos > cursor)
                            {
                                sf2Instrument->renderNextBlock(tempBuffer, cursor, evPos - cursor);
                                cursor = evPos;
                            }
                            const auto msg = metadata.getMessage();
                            if (msg.isNoteOn() && msg.getVelocity() > 0)
                                sf2Instrument->noteOn(msg.getNoteNumber(), msg.getFloatVelocity());
                            else if (msg.isNoteOff() && msg.getChannel() == 2)
                                sf2Instrument->chokeNote(msg.getNoteNumber());
                            else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
                                sf2Instrument->noteOff(msg.getNoteNumber());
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
                if (sampler.isLoaded())
                {
                    sampler.renderNextBlock(tempBuffer, midiBuffer, 0, numSamples);
                }
                break;
                
            case InstrumentType::MpcSampleTrack:
                // Audio is rendered exclusively by MpcPadSampler — never emit Default Sine!
                break;

            case InstrumentType::SimpleSynth:
            case InstrumentType::None:
            default:
                simpleSynth.renderNextBlock(tempBuffer, midiBuffer, 0, numSamples);
                if (usingSingleSample)
                    tempBuffer.applyGain(0.45f);
                break;
        }
        midiBuffer.clear();
    }
    
    // Apply volume + equal-power stereo pan (0 dB center)
    const float vol = volume.load();
    const float p = juce::jlimit(-1.0f, 1.0f, pan.load());
    if (tempBuffer.getNumChannels() >= 2 && std::abs(p) > 0.001f)
    {
        const float angle = (p + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);
        const float leftGain  = vol * std::cos(angle) * 1.41421356f;
        const float rightGain = vol * std::sin(angle) * 1.41421356f;
        tempBuffer.applyGain(0, 0, numSamples, leftGain);
        tempBuffer.applyGain(1, 0, numSamples, rightGain);
    }
    else
    {
        tempBuffer.applyGain(vol);
    }
    
    // Compute RMS and peak for metering (average across channels)
    {
        float rms = 0.0f;
        float peak = 0.0f;
        int numChannels = tempBuffer.getNumChannels();
        
        for (int ch = 0; ch < numChannels; ++ch)
        {
            rms += tempBuffer.getRMSLevel(ch, 0, numSamples);
            peak = juce::jmax(peak, tempBuffer.getMagnitude(ch, 0, numSamples));
        }
        
        if (numChannels > 0)
            rms /= (float)numChannels;
        
        rmsLevel.store(rms);
        peakLevel.store(peak);
    }
    
    // Mix into output
    for (int ch = 0; ch < outputBuffer.getNumChannels(); ++ch)
    {
        outputBuffer.addFrom(ch, startSample, tempBuffer, ch, 0, numSamples);
    }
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
                if (clampedOffset > 0 || !midiBuffer.isEmpty())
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
                if (clampedOffset > 0 || !midiBuffer.isEmpty())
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
                if (clampedOffset > 0 || !midiBuffer.isEmpty())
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
    int presetIndex = sf2Instrument->findPreset(effectiveBank, programNumber);
    if (presetIndex < 0 && effectiveBank == 128)
        presetIndex = sf2Instrument->findPreset(128, 0);
    if (presetIndex < 0 && effectiveBank != 0)
        presetIndex = sf2Instrument->findPreset(0, programNumber);

    if (presetIndex < 0)
    {
        DBG("Track " << id << ": SF2 preset not found for bank " << effectiveBank
            << " program " << programNumber << " - keeping current preset");
        return;
    }

    sf2Instrument->allNotesOff();
    sf2Instrument->setActivePreset(presetIndex);

    auto presetInfo = sf2Instrument->getPresetInfo(presetIndex);
    if (presetInfo.name.isNotEmpty())
        currentInstrumentName = presetInfo.name;

    DBG("Track " << id << ": Program change switched SF2 preset to index " << presetIndex
        << " (bank=" << effectiveBank << ", program=" << programNumber << ")");
}

void AudioEngine::Track::setVolume(float newVolume) { volume = juce::jlimit(0.0f, 1.5f, newVolume); }
void AudioEngine::Track::setPan(float newPan) { pan = juce::jlimit(-1.0f, 1.0f, newPan); }
void AudioEngine::Track::setMute(bool shouldMute) { muted = shouldMute; }
void AudioEngine::Track::setSolo(bool shouldSolo) { soloed = shouldSolo; }

bool AudioEngine::Track::loadInstrumentById(const juce::String& instrumentId, 
                                            const ExpansionInstrumentLoader& loader,
                                            juce::AudioFormatManager& fmtManager)
{
    const auto* instrument = loader.getInstrument(instrumentId);
    if (!instrument)
    {
        DBG("Track " << id << ": Instrument not found: " << instrumentId);
        return false;
    }
    
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    
    if (sampler.loadFromDefinition(*instrument, fmtManager))
    {
        if (currentSampleRate > 0.0)
            sampler.prepareToPlay(currentSampleRate, currentBufferSize);
        currentInstrumentId = instrumentId;
        currentInstrumentName = instrument->name;
        useSimpleSynth = false;
        usingSingleSample = false;
        activeInstrumentType = InstrumentType::ExpansionSampler;
        
        DBG("Track " << id << ": Loaded " << instrument->name);
        return true;
    }
    
    DBG("Track " << id << ": Failed to load " << instrumentId);
    return false;
}

bool AudioEngine::Track::loadSF2(const juce::File& sf2File, int preset)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, false);
    sampler.allNotesOff(0, false);
    
    if (!sf2Instrument)
        sf2Instrument = std::make_unique<SF2Instrument>();
    
    if (currentSampleRate > 0.0)
        sf2Instrument->prepareToPlay(currentSampleRate, currentBufferSize);

    if (sf2Instrument->load(sf2File))
    {
        if (currentSampleRate > 0.0)
            sf2Instrument->prepareToPlay(currentSampleRate, currentBufferSize);

        // Set the preset if specified
        if (preset >= 0 && preset < sf2Instrument->getNumPresets())
            sf2Instrument->setActivePreset(preset);
        
        currentInstrumentId = "sf2:" + sf2File.getFileNameWithoutExtension();
        currentInstrumentName = sf2File.getFileNameWithoutExtension();
        
        if (preset >= 0 && sf2Instrument->getNumPresets() > preset)
        {
            auto presetInfo = sf2Instrument->getPresetInfo(preset);
            if (presetInfo.name.isNotEmpty())
                currentInstrumentName = presetInfo.name;
        }
        
        activeInstrumentType = InstrumentType::SF2;
        useSimpleSynth = false;
        usingSingleSample = false;
        
        DBG("Track " << id << ": Loaded SF2 " << sf2File.getFileName() << " preset " << preset);
        return true;
    }
    
    DBG("Track " << id << ": Failed to load SF2 " << sf2File.getFileName());
    return false;
}

bool AudioEngine::Track::loadSharedSF2(const SF2Instrument& masterSf2, int bank, int program)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, false);
    sampler.allNotesOff(0, false);
    if (sfzInstrument)
        sfzInstrument->allNotesOff();

    if (!sf2Instrument)
        sf2Instrument = std::make_unique<SF2Instrument>();

    // Reuse existing shared SoundFont clone if already attached to the same SF2 file
    // (avoids redundant tsf_close/tsf_copy/tsf_set_output on every song switch).
    if (sf2Instrument->isLoaded() && sf2Instrument->getFilePath() == masterSf2.getFilePath())
    {
        sf2Instrument->allNotesOff();
    }
    else
    {
        if (!sf2Instrument->loadFromShared(masterSf2))
            return false;

        if (currentSampleRate > 0.0)
            sf2Instrument->prepareToPlay(currentSampleRate, currentBufferSize);
    }

    const int effectiveBank = (id == 9 && bank == 0) ? 128 : bank;
    const int safeProg = juce::jlimit(0, 127, program >= 0 ? program : 0);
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
    useSimpleSynth = false;
    usingSingleSample = false;
    return true;
}

bool AudioEngine::Track::loadSFZ(const juce::File& sfzFile)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, false);
    sampler.allNotesOff(0, false);
    
    if (!sfzInstrument)
        sfzInstrument = std::make_unique<SFZInstrument>();
    
    if (sfzInstrument->loadFromFile(sfzFile))
    {
        if (currentSampleRate > 0.0)
            sfzInstrument->setSampleRate(currentSampleRate);
        currentInstrumentId = "sfz:" + sfzFile.getFileNameWithoutExtension();
        currentInstrumentName = sfzFile.getFileNameWithoutExtension();
        activeInstrumentType = InstrumentType::SFZ;
        useSimpleSynth = false;
        usingSingleSample = false;
        
        DBG("Track " << id << ": Loaded SFZ " << sfzFile.getFileName() << 
            " with " << sfzInstrument->getNumRegions() << " regions");
        return true;
    }
    
    DBG("Track " << id << ": Failed to load SFZ " << sfzFile.getFileName() << 
        ": " << sfzInstrument->getLastError());
    return false;
}

void AudioEngine::Track::resetToDefaultSynth()
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    sampler.allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();

    simpleSynth.clearSounds();
    simpleSynth.clearVoices();
    for (int i = 0; i < 8; ++i)
        simpleSynth.addVoice(new DefaultSynthVoice(defaultSynth));
    simpleSynth.addSound(new DefaultSynthSound());
    if (currentSampleRate > 0.0)
        simpleSynth.setCurrentPlaybackSampleRate(currentSampleRate);

    useSimpleSynth = true;
    usingSingleSample = false;
    activeInstrumentType = InstrumentType::SimpleSynth;
    currentInstrumentId = "default_sine";
    currentInstrumentName = "Default (Sine)";
}

void AudioEngine::Track::setMpcSampleTrack(bool enabled)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    simpleSynth.allNotesOff(0, false);
    sampler.allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();

    if (enabled)
    {
        useSimpleSynth = false;
        usingSingleSample = false;
        activeInstrumentType = InstrumentType::MpcSampleTrack;
        currentInstrumentId = "mpc_pads";
        currentInstrumentName = "MPC Sample Track";
    }
    else if (activeInstrumentType == InstrumentType::MpcSampleTrack)
    {
        useSimpleSynth = true;
        usingSingleSample = false;
        activeInstrumentType = InstrumentType::SimpleSynth;
        currentInstrumentId = "default_sine";
        currentInstrumentName = "Default (Sine)";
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

void AudioEngine::Track::loadSample(const juce::File& file, juce::AudioFormatManager& fmtManager)
{
    const juce::ScopedLock sl(trackLock);
    midiBuffer.clear();
    sampler.allNotesOff(0, false);
    if (sf2Instrument)
        sf2Instrument->allNotesOff();
    if (sfzInstrument)
        sfzInstrument->allNotesOff();
    
    std::unique_ptr<juce::AudioFormatReader> reader(fmtManager.createReaderFor(file));
    if (reader)
    {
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
        activeInstrumentType = InstrumentType::SimpleSynth;
        currentInstrumentId = "sample:" + file.getFullPathName();
        currentInstrumentName = file.getFileNameWithoutExtension();
            
        DBG("Track " << id << ": Loaded sample " << file.getFileName() << " (rootNote=" << rootNote << ")");
    }
    else
    {
        DBG("Track " << id << ": Failed to load sample " << file.getFileName());
    }
}

//==============================================================================
AudioEngine::AudioEngine()
{
    // Register audio format readers (WAV, AIFF, etc.) - CRITICAL for sample loading!
    formatManager.registerBasicFormats();
    DBG("AudioEngine: Registered " << formatManager.getNumKnownFormats() << " audio formats");
    
    // Register as listener for device changes
    deviceManager->addChangeListener(this);
    
    // Register as MIDI listener to route notes to Track instruments
    midiPlayer.setMidiListener(this);
    // We have per-track instruments (including a sine fallback), so keep MidiPlayer's
    // internal synth muted to avoid masking/doubling.
    midiPlayer.setRenderInternalSynth(false);
    
    // Initialize visualization listeners to nullptr
    for (auto& listener : visualizationListeners)
        listener.store(nullptr);

    activeMpcPadTrackNotes.fill(-1);
    activeMpcPadTrackIndices.fill(-1);
    activeMpcPadSourceIndices.fill(-1);
    lastMpcPadTrackNotes.fill(-1);
    lastMpcPadTrackIndices.fill(-1);
    lastMpcPadSourceIndices.fill(-1);
    activeMpcPadAutoReleaseTokens.fill(0);
        
    // Initialize 16 tracks (covering all 16 MIDI channels including Ch 10 Drums)
    for (int i = 0; i < 16; ++i)
    {
        addTrack("Track " + juce::String(i + 1));
    }
}

AudioEngine::~AudioEngine()
{
    if (aliveToken)
        aliveToken->store(false);
    shuttingDown.store(true);
    waitForDefaultGmPreloadIfNeeded();

    shutdown();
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

juce::String AudioEngine::initialise()
{
    if (initialised.load())
        return {}; // Already initialized
    if (deviceManager == nullptr)
        deviceManager = std::make_unique<juce::AudioDeviceManager>();
    
    // Initialize with default devices
    // 0 input channels, 2 output channels (stereo)
    auto result = deviceManager->initialiseWithDefaultDevices(0, 2);
    
    if (result.isNotEmpty())
    {
        DBG("AudioEngine: Failed to initialize: " + result);
        return result;
    }
    
    // Connect audio source player to device manager
    deviceManager->addAudioCallback(&sourcePlayer);
    sourcePlayer.setSource(this);

    // Register hardware MIDI input listener and enable connected MIDI controllers
    deviceManager->addMidiInputDeviceCallback({}, this);
    refreshMidiInputDevices();
    
    // Get initial audio settings
    if (auto* device = deviceManager->getCurrentAudioDevice())
    {
        currentSampleRate = device->getCurrentSampleRate();
        currentBufferSize = device->getCurrentBufferSizeSamples();
        
        DBG("AudioEngine: Initialized successfully");
        DBG("  Sample Rate: " << currentSampleRate);
        DBG("  Buffer Size: " << currentBufferSize);
        DBG("  Device: " << device->getName());
    }
    
    initialised = true;
    preloadDefaultGmSoundFontAsync();
    return {};
}

void AudioEngine::shutdown()
{
    if (!initialised.load())
        return;
    
    stop();
    
    mpcController.shutdown();
    if (deviceManager != nullptr)
    {
        deviceManager->removeMidiInputDeviceCallback({}, this);
        sourcePlayer.setSource(nullptr);
        deviceManager->removeAudioCallback(&sourcePlayer);
        deviceManager->closeAudioDevice();
    }
    else
    {
        sourcePlayer.setSource(nullptr);
    }
    
    initialised = false;
    DBG("AudioEngine: Shutdown complete");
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
    DBG("  testToneEnabled: " << (testToneEnabled.load() ? "YES" : "NO"));
    
    if (!initialised.load())
    {
        DBG("  ABORT: not initialised");
        return;
    }

    endOfStreamStopQueued.store(false);

    const double loopStart = loopRegionStart.load();
    const double loopEnd = loopRegionEnd.load();
    const bool hasActiveLoopRegion = looping.load() && loopStart >= 0.0 && loopEnd > loopStart;
        
    if (isUsingAudioFilePlayback())
    {
        const double totalLen = audioTransportSource.getLengthInSeconds();
        const double curPos = audioTransportSource.getCurrentPosition();
        if (hasActiveLoopRegion && (curPos < loopStart - 0.01 || curPos >= loopEnd - 0.01))
        {
            audioTransportSource.setPosition(loopStart);
            audioResamplingSource.flushBuffers();
            midiPlayer.setPosition(loopStart);
        }
        else if (totalLen > 0.0 && (curPos >= totalLen - 0.05
                                    || audioTransportSource.hasStreamFinished()))
        {
            audioTransportSource.setPosition(0.0);
            audioResamplingSource.flushBuffers();
            midiPlayer.setPosition(0.0);
        }
        audioTransportSource.start();
    }
    else
    {
        if (!midiPlayer.hasMidiLoaded() && recordingArmed.load())
            ensureBlankMidiSeededForRecording();

        if (midiPlayer.hasMidiLoaded())
        {
            if (defaultGmSf2Loading.load() || pendingGmPresetApplication.load())
                applyDefaultGmPresetsForLoadedMidi(true, true);

            const double totalLen = midiPlayer.getTotalDuration();
            const double curPos = midiPlayer.getPosition();
            if (hasActiveLoopRegion && (curPos < loopStart - 0.01 || curPos >= loopEnd - 0.01))
            {
                midiPlayer.setPosition(loopStart);
                if (audioFileLoaded.load())
                    audioTransportSource.setPosition(loopStart);
            }
            else if (!recordingArmed.load() && totalLen > 0.0 && curPos >= totalLen - 0.05)
            {
                midiPlayer.setPosition(0.0);
                if (audioFileLoaded.load())
                    audioTransportSource.setPosition(0.0);
            }
            midiPlayer.setPlaying(true);
        }
    }

    setTransportState(TransportState::Starting);
    setTransportState(TransportState::Playing);
    DBG("  Transport state set to Playing");
}

void AudioEngine::pause()
{
    if (!initialised.load())
        return;
        
    const auto state = transportState.load();
    if (state == TransportState::Playing || state == TransportState::Starting)
    {
        setTransportState(TransportState::Pausing);
        if (audioFileLoaded.load())
            audioTransportSource.stop();
        midiPlayer.setPlaying(false);
        allTracksNotesOff(false);
        setTransportState(TransportState::Paused);
    }
}

void AudioEngine::stop()
{
    if (!initialised.load())
        return;

    endOfStreamStopQueued.store(false);
    const auto currentState = transportState.load();
    const bool hadNonZeroPos = getPlaybackPosition() > 0.001;

    if (currentState != TransportState::Stopped || hadNonZeroPos)
    {
        if (currentState != TransportState::Stopped)
            setTransportState(TransportState::Stopping);

        // Stop any always-on sources (e.g., test tone)
        setTestToneEnabled(false);
        
        // Stop audio & MIDI playback and rewind to start
        audioTransportSource.stop();
        audioTransportSource.setPosition(0.0);
        midiPlayer.setPlaying(false);
        midiPlayer.setPosition(0.0);
        
        // Immediately silence any sustaining track voices and MPC pads
        allTracksNotesOff(false);
        mpcPadSampler.allNotesOff();
        mpcNoteRepeatEngine.clearAllHeldPads();
        {
            const juce::ScopedLock sl(tracksLock);
            activeMpcPadTrackNotes.fill(-1);
            activeMpcPadTrackIndices.fill(-1);
            activeMpcPadSourceIndices.fill(-1);
            lastMpcPadTrackNotes.fill(-1);
            lastMpcPadTrackIndices.fill(-1);
            lastMpcPadSourceIndices.fill(-1);
            for (auto& tok : activeMpcPadAutoReleaseTokens)
                ++tok;
        }
        
        // Reset test tone
        testTonePhase = 0.0;
        
        setTransportState(TransportState::Stopped);
        notifyListeners([](Listener* l) {
            l->playbackPositionChanged(0.0);
        });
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
        {
            midiPlayer.setPlaying(false);
            midiPlayer.setPosition(pos);
        }
        allTracksNotesOff(false);
        preferLiveTracksMix.store(true);
        audioTransportSource.stop();
        if (wasPlaying && midiPlayer.hasMidiLoaded())
            midiPlayer.setPlaying(true);
    }
    else
    {
        if (audioFileLoaded.load())
        {
            audioTransportSource.setPosition(pos);
            audioResamplingSource.flushBuffers();
        }
        midiPlayer.setPlaying(false);
        allTracksNotesOff(false);
        preferLiveTracksMix.store(false);
        if (wasPlaying && isUsingAudioFilePlayback())
            audioTransportSource.start();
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
// AudioSource Implementation
//==============================================================================

void AudioEngine::prepareToPlay(int samplesPerBlockExpected, double sampleRate)
{
    currentSampleRate = sampleRate;
    currentBufferSize = samplesPerBlockExpected;
    
    // Prepare MIDI player
    midiPlayer.prepareToPlay(sampleRate, samplesPerBlockExpected);

    // Prepare audio-file transport + tempo resampling wrapper
    audioTransportSource.prepareToPlay(samplesPerBlockExpected, sampleRate);
    audioResamplingSource.prepareToPlay(samplesPerBlockExpected, sampleRate);
    
    // Prepare Mixer & Tonal Balance live bus EQ
    mixerGraph.prepareToPlay(sampleRate, samplesPerBlockExpected);
    tonalBalanceEQ.prepare(sampleRate, samplesPerBlockExpected);
    
    // Prepare Tracks
    const juce::ScopedLock sl(tracksLock);
    for (auto& track : tracks)
        track->prepareToPlay(sampleRate, samplesPerBlockExpected);

    // Prepare MPC 16-Pad Sampler & Sample-Accurate Note Repeat Engine
    mpcPadSampler.prepareToPlay(sampleRate, samplesPerBlockExpected);
    mpcNoteRepeatEngine.prepareToPlay(sampleRate);
    
    DBG("AudioEngine::prepareToPlay - SR: " << sampleRate << ", Block: " << samplesPerBlockExpected);
}

void AudioEngine::releaseResources()
{
    audioResamplingSource.releaseResources();
    audioTransportSource.releaseResources();
    midiPlayer.releaseResources();
    mixerGraph.releaseResources();
    tonalBalanceEQ.reset();
    mpcPadSampler.releaseResources();
    DBG("AudioEngine::releaseResources");
}

void AudioEngine::getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill)
{
    // Clear the buffer first
    bufferToFill.clearActiveBufferRegion();
    
    // Only produce audio if playing
    // if (transportState.load() != TransportState::Playing)
    //    return;
    // NOTE: We want to hear live notes even if transport is stopped!
    
    const bool isTransportPlaying = transportState.load() == TransportState::Playing;
    const bool shouldRenderAudioFile = isTransportPlaying && isUsingAudioFilePlayback() && !testToneEnabled.load();
    const bool shouldRenderMidiTrack = !shouldRenderAudioFile && isTransportPlaying && midiPlayer.hasMidiLoaded() && !testToneEnabled.load();
    // Capture transport position BEFORE audioResamplingSource / midiPlayer advance it for this block
    const double blockStartTransportSec = getPlaybackPosition();

    if (shouldRenderAudioFile)
    {
        audioResamplingSource.getNextAudioBlock(bufferToFill);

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
            }
        }

        if (audioTransportSource.hasStreamFinished())
        {
            if (looping.load())
            {
                double loopStart = loopRegionStart.load();
                audioTransportSource.setPosition(loopStart >= 0.0 ? loopStart : 0.0);
                audioTransportSource.start();
            }
            else if (!endOfStreamStopQueued.exchange(true))
            {
                juce::MessageManager::callAsync([this]() {
                    if (endOfStreamStopQueued.exchange(false))
                        stop();
                });
            }
        }
    }

    // MIDI playback (renders to buffer) - fallback only when no audio file is loaded
    if (!shouldRenderAudioFile && isTransportPlaying && midiPlayer.hasMidiLoaded() && !testToneEnabled.load())
    {
        // Render MIDI directly to the output buffer's active region
        auto* leftChannel = bufferToFill.buffer->getWritePointer(0, bufferToFill.startSample);
        auto* rightChannel = bufferToFill.buffer->getNumChannels() > 1
                           ? bufferToFill.buffer->getWritePointer(1, bufferToFill.startSample)
                           : nullptr;
        
        // Create temporary buffer for MIDI rendering
        juce::AudioBuffer<float> midiBuffer(bufferToFill.buffer->getNumChannels(), bufferToFill.numSamples);
        midiBuffer.clear();
        
        midiPlayer.setPlaying(true);
        midiPlayer.renderNextBlock(midiBuffer, bufferToFill.numSamples);
        
        // Copy MIDI output to the main buffer
        for (int ch = 0; ch < midiBuffer.getNumChannels(); ++ch)
        {
            auto* src = midiBuffer.getReadPointer(ch);
            auto* dst = bufferToFill.buffer->getWritePointer(ch, bufferToFill.startSample);
            for (int i = 0; i < bufferToFill.numSamples; ++i)
            {
                dst[i] = src[i];
            }
        }
        
        // Debug: track max sample in MIDI output
        static int midiDebugCounter = 0;
        if (++midiDebugCounter % 500 == 0)
        {
            float maxSample = 0.0f;
            for (int ch = 0; ch < midiBuffer.getNumChannels(); ++ch)
            {
                auto* data = midiBuffer.getReadPointer(ch);
                for (int i = 0; i < bufferToFill.numSamples; ++i)
                    maxSample = juce::jmax(maxSample, std::abs(data[i]));
            }
            DBG("AudioEngine: MIDI rendered, maxSample=" << maxSample);
        }
        
        // Check if playback finished
        if (!midiPlayer.isPlaying())
        {
            if (looping.load())
            {
                // Check for custom loop region
                double loopStart = loopRegionStart.load();
                double loopEnd = loopRegionEnd.load();
                
                if (loopStart >= 0 && loopEnd > loopStart)
                {
                    // Loop to region start
                    midiPlayer.setPosition(loopStart);
                }
                else
                {
                    // Loop to beginning
                    midiPlayer.setPosition(0.0);
                }
                midiPlayer.setPlaying(true);
            }
            else if (!endOfStreamStopQueued.exchange(true))
            {
                // MIDI finished - stop transport
                juce::MessageManager::callAsync([this]() {
                    if (endOfStreamStopQueued.exchange(false))
                        stop();
                });
            }
        }
        else if (looping.load())
        {
            // Check if we've reached the loop end point
            double loopStart = loopRegionStart.load();
            double loopEnd = loopRegionEnd.load();
            
            if (loopStart >= 0 && loopEnd > loopStart)
            {
                double currentPos = midiPlayer.getPosition();
                if (currentPos < loopStart - 0.02 || currentPos >= loopEnd)
                {
                    midiPlayer.setPosition(loopStart);
                }
            }
        }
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
        repeatCtx.useTransportClock = shouldRenderAudioFile || shouldRenderMidiTrack;
        repeatCtx.transportPosSeconds = blockStartTransportSec;
        repeatCtx.stoppedRecordAnchorBeat = juce::jmax(0.0, blockStartTransportSec) * (juce::jlimit(30.0, 300.0, nativeBpmVal > 0.0 ? nativeBpmVal : 120.0) / 60.0);
        repeatCtx.nativeBpm = nativeBpmVal;
        repeatCtx.playbackRateRatio = playbackRateRatio.load();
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
                chokeMpcTrackPadsLocked(ev.sourcePadIndex, ev.physicalPadIndex, ev.sampleOffset, !ev.isCustomSample);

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

    // Process Tracks. Skip while the mastered audio file is playing to avoid doubling MIDI-rendered tracks.
    if (!shouldRenderAudioFile)
    {
        const juce::ScopedLock sl(tracksLock);
        
        // Check for solo
        bool anySolo = false;
        for (auto& track : tracks)
            if (track->isSoloed()) { anySolo = true; break; }
            
        float vocalRmsSqSum = 0.0f;
        for (auto& track : tracks)
        {
            if (anySolo && !track->isSoloed())
            {
                // Drain queued MIDI and silence voices so un-soloing never blasts stacked notes
                track->discardPendingMidiAndSilence();
                continue;
            }
                
            track->renderNextBlock(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples);
            if (!track->isMuted() && track->isVocalTrackHint())
            {
                const float r = track->getRmsLevel();
                vocalRmsSqSum += r * r;
            }
        }
        directVocalTrackRms.store(std::sqrt(vocalRmsSqSum), std::memory_order_relaxed);
    }
    else
    {
        directVocalTrackRms.store(0.0f, std::memory_order_relaxed);
    }

    // Always render MPC 16-Pad Sampler so live pad hits & finger-drumming work
    // whether transport is stopped, playing Master WAV, or playing Live MIDI Mix.
    // Sub-block slice across sample-accurate Note Repeat events when present.
    {
        int cursor = 0;
        for (int e = 0; e < numRepeatEvents; ++e)
        {
            const auto& ev = repeatEvents[(size_t)e];
            if (!ev.isCustomSample)
                continue;

            const int off = juce::jlimit(cursor, bufferToFill.numSamples, ev.sampleOffset);
            if (off > cursor)
            {
                mpcPadSampler.renderNextBlock(*bufferToFill.buffer,
                                              bufferToFill.startSample + cursor,
                                              off - cursor);
                cursor = off;
            }
            if (ev.isNoteOn)
                mpcPadSampler.triggerPad(ev.sourcePadIndex, ev.velocity, ev.voiceOverride);
            else
                mpcPadSampler.releasePad(ev.sourcePadIndex);
        }
        if (cursor < bufferToFill.numSamples)
        {
            mpcPadSampler.renderNextBlock(*bufferToFill.buffer,
                                          bufferToFill.startSample + cursor,
                                          bufferToFill.numSamples - cursor);
        }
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
    
    // Apply live Tonal Balance 6-band Parametric + Dynamic EQ on the playback bus
    // (skip when dry test tone is active so hardware calibration tone stays unaltered)
    if (!testToneEnabled.load())
        tonalBalanceEQ.processBlock(*bufferToFill.buffer, bufferToFill.startSample, bufferToFill.numSamples);

    // Apply master output gain / mute + transparent stereo-linked peak limiter
    // (smooth gain reduction prevents harsh clipping without static waveshaper fuzz)
    {
        const float effectiveGain = masterMuted.load() ? 0.0f : masterGain.load();
        if (effectiveGain <= 0.0001f)
        {
            bufferToFill.clearActiveBufferRegion();
            limiterGain = 1.0f;
        }
        else
        {
            if (std::abs(effectiveGain - 1.0f) > 0.0001f)
                bufferToFill.buffer->applyGain(bufferToFill.startSample, bufferToFill.numSamples, effectiveGain);

            constexpr float ceiling = 0.90f;
            const double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
            const float releaseCoeff = std::exp(-1.0f / (float)(0.12 * sr));
            const int numCh = bufferToFill.buffer->getNumChannels();

            for (int i = 0; i < bufferToFill.numSamples; ++i)
            {
                float samplePeak = 0.0f;
                for (int ch = 0; ch < numCh; ++ch)
                    samplePeak = juce::jmax(samplePeak, std::abs(bufferToFill.buffer->getSample(ch, bufferToFill.startSample + i)));

                const float targetGain = (samplePeak > ceiling) ? (ceiling / samplePeak) : 1.0f;
                if (targetGain < limiterGain)
                    limiterGain = targetGain; // instant attack catches transients cleanly
                else
                    limiterGain = targetGain + releaseCoeff * (limiterGain - targetGain);

                if (limiterGain < 0.9999f)
                {
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        float* ptr = bufferToFill.buffer->getWritePointer(ch, bufferToFill.startSample);
                        ptr[i] = juce::jlimit(-0.99f, 0.99f, ptr[i] * limiterGain);
                    }
                }
            }
        }
    }

    // Compute master bus RMS and peak for metering
    {
        float rms = 0.0f;
        float peak = 0.0f;
        int numChannels = bufferToFill.buffer->getNumChannels();
        
        for (int ch = 0; ch < numChannels; ++ch)
        {
            rms += bufferToFill.buffer->getRMSLevel(ch, bufferToFill.startSample, bufferToFill.numSamples);
            peak = juce::jmax(peak, bufferToFill.buffer->getMagnitude(ch, bufferToFill.startSample, bufferToFill.numSamples));
        }
        
        if (numChannels > 0)
            rms /= (float)numChannels;
        
        masterRmsLevel.store(rms);
        masterPeakLevel.store(peak);
    }
    
    // Send audio samples to visualization listeners (lock-free)
    {
        auto* leftChannel = bufferToFill.buffer->getReadPointer(0, bufferToFill.startSample);
        auto* rightChannel = bufferToFill.buffer->getNumChannels() > 1
                           ? bufferToFill.buffer->getReadPointer(1, bufferToFill.startSample)
                           : leftChannel;
        
        for (auto& listenerPtr : visualizationListeners)
        {
            if (auto* listener = listenerPtr.load())
            {
                listener->audioSamplesReady(leftChannel, rightChannel, bufferToFill.numSamples);
            }
        }
    }
}

//==============================================================================
// ChangeListener Implementation
//==============================================================================

void AudioEngine::changeListenerCallback(juce::ChangeBroadcaster* source)
{
    if (deviceManager != nullptr && source == deviceManager.get())
    {
        // Audio device changed - update our cached values
        if (auto* device = deviceManager->getCurrentAudioDevice())
        {
            currentSampleRate = device->getCurrentSampleRate();
            currentBufferSize = device->getCurrentBufferSizeSamples();
            
            DBG("AudioEngine: Device changed");
            DBG("  Sample Rate: " << currentSampleRate);
            DBG("  Buffer Size: " << currentBufferSize);
            DBG("  Device: " << device->getName());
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
            if (message.isAftertouch())
            {
                const int rawNote = message.getNoteNumber();
                int padIdx = AkaiMpcController::mapHardwarePadNoteToPadIndex(rawNote, model);
                if (padIdx < 0)
                    padIdx = mpcPadSampler.findPadIndexForMidiNote(rawNote);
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
                padIdx = mpcPadSampler.findPadIndexForMidiNote(rawNote);

            if (midiLearnActive.load())
            {
                if (isNoteOn)
                {
                    // On Akai MPC Studio, raw hardware pad notes (e.g. Pad 1=37, Pad 4=82) are fixed
                    // firmware codes rather than musical drum notes; pass the pad's musical note so
                    // tapping an MPC pad during MIDI Learn never corrupts Pad A01 Kick (36) to 37/82.
                    const int learnNote = (padIdx >= 0 && padIdx < MpcPadSampler::numPads)
                        ? mpcPadSampler.getPadConfig(padIdx).midiNote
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

            // Priority 1: Lazy Chop mode (Sample Chop Editor) — physical pad taps drop slice markers live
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

            // Priority 2: Live Pad Mute mode (MPC Studio Mk2 PAD MUTE button) — pad taps toggle per-track mute
            if (mpcPadMuteMode.load())
            {
                if (isNoteOn)
                {
                    const int activeTrack = juce::jlimit(0, 15, mpcPadMidiTrack.load());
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
                                           useSixteenLevelVel);
            if (!isNoteOn)
                effectiveVel = 0.0f;

            const int activeTrackForMute = juce::jlimit(0, 15, mpcPadMidiTrack.load());
            if (isNoteOn && isMpcPadMutedForTrack(activeTrackForMute, sourcePad))
                return;

            // Instant hardware RGB LED hit flash / release restore on the struck physical pad
            mpcController.setPadHitFlash(padIdx, effectiveVel, isNoteOn);

            const bool hasCustomSample = mpcPadSampler.hasCustomSample(sourcePad);

            if (isNoteOn)
            {
                mpcNoteRepeatEngine.setPadPressure(padIdx, rawVel);

                const int targetTrack = juce::jmax(0, mpcPadMidiTrack.load());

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
                    }
                }
                else
                {
                    const bool playedCustomSample = mpcPadSampler.triggerPad(sourcePad, effectiveVel, voiceOverride);
                    {
                        const juce::ScopedLock sl(tracksLock);
                        // If triggerPad() just started a custom sample voice, startVoiceLocked() ALREADY
                        // choked prior matching sampler voices BEFORE allocating the new voice; never
                        // call chokeMatchingPads() afterward or Mono / Choke-Group pads choke themselves!
                        chokeMpcTrackPadsLocked(sourcePad, padIdx, 0, !playedCustomSample);
                        if (playedCustomSample)
                        {
                            activeMpcPadSourceIndices[(size_t)padIdx] = sourcePad;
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
                {
                    const juce::ScopedLock sl(tracksLock);
                    if (activeMpcPadSourceIndices[(size_t)padIdx] >= 0)
                        releaseSourcePad = activeMpcPadSourceIndices[(size_t)padIdx];

                    const int heldTrack = activeMpcPadTrackIndices[(size_t)padIdx];
                    const int heldNote = activeMpcPadTrackNotes[(size_t)padIdx];
                    if (heldTrack >= 0 && heldTrack < (int)tracks.size() && heldNote >= 0 && tracks[(size_t)heldTrack] != nullptr)
                        tracks[(size_t)heldTrack]->noteOff(heldNote);
                    activeMpcPadTrackIndices[(size_t)padIdx] = -1;
                    activeMpcPadTrackNotes[(size_t)padIdx] = -1;
                    activeMpcPadSourceIndices[(size_t)padIdx] = -1;
                }
                mpcPadSampler.releasePad(releaseSourcePad);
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
                    const int activeTrack = juce::jlimit(0, 15, mpcPadMidiTrack.load());
                    bool unmutedAny = (getMpcTrackPadMuteMask(activeTrack) != 0);
                    setMpcTrackPadMuteMask(activeTrack, 0);
                    for (int p = 0; p < MpcPadSampler::numPads; ++p)
                    {
                        if (mpcPadSampler.isPadMuted(p))
                        {
                            mpcPadSampler.setPadMuted(p, false);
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
    // MPC kit track — otherwise the external MIDI keyboard plays the selected instrument across
    // all octaves without notes 36..51 being hijacked by a drum kit on another track!
    if (!midiLearnActive.load())
    {
        const int targetTrack = juce::jmax(0, mpcPadMidiTrack.load());
        const int kitTrack = mpcPadPlaybackTrack.load();
        const bool sampleOnlyTrack = isTrackMpcSampleOnly(targetTrack);
        const bool routeKeyboardToCustomKit = sampleOnlyTrack || (kitTrack >= 0 && targetTrack == kitTrack);
        const bool padMuteApplies = routeKeyboardToCustomKit || (kitTrack < 0);

        if (isNoteOn)
        {
            const bool blockedByMutedPad = padMuteApplies && isMpcMidiNoteMutedForTrack(targetTrack, noteNum);
            if (!blockedByMutedPad)
            {
                const bool playedPadSample = routeKeyboardToCustomKit && mpcPadSampler.triggerByMidiNote(noteNum, velocity);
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
                mpcPadSampler.releaseByMidiNote(noteNum);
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
    // Route MIDI note-on to the appropriate Track, skipping muted or solo-bypassed
    // tracks so SF2/SFZ/Sampler voices never pile up and explode on unmute/unsolo.
    const juce::ScopedLock sl(tracksLock);
    if (channel < 0 || channel >= (int)tracks.size())
        return;

    auto* track = tracks[(size_t)channel].get();
    if (track == nullptr || track->isMuted())
        return;

    bool anySolo = false;
    for (const auto& t : tracks)
    {
        if (t && t->isSoloed())
        {
            anySolo = true;
            break;
        }
    }
    if (anySolo && !track->isSoloed())
        return;

    // If this track owns the active MPC Pad custom kit and a custom pad sample owns this note, play it!
    const int kitTrack = mpcPadPlaybackTrack.load();
    const int activeMpcTrack = mpcPadMidiTrack.load();
    if ((kitTrack >= 0 && channel == kitTrack) || channel == activeMpcTrack)
    {
        const int mappedPad = mpcPadSampler.findPadIndexForMidiNote(note);
        if (mappedPad >= 0)
        {
            const auto srcCfg = mpcPadSampler.getPadConfig(mappedPad);
            if (srcCfg.muteGroup > 0 || srcCfg.polyphonyMode == MpcPadPolyphonyMode::Mono)
            {
                mpcPadSampler.chokeMatchingPads(mappedPad);
                for (int p = 0; p < MpcPadSampler::numPads; ++p)
                {
                    if (p == mappedPad && srcCfg.polyphonyMode != MpcPadPolyphonyMode::Mono)
                        continue;
                    const auto otherCfg = mpcPadSampler.getPadConfig(p);
                    const bool sameGroup = (srcCfg.muteGroup > 0 && otherCfg.muteGroup == srcCfg.muteGroup);
                    bool targeted = false;
                    for (int mt : srcCfg.muteTargets)
                    {
                        if (mt == p) { targeted = true; break; }
                    }
                    if (sameGroup || targeted || (p == mappedPad && srcCfg.polyphonyMode == MpcPadPolyphonyMode::Mono))
                        track->chokeNote(otherCfg.midiNote);
                }
            }
        }
    }

    if (kitTrack >= 0 && channel == kitTrack)
    {
        if (isMpcMidiNoteMutedForTrack(channel, note))
            return;
        if (mpcPadSampler.triggerByMidiNote(note, velocity))
            return;
        if (track->isMpcSampleTrack())
            return;
    }
    else if (track->isMpcSampleTrack())
    {
        // Dedicated Sample Track never leaks fallback Default Sine even if kitTrack was rebound
        if (!isMpcMidiNoteMutedForTrack(channel, note))
            mpcPadSampler.triggerByMidiNote(note, velocity);
        return;
    }
    else if (kitTrack < 0 && channel == activeMpcTrack)
    {
        // Live Pad Mute also suppresses sequenced TrackNote pads when no custom WAV kit is bound
        if (isMpcMidiNoteMutedForTrack(channel, note))
            return;
    }

    track->noteOn(note, velocity);
}

void AudioEngine::midiNoteOff(int channel, int note)
{
    // Release gated NoteOn custom pad voices when sequenced MIDI note-off arrives on the kit/sample track
    const int kitTrack = mpcPadPlaybackTrack.load();
    auto* track = getTrack(channel);
    if ((kitTrack >= 0 && channel == kitTrack) || (track != nullptr && track->isMpcSampleTrack()))
        mpcPadSampler.releaseByMidiNote(note);

    // Route MIDI note-off to the appropriate Track
    if (track != nullptr)
    {
        track->noteOff(note);
    }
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
    // Find an empty slot (lock-free for audio thread safety)
    for (auto& slot : visualizationListeners)
    {
        VisualizationListener* expected = nullptr;
        if (slot.compare_exchange_strong(expected, listener))
            return;
    }
    DBG("AudioEngine: Warning - max visualization listeners reached!");
}

void AudioEngine::removeVisualizationListener(VisualizationListener* listener)
{
    // Find and clear the slot
    for (auto& slot : visualizationListeners)
    {
        VisualizationListener* expected = listener;
        slot.compare_exchange_strong(expected, nullptr);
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

bool AudioEngine::loadMidiFile(const juce::File& midiFile)
{
    DBG("AudioEngine::loadMidiFile - " << midiFile.getFullPathName());
    
    // Stop playback first
    stop();
    clearLoadedAudioFile();
    preferLiveTracksMix = false;

    // Reset per-track mix states so mute/solo/pan from a previous song never leak
    {
        const juce::ScopedLock sl(tracksLock);
        for (auto& track : tracks)
        {
            if (track)
            {
                track->setVolume(0.8f);
                track->setPan(0.0f);
                track->setMute(false);
                track->setSolo(false);
            }
        }
    }
    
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
    audioResamplingSource.flushBuffers();
    audioResamplingSource.setResamplingRatio(playbackRateRatio.load());

    audioFileLoaded = true;
    {
        const juce::ScopedLock sl(midiInputLock);
        loadedAudioFile = audioFile;
    }
    preferLiveTracksMix = false;

    DBG("AudioEngine: Loaded audio file - " << audioFile.getFileName()
        << " (" << audioTransportSource.getLengthInSeconds() << "s)");
    return true;
}

void AudioEngine::loadMidiData(const juce::MidiFile& midi)
{
    stop();
    clearLoadedAudioFile();
    midiPlayer.setMidiData(midi);
    DBG("AudioEngine: Loaded MIDI data from memory");
}

void AudioEngine::updateMidiDataPreservingTransport(const juce::MidiFile& midi)
{
    const bool wasPlaying = (transportState.load() == TransportState::Playing);
    const double savedPos = getPlaybackPosition();

    midiPlayer.setPlaying(false);
    midiPlayer.setMidiData(midi);

    const double totalDur = midiPlayer.getTotalDuration();
    const double clampedPos = (recordingArmed.load() || totalDur <= 0.0)
        ? juce::jmax(0.0, savedPos)
        : juce::jlimit(0.0, totalDur, savedPos);
    midiPlayer.setPosition(clampedPos);

    if (wasPlaying && !isUsingAudioFilePlayback())
        midiPlayer.setPlaying(true);

    DBG("AudioEngine: Updated MIDI data in place (preserving WAV & playhead @ " << clampedPos << "s)");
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
    audioReaderSource.reset();
    audioFileLoaded = false;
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
    if (!midiPlayer.hasMidiLoaded())
    {
        DBG("AudioEngine::renderToWavFile - No MIDI loaded");
        return false;
    }
    
    // Create a temporary MidiPlayer for offline rendering
    MidiPlayer renderPlayer;
    renderPlayer.prepareToPlay(sampleRate, 512);
    
    // Copy MIDI data from current player
    auto loadedFile = midiPlayer.getLoadedFile();
    if (!loadedFile.existsAsFile())
    {
        DBG("AudioEngine::renderToWavFile - MIDI file not found");
        return false;
    }
    
    if (!renderPlayer.loadMidiFile(loadedFile))
    {
        DBG("AudioEngine::renderToWavFile - Failed to load MIDI for rendering");
        return false;
    }
    
    double totalDuration = renderPlayer.getTotalDuration();
    int totalSamples = static_cast<int>(totalDuration * sampleRate) + static_cast<int>(sampleRate); // Add 1 second for tail
    
    DBG("AudioEngine::renderToWavFile - Rendering " << totalDuration << "s to " << outputFile.getFullPathName());
    
    // Create output buffer
    juce::AudioBuffer<float> outputBuffer(2, totalSamples);
    outputBuffer.clear();
    
    // Render in blocks
    const int blockSize = 512;
    renderPlayer.setPlaying(true);
    renderPlayer.setPosition(0.0);
    
    for (int pos = 0; pos < totalSamples && renderPlayer.isPlaying(); pos += blockSize)
    {
        int numSamples = juce::jmin(blockSize, totalSamples - pos);
        
        // Create a sub-buffer for this block
        juce::AudioBuffer<float> blockBuffer(2, numSamples);
        blockBuffer.clear();
        
        renderPlayer.renderNextBlock(blockBuffer, numSamples);
        
        // Copy to output buffer
        for (int ch = 0; ch < 2; ++ch)
        {
            outputBuffer.copyFrom(ch, pos, blockBuffer, ch, 0, numSamples);
        }
    }
    
    // Write to WAV file
    outputFile.deleteFile();
    std::unique_ptr<juce::FileOutputStream> outStream(outputFile.createOutputStream());
    
    if (outStream == nullptr)
    {
        DBG("AudioEngine::renderToWavFile - Could not create output file");
        return false;
    }
    
    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(outStream.get(), sampleRate, 2, bitDepth, {}, 0));
    
    if (writer == nullptr)
    {
        DBG("AudioEngine::renderToWavFile - Could not create WAV writer");
        return false;
    }
    
    outStream.release(); // Writer takes ownership
    
    if (!writer->writeFromAudioSampleBuffer(outputBuffer, 0, outputBuffer.getNumSamples()))
    {
        DBG("AudioEngine::renderToWavFile - Failed to write audio data");
        return false;
    }
    
    DBG("AudioEngine::renderToWavFile - Successfully rendered to " << outputFile.getFullPathName());
    return true;
}

double AudioEngine::getPlaybackPosition() const
{
    if (isUsingAudioFilePlayback())
        return audioTransportSource.getCurrentPosition();

    return midiPlayer.getPosition();
}

void AudioEngine::setPlaybackPosition(double positionSeconds, bool silenceVoices)
{
    double clamped = juce::jmax(0.0, positionSeconds);
    if (isUsingAudioFilePlayback())
    {
        const double totalDur = getTotalDuration();
        if (totalDur > 0.0)
            clamped = juce::jmin(clamped, totalDur);
    }

    endOfStreamStopQueued.store(false);

    if (audioFileLoaded.load())
    {
        const double audioLen = audioTransportSource.getLengthInSeconds();
        const double audioPos = (audioLen > 0.0) ? juce::jmin(clamped, audioLen) : clamped;
        audioTransportSource.setPosition(audioPos);
        audioResamplingSource.flushBuffers();
    }

    midiPlayer.setPosition(clamped);
    // Silence all sustaining track voices so scrubbing never leaves hanging notes or stacked distortion
    if (silenceVoices)
        allTracksNotesOff(false);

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
    if (isUsingAudioFilePlayback())
    {
        const double audioLength = audioTransportSource.getLengthInSeconds();
        if (audioLength > 0.0)
            return audioLength;
    }

    return midiPlayer.getTotalDuration();
}

AudioEngine::Track* AudioEngine::addTrack(const juce::String& name)
{
    const juce::ScopedLock sl(tracksLock);
    int id = (int)tracks.size(); // Simple ID generation
    auto newTrack = std::make_unique<Track>(id, name, formatManager);
    if (currentSampleRate > 0)
        newTrack->prepareToPlay(currentSampleRate, currentBufferSize);
    
    auto* ptr = newTrack.get();
    tracks.push_back(std::move(newTrack));
    return ptr;
}

void AudioEngine::removeTrack(int index)
{
    const juce::ScopedLock sl(tracksLock);
    if (index >= 0 && index < tracks.size())
        tracks.erase(tracks.begin() + index);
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

    // If auditioning on the MPC Sample / Kit track, play the custom pad sample (and never leak Default Sine on muted pads!)
    const int kitTrack = mpcPadPlaybackTrack.load();
    const bool sampleOnlyTrack = isTrackMpcSampleOnly(trackIndex);
    if ((kitTrack >= 0 && trackIndex == kitTrack) || sampleOnlyTrack)
    {
        if (isMpcMidiNoteMutedForTrack(trackIndex, noteNumber))
            return;

        if (mpcPadSampler.triggerByMidiNote(noteNumber, velocity))
        {
            auto alive = aliveToken;
            juce::Timer::callAfterDelay(delayMs, [this, alive, noteNumber]() {
                if (!alive || !alive->load() || shuttingDown.load() || !initialised.load())
                    return;
                mpcPadSampler.releaseByMidiNote(noteNumber);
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

//==============================================================================
// Akai MPC 16-Pad Sampler & Hardware MIDI Input Helpers
//==============================================================================

bool AudioEngine::loadMpcPadSample(int padIndex,
                                   const juce::File& audioFile,
                                   const juce::String& customName,
                                   int customRootNote)
{
    const bool ok = mpcPadSampler.loadSampleForPad(padIndex, audioFile, formatManager, customName, customRootNote);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(juce::jmax(0, mpcPadMidiTrack.load()));
    return ok;
}

bool AudioEngine::loadMpcPadSharedSample(int padIndex,
                                         std::shared_ptr<const MpcPadSampleData> sharedSample,
                                         int64_t sliceStartSample,
                                         int64_t sliceEndSample,
                                         const juce::String& customName,
                                         int customRootNote)
{
    const bool ok = mpcPadSampler.loadSharedSampleForPad(padIndex,
                                                         std::move(sharedSample),
                                                         sliceStartSample,
                                                         sliceEndSample,
                                                         customName,
                                                         customRootNote);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(juce::jmax(0, mpcPadMidiTrack.load()));
    return ok;
}

bool AudioEngine::loadMpcPadInstrument(int padIndex, const juce::String& instrumentId)
{
    const bool ok = mpcPadSampler.loadInstrumentForPad(padIndex, instrumentId, expansionLoader, formatManager);
    if (ok && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(juce::jmax(0, mpcPadMidiTrack.load()));
    return ok;
}

MpcXpmLoadResult AudioEngine::loadMpcPadXpmKit(const juce::File& xpmFile)
{
    auto res = mpcPadSampler.loadXpmKit(xpmFile, formatManager);
    if (res.success && mpcPadPlaybackTrack.load() < 0)
        mpcPadPlaybackTrack.store(juce::jmax(0, mpcPadMidiTrack.load()));
    return res;
}

void AudioEngine::resolveMpcPadPerformanceParams(int physicalPadIndex,
                                                 float rawVelocity,
                                                 int& outSourcePadIndex,
                                                 int& outResolvedMidiNote,
                                                 float& outEffectiveVelocity,
                                                 MpcVoiceOverride& outVoiceOverride,
                                                 bool& outUseSixteenLevelVelocity) const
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

    const auto cfg = mpcPadSampler.getPadConfig(outSourcePadIndex);
    const bool hasCustomSample = mpcPadSampler.hasCustomSample(outSourcePadIndex);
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
                                          bool chokeSamplerVoices)
{
    if (triggeredSourcePad < 0 || triggeredSourcePad >= MpcPadSampler::numPads)
        return;

    // Cross-choke TrackNote -> WAV only when MpcPadSampler did not just start a voice itself
    // (startVoiceLocked() already chokes prior matching sampler voices BEFORE allocating the new voice).
    if (chokeSamplerVoices)
        mpcPadSampler.chokeMatchingPads(triggeredSourcePad);

    const auto srcCfg = mpcPadSampler.getPadConfig(triggeredSourcePad);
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
        if (mg > 0 && mpcPadSampler.getPadConfig(otherSourcePad).muteGroup == mg)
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
                                   useSixteenLevelVel);

    const int targetTrack = (fallbackAudioTrackIndex >= 0)
        ? fallbackAudioTrackIndex
        : juce::jmax(0, mpcPadMidiTrack.load());

    if (isMpcPadMutedForTrack(targetTrack, sourcePad))
        return;

    mpcController.setPadHitFlash(padIndex, effectiveVel, true);

    const bool hasCustomSample = mpcPadSampler.hasCustomSample(sourcePad);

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
        return;
    }

    if (mpcPadSampler.triggerPad(sourcePad, effectiveVel, voiceOverride))
    {
        const juce::ScopedLock sl(tracksLock);
        // startVoiceLocked() already choked prior matching sampler voices BEFORE starting this voice;
        // pass chokeSamplerVoices=false so we only cross-choke Track synth notes and never choke ourselves!
        chokeMpcTrackPadsLocked(sourcePad, padIndex, 0, false);
        activeMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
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
        chokeMpcTrackPadsLocked(sourcePad, padIndex);
        if (targetTrack >= 0 && targetTrack < (int)tracks.size() && tracks[(size_t)targetTrack] != nullptr)
        {
            const int prevTrack = activeMpcPadTrackIndices[(size_t)padIndex];
            const int prevNote = activeMpcPadTrackNotes[(size_t)padIndex];
            if (prevTrack >= 0 && prevTrack < (int)tracks.size() && prevNote >= 0 && tracks[(size_t)prevTrack] != nullptr)
                tracks[(size_t)prevTrack]->noteOff(prevNote);

            tracks[(size_t)targetTrack]->noteOn(resolvedNote, effectiveVel);
            activeMpcPadSourceIndices[(size_t)padIndex] = sourcePad;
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
        });
    }
}

void AudioEngine::releaseMpcPad(int padIndex, int /*fallbackAudioTrackIndex*/)
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    mpcNoteRepeatEngine.notePadReleased(padIndex);
    mpcController.setPadHitFlash(padIndex, 0.0f, false);

    int releaseSourcePad = mpcSixteenLevelEnabled.load()
        ? juce::jlimit(0, MpcPadSampler::numPads - 1, mpcSixteenLevelPadIndex.load())
        : padIndex;
    {
        const juce::ScopedLock sl(tracksLock);
        if (activeMpcPadSourceIndices[(size_t)padIndex] >= 0)
            releaseSourcePad = activeMpcPadSourceIndices[(size_t)padIndex];

        const int heldTrack = activeMpcPadTrackIndices[(size_t)padIndex];
        const int heldNote = activeMpcPadTrackNotes[(size_t)padIndex];
        if (heldTrack >= 0 && heldTrack < (int)tracks.size() && heldNote >= 0 && tracks[(size_t)heldTrack] != nullptr)
            tracks[(size_t)heldTrack]->noteOff(heldNote);

        activeMpcPadTrackIndices[(size_t)padIndex] = -1;
        activeMpcPadTrackNotes[(size_t)padIndex] = -1;
        activeMpcPadSourceIndices[(size_t)padIndex] = -1;
    }

    mpcPadSampler.releasePad(releaseSourcePad);
}

void AudioEngine::setMpcPadMuted(int padIndex, bool muted)
{
    setMpcPadMutedForTrack(mpcPadMidiTrack.load(), padIndex, muted);
}

void AudioEngine::setMpcPadMutedForTrack(int trackIndex, int padIndex, bool muted)
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    const int tIdx = juce::jlimit(0, 15, trackIndex);
    const uint16_t bit = static_cast<uint16_t>(1u << padIndex);
    if (muted)
        perTrackPadMuteMasks[(size_t)tIdx].fetch_or(bit, std::memory_order_relaxed);
    else
        perTrackPadMuteMasks[(size_t)tIdx].fetch_and(static_cast<uint16_t>(~bit), std::memory_order_relaxed);

    // Clear any legacy global sampler mute flag on unmute so per-track mask stays authoritative
    if (!muted && mpcPadSampler.isPadMuted(padIndex))
        mpcPadSampler.setPadMuted(padIndex, false);

    if (muted)
    {
        mpcNoteRepeatEngine.notePadReleased(padIndex);
        mpcPadSampler.chokePadVoices(padIndex);
        const int padNote = mpcPadSampler.getPadConfig(padIndex).midiNote;
        const juce::ScopedLock sl(tracksLock);
        if (tIdx >= 0 && tIdx < (int)tracks.size() && tracks[(size_t)tIdx] != nullptr)
            tracks[(size_t)tIdx]->chokeNote(padNote);
    }
}

bool AudioEngine::isMpcPadMutedForTrack(int trackIndex, int padIndex) const
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return false;
    const int tIdx = juce::jlimit(0, 15, trackIndex);
    const uint16_t bit = static_cast<uint16_t>(1u << padIndex);
    if ((perTrackPadMuteMasks[(size_t)tIdx].load(std::memory_order_relaxed) & bit) != 0)
        return true;
    return mpcPadSampler.isPadMuted(padIndex);
}

bool AudioEngine::isMpcMidiNoteMutedForTrack(int trackIndex, int midiNote) const
{
    const int tIdx = juce::jlimit(0, 15, trackIndex);
    const uint16_t mask = perTrackPadMuteMasks[(size_t)tIdx].load(std::memory_order_relaxed);
    bool foundMuted = false;
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        const auto cfg = mpcPadSampler.getPadConfig(i);
        if (cfg.midiNote != midiNote)
            continue;
        const bool muted = ((mask & static_cast<uint16_t>(1u << i)) != 0) || cfg.padMuted;
        if (!muted && mpcPadSampler.hasCustomSample(i))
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
    const int activeTrack = juce::jlimit(0, 15, mpcPadMidiTrack.load());
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        const auto cfg = mpcPadSampler.getPadConfig(i);
        state.padSourceTypes[(size_t)i] = cfg.sourceType;
        state.padHasCustomSample[(size_t)i] = mpcPadSampler.hasCustomSample(i);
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
    mpcPadSampler.allNotesOff();
    {
        const juce::ScopedLock sl(tracksLock);
        activeMpcPadTrackNotes.fill(-1);
        activeMpcPadTrackIndices.fill(-1);
        activeMpcPadSourceIndices.fill(-1);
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

bool AudioEngine::loadTrackInstrument(int trackIndex, const juce::String& instrumentId)
{
    if (auto* track = getTrack(trackIndex))
    {
        if (instrumentId == "mpc_pads")
        {
            track->setMpcSampleTrack(true);
            if (mpcPadPlaybackTrack.load() < 0 && mpcPadSampler.hasAnyCustomSamples())
                mpcPadPlaybackTrack.store(trackIndex);
            return true;
        }
        if (instrumentId.isEmpty() || instrumentId == "default_sine")
        {
            track->resetToDefaultSynth();
            return true;
        }
        return track->loadInstrumentById(instrumentId, expansionLoader, formatManager);
    }
    return false;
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

bool AudioEngine::restoreTrackGmInstrument(int trackIndex)
{
    if (!ensureDefaultGmSoundFontLoaded())
    {
        if (auto* track = getTrack(trackIndex))
            track->resetToDefaultSynth();
        return false;
    }

    const juce::ScopedLock sl(tracksLock);
    const juce::ScopedLock sfSl(defaultGmSf2Lock);
    if (trackIndex < 0 || trackIndex >= (int)tracks.size() || !tracks[(size_t)trackIndex])
        return false;

    const int prog = midiPlayer.getInitialChannelProgram(trackIndex);
    const int bank = midiPlayer.getInitialChannelBank(trackIndex);
    return tracks[(size_t)trackIndex]->loadSharedSF2(*defaultGmSf2, bank, prog >= 0 ? prog : 0);
}

void AudioEngine::setTrackDefaultSynthWaveform(int trackIndex, DefaultSynthWaveform waveform)
{
    if (auto* track = getTrack(trackIndex))
        track->setDefaultSynthWaveform(waveform);
}

void AudioEngine::setTrackDefaultSynthParam(int trackIndex, DefaultSynthParam param, float value)
{
    if (auto* track = getTrack(trackIndex))
        track->setDefaultSynthParam(param, value);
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
