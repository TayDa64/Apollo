/*
  ==============================================================================

    StemChopTo16PadsTests.cpp

    Slice 17B End-to-End Headless Verification Suite (G17-CHOP-01..10):
    - G17-CHOP-01: Zero-Copy Shared Buffer across all 16 pads & track-delete safety
    - G17-CHOP-02: Loop-Windowed Chop ([0.25, 0.75] vs Full Clip)
    - G17-CHOP-03: Zero-Crossing Snap & Looped Clip Wrap Anti-Pop Crossfade
    - G17-CHOP-04: Bake Gain & Reverse (order reversal + gainDb sum)
    - G17-CHOP-05: Transient Fallback on Silence & BPM Bar Quarter Grid
    - G17-CHOP-06: Live 16-Pad Playback (MIDI 36..51) + Choke Group 1
    - G17-CHOP-07: Single-Step Atomic Undo/Redo + .mmg XML Persistence Round-Trip
    - G17-CHOP-08: Files Tab Entry (RecentFilesPanel -> 16 Pads + Sample track)
    - G17-CHOP-09: AudioStemInspector Precision Loop, Z-Snap, Slice Overlay & Layout
    - G17-CHOP-10: Open in MPC Sample Chop Editor Zero-Copy Handoff

  ==============================================================================
*/

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "Audio/AudioTrackEngine.h"
#include "Audio/MpcPadSampler.h"
#include "Audio/MpcSampleChopper.h"
#include "Communication/PythonManager.h"
#include "Project/ProjectState.h"
#include "UI/AudioStemInspector.h"
#include "UI/RecentFilesPanel.h"
#include "UI/Visualization/MpcPadDeckComponent.h"
#include "UI/Visualization/MpcSampleChopComponent.h"
#include "UI/VisualizationPanel.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace juce::detail
{
bool dispatchNextMessageOnSystemQueue(bool returnIfNoPendingMessages);
}

namespace
{

int gFailures = 0;
int gChecks = 0;

void expect(bool condition, const char* expr, int line)
{
    ++gChecks;
    if (!condition)
    {
        std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
        ++gFailures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)

void pumpJuceMessageQueue(int millisecondsToRunFor = 25)
{
    const auto endTime = juce::Time::currentTimeMillis() + millisecondsToRunFor;
    do
    {
        while (juce::detail::dispatchNextMessageOnSystemQueue(true))
        {
        }
        if (millisecondsToRunFor > 0 && juce::Time::currentTimeMillis() < endTime)
            juce::Thread::sleep(1);
    } while (juce::Time::currentTimeMillis() < endTime);
}

std::shared_ptr<juce::AudioBuffer<float>> makeSineBuffer(double sampleRate,
                                                         double durationSeconds,
                                                         double freqHz,
                                                         float amplitude = 0.75f,
                                                         int numChannels = 2)
{
    const int numSamples = juce::jmax(1, static_cast<int>(std::llround(sampleRate * durationSeconds)));
    auto buf = std::make_shared<juce::AudioBuffer<float>>(numChannels, numSamples);
    const double twoPi = juce::MathConstants<double>::twoPi;
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = amplitude * static_cast<float>(std::sin(twoPi * freqHz * static_cast<double>(i) / sampleRate));
        for (int ch = 0; ch < numChannels; ++ch)
            buf->setSample(ch, i, v);
    }
    return buf;
}

bool writeWavFile(const juce::File& targetFile,
                  const juce::AudioBuffer<float>& buffer,
                  double sampleRate)
{
    targetFile.getParentDirectory().createDirectory();
    targetFile.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> out(targetFile.createOutputStream());
    if (out == nullptr)
        return false;

    auto options = juce::AudioFormatWriterOptions{}
        .withSampleRate(sampleRate)
        .withNumChannels(buffer.getNumChannels())
        .withBitsPerSample(16);
    auto writer = wav.createWriterFor(out, options);
    if (writer == nullptr)
        return false;
    return writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
}

struct StemFixture
{
    int projectTrackIdx = -1;
    int audioTrackId = -1;
    juce::String clipId;
};

StemFixture addStemTrackAndClip(AppState& appState,
                                mmg::AudioEngine& engine,
                                const juce::String& trackName,
                                const juce::File& wavFile,
                                double durationSeconds,
                                float clipGainDb = 0.0f,
                                float trackGainTrimDb = 0.0f,
                                bool loopEnabled = false,
                                float loopStartFrac = 0.0f,
                                float loopEndFrac = 1.0f,
                                bool reverse = false)
{
    StemFixture fix;
    auto& ps = appState.getProjectState();
    auto trackNode = ps.addAudioTrack(trackName, 0, true);
    fix.projectTrackIdx = static_cast<int>(trackNode.getProperty(Project::IDs::index, -1));
    fix.audioTrackId = static_cast<int>(trackNode.getProperty(Project::IDs::audioTrackId, -1));
    if (fix.audioTrackId <= 0)
    {
        fix.audioTrackId = engine.getAudioTrackEngine().addTrack(trackName);
        trackNode.setProperty(Project::IDs::audioTrackId, fix.audioTrackId, nullptr);
    }
    else
    {
        engine.getAudioTrackEngine().addTrack(trackName, fix.audioTrackId);
    }

    if (std::abs(trackGainTrimDb) > 1.0e-4f)
    {
        ps.setAudioTrackGainTrimDb(fix.projectTrackIdx, trackGainTrimDb, false);
        engine.getAudioTrackEngine().setTrackGainTrimDb(fix.audioTrackId, trackGainTrimDb);
    }

    mmg::AudioClipData clip;
    clip.id = "clip_" + juce::String(fix.audioTrackId) + "_0";
    clip.name = wavFile.getFileNameWithoutExtension();
    clip.filePath = wavFile.getFullPathName();
    clip.startBeats = 0.0;
    clip.recordedBpm = 120.0;
    clip.sourceOffsetSeconds = 0.0;
    clip.durationSeconds = durationSeconds;
    clip.gainDb = clipGainDb;
    clip.loopEnabled = loopEnabled;
    clip.loopStartFrac = loopStartFrac;
    clip.loopEndFrac = loopEndFrac;
    clip.reverse = reverse;

    fix.clipId = engine.getAudioTrackEngine().addClip(fix.audioTrackId, clip, &engine.getAudioFormatManager());
    ps.addAudioClip(fix.projectTrackIdx,
                    fix.clipId,
                    clip.name,
                    clip.filePath,
                    clip.startBeats,
                    clip.recordedBpm,
                    clip.sourceOffsetSeconds,
                    clip.durationSeconds,
                    clip.gainDb);
    ps.setAudioClipLooplet(fix.projectTrackIdx, fix.clipId, loopEnabled, loopStartFrac, loopEndFrac, reverse, false);
    return fix;
}

//==============================================================================
// G17-CHOP-01: Zero-Copy Shared Buffer across 16 Pads + Delete Track Safety
//==============================================================================
void testG17Chop01ZeroCopySharedBuffer(const juce::File& tempRoot)
{
    std::cout << "[TEST] G17-CHOP-01 Zero-Copy Shared Buffer..." << std::endl;

    const auto wavFile = tempRoot.getChildFile("g01_brass_stem.wav");
    auto srcBuf = makeSineBuffer(44100.0, 2.0, 220.0, 0.75f, 2);
    EXPECT(writeWavFile(wavFile, *srcBuf, 44100.0));

    AppState appState;
    appState.getProjectState().newProject();
    appState.getProjectState().getMixerNode().removeAllChildren(nullptr);
    appState.getProjectState().addMidiTrack("Drums", "default_sine", false);

    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    const auto stem = addStemTrackAndClip(appState, engine, "Brass Stem", wavFile, 2.0);
    mmg::AudioTrackEngine::DecodedClipView view;
    EXPECT(engine.getAudioTrackEngine().getClipDecodedView(stem.audioTrackId, stem.clipId, view));
    EXPECT(view.buffer != nullptr);
    const auto* rawBufPtr = view.buffer.get();

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);

    auto* inspector = viz.getAudioStemInspector();
    EXPECT(inspector != nullptr);
    EXPECT(inspector->isChopToPadsButtonEnabled());

    UI::AudioStemInspector::StemChopUiOptions opts;
    opts.modeIndex = 0; // Equal16
    opts.useLoopRegion = false;
    opts.muteGroup = 1;
    opts.oneShot = true;
    opts.bakeGainAndReverse = true;
    opts.snapZeroCrossings = true;
    inspector->triggerChopToPadsForTest(opts);

    auto& sampler = engine.getMpcPadSampler();
    for (int p = 0; p < 16; ++p)
    {
        EXPECT(sampler.hasCustomSample(p));
        auto sampleData = sampler.getPadSampleData(p);
        EXPECT(sampleData != nullptr);
        if (sampleData != nullptr)
        {
            EXPECT(sampleData->sharedBuffer.get() == rawBufPtr);
            EXPECT(sampleData->buffer.getNumSamples() == 0); // zero PCM copy
        }
    }

    // Shared ownership: view.buffer + AudioTrackEngine clip asset + 16 pad sample wrappers
    // Note: all 16 pads share one MpcPadSampleData holding one shared_ptr to view.buffer,
    // OR individual references. Verify exact pointer identity across all 16 pads and safe
    // shared_ptr lifetime after deleting the original audio track.
    auto pad0Data = sampler.getPadSampleData(0);
    EXPECT(pad0Data != nullptr && pad0Data.use_count() >= 17); // 16 pads + local pad0Data
    EXPECT(view.buffer.use_count() >= 3); // view + AudioTrackEngine asset + MpcPadSampleData

    // Remove the original audio track & retire its assets; pads must remain valid and playable!
    EXPECT(engine.getAudioTrackEngine().removeTrack(stem.audioTrackId));
    engine.getAudioTrackEngine().collectRetiredAssets();
    view.buffer.reset();

    EXPECT(sampler.getPadSampleData(0)->sharedBuffer.get() == rawBufPtr);
    EXPECT(sampler.triggerPad(0, 0.9f));
    juce::AudioBuffer<float> out(2, 1024);
    out.clear();
    sampler.renderNextBlock(out, 0, 1024);
    float peak = 0.0f;
    for (int i = 0; i < out.getNumSamples(); ++i)
    {
        const float s = out.getSample(0, i);
        EXPECT(std::isfinite(s));
        peak = juce::jmax(peak, std::abs(s));
    }
    EXPECT(peak > 0.05f);
}

//==============================================================================
// G17-CHOP-02: Loop-Windowed Chop ([0.25, 0.75] vs Full Clip)
//==============================================================================
void testG17Chop02LoopWindowedChop()
{
    std::cout << "[TEST] G17-CHOP-02 Loop-Windowed Chop..." << std::endl;

    const double sr = 48000.0;
    const int64_t totalSamples = 192000; // 4.0 s
    auto buf = makeSineBuffer(sr, 4.0, 220.0, 0.75f, 2);

    mmg::StemChopRequest loopReq;
    loopReq.mode = mmg::StemChopMode::Equal16;
    loopReq.useLoopRegion = true;
    loopReq.loopStartFrac = 0.25f;
    loopReq.loopEndFrac = 0.75f;
    loopReq.snapZeroCrossings = false;
    loopReq.maxSlices = 16;

    const auto [winStart, winEnd] = mmg::MpcSampleChopper::computeClipChopWindow(sr, totalSamples, loopReq);
    EXPECT(winStart == 48000);
    EXPECT(winEnd == 144000);

    const auto loopSlices = mmg::MpcSampleChopper::chopWindow(*buf, sr, totalSamples, loopReq);
    EXPECT(loopSlices.size() == 16);
    if (loopSlices.size() == 16)
    {
        EXPECT(loopSlices.front().startSample == winStart);
        EXPECT(loopSlices.back().endSample == winEnd);
        for (size_t i = 0; i < loopSlices.size(); ++i)
        {
            EXPECT(loopSlices[i].startSample >= winStart);
            EXPECT(loopSlices[i].endSample <= winEnd);
            EXPECT(loopSlices[i].endSample > loopSlices[i].startSample);
        }
    }

    mmg::StemChopRequest fullReq = loopReq;
    fullReq.useLoopRegion = false;
    const auto fullSlices = mmg::MpcSampleChopper::chopWindow(*buf, sr, totalSamples, fullReq);
    EXPECT(fullSlices.size() == 16);
    if (fullSlices.size() == 16)
    {
        EXPECT(fullSlices.front().startSample == 0);
        EXPECT(fullSlices.back().endSample == totalSamples);
    }
}

//==============================================================================
// G17-CHOP-03: Zero-Crossing Snap & Looped Clip Wrap Anti-Pop
//==============================================================================
void testG17Chop03ZeroCrossingSnapAndLoopAntiPop()
{
    std::cout << "[TEST] G17-CHOP-03 Zero-Crossing Snap & Loop Anti-Pop..." << std::endl;

    // Part A: 220 Hz sine chopped with snapZeroCrossings = true
    const double sr = 44100.0;
    auto sineBuf = makeSineBuffer(sr, 2.0, 220.0, 0.8f, 2);
    const int64_t totalSamples = sineBuf->getNumSamples();

    mmg::StemChopRequest req;
    req.mode = mmg::StemChopMode::Equal16;
    req.useLoopRegion = false;
    req.snapZeroCrossings = true;
    req.maxSlices = 16;

    const auto slices = mmg::MpcSampleChopper::chopWindow(*sineBuf, sr, totalSamples, req);
    EXPECT(slices.size() == 16);
    for (const auto& s : slices)
    {
        const int startIdx = static_cast<int>(juce::jlimit<int64_t>(0, totalSamples - 1, s.startSample));
        const int endIdx = static_cast<int>(juce::jlimit<int64_t>(0, totalSamples - 1, s.endSample - 1));
        EXPECT(std::abs(sineBuf->getSample(0, startIdx)) < 0.05f);
        EXPECT(std::abs(sineBuf->getSample(0, endIdx)) < 0.05f);
    }

    // Part B: AudioTrackEngine looped clip playback across wrap boundary has zero discontinuity spike
    mmg::AudioTrackEngine ate;
    ate.prepareToPlay(sr, 512);
    const int trackId = ate.addTrack("Looped Sine");

    mmg::AudioClipData clip;
    clip.id = "loop_sine_clip";
    clip.name = "LoopSine";
    clip.startBeats = 0.0;
    clip.recordedBpm = 120.0;
    clip.sourceOffsetSeconds = 0.0;
    clip.durationSeconds = 2.0;
    clip.loopEnabled = true;
    clip.loopStartFrac = 0.213f; // deliberately non-phase-aligned
    clip.loopEndFrac = 0.437f;   // ~0.448 s loop -> wraps multiple times in 1.2 s
    clip.reverse = false;

    const auto addedId = ate.addClipFromBuffer(trackId, clip, sineBuf, sr);
    EXPECT(addedId.isNotEmpty());

    const int blockSize = 512;
    const int numBlocks = 110; // ~1.27 s -> crosses at least 2 loop wrap boundaries
    std::vector<float> rendered;
    rendered.reserve(static_cast<size_t>(blockSize * numBlocks));

    juce::AudioBuffer<float> blockBuf(2, blockSize);
    for (int b = 0; b < numBlocks; ++b)
    {
        blockBuf.clear();
        mmg::AudioTrackEngine::RenderContext ctx;
        ctx.sampleRate = sr;
        ctx.numSamples = blockSize;
        ctx.transportPlaying = true;
        ctx.blockStartSeconds = static_cast<double>(b * blockSize) / sr;
        ctx.nativeBpm = 120.0;
        ctx.playbackRateRatio = 1.0;
        ctx.renderMetronome = false;
        ate.renderNextBlock(ctx, blockBuf, 0);

        for (int i = 0; i < blockSize; ++i)
            rendered.push_back(blockBuf.getSample(0, i));
    }

    float maxAdjacentDelta = 0.0f;
    float peak = 0.0f;
    for (size_t i = 32; i < rendered.size(); ++i)
    {
        EXPECT(std::isfinite(rendered[i]));
        peak = juce::jmax(peak, std::abs(rendered[i]));
        const float delta = std::abs(rendered[i] - rendered[i - 1]);
        maxAdjacentDelta = juce::jmax(maxAdjacentDelta, delta);
    }
    EXPECT(peak > 0.2f);
    EXPECT(maxAdjacentDelta < 0.08f);
}

//==============================================================================
// G17-CHOP-04: Bake Gain & Reverse
//==============================================================================
void testG17Chop04BakeGainAndReverse(const juce::File& tempRoot)
{
    std::cout << "[TEST] G17-CHOP-04 Bake Gain & Reverse..." << std::endl;

    const auto wavFile = tempRoot.getChildFile("g04_reverse_stem.wav");
    auto srcBuf = makeSineBuffer(44100.0, 2.0, 261.63, 0.6f, 2);
    EXPECT(writeWavFile(wavFile, *srcBuf, 44100.0));

    AppState appState;
    appState.getProjectState().newProject();
    appState.getProjectState().getMixerNode().removeAllChildren(nullptr);
    appState.getProjectState().addMidiTrack("Keys", "default_sine", false);

    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    const auto stem = addStemTrackAndClip(appState,
                                          engine,
                                          "Vocal Loop",
                                          wavFile,
                                          2.0,
                                          +3.0f, // clipGainDb
                                          -2.0f, // trackGainTrimDb -> baked = +1.0 dB
                                          false,
                                          0.0f,
                                          1.0f,
                                          true); // reverse = true

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);

    auto* inspector = viz.getAudioStemInspector();
    EXPECT(inspector != nullptr);

    // 1. bakeGainAndReverse = true
    UI::AudioStemInspector::StemChopUiOptions bakeOpts;
    bakeOpts.modeIndex = 0;
    bakeOpts.useLoopRegion = false;
    bakeOpts.bakeGainAndReverse = true;
    bakeOpts.snapZeroCrossings = false;
    inspector->triggerChopToPadsForTest(bakeOpts);

    auto& sampler = engine.getMpcPadSampler();
    const auto pad0Baked = sampler.getPadConfig(0);
    const auto pad15Baked = sampler.getPadConfig(15);
    EXPECT(pad0Baked.reverse == true);
    EXPECT(pad15Baked.reverse == true);
    EXPECT(std::abs(pad0Baked.gainDb - 1.0f) < 0.05f);
    EXPECT(std::abs(pad15Baked.gainDb - 1.0f) < 0.05f);
    // Reversed slice order: pad 0 is the LAST slice, pad 15 is the FIRST slice
    EXPECT(pad0Baked.sliceStartSample > pad15Baked.sliceStartSample);
    EXPECT(pad15Baked.sliceStartSample == 0);

    // 2. bakeGainAndReverse = false
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);
    UI::AudioStemInspector::StemChopUiOptions rawOpts = bakeOpts;
    rawOpts.bakeGainAndReverse = false;
    inspector->triggerChopToPadsForTest(rawOpts);

    const auto pad0Raw = sampler.getPadConfig(0);
    const auto pad15Raw = sampler.getPadConfig(15);
    EXPECT(pad0Raw.reverse == false);
    EXPECT(std::abs(pad0Raw.gainDb) < 0.01f);
    EXPECT(pad0Raw.sliceStartSample < pad15Raw.sliceStartSample);
    EXPECT(pad0Raw.sliceStartSample == 0);
}

//==============================================================================
// G17-CHOP-05: Transient Fallback & Bar Grid
//==============================================================================
void testG17Chop05TransientFallbackAndBarGrid()
{
    std::cout << "[TEST] G17-CHOP-05 Transient Fallback & Bar Grid..." << std::endl;

    // Silent/flat buffer with Transient mode -> cleanly falls back to 16 equal slices
    juce::AudioBuffer<float> silent(2, 88200);
    silent.clear();
    mmg::StemChopRequest transReq;
    transReq.mode = mmg::StemChopMode::Transient;
    transReq.useLoopRegion = false;
    transReq.maxSlices = 16;
    transReq.snapZeroCrossings = true;

    const auto fallbackSlices = mmg::MpcSampleChopper::chopWindow(silent, 44100.0, 88200, transReq);
    EXPECT(fallbackSlices.size() == 16);
    for (const auto& s : fallbackSlices)
        EXPECT(s.endSample > s.startSample);

    // BarQuarter at 120 BPM @ 48 kHz -> 24000-sample steps (capped at 16)
    auto longBuf = makeSineBuffer(48000.0, 10.0, 220.0, 0.5f, 2);
    mmg::StemChopRequest barReq;
    barReq.mode = mmg::StemChopMode::BarQuarter;
    barReq.useLoopRegion = false;
    barReq.projectBpm = 120.0;
    barReq.maxSlices = 16;
    barReq.snapZeroCrossings = false;

    const auto barSlices = mmg::MpcSampleChopper::chopWindow(*longBuf, 48000.0, longBuf->getNumSamples(), barReq);
    EXPECT(barSlices.size() == 16);
    for (size_t i = 0; i < barSlices.size(); ++i)
    {
        EXPECT(barSlices[i].startSample == static_cast<int64_t>(i) * 24000);
        EXPECT(barSlices[i].endSample == static_cast<int64_t>(i + 1) * 24000);
    }
}

//==============================================================================
// G17-CHOP-06: Live Playback (MIDI 36..51) + Choke Group 1
//==============================================================================
void testG17Chop06LivePlaybackAndChokeGroup1()
{
    std::cout << "[TEST] G17-CHOP-06 Live Playback + Choke Group 1..." << std::endl;

    const double sr = 44100.0;
    auto buf = makeSineBuffer(sr, 2.0, 330.0, 0.8f, 2);
    auto wrapped = mmg::MpcPadSampler::wrapSharedAudioBuffer(buf, sr, "ChokeTest");

    mmg::StemChopRequest req;
    req.mode = mmg::StemChopMode::Equal16;
    req.snapZeroCrossings = false;
    const auto slices = mmg::MpcSampleChopper::chopWindow(*buf, sr, buf->getNumSamples(), req);
    EXPECT(slices.size() == 16);

    mmg::MpcPadSampler sampler;
    sampler.prepareToPlay(sr, 512);

    mmg::MpcChopApplyOptions opts;
    opts.muteGroup = 1;
    opts.playMode = mmg::MpcPadPlayMode::OneShot;
    EXPECT(sampler.applyChopsToPads(wrapped, slices, opts) == 16);

    juce::AudioBuffer<float> block(2, 512);
    // Test all 16 pads via their Bank A MIDI notes, then remap chromatically 36..51 and verify all 16
    for (int p = 0; p < 16; ++p)
    {
        const int defaultNote = sampler.getPadConfig(p).midiNote;
        sampler.allNotesOff();
        EXPECT(sampler.triggerByMidiNote(defaultNote, 0.9f));
        block.clear();
        sampler.renderNextBlock(block, 0, 512);
        float peak = 0.0f;
        for (int i = 0; i < 512; ++i)
        {
            const float s = block.getSample(0, i);
            EXPECT(std::isfinite(s));
            peak = juce::jmax(peak, std::abs(s));
        }
        EXPECT(peak > 0.01f);
        sampler.setPadMidiNote(p, 36 + p);
    }

    for (int note = 36; note <= 51; ++note)
    {
        sampler.allNotesOff();
        EXPECT(sampler.triggerByMidiNote(note, 0.9f));
        float peak = 0.0f;
        for (int b = 0; b < 2; ++b)
        {
            block.clear();
            sampler.renderNextBlock(block, 0, 512);
            for (int i = 0; i < 512; ++i)
            {
                const float s = block.getSample(0, i);
                EXPECT(std::isfinite(s));
                EXPECT(std::abs(s) <= 2.0f);
                peak = juce::jmax(peak, std::abs(s));
            }
        }
        EXPECT(peak > 0.01f);
    }

    // Choke Group 1: trigger note 36, then trigger note 37 while note 36 plays
    sampler.allNotesOff();
    EXPECT(sampler.triggerByMidiNote(36, 0.9f));
    block.clear();
    sampler.renderNextBlock(block, 0, 256);
    EXPECT(sampler.getActiveVoiceCount() == 1);

    EXPECT(sampler.triggerByMidiNote(37, 0.9f));
    // 4 ms choke fade = ~176 samples at 44.1 kHz; rendering 512 samples completes the choke cleanly
    block.clear();
    sampler.renderNextBlock(block, 0, 512);
    EXPECT(sampler.getActiveVoiceCount() == 1);
}

//==============================================================================
// G17-CHOP-07: Single-Step Atomic Undo/Redo + .mmg Persistence Round-Trip
//==============================================================================
void testG17Chop07AtomicUndoRedoAndPersistence(const juce::File& tempRoot)
{
    std::cout << "[TEST] G17-CHOP-07 Single-Step Atomic Undo/Redo + Persistence..." << std::endl;

    const auto wavFile = tempRoot.getChildFile("g07_horns_stem.wav");
    auto srcBuf = makeSineBuffer(44100.0, 2.0, 293.66, 0.7f, 2);
    EXPECT(writeWavFile(wavFile, *srcBuf, 44100.0));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Bass", "default_sine", false);

    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    const auto stem = addStemTrackAndClip(appState,
                                          engine,
                                          "Horns Stem",
                                          wavFile,
                                          2.0,
                                          +2.5f,
                                          -0.5f, // baked gainDb = +2.0 dB
                                          false,
                                          0.0f,
                                          1.0f,
                                          true); // reverse = true

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);

    ps.getUndoManager().clearUndoHistory();
    const int tracksBefore = ps.getMixerNode().getNumChildren();

    UI::AudioStemInspector::StemChopUiOptions opts;
    opts.modeIndex = 0;
    opts.useLoopRegion = false;
    opts.muteGroup = 1;
    opts.oneShot = true;
    opts.bakeGainAndReverse = true;
    opts.snapZeroCrossings = true;
    viz.getAudioStemInspector()->triggerChopToPadsForTest(opts);
    pumpJuceMessageQueue(20);

    EXPECT(ps.getMixerNode().getNumChildren() == tracksBefore + 1);
    auto newTrackNode = ps.getMixerNode().getChild(tracksBefore);
    EXPECT(newTrackNode.isValid());
    EXPECT(newTrackNode.getProperty(Project::IDs::name).toString().startsWith("Sample: "));
    EXPECT(newTrackNode.getProperty(Project::IDs::instrumentId).toString() == "mpc_pads");

    auto padsNode = ps.getState().getChildWithName(Project::IDs::MPC_PADS);
    EXPECT(padsNode.isValid());
    EXPECT(padsNode.getNumChildren() == 16);

    // 1 Undo removes Sample track AND restores prior (empty) pads
    ps.undo();
    pumpJuceMessageQueue(40);
    EXPECT(ps.getMixerNode().getNumChildren() == tracksBefore);
    EXPECT(!ps.getState().getChildWithName(Project::IDs::MPC_PADS).isValid());
    EXPECT(!engine.getMpcPadSampler().hasAnyCustomSamples());

    // 1 Redo restores Sample track AND all 16 pads (zero-I/O reload from AudioTrackEngine)
    ps.redo();
    pumpJuceMessageQueue(40);
    EXPECT(ps.getMixerNode().getNumChildren() == tracksBefore + 1);
    padsNode = ps.getState().getChildWithName(Project::IDs::MPC_PADS);
    EXPECT(padsNode.isValid() && padsNode.getNumChildren() == 16);
    EXPECT(engine.getMpcPadSampler().hasCustomSample(0));
    EXPECT(engine.getMpcPadSampler().hasCustomSample(15));

    const auto expectedPad0 = engine.getMpcPadSampler().getPadConfig(0);
    const auto expectedPad15 = engine.getMpcPadSampler().getPadConfig(15);

    // .mmg XML save/load round-trip
    const auto mmgFile = tempRoot.getChildFile("g07_roundtrip.mmg");
    EXPECT(ps.saveProject(mmgFile));

    AppState appState2;
    mmg::AudioEngine engine2;
    engine2.getMpcPadSampler().prepareToPlay(44100.0, 512);
    EXPECT(appState2.getProjectState().loadProject(mmgFile));

    MpcPadDeckComponent deck2(engine2, &appState2.getProjectState());
    deck2.loadPadsFromProjectState();

    const auto loadedPad0 = engine2.getMpcPadSampler().getPadConfig(0);
    const auto loadedPad15 = engine2.getMpcPadSampler().getPadConfig(15);
    EXPECT(loadedPad0.samplePath == expectedPad0.samplePath);
    EXPECT(loadedPad0.sliceStartSample == expectedPad0.sliceStartSample);
    EXPECT(loadedPad0.sliceEndSample == expectedPad0.sliceEndSample);
    EXPECT(loadedPad0.reverse == true);
    EXPECT(std::abs(loadedPad0.gainDb - 2.0f) < 0.05f);
    EXPECT(loadedPad15.sliceStartSample == expectedPad15.sliceStartSample);
    EXPECT(loadedPad15.sliceEndSample == expectedPad15.sliceEndSample);
    EXPECT(loadedPad15.reverse == true);
    EXPECT(std::abs(loadedPad15.gainDb - 2.0f) < 0.05f);
}

//==============================================================================
// G17-CHOP-08: Files Tab Entry (RecentFilesPanel -> 16 Pads)
//==============================================================================
void testG17Chop08FilesTabEntry(const juce::File& tempRoot)
{
    std::cout << "[TEST] G17-CHOP-08 Files Tab Entry..." << std::endl;

    const auto wsDir = tempRoot.getChildFile("g08_workspace");
    const auto wavFile = wsDir.getChildFile("stems").getChildFile("vocal_hook.wav");
    auto srcBuf = makeSineBuffer(44100.0, 2.0, 440.0, 0.7f, 2);
    EXPECT(writeWavFile(wavFile, *srcBuf, 44100.0));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Drums", "default_sine", false);

    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.setOutputDirectory(wsDir);

    auto* filesPanel = viz.getRecentFilesPanel();
    EXPECT(filesPanel != nullptr);
    filesPanel->scanDirectorySynchronouslyForTest();
    EXPECT(filesPanel->getVisibleFileCount() >= 1);

    int targetRow = -1;
    for (int r = 0; r < filesPanel->getVisibleFileCount(); ++r)
    {
        if (filesPanel->getVisibleFileAt(r).getFileName() == "vocal_hook.wav")
        {
            targetRow = r;
            break;
        }
    }
    EXPECT(targetRow >= 0);
    filesPanel->selectRowForTest(targetRow);
    EXPECT(filesPanel->isChopToPadsButtonEnabled());

    EXPECT(filesPanel->triggerChopSelectedToPadsForTest(0, false));

    bool foundSampleTrack = false;
    auto mixer = ps.getMixerNode();
    for (int i = 0; i < mixer.getNumChildren(); ++i)
    {
        auto t = mixer.getChild(i);
        if (t.getProperty(Project::IDs::name).toString() == "Sample: vocal_hook"
            && t.getProperty(Project::IDs::instrumentId).toString() == "mpc_pads")
        {
            foundSampleTrack = true;
            break;
        }
    }
    EXPECT(foundSampleTrack);

    for (int p = 0; p < 16; ++p)
        EXPECT(engine.getMpcPadSampler().hasCustomSample(p));

    EXPECT(viz.getCurrentTab() == 1);
    EXPECT(viz.getMpcPadDeck() != nullptr);
    EXPECT(viz.getMpcPadDeck()->isVisible());
    EXPECT(viz.getMpcPadDeck()->isShowingPadsView());
}

//==============================================================================
// G17-CHOP-09: AudioStemInspector Precision Loop, Z-Snap, Overlay & Layout
//==============================================================================
void testG17Chop09AudioStemInspectorOverlayAndLayout(const juce::File& tempRoot)
{
    std::cout << "[TEST] G17-CHOP-09 AudioStemInspector Overlay, Z-Snap & Layout..." << std::endl;

    const auto wavFile = tempRoot.getChildFile("g09_loop_stem.wav");
    auto srcBuf = makeSineBuffer(44100.0, 2.0, 220.0, 0.75f, 2);
    EXPECT(writeWavFile(wavFile, *srcBuf, 44100.0));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    const auto stem = addStemTrackAndClip(appState, engine, "Lead Stem", wavFile, 2.0);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);

    auto* inspector = viz.getAudioStemInspector();
    EXPECT(inspector != nullptr);

    // Z-Snap default ON & -> 16 Pads enabled for bound clip
    EXPECT(inspector->isZeroCrossingSnapEnabled());
    EXPECT(inspector->isChopToPadsButtonEnabled());

    // Precision 0.05% (0..100% range, 0.05 step) loop sliders check
    int precisionSlidersFound = 0;
    for (int i = 0; i < inspector->getNumChildComponents(); ++i)
    {
        if (auto* s = dynamic_cast<juce::Slider*>(inspector->getChildComponent(i)))
        {
            const double interval = s->getInterval();
            if (interval > 0.0 && interval <= 0.051 && s->getMaximum() >= 99.0 && s->getMaximum() <= 100.1)
                ++precisionSlidersFound;
        }
    }
    EXPECT(precisionSlidersFound >= 2);

    // Live preview callback populates 16 slices & click-to-audition starts chop preview voice
    UI::AudioStemInspector::StemChopUiOptions previewOpts;
    previewOpts.modeIndex = 0;
    previewOpts.useLoopRegion = false;
    previewOpts.snapZeroCrossings = true;
    EXPECT(inspector->onChopPreviewRequested != nullptr);
    inspector->onChopPreviewRequested(stem.projectTrackIdx, 0, previewOpts);
    EXPECT(inspector->isChopPreviewActive());
    EXPECT(inspector->getChopPreviewSliceCount() == 16);

    inspector->clickChopPreviewSliceForTest(3);
    EXPECT(engine.getMpcPadSampler().isChopPreviewPlaying());
    engine.getMpcPadSampler().stopChopPreview();

    // Direct callback spy on standalone inspector + zero overlapping child bounds at 820x260 & 1100x360
    UI::AudioStemInspector standalone;
    UI::AudioStemInspector::BoundStemState st;
    st.projectTrackIndex = 0;
    st.audioTrackId = 1;
    st.primaryClipId = 0;
    st.trackName = "Brass Stem";
    st.clipFileName = "g09_loop_stem.wav";
    st.loopEnabled = true;
    st.loopStartFrac = 0.25f;
    st.loopEndFrac = 0.75f;
    standalone.bindToAudioTrack(st, srcBuf, 44100.0);
    standalone.setLoopletExpanded(true);

    std::vector<std::pair<float, float>> norm16;
    for (int i = 0; i < 16; ++i)
        norm16.emplace_back(static_cast<float>(i) / 16.0f, static_cast<float>(i + 1) / 16.0f);
    standalone.setChopPreviewSlices(norm16, true);
    EXPECT(standalone.getChopPreviewSliceCount() == 16);

    int clickedSlice = -1;
    standalone.onChopPreviewSliceClicked = [&](int idx) { clickedSlice = idx; };
    standalone.clickChopPreviewSliceForTest(3);
    EXPECT(clickedSlice == 3);

    standalone.setLayoutMode(UI::AudioStemInspector::LayoutMode::FullEditor);
    standalone.setBounds(0, 0, 820, 260);
    EXPECT(standalone.hasZeroOverlappingChildren());
    standalone.setBounds(0, 0, 1100, 360);
    EXPECT(standalone.hasZeroOverlappingChildren());

    standalone.setLayoutMode(UI::AudioStemInspector::LayoutMode::CompactDock);
    standalone.setBounds(0, 0, 820, 260);
    EXPECT(standalone.hasZeroOverlappingChildren());
    standalone.setBounds(0, 0, 1100, 360);
    EXPECT(standalone.hasZeroOverlappingChildren());
}

//==============================================================================
// G17-CHOP-10: Open in Chop Editor Zero-Copy Handoff
//==============================================================================
void testG17Chop10OpenInChopEditorHandoff(const juce::File& tempRoot)
{
    std::cout << "[TEST] G17-CHOP-10 Open in Chop Editor Handoff..." << std::endl;

    const auto wavFile = tempRoot.getChildFile("g10_editor_stem.wav");
    auto srcBuf = makeSineBuffer(44100.0, 2.0, 220.0, 0.75f, 2);
    EXPECT(writeWavFile(wavFile, *srcBuf, 44100.0));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Drums", "default_sine", false);

    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    const auto stem = addStemTrackAndClip(appState, engine, "Synth Stem", wavFile, 2.0);
    mmg::AudioTrackEngine::DecodedClipView view;
    EXPECT(engine.getAudioTrackEngine().getClipDecodedView(stem.audioTrackId, stem.clipId, view));
    EXPECT(view.buffer != nullptr);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);

    auto* inspector = viz.getAudioStemInspector();
    EXPECT(inspector != nullptr);
    EXPECT(inspector->onOpenInChopEditorRequested != nullptr);

    UI::AudioStemInspector::StemChopUiOptions opts;
    opts.modeIndex = 0; // Equal16
    opts.useLoopRegion = false;
    opts.snapZeroCrossings = true;
    inspector->onOpenInChopEditorRequested(stem.projectTrackIdx, 0, opts);

    EXPECT(viz.getCurrentTab() == 1);
    auto* padDeck = viz.getMpcPadDeck();
    EXPECT(padDeck != nullptr);
    EXPECT(padDeck->isVisible());
    EXPECT(!padDeck->isShowingPadsView());

    auto* chopEditor = padDeck->getChopEditor();
    EXPECT(chopEditor != nullptr);
    if (chopEditor != nullptr)
    {
        auto loaded = chopEditor->getLoadedSample();
        EXPECT(loaded != nullptr);
        if (loaded != nullptr)
            EXPECT(loaded->sharedBuffer.get() == view.buffer.get());
        EXPECT(chopEditor->getNumSlices() == 16);
    }
}

//==============================================================================
// G18C-4: Studio Browser -> Live Sampler Typed Section Prefill & Sync Button
//==============================================================================
void testG18C04BrowserToSamplerTypedPrefillAndSync()
{
    std::cout << "[TEST] G18C-4 Studio Browser -> Live Sampler Typed Prefill & Sync..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Drums", "default_sine", false);

    mmg::AudioEngine engine;
    engine.getMpcPadSampler().prepareToPlay(44100.0, 512);

    VisualizationPanel visPanel(appState, engine);
    visPanel.setBounds(0, 0, 1280, 720);
    visPanel.showTab(5); // Browser tab

    auto* browser = visPanel.getStudioBrowser();
    EXPECT(browser != nullptr);
    if (browser == nullptr)
        return;

    // 1. Inject simulated YouTube Shorts media probe @ 14.0s, mark In @ 14s, advance to 22s, mark Out @ 22s
    browser->injectMediaProbeJsonForTest(
        R"({"href":"https://youtube.com/shorts/Fna_LG8sMNQ","hasVideo":true,"currentTime":14.0,"duration":28.0,"paused":false})");
    browser->triggerMarkInForTest();
    EXPECT(browser->hasMarkedInPoint());
    EXPECT(browser->getMarkInButtonText() == "In 0:14");

    browser->injectMediaProbeJsonForTest(
        R"({"href":"https://youtube.com/shorts/Fna_LG8sMNQ","hasVideo":true,"currentTime":22.0,"duration":28.0,"paused":false})");
    browser->triggerMarkOutForTest();
    EXPECT(browser->hasMarkedOutPoint());
    EXPECT(browser->getMarkOutButtonText() == "Out 0:22");

    // 2. Click "Send to Sampler" -> switches to Tab 1 + Pad Deck + Chop view + YouTube tab with exact 0:14..0:22
    browser->triggerSendToSamplerForTest();
    pumpJuceMessageQueue(15);

    EXPECT(visPanel.getCurrentTab() == 1);
    auto* padDeck = visPanel.getMpcPadDeck();
    EXPECT(padDeck != nullptr);
    if (padDeck == nullptr)
        return;
    EXPECT(padDeck->isVisible());
    EXPECT(!padDeck->isShowingPadsView());

    auto* chop = padDeck->getChopEditor();
    EXPECT(chop != nullptr);
    if (chop == nullptr)
        return;
    EXPECT(chop->getActiveCaptureTab() == MpcSampleChopComponent::CaptureTab::YouTubeUrl);
    EXPECT(chop->getYouTubeUrlText() == "https://youtube.com/shorts/Fna_LG8sMNQ");
    EXPECT(chop->getYouTubeStartText() == "0:14");
    EXPECT(chop->getYouTubeEndText() == "0:22");
    EXPECT(std::abs(chop->getYouTubeDurationSeconds() - 8.0) < 0.15);

    // 3. Clear marks via URL navigation & inject live probe time 18.0s -> Sync updates Start cleanly to "0:18"
    browser->injectMediaProbeJsonForTest(
        R"({"href":"https://youtube.com/shorts/SYNC_CLIP_18","hasVideo":true,"currentTime":18.0,"duration":28.0,"paused":false})");
    EXPECT(!browser->hasMarkedInPoint());
    EXPECT(!browser->hasMarkedOutPoint());

    chop->triggerYouTubeSyncButtonForTest();
    pumpJuceMessageQueue(10);

    EXPECT(chop->getActiveCaptureTab() == MpcSampleChopComponent::CaptureTab::YouTubeUrl);
    EXPECT(chop->getYouTubeUrlText() == "https://youtube.com/shorts/SYNC_CLIP_18");
    EXPECT(chop->getYouTubeStartText() == "0:18");
    EXPECT(chop->getYouTubeEndText() == "0:28");
    EXPECT(std::abs(chop->getYouTubeDurationSeconds() - 10.0) < 0.15);

    // 4. Legacy sendUrlToSampler(url) delegates through sendSelectionToSampler and honors ?t= timestamps
    EXPECT(visPanel.sendUrlToSampler("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=45"));
    EXPECT(chop->getYouTubeStartText() == "0:45");
    EXPECT(chop->getYouTubeEndText() == "1:15");
    EXPECT(std::abs(chop->getYouTubeDurationSeconds() - 30.0) < 0.15);
}

//==============================================================================
// G21.2-A2: PythonManager UDP Port Detection & Non-Blocking Reuse (No Duplicate)
//==============================================================================
void testG212A2PythonManagerPortReuseAndFastStart()
{
    std::cout << "[TEST] G21.2-A2 PythonManager UDP Port Detection & Fast Reuse..." << std::endl;

    int testPort = 19876;
    while (testPort < 19950 && PythonManager::isPortAlreadyInUse(testPort))
        ++testPort;
    EXPECT(!PythonManager::isPortAlreadyInUse(testPort));

    juce::DatagramSocket probeSock(false);
    probeSock.setEnablePortReuse(false);
    const bool bound = probeSock.bindToPort(testPort, "127.0.0.1");
    EXPECT(bound);

    EXPECT(PythonManager::isPortAlreadyInUse(testPort));

    PythonManager pm;
    const double t0 = juce::Time::getMillisecondCounterHiRes();
    const bool started = pm.startServer({}, {}, testPort, false);
    const double elapsedMs = juce::Time::getMillisecondCounterHiRes() - t0;

    EXPECT(started);
    EXPECT(elapsedMs < 200.0);
    EXPECT(!pm.isRunning()); // Reused existing server without spawning a duplicate child process

    probeSock.shutdown();
    EXPECT(!PythonManager::isPortAlreadyInUse(testPort));
}

//==============================================================================
// G21.2-B1: AudioStemInspector 1-Click Loop Stem Toggle & VisualizationPanel Sync
//==============================================================================
void testG212B1AudioStemInspectorLoopStemToggle(const juce::File& tempRoot)
{
    std::cout << "[TEST] G21.2-B1 AudioStemInspector Loop Stem Toggle & Transport Sync..." << std::endl;

    // 1. Standalone AudioStemInspector layout, bounds, callback & bind preservation
    {
        auto srcBuf = makeSineBuffer(44100.0, 2.0, 330.0, 0.5f, 2);
        UI::AudioStemInspector inspector;
        UI::AudioStemInspector::BoundStemState st;
        st.projectTrackIndex = 2;
        st.audioTrackId = 7;
        st.primaryClipId = 1;
        st.trackName = "Orchestral Brass Stem";
        st.clipFileName = "brass_stem.wav";
        st.isNeuralStem = true;
        inspector.bindToAudioTrack(st, srcBuf, 44100.0);

        // CompactDock @ 900x124
        inspector.setLayoutMode(UI::AudioStemInspector::LayoutMode::CompactDock);
        inspector.setBounds(0, 0, 900, 124);
        const auto compactBtn = inspector.getTransportLoopStemButtonBounds();
        EXPECT(!compactBtn.isEmpty());
        EXPECT(inspector.getLocalBounds().contains(compactBtn));
        EXPECT(inspector.hasZeroOverlappingChildren());

        // FullEditor @ 1200x480
        inspector.setLayoutMode(UI::AudioStemInspector::LayoutMode::FullEditor);
        inspector.setBounds(0, 0, 1200, 480);
        const auto fullBtn = inspector.getTransportLoopStemButtonBounds();
        EXPECT(!fullBtn.isEmpty());
        EXPECT(inspector.getLocalBounds().contains(fullBtn));
        EXPECT(inspector.hasZeroOverlappingChildren());

        int cbCount = 0;
        int lastTrackIdx = -1;
        int lastClipId = -1;
        bool lastWantLoop = false;
        inspector.onTransportLoopStemToggled = [&](int trackIdx, int clipId, bool shouldLoop) {
            ++cbCount;
            lastTrackIdx = trackIdx;
            lastClipId = clipId;
            lastWantLoop = shouldLoop;
        };

        EXPECT(!inspector.isTransportLoopStemActive());
        inspector.clickTransportLoopStemForTest();
        EXPECT(inspector.isTransportLoopStemActive());
        EXPECT(cbCount == 1);
        EXPECT(lastTrackIdx == 2);
        EXPECT(lastClipId == 1);
        EXPECT(lastWantLoop);

        // bindToAudioTrack must preserve isTransportLoopStemActive() == true
        inspector.bindToAudioTrack(st, srcBuf, 44100.0);
        EXPECT(inspector.isTransportLoopStemActive());

        // Second click toggles OFF
        inspector.clickTransportLoopStemForTest();
        EXPECT(!inspector.isTransportLoopStemActive());
        EXPECT(cbCount == 2);
        EXPECT(lastTrackIdx == 2);
        EXPECT(lastClipId == 1);
        EXPECT(!lastWantLoop);

        // bindToAudioTrack preserves OFF too
        inspector.bindToAudioTrack(st, srcBuf, 44100.0);
        EXPECT(!inspector.isTransportLoopStemActive());
    }

    // 2. End-to-end VisualizationPanel + AudioEngine Loop Stem toggle & track-switch sync
    {
        const auto wavA = tempRoot.getChildFile("g212b1_stem_a.wav");
        const auto wavB = tempRoot.getChildFile("g212b1_stem_b.wav");
        auto bufA = makeSineBuffer(44100.0, 4.0, 261.63, 0.5f, 2);
        auto bufB = makeSineBuffer(44100.0, 2.0, 392.00, 0.5f, 2);
        EXPECT(writeWavFile(wavA, *bufA, 44100.0));
        EXPECT(writeWavFile(wavB, *bufB, 44100.0));

        AppState appState;
        appState.setBPM(120);
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        ps.addMidiTrack("Drums", "default_sine", false);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);

        const auto stemA = addStemTrackAndClip(appState, engine, "Brass Stem A", wavA, 4.0);
        const auto stemB = addStemTrackAndClip(appState, engine, "Strings Stem B", wavB, 2.0);
        // Move stemA to beat 4.0 (2.0 s @ 120 BPM) so [startSec, endSec] = [2.0, 6.0]
        {
            auto clipsA = engine.getAudioTrackEngine().getTrackClips(stemA.audioTrackId);
            EXPECT(!clipsA.empty());
            if (!clipsA.empty())
            {
                clipsA[0].startBeats = 4.0;
                engine.getAudioTrackEngine().updateClip(stemA.audioTrackId, clipsA[0]);
            }
            auto nodeA = ps.findAudioClipNode(stemA.clipId);
            if (nodeA.isValid())
                nodeA.setProperty(Project::IDs::startBeats, 4.0, nullptr);
        }

        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1280, 720);
        viz.showTab(0);

        int hostSyncCount = 0;
        double hostLoopStart = -1.0;
        double hostLoopEnd = -1.0;
        bool hostLoopEnabled = false;
        viz.onStemTransportLoopRegionChanged = [&](double s, double e, bool en) {
            ++hostSyncCount;
            hostLoopStart = s;
            hostLoopEnd = e;
            hostLoopEnabled = en;
        };

        viz.selectTrackForTest(stemA.projectTrackIdx);
        auto* inspector = viz.getAudioStemInspector();
        EXPECT(inspector != nullptr);
        if (inspector == nullptr)
            return;

        EXPECT(!inspector->isTransportLoopStemActive());
        inspector->clickTransportLoopStemForTest();
        EXPECT(inspector->isTransportLoopStemActive());
        EXPECT(engine.isLooping());
        EXPECT(engine.hasLoopRegion());
        EXPECT(std::abs(engine.getLoopRegionStart() - 2.0) <= 0.05);
        EXPECT(std::abs(engine.getLoopRegionEnd() - 6.0) <= 0.05);
        EXPECT(hostSyncCount == 1);
        EXPECT(hostLoopEnabled);
        EXPECT(std::abs(hostLoopStart - 2.0) <= 0.05);
        EXPECT(std::abs(hostLoopEnd - 6.0) <= 0.05);

        // Switching to stemB (range [0.0, 2.0]) must truthfully sync Loop Stem pill OFF
        viz.selectTrackForTest(stemB.projectTrackIdx);
        EXPECT(!inspector->isTransportLoopStemActive());

        // Switching back to stemA ([2.0, 6.0]) must truthfully sync Loop Stem pill ON
        viz.selectTrackForTest(stemA.projectTrackIdx);
        EXPECT(inspector->isTransportLoopStemActive());

        // Clicking Loop Stem OFF clears AudioEngine loop region and disables looping
        inspector->clickTransportLoopStemForTest();
        EXPECT(!inspector->isTransportLoopStemActive());
        EXPECT(!engine.isLooping());
        EXPECT(!engine.hasLoopRegion());
        EXPECT(hostSyncCount == 2);
        EXPECT(!hostLoopEnabled);
    }
}

//==============================================================================
// G21.3-A2: Loop Stem -> ArrangementView Blue Loop Bar & Toggle Sync
//==============================================================================
void testG213A2LoopStemArrangementViewSync(const juce::File& tempRoot)
{
    std::cout << "[TEST] G21.3-A2 Loop Stem -> ArrangementView Blue Loop Bar Sync..." << std::endl;

    const auto stemWav = tempRoot.getChildFile("g213_a2_16bar_stem.wav");
    // 16 bars at 120 BPM = 32.0 seconds (2.0 s/bar)
    auto stemBuf = makeSineBuffer(44100.0, 32.0, 220.0, 0.55f, 2);
    EXPECT(writeWavFile(stemWav, *stemBuf, 44100.0));

    AppState appState;
    appState.setBPM(120);
    appState.getProjectState().newProject();
    appState.getProjectState().getMixerNode().removeAllChildren(nullptr);
    appState.getProjectState().addMidiTrack("Strings", "default_sine", false);

    mmg::AudioEngine engine;
    engine.setNativeBpm(120.0);
    engine.prepareToPlay(512, 44100.0);

    // 16-bar stem starting at Bar 1 (startBeats = 0.0, durationSeconds = 32.0)
    const auto stem = addStemTrackAndClip(appState, engine, "Brass Stem", stemWav, 32.0);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.setBPM(120);
    viz.showTab(0);
    viz.selectTrackForTest(stem.projectTrackIdx);

    auto* inspector = viz.getAudioStemInspector();
    auto* arrange = viz.getArrangementViewForTest();
    EXPECT(inspector != nullptr);
    EXPECT(arrange != nullptr);
    if (inspector == nullptr || arrange == nullptr)
        return;

    // Trigger Loop Stem ON -> ArrangeView blue bar locks to Bars 1-16 (0..16) and Loop button ON
    EXPECT(!inspector->isTransportLoopStemActive());
    inspector->clickTransportLoopStemForTest();
    EXPECT(inspector->isTransportLoopStemActive());
    EXPECT(arrange->getSelectedLoopStartBar0() == 0);
    EXPECT(arrange->getSelectedLoopEndBar0() == 16);
    EXPECT(arrange->isArrangeLoopToggleOn() == true);
    EXPECT(arrange->getLoopRangeReadoutText() == "Bars 1-16");

    // Trigger Loop Stem OFF -> ArrangeView Loop toggle turns OFF while preserving 0..16 range (not stale Bars 1-4)
    inspector->clickTransportLoopStemForTest();
    EXPECT(!inspector->isTransportLoopStemActive());
    EXPECT(arrange->isArrangeLoopToggleOn() == false);
    EXPECT(arrange->getSelectedLoopStartBar0() == 0);
    EXPECT(arrange->getSelectedLoopEndBar0() == 16);
    EXPECT(arrange->getLoopRangeReadoutText() == "Bars 1-16");
}

//==============================================================================
// G22-A1: AudioStemInspector Refine Button Bounds, Zero Overlap & Forwarding
//==============================================================================
void testG22A1AudioStemInspectorRefineButtonAndForwarding(const juce::File& tempRoot)
{
    std::cout << "[TEST] G22-A1 AudioStemInspector Refine Button Bounds & VisualizationPanel Forwarding..." << std::endl;

    // 1. Standalone AudioStemInspector bounds, visibility, zero overlap & callback
    {
        auto srcBuf = makeSineBuffer(44100.0, 2.0, 293.66, 0.5f, 2);
        UI::AudioStemInspector inspector;
        UI::AudioStemInspector::BoundStemState st;
        st.projectTrackIndex = 3;
        st.audioTrackId = 9;
        st.primaryClipId = 2;
        st.trackName = "Neural Brass";
        st.clipFileName = "neural_brass.wav";
        st.isNeuralStem = true;
        inspector.bindToAudioTrack(st, srcBuf, 44100.0);

        auto findAudButtonBounds = [&inspector]() -> juce::Rectangle<int>
        {
            for (int i = 0; i < inspector.getNumChildComponents(); ++i)
            {
                if (auto* btn = dynamic_cast<juce::Button*>(inspector.getChildComponent(i)))
                {
                    if (btn->isVisible() && btn->getButtonText().containsIgnoreCase("Aud"))
                        return btn->getBounds();
                }
            }
            return {};
        };

        // CompactDock @ 900x124
        inspector.setLayoutMode(UI::AudioStemInspector::LayoutMode::CompactDock);
        inspector.setBounds(0, 0, 900, 124);
        EXPECT(inspector.isRefineStemButtonVisible());
        const auto compactRefine = inspector.getRefineStemButtonBounds();
        const auto compactLoop = inspector.getTransportLoopStemButtonBounds();
        const auto compactAud = findAudButtonBounds();
        EXPECT(!compactRefine.isEmpty());
        EXPECT(!compactLoop.isEmpty());
        EXPECT(!compactAud.isEmpty());
        EXPECT(inspector.getLocalBounds().contains(compactRefine));
        EXPECT(!compactRefine.intersects(compactLoop));
        EXPECT(!compactRefine.intersects(compactAud));
        EXPECT(compactRefine.getX() >= compactLoop.getRight());
        EXPECT(inspector.hasZeroOverlappingChildren());

        // FullEditor @ 1200x480
        inspector.setLayoutMode(UI::AudioStemInspector::LayoutMode::FullEditor);
        inspector.setBounds(0, 0, 1200, 480);
        EXPECT(inspector.isRefineStemButtonVisible());
        const auto fullRefine = inspector.getRefineStemButtonBounds();
        const auto fullLoop = inspector.getTransportLoopStemButtonBounds();
        const auto fullAud = findAudButtonBounds();
        EXPECT(!fullRefine.isEmpty());
        EXPECT(!fullLoop.isEmpty());
        EXPECT(!fullAud.isEmpty());
        EXPECT(inspector.getLocalBounds().contains(fullRefine));
        EXPECT(!fullRefine.intersects(fullLoop));
        EXPECT(!fullRefine.intersects(fullAud));
        EXPECT(fullRefine.getX() >= fullLoop.getRight());
        EXPECT(inspector.hasZeroOverlappingChildren());

        int refineCount = 0;
        int gotTrackIdx = -1;
        int gotClipId = -1;
        inspector.onRefineStemRequested = [&](int trackIdx, int clipId) {
            ++refineCount;
            gotTrackIdx = trackIdx;
            gotClipId = clipId;
        };

        inspector.clickRefineStemForTest();
        EXPECT(refineCount == 1);
        EXPECT(gotTrackIdx == 3);
        EXPECT(gotClipId == 2);
    }

    // 2. VisualizationPanel forwarding of AudioStemInspector::onRefineStemRequested
    {
        const auto stemWav = tempRoot.getChildFile("g22_a1_refine_stem.wav");
        auto stemBuf = makeSineBuffer(44100.0, 4.0, 220.0, 0.5f, 2);
        EXPECT(writeWavFile(stemWav, *stemBuf, 44100.0));

        AppState appState;
        appState.setBPM(120);
        appState.getProjectState().newProject();
        appState.getProjectState().getMixerNode().removeAllChildren(nullptr);
        appState.getProjectState().addMidiTrack("Strings", "default_sine", false);

        mmg::AudioEngine engine;
        engine.setNativeBpm(120.0);
        engine.prepareToPlay(512, 44100.0);

        const auto stem = addStemTrackAndClip(appState, engine, "Neural Brass", stemWav, 4.0);

        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1280, 720);
        viz.setBPM(120);
        viz.showTab(0);
        viz.selectTrackForTest(stem.projectTrackIdx);

        int fwdCount = 0;
        int fwdTrackIdx = -1;
        int fwdAudioTrackId = -1;
        int fwdClipOrdinal = -1;
        viz.onRefineStemRequested = [&](int trackIdx, int audioTrackId, int clipOrdinal) {
            ++fwdCount;
            fwdTrackIdx = trackIdx;
            fwdAudioTrackId = audioTrackId;
            fwdClipOrdinal = clipOrdinal;
        };

        auto* inspector = viz.getAudioStemInspector();
        EXPECT(inspector != nullptr);
        if (inspector != nullptr)
        {
            EXPECT(inspector->isRefineStemButtonVisible());
            inspector->clickRefineStemForTest();
        }
        EXPECT(fwdCount == 1);
        EXPECT(fwdTrackIdx == stem.projectTrackIdx);
        EXPECT(fwdAudioTrackId == stem.audioTrackId);
        EXPECT(fwdClipOrdinal == 0);
    }
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    const auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("apollo_s17b_chop16_tests_" + juce::String(juce::Random::getSystemRandom().nextInt(1000000)));
    tempRoot.createDirectory();

    testG17Chop01ZeroCopySharedBuffer(tempRoot);
    testG17Chop02LoopWindowedChop();
    testG17Chop03ZeroCrossingSnapAndLoopAntiPop();
    testG17Chop04BakeGainAndReverse(tempRoot);
    testG17Chop05TransientFallbackAndBarGrid();
    testG17Chop06LivePlaybackAndChokeGroup1();
    testG17Chop07AtomicUndoRedoAndPersistence(tempRoot);
    testG17Chop08FilesTabEntry(tempRoot);
    testG17Chop09AudioStemInspectorOverlayAndLayout(tempRoot);
    testG17Chop10OpenInChopEditorHandoff(tempRoot);
    testG18C04BrowserToSamplerTypedPrefillAndSync();
    testG212A2PythonManagerPortReuseAndFastStart();
    testG212B1AudioStemInspectorLoopStemToggle(tempRoot);
    testG213A2LoopStemArrangementViewSync(tempRoot);
    testG22A1AudioStemInspectorRefineButtonAndForwarding(tempRoot);

    pumpJuceMessageQueue(20);
    tempRoot.deleteRecursively();

    if (gFailures == 0)
    {
        std::cout << "[PASS] All ApolloStemChop16PadsTests passed! (15/15 gates, "
                  << gChecks << " checks)" << std::endl;
        return 0;
    }

    std::cerr << "[FAIL] ApolloStemChop16PadsTests had " << gFailures
              << " failure(s) out of " << gChecks << " checks." << std::endl;
    return 1;
}
