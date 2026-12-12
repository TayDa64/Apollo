/*
  ==============================================================================

    SF2Instrument.h
    
    SoundFont2 instrument loading and playback using TinySoundFont.
    MIT licensed - https://github.com/schellingb/TinySoundFont

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>
#include <map>

// Forward declaration for TSF
struct tsf;

namespace mmg
{

//==============================================================================
/**
    Information about a preset within an SF2 file.
*/
struct SF2PresetInfo
{
    int index;
    int bank;
    int presetNumber;
    juce::String name;
};

//==============================================================================
/**
    SF2 Instrument - loads and plays SoundFont2 files.
    
    Thread Safety:
    - Load/unload should be called from message thread
    - noteOn/noteOff/render can be called from audio thread
*/
class SF2Instrument
{
public:
    SF2Instrument();
    ~SF2Instrument();
    
    //==========================================================================
    // Loading
    //==========================================================================
    
    /** Load an SF2 file.
        @param sf2File The SoundFont2 file to load
        @returns true if loaded successfully */
    bool load(const juce::File& sf2File);
    
    /** Load an SF2 from memory.
        @param data Pointer to SF2 data
        @param size Size in bytes
        @returns true if loaded successfully */
    bool loadFromMemory(const void* data, int size);

    /** Create a lightweight voice-independent clone sharing sample memory with another SF2Instrument.
        Uses TinySoundFont's reference-counted tsf_copy() so multiple tracks share one SF2 in RAM. */
    bool loadFromShared(const SF2Instrument& source);
    
    /** Unload the current soundfont. */
    void unload();
    
    /** Check if a soundfont is loaded. */
    bool isLoaded() const { return loadedAtomic.load(std::memory_order_acquire); }
    
    /** Get the loaded file path. */
    juce::String getFilePath() const;
    
    //==========================================================================
    // Preset Information
    //==========================================================================
    
    /** Get the number of presets in the loaded soundfont. */
    int getNumPresets() const;
    
    /** Get preset info by index. */
    SF2PresetInfo getPresetInfo(int index) const;
    
    /** Get all presets. */
    std::vector<SF2PresetInfo> getAllPresets() const;
    
    /** Find preset by bank and program number. */
    int findPreset(int bank, int presetNumber) const;
    
    /** Set the active preset for playback. */
    void setActivePreset(int presetIndex);
    int getActivePreset() const { return activePreset.load(std::memory_order_relaxed); }
    
    //==========================================================================
    // Playback
    //==========================================================================
    
    /** Prepare for playback. */
    void prepareToPlay(double sampleRate, int samplesPerBlock);
    
    /** Set sample rate. */
    void setSampleRate(double sampleRate);
    
    /** Release resources. */
    void releaseResources();
    
    /** Trigger a note on.
        @param channel MIDI channel (0-15, or -1 for active preset)
        @param midiNoteNumber MIDI note (0-127)
        @param velocity Velocity (0.0 to 1.0) */
    void noteOn(int channel, int midiNoteNumber, float velocity);
    
    /** Simplified note on using active preset. */
    void noteOn(int midiNoteNumber, float velocity);
    
    /** Trigger a note off. */
    void noteOff(int channel, int midiNoteNumber);
    
    /** Simplified note off using active preset. */
    void noteOff(int midiNoteNumber);

    /** Immediately choke all active voices for midiNoteNumber (fast anti-click cut, ideal for MPC mute groups). */
    void chokeNote(int channel, int midiNoteNumber);
    void chokeNote(int midiNoteNumber);
    
    /** Stop all notes and reset channel controllers (fires CC121 and flushes MIDI FIFO). */
    void allNotesOff();

    /** Stop all sounding voices without firing CC121 Reset All Controllers or clearing midiEventFifo.
        Preserves active CC7/10/11/64/74, mod wheel, portamento, RPN, and pitch wheel state. */
    void silenceActiveVoicesPreservingControllers();

    //==========================================================================
    // Expressive MIDI Controls (Audio-Thread Safe: Zero Locks, Zero Allocations)
    //==========================================================================

    /** Set 14-bit MIDI pitch wheel position (0..16383, center 8192). */
    void setPitchWheel(int pitchWheelValue) noexcept;

    /** Set pitch wheel bend sensitivity in semitones (default 2.0, clamped 0..24). */
    void setPitchRange(float semitones) noexcept;

    /** Handle MIDI Control Change (CC1 Mod/Vibrato, CC5 Portamento Time,
        CC11 Expression, CC64 Sustain, CC65 Portamento On/Off, RPN 0,0
        via CC101/CC100/CC6/CC38, CC7/CC10, CC120/CC121/CC123). */
    void handleMidiControlChange(int controllerNumber, int controllerValue) noexcept;

    /** Read back current expressive MIDI state (lock-free atomic getters). */
    int getPitchWheel() const noexcept { return pitchWheelAtomic.load(std::memory_order_relaxed); }
    float getPitchRange() const noexcept { return pitchRangeAtomic.load(std::memory_order_relaxed); }
    int getModWheel() const noexcept { return modWheelAtomic.load(std::memory_order_relaxed); }
    int getExpression() const noexcept { return expressionAtomic.load(std::memory_order_relaxed); }
    bool isSustainActive() const noexcept { return sustainActiveAtomic.load(std::memory_order_relaxed); }
    bool isPortamentoEnabled() const noexcept { return portamentoEnabledAtomic.load(std::memory_order_relaxed); }
    int getPortamentoTime() const noexcept { return portamentoTimeAtomic.load(std::memory_order_relaxed); }
    int getBrightness() const noexcept { return brightnessAtomic.load(std::memory_order_relaxed); }
    /** Normalized channel pan [0.0 = hard left, 0.5 = center, 1.0 = hard right]. */
    float getChannelPan() const noexcept { return channelPanAtomic.load(std::memory_order_relaxed); }
    /** Effective linear channel volume [0.0..1.0] computed via SF2/FluidSynth quadratic CC7*CC11 curve. */
    float getChannelVolume() const noexcept { return channelVolumeAtomic.load(std::memory_order_relaxed); }
    float getCurrentPortamentoOffsetSemitones() const noexcept { return portamentoOffsetAtomic.load(std::memory_order_relaxed); }
    int getHeldNoteCount() const noexcept { return heldNoteCountAtomic.load(std::memory_order_relaxed); }
    int getActiveVoiceCount() const noexcept { return activeVoiceCountAtomic.load(std::memory_order_relaxed); }
    
    /** Render audio to buffer.
        @param buffer Output buffer (stereo)
        @param startSample Start sample in buffer
        @param numSamples Number of samples to render */
    void renderNextBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples);
    
    //==========================================================================
    // Settings
    //==========================================================================
    
    /** Set output gain (linear, default 1.0). */
    void setGain(float newGain) { gain = newGain; }
    float getGain() const { return gain; }
    
    /** Set global volume in dB. */
    void setGlobalVolumeDb(float db);
    float getGlobalVolumeDb() const noexcept { return globalVolumeDbAtomic.load(std::memory_order_relaxed); }
    
    /** Enable/disable chorus effect. */
    void setChorusEnabled(bool enabled);
    
    /** Enable/disable reverb effect. */
    void setReverbEnabled(bool enabled);

private:
    enum class MidiEventKind : uint8_t
    {
        NoteOn = 0,
        NoteOff = 1,
        ChokeNote = 2,
        PitchWheel = 3,
        PitchRangeCents = 4,
        ControlChange = 5
    };

    struct MidiEvent
    {
        MidiEventKind kind { MidiEventKind::NoteOn };
        int channel { -1 };
        int value1 { 0 };
        int value2 { 0 };
        float floatValue { 0.0f };
    };

    static constexpr int kDefaultChannel = 0;
    static constexpr int kMaxPreallocatedVoices = 64;
    static constexpr int kMidiEventFifoCapacity = 2048;
    static constexpr size_t kDefaultPreallocatedFrames = 4096;

    void initializeChannelStateLocked();
    void resetChannelStateInPlaceLocked() noexcept;
    void rebuildPresetCacheLocked();
    void enqueueMidiEvent(const MidiEvent& ev) noexcept;
    void drainMidiEventsLocked() noexcept;
    void applyMidiEventLocked(const MidiEvent& ev, int& noteOnsInBlock) noexcept;
    void clearPortamentoTuningLocked() noexcept;
    void applyQuadraticVolumeLocked() noexcept;
    void applyChannelPanLocked() noexcept;
    void updateBrightnessFilterCoefficientsLocked() noexcept;
    void resetBrightnessFilterStateLocked() noexcept;
    void applyBrightnessFilterLocked(int numFrames) noexcept;

    tsf* soundFont = nullptr;
    std::atomic<bool> loadedAtomic { false };

    // Immutable preset metadata snapshot for lock-free UI queries (never contended with audio lock)
    mutable juce::CriticalSection presetCacheLock;
    juce::String filePath;
    std::vector<SF2PresetInfo> cachedPresets;

    double currentSampleRate = 44100.0;
    int currentBufferSize = 512;
    std::atomic<int> activePreset { 0 };
    std::atomic<bool> activePresetDirty { false };
    float gain = 1.0f;
    float globalVolumeDb = -0.5f; // Calibrated to match FluidSynth Master WAV headroom safely below -1.0 dBFS limiter
    std::atomic<float> globalVolumeDbAtomic { -0.5f };

    // Pre-allocated render buffer for interleaved stereo audio
    std::vector<float> renderBuffer;

    // Lock-free AbstractFifo MIDI event ring buffer (noteOn/noteOff/choke/CC/pitchwheel)
    juce::AbstractFifo midiEventFifo { kMidiEventFifoCapacity };
    std::array<MidiEvent, static_cast<size_t>(kMidiEventFifoCapacity)> midiEventBuffer {};
    juce::SpinLock midiQueueWriteLock;

    // Lock-free atomic state mirrors (updated immediately on event arrival)
    std::atomic<int> pitchWheelAtomic { 8192 };
    std::atomic<float> pitchRangeAtomic { 2.0f };
    std::atomic<int> modWheelAtomic { 0 };
    std::atomic<int> expressionAtomic { 127 };
    std::atomic<bool> sustainActiveAtomic { false };
    std::atomic<bool> portamentoEnabledAtomic { false };
    std::atomic<int> portamentoTimeAtomic { 0 };
    std::atomic<int> brightnessAtomic { 64 };
    std::atomic<uint16_t> volume14Atomic { 16383 };
    std::atomic<uint16_t> expression14Atomic { 16383 };
    std::atomic<uint16_t> pan14Atomic { 8192 };
    std::atomic<float> channelVolumeAtomic { 1.0f };
    std::atomic<float> channelPanAtomic { 0.5f };
    std::atomic<int> rpnMsbAtomic { 127 };
    std::atomic<int> rpnLsbAtomic { 127 };
    std::atomic<int> rpnDataMsbAtomic { 2 };
    std::atomic<int> rpnDataLsbAtomic { 0 };
    std::atomic<float> portamentoOffsetAtomic { 0.0f };
    std::atomic<int> heldNoteCountAtomic { 0 };
    std::atomic<int> activeVoiceCountAtomic { 0 };

    // Audio-thread modulation / polyphony / RPN state (accessed only under render lock)
    std::array<uint8_t, 128> heldNotes {};
    int heldNoteCount = 0;
    int activeModWheel = 0;
    bool activePortamentoEnabled = false;
    int activePortamentoTime = 0;
    int activeBrightness = 64;
    uint16_t audioVolume14 = 16383;
    uint16_t audioExpression14 = 16383;
    uint16_t audioPan14 = 8192;
    int lastMidiNote = -1;
    float portamentoOffsetSemitones = 0.0f;
    double vibratoPhase = 0.0;
    float baseTuningSemitones = 0.0f;
    bool tuningModApplied = false;
    int audioRpnMsb = 127;
    int audioRpnLsb = 127;
    int audioRpnDataMsb = 2;
    int audioRpnDataLsb = 0;

    // Lock-free, zero-allocation CC74 Brightness stereo biquad filter (bypassed bit-exact at CC74 == 64)
    int brightnessFilterLastCc = 64;
    double brightnessFilterLastSr = 0.0;
    float bfB0 = 1.0f;
    float bfB1 = 0.0f;
    float bfB2 = 0.0f;
    float bfA1 = 0.0f;
    float bfA2 = 0.0f;
    float bfZ1L = 0.0f;
    float bfZ2L = 0.0f;
    float bfZ1R = 0.0f;
    float bfZ2R = 0.0f;
    
    juce::CriticalSection lock;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SF2Instrument)
};

} // namespace mmg
