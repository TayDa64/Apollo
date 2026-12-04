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
    bool isLoaded() const { return soundFont != nullptr; }
    
    /** Get the loaded file path. */
    juce::String getFilePath() const { return filePath; }
    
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
    int getActivePreset() const { return activePreset; }
    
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
    
    /** Stop all notes. */
    void allNotesOff();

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
    
    /** Enable/disable chorus effect. */
    void setChorusEnabled(bool enabled);
    
    /** Enable/disable reverb effect. */
    void setReverbEnabled(bool enabled);

private:
    enum class ExpressiveEventKind : uint8_t
    {
        PitchWheel = 0,
        PitchRangeCents = 1,
        ControlChange = 2
    };

    struct ExpressiveEvent
    {
        ExpressiveEventKind kind { ExpressiveEventKind::PitchWheel };
        int value1 { 0 };
        int value2 { 0 };
    };

    static constexpr int kDefaultChannel = 0;
    static constexpr size_t kExpressiveQueueCapacity = 256;
    static constexpr uint32_t kExpressiveQueueMask = static_cast<uint32_t>(kExpressiveQueueCapacity - 1);
    static constexpr size_t kDefaultPreallocatedFrames = 4096;

    void initializeChannelStateLocked();
    void resetChannelStateInPlaceLocked() noexcept;
    void enqueueExpressiveEvent(ExpressiveEventKind kind, int value1, int value2) noexcept;
    void drainExpressiveEventsLocked() noexcept;
    void applyExpressiveEventLocked(const ExpressiveEvent& ev) noexcept;

    tsf* soundFont = nullptr;
    juce::String filePath;
    
    double currentSampleRate = 44100.0;
    int currentBufferSize = 512;
    int activePreset = 0;
    float gain = 1.0f;
    float globalVolumeDb = -6.0f;
    
    // Pre-allocated render buffer for interleaved stereo audio
    std::vector<float> renderBuffer;

    // Lock-free SPSC ring buffer for audio-thread expressive MIDI events
    std::array<ExpressiveEvent, kExpressiveQueueCapacity> expressiveQueue {};
    std::atomic<uint32_t> expressiveWriteIdx { 0 };
    std::atomic<uint32_t> expressiveReadIdx { 0 };

    // Lock-free atomic state mirrors (updated immediately on event arrival)
    std::atomic<int> pitchWheelAtomic { 8192 };
    std::atomic<float> pitchRangeAtomic { 2.0f };
    std::atomic<int> modWheelAtomic { 0 };
    std::atomic<int> expressionAtomic { 127 };
    std::atomic<bool> sustainActiveAtomic { false };
    std::atomic<bool> portamentoEnabledAtomic { false };
    std::atomic<int> portamentoTimeAtomic { 0 };
    std::atomic<int> rpnMsbAtomic { 127 };
    std::atomic<int> rpnLsbAtomic { 127 };
    std::atomic<int> rpnDataMsbAtomic { 2 };
    std::atomic<int> rpnDataLsbAtomic { 0 };

    // Audio-thread modulation / RPN state (accessed only under render/note lock)
    int activeModWheel = 0;
    bool activePortamentoEnabled = false;
    int activePortamentoTime = 0;
    int lastMidiNote = -1;
    float portamentoOffsetSemitones = 0.0f;
    double vibratoPhase = 0.0;
    float baseTuningSemitones = 0.0f;
    bool tuningModApplied = false;
    int audioRpnMsb = 127;
    int audioRpnLsb = 127;
    int audioRpnDataMsb = 2;
    int audioRpnDataLsb = 0;
    
    juce::CriticalSection lock;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SF2Instrument)
};

} // namespace mmg
