/*
  ==============================================================================

    HybridInstrument.h

    Apollo Grand Hybrid Multi-Layer Instrument Engine (.apollo_inst / apollo_instrument_v1).
    Combines up to 4 layers of Apollo's 5 zero-dependency physical/DSP engines
    (ApolloAnalogSynth) and bundled FluidR3_GM SF2 programs (via zero-extra-RAM
    SF2Instrument::loadFromShared), unified by:
      - Key-range splits & smooth raised-cosine velocity crossfades
      - Per-layer TPT lowpass tone filters, pan, gain, transpose & detune
      - Articulation & Expression Engine:
          * Legato / Portamento note stack with smooth pitch glide
          * Expressive delayed Vibrato LFO + CC1 Mod-Wheel scaling
          * Acoustic Key-Release Noise synthesizer (Damper, Fret, KeyClick, Pad, BowAir)
          * Deterministic 8-step Round-Robin micro-variation (pitch, brightness, level)
      - Post-sum 3-band stereo Modal / Formant Acoustic Body Resonator
      - Lock-free 512-sample oscilloscope ring tap for the Grand Instrument Designer UI

    Pure ASCII C++17 (MSVC-safe). Real-time audio-callback safe: zero heap
    allocations and zero blocking locks inside renderNextBlock().

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>

#include "ApolloAnalogSynth.h"
#include "SF2Instrument.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace mmg
{

//==============================================================================
enum class HybridSourceKind : uint8_t
{
    ApolloSynth = 0,
    Sf2Gm       = 1
};

enum class LegatoMode : uint8_t
{
    Poly   = 0,
    Mono   = 1,
    Legato = 2
};

enum class ReleaseNoiseType : uint8_t
{
    Off         = 0,
    PianoDamper = 1,
    FretLift    = 2,
    KeyClick    = 3,
    WoodwindPad = 4,
    BowAir      = 5
};

enum class BodyResonatorPreset : uint8_t
{
    Off               = 0,
    ConcertSoundboard = 1,
    WoodenGuitar      = 2,
    WoodenBass        = 3,
    BrassBell         = 4,
    TineCabinet       = 5,
    ChamberHall       = 6,
    KrarBowl          = 7,
    Custom            = 8
};

//==============================================================================
struct HybridLayerSpec
{
    juce::String id             = "layer_1";
    juce::String name           = "Layer 1";
    bool enabled                = true;
    bool solo                   = false;
    HybridSourceKind sourceKind = HybridSourceKind::ApolloSynth;

    // ApolloSynth source config
    juce::String presetId       = "studio:rhodes_mk1";
    bool hasMacros              = false;
    SynthMacroParams macros     {};
    juce::String deepParamsJson {};

    // Bundled FluidR3_GM SF2 source config
    int sf2Bank                 = 0;
    int sf2Program              = 0;

    // Mix & tuning
    float levelDb               = 0.0f;   // -36..+12 dB
    float pan                   = 0.0f;   // -1..+1
    int transposeSemi           = 0;      // -36..+36
    float detuneCents           = 0.0f;   // -100..+100

    // Key & velocity split / crossfade
    int lowNote                 = 0;      // 0..127
    int highNote                = 127;    // 0..127
    int lowVel                  = 1;      // 1..127
    int highVel                 = 127;    // 1..127
    int velCrossfade            = 12;     // 0..64

    // Per-layer tone filter
    float filterCutoffHz        = 18000.0f; // 80..20000
    float filterResonance       = 0.10f;    // 0..0.95

    void clampToValidBounds() noexcept;
    juce::var toJsonVar() const;
    static HybridLayerSpec fromJsonVar(const juce::var& v, int fallbackIndex = 0);
};

//==============================================================================
struct ArticulationSpec
{
    LegatoMode legatoMode              = LegatoMode::Poly;
    float portamentoMs                 = 0.0f;    // 0..1000
    bool retriggerOnLegato             = false;

    float vibratoRateHz                = 5.2f;    // 0.2..12
    float vibratoDepthCents            = 0.0f;    // 0..100
    float vibratoDelayMs               = 260.0f;  // 0..2000
    float vibratoModWheelDepthCents    = 28.0f;   // 0..120

    ReleaseNoiseType releaseNoiseType  = ReleaseNoiseType::Off;
    float releaseNoiseLevel            = 0.0f;    // 0..1
    float releaseNoiseTone             = 0.5f;    // 0..1

    float roundRobinDepth              = 0.35f;   // 0..1
    float roundRobinPitchCents         = 3.5f;    // 0..15
    float roundRobinBrightnessPct      = 8.0f;    // 0..25
    float roundRobinLevelDb            = 0.6f;    // 0..2.5

    void clampToValidBounds() noexcept;
    juce::var toJsonVar() const;
    static ArticulationSpec fromJsonVar(const juce::var& v);
};

//==============================================================================
struct BodyResonatorSpec
{
    BodyResonatorPreset preset = BodyResonatorPreset::Off;
    float mix                  = 0.0f;     // 0..1

    float band1Hz              = 180.0f;   // 60..1200
    float band1Q               = 2.2f;     // 0.5..12
    float band1Db              = 0.0f;     // -12..+12

    float band2Hz              = 680.0f;   // 200..4000
    float band2Q               = 2.6f;     // 0.5..12
    float band2Db              = 0.0f;     // -12..+12

    float band3Hz              = 2400.0f;  // 800..10000
    float band3Q               = 2.0f;     // 0.5..12
    float band3Db              = 0.0f;     // -12..+12

    static BodyResonatorSpec fromPreset(BodyResonatorPreset preset, float mixValue = 0.45f) noexcept;
    void clampToValidBounds() noexcept;
    juce::var toJsonVar() const;
    static BodyResonatorSpec fromJsonVar(const juce::var& v);
};

//==============================================================================
struct HybridInstrumentPatch
{
    static constexpr const char* kSchemaVersion = "apollo_instrument_v1";
    static constexpr int kMaxLayers = 4;

    juce::String id             = "hybrid:concert_grand_piano";
    juce::String displayName    = "Concert Grand Piano";
    juce::String family         = "Keys";
    juce::String canonicalRole  = "piano";
    juce::String author         = "LikuLabs";
    juce::String description    {};
    juce::StringArray tags      {};
    int fallbackGmProgram       = 0;
    float masterGainDb          = 0.0f;

    std::vector<HybridLayerSpec> layers;
    ArticulationSpec articulation;
    BodyResonatorSpec bodyResonator;

    void clampToValidBounds();
    juce::var toJsonVar() const;
    juce::String toJsonString(bool pretty = true) const;
    static std::optional<HybridInstrumentPatch> fromJsonVar(const juce::var& v);
    static std::optional<HybridInstrumentPatch> fromJsonString(const juce::String& jsonStr);

    // String conversions
    static juce::String sourceKindToString(HybridSourceKind k);
    static HybridSourceKind sourceKindFromString(const juce::String& s);
    static juce::String legatoModeToString(LegatoMode m);
    static LegatoMode legatoModeFromString(const juce::String& s);
    static juce::String releaseNoiseTypeToString(ReleaseNoiseType t);
    static ReleaseNoiseType releaseNoiseTypeFromString(const juce::String& s);
    static juce::String bodyPresetToString(BodyResonatorPreset p);
    static BodyResonatorPreset bodyPresetFromString(const juce::String& s);
    static juce::String slugify(const juce::String& rawName, const juce::String& fallback = "custom_instrument");

    // Identification & built-in 8 factory archetypes
    static bool isHybridInstrumentId(const juce::String& instrumentId);
    static std::vector<HybridInstrumentPatch> getBuiltInFactoryPatches();
    static std::optional<HybridInstrumentPatch> findBuiltInFactoryPatchById(const juce::String& id);

    // Disk storage (~/.apollo/instruments/*.apollo_inst)
    static juce::File getDefaultInstrumentsDir();
    static bool saveToFile(const HybridInstrumentPatch& patch, const juce::File& file);
    static std::optional<HybridInstrumentPatch> loadFromFile(const juce::File& file);
    static std::vector<HybridInstrumentPatch> loadAllUserPatches(const juce::File& dir = getDefaultInstrumentsDir());
    static std::optional<HybridInstrumentPatch> resolveById(const juce::String& id,
                                                            const juce::File& userDir = getDefaultInstrumentsDir());
};

//==============================================================================
/**
    Real-time C++ multi-layer hybrid instrument engine.
*/
class HybridInstrument
{
public:
    static constexpr int kMaxLayers = HybridInstrumentPatch::kMaxLayers;
    static constexpr int kScopeRingSize = 512;

    HybridInstrument();
    ~HybridInstrument() = default;

    // Lifecycle (call from message thread or before audio starts)
    void prepare(double sampleRate, int maxBlockSize);
    void reset() noexcept;

    /** Load a full HybridInstrumentPatch (message thread / under Track lock).
        Pass sharedMasterSf2 (optional, may be nullptr) to enable zero-extra-RAM SF2 layers. */
    bool loadPatch(const HybridInstrumentPatch& patch, const SF2Instrument* sharedMasterSf2 = nullptr);

    /** Fast parameter refresh when editing articulation, body resonator, or layer mix/filter live.
        If layer source kinds or presets changed, reconfigures layer engines safely. */
    bool updatePatch(const HybridInstrumentPatch& patch, const SF2Instrument* sharedMasterSf2 = nullptr);

    HybridInstrumentPatch getCurrentPatch() const;
    juce::String getCurrentPatchId() const;
    juce::String getCurrentPatchName() const;

    // Compute smooth raised-cosine velocity crossfade weight in [0..1]
    static float computeVelocityWeight(int velocity127,
                                       int lowVel,
                                       int highVel,
                                       int crossfadeWidth) noexcept;

    // Real-time MIDI & Expression (audio-thread safe: zero locks, zero allocations)
    void noteOn(int midiNote, float velocity01) noexcept;
    void noteOff(int midiNote) noexcept;
    void allNotesOff() noexcept;

    void setPitchWheel(int pitchWheel14Bit) noexcept;
    void setPitchBendRange(float semitones) noexcept;
    void setModWheel(float mod01) noexcept;
    void setExpression(float expr01) noexcept;
    void setSustainPedal(bool down) noexcept;
    void handleControlChange(int ccNumber, int ccValue) noexcept;

    /** Render audio into stereo output buffer (adds into buffer or writes cleanly).
        Note: writes into [startSample, startSample + numSamples) overwriting existing content. */
    void renderNextBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;

    /** Lock-free oscilloscope ring tap for UI visualization (returns true when samples written). */
    bool copyScopeSamples(float* dest, int numSamples) const noexcept;

    // Diagnostic / unit-test inspection getters (audio-thread safe)
    int getActiveLayerCount() const noexcept { return activeLayerCount.load(std::memory_order_acquire); }
    int getHeldNoteCount() const noexcept { return heldNoteCount; }
    float getCurrentGlidePitchMidi() const noexcept { return currentPitchMidi; }
    float getLastRoundRobinPitchCents() const noexcept { return lastRoundRobinPitchCents; }
    int getRoundRobinStep() const noexcept { return roundRobinCounter & 7; }
    int getActiveReleaseNoiseVoiceCount() const noexcept;

private:
    struct HeldNote
    {
        int note = -1;
        float velocity = 0.0f;
    };

    struct ReleaseNoiseVoice
    {
        bool active = false;
        bool useLowpass = true;
        ReleaseNoiseType type = ReleaseNoiseType::Off;
        float gain = 0.0f;
        float env = 0.0f;
        float envDecay = 0.999f;
        float attackEnv = 0.0f;
        float attackStep = 0.05f;
        float panL = 0.707f;
        float panR = 0.707f;
        // Simple 2-pole Cytomic TPT SVF state per voice (no heap alloc)
        float ic1 = 0.0f;
        float ic2 = 0.0f;
        float g = 0.1f;
        float k = 0.5f;
        float a1 = 0.0f;
        float a2 = 0.0f;
        float a3 = 0.0f;
    };

    struct StereoPeakingBiquad
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float z1L = 0.0f, z2L = 0.0f;
        float z1R = 0.0f, z2R = 0.0f;

        void reset() noexcept { z1L = z2L = z1R = z2R = 0.0f; }
        void configurePeak(double sampleRate, float freqHz, float q, float gainDb) noexcept;
        void processSample(float& l, float& r) noexcept;
    };

    struct LayerRuntime
    {
        HybridLayerSpec spec;
        bool active = false;
        bool sf2Ready = false;
        juce::String loadedPresetId;
        int loadedSf2Bank = -1;
        int loadedSf2Program = -1;

        std::unique_ptr<ApolloAnalogSynth> synth;
        std::unique_ptr<SF2Instrument> sf2;
        juce::AudioBuffer<float> scratch;

        juce::dsp::StateVariableTPTFilter<float> filterL;
        juce::dsp::StateVariableTPTFilter<float> filterR;
        float lastAppliedCutoffHz = 18000.0f;
        float lastAppliedResonance = 0.1f;

        std::array<int, 128> activeTransposedNote {};
        std::array<bool, 128> noteSounding {};

        LayerRuntime()
        {
            activeTransposedNote.fill(-1);
            noteSounding.fill(false);
        }
    };

    static constexpr int kMaxHeldNotes = 16;
    static constexpr int kMaxReleaseVoices = 8;

    void configureLayerEngine(LayerRuntime& layer,
                              const HybridLayerSpec& spec,
                              const SF2Instrument* sharedMasterSf2,
                              bool forceReload);
    void updateBodyResonatorCoeffs() noexcept;
    void triggerLayersNoteOn(int midiNote, float velocity01, float rrPitchCents, float rrBrightMult, float rrLevelMult) noexcept;
    void triggerLayersNoteOff(int midiNote) noexcept;
    void triggerReleaseNoiseVoice(int midiNote, float velocity01) noexcept;
    void renderReleaseNoiseInto(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;
    void pushLayerPitchExpression(float totalPitchOffsetSemitones) noexcept;
    float nextNoiseSample() noexcept;

    double sampleRate = 44100.0;
    int maxBlockSize = 512;

    mutable juce::SpinLock patchMetaLock;
    HybridInstrumentPatch currentPatch;
    std::atomic<int> activeLayerCount { 0 };
    std::atomic<bool> anyLayerSoloed { false };
    std::atomic<float> masterLinearGain { 1.0f };

    // Live audio-thread articulation & body resonator copies (updated atomically via generation)
    ArticulationSpec liveArticulation;
    BodyResonatorSpec liveBodySpec;
    std::array<LayerRuntime, kMaxLayers> layers;
    std::array<StereoPeakingBiquad, 3> bodyBands;

    // Expression & legato state (audio thread)
    std::array<HeldNote, kMaxHeldNotes> heldNotes {};
    int heldNoteCount = 0;
    std::array<float, 128> lastNoteVelocities {};
    std::array<bool, 128> noteCurrentlySounding {};
    std::array<uint64_t, 128> noteOnSampleStamp {};
    std::array<bool, 128> sustainedPendingOff {};
    bool sustainDown = false;
    uint64_t sampleClock = 0;

    int activeMonoNote = -1;
    float currentPitchMidi = 60.0f;
    float targetPitchMidi = 60.0f;

    float pitchWheelNorm = 0.0f;          // -1..+1
    float pitchBendRangeSemitones = 2.0f; // 0..24
    float modWheelNorm = 0.0f;            // 0..1
    float expressionNorm = 1.0f;          // 0..1

    float vibratoPhase = 0.0f;
    float vibratoDelayElapsedSec = 0.0f;
    float vibratoEnv = 0.0f;

    int roundRobinCounter = 0;
    float lastRoundRobinPitchCents = 0.0f;
    float currentRrPitchCents = 0.0f;
    float currentRrBrightMult = 1.0f;
    float currentRrLevelMult = 1.0f;

    std::array<ReleaseNoiseVoice, kMaxReleaseVoices> releaseVoices {};
    uint32_t rngState = 0x51A7BEEFu;

    // Lock-free oscilloscope ring buffer
    std::array<float, kScopeRingSize> scopeRing {};
    std::atomic<uint32_t> scopeWritePos { 0 };
    std::atomic<bool> scopeHasSignal { false };
};

} // namespace mmg
