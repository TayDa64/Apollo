/*
  ==============================================================================

    MidiClipRegionsSlice19BTests.cpp

    Headless C++ verification suite for Slice 19B MIDI Clip Regions in Arrange:
      - G19B-01: Legacy Flat <NOTES> Auto-Synthesis & Non-Destructive .mmg Load
      - G19B-02: Atomic Move, Overlapping Clip Ownership Isolation & 1-Step Undo/Redo
      - G19B-03: Duplicate (Ctrl+D), Delete (Delete/Backspace) & Audio-Clip Mutual Exclusion
      - G19B-04: Split at Beat/Playhead & Crossing-Note Trim/Split + 1-Step Undo/Redo
      - G19B-05: Non-Destructive Mute Clip - All 3 Exporters + Live AudioEngine Sync + .mmg Round-Trip
      - G19B-06: ArrangementView Render/Hit-Test/Snapped Drag + Double-Click Piano Roll Framing

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "Project/ProjectState.h"
#include "UI/TrackList/ArrangementView.h"
#include "UI/Visualization/PianoRollComponent.h"
#include "UI/VisualizationPanel.h"

#include <algorithm>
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

void pumpJuceMessageQueue(int millisecondsToRunFor = 30)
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

struct ExportedNoteInfo
{
    int noteNumber = 0;
    double startTick = 0.0;
    double endTick = 0.0;
    int velocity = 0;
    int channel = 0;
};

std::vector<ExportedNoteInfo> collectExportedNotes(const juce::MidiFile& midi)
{
    std::vector<ExportedNoteInfo> out;
    for (int t = 0; t < midi.getNumTracks(); ++t)
    {
        const auto* seq = midi.getTrack(t);
        if (seq == nullptr)
            continue;
        juce::MidiMessageSequence copy(*seq);
        copy.updateMatchedPairs();
        for (int i = 0; i < copy.getNumEvents(); ++i)
        {
            const auto* ev = copy.getEventPointer(i);
            if (ev != nullptr && ev->message.isNoteOn() && ev->message.getVelocity() > 0)
            {
                ExportedNoteInfo info;
                info.noteNumber = ev->message.getNoteNumber();
                info.startTick = ev->message.getTimeStamp();
                info.endTick = (ev->noteOffObject != nullptr) ? ev->noteOffObject->message.getTimeStamp() : info.startTick;
                info.velocity = ev->message.getVelocity();
                info.channel = ev->message.getChannel();
                out.push_back(info);
            }
        }
    }
    std::sort(out.begin(), out.end(), [](const ExportedNoteInfo& a, const ExportedNoteInfo& b) {
        if (std::abs(a.startTick - b.startTick) > 0.5)
            return a.startTick < b.startTick;
        return a.noteNumber < b.noteNumber;
    });
    return out;
}

struct ProjectNoteInfo
{
    int noteNumber = 0;
    double start = 0.0;
    double length = 0.0;
    int velocity = 0;
    int channel = 0;
    juce::String clipId;
};

std::vector<ProjectNoteInfo> collectProjectNotes(Project::ProjectState& ps, int trackFilter = -1)
{
    std::vector<ProjectNoteInfo> out;
    auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
    if (!notesNode.isValid())
        return out;

    for (int i = 0; i < notesNode.getNumChildren(); ++i)
    {
        const auto n = notesNode.getChild(i);
        if (!n.hasType(Project::IDs::NOTE))
            continue;
        const int ch = static_cast<int>(n.getProperty(Project::IDs::channel, 0));
        if (trackFilter >= 0 && ch != trackFilter)
            continue;
        ProjectNoteInfo info;
        info.noteNumber = static_cast<int>(n.getProperty(Project::IDs::noteNumber, 60));
        info.start = static_cast<double>(n.getProperty(Project::IDs::start, 0.0));
        info.length = static_cast<double>(n.getProperty(Project::IDs::length, 0.25));
        info.velocity = static_cast<int>(n.getProperty(Project::IDs::velocity, 100));
        info.channel = ch;
        info.clipId = n.getProperty(Project::IDs::clipId).toString();
        out.push_back(info);
    }
    std::sort(out.begin(), out.end(), [](const ProjectNoteInfo& a, const ProjectNoteInfo& b) {
        if (std::abs(a.start - b.start) > 1e-6)
            return a.start < b.start;
        return a.noteNumber < b.noteNumber;
    });
    return out;
}

bool writeMultiTakeTestMidiFile(const juce::File& file, double bpm)
{
    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(960);

    juce::MidiMessageSequence tempoTrack;
    const int usPerQuarter = juce::jmax(1, static_cast<int>(std::round(60000000.0 / bpm)));
    tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(usPerQuarter), 0.0);
    midi.addTrack(tempoTrack);

    auto addTakeTrack = [&](const juce::String& name, int pitchA, int pitchB) {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::textMetaEvent(3, name), 0.0);
        // Clip A region [0, 16): beats 0 and 4
        seq.addEvent(juce::MidiMessage::noteOn(1, pitchA, (juce::uint8)100), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, pitchA), 960.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, pitchA, (juce::uint8)100), 4.0 * 960.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, pitchA), 5.0 * 960.0);
        // Clip B region [16, 32): beats 16 and 20
        seq.addEvent(juce::MidiMessage::noteOn(1, pitchB, (juce::uint8)104), 16.0 * 960.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, pitchB), 17.0 * 960.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, pitchB, (juce::uint8)104), 20.0 * 960.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, pitchB), 21.0 * 960.0);
        seq.sort();
        seq.updateMatchedPairs();
        midi.addTrack(seq);
    };

    addTakeTrack("Keys_Take_1", 60, 72);
    addTakeTrack("Keys_Take_2", 62, 74);

    if (file.existsAsFile())
        file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (out == nullptr || !out->openedOk())
        return false;
    return midi.writeTo(*out);
}

bool writeSilentWavFile(const juce::File& file, double sampleRate, double durationSeconds)
{
    file.getParentDirectory().createDirectory();
    if (file.existsAsFile())
        file.deleteFile();

    const int numSamples = juce::jmax(1, static_cast<int>(std::llround(sampleRate * durationSeconds)));
    juce::AudioBuffer<float> buf(2, numSamples);
    buf.clear();

    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> out(file.createOutputStream());
    if (out == nullptr)
        return false;

    const auto opts = juce::AudioFormatWriterOptions()
        .withSampleRate(sampleRate)
        .withNumChannels(2)
        .withBitsPerSample(16);
    auto writer = wav.createWriterFor(out, opts);
    if (writer == nullptr)
        return false;
    return writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
}

//==============================================================================
// G19B-01: Legacy Flat <NOTES> Auto-Synthesis & Non-Destructive .mmg Load
//==============================================================================
void runGate01_LegacyAutoSynthesisAndCleanLoad()
{
    std::cout << "\n[G19B-01] Legacy Flat <NOTES> Auto-Synthesis & Non-Destructive .mmg Load" << std::endl;

    const juce::File tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("apollo_s19b_g01");
    tmpDir.createDirectory();
    const juce::File mmgFile = tmpDir.getChildFile("legacy_flat_notes.mmg");

    std::vector<ExportedNoteInfo> expectedExport;
    {
        Project::ProjectState legacyWriter;
        legacyWriter.setGenerationBpm(90.0);
        legacyWriter.getTrackNode(0).setProperty(Project::IDs::name, "Piano", nullptr);
        legacyWriter.addNote(60, 0.0, 2.0, 100, 0);
        legacyWriter.addNote(64, 4.0, 2.0, 96, 0);
        legacyWriter.addNote(67, 20.0, 2.0, 108, 0);

        // Confirm legacy project has ZERO <MIDI_CLIPS>
        auto track0 = legacyWriter.findTrackNode(0);
        EXPECT(!track0.getChildWithName(Project::IDs::MIDI_CLIPS).isValid());

        expectedExport = collectExportedNotes(legacyWriter.exportToMidiFile());
        EXPECT(expectedExport.size() == 3);
        EXPECT(legacyWriter.saveProject(mmgFile));
    }

    {
        Project::ProjectState loaded;
        EXPECT(loaded.loadProject(mmgFile));
        EXPECT(!loaded.hasUnsavedChanges());

        const auto clips = loaded.getMidiClipsForTrack(0);
        EXPECT(clips.size() == 2);
        EXPECT(!loaded.hasUnsavedChanges());
        EXPECT(!loaded.findTrackNode(0).getChildWithName(Project::IDs::MIDI_CLIPS).isValid());

        if (clips.size() == 2)
        {
            EXPECT(clips[0].isSynthesized);
            EXPECT(clips[0].clipId == "synth_0_0");
            EXPECT(std::abs(clips[0].startBeats - 0.0) < 1e-6);
            EXPECT(std::abs(clips[0].endBeats - 16.0) < 1e-6);

            EXPECT(clips[1].isSynthesized);
            EXPECT(clips[1].clipId == "synth_0_4");
            EXPECT(std::abs(clips[1].startBeats - 16.0) < 1e-6);
            EXPECT(std::abs(clips[1].endBeats - 32.0) < 1e-6);
        }

        // Bit-for-bit export parity after synthesis query
        const auto afterExport = collectExportedNotes(loaded.exportToMidiFile());
        EXPECT(afterExport.size() == expectedExport.size());
        for (size_t i = 0; i < juce::jmin(afterExport.size(), expectedExport.size()); ++i)
        {
            EXPECT(afterExport[i].noteNumber == expectedExport[i].noteNumber);
            EXPECT(std::abs(afterExport[i].startTick - expectedExport[i].startTick) < 0.5);
            EXPECT(std::abs(afterExport[i].endTick - expectedExport[i].endTick) < 0.5);
            EXPECT(afterExport[i].velocity == expectedExport[i].velocity);
        }

        // Add explicit clip [0, 16) + orphan note at beat 36.0 (bar 10):
        // orphan note MUST surface as a synthesized clip [32, 48) alongside explicit clips!
        auto explicitClip = loaded.addMidiClip(0, "explicit_0", "Intro", 0.0, 16.0);
        EXPECT(explicitClip.isValid());
        loaded.addNote(72, 36.0, 1.0, 100, 0);

        const auto mixedClips = loaded.getMidiClipsForTrack(0);
        bool sawExplicit = false;
        bool sawOrphanBar5 = false;
        bool sawOrphanBar9 = false;
        for (const auto& c : mixedClips)
        {
            if (!c.isSynthesized && c.clipId == "explicit_0")
                sawExplicit = true;
            if (c.isSynthesized && std::abs(c.startBeats - 16.0) < 1e-6 && std::abs(c.endBeats - 32.0) < 1e-6)
                sawOrphanBar5 = true;
            if (c.isSynthesized && std::abs(c.startBeats - 32.0) < 1e-6 && std::abs(c.endBeats - 48.0) < 1e-6)
                sawOrphanBar9 = true;
        }
        EXPECT(sawExplicit);
        EXPECT(sawOrphanBar5);
        EXPECT(sawOrphanBar9);
    }

    tmpDir.deleteRecursively();
}

//==============================================================================
// G19B-02: Atomic Move, Overlapping Clip Ownership Isolation & 1-Step Undo/Redo
//==============================================================================
void runGate02_AtomicMoveOverlapIsolationAndUndo()
{
    std::cout << "\n[G19B-02] Atomic Move, Overlapping Clip Ownership Isolation & 1-Step Undo/Redo" << std::endl;

    Project::ProjectState ps;
    ps.setGenerationBpm(120.0);
    ps.getTrackNode(0).setProperty(Project::IDs::name, "Lead", nullptr);

    // Clip A [0, 16) with untagged notes at 0 and 4; Clip B [16, 32) with untagged notes at 16 and 20
    ps.addMidiClip(0, "clipA", "Clip A", 0.0, 16.0, false, 0, false);
    ps.addMidiClip(0, "clipB", "Clip B", 16.0, 32.0, false, 0, false);
    ps.addNote(60, 0.0, 1.0, 100, 0);
    ps.addNote(64, 4.0, 1.0, 100, 0);
    ps.addNote(72, 16.0, 1.0, 100, 0);
    ps.addNote(76, 20.0, 1.0, 100, 0);
    ps.getUndoManager().clearUndoHistory();

    // Move Clip B over Clip A (-16 beats) -> [0, 16)
    EXPECT(ps.moveMidiClip(0, "clipB", -16.0));
    {
        auto notes = collectProjectNotes(ps, 0);
        EXPECT(notes.size() == 4);
        bool foundA60 = false, foundA64 = false, foundB72 = false, foundB76 = false;
        for (const auto& n : notes)
        {
            if (n.noteNumber == 60 && std::abs(n.start - 0.0) < 1e-6) foundA60 = true;
            if (n.noteNumber == 64 && std::abs(n.start - 4.0) < 1e-6) foundA64 = true;
            if (n.noteNumber == 72 && std::abs(n.start - 0.0) < 1e-6) foundB72 = true;
            if (n.noteNumber == 76 && std::abs(n.start - 4.0) < 1e-6) foundB76 = true;
        }
        EXPECT(foundA60 && foundA64 && foundB72 && foundB76);
    }

    // Move Clip B back (+16 beats) -> [16, 32): MUST NOT steal Clip A's notes!
    EXPECT(ps.moveMidiClip(0, "clipB", +16.0));
    {
        auto notes = collectProjectNotes(ps, 0);
        EXPECT(notes.size() == 4);
        bool foundA60 = false, foundA64 = false, foundB72 = false, foundB76 = false;
        for (const auto& n : notes)
        {
            if (n.noteNumber == 60 && std::abs(n.start - 0.0) < 1e-6) foundA60 = true;
            if (n.noteNumber == 64 && std::abs(n.start - 4.0) < 1e-6) foundA64 = true;
            if (n.noteNumber == 72 && std::abs(n.start - 16.0) < 1e-6) foundB72 = true;
            if (n.noteNumber == 76 && std::abs(n.start - 20.0) < 1e-6) foundB76 = true;
        }
        EXPECT(foundA60 && foundA64 && foundB72 && foundB76);
    }

    // Beat-0 clamp: moving Clip A at beat 0 by -8 is a clamped no-op
    EXPECT(!ps.moveMidiClip(0, "clipA", -8.0));

    // Moving Clip B at [16, 32) by -100 clamps cleanly to [0, 16) with zero negative note starts
    EXPECT(ps.moveMidiClip(0, "clipB", -100.0));
    {
        auto clipBNode = ps.findMidiClipNode(0, "clipB");
        EXPECT(clipBNode.isValid());
        EXPECT(std::abs(static_cast<double>(clipBNode.getProperty(Project::IDs::startBeats)) - 0.0) < 1e-6);
        EXPECT(std::abs(static_cast<double>(clipBNode.getProperty(Project::IDs::endBeats)) - 16.0) < 1e-6);
        for (const auto& n : collectProjectNotes(ps, 0))
            EXPECT(n.start >= 0.0);
    }

    // 1-step Undo atomically reverts Clip B + its notes back to [16, 32)
    ps.undo();
    {
        auto clipBNode = ps.findMidiClipNode(0, "clipB");
        EXPECT(std::abs(static_cast<double>(clipBNode.getProperty(Project::IDs::startBeats)) - 16.0) < 1e-6);
        EXPECT(std::abs(static_cast<double>(clipBNode.getProperty(Project::IDs::endBeats)) - 32.0) < 1e-6);
        bool b72At16 = false;
        for (const auto& n : collectProjectNotes(ps, 0))
            if (n.noteNumber == 72 && std::abs(n.start - 16.0) < 1e-6)
                b72At16 = true;
        EXPECT(b72At16);
    }

    // 1-step Redo re-applies clamp move atomically
    ps.redo();
    {
        auto clipBNode = ps.findMidiClipNode(0, "clipB");
        EXPECT(std::abs(static_cast<double>(clipBNode.getProperty(Project::IDs::startBeats)) - 0.0) < 1e-6);
        bool b72At0 = false;
        for (const auto& n : collectProjectNotes(ps, 0))
            if (n.noteNumber == 72 && std::abs(n.start - 0.0) < 1e-6)
                b72At0 = true;
        EXPECT(b72At0);
    }

    // Also verify synthesized-clip materialization + move + 1-step Undo reverts cleanly
    Project::ProjectState synthPs;
    synthPs.addNote(60, 16.0, 1.0, 100, 0);
    synthPs.getUndoManager().clearUndoHistory();
    const auto synthClips = synthPs.getMidiClipsForTrack(0);
    EXPECT(synthClips.size() == 1 && synthClips[0].isSynthesized);
    EXPECT(synthPs.moveMidiClip(0, synthClips[0].clipId, 4.0));
    EXPECT(synthPs.findMidiClipNode(0, synthClips[0].clipId).isValid());
    EXPECT(std::abs(collectProjectNotes(synthPs, 0)[0].start - 20.0) < 1e-6);
    synthPs.undo();
    EXPECT(!synthPs.findTrackNode(0).getChildWithName(Project::IDs::MIDI_CLIPS).isValid());
    EXPECT(std::abs(collectProjectNotes(synthPs, 0)[0].start - 16.0) < 1e-6);
}

//==============================================================================
// G19B-03: Duplicate (Ctrl+D), Delete (Delete/Backspace) & Audio-Clip Mutual Exclusion
//==============================================================================
void runGate03_DuplicateDeleteAndAudioMutualExclusion()
{
    std::cout << "\n[G19B-03] Duplicate (Ctrl+D), Delete (Delete/Backspace) & Audio-Clip Mutual Exclusion" << std::endl;

    AppState appState;
    mmg::AudioEngine engine;
    auto& ps = appState.getProjectState();
    ps.setGenerationBpm(120.0);
    ps.getTrackNode(0).setProperty(Project::IDs::name, "Synth", nullptr);
    ps.addMidiClip(0, "midi_1", "Verse", 0.0, 16.0, false, 0, false);
    ps.addNote(60, 0.0, 1.0, 100, 0);
    ps.addNote(67, 8.0, 1.0, 100, 0);

    const juce::File tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("apollo_s19b_g03");
    tmpDir.createDirectory();
    const juce::File wavFile = tmpDir.getChildFile("stem.wav");
    EXPECT(writeSilentWavFile(wavFile, 44100.0, 2.0));

    auto audioTrack = ps.addAudioTrack("Vocals", 0, true);
    const int audioTrackIdx = static_cast<int>(audioTrack.getProperty(Project::IDs::index, 1));
    ps.getUndoManager().clearUndoHistory();

    UI::ArrangementView view(engine);
    view.setSize(1200, 600);
    view.setProjectState(&ps);
    view.setBPM(120);
    view.refreshFromProjectState();

    // Import an Audio Clip onto Track 1 (automatically selects selectedAudioClipId)
    EXPECT(view.importAudioFileDirect(audioTrackIdx, wavFile, 0.0));
    const juce::String audioClipId = view.getSelectedAudioClipId();
    EXPECT(audioClipId.isNotEmpty());
    EXPECT(view.getSelectedMidiClipId().isEmpty());

    // Select MIDI clip on Track 0 -> clears selectedAudioClipId (mutual exclusion!)
    EXPECT(view.selectMidiClipForTest(0, "midi_1"));
    EXPECT(view.getSelectedMidiClipId() == "midi_1");
    EXPECT(view.getSelectedAudioClipId().isEmpty());

    // Duplicate via Ctrl+D keyboard shortcut on ArrangementView
    ps.getUndoManager().clearUndoHistory();
    const juce::KeyPress ctrlD('d', juce::ModifierKeys::ctrlModifier, 0);
    EXPECT(view.keyPressed(ctrlD));

    const juce::String dupClipId = view.getSelectedMidiClipId();
    EXPECT(dupClipId.isNotEmpty() && dupClipId != "midi_1");
    EXPECT(ps.getMidiClipsForTrack(0).size() == 2);
    EXPECT(collectProjectNotes(ps, 0).size() == 4);
    {
        auto dupNode = ps.findMidiClipNode(0, dupClipId);
        EXPECT(dupNode.isValid());
        EXPECT(std::abs(static_cast<double>(dupNode.getProperty(Project::IDs::startBeats)) - 16.0) < 1e-6);
        EXPECT(std::abs(static_cast<double>(dupNode.getProperty(Project::IDs::endBeats)) - 32.0) < 1e-6);
    }

    // 1-step Undo removes duplicated clip + cloned notes atomically
    ps.undo();
    EXPECT(ps.getMidiClipsForTrack(0).size() == 1);
    EXPECT(collectProjectNotes(ps, 0).size() == 2);

    // 1-step Redo restores duplicated clip + cloned notes
    ps.redo();
    EXPECT(ps.getMidiClipsForTrack(0).size() == 2);
    EXPECT(collectProjectNotes(ps, 0).size() == 4);

    // Delete selected MIDI clip via Delete key
    EXPECT(view.selectMidiClipForTest(0, dupClipId));
    EXPECT(view.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey)));
    EXPECT(view.getSelectedMidiClipId().isEmpty());
    EXPECT(ps.getMidiClipsForTrack(0).size() == 1);
    EXPECT(collectProjectNotes(ps, 0).size() == 2);

    // Audio clip on Track 1 MUST still be intact!
    EXPECT(ps.findAudioClipNode(audioClipId).isValid());

    // Undo restores deleted MIDI clip + notes
    ps.undo();
    EXPECT(ps.getMidiClipsForTrack(0).size() == 2);
    EXPECT(collectProjectNotes(ps, 0).size() == 4);

    // Re-import / select audio clip and verify deleteSelectedAudioClip() works without touching MIDI clips
    EXPECT(view.importAudioFileDirect(audioTrackIdx, wavFile, 4.0));
    EXPECT(view.getSelectedAudioClipId().isNotEmpty());
    EXPECT(view.getSelectedMidiClipId().isEmpty());
    EXPECT(view.deleteSelectedAudioClip());
    EXPECT(view.getSelectedAudioClipId().isEmpty());
    EXPECT(ps.getMidiClipsForTrack(0).size() == 2);

    tmpDir.deleteRecursively();
}

//==============================================================================
// G19B-04: Split at Beat/Playhead & Crossing-Note Trim/Split + 1-Step Undo/Redo
//==============================================================================
void runGate04_SplitAtBeatCrossingNoteAndUndo()
{
    std::cout << "\n[G19B-04] Split at Beat/Playhead & Crossing-Note Trim/Split + 1-Step Undo/Redo" << std::endl;

    Project::ProjectState ps;
    ps.setGenerationBpm(120.0);
    ps.addMidiClip(0, "clip_split", "Chords", 0.0, 16.0, false, 0, false);
    ps.addNote(60, 2.0, 2.0, 100, 0);   // strictly left [2, 4)
    ps.addNote(64, 6.0, 4.0, 104, 0);   // crosses beat 8.0: [6, 10)
    ps.addNote(67, 12.0, 2.0, 98, 0);   // strictly right [12, 14)
    ps.getUndoManager().clearUndoHistory();

    // Out-of-bounds splits rejected with 0 Undo entries
    EXPECT(ps.splitMidiClipAtBeat(0, "clip_split", -1.0).isEmpty());
    EXPECT(ps.splitMidiClipAtBeat(0, "clip_split", 0.0).isEmpty());
    EXPECT(ps.splitMidiClipAtBeat(0, "clip_split", 0.02).isEmpty());
    EXPECT(ps.splitMidiClipAtBeat(0, "clip_split", 15.98).isEmpty());
    EXPECT(ps.splitMidiClipAtBeat(0, "clip_split", 16.0).isEmpty());
    EXPECT(ps.splitMidiClipAtBeat(0, "clip_split", 24.0).isEmpty());
    EXPECT(!ps.getUndoManager().canUndo());

    // Valid split at beat 8.0
    const juce::String rightId = ps.splitMidiClipAtBeat(0, "clip_split", 8.0);
    EXPECT(rightId.isNotEmpty());

    const auto clipsAfter = ps.getMidiClipsForTrack(0);
    EXPECT(clipsAfter.size() == 2);
    if (clipsAfter.size() == 2)
    {
        EXPECT(clipsAfter[0].clipId == "clip_split");
        EXPECT(std::abs(clipsAfter[0].startBeats - 0.0) < 1e-6);
        EXPECT(std::abs(clipsAfter[0].endBeats - 8.0) < 1e-6);

        EXPECT(clipsAfter[1].clipId == rightId);
        EXPECT(std::abs(clipsAfter[1].startBeats - 8.0) < 1e-6);
        EXPECT(std::abs(clipsAfter[1].endBeats - 16.0) < 1e-6);
    }

    const auto notesAfter = collectProjectNotes(ps, 0);
    EXPECT(notesAfter.size() == 4);
    bool left60 = false, left64 = false, right64 = false, right67 = false;
    for (const auto& n : notesAfter)
    {
        if (n.noteNumber == 60 && std::abs(n.start - 2.0) < 1e-6 && std::abs(n.length - 2.0) < 1e-6 && n.clipId == "clip_split")
            left60 = true;
        if (n.noteNumber == 64 && std::abs(n.start - 6.0) < 1e-6 && std::abs(n.length - 2.0) < 1e-6 && n.clipId == "clip_split")
            left64 = true;
        if (n.noteNumber == 64 && std::abs(n.start - 8.0) < 1e-6 && std::abs(n.length - 2.0) < 1e-6 && n.clipId == rightId)
            right64 = true;
        if (n.noteNumber == 67 && std::abs(n.start - 12.0) < 1e-6 && std::abs(n.length - 2.0) < 1e-6 && n.clipId == rightId)
            right67 = true;
    }
    EXPECT(left60);
    EXPECT(left64);
    EXPECT(right64);
    EXPECT(right67);

    // 1-step Undo restores original unsplit clip + original crossing note [6, 10)
    ps.undo();
    {
        const auto clipsUndo = ps.getMidiClipsForTrack(0);
        EXPECT(clipsUndo.size() == 1);
        EXPECT(std::abs(clipsUndo[0].endBeats - 16.0) < 1e-6);

        const auto notesUndo = collectProjectNotes(ps, 0);
        EXPECT(notesUndo.size() == 3);
        bool orig64 = false;
        for (const auto& n : notesUndo)
            if (n.noteNumber == 64 && std::abs(n.start - 6.0) < 1e-6 && std::abs(n.length - 4.0) < 1e-6)
                orig64 = true;
        EXPECT(orig64);
    }

    // 1-step Redo re-applies split cleanly
    ps.redo();
    EXPECT(ps.getMidiClipsForTrack(0).size() == 2);
    EXPECT(collectProjectNotes(ps, 0).size() == 4);
}

//==============================================================================
// G19B-05: Non-Destructive Mute Clip - All 3 Exporters + Live AudioEngine Sync + .mmg Round-Trip
//==============================================================================
void runGate05_NonDestructiveMuteExportersLiveSyncAndRoundTrip()
{
    std::cout << "\n[G19B-05] Non-Destructive Mute Clip - Exporters, Live AudioEngine Sync & .mmg Round-Trip" << std::endl;

    const juce::File tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("apollo_s19b_g05");
    tmpDir.createDirectory();
    const juce::File multiTakeMidi = tmpDir.getChildFile("keys_takes.mid");
    const juce::File mmgFile = tmpDir.getChildFile("muted_clip_roundtrip.mmg");

    EXPECT(writeMultiTakeTestMidiFile(multiTakeMidi, 120.0));

    AppState appState;
    mmg::AudioEngine engine;
    VisualizationPanel panel(appState, engine);
    panel.setSize(1280, 720);
    panel.resized();

    auto& ps = appState.getProjectState();
    ps.importMidiFile(multiTakeMidi);
    EXPECT(ps.hasTakesForTrack(0));
    EXPECT(ps.getTakeCountForTrack(0) == 2);

    // Create explicit Clip A [0, 16) and Clip B [16, 32) on Track 0
    ps.addMidiClip(0, "clipA", "Intro", 0.0, 16.0, false, 0, false);
    ps.addMidiClip(0, "clipB", "Hook", 16.0, 32.0, false, 0, false);

    // Prime AudioEngine with unmuted comped MIDI
    engine.loadMidiData(ps.exportCompedMidiFile(), false);
    pumpJuceMessageQueue(40);
    // At 120 BPM: beat 0..4 is 0..2s, beat 16..20 is 8..10s
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(0.0, 3.0) != 0);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(7.5, 11.0) != 0);

    // Mute Clip A non-destructively!
    ps.getUndoManager().clearUndoHistory();
    EXPECT(ps.setMidiClipMuted(0, "clipA", true));

    // All 4 <NOTE> nodes remain intact in ProjectState (non-destructive!)
    EXPECT(collectProjectNotes(ps, 0).size() == 4);

    // 1. exportToMidiFile() excludes Clip A's notes (pitch 60), keeps Clip B's notes (pitch 72)
    {
        const auto exported = collectExportedNotes(ps.exportToMidiFile());
        EXPECT(exported.size() == 2);
        for (const auto& n : exported)
            EXPECT(n.noteNumber == 72);
    }

    // 2. exportCompedMidiFile() excludes Clip A's notes, keeps Clip B's notes
    {
        const auto comped = collectExportedNotes(ps.exportCompedMidiFile());
        EXPECT(comped.size() == 2);
        for (const auto& n : comped)
            EXPECT(n.noteNumber == 72);
    }

    // 3. exportSingleTakeMidiFile(0, 1) excludes Clip A's notes, keeps Clip B's notes
    {
        const auto singleTake = collectExportedNotes(ps.exportSingleTakeMidiFile(0, 1));
        EXPECT(singleTake.size() == 2);
        for (const auto& n : singleTake)
            EXPECT(n.noteNumber == 72);
    }

    // Live AudioEngine sync via VisualizationPanel (ZERO MainComponent.cpp edits!)
    pumpJuceMessageQueue(50);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(0.0, 3.0) == 0);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(7.5, 11.0) != 0);

    // .mmg persistence round-trip
    EXPECT(ps.saveProject(mmgFile));
    {
        Project::ProjectState reloaded;
        EXPECT(reloaded.loadProject(mmgFile));
        const auto reloadedClips = reloaded.getMidiClipsForTrack(0);
        EXPECT(reloadedClips.size() == 2);
        bool foundMutedA = false;
        bool foundUnmutedB = false;
        for (const auto& c : reloadedClips)
        {
            if (c.clipId == "clipA" && c.muted)
                foundMutedA = true;
            if (c.clipId == "clipB" && !c.muted)
                foundUnmutedB = true;
        }
        EXPECT(foundMutedA);
        EXPECT(foundUnmutedB);
        EXPECT(collectExportedNotes(reloaded.exportToMidiFile()).size() == 2);
    }

    // Unmute Clip A -> live AudioEngine restores Clip A's notes
    EXPECT(ps.setMidiClipMuted(0, "clipA", false));
    pumpJuceMessageQueue(50);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(0.0, 3.0) != 0);
    EXPECT(collectExportedNotes(ps.exportToMidiFile()).size() == 4);

    // 1-step Undo re-mutes Clip A
    ps.undo();
    pumpJuceMessageQueue(50);
    EXPECT(engine.getMidiPlayer().getActiveNoteChannelMask(0.0, 3.0) == 0);

    tmpDir.deleteRecursively();
}

//==============================================================================
// G19B-06: ArrangementView Render/Hit-Test/Snapped Drag + Double-Click Piano Roll Framing
//==============================================================================
void runGate06_ArrangementRenderDragAndPianoRollFraming()
{
    std::cout << "\n[G19B-06] ArrangementView Render/Hit-Test/Snapped Drag + Double-Click Piano Roll Framing" << std::endl;

    const juce::File tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                  .getChildFile("apollo_s19b_g06");
    tmpDir.createDirectory();
    const juce::File wavFile = tmpDir.getChildFile("audio_ref.wav");
    EXPECT(writeSilentWavFile(wavFile, 44100.0, 3.0));

    AppState appState;
    mmg::AudioEngine engine;
    auto& ps = appState.getProjectState();
    ps.setGenerationBpm(90.0);
    ps.getTrackNode(0).setProperty(Project::IDs::name, "Keys", nullptr);
    ps.addMidiClip(0, "clip1", "Intro", 0.0, 16.0, false, 0, false);
    ps.addMidiClip(0, "clip2", "Chorus", 16.0, 32.0, false, 0, false);
    ps.addNote(60, 0.0, 2.0, 100, 0);
    ps.addNote(64, 4.0, 2.0, 100, 0);
    ps.addNote(67, 16.0, 2.0, 104, 0);
    ps.addNote(72, 20.0, 2.0, 108, 0);

    auto audioTrackNode = ps.addAudioTrack("Vocals", 0, true);
    const int audioTrackIdx = static_cast<int>(audioTrackNode.getProperty(Project::IDs::index, 1));

    VisualizationPanel panel(appState, engine);
    panel.setVisible(true);
    panel.setSize(1280, 720);
    panel.setBPM(90);
    panel.showTab(0); // Arrange tab
    panel.resized();

    auto* arr = panel.getArrangementView();
    auto* pr = panel.getPianoRollComponent();
    EXPECT(arr != nullptr);
    EXPECT(pr != nullptr);

    arr->refreshFromProjectState();
    arr->setBPM(90);
    arr->setHorizontalZoom(0.5f); // 50 px/sec -> 33.33 px/beat at 90 BPM
    panel.resized();

    EXPECT(arr->importAudioFileDirect(audioTrackIdx, wavFile, 0.0));
    const juce::String audioClipId = arr->getSelectedAudioClipId();
    EXPECT(audioClipId.isNotEmpty());

    auto* lane0 = arr->getTrackLaneForTest(0);
    EXPECT(lane0 != nullptr);

    // Hit-test Clip 1 and Clip 2 rectangles
    const auto r1 = lane0->getMidiClipRectForTest("clip1");
    const auto r2 = lane0->getMidiClipRectForTest("clip2");
    EXPECT(r1.getWidth() > 20.0f && r1.getHeight() > 20.0f);
    EXPECT(r2.getWidth() > 20.0f && r2.getX() > r1.getX());
    EXPECT(lane0->hitTestMidiClipIdForTest(r1.getCentre()) == "clip1");
    EXPECT(lane0->hitTestMidiClipIdForTest(r2.getCentre()) == "clip2");

    // Headless paint verification: normal, selected, and muted states
    {
        auto snap = panel.createComponentSnapshot(panel.getLocalBounds());
        EXPECT(snap.isValid() && snap.getWidth() == 1280 && snap.getHeight() == 720);

        const int laneW = juce::jlimit(200, 1280, lane0->getWidth());
        const int laneH = juce::jlimit(32, 200, lane0->getHeight());
        auto renderLane = [&]() {
            juce::Image img(juce::Image::ARGB, laneW, laneH, true);
            juce::Graphics g(img);
            lane0->paint(g);
            return img;
        };

        const auto imgNormal = renderLane();
        const int c1x = juce::jlimit(0, laneW - 1, static_cast<int>(r1.getCentreX()));
        const int c1HeaderY = juce::jlimit(0, laneH - 1, static_cast<int>(r1.getY() + 9.0f));
        EXPECT(imgNormal.getPixelAt(c1x, c1HeaderY).getAlpha() > 0);

        EXPECT(arr->selectMidiClipForTest(0, "clip2"));
        const auto imgSelected = renderLane();
        const int c2x = juce::jlimit(0, laneW - 1, static_cast<int>(r2.getCentreX()));
        const int c2HeaderY = juce::jlimit(0, laneH - 1, static_cast<int>(r2.getY() + 9.0f));
        EXPECT(imgSelected.getPixelAt(c2x, c2HeaderY).getAlpha() > 0);
        EXPECT(imgSelected.getPixelAt(c2x, c2HeaderY) != imgNormal.getPixelAt(c2x, c2HeaderY));

        EXPECT(ps.setMidiClipMuted(0, "clip1", true));
        const auto imgMuted = renderLane();
        EXPECT(imgMuted.getPixelAt(c1x, c1HeaderY) != imgNormal.getPixelAt(c1x, c1HeaderY));
        EXPECT(ps.setMidiClipMuted(0, "clip1", false));
    }

    // Deadzone (< 3px) does NOT trigger move
    EXPECT(!arr->simulateMidiClipHeaderDragForTest(0, "clip2", 2.0, false));
    EXPECT(std::abs(static_cast<double>(ps.findMidiClipNode(0, "clip2").getProperty(Project::IDs::startBeats)) - 16.0) < 1e-6);

    // Snapped drag: snapDivisionPerBar = 1 (1 Bar = 4 beats); drag by ~3.2 beats -> snaps to +4 beats (beat 20.0)
    arr->setSnapDivisionPerBarForTest(1);
    const double pixelsPerSecond = 100.0 * static_cast<double>(arr->getHorizontalZoom());
    const double secPerBeat90 = 60.0 / 90.0;
    const double dragPxFor3Point2Beats = 3.2 * secPerBeat90 * pixelsPerSecond;
    EXPECT(arr->simulateMidiClipHeaderDragForTest(0, "clip2", dragPxFor3Point2Beats, false));
    {
        auto clip2Node = ps.findMidiClipNode(0, "clip2");
        EXPECT(std::abs(static_cast<double>(clip2Node.getProperty(Project::IDs::startBeats)) - 20.0) < 1e-6);
        EXPECT(std::abs(static_cast<double>(clip2Node.getProperty(Project::IDs::endBeats)) - 36.0) < 1e-6);
        bool shiftedNoteAt20 = false;
        for (const auto& n : collectProjectNotes(ps, 0))
            if (n.noteNumber == 67 && std::abs(n.start - 20.0) < 1e-6)
                shiftedNoteAt20 = true;
        EXPECT(shiftedNoteAt20);
    }

    // Undo restores Clip 2 to [16, 32)
    ps.undo();
    EXPECT(std::abs(static_cast<double>(ps.findMidiClipNode(0, "clip2").getProperty(Project::IDs::startBeats)) - 16.0) < 1e-6);

    // Double-click Clip 2 ([16, 32)) -> opens Tab 1 Piano Roll soloed on Track 0 and framed onto [16, 32) (scrollX > 0)
    EXPECT(arr->triggerMidiClipDoubleClickForTest(0, "clip2"));
    panel.resized();
    EXPECT(panel.getCurrentTab() == 1);
    EXPECT(pr->getSoloedTrack() == 0);
    EXPECT(pr->getScrollX() > 5.0); // Clip 2 starts at beat 16 = 10.67s at 90 BPM (~9.39s with 12% margin)

    // Audio track clip on Track 1 remains completely untouched
    auto audioClipNode = ps.findAudioClipNode(audioClipId);
    EXPECT(audioClipNode.isValid());
    EXPECT(std::abs(static_cast<double>(audioClipNode.getProperty(Project::IDs::startBeats)) - 0.0) < 1e-6);

    tmpDir.deleteRecursively();
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    runGate01_LegacyAutoSynthesisAndCleanLoad();
    runGate02_AtomicMoveOverlapIsolationAndUndo();
    runGate03_DuplicateDeleteAndAudioMutualExclusion();
    runGate04_SplitAtBeatCrossingNoteAndUndo();
    runGate05_NonDestructiveMuteExportersLiveSyncAndRoundTrip();
    runGate06_ArrangementRenderDragAndPianoRollFraming();

    std::cout << "\n========================================" << std::endl;
    std::cout << "ApolloMidiClipRegionsTests: " << gChecksPassed << " passed, " << gChecksFailed << " failed." << std::endl;
    std::cout << "========================================" << std::endl;
    return (gChecksFailed == 0) ? 0 : 1;
}
