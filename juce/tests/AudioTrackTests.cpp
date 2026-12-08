/*
  ==============================================================================

    AudioTrackTests.cpp

    Comprehensive headless C++ test suite for Audio Tracks Slice A:
    1. AudioTrackEngine clip scheduling, beat-anchored original-pitch/speed
       playback across BPM & playbackRateRatio changes, and sample-rate conversion
    2. Fade-in / fade-out ramps, clip gain, sourceOffset trimming, and clip mute
    3. Input Trim (-24..+24 dB), 2nd-order Butterworth HPF (80 Hz / 120 Hz),
       Phase Invert (Ø), Equal-Power Pan, Mono/Stereo input routing, and
       stopped-transport metering / monitoring modes (Off / Auto / In)
    4. Unified Mute/Solo across MIDI + Audio tracks inside real AudioEngine,
       Master WAV + Audio Track simultaneous layering, directVocalTrackRms,
       Master WAV EOS suppression, and non-destructive audio recording state
    5. Multi-track synthetic live input recording -> 24-bit WAV files +
       automatic round-trip latency compensation + live peak ring snapshots +
       reloaded playback alignment
    6. Audio-thread Metronome Click (accent + sub-beats) & Count-In
    7. Audio-only free-running transport playback (hasPlayableContent /
       getTotalDuration / clock advancement)
    8. ProjectState & AppState .mmg save/load, Undo/Redo CRUD, collectAndCopy(),
       importMidiFile() Audio Track preservation, and exportToMidiFile() skip

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "Audio/AudioTrackEngine.h"
#include "Audio/StemLoudnessAnalyzer.h"
#include "Audio/AudioEngine.h"
#include "Audio/IndependentAudioInput.h"
#include "Audio/Processors/ClipperProcessor.h"
#include "Audio/Processors/CompressorProcessor.h"
#include "Audio/Processors/DelayProcessor.h"
#include "Audio/Processors/LimiterProcessor.h"
#include "Audio/Processors/TransientShaperProcessor.h"
#include "Audio/Processors/MSProcessor.h"
#include "Audio/Processors/MultibandProcessor.h"
#include "Audio/Processors/ReverbProcessor.h"
#include "Project/ProjectState.h"
#include "Application/AppState.h"

#include <atomic>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <thread>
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

std::shared_ptr<juce::AudioBuffer<float>> makeSineBuffer(int numChannels, int numSamples, double freqHz, double sr, float amp = 0.8f)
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

bool writeWavFile(const juce::File& file, const juce::AudioBuffer<float>& buf, double sr, int bits = 24)
{
    file.deleteFile();
    file.getParentDirectory().createDirectory();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (!out || !out->openedOk())
        return false;

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(out.get(), sr, static_cast<unsigned int>(buf.getNumChannels()), bits, {}, 0));
    if (!writer)
        return false;

    out.release();
    return writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
}

// Estimate dominant sine frequency via DFT magnitude comparison at candidate Hz
double dftMagnitudeAtHz(const float* samples, int numSamples, double sr, double freqHz)
{
    double re = 0.0, im = 0.0;
    const double w = juce::MathConstants<double>::twoPi * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
    {
        const double x = samples[i];
        re += x * std::cos(w * i);
        im -= x * std::sin(w * i);
    }
    return std::sqrt(re * re + im * im) / static_cast<double>(juce::jmax(1, numSamples));
}

//==============================================================================
void testClipSchedulingBeatAnchoredOriginalPitchAndSrc()
{
    using namespace mmg;

    const double clipSr = 44100.0;
    const double deviceSr = 48000.0;
    const int blockSize = 480; // 10 ms at 48 kHz

    AudioTrackEngine engine;
    engine.prepareToPlay(deviceSr, blockSize);
    const int tid = engine.addTrack("Lead Vocal");
    engine.setTrackVolume(tid, 1.0f);

    // 0.5s 440 Hz sine clip authored at 44.1 kHz, anchored at beat 2.0
    auto sine44k = makeSineBuffer(2, static_cast<int>(clipSr * 0.5), 440.0, clipSr, 0.8f);
    AudioClipData clip;
    clip.id = "clip_pitch_test";
    clip.name = "VocalTake1";
    clip.startBeats = 2.0;
    clip.recordedBpm = 120.0;
    clip.durationSeconds = 0.5;
    const auto addedId = engine.addClipFromBuffer(tid, clip, sine44k, clipSr);
    EXPECT(addedId == "clip_pitch_test");

    // Helper: render a sequence of blocks at given nativeBpm & playbackRateRatio
    auto renderTimeline = [&](double nativeBpm, double rateRatio, double totalWallSeconds) -> juce::AudioBuffer<float>
    {
        const int totalSamples = static_cast<int>(std::round(totalWallSeconds * deviceSr));
        juce::AudioBuffer<float> full(2, totalSamples);
        full.clear();

        double transportSec = 0.0;
        for (int pos = 0; pos < totalSamples; pos += blockSize)
        {
            const int n = juce::jmin(blockSize, totalSamples - pos);
            AudioTrackEngine::RenderContext ctx;
            ctx.sampleRate = deviceSr;
            ctx.numSamples = n;
            ctx.transportPlaying = true;
            ctx.blockStartSeconds = transportSec;
            ctx.nativeBpm = nativeBpm;
            ctx.playbackRateRatio = rateRatio;

            engine.renderNextBlock(ctx, full, pos);
            transportSec += (static_cast<double>(n) / deviceSr) * rateRatio;
        }
        return full;
    };

    // Case A: Native 120 BPM, ratio 1.0 -> beat 2.0 is at 1.000s wall-clock; plays 1.000s..1.500s
    {
        auto out = renderTimeline(120.0, 1.0, 1.8);
        // Before beat 2.0 (0.0s .. 0.95s): exact silence
        EXPECT(out.getMagnitude(0, 0, static_cast<int>(0.95 * deviceSr)) < 1e-6f);
        // Inside clip (1.05s .. 1.45s): strong 440 Hz tone (SRC 44.1k -> 48k verified!)
        const int winStart = static_cast<int>(1.05 * deviceSr);
        const int winLen = static_cast<int>(0.35 * deviceSr);
        const double mag440 = dftMagnitudeAtHz(out.getReadPointer(0, winStart), winLen, deviceSr, 440.0);
        const double mag660 = dftMagnitudeAtHz(out.getReadPointer(0, winStart), winLen, deviceSr, 660.0);
        EXPECT(mag440 > 0.35);
        EXPECT(mag660 < 0.02);
        // After clip end (1.55s .. 1.75s): exact silence
        EXPECT(out.getMagnitude(0, static_cast<int>(1.55 * deviceSr), static_cast<int>(0.2 * deviceSr)) < 1e-6f);
    }

    // Case B: Speed up live tempo ratio to 1.5x (effective 180 BPM) -> beat 2.0 arrives at 0.6667s wall-clock,
    //         clip MUST trigger beat-anchored at 0.6667s AND play at ORIGINAL 440 Hz pitch (NOT 660 Hz!) for 0.5 real seconds!
    {
        auto out = renderTimeline(120.0, 1.5, 1.5);
        // Before 0.64s: silence
        EXPECT(out.getMagnitude(0, 0, static_cast<int>(0.64 * deviceSr)) < 1e-6f);
        // Inside clip (0.72s .. 1.10s): MUST STILL BE 440 Hz, NOT 660 Hz!
        const int winStart = static_cast<int>(0.72 * deviceSr);
        const int winLen = static_cast<int>(0.35 * deviceSr);
        const double mag440 = dftMagnitudeAtHz(out.getReadPointer(0, winStart), winLen, deviceSr, 440.0);
        const double mag660 = dftMagnitudeAtHz(out.getReadPointer(0, winStart), winLen, deviceSr, 660.0);
        EXPECT(mag440 > 0.35);
        EXPECT(mag660 < 0.02);
        // Clip real duration is still 0.5s -> ends at ~1.1667s; silent by 1.22s!
        EXPECT(out.getMagnitude(0, static_cast<int>(1.22 * deviceSr), static_cast<int>(0.2 * deviceSr)) < 1e-6f);
    }

    // Case C: Clip mute -> exact silence
    clip.muted = true;
    EXPECT(engine.updateClip(tid, clip));
    {
        auto out = renderTimeline(120.0, 1.0, 1.6);
        EXPECT(out.getMagnitude(0, 0, out.getNumSamples()) == 0.0f);
    }
}

//==============================================================================
void testFadeInFadeOutAndClipGain()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int totalSamples = 24000; // 0.5s
    auto dc = std::make_shared<juce::AudioBuffer<float>>(2, totalSamples);
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < totalSamples; ++i)
            dc->setSample(ch, i, 1.0f);

    AudioTrackEngine engine;
    engine.prepareToPlay(sr, 512);
    const int tid = engine.addTrack("FadeTrack");
    engine.setTrackVolume(tid, 1.0f);

    AudioClipData clip;
    clip.id = "fade_clip";
    clip.startBeats = 0.0;
    clip.recordedBpm = 120.0;
    clip.durationSeconds = 0.5;
    clip.gainDb = -6.0206f; // ~0.5 linear
    clip.fadeInSeconds = 0.1;  // 4800 samples
    clip.fadeOutSeconds = 0.1; // 4800 samples
    engine.addClipFromBuffer(tid, clip, dc, sr);

    juce::AudioBuffer<float> out(2, totalSamples);
    out.clear();

    for (int pos = 0; pos < totalSamples; pos += 512)
    {
        const int n = juce::jmin(512, totalSamples - pos);
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = n;
        ctx.transportPlaying = true;
        ctx.blockStartSeconds = static_cast<double>(pos) / sr;
        ctx.nativeBpm = 120.0;
        engine.renderNextBlock(ctx, out, pos);
    }

    // Start of fade-in: 0.0
    EXPECT_NEAR(out.getSample(0, 0), 0.0f, 0.005f);
    // Midpoint of fade-in (0.05s = sample 2400): ~0.25 (0.5 gain * 0.5 ramp)
    EXPECT_NEAR(out.getSample(0, 2400), 0.25f, 0.01f);
    // Plateau (0.25s = sample 12000): ~0.5
    EXPECT_NEAR(out.getSample(0, 12000), 0.5f, 0.005f);
    // Midpoint of fade-out (0.45s = sample 21600): ~0.25
    EXPECT_NEAR(out.getSample(0, 21600), 0.25f, 0.01f);
    // End of fade-out (last sample 23999): near 0.0
    EXPECT(out.getSample(0, 23999) < 0.005f);
}

//==============================================================================
void testInputTrimHpfPhaseInvertEqualPowerPanAndStoppedMetering()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 4800; // 0.1s per block (lets HPF settle cleanly)

    AudioTrackEngine engine;
    engine.prepareToPlay(sr, blockSize);
    const int tid = engine.addTrack("Mic 1");
    engine.setTrackVolume(tid, 1.0f);
    engine.setTrackArmed(tid, true);
    engine.setTrackMonitorMode(tid, AudioMonitorMode::Auto); // Armed + Stopped => live monitoring active!
    engine.setTrackInputChannel(tid, 0, false); // Mono ch 0

    // 1. Stopped transport metering + Input Trim (+6 dB / -6 dB)
    auto in1k = makeSineBuffer(2, blockSize, 1000.0, sr, 0.25f);
    juce::AudioBuffer<float> out(2, blockSize);

    auto renderStopped = [&](const juce::AudioBuffer<float>& inBuf)
    {
        out.clear();
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = blockSize;
        ctx.transportPlaying = false; // STOPPED!
        ctx.inputBuffer = &inBuf;
        ctx.inputStartSample = 0;
        engine.renderNextBlock(ctx, out, 0);
    };

    engine.setTrackInputTrimDb(tid, 0.0f);
    renderStopped(*in1k);
    const auto m0 = engine.getTrackMeters(tid);
    EXPECT_NEAR(m0.inputPeak, 0.25f, 0.01f);
    EXPECT(m0.inputRms > 0.15f);
    EXPECT_NEAR(m0.outputPeak, 0.25f, 0.01f);

    engine.setTrackInputTrimDb(tid, 6.0206f); // +6 dB (~2x)
    renderStopped(*in1k);
    const auto mPlus6 = engine.getTrackMeters(tid);
    EXPECT_NEAR(mPlus6.inputPeak, 0.5f, 0.015f);
    EXPECT_NEAR(mPlus6.outputPeak, 0.5f, 0.015f);

    engine.setTrackInputTrimDb(tid, -6.0206f); // -6 dB (~0.5x)
    renderStopped(*in1k);
    const auto mMinus6 = engine.getTrackMeters(tid);
    EXPECT_NEAR(mMinus6.inputPeak, 0.125f, 0.01f);
    engine.setTrackInputTrimDb(tid, 0.0f);

    // 2. Phase Invert (Ø): normal + inverted sum to exact zero!
    engine.setTrackPhaseInvert(tid, false);
    renderStopped(*in1k);
    juce::AudioBuffer<float> normalCopy(out);

    engine.setTrackPhaseInvert(tid, true);
    renderStopped(*in1k);
    float maxDiff = 0.0f;
    for (int i = 0; i < blockSize; ++i)
        maxDiff = juce::jmax(maxDiff, std::abs(normalCopy.getSample(0, i) + out.getSample(0, i)));
    EXPECT(maxDiff < 1e-5f);
    engine.setTrackPhaseInvert(tid, false);

    // 3. 2nd-order Butterworth HPF (80 Hz and 120 Hz)
    auto inLow25 = makeSineBuffer(2, blockSize, 25.0, sr, 0.5f);
    engine.setTrackHpfMode(tid, AudioHpfMode::Off);
    renderStopped(*inLow25);
    const float lowRmsOff = out.getRMSLevel(0, blockSize / 2, blockSize / 2);

    // Warm up filter for 2 blocks, measure steady-state attenuation
    engine.setTrackHpfMode(tid, AudioHpfMode::Hz80);
    renderStopped(*inLow25);
    renderStopped(*inLow25);
    const float lowRms80 = out.getRMSLevel(0, blockSize / 2, blockSize / 2);
    EXPECT(lowRms80 < lowRmsOff * 0.15f); // > 16 dB attenuation at 25 Hz (2nd-order Butterworth @ 80 Hz ~= -20 dB)

    engine.setTrackHpfMode(tid, AudioHpfMode::Hz120);
    renderStopped(*inLow25);
    renderStopped(*inLow25);
    const float lowRms120 = out.getRMSLevel(0, blockSize / 2, blockSize / 2);
    EXPECT(lowRms120 < lowRms80 * 0.6f); // 120 Hz HPF attenuates 25 Hz even more than 80 Hz HPF

    // 1 kHz vocal band passes transparently through 120 Hz HPF
    renderStopped(*in1k);
    renderStopped(*in1k);
    const float midRms120 = out.getRMSLevel(0, blockSize / 2, blockSize / 2);
    const float expectedMidRms = in1k->getRMSLevel(0, blockSize / 2, blockSize / 2);
    EXPECT_NEAR(midRms120, expectedMidRms, expectedMidRms * 0.05f);
    engine.setTrackHpfMode(tid, AudioHpfMode::Off);

    // 4. Equal-Power Pan (-1.0 hard left, 0.0 center, +1.0 hard right)
    engine.setTrackPan(tid, -1.0f);
    renderStopped(*in1k);
    EXPECT(out.getRMSLevel(0, 0, blockSize) > expectedMidRms * 1.35f); // ~sqrt(2) boost on left
    EXPECT(out.getRMSLevel(1, 0, blockSize) < 1e-5f);                // silent right

    engine.setTrackPan(tid, 1.0f);
    renderStopped(*in1k);
    EXPECT(out.getRMSLevel(0, 0, blockSize) < 1e-5f);
    EXPECT(out.getRMSLevel(1, 0, blockSize) > expectedMidRms * 1.35f);

    engine.setTrackPan(tid, 0.0f);

    // 5. Stereo Input routing (ch 0 -> L, ch 1 -> R independently)
    juce::AudioBuffer<float> stereoIn(2, blockSize);
    stereoIn.clear();
    for (int i = 0; i < blockSize; ++i)
    {
        stereoIn.setSample(0, i, 0.4f);  // ch 0 = +0.4
        stereoIn.setSample(1, i, -0.2f); // ch 1 = -0.2
    }
    engine.setTrackInputChannel(tid, 0, true);
    renderStopped(stereoIn);
    EXPECT_NEAR(out.getSample(0, 100), 0.4f, 1e-4f);
    EXPECT_NEAR(out.getSample(1, 100), -0.2f, 1e-4f);

    // 6. Monitor = Off suppresses output while keeping inputPeak/inputRms active when Armed
    engine.setTrackMonitorMode(tid, AudioMonitorMode::Off);
    renderStopped(stereoIn);
    const auto mMonOff = engine.getTrackMeters(tid);
    EXPECT(mMonOff.inputPeak > 0.35f);
    EXPECT(mMonOff.outputPeak == 0.0f);
    EXPECT(out.getMagnitude(0, 0, blockSize) == 0.0f);
}

//==============================================================================
void testAudioEngineUnifiedSoloMasterWavLayeringAndEosSuppression()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 512;
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_audio_track_test_layering_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    // Write a short 0.25s Master WAV (220 Hz)
    auto wavBuf = makeSineBuffer(2, static_cast<int>(sr * 0.25), 220.0, sr, 0.35f);
    const auto masterWavFile = tempDir.getChildFile("master_ref.wav");
    EXPECT(writeWavFile(masterWavFile, *wavBuf, sr, 24));

    AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(120.0);
    EXPECT(engine.loadAudioFile(masterWavFile));
    EXPECT(engine.isUsingAudioFilePlayback());

    // Add a vocal-tagged Audio Track with a 0.60s 880 Hz clip starting at beat 0
    auto& ate = engine.getAudioTrackEngine();
    const int vocalTrackId = ate.addTrack("Lead Vocal");
    ate.setTrackVolume(vocalTrackId, 1.0f);
    auto vocalBuf = makeSineBuffer(2, static_cast<int>(sr * 0.60), 880.0, sr, 0.35f);
    AudioClipData vocalClip;
    vocalClip.id = "vox_layer";
    vocalClip.startBeats = 0.0;
    vocalClip.recordedBpm = 120.0;
    vocalClip.durationSeconds = 0.60;
    ate.addClipFromBuffer(vocalTrackId, vocalClip, vocalBuf, sr);

    // Total duration MUST extend past Master WAV (0.25s) to cover Audio Clip (0.60s)
    EXPECT_NEAR(engine.getTotalDuration(), 0.60, 0.01);

    // Play and render 0.45s (past Master WAV's 0.25s EOS!)
    engine.play();
    EXPECT(engine.isPlaying());

    juce::AudioBuffer<float> first150ms(2, blockSize * 14);
    first150ms.clear();
    int writePos = 0;
    float vocalRmsDuringWav = 0.0f;

    for (int b = 0; b < 14; ++b)
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        first150ms.copyFrom(0, writePos, blk, 0, 0, blockSize);
        first150ms.copyFrom(1, writePos, blk, 1, 0, blockSize);
        writePos += blockSize;
        vocalRmsDuringWav = juce::jmax(vocalRmsDuringWav, engine.getDirectVocalTrackRms());
    }

    // Both Master WAV (220 Hz) AND Vocal Audio Track (880 Hz) MUST be simultaneously present!
    const double magWav220 = dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 220.0);
    const double magVox880 = dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 880.0);
    EXPECT(magWav220 > 0.10);
    EXPECT(magVox880 > 0.10);
    EXPECT(vocalRmsDuringWav > 0.15f);

    // Advance past Master WAV EOS (to ~0.40s): engine MUST NOT stop, and Vocal Audio Clip keeps playing!
    float rmsAfterWavEnd = 0.0f;
    for (int b = 0; b < 26; ++b)
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        if (b >= 20)
            rmsAfterWavEnd = juce::jmax(rmsAfterWavEnd, blk.getRMSLevel(0, 0, blockSize));
    }
    EXPECT(engine.isPlaying());
    EXPECT(engine.getPlaybackPosition() > 0.35);
    EXPECT(rmsAfterWavEnd > 0.15f);

    // Soloing Vocal Audio Track while Master WAV is playing -> silences Master WAV, keeps Vocal Audio Track!
    engine.stop();
    ate.setTrackSolo(vocalTrackId, true);
    engine.play();
    first150ms.clear();
    writePos = 0;
    for (int b = 0; b < 14; ++b)
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        first150ms.copyFrom(0, writePos, blk, 0, 0, blockSize);
        writePos += blockSize;
    }
    const double soloWav220 = dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 220.0);
    const double soloVox880 = dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 880.0);
    EXPECT(soloWav220 < 0.005);
    EXPECT(soloVox880 > 0.10);
    ate.setTrackSolo(vocalTrackId, false);
    engine.stop();

    // Starting Audio Recording while Master WAV is loaded MUST NOT switch Master WAV to Live MIDI Mix!
    ate.setTrackArmed(vocalTrackId, true);
    EXPECT(!engine.isPreferLiveTracksMix());
    EXPECT(engine.startAudioRecording(tempDir.getChildFile("rec_non_flip")));
    EXPECT(engine.isAudioRecording());
    EXPECT(!engine.isPreferLiveTracksMix());
    EXPECT(engine.isUsingAudioFilePlayback());
    engine.stopAudioRecording(false);
    ate.setTrackArmed(vocalTrackId, false);
    engine.stop();

    // Unified Mute/Solo across MIDI Track + Audio Track in Live MIDI Mix
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
    seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)110), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0 * 2.0);
    midi.addTrack(seq);
    engine.loadMidiData(midi);
    engine.setPreferLiveTracksMix(true);

    // Solo MIDI Track 0 -> Vocal Audio Track MUST be silenced!
    engine.getTrack(0)->setSolo(true);
    engine.play();
    first150ms.clear();
    writePos = 0;
    for (int b = 0; b < 14; ++b)
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        first150ms.copyFrom(0, writePos, blk, 0, 0, blockSize);
        writePos += blockSize;
    }
    EXPECT(dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 880.0) < 0.005);
    EXPECT(first150ms.getRMSLevel(0, 0, first150ms.getNumSamples()) > 0.02f); // MIDI C4 (~261.6 Hz) audible

    // Flip Solo: MIDI Track 0 off, Audio Track on -> MIDI silenced, Vocal 880 Hz audible!
    engine.stop();
    engine.getTrack(0)->setSolo(false);
    ate.setTrackSolo(vocalTrackId, true);
    engine.play();
    first150ms.clear();
    writePos = 0;
    for (int b = 0; b < 14; ++b)
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        first150ms.copyFrom(0, writePos, blk, 0, 0, blockSize);
        writePos += blockSize;
    }
    EXPECT(dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 880.0) > 0.10);
    EXPECT(dftMagnitudeAtHz(first150ms.getReadPointer(0), first150ms.getNumSamples(), sr, 261.63) < 0.005);

    engine.stop();
    tempDir.deleteRecursively();
}

//==============================================================================
void testMultiTrackRecordingLatencyCompensationAndReload()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 512;
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_audio_track_test_rec_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(120.0);
    engine.setSimulatedLatencyForTesting(256, 256); // 512 samples round-trip latency
    EXPECT_NEAR(engine.getRoundTripLatencyMs(), (512.0 / sr) * 1000.0, 0.01);

    auto& ate = engine.getAudioTrackEngine();
    const int monoTid = ate.addTrack("Vocal Mono");
    ate.setTrackInputChannel(monoTid, 0, false);
    ate.setTrackArmed(monoTid, true);
    ate.setTrackMonitorMode(monoTid, AudioMonitorMode::Off);
    ate.setTrackVolume(monoTid, 1.0f);

    const int stereoTid = ate.addTrack("Synth Stereo");
    ate.setTrackInputChannel(stereoTid, 1, true); // ch 1 & 2
    ate.setTrackArmed(stereoTid, true);
    ate.setTrackMonitorMode(stereoTid, AudioMonitorMode::Off);
    ate.setTrackVolume(stereoTid, 1.0f);

    // Start recording at beat 4.0 (2.0s @ 120 BPM)
    engine.setPlaybackPosition(2.0);
    EXPECT(engine.startAudioRecording(tempDir));
    EXPECT(engine.isAudioRecording());

    // Feed 20 blocks (10240 samples):
    //   block 0 (samples 0..511) = silence (pre-latency window!)
    //   blocks 1..19 (samples 512..10239) = crisp 440 Hz on ch0, 880 Hz on ch1, 220 Hz on ch2
    const int numBlocks = 20;
    for (int b = 0; b < numBlocks; ++b)
    {
        juce::AudioBuffer<float> inBuf(3, blockSize);
        inBuf.clear();
        if (b >= 1)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const int globalIdx = (b - 1) * blockSize + i;
                inBuf.setSample(0, i, 0.7f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 440.0 * globalIdx / sr)));
                inBuf.setSample(1, i, 0.6f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 880.0 * globalIdx / sr)));
                inBuf.setSample(2, i, 0.5f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 220.0 * globalIdx / sr)));
            }
        }

        juce::AudioBuffer<float> outBuf(2, blockSize);
        juce::AudioSourceChannelInfo outInfo(&outBuf, 0, blockSize);
        engine.processAudioBlock(&inBuf, 0, outInfo);
    }

    // Verify live waveform peak ring snapshots exist mid-recording!
    auto liveSnaps = ate.getLiveRecordingSnapshots();
    EXPECT(liveSnaps.size() == 2);
    if (liveSnaps.size() == 2)
    {
        EXPECT(liveSnaps[0].peakEnvelope.size() >= 4);
        EXPECT(liveSnaps[0].durationSeconds > 0.15);
    }

    // Finish recording & auto-add clips
    auto created = engine.stopAudioRecording(true);
    engine.stop();
    EXPECT(!engine.isAudioRecording());
    EXPECT(created.size() == 2);

    // Inspect both 24-bit WAV files & latency compensation metadata
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();

    for (const auto& [tid, clip] : created)
    {
        const juce::File wavFile(clip.filePath);
        EXPECT(wavFile.existsAsFile());
        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
        EXPECT(reader != nullptr);
        if (reader)
        {
            EXPECT(reader->bitsPerSample == 24);
            EXPECT(reader->sampleRate == sr);
            EXPECT(reader->numChannels == (tid == stereoTid ? 2u : 1u));
            EXPECT(reader->lengthInSamples == numBlocks * blockSize);
        }
        EXPECT_NEAR(clip.startBeats, 4.0, 0.01);
        EXPECT_NEAR(clip.sourceOffsetSeconds, 512.0 / sr, 1e-6);
        EXPECT_NEAR(clip.durationSeconds, (19.0 * blockSize) / sr, 1e-4);
    }

    // Mute stereo track and play back mono recorded clip at beat 4.0 (2.0s):
    // Because round-trip latency (512 samples) was compensated via sourceOffsetSeconds,
    // the 440 Hz tone MUST start IMMEDIATELY on sample 0 of beat 4.0!
    ate.setTrackArmed(monoTid, false);
    ate.setTrackArmed(stereoTid, false);
    ate.setTrackMute(stereoTid, true);

    engine.setPlaybackPosition(2.0);
    engine.play();
    juce::AudioBuffer<float> playbackBlk(2, blockSize);
    juce::AudioSourceChannelInfo info(&playbackBlk, 0, blockSize);
    engine.getNextAudioBlock(info);
    // First 64 samples right at beat 4.0 MUST already contain strong 440 Hz audio (no 512-sample latency gap!)
    EXPECT(playbackBlk.getMagnitude(0, 0, 64) > 0.4f);

    engine.stop();
    tempDir.deleteRecursively();
}

//==============================================================================
void testMetronomeClickAndCountIn()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 480; // 10 ms
    AudioTrackEngine engine;
    engine.prepareToPlay(sr, blockSize);
    engine.setClickEnabled(true);
    engine.setClickVolume(1.0f);
    engine.setTimeSignatureNumerator(4);

    // Render 2.1s at 120 BPM (beats at 0.0s, 0.5s, 1.0s, 1.5s, 2.0s)
    const int totalSamples = static_cast<int>(2.1 * sr);
    juce::AudioBuffer<float> out(2, totalSamples);
    out.clear();

    for (int pos = 0; pos < totalSamples; pos += blockSize)
    {
        const int n = juce::jmin(blockSize, totalSamples - pos);
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = n;
        ctx.transportPlaying = true;
        ctx.blockStartSeconds = static_cast<double>(pos) / sr;
        ctx.nativeBpm = 120.0;
        engine.renderNextBlock(ctx, out, pos);
    }

    const float peakBeat0 = out.getMagnitude(0, 0, 1200);
    const float peakMid = out.getMagnitude(0, static_cast<int>(0.25 * sr), 1200);
    const float peakBeat1 = out.getMagnitude(0, static_cast<int>(0.50 * sr), 1200);
    const float peakBeat2 = out.getMagnitude(0, static_cast<int>(1.00 * sr), 1200);
    const float peakBeat4 = out.getMagnitude(0, static_cast<int>(2.00 * sr), 1200);

    EXPECT(peakBeat0 > 0.40f);          // Accent on beat 1
    EXPECT(peakBeat1 > 0.25f);          // Sub-beat on beat 2
    EXPECT(peakBeat0 > peakBeat1 * 1.2f); // Accent clearly louder than sub-beat
    EXPECT(peakMid < 0.001f);           // Clean silence between clicks
    EXPECT(peakBeat2 > 0.25f);
    EXPECT(peakBeat4 > 0.40f);          // Next bar downbeat accent

    // Count-In (1 bar = 4 beats @ 120 BPM = 2.0s while transport is STOPPED)
    engine.setClickEnabled(false);
    engine.startCountIn(1, 120.0);
    EXPECT(engine.isCountingIn());
    EXPECT_NEAR(engine.getRemainingCountInBeats(), 4.0, 0.01);

    float maxCountInPeak = 0.0f;
    for (int pos = 0; pos < static_cast<int>(2.1 * sr); pos += blockSize)
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        blk.clear();
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = blockSize;
        ctx.transportPlaying = false;
        ctx.nativeBpm = 120.0;
        engine.renderNextBlock(ctx, blk, 0);
        maxCountInPeak = juce::jmax(maxCountInPeak, blk.getMagnitude(0, 0, blockSize));
    }
    EXPECT(maxCountInPeak > 0.40f);
    EXPECT(!engine.isCountingIn());
    EXPECT(engine.consumeCountInFinishedFlag());
    EXPECT(!engine.consumeCountInFinishedFlag()); // One-shot consume
}

//==============================================================================
void testAudioOnlyFreeRunningTransportPlayback()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 480; // 10 ms

    AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(120.0);

    // Empty engine: no playable content
    EXPECT(!engine.hasAudioFileLoaded());
    EXPECT(!engine.hasMidiLoaded());
    EXPECT(!engine.hasPlayableContent());
    EXPECT(engine.getTotalDuration() == 0.0);

    // Add linear Audio Track + clip at beat 1.0 (0.5s) lasting 0.5s -> total duration = 1.0s
    auto& ate = engine.getAudioTrackEngine();
    const int tid = ate.addTrack("Guitar");
    ate.setTrackVolume(tid, 1.0f);
    auto tone = makeSineBuffer(2, static_cast<int>(sr * 0.5), 330.0, sr, 0.6f);
    AudioClipData clip;
    clip.id = "gtr_1";
    clip.startBeats = 1.0;
    clip.recordedBpm = 120.0;
    clip.durationSeconds = 0.5;
    ate.addClipFromBuffer(tid, clip, tone, sr);

    EXPECT(engine.hasPlayableContent());
    EXPECT_NEAR(engine.getTotalDuration(), 1.0, 0.005);

    engine.play();
    EXPECT(engine.isPlaying());

    float peakFirstHalf = 0.0f;
    float peakSecondHalf = 0.0f;
    for (int b = 0; b < 90; ++b) // 0.90s
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        if (b < 45)
            peakFirstHalf = juce::jmax(peakFirstHalf, blk.getMagnitude(0, 0, blockSize));
        else if (b >= 55)
            peakSecondHalf = juce::jmax(peakSecondHalf, blk.getMagnitude(0, 0, blockSize));
    }

    EXPECT(peakFirstHalf < 1e-5f);
    EXPECT(peakSecondHalf > 0.35f);
    EXPECT_NEAR(engine.getPlaybackPosition(), 0.90, 0.02);

    // Looping in Audio-only free-running mode wraps cleanly and replays clip on pass 2
    engine.setLooping(true);
    engine.setLoopRegion(0.5, 0.7);
    engine.setPlaybackPosition(0.5);
    float peakLoopPass2 = 0.0f;
    for (int b = 0; b < 30; ++b) // 0.30s -> crosses 0.70s and wraps back to 0.50s
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
        engine.getNextAudioBlock(info);
        if (b >= 22)
            peakLoopPass2 = juce::jmax(peakLoopPass2, blk.getMagnitude(0, 0, blockSize));
    }
    EXPECT(engine.getPlaybackPosition() >= 0.49 && engine.getPlaybackPosition() <= 0.71);
    EXPECT(peakLoopPass2 > 0.35f);
    engine.setLooping(false);
    engine.setLoopRegion(-1.0, -1.0);

    // Seeking on an Audio-only project after empty tempo-only MIDI is loaded (mirrors onProjectLoaded)
    juce::MidiFile emptyMidi;
    emptyMidi.setTicksPerQuarterNote(960);
    juce::MidiMessageSequence tempoOnly;
    tempoOnly.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    emptyMidi.addTrack(tempoOnly);
    engine.loadMidiData(emptyMidi);
    engine.setPlaybackPosition(0.55);
    engine.play();
    juce::AudioBuffer<float> seekBlk(2, blockSize);
    juce::AudioSourceChannelInfo seekInfo(&seekBlk, 0, blockSize);
    engine.getNextAudioBlock(seekInfo);
    EXPECT(engine.isPlaying());
    EXPECT(engine.getPlaybackPosition() > 0.55);
    EXPECT(seekBlk.getMagnitude(0, 0, blockSize) > 0.35f);

    engine.stop();
    EXPECT_NEAR(engine.getPlaybackPosition(), 0.0, 1e-5);
}

//==============================================================================
void testUnlimitedTracksClipMoveAndWasapiSafeDuplexLifecycle()
{
    using namespace mmg;

    // 1. Unlimited Audio Tracks (> 16, completely independent of AudioEngine's 16 MIDI tracks)
    AudioTrackEngine ate;
    ate.prepareToPlay(48000.0, 512);
    std::vector<int> ids;
    for (int i = 0; i < 24; ++i)
        ids.push_back(ate.addTrack("Audio " + juce::String(i + 1)));
    EXPECT(ate.getNumTracks() == 24);

    auto tone = makeSineBuffer(2, 4800, 440.0, 48000.0, 0.5f);
    AudioClipData c;
    c.id = "movable_clip";
    c.startBeats = 0.0;
    c.durationSeconds = 0.1;
    ate.addClipFromBuffer(ids[0], c, tone, 48000.0);
    EXPECT(ate.getTrackClips(ids[0]).size() == 1);
    EXPECT(ate.moveClipToTrack(ids[0], ids[23], "movable_clip", 4.0));
    EXPECT(ate.getTrackClips(ids[0]).empty());
    EXPECT(ate.getTrackClips(ids[23]).size() == 1);
    EXPECT_NEAR(ate.getTrackClips(ids[23])[0].startBeats, 4.0, 1e-6);

    // Out-of-range hardware input channel index must produce silence with zero crash
    ate.setTrackInputChannel(ids[23], 12, true);
    ate.setTrackArmed(ids[23], true);
    ate.setTrackMonitorMode(ids[23], AudioMonitorMode::In);
    juce::AudioBuffer<float> monoIn(1, 512);
    monoIn.clear();
    juce::AudioBuffer<float> out(2, 512);
    out.clear();
    AudioTrackEngine::RenderContext ctx;
    ctx.sampleRate = 48000.0;
    ctx.numSamples = 512;
    ctx.inputBuffer = &monoIn;
    ate.renderNextBlock(ctx, out, 0);
    EXPECT(ate.getTrackMeters(ids[23]).inputPeak == 0.0f);

    // 2. Real Windows WASAPI safe (0, 2) default boot & on-demand duplex activation with fallback safety
    {
        AudioEngine engine;
        engine.setSelectedMidiInputId("none"); // Isolate audio I/O test from repeated WinMM MPC open/close
        const auto initErr = engine.initialise();
        if (initErr.isEmpty())
        {
            auto* dev = engine.getDeviceManager().getCurrentAudioDevice();
            EXPECT(dev != nullptr);
            if (dev != nullptr)
            {
                // Safe (0, 2) default boot MUST NOT activate inputs by default
                EXPECT(dev->getActiveInputChannels().countNumberOfSetBits() == 0);
                EXPECT(dev->getActiveOutputChannels().countNumberOfSetBits() >= 1);
            }

            // On-demand duplex request: either succeeds with inputs >= 1 OR cleanly falls back
            // within bounded time while keeping stereo output alive and returning a clear error!
            const auto t0 = juce::Time::getMillisecondCounter();
            const auto duplexErr = engine.ensureAudioInputOpen(1);
            const auto elapsedMs = juce::Time::getMillisecondCounter() - t0;
            EXPECT(elapsedMs < 6000); // Bounded even if a Windows capture driver is stalled!

            auto* devAfter = engine.getDeviceManager().getCurrentAudioDevice();
            EXPECT(devAfter != nullptr);
            if (devAfter != nullptr)
            {
                EXPECT(devAfter->getActiveOutputChannels().countNumberOfSetBits() >= 1);
                if (duplexErr.isEmpty())
                {
                    EXPECT(devAfter->getActiveInputChannels().countNumberOfSetBits() >= 1);
                    EXPECT(engine.getRoundTripLatencyMs() >= 0.0);
                    std::cout << "[WASAPI] Duplex opened in " << elapsedMs << " ms: " << devAfter->getName()
                              << " (" << devAfter->getActiveInputChannels().countNumberOfSetBits() << " in / "
                              << devAfter->getActiveOutputChannels().countNumberOfSetBits() << " out, RT="
                              << engine.getRoundTripLatencyMs() << " ms)" << std::endl;
                }
                else
                {
                    EXPECT(engine.getLastAudioInputError().isNotEmpty());
                    std::cout << "[WASAPI] Bounded safe (0, 2) fallback verified in " << elapsedMs << " ms: "
                              << duplexErr << std::endl;
                }
            }
            engine.shutdown();
        }
        else
        {
            std::cout << "[WASAPI] Headless audio device unavailable (" << initErr << "), skipping live device check." << std::endl;
        }
    }
}

//==============================================================================
void testProjectStatePersistenceCollectAndCopyAndMidiImportPreservation()
{
    auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getChildFile("apollo_audio_track_test_proj_" + juce::Uuid().toString().substring(0, 8));
    auto externalDir = tempRoot.getChildFile("external_audio");
    auto projectDir = tempRoot.getChildFile("my_song");
    externalDir.createDirectory();
    projectDir.createDirectory();

    const auto srcClipWav = externalDir.getChildFile("vocal_take_01.wav");
    auto wavBuf = makeSineBuffer(1, 24000, 440.0, 48000.0, 0.5f);
    EXPECT(writeWavFile(srcClipWav, *wavBuf, 48000.0, 24));

    Project::ProjectState ps;
    auto audioTrack1 = ps.addAudioTrack("Lead Vocal", 0, false);
    auto audioTrack2 = ps.addAudioTrack("Stereo Synth", 2, true);
    EXPECT(Project::ProjectState::isAudioTrack(audioTrack1));
    EXPECT(Project::ProjectState::isAudioTrack(audioTrack2));

    const int t1Idx = (int)audioTrack1.getProperty(Project::IDs::index);
    const int t2Idx = (int)audioTrack2.getProperty(Project::IDs::index);
    const int t1AudioId = (int)audioTrack1.getProperty(Project::IDs::audioTrackId);
    const int t2AudioId = (int)audioTrack2.getProperty(Project::IDs::audioTrackId);
    EXPECT(t1AudioId > 0 && t2AudioId > t1AudioId);
    EXPECT(ps.isTrackAudio(t1Idx));
    EXPECT(ps.isTrackAudio(t2Idx));
    EXPECT(!ps.isTrackAudio(0)); // Default track 0 is MIDI

    // Configure audio track params via UndoManager-backed API
    EXPECT(ps.setAudioTrackParam(t1Idx, Project::IDs::inputTrimDb, 6.5f));
    EXPECT(ps.setAudioTrackParam(t1Idx, Project::IDs::hpfMode, 2)); // 120 Hz
    EXPECT(ps.setAudioTrackParam(t1Idx, Project::IDs::phaseInvert, true));
    EXPECT(ps.setAudioTrackParam(t1Idx, Project::IDs::monitorMode, 2)); // In
    EXPECT(ps.setAudioTrackParam(t1Idx, Project::IDs::armed, true));
    ps.setTrackVolume(t1Idx, 0.65f);
    ps.setTrackPan(t1Idx, -0.35f);

    // Add, move, trim, fade, gain, mute, undo/redo on AUDIO_CLIP
    auto clipNode = ps.addAudioClip(t1Idx, "clip_001", "Take 1", srcClipWav.getFullPathName(),
                                    4.0, 128.0, 0.01, 0.45, -2.5f, 0.02, 0.03, false, 0xffe63946u);
    EXPECT(clipNode.isValid());
    EXPECT(ps.moveAudioClip("clip_001", 8.0));
    EXPECT_NEAR((double)ps.findAudioClipNode("clip_001").getProperty(Project::IDs::startBeats), 8.0, 1e-6);

    ps.undo();
    EXPECT_NEAR((double)ps.findAudioClipNode("clip_001").getProperty(Project::IDs::startBeats), 4.0, 1e-6);
    ps.redo();
    EXPECT_NEAR((double)ps.findAudioClipNode("clip_001").getProperty(Project::IDs::startBeats), 8.0, 1e-6);

    EXPECT(ps.trimAudioClip("clip_001", 6.0, 0.05, 0.40));
    EXPECT(ps.setAudioClipFades("clip_001", 0.04, 0.06));
    EXPECT(ps.setAudioClipGain("clip_001", 3.0f));
    EXPECT(ps.setAudioClipMuted("clip_001", false));

    // Delete & Undo restore
    EXPECT(ps.deleteAudioClip("clip_001"));
    EXPECT(!ps.findAudioClipNode("clip_001").isValid());
    ps.undo();
    EXPECT(ps.findAudioClipNode("clip_001").isValid());

    // Write a 2-track MIDI file and call importMidiFile(): BOTH Audio Tracks + clip MUST be preserved!
    const auto midiFile = externalDir.getChildFile("beat.mid");
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(960);
        juce::MidiMessageSequence s1, s2;
        s1.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        s1.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0.0);
        s1.addEvent(juce::MidiMessage::noteOff(1, 60), 480.0);
        s2.addEvent(juce::MidiMessage::noteOn(2, 48, (juce::uint8)100), 0.0);
        s2.addEvent(juce::MidiMessage::noteOff(2, 48), 480.0);
        mf.addTrack(s1);
        mf.addTrack(s2);
        std::unique_ptr<juce::FileOutputStream> ms(midiFile.createOutputStream());
        EXPECT(ms && mf.writeTo(*ms));
    }

    ps.importMidiFile(midiFile);
    auto preservedT1 = ps.getAudioTrackNodeByAudioId(t1AudioId);
    auto preservedT2 = ps.getAudioTrackNodeByAudioId(t2AudioId);
    EXPECT(preservedT1.isValid());
    EXPECT(preservedT2.isValid());
    EXPECT(preservedT1.getProperty(Project::IDs::name).toString() == "Lead Vocal");
    EXPECT((int)preservedT1.getProperty(Project::IDs::index) == 2); // After 2 imported MIDI tracks (0, 1)
    EXPECT((int)preservedT2.getProperty(Project::IDs::index) == 3);
    EXPECT(ps.findAudioClipNode("clip_001").isValid());

    // exportToMidiFile() MUST skip Audio Tracks without emitting bogus program changes for them
    auto exportedMidi = ps.exportToMidiFile();
    EXPECT(exportedMidi.getNumTracks() == 1);

    // collectAndCopy() + saveProject() bundles clip WAV into <project>_files/audio/recordings/ with relative path
    const auto mmgFile = projectDir.getChildFile("session.mmg");
    const int copiedCount = ps.collectAndCopy(mmgFile);
    EXPECT(copiedCount >= 1);
    EXPECT(ps.saveProject(mmgFile));

    const juce::String storedRelPath = ps.findAudioClipNode("clip_001").getProperty(Project::IDs::path).toString();
    EXPECT(!juce::File::isAbsolutePath(storedRelPath));
    EXPECT(storedRelPath.containsIgnoreCase("session_files/audio/recordings/vocal_take_01.wav"));
    EXPECT(projectDir.getChildFile(storedRelPath).existsAsFile());

    // Round-trip load via AppState::loadProject() -> relative <AUDIO_CLIP path=.../> MUST resolve to existing absolute file!
    AppState loadedApp;
    EXPECT(loadedApp.loadProject(mmgFile));
    auto& loadedPs = loadedApp.getProjectState();
    auto reloadedT1 = loadedPs.getAudioTrackNodeByAudioId(t1AudioId);
    EXPECT(reloadedT1.isValid());
    EXPECT_NEAR((double)reloadedT1.getProperty(Project::IDs::inputTrimDb), 6.5, 1e-4);
    EXPECT((int)reloadedT1.getProperty(Project::IDs::hpfMode) == 2);
    EXPECT((bool)reloadedT1.getProperty(Project::IDs::phaseInvert) == true);
    EXPECT((int)reloadedT1.getProperty(Project::IDs::monitorMode) == 2);

    auto reloadedClip = loadedPs.findAudioClipNode("clip_001");
    EXPECT(reloadedClip.isValid());
    const juce::String resolvedAbsPath = reloadedClip.getProperty(Project::IDs::path).toString();
    EXPECT(juce::File::isAbsolutePath(resolvedAbsPath));
    EXPECT(juce::File(resolvedAbsPath).existsAsFile());
    EXPECT_NEAR((double)reloadedClip.getProperty(Project::IDs::startBeats), 6.0, 1e-6);
    EXPECT_NEAR((double)reloadedClip.getProperty(Project::IDs::sourceOffsetSeconds), 0.05, 1e-6);
    EXPECT_NEAR((double)reloadedClip.getProperty(Project::IDs::durationSeconds), 0.40, 1e-6);
    EXPECT_NEAR((double)reloadedClip.getProperty(Project::IDs::fadeInSeconds), 0.04, 1e-6);
    EXPECT_NEAR((double)reloadedClip.getProperty(Project::IDs::fadeOutSeconds), 0.06, 1e-6);
    EXPECT_NEAR((double)reloadedClip.getProperty(Project::IDs::gainDb), 3.0, 1e-4);
    EXPECT((uint32_t)(juce::int64)reloadedClip.getProperty(Project::IDs::colour) == 0xffe63946u);

    tempRoot.deleteRecursively();
}

//==============================================================================
void testSliceARegressionHardening()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 512;
    auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                        .getChildFile("apollo_audio_track_test_reg_" + juce::Uuid().toString().substring(0, 8));
    tempRoot.createDirectory();

    // 1. Concurrent UI polling (getLiveRecordingSnapshots) during multi-track recording MUST drop ZERO samples!
    {
        AudioTrackEngine ate;
        ate.prepareToPlay(sr, blockSize);
        const int t1 = ate.addTrack("Vox1");
        const int t2 = ate.addTrack("Vox2");
        ate.setTrackInputChannel(t1, 0, false);
        ate.setTrackInputChannel(t2, 1, true);
        ate.setTrackArmed(t1, true);
        ate.setTrackArmed(t2, true);
        EXPECT(ate.getRequiredInputChannelsForArmedTracks() == 3); // ch 1 + stereo width 2 => 3

        EXPECT(ate.startRecording(tempRoot.getChildFile("rec_concurrent"), 0.0, 120.0, sr, 0));

        std::atomic<bool> stopPolling { false };
        std::atomic<int> pollIterations { 0 };
        std::thread uiPoller([&]()
        {
            while (!stopPolling.load(std::memory_order_acquire))
            {
                auto snaps = ate.getLiveRecordingSnapshots();
                juce::ignoreUnused(snaps);
                pollIterations.fetch_add(1, std::memory_order_relaxed);
            }
        });

        const int numBlocks = 120;
        juce::AudioBuffer<float> inBuf(3, blockSize);
        for (int i = 0; i < blockSize; ++i)
        {
            inBuf.setSample(0, i, 0.4f);
            inBuf.setSample(1, i, -0.3f);
            inBuf.setSample(2, i, 0.2f);
        }
        juce::AudioBuffer<float> outBuf(2, blockSize);

        for (int b = 0; b < numBlocks; ++b)
        {
            outBuf.clear();
            AudioTrackEngine::RenderContext ctx;
            ctx.sampleRate = sr;
            ctx.numSamples = blockSize;
            ctx.transportPlaying = true;
            ctx.blockStartSeconds = static_cast<double>(b * blockSize) / sr;
            ctx.audioRecordingActive = true;
            ctx.inputBuffer = &inBuf;
            ctx.inputStartSample = 0;
            ate.renderNextBlock(ctx, outBuf, 0);
        }

        stopPolling.store(true, std::memory_order_release);
        uiPoller.join();
        EXPECT(pollIterations.load() > 0);

        auto clips = ate.finishRecording(false);
        EXPECT(clips.size() == 2);
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        for (const auto& [tid, clip] : clips)
        {
            juce::ignoreUnused(tid);
            std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(juce::File(clip.filePath)));
            EXPECT(r != nullptr);
            if (r)
                EXPECT(r->lengthInSamples == numBlocks * blockSize); // ZERO dropped blocks!
        }
    }

    // 2. audioDeviceIOCallbackWithContext MUST expose exact active input channel count (NOT 16!)
    {
        AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        auto& ate = engine.getAudioTrackEngine();

        const int stereoEdgeTrack = ate.addTrack("EdgeStereo");
        ate.setTrackInputChannel(stereoEdgeTrack, 1, true); // Requests ch 1+2, but hardware only provides 2 channels (0, 1)
        ate.setTrackMonitorMode(stereoEdgeTrack, AudioMonitorMode::In);
        ate.setTrackVolume(stereoEdgeTrack, 1.0f);

        const int outOfRangeTrack = ate.addTrack("OutOfRange");
        ate.setTrackInputChannel(outOfRangeTrack, 4, false); // Out of range for 2-ch input!
        ate.setTrackMonitorMode(outOfRangeTrack, AudioMonitorMode::In);
        ate.setTrackVolume(outOfRangeTrack, 1.0f);

        std::vector<float> inCh0(blockSize, 0.1f);
        std::vector<float> inCh1(blockSize, 0.5f);
        const float* inPtrs[2] = { inCh0.data(), inCh1.data() };
        std::vector<float> outL(blockSize, 0.0f);
        std::vector<float> outR(blockSize, 0.0f);
        float* outPtrs[2] = { outL.data(), outR.data() };

        juce::AudioIODeviceCallbackContext cbCtx {};
        engine.audioDeviceIOCallbackWithContext(inPtrs, 2, outPtrs, 2, blockSize, cbCtx);

        // Ch 1 stereo on a 2-ch device MUST fall back to duplicating ch 1 (+0.5) to BOTH L and R!
        EXPECT_NEAR(outL[64], 0.5f, 0.02f);
        EXPECT_NEAR(outR[64], 0.5f, 0.02f);
        // Out-of-range ch 4 MUST read exact silence (not stale scratch)!
        EXPECT(ate.getTrackMeters(outOfRangeTrack).inputPeak == 0.0f);
    }

    // 3. AppState::saveProjectAs -> second Save As to another folder + updateClip relative-path resilience
    {
        const auto wavFile = tempRoot.getChildFile("shared_vocal.wav");
        auto wavBuf = makeSineBuffer(2, static_cast<int>(sr * 0.25), 440.0, sr, 0.6f);
        EXPECT(writeWavFile(wavFile, *wavBuf, sr, 24));

        AppState app;
        auto& ps = app.getProjectState();
        auto audioNode = ps.addAudioTrack("Lead Vocal", 0, false);
        const int idx = (int)audioNode.getProperty(Project::IDs::index);
        const int audioId = (int)audioNode.getProperty(Project::IDs::audioTrackId);
        auto clipNode = ps.addAudioClip(idx, "clip_save_resilience", "Take", wavFile.getFullPathName(),
                                        0.0, 120.0, 0.0, 0.25, 0.0f, 0.0, 0.0, false, 0xff2ec4b6u);
        EXPECT(clipNode.isValid());

        // Invalid target track indices MUST fail without mutating MIXER (no phantom MIDI tracks!)
        const int mixerChildrenBefore = ps.getMixerNode().getNumChildren();
        EXPECT(!ps.addAudioClip(99, "bad_clip", "Bad", wavFile.getFullPathName(), 0.0, 120.0, 0.0, 0.1).isValid());
        EXPECT(!ps.moveAudioClip("clip_save_resilience", 4.0, 99));
        EXPECT(!ps.moveAudioClip("clip_save_resilience", 4.0, 0)); // Track 0 is MIDI!
        EXPECT(ps.getMixerNode().getNumChildren() == mixerChildrenBefore);
        EXPECT_NEAR((double)ps.findAudioClipNode("clip_save_resilience").getProperty(Project::IDs::startBeats), 0.0, 1e-6);

        // Save As to folder A -> on-disk XML has relative path, in-memory node retains valid absolute path
        const auto folderA = tempRoot.getChildFile("folder_a");
        const auto folderB = tempRoot.getChildFile("folder_b").getChildFile("nested");
        folderA.createDirectory();
        folderB.createDirectory();
        const auto fileA = folderA.getChildFile("song_a.mmg");
        const auto fileB = folderB.getChildFile("song_b.mmg");
        EXPECT(app.saveProjectAs(fileA));

        const juce::String memPathAfterA = ps.findAudioClipNode("clip_save_resilience").getProperty(Project::IDs::path).toString();
        EXPECT(juce::File::isAbsolutePath(memPathAfterA));
        EXPECT(juce::File(memPathAfterA).existsAsFile());

        // Second Save As to folder B -> reloaded from folder B MUST still resolve to existing WAV!
        EXPECT(app.saveProjectAs(fileB));
        AppState reloadedB;
        EXPECT(reloadedB.loadProject(fileB));
        auto reloadedClip = reloadedB.getProjectState().findAudioClipNode("clip_save_resilience");
        EXPECT(reloadedClip.isValid());
        const juce::String resolvedB = reloadedClip.getProperty(Project::IDs::path).toString();
        EXPECT(juce::File::isAbsolutePath(resolvedB));
        EXPECT(juce::File(resolvedB).existsAsFile());

        // Passing an unresolved relative path to AudioTrackEngine::updateClip MUST NOT wipe existing decoded asset!
        AudioTrackEngine ate;
        ate.prepareToPlay(sr, blockSize);
        ate.addTrack("Lead Vocal", audioId);
        ate.setTrackVolume(audioId, 1.0f);
        AudioClipData c;
        c.id = "clip_save_resilience";
        c.filePath = wavFile.getFullPathName();
        c.startBeats = 0.0;
        c.durationSeconds = 0.25;
        ate.addClip(audioId, c);

        c.filePath = "relative/nonexistent/path.wav";
        c.gainDb = -3.0f;
        EXPECT(ate.updateClip(audioId, c));
        juce::AudioBuffer<float> out(2, blockSize);
        out.clear();
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = blockSize;
        ctx.transportPlaying = true;
        ctx.blockStartSeconds = 0.01;
        ctx.nativeBpm = 120.0;
        ate.renderNextBlock(ctx, out, 0);
        EXPECT(out.getMagnitude(0, 0, blockSize) > 0.25f);
    }

    // 4. AudioEngine::initialise(savedAudioState) bounded safety on invalid XML & stalled duplex XML
    {
        AudioEngine engInvalidXml;
        engInvalidXml.setSelectedMidiInputId("none");
        juce::XmlElement bogus("NOT_A_DEVICE_SETUP");
        const auto err1 = engInvalidXml.initialise(&bogus);
        if (err1.isEmpty())
        {
            auto* dev = engInvalidXml.getDeviceManager().getCurrentAudioDevice();
            EXPECT(dev != nullptr);
            if (dev != nullptr)
            {
                EXPECT(dev->getActiveInputChannels().countNumberOfSetBits() == 0);
                EXPECT(dev->getActiveOutputChannels().countNumberOfSetBits() >= 1);
            }
            engInvalidXml.shutdown();
        }

        AudioEngine engSavedDuplex;
        engSavedDuplex.setSelectedMidiInputId("none");
        juce::XmlElement savedSetup("DEVICESETUP");
        savedSetup.setAttribute("deviceType", "Windows Audio");
        savedSetup.setAttribute("audioInputDeviceName", "NonExistent Stalled Mic Device");
        savedSetup.setAttribute("audioDeviceInChans", "11");
        savedSetup.setAttribute("audioDeviceOutChans", "11");
        const auto t0 = juce::Time::getMillisecondCounter();
        const auto err2 = engSavedDuplex.initialise(&savedSetup);
        const auto elapsedMs = juce::Time::getMillisecondCounter() - t0;
        EXPECT(elapsedMs < 4000);
        if (err2.isEmpty())
        {
            auto* dev = engSavedDuplex.getDeviceManager().getCurrentAudioDevice();
            EXPECT(dev != nullptr);
            if (dev != nullptr)
                EXPECT(dev->getActiveOutputChannels().countNumberOfSetBits() >= 1);
            engSavedDuplex.shutdown();
        }
    }

    // 5. setPreferLiveTracksMix(true) when playhead is past short Master WAV end resumes longer MIDI cleanly
    {
        const auto shortWav = tempRoot.getChildFile("short_master.wav");
        auto shortBuf = makeSineBuffer(2, static_cast<int>(sr * 0.15), 220.0, sr, 0.3f);
        EXPECT(writeWavFile(shortWav, *shortBuf, sr, 24));

        AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        engine.setNativeBpm(120.0);
        EXPECT(engine.loadAudioFile(shortWav));

        juce::MidiFile longMidi;
        longMidi.setTicksPerQuarterNote(960);
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 69, (juce::uint8)110), 480.0);  // A4 at 0.25s..0.75s
        seq.addEvent(juce::MidiMessage::noteOff(1, 69), 1440.0);
        longMidi.addTrack(seq);
        engine.loadMidiData(longMidi);

        // Add an Audio Clip extending to 0.8s so playhead transitions to free-running clock past WAV (0.15s)
        auto& ate = engine.getAudioTrackEngine();
        const int tid = ate.addTrack("Pad");
        ate.setTrackMute(tid, true);
        auto padBuf = makeSineBuffer(2, static_cast<int>(sr * 0.8), 110.0, sr, 0.1f);
        AudioClipData padClip;
        padClip.id = "pad_ext";
        padClip.startBeats = 0.0;
        padClip.durationSeconds = 0.8;
        ate.addClipFromBuffer(tid, padClip, padBuf, sr);

        engine.setPlaybackPosition(0.20); // Past 0.15s WAV -> usingFreeRunningClock == true
        engine.play();
        engine.setPreferLiveTracksMix(true); // MUST clear free-running clock so 0.25s..0.75s MIDI plays!

        float maxMidiPeak = 0.0f;
        for (int b = 0; b < 20; ++b)
        {
            juce::AudioBuffer<float> blk(2, blockSize);
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            engine.getNextAudioBlock(info);
            maxMidiPeak = juce::jmax(maxMidiPeak, blk.getMagnitude(0, 0, blockSize));
        }
        EXPECT(maxMidiPeak > 0.05f);
        engine.stop();
    }

    tempRoot.deleteRecursively();
}

//==============================================================================
// Slice B Tests: Count-In Transitions, Split-at-Playhead, Non-Destructive Trim
// & Fade Clamping, ProjectState Audio Track Add/Delete/Clip Edit Undo/Redo,
// and Deferred Asset GC
//==============================================================================
void testSliceBCountInTransitionsAndRecordingWorkflow()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 480; // 10 ms

    AudioTrackEngine engine;
    engine.prepareToPlay(sr, blockSize);
    engine.setTimeSignatureNumerator(4);

    // 1. Default Count-In bars = 0 (Off), clamp 0..4
    EXPECT(engine.getCountInBars() == 0);
    engine.setCountInBars(2);
    EXPECT(engine.getCountInBars() == 2);
    engine.setCountInBars(-5);
    EXPECT(engine.getCountInBars() == 0);
    engine.setCountInBars(2);

    // 2. Start 2-bar Count-In @ 120 BPM (8 beats = 4.0s) and cancel mid-way
    engine.startCountIn(2, 120.0);
    EXPECT(engine.isCountingIn());
    EXPECT_NEAR(engine.getRemainingCountInBeats(), 8.0, 0.01);

    for (int b = 0; b < 50; ++b) // 0.5s = 1 beat
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        blk.clear();
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = blockSize;
        ctx.transportPlaying = false;
        ctx.nativeBpm = 120.0;
        engine.renderNextBlock(ctx, blk, 0);
    }
    EXPECT(engine.isCountingIn());
    EXPECT_NEAR(engine.getRemainingCountInBeats(), 7.0, 0.05);

    // Cancel Count-In -> stops immediately and does NOT fire finished flag
    engine.cancelCountIn();
    EXPECT(!engine.isCountingIn());
    EXPECT(!engine.consumeCountInFinishedFlag());
    EXPECT_NEAR(engine.getRemainingCountInBeats(), 0.0, 1e-6);

    // 3. Full 1-bar Count-In @ 240 BPM (4 beats = 1.0s) -> transitions cleanly to finished flag
    engine.startCountIn(1, 240.0);
    EXPECT(engine.isCountingIn());
    for (int b = 0; b < 105; ++b) // 1.05s
    {
        juce::AudioBuffer<float> blk(2, blockSize);
        blk.clear();
        AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = blockSize;
        ctx.transportPlaying = false;
        ctx.nativeBpm = 240.0;
        engine.renderNextBlock(ctx, blk, 0);
    }
    EXPECT(!engine.isCountingIn());
    EXPECT(engine.consumeCountInFinishedFlag());
    EXPECT(!engine.consumeCountInFinishedFlag());
}

//==============================================================================
void testSliceBSplitTrimAndFadeClampingMath()
{
    using namespace mmg;

    // 1. Split at Playhead math (120 BPM -> 0.5s/beat)
    AudioClipData clip;
    clip.id = "orig_clip";
    clip.name = "LeadVox";
    clip.filePath = "C:/fake/vox.wav";
    clip.startBeats = 4.0;
    clip.recordedBpm = 120.0;
    clip.sourceOffsetSeconds = 1.0;
    clip.durationSeconds = 4.0; // spans beats 4.0 .. 12.0
    clip.fadeInSeconds = 0.5;
    clip.fadeOutSeconds = 0.75;

    // Invalid splits: before clip, on edge, within 50ms of edge, after clip
    EXPECT(!AudioClipMath::splitAtBeat(clip, 3.0, 120.0).valid);
    EXPECT(!AudioClipMath::splitAtBeat(clip, 4.0, 120.0).valid);
    EXPECT(!AudioClipMath::splitAtBeat(clip, 4.05, 120.0).valid); // 0.025s < 0.05s
    EXPECT(!AudioClipMath::splitAtBeat(clip, 11.95, 120.0).valid);
    EXPECT(!AudioClipMath::splitAtBeat(clip, 14.0, 120.0).valid);

    // Valid split at beat 7.0 (1.5s into clip)
    const auto split = AudioClipMath::splitAtBeat(clip, 7.0, 120.0);
    EXPECT(split.valid);
    EXPECT(split.left.id == "orig_clip");
    EXPECT(split.right.id.isNotEmpty() && split.right.id != split.left.id);
    EXPECT_NEAR(split.left.startBeats, 4.0, 1e-6);
    EXPECT_NEAR(split.left.sourceOffsetSeconds, 1.0, 1e-6);
    EXPECT_NEAR(split.left.durationSeconds, 1.5, 1e-6);
    EXPECT_NEAR(split.left.fadeInSeconds, 0.5, 1e-6);
    EXPECT_NEAR(split.left.fadeOutSeconds, 0.0, 1e-6);

    EXPECT_NEAR(split.right.startBeats, 7.0, 1e-6);
    EXPECT_NEAR(split.right.sourceOffsetSeconds, 2.5, 1e-6);
    EXPECT_NEAR(split.right.durationSeconds, 2.5, 1e-6);
    EXPECT_NEAR(split.right.fadeInSeconds, 0.0, 1e-6);
    EXPECT_NEAR(split.right.fadeOutSeconds, 0.75, 1e-6);

    // 2. Non-destructive left-edge trim (right edge anchored at beat 12.0)
    AudioClipData leftTrim = clip;
    // Move left edge forward by +2 beats (+1.0s): start=6.0, srcOffset=2.0, dur=3.0
    AudioClipMath::trimLeftEdge(leftTrim, 6.0, 120.0, 8.0);
    EXPECT_NEAR(leftTrim.startBeats, 6.0, 1e-6);
    EXPECT_NEAR(leftTrim.sourceOffsetSeconds, 2.0, 1e-6);
    EXPECT_NEAR(leftTrim.durationSeconds, 3.0, 1e-6);

    // Move left edge backward past sourceOffset==0 (try beat 0.0, max pull is 2.0s = 4 beats -> beat 2.0)
    AudioClipMath::trimLeftEdge(leftTrim, 0.0, 120.0, 8.0);
    EXPECT_NEAR(leftTrim.startBeats, 2.0, 1e-6);
    EXPECT_NEAR(leftTrim.sourceOffsetSeconds, 0.0, 1e-6);
    EXPECT_NEAR(leftTrim.durationSeconds, 5.0, 1e-6);

    // Move left edge past right edge -> clamped to minDurationSeconds (0.05s)
    AudioClipMath::trimLeftEdge(leftTrim, 50.0, 120.0, 8.0);
    EXPECT_NEAR(leftTrim.durationSeconds, AudioClipMath::kDefaultMinClipDurationSeconds, 1e-6);
    EXPECT(leftTrim.fadeInSeconds + leftTrim.fadeOutSeconds <= leftTrim.durationSeconds + 1e-6);

    // 3. Non-destructive right-edge trim (clamped against maxSourceDurationSeconds & minDuration)
    AudioClipData rightTrim = clip; // srcOffset=1.0, maxSource=6.0 -> maxDur=5.0
    AudioClipMath::trimRightEdge(rightTrim, 10.0, 6.0);
    EXPECT_NEAR(rightTrim.durationSeconds, 5.0, 1e-6);
    AudioClipMath::trimRightEdge(rightTrim, 0.001, 6.0);
    EXPECT_NEAR(rightTrim.durationSeconds, AudioClipMath::kDefaultMinClipDurationSeconds, 1e-6);
    EXPECT(rightTrim.fadeInSeconds + rightTrim.fadeOutSeconds <= rightTrim.durationSeconds + 1e-6);

    // 4. Fade clamping (sum never exceeds duration)
    double fi = 1.5, fo = 1.2;
    AudioClipMath::clampFades(2.0, fi, fo, true);
    EXPECT_NEAR(fi, 1.5, 1e-6);
    EXPECT_NEAR(fo, 0.5, 1e-6);

    fi = 1.5; fo = 1.2;
    AudioClipMath::clampFades(2.0, fi, fo, false);
    EXPECT_NEAR(fo, 1.2, 1e-6);
    EXPECT_NEAR(fi, 0.8, 1e-6);

    fi = -1.0; fo = 99.0;
    AudioClipMath::clampFades(1.0, fi, fo, false);
    EXPECT_NEAR(fi, 0.0, 1e-6);
    EXPECT_NEAR(fo, 1.0, 1e-6);
}

//==============================================================================
void testSliceBProjectStateAudioTrackCrudAndUndoRedo()
{
    Project::ProjectState ps;
    ps.newProject();

    // Default project has 4 MIDI tracks (0..3)
    EXPECT(!ps.isTrackAudio(0));
    EXPECT(!ps.isTrackAudio(3));

    // Add Mono Audio Track (index 4) & Stereo Audio Track (index 5)
    auto monoNode = ps.addAudioTrack("Lead Vox", 0, false);
    auto stereoNode = ps.addAudioTrack("Guitar DI", 1, true);
    EXPECT(monoNode.isValid() && stereoNode.isValid());
    const int monoIdx = (int)monoNode.getProperty(Project::IDs::index);
    const int stereoIdx = (int)stereoNode.getProperty(Project::IDs::index);
    EXPECT(monoIdx == 4 && stereoIdx == 5);
    EXPECT(ps.isTrackAudio(monoIdx));
    EXPECT(ps.isTrackAudio(stereoIdx));
    EXPECT(!(bool)monoNode.getProperty(Project::IDs::stereoInput));
    EXPECT((bool)stereoNode.getProperty(Project::IDs::stereoInput));

    // Add a clip on Mono Audio Track, split it at playhead (beat 6.0 @ 120 BPM), verify 1-step Undo/Redo
    auto c1 = ps.addAudioClip(monoIdx, "clip_split_1", "VoxTake", "C:/tmp/vox.wav",
                              4.0, 120.0, 0.5, 4.0, 3.0f, 0.25, 0.25, false, 0xff2196f3u);
    EXPECT(c1.isValid());
    EXPECT(ps.splitAudioClip("clip_split_1", 6.0, 120.0));
    auto clipsNode = ps.getAudioClipsNode(ps.findTrackNode(monoIdx));
    EXPECT(clipsNode.getNumChildren() == 2);
    EXPECT_NEAR((double)clipsNode.getChild(0).getProperty(Project::IDs::durationSeconds), 1.0, 1e-6);
    EXPECT_NEAR((double)clipsNode.getChild(1).getProperty(Project::IDs::startBeats), 6.0, 1e-6);
    EXPECT_NEAR((double)clipsNode.getChild(1).getProperty(Project::IDs::sourceOffsetSeconds), 1.5, 1e-6);
    EXPECT_NEAR((double)clipsNode.getChild(1).getProperty(Project::IDs::durationSeconds), 3.0, 1e-6);

    // Undo split in ONE single step!
    ps.undo();
    EXPECT(clipsNode.getNumChildren() == 1);
    EXPECT_NEAR((double)clipsNode.getChild(0).getProperty(Project::IDs::durationSeconds), 4.0, 1e-6);

    // Redo split in ONE single step!
    ps.redo();
    EXPECT(clipsNode.getNumChildren() == 2);

    // Duplicate clip + Undo
    auto dupNode = ps.duplicateAudioClip("clip_split_1", 10.0);
    EXPECT(dupNode.isValid());
    EXPECT(clipsNode.getNumChildren() == 3);
    ps.undo();
    EXPECT(clipsNode.getNumChildren() == 2);

    // Batch recording commit (2 clips across 2 tracks in ONE transaction -> 1 undo removes both!)
    ps.getUndoManager().beginNewTransaction("Record Audio Take");
    ps.addAudioClip(monoIdx, "batch_1", "TakeA", "C:/tmp/a.wav", 0.0, 120.0, 0.0, 2.0, 0.0f, 0.0, 0.0, false, 0xffe63946u, false);
    ps.addAudioClip(stereoIdx, "batch_2", "TakeB", "C:/tmp/b.wav", 0.0, 120.0, 0.0, 2.0, 0.0f, 0.0, 0.0, false, 0xffe63946u, false);
    EXPECT(ps.findAudioClipNode("batch_1").isValid());
    EXPECT(ps.findAudioClipNode("batch_2").isValid());
    ps.undo();
    EXPECT(!ps.findAudioClipNode("batch_1").isValid());
    EXPECT(!ps.findAudioClipNode("batch_2").isValid());

    // Delete Mono Audio Track (index 4) -> Stereo Audio Track shifts to index 4; Undo restores Mono Track + clips!
    EXPECT(ps.removeTrack(monoIdx));
    EXPECT(ps.isTrackAudio(4));
    EXPECT(ps.findTrackNode(4).getProperty(Project::IDs::name).toString() == "Guitar DI");
    EXPECT(!ps.findTrackNode(5).isValid());

    ps.undo();
    EXPECT(ps.isTrackAudio(4));
    EXPECT(ps.findTrackNode(4).getProperty(Project::IDs::name).toString() == "Lead Vox");
    EXPECT(ps.findTrackNode(5).getProperty(Project::IDs::name).toString() == "Guitar DI");
    EXPECT(ps.getAudioClipsNode(ps.findTrackNode(4)).getNumChildren() == 2);
}

//==============================================================================
void testSliceBDeferredAssetGcAndProbeCooldown()
{
    using namespace mmg;

    const double sr = 48000.0;
    AudioTrackEngine engine;
    engine.prepareToPlay(sr, 512);

    const int tid = engine.addTrack("Vocal");
    auto buf1 = makeSineBuffer(2, 4800, 440.0, sr, 0.5f);
    std::weak_ptr<const juce::AudioBuffer<float>> weakBuf1(buf1);

    AudioClipData clip;
    clip.id = "gc_clip_1";
    clip.startBeats = 0.0;
    clip.durationSeconds = 0.1;
    engine.addClipFromBuffer(tid, clip, buf1, sr);
    buf1.reset(); // Engine now owns the buffer

    // Grab a DecodedClipView (simulates UI/audio thread holding a live ref while clip is removed!)
    AudioTrackEngine::DecodedClipView liveView;
    EXPECT(engine.getClipDecodedView(tid, "gc_clip_1", liveView));
    EXPECT(liveView.sourceChannels == 2);
    EXPECT(liveView.numSamples == 4800);

    // Removing the clip MUST retire the asset (not drop it while liveView holds a reference)
    EXPECT(engine.removeClip(tid, "gc_clip_1"));
    EXPECT(engine.getRetiredAssetCount() == 1);
    EXPECT(!weakBuf1.expired());

    // Calling collectRetiredAssets() while liveView is still alive:
    // Asset is kept in retired queue (use_count > 1 on buffer, wait: asset itself has use_count == 1,
    // while liveView holds asset->buffer! So asset is freed, while buffer stays alive via liveView until liveView resets!)
    // Let's also verify clean retirement & collection for removeTrack & clearTrackClips:
    const int freed1 = engine.collectRetiredAssets();
    EXPECT(freed1 == 1);
    EXPECT(engine.getRetiredAssetCount() == 0);
    EXPECT(!weakBuf1.expired()); // Still kept alive safely by liveView!
    liveView.buffer.reset();
    EXPECT(weakBuf1.expired());  // Now freed cleanly!

    // Verify removeTrack retires all track clip assets and collectRetiredAssets frees them on UI thread
    auto buf2 = makeSineBuffer(1, 2400, 330.0, sr, 0.5f);
    AudioClipData clip2;
    clip2.id = "gc_clip_2";
    clip2.startBeats = 0.0;
    clip2.durationSeconds = 0.05;
    engine.addClipFromBuffer(tid, clip2, buf2, sr);
    AudioTrackEngine::DecodedClipView monoView;
    EXPECT(engine.getClipDecodedView(tid, "gc_clip_2", monoView));
    EXPECT(monoView.sourceChannels == 1);
    monoView.buffer.reset();
    buf2.reset();

    EXPECT(engine.removeTrack(tid));
    EXPECT(engine.getRetiredAssetCount() == 1);
    EXPECT(engine.collectRetiredAssets() == 1);
    EXPECT(engine.getRetiredAssetCount() == 0);

    // Verify AudioEngine failed WASAPI probe cooldown constant & cache reset API
    EXPECT(AudioEngine::kAudioInputProbeCooldownMs == 10000);
    AudioEngine audioEng;
    audioEng.clearFailedAudioInputProbeCache();
}

//==============================================================================
void testSliceCLiveTrackFxInsertsAndFullMixdownWavBounce()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 512;

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_slice_c_test_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    auto makeFxVar = [](const juce::String& type,
                        bool enabled,
                        std::initializer_list<std::pair<const char*, float>> params) -> juce::var
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("id", juce::Uuid().toString());
        obj->setProperty("type", type);
        obj->setProperty("display_name", type);
        obj->setProperty("enabled", enabled);
        auto* pObj = new juce::DynamicObject();
        for (const auto& kv : params)
            pObj->setProperty(juce::Identifier(kv.first), kv.second);
        obj->setProperty("parameters", juce::var(pObj));
        return juce::var(obj);
    };

    //--------------------------------------------------------------------------
    // Part 1: Per-Track Live FX Inserts (Gain, EQ, Comp, Reverb, Vocal Chain)
    //         on BOTH Live Input Monitoring AND Clip Playback + Deferred GC
    //--------------------------------------------------------------------------
    {
        AudioTrackEngine ate;
        ate.prepareToPlay(sr, blockSize);
        const int tid = ate.addTrack("Lead Vocal");
        ate.setTrackVolume(tid, 1.0f);
        ate.setTrackArmed(tid, true);
        ate.setTrackMonitorMode(tid, AudioMonitorMode::Auto); // Armed + Stopped => live monitoring active!

        // Add a 0.25s 1 kHz sine clip starting at beat 0
        auto clipBuf = makeSineBuffer(2, static_cast<int>(sr * 0.25), 1000.0, sr, 0.25f);
        AudioClipData clip;
        clip.id = "fx_clip_1";
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = 0.25;
        ate.addClipFromBuffer(tid, clip, clipBuf, sr);

        auto renderMonitorBlock = [&](const juce::AudioBuffer<float>& inBuf) -> juce::AudioBuffer<float>
        {
            juce::AudioBuffer<float> out(2, inBuf.getNumSamples());
            out.clear();
            for (int pos = 0; pos < inBuf.getNumSamples(); pos += blockSize)
            {
                const int n = juce::jmin(blockSize, inBuf.getNumSamples() - pos);
                AudioTrackEngine::RenderContext ctx;
                ctx.sampleRate = sr;
                ctx.numSamples = n;
                ctx.transportPlaying = false;
                ctx.inputBuffer = &inBuf;
                ctx.inputStartSample = pos;
                ate.renderNextBlock(ctx, out, pos);
            }
            return out;
        };

        auto renderPlaybackWindow = [&](double totalSec) -> juce::AudioBuffer<float>
        {
            const int totalSamps = static_cast<int>(totalSec * sr);
            juce::AudioBuffer<float> out(2, totalSamps);
            out.clear();
            for (int pos = 0; pos < totalSamps; pos += blockSize)
            {
                const int n = juce::jmin(blockSize, totalSamps - pos);
                AudioTrackEngine::RenderContext ctx;
                ctx.sampleRate = sr;
                ctx.numSamples = n;
                ctx.transportPlaying = true;
                ctx.blockStartSeconds = static_cast<double>(pos) / sr;
                ctx.nativeBpm = 120.0;
                ate.renderNextBlock(ctx, out, pos);
            }
            return out;
        };

        // 1a. Gain FX (+6 dB) on BOTH live monitoring AND clip playback
        auto monIn1k = makeSineBuffer(2, 4096, 1000.0, sr, 0.25f);
        const auto monDry = renderMonitorBlock(*monIn1k);
        const auto playDry = renderPlaybackWindow(0.25);
        const float monDryRms = monDry.getRMSLevel(0, 512, 3072);
        const float playDryRms = playDry.getRMSLevel(0, 1024, 8192);

        {
            juce::Array<juce::var> chain;
            chain.add(makeFxVar("gain", true, { { "gain", 6.0206f } }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(chain)));
            EXPECT(ate.getTrackFXCount(tid) == 1);
        }

        const auto monGainWet = renderMonitorBlock(*monIn1k);
        const auto playGainWet = renderPlaybackWindow(0.25);
        const float monGainRms = monGainWet.getRMSLevel(0, 512, 3072);
        const float playGainRms = playGainWet.getRMSLevel(0, 1024, 8192);
        EXPECT_NEAR(monGainRms / monDryRms, 2.0, 0.08);
        EXPECT_NEAR(playGainRms / playDryRms, 2.0, 0.08);

        // 1b. EQ FX (cut low 80 Hz by -12 dB, boost high 8 kHz by +12 dB)
        {
            juce::Array<juce::var> chain;
            chain.add(makeFxVar("eq", true, {
                { "low_gain", -12.0f },
                { "mid_gain", 0.0f },
                { "high_gain", 12.0f },
                { "low_freq", 200.0f },
                { "high_freq", 4000.0f }
            }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(chain)));
            // Previous Gain chain should now be queued in retiredFxChains!
            EXPECT(ate.getRetiredFxChainCount() == 1);
        }

        auto monLow80 = makeSineBuffer(2, 9600, 80.0, sr, 0.25f);
        auto monHigh8k = makeSineBuffer(2, 9600, 8000.0, sr, 0.25f);
        const auto eqLowOut = renderMonitorBlock(*monLow80);
        const auto eqHighOut = renderMonitorBlock(*monHigh8k);
        const float inLowRms = monLow80->getRMSLevel(0, 4800, 4800);
        const float inHighRms = monHigh8k->getRMSLevel(0, 4800, 4800);
        EXPECT(eqLowOut.getRMSLevel(0, 4800, 4800) < inLowRms * 0.45f);   // Low cut clearly audible
        EXPECT(eqHighOut.getRMSLevel(0, 4800, 4800) > inHighRms * 2.2f);  // High boost clearly audible

        // 1c. Compressor FX (reduces loud 0.9 amplitude signal significantly)
        {
            juce::Array<juce::var> chain;
            chain.add(makeFxVar("compressor", true, {
                { "threshold", -24.0f },
                { "ratio", 8.0f },
                { "attack", 1.0f },
                { "release", 50.0f },
                { "makeup", 0.0f }
            }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(chain)));
        }
        auto loudIn = makeSineBuffer(2, 9600, 1000.0, sr, 0.9f);
        const auto compOut = renderMonitorBlock(*loudIn);
        EXPECT(compOut.getRMSLevel(0, 4800, 4800) < loudIn->getRMSLevel(0, 4800, 4800) * 0.55f);

        // 1d. Reverb + full 3-stage Vocal Chain produces audible tail AFTER 0.25s clip ends!
        {
            juce::Array<juce::var> vocalChain;
            vocalChain.add(makeFxVar("eq", true, {
                { "low_gain", -3.0f }, { "mid_gain", 1.5f }, { "high_gain", 3.0f },
                { "low_freq", 160.0f }, { "high_freq", 5000.0f }
            }));
            vocalChain.add(makeFxVar("compressor", true, {
                { "threshold", -18.0f }, { "ratio", 3.5f }, { "attack", 8.0f },
                { "release", 120.0f }, { "makeup", 2.5f }
            }));
            vocalChain.add(makeFxVar("reverb", true, {
                { "room_size", 0.75f }, { "damping", 0.40f }, { "mix", 0.45f }
            }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(vocalChain)));
            EXPECT(ate.getTrackFXCount(tid) == 3);
        }

        const auto vocalPlay = renderPlaybackWindow(0.80);
        // Clip ends at 0.25s; at 0.32s..0.55s the Vocal Plate reverb tail MUST be clearly audible!
        const float tailRms = vocalPlay.getRMSLevel(0, static_cast<int>(0.32 * sr), static_cast<int>(0.20 * sr));
        EXPECT(tailRms > 0.005f);

        // 1d2. Reverb `decay` knob MUST measurably change tail length even when `room_size` is also present!
        {
            juce::Array<juce::var> shortDecayRev;
            shortDecayRev.add(makeFxVar("reverb", true, {
                { "room_size", 0.45f }, { "decay", 0.3f }, { "damping", 0.5f }, { "mix", 0.45f }
            }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(shortDecayRev)));
            const auto shortOut = renderPlaybackWindow(0.85);
            const float shortTailRms = shortOut.getRMSLevel(0, static_cast<int>(0.45 * sr), static_cast<int>(0.30 * sr));

            juce::Array<juce::var> longDecayRev;
            longDecayRev.add(makeFxVar("reverb", true, {
                { "room_size", 0.45f }, { "decay", 6.0f }, { "damping", 0.5f }, { "mix", 0.45f }
            }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(longDecayRev)));
            const auto longOut = renderPlaybackWindow(0.85);
            const float longTailRms = longOut.getRMSLevel(0, static_cast<int>(0.45 * sr), static_cast<int>(0.30 * sr));
            EXPECT(longTailRms > shortTailRms * 1.4f);

            // 1d3. requestAllTrackDspReset() clears frozen reverb tail cleanly on the next audio block!
            ate.requestAllTrackDspReset();
            juce::AudioBuffer<float> silentPostReset(2, blockSize);
            silentPostReset.clear();
            AudioTrackEngine::RenderContext postResetCtx;
            postResetCtx.sampleRate = sr;
            postResetCtx.numSamples = blockSize;
            postResetCtx.transportPlaying = true;
            postResetCtx.blockStartSeconds = 0.50; // Well past 0.25s clip end
            postResetCtx.nativeBpm = 120.0;
            ate.renderNextBlock(postResetCtx, silentPostReset, 0);
            EXPECT(silentPostReset.getMagnitude(0, 0, blockSize) < 1e-5f);
        }

        // 1e. Bypassed FX unit (enabled=false) passes signal unaltered + identical-chain no-op check
        {
            juce::Array<juce::var> bypassedGain;
            bypassedGain.add(makeFxVar("gain", false, { { "gain", -24.0f } }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(bypassedGain)));
            const size_t retiredBeforeNoOp = ate.getRetiredFxChainCount();
            // Re-applying identical JSON MUST be a zero-churn no-op (does not retire/rebuild active chain)
            EXPECT(ate.setTrackFXChain(tid, juce::var(bypassedGain)));
            EXPECT(ate.getRetiredFxChainCount() == retiredBeforeNoOp);
        }
        const auto monByp = renderMonitorBlock(*monIn1k);
        EXPECT_NEAR(monByp.getRMSLevel(0, 512, 3072), monDryRms, 0.005f);

        // 1e2. Verify Delay, Saturation, Filter, Limiter, MS processors instantiate & process cleanly
        {
            juce::Array<juce::var> fullRack;
            fullRack.add(makeFxVar("saturation", true, { { "drive", 65.0f }, { "mix", 0.5f }, { "output", 0.0f } }));
            fullRack.add(makeFxVar("filter", true, { { "cutoff", 0.4f }, { "resonance", 0.2f }, { "mix", 1.0f } }));
            fullRack.add(makeFxVar("delay", true, { { "time_ms", 60.0f }, { "feedback", 0.35f }, { "mix", 0.4f } }));
            fullRack.add(makeFxVar("ms", true, { { "width", 1.3f }, { "mid_gain", 0.0f }, { "side_gain", 0.0f } }));
            fullRack.add(makeFxVar("limiter", true, { { "ceiling", -3.0f }, { "release", 60.0f }, { "gain", 3.0f } }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(fullRack)));
            EXPECT(ate.getTrackFXCount(tid) == 5);
            const auto rackOut = renderMonitorBlock(*monIn1k);
            EXPECT(rackOut.getRMSLevel(0, 512, 3072) > 0.01f);
            EXPECT(rackOut.getMagnitude(0, 0, rackOut.getNumSamples()) <= 1.05f);

            // Oversized audio block (> preparedBlockSize=512) MUST chunk safely through all FX slots
            // (including Filter dry/wet mix=0.5 whose dryScratch is sized to preparedBlockSize)
            juce::Array<juce::var> filterHalfMix;
            filterHalfMix.add(makeFxVar("filter", true, { { "cutoff", 0.05f }, { "resonance", 0.0f }, { "mix", 0.5f } }));
            EXPECT(ate.setTrackFXChain(tid, juce::var(filterHalfMix)));
            auto bigIn = makeSineBuffer(2, 1536, 4000.0, sr, 0.5f); // 3x preparedBlockSize
            juce::AudioBuffer<float> bigOut(2, 1536);
            bigOut.clear();
            AudioTrackEngine::RenderContext bigCtx;
            bigCtx.sampleRate = sr;
            bigCtx.numSamples = 1536;
            bigCtx.transportPlaying = false;
            bigCtx.inputBuffer = bigIn.get();
            bigCtx.inputStartSample = 0;
            ate.renderNextBlock(bigCtx, bigOut, 0);
            // Dry 50% of 4 kHz tone MUST remain clearly audible (if dryScratch were skipped, LPF would kill 4 kHz!)
            EXPECT(bigOut.getRMSLevel(0, 256, 1024) > bigIn->getRMSLevel(0, 256, 1024) * 0.35f);
        }

        // 1e3. Concurrent multithreaded live knob-drag churn + audio render + deferred GC stress test
        {
            std::atomic<bool> stopAudio { false };
            std::atomic<int> blocksRendered { 0 };
            std::thread audioThread([&]()
            {
                juce::AudioBuffer<float> out(2, blockSize);
                while (!stopAudio.load(std::memory_order_acquire))
                {
                    out.clear();
                    AudioTrackEngine::RenderContext ctx;
                    ctx.sampleRate = sr;
                    ctx.numSamples = blockSize;
                    ctx.transportPlaying = false;
                    ctx.inputBuffer = monIn1k.get();
                    ctx.inputStartSample = 0;
                    ate.renderNextBlock(ctx, out, 0);
                    blocksRendered.fetch_add(1, std::memory_order_relaxed);
                }
            });

            for (int step = 0; step < 60; ++step)
            {
                juce::Array<juce::var> dragChain;
                dragChain.add(makeFxVar("eq", true, {
                    { "low_gain", -3.0f + 0.05f * step }, { "high_gain", 1.0f + 0.05f * step }
                }));
                dragChain.add(makeFxVar("reverb", true, {
                    { "room_size", 0.45f }, { "decay", 0.8f + 0.05f * step }, { "mix", 0.25f }
                }));
                EXPECT(ate.setTrackFXChain(tid, juce::var(dragChain)));
                if ((step % 10) == 0)
                    ate.collectRetiredAssets();
            }

            stopAudio.store(true, std::memory_order_release);
            audioThread.join();
            EXPECT(blocksRendered.load() > 0);
        }

        // 1f. Deferred retirement GC frees all retired FX chains cleanly on UI thread
        ate.clearTrackFXChain(tid);
        EXPECT(ate.getTrackFXCount(tid) == 0);
        EXPECT(ate.getRetiredFxChainCount() >= 4);
        const int freed = ate.collectRetiredAssets();
        EXPECT(freed >= 4);
        EXPECT(ate.getRetiredFxChainCount() == 0);

        // 1g. ProjectState persistence round-trip for stable audio_track_<audioTrackId> FX key
        //     surviving MIDI import re-indexing, earlier-track deletion, AND legacy track_<idx> fallback!
        Project::ProjectState ps;
        ps.newProject();
        auto voxNode = ps.addAudioTrack("Lead Vox", 0, false);
        const int voxIdx = (int)voxNode.getProperty(Project::IDs::index);
        const int voxAudioId = (int)voxNode.getProperty(Project::IDs::audioTrackId);
        EXPECT(voxAudioId > 0);
        const juce::String stableKey = Project::ProjectState::getAudioTrackFxBusKey(voxAudioId);
        EXPECT(stableKey == "audio_track_" + juce::String(voxAudioId));

        juce::Array<juce::var> persistChain;
        persistChain.add(makeFxVar("eq", true, { { "high_gain", 4.0f } }));
        persistChain.add(makeFxVar("reverb", true, { { "room_size", 0.5f }, { "decay", 1.8f }, { "mix", 0.25f } }));
        const juce::String chainStr = juce::JSON::toString(juce::var(persistChain));
        ps.setFXChainForBus(stableKey, chainStr);

        // Re-setting identical JSON MUST be a no-op (must NOT push bogus UndoManager transaction!)
        ps.getUndoManager().clearUndoHistory();
        ps.setFXChainForBus(stableKey, chainStr);
        EXPECT(!ps.getUndoManager().canUndo());

        // Import a 2-track MIDI file -> shifts Lead Vox index from 4 to 2!
        const auto shiftMidiFile = tempDir.getChildFile("shift_fx_test.mid");
        {
            juce::MidiFile mf;
            mf.setTicksPerQuarterNote(960);
            juce::MidiMessageSequence s1, s2;
            s1.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
            s1.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0.0);
            s1.addEvent(juce::MidiMessage::noteOff(1, 60), 480.0);
            s2.addEvent(juce::MidiMessage::noteOn(2, 48, (juce::uint8)100), 0.0);
            s2.addEvent(juce::MidiMessage::noteOff(2, 48), 480.0);
            mf.addTrack(s1);
            mf.addTrack(s2);
            std::unique_ptr<juce::FileOutputStream> ms(shiftMidiFile.createOutputStream());
            EXPECT(ms && mf.writeTo(*ms));
        }
        ps.importMidiFile(shiftMidiFile);
        auto shiftedVox = ps.getAudioTrackNodeByAudioId(voxAudioId);
        EXPECT(shiftedVox.isValid());
        EXPECT((int)shiftedVox.getProperty(Project::IDs::index) == 2); // Shifted!

        // Delete MIDI track 0 -> shifts Lead Vox index AGAIN from 2 to 1!
        EXPECT(ps.removeTrack(0));
        shiftedVox = ps.getAudioTrackNodeByAudioId(voxAudioId);
        EXPECT((int)shiftedVox.getProperty(Project::IDs::index) == 1);

        // Save & reload `.mmg` -> Lead Vox STILL resolves its exact Vocal FX chain via stable audioTrackId!
        const auto projFile = tempDir.getChildFile("vocal_fx_persist.mmg");
        EXPECT(ps.saveProject(projFile));
        Project::ProjectState psReloaded;
        EXPECT(psReloaded.loadProject(projFile));
        const juce::String reloadedJson = psReloaded.getAudioTrackFXChain(voxAudioId, 1);
        EXPECT(reloadedJson.contains("\"reverb\""));
        EXPECT(ate.setTrackFXChainFromJsonString(tid, reloadedJson));
        EXPECT(ate.getTrackFXCount(tid) == 2);

        // Legacy fallback: an older `.mmg` that only saved under positional "track_<idx>" STILL hydrates!
        Project::ProjectState psLegacy;
        psLegacy.newProject();
        auto legacyVox = psLegacy.addAudioTrack("Legacy Vox", 0, false);
        const int legIdx = (int)legacyVox.getProperty(Project::IDs::index);
        const int legAudioId = (int)legacyVox.getProperty(Project::IDs::audioTrackId);
        psLegacy.setFXChainForBus("track_" + juce::String(legIdx), chainStr);
        EXPECT(psLegacy.getAudioTrackFXChain(legAudioId, legIdx).contains("\"reverb\""));
        juce::ignoreUnused(voxIdx);
    }

    //--------------------------------------------------------------------------
    // Part 2: Full Mixdown 24-Bit Stereo WAV Bounce (AudioEngine::renderToWavFile)
    //--------------------------------------------------------------------------
    {
        AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        engine.setNativeBpm(120.0);

        // Edge case: empty engine returns false and does not create an empty WAV file
        const auto emptyBounce = tempDir.getChildFile("empty_mix.wav");
        EXPECT(!engine.renderToWavFile(emptyBounce, sr, 24));
        EXPECT(!emptyBounce.existsAsFile());

        // Create MIDI sequence: C4 (261.63 Hz) on channel 1 for 0.50s (1 beat @ 120 BPM)
        // Note: MidiPlayer rounds totalDuration to 1 full bar (2.0s @ 120 BPM) when 4/4,
        // so let's place an Audio Clip starting at beat 4.0 (2.0s) lasting 0.80s -> ends at 2.80s (past MIDI!)
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(960);
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)115), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0 * 2.0); // 0.0s .. 1.0s
        midi.addTrack(seq);
        engine.loadMidiData(midi);
        engine.setPreferLiveTracksMix(true);
        if (auto* t0 = engine.getTrack(0))
        {
            t0->resetToDefaultSynth();
            t0->setVolume(0.75f);
        }

        // Add Audio Track with TWO clips:
        //   Clip A: 0.0s..0.80s @ 880 Hz (overlaps MIDI)
        //   Clip B: 2.0s..2.80s @ 880 Hz (extends PAST MIDI's 2.0s end!)
        auto& ate = engine.getAudioTrackEngine();
        const int voxTid = ate.addTrack("Lead Vocal");
        ate.setTrackVolume(voxTid, 0.8f);
        auto voxTone = makeSineBuffer(2, static_cast<int>(sr * 0.80), 880.0, sr, 0.45f);

        AudioClipData clipA;
        clipA.id = "bounce_clip_a";
        clipA.startBeats = 0.0;
        clipA.recordedBpm = 120.0;
        clipA.durationSeconds = 0.80;
        ate.addClipFromBuffer(voxTid, clipA, voxTone, sr);

        AudioClipData clipB;
        clipB.id = "bounce_clip_b";
        clipB.startBeats = 4.0; // 2.0s @ 120 BPM (extends past MIDI end to 2.80s!)
        clipB.recordedBpm = 120.0;
        clipB.durationSeconds = 0.80;
        ate.addClipFromBuffer(voxTid, clipB, voxTone, sr);

        // Attach live Reverb insert to Audio Track so 1.0s bounce tail captures vocal reverb!
        {
            juce::Array<juce::var> fx;
            fx.add(makeFxVar("reverb", true, {
                { "room_size", 0.78f }, { "damping", 0.35f }, { "mix", 0.40f }
            }));
            EXPECT(ate.setTrackFXChain(voxTid, juce::var(fx)));
        }

        // Enable Metronome Click at full volume -> MUST NEVER print into bounced WAV!
        ate.setClickEnabled(true);
        ate.setClickVolume(1.0f);

        // Put live engine into an active playing state at 0.35s BEFORE bounce to verify state restoration!
        engine.setPlaybackPosition(0.35);
        engine.play();
        EXPECT(engine.isPlaying());
        EXPECT_NEAR(engine.getPlaybackPosition(), 0.35, 0.01);

        // Helper to read bounced WAV into an AudioBuffer
        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        auto loadWav = [&](const juce::File& f, int& outBits, double& outSr, int& outCh) -> juce::AudioBuffer<float>
        {
            outBits = 0; outSr = 0.0; outCh = 0;
            std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(f));
            if (!r || r->lengthInSamples <= 0)
                return {};
            outBits = static_cast<int>(r->bitsPerSample);
            outSr = r->sampleRate;
            outCh = static_cast<int>(r->numChannels);
            juce::AudioBuffer<float> buf(outCh, static_cast<int>(r->lengthInSamples));
            r->read(&buf, 0, static_cast<int>(r->lengthInSamples), 0, true, true);
            return buf;
        };

        // 2a. Full combined mixdown bounce (MIDI + Audio Clips + Reverb FX, no click)
        const auto fullMixWav = tempDir.getChildFile("full_mix_24bit.wav");
        EXPECT(engine.renderToWavFile(fullMixWav, sr, 24));
        EXPECT(fullMixWav.existsAsFile());

        // Live engine state MUST be completely intact after offline bounce!
        EXPECT(engine.isPlaying());
        EXPECT_NEAR(engine.getPlaybackPosition(), 0.35, 0.02);
        EXPECT(ate.isClickEnabled());

        int bits = 0, ch = 0;
        double wavSr = 0.0;
        const auto fullBuf = loadWav(fullMixWav, bits, wavSr, ch);
        EXPECT(bits == 24);
        EXPECT(ch == 2);
        EXPECT_NEAR(wavSr, sr, 1.0);
        // Total duration: 2.80s content + 1.0s tail = 3.80s
        const double actualDurSec = static_cast<double>(fullBuf.getNumSamples()) / wavSr;
        EXPECT_NEAR(actualDurSec, 3.80, 0.03);

        // Window 1 (0.15s..0.65s): BOTH MIDI (261.63 Hz) AND Audio Clip A (880 Hz) present!
        const int w1Start = static_cast<int>(0.15 * sr);
        const int w1Len = static_cast<int>(0.50 * sr);
        const double fullMidiMag = dftMagnitudeAtHz(fullBuf.getReadPointer(0, w1Start), w1Len, sr, 261.63);
        const double fullVoxMag  = dftMagnitudeAtHz(fullBuf.getReadPointer(0, w1Start), w1Len, sr, 880.0);
        EXPECT(fullMidiMag > 0.05);
        EXPECT(fullVoxMag  > 0.08);

        // Window 2 (2.15s..2.65s, PAST MIDI end!): Clip B (880 Hz) present!
        const int w2Start = static_cast<int>(2.15 * sr);
        const int w2Len = static_cast<int>(0.50 * sr);
        EXPECT(dftMagnitudeAtHz(fullBuf.getReadPointer(0, w2Start), w2Len, sr, 880.0) > 0.08);

        // Window 3 (2.88s..3.18s, inside the 1.0s bounce tail after Clip B ends at 2.80s!): Reverb tail audible!
        const float bounceTailRms = fullBuf.getRMSLevel(0, static_cast<int>(2.88 * sr), static_cast<int>(0.30 * sr));
        EXPECT(bounceTailRms > 0.004f);

        // 2b. Verify Metronome Click NEVER prints into WAV: mute MIDI + Audio tracks with Click ON -> exact silence!
        engine.getTrack(0)->setMute(true);
        ate.setTrackMute(voxTid, true);
        const auto silentClickCheckWav = tempDir.getChildFile("no_click_check.wav");
        EXPECT(engine.renderToWavFile(silentClickCheckWav, sr, 24));
        const auto silentBuf = loadWav(silentClickCheckWav, bits, wavSr, ch);
        EXPECT(silentBuf.getMagnitude(0, 0, silentBuf.getNumSamples()) < 1e-5f);
        engine.getTrack(0)->setMute(false);
        ate.setTrackMute(voxTid, false);

        // 2c. Solo Audio Track -> MIDI (261.63 Hz) absent, Vocal (880 Hz) present!
        ate.setTrackSolo(voxTid, true);
        const auto soloVoxWav = tempDir.getChildFile("solo_vox.wav");
        EXPECT(engine.renderToWavFile(soloVoxWav, sr, 24));
        const auto soloVoxBuf = loadWav(soloVoxWav, bits, wavSr, ch);
        EXPECT(dftMagnitudeAtHz(soloVoxBuf.getReadPointer(0, w1Start), w1Len, sr, 261.63) < 0.005);
        EXPECT(dftMagnitudeAtHz(soloVoxBuf.getReadPointer(0, w1Start), w1Len, sr, 880.0) > 0.08);
        ate.setTrackSolo(voxTid, false);

        // 2d. Solo MIDI Track -> Vocal (880 Hz) absent, MIDI (261.63 Hz) present!
        engine.getTrack(0)->setSolo(true);
        const auto soloMidiWav = tempDir.getChildFile("solo_midi.wav");
        EXPECT(engine.renderToWavFile(soloMidiWav, sr, 24));
        const auto soloMidiBuf = loadWav(soloMidiWav, bits, wavSr, ch);
        EXPECT(dftMagnitudeAtHz(soloMidiBuf.getReadPointer(0, w1Start), w1Len, sr, 261.63) > 0.05);
        EXPECT(dftMagnitudeAtHz(soloMidiBuf.getReadPointer(0, w1Start), w1Len, sr, 880.0) < 0.005);
        engine.getTrack(0)->setSolo(false);

        // 2e. Tonal Balance 6-band EQ (-12 dB Bell at 880 Hz) & Master Gain (0.5x) measurably apply to bounce!
        ate.clearTrackFXChain(voxTid); // dry 880 Hz for crisp EQ measurement
        ate.setTrackSolo(voxTid, true);
        const auto flatEqWav = tempDir.getChildFile("flat_eq.wav");
        EXPECT(engine.renderToWavFile(flatEqWav, sr, 24));
        const auto flatBuf = loadWav(flatEqWav, bits, wavSr, ch);
        const double flat880 = dftMagnitudeAtHz(flatBuf.getReadPointer(0, w1Start), w1Len, sr, 880.0);

        auto& tbEq = engine.getTonalBalanceEQ();
        tbEq.setBypassed(false);
        tbEq.setBandEnabled(2, true);
        tbEq.setBandType(2, Audio::TonalBalanceEQProcessor::FilterType::Bell);
        tbEq.setBandFrequency(2, 880.0f);
        tbEq.setBandGain(2, -12.0f);
        tbEq.setBandQ(2, 1.5f);

        const auto cutEqWav = tempDir.getChildFile("cut_eq.wav");
        EXPECT(engine.renderToWavFile(cutEqWav, sr, 24));
        const auto cutBuf = loadWav(cutEqWav, bits, wavSr, ch);
        const double cut880 = dftMagnitudeAtHz(cutBuf.getReadPointer(0, w1Start), w1Len, sr, 880.0);
        EXPECT(cut880 < flat880 * 0.40); // -12 dB cut (~0.25x) clearly printed into bounce!
        tbEq.resetAllBands();

        // Master Gain 0.5x halves bounced amplitude
        engine.setMasterGain(0.5f);
        const auto halfGainWav = tempDir.getChildFile("half_gain.wav");
        EXPECT(engine.renderToWavFile(halfGainWav, sr, 24));
        const auto halfBuf = loadWav(halfGainWav, bits, wavSr, ch);
        const double half880 = dftMagnitudeAtHz(halfBuf.getReadPointer(0, w1Start), w1Len, sr, 880.0);
        EXPECT_NEAR(half880 / flat880, 0.5, 0.05);
        engine.setMasterGain(1.0f);
        ate.setTrackSolo(voxTid, false);

        // 2f. Master WAV + Audio Track mixdown mode
        auto masterRefBuf = makeSineBuffer(2, static_cast<int>(sr * 0.60), 220.0, sr, 0.35f);
        const auto masterRefFile = tempDir.getChildFile("master_backing.wav");
        EXPECT(writeWavFile(masterRefFile, *masterRefBuf, sr, 24));
        engine.stop();
        EXPECT(engine.loadAudioFile(masterRefFile));
        engine.setPreferLiveTracksMix(false);
        EXPECT(engine.isUsingAudioFilePlayback());

        const auto wavPlusVoxFile = tempDir.getChildFile("wav_plus_vox.wav");
        EXPECT(engine.renderToWavFile(wavPlusVoxFile, sr, 24));
        const auto wavPlusVoxBuf = loadWav(wavPlusVoxFile, bits, wavSr, ch);
        const int wRefStart = static_cast<int>(0.10 * sr);
        const int wRefLen = static_cast<int>(0.40 * sr);
        EXPECT(dftMagnitudeAtHz(wavPlusVoxBuf.getReadPointer(0, wRefStart), wRefLen, sr, 220.0) > 0.10);
        EXPECT(dftMagnitudeAtHz(wavPlusVoxBuf.getReadPointer(0, wRefStart), wRefLen, sr, 880.0) > 0.10);

        // 2g. Cross-sample-rate bounce (live 48 kHz -> offline 44.1 kHz 24-bit) + MPC 16-Pad custom sample in MIDI mixdown
        engine.setPreferLiveTracksMix(true);
        auto padWavBuf = makeSineBuffer(2, static_cast<int>(sr * 0.40), 1320.0, sr, 0.7f);
        const auto padWavFile = tempDir.getChildFile("mpc_pad_1320.wav");
        EXPECT(writeWavFile(padWavFile, *padWavBuf, sr, 24));
        EXPECT(engine.loadMpcPadSample(0, padWavFile, "TonePad", 60));
        engine.getMpcPadSampler().setPadMidiNote(0, 60);
        engine.setMpcPadPlaybackTrack(0);

        const auto mpcCrossSrWav = tempDir.getChildFile("mpc_44100_mix.wav");
        EXPECT(engine.renderToWavFile(mpcCrossSrWav, 44100.0, 24));
        const auto mpcBuf = loadWav(mpcCrossSrWav, bits, wavSr, ch);
        EXPECT(bits == 24);
        EXPECT(ch == 2);
        EXPECT_NEAR(wavSr, 44100.0, 1.0);
        const int w44Start = static_cast<int>(0.05 * 44100.0);
        const int w44Len = static_cast<int>(0.30 * 44100.0);
        // Both MPC Pad 0 custom sample (1320 Hz triggered by MIDI note 60) AND Audio Track (880 Hz) present at 44.1 kHz!
        EXPECT(dftMagnitudeAtHz(mpcBuf.getReadPointer(0, w44Start), w44Len, 44100.0, 1320.0) > 0.08);
        EXPECT(dftMagnitudeAtHz(mpcBuf.getReadPointer(0, w44Start), w44Len, 44100.0, 880.0) > 0.08);
        engine.setMpcPadPlaybackTrack(-1);

        // 2h. Offline bounce edge-case hardening:
        //     - Meters cleanly cleared to 0 after offline bounce when transport is Stopped
        //     - Refuses bounce cleanly while active audio recording is running
        //     - Refuses bounce cleanly if backing Master WAV was deleted and no clips exist
        EXPECT(!engine.isPlaying());
        EXPECT(ate.getTrackMeters(voxTid).outputPeak == 0.0f);

        ate.setTrackArmed(voxTid, true);
        EXPECT(engine.startAudioRecording(tempDir.getChildFile("rec_guard")));
        EXPECT(engine.isAudioRecording());
        const auto blockedRecWav = tempDir.getChildFile("blocked_during_rec.wav");
        EXPECT(!engine.renderToWavFile(blockedRecWav, sr, 24));
        EXPECT(!blockedRecWav.existsAsFile());
        engine.stopAudioRecording(false);
        ate.setTrackArmed(voxTid, false);

        // Missing Master WAV file with zero clips -> must return false instead of writing silent WAV
        {
            AudioEngine missingWavEngine;
            missingWavEngine.prepareToPlay(blockSize, sr);
            const auto doomedWav = tempDir.getChildFile("doomed_backing.wav");
            EXPECT(writeWavFile(doomedWav, *masterRefBuf, sr, 24));
            EXPECT(missingWavEngine.loadAudioFile(doomedWav));
            missingWavEngine.setPreferLiveTracksMix(false);
            EXPECT(doomedWav.deleteFile());
            const auto shouldFailOut = tempDir.getChildFile("should_fail_missing_wav.wav");
            EXPECT(!missingWavEngine.renderToWavFile(shouldFailOut, sr, 24));
            EXPECT(!shouldFailOut.existsAsFile());
        }
    }

    tempDir.deleteRecursively();
}

//==============================================================================
void testIndependentAudioInputCrossSampleRateAndRingSafety()
{
    using namespace mmg;

    // 1. Cross-sample-rate SRC accuracy: 96 kHz 8-channel input -> 48 kHz engine (e.g. Portacapture X8 -> Focusrite)
    {
        IndependentAudioInput indep;
        const double srcSr = 96000.0;
        const double dstSr = 48000.0;
        const int numCh = 8;
        const int outBlock = 512;
        const int inChunk = 1024; // exact 2:1 rate matching 512 @ 48 kHz

        indep.prepareForSyntheticInput(srcSr, numCh, "Tascam Portacapture X8", 960);
        EXPECT(indep.isActive());
        EXPECT(indep.getNativeSampleRate() == srcSr);
        EXPECT(indep.getNumChannels() == numCh);
        EXPECT(indep.getEstimatedInputLatencySamples(dstSr) > 0);
        EXPECT(indep.getChannelNames().size() == numCh);

        // Prime ring with ~20 ms (1920 frames @ 96 kHz) then stream 40 blocks
        const int totalOutBlocks = 45;
        juce::AudioBuffer<float> capturedOut(numCh, totalOutBlocks * outBlock);
        capturedOut.clear();

        int64_t srcSampleIdx = 0;
        auto pushSrcBlock = [&](int frames)
        {
            juce::AudioBuffer<float> inBuf(numCh, frames);
            inBuf.clear();
            for (int i = 0; i < frames; ++i)
            {
                const double t = static_cast<double>(srcSampleIdx + i) / srcSr;
                inBuf.setSample(0, i, 0.7f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 440.0 * t)));
                inBuf.setSample(1, i, 0.6f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 880.0 * t)));
                // Channel 2 intentionally silent to verify zero cross-channel bleed
                inBuf.setSample(7, i, 0.5f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 660.0 * t)));
            }
            srcSampleIdx += frames;
            indep.pushSyntheticSamples(inBuf, 0, frames);
        };

        pushSrcBlock(1920); // ~20 ms initial prime

        juce::AudioBuffer<float> pullScratch(numCh, outBlock);
        for (int b = 0; b < totalOutBlocks; ++b)
        {
            pushSrcBlock(inChunk);
            const int gotCh = indep.pullResampledBlock(pullScratch, outBlock, dstSr);
            EXPECT(gotCh == numCh);
            for (int ch = 0; ch < numCh; ++ch)
                capturedOut.copyFrom(ch, b * outBlock, pullScratch, ch, 0, outBlock);
        }

        // Verify steady-state DFT (skip first 4 blocks for startup prime/settling)
        const int winStart = outBlock * 4;
        const int winLen = outBlock * 36;
        EXPECT(dftMagnitudeAtHz(capturedOut.getReadPointer(0, winStart), winLen, dstSr, 440.0) > 0.30);
        EXPECT(dftMagnitudeAtHz(capturedOut.getReadPointer(0, winStart), winLen, dstSr, 880.0) < 0.02);
        EXPECT(dftMagnitudeAtHz(capturedOut.getReadPointer(0, winStart), winLen, dstSr, 220.0) < 0.02);

        EXPECT(dftMagnitudeAtHz(capturedOut.getReadPointer(1, winStart), winLen, dstSr, 880.0) > 0.25);
        EXPECT(dftMagnitudeAtHz(capturedOut.getReadPointer(1, winStart), winLen, dstSr, 440.0) < 0.02);

        EXPECT(capturedOut.getMagnitude(2, winStart, winLen) < 1e-6f);
        EXPECT(dftMagnitudeAtHz(capturedOut.getReadPointer(7, winStart), winLen, dstSr, 660.0) > 0.20);
        EXPECT(indep.getLiveInputPeak() > 0.6f);
        EXPECT(indep.getUnderflowCount() == 0);
        indep.stopSyntheticInput();
        EXPECT(!indep.isActive());
    }

    // 2. Fractional upsampling SRC accuracy: 44.1 kHz -> 48 kHz (e.g. USB mic @ 44.1 kHz -> 48 kHz output)
    {
        IndependentAudioInput indep;
        const double srcSr = 44100.0;
        const double dstSr = 48000.0;
        const int outBlock = 512;
        indep.prepareForSyntheticInput(srcSr, 2, "USB Mic 44.1k", 441);

        int64_t srcIdx = 0;
        double srcAccum = 0.0;
        auto pushFrames = [&](int frames)
        {
            juce::AudioBuffer<float> inBuf(2, frames);
            for (int i = 0; i < frames; ++i)
            {
                const double t = static_cast<double>(srcIdx + i) / srcSr;
                const float v = 0.75f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 1000.0 * t));
                inBuf.setSample(0, i, v);
                inBuf.setSample(1, i, v);
            }
            srcIdx += frames;
            indep.pushSyntheticSamples(inBuf, 0, frames);
        };

        pushFrames(960); // ~21 ms prime

        const int totalBlocks = 40;
        juce::AudioBuffer<float> outAll(2, totalBlocks * outBlock);
        juce::AudioBuffer<float> blk(2, outBlock);
        for (int b = 0; b < totalBlocks; ++b)
        {
            srcAccum += static_cast<double>(outBlock) * (srcSr / dstSr);
            const int toPush = static_cast<int>(std::floor(srcAccum));
            srcAccum -= static_cast<double>(toPush);
            pushFrames(toPush);

            EXPECT(indep.pullResampledBlock(blk, outBlock, dstSr) == 2);
            outAll.copyFrom(0, b * outBlock, blk, 0, 0, outBlock);
        }

        const int winStart = outBlock * 4;
        const int winLen = outBlock * 32;
        const double mag1000 = dftMagnitudeAtHz(outAll.getReadPointer(0, winStart), winLen, dstSr, 1000.0);
        const double magUnresampled = dftMagnitudeAtHz(outAll.getReadPointer(0, winStart), winLen, dstSr, 1000.0 * (dstSr / srcSr));
        EXPECT(mag1000 > 0.32);
        EXPECT(magUnresampled < 0.02);
        indep.stopSyntheticInput();
    }

    // 3. SPSC ring buffer underflow (clean silence, zero NaN) & overflow (drops oldest, recovers cleanly)
    {
        IndependentAudioInput indep;
        indep.prepareForSyntheticInput(48000.0, 2, "RingStress", 480);

        // Underflow before any push: clean silence, no NaN
        juce::AudioBuffer<float> out(2, 512);
        for (int i = 0; i < 6; ++i)
        {
            out.clear();
            EXPECT(indep.pullResampledBlock(out, 512, 48000.0) == 2);
            EXPECT(out.getMagnitude(0, 0, 512) == 0.0f);
        }

        // Prime, then drain past empty to trigger explicit underflow counter
        auto tone = makeSineBuffer(2, 1200, 500.0, 48000.0, 0.5f);
        indep.pushSyntheticSamples(*tone, 0, 1200);
        for (int i = 0; i < 8; ++i)
        {
            EXPECT(indep.pullResampledBlock(out, 512, 48000.0) == 2);
            for (int s = 0; s < 512; ++s)
                EXPECT(std::isfinite(out.getSample(0, s)));
        }
        EXPECT(indep.getUnderflowCount() >= 1);

        // Overflow stress: push 28000 frames (> 4x target fill) then pull -> oldest dropped, ring stays bounded & finite
        auto burst = makeSineBuffer(2, 4000, 440.0, 48000.0, 0.6f);
        for (int k = 0; k < 7; ++k)
            indep.pushSyntheticSamples(*burst, 0, 4000);
        EXPECT(indep.pullResampledBlock(out, 512, 48000.0) == 2);
        EXPECT(indep.getOverflowCount() >= 1);
        EXPECT(indep.getRingAvailableFrames() < 4096);
        EXPECT(out.getMagnitude(0, 0, 512) > 0.3f);
        for (int s = 0; s < 512; ++s)
            EXPECT(std::isfinite(out.getSample(0, s)));

        indep.stopSyntheticInput();
    }

    // 4. End-to-end AudioEngine integration: 96 kHz independent input -> 48 kHz engine
    //    Verifies live peak meter, [I] Monitor output, and [R] 24-bit WAV recording + latency compensation
    {
        const double srcSr = 96000.0;
        const double dstSr = 48000.0;
        const int outBlock = 512;

        auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                           .getChildFile("apollo_indep_input_test_" + juce::Uuid().toString().substring(0, 8));
        tempDir.createDirectory();

        AudioEngine engine;
        engine.prepareToPlay(outBlock, dstSr);
        engine.setNativeBpm(120.0);

        engine.getIndependentAudioInput().prepareForSyntheticInput(srcSr, 4, "Portacapture X8", 960);
        EXPECT(engine.isUsingIndependentInput());
        EXPECT(engine.getActiveInputDeviceName() == "Portacapture X8");
        EXPECT_NEAR(engine.getActiveInputSampleRate(), srcSr, 0.1);
        EXPECT(engine.getActiveInputChannelCount() == 4);
        EXPECT(engine.getAvailableInputChannelNames().size() == 4);
        EXPECT(engine.getInputLatencySamples() > 0);

        auto& ate = engine.getAudioTrackEngine();
        const int tid = ate.addTrack("Portacapture Vox");
        ate.setTrackInputChannel(tid, 0, false);
        ate.setTrackArmed(tid, true);
        ate.setTrackMonitorMode(tid, AudioMonitorMode::In);
        ate.setTrackVolume(tid, 1.0f);

        int64_t srcIdx = 0;
        auto push96kTone = [&](int frames)
        {
            juce::AudioBuffer<float> inBuf(4, frames);
            inBuf.clear();
            for (int i = 0; i < frames; ++i)
            {
                const double t = static_cast<double>(srcIdx + i) / srcSr;
                inBuf.setSample(0, i, 0.65f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 440.0 * t)));
            }
            srcIdx += frames;
            engine.getIndependentAudioInput().pushSyntheticSamples(inBuf, 0, frames);
        };

        // Prime + verify stopped-transport live [I] monitoring & input peak metering
        push96kTone(2048);
        juce::AudioBuffer<float> monOut(2, outBlock * 16);
        monOut.clear();
        for (int b = 0; b < 16; ++b)
        {
            push96kTone(1024);
            juce::AudioBuffer<float> blk(2, outBlock);
            juce::AudioSourceChannelInfo info(&blk, 0, outBlock);
            engine.getNextAudioBlock(info);
            monOut.copyFrom(0, b * outBlock, blk, 0, 0, outBlock);
            monOut.copyFrom(1, b * outBlock, blk, 1, 0, outBlock);
        }

        EXPECT(engine.getLiveInputPeakLevel() > 0.5f);
        EXPECT(ate.getTrackMeters(tid).inputPeak > 0.5f);
        EXPECT(dftMagnitudeAtHz(monOut.getReadPointer(0, outBlock * 2), outBlock * 12, dstSr, 440.0) > 0.25);

        // Record 24-bit WAV via independent cross-rate input with automatic latency compensation
        engine.setPlaybackPosition(0.0);
        EXPECT(engine.startAudioRecording(tempDir));
        EXPECT(engine.isAudioRecording());
        for (int b = 0; b < 24; ++b)
        {
            push96kTone(1024);
            juce::AudioBuffer<float> blk(2, outBlock);
            juce::AudioSourceChannelInfo info(&blk, 0, outBlock);
            engine.getNextAudioBlock(info);
        }
        auto clips = engine.stopAudioRecording(true);
        engine.stop();
        EXPECT(clips.size() == 1);
        if (clips.size() == 1)
        {
            const auto& clip = clips[0].second;
            const juce::File wavFile(clip.filePath);
            EXPECT(wavFile.existsAsFile());
            EXPECT(clip.sourceOffsetSeconds > 0.0); // Independent input latency compensated!

            juce::AudioFormatManager fm;
            fm.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(wavFile));
            EXPECT(r != nullptr);
            if (r)
            {
                EXPECT(r->bitsPerSample == 24);
                EXPECT_NEAR(r->sampleRate, dstSr, 1.0);
                juce::AudioBuffer<float> wavBuf(static_cast<int>(r->numChannels), static_cast<int>(r->lengthInSamples));
                r->read(&wavBuf, 0, static_cast<int>(r->lengthInSamples), 0, true, true);
                const int wStart = juce::jmin(static_cast<int>(r->lengthInSamples) / 4, 2048);
                const int wLen = juce::jmax(512, static_cast<int>(r->lengthInSamples) - wStart - 512);
                EXPECT(dftMagnitudeAtHz(wavBuf.getReadPointer(0, wStart), wLen, dstSr, 440.0) > 0.25);
            }
        }

        engine.getIndependentAudioInput().stopSyntheticInput();
        EXPECT(!engine.isUsingIndependentInput());
        EXPECT(engine.getLiveInputPeakLevel() == 0.0f);
        tempDir.deleteRecursively();
    }

    // 5. Bluetooth heuristic + bounded Windows capture enumeration & teardown safety
    {
        EXPECT(AudioEngine::isLikelyBluetoothDeviceName("Headphones (AirPods Pro Stereo)"));
        EXPECT(AudioEngine::isLikelyBluetoothDeviceName("Headset (WH-1000XM5 Hands-Free AG Audio)"));
        EXPECT(AudioEngine::isLikelyBluetoothDeviceName("Bluetooth Audio Renderer"));
        EXPECT(!AudioEngine::isLikelyBluetoothDeviceName("Analogue 1 + 2 (Focusrite USB Audio)"));
        EXPECT(!AudioEngine::isLikelyBluetoothDeviceName("Portacapture X8 (TEAC Corporation)"));
        EXPECT(!AudioEngine::isLikelyBluetoothDeviceName("Speakers (Focusrite USB Audio)"));

        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        const auto devices = IndependentAudioInput::enumerateWindowsCaptureDevices(1500);
        const double enumMs = juce::Time::getMillisecondCounterHiRes() - t0;
        EXPECT(enumMs < 2000.0);
        for (const auto& d : devices)
        {
            EXPECT(d.name.isNotEmpty());
            if (!d.isAsio)
            {
                EXPECT(d.nativeSampleRate > 0.0);
                EXPECT(d.numChannels > 0);
            }
        }

        IndependentAudioInput idle;
        const auto tStop0 = juce::Time::getMillisecondCounterHiRes();
        idle.stop();
        idle.stop();
        const double stopMs = juce::Time::getMillisecondCounterHiRes() - tStop0;
        EXPECT(stopMs < 100.0);
    }

    // 6. Per-channel live peak metering & hottest channel index tracking (synthetic multi-channel)
    {
        AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        engine.getIndependentAudioInput().prepareForSyntheticInput(48000.0, 8, "MultiCh8", 256);

        juce::AudioBuffer<float> chBuf(8, 512);
        chBuf.clear();
        for (int i = 0; i < 512; ++i)
        {
            chBuf.setSample(2, i, 0.25f * static_cast<float>(std::sin(0.1 * i)));
            chBuf.setSample(5, i, 0.72f * static_cast<float>(std::sin(0.1 * i)));
        }
        engine.getIndependentAudioInput().pushSyntheticSamples(chBuf, 0, 512);
        EXPECT(engine.getLiveInputPeakChannel() == 5);
        EXPECT(engine.getIndependentAudioInput().getChannelPeak(5) > 0.65f);
        EXPECT(engine.getIndependentAudioInput().getChannelPeak(2) > 0.20f);
        EXPECT(engine.getIndependentAudioInput().getChannelPeak(0) < 1e-6f);

        engine.getIndependentAudioInput().stopSyntheticInput();
        EXPECT(engine.getLiveInputPeakChannel() == -1);
    }

    // 7. Live Windows ASIO + WASAPI cross-device capture integration (runs against any connected
    //    independent ASIO hardware that does NOT collide with the active WASAPI output interface)
    {
        AudioEngine engine;
        engine.setSelectedMidiInputId("none");
        const juce::String initErr = engine.initialise();
        if (initErr.isEmpty())
        {
            const auto allDevices = engine.getAvailableIndependentInputDevices();
            std::vector<CaptureDeviceInfo> asioCandidates;
            for (const auto& d : allDevices)
            {
                if (!d.isAsio || d.name.toLowerCase().contains("realtek"))
                    continue;
                if (d.name.toLowerCase().contains("portacapture"))
                    asioCandidates.insert(asioCandidates.begin(), d);
                else
                    asioCandidates.push_back(d);
            }

            // Verify JUCE AudioDeviceManager also exposes native ASIO device type
            bool hasJuceAsioType = false;
            for (auto* dt : engine.getDeviceManager().getAvailableDeviceTypes())
                if (dt != nullptr && dt->getTypeName().equalsIgnoreCase("ASIO"))
                    hasJuceAsioType = true;
            EXPECT(hasJuceAsioType);

            if (!asioCandidates.empty())
            {
                // Verify skipAsioDriverNames cleanly excludes the named ASIO driver
                const auto& firstAsio = asioCandidates.front();
                const auto filtered = IndependentAudioInput::enumerateWindowsCaptureDevices(
                    2500, juce::StringArray(firstAsio.name));
                bool foundSkipped = false;
                for (const auto& fd : filtered)
                    if (fd.id.equalsIgnoreCase(firstAsio.id))
                        foundSkipped = true;
                EXPECT(!foundSkipped);

                struct CallbackProbe : public juce::AudioIODeviceCallback
                {
                    std::atomic<int> calls { 0 };
                    void audioDeviceAboutToStart(juce::AudioIODevice*) override {}
                    void audioDeviceStopped() override {}
                    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const*, int, int,
                                                          const juce::AudioIODeviceCallbackContext&) override
                    {
                        calls.fetch_add(1, std::memory_order_relaxed);
                    }
                } cbProbe;
                engine.getDeviceManager().addAudioCallback(&cbProbe);

                // Pick the first physically connected ASIO capture device (registry may list unplugged drivers)
                const CaptureDeviceInfo* activeAsio = nullptr;
                for (const auto& cand : asioCandidates)
                {
                    if (engine.setIndependentInputDevice(cand.id).isEmpty())
                    {
                        activeAsio = &cand;
                        break;
                    }
                }

                if (activeAsio != nullptr)
                {
                    EXPECT(engine.isUsingIndependentInput());
                    EXPECT(engine.isUsingAsioIndependentInput());
                    EXPECT(engine.getActiveInputChannelCount() > 0);
                    EXPECT(engine.getAvailableInputChannelNames().size() == engine.getActiveInputChannelCount());

                    // Re-enumerating while ASIO is actively streaming MUST reuse cached info
                    // and MUST NOT stall or disrupt the active main WASAPI output stream!
                    const auto duringStream = engine.getAvailableIndependentInputDevices();
                    bool stillListed = false;
                    for (const auto& dd : duringStream)
                        if (dd.id.equalsIgnoreCase(activeAsio->id))
                            stillListed = true;
                    EXPECT(stillListed);
                    EXPECT(engine.isUsingAsioIndependentInput());

                    cbProbe.calls.store(0);
                    // Wait briefly for ASIO live per-channel peaks to populate, then route to hottest active channel
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    const int hotIdx = juce::jmax(0, engine.getLiveInputPeakChannel());

                    // Wire an Audio Track with Monitor = In and let live hardware callbacks flow for 250 ms
                    auto& ate = engine.getAudioTrackEngine();
                    const int tid = ate.addTrack("Live ASIO Test");
                    ate.setTrackInputChannel(tid, hotIdx, false);
                    ate.setTrackMonitorMode(tid, AudioMonitorMode::In);
                    ate.setTrackArmed(tid, true);
                    ate.setTrackVolume(tid, 1.0f);
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));

                    const int postEnumCallbacks = cbProbe.calls.load();
                    EXPECT(postEnumCallbacks > 0);

                    const auto liveMeters = ate.getTrackMeters(tid);
                    const float masterPk = engine.getMasterPeakLevel();
                    EXPECT(std::isfinite(liveMeters.inputPeak));
                    EXPECT(std::isfinite(liveMeters.outputPeak));
                    EXPECT(std::isfinite(masterPk));
                    if (engine.getLiveInputPeakLevel() > 1e-4f)
                    {
                        EXPECT(liveMeters.inputPeak > 0.0f);
                        EXPECT(liveMeters.outputPeak > 0.0f);
                    }

                    // Verify real live 24-bit WAV recording from the active ASIO capture device
                    auto liveRecDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                          .getChildFile("apollo_live_asio_rec_" + juce::Uuid().toString().substring(0, 8));
                    liveRecDir.createDirectory();
                    EXPECT(engine.startAudioRecording(liveRecDir));
                    std::this_thread::sleep_for(std::chrono::milliseconds(220));
                    auto liveClips = engine.stopAudioRecording(true);
                    engine.stop();
                    EXPECT(liveClips.size() == 1);
                    int64_t liveRecordedFrames = 0;
                    if (liveClips.size() == 1)
                    {
                        const juce::File wavF(liveClips[0].second.filePath);
                        EXPECT(wavF.existsAsFile());
                        juce::AudioFormatManager fm;
                        fm.registerBasicFormats();
                        if (auto r = std::unique_ptr<juce::AudioFormatReader>(fm.createReaderFor(wavF)))
                        {
                            EXPECT(r->bitsPerSample == 24);
                            EXPECT(r->lengthInSamples > 0);
                            liveRecordedFrames = r->lengthInSamples;
                        }
                    }
                    liveRecDir.deleteRecursively();

                    juce::String chPeaksStr;
                    const int nCh = engine.getActiveInputChannelCount();
                    for (int c = 0; c < nCh; ++c)
                    {
                        if (c > 0) chPeaksStr += ",";
                        chPeaksStr += juce::String(engine.getIndependentAudioInput().getChannelPeak(c), 4);
                    }
                    std::cout << "[ASIO-INDEP] Streaming live from " << engine.getActiveInputDeviceName()
                              << " (" << engine.getActiveInputSampleRate() << " Hz, "
                              << nCh << " ch, callbacks=" << postEnumCallbacks
                              << ", rawPeak=" << engine.getLiveInputPeakLevel()
                              << ", hotCh=" << (hotIdx + 1)
                              << ", chPeaks=[" << chPeaksStr << "]"
                              << ", trackInPeak=" << liveMeters.inputPeak
                              << ", masterPeak=" << masterPk
                              << ", recordedFrames=" << liveRecordedFrames << ")" << std::endl;

                    // 7b. Live ASIO handoff: while an ASIO driver is actively streaming in IndependentAudioInput,
                    //     switch AudioDeviceManager directly to native ASIO and open the SAME ASIO driver!
                    //     audioDeviceStopped() MUST synchronously release IndependentAudioInput BEFORE JUCE
                    //     calls IASIO::init(), avoiding any single-client ASIO double-open collision.
                    std::unique_ptr<juce::XmlElement> savedAsioXml;
                    {
                        const juce::String activeAsioName = engine.getActiveInputDeviceName();
                        engine.getDeviceManager().setCurrentAudioDeviceType("ASIO", true);
                        EXPECT(!engine.isUsingAsioIndependentInput());

                        juce::AudioDeviceManager::AudioDeviceSetup asioSetup;
                        asioSetup.outputDeviceName = activeAsioName;
                        asioSetup.inputDeviceName = activeAsioName;
                        asioSetup.useDefaultInputChannels = false;
                        asioSetup.useDefaultOutputChannels = false;
                        asioSetup.inputChannels.setRange(0, 2, true);
                        asioSetup.outputChannels.setRange(0, 2, true);
                        const juce::String handoffErr = engine.getDeviceManager().setAudioDeviceSetup(asioSetup, true);
                        EXPECT(handoffErr.isEmpty());
                        auto* mainAsioDev = engine.getDeviceManager().getCurrentAudioDevice();
                        EXPECT(mainAsioDev != nullptr);
                        if (mainAsioDev != nullptr)
                        {
                            EXPECT(mainAsioDev->getTypeName().equalsIgnoreCase("ASIO"));
                            EXPECT(mainAsioDev->getName().equalsIgnoreCase(activeAsioName));
                            EXPECT(mainAsioDev->getActiveInputChannels().countNumberOfSetBits() >= 2);
                            EXPECT(!engine.isUsingAsioIndependentInput());
                            EXPECT(engine.getSelectedIndependentInputId().isEmpty());
                            savedAsioXml = engine.getDeviceManager().createStateXml();
                        }

                        std::cout << "[ASIO-HANDOFF] Switched live Independent ASIO -> JUCE native ASIO ("
                                  << activeAsioName << ", err=" << (handoffErr.isEmpty() ? "OK" : handoffErr)
                                  << ")" << std::endl;

                        // Switch back to Windows Audio and re-open Independent ASIO capture cleanly
                        engine.getDeviceManager().setCurrentAudioDeviceType("Windows Audio", true);
                        EXPECT(engine.setIndependentInputDevice(activeAsio->id).isEmpty());
                        EXPECT(engine.isUsingAsioIndependentInput());
                    }

                    // Cleanly switch back to Same-as-Output mode
                    EXPECT(engine.setIndependentInputDevice({}).isEmpty());
                    EXPECT(!engine.isUsingIndependentInput());
                    EXPECT(!engine.isUsingAsioIndependentInput());
                    EXPECT(engine.getLastAudioInputError().isEmpty());

                    engine.getDeviceManager().removeAudioCallback(&cbProbe);
                    engine.shutdown();

                    // 7c. Saved ASIO DEVICESETUP boot: AudioEngine::initialise(savedAsioXml) MUST NOT
                    //     run probeWindowsWasapiCaptureResponsive() against an ASIO-only device!
                    if (savedAsioXml != nullptr)
                    {
                        AudioEngine asioBootEngine;
                        asioBootEngine.setSelectedMidiInputId("none");
                        const juce::String asioBootErr = asioBootEngine.initialise(savedAsioXml.get());
                        EXPECT(asioBootErr.isEmpty());
                        auto* bootedDev = asioBootEngine.getDeviceManager().getCurrentAudioDevice();
                        EXPECT(bootedDev != nullptr);
                        if (bootedDev != nullptr)
                        {
                            EXPECT(bootedDev->getTypeName().equalsIgnoreCase("ASIO"));
                            EXPECT(bootedDev->getActiveInputChannels().countNumberOfSetBits() >= 2);
                            std::cout << "[ASIO-BOOT] Restored saved ASIO state cleanly: "
                                      << bootedDev->getName() << " ("
                                      << bootedDev->getActiveInputChannels().countNumberOfSetBits()
                                      << " in / "
                                      << bootedDev->getActiveOutputChannels().countNumberOfSetBits()
                                      << " out)" << std::endl;
                        }
                        asioBootEngine.shutdown();
                    }
                }
                else
                {
                    engine.getDeviceManager().removeAudioCallback(&cbProbe);
                    engine.shutdown();
                }
            }
            else
            {
                engine.shutdown();
            }
        }
    }

    // 8. Error propagation, clearLastError, and oversized audio callback block safety
    {
        AudioEngine engine;
        engine.prepareToPlay(256, 48000.0);

        // Selecting a bogus ASIO CLSID reports a clear error through both IndependentAudioInput and AudioEngine
        const juce::String badErr = engine.setIndependentInputDevice("asio://{00000000-0000-0000-0000-000000000000}");
        EXPECT(badErr.isNotEmpty());
        EXPECT(engine.getLastAudioInputError().isNotEmpty());
        EXPECT(engine.getIndependentAudioInput().getLastError().isNotEmpty());

        // Switching back to Same-as-Output clears both engine & independent input error state
        EXPECT(engine.setIndependentInputDevice({}).isEmpty());
        EXPECT(engine.getLastAudioInputError().isEmpty());
        EXPECT(engine.getIndependentAudioInput().getLastError().isEmpty());

        // Oversized callback block (2048 samples > prepareToPlay 256) with 8-channel independent input
        engine.getIndependentAudioInput().prepareForSyntheticInput(48000.0, 8, "Oversize8Ch", 512);
        auto bigTone = makeSineBuffer(8, 4096, 440.0, 48000.0, 0.5f);
        engine.getIndependentAudioInput().pushSyntheticSamples(*bigTone, 0, 4096);

        auto& ate = engine.getAudioTrackEngine();
        const int tid = ate.addTrack("OversizeTrack");
        ate.setTrackInputChannel(tid, 6, false); // Ch 7 (index 6)
        ate.setTrackMonitorMode(tid, AudioMonitorMode::In);
        ate.setTrackVolume(tid, 1.0f);

        juce::AudioBuffer<float> outBuf(2, 2048);
        outBuf.clear();
        float* outPtrs[2] = { outBuf.getWritePointer(0), outBuf.getWritePointer(1) };
        juce::AudioIODeviceCallbackContext dummyCtx;
        engine.audioDeviceIOCallbackWithContext(nullptr, 0, outPtrs, 2, 2048, dummyCtx);
        EXPECT(outBuf.getMagnitude(0, 0, 2048) > 0.25f);
        EXPECT(ate.getTrackMeters(tid).inputPeak > 0.25f);

        engine.getIndependentAudioInput().stopSyntheticInput();
    }

    // 9. Metronome Click MUST stay audible in live speaker output while NEVER bleeding into
    //    VisualizationListener / MPC Resample tap, and live hardware input MUST be delivered cleanly!
    {
        AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        engine.setNativeBpm(120.0);
        engine.getAudioTrackEngine().setClickEnabled(true);
        engine.getAudioTrackEngine().setClickVolume(1.0f);

        struct TapProbe : public AudioEngine::VisualizationListener
        {
            float maxMasterTapPeak = 0.0f;
            float maxInputCh1TapPeak = 0.0f;
            void audioSamplesReady(const float*, const float*, int) override {}
            void audioSamplesAndInputReady(const float* masterLeft,
                                           const float* masterRight,
                                           const juce::AudioBuffer<float>* hwIn,
                                           int inStart,
                                           int n) override
            {
                for (int i = 0; i < n; ++i)
                {
                    if (masterLeft)  maxMasterTapPeak = juce::jmax(maxMasterTapPeak, std::abs(masterLeft[i]));
                    if (masterRight) maxMasterTapPeak = juce::jmax(maxMasterTapPeak, std::abs(masterRight[i]));
                }
                if (hwIn != nullptr && hwIn->getNumChannels() > 1 && inStart >= 0 && inStart + n <= hwIn->getNumSamples())
                    maxInputCh1TapPeak = juce::jmax(maxInputCh1TapPeak, hwIn->getMagnitude(1, inStart, n));
            }
        } probe;

        engine.addVisualizationListener(&probe);
        engine.play();

        std::vector<float> inCh0(512, 0.0f);
        std::vector<float> inCh1(512, 0.42f); // Simulated mic on Ch 2
        const float* inPtrs[2] = { inCh0.data(), inCh1.data() };
        juce::AudioBuffer<float> outBuf(2, 512);
        outBuf.clear();
        float* outPtrs[2] = { outBuf.getWritePointer(0), outBuf.getWritePointer(1) };
        juce::AudioIODeviceCallbackContext dummyCtx {};

        engine.audioDeviceIOCallbackWithContext(inPtrs, 2, outPtrs, 2, 512, dummyCtx);
        engine.removeVisualizationListener(&probe);
        engine.stop();

        // Speaker output MUST contain the audible metronome downbeat click
        EXPECT(outBuf.getMagnitude(0, 0, 512) > 0.15f);
        // Master resample tap MUST have ZERO metronome click bleed
        EXPECT(probe.maxMasterTapPeak < 1e-5f);
        // Hardware input tap MUST cleanly deliver Ch 2 vocal signal (+0.42)
        EXPECT_NEAR(probe.maxInputCh1TapPeak, 0.42f, 0.01f);
    }
}

void testSlice16aStemLoudnessGainTrimLiveClipFiltersAndLooplet()
{
    std::cout << "[TEST 17] Slice 16A: StemLoudnessAnalyzer, Pre-Fader GainTrim, Live Clip Gain, Continuous HPF/LPF & Looplet..." << std::endl;

    constexpr double kSr = 44100.0;

    // 1. StemLoudnessAnalyzer: -21 dBFS peak / -41 dBFS RMS -> +18.0 +/- 0.5 dB,
    //    silence -> 0 dB, already-calibrated -16 LUFS / -2 dBFS -> 0 dB
    {
        // Quiet stem: steady -41 dBFS stereo sine + a single -21 dBFS peak impulse
        const int numSamples = static_cast<int>(kSr * 1.0);
        const float rmsAmp = std::pow(10.0f, -41.0f / 20.0f) * std::sqrt(2.0f);
        const float peakAmp = std::pow(10.0f, -21.0f / 20.0f);
        auto quietBuf = makeSineBuffer(2, numSamples, 440.0, kSr, rmsAmp);
        quietBuf->setSample(0, numSamples / 2, peakAmp);
        quietBuf->setSample(1, numSamples / 2, peakAmp);

        const auto quietMetrics = mmg::StemLoudnessAnalyzer::analyzeBuffer(*quietBuf, kSr);
        EXPECT(!quietMetrics.isSilent);
        EXPECT_NEAR(quietMetrics.peakDbfs, -21.0f, 0.25f);
        EXPECT_NEAR(quietMetrics.gatedRmsDbfs, -41.0f, 0.5f);
        EXPECT_NEAR(quietMetrics.recommendedGainDb, 18.0f, 0.5f);
        EXPECT_NEAR(mmg::AudioTrackEngine::computeAutoLevelGainDb(*quietBuf, kSr), 18.0f, 0.5f);

        // Silence buffer -> isSilent=true, auto-level=0 dB, normalize=0 dB
        juce::AudioBuffer<float> silentBuf(2, numSamples);
        silentBuf.clear();
        const auto silentMetrics = mmg::StemLoudnessAnalyzer::analyzeBuffer(silentBuf, kSr);
        EXPECT(silentMetrics.isSilent);
        EXPECT_NEAR(silentMetrics.recommendedGainDb, 0.0f, 1e-4f);
        EXPECT_NEAR(mmg::StemLoudnessAnalyzer::computeNormalizeGainDb(silentBuf, kSr), 0.0f, 1e-4f);

        // Already server-calibrated stem (-16 LUFS / -2 dBFS peak) -> idempotent 0 dB auto-level
        const float calRmsAmp = std::pow(10.0f, -15.3f / 20.0f) * std::sqrt(2.0f);
        const float calPeakAmp = std::pow(10.0f, -2.0f / 20.0f);
        auto calibratedBuf = makeSineBuffer(2, numSamples, 330.0, kSr, calRmsAmp);
        calibratedBuf->setSample(0, numSamples / 3, calPeakAmp);
        calibratedBuf->setSample(1, numSamples / 3, calPeakAmp);
        const auto calMetrics = mmg::StemLoudnessAnalyzer::analyzeBuffer(*calibratedBuf, kSr);
        EXPECT(!calMetrics.isSilent);
        EXPECT_NEAR(calMetrics.recommendedGainDb, 0.0f, 1e-4f);

        // Explicit NORM -16 on a -24 dBFS RMS / -21 dBFS peak sine -> +8.0 +/- 0.2 dB
        const float midAmp = std::pow(10.0f, -21.0f / 20.0f);
        auto midBuf = makeSineBuffer(2, numSamples, 440.0, kSr, midAmp);
        const float normDb = mmg::StemLoudnessAnalyzer::computeNormalizeGainDb(*midBuf, kSr, -16.0f, -2.0f);
        EXPECT_NEAR(normDb, 8.0f, 0.25f);
    }

    auto measureRms = [](const juce::AudioBuffer<float>& buf, int startSample, int numSamples) {
        double sumSq = 0.0;
        const int end = juce::jmin(buf.getNumSamples(), startSample + numSamples);
        const int count = juce::jmax(1, end - startSample);
        for (int i = startSample; i < end; ++i)
        {
            const double l = buf.getSample(0, i);
            const double r = (buf.getNumChannels() > 1) ? buf.getSample(1, i) : l;
            sumSq += 0.5 * (l * l + r * r);
        }
        return std::sqrt(sumSq / static_cast<double>(count));
    };

    // 2. setTrackGainTrimDb(+12 dB) boosts timeline clips WITHOUT double-gaining hardware inputTrimDb
    {
        mmg::AudioTrackEngine ate;
        ate.prepareToPlay(kSr, 512);

        const int tid = ate.addTrack("Neural Lead");
        ate.setTrackVolume(tid, 1.0f);
        ate.setTrackInputTrimDb(tid, 6.0f);
        ate.setTrackMonitorMode(tid, mmg::AudioMonitorMode::In);
        ate.setTrackInputChannel(tid, 0, false);

        auto clipBuf = makeSineBuffer(2, static_cast<int>(kSr * 0.5), 440.0, kSr, 0.1f);
        mmg::AudioClipData clip;
        clip.id = "clip_trim_test";
        clip.name = "TrimTest";
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = 0.5;
        clip.gainDb = 0.0f;
        ate.addClipFromBuffer(tid, clip, clipBuf, kSr);

        auto renderClipRms = [&](float gainTrimDb) {
            ate.resetAllTrackDspStates();
            ate.setTrackGainTrimDb(tid, gainTrimDb);
            juce::AudioBuffer<float> out(2, 4096);
            out.clear();
            mmg::AudioTrackEngine::RenderContext ctx;
            ctx.sampleRate = kSr;
            ctx.numSamples = 512;
            ctx.transportPlaying = true;
            ctx.nativeBpm = 120.0;
            ctx.renderMetronome = false;
            for (int offset = 0; offset < 4096; offset += 512)
            {
                ctx.blockStartSeconds = static_cast<double>(offset) / kSr;
                ate.renderNextBlock(ctx, out, offset);
            }
            return measureRms(out, 1024, 3072);
        };

        const double rms0 = renderClipRms(0.0f);
        const double rms12 = renderClipRms(12.0f);
        const double boostDb = 20.0 * std::log10(rms12 / juce::jmax(1e-9, rms0));
        EXPECT_NEAR(boostDb, 12.0, 0.5);

        // Now render live hardware input only (transport stopped) with gainTrimDb = 0 vs +12 dB
        auto hwIn = makeSineBuffer(2, 512, 1000.0, kSr, 0.15f);
        auto renderInputOnlyRms = [&](float gainTrimDb) {
            ate.resetAllTrackDspStates();
            ate.setTrackGainTrimDb(tid, gainTrimDb);
            juce::AudioBuffer<float> out(2, 512);
            out.clear();
            mmg::AudioTrackEngine::RenderContext ctx;
            ctx.sampleRate = kSr;
            ctx.numSamples = 512;
            ctx.transportPlaying = false;
            ctx.nativeBpm = 120.0;
            ctx.renderMetronome = false;
            ctx.inputBuffer = hwIn.get();
            ctx.inputStartSample = 0;
            ate.renderNextBlock(ctx, out, 0);
            return measureRms(out, 64, 448);
        };

        const double inRms0 = renderInputOnlyRms(0.0f);
        const double inRms12 = renderInputOnlyRms(12.0f);
        EXPECT(inRms0 > 0.15); // confirms +6 dB inputTrimDb is active on hardware input
        EXPECT_NEAR(inRms12, inRms0, 1e-4); // gainTrimDb must NOT double-gain hardware inputTrimDb
    }

    // 3. setClipGainDbLive updates gain lock-free without reallocating ClipList / retiring assets
    {
        mmg::AudioTrackEngine ate;
        ate.prepareToPlay(kSr, 512);

        const int tid = ate.addTrack("LiveGain");
        ate.setTrackVolume(tid, 1.0f);
        auto clipBuf = makeSineBuffer(2, static_cast<int>(kSr * 0.5), 440.0, kSr, 0.15f);
        mmg::AudioClipData clip;
        clip.id = "clip_live_gain";
        clip.name = "LiveGain";
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = 0.5;
        ate.addClipFromBuffer(tid, clip, clipBuf, kSr);

        const size_t retiredBefore = ate.getRetiredAssetCount();
        auto renderAtLiveGain = [&](float gainDb, bool useIntOverload) {
            bool ok = useIntOverload
                ? ate.setClipGainDbLive(tid, 0, gainDb)
                : ate.setClipGainDbLive(tid, juce::String("clip_live_gain"), gainDb);
            EXPECT(ok);
            juce::AudioBuffer<float> out(2, 2048);
            out.clear();
            mmg::AudioTrackEngine::RenderContext ctx;
            ctx.sampleRate = kSr;
            ctx.numSamples = 512;
            ctx.transportPlaying = true;
            ctx.nativeBpm = 120.0;
            ctx.renderMetronome = false;
            for (int offset = 0; offset < 2048; offset += 512)
            {
                ctx.blockStartSeconds = static_cast<double>(offset) / kSr;
                ate.renderNextBlock(ctx, out, offset);
            }
            return measureRms(out, 512, 1536);
        };

        const double baseRms = renderAtLiveGain(0.0f, false);
        const double plus6Rms = renderAtLiveGain(6.0f, false);
        const double minus6Rms = renderAtLiveGain(-6.0f, true);
        EXPECT(ate.getRetiredAssetCount() == retiredBefore); // zero ClipList/asset churn
        EXPECT_NEAR(20.0 * std::log10(plus6Rms / juce::jmax(1e-9, baseRms)), 6.0, 0.4);
        EXPECT_NEAR(20.0 * std::log10(minus6Rms / juce::jmax(1e-9, baseRms)), -6.0, 0.4);
    }

    // 4. Continuous HPF (300 Hz) & LPF (1200 Hz) attenuate 60 Hz & 6 kHz by > 12 dB
    {
        auto measureFilteredTone = [&](double freqHz, float hpfHz, float lpfHz) {
            mmg::AudioTrackEngine ate;
            ate.prepareToPlay(kSr, 512);
            const int tid = ate.addTrack("FilterTest");
            ate.setTrackVolume(tid, 1.0f);
            ate.setTrackHpfCutoffHz(tid, hpfHz);
            ate.setTrackLpfCutoffHz(tid, lpfHz);
            auto tone = makeSineBuffer(2, static_cast<int>(kSr * 0.5), freqHz, kSr, 0.5f);
            mmg::AudioClipData clip;
            clip.id = "clip_flt";
            clip.startBeats = 0.0;
            clip.recordedBpm = 120.0;
            clip.durationSeconds = 0.5;
            ate.addClipFromBuffer(tid, clip, tone, kSr);

            juce::AudioBuffer<float> out(2, 8192);
            out.clear();
            mmg::AudioTrackEngine::RenderContext ctx;
            ctx.sampleRate = kSr;
            ctx.numSamples = 512;
            ctx.transportPlaying = true;
            ctx.nativeBpm = 120.0;
            ctx.renderMetronome = false;
            for (int offset = 0; offset < 8192; offset += 512)
            {
                ctx.blockStartSeconds = static_cast<double>(offset) / kSr;
                ate.renderNextBlock(ctx, out, offset);
            }
            return measureRms(out, 2048, 6144);
        };

        const double lowRef = measureFilteredTone(60.0, 0.0f, 20000.0f);
        const double lowCut = measureFilteredTone(60.0, 300.0f, 20000.0f);
        const double hpfAttenDb = 20.0 * std::log10(lowRef / juce::jmax(1e-9, lowCut));
        EXPECT(hpfAttenDb > 12.0);

        const double highRef = measureFilteredTone(6000.0, 0.0f, 20000.0f);
        const double highCut = measureFilteredTone(6000.0, 0.0f, 1200.0f);
        const double lpfAttenDb = 20.0 * std::log10(highRef / juce::jmax(1e-9, highCut));
        EXPECT(lpfAttenDb > 12.0);

        const double midRef = measureFilteredTone(600.0, 0.0f, 20000.0f);
        const double midBand = measureFilteredTone(600.0, 300.0f, 1200.0f);
        const double passLossDb = 20.0 * std::log10(midRef / juce::jmax(1e-9, midBand));
        EXPECT(passLossDb < 3.5);
    }

    // 5. Looplet loopEnabled + reverse renders click-free with 0 NaN/Inf across multiple wraps
    {
        mmg::AudioTrackEngine ate;
        ate.prepareToPlay(kSr, 512);
        const int tid = ate.addTrack("LoopletTest");
        ate.setTrackVolume(tid, 1.0f);
        auto srcBuf = makeSineBuffer(2, static_cast<int>(kSr * 0.5), 440.0, kSr, 0.5f);

        mmg::AudioClipData clip;
        clip.id = "clip_looplet";
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = 1.5; // 3x source length to exercise multiple wraps
        clip.loopEnabled = true;
        clip.loopStartFrac = 0.2f;
        clip.loopEndFrac = 0.6f;
        clip.reverse = true;
        ate.addClipFromBuffer(tid, clip, srcBuf, kSr);

        const int totalSamples = static_cast<int>(kSr * 1.2);
        const int alignedSamples = (totalSamples / 512) * 512;
        juce::AudioBuffer<float> out(2, alignedSamples);
        out.clear();

        mmg::AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = kSr;
        ctx.numSamples = 512;
        ctx.transportPlaying = true;
        ctx.nativeBpm = 120.0;
        ctx.renderMetronome = false;
        for (int offset = 0; offset < alignedSamples; offset += 512)
        {
            ctx.blockStartSeconds = static_cast<double>(offset) / kSr;
            ate.renderNextBlock(ctx, out, offset);
        }

        int nonFiniteCount = 0;
        float maxDelta = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* data = out.getReadPointer(ch);
            for (int i = 0; i < alignedSamples; ++i)
            {
                if (!std::isfinite(data[i]))
                    ++nonFiniteCount;
                if (i > 0)
                    maxDelta = juce::jmax(maxDelta, std::abs(data[i] - data[i - 1]));
            }
        }
        const double loopRms = measureRms(out, 512, alignedSamples - 1024);
        EXPECT(nonFiniteCount == 0);
        EXPECT(loopRms > 0.15);
        EXPECT(maxDelta < 0.25f);
    }
}

void testSlice16bClipperTransientMsAndMultibandDspGates()
{
    std::cout << "[TEST 18] Slice 16B: G16-DSP-2 (Clipper), G16-DSP-3 (TransientShaper), G16-DSP-4 (SlotRouting M/S + MSProcessor + Multiband LR4+APF)..." << std::endl;

    constexpr double kSr = 48000.0;
    constexpr int kBlock = 512;

    auto measureStereoRms = [](const juce::AudioBuffer<float>& buf, int start, int count) -> double {
        const int end = juce::jmin(buf.getNumSamples(), start + count);
        const int n = juce::jmax(1, end - start);
        double sumSq = 0.0;
        for (int i = start; i < end; ++i)
        {
            const double l = buf.getSample(0, i);
            const double r = (buf.getNumChannels() > 1) ? buf.getSample(1, i) : l;
            sumSq += 0.5 * (l * l + r * r);
        }
        return std::sqrt(sumSq / static_cast<double>(n));
    };

    auto allFinite = [](const juce::AudioBuffer<float>& buf) -> bool {
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        {
            const float* p = buf.getReadPointer(ch);
            for (int i = 0; i < buf.getNumSamples(); ++i)
                if (!std::isfinite(p[i]))
                    return false;
        }
        return true;
    };

    auto processInBlocks = [&](Audio::ProcessorBase& proc, juce::AudioBuffer<float>& buf) {
        juce::MidiBuffer midi;
        for (int offset = 0; offset < buf.getNumSamples(); offset += kBlock)
        {
            const int n = juce::jmin(kBlock, buf.getNumSamples() - offset);
            juce::AudioBuffer<float> slice(buf.getArrayOfWritePointers(), buf.getNumChannels(), offset, n);
            proc.processBlock(slice, midi);
        }
    };

    // =========================================================================
    // G16-DSP-2: ClipperProcessor
    // =========================================================================
    {
        // 1. Hard knee (knee=0, CEIL=-6 dBFS, DRV=+12 dB) caps peak <= 0.5012 + 1e-3
        Audio::ClipperProcessor clip;
        clip.prepareToPlay(kSr, kBlock);
        EXPECT(clip.setParameterByName("knee", 0.0f));
        EXPECT(clip.setParameterByName("ceiling_db", -6.0f));
        EXPECT(clip.setParameterByName("drive_db", 12.0f));
        EXPECT(clip.setParameterByName("mix", 1.0f));
        EXPECT(clip.setParameterByName("output_db", 0.0f));
        EXPECT(clip.setParameterByName("delta", 0.0f));
        EXPECT(clip.setParameterByName("oversample", 0.0f));

        auto buf = makeSineBuffer(2, 4096, 1000.0, kSr, 1.0f);
        processInBlocks(clip, *buf);
        EXPECT(allFinite(*buf));
        const float peak = juce::jmax(buf->getMagnitude(0, 0, buf->getNumSamples()),
                                      buf->getMagnitude(1, 0, buf->getNumSamples()));
        EXPECT(peak <= 0.5012f + 1e-3f);
        EXPECT(peak >= 0.495f);

        // 2. Quiet -18 dBFS below knee (knee=0.5, CEIL=-3 dBFS): max|out-in| < 1e-5 & delta peak < 1e-5
        const float quietAmp = juce::Decibels::decibelsToGain(-18.0f);
        auto quietDry = makeSineBuffer(2, 4096, 440.0, kSr, quietAmp);
        juce::AudioBuffer<float> quietWet(*quietDry);
        juce::AudioBuffer<float> quietDelta(*quietDry);

        clip.reset();
        EXPECT(clip.setParameterByName("knee", 0.5f));
        EXPECT(clip.setParameterByName("ceiling_db", -3.0f));
        EXPECT(clip.setParameterByName("drive_db", 0.0f));
        EXPECT(clip.setParameterByName("delta", 0.0f));
        processInBlocks(clip, quietWet);

        float maxQuietErr = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < quietWet.getNumSamples(); ++i)
                maxQuietErr = juce::jmax(maxQuietErr, std::abs(quietWet.getSample(ch, i) - quietDry->getSample(ch, i)));
        EXPECT(maxQuietErr < 1e-5f);

        clip.reset();
        EXPECT(clip.setParameterByName("delta", 1.0f));
        processInBlocks(clip, quietDelta);
        const float quietDeltaPeak = juce::jmax(quietDelta.getMagnitude(0, 0, quietDelta.getNumSamples()),
                                                quietDelta.getMagnitude(1, 0, quietDelta.getNumSamples()));
        EXPECT(quietDeltaPeak < 1e-5f);

        // 3. Hot signal exact reconstruction: clipped[n] + delta[n] == driven[n] (< 1e-4f)
        auto hotDry = makeSineBuffer(2, 4096, 880.0, kSr, 0.5f);
        juce::AudioBuffer<float> hotClipped(*hotDry);
        juce::AudioBuffer<float> hotDelta(*hotDry);
        const float driveGain = juce::Decibels::decibelsToGain(12.0f);

        clip.reset();
        EXPECT(clip.setParameterByName("drive_db", 12.0f));
        EXPECT(clip.setParameterByName("ceiling_db", -6.0f));
        EXPECT(clip.setParameterByName("knee", 0.35f));
        EXPECT(clip.setParameterByName("mix", 1.0f));
        EXPECT(clip.setParameterByName("output_db", 0.0f));
        EXPECT(clip.setParameterByName("oversample", 0.0f));
        EXPECT(clip.setParameterByName("delta", 0.0f));
        processInBlocks(clip, hotClipped);

        clip.reset();
        EXPECT(clip.setParameterByName("delta", 1.0f));
        processInBlocks(clip, hotDelta);

        float maxReconErr = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            for (int i = 0; i < hotDry->getNumSamples(); ++i)
            {
                const float driven = hotDry->getSample(ch, i) * driveGain;
                const float recon = hotClipped.getSample(ch, i) + hotDelta.getSample(ch, i);
                maxReconErr = juce::jmax(maxReconErr, std::abs(recon - driven));
            }
        }
        EXPECT(maxReconErr < 1e-4f);

        // 4. 2x Oversampling produces finite bounded output & clean delta
        juce::AudioBuffer<float> osClip(*hotDry);
        juce::AudioBuffer<float> osDelta(*hotDry);
        clip.reset();
        EXPECT(clip.setParameterByName("oversample", 1.0f));
        EXPECT(clip.setParameterByName("delta", 0.0f));
        processInBlocks(clip, osClip);
        EXPECT(allFinite(osClip));
        const float osPeak = juce::jmax(osClip.getMagnitude(0, 0, osClip.getNumSamples()),
                                        osClip.getMagnitude(1, 0, osClip.getNumSamples()));
        EXPECT(osPeak > 0.35f && osPeak <= 0.60f);

        clip.reset();
        EXPECT(clip.setParameterByName("delta", 1.0f));
        processInBlocks(clip, osDelta);
        EXPECT(allFinite(osDelta));
        const float osDeltaPeak = juce::jmax(osDelta.getMagnitude(0, 256, osDelta.getNumSamples() - 256),
                                             osDelta.getMagnitude(1, 256, osDelta.getNumSamples() - 256));
        EXPECT(osDeltaPeak > 0.10f && osDeltaPeak < 3.0f);
    }

    // =========================================================================
    // G16-DSP-3: TransientShaperProcessor
    // =========================================================================
    {
        const int burstLen = static_cast<int>(kSr * 0.005); // 5 ms
        const int tailLen  = static_cast<int>(kSr * 0.200); // 200 ms
        const int totalLen = burstLen + tailLen;
        const int atkWin   = static_cast<int>(kSr * 0.015); // 0..15 ms
        const int susStart = static_cast<int>(kSr * 0.080); // 80 ms
        const int susEnd   = static_cast<int>(kSr * 0.200); // 200 ms

        auto makeBurstTail = [&](double freqHz) {
            juce::AudioBuffer<float> b(2, totalLen);
            for (int i = 0; i < totalLen; ++i)
            {
                const float env = (i < burstLen) ? 0.70f : 0.12f;
                const float s = env * std::sin(2.0f * juce::MathConstants<float>::pi
                                               * static_cast<float>(freqHz * static_cast<double>(i) / kSr));
                b.setSample(0, i, s);
                b.setSample(1, i, s);
            }
            return b;
        };

        const auto dryDrum = makeBurstTail(1000.0);
        const double dryAtkRms = measureStereoRms(dryDrum, 0, atkWin);
        const double drySusRms = measureStereoRms(dryDrum, susStart, susEnd - susStart);

        // 1. ATK=+12 dB lifts [0..15 ms] >= +4.0 dB, tail [80..200 ms] within +/-1.5 dB
        Audio::TransientShaperProcessor tran;
        tran.prepareToPlay(kSr, kBlock);
        EXPECT(tran.setParameterByName("attack_db", 12.0f));
        EXPECT(tran.setParameterByName("sustain_db", 0.0f));
        EXPECT(tran.setParameterByName("sc_hpf_hz", 20.0f));
        EXPECT(tran.setParameterByName("sensitivity_ms", 15.0f));
        EXPECT(tran.setParameterByName("mix", 1.0f));
        EXPECT(tran.setParameterByName("output_db", 0.0f));

        juce::AudioBuffer<float> atkBuf(dryDrum);
        processInBlocks(tran, atkBuf);
        EXPECT(allFinite(atkBuf));
        const double atkLiftDb = 20.0 * std::log10(measureStereoRms(atkBuf, 0, atkWin) / juce::jmax(1e-9, dryAtkRms));
        const double atkTailDeltaDb = 20.0 * std::log10(measureStereoRms(atkBuf, susStart, susEnd - susStart) / juce::jmax(1e-9, drySusRms));
        std::cout << "  [G16-DSP-3] atkLiftDb=" << atkLiftDb << " atkTailDeltaDb=" << atkTailDeltaDb << std::endl;
        EXPECT(atkLiftDb >= 4.0);
        EXPECT(std::abs(atkTailDeltaDb) <= 1.5);

        // 2. SUS=+12 dB lifts [80..200 ms] >= +4.0 dB
        tran.reset();
        EXPECT(tran.setParameterByName("attack_db", 0.0f));
        EXPECT(tran.setParameterByName("sustain_db", 12.0f));
        juce::AudioBuffer<float> susBuf(dryDrum);
        processInBlocks(tran, susBuf);
        EXPECT(allFinite(susBuf));
        const double susLiftDb = 20.0 * std::log10(measureStereoRms(susBuf, susStart, susEnd - susStart) / juce::jmax(1e-9, drySusRms));
        std::cout << "  [G16-DSP-3] susLiftDb=" << susLiftDb << std::endl;
        EXPECT(susLiftDb >= 4.0);

        // 3. Steady 1 kHz sine within +/-0.5 dB even with ATK=+12 & SUS=+12
        tran.reset();
        EXPECT(tran.setParameterByName("attack_db", 12.0f));
        EXPECT(tran.setParameterByName("sustain_db", 12.0f));
        auto steadyDry = makeSineBuffer(2, static_cast<int>(kSr * 1.0), 1000.0, kSr, 0.35f);
        juce::AudioBuffer<float> steadyWet(*steadyDry);
        processInBlocks(tran, steadyWet);
        const double steadyDryRms = measureStereoRms(*steadyDry, static_cast<int>(kSr * 0.5), static_cast<int>(kSr * 0.5));
        const double steadyWetRms = measureStereoRms(steadyWet, static_cast<int>(kSr * 0.5), static_cast<int>(kSr * 0.5));
        const double steadyDeltaDb = 20.0 * std::log10(steadyWetRms / juce::jmax(1e-9, steadyDryRms));
        std::cout << "  [G16-DSP-3] steadyDeltaDb=" << steadyDeltaDb << std::endl;
        EXPECT(std::abs(steadyDeltaDb) <= 0.5);

        // 4. sc_hpf_hz=300 rejects smooth 40 Hz sub burst (band-limited, no step click > 300 Hz)
        juce::AudioBuffer<float> subBurstDry(2, totalLen);
        const int rampLen = static_cast<int>(kSr * 0.005); // 5 ms cosine ramp
        for (int i = 0; i < totalLen; ++i)
        {
            float env = 0.12f;
            if (i < rampLen)
            {
                const float u = static_cast<float>(i) / static_cast<float>(rampLen);
                env = 0.70f * 0.5f * (1.0f - std::cos(juce::MathConstants<float>::pi * u));
            }
            else if (i < 2 * rampLen)
            {
                env = 0.70f;
            }
            else if (i < 3 * rampLen)
            {
                const float u = static_cast<float>(i - 2 * rampLen) / static_cast<float>(rampLen);
                env = 0.70f + (0.12f - 0.70f) * 0.5f * (1.0f - std::cos(juce::MathConstants<float>::pi * u));
            }
            const float s = env * std::sin(2.0f * juce::MathConstants<float>::pi
                                           * static_cast<float>(40.0 * static_cast<double>(i) / kSr));
            subBurstDry.setSample(0, i, s);
            subBurstDry.setSample(1, i, s);
        }
        const double subDryAtkRms = measureStereoRms(subBurstDry, 0, atkWin);

        tran.reset();
        EXPECT(tran.setParameterByName("attack_db", 12.0f));
        EXPECT(tran.setParameterByName("sustain_db", 0.0f));
        EXPECT(tran.setParameterByName("sc_hpf_hz", 300.0f));
        juce::AudioBuffer<float> subFiltered(subBurstDry);
        processInBlocks(tran, subFiltered);
        const double subFilteredLiftDb = 20.0 * std::log10(measureStereoRms(subFiltered, 0, atkWin) / juce::jmax(1e-9, subDryAtkRms));
        std::cout << "  [G16-DSP-3] subFilteredLiftDb=" << subFilteredLiftDb << std::endl;
        EXPECT(subFilteredLiftDb < 1.5);
    }

    // =========================================================================
    // G16-DSP-4: SlotRouting M/S + MSProcessor bass-mono + Multiband LR4+APF
    // =========================================================================
    {
        auto makeRoutingChainJson = [](int routingMode, float outputDb) -> juce::var {
            juce::Array<juce::var> arr;
            auto* obj = new juce::DynamicObject();
            obj->setProperty("id", "slot_ms_route");
            obj->setProperty("type", "clipper");
            obj->setProperty("enabled", true);
            auto* params = new juce::DynamicObject();
            params->setProperty("drive_db", 0.0f);
            params->setProperty("ceiling_db", 0.0f);
            params->setProperty("knee", 0.0f);
            params->setProperty("mix", 1.0f);
            params->setProperty("output_db", outputDb);
            params->setProperty("routing", static_cast<float>(routingMode));
            obj->setProperty("parameters", juce::var(params));
            arr.add(juce::var(obj));
            return juce::var(arr);
        };

        // 1. MidOnly / SideOnly identity (< 1e-5f) and > 50 dB orthogonal rejection
        juce::AudioBuffer<float> stereoTest(2, 4096);
        for (int i = 0; i < 4096; ++i)
        {
            const float m = 0.12f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f * static_cast<float>(i) / static_cast<float>(kSr));
            const float s = 0.09f * std::sin(2.0f * juce::MathConstants<float>::pi * 990.0f * static_cast<float>(i) / static_cast<float>(kSr));
            stereoTest.setSample(0, i, m + s);
            stereoTest.setSample(1, i, m - s);
        }

        // Identity check for MidOnly (routing=1) and SideOnly (routing=2) at 0 dB
        for (int mode : { 1, 2 })
        {
            auto chain = mmg::AudioTrackEngine::buildPreparedFxChain(makeRoutingChainJson(mode, 0.0f), kSr, kBlock);
            EXPECT(chain != nullptr && chain->slots.size() == 1);
            juce::AudioBuffer<float> out(stereoTest);
            juce::MidiBuffer scratchMidi;
            for (int off = 0; off < out.getNumSamples(); off += kBlock)
                chain->processChunked(out, off, juce::jmin(kBlock, out.getNumSamples() - off), scratchMidi);
            float maxErr = 0.0f;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < out.getNumSamples(); ++i)
                    maxErr = juce::jmax(maxErr, std::abs(out.getSample(ch, i) - stereoTest.getSample(ch, i)));
            EXPECT(maxErr < 1e-5f);
        }

        // Orthogonal rejection > 50 dB on +6 dB MidOnly & SideOnly
        auto checkRoutingRejection = [&](int mode) {
            auto chain = mmg::AudioTrackEngine::buildPreparedFxChain(makeRoutingChainJson(mode, 6.0f), kSr, kBlock);
            EXPECT(chain != nullptr && chain->slots.size() == 1);
            juce::AudioBuffer<float> out(stereoTest);
            juce::MidiBuffer scratchMidi;
            for (int off = 0; off < out.getNumSamples(); off += kBlock)
                chain->processChunked(out, off, juce::jmin(kBlock, out.getNumSamples() - off), scratchMidi);

            double inMidSq = 0.0, outMidSq = 0.0, errMidSq = 0.0;
            double inSideSq = 0.0, outSideSq = 0.0, errSideSq = 0.0;
            for (int i = 0; i < out.getNumSamples(); ++i)
            {
                const double inM  = 0.5 * (stereoTest.getSample(0, i) + stereoTest.getSample(1, i));
                const double inS  = 0.5 * (stereoTest.getSample(0, i) - stereoTest.getSample(1, i));
                const double outM = 0.5 * (out.getSample(0, i) + out.getSample(1, i));
                const double outS = 0.5 * (out.getSample(0, i) - out.getSample(1, i));
                inMidSq += inM * inM;
                outMidSq += outM * outM;
                errMidSq += (outM - inM) * (outM - inM);
                inSideSq += inS * inS;
                outSideSq += outS * outS;
                errSideSq += (outS - inS) * (outS - inS);
            }

            if (mode == 1) // MidOnly
            {
                const double midGainDb = 10.0 * std::log10(outMidSq / juce::jmax(1e-18, inMidSq));
                const double sideRejDb = -10.0 * std::log10(juce::jmax(1e-18, errSideSq) / juce::jmax(1e-18, inSideSq));
                EXPECT_NEAR(midGainDb, 6.0, 0.25);
                EXPECT(sideRejDb > 50.0);
            }
            else // SideOnly
            {
                const double sideGainDb = 10.0 * std::log10(outSideSq / juce::jmax(1e-18, inSideSq));
                const double midRejDb = -10.0 * std::log10(juce::jmax(1e-18, errMidSq) / juce::jmax(1e-18, inMidSq));
                EXPECT_NEAR(sideGainDb, 6.0, 0.25);
                EXPECT(midRejDb > 50.0);
            }
        };
        checkRoutingRejection(1);
        checkRoutingRejection(2);

        // 2. MSProcessor xover_hz=150 attenuates pure-Side 60 Hz >= 18 dB while preserving 1 kHz within +/-1 dB
        auto makePureSideSine = [&](double freqHz, int numSamples, float amp) {
            juce::AudioBuffer<float> b(2, numSamples);
            for (int i = 0; i < numSamples; ++i)
            {
                const float s = amp * std::sin(2.0f * juce::MathConstants<float>::pi
                                               * static_cast<float>(freqHz * static_cast<double>(i) / kSr));
                b.setSample(0, i, s);
                b.setSample(1, i, -s);
            }
            return b;
        };

        Audio::MSProcessor ms;
        ms.prepareToPlay(kSr, kBlock);
        EXPECT(ms.setParameterByName("width", 1.0f));
        EXPECT(ms.setParameterByName("mid_gain", 0.0f));
        EXPECT(ms.setParameterByName("side_gain", 0.0f));
        EXPECT(ms.setParameterByName("xover_hz", 150.0f));

        const int toneN = static_cast<int>(kSr * 1.0);
        auto side60Dry = makePureSideSine(60.0, toneN, 0.4f);
        juce::AudioBuffer<float> side60Wet(side60Dry);
        processInBlocks(ms, side60Wet);
        const double side60AttenDb = 20.0 * std::log10(
            measureStereoRms(side60Dry, toneN / 2, toneN / 2)
            / juce::jmax(1e-9, measureStereoRms(side60Wet, toneN / 2, toneN / 2)));
        EXPECT(side60AttenDb >= 18.0);

        ms.reset();
        auto side1kDry = makePureSideSine(1000.0, toneN, 0.4f);
        juce::AudioBuffer<float> side1kWet(side1kDry);
        processInBlocks(ms, side1kWet);
        const double side1kDeltaDb = 20.0 * std::log10(
            measureStereoRms(side1kWet, toneN / 2, toneN / 2)
            / juce::jmax(1e-9, measureStereoRms(side1kDry, toneN / 2, toneN / 2)));
        EXPECT(std::abs(side1kDeltaDb) <= 1.0);

        // 3. MultibandProcessor LR4 + APF flat sum within +/-0.25 dB across {60, 180, 800, 3200, 8000} Hz
        Audio::MultibandProcessor mb;
        mb.prepareToPlay(kSr, kBlock);
        EXPECT(mb.setParameterByName("xover_low_hz", 180.0f));
        EXPECT(mb.setParameterByName("xover_high_hz", 3200.0f));
        EXPECT(mb.setParameterByName("low_gain_db", 0.0f));
        EXPECT(mb.setParameterByName("mid_gain_db", 0.0f));
        EXPECT(mb.setParameterByName("high_gain_db", 0.0f));
        EXPECT(mb.setParameterByName("low_width", 1.0f));
        EXPECT(mb.setParameterByName("mid_width", 1.0f));
        EXPECT(mb.setParameterByName("high_width", 1.0f));
        EXPECT(mb.setParameterByName("band_solo", 0.0f));

        for (double f : { 60.0, 180.0, 800.0, 3200.0, 8000.0 })
        {
            mb.reset();
            auto dry = makeSineBuffer(2, toneN, f, kSr, 0.35f);
            juce::AudioBuffer<float> wet(*dry);
            processInBlocks(mb, wet);
            const double deltaDb = 20.0 * std::log10(
                measureStereoRms(wet, toneN / 2, toneN / 2)
                / juce::jmax(1e-9, measureStereoRms(*dry, toneN / 2, toneN / 2)));
            EXPECT(std::abs(deltaDb) <= 0.25);
        }

        // low_gain_db=-12 cuts 60 Hz by 12 +/- 0.8 dB
        mb.reset();
        EXPECT(mb.setParameterByName("low_gain_db", -12.0f));
        {
            auto dry60 = makeSineBuffer(2, toneN, 60.0, kSr, 0.35f);
            juce::AudioBuffer<float> wet60(*dry60);
            processInBlocks(mb, wet60);
            const double cutDb = 20.0 * std::log10(
                measureStereoRms(*dry60, toneN / 2, toneN / 2)
                / juce::jmax(1e-9, measureStereoRms(wet60, toneN / 2, toneN / 2)));
            EXPECT_NEAR(cutDb, 12.0, 0.8);
        }

        // low_width=0.0 collapses anti-phase 60 Hz Side (exact LR4 38.28 dB at XLO=180 & >50 dB on Low band / XLO=260) while preserving 8 kHz Side
        mb.reset();
        EXPECT(mb.setParameterByName("low_gain_db", 0.0f));
        EXPECT(mb.setParameterByName("low_width", 0.0f));
        EXPECT(mb.setParameterByName("high_width", 1.0f));
        {
            auto anti60Dry = makePureSideSine(60.0, toneN, 0.35f);
            juce::AudioBuffer<float> anti60Wet(anti60Dry);
            processInBlocks(mb, anti60Wet);
            const double atten60Db = 20.0 * std::log10(
                measureStereoRms(anti60Dry, toneN / 2, toneN / 2)
                / juce::jmax(1e-9, measureStereoRms(anti60Wet, toneN / 2, toneN / 2)));
            std::cout << "  [G16-DSP-4] mb atten60Db(XLO=180)=" << atten60Db << std::endl;
            // Exact theoretical LR4 HPF stopband at f=fc/3: 20*log10(1 + 3^4) = 38.28 dB
            EXPECT(atten60Db >= 37.5);

            // Solo Low band at XLO=180 -> complete Side collapse (> 100 dB)
            mb.reset();
            EXPECT(mb.setParameterByName("band_solo", 1.0f));
            juce::AudioBuffer<float> anti60LowSolo(anti60Dry);
            processInBlocks(mb, anti60LowSolo);
            const double atten60LowSoloDb = 20.0 * std::log10(
                measureStereoRms(anti60Dry, toneN / 2, toneN / 2)
                / juce::jmax(1e-9, measureStereoRms(anti60LowSolo, toneN / 2, toneN / 2)));
            EXPECT(atten60LowSoloDb > 50.0);

            // All bands at XLO=260 -> full-mix anti-phase 60 Hz Side collapsed > 50 dB
            mb.reset();
            EXPECT(mb.setParameterByName("band_solo", 0.0f));
            EXPECT(mb.setParameterByName("xover_low_hz", 260.0f));
            juce::AudioBuffer<float> anti60Wet260(anti60Dry);
            processInBlocks(mb, anti60Wet260);
            const double atten60Db260 = 20.0 * std::log10(
                measureStereoRms(anti60Dry, toneN / 2, toneN / 2)
                / juce::jmax(1e-9, measureStereoRms(anti60Wet260, toneN / 2, toneN / 2)));
            EXPECT(atten60Db260 > 50.0);

            mb.reset();
            EXPECT(mb.setParameterByName("xover_low_hz", 180.0f));
            auto anti8kDry = makePureSideSine(8000.0, toneN, 0.35f);
            juce::AudioBuffer<float> anti8kWet(anti8kDry);
            processInBlocks(mb, anti8kWet);
            const double delta8kDb = 20.0 * std::log10(
                measureStereoRms(anti8kWet, toneN / 2, toneN / 2)
                / juce::jmax(1e-9, measureStereoRms(anti8kDry, toneN / 2, toneN / 2)));
            EXPECT(std::abs(delta8kDb) <= 0.5);
        }
    }

    std::cout << "[PASS] Slice 16B DSP Gates (G16-DSP-2 Clipper, G16-DSP-3 TransientShaper, G16-DSP-4 M/S + Multiband) passed!" << std::endl;
}

//==============================================================================
// [TEST 19] Slice 17A Crash-Repro DSP Gates: G17-CRASH-AUDIO-3 & G17-CRASH-AUDIO-5
//==============================================================================
void testSlice17aMasterGlueDspHardeningGates()
{
    using namespace mmg;
    std::cout << "[TEST 19] Slice 17A DSP Gates: G17-CRASH-AUDIO-3 (Unprepared/Mono/Surround/Oversized) & G17-CRASH-AUDIO-5 (NaN/Inf Recovery)..." << std::endl;

    auto assertAllFiniteAndBounded = [](const juce::AudioBuffer<float>& buf, float maxAbs) -> bool
    {
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        {
            const float* ptr = buf.getReadPointer(ch);
            for (int i = 0; i < buf.getNumSamples(); ++i)
            {
                if (!std::isfinite(ptr[i]) || std::abs(ptr[i]) > maxAbs)
                    return false;
            }
        }
        return true;
    };

    auto fillTestSine = [](juce::AudioBuffer<float>& buf, double sr, double freqHz, float amp)
    {
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        {
            float* dst = buf.getWritePointer(ch);
            const double phaseOff = 0.25 * static_cast<double>(ch);
            for (int i = 0; i < buf.getNumSamples(); ++i)
            {
                const double t = static_cast<double>(i) / sr;
                dst[i] = amp * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * freqHz * t + phaseOff));
            }
        }
    };

    auto makeFxSlotVar = [](const juce::String& id,
                            const juce::String& type,
                            bool enabled,
                            std::initializer_list<std::pair<const char*, float>> params) -> juce::var
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("id", id);
        obj->setProperty("type", type);
        obj->setProperty("enabled", enabled);
        auto* pObj = new juce::DynamicObject();
        for (const auto& kv : params)
            pObj->setProperty(kv.first, kv.second);
        obj->setProperty("parameters", juce::var(pObj));
        return juce::var(obj);
    };

    //--------------------------------------------------------------------------
    // G17-CRASH-AUDIO-3: Unprepared, Mono (1 ch), Surround (4/6 ch), and
    // Oversized-block (1024, 2048 when prepared at 480) DSP Torture
    //--------------------------------------------------------------------------
    {
        constexpr double kSr = 48000.0;
        constexpr int kPreparedBlock = 480;
        juce::MidiBuffer midi;

        auto tortureDirectProcessor = [&](juce::AudioProcessor& proc, bool configureClipper2xDelta = false)
        {
            if (configureClipper2xDelta)
            {
                if (auto* clip = dynamic_cast<Audio::ClipperProcessor*>(&proc))
                {
                    clip->setParameterByName("drive_db", 8.0f);
                    clip->setParameterByName("ceiling_db", -1.0f);
                    clip->setParameterByName("oversample", 1.0f);
                    clip->setParameterByName("delta", 1.0f);
                }
            }

            // 1. Unprepared processBlock across 1ch, 2ch, 4ch and 64 / 1024 samples
            for (int ch : { 1, 2, 4 })
            {
                for (int n : { 64, 1024 })
                {
                    juce::AudioBuffer<float> buf(ch, n);
                    fillTestSine(buf, kSr, 440.0, 0.5f);
                    proc.processBlock(buf, midi);
                    EXPECT(assertAllFiniteAndBounded(buf, 100.0f));
                }
            }

            // 2. Prepared at (48000, 480), hammered with 1/2/4/6 channels & oversized blocks (1024, 2048)
            proc.prepareToPlay(kSr, kPreparedBlock);
            for (int ch : { 1, 2, 4, 6 })
            {
                for (int n : { 480, 1024, 2048 })
                {
                    juce::AudioBuffer<float> buf(ch, n);
                    fillTestSine(buf, kSr, 440.0, 0.45f);
                    proc.processBlock(buf, midi);
                    EXPECT(assertAllFiniteAndBounded(buf, 100.0f));
                }
            }

            // 3. After releaseResources(), unprepared guard must still stay safe
            proc.releaseResources();
            {
                juce::AudioBuffer<float> buf(2, 512);
                fillTestSine(buf, kSr, 440.0, 0.3f);
                proc.processBlock(buf, midi);
                EXPECT(assertAllFiniteAndBounded(buf, 100.0f));
            }
        };

        Audio::MultibandProcessor mb;
        tortureDirectProcessor(mb);

        Audio::ClipperProcessor clipOsDelta;
        tortureDirectProcessor(clipOsDelta, true);

        Audio::ClipperProcessor clipOsWet;
        clipOsWet.setParameterByName("oversample", 1.0f);
        clipOsWet.setParameterByName("delta", 0.0f);
        tortureDirectProcessor(clipOsWet);

        Audio::CompressorProcessor comp;
        tortureDirectProcessor(comp);

        Audio::LimiterProcessor lim;
        tortureDirectProcessor(lim);

        Audio::ReverbProcessor rev;
        tortureDirectProcessor(rev);

        Audio::DelayProcessor del;
        tortureDirectProcessor(del);

        // Full TrackFxChain torture including AudioTrackChorusProcessor & AudioTrackFilterProcessor
        juce::Array<juce::var> allFxArr;
        allFxArr.add(makeFxSlotVar("s_mb", "multiband", true, {
            { "xover_low_hz", 180.0f }, { "xover_high_hz", 3200.0f }, { "band_solo", 0.0f }
        }));
        allFxArr.add(makeFxSlotVar("s_cmp", "compressor", true, {
            { "threshold", -18.0f }, { "ratio", 4.0f }, { "attack", 10.0f }, { "release", 100.0f }
        }));
        allFxArr.add(makeFxSlotVar("s_clip", "clipper", true, {
            { "drive_db", 6.0f }, { "ceiling_db", -0.5f }, { "oversample", 1.0f }, { "delta", 0.0f }
        }));
        allFxArr.add(makeFxSlotVar("s_lim", "limiter", true, {
            { "ceiling", -1.0f }, { "release", 60.0f }, { "gain", 2.0f }
        }));
        allFxArr.add(makeFxSlotVar("s_chr", "chorus", true, {
            { "rate", 1.2f }, { "depth", 0.4f }, { "mix", 0.5f }
        }));
        allFxArr.add(makeFxSlotVar("s_flt", "filter", true, {
            { "cutoff", 0.45f }, { "resonance", 0.25f }, { "mix", 0.5f }
        }));
        allFxArr.add(makeFxSlotVar("s_rev", "reverb", true, {
            { "room_size", 0.5f }, { "damping", 0.4f }, { "mix", 0.3f }
        }));
        allFxArr.add(makeFxSlotVar("s_del", "delay", true, {
            { "time_ms", 120.0f }, { "feedback", 0.3f }, { "mix", 0.25f }
        }));

        auto chain = AudioTrackEngine::buildPreparedFxChain(juce::var(allFxArr), kSr, kPreparedBlock);
        EXPECT(chain != nullptr);
        if (chain != nullptr)
        {
            EXPECT(chain->slots.size() == 8);
            // Direct oversized + mono + surround processBlock on AudioTrackChorusProcessor & AudioTrackFilterProcessor slots
            for (auto& slot : chain->slots)
            {
                if (slot.processor != nullptr && (slot.type == "chorus" || slot.type == "filter"))
                {
                    for (int ch : { 1, 2, 4, 6 })
                    {
                        for (int n : { 480, 1024, 2048 })
                        {
                            juce::AudioBuffer<float> buf(ch, n);
                            fillTestSine(buf, kSr, 440.0, 0.4f);
                            slot.processor->processBlock(buf, midi);
                            EXPECT(assertAllFiniteAndBounded(buf, 100.0f));
                        }
                    }
                    // Also test post-release unprepared safety on filter & chorus
                    slot.processor->releaseResources();
                    {
                        juce::AudioBuffer<float> unp(1, 1024);
                        fillTestSine(unp, kSr, 440.0, 0.4f);
                        slot.processor->processBlock(unp, midi);
                        EXPECT(assertAllFiniteAndBounded(unp, 100.0f));
                    }
                    slot.processor->prepareToPlay(kSr, kPreparedBlock);
                }
            }

            // Both process() and processChunked() across 1, 2, 4, 6 channels and oversized blocks
            for (int ch : { 1, 2, 4, 6 })
            {
                for (int n : { 64, 480, 1024, 2048 })
                {
                    juce::AudioBuffer<float> bufDirect(ch, n);
                    fillTestSine(bufDirect, kSr, 440.0, 0.35f);
                    chain->process(bufDirect, midi);
                    EXPECT(assertAllFiniteAndBounded(bufDirect, 100.0f));

                    juce::AudioBuffer<float> bufChunked(ch, n);
                    fillTestSine(bufChunked, kSr, 440.0, 0.35f);
                    chain->processChunked(bufChunked, 0, n, midi);
                    EXPECT(assertAllFiniteAndBounded(bufChunked, 100.0f));
                }
            }
        }
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-AUDIO-5: NaN / +Inf / -Inf Injection Recovery in Master Glue
    //--------------------------------------------------------------------------
    {
        constexpr double kSr = 48000.0;
        constexpr int kBlock = 480;
        juce::MidiBuffer midi;

        juce::Array<juce::var> masterGlue;
        masterGlue.add(makeFxSlotVar("mg_xover", "multiband", true, {
            { "xover_low_hz", 180.0f }, { "xover_high_hz", 3200.0f },
            { "low_gain_db", 0.5f }, { "mid_gain_db", 0.0f }, { "high_gain_db", 0.5f },
            { "low_width", 0.85f }, { "mid_width", 1.0f }, { "high_width", 1.15f },
            { "band_solo", 0.0f }
        }));
        masterGlue.add(makeFxSlotVar("mg_cmp", "compressor", true, {
            { "threshold", -16.0f }, { "ratio", 2.5f }, { "attack", 15.0f }, { "release", 120.0f }, { "makeup", 1.5f }
        }));
        masterGlue.add(makeFxSlotVar("mg_clip", "clipper", true, {
            { "drive_db", 3.0f }, { "ceiling_db", -0.5f }, { "curve", 0.35f },
            { "oversample", 1.0f }, { "delta", 0.0f }, { "mix", 1.0f }
        }));
        masterGlue.add(makeFxSlotVar("mg_lim", "limiter", true, {
            { "ceiling", -1.0f }, { "release", 80.0f }, { "gain", 2.0f }
        }));

        auto mgChain = AudioTrackEngine::buildPreparedFxChain(juce::var(masterGlue), kSr, kBlock);
        EXPECT(mgChain != nullptr);
        if (mgChain != nullptr)
        {
            // Block 0: inject NaN, +Inf, -Inf impulses
            juce::AudioBuffer<float> poison(2, kBlock);
            fillTestSine(poison, kSr, 440.0, 0.35f);
            poison.setSample(0, 10, std::numeric_limits<float>::quiet_NaN());
            poison.setSample(1, 10, std::numeric_limits<float>::infinity());
            poison.setSample(0, 120, -std::numeric_limits<float>::infinity());
            poison.setSample(1, 240, std::numeric_limits<float>::quiet_NaN());
            mgChain->processChunked(poison, 0, kBlock, midi);
            EXPECT(assertAllFiniteAndBounded(poison, 2.0f));

            // Blocks 1..10: valid 440 Hz stereo sine must remain 100% finite and recover cleanly!
            double tailRmsSum = 0.0;
            for (int b = 0; b < 10; ++b)
            {
                juce::AudioBuffer<float> sineBlk(2, kBlock);
                for (int ch = 0; ch < 2; ++ch)
                {
                    float* dst = sineBlk.getWritePointer(ch);
                    for (int i = 0; i < kBlock; ++i)
                    {
                        const double t = static_cast<double>(b * kBlock + i) / kSr;
                        dst[i] = 0.45f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * 440.0 * t));
                    }
                }
                mgChain->processChunked(sineBlk, 0, kBlock, midi);
                EXPECT(assertAllFiniteAndBounded(sineBlk, 1.05f));
                if (b >= 5)
                    tailRmsSum += 0.5 * (static_cast<double>(sineBlk.getRMSLevel(0, 0, kBlock))
                                         + static_cast<double>(sineBlk.getRMSLevel(1, 0, kBlock)));
            }
            const double avgTailRms = tailRmsSum / 5.0;
            EXPECT(avgTailRms > 0.05);
        }
    }

    std::cout << "[PASS] Slice 17A DSP Gates (G17-CRASH-AUDIO-3 & G17-CRASH-AUDIO-5) passed!" << std::endl;
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    testClipSchedulingBeatAnchoredOriginalPitchAndSrc();
    testFadeInFadeOutAndClipGain();
    testInputTrimHpfPhaseInvertEqualPowerPanAndStoppedMetering();
    testAudioEngineUnifiedSoloMasterWavLayeringAndEosSuppression();
    testMultiTrackRecordingLatencyCompensationAndReload();
    testMetronomeClickAndCountIn();
    testAudioOnlyFreeRunningTransportPlayback();
    testUnlimitedTracksClipMoveAndWasapiSafeDuplexLifecycle();
    testProjectStatePersistenceCollectAndCopyAndMidiImportPreservation();
    testSliceARegressionHardening();
    testSliceBCountInTransitionsAndRecordingWorkflow();
    testSliceBSplitTrimAndFadeClampingMath();
    testSliceBProjectStateAudioTrackCrudAndUndoRedo();
    testSliceBDeferredAssetGcAndProbeCooldown();
    testSliceCLiveTrackFxInsertsAndFullMixdownWavBounce();
    testIndependentAudioInputCrossSampleRateAndRingSafety();
    testSlice16aStemLoudnessGainTrimLiveClipFiltersAndLooplet();
    testSlice16bClipperTransientMsAndMultibandDspGates();
    testSlice17aMasterGlueDspHardeningGates();

    if (gFailures > 0)
    {
        std::cerr << gFailures << " AUDIO TRACK TEST(S) FAILED!" << std::endl;
        return 1;
    }

    std::cout << "ALL AUDIO TRACKS SLICE A + B + C + INDEPENDENT INPUT TESTS PASSED" << std::endl;
    return 0;
}
