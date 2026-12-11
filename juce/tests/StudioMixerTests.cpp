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

    std::cout << "\n=== ApolloStudioMixerTests Summary: " << gPassed << " passed, " << gFailed << " failed ===" << std::endl;
    return gFailed == 0 ? 0 : 1;
}
