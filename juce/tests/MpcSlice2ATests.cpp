/*
  ==============================================================================

    MpcSlice2ATests.cpp

    Comprehensive headless C++ verification suite for Round 2 Part 2, Slice 2A:
    1. MpcPadSampler: shared zero-copy chop buffers (kMaxChopSourceSeconds=120s),
       exact int64_t slice bounds, anti-click end-of-slice ramp, safe interpolation,
       Reverse, ADSR, per-voice 2-pole LPF, Mute Groups (1..32) with 4 ms choke,
       Mono/Poly, unilateral muteTargets[4], padMuted, OneShot vs NoteOn gated release.
    2. MpcSampleChopper: zero-crossing snap (+/-128), Threshold onset auto-chop
       (sensitivity + min-slice-ms debounce), Regions equal division (4/8/16/32),
       BPM-grid chop + classic MPC Auto-Repitch (12 * log2(projectBpm / sampleBpm)).
    3. XPM: canonical-path decodedCache across Drum/Keygroup/Variant A, extended
       tags (OneShot/TriggerMode, Mono/Polyphony, SliceStart/SliceEnd, MuteTarget1..4,
       Reverse), and Akai MPC 2.x Variant B export round-trip.
    4. ProjectState::collectAndCopy(): collects unique MPC_PADS samples into
       <project>_files/audio/samples/ with collision safety and path relativization.
    5. MpcNoteRepeatEngine & MPC Studio mk2 Expression:
       - Divisions 1/4..1/64T, classic MPC Swing (50%..75%), Gate (10%..100%),
         Latch, Quantize (Timing Correct sharing Swing%)
       - Transport beat clock (never double-multiplying playbackRateRatio) vs
         free-running stopped clock (nativeBpm * playbackRateRatio)
       - Sub-block sample-accurate NoteOn & GateOff offsets
       - Polyphonic & Channel Aftertouch pressure modulation (Full Level OFF vs ON)
       - Touch Strip (Ch1 Note 78 + Ch1 CC 33) division mapping & live scrubbing
       - Expanded 16-Level modes (Velocity, Tune, Decay, Filter) + simultaneous Note Repeat
       - Lock-free AbstractFifo recorded-event queue + single Undo transaction batching.

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "Audio/MpcPadSampler.h"
#include "Audio/MpcSampleChopper.h"
#include "Audio/MpcNoteRepeatEngine.h"
#include "Audio/AkaiMpcController.h"
#include "Project/ProjectState.h"

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace
{
int gFailures = 0;

void expect(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
        ++gFailures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)
#define EXPECT_NEAR(a, b, eps) expect(std::abs((double)(a) - (double)(b)) <= (double)(eps), #a " ~= " #b, __LINE__)

std::shared_ptr<mmg::MpcPadSampleData> makeConstantSample(int numSamples, float value, double sr = 44100.0)
{
    auto d = std::make_shared<mmg::MpcPadSampleData>();
    d->sampleRate = sr;
    d->lengthInSamples = numSamples;
    d->sampleName = "ConstTest";
    d->buffer.setSize(2, numSamples + 4, false, true, false);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < numSamples; ++i)
            d->buffer.setSample(ch, i, value);
    return d;
}

std::shared_ptr<mmg::MpcPadSampleData> makeSineSample(int numSamples, double freqHz, double sr = 44100.0)
{
    auto d = std::make_shared<mmg::MpcPadSampleData>();
    d->sampleRate = sr;
    d->lengthInSamples = numSamples;
    d->sampleName = "SineTest";
    d->buffer.setSize(2, numSamples + 4, false, true, false);
    const double inc = juce::MathConstants<double>::twoPi * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = (float)std::sin(inc * (double)i);
        d->buffer.setSample(0, i, v);
        d->buffer.setSample(1, i, v);
    }
    return d;
}

bool writeTempWav(const juce::File& file, const juce::AudioBuffer<float>& buf, double sr = 44100.0)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> stream(file.createOutputStream());
    if (!stream)
        return false;
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.get(), sr, (unsigned int)buf.getNumChannels(), 16, {}, 0));
    if (!writer)
        return false;
    stream.release();
    return writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

//==============================================================================
void testSharedZeroCopyChopBuffersAndSliceBounds()
{
    using namespace mmg;

    EXPECT_NEAR(MpcPadSampler::kMaxChopSourceSeconds, 120.0, 1e-6);

    // Build a 16000-sample buffer where slice k has distinct amplitude (k+1)/20.0
    const int totalLen = 16000;
    auto shared = std::make_shared<MpcPadSampleData>();
    shared->sampleRate = 44100.0;
    shared->lengthInSamples = totalLen;
    shared->sampleName = "BreakLoop";
    shared->buffer.setSize(2, totalLen + 4, false, true, false);
    for (int k = 0; k < 16; ++k)
    {
        const float amp = (float)(k + 1) * 0.05f;
        for (int i = k * 1000; i < (k + 1) * 1000; ++i)
        {
            shared->buffer.setSample(0, i, amp);
            shared->buffer.setSample(1, i, amp);
        }
    }

    auto slices = MpcSampleChopper::chopByRegions(totalLen, 16);
    EXPECT(slices.size() == 16);

    MpcPadSampler sampler;
    sampler.prepareToPlay(44100.0, 512);
    const int assigned = sampler.applyChopsToPads(shared, slices, 0, 1, 0.0f, MpcPadPlayMode::OneShot);
    EXPECT(assigned == 16);

    // Zero-copy proof: every pad points to the exact same immutable MpcPadSampleData address
    const MpcPadSampleData* basePtr = shared.get();
    for (int i = 0; i < 16; ++i)
    {
        EXPECT(sampler.getPadSampleData(i).get() == basePtr);
        const auto cfg = sampler.getPadConfig(i);
        EXPECT(cfg.sliceStartSample == i * 1000);
        EXPECT(cfg.sliceEndSample == (i + 1) * 1000);
        EXPECT_NEAR(cfg.sampleStartFrac, (double)(i * 1000) / (double)totalLen, 1e-5);
        EXPECT_NEAR(cfg.sampleEndFrac, (double)((i + 1) * 1000) / (double)totalLen, 1e-5);
    }

    // Trigger pad 0 (samples [0..1000), DC = 0.05) and render 1200 samples
    sampler.setPadEnvelope(0, 1.0f, 0.0f, 25.0f);
    EXPECT(sampler.triggerPad(0, 1.0f));
    juce::AudioBuffer<float> out(2, 1200);
    out.clear();
    sampler.renderNextBlock(out, 0, 1200);

    // Middle of slice (sample 400) must be positive steady state
    const float midVal = out.getSample(0, 400);
    EXPECT(midVal > 0.02f);

    // Anti-click end-of-slice ramp (3 ms ~= 132 samples before 1000): sample 995 must taper near 0
    const float endTailVal = out.getSample(0, 995);
    EXPECT(endTailVal >= 0.0f && endTailVal < midVal * 0.25f);

    // Past slice end (samples 1005..1199) must be exact silence (no bleed into slice 1!)
    float postSliceMax = 0.0f;
    for (int i = 1005; i < 1200; ++i)
        postSliceMax = juce::jmax(postSliceMax, std::abs(out.getSample(0, i)));
    EXPECT(postSliceMax == 0.0f);
    EXPECT(sampler.getActiveVoiceCount() == 0);

    // Edge case: tiny 2-sample slice at high pitch (+24 st) must not crash or emit NaN
    sampler.setPadSliceBounds(0, totalLen - 2, totalLen);
    sampler.setPadTuneSemitones(0, 24.0f);
    EXPECT(sampler.triggerPad(0, 1.0f));
    out.clear();
    sampler.renderNextBlock(out, 0, 64);
    for (int i = 0; i < 64; ++i)
        EXPECT(std::isfinite(out.getSample(0, i)));

    // Regression: setPadSliceBounds(pad, 0, 0) must reset to full sample [0, totalLen), not keep stale fractions
    sampler.setPadSliceBounds(0, 2000, 5000);
    auto slicedCfg = sampler.getPadConfig(0);
    EXPECT(slicedCfg.sliceStartSample == 2000 && slicedCfg.sliceEndSample == 5000);
    sampler.setPadSliceBounds(0, 0, 0);
    auto resetCfg = sampler.getPadConfig(0);
    EXPECT(resetCfg.sliceStartSample == 0 && resetCfg.sliceEndSample == totalLen);
    EXPECT_NEAR(resetCfg.sampleStartFrac, 0.0, 1e-5);
    EXPECT_NEAR(resetCfg.sampleEndFrac, 1.0, 1e-5);

    // Regression: linear interpolation at fractional samplePosition near sliceEndPosition
    // must NEVER read index sliceEndPosition (first sample of next slice!)
    auto splitBuf = std::make_shared<MpcPadSampleData>();
    splitBuf->sampleRate = 44100.0;
    splitBuf->lengthInSamples = 2000;
    splitBuf->sampleName = "StrictBounds";
    splitBuf->buffer.setSize(2, 2004, false, true, false);
    splitBuf->buffer.clear();
    for (int i = 1000; i < 2000; ++i)
    {
        splitBuf->buffer.setSample(0, i, 1.0f);
        splitBuf->buffer.setSample(1, i, 1.0f);
    }
    MpcPadSampler isoSampler;
    isoSampler.prepareToPlay(44100.0, 512);
    EXPECT(isoSampler.loadSharedSampleForPad(0, splitBuf, 0, 1000));
    isoSampler.setPadTuneSemitones(0, 1.0f); // Fractional pitchRatio (~1.05946) hits fractional pos near 999.x
    EXPECT(isoSampler.triggerPad(0, 1.0f));
    juce::AudioBuffer<float> isoOut(2, 1200);
    isoOut.clear();
    isoSampler.renderNextBlock(isoOut, 0, 1200);
    float maxBleed = 0.0f;
    for (int i = 0; i < 1200; ++i)
        maxBleed = juce::jmax(maxBleed, std::abs(isoOut.getSample(0, i)));
    EXPECT(maxBleed == 0.0f);
}

//==============================================================================
void testReverseAdsrAndFilterDsp()
{
    using namespace mmg;

    // 1. Reverse playback on a strictly rising ramp [0.1 -> 1.0] must render descending values
    const int len = 4000;
    auto ramp = std::make_shared<MpcPadSampleData>();
    ramp->sampleRate = 44100.0;
    ramp->lengthInSamples = len;
    ramp->sampleName = "Ramp";
    ramp->buffer.setSize(2, len + 4, false, true, false);
    for (int i = 0; i < len; ++i)
    {
        const float v = 0.1f + 0.9f * ((float)i / (float)(len - 1));
        ramp->buffer.setSample(0, i, v);
        ramp->buffer.setSample(1, i, v);
    }

    MpcPadSampler sampler;
    sampler.prepareToPlay(44100.0, 512);
    EXPECT(sampler.loadSharedSampleForPad(0, ramp, 0, len));
    sampler.setPadEnvelope(0, 1.0f, 0.0f, 20.0f);
    sampler.setPadReverse(0, true);
    EXPECT(sampler.triggerPad(0, 1.0f));

    juce::AudioBuffer<float> revOut(2, len);
    revOut.clear();
    sampler.renderNextBlock(revOut, 0, len);
    // After 1 ms attack (~44 samples), early sample (300) must be larger than late sample (3000)
    EXPECT(revOut.getSample(0, 300) > revOut.getSample(0, 3000) * 1.8f);

    // 2. Per-pad Decay envelope: short 30 ms decay must decay to silence well before 200 ms
    auto dc = makeConstantSample(44100, 0.8f);
    EXPECT(sampler.loadSharedSampleForPad(1, dc, 0, 44100));
    sampler.setPadEnvelope(1, 1.5f, 30.0f, 25.0f);
    EXPECT(sampler.triggerPad(1, 1.0f));
    juce::AudioBuffer<float> decOut(2, 12000);
    decOut.clear();
    sampler.renderNextBlock(decOut, 0, 12000);
    EXPECT(decOut.getSample(0, 100) > 0.3f);
    EXPECT(std::abs(decOut.getSample(0, 8000)) < 0.002f);

    // 3. Per-voice 2-pole LPF (16-Level Filter): 10 kHz sine strongly attenuated at 400 Hz cutoff
    auto hiSine = makeSineSample(8192, 10000.0, 44100.0);
    EXPECT(sampler.loadSharedSampleForPad(2, hiSine, 0, 8192));
    sampler.setPadEnvelope(2, 1.0f, 0.0f, 20.0f);

    juce::AudioBuffer<float> openBuf(2, 2048);
    openBuf.clear();
    MpcVoiceOverride openOv;
    openOv.filterCutoffHzOverride = 20000.0f;
    EXPECT(sampler.triggerPad(2, 1.0f, openOv));
    sampler.renderNextBlock(openBuf, 0, 2048);
    const float openRms = openBuf.getRMSLevel(0, 256, 1500);

    sampler.allNotesOff();
    juce::AudioBuffer<float> darkBuf(2, 2048);
    darkBuf.clear();
    MpcVoiceOverride darkOv;
    darkOv.filterCutoffHzOverride = 400.0f;
    EXPECT(sampler.triggerPad(2, 1.0f, darkOv));
    sampler.renderNextBlock(darkBuf, 0, 2048);
    const float darkRms = darkBuf.getRMSLevel(0, 256, 1500);

    EXPECT(openRms > 0.2f);
    EXPECT(darkRms < openRms * 0.15f);
}

//==============================================================================
void testMuteGroupMonoPolyMuteTargetsPadMutedAndPlayMode()
{
    using namespace mmg;

    auto dc = makeConstantSample(44100, 0.8f);
    MpcPadSampler sampler;
    sampler.prepareToPlay(44100.0, 512);
    for (int i = 0; i < 4; ++i)
    {
        EXPECT(sampler.loadSharedSampleForPad(i, dc, 0, 44100));
        sampler.setPadEnvelope(i, 1.0f, 0.0f, 20.0f);
    }

    // 1. Poly vs Mono polyphony
    sampler.setPadPolyphonyMode(0, MpcPadPolyphonyMode::Poly);
    EXPECT(sampler.triggerPad(0, 0.8f));
    EXPECT(sampler.triggerPad(0, 0.8f));
    EXPECT(sampler.getActiveVoiceCount() == 2);

    sampler.allNotesOff();
    sampler.setPadPolyphonyMode(0, MpcPadPolyphonyMode::Mono);
    EXPECT(sampler.triggerPad(0, 0.8f));
    juce::AudioBuffer<float> buf(2, 512);
    buf.clear();
    sampler.renderNextBlock(buf, 0, 512);
    EXPECT(sampler.triggerPad(0, 0.8f)); // Chokes first voice with 4 ms (~177 samples) fade
    buf.clear();
    sampler.renderNextBlock(buf, 0, 512); // After 512 samples (>11 ms), choked voice must be completely inactive!
    EXPECT(sampler.getActiveVoiceCount() == 1);

    // 2. Mute Group (1..32): Pad 1 chokes Pad 0 when both are in Mute Group 5
    sampler.allNotesOff();
    sampler.setPadMuteGroup(0, 5);
    sampler.setPadMuteGroup(1, 5);
    sampler.setPadMuteGroup(2, 6); // Different group -> unaffected
    EXPECT(sampler.triggerPad(0, 0.8f));
    EXPECT(sampler.triggerPad(2, 0.8f));
    buf.clear();
    sampler.renderNextBlock(buf, 0, 256);
    EXPECT(sampler.getActiveVoiceCount() == 2);

    EXPECT(sampler.triggerPad(1, 0.8f)); // Chokes Pad 0 (group 5), keeps Pad 2 (group 6)
    buf.clear();
    sampler.renderNextBlock(buf, 0, 512);
    EXPECT(sampler.getActiveVoiceCount() == 2); // Pad 1 + Pad 2 alive, Pad 0 choked

    // 3. Unilateral Mute Targets: Pad 2 mutes Pad 3, but Pad 3 does NOT mute Pad 2
    sampler.allNotesOff();
    sampler.setPadMuteGroup(2, 0);
    sampler.setPadMuteGroup(3, 0);
    sampler.setPadMuteTarget(2, 0, 3);
    EXPECT(sampler.triggerPad(3, 0.8f));
    buf.clear();
    sampler.renderNextBlock(buf, 0, 256);
    EXPECT(sampler.getActiveVoiceCount() == 1);

    EXPECT(sampler.triggerPad(2, 0.8f)); // Pad 2 unilaterally chokes Pad 3
    buf.clear();
    sampler.renderNextBlock(buf, 0, 512);
    EXPECT(sampler.getActiveVoiceCount() == 1); // Only Pad 2 remains

    EXPECT(sampler.triggerPad(3, 0.8f)); // Pad 3 does NOT choke Pad 2
    buf.clear();
    sampler.renderNextBlock(buf, 0, 512);
    EXPECT(sampler.getActiveVoiceCount() == 2); // Both Pad 2 and Pad 3 alive!

    // 4. padMuted suppresses triggers and chokes active voice
    sampler.allNotesOff();
    sampler.setPadMuted(0, true);
    EXPECT(sampler.isPadMuted(0));
    EXPECT(!sampler.triggerPad(0, 1.0f));
    buf.clear();
    sampler.renderNextBlock(buf, 0, 512);
    EXPECT(buf.getRMSLevel(0, 0, 512) == 0.0f);
    sampler.setPadMuted(0, false);

    // 5. PlayMode: OneShot ignores releasePad/releaseByMidiNote; NoteOn releases over releaseMs
    sampler.allNotesOff();
    sampler.setPadMuteGroup(0, 0);
    sampler.setPadMuteGroup(1, 0);
    sampler.setPadPlayMode(0, MpcPadPlayMode::OneShot);
    sampler.setPadPlayMode(1, MpcPadPlayMode::NoteOn);
    sampler.setPadEnvelope(1, 1.0f, 0.0f, 10.0f); // 10 ms release (~441 samples)
    sampler.setPadMidiNote(1, 48);

    EXPECT(sampler.triggerPad(0, 0.8f));
    EXPECT(sampler.triggerPad(1, 0.8f));
    buf.clear();
    sampler.renderNextBlock(buf, 0, 256);
    EXPECT(sampler.getActiveVoiceCount() == 2);

    sampler.releasePad(0);          // OneShot -> must keep ringing
    sampler.releaseByMidiNote(48);  // NoteOn -> must release over 10 ms
    juce::AudioBuffer<float> relBuf(2, 1024);
    relBuf.clear();
    sampler.renderNextBlock(relBuf, 0, 1024);
    EXPECT(sampler.getActiveVoiceCount() == 1); // Only Pad 0 (OneShot) still ringing!
}

//==============================================================================
void testSampleChopperDsp()
{
    using namespace mmg;

    // 1. Zero-crossing snap (+/- 128 samples)
    auto sine = makeSineSample(4410, 100.0, 44100.0); // Period = 441 samples, zero crossing at 0, 220.5, 441...
    const int64_t snapped = MpcSampleChopper::snapToZeroCrossing(sine->buffer, 200, 128, 4410);
    EXPECT(std::abs(snapped - 220) <= 2);
    EXPECT(std::abs(sine->buffer.getSample(0, (int)snapped)) < 0.05f);

    // Empty buffer safety
    juce::AudioBuffer<float> emptyBuf;
    EXPECT(MpcSampleChopper::snapToZeroCrossing(emptyBuf, 100, 128) == 0);
    EXPECT(MpcSampleChopper::chopByThreshold(emptyBuf, 44100.0, 0).empty());
    EXPECT(MpcSampleChopper::chopByRegions(0, 16).empty());
    EXPECT(MpcSampleChopper::chopByBpmGrid(44100, 44100.0, 0.0).empty());

    // 2. Threshold transient auto-chop (4 spaced bursts + 1 soft ghost hit)
    const double sr = 44100.0;
    const int totalSamples = 44100 * 2; // 2.0 seconds
    juce::AudioBuffer<float> drumBuf(1, totalSamples);
    drumBuf.clear();

    auto injectBurst = [&](int startSample, float amp, int durSamples)
    {
        for (int i = 0; i < durSamples && (startSample + i) < totalSamples; ++i)
        {
            const float env = std::exp(-6.0f * (float)i / (float)durSamples);
            drumBuf.setSample(0, startSample + i, amp * env * std::sin(0.25f * (float)i));
        }
    };

    // 4 strong hits at 0.10s, 0.60s, 1.10s, 1.60s
    injectBurst(4410,  1.0f, 2205);
    injectBurst(26460, 0.9f, 2205);
    injectBurst(48510, 0.95f, 2205);
    injectBurst(70560, 0.85f, 2205);
    // 1 soft ghost hit at 0.35s (amplitude 0.12)
    injectBurst(15435, 0.12f, 1500);

    // Medium-low sensitivity should catch the 4 main hits and skip the 0.12 ghost
    auto fourHits = MpcSampleChopper::chopByThreshold(drumBuf, sr, totalSamples, 0.25f, 100.0f, 16, true);
    EXPECT(fourHits.size() == 4);
    if (fourHits.size() == 4)
    {
        EXPECT(std::abs(fourHits[0].startSample - 4410) < 300);
        EXPECT(std::abs(fourHits[1].startSample - 26460) < 300);
        EXPECT(std::abs(fourHits[2].startSample - 48510) < 300);
        EXPECT(std::abs(fourHits[3].startSample - 70560) < 300);
        EXPECT(fourHits.back().endSample == totalSamples);
    }

    // High sensitivity should catch all 5 hits including the soft ghost hit
    auto fiveHits = MpcSampleChopper::chopByThreshold(drumBuf, sr, totalSamples, 0.92f, 100.0f, 16, true);
    EXPECT(fiveHits.size() == 5);

    // Large debounce (600 ms) must merge/suppress hits closer than 600 ms
    auto debounced = MpcSampleChopper::chopByThreshold(drumBuf, sr, totalSamples, 0.92f, 600.0f, 16, true);
    EXPECT(debounced.size() < fiveHits.size());

    // Silent buffer returns 0 slices
    juce::AudioBuffer<float> silentBuf(1, 44100);
    silentBuf.clear();
    EXPECT(MpcSampleChopper::chopByThreshold(silentBuf, sr, 44100, 0.8f, 50.0f).empty());

    // 3. Regions equal division (4, 8, 16, 32)
    for (int n : { 4, 8, 16, 32 })
    {
        auto regs = MpcSampleChopper::chopByRegions(44100, n);
        EXPECT((int)regs.size() == n);
        EXPECT(regs.front().startSample == 0);
        EXPECT(regs.back().endSample == 44100);
        for (size_t i = 1; i < regs.size(); ++i)
            EXPECT(regs[i].startSample == regs[i - 1].endSample);
    }

    // 4. BPM-grid chop + classic MPC Auto-Repitch (12 * log2(projectBpm / sampleBpm))
    // 120 BPM => 0.5s/beat = 22050 samples/beat => 4 beats = 88200 samples
    auto bpmSlices = MpcSampleChopper::chopByBpmGrid(88200, 44100.0, 120.0, 1.0, 16);
    EXPECT(bpmSlices.size() == 4);
    if (bpmSlices.size() == 4)
    {
        EXPECT(bpmSlices[0].startSample == 0 && bpmSlices[0].endSample == 22050);
        EXPECT(bpmSlices[1].startSample == 22050 && bpmSlices[1].endSample == 44100);
        EXPECT(bpmSlices[3].startSample == 66150 && bpmSlices[3].endSample == 88200);
    }

    EXPECT_NEAR(MpcSampleChopper::computeAutoRepitchSemitones(120.0, 60.0),  12.0, 1e-4);
    EXPECT_NEAR(MpcSampleChopper::computeAutoRepitchSemitones(90.0, 180.0), -12.0, 1e-4);
    EXPECT_NEAR(MpcSampleChopper::computeAutoRepitchSemitones(120.0, 120.0), 0.0, 1e-5);
    EXPECT_NEAR(MpcSampleChopper::computeAutoRepitchSemitones(0.0, 120.0),   0.0, 1e-5);
    EXPECT_NEAR(MpcSampleChopper::computeAutoRepitchSemitones(120.0, -5.0),  0.0, 1e-5);
}

//==============================================================================
void testXpmCanonicalCacheExtendedTagsAndVariantBExportRoundTrip()
{
    using namespace mmg;

    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_slice2a_xpm_test_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt()));
    tmpDir.createDirectory();

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();

    // Write one master loop WAV shared across 4 chopped pads
    auto loopSample = makeSineSample(44100, 440.0, 44100.0);
    auto wavFile = tmpDir.getChildFile("master_break.wav");
    EXPECT(writeTempWav(wavFile, loopSample->buffer, 44100.0));

    MpcPadSampler srcSampler;
    auto decoded = MpcPadSampler::decodeSampleFile(wavFile, fm, MpcPadSampler::kMaxChopSourceSeconds);
    EXPECT(decoded != nullptr);

    auto slices = MpcSampleChopper::chopByRegions(decoded->lengthInSamples, 4);
    EXPECT(srcSampler.applyChopsToPads(decoded, slices, 0, 3, 2.5f, MpcPadPlayMode::OneShot) == 4);

    // Customize extended Slice 2A properties across pads 0..3
    srcSampler.setPadPlayMode(1, MpcPadPlayMode::NoteOn);
    srcSampler.setPadPolyphonyMode(1, MpcPadPolyphonyMode::Poly);
    srcSampler.setPadReverse(2, true);
    srcSampler.setPadMuteGroup(2, 7);
    srcSampler.setPadMuteTarget(0, 0, 3); // Pad 0 unilaterally mutes Pad 3
    srcSampler.setPadEnvelope(1, 5.0f, 120.0f, 45.0f);
    srcSampler.setPadVolume(2, 0.75f);
    srcSampler.setPadPan(2, -0.5f);

    auto xpmOut = tmpDir.getChildFile("chopped_kit.xpm");
    EXPECT(srcSampler.exportXpmKit(xpmOut, "Slice2A Chopped Kit", false));
    EXPECT(xpmOut.existsAsFile());

    // Reload into a brand-new sampler and verify zero-copy decodedCache + all extended tags
    MpcPadSampler dstSampler;
    const auto res = dstSampler.loadXpmKit(xpmOut, fm);
    EXPECT(res.success);
    EXPECT(res.programName == "Slice2A Chopped Kit");
    EXPECT(res.padsLoaded == 4);
    EXPECT(res.missingSamples == 0);

    // Canonical decodedCache proof: all 4 Drum pads share ONE decoded MpcPadSampleData pointer!
    const auto* ptr0 = dstSampler.getPadSampleData(0).get();
    EXPECT(ptr0 != nullptr);
    EXPECT(dstSampler.getPadSampleData(1).get() == ptr0);
    EXPECT(dstSampler.getPadSampleData(2).get() == ptr0);
    EXPECT(dstSampler.getPadSampleData(3).get() == ptr0);

    const auto c0 = dstSampler.getPadConfig(0);
    const auto c1 = dstSampler.getPadConfig(1);
    const auto c2 = dstSampler.getPadConfig(2);
    const auto c3 = dstSampler.getPadConfig(3);

    EXPECT(c0.playMode == MpcPadPlayMode::OneShot);
    EXPECT(c0.polyphonyMode == MpcPadPolyphonyMode::Mono);
    EXPECT(c0.muteGroup == 3);
    EXPECT(c0.muteTargets[0] == 3);
    EXPECT(c0.sliceStartSample == slices[0].startSample && c0.sliceEndSample == slices[0].endSample);

    EXPECT(c1.playMode == MpcPadPlayMode::NoteOn);
    EXPECT(c1.polyphonyMode == MpcPadPolyphonyMode::Poly);
    EXPECT_NEAR(c1.attackMs, 5.0, 0.1);
    EXPECT_NEAR(c1.decayMs, 120.0, 0.5);
    EXPECT_NEAR(c1.releaseMs, 45.0, 0.5);
    EXPECT(c1.sliceStartSample == slices[1].startSample && c1.sliceEndSample == slices[1].endSample);

    EXPECT(c2.reverse == true);
    EXPECT(c2.muteGroup == 7);
    EXPECT_NEAR(c2.volume, 0.75, 0.01);
    EXPECT_NEAR(c2.pan, -0.5, 0.01);
    EXPECT_NEAR(c2.tuneSemitones, 2.5, 0.01);

    EXPECT(c3.sliceStartSample == slices[3].startSample && c3.sliceEndSample == slices[3].endSample);

    // Regression: exportXpmKit(..., copySamplesAlongside=true) with same-filename collision across folders
    auto dirA = tmpDir.getChildFile("colA");
    auto dirB = tmpDir.getChildFile("colB");
    auto wavA = dirA.getChildFile("kick.wav");
    auto wavB = dirB.getChildFile("kick.wav");
    auto bufA = makeSineSample(2000, 90.0);
    auto bufB = makeSineSample(3500, 60.0);
    EXPECT(writeTempWav(wavA, bufA->buffer));
    EXPECT(writeTempWav(wavB, bufB->buffer));

    MpcPadSampler colSrc;
    EXPECT(colSrc.loadSampleForPad(0, wavA, fm));
    EXPECT(colSrc.loadSampleForPad(1, wavB, fm));
    auto colXpm = tmpDir.getChildFile("exported_col").getChildFile("col_kit.xpm");
    EXPECT(colSrc.exportXpmKit(colXpm, "Collision Kit", true));

    MpcPadSampler colDst;
    const auto colRes = colDst.loadXpmKit(colXpm, fm);
    EXPECT(colRes.success && colRes.padsLoaded == 2);
    EXPECT(colDst.getPadSampleData(0) != nullptr && colDst.getPadSampleData(0)->lengthInSamples == bufA->buffer.getNumSamples());
    EXPECT(colDst.getPadSampleData(1) != nullptr && colDst.getPadSampleData(1)->lengthInSamples == bufB->buffer.getNumSamples());
    EXPECT(colDst.getPadSampleData(0).get() != colDst.getPadSampleData(1).get());

    // Regression: Variant A XPM empty/non-numeric <MuteTarget1..4> must become -1, never Pad 0
    auto varAXpm = tmpDir.getChildFile("variant_a.xpm");
    varAXpm.replaceWithText(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<MPCVObject Type=\"DrumProgram\">\n"
        "  <Metadata><Name>VarA</Name></Metadata>\n"
        "  <PadBanks><Bank Name=\"A\">\n"
        "    <Pad Number=\"1\">\n"
        "      <Name>Kick</Name>\n"
        "      <MuteTarget1></MuteTarget1>\n"
        "      <MuteTarget2>Off</MuteTarget2>\n"
        "      <MuteTarget3>3</MuteTarget3>\n"
        "      <Layers><Layer><FilePath>master_break.wav</FilePath></Layer></Layers>\n"
        "    </Pad>\n"
        "  </Bank></PadBanks>\n"
        "</MPCVObject>\n");
    MpcPadSampler varADst;
    const auto varARes = varADst.loadXpmKit(varAXpm, fm);
    EXPECT(varARes.success && varARes.padsLoaded == 1);
    const auto vaCfg = varADst.getPadConfig(1);
    EXPECT(vaCfg.muteTargets[0] == -1);
    EXPECT(vaCfg.muteTargets[1] == -1);
    EXPECT(vaCfg.muteTargets[2] == 3);
    EXPECT(vaCfg.muteTargets[3] == -1);

    tmpDir.deleteRecursively();
}

//==============================================================================
void testProjectStateCollectAndCopyMpcPads()
{
    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_slice2a_collect_test_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt()));
    tmpDir.createDirectory();

    auto srcDirA = tmpDir.getChildFile("srcA");
    auto srcDirB = tmpDir.getChildFile("srcB");
    auto projDir = tmpDir.getChildFile("my_project");
    srcDirA.createDirectory();
    srcDirB.createDirectory();
    projDir.createDirectory();

    auto breakBuf = makeSineSample(4410, 220.0);
    auto kickABuf = makeSineSample(2205, 80.0);
    auto kickBBuf = makeSineSample(3300, 60.0); // Different size + same leaf filename "kick.wav"

    auto breakWav = srcDirA.getChildFile("break.wav");
    auto kickAWav = srcDirA.getChildFile("kick.wav");
    auto kickBWav = srcDirB.getChildFile("kick.wav");

    EXPECT(writeTempWav(breakWav, breakBuf->buffer));
    EXPECT(writeTempWav(kickAWav, kickABuf->buffer));
    EXPECT(writeTempWav(kickBWav, kickBBuf->buffer));

    Project::ProjectState ps;
    auto padsNode = ps.getMpcPadsNode();

    auto addPad = [&](int idx, const juce::String& path)
    {
        juce::ValueTree pad(Project::IDs::PAD);
        pad.setProperty(Project::IDs::index, idx, nullptr);
        pad.setProperty(Project::IDs::sourceType, 1, nullptr);
        pad.setProperty(Project::IDs::samplePath, path, nullptr);
        padsNode.addChild(pad, -1, nullptr);
    };

    // Pads 0 and 1 share break.wav; Pad 2 uses srcA/kick.wav; Pad 3 uses srcB/kick.wav
    addPad(0, breakWav.getFullPathName());
    addPad(1, breakWav.getFullPathName());
    addPad(2, kickAWav.getFullPathName());
    addPad(3, kickBWav.getFullPathName());

    auto projectFile = projDir.getChildFile("beat_session.mmg");
    const int copied = ps.collectAndCopy(projectFile);
    EXPECT(copied == 3); // break.wav copied ONCE + srcA/kick.wav + srcB/kick.wav

    auto samplesDir = projDir.getChildFile("beat_session_files").getChildFile("audio").getChildFile("samples");
    EXPECT(samplesDir.isDirectory());

    const juce::String p0 = padsNode.getChild(0).getProperty(Project::IDs::samplePath).toString();
    const juce::String p1 = padsNode.getChild(1).getProperty(Project::IDs::samplePath).toString();
    const juce::String p2 = padsNode.getChild(2).getProperty(Project::IDs::samplePath).toString();
    const juce::String p3 = padsNode.getChild(3).getProperty(Project::IDs::samplePath).toString();

    // All paths must be relative, inside beat_session_files/audio/samples/, and exist when resolved from projDir
    EXPECT(!juce::File::isAbsolutePath(p0));
    EXPECT(p0 == p1); // Shared file deduplicated!
    EXPECT(p0.contains("beat_session_files/audio/samples/"));
    EXPECT(projDir.getChildFile(p0).existsAsFile());

    EXPECT(!juce::File::isAbsolutePath(p2));
    EXPECT(!juce::File::isAbsolutePath(p3));
    EXPECT(p2 != p3); // Collision avoided cleanly!
    EXPECT(projDir.getChildFile(p2).existsAsFile());
    EXPECT(projDir.getChildFile(p3).existsAsFile());
    EXPECT(projDir.getChildFile(p2).getSize() == kickAWav.getSize());
    EXPECT(projDir.getChildFile(p3).getSize() == kickBWav.getSize());

    // Regression: replacing a pad with a DIFFERENT file of identical byte size must overwrite stale copy
    auto sameSizeA = makeSineSample(2205, 110.0);
    auto sameSizeB = makeSineSample(2205, 1320.0);
    auto hitAWav = srcDirA.getChildFile("hit.wav");
    auto hitBWav = srcDirB.getChildFile("hit.wav");
    EXPECT(writeTempWav(hitAWav, sameSizeA->buffer));
    EXPECT(writeTempWav(hitBWav, sameSizeB->buffer));
    EXPECT(hitAWav.getSize() == hitBWav.getSize());

    Project::ProjectState ps2;
    auto pads2 = ps2.getMpcPadsNode();
    juce::ValueTree padNode(Project::IDs::PAD);
    padNode.setProperty(Project::IDs::index, 0, nullptr);
    padNode.setProperty(Project::IDs::sourceType, 1, nullptr);
    padNode.setProperty(Project::IDs::samplePath, hitAWav.getFullPathName(), nullptr);
    pads2.addChild(padNode, -1, nullptr);

    auto projFile2 = projDir.getChildFile("replace_test.mmg");
    EXPECT(ps2.collectAndCopy(projFile2) == 1);
    const auto relA = padNode.getProperty(Project::IDs::samplePath).toString();
    juce::MemoryBlock bytesA, bytesB, bytesCollectedAfter;
    EXPECT(hitAWav.loadFileAsData(bytesA));
    EXPECT(hitBWav.loadFileAsData(bytesB));
    EXPECT(bytesA != bytesB);

    // Replace pad 0 with hitBWav (same filename & exact same byte size!) and re-collect
    padNode.setProperty(Project::IDs::samplePath, hitBWav.getFullPathName(), nullptr);
    EXPECT(ps2.collectAndCopy(projFile2) == 1);
    const auto relB = padNode.getProperty(Project::IDs::samplePath).toString();
    EXPECT(relA == relB);
    EXPECT(projDir.getChildFile(relB).loadFileAsData(bytesCollectedAfter));
    EXPECT(bytesCollectedAfter == bytesB);

    tmpDir.deleteRecursively();
}

//==============================================================================
void testNoteRepeatTimingSwingGateAftertouchTouchStripSixteenLevelAndFifo()
{
    using namespace mmg;

    // 1. Divisions monotonically decreasing from 1/4 to 1/64T
    for (int i = 1; i < static_cast<int>(MpcNoteRepeatDivision::Count); ++i)
    {
        const double prev = MpcNoteRepeatEngine::getDivisionBeats(static_cast<MpcNoteRepeatDivision>(i - 1));
        const double curr = MpcNoteRepeatEngine::getDivisionBeats(static_cast<MpcNoteRepeatDivision>(i));
        EXPECT(curr < prev);
    }

    // 2. Classic MPC Swing math (50% straight, 66.67% triplet feel, 75% 3:1 hard swing; triplets stay straight)
    EXPECT_NEAR(MpcNoteRepeatEngine::computeSwungStepBeat(0, MpcNoteRepeatDivision::Sixteenth, 50.0), 0.0, 1e-9);
    EXPECT_NEAR(MpcNoteRepeatEngine::computeSwungStepBeat(1, MpcNoteRepeatDivision::Sixteenth, 50.0), 0.25, 1e-9);
    EXPECT_NEAR(MpcNoteRepeatEngine::computeSwungStepBeat(1, MpcNoteRepeatDivision::Sixteenth, 75.0), 0.375, 1e-9);
    EXPECT_NEAR(MpcNoteRepeatEngine::computeSwungStepBeat(2, MpcNoteRepeatDivision::Sixteenth, 75.0), 0.50, 1e-9);
    EXPECT_NEAR(MpcNoteRepeatEngine::computeSwungStepBeat(3, MpcNoteRepeatDivision::Sixteenth, 75.0), 0.875, 1e-9);
    // Triplets stay straight even if swingPercent == 70%
    EXPECT_NEAR(MpcNoteRepeatEngine::computeSwungStepBeat(1, MpcNoteRepeatDivision::EighthTriplet, 70.0), 1.0 / 3.0, 1e-9);

    // 3. Quantize (Timing Correct) sharing Swing%
    // At 1/16 Swing 75%, grid points are 0.0, 0.375, 0.50 -> beat 0.35 must quantize to 0.375!
    EXPECT_NEAR(MpcNoteRepeatEngine::quantizeBeatWithSwing(0.35, MpcNoteRepeatDivision::Sixteenth, 75.0), 0.375, 1e-9);
    EXPECT_NEAR(MpcNoteRepeatEngine::quantizeBeatWithSwing(0.08, MpcNoteRepeatDivision::Sixteenth, 75.0), 0.0, 1e-9);

    // 4. Touch Strip CC 33 (0..127) mapping + Ch1 Note 78 action
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(AkaiMpcController::kBtnTouchStripTouch) == MpcHardwareAction::TouchStripTouch);
    EXPECT(MpcNoteRepeatEngine::mapTouchStripToDivision(0) == MpcNoteRepeatDivision::Quarter);
    EXPECT(MpcNoteRepeatEngine::mapTouchStripToDivision(127) == MpcNoteRepeatDivision::SixtyFourthTriplet);
    for (int cc = 1; cc <= 127; ++cc)
    {
        EXPECT(static_cast<int>(MpcNoteRepeatEngine::mapTouchStripToDivision(cc))
            >= static_cast<int>(MpcNoteRepeatEngine::mapTouchStripToDivision(cc - 1)));
    }

    // 5. Expanded 16-Level modes (Velocity, Tune, Decay, Filter)
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelTuneSemitones(0), -7.0, 1e-5);
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelTuneSemitones(7),  0.0, 1e-5);
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelTuneSemitones(15), 8.0, 1e-5);
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelDecayMs(0),   25.0, 1e-2);
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelDecayMs(15), 2000.0, 1.0);
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelFilterCutoffHz(0),   220.0, 1.0);
    EXPECT_NEAR(AkaiMpcController::computeSixteenLevelFilterCutoffHz(15), 20000.0, 5.0);
    for (int i = 1; i < 16; ++i)
    {
        EXPECT(AkaiMpcController::computeSixteenLevelTuneSemitones(i) > AkaiMpcController::computeSixteenLevelTuneSemitones(i - 1));
        EXPECT(AkaiMpcController::computeSixteenLevelDecayMs(i) > AkaiMpcController::computeSixteenLevelDecayMs(i - 1));
        EXPECT(AkaiMpcController::computeSixteenLevelFilterCutoffHz(i) > AkaiMpcController::computeSixteenLevelFilterCutoffHz(i - 1));
    }

    // 6. Transport Beat Clock at playbackRateRatio = 1.5 (MUST NOT double-multiply playbackRateRatio!)
    // Native BPM = 120 (2.0 beats/sec in native song time), playbackRateRatio = 1.5 => effective BPM = 180 (3.0 beats/sec wall time).
    // At transportPosSec = 0.5s, song beat = 0.5 * (120 / 60) = 1.0 beat!
    // In a 4410-sample block at 44100 Hz (0.1s wall time), transport advances by 0.1 * 1.5 = 0.15 native sec = 0.30 beats -> [1.0, 1.30).
    // Under 1/16 straight (0.25 beat step), steps at 1.00 and 1.25 MUST fire inside this block!
    // Offset of 1.25 beat = (0.25 beats) / (3.0 beats/sec) * 44100 = 3675 samples!
    {
        MpcNoteRepeatEngine nr;
        nr.prepareToPlay(44100.0);
        nr.setDivision(MpcNoteRepeatDivision::Sixteenth);
        nr.setSwingPercent(50.0);
        nr.setGatePercent(50.0);
        nr.setLatched(true);
        EXPECT(nr.isActive());

        MpcVoiceOverride ov;
        ov.filterCutoffHzOverride = 1200.0f; // Simultaneous 16-Level Filter + Note Repeat
        nr.notePadPressed(2, 0, 42, 0.7f, true, 0, ov, false, 1.0f);

        MpcNoteRepeatEngine::BlockClockContext ctx;
        ctx.sampleRate = 44100.0;
        ctx.numSamples = 4410;
        ctx.useTransportClock = true;
        ctx.transportPosSeconds = 0.5;   // Native song beat 1.0
        ctx.nativeBpm = 120.0;
        ctx.playbackRateRatio = 1.5;     // Effective 180 BPM
        ctx.fullLevelEnabled = false;
        ctx.recordEnabled = true;

        std::array<MpcRepeatBlockEvent, 64> events;
        const int count = nr.processBlock(ctx, events.data(), 64);

        // Expect: NoteOn@1.0 (offset 0), GateOff@1.125 (offset 1838), NoteOn@1.25 (offset 3675)
        EXPECT(count == 3);
        if (count == 3)
        {
            EXPECT(events[0].isNoteOn && events[0].sampleOffset == 0);
            EXPECT_NEAR(events[0].beatPosition, 1.0, 1e-6);
            EXPECT_NEAR(events[0].voiceOverride.filterCutoffHzOverride, 1200.0, 1e-4);

            EXPECT(!events[1].isNoteOn);
            EXPECT(std::abs(events[1].sampleOffset - 1838) <= 2);

            EXPECT(events[2].isNoteOn);
            EXPECT(std::abs(events[2].sampleOffset - 3675) <= 2);
            EXPECT_NEAR(events[2].beatPosition, 1.25, 1e-6);
        }

        // Verify lock-free FIFO captured both exact-beat NoteOns, with first starting new Undo transaction
        std::vector<MpcRecordedNoteEvent> drained;
        EXPECT(nr.drainRecordedEvents(drained) == 2);
        EXPECT(drained[0].startsNewUndoTransaction == true);
        EXPECT(drained[1].startsNewUndoTransaction == false);
        EXPECT_NEAR(drained[0].startBeats, 1.0, 1e-6);
        EXPECT_NEAR(drained[1].startBeats, 1.25, 1e-6);
        EXPECT_NEAR(drained[0].lengthBeats, 0.125, 1e-6);
    }

    // 7. Polyphonic & Channel Aftertouch dynamic velocity modulation (Full Level OFF vs ON)
    //    + Free-running stopped clock (nativeBpm * playbackRateRatio)
    {
        MpcNoteRepeatEngine nr;
        nr.prepareToPlay(44100.0);
        nr.setDivision(MpcNoteRepeatDivision::Sixteenth);
        nr.setSwingPercent(66.0);
        nr.setGatePercent(50.0);
        nr.setHeld(true);

        nr.notePadPressed(0, 0, 36, 0.35f, true, 0);

        MpcNoteRepeatEngine::BlockClockContext ctx;
        ctx.sampleRate = 44100.0;
        ctx.numSamples = 256;
        ctx.useTransportClock = false; // Stopped free-run
        ctx.nativeBpm = 120.0;
        ctx.playbackRateRatio = 1.0;
        ctx.fullLevelEnabled = false;
        ctx.recordEnabled = true;

        std::vector<float> noteOnVels;
        std::vector<double> noteOnBeats;
        std::array<MpcRepeatBlockEvent, 32> evs;

        // Run ~0.6 seconds (104 blocks of 256 samples); raise polyphonic aftertouch after first hit
        for (int b = 0; b < 104; ++b)
        {
            if (b == 10)
                nr.setPadPressure(0, 0.92f);
            if (b == 60)
                nr.setChannelPressure(0.45f);

            const int n = nr.processBlock(ctx, evs.data(), 32);
            for (int i = 0; i < n; ++i)
            {
                if (evs[(size_t)i].isNoteOn)
                {
                    noteOnVels.push_back(evs[(size_t)i].velocity);
                    noteOnBeats.push_back(evs[(size_t)i].beatPosition);
                }
            }
        }

        // Expect initial hit at 0.35, second swung hit at 0.92 (poly AT), third/fourth at 0.45 (channel AT)
        EXPECT(noteOnVels.size() >= 4);
        if (noteOnVels.size() >= 4)
        {
            EXPECT_NEAR(noteOnVels[0], 0.35, 1e-4);
            EXPECT_NEAR(noteOnVels[1], 0.92, 1e-4);
            EXPECT_NEAR(noteOnVels[3], 0.45, 1e-4);
            // Verify 66% swing on odd step 1: 2 * 0.66 * 0.25 = 0.33 beats!
            EXPECT_NEAR(noteOnBeats[0], 0.0, 1e-6);
            EXPECT_NEAR(noteOnBeats[1], 0.33, 1e-6);
            EXPECT_NEAR(noteOnBeats[2], 0.50, 1e-6);
            EXPECT_NEAR(noteOnBeats[3], 0.83, 1e-6);
        }

        // Full Level ON overrides aftertouch pressure to 1.0f
        ctx.fullLevelEnabled = true;
        bool sawFullLevelHit = false;
        for (int b = 0; b < 50; ++b)
        {
            const int n = nr.processBlock(ctx, evs.data(), 32);
            for (int i = 0; i < n; ++i)
            {
                if (evs[(size_t)i].isNoteOn)
                {
                    EXPECT_NEAR(evs[(size_t)i].velocity, 1.0, 1e-5);
                    sawFullLevelHit = true;
                }
            }
        }
        EXPECT(sawFullLevelHit);

        // Verify entire swung roll batches into ONE single Undo transaction in ProjectState
        std::vector<MpcRecordedNoteEvent> batch;
        EXPECT(nr.drainRecordedEvents(batch) >= 4);
        Project::ProjectState ps;
        ps.getUndoManager().beginNewTransaction("MPC Note Repeat");
        for (const auto& ev : batch)
            ps.addNote(ev.midiNote, ev.startBeats, ev.lengthBeats, ev.velocity, 0);

        auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
        EXPECT(notesNode.getNumChildren() == (int)batch.size());
        // Exact swung beat preserved (NOT snapped to 0.25!)
        EXPECT_NEAR((double)notesNode.getChild(1).getProperty(Project::IDs::start), 0.33, 1e-6);

        // Single undo removes ALL notes from the roll!
        ps.undo();
        EXPECT(notesNode.getNumChildren() == 0);
    }

    // 8. Live division scrub via Touch Strip mid-roll (1/8 -> 1/32 -> 1/64) must not stall or drop triggers
    {
        MpcNoteRepeatEngine nr;
        nr.prepareToPlay(44100.0);
        nr.setLatched(true);
        nr.setDivision(MpcNoteRepeatEngine::mapTouchStripToDivision(30)); // 1/8
        nr.notePadPressed(0, 0, 42, 0.9f, true, 0);

        MpcNoteRepeatEngine::BlockClockContext ctx;
        ctx.sampleRate = 44100.0;
        ctx.numSamples = 512;
        ctx.useTransportClock = false;
        ctx.nativeBpm = 120.0;
        ctx.playbackRateRatio = 1.0;

        std::array<MpcRepeatBlockEvent, 64> evs;
        int hitsSlow = 0;
        int hitsFast = 0;
        for (int b = 0; b < 43; ++b) // ~0.5s at 1/8
        {
            const int n = nr.processBlock(ctx, evs.data(), 64);
            for (int i = 0; i < n; ++i)
                if (evs[(size_t)i].isNoteOn) ++hitsSlow;
        }
        // Scrub touch strip up to 1/64
        nr.setDivision(MpcNoteRepeatEngine::mapTouchStripToDivision(108));
        for (int b = 0; b < 43; ++b) // ~0.5s at 1/64
        {
            const int n = nr.processBlock(ctx, evs.data(), 64);
            for (int i = 0; i < n; ++i)
                if (evs[(size_t)i].isNoteOn) ++hitsFast;
        }
        EXPECT(hitsSlow >= 2 && hitsSlow <= 4);
        EXPECT(hitsFast >= 12); // Much denser roll after scrubbing Touch Strip!
    }

    // 9. Regression: same-offset GateOff near block end (onOffset == numSamples - 1) must NEVER
    //    sort NoteOff before NoteOn; it must defer GateOff to offset 0 of next block (zero stuck notes!).
    {
        MpcNoteRepeatEngine nr;
        nr.prepareToPlay(44100.0);
        nr.setLatched(true);
        nr.setDivision(MpcNoteRepeatDivision::SixtyFourthTriplet); // 1/24 beat
        nr.setSwingPercent(50.0);
        nr.setGatePercent(10.0);
        nr.notePadPressed(0, 0, 42, 0.9f, true, 0);

        const double sr = 44100.0;
        const int numSamples = 512;
        const double nativeBpm = 300.0;
        const double ratio = 4.0; // Effective 1200 BPM -> 20 beats/sec -> beatsPerSample = 20/44100
        const double bps = (nativeBpm * ratio) / (60.0 * sr);
        // Place step k=1 (1/24 beat) at 0.25 samples before blockEndBeat so onOffset == numSamples - 1
        // and gateOffBeat is also < blockEndBeat (or within same sample)
        const double step1Beat = MpcNoteRepeatEngine::computeSwungStepBeat(1, MpcNoteRepeatDivision::SixtyFourthTriplet, 50.0);
        const double blockEndBeat = step1Beat + 0.4 * bps;
        const double blockStartBeat = blockEndBeat - (double)numSamples * bps;

        MpcNoteRepeatEngine::BlockClockContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = numSamples;
        ctx.useTransportClock = true;
        ctx.transportPosSeconds = blockStartBeat / (nativeBpm / 60.0);
        ctx.nativeBpm = nativeBpm;
        ctx.playbackRateRatio = ratio;

        std::array<MpcRepeatBlockEvent, 64> evs;
        const int n1 = nr.processBlock(ctx, evs.data(), 64);
        // Track balance of NoteOn / NoteOff across block 1 + block 2: NoteOn must ALWAYS precede its NoteOff
        bool noteActive = false;
        int onCount = 0;
        int offCount = 0;
        for (int i = 0; i < n1; ++i)
        {
            if (evs[(size_t)i].isNoteOn)
            {
                EXPECT(!noteActive);
                noteActive = true;
                ++onCount;
            }
            else
            {
                EXPECT(noteActive);
                noteActive = false;
                ++offCount;
            }
        }
        // Advance to next block with pad released so any deferred GateOff flushes cleanly at offset 0
        nr.notePadReleased(0);
        ctx.transportPosSeconds = blockEndBeat / (nativeBpm / 60.0);
        const int n2 = nr.processBlock(ctx, evs.data(), 64);
        for (int i = 0; i < n2; ++i)
        {
            if (!evs[(size_t)i].isNoteOn)
            {
                EXPECT(noteActive);
                noteActive = false;
                ++offCount;
            }
        }
        EXPECT(onCount >= 1);
        EXPECT(onCount == offCount);
        EXPECT(!noteActive);
    }

    // 10. Regression: tiny transport clock jitter (+3e-6 beat gap between consecutive blocks)
    //     must NOT drop a beat step sitting in the gap.
    {
        const double sr = 44100.0;
        const double nativeBpm = 120.0; // 2.0 beats/sec
        const double bps = nativeBpm / (60.0 * sr);
        // Block 2 starts 2e-6 beat AFTER 0.25 (simulating AudioTransportSource jitter)
        const double b2StartBeat = 0.25 + 2.0e-6;

        MpcNoteRepeatEngine nr2;
        nr2.prepareToPlay(sr);
        nr2.setLatched(true);
        nr2.setDivision(MpcNoteRepeatDivision::Sixteenth); // 0.25 beats
        nr2.setSwingPercent(50.0);
        nr2.setGatePercent(50.0);
        nr2.notePadPressed(0, 0, 36, 0.9f, true, 0);

        MpcNoteRepeatEngine::BlockClockContext ctx;
        ctx.sampleRate = sr;
        ctx.useTransportClock = true;
        ctx.nativeBpm = nativeBpm;
        ctx.playbackRateRatio = 1.0;

        std::array<MpcRepeatBlockEvent, 32> evs;
        int firedStep0 = 0;
        int firedStep1 = 0;
        // Block 1 covers [0.0, ~0.25 - 1e-6)
        const int bigBlock = (int)std::floor((0.25 - 1.0e-6) / bps);
        ctx.numSamples = bigBlock;
        ctx.transportPosSeconds = 0.0;
        int c1 = nr2.processBlock(ctx, evs.data(), 32);
        for (int i = 0; i < c1; ++i)
            if (evs[(size_t)i].isNoteOn && std::abs(evs[(size_t)i].beatPosition - 0.0) < 1e-6) ++firedStep0;

        // Next block starts at 0.25 + 2e-6 (tiny positive jitter straddling 0.25!)
        ctx.numSamples = 512;
        ctx.transportPosSeconds = b2StartBeat / (nativeBpm / 60.0);
        int c2 = nr2.processBlock(ctx, evs.data(), 32);
        for (int i = 0; i < c2; ++i)
            if (evs[(size_t)i].isNoteOn && std::abs(evs[(size_t)i].beatPosition - 0.25) < 1e-6) ++firedStep1;

        EXPECT(firedStep0 == 1);
        EXPECT(firedStep1 == 1); // Step 1 MUST NOT be dropped by tiny transport jitter!
    }

    // 11. Integrated MpcNoteRepeatEngine -> sub-block-sliced MpcPadSampler (NoteOn gated)
    //     + multi-drain Undo transaction batching (simulating 30 Hz timer draining one roll in 2 batches)
    {
        MpcPadSampler sampler;
        sampler.prepareToPlay(44100.0, 512);
        auto dc = makeConstantSample(44100, 0.8f);
        EXPECT(sampler.loadSharedSampleForPad(0, dc, 0, 44100));
        sampler.setPadPlayMode(0, MpcPadPlayMode::NoteOn);
        sampler.setPadEnvelope(0, 1.0f, 0.0f, 5.0f); // 5 ms release

        MpcNoteRepeatEngine nr;
        nr.prepareToPlay(44100.0);
        nr.setLatched(true);
        nr.setDivision(MpcNoteRepeatDivision::Sixteenth); // 0.25 beats = 125 ms at 120 BPM
        nr.setSwingPercent(50.0);
        nr.setGatePercent(30.0); // ~37.5 ms gate on, ~87.5 ms off
        nr.notePadPressed(0, 0, 36, 0.9f, true, 0);

        MpcNoteRepeatEngine::BlockClockContext ctx;
        ctx.sampleRate = 44100.0;
        ctx.numSamples = 512;
        ctx.useTransportClock = false;
        ctx.nativeBpm = 120.0;
        ctx.playbackRateRatio = 1.0;
        ctx.recordEnabled = true;

        Project::ProjectState ps;
        auto drainIntoProject = [&](std::vector<MpcRecordedNoteEvent>& drained)
        {
            if (nr.drainRecordedEvents(drained) <= 0)
                return;
            for (const auto& ev : drained)
            {
                if (ev.startsNewUndoTransaction)
                    ps.getUndoManager().beginNewTransaction("MPC Note Repeat");
                ps.addNote(ev.midiNote, ev.startBeats, ev.lengthBeats, ev.velocity, 0);
            }
            drained.clear();
        };

        std::array<MpcRepeatBlockEvent, 64> evs;
        std::vector<MpcRecordedNoteEvent> drainBuf;
        bool sawVoiceActive = false;
        bool sawVoiceReleasedBetweenHits = false;

        // Run 40 blocks (~464 ms -> ~4 hits at 1/16 120 BPM), draining FIFO twice mid-roll
        for (int b = 0; b < 40; ++b)
        {
            const int n = nr.processBlock(ctx, evs.data(), 64);
            juce::AudioBuffer<float> audio(2, ctx.numSamples);
            audio.clear();
            int cursor = 0;
            for (int e = 0; e < n; ++e)
            {
                const int off = juce::jlimit(cursor, ctx.numSamples, evs[(size_t)e].sampleOffset);
                if (off > cursor)
                {
                    sampler.renderNextBlock(audio, cursor, off - cursor);
                    cursor = off;
                }
                if (evs[(size_t)e].isNoteOn)
                    sampler.triggerPad(evs[(size_t)e].sourcePadIndex, evs[(size_t)e].velocity, evs[(size_t)e].voiceOverride);
                else
                    sampler.releasePad(evs[(size_t)e].sourcePadIndex);
            }
            if (cursor < ctx.numSamples)
                sampler.renderNextBlock(audio, cursor, ctx.numSamples - cursor);

            if (sampler.getActiveVoiceCount() > 0)
                sawVoiceActive = true;
            else if (sawVoiceActive)
                sawVoiceReleasedBetweenHits = true;

            if (b == 15 || b == 39)
                drainIntoProject(drainBuf);
        }

        EXPECT(sawVoiceActive);
        EXPECT(sawVoiceReleasedBetweenHits); // Note Repeat GateOff released gated NoteOn pad cleanly!

        auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
        const int roll1Notes = notesNode.getNumChildren();
        EXPECT(roll1Notes >= 3);

        // Release pad, run 1 block, then press again for Roll #2 -> must be a SEPARATE Undo transaction
        nr.notePadReleased(0);
        nr.processBlock(ctx, evs.data(), 64);
        nr.notePadPressed(0, 0, 38, 0.9f, true, 0);
        for (int b = 0; b < 20; ++b)
            nr.processBlock(ctx, evs.data(), 64);
        drainIntoProject(drainBuf);
        const int totalAfterRoll2 = notesNode.getNumChildren();
        EXPECT(totalAfterRoll2 > roll1Notes);

        // First Undo removes Roll #2 only; second Undo removes ALL of Roll #1 (even though drained in 2 batches!)
        ps.undo();
        EXPECT(notesNode.getNumChildren() == roll1Notes);
        ps.undo();
        EXPECT(notesNode.getNumChildren() == 0);
    }
}

//==============================================================================
void testCrossPadChokeStoppedNoteRepeatRecordingAndOverdubLeds()
{
    using namespace mmg;

    // 1. Cross-pad chokeMatchingPads: TrackNote pad in G1 must choke active custom WAV pad in G1
    {
        MpcPadSampler sampler;
        sampler.prepareToPlay(44100.0, 512);
        auto longTone = makeSineSample(44100, 440.0);
        EXPECT(sampler.loadSharedSampleForPad(0, longTone)); // Pad 0 = WAV
        // Pad 1 remains TrackNote (no custom sample)
        EXPECT(!sampler.hasCustomSample(1));
        sampler.setPadMuteGroup(0, 1);
        sampler.setPadMuteGroup(1, 1);

        EXPECT(sampler.triggerPad(0, 1.0f));
        EXPECT(sampler.getActiveVoiceCount() == 1);

        // Choking from TrackNote pad 1 must fade out Pad 0's active WAV voice within 6 ms
        sampler.chokeMatchingPads(1);
        juce::AudioBuffer<float> buf(2, 512);
        buf.clear();
        sampler.renderNextBlock(buf, 0, 512);
        EXPECT(sampler.getActiveVoiceCount() == 0);
    }

    // 2. Stopped-clock Note Repeat recording anchors at stoppedRecordAnchorBeat and tags fromStoppedClock=true,
    //    and Pass 1 -> Stop -> Pass 2 Overdub records cleanly on both passes!
    {
        MpcNoteRepeatEngine nr;
        nr.prepareToPlay(44100.0);
        nr.setDivision(MpcNoteRepeatDivision::Sixteenth);
        nr.setSwingPercent(50.0);
        nr.setGatePercent(75.0);
        nr.setLatched(true);

        // Pass 1: Stopped-mode Note Repeat roll anchored at beat 4.0
        MpcNoteRepeatEngine::BlockClockContext stoppedCtx;
        stoppedCtx.sampleRate = 44100.0;
        stoppedCtx.numSamples = 512;
        stoppedCtx.useTransportClock = false;
        stoppedCtx.stoppedRecordAnchorBeat = 4.0;
        stoppedCtx.nativeBpm = 120.0;
        stoppedCtx.playbackRateRatio = 1.0;
        stoppedCtx.fullLevelEnabled = true;
        stoppedCtx.recordEnabled = true;

        nr.notePadPressed(3, 3, 42, 0.9f, false, 9);
        std::array<MpcRepeatBlockEvent, 64> evs;
        for (int b = 0; b < 30; ++b)
            nr.processBlock(stoppedCtx, evs.data(), 64);

        std::vector<MpcRecordedNoteEvent> pass1;
        EXPECT(nr.drainRecordedEvents(pass1) >= 3);
        EXPECT(pass1.front().fromStoppedClock == true);
        EXPECT_NEAR(pass1.front().startBeats, 4.0, 1e-4);
        EXPECT(pass1[1].startBeats > 4.20 && pass1[1].startBeats < 4.30);

        // Release + clear (simulating Stop) then Pass 2 Overdub on transport clock from 0.0s
        nr.clearAllHeldPads();
        stoppedCtx.recordEnabled = false;
        nr.processBlock(stoppedCtx, evs.data(), 64);

        MpcNoteRepeatEngine::BlockClockContext playCtx;
        playCtx.sampleRate = 44100.0;
        playCtx.numSamples = 512;
        playCtx.useTransportClock = true;
        playCtx.nativeBpm = 120.0;
        playCtx.playbackRateRatio = 1.0;
        playCtx.fullLevelEnabled = true;
        playCtx.recordEnabled = true;

        nr.notePadPressed(4, 4, 46, 0.85f, false, 9);
        for (int b = 0; b < 30; ++b)
        {
            playCtx.transportPosSeconds = (double)(b * 512) / 44100.0;
            nr.processBlock(playCtx, evs.data(), 64);
        }

        std::vector<MpcRecordedNoteEvent> pass2;
        EXPECT(nr.drainRecordedEvents(pass2) >= 3);
        EXPECT(pass2.front().fromStoppedClock == false);
        EXPECT(pass2.front().startsNewUndoTransaction == true);
        EXPECT_NEAR(pass2.front().startBeats, 0.0, 1e-4);
    }

    // 3. Distinct Akai MPC hardware REC vs OVERDUB LED states
    {
        MpcLedSurfaceState recState;
        recState.isRecording = true;
        recState.isOverdubbing = false;
        EXPECT(AkaiMpcController::computeRestingButtonLedForState(AkaiMpcController::kBtnRecord, recState) == AkaiMpcController::kLedFull);
        EXPECT(AkaiMpcController::computeRestingButtonLedForState(AkaiMpcController::kBtnOverdub, recState) == AkaiMpcController::kLedDim);

        MpcLedSurfaceState ovrState;
        ovrState.isRecording = false;
        ovrState.isOverdubbing = true;
        EXPECT(AkaiMpcController::computeRestingButtonLedForState(AkaiMpcController::kBtnRecord, ovrState) == AkaiMpcController::kLedDim);
        EXPECT(AkaiMpcController::computeRestingButtonLedForState(AkaiMpcController::kBtnOverdub, ovrState) == AkaiMpcController::kLedFull);
    }
}

} // namespace

int main()
{
    testSharedZeroCopyChopBuffersAndSliceBounds();
    testReverseAdsrAndFilterDsp();
    testMuteGroupMonoPolyMuteTargetsPadMutedAndPlayMode();
    testSampleChopperDsp();
    testXpmCanonicalCacheExtendedTagsAndVariantBExportRoundTrip();
    testProjectStateCollectAndCopyMpcPads();
    testNoteRepeatTimingSwingGateAftertouchTouchStripSixteenLevelAndFifo();
    testCrossPadChokeStoppedNoteRepeatRecordingAndOverdubLeds();

    if (gFailures == 0)
    {
        std::cout << "ALL SLICE 2A MPC SAMPLER / CHOPPER / NOTE REPEAT / XPM / PERSISTENCE TESTS PASSED" << std::endl;
        return 0;
    }
    std::cerr << gFailures << " SLICE 2A TEST(S) FAILED" << std::endl;
    return 1;
}
