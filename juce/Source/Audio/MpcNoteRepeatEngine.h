/*
  ==============================================================================

    MpcNoteRepeatEngine.h

    Sample-accurate, audio-thread Akai MPC Note Repeat, Swing, Gate, Latch,
    Timing Correct (Quantize), Aftertouch pressure modulation, Touch Strip
    division scrubbing, and lock-free recorded-event FIFO.

    Round 2 Part 2, Slice 2A:
    - Runs in AudioEngine::getNextAudioBlock() BEFORE the tracks loop
    - Correct transport-vs-free-run beat clock:
        * Playing: transportPosSec * (nativeAudioBpm / 60.0) (never double-multiplying playbackRateRatio)
        * Stopped: free-running clock at nativeAudioBpm * playbackRateRatio
    - Divisions 1/4..1/64 + triplets, classic MPC Swing (50%..75%), Gate (10%..100%),
      Latch (Shift + Note Repeat), Quantize (kBtnQuantize) sharing Swing%
    - Dynamic Polyphonic & Channel Aftertouch velocity modulation (heldPadPressure[16])
    - Live Touch Strip division scrubbing (Ch1 Note 78 + Ch1 CC 33)
    - Simultaneous 16-Level (Velocity / Tune / Decay / Filter) + Note Repeat
    - Lock-free AbstractFifo recorded-event queue for PianoRollComponent::insertRecordedNotesBatch()

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "MpcPadSampler.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

namespace mmg
{

//==============================================================================
enum class MpcNoteRepeatDivision
{
    Quarter = 0,            // 1/4   (1.0 beat)
    QuarterTriplet = 1,     // 1/4T  (2/3 beat)
    Eighth = 2,             // 1/8   (0.5 beat)
    EighthTriplet = 3,      // 1/8T  (1/3 beat)
    Sixteenth = 4,          // 1/16  (0.25 beat) - classic MPC default
    SixteenthTriplet = 5,   // 1/16T (1/6 beat)
    ThirtySecond = 6,       // 1/32  (0.125 beat)
    ThirtySecondTriplet = 7,// 1/32T (1/12 beat)
    SixtyFourth = 8,        // 1/64  (0.0625 beat)
    SixtyFourthTriplet = 9, // 1/64T (1/24 beat)
    Count = 10
};

//==============================================================================
struct MpcRecordedNoteEvent
{
    int midiNote = 36;
    int velocity = 100;         // 1..127
    double startBeats = 0.0;    // Exact beat position (preserves swing & 1/32..1/64T grid)
    double lengthBeats = 0.25;  // Exact gate duration in beats
    int padIndex = -1;          // 0..15
    bool startsNewUndoTransaction = false;
    bool fromStoppedClock = false; // true when step-recorded while transport was stopped
};

//==============================================================================
struct MpcRepeatBlockEvent
{
    int sampleOffset = 0;       // Sub-block sample index [0 .. numSamples - 1]
    int physicalPadIndex = 0;   // 0..15
    int sourcePadIndex = 0;     // 0..15 (may differ from physicalPadIndex under 16 Level)
    int midiNote = 36;          // Resolved MIDI note (with bank / 16-Level Tune)
    float velocity = 0.9f;      // 0.05..1.0 (Full Level / 16-Level Vel / Aftertouch)
    bool isNoteOn = true;       // true = trigger, false = gate-off release
    bool isCustomSample = false;// true -> MpcPadSampler, false -> AudioEngine::Track
    int targetTrackIndex = 0;   // 0..15 audio track index for TrackNote pads
    double beatPosition = 0.0;
    double gateDurationBeats = 0.25;
    MpcVoiceOverride voiceOverride;
};

//==============================================================================
class MpcNoteRepeatEngine
{
public:
    static constexpr int numPads = MpcPadSampler::numPads;
    static constexpr int kRecordedFifoCapacity = 512;
    static constexpr int kMaxEventsPerBlock = 128;

    struct BlockClockContext
    {
        double sampleRate = 44100.0;
        int numSamples = 512;
        bool useTransportClock = false;
        double transportPosSeconds = 0.0;
        double stoppedRecordAnchorBeat = 0.0;
        double nativeBpm = 120.0;
        double playbackRateRatio = 1.0;
        bool fullLevelEnabled = true;
        bool recordEnabled = false;
    };

    MpcNoteRepeatEngine();
    ~MpcNoteRepeatEngine() = default;

    //==========================================================================
    // Pure static timing, swing, quantize, and touch-strip helpers (unit-testable)
    //==========================================================================
    static double getDivisionBeats(MpcNoteRepeatDivision div);
    static bool isTripletDivision(MpcNoteRepeatDivision div);
    static juce::String getDivisionDisplayName(MpcNoteRepeatDivision div);

    /** Map MPC Studio Mk2 Touch Strip CC 33 (0..127) monotonically across Note Repeat divisions. */
    static MpcNoteRepeatDivision mapTouchStripToDivision(int ccValue);

    /** Compute exact beat timestamp of stepIndex under division and classic MPC swingPercent (50..75%). */
    static double computeSwungStepBeat(int64_t stepIndex,
                                       MpcNoteRepeatDivision div,
                                       double swingPercent);

    /** Quantize an arbitrary beat timestamp to the nearest swung grid point (Timing Correct). */
    static double quantizeBeatWithSwing(double beat,
                                        MpcNoteRepeatDivision div,
                                        double swingPercent);

    //==========================================================================
    // Configuration (thread-safe atomics)
    //==========================================================================
    void setDivision(MpcNoteRepeatDivision div);
    MpcNoteRepeatDivision getDivision() const;

    void setSwingPercent(double swingPct); // 50.0 .. 75.0
    double getSwingPercent() const;

    void setGatePercent(double gatePct);   // 10.0 .. 100.0
    double getGatePercent() const;

    void setHeld(bool held);
    bool isHeld() const { return noteRepeatHeld.load(std::memory_order_acquire); }

    void setLatched(bool latched);
    bool isLatched() const { return noteRepeatLatched.load(std::memory_order_acquire); }
    bool toggleLatch();

    bool isActive() const
    {
        return noteRepeatHeld.load(std::memory_order_acquire)
            || noteRepeatLatched.load(std::memory_order_acquire);
    }

    void setQuantizeEnabled(bool enabled) { quantizeEnabled.store(enabled, std::memory_order_release); }
    bool isQuantizeEnabled() const { return quantizeEnabled.load(std::memory_order_acquire); }

    //==========================================================================
    // Held pad & aftertouch pressure tracking (MIDI / UI thread safe)
    //==========================================================================
    void notePadPressed(int physicalPadIndex,
                        int sourcePadIndex,
                        int midiNote,
                        float initialVelocity,
                        bool isCustomSample,
                        int targetTrackIndex,
                        const MpcVoiceOverride& voiceOverride = {},
                        bool useSixteenLevelVel = false,
                        float sixteenLevelVel = 1.0f);

    void notePadReleased(int physicalPadIndex);
    void clearAllHeldPads();

    /** Polyphonic aftertouch for a specific physical pad (0..15). */
    void setPadPressure(int physicalPadIndex, float pressure);

    /** Channel aftertouch: updates pressure for all currently held pads. */
    void setChannelPressure(float pressure);

    float getPadPressure(int physicalPadIndex) const;

    //==========================================================================
    // Audio-thread lifecycle & sample-accurate event generation (real-time safe)
    //==========================================================================
    void prepareToPlay(double sampleRate);
    void resetClock();

    /** Process one audio block and fill outEvents (sorted by sampleOffset, noteOff before noteOn).
        Returns number of events written (0 .. maxOutEvents). Allocation-free and lock-free. */
    int processBlock(const BlockClockContext& ctx,
                     MpcRepeatBlockEvent* outEvents,
                     int maxOutEvents);

    //==========================================================================
    // Lock-free recorded-event FIFO & UI visual pulse helpers
    //==========================================================================
    bool pushRecordedEvent(const MpcRecordedNoteEvent& ev);
    int drainRecordedEvents(std::vector<MpcRecordedNoteEvent>& outEvents);
    int getNumPendingRecordedEvents() const;
    void clearRecordedEvents();

    /** Consume latest audio-thread repeat flash velocity for padIndex (returns 0.0 if none). */
    float consumeRepeatFlashVelocity(int physicalPadIndex);

private:
    struct PadAtomicState
    {
        std::atomic<bool> held { false };
        std::atomic<uint32_t> pressSeq { 0 };
        std::atomic<int> sourcePadIndex { 0 };
        std::atomic<int> midiNote { 36 };
        std::atomic<bool> isCustomSample { false };
        std::atomic<int> targetTrackIndex { 0 };
        std::atomic<bool> useSixteenLevelVel { false };
        std::atomic<float> sixteenLevelVel { 1.0f };
        std::atomic<float> tuneSemitonesOffset { 0.0f };
        std::atomic<float> decayMsOverride { -1.0f };
        std::atomic<float> filterCutoffHzOverride { -1.0f };
        std::atomic<float> repeatFlashVel { 0.0f };
    };

    struct PadAudioRuntime
    {
        uint32_t seenPressSeq = 0;
        int64_t lastTriggeredStep = -1;
        bool hasPendingGateOff = false;
        double pendingGateOffBeat = 0.0;
        int pendingOffSourcePad = 0;
        int pendingOffMidiNote = 36;
        bool pendingOffIsCustomSample = false;
        int pendingOffTrackIndex = 0;
    };

    std::atomic<int> divisionIndex { (int)MpcNoteRepeatDivision::Sixteenth };
    std::atomic<double> swingPercent { 50.0 };
    std::atomic<double> gatePercent { 80.0 };
    std::atomic<bool> noteRepeatHeld { false };
    std::atomic<bool> noteRepeatLatched { false };
    std::atomic<bool> quantizeEnabled { false };

    // Dynamic aftertouch pressure per physical pad (0..15)
    std::array<std::atomic<float>, numPads> heldPadPressure {};
    std::array<PadAtomicState, numPads> padStates {};

    // Audio-thread-only state
    std::array<PadAudioRuntime, numPads> audioRuntime {};
    double freeRunBeat = 0.0;
    double stoppedAnchorBeat = 0.0;
    double prevBlockEndBeat = 0.0;
    bool prevUseTransportClock = false;
    bool prevActive = false;
    bool anyPadWasActive = false;
    bool nextRecordedStartsNewTransaction = true;
    MpcNoteRepeatDivision prevDivision = MpcNoteRepeatDivision::Sixteenth;

    // Lock-free SPSC recorded-event ring buffer (audio thread -> UI thread)
    juce::AbstractFifo recordedFifo { kRecordedFifoCapacity };
    std::array<MpcRecordedNoteEvent, kRecordedFifoCapacity> recordedRing {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MpcNoteRepeatEngine)
};

} // namespace mmg
