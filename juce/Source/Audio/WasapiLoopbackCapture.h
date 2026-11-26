/*
  ==============================================================================

    WasapiLoopbackCapture.h

    Native Windows WASAPI system audio loopback capture for profiling external
    audio sources (Spotify, YouTube, browser, Apple Music, etc.) inside Apollo's
    Spectrum / Tonal Balance suite.

    Thread-safe, bounded shutdown, zero UI thread blocking.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

namespace Audio
{

class WasapiLoopbackCapture
{
public:
    using SampleCallback = std::function<void(const float* left,
                                              const float* right,
                                              int numSamples,
                                              double sampleRate)>;

    WasapiLoopbackCapture() = default;
    ~WasapiLoopbackCapture();

    /** Returns true on Windows where WASAPI loopback capture is supported. */
    static bool isSupportedOnThisPlatform() noexcept;

    /** Start capturing default Windows playback endpoint via WASAPI loopback. */
    bool start(SampleCallback callback);

    /** Stop capture cleanly and wait briefly for worker thread teardown. */
    void stop();

    bool isRunning() const noexcept { return running.load(std::memory_order_relaxed); }
    double getSampleRate() const noexcept { return capturedSampleRate.load(std::memory_order_relaxed); }
    juce::String getStatusText() const;
    juce::String getLastError() const;

private:
    void captureThreadMain(SampleCallback callback);
    void setStatus(const juce::String& status, const juce::String& error = {});

    std::atomic<bool> stopRequested { false };
    std::atomic<bool> running { false };
    std::atomic<double> capturedSampleRate { 48000.0 };
    std::thread captureThread;

    mutable std::mutex statusMutex;
    juce::String statusText { "Idle" };
    juce::String lastError;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WasapiLoopbackCapture)
};

} // namespace Audio
