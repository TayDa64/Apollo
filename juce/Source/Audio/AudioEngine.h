/*
  ==============================================================================
    AudioEngine.h
    
    Central audio engine for the AI Music Generator.
    Manages AudioDeviceManager, mixing, and playback.
    
    Task 0.3: JUCE Audio Architecture Prototype
    Task 0.4: MIDI Playback Integration
  ==============================================================================
*/

#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "MidiPlayer.h"
#include "AudioTrackEngine.h"
#include "IndependentAudioInput.h"
#include "MixerGraph.h"
#include "Processors/TonalBalanceEQProcessor.h"
#include "Processors/ReverbProcessor.h"
#include "Processors/DelayProcessor.h"
#include "ExpansionInstrumentLoader.h"
#include "ApolloAnalogSynth.h"
#include "HybridInstrument.h"
#include "HostedPluginInstrument.h"
#include "PluginHostManager.h"
#include "InstrumentCatalog.h"
#include "MpcPadSampler.h"
#include "MpcNoteRepeatEngine.h"
#include "AkaiMpcController.h"
#include "SamplerInstrument.h"
#include "SF2Instrument.h"
#include "SFZInstrument.h"
#include <thread>

namespace mmg // Multimodal Music Generator
{

//==============================================================================
/** Lock-free stereo L/R RMS and peak meter snapshot (linear 0.0..1.0+). */
struct StereoMeterLevels
{
    float rmsL = 0.0f;
    float rmsR = 0.0f;
    float peakL = 0.0f;
    float peakR = 0.0f;
};

//==============================================================================
/**
    AudioEngine manages all audio I/O for the application.
    
    Responsibilities:
    - Initialize and manage AudioDeviceManager
    - Route audio from various sources (synthesizer, file playback)
    - Handle transport controls (play, pause, stop)
    - Provide audio device settings UI integration
    
    Thread Safety:
    - Audio callbacks run on audio thread
    - UI updates must be posted to message thread
    - Use atomics/locks for shared state
*/
class AudioEngine : public juce::AudioSource,
                    public juce::AudioIODeviceCallback,
                    public juce::ChangeListener,
                    public juce::MidiInputCallback,
                    public MidiPlayerListener,  // Receive MIDI events from MidiPlayer
                    private juce::Timer
{
public:
    //==========================================================================
    /** Transport state enumeration */
    enum class TransportState
    {
        Stopped,
        Starting,
        Playing,
        Pausing,
        Paused,
        Stopping
    };
    
    //==========================================================================
    /** Listener interface for engine state changes */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        
        /** Called when transport state changes (on message thread) */
        virtual void transportStateChanged(TransportState newState) {}
        
        /** Called when audio device changes (on message thread) */
        virtual void audioDeviceChanged() {}
        
        /** Called with current playback position in seconds (on message thread) */
        virtual void playbackPositionChanged(double positionSeconds) {}

        /** Called when transport playback wraps at a loop boundary (on message thread) */
        virtual void transportLoopWrapped() {}

        /** Called when a hardware MIDI input note-on/off arrives (on message thread) */
        virtual void hardwareMidiNoteReceived(int noteNumber, float velocity, bool isNoteOn)
        {
            juce::ignoreUnused(noteNumber, velocity, isNoteOn);
        }

        /** Called when an Akai MPC hardware pad (0..15) is pressed or released (on message thread). */
        virtual void mpcHardwarePadTriggered(int padIndex, int resolvedMidiNote, float velocity, bool isNoteOn)
        {
            juce::ignoreUnused(padIndex, resolvedMidiNote, velocity, isNoteOn);
        }

        /** Called when an Akai MPC hardware control button or jog wheel is used (on message thread). */
        virtual void mpcHardwareActionReceived(MpcHardwareAction action, int value, bool isPressed)
        {
            juce::ignoreUnused(action, value, isPressed);
        }

        /** Called when Akai MPC hardware LED output connection changes (on message thread). */
        virtual void mpcHardwareConnectionChanged(bool connected, const juce::String& deviceName)
        {
            juce::ignoreUnused(connected, deviceName);
        }

        /** Called when a pad's live mute state is toggled from MPC hardware Pad Mute mode (on message thread). */
        virtual void mpcPadMuteToggled(int padIndex, bool isMuted)
        {
            juce::ignoreUnused(padIndex, isMuted);
        }

        /** Called when a physical MPC hardware pad is tapped during Lazy Chop mode (on message thread). */
        virtual void mpcLazyChopPadTapped(int padIndex)
        {
            juce::ignoreUnused(padIndex);
        }

        /** Called when linear Audio Track recording starts or stops (on message thread). */
        virtual void audioRecordingStateChanged(bool isRecording)
        {
            juce::ignoreUnused(isRecording);
        }
    };
    
    //==========================================================================
    AudioEngine();
    ~AudioEngine() override;
    
    //==========================================================================
    // Initialization
    //==========================================================================
    
    /** Initialize the audio device with safe (0, 2) output-only defaults unless
        saved preferences explicitly request duplex input channels.
        @returns Error message if failed, empty string on success */
    juce::String initialise(const juce::XmlElement* savedAudioState = nullptr);
    
    /** Shutdown audio and release resources */
    void shutdown();
    
    /** Check if engine is initialized and ready */
    bool isInitialised() const { return initialised; }
    
    //==========================================================================
    // Device Management & On-Demand Full-Duplex Windows WASAPI I/O
    //==========================================================================
    
    /** Get the AudioDeviceManager for settings UI */
    juce::AudioDeviceManager& getDeviceManager() { return *deviceManager; }
    
    /** Get current sample rate */
    double getSampleRate() const { return currentSampleRate; }
    
    /** Get current buffer size */
    int getBufferSize() const { return currentBufferSize; }

    /** On-demand full-duplex activation (0..16 inputs). Automatically falls back
        to safe (0, 2) output-only if no input device is available or duplex fails.
        Caches recently-failed stalled Windows WASAPI capture probes for 10 s unless
        forceRetry=true so repeated arm clicks never spawn unbounded probe threads.
        @returns Empty string on success, or human-readable error message on fallback. */
    juce::String ensureAudioInputOpen(int minInputChannels = 1, bool forceRetry = false);

    /** Clear cached failed Windows WASAPI capture device probes (e.g. for explicit user retry). */
    void clearFailedAudioInputProbeCache();

    static constexpr juce::int64 kAudioInputProbeCooldownMs = 10000;

    /** Available hardware input channel names on the active/default audio device. */
    juce::StringArray getAvailableInputChannelNames() const;

    /** Enumerate active Windows WASAPI capture endpoints for Independent Cross-Device Input. */
    std::vector<CaptureDeviceInfo> getAvailableIndependentInputDevices() const;

    /** Select an independent cross-device / cross-sample-rate audio input endpoint by ID or name.
        Pass empty string to return to "Same as Output (Low-Latency Duplex)" mode.
        Keeps AudioDeviceManager safely on stereo output without disturbing WinMM MIDI ports.
        @returns Empty string on success, or human-readable error message on failure. */
    juce::String setIndependentInputDevice(const juce::String& deviceIdOrName);

    /** Currently selected independent input ID or name (empty = Same-Device Duplex mode). */
    juce::String getSelectedIndependentInputId() const;

    /** True when independent cross-device WASAPI/ASIO (or synthetic test) input is actively supplying audio. */
    bool isUsingIndependentInput() const;

    /** True when independent input is streaming via a native Windows ASIO driver. */
    bool isUsingAsioIndependentInput() const;

    /** Active input device friendly name, native sample rate, and channel count (duplex or independent). */
    juce::String getActiveInputDeviceName() const;
    double getActiveInputSampleRate() const;
    int getActiveInputChannelCount() const;

    /** Live hardware input peak, RMS, and hottest active channel (0-based, or -1 if silent). */
    float getLiveInputPeakLevel() const;
    float getLiveInputRmsLevel() const;
    int getLiveInputPeakChannel() const;

    /** Direct access to IndependentAudioInput (for diagnostics and headless unit tests). */
    IndependentAudioInput& getIndependentAudioInput() { return independentAudioInput; }
    const IndependentAudioInput& getIndependentAudioInput() const { return independentAudioInput; }

    /** Heuristic check for Bluetooth audio endpoints (A2DP / HFP / headsets). */
    static bool isLikelyBluetoothDeviceName(const juce::String& deviceName);

    /** Driver input / output latency in samples and combined round-trip latency in ms. */
    int getInputLatencySamples() const;
    int getOutputLatencySamples() const;
    double getRoundTripLatencyMs() const;

    /** Last error encountered during ensureAudioInputOpen() (empty if healthy). */
    juce::String getLastAudioInputError() const;

    /** Override reported hardware latency in headless unit tests (pass < 0 to clear). */
    void setSimulatedLatencyForTesting(int inputSamples, int outputSamples);

    /** Override live MIDI recording output latency compensation in tests (pass < 0 to clear). */
    void setLiveRecordLatencyOverrideForTest(double seconds) noexcept;

    /** Effective output latency compensation in seconds for live MIDI recording. */
    double getLiveRecordLatencyCompensationSeconds() const noexcept;

    /** Latency-compensated transport position in beats for live Rec/Ovr note stamping. */
    double getLiveRecordBeatPosition() const noexcept;
    
    //==========================================================================
    // Transport Controls
    //==========================================================================
    
    /** Start playback */
    void play();
    
    /** Pause playback (can resume) */
    void pause();
    
    /** Stop playback (resets position) */
    void stop();
    
    /** Get current transport state */
    TransportState getTransportState() const { return transportState.load(); }
    
    /** Check if currently playing */
    bool isPlaying() const 
    { 
        auto state = transportState.load();
        return state == TransportState::Playing || state == TransportState::Starting;
    }
    
    //==========================================================================
    // Test Tone (for verification)
    //==========================================================================
    
    /** Enable/disable test tone output (440 Hz sine wave)
        Used to verify audio output is working correctly */
    void setTestToneEnabled(bool shouldBeEnabled);
    
    /** Check if test tone is enabled */
    bool isTestToneEnabled() const { return testToneEnabled.load(); }
    
    //==========================================================================
    // MIDI Playback
    //==========================================================================
    
    /** Load a MIDI file for playback
        @returns true if loaded successfully */
    bool loadMidiFile(const juce::File& midiFile);

    /** Load MIDI data directly from memory.
        Pass resetTracks=true when loading a fresh song/project so all 16 MIDI tracks
        start from a clean slate; leave false for in-place take audition/comping. */
    void loadMidiData(const juce::MidiFile& midi, bool resetTracks = false);

    /** Reset all 16 MIDI tracks to a clean state (silences & resets all synths/samplers,
        unloads stale hosted plugins, clears analog/single-sample/MPC flags and instrument IDs,
        resets Vol/Pan/Mute/Solo, DefaultSynth params, expressive controllers, and master bus limiter). */
    void resetAllTracksToCleanState();

    /** Update MIDI playback sequence in place (e.g. after Piano Roll note edits)
        without clearing a loaded Master WAV or resetting playhead position. */
    void updateMidiDataPreservingTransport(const juce::MidiFile& midi);
    
    /** Load an audio file for playback (WAV, AIFF, etc.)
        @returns true if loaded successfully */
    bool loadAudioFile(const juce::File& audioFile);
    
    /** Clear currently loaded MIDI */
    void clearMidiFile();
    
    /** Check if MIDI is loaded */
    bool hasMidiLoaded() const;

    /** Check if an audio file is loaded */
    bool hasAudioFileLoaded() const { return audioFileLoaded.load(); }

    /** True if Master WAV, MIDI, linear Audio Clips, or armed/active audio recording is present. */
    bool hasPlayableContent() const;

    /** Access the decoupled linear Audio Track engine (multi-clip playback, recording, click). */
    AudioTrackEngine& getAudioTrackEngine() { return audioTrackEngine; }
    const AudioTrackEngine& getAudioTrackEngine() const { return audioTrackEngine; }

    /** Start/stop linear Audio Track recording (independent of MIDI recordingArmed;
        NEVER force-switches Master WAV into Live MIDI Mix). */
    bool startAudioRecording(const juce::File& recordingsDir = {});
    std::vector<std::pair<int, AudioClipData>> stopAudioRecording(bool autoAddClips = true);
    bool isAudioRecording() const { return audioRecordingActive.load(); }

    /** Get the currently loaded song/reference audio file (empty if none loaded). */
    juce::File getLoadedAudioFile() const
    {
        const juce::ScopedLock sl(midiInputLock);
        return loadedAudioFile;
    }

    /** Toggle between Mastered WAV playback (false) and Live per-track MIDI mix (true). */
    void setPreferLiveTracksMix(bool preferLive);
    bool isPreferLiveTracksMix() const { return preferLiveTracksMix.load(); }
    bool isUsingAudioFilePlayback() const
    {
        return audioFileLoaded.load() && (!preferLiveTracksMix.load() || !midiPlayer.hasMidiLoaded());
    }
    
    /** Get debug status string for UI display */
    juce::String getPlaybackDebugStatus() const;
    
    /** Get current playback position in seconds */
    double getPlaybackPosition() const;
    
    /** Set playback position in seconds (pass silenceVoices=false for step-record playhead advance). */
    void setPlaybackPosition(double positionSeconds, bool silenceVoices = true);
    
    /** Get total duration of loaded MIDI in seconds */
    double getTotalDuration() const;

    /** Set the native BPM of the currently loaded song and reset playback tempo ratio to 1.0x. */
    void setNativeBpm(double bpm);
    double getNativeBpm() const { return nativeAudioBpm.load(); }

    /** Adjust live playback tempo (both MIDI and mastered WAV) relative to native BPM. */
    void setPlaybackBpm(double targetBpm);
    double getPlaybackRateRatio() const { return playbackRateRatio.load(); }
    
    /** Get the MidiPlayer for direct access (advanced usage) */
    MidiPlayer& getMidiPlayer() { return midiPlayer; }
    
    /** Get the MixerGraph for UI access */
    Audio::MixerGraph& getMixerGraph() { return mixerGraph; }

    /** Get the live playback bus 6-band Parametric + Dynamic EQ (Tonal Balance suite). */
    Audio::TonalBalanceEQProcessor& getTonalBalanceEQ() { return tonalBalanceEQ; }
    const Audio::TonalBalanceEQProcessor& getTonalBalanceEQ() const { return tonalBalanceEQ; }

    /** Direct RMS of any active vocal/lead track in live MIDI mix (0.0 when unavailable). */
    float getDirectVocalTrackRms() const { return directVocalTrackRms.load(std::memory_order_relaxed); }

    /** Maximum linear gain (+12.0 dB = 10^(12/20)). */
    static constexpr float kMaxLinearGain = 3.9810717f;

    /** Master output gain (0.0 to 3.9810717 [+12 dB], default 1.0) and mute (applies to WAV and MIDI playback). */
    void setMasterGain(float gain) { masterGain.store(juce::jlimit(0.0f, kMaxLinearGain, gain)); }
    float getMasterGain() const { return masterGain.load(); }
    void setMasterVolume(float linearGain) { setMasterGain(linearGain); }
    float getMasterVolume() const { return getMasterGain(); }
    void setMasterMuted(bool muted) { masterMuted.store(muted); }
    bool isMasterMuted() const { return masterMuted.load(); }

    /** Real-time & offline Aux Return Bus controls (busIndex: 0 = Return A Reverb, 1 = Return B Delay). */
    void setAuxReturnLevel(int busIndex, float linearGain);
    float getAuxReturnLevel(int busIndex) const noexcept;
    void setAuxReturnMuted(int busIndex, bool muted);
    bool isAuxReturnMuted(int busIndex) const noexcept;
    void setAuxReverbSize(float size);
    float getAuxReverbSize() const noexcept { return auxReverbSize.load(std::memory_order_relaxed); }
    void setAuxReverbDamping(float damping);
    float getAuxReverbDamping() const noexcept { return auxReverbDamping.load(std::memory_order_relaxed); }
    void setAuxDelayTimeMs(float ms);
    float getAuxDelayTimeMs() const noexcept { return auxDelayTimeMs.load(std::memory_order_relaxed); }
    void setAuxDelayFeedback(float fb);
    float getAuxDelayFeedback() const noexcept { return auxDelayFeedback.load(std::memory_order_relaxed); }

    /** Per-MIDI-track Aux Send convenience accessors (busIndex: 0 = Send A Reverb, 1 = Send B Delay). */
    void setTrackAuxSend(int trackIndex, int busIndex, float level);
    float getTrackAuxSend(int trackIndex, int busIndex) const;
    
    //==========================================================================
    // Offline Rendering
    //==========================================================================
    
    /** Render a true offline full mixdown (Master WAV or Live MIDI Tracks + MPC Pad Sampler
        + all Linear Audio Tracks with per-track live FX inserts + Tonal Balance 6-band EQ
        + Master Gain & Limiter + 1.0 s reverb/release tail) to a stereo WAV file without
        printing live microphone input or metronome click. Restores live engine state afterward.
        @param outputFile The destination WAV file
        @param sampleRate Sample rate for rendering (default 44100)
        @param bitDepth Bit depth (16, 24, or 32; default 24)
        @returns true if rendering succeeded */
    bool renderToWavFile(const juce::File& outputFile, double sampleRate = 44100.0, int bitDepth = 24);

    /** Diagnostic metadata returned by renderConditioningBedWav(). */
    struct ConditioningBedResult
    {
        bool ok = false;
        int64_t numFramesWritten = 0;
        float peakLinear = 0.0f;
        float rmsLinear = 0.0f;
        int matchedMidiTrackCount = 0;
        int matchedAudioTrackCount = 0;
        juce::StringArray mutedTrackNames;
        bool usedLiveTracksOverride = false;
        bool usedMasterWavFallback = false;
        bool allTracksMatchedGuard = false;
        bool fellBackToFullMix = false;
    };

    /** Single-source-of-truth deterministic matcher mapping a track (MIDI or Audio)
        to a Slice 15/22.2 neural stem role ("lead", "synth_lead", "solo", "vocal_texture",
        "choir", "strings", "pad", "brass", "guitar", "woodwinds") for rhythm-bed exclusion
        and UI bed preview. */
    static bool doesTrackMatchStemRole(const juce::String& trackName,
                                       const juce::String& instrumentId,
                                       const juce::String& stemRole);

    /** Slice 17C: Single-source-of-truth strict rhythm-section classifier.
        Returns true ONLY for Drums, Percussion, Kit, 808, Bass, and Sub tracks
        (plus GM drum channel 9). Strictly returns false for Rhodes, Electric Piano,
        Keys, Piano, Organ, Clav, Pad, Brass, Strings, Guitar, Lead, Synth, Choir,
        Vocal, and non-rhythm Audio Stems so harmonic/melodic tracks never bleed
        into a strict Drums+Bass conditioning bed. */
    static bool isTrackPureRhythmSection(const juce::String& trackName,
                                         const juce::String& instrumentId,
                                         int midiChannel = -1) noexcept;

    /** Render a sample-exact windowed conditioning rhythm-bed WAV for neural stem generation
        over [startBar, startBar + durationBars), optionally muting tracks matching
        excludeStemRole (or muting every non-Drums/Bass track when strictDrumsBassOnly == true)
        without mutating live playback, mix, or transport state. */
    bool renderConditioningBedWav(const juce::File& outputFile,
                                  int startBar,
                                  int durationBars,
                                  const juce::String& excludeStemRole = {},
                                  ConditioningBedResult* outResult = nullptr,
                                  double sampleRate = 44100.0,
                                  int bitDepth = 16,
                                  double bpmOverride = 0.0,
                                  bool strictDrumsBassOnly = false);
    
    //==========================================================================
    // Live Synthesis (Preview)
    //==========================================================================
    
    /** Trigger a note for preview (fire and forget, auto-release) */
    void playNote(int trackIndex, int noteNumber, float velocity, float durationSeconds = 0.2f);

    /** Trigger a sustained live piano-key note (mouseDown on Piano Roll keys).
        Holds cleanly until stopLiveKeyNote() without auto-release cutoff;
        honors per-track MPC Sample Pad Hold vs 1-Shot modes and sounds across
        stopped, Live Mix, soloed, and Master WAV playback modes. */
    void startLiveKeyNote(int audioTrackIndex, int noteNumber, float velocity);

    /** Release a sustained live piano-key note started via startLiveKeyNote().
        On MPC Sample Pad tracks, releases NoteOn (Hold) voices while allowing
        OneShot (1-Shot) voices to ring naturally to slice end. */
    void stopLiveKeyNote(int audioTrackIndex, int noteNumber);

    //==========================================================================
    // Live Track Synth Audition (Slice 16.2)
    //==========================================================================

    /** Trigger a live synth audition note (or musical triad {n, n+3, n+7} when
        chordMode == true) directly on track audioTrackIndex's active instrument
        even while transport is stopped or Master WAV playback is active.
        Cleanly releases any prior audition notes on that track first. */
    void triggerTrackSynthAudition(int audioTrackIndex,
                                   int midiNote = 60,
                                   float velocity = 0.85f,
                                   bool chordMode = false);

    /** Send note-off for all active audition notes on audioTrackIndex
        (pass audioTrackIndex < 0 to stop audition on all tracks). */
    void stopTrackSynthAudition(int audioTrackIndex);

    /** Lock-free check whether audioTrackIndex currently has active audition notes. */
    bool isTrackSynthAuditionActive(int audioTrackIndex) const noexcept;

    //==========================================================================
    // Akai MPC 16-Pad Sampler & Hardware MIDI Input Routing
    //==========================================================================

    static constexpr int kMaxFastTrackSlots = 16;

    MpcPadSampler& getMpcPadSamplerForTrack(int audioTrackIndex);
    const MpcPadSampler& getMpcPadSamplerForTrack(int audioTrackIndex) const;

    MpcPadSampler& getChopPreviewSampler() noexcept { return chopPreviewSampler; }
    const MpcPadSampler& getChopPreviewSampler() const noexcept { return chopPreviewSampler; }

    /** Legacy active-track proxy returning the sampler for the active MPC MIDI/playback track. */
    MpcPadSampler& getMpcPadSampler() { return getMpcPadSamplerForTrack(resolveLegacyActiveMpcTrackIndex()); }
    const MpcPadSampler& getMpcPadSampler() const { return getMpcPadSamplerForTrack(resolveLegacyActiveMpcTrackIndex()); }

    MpcNoteRepeatEngine& getMpcNoteRepeatEngine() { return mpcNoteRepeatEngine; }
    const MpcNoteRepeatEngine& getMpcNoteRepeatEngine() const { return mpcNoteRepeatEngine; }

    juce::AudioFormatManager& getAudioFormatManager() { return formatManager; }

    bool loadMpcPadSampleForTrack(int audioTrackIndex,
                                  int padIndex,
                                  const juce::File& audioFile,
                                  const juce::String& customName = {},
                                  int customRootNote = -1);
    bool loadMpcPadSharedSampleForTrack(int audioTrackIndex,
                                        int padIndex,
                                        std::shared_ptr<const MpcPadSampleData> sharedSample,
                                        int64_t sliceStartSample = 0,
                                        int64_t sliceEndSample = 0,
                                        const juce::String& customName = {},
                                        int customRootNote = -1);
    bool loadMpcPadInstrumentForTrack(int audioTrackIndex,
                                      int padIndex,
                                      const InstrumentDefinition& def,
                                      const juce::String& customName = {},
                                      int customRootNote = -1);
    bool loadMpcPadInstrumentForTrack(int audioTrackIndex,
                                      int padIndex,
                                      const juce::String& instrumentId);
    MpcXpmLoadResult loadMpcPadXpmKitForTrack(int audioTrackIndex, const juce::File& xpmFile);
    void resetAllMpcPadSamplersToDefaults();

    bool loadMpcPadSample(int padIndex,
                          const juce::File& audioFile,
                          const juce::String& customName = {},
                          int customRootNote = -1);
    bool loadMpcPadSharedSample(int padIndex,
                                std::shared_ptr<const MpcPadSampleData> sharedSample,
                                int64_t sliceStartSample = 0,
                                int64_t sliceEndSample = 0,
                                const juce::String& customName = {},
                                int customRootNote = -1);
    bool loadMpcPadInstrument(int padIndex, const juce::String& instrumentId);
    MpcXpmLoadResult loadMpcPadXpmKit(const juce::File& xpmFile);

    /** Trigger a pad (0..15). Plays its custom sample if loaded, otherwise triggers fallbackAudioTrackIndex.
        When Note Repeat is active, registers the held pad with MpcNoteRepeatEngine. */
    void triggerMpcPad(int padIndex,
                       float velocity = 0.9f,
                       int fallbackAudioTrackIndex = -1,
                       bool autoReleaseTrackNote = false);

    /** Release a pad (0..15) from UI mouseUp / ten-key numpad keyUp / Note Repeat release. */
    void releaseMpcPad(int padIndex, int fallbackAudioTrackIndex = -1);

    /** Active audio track index (0..15) for auditioning TrackNote pads & unmapped hardware MIDI input. */
    void setMpcPadMidiTrack(int audioTrackIndex) { mpcPadMidiTrack.store(audioTrackIndex); }
    int getMpcPadMidiTrack() const { return mpcPadMidiTrack.load(); }

    /** Sequencer playback track/channel (0..15, or -1 if unbound) that plays custom MPC pad samples.
        Kept separate from active UI track focus so inspecting another track never hijacks its notes. */
    void setMpcPadPlaybackTrack(int audioTrackIndex);
    int getMpcPadPlaybackTrack() const { return mpcPadPlaybackTrack.load(); }

    /** Hardware MIDI input device management. "" = All connected devices, "none" = Off. */
    juce::Array<juce::MidiDeviceInfo> getAvailableMidiInputDevices() const;
    juce::String getSelectedMidiInputId() const;
    void setSelectedMidiInputId(const juce::String& deviceId);
    void refreshMidiInputDevices();
    void setMidiLearnActive(bool active) { midiLearnActive.store(active); }
    bool isMidiLearnActive() const { return midiLearnActive.load(); }

    /** Akai MPC hardware controller LED & performance state synchronization. */
    AkaiMpcController& getAkaiMpcController() { return mpcController; }
    const AkaiMpcController& getAkaiMpcController() const { return mpcController; }
    bool isMpcHardwareConnected() const { return mpcController.isConnected(); }
    juce::String getMpcHardwareDeviceName() const { return mpcController.getConnectedDeviceName(); }

    void setMpcFullLevelEnabled(bool enabled) { mpcFullLevelEnabled.store(enabled); }
    bool isMpcFullLevelEnabled() const { return mpcFullLevelEnabled.load(); }

    void setMpcSixteenLevelState(bool enabled, int sourcePadIndex)
    {
        mpcSixteenLevelPadIndex.store(juce::jlimit(0, MpcPadSampler::numPads - 1, sourcePadIndex));
        mpcSixteenLevelEnabled.store(enabled);
    }
    bool isMpcSixteenLevelEnabled() const { return mpcSixteenLevelEnabled.load(); }
    int getMpcSixteenLevelPadIndex() const { return mpcSixteenLevelPadIndex.load(); }

    void setMpcSixteenLevelMode(MpcSixteenLevelMode mode)
    {
        mpcSixteenLevelMode.store(juce::jlimit(0, 3, static_cast<int>(mode)));
    }
    MpcSixteenLevelMode getMpcSixteenLevelMode() const
    {
        return static_cast<MpcSixteenLevelMode>(juce::jlimit(0, 3, mpcSixteenLevelMode.load()));
    }

    /** Compute resolved source pad, MIDI note, velocity, and voice override under current 16-Level / Full Level / Bank state. */
    void resolveMpcPadPerformanceParams(int physicalPadIndex,
                                        float rawVelocity,
                                        int& outSourcePadIndex,
                                        int& outResolvedMidiNote,
                                        float& outEffectiveVelocity,
                                        MpcVoiceOverride& outVoiceOverride,
                                        bool& outUseSixteenLevelVelocity,
                                        int targetAudioTrackIndex = -1) const;

    void setMpcPadBank(int bankIndex) { mpcPadBank.store(juce::jlimit(0, 3, bankIndex)); }
    int getMpcPadBank() const { return mpcPadBank.load(); }
    bool isMpcShiftHeld() const { return mpcShiftHeld.load(); }

    /** Live Pad Mute mode (Akai MPC Studio Mk2 PAD MUTE button): pad taps toggle per-pad mute. */
    void setMpcPadMuteMode(bool enabled) { mpcPadMuteMode.store(enabled); }
    bool isMpcPadMuteMode() const { return mpcPadMuteMode.load(); }

    /** Set a pad's mute state for the currently active MPC track (or a specific track index)
        and immediately choke any ringing sampler or track-synth voice on that pad. */
    void setMpcPadMuted(int padIndex, bool muted);
    void setMpcPadMutedForTrack(int trackIndex, int padIndex, bool muted);
    bool isMpcPadMutedForTrack(int trackIndex, int padIndex) const;
    bool isMpcMidiNoteMutedForTrack(int trackIndex, int midiNote) const;
    void setMpcTrackPadMuteMask(int trackIndex, uint16_t mask);
    uint16_t getMpcTrackPadMuteMask(int trackIndex) const;
    void clearAllMpcTrackPadMutes();

    /** Lazy Chop mode (Sample Chop Editor): pad taps drop slice markers live at audition playhead. */
    void setMpcLazyChopMode(bool enabled) { mpcLazyChopMode.store(enabled); }
    bool isMpcLazyChopMode() const { return mpcLazyChopMode.load(); }

    void syncMpcHardwareLeds(int selectedPadIndex,
                             bool stepRecordEnabled,
                             int midiLearnPadIndex,
                             bool forceFullRefresh = false,
                             bool overdubEnabled = false,
                             int lazyChopAssignedCount = 0);
    void flashMpcHardwarePad(int padIndex, float velocity, bool active);
    void stopAllLiveNotes();

    /** Enable/disable recording-armed mode so transport & step-recording can extend past 4 beats freely. */
    void setRecordingArmed(bool armed);
    bool isRecordingArmed() const { return recordingArmed.load(); }

    /** Set looping state */
    void setLooping(bool shouldLoop);
    bool isLooping() const { return looping.load(); }
    
    /** Set loop region (in seconds). Pass -1, -1 to clear loop region */
    void setLoopRegion(double startSeconds, double endSeconds);
    
    /** Get loop region start (returns -1 if not set) */
    double getLoopRegionStart() const { return loopRegionStart.load(); }
    
    /** Get loop region end (returns -1 if not set) */
    double getLoopRegionEnd() const { return loopRegionEnd.load(); }
    
    /** Check if we have a custom loop region set */
    bool hasLoopRegion() const { return loopRegionStart.load() >= 0 && loopRegionEnd.load() > loopRegionStart.load(); }

    //==========================================================================
    // Default Synth ("Default (Sine)") Controls
    //==========================================================================

    enum class DefaultSynthWaveform
    {
        Sine = 0,
        Triangle = 1,
        Saw = 2,
        Square = 3
    };

    enum class DefaultSynthParam
    {
        AttackSeconds,
        DecaySeconds,
        SustainLevel,
        ReleaseSeconds,
        CutoffHz,
        CutoffVelocityDeltaHz,
        LfoRateHz,
        LfoDepth
    };

    //==========================================================================
    // Track Architecture
    //==========================================================================
    
    class Track
    {
    public:
        Track(int id, const juce::String& name, juce::AudioFormatManager& formatMgr);
        ~Track();
        
        void prepareToPlay(double sampleRate, int samplesPerBlock);
        void releaseResources();
        void allNotesOff(bool allowTailOff = false);
        void discardPendingMidiAndSilence();
        void renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                             int startSample,
                             int numSamples,
                             const MpcRepeatBlockEvent* repeatEvents = nullptr,
                             int numRepeatEvents = 0,
                             juce::AudioBuffer<float>* auxSendABuffer = nullptr,
                             juce::AudioBuffer<float>* auxSendBBuffer = nullptr,
                             bool silencedByMix = false);

        void snapSmoothersOnNextBlock() noexcept;
        bool isMixGateFullyClosed() const noexcept;
        bool isAuxSendAActive() const noexcept;
        void addSmoothedAuxSendsFromBuffer(const juce::AudioBuffer<float>& sourceBuffer,
                                           int numSamples,
                                           juce::AudioBuffer<float>* auxSendABuffer,
                                           juce::AudioBuffer<float>* auxSendBBuffer) noexcept;

        void setAttachedPadSampler(MpcPadSampler* samplerPtr) noexcept { attachedPadSampler = samplerPtr; }
        MpcPadSampler* getAttachedPadSampler() const noexcept { return attachedPadSampler; }
        
        void noteOn(int note, float velocity, int sampleOffset = 0);
        void noteOff(int note, int sampleOffset = 0);
        void chokeNote(int note, int sampleOffset = 0);
        void setPitchWheel(int pitchWheelValue, int sampleOffset = 0) noexcept;
        void handleControlChange(int controllerNumber, int controllerValue, int sampleOffset = 0) noexcept;
        void setAftertouch(float pressure01, int sampleOffset = 0) noexcept;
        void handleProgramChange(int programNumber, int bankNumber = 0);

        // Expressive MIDI state inspection (lock-free atomic getters)
        int getLastPitchWheel() const noexcept { return lastPitchWheel.load(std::memory_order_relaxed); }
        int getLastModWheel() const noexcept { return lastModWheel.load(std::memory_order_relaxed); }
        int getLastExpression() const noexcept { return lastExpression.load(std::memory_order_relaxed); }
        bool isSustainActive() const noexcept { return lastSustainActive.load(std::memory_order_relaxed); }
        bool isPortamentoEnabled() const noexcept { return lastPortamentoEnabled.load(std::memory_order_relaxed); }
        int getLastPortamentoTime() const noexcept { return lastPortamentoTime.load(std::memory_order_relaxed); }
        int getLastBrightness() const noexcept { return lastBrightness.load(std::memory_order_relaxed); }
        float getPitchRangeSemitones() const noexcept { return lastPitchRangeSemitones.load(std::memory_order_relaxed); }
        float getLastAftertouch() const noexcept { return lastAftertouch.load(std::memory_order_relaxed); }
        
        // Load a sample file (WAV, AIFF, etc.) - legacy simple sample loading
        void loadSample(const juce::File& file, juce::AudioFormatManager& formatManager);

        // Transactional single-sample load (returns false without touching prior instrument on decode failure)
        bool loadSampleFile(const juce::File& file,
                            juce::AudioFormatManager& formatManager,
                            const juce::String& explicitInstrumentId = {});

        // Load an instrument directly from an InstrumentDefinition (transactional)
        bool loadInstrument(const InstrumentDefinition& definition,
                            juce::AudioFormatManager& formatManager,
                            const juce::String& explicitInstrumentId = {});
        
        // Load an instrument from expansion by ID
        bool loadInstrumentById(const juce::String& instrumentId, 
                                const ExpansionInstrumentLoader& loader,
                                juce::AudioFormatManager& formatManager);
        
        // Load SF2/SoundFont file
        bool loadSF2(const juce::File& sf2File, int preset = 0, const juce::String& explicitInstrumentId = {});

        // Attach a lightweight voice-independent clone of a shared SoundFont
        bool loadSharedSF2(const SF2Instrument& masterSf2, int bank, int program);
        
        // Load SFZ instrument file
        bool loadSFZ(const juce::File& sfzFile, const juce::String& explicitInstrumentId = {});

        // Load a built-in Apollo Studio/Analog DSP synth preset ("analog:*" or "studio:*")
        bool loadApolloAnalogPreset(const juce::String& presetId,
                                    bool preserveCachedMacros = false,
                                    bool preserveCachedDeepParams = false);

        // Load or live-update an Apollo Grand Hybrid multi-layer instrument (.apollo_inst)
        bool loadHybridInstrument(const HybridInstrumentPatch& patch,
                                  const SF2Instrument* sharedMasterSf2 = nullptr);
        bool updateHybridInstrument(const HybridInstrumentPatch& patch,
                                    const SF2Instrument* sharedMasterSf2 = nullptr);
        std::optional<HybridInstrumentPatch> getHybridInstrumentPatch() const;

        // Per-track 8-macro Studio Synth controls (lock-free atomic live updates + preset reset)
        bool setSynthMacro(int macroIndex, float value01);
        bool setSynthMacro(const juce::String& name, float value01);
        float getSynthMacro(int macroIndex) const;
        float getSynthMacro(const juce::String& name) const;
        SynthMacroParams getSynthMacros() const;
        void setSynthMacros(const SynthMacroParams& params);
        void resetSynthMacrosToPreset();

        // Per-track Deep Synth & Drum Category controls (Slice 16C; lock-free when synth active)
        void setSynthDeepParam(SynthDeepParamId paramId, float value);
        float getSynthDeepParam(SynthDeepParamId paramId) const;
        void clearSynthDeepParams();
        void setDrumCategoryOverride(DrumSynthCategory cat, const DrumCategoryOverride& ov);
        DrumCategoryOverride getDrumCategoryOverride(DrumSynthCategory cat) const;
        juce::String exportSynthDeepParamsJson() const;
        void applySynthDeepParamsJson(const juce::String& jsonStr);

        // Lock-free per-track oscilloscope ring tap (returns true when ApolloAnalog synth is active)
        bool copySynthScopeSamples(float* dest, int numSamples) const noexcept;

        // Load a hosted third-party instrument plugin (VST3 / custom IHostedInstrument)
        bool loadHostedInstrument(std::unique_ptr<IHostedInstrument> plugin,
                                  const juce::String& pluginId,
                                  const juce::String& base64State = {});
        IHostedInstrument* getHostedInstrument() const noexcept { return hostedPlugin.get(); }
        juce::String saveHostedPluginStateBase64() const;
        bool loadHostedPluginStateBase64(const juce::String& base64State);
        void unloadHostedInstrument();
        void setHostedPluginNonRealtime(bool isNonRealtime);

        // Reset track back to clean default synth voices
        void resetToDefaultSynth();

        // Full clean-slate reset for song/project switches (instruments, mix, default synth, expressive CCs)
        void resetToCleanState();

        // Active instrument type enumeration
        enum class InstrumentType { None, SimpleSynth, ExpansionSampler, SF2, SFZ, MpcSampleTrack, ApolloAnalog, HostedPlugin, HybridInstrument };

        // Mark track as an MPC Sample Track (audio is rendered exclusively by MpcPadSampler; default sine never plays)
        void setMpcSampleTrack(bool enabled);
        bool isMpcSampleTrack() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::MpcSampleTrack; }
        
        // Get currently loaded instrument info
        juce::String getInstrumentId() const { const juce::ScopedLock sl(trackLock); return currentInstrumentId; }
        juce::String getInstrumentName() const { const juce::ScopedLock sl(trackLock); return currentInstrumentName; }
        InstrumentType getLoadedInstrumentType() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType; }
        bool hasInstrument() const { const juce::ScopedLock sl(trackLock); return sampler != nullptr && sampler->isLoaded(); }
        bool isUsingExpansionSampler() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::ExpansionSampler && sampler != nullptr && sampler->isLoaded(); }
        bool isUsingSF2() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::SF2 && sf2Instrument && sf2Instrument->isLoaded(); }
        bool isUsingSFZ() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::SFZ && sfzInstrument && sfzInstrument->isLoaded(); }
        bool isUsingApolloAnalog() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::ApolloAnalog && analogSynth != nullptr; }
        bool isUsingHybridInstrument() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::HybridInstrument && hybridInstrument != nullptr; }
        bool isUsingHostedPlugin() const noexcept { return activeInstrumentType == InstrumentType::HostedPlugin && hostedPlugin != nullptr; }
        bool isUsingDefaultSynth() const { const juce::ScopedLock sl(trackLock); return activeInstrumentType == InstrumentType::SimpleSynth && !usingSingleSample; }
        bool isUsingSingleSample() const noexcept { return usingSingleSample; }
        int getActiveSf2Preset() const { const juce::ScopedLock sl(trackLock); return (sf2Instrument && sf2Instrument->isLoaded()) ? sf2Instrument->getActivePreset() : -1; }
        void setActiveSf2Preset(int presetIndex)
        {
            const juce::ScopedLock sl(trackLock);
            if (activeInstrumentType == InstrumentType::SF2 && sf2Instrument && sf2Instrument->isLoaded() && presetIndex >= 0)
                sf2Instrument->setActivePreset(presetIndex);
        }
        
        void setVolume(float newVolume);
        float getVolume() const { return volume.load(); }

        void setPan(float newPan);
        float getPan() const { return pan.load(); }
        
        void setMute(bool shouldMute);
        bool isMuted() const { return muted.load(); }
        
        void setSolo(bool shouldSolo);
        bool isSoloed() const { return soloed.load(); }

        /** Post-fader Aux Send level (busIndex: 0 = Send A Reverb, 1 = Send B Delay; 0.0..1.0). */
        void setAuxSendLevel(int busIndex, float level) noexcept
        {
            const float clamped = juce::jlimit(0.0f, 1.0f, level);
            if (busIndex == 0)
                sendA.store(clamped, std::memory_order_relaxed);
            else if (busIndex == 1)
                sendB.store(clamped, std::memory_order_relaxed);
        }

        float getAuxSendLevel(int busIndex) const noexcept
        {
            if (busIndex == 0)
                return sendA.load(std::memory_order_relaxed);
            if (busIndex == 1)
                return sendB.load(std::memory_order_relaxed);
            return 0.0f;
        }
        
        /** Get the current RMS level (linear, 0.0-1.0+). Thread-safe (atomic). */
        float getRmsLevel() const { return rmsLevel.load(); }
        
        /** Get the current peak level (linear, 0.0-1.0+). Thread-safe (atomic). */
        float getPeakLevel() const { return peakLevel.load(); }

        /** Get stereo L/R RMS & peak levels (lock-free, non-destructive). */
        StereoMeterLevels getStereoLevels() const noexcept
        {
            StereoMeterLevels levels;
            levels.rmsL  = rmsLevelL.load(std::memory_order_relaxed);
            levels.rmsR  = rmsLevelR.load(std::memory_order_relaxed);
            levels.peakL = peakLevelL.load(std::memory_order_relaxed);
            levels.peakR = peakLevelR.load(std::memory_order_relaxed);
            return levels;
        }

        /** Zero all RMS and peak meter atomics (lock-free, e.g. on Live Mix -> Master WAV switch). */
        void resetMeters() noexcept;
        
        int getId() const { return id; }
        juce::String getName() const { return name; }
        void setName(const juce::String& newName)
        {
            name = newName;
            const auto lower = newName.toLowerCase();
            vocalTrackHint.store(lower.contains("vocal") || lower.contains("vox")
                                 || lower.contains("voice") || lower.contains("sing")
                                 || lower.contains("lead"),
                                 std::memory_order_relaxed);
            updateInferredBusGroup();
        }
        bool isVocalTrackHint() const { return vocalTrackHint.load(std::memory_order_relaxed); }

        // Per-MIDI-track live FX insert chain snapshot (off-thread prepare, lock-free audio swap)
        AudioTrackEngine::TrackFxChainPtr getFxChainSnapshot() const;
        AudioTrackEngine::TrackFxChainPtr swapFxChainSnapshot(AudioTrackEngine::TrackFxChainPtr next);

        // Lock-free bus group routing (0=drums, 1=bass, 2=melodic; -1 explicit = auto-inferred)
        void setExplicitBusGroup(int busGroupIndex) noexcept
        {
            explicitBusGroup.store(busGroupIndex, std::memory_order_relaxed);
        }
        int getEffectiveBusGroupIndex() const noexcept
        {
            const int explicitIdx = explicitBusGroup.load(std::memory_order_relaxed);
            return (explicitIdx >= 0 && explicitIdx <= 2)
                ? explicitIdx
                : inferredBusGroup.load(std::memory_order_relaxed);
        }
        void updateMetersFromBuffer(const juce::AudioBuffer<float>& buffer, int numSamples) noexcept;

        struct DefaultSynthState
        {
            std::atomic<int> waveform { (int)DefaultSynthWaveform::Sine };
            std::atomic<float> attackSeconds { 0.001f };
            std::atomic<float> decaySeconds { 0.0f };
            std::atomic<float> sustainLevel { 1.0f };
            std::atomic<float> releaseSeconds { 0.2f };
            std::atomic<float> cutoffHz { 16000.0f };
            std::atomic<float> cutoffVelocityDeltaHz { 0.0f };
            std::atomic<float> lfoRateHz { 5.0f };
            std::atomic<float> lfoDepth { 0.0f }; // 0..1 amplitude modulation
        };

        // Default synth controls (used when instrument is "default_sine" / empty)
        void setDefaultSynthWaveform(DefaultSynthWaveform waveform);
        DefaultSynthWaveform getDefaultSynthWaveform() const noexcept;
        void setDefaultSynthParam(DefaultSynthParam param, float value);
        float getDefaultSynthParam(DefaultSynthParam param) const noexcept;
        
    private:
        int id;
        juce::String name;
        juce::AudioFormatManager& formatManager;
        
        InstrumentType activeInstrumentType = InstrumentType::SimpleSynth;
        
        // Sampler instrument (for expansion instruments; heap-owned for transactional staging)
        std::unique_ptr<SamplerInstrument> sampler { std::make_unique<SamplerInstrument>() };
        juce::String currentInstrumentId;
        juce::String currentInstrumentName;
        
        // SF2/SoundFont instrument
        std::unique_ptr<SF2Instrument> sf2Instrument;
        
        // SFZ instrument
        std::unique_ptr<SFZInstrument> sfzInstrument;

        // Built-in Apollo Studio/Analog DSP synth (once allocated, kept alive until ~Track for lock-free macro access)
        std::unique_ptr<ApolloAnalogSynth> analogSynth;
        std::atomic<ApolloAnalogSynth*> fastAnalogSynth { nullptr };
        std::atomic<bool> fastApolloAnalogActive { false };

        // Grand Hybrid Multi-Layer Instrument (.apollo_inst / apollo_instrument_v1)
        std::unique_ptr<HybridInstrument> hybridInstrument;
        std::atomic<HybridInstrument*> fastHybridInstrument { nullptr };
        std::atomic<bool> fastHybridActive { false };
        std::array<std::atomic<float>, ApolloAnalogSynth::kNumMacros> cachedSynthMacros {};
        std::atomic<bool> hasCachedSynthMacros { false };
        mutable juce::SpinLock cachedDeepParamsLock;
        juce::String cachedDeepParamsJson;
        std::atomic<bool> hasCachedDeepParams { false };

        // Hosted third-party instrument plugin (VST3 / IHostedInstrument)
        std::unique_ptr<IHostedInstrument> hostedPlugin;
        juce::MidiBuffer hostedMidiScratch;

        // Non-owning pointer to this track's pre-allocated per-track MpcPadSampler slot
        MpcPadSampler* attachedPadSampler = nullptr;
        
        // Fallback simple synth (sine wave)
        juce::Synthesiser simpleSynth;
        bool useSimpleSynth = true;
        bool usingSingleSample = false;
        bool usingStandardGmSf2 = false;
        bool wasSilencedByMix = false;
        double currentSampleRate = 44100.0;
        int currentBufferSize = 512;

        DefaultSynthState defaultSynth;
        
        std::atomic<float> volume { 0.8f };
        std::atomic<float> pan { 0.0f };
        std::atomic<bool> muted { false };
        std::atomic<bool> soloed { false };
        std::atomic<bool> vocalTrackHint { false };
        std::atomic<float> sendA { 0.0f };
        std::atomic<float> sendB { 0.0f };

        // Audio-thread-only lock-free 12 ms linear smoothers (zero allocs, exact 0.0f gate arrival)
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> mixGateGain;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedGainL;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedGainR;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedSendA;
        juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedSendB;
        double smootherSampleRate { 0.0 };
        bool smoothersInitialized { false };
        std::atomic<bool> smoothersResetRequested { true };
        
        // Level metering (written on audio thread, read on UI thread)
        std::atomic<float> rmsLevel { 0.0f };
        std::atomic<float> peakLevel { 0.0f };
        std::atomic<float> rmsLevelL { 0.0f };
        std::atomic<float> rmsLevelR { 0.0f };
        std::atomic<float> peakLevelL { 0.0f };
        std::atomic<float> peakLevelR { 0.0f };

        // Lock-free audio-thread queue for expressive MIDI (pitchwheel, CC & aftertouch)
        enum class ExpressiveKind : uint8_t
        {
            PitchWheel = 0,
            ControlChange = 1,
            Aftertouch = 2
        };

        struct ExpressiveMidiEvent
        {
            ExpressiveKind kind { ExpressiveKind::PitchWheel };
            int value1 { 0 };
            int value2 { 0 };
            int sampleOffset { 0 };
        };

        static constexpr size_t kExpressiveQueueCapacity = 256;
        static constexpr uint32_t kExpressiveQueueMask = static_cast<uint32_t>(kExpressiveQueueCapacity - 1);

        void enqueueExpressiveEvent(ExpressiveKind kind, int value1, int value2, int sampleOffset) noexcept;
        bool hasPendingExpressiveEvents() const noexcept;
        int drainExpressiveEvents(ExpressiveMidiEvent* dest, int maxCount) noexcept;
        void clearExpressiveQueueAndResetState() noexcept;

        juce::SpinLock expressiveWriteLock;
        std::atomic<bool> expressiveResetRequested { false };
        std::atomic<uint32_t> expressiveResetTargetWriteIdx { 0 };
        std::array<ExpressiveMidiEvent, kExpressiveQueueCapacity> expressiveQueue {};
        std::atomic<uint32_t> expressiveWriteIdx { 0 };
        std::atomic<uint32_t> expressiveReadIdx { 0 };

        std::atomic<int> lastPitchWheel { 8192 };
        std::atomic<int> lastModWheel { 0 };
        std::atomic<int> lastExpression { 127 };
        std::atomic<bool> lastSustainActive { false };
        std::atomic<bool> lastPortamentoEnabled { false };
        std::atomic<int> lastPortamentoTime { 0 };
        std::atomic<int> lastBrightness { 64 };
        std::atomic<float> lastPitchRangeSemitones { 2.0f };
        std::atomic<float> lastAftertouch { 0.0f };
        std::atomic<int> trackRpnMsb { 127 };
        std::atomic<int> trackRpnLsb { 127 };
        std::atomic<int> trackRpnDataMsb { 2 };

        juce::AudioBuffer<float> renderTempBuffer;
        juce::MidiBuffer midiBuffer;
        mutable juce::CriticalSection trackLock;

        mutable juce::SpinLock fxChainLock;
        AudioTrackEngine::TrackFxChainPtr fxChainSnapshot;
        std::atomic<int> explicitBusGroup { -1 };
        std::atomic<int> inferredBusGroup { 2 };
        void updateInferredBusGroup();
        
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Track)
    };
    
    Track* addTrack(const juce::String& name);
    void removeTrack(int index);
    Track* getTrack(int index);
    int getNumTracks() const;
    
    /** Get the master bus RMS level (linear, 0.0-1.0+). Thread-safe (atomic). */
    float getMasterRmsLevel() const { return masterRmsLevel.load(); }
    
    /** Get the master bus peak level (linear, 0.0-1.0+). Thread-safe (atomic). */
    float getMasterPeakLevel() const { return masterPeakLevel.load(); }

    /** Get stereo L/R RMS & peak levels for the Master bus (lock-free). */
    StereoMeterLevels getMasterStereoLevels() const noexcept { return masterStereoMeters.load(); }

    /** Get stereo L/R RMS & peak levels for Aux Return A (0 = Reverb) or B (1 = Delay). */
    StereoMeterLevels getAuxReturnStereoLevels(int busIndex) const noexcept
    {
        if (busIndex == 0)
            return auxReturnMeterA.load();
        if (busIndex == 1)
            return auxReturnMeterB.load();
        return {};
    }

    /** Set/get the waveform used by a track's Default Synth ("Default (Sine)"). */
    void setTrackDefaultSynthWaveform(int trackIndex, DefaultSynthWaveform waveform);
    DefaultSynthWaveform getTrackDefaultSynthWaveform(int trackIndex) const;

    /** Set/get a numeric parameter on a track's Default Synth ("Default (Sine)"). */
    void setTrackDefaultSynthParam(int trackIndex, DefaultSynthParam param, float value);
    float getTrackDefaultSynthParam(int trackIndex, DefaultSynthParam param) const;

    /** Per-track 8-macro controls for built-in Apollo Analog & Apollo Studio synths. */
    bool setTrackSynthMacro(int trackIndex, int macroIndex, float value01);
    bool setTrackSynthMacro(int trackIndex, const juce::String& name, float value01);
    float getTrackSynthMacro(int trackIndex, int macroIndex) const;
    float getTrackSynthMacro(int trackIndex, const juce::String& name) const;
    SynthMacroParams getTrackSynthMacros(int trackIndex) const;
    void setTrackSynthMacros(int trackIndex, const SynthMacroParams& params);
    void resetTrackSynthMacrosToPreset(int trackIndex);

    /** Per-track Deep Synth & Drum Category controls (Slice 16C; lock-free when synth active). */
    void setTrackSynthDeepParam(int trackIndex, SynthDeepParamId id, float value);
    float getTrackSynthDeepParam(int trackIndex, SynthDeepParamId id) const;
    void clearTrackSynthDeepParams(int trackIndex);
    void setTrackDrumCategoryOverride(int trackIndex, DrumSynthCategory cat, const DrumCategoryOverride& ov);
    DrumCategoryOverride getTrackDrumCategoryOverride(int trackIndex, DrumSynthCategory cat) const;
    juce::String exportTrackSynthDeepParamsJson(int trackIndex) const;
    void applyTrackSynthDeepParamsJson(int trackIndex, const juce::String& jsonStr);

    /** Lock-free per-track oscilloscope ring tap for built-in Apollo Studio/Analog synths. */
    bool copyTrackSynthScopeSamples(int trackIndex, float* dest, int numSamples) const;

    /** Enable/disable MPC Sample Track mode on a track (silences fallback Default Sine synth). */
    void setTrackMpcSampleOnly(int trackIndex, bool enabled);
    bool isTrackMpcSampleOnly(int trackIndex) const;

    /** Thread-safe track mix state accessors (for UI sync and E2E regression tests). */
    float getTrackVolume(int trackIndex) const;
    float getTrackPan(int trackIndex) const;
    bool isTrackSolo(int trackIndex) const;
    bool isTrackMute(int trackIndex) const;

    //==========================================================================
    // Live Mix Per-MIDI-Track, Group Bus (drums/bass/melodic), and Master FX
    //==========================================================================

    /** Replace the live FX insert chain for a MIDI track (0..15) from a JSON array var.
        Prepares DSP processors off the audio thread and swaps atomically via SpinLock. */
    bool setMidiTrackFXChain(int trackIndex, const juce::var& chainJson);
    bool setMidiTrackFXChainFromJsonString(int trackIndex, const juce::String& jsonText);
    bool setMidiTrackFXParameterLive(int trackIndex,
                                     const juce::String& slotId,
                                     const juce::String& paramKey,
                                     float value) noexcept;
    void clearMidiTrackFXChain(int trackIndex);
    juce::String getMidiTrackFXChainJson(int trackIndex) const;

    /** Replace the live FX insert chain for a mix bus ("drums", "bass", "melodic", or "master"). */
    bool setBusFXChain(const juce::String& busName, const juce::var& chainJson);
    bool setBusFXChainFromJsonString(const juce::String& busName, const juce::String& jsonText);
    bool setBusFXParameterLive(const juce::String& busName,
                               const juce::String& slotId,
                               const juce::String& paramKey,
                               float value) noexcept;
    void clearBusFXChain(const juce::String& busName);
    void clearAllLiveFxChains();
    juce::String getBusFXChainJson(const juce::String& busName) const;

    /** Classify a MIDI track into its default group bus ("drums", "bass", or "melodic"). */
    static juce::String classifyTrackBusGroup(int trackIndex,
                                              const juce::String& trackName,
                                              const juce::String& instrumentId);

    /** Explicitly assign a MIDI track (0..15) to "drums", "bass", "melodic", or ""/"auto" to infer. */
    void setTrackBusGroup(int trackIndex, const juce::String& busGroup);
    juce::String getTrackBusGroup(int trackIndex) const;

    /** Deferred GC for retired MIDI-track & bus FX chains (call on message/UI thread). */
    int collectRetiredLiveFxChains();
    size_t getRetiredLiveFxChainCount() const;

    /** Remap Apollo's non-GM Ethiopian instrument programs (110..113) to musical GM presets
        on melodic channels (bank != 128) when using standard FluidR3_GM.sf2. */
    static int remapNonGmEthiopianProgram(int program, int bank) noexcept;
    static int remapNonGmEthiopianProgramForTest(int program, int bank) noexcept
    {
        return remapNonGmEthiopianProgram(program, bank);
    }
    
    /** Load an instrument sample into a track */
    void loadInstrument(int trackIndex, const juce::File& sampleFile, const juce::String& instrumentName);
    
    /** Load an instrument into a track with a 4-tier zero-sine fallback ladder:
        Tier 1: Requested target (transactional)
        Tier 2: Apollo built-in synth role match (non-drum tracks)
        Tier 3: Shared GM SF2 (synchronous awaited preload)
        Tier 4: Emergency built-in analog safety net (never bare SimpleSynth sine)
        Explicit "" or "default_sine" intentionally loads SimpleSynth sine; "mpc_pads" loads MpcSampleTrack. */
    bool loadTrackInstrument(int trackIndex,
                             const juce::String& instrumentId,
                             const juce::String& roleHint = {},
                             const juce::String& genreHint = {});

    /** Returns the truthful active instrument ID currently loaded on a track (empty if out of range). */
    juce::String getTrackInstrumentId(int trackIndex) const;

    /** Track active instrument type helpers (thread-safe, for UI reconciliation and G1 gates). */
    bool isTrackUsingApolloAnalog(int trackIndex) const;
    bool isTrackUsingHybridInstrument(int trackIndex) const;
    bool isTrackUsingSF2(int trackIndex) const;
    bool isTrackUsingSFZ(int trackIndex) const;
    bool isTrackUsingExpansionSampler(int trackIndex) const;
    bool isTrackUsingDefaultSynth(int trackIndex) const;

    /** Load or live-update an Apollo Grand Hybrid multi-layer instrument (.apollo_inst) onto a track. */
    bool loadTrackHybridInstrument(int trackIndex, const HybridInstrumentPatch& patch);
    bool updateTrackHybridInstrument(int trackIndex, const HybridInstrumentPatch& patch);
    std::optional<HybridInstrumentPatch> getTrackHybridInstrumentPatch(int trackIndex) const;

    /** Load a custom IHostedInstrument onto a track (used for VST3 hosting & headless E2E tests). */
    bool loadTrackHostedInstrument(int trackIndex,
                                   std::unique_ptr<IHostedInstrument> customPlugin,
                                   const juce::String& pluginId,
                                   const juce::String& base64State = {});
    IHostedInstrument* getTrackHostedInstrument(int trackIndex) const;
    juce::String saveTrackPluginStateBase64(int trackIndex) const;
    bool loadTrackPluginStateBase64(int trackIndex, const juce::String& base64State);
    void unloadTrackHostedInstrument(int trackIndex);

    /** Access the native VST3 plugin host manager. */
    mmg::PluginHostManager& getPluginHostManager() { return pluginHostManager; }
    const mmg::PluginHostManager& getPluginHostManager() const { return pluginHostManager; }

    /** Start loading the shared default GM SoundFont (FluidR3_GM.sf2) on a background thread. */
    void preloadDefaultGmSoundFontAsync();

    /** Restore a track back to the shared General MIDI SoundFont preset for its loaded MIDI channel
        (or an explicit program/bank when >= 0). Clears stale MPC/VST3/Analog/single-sample state first. */
    bool restoreTrackGmInstrument(int trackIndex, int explicitProgram = -1, int explicitBank = -1);

    /** Zero-allocation, zero-latency 1.5 ms lookahead stereo-linked soft-knee brickwall limiter
        shared identically by real-time processAudioBlock and offline renderToWavFile. */
    class LookaheadBrickwallLimiter
    {
    public:
        static constexpr double kLookaheadSeconds = 0.0015; // 1.5 ms
        static constexpr double kReleaseSeconds   = 0.085;  // 85 ms
        static constexpr float  kCeilingLinear    = 0.891f; // -1.0 dBFS
        static constexpr float  kCeilingDb        = -1.0f;
        static constexpr float  kKneeWidthDb      = 6.0f;   // Soft knee starts -3 dB below ceiling
        static constexpr float  kHardCapLinear    = 0.900f; // Gentle tanh true-peak safety cap
        static constexpr int    kMaxLookahead     = 512;    // Supports > 340 kHz with zero heap allocations

        LookaheadBrickwallLimiter();

        void prepare(double sampleRate, int maxBlockSize = 2048);
        void reset() noexcept;
        int getLookaheadSamples() const noexcept { return lookaheadLen; }

        static float computeSoftKneeTargetGain(float samplePeak) noexcept;
        static float applyTruePeakSafetyGuard(float sample) noexcept;

        void processBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept;

    private:
        double sampleRateHz { 44100.0 };
        int lookaheadLen { 66 };
        double invLookaheadLen { 1.0 / 66.0 };
        float releaseCoeff { 0.999733f };

        std::array<float, kMaxLookahead> avgBuf {};
        int avgPos { 0 };
        double avgSum { 66.0 };
        float envGain { 1.0f };

        // Pre-allocated backward lookahead scan buffer (zero allocations on audio thread)
        std::vector<float> futureMinGainBuf;
        std::array<float, kMaxLookahead> dqVal {};
        std::array<int, kMaxLookahead> dqIndex {};
    };

    /** Subtle stereo room polish parameters applied exclusively to the Live Mix MIDI bus. */
    static juce::Reverb::Parameters getLiveMixRoomReverbParams() noexcept;

    /** Genre-aware Aux Return A (Hall/Room Reverb) bus parameters for Live Mix seeding (Slice 21A). */
    struct AuxReverbBusParams
    {
        float roomSize = 0.62f;
        float damping = 0.45f;
    };

    /** Slice 21.1: Calibrated Aux Return A Reverb wet level compensating JUCE Freeverb's
        internal 3.0x (+9.54 dB) wetGain1 multiplier for unity-calibrated multi-track headroom. */
    static constexpr float kAuxReverbUnityWetLevel = 0.34f;

    /** Slice 21.1: Lock-free soft-knee ceiling for Aux Return A/B buffers (unity below 0.75f,
        smooth C1 tanh knee asymptotically saturating strictly below 0.95f to eliminate clip latch). */
    static void applyAuxBusSoftCeiling(juce::AudioBuffer<float>& buf, int numSamples = -1) noexcept;

    /** Slice 21A: Policy deciding whether FluidR3_GM.sf2 should be preserved over an
        auto-routed procedural synth preset ("studio:*" / "analog:*") for a MIDI track.
        Returns true for acoustic, orchestral, and sampled GM instruments (and acoustic/
        orchestral/jazz/rock Ch 9 drums) while returning false for genuine synth roles
        (G-Funk whine lead, Moog sub bass, Trap 808, Synth Brass GM 62-63, non-orchestral
        analog pads GM 88-95). */
    static bool shouldPreserveGmSoundFontOverAutoSynth(int midiProgram,
                                                       int midiChannel,
                                                       const juce::String& trackName,
                                                       const juce::String& genre,
                                                       const juce::String& candidatePresetId) noexcept;

    /** Slice 21.1 / v1.0.1: Policy deciding whether FluidR3_GM.sf2 should be preserved over an
        unpinned expansion/sample kit ("xpm"/"sfz"/"sf2") during automatic catalog role routing.
        Returns true for orchestral pitched percussion (prog 47, 8..15, or timpani/kettledrum names)
        in ANY genre, for orchestral/acoustic genres and acoustic GM programs, for explicit
        acoustic/GM drum kits, and for generic drum tracks in beat genres (trap, hip_hop, boom_bap,
        lofi and separator/case variants) for Live Mix vs Master WAV parity, while returning false
        for explicit electronic/808/MPC/expansion drum kits, non-beat electronic genres, and
        explicit synth/808 melodic roles. */
    static bool shouldPreserveGmSoundFontOverAutoExpansion(int midiProgram,
                                                           int midiChannel,
                                                           const juce::String& trackName,
                                                           const juce::String& genre,
                                                           const juce::String& sourceType,
                                                           const juce::String& itemFamily,
                                                           const juce::String& itemCanonicalRole) noexcept;

    /** Slice 21A: Genre-aware default Aux Return A reverb bus size and damping. */
    static AuxReverbBusParams computeDefaultAuxReverbBusParams(const juce::String& genre) noexcept;

    /** Slice 21A: Genre- and role-aware default Aux Send A (REV) seed level [0.0..1.0]. */
    static float computeDefaultAuxReverbSeed(const juce::String& genre,
                                             const juce::String& trackName,
                                             int midiProgram,
                                             int midiChannel) noexcept;

    /** Check whether the shared default GM SoundFont (FluidR3_GM.sf2) is loaded. */
    bool hasDefaultGmSoundFontLoaded() const;

    /** Check whether the shared default GM SoundFont is already loaded or currently preloading in the background. */
    bool isDefaultGmSoundFontAvailableOrLoading() const;
    
    //==========================================================================
    // Expansion Instruments
    //==========================================================================
    
    /** Scan expansions directory and load instrument catalog */
    int scanExpansions(const juce::File& expansionsDir);
    
    /** Get the expansion instrument loader */
    const ExpansionInstrumentLoader& getExpansionLoader() const { return expansionLoader; }

    /** Get the unified instant instrument catalog (catalog.v1). */
    mmg::InstrumentCatalog& getInstrumentCatalog() { return instrumentCatalog; }
    const mmg::InstrumentCatalog& getInstrumentCatalog() const { return instrumentCatalog; }
    
    /** Get instrument by ID from loaded expansions */
    const InstrumentDefinition* getInstrumentDefinition(const juce::String& instrumentId) const;
    
    /** Get all instruments organized by category */
    std::map<juce::String, std::vector<const InstrumentDefinition*>> getInstrumentsByCategory() const;
    
    /** Get available categories */
    juce::StringArray getInstrumentCategories() const;

    //==========================================================================
    // Audio Visualization Support
    //==========================================================================
    
    /** Listener interface for visualization - receives audio samples */
    class VisualizationListener
    {
    public:
        virtual ~VisualizationListener() = default;
        
        /** Called with audio samples for visualization (on audio thread!) */
        virtual void audioSamplesReady(const float* leftSamples, 
                                       const float* rightSamples, 
                                       int numSamples) = 0;

        /** Optional extended tap delivering BOTH the clean click-free Master Bus
            AND the live hardware audio input buffer on the same audio-thread block.
            Default implementation delegates directly to audioSamplesReady(). */
        virtual void audioSamplesAndInputReady(const float* masterLeft,
                                               const float* masterRight,
                                               const juce::AudioBuffer<float>* hardwareInput,
                                               int inputStartSample,
                                               int numSamples)
        {
            juce::ignoreUnused(hardwareInput, inputStartSample);
            audioSamplesReady(masterLeft, masterRight, numSamples);
        }
    };
    
    /** Add a visualization listener (lock-free, call from message thread) */
    void addVisualizationListener(VisualizationListener* listener);
    
    /** Remove a visualization listener (lock-free, call from message thread) */
    void removeVisualizationListener(VisualizationListener* listener);
    
    //==========================================================================
    // Listener Management
    //==========================================================================
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);
    
    //==========================================================================
    // AudioSource & AudioIODeviceCallback Implementation
    //==========================================================================
    
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill) override;

    /** Unified full-duplex render entry point (used by AudioIODeviceCallback, getNextAudioBlock,
        and headless unit tests supplying synthetic live input buffers). */
    void processAudioBlock(const juce::AudioBuffer<float>* inputBuffer,
                           int inputStartSample,
                           const juce::AudioSourceChannelInfo& bufferToFill);

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                          int numInputChannels,
                                          float* const* outputChannelData,
                                          int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;

private:
    //==========================================================================
    // ChangeListener Implementation (for device changes)
    //==========================================================================
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    
    //==========================================================================
    // MidiInputCallback Implementation (hardware MIDI controllers / pad decks)
    //==========================================================================
    void handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) override;

    //==========================================================================
    // MidiPlayerListener Implementation (for routing MIDI to Tracks)
    //==========================================================================
    void midiNoteOn(int channel, int note, float velocity) override;
    void midiNoteOff(int channel, int note) override;
    void midiNoteOnAtOffset(int channel, int note, float velocity, int sampleOffset) override;
    void midiNoteOffAtOffset(int channel, int note, int sampleOffset) override;
    void midiPitchWheel(int channel, int pitchWheelValue, int sampleOffset = 0) override;
    void midiControlChange(int channel, int controllerNumber, int controllerValue, int sampleOffset = 0) override;
    void midiAftertouch(int channel, float pressure01, int sampleOffset = 0) override;
    void midiProgramChange(int channel, int program, int bank) override;
    
    //==========================================================================
    // Internal Methods
    //==========================================================================
    
    void timerCallback() override;
    void setTransportState(TransportState newState);
    void notifyListeners(std::function<void(Listener*)> callback);
    void clearLoadedAudioFile();
    bool ensureDefaultGmSoundFontLoaded();
    void waitForDefaultGmPreloadIfNeeded();
    void applyDefaultGmPresetsForLoadedMidi(bool waitForLoad = false, bool onlyDefaultSynthTracks = false);
    static juce::File findDefaultGmSoundFontFile();
    
    //==========================================================================
    // Members
    //==========================================================================
    
    // Device management (heap-owned so Windows teardown can bound WinMM midiInClose stalls)
    std::unique_ptr<juce::AudioDeviceManager> deviceManager { std::make_unique<juce::AudioDeviceManager>() };
    juce::AudioFormatManager formatManager; // Added for file loading

    // Linear Audio Tracks engine (unlimited tracks, independent of 16 MIDI tracks)
    AudioTrackEngine audioTrackEngine;
    IndependentAudioInput independentAudioInput;
    std::atomic<bool> audioRecordingActive { false };
    std::atomic<double> freeRunningPositionSeconds { 0.0 };
    std::atomic<bool> usingFreeRunningClock { false };
    std::atomic<int> cachedInputLatencySamples { 0 };
    std::atomic<int> cachedOutputLatencySamples { 0 };
    std::atomic<int> simulatedInputLatencySamples { -1 };
    std::atomic<int> simulatedOutputLatencySamples { -1 };
    std::atomic<double> liveOutputLatencySeconds { 0.0 };
    std::atomic<double> liveRecordLatencyOverrideSeconds { -1.0 };
    std::atomic<bool> pendingLoopWrapNotify { false };
    std::atomic<float> duplexInputPeak { 0.0f };
    std::atomic<float> duplexInputRms { 0.0f };
    std::atomic<int> duplexInputPeakChannel { -1 };
    juce::AudioBuffer<float> callbackInputScratch;
    juce::AudioBuffer<float> callbackOutputScratch;
    mutable juce::CriticalSection audioInputStatusLock;
    juce::String selectedIndependentInputId;
    juce::String suspendedIndepAsioId;
    juce::String lastAudioInputError;
    std::atomic<bool> inSetIndependentInput { false };
    std::map<juce::String, std::pair<juce::int64, juce::String>> failedWasapiProbeCache;
    juce::String tryFallbackIndependentInput(const juce::String& deviceIdOrName);
    
    // State
    std::atomic<bool> initialised { false };
    std::atomic<TransportState> transportState { TransportState::Stopped };
    std::atomic<bool> recordingArmed { false };
    std::atomic<bool> looping { false };
    std::atomic<double> loopRegionStart { -1.0 };
    std::atomic<double> loopRegionEnd { -1.0 };
    
    // Audio parameters
    double currentSampleRate { 0.0 };
    int currentBufferSize { 0 };
    
    // Test tone
    std::atomic<bool> testToneEnabled { false };
    double testTonePhase { 0.0 };
    static constexpr double testToneFrequency { 440.0 }; // A4
    static constexpr double testToneAmplitude { 0.25 };  // -12 dB
    
    // MIDI playback
    MidiPlayer midiPlayer;

    // Audio file playback (preferred over MIDI when loaded)
    std::unique_ptr<juce::AudioFormatReaderSource> audioReaderSource;
    juce::AudioTransportSource audioTransportSource;
    juce::ResamplingAudioSource audioResamplingSource { &audioTransportSource, false, 2 };
    std::atomic<bool> audioFileLoaded { false };
    juce::File loadedAudioFile;
    std::atomic<bool> preferLiveTracksMix { false };
    std::atomic<bool> endOfStreamStopQueued { false };
    std::atomic<bool> eosAsyncStopPosted { false };
    enum class EosFadeState : int
    {
        Inactive = 0,
        FadingOut = 1,
        MutedWaitingForStop = 2
    };
    std::atomic<int> eosFadeState { static_cast<int>(EosFadeState::Inactive) };
    int eosFadeSamplesRemaining { 0 };
    int eosFadeTotalSamples { 0 };
    std::atomic<bool> declickTailPending { false };
    std::atomic<bool> declickCancelPending { false };
    int declickSamplesRemaining { 0 };
    int declickTotalSamples { 0 };
    float declickStartL { 0.0f };
    float declickStartR { 0.0f };
    std::atomic<float> lastRenderedOutL { 0.0f };
    std::atomic<float> lastRenderedOutR { 0.0f };
    std::atomic<double> nativeAudioBpm { 120.0 };
    std::atomic<double> playbackRateRatio { 1.0 };

    // Audio-thread-only mode-switch / seek / loop-wrap / mid-wave raised-cosine crossfade
    bool lastBlockRenderedAudioFile { false };
    bool lastBlockWasPlaying { false };
    double continuousAudioTrackSec { 0.0 };
    bool audioTrackClockValid { false };
    int crossfadeInRemaining { 0 };
    int crossfadeInTotal { 0 };
    int crossfadeOutRemaining { 0 };
    int crossfadeOutTotal { 0 };
    float crossfadeStartL { 0.0f };
    float crossfadeStartR { 0.0f };
    std::atomic<bool> seekOrLoopDeclickPending { false };
    std::atomic<bool> transportStoppedSinceLastBlock { true };

    // Lock-free 12 ms Master WAV solo-gate, Master gain/mute, Aux Returns & Room Polish smoothers
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> masterWavSoloGateGain;
    double masterWavSoloGateSampleRate { 0.0 };
    bool masterWavSoloGateInitialized { false };
    std::atomic<bool> masterWavSoloGateResetRequested { true };

    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedMasterGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedAuxReturnAGain;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedAuxReturnBGain;
    double masterSmoothersSampleRate { 0.0 };
    bool masterSmoothersInitialized { false };
    std::atomic<bool> masterSmoothersResetRequested { true };

    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Linear> smoothedRoomPolishMix;
    double roomPolishSampleRate { 0.0 };
    bool roomPolishSmootherInitialized { false };
    std::atomic<bool> roomPolishResetRequested { true };
    juce::AudioBuffer<float> roomPolishDryScratch;

    // Master output controls, lookahead limiter, and subtle Live Mix MIDI room polish
    std::atomic<float> masterGain { 1.0f };
    std::atomic<bool> masterMuted { false };
    LookaheadBrickwallLimiter masterLimiter;
    juce::Reverb liveMixRoomReverb;
    bool liveMixRoomReverbDirty { false };
    std::atomic<bool> masterBusDspResetPending { false };

    // Live Mix Per-MIDI-Track, Group Bus (drums/bass/melodic), and Master FX state
    static constexpr int kLiveFxBusDrums   = 0;
    static constexpr int kLiveFxBusBass    = 1;
    static constexpr int kLiveFxBusMelodic = 2;
    static constexpr int kLiveFxBusMaster  = 3;
    static constexpr int kNumLiveFxBuses   = 4;

    mutable std::array<juce::SpinLock, kNumLiveFxBuses> busFxLocks;
    std::array<AudioTrackEngine::TrackFxChainPtr, kNumLiveFxBuses> busFxChains;
    mutable juce::SpinLock retiredLiveFxChainsLock;
    std::vector<AudioTrackEngine::TrackFxChainPtr> retiredLiveFxChains;
    std::atomic<double> preparedFxSampleRate { 44100.0 };
    std::atomic<int> preparedFxBlockSize { 512 };

    // Pre-allocated zero-allocation stereo scratch buffers for live FX routing & MIDI playback
    juce::AudioBuffer<float> midiPlayerScratch;
    juce::AudioBuffer<float> midiTrackFxScratch;
    juce::AudioBuffer<float> drumsBusScratch;
    juce::AudioBuffer<float> bassBusScratch;
    juce::AudioBuffer<float> melodicBusScratch;
    juce::MidiBuffer liveFxScratchMidi;

    // Pre-allocated zero-allocation Aux Send A (Reverb) & Send B (Delay) buses
    juce::AudioBuffer<float> auxSendABuffer;
    juce::AudioBuffer<float> auxSendBBuffer;
    Audio::ReverbProcessor auxReverbProcessor;
    Audio::DelayProcessor auxDelayProcessor;
    juce::MidiBuffer auxScratchMidi;
    std::atomic<float> auxReturnALevel { 1.0f };
    std::atomic<float> auxReturnBLevel { 1.0f };
    std::atomic<bool> auxReturnAMuted { false };
    std::atomic<bool> auxReturnBMuted { false };
    std::atomic<float> auxReverbSize { 0.62f };
    std::atomic<float> auxReverbDamping { 0.45f };
    std::atomic<float> auxDelayTimeMs { 250.0f };
    std::atomic<float> auxDelayFeedback { 0.38f };
    bool auxReturnADirty { false };
    bool auxReturnBDirty { false };
    int auxReturnASilentTailSamples { 0 };
    int auxReturnBSilentTailSamples { 0 };

    static int parseLiveFxBusIndex(const juce::String& busName) noexcept;
    static int parseTrackBusGroupIndex(const juce::String& busGroup) noexcept;
    static juce::String trackBusGroupIndexToString(int busIndex);
    Track* getFastTrackPointer(int trackIndex) const;
    AudioTrackEngine::TrackFxChainPtr getBusFxChainSnapshot(int busIndex) const;
    AudioTrackEngine::TrackFxChainPtr swapBusFxChainSnapshot(int busIndex, AudioTrackEngine::TrackFxChainPtr next);
    void retireLiveFxChain(AudioTrackEngine::TrackFxChainPtr chain);
    void resetAllLiveFxDspStates();

    // Offline full-mixdown synchronization (prevents live audio callback races during bounce)
    std::atomic<bool> offlineRendering { false };
    std::atomic<int> activeAudioCallbacks { 0 };
    juce::CriticalSection offlineRenderLock;

    // Shared default GM SoundFont (loaded once on background thread; tracks attach lightweight tsf_copy clones)
    std::unique_ptr<SF2Instrument> defaultGmSf2;
    mutable juce::CriticalSection defaultGmSf2Lock;
    juce::CriticalSection defaultGmThreadLock;
    std::atomic<bool> defaultGmSf2SearchAttempted { false };
    std::atomic<bool> defaultGmSf2Loading { false };
    std::atomic<bool> defaultGmSf2Ready { false };
    std::atomic<bool> pendingGmPresetApplication { false };
    std::atomic<bool> shuttingDown { false };
    std::shared_ptr<std::atomic<bool>> aliveToken { std::make_shared<std::atomic<bool>>(true) };
    std::thread defaultGmPreloadThread;
    
    // Mixer & Live Tonal Balance Parametric/Dynamic EQ
    Audio::MixerGraph mixerGraph;
    Audio::TonalBalanceEQProcessor tonalBalanceEQ;
    std::atomic<float> directVocalTrackRms { 0.0f };
    
    // Expansion instruments, unified instant catalog (catalog.v1), and native VST3 host
    ExpansionInstrumentLoader expansionLoader;
    mmg::InstrumentCatalog instrumentCatalog;
    mmg::PluginHostManager pluginHostManager;

    // Per-Track Independent 16-Pad Samplers (0..15) + Dedicated Chop Editor Preview Sampler
    std::array<MpcPadSampler, kMaxFastTrackSlots> perTrackPadSamplers;
    MpcPadSampler chopPreviewSampler;
    MpcNoteRepeatEngine mpcNoteRepeatEngine;
    AkaiMpcController mpcController;
    std::atomic<int> mpcPadMidiTrack { 0 };
    std::atomic<int> mpcPadPlaybackTrack { -1 };
    std::atomic<bool> midiLearnActive { false };
    std::atomic<bool> mpcFullLevelEnabled { true };
    std::atomic<bool> mpcSixteenLevelEnabled { false };
    std::atomic<int> mpcSixteenLevelMode { static_cast<int>(MpcSixteenLevelMode::Velocity) };
    std::atomic<int> mpcSixteenLevelPadIndex { 0 };
    std::atomic<int> mpcPadBank { 0 }; // 0=A, 1=B, 2=C, 3=D
    std::atomic<bool> mpcShiftHeld { false };
    std::atomic<bool> mpcNoteRepeatHeld { false };
    std::atomic<bool> mpcPadMuteMode { false };
    std::atomic<bool> mpcLazyChopMode { false };
    // Per-track 16-pad mute bitmasks (track 0..15, bit p = pad p muted on that track)
    std::array<std::atomic<uint16_t>, 16> perTrackPadMuteMasks {};
    std::atomic<bool> mpcTouchStripTouched { false };
    std::atomic<bool> mpcTouchStripSeenTouchEvent { false };
    std::array<int, MpcPadSampler::numPads> activeMpcPadTrackNotes {};
    std::array<int, MpcPadSampler::numPads> activeMpcPadTrackIndices {};
    std::array<int, MpcPadSampler::numPads> activeMpcPadSourceIndices {};
    std::array<int, MpcPadSampler::numPads> activeMpcPadSamplerTracks {};
    std::array<int, MpcPadSampler::numPads> lastMpcPadTrackNotes {};
    std::array<int, MpcPadSampler::numPads> lastMpcPadTrackIndices {};
    std::array<int, MpcPadSampler::numPads> lastMpcPadSourceIndices {};
    std::array<uint32_t, MpcPadSampler::numPads> activeMpcPadAutoReleaseTokens {};
    mutable juce::CriticalSection midiInputLock;
    juce::String selectedMidiInputId; // "" = all devices, "none" = off, otherwise device identifier

    int resolveLegacyActiveMpcTrackIndex() const noexcept;
    void allMpcPadSamplersNotesOff();
    void chokeMpcTrackPadsLocked(int triggeredSourcePad,
                                 int triggeredPhysicalPad,
                                 int sampleOffset = 0,
                                 bool chokeSamplerVoices = true,
                                 int targetTrackIndex = -1);
    void ensureBlankMidiSeededForRecording();
    
    // Tracks
    std::array<std::atomic<Track*>, kMaxFastTrackSlots> fastTrackSlots {};
    std::vector<std::unique_ptr<Track>> tracks;
    juce::CriticalSection tracksLock;
    mutable juce::SpinLock retiredTracksLock;
    std::vector<std::unique_ptr<Track>> retiredTracks;
    mutable std::atomic<int> activeFastTrackReaders { 0 };
    void collectRetiredTracks();
    void allTracksNotesOff(bool allowTailOff = false);

    // Lock-free-compatible per-track synth audition state (Slice 16.2)
    static constexpr int kMaxAuditionNotesPerTrack = 4;
    struct TrackSynthAuditionSlot
    {
        std::atomic<bool> active { false };
        std::atomic<int> tailSamplesRemaining { 0 };
        std::array<int, kMaxAuditionNotesPerTrack> activeNotes { -1, -1, -1, -1 };
        int numActiveNotes { 0 };
    };
    mutable juce::SpinLock synthAuditionLock;
    std::array<TrackSynthAuditionSlot, kMaxFastTrackSlots> trackSynthAuditionSlots {};
    std::atomic<uint32_t> activeSynthAuditionMask { 0 };
    std::atomic<bool> anySynthAuditionTailActive { false };
    void clearAllTrackSynthAuditionState() noexcept;

    // Master & Aux Return bus metering (written on audio thread, read on UI thread)
    struct AtomicStereoMeters
    {
        std::atomic<float> rmsL { 0.0f };
        std::atomic<float> rmsR { 0.0f };
        std::atomic<float> peakL { 0.0f };
        std::atomic<float> peakR { 0.0f };

        void store(float rL, float rR, float pL, float pR) noexcept
        {
            rmsL.store(rL, std::memory_order_relaxed);
            rmsR.store(rR, std::memory_order_relaxed);
            peakL.store(pL, std::memory_order_relaxed);
            peakR.store(pR, std::memory_order_relaxed);
        }

        void reset() noexcept { store(0.0f, 0.0f, 0.0f, 0.0f); }

        StereoMeterLevels load() const noexcept
        {
            StereoMeterLevels m;
            m.rmsL  = rmsL.load(std::memory_order_relaxed);
            m.rmsR  = rmsR.load(std::memory_order_relaxed);
            m.peakL = peakL.load(std::memory_order_relaxed);
            m.peakR = peakR.load(std::memory_order_relaxed);
            return m;
        }
    };

    std::atomic<float> masterRmsLevel { 0.0f };
    std::atomic<float> masterPeakLevel { 0.0f };
    AtomicStereoMeters masterStereoMeters;
    AtomicStereoMeters auxReturnMeterA;
    AtomicStereoMeters auxReturnMeterB;
    
    // Visualization listeners (lock-free array for audio thread safety)
    static constexpr int maxVisualizationListeners = 8;
    std::array<std::atomic<VisualizationListener*>, maxVisualizationListeners> visualizationListeners;
    std::atomic<int> activeVisualizationCallbacks { 0 };
    
    // Listeners
    juce::ListenerList<Listener> listeners;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioEngine)
};

} // namespace mmg
