/*
  ==============================================================================

    SamplerInstrument.cpp
    
    Implementation of multi-sample instrument with key zones.

  ==============================================================================
*/

#include "SamplerInstrument.h"
#include <cmath>
#include <vector>

namespace mmg
{

//==============================================================================
// ZonedSamplerSound
//==============================================================================

ZonedSamplerSound::ZonedSamplerSound(const juce::String& soundName,
                                     juce::AudioFormatReader& source,
                                     const juce::BigInteger& notes,
                                     int midiNoteForNormalPitch,
                                     double attackTimeSecs,
                                     double releaseTimeSecs,
                                     double maxSampleLengthSecs,
                                     bool isChromaticZone)
    : name(soundName),
      sourceSampleRate(source.sampleRate > 0.0 ? source.sampleRate : 44100.0),
      isChromatic(isChromaticZone),
      midiNotes(notes),
      midiRootNote(juce::jlimit(0, 127, midiNoteForNormalPitch))
{
    // Calculate sample length
    const int numSamples = (int)juce::jmax<juce::int64>(
        0,
        juce::jmin((juce::int64)source.lengthInSamples,
                   (juce::int64)(maxSampleLengthSecs * sourceSampleRate)));
    
    length = numSamples;
    
    // Read audio data with zeroed interpolation guard samples at the tail
    const int numChannels = juce::jlimit(1, 2, (int)source.numChannels);
    data = std::make_unique<juce::AudioBuffer<float>>(numChannels, numSamples + 4);
    data->clear();
    
    if (numSamples > 0)
        source.read(data.get(), 0, numSamples, 0, true, true);
    
    // Set ADSR parameters
    adsrParams.attack = (float)attackTimeSecs;
    adsrParams.decay = 0.0f;
    adsrParams.sustain = 1.0f;
    adsrParams.release = (float)releaseTimeSecs;
}

ZonedSamplerSound::~ZonedSamplerSound() {}

void ZonedSamplerSound::setEnvelopeParameters(const juce::ADSR::Parameters& params)
{
    adsrParams = params;
}

bool ZonedSamplerSound::appliesToNote(int midiNoteNumber)
{
    return midiNotes[midiNoteNumber];
}

bool ZonedSamplerSound::appliesToChannel(int /*midiChannel*/)
{
    return true;
}

//==============================================================================
// ZonedSamplerVoice
//==============================================================================

ZonedSamplerVoice::ZonedSamplerVoice() {}
ZonedSamplerVoice::~ZonedSamplerVoice() {}

bool ZonedSamplerVoice::canPlaySound(juce::SynthesiserSound* sound)
{
    return dynamic_cast<const ZonedSamplerSound*>(sound) != nullptr;
}

void ZonedSamplerVoice::startNote(int midiNoteNumber, float velocity,
                                  juce::SynthesiserSound* s,
                                  int /*currentPitchWheelPosition*/)
{
    if (auto* sound = dynamic_cast<const ZonedSamplerSound*>(s))
    {
        // Non-chromatic drums always play at exact unity pitch (adjusted only for source/playback sample rate).
        // Chromatic keygroups pitch-shift relative to midiRootNote.
        const double playbackSr = getSampleRate() > 0.0 ? getSampleRate() : 44100.0;
        const double sourceSr = sound->sourceSampleRate > 0.0 ? sound->sourceSampleRate : playbackSr;
        
        if (!sound->isChromatic)
        {
            pitchRatio = sourceSr / playbackSr;
        }
        else
        {
            pitchRatio = std::pow(2.0, (midiNoteNumber - sound->midiRootNote) / 12.0)
                         * (sourceSr / playbackSr);
        }
        
        sourceSamplePosition = 0.0;
        
        // Clean velocity-sensitive gain with polyphonic multi-track headroom.
        // Normalized WAV expansion samples already peak near 0 dBFS, so a +12 dB
        // boost would clip single notes and distort the entire mix.
        const float clampedVel = juce::jlimit(0.0f, 1.0f, velocity);
        const float velocityCurve = std::pow(clampedVel, 0.85f);
        constexpr float headroomGain = 0.65f;
        lgain = velocityCurve * headroomGain;
        rgain = velocityCurve * headroomGain;
        
        // Setup and trigger envelope
        adsr.setParameters(sound->adsrParams);
        adsr.setSampleRate(getSampleRate());
        adsr.noteOn();
    }
    else
    {
        jassertfalse; // this shouldn't happen
    }
}

void ZonedSamplerVoice::stopNote(float /*velocity*/, bool allowTailOff)
{
    if (allowTailOff)
    {
        adsr.noteOff();
    }
    else
    {
        clearCurrentNote();
        adsr.reset();
    }
}

void ZonedSamplerVoice::pitchWheelMoved(int /*newPitchWheelValue*/) {}
void ZonedSamplerVoice::controllerMoved(int /*controllerNumber*/, int /*newControllerValue*/) {}

void ZonedSamplerVoice::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                         int startSample, int numSamples)
{
    if (auto* playingSound = dynamic_cast<ZonedSamplerSound*>(getCurrentlyPlayingSound().get()))
    {
        auto* data = playingSound->getAudioData();
        const float* const inL = data->getReadPointer(0);
        const float* const inR = data->getNumChannels() > 1 ? data->getReadPointer(1) : nullptr;
        
        float* outL = outputBuffer.getWritePointer(0, startSample);
        float* outR = outputBuffer.getNumChannels() > 1 ? outputBuffer.getWritePointer(1, startSample) : nullptr;
        
        while (--numSamples >= 0)
        {
            if (playingSound->length <= 0 || sourceSamplePosition >= playingSound->length)
            {
                stopNote(0.0f, false);
                break;
            }

            auto pos = (int)sourceSamplePosition;
            auto alpha = (float)(sourceSamplePosition - pos);
            auto invAlpha = 1.0f - alpha;
            
            // Simple linear interpolation
            float l = (inL[pos] * invAlpha + inL[pos + 1] * alpha);
            float r = (inR != nullptr) ? (inR[pos] * invAlpha + inR[pos + 1] * alpha) : l;
            
            // Apply envelope
            auto envelopeValue = adsr.getNextSample();
            
            l *= lgain * envelopeValue;
            r *= rgain * envelopeValue;
            
            if (outR != nullptr)
            {
                *outL++ += l;
                *outR++ += r;
            }
            else
            {
                *outL++ += (l + r) * 0.5f;
            }
            
            sourceSamplePosition += pitchRatio;
            
            // Check if we've reached the end of the sample
            if (sourceSamplePosition >= playingSound->length)
            {
                stopNote(0.0f, false);
                break;
            }
        }
        
        // Check if envelope has finished
        if (!adsr.isActive())
            clearCurrentNote();
    }
}

//==============================================================================
// SamplerInstrument
//==============================================================================

SamplerInstrument::SamplerInstrument()
{
    // Default ADSR
    adsrParams.attack = 0.001f;
    adsrParams.decay = 0.0f;
    adsrParams.sustain = 1.0f;
    adsrParams.release = 0.1f;
    
    setupVoices(polyphony);
}

SamplerInstrument::~SamplerInstrument()
{
    clear();
}

bool SamplerInstrument::loadFromDefinition(const InstrumentDefinition& definition,
                                           juce::AudioFormatManager& formatManager)
{
    DBG("SamplerInstrument::loadFromDefinition - " << definition.name 
        << " (" << definition.zones.size() << " zones)");
    
    // Stage ADSR and decode all sample zones into a temporary list FIRST.
    // Never clear existing working sounds until at least one valid zone is decoded.
    juce::ADSR::Parameters stagedAdsr;
    stagedAdsr.attack = definition.attack;
    stagedAdsr.decay = definition.decay;
    stagedAdsr.sustain = definition.sustain;
    stagedAdsr.release = definition.release;

    std::vector<juce::SynthesiserSound::Ptr> stagedSounds;
    stagedSounds.reserve(definition.zones.size());
    int failedZones = 0;
    
    for (const auto& zone : definition.zones)
    {
        if (!zone.sampleFile.existsAsFile())
        {
            failedZones++;
            continue;
        }
        
        std::unique_ptr<juce::AudioFormatReader> reader(
            formatManager.createReaderFor(zone.sampleFile));
        
        if (!reader || reader->lengthInSamples <= 0 || reader->numChannels == 0 || reader->sampleRate <= 0.0)
        {
            failedZones++;
            continue;
        }
        
        // Create note range for this zone
        const int clampedLow = juce::jlimit(0, 127, zone.lowNote);
        const int clampedHigh = juce::jlimit(clampedLow, 127, zone.highNote);

        juce::BigInteger midiNotes;
        midiNotes.setRange(clampedLow, clampedHigh - clampedLow + 1, true);
        
        // Create sound with zone parameters (preserving isChromatic and reader->sampleRate)
        juce::ReferenceCountedObjectPtr<ZonedSamplerSound> sound(
            new ZonedSamplerSound(zone.sampleName,
                                  *reader,
                                  midiNotes,
                                  zone.rootNote,
                                  stagedAdsr.attack,
                                  stagedAdsr.release,
                                  10.0, // Max 10 second samples
                                  definition.isChromatic));

        if (sound->getAudioData() == nullptr || sound->getAudioData()->getNumSamples() <= 0)
        {
            failedZones++;
            continue;
        }
        
        sound->setEnvelopeParameters(stagedAdsr);
        stagedSounds.emplace_back(sound.get());
    }
    
    const int stagedLoadedZones = (int)stagedSounds.size();
    if (stagedLoadedZones <= 0)
    {
        DBG("SamplerInstrument: " << definition.name
            << " - staging failed (0/" << definition.zones.size()
            << " zones decoded, " << failedZones << " failed); prior state preserved");
        return false;
    }

    // Commit transactionally only after stagedLoadedZones > 0
    clear();

    instrumentId = definition.id;
    instrumentName = definition.name;
    adsrParams = stagedAdsr;
    setPolyphony(definition.polyphony);

    for (const auto& sound : stagedSounds)
        synth.addSound(sound);

    loaded = true;
    
    DBG("SamplerInstrument: " << instrumentName << " - loaded " << stagedLoadedZones 
        << "/" << definition.zones.size() << " zones");
    
    return true;
}

void SamplerInstrument::clear()
{
    synth.clearSounds();
    loaded = false;
    instrumentId.clear();
    instrumentName.clear();
}

void SamplerInstrument::prepareToPlay(double sampleRate, int /*samplesPerBlock*/)
{
    synth.setCurrentPlaybackSampleRate(sampleRate);
}

void SamplerInstrument::releaseResources()
{
    // Nothing specific needed
}

void SamplerInstrument::renderNextBlock(juce::AudioBuffer<float>& buffer,
                                        juce::MidiBuffer& midiMessages,
                                        int startSample, int numSamples)
{
    synth.renderNextBlock(buffer, midiMessages, startSample, numSamples);
    
    // Apply volume
    if (volume != 1.0f)
    {
        buffer.applyGain(startSample, numSamples, volume);
    }
    
    // Apply pan if stereo
    if (buffer.getNumChannels() >= 2 && pan != 0.5f)
    {
        float leftGain = (pan <= 0.5f) ? 1.0f : 2.0f * (1.0f - pan);
        float rightGain = (pan >= 0.5f) ? 1.0f : 2.0f * pan;
        
        buffer.applyGain(0, startSample, numSamples, leftGain);
        buffer.applyGain(1, startSample, numSamples, rightGain);
    }
}

void SamplerInstrument::noteOn(int channel, int midiNoteNumber, float velocity)
{
    synth.noteOn(channel, midiNoteNumber, velocity);
}

void SamplerInstrument::noteOff(int channel, int midiNoteNumber, float velocity, bool allowTailOff)
{
    synth.noteOff(channel, midiNoteNumber, velocity, allowTailOff);
}

void SamplerInstrument::allNotesOff(int channel, bool allowTailOff)
{
    synth.allNotesOff(channel, allowTailOff);
}

void SamplerInstrument::setPolyphony(int numVoices)
{
    if (numVoices != polyphony && numVoices > 0)
    {
        polyphony = numVoices;
        setupVoices(polyphony);
    }
}

void SamplerInstrument::setupVoices(int numVoices)
{
    synth.clearVoices();
    
    for (int i = 0; i < numVoices; ++i)
        synth.addVoice(new ZonedSamplerVoice());
}

} // namespace mmg
