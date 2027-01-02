/*
  ==============================================================================

    PerTrackPadKitsAndRecordTests.cpp

    Headless C++ E2E verification for Slice 18B & Slice 18.1:
      - G18B-01: Concurrent per-track 16-pad kits isolation, DSP routing
                 (mute/vol/pan/meters), "+ Sample Trk" ordering, & offline WAV bounce
      - G18B-02: Multi-kit .mmg persistence round-trip, collectAndCopy bundling,
                 Undo/Redo isolation, & legacy single-<MPC_PADS> compatibility
      - G18B-03: Saved Sample Kits dropdown scan, selection/load, & active
                 "Sample Kit: <Name>" label vs empty "Sample Pad Track"
      - G18B-04: Arranger R / OVR <-> Pad Deck Rec / Ovr bidirectional sync,
                 Audio track OVR hiding, & single-target mutual exclusion
      - G18B-05: Transport Rec visual ARM/REC states & Zero Master WAV Hijack guard
      - G18B-06: Chop Preview sampler track-switch isolation sanity check
      - G18.1-01: Arrange-Tab QWERTY & 10-Key audition + live recording
      - G18.1-02: Clean non-error Transport ARM/REC status banner
      - G18.1-03: Zero-drift lock-safe MidiPlayer swap & zero double-trigger
      - G18.1-04: Output latency compensation & loop-wrap notification

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "Audio/MpcPadSampler.h"
#include "Audio/MpcSampleChopper.h"
#include "Project/ProjectState.h"
#include "UI/VisualizationPanel.h"
#include "UI/TransportComponent.h"
#include "UI/Theme/ColourScheme.h"
#include "UI/TrackList/TrackHeaderComponent.h"
#include "UI/TrackList/ArrangementView.h"
#include "UI/Visualization/MpcPadDeckComponent.h"
#include "UI/Visualization/MpcSampleChopComponent.h"

#include <cmath>
#include <iostream>
#include <memory>
#include <vector>

namespace juce::detail
{
bool dispatchNextMessageOnSystemQueue(bool returnIfNoPendingMessages);
}

namespace
{

int gChecksPassed = 0;
int gChecksFailed = 0;

#define EXPECT(cond)                                                                              \
    do                                                                                            \
    {                                                                                             \
        if (cond)                                                                                 \
        {                                                                                         \
            ++gChecksPassed;                                                                      \
        }                                                                                         \
        else                                                                                      \
        {                                                                                         \
            ++gChecksFailed;                                                                      \
            std::cerr << "[FAIL] Line " << __LINE__ << ": " << #cond << std::endl;                \
        }                                                                                         \
    } while (false)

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
                                                         double durationSec,
                                                         double freqHz,
                                                         float amplitude = 0.65f,
                                                         int numChannels = 2)
{
    const int numSamples = juce::jmax(1, static_cast<int>(std::llround(sampleRate * durationSec)));
    auto buf = std::make_shared<juce::AudioBuffer<float>>(numChannels, numSamples);
    const double twoPiOverSr = (2.0 * juce::MathConstants<double>::pi) / sampleRate;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        float* dst = buf->getWritePointer(ch);
        for (int i = 0; i < numSamples; ++i)
            dst[i] = amplitude * static_cast<float>(std::sin(twoPiOverSr * freqHz * static_cast<double>(i)));
    }
    return buf;
}

bool writeWavFile(const juce::File& file, const juce::AudioBuffer<float>& buffer, double sampleRate)
{
    file.getParentDirectory().createDirectory();
    if (file.existsAsFile())
        file.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> out(file.createOutputStream());
    if (out == nullptr)
        return false;
    auto options = juce::AudioFormatWriterOptions{}
        .withSampleRate(sampleRate)
        .withNumChannels(buffer.getNumChannels())
        .withBitsPerSample(24);
    auto writer = wav.createWriterFor(out, options);
    if (writer == nullptr)
        return false;
    return writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples());
}

double measureGoertzelMagnitude(const float* samples, int numSamples, double sampleRate, double targetFreqHz)
{
    if (samples == nullptr || numSamples <= 1 || sampleRate <= 0.0)
        return 0.0;
    const double omega = (2.0 * juce::MathConstants<double>::pi * targetFreqHz) / sampleRate;
    const double coeff = 2.0 * std::cos(omega);
    const double twoPiOverNm1 = (2.0 * juce::MathConstants<double>::pi) / static_cast<double>(numSamples - 1);
    double sPrev = 0.0;
    double sPrev2 = 0.0;
    for (int i = 0; i < numSamples; ++i)
    {
        const double hann = 0.5 * (1.0 - std::cos(twoPiOverNm1 * static_cast<double>(i)));
        const double s = static_cast<double>(samples[i]) * hann + coeff * sPrev - sPrev2;
        sPrev2 = sPrev;
        sPrev = s;
    }
    const double power = sPrev2 * sPrev2 + sPrev * sPrev - coeff * sPrev * sPrev2;
    return (2.0 * std::sqrt(juce::jmax(0.0, power))) / static_cast<double>(numSamples);
}

struct StemFixture
{
    int projectTrackIdx = -1;
    int audioTrackId = -1;
    juce::String clipId;
};

StemFixture addAudioStemTrack(AppState& appState,
                              mmg::AudioEngine& engine,
                              const juce::String& trackName,
                              const juce::File& wavFile,
                              double durationSec)
{
    StemFixture out;
    auto& ps = appState.getProjectState();
    auto trackNode = ps.addAudioTrack(trackName, 0, true);
    out.projectTrackIdx = static_cast<int>(trackNode.getProperty(Project::IDs::index, -1));
    out.audioTrackId = static_cast<int>(trackNode.getProperty(Project::IDs::audioTrackId, -1));
    out.clipId = "clip_" + juce::String(out.audioTrackId);

    ps.addAudioClip(out.projectTrackIdx,
                    out.clipId,
                    trackName,
                    wavFile.getFullPathName(),
                    0.0,
                    120.0,
                    0.0,
                    durationSec,
                    0.0f,
                    0.0,
                    0.0,
                    false,
                    0xff2ec4b6u,
                    false);

    auto& ate = engine.getAudioTrackEngine();
    if (out.audioTrackId <= 0)
    {
        out.audioTrackId = ate.addTrack(trackName);
        trackNode.setProperty(Project::IDs::audioTrackId, out.audioTrackId, nullptr);
    }
    else
    {
        ate.addTrack(trackName, out.audioTrackId);
    }

    mmg::AudioClipData clip;
    clip.id = out.clipId;
    clip.name = trackName;
    clip.filePath = wavFile.getFullPathName();
    clip.startBeats = 0.0;
    clip.recordedBpm = 120.0;
    clip.sourceOffsetSeconds = 0.0;
    clip.durationSeconds = durationSec;
    ate.addClip(out.audioTrackId, clip);
    return out;
}

int getTrackAudioMidiChannel(Project::ProjectState& ps, int projectTrackIdx)
{
    auto node = ps.findTrackNode(projectTrackIdx);
    if (!node.isValid())
        return -1;
    if (node.hasProperty(Project::IDs::midiChannel))
        return juce::jlimit(0, 15, static_cast<int>(node.getProperty(Project::IDs::midiChannel)));
    return juce::jlimit(0, 15, projectTrackIdx);
}

struct ScopedUserKitsDirOverride
{
    explicit ScopedUserKitsDirOverride(const juce::File& dir)
    {
        UI::TrackHeaderComponent::setSavedUserKitsDirectoryOverrideForTest(dir);
    }
    ~ScopedUserKitsDirOverride()
    {
        UI::TrackHeaderComponent::setSavedUserKitsDirectoryOverrideForTest({});
    }
};

//==============================================================================
// G18B-01: Concurrent Per-Track Kits Isolation, Routing & Offline Bounce
//==============================================================================
void testG18B01PerTrackIsolationRoutingAndBounce(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18B-01 Concurrent Per-Track Kits Isolation, Routing & Bounce..." << std::endl;

    const double sr = 44100.0;
    const auto wav440 = tempRoot.getChildFile("g01_brass_440.wav");
    const auto wav880 = tempRoot.getChildFile("g01_strings_880.wav");
    const auto wav660 = tempRoot.getChildFile("g01_keys_660.wav");
    EXPECT(writeWavFile(wav440, *makeSineBuffer(sr, 2.0, 440.0, 0.7f, 2), sr));
    EXPECT(writeWavFile(wav880, *makeSineBuffer(sr, 2.0, 880.0, 0.7f, 2), sr));
    EXPECT(writeWavFile(wav660, *makeSineBuffer(sr, 2.0, 660.0, 0.7f, 2), sr));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Bass", "default_sine", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);

    const auto stemA = addAudioStemTrack(appState, engine, "Brass 440", wav440, 2.0);
    const auto stemB = addAudioStemTrack(appState, engine, "Strings 880", wav880, 2.0);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);

    UI::AudioStemInspector::StemChopUiOptions opts;
    opts.modeIndex = 0;
    opts.useLoopRegion = false;
    opts.muteGroup = 0;
    opts.oneShot = true;
    opts.bakeGainAndReverse = false;
    opts.snapZeroCrossings = true;

    // 1. Chop Stem A (440 Hz) -> creates Sample Track A
    viz.selectTrackForTest(stemA.projectTrackIdx);
    viz.getAudioStemInspector()->triggerChopToPadsForTest(opts);
    pumpJuceMessageQueue(20);

    const int trackAIdx = viz.getSelectedTrackIndex();
    const int chA = getTrackAudioMidiChannel(ps, trackAIdx);
    EXPECT(trackAIdx >= 0 && chA >= 0);
    EXPECT(engine.getMpcPadSamplerForTrack(chA).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(chA).getPadConfig(0).samplePath.containsIgnoreCase("g01_brass_440.wav"));

    // 2. Chop Stem B (880 Hz) -> creates Sample Track B without touching Track A!
    viz.selectTrackForTest(stemB.projectTrackIdx);
    viz.getAudioStemInspector()->triggerChopToPadsForTest(opts);
    pumpJuceMessageQueue(20);

    const int trackBIdx = viz.getSelectedTrackIndex();
    const int chB = getTrackAudioMidiChannel(ps, trackBIdx);
    EXPECT(trackBIdx >= 0 && trackBIdx != trackAIdx);
    EXPECT(chB >= 0 && chB != chA);
    EXPECT(engine.getMpcPadSamplerForTrack(chB).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(chB).getPadConfig(0).samplePath.containsIgnoreCase("g01_strings_880.wav"));

    // CRITICAL: Track A's kit MUST remain 100% untouched!
    EXPECT(engine.getMpcPadSamplerForTrack(chA).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(chA).getPadConfig(0).samplePath.containsIgnoreCase("g01_brass_440.wav"));

    // Verify Arranger active kit labels on both tracks
    if (auto* arr = viz.getArrangementView())
    {
        auto* hdrA = arr->getTrackList().getTrackHeader(trackAIdx);
        auto* hdrB = arr->getTrackList().getTrackHeader(trackBIdx);
        EXPECT(hdrA != nullptr && hdrA->getDisplayedInstrumentName() == "Sample Kit: Brass 440");
        EXPECT(hdrB != nullptr && hdrB->getDisplayedInstrumentName() == "Sample Kit: Strings 880");
    }

    // 3. Test "+ Sample Trk" from MpcSampleChopComponent while Track B is selected
    auto* padDeck = viz.getMpcPadDeck();
    EXPECT(padDeck != nullptr && padDeck->getChopEditor() != nullptr);
    auto decoded660 = mmg::MpcPadSampler::decodeSampleFile(wav660, engine.getAudioFormatManager(), 10.0);
    EXPECT(decoded660 != nullptr);
    padDeck->getChopEditor()->loadSharedSample(decoded660, 120.0, {}, true);
    EXPECT(padDeck->getChopEditor()->triggerApplySlicesToPadsForTest(true));
    pumpJuceMessageQueue(20);

    const int trackCIdx = viz.getSelectedTrackIndex();
    const int chC = getTrackAudioMidiChannel(ps, trackCIdx);
    EXPECT(trackCIdx != trackAIdx && trackCIdx != trackBIdx);
    EXPECT(chC != chA && chC != chB);
    EXPECT(engine.getMpcPadSamplerForTrack(chC).getPadConfig(0).samplePath.containsIgnoreCase("g01_keys_660.wav"));
    // Track A and Track B MUST STILL BE UNTOUCHED!
    EXPECT(engine.getMpcPadSamplerForTrack(chA).getPadConfig(0).samplePath.containsIgnoreCase("g01_brass_440.wav"));
    EXPECT(engine.getMpcPadSamplerForTrack(chB).getPadConfig(0).samplePath.containsIgnoreCase("g01_strings_880.wav"));

    // 4. Verify real-time DSP concurrent polyphony, per-track mute, volume, pan, and meters
    auto ensureEngineTrack = [&](int ch)
    {
        while (engine.getNumTracks() <= ch)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));
        engine.setTrackMpcSampleOnly(ch, true);
        if (auto* t = engine.getTrack(ch))
        {
            t->setMute(false);
            t->setVolume(1.0f);
            t->setPan(0.0f);
        }
    };
    ensureEngineTrack(chA);
    ensureEngineTrack(chB);

    auto renderBlockWithConcurrentNotes = [&](int numBlocks, juce::AudioBuffer<float>& outBuf)
    {
        const int blockSize = 512;
        outBuf.setSize(2, blockSize * numBlocks);
        outBuf.clear();
        juce::AudioBuffer<float> block(2, blockSize);

        engine.stopAllLiveNotes();
        // Trigger note 36 simultaneously on BOTH chA and chB via their per-track samplers
        engine.getMpcPadSamplerForTrack(chA).triggerByMidiNote(36, 0.95f);
        engine.getMpcPadSamplerForTrack(chB).triggerByMidiNote(36, 0.95f);

        for (int b = 0; b < numBlocks; ++b)
        {
            block.clear();
            juce::AudioSourceChannelInfo info(&block, 0, blockSize);
            engine.getNextAudioBlock(info);
            for (int ch = 0; ch < 2; ++ch)
                outBuf.copyFrom(ch, b * blockSize, block, ch, 0, blockSize);
        }
    };

    // 4a. Both active -> distinct 440 Hz AND 880 Hz concurrent energy
    juce::AudioBuffer<float> mixBuf;
    renderBlockWithConcurrentNotes(8, mixBuf);
    const double mag440Both = measureGoertzelMagnitude(mixBuf.getReadPointer(0), mixBuf.getNumSamples(), sr, 440.0);
    const double mag880Both = measureGoertzelMagnitude(mixBuf.getReadPointer(0), mixBuf.getNumSamples(), sr, 880.0);
    EXPECT(mag440Both > 0.02);
    EXPECT(mag880Both > 0.02);

    // 4b. Mute Track A -> 440 Hz silenced, 880 Hz unaffected, meters independent
    if (auto* tA = engine.getTrack(chA)) tA->setMute(true);
    juce::AudioBuffer<float> mutedABuf;
    renderBlockWithConcurrentNotes(8, mutedABuf);
    const double mag440Muted = measureGoertzelMagnitude(mutedABuf.getReadPointer(0), mutedABuf.getNumSamples(), sr, 440.0);
    const double mag880Muted = measureGoertzelMagnitude(mutedABuf.getReadPointer(0), mutedABuf.getNumSamples(), sr, 880.0);
    EXPECT(mag440Muted < 0.001);
    EXPECT(mag880Muted > 0.02);
    EXPECT(engine.getTrack(chA) != nullptr && engine.getTrack(chA)->getPeakLevel() < 0.001f);
    EXPECT(engine.getTrack(chB) != nullptr && engine.getTrack(chB)->getPeakLevel() > 0.02f);

    // 4c. Unmute Track A, hard-pan A Left (-1.0) and B Right (+1.0), scale A volume down
    if (auto* tA = engine.getTrack(chA))
    {
        tA->setMute(false);
        tA->setVolume(0.5f);
        tA->setPan(-1.0f);
    }
    if (auto* tB = engine.getTrack(chB))
    {
        tB->setVolume(1.0f);
        tB->setPan(1.0f);
    }
    juce::AudioBuffer<float> pannedBuf;
    renderBlockWithConcurrentNotes(8, pannedBuf);
    const double mag440L = measureGoertzelMagnitude(pannedBuf.getReadPointer(0), pannedBuf.getNumSamples(), sr, 440.0);
    const double mag440R = measureGoertzelMagnitude(pannedBuf.getReadPointer(1), pannedBuf.getNumSamples(), sr, 440.0);
    const double mag880L = measureGoertzelMagnitude(pannedBuf.getReadPointer(0), pannedBuf.getNumSamples(), sr, 880.0);
    const double mag880R = measureGoertzelMagnitude(pannedBuf.getReadPointer(1), pannedBuf.getNumSamples(), sr, 880.0);
    EXPECT(mag440L > mag440R * 4.0);
    EXPECT(mag880R > mag880L * 4.0);

    // 5. Offline renderToWavFile() bounce contains BOTH kits
    if (auto* tA = engine.getTrack(chA)) { tA->setVolume(1.0f); tA->setPan(0.0f); }
    if (auto* tB = engine.getTrack(chB)) { tB->setVolume(1.0f); tB->setPan(0.0f); }

    juce::MidiFile midiFile;
    midiFile.setTicksPerQuarterNote(480);
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    seq.addEvent(juce::MidiMessage::noteOn(chA + 1, 36, (juce::uint8)110), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(chA + 1, 36), 480.0);
    seq.addEvent(juce::MidiMessage::noteOn(chB + 1, 36, (juce::uint8)110), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(chB + 1, 36), 480.0);
    seq.updateMatchedPairs();
    midiFile.addTrack(seq);

    engine.loadMidiData(midiFile);
    ensureEngineTrack(chA);
    ensureEngineTrack(chB);

    const auto bounceWav = tempRoot.getChildFile("g01_bounce_both_kits.wav");
    EXPECT(engine.renderToWavFile(bounceWav, sr, 24));
    EXPECT(bounceWav.existsAsFile());

    std::unique_ptr<juce::AudioFormatReader> reader(engine.getAudioFormatManager().createReaderFor(bounceWav));
    EXPECT(reader != nullptr && reader->lengthInSamples > 4096);
    if (reader != nullptr)
    {
        const int readLen = static_cast<int>(juce::jmin<juce::int64>(reader->lengthInSamples, 22050));
        juce::AudioBuffer<float> bounced(static_cast<int>(reader->numChannels), readLen);
        reader->read(&bounced, 0, readLen, 0, true, true);
        const double b440 = measureGoertzelMagnitude(bounced.getReadPointer(0), readLen, sr, 440.0);
        const double b880 = measureGoertzelMagnitude(bounced.getReadPointer(0), readLen, sr, 880.0);
        EXPECT(b440 > 0.02);
        EXPECT(b880 > 0.02);
    }
}

//==============================================================================
// G18B-02: Multi-Kit .mmg Round-Trip, collectAndCopy, Undo/Redo & Legacy Fallback
//==============================================================================
void testG18B02PersistenceCollectUndoAndLegacy(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18B-02 Multi-Kit .mmg Round-Trip, collectAndCopy, Undo/Redo & Legacy..." << std::endl;

    const double sr = 44100.0;
    const auto wavA = tempRoot.getChildFile("g02_kitA_440.wav");
    const auto wavB = tempRoot.getChildFile("g02_kitB_880.wav");
    EXPECT(writeWavFile(wavA, *makeSineBuffer(sr, 1.5, 440.0, 0.7f, 2), sr));
    EXPECT(writeWavFile(wavB, *makeSineBuffer(sr, 1.5, 880.0, 0.7f, 2), sr));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Lead", "default_sine", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);

    const auto stemA = addAudioStemTrack(appState, engine, "BrassKit", wavA, 1.5);
    const auto stemB = addAudioStemTrack(appState, engine, "StringsKit", wavB, 1.5);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);

    UI::AudioStemInspector::StemChopUiOptions optsA;
    optsA.modeIndex = 0;
    optsA.muteGroup = 1;
    optsA.oneShot = true;
    optsA.bakeGainAndReverse = false;

    viz.selectTrackForTest(stemA.projectTrackIdx);
    viz.getAudioStemInspector()->triggerChopToPadsForTest(optsA);
    pumpJuceMessageQueue(20);
    const int trackAIdx = viz.getSelectedTrackIndex();
    const int chA = getTrackAudioMidiChannel(ps, trackAIdx);
    EXPECT(chA >= 0);

    // Customize Track A pad 0 params and persist
    engine.getMpcPadSamplerForTrack(chA).setPadTuneSemitones(0, 3.0f);
    engine.getMpcPadSamplerForTrack(chA).setPadReverse(0, true);
    viz.getMpcPadDeck()->savePadsToProjectState();

    // Commit Track B inside its own undo transaction
    ps.getUndoManager().clearUndoHistory();
    const int countBeforeB = ps.getMixerNode().getNumChildren();
    viz.selectTrackForTest(stemB.projectTrackIdx);
    viz.getAudioStemInspector()->triggerChopToPadsForTest(optsA);
    pumpJuceMessageQueue(20);
    const int trackBIdx = viz.getSelectedTrackIndex();
    const int chB = getTrackAudioMidiChannel(ps, trackBIdx);
    EXPECT(chB >= 0 && chB != chA);
    EXPECT(ps.getMixerNode().getNumChildren() == countBeforeB + 1);

    // Undo Track B -> Track A's kit MUST remain intact; Track B removed!
    ps.undo();
    pumpJuceMessageQueue(40);
    EXPECT(ps.getMixerNode().getNumChildren() == countBeforeB);
    EXPECT(engine.getMpcPadSamplerForTrack(chA).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(chA).getPadConfig(0).samplePath.containsIgnoreCase("g02_kitA_440.wav"));
    EXPECT(!engine.getMpcPadSamplerForTrack(chB).hasAnyCustomSamples());

    // Redo Track B -> BOTH Track A and Track B kits restored!
    ps.redo();
    pumpJuceMessageQueue(40);
    EXPECT(ps.getMixerNode().getNumChildren() == countBeforeB + 1);
    EXPECT(engine.getMpcPadSamplerForTrack(chA).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(chB).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(chA).getPadConfig(0).reverse == true);
    EXPECT(std::abs(engine.getMpcPadSamplerForTrack(chA).getPadConfig(0).tuneSemitones - 3.0f) < 0.05f);

    // Customize Track B pad 0 tune & save .mmg
    engine.getMpcPadSamplerForTrack(chB).setPadTuneSemitones(0, -5.0f);
    viz.getMpcPadDeck()->setActiveTrackContext(trackBIdx, chB, "Sample: StringsKit");
    viz.getMpcPadDeck()->savePadsToProjectState();

    const auto expectedA0 = engine.getMpcPadSamplerForTrack(chA).getPadConfig(0);
    const auto expectedB0 = engine.getMpcPadSamplerForTrack(chB).getPadConfig(0);

    const auto mmgFile = tempRoot.getChildFile("g02_multi_kit.mmg");
    EXPECT(ps.saveProject(mmgFile));

    // Reload into fresh AppState + AudioEngine + MpcPadDeckComponent
    AppState appState2;
    mmg::AudioEngine engine2;
    engine2.prepareToPlay(512, sr);
    EXPECT(appState2.getProjectState().loadProject(mmgFile));

    MpcPadDeckComponent deck2(engine2, &appState2.getProjectState());
    deck2.loadPadsFromProjectState();

    const auto loadedA0 = engine2.getMpcPadSamplerForTrack(chA).getPadConfig(0);
    const auto loadedB0 = engine2.getMpcPadSamplerForTrack(chB).getPadConfig(0);
    EXPECT(engine2.getMpcPadSamplerForTrack(chA).hasCustomSample(0));
    EXPECT(engine2.getMpcPadSamplerForTrack(chB).hasCustomSample(0));
    EXPECT(loadedA0.samplePath == expectedA0.samplePath);
    EXPECT(loadedA0.sliceStartSample == expectedA0.sliceStartSample);
    EXPECT(loadedA0.sliceEndSample == expectedA0.sliceEndSample);
    EXPECT(loadedA0.reverse == true);
    EXPECT(std::abs(loadedA0.tuneSemitones - 3.0f) < 0.05f);
    EXPECT(loadedB0.samplePath == expectedB0.samplePath);
    EXPECT(loadedB0.sliceStartSample == expectedB0.sliceStartSample);
    EXPECT(loadedB0.sliceEndSample == expectedB0.sliceEndSample);
    EXPECT(std::abs(loadedB0.tuneSemitones - (-5.0f)) < 0.05f);
    EXPECT(appState2.getProjectState().findTrackNode(trackAIdx).getProperty(Project::IDs::mpcKitName).toString() == "BrassKit");
    EXPECT(appState2.getProjectState().findTrackNode(trackBIdx).getProperty(Project::IDs::mpcKitName).toString() == "StringsKit");

    // Verify collectAndCopy collects BOTH tracks' WAVs deduplicated
    const auto bundleDir = tempRoot.getChildFile("g02_collected");
    bundleDir.createDirectory();
    const auto collectedMmg = bundleDir.getChildFile("bundled_project.mmg");
    const int collectedCount = appState2.getProjectState().collectAndCopy(collectedMmg);
    EXPECT(collectedCount >= 2);
    EXPECT(appState2.getProjectState().saveProject(collectedMmg));

    const auto samplesSubdir = bundleDir.getChildFile("bundled_project_files").getChildFile("audio").getChildFile("samples");
    EXPECT(samplesSubdir.isDirectory());
    const auto collectedWavs = samplesSubdir.findChildFiles(juce::File::findFiles, false, "*.wav");
    EXPECT(collectedWavs.size() >= 2);

    // Verify legacy single-<MPC_PADS playbackTrack="2"> fallback (NO <TRACK>/<MPC_PADS> children)
    AppState legacyState;
    auto& lps = legacyState.getProjectState();
    lps.newProject();
    lps.getMixerNode().removeAllChildren(nullptr);
    lps.addMidiTrack("T0", "default_sine", false);
    lps.addMidiTrack("T1", "default_sine", false);
    lps.addMidiTrack("LegacyKit", "mpc_pads", false);

    auto legacyRootPads = lps.getMpcPadsNode();
    legacyRootPads.removeAllChildren(nullptr);
    legacyRootPads.setProperty(Project::IDs::playbackTrack, 2, nullptr);
    juce::ValueTree pad0(Project::IDs::PAD);
    pad0.setProperty(Project::IDs::index, 0, nullptr);
    pad0.setProperty(Project::IDs::name, "LegacyKick", nullptr);
    pad0.setProperty(Project::IDs::sourceType, static_cast<int>(mmg::MpcPadSourceType::SampleFile), nullptr);
    pad0.setProperty(Project::IDs::samplePath, wavA.getFullPathName(), nullptr);
    pad0.setProperty(Project::IDs::midiNote, 36, nullptr);
    pad0.setProperty(Project::IDs::rootNote, 36, nullptr);
    pad0.setProperty(Project::IDs::volume, 0.9f, nullptr);
    legacyRootPads.addChild(pad0, -1, nullptr);

    const auto legacyMmg = tempRoot.getChildFile("g02_legacy_single_root.mmg");
    EXPECT(lps.saveProject(legacyMmg));

    AppState legacyReload;
    mmg::AudioEngine legacyEngine;
    legacyEngine.prepareToPlay(512, sr);
    EXPECT(legacyReload.getProjectState().loadProject(legacyMmg));

    MpcPadDeckComponent legacyDeck(legacyEngine, &legacyReload.getProjectState());
    legacyDeck.loadPadsFromProjectState();

    EXPECT(legacyEngine.getMpcPadSamplerForTrack(2).hasCustomSample(0));
    EXPECT(!legacyEngine.getMpcPadSamplerForTrack(0).hasCustomSample(0));
    EXPECT(legacyEngine.getMpcPadSamplerForTrack(2).getPadConfig(0).name == "LegacyKick");
    EXPECT(legacyEngine.getMpcPadSampler().hasCustomSample(0));
}

//==============================================================================
// G18B-03: Saved Sample Kits Dropdown Scan, Load & Active Label
//==============================================================================
void testG18B03SavedSampleKitsDropdownAndLabel(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18B-03 Saved Sample Kits Dropdown Scan, Load & Active Label..." << std::endl;

    const double sr = 44100.0;
    const auto tempKitsDir = tempRoot.getChildFile("g03_user_kits");
    tempKitsDir.createDirectory();
    ScopedUserKitsDirOverride kitsDirGuard(tempKitsDir);

    const auto wavStrings = tempRoot.getChildFile("g03_strings.wav");
    const auto wavBrass = tempRoot.getChildFile("g03_brass.wav");
    EXPECT(writeWavFile(wavStrings, *makeSineBuffer(sr, 1.0, 880.0, 0.7f, 2), sr));
    EXPECT(writeWavFile(wavBrass, *makeSineBuffer(sr, 1.0, 440.0, 0.7f, 2), sr));

    // Export 2 self-contained .xpm kits into tempKitsDir
    mmg::AudioEngine exportEngine;
    exportEngine.prepareToPlay(512, sr);
    {
        auto& s = exportEngine.getMpcPadSamplerForTrack(0);
        auto dec = mmg::MpcPadSampler::decodeSampleFile(wavStrings, exportEngine.getAudioFormatManager(), 10.0);
        EXPECT(dec != nullptr);
        std::vector<mmg::MpcChopSlice> slices = { { 0, 22050 }, { 22050, 44100 } };
        EXPECT(s.applyChopsToPads(dec, slices, 0, 1, 0.0f, mmg::MpcPadPlayMode::OneShot) == 2);
        const auto xpm1 = tempKitsDir.getChildFile("Neural Strings").getChildFile("Neural Strings.xpm");
        xpm1.getParentDirectory().createDirectory();
        EXPECT(s.exportXpmKit(xpm1, "Neural Strings", true));
    }
    {
        auto& s = exportEngine.getMpcPadSamplerForTrack(1);
        auto dec = mmg::MpcPadSampler::decodeSampleFile(wavBrass, exportEngine.getAudioFormatManager(), 10.0);
        EXPECT(dec != nullptr);
        std::vector<mmg::MpcChopSlice> slices = { { 0, 22050 }, { 22050, 44100 } };
        EXPECT(s.applyChopsToPads(dec, slices, 0, 1, 0.0f, mmg::MpcPadPlayMode::OneShot) == 2);
        const auto xpm2 = tempKitsDir.getChildFile("Warm Brass").getChildFile("Warm Brass.xpm");
        xpm2.getParentDirectory().createDirectory();
        EXPECT(s.exportXpmKit(xpm2, "Warm Brass", true));
    }

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Empty Pads", "mpc_pads", false);
    ps.addMidiTrack("Target Kit Track", "default_sine", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    pumpJuceMessageQueue(12);

    auto* arr = viz.getArrangementView();
    EXPECT(arr != nullptr);
    auto* emptyHdr = arr->getTrackList().getTrackHeader(0);
    auto* targetHdr = arr->getTrackList().getTrackHeader(1);
    EXPECT(emptyHdr != nullptr && targetHdr != nullptr);

    // Empty mpc_pads track displays generic "Sample Pad Track"
    EXPECT(emptyHdr->getDisplayedInstrumentName() == "Sample Pad Track");

    // Dropdown lazy scan lists both saved kits
    const auto kitNames = targetHdr->getSavedUserKitNamesForTest();
    EXPECT(kitNames.size() == 2);
    EXPECT(kitNames.contains("Neural Strings"));
    EXPECT(kitNames.contains("Warm Brass"));

    // Verify popup menu contains "Saved Sample Kits (2)" submenu
    bool foundSavedKitsSubmenu = false;
    if (auto* rootMenu = targetHdr->getInstrumentRootMenuForTest())
    {
        juce::PopupMenu::MenuItemIterator it(*rootMenu);
        while (it.next())
        {
            if (it.getItem().subMenu != nullptr && it.getItem().text == "Saved Sample Kits (2)")
            {
                foundSavedKitsSubmenu = true;
                break;
            }
        }
    }
    EXPECT(foundSavedKitsSubmenu);

    // Select "Neural Strings" from Track 1's instrument dropdown
    EXPECT(targetHdr->selectSavedUserKitForTest("Neural Strings"));
    pumpJuceMessageQueue(16);

    const int targetCh = getTrackAudioMidiChannel(ps, 1);
    EXPECT(targetCh >= 0);
    EXPECT(engine.isTrackMpcSampleOnly(targetCh));
    EXPECT(engine.getMpcPadSamplerForTrack(targetCh).hasCustomSample(0));
    EXPECT(engine.getMpcPadSamplerForTrack(targetCh).hasCustomSample(1));
    EXPECT(!engine.getMpcPadSamplerForTrack(0).hasAnyCustomSamples());
    EXPECT(targetHdr->getDisplayedInstrumentName() == "Sample Kit: Neural Strings");
    EXPECT(emptyHdr->getDisplayedInstrumentName() == "Sample Pad Track");

    auto targetNode = ps.findTrackNode(1);
    EXPECT(targetNode.getProperty(Project::IDs::instrumentId).toString() == "mpc_pads");
    EXPECT(targetNode.getProperty(Project::IDs::mpcKitName).toString() == "Neural Strings");
    EXPECT(targetNode.getProperty(Project::IDs::mpcKitPath).toString().endsWithIgnoreCase("Neural Strings.xpm"));
    EXPECT(targetNode.getChildWithName(Project::IDs::MPC_PADS).isValid());

    // Saved .apollo_inst custom instruments appear live in Track Header "Apollo Hybrid & Custom" submenu
    const auto tempHybridDir = tempRoot.getChildFile("g03_user_hybrids");
    tempHybridDir.createDirectory();
    UI::TrackHeaderComponent::setSavedHybridInstrumentsDirectoryOverrideForTest(tempHybridDir);
    auto customPatch = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches().front();
    customPatch.id = "user_inst:golden_velvet_grand";
    customPatch.displayName = "Golden Velvet Grand";
    customPatch.family = "Keys";
    EXPECT(mmg::HybridInstrumentPatch::saveToFile(
        customPatch, tempHybridDir.getChildFile("golden_velvet_grand.apollo_inst")));

    const auto hybridNames = targetHdr->getSavedHybridInstrumentNamesForTest();
    EXPECT(hybridNames.size() == 1);
    EXPECT(hybridNames.contains("Golden Velvet Grand"));

    bool foundHybridSubmenu = false;
    if (auto* rootMenu = targetHdr->getInstrumentRootMenuForTest())
    {
        juce::PopupMenu::MenuItemIterator it(*rootMenu);
        while (it.next())
        {
            if (it.getItem().subMenu != nullptr
                && it.getItem().text.startsWith("Apollo Hybrid & Custom ("))
            {
                foundHybridSubmenu = true;
                break;
            }
        }
    }
    EXPECT(foundHybridSubmenu);

    EXPECT(targetHdr->selectSavedHybridInstrumentForTest("Golden Velvet Grand"));
    pumpJuceMessageQueue(12);
    EXPECT(targetHdr->getSelectedInstrumentId() == "user_inst:golden_velvet_grand");
    EXPECT(targetHdr->getDisplayedInstrumentName() == "Golden Velvet Grand");
    UI::TrackHeaderComponent::setSavedHybridInstrumentsDirectoryOverrideForTest(juce::File());
}

//==============================================================================
// G18B-04: Arranger R / OVR <-> Pad Deck Rec / Ovr Bidirectional Sync
//==============================================================================
void testG18B04ArrangerPadDeckRecordSync()
{
    std::cout << "[TEST] G18B-04 Arranger R / OVR <-> Pad Deck Rec / Ovr Sync..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addAudioTrack("Vocals Audio", 0, false);       // Track 0 (Audio)
    ps.addMidiTrack("Drums MIDI", "default_sine", false); // Track 1 (MIDI)
    ps.addMidiTrack("Pads A", "mpc_pads", false);     // Track 2 (Sample Pad)
    ps.addMidiTrack("Pads B", "mpc_pads", false);     // Track 3 (Sample Pad)

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    pumpJuceMessageQueue(12);

    auto* arr = viz.getArrangementView();
    auto* padDeck = viz.getMpcPadDeck();
    EXPECT(arr != nullptr && padDeck != nullptr);

    auto* hdr0 = arr->getTrackList().getTrackHeader(0);
    auto* hdr1 = arr->getTrackList().getTrackHeader(1);
    auto* hdr2 = arr->getTrackList().getTrackHeader(2);
    auto* hdr3 = arr->getTrackList().getTrackHeader(3);
    EXPECT(hdr0 != nullptr && hdr1 != nullptr && hdr2 != nullptr && hdr3 != nullptr);

    // Visibility rules: R visible on all tracks; OVR visible ONLY on MIDI/Sample tracks (!isAudio)
    EXPECT(hdr0->isArmButtonVisible());
    EXPECT(!hdr0->isOverdubButtonVisible());
    EXPECT(hdr1->isArmButtonVisible() && hdr1->isOverdubButtonVisible());
    EXPECT(hdr2->isArmButtonVisible() && hdr2->isOverdubButtonVisible());
    EXPECT(hdr3->isArmButtonVisible() && hdr3->isOverdubButtonVisible());

    // 1. Click R on Track 2 -> Track 2 R=on/OVR=off, Pad Deck Rec=on/Ovr=off, Audio NOT armed/probed
    hdr2->triggerArmButtonClickForTest();
    pumpJuceMessageQueue(10);

    EXPECT(viz.getSelectedTrackIndex() == 2);
    EXPECT(hdr2->isMidiRecordArmed() && !hdr2->isMidiOverdubArmed());
    EXPECT(!hdr1->isMidiRecordArmed() && !hdr1->isMidiOverdubArmed());
    EXPECT(!hdr3->isMidiRecordArmed() && !hdr3->isMidiOverdubArmed());
    EXPECT(padDeck->isStepRecordEnabled() && !padDeck->isOverdubEnabled());
    EXPECT(engine.isRecordingArmed());
    EXPECT(!engine.getAudioTrackEngine().hasAnyArmedTrack());
    EXPECT(!static_cast<bool>(ps.findTrackNode(2).getProperty(Project::IDs::armed, false)));

    // 2. Click OVR on Track 3 -> Track 2 cleared, Track 3 OVR=on/R=off, Pad Deck Rec=off/Ovr=on
    hdr3->triggerOverdubButtonClickForTest();
    pumpJuceMessageQueue(10);

    EXPECT(viz.getSelectedTrackIndex() == 3);
    EXPECT(!hdr2->isMidiRecordArmed() && !hdr2->isMidiOverdubArmed());
    EXPECT(!hdr3->isMidiRecordArmed() && hdr3->isMidiOverdubArmed());
    EXPECT(!padDeck->isStepRecordEnabled() && padDeck->isOverdubEnabled());
    EXPECT(engine.isRecordingArmed());

    // 3. Switching to MIDI Track 1 moves lit OVR pill to Track 1; selecting Audio Track 0 leaves MIDI arm untouched
    viz.selectTrackForTest(1);
    pumpJuceMessageQueue(8);
    EXPECT(!hdr3->isMidiOverdubArmed() && hdr1->isMidiOverdubArmed());
    EXPECT(padDeck->isOverdubEnabled());

    viz.selectTrackForTest(0);
    pumpJuceMessageQueue(8);
    EXPECT(padDeck->isOverdubEnabled());
    EXPECT(engine.isRecordingArmed());

    // 4. Disarm from Pad Deck -> clears Arranger pills & disarms AudioEngine
    padDeck->setRecordOverdubState(false, false, {});
    pumpJuceMessageQueue(8);
    EXPECT(!hdr1->isMidiRecordArmed() && !hdr1->isMidiOverdubArmed());
    EXPECT(!hdr2->isMidiRecordArmed() && !hdr2->isMidiOverdubArmed());
    EXPECT(!hdr3->isMidiRecordArmed() && !hdr3->isMidiOverdubArmed());
    EXPECT(!padDeck->isStepRecordEnabled() && !padDeck->isOverdubEnabled());
    EXPECT(!engine.isRecordingArmed());
}

//==============================================================================
// G18B-05: Transport Rec Routing, ARM/REC Visuals & Zero Master WAV Hijack Guard
//==============================================================================
void testG18B05TransportRecAndZeroMasterWavHijack(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18B-05 Transport Rec Visuals & Zero Master WAV Hijack Guard..." << std::endl;

    const double sr = 44100.0;
    const auto masterWav = tempRoot.getChildFile("g05_master_reference.wav");
    EXPECT(writeWavFile(masterWav, *makeSineBuffer(sr, 2.0, 220.0, 0.5f, 2), sr));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    auto audioNode = ps.addAudioTrack("Vocal Rec", 0, false);
    const int audioTrackId = static_cast<int>(audioNode.getProperty(Project::IDs::audioTrackId, 0));
    ps.addMidiTrack("Sample Pads", "mpc_pads", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    EXPECT(engine.loadAudioFile(masterWav));
    engine.setPreferLiveTracksMix(false);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    TransportComponent transport(appState, engine);
    transport.setBounds(0, 0, 1000, 48);

    // (a) Master WAV loaded + Audio Track armed: Audio takes priority, ZERO Master WAV hijack!
    const int resolvedAudioId = engine.getAudioTrackEngine().addTrack("Vocal Rec", audioTrackId > 0 ? audioTrackId : -1);
    engine.getAudioTrackEngine().setTrackArmed(resolvedAudioId, true);
    EXPECT(engine.getAudioTrackEngine().hasAnyArmedTrack());
    EXPECT(!engine.isPreferLiveTracksMix());
    EXPECT(!engine.isRecordingArmed());
    transport.refreshTransportButtonStates();
    EXPECT(transport.getRecordButtonTextForTest() == "Rec");

    // (b) Disarm Audio Track, arm Sample Pad Track (OVR): Transport reflects ARM -> REC without AudioTrackEngine rec
    engine.getAudioTrackEngine().setTrackArmed(resolvedAudioId, false);
    EXPECT(!engine.getAudioTrackEngine().hasAnyArmedTrack());

    viz.selectTrackForTest(1);
    viz.setMidiRecordOverdubState(false, true);
    pumpJuceMessageQueue(10);

    EXPECT(viz.isMidiRecordOrOverdubArmed());
    EXPECT(engine.isRecordingArmed());
    EXPECT(!engine.getAudioTrackEngine().isRecording());

    transport.refreshTransportButtonStates();
    EXPECT(transport.getRecordButtonTextForTest() == "ARM");

    // Starting playback while MIDI/Pad armed turns Transport Rec button to "REC"
    engine.play();
    pumpJuceMessageQueue(10);
    transport.refreshTransportButtonStates();
    EXPECT(engine.isPlaying());
    EXPECT(transport.getRecordButtonTextForTest() == "REC");
    EXPECT(!engine.getAudioTrackEngine().isRecording());

    // Disarming punches out cleanly back to "Rec"
    viz.setMidiRecordOverdubState(false, false);
    pumpJuceMessageQueue(10);
    transport.refreshTransportButtonStates();
    EXPECT(!engine.isRecordingArmed());
    EXPECT(transport.getRecordButtonTextForTest() == "Rec");

    engine.stop();
}

//==============================================================================
// G18B-06: Chop Preview Sampler Isolation Across Track Switches
//==============================================================================
void testG18B06ChopPreviewTrackSwitchIsolation(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18B-06 Chop Preview Sampler Track-Switch Isolation..." << std::endl;

    const double sr = 44100.0;
    const auto previewWav = tempRoot.getChildFile("g06_preview_523.wav");
    EXPECT(writeWavFile(previewWav, *makeSineBuffer(sr, 1.0, 523.25, 0.7f, 2), sr));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Pads 1", "mpc_pads", false);
    ps.addMidiTrack("Pads 2", "mpc_pads", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);

    auto decoded = mmg::MpcPadSampler::decodeSampleFile(previewWav, engine.getAudioFormatManager(), 10.0);
    EXPECT(decoded != nullptr);

    // Start preview on dedicated chopPreviewSampler, switch tracks, verify preview keeps playing!
    engine.getChopPreviewSampler().startChopPreview(decoded, 0, decoded->lengthInSamples, false, 0.9f);
    EXPECT(engine.getChopPreviewSampler().isChopPreviewPlaying());

    viz.selectTrackForTest(1);
    pumpJuceMessageQueue(8);
    EXPECT(engine.getChopPreviewSampler().isChopPreviewPlaying());

    juce::AudioBuffer<float> block(2, 512);
    block.clear();
    juce::AudioSourceChannelInfo info(&block, 0, 512);
    engine.getNextAudioBlock(info);
    EXPECT(block.getMagnitude(0, 512) > 0.05f);

    engine.getChopPreviewSampler().stopChopPreview();
    EXPECT(!engine.getChopPreviewSampler().isChopPreviewPlaying());
}

//==============================================================================
// G18.1-01: Arrange-Tab QWERTY & 10-Key Audition + Live Recording
//==============================================================================
void testG18101ArrangeTabKeyboardAuditionAndLiveRecord(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18.1-01 Arrange-Tab QWERTY & 10-Key Audition + Live Recording..." << std::endl;

    const double sr = 44100.0;
    const auto padWav = tempRoot.getChildFile("g181_01_pad_440.wav");
    EXPECT(writeWavFile(padWav, *makeSineBuffer(sr, 1.0, 440.0, 0.75f, 2), sr));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Synth Lead", "default_sine", false); // Track 0
    ps.addMidiTrack("Sample Pads", "mpc_pads", false);    // Track 1
    ps.addAudioTrack("Audio Stem", 0, false);             // Track 2

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    engine.getAudioTrackEngine().setClickEnabled(false);

    const int ch0 = getTrackAudioMidiChannel(ps, 0);
    const int ch1 = getTrackAudioMidiChannel(ps, 1);
    EXPECT(ch0 >= 0 && ch1 >= 0 && ch0 != ch1);

    while (engine.getNumTracks() <= juce::jmax(ch0, ch1))
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));
    engine.setTrackMpcSampleOnly(ch1, true);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    pumpJuceMessageQueue(12);

    // Load sample onto Track 1 Pad 0 after VisualizationPanel/MpcPadDeck initialization
    EXPECT(engine.getMpcPadSamplerForTrack(ch1).loadSampleForPad(0, padWav, engine.getAudioFormatManager()));

    auto* arr = viz.getArrangementView();
    auto* padDeck = viz.getMpcPadDeck();
    EXPECT(arr != nullptr && padDeck != nullptr);
    EXPECT(viz.getCurrentTab() == 0);
    EXPECT(!padDeck->isShowing());
    EXPECT(!padDeck->isVisible());

    const int pad0Key = engine.getMpcPadSamplerForTrack(ch1).getPadConfig(0).keyCode;
    EXPECT(pad0Key > 0);

    // Track 0 (unarmed default_sine) on Tab 0: keyboard pad input is NOT active
    viz.selectTrackForTest(0);
    pumpJuceMessageQueue(8);
    EXPECT(!padDeck->isArrangeSampleTrackActive());
    EXPECT(!padDeck->canAcceptKeyboardPadInputForTest());
    EXPECT(!viz.handlePadKeyPressed(juce::KeyPress(pad0Key)));
    EXPECT(!padDeck->triggerTenKeyPadForTest(0, true));

    auto renderPeak = [&](int numBlocks) -> float
    {
        float peak = 0.0f;
        juce::AudioBuffer<float> block(2, 512);
        for (int b = 0; b < numBlocks; ++b)
        {
            block.clear();
            juce::AudioSourceChannelInfo info(&block, 0, 512);
            engine.getNextAudioBlock(info);
            peak = juce::jmax(peak, block.getMagnitude(0, 512), block.getMagnitude(1, 512));
        }
        return peak;
    };

    // (a) Select mpc_pads Track 1 on Tab 0 -> enables keyboard pad input & triggers pads via QWERTY + 10-Key
    viz.selectTrackForTest(1);
    pumpJuceMessageQueue(8);
    EXPECT(!padDeck->isShowing());
    EXPECT(padDeck->isArrangeSampleTrackActive());
    EXPECT(padDeck->canAcceptKeyboardPadInputForTest());

    engine.stopAllLiveNotes();
    EXPECT(viz.handlePadKeyPressed(juce::KeyPress(pad0Key)));
    EXPECT(renderPeak(3) > 0.02f);
    viz.handlePadKeyStateChanged();

    engine.stopAllLiveNotes();
    EXPECT(padDeck->triggerTenKeyPadForTest(0, true));
    EXPECT(renderPeak(3) > 0.02f);
    EXPECT(padDeck->triggerTenKeyPadForTest(0, false));

    // Tab switch away from Arrange clears arrangeSampleTrackActive; returning restores it
    viz.showTab(2);
    EXPECT(!padDeck->isArrangeSampleTrackActive());
    viz.showTab(0);
    EXPECT(padDeck->isArrangeSampleTrackActive());

    // Selecting Audio Track 2 clears arrangeSampleTrackActive
    viz.selectTrackForTest(2);
    pumpJuceMessageQueue(8);
    EXPECT(!padDeck->isArrangeSampleTrackActive());
    EXPECT(!padDeck->canAcceptKeyboardPadInputForTest());

    // (b) Arm MIDI synth Track 0 (R / OVR) on Tab 0 -> QWERTY & 10-Key commit recorded notes to ProjectState
    viz.selectTrackForTest(0);
    pumpJuceMessageQueue(8);
    EXPECT(!padDeck->isArrangeSampleTrackActive());
    EXPECT(!padDeck->canAcceptKeyboardPadInputForTest());

    auto* hdr0 = arr->getTrackList().getTrackHeader(0);
    EXPECT(hdr0 != nullptr);

    int disarmCallbackCount = 0;
    viz.onMidiRecordDisarmed = [&disarmCallbackCount]() { ++disarmCallbackCount; };

    hdr0->triggerArmButtonClickForTest();
    pumpJuceMessageQueue(10);
    EXPECT(engine.isRecordingArmed());
    EXPECT(!padDeck->isShowing());
    EXPECT(padDeck->canAcceptKeyboardPadInputForTest());

    const int notesBeforeQwerty = ps.copyNotesForTrack(0).getNumChildren();
    const int synthPad0Key = engine.getMpcPadSamplerForTrack(ch0).getPadConfig(0).keyCode;
    EXPECT(synthPad0Key > 0);
    EXPECT(viz.handlePadKeyPressed(juce::KeyPress(synthPad0Key)));
    viz.handlePadKeyStateChanged();
    pumpJuceMessageQueue(12);
    EXPECT(ps.copyNotesForTrack(0).getNumChildren() > notesBeforeQwerty);

    // Switch to OVR on Tab 0 and record via 10-Key trigger + release
    hdr0->triggerOverdubButtonClickForTest();
    pumpJuceMessageQueue(10);
    EXPECT(engine.isRecordingArmed());
    EXPECT(padDeck->canAcceptKeyboardPadInputForTest());

    const int notesBeforeTenKey = ps.copyNotesForTrack(0).getNumChildren();
    EXPECT(padDeck->triggerTenKeyPadForTest(1, true));
    EXPECT(padDeck->triggerTenKeyPadForTest(1, false));
    pumpJuceMessageQueue(12);
    EXPECT(ps.copyNotesForTrack(0).getNumChildren() > notesBeforeTenKey);

    // Disarming OVR fires onMidiRecordDisarmed & disables Tab 0 keyboard pad capture on synth track
    hdr0->triggerOverdubButtonClickForTest();
    pumpJuceMessageQueue(10);
    EXPECT(!engine.isRecordingArmed());
    EXPECT(!padDeck->canAcceptKeyboardPadInputForTest());
    EXPECT(disarmCallbackCount >= 1);
}

//==============================================================================
// G18.1-02: Clean Non-Error Transport ARM/REC Status Banner
//==============================================================================
void testG18102TransportNonErrorArmRecStatusBanner()
{
    std::cout << "[TEST] G18.1-02 Clean Non-Error Transport ARM/REC Status Banner..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Keys", "default_sine", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);

    juce::MidiFile midiFile;
    midiFile.setTicksPerQuarterNote(480);
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)96), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(1, 60), 1920.0);
    seq.updateMatchedPairs();
    midiFile.addTrack(seq);
    engine.loadMidiData(midiFile);

    TransportComponent transport(appState, engine);
    transport.setBounds(0, 0, 1000, 48);

    // Armed + Stopped -> "ARMED (MIDI / Pads)" in mpcAmber (NEVER error)
    engine.setRecordingArmed(true);
    transport.refreshTransportButtonStates();
    EXPECT(transport.getStatusTextForTest().contains("ARMED (MIDI / Pads)"));
    EXPECT(transport.getStatusColourForTest() == AppColours::mpcAmber);
    EXPECT(transport.getStatusColourForTest() != AppColours::error);

    // Armed + Playing -> "REC MIDI / Pads" in mpcAmber (NEVER error)
    engine.play();
    pumpJuceMessageQueue(10);
    transport.refreshTransportButtonStates();
    EXPECT(engine.isPlaying());
    EXPECT(transport.getStatusTextForTest().contains("REC MIDI / Pads"));
    EXPECT(transport.getStatusColourForTest() == AppColours::mpcAmber);
    EXPECT(transport.getStatusColourForTest() != AppColours::error);

    // Disarmed + Stopped -> resets cleanly to "Ready"
    engine.stop();
    engine.setRecordingArmed(false);
    pumpJuceMessageQueue(10);
    transport.refreshTransportButtonStates();
    EXPECT(!engine.isPlaying());
    EXPECT(!engine.isRecordingArmed());
    EXPECT(transport.getStatusTextForTest() == "Ready");
    EXPECT(transport.getStatusColourForTest() == AppColours::textSecondary);
}

//==============================================================================
// G18.1-03: Zero-Drift Lock-Safe MidiPlayer Swap & Zero Double-Trigger
//==============================================================================
void testG18103ZeroDriftMidiSwapAndZeroDoubleTrigger()
{
    std::cout << "[TEST] G18.1-03 Zero-Drift Lock-Safe MidiPlayer Swap & Zero Double-Trigger..." << std::endl;

    const double sr = 44100.0;
    const int blockSize = 512;

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.getAudioTrackEngine().setClickEnabled(false);

    auto buildMidi = [](int extraFutureNotes)
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(480); // 120 BPM => 960 ticks/sec
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        // Past events strictly before t = 1.5s (at 0.0s, 0.5s, 1.0s)
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)120), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 96.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 64, (juce::uint8)120), 480.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 64), 576.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 67, (juce::uint8)120), 960.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 67), 1056.0);
        // Future events strictly after our swap test window (1.5s .. 1.75s)
        for (int k = 0; k < extraFutureNotes; ++k)
        {
            const double startTick = 2688.0 + static_cast<double>(k) * 24.0; // >= 2.8s
            seq.addEvent(juce::MidiMessage::noteOn(1, 72, (juce::uint8)100), startTick);
            seq.addEvent(juce::MidiMessage::noteOff(1, 72), startTick + 48.0);
        }
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)96), 3648.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 3840.0); // 4.0s total
        seq.updateMatchedPairs();
        mf.addTrack(seq);
        return mf;
    };

    engine.loadMidiData(buildMidi(0));
    engine.setNativeBpm(120.0);
    engine.setPlaybackPosition(1.5, true);
    engine.play();

    EXPECT(engine.isPlaying());
    EXPECT(engine.getMidiPlayer().isPlaying());
    const double initialPos = engine.getPlaybackPosition();
    EXPECT(std::abs(initialPos - 1.5) < 0.01);

    juce::AudioBuffer<float> block(2, blockSize);
    constexpr int numSwaps = 20;
    double prevPos = initialPos;

    for (int i = 0; i < numSwaps; ++i)
    {
        engine.updateMidiDataPreservingTransport(buildMidi(i + 1));

        EXPECT(engine.getMidiPlayer().isPlaying());
        const double posAfterSwap = engine.getPlaybackPosition();
        EXPECT(posAfterSwap >= prevPos - 1.0e-6);
        EXPECT(std::abs(posAfterSwap - prevPos) < 0.002);

        block.clear();
        juce::AudioSourceChannelInfo info(&block, 0, blockSize);
        engine.getNextAudioBlock(info);

        const double posAfterBlock = engine.getPlaybackPosition();
        EXPECT(posAfterBlock > posAfterSwap);
        const float peak = juce::jmax(block.getMagnitude(0, blockSize), block.getMagnitude(1, blockSize));
        EXPECT(peak < 1.0e-4f);

        prevPos = posAfterBlock;
    }

    const double expectedEnd = initialPos + (static_cast<double>(numSwaps * blockSize) / sr);
    EXPECT(std::abs(prevPos - expectedEnd) < 0.005);

    engine.stop();
}

//==============================================================================
// G18.1-04: Output Latency Compensation & Loop-Wrap Notification
//==============================================================================
void testG18104OutputLatencyCompensationAndLoopWrap()
{
    std::cout << "[TEST] G18.1-04 Output Latency Compensation & Loop-Wrap Notification..." << std::endl;

    const double sr = 44100.0;
    const int blockSize = 512;

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.getAudioTrackEngine().setClickEnabled(false);

    juce::MidiFile mf;
    mf.setTicksPerQuarterNote(480); // 120 BPM => 960 ticks/sec
    juce::MidiMessageSequence seq;
    seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
    seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)90), 0.0);
    seq.addEvent(juce::MidiMessage::noteOff(1, 60), 1920.0); // 2.0s total
    seq.updateMatchedPairs();
    mf.addTrack(seq);
    engine.loadMidiData(mf);
    engine.setNativeBpm(120.0);

    // (a) Output latency compensation override: 0.0 when stopped, 0.030 * (bpm/60) beats earlier when playing
    engine.setLiveRecordLatencyOverrideForTest(0.030);
    engine.setPlaybackPosition(1.0, true);
    EXPECT(!engine.isPlaying());

    const double bpm = engine.getNativeBpm();
    EXPECT(std::abs(bpm - 120.0) < 0.01);
    const double expectedUncompensatedBeat = 1.0 * (bpm / 60.0);
    const double stoppedBeat = engine.getLiveRecordBeatPosition();
    EXPECT(std::abs(stoppedBeat - expectedUncompensatedBeat) < 1.0e-5);

    engine.play();
    EXPECT(engine.isPlaying());
    const double playingPosSec = engine.getPlaybackPosition();
    const double playingRawBeat = playingPosSec * (bpm / 60.0);
    const double expectedShiftBeats = 0.030 * (bpm / 60.0);
    const double playingCompensatedBeat = engine.getLiveRecordBeatPosition();
    EXPECT(std::abs((playingRawBeat - playingCompensatedBeat) - expectedShiftBeats) < 1.0e-5);

    engine.setLiveRecordLatencyOverrideForTest(-1.0);
    engine.stop();

    // (b) AudioEngine::Listener::transportLoopWrapped() fires cleanly when playback wraps a loop
    struct LoopWrapCounter : public mmg::AudioEngine::Listener
    {
        int wraps = 0;
        void transportLoopWrapped() override { ++wraps; }
    };
    LoopWrapCounter wrapListener;
    engine.addListener(&wrapListener);

    engine.setLoopRegion(0.0, 0.25);
    engine.setLooping(true);
    engine.setPlaybackPosition(0.20, true);
    engine.play();

    juce::AudioBuffer<float> block(2, blockSize);
    for (int b = 0; b < 10; ++b)
    {
        block.clear();
        juce::AudioSourceChannelInfo info(&block, 0, blockSize);
        engine.getNextAudioBlock(info);
    }

    pumpJuceMessageQueue(45);
    EXPECT(wrapListener.wraps >= 1);
    EXPECT(engine.getPlaybackPosition() < 0.20);

    engine.removeListener(&wrapListener);
    engine.stop();
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    const auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("apollo_s18b_tests_" + juce::String::toHexString(juce::Random::getSystemRandom().nextInt64()));
    tempRoot.createDirectory();

    testG18B01PerTrackIsolationRoutingAndBounce(tempRoot);
    testG18B02PersistenceCollectUndoAndLegacy(tempRoot);
    testG18B03SavedSampleKitsDropdownAndLabel(tempRoot);
    testG18B04ArrangerPadDeckRecordSync();
    testG18B05TransportRecAndZeroMasterWavHijack(tempRoot);
    testG18B06ChopPreviewTrackSwitchIsolation(tempRoot);
    testG18101ArrangeTabKeyboardAuditionAndLiveRecord(tempRoot);
    testG18102TransportNonErrorArmRecStatusBanner();
    testG18103ZeroDriftMidiSwapAndZeroDoubleTrigger();
    testG18104OutputLatencyCompensationAndLoopWrap();

    tempRoot.deleteRecursively();

    std::cout << "============================================================" << std::endl;
    std::cout << "ApolloPerTrackKitsRecTests: " << gChecksPassed << " passed, "
              << gChecksFailed << " failed." << std::endl;
    std::cout << "============================================================" << std::endl;

    if (gChecksFailed == 0)
        std::cout << "[PASS] All ApolloPerTrackKitsRecTests (G18B-01..06, G18.1-01..04) passed!" << std::endl;

    return gChecksFailed == 0 ? 0 : 1;
}
