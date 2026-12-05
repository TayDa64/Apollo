/*
  ==============================================================================

    ProjectLifecycleAndLiveMixTests.cpp

    Slice 10C Headless E2E Regression Suite:
    1. testSaveSwitchTwiceReloadBitExactState:
       Song A (Master WAV + expressive MIDI CCs/PitchWheel + GM Drums + ApolloAnalog
       + custom Vol/Pan/Mute + 2 takes) -> Save SongA.mmg (live paths stay absolute)
       -> Load Song B (sample:*, mpcSampleOnly, solo on ch 5) -> Load Song C
       (different synths/pans/mutes) -> Reload SongA.mmg -> verify Master WAV
       restored, preferLiveMix preserved, all 16 channels clean & exact, takes
       restored, and Live Mix PCM bounce correlation > 0.999 with RMS delta < 0.05 dB.
    2. testNoSingleShotSampleClobberOnMelodicTracks:
       Verify auto-bind guard refuses to overwrite polyphonic melodic gm_program:*
       tracks with raw single-shot WAV paths while allowing multi-sample
       Expansion/XPM/SFZ/SF2 and ApolloAnalog/VST3.
    3. testSfzSampleRateTuningAndHeadroom:
       Render 44.1 kHz 440 Hz sine WAV SFZ region at 48 kHz; verify fundamental
       is 440.0 Hz +/- 2 Hz (not 478.9 Hz) and 4-voice chord peak < 0.95f linear.
    4. testSf2NoDroppedNoteOffAndPolyphonicChordPortamento:
       Drive SF2Instrument with concurrent preset queries + 4-note chord under
       CC65=127, CC5=60 followed by noteOffs; verify heldNoteCount == 0 after
       release and portamento offset == 0.0f during polyphonic chord.
    5. testMidiChannelAllocationSkipsDrumChannel9:
       Call ProjectState::addMidiTrack 12 times + exportToMidiFile(); verify no
       melodic track is ever assigned midiChannel == 9 (GM Ch 10).
    6. testLiveMixMasterBusLimiterAndEthiopianProgramRemap:
       Sum +6 dBFS input through AudioEngine::LookaheadBrickwallLimiter; verify
       true peak <= 0.90f with smooth finite waveform, and verify Ethiopian
       program remap 110..113 -> {46, 40, 73, 32} with drum bank 128 untouched.

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>

#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "Audio/SF2Instrument.h"
#include "Audio/SFZInstrument.h"
#include "MainComponent.h"
#include "Project/ProjectState.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <iostream>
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

struct ScopedTempDir
{
    juce::File dir;

    explicit ScopedTempDir(const juce::String& prefix)
    {
        dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                  .getChildFile(prefix + "_" + juce::Uuid().toString());
        dir.createDirectory();
    }

    ~ScopedTempDir()
    {
        dir.deleteRecursively();
    }
};

juce::File findDefaultGmSoundFont()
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

bool readWavFile(const juce::File& file, juce::AudioBuffer<float>& outBuffer, double& outSampleRate)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(file));
    if (!reader || reader->lengthInSamples <= 0)
        return false;

    outSampleRate = reader->sampleRate;
    outBuffer.setSize(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    return reader->read(&outBuffer, 0, static_cast<int>(reader->lengthInSamples), 0, true, true);
}

juce::AudioBuffer<float> makeSineWav(int numChannels, int numSamples, double freqHz, double sr, float amp)
{
    juce::AudioBuffer<float> buf(numChannels, numSamples);
    const double inc = juce::MathConstants<double>::twoPi * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = static_cast<float>(std::sin(inc * static_cast<double>(i))) * amp;
        for (int ch = 0; ch < numChannels; ++ch)
            buf.setSample(ch, i, v);
    }
    return buf;
}

bool writeMidiFileToDisk(const juce::MidiFile& midi, const juce::File& file)
{
    file.deleteFile();
    file.getParentDirectory().createDirectory();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    if (!out || !out->openedOk())
        return false;
    return midi.writeTo(*out);
}

// Mirrors MainComponent::onProjectLoaded + syncTrackAudioFromProjectState cleanly in headless mode
void applyProjectStateCleanReloadToEngine(AppState& appState,
                                          mmg::AudioEngine& engine,
                                          const juce::File& projectFile)
{
    engine.resetAllTracksToCleanState();
    engine.getAudioTrackEngine().clearAllTracks();

    auto& ps = appState.getProjectState();
    const int loadedBpm = juce::jlimit(40, 240, appState.getBPM());
    engine.setNativeBpm(static_cast<double>(loadedBpm));

    auto midi = ps.exportCompedMidiFile();
    engine.loadMidiData(midi, false);

    auto mixerNode = ps.getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;

            const int trackIndex = (int)child.getProperty(Project::IDs::index, 0);
            const int audioCh = child.hasProperty(Project::IDs::midiChannel)
                ? (int)child.getProperty(Project::IDs::midiChannel)
                : trackIndex;
            if (audioCh < 0)
                continue;

            while (engine.getNumTracks() <= audioCh)
                engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

            juce::String instId = child.getProperty(Project::IDs::instrumentId).toString().trim();
            if (instId.isEmpty())
            {
                if (audioCh == 9)
                    instId = "midi:drums";
                else if (child.hasProperty(Project::IDs::midiProgram))
                    instId = "gm_program:" + juce::String((int)child.getProperty(Project::IDs::midiProgram, 0));
                else
                    instId = "default_sine";
            }

            const bool isMpc = (instId == "mpc_pads");
            engine.setTrackMpcSampleOnly(audioCh, isMpc);

            if (isMpc)
            {
                engine.loadTrackInstrument(audioCh, "mpc_pads");
            }
            else if (instId.startsWithIgnoreCase("gm_program:") || instId.startsWithIgnoreCase("midi:"))
            {
                int explicitProgram = child.hasProperty(Project::IDs::midiProgram)
                    ? (int)child.getProperty(Project::IDs::midiProgram, -1)
                    : -1;
                bool isDrum = (audioCh == 9)
                    || instId.equalsIgnoreCase("midi:drums")
                    || instId.equalsIgnoreCase("gm_program:drums");
                if (instId.startsWithIgnoreCase("gm_program:"))
                {
                    const auto suffix = instId.substring(11).trim();
                    if (suffix.equalsIgnoreCase("drums"))
                        isDrum = true;
                    else if (suffix.isNotEmpty() && suffix.containsOnly("0123456789"))
                        explicitProgram = juce::jlimit(0, 127, suffix.getIntValue());
                }
                if (isDrum && explicitProgram < 0)
                    explicitProgram = 0;
                engine.restoreTrackGmInstrument(audioCh, explicitProgram, isDrum ? 128 : 0);
            }
            else if (instId.startsWithIgnoreCase("sample:"))
            {
                juce::File sf(instId.substring(7).trim());
                if (sf.existsAsFile())
                    engine.loadInstrument(audioCh, sf, sf.getFileNameWithoutExtension());
            }
            else
            {
                engine.loadTrackInstrument(audioCh, instId);
            }

            if (auto* tr = engine.getTrack(audioCh))
            {
                tr->setVolume((float)(double)child.getProperty(Project::IDs::volume, 0.8f));
                tr->setPan((float)(double)child.getProperty(Project::IDs::pan, 0.0f));
                tr->setMute((bool)child.getProperty(Project::IDs::mute, false));
                tr->setSolo((bool)child.getProperty(Project::IDs::solo, false));
            }
        }
    }

    juce::File masterAudio = appState.getGeneratedAudioFile();
    if (!masterAudio.existsAsFile())
    {
        auto genNode = ps.getState().getChildWithName(Project::IDs::GENERATION);
        if (genNode.isValid())
        {
            const juce::String audioPathProp = genNode.getProperty(Project::IDs::audioPath).toString().trim();
            if (audioPathProp.isNotEmpty())
            {
                masterAudio = juce::File::isAbsolutePath(audioPathProp)
                    ? juce::File(audioPathProp)
                    : projectFile.getParentDirectory().getChildFile(audioPathProp);
            }
        }
    }

    if (masterAudio.existsAsFile())
        engine.loadAudioFile(masterAudio);

    engine.setPreferLiveTracksMix(ps.getPreferLiveMix());
}

//==============================================================================
// Test 1: Save SongA.mmg -> Switch Song B -> Switch Song C -> Reload SongA.mmg
//==============================================================================
void testSaveSwitchTwiceReloadBitExactState()
{
    std::cout << "Running testSaveSwitchTwiceReloadBitExactState..." << std::endl;

    ScopedTempDir tmp("apollo_s10c_lifecycle");
    const juce::File songAMasterWav = tmp.dir.getChildFile("songA_master.wav");
    const juce::File songAMidiFile  = tmp.dir.getChildFile("songA.mid");
    const juce::File songAMmgFile   = tmp.dir.getChildFile("SongA.mmg");
    const juce::File songBSampleWav = tmp.dir.getChildFile("songB_oneshot.wav");
    const juce::File bounceBefore   = tmp.dir.getChildFile("songA_before.wav");
    const juce::File bounceAfter    = tmp.dir.getChildFile("songA_after.wav");

    // Create real Master WAV for Song A & one-shot WAV for Song B
    EXPECT(writeWavFile(songAMasterWav, makeSineWav(2, 44100 * 2, 220.0, 44100.0, 0.45f), 44100.0, 24));
    EXPECT(writeWavFile(songBSampleWav, makeSineWav(1, 44100 / 2, 330.0, 44100.0, 0.70f), 44100.0, 24));

    // Build Song A MIDI with:
    // - Track 0: GM Drums on ch 10 (0-based 9), NO explicit ProgramChange
    // - Track 1: Bass_Take_1 & Bass_Take_2 on ch 1 (0-based 0) with expressive PitchWheel + CC11 + CC74
    // - Track 2: Lead on ch 2 (0-based 1) with expressive PitchWheel + CC1 + CC65/CC5
    {
        juce::MidiFile mf;
        const int tpq = 480;
        mf.setTicksPerQuarterNote(tpq);

        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        tempoTrack.updateMatchedPairs();
        mf.addTrack(tempoTrack);

        // Drums (ch 10 = 1-based 10, 0-based 9) - NO ProgramChange!
        juce::MidiMessageSequence drumSeq;
        drumSeq.addEvent(juce::MidiMessage::textMetaEvent(3, "Drums"), 0.0);
        for (int beat = 0; beat < 4; ++beat)
        {
            const double t = beat * tpq;
            drumSeq.addEvent(juce::MidiMessage::noteOn(10, 36, (juce::uint8)108), t);
            drumSeq.addEvent(juce::MidiMessage::noteOff(10, 36), t + tpq * 0.4);
            drumSeq.addEvent(juce::MidiMessage::noteOn(10, 42, (juce::uint8)82), t + tpq * 0.5);
            drumSeq.addEvent(juce::MidiMessage::noteOff(10, 42), t + tpq * 0.8);
        }
        drumSeq.updateMatchedPairs();
        mf.addTrack(drumSeq);

        // Bass_Take_1 (ch 1)
        juce::MidiMessageSequence bassT1;
        bassT1.addEvent(juce::MidiMessage::textMetaEvent(3, "Bass_Take_1"), 0.0);
        bassT1.addEvent(juce::MidiMessage::programChange(1, 38), 0.0);
        bassT1.addEvent(juce::MidiMessage::controllerEvent(1, 11, 110), 0.0);
        bassT1.addEvent(juce::MidiMessage::controllerEvent(1, 74, 88), 0.0);
        bassT1.addEvent(juce::MidiMessage::pitchWheel(1, 9200), tpq * 0.5);
        bassT1.addEvent(juce::MidiMessage::pitchWheel(1, 8192), tpq * 1.5);
        bassT1.addEvent(juce::MidiMessage::noteOn(1, 36, (juce::uint8)104), 0.0);
        bassT1.addEvent(juce::MidiMessage::noteOff(1, 36), tpq * 1.8);
        bassT1.addEvent(juce::MidiMessage::noteOn(1, 41, (juce::uint8)100), tpq * 2.0);
        bassT1.addEvent(juce::MidiMessage::noteOff(1, 41), tpq * 3.8);
        bassT1.updateMatchedPairs();
        mf.addTrack(bassT1);

        // Bass_Take_2 (ch 1) - distinct notes so switching takes changes audio!
        juce::MidiMessageSequence bassT2;
        bassT2.addEvent(juce::MidiMessage::textMetaEvent(3, "Bass_Take_2"), 0.0);
        bassT2.addEvent(juce::MidiMessage::programChange(1, 38), 0.0);
        bassT2.addEvent(juce::MidiMessage::noteOn(1, 43, (juce::uint8)112), 0.0);
        bassT2.addEvent(juce::MidiMessage::noteOff(1, 43), tpq * 1.8);
        bassT2.addEvent(juce::MidiMessage::noteOn(1, 48, (juce::uint8)108), tpq * 2.0);
        bassT2.addEvent(juce::MidiMessage::noteOff(1, 48), tpq * 3.8);
        bassT2.updateMatchedPairs();
        mf.addTrack(bassT2);

        // Lead (ch 2) with expressive CCs & pitchwheel
        juce::MidiMessageSequence leadSeq;
        leadSeq.addEvent(juce::MidiMessage::textMetaEvent(3, "Lead"), 0.0);
        leadSeq.addEvent(juce::MidiMessage::programChange(2, 80), 0.0);
        leadSeq.addEvent(juce::MidiMessage::controllerEvent(2, 1, 42), 0.0);
        leadSeq.addEvent(juce::MidiMessage::controllerEvent(2, 65, 127), 0.0);
        leadSeq.addEvent(juce::MidiMessage::controllerEvent(2, 5, 36), 0.0);
        leadSeq.addEvent(juce::MidiMessage::pitchWheel(2, 10240), tpq * 1.0);
        leadSeq.addEvent(juce::MidiMessage::pitchWheel(2, 8192), tpq * 2.5);
        leadSeq.addEvent(juce::MidiMessage::noteOn(2, 67, (juce::uint8)96), tpq * 0.25);
        leadSeq.addEvent(juce::MidiMessage::noteOff(2, 67), tpq * 1.75);
        leadSeq.addEvent(juce::MidiMessage::noteOn(2, 72, (juce::uint8)100), tpq * 2.0);
        leadSeq.addEvent(juce::MidiMessage::noteOff(2, 72), tpq * 3.75);
        leadSeq.updateMatchedPairs();
        mf.addTrack(leadSeq);

        EXPECT(writeMidiFileToDisk(mf, songAMidiFile));
    }

    AppState appState;
    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);

    auto& ps = appState.getProjectState();
    ps.importMidiFile(songAMidiFile);
    EXPECT(ps.hasAnyTakes());
    EXPECT(ps.getMidiEventsNode().getNumChildren() > 0);

    // Find track indices by name
    int drumsTrackIdx = -1;
    int bassTrackIdx = -1;
    int leadTrackIdx = -1;
    auto mixerNode = ps.getMixerNode();
    for (auto child : mixerNode)
    {
        if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
            continue;
        const int idx = (int)child.getProperty(Project::IDs::index, -1);
        const auto name = child.getProperty(Project::IDs::name).toString().toLowerCase();
        if (name.contains("drum"))
            drumsTrackIdx = idx;
        else if (name.contains("bass"))
            bassTrackIdx = idx;
        else if (name.contains("lead"))
            leadTrackIdx = idx;
    }

    EXPECT(drumsTrackIdx >= 0);
    EXPECT(bassTrackIdx >= 0);
    EXPECT(leadTrackIdx >= 0);
    EXPECT(ps.getTakeCountForTrack(bassTrackIdx) == 2);

    // Select Take 2 and rate it Liked (+1)
    EXPECT(ps.switchTrackToTake(bassTrackIdx, 2));
    ps.setTakeRatingForTrack(bassTrackIdx, 2, 1);

    // Assign Song A instruments & custom Vol/Pan/Mute
    auto drumsNode = ps.getTrackNode(drumsTrackIdx);
    drumsNode.setProperty(Project::IDs::instrumentId, "midi:drums", nullptr);
    drumsNode.setProperty(Project::IDs::volume, 0.85, nullptr);
    drumsNode.setProperty(Project::IDs::pan, 0.0, nullptr);
    drumsNode.setProperty(Project::IDs::mute, false, nullptr);
    drumsNode.setProperty(Project::IDs::solo, false, nullptr);

    auto bassNode = ps.getTrackNode(bassTrackIdx);
    bassNode.setProperty(Project::IDs::instrumentId, "analog:moog_sub_bass", nullptr);
    bassNode.setProperty(Project::IDs::volume, 0.72, nullptr);
    bassNode.setProperty(Project::IDs::pan, -0.25, nullptr);
    bassNode.setProperty(Project::IDs::mute, false, nullptr);
    bassNode.setProperty(Project::IDs::solo, false, nullptr);

    auto leadNode = ps.getTrackNode(leadTrackIdx);
    leadNode.setProperty(Project::IDs::instrumentId, "analog:gfunk_whine_lead", nullptr);
    leadNode.setProperty(Project::IDs::volume, 0.68, nullptr);
    leadNode.setProperty(Project::IDs::pan, 0.30, nullptr);
    leadNode.setProperty(Project::IDs::mute, false, nullptr);
    leadNode.setProperty(Project::IDs::solo, false, nullptr);

    appState.setBPM(120);
    appState.setGeneratedFiles(songAMidiFile, songAMasterWav);
    ps.setPreferLiveMix(true);

    // Apply Song A into AudioEngine & render Live Mix bounce BEFORE save
    applyProjectStateCleanReloadToEngine(appState, engine, songAMmgFile);
    EXPECT(engine.hasAudioFileLoaded());
    EXPECT(engine.isPreferLiveTracksMix());
    EXPECT(engine.renderToWavFile(bounceBefore, 44100.0, 24));

    // Save SongA.mmg and verify in-memory paths are NOT mutated to relative!
    EXPECT(appState.saveProjectAs(songAMmgFile));
    EXPECT(songAMmgFile.existsAsFile());
    EXPECT(appState.getGeneratedMidiFile().getFullPathName() == songAMidiFile.getFullPathName());
    EXPECT(appState.getGeneratedAudioFile().getFullPathName() == songAMasterWav.getFullPathName());
    {
        auto genNode = ps.getState().getChildWithName(Project::IDs::GENERATION);
        EXPECT(genNode.isValid());
        EXPECT(juce::File::isAbsolutePath(genNode.getProperty(Project::IDs::midiPath).toString()));
        EXPECT(juce::File::isAbsolutePath(genNode.getProperty(Project::IDs::audioPath).toString()));
    }

    // Switch #1 -> Song B: heavily mutate channels 0..9 with sample:*, mpcSampleOnly, solo=true on ch 5!
    while (engine.getNumTracks() < 16)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    engine.loadInstrument(0, songBSampleWav, "SongBOneShot0");
    engine.loadInstrument(1, songBSampleWav, "SongBOneShot1");
    engine.setTrackMpcSampleOnly(2, true);
    engine.setTrackMpcSampleOnly(9, true);
    if (auto* t0 = engine.getTrack(0)) { t0->setVolume(0.22f); t0->setPan(0.90f); t0->setMute(true); }
    if (auto* t1 = engine.getTrack(1)) { t1->setVolume(0.31f); t1->setPan(-0.85f); t1->setMute(true); }
    if (auto* t5 = engine.getTrack(5)) { t5->setSolo(true); t5->setVolume(0.99f); }
    if (auto* t7 = engine.getTrack(7)) { t7->setMute(true); t7->setPan(0.75f); }
    engine.setPreferLiveTracksMix(false);
    EXPECT(engine.isTrackSolo(5));
    EXPECT(engine.isTrackMpcSampleOnly(9));

    // Switch #2 -> Song C: mutate pans/mutes/synths/solo across channels again!
    engine.loadTrackInstrument(0, "analog:warm_analog_pad");
    engine.loadTrackInstrument(1, "analog:poly_synth_brass");
    engine.loadTrackInstrument(3, "analog:classic_saw_lead");
    if (auto* t0 = engine.getTrack(0)) { t0->setPan(-0.77f); t0->setMute(true); }
    if (auto* t2 = engine.getTrack(2)) { t2->setMute(true); t2->setVolume(0.15f); }
    if (auto* t6 = engine.getTrack(6)) { t6->setSolo(true); }
    engine.setPreferLiveTracksMix(false);
    EXPECT(engine.isTrackSolo(6));

    // Reload SongA.mmg cleanly!
    EXPECT(appState.loadProject(songAMmgFile));
    applyProjectStateCleanReloadToEngine(appState, engine, songAMmgFile);

    // Verify Master WAV restored + preferLiveMix preserved!
    EXPECT(engine.hasAudioFileLoaded());
    EXPECT(engine.isPreferLiveTracksMix());

    // Verify ALL 16 channels 0..15 have exact state & zero Song B / Song C leakage!
    const bool hasGmSf2 = findDefaultGmSoundFont().existsAsFile();
    for (int ch = 0; ch < 16; ++ch)
    {
        auto* tr = engine.getTrack(ch);
        EXPECT(tr != nullptr);
        if (!tr)
            continue;

        EXPECT(!engine.isTrackSolo(ch));
        EXPECT(!engine.isTrackMpcSampleOnly(ch));
        EXPECT(!tr->isUsingSingleSample());

        if (ch == 0)
        {
            EXPECT(tr->isUsingApolloAnalog());
            EXPECT(tr->getInstrumentId() == "analog:moog_sub_bass");
            EXPECT_NEAR(engine.getTrackVolume(ch), 0.72f, 1e-4f);
            EXPECT_NEAR(engine.getTrackPan(ch), -0.25f, 1e-4f);
            EXPECT(!engine.isTrackMute(ch));
        }
        else if (ch == 1)
        {
            EXPECT(tr->isUsingApolloAnalog());
            EXPECT(tr->getInstrumentId() == "analog:gfunk_whine_lead");
            EXPECT_NEAR(engine.getTrackVolume(ch), 0.68f, 1e-4f);
            EXPECT_NEAR(engine.getTrackPan(ch), 0.30f, 1e-4f);
            EXPECT(!engine.isTrackMute(ch));
        }
        else if (ch == 9)
        {
            if (hasGmSf2)
                EXPECT(tr->isUsingSF2());
            EXPECT_NEAR(engine.getTrackVolume(ch), 0.85f, 1e-4f);
            EXPECT_NEAR(engine.getTrackPan(ch), 0.0f, 1e-4f);
            EXPECT(!engine.isTrackMute(ch));
        }
        else
        {
            EXPECT(!tr->isUsingApolloAnalog());
            EXPECT(!tr->isUsingHostedPlugin());
            EXPECT_NEAR(engine.getTrackVolume(ch), 0.80f, 1e-4f);
            EXPECT_NEAR(engine.getTrackPan(ch), 0.0f, 1e-4f);
            EXPECT(!engine.isTrackMute(ch));
        }
    }

    // Verify <TAKES> and <MIDI_EVENTS> survived .mmg save/load round-trip
    EXPECT(ps.hasAnyTakes());
    EXPECT(ps.getTakeCountForTrack(bassTrackIdx) == 2);
    EXPECT(ps.getActiveTakeNumberForTrack(bassTrackIdx) == 2);
    EXPECT(ps.getTakeRatingForTrack(bassTrackIdx, 2) == 1);
    EXPECT(ps.getMidiEventsNode().getNumChildren() > 0);

    // Bounce Song A Live Mix AFTER Song B -> Song C -> Reload SongA.mmg and compare bit-level PCM!
    EXPECT(engine.renderToWavFile(bounceAfter, 44100.0, 24));

    juce::AudioBuffer<float> bufBefore, bufAfter;
    double srBefore = 0.0, srAfter = 0.0;
    EXPECT(readWavFile(bounceBefore, bufBefore, srBefore));
    EXPECT(readWavFile(bounceAfter, bufAfter, srAfter));
    EXPECT_NEAR(srBefore, srAfter, 0.1);
    EXPECT(bufBefore.getNumChannels() == bufAfter.getNumChannels());
    EXPECT(bufBefore.getNumSamples() == bufAfter.getNumSamples());

    const int nCh = juce::jmin(bufBefore.getNumChannels(), bufAfter.getNumChannels());
    const int nSamples = juce::jmin(bufBefore.getNumSamples(), bufAfter.getNumSamples());
    double dot = 0.0;
    double normA = 0.0;
    double normB = 0.0;
    for (int ch = 0; ch < nCh; ++ch)
    {
        const float* a = bufBefore.getReadPointer(ch);
        const float* b = bufAfter.getReadPointer(ch);
        for (int i = 0; i < nSamples; ++i)
        {
            const double va = static_cast<double>(a[i]);
            const double vb = static_cast<double>(b[i]);
            dot += va * vb;
            normA += va * va;
            normB += vb * vb;
        }
    }

    const double rmsBefore = std::sqrt(normA / static_cast<double>(juce::jmax(1, nCh * nSamples)));
    const double rmsAfter  = std::sqrt(normB / static_cast<double>(juce::jmax(1, nCh * nSamples)));
    const double correlation = (normA > 0.0 && normB > 0.0)
        ? (dot / std::sqrt(normA * normB))
        : 0.0;
    const double rmsDeltaDb = (rmsBefore > 1e-9 && rmsAfter > 1e-9)
        ? std::abs(20.0 * std::log10(rmsAfter / rmsBefore))
        : 999.0;

    std::cout << "  Song A reload correlation=" << correlation
              << ", rmsBefore=" << rmsBefore
              << ", rmsAfter=" << rmsAfter
              << ", rmsDeltaDb=" << rmsDeltaDb << " dB" << std::endl;

    EXPECT(rmsBefore > 0.005);
    EXPECT(correlation > 0.999);
    EXPECT(rmsDeltaDb < 0.05);
}

//==============================================================================
// Test 2: No Single-Shot Sample Clobber on Polyphonic Melodic/Chord Tracks
//==============================================================================
void testNoSingleShotSampleClobberOnMelodicTracks()
{
    std::cout << "Running testNoSingleShotSampleClobberOnMelodicTracks..." << std::endl;

    const juce::String wavPath = "C:/samples/rhodes_oneshot_C4.wav";
    const juce::String sampleId = "sample:C:/samples/rhodes_oneshot_C4.wav";

    // Must REFUSE single-shot WAV clobbering on all melodic/chord GM tracks
    const char* melodicRoles[] = { "Bass", "Keys", "Synth", "Pad", "Lead", "Guitar", "Strings", "Brass" };
    for (const char* role : melodicRoles)
    {
        EXPECT(!MainComponent::shouldAllowGeneratedAutoBindAsset(role, role, "gm_program:4", false, wavPath));
        EXPECT(!MainComponent::shouldAllowGeneratedAutoBindAsset(role, role, "gm_program:4", false, sampleId));
        EXPECT(!MainComponent::shouldAllowGeneratedAutoBindAsset(role, role, "default_sine", false, wavPath));
    }

    // Must ALLOW verified multi-sample definitions & built-in synths
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Keys", "keys", "gm_program:4", false, "C:/kits/RhodesMk1.sfz"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Keys", "keys", "gm_program:4", false, "sfz:C:/kits/RhodesMk1.sfz"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Bass", "bass", "gm_program:38", false, "C:/kits/SubBass.sf2"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Bass", "bass", "gm_program:38", false, "sf2:C:/kits/SubBass.sf2"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Synth", "synth", "gm_program:80", false, "C:/expansions/Lead.xpm"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Lead", "lead", "gm_program:80", false, "analog:gfunk_whine_lead"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Bass", "bass", "gm_program:38", false, "analog:moog_sub_bass"));
    EXPECT(MainComponent::shouldAllowGeneratedAutoBindAsset("Keys", "keys", "gm_program:4", false, "vst3:example_piano"));
}

//==============================================================================
// Test 3: SFZ Sample-Rate Tuning (44.1 kHz WAV @ 48 kHz) & 4-Voice Headroom
//==============================================================================
void testSfzSampleRateTuningAndHeadroom()
{
    std::cout << "Running testSfzSampleRateTuningAndHeadroom..." << std::endl;

    ScopedTempDir tmp("apollo_s10c_sfz");
    const double sourceSr = 44100.0;
    const double targetSr = 48000.0;
    const double expectedHz = 440.0;

    const juce::File wavFile = tmp.dir.getChildFile("a4_44100.wav");
    const juce::File sfzFile = tmp.dir.getChildFile("test_a4.sfz");

    // 1.2 second 440 Hz sine at 44.1 kHz (-3 dBFS peak = 0.707f)
    EXPECT(writeWavFile(wavFile, makeSineWav(2, static_cast<int>(sourceSr * 1.2), expectedHz, sourceSr, 0.707f), sourceSr, 24));

    const juce::String sfzContent =
        "<group>\n"
        "ampeg_attack=0.001\n"
        "ampeg_release=0.05\n"
        "<region>\n"
        "sample=a4_44100.wav\n"
        "lokey=0\n"
        "hikey=127\n"
        "pitch_keycenter=69\n";
    EXPECT(sfzFile.replaceWithText(sfzContent));

    mmg::SFZInstrument sfz;
    EXPECT(sfz.loadFromFile(sfzFile));
    EXPECT(sfz.isLoaded());
    EXPECT(sfz.getNumRegions() == 1);

    sfz.setSampleRate(targetSr);

    // 1) Measure rendered fundamental frequency of A4 (MIDI 69) at 48 kHz
    const int renderSamples = static_cast<int>(targetSr * 0.5); // 24000 samples
    juce::AudioBuffer<float> monoCheckBuf(2, renderSamples);
    monoCheckBuf.clear();
    sfz.noteOn(69, 0.90f);
    sfz.renderNextBlock(monoCheckBuf, 0, renderSamples);
    sfz.allNotesOff();

    const float* ch0 = monoCheckBuf.getReadPointer(0);
    const int skipStart = static_cast<int>(targetSr * 0.03); // Skip initial 30 ms attack
    const int skipEnd = renderSamples - 512;
    std::vector<double> crossings;
    for (int i = skipStart; i < skipEnd; ++i)
    {
        if (ch0[i - 1] <= 0.0f && ch0[i] > 0.0f)
        {
            const double frac = static_cast<double>(-ch0[i - 1])
                / static_cast<double>(ch0[i] - ch0[i - 1]);
            crossings.push_back(static_cast<double>(i - 1) + frac);
        }
    }

    EXPECT(crossings.size() > 50);
    double measuredHz = 0.0;
    if (crossings.size() >= 2)
    {
        const double totalSamples = crossings.back() - crossings.front();
        const double totalCycles = static_cast<double>(crossings.size() - 1);
        measuredHz = targetSr * totalCycles / totalSamples;
    }

    std::cout << "  SFZ measured fundamental @ 48 kHz = " << measuredHz << " Hz (expected 440.0 Hz)" << std::endl;
    EXPECT_NEAR(measuredHz, expectedHz, 2.0);

    // 2) Verify 4-voice chord headroom at strong musical velocity (MIDI ~100 = 0.78f) stays < 0.95f linear
    //    (old +21.54 dB SFZ gain bug would explode to > 12.0f linear here!)
    juce::AudioBuffer<float> chordBuf(2, 4096);
    chordBuf.clear();
    sfz.noteOn(60, 0.78f);
    sfz.noteOn(64, 0.78f);
    sfz.noteOn(67, 0.78f);
    sfz.noteOn(72, 0.78f);
    sfz.renderNextBlock(chordBuf, 0, 4096);
    sfz.allNotesOff();

    float peak = 0.0f;
    double sumSq = 0.0;
    bool allFinite = true;
    for (int ch = 0; ch < 2; ++ch)
    {
        const float* p = chordBuf.getReadPointer(ch);
        for (int i = 0; i < 4096; ++i)
        {
            if (!std::isfinite(p[i]))
                allFinite = false;
            peak = juce::jmax(peak, std::abs(p[i]));
            sumSq += static_cast<double>(p[i]) * static_cast<double>(p[i]);
        }
    }
    const double chordRms = std::sqrt(sumSq / (2.0 * 4096.0));
    std::cout << "  SFZ 4-voice chord peak=" << peak << ", rms=" << chordRms << std::endl;
    EXPECT(allFinite);
    EXPECT(chordRms > 0.05);
    EXPECT(peak < 0.95f);
}

//==============================================================================
// Test 4: SF2 No Dropped Note-Offs Under Contention + Polyphonic Chord Portamento
//==============================================================================
void testSf2NoDroppedNoteOffAndPolyphonicChordPortamento()
{
    std::cout << "Running testSf2NoDroppedNoteOffAndPolyphonicChordPortamento..." << std::endl;

    const juce::File sf2File = findDefaultGmSoundFont();
    EXPECT(sf2File.existsAsFile());
    if (!sf2File.existsAsFile())
        return;

    mmg::SF2Instrument sf2;
    EXPECT(sf2.load(sf2File));
    EXPECT(sf2.isLoaded());
    sf2.prepareToPlay(44100.0, 512);
    sf2.setActivePreset(0);

    // Enable portamento (CC65=127, CC5=60)
    sf2.handleMidiControlChange(65, 127);
    sf2.handleMidiControlChange(5, 60);

    // Hammer preset queries concurrently from another thread while driving audio
    std::atomic<bool> stopQueryThread { false };
    std::atomic<int> queryIterations { 0 };
    std::thread queryThread([&]() {
        while (!stopQueryThread.load(std::memory_order_acquire))
        {
            const int n = sf2.getNumPresets();
            if (n > 0)
            {
                auto info = sf2.getPresetInfo(0);
                juce::ignoreUnused(info);
            }
            auto all = sf2.getAllPresets();
            const int idx = sf2.findPreset(0, 0);
            auto path = sf2.getFilePath();
            juce::ignoreUnused(all, idx, path);
            queryIterations.fetch_add(1, std::memory_order_relaxed);
        }
    });

    juce::AudioBuffer<float> block(2, 512);

    // First play a single note so lastMonoNote is initialized, then play a 4-note chord
    sf2.noteOn(55, 0.8f);
    block.clear();
    sf2.renderNextBlock(block, 0, 512);
    sf2.noteOff(55);
    block.clear();
    sf2.renderNextBlock(block, 0, 512);

    const int chordNotes[4] = { 60, 64, 67, 72 };
    for (int n : chordNotes)
        sf2.noteOn(n, 0.85f);

    for (int b = 0; b < 8; ++b)
    {
        block.clear();
        sf2.renderNextBlock(block, 0, 512);
        EXPECT_NEAR(sf2.getCurrentPortamentoOffsetSemitones(), 0.0f, 1e-5f);
    }
    EXPECT(sf2.getHeldNoteCount() == 4);

    // Release all 4 notes under active concurrent preset-query contention
    for (int n : chordNotes)
        sf2.noteOff(n);

    for (int b = 0; b < 4; ++b)
    {
        block.clear();
        sf2.renderNextBlock(block, 0, 512);
    }

    stopQueryThread.store(true, std::memory_order_release);
    queryThread.join();

    std::cout << "  SF2 concurrent query iterations=" << queryIterations.load()
              << ", heldNoteCount after release=" << sf2.getHeldNoteCount()
              << ", portamentoOffset=" << sf2.getCurrentPortamentoOffsetSemitones() << std::endl;

    EXPECT(queryIterations.load() > 0);
    EXPECT(sf2.getHeldNoteCount() == 0);
    EXPECT_NEAR(sf2.getCurrentPortamentoOffsetSemitones(), 0.0f, 1e-5f);
}

//==============================================================================
// Test 5: MIDI Channel Allocation Always Skips GM Drum Channel 9
//==============================================================================
void testMidiChannelAllocationSkipsDrumChannel9()
{
    std::cout << "Running testMidiChannelAllocationSkipsDrumChannel9..." << std::endl;

    Project::ProjectState ps;
    ps.newProject();
    ps.clearNotes();

    // Remove default extra tracks down to the minimum 1 track cleanly (removeTrack guards totalTracks <= 1)
    while (ps.getMixerNode().getNumChildren() > 1)
    {
        if (!ps.removeTrack(ps.getMixerNode().getNumChildren() - 1))
            break;
    }

    // Rename the single remaining track to a melodic synth on channel 0
    if (auto firstTrack = ps.getTrackNode(0); firstTrack.isValid())
    {
        firstTrack.setProperty(Project::IDs::name, "Melodic Lead 0", nullptr);
        firstTrack.setProperty(Project::IDs::midiChannel, 0, nullptr);
    }

    for (int i = 0; i < 12; ++i)
    {
        auto tr = ps.addMidiTrack("Melodic Synth " + juce::String(i + 1), "default_sine");
        EXPECT(tr.isValid());
        const int assignedCh = (int)tr.getProperty(Project::IDs::midiChannel, -1);
        EXPECT(assignedCh >= 0 && assignedCh <= 15);
        EXPECT(assignedCh != 9);
        const int trackIdx = (int)tr.getProperty(Project::IDs::index, i + 1);
        ps.addNote(60 + (i % 12), i * 0.5, 0.4, 96, trackIdx);
    }

    // Export MIDI and confirm ZERO melodic events ever land on 1-based channel 10 (0-based 9)!
    auto exported = ps.exportToMidiFile();
    int noteOnCount = 0;
    for (int t = 0; t < exported.getNumTracks(); ++t)
    {
        const auto* seq = exported.getTrack(t);
        if (!seq)
            continue;
        for (int e = 0; e < seq->getNumEvents(); ++e)
        {
            const auto& msg = seq->getEventPointer(e)->message;
            if (msg.isNoteOn())
            {
                ++noteOnCount;
                EXPECT(msg.getChannel() != 10);
            }
        }
    }
    EXPECT(noteOnCount == 12);

    // Explicit Drum track MUST still receive GM drum channel 9
    auto drumTrack = ps.addMidiTrack("Drums", "midi:drums");
    EXPECT(drumTrack.isValid());
    EXPECT((int)drumTrack.getProperty(Project::IDs::midiChannel, -1) == 9);
}

//==============================================================================
// Test 6: Live Mix Master Bus Lookahead Limiter + Ethiopian Program Remap
//==============================================================================
void testLiveMixMasterBusLimiterAndEthiopianProgramRemap()
{
    std::cout << "Running testLiveMixMasterBusLimiterAndEthiopianProgramRemap..." << std::endl;

    // 1) LookaheadBrickwallLimiter under +6 dBFS (peak 2.0f linear) multi-track bus sum
    mmg::AudioEngine::LookaheadBrickwallLimiter limiter;
    const double sr = 44100.0;
    const int blockSize = 512;
    limiter.prepare(sr, blockSize);
    EXPECT(limiter.getLookaheadSamples() > 0);

    float maxAbsPeak = 0.0f;
    float maxSampleDelta = 0.0f;
    float steadyMaxSampleDelta = 0.0f;
    bool allFinite = true;
    float prevL = 0.0f;
    const double freq = 1000.0;
    const double inc = juce::MathConstants<double>::twoPi * freq / sr;

    int sampleIdx = 0;
    for (int b = 0; b < 24; ++b)
    {
        juce::AudioBuffer<float> buf(2, blockSize);
        for (int i = 0; i < blockSize; ++i, ++sampleIdx)
        {
            // +6 dBFS hot signal (peak = 2.0f linear)
            const float s = static_cast<float>(std::sin(inc * static_cast<double>(sampleIdx))) * 2.0f;
            buf.setSample(0, i, s);
            buf.setSample(1, i, s * 0.95f);
        }

        limiter.processBlock(buf, 0, blockSize);

        for (int i = 0; i < blockSize; ++i)
        {
            const float l = buf.getSample(0, i);
            const float r = buf.getSample(1, i);
            if (!std::isfinite(l) || !std::isfinite(r))
                allFinite = false;
            maxAbsPeak = juce::jmax(maxAbsPeak, juce::jmax(std::abs(l), std::abs(r)));
            if (b > 0 || i > 0)
            {
                const float delta = std::abs(l - prevL);
                maxSampleDelta = juce::jmax(maxSampleDelta, delta);
                if (b >= 1)
                    steadyMaxSampleDelta = juce::jmax(steadyMaxSampleDelta, delta);
            }
            prevL = l;
        }
    }

    // Input +6 dBFS 1 kHz sine has natural peak slope 2.0 * 2*pi*1000/44100 ~= 0.285 at sample 0
    // before the 1.5 ms lookahead ramp settles; in steady state (b >= 1), slope is <= 0.90 * 0.142 ~= 0.128.
    std::cout << "  Limiter +6 dBFS truePeak=" << maxAbsPeak
              << ", maxSampleDelta=" << maxSampleDelta
              << ", steadyMaxSampleDelta=" << steadyMaxSampleDelta << std::endl;
    EXPECT(allFinite);
    EXPECT(maxAbsPeak <= 0.90f);
    EXPECT(maxAbsPeak >= 0.70f);
    EXPECT(maxSampleDelta <= 0.30f);
    EXPECT(steadyMaxSampleDelta < 0.15f);

    // 2) Ethiopian non-GM program remap (110..113 -> {46, 40, 73, 32}; drum bank 128 untouched)
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(110, 0) == 46); // Krar -> Orchestral Harp
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(111, 0) == 40); // Masinko -> Violin
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(112, 0) == 73); // Washint -> Flute
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(113, 0) == 32); // Begena -> Acoustic Bass

    // Non-Ethiopian melodic programs remain untouched
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(0, 0) == 0);
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(38, 0) == 38);
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(109, 0) == 109);
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(114, 0) == 114);

    // GM Drum bank 128 remains completely untouched
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(110, 128) == 110);
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(111, 128) == 111);
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(112, 128) == 112);
    EXPECT(mmg::AudioEngine::remapNonGmEthiopianProgram(113, 128) == 113);
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    testSaveSwitchTwiceReloadBitExactState();
    testNoSingleShotSampleClobberOnMelodicTracks();
    testSfzSampleRateTuningAndHeadroom();
    testSf2NoDroppedNoteOffAndPolyphonicChordPortamento();
    testMidiChannelAllocationSkipsDrumChannel9();
    testLiveMixMasterBusLimiterAndEthiopianProgramRemap();

    if (gFailures == 0)
    {
        std::cout << "[PASS] All 6 Slice 10C ProjectLifecycleAndLiveMixTests passed!" << std::endl;
        return 0;
    }

    std::cerr << "[FAIL] ProjectLifecycleAndLiveMixTests failed with " << gFailures << " error(s)." << std::endl;
    return 1;
}
