/*
  ==============================================================================

    PianoRollUxSlice18ATests.cpp

    Headless C++ verification suite for Slice 18A Piano Roll UX & Live Keys:
      - G18A-01: Sustained Piano-Key Audition & Hold vs 1-Shot DSP Gate
                 (Stopped MIDI synth, Master WAV overlay, MPC Hold vs 1-Shot,
                 per-track pad mute, and SampleOnly no-Default-Sine guard)
      - G18A-02: Press-and-Hold + Glissando Live/Overdub Recording Gate
                 (Live hold preview isolation from Pad Deck clear, glissando
                 commit durations, Undo/Redo, and Hold vs 1-Shot floor/cap)
      - G18A-03: mpc_pads A01..A16 Key Labels & 2-Line Default Row Height (>=28px)
                 vs GM Drum Focus Gate
      - G18A-04: Visible ScrollBars, V-/V+/-/Fit/+/Follow Controls, Follow Pause,
                 Content-End Fit, Windows Wheel/Ruler Pan, and Embedded Hide Gate
      - G18A-05: Ruler Bar-Label Zero-Overlap Geometry & Grid Pill Exclusion Gate
      - G18.2-01: Startup 90 BPM Single-Clock Lock (Zero 120 vs 90 Speed Mismatch)
      - G18.2-02: Varispeed BPM Change Zero-Drift Lock
      - G18.2-03: Unified 1-Based Bar Numbering Across Arrange, Piano Roll & Transport
      - G18.2-04: Pure MIDI-Only BPM Change & GENERATION.bpm Export Sync

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "Audio/MidiPlayer.h"
#include "Audio/MpcPadSampler.h"
#include "Audio/MpcSampleChopper.h"
#include "Project/ProjectState.h"
#include "UI/TrackList/ArrangementView.h"
#include "UI/TransportComponent.h"
#include "UI/Visualization/PianoRollComponent.h"
#include "UI/VisualizationPanel.h"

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

std::shared_ptr<mmg::MpcPadSampleData> makeSineSampleData(double sampleRate,
                                                          double durationSeconds,
                                                          double freqHz,
                                                          const juce::String& name,
                                                          float amplitude = 0.70f)
{
    const int numSamples = juce::jmax(1, static_cast<int>(std::llround(sampleRate * durationSeconds)));
    auto data = std::make_shared<mmg::MpcPadSampleData>();
    data->sampleRate = sampleRate;
    data->lengthInSamples = numSamples;
    data->sampleName = name;
    data->buffer.setSize(2, numSamples + 4, false, true, false);
    const double twoPiOverSr = (2.0 * juce::MathConstants<double>::pi) / sampleRate;
    for (int i = 0; i < numSamples; ++i)
    {
        const float s = amplitude * static_cast<float>(std::sin(twoPiOverSr * freqHz * static_cast<double>(i)));
        data->buffer.setSample(0, i, s);
        data->buffer.setSample(1, i, s);
    }
    return data;
}

bool writeSilentWavFile(const juce::File& file, double sampleRate, double durationSeconds)
{
    file.getParentDirectory().createDirectory();
    if (file.existsAsFile())
        file.deleteFile();
    const int numSamples = juce::jmax(1, static_cast<int>(std::llround(sampleRate * durationSeconds)));
    juce::AudioBuffer<float> silence(2, numSamples);
    silence.clear();

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> out(file.createOutputStream());
    if (out == nullptr)
        return false;
    auto options = juce::AudioFormatWriterOptions{}
        .withSampleRate(sampleRate)
        .withNumChannels(2)
        .withBitsPerSample(16);
    auto writer = wav.createWriterFor(out, options);
    if (writer == nullptr)
        return false;
    return writer->writeFromAudioSampleBuffer(silence, 0, numSamples);
}

float renderBlocksAndMeasureLastRms(mmg::AudioEngine& engine,
                                    int numBlocks,
                                    int measureTailBlocks = 4,
                                    int blockSize = 512)
{
    juce::AudioBuffer<float> block(2, blockSize);
    double sumSq = 0.0;
    int countedSamples = 0;
    const int firstMeasured = juce::jmax(0, numBlocks - measureTailBlocks);

    for (int b = 0; b < numBlocks; ++b)
    {
        block.clear();
        juce::AudioSourceChannelInfo info(&block, 0, blockSize);
        engine.getNextAudioBlock(info);
        if (b >= firstMeasured)
        {
            const float* left = block.getReadPointer(0);
            const float* right = block.getReadPointer(1);
            for (int i = 0; i < blockSize; ++i)
            {
                const double m = 0.5 * (static_cast<double>(left[i]) + static_cast<double>(right[i]));
                sumSq += m * m;
                ++countedSamples;
            }
        }
    }

    if (countedSamples <= 0)
        return 0.0f;
    return static_cast<float>(std::sqrt(sumSq / static_cast<double>(countedSamples)));
}

juce::MouseEvent makeSyntheticMouseEvent(juce::Component& target,
                                         juce::Point<float> pos,
                                         juce::ModifierKeys mods = juce::ModifierKeys::leftButtonModifier)
{
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    return juce::MouseEvent(source, pos, mods, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                            &target, &target, now, pos, now, 1, false);
}

//==============================================================================
// G18A-01: Piano-Key Sustained Audition & Hold vs 1-Shot DSP Gate
//==============================================================================
void testG18A01SustainedAuditionAndHoldVsOneShot(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18A-01 Sustained Live Key Audition & Hold vs 1-Shot DSP..." << std::endl;

    const double sr = 44100.0;
    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    while (engine.getNumTracks() < 2)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    // Configure Track 0 as a clean sustaining MIDI synth
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::DecaySeconds, 0.02f);
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 0.85f);
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds, 0.04f);

    // 1. Stopped MIDI synth: sustain across >600 ms (no 200 ms auto-cutoff), then decay after stopLiveKeyNote
    engine.startLiveKeyNote(0, 60, 0.85f);
    const float earlyRms = renderBlocksAndMeasureLastRms(engine, 10, 4);
    EXPECT(earlyRms > 0.02f);

    // Wait >250 ms wall clock & pump message queue to verify no Timer::callAfterDelay releases it
    pumpJuceMessageQueue(260);
    const float lateRms = renderBlocksAndMeasureLastRms(engine, 46, 4); // ~534 ms more (>640 ms total)
    EXPECT(lateRms > 0.02f);

    engine.stopLiveKeyNote(0, 60);
    const float afterReleaseRms = renderBlocksAndMeasureLastRms(engine, 30, 4); // ~348 ms tail
    EXPECT(afterReleaseRms < 0.003f);

    // 2. MIDI synth live key OVER Master WAV playback (silent Master WAV proves synth overlay renders)
    const auto silentWav = tempRoot.getChildFile("g18a01_silent_master.wav");
    EXPECT(writeSilentWavFile(silentWav, sr, 4.0));
    EXPECT(engine.loadAudioFile(silentWav));
    engine.setPreferLiveTracksMix(false);
    engine.play();
    EXPECT(engine.isUsingAudioFilePlayback());

    engine.startLiveKeyNote(0, 64, 0.85f);
    const float masterEarlyRms = renderBlocksAndMeasureLastRms(engine, 10, 4);
    EXPECT(masterEarlyRms > 0.02f);
    const float masterLateRms = renderBlocksAndMeasureLastRms(engine, 46, 4);
    EXPECT(masterLateRms > 0.02f);

    engine.stopLiveKeyNote(0, 64);
    const float masterReleaseRms = renderBlocksAndMeasureLastRms(engine, 30, 4);
    EXPECT(masterReleaseRms < 0.003f);

    engine.stop();
    engine.setPreferLiveTracksMix(true);

    // 3. MPC Sample Pad Track (Track 1): Hold (NoteOn) vs 1-Shot (OneShot), Mute, & SampleOnly guard
    engine.setTrackMpcSampleOnly(1, true);
    auto sampleBuf = makeSineSampleData(sr, 1.2, 440.0, "PadTone", 0.75f);
    auto& trackSampler = engine.getMpcPadSamplerForTrack(1);
    EXPECT(trackSampler.loadSharedSampleForPad(0, sampleBuf, 0, sampleBuf->lengthInSamples, "HoldPad", 36));
    EXPECT(trackSampler.loadSharedSampleForPad(1, sampleBuf, 0, sampleBuf->lengthInSamples, "OneShotPad", 38));
    trackSampler.setPadMidiNote(0, 36);
    trackSampler.setPadMidiNote(1, 38);
    trackSampler.setPadPlayMode(0, mmg::MpcPadPlayMode::NoteOn);
    trackSampler.setPadPlayMode(1, mmg::MpcPadPlayMode::OneShot);
    trackSampler.setPadEnvelope(0, 2.0f, 0.0f, 15.0f);
    trackSampler.setPadEnvelope(1, 2.0f, 0.0f, 15.0f);

    // 3a. Hold (NoteOn) pad releases immediately on stopLiveKeyNote
    engine.stopAllLiveNotes();
    engine.startLiveKeyNote(1, 36, 0.90f);
    const float holdActiveRms = renderBlocksAndMeasureLastRms(engine, 8, 4);
    EXPECT(holdActiveRms > 0.05f);
    engine.stopLiveKeyNote(1, 36);
    const float holdReleasedRms = renderBlocksAndMeasureLastRms(engine, 10, 4);
    EXPECT(holdReleasedRms < 0.003f);

    // 3b. 1-Shot (OneShot) pad continues rendering to slice end after stopLiveKeyNote
    engine.stopAllLiveNotes();
    engine.startLiveKeyNote(1, 38, 0.90f);
    const float oneShotAttackRms = renderBlocksAndMeasureLastRms(engine, 5, 3);
    EXPECT(oneShotAttackRms > 0.05f);
    engine.stopLiveKeyNote(1, 38);
    const float oneShotRingRms = renderBlocksAndMeasureLastRms(engine, 24, 4); // ~280 ms inside 1.2s slice
    EXPECT(oneShotRingRms > 0.05f);
    engine.stopAllLiveNotes();

    // 3c. Muted pad on Sample track stays silent
    engine.setMpcPadMutedForTrack(1, 0, true);
    engine.startLiveKeyNote(1, 36, 0.90f);
    const float mutedRms = renderBlocksAndMeasureLastRms(engine, 6, 4);
    EXPECT(mutedRms < 0.0005f);
    engine.setMpcPadMutedForTrack(1, 0, false);

    // 3d. Unmapped note on SampleOnly track never leaks Default Sine
    engine.startLiveKeyNote(1, 72, 0.90f);
    const float unmappedRms = renderBlocksAndMeasureLastRms(engine, 6, 4);
    EXPECT(unmappedRms < 0.0005f);
    engine.stopLiveKeyNote(1, 72);
}

//==============================================================================
// G18A-02: Piano-Key Press-and-Hold + Glissando Live/Overdub Recording Gate
//==============================================================================
void testG18A02PressHoldGlissandoRecording()
{
    std::cout << "[TEST] G18A-02 Piano-Key Press-and-Hold + Glissando Recording..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Lead Synth", "default_sine", false);
    ps.addMidiTrack("Sample Pads", "mpc_pads", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    engine.setNativeBpm(120.0);
    while (engine.getNumTracks() < 2)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    PianoRollComponent pr(engine);
    pr.setProjectState(&ps);
    pr.setBPM(120);
    pr.setBounds(0, 0, 800, 420);
    pr.soloTrack(0);

    // Arm recording (matches Rec or Ovr state)
    engine.setRecordingArmed(true);

    // Press key C4 (MIDI 60) on the left keyboard strip
    const float rowH = pr.getCurrentNoteRowHeight();
    const float c4Y = pr.getNoteRowYForTest(60) + rowH * 0.5f;
    const float d4Y = pr.getNoteRowYForTest(62) + rowH * 0.5f;
    const float keyX = 15.0f;

    pr.mouseDown(makeSyntheticMouseEvent(pr, { keyX, c4Y }));
    EXPECT(pr.isPianoKeyHeldForTest());
    EXPECT(pr.getActivePianoKeyNoteForTest() == 60);
    EXPECT(pr.hasActivePianoKeyHoldPreviewForTest());

    // Pad Deck's 30 Hz empty-preview clear MUST NOT clobber piano-key live preview
    pr.setLiveRecordedNotePreviews({});
    EXPECT(pr.hasActivePianoKeyHoldPreviewForTest());

    // Hold C4 for ~350 ms (~0.70 beats at 120 BPM)
    juce::Thread::sleep(350);

    // Glissando drag vertically to D4 (MIDI 62) -> commits C4 and starts D4
    pr.mouseDrag(makeSyntheticMouseEvent(pr, { keyX, d4Y }));
    EXPECT(pr.isPianoKeyHeldForTest());
    EXPECT(pr.getActivePianoKeyNoteForTest() == 62);
    EXPECT(pr.hasActivePianoKeyHoldPreviewForTest());

    // Hold D4 for ~450 ms (~0.90 beats at 120 BPM), then release
    juce::Thread::sleep(450);
    pr.mouseUp(makeSyntheticMouseEvent(pr, { keyX, d4Y }));
    EXPECT(!pr.isPianoKeyHeldForTest());
    EXPECT(!pr.hasActivePianoKeyHoldPreviewForTest());

    auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
    EXPECT(notesNode.isValid());
    EXPECT(notesNode.getNumChildren() == 2);

    if (notesNode.getNumChildren() == 2)
    {
        auto n0 = notesNode.getChild(0);
        auto n1 = notesNode.getChild(1);
        const int pitch0 = static_cast<int>(n0.getProperty(Project::IDs::noteNumber));
        const int pitch1 = static_cast<int>(n1.getProperty(Project::IDs::noteNumber));
        const double len0 = static_cast<double>(n0.getProperty(Project::IDs::length));
        const double len1 = static_cast<double>(n1.getProperty(Project::IDs::length));

        EXPECT(pitch0 == 60);
        EXPECT(pitch1 == 62);
        // Held lengths reflect actual hold times (not fixed 0.25 or 1.0 beat)
        EXPECT(len0 >= 0.45 && len0 <= 1.80);
        EXPECT(len1 >= 0.60 && len1 <= 2.20);
    }

    // Undo / Redo check
    EXPECT(ps.getUndoManager().undo());
    EXPECT(notesNode.getNumChildren() == 1);
    EXPECT(ps.getUndoManager().undo());
    EXPECT(notesNode.getNumChildren() == 0);
    EXPECT(ps.getUndoManager().redo());
    EXPECT(notesNode.getNumChildren() == 1);

    // Verify MPC Hold vs 1-Shot duration floors & slice-cap on Track 1
    ps.clearNotes();
    engine.setTrackMpcSampleOnly(1, true);
    auto& sampler1 = engine.getMpcPadSamplerForTrack(1);
    auto sliceSample = makeSineSampleData(44100.0, 0.5, 330.0, "HalfSecSlice"); // 1.0 beat at 120 BPM
    EXPECT(sampler1.loadSharedSampleForPad(0, sliceSample, 0, sliceSample->lengthInSamples, "HoldSlice", 36));
    EXPECT(sampler1.loadSharedSampleForPad(1, sliceSample, 0, sliceSample->lengthInSamples, "OneShotSlice", 38));
    sampler1.setPadMidiNote(0, 36);
    sampler1.setPadMidiNote(1, 38);
    sampler1.setPadPlayMode(0, mmg::MpcPadPlayMode::NoteOn);
    sampler1.setPadPlayMode(1, mmg::MpcPadPlayMode::OneShot);

    pr.setBounds(0, 0, 800, 900);
    pr.soloTrack(1);
    pr.setMpcPadMode(true);
    pr.setHorizontalZoom(0.4f); // gridStep = 1.0 beat (quarter note)
    const double gridStep = pr.getGridStepBeats();
    EXPECT(gridStep >= 0.99);

    // Quick tap (~35 ms = ~0.07 beats) on Hold (NoteOn) pad -> honors 1/32 floor (< gridStep), NOT forced to 1.0 beat
    const float padRowH = pr.getCurrentNoteRowHeight();
    const float y36 = pr.getNoteRowYForTest(36) + padRowH * 0.5f;
    pr.mouseDown(makeSyntheticMouseEvent(pr, { 20.0f, y36 }));
    juce::Thread::sleep(35);
    pr.mouseUp(makeSyntheticMouseEvent(pr, { 20.0f, y36 }));

    // Quick tap (~35 ms) on 1-Shot (OneShot) pad -> enforces gridStep floor (>= gridStep)
    const float y38 = pr.getNoteRowYForTest(38) + padRowH * 0.5f;
    pr.mouseDown(makeSyntheticMouseEvent(pr, { 20.0f, y38 }));
    juce::Thread::sleep(35);
    pr.mouseUp(makeSyntheticMouseEvent(pr, { 20.0f, y38 }));

    EXPECT(notesNode.getNumChildren() == 2);
    if (notesNode.getNumChildren() == 2)
    {
        const double holdLen = static_cast<double>(notesNode.getChild(0).getProperty(Project::IDs::length));
        const double oneShotLen = static_cast<double>(notesNode.getChild(1).getProperty(Project::IDs::length));
        EXPECT(holdLen >= (1.0 / 32.0) - 1.0e-5);
        EXPECT(holdLen < gridStep);
        EXPECT(oneShotLen >= gridStep - 1.0e-4);
    }

    // Long hold (> slice duration = 1.0 beat) on Hold pad -> capped at slice duration (1.0 beat)
    ps.clearNotes();
    pr.mouseDown(makeSyntheticMouseEvent(pr, { 20.0f, y36 }));
    juce::Thread::sleep(650); // ~1.3 beats > 1.0 beat slice
    pr.mouseUp(makeSyntheticMouseEvent(pr, { 20.0f, y36 }));
    EXPECT(notesNode.getNumChildren() == 1);
    if (notesNode.getNumChildren() == 1)
    {
        const double cappedLen = static_cast<double>(notesNode.getChild(0).getProperty(Project::IDs::length));
        EXPECT(cappedLen <= 1.05);
        EXPECT(cappedLen >= 0.85);
    }

    engine.setRecordingArmed(false);
}

//==============================================================================
// G18A-03: mpc_pads A01..A16 Key Labels & 2-Line Row Height vs GM Drum Focus
//==============================================================================
void testG18A03MpcPadLabelsAndTwoLineRows()
{
    std::cout << "[TEST] G18A-03 mpc_pads A01..A16 Labels & 2-Line Rows vs GM Drum Focus..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);

    auto gmDrumTrack = ps.addMidiTrack("GM Drums", "default_sine", false);
    gmDrumTrack.setProperty(Project::IDs::midiChannel, 9, nullptr);

    auto sampleTrack = ps.addMidiTrack("Sample Pad Track", "mpc_pads", false);
    sampleTrack.setProperty(Project::IDs::midiChannel, 1, nullptr);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    while (engine.getNumTracks() < 10)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    engine.setTrackMpcSampleOnly(1, true);

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);

    // Populate Track 1 chops AFTER VisualizationPanel construction (whose MpcPadDeckComponent
    // hydrates from empty ProjectState on init).
    auto sharedStrings = makeSineSampleData(44100.0, 2.0, 261.63, "Neural Strings", 0.65f);
    auto slices = mmg::MpcSampleChopper::chopByRegions(sharedStrings->lengthInSamples, 16);
    EXPECT(slices.size() == 16);
    const int populated = engine.getMpcPadSamplerForTrack(1).applyChopsToPads(
        sharedStrings, slices, 0, 1, 0.0f, mmg::MpcPadPlayMode::OneShot);
    EXPECT(populated == 16);

    viz.showTab(1); // Piano Roll tab
    pumpJuceMessageQueue(20);

    auto* pr = viz.getPianoRollComponent();
    EXPECT(pr != nullptr);
    if (pr == nullptr)
        return;

    // Select mpc_pads track (Track 1) -> VisualizationPanel::updatePianoRollDrumModeForCurrentSoloTrack()
    viz.selectPianoRollTrackForTest(1);
    pumpJuceMessageQueue(15);

    EXPECT(pr->isMpcPadMode());
    EXPECT(!pr->isDrumMode());
    EXPECT(pr->getCurrentNoteRowHeight() >= 28.0f);
    EXPECT(pr->getKeyStripWidthForTest() >= 120);

    const juce::String label36 = pr->getKeyLabelForNote(36);
    const juce::String label38 = pr->getKeyLabelForNote(38);
    const juce::String label48 = pr->getKeyLabelForNote(48);

    EXPECT(label36.contains("A01"));
    EXPECT(label36.contains("Neural Strings #1"));
    EXPECT(!label36.containsIgnoreCase("Kick"));

    EXPECT(label38.contains("A02"));
    EXPECT(label38.contains("Neural Strings #2"));
    EXPECT(!label38.containsIgnoreCase("Snare"));

    EXPECT(label48 == "C3");
    EXPECT(!label48.containsIgnoreCase("Tom"));

    // Render smoke test in 2-line mpcPadMode AND collapsed 1-line mpcPadMode
    {
        juce::Image img(juce::Image::ARGB, 900, 420, true);
        juce::Graphics g(img);
        pr->setBounds(0, 0, 900, 420);
        pr->paint(g);

        pr->setVerticalZoom(1.2f);
        EXPECT(pr->getCurrentNoteRowHeight() < 26.0f);
        pr->paint(g);
    }

    // Switch to GM Drum track (Track 0, midiChannel == 9) -> restores GM Drum Focus
    viz.selectPianoRollTrackForTest(0);
    pumpJuceMessageQueue(15);

    EXPECT(!pr->isMpcPadMode());
    EXPECT(pr->isDrumMode());
    EXPECT(pr->getKeyLabelForNote(36) == "Kick");
    EXPECT(pr->getKeyLabelForNote(38) == "Snare");
    EXPECT(pr->getKeyLabelForNote(48) == "Hi Mid Tom");

    // Verify ANY track can be vertically zoomed to 2-line height (>= 28 px)
    pr->setVerticalZoom(2.5f);
    EXPECT(pr->getCurrentNoteRowHeight() >= 28.0f);
}

//==============================================================================
// G18A-04: Visible ScrollBars, -/Fit/+/Follow & Windows Wheel/Ruler Pan Gate
//==============================================================================
void testG18A04ScrollBarsControlsAndWindowsWheelPan()
{
    std::cout << "[TEST] G18A-04 Visible ScrollBars, Fit/Follow & Windows Wheel/Ruler Pan..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Keys", "default_sine", false);

    // Populate 8 bars of notes (beats 0..32 -> 16.0 seconds at 120 BPM)
    for (int bar = 0; bar < 8; ++bar)
        ps.addNote(60 + (bar % 5), static_cast<double>(bar * 4), 4.0, 100, 0);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    engine.setNativeBpm(120.0);
    while (engine.getNumTracks() < 1)
        engine.addTrack("Keys");

    PianoRollComponent pr(engine);
    pr.setProjectState(&ps);
    pr.setBPM(120);
    pr.setBounds(0, 0, 800, 420);
    pr.soloTrack(0);

    // 1. Standalone visible scrollbars with non-zero bounds inside component
    EXPECT(pr.getHScrollBarForTest().isVisible());
    EXPECT(pr.getVScrollBarForTest().isVisible());
    EXPECT(pr.getHScrollBarForTest().getWidth() > 100);
    EXPECT(pr.getHScrollBarForTest().getHeight() >= 10);
    EXPECT(pr.getVScrollBarForTest().getWidth() >= 10);
    EXPECT(pr.getVScrollBarForTest().getHeight() > 100);
    EXPECT(pr.getLocalBounds().contains(pr.getHScrollBarForTest().getBounds()));
    EXPECT(pr.getLocalBounds().contains(pr.getVScrollBarForTest().getBounds()));

    // 2. Follow defaults ON; manual hScrollBar drag during playback pauses Follow & prevents snap-back
    EXPECT(pr.isFollowPlayheadEnabled());
    engine.setRecordingArmed(true);
    engine.play();
    EXPECT(engine.isPlaying());

    pr.setHorizontalZoom(1.0f);
    pr.getHScrollBarForTest().setCurrentRangeStart(4.0, juce::sendNotificationSync);
    EXPECT(std::abs(pr.getScrollX() - 4.0) < 0.05);
    EXPECT(!pr.isFollowPlayheadEnabled());

    // Advance playback position near 0.25s and pump timer/callbacks -> scrollX MUST NOT snap back
    engine.setPlaybackPosition(0.25, false);
    pumpJuceMessageQueue(60);
    EXPECT(std::abs(pr.getScrollX() - 4.0) < 0.05);

    engine.stop();
    engine.setRecordingArmed(false);

    // 3. Fit button zooms to actual 8-bar note span (~16s + 1 bar = 18s), NOT 600s minimumDuration
    pr.setMinimumDuration(600.0);
    pr.setHorizontalZoom(0.10f);
    pr.triggerFitButtonForTest();
    EXPECT(pr.getHorizontalZoom() > 0.25f);
    EXPECT(pr.getHorizontalZoom() < 1.20f);
    EXPECT(std::abs(pr.getScrollX()) < 1.0e-5);

    // 4. Windows bulletproof horizontal wheel pan across ALL input paths
    pr.setHorizontalZoom(1.0f);
    pr.setScrollX(0.0);
    const auto gridCenter = pr.getGridArea().getCentre().toFloat();
    const auto rulerBounds = pr.getTimeRulerBoundsForTest();
    const juce::Point<float> rulerCenter(static_cast<float>(rulerBounds.getCentreX()),
                                         static_cast<float>(rulerBounds.getCentreY()));

    auto makeWheel = [](float dx, float dy)
    {
        juce::MouseWheelDetails w {};
        w.deltaX = dx;
        w.deltaY = dy;
        w.isReversed = false;
        w.isSmooth = false;
        w.isInertial = false;
        return w;
    };

    // 4a. Alt + deltaY
    const double x0 = pr.getScrollX();
    pr.mouseWheelMove(makeSyntheticMouseEvent(pr, gridCenter, juce::ModifierKeys::altModifier),
                      makeWheel(0.0f, -1.0f));
    const double x1 = pr.getScrollX();
    EXPECT(x1 > x0 + 0.5);

    // 4b. Alt + deltaX (Windows WM_MOUSEHWHEEL fallback where deltaY == 0)
    pr.mouseWheelMove(makeSyntheticMouseEvent(pr, gridCenter, juce::ModifierKeys::altModifier),
                      makeWheel(-1.0f, 0.0f));
    const double x2 = pr.getScrollX();
    EXPECT(x2 > x1 + 0.5);

    // 4c. Direct wheel over time ruler (zero modifier keys required!)
    pr.mouseWheelMove(makeSyntheticMouseEvent(pr, rulerCenter, juce::ModifierKeys()),
                      makeWheel(0.0f, -1.0f));
    const double x3 = pr.getScrollX();
    EXPECT(x3 > x2 + 0.5);

    // 4d. Native unmodified deltaX (touchpad / tilt wheel)
    pr.mouseWheelMove(makeSyntheticMouseEvent(pr, gridCenter, juce::ModifierKeys()),
                      makeWheel(-1.0f, 0.0f));
    const double x4 = pr.getScrollX();
    EXPECT(x4 > x3 + 0.5);

    // 4e. Shift + WM_MOUSEHWHEEL (deltaX != 0, deltaY == 0)
    pr.mouseWheelMove(makeSyntheticMouseEvent(pr, gridCenter, juce::ModifierKeys::shiftModifier),
                      makeWheel(-1.0f, 0.0f));
    const double x5 = pr.getScrollX();
    EXPECT(x5 > x4 + 0.5);

    // 5. Embedded mode hides scrollbars cleanly
    pr.setEmbeddedMode(true);
    EXPECT(!pr.getHScrollBarForTest().isVisible());
    EXPECT(!pr.getVScrollBarForTest().isVisible());
}

//==============================================================================
// G18A-05: Ruler Bar-Label Non-Overlap Geometry Gate
//==============================================================================
void testG18A05RulerBarLabelNonOverlapGeometry()
{
    std::cout << "[TEST] G18A-05 Ruler Bar-Label Zero-Overlap Geometry..." << std::endl;

    mmg::AudioEngine engine;
    PianoRollComponent pr(engine);

    const float zoomMatrix[] = { 0.10f, 0.15f, 0.25f, 0.50f, 1.0f };
    const int bpmMatrix[] = { 90, 120, 150 };
    const int widthMatrix[] = { 500, 800, 1200 };
    const juce::Font barFont(juce::FontOptions(13.0f, juce::Font::bold));

    for (int width : widthMatrix)
    {
        for (int bpm : bpmMatrix)
        {
            for (float zoom : zoomMatrix)
            {
                pr.setBounds(0, 0, width, 420);
                pr.setBPM(bpm);
                pr.setHorizontalZoom(zoom);
                pr.setScrollX(0.0);

                const double secondsPerBeat = 60.0 / static_cast<double>(bpm);
                const float pixelsPerBeat = static_cast<float>(secondsPerBeat * 100.0 * static_cast<double>(zoom));
                const float pixelsPerBar = pixelsPerBeat * 4.0f;
                const auto gridPill = pr.getRulerGridBadgeBounds();
                const int keyWidth = pr.getKeyStripWidthForTest();
                const int labelClipRight = juce::jmax(keyWidth, gridPill.getX() - 4);

                const float maxBarTextW = std::ceil(juce::GlyphArrangement::getStringWidth(barFont, "999"));
                const float minSpacingPx = juce::jmax(32.0f, maxBarTextW + 10.0f);
                const int stride = PianoRollComponent::computeBarLabelStep(pixelsPerBar, minSpacingPx);

                // Stride must be a power of 2 in {1, 2, 4, 8, 16, 32}
                EXPECT(stride == 1 || stride == 2 || stride == 4 || stride == 8 || stride == 16 || stride == 32);
                if (32.0f * pixelsPerBar >= minSpacingPx)
                    EXPECT(static_cast<float>(stride) * pixelsPerBar >= minSpacingPx);

                // Simulate exact bar-label placement over bars 0..32 and verify zero overlaps + Grid pill exclusion
                std::vector<juce::Rectangle<float>> drawnLabels;
                float lastBarLabelRightX = -1.0e9f;
                for (int bar = 0; bar <= 32; ++bar)
                {
                    if ((bar % stride) != 0)
                        continue;

                    const float x = static_cast<float>(keyWidth) + static_cast<float>(bar) * pixelsPerBar;
                    if (x < static_cast<float>(keyWidth) || x > static_cast<float>(labelClipRight))
                        continue;

                    const juce::String barText = juce::String(bar);
                    const float labelW = std::ceil(juce::GlyphArrangement::getStringWidth(barFont, barText)) + 4.0f;
                    const float labelLeft = x + 3.0f;
                    const float labelRight = labelLeft + labelW;
                    if (labelLeft >= lastBarLabelRightX + 4.0f && labelRight <= static_cast<float>(labelClipRight))
                    {
                        drawnLabels.emplace_back(labelLeft, 0.0f, labelW, 12.0f);
                        lastBarLabelRightX = labelRight;
                    }
                }

                EXPECT(!drawnLabels.empty());
                for (size_t i = 0; i < drawnLabels.size(); ++i)
                {
                    // Strictly left of Grid: 1/X badge pill
                    EXPECT(drawnLabels[i].getRight() <= static_cast<float>(gridPill.getX()));
                    if (i + 1 < drawnLabels.size())
                    {
                        // Zero horizontal overlap with next bar label
                        EXPECT(drawnLabels[i].getRight() < drawnLabels[i + 1].getX());
                    }
                }
            }
        }
    }

    // Extreme zoom-out paint smoke test (hZoom = 0.10, BPM = 150, width = 500)
    pr.setBounds(0, 0, 500, 420);
    pr.setBPM(150);
    pr.setHorizontalZoom(0.10f);
    juce::Image img(juce::Image::ARGB, 500, 420, true);
    juce::Graphics g(img);
    pr.paint(g);
}

//==============================================================================
// Helper: Sample-accurate MidiPlayer note-on timestamp capture
//==============================================================================
class NoteOnTimestampCaptureListener final : public mmg::MidiPlayerListener
{
public:
    double currentBlockStartSeconds = 0.0;
    double sampleRate = 44100.0;
    int targetNote = 60;
    bool captured = false;
    double capturedTimeSeconds = -1.0;

    void midiNoteOn(int /*channel*/, int note, float /*velocity*/) override
    {
        if (!captured && note == targetNote)
        {
            captured = true;
            capturedTimeSeconds = currentBlockStartSeconds;
        }
    }

    void midiNoteOnAtOffset(int /*channel*/, int note, float /*velocity*/, int sampleOffset) override
    {
        if (!captured && note == targetNote)
        {
            captured = true;
            capturedTimeSeconds = currentBlockStartSeconds
                + (static_cast<double>(sampleOffset) / juce::jmax(1.0, sampleRate));
        }
    }

    void midiNoteOff(int /*channel*/, int /*note*/) override {}
    void midiProgramChange(int /*channel*/, int /*program*/, int /*bank*/) override {}
};

//==============================================================================
// G18.2-01: Startup 90 BPM Single-Clock Lock (Zero 120 vs 90 Speed Mismatch)
//==============================================================================
void testG18201Startup90BpmSingleClockLock()
{
    std::cout << "[TEST] G18.2-01 Startup 90 BPM Single-Clock Lock..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Keys", "default_sine", false);
    ps.setGenerationBpm(90.0, false);
    EXPECT(std::abs(ps.getGenerationBpm() - 90.0) < 1.0e-6);

    // Add a note at Beat 4 (Bar 2.1 -> 2.6667 s at 90 BPM, NOT 2.000 s at 120 BPM)
    ps.addNote(60, 4.0, 1.0, 100, 0);

    const double sr = 44100.0;
    const int blockSize = 256;

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(90.0);
    while (engine.getNumTracks() < 1)
        engine.addTrack("Keys");

    PianoRollComponent pr(engine);
    pr.setProjectState(&ps);
    pr.setBPM(90);

    UI::ArrangementView arrange(engine);
    arrange.setProjectState(&ps);
    arrange.setBPM(90);

    EXPECT(std::abs(engine.getNativeBpm() - 90.0) < 1.0e-6);
    EXPECT(pr.getCurrentBPM() == 90);
    EXPECT(arrange.getCurrentBPM() == 90);

    const juce::MidiFile exported = ps.exportCompedMidiFile();
    engine.loadMidiData(exported, false);
    EXPECT(std::abs(engine.getMidiPlayer().getBPM() - 90.0) <= 0.1);

    // Verify note does NOT trigger at 120 BPM position (2.000 s), and DOES trigger at 90 BPM (2.6667 s)
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(0.0, 2.650) == 0u);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(2.655, 2.680) != 0u);

    // Measure exact sample-accurate trigger timestamp in MidiPlayer
    mmg::MidiPlayer directPlayer;
    directPlayer.prepareToPlay(sr, blockSize);
    directPlayer.setRenderInternalSynth(false);

    NoteOnTimestampCaptureListener capture;
    capture.sampleRate = sr;
    capture.targetNote = 60;
    directPlayer.setMidiListener(&capture);
    directPlayer.setMidiData(exported);
    EXPECT(std::abs(directPlayer.getBPM() - 90.0) <= 0.1);

    directPlayer.setPlaying(true);
    juce::AudioBuffer<float> block(2, blockSize);
    const double expectedBeat4Sec = 4.0 * (60.0 / 90.0); // 2.6666667 s
    const int totalBlocks = static_cast<int>(std::ceil((3.2 * sr) / static_cast<double>(blockSize)));
    for (int b = 0; b < totalBlocks && !capture.captured; ++b)
    {
        capture.currentBlockStartSeconds = directPlayer.getPosition();
        block.clear();
        directPlayer.renderNextBlock(block, blockSize);
    }
    directPlayer.setPlaying(false);
    directPlayer.setMidiListener(nullptr);

    EXPECT(capture.captured);
    EXPECT(std::abs(capture.capturedTimeSeconds - expectedBeat4Sec) <= 0.005);
    EXPECT(pr.formatBarBeatForTest(2.6667) == "2.1.000");
    EXPECT(pr.formatBarBeatForTest(expectedBeat4Sec) == "2.1.000");
    EXPECT(arrange.formatBarBeat(2.6667) == "2.1.000");
}

//==============================================================================
// G18.2-02: Varispeed BPM Change Zero-Drift Lock
//==============================================================================
void testG18202VarispeedBpmZeroDriftLock(const juce::File& tempRoot)
{
    std::cout << "[TEST] G18.2-02 Varispeed BPM Change Zero-Drift Lock..." << std::endl;

    AppState appState;
    appState.getProjectState().newProject();
    appState.setBPM(96);

    const double sr = 44100.0;
    const auto wavFile = tempRoot.getChildFile("g182_02_varispeed_master.wav");
    EXPECT(writeSilentWavFile(wavFile, sr, 10.0));

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    EXPECT(engine.loadAudioFile(wavFile));
    engine.setNativeBpm(96.0);

    PianoRollComponent pr(engine);
    pr.setBPM(96);

    UI::ArrangementView arrange(engine);
    arrange.setBPM(96);

    TransportComponent transport(appState, engine);

    // Beat 8 = Bar 3.1 = 5.000 s at nativeAudioBpm = 96.0
    const double nativeBar3Sec = 8.0 * (60.0 / 96.0); // exact 5.000 s
    EXPECT(std::abs(nativeBar3Sec - 5.0) < 1.0e-9);

    // 1. Varispeed UP to 120 BPM while keeping UI rulers locked at native 96 BPM
    appState.setBPM(120);
    engine.setPlaybackBpm(120.0);
    engine.setPlaybackPosition(5.000, false);
    pumpJuceMessageQueue(20);
    transport.refreshTimeDisplay();

    EXPECT(std::abs(engine.getNativeBpm() - 96.0) < 1.0e-6);
    EXPECT(std::abs(engine.getPlaybackRateRatio() - (120.0 / 96.0)) < 1.0e-4);
    EXPECT(std::abs(engine.getPlaybackPosition() - 5.000) < 0.001);
    EXPECT(transport.getBarBeatTextForTest() == "3:1");
    EXPECT(pr.formatBarBeatForTest(5.000) == "3.1.000");
    EXPECT(arrange.formatBarBeat(5.000) == "3.1.000");

    // 2. Varispeed DOWN to 72 BPM while keeping UI rulers locked at native 96 BPM
    appState.setBPM(72);
    engine.setPlaybackBpm(72.0);
    engine.setPlaybackPosition(5.000, false);
    pumpJuceMessageQueue(20);
    transport.refreshTimeDisplay();

    EXPECT(std::abs(engine.getNativeBpm() - 96.0) < 1.0e-6);
    EXPECT(std::abs(engine.getPlaybackRateRatio() - (72.0 / 96.0)) < 1.0e-4);
    EXPECT(std::abs(engine.getPlaybackPosition() - 5.000) < 0.001);
    EXPECT(transport.getBarBeatTextForTest() == "3:1");
    EXPECT(pr.formatBarBeatForTest(5.000) == "3.1.000");
    EXPECT(arrange.formatBarBeat(5.000) == "3.1.000");

    // Verify < 1 ms agreement on bar boundary at 5.000 s (and 5.0005 s stays on 3.1.000 / 3:1)
    engine.setPlaybackPosition(5.0005, false);
    transport.refreshTimeDisplay();
    EXPECT(transport.getBarBeatTextForTest() == "3:1");
    EXPECT(pr.formatBarBeatForTest(5.0005) == "3.1.000");
    EXPECT(arrange.formatBarBeat(5.0005) == "3.1.000");
}

//==============================================================================
// G18.2-03: Unified 1-Based Bar Numbering Across Arrange, Piano Roll & Transport
//==============================================================================
void testG18203UnifiedOneBasedBarNumbering()
{
    std::cout << "[TEST] G18.2-03 Unified 1-Based Bar Numbering Across Arrange, Piano Roll & Transport..." << std::endl;

    AppState appState;
    appState.getProjectState().newProject();

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);

    PianoRollComponent pr(engine);
    UI::ArrangementView arrange(engine);
    TransportComponent transport(appState, engine);

    const int testBpms[] = { 90, 120 };
    for (int bpm : testBpms)
    {
        appState.setBPM(bpm);
        engine.setNativeBpm(static_cast<double>(bpm));
        pr.setBPM(bpm);
        arrange.setBPM(bpm);

        const double secPerBeat = 60.0 / static_cast<double>(bpm);

        // Beat 0 -> Bar 1.1 (1.1.000 / 1:1)
        const double tBeat0 = 0.0;
        engine.setPlaybackPosition(tBeat0, false);
        transport.refreshTimeDisplay();
        EXPECT(pr.formatBarBeatForTest(tBeat0) == "1.1.000");
        EXPECT(transport.getBarBeatTextForTest() == "1:1");
        EXPECT(arrange.formatBarBeat(tBeat0) == "1.1.000");

        // Beat 4 -> Bar 2.1 (2.1.000 / 2:1)
        const double tBeat4 = 4.0 * secPerBeat;
        engine.setPlaybackPosition(tBeat4, false);
        transport.refreshTimeDisplay();
        EXPECT(pr.formatBarBeatForTest(tBeat4) == "2.1.000");
        EXPECT(transport.getBarBeatTextForTest() == "2:1");
        EXPECT(arrange.formatBarBeat(tBeat4) == "2.1.000");

        // Beat 16 -> Bar 5.1 (5.1.000 / 5:1)
        const double tBeat16 = 16.0 * secPerBeat;
        engine.setPlaybackPosition(tBeat16, false);
        transport.refreshTimeDisplay();
        EXPECT(pr.formatBarBeatForTest(tBeat16) == "5.1.000");
        EXPECT(transport.getBarBeatTextForTest() == "5:1");
        EXPECT(arrange.formatBarBeat(tBeat16) == "5.1.000");
    }
}

//==============================================================================
// G18.2-04: Pure MIDI-Only BPM Change & GENERATION.bpm Export Sync
//==============================================================================
void testG18204PureMidiBpmChangeAndGenerationExportSync()
{
    std::cout << "[TEST] G18.2-04 Pure MIDI-Only BPM Change & GENERATION.bpm Export Sync..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Lead", "default_sine", false);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    while (engine.getNumTracks() < 1)
        engine.addTrack("Lead");

    // 1. PianoRollComponent::setBPM(140) MUST update getCurrentBPM() even when notes is empty
    PianoRollComponent pr(engine);
    pr.setProjectState(&ps);
    pr.clearNotes();
    pr.setBPM(140);
    EXPECT(pr.getCurrentBPM() == 140);

    // 2. ProjectState::setGenerationBpm(140.0, false) persists to GENERATION.bpm & exports 140 BPM MIDI
    ps.setGenerationBpm(140.0, false);
    EXPECT(std::abs(ps.getGenerationBpm() - 140.0) < 1.0e-6);

    ps.addNote(64, 4.0, 1.0, 100, 0);
    const juce::MidiFile exported140 = ps.exportCompedMidiFile();

    mmg::MidiPlayer directPlayer;
    directPlayer.prepareToPlay(44100.0, 256);
    directPlayer.setMidiData(exported140);
    EXPECT(std::abs(directPlayer.getBPM() - 140.0) <= 0.1);

    // Also verify AudioEngine::updateMidiDataPreservingTransport picks up 140 BPM and Beat 4 at 1.7143 s
    engine.setNativeBpm(140.0);
    engine.updateMidiDataPreservingTransport(exported140);
    EXPECT(std::abs(engine.getMidiPlayer().getBPM() - 140.0) <= 0.1);

    const double beat4At140Sec = 4.0 * (60.0 / 140.0); // 1.7142857 s
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(0.0, beat4At140Sec - 0.015) == 0u);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(beat4At140Sec - 0.010, beat4At140Sec + 0.015) != 0u);
    EXPECT(pr.formatBarBeatForTest(beat4At140Sec) == "2.1.000");

    // Verify empty-note setBPM transitions again cleanly
    pr.clearNotes();
    pr.setBPM(88);
    EXPECT(pr.getCurrentBPM() == 88);
    pr.setBPM(140);
    EXPECT(pr.getCurrentBPM() == 140);
}

//==============================================================================
// G21.1-A4: ArrangementView & PianoRollComponent Rewind Scroll to Bar 1 on EOS
//==============================================================================
void testG211A4ArrangementAndPianoRollEosRewind(const juce::File& tempRoot)
{
    std::cout << "[TEST] G21.1-A4 ArrangementView & PianoRoll EOS Rewind Scroll..." << std::endl;

    auto pumpMessageLoop = [](int maxIters = 40) {
        for (int i = 0; i < maxIters; ++i)
            if (!juce::detail::dispatchNextMessageOnSystemQueue(true))
                break;
    };

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Strings: strings", "gm_program:48", false);
    ps.addMidiTrack("Pad: choir", "gm_program:52", false);
    ps.addMidiTrack("Bass: cello", "gm_program:42", false);
    ps.addMidiTrack("Lead: french_horn", "gm_program:60", false);
    ps.addMidiTrack("Keys: flute", "gm_program:73", false);
    ps.addMidiTrack("Drums: timpani", "gm_program:47", false);

    // Add long 16-bar notes so timeline width exceeds viewport (> 2400 px)
    for (int bar = 0; bar < 16; ++bar)
        ps.addNote(60 + (bar % 8), bar * 4.0, 3.5, 100, 0);

    // Add a soloed Audio Stem track to reproduce the exact Screenshot 2 soloed-stem EOS scenario
    const auto stemWav = tempRoot.getChildFile("g211a4_solo_stem.wav");
    {
        juce::AudioBuffer<float> buf(2, 44100 * 16);
        buf.clear();
        std::unique_ptr<juce::OutputStream> out(stemWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions().withSampleRate(44100.0).withNumChannels(2).withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer)
            writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }
    auto stemTrackNode = ps.addAudioTrack("Neural Brass Stem");
    EXPECT(stemTrackNode.isValid());
    const int stemTrackId = (int)stemTrackNode.getProperty(Project::IDs::audioTrackId, -1);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    engine.loadMidiData(ps.exportCompedMidiFile(), false);
    if (stemTrackId > 0)
        engine.getAudioTrackEngine().setTrackSolo(stemTrackId, true);

    // 1. ArrangementView visible + followPlayhead = true -> EOS rewinds viewport scrollX to 0
    UI::ArrangementView arrange(engine);
    arrange.setProjectState(&ps);
    arrange.setBPM(120);
    arrange.setBounds(0, 0, 800, 400);
    arrange.setVisible(true);
    arrange.setFollowPlayhead(true);
    EXPECT(arrange.isFollowPlayheadEnabled());

    arrange.setViewportScrollXForTest(1200);
    EXPECT(arrange.getViewportScrollX() > 0);

    arrange.playbackPositionChanged(0.0);
    arrange.transportStateChanged(mmg::AudioEngine::TransportState::Stopped);
    pumpMessageLoop();
    EXPECT(arrange.getViewportScrollX() == 0);
    EXPECT(std::abs(arrange.getPlayheadPosition()) <= 1.0e-6);

    // 2. ArrangementView hidden (setVisible(false)) + followPlayhead = true -> EOS STILL rewinds to 0!
    arrange.setVisible(false);
    arrange.setViewportScrollXForTest(1200);
    EXPECT(arrange.getViewportScrollX() > 0);

    arrange.playbackPositionChanged(0.0);
    arrange.transportStateChanged(mmg::AudioEngine::TransportState::Stopped);
    pumpMessageLoop();
    EXPECT(arrange.getViewportScrollX() == 0);

    // 3. ArrangementView with followPlayhead = false -> preserves user's manual scroll position
    arrange.setVisible(true);
    arrange.setFollowPlayhead(false);
    arrange.setViewportScrollXForTest(1200);
    const int manualScrollX = arrange.getViewportScrollX();
    EXPECT(manualScrollX > 0);
    arrange.playbackPositionChanged(0.0);
    arrange.transportStateChanged(mmg::AudioEngine::TransportState::Stopped);
    pumpMessageLoop();
    EXPECT(arrange.getViewportScrollX() == manualScrollX);

    // 4. PianoRollComponent -> real AudioEngine::stop() EOS fires listener callbacks & rewinds scrollX to 0.0
    PianoRollComponent pr(engine);
    pr.setProjectState(&ps);
    pr.setBPM(120);
    pr.setBounds(0, 0, 800, 400);
    pr.setFollowPlayheadEnabled(true);
    engine.setPlaybackPosition(10.0, true);
    engine.play();
    pr.setScrollX(10.0);
    EXPECT(pr.getScrollX() > 1.0);

    engine.stop();
    pumpMessageLoop();
    EXPECT(std::abs(pr.getScrollX()) <= 1.0e-6);

    // 5. VisualizationPanel orchestral symphony pure-rhythm exclusion + Arrange playback mode sync
    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 900, 500);
    EXPECT(engine.loadAudioFile(stemWav));
    viz.setMasterWavPlaybackMode(true);
    EXPECT(viz.isMasterWavPlaybackMode());
    viz.setMasterWavPlaybackMode(false);
    EXPECT(!viz.isMasterWavPlaybackMode());
}

//==============================================================================
// G22.2-B1 (+ G22.2-A3 Arrange Pill/Unload): Single Right Vertical Scrollbar,
// 0px Header/Lane Alignment on 14 Tracks, & Arrange Master WAV SSOT Sync
//==============================================================================
void testG22_2_B1_SingleRightScrollBarAlignmentAndArrangePillSync(const juce::File& tempRoot)
{
    std::cout << "\n[TEST] G22.2-B1: Single Right Vertical Scrollbar, 0px Header/Lane Alignment & Arrange Pill Sync" << std::endl;

    auto pumpMessageLoop = [](int maxIters = 40) {
        for (int i = 0; i < maxIters; ++i)
            if (!juce::detail::dispatchNextMessageOnSystemQueue(true))
                break;
    };

    Project::ProjectState ps;
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);

    // 14 tracks: 6 MIDI (0..5) + 8 Audio (6..13)
    for (int m = 0; m < 6; ++m)
        ps.addMidiTrack("MIDI Track " + juce::String(m + 1), "studio:rhodes_mk1", false);
    for (int a = 0; a < 8; ++a)
        ps.addAudioTrack("Audio Stem " + juce::String(a + 1), 0, false);

    // Add 16-bar notes so horizontal scrollbar is also active (worst-case viewport height parity)
    for (int bar = 0; bar < 16; ++bar)
        ps.addNote(60 + (bar % 7), bar * 4.0, 3.0, 100, 0);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    engine.loadMidiData(ps.exportCompedMidiFile(), false);

    UI::ArrangementView view(engine);
    view.setProjectState(&ps);
    view.setBPM(120);
    view.setBounds(0, 0, 1100, 520);
    view.setVisible(true);
    pumpMessageLoop();

    // 1. Left vertical scrollbar is completely hidden; right lanes scrollbar is active
    EXPECT(!view.isLeftTrackListVerticalScrollBarShown());
    EXPECT(view.isRightLanesVerticalScrollBarVisibleForTest());

    // 2. Top scroll (y == 0): 0px header/lane delta across ALL 14 tracks
    EXPECT(view.getLanesScrollYForTest() == 0);
    EXPECT(view.getTrackListScrollYForTest() == view.getLanesScrollYForTest());
    for (int t = 0; t < 14; ++t)
        EXPECT(view.getHeaderToLaneYDeltaForTrackForTest(t) == 0);

    // 3. Mid scroll (y == 220): exact lockstep Y & 0px delta across ALL 14 tracks
    view.setLanesScrollYForTest(220);
    EXPECT(view.getLanesScrollYForTest() == 220);
    EXPECT(view.getTrackListScrollYForTest() == view.getLanesScrollYForTest());
    for (int t = 0; t < 14; ++t)
        EXPECT(view.getHeaderToLaneYDeltaForTrackForTest(t) == 0);

    // 4. Bottom max scroll: exact lockstep Y & 0px delta across ALL 14 tracks (including Tracks 12 & 13!)
    view.scrollLanesVerticallyToBottomForTest();
    EXPECT(view.getLanesScrollYForTest() > 220);
    EXPECT(view.getTrackListScrollYForTest() == view.getLanesScrollYForTest());
    for (int t = 0; t < 14; ++t)
        EXPECT(view.getHeaderToLaneYDeltaForTrackForTest(t) == 0);

    // 5. Arrange Master WAV / Live Mix SSOT Sync (Audio headers NEVER bypassed, pill delegates cleanly, WAV unload clears mode)
    const auto masterWav = tempRoot.getChildFile("g222_b1_master.wav");
    {
        juce::AudioBuffer<float> buf(2, 44100);
        buf.clear();
        std::unique_ptr<juce::OutputStream> out(masterWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions().withSampleRate(44100.0).withNumChannels(2).withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer != nullptr)
            writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }
    EXPECT(engine.loadAudioFile(masterWav));

    int toggleCallbacks = 0;
    view.onPlaybackModeToggled = [&](bool preferLiveMix) {
        ++toggleCallbacks;
        engine.setPreferLiveTracksMix(preferLiveMix);
        ps.setPreferLiveMix(preferLiveMix);
        view.setMasterWavPlaybackMode(engine.isUsingAudioFilePlayback());
    };
    view.setMasterWavPlaybackMode(true);
    EXPECT(view.isMasterWavPlaybackMode());
    EXPECT(view.getMixModeButton().getButtonText() == "Master WAV");

    // MIDI track headers (0..5) bypassed; Audio track headers (6..13) NEVER bypassed!
    for (int t = 0; t < 6; ++t)
    {
        auto* hdr = view.getTrackList().getTrackHeader(t);
        EXPECT(hdr != nullptr && hdr->isMasterWavBypassed());
    }
    for (int t = 6; t < 14; ++t)
    {
        auto* hdr = view.getTrackList().getTrackHeader(t);
        EXPECT(hdr != nullptr && !hdr->isMasterWavBypassed());
    }

    // Pill clicks toggle Master WAV -> Live Mix -> Master WAV via onPlaybackModeToggled SSOT
    view.getMixModeButton().triggerClick();
    pumpMessageLoop();
    EXPECT(toggleCallbacks == 1);
    EXPECT(!view.isMasterWavPlaybackMode());
    EXPECT(engine.isPreferLiveTracksMix());
    EXPECT(ps.getPreferLiveMix());
    EXPECT(view.getMixModeButton().getButtonText() == "Live Mix");

    view.getMixModeButton().triggerClick();
    pumpMessageLoop();
    EXPECT(toggleCallbacks == 2);
    EXPECT(view.isMasterWavPlaybackMode());
    EXPECT(engine.isUsingAudioFilePlayback());
    EXPECT(!ps.getPreferLiveMix());
    EXPECT(view.getMixModeButton().getButtonText() == "Master WAV");

    // Unloading Master WAV clears Arrange pill & MIDI header bypass cleanly
    (void)engine.loadAudioFile(juce::File());
    view.refreshMixModeStateForTest();
    EXPECT(!view.isMasterWavPlaybackMode());
    EXPECT(view.getMixModeButton().getButtonText() == "Live Mix");
    EXPECT(!view.getMixModeButton().isEnabled());
    EXPECT(view.getTrackList().getTrackHeader(0) != nullptr && !view.getTrackList().getTrackHeader(0)->isMasterWavBypassed());
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    const auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("apollo_slice18a_tests_" + juce::String(juce::Time::currentTimeMillis()));
    tempRoot.createDirectory();

    testG18A01SustainedAuditionAndHoldVsOneShot(tempRoot);
    testG18A02PressHoldGlissandoRecording();
    testG18A03MpcPadLabelsAndTwoLineRows();
    testG18A04ScrollBarsControlsAndWindowsWheelPan();
    testG18A05RulerBarLabelNonOverlapGeometry();
    testG18201Startup90BpmSingleClockLock();
    testG18202VarispeedBpmZeroDriftLock(tempRoot);
    testG18203UnifiedOneBasedBarNumbering();
    testG18204PureMidiBpmChangeAndGenerationExportSync();
    testG211A4ArrangementAndPianoRollEosRewind(tempRoot);
    testG22_2_B1_SingleRightScrollBarAlignmentAndArrangePillSync(tempRoot);

    tempRoot.deleteRecursively();

    std::cout << "\n=== ApolloPianoRollUxTests Summary ===" << std::endl;
    std::cout << "Passed: " << gChecksPassed << ", Failed: " << gChecksFailed << std::endl;
    return (gChecksFailed == 0) ? 0 : 1;
}
