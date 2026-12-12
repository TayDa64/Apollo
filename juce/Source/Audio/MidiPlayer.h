/*
  ==============================================================================
    MidiPlayer.h
    
    Handles MIDI file loading and playback through a Synthesiser.
    
    Task 0.4: JUCE MIDI Playback Research
  ==============================================================================
*/

#pragma once

#include <array>
#include <cstdint>

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "SimpleSynthVoice.h"

namespace mmg
{

//==============================================================================
/**
    Listener interface for receiving MIDI events from MidiPlayer.
    This allows external systems (like AudioEngine's Tracks) to respond
    to MIDI events during playback.
*/
class MidiPlayerListener
{
public:
    virtual ~MidiPlayerListener() = default;
    
    /** Called when a note-on event should trigger.
        @param channel  0-based track index (derived from MIDI channel - 1)
        @param note     MIDI note number (0-127)
        @param velocity Note velocity (0.0-1.0) */
    virtual void midiNoteOn(int channel, int note, float velocity) = 0;
    
    /** Called when a note-off event should trigger.
        @param channel  0-based track index (derived from MIDI channel - 1)
        @param note     MIDI note number (0-127) */
    virtual void midiNoteOff(int channel, int note) = 0;

    /** Called when a playback-time program-change event occurs.
        @param channel  0-based track index (derived from MIDI channel - 1)
        @param program  MIDI program number (0-127)
        @param bank     Effective MIDI bank number (0-16383), derived from CC0 (MSB) and CC32 (LSB) */
    virtual void midiProgramChange(int channel, int program, int bank) = 0;

    /** Sample-accurate note-on forwarding (default delegates to midiNoteOn). */
    virtual void midiNoteOnAtOffset(int channel, int note, float velocity, int sampleOffset)
    {
        juce::ignoreUnused(sampleOffset);
        midiNoteOn(channel, note, velocity);
    }

    /** Sample-accurate note-off forwarding (default delegates to midiNoteOff). */
    virtual void midiNoteOffAtOffset(int channel, int note, int sampleOffset)
    {
        juce::ignoreUnused(sampleOffset);
        midiNoteOff(channel, note);
    }

    /** Called when a pitch-wheel event occurs during playback.
        @param channel         0-based track index (derived from MIDI channel - 1)
        @param pitchWheelValue 14-bit pitch wheel position (0-16383, center 8192)
        @param sampleOffset    Sample offset within the current audio block */
    virtual void midiPitchWheel(int channel, int pitchWheelValue, int sampleOffset = 0)
    {
        juce::ignoreUnused(channel, pitchWheelValue, sampleOffset);
    }

    /** Called when a control-change event occurs during playback.
        @param channel          0-based track index (derived from MIDI channel - 1)
        @param controllerNumber MIDI CC number (0-127)
        @param controllerValue  MIDI CC value (0-127)
        @param sampleOffset     Sample offset within the current audio block */
    virtual void midiControlChange(int channel, int controllerNumber, int controllerValue, int sampleOffset = 0)
    {
        juce::ignoreUnused(channel, controllerNumber, controllerValue, sampleOffset);
    }

    /** Called when a channel pressure or poly aftertouch event occurs during playback.
        @param channel      0-based track index (derived from MIDI channel - 1)
        @param pressure01   Normalized pressure (0.0-1.0)
        @param sampleOffset Sample offset within the current audio block */
    virtual void midiAftertouch(int channel, float pressure01, int sampleOffset = 0)
    {
        juce::ignoreUnused(channel, pressure01, sampleOffset);
    }
};

//==============================================================================
/**
    MidiPlayer loads and plays MIDI files through a Synthesiser.
    
    Responsibilities:
    - Load MIDI files from disk
    - Schedule MIDI events for playback
    - Manage synthesizer voices
    - Track playback position
    - Notify listeners of MIDI events for external instrument playback
    
    Usage:
        MidiPlayer player;
        player.prepareToPlay(sampleRate, bufferSize);
        player.loadMidiFile(midiFile);
        player.setMidiListener(&audioEngine); // Route events to tracks
        player.setPlaying(true);
        // In audio callback:
        player.renderNextBlock(buffer, numSamples);
*/
class MidiPlayer
{
public:
    //==========================================================================
    MidiPlayer();
    ~MidiPlayer() = default;
    
    //==========================================================================
    // Preparation
    //==========================================================================
    
    /** Prepare for playback. Must be called before rendering. */
    void prepareToPlay(double sampleRate, int samplesPerBlock);
    
    /** Release resources when done */
    void releaseResources();
    
    //==========================================================================
    // MIDI File Loading
    //==========================================================================
    
    /** Load a MIDI file for playback.
        @returns true if loaded successfully */
    bool loadMidiFile(const juce::File& file);

    /** Set MIDI data directly from memory */
    void setMidiData(const juce::MidiFile& midi);

    /** Swap MIDI data in place without pausing playback or rewinding currentPositionSeconds.
        All parsing, merging, sorting, and duration calculation happen outside playbackLock. */
    void setMidiDataPreservingPosition(const juce::MidiFile& midi, bool allowExtendBeyondEnd);
    
    /** Clear the currently loaded MIDI data */
    void clearMidiFile();
    
    /** Check if a MIDI file is loaded */
    bool hasMidiLoaded() const { return midiLoaded.load(std::memory_order_acquire); }
    
    /** Get the file that was loaded */
    juce::File getLoadedFile() const { return loadedFile; }
    
    //==========================================================================
    // Playback Control
    //==========================================================================
    
    /** Start/stop playback */
    void setPlaying(bool shouldPlay);
    
    /** Check if currently playing */
    bool isPlaying() const { return playing; }
    
    /** Set playback position in seconds */
    void setPosition(double positionInSeconds);

    /** Scan combinedSequence and return a 16-bit channel mask (bit ch = 0-based MIDI channel)
        of all channels that have at least one NoteOn (velocity > 0) whose duration overlaps
        the half-open interval [startSec, endSec). */
    uint16_t getActiveNoteChannelMask(double startSec, double endSec) const;

    /** Seek to positionSeconds while chasing MIDI state over [0, positionSeconds):
        restores Bank Select (CC0/CC32), latest ProgramChange, tracked CCs (1, 5, 7, 10, 11,
        64, 65, 74), PitchWheel, and triggers midiNoteOnAtOffset(..., 0) for notes still
        sustaining at positionSeconds. Sets currentEventIndex to first event >= positionSeconds. */
    void seekWithStateChase(double positionSeconds);

    /** Chase MIDI controller and program state over [0, positionInSeconds) without triggering
        any notes (safe to call while stopped or scrubbing): restores Bank Select (CC0/CC32),
        latest ProgramChange, tracked CCs (1, 5, 7, 10, 11, 64, 65, 74), and PitchWheel via
        listener callbacks, and aligns currentPositionSeconds and currentEventIndex. */
    void chaseControllersToPosition(double positionInSeconds);

    /** Advance currentPositionSeconds and update currentEventIndex to the first event at
        >= positionSeconds WITHOUT silencing voices or resetting bank/controller state. */
    void advancePositionWithoutReset(double positionSeconds);
    
    /** Get current playback position in seconds */
    double getPosition() const { return currentPositionSeconds.load(std::memory_order_acquire); }
    
    /** Get total duration of loaded MIDI in seconds */
    double getTotalDuration() const { return totalDurationSeconds.load(std::memory_order_acquire); }
    
    /** Set tempo multiplier (1.0 = normal speed) */
    void setTempoMultiplier(double multiplier) { tempoMultiplier = multiplier; }

    /** Allow playback/seeking past totalDurationSeconds (e.g. while recording new bars). */
    void setExtendBeyondEnd(bool shouldExtend) { extendBeyondEnd.store(shouldExtend); }
    bool isExtendBeyondEnd() const { return extendBeyondEnd.load(); }
    
    //==========================================================================
    // Audio Rendering
    //==========================================================================
    
    /** Render audio for the next block.
        Call this from your audio callback. */
    void renderNextBlock(juce::AudioBuffer<float>& buffer, int numSamples);
    
    //==========================================================================
    // Properties
    //==========================================================================
    
    /** Get the number of tracks in loaded MIDI */
    int getNumTracks() const { return cachedNumTracks.load(std::memory_order_acquire); }
    
    /** Get number of MIDI events in the combined sequence */
    int getNumEvents() const { return cachedNumEvents.load(std::memory_order_acquire); }
    
    /** Get time signature (if available) */
    int getTimeSignatureNumerator() const { return timeSignatureNumerator; }
    int getTimeSignatureDenominator() const { return timeSignatureDenominator; }
    
    /** Get BPM (detected or from MIDI) */
    double getBPM() const { return bpm; }

    /** Get initial GM program number (0-127, or -1 if none) for a 0-based MIDI channel. */
    int getInitialChannelProgram(int channelIndex) const;

    /** Get initial bank number (default 0, or 128 for drum channel 9) for a 0-based MIDI channel. */
    int getInitialChannelBank(int channelIndex) const;
    
    /** Get last max sample level (for debug display) */
    float getLastMaxSample() const { return lastMaxSample.load(); }
    
    /** Get events processed in last block */
    int getLastEventsInBlock() const { return lastEventsInBlock.load(); }
    
    //==========================================================================
    // Listener for external instrument routing
    //==========================================================================
    
    /** Set the MIDI listener for routing events to external instruments.
        This allows Track SamplerInstruments to receive MIDI notes.
        @param listener  The listener to notify of MIDI events (or nullptr to disable) */
    void setMidiListener(MidiPlayerListener* listener) { midiListener = listener; }

    /** Enable/disable MidiPlayer's internal sine-wave synth rendering.
        When disabled, MidiPlayer still advances time and routes MIDI note events
        to the MidiPlayerListener, but outputs silence (AudioEngine tracks provide audio). */
    void setRenderInternalSynth(bool shouldRender) { renderInternalSynth.store(shouldRender); }

    /** Check whether internal synth rendering is enabled. */
    bool getRenderInternalSynth() const { return renderInternalSynth.load(); }
    
    /** Check if external instrument routing is enabled */
    bool hasExternalInstruments() const { return midiListener != nullptr; }

private:
    static constexpr int numMidiChannels { 16 };

    struct ParsedMidiData
    {
        juce::MidiFile midiFile;
        juce::MidiMessageSequence combinedSequence;
        double bpm { 120.0 };
        int timeSignatureNumerator { 4 };
        int timeSignatureDenominator { 4 };
        double totalDurationSeconds { 0.0 };
        std::array<int, numMidiChannels> initialChannelProgram {};
        std::array<int, numMidiChannels> initialChannelBank {};
    };

    //==========================================================================
    // Internal Methods
    //==========================================================================
    
    static ParsedMidiData parseMidiData(const juce::MidiFile& sourceMidi);
    void processNextMidiEvents(int numSamples);
    void setupSynthesiser();

    void resetBankSelectState();
    void rebuildBankSelectStateUpToEventIndex(int eventIndex);
    void applyBankSelectMessage(const juce::MidiMessage& msg);
    int getEffectiveBankForChannelIndex(int channelIndex) const;
    void chaseStateLocked(double positionSeconds, bool triggerSustainingNotes);
    
    //==========================================================================
    // Members
    //==========================================================================
    
    // Synthesiser for audio generation
    juce::Synthesiser synth;
    
    // MIDI data
    juce::MidiFile midiFile;
    juce::MidiMessageSequence combinedSequence; // All tracks merged
    juce::File loadedFile;
    std::atomic<bool> midiLoaded { false };
    std::atomic<int> cachedNumTracks { 0 };
    std::atomic<int> cachedNumEvents { 0 };
    
    // Playback state
    mutable juce::CriticalSection playbackLock;
    std::atomic<bool> playing { false };
    std::atomic<double> currentPositionSeconds { 0.0 };
    int currentEventIndex { 0 };
    std::atomic<double> totalDurationSeconds { 0.0 };
    
    // Audio settings
    double sampleRate { 44100.0 };
    int samplesPerBlock { 512 };
    double tempoMultiplier { 1.0 };
    
    // Metadata
    double bpm { 120.0 };
    int timeSignatureNumerator { 4 };
    int timeSignatureDenominator { 4 };
    
    // Debug tracking
    std::atomic<float> lastMaxSample { 0.0f };
    std::atomic<int> lastEventsInBlock { 0 };

    // Whether to render internal fallback synth audio
    std::atomic<bool> renderInternalSynth { true };
    // Whether playback/position can extend past totalDurationSeconds while recording
    std::atomic<bool> extendBeyondEnd { false };
    
    // Voice count
    static constexpr int numVoices { 16 };
    
    // External instrument listener (for routing to Track SamplerInstruments)
    MidiPlayerListener* midiListener { nullptr };

    // Bank Select state (per MIDI channel) for bounded SF2 preset switching.
    // Only CC0 (Bank Select MSB) and CC32 (Bank Select LSB) are tracked.
    std::array<std::atomic<int>, numMidiChannels> bankSelectMsb;
    std::array<std::atomic<int>, numMidiChannels> bankSelectLsb;
    std::array<int, numMidiChannels> initialChannelProgram;
    std::array<int, numMidiChannels> initialChannelBank;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiPlayer)
};

} // namespace mmg
