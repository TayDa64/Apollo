/*
  ==============================================================================

    StudioMixerTests.cpp

    Headless C++ verification suite for Slice 20A Pro Studio Mixer (G20A-01..06):
      G20A-01: Logarithmic dB Fader Law (-inf..+12 dB) & legacy 0.8 compatibility
      G20A-02: Stereo L/R Metering separation & LevelMeter clickable clip latch
      G20A-03: Real-Time Aux Send A (Reverb) & Send B (Delay) DSP buses
      G20A-04: Offline renderToWavFile() Aux parity & 2.0 s tail + state restore
      G20A-05: .mmg XML persistence, Undo/Redo, and legacy default hydration
      G20A-06: Headless MixerComponent integration (MIDI + Sample Pad + Audio +
               RET A/B + MasterChannelStrip at 1000x300 + 30 Hz meter poll)

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Audio/AudioEngine.h"
#include "Audio/AudioTrackEngine.h"
#include "Audio/SF2Instrument.h"
#include "Project/ProjectState.h"
#include "UI/Mixer/MixerFaderLaw.h"
#include "UI/Mixer/LevelMeter.h"
#include "UI/Mixer/ChannelStrip.h"
#include "UI/Mixer/MasterChannelStrip.h"
#include "UI/Mixer/MixerComponent.h"
#include "UI/TrackList/TrackHeaderComponent.h"

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace
{
int gPassed = 0;
int gFailed = 0;

void check(bool condition, const char* expr, int line)
{
    if (condition)
    {
        ++gPassed;
    }
    else
    {
        std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
        ++gFailed;
    }
}

#define EXPECT(cond) check((cond), #cond, __LINE__)
#define EXPECT_NEAR(a, b, eps) check(std::abs((double)(a) - (double)(b)) <= (double)(eps), #a " ~= " #b, __LINE__)

std::shared_ptr<juce::AudioBuffer<float>> makeSineBuffer(int numChannels, int numSamples, double freqHz, double sr, float amp = 0.6f)
{
    auto buf = std::make_shared<juce::AudioBuffer<float>>(numChannels, numSamples);
    const double inc = juce::MathConstants<double>::twoPi * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = static_cast<float>(std::sin(inc * static_cast<double>(i))) * amp;
        for (int ch = 0; ch < numChannels; ++ch)
            buf->setSample(ch, i, v);
    }
    return buf;
}

juce::AudioBuffer<float> readWavBuffer(const juce::File& file, double& outSr, int& outBits, int& outChannels)
{
    outSr = 0.0;
    outBits = 0;
    outChannels = 0;
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
    if (!reader || reader->lengthInSamples <= 0)
        return {};
    outSr = reader->sampleRate;
    outBits = static_cast<int>(reader->bitsPerSample);
    outChannels = static_cast<int>(reader->numChannels);
    juce::AudioBuffer<float> buf(outChannels, static_cast<int>(reader->lengthInSamples));
    reader->read(&buf, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
    return buf;
}

//==============================================================================
// G20A-01: Fader Law, +12 dB Headroom & Legacy 0.8 Backward Compatibility
//==============================================================================
void runGate01_FaderLawAndBackwardCompatibility()
{
    std::cout << "--- G20A-01: Fader Law & Backward Compatibility ---" << std::endl;
    using namespace UI::MixerFaderLaw;

    // Endpoints and reference dB points
    EXPECT_NEAR(normalizedToLinear(0.0f), 0.0f, 1e-6);
    EXPECT_NEAR(normalizedToLinear(0.75f), 1.0f, 1e-6);
    EXPECT_NEAR(normalizedToLinear(1.0f), kMaxLinearGain, 1e-5);
    EXPECT_NEAR(normalizedToLinear(0.875f), dbToLinear(6.0f), 1e-4);
    EXPECT_NEAR(dbToNormalized(0.0f), 0.75f, 1e-6);
    EXPECT_NEAR(dbToNormalized(12.0f), 1.0f, 1e-6);
    EXPECT_NEAR(dbToNormalized(-60.0f), kFadeFloorNormalized, 1e-6);

    // Strict monotonicity across [0.0, 1.0]
    float prevLin = -1.0f;
    for (int i = 0; i <= 200; ++i)
    {
        const float p = static_cast<float>(i) / 200.0f;
        const float lin = normalizedToLinear(p);
        EXPECT(lin > prevLin);
        prevLin = lin;
    }

    // < 1e-4 round-trip over key linear values including legacy 0.8 and +12 dB
    const float testGains[] = { 0.0f, 0.01f, 0.5f, 0.8f, 1.0f, 2.0f, 3.981f };
    for (const float g : testGains)
    {
        const float p = linearToNormalized(g);
        const float rt = normalizedToLinear(p);
        EXPECT_NEAR(rt, g, 1e-4);
    }

    // ASCII dB formatting
    EXPECT(formatDbLabel(0.0f) == "-inf");
    EXPECT(formatDbLabel(1.0f) == "0.0 dB");
    EXPECT(formatDbLabel(dbToLinear(6.0f)) == "+6.0 dB");
    EXPECT(formatDbLabel(kMaxLinearGain) == "+12.0 dB");
    EXPECT(formatDbLabel(0.8f) == "-1.9 dB");

    // +12 dB linear gain acceptance (no legacy 1.5f clamp!)
    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    auto* t0 = engine.getTrack(0);
    EXPECT(t0 != nullptr);
    if (t0 != nullptr)
    {
        t0->setVolume(kMaxLinearGain);
        EXPECT_NEAR(t0->getVolume(), kMaxLinearGain, 1e-4);
    }
    engine.setMasterVolume(kMaxLinearGain);
    EXPECT_NEAR(engine.getMasterVolume(), kMaxLinearGain, 1e-4);

    auto& ate = engine.getAudioTrackEngine();
    const int aid = ate.addTrack("Boosted Vocal");
    ate.setTrackVolume(aid, kMaxLinearGain);
    mmg::AudioTrackConfig cfg;
    EXPECT(ate.getTrackConfig(aid, cfg));
    EXPECT_NEAR(cfg.volume, kMaxLinearGain, 1e-4);

    // Legacy 0.8 lossless preservation in MixerComponent & TrackHeaderComponent
    Project::ProjectState state;
    auto track0 = state.findTrackNode(0);
    EXPECT(track0.isValid());
    state.setTrackVolume(0, 0.8f);

    UI::MixerComponent mixer;
    mixer.bindToProject(state);
    mixer.setBounds(0, 0, 1000, 300);
    auto* strip0 = mixer.getTrackStrip(0);
    EXPECT(strip0 != nullptr);
    if (strip0 != nullptr)
    {
        EXPECT_NEAR(strip0->getVolumeLinear(), 0.8f, 1e-4);
        EXPECT(strip0->getDisplayedDbLabel() == "-1.9 dB");
    }

    // TrackHeaderComponent preserves legacy 0.8 AND +6 dB without clamping back to 1.0!
    UI::TrackHeaderComponent header(0);
    header.bindToTrackNode(track0);
    EXPECT_NEAR(normalizedToLinear(header.getVolume()), 0.8f, 1e-4);

    const float plus6Lin = dbToLinear(6.0f);
    state.setTrackVolume(0, plus6Lin);
    header.bindToTrackNode(track0);
    EXPECT_NEAR(normalizedToLinear(header.getVolume()), plus6Lin, 1e-3);
    EXPECT_NEAR((float)track0.getProperty(Project::IDs::volume), plus6Lin, 1e-3);
}

//==============================================================================
// G20A-02: Stereo L/R Metering Separation & LevelMeter Clip Latch
//==============================================================================
void runGate02_StereoMeteringAndClipLatch()
{
    std::cout << "--- G20A-02: Stereo L/R Metering & Clip Latch ---" << std::endl;

    const double sr = 44100.0;
    const int blockSize = 512;

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(120.0);

    // MIDI Track 0: C4 note hard-panned Left (-1.0)
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)115), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0 * 2.0);
    midi.addTrack(seq);
    engine.loadMidiData(midi);
    engine.setPreferLiveTracksMix(true);

    auto* midiTrack0 = engine.getTrack(0);
    EXPECT(midiTrack0 != nullptr);
    if (midiTrack0 != nullptr)
    {
        midiTrack0->resetToDefaultSynth();
        midiTrack0->setVolume(0.9f);
        midiTrack0->setPan(-1.0f); // Hard Left
    }

    // Audio Track 1: 880 Hz sine hard-panned Right (+1.0)
    auto& ate = engine.getAudioTrackEngine();
    const int audioTid = ate.addTrack("Right Stem");
    ate.setTrackVolume(audioTid, 0.9f);
    ate.setTrackPan(audioTid, 1.0f); // Hard Right
    mmg::AudioClipData clip;
    clip.id = "stereo_clip_r";
    clip.startBeats = 0.0;
    clip.recordedBpm = 120.0;
    clip.durationSeconds = 1.0;
    ate.addClipFromBuffer(audioTid, clip, makeSineBuffer(2, static_cast<int>(sr), 880.0, sr, 0.55f), sr);

    engine.play();

    // Render ~150 ms so synth envelope & audio clip are at full steady state
    juce::AudioBuffer<float> outBuf(2, blockSize);
    for (int b = 0; b < 14; ++b)
    {
        outBuf.clear();
        juce::AudioSourceChannelInfo info(&outBuf, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }

    const auto midiMeters = midiTrack0->getStereoLevels();
    EXPECT(midiMeters.peakL > 0.05f);
    EXPECT(midiMeters.peakL > midiMeters.peakR * 5.0f);
    EXPECT(midiMeters.rmsL > midiMeters.rmsR * 5.0f);

    const auto audioMeters = ate.getTrackMeters(audioTid);
    EXPECT(audioMeters.outputPeakR > 0.05f);
    EXPECT(audioMeters.outputPeakR > audioMeters.outputPeakL * 5.0f);
    EXPECT(audioMeters.outputRmsR > audioMeters.outputRmsL * 5.0f);

    // Master receives BOTH Left (from MIDI) and Right (from Audio)
    const auto masterMeters = engine.getMasterStereoLevels();
    EXPECT(masterMeters.rmsL > 0.02f);
    EXPECT(masterMeters.rmsR > 0.02f);
    EXPECT(masterMeters.peakL > 0.05f);
    EXPECT(masterMeters.peakR > 0.05f);

    // Master Mute zeroes master output & stereo meters
    engine.setMasterMuted(true);
    outBuf.clear();
    {
        juce::AudioSourceChannelInfo info(&outBuf, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }
    const auto mutedMaster = engine.getMasterStereoLevels();
    EXPECT(mutedMaster.rmsL < 1e-5f);
    EXPECT(mutedMaster.rmsR < 1e-5f);
    EXPECT(mutedMaster.peakL < 1e-5f);
    EXPECT(mutedMaster.peakR < 1e-5f);
    engine.setMasterMuted(false);
    engine.stop();

    // LevelMeter clip latch & clearClip()
    UI::LevelMeter meter;
    meter.setBounds(0, 0, 20, 120);
    EXPECT(!meter.isClipped());

    meter.setStereoLevels(0.4f, 0.3f, 0.85f, 0.65f);
    EXPECT(!meter.isClipped());
    EXPECT_NEAR(meter.getDisplayedRmsL(), 0.4f, 1e-5);
    EXPECT_NEAR(meter.getDisplayedRmsR(), 0.3f, 1e-5);

    // Trigger clip on Left channel (>= 1.0f)
    meter.setStereoLevels(0.6f, 0.2f, 1.02f, 0.5f);
    EXPECT(meter.isClipped());
    EXPECT(meter.isLeftClipped());
    EXPECT(!meter.isRightClipped());

    // Latch persists even after signal drops to silence
    meter.setStereoLevels(0.0f, 0.0f, 0.0f, 0.0f);
    meter.stepBallistics(0.05f);
    EXPECT(meter.isClipped());

    // Clearing clip resets latch cleanly
    bool clearedCbFired = false;
    meter.onClipCleared = [&]() { clearedCbFired = true; };
    meter.clearClip();
    EXPECT(!meter.isClipped());
    EXPECT(!meter.isLeftClipped());
    EXPECT(!meter.isRightClipped());
    EXPECT(clearedCbFired);

    // Legacy mono setLevel(float) backward compatibility
    meter.setLevel(1.0f);
    EXPECT(meter.isClipped());
    EXPECT(meter.isLeftClipped());
    EXPECT(meter.isRightClipped());
    meter.clearClip();
    EXPECT(!meter.isClipped());
}

//==============================================================================
// G20A-03: Real-Time Aux Send A (Reverb) & Send B (Delay)
//==============================================================================
void runGate03_RealTimeAuxSendsAndReturns()
{
    std::cout << "--- G20A-03: Real-Time Aux Send A Reverb & Send B Delay ---" << std::endl;

    const double sr = 44100.0;
    const int blockSize = 256;

    auto runBurstCapture = [&](float sendA, float sendB, bool muteRetA, bool muteRetB,
                               float delayMs, float delayFb, int burstMs, int totalMs,
                               mmg::StereoMeterLevels& outPeakRetA,
                               mmg::StereoMeterLevels& outPeakRetB) -> juce::AudioBuffer<float>
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        engine.setNativeBpm(120.0);
        engine.setPreferLiveTracksMix(true);

        auto& ate = engine.getAudioTrackEngine();
        const int tid = ate.addTrack("Burst Source");
        ate.setTrackVolume(tid, 1.0f);
        ate.setTrackAuxSend(tid, 0, sendA);
        ate.setTrackAuxSend(tid, 1, sendB);

        const int burstSamples = static_cast<int>(sr * (burstMs / 1000.0));
        mmg::AudioClipData clip;
        clip.id = "burst_clip";
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = burstMs / 1000.0;
        ate.addClipFromBuffer(tid, clip, makeSineBuffer(2, burstSamples, 1000.0, sr, 0.7f), sr);

        engine.setAuxReturnLevel(0, 1.0f);
        engine.setAuxReturnMuted(0, muteRetA);
        engine.setAuxReverbSize(0.75f);
        engine.setAuxReverbDamping(0.30f);

        engine.setAuxReturnLevel(1, 1.0f);
        engine.setAuxReturnMuted(1, muteRetB);
        engine.setAuxDelayTimeMs(delayMs);
        engine.setAuxDelayFeedback(delayFb);

        engine.play();

        const int totalSamples = static_cast<int>(sr * (totalMs / 1000.0));
        const int numBlocks = (totalSamples + blockSize - 1) / blockSize;
        juce::AudioBuffer<float> captured(2, numBlocks * blockSize);
        captured.clear();
        outPeakRetA = {};
        outPeakRetB = {};

        juce::AudioBuffer<float> blk(2, blockSize);
        for (int b = 0; b < numBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            engine.processAudioBlock(nullptr, 0, info);
            captured.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
            captured.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);

            const auto mA = engine.getAuxReturnStereoLevels(0);
            const auto mB = engine.getAuxReturnStereoLevels(1);
            outPeakRetA.peakL = juce::jmax(outPeakRetA.peakL, mA.peakL);
            outPeakRetA.peakR = juce::jmax(outPeakRetA.peakR, mA.peakR);
            outPeakRetA.rmsL  = juce::jmax(outPeakRetA.rmsL,  mA.rmsL);
            outPeakRetA.rmsR  = juce::jmax(outPeakRetA.rmsR,  mA.rmsR);
            outPeakRetB.peakL = juce::jmax(outPeakRetB.peakL, mB.peakL);
            outPeakRetB.peakR = juce::jmax(outPeakRetB.peakR, mB.peakR);
            outPeakRetB.rmsL  = juce::jmax(outPeakRetB.rmsL,  mB.rmsL);
            outPeakRetB.rmsR  = juce::jmax(outPeakRetB.rmsR,  mB.rmsR);
        }

        engine.stop();
        return captured;
    };

    // 1. Dry burst (sendA=0, sendB=0): zero Aux return meters and silent tail
    {
        mmg::StereoMeterLevels peakA, peakB;
        const auto dryBuf = runBurstCapture(0.0f, 0.0f, false, false, 100.0f, 0.4f, 50, 500, peakA, peakB);
        EXPECT(peakA.peakL < 1e-6f && peakA.peakR < 1e-6f);
        EXPECT(peakB.peakL < 1e-6f && peakB.peakR < 1e-6f);

        const int tailStart = static_cast<int>(0.25 * sr);
        const int tailLen = static_cast<int>(0.20 * sr);
        const float tailRms = juce::jmax(dryBuf.getRMSLevel(0, tailStart, tailLen),
                                         dryBuf.getRMSLevel(1, tailStart, tailLen));
        EXPECT(tailRms < 1e-5f);
    }

    // 2. Send A Reverb (sendA=0.8): auxReturnMeterA > 0.005 + reverb tail > 200 ms post-burst
    {
        mmg::StereoMeterLevels peakA, peakB;
        const auto revBuf = runBurstCapture(0.8f, 0.0f, false, false, 100.0f, 0.4f, 50, 600, peakA, peakB);
        EXPECT(juce::jmax(peakA.peakL, peakA.peakR) > 0.005f);
        EXPECT(juce::jmax(peakB.peakL, peakB.peakR) < 1e-6f);

        // Post-burst tail at 250..450 ms (> 200 ms after 50 ms burst ends)
        const int tailStart = static_cast<int>(0.25 * sr);
        const int tailLen = static_cast<int>(0.20 * sr);
        const float tailRms = juce::jmax(revBuf.getRMSLevel(0, tailStart, tailLen),
                                         revBuf.getRMSLevel(1, tailStart, tailLen));
        EXPECT(tailRms > 0.002f);

        // Muting Return A eliminates reverb meter & tail
        mmg::StereoMeterLevels mutedPeakA, mutedPeakB;
        const auto mutedRevBuf = runBurstCapture(0.8f, 0.0f, true, false, 100.0f, 0.4f, 50, 600, mutedPeakA, mutedPeakB);
        EXPECT(juce::jmax(mutedPeakA.peakL, mutedPeakA.peakR) < 1e-6f);
        const float mutedTailRms = juce::jmax(mutedRevBuf.getRMSLevel(0, tailStart, tailLen),
                                              mutedRevBuf.getRMSLevel(1, tailStart, tailLen));
        EXPECT(mutedTailRms < 1e-5f);
    }

    // 3. Send B Delay (sendB=0.8, 100 ms, fb=0.4): discrete echo peak at 100 +/- 2 ms & auxReturnMeterB > 0.005
    {
        mmg::StereoMeterLevels peakA, peakB;
        // Short 6 ms burst starting at t=0 so peak onset is crisp
        const auto dlyBuf = runBurstCapture(0.0f, 0.8f, false, false, 100.0f, 0.4f, 6, 350, peakA, peakB);
        EXPECT(juce::jmax(peakB.peakL, peakB.peakR) > 0.005f);
        EXPECT(juce::jmax(peakA.peakL, peakA.peakR) < 1e-6f);

        // Find first echo onset in [75 ms, 130 ms]
        const int dryStart = 0;
        const int dryEnd = static_cast<int>(0.020 * sr);
        int dryFirstOnset = -1;
        for (int s = dryStart; s < dryEnd; ++s)
        {
            if (std::abs(dlyBuf.getSample(0, s)) > 0.10f)
            {
                dryFirstOnset = s;
                break;
            }
        }
        EXPECT(dryFirstOnset >= 0);

        const int echoSearchStart = static_cast<int>(0.075 * sr);
        const int echoSearchEnd = static_cast<int>(0.130 * sr);
        int echoFirstOnset = -1;
        float echoMax = 0.0f;
        for (int s = echoSearchStart; s < echoSearchEnd; ++s)
        {
            const float a = std::abs(dlyBuf.getSample(0, s));
            if (a > echoMax) echoMax = a;
            if (echoFirstOnset < 0 && a > 0.05f)
                echoFirstOnset = s;
        }
        EXPECT(echoMax > 0.10f);
        EXPECT(echoFirstOnset >= 0);
        if (dryFirstOnset >= 0 && echoFirstOnset >= 0)
        {
            const double deltaMs = static_cast<double>(echoFirstOnset - dryFirstOnset) * 1000.0 / sr;
            EXPECT_NEAR(deltaMs, 100.0, 2.0);
        }
    }
}

//==============================================================================
// G20A-04: Offline renderToWavFile() Parity & 2.0 s Tail
//==============================================================================
void runGate04_OfflineRenderParityAndTail()
{
    std::cout << "--- G20A-04: Offline renderToWavFile() Parity & 2.0 s Tail ---" << std::endl;

    const double sr = 44100.0;
    const int blockSize = 512;
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_studio_mixer_g20a04_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(120.0);

    // MIDI track (0.0..1.0 s -> MidiPlayer bar duration = 2.0 s @ 120 BPM)
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)110), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0 * 2.0);
    midi.addTrack(seq);
    engine.loadMidiData(midi);
    engine.setPreferLiveTracksMix(true);

    const float plus6Lin = UI::MixerFaderLaw::dbToLinear(6.0f);
    const float minus3Lin = UI::MixerFaderLaw::dbToLinear(-3.0f);

    if (auto* t0 = engine.getTrack(0))
    {
        t0->resetToDefaultSynth();
        t0->setVolume(plus6Lin);
        t0->setAuxSendLevel(0, 0.75f);
        t0->setAuxSendLevel(1, 0.50f);
    }

    // Audio track lasting up to 2.0 s (clip at 1.2..2.0 s so audio hits right up to content end!)
    auto& ate = engine.getAudioTrackEngine();
    const int voxTid = ate.addTrack("Lead Audio");
    ate.setTrackVolume(voxTid, plus6Lin);
    ate.setTrackAuxSend(voxTid, 0, 0.80f);
    ate.setTrackAuxSend(voxTid, 1, 0.60f);
    mmg::AudioClipData clip;
    clip.id = "offline_aux_clip";
    clip.startBeats = 2.4; // 1.20 s @ 120 BPM
    clip.recordedBpm = 120.0;
    clip.durationSeconds = 0.80; // ends at 2.00 s
    ate.addClipFromBuffer(voxTid, clip, makeSineBuffer(2, static_cast<int>(sr * 0.80), 660.0, sr, 0.35f), sr);

    engine.setAuxReturnLevel(0, 1.0f);
    engine.setAuxReturnMuted(0, false);
    engine.setAuxReturnLevel(1, 1.0f);
    engine.setAuxReturnMuted(1, false);
    engine.setAuxReverbSize(0.75f);
    engine.setAuxDelayTimeMs(220.0f);
    engine.setAuxDelayFeedback(0.45f);
    engine.setMasterVolume(minus3Lin);
    engine.setMasterMuted(false);

    // Put live engine into active playback at 0.25 s before bounce to verify state restore
    engine.setPlaybackPosition(0.25);
    engine.play();
    EXPECT(engine.isPlaying());

    const double expectedContentSec = engine.getTotalDuration();
    EXPECT(expectedContentSec >= 1.99);

    // 1. Render with Aux Returns UNMUTED -> 2.0 s tail + audible post-content reverb/delay tail (> -45 dBFS)
    const auto wavUnmuted = tempDir.getChildFile("mix_aux_unmuted.wav");
    EXPECT(engine.renderToWavFile(wavUnmuted, sr, 24));
    EXPECT(wavUnmuted.existsAsFile());

    // Verify live DSP state cleanly restored post-bounce
    EXPECT(engine.isPlaying());
    EXPECT_NEAR(engine.getPlaybackPosition(), 0.25, 0.02);
    EXPECT_NEAR(engine.getMasterVolume(), minus3Lin, 1e-4);
    EXPECT_NEAR(engine.getAuxReturnLevel(0), 1.0f, 1e-4);
    EXPECT(!engine.isAuxReturnMuted(0));

    double wavSr = 0.0;
    int bits = 0, ch = 0;
    const auto unmutedBuf = readWavBuffer(wavUnmuted, wavSr, bits, ch);
    EXPECT(bits == 24);
    EXPECT(ch == 2);
    EXPECT_NEAR(wavSr, sr, 1.0);

    const double unmutedDurSec = static_cast<double>(unmutedBuf.getNumSamples()) / wavSr;
    EXPECT_NEAR(unmutedDurSec, expectedContentSec + 2.0, 0.05);

    const int tailStart = static_cast<int>((expectedContentSec + 0.15) * sr);
    const int tailLen = static_cast<int>(0.50 * sr);
    EXPECT(tailStart + tailLen <= unmutedBuf.getNumSamples());
    const float unmutedTailRms = juce::jmax(unmutedBuf.getRMSLevel(0, tailStart, tailLen),
                                            unmutedBuf.getRMSLevel(1, tailStart, tailLen));
    const float unmutedTailDb = (unmutedTailRms > 1e-9f) ? (20.0f * std::log10(unmutedTailRms)) : -120.0f;
    EXPECT(unmutedTailDb > -45.0f);

    // 2. Render with Aux Returns MUTED -> post-content tail RMS < -90 dBFS
    engine.setAuxReturnMuted(0, true);
    engine.setAuxReturnMuted(1, true);
    const auto wavMuted = tempDir.getChildFile("mix_aux_muted.wav");
    EXPECT(engine.renderToWavFile(wavMuted, sr, 24));
    const auto mutedBuf = readWavBuffer(wavMuted, wavSr, bits, ch);
    EXPECT(mutedBuf.getNumSamples() > 0);

    const int mutedTailLen = juce::jmin(tailLen, juce::jmax(0, mutedBuf.getNumSamples() - tailStart));
    EXPECT(mutedTailLen > 1000);
    const float mutedTailRms = juce::jmax(mutedBuf.getRMSLevel(0, tailStart, mutedTailLen),
                                          mutedBuf.getRMSLevel(1, tailStart, mutedTailLen));
    const float mutedTailDb = (mutedTailRms > 1e-9f) ? (20.0f * std::log10(mutedTailRms)) : -120.0f;
    EXPECT(mutedTailDb < -90.0f);

    engine.stop();
    tempDir.deleteRecursively();
}

//==============================================================================
// G20A-05: .mmg Persistence, Undo/Redo, and Legacy Defaults
//==============================================================================
void runGate05_PersistenceUndoRedoAndLegacyDefaults()
{
    std::cout << "--- G20A-05: .mmg Persistence & Undo/Redo ---" << std::endl;

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_studio_mixer_g20a05_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    Project::ProjectState state;
    auto& um = state.getUndoManager();

    // Mutate track volume (+6 dB), sendA, sendB, returns, master with explicit transactions
    um.beginNewTransaction("Vol");
    state.setTrackVolume(0, 2.0f);
    um.beginNewTransaction("SendA");
    state.setTrackAuxSend(0, 0, 0.65f);
    um.beginNewTransaction("SendB");
    state.setTrackAuxSend(0, 1, 0.42f);
    um.beginNewTransaction("RetALvl");
    state.setAuxReturnLevel(0, 1.45f);
    um.beginNewTransaction("RetAMute");
    state.setAuxReturnMuted(0, true);
    um.beginNewTransaction("RetBLvl");
    state.setAuxReturnLevel(1, 0.72f);
    um.beginNewTransaction("RetBMute");
    state.setAuxReturnMuted(1, true);
    um.beginNewTransaction("MasterVol");
    state.setMasterVolume(0.85f);
    um.beginNewTransaction("MasterMute");
    state.setMasterMuted(true);

    // Undo / Redo check
    EXPECT(state.isMasterMuted());
    state.undo();
    EXPECT(!state.isMasterMuted());
    state.undo();
    EXPECT_NEAR(state.getMasterVolume(), 1.0f, 1e-5);
    state.redo();
    EXPECT_NEAR(state.getMasterVolume(), 0.85f, 1e-5);
    state.redo();
    EXPECT(state.isMasterMuted());

    // Undo all the way back to sendA/volume and redo back up
    for (int i = 0; i < 9; ++i)
        state.undo();
    EXPECT_NEAR((float)state.findTrackNode(0).getProperty(Project::IDs::volume), 0.8f, 1e-5);
    EXPECT_NEAR(state.getTrackAuxSend(0, 0), 0.0f, 1e-5);
    EXPECT_NEAR(state.getTrackAuxSend(0, 1), 0.0f, 1e-5);
    EXPECT_NEAR(state.getAuxReturnLevel(0), 1.0f, 1e-5);
    EXPECT(!state.isAuxReturnMuted(0));

    for (int i = 0; i < 9; ++i)
        state.redo();
    EXPECT_NEAR((float)state.findTrackNode(0).getProperty(Project::IDs::volume), 2.0f, 1e-5);
    EXPECT_NEAR(state.getTrackAuxSend(0, 0), 0.65f, 1e-5);
    EXPECT_NEAR(state.getTrackAuxSend(0, 1), 0.42f, 1e-5);
    EXPECT_NEAR(state.getAuxReturnLevel(0), 1.45f, 1e-5);
    EXPECT(state.isAuxReturnMuted(0));
    EXPECT_NEAR(state.getAuxReturnLevel(1), 0.72f, 1e-5);
    EXPECT(state.isAuxReturnMuted(1));
    EXPECT_NEAR(state.getMasterVolume(), 0.85f, 1e-5);
    EXPECT(state.isMasterMuted());

    // Save & reload round-trip (< 1e-5)
    const auto mmgFile = tempDir.getChildFile("studio_mixer_v20a.mmg");
    EXPECT(state.saveProject(mmgFile));
    EXPECT(mmgFile.existsAsFile());

    Project::ProjectState reloaded;
    EXPECT(reloaded.loadProject(mmgFile));
    EXPECT_NEAR((float)reloaded.findTrackNode(0).getProperty(Project::IDs::volume), 2.0f, 1e-5);
    EXPECT_NEAR(reloaded.getTrackAuxSend(0, 0), 0.65f, 1e-5);
    EXPECT_NEAR(reloaded.getTrackAuxSend(0, 1), 0.42f, 1e-5);
    EXPECT_NEAR(reloaded.getAuxReturnLevel(0), 1.45f, 1e-5);
    EXPECT(reloaded.isAuxReturnMuted(0));
    EXPECT_NEAR(reloaded.getAuxReturnLevel(1), 0.72f, 1e-5);
    EXPECT(reloaded.isAuxReturnMuted(1));
    EXPECT_NEAR(reloaded.getMasterVolume(), 0.85f, 1e-5);
    EXPECT(reloaded.isMasterMuted());

    // Legacy .mmg file missing Slice 20A attributes loads clean defaults & preserves volume=0.8
    const auto legacyFile = tempDir.getChildFile("legacy_pre20a.mmg");
    {
        auto xml = juce::parseXML(mmgFile);
        EXPECT(xml != nullptr);
        if (xml != nullptr)
        {
            if (auto* mixerXml = xml->getChildByName("MIXER"))
            {
                mixerXml->removeAttribute("returnALevel");
                mixerXml->removeAttribute("returnAMuted");
                mixerXml->removeAttribute("returnBLevel");
                mixerXml->removeAttribute("returnBMuted");
                mixerXml->removeAttribute("masterVolume");
                mixerXml->removeAttribute("masterMuted");
                for (auto* trk : mixerXml->getChildWithTagNameIterator("TRACK"))
                {
                    trk->removeAttribute("sendA");
                    trk->removeAttribute("sendB");
                    trk->setAttribute("volume", 0.8);
                }
            }
            EXPECT(xml->writeTo(legacyFile));
        }
    }

    Project::ProjectState legacyLoaded;
    EXPECT(legacyLoaded.loadProject(legacyFile));
    EXPECT_NEAR((float)legacyLoaded.findTrackNode(0).getProperty(Project::IDs::volume), 0.8f, 1e-5);
    EXPECT_NEAR(legacyLoaded.getTrackAuxSend(0, 0), 0.0f, 1e-5);
    EXPECT_NEAR(legacyLoaded.getTrackAuxSend(0, 1), 0.0f, 1e-5);
    EXPECT_NEAR(legacyLoaded.getAuxReturnLevel(0), 1.0f, 1e-5);
    EXPECT(!legacyLoaded.isAuxReturnMuted(0));
    EXPECT_NEAR(legacyLoaded.getAuxReturnLevel(1), 1.0f, 1e-5);
    EXPECT(!legacyLoaded.isAuxReturnMuted(1));
    EXPECT_NEAR(legacyLoaded.getMasterVolume(), 1.0f, 1e-5);
    EXPECT(!legacyLoaded.isMasterMuted());

    tempDir.deleteRecursively();
}

//==============================================================================
// G20A-06: Headless MixerComponent Integration (MIDI + Sample Pad + Audio +
//          RET A/B + Master at 1000x300 + Synchronous Sync + Stereo Meter Poll)
//==============================================================================
void runGate06_HeadlessMixerComponentIntegration()
{
    std::cout << "--- G20A-06: Headless MixerComponent Integration ---" << std::endl;

    const double sr = 44100.0;
    const int blockSize = 512;

    Project::ProjectState state;

    // Reset mixer tracks to exact 3-track layout: MIDI + Sample Pad + Audio Track
    auto mixerNode = state.getMixerNode();
    for (int i = mixerNode.getNumChildren() - 1; i >= 0; --i)
        if (mixerNode.getChild(i).hasType(Project::IDs::TRACK))
            mixerNode.removeChild(i, nullptr);

    // Track 0: MIDI Track
    auto tMidi = state.addMidiTrack("Lead Keys", "default_sine", false);
    tMidi.setProperty(Project::IDs::midiChannel, 0, nullptr);

    // Track 1: Sample Pad Track (mpc_pads)
    auto tPads = state.addMidiTrack("Drum Pads", "mpc_pads", false);
    tPads.setProperty(Project::IDs::midiChannel, 1, nullptr);

    // Track 2: Linear Audio Track
    auto tAudio = state.addAudioTrack("Lead Vocal", 0, false);
    const int audioTrackId = (int)tAudio.getProperty(Project::IDs::audioTrackId, -1);
    EXPECT(audioTrackId > 0);

    // Setup matching AudioEngine & AudioTrackEngine
    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(120.0);
    engine.setPreferLiveTracksMix(true);

    auto& ate = engine.getAudioTrackEngine();
    const int createdAudioId = ate.addTrack("Lead Vocal", audioTrackId);
    EXPECT(createdAudioId == audioTrackId);

    // Mount MixerComponent at 1000x300
    UI::MixerComponent mixer;
    mixer.bindToProject(state);
    mixer.setAudioEngine(&engine);
    mixer.setBounds(0, 0, 1000, 300);

    // Verify 3 Track strips + RET A: REV + RET B: DLY + MasterChannelStrip
    EXPECT(mixer.getTrackStripCount() == 3);
    auto* s0 = mixer.getTrackStrip(0);
    auto* s1 = mixer.getTrackStrip(1);
    auto* s2 = mixer.getTrackStrip(2);
    auto* retA = mixer.getReturnStrip(0);
    auto* retB = mixer.getReturnStrip(1);
    auto* master = mixer.getMasterStrip();

    EXPECT(s0 != nullptr && s1 != nullptr && s2 != nullptr);
    EXPECT(retA != nullptr && retB != nullptr && master != nullptr);
    if (!s0 || !s1 || !s2 || !retA || !retB || !master)
        return;

    EXPECT(!s0->isAudioTrack() && s0->getStripRole() == UI::ChannelStrip::StripRole::Track);
    EXPECT(!s1->isAudioTrack() && s1->getStripRole() == UI::ChannelStrip::StripRole::Track);
    EXPECT(s2->isAudioTrack() && s2->getStripRole() == UI::ChannelStrip::StripRole::Track);
    EXPECT(retA->getStripRole() == UI::ChannelStrip::StripRole::AuxReturn);
    EXPECT(retB->getStripRole() == UI::ChannelStrip::StripRole::AuxReturn);
    EXPECT(retA->getStripName() == "RET A: REV");
    EXPECT(retB->getStripName() == "RET B: DLY");

    // Send A/B knobs visible on all 3 Track strips and hidden on Aux Return strips
    EXPECT(s0->getSendASlider().isVisible() && s0->getSendBSlider().isVisible());
    EXPECT(s1->getSendASlider().isVisible() && s1->getSendBSlider().isVisible());
    EXPECT(s2->getSendASlider().isVisible() && s2->getSendBSlider().isVisible());
    EXPECT(!retA->getSendASlider().isVisible() && !retA->getSendBSlider().isVisible());
    EXPECT(!retB->getSendASlider().isVisible() && !retB->getSendBSlider().isVisible());

    // Zero-overlap layout validation at 1000x300
    EXPECT(!s0->getBounds().isEmpty() && !s1->getBounds().isEmpty() && !s2->getBounds().isEmpty());
    EXPECT(!s0->getBounds().intersects(s1->getBounds()));
    EXPECT(!s1->getBounds().intersects(s2->getBounds()));
    EXPECT(!retA->getBounds().isEmpty() && !retB->getBounds().isEmpty() && !master->getBounds().isEmpty());
    EXPECT(!retA->getBounds().intersects(retB->getBounds()));
    EXPECT(!retB->getBounds().intersects(master->getBounds()));
    EXPECT(retA->getX() < retB->getX() && retB->getX() < master->getX());
    EXPECT(master->getRight() <= 1000 && master->getBottom() <= 300);

    // Programmatic fader/send/return/master mutations propagate synchronously to ProjectState & DSP atomics
    const float plus6Lin = UI::MixerFaderLaw::dbToLinear(6.0f);
    const float plus3Lin = UI::MixerFaderLaw::dbToLinear(3.0f);

    s0->setFaderLinearGainForTest(plus6Lin);
    s0->setSendLevelForTest(0, 0.55f);
    s0->setSendLevelForTest(1, 0.25f);
    EXPECT(s0->getDisplayedDbLabel() == "+6.0 dB");
    EXPECT_NEAR((float)state.findTrackNode(0).getProperty(Project::IDs::volume), plus6Lin, 1e-3);
    EXPECT_NEAR(state.getTrackAuxSend(0, 0), 0.55f, 1e-4);
    EXPECT_NEAR(state.getTrackAuxSend(0, 1), 0.25f, 1e-4);
    EXPECT_NEAR(engine.getTrack(0)->getVolume(), plus6Lin, 1e-3);
    EXPECT_NEAR(engine.getTrackAuxSend(0, 0), 0.55f, 1e-4);
    EXPECT_NEAR(engine.getTrackAuxSend(0, 1), 0.25f, 1e-4);

    s1->setFaderLinearGainForTest(0.8f);
    s1->setSendLevelForTest(0, 0.40f);
    EXPECT_NEAR(engine.getTrack(1)->getVolume(), 0.8f, 1e-3);
    EXPECT_NEAR(engine.getTrackAuxSend(1, 0), 0.40f, 1e-4);

    s2->setFaderLinearGainForTest(plus3Lin);
    s2->setSendLevelForTest(0, 0.70f);
    s2->setSendLevelForTest(1, 0.35f);
    mmg::AudioTrackConfig audioCfg;
    EXPECT(ate.getTrackConfig(audioTrackId, audioCfg));
    EXPECT_NEAR(audioCfg.volume, plus3Lin, 1e-3);
    EXPECT_NEAR(ate.getTrackAuxSend(audioTrackId, 0), 0.70f, 1e-4);
    EXPECT_NEAR(ate.getTrackAuxSend(audioTrackId, 1), 0.35f, 1e-4);

    retA->setFaderLinearGainForTest(1.25f);
    retB->setFaderLinearGainForTest(0.90f);
    EXPECT_NEAR(state.getAuxReturnLevel(0), 1.25f, 1e-4);
    EXPECT_NEAR(engine.getAuxReturnLevel(0), 1.25f, 1e-4);
    EXPECT_NEAR(state.getAuxReturnLevel(1), 0.90f, 1e-4);
    EXPECT_NEAR(engine.getAuxReturnLevel(1), 0.90f, 1e-4);

    master->setFaderLinearGainForTest(0.75f);
    master->setMutedForTest(true);
    EXPECT_NEAR(state.getMasterVolume(), 0.75f, 1e-4);
    EXPECT_NEAR(engine.getMasterVolume(), 0.75f, 1e-4);
    EXPECT(state.isMasterMuted());
    EXPECT(engine.isMasterMuted());

    master->setMutedForTest(false);
    master->setFaderLinearGainForTest(1.0f);
    EXPECT(master->getDisplayedDbLabel() == "0.0 dB");
    EXPECT(!engine.isMasterMuted());

    // Render live MIDI + Audio audio with active Aux Sends and verify 30 Hz meter poll updates stereo meters
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)110), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0 * 2.0);
    midi.addTrack(seq);
    engine.loadMidiData(midi);
    engine.setPreferLiveTracksMix(true);
    engine.getTrack(0)->resetToDefaultSynth();
    engine.getTrack(0)->setVolume(1.0f);
    engine.getTrack(0)->setAuxSendLevel(0, 0.75f);

    mmg::AudioClipData voxClip;
    voxClip.id = "g20a06_vox";
    voxClip.startBeats = 0.0;
    voxClip.recordedBpm = 120.0;
    voxClip.durationSeconds = 1.0;
    ate.addClipFromBuffer(audioTrackId, voxClip, makeSineBuffer(2, static_cast<int>(sr), 520.0, sr, 0.45f), sr);

    engine.play();
    juce::AudioBuffer<float> outBuf(2, blockSize);
    for (int b = 0; b < 14; ++b)
    {
        outBuf.clear();
        juce::AudioSourceChannelInfo info(&outBuf, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }

    mixer.triggerMeterPollForTest(1.0f / 30.0f);

    EXPECT(s0->getLevelMeter().getDisplayedRmsL() > 0.01f);
    EXPECT(s0->getLevelMeter().getDisplayedRmsR() > 0.01f);
    EXPECT(s2->getLevelMeter().getDisplayedRmsL() > 0.01f);
    EXPECT(s2->getLevelMeter().getDisplayedRmsR() > 0.01f);
    EXPECT(retA->getLevelMeter().getDisplayedRmsL() > 0.002f || retA->getLevelMeter().getPeakHoldL() > 0.002f);
    EXPECT(master->getLevelMeter().getDisplayedRmsL() > 0.01f);
    EXPECT(master->getLevelMeter().getDisplayedRmsR() > 0.01f);

    engine.stop();
}

//==============================================================================
// Slice 21A / 21B Helpers
//==============================================================================
juce::File findDefaultGmSoundFontForSlice21()
{
    juce::File roots[] = {
        juce::File::getCurrentWorkingDirectory(),
        juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory()
    };
    for (auto dir : roots)
    {
        for (int depth = 0; depth < 8 && dir.exists(); ++depth)
        {
            auto candidate = dir.getChildFile("assets/soundfonts/FluidR3_GM.sf2");
            if (candidate.existsAsFile())
                return candidate;
            auto parent = dir.getParentDirectory();
            if (parent == dir)
                break;
            dir = parent;
        }
    }
    return {};
}

double computeHighPassEnergyRatio(const juce::AudioBuffer<float>& buf, double sr, double cutoffHz)
{
    const int n = buf.getNumSamples();
    if (n <= 0 || buf.getNumChannels() <= 0)
        return 0.0;

    juce::IIRFilter hp;
    hp.setCoefficients(juce::IIRCoefficients::makeHighPass(sr, cutoffHz));
    hp.reset();

    double totalSq = 0.0;
    double hpSq = 0.0;
    const float* l = buf.getReadPointer(0);
    const float* r = buf.getNumChannels() > 1 ? buf.getReadPointer(1) : l;
    for (int i = 0; i < n; ++i)
    {
        const float mono = 0.5f * (l[i] + r[i]);
        const float filtered = hp.processSingleSampleRaw(mono);
        totalSq += static_cast<double>(mono) * static_cast<double>(mono);
        hpSq += static_cast<double>(filtered) * static_cast<double>(filtered);
    }
    if (totalSq <= 1e-12)
        return 0.0;
    return std::sqrt(hpSq / totalSq);
}

//==============================================================================
// G21A-01: GM SoundFont Preservation Policy vs Auto-Routed Procedural Synths
//==============================================================================
void runGate21A01_GmPreservationPolicy()
{
    std::cout << "--- G21A-01: GM Preservation Policy ---" << std::endl;

    // Full Symphony (cinematic) acoustic/orchestral GM programs preserve FluidR3_GM.sf2
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(48, 0, "Strings", "cinematic", "studio:warm_string_ensemble") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(52, 1, "Choir", "cinematic", "studio:vocal_choir_pad") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(42, 2, "Cello", "cinematic", "studio:warm_string_ensemble") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(61, 3, "Brass", "cinematic", "studio:section_brass_horns") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(61, 3, "Brass", "cinematic", "analog:poly_synth_brass") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(73, 4, "Flute", "cinematic", "studio:airy_flute_washint") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(47, 9, "Timpani (Drums)", "cinematic", "studio:gm_acoustic_drum_kit") == true);

    // Genuine synth roles in G-Funk / Trap still route to Apollo Analog / Studio synths
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(80, 0, "Whine Lead", "g_funk", "analog:gfunk_whine_lead") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(38, 1, "Moog Sub Bass", "g_funk", "analog:moog_sub_bass") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(38, 1, "808 Sub", "trap", "studio:808_sub_glide") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(62, 2, "Synth Brass", "g_funk", "analog:poly_synth_brass") == false);

    // Non-procedural targets (e.g. SFZ/expansion) are never blocked by the auto-synth guard
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(48, 0, "Strings", "cinematic", "sfz:custom_strings") == false);
}

//==============================================================================
// G21A-02: SF2 Quadratic CC7*CC11 Swell, CC10 Stereo Pan, CC74 Brightness & 64-Voice Chord
//==============================================================================
void runGate21A02_Sf2QuadraticSwellPanBrightnessAndPolyphony()
{
    std::cout << "--- G21A-02: SF2 Quadratic CC7*CC11, CC10 Pan, CC74 Brightness & 64-Voice Chord ---" << std::endl;

    const juce::File sf2File = findDefaultGmSoundFontForSlice21();
    EXPECT(sf2File.existsAsFile());
    if (!sf2File.existsAsFile())
        return;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;

    mmg::SF2Instrument sf2;
    sf2.prepareToPlay(sr, blockSize);
    EXPECT(sf2.load(sf2File));
    EXPECT(sf2.isLoaded());
    EXPECT(sf2.getGlobalVolumeDb() >= -1.0f);

    const int stringsPreset = sf2.findPreset(0, 48);
    const int hornPreset = sf2.findPreset(0, 60);
    const int trumpetPreset = sf2.findPreset(0, 56);
    EXPECT(stringsPreset >= 0 && hornPreset >= 0 && trumpetPreset >= 0);

    auto renderNoteBuffer = [&](int presetIdx, int midiNote, float vel, int cc7, int cc10, int cc11, int cc74, int numBlocks) {
        sf2.silenceActiveVoicesPreservingControllers();
        sf2.setActivePreset(presetIdx);
        sf2.handleMidiControlChange(7, cc7);
        sf2.handleMidiControlChange(10, cc10);
        sf2.handleMidiControlChange(11, cc11);
        sf2.handleMidiControlChange(74, cc74);
        sf2.noteOn(-1, midiNote, vel);

        juce::AudioBuffer<float> full(2, numBlocks * blockSize);
        full.clear();
        juce::AudioBuffer<float> blk(2, blockSize);
        for (int b = 0; b < numBlocks; ++b)
        {
            blk.clear();
            sf2.renderNextBlock(blk, 0, blockSize);
            full.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
            full.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
        }
        sf2.noteOff(-1, midiNote);
        return full;
    };

    // 1. CC10=20 stereo pan + survival across silenceActiveVoicesPreservingControllers & preset switch
    {
        auto bufL = renderNoteBuffer(hornPreset, 60, 0.85f, 112, 20, 110, 64, 16);
        const float rmsL = bufL.getRMSLevel(0, blockSize * 4, blockSize * 12);
        const float rmsR = bufL.getRMSLevel(1, blockSize * 4, blockSize * 12);
        EXPECT(rmsL > 0.01f);
        EXPECT(rmsL > 1.8f * rmsR);
        EXPECT(sf2.getChannelPan() < 0.25f);

        // Preserve CC10=20 without re-sending CCs across preset change
        sf2.silenceActiveVoicesPreservingControllers();
        sf2.setActivePreset(trumpetPreset);
        sf2.noteOn(-1, 60, 0.85f);
        juce::AudioBuffer<float> afterSwitch(2, blockSize * 12);
        afterSwitch.clear();
        juce::AudioBuffer<float> blk(2, blockSize);
        for (int b = 0; b < 12; ++b)
        {
            blk.clear();
            sf2.renderNextBlock(blk, 0, blockSize);
            afterSwitch.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
            afterSwitch.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
        }
        sf2.noteOff(-1, 60);
        const float postL = afterSwitch.getRMSLevel(0, blockSize * 2, blockSize * 10);
        const float postR = afterSwitch.getRMSLevel(1, blockSize * 2, blockSize * 10);
        EXPECT(postL > 0.01f);
        EXPECT(postL > 1.8f * postR);
        EXPECT(sf2.getChannelPan() < 0.25f);
    }

    // 1b. Track::handleProgramChange preserves CC10 on same and new preset
    {
        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        auto* tr = eng.getTrack(0);
        EXPECT(tr != nullptr);
        if (tr != nullptr)
        {
            EXPECT(tr->loadSF2(sf2File, stringsPreset));
            tr->setVolume(1.0f);
            tr->handleControlChange(10, 20);
            tr->handleControlChange(7, 112);
            tr->handleControlChange(11, 110);
            tr->handleProgramChange(48, 0); // same preset: no-op
            tr->handleProgramChange(60, 0); // new preset: preserves CCs
            tr->noteOn(60, 0.85f);

            juce::AudioBuffer<float> out(2, blockSize * 14);
            out.clear();
            juce::AudioBuffer<float> blk(2, blockSize);
            for (int b = 0; b < 14; ++b)
            {
                blk.clear();
                tr->renderNextBlock(blk, 0, blockSize);
                out.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
                out.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
            }
            const float trL = out.getRMSLevel(0, blockSize * 2, blockSize * 12);
            const float trR = out.getRMSLevel(1, blockSize * 2, blockSize * 12);
            EXPECT(trL > 0.005f);
            EXPECT(trL > 1.8f * trR);
        }
    }

    // 2. Quadratic CC7*CC11 swell (CC7=100, CC11=75 vs CC7=127, CC11=127)
    {
        auto bufFull = renderNoteBuffer(stringsPreset, 60, 0.85f, 127, 64, 127, 64, 18);
        const float fullGain = sf2.getChannelVolume();
        auto bufSwell = renderNoteBuffer(stringsPreset, 60, 0.85f, 100, 64, 75, 64, 18);
        const float swellGain = sf2.getChannelVolume();

        const float normProd = (100.0f / 127.0f) * (75.0f / 127.0f);
        const float expectedQuad = normProd * normProd;
        const float expectedQuadDb = 20.0f * std::log10(expectedQuad);
        const float cubicDb = 20.0f * std::log10(normProd * normProd * normProd);

        EXPECT_NEAR(fullGain, 1.0f, 0.02f);
        EXPECT_NEAR(swellGain, expectedQuad, 0.02f);

        const float rmsFull = bufFull.getRMSLevel(0, blockSize * 6, blockSize * 12);
        const float rmsSwell = bufSwell.getRMSLevel(0, blockSize * 6, blockSize * 12);
        EXPECT(rmsFull > 0.01f && rmsSwell > 0.001f);
        const float measuredDb = 20.0f * std::log10(rmsSwell / juce::jmax(1e-7f, rmsFull));
        EXPECT(std::abs(measuredDb - expectedQuadDb) <= 1.0f);
        EXPECT(measuredDb > cubicDb + 4.0f);
    }

    // 3. CC74 Brightness energy lift (> 2 kHz ratio: CC74=100 > CC74=32)
    {
        auto bufDark = renderNoteBuffer(trumpetPreset, 72, 0.85f, 112, 64, 112, 32, 16);
        auto bufBright = renderNoteBuffer(trumpetPreset, 72, 0.85f, 112, 64, 112, 100, 16);

        const double hfDark = computeHighPassEnergyRatio(bufDark, sr, 2000.0);
        const double hfBright = computeHighPassEnergyRatio(bufBright, sr, 2000.0);
        std::cout << "    CC74 >2kHz ratio: dark=" << hfDark << ", bright=" << hfBright
                  << " (lift=" << (hfDark > 1e-9 ? hfBright / hfDark : 0.0) << "x)" << std::endl;
        EXPECT(hfDark > 0.0);
        EXPECT(hfBright > hfDark * 1.15);
    }

    // 4. 64-voice sustained chord stability (zero NaN/Inf, clean finite audio)
    {
        sf2.silenceActiveVoicesPreservingControllers();
        sf2.setActivePreset(stringsPreset);
        sf2.handleMidiControlChange(7, 100);
        sf2.handleMidiControlChange(10, 64);
        sf2.handleMidiControlChange(11, 100);
        sf2.handleMidiControlChange(74, 64);
        for (int i = 0; i < 64; ++i)
            sf2.noteOn(-1, 36 + i, 0.55f);

        juce::AudioBuffer<float> chordBuf(2, blockSize * 10);
        chordBuf.clear();
        juce::AudioBuffer<float> blk(2, blockSize);
        for (int b = 0; b < 10; ++b)
        {
            blk.clear();
            sf2.renderNextBlock(blk, 0, blockSize);
            chordBuf.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
            chordBuf.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
        }

        bool allFinite = true;
        float maxAbs = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* p = chordBuf.getReadPointer(ch);
            for (int i = 0; i < chordBuf.getNumSamples(); ++i)
            {
                if (!std::isfinite(p[i]))
                    allFinite = false;
                maxAbs = juce::jmax(maxAbs, std::abs(p[i]));
            }
        }
        const float chordRms = chordBuf.getRMSLevel(0, blockSize * 2, blockSize * 8);
        EXPECT(allFinite);
        EXPECT(chordRms > 0.01f);
        EXPECT(maxAbs < 50.0f);
        sf2.silenceActiveVoicesPreservingControllers();
    }
}

//==============================================================================
// G21A-03: Mid-Song Master WAV -> Live Mix State Chase (CC10 Pan & Sustained Audio)
//==============================================================================
void runGate21A03_MidSongMasterWavToLiveMixStateChase()
{
    std::cout << "--- G21A-03: Mid-Song Master WAV -> Live Mix State Chase ---" << std::endl;

    const juce::File sf2File = findDefaultGmSoundFontForSlice21();
    EXPECT(sf2File.existsAsFile());
    if (!sf2File.existsAsFile())
        return;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;
    constexpr int tpq = 960;

    // 2-track MIDI: Ch 0 (French Horn, CC10=20 L), Ch 1 (Flute, CC10=108 R), sustained 0..4s
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(tpq);
    {
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        midi.addTrack(tempoSeq);

        juce::MidiMessageSequence leftHorns;
        leftHorns.addEvent(juce::MidiMessage::programChange(1, 60), 0.0);
        leftHorns.addEvent(juce::MidiMessage::controllerEvent(1, 7, 115), 0.0);
        leftHorns.addEvent(juce::MidiMessage::controllerEvent(1, 10, 20), 0.0);
        leftHorns.addEvent(juce::MidiMessage::controllerEvent(1, 11, 110), 0.0);
        leftHorns.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)108), 0.0);
        leftHorns.addEvent(juce::MidiMessage::noteOn(1, 64, (juce::uint8)104), 0.0);
        leftHorns.addEvent(juce::MidiMessage::noteOff(1, 60), tpq * 8.0);
        leftHorns.addEvent(juce::MidiMessage::noteOff(1, 64), tpq * 8.0);
        leftHorns.updateMatchedPairs();
        midi.addTrack(leftHorns);

        juce::MidiMessageSequence rightFlute;
        rightFlute.addEvent(juce::MidiMessage::programChange(2, 73), 0.0);
        rightFlute.addEvent(juce::MidiMessage::controllerEvent(2, 7, 115), 0.0);
        rightFlute.addEvent(juce::MidiMessage::controllerEvent(2, 10, 108), 0.0);
        rightFlute.addEvent(juce::MidiMessage::controllerEvent(2, 11, 110), 0.0);
        rightFlute.addEvent(juce::MidiMessage::noteOn(2, 72, (juce::uint8)108), 0.0);
        rightFlute.addEvent(juce::MidiMessage::noteOff(2, 72), tpq * 8.0);
        rightFlute.updateMatchedPairs();
        midi.addTrack(rightFlute);
    }

    // Create a temporary Master WAV file (3.0 seconds) so AudioEngine starts in Master WAV mode
    const juce::File tmpWav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("apollo_g21a03_master_" + juce::Uuid().toString().substring(0, 8) + ".wav");
    {
        auto masterBuf = makeSineBuffer(2, static_cast<int>(sr * 3.0), 220.0, sr, 0.2f);
        std::unique_ptr<juce::OutputStream> out(tmpWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions()
                .withSampleRate(sr)
                .withNumChannels(2)
                .withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer)
            writer->writeFromAudioSampleBuffer(*masterBuf, 0, masterBuf->getNumSamples());
    }

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.loadMidiData(midi, false);
    if (auto* t0 = engine.getTrack(0))
    {
        EXPECT(t0->loadSF2(sf2File, 60));
        t0->setVolume(1.0f);
    }
    if (auto* t1 = engine.getTrack(1))
    {
        EXPECT(t1->loadSF2(sf2File, 73));
        t1->setVolume(1.0f);
    }

    EXPECT(engine.loadAudioFile(tmpWav));
    engine.setPreferLiveTracksMix(false);
    engine.setPlaybackPosition(1.0);
    engine.play();

    // Render 2 blocks in Master WAV mode at t=1.0s
    juce::AudioBuffer<float> blk(2, blockSize);
    for (int b = 0; b < 2; ++b)
    {
        blk.clear();
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }

    // Switch mid-song from Master WAV -> Live Mix!
    // Leave both tracks unmuted during setPreferLiveTracksMix(true) so state-chase restores both tracks,
    // then isolate Track 0 (CC10=20 L) and verify immediate sustained left-panned audio.
    engine.setPreferLiveTracksMix(true);
    if (auto* t1 = engine.getTrack(1))
        t1->setMute(true);

    juce::AudioBuffer<float> liveLeft(2, blockSize * 12);
    liveLeft.clear();
    for (int b = 0; b < 12; ++b)
    {
        blk.clear();
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
        liveLeft.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
        liveLeft.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
    }
    const float rmsLeftL = liveLeft.getRMSLevel(0, blockSize * 2, blockSize * 10);
    const float rmsLeftR = liveLeft.getRMSLevel(1, blockSize * 2, blockSize * 10);
    std::cout << "    State-chase L track: rmsL=" << rmsLeftL << ", rmsR=" << rmsLeftR << std::endl;
    EXPECT(rmsLeftL > 0.005f);
    EXPECT(rmsLeftL > 1.5f * rmsLeftR);

    // Repeat mid-song switch from Master WAV -> Live Mix and isolate Track 1 (CC10=108 R) cleanly
    engine.setPreferLiveTracksMix(false);
    engine.setPlaybackPosition(1.0);
    if (auto* t0 = engine.getTrack(0))
        t0->setMute(false);
    if (auto* t1 = engine.getTrack(1))
        t1->setMute(false);
    for (int b = 0; b < 2; ++b)
    {
        blk.clear();
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }
    engine.setPreferLiveTracksMix(true);
    if (auto* t0 = engine.getTrack(0))
        t0->setMute(true);

    juce::AudioBuffer<float> liveRight(2, blockSize * 12);
    liveRight.clear();
    for (int b = 0; b < 12; ++b)
    {
        blk.clear();
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
        liveRight.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
        liveRight.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
    }
    const float rmsRightL = liveRight.getRMSLevel(0, blockSize * 2, blockSize * 10);
    const float rmsRightR = liveRight.getRMSLevel(1, blockSize * 2, blockSize * 10);
    std::cout << "    State-chase R track: rmsL=" << rmsRightL << ", rmsR=" << rmsRightR << std::endl;
    EXPECT(rmsRightR > 0.005f);
    EXPECT(rmsRightR > 1.5f * rmsRightL);

    engine.stop();
    tmpWav.deleteFile();
}

//==============================================================================
// G21A-04: Genre-Aware Aux REV Hall Seeding + Non-Dry Tail (> 250 ms) & No Double-Reverb
//==============================================================================
void runGate21A04_GenreAwareAuxReverbSeedingAndNonDryTail()
{
    std::cout << "--- G21A-04: Genre-Aware Aux REV Seeding & Hall Tail ---" << std::endl;

    const auto busParams = mmg::AudioEngine::computeDefaultAuxReverbBusParams("cinematic");
    EXPECT(busParams.roomSize >= 0.75f);
    EXPECT(busParams.damping >= 0.30f && busParams.damping <= 0.55f);

    const float stringsSeed = mmg::AudioEngine::computeDefaultAuxReverbSeed("cinematic", "Strings", 48, 0);
    const float hornsSeed = mmg::AudioEngine::computeDefaultAuxReverbSeed("cinematic", "French Horns", 60, 1);
    const float choirSeed = mmg::AudioEngine::computeDefaultAuxReverbSeed("cinematic", "Choir", 52, 2);
    const float timpaniSeed = mmg::AudioEngine::computeDefaultAuxReverbSeed("cinematic", "Timpani (Drums)", 47, 9);
    const float bassSeed = mmg::AudioEngine::computeDefaultAuxReverbSeed("cinematic", "Contrabass", 43, 3);

    EXPECT(stringsSeed >= 0.24f && stringsSeed <= 0.35f);
    EXPECT(hornsSeed >= 0.24f && hornsSeed <= 0.35f);
    EXPECT(choirSeed >= 0.24f && choirSeed <= 0.35f);
    EXPECT_NEAR(timpaniSeed, 0.15f, 0.02f);
    EXPECT(bassSeed <= 0.08f);

    const juce::File sf2File = findDefaultGmSoundFontForSlice21();
    EXPECT(sf2File.existsAsFile());
    if (!sf2File.existsAsFile())
        return;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;
    constexpr int tpq = 960;

    // Short staccato orchestral brass burst (0..0.25s) followed by 1.25s tail window
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(tpq);
    {
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        midi.addTrack(tempoSeq);

        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::programChange(1, 61), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 7, 120), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 11, 120), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)115), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 67, (juce::uint8)112), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), tpq * 0.5); // 0.25 s
        seq.addEvent(juce::MidiMessage::noteOff(1, 67), tpq * 0.5);
        // Keep MIDI timeline alive to 1.5s with a silent CC event so transport stays active
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 64, 0), tpq * 3.0);
        seq.updateMatchedPairs();
        midi.addTrack(seq);
    }

    auto renderWithAux = [&](float sendA, bool muteAuxReturnA, float& outMaxAuxMeter) {
        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        eng.loadMidiData(midi, false);
        eng.setPreferLiveTracksMix(true);
        eng.setAuxReverbSize(busParams.roomSize);
        eng.setAuxReverbDamping(busParams.damping);
        eng.setAuxReturnLevel(0, 1.0f);
        eng.setAuxReturnMuted(0, muteAuxReturnA);
        if (auto* t0 = eng.getTrack(0))
        {
            EXPECT(t0->loadSF2(sf2File, 61));
            t0->setVolume(1.0f);
            t0->setAuxSendLevel(0, sendA);
        }
        eng.play();

        const int totalBlocks = static_cast<int>(std::ceil((1.5 * sr) / blockSize));
        juce::AudioBuffer<float> rec(2, totalBlocks * blockSize);
        rec.clear();
        juce::AudioBuffer<float> blk(2, blockSize);
        outMaxAuxMeter = 0.0f;

        for (int b = 0; b < totalBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            rec.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
            rec.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
            const auto auxLvl = eng.getAuxReturnStereoLevels(0);
            outMaxAuxMeter = juce::jmax(outMaxAuxMeter, juce::jmax(auxLvl.peakL, auxLvl.peakR));
        }
        eng.stop();
        return rec;
    };

    float wetAuxMeter = 0.0f;
    auto wetBuf = renderWithAux(hornsSeed, false, wetAuxMeter);
    EXPECT(wetAuxMeter > 0.005f);

    // Measure reverb tail energy well past 250 ms after note-off (0.25s + 0.35s = 0.60s .. 1.10s)
    const int tailStart = static_cast<int>(0.60 * sr);
    const int tailLen = static_cast<int>(0.50 * sr);
    const float wetTailRms = wetBuf.getRMSLevel(0, tailStart, tailLen);
    EXPECT(wetTailRms > 0.002f);

    // Verify liveMixRoomReverb is bypassed when sendA > 0 (muting Aux Return A leaves pure dry SF2 with much lower tail)
    float mutedAuxMeter = 0.0f;
    auto bypassedBuf = renderWithAux(hornsSeed, true, mutedAuxMeter);
    const float bypassedTailRms = bypassedBuf.getRMSLevel(0, tailStart, tailLen);
    EXPECT(wetTailRms > bypassedTailRms * 3.0f);
}

//==============================================================================
// G21A-05: Manual Synth Override Zero-Regression (studio:* / analog:*)
//==============================================================================
void runGate21A05_ManualSynthOverrideZeroRegression()
{
    std::cout << "--- G21A-05: Manual Synth Override Zero-Regression ---" << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;
    const char* presets[] = {
        "studio:section_brass_horns",
        "studio:warm_string_ensemble",
        "analog:gfunk_whine_lead"
    };

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    for (int i = 0; i < 3; ++i)
    {
        while (engine.getNumTracks() <= i)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        const juce::String presetId(presets[i]);
        EXPECT(engine.loadTrackInstrument(i, presetId));
        EXPECT(engine.isTrackUsingApolloAnalog(i));
        EXPECT(engine.getTrackInstrumentId(i) == presetId);

        auto* tr = engine.getTrack(i);
        EXPECT(tr != nullptr);
        if (tr != nullptr)
        {
            tr->setVolume(1.0f);
            tr->noteOn(60 + i * 2, 0.85f);
            juce::AudioBuffer<float> buf(2, blockSize * 10);
            buf.clear();
            juce::AudioBuffer<float> blk(2, blockSize);
            for (int b = 0; b < 10; ++b)
            {
                blk.clear();
                tr->renderNextBlock(blk, 0, blockSize);
                buf.copyFrom(0, b * blockSize, blk, 0, 0, blockSize);
                buf.copyFrom(1, b * blockSize, blk, 1, 0, blockSize);
            }
            tr->noteOff(60 + i * 2);

            bool allFinite = true;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* p = buf.getReadPointer(ch);
                for (int s = 0; s < buf.getNumSamples(); ++s)
                    if (!std::isfinite(p[s]))
                        allFinite = false;
            }
            EXPECT(allFinite);
            EXPECT(buf.getRMSLevel(0, blockSize, blockSize * 8) > 0.005f);
        }
    }
}

//==============================================================================
// G21B-01: MasterChannelStrip Peak Hold & Clip Reset + Zero-Overlap at 1000x300
//==============================================================================
void runGate21B01_MasterChannelStripPeakAndClipReset()
{
    std::cout << "--- G21B-01: MasterChannelStrip Peak Hold & Clip Reset ---" << std::endl;

    UI::MasterChannelStrip master;
    master.setBounds(0, 0, 88, 300);

    // 1. Non-clipped peak at -14.5 dB -> displays "-14.5 dB", not clipped
    const float linMinus14_5 = UI::MixerFaderLaw::dbToLinear(-14.5f);
    master.updateStereoLevels(linMinus14_5 * 0.5f, linMinus14_5 * 0.5f, linMinus14_5, linMinus14_5);
    EXPECT(master.getDisplayedPeakDbLabel() == "-14.5 dB");
    EXPECT(!master.isClipped());
    EXPECT(master.getLevelMeter().getMaxPeakHoldLinear() > 0.18f);

    // Clicking reset clears peak readout to "-inf" and zeroes LevelMeter peak hold
    master.triggerClipResetClickForTest();
    EXPECT(master.getDisplayedPeakDbLabel() == "-inf");
    EXPECT_NEAR(master.getLevelMeter().getMaxPeakHoldLinear(), 0.0f, 1e-6);
    EXPECT(!master.isClipped());

    // 2. Clipped peak at 1.05f -> clipped latch active, positive dB badge
    master.updateStereoLevels(0.75f, 0.72f, 1.05f, 0.92f);
    EXPECT(master.isClipped());
    EXPECT(master.getDisplayedPeakDbLabel().contains("CLIP"));
    EXPECT(master.getDisplayedPeakDbLabel().contains("+"));

    // Clicking reset clears BOTH clip latch AND peak hold readout to "-inf"
    master.triggerClipResetClickForTest();
    EXPECT(!master.isClipped());
    EXPECT(master.getDisplayedPeakDbLabel() == "-inf");
    EXPECT_NEAR(master.getLevelMeter().getMaxPeakHoldLinear(), 0.0f, 1e-6);

    // 3. Zero-overlap verification at 1000x300 inside MixerComponent
    Project::ProjectState state;
    state.newProject();
    state.getMixerNode().removeAllChildren(nullptr);
    state.addMidiTrack("Strings", "gm_program:48");
    state.addMidiTrack("Brass", "gm_program:61");

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    UI::MixerComponent mixer;
    mixer.bindToProject(state);
    mixer.setAudioEngine(&engine);
    mixer.setBounds(0, 0, 1000, 300);

    auto* mStrip = mixer.getMasterStrip();
    auto* retA = mixer.getReturnStrip(0);
    auto* retB = mixer.getReturnStrip(1);
    EXPECT(mStrip != nullptr && retA != nullptr && retB != nullptr);
    if (mStrip && retA && retB)
    {
        EXPECT(!mStrip->getBounds().isEmpty());
        EXPECT(!retA->getBounds().intersects(retB->getBounds()));
        EXPECT(!retB->getBounds().intersects(mStrip->getBounds()));
        EXPECT(mStrip->getRight() <= 1000 && mStrip->getBottom() <= 300);
        // Internal MasterChannelStrip child controls zero-overlap
        EXPECT(!mStrip->getVolumeSlider().getBounds().intersects(mStrip->getLevelMeter().getBounds()));
        EXPECT(!mStrip->getMuteButton().getBounds().intersects(mStrip->getVolumeSlider().getBounds()));
    }
}

//==============================================================================
// G21.1-A2: 6-Track Symphony Aux Send A Reverb Headroom (Live & Offline < 0.95f)
//==============================================================================
void runGate211A2_SixTrackSymphonyAuxReverbHeadroom()
{
    std::cout << "--- G21.1-A2: 6-Track Symphony Aux REV Headroom (Live & Offline) ---" << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;
    constexpr int tpq = 960;

    // 6 simultaneous sustained symphony tracks (Strings, Choir, Cello, French Horn, Flute, Timpani)
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(tpq);
    {
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        midi.addTrack(tempoSeq);

        const int midiChannels[6] = { 1, 2, 3, 4, 5, 6 };
        const int notes[6]        = { 64, 67, 48, 60, 76, 43 };
        for (int t = 0; t < 6; ++t)
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(midiChannels[t], notes[t], (juce::uint8)112), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(midiChannels[t], notes[t] + 7, (juce::uint8)104), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(midiChannels[t], notes[t]), tpq * 3.0);
            seq.addEvent(juce::MidiMessage::noteOff(midiChannels[t], notes[t] + 7), tpq * 3.0);
            seq.updateMatchedPairs();
            midi.addTrack(seq);
        }
    }

    auto configureSixTrackEngine = [&](mmg::AudioEngine& eng, float sendLevel) {
        eng.prepareToPlay(blockSize, sr);
        eng.loadMidiData(midi, false);
        eng.setPreferLiveTracksMix(true);
        const auto busParams = mmg::AudioEngine::computeDefaultAuxReverbBusParams("cinematic");
        eng.setAuxReverbSize(busParams.roomSize);
        eng.setAuxReverbDamping(busParams.damping);
        eng.setAuxReturnLevel(0, 1.0f);
        eng.setAuxReturnMuted(0, false);

        for (int t = 0; t < 6; ++t)
        {
            while (eng.getNumTracks() <= t)
                eng.addTrack("Symphony " + juce::String(eng.getNumTracks() + 1));
            eng.loadTrackInstrument(t, "");
            eng.setTrackDefaultSynthWaveform(t, mmg::AudioEngine::DefaultSynthWaveform::Sine);
            eng.setTrackDefaultSynthParam(t, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
            eng.setTrackDefaultSynthParam(t, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
            if (auto* tr = eng.getTrack(t))
            {
                tr->setVolume(0.85f);
                tr->setAuxSendLevel(0, sendLevel);
            }
        }
    };

    // 1. Real-time processAudioBlock with sendA = 0.25f across 6 symphony tracks
    {
        mmg::AudioEngine eng;
        configureSixTrackEngine(eng, 0.25f);
        eng.play();

        juce::AudioBuffer<float> blk(2, blockSize);
        float maxAuxPeak = 0.0f;
        const int totalBlocks = static_cast<int>(std::ceil((1.4 * sr) / blockSize));
        for (int b = 0; b < totalBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const auto auxLvl = eng.getAuxReturnStereoLevels(0);
            maxAuxPeak = juce::jmax(maxAuxPeak, juce::jmax(auxLvl.peakL, auxLvl.peakR));
        }
        eng.stop();

        std::cout << "    G21.1-A2 Live 6-track sendA=0.25 RET A peak=" << maxAuxPeak << std::endl;
        EXPECT(maxAuxPeak > 0.01f);
        EXPECT(maxAuxPeak < 0.95f);
    }

    // 2. Real-time stress with sendA = 1.0f across all 6 tracks -> soft ceiling still < 0.95f
    {
        mmg::AudioEngine eng;
        configureSixTrackEngine(eng, 1.0f);
        eng.play();

        juce::AudioBuffer<float> blk(2, blockSize);
        float maxStressPeak = 0.0f;
        const int totalBlocks = static_cast<int>(std::ceil((1.2 * sr) / blockSize));
        for (int b = 0; b < totalBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const auto auxLvl = eng.getAuxReturnStereoLevels(0);
            maxStressPeak = juce::jmax(maxStressPeak, juce::jmax(auxLvl.peakL, auxLvl.peakR));
        }
        eng.stop();

        std::cout << "    G21.1-A2 Stress 6-track sendA=1.00 RET A peak=" << maxStressPeak << std::endl;
        EXPECT(maxStressPeak > 0.05f);
        EXPECT(maxStressPeak < 0.95f);
    }

    // 3. Offline renderToWavFile parity with sendA = 0.25f (compare wet-only contribution by muting dry tracks post-send?
    //    No, compare offline render with Return A unmuted vs muted -> wet delta audible and strictly < 0.95f)
    {
        mmg::AudioEngine engWet;
        configureSixTrackEngine(engWet, 0.25f);
        mmg::AudioEngine engDry;
        configureSixTrackEngine(engDry, 0.25f);
        engDry.setAuxReturnMuted(0, true);

        const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
        const auto wetWav = tmpDir.getChildFile("apollo_g211a2_wet_" + juce::Uuid().toString().substring(0, 8) + ".wav");
        const auto dryWav = tmpDir.getChildFile("apollo_g211a2_dry_" + juce::Uuid().toString().substring(0, 8) + ".wav");

        EXPECT(engWet.renderToWavFile(wetWav, sr, 24));
        EXPECT(engDry.renderToWavFile(dryWav, sr, 24));

        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> wetReader(fm.createReaderFor(wetWav));
        std::unique_ptr<juce::AudioFormatReader> dryReader(fm.createReaderFor(dryWav));
        EXPECT(wetReader != nullptr && dryReader != nullptr);
        if (wetReader && dryReader)
        {
            const int n = static_cast<int>(juce::jmin(wetReader->lengthInSamples, dryReader->lengthInSamples));
            EXPECT(n > static_cast<int>(sr * 0.5));
            juce::AudioBuffer<float> wetBuf(2, n), dryBuf(2, n);
            wetReader->read(&wetBuf, 0, n, 0, true, true);
            dryReader->read(&dryBuf, 0, n, 0, true, true);

            float maxWetDiffPeak = 0.0f;
            float maxOfflinePeak = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* wp = wetBuf.getReadPointer(ch);
                const float* dp = dryBuf.getReadPointer(ch);
                for (int i = 0; i < n; ++i)
                {
                    maxOfflinePeak = juce::jmax(maxOfflinePeak, std::abs(wp[i]));
                    maxWetDiffPeak = juce::jmax(maxWetDiffPeak, std::abs(wp[i] - dp[i]));
                }
            }
            std::cout << "    G21.1-A2 Offline wetDiffPeak=" << maxWetDiffPeak
                      << ", totalPeak=" << maxOfflinePeak << std::endl;
            EXPECT(maxWetDiffPeak > 0.01f);
            EXPECT(maxWetDiffPeak < 0.95f);
            EXPECT(maxOfflinePeak < 0.98f);
        }

        wetWav.deleteFile();
        dryWav.deleteFile();
    }
}

//==============================================================================
// G21.1-B1: Immediate Mixer Hydration, Master WAV Mode Dimming & Zero Stale Meters
//==============================================================================
void runGate211B1_ImmediateMixerHydrationAndMasterWavModeSync()
{
    std::cout << "--- G21.1-B1: Immediate Mixer Hydration & Master WAV Mode Sync ---" << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;

    Project::ProjectState state;
    state.newProject();
    state.getMixerNode().removeAllChildren(nullptr);
    state.addMidiTrack("Strings", "gm_program:48");
    state.addMidiTrack("Brass", "gm_program:60");
    state.addMidiTrack("Flute", "gm_program:73");
    state.addMidiTrack("Timpani (Drums)", "gm_program:47");
    auto audioTrackNode = state.addAudioTrack("Vocal Stem");
    EXPECT(audioTrackNode.isValid());

    // Prepare MIDI + Master WAV on AudioEngine
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);
    {
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        midi.addTrack(tempoSeq);

        for (int ch = 1; ch <= 4; ++ch)
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(ch, 60 + ch * 2, (juce::uint8)110), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(ch, 60 + ch * 2), 960 * 4.0);
            seq.updateMatchedPairs();
            midi.addTrack(seq);
        }
    }

    const auto tmpWav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("apollo_g211b1_master_" + juce::Uuid().toString().substring(0, 8) + ".wav");
    {
        auto masterBuf = makeSineBuffer(2, static_cast<int>(sr * 2.0), 330.0, sr, 0.35f);
        std::unique_ptr<juce::OutputStream> out(tmpWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions()
                .withSampleRate(sr)
                .withNumChannels(2)
                .withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer)
            writer->writeFromAudioSampleBuffer(*masterBuf, 0, masterBuf->getNumSamples());
    }

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.loadMidiData(midi, false);
    for (int t = 0; t < 4; ++t)
    {
        engine.loadTrackInstrument(t, "");
        engine.setTrackDefaultSynthWaveform(t, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        if (auto* tr = engine.getTrack(t))
        {
            tr->setVolume(0.9f);
            tr->setAuxSendLevel(0, 0.25f);
        }
    }
    EXPECT(engine.loadAudioFile(tmpWav));

    // 1. Immediate hydration via syncTracksFromProjectNow() (zero timer wait)
    UI::MixerComponent mixer;
    mixer.bindToProject(state);
    mixer.setAudioEngine(&engine);
    mixer.setBounds(0, 0, 1000, 300);
    mixer.syncTracksFromProjectNow();
    EXPECT(mixer.getTrackStripCount() == 5);

    // 2. Master WAV mode: dims MIDI strips, keeps Audio/Aux/Master active, shows button & notice
    mixer.setMasterWavPlaybackMode(true, true);
    EXPECT(mixer.isMasterWavPlaybackMode());
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Master WAV (Ref)");
    EXPECT(mixer.getMasterWavModeButton().isEnabled());
    EXPECT(mixer.getHeaderNoticeText().containsIgnoreCase("Master WAV"));

    for (int i = 0; i < 4; ++i)
    {
        auto* strip = mixer.getTrackStrip(i);
        EXPECT(strip != nullptr);
        if (strip)
            EXPECT(strip->isMasterWavBypassed());
    }
    if (auto* audioStrip = mixer.getTrackStrip(4))
        EXPECT(!audioStrip->isMasterWavBypassed());
    if (auto* retA = mixer.getReturnStrip(0))
        EXPECT(!retA->isMasterWavBypassed());
    if (auto* retB = mixer.getReturnStrip(1))
        EXPECT(!retB->isMasterWavBypassed());

    // 3. Render Live Mix blocks so MIDI track meters become hot, then flip to Master WAV ->
    //    AudioEngine::setPreferLiveTracksMix(false) zeros track meters via Track::resetMeters(),
    //    and MixerComponent::pollMeters() drives MIDI strip meters to 0.0f while Master WAV plays!
    engine.setPreferLiveTracksMix(true);
    mixer.setMasterWavPlaybackMode(false, true);
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Live Mix");
    engine.play();

    juce::AudioBuffer<float> blk(2, blockSize);
    for (int b = 0; b < 8; ++b)
    {
        blk.clear();
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }
    bool anyHotMidiMeter = false;
    for (int t = 0; t < 4; ++t)
    {
        if (auto* tr = engine.getTrack(t))
        {
            const auto lvl = tr->getStereoLevels();
            if (lvl.rmsL > 0.005f || lvl.peakL > 0.005f)
                anyHotMidiMeter = true;
        }
    }
    EXPECT(anyHotMidiMeter);
    mixer.triggerMeterPollForTest();

    // Flip Live Mix -> Master WAV
    engine.setPreferLiveTracksMix(false);
    EXPECT(engine.isUsingAudioFilePlayback());
    for (int t = 0; t < 4; ++t)
    {
        if (auto* tr = engine.getTrack(t))
        {
            const auto lvl = tr->getStereoLevels();
            EXPECT_NEAR(lvl.rmsL, 0.0f, 1e-6);
            EXPECT_NEAR(lvl.rmsR, 0.0f, 1e-6);
            EXPECT_NEAR(lvl.peakL, 0.0f, 1e-6);
            EXPECT_NEAR(lvl.peakR, 0.0f, 1e-6);
        }
    }
    const auto retALvl = engine.getAuxReturnStereoLevels(0);
    EXPECT_NEAR(retALvl.rmsL, 0.0f, 1e-6);
    EXPECT_NEAR(retALvl.peakL, 0.0f, 1e-6);

    // Render Master WAV block & step meter polls so MIDI strip bars decay cleanly to 0.0f while Master stays live
    for (int b = 0; b < 4; ++b)
    {
        blk.clear();
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.processAudioBlock(nullptr, 0, info);
    }
    for (int step = 0; step < 90; ++step)
        mixer.triggerMeterPollForTest(1.0f / 30.0f);

    for (int i = 0; i < 4; ++i)
    {
        if (auto* strip = mixer.getTrackStrip(i))
        {
            EXPECT(strip->getLevelMeter().getDisplayedRmsL() < 0.002f);
            EXPECT(strip->getLevelMeter().getDisplayedRmsR() < 0.002f);
        }
    }
    if (auto* mStrip = mixer.getMasterStrip())
        EXPECT(mStrip->getLevelMeter().getDisplayedRmsL() > 0.05f);

    engine.stop();
    tmpWav.deleteFile();
}

//==============================================================================
// G21.1-B2: MasterChannelStrip Reset Feedback Latch, Clip Override & Meter Click
//==============================================================================
void runGate211B2_MasterStripResetFeedbackAndMeterClick()
{
    std::cout << "--- G21.1-B2: MasterChannelStrip Reset Latch & Meter Click ---" << std::endl;

    UI::MasterChannelStrip master;
    master.setBounds(0, 0, 88, 300);

    // 1. Feed continuous 0.5f (-6.0 dB) signal -> latched peak holds across silence
    master.updateStereoLevels(0.35f, 0.35f, 0.50f, 0.50f);
    EXPECT(!master.isClipped());
    EXPECT(master.getDisplayedPeakDbLabel() == "-6.0 dB");

    for (int i = 0; i < 60; ++i)
    {
        master.updateStereoLevels(0.0f, 0.0f, 0.0f, 0.0f);
        master.stepMeterBallistics(1.0f / 30.0f);
    }
    // Latched peak badge STILL holds "-6.0 dB" even after meter bar decayed
    EXPECT(master.getDisplayedPeakDbLabel() == "-6.0 dB");

    // 2. clearClip() latches "-inf" + isResetFeedbackActive() == true across continuous 0.5f audio during 0.25 s window
    master.clearClip();
    EXPECT(master.isResetFeedbackActive());
    EXPECT(master.getDisplayedPeakDbLabel() == "-inf");

    for (int tick = 0; tick < 5; ++tick) // 5 * (1/30) = 0.167 s < 0.25 s
    {
        master.updateStereoLevels(0.35f, 0.35f, 0.50f, 0.50f);
        master.stepMeterBallistics(1.0f / 30.0f);
        EXPECT(master.isResetFeedbackActive());
        EXPECT(master.getDisplayedPeakDbLabel() == "-inf");
    }

    // 3. Once 0.25 s window elapses, continuous 0.5f audio updates badge normally
    for (int tick = 0; tick < 5; ++tick) // +0.167 s -> total 0.333 s > 0.25 s
    {
        master.stepMeterBallistics(1.0f / 30.0f);
        master.updateStereoLevels(0.35f, 0.35f, 0.50f, 0.50f);
    }
    EXPECT(!master.isResetFeedbackActive());
    EXPECT(master.getDisplayedPeakDbLabel() == "-6.0 dB");

    // 4. Real clip (>= 1.0f) overrides immediately DURING the 0.25 s reset window
    master.clearClip();
    EXPECT(master.isResetFeedbackActive());
    EXPECT(master.getDisplayedPeakDbLabel() == "-inf");
    master.updateStereoLevels(0.80f, 0.80f, 1.06f, 0.95f);
    EXPECT(master.isClipped());
    EXPECT(!master.isResetFeedbackActive());
    EXPECT(master.getDisplayedPeakDbLabel().contains("CLIP"));
    EXPECT(master.getDisplayedPeakDbLabel().contains("+"));

    // 5. LevelMeter::mouseDown() triggers onClipCleared even after bar peak has decayed to 0.0f
    master.clearClip();
    for (int i = 0; i < 12; ++i)
        master.stepMeterBallistics(1.0f / 30.0f);
    master.updateStereoLevels(0.35f, 0.35f, 0.50f, 0.50f);
    EXPECT(master.getDisplayedPeakDbLabel() == "-6.0 dB");
    // Decay bar peak completely to 0.0f while MasterChannelStrip still latches "-6.0 dB"
    for (int i = 0; i < 180; ++i)
    {
        master.updateStereoLevels(0.0f, 0.0f, 0.0f, 0.0f);
        master.stepMeterBallistics(1.0f / 30.0f);
    }
    EXPECT(master.getLevelMeter().getMaxPeakHoldLinear() <= 0.001f);
    EXPECT(master.getDisplayedPeakDbLabel() == "-6.0 dB");

    int meterClearCount = 0;
    auto prevCallback = master.getLevelMeter().onClipCleared;
    master.getLevelMeter().onClipCleared = [&]() {
        ++meterClearCount;
        if (prevCallback)
            prevCallback();
    };
    const auto* mouseSource = juce::Desktop::getInstance().getMouseSource(0);
    EXPECT(mouseSource != nullptr);
    if (mouseSource != nullptr)
    {
        juce::MouseEvent syntheticClick(*mouseSource,
                                        juce::Point<float>(10.0f, 10.0f),
                                        juce::ModifierKeys::leftButtonModifier,
                                        0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                        &master.getLevelMeter(),
                                        &master.getLevelMeter(),
                                        juce::Time::getCurrentTime(),
                                        juce::Point<float>(10.0f, 10.0f),
                                        juce::Time::getCurrentTime(),
                                        1,
                                        false);
        master.getLevelMeter().mouseDown(syntheticClick);
    }
    EXPECT(meterClearCount == 1);
    EXPECT(master.getDisplayedPeakDbLabel() == "-inf");
    EXPECT(master.isResetFeedbackActive());
}

//==============================================================================
// G22.2-A3: Live Mix / Master WAV SSOT Sync Gate (TrackHeader + Mixer + Hidden Pill + Unload)
//==============================================================================
void runGate222A3_LiveMixMasterWavSsotSyncGate()
{
    std::cout << "--- G22.2-A3: Live Mix / Master WAV SSOT Sync Gate ---" << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;

    const juce::File tmpWav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("apollo_g222_a3_master_" + juce::Uuid().toString().substring(0, 8) + ".wav");
    {
        juce::AudioBuffer<float> buf(2, 44100);
        constexpr double kTwoPi = 2.0 * juce::MathConstants<double>::pi;
        for (int i = 0; i < 44100; ++i)
        {
            const float s = 0.5f * static_cast<float>(std::sin(kTwoPi * 220.0 * static_cast<double>(i) / sr));
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os(tmpWav.createOutputStream());
        EXPECT(os != nullptr);
        auto writer = wav.createWriterFor(
            os,
            juce::AudioFormatWriterOptions().withSampleRate(sr).withNumChannels(2).withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer != nullptr)
            writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }

    Project::ProjectState project;
    project.newProject();
    project.getMixerNode().removeAllChildren(nullptr);
    project.addMidiTrack("Drums", "studio:gm_808_drum_kit", false);
    project.addMidiTrack("Keys", "studio:rhodes_mk1", false);
    auto audioNode = project.addAudioTrack("Neural Brass", 0, false);
    EXPECT(audioNode.isValid());
    const int audioTrackIdx = (int)audioNode.getProperty(Project::IDs::index, -1);
    const int audioTrackId = (int)audioNode.getProperty(Project::IDs::audioTrackId, -1);
    EXPECT(audioTrackIdx == 2 && audioTrackId > 0);
    project.addNote(60, 0.0, 2.0, 100, 1);

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.loadMidiData(project.exportCompedMidiFile(), false);
    engine.getAudioTrackEngine().addTrack("Neural Brass", audioTrackId);
    EXPECT(engine.loadAudioFile(tmpWav));
    EXPECT(engine.hasAudioFileLoaded() && engine.hasMidiLoaded());

    UI::TrackListComponent trackList;
    trackList.setBounds(0, 0, 248, 360);
    trackList.bindToProject(project);

    UI::MixerComponent mixer;
    mixer.setBounds(0, 0, 900, 320);
    mixer.setAudioEngine(&engine);
    mixer.bindToProject(project);
    mixer.setVisible(true);

    bool suppressAutoLiveMixSwitch = false;
    auto setPlaybackMixMode = [&](bool preferLiveMix) {
        engine.setPreferLiveTracksMix(preferLiveMix);
        project.setPreferLiveMix(preferLiveMix);
        const bool isMasterWav = engine.isUsingAudioFilePlayback();
        const bool canToggle = engine.hasAudioFileLoaded() && engine.hasMidiLoaded();
        trackList.setMasterWavPlaybackMode(isMasterWav);
        mixer.setMasterWavPlaybackMode(isMasterWav, canToggle);
    };

    struct SsotProjectRouter : public juce::ValueTree::Listener
    {
        mmg::AudioEngine& eng;
        bool& suppressSwitch;
        std::function<void(bool)> onSwitch;

        SsotProjectRouter(mmg::AudioEngine& e, bool& s, std::function<void(bool)> cb)
            : eng(e), suppressSwitch(s), onSwitch(std::move(cb)) {}

        void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override
        {
            if (!tree.hasType(Project::IDs::TRACK))
                return;
            if (Project::ProjectState::isAudioTrack(tree))
            {
                const int id = (int)tree.getProperty(Project::IDs::audioTrackId, -1);
                if (id > 0)
                {
                    auto& ate = eng.getAudioTrackEngine();
                    if (property == Project::IDs::volume) ate.setTrackVolume(id, (float)(double)tree.getProperty(property));
                    else if (property == Project::IDs::pan) ate.setTrackPan(id, (float)(double)tree.getProperty(property));
                    else if (property == Project::IDs::mute) ate.setTrackMute(id, (bool)tree.getProperty(property));
                    else if (property == Project::IDs::solo) ate.setTrackSolo(id, (bool)tree.getProperty(property));
                    else if (property == Project::IDs::sendA) ate.setTrackAuxSend(id, 0, (float)(double)tree.getProperty(property));
                    else if (property == Project::IDs::sendB) ate.setTrackAuxSend(id, 1, (float)(double)tree.getProperty(property));
                }
                return;
            }
            const bool isMixProp = (property == Project::IDs::volume
                                 || property == Project::IDs::pan
                                 || property == Project::IDs::mute
                                 || property == Project::IDs::solo
                                 || property == Project::IDs::sendA
                                 || property == Project::IDs::sendB);
            if (isMixProp && !suppressSwitch && eng.isUsingAudioFilePlayback() && eng.hasMidiLoaded())
                onSwitch(true);
        }
    } router(engine, suppressAutoLiveMixSwitch, setPlaybackMixMode);

    project.addStateListener(&router);
    mixer.onPlaybackModeToggled = setPlaybackMixMode;

    // 1. Master WAV mode: MIDI TrackHeaders & ChannelStrips bypassed; Audio TrackHeader & ChannelStrip NEVER bypassed!
    setPlaybackMixMode(false);
    EXPECT(engine.isUsingAudioFilePlayback());
    EXPECT(!project.getPreferLiveMix());
    EXPECT(mixer.isMasterWavPlaybackMode());
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Master WAV (Ref)");

    auto* midiHdr0 = trackList.getTrackHeader(0);
    auto* midiHdr1 = trackList.getTrackHeader(1);
    auto* audioHdr = trackList.getTrackHeader(2);
    EXPECT(midiHdr0 != nullptr && midiHdr1 != nullptr && audioHdr != nullptr);
    if (midiHdr0 != nullptr) EXPECT(midiHdr0->isMasterWavBypassed());
    if (midiHdr1 != nullptr) EXPECT(midiHdr1->isMasterWavBypassed());
    if (audioHdr != nullptr) EXPECT(!audioHdr->isMasterWavBypassed());

    if (auto* strip0 = mixer.getTrackStrip(0)) EXPECT(strip0->isMasterWavBypassed());
    if (auto* strip1 = mixer.getTrackStrip(1)) EXPECT(strip1->isMasterWavBypassed());
    if (auto* strip2 = mixer.getTrackStrip(2)) EXPECT(!strip2->isMasterWavBypassed());

    // Rebinding trackList while Master WAV active preserves Audio non-bypassed & MIDI bypassed
    trackList.bindToProject(project);
    EXPECT(trackList.getTrackHeader(0) != nullptr && trackList.getTrackHeader(0)->isMasterWavBypassed());
    EXPECT(trackList.getTrackHeader(2) != nullptr && !trackList.getTrackHeader(2)->isMasterWavBypassed());

    // 2. Audio Track M/S/Vol/Pan/SendA/SendB keeps Master WAV active & forwards sends to AudioTrackEngine
    project.setTrackMute(audioTrackIdx, true);
    project.setTrackSolo(audioTrackIdx, true);
    project.setTrackVolume(audioTrackIdx, 0.65f);
    project.setTrackPan(audioTrackIdx, -0.35f);
    project.setTrackAuxSend(audioTrackIdx, 0, 0.28f);
    project.setTrackAuxSend(audioTrackIdx, 1, 0.14f);
    EXPECT(engine.isUsingAudioFilePlayback());
    EXPECT(!project.getPreferLiveMix());
    EXPECT(mixer.isMasterWavPlaybackMode());
    EXPECT_NEAR(engine.getAudioTrackEngine().getTrackAuxSend(audioTrackId, 0), 0.28f, 1e-4);
    EXPECT_NEAR(engine.getAudioTrackEngine().getTrackAuxSend(audioTrackId, 1), 0.14f, 1e-4);
    project.setTrackMute(audioTrackIdx, false);
    project.setTrackSolo(audioTrackIdx, false);

    // 3. Synchronous suppressAutoLiveMixSwitch suppresses programmatic hydration ONLY; immediate user M click switches to Live Mix!
    {
        juce::ScopedValueSetter<bool> hydrationGuard(suppressAutoLiveMixSwitch, true);
        project.setTrackVolume(0, 0.72f);
        EXPECT(engine.isUsingAudioFilePlayback());
    }
    // Zero-delay user MIDI Track Mute immediately flips Engine + ProjectState + TrackHeaders + Mixer pill in lockstep
    project.setTrackMute(1, true);
    EXPECT(!engine.isUsingAudioFilePlayback());
    EXPECT(engine.isPreferLiveTracksMix());
    EXPECT(project.getPreferLiveMix());
    EXPECT(!mixer.isMasterWavPlaybackMode());
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Live Mix");
    EXPECT(trackList.getTrackHeader(0) != nullptr && !trackList.getTrackHeader(0)->isMasterWavBypassed());
    EXPECT(mixer.getTrackStrip(0) != nullptr && !mixer.getTrackStrip(0)->isMasterWavBypassed());

    // 4. Hidden Mixer pill click NEVER inverts even after external mode flip while hidden!
    auto clickMixerPillSync = [&]() {
        auto& btn = mixer.getMasterWavModeButton();
        EXPECT(btn.isEnabled());
        if (btn.isEnabled() && btn.onClick)
            btn.onClick();
    };
    mixer.setVisible(false);
    engine.setPreferLiveTracksMix(false); // External flip to Master WAV while Mixer is hidden (cached bool still false)
    EXPECT(engine.isUsingAudioFilePlayback());
    EXPECT(!mixer.isMasterWavPlaybackMode()); // Stale cached bool!

    mixer.setVisible(true); // User re-opens Mixer & clicks pill before 30 Hz timer fires
    clickMixerPillSync(); // Reads live audioEngine->isUsingAudioFilePlayback() -> switches to Live Mix!
    EXPECT(!engine.isUsingAudioFilePlayback());
    EXPECT(engine.isPreferLiveTracksMix());
    EXPECT(project.getPreferLiveMix());
    EXPECT(!mixer.isMasterWavPlaybackMode());
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Live Mix");

    clickMixerPillSync(); // Switches cleanly Live Mix -> Master WAV!
    EXPECT(engine.isUsingAudioFilePlayback());
    EXPECT(!engine.isPreferLiveTracksMix());
    EXPECT(!project.getPreferLiveMix());
    EXPECT(mixer.isMasterWavPlaybackMode());
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Master WAV (Ref)");

    // 5. WAV unload clears Master WAV mode on Mixer via pollMeters (no stale "Master WAV (Ref)" stuck)
    (void)engine.loadAudioFile(juce::File());
    EXPECT(!engine.hasAudioFileLoaded());
    mixer.triggerMeterPollForTest();
    EXPECT(!mixer.isMasterWavPlaybackMode());
    EXPECT(mixer.getMasterWavModeButton().getButtonText() == "Live Mix");
    EXPECT(!mixer.getMasterWavModeButton().isEnabled());
    if (auto* strip0 = mixer.getTrackStrip(0)) EXPECT(!strip0->isMasterWavBypassed());

    project.removeStateListener(&router);
    tmpWav.deleteFile();
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    runGate01_FaderLawAndBackwardCompatibility();
    runGate02_StereoMeteringAndClipLatch();
    runGate03_RealTimeAuxSendsAndReturns();
    runGate04_OfflineRenderParityAndTail();
    runGate05_PersistenceUndoRedoAndLegacyDefaults();
    runGate06_HeadlessMixerComponentIntegration();

    // Slice 21A + 21B Gates
    runGate21A01_GmPreservationPolicy();
    runGate21A02_Sf2QuadraticSwellPanBrightnessAndPolyphony();
    runGate21A03_MidSongMasterWavToLiveMixStateChase();
    runGate21A04_GenreAwareAuxReverbSeedingAndNonDryTail();
    runGate21A05_ManualSynthOverrideZeroRegression();
    runGate21B01_MasterChannelStripPeakAndClipReset();

    // Slice 21.1 Gates
    runGate211A2_SixTrackSymphonyAuxReverbHeadroom();
    runGate211B1_ImmediateMixerHydrationAndMasterWavModeSync();
    runGate211B2_MasterStripResetFeedbackAndMeterClick();

    // Slice 22.2 Gate (G22.2-A3)
    runGate222A3_LiveMixMasterWavSsotSyncGate();

    std::cout << "\n=== ApolloStudioMixerTests Summary: " << gPassed << " passed, " << gFailed << " failed ===" << std::endl;
    return gFailed == 0 ? 0 : 1;
}
