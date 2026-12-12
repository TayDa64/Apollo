/*
  ==============================================================================
    MidiPlayer.cpp
    
    Implementation of MIDI file playback.
    
    Task 0.4: JUCE MIDI Playback Research
  ==============================================================================
*/

#include "MidiPlayer.h"

namespace mmg
{

//==============================================================================
MidiPlayer::MidiPlayer()
{
    setupSynthesiser();
    resetBankSelectState();
    initialChannelProgram.fill(-1);
    initialChannelBank.fill(0);
    initialChannelBank[9] = 128;
}

//==============================================================================
void MidiPlayer::resetBankSelectState()
{
    for (int i = 0; i < numMidiChannels; ++i)
    {
        bankSelectMsb[(size_t)i].store(0);
        bankSelectLsb[(size_t)i].store(0);
    }
}

void MidiPlayer::applyBankSelectMessage(const juce::MidiMessage& msg)
{
    if (!msg.isController())
        return;

    const int controller = msg.getControllerNumber();
    if (controller != 0 && controller != 32)
        return;

    const int channelIndex = msg.getChannel() - 1;
    if (channelIndex < 0 || channelIndex >= numMidiChannels)
        return;

    const int value = juce::jlimit(0, 127, msg.getControllerValue());
    if (controller == 0)
        bankSelectMsb[(size_t)channelIndex].store(value);
    else
        bankSelectLsb[(size_t)channelIndex].store(value);
}

int MidiPlayer::getEffectiveBankForChannelIndex(int channelIndex) const
{
    if (channelIndex < 0 || channelIndex >= numMidiChannels)
        return 0;

    const int msb = juce::jlimit(0, 127, bankSelectMsb[(size_t)channelIndex].load());
    const int lsb = juce::jlimit(0, 127, bankSelectLsb[(size_t)channelIndex].load());
    return (msb << 7) | lsb;
}

void MidiPlayer::rebuildBankSelectStateUpToEventIndex(int eventIndex)
{
    resetBankSelectState();

    const int clampedIndex = juce::jlimit(0, combinedSequence.getNumEvents(), eventIndex);
    for (int i = 0; i < clampedIndex; ++i)
    {
        const auto& msg = combinedSequence.getEventPointer(i)->message;
        if (msg.isMetaEvent())
            continue;

        if (msg.isController())
            applyBankSelectMessage(msg);
    }
}

//==============================================================================
void MidiPlayer::setupSynthesiser()
{
    // Clear any existing voices/sounds
    synth.clearVoices();
    synth.clearSounds();
    
    // Add sine wave voices (polyphony)
    for (int i = 0; i < numVoices; ++i)
    {
        synth.addVoice(new SimpleSineVoice());
    }
    
    // Add the sound (all voices use this)
    synth.addSound(new SimpleSineSound());
    
    DBG("MidiPlayer: Synthesiser setup with " << numVoices << " voices");
}

//==============================================================================
void MidiPlayer::prepareToPlay(double newSampleRate, int newSamplesPerBlock)
{
    sampleRate = newSampleRate;
    samplesPerBlock = newSamplesPerBlock;
    
    synth.setCurrentPlaybackSampleRate(sampleRate);
    
    // Prepare each voice
    for (int i = 0; i < synth.getNumVoices(); ++i)
    {
        if (auto* voice = dynamic_cast<SimpleSineVoice*>(synth.getVoice(i)))
        {
            voice->prepareToPlay(sampleRate, samplesPerBlock);
        }
    }
    
    DBG("MidiPlayer: Prepared - SR: " << sampleRate << ", Block: " << samplesPerBlock);
}

void MidiPlayer::releaseResources()
{
    synth.allNotesOff(0, true);
}

//==============================================================================
MidiPlayer::ParsedMidiData MidiPlayer::parseMidiData(const juce::MidiFile& sourceMidi)
{
    ParsedMidiData out;
    out.midiFile = sourceMidi;
    out.midiFile.convertTimestampTicksToSeconds();

    for (int track = 0; track < out.midiFile.getNumTracks(); ++track)
    {
        const auto* trackSequence = out.midiFile.getTrack(track);
        if (trackSequence != nullptr)
            out.combinedSequence.addSequence(*trackSequence, 0.0);
    }

    out.combinedSequence.sort();

    // Extract metadata (tempo, time signature, initial Bank Select + Program Change)
    out.bpm = 120.0;
    out.timeSignatureNumerator = 4;
    out.timeSignatureDenominator = 4;
    out.initialChannelProgram.fill(-1);
    out.initialChannelBank.fill(0);
    out.initialChannelBank[9] = 128; // GM Drums on MIDI channel 10 (0-based 9)

    const auto* track0 = out.midiFile.getTrack(0);
    if (track0 != nullptr)
    {
        for (int i = 0; i < track0->getNumEvents(); ++i)
        {
            const auto& midiEvent = track0->getEventPointer(i)->message;

            if (midiEvent.isTempoMetaEvent())
            {
                const double secondsPerQuarterNote = midiEvent.getTempoSecondsPerQuarterNote();
                if (secondsPerQuarterNote > 0.0)
                    out.bpm = 60.0 / secondsPerQuarterNote;
            }
            else if (midiEvent.isTimeSignatureMetaEvent())
            {
                int numerator = 4;
                int denominator = 4;
                midiEvent.getTimeSignatureInfo(numerator, denominator);
                out.timeSignatureNumerator = numerator;
                out.timeSignatureDenominator = denominator;
            }
        }
    }

    std::array<int, numMidiChannels> msb {};
    std::array<int, numMidiChannels> lsb {};
    for (int i = 0; i < out.combinedSequence.getNumEvents(); ++i)
    {
        const auto& msg = out.combinedSequence.getEventPointer(i)->message;
        if (msg.isMetaEvent())
            continue;

        const int ch = msg.getChannel() - 1;
        if (ch < 0 || ch >= numMidiChannels)
            continue;

        if (msg.isController())
        {
            const int cc = msg.getControllerNumber();
            if (cc == 0)
                msb[(size_t)ch] = juce::jlimit(0, 127, msg.getControllerValue());
            else if (cc == 32)
                lsb[(size_t)ch] = juce::jlimit(0, 127, msg.getControllerValue());
        }
        else if (msg.isProgramChange() && out.initialChannelProgram[(size_t)ch] < 0)
        {
            out.initialChannelProgram[(size_t)ch] = msg.getProgramChangeNumber();
            const int explicitBank = (msb[(size_t)ch] << 7) | lsb[(size_t)ch];
            out.initialChannelBank[(size_t)ch] = (ch == 9 && explicitBank == 0) ? 128 : explicitBank;
        }
    }

    // Calculate total duration (rounded up to full bar for musical looping)
    if (out.combinedSequence.getNumEvents() > 0)
    {
        const double lastEventTime = out.combinedSequence.getEndTime();

        if (out.bpm > 0.0 && out.timeSignatureNumerator > 0)
        {
            const double secondsPerBeat = 60.0 / out.bpm;
            const double beatsPerBar = static_cast<double>(out.timeSignatureNumerator);
            const double secondsPerBar = secondsPerBeat * beatsPerBar;

            if (secondsPerBar > 0.0)
            {
                const double totalBars = lastEventTime / secondsPerBar;
                double roundedBars = std::ceil(totalBars);
                if (roundedBars < 1.0)
                    roundedBars = 1.0;
                out.totalDurationSeconds = roundedBars * secondsPerBar;
            }
            else
            {
                out.totalDurationSeconds = lastEventTime + 1.0;
            }
        }
        else
        {
            out.totalDurationSeconds = lastEventTime + 1.0;
        }
    }
    else
    {
        out.totalDurationSeconds = 0.0;
    }

    return out;
}

bool MidiPlayer::loadMidiFile(const juce::File& file)
{
    if (!file.existsAsFile())
    {
        DBG("MidiPlayer: File not found: " << file.getFullPathName());
        return false;
    }
    
    // Read the file
    juce::FileInputStream fileStream(file);
    if (!fileStream.openedOk())
    {
        DBG("MidiPlayer: Could not open file: " << file.getFullPathName());
        return false;
    }
    
    // Parse MIDI outside playbackLock
    juce::MidiFile rawMidi;
    if (!rawMidi.readFrom(fileStream))
    {
        DBG("MidiPlayer: Failed to parse MIDI file: " << file.getFullPathName());
        return false;
    }

    ParsedMidiData next = parseMidiData(rawMidi);
    const int numTracks = next.midiFile.getNumTracks();
    const int numEvents = next.combinedSequence.getNumEvents();
    const double nextDur = next.totalDurationSeconds;
    const double nextBpm = next.bpm;

    juce::MidiFile oldMidiFile;
    juce::MidiMessageSequence oldSequence;
    {
        const juce::ScopedLock sl(playbackLock);
        oldMidiFile = std::move(midiFile);
        oldSequence = std::move(combinedSequence);

        midiFile = std::move(next.midiFile);
        combinedSequence = std::move(next.combinedSequence);
        loadedFile = file;
        midiLoaded.store(true, std::memory_order_release);
        cachedNumTracks.store(numTracks, std::memory_order_release);
        cachedNumEvents.store(numEvents, std::memory_order_release);
        currentEventIndex = 0;
        currentPositionSeconds.store(0.0, std::memory_order_release);
        totalDurationSeconds.store(nextDur, std::memory_order_release);
        bpm = nextBpm;
        timeSignatureNumerator = next.timeSignatureNumerator;
        timeSignatureDenominator = next.timeSignatureDenominator;
        initialChannelProgram = next.initialChannelProgram;
        initialChannelBank = next.initialChannelBank;
        resetBankSelectState();
    }
    
    DBG("MidiPlayer: Loaded " << file.getFileName());
    DBG("  Tracks: " << numTracks);
    DBG("  Events: " << numEvents);
    DBG("  Duration: " << nextDur << "s");
    DBG("  BPM: " << nextBpm);
    
    return true;
}

void MidiPlayer::setMidiData(const juce::MidiFile& midi)
{
    ParsedMidiData next = parseMidiData(midi);
    const int numTracks = next.midiFile.getNumTracks();
    const int numEvents = next.combinedSequence.getNumEvents();
    const double nextDur = next.totalDurationSeconds;
    const double nextBpm = next.bpm;

    juce::MidiFile oldMidiFile;
    juce::MidiMessageSequence oldSequence;
    {
        const juce::ScopedLock sl(playbackLock);
        oldMidiFile = std::move(midiFile);
        oldSequence = std::move(combinedSequence);

        midiFile = std::move(next.midiFile);
        combinedSequence = std::move(next.combinedSequence);
        loadedFile = juce::File(); // Clear file path as it's memory-based
        midiLoaded.store(true, std::memory_order_release);
        cachedNumTracks.store(numTracks, std::memory_order_release);
        cachedNumEvents.store(numEvents, std::memory_order_release);
        currentEventIndex = 0;
        currentPositionSeconds.store(0.0, std::memory_order_release);
        totalDurationSeconds.store(nextDur, std::memory_order_release);
        bpm = nextBpm;
        timeSignatureNumerator = next.timeSignatureNumerator;
        timeSignatureDenominator = next.timeSignatureDenominator;
        initialChannelProgram = next.initialChannelProgram;
        initialChannelBank = next.initialChannelBank;
        resetBankSelectState();
    }
    
    DBG("MidiPlayer: Loaded MIDI from memory");
    DBG("  Tracks: " << numTracks);
    DBG("  Events: " << numEvents);
    DBG("  Duration: " << nextDur << "s");
    DBG("  BPM: " << nextBpm);
}

void MidiPlayer::setMidiDataPreservingPosition(const juce::MidiFile& midi, bool allowExtendBeyondEnd)
{
    // Parse, convert ticks to seconds, merge, sort, and compute duration strictly outside playbackLock
    ParsedMidiData next = parseMidiData(midi);
    const int numTracks = next.midiFile.getNumTracks();
    const int numEvents = next.combinedSequence.getNumEvents();
    const double nextDur = next.totalDurationSeconds;
    const double nextBpm = next.bpm;

    juce::MidiFile oldMidiFile;
    juce::MidiMessageSequence oldSequence;
    double preservedPos = 0.0;
    {
        const juce::ScopedLock sl(playbackLock);
        oldMidiFile = std::move(midiFile);
        oldSequence = std::move(combinedSequence);

        midiFile = std::move(next.midiFile);
        combinedSequence = std::move(next.combinedSequence);
        midiLoaded.store(true, std::memory_order_release);
        cachedNumTracks.store(numTracks, std::memory_order_release);
        cachedNumEvents.store(numEvents, std::memory_order_release);
        totalDurationSeconds.store(nextDur, std::memory_order_release);
        extendBeyondEnd.store(allowExtendBeyondEnd, std::memory_order_release);
        bpm = nextBpm;
        timeSignatureNumerator = next.timeSignatureNumerator;
        timeSignatureDenominator = next.timeSignatureDenominator;
        initialChannelProgram = next.initialChannelProgram;
        initialChannelBank = next.initialChannelBank;

        // NEVER set playing = false and NEVER rewind currentPositionSeconds.
        // Clamp only when extending beyond end is disallowed and totalDurationSeconds > 0.
        double livePos = juce::jmax(0.0, currentPositionSeconds.load(std::memory_order_relaxed));
        if (!allowExtendBeyondEnd && nextDur > 0.0)
            livePos = juce::jlimit(0.0, nextDur, livePos);
        currentPositionSeconds.store(livePos, std::memory_order_release);

        // Update currentEventIndex to the first event strictly >= livePos
        currentEventIndex = numEvents;
        for (int i = 0; i < numEvents; ++i)
        {
            if (combinedSequence.getEventPointer(i)->message.getTimeStamp() >= livePos)
            {
                currentEventIndex = i;
                break;
            }
        }

        rebuildBankSelectStateUpToEventIndex(currentEventIndex);
        preservedPos = livePos;
    }

    DBG("MidiPlayer: Swapped MIDI in place @ " << preservedPos
        << "s (tracks=" << numTracks << ", events=" << numEvents << ", dur=" << nextDur << "s)");
}

void MidiPlayer::clearMidiFile()
{
    juce::MidiFile oldMidiFile;
    juce::MidiMessageSequence oldSequence;
    {
        const juce::ScopedLock sl(playbackLock);
        playing.store(false, std::memory_order_release);
        midiLoaded.store(false, std::memory_order_release);
        cachedNumTracks.store(0, std::memory_order_release);
        cachedNumEvents.store(0, std::memory_order_release);
        oldSequence = std::move(combinedSequence);
        oldMidiFile = std::move(midiFile);
        loadedFile = juce::File();
        currentEventIndex = 0;
        currentPositionSeconds.store(0.0, std::memory_order_release);
        totalDurationSeconds.store(0.0, std::memory_order_release);
        resetBankSelectState();

        // Turn off any playing notes
        synth.allNotesOff(0, true);
    }
}

int MidiPlayer::getInitialChannelProgram(int channelIndex) const
{
    if (channelIndex < 0 || channelIndex >= numMidiChannels)
        return -1;
    const juce::ScopedLock sl(playbackLock);
    return initialChannelProgram[(size_t)channelIndex];
}

int MidiPlayer::getInitialChannelBank(int channelIndex) const
{
    if (channelIndex < 0 || channelIndex >= numMidiChannels)
        return 0;
    const juce::ScopedLock sl(playbackLock);
    return initialChannelBank[(size_t)channelIndex];
}

//==============================================================================
void MidiPlayer::setPlaying(bool shouldPlay)
{
    const juce::ScopedLock sl(playbackLock);
    if (shouldPlay && !midiLoaded.load(std::memory_order_acquire))
    {
        DBG("MidiPlayer: Cannot play - no MIDI loaded");
        return;
    }
    
    if (!shouldPlay)
    {
        // Turn off all notes immediately when stopping/pausing
        synth.allNotesOff(0, false);
    }
    
    playing.store(shouldPlay, std::memory_order_release);
}

void MidiPlayer::setPosition(double positionInSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    // Allow advancing past current end when recording/step-recording new bars
    const double totalDur = totalDurationSeconds.load(std::memory_order_relaxed);
    double newPos = 0.0;
    if (extendBeyondEnd.load(std::memory_order_acquire) || totalDur <= 0.0)
        newPos = juce::jmax(0.0, positionInSeconds);
    else
        newPos = juce::jlimit(0.0, totalDur, positionInSeconds);
    currentPositionSeconds.store(newPos, std::memory_order_release);
    
    // Find the event index for this position
    currentEventIndex = 0;
    for (int i = 0; i < combinedSequence.getNumEvents(); ++i)
    {
        if (combinedSequence.getEventPointer(i)->message.getTimeStamp() >= newPos)
        {
            currentEventIndex = i;
            break;
        }
        currentEventIndex = i + 1;
    }

    // Bank-select state should never be reused from a prior playback position.
    // Conservatively rebuild bank state from the start of the file up to the seek point.
    rebuildBankSelectStateUpToEventIndex(currentEventIndex);
    
    // Turn off all notes immediately when seeking so voices never hang or stack
    synth.allNotesOff(0, false);
}

uint16_t MidiPlayer::getActiveNoteChannelMask(double startSec, double endSec) const
{
    const juce::ScopedLock sl(playbackLock);
    if (!midiLoaded.load(std::memory_order_acquire) || combinedSequence.getNumEvents() <= 0 || endSec <= startSec)
        return 0;

    std::array<std::array<int, 128>, numMidiChannels> activeCount {};
    uint16_t mask = 0;
    bool checkedSustainingAfterStart = false;

    auto markSustainingChannels = [&]()
    {
        for (int ch = 0; ch < numMidiChannels; ++ch)
        {
            if ((mask & static_cast<uint16_t>(1u << ch)) != 0)
                continue;
            for (int note = 0; note < 128; ++note)
            {
                if (activeCount[(size_t)ch][(size_t)note] > 0)
                {
                    mask |= static_cast<uint16_t>(1u << ch);
                    break;
                }
            }
        }
    };

    const int numEvents = combinedSequence.getNumEvents();
    for (int i = 0; i < numEvents; ++i)
    {
        const auto& msg = combinedSequence.getEventPointer(i)->message;
        const double t = msg.getTimeStamp();

        if (!checkedSustainingAfterStart && t > startSec)
        {
            markSustainingChannels();
            checkedSustainingAfterStart = true;
        }

        if (t >= endSec)
            break;

        if (msg.isMetaEvent())
            continue;

        const int ch = msg.getChannel() - 1;
        if (ch < 0 || ch >= numMidiChannels)
            continue;

        if (msg.isNoteOn(false))
        {
            const int note = msg.getNoteNumber();
            if (note >= 0 && note < 128)
                activeCount[(size_t)ch][(size_t)note]++;

            if (t >= startSec)
                mask |= static_cast<uint16_t>(1u << ch);
        }
        else if (msg.isNoteOff(true))
        {
            const int note = msg.getNoteNumber();
            if (note >= 0 && note < 128 && activeCount[(size_t)ch][(size_t)note] > 0)
                activeCount[(size_t)ch][(size_t)note]--;
        }
        else if (msg.isAllNotesOff() || msg.isAllSoundOff())
        {
            activeCount[(size_t)ch].fill(0);
        }
    }

    if (!checkedSustainingAfterStart)
        markSustainingChannels();

    return mask;
}

void MidiPlayer::chaseStateLocked(double positionSeconds, bool triggerSustainingNotes)
{
    const double totalDur = totalDurationSeconds.load(std::memory_order_relaxed);
    double targetPos = 0.0;
    if (extendBeyondEnd.load(std::memory_order_acquire) || totalDur <= 0.0)
        targetPos = juce::jmax(0.0, positionSeconds);
    else
        targetPos = juce::jlimit(0.0, totalDur, positionSeconds);
    currentPositionSeconds.store(targetPos, std::memory_order_release);

    synth.allNotesOff(0, false);
    resetBankSelectState();

    static constexpr int kTrackedCcs[8] = { 1, 5, 7, 10, 11, 64, 65, 74 };

    std::array<std::array<int, 128>, numMidiChannels> activeCount {};
    std::array<std::array<float, 128>, numMidiChannels> activeVel {};
    std::array<int, numMidiChannels> lastProgram {};
    std::array<int, numMidiChannels> lastProgramBank {};
    std::array<int, numMidiChannels> lastPitchWheel {};
    std::array<bool, numMidiChannels> hasPitchWheel {};
    std::array<std::array<int, 8>, numMidiChannels> lastCcValue {};
    std::array<std::array<bool, 8>, numMidiChannels> hasCcValue {};

    lastProgram.fill(-1);
    lastProgramBank.fill(0);
    lastPitchWheel.fill(8192);

    const int numEvents = combinedSequence.getNumEvents();
    currentEventIndex = numEvents;

    for (int i = 0; i < numEvents; ++i)
    {
        const auto& msg = combinedSequence.getEventPointer(i)->message;
        if (msg.getTimeStamp() >= targetPos)
        {
            currentEventIndex = i;
            break;
        }

        if (msg.isMetaEvent())
            continue;

        const int ch = msg.getChannel() - 1;
        if (ch < 0 || ch >= numMidiChannels)
            continue;

        if (msg.isController())
        {
            applyBankSelectMessage(msg);
            const int cc = msg.getControllerNumber();
            const int val = juce::jlimit(0, 127, msg.getControllerValue());
            for (int k = 0; k < 8; ++k)
            {
                if (kTrackedCcs[k] == cc)
                {
                    lastCcValue[(size_t)ch][(size_t)k] = val;
                    hasCcValue[(size_t)ch][(size_t)k] = true;
                    break;
                }
            }
            if (cc == 121)
            {
                hasCcValue[(size_t)ch].fill(false);
                hasPitchWheel[(size_t)ch] = false;
                lastPitchWheel[(size_t)ch] = 8192;
            }
            else if (cc == 120 || cc == 123)
            {
                activeCount[(size_t)ch].fill(0);
            }
        }
        else if (msg.isProgramChange())
        {
            lastProgram[(size_t)ch] = msg.getProgramChangeNumber();
            lastProgramBank[(size_t)ch] = getEffectiveBankForChannelIndex(ch);
        }
        else if (msg.isPitchWheel())
        {
            lastPitchWheel[(size_t)ch] = msg.getPitchWheelValue();
            hasPitchWheel[(size_t)ch] = true;
        }
        else if (triggerSustainingNotes && msg.isNoteOn(false))
        {
            const int note = msg.getNoteNumber();
            if (note >= 0 && note < 128)
            {
                activeCount[(size_t)ch][(size_t)note]++;
                activeVel[(size_t)ch][(size_t)note] = msg.getVelocity() / 127.0f;
            }
        }
        else if (triggerSustainingNotes && msg.isNoteOff(true))
        {
            const int note = msg.getNoteNumber();
            if (note >= 0 && note < 128 && activeCount[(size_t)ch][(size_t)note] > 0)
                activeCount[(size_t)ch][(size_t)note]--;
        }
    }

    const bool shouldTriggerInternalSynth = triggerSustainingNotes && renderInternalSynth.load();
    for (int ch = 0; ch < numMidiChannels; ++ch)
    {
        if (lastProgram[(size_t)ch] >= 0 && midiListener != nullptr)
            midiListener->midiProgramChange(ch, lastProgram[(size_t)ch], lastProgramBank[(size_t)ch]);

        if (midiListener != nullptr)
        {
            for (int k = 0; k < 8; ++k)
            {
                if (hasCcValue[(size_t)ch][(size_t)k])
                    midiListener->midiControlChange(ch, kTrackedCcs[k], lastCcValue[(size_t)ch][(size_t)k], 0);
            }

            if (hasPitchWheel[(size_t)ch])
                midiListener->midiPitchWheel(ch, lastPitchWheel[(size_t)ch], 0);
        }

        if (triggerSustainingNotes)
        {
            for (int note = 0; note < 128; ++note)
            {
                if (activeCount[(size_t)ch][(size_t)note] > 0)
                {
                    const float vel = activeVel[(size_t)ch][(size_t)note];
                    if (midiListener != nullptr)
                        midiListener->midiNoteOnAtOffset(ch, note, vel, 0);
                    if (shouldTriggerInternalSynth)
                        synth.noteOn(ch + 1, note, vel);
                }
            }
        }
    }
}

void MidiPlayer::seekWithStateChase(double positionSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    chaseStateLocked(positionSeconds, true);
}

void MidiPlayer::chaseControllersToPosition(double positionInSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    chaseStateLocked(positionInSeconds, false);
}

void MidiPlayer::advancePositionWithoutReset(double positionSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    const double totalDur = totalDurationSeconds.load(std::memory_order_relaxed);
    double targetPos = 0.0;
    if (extendBeyondEnd.load(std::memory_order_acquire) || totalDur <= 0.0)
        targetPos = juce::jmax(0.0, positionSeconds);
    else
        targetPos = juce::jlimit(0.0, totalDur, positionSeconds);
    currentPositionSeconds.store(targetPos, std::memory_order_release);

    const int numEvents = combinedSequence.getNumEvents();
    currentEventIndex = numEvents;
    for (int i = 0; i < numEvents; ++i)
    {
        if (combinedSequence.getEventPointer(i)->message.getTimeStamp() >= targetPos)
        {
            currentEventIndex = i;
            break;
        }
    }
}

//==============================================================================
void MidiPlayer::renderNextBlock(juce::AudioBuffer<float>& buffer, int numSamples)
{
    const juce::ScopedLock sl(playbackLock);
    if (!playing.load(std::memory_order_acquire) || !midiLoaded.load(std::memory_order_acquire))
    {
        buffer.clear();
        return;
    }

    const bool shouldRenderSynth = renderInternalSynth.load();
    if (shouldRenderSynth)
        buffer.clear();
    
    // Calculate time advance for this block
    const double curPos = currentPositionSeconds.load(std::memory_order_relaxed);
    const double blockDurationSeconds = numSamples / sampleRate;
    const double endPositionSeconds = curPos + (blockDurationSeconds * tempoMultiplier);
    
    // Create MIDI buffer for events in this time range (only needed if we're rendering the internal synth)
    juce::MidiBuffer midiBuffer;
    int eventsAdded = 0;
    
    while (currentEventIndex < combinedSequence.getNumEvents())
    {
        auto* eventPtr = combinedSequence.getEventPointer(currentEventIndex);
        double eventTime = eventPtr->message.getTimeStamp();
        
        // Check if event is within this block's time range
        if (eventTime >= endPositionSeconds)
            break;
        
        // Calculate sample offset within this block
        double offsetSeconds = eventTime - curPos;
        int sampleOffset = juce::jmax(0, static_cast<int>(offsetSeconds * sampleRate / tempoMultiplier));
        sampleOffset = juce::jmin(sampleOffset, numSamples - 1);
        
        // Process MIDI message (skip meta events)
        if (!eventPtr->message.isMetaEvent())
        {
            const auto& msg = eventPtr->message;

            // Bounded Bank Select support for SF2 preset switching.
            // Track only CC0 (MSB) and CC32 (LSB) per MIDI channel.
            if (msg.isController())
                applyBankSelectMessage(msg);
            
            // Route MIDI events to external instruments (AudioEngine Tracks / SF2Instrument)
            if (midiListener)
            {
                const int trackIndex = msg.getChannel() - 1;
                if (msg.isNoteOn())
                {
                    // Channel 1-16 maps to track index 0-15
                    const float velocity = msg.getVelocity() / 127.0f;
                    midiListener->midiNoteOnAtOffset(trackIndex, msg.getNoteNumber(), velocity, sampleOffset);
                }
                else if (msg.isNoteOff())
                {
                    midiListener->midiNoteOffAtOffset(trackIndex, msg.getNoteNumber(), sampleOffset);
                }
                else if (msg.isPitchWheel())
                {
                    midiListener->midiPitchWheel(trackIndex, msg.getPitchWheelValue(), sampleOffset);
                }
                else if (msg.isController())
                {
                    const int cc = msg.getControllerNumber();
                    // CC0/CC32 Bank Select is handled above for midiProgramChange; forward expressive & RPN CCs
                    if (cc != 0 && cc != 32)
                        midiListener->midiControlChange(trackIndex, cc, msg.getControllerValue(), sampleOffset);
                }
                else if (msg.isProgramChange())
                {
                    const int bank = getEffectiveBankForChannelIndex(trackIndex);
                    midiListener->midiProgramChange(trackIndex, msg.getProgramChangeNumber(), bank);
                }
                else if (msg.isChannelPressure())
                {
                    const float pressure01 = juce::jlimit(0.0f, 1.0f, msg.getChannelPressureValue() / 127.0f);
                    midiListener->midiAftertouch(trackIndex, pressure01, sampleOffset);
                }
                else if (msg.isAftertouch())
                {
                    const float pressure01 = juce::jlimit(0.0f, 1.0f, msg.getAfterTouchValue() / 127.0f);
                    midiListener->midiAftertouch(trackIndex, pressure01, sampleOffset);
                }
            }
            
            // Also feed to internal synth (fallback sine waves for unmapped instruments)
            if (shouldRenderSynth)
                midiBuffer.addEvent(msg, sampleOffset);
            eventsAdded++;
        }
        
        ++currentEventIndex;
    }
    
    // Render internal synth with MIDI events (sine wave fallback)
    // If disabled, AudioEngine tracks provide all audio.
    if (shouldRenderSynth)
        synth.renderNextBlock(buffer, midiBuffer, 0, numSamples);
    
    // Track max output level for debug status
    float maxSample = 0.0f;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        for (int i = 0; i < numSamples; ++i)
            maxSample = juce::jmax(maxSample, std::abs(buffer.getSample(ch, i)));
    }
    lastMaxSample.store(maxSample);
    lastEventsInBlock.store(eventsAdded);
    
    // Update position
    currentPositionSeconds.store(endPositionSeconds, std::memory_order_release);
    
    // Check for end of file (keep running freely when recording is armed so tracks aren't capped to 1 bar)
    const double totalDur = totalDurationSeconds.load(std::memory_order_relaxed);
    if (!extendBeyondEnd.load(std::memory_order_acquire) && endPositionSeconds >= totalDur)
    {
        playing.store(false, std::memory_order_release);
        currentPositionSeconds.store(0.0, std::memory_order_release);
        currentEventIndex = 0;
        resetBankSelectState();
        synth.allNotesOff(0, true);
        DBG("MidiPlayer: Playback finished");
    }
}

} // namespace mmg
