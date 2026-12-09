/*
  ==============================================================================

    MpcSampleCaptureEngine.h

    Unified live audio sampling & capture engine for the MPC Sample Chop Editor:
    1. Desktop App / System Audio Capture (Windows WASAPI Process Loopback for
       YouTube in browser, Spotify, Apple Music, Tidal, VLC, or all System Audio
       excluding Apollo) with live metering, threshold auto-start + pre-roll.
    2. Master Bus Resample (Free / 2 / 4 / 8 Bars locked to Project BPM).
    3. Direct YouTube / Audio URL Sample Grab (via yt-dlp + ffmpeg on background
       worker thread with clean cancellation and 120s safety cap).

    Decoupled from AudioEngine & UI so core DSP/buffering/threshold/bar-math
    and WAV persistence are 100% headless unit-testable.

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include "MpcPadSampler.h"
#include "WasapiLoopbackCapture.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace mmg
{

//==============================================================================
enum class MpcCaptureState
{
    Idle = 0,
    ArmedWaitingForAudio,   // Monitoring input; auto-triggers capture once peak >= threshold
    RecordingLoopback,      // Actively recording WASAPI App / System Loopback
    RecordingMaster,        // Actively recording Apollo Master Bus Resample
    DownloadingUrl          // Background yt-dlp + ffmpeg YouTube/URL sample grab
};

//==============================================================================
struct MpcCaptureResult
{
    bool success = false;
    std::shared_ptr<const MpcPadSampleData> sampleData;
    juce::File savedWavFile;
    juce::String sourceName;
    double detectedOrHintBpm = 0.0; // Non-zero for BPM-locked Master Resample
    juce::String errorMessage;
};

//==============================================================================
class MpcSampleCaptureEngine
{
public:
    using CompletionCallback = std::function<void(MpcCaptureResult)>;

    static constexpr double kMaxCaptureSeconds = MpcPadSampler::kMaxChopSourceSeconds; // 120.0 s
    static constexpr float kDefaultThresholdLinear = 0.0158f; // ~ -36 dBFS
    static constexpr double kPreRollSeconds = 0.045;          // 45 ms pre-roll so attack isn't clipped

    MpcSampleCaptureEngine();
    ~MpcSampleCaptureEngine();

    //==========================================================================
    // Pure Static Helpers (unit-testable, no hardware or network)
    //==========================================================================
    /** Compute exact stereo sample frame count for bar-locked Master Resample (4 beats/bar). */
    static int64_t computeBarResampleSampleCount(int numBars, double bpm, double sampleRate) noexcept;

    /** Validate an HTTP/HTTPS URL for safe yt-dlp invocation (rejects control chars/whitespace). */
    static bool isValidSampleUrl(const juce::String& url);

    /** Parse a user start-time string ("30", "1:15", "00:45", "1:05:10", "12.5") into non-negative seconds. */
    static double parseTimeToSeconds(const juce::String& text);

    /** Extract a start timestamp in seconds from a YouTube / media URL (?t=, &t=, #t=, start=).
        Supports seconds ("75", "12.5s"), h/m/s ("1m15s", "1h02m03s"), and colon ("0:45", "1:02:03").
        Returns 0.0 for missing, invalid, or negative timestamps. */
    static double extractUrlStartSeconds(const juce::String& url) noexcept;

    /** Format non-negative seconds as M:SS or H:MM:SS (preserving 0.1s fractional precision when non-integer). */
    static juce::String formatTimestamp(double seconds);

    /** Build yt-dlp --download-sections argument (e.g. "*0:30-1:30", "*0:12.5-0:17", "*1:05:10-1:05:40"). */
    static juce::String formatYtDlpSectionArg(double startSeconds, double durationSeconds);

    /** Pure C++ section trim: seeks AudioFormatReader to startSec, reads durSec, rewrites wavFile as
        a trimmed 24-bit WAV, and returns exact MpcPadSampleData (used on fallback / oversized downloads). */
    static std::shared_ptr<MpcPadSampleData> trimAudioFileToRange(const juce::File& wavFile,
                                                                  double startSec,
                                                                  double durSec,
                                                                  juce::AudioFormatManager& formatManager,
                                                                  juce::String* outError = nullptr);

    /** Sanitize a source label for use as a clean WAV filename stem. */
    static juce::String sanitizeFileStem(const juce::String& label);

    /** Build immutable MpcPadSampleData from stereo float vectors, optionally trimming leading silence. */
    static std::shared_ptr<MpcPadSampleData> buildSampleDataFromCaptured(const std::vector<float>& left,
                                                                         const std::vector<float>& right,
                                                                         double sampleRate,
                                                                         const juce::String& sampleName,
                                                                         bool trimLeadingSilence = true,
                                                                         float silenceThreshold = 0.0015f);

    /** Write a 24-bit WAV file to disk safely (creates parent directory if needed). */
    static bool writeSampleDataToWav(const MpcPadSampleData& data, const juce::File& outputFile);

    /** Choose target directory for captured samples (<project>/samples/captured or Documents/Apollo/CapturedSamples). */
    static juce::File resolveCapturedSamplesDirectory(const juce::File& projectFile);

    //==========================================================================
    // Live Capture Lifecycle
    //==========================================================================
    void setOutputDirectory(const juce::File& dir);
    juce::File getOutputDirectory() const;

    void setCompletionCallback(CompletionCallback cb);

    /** Start live Desktop App or System Audio capture via Windows WASAPI Loopback.
        @param targetPid           0 = System Audio (excluding Apollo); >0 = specific app process tree
        @param sourceLabel         Human-readable label (e.g. "Google Chrome - YouTube", "Spotify")
        @param waitForThreshold    If true, arms and auto-starts recording when input peak >= thresholdLinear
        @param thresholdLinear     Auto-start linear peak threshold (default -36 dB) */
    bool startAppOrSystemCapture(uint32_t targetPid,
                                 const juce::String& sourceLabel,
                                 bool waitForThreshold = true,
                                 float thresholdLinear = kDefaultThresholdLinear);

    /** Start recording Apollo's master bus or direct hardware Mic/Line input.
        @param numBars       0 = free length (manual stop); 2 / 4 / 8 = exact bar-locked auto-stop
        @param projectBpm    Current Apollo project BPM
        @param sampleRate    Current AudioEngine sample rate
        @param sourcePrefix  Clean filename/status prefix (e.g. "Master_Resample", "Mic_Sample", "MasterMic_Sample") */
    bool startMasterResample(int numBars,
                             double projectBpm,
                             double sampleRate,
                             const juce::String& sourcePrefix = "Master_Resample");

    /** Push audio frames from Apollo's master bus (called from AudioEngine::VisualizationListener).
        Also callable directly from headless unit tests. */
    void pushMasterAudioBlock(const float* left, const float* right, int numSamples, double sampleRate);

    /** Push external loopback frames directly (used internally by WASAPI callback and by headless unit tests). */
    void pushExternalAudioBlock(const float* left, const float* right, int numSamples, double sampleRate);

    /** Start headless-testable manual capture session (without opening real WASAPI hardware). */
    void startSyntheticExternalCaptureForTesting(const juce::String& sourceLabel,
                                                 bool waitForThreshold,
                                                 float thresholdLinear,
                                                 double maxSeconds = kMaxCaptureSeconds);

    /** Stop active loopback or master resample capture and finalize WAV + MpcPadSampleData.
        If discard=true, cancels without invoking completion callback. */
    MpcCaptureResult stopCapture(bool discard = false);

    /** Start background YouTube / URL audio sample grab via yt-dlp + ffmpeg. */
    bool startYouTubeUrlGrab(const juce::String& url,
                             double startSeconds,
                             double durationSeconds,
                             const juce::String& pythonExecutablePath,
                             juce::AudioFormatManager& formatManager);

    /** Cancel any active URL download or capture cleanly (bounded teardown). */
    void cancelAll();

    //==========================================================================
    // Status & Metering (thread-safe / lock-free)
    //==========================================================================
    MpcCaptureState getState() const noexcept { return state.load(std::memory_order_relaxed); }
    bool isBusy() const noexcept { return getState() != MpcCaptureState::Idle; }
    /** Check if capture hit its target bar count, max cap, or an unexpected loopback stop. */
    bool hasAutoStopReady() const noexcept;
    float getInputPeakLevel() const noexcept { return inputPeakLevel.load(std::memory_order_relaxed); }
    double getCapturedSeconds() const noexcept;
    double getTargetSeconds() const noexcept { return targetSeconds.load(std::memory_order_relaxed); }
    juce::String getStatusText() const;

private:
    void resetBuffersLocked(double sampleRate, int64_t targetFrames, int64_t maxFrames, bool waitForThreshold, float threshold, bool reserveFullMax = false);
    void appendToPreRollLocked(const float* left, const float* right, int numSamples);
    void flushPreRollToCaptureLocked();
    MpcCaptureResult finalizeCapturedAudioLocked(bool saveToDisk);
    void setStatusText(const juce::String& text);
    void joinUrlThread();

    Audio::WasapiLoopbackCapture loopbackCapture;

    mutable std::mutex captureMutex;
    std::vector<float> capturedLeft;
    std::vector<float> capturedRight;
    std::vector<float> preRollLeft;
    std::vector<float> preRollRight;
    int preRollWritePos = 0;
    int preRollValidCount = 0;
    int preRollCapacity = 2048;

    double activeSampleRate = 48000.0;
    int activeMasterBars = 0;
    double activeMasterBpm = 0.0;
    int64_t targetSampleCount = 0;   // 0 = free length
    int64_t maxSampleCount = 0;
    float armThresholdLinear = kDefaultThresholdLinear;
    bool trimSilenceOnFinish = true;
    double hintBpm = 0.0;
    juce::String activeSourceName;
    juce::File outputDirectory;

    std::atomic<MpcCaptureState> state { MpcCaptureState::Idle };
    std::atomic<bool> usingRealLoopback { false };
    std::atomic<float> inputPeakLevel { 0.0f };
    std::atomic<int64_t> capturedFrameCount { 0 };
    std::atomic<double> capturedSampleRateAtomic { 48000.0 };
    std::atomic<double> targetSeconds { 0.0 };
    std::atomic<bool> autoStopTriggered { false };

    mutable std::mutex statusMutex;
    juce::String statusText { "Ready to sample" };

    mutable std::mutex callbackMutex;
    CompletionCallback completionCallback;

    // Background URL download state (worker thread owns child process + job object)
    std::thread urlWorkerThread;
    std::atomic<bool> urlCancelRequested { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MpcSampleCaptureEngine)
};

} // namespace mmg
