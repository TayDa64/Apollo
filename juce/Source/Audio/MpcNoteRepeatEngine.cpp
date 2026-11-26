/*
  ==============================================================================

    MpcNoteRepeatEngine.cpp

    Implementation of sample-accurate Akai MPC Note Repeat, Swing, Gate, Latch,
    Timing Correct (Quantize), Aftertouch modulation, Touch Strip scrubbing,
    and lock-free recorded-event FIFO.

  ==============================================================================
*/

#include "MpcNoteRepeatEngine.h"
#include <algorithm>
#include <cmath>

namespace mmg
{

//==============================================================================
MpcNoteRepeatEngine::MpcNoteRepeatEngine()
{
    for (auto& p : heldPadPressure)
        p.store(0.9f, std::memory_order_relaxed);
}

//==============================================================================
// Pure Static Timing, Swing, Quantize & Touch Strip Helpers
//==============================================================================

double MpcNoteRepeatEngine::getDivisionBeats(MpcNoteRepeatDivision div)
{
    switch (div)
    {
        case MpcNoteRepeatDivision::Quarter:              return 1.0;
        case MpcNoteRepeatDivision::QuarterTriplet:       return 2.0 / 3.0;
        case MpcNoteRepeatDivision::Eighth:               return 0.5;
        case MpcNoteRepeatDivision::EighthTriplet:        return 1.0 / 3.0;
        case MpcNoteRepeatDivision::Sixteenth:            return 0.25;
        case MpcNoteRepeatDivision::SixteenthTriplet:     return 1.0 / 6.0;
        case MpcNoteRepeatDivision::ThirtySecond:         return 0.125;
        case MpcNoteRepeatDivision::ThirtySecondTriplet:  return 1.0 / 12.0;
        case MpcNoteRepeatDivision::SixtyFourth:          return 0.0625;
        case MpcNoteRepeatDivision::SixtyFourthTriplet:   return 1.0 / 24.0;
        default:                                          return 0.25;
    }
}

bool MpcNoteRepeatEngine::isTripletDivision(MpcNoteRepeatDivision div)
{
    switch (div)
    {
        case MpcNoteRepeatDivision::QuarterTriplet:
        case MpcNoteRepeatDivision::EighthTriplet:
        case MpcNoteRepeatDivision::SixteenthTriplet:
        case MpcNoteRepeatDivision::ThirtySecondTriplet:
        case MpcNoteRepeatDivision::SixtyFourthTriplet:
            return true;
        default:
            return false;
    }
}

juce::String MpcNoteRepeatEngine::getDivisionDisplayName(MpcNoteRepeatDivision div)
{
    switch (div)
    {
        case MpcNoteRepeatDivision::Quarter:              return "1/4";
        case MpcNoteRepeatDivision::QuarterTriplet:       return "1/4T";
        case MpcNoteRepeatDivision::Eighth:               return "1/8";
        case MpcNoteRepeatDivision::EighthTriplet:        return "1/8T";
        case MpcNoteRepeatDivision::Sixteenth:            return "1/16";
        case MpcNoteRepeatDivision::SixteenthTriplet:     return "1/16T";
        case MpcNoteRepeatDivision::ThirtySecond:         return "1/32";
        case MpcNoteRepeatDivision::ThirtySecondTriplet:  return "1/32T";
        case MpcNoteRepeatDivision::SixtyFourth:          return "1/64";
        case MpcNoteRepeatDivision::SixtyFourthTriplet:   return "1/64T";
        default:                                          return "1/16";
    }
}

MpcNoteRepeatDivision MpcNoteRepeatEngine::mapTouchStripToDivision(int ccValue)
{
    const int clamped = juce::jlimit(0, 127, ccValue);
    constexpr int numDivs = static_cast<int>(MpcNoteRepeatDivision::Count);
    const int idx = juce::jlimit(0, numDivs - 1, (clamped * numDivs) / 128);
    return static_cast<MpcNoteRepeatDivision>(idx);
}

double MpcNoteRepeatEngine::computeSwungStepBeat(int64_t stepIndex,
                                                 MpcNoteRepeatDivision div,
                                                 double swingPercent)
{
    const double stepBeats = getDivisionBeats(div);
    if (stepIndex <= 0)
        return 0.0;

    // Classic Akai MPC Swing (50%..75%) delays odd steps within each 2-step pair.
    // Triplet grids stay straight (50%).
    const double effectiveSwing = isTripletDivision(div)
        ? 50.0
        : juce::jlimit(50.0, 75.0, swingPercent);

    const int64_t pairIndex = stepIndex / 2;
    const bool isOddStep = (stepIndex % 2) != 0;

    const double pairBase = (double)(pairIndex * 2) * stepBeats;
    if (!isOddStep)
        return pairBase;

    return pairBase + (2.0 * (effectiveSwing / 100.0)) * stepBeats;
}

double MpcNoteRepeatEngine::quantizeBeatWithSwing(double beat,
                                                  MpcNoteRepeatDivision div,
                                                  double swingPercent)
{
    const double clampedBeat = juce::jmax(0.0, beat);
    const double stepBeats = getDivisionBeats(div);
    if (stepBeats <= 0.0)
        return clampedBeat;

    const int64_t approxStep = (int64_t)std::floor(clampedBeat / stepBeats);
    const int64_t lo = juce::jmax<int64_t>(0, approxStep - 2);
    const int64_t hi = approxStep + 3;

    double bestBeat = 0.0;
    double bestDist = 1.0e30;

    for (int64_t k = lo; k <= hi; ++k)
    {
        const double candidate = computeSwungStepBeat(k, div, swingPercent);
        const double dist = std::abs(clampedBeat - candidate);
        if (dist < bestDist)
        {
            bestDist = dist;
            bestBeat = candidate;
        }
    }

    return bestBeat;
}

//==============================================================================
// Atomic Configuration
//==============================================================================

void MpcNoteRepeatEngine::setDivision(MpcNoteRepeatDivision div)
{
    const int clamped = juce::jlimit(0, static_cast<int>(MpcNoteRepeatDivision::Count) - 1, static_cast<int>(div));
    divisionIndex.store(clamped, std::memory_order_release);
}

MpcNoteRepeatDivision MpcNoteRepeatEngine::getDivision() const
{
    const int idx = juce::jlimit(0, static_cast<int>(MpcNoteRepeatDivision::Count) - 1,
                                 divisionIndex.load(std::memory_order_acquire));
    return static_cast<MpcNoteRepeatDivision>(idx);
}

void MpcNoteRepeatEngine::setSwingPercent(double swingPct)
{
    swingPercent.store(juce::jlimit(50.0, 75.0, swingPct), std::memory_order_release);
}

double MpcNoteRepeatEngine::getSwingPercent() const
{
    return swingPercent.load(std::memory_order_acquire);
}

void MpcNoteRepeatEngine::setGatePercent(double gatePct)
{
    gatePercent.store(juce::jlimit(10.0, 100.0, gatePct), std::memory_order_release);
}

double MpcNoteRepeatEngine::getGatePercent() const
{
    return gatePercent.load(std::memory_order_acquire);
}

void MpcNoteRepeatEngine::setHeld(bool held)
{
    noteRepeatHeld.store(held, std::memory_order_release);
}

void MpcNoteRepeatEngine::setLatched(bool latched)
{
    noteRepeatLatched.store(latched, std::memory_order_release);
}

bool MpcNoteRepeatEngine::toggleLatch()
{
    const bool next = !noteRepeatLatched.load(std::memory_order_acquire);
    noteRepeatLatched.store(next, std::memory_order_release);
    return next;
}

//==============================================================================
// Held Pad & Aftertouch Tracking
//==============================================================================

void MpcNoteRepeatEngine::notePadPressed(int physicalPadIndex,
                                         int sourcePadIndex,
                                         int midiNote,
                                         float initialVelocity,
                                         bool isCustomSample,
                                         int targetTrackIndex,
                                         const MpcVoiceOverride& voiceOverride,
                                         bool useSixteenLevelVel,
                                         float sixteenLevelVel)
{
    if (physicalPadIndex < 0 || physicalPadIndex >= numPads)
        return;

    auto& st = padStates[(size_t)physicalPadIndex];
    st.sourcePadIndex.store(juce::jlimit(0, numPads - 1, sourcePadIndex), std::memory_order_relaxed);
    st.midiNote.store(juce::jlimit(0, 127, midiNote), std::memory_order_relaxed);
    st.isCustomSample.store(isCustomSample, std::memory_order_relaxed);
    st.targetTrackIndex.store(juce::jmax(0, targetTrackIndex), std::memory_order_relaxed);
    st.useSixteenLevelVel.store(useSixteenLevelVel, std::memory_order_relaxed);
    st.sixteenLevelVel.store(juce::jlimit(0.05f, 1.0f, sixteenLevelVel), std::memory_order_relaxed);
    st.tuneSemitonesOffset.store(voiceOverride.tuneSemitonesOffset, std::memory_order_relaxed);
    st.decayMsOverride.store(voiceOverride.decayMsOverride, std::memory_order_relaxed);
    st.filterCutoffHzOverride.store(voiceOverride.filterCutoffHzOverride, std::memory_order_relaxed);

    heldPadPressure[(size_t)physicalPadIndex].store(juce::jlimit(0.05f, 1.0f, initialVelocity),
                                                    std::memory_order_relaxed);
    st.pressSeq.fetch_add(1u, std::memory_order_release);
    st.held.store(true, std::memory_order_release);
}

void MpcNoteRepeatEngine::notePadReleased(int physicalPadIndex)
{
    if (physicalPadIndex < 0 || physicalPadIndex >= numPads)
        return;
    padStates[(size_t)physicalPadIndex].held.store(false, std::memory_order_release);
}

void MpcNoteRepeatEngine::clearAllHeldPads()
{
    for (int i = 0; i < numPads; ++i)
        padStates[(size_t)i].held.store(false, std::memory_order_release);
}

void MpcNoteRepeatEngine::setPadPressure(int physicalPadIndex, float pressure)
{
    if (physicalPadIndex < 0 || physicalPadIndex >= numPads)
        return;
    heldPadPressure[(size_t)physicalPadIndex].store(juce::jlimit(0.05f, 1.0f, pressure),
                                                    std::memory_order_relaxed);
}

void MpcNoteRepeatEngine::setChannelPressure(float pressure)
{
    const float clamped = juce::jlimit(0.05f, 1.0f, pressure);
    for (int i = 0; i < numPads; ++i)
    {
        if (padStates[(size_t)i].held.load(std::memory_order_acquire))
            heldPadPressure[(size_t)i].store(clamped, std::memory_order_relaxed);
    }
}

float MpcNoteRepeatEngine::getPadPressure(int physicalPadIndex) const
{
    if (physicalPadIndex < 0 || physicalPadIndex >= numPads)
        return 0.9f;
    return heldPadPressure[(size_t)physicalPadIndex].load(std::memory_order_relaxed);
}

//==============================================================================
// Audio-Thread Clock & Sample-Accurate Event Processing
//==============================================================================

void MpcNoteRepeatEngine::prepareToPlay(double /*sampleRate*/)
{
    resetClock();
}

void MpcNoteRepeatEngine::resetClock()
{
    freeRunBeat = 0.0;
    stoppedAnchorBeat = 0.0;
    prevBlockEndBeat = 0.0;
    prevUseTransportClock = false;
    prevActive = false;
    anyPadWasActive = false;
    nextRecordedStartsNewTransaction = true;
    prevDivision = getDivision();
    for (auto& rt : audioRuntime)
    {
        rt.lastTriggeredStep = -1;
        rt.hasPendingGateOff = false;
        rt.pendingGateOffBeat = 0.0;
    }
}

int MpcNoteRepeatEngine::processBlock(const BlockClockContext& ctx,
                                      MpcRepeatBlockEvent* outEvents,
                                      int maxOutEvents)
{
    if (ctx.numSamples <= 0 || ctx.sampleRate <= 0.0 || outEvents == nullptr || maxOutEvents <= 0)
        return 0;

    const double clampedNativeBpm = juce::jlimit(30.0, 300.0, ctx.nativeBpm > 0.0 ? ctx.nativeBpm : 120.0);
    const double clampedRatio = juce::jlimit(0.25, 4.0, ctx.playbackRateRatio > 0.0 ? ctx.playbackRateRatio : 1.0);
    const double effectiveBpm = clampedNativeBpm * clampedRatio;
    const double beatsPerSample = effectiveBpm / (60.0 * ctx.sampleRate);
    if (beatsPerSample <= 0.0)
        return 0;

    const bool activeNow = isActive();
    const auto div = getDivision();
    const double swingPct = getSwingPercent();
    const double gatePct = getGatePercent();
    const double stepBeats = getDivisionBeats(div);

    int outCount = 0;
    auto pushEvent = [&](const MpcRepeatBlockEvent& ev)
    {
        if (outCount < maxOutEvents)
            outEvents[outCount++] = ev;
    };

    auto emitPendingGateOff = [&](int p, int sampleOffset)
    {
        auto& rt = audioRuntime[(size_t)p];
        if (!rt.hasPendingGateOff)
            return;
        MpcRepeatBlockEvent offEv;
        offEv.sampleOffset = juce::jlimit(0, ctx.numSamples - 1, sampleOffset);
        offEv.physicalPadIndex = p;
        offEv.sourcePadIndex = rt.pendingOffSourcePad;
        offEv.midiNote = rt.pendingOffMidiNote;
        offEv.velocity = 0.0f;
        offEv.isNoteOn = false;
        offEv.isCustomSample = rt.pendingOffIsCustomSample;
        offEv.targetTrackIndex = rt.pendingOffTrackIndex;
        offEv.beatPosition = rt.pendingGateOffBeat;
        pushEvent(offEv);
        rt.hasPendingGateOff = false;
    };

    // Determine whether any pad is currently held
    bool anyPadHeldNow = false;
    for (int p = 0; p < numPads; ++p)
    {
        if (padStates[(size_t)p].held.load(std::memory_order_acquire))
        {
            anyPadHeldNow = true;
            break;
        }
    }

    // If Note Repeat is inactive, immediately flush any pending gate-offs at offset 0 and idle
    if (!activeNow)
    {
        for (int p = 0; p < numPads; ++p)
        {
            emitPendingGateOff(p, 0);
            audioRuntime[(size_t)p].lastTriggeredStep = -1;
        }
        if (!ctx.useTransportClock)
            freeRunBeat += (double)ctx.numSamples * beatsPerSample;
        prevActive = false;
        anyPadWasActive = false;
        nextRecordedStartsNewTransaction = true;
        prevDivision = div;
        prevUseTransportClock = ctx.useTransportClock;
        return outCount;
    }

    // When stopped (free-running), snap freeRunBeat to 0.0 on the first pad down so the
    // initial repeat hit fires immediately at sample 0 with zero quantization wait,
    // and capture the current playhead beat as the anchor for stopped-mode recording!
    if (!ctx.useTransportClock && anyPadHeldNow && !anyPadWasActive)
    {
        freeRunBeat = 0.0;
        stoppedAnchorBeat = juce::jmax(0.0, ctx.stoppedRecordAnchorBeat);
        for (auto& rt : audioRuntime)
            rt.lastTriggeredStep = -1;
    }

    // Compute exact [blockStartBeat, blockEndBeat) interval
    // IMPORTANT: While playing, transportPosSeconds is already in native song seconds
    // (MidiPlayer / ResamplingAudioSource advance it at playbackRateRatio), so we MUST use
    // nativeAudioBpm / 60.0 and NEVER double-multiply playbackRateRatio!
    double blockStartBeat = 0.0;
    double blockEndBeat = 0.0;
    if (ctx.useTransportClock)
    {
        blockStartBeat = juce::jmax(0.0, ctx.transportPosSeconds) * (clampedNativeBpm / 60.0);
        blockEndBeat = blockStartBeat + (double)ctx.numSamples * beatsPerSample;
    }
    else
    {
        blockStartBeat = freeRunBeat;
        blockEndBeat = blockStartBeat + (double)ctx.numSamples * beatsPerSample;
        freeRunBeat = blockEndBeat;
    }

    // Detect clock jump (loop wrap, seek, transport start/stop) or live division scrub
    const bool clockSwitched = (ctx.useTransportClock != prevUseTransportClock) || !prevActive;
    const bool clockDiscontinuity = !clockSwitched
        && (blockStartBeat < prevBlockEndBeat - 1.0e-4 || blockStartBeat > prevBlockEndBeat + 0.5);
    const bool divisionChanged = (div != prevDivision);

    if (clockSwitched || clockDiscontinuity)
    {
        for (int p = 0; p < numPads; ++p)
        {
            emitPendingGateOff(p, 0);
            audioRuntime[(size_t)p].lastTriggeredStep = -1;
        }
    }
    else if (divisionChanged)
    {
        // Re-anchor lastTriggeredStep smoothly to the new division right before blockStartBeat
        const int64_t approx = (int64_t)std::floor(blockStartBeat / stepBeats);
        int64_t anchor = -1;
        for (int64_t k = juce::jmax<int64_t>(0, approx - 2); k <= approx + 2; ++k)
        {
            if (computeSwungStepBeat(k, div, swingPct) < blockStartBeat - 1.0e-9)
                anchor = k;
        }
        for (auto& rt : audioRuntime)
            rt.lastTriggeredStep = anchor;
    }

    if (!anyPadHeldNow || !ctx.recordEnabled)
        nextRecordedStartsNewTransaction = true;

    const bool canBridgeTinyJitter = !clockSwitched && !clockDiscontinuity && !divisionChanged
                                  && (prevBlockEndBeat < blockStartBeat)
                                  && ((blockStartBeat - prevBlockEndBeat) < 0.05);

    for (int p = 0; p < numPads; ++p)
    {
        auto& st = padStates[(size_t)p];
        auto& rt = audioRuntime[(size_t)p];

        const bool held = st.held.load(std::memory_order_acquire);
        const uint32_t seq = st.pressSeq.load(std::memory_order_acquire);
        const bool freshlyPressed = (seq != rt.seenPressSeq);

        if (freshlyPressed)
        {
            if (rt.hasPendingGateOff)
                emitPendingGateOff(p, 0);
            rt.seenPressSeq = seq;
            rt.lastTriggeredStep = -1;
        }

        // 1. Handle any pending gate-off from a previous block
        if (rt.hasPendingGateOff)
        {
            if (!held)
            {
                // Pad released -> close gated note immediately at start of block
                emitPendingGateOff(p, 0);
            }
            else if (rt.pendingGateOffBeat < blockEndBeat)
            {
                const int offOffset = juce::jlimit(0, ctx.numSamples - 1,
                    (int)std::llround((rt.pendingGateOffBeat - blockStartBeat) / beatsPerSample));
                emitPendingGateOff(p, offOffset);
            }
        }

        if (!held)
            continue;

        // Snapshot pad parameters (all lock-free atomics)
        const int srcPad = st.sourcePadIndex.load(std::memory_order_relaxed);
        const int midiNote = st.midiNote.load(std::memory_order_relaxed);
        const bool isCustom = st.isCustomSample.load(std::memory_order_relaxed);
        const int trackIdx = st.targetTrackIndex.load(std::memory_order_relaxed);
        const bool use16Vel = st.useSixteenLevelVel.load(std::memory_order_relaxed);
        const float vel16 = st.sixteenLevelVel.load(std::memory_order_relaxed);
        MpcVoiceOverride voiceOverride;
        voiceOverride.tuneSemitonesOffset = st.tuneSemitonesOffset.load(std::memory_order_relaxed);
        voiceOverride.decayMsOverride = st.decayMsOverride.load(std::memory_order_relaxed);
        voiceOverride.filterCutoffHzOverride = st.filterCutoffHzOverride.load(std::memory_order_relaxed);

        // 2. Scan swung steps falling within [padWindowStart, blockEndBeat)
        //    For continuously held pads, bridge tiny transport-clock rounding gaps
        //    [prevBlockEndBeat, blockStartBeat) so no beat step is ever silently dropped.
        const double padWindowStart = (canBridgeTinyJitter && !freshlyPressed && rt.lastTriggeredStep >= 0)
            ? prevBlockEndBeat
            : blockStartBeat;
        const int64_t approxStart = (int64_t)std::floor(padWindowStart / stepBeats);
        const int64_t scanBegin = juce::jmax<int64_t>(0, approxStart - 2);
        const int64_t scanLimit = approxStart + 64; // Safe upper bound even for 1/64T at high BPM

        for (int64_t k = scanBegin; k <= scanLimit; ++k)
        {
            const double stepBeat = computeSwungStepBeat(k, div, swingPct);
            if (stepBeat >= blockEndBeat)
                break;

            if (stepBeat < padWindowStart - 1.0e-9)
                continue;

            if (k <= rt.lastTriggeredStep)
                continue;

            const int onOffset = juce::jlimit(0, ctx.numSamples - 1,
                (int)std::llround((stepBeat - blockStartBeat) / beatsPerSample));

            // If previous hit's gate was still open (e.g. Gate=100%), close it cleanly before retrigger
            if (rt.hasPendingGateOff)
                emitPendingGateOff(p, juce::jmax(0, onOffset));

            // Resolve velocity: 16-Level Velocity > Full Level > Live Poly/Channel Aftertouch
            float hitVel = 1.0f;
            if (use16Vel)
                hitVel = juce::jlimit(0.05f, 1.0f, vel16);
            else if (ctx.fullLevelEnabled)
                hitVel = 1.0f;
            else
                hitVel = juce::jlimit(0.05f, 1.0f, heldPadPressure[(size_t)p].load(std::memory_order_relaxed));

            const double nextStepBeat = computeSwungStepBeat(k + 1, div, swingPct);
            const double stepDurBeats = juce::jmax(1.0e-5, nextStepBeat - stepBeat);
            const double gateDurBeats = stepDurBeats * (gatePct / 100.0);
            double gateOffBeat = stepBeat + gateDurBeats;
            if (gatePct >= 99.5)
                gateOffBeat = juce::jmax(stepBeat + beatsPerSample, nextStepBeat - beatsPerSample);

            MpcRepeatBlockEvent onEv;
            onEv.sampleOffset = onOffset;
            onEv.physicalPadIndex = p;
            onEv.sourcePadIndex = srcPad;
            onEv.midiNote = midiNote;
            onEv.velocity = hitVel;
            onEv.isNoteOn = true;
            onEv.isCustomSample = isCustom;
            onEv.targetTrackIndex = trackIdx;
            onEv.beatPosition = stepBeat;
            onEv.gateDurationBeats = gateDurBeats;
            onEv.voiceOverride = voiceOverride;
            pushEvent(onEv);

            rt.lastTriggeredStep = k;
            rt.hasPendingGateOff = true;
            rt.pendingGateOffBeat = gateOffBeat;
            rt.pendingOffSourcePad = srcPad;
            rt.pendingOffMidiNote = midiNote;
            rt.pendingOffIsCustomSample = isCustom;
            rt.pendingOffTrackIndex = trackIdx;

            // Update visual flash pulse for UI/hardware LEDs
            st.repeatFlashVel.store(hitVel, std::memory_order_relaxed);

            // Lock-free recording FIFO push (no allocs, preserves exact swung/1/32..1/64 beat)
            if (ctx.recordEnabled)
            {
                MpcRecordedNoteEvent recEv;
                recEv.midiNote = midiNote;
                recEv.velocity = juce::jlimit(1, 127, (int)std::round(hitVel * 127.0f));
                recEv.startBeats = ctx.useTransportClock ? stepBeat : (stoppedAnchorBeat + stepBeat);
                recEv.lengthBeats = juce::jmax(1.0 / 96.0, gateDurBeats);
                recEv.padIndex = p;
                recEv.startsNewUndoTransaction = nextRecordedStartsNewTransaction;
                recEv.fromStoppedClock = !ctx.useTransportClock;
                if (pushRecordedEvent(recEv))
                    nextRecordedStartsNewTransaction = false;
            }

            // Handle ultra-short gate closing inside the exact same audio block ONLY when
            // offOffset is strictly greater than onOffset (otherwise keep hasPendingGateOff=true
            // so the next block closes it at offset 0 — never letting stable_sort order a
            // same-offset NoteOff before its own NoteOn and leave a stuck note!).
            if (gateOffBeat < blockEndBeat)
            {
                const int rawOffOffset = (int)std::llround((gateOffBeat - blockStartBeat) / beatsPerSample);
                const int offOffset = juce::jmin(ctx.numSamples - 1, rawOffOffset);
                if (offOffset > onOffset)
                    emitPendingGateOff(p, offOffset);
            }
        }
    }

    // Sort events strictly by sampleOffset, with NoteOff before NoteOn at equal offsets
    if (outCount > 1)
    {
        std::stable_sort(outEvents, outEvents + outCount,
                         [](const MpcRepeatBlockEvent& a, const MpcRepeatBlockEvent& b)
                         {
                             if (a.sampleOffset != b.sampleOffset)
                                 return a.sampleOffset < b.sampleOffset;
                             return (!a.isNoteOn && b.isNoteOn);
                         });
    }

    prevBlockEndBeat = blockEndBeat;
    prevUseTransportClock = ctx.useTransportClock;
    prevActive = activeNow;
    anyPadWasActive = anyPadHeldNow;
    prevDivision = div;
    return outCount;
}

//==============================================================================
// Lock-Free Recorded-Event FIFO & Flash Pulse Helpers
//==============================================================================

bool MpcNoteRepeatEngine::pushRecordedEvent(const MpcRecordedNoteEvent& ev)
{
    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    recordedFifo.prepareToWrite(1, start1, size1, start2, size2);
    if (size1 > 0)
    {
        recordedRing[(size_t)start1] = ev;
        recordedFifo.finishedWrite(1);
        return true;
    }
    if (size2 > 0)
    {
        recordedRing[(size_t)start2] = ev;
        recordedFifo.finishedWrite(1);
        return true;
    }
    return false; // Ring buffer full (drop gracefully without blocking audio thread)
}

int MpcNoteRepeatEngine::drainRecordedEvents(std::vector<MpcRecordedNoteEvent>& outEvents)
{
    const int ready = recordedFifo.getNumReady();
    if (ready <= 0)
        return 0;

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    recordedFifo.prepareToRead(ready, start1, size1, start2, size2);

    outEvents.reserve(outEvents.size() + (size_t)(size1 + size2));
    for (int i = 0; i < size1; ++i)
        outEvents.push_back(recordedRing[(size_t)(start1 + i)]);
    for (int i = 0; i < size2; ++i)
        outEvents.push_back(recordedRing[(size_t)(start2 + i)]);

    recordedFifo.finishedRead(size1 + size2);
    return size1 + size2;
}

int MpcNoteRepeatEngine::getNumPendingRecordedEvents() const
{
    return recordedFifo.getNumReady();
}

void MpcNoteRepeatEngine::clearRecordedEvents()
{
    recordedFifo.reset();
}

float MpcNoteRepeatEngine::consumeRepeatFlashVelocity(int physicalPadIndex)
{
    if (physicalPadIndex < 0 || physicalPadIndex >= numPads)
        return 0.0f;
    return padStates[(size_t)physicalPadIndex].repeatFlashVel.exchange(0.0f, std::memory_order_relaxed);
}

} // namespace mmg
