/*
  ==============================================================================

    IndependentAudioInput.h

    Independent Cross-Device / Cross-Sample-Rate Windows WASAPI Audio Input
    capture engine for Apollo.

    Allows capturing from ANY active Windows recording endpoint (e.g. Tascam
    Portacapture X8 at 96 kHz / 48 kHz, Focusrite inputs, or a USB mic) at its
    own native WASAPI Shared mix format while Apollo's playback AudioDeviceManager
    stays on a completely separate output device & sample rate (e.g. Focusrite
    output at 48 kHz or Bluetooth A2DP headphones kept strictly output-only to
    avoid 16 kHz HFP degradation).

    Real-Time Thread Safety:
    - Producer: dedicated WASAPI capture thread (or synthetic test injector)
      pushes planar float frames into a pre-allocated lock-free SPSC ring buffer.
    - Consumer: AudioEngine audio callback calls pullResampledBlock(), which
      performs zero heap allocations and zero blocking locks, using per-channel
      juce::LagrangeInterpolator with a gentle +/-0.2% clock-drift servo.
    - Startup (1500 ms) and teardown (400 ms) are strictly bounded with shared
      session ownership so a stalled Windows capture driver can never freeze the
      UI thread or dangle pointers after destruction.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace mmg
{

//==============================================================================
struct CaptureDeviceInfo
{
    juce::String id;
    juce::String name;
    double nativeSampleRate = 48000.0;
    int numChannels = 0;
    int bitsPerSample = 0;
    bool isFloat = false;
    bool isDefault = false;
    bool isBluetoothHint = false;
    bool isAsio = false;
    juce::StringArray channelNames;
};

//==============================================================================
class IndependentAudioInput
{
public:
    static constexpr int kMaxChannels = 16;
    static constexpr int kRingCapacityFrames = 32768;
    static constexpr int kScratchInputFrames = 16384;
    static constexpr int kDefaultStartupTimeoutMs = 1500;
    static constexpr int kDefaultStopTimeoutMs = 400;

    IndependentAudioInput();
    ~IndependentAudioInput();

    //==========================================================================
    // Discovery & Hardware Heuristics
    //==========================================================================

    /** Returns true on Windows where independent WASAPI capture is available. */
    static bool isSupportedOnThisPlatform() noexcept;

    /** Heuristic check for Bluetooth audio endpoints (A2DP / HFP / headsets). */
    static bool isLikelyBluetoothDeviceName(const juce::String& deviceName);

    /** Bounded enumeration of active Windows WASAPI capture endpoints AND live
        registered Windows ASIO capture drivers (e.g. Tascam Portacapture X8,
        Focusrite USB ASIO) with their native sample rates, channel counts, and names.
        Pass skipAsioDriverNames for any ASIO driver already opened by AudioDeviceManager
        so enumeration never double-opens an active ASIO driver. */
    static std::vector<CaptureDeviceInfo> enumerateWindowsCaptureDevices(
        int timeoutMs = kDefaultStartupTimeoutMs,
        const juce::StringArray& skipAsioDriverNames = {});

    //==========================================================================
    // Live Capture Lifecycle (Bounded Startup & Teardown)
    //==========================================================================

    /** Start independent WASAPI Shared capture on the given endpoint ID or friendly name
        (empty = Windows default eCapture/eMultimedia endpoint). Opens the device at its
        own native GetMixFormat() sample rate and channel count without touching output.
        @returns Empty string on success, or human-readable error message on failure. */
    juce::String start(const juce::String& deviceIdOrName, int timeoutMs = kDefaultStartupTimeoutMs);

    /** Stop live or synthetic capture with bounded teardown (never deadlocks UI). */
    void stop();

    /** True when live WASAPI capture thread is actively streaming. */
    bool isRunning() const noexcept;

    /** True when either live WASAPI/ASIO capture or synthetic test input is active. */
    bool isActive() const noexcept;

    /** True when the active independent capture backend is a native Windows ASIO driver. */
    bool isUsingAsio() const noexcept;

    //==========================================================================
    // Audio-Thread Pull & Lock-Free Resampling (Zero Allocations / Zero Locks)
    //==========================================================================

    /** Pull and resample numSamples frames from the SPSC ring buffer into dest at
        destSampleRate. Uses pre-allocated scratch buffers and per-channel
        juce::LagrangeInterpolator with a gentle +/-0.2% clock-drift servo.
        @returns Number of active input channels written into dest (0 if inactive). */
    int pullResampledBlock(juce::AudioBuffer<float>& dest,
                           int numSamples,
                           double destSampleRate) noexcept;

    //==========================================================================
    // Stream Metadata, Latency & Metering (Thread-Safe)
    //==========================================================================

    double getNativeSampleRate() const noexcept;
    int getNumChannels() const noexcept;
    int getWasapiPeriodFrames() const noexcept;
    int getEstimatedInputLatencySamples(double destSampleRate) const noexcept;

    juce::String getActiveDeviceId() const;
    juce::String getActiveDeviceName() const;
    juce::String getLastError() const;
    void clearLastError();
    juce::StringArray getChannelNames() const;

    float getLiveInputPeak() const noexcept;
    float getLiveInputRms() const noexcept;
    float getChannelPeak(int channelIndex) const noexcept;
    int getActivePeakChannelIndex() const noexcept;

    uint64_t getUnderflowCount() const noexcept;
    uint64_t getOverflowCount() const noexcept;
    int getRingAvailableFrames() const noexcept;

    //==========================================================================
    // Headless Synthetic Test API (Exercises Exact Same SPSC Ring & SRC Path)
    //==========================================================================

    void prepareForSyntheticInput(double sourceSampleRate,
                                  int numChannels,
                                  const juce::String& deviceName = "Synthetic Input",
                                  int simulatedPeriodFrames = 480);

    int pushSyntheticSamples(const juce::AudioBuffer<float>& source,
                             int startSample,
                             int numSamples) noexcept;

    void stopSyntheticInput();

private:
    // Shared ownership guarantees a detached stalled Windows driver thread can never
    // touch freed memory even if IndependentAudioInput is destroyed before the driver unblocks.
    struct SharedRingState
    {
        SharedRingState();

        void resetStream(double sampleRate,
                         int numChannels,
                         const juce::String& deviceId,
                         const juce::String& deviceName,
                         int periodFrames,
                         bool synthetic,
                         bool asio = false,
                         const juce::StringArray& hwChannelNames = {});

        int pushPlanarFrames(const float* const* channelPtrs,
                             int numChannels,
                             int numFrames) noexcept;

        void setError(const juce::String& err);
        juce::String getError() const;
        void clearLivePeaks() noexcept;
        void waitForNoActiveConsumers(int maxWaitMs = 50) const noexcept;

        juce::AudioBuffer<float> ringBuffer;
        juce::AbstractFifo fifo { kRingCapacityFrames };

        std::atomic<bool> active { false };
        std::atomic<bool> liveRunning { false };
        std::atomic<bool> syntheticMode { false };
        std::atomic<bool> asioMode { false };
        std::atomic<bool> mutedForReset { false };
        std::atomic<int> activeConsumers { 0 };
        std::atomic<double> nativeSampleRate { 48000.0 };
        std::atomic<int> numChannels { 0 };
        std::atomic<int> wasapiPeriodFrames { 480 };
        std::atomic<uint64_t> streamGeneration { 0 };

        std::atomic<float> liveInputPeak { 0.0f };
        std::atomic<float> liveInputRms { 0.0f };
        std::array<std::atomic<float>, kMaxChannels> channelPeaks {};
        std::atomic<int> activePeakChannel { -1 };
        std::atomic<uint64_t> underflowCount { 0 };
        std::atomic<uint64_t> overflowCount { 0 };

        mutable std::mutex infoMutex;
        juce::String activeDeviceId;
        juce::String activeDeviceName;
        juce::StringArray hardwareChannelNames;
        juce::String lastError;
    };

    struct CaptureSession;
    friend struct AsioLiveContext;

    std::shared_ptr<SharedRingState> state;
    std::shared_ptr<CaptureSession> activeSession;
    std::thread captureThread;
    mutable std::recursive_mutex lifecycleMutex;

    // Consumer-only (audio thread) resampling state - never touched by capture thread
    std::array<juce::LagrangeInterpolator, kMaxChannels> resamplers;
    juce::AudioBuffer<float> resampleInputScratch;
    uint64_t consumerGeneration = 0;
    bool consumerPrimed = false;
    bool consumerWasAudible = false;
    std::array<float, kMaxChannels> consumerLastSamples {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(IndependentAudioInput)
};

} // namespace mmg
