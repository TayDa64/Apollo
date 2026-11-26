/*
  ==============================================================================

    MpcPadSampler.h

    Real-time 16-pad Akai MPC-style polyphonic sampler engine with per-pad
    sample/instrument loading, key & MIDI note mapping, and .xpm kit parsing.

    Phase 1 foundation (Round 2 Part 1, Slice 2):
    - 16 Bank A pads (architecturally ready for multi-bank expansion)
    - Per-pad WAV/AIFF/FLAC/OGG/MP3 sample playback with volume, pan, tune
    - Expansion instrument zone assignment per pad
    - Akai MPC .xpm DrumProgram & Keygroup kit loader
    - Staged Phase 2 fields: chop start/end fractions, mute/choke group

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "ExpansionInstrumentLoader.h"
#include <array>
#include <memory>

namespace mmg
{

//==============================================================================
enum class MpcPadSourceType
{
    TrackNote = 0,   // Triggers active Piano Roll track at pad's MIDI note
    SampleFile = 1,  // Plays loaded audio file sample
    Instrument = 2   // Plays sample zone from expansion/catalog instrument
};

//==============================================================================
struct MpcPadConfig
{
    int padIndex = 0;                 // 0..15 (Bank A: A01..A16)
    juce::String name;                // Display name on pad
    int midiNote = 36;                // MIDI note (0..127)
    int keyCode = 0;                  // Uppercase ASCII/JUCE keyCode for QWERTY trigger (0 = unmapped)
    MpcPadSourceType sourceType = MpcPadSourceType::TrackNote;
    juce::String samplePath;          // Full path if SampleFile or XPM sample
    juce::String instrumentId;        // Expansion/catalog instrument ID if Instrument
    int rootNote = 36;                // Natural pitch MIDI note for sample/instrument
    float volume = 1.0f;              // 0.0 .. 1.5
    float pan = 0.0f;                 // -1.0 (L) .. 0.0 (C) .. +1.0 (R)
    float tuneSemitones = 0.0f;       // -12.0 .. +12.0 semitones

    // Staged cleanly for Round 2 Part 2 (sample chopping & choke groups)
    int muteGroup = 0;                // 0 = none (preserved from .xpm)
    float sampleStartFrac = 0.0f;     // 0.0 .. 1.0
    float sampleEndFrac = 1.0f;       // 0.0 .. 1.0
};

//==============================================================================
struct MpcPadSampleData
{
    juce::AudioBuffer<float> buffer;
    double sampleRate = 44100.0;
    int lengthInSamples = 0;
    juce::String sampleName;
    juce::File sourceFile;
};

//==============================================================================
struct MpcXpmLoadResult
{
    bool success = false;
    juce::String programName;
    juce::String programType;         // "DrumProgram", "Drum", "Keygroup"
    int padsLoaded = 0;
    int missingSamples = 0;
    juce::String errorMessage;
};

//==============================================================================
class MpcPadSampler
{
public:
    static constexpr int numPads = 16;
    static constexpr int maxVoices = 32;

    MpcPadSampler();
    ~MpcPadSampler() = default;

    //==========================================================================
    // Audio lifecycle
    //==========================================================================
    void prepareToPlay(double sampleRate, int samplesPerBlock);
    void releaseResources();
    void renderNextBlock(juce::AudioBuffer<float>& outputBuffer, int startSample, int numSamples);
    void allNotesOff();

    //==========================================================================
    // Pad configuration & defaults
    //==========================================================================
    static MpcPadConfig createDefaultPadConfig(int padIndex);
    static juce::String keyCodeToDisplayName(int keyCode);

    /** Map a physical Windows ten-key numpad scan code + extended flag (when NumLock is OFF)
        to its visual 4x4 MPC pad index (0..15), or -1 if not one of the 16 numpad keys. */
    static int findPadIndexForNumpadScanCode(unsigned int scanCode,
                                             bool isExtended,
                                             unsigned int virtualKey = 0);

    /** Short badge label for the pad's ten-key numpad key (e.g. "0", "2", ".", "ENT", "/", "*", "-", "+"). */
    static juce::String getNumpadKeyBadgeForPad(int padIndex);

    void resetAllPadsToDefaults();
    void clearPadToTrackNote(int padIndex);
    void clearAllCustomSamples();

    MpcPadConfig getPadConfig(int padIndex) const;
    void setPadConfig(int padIndex, const MpcPadConfig& config);

    void setPadName(int padIndex, const juce::String& name);
    void setPadMidiNote(int padIndex, int midiNote);
    void setPadRootNote(int padIndex, int rootNote);
    void setPadMuteGroup(int padIndex, int muteGroup);
    void setPadKeyCode(int padIndex, int keyCode);
    void setPadVolume(int padIndex, float volume);
    void setPadPan(int padIndex, float pan);
    void setPadTuneSemitones(int padIndex, float semitones);

    bool hasCustomSample(int padIndex) const;
    bool hasAnyCustomSamples() const;

    /** Find pad index mapped to midiNote, or -1 if none. */
    int findPadIndexForMidiNote(int midiNote) const;

    /** Find pad index mapped to keyCode (case-insensitive ASCII), or -1 if none. */
    int findPadIndexForKeyCode(int keyCode) const;

    //==========================================================================
    // Sample / Instrument / .XPM loading (call from UI or worker thread)
    //==========================================================================
    bool loadSampleForPad(int padIndex,
                          const juce::File& audioFile,
                          juce::AudioFormatManager& formatManager,
                          const juce::String& customName = {},
                          int customRootNote = -1);

    bool loadInstrumentForPad(int padIndex,
                              const juce::String& instrumentId,
                              const ExpansionInstrumentLoader& loader,
                              juce::AudioFormatManager& formatManager);

    MpcXpmLoadResult loadXpmKit(const juce::File& xpmFile,
                                juce::AudioFormatManager& formatManager);

    //==========================================================================
    // Triggering (real-time safe)
    //==========================================================================
    /** Trigger a pad by index (0..15). Returns true if pad had a custom sample to play. */
    bool triggerPad(int padIndex, float velocity = 0.9f);

    /** Release a pad by index (currently one-shot friendly; smoothly stops if gated). */
    void releasePad(int padIndex);

    /** Trigger any pad mapped to midiNote that has a custom sample loaded.
        Returns true if at least one custom-sample pad was triggered. */
    bool triggerByMidiNote(int midiNote, float velocity);

    void releaseByMidiNote(int midiNote);

private:
    struct PadSlot
    {
        MpcPadConfig config;
        std::shared_ptr<const MpcPadSampleData> sample;
    };

    struct PadVoice
    {
        bool active = false;
        int padIndex = -1;
        int midiNote = 36;
        std::shared_ptr<const MpcPadSampleData> sample;
        double samplePosition = 0.0;
        double pitchRatio = 1.0;
        double endSamplePosition = 0.0;
        float leftGain = 0.0f;
        float rightGain = 0.0f;
        int ageSamples = 0;
        bool releasing = false;
        float envGain = 0.0f;
        float attackStep = 0.02f;
        float releaseStep = 0.002f;
    };

    static std::shared_ptr<const MpcPadSampleData> decodeSampleFile(const juce::File& file,
                                                                    juce::AudioFormatManager& formatManager);
    static juce::File resolveXpmSampleFile(const juce::File& xpmFile,
                                           const juce::String& rawPathOrName);

    void startVoiceLocked(int padIndex, const PadSlot& slot, float velocity);

    std::array<PadSlot, numPads> pads;
    std::array<PadVoice, maxVoices> voices;
    double currentSampleRate = 44100.0;
    mutable juce::CriticalSection samplerLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MpcPadSampler)
};

} // namespace mmg
