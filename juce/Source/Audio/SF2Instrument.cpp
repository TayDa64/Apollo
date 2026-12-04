/*
  ==============================================================================

    SF2Instrument.cpp
    
    Implementation of SF2 instrument using TinySoundFont.

  ==============================================================================
*/

// Include TSF implementation in this translation unit only
#define TSF_IMPLEMENTATION
#include "External/tsf.h"

#include "SF2Instrument.h"
#include <cmath>

namespace mmg
{

namespace
{
// Protects TinySoundFont's shared refCount in tsf_copy() / tsf_close().
juce::CriticalSection& getTsfRefCountLock()
{
    static juce::CriticalSection sharedLock;
    return sharedLock;
}
} // namespace

//==============================================================================
SF2Instrument::SF2Instrument()
{
    renderBuffer.resize(kDefaultPreallocatedFrames * 2, 0.0f);
}

SF2Instrument::~SF2Instrument()
{
    unload();
}

void SF2Instrument::initializeChannelStateLocked()
{
    if (soundFont == nullptr)
        return;

    // Pre-allocate TSF channel 0 off the audio thread so subsequent audio-thread
    // pitchwheel/CC calls never invoke malloc/realloc inside tsf_channel_init().
    tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset);
    resetChannelStateInPlaceLocked();
}

void SF2Instrument::resetChannelStateInPlaceLocked() noexcept
{
    expressiveReadIdx.store(expressiveWriteIdx.load(std::memory_order_acquire), std::memory_order_release);

    if (soundFont != nullptr && soundFont->channels != nullptr)
    {
        tsf_channel_midi_control(soundFont, kDefaultChannel, 121, 0);
        tsf_channel_set_sustain(soundFont, kDefaultChannel, 0);
        tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, 8192);
        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, 2.0f);
        tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset);
    }

    pitchWheelAtomic.store(8192, std::memory_order_relaxed);
    pitchRangeAtomic.store(2.0f, std::memory_order_relaxed);
    modWheelAtomic.store(0, std::memory_order_relaxed);
    expressionAtomic.store(127, std::memory_order_relaxed);
    sustainActiveAtomic.store(false, std::memory_order_relaxed);
    portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
    portamentoTimeAtomic.store(0, std::memory_order_relaxed);
    rpnMsbAtomic.store(127, std::memory_order_relaxed);
    rpnLsbAtomic.store(127, std::memory_order_relaxed);
    rpnDataMsbAtomic.store(2, std::memory_order_relaxed);
    rpnDataLsbAtomic.store(0, std::memory_order_relaxed);

    activeModWheel = 0;
    activePortamentoEnabled = false;
    activePortamentoTime = 0;
    lastMidiNote = -1;
    portamentoOffsetSemitones = 0.0f;
    vibratoPhase = 0.0;
    baseTuningSemitones = 0.0f;
    tuningModApplied = false;
    audioRpnMsb = 127;
    audioRpnLsb = 127;
    audioRpnDataMsb = 2;
    audioRpnDataLsb = 0;
}

void SF2Instrument::enqueueExpressiveEvent(ExpressiveEventKind kind, int value1, int value2) noexcept
{
    const uint32_t w = expressiveWriteIdx.load(std::memory_order_relaxed);
    const uint32_t nextW = (w + 1u) & kExpressiveQueueMask;
    if (nextW == expressiveReadIdx.load(std::memory_order_acquire))
        return;

    expressiveQueue[w] = ExpressiveEvent { kind, value1, value2 };
    expressiveWriteIdx.store(nextW, std::memory_order_release);
}

void SF2Instrument::drainExpressiveEventsLocked() noexcept
{
    uint32_t r = expressiveReadIdx.load(std::memory_order_relaxed);
    const uint32_t w = expressiveWriteIdx.load(std::memory_order_acquire);
    while (r != w)
    {
        const ExpressiveEvent ev = expressiveQueue[r];
        r = (r + 1u) & kExpressiveQueueMask;
        expressiveReadIdx.store(r, std::memory_order_release);
        if (soundFont != nullptr && soundFont->channels != nullptr)
            applyExpressiveEventLocked(ev);
    }
}

void SF2Instrument::applyExpressiveEventLocked(const ExpressiveEvent& ev) noexcept
{
    if (soundFont == nullptr || soundFont->channels == nullptr)
        return;

    switch (ev.kind)
    {
        case ExpressiveEventKind::PitchWheel:
        {
            const int pw = juce::jlimit(0, 16383, ev.value1);
            tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, pw);
            break;
        }
        case ExpressiveEventKind::PitchRangeCents:
        {
            const float semitones = juce::jlimit(0.0f, 24.0f, static_cast<float>(ev.value1) * 0.01f);
            tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
            break;
        }
        case ExpressiveEventKind::ControlChange:
        {
            const int cc = juce::jlimit(0, 127, ev.value1);
            const int val = juce::jlimit(0, 127, ev.value2);
            switch (cc)
            {
                case 1: // Modulation Wheel (Vibrato)
                    activeModWheel = val;
                    if (activeModWheel == 0 && std::abs(portamentoOffsetSemitones) <= 0.0005f && tuningModApplied)
                    {
                        tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
                        tuningModApplied = false;
                    }
                    break;

                case 5: // Portamento Time
                    activePortamentoTime = val;
                    break;

                case 65: // Portamento On/Off
                    activePortamentoEnabled = (val >= 64);
                    if (!activePortamentoEnabled && std::abs(portamentoOffsetSemitones) > 0.0005f)
                    {
                        portamentoOffsetSemitones = 0.0f;
                        if (activeModWheel == 0)
                        {
                            tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
                            tuningModApplied = false;
                        }
                    }
                    break;

                case 101: // RPN MSB
                    audioRpnMsb = val;
                    tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 100: // RPN LSB
                    audioRpnLsb = val;
                    tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 98: // NRPN LSB
                case 99: // NRPN MSB
                    audioRpnMsb = 127;
                    audioRpnLsb = 127;
                    tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 6: // Data Entry MSB
                    if (audioRpnMsb == 0 && audioRpnLsb == 0)
                    {
                        audioRpnDataMsb = val;
                        audioRpnDataLsb = 0;
                        const float semitones = juce::jlimit(0.0f, 24.0f, static_cast<float>(val));
                        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
                    }
                    else
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                        if (audioRpnMsb == 0 && (audioRpnLsb == 1 || audioRpnLsb == 2))
                            baseTuningSemitones = tsf_channel_get_tuning(soundFont, kDefaultChannel);
                    }
                    break;

                case 38: // Data Entry LSB
                    if (audioRpnMsb == 0 && audioRpnLsb == 0)
                    {
                        audioRpnDataLsb = val;
                        const float semitones = juce::jlimit(
                            0.0f, 24.0f,
                            static_cast<float>(audioRpnDataMsb) + 0.01f * static_cast<float>(val));
                        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
                    }
                    else
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                        if (audioRpnMsb == 0 && audioRpnLsb == 1)
                            baseTuningSemitones = tsf_channel_get_tuning(soundFont, kDefaultChannel);
                    }
                    break;

                case 121: // Reset All Controllers
                    tsf_channel_midi_control(soundFont, kDefaultChannel, 121, 0);
                    tsf_channel_set_sustain(soundFont, kDefaultChannel, 0);
                    tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, 8192);
                    tsf_channel_set_pitchrange(soundFont, kDefaultChannel, 2.0f);
                    activeModWheel = 0;
                    activePortamentoEnabled = false;
                    activePortamentoTime = 0;
                    portamentoOffsetSemitones = 0.0f;
                    vibratoPhase = 0.0;
                    baseTuningSemitones = 0.0f;
                    tuningModApplied = false;
                    lastMidiNote = -1;
                    audioRpnMsb = 127;
                    audioRpnLsb = 127;
                    audioRpnDataMsb = 2;
                    audioRpnDataLsb = 0;
                    break;

                case 0:  // Bank Select MSB (managed by MidiPlayer / handleProgramChange)
                case 32: // Bank Select LSB
                    break;

                default:
                    // Handles CC11/CC43 Expression, CC64 Sustain, CC7/CC39 Volume,
                    // CC10/CC42 Pan, CC120 All Sound Off, CC123 All Notes Off.
                    tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;
            }
            break;
        }
    }
}

//==============================================================================
// Loading
//==============================================================================

bool SF2Instrument::load(const juce::File& sf2File)
{
    unload();
    
    if (!sf2File.existsAsFile())
    {
        DBG("SF2Instrument: File not found: " << sf2File.getFullPathName());
        return false;
    }
    
    const juce::ScopedLock sl(lock);
    
    // Load the soundfont
    soundFont = tsf_load_filename(sf2File.getFullPathName().toRawUTF8());
    
    if (soundFont == nullptr)
    {
        DBG("SF2Instrument: Failed to load: " << sf2File.getFullPathName());
        return false;
    }
    
    filePath = sf2File.getFullPathName();
    
    // Configure output with clean multi-track headroom (-6 dB) to prevent polyphonic clipping
    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED, 
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    initializeChannelStateLocked();
    
    DBG("SF2Instrument: Loaded " << sf2File.getFileName() 
        << " with " << getNumPresets() << " presets");
    
    return true;
}

bool SF2Instrument::loadFromMemory(const void* data, int size)
{
    unload();
    
    const juce::ScopedLock sl(lock);
    
    soundFont = tsf_load_memory(data, size);
    
    if (soundFont == nullptr)
    {
        DBG("SF2Instrument: Failed to load from memory");
        return false;
    }
    
    filePath = "<memory>";
    
    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    initializeChannelStateLocked();
    
    return true;
}

bool SF2Instrument::loadFromShared(const SF2Instrument& source)
{
    if (&source == this)
        return isLoaded();

    unload();

    const juce::ScopedLock sl(lock);
    const juce::ScopedLock refSl(getTsfRefCountLock());

    if (source.soundFont == nullptr)
        return false;

    soundFont = tsf_copy(source.soundFont);
    if (soundFont == nullptr)
        return false;

    filePath = source.filePath;
    activePreset = 0;

    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    initializeChannelStateLocked();

    return true;
}

void SF2Instrument::unload()
{
    const juce::ScopedLock sl(lock);
    
    if (soundFont != nullptr)
    {
        const juce::ScopedLock refSl(getTsfRefCountLock());
        tsf_close(soundFont);
        soundFont = nullptr;
    }
    
    filePath.clear();
    activePreset = 0;
    resetChannelStateInPlaceLocked();
}

//==============================================================================
// Preset Information
//==============================================================================

int SF2Instrument::getNumPresets() const
{
    if (soundFont == nullptr)
        return 0;
    return tsf_get_presetcount(soundFont);
}

SF2PresetInfo SF2Instrument::getPresetInfo(int index) const
{
    SF2PresetInfo info;
    info.index = index;
    info.bank = 0;
    info.presetNumber = index;
    
    if (soundFont != nullptr && index >= 0 && index < getNumPresets())
    {
        info.name = juce::String(tsf_get_presetname(soundFont, index));
        // TSF doesn't expose bank/preset number directly, use index
    }
    
    return info;
}

std::vector<SF2PresetInfo> SF2Instrument::getAllPresets() const
{
    std::vector<SF2PresetInfo> presets;
    int count = getNumPresets();
    presets.reserve(count);
    
    for (int i = 0; i < count; ++i)
    {
        presets.push_back(getPresetInfo(i));
    }
    
    return presets;
}

int SF2Instrument::findPreset(int bank, int presetNumber) const
{
    if (soundFont == nullptr)
        return -1;
    return tsf_get_presetindex(soundFont, bank, presetNumber);
}

void SF2Instrument::setActivePreset(int presetIndex)
{
    const juce::ScopedLock sl(lock);

    if (presetIndex >= 0 && presetIndex < getNumPresets())
    {
        activePreset = presetIndex;
        if (soundFont != nullptr && soundFont->channels != nullptr)
            tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset);
        lastMidiNote = -1;
        portamentoOffsetSemitones = 0.0f;
    }
}

//==============================================================================
// Playback
//==============================================================================

void SF2Instrument::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock sl(lock);

    if (sampleRate > 0.0)
        currentSampleRate = sampleRate;
    if (samplesPerBlock > 0)
        currentBufferSize = samplesPerBlock;
    
    // Pre-allocate render buffer for interleaved stereo under lock so audio thread never allocates
    const size_t targetFrames = static_cast<size_t>(
        juce::jmax(currentBufferSize, static_cast<int>(kDefaultPreallocatedFrames)));
    if (renderBuffer.size() < targetFrames * 2)
        renderBuffer.resize(targetFrames * 2, 0.0f);
    
    if (soundFont != nullptr)
    {
        tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                       static_cast<int>(currentSampleRate), globalVolumeDb);
        if (soundFont->channels == nullptr)
            initializeChannelStateLocked();
    }
}

void SF2Instrument::setSampleRate(double sampleRate)
{
    const juce::ScopedLock sl(lock);

    if (sampleRate > 0.0)
        currentSampleRate = sampleRate;
    
    if (soundFont != nullptr)
    {
        tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                       static_cast<int>(currentSampleRate), globalVolumeDb);
    }
}

void SF2Instrument::releaseResources()
{
    const juce::ScopedLock sl(lock);
    renderBuffer.clear();
    renderBuffer.shrink_to_fit();
}

void SF2Instrument::noteOn(int channel, int midiNoteNumber, float velocity)
{
    const juce::ScopedTryLock sl(lock);
    
    if (!sl.isLocked() || soundFont == nullptr)
        return;

    drainExpressiveEventsLocked();
    
    // If channel is -1, use channel 0 with the active preset so TSF applies pitchwheel & CCs
    if (channel < 0)
    {
        if (soundFont->channels != nullptr)
        {
            if (activePortamentoEnabled && activePortamentoTime > 0
                && lastMidiNote >= 0 && lastMidiNote != midiNoteNumber)
            {
                portamentoOffsetSemitones = juce::jlimit(
                    -24.0f, 24.0f, static_cast<float>(lastMidiNote - midiNoteNumber));
                tsf_channel_set_tuning(soundFont, kDefaultChannel,
                                       baseTuningSemitones + portamentoOffsetSemitones);
                tuningModApplied = true;
            }
            lastMidiNote = midiNoteNumber;
            tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset);
            tsf_channel_note_on(soundFont, kDefaultChannel, midiNoteNumber, velocity);
        }
        else
        {
            tsf_note_on(soundFont, activePreset, midiNoteNumber, velocity);
        }
    }
    else
    {
        // Use channel as preset index (common for GM compatibility)
        tsf_note_on(soundFont, channel, midiNoteNumber, velocity);
    }
}

void SF2Instrument::noteOn(int midiNoteNumber, float velocity)
{
    noteOn(-1, midiNoteNumber, velocity);
}

void SF2Instrument::noteOff(int channel, int midiNoteNumber)
{
    const juce::ScopedTryLock sl(lock);
    
    if (!sl.isLocked() || soundFont == nullptr)
        return;

    drainExpressiveEventsLocked();
    
    if (channel < 0)
    {
        if (soundFont->channels != nullptr)
            tsf_channel_note_off(soundFont, kDefaultChannel, midiNoteNumber);
        else
            tsf_note_off(soundFont, activePreset, midiNoteNumber);
    }
    else
    {
        tsf_note_off(soundFont, channel, midiNoteNumber);
    }
}

void SF2Instrument::noteOff(int midiNoteNumber)
{
    noteOff(-1, midiNoteNumber);
}

void SF2Instrument::chokeNote(int channel, int midiNoteNumber)
{
    const juce::ScopedTryLock sl(lock);

    if (!sl.isLocked() || soundFont == nullptr || soundFont->voices == nullptr)
        return;

    drainExpressiveEventsLocked();

    const int targetPreset = (channel < 0) ? activePreset : channel;
    struct tsf_voice* v = soundFont->voices;
    struct tsf_voice* vEnd = v + soundFont->voiceNum;
    for (; v != vEnd; ++v)
    {
        if (v->playingPreset == targetPreset && v->playingKey == midiNoteNumber)
            tsf_voice_endquick(soundFont, v);
    }
}

void SF2Instrument::chokeNote(int midiNoteNumber)
{
    chokeNote(-1, midiNoteNumber);
}

void SF2Instrument::allNotesOff()
{
    const juce::ScopedLock sl(lock);
    
    if (soundFont != nullptr)
    {
        // End active voices cleanly without calling tsf_reset() (which frees soundFont->channels).
        if (soundFont->voices != nullptr)
        {
            struct tsf_voice* v = soundFont->voices;
            struct tsf_voice* vEnd = v + soundFont->voiceNum;
            for (; v != vEnd; ++v)
            {
                if (v->playingPreset != -1 && (v->ampenv.segment < TSF_SEGMENT_RELEASE || v->ampenv.parameters.release))
                    tsf_voice_endquick(soundFont, v);
            }
        }
        resetChannelStateInPlaceLocked();
    }
    else
    {
        resetChannelStateInPlaceLocked();
    }
}

void SF2Instrument::setPitchWheel(int pitchWheelValue) noexcept
{
    const int clamped = juce::jlimit(0, 16383, pitchWheelValue);
    pitchWheelAtomic.store(clamped, std::memory_order_relaxed);
    enqueueExpressiveEvent(ExpressiveEventKind::PitchWheel, clamped, 0);
}

void SF2Instrument::setPitchRange(float semitones) noexcept
{
    const float clamped = juce::jlimit(0.0f, 24.0f, semitones);
    pitchRangeAtomic.store(clamped, std::memory_order_relaxed);
    const int cents = static_cast<int>(std::lround(clamped * 100.0f));
    enqueueExpressiveEvent(ExpressiveEventKind::PitchRangeCents, cents, 0);
}

void SF2Instrument::handleMidiControlChange(int controllerNumber, int controllerValue) noexcept
{
    const int cc = juce::jlimit(0, 127, controllerNumber);
    const int val = juce::jlimit(0, 127, controllerValue);

    switch (cc)
    {
        case 1:
            modWheelAtomic.store(val, std::memory_order_relaxed);
            break;
        case 5:
            portamentoTimeAtomic.store(val, std::memory_order_relaxed);
            break;
        case 11:
            expressionAtomic.store(val, std::memory_order_relaxed);
            break;
        case 64:
            sustainActiveAtomic.store(val >= 64, std::memory_order_relaxed);
            break;
        case 65:
            portamentoEnabledAtomic.store(val >= 64, std::memory_order_relaxed);
            break;
        case 101:
            rpnMsbAtomic.store(val, std::memory_order_relaxed);
            break;
        case 100:
            rpnLsbAtomic.store(val, std::memory_order_relaxed);
            break;
        case 98:
        case 99:
            rpnMsbAtomic.store(127, std::memory_order_relaxed);
            rpnLsbAtomic.store(127, std::memory_order_relaxed);
            break;
        case 6:
            if (rpnMsbAtomic.load(std::memory_order_relaxed) == 0
                && rpnLsbAtomic.load(std::memory_order_relaxed) == 0)
            {
                rpnDataMsbAtomic.store(val, std::memory_order_relaxed);
                rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
                pitchRangeAtomic.store(juce::jlimit(0.0f, 24.0f, static_cast<float>(val)),
                                       std::memory_order_relaxed);
            }
            break;
        case 38:
            if (rpnMsbAtomic.load(std::memory_order_relaxed) == 0
                && rpnLsbAtomic.load(std::memory_order_relaxed) == 0)
            {
                rpnDataLsbAtomic.store(val, std::memory_order_relaxed);
                const float range = juce::jlimit(
                    0.0f, 24.0f,
                    static_cast<float>(rpnDataMsbAtomic.load(std::memory_order_relaxed))
                        + 0.01f * static_cast<float>(val));
                pitchRangeAtomic.store(range, std::memory_order_relaxed);
            }
            break;
        case 121:
            pitchWheelAtomic.store(8192, std::memory_order_relaxed);
            pitchRangeAtomic.store(2.0f, std::memory_order_relaxed);
            modWheelAtomic.store(0, std::memory_order_relaxed);
            expressionAtomic.store(127, std::memory_order_relaxed);
            sustainActiveAtomic.store(false, std::memory_order_relaxed);
            portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
            portamentoTimeAtomic.store(0, std::memory_order_relaxed);
            rpnMsbAtomic.store(127, std::memory_order_relaxed);
            rpnLsbAtomic.store(127, std::memory_order_relaxed);
            rpnDataMsbAtomic.store(2, std::memory_order_relaxed);
            rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
            break;
        default:
            break;
    }

    enqueueExpressiveEvent(ExpressiveEventKind::ControlChange, cc, val);
}

void SF2Instrument::renderNextBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples)
{
    const juce::ScopedTryLock sl(lock);
    
    if (!sl.isLocked() || soundFont == nullptr || numSamples <= 0)
        return;

    drainExpressiveEventsLocked();

    const int maxChunkFrames = static_cast<int>(renderBuffer.size() / 2);
    if (maxChunkFrames <= 0)
        return;

    auto* leftOutBase = buffer.getWritePointer(0, startSample);
    auto* rightOutBase = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, startSample) : nullptr;

    int rendered = 0;
    while (rendered < numSamples)
    {
        const int blockFrames = juce::jmin(numSamples - rendered, maxChunkFrames);
        const bool modActive = (soundFont->channels != nullptr)
            && ((activeModWheel > 0) || (std::abs(portamentoOffsetSemitones) > 0.0005f));

        if (!modActive)
        {
            if (tuningModApplied && soundFont->channels != nullptr)
            {
                tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
                tuningModApplied = false;
            }
            tsf_render_float(soundFont, renderBuffer.data(), blockFrames, 0);
        }
        else
        {
            constexpr int kModSubBlock = 64;
            constexpr double kVibratoRateHz = 5.5;
            constexpr float kMaxVibratoSemitones = 0.50f; // +/- 50 cents at CC1=127

            int subOffset = 0;
            while (subOffset < blockFrames)
            {
                const int subFrames = juce::jmin(kModSubBlock, blockFrames - subOffset);
                float vibSemitones = 0.0f;
                if (activeModWheel > 0 && currentSampleRate > 0.0)
                {
                    const float depth = (static_cast<float>(activeModWheel) / 127.0f) * kMaxVibratoSemitones;
                    vibSemitones = static_cast<float>(std::sin(vibratoPhase)) * depth;
                    vibratoPhase += (2.0 * juce::MathConstants<double>::pi * kVibratoRateHz * subFrames)
                                    / currentSampleRate;
                    if (vibratoPhase >= 2.0 * juce::MathConstants<double>::pi)
                        vibratoPhase = std::fmod(vibratoPhase, 2.0 * juce::MathConstants<double>::pi);
                }

                tsf_channel_set_tuning(soundFont, kDefaultChannel,
                                       baseTuningSemitones + vibSemitones + portamentoOffsetSemitones);
                tuningModApplied = true;

                tsf_render_float(soundFont, renderBuffer.data() + static_cast<size_t>(subOffset) * 2,
                                 subFrames, 0);

                if (std::abs(portamentoOffsetSemitones) > 0.0005f && currentSampleRate > 0.0)
                {
                    if (activePortamentoTime <= 0)
                    {
                        portamentoOffsetSemitones = 0.0f;
                    }
                    else
                    {
                        const double norm = static_cast<double>(activePortamentoTime) / 127.0;
                        const double glideSec = 0.015 * std::pow(50.0, norm);
                        const double tauSec = glideSec / 3.0;
                        const double chunkSec = static_cast<double>(subFrames) / currentSampleRate;
                        portamentoOffsetSemitones *= static_cast<float>(std::exp(-chunkSec / tauSec));
                        if (std::abs(portamentoOffsetSemitones) <= 0.0005f)
                            portamentoOffsetSemitones = 0.0f;
                    }
                }

                subOffset += subFrames;
            }
        }

        // De-interleave and mix into output buffer
        auto* leftOut = leftOutBase + rendered;
        auto* rightOut = rightOutBase != nullptr ? (rightOutBase + rendered) : nullptr;

        for (int i = 0; i < blockFrames; ++i)
        {
            const float left = renderBuffer[static_cast<size_t>(i) * 2] * gain;
            const float right = renderBuffer[static_cast<size_t>(i) * 2 + 1] * gain;

            leftOut[i] += left;
            if (rightOut != nullptr)
                rightOut[i] += right;
        }

        rendered += blockFrames;
    }
}

//==============================================================================
// Settings
//==============================================================================

void SF2Instrument::setGlobalVolumeDb(float db)
{
    const juce::ScopedLock sl(lock);
    globalVolumeDb = db;
    
    if (soundFont != nullptr)
    {
        tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                       static_cast<int>(currentSampleRate), globalVolumeDb);
    }
}

void SF2Instrument::setChorusEnabled(bool /*enabled*/)
{
    // TinySoundFont doesn't support effects - would need external processing
}

void SF2Instrument::setReverbEnabled(bool /*enabled*/)
{
    // TinySoundFont doesn't support effects - would need external processing
}

} // namespace mmg
