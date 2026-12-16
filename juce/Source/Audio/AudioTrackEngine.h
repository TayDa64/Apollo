/*
  ==============================================================================

    AudioTrackEngine.h

    Decoupled, headless-testable linear Audio Track engine for Apollo.
    Zero UI dependencies.

    Features:
    - Unlimited linear Audio Tracks keyed by stable int trackId (independent of
      AudioEngine's 16 MIDI tracks)
    - Per-track Input Trim (-24..+24 dB), Phase Invert, 2nd-order Butterworth
      HPF (Off / 80 Hz / 120 Hz), Mono/Stereo hardware input routing, Input
      Monitoring (Off / Auto / In), Equal-Power Pan, Volume, Mute, Solo, Armed,
      and lock-free Input/Output Peak & RMS meters
    - Multi-clip timeline playback: beat-anchored at startBeats, original pitch &
      speed (unaffected by live playbackRateRatio), fractional sample-rate
      conversion, click-free fade-in/fade-out ramps, per-clip gain & mute
    - Lock-free multi-track 24-bit WAV recording via AudioFormatWriter::ThreadedWriter
      with automatic round-trip latency compensation and live peak ring snapshots
    - Sample-accurate audio-thread Metronome Click & Count-In generator

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>

#include "StemLoudnessAnalyzer.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace mmg
{

//==============================================================================
enum class AudioHpfMode : int
{
    Off   = 0,
    Hz80  = 1,
    Hz120 = 2
};

enum class AudioMonitorMode : int
{
    Off  = 0,
    Auto = 1,
    In   = 2
};

//==============================================================================
struct AudioClipData
{
    juce::String id;
    juce::String name;
    juce::String filePath;
    double startBeats = 0.0;
    double recordedBpm = 120.0;
    double sourceOffsetSeconds = 0.0;
    double durationSeconds = 0.0;
    float gainDb = 0.0f;
    double fadeInSeconds = 0.0;
    double fadeOutSeconds = 0.0;
    bool muted = false;
    uint32_t colour = 0xff2ec4b6u;
    bool loopEnabled = false;
    float loopStartFrac = 0.0f;
    float loopEndFrac = 1.0f;
    bool reverse = false;
};

//==============================================================================
struct AudioTrackConfig
{
    int trackId = 0;
    juce::String name;
    float volume = 0.8f;
    float pan = 0.0f;
    bool muted = false;
    bool soloed = false;
    bool armed = false;
    float inputTrimDb = 0.0f;
    float gainTrimDb = 0.0f;       // Pre-fader timeline playback gain trim (-24..+24 dB)
    bool phaseInvert = false;
    AudioHpfMode hpfMode = AudioHpfMode::Off;
    float hpfCutoffHz = 0.0f;      // 0 = legacy hpfMode; 20..2000 Hz = continuous 2nd-order TPT HPF
    float lpfCutoffHz = 20000.0f;  // >= 19900 Hz = bypass; 400..20000 Hz = continuous 2nd-order TPT LPF
    int inputChannelIndex = 0;
    bool isStereoInput = false;
    AudioMonitorMode monitorMode = AudioMonitorMode::Auto;
    float sendA = 0.0f;
    float sendB = 0.0f;
};

//==============================================================================
struct AudioTrackMeters
{
    float inputPeak = 0.0f;
    float inputRms = 0.0f;
    float outputPeak = 0.0f;
    float outputRms = 0.0f;
    float inputPeakL = 0.0f;
    float inputPeakR = 0.0f;
    float inputRmsL = 0.0f;
    float inputRmsR = 0.0f;
    float outputPeakL = 0.0f;
    float outputPeakR = 0.0f;
    float outputRmsL = 0.0f;
    float outputRmsR = 0.0f;
};

//==============================================================================
struct LiveRecordingSnapshot
{
    int trackId = -1;
    double startBeats = 0.0;
    double recordedBpm = 120.0;
    double durationSeconds = 0.0;
    std::vector<float> peakEnvelope;
};

//==============================================================================
/** Pure, headless-testable non-destructive Audio Clip editing math. */
struct AudioClipMath
{
    static constexpr double kDefaultMinClipDurationSeconds = 0.05;

    struct SplitResult
    {
        bool valid = false;
        AudioClipData left;
        AudioClipData right;
    };

    /** Clamp fade-in and fade-out to [0, durationSeconds] with fadeIn + fadeOut <= durationSeconds. */
    static void clampFades(double durationSeconds,
                           double& fadeInSeconds,
                           double& fadeOutSeconds,
                           bool prioritizeFadeIn = true);

    /** Non-destructively trim left edge of clip by shifting startBeats to targetStartBeats.
        Keeps the clip's right edge anchored on the timeline, clamping sourceOffsetSeconds >= 0,
        startBeats >= 0, durationSeconds >= minDurationSeconds, and fades within duration. */
    static void trimLeftEdge(AudioClipData& clip,
                             double targetStartBeats,
                             double songBpm,
                             double maxSourceDurationSeconds = 0.0,
                             double minDurationSeconds = kDefaultMinClipDurationSeconds);

    /** Non-destructively trim right edge of clip to targetDurationSeconds, clamping to
        [minDurationSeconds, maxSourceDurationSeconds - sourceOffsetSeconds] (when maxSource > 0)
        and clamping fades within the resulting duration. */
    static void trimRightEdge(AudioClipData& clip,
                              double targetDurationSeconds,
                              double maxSourceDurationSeconds = 0.0,
                              double minDurationSeconds = kDefaultMinClipDurationSeconds);

    /** Split clip non-destructively at splitBeat. Returns valid=false if splitBeat does not
        leave at least minDurationSeconds on both sides. */
    static SplitResult splitAtBeat(const AudioClipData& clip,
                                   double splitBeat,
                                   double songBpm,
                                   double minDurationSeconds = kDefaultMinClipDurationSeconds);
};

//==============================================================================
class AudioTrackEngine
{
public:
    static constexpr float kMaxLinearGain = 3.9810717f; // +12.0 dB

    struct RenderContext
    {
        double sampleRate = 44100.0;
        int numSamples = 0;
        bool transportPlaying = false;
        double blockStartSeconds = 0.0;
        double nativeBpm = 120.0;
        double playbackRateRatio = 1.0;
        bool anySoloExternal = false;
        bool audioRecordingActive = false;
        bool renderMetronome = true;
        const juce::AudioBuffer<float>* inputBuffer = nullptr;
        int inputStartSample = 0;
        juce::AudioBuffer<float>* auxSendABuffer = nullptr;
        juce::AudioBuffer<float>* auxSendBBuffer = nullptr;
    };

    AudioTrackEngine();
    ~AudioTrackEngine();

    //==========================================================================
    // Lifecycle
    //==========================================================================
    void prepareToPlay(double sampleRate, int maxBlockSize);
    void releaseResources();

    //==========================================================================
    // Track Management (unlimited, keyed by stable int trackId)
    //==========================================================================
    int addTrack(const juce::String& name = {}, int requestedTrackId = -1);
    void addOrUpdateTrack(const AudioTrackConfig& config);
    bool removeTrack(int trackId);
    void clearAllTracks();

    bool hasTrack(int trackId) const;
    int getNumTracks() const;
    std::vector<int> getTrackIds() const;
    bool getTrackConfig(int trackId, AudioTrackConfig& outConfig) const;

    //==========================================================================
    // Per-Track Controls (thread-safe)
    //==========================================================================
    void setTrackName(int trackId, const juce::String& name);
    void setTrackVolume(int trackId, float volume);
    void setTrackPan(int trackId, float pan);
    void setTrackMute(int trackId, bool muted);
    void setTrackSolo(int trackId, bool soloed);
    void setTrackArmed(int trackId, bool armed);

    struct TrackMuteSoloSnapshot
    {
        int trackId = 0;
        juce::String name;
        bool muted = false;
        bool soloed = false;
        bool hasClipsInWindow = false;
    };

    /** Thread-safe snapshot of all Audio Tracks' mute/solo state and whether each track
        has at least one unmuted playable clip overlapping [windowStartBeats, windowEndBeats). */
    std::vector<TrackMuteSoloSnapshot> snapshotTrackMuteSoloForWindow(double windowStartBeats,
                                                                      double windowEndBeats,
                                                                      double effectiveBpm = 0.0) const;

    /** Restore per-track muted/soloed flags from a prior snapshot. */
    void restoreTrackMuteSolo(const std::vector<TrackMuteSoloSnapshot>& snap);
    void setTrackInputTrimDb(int trackId, float trimDb);
    void setTrackGainTrimDb(int trackId, float trimDb);
    float getTrackGainTrimDb(int trackId) const;
    void setTrackPhaseInvert(int trackId, bool inverted);
    void setTrackHpfMode(int trackId, AudioHpfMode mode);
    void setTrackHpfCutoffHz(int trackId, float hz);
    float getTrackHpfCutoffHz(int trackId) const;
    void setTrackLpfCutoffHz(int trackId, float hz);
    float getTrackLpfCutoffHz(int trackId) const;
    void setTrackInputChannel(int trackId, int inputChannelIndex, bool isStereoInput);
    void setTrackMonitorMode(int trackId, AudioMonitorMode mode);
    void setTrackAuxSend(int trackId, int busIndex, float level);
    float getTrackAuxSend(int trackId, int busIndex) const;
    bool hasAnyActiveAuxSend(int busIndex) const;

    //==========================================================================
    // Per-Track Live FX Inserts (off-thread prepare, lock-free audio-thread swap)
    //==========================================================================
    struct TrackFxSlot
    {
        enum class SlotRouting : uint8_t
        {
            Stereo   = 0,
            MidOnly  = 1,
            SideOnly = 2
        };

        juce::String id;
        juce::String type;
        bool enabled = true;
        std::atomic<float> preGainLinear { 1.0f };
        std::atomic<float> postGainLinear { 1.0f };
        std::atomic<int> routing { static_cast<int>(SlotRouting::Stereo) };
        int sourceJsonIndex = -1;
        bool hasTail = false;
        std::unique_ptr<juce::AudioProcessor> processor;

        TrackFxSlot() = default;
        TrackFxSlot(TrackFxSlot&& other) noexcept
            : id(std::move(other.id)),
              type(std::move(other.type)),
              enabled(other.enabled),
              preGainLinear(other.preGainLinear.load(std::memory_order_relaxed)),
              postGainLinear(other.postGainLinear.load(std::memory_order_relaxed)),
              routing(other.routing.load(std::memory_order_relaxed)),
              sourceJsonIndex(other.sourceJsonIndex),
              hasTail(other.hasTail),
              processor(std::move(other.processor))
        {
        }

        TrackFxSlot& operator=(TrackFxSlot&& other) noexcept
        {
            if (this != &other)
            {
                id = std::move(other.id);
                type = std::move(other.type);
                enabled = other.enabled;
                preGainLinear.store(other.preGainLinear.load(std::memory_order_relaxed), std::memory_order_relaxed);
                postGainLinear.store(other.postGainLinear.load(std::memory_order_relaxed), std::memory_order_relaxed);
                routing.store(other.routing.load(std::memory_order_relaxed), std::memory_order_relaxed);
                sourceJsonIndex = other.sourceJsonIndex;
                hasTail = other.hasTail;
                processor = std::move(other.processor);
            }
            return *this;
        }

        TrackFxSlot(const TrackFxSlot&) = delete;
        TrackFxSlot& operator=(const TrackFxSlot&) = delete;
    };

    using SlotRouting = TrackFxSlot::SlotRouting;

    struct TrackFxChain
    {
        std::vector<TrackFxSlot> slots;
        juce::String sourceJson;
        double preparedSampleRate = 44100.0;
        int preparedBlockSize = 512;
        bool hasAnyTail = false;
        juce::AudioBuffer<float> msScratch;
        std::atomic<bool> liveParamsMutated { false };

        bool hasActiveFx() const noexcept;
        bool hasActiveReverb() const noexcept;
        bool updateSlotParameter(const juce::String& slotId,
                                 const juce::String& paramKey,
                                 float value) noexcept;
        juce::String exportCurrentJson() const;
        void process(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi);
        void processChunked(juce::AudioBuffer<float>& buffer,
                            int startSample,
                            int numSamples,
                            juce::MidiBuffer& scratchMidi);
        void reset();
    };

    using TrackFxChainPtr = std::shared_ptr<TrackFxChain>;

    /** Build and prepare an immutable FX chain from a JSON array var off the audio thread. */
    static TrackFxChainPtr buildPreparedFxChain(const juce::var& chainJson,
                                                double sampleRate,
                                                int maxBlockSize);

    /** Replace the live FX insert chain for an Audio Track from a JSON array var.
        Prepares all DSP processors off the audio thread and swaps atomically under
        a tiny SpinLock with deferred retirement so the audio thread never allocates or frees. */
    bool setTrackFXChain(int trackId, const juce::var& chainJson);
    bool setTrackFXChainFromJsonString(int trackId, const juce::String& jsonText);
    bool setTrackFXParameterLive(int trackId,
                                 const juce::String& slotId,
                                 const juce::String& paramKey,
                                 float value) noexcept;
    void clearTrackFXChain(int trackId);
    juce::String getTrackFXChainJson(int trackId) const;
    int getTrackFXCount(int trackId) const;

    /** Reset all per-track HPF & FX processor internal states immediately (only call when audio
        callbacks are paused, e.g., before/after offline bounce). Also clears output meters. */
    void resetAllTrackDspStates();

    /** Thread-safe request to reset all per-track HPF & FX processor states on the next audio block
        (safe to call from UI/message thread during live playback, e.g., on Stop or Seek). */
    void requestAllTrackDspReset();

    //==========================================================================
    // Metering (lock-free atomic reads)
    //==========================================================================
    AudioTrackMeters getTrackMeters(int trackId) const;

    //==========================================================================
    // Clip Management
    //==========================================================================
    juce::String addClip(int trackId,
                         const AudioClipData& clip,
                         juce::AudioFormatManager* externalFormatManager = nullptr);

    juce::String addClipFromBuffer(int trackId,
                                   const AudioClipData& clip,
                                   std::shared_ptr<const juce::AudioBuffer<float>> buffer,
                                   double bufferSampleRate);

    bool updateClip(int trackId, const AudioClipData& clip);
    bool setClipGainDbLive(int trackId, const juce::String& clipId, float gainDb) noexcept;
    bool setClipGainDbLive(int trackId, int clipId, float gainDb) noexcept;
    bool removeClip(int trackId, const juce::String& clipId);
    bool moveClipToTrack(int fromTrackId, int toTrackId, const juce::String& clipId, double newStartBeats);
    void clearTrackClips(int trackId);
    std::vector<AudioClipData> getTrackClips(int trackId) const;

    /** Read-only view of a clip's already-decoded AudioBuffer for zero-I/O UI waveform caching. */
    struct DecodedClipView
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 44100.0;
        int numSamples = 0;
        int sourceChannels = 1;
    };
    bool getClipDecodedView(int trackId, const juce::String& clipId, DecodedClipView& outView) const;

    /** Convenience static wrapper forwarding to StemLoudnessAnalyzer::computeAutoLevelGainDb(). */
    static float computeAutoLevelGainDb(const juce::AudioBuffer<float>& buffer,
                                        double sampleRate,
                                        float targetRmsDbfs = -18.0f,
                                        float peakCeilingDbfs = -3.0f,
                                        float maxBoostDb = 24.0f,
                                        float minFloorDbfs = -65.0f) noexcept
    {
        return StemLoudnessAnalyzer::computeAutoLevelGainDb(buffer,
                                                           sampleRate,
                                                           targetRmsDbfs,
                                                           peakCeilingDbfs,
                                                           maxBoostDb,
                                                           minFloorDbfs);
    }

    /** Deferred asset & FX-chain garbage collection (call on message/UI thread).
        Releases retired DecodedAudioAsset buffers and TrackFxChains that are no longer
        referenced by the audio thread.
        @returns Number of retired assets/chains actually freed on this call. */
    int collectRetiredAssets();
    size_t getRetiredAssetCount() const;
    size_t getRetiredFxChainCount() const;

    bool hasAnyClips() const;
    bool hasAnyArmedTrack() const;
    int getRequiredInputChannelsForArmedTracks() const;
    bool hasAnySoloedTrack() const;
    double getTotalDurationSeconds(double nativeBpm, double playbackRateRatio = 1.0) const;

    //==========================================================================
    // Multi-Track Lock-Free 24-Bit WAV Recording
    //==========================================================================
    bool startRecording(const juce::File& recordingsDir,
                        double startBeats,
                        double recordedBpm,
                        double sampleRate,
                        int roundTripLatencySamples = 0);

    std::vector<std::pair<int, AudioClipData>> finishRecording(bool autoAddClipsToTracks = true);
    bool isRecording() const { return recordingActive.load(std::memory_order_acquire); }
    std::vector<LiveRecordingSnapshot> getLiveRecordingSnapshots() const;

    //==========================================================================
    // Audio-Thread Metronome Click & Count-In
    //==========================================================================
    void setClickEnabled(bool enabled) { clickEnabled.store(enabled, std::memory_order_relaxed); }
    bool isClickEnabled() const { return clickEnabled.load(std::memory_order_relaxed); }

    void setClickVolume(float vol) { clickVolume.store(juce::jlimit(0.0f, 1.5f, vol), std::memory_order_relaxed); }
    float getClickVolume() const { return clickVolume.load(std::memory_order_relaxed); }

    void setTimeSignatureNumerator(int beatsPerBar)
    {
        timeSigNumerator.store(juce::jlimit(1, 16, beatsPerBar), std::memory_order_relaxed);
    }
    int getTimeSignatureNumerator() const { return timeSigNumerator.load(std::memory_order_relaxed); }

    void resetClickPhase();

    void setCountInBars(int bars) { countInBars.store(juce::jlimit(0, 4, bars), std::memory_order_relaxed); }
    int getCountInBars() const { return countInBars.load(std::memory_order_relaxed); }
    void startCountIn(int bars, double bpm);
    void cancelCountIn();
    bool isCountingIn() const { return countingIn.load(std::memory_order_acquire); }
    bool consumeCountInFinishedFlag() { return countInFinishedFlag.exchange(false, std::memory_order_acq_rel); }
    double getRemainingCountInBeats() const;

    //==========================================================================
    // Real-Time Audio Rendering (non-blocking)
    //==========================================================================
    void renderNextBlock(const RenderContext& ctx,
                         juce::AudioBuffer<float>& outputBuffer,
                         int outputStartSample,
                         float* outVocalRmsSqSum = nullptr,
                         juce::AudioBuffer<float>* auxSendABuf = nullptr,
                         juce::AudioBuffer<float>* auxSendBBuf = nullptr);

    /** Render only the audio-thread Metronome Click / Count-In into outputBuffer.
        Called by AudioEngine AFTER Master Bus taps (MPC Resample / Spectrum / Limiter)
        so the user hears the click in headphones without baking it into resampled audio. */
    void renderMetronomeOnly(const RenderContext& ctx,
                             juce::AudioBuffer<float>& outputBuffer,
                             int outputStartSample);

private:
    struct DecodedAudioAsset
    {
        std::shared_ptr<const juce::AudioBuffer<float>> buffer;
        double sampleRate = 44100.0;
        int numSamples = 0;
        int sourceChannels = 1;
    };

    struct CopyableAtomicFloat
    {
        std::atomic<float> value { -1.0f };
        CopyableAtomicFloat() = default;
        explicit CopyableAtomicFloat(float v) noexcept : value(v) {}
        CopyableAtomicFloat(const CopyableAtomicFloat& other) noexcept
            : value(other.value.load(std::memory_order_relaxed)) {}
        CopyableAtomicFloat& operator=(const CopyableAtomicFloat& other) noexcept
        {
            value.store(other.value.load(std::memory_order_relaxed), std::memory_order_relaxed);
            return *this;
        }
        float load() const noexcept { return value.load(std::memory_order_relaxed); }
        void store(float v) noexcept { value.store(v, std::memory_order_relaxed); }
    };

    struct ClipEntry
    {
        AudioClipData data;
        std::shared_ptr<const DecodedAudioAsset> asset;
        std::shared_ptr<std::atomic<float>> liveGainDb;
        mutable CopyableAtomicFloat lastLinearGain { -1.0f };
    };

    using ClipList = std::vector<ClipEntry>;
    using ClipListPtr = std::shared_ptr<const ClipList>;

    struct ButterworthHpf2
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0;
        double a1 = 0.0, a2 = 0.0;
        double z1[2] { 0.0, 0.0 };
        double z2[2] { 0.0, 0.0 };
        double cachedSampleRate = 0.0;
        AudioHpfMode cachedMode = AudioHpfMode::Off;

        void reset();
        void updateCoefficients(double sampleRate, AudioHpfMode mode);
        void processBlock(juce::AudioBuffer<float>& buffer, int numSamples, double sampleRate, AudioHpfMode mode);
    };

    struct StereoTptSvf2
    {
        double ic1eq[2] { 0.0, 0.0 };
        double ic2eq[2] { 0.0, 0.0 };
        double g = 0.0;
        double a1 = 0.0;
        double a2 = 0.0;
        double a3 = 0.0;
        double cachedSampleRate = 0.0;
        double cachedCutoffHz = 0.0;
        bool wasActive = false;

        void reset() noexcept;
        void updateCoefficients(double sampleRate, double cutoffHz) noexcept;
        void processBlock(juce::AudioBuffer<float>& buffer,
                          int numSamples,
                          double sampleRate,
                          double cutoffHz,
                          bool isHighpass) noexcept;
    };

    struct TrackNode
    {
        int trackId = 0;
        juce::SpinLock nameLock;
        juce::String name;

        std::atomic<float> volume { 0.8f };
        std::atomic<float> pan { 0.0f };
        std::atomic<bool> muted { false };
        std::atomic<bool> soloed { false };
        std::atomic<bool> armed { false };
        std::atomic<float> inputTrimDb { 0.0f };
        std::atomic<float> gainTrimDb { 0.0f };
        std::atomic<bool> phaseInvert { false };
        std::atomic<int> hpfMode { static_cast<int>(AudioHpfMode::Off) };
        std::atomic<float> hpfCutoffHz { 0.0f };
        std::atomic<float> lpfCutoffHz { 20000.0f };
        std::atomic<int> inputChannelIndex { 0 };
        std::atomic<bool> isStereoInput { false };
        std::atomic<int> monitorMode { static_cast<int>(AudioMonitorMode::Auto) };
        std::atomic<bool> vocalTrackHint { false };
        std::atomic<float> sendA { 0.0f };
        std::atomic<float> sendB { 0.0f };

        std::atomic<float> inputPeak { 0.0f };
        std::atomic<float> inputRms { 0.0f };
        std::atomic<float> outputPeak { 0.0f };
        std::atomic<float> outputRms { 0.0f };
        std::atomic<float> inputPeakL { 0.0f };
        std::atomic<float> inputPeakR { 0.0f };
        std::atomic<float> inputRmsL { 0.0f };
        std::atomic<float> inputRmsR { 0.0f };
        std::atomic<float> outputPeakL { 0.0f };
        std::atomic<float> outputPeakR { 0.0f };
        std::atomic<float> outputRmsL { 0.0f };
        std::atomic<float> outputRmsR { 0.0f };

        juce::SpinLock clipsLock;
        ClipListPtr clipsSnapshot { std::make_shared<ClipList>() };

        juce::SpinLock fxChainLock;
        TrackFxChainPtr fxChainSnapshot;
        std::atomic<bool> dspResetRequested { false };

        // Audio-thread-only filter, gain smoother & FX tail state
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> smoothedGainTrim;
        double smoothedGainTrimSampleRate = 0.0;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedMixGate;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedGainL;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedGainR;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedSendA;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedSendB;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedPhaseSign;
        double trackSmoothersSampleRate = 0.0;
        bool trackSmoothersInitialized = false;
        bool hadClipSignalPrevBlock = false;
        ButterworthHpf2 hpf;
        StereoTptSvf2 continuousHpf;
        StereoTptSvf2 continuousLpf;
        bool fxStateDirty = false;

        void setNameLocked(const juce::String& newName);
        juce::String getNameCopy();
        ClipListPtr getClipsSnapshot();
        void setClipsSnapshot(ClipListPtr next);
        TrackFxChainPtr getFxChainSnapshot();
        TrackFxChainPtr swapFxChainSnapshot(TrackFxChainPtr next);
    };

    using TrackPtr = std::shared_ptr<TrackNode>;
    using TrackList = std::vector<TrackPtr>;
    using TrackListPtr = std::shared_ptr<const TrackList>;

    struct ActiveRecordingSession
    {
        static constexpr int kMaxLivePeaks = 16384; // >5 minutes at 50 peaks/sec, zero audio-thread allocs

        int trackId = -1;
        juce::String trackName;
        juce::File outputFile;
        double startBeats = 0.0;
        double recordedBpm = 120.0;
        double sampleRate = 44100.0;
        int numChannels = 1;
        int roundTripLatencySamples = 0;
        uint32_t colour = 0xffe63946u;

        std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> writer;
        std::atomic<int64_t> samplesWritten { 0 };

        // Live waveform peak ring (written on audio thread, read on UI thread)
        std::array<float, kMaxLivePeaks> peakRing {};
        std::atomic<int> peakCount { 0 };
        float currentPeakAccum = 0.0f;
        int currentPeakSamples = 0;
        int samplesPerPeak = 960;

        void pushSamplesForPeaks(const float* ch0, const float* ch1, int numSamples);
    };

    using RecordingSessionPtr = std::shared_ptr<ActiveRecordingSession>;
    using RecordingSessionList = std::vector<RecordingSessionPtr>;
    using RecordingSessionListPtr = std::shared_ptr<const RecordingSessionList>;

    // Internal helpers
    TrackPtr findTrack(int trackId) const;
    TrackListPtr getTracksSnapshot() const;
    RecordingSessionListPtr getRecordingsSnapshot() const;
    void retireAsset(std::shared_ptr<const DecodedAudioAsset> asset);
    void retireFxChain(TrackFxChainPtr chain);
    void retireTrackAssets(const TrackPtr& track);
    std::shared_ptr<const DecodedAudioAsset> decodeAudioFile(const juce::File& file,
                                                             juce::AudioFormatManager* externalFormatManager);
    static bool renderClipToBuffer(const ClipEntry& entry,
                                   double blockStartBeat,
                                   double effectiveBpm,
                                   double deviceSampleRate,
                                   juce::AudioBuffer<float>& destBuffer,
                                   int numSamples);
    void renderMetronomeClick(const RenderContext& ctx,
                              juce::AudioBuffer<float>& outputBuffer,
                              int outputStartSample);
    void triggerClickVoice(bool accent, int sampleOffset);

    // Format manager (used when caller does not supply one)
    juce::AudioFormatManager localFormatManager;
    mutable juce::CriticalSection decodeLock;

    // Tracks snapshot (copy-on-write under tiny SpinLock for lock-free audio thread reads)
    mutable juce::SpinLock tracksLock;
    TrackListPtr tracksSnapshot { std::make_shared<TrackList>() };
    std::atomic<int> nextAutoTrackId { 1 };

    // Deferred asset-release queue: keeps removed DecodedAudioAsset buffers alive until
    // the audio thread finishes any in-flight block, so large AudioBuffers are always
    // freed on the message/UI thread via collectRetiredAssets().
    mutable juce::SpinLock retiredAssetsLock;
    std::vector<std::shared_ptr<const DecodedAudioAsset>> retiredAssets;
    mutable juce::SpinLock retiredFxChainsLock;
    std::vector<TrackFxChainPtr> retiredFxChains;

    // Audio params (atomic so UI-thread setTrackFXChain never races with prepareToPlay during offline bounce)
    std::atomic<double> preparedSampleRate { 44100.0 };
    std::atomic<int> preparedBlockSize { 512 };
    // Pre-allocated scratch buffers (audio-thread / offline-bounce only)
    juce::AudioBuffer<float> trackMixScratch;
    juce::AudioBuffer<float> inputScratch;
    juce::MidiBuffer emptyFxMidi;

    // Multi-track recording state
    // recordingSnapshotLock: O(1) pointer copy/swap only (never held across heap allocs or I/O)
    // recordingWriterLock: only guards writer->write() vs finishRecording() writer teardown (never touched by UI polling)
    juce::TimeSliceThread recordingThread { "ApolloAudioTrackRecorder" };
    mutable juce::SpinLock recordingSnapshotLock;
    mutable juce::SpinLock recordingWriterLock;
    RecordingSessionListPtr activeRecordingsSnapshot;
    std::atomic<bool> recordingActive { false };
    std::atomic<int> takeCounter { 1 };

    // Metronome click & count-in state
    std::atomic<bool> clickEnabled { false };
    std::atomic<float> clickVolume { 0.6f };
    std::atomic<int> timeSigNumerator { 4 };
    std::atomic<int> countInBars { 0 };
    std::atomic<bool> countingIn { false };
    std::atomic<bool> countInFinishedFlag { false };
    std::atomic<double> countInBpm { 120.0 };
    std::atomic<double> countInTotalBeats { 0.0 };
    std::atomic<double> countInElapsedBeats { 0.0 };
    std::atomic<bool> clickPhaseResetRequested { true };

    // Audio-thread-only metronome oscillator state
    int64_t lastTriggeredTransportBeat = -1;
    int64_t lastTriggeredCountInBeat = -1;
    bool clickVoiceActive = false;
    bool clickVoiceAccent = false;
    double clickVoicePhase = 0.0;
    double clickVoiceEnv = 0.0;
    int clickVoiceDelaySamples = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioTrackEngine)
};

} // namespace mmg
