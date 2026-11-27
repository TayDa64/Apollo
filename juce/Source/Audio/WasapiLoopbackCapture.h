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
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace Audio
{

struct WasapiAudioAppInfo
{
    uint32_t processId = 0;
    juce::String processName;   // e.g. "chrome.exe", "Spotify.exe"
    juce::String displayLabel;  // e.g. "Google Chrome — YouTube", "Spotify"
    bool isActive = false;      // Currently producing audio
};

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

    /** Returns true if Windows 10 (20348+) / Windows 11 per-process loopback API is available. */
    static bool isProcessLoopbackSupported() noexcept;

    /** Enumerate desktop applications with active/registered Windows audio sessions (excluding self). */
    static std::vector<WasapiAudioAppInfo> enumerateAudioApps();

    /** Start capturing default Windows playback endpoint via WASAPI loopback (all system audio). */
    bool start(SampleCallback callback);

    /** Start capturing a specific Windows application's process tree (includeProcessTree=true)
        or all system audio excluding targetPid (includeProcessTree=false, e.g. excluding Apollo).
        When includeProcessTree=false and process loopback is unavailable, falls back to default endpoint loopback. */
    bool startProcessLoopback(uint32_t targetPid,
                              bool includeProcessTree,
                              const juce::String& sourceLabel,
                              SampleCallback callback);

    /** Stop capture cleanly and wait briefly for worker thread teardown. */
    void stop();

    bool isRunning() const noexcept { return running.load(std::memory_order_relaxed); }
    double getSampleRate() const noexcept { return capturedSampleRate.load(std::memory_order_relaxed); }
    juce::String getStatusText() const;
    juce::String getLastError() const;

private:
    enum class CaptureMode
    {
        DefaultEndpoint = 0,
        ProcessIncludeTree,
        ProcessExcludeTree
    };

    void captureThreadMain(CaptureMode mode,
                           uint32_t targetPid,
                           juce::String sourceLabel,
                           SampleCallback callback);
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
