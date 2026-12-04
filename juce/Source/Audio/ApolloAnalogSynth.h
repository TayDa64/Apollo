/*
  ==============================================================================

    ApolloAnalogSynth.h

    Built-in Expressive Virtual-Analog DSP Synthesizer ("Apollo Analog")
    for warm, studio-grade Leads, Moog Synth Bass, Pads, Brass, Clav, and Keys.

    Pure JUCE C++ (juce_audio_basics + juce_dsp, zero external dependencies).
    Real-time audio-callback safe: zero heap allocations, zero blocking locks,
    and guaranteed finite, safely clamped output in renderNextBlock/processBlock.

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace mmg
{

//==============================================================================
/**
    Built-in Virtual-Analog Synthesizer with 8 curated factory presets.

    DSP Architecture:
    - Dual PolyBLEP / PolyBLAMP anti-aliased oscillators (Sine, Triangle, Saw, Pulse)
      plus optional -1 octave sub-sine and velocity-sensitive bell transient harmonic.
    - True monophonic legato note stack with continuous exponential portamento glide,
      plus 8-voice polyphonic voice allocation with sustain-pedal hold.
    - Per-voice 24 dB/oct Moog Ladder Filter (juce::dsp::LadderFilter<float>, LPF24)
      with dedicated filter ADSR, keyboard tracking, velocity sensitivity, and CC74 control.
    - Per-voice organic analog pitch/filter micro-drift and delayed vibrato LFO + CC1.
    - Stereo analog chorus (dual offset juce::dsp::Chorus<float>), gentle mid-band
      presence shaping, soft-clip analog saturation, DC blocker, and NaN/Inf safety clamp.

    Buffer Semantics:
    - renderNextBlock(...) and processBlock(...) ADD synthesized audio into the
      destination buffer (matching juce::Synthesiser / SF2Instrument convention).
*/
class ApolloAnalogSynth
{
public:
    //==========================================================================
    struct PresetInfo
    {
        juce::String id;
        juce::String displayName;
        juce::String family;
        juce::String canonicalRole;
    };

    static constexpr int kNumFactoryPresets = 8;
    static constexpr int kMaxVoices = 8;
    static constexpr int kInternalBlockSize = 64;

    //==========================================================================
    ApolloAnalogSynth();
    ~ApolloAnalogSynth() = default;

    //==========================================================================
    // Static Preset Discovery & Role Matching
    //==========================================================================

    /** Returns true if instrumentId uses the "analog:<preset>" scheme. */
    static bool isApolloAnalogId(const juce::String& instrumentId);

    /** Returns metadata for all 8 curated factory presets. */
    static std::vector<PresetInfo> getFactoryPresets();

    /** Suggests a matching "analog:*" preset ID for a role/track name and optional genre.
        Returns an empty string when the role does not map to an analog synth preset
        (for example drums, acoustic guitar, or orchestral strings). */
    static juce::String suggestPresetForRole(const juce::String& roleOrTrackName,
                                             const juce::String& genre = {});

    //==========================================================================
    // Lifecycle & Preset Selection
    //==========================================================================

    /** Prepare DSP state for playback at the given sample rate and maximum block size.
        Call on the non-audio thread (or when audio is stopped) before streaming. */
    void prepare(double sampleRate, int maxBlockSize);

    /** Convenience alias matching SF2Instrument::prepareToPlay. */
    void prepareToPlay(double sampleRate, int maxBlockSize) { prepare(sampleRate, maxBlockSize); }

    /** Reset all voices, filters, chorus delay lines, and expressive envelopes.
        Safe to call from either audio or message thread. */
    void reset();

    /** Load one of the 8 factory presets by exact ID (case-insensitive, trimmed).
        Lock-free and safe to call from the message thread while audio is streaming.
        @returns true if presetId matched a factory preset. */
    bool loadPresetById(const juce::String& presetId);

    /** Returns the currently selected factory preset ID. */
    juce::String getCurrentPresetId() const;

    /** Returns full metadata for the currently selected factory preset. */
    PresetInfo getCurrentPresetInfo() const;

    //==========================================================================
    // Real-Time Performance & MIDI Control (Lock-Free, Zero Allocations)
    //==========================================================================

    /** Trigger a note on (midiNote 0..127, velocity 0.0..1.0). */
    void noteOn(int midiNote, float velocity);

    /** Trigger a note off (midiNote 0..127). Respects sustain pedal (CC64). */
    void noteOff(int midiNote);

    /** Release all active and sustained notes smoothly. */
    void allNotesOff();

    /** Immediately silence all voices and clear delay tails. */
    void allSoundOff();

    /** Set 14-bit MIDI pitch wheel value (0..16383, center 8192). */
    void setPitchBend(int pitchWheelValue14Bit);

    /** Set normalized bipolar pitch bend (-1.0..+1.0). */
    void setPitchBendNormalized(float bipolarValue);

    /** Set pitch bend sensitivity in semitones (default 2.0, clamped 0..24). */
    void setPitchBendRange(float semitones);

    /** Handle MIDI Control Change:
        - CC1   Mod Wheel (vibrato depth + subtle brightness)
        - CC5   Portamento Time (0..127; overrides preset glide time)
        - CC7   Channel Volume (0..127, default 127 = unity)
        - CC11  Expression (0..127, default 127 = unity)
        - CC64  Sustain Pedal (>= 64 hold, < 64 release)
        - CC65  Portamento On/Off (>= 64 on, < 64 off)
        - CC74  Filter Cutoff / Brightness (0..127, 64 = preset neutral)
        - CC120 All Sound Off
        - CC121 Reset All Controllers
        - CC123 All Notes Off */
    void setController(int ccNumber, int ccValue);

    /** Master linear output gain (default 1.0, clamped 0.0..4.0). */
    void setGain(float newGain) noexcept;
    float getGain() const noexcept { return masterGainAtomic.load(std::memory_order_relaxed); }

    //==========================================================================
    // Audio Rendering (Audio-Thread Safe: Zero Allocations, Zero Blocking Locks)
    //==========================================================================

    /** Render synthesized audio and ADD it into outputBuffer over [startSample, startSample + numSamples),
        processing sample-accurate MIDI events from midiMessages. */
    void renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                         const juce::MidiBuffer& midiMessages,
                         int startSample,
                         int numSamples);

    /** Render synthesized audio without an external MidiBuffer and ADD it into outputBuffer.
        Matches SF2Instrument::renderNextBlock / SFZInstrument::renderNextBlock convention. */
    void renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                         int startSample,
                         int numSamples);

    /** Convenience wrapper: renders and ADDS synthesized audio into buffer across all samples. */
    void processBlock(juce::AudioBuffer<float>& buffer,
                      const juce::MidiBuffer& midiMessages);

    //==========================================================================
    // Lock-Free State Inspection (for UI / Diagnostics / Tests)
    //==========================================================================

    int getPitchBend() const noexcept { return pitchWheelAtomic.load(std::memory_order_relaxed); }
    float getPitchBendRange() const noexcept { return pitchRangeAtomic.load(std::memory_order_relaxed); }
    int getModWheel() const noexcept { return modWheelAtomic.load(std::memory_order_relaxed); }
    int getExpression() const noexcept { return expressionAtomic.load(std::memory_order_relaxed); }
    bool isSustainActive() const noexcept { return sustainAtomic.load(std::memory_order_relaxed); }
    bool isPortamentoEnabled() const noexcept { return portamentoEnabledAtomic.load(std::memory_order_relaxed); }
    int getPortamentoTime() const noexcept { return portamentoTimeAtomic.load(std::memory_order_relaxed); }
    int getCutoffController() const noexcept { return cutoffCcAtomic.load(std::memory_order_relaxed); }
    int getActiveVoiceCount() const noexcept { return activeVoiceCountAtomic.load(std::memory_order_relaxed); }

private:
    //==========================================================================
    enum class OscWave : uint8_t
    {
        Sine = 0,
        Triangle = 1,
        Saw = 2,
        Pulse = 3
    };

    struct PresetParams
    {
        const char* id;
        const char* displayName;
        const char* family;
        const char* canonicalRole;

        bool monophonic;
        bool alwaysGlide;
        float glideMs;

        OscWave osc1Wave;
        float osc1Mix;
        float osc1PulseWidth;
        float osc1DetuneCents;

        OscWave osc2Wave;
        float osc2Mix;
        float osc2PulseWidth;
        float osc2DetuneCents;
        float osc2SemitoneOffset;

        float subSineMix;
        float bellTransientMix;
        float bellDecaySec;

        float ampAttackSec;
        float ampDecaySec;
        float ampSustain;
        float ampReleaseSec;

        float filterCutoffHz;
        float filterResonance;
        float filterDrive;
        float filterEnvDepthHz;
        float filterKeyTrack;
        float velocityToFilter;
        float filterAttackSec;
        float filterDecaySec;
        float filterSustain;
        float filterReleaseSec;

        float vibratoRateHz;
        float vibratoDelaySec;
        float vibratoRampSec;
        float vibratoBaseSemitones;
        float vibratoModWheelSemitones;

        float analogDriftCents;
        float filterDriftHz;

        float presenceFreqHz;
        float presenceGainDb;
        float presenceQ;

        float chorusMix;
        float chorusRateHz;
        float chorusDepth;
        float chorusCentreDelayMs;
        float chorusFeedback;

        float stereoSpread;
        float saturationDrive;
        float outputGain;
    };

    //==========================================================================
    struct Voice
    {
        bool active = false;
        bool sustainedByPedal = false;
        int midiNote = -1;
        uint64_t ageOrder = 0;

        float velocity = 0.0f;
        float targetVelocity = 0.0f;

        double currentMidiNote = 60.0;
        double targetMidiNote = 60.0;

        double phase1 = 0.0;
        double phase2 = 0.0;
        double phaseSub = 0.0;
        double phaseBell = 0.0;
        float bellEnv = 0.0f;

        double vibratoPhase = 0.0;
        double noteAgeSec = 0.0;

        double driftPhaseA = 0.0;
        double driftPhaseB = 0.0;

        float panL = 0.70710678f;
        float panR = 0.70710678f;

        juce::ADSR ampEnv;
        juce::ADSR filterEnv;
        juce::dsp::LadderFilter<float> filter;
    };

    struct MonoNoteEntry
    {
        int note = -1;
        float velocity = 0.0f;
        bool sustained = false;
    };

    //==========================================================================
    enum class EventKind : uint8_t
    {
        NoteOn = 0,
        NoteOff = 1,
        AllNotesOff = 2,
        AllSoundOff = 3,
        PitchBend = 4,
        PitchRange = 5,
        ControlChange = 6,
        Reset = 7
    };

    struct PendingEvent
    {
        EventKind kind { EventKind::NoteOn };
        int param1 { 0 };
        float param2 { 0.0f };
    };

    struct BiquadFilter
    {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
        float z1 = 0.0f;
        float z2 = 0.0f;
        bool enabled = false;

        void reset() noexcept
        {
            z1 = 0.0f;
            z2 = 0.0f;
        }

        void configurePeaking(double sampleRate, float freqHz, float q, float gainDb) noexcept;

        float processSample(float x) noexcept
        {
            if (!enabled)
                return x;
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    struct DcBlocker
    {
        float prevX = 0.0f;
        float prevY = 0.0f;
        float r = 0.997f;

        void setSampleRate(double sampleRate) noexcept;
        void reset() noexcept
        {
            prevX = 0.0f;
            prevY = 0.0f;
        }

        float processSample(float x) noexcept
        {
            const float y = x - prevX + r * prevY;
            prevX = x;
            prevY = y;
            return y;
        }
    };

    //==========================================================================
    static const std::array<PresetParams, kNumFactoryPresets>& getPresetTable();
    static int findPresetIndexById(const juce::String& presetId);

    void enqueueEvent(EventKind kind, int param1, float param2) noexcept;
    void drainPendingEvents() noexcept;
    void handleMidiMessage(const juce::MidiMessage& msg) noexcept;

    void syncPresetOnAudioThread() noexcept;
    void applyPresetParameters(int presetIdx) noexcept;
    void resetAudioStateInternal() noexcept;

    void triggerNoteOnAudio(int midiNote, float velocity) noexcept;
    void triggerNoteOffAudio(int midiNote) noexcept;
    void triggerAllNotesOffAudio() noexcept;
    void triggerAllSoundOffAudio() noexcept;
    void handleControlChangeAudio(int ccNumber, int ccValue) noexcept;
    void resetControllersAudio() noexcept;
    void releaseSustainedNotesAudio() noexcept;

    float getEffectiveGlideSeconds() const noexcept;
    float computeVoiceTargetCutoff(const Voice& v, float filterEnvValue, float filterDriftHz) const noexcept;
    void renderSubBlock(float* destL, float* destR, int numSamples) noexcept;
    void updateActiveVoiceCountAtomic() noexcept;

    static float generateOscillator(OscWave wave, double phase, double dt, float pulseWidth) noexcept;
    static float polyBlep(double t, double dt) noexcept;
    static float polyBlamp(double t, double dt) noexcept;
    static double midiNoteToHz(double midiNote) noexcept;

    //==========================================================================
    static constexpr size_t kEventQueueCapacity = 512;
    static constexpr uint32_t kEventQueueMask = static_cast<uint32_t>(kEventQueueCapacity - 1);
    static constexpr size_t kMonoStackCapacity = 16;

    double currentSampleRate = 44100.0;
    int preparedMaxBlockSize = kInternalBlockSize;

    // Lock-free command queue (message thread -> audio thread)
    std::array<PendingEvent, kEventQueueCapacity> eventQueue {};
    std::atomic<uint32_t> eventWriteIdx { 0 };
    std::atomic<uint32_t> eventReadIdx { 0 };

    // Lock-free atomic state mirrors
    std::atomic<int> requestedPresetIndex { 0 };
    std::atomic<float> masterGainAtomic { 1.0f };
    std::atomic<int> pitchWheelAtomic { 8192 };
    std::atomic<float> pitchRangeAtomic { 2.0f };
    std::atomic<int> modWheelAtomic { 0 };
    std::atomic<int> expressionAtomic { 127 };
    std::atomic<bool> sustainAtomic { false };
    std::atomic<bool> portamentoEnabledAtomic { false };
    std::atomic<int> portamentoTimeAtomic { -1 };
    std::atomic<int> cutoffCcAtomic { 64 };
    std::atomic<int> activeVoiceCountAtomic { 0 };

    // Audio-thread active preset and performance state
    int activePresetIndex = -1;
    PresetParams activePreset {};

    std::array<Voice, kMaxVoices> voices {};
    std::array<MonoNoteEntry, kMonoStackCapacity> monoStack {};
    int monoStackCount = 0;
    int lastPlayedMidiNote = -1;
    uint64_t voiceAgeCounter = 0;

    // Audio-thread controller states & smoothers
    float pitchBendTarget = 0.0f;     // -1.0 .. +1.0
    float pitchBendSmoothed = 0.0f;
    float pitchRangeSemitones = 2.0f;

    float modWheelTarget = 0.0f;      // 0.0 .. 1.0
    float modWheelSmoothed = 0.0f;

    float volumeTarget = 1.0f;        // from CC7
    float volumeSmoothed = 1.0f;

    float expressionTarget = 1.0f;    // from CC11
    float expressionSmoothed = 1.0f;

    float cutoffCcTarget = 64.0f;     // 0 .. 127, 64 neutral
    float cutoffCcSmoothed = 64.0f;

    bool sustainPedalDown = false;
    bool portamentoEnabled = false;
    int portamentoTimeOverrideCc = -1; // -1 = use preset glideMs

    float controlSmootherCoeff = 0.002f;

    // Pre-allocated internal scratch buffers (fixed size, zero audio-thread heap allocs)
    std::array<float, kInternalBlockSize> voiceScratch {};
    std::array<float, kInternalBlockSize> mixScratchL {};
    std::array<float, kInternalBlockSize> mixScratchR {};

    // Master bus DSP (mid presence, true-stereo dual-LFO chorus, DC blocker)
    BiquadFilter presenceL;
    BiquadFilter presenceR;
    juce::dsp::Chorus<float> chorusL;
    juce::dsp::Chorus<float> chorusR;
    DcBlocker dcBlockerL;
    DcBlocker dcBlockerR;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ApolloAnalogSynth)
};

} // namespace mmg
