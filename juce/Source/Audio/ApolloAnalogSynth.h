/*
  ==============================================================================

    ApolloAnalogSynth.h

    Apollo 5-Engine Zero-Dependency Built-In Studio Synth Suite:
      1. VirtualAnalog   - Dual PolyBLEP/PolyBLAMP + 24 dB Ladder Filter (8 analog:* + 808 Glide)
      2. FmElectricPiano - 4-Op Phase-Modulation Rhodes, Wurlitzer, Clavinet, FM Bass, DX Bells
      3. WaveguidePluck  - Thiran Allpass Karplus-Strong + 2-Biquad Wooden Body Resonator
      4. PhysicalDrumKit - 12-Voice GM-Mapped Physical/Analog Drum & Percussion Synth + Choke
      5. FormantEnsemble - Parallel 3-Band TPT Formant Bank + Bowed/Breath Ensemble

    Pure JUCE C++ (juce_audio_basics + juce_dsp, zero external dependencies).
    Real-time audio-callback safe: zero heap allocations, zero blocking locks,
    deterministic reset (corr > 0.9999), and guaranteed finite clamped output.

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace mmg
{

//==============================================================================
enum class SynthEngineType : uint8_t
{
    VirtualAnalog   = 0,
    FmElectricPiano = 1,
    WaveguidePluck  = 2,
    PhysicalDrumKit = 3,
    FormantEnsemble = 4
};

enum class SynthMacroId : uint8_t
{
    Tone      = 0,
    Resonance = 1,
    Drive     = 2,
    Attack    = 3,
    Release   = 4,
    Glide     = 5,
    Breath    = 6,
    Space     = 7
};

struct SynthMacroParams
{
    float tone      = 0.5f;
    float resonance = 0.5f;
    float drive     = 0.5f;
    float attack    = 0.5f;
    float release   = 0.5f;
    float glide     = 0.5f;
    float breath    = 0.5f;
    float space     = 0.5f;
};

enum class SynthDeepParamId : uint16_t
{
    Osc1Wave = 0,
    Osc1Mix,
    Osc1PulseWidth,
    Osc2Wave,
    Osc2Mix,
    Osc2SemitoneOffset,
    Osc2DetuneCents,
    SubSineMix,
    Monophonic,
    GlideMs,
    FilterMode,
    FilterCutoffHz,
    FilterResonance,
    FilterDrive,
    FilterEnvDepthHz,
    FilterKeyTrack,
    VelToFilter,
    AmpAttackSec,
    AmpDecaySec,
    AmpSustain,
    AmpReleaseSec,
    FilterAttackSec,
    FilterDecaySec,
    FilterSustain,
    FilterReleaseSec,
    LfoRateHz,
    LfoDepth,
    VibratoDelaySec,
    AnalogDriftCents,
    PitchDropSemitones,
    StereoSpread,
    ChorusMix,
    FmMod1Ratio,
    FmMod1Index,
    FmFeedback,
    FmMod1DecaySec,
    FmMod2Ratio,
    FmMod2Index,
    FmTineMix,
    FmBarkMix,
    FmTremRateHz,
    FmTremDepth,
    WgDampingS,
    WgT60Sec,
    WgPickPos,
    WgBody1Hz,
    WgBody1Db,
    WgBuzzMix,
    FormantF1Hz,
    FormantF2Hz,
    FormantQ,
    FormantBodyMix,
    FormantBreathMix,
    Count
};

static_assert(static_cast<size_t>(SynthDeepParamId::Count) == 53,
              "SynthDeepParamId must contain 53 parameters fitting inside uint64_t override bitmask");

enum class DrumSynthCategory : int
{
    Kick    = 0,
    Snare   = 1,
    Clap    = 2,
    Hat     = 3,
    Tom     = 4,
    CymPerc = 5,
    Count   = 6
};

struct DrumCategoryOverride
{
    int   model      = -1;   // -1 = inherit preset, 0 = Analog/808, 1 = Acoustic, 2 = FM
    float tuneSemi   = 0.0f; // -24..+24 semitones
    float decayScale = 1.0f; // 0.15..4.0x
    float snapAmt    = -1.0f; // < 0 = inherit preset, 0..1 = click/snare wire snap
    float toneOffset = 0.0f; // -1..+1 relative tone shift
    float levelDb    = 0.0f; // -24..+12 dB
    float pan        = 2.0f; // > 1.5 = inherit preset, -1..+1 explicit stereo pan

    bool isIdentityDefault() const noexcept
    {
        return model == -1
            && std::abs(tuneSemi) < 1.0e-4f
            && std::abs(decayScale - 1.0f) < 1.0e-4f
            && snapAmt < 0.0f
            && std::abs(toneOffset) < 1.0e-4f
            && std::abs(levelDb) < 1.0e-4f
            && pan > 1.5f;
    }
};

//==============================================================================
/**
    Built-in 5-Engine Studio Synthesizer (8 legacy "analog:*" + 16 "studio:*" = 24 presets).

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
        SynthEngineType engineType = SynthEngineType::VirtualAnalog;
    };

    static constexpr int kNumFactoryPresets = 8;
    static constexpr int kNumStudioPresets  = 16;
    static constexpr int kNumTotalPresets   = kNumFactoryPresets + kNumStudioPresets;
    static constexpr int kNumMacros         = 8;
    static constexpr int kNumDeepParams     = static_cast<int>(SynthDeepParamId::Count);
    static constexpr int kNumDrumCategories = static_cast<int>(DrumSynthCategory::Count);
    static constexpr int kMaxMelodicVoices  = 8;
    static constexpr int kMaxVoices         = 12;
    static constexpr int kInternalBlockSize = 64;
    static constexpr int kScopeBufferSize   = 512;

    //==========================================================================
    ApolloAnalogSynth();
    ~ApolloAnalogSynth() = default;

    //==========================================================================
    // Static Preset Discovery & Role Matching
    //==========================================================================

    /** Returns true if instrumentId uses the "analog:<preset>" scheme. */
    static bool isApolloAnalogId(const juce::String& instrumentId);

    /** Returns true if instrumentId uses either "analog:<preset>" or "studio:<preset>". */
    static bool isApolloStudioSynthId(const juce::String& instrumentId);

    /** Returns metadata for all 8 legacy "analog:*" factory presets. */
    static std::vector<PresetInfo> getFactoryPresets();

    /** Returns metadata for all 16 "studio:*" built-in studio synth presets. */
    static std::vector<PresetInfo> getStudioPresets();

    /** Returns metadata for all 24 built-in presets (8 analog:* + 16 studio:*). */
    static std::vector<PresetInfo> getAllBuiltInPresets();

    /** Suggests a matching "analog:*" preset ID for a role/track name and optional genre.
        Returns an empty string when the role does not map to a legacy analog synth preset
        (for example drums, acoustic guitar, or orchestral strings). */
    static juce::String suggestPresetForRole(const juce::String& roleOrTrackName,
                                             const juce::String& genre = {});

    /** Suggests a matching built-in preset ID across all 24 "analog:*" and "studio:*" presets. */
    static juce::String suggestStudioPresetForRole(const juce::String& roleOrTrackName,
                                                   const juce::String& genre = {});

    /** Returns the synthesis engine type for a given preset ID (defaults to VirtualAnalog). */
    static SynthEngineType getEngineTypeForPreset(const juce::String& presetId);

    /** Returns the calibrated default 8-macro values for a given preset ID. */
    static SynthMacroParams getPresetDefaultMacros(const juce::String& presetId);

    /** Returns the short UI display name for a SynthEngineType:
        "Analog", "FM-Tine", "Pluck", "Drums", or "Ensemble". */
    static juce::String getEngineDisplayName(SynthEngineType engine);

    /** Returns the canonical camelCase JSON key for a SynthDeepParamId. */
    static const char* getDeepParamKey(SynthDeepParamId id) noexcept;

    /** Looks up a SynthDeepParamId by canonical key (or legacy alias), case-insensitive. */
    static std::optional<SynthDeepParamId> findDeepParamByKey(const juce::String& key) noexcept;

    /** Returns the canonical JSON key for a DrumSynthCategory ("kick", "snare", "clap", "hat", "tom", "cym"). */
    static const char* getDrumCategoryKey(DrumSynthCategory cat) noexcept;

    /** Returns the canonical default preset ID for a given SynthEngineType. */
    static juce::String getCanonicalPresetIdForEngine(SynthEngineType engine);

    //==========================================================================
    // Lifecycle & Preset Selection
    //==========================================================================

    /** Prepare DSP state for playback at the given sample rate and maximum block size.
        Pre-allocates all waveguide and diffuser buffers; call off the audio thread. */
    void prepare(double sampleRate, int maxBlockSize);

    /** Convenience alias matching SF2Instrument::prepareToPlay. */
    void prepareToPlay(double sampleRate, int maxBlockSize) { prepare(sampleRate, maxBlockSize); }

    /** Reset all voices, filters, delay lines, PRNG, and expressive envelopes deterministically.
        Safe to call from either audio or message thread. */
    void reset();

    /** Load one of the 24 built-in presets ("analog:*" or "studio:*") by exact ID.
        Lock-free and safe to call from the message thread while audio is streaming.
        Resets macro atomics unless preserveMacros is true, and clears deep/drum overrides
        unless preserveDeepOverrides is true.
        @returns true if presetId matched a built-in preset. */
    bool loadPresetById(const juce::String& presetId,
                        bool preserveMacros = false,
                        bool preserveDeepOverrides = false);

    /** Returns the currently selected preset ID. */
    juce::String getCurrentPresetId() const;

    /** Returns full metadata for the currently selected preset. */
    PresetInfo getCurrentPresetInfo() const;

    //==========================================================================
    // Lock-Free 8-Macro Studio Synth Controls (Smoothed at ~10 ms on Audio Thread)
    //==========================================================================

    bool setSynthMacro(SynthMacroId id, float value01) noexcept;
    bool setSynthMacro(const juce::String& name, float value01) noexcept;

    float getSynthMacro(SynthMacroId id) const noexcept;
    float getSynthMacro(const juce::String& name) const noexcept;

    void setSynthMacros(const SynthMacroParams& params) noexcept;
    SynthMacroParams getSynthMacros() const noexcept;
    void resetSynthMacrosToPreset() noexcept;

    //==========================================================================
    // Lock-Free Deep Synth Parameters & Per-Category Drum Synth Overrides (Slice 16C)
    //==========================================================================

    void setDeepParam(SynthDeepParamId id, float value) noexcept;
    float getDeepParam(SynthDeepParamId id) const noexcept;
    uint64_t getDeepParamOverrideMask() const noexcept;
    void clearDeepParamOverrides() noexcept;

    void setDrumCategoryOverride(DrumSynthCategory cat, const DrumCategoryOverride& ov) noexcept;
    DrumCategoryOverride getDrumCategoryOverride(DrumSynthCategory cat) const noexcept;
    void clearDrumCategoryOverrides() noexcept;

    /** Returns compact JSON {"params":{...},"drums":{...}}, or empty string when all overrides are clear/default. */
    juce::String exportDeepParamsToJson() const;

    /** Parses sparse delta JSON and updates lock-free atomics; empty string clears all deep & drum overrides. */
    void applyDeepParamsFromJson(const juce::String& jsonStr) noexcept;

    //==========================================================================
    // Real-Time Performance & MIDI Control (Lock-Free, Zero Allocations)
    //==========================================================================

    /** Trigger a note on (midiNote 0..127, velocity 0.0..1.0). */
    void noteOn(int midiNote, float velocity);

    /** Trigger a note off (midiNote 0..127). Respects sustain pedal (CC64). */
    void noteOff(int midiNote);

    /** Immediately choke / fast-ramp ringing voices of midiNote (e.g. hi-hat choke). */
    void chokeNote(int midiNote);

    /** Set channel/poly aftertouch pressure (0.0..1.0). */
    void setAftertouch(float pressure01);

    /** Release all active and sustained notes smoothly. */
    void allNotesOff();

    /** Immediately silence all voices and clear delay/diffuser tails. */
    void allSoundOff();

    /** Set 14-bit MIDI pitch wheel value (0..16383, center 8192). */
    void setPitchBend(int pitchWheelValue14Bit);

    /** Set normalized bipolar pitch bend (-1.0..+1.0). */
    void setPitchBendNormalized(float bipolarValue);

    /** Set pitch bend sensitivity in semitones (default 2.0, clamped 0..24). */
    void setPitchBendRange(float semitones);

    /** Handle MIDI Control Change (CC1, CC5, CC7, CC11, CC64, CC65, CC74, CC120/121/123). */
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

    /** Render synthesized audio without an external MidiBuffer and ADD it into outputBuffer. */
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
    float getAftertouch() const noexcept { return aftertouchAtomic.load(std::memory_order_relaxed); }
    int getActiveVoiceCount() const noexcept { return activeVoiceCountAtomic.load(std::memory_order_relaxed); }

    /** Lock-free oscilloscope tap: copies the most recent min(numSamples, kScopeBufferSize)
        mono-summed samples chronologically into dest (zero-fills any tail beyond kScopeBufferSize). */
    void copyScopeSamples(float* dest, int numSamples) const noexcept;

private:
    //==========================================================================
    enum class OscWave : uint8_t
    {
        Sine     = 0,
        Triangle = 1,
        Saw      = 2,
        Pulse    = 3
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

    // Cytomic / Zavalishin TPT State-Variable Filter (zero alloc, unity BPF gain at fc)
    struct TptSvf
    {
        float g  = 0.1f;
        float k  = 1.0f;
        float a1 = 0.9f;
        float a2 = 0.09f;
        float a3 = 0.009f;
        float ic1eq = 0.0f;
        float ic2eq = 0.0f;

        void reset() noexcept
        {
            ic1eq = 0.0f;
            ic2eq = 0.0f;
        }

        void setParams(double sampleRate, float freqHz, float q) noexcept;

        float processLowpass(float x) noexcept
        {
            const float v3 = x - ic2eq;
            const float v1 = a1 * ic1eq + a2 * v3;
            const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
            ic1eq = 2.0f * v1 - ic1eq;
            ic2eq = 2.0f * v2 - ic2eq;
            return v2;
        }

        // Exact 0 dB gain at fc regardless of Q
        float processBandpass(float x) noexcept
        {
            const float v3 = x - ic2eq;
            const float v1 = a1 * ic1eq + a2 * v3;
            const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
            ic1eq = 2.0f * v1 - ic1eq;
            ic2eq = 2.0f * v2 - ic2eq;
            return k * v1;
        }

        float processHighpass(float x) noexcept
        {
            const float v3 = x - ic2eq;
            const float v1 = a1 * ic1eq + a2 * v3;
            const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
            ic1eq = 2.0f * v1 - ic1eq;
            ic2eq = 2.0f * v2 - ic2eq;
            return x - k * v1 - v2;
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

    // Pre-allocated 2-tap cross-coupled stereo micro-ambience diffuser (zero alloc in render)
    struct MicroAmbienceDiffuser
    {
        std::vector<float> bufL1;
        std::vector<float> bufR1;
        std::vector<float> bufL2;
        std::vector<float> bufR2;
        int mask = 4095;
        int tapL1 = 1621;
        int tapR1 = 2089;
        int tapL2 = 2741;
        int tapR2 = 3319;
        int writeIdx = 0;
        float lpL1 = 0.0f;
        float lpR1 = 0.0f;
        float lpL2 = 0.0f;
        float lpR2 = 0.0f;

        void prepare(double sampleRate);
        void reset() noexcept;
        void processSample(float inL, float inR, float wet, float feedback,
                           float& outL, float& outR) noexcept;
    };

    //==========================================================================
    struct PresetParams
    {
        const char* id;
        const char* displayName;
        const char* family;
        const char* canonicalRole;
        SynthEngineType engineType;
        SynthMacroParams defaultMacros;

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

        // Engine-specific extension parameters (zero-initialized for legacy VA presets)
        // VirtualAnalog pitch-drop punch (e.g. 808 Glide Sub Bass)
        float pitchDropSemitones = 0.0f;
        float pitchDropTauSec    = 0.015f;

        // FmElectricPiano parameters
        float fmMod1Ratio        = 1.0f;
        float fmMod1BaseIndex    = 0.3f;
        float fmMod1VelIndex     = 1.8f;
        float fmMod1DecaySec     = 0.8f;
        float fmMod1Feedback     = 0.0f;
        float fmMod2Ratio        = 7.47f;
        float fmMod2BaseIndex    = 0.1f;
        float fmMod2VelIndex     = 2.0f;
        float fmMod2DecaySec     = 0.045f;
        float fmPair2Mix         = 0.45f;
        float fmTineBellMix      = 0.0f;
        float fmTremoloRateHz    = 0.0f;
        float fmTremoloDepth     = 0.0f;
        bool  fmAutoPan          = false;
        bool  fmKeyOffThump      = false;
        float fmAsymBark         = 0.0f;

        // WaveguidePluck parameters
        float wgBaseDampingS     = 0.28f;
        float wgT60Sec           = 2.5f;
        float wgMuteT60Sec       = 0.11f;
        float wgPickPosition     = 0.18f;
        float wgBody1FreqHz      = 98.0f;
        float wgBody1GainDb      = 4.0f;
        float wgBody1Q           = 2.6f;
        float wgBody2FreqHz      = 240.0f;
        float wgBody2GainDb      = 3.0f;
        float wgBody2Q           = 3.0f;
        float wgBridgeBuzz       = 0.0f;

        // PhysicalDrumKit parameters
        bool  drumAcousticStyle  = false;

        // FormantEnsemble parameters
        float formantF1Hz        = 300.0f;
        float formantF2Hz        = 900.0f;
        float formantF3Hz        = 2400.0f;
        float formantQ1          = 4.5f;
        float formantQ2          = 5.0f;
        float formantQ3          = 5.5f;
        float formantG1          = 1.0f;
        float formantG2          = 0.85f;
        float formantG3          = 0.65f;
        float formantBodyMix     = 0.10f;
        float formantBreathMix   = 0.08f;
        float formantBreathFreqHz = 2000.0f;
        float formantEnvSweep    = 0.18f;
    };

    //==========================================================================
    struct Voice
    {
        bool active = false;
        bool sustainedByPedal = false;
        bool released = false;
        bool choking = false;
        int midiNote = -1;
        uint64_t ageOrder = 0;

        float velocity = 0.0f;
        float targetVelocity = 0.0f;
        float chokeGain = 1.0f;

        double currentMidiNote = 60.0;
        double targetMidiNote = 60.0;

        double phase1 = 0.0;
        double phase2 = 0.0;
        double phaseSub = 0.0;
        double phaseBell = 0.0;
        float bellEnv = 0.0f;
        float pitchDropEnv = 0.0f;

        double vibratoPhase = 0.0;
        double noteAgeSec = 0.0;

        double driftPhaseA = 0.0;
        double driftPhaseB = 0.0;

        float panL = 0.70710678f;
        float panR = 0.70710678f;

        // FM operator state
        double fmMod1Phase = 0.0;
        double fmCar2Phase = 0.0;
        double fmMod2Phase = 0.0;
        double fmBellPhaseA = 0.0;
        double fmBellPhaseB = 0.0;
        float fmMod1Env = 0.0f;
        float fmMod2Env = 0.0f;
        float fmMod1Prev0 = 0.0f;
        float fmMod1Prev1 = 0.0f;
        float fmThumpEnv = 0.0f;
        double fmThumpPhase = 0.0;

        // Waveguide Karplus-Strong state (pre-allocated in prepare())
        std::vector<float> wgDelay;
        int wgWriteIdx = 0;
        float wgLpPrev = 0.0f;
        float wgApPrevIn = 0.0f;
        float wgApPrevOut = 0.0f;
        float wgEnergyEst = 0.0f;
        float wgAttackRamp = 1.0f;

        // PhysicalDrumKit per-hit state
        int drumClass = 0;
        int drumModel = -1;
        float drumLevelGain = 1.0f;
        float drumClapDecayScale = 1.0f;
        float drumBaseHz = 50.0f;
        float drumStartHz = 160.0f;
        float drumPitchTau = 0.025f;
        float drumAmpEnv = 0.0f;
        float drumAmpDecay = 0.999f;
        float drumNoiseEnv = 0.0f;
        float drumNoiseDecay = 0.999f;
        float drumClickEnv = 0.0f;
        float drumToneMix = 0.5f;
        float drumNoiseMix = 0.5f;
        std::array<double, 6> drumMetalPhases {};

        // Shared filters & envelopes (value members, zero alloc)
        juce::ADSR ampEnv;
        juce::ADSR filterEnv;
        juce::dsp::LadderFilter<float> filter;
        TptSvf svf[3];
        TptSvf svfBody;
        TptSvf svfNoise;
        BiquadFilter bodyEq1;
        BiquadFilter bodyEq2;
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
        NoteOn        = 0,
        NoteOff       = 1,
        AllNotesOff   = 2,
        AllSoundOff   = 3,
        PitchBend     = 4,
        PitchRange    = 5,
        ControlChange = 6,
        Reset         = 7,
        ChokeNote     = 8,
        Aftertouch    = 9
    };

    struct PendingEvent
    {
        EventKind kind { EventKind::NoteOn };
        int param1 { 0 };
        float param2 { 0.0f };
    };

    //==========================================================================
    static const std::array<PresetParams, kNumTotalPresets>& getPresetTable();
    static int findPresetIndexById(const juce::String& presetId);
    static int parseMacroName(const juce::String& name) noexcept;
    static float getMacroField(const SynthMacroParams& p, int idx) noexcept;
    static void setMacroField(SynthMacroParams& p, int idx, float v) noexcept;
    static int nextPowerOfTwo(int n) noexcept;
    static float sanitizeDeepParamValue(SynthDeepParamId id, float value) noexcept;
    static float readPresetDeepParam(const PresetParams& p, SynthDeepParamId id) noexcept;
    static DrumSynthCategory mapMidiNoteToDrumCategory(int normalizedMidiNote) noexcept;
    static juce::dsp::LadderFilterMode toLadderFilterMode(int modeIdx) noexcept;

    void enqueueEvent(EventKind kind, int param1, float param2) noexcept;
    void drainPendingEvents() noexcept;
    void handleMidiMessage(const juce::MidiMessage& msg) noexcept;

    void syncPresetOnAudioThread() noexcept;
    void syncDeepParamsOnAudioThread(bool forceReapply = false) noexcept;
    void applyPresetParameters(int presetIdx) noexcept;
    void resetAudioStateInternal() noexcept;

    void triggerNoteOnAudio(int midiNote, float velocity) noexcept;
    void triggerNoteOffAudio(int midiNote) noexcept;
    void triggerChokeNoteAudio(int midiNote) noexcept;
    void triggerAllNotesOffAudio() noexcept;
    void triggerAllSoundOffAudio() noexcept;
    void handleControlChangeAudio(int ccNumber, int ccValue) noexcept;
    void resetControllersAudio() noexcept;
    void releaseSustainedNotesAudio() noexcept;

    void initWaveguideVoice(Voice& v, int midiNote, float velocity) noexcept;
    void initDrumVoice(Voice& v, int midiNote, float velocity) noexcept;
    void updateVoiceAdsrForMacros(Voice& v) noexcept;

    float getEffectiveGlideSeconds() const noexcept;
    float computeVoiceTargetCutoff(const Voice& v, float filterEnvValue, float filterDriftHz) const noexcept;
    void renderSubBlock(float* destL, float* destR, int numSamples) noexcept;
    void renderVirtualAnalogVoice(Voice& v, float* destL, float* destR, int numSamples,
                                  double pitchBendSemi, double glideCoeff,
                                  double vibratoInc, double driftIncA, double driftIncB,
                                  float bellDecayCoeff, double osc1DetuneSemi, double osc2DetuneSemi) noexcept;
    void renderFmVoice(Voice& v, float* destL, float* destR, int numSamples,
                       double pitchBendSemi, double glideCoeff,
                       double vibratoInc, double driftIncA, double driftIncB) noexcept;
    void renderWaveguideVoice(Voice& v, float* destL, float* destR, int numSamples,
                              double pitchBendSemi, double vibratoInc) noexcept;
    void renderDrumVoice(Voice& v, float* destL, float* destR, int numSamples) noexcept;
    void renderFormantVoice(Voice& v, float* destL, float* destR, int numSamples,
                            double pitchBendSemi, double glideCoeff,
                            double vibratoInc, double driftIncA, double driftIncB) noexcept;

    void updateActiveVoiceCountAtomic() noexcept;
    float nextNoiseSample() noexcept;

    static float generateOscillator(OscWave wave, double phase, double dt, float pulseWidth) noexcept;
    static float polyBlep(double t, double dt) noexcept;
    static float polyBlamp(double t, double dt) noexcept;
    static double midiNoteToHz(double midiNote) noexcept;

    //==========================================================================
    static constexpr size_t kEventQueueCapacity = 512;
    static constexpr uint32_t kEventQueueMask = static_cast<uint32_t>(kEventQueueCapacity - 1);
    static constexpr size_t kMonoStackCapacity = 16;
    static constexpr uint32_t kDeterministicRngSeed = 0x13579BDFu;

    double currentSampleRate = 44100.0;
    int preparedMaxBlockSize = kInternalBlockSize;
    int wgDelaySize = 4096;
    int wgDelayMask = 4095;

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
    std::atomic<float> aftertouchAtomic { 0.0f };
    std::atomic<int> activeVoiceCountAtomic { 0 };
    std::array<std::atomic<float>, kNumMacros> macroAtomics {};
    std::array<std::atomic<float>, kNumDeepParams> deepParamAtomics {};
    std::atomic<uint64_t> deepParamOverrideMask { 0u };
    std::atomic<uint32_t> deepParamGeneration { 0u };

    struct AtomicDrumCategoryOverride
    {
        std::atomic<int>   model      { -1 };
        std::atomic<float> tuneSemi   { 0.0f };
        std::atomic<float> decayScale { 1.0f };
        std::atomic<float> snapAmt    { -1.0f };
        std::atomic<float> toneOffset { 0.0f };
        std::atomic<float> levelDb    { 0.0f };
        std::atomic<float> pan        { 2.0f };
    };
    std::array<AtomicDrumCategoryOverride, kNumDrumCategories> drumCategoryAtomics {};
    std::atomic<uint32_t> drumCategoryOverrideMask { 0u };

    // Audio-thread active preset and performance state
    int activePresetIndex = -1;
    PresetParams basePreset {};
    PresetParams activePreset {};
    juce::dsp::LadderFilterMode activeFilterMode { juce::dsp::LadderFilterMode::LPF24 };
    uint32_t lastSyncedDeepGeneration { 0u };
    uint64_t activeDeepParamMask { 0u };
    std::array<float, kNumMacros> macroSmoothed { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    uint32_t rngState = kDeterministicRngSeed;

    std::array<Voice, kMaxVoices> voices {};
    std::array<MonoNoteEntry, kMonoStackCapacity> monoStack {};
    int monoStackCount = 0;
    int lastPlayedMidiNote = -1;
    uint64_t voiceAgeCounter = 0;

    // Audio-thread controller states & smoothers
    float pitchBendTarget = 0.0f;
    float pitchBendSmoothed = 0.0f;
    float pitchRangeSemitones = 2.0f;

    float modWheelTarget = 0.0f;
    float modWheelSmoothed = 0.0f;

    float volumeTarget = 1.0f;
    float volumeSmoothed = 1.0f;

    float expressionTarget = 1.0f;
    float expressionSmoothed = 1.0f;

    float cutoffCcTarget = 64.0f;
    float cutoffCcSmoothed = 64.0f;

    float aftertouchTarget = 0.0f;
    float aftertouchSmoothed = 0.0f;

    double tremoloPhase = 0.0;

    bool sustainPedalDown = false;
    bool portamentoEnabled = false;
    int portamentoTimeOverrideCc = -1;

    float controlSmootherCoeff = 0.002f;
    float lastAppliedChorusMix = -1.0f;
    float driveEnvL = 0.0f;
    float driveEnvR = 0.0f;

    // Pre-allocated internal scratch buffers (fixed size, zero audio-thread heap allocs)
    std::array<float, kInternalBlockSize> voiceScratch {};
    std::array<float, kInternalBlockSize> mixScratchL {};
    std::array<float, kInternalBlockSize> mixScratchR {};

    // Lock-free per-track oscilloscope ring buffer (audio thread writes, UI thread reads)
    std::array<float, kScopeBufferSize> scopeRing {};
    std::atomic<uint32_t> scopeWritePos { 0 };

    // Master bus DSP (mid presence, dual-LFO stereo chorus, micro-ambience diffuser, DC blocker)
    BiquadFilter presenceL;
    BiquadFilter presenceR;
    TptSvf busToneL;
    TptSvf busToneR;
    juce::dsp::Chorus<float> chorusL;
    juce::dsp::Chorus<float> chorusR;
    MicroAmbienceDiffuser diffuser;
    DcBlocker dcBlockerL;
    DcBlocker dcBlockerR;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ApolloAnalogSynth)
};

using ApolloStudioSynth = ApolloAnalogSynth;

} // namespace mmg
