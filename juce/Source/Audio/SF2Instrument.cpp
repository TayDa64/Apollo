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
    tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset.load(std::memory_order_acquire));
    resetChannelStateInPlaceLocked();
}

void SF2Instrument::rebuildPresetCacheLocked()
{
    std::vector<SF2PresetInfo> snapshot;
    if (soundFont != nullptr)
    {
        const int count = tsf_get_presetcount(soundFont);
        snapshot.reserve(static_cast<size_t>(juce::jmax(0, count)));
        for (int i = 0; i < count; ++i)
        {
            SF2PresetInfo info;
            info.index = i;
            info.bank = (soundFont->presets != nullptr) ? static_cast<int>(soundFont->presets[i].bank) : 0;
            info.presetNumber = (soundFont->presets != nullptr) ? static_cast<int>(soundFont->presets[i].preset) : i;
            const char* rawName = tsf_get_presetname(soundFont, i);
            info.name = (rawName != nullptr) ? juce::String(rawName) : juce::String();
            snapshot.push_back(std::move(info));
        }
    }

    const juce::ScopedLock cacheLock(presetCacheLock);
    cachedPresets = std::move(snapshot);
}

void SF2Instrument::clearPortamentoTuningLocked() noexcept
{
    portamentoOffsetSemitones = 0.0f;
    portamentoOffsetAtomic.store(0.0f, std::memory_order_relaxed);
    if (soundFont != nullptr && soundFont->channels != nullptr && activeModWheel == 0 && tuningModApplied)
    {
        tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
        tuningModApplied = false;
    }
}

void SF2Instrument::resetChannelStateInPlaceLocked() noexcept
{
    // Flush any pending MIDI events (including queued noteOns) cleanly on the consumer side
    const int pending = midiEventFifo.getNumReady();
    if (pending > 0)
    {
        const auto discardScope = midiEventFifo.read(pending);
        juce::ignoreUnused(discardScope);
    }

    activePresetDirty.store(false, std::memory_order_release);

    if (soundFont != nullptr && soundFont->channels != nullptr)
    {
        tsf_channel_midi_control(soundFont, kDefaultChannel, 121, 0);
        tsf_channel_set_sustain(soundFont, kDefaultChannel, 0);
        tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, 8192);
        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, 2.0f);
        tsf_channel_set_tuning(soundFont, kDefaultChannel, 0.0f);
        tsf_channel_midi_control(soundFont, kDefaultChannel, 74, 64);
        tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset.load(std::memory_order_acquire));
    }

    pitchWheelAtomic.store(8192, std::memory_order_relaxed);
    pitchRangeAtomic.store(2.0f, std::memory_order_relaxed);
    modWheelAtomic.store(0, std::memory_order_relaxed);
    expressionAtomic.store(127, std::memory_order_relaxed);
    sustainActiveAtomic.store(false, std::memory_order_relaxed);
    portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
    portamentoTimeAtomic.store(0, std::memory_order_relaxed);
    brightnessAtomic.store(64, std::memory_order_relaxed);
    rpnMsbAtomic.store(127, std::memory_order_relaxed);
    rpnLsbAtomic.store(127, std::memory_order_relaxed);
    rpnDataMsbAtomic.store(2, std::memory_order_relaxed);
    rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
    portamentoOffsetAtomic.store(0.0f, std::memory_order_relaxed);
    heldNoteCountAtomic.store(0, std::memory_order_relaxed);
    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);

    heldNotes.fill(0);
    heldNoteCount = 0;
    activeModWheel = 0;
    activePortamentoEnabled = false;
    activePortamentoTime = 0;
    activeBrightness = 64;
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

void SF2Instrument::enqueueMidiEvent(const MidiEvent& ev) noexcept
{
    const juce::SpinLock::ScopedLockType writeGuard(midiQueueWriteLock);
    const auto scope = midiEventFifo.write(1);
    if (scope.blockSize1 > 0)
    {
        midiEventBuffer[static_cast<size_t>(scope.startIndex1)] = ev;
    }
    else if (scope.blockSize2 > 0)
    {
        midiEventBuffer[static_cast<size_t>(scope.startIndex2)] = ev;
    }
}

void SF2Instrument::drainMidiEventsLocked() noexcept
{
    if (activePresetDirty.exchange(false, std::memory_order_acq_rel))
    {
        const int preset = activePreset.load(std::memory_order_acquire);
        if (soundFont != nullptr && soundFont->channels != nullptr)
            tsf_channel_set_presetindex(soundFont, kDefaultChannel, preset);
        lastMidiNote = -1;
        clearPortamentoTuningLocked();
    }

    int noteOnsInBlock = 0;
    const int numReady = midiEventFifo.getNumReady();
    if (numReady <= 0)
        return;

    const auto scope = midiEventFifo.read(numReady);
    for (int i = 0; i < scope.blockSize1; ++i)
        applyMidiEventLocked(midiEventBuffer[static_cast<size_t>(scope.startIndex1 + i)], noteOnsInBlock);
    for (int i = 0; i < scope.blockSize2; ++i)
        applyMidiEventLocked(midiEventBuffer[static_cast<size_t>(scope.startIndex2 + i)], noteOnsInBlock);
}

void SF2Instrument::applyMidiEventLocked(const MidiEvent& ev, int& noteOnsInBlock) noexcept
{
    switch (ev.kind)
    {
        case MidiEventKind::NoteOn:
        {
            const int note = ev.value1;
            const int channel = ev.channel;
            const float velocity = ev.floatValue;

            if (velocity <= 0.0f)
            {
                MidiEvent offEv;
                offEv.kind = MidiEventKind::NoteOff;
                offEv.channel = channel;
                offEv.value1 = note;
                applyMidiEventLocked(offEv, noteOnsInBlock);
                break;
            }

            if (note >= 0 && note < 128)
            {
                auto& count = heldNotes[static_cast<size_t>(note)];
                if (count < 255)
                {
                    ++count;
                    ++heldNoteCount;
                    heldNoteCountAtomic.store(heldNoteCount, std::memory_order_relaxed);
                }
            }

            ++noteOnsInBlock;

            // If channel is -1, use channel 0 with the active preset so TSF applies pitchwheel & CCs
            if (channel < 0)
            {
                // Guard polyphonic chords and simultaneous noteOns against channel-wide portamento detune
                const bool isPolyphonicChord = (heldNoteCount > 1) || (noteOnsInBlock > 1);
                if (isPolyphonicChord)
                {
                    clearPortamentoTuningLocked();
                }
                else if (activePortamentoEnabled && activePortamentoTime > 0
                         && lastMidiNote >= 0 && lastMidiNote != note)
                {
                    portamentoOffsetSemitones = juce::jlimit(
                        -24.0f, 24.0f, static_cast<float>(lastMidiNote - note));
                    portamentoOffsetAtomic.store(portamentoOffsetSemitones, std::memory_order_relaxed);
                    if (soundFont != nullptr && soundFont->channels != nullptr)
                    {
                        tsf_channel_set_tuning(soundFont, kDefaultChannel,
                                               baseTuningSemitones + portamentoOffsetSemitones);
                        tuningModApplied = true;
                    }
                }

                lastMidiNote = note;

                if (soundFont != nullptr)
                {
                    const int preset = activePreset.load(std::memory_order_acquire);
                    if (soundFont->channels != nullptr)
                    {
                        tsf_channel_set_presetindex(soundFont, kDefaultChannel, preset);
                        tsf_channel_note_on(soundFont, kDefaultChannel, note, velocity);
                    }
                    else
                    {
                        tsf_note_on(soundFont, preset, note, velocity);
                    }
                }
            }
            else if (soundFont != nullptr)
            {
                // Use channel as preset index (common for GM compatibility)
                tsf_note_on(soundFont, channel, note, velocity);
            }
            break;
        }

        case MidiEventKind::NoteOff:
        {
            const int note = ev.value1;
            const int channel = ev.channel;

            if (note >= 0 && note < 128)
            {
                auto& count = heldNotes[static_cast<size_t>(note)];
                if (count > 0)
                {
                    --count;
                    heldNoteCount = juce::jmax(0, heldNoteCount - 1);
                    heldNoteCountAtomic.store(heldNoteCount, std::memory_order_relaxed);
                }
            }

            if (soundFont != nullptr)
            {
                if (channel < 0)
                {
                    if (soundFont->channels != nullptr)
                        tsf_channel_note_off(soundFont, kDefaultChannel, note);
                    else
                        tsf_note_off(soundFont, activePreset.load(std::memory_order_acquire), note);
                }
                else
                {
                    tsf_note_off(soundFont, channel, note);
                }
            }
            break;
        }

        case MidiEventKind::ChokeNote:
        {
            const int note = ev.value1;
            const int channel = ev.channel;

            if (note >= 0 && note < 128)
            {
                auto& count = heldNotes[static_cast<size_t>(note)];
                if (count > 0)
                {
                    heldNoteCount = juce::jmax(0, heldNoteCount - static_cast<int>(count));
                    count = 0;
                    heldNoteCountAtomic.store(heldNoteCount, std::memory_order_relaxed);
                }
            }

            if (soundFont != nullptr && soundFont->voices != nullptr)
            {
                const int targetPreset = (channel < 0) ? activePreset.load(std::memory_order_acquire) : channel;
                struct tsf_voice* v = soundFont->voices;
                struct tsf_voice* vEnd = v + soundFont->voiceNum;
                for (; v != vEnd; ++v)
                {
                    if (v->playingPreset == targetPreset && v->playingKey == note)
                        tsf_voice_endquick(soundFont, v);
                }
            }
            break;
        }

        case MidiEventKind::PitchWheel:
        {
            if (soundFont != nullptr && soundFont->channels != nullptr)
            {
                const int pw = juce::jlimit(0, 16383, ev.value1);
                tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, pw);
            }
            break;
        }

        case MidiEventKind::PitchRangeCents:
        {
            if (soundFont != nullptr && soundFont->channels != nullptr)
            {
                const float semitones = juce::jlimit(0.0f, 24.0f, static_cast<float>(ev.value1) * 0.01f);
                tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
            }
            break;
        }

        case MidiEventKind::ControlChange:
        {
            const int cc = juce::jlimit(0, 127, ev.value1);
            const int val = juce::jlimit(0, 127, ev.value2);
            const bool hasTsfChannel = (soundFont != nullptr && soundFont->channels != nullptr);
            switch (cc)
            {
                case 1: // Modulation Wheel (Vibrato)
                    activeModWheel = val;
                    if (activeModWheel == 0 && std::abs(portamentoOffsetSemitones) <= 0.0005f
                        && tuningModApplied && hasTsfChannel)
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
                        clearPortamentoTuningLocked();
                    break;

                case 74: // Brightness / Filter Cutoff
                    activeBrightness = val;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 101: // RPN MSB
                    audioRpnMsb = val;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 100: // RPN LSB
                    audioRpnLsb = val;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 98: // NRPN LSB
                case 99: // NRPN MSB
                    audioRpnMsb = 127;
                    audioRpnLsb = 127;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 6: // Data Entry MSB
                    if (audioRpnMsb == 0 && audioRpnLsb == 0)
                    {
                        audioRpnDataMsb = val;
                        audioRpnDataLsb = 0;
                        const float semitones = juce::jlimit(0.0f, 24.0f, static_cast<float>(val));
                        if (hasTsfChannel)
                            tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
                    }
                    else if (hasTsfChannel)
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
                        if (hasTsfChannel)
                            tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
                    }
                    else if (hasTsfChannel)
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                        if (audioRpnMsb == 0 && audioRpnLsb == 1)
                            baseTuningSemitones = tsf_channel_get_tuning(soundFont, kDefaultChannel);
                    }
                    break;

                case 120: // All Sound Off
                case 123: // All Notes Off
                    heldNotes.fill(0);
                    heldNoteCount = 0;
                    heldNoteCountAtomic.store(0, std::memory_order_relaxed);
                    clearPortamentoTuningLocked();
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 121: // Reset All Controllers
                    if (hasTsfChannel)
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, 121, 0);
                        tsf_channel_set_sustain(soundFont, kDefaultChannel, 0);
                        tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, 8192);
                        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, 2.0f);
                        tsf_channel_set_tuning(soundFont, kDefaultChannel, 0.0f);
                        tsf_channel_midi_control(soundFont, kDefaultChannel, 74, 64);
                    }
                    activeModWheel = 0;
                    activePortamentoEnabled = false;
                    activePortamentoTime = 0;
                    activeBrightness = 64;
                    portamentoOffsetSemitones = 0.0f;
                    portamentoOffsetAtomic.store(0.0f, std::memory_order_relaxed);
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
                    // CC10/CC42 Pan.
                    if (hasTsfChannel)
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
    
    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath = sf2File.getFullPathName();
    }
    loadedAtomic.store(true, std::memory_order_release);

    // Configure output with calibrated multi-track headroom (-2.6 dB, ~0.74x linear)
    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    initializeChannelStateLocked();
    rebuildPresetCacheLocked();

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

    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath = "<memory>";
    }
    loadedAtomic.store(true, std::memory_order_release);

    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    initializeChannelStateLocked();
    rebuildPresetCacheLocked();

    return true;
}

bool SF2Instrument::loadFromShared(const SF2Instrument& source)
{
    if (&source == this)
        return isLoaded();

    unload();

    const juce::String srcFilePath = source.getFilePath();

    const juce::ScopedLock sl(lock);
    const juce::ScopedLock refSl(getTsfRefCountLock());

    if (source.soundFont == nullptr)
        return false;

    soundFont = tsf_copy(source.soundFont);
    if (soundFont == nullptr)
        return false;

    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath = srcFilePath;
    }
    activePreset.store(0, std::memory_order_release);
    activePresetDirty.store(false, std::memory_order_release);
    loadedAtomic.store(true, std::memory_order_release);

    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    initializeChannelStateLocked();
    rebuildPresetCacheLocked();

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

    loadedAtomic.store(false, std::memory_order_release);
    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath.clear();
        cachedPresets.clear();
    }
    activePreset.store(0, std::memory_order_release);
    activePresetDirty.store(false, std::memory_order_release);
    resetChannelStateInPlaceLocked();
}

juce::String SF2Instrument::getFilePath() const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    return filePath;
}

//==============================================================================
// Preset Information (reads immutable cached snapshot; never contends with audio lock)
//==============================================================================

int SF2Instrument::getNumPresets() const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    return static_cast<int>(cachedPresets.size());
}

SF2PresetInfo SF2Instrument::getPresetInfo(int index) const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    if (index >= 0 && index < static_cast<int>(cachedPresets.size()))
        return cachedPresets[static_cast<size_t>(index)];

    SF2PresetInfo info;
    info.index = index;
    info.bank = 0;
    info.presetNumber = index;
    return info;
}

std::vector<SF2PresetInfo> SF2Instrument::getAllPresets() const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    return cachedPresets;
}

int SF2Instrument::findPreset(int bank, int presetNumber) const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    for (const auto& preset : cachedPresets)
    {
        if (preset.bank == bank && preset.presetNumber == presetNumber)
            return preset.index;
    }
    return -1;
}

void SF2Instrument::setActivePreset(int presetIndex)
{
    if (presetIndex >= 0 && presetIndex < getNumPresets())
    {
        activePreset.store(presetIndex, std::memory_order_release);
        activePresetDirty.store(true, std::memory_order_release);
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
    if (velocity <= 0.0f)
    {
        noteOff(channel, midiNoteNumber);
        return;
    }

    MidiEvent ev;
    ev.kind = MidiEventKind::NoteOn;
    ev.channel = channel;
    ev.value1 = midiNoteNumber;
    ev.floatValue = velocity;
    enqueueMidiEvent(ev);
}

void SF2Instrument::noteOn(int midiNoteNumber, float velocity)
{
    noteOn(-1, midiNoteNumber, velocity);
}

void SF2Instrument::noteOff(int channel, int midiNoteNumber)
{
    MidiEvent ev;
    ev.kind = MidiEventKind::NoteOff;
    ev.channel = channel;
    ev.value1 = midiNoteNumber;
    enqueueMidiEvent(ev);
}

void SF2Instrument::noteOff(int midiNoteNumber)
{
    noteOff(-1, midiNoteNumber);
}

void SF2Instrument::chokeNote(int channel, int midiNoteNumber)
{
    MidiEvent ev;
    ev.kind = MidiEventKind::ChokeNote;
    ev.channel = channel;
    ev.value1 = midiNoteNumber;
    enqueueMidiEvent(ev);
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
    MidiEvent ev;
    ev.kind = MidiEventKind::PitchWheel;
    ev.value1 = clamped;
    enqueueMidiEvent(ev);
}

void SF2Instrument::setPitchRange(float semitones) noexcept
{
    const float clamped = juce::jlimit(0.0f, 24.0f, semitones);
    pitchRangeAtomic.store(clamped, std::memory_order_relaxed);
    const int cents = static_cast<int>(std::lround(clamped * 100.0f));
    MidiEvent ev;
    ev.kind = MidiEventKind::PitchRangeCents;
    ev.value1 = cents;
    enqueueMidiEvent(ev);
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
        case 74:
            brightnessAtomic.store(val, std::memory_order_relaxed);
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
            brightnessAtomic.store(64, std::memory_order_relaxed);
            rpnMsbAtomic.store(127, std::memory_order_relaxed);
            rpnLsbAtomic.store(127, std::memory_order_relaxed);
            rpnDataMsbAtomic.store(2, std::memory_order_relaxed);
            rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
            break;
        default:
            break;
    }

    MidiEvent ev;
    ev.kind = MidiEventKind::ControlChange;
    ev.value1 = cc;
    ev.value2 = val;
    enqueueMidiEvent(ev);
}

void SF2Instrument::renderNextBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples)
{
    const juce::ScopedTryLock sl(lock);

    if (!sl.isLocked() || numSamples <= 0)
        return;

    drainMidiEventsLocked();

    if (soundFont == nullptr)
        return;

    // Never allow channel-wide portamento bend while polyphonic notes are held
    if (heldNoteCount > 1 && std::abs(portamentoOffsetSemitones) > 0.0005f)
        clearPortamentoTuningLocked();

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
                    if (activePortamentoTime <= 0 || heldNoteCount > 1)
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
                    portamentoOffsetAtomic.store(portamentoOffsetSemitones, std::memory_order_relaxed);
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

    activeVoiceCountAtomic.store(tsf_active_voice_count(soundFont), std::memory_order_relaxed);
}

//==============================================================================
// Settings
//==============================================================================

void SF2Instrument::setGlobalVolumeDb(float db)
{
    const juce::ScopedLock sl(lock);
    globalVolumeDb = db;
    globalVolumeDbAtomic.store(db, std::memory_order_relaxed);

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
