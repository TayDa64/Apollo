/*
  ==============================================================================

    MpcPadSampler.h

    Real-time 16-pad Akai MPC-style polyphonic sampler engine with per-pad
    sample/instrument loading, key & MIDI note mapping, sample chopping,
    mute/choke groups, ADSR + filter DSP, and .xpm kit import/export.

    Round 2 Part 2, Slice 2A:
    - Shared zero-copy chop source buffers (kMaxChopSourceSeconds = 120.0)
    - Exact int64_t sliceStartSample/sliceEndSample bounds + synced fractional coords
    - 3 ms anti-click end-of-slice ramp, safe interpolation bounds, Reverse playback
    - Per-pad ADSR (attackMs, decayMs, releaseMs) & 2-pole LPF (16-Level Filter)
    - Mute Groups (0=Off, 1..32 .xpm compatible) with 4 ms click-free choke fade
    - Per-pad Polyphony (Poly/Mono), unilateral muteTargets[4], padMuted,
      and Play Mode (OneShot vs NoteOn gated)
    - Canonical-path decodedCache in loadXpmKit() + extended .xpm tag import
      + Akai MPC 2.x Variant B .xpm export

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "ExpansionInstrumentLoader.h"
#include "MpcSampleChopper.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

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
enum class MpcPadPlayMode
{
    OneShot = 0,     // Plays full slice to end (ignores NoteOff)
    NoteOn  = 1      // Gated: NoteOff triggers release envelope
};

//==============================================================================
enum class MpcPadPolyphonyMode
{
    Poly = 0,        // Multiple overlapping voices allowed for this pad
    Mono = 1         // Retriggering this pad chokes its previous active voice(s) with 4 ms fade
};

//==============================================================================
struct MpcVoiceOverride
{
    float tuneSemitonesOffset = 0.0f;    // Added to pad's tuneSemitones (e.g. 16-Level Tune)
    float decayMsOverride = -1.0f;       // >= 0 overrides pad's decayMs (e.g. 16-Level Decay)
    float filterCutoffHzOverride = -1.0f; // > 0 overrides pad's filterCutoffHz (e.g. 16-Level Filter)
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
    float gainDb = 0.0f;              // -24.0 .. +24.0 dB (non-destructive baked/trim gain)
    float pan = 0.0f;                 // -1.0 (L) .. 0.0 (C) .. +1.0 (R)
    float tuneSemitones = 0.0f;       // -24.0 .. +24.0 semitones

    // Round 2 Part 2 (chopping, voice control, mute/choke, ADSR & filter)
    int muteGroup = 0;                // 0 = Off, 1..32 (.xpm compatible)
    std::array<int, 4> muteTargets { -1, -1, -1, -1 }; // Unilateral target pad indices (0..15, -1=Off)
    MpcPadPlayMode playMode = MpcPadPlayMode::OneShot;
    MpcPadPolyphonyMode polyphonyMode = MpcPadPolyphonyMode::Poly;
    bool padMuted = false;
    bool reverse = false;

    int64_t sliceStartSample = 0;     // Exact sample start bound (>= 0)
    int64_t sliceEndSample = 0;       // Exact sample end bound (<= 0 => full sample / use fractional bounds)
    float sampleStartFrac = 0.0f;     // 0.0 .. 1.0 (kept in sync with exact slice bounds)
    float sampleEndFrac = 1.0f;       // 0.0 .. 1.0

    float attackMs = 1.5f;            // 0.0 .. 5000.0 ms (anti-click minimum enforced in voice)
    float decayMs = 0.0f;             // 0.0 = Off (full sustain); >0 = percussive decay in ms
    float releaseMs = 25.0f;          // 2.0 .. 5000.0 ms (for NoteOn gated mode release)
    float filterCutoffHz = 20000.0f;  // 80.0 .. 20000.0 Hz (>= 19500 bypassed)
};

//==============================================================================
struct MpcPadSampleData
{
    juce::AudioBuffer<float> buffer;
    std::shared_ptr<const juce::AudioBuffer<float>> sharedBuffer;
    double sampleRate = 44100.0;
    int lengthInSamples = 0;
    juce::String sampleName;
    juce::File sourceFile;

    const juce::AudioBuffer<float>& getBuffer() const noexcept
    {
        return sharedBuffer != nullptr ? *sharedBuffer : buffer;
    }
};

//==============================================================================
struct MpcChopApplyOptions
{
    int startPadIndex = 0;
    int muteGroup = 1;
    float repitchSemitones = 0.0f;
    MpcPadPlayMode playMode = MpcPadPlayMode::OneShot;
    float bakedGainDb = 0.0f;
    bool bakedReverse = false;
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
    static constexpr int kMaxMuteGroup = 32;
    static constexpr int kNumMuteTargets = 4;
    static constexpr double kMaxPadSampleSeconds = 20.0;
    static constexpr double kMaxChopSourceSeconds = 120.0;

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

    /** Canonical path cache key so identical files share one decoded buffer zero-copy. */
    static juce::String makeCanonicalSampleCacheKey(const juce::File& file);

    /** Decode an audio file into an immutable shared MpcPadSampleData buffer. */
    static std::shared_ptr<const MpcPadSampleData> decodeSampleFile(const juce::File& file,
                                                                    juce::AudioFormatManager& formatManager,
                                                                    double maxSeconds = kMaxChopSourceSeconds);

    /** Zero-copy wrapper around an already-decoded immutable AudioBuffer (zero PCM copy, zero disk I/O). */
    static std::shared_ptr<MpcPadSampleData> wrapSharedAudioBuffer(
        std::shared_ptr<const juce::AudioBuffer<float>> buf,
        double sampleRate,
        const juce::String& sampleName,
        const juce::File& sourceFile = {});

    void resetAllPadsToDefaults();
    void clearPadToTrackNote(int padIndex);
    void clearAllCustomSamples();
    /** Shallow-copy all 16 pad configs and shared sample pointers from another sampler (zero PCM copy). */
    void copyPadSlotsFrom(const MpcPadSampler& other);

    MpcPadConfig getPadConfig(int padIndex) const;
    void setPadConfig(int padIndex, const MpcPadConfig& config);

    void setPadName(int padIndex, const juce::String& name);
    void setPadMidiNote(int padIndex, int midiNote);
    void setPadRootNote(int padIndex, int rootNote);
    void setPadMuteGroup(int padIndex, int muteGroup);
    void setPadMuteTargets(int padIndex, const std::array<int, kNumMuteTargets>& targets);
    void setPadMuteTarget(int padIndex, int slotIndex, int targetPadIndex);
    void setPadPlayMode(int padIndex, MpcPadPlayMode mode);
    void setPadPolyphonyMode(int padIndex, MpcPadPolyphonyMode mode);
    void setPadMuted(int padIndex, bool muted);
    bool isPadMuted(int padIndex) const;
    void setPadReverse(int padIndex, bool reverse);
    void setPadSliceBounds(int padIndex, int64_t startSample, int64_t endSample);
    void setPadSliceFractions(int padIndex, float startFrac, float endFrac);
    void setPadEnvelope(int padIndex, float attackMs, float decayMs, float releaseMs);
    void setPadFilterCutoffHz(int padIndex, float cutoffHz);
    void setPadKeyCode(int padIndex, int keyCode);
    void setPadVolume(int padIndex, float volume);
    void setPadGainDb(int padIndex, float gainDb);
    void setPadPan(int padIndex, float pan);
    void setPadTuneSemitones(int padIndex, float semitones);

    bool hasCustomSample(int padIndex) const;
    bool hasAnyCustomSamples() const;
    /** Returns true if at least one pad mapped to midiNote is muted and no unmuted custom-sample pad owns midiNote. */
    bool isMidiNoteMuted(int midiNote) const;
    /** Effective playback duration of a pad's custom sample slice in seconds (accounting for pitch/tune), or 0.0 if none. */
    double getPadSliceDurationSeconds(int padIndex) const;
    /** Compute final recorded MIDI note length in beats from hold duration, minimum step/tap floor, and optional slice cap. */
    static double computeHeldRecordedDurationBeats(double heldBeats,
                                                   double minBeats,
                                                   double maxSliceBeats,
                                                   bool isGatedPlayMode) noexcept;
    /** Canonical directory for user-saved reusable MPC Sample Kits / Instruments (.xpm). */
    static juce::File getDefaultUserKitsDirectory();
    /** Scan a user kits directory (defaults to Documents/Apollo/UserKits) for saved .xpm instruments. */
    static std::vector<juce::File> scanSavedUserKits(const juce::File& kitsDir = {});
    std::shared_ptr<const MpcPadSampleData> getPadSampleData(int padIndex) const;
    int getActiveVoiceCount() const;
    /** Lock-free O(1) check whether any pad playback voice is currently active (safe on audio thread). */
    bool hasActiveVoicesAtomic() const noexcept { return hasActiveVoicesFlag.load(std::memory_order_acquire); }

    /** Find pad index mapped to midiNote, or -1 if none. */
    int findPadIndexForMidiNote(int midiNote) const;

    /** Find pad index mapped to keyCode (case-insensitive ASCII), or -1 if none. */
    int findPadIndexForKeyCode(int keyCode) const;

    //==========================================================================
    // Sample / Instrument / Chop / .XPM loading & export (UI or worker thread)
    //==========================================================================
    bool loadSampleForPad(int padIndex,
                          const juce::File& audioFile,
                          juce::AudioFormatManager& formatManager,
                          const juce::String& customName = {},
                          int customRootNote = -1);

    /** Assign a pre-decoded immutable shared buffer to a pad (zero-copy for chops & cached reloads). */
    bool loadSharedSampleForPad(int padIndex,
                                std::shared_ptr<const MpcPadSampleData> sharedSample,
                                int64_t sliceStartSample = 0,
                                int64_t sliceEndSample = 0,
                                const juce::String& customName = {},
                                int customRootNote = -1);

    /** Assign multiple chop slices from one shared zero-copy buffer across consecutive pads.
        Returns number of pads populated. */
    int applyChopsToPads(std::shared_ptr<const MpcPadSampleData> sharedSample,
                         const std::vector<MpcChopSlice>& slices,
                         int startPadIndex = 0,
                         int muteGroupForChops = 1,
                         float repitchSemitones = 0.0f,
                         MpcPadPlayMode playMode = MpcPadPlayMode::OneShot);

    /** Assign multiple chop slices with explicit baked gainDb and reverse-order options.
        Returns number of pads populated. */
    int applyChopsToPads(std::shared_ptr<const MpcPadSampleData> sharedSample,
                         const std::vector<MpcChopSlice>& slices,
                         const MpcChopApplyOptions& options);

    bool loadInstrumentForPad(int padIndex,
                              const juce::String& instrumentId,
                              const ExpansionInstrumentLoader& loader,
                              juce::AudioFormatManager& formatManager);

    bool loadInstrumentForPad(int padIndex,
                              const InstrumentDefinition& def,
                              juce::AudioFormatManager& formatManager,
                              const juce::String& customName = {},
                              int customRootNote = -1);

    MpcXpmLoadResult loadXpmKit(const juce::File& xpmFile,
                                juce::AudioFormatManager& formatManager);

    /** Export current 16-pad bank as an Akai MPC 2.x Variant B Drum Program (.xpm). */
    bool exportXpmKit(const juce::File& xpmFile,
                      const juce::String& programName = {},
                      bool copySamplesAlongside = false) const;

    //==========================================================================
    // Triggering (real-time safe)
    //==========================================================================
    /** Trigger a pad by index (0..15). Returns true if pad had an unmuted custom sample to play. */
    bool triggerPad(int padIndex,
                    float velocity = 0.9f,
                    const MpcVoiceOverride& voiceOverride = {});

    /** Release a pad by index (triggers release envelope on NoteOn-mode voices; OneShot rings out). */
    void releasePad(int padIndex);

    /** Apply choke-group / mute-target / mono-pad fade to active custom-sample voices matching sourcePadIndex. */
    void chokeMatchingPads(int sourcePadIndex);

    /** Immediately choke all active voices currently sounding for a specific padIndex (e.g. live per-track Pad Mute). */
    void chokePadVoices(int padIndex);

    /** Trigger any unmuted pad mapped to midiNote that has a custom sample loaded.
        Returns true if at least one custom-sample pad was triggered. */
    bool triggerByMidiNote(int midiNote,
                           float velocity,
                           const MpcVoiceOverride& voiceOverride = {});

    /** Release any NoteOn-mode voices mapped to midiNote. */
    void releaseByMidiNote(int midiNote);

    //==========================================================================
    // Chop Editor Audition & Lazy Chop Preview Voice (thread-safe)
    //==========================================================================
    /** Start playing [startSample, endSample) of sharedSample for Chop Editor audition or Lazy Chop. */
    void startChopPreview(std::shared_ptr<const MpcPadSampleData> sharedSample,
                          int64_t startSample = 0,
                          int64_t endSample = 0,
                          bool loop = false,
                          float gain = 0.9f);

    /** Stop any active Chop Editor preview voice cleanly. */
    void stopChopPreview();

    /** Lock-free check whether Chop Editor preview is currently playing. */
    bool isChopPreviewPlaying() const noexcept { return chopPreviewActive.load(std::memory_order_relaxed); }

    /** Lock-free current sample position inside the previewed buffer (for waveform playhead & Lazy Chop). */
    int64_t getChopPreviewSamplePosition() const noexcept { return chopPreviewSamplePos.load(std::memory_order_relaxed); }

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
        int muteGroup = 0;
        MpcPadPlayMode playMode = MpcPadPlayMode::OneShot;
        bool reverse = false;
        std::shared_ptr<const MpcPadSampleData> sample;
        double samplePosition = 0.0;
        double sliceStartPosition = 0.0;
        double sliceEndPosition = 0.0;
        double endRampSamples = 132.0;
        double pitchRatio = 1.0;
        float leftGain = 0.0f;
        float rightGain = 0.0f;
        int ageSamples = 0;
        bool attackPhase = true;
        bool hasDecay = false;
        float decayCoeff = 1.0f;
        bool releasing = false;
        bool choking = false;
        float envGain = 0.0f;
        float attackStep = 0.02f;
        float releaseStep = 0.002f;
        float chokeStep = 0.0056f;
        bool filterActive = false;
        float filterAlpha = 1.0f;
        float lpL1 = 0.0f;
        float lpL2 = 0.0f;
        float lpR1 = 0.0f;
        float lpR2 = 0.0f;
    };

    static juce::File resolveXpmSampleFile(const juce::File& xpmFile,
                                           const juce::String& rawPathOrName);
    static void syncSliceBoundsAndFractions(MpcPadConfig& cfg, int totalLen);

    void chokeVoicesLocked(int padIndex, const PadSlot& slot);
    void startVoiceLocked(int padIndex,
                          const PadSlot& slot,
                          float velocity,
                          const MpcVoiceOverride& voiceOverride);

    struct ChopPreviewVoice
    {
        bool active = false;
        bool loop = false;
        std::shared_ptr<const MpcPadSampleData> sample;
        double samplePosition = 0.0;
        double startPosition = 0.0;
        double endPosition = 0.0;
        double pitchRatio = 1.0;
        float gain = 0.9f;
        float envGain = 0.0f;
        float attackStep = 0.02f;
        double endRampSamples = 132.0;
    };

    std::array<PadSlot, numPads> pads;
    std::array<PadVoice, maxVoices> voices;
    ChopPreviewVoice chopPreview;
    std::atomic<bool> hasActiveVoicesFlag { false };
    std::atomic<bool> chopPreviewActive { false };
    std::atomic<int64_t> chopPreviewSamplePos { 0 };
    double currentSampleRate = 44100.0;
    mutable juce::CriticalSection samplerLock;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MpcPadSampler)
};

} // namespace mmg
