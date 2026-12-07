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
    
    // Parse MIDI
    if (!midiFile.readFrom(fileStream))
    {
        DBG("MidiPlayer: Failed to parse MIDI file: " << file.getFullPathName());
        return false;
    }
    
    // Convert timestamps to seconds
    midiFile.convertTimestampTicksToSeconds();
    
    // Merge all tracks into one sequence for easier playback
    combinedSequence.clear();
    for (int track = 0; track < midiFile.getNumTracks(); ++track)
    {
        const auto* trackSequence = midiFile.getTrack(track);
        if (trackSequence != nullptr)
        {
            combinedSequence.addSequence(*trackSequence, 0.0);
        }
    }
    
    // Sort by timestamp
    combinedSequence.sort();
    
    // Update state
    loadedFile = file;
    midiLoaded = true;
    currentEventIndex = 0;
    currentPositionSeconds = 0.0;
    resetBankSelectState();
    
    // Extract metadata (tempo, time signature, etc.)
    extractMetadata();
    
    // Calculate total duration
    if (combinedSequence.getNumEvents() > 0)
    {
        double lastEventTime = combinedSequence.getEndTime();
        
        // Round up to the next bar for musical looping
        if (bpm > 0 && timeSignatureNumerator > 0)
        {
            double secondsPerBeat = 60.0 / bpm;
            // Assuming 4/4 or similar where beat is a quarter note. 
            // For more complex signatures, we might need to adjust, but this is a good baseline.
            double beatsPerBar = (double)timeSignatureNumerator; 
            double secondsPerBar = secondsPerBeat * beatsPerBar;
            
            if (secondsPerBar > 0)
            {
                double totalBars = lastEventTime / secondsPerBar;
                double roundedBars = std::ceil(totalBars);
                // Ensure we have at least 1 bar if there are notes
                if (roundedBars < 1.0) roundedBars = 1.0;
                
                // Add a small buffer if the last note ends exactly on the bar line? 
                // No, exact bar length is better for looping.
                totalDurationSeconds = roundedBars * secondsPerBar;
                
                // If the rounded duration is significantly longer than the last event (e.g. > 1 bar of silence),
                // maybe we shouldn't round up that much? 
                // But for a loop, we usually want full bars.
            }
            else
            {
                totalDurationSeconds = lastEventTime + 1.0; // Fallback buffer
            }
        }
        else
        {
            totalDurationSeconds = lastEventTime + 1.0; // Fallback buffer
        }
    }
    else
    {
        totalDurationSeconds = 0.0;
    }
    
    DBG("MidiPlayer: Loaded " << file.getFileName());
    DBG("  Tracks: " << midiFile.getNumTracks());
    DBG("  Events: " << combinedSequence.getNumEvents());
    DBG("  Duration: " << totalDurationSeconds << "s");
    DBG("  BPM: " << bpm);
    
    return true;
}

void MidiPlayer::setMidiData(const juce::MidiFile& midi)
{
    midiFile = midi;
    
    // Convert timestamps to seconds
    midiFile.convertTimestampTicksToSeconds();
    
    // Merge all tracks into one sequence for easier playback
    combinedSequence.clear();
    for (int track = 0; track < midiFile.getNumTracks(); ++track)
    {
        const auto* trackSequence = midiFile.getTrack(track);
        if (trackSequence != nullptr)
        {
            combinedSequence.addSequence(*trackSequence, 0.0);
        }
    }
    
    // Sort by timestamp
    combinedSequence.sort();
    
    // Update state
    loadedFile = juce::File(); // Clear file path as it's memory-based
    midiLoaded = true;
    currentEventIndex = 0;
    currentPositionSeconds = 0.0;
    resetBankSelectState();
    
    // Extract metadata (tempo, time signature, etc.)
    extractMetadata();
    
    // Calculate total duration
    if (combinedSequence.getNumEvents() > 0)
    {
        double lastEventTime = combinedSequence.getEndTime();
        
        // Round up to the next bar for musical looping
        if (bpm > 0 && timeSignatureNumerator > 0)
        {
            double secondsPerBeat = 60.0 / bpm;
            double beatsPerBar = (double)timeSignatureNumerator;
            double secondsPerBar = secondsPerBeat * beatsPerBar;
            
            if (secondsPerBar > 0)
            {
                double totalBars = lastEventTime / secondsPerBar;
                double roundedBars = std::ceil(totalBars);
                if (roundedBars < 1.0) roundedBars = 1.0;
                totalDurationSeconds = roundedBars * secondsPerBar;
            }
            else
            {
                totalDurationSeconds = lastEventTime + 1.0;
            }
        }
        else
        {
            totalDurationSeconds = lastEventTime + 1.0;
        }
    }
    else
    {
        totalDurationSeconds = 0.0;
    }
    
    DBG("MidiPlayer: Loaded MIDI from memory");
    DBG("  Tracks: " << midiFile.getNumTracks());
    DBG("  Events: " << combinedSequence.getNumEvents());
    DBG("  Duration: " << totalDurationSeconds << "s");
    DBG("  BPM: " << bpm);
}

void MidiPlayer::clearMidiFile()
{
    playing = false;
    midiLoaded = false;
    combinedSequence.clear();
    midiFile.clear();
    loadedFile = juce::File();
    currentEventIndex = 0;
    currentPositionSeconds = 0.0;
    totalDurationSeconds = 0.0;
    resetBankSelectState();
    
    // Turn off any playing notes
    synth.allNotesOff(0, true);
}

int MidiPlayer::getInitialChannelProgram(int channelIndex) const
{
    if (channelIndex < 0 || channelIndex >= numMidiChannels)
        return -1;
    return initialChannelProgram[(size_t)channelIndex];
}

int MidiPlayer::getInitialChannelBank(int channelIndex) const
{
    if (channelIndex < 0 || channelIndex >= numMidiChannels)
        return 0;
    return initialChannelBank[(size_t)channelIndex];
}

void MidiPlayer::extractMetadata()
{
    // Default values
    bpm = 120.0;
    timeSignatureNumerator = 4;
    timeSignatureDenominator = 4;
    initialChannelProgram.fill(-1);
    initialChannelBank.fill(0);
    initialChannelBank[9] = 128; // GM Drums on MIDI channel 10 (0-based 9)
    
    // Look for tempo and time signature in track 0 (conductor track)
    const auto* track0 = midiFile.getTrack(0);
    if (track0 != nullptr)
    {
        for (int i = 0; i < track0->getNumEvents(); ++i)
        {
            auto& midiEvent = track0->getEventPointer(i)->message;
            
            if (midiEvent.isTempoMetaEvent())
            {
                double secondsPerQuarterNote = midiEvent.getTempoSecondsPerQuarterNote();
                if (secondsPerQuarterNote > 0)
                {
                    bpm = 60.0 / secondsPerQuarterNote;
                }
            }
            else if (midiEvent.isTimeSignatureMetaEvent())
            {
                int numerator, denominator;
                midiEvent.getTimeSignatureInfo(numerator, denominator);
                timeSignatureNumerator = numerator;
                timeSignatureDenominator = denominator;
            }
        }
    }

    // Extract initial Bank Select (CC0/CC32) + Program Change per MIDI channel
    std::array<int, numMidiChannels> msb {};
    std::array<int, numMidiChannels> lsb {};
    for (int i = 0; i < combinedSequence.getNumEvents(); ++i)
    {
        const auto& msg = combinedSequence.getEventPointer(i)->message;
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
        else if (msg.isProgramChange() && initialChannelProgram[(size_t)ch] < 0)
        {
            initialChannelProgram[(size_t)ch] = msg.getProgramChangeNumber();
            const int explicitBank = (msb[(size_t)ch] << 7) | lsb[(size_t)ch];
            initialChannelBank[(size_t)ch] = (ch == 9 && explicitBank == 0) ? 128 : explicitBank;
        }
    }
}

//==============================================================================
void MidiPlayer::setPlaying(bool shouldPlay)
{
    const juce::ScopedLock sl(playbackLock);
    if (shouldPlay && !midiLoaded)
    {
        DBG("MidiPlayer: Cannot play - no MIDI loaded");
        return;
    }
    
    if (!shouldPlay)
    {
        // Turn off all notes immediately when stopping/pausing
        synth.allNotesOff(0, false);
    }
    
    playing = shouldPlay;
}

void MidiPlayer::setPosition(double positionInSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    // Allow advancing past current end when recording/step-recording new bars
    if (extendBeyondEnd.load() || totalDurationSeconds <= 0.0)
        currentPositionSeconds = juce::jmax(0.0, positionInSeconds);
    else
        currentPositionSeconds = juce::jlimit(0.0, totalDurationSeconds, positionInSeconds);
    
    // Find the event index for this position
    currentEventIndex = 0;
    for (int i = 0; i < combinedSequence.getNumEvents(); ++i)
    {
        if (combinedSequence.getEventPointer(i)->message.getTimeStamp() >= currentPositionSeconds)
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
    if (!midiLoaded || combinedSequence.getNumEvents() <= 0 || endSec <= startSec)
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

void MidiPlayer::seekWithStateChase(double positionSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    if (extendBeyondEnd.load() || totalDurationSeconds <= 0.0)
        currentPositionSeconds = juce::jmax(0.0, positionSeconds);
    else
        currentPositionSeconds = juce::jlimit(0.0, totalDurationSeconds, positionSeconds);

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
        if (msg.getTimeStamp() >= currentPositionSeconds)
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
            if (cc == 120 || cc == 123)
                activeCount[(size_t)ch].fill(0);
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
        else if (msg.isNoteOn(false))
        {
            const int note = msg.getNoteNumber();
            if (note >= 0 && note < 128)
            {
                activeCount[(size_t)ch][(size_t)note]++;
                activeVel[(size_t)ch][(size_t)note] = msg.getVelocity() / 127.0f;
            }
        }
        else if (msg.isNoteOff(true))
        {
            const int note = msg.getNoteNumber();
            if (note >= 0 && note < 128 && activeCount[(size_t)ch][(size_t)note] > 0)
                activeCount[(size_t)ch][(size_t)note]--;
        }
    }

    const bool shouldTriggerInternalSynth = renderInternalSynth.load();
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

void MidiPlayer::advancePositionWithoutReset(double positionSeconds)
{
    const juce::ScopedLock sl(playbackLock);
    if (extendBeyondEnd.load() || totalDurationSeconds <= 0.0)
        currentPositionSeconds = juce::jmax(0.0, positionSeconds);
    else
        currentPositionSeconds = juce::jlimit(0.0, totalDurationSeconds, positionSeconds);

    const int numEvents = combinedSequence.getNumEvents();
    currentEventIndex = numEvents;
    for (int i = 0; i < numEvents; ++i)
    {
        if (combinedSequence.getEventPointer(i)->message.getTimeStamp() >= currentPositionSeconds)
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
    if (!playing || !midiLoaded)
    {
        buffer.clear();
        return;
    }

    const bool shouldRenderSynth = renderInternalSynth.load();
    if (shouldRenderSynth)
        buffer.clear();
    
    // Calculate time advance for this block
    double blockDurationSeconds = numSamples / sampleRate;
    double endPositionSeconds = currentPositionSeconds + (blockDurationSeconds * tempoMultiplier);
    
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
        double offsetSeconds = eventTime - currentPositionSeconds;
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
    currentPositionSeconds = endPositionSeconds;
    
    // Check for end of file (keep running freely when recording is armed so tracks aren't capped to 1 bar)
    if (!extendBeyondEnd.load() && currentPositionSeconds >= totalDurationSeconds)
    {
        playing = false;
        currentPositionSeconds = 0.0;
        currentEventIndex = 0;
        resetBankSelectState();
        synth.allNotesOff(0, true);
        DBG("MidiPlayer: Playback finished");
    }
}

} // namespace mmg
