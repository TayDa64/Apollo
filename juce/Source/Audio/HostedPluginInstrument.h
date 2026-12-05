/*
  ==============================================================================

    HostedPluginInstrument.h

    Format-agnostic hosted instrument interface (IHostedInstrument),
    native JUCE 8 VST3 / AudioProcessor wrapper (Vst3HostedInstrument),
    and safe floating plugin editor window (PluginEditorWindow).

    Designed so future MIT CLAP hosting can implement IHostedInstrument
    without changing AudioEngine.

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace mmg
{

//==============================================================================
/**
    Format-agnostic interface for hosted third-party instrument plugins
    (VST3 today, CLAP in future slices).
*/
class IHostedInstrument
{
public:
    virtual ~IHostedInstrument() = default;

    /** Stable catalog identifier, e.g. "vst3:vital_1a2b3c4d". */
    virtual juce::String getPluginId() const = 0;

    /** Human-readable plugin name, e.g. "Vital". */
    virtual juce::String getPluginName() const = 0;

    /** Plugin format identifier, e.g. "VST3". */
    virtual juce::String getFormatName() const = 0;

    /** Prepares DSP state and pre-allocates real-time scratch buffers. */
    virtual void prepare(double sampleRate, int maxBlockSize) = 0;

    /** Resets internal DSP tail / voice state. */
    virtual void reset() = 0;

    /** Toggles real-time vs offline (non-realtime bounce) processing mode. */
    virtual void setNonRealtime(bool isNonRealtime) = 0;

    /**
        Renders MIDI events and ADDS stereo plugin output into outputBuffer
        starting at startSample for numSamples frames.

        Real-time safe: performs zero heap allocations when prepared.
    */
    virtual void renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                 const juce::MidiBuffer& midiMessages,
                                 int startSample,
                                 int numSamples) = 0;

    /** Serializes current plugin state chunk to a Base64 string. */
    virtual juce::String saveStateBase64() const = 0;

    /** Restores plugin state from a Base64-encoded state chunk. */
    virtual bool loadStateBase64(const juce::String& base64State) = 0;

    /** Returns true if the underlying plugin provides a custom UI editor. */
    virtual bool hasEditor() const = 0;

    /** Returns the underlying AudioProcessor (non-owning). */
    virtual juce::AudioProcessor* getAudioProcessor() = 0;

    /** Sends All Notes Off (CC123) and All Sound Off (CC120) on channels 1..16. */
    virtual void allNotesOff() = 0;
};

//==============================================================================
/**
    IHostedInstrument implementation wrapping a JUCE AudioPluginInstance
    (e.g. VST3) or any generic juce::AudioProcessor (enabling headless mock
    synth unit tests without installed VST3 binaries).

    Real-time audio thread safety:
    - Zero heap allocations in renderNextBlock() once prepare() has been called.
    - Uses ScopedTryLock on real-time callbacks and ScopedLock when non-realtime.
    - Sanitizes NaN/Inf to 0.0f and clamps output to [-4.0f, 4.0f].
    - Handles mono, stereo, and multi-channel bus layouts safely.
*/
class Vst3HostedInstrument : public IHostedInstrument
{
public:
    static constexpr float kOutputClampLimit = 4.0f;

    /** Wraps an instantiated AudioPluginInstance (typically from VST3PluginFormat). */
    Vst3HostedInstrument(std::unique_ptr<juce::AudioPluginInstance> instance,
                         const juce::String& pluginIdIn,
                         const juce::String& pluginNameIn = {},
                         const juce::String& formatNameIn = "VST3");

    /** Wraps any juce::AudioProcessor (useful for headless mock synth tests). */
    Vst3HostedInstrument(std::unique_ptr<juce::AudioProcessor> processorIn,
                         const juce::String& pluginIdIn,
                         const juce::String& pluginNameIn = {},
                         const juce::String& formatNameIn = "VST3");

    /** Releases DSP resources before destroying the wrapped processor.
        Any PluginEditorWindow referencing this processor MUST be detached/destroyed first. */
    ~Vst3HostedInstrument() override;

    juce::String getPluginId() const override;
    juce::String getPluginName() const override;
    juce::String getFormatName() const override;

    void prepare(double sampleRate, int maxBlockSize) override;
    void reset() override;
    void setNonRealtime(bool isNonRealtime) override;

    void renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                         const juce::MidiBuffer& midiMessages,
                         int startSample,
                         int numSamples) override;

    juce::String saveStateBase64() const override;
    bool loadStateBase64(const juce::String& base64State) override;

    bool hasEditor() const override;
    juce::AudioProcessor* getAudioProcessor() override;
    void allNotesOff() override;

    /** Returns true if prepare() has completed successfully. */
    bool isPrepared() const noexcept;

    /** Returns whether non-realtime (offline bounce) mode is enabled. */
    bool isNonRealtime() const noexcept;

private:
    static constexpr int kMaxStackChannelPtrs = 32;
    static constexpr int kMaxAllNotesOffBlockSize = 32;
    static constexpr size_t kWorkingMidiReserveBytes = 16384;
    static constexpr size_t kAllNotesOffMidiReserveBytes = 1024;

    void negotiateStereoBusLayoutLocked();
    void renderNextBlockLocked(juce::AudioBuffer<float>& outputBuffer,
                               const juce::MidiBuffer& midiMessages,
                               int startSample,
                               int numSamples);
    void mixSanitizedChunkToOutput(juce::AudioBuffer<float>& outputBuffer,
                                   int outputStartSample,
                                   int numSamples) const noexcept;
    static void appendAllNotesOffEvents(juce::MidiBuffer& target, int sampleOffset);
    static float sanitizeSample(float value) noexcept;

    std::unique_ptr<juce::AudioProcessor> processor;
    juce::String pluginId;
    juce::String pluginName;
    juce::String formatName;

    mutable juce::CriticalSection processLock;
    juce::AudioBuffer<float> scratchBuffer;
    std::vector<float*> scratchChannelPtrs;
    juce::MidiBuffer workingMidiBuffer;

    juce::AudioBuffer<float> allNotesOffAudioBuffer;
    juce::MidiBuffer allNotesOffMidiBuffer;

    double preparedSampleRate = 44100.0;
    int preparedMaxBlockSize = 0;
    int mainOutputChannelOffset = 0;
    int mainOutputChannelCount = 0;
    bool prepared = false;

    std::atomic<bool> nonRealtime { false };
    std::atomic<bool> pendingAllNotesOff { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Vst3HostedInstrument)
};

//==============================================================================
/**
    Dark-themed floating DocumentWindow hosting a plugin's AudioProcessorEditor
    (with automatic fallback to juce::GenericAudioProcessorEditor).

    Lifetime rule:
    - PluginEditorWindow MUST be destroyed (or detachEditor() called) BEFORE
      the owning AudioPluginInstance / AudioProcessor is destroyed.
*/
class PluginEditorWindow : public juce::DocumentWindow
{
public:
    PluginEditorWindow(const juce::String& title,
                       juce::AudioProcessor& processor,
                       std::function<void()> onClosedCallback = nullptr,
                       bool showImmediately = true);

    ~PluginEditorWindow() override;

    /** Safely detaches and deletes the AudioProcessorEditor content component.
        Idempotent; safe to call before destroying the owning AudioProcessor. */
    void detachEditor();

    /** Returns true if an editor component is currently attached. */
    bool hasAttachedEditor() const noexcept;

    /** Returns the processor associated with this window (nullptr after detachEditor). */
    juce::AudioProcessor* getAttachedProcessor() const noexcept;

    /** Returns true if the fallback GenericAudioProcessorEditor was instantiated. */
    bool isUsingGenericEditor() const noexcept;

    void closeButtonPressed() override;

private:
    juce::AudioProcessor* attachedProcessor = nullptr;
    std::function<void()> onClosed;
    bool usingGenericEditor = false;
    bool closeNotified = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginEditorWindow)
};

} // namespace mmg
