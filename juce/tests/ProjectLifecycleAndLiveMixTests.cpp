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
#include "Audio/ApolloAnalogSynth.h"
#include "Audio/AudioEngine.h"
#include "Audio/ExpansionInstrumentLoader.h"
#include "Audio/InstrumentCatalog.h"
#include "Audio/SF2Instrument.h"
#include "Audio/SFZInstrument.h"
#include "Communication/Messages.h"
#include "MainComponent.h"
#include "Project/ProjectState.h"
#include "UI/ApolloSynthInspector.h"
#include "UI/AudioStemInspector.h"
#include "UI/TrackList/TrackHeaderComponent.h"

#include <algorithm>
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
                if (mmg::ApolloAnalogSynth::isApolloStudioSynthId(instId))
                {
                    if (ps.hasAnyTrackSynthMacros(trackIndex))
                    {
                        for (int m = 0; m < mmg::ApolloAnalogSynth::kNumMacros; ++m)
                            if (ps.hasTrackSynthMacro(trackIndex, m))
                                engine.setTrackSynthMacro(audioCh, m, ps.getTrackSynthMacro(trackIndex, m, 0.5f));
                    }
                    const juce::String deepJson = ps.getTrackSynthDeepParamsJson(trackIndex);
                    if (deepJson.isNotEmpty())
                        engine.applyTrackSynthDeepParamsJson(audioCh, deepJson);
                }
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

//==============================================================================
// Slice 10D-1 Two-Party Perceptual Probe Kit (~70 lines)
//==============================================================================
namespace PerceptualProbe
{
constexpr double kPi = 3.14159265358979323846;

juce::AudioBuffer<float> renderTrackNote(mmg::AudioEngine::Track& track,
                                         int midiNote,
                                         float velocity,
                                         double seconds,
                                         double sr = 44100.0,
                                         double noteOffAtSec = -1.0)
{
    const int totalSamples = juce::jmax(512, static_cast<int>(std::round(seconds * sr)));
    const int noteOffSample = (noteOffAtSec >= 0.0) ? static_cast<int>(std::round(noteOffAtSec * sr)) : -1;
    juce::AudioBuffer<float> out(2, totalSamples);
    out.clear();
    track.noteOn(midiNote, velocity);
    bool sentOff = false;
    for (int pos = 0; pos < totalSamples; pos += 512)
    {
        const int n = juce::jmin(512, totalSamples - pos);
        if (!sentOff && noteOffSample >= 0 && pos >= noteOffSample)
        {
            track.noteOff(midiNote);
            sentOff = true;
        }
        juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, n);
        track.renderNextBlock(slice, 0, n);
    }
    if (!sentOff)
        track.noteOff(midiNote);
    track.allNotesOff();
    return out;
}

std::vector<float> computeMagnitudeSpectrum(const juce::AudioBuffer<float>& buf,
                                            int startSample,
                                            int numSamples,
                                            int fftOrder = 15)
{
    const int fftSize = 1 << fftOrder;
    const int s0 = juce::jlimit(0, juce::jmax(0, buf.getNumSamples() - 1), startSample);
    const int n = juce::jmin(fftSize, juce::jmin(numSamples, buf.getNumSamples() - s0));
    std::vector<float> fftData(static_cast<size_t>(fftSize * 2), 0.0f);
    const float* l = buf.getReadPointer(0);
    const float* r = (buf.getNumChannels() > 1) ? buf.getReadPointer(1) : l;
    const double denom = static_cast<double>(juce::jmax(1, n - 1));
    for (int i = 0; i < n; ++i)
    {
        const float w = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * kPi * static_cast<double>(i) / denom));
        fftData[static_cast<size_t>(i)] = 0.5f * (l[s0 + i] + r[s0 + i]) * w;
    }
    juce::dsp::FFT fft(fftOrder);
    fft.performFrequencyOnlyForwardTransform(fftData.data(), true);
    return std::vector<float>(fftData.begin(), fftData.begin() + (fftSize / 2 + 1));
}

double measureFundamentalHz(const juce::AudioBuffer<float>& buf,
                            double sr,
                            int startSample,
                            int numSamples,
                            double minHz = 20.0,
                            double maxHz = 12000.0,
                            int fftOrder = 16)
{
    const auto mag = computeMagnitudeSpectrum(buf, startSample, numSamples, fftOrder);
    const int fftSize = 1 << fftOrder;
    const double binHz = sr / static_cast<double>(fftSize);
    const int loBin = juce::jlimit(1, static_cast<int>(mag.size()) - 2, static_cast<int>(std::floor(minHz / binHz)));
    const int hiBin = juce::jlimit(loBin, static_cast<int>(mag.size()) - 2, static_cast<int>(std::ceil(maxHz / binHz)));
    int bestBin = loBin;
    float bestMag = -1.0f;
    for (int b = loBin; b <= hiBin; ++b)
    {
        if (mag[static_cast<size_t>(b)] > bestMag)
        {
            bestMag = mag[static_cast<size_t>(b)];
            bestBin = b;
        }
    }
    if (bestMag <= 0.0f)
        return 0.0;
    const double mL = mag[static_cast<size_t>(bestBin - 1)];
    const double mC = mag[static_cast<size_t>(bestBin)];
    const double mR = mag[static_cast<size_t>(bestBin + 1)];
    const double d = mL - 2.0 * mC + mR;
    const double delta = (std::abs(d) > 1e-12) ? juce::jlimit(-0.5, 0.5, 0.5 * (mL - mR) / d) : 0.0;
    return (static_cast<double>(bestBin) + delta) * binHz;
}

double measureCentsError(double measuredHz, double refHz)
{
    return (measuredHz > 0.0 && refHz > 0.0) ? (1200.0 * std::log2(measuredHz / refHz)) : 9999.0;
}

double measureSpectralRichness(const juce::AudioBuffer<float>& buf,
                               double sr,
                               double f0Hz,
                               int startSample,
                               int numSamples)
{
    const int fftOrder = 15;
    const auto mag = computeMagnitudeSpectrum(buf, startSample, numSamples, fftOrder);
    const double binHz = sr / static_cast<double>(1 << fftOrder);
    double totalPower = 0.0;
    int peakBin = 1;
    float peakMag = -1.0f;
    for (int b = 1; b < static_cast<int>(mag.size()); ++b)
    {
        const double m = mag[static_cast<size_t>(b)];
        totalPower += m * m;
        if (m > peakMag) { peakMag = static_cast<float>(m); peakBin = b; }
    }
    if (totalPower <= 1e-24)
        return 0.0;
    const int centerBin = (f0Hz > 0.0) ? juce::jlimit(1, static_cast<int>(mag.size()) - 1, static_cast<int>(std::round(f0Hz / binHz))) : peakBin;
    double fundPower = 0.0;
    for (int b = juce::jmax(1, centerBin - 4); b <= juce::jmin(static_cast<int>(mag.size()) - 1, centerBin + 4); ++b)
        fundPower += static_cast<double>(mag[static_cast<size_t>(b)]) * static_cast<double>(mag[static_cast<size_t>(b)]);
    return juce::jlimit(0.0, 1.0, 1.0 - (fundPower / totalPower));
}

double measureBandEnergyFraction(const juce::AudioBuffer<float>& buf,
                                 double sr,
                                 double loHz,
                                 double hiHz,
                                 int startSample,
                                 int numSamples)
{
    const int fftOrder = 15;
    const auto mag = computeMagnitudeSpectrum(buf, startSample, numSamples, fftOrder);
    const double binHz = sr / static_cast<double>(1 << fftOrder);
    double totalPower = 0.0;
    double bandPower = 0.0;
    for (int b = 1; b < static_cast<int>(mag.size()); ++b)
    {
        const double p = static_cast<double>(mag[static_cast<size_t>(b)]) * static_cast<double>(mag[static_cast<size_t>(b)]);
        const double hz = static_cast<double>(b) * binHz;
        totalPower += p;
        if (hz >= loHz && hz <= hiHz)
            bandPower += p;
    }
    return (totalPower > 1e-24) ? (bandPower / totalPower) : 0.0;
}

double measurePeak(const juce::AudioBuffer<float>& buf, int startSample = 0, int numSamples = -1)
{
    const int s0 = juce::jlimit(0, buf.getNumSamples(), startSample);
    const int n = (numSamples < 0) ? (buf.getNumSamples() - s0) : juce::jmin(numSamples, buf.getNumSamples() - s0);
    float pk = 0.0f;
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int i = 0; i < n; ++i)
            pk = juce::jmax(pk, std::abs(p[s0 + i]));
    }
    return static_cast<double>(pk);
}

double measureRms(const juce::AudioBuffer<float>& buf, int startSample = 0, int numSamples = -1)
{
    const int s0 = juce::jlimit(0, buf.getNumSamples(), startSample);
    const int n = (numSamples < 0) ? (buf.getNumSamples() - s0) : juce::jmin(numSamples, buf.getNumSamples() - s0);
    if (n <= 0 || buf.getNumChannels() <= 0)
        return 0.0;
    double sumSq = 0.0;
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int i = 0; i < n; ++i)
            sumSq += static_cast<double>(p[s0 + i]) * static_cast<double>(p[s0 + i]);
    }
    return std::sqrt(sumSq / static_cast<double>(buf.getNumChannels() * n));
}

double measureCrestFactorDb(const juce::AudioBuffer<float>& buf, int startSample = 0, int numSamples = -1)
{
    const double rms = measureRms(buf, startSample, numSamples);
    const double pk = measurePeak(buf, startSample, numSamples);
    return (rms > 1e-12 && pk > 1e-12) ? (20.0 * std::log10(pk / rms)) : 0.0;
}

double measureCorrelation(const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b)
{
    const int nCh = juce::jmin(a.getNumChannels(), b.getNumChannels());
    const int n = juce::jmin(a.getNumSamples(), b.getNumSamples());
    double dot = 0.0, normA = 0.0, normB = 0.0;
    for (int ch = 0; ch < nCh; ++ch)
    {
        const float* pa = a.getReadPointer(ch);
        const float* pb = b.getReadPointer(ch);
        for (int i = 0; i < n; ++i)
        {
            const double va = pa[i], vb = pb[i];
            dot += va * vb;
            normA += va * va;
            normB += vb * vb;
        }
    }
    return (normA > 1e-24 && normB > 1e-24) ? (dot / std::sqrt(normA * normB)) : 0.0;
}

bool allFinite(const juce::AudioBuffer<float>& buf)
{
    for (int ch = 0; ch < buf.getNumChannels(); ++ch)
    {
        const float* p = buf.getReadPointer(ch);
        for (int i = 0; i < buf.getNumSamples(); ++i)
            if (!std::isfinite(p[i]))
                return false;
    }
    return true;
}

double measureSpectralCentroidHz(const juce::AudioBuffer<float>& buf,
                                 double sr,
                                 int startSample,
                                 int numSamples,
                                 int fftOrder = 15)
{
    const auto mag = computeMagnitudeSpectrum(buf, startSample, numSamples, fftOrder);
    const double binHz = sr / static_cast<double>(1 << fftOrder);
    double num = 0.0, den = 0.0;
    for (int b = 1; b < static_cast<int>(mag.size()); ++b)
    {
        const double p = static_cast<double>(mag[static_cast<size_t>(b)]) * static_cast<double>(mag[static_cast<size_t>(b)]);
        num += p * (static_cast<double>(b) * binHz);
        den += p;
    }
    return (den > 1e-24) ? (num / den) : 0.0;
}

double measureBandRmsDb(const juce::AudioBuffer<float>& buf,
                        double sr,
                        double loHz,
                        double hiHz,
                        int startSample,
                        int numSamples,
                        int fftOrder = 14)
{
    const auto mag = computeMagnitudeSpectrum(buf, startSample, numSamples, fftOrder);
    const double binHz = sr / static_cast<double>(1 << fftOrder);
    double sumSq = 0.0;
    for (int b = 1; b < static_cast<int>(mag.size()); ++b)
    {
        const double hz = static_cast<double>(b) * binHz;
        if (hz >= loHz && hz <= hiHz)
            sumSq += static_cast<double>(mag[static_cast<size_t>(b)]) * static_cast<double>(mag[static_cast<size_t>(b)]);
    }
    return 10.0 * std::log10(juce::jmax(sumSq, 1e-24));
}

double measureLrDiff(const juce::AudioBuffer<float>& buf, int startSample = 0, int numSamples = -1)
{
    if (buf.getNumChannels() < 2)
        return 0.0;
    const int s0 = juce::jlimit(0, buf.getNumSamples(), startSample);
    const int n = (numSamples < 0) ? (buf.getNumSamples() - s0) : juce::jmin(numSamples, buf.getNumSamples() - s0);
    if (n <= 0)
        return 0.0;
    const float* l = buf.getReadPointer(0);
    const float* r = buf.getReadPointer(1);
    double diffSq = 0.0, sumSq = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const double vl = l[s0 + i];
        const double vr = r[s0 + i];
        const double d = vl - vr;
        const double s = vl + vr;
        diffSq += d * d;
        sumSq += s * s;
    }
    return (sumSq > 1e-24) ? std::sqrt(diffSq / sumSq) : 0.0;
}

juce::AudioBuffer<float> renderTrackNoteWithRelease(mmg::AudioEngine::Track& track,
                                                    int note,
                                                    float velocity,
                                                    double holdSeconds,
                                                    double tailSeconds,
                                                    double sr)
{
    track.allNotesOff(false);
    juce::AudioBuffer<float> flush(2, 512);
    for (int b = 0; b < 6; ++b) { flush.clear(); track.renderNextBlock(flush, 0, 512); }

    const int holdSamples = static_cast<int>(holdSeconds * sr);
    const int totalSamples = holdSamples + static_cast<int>(tailSeconds * sr);
    juce::AudioBuffer<float> out(2, totalSamples);
    out.clear();

    track.noteOn(note, velocity, 0);
    bool released = false;
    for (int pos = 0; pos < totalSamples; pos += 512)
    {
        const int n = juce::jmin(512, totalSamples - pos);
        if (!released && pos >= holdSamples)
        {
            track.noteOff(note, 0);
            released = true;
        }
        juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, n);
        track.renderNextBlock(slice, 0, n);
    }
    track.allNotesOff(false);
    return out;
}
} // namespace PerceptualProbe

//==============================================================================
// Gate G0: Calibration & Determinism
//==============================================================================
void testG0CalibrationAndDeterminism()
{
    std::cout << "Running Gate G0 (Calibration & Determinism)..." << std::endl;
    constexpr double sr = 44100.0;

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    EXPECT(engine.loadTrackInstrument(0, "default_sine"));
    EXPECT(engine.isTrackUsingDefaultSynth(0));

    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    const auto sineBuf = PerceptualProbe::renderTrackNote(*tr, 60, 0.85f, 0.70, sr);
    const int s0 = static_cast<int>(0.10 * sr);
    const int len = static_cast<int>(0.50 * sr);
    const double sineRichness = PerceptualProbe::measureSpectralRichness(sineBuf, sr, 261.6256, s0, len);
    const double sineCrestDb = PerceptualProbe::measureCrestFactorDb(sineBuf, s0, len);

    // Negative control: saw synth must be clearly non-sine
    EXPECT(engine.loadTrackInstrument(0, "analog:classic_saw_lead"));
    const auto sawBuf = PerceptualProbe::renderTrackNote(*tr, 60, 0.85f, 0.70, sr);
    const double sawRichness = PerceptualProbe::measureSpectralRichness(sawBuf, sr, 261.6256, s0, len);

    // Determinism: ApolloAnalogSynth render twice after reset() -> corr > 0.9999
    auto renderDet = [&]() {
        mmg::ApolloAnalogSynth synth;
        synth.prepare(sr, 512);
        EXPECT(synth.loadPresetById("analog:classic_saw_lead"));
        synth.reset();
        const int total = static_cast<int>(0.50 * sr);
        juce::AudioBuffer<float> b(2, total);
        b.clear();
        synth.noteOn(60, 0.85f);
        for (int pos = 0; pos < total; pos += 512)
            synth.renderNextBlock(b, pos, juce::jmin(512, total - pos));
        return b;
    };
    const auto run1 = renderDet();
    const auto run2 = renderDet();
    const double detCorr = PerceptualProbe::measureCorrelation(run1, run2);

    std::cout << "  [G0] default_sine richness=" << sineRichness
              << ", crestDb=" << sineCrestDb
              << ", saw_control_richness=" << sawRichness
              << ", analog_reset_corr=" << detCorr << std::endl;

    EXPECT(sineRichness < 0.01);
    EXPECT(sineCrestDb < 3.5);
    EXPECT(sawRichness > 0.05);
    EXPECT(detCorr > 0.9999);
}

//==============================================================================
// Gate G1: Zero-Sine-Fallback (Adversarial)
//==============================================================================
void testG1ZeroSineFallbackAdversarial()
{
    std::cout << "Running Gate G1 (Zero-Sine-Fallback Adversarial)..." << std::endl;
    constexpr double sr = 44100.0;
    ScopedTempDir tmp("apollo_s10d1_g1");

    // 1) Zero-zone XPM registered in catalog
    const juce::File zeroZoneXpm = tmp.dir.getChildFile("Inst-Keys-ZeroZone.xpm");
    EXPECT(zeroZoneXpm.replaceWithText(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<MPCVObject><Program type=\"Keygroup\"><ProgramName>ZeroZoneKeys</ProgramName>"
        "<Instruments></Instruments></Program></MPCVObject>\n"));

    // 2) Playable multi-harmonic XPM for poisoned prior ExpansionSampler state
    const juce::File goodWav = tmp.dir.getChildFile("good_saw_c4.wav");
    {
        juce::AudioBuffer<float> sawWav(2, static_cast<int>(sr * 0.8));
        for (int i = 0; i < sawWav.getNumSamples(); ++i)
        {
            const double t = static_cast<double>(i) / sr;
            double v = 0.0;
            for (int h = 1; h <= 8; ++h)
                v += std::sin(2.0 * PerceptualProbe::kPi * 261.6256 * h * t) / static_cast<double>(h);
            const float s = static_cast<float>(v * 0.35);
            sawWav.setSample(0, i, s);
            sawWav.setSample(1, i, s);
        }
        EXPECT(writeWavFile(goodWav, sawWav, sr, 24));
    }
    const juce::File goodXpm = tmp.dir.getChildFile("Inst-Keys-Good.xpm");
    EXPECT(goodXpm.replaceWithText(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<MPCVObject><Program type=\"Keygroup\"><ProgramName>GoodKeys</ProgramName><Instruments>"
        "<Instrument number=\"1\"><LowNote>0</LowNote><HighNote>127</HighNote><Layers>"
        "<Layer number=\"1\"><Active>True</Active><SampleName>good_saw_c4</SampleName>"
        "<SampleFile>good_saw_c4.wav</SampleFile><RootNote>61</RootNote></Layer>"
        "</Layers></Instrument></Instruments></Program></MPCVObject>\n"));

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    while (engine.getNumTracks() < 12)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    engine.getInstrumentCatalog().importSourceFolder(tmp.dir, false);
    juce::String zeroZoneCatalogId;
    for (const auto& item : engine.getInstrumentCatalog().getAllItems())
    {
        if (item.path.containsIgnoreCase("Inst-Keys-ZeroZone.xpm"))
        {
            zeroZoneCatalogId = item.id;
            break;
        }
    }
    EXPECT(zeroZoneCatalogId.isNotEmpty());

    const bool hasGmSf2 = findDefaultGmSoundFont().existsAsFile();
    const juce::StringArray badIds = {
        "xpm:missing:nope:0000",
        zeroZoneCatalogId,
        "sfz:C:/nonexistent/foo.sfz",
        "sf2:C:/nonexistent/foo.sf2",
        "vst3:missing_plugin",
        "unknown:garbage"
    };

    double minRmsObserved = 1e9;
    double minRichOrCrestMargin = 1e9;
    int combosChecked = 0;

    auto poisonTrack = [&](int ch, int stateIdx) {
        if (stateIdx == 0)
        {
            engine.loadTrackInstrument(ch, "default_sine");
        }
        else if (stateIdx == 1)
        {
            EXPECT(engine.loadTrackInstrument(ch, "xpm:" + goodXpm.getFullPathName()));
            EXPECT(engine.isTrackUsingExpansionSampler(ch));
        }
        else
        {
            if (hasGmSf2)
            {
                EXPECT(engine.restoreTrackGmInstrument(ch, 0, ch == 9 ? 128 : 0));
                EXPECT(engine.isTrackUsingSF2(ch));
            }
            else
            {
                EXPECT(engine.loadTrackInstrument(ch, "analog:warm_analog_pad"));
            }
        }
    };

    // Check all 6 bad IDs x 3 poisoned states on melodic ch 0 AND drum ch 9
    for (int ch : { 0, 9 })
    {
        const juce::String roleHint = (ch == 9) ? "Drums" : "Synth Lead";
        const juce::String genreHint = (ch == 9) ? "g_funk" : "hip_hop";
        const int probeNote = (ch == 9) ? 36 : 60;
        for (int stateIdx = 0; stateIdx < 3; ++stateIdx)
        {
            for (const auto& badId : badIds)
            {
                poisonTrack(ch, stateIdx);
                engine.loadTrackInstrument(ch, badId, roleHint, genreHint);

                EXPECT(!engine.isTrackUsingDefaultSynth(ch));
                const auto actualId = engine.getTrackInstrumentId(ch);
                EXPECT(actualId.isNotEmpty());
                EXPECT(!actualId.equalsIgnoreCase("default_sine"));
                EXPECT(actualId != badId);
                if (ch == 9)
                    EXPECT(engine.isTrackUsingApolloAnalog(9) || engine.isTrackUsingSF2(9));

                auto* tr = engine.getTrack(ch);
                EXPECT(tr != nullptr);
                if (!tr)
                    continue;
                tr->setVolume(1.0f);
                tr->setPan(0.0f);

                const auto buf = PerceptualProbe::renderTrackNote(*tr, probeNote, 0.90f, 0.45, sr);
                const double rms = PerceptualProbe::measureRms(buf, 0, static_cast<int>(0.40 * sr));
                const int winStart = (ch == 9) ? 0 : static_cast<int>(0.08 * sr);
                const int winLen = static_cast<int>(0.32 * sr);
                const double rich = PerceptualProbe::measureSpectralRichness(buf, sr, 0.0, winStart, winLen);
                const double crest = PerceptualProbe::measureCrestFactorDb(buf, 0, static_cast<int>(0.40 * sr));

                minRmsObserved = juce::jmin(minRmsObserved, rms);
                minRichOrCrestMargin = juce::jmin(minRichOrCrestMargin, juce::jmax(rich - 0.05, (crest - 8.0) * 0.05));
                ++combosChecked;

                EXPECT(PerceptualProbe::allFinite(buf));
                EXPECT(rms > 0.005);
                EXPECT(rich > 0.05 || crest > 8.0);
            }
        }
    }

    // .mmg reload path with bad xpm:* persisted in ProjectState
    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    auto trNode = ps.getTrackNode(0);
    EXPECT(trNode.isValid());
    trNode.setProperty(Project::IDs::name, "Synth Lead", nullptr);
    trNode.setProperty(Project::IDs::midiChannel, 0, nullptr);
    trNode.setProperty(Project::IDs::instrumentId, "xpm:missing:nope:0000", nullptr);
    const juce::File badMmg = tmp.dir.getChildFile("BadXpmReload.mmg");
    EXPECT(appState.saveProjectAs(badMmg));
    EXPECT(appState.loadProject(badMmg));
    applyProjectStateCleanReloadToEngine(appState, engine, badMmg);
    EXPECT(!engine.isTrackUsingDefaultSynth(0));
    if (auto* tr0 = engine.getTrack(0))
    {
        tr0->setVolume(1.0f);
        tr0->setPan(0.0f);
        const auto reloadBuf = PerceptualProbe::renderTrackNote(*tr0, 60, 0.85f, 0.45, sr);
        const double reloadRms = PerceptualProbe::measureRms(reloadBuf);
        const double reloadRich = PerceptualProbe::measureSpectralRichness(reloadBuf, sr, 0.0, static_cast<int>(0.08 * sr), static_cast<int>(0.32 * sr));
        const double reloadCrest = PerceptualProbe::measureCrestFactorDb(reloadBuf);
        EXPECT(reloadRms > 0.005);
        EXPECT(reloadRich > 0.05 || reloadCrest > 8.0);
    }

    // Regression guard: explicit "" and "default_sine" still select intentional sine
    EXPECT(engine.loadTrackInstrument(0, "default_sine"));
    EXPECT(engine.isTrackUsingDefaultSynth(0));
    EXPECT(engine.loadTrackInstrument(0, ""));
    EXPECT(engine.isTrackUsingDefaultSynth(0));

    std::cout << "  [G1] combosChecked=" << combosChecked
              << ", minRms=" << minRmsObserved
              << ", hasGmSf2=" << (hasGmSf2 ? "true" : "false") << std::endl;
}

//==============================================================================
// Gate G1b: Akai MPC 2.x Drum <PadNoteMap> Unity-Pitch Gate
//==============================================================================
void testG1bMpcDrumPadNoteMapUnityPitch()
{
    std::cout << "Running Gate G1b (MPC Drum PadNoteMap Unity-Pitch)..." << std::endl;
    constexpr double sr = 44100.0;
    ScopedTempDir tmp("apollo_s10d1_g1b");

    const juce::File kickWav = tmp.dir.getChildFile("kick_100hz.wav");
    EXPECT(writeWavFile(kickWav, makeSineWav(2, static_cast<int>(sr * 1.0), 100.0, sr, 0.70f), sr, 24));

    const juce::File drumXpm = tmp.dir.getChildFile("DrumKit_PadMap.xpm");
    EXPECT(drumXpm.replaceWithText(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<MPCVObject>\n"
        "  <Version><File_Version>2.1</File_Version></Version>\n"
        "  <Program type=\"Drum\">\n"
        "    <ProgramName>UnityPitchDrumKit</ProgramName>\n"
        "    <PadNoteMap>\n"
        "      <PadNote number=\"1\"><Note>36</Note></PadNote>\n"
        "    </PadNoteMap>\n"
        "    <Instruments>\n"
        "      <Instrument number=\"1\">\n"
        "        <LowNote>0</LowNote>\n"
        "        <HighNote>127</HighNote>\n"
        "        <Layers>\n"
        "          <Layer number=\"1\">\n"
        "            <Active>True</Active>\n"
        "            <SampleName>kick_100hz</SampleName>\n"
        "            <SampleFile>kick_100hz.wav</SampleFile>\n"
        "            <RootNote>0</RootNote>\n"
        "          </Layer>\n"
        "        </Layers>\n"
        "      </Instrument>\n"
        "    </Instruments>\n"
        "  </Program>\n"
        "</MPCVObject>\n"));

    mmg::ExpansionInstrumentLoader directLoader;
    mmg::InstrumentDefinition def;
    EXPECT(directLoader.loadXpmFileDirectly(drumXpm, def));
    EXPECT(!def.isChromatic);
    EXPECT(def.zones.size() == 1);
    if (!def.zones.empty())
    {
        EXPECT(def.zones[0].lowNote == 36);
        EXPECT(def.zones[0].highNote == 36);
        EXPECT(def.zones[0].rootNote == 36);
    }

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;

    EXPECT(tr->loadInstrument(def, fm, "xpm:test:drum_padmap"));
    EXPECT(engine.isTrackUsingExpansionSampler(0));
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    const auto note36Buf = PerceptualProbe::renderTrackNote(*tr, 36, 0.90f, 0.70, sr);
    const double measuredHz = PerceptualProbe::measureFundamentalHz(
        note36Buf, sr, static_cast<int>(0.05 * sr), static_cast<int>(0.55 * sr), 40.0, 2000.0);

    const auto note60Buf = PerceptualProbe::renderTrackNote(*tr, 60, 0.90f, 0.30, sr);
    const double unmappedRms = PerceptualProbe::measureRms(note60Buf);

    std::cout << "  [G1b] note36 measuredHz=" << measuredHz
              << " Hz (expected 100.0 +/- 5.0), note60 unmappedRms=" << unmappedRms << std::endl;

    EXPECT_NEAR(measuredHz, 100.0, 5.0);
    EXPECT(unmappedRms < 1e-5);
}

//==============================================================================
// Gate G1c: Akai MPC 2.10 Keygroup <RootNote> Convention Gate
//==============================================================================
void testG1cMpcKeygroupRootNoteConvention()
{
    std::cout << "Running Gate G1c (MPC Keygroup RootNote Convention)..." << std::endl;
    constexpr double sr = 44100.0;
    ScopedTempDir tmp("apollo_s10d1_g1c");

    const juce::File wavA4 = tmp.dir.getChildFile("Lead_A4.wav");
    const juce::File wavC4 = tmp.dir.getChildFile("Lead_C4.wav");
    EXPECT(writeWavFile(wavA4, makeSineWav(2, static_cast<int>(sr * 1.0), 440.0, sr, 0.70f), sr, 24));
    EXPECT(writeWavFile(wavC4, makeSineWav(2, static_cast<int>(sr * 1.0), 261.6256, sr, 0.70f), sr, 24));

    auto makeKeygroupXpm = [&](const juce::String& fileName, const juce::String& sampleStem, int rootNoteVal) {
        const juce::File f = tmp.dir.getChildFile(fileName);
        f.replaceWithText(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<MPCVObject><Program type=\"Keygroup\"><ProgramName>" + sampleStem + "</ProgramName>"
            "<Instruments><Instrument number=\"1\"><LowNote>0</LowNote><HighNote>127</HighNote>"
            "<Layers><Layer number=\"1\"><Active>True</Active>"
            "<SampleName>" + sampleStem + "</SampleName>"
            "<SampleFile>" + sampleStem + ".wav</SampleFile>"
            "<RootNote>" + juce::String(rootNoteVal) + "</RootNote>"
            "</Layer></Layers></Instrument></Instruments></Program></MPCVObject>\n");
        return f;
    };

    const juce::File xpmRoot70 = makeKeygroupXpm("kg_root70.xpm", "Lead_A4", 70);
    const juce::File xpmRoot0  = makeKeygroupXpm("kg_root0.xpm",  "Lead_A4", 0);
    const juce::File xpmRoot61 = makeKeygroupXpm("kg_root61.xpm", "Lead_C4", 61);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    struct CaseSpec { const char* label; juce::File xpm; int midiNote; double refHz; };
    const CaseSpec cases[] = {
        { "RootNote=70@69", xpmRoot70, 69, 440.0 },
        { "RootNote=0(Lead_A4)@69", xpmRoot0, 69, 440.0 },
        { "RootNote=61(C4)@60", xpmRoot61, 60, 261.6256 }
    };

    for (const auto& c : cases)
    {
        EXPECT(engine.loadTrackInstrument(0, "xpm:" + c.xpm.getFullPathName()));
        EXPECT(engine.isTrackUsingExpansionSampler(0));
        const auto buf = PerceptualProbe::renderTrackNote(*tr, c.midiNote, 0.85f, 0.70, sr);
        const double hz = PerceptualProbe::measureFundamentalHz(
            buf, sr, static_cast<int>(0.05 * sr), static_cast<int>(0.55 * sr), c.refHz * 0.5, c.refHz * 2.0);
        const double cents = PerceptualProbe::measureCentsError(hz, c.refHz);
        std::cout << "  [G1c] " << c.label << ": measuredHz=" << hz << ", cents=" << cents << std::endl;
        EXPECT(std::abs(cents) <= 8.0);
    }
}

//==============================================================================
// Gate G2: Virtual-Analog Perceptual Gate (all 8 analog:* presets)
//==============================================================================
void testG2VirtualAnalogPerceptualGate()
{
    std::cout << "Running Gate G2 (Virtual-Analog Perceptual Gate)..." << std::endl;
    constexpr double sr = 44100.0;

    const auto presets = mmg::ApolloAnalogSynth::getFactoryPresets();
    EXPECT(presets.size() == 8);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    double worstCents = 0.0;
    double maxSinglePeak = 0.0;

    for (const auto& preset : presets)
    {
        EXPECT(engine.loadTrackInstrument(0, preset.id));
        EXPECT(engine.isTrackUsingApolloAnalog(0));

        // 1) Pitch accuracy <= 10 cents at A3 (57 = 220 Hz) and A4 (69 = 440 Hz)
        // Use power-weighted fundamental cluster around f0 so symmetric +/-6c dual-osc detune
        // and stereo chorus average to true perceived pitch while still catching real tuning errors.
        const bool isSlowPad = preset.id.containsIgnoreCase("pad");
        const int pitchStart = static_cast<int>((isSlowPad ? 0.25 : 0.02) * sr);
        const int pitchLen = static_cast<int>((isSlowPad ? 0.55 : 0.12) * sr);
        for (int note : { 57, 69 })
        {
            const double refHz = 440.0 * std::pow(2.0, (static_cast<double>(note) - 69.0) / 12.0);
            const auto buf = PerceptualProbe::renderTrackNote(*tr, note, 0.85f, isSlowPad ? 0.90 : 0.30, sr);
            const auto mag = PerceptualProbe::computeMagnitudeSpectrum(buf, pitchStart, pitchLen, 16);
            const double binHz = sr / static_cast<double>(1 << 16);
            const int loB = juce::jlimit(1, static_cast<int>(mag.size()) - 1, static_cast<int>(std::floor((refHz * 0.90) / binHz)));
            const int hiB = juce::jlimit(loB, static_cast<int>(mag.size()) - 1, static_cast<int>(std::ceil((refHz * 1.10) / binHz)));
            double wSum = 0.0, fSum = 0.0;
            for (int b = loB; b <= hiB; ++b)
            {
                const double p = static_cast<double>(mag[static_cast<size_t>(b)]) * static_cast<double>(mag[static_cast<size_t>(b)]);
                wSum += p;
                fSum += p * (static_cast<double>(b) * binHz);
            }
            const double measHz = (wSum > 1e-24) ? (fSum / wSum) : 0.0;
            const double cents = std::abs(PerceptualProbe::measureCentsError(measHz, refHz));
            worstCents = juce::jmax(worstCents, cents);
            if (cents > 10.0)
                std::cout << "  [G2-DIAG] " << preset.id << " note=" << note << " measHz=" << measHz << " cents=" << cents << std::endl;
            EXPECT(cents <= 10.0);
        }

        // 2) Peak headroom <= 0.90 at full velocity (1.0f)
        const auto hotBuf = PerceptualProbe::renderTrackNote(*tr, 60, 1.0f, 0.45, sr);
        const double pk = PerceptualProbe::measurePeak(hotBuf);
        maxSinglePeak = juce::jmax(maxSinglePeak, pk);
        EXPECT(PerceptualProbe::allFinite(hotBuf));
        EXPECT(pk > 0.05);
        EXPECT(pk <= 0.90);
    }

    // 3) gfunk_whine_lead C5 (72) -> C6 (84) legato glide trajectory monotonic
    mmg::ApolloAnalogSynth glideSynth;
    glideSynth.prepare(sr, 512);
    EXPECT(glideSynth.loadPresetById("analog:gfunk_whine_lead"));
    glideSynth.reset();
    const int preSamples = static_cast<int>(0.12 * sr);
    const int postSamples = static_cast<int>(0.36 * sr);
    juce::AudioBuffer<float> glideBuf(2, preSamples + postSamples);
    glideBuf.clear();
    glideSynth.noteOn(72, 0.85f);
    for (int pos = 0; pos < preSamples; pos += 512)
        glideSynth.renderNextBlock(glideBuf, pos, juce::jmin(512, preSamples - pos));
    glideSynth.noteOn(84, 0.85f); // Legato while 72 still held!
    for (int pos = preSamples; pos < preSamples + postSamples; pos += 512)
        glideSynth.renderNextBlock(glideBuf, pos, juce::jmin(512, preSamples + postSamples - pos));

    std::vector<double> trajectoryHz;
    const int stftWin = 1024;
    const int stftHop = 256;
    const int trackStart = juce::jmax(0, preSamples - stftWin);
    const int trackEnd = preSamples + static_cast<int>(0.18 * sr);
    for (int pos = trackStart; pos + stftWin <= trackEnd; pos += stftHop)
    {
        const double hz = PerceptualProbe::measureFundamentalHz(glideBuf, sr, pos, stftWin, 450.0, 1200.0, 14);
        trajectoryHz.push_back(hz);
    }
    EXPECT(trajectoryHz.size() >= 8);
    bool monotonic = true;
    for (size_t i = 1; i < trajectoryHz.size(); ++i)
    {
        if (trajectoryHz[i] < trajectoryHz[i - 1] * 0.985)
            monotonic = false;
    }
    const double finalGlideHz = PerceptualProbe::measureFundamentalHz(
        glideBuf, sr, preSamples + static_cast<int>(0.22 * sr), static_cast<int>(0.13 * sr), 950.0, 1150.0, 15);
    const double finalGlideCents = std::abs(PerceptualProbe::measureCentsError(finalGlideHz, 1046.5023));
    EXPECT(trajectoryHz.front() < 650.0);
    EXPECT(monotonic);
    EXPECT(finalGlideCents <= 15.0);

    // 4) Pruned aliasing check on analog:classic_saw_lead at MIDI 102 (2960 Hz)
    mmg::ApolloAnalogSynth aliasSynth;
    aliasSynth.prepare(sr, 512);
    EXPECT(aliasSynth.loadPresetById("analog:classic_saw_lead"));
    aliasSynth.reset();
    aliasSynth.setController(74, 127); // Fully open filter
    const int aliasSamples = static_cast<int>(0.55 * sr);
    juce::AudioBuffer<float> aliasBuf(2, aliasSamples);
    aliasBuf.clear();
    aliasSynth.noteOn(102, 0.85f);
    for (int pos = 0; pos < aliasSamples; pos += 512)
        aliasSynth.renderNextBlock(aliasBuf, pos, juce::jmin(512, aliasSamples - pos));

    const double f0High = 440.0 * std::pow(2.0, (102.0 - 69.0) / 12.0); // 2959.955 Hz
    const double aliasFrac = PerceptualProbe::measureBandEnergyFraction(
        aliasBuf, sr, 20.0, 0.85 * f0High, static_cast<int>(0.08 * sr), static_cast<int>(0.40 * sr));
    const double aliasDb = 10.0 * std::log10(juce::jmax(aliasFrac, 1e-12));

    std::cout << "  [G2] worstCents=" << worstCents
              << ", maxSinglePeak=" << maxSinglePeak
              << ", glideStartHz=" << (trajectoryHz.empty() ? 0.0 : trajectoryHz.front())
              << ", glideFinalHz=" << finalGlideHz
              << ", monotonic=" << (monotonic ? "true" : "false")
              << ", saw102_aliasDb=" << aliasDb << " dB" << std::endl;

    EXPECT(aliasFrac < std::pow(10.0, -3.8));
}

//==============================================================================
// Gate G5 (GM): Drum Choke & Spectral Gate
//==============================================================================
void testG5GmDrumsChokeAndSpectral()
{
    std::cout << "Running Gate G5 (GM Drums Choke & Spectral)..." << std::endl;
    if (!findDefaultGmSoundFont().existsAsFile())
    {
        std::cout << "  [SKIP] FluidR3_GM.sf2 not present on disk." << std::endl;
        return;
    }

    constexpr double sr = 44100.0;
    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    while (engine.getNumTracks() <= 9)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    EXPECT(engine.loadTrackInstrument(9, "midi:drums", "Drums", "g_funk"));
    EXPECT(engine.isTrackUsingSF2(9));

    auto* tr = engine.getTrack(9);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    // 1) Kick (36): sub energy < 120 Hz + transient crest
    const auto kickBuf = PerceptualProbe::renderTrackNote(*tr, 36, 0.95f, 0.40, sr);
    const double kickSubFrac = PerceptualProbe::measureBandEnergyFraction(kickBuf, sr, 20.0, 120.0, 0, static_cast<int>(0.25 * sr));
    const double kickCrestDb = PerceptualProbe::measureCrestFactorDb(kickBuf, 0, static_cast<int>(0.25 * sr));
    EXPECT(PerceptualProbe::measureRms(kickBuf, 0, static_cast<int>(0.25 * sr)) > 0.01);
    EXPECT(kickSubFrac >= 0.45);
    EXPECT(kickCrestDb > 6.0);

    // 2) Snare (38): broadband noise 1.5 - 8 kHz + transient crest
    const auto snareBuf = PerceptualProbe::renderTrackNote(*tr, 38, 0.95f, 0.40, sr);
    const double snareNoiseFrac = PerceptualProbe::measureBandEnergyFraction(snareBuf, sr, 1500.0, 8000.0, 0, static_cast<int>(0.25 * sr));
    const double snareCrestDb = PerceptualProbe::measureCrestFactorDb(snareBuf, 0, static_cast<int>(0.25 * sr));
    EXPECT(PerceptualProbe::measureRms(snareBuf, 0, static_cast<int>(0.25 * sr)) > 0.01);
    EXPECT(snareNoiseFrac >= 0.20);
    EXPECT(snareCrestDb > 6.0);

    // 3) Closed Hi-Hat (42) choking Open Hi-Hat (46) vs no-choke control run
    auto renderHatScenario = [&](bool triggerChoke) {
        tr->allNotesOff();
        // Flush any residual SF2 release tail
        juce::AudioBuffer<float> flush(2, 512);
        for (int b = 0; b < 40; ++b) { flush.clear(); tr->renderNextBlock(flush, 0, 512); }

        const int total = static_cast<int>(0.55 * sr);
        const int chokeSample = static_cast<int>(0.15 * sr);
        juce::AudioBuffer<float> out(2, total);
        out.clear();
        tr->noteOn(46, 0.95f);
        bool choked = false;
        for (int pos = 0; pos < total; pos += 512)
        {
            const int n = juce::jmin(512, total - pos);
            if (triggerChoke && !choked && pos >= chokeSample)
            {
                tr->noteOn(42, 0.20f);
                choked = true;
            }
            juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, n);
            tr->renderNextBlock(slice, 0, n);
        }
        tr->allNotesOff();
        return out;
    };

    const auto chokeBuf = renderHatScenario(true);
    const auto ctrlBuf  = renderHatScenario(false);

    const int preStart = static_cast<int>(0.10 * sr);
    const int preLen   = static_cast<int>(0.04 * sr);
    const int postStart = static_cast<int>(0.25 * sr); // After 42's short closed-hat tick decays
    const int postLen   = static_cast<int>(0.20 * sr);

    const double preRmsDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(chokeBuf, preStart, preLen), 1e-12));
    const double postChokeDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(chokeBuf, postStart, postLen), 1e-12));
    const double postCtrlDb  = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(ctrlBuf, postStart, postLen), 1e-12));
    const double chokeDropVsCtrlDb = postCtrlDb - postChokeDb;

    std::cout << "  [G5] kickSubFrac=" << kickSubFrac
              << ", kickCrestDb=" << kickCrestDb
              << ", snareNoiseFrac=" << snareNoiseFrac
              << ", snareCrestDb=" << snareCrestDb
              << ", hatPreDb=" << preRmsDb
              << ", hatPostChokeDb=" << postChokeDb
              << ", hatPostCtrlDb=" << postCtrlDb
              << ", chokeDropVsCtrlDb=" << chokeDropVsCtrlDb << " dB" << std::endl;

    EXPECT(preRmsDb > -50.0);
    EXPECT(chokeDropVsCtrlDb >= 18.0);
}

//==============================================================================
// Gate G3: FM / Tine Electric Piano & Clavinet Perceptual Gate
//==============================================================================
void testG3FmElectricPianoAndClavGate()
{
    std::cout << "Running Gate G3 (FM / Tine EP & Clavinet)..." << std::endl;
    constexpr double sr = 44100.0;

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    const char* presets[] = { "studio:rhodes_mk1", "studio:clavinet_d6" };
    for (const char* pid : presets)
    {
        EXPECT(engine.loadTrackInstrument(0, pid));
        EXPECT(engine.isTrackUsingApolloAnalog(0));

        const auto softBuf = PerceptualProbe::renderTrackNote(*tr, 60, 35.0f / 127.0f, 0.70, sr);
        const auto hardBuf = PerceptualProbe::renderTrackNote(*tr, 60, 120.0f / 127.0f, 0.70, sr);

        EXPECT(PerceptualProbe::allFinite(softBuf));
        EXPECT(PerceptualProbe::allFinite(hardBuf));
        const double peakHard = PerceptualProbe::measurePeak(hardBuf);
        EXPECT(peakHard > 0.04 && peakHard <= 0.90);

        const int cStart = static_cast<int>(0.01 * sr);
        const int cLen   = static_cast<int>(0.30 * sr);
        const double centSoft = PerceptualProbe::measureSpectralCentroidHz(softBuf, sr, cStart, cLen, 15);
        const double centHard = PerceptualProbe::measureSpectralCentroidHz(hardBuf, sr, cStart, cLen, 15);
        const double centRatio = (centSoft > 1.0) ? (centHard / centSoft) : 0.0;

        // Bell/tine HF (>1200 Hz) decays >= 6 dB faster than fundamental f0 (~261.6 Hz)
        const int earlyStart = static_cast<int>(0.005 * sr);
        const int earlyLen   = static_cast<int>(0.075 * sr);
        const int lateStart  = static_cast<int>(0.32 * sr);
        const int lateLen    = static_cast<int>(0.24 * sr);

        const double hfEarlyDb = PerceptualProbe::measureBandRmsDb(hardBuf, sr, 1200.0, 10000.0, earlyStart, earlyLen, 14);
        const double hfLateDb  = PerceptualProbe::measureBandRmsDb(hardBuf, sr, 1200.0, 10000.0, lateStart, lateLen, 14);
        const double f0EarlyDb = PerceptualProbe::measureBandRmsDb(hardBuf, sr, 200.0, 330.0, earlyStart, earlyLen, 14);
        const double f0LateDb  = PerceptualProbe::measureBandRmsDb(hardBuf, sr, 200.0, 330.0, lateStart, lateLen, 14);
        const double bellDecayAdvDb = (hfEarlyDb - hfLateDb) - (f0EarlyDb - f0LateDb);

        std::cout << "  [G3] " << pid
                  << " velCentroidRatio=" << centRatio << "x"
                  << " (soft=" << centSoft << "Hz, hard=" << centHard << "Hz)"
                  << ", bellDecayAdv=" << bellDecayAdvDb << " dB"
                  << ", peak=" << peakHard << std::endl;

        EXPECT(centRatio >= 1.25);
        EXPECT(bellDecayAdvDb >= 6.0);
    }
}

//==============================================================================
// Gate G4: Waveguide Pluck Perceptual Gate (E2, E5, C7 pitch + HF damp + R^2)
//==============================================================================
void testG4WaveguidePluckGate()
{
    std::cout << "Running Gate G4 (Waveguide Pluck)..." << std::endl;
    constexpr double sr = 44100.0;

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    const char* presets[] = {
        "studio:acoustic_guitar",
        "studio:upright_acoustic_bass",
        "studio:ethiopian_krar"
    };
    const int testNotes[] = { 40, 76, 96 }; // E2 (82.4 Hz), E5 (659.3 Hz), C7 (2093.0 Hz)

    for (const char* pid : presets)
    {
        EXPECT(engine.loadTrackInstrument(0, pid));
        EXPECT(engine.isTrackUsingApolloAnalog(0));

        double worstCents = 0.0;
        for (int midiNote : testNotes)
        {
            const double refHz = 440.0 * std::pow(2.0, (static_cast<double>(midiNote) - 69.0) / 12.0);
            const auto buf = PerceptualProbe::renderTrackNote(*tr, midiNote, 0.88f, 0.65, sr);
            EXPECT(PerceptualProbe::allFinite(buf));
            const double pk = PerceptualProbe::measurePeak(buf);
            EXPECT(pk > 0.02 && pk <= 0.90);

            const double measHz = PerceptualProbe::measureFundamentalHz(
                buf, sr, static_cast<int>(0.03 * sr), static_cast<int>(0.40 * sr),
                refHz * 0.90, refHz * 1.10, 16);
            const double cents = std::abs(PerceptualProbe::measureCentsError(measHz, refHz));
            worstCents = juce::jmax(worstCents, cents);
            EXPECT(cents <= 8.0);
        }

        // HF damping + exponential decay R^2 > 0.90 on A3 (57)
        const auto decayBuf = PerceptualProbe::renderTrackNote(*tr, 57, 0.90f, 0.70, sr);
        const double earlyCent = PerceptualProbe::measureSpectralCentroidHz(
            decayBuf, sr, static_cast<int>(0.01 * sr), static_cast<int>(0.10 * sr), 14);
        const double lateCent = PerceptualProbe::measureSpectralCentroidHz(
            decayBuf, sr, static_cast<int>(0.24 * sr), static_cast<int>(0.25 * sr), 14);

        // Log-RMS linear regression across 8 windows of 45 ms starting at 40 ms
        std::vector<double> ts, ys;
        for (int w = 0; w < 8; ++w)
        {
            const double tSec = 0.04 + 0.045 * static_cast<double>(w);
            const double rms = PerceptualProbe::measureRms(
                decayBuf, static_cast<int>(tSec * sr), static_cast<int>(0.045 * sr));
            if (rms > 1e-5)
            {
                ts.push_back(tSec);
                ys.push_back(std::log(rms));
            }
        }
        EXPECT(ts.size() >= 6);
        double meanT = 0.0, meanY = 0.0;
        for (size_t i = 0; i < ts.size(); ++i) { meanT += ts[i]; meanY += ys[i]; }
        meanT /= static_cast<double>(ts.size());
        meanY /= static_cast<double>(ys.size());
        double sTT = 0.0, sTY = 0.0, sYY = 0.0;
        for (size_t i = 0; i < ts.size(); ++i)
        {
            const double dt = ts[i] - meanT;
            const double dy = ys[i] - meanY;
            sTT += dt * dt;
            sTY += dt * dy;
            sYY += dy * dy;
        }
        const double slope = (sTT > 1e-18) ? (sTY / sTT) : 0.0;
        const double r2 = (sTT > 1e-18 && sYY > 1e-18) ? ((sTY * sTY) / (sTT * sYY)) : 0.0;

        std::cout << "  [G4] " << pid
                  << " maxCents(E2/E5/C7)=" << worstCents
                  << ", earlyCent=" << earlyCent << "Hz, lateCent=" << lateCent << "Hz"
                  << ", decaySlope=" << slope << ", R2=" << r2 << std::endl;

        EXPECT(lateCent < earlyCent * 0.95);
        EXPECT(slope < 0.0);
        EXPECT(r2 > 0.90);
    }
}

//==============================================================================
// Gate G5 (Studio): Physical GM Drum Synth Gate (808 & Acoustic Kits + Choke)
//==============================================================================
void testG5StudioPhysicalDrumsGate()
{
    std::cout << "Running Gate G5 (Studio Physical GM Drums)..." << std::endl;
    constexpr double sr = 44100.0;

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    while (engine.getNumTracks() <= 9)
        engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

    auto* tr = engine.getTrack(9);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    const char* kits[] = { "studio:gm_808_drum_kit", "studio:gm_acoustic_drum_kit" };
    for (const char* kitId : kits)
    {
        EXPECT(engine.loadTrackInstrument(9, kitId, "Drums"));
        EXPECT(engine.isTrackUsingApolloAnalog(9));

        // 1) Kick (36): pitch drop + sub energy < 120 Hz + transient crest
        const auto kickBuf = PerceptualProbe::renderTrackNote(*tr, 36, 0.95f, 0.45, sr);
        EXPECT(PerceptualProbe::allFinite(kickBuf));
        const double kickSubFrac = PerceptualProbe::measureBandEnergyFraction(kickBuf, sr, 20.0, 120.0, 0, static_cast<int>(0.30 * sr));
        const double kickCrestDb = PerceptualProbe::measureCrestFactorDb(kickBuf, 0, static_cast<int>(0.30 * sr));
        const double kickEarlyHz = PerceptualProbe::measureSpectralCentroidHz(kickBuf, sr, 0, static_cast<int>(0.025 * sr), 13);
        const double kickLateHz  = PerceptualProbe::measureSpectralCentroidHz(kickBuf, sr, static_cast<int>(0.06 * sr), static_cast<int>(0.14 * sr), 14);
        const double kickDropRatio = (kickLateHz > 1.0) ? (kickEarlyHz / kickLateHz) : 0.0;
        EXPECT(kickSubFrac >= 0.45);
        EXPECT(kickCrestDb > 6.0);
        EXPECT(kickDropRatio >= 1.25);

        // 2) Snare (38): broadband 1.5 - 8 kHz + transient crest
        const auto snareBuf = PerceptualProbe::renderTrackNote(*tr, 38, 0.95f, 0.40, sr);
        EXPECT(PerceptualProbe::allFinite(snareBuf));
        const double snareNoiseFrac = PerceptualProbe::measureBandEnergyFraction(snareBuf, sr, 1500.0, 8000.0, 0, static_cast<int>(0.25 * sr));
        const double snareCrestDb = PerceptualProbe::measureCrestFactorDb(snareBuf, 0, static_cast<int>(0.25 * sr));
        EXPECT(snareNoiseFrac >= 0.25);
        EXPECT(snareCrestDb > 6.0);

        // 3) Closed Hi-Hat (42) chokes Open Hi-Hat (46) by >= 18 dB vs no-choke control
        auto renderHatScenario = [&](bool triggerChoke, bool useDirectTrackChoke) {
            EXPECT(engine.loadTrackInstrument(9, kitId, "Drums"));
            const int total = static_cast<int>(0.55 * sr);
            const int chokeSample = static_cast<int>(0.15 * sr);
            juce::AudioBuffer<float> out(2, total);
            out.clear();
            tr->noteOn(46, 0.95f);
            bool choked = false;
            for (int pos = 0; pos < total; pos += 512)
            {
                const int n = juce::jmin(512, total - pos);
                if (triggerChoke && !choked && pos >= chokeSample)
                {
                    if (useDirectTrackChoke)
                        tr->chokeNote(46, 0);
                    else
                        tr->noteOn(42, 0.25f);
                    choked = true;
                }
                juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, n);
                tr->renderNextBlock(slice, 0, n);
            }
            return out;
        };

        const auto chokeBuf  = renderHatScenario(true, false);
        const auto directBuf = renderHatScenario(true, true);
        const auto ctrlBuf   = renderHatScenario(false, false);

        const int preStart  = static_cast<int>(0.08 * sr);
        const int preLen    = static_cast<int>(0.05 * sr);
        const int postStart = static_cast<int>(0.25 * sr);
        const int postLen   = static_cast<int>(0.20 * sr);

        const double preDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(chokeBuf, preStart, preLen), 1e-12));
        const double postChokeDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(chokeBuf, postStart, postLen), 1e-12));
        const double postDirectDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(directBuf, postStart, postLen), 1e-12));
        const double postCtrlDb  = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(ctrlBuf, postStart, postLen), 1e-12));
        const double chokeDropDb = postCtrlDb - postChokeDb;
        const double directChokeDropDb = postCtrlDb - postDirectDb;

        std::cout << "  [G5-Studio] " << kitId
                  << " kickDrop=" << kickDropRatio << "x"
                  << ", kickSub=" << kickSubFrac
                  << ", snare1.5-8k=" << snareNoiseFrac
                  << ", hatChokeDrop=" << chokeDropDb << " dB"
                  << ", trackChokeDrop=" << directChokeDropDb << " dB" << std::endl;

        EXPECT(preDb > -45.0);
        EXPECT(chokeDropDb >= 18.0);
        EXPECT(directChokeDropDb >= 18.0);
    }
}

//==============================================================================
// Gate G6: Formant / Bowed Ensemble Perceptual Gate
//==============================================================================
void testG6FormantEnsembleGate()
{
    std::cout << "Running Gate G6 (Formant / Bowed Ensemble)..." << std::endl;
    constexpr double sr = 44100.0;

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    const char* presets[] = { "studio:warm_string_ensemble", "studio:vocal_choir_pad" };
    for (const char* pid : presets)
    {
        EXPECT(engine.loadTrackInstrument(0, pid));
        EXPECT(engine.isTrackUsingApolloAnalog(0));

        const auto buf = PerceptualProbe::renderTrackNote(*tr, 57, 0.88f, 0.90, sr);
        EXPECT(PerceptualProbe::allFinite(buf));
        const double pk = PerceptualProbe::measurePeak(buf);
        EXPECT(pk > 0.04 && pk <= 0.90);

        // 1) >= 2 smoothed FFT formant peaks with >= 3 dB valley between them
        const int fftOrder = 15;
        const auto mag = PerceptualProbe::computeMagnitudeSpectrum(
            buf, static_cast<int>(0.30 * sr), static_cast<int>(0.55 * sr), fftOrder);
        const double binHz = sr / static_cast<double>(1 << fftOrder);
        const int loBin = juce::jlimit(1, static_cast<int>(mag.size()) - 1, static_cast<int>(std::floor(200.0 / binHz)));
        const int hiBin = juce::jlimit(loBin + 1, static_cast<int>(mag.size()) - 1, static_cast<int>(std::ceil(3800.0 / binHz)));
        const int smoothHalf = juce::jmax(1, static_cast<int>(std::round(90.0 / binHz)));

        std::vector<double> smoothDb(static_cast<size_t>(hiBin - loBin + 1), -120.0);
        for (int b = loBin; b <= hiBin; ++b)
        {
            double pSum = 0.0;
            int cnt = 0;
            for (int k = juce::jmax(1, b - smoothHalf); k <= juce::jmin(static_cast<int>(mag.size()) - 1, b + smoothHalf); ++k)
            {
                const double m = mag[static_cast<size_t>(k)];
                pSum += m * m;
                ++cnt;
            }
            smoothDb[static_cast<size_t>(b - loBin)] = 10.0 * std::log10(juce::jmax(pSum / juce::jmax(1, cnt), 1e-24));
        }

        const int minSepBins = juce::jmax(1, static_cast<int>(std::round(240.0 / binHz)));
        std::vector<int> peaks;
        for (int i = 2; i + 2 < static_cast<int>(smoothDb.size()); ++i)
        {
            if (smoothDb[static_cast<size_t>(i)] > smoothDb[static_cast<size_t>(i - 1)]
                && smoothDb[static_cast<size_t>(i)] >= smoothDb[static_cast<size_t>(i + 1)]
                && smoothDb[static_cast<size_t>(i)] > -70.0)
            {
                if (peaks.empty() || (i - peaks.back()) >= minSepBins)
                    peaks.push_back(i);
                else if (smoothDb[static_cast<size_t>(i)] > smoothDb[static_cast<size_t>(peaks.back())])
                    peaks.back() = i;
            }
        }

        double maxValleyDb = 0.0;
        for (size_t p = 0; p + 1 < peaks.size(); ++p)
        {
            const int i1 = peaks[p];
            const int i2 = peaks[p + 1];
            double minBetween = 1e9;
            for (int k = i1; k <= i2; ++k)
                minBetween = juce::jmin(minBetween, smoothDb[static_cast<size_t>(k)]);
            const double valley = juce::jmin(smoothDb[static_cast<size_t>(i1)], smoothDb[static_cast<size_t>(i2)]) - minBetween;
            maxValleyDb = juce::jmax(maxValleyDb, valley);
        }

        // 2) Stereo width lrDiff > 0.02
        const double lrDiff = PerceptualProbe::measureLrDiff(buf, static_cast<int>(0.25 * sr), static_cast<int>(0.55 * sr));

        // 3) Gradual attack rise (steady [250..500ms] >= +6 dB over initial [0..30ms])
        const double attackEarlyDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(buf, 0, static_cast<int>(0.03 * sr)), 1e-12));
        const double steadyDb = 20.0 * std::log10(juce::jmax(PerceptualProbe::measureRms(buf, static_cast<int>(0.28 * sr), static_cast<int>(0.25 * sr)), 1e-12));
        const double attackRiseDb = steadyDb - attackEarlyDb;

        std::cout << "  [G6] " << pid
                  << " peaks=" << peaks.size()
                  << ", maxValleyDb=" << maxValleyDb << " dB"
                  << ", lrDiff=" << lrDiff
                  << ", attackRiseDb=" << attackRiseDb << " dB" << std::endl;

        EXPECT(peaks.size() >= 2);
        EXPECT(maxValleyDb >= 3.0);
        EXPECT(lrDiff > 0.02);
        EXPECT(attackRiseDb >= 6.0);
    }
}

//==============================================================================
// Gate G7: Studio Macros + .mmg Persistence + UndoManager Gates
//==============================================================================
void testG7MacrosPersistenceAndUndoGate()
{
    std::cout << "Running Gate G7 (Macros + .mmg Persistence + Undo)..." << std::endl;
    constexpr double sr = 44100.0;

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);
    auto* tr = engine.getTrack(0);
    EXPECT(tr != nullptr);
    if (!tr)
        return;
    tr->setVolume(1.0f);
    tr->setPan(0.0f);

    // -------------------------------------------------------------------------
    // A. 3-Point Monotonic Macros (tone, drive, glide, space) on gfunk_whine_lead
    // -------------------------------------------------------------------------
    const float pts[3] = { 0.05f, 0.50f, 0.95f };

    // 1) Tone: strictly increasing spectral centroid
    double toneCent[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        engine.resetTrackSynthMacrosToPreset(0);
        EXPECT(engine.setTrackSynthMacro(0, "tone", pts[i]));
        const auto buf = PerceptualProbe::renderTrackNote(*tr, 60, 0.85f, 0.45, sr);
        toneCent[i] = PerceptualProbe::measureSpectralCentroidHz(buf, sr, static_cast<int>(0.08 * sr), static_cast<int>(0.30 * sr), 15);
    }
    EXPECT(toneCent[0] < toneCent[1] && toneCent[1] < toneCent[2]);

    // 2) Drive: strictly increasing harmonic richness with headroom <= 0.90
    double driveRich[3] = {};
    double driveMaxPk = 0.0;
    for (int i = 0; i < 3; ++i)
    {
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        engine.resetTrackSynthMacrosToPreset(0);
        EXPECT(engine.setTrackSynthMacro(0, "tone", 0.75f));
        EXPECT(engine.setTrackSynthMacro(0, "drive", pts[i]));
        const auto buf = PerceptualProbe::renderTrackNote(*tr, 60, 0.85f, 0.45, sr);
        driveRich[i] = PerceptualProbe::measureSpectralRichness(buf, sr, 261.6256, static_cast<int>(0.08 * sr), static_cast<int>(0.30 * sr));
        driveMaxPk = juce::jmax(driveMaxPk, PerceptualProbe::measurePeak(buf));
    }
    EXPECT(driveRich[0] < driveRich[1] && driveRich[1] < driveRich[2]);
    EXPECT(driveMaxPk <= 0.90);

    // 3) Glide: higher glide -> slower pitch transition on legato C5 -> C6
    double glideMidHz[3] = {};
    for (int i = 0; i < 3; ++i)
    {
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        engine.resetTrackSynthMacrosToPreset(0);
        EXPECT(engine.setTrackSynthMacro(0, "glide", pts[i]));
        const int preS = static_cast<int>(0.10 * sr);
        const int postS = static_cast<int>(0.20 * sr);
        juce::AudioBuffer<float> gBuf(2, preS + postS);
        gBuf.clear();
        tr->noteOn(72, 0.85f);
        for (int pos = 0; pos < preS; pos += 512)
        {
            const int n = juce::jmin(512, preS - pos);
            juce::AudioBuffer<float> slice(gBuf.getArrayOfWritePointers(), 2, pos, n);
            tr->renderNextBlock(slice, 0, n);
        }
        tr->noteOn(84, 0.85f);
        for (int pos = preS; pos < preS + postS; pos += 512)
        {
            const int n = juce::jmin(512, preS + postS - pos);
            juce::AudioBuffer<float> slice(gBuf.getArrayOfWritePointers(), 2, pos, n);
            tr->renderNextBlock(slice, 0, n);
        }
        tr->allNotesOff(false);
        // Pitch ~45 ms after legato noteOn: higher glide stays closer to 523 Hz than 1046 Hz
        glideMidHz[i] = PerceptualProbe::measureFundamentalHz(
            gBuf, sr, preS + static_cast<int>(0.035 * sr), static_cast<int>(0.040 * sr), 480.0, 1150.0, 14);
    }
    EXPECT(glideMidHz[0] > glideMidHz[1] && glideMidHz[1] > glideMidHz[2]);

    // 4) Space: 3-point monotonic tail (+6 dB @ 300ms) + stereo lrDiff increase
    double spaceLr[3] = {};
    double spaceTailDb[3] = {};
    const float spacePts[3] = { 0.0f, 0.50f, 1.0f };
    for (int i = 0; i < 3; ++i)
    {
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        engine.resetTrackSynthMacrosToPreset(0);
        EXPECT(engine.setTrackSynthMacro(0, "release", 0.05f));
        EXPECT(engine.setTrackSynthMacro(0, "space", spacePts[i]));
        const auto sBuf = PerceptualProbe::renderTrackNoteWithRelease(*tr, 60, 0.85f, 0.25, 0.45, sr);
        spaceLr[i] = PerceptualProbe::measureLrDiff(sBuf, static_cast<int>(0.06 * sr), static_cast<int>(0.45 * sr));
        // Tail at 300ms after noteOff (0.25 + 0.25..0.35s)
        const double tailRms = PerceptualProbe::measureRms(sBuf, static_cast<int>(0.50 * sr), static_cast<int>(0.10 * sr));
        spaceTailDb[i] = 20.0 * std::log10(juce::jmax(tailRms, 1e-12));
    }
    const double spaceTailGainDb = spaceTailDb[2] - spaceTailDb[0];
    EXPECT(spaceTailDb[0] < spaceTailDb[1] && spaceTailDb[1] < spaceTailDb[2]);
    EXPECT(spaceLr[0] < spaceLr[1] && spaceLr[1] < spaceLr[2]);
    EXPECT(spaceTailGainDb >= 6.0);

    // 5) Clamp finite + Zipper sweep on analog:gfunk_whine_lead
    EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
    engine.resetTrackSynthMacrosToPreset(0);
    EXPECT(engine.setTrackSynthMacro(0, 0, -5.0f));
    EXPECT_NEAR(engine.getTrackSynthMacro(0, 0), 0.0f, 1e-5f);
    EXPECT(engine.setTrackSynthMacro(0, 0, 99.0f));
    EXPECT_NEAR(engine.getTrackSynthMacro(0, 0), 1.0f, 1e-5f);
    EXPECT(engine.setTrackSynthMacro(0, 0, std::numeric_limits<float>::quiet_NaN()));
    const float afterNan = engine.getTrackSynthMacro(0, 0);
    EXPECT(std::isfinite(afterNan) && afterNan >= 0.0f && afterNan <= 1.0f);

    // Zipper sweep: ramp tone smoothly across 40 blocks while sustaining note
    EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
    constexpr int sweepBlocks = 40;
    juce::AudioBuffer<float> sweepBuf(2, sweepBlocks * 256);
    sweepBuf.clear();
    tr->noteOn(60, 0.85f);
    for (int b = 0; b < sweepBlocks; ++b)
    {
        const float val = 0.10f + 0.80f * (static_cast<float>(b) / static_cast<float>(sweepBlocks - 1));
        engine.setTrackSynthMacro(0, 0, val);
        juce::AudioBuffer<float> slice(sweepBuf.getArrayOfWritePointers(), 2, b * 256, 256);
        tr->renderNextBlock(slice, 0, 256);
    }
    tr->allNotesOff(false);
    EXPECT(PerceptualProbe::allFinite(sweepBuf));
    double maxBoundaryJump = 0.0, maxInteriorJump = 1e-9;
    const float* sp = sweepBuf.getReadPointer(0);
    for (int i = 512; i < sweepBuf.getNumSamples(); ++i)
    {
        const double d = std::abs(static_cast<double>(sp[i]) - static_cast<double>(sp[i - 1]));
        if ((i % 256) == 0)
            maxBoundaryJump = juce::jmax(maxBoundaryJump, d);
        else
            maxInteriorJump = juce::jmax(maxInteriorJump, d);
    }
    const double zipperRatio = maxBoundaryJump / maxInteriorJump;
    EXPECT(zipperRatio < 2.5);

    // -------------------------------------------------------------------------
    // B. .mmg Round-Trip with Sculpted Macros -> corr > 0.999
    // -------------------------------------------------------------------------
    ScopedTempDir tmp("apollo_s10d2_g7");
    const juce::File sculptedMmg = tmp.dir.getChildFile("SculptedMacros.mmg");
    const juce::File bounceBefore = tmp.dir.getChildFile("g7_before.wav");
    const juce::File bounceAfter  = tmp.dir.getChildFile("g7_after.wav");

    {
        AppState appA;
        auto& psA = appA.getProjectState();
        psA.newProject();
        appA.setBPM(100);
        psA.setPreferLiveMix(true);

        auto t0 = psA.getTrackNode(0);
        t0.setProperty(Project::IDs::name, "Whine Lead", nullptr);
        t0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        t0.setProperty(Project::IDs::instrumentId, "analog:gfunk_whine_lead", nullptr);
        psA.setTrackSynthMacro(0, 0, 0.85f, false); // tone
        psA.setTrackSynthMacro(0, 2, 0.72f, false); // drive
        psA.setTrackSynthMacro(0, 7, 0.65f, false); // space
        psA.addNote(0, 67, 0.0, 1.5, 110);
        psA.addNote(0, 72, 1.5, 1.5, 115);

        EXPECT(appA.saveProjectAs(sculptedMmg));

        mmg::AudioEngine engBefore;
        engBefore.prepareToPlay(512, sr);
        applyProjectStateCleanReloadToEngine(appA, engBefore, sculptedMmg);
        EXPECT_NEAR(engBefore.getTrackSynthMacro(0, 0), 0.85f, 1e-4f);
        EXPECT_NEAR(engBefore.getTrackSynthMacro(0, 2), 0.72f, 1e-4f);
        EXPECT_NEAR(engBefore.getTrackSynthMacro(0, 7), 0.65f, 1e-4f);
        EXPECT(engBefore.renderToWavFile(bounceBefore, sr, 24));
    }

    {
        AppState appReload;
        EXPECT(appReload.loadProject(sculptedMmg));
        auto& psR = appReload.getProjectState();
        EXPECT(psR.hasTrackSynthMacro(0, 0));
        EXPECT_NEAR(psR.getTrackSynthMacro(0, 0, 0.5f), 0.85f, 1e-4f);
        EXPECT_NEAR(psR.getTrackSynthMacro(0, 2, 0.5f), 0.72f, 1e-4f);
        EXPECT_NEAR(psR.getTrackSynthMacro(0, 7, 0.5f), 0.65f, 1e-4f);

        mmg::AudioEngine engAfter;
        engAfter.prepareToPlay(512, sr);
        applyProjectStateCleanReloadToEngine(appReload, engAfter, sculptedMmg);
        EXPECT(engAfter.renderToWavFile(bounceAfter, sr, 24));
    }

    juce::AudioBuffer<float> wavBefore, wavAfter;
    double srBefore = 0.0, srAfter = 0.0;
    EXPECT(readWavFile(bounceBefore, wavBefore, srBefore));
    EXPECT(readWavFile(bounceAfter, wavAfter, srAfter));
    const double roundTripCorr = PerceptualProbe::measureCorrelation(wavBefore, wavAfter);
    EXPECT(roundTripCorr > 0.999);

    // -------------------------------------------------------------------------
    // C. Opus's 5 Persistence & Undo Gates (#10)
    // -------------------------------------------------------------------------
    // Gate 1: Slice 10C fixture without synthMacro* creates ZERO synthMacro* properties on load
    const juce::File legacy10cMmg = tmp.dir.getChildFile("Legacy10C_NoMacros.mmg");
    {
        AppState app10c;
        auto& ps10c = app10c.getProjectState();
        ps10c.newProject();
        auto t0 = ps10c.getTrackNode(0);
        t0.setProperty(Project::IDs::name, "Saw Lead", nullptr);
        t0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        t0.setProperty(Project::IDs::instrumentId, "analog:classic_saw_lead", nullptr);
        EXPECT(!ps10c.hasAnyTrackSynthMacros(0));
        EXPECT(app10c.saveProjectAs(legacy10cMmg));
    }

    AppState app10cLoaded;
    EXPECT(app10cLoaded.loadProject(legacy10cMmg));
    auto& ps10cLoaded = app10cLoaded.getProjectState();
    auto loadedTrack0 = ps10cLoaded.findTrackNode(0);
    EXPECT(loadedTrack0.isValid());
    EXPECT(!ps10cLoaded.hasAnyTrackSynthMacros(0));
    int macroPropCount = 0;
    for (int p = 0; p < loadedTrack0.getNumProperties(); ++p)
    {
        if (Project::ProjectState::isSynthMacroProperty(loadedTrack0.getPropertyName(p)))
            ++macroPropCount;
    }
    EXPECT(macroPropCount == 0);

    // Gate 2: Absent synthMacro* properties render bit-identical PCM to default preset
    mmg::AudioEngine engLegacy, engFresh;
    engLegacy.prepareToPlay(512, sr);
    engFresh.prepareToPlay(512, sr);
    applyProjectStateCleanReloadToEngine(app10cLoaded, engLegacy, legacy10cMmg);
    EXPECT(engFresh.loadTrackInstrument(0, "analog:classic_saw_lead"));
    auto* trLegacy = engLegacy.getTrack(0);
    auto* trFresh = engFresh.getTrack(0);
    EXPECT(trLegacy != nullptr && trFresh != nullptr);
    double absentMaxDiff = 1.0;
    if (trLegacy && trFresh)
    {
        trLegacy->setVolume(1.0f); trLegacy->setPan(0.0f);
        trFresh->setVolume(1.0f);  trFresh->setPan(0.0f);
        const auto pcmLegacy = PerceptualProbe::renderTrackNote(*trLegacy, 60, 0.85f, 0.35, sr);
        const auto pcmFresh  = PerceptualProbe::renderTrackNote(*trFresh, 60, 0.85f, 0.35, sr);
        absentMaxDiff = 0.0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < pcmLegacy.getNumSamples(); ++i)
                absentMaxDiff = juce::jmax(absentMaxDiff, std::abs(static_cast<double>(pcmLegacy.getSample(ch, i) - pcmFresh.getSample(ch, i))));
    }
    EXPECT(absentMaxDiff == 0.0);

    // Gates 3 & 4: One inspector drag gesture (10x live + 1x commit) = EXACTLY 1 UndoManager transaction,
    // and undo() restores previous macro value on BOTH ProjectState AND AudioEngine!
    struct MacroSyncListener : public juce::ValueTree::Listener
    {
        Project::ProjectState& ps;
        mmg::AudioEngine& eng;
        MacroSyncListener(Project::ProjectState& p, mmg::AudioEngine& e) : ps(p), eng(e) {}
        void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& prop) override
        {
            if (!tree.hasType(Project::IDs::TRACK) || !Project::ProjectState::isSynthMacroProperty(prop))
                return;
            const int tIdx = static_cast<int>(tree.getProperty(Project::IDs::index, -1));
            if (tIdx < 0)
                return;
            const auto instId = tree.getProperty(Project::IDs::instrumentId).toString();
            const auto defaults = mmg::ApolloAnalogSynth::getPresetDefaultMacros(instId);
            const float defArr[8] = {
                defaults.tone, defaults.resonance, defaults.drive, defaults.attack,
                defaults.release, defaults.glide, defaults.breath, defaults.space
            };
            const auto& ids = Project::ProjectState::getSynthMacroPropertyIds();
            for (int i = 0; i < 8; ++i)
            {
                if (prop == ids[static_cast<size_t>(i)])
                {
                    eng.setTrackSynthMacro(tIdx, i, ps.getTrackSynthMacro(tIdx, i, defArr[i]));
                    break;
                }
            }
        }
        void valueTreeChildAdded(juce::ValueTree&, juce::ValueTree&) override {}
        void valueTreeChildRemoved(juce::ValueTree&, juce::ValueTree&, int) override {}
        void valueTreeChildOrderChanged(juce::ValueTree&, int, int) override {}
        void valueTreeParentChanged(juce::ValueTree&) override {}
    };

    {
        AppState appUndo;
        auto& psU = appUndo.getProjectState();
        psU.newProject();
        auto t0 = psU.getTrackNode(0);
        t0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        t0.setProperty(Project::IDs::instrumentId, "studio:rhodes_mk1", nullptr);
        psU.setTrackSynthMacro(0, 0, 0.30f, false); // baseline before drag

        mmg::AudioEngine engU;
        engU.prepareToPlay(512, sr);
        EXPECT(engU.loadTrackInstrument(0, "studio:rhodes_mk1"));
        EXPECT(engU.setTrackSynthMacro(0, 0, 0.30f));

        MacroSyncListener syncListener(psU, engU);
        psU.addStateListener(&syncListener);

        UI::ApolloSynthInspector inspector;
        const auto defMacros = mmg::ApolloAnalogSynth::getPresetDefaultMacros("studio:rhodes_mk1");
        const std::array<float, 8> defArr {
            defMacros.tone, defMacros.resonance, defMacros.drive, defMacros.attack,
            defMacros.release, defMacros.glide, defMacros.breath, defMacros.space
        };
        auto curArr = defArr;
        curArr[0] = 0.30f;
        inspector.bindToTrack(0, "Rhodes", "studio:rhodes_mk1", curArr, defArr, true);
        EXPECT(inspector.getPreferredHeight() == UI::ApolloSynthInspector::kExpandedHeight);
        EXPECT(inspector.getEngineBadgeText() == "FM-Tine");

        inspector.onMacroLiveChanged = [&](int idx, float val) {
            engU.setTrackSynthMacro(0, idx, val); // atomic ONLY, zero ValueTree churn!
        };
        inspector.onMacroGestureCommitted = [&](int idx, float val) {
            engU.setTrackSynthMacro(0, idx, val);
            psU.setTrackSynthMacro(0, idx, val, true); // 1 UndoManager transaction!
        };

        psU.getUndoManager().clearUndoHistory();
        EXPECT(!psU.getUndoManager().canUndo());

        // Simulate 10 live drag ticks + 1 gesture commit
        for (int step = 1; step <= 10; ++step)
        {
            const float v = 0.30f + 0.05f * static_cast<float>(step);
            inspector.onMacroLiveChanged(0, v);
            // Zero ValueTree / UndoManager mutations during live drag ticks!
            EXPECT(!psU.getUndoManager().canUndo());
            EXPECT_NEAR(psU.getTrackSynthMacro(0, 0, 0.5f), 0.30f, 1e-4f);
            EXPECT_NEAR(engU.getTrackSynthMacro(0, 0), v, 1e-4f);
        }
        inspector.onMacroGestureCommitted(0, 0.80f);
        EXPECT(psU.getUndoManager().canUndo());
        EXPECT_NEAR(psU.getTrackSynthMacro(0, 0, 0.5f), 0.80f, 1e-4f);
        EXPECT_NEAR(engU.getTrackSynthMacro(0, 0), 0.80f, 1e-4f);

        // Single undo() MUST consume the ENTIRE drag (canUndo becomes false) AND restore 0.30f on BOTH!
        psU.undo();
        EXPECT(!psU.getUndoManager().canUndo());
        EXPECT_NEAR(psU.getTrackSynthMacro(0, 0, 0.5f), 0.30f, 1e-4f);
        EXPECT_NEAR(engU.getTrackSynthMacro(0, 0), 0.30f, 1e-4f);

        // Redo restores 0.80f on BOTH!
        psU.redo();
        EXPECT_NEAR(psU.getTrackSynthMacro(0, 0, 0.5f), 0.80f, 1e-4f);
        EXPECT_NEAR(engU.getTrackSynthMacro(0, 0), 0.80f, 1e-4f);

        psU.removeStateListener(&syncListener);
    }

    // Gate 5: Re-applying cached macros after preset reset works cleanly
    {
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        EXPECT(engine.setTrackSynthMacro(0, 0, 0.88f));
        EXPECT(engine.setTrackSynthMacro(0, 7, 0.72f));
        // Reloading same preset (or preserveCachedMacros=true) re-applies cached macros after candidate->reset()
        EXPECT(tr->loadApolloAnalogPreset("analog:gfunk_whine_lead", true));
        EXPECT_NEAR(engine.getTrackSynthMacro(0, 0), 0.88f, 1e-4f);
        EXPECT_NEAR(engine.getTrackSynthMacro(0, 7), 0.72f, 1e-4f);
        // Switching to a different preset resets macros to the new preset's calibrated defaults
        const auto rhodesDef = mmg::ApolloAnalogSynth::getPresetDefaultMacros("studio:rhodes_mk1");
        EXPECT(tr->loadApolloAnalogPreset("studio:rhodes_mk1", false));
        EXPECT_NEAR(engine.getTrackSynthMacro(0, 0), rhodesDef.tone, 1e-4f);
        EXPECT_NEAR(engine.getTrackSynthMacro(0, 7), rhodesDef.space, 1e-4f);
    }

    std::cout << "  [G7] tone=(" << toneCent[0] << "," << toneCent[1] << "," << toneCent[2] << "Hz)"
              << ", driveRich=(" << driveRich[0] << "," << driveRich[1] << "," << driveRich[2] << ")"
              << ", glideMidHz=(" << glideMidHz[0] << "," << glideMidHz[1] << "," << glideMidHz[2] << ")"
              << ", spaceLr=(" << spaceLr[0] << "," << spaceLr[1] << "," << spaceLr[2] << ")"
              << ", spaceTailGain=" << spaceTailGainDb << " dB"
              << ", zipperRatio=" << zipperRatio << "x"
              << ", mmgRoundTripCorr=" << roundTripCorr
              << ", absentMaxDiff=" << absentMaxDiff << std::endl;
}

void testSlice11PopOutVisualizerScopeAndAiSynthMacros()
{
    std::cout << "[TEST 18] Slice 11 Pop-Out Visualizer, Scope Tap, SYN Button & AI Synth Macros..." << std::endl;

    constexpr double sr = 48000.0;

    // 1) Pop-out layout & Dual Live Visualizer + AI baseline markers & badge
    {
        UI::ApolloSynthInspector inspector;
        const auto defMacros = mmg::ApolloAnalogSynth::getPresetDefaultMacros("analog:gfunk_whine_lead");
        const std::array<float, 8> defArr {
            defMacros.tone, defMacros.resonance, defMacros.drive, defMacros.attack,
            defMacros.release, defMacros.glide, defMacros.breath, defMacros.space
        };
        const std::array<float, 8> aiArr {
            0.48f, 0.28f, 0.20f, 0.14f, 0.44f, 0.68f, 0.56f, 0.34f
        };

        inspector.bindToTrack(0, "Whine Lead", "analog:gfunk_whine_lead", aiArr, defArr, true);
        inspector.setAiBaselineMacros(aiArr, "ai");
        inspector.setPoppedOut(true);
        inspector.setBounds(0, 0, UI::ApolloSynthInspector::kPopOutWidth, UI::ApolloSynthInspector::kPopOutHeight);

        EXPECT(inspector.getPreferredHeight() == 0);
        EXPECT(inspector.areAllMacroSlidersLaidOut());
        EXPECT(inspector.isVisualizerVisible());
        EXPECT(inspector.getVisualizerBounds().getWidth() >= 400);
        EXPECT(inspector.getVisualizerBounds().getHeight() >= 60);
        EXPECT(inspector.hasAiBaselineMacros());
        EXPECT(inspector.getMacroSourceBadgeText() == "AI");

        inspector.setAiBaselineMacros(aiArr, "ai+user");
        EXPECT(inspector.getMacroSourceBadgeText() == "AI+User");

        inspector.setPoppedOut(false);
        EXPECT(inspector.getPreferredHeight() == UI::ApolloSynthInspector::kExpandedHeight);
        EXPECT(!inspector.isVisualizerTimerRunning());
    }

    // 2) Lock-free oscilloscope tap on AudioEngine ch 0
    float scopePeak = 0.0f;
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        auto* tr = engine.getTrack(0);
        EXPECT(tr != nullptr);
        if (tr != nullptr)
        {
            juce::AudioBuffer<float> block(2, 1024);
            block.clear();
            tr->noteOn(67, 0.90f);
            tr->renderNextBlock(block, 0, 1024);
            tr->allNotesOff(false);
        }

        std::array<float, mmg::ApolloAnalogSynth::kScopeBufferSize> scopeBuf {};
        EXPECT(engine.copyTrackSynthScopeSamples(0, scopeBuf.data(), static_cast<int>(scopeBuf.size())));
        bool allFinite = true;
        for (float s : scopeBuf)
        {
            if (!std::isfinite(s))
                allFinite = false;
            scopePeak = juce::jmax(scopePeak, std::abs(s));
        }
        EXPECT(allFinite);
        EXPECT(scopePeak > 1e-4f);
    }

    // 3) Crisp SYN button width (>= 32px) on TrackHeaderComponent
    {
        UI::TrackHeaderComponent header(0);
        header.setSelectedInstrument("analog:gfunk_whine_lead");
        header.setBounds(0, 0, 220, 68);
        EXPECT(header.isSynthInspectorButtonVisible());
        EXPECT(header.getSynthInspectorButtonBounds().getWidth() >= 32);
    }

    // 4) Messages.h synth_macros & motif_diagnostics parsing + .mmg AI baseline round-trip (corr > 0.999)
    const juce::String completeJson =
        "{"
        "\"schema_version\": 1,"
        "\"task_id\": \"task-s11\","
        "\"request_id\": \"req-s11\","
        "\"success\": true,"
        "\"midi_path\": \"song.mid\","
        "\"audio_path\": \"song.wav\","
        "\"synth_macros\": {"
            "\"schema_version\": \"synth_macros_v1\","
            "\"tracks\": [{"
                "\"track_ref\": {\"index\": 0, \"role\": \"lead\", \"name\": \"Whine Lead\"},"
                "\"preset\": \"analog:gfunk_whine_lead\","
                "\"macros\": {"
                    "\"tone\": 0.48, \"resonance\": 0.28, \"drive\": 0.20, \"attack\": 0.14,"
                    "\"release\": 0.44, \"glide\": 0.68, \"breath\": 0.56, \"space\": 0.34"
                "},"
                "\"source\": \"ai\""
            "}]"
        "},"
        "\"motif_diagnostics\": {"
            "\"accepted_roles\": [\"lead\", \"bass\"],"
            "\"fallback_roles\": [],"
            "\"repaired_events_count\": 0,"
            "\"preserved_passing_tones_count\": 1"
        "}"
        "}";

    const auto parsedResult = GenerationResult::fromJson(completeJson);
    EXPECT(parsedResult.success);
    EXPECT(parsedResult.synthMacrosJson.isNotEmpty());
    EXPECT(parsedResult.motifDiagnosticsJson.isNotEmpty());

    // Also verify metadata-nested fallback extraction
    const juce::String metaFallbackJson =
        "{"
        "\"schema_version\": 1,"
        "\"success\": true,"
        "\"metadata\": {"
            "\"synth_macros\": {\"schema_version\": \"synth_macros_v1\", \"tracks\": []},"
            "\"motif_diagnostics\": {\"accepted_roles\": [\"lead\"]}"
        "}"
        "}";
    const auto parsedMeta = GenerationResult::fromJson(metaFallbackJson);
    EXPECT(parsedMeta.synthMacrosJson.isNotEmpty());
    EXPECT(parsedMeta.motifDiagnosticsJson.isNotEmpty());

    const auto specs = GenerationResult::parseAiSynthMacros(parsedResult.synthMacrosJson);
    EXPECT(specs.size() == 1);
    EXPECT(specs[0].preset == "analog:gfunk_whine_lead");
    EXPECT(specs[0].source == "ai");
    EXPECT(specs[0].trackIndex == 0);
    EXPECT(specs[0].trackRole == "lead");
    EXPECT(specs[0].trackName == "Whine Lead");
    EXPECT_NEAR(specs[0].macros[0], 0.48f, 1e-4f);
    EXPECT_NEAR(specs[0].macros[5], 0.68f, 1e-4f);
    EXPECT(specs[0].macrosJson.isNotEmpty());

    ScopedTempDir tmp("apollo_s11_ai_macros");
    const juce::File aiMmg = tmp.dir.getChildFile("AiMacrosRoundTrip.mmg");
    const juce::File wavBefore = tmp.dir.getChildFile("s11_before.wav");
    const juce::File wavAfter  = tmp.dir.getChildFile("s11_after.wav");

    {
        AppState appA;
        auto& psA = appA.getProjectState();
        psA.newProject();
        appA.setBPM(96);
        psA.setPreferLiveMix(true);

        auto t0 = psA.getTrackNode(0);
        t0.setProperty(Project::IDs::name, "Whine Lead", nullptr);
        t0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        t0.setProperty(Project::IDs::instrumentId, specs[0].preset, nullptr);
        for (int i = 0; i < 8; ++i)
            psA.setTrackSynthMacro(0, i, specs[0].macros[static_cast<size_t>(i)], false);
        t0.setProperty(Project::IDs::synthMacroSource, "ai", nullptr);
        t0.setProperty(Project::IDs::synthMacroAiBaseline, specs[0].macrosJson, nullptr);
        psA.addNote(0, 74, 0.0, 1.5, 112);
        psA.addNote(0, 79, 1.5, 1.5, 118);

        EXPECT(appA.saveProjectAs(aiMmg));

        mmg::AudioEngine engBefore;
        engBefore.prepareToPlay(512, sr);
        applyProjectStateCleanReloadToEngine(appA, engBefore, aiMmg);
        EXPECT_NEAR(engBefore.getTrackSynthMacro(0, 0), 0.48f, 1e-4f);
        EXPECT_NEAR(engBefore.getTrackSynthMacro(0, 5), 0.68f, 1e-4f);
        EXPECT(engBefore.renderToWavFile(wavBefore, sr, 24));
    }

    {
        AppState appB;
        EXPECT(appB.loadProject(aiMmg));
        auto& psB = appB.getProjectState();
        auto t0 = psB.findTrackNode(0);
        EXPECT(t0.isValid());
        EXPECT(t0.getProperty(Project::IDs::instrumentId).toString() == "analog:gfunk_whine_lead");
        EXPECT(t0.getProperty(Project::IDs::synthMacroSource).toString() == "ai");
        const juce::String reloadedBaseline = t0.getProperty(Project::IDs::synthMacroAiBaseline).toString();
        EXPECT(reloadedBaseline.isNotEmpty());
        const auto parsedBaseline = juce::JSON::parse(reloadedBaseline);
        EXPECT(parsedBaseline.isObject());
        if (auto* bObj = parsedBaseline.getDynamicObject())
        {
            EXPECT_NEAR(static_cast<double>(bObj->getProperty("tone")), 0.48, 1e-4);
            EXPECT_NEAR(static_cast<double>(bObj->getProperty("glide")), 0.68, 1e-4);
        }
        for (int i = 0; i < 8; ++i)
            EXPECT_NEAR(psB.getTrackSynthMacro(0, i, 0.5f), specs[0].macros[static_cast<size_t>(i)], 1e-4f);

        mmg::AudioEngine engAfter;
        engAfter.prepareToPlay(512, sr);
        applyProjectStateCleanReloadToEngine(appB, engAfter, aiMmg);
        EXPECT(engAfter.renderToWavFile(wavAfter, sr, 24));
    }

    juce::AudioBuffer<float> bufBefore, bufAfter;
    double srBefore = 0.0, srAfter = 0.0;
    EXPECT(readWavFile(wavBefore, bufBefore, srBefore));
    EXPECT(readWavFile(wavAfter, bufAfter, srAfter));
    const double aiRoundTripCorr = PerceptualProbe::measureCorrelation(bufBefore, bufAfter);
    EXPECT(aiRoundTripCorr > 0.999);

    std::cout << "  [Slice 11] scopePeak=" << scopePeak
              << ", aiRoundTripCorr=" << aiRoundTripCorr << std::endl;
}

void testSlice111PopOutDockLifecycleScopeAndCleanFunkHeadroom()
{
    std::cout << "[TEST 19] Slice 11.1 Inspector Pop-Out Callback, Scope Mode Pill & Clean 4-Track Funk Headroom..." << std::endl;

    constexpr double sr = 48000.0;
    ScopedTempDir tmp("apollo_s111_verify");

    int popOutRequests = 0;
    int dockRequests = 0;
    juce::String pillWhenMasterWav;
    juce::String pillWhenLiveMix;

    // -------------------------------------------------------------------------
    // A. ApolloSynthInspector popOutButton.onClick delegation contract (no double-toggle)
    // C. Master WAV vs Live Mix Scope Status Pill
    // -------------------------------------------------------------------------
    {
        UI::ApolloSynthInspector inspector;
        const auto defMacros = mmg::ApolloAnalogSynth::getPresetDefaultMacros("analog:gfunk_whine_lead");
        const std::array<float, 8> defArr {
            defMacros.tone, defMacros.resonance, defMacros.drive, defMacros.attack,
            defMacros.release, defMacros.glide, defMacros.breath, defMacros.space
        };
        inspector.bindToTrack(0, "Whine Lead", "analog:gfunk_whine_lead", defArr, defArr, false);
        inspector.setBounds(0, 0, 1100, UI::ApolloSynthInspector::kExpandedHeight);

        EXPECT(!inspector.isPoppedOut());
        EXPECT(inspector.getPreferredHeight() == 110);

        bool callbackSawUnmutatedState = true;
        inspector.onPopOutToggled = [&](bool desiredPopOut) {
            // popOutButton must NOT flip poppedOut before notifying host callback
            if (inspector.isPoppedOut() == desiredPopOut)
                callbackSawUnmutatedState = false;
            if (desiredPopOut)
            {
                ++popOutRequests;
                inspector.setPoppedOut(true);
                inspector.setBounds(0, 0, UI::ApolloSynthInspector::kPopOutWidth, UI::ApolloSynthInspector::kPopOutHeight);
            }
            else
            {
                ++dockRequests;
                inspector.setPoppedOut(false);
                inspector.setBounds(0, 0, 1100, UI::ApolloSynthInspector::kExpandedHeight);
            }
        };

        inspector.clickPopOutButtonForTest();
        EXPECT(callbackSawUnmutatedState);
        EXPECT(popOutRequests == 1);
        EXPECT(inspector.isPoppedOut());
        EXPECT(inspector.getPreferredHeight() == 0);
        EXPECT(inspector.areAllMacroSlidersLaidOut());
        EXPECT(inspector.isVisualizerVisible());

        inspector.clickPopOutButtonForTest();
        EXPECT(callbackSawUnmutatedState);
        EXPECT(dockRequests == 1);
        EXPECT(!inspector.isPoppedOut());
        EXPECT(inspector.getPreferredHeight() == 110);
        EXPECT(inspector.getBounds().getHeight() >= 100);

        // C. Master WAV vs Live Mix Scope Status Pill
        inspector.setLiveMixActiveProvider([]() { return false; });
        pillWhenMasterWav = inspector.getScopeStatusPillText();
        EXPECT(!inspector.isLiveMixActiveForScope());
        EXPECT(pillWhenMasterWav == "Live Scope active in Live Mix mode");

        inspector.setLiveMixActiveProvider([]() { return true; });
        pillWhenLiveMix = inspector.getScopeStatusPillText();
        EXPECT(inspector.isLiveMixActiveForScope());
        EXPECT(pillWhenLiveMix.isEmpty());
    }

    // -------------------------------------------------------------------------
    // D. Clean 4-Track Funk / G-Funk Ensemble Headroom
    // -------------------------------------------------------------------------
    const juce::File funkBounceWav = tmp.dir.getChildFile("s111_funk_4track_headroom.wav");
    double funkRms = 0.0;
    float funkPeak = 0.0f;
    bool funkAllFinite = true;

    {
        juce::MidiFile funkMidi;
        const int tpq = 480;
        funkMidi.setTicksPerQuarterNote(tpq);

        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(625000), 0.0); // 96 BPM
        tempoSeq.updateMatchedPairs();
        funkMidi.addTrack(tempoSeq);

        // Ch 10 (0-based 9): Acoustic Drum Kit (kick + snare + hi-hat)
        juce::MidiMessageSequence drumSeq;
        drumSeq.addEvent(juce::MidiMessage::textMetaEvent(3, "Drums"), 0.0);
        // Simultaneous kick + snare + hat on beat 0 with bass, 4-note Rhodes chord & lead
        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 36, (juce::uint8)112), 0.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 36), tpq * 0.45);
        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 38, (juce::uint8)104), 0.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 38), tpq * 0.45);
        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 42, (juce::uint8)86), 0.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 42), tpq * 0.35);

        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 38, (juce::uint8)108), tpq * 1.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 38), tpq * 1.45);
        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 42, (juce::uint8)84), tpq * 1.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 42), tpq * 1.35);

        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 36, (juce::uint8)112), tpq * 2.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 36), tpq * 2.45);
        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 42, (juce::uint8)88), tpq * 2.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 42), tpq * 2.35);

        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 36, (juce::uint8)98), tpq * 2.5);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 36), tpq * 2.9);

        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 38, (juce::uint8)110), tpq * 3.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 38), tpq * 3.45);
        drumSeq.addEvent(juce::MidiMessage::noteOn(10, 46, (juce::uint8)86), tpq * 3.0);
        drumSeq.addEvent(juce::MidiMessage::noteOff(10, 46), tpq * 3.8);
        drumSeq.updateMatchedPairs();
        funkMidi.addTrack(drumSeq);

        // Ch 2 (0-based 1): Moog Sub Bass
        juce::MidiMessageSequence bassSeq;
        bassSeq.addEvent(juce::MidiMessage::textMetaEvent(3, "Bass"), 0.0);
        bassSeq.addEvent(juce::MidiMessage::noteOn(2, 36, (juce::uint8)106), 0.0);
        bassSeq.addEvent(juce::MidiMessage::noteOff(2, 36), tpq * 1.75);
        bassSeq.addEvent(juce::MidiMessage::noteOn(2, 39, (juce::uint8)102), tpq * 2.0);
        bassSeq.addEvent(juce::MidiMessage::noteOff(2, 39), tpq * 2.75);
        bassSeq.addEvent(juce::MidiMessage::noteOn(2, 43, (juce::uint8)106), tpq * 3.0);
        bassSeq.addEvent(juce::MidiMessage::noteOff(2, 43), tpq * 3.85);
        bassSeq.updateMatchedPairs();
        funkMidi.addTrack(bassSeq);

        // Ch 3 (0-based 2): Rhodes Mk1 (4-note Cm7 & Fm7 chords)
        juce::MidiMessageSequence keysSeq;
        keysSeq.addEvent(juce::MidiMessage::textMetaEvent(3, "Rhodes"), 0.0);
        const int chord1[4] = { 60, 63, 67, 70 };
        for (int n : chord1)
        {
            keysSeq.addEvent(juce::MidiMessage::noteOn(3, n, (juce::uint8)98), 0.0);
            keysSeq.addEvent(juce::MidiMessage::noteOff(3, n), tpq * 1.9);
        }
        const int chord2[4] = { 65, 68, 72, 75 };
        for (int n : chord2)
        {
            keysSeq.addEvent(juce::MidiMessage::noteOn(3, n, (juce::uint8)96), tpq * 2.0);
            keysSeq.addEvent(juce::MidiMessage::noteOff(3, n), tpq * 3.85);
        }
        keysSeq.updateMatchedPairs();
        funkMidi.addTrack(keysSeq);

        // Ch 4 (0-based 3): G-Funk Whine Lead phrase
        juce::MidiMessageSequence leadSeq;
        leadSeq.addEvent(juce::MidiMessage::textMetaEvent(3, "Lead"), 0.0);
        leadSeq.addEvent(juce::MidiMessage::noteOn(4, 79, (juce::uint8)98), 0.0);
        leadSeq.addEvent(juce::MidiMessage::noteOff(4, 79), tpq * 1.4);
        leadSeq.addEvent(juce::MidiMessage::noteOn(4, 82, (juce::uint8)100), tpq * 1.5);
        leadSeq.addEvent(juce::MidiMessage::noteOff(4, 82), tpq * 2.4);
        leadSeq.addEvent(juce::MidiMessage::noteOn(4, 84, (juce::uint8)102), tpq * 2.5);
        leadSeq.addEvent(juce::MidiMessage::noteOff(4, 84), tpq * 3.85);
        leadSeq.updateMatchedPairs();
        funkMidi.addTrack(leadSeq);

        mmg::AudioEngine mixEngine;
        mixEngine.prepareToPlay(512, sr);
        mixEngine.setNativeBpm(96.0);
        mixEngine.loadMidiData(funkMidi, false);

        while (mixEngine.getNumTracks() <= 9)
            mixEngine.addTrack("Track " + juce::String(mixEngine.getNumTracks() + 1));

        EXPECT(mixEngine.loadTrackInstrument(9, "studio:gm_acoustic_drum_kit"));
        EXPECT(mixEngine.loadTrackInstrument(1, "analog:moog_sub_bass"));
        EXPECT(mixEngine.loadTrackInstrument(2, "studio:rhodes_mk1"));
        EXPECT(mixEngine.loadTrackInstrument(3, "analog:gfunk_whine_lead"));

        EXPECT(mixEngine.setTrackSynthMacro(9, 2, 0.28f)); // drive
        EXPECT(mixEngine.setTrackSynthMacro(1, 2, 0.28f)); // drive
        EXPECT(mixEngine.setTrackSynthMacro(2, 2, 0.24f)); // drive
        EXPECT(mixEngine.setTrackSynthMacro(3, 2, 0.24f)); // drive

        mixEngine.setPreferLiveTracksMix(true);
        EXPECT(mixEngine.renderToWavFile(funkBounceWav, sr, 24));
    }

    juce::AudioBuffer<float> funkBuf;
    double funkSr = 0.0;
    EXPECT(readWavFile(funkBounceWav, funkBuf, funkSr));
    EXPECT(funkBuf.getNumSamples() > 0);
    EXPECT_NEAR(funkSr, sr, 0.1);

    double sumSq = 0.0;
    const int nCh = funkBuf.getNumChannels();
    const int nSamples = funkBuf.getNumSamples();
    int peakSampleIdx = -1;
    float peakAfter10ms = 0.0f;
    const int skip10ms = static_cast<int>(sr * 0.010);
    for (int ch = 0; ch < nCh; ++ch)
    {
        const float* p = funkBuf.getReadPointer(ch);
        for (int i = 0; i < nSamples; ++i)
        {
            const float s = p[i];
            if (!std::isfinite(s))
                funkAllFinite = false;
            const float a = std::abs(s);
            if (a > funkPeak)
            {
                funkPeak = a;
                peakSampleIdx = i;
            }
            if (i >= skip10ms)
                peakAfter10ms = juce::jmax(peakAfter10ms, a);
            sumSq += static_cast<double>(s) * static_cast<double>(s);
        }
    }
    funkRms = std::sqrt(sumSq / static_cast<double>(juce::jmax(1, nCh * nSamples)));

    EXPECT(funkAllFinite);
    EXPECT(funkRms > 0.03);
    EXPECT(funkPeak <= 0.895f);

    const double funkPeakDb = (funkPeak > 1e-9f) ? (20.0 * std::log10(static_cast<double>(funkPeak))) : -120.0;
    std::cout << "  [Slice 11.1] popOutReq=" << popOutRequests
              << ", dockReq=" << dockRequests
              << ", pillOff=\"" << pillWhenMasterWav << "\""
              << ", pillOn=\"" << pillWhenLiveMix << "\""
              << ", funk4TrackRms=" << funkRms
              << ", funk4TrackPeak=" << funkPeak
              << " (" << funkPeakDb << " dBFS @ sample " << peakSampleIdx
              << ", peakAfter10ms=" << peakAfter10ms << ")" << std::endl;
}

//==============================================================================
// [TEST 20] Slice 12: ACP Planner Provider Serialization & Bar-Aligned Neural Stem Audio Track + Live Mix Bounce + .mmg Persistence
//==============================================================================
void testSlice12PlannerProviderAndNeuralStemLiveMixPersistence()
{
    std::cout << "Running [TEST 20] Slice 12 (ACP Planner Provider + Neural Stem Live Mix & .mmg Persistence)..." << std::endl;

    // (a) GenerationRequest::toJson() serializes planner_provider & planner_provider_label when set, and omits when empty
    {
        GenerationRequest reqWithProvider;
        reqWithProvider.requestId = "s12-acp-req-1";
        reqWithProvider.prompt = "warm g-funk west coast beat at 92 bpm";
        reqWithProvider.genre = "g_funk";
        reqWithProvider.bpm = 92;
        reqWithProvider.bars = 8;
        reqWithProvider.plannerProvider = "antigravity_acp";
        reqWithProvider.plannerProviderLabel = "Antigravity CLI (ACP)";

        const auto parsedWith = juce::JSON::parse(reqWithProvider.toJson());
        auto* objWith = parsedWith.getDynamicObject();
        EXPECT(objWith != nullptr);
        if (objWith != nullptr)
        {
            EXPECT(objWith->hasProperty("planner_provider"));
            EXPECT(objWith->hasProperty("planner_provider_label"));
            EXPECT(objWith->getProperty("planner_provider").toString() == "antigravity_acp");
            EXPECT(objWith->getProperty("planner_provider_label").toString() == "Antigravity CLI (ACP)");
        }

        GenerationRequest reqWithoutProvider;
        reqWithoutProvider.requestId = "s12-empty-req-2";
        reqWithoutProvider.prompt = "boom bap 90 bpm";
        reqWithoutProvider.genre = "boom_bap";
        reqWithoutProvider.bpm = 90;
        reqWithoutProvider.bars = 8;

        const auto parsedEmpty = juce::JSON::parse(reqWithoutProvider.toJson());
        auto* objEmpty = parsedEmpty.getDynamicObject();
        EXPECT(objEmpty != nullptr);
        if (objEmpty != nullptr)
        {
            EXPECT(!objEmpty->hasProperty("planner_provider"));
            EXPECT(!objEmpty->hasProperty("planner_provider_label"));
        }
    }

    // (b) Real stereo 44.1 kHz WAV stem placed at startBar=5 (startBeats=16.0, recordedBpm=92.0) -> Live Mix bounce + .mmg round-trip
    ScopedTempDir tmp("slice12_neural_stem");
    constexpr double sr = 44100.0;
    constexpr double stemBpm = 92.0;
    constexpr int startBar = 5;
    constexpr double startBeats = static_cast<double>(startBar - 1) * 4.0; // 16.0 beats
    constexpr double stemDurationSec = 2.6;

    const juce::File stemWav = tmp.dir.getChildFile("neural_lead_stem.wav");
    const juce::File bounceWav = tmp.dir.getChildFile("s12_live_mix_bounce.wav");
    const juce::File projectMmg = tmp.dir.getChildFile("s12_neural_stem_song.mmg");

    {
        const int numStemSamples = static_cast<int>(std::round(stemDurationSec * sr));
        auto stemBuf = makeSineWav(2, numStemSamples, 440.0, sr, 0.45f);
        EXPECT(writeWavFile(stemWav, stemBuf, sr, 24));
        EXPECT(stemWav.existsAsFile());
    }

    double preBar5Rms = 0.0;
    double bar5To6Rms = 0.0;

    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        appState.setBPM(static_cast<int>(stemBpm));

        auto trackNode = ps.addAudioTrack("Neural Lead", 0, true);
        EXPECT(trackNode.isValid());
        EXPECT(Project::ProjectState::isAudioTrack(trackNode));
        const int trackIdx = (int)trackNode.getProperty(Project::IDs::index, -1);
        const int audioTrackId = (int)trackNode.getProperty(Project::IDs::audioTrackId, -1);
        EXPECT(trackIdx >= 0);
        EXPECT(audioTrackId > 0);

        auto clipNode = ps.addAudioClip(trackIdx,
                                        "clip_s12_lead_bar5",
                                        "Neural Lead",
                                        stemWav.getFullPathName(),
                                        startBeats,
                                        stemBpm,
                                        0.0,
                                        stemDurationSec);
        EXPECT(clipNode.isValid());
        EXPECT_NEAR((double)clipNode.getProperty(Project::IDs::startBeats, -1.0), 16.0, 1e-6);
        EXPECT_NEAR((double)clipNode.getProperty(Project::IDs::recordedBpm, -1.0), 92.0, 1e-6);

        // Hydrate audio track + clip into AudioEngine and bounce offline via AudioEngine::renderToWavFile
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        engine.setNativeBpm(stemBpm);
        engine.setPlaybackBpm(stemBpm);
        engine.setPreferLiveTracksMix(true);

        mmg::AudioTrackConfig cfg;
        cfg.trackId = audioTrackId;
        cfg.name = "Neural Lead";
        cfg.volume = 0.9f;
        cfg.pan = 0.0f;
        cfg.isStereoInput = true;
        engine.getAudioTrackEngine().addOrUpdateTrack(cfg);

        mmg::AudioClipData clip;
        clip.id = "clip_s12_lead_bar5";
        clip.name = "Neural Lead";
        clip.filePath = stemWav.getFullPathName();
        clip.startBeats = startBeats;
        clip.recordedBpm = stemBpm;
        clip.sourceOffsetSeconds = 0.0;
        clip.durationSeconds = stemDurationSec;
        engine.getAudioTrackEngine().addClip(audioTrackId, clip, &engine.getAudioFormatManager());
        EXPECT(engine.getAudioTrackEngine().hasAnyClips());

        EXPECT(engine.renderToWavFile(bounceWav, sr, 24));
        EXPECT(bounceWav.existsAsFile());

        juce::AudioBuffer<float> bounced;
        double bounceSr = 0.0;
        EXPECT(readWavFile(bounceWav, bounced, bounceSr));
        EXPECT_NEAR(bounceSr, sr, 0.1);
        EXPECT(bounced.getNumChannels() == 2);

        const double bar5StartSec = startBeats * 60.0 / stemBpm; // ~10.4348s
        const int preEndSample = juce::jmin(bounced.getNumSamples(), static_cast<int>((bar5StartSec - 0.5) * sr));
        const int winStartSample = static_cast<int>((bar5StartSec + 0.15) * sr);
        const int winEndSample = juce::jmin(bounced.getNumSamples(), static_cast<int>((bar5StartSec + 2.15) * sr));
        EXPECT(preEndSample > 0);
        EXPECT(winEndSample > winStartSample + 10000);

        auto measureWindowRms = [&](int s0, int s1) {
            double sumSq = 0.0;
            int count = 0;
            for (int ch = 0; ch < bounced.getNumChannels(); ++ch)
            {
                const float* p = bounced.getReadPointer(ch);
                for (int i = s0; i < s1; ++i)
                {
                    EXPECT(std::isfinite(p[i]));
                    sumSq += static_cast<double>(p[i]) * static_cast<double>(p[i]);
                    ++count;
                }
            }
            return std::sqrt(sumSq / static_cast<double>(juce::jmax(1, count)));
        };

        preBar5Rms = measureWindowRms(0, preEndSample);
        bar5To6Rms = measureWindowRms(winStartSample, winEndSample);
        EXPECT(preBar5Rms < 1e-4);
        EXPECT(bar5To6Rms > 0.05);

        // Save .mmg and reload into a fresh AppState to verify full persistence
        EXPECT(appState.saveProjectAs(projectMmg));
        EXPECT(projectMmg.existsAsFile());
    }

    {
        AppState reloaded;
        EXPECT(reloaded.loadProject(projectMmg));
        auto& rps = reloaded.getProjectState();
        auto mixerNode = rps.getMixerNode();
        EXPECT(mixerNode.isValid());

        bool foundNeuralTrack = false;
        bool foundClip = false;
        juce::String restoredPath;
        double restoredStartBeats = -1.0;
        double restoredRecordedBpm = -1.0;

        for (const auto& child : mixerNode)
        {
            if (!Project::ProjectState::isAudioTrack(child))
                continue;
            if (child.getProperty(Project::IDs::name).toString() == "Neural Lead")
            {
                foundNeuralTrack = true;
                EXPECT((bool)child.getProperty(Project::IDs::stereoInput, false) == true);
                auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
                EXPECT(clipsNode.isValid());
                for (const auto& c : clipsNode)
                {
                    if (c.hasType(Project::IDs::AUDIO_CLIP))
                    {
                        foundClip = true;
                        restoredPath = c.getProperty(Project::IDs::path).toString();
                        restoredStartBeats = (double)c.getProperty(Project::IDs::startBeats, -1.0);
                        restoredRecordedBpm = (double)c.getProperty(Project::IDs::recordedBpm, -1.0);
                    }
                }
            }
        }

        EXPECT(foundNeuralTrack);
        EXPECT(foundClip);
        const juce::File resolvedRestored = juce::File::isAbsolutePath(restoredPath)
            ? juce::File(restoredPath)
            : projectMmg.getParentDirectory().getChildFile(restoredPath);
        EXPECT(resolvedRestored.existsAsFile());
        EXPECT(resolvedRestored.getFileName() == stemWav.getFileName());
        EXPECT_NEAR(restoredStartBeats, 16.0, 1e-6);
        EXPECT_NEAR(restoredRecordedBpm, 92.0, 1e-6);
    }

    std::cout << "  [Slice 12] preBar5Rms=" << preBar5Rms
              << ", bar5To6Rms=" << bar5To6Rms
              << ", startBeats=16.0, recordedBpm=92.0, mmgRoundTrip=OK" << std::endl;
}

//==============================================================================
// [TEST 21] Slice 13 Live Mix Per-Track, Group Bus & Master FX DSP/Lifecycle Gates
//==============================================================================
void testSlice13LiveMixPerTrackBusAndMasterFxParity()
{
    std::cout << "[TEST 21] Slice 13 Live Mix Per-Track, Group Bus & Master FX parity..." << std::endl;
    ScopedTempDir tmp("apollo_slice13_live_fx");
    constexpr double sr = 44100.0;
    constexpr double bpm = 120.0;
    constexpr int tpq = 480;

    auto makeFxUnitVar = [](const juce::String& id,
                            const juce::String& type,
                            bool enabled,
                            std::initializer_list<std::pair<const char*, double>> params) -> juce::var
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("id", id);
        obj->setProperty("type", type);
        obj->setProperty("display_name", type);
        obj->setProperty("enabled", enabled);
        auto* pObj = new juce::DynamicObject();
        for (const auto& kv : params)
            pObj->setProperty(juce::Identifier(kv.first), kv.second);
        obj->setProperty("parameters", juce::var(pObj));
        return juce::var(obj);
    };

    auto makeChainVar = [](std::initializer_list<juce::var> units) -> juce::var
    {
        juce::Array<juce::var> arr;
        for (const auto& u : units)
            arr.add(u);
        return juce::var(arr);
    };

    auto buildMultiTrackSongMidi = [&](bool includeBassAndDrums) -> juce::MidiFile
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(tpq);

        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::llround(60000000.0 / bpm))), 0.0);
        tempoSeq.updateMatchedPairs();
        mf.addTrack(tempoSeq);

        // Track 0 (MIDI ch 1): Melodic bright saw lead (2 short chords, leaving clear tail after beat 3.0 = 1.5s)
        {
            juce::MidiMessageSequence seq;
            const int chord[] = { 60, 64, 67, 72 };
            for (int hit = 0; hit < 2; ++hit)
            {
                const double t0 = hit * 2.0 * tpq;
                const double t1 = (hit * 2.0 + 1.0) * tpq;
                for (int note : chord)
                {
                    seq.addEvent(juce::MidiMessage::noteOn(1, note, (juce::uint8)104), t0);
                    seq.addEvent(juce::MidiMessage::noteOff(1, note), t1);
                }
            }
            // Add end marker at beat 6.0 (3.0s) so dry tail window is consistent
            seq.addEvent(juce::MidiMessage::endOfTrack(), 6.0 * tpq);
            seq.updateMatchedPairs();
            mf.addTrack(seq);
        }

        if (includeBassAndDrums)
        {
            // Track 1 (MIDI ch 2): Sub Bass C2 (36)
            {
                juce::MidiMessageSequence seq;
                for (int hit = 0; hit < 2; ++hit)
                {
                    const double t0 = hit * 2.0 * tpq;
                    const double t1 = (hit * 2.0 + 1.25) * tpq;
                    seq.addEvent(juce::MidiMessage::noteOn(2, 36, (juce::uint8)112), t0);
                    seq.addEvent(juce::MidiMessage::noteOff(2, 36), t1);
                }
                seq.addEvent(juce::MidiMessage::endOfTrack(), 6.0 * tpq);
                seq.updateMatchedPairs();
                mf.addTrack(seq);
            }

            // Track 9 (MIDI ch 10): Kick (36) + Snare (38)
            {
                juce::MidiMessageSequence seq;
                seq.addEvent(juce::MidiMessage::noteOn(10, 36, (juce::uint8)110), 0.0);
                seq.addEvent(juce::MidiMessage::noteOff(10, 36), 0.4 * tpq);
                seq.addEvent(juce::MidiMessage::noteOn(10, 38, (juce::uint8)108), 1.0 * tpq);
                seq.addEvent(juce::MidiMessage::noteOff(10, 38), 1.4 * tpq);
                seq.addEvent(juce::MidiMessage::noteOn(10, 36, (juce::uint8)110), 2.0 * tpq);
                seq.addEvent(juce::MidiMessage::noteOff(10, 36), 2.4 * tpq);
                seq.addEvent(juce::MidiMessage::endOfTrack(), 6.0 * tpq);
                seq.updateMatchedPairs();
                mf.addTrack(seq);
            }
        }

        return mf;
    };

    auto configureStandardThreeTrackEngine = [&](mmg::AudioEngine& engine, const juce::MidiFile& midi)
    {
        engine.prepareToPlay(512, sr);
        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(midi, false);

        while (engine.getNumTracks() <= 9)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        if (auto* t0 = engine.getTrack(0)) { t0->setName("Synth Lead"); t0->setVolume(0.8f); t0->setPan(0.0f); t0->setMute(false); t0->setSolo(false); }
        if (auto* t1 = engine.getTrack(1)) { t1->setName("Sub Bass");   t1->setVolume(0.8f); t1->setPan(0.0f); t1->setMute(false); t1->setSolo(false); }
        if (auto* t9 = engine.getTrack(9)) { t9->setName("Drums");      t9->setVolume(0.8f); t9->setPan(0.0f); t9->setMute(false); t9->setSolo(false); }

        EXPECT(engine.loadTrackInstrument(0, "analog:classic_saw_lead", "Synth Lead"));
        EXPECT(engine.loadTrackInstrument(1, "analog:moog_sub_bass", "Sub Bass"));
        EXPECT(engine.loadTrackInstrument(9, "studio:gm_acoustic_drum_kit", "Drums"));
    };

    auto renderBuffer = [&](mmg::AudioEngine& engine, const juce::String& name) -> juce::AudioBuffer<float>
    {
        juce::File wav = tmp.dir.getChildFile(name + ".wav");
        wav.deleteFile();
        EXPECT(engine.renderToWavFile(wav, sr, 24));
        EXPECT(wav.existsAsFile());
        juce::AudioBuffer<float> buf;
        double outSr = 0.0;
        EXPECT(readWavFile(wav, buf, outSr));
        EXPECT_NEAR(outSr, sr, 0.5);
        EXPECT(PerceptualProbe::allFinite(buf));
        return buf;
    };

    auto computeCommonRmsDeltaDb = [](const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) -> double
    {
        const int n = juce::jmin(a.getNumSamples(), b.getNumSamples());
        const double ra = PerceptualProbe::measureRms(a, 0, n);
        const double rb = PerceptualProbe::measureRms(b, 0, n);
        if (ra <= 1e-12 || rb <= 1e-12)
            return 999.0;
        return std::abs(20.0 * std::log10(rb / ra));
    };

    const auto songAMidi = buildMultiTrackSongMidi(true);

    // -------------------------------------------------------------------------
    // 1. Zero-FX Identity Gate (Empty & Bypassed chains bit-identical to dry)
    // -------------------------------------------------------------------------
    mmg::AudioEngine engine;
    configureStandardThreeTrackEngine(engine, songAMidi);

    const auto dryBaseline = renderBuffer(engine, "s13_dry_baseline");
    const double dryBaselineRms = PerceptualProbe::measureRms(dryBaseline);
    EXPECT(dryBaselineRms > 0.01);

    engine.setMidiTrackFXChain(0, makeChainVar({}));
    engine.setBusFXChain("melodic", makeChainVar({}));
    engine.setBusFXChain("master", makeChainVar({}));
    const auto emptyFxBuf = renderBuffer(engine, "s13_empty_fx");
    const double emptyCorr = PerceptualProbe::measureCorrelation(dryBaseline, emptyFxBuf);
    const double emptyDeltaDb = computeCommonRmsDeltaDb(dryBaseline, emptyFxBuf);
    EXPECT(emptyCorr > 0.99999);
    EXPECT(emptyDeltaDb < 0.001);

    const auto bypassedChain = makeChainVar({
        makeFxUnitVar("eq_byp", "eq", false, { { "high_gain", -18.0 }, { "low_gain", 6.0 } }),
        makeFxUnitVar("rev_byp", "reverb", false, { { "mix", 0.65 }, { "room_size", 0.80 } })
    });
    engine.setMidiTrackFXChain(0, bypassedChain);
    engine.setBusFXChain("melodic", bypassedChain);
    engine.setBusFXChain("master", bypassedChain);
    const auto bypassedFxBuf = renderBuffer(engine, "s13_bypassed_fx");
    const double bypassedCorr = PerceptualProbe::measureCorrelation(dryBaseline, bypassedFxBuf);
    const double bypassedDeltaDb = computeCommonRmsDeltaDb(dryBaseline, bypassedFxBuf);
    EXPECT(bypassedCorr > 0.99999);
    EXPECT(bypassedDeltaDb < 0.001);

    engine.clearAllLiveFxChains();

    // -------------------------------------------------------------------------
    // 2. Per-MIDI-Track FX Isolation & Bypass Gate
    // -------------------------------------------------------------------------
    auto soloOnly = [&](int soloTrackIdx)
    {
        for (int idx : { 0, 1, 9 })
            if (auto* tr = engine.getTrack(idx))
                tr->setSolo(idx == soloTrackIdx);
    };

    soloOnly(0);
    const auto track0Dry = renderBuffer(engine, "s13_t0_dry");
    soloOnly(1);
    const auto track1Dry = renderBuffer(engine, "s13_t1_dry");
    soloOnly(-1);

    const auto track0FxActive = makeChainVar({
        makeFxUnitVar("t0_eq", "eq", true, { { "high_gain", -18.0 }, { "low_gain", 6.0 } }),
        makeFxUnitVar("t0_rev", "reverb", true, { { "mix", 0.65 }, { "room_size", 0.80 } })
    });
    EXPECT(engine.setMidiTrackFXChain(0, track0FxActive));

    // Simultaneous mix measurably changes
    const auto simultaneousWet = renderBuffer(engine, "s13_simultaneous_t0_fx");
    EXPECT(PerceptualProbe::measureCorrelation(dryBaseline, simultaneousWet) < 0.995);

    // Track 0 soloed: spectral tilt (EQ) + reverb tail energy
    soloOnly(0);
    const auto track0Wet = renderBuffer(engine, "s13_t0_wet");
    const int activeLen = static_cast<int>(0.45 * sr);
    const double dryHighMinusLowDb = PerceptualProbe::measureBandRmsDb(track0Dry, sr, 4000.0, 12000.0, 0, activeLen)
                                   - PerceptualProbe::measureBandRmsDb(track0Dry, sr, 80.0, 400.0, 0, activeLen);
    const double wetHighMinusLowDb = PerceptualProbe::measureBandRmsDb(track0Wet, sr, 4000.0, 12000.0, 0, activeLen)
                                   - PerceptualProbe::measureBandRmsDb(track0Wet, sr, 80.0, 400.0, 0, activeLen);
    const double spectralTiltDropDb = dryHighMinusLowDb - wetHighMinusLowDb;
    EXPECT(spectralTiltDropDb > 4.0);

    // Reverb tail after last note release (beat 3.0 = 1.50s -> measure 2.00s..2.80s)
    const int tailStart = static_cast<int>(2.00 * sr);
    const int tailLen = static_cast<int>(0.80 * sr);
    const double dryTailRms = PerceptualProbe::measureRms(track0Dry, tailStart, tailLen);
    const double wetTailRms = PerceptualProbe::measureRms(track0Wet, tailStart, tailLen);
    EXPECT(wetTailRms > dryTailRms * 3.0 + 0.001);

    // Track 1 soloed while Track 0 FX is active: 100% untouched!
    soloOnly(1);
    const auto track1Isolated = renderBuffer(engine, "s13_t1_isolated");
    const double t1IsoCorr = PerceptualProbe::measureCorrelation(track1Dry, track1Isolated);
    const double t1IsoDeltaDb = computeCommonRmsDeltaDb(track1Dry, track1Isolated);
    EXPECT(t1IsoCorr > 0.99999);
    EXPECT(t1IsoDeltaDb < 0.001);

    // Bypass Track 0 FX -> bit-identical dry restored!
    const auto track0FxBypassed = makeChainVar({
        makeFxUnitVar("t0_eq", "eq", false, { { "high_gain", -18.0 }, { "low_gain", 6.0 } }),
        makeFxUnitVar("t0_rev", "reverb", false, { { "mix", 0.65 }, { "room_size", 0.80 } })
    });
    EXPECT(engine.setMidiTrackFXChain(0, track0FxBypassed));
    soloOnly(0);
    const auto track0Bypassed = renderBuffer(engine, "s13_t0_bypassed");
    const double t0BypassCorr = PerceptualProbe::measureCorrelation(track0Dry, track0Bypassed);
    const double t0BypassDeltaDb = computeCommonRmsDeltaDb(track0Dry, track0Bypassed);
    EXPECT(t0BypassCorr > 0.99999);
    EXPECT(t0BypassDeltaDb < 0.001);

    soloOnly(-1);
    engine.clearAllLiveFxChains();

    // -------------------------------------------------------------------------
    // 3. Group Bus (drums, bass, melodic) Routing & Isolation Gate
    // -------------------------------------------------------------------------
    EXPECT(mmg::AudioEngine::classifyTrackBusGroup(9, "Track 10", "") == "drums");
    EXPECT(mmg::AudioEngine::classifyTrackBusGroup(0, "Drums", "studio:gm_acoustic_drum_kit") == "drums");
    EXPECT(mmg::AudioEngine::classifyTrackBusGroup(1, "Sub Bass", "analog:moog_sub_bass") == "bass");
    EXPECT(mmg::AudioEngine::classifyTrackBusGroup(2, "Synth Lead", "analog:classic_saw_lead") == "melodic");

    EXPECT(engine.getTrackBusGroup(0) == "melodic");
    EXPECT(engine.getTrackBusGroup(1) == "bass");
    EXPECT(engine.getTrackBusGroup(9) == "drums");

    soloOnly(9);
    const auto drumsDry = renderBuffer(engine, "s13_drums_dry");
    soloOnly(-1);

    const auto bassCutChain = makeChainVar({
        makeFxUnitVar("bass_eq", "eq", true, { { "low_gain", -18.0 } })
    });
    EXPECT(engine.setBusFXChain("bass", bassCutChain));

    soloOnly(1);
    const auto bassWithBusFx = renderBuffer(engine, "s13_bass_bus_fx");
    const double bassDryRms = PerceptualProbe::measureRms(track1Dry, 0, static_cast<int>(1.5 * sr));
    const double bassWetRms = PerceptualProbe::measureRms(bassWithBusFx, 0, static_cast<int>(1.5 * sr));
    const double bassDropDb = (bassDryRms > 1e-9 && bassWetRms > 1e-9)
        ? (20.0 * std::log10(bassDryRms / bassWetRms)) : 0.0;
    EXPECT(bassDropDb > 4.0);

    // Drums & Melodic soloed while "bass" bus FX is active: bit-identical!
    soloOnly(9);
    const auto drumsWithBassFx = renderBuffer(engine, "s13_drums_with_bass_fx");
    EXPECT(PerceptualProbe::measureCorrelation(drumsDry, drumsWithBassFx) > 0.99999);
    EXPECT(computeCommonRmsDeltaDb(drumsDry, drumsWithBassFx) < 0.001);

    soloOnly(0);
    const auto melodicWithBassFx = renderBuffer(engine, "s13_melodic_with_bass_fx");
    EXPECT(PerceptualProbe::measureCorrelation(track0Dry, melodicWithBassFx) > 0.99999);
    EXPECT(computeCommonRmsDeltaDb(track0Dry, melodicWithBassFx) < 0.001);

    soloOnly(-1);
    engine.clearAllLiveFxChains();

    // -------------------------------------------------------------------------
    // 4. Master Bus FX + .mmg Save -> Switch Song B (Clean-Slate Isolation) -> Reload Song A Parity Gate
    // -------------------------------------------------------------------------
    const juce::File songAMmg = tmp.dir.getChildFile("SongA_LiveFx.mmg");
    const auto masterChainVar = makeChainVar({
        makeFxUnitVar("m_eq", "eq", true, { { "high_gain", -12.0 } }),
        makeFxUnitVar("m_lim", "limiter", false, { { "ceiling", -1.0 } })
    });
    const auto t0RevChainVar = makeChainVar({
        makeFxUnitVar("t0_rev_persist", "reverb", true, { { "mix", 0.55 }, { "room_size", 0.75 } })
    });

    juce::AudioBuffer<float> songA1Buf;
    {
        AppState appA;
        auto& psA = appA.getProjectState();
        psA.newProject();
        appA.setBPM((int)bpm);
        psA.setPreferLiveMix(true);
        psA.setFXChainForBus("master", juce::JSON::toString(masterChainVar, true));
        psA.setTrackFXChainJson(0, juce::JSON::toString(t0RevChainVar, true));
        EXPECT(appA.saveProjectAs(songAMmg));
        EXPECT(songAMmg.existsAsFile());

        EXPECT(engine.setBusFXChainFromJsonString("master", psA.getBusFXChainJson("master")));
        EXPECT(engine.setMidiTrackFXChainFromJsonString(0, psA.getTrackFXChainJson(0)));
        songA1Buf = renderBuffer(engine, "s13_songA_1");
        EXPECT(PerceptualProbe::measureCorrelation(dryBaseline, songA1Buf) < 0.995);
    }

    // Switch to Song B: resetAllTracksToCleanState() -> ZERO FX leak!
    engine.resetAllTracksToCleanState();
    EXPECT(engine.getBusFXChainJson("master").isEmpty());
    EXPECT(engine.getMidiTrackFXChainJson(0).isEmpty());

    const auto songBMidi = buildMultiTrackSongMidi(false);
    engine.setNativeBpm(bpm);
    engine.setPlaybackBpm(bpm);
    engine.setPreferLiveTracksMix(true);
    engine.loadMidiData(songBMidi, false);
    if (auto* t0 = engine.getTrack(0)) { t0->setName("Clean Lead"); t0->setVolume(0.8f); t0->setPan(0.0f); }
    EXPECT(engine.loadTrackInstrument(0, "analog:classic_saw_lead", "Clean Lead"));
    const auto songBAfterReset = renderBuffer(engine, "s13_songB_after_reset");

    mmg::AudioEngine freshEngineB;
    freshEngineB.prepareToPlay(512, sr);
    freshEngineB.setNativeBpm(bpm);
    freshEngineB.setPlaybackBpm(bpm);
    freshEngineB.setPreferLiveTracksMix(true);
    freshEngineB.loadMidiData(songBMidi, false);
    while (freshEngineB.getNumTracks() <= 0)
        freshEngineB.addTrack("Clean Lead");
    if (auto* t0 = freshEngineB.getTrack(0)) { t0->setName("Clean Lead"); t0->setVolume(0.8f); t0->setPan(0.0f); }
    EXPECT(freshEngineB.loadTrackInstrument(0, "analog:classic_saw_lead", "Clean Lead"));
    const auto songBFresh = renderBuffer(freshEngineB, "s13_songB_fresh");

    const double songBLeakCorr = PerceptualProbe::measureCorrelation(songBFresh, songBAfterReset);
    const double songBLeakDeltaDb = computeCommonRmsDeltaDb(songBFresh, songBAfterReset);
    EXPECT(songBLeakCorr > 0.99999);
    EXPECT(songBLeakDeltaDb < 0.001);

    // Reload Song A .mmg into a fresh AppState -> verify JSON booleans & parity render A2
    AppState appAReloaded;
    EXPECT(appAReloaded.loadProject(songAMmg));
    auto& psReloaded = appAReloaded.getProjectState();

    const juce::String reloadedMasterJson = psReloaded.getBusFXChainJson("master");
    const juce::String reloadedTrack0Json = psReloaded.getTrackFXChainJson(0);
    const juce::var masterParsed = juce::JSON::parse(reloadedMasterJson);
    const juce::var track0Parsed = juce::JSON::parse(reloadedTrack0Json);
    EXPECT(masterParsed.isArray() && masterParsed.getArray()->size() == 2);
    if (auto* arr = masterParsed.getArray(); arr != nullptr && arr->size() == 2)
    {
        const juce::var en0 = (*arr)[0].getProperty("enabled", juce::var());
        const juce::var en1 = (*arr)[1].getProperty("enabled", juce::var());
        EXPECT(en0.isBool() && (bool)en0 == true);
        EXPECT(en1.isBool() && (bool)en1 == false);
        auto* p0 = (*arr)[0].getProperty("parameters", juce::var()).getDynamicObject();
        EXPECT(p0 != nullptr);
        if (p0 != nullptr)
            EXPECT_NEAR((double)p0->getProperty("high_gain"), -12.0, 1e-4);
    }
    EXPECT(track0Parsed.isArray() && track0Parsed.getArray()->size() == 1);
    if (auto* arr = track0Parsed.getArray(); arr != nullptr && arr->size() == 1)
    {
        const juce::var en0 = (*arr)[0].getProperty("enabled", juce::var());
        EXPECT(en0.isBool() && (bool)en0 == true);
        EXPECT((*arr)[0].getProperty("type", "").toString() == "reverb");
    }

    engine.resetAllTracksToCleanState();
    configureStandardThreeTrackEngine(engine, songAMidi);
    EXPECT(engine.setBusFXChainFromJsonString("master", reloadedMasterJson));
    EXPECT(engine.setMidiTrackFXChainFromJsonString(0, reloadedTrack0Json));
    const auto songA2Buf = renderBuffer(engine, "s13_songA_2");

    const double reloadCorr = PerceptualProbe::measureCorrelation(songA1Buf, songA2Buf);
    const double reloadDeltaDb = computeCommonRmsDeltaDb(songA1Buf, songA2Buf);
    EXPECT(reloadCorr > 0.999);
    EXPECT(reloadDeltaDb < 0.1);

    engine.collectRetiredLiveFxChains();
    EXPECT(engine.getRetiredLiveFxChainCount() == 0);

    std::cout << "  [Slice 13] zeroFxCorr=" << bypassedCorr
              << ", tiltDropDb=" << spectralTiltDropDb
              << ", tailRatio=" << (wetTailRms / juce::jmax(1e-6, dryTailRms))
              << ", t1IsoCorr=" << t1IsoCorr
              << ", bassDropDb=" << bassDropDb
              << ", songBLeakCorr=" << songBLeakCorr
              << ", reloadCorr=" << reloadCorr
              << ", reloadDeltaDb=" << reloadDeltaDb << " dB" << std::endl;
}

//==============================================================================
// [TEST 22] Slice 14 Non-Destructive Vocal/Stem Audio Import, FX-Aware Bounce & .mmg Persistence
//==============================================================================
void testSlice14NonDestructiveAudioImportFxExportAndPersistence()
{
    std::cout << "[TEST 22] Slice 14 Non-Destructive Vocal/Stem Import, FX-Aware Bounce & .mmg Persistence..." << std::endl;
    ScopedTempDir tmp("apollo_slice14_audio_import");
    constexpr double sr = 44100.0;
    constexpr double bpm = 120.0;
    constexpr int tpq = 480;

    auto makeFxUnitVar = [](const juce::String& id,
                            const juce::String& type,
                            bool enabled,
                            std::initializer_list<std::pair<const char*, double>> params) -> juce::var
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("id", id);
        obj->setProperty("type", type);
        obj->setProperty("display_name", type);
        obj->setProperty("enabled", enabled);
        auto* pObj = new juce::DynamicObject();
        for (const auto& kv : params)
            pObj->setProperty(juce::Identifier(kv.first), kv.second);
        obj->setProperty("parameters", juce::var(pObj));
        return juce::var(obj);
    };

    auto makeChainVar = [](std::initializer_list<juce::var> units) -> juce::var
    {
        juce::Array<juce::var> arr;
        for (const auto& u : units)
            arr.add(u);
        return juce::var(arr);
    };

    auto buildTwoTrackSongMidi = [&]() -> juce::MidiFile
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(tpq);

        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::llround(60000000.0 / bpm))), 0.0);
        tempoSeq.updateMatchedPairs();
        mf.addTrack(tempoSeq);

        // Track 0 (MIDI ch 1): Classic Saw Lead chords across Bar 1 (0..4 beats) and Bar 2 (4..8 beats)
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::textMetaEvent(3, "Saw Lead"), 0.0);
            const int chord[] = { 60, 64, 67 };
            for (int hit = 0; hit < 4; ++hit)
            {
                const double t0 = hit * 2.0 * tpq;
                const double t1 = (hit * 2.0 + 1.25) * tpq;
                for (int n : chord)
                {
                    seq.addEvent(juce::MidiMessage::noteOn(1, n, (juce::uint8)96), t0);
                    seq.addEvent(juce::MidiMessage::noteOff(1, n), t1);
                }
            }
            seq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
            seq.updateMatchedPairs();
            mf.addTrack(seq);
        }

        // Track 1 (MIDI ch 2): Moog Sub Bass across Bar 1 and Bar 2
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::textMetaEvent(3, "Sub Bass"), 0.0);
            for (int hit = 0; hit < 4; ++hit)
            {
                const double t0 = hit * 2.0 * tpq;
                const double t1 = (hit * 2.0 + 1.5) * tpq;
                seq.addEvent(juce::MidiMessage::noteOn(2, 36, (juce::uint8)104), t0);
                seq.addEvent(juce::MidiMessage::noteOff(2, 36), t1);
            }
            seq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
            seq.updateMatchedPairs();
            mf.addTrack(seq);
        }

        return mf;
    };

    auto configureTwoTrackEngine = [&](mmg::AudioEngine& eng, const juce::MidiFile& midi)
    {
        eng.prepareToPlay(512, sr);
        eng.setNativeBpm(bpm);
        eng.setPlaybackBpm(bpm);
        eng.setPreferLiveTracksMix(true);
        eng.loadMidiData(midi, false);

        while (eng.getNumTracks() < 2)
            eng.addTrack("Track " + juce::String(eng.getNumTracks() + 1));

        if (auto* t0 = eng.getTrack(0)) { t0->setName("Saw Lead"); t0->setVolume(0.75f); t0->setPan(0.0f); t0->setMute(false); t0->setSolo(false); }
        if (auto* t1 = eng.getTrack(1)) { t1->setName("Sub Bass"); t1->setVolume(0.75f); t1->setPan(0.0f); t1->setMute(false); t1->setSolo(false); }

        EXPECT(eng.loadTrackInstrument(0, "analog:classic_saw_lead", "Saw Lead"));
        EXPECT(eng.loadTrackInstrument(1, "analog:moog_sub_bass", "Sub Bass"));
    };

    auto renderBuffer = [&](mmg::AudioEngine& eng, const juce::String& name) -> juce::AudioBuffer<float>
    {
        juce::File wav = tmp.dir.getChildFile(name + ".wav");
        wav.deleteFile();
        EXPECT(eng.renderToWavFile(wav, sr, 24));
        EXPECT(wav.existsAsFile());
        juce::AudioBuffer<float> buf;
        double outSr = 0.0;
        EXPECT(readWavFile(wav, buf, outSr));
        EXPECT_NEAR(outSr, sr, 0.5);
        EXPECT(PerceptualProbe::allFinite(buf));
        return buf;
    };

    auto computeCommonRmsDeltaDb = [](const juce::AudioBuffer<float>& a, const juce::AudioBuffer<float>& b) -> double
    {
        const int n = juce::jmin(a.getNumSamples(), b.getNumSamples());
        const double ra = PerceptualProbe::measureRms(a, 0, n);
        const double rb = PerceptualProbe::measureRms(b, 0, n);
        if (ra <= 1e-12 || rb <= 1e-12)
            return 999.0;
        return std::abs(20.0 * std::log10(rb / ra));
    };

    // 1. Generate a 44.1 kHz stereo vocal/stem WAV (1.8s) to import at Bar 2 (startBeats = 4.0 -> 2.0s at 120 BPM)
    constexpr double vocalDurationSec = 1.8;
    constexpr double vocalStartBeats = 4.0;
    const juce::File vocalWav = tmp.dir.getChildFile("imported_vocal_take.wav");
    {
        const int vocalSamples = static_cast<int>(std::round(vocalDurationSec * sr));
        auto vocalBuf = makeSineWav(2, vocalSamples, 587.33, sr, 0.50f);
        EXPECT(writeWavFile(vocalWav, vocalBuf, sr, 24));
        EXPECT(vocalWav.existsAsFile());
    }

    // 2. Build established 2-MIDI-track project with Master EQ (high_gain = -12 dB) + Track 0 Reverb FX
    const auto songAMidi = buildTwoTrackSongMidi();
    const auto masterEqChainVar = makeChainVar({
        makeFxUnitVar("s14_m_eq", "eq", true, { { "high_gain", -12.0 } })
    });
    const auto track0RevChainVar = makeChainVar({
        makeFxUnitVar("s14_t0_rev", "reverb", true, { { "mix", 0.55 }, { "room_size", 0.75 } })
    });
    const juce::String masterEqJson = juce::JSON::toString(masterEqChainVar, true);
    const juce::String track0RevJson = juce::JSON::toString(track0RevChainVar, true);
    const juce::File songAMmg = tmp.dir.getChildFile("SongA_Slice14_VocalImport.mmg");

    mmg::AudioEngine engine;
    configureTwoTrackEngine(engine, songAMidi);
    EXPECT(engine.setBusFXChainFromJsonString("master", masterEqJson));
    EXPECT(engine.setMidiTrackFXChainFromJsonString(0, track0RevJson));

    // Render MIDI + FX baseline BEFORE non-destructive vocal import
    const auto midiFxOnlyBuf = renderBuffer(engine, "s14_midi_fx_before_import");
    const int bar1Start = static_cast<int>(0.05 * sr);
    const int bar1Len = static_cast<int>(1.80 * sr);
    const int vocalWinStart = static_cast<int>(2.15 * sr);
    const int vocalWinLen = static_cast<int>(1.50 * sr);
    const double midiOnlyBar1Rms = PerceptualProbe::measureRms(midiFxOnlyBuf, bar1Start, bar1Len);
    const double midiOnlyBar2Rms = PerceptualProbe::measureRms(midiFxOnlyBuf, vocalWinStart, vocalWinLen);
    EXPECT(midiOnlyBar1Rms > 0.01);
    EXPECT(midiOnlyBar2Rms > 0.01);

    // 3. Build ProjectState for Song A, then non-destructively import vocal WAV at Bar 2 (startBeats = 4.0)
    juce::AudioBuffer<float> songA1Buf;
    {
        AppState appA;
        auto& psA = appA.getProjectState();
        psA.newProject();
        appA.setBPM(static_cast<int>(bpm));
        psA.setPreferLiveMix(true);

        // Configure established 2-MIDI-track mixer entries + FX chains
        auto mixerNode = psA.getMixerNode();
        mixerNode.removeAllChildren(nullptr);
        auto t0Node = psA.addMidiTrack("Saw Lead", "analog:classic_saw_lead");
        auto t1Node = psA.addMidiTrack("Sub Bass", "analog:moog_sub_bass");
        EXPECT(t0Node.isValid() && t1Node.isValid());
        const int t0Idx = (int)t0Node.getProperty(Project::IDs::index, -1);
        const int t1Idx = (int)t1Node.getProperty(Project::IDs::index, -1);
        EXPECT(t0Idx == 0);
        EXPECT(t1Idx == 1);

        psA.setFXChainForBus("master", masterEqJson);
        psA.setTrackFXChainJson(0, track0RevJson);

        // Non-destructive stereo Audio Track + Clip import at Bar 2 (startBeats = 4.0)
        auto vocalTrackNode = psA.addAudioTrack("Lead Vocal", 0, true);
        EXPECT(vocalTrackNode.isValid());
        EXPECT(Project::ProjectState::isAudioTrack(vocalTrackNode));
        const int vocalTrackIdx = (int)vocalTrackNode.getProperty(Project::IDs::index, -1);
        const int vocalAudioTrackId = (int)vocalTrackNode.getProperty(Project::IDs::audioTrackId, -1);
        EXPECT(vocalTrackIdx >= 2);
        EXPECT(vocalAudioTrackId > 0);

        auto vocalClipNode = psA.addAudioClip(vocalTrackIdx,
                                              "clip_s14_vocal_bar2",
                                              "Lead Vocal",
                                              vocalWav.getFullPathName(),
                                              vocalStartBeats,
                                              bpm,
                                              0.0,
                                              vocalDurationSec);
        EXPECT(vocalClipNode.isValid());

        // Assert existing MIDI tracks, synth presets & FX chains are 100% intact in ProjectState AND AudioEngine!
        auto checkT0 = psA.findTrackNode(0);
        auto checkT1 = psA.findTrackNode(1);
        EXPECT(checkT0.isValid() && !Project::ProjectState::isAudioTrack(checkT0));
        EXPECT(checkT1.isValid() && !Project::ProjectState::isAudioTrack(checkT1));
        EXPECT(checkT0.getProperty(Project::IDs::instrumentId).toString() == "analog:classic_saw_lead");
        EXPECT(checkT1.getProperty(Project::IDs::instrumentId).toString() == "analog:moog_sub_bass");
        EXPECT(psA.getBusFXChainJson("master").contains("high_gain"));
        EXPECT(psA.getTrackFXChainJson(0).contains("reverb"));

        // Hydrate ONLY the new Audio Track into engine (non-destructive: clearExisting = false)
        mmg::AudioTrackConfig vocalCfg;
        vocalCfg.trackId = vocalAudioTrackId;
        vocalCfg.name = "Lead Vocal";
        vocalCfg.volume = 0.9f;
        vocalCfg.pan = 0.0f;
        vocalCfg.isStereoInput = true;
        engine.getAudioTrackEngine().addOrUpdateTrack(vocalCfg);

        mmg::AudioClipData vocalClip;
        vocalClip.id = "clip_s14_vocal_bar2";
        vocalClip.name = "Lead Vocal";
        vocalClip.filePath = vocalWav.getFullPathName();
        vocalClip.startBeats = vocalStartBeats;
        vocalClip.recordedBpm = bpm;
        vocalClip.sourceOffsetSeconds = 0.0;
        vocalClip.durationSeconds = vocalDurationSec;
        engine.getAudioTrackEngine().addClip(vocalAudioTrackId, vocalClip, &engine.getAudioFormatManager());

        // Existing AudioEngine MIDI tracks + presets + FX remain 100% untouched!
        EXPECT(engine.getTrackInstrumentId(0) == "analog:classic_saw_lead");
        EXPECT(engine.getTrackInstrumentId(1) == "analog:moog_sub_bass");
        EXPECT(engine.getBusFXChainJson("master").contains("high_gain"));
        EXPECT(engine.getMidiTrackFXChainJson(0).contains("reverb"));
        EXPECT(engine.getAudioTrackEngine().hasAnyClips());

        // Offline bounce MUST contain BOTH MIDI+FX (Bar 1) AND imported vocal/stem (Bar 2 energy increase)
        songA1Buf = renderBuffer(engine, "s14_songA_1_with_vocal");
        const double bar1Rms = PerceptualProbe::measureRms(songA1Buf, bar1Start, bar1Len);
        const double bar2WithVocalRms = PerceptualProbe::measureRms(songA1Buf, vocalWinStart, vocalWinLen);
        EXPECT(bar1Rms > 0.01);
        EXPECT(bar2WithVocalRms > midiOnlyBar2Rms * 1.15);

        // Save Song A .mmg
        EXPECT(appA.saveProjectAs(songAMmg));
        EXPECT(songAMmg.existsAsFile());
    }

    // 4. Switch to Song B (clean-slate reset -> zero vocal clip or FX leak)
    engine.resetAllTracksToCleanState();
    engine.getAudioTrackEngine().clearAllTracks();
    EXPECT(engine.getAudioTrackEngine().getNumTracks() == 0);
    EXPECT(!engine.getAudioTrackEngine().hasAnyClips());
    EXPECT(engine.getBusFXChainJson("master").isEmpty());
    EXPECT(engine.getMidiTrackFXChainJson(0).isEmpty());

    {
        juce::MidiFile songBMidi;
        songBMidi.setTicksPerQuarterNote(tpq);
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        tempoSeq.updateMatchedPairs();
        songBMidi.addTrack(tempoSeq);

        juce::MidiMessageSequence leadSeq;
        leadSeq.addEvent(juce::MidiMessage::noteOn(1, 69, (juce::uint8)90), 0.0);
        leadSeq.addEvent(juce::MidiMessage::noteOff(1, 69), 1.0 * tpq);
        leadSeq.addEvent(juce::MidiMessage::endOfTrack(), 4.0 * tpq);
        leadSeq.updateMatchedPairs();
        songBMidi.addTrack(leadSeq);

        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(songBMidi, false);
        if (auto* t0 = engine.getTrack(0)) { t0->setName("Song B Lead"); t0->setVolume(0.75f); }
        EXPECT(engine.loadTrackInstrument(0, "analog:classic_saw_lead", "Song B Lead"));
        const auto songBBuf = renderBuffer(engine, "s14_songB_clean");
        EXPECT(PerceptualProbe::measureRms(songBBuf, 0, static_cast<int>(0.45 * sr)) > 0.01);
    }

    // 5. Reload Song A .mmg into a fresh AppState -> verify MIDI + synth presets + FX + vocal Audio Track & corr > 0.999
    AppState appAReloaded;
    EXPECT(appAReloaded.loadProject(songAMmg));
    auto& psReloaded = appAReloaded.getProjectState();

    auto rt0 = psReloaded.findTrackNode(0);
    auto rt1 = psReloaded.findTrackNode(1);
    EXPECT(rt0.isValid() && rt0.getProperty(Project::IDs::instrumentId).toString() == "analog:classic_saw_lead");
    EXPECT(rt1.isValid() && rt1.getProperty(Project::IDs::instrumentId).toString() == "analog:moog_sub_bass");

    const juce::String reloadedMasterJson = psReloaded.getBusFXChainJson("master");
    const juce::String reloadedTrack0Json = psReloaded.getTrackFXChainJson(0);
    EXPECT(reloadedMasterJson.contains("high_gain"));
    EXPECT(reloadedTrack0Json.contains("reverb"));

    bool foundVocalTrack = false;
    int restoredVocalAudioId = -1;
    juce::File restoredVocalFile;
    double restoredStartBeats = -1.0;
    double restoredRecordedBpm = -1.0;
    double restoredDurationSec = 0.0;

    auto reloadedMixer = psReloaded.getMixerNode();
    for (const auto& child : reloadedMixer)
    {
        if (!Project::ProjectState::isAudioTrack(child))
            continue;
        if (child.getProperty(Project::IDs::name).toString() == "Lead Vocal")
        {
            foundVocalTrack = true;
            restoredVocalAudioId = (int)child.getProperty(Project::IDs::audioTrackId, -1);
            EXPECT((bool)child.getProperty(Project::IDs::stereoInput, false) == true);
            auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
            if (clipsNode.isValid())
            {
                for (const auto& c : clipsNode)
                {
                    if (c.hasType(Project::IDs::AUDIO_CLIP))
                    {
                        const juce::String p = c.getProperty(Project::IDs::path).toString();
                        restoredVocalFile = juce::File::isAbsolutePath(p)
                            ? juce::File(p)
                            : songAMmg.getParentDirectory().getChildFile(p);
                        restoredStartBeats = (double)c.getProperty(Project::IDs::startBeats, -1.0);
                        restoredRecordedBpm = (double)c.getProperty(Project::IDs::recordedBpm, -1.0);
                        restoredDurationSec = (double)c.getProperty(Project::IDs::durationSeconds, 0.0);
                    }
                }
            }
        }
    }

    EXPECT(foundVocalTrack);
    EXPECT(restoredVocalAudioId > 0);
    EXPECT(restoredVocalFile.existsAsFile());
    EXPECT_NEAR(restoredStartBeats, 4.0, 1e-6);
    EXPECT_NEAR(restoredRecordedBpm, 120.0, 1e-6);

    // Re-hydrate engine cleanly from reloaded Song A and verify deterministic bounce parity (corr > 0.999)
    engine.resetAllTracksToCleanState();
    engine.getAudioTrackEngine().clearAllTracks();
    configureTwoTrackEngine(engine, songAMidi);
    EXPECT(engine.setBusFXChainFromJsonString("master", reloadedMasterJson));
    EXPECT(engine.setMidiTrackFXChainFromJsonString(0, reloadedTrack0Json));

    mmg::AudioTrackConfig restoredCfg;
    restoredCfg.trackId = restoredVocalAudioId;
    restoredCfg.name = "Lead Vocal";
    restoredCfg.volume = 0.9f;
    restoredCfg.pan = 0.0f;
    restoredCfg.isStereoInput = true;
    engine.getAudioTrackEngine().addOrUpdateTrack(restoredCfg);

    mmg::AudioClipData restoredClip;
    restoredClip.id = "clip_s14_vocal_bar2";
    restoredClip.name = "Lead Vocal";
    restoredClip.filePath = restoredVocalFile.getFullPathName();
    restoredClip.startBeats = restoredStartBeats;
    restoredClip.recordedBpm = restoredRecordedBpm;
    restoredClip.sourceOffsetSeconds = 0.0;
    restoredClip.durationSeconds = restoredDurationSec;
    engine.getAudioTrackEngine().addClip(restoredVocalAudioId, restoredClip, &engine.getAudioFormatManager());

    const auto songA2Buf = renderBuffer(engine, "s14_songA_2_reloaded");
    const double reloadCorr = PerceptualProbe::measureCorrelation(songA1Buf, songA2Buf);
    const double reloadDeltaDb = computeCommonRmsDeltaDb(songA1Buf, songA2Buf);
    EXPECT(reloadCorr > 0.999);
    EXPECT(reloadDeltaDb < 0.1);

    std::cout << "  [Slice 14] bar1Rms=" << PerceptualProbe::measureRms(songA1Buf, bar1Start, bar1Len)
              << ", bar2MidiOnlyRms=" << midiOnlyBar2Rms
              << ", bar2WithVocalRms=" << PerceptualProbe::measureRms(songA1Buf, vocalWinStart, vocalWinLen)
              << ", reloadCorr=" << reloadCorr
              << ", reloadDeltaDb=" << reloadDeltaDb << " dB" << std::endl;
}

//==============================================================================
// [TEST 23] Slice 15 Rhythm-Bed Conditioning Gates (G15-3b, G15-1, G15-2, G15-3)
//==============================================================================
double measureGoertzelDb(const juce::AudioBuffer<float>& buf,
                         double sr,
                         double targetHz,
                         int startSample,
                         int numSamples)
{
    const int n = juce::jmin(numSamples, buf.getNumSamples() - startSample);
    if (n <= 0 || buf.getNumChannels() <= 0)
        return -140.0;

    const double omega = juce::MathConstants<double>::twoPi * targetHz / sr;
    const double coeff = 2.0 * std::cos(omega);
    double s0 = 0.0, s1 = 0.0, s2 = 0.0;
    for (int i = 0; i < n; ++i)
    {
        double sample = 0.0;
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            sample += static_cast<double>(buf.getSample(ch, startSample + i));
        sample /= static_cast<double>(buf.getNumChannels());

        const double w = 0.5 * (1.0 - std::cos(juce::MathConstants<double>::twoPi * static_cast<double>(i)
                                               / static_cast<double>(juce::jmax(1, n - 1))));
        s0 = sample * w + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }

    const double power = juce::jmax(s1 * s1 + s2 * s2 - coeff * s1 * s2, 0.0);
    const double mag = std::sqrt(power) / juce::jmax(1.0, static_cast<double>(n) * 0.25);
    return 20.0 * std::log10(juce::jmax(mag, 1e-7));
}

void testSlice15RhythmBedConditioningGates()
{
    std::cout << "[TEST 23] Slice 15 Rhythm-Bed Conditioning Gates (G15-3b, G15-1, G15-2, G15-3)..." << std::endl;

    ScopedTempDir tmp("apollo_s15_bed_gates");
    constexpr double sr = 44100.0;
    constexpr double bpm = 120.0;
    constexpr int tpq = 480;

    // -------------------------------------------------------------------------
    // G15-3b: Deterministic whole-word stem role matcher (exhaustive table)
    // -------------------------------------------------------------------------
    {
        // Lead matches
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Whine Lead", "", "lead") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead", "", "lead") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Neural Lead", "", "lead") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 1", "analog:classic_saw_lead", "lead") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Solo", "", "lead") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 3", "gm_program:80", "lead") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("LD1", "", "lead") == true);

        // Lead non-matches (whole-word, vocal guard, drum/bass/keys guards, empty role)
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Leadership", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Pleading", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Drums", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Bass", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Rhodes Keys", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead Vocal", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Backing Vocals", "", "lead") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead", "", "") == false);

        // Solo
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Guitar Solo", "", "solo") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Whine Lead", "", "solo") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead Vocal", "", "solo") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Rhodes Keys", "", "solo") == false);

        // Vocal texture
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead Vocal", "", "vocal_texture") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Backing Vocals", "", "vocal_texture") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Choir Aahs", "", "vocal_texture") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 4", "studio:vocal_choir_pad", "vocal_texture") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Whine Lead", "", "vocal_texture") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Bass", "", "vocal_texture") == false);

        // Strings
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Orchestral Strings", "", "strings") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Violin Section", "", "strings") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 5", "gm_program:48", "strings") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("String Pad", "", "strings") == false);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Acoustic Guitar", "", "strings") == false);

        // Pad
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Warm Pad", "", "pad") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Ambient Atmos", "", "pad") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 6", "gm_program:89", "pad") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead Vocal", "", "pad") == false);

        // Brass
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Brass Stabs", "", "brass") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Horn Section", "", "brass") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Alto Sax", "", "brass") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 7", "gm_program:61", "brass") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Whine Lead", "", "brass") == false);

        // Guitar
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Electric Guitar", "", "guitar") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 8", "studio:acoustic_guitar", "guitar") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Track 8", "gm_program:25", "guitar") == true);
        EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Bass Guitar", "", "guitar") == false);

        // Drums NEVER matched for ANY role
        const char* allRoles[] = { "lead", "solo", "vocal_texture", "strings", "pad", "brass", "guitar" };
        for (const char* role : allRoles)
        {
            EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Drums", "midi:drums", role) == false);
            EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Lead Drums", "midi:drums", role) == false);
            EXPECT(mmg::AudioEngine::doesTrackMatchStemRole("Drum Kit", "studio:gm_808_drum_kit", role) == false);
        }
    }

    // Helper: build 4-track distinct-band MIDI (Drums ch 10, Bass ~61.7 Hz ch 1, Keys ~523.3 Hz ch 2, Whine Lead ~2489 Hz ch 3)
    auto buildFourTrackDistinctBandMidi = [&]() -> juce::MidiFile
    {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);

        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        tempoSeq.updateMatchedPairs();
        midi.addTrack(tempoSeq);

        auto addSustainedChannel = [&](int ch1Based, int midiNote, int vel)
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(ch1Based, midiNote, static_cast<juce::uint8>(vel)), 0.5 * tpq);
            seq.addEvent(juce::MidiMessage::noteOff(ch1Based, midiNote), 3.75 * tpq);
            seq.addEvent(juce::MidiMessage::noteOn(ch1Based, midiNote, static_cast<juce::uint8>(vel)), 4.5 * tpq);
            seq.addEvent(juce::MidiMessage::noteOff(ch1Based, midiNote), 7.75 * tpq);
            seq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
            seq.updateMatchedPairs();
            midi.addTrack(seq);
        };

        addSustainedChannel(1, 35, 92);  // Bass: B1 = 61.735 Hz
        addSustainedChannel(2, 72, 90);  // Keys: C5 = 523.251 Hz
        addSustainedChannel(3, 99, 100); // Whine Lead: D#7 = 2489.016 Hz

        juce::MidiMessageSequence drumSeq;
        for (int bar = 0; bar < 2; ++bar)
        {
            const double hitTick = static_cast<double>(bar * 4) * tpq;
            drumSeq.addEvent(juce::MidiMessage::noteOn(10, 36, static_cast<juce::uint8>(105)), hitTick);
            drumSeq.addEvent(juce::MidiMessage::noteOff(10, 36), hitTick + 0.25 * tpq);
            drumSeq.addEvent(juce::MidiMessage::noteOn(10, 42, static_cast<juce::uint8>(85)), hitTick);
            drumSeq.addEvent(juce::MidiMessage::noteOff(10, 42), hitTick + 0.125 * tpq);
        }
        drumSeq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
        drumSeq.updateMatchedPairs();
        midi.addTrack(drumSeq);

        return midi;
    };

    auto configureFourTrackEngine = [&](mmg::AudioEngine& engine, const juce::MidiFile& midi)
    {
        engine.resetAllTracksToCleanState();
        engine.getAudioTrackEngine().clearAllTracks();
        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(midi, false);

        while (engine.getNumTracks() <= 9)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        // Use pure sine DefaultSynth for distinct non-overlapping tonal bands + built-in 808 drum kit
        auto setupSineTrack = [&](int idx, const char* name, float vol)
        {
            engine.loadTrackInstrument(idx, "");
            engine.setTrackDefaultSynthWaveform(idx, mmg::AudioEngine::DefaultSynthWaveform::Sine);
            engine.setTrackDefaultSynthParam(idx, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
            engine.setTrackDefaultSynthParam(idx, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
            engine.setTrackDefaultSynthParam(idx, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds, 0.02f);
            if (auto* tr = engine.getTrack(idx))
            {
                tr->setName(name);
                tr->setVolume(vol);
                tr->setPan(0.0f);
                tr->setMute(false);
                tr->setSolo(false);
            }
        };

        setupSineTrack(0, "Bass", 0.22f);
        setupSineTrack(1, "Keys", 0.20f);
        setupSineTrack(2, "Whine Lead", 0.25f);
        if (auto* aux = engine.getTrack(3))
        {
            aux->setName("Muted Aux");
            aux->setMute(true);
            aux->setSolo(false);
        }

        EXPECT(engine.loadTrackInstrument(9, "studio:gm_808_drum_kit", "Drums"));
        if (auto* dr = engine.getTrack(9))
        {
            dr->setName("Drums");
            dr->setVolume(0.30f);
            dr->setPan(0.0f);
            dr->setMute(false);
            dr->setSolo(false);
        }
    };

    // -------------------------------------------------------------------------
    // G15-1: 4-track distinct-band isolation & exact pre/post live state equality
    // -------------------------------------------------------------------------
    double g15_1LeadDropDb = 0.0;
    double g15_1BassDeltaDb = 0.0;
    double g15_1KeysDeltaDb = 0.0;
    double g15_1DrumDeltaDb = 0.0;
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.setPreferLiveMix(true);
        auto tBass = ps.addMidiTrack("Bass", "default_sine");
        auto tKeys = ps.addMidiTrack("Keys", "default_sine");
        auto tLead = ps.addMidiTrack("Whine Lead", "analog:classic_saw_lead");
        auto tAux  = ps.addMidiTrack("Muted Aux", "default_sine");
        ps.setTrackMute((int)tAux.getProperty(Project::IDs::index), true);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        const auto midi = buildFourTrackDistinctBandMidi();
        configureFourTrackEngine(engine, midi);
        engine.setPlaybackPosition(1.234, true);

        // Snapshot all pre-call state
        const int numTracksBefore = engine.getNumTracks();
        std::vector<bool> mutedBefore(static_cast<size_t>(numTracksBefore), false);
        std::vector<bool> soloedBefore(static_cast<size_t>(numTracksBefore), false);
        for (int i = 0; i < numTracksBefore; ++i)
        {
            if (auto* tr = engine.getTrack(i))
            {
                mutedBefore[static_cast<size_t>(i)] = tr->isMuted();
                soloedBefore[static_cast<size_t>(i)] = tr->isSoloed();
            }
        }
        const bool playingBefore = engine.isPlaying();
        const double posBefore = engine.getPlaybackPosition();
        const bool preferLiveBefore = engine.isPreferLiveTracksMix();
        const bool psPreferLiveBefore = ps.getPreferLiveMix();
        const bool psBassMuteBefore = (bool)tBass.getProperty(Project::IDs::mute, false);
        const bool psKeysMuteBefore = (bool)tKeys.getProperty(Project::IDs::mute, false);
        const bool psLeadMuteBefore = (bool)tLead.getProperty(Project::IDs::mute, false);
        const bool psAuxMuteBefore  = (bool)tAux.getProperty(Project::IDs::mute, false);

        const juce::File refWav = tmp.dir.getChildFile("g15_1_ref.wav");
        const juce::File bedWav = tmp.dir.getChildFile("g15_1_bed.wav");
        mmg::AudioEngine::ConditioningBedResult refRes, bedRes;

        EXPECT(engine.renderConditioningBedWav(refWav, 1, 2, {}, &refRes, sr, 16, bpm));
        EXPECT(engine.renderConditioningBedWav(bedWav, 1, 2, "lead", &bedRes, sr, 16, bpm));

        EXPECT(bedRes.ok);
        EXPECT(bedRes.matchedMidiTrackCount == 1);
        EXPECT(bedRes.mutedTrackNames.contains("Whine Lead"));
        EXPECT(!bedRes.fellBackToFullMix);

        // Verify EXACT pre/post equality of every live track & ProjectState field
        EXPECT(engine.getNumTracks() == numTracksBefore);
        for (int i = 0; i < numTracksBefore; ++i)
        {
            if (auto* tr = engine.getTrack(i))
            {
                EXPECT(tr->isMuted() == mutedBefore[static_cast<size_t>(i)]);
                EXPECT(tr->isSoloed() == soloedBefore[static_cast<size_t>(i)]);
            }
        }
        EXPECT(engine.isPlaying() == playingBefore);
        EXPECT_NEAR(engine.getPlaybackPosition(), posBefore, 1e-9);
        EXPECT(engine.isPreferLiveTracksMix() == preferLiveBefore);
        EXPECT(ps.getPreferLiveMix() == psPreferLiveBefore);
        EXPECT((bool)tBass.getProperty(Project::IDs::mute, false) == psBassMuteBefore);
        EXPECT((bool)tKeys.getProperty(Project::IDs::mute, false) == psKeysMuteBefore);
        EXPECT((bool)tLead.getProperty(Project::IDs::mute, false) == psLeadMuteBefore);
        EXPECT((bool)tAux.getProperty(Project::IDs::mute, false) == psAuxMuteBefore);

        juce::AudioBuffer<float> refBuf, bedBuf;
        double refSr = 0.0, bedSr = 0.0;
        EXPECT(readWavFile(refWav, refBuf, refSr));
        EXPECT(readWavFile(bedWav, bedBuf, bedSr));
        EXPECT(refBuf.getNumSamples() == 176400);
        EXPECT(bedBuf.getNumSamples() == 176400);

        const int tonalStart = static_cast<int>(0.60 * sr);
        const int tonalLen   = static_cast<int>(1.10 * sr);
        const double refBassDb = measureGoertzelDb(refBuf, sr, 61.735, tonalStart, tonalLen);
        const double bedBassDb = measureGoertzelDb(bedBuf, sr, 61.735, tonalStart, tonalLen);
        const double refKeysDb = measureGoertzelDb(refBuf, sr, 523.251, tonalStart, tonalLen);
        const double bedKeysDb = measureGoertzelDb(bedBuf, sr, 523.251, tonalStart, tonalLen);
        const double refLeadDb = measureGoertzelDb(refBuf, sr, 2489.016, tonalStart, tonalLen);
        const double bedLeadDb = measureGoertzelDb(bedBuf, sr, 2489.016, tonalStart, tonalLen);

        g15_1LeadDropDb  = refLeadDb - bedLeadDb;
        g15_1BassDeltaDb = std::abs(bedBassDb - refBassDb);
        g15_1KeysDeltaDb = std::abs(bedKeysDb - refKeysDb);

        const int drumLen = static_cast<int>(0.20 * sr);
        const double refDrumRms = PerceptualProbe::measureRms(refBuf, 0, drumLen);
        const double bedDrumRms = PerceptualProbe::measureRms(bedBuf, 0, drumLen);
        g15_1DrumDeltaDb = std::abs(20.0 * std::log10(juce::jmax(bedDrumRms, 1e-9) / juce::jmax(refDrumRms, 1e-9)));

        EXPECT(refLeadDb > -35.0);
        EXPECT(g15_1LeadDropDb >= 25.0);
        EXPECT(g15_1BassDeltaDb <= 0.5);
        EXPECT(g15_1KeysDeltaDb <= 0.5);
        EXPECT(bedDrumRms > 0.01);
        EXPECT(g15_1DrumDeltaDb <= 0.5);
    }

    // -------------------------------------------------------------------------
    // G15-2: Bar 5..8 @ 120 BPM (352,800 frames), pre-roll sustain, onset <= 2 samples,
    //        active Master FX tail trimmed, peak <= 0.7079f + 1e-4f, |mean| < 1e-4, finite
    // -------------------------------------------------------------------------
    int g15_2OnsetSample = -1;
    double g15_2PreRollRms = 0.0;
    float g15_2Peak = 0.0f;
    double g15_2MaxAbsMean = 0.0;
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);

        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);

        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        tempoSeq.updateMatchedPairs();
        midi.addTrack(tempoSeq);

        // Bar 3 Beat 1 (beat 8.0) -> Bar 9 Beat 1 (beat 32.0): sustaining pad across Bar 5..8
        juce::MidiMessageSequence padSeq;
        padSeq.addEvent(juce::MidiMessage::noteOn(1, 60, static_cast<juce::uint8>(96)), 8.0 * tpq);
        padSeq.addEvent(juce::MidiMessage::noteOff(1, 60), 33.0 * tpq);
        padSeq.addEvent(juce::MidiMessage::endOfTrack(), 34.0 * tpq);
        padSeq.updateMatchedPairs();
        midi.addTrack(padSeq);

        // Bar 5 Beat 1 (beat 16.0): sharp 10 ms 3-voice chord hit (exceeds 0.7079f pre-cap, tests 0 head fade & onset <= 2)
        juce::MidiMessageSequence hitSeq;
        for (int n : { 69, 76, 81 })
        {
            hitSeq.addEvent(juce::MidiMessage::noteOn(2, n, static_cast<juce::uint8>(127)), 16.0 * tpq);
            hitSeq.addEvent(juce::MidiMessage::noteOff(2, n), 16.02 * tpq);
        }
        hitSeq.addEvent(juce::MidiMessage::endOfTrack(), 34.0 * tpq);
        hitSeq.updateMatchedPairs();
        midi.addTrack(hitSeq);

        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(midi, false);

        while (engine.getNumTracks() < 2)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        engine.loadTrackInstrument(0, "");
        engine.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
        engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr0 = engine.getTrack(0)) { tr0->setName("Warm Pad"); tr0->setVolume(0.18f); }

        engine.loadTrackInstrument(1, "");
        engine.setTrackDefaultSynthWaveform(1, mmg::AudioEngine::DefaultSynthWaveform::Square);
        engine.setTrackDefaultSynthParam(1, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.0f);
        engine.setTrackDefaultSynthParam(1, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        engine.setTrackDefaultSynthParam(1, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds, 0.002f);
        if (auto* tr1 = engine.getTrack(1)) { tr1->setName("Drums"); tr1->setVolume(1.0f); }

        // Activate a Master FX chain with reverb (must NOT extend frame count beyond 352,800)
        const juce::String masterFxJson = R"json([
            {"id":"s15_m_rev","type":"reverb","enabled":true,"parameters":{"room_size":0.7,"damping":0.4,"wet":0.25,"dry":0.85}}
        ])json";
        EXPECT(engine.setBusFXChainFromJsonString("master", masterFxJson));

        const juce::File bar58Wav = tmp.dir.getChildFile("g15_2_bar5_8.wav");
        mmg::AudioEngine::ConditioningBedResult res;
        EXPECT(engine.renderConditioningBedWav(bar58Wav, 5, 4, {}, &res, sr, 16, bpm));
        EXPECT(res.ok);
        EXPECT(res.numFramesWritten == 352800);

        juce::AudioBuffer<float> buf;
        double outSr = 0.0;
        EXPECT(readWavFile(bar58Wav, buf, outSr));
        EXPECT(buf.getNumSamples() == 352800);
        EXPECT_NEAR(outSr, sr, 1e-3);
        EXPECT(PerceptualProbe::allFinite(buf));

        // Peak <= 0.7079f + 1e-4f and per-channel |mean| < 1e-4
        g15_2Peak = static_cast<float>(PerceptualProbe::measurePeak(buf));
        EXPECT(g15_2Peak > 0.50f);
        EXPECT(g15_2Peak <= 0.7079f + 1e-4f);

        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        {
            double sum = 0.0;
            const float* ptr = buf.getReadPointer(ch);
            for (int i = 0; i < buf.getNumSamples(); ++i)
                sum += static_cast<double>(ptr[i]);
            const double absMean = std::abs(sum / static_cast<double>(buf.getNumSamples()));
            g15_2MaxAbsMean = juce::jmax(g15_2MaxAbsMean, absMean);
            EXPECT(absMean < 1e-4);
        }

        // First-50ms pre-rolled sustain check (verify pad-only pass at Bar 5 Beat 1 [0..50ms] RMS > 0.01)
        if (auto* tr1 = engine.getTrack(1))
            tr1->setMute(true);
        const juce::File padOnlyWav = tmp.dir.getChildFile("g15_2_pad_only.wav");
        mmg::AudioEngine::ConditioningBedResult padRes;
        EXPECT(engine.renderConditioningBedWav(padOnlyWav, 5, 4, {}, &padRes, sr, 16, bpm));
        juce::AudioBuffer<float> padBuf;
        double padSr = 0.0;
        EXPECT(readWavFile(padOnlyWav, padBuf, padSr));
        g15_2PreRollRms = PerceptualProbe::measureRms(padBuf, 0, static_cast<int>(0.05 * sr));
        EXPECT(g15_2PreRollRms > 0.01);

        // Clean onset check on Bar 5 Beat 1 hit (mute pad -> pure hit starts at sample <= 2, 0 head fade)
        if (auto* tr0 = engine.getTrack(0)) tr0->setMute(true);
        if (auto* tr1 = engine.getTrack(1)) tr1->setMute(false);
        const juce::File onsetWav = tmp.dir.getChildFile("g15_2_onset.wav");
        mmg::AudioEngine::ConditioningBedResult onsetRes;
        EXPECT(engine.renderConditioningBedWav(onsetWav, 5, 4, {}, &onsetRes, sr, 16, bpm));
        juce::AudioBuffer<float> onsetBuf;
        double onsetSr = 0.0;
        EXPECT(readWavFile(onsetWav, onsetBuf, onsetSr));
        for (int i = 0; i < juce::jmin(128, onsetBuf.getNumSamples()); ++i)
        {
            const float a = juce::jmax(std::abs(onsetBuf.getSample(0, i)), std::abs(onsetBuf.getSample(1, i)));
            if (a > 0.05f)
            {
                g15_2OnsetSample = i;
                break;
            }
        }
        EXPECT(g15_2OnsetSample >= 0 && g15_2OnsetSample <= 2);
    }

    // -------------------------------------------------------------------------
    // G15-3: (a) Master WAV override, (b) Master-WAV-only slice,
    //        (c) Single-track safety guard, (d) No-match fallback
    // -------------------------------------------------------------------------
    double g15_3aBedLeadDb = 0.0;
    double g15_3bSliceCorr = 0.0;
    {
        // (a) preferLiveMix == false + Master WAV with loud 2.5 kHz tone + MIDI tracks
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.setPreferLiveMix(false);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        const auto midi = buildFourTrackDistinctBandMidi();
        configureFourTrackEngine(engine, midi);

        // Reference unmuted MIDI render
        const juce::File unmutedRefWav = tmp.dir.getChildFile("g15_3a_midi_ref.wav");
        mmg::AudioEngine::ConditioningBedResult unmutedRefRes;
        EXPECT(engine.renderConditioningBedWav(unmutedRefWav, 1, 2, {}, &unmutedRefRes, sr, 16, bpm));
        juce::AudioBuffer<float> unmutedRefBuf;
        double refSr = 0.0;
        EXPECT(readWavFile(unmutedRefWav, unmutedRefBuf, refSr));
        const int tonalStart = static_cast<int>(0.60 * sr);
        const int tonalLen   = static_cast<int>(1.10 * sr);
        const double refLeadDb = measureGoertzelDb(unmutedRefBuf, sr, 2489.016, tonalStart, tonalLen);

        // Load loud 2.5 kHz Master WAV and switch to Master WAV mode (preferLiveMix == false)
        const juce::File masterToneWav = tmp.dir.getChildFile("g15_3a_master_2k5.wav");
        EXPECT(writeWavFile(masterToneWav, makeSineWav(2, static_cast<int>(sr * 6.0), 2489.016, sr, 0.75f), sr, 16));
        EXPECT(engine.loadAudioFile(masterToneWav));
        engine.setPreferLiveTracksMix(false);
        EXPECT(engine.isPreferLiveTracksMix() == false);
        EXPECT(engine.hasAudioFileLoaded() == true);

        const juce::File bedWav = tmp.dir.getChildFile("g15_3a_bed.wav");
        mmg::AudioEngine::ConditioningBedResult bedRes;
        EXPECT(engine.renderConditioningBedWav(bedWav, 1, 2, "lead", &bedRes, sr, 16, bpm));
        EXPECT(bedRes.ok);
        EXPECT(bedRes.usedLiveTracksOverride == true);
        EXPECT(bedRes.usedMasterWavFallback == false);

        // State preserved: still Master WAV mode & Master WAV loaded
        EXPECT(engine.isPreferLiveTracksMix() == false);
        EXPECT(ps.getPreferLiveMix() == false);
        EXPECT(engine.hasAudioFileLoaded() == true);

        juce::AudioBuffer<float> bedBuf;
        double bedSr = 0.0;
        EXPECT(readWavFile(bedWav, bedBuf, bedSr));
        g15_3aBedLeadDb = measureGoertzelDb(bedBuf, sr, 2489.016, tonalStart, tonalLen);
        EXPECT((refLeadDb - g15_3aBedLeadDb) >= 25.0);
        EXPECT(g15_3aBedLeadDb < -60.0);

        // (d) No-match role ("brass" with no brass track) -> fellBackToFullMix == true
        const juce::File noMatchWav = tmp.dir.getChildFile("g15_3d_nomatch.wav");
        mmg::AudioEngine::ConditioningBedResult noMatchRes;
        EXPECT(engine.renderConditioningBedWav(noMatchWav, 1, 2, "brass", &noMatchRes, sr, 16, bpm));
        EXPECT(noMatchRes.ok);
        EXPECT(noMatchRes.fellBackToFullMix == true);
        EXPECT(noMatchRes.matchedMidiTrackCount == 0);
        EXPECT(noMatchRes.rmsLinear > 0.01f);
        juce::AudioBuffer<float> noMatchBuf;
        double noMatchSr = 0.0;
        EXPECT(readWavFile(noMatchWav, noMatchBuf, noMatchSr));
        EXPECT(PerceptualProbe::measureCorrelation(unmutedRefBuf, noMatchBuf) > 0.999);
    }

    {
        // (b) Master-WAV-only project (no MIDI, no audio tracks) -> exact bar-window slice
        const int barSamples = static_cast<int>(2.0 * sr); // 1 bar @ 120 BPM = 88,200 frames
        juce::AudioBuffer<float> masterBuf(2, barSamples * 4);
        const double barFreqs[4] = { 200.0, 400.0, 800.0, 1600.0 };
        for (int b = 0; b < 4; ++b)
        {
            const double inc = juce::MathConstants<double>::twoPi * barFreqs[b] / sr;
            for (int i = 0; i < barSamples; ++i)
            {
                const float v = static_cast<float>(std::sin(inc * static_cast<double>(i))) * 0.45f;
                masterBuf.setSample(0, b * barSamples + i, v);
                masterBuf.setSample(1, b * barSamples + i, v);
            }
        }
        const juce::File masterOnlyWav = tmp.dir.getChildFile("g15_3b_master_only.wav");
        EXPECT(writeWavFile(masterOnlyWav, masterBuf, sr, 16));

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        EXPECT(engine.loadAudioFile(masterOnlyWav));

        const juce::File sliceWav = tmp.dir.getChildFile("g15_3b_slice_bar3.wav");
        mmg::AudioEngine::ConditioningBedResult sliceRes;
        EXPECT(engine.renderConditioningBedWav(sliceWav, 3, 1, "lead", &sliceRes, sr, 16, bpm));
        EXPECT(sliceRes.ok);
        EXPECT(sliceRes.usedMasterWavFallback == true);
        EXPECT(sliceRes.fellBackToFullMix == true);
        EXPECT(sliceRes.numFramesWritten == barSamples);

        juce::AudioBuffer<float> sliceBuf;
        double sliceSr = 0.0;
        EXPECT(readWavFile(sliceWav, sliceBuf, sliceSr));
        EXPECT(sliceBuf.getNumSamples() == barSamples);

        // Compare interior (excluding 2 ms tail fade) against exact Bar 3 slice of masterBuf
        const int checkLen = barSamples - 256;
        juce::AudioBuffer<float> expectedSlice(2, checkLen);
        juce::AudioBuffer<float> actualSlice(2, checkLen);
        for (int ch = 0; ch < 2; ++ch)
        {
            expectedSlice.copyFrom(ch, 0, masterBuf, ch, 2 * barSamples, checkLen);
            actualSlice.copyFrom(ch, 0, sliceBuf, ch, 0, checkLen);
        }
        g15_3bSliceCorr = PerceptualProbe::measureCorrelation(expectedSlice, actualSlice);
        EXPECT(g15_3bSliceCorr > 0.9999);
        EXPECT(measureGoertzelDb(sliceBuf, sr, 800.0, 0, checkLen) > -15.0);
        EXPECT(measureGoertzelDb(sliceBuf, sr, 200.0, 0, checkLen) < -50.0);
    }

    {
        // (c) Single-track lead-only project (with empty sibling track slots) -> safety guard fallback
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);

        juce::MidiFile leadOnlyMidi;
        leadOnlyMidi.setTicksPerQuarterNote(tpq);
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        tempoSeq.updateMatchedPairs();
        leadOnlyMidi.addTrack(tempoSeq);

        juce::MidiMessageSequence leadSeq;
        leadSeq.addEvent(juce::MidiMessage::noteOn(1, 76, static_cast<juce::uint8>(100)), 0.0);
        leadSeq.addEvent(juce::MidiMessage::noteOff(1, 76), 7.5 * tpq);
        leadSeq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
        leadSeq.updateMatchedPairs();
        leadOnlyMidi.addTrack(leadSeq);

        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(leadOnlyMidi, false);
        while (engine.getNumTracks() < 4)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        engine.loadTrackInstrument(0, "");
        engine.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        if (auto* tr0 = engine.getTrack(0)) { tr0->setName("Whine Lead"); tr0->setVolume(0.40f); tr0->setMute(false); }
        if (auto* tr1 = engine.getTrack(1)) { tr1->setName("Drums"); tr1->setMute(false); } // empty slot!

        const juce::File leadOnlyWav = tmp.dir.getChildFile("g15_3c_lead_only.wav");
        mmg::AudioEngine::ConditioningBedResult leadOnlyRes;
        EXPECT(engine.renderConditioningBedWav(leadOnlyWav, 1, 2, "lead", &leadOnlyRes, sr, 16, bpm));
        EXPECT(leadOnlyRes.ok);
        EXPECT(leadOnlyRes.fellBackToFullMix == true);
        EXPECT(leadOnlyRes.allTracksMatchedGuard == true);
        EXPECT(leadOnlyRes.rmsLinear > 0.01f);
        for (int i = 0; i < engine.getNumTracks(); ++i)
            if (auto* tr = engine.getTrack(i))
                EXPECT(tr->isMuted() == false);
    }

    std::cout << "  [Slice 15] G15-1 leadDrop=" << g15_1LeadDropDb << " dB"
              << ", bassDelta=" << g15_1BassDeltaDb << " dB"
              << ", keysDelta=" << g15_1KeysDeltaDb << " dB"
              << ", drumDelta=" << g15_1DrumDeltaDb << " dB"
              << " | G15-2 onset=" << g15_2OnsetSample << " smp"
              << ", preRollRms=" << g15_2PreRollRms
              << ", peak=" << g15_2Peak
              << ", maxAbsMean=" << g15_2MaxAbsMean
              << " | G15-3a leadDb=" << g15_3aBedLeadDb << " dBFS"
              << ", G15-3b corr=" << g15_3bSliceCorr << std::endl;
}

//==============================================================================
// [TEST 24] Slice 16A: .mmg Persistence of GainTrim/HPF/LPF/Looplet + Undo + AudioStemInspector Headless Gate
//==============================================================================
void testSlice16aAudioStemPersistenceAndInspectorGate()
{
    std::cout << "[TEST 24] Slice 16A: Audio Stem .mmg persistence (gainTrimDb/HPF/LPF/Looplet), Undo & AudioStemInspector..." << std::endl;

    ScopedTempDir tmp("apollo_slice16a_lifecycle");
    const auto wavFile = tmp.dir.getChildFile("neural_stem_strings.wav");
    {
        juce::AudioBuffer<float> buf(2, 44100);
        const float amp = std::pow(10.0f, -24.0f / 20.0f);
        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            const float v = std::sin(juce::MathConstants<float>::twoPi * 440.0f * static_cast<float>(i) / 44100.0f) * amp;
            buf.setSample(0, i, v);
            buf.setSample(1, i, v);
        }
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out(wavFile.createOutputStream());
        EXPECT(out != nullptr);
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions()
                .withSampleRate(44100.0)
                .withNumChannels(2)
                .withBitsPerSample(24));
        EXPECT(writer != nullptr);
        EXPECT(writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples()));
    }

    const auto mmgFile = tmp.dir.getChildFile("slice16a_stem_roundtrip.mmg");
    juce::String savedClipId;
    int savedTrackIdx = -1;

    // 1. Create audio track + clip, set gainTrimDb, HPF/LPF, Looplet, test Undo/Redo, then save .mmg
    {
        Project::ProjectState ps;
        ps.newProject();
        auto trackNode = ps.addAudioTrack("Neural Strings", 0, true);
        savedTrackIdx = static_cast<int>(trackNode.getProperty(Project::IDs::index, -1));
        EXPECT(savedTrackIdx >= 0);

        auto clipNode = ps.addAudioClip(savedTrackIdx, "clip_s16a_1", "Neural Strings",
                                        wavFile.getFullPathName(), 4.0, 120.0, 0.0, 1.0, 0.0f);
        savedClipId = clipNode.getProperty(Project::IDs::clipId).toString();
        EXPECT(savedClipId == "clip_s16a_1");

        // Verify defaults
        EXPECT_NEAR(ps.getAudioTrackGainTrimDb(savedTrackIdx), 0.0f, 1e-4f);
        EXPECT_NEAR(ps.getAudioTrackHpfCutoffHz(savedTrackIdx), 0.0f, 1e-4f);
        EXPECT_NEAR(ps.getAudioTrackLpfCutoffHz(savedTrackIdx), 20000.0f, 1e-3f);

        // Undoable setters
        ps.setAudioTrackGainTrimDb(savedTrackIdx, 9.5f, true);
        EXPECT_NEAR(ps.getAudioTrackGainTrimDb(savedTrackIdx), 9.5f, 1e-4f);
        ps.undo();
        EXPECT_NEAR(ps.getAudioTrackGainTrimDb(savedTrackIdx), 0.0f, 1e-4f);
        ps.redo();
        EXPECT_NEAR(ps.getAudioTrackGainTrimDb(savedTrackIdx), 9.5f, 1e-4f);

        ps.setAudioTrackFilterCutoffs(savedTrackIdx, 260.0f, 3400.0f, true);
        EXPECT_NEAR(ps.getAudioTrackHpfCutoffHz(savedTrackIdx), 260.0f, 1e-3f);
        EXPECT_NEAR(ps.getAudioTrackLpfCutoffHz(savedTrackIdx), 3400.0f, 1e-2f);

        ps.setAudioClipLooplet(savedTrackIdx, savedClipId, true, 0.25f, 0.75f, true, true);
        bool loopOn = false, revOn = false;
        float sFrac = 0.0f, eFrac = 1.0f;
        EXPECT(ps.getAudioClipLooplet(savedClipId, loopOn, sFrac, eFrac, revOn));
        EXPECT(loopOn == true);
        EXPECT_NEAR(sFrac, 0.25f, 1e-4f);
        EXPECT_NEAR(eFrac, 0.75f, 1e-4f);
        EXPECT(revOn == true);

        EXPECT(ps.saveProject(mmgFile));
    }

    // 2. Reload .mmg into a fresh ProjectState and verify exact preservation
    {
        Project::ProjectState reloaded;
        EXPECT(reloaded.loadProject(mmgFile));
        EXPECT(reloaded.isTrackAudio(savedTrackIdx));
        EXPECT_NEAR(reloaded.getAudioTrackGainTrimDb(savedTrackIdx), 9.5f, 1e-4f);
        EXPECT_NEAR(reloaded.getAudioTrackHpfCutoffHz(savedTrackIdx), 260.0f, 1e-3f);
        EXPECT_NEAR(reloaded.getAudioTrackLpfCutoffHz(savedTrackIdx), 3400.0f, 1e-2f);

        bool loopOn = false, revOn = false;
        float sFrac = 0.0f, eFrac = 1.0f;
        EXPECT(reloaded.getAudioClipLooplet(savedClipId, loopOn, sFrac, eFrac, revOn));
        EXPECT(loopOn == true);
        EXPECT_NEAR(sFrac, 0.25f, 1e-4f);
        EXPECT_NEAR(eFrac, 0.75f, 1e-4f);
        EXPECT(revOn == true);
    }

    // 3. Headless AudioStemInspector CompactDock (124/28/196 px) + FullEditor + NORM -16 callback
    {
        UI::AudioStemInspector inspector;
        UI::AudioStemInspector::BoundStemState st;
        st.projectTrackIndex = 1;
        st.audioTrackId = 1;
        st.primaryClipId = 0;
        st.trackName = "Neural Strings";
        st.clipFileName = "neural_stem_strings.wav";
        st.isNeuralStem = true;
        st.clipGainDb = 0.0f;
        st.gainTrimDb = 6.0f;
        st.hpfCutoffHz = 260.0f;
        st.lpfCutoffHz = 3400.0f;
        st.loopEnabled = true;
        st.loopStartFrac = 0.25f;
        st.loopEndFrac = 0.75f;
        st.reverse = true;

        auto buf = std::make_shared<juce::AudioBuffer<float>>(2, 44100);
        buf->clear();
        inspector.bindToAudioTrack(st, buf, 44100.0);

        inspector.setLayoutMode(UI::AudioStemInspector::LayoutMode::CompactDock);
        EXPECT(inspector.getPreferredHeight() == UI::AudioStemInspector::kCompactHeight);
        EXPECT(UI::AudioStemInspector::kCompactHeight == 124);
        inspector.setSize(960, inspector.getPreferredHeight());
        EXPECT(inspector.areControlsLaidOut());
        EXPECT(inspector.getBadgeText().containsIgnoreCase("STEM"));

        inspector.setLoopletExpanded(true);
        EXPECT(inspector.getPreferredHeight() == UI::AudioStemInspector::kExpandedLoopletHeight);
        EXPECT(UI::AudioStemInspector::kExpandedLoopletHeight == 196);
        inspector.setCollapsed(true);
        EXPECT(inspector.getPreferredHeight() == UI::AudioStemInspector::kCollapsedHeight);
        EXPECT(UI::AudioStemInspector::kCollapsedHeight == 28);

        inspector.setLayoutMode(UI::AudioStemInspector::LayoutMode::FullEditor);
        inspector.setSize(960, 480);
        EXPECT(inspector.areControlsLaidOut());
        EXPECT(inspector.getWaveformBounds().getHeight() > 60);

        bool normClicked = false;
        inspector.onAutoNormalizeClicked = [&](int tidx, int cid) {
            normClicked = (tidx == 1 && cid == 0);
        };
        inspector.clickNormalizeForTest();
        EXPECT(normClicked);
    }

    std::cout << "[PASS] Slice 16A Audio Stem .mmg persistence, Undo & AudioStemInspector gate passed!" << std::endl;
}

// =============================================================================
// [TEST 25] Slice 16B: G16-DSP-5 Real-Time vs Offline Parity (<0.1 dB RMS),
// Zero-Rebuild Live Parameter Mutation & .mmg Round-Trip (clipper/transient/ms/multiband/routing)
// =============================================================================
void testSlice16bRealtimeOfflineParityLiveMutationAndMmgRoundTrip()
{
    std::cout << "[TEST 25] Slice 16B: G16-DSP-5 RT vs Offline Parity (<0.1 dB), Live Atomic FX Update & .mmg Round-Trip..." << std::endl;

    ScopedTempDir tmp("apollo_slice16b_dsp5");
    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;
    constexpr double bpm = 120.0;

    auto makeFxObj = [](const juce::String& id,
                        const juce::String& type,
                        std::initializer_list<std::pair<const char*, float>> params) -> juce::var {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("id", id);
        obj->setProperty("type", type);
        obj->setProperty("display_name", type);
        obj->setProperty("enabled", true);
        auto* pObj = new juce::DynamicObject();
        for (const auto& kv : params)
            pObj->setProperty(kv.first, kv.second);
        obj->setProperty("parameters", juce::var(pObj));
        return juce::var(obj);
    };

    auto makeChainVar = [](std::initializer_list<juce::var> units) -> juce::var {
        juce::Array<juce::var> arr;
        for (const auto& u : units)
            arr.add(u);
        return juce::var(arr);
    };

    // Create deterministic 1.5-second stereo audio clip with stereo spread + transient bursts
    const int clipSamples = static_cast<int>(sr * 1.5);
    juce::File stemWav = tmp.dir.getChildFile("s16b_stem.wav");
    {
        juce::AudioBuffer<float> buf(2, clipSamples);
        for (int i = 0; i < clipSamples; ++i)
        {
            const double t = static_cast<double>(i) / sr;
            const double localCycle = std::fmod(t, 0.5);
            const float env = (localCycle < 0.015) ? 0.55f : 0.16f;
            const float l = env * (0.65f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f * static_cast<float>(t))
                                 + 0.35f * std::sin(2.0f * juce::MathConstants<float>::pi * 1100.0f * static_cast<float>(t)));
            const float r = env * (0.65f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f * static_cast<float>(t))
                                 - 0.25f * std::sin(2.0f * juce::MathConstants<float>::pi * 1100.0f * static_cast<float>(t)));
            buf.setSample(0, i, l);
            buf.setSample(1, i, r);
        }
        std::unique_ptr<juce::OutputStream> out(stemWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(out, juce::AudioFormatWriterOptions{}
                                                   .withSampleRate(sr)
                                                   .withNumChannels(2)
                                                   .withBitsPerSample(24));
        EXPECT(writer != nullptr);
        EXPECT(writer->writeFromAudioSampleBuffer(buf, 0, clipSamples));
    }

    // Build simple 1-track MIDI file (1.5 seconds at 120 BPM = 3 beats)
    juce::MidiFile midiFile;
    midiFile.setTicksPerQuarterNote(480);
    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)100), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 2.5 * 480.0);
        seq.addEvent(juce::MidiMessage::endOfTrack(), 3.0 * 480.0);
        seq.updateMatchedPairs();
        midiFile.addTrack(seq);
    }

    mmg::AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);
    engine.setNativeBpm(bpm);
    engine.setPlaybackBpm(bpm);
    engine.setPreferLiveTracksMix(true);
    engine.loadMidiData(midiFile, false);
    if (engine.getNumTracks() == 0)
        engine.addTrack("Lead");
    if (auto* t0 = engine.getTrack(0))
    {
        t0->setVolume(0.75f);
        t0->setPan(0.0f);
        t0->setMute(false);
        t0->setSolo(false);
    }
    engine.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
    engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds, 0.02f);

    // Add linear audio track with gainTrimDb + clipper (MidOnly) + transient
    auto& ate = engine.getAudioTrackEngine();
    const int audioTrackId = ate.addTrack("Stem Bus Test");
    EXPECT(audioTrackId > 0);
    ate.setTrackVolume(audioTrackId, 0.85f);
    ate.setTrackGainTrimDb(audioTrackId, 4.0f);

    mmg::AudioClipData clip;
    clip.id = "clip_s16b_parity";
    clip.name = "StemParity";
    clip.filePath = stemWav.getFullPathName();
    clip.startBeats = 0.0;
    clip.recordedBpm = bpm;
    clip.durationSeconds = 1.5;
    clip.gainDb = 0.0f;
    EXPECT(ate.addClip(audioTrackId, clip, &engine.getAudioFormatManager()).isNotEmpty());

    const juce::var audioTrackFx = makeChainVar({
        makeFxObj("slot_aud_tran", "transient", {
            { "attack_db", 6.0f }, { "sustain_db", 2.0f }, { "sc_hpf_hz", 80.0f }, { "sensitivity_ms", 15.0f }, { "mix", 1.0f }, { "output_db", 0.0f }
        }),
        makeFxObj("slot_aud_clip", "clipper", {
            { "drive_db", 6.0f }, { "ceiling_db", -3.0f }, { "knee", 0.35f }, { "mix", 1.0f }, { "output_db", 0.0f }, { "routing", 1.0f }
        })
    });
    EXPECT(ate.setTrackFXChain(audioTrackId, audioTrackFx));

    const juce::var midiTrackFx = makeChainVar({
        makeFxObj("slot_midi_clip", "clipper", {
            { "drive_db", 3.0f }, { "ceiling_db", -4.0f }, { "knee", 0.3f }, { "mix", 1.0f }, { "output_db", 0.0f }, { "routing", 0.0f }
        })
    });
    EXPECT(engine.setMidiTrackFXChain(0, midiTrackFx));

    const juce::var masterFx = makeChainVar({
        makeFxObj("slot_master_mb", "multiband", {
            { "xover_low_hz", 180.0f }, { "xover_high_hz", 3200.0f },
            { "low_gain_db", 1.5f }, { "mid_gain_db", 0.0f }, { "high_gain_db", 0.5f },
            { "low_width", 0.25f }, { "mid_width", 1.0f }, { "high_width", 1.0f }, { "band_solo", 0.0f }
        }),
        makeFxObj("slot_master_clip", "clipper", {
            { "drive_db", 2.0f }, { "ceiling_db", -1.5f }, { "knee", 0.1f }, { "mix", 1.0f }, { "output_db", 0.0f }
        })
    });
    EXPECT(engine.setBusFXChain("master", masterFx));

    auto captureRealtimeAndOffline = [&](const juce::String& tag,
                                         juce::AudioBuffer<float>& rtOut,
                                         juce::AudioBuffer<float>& offOut) {
        // 1. Offline bounce
        juce::File wav = tmp.dir.getChildFile(tag + ".wav");
        wav.deleteFile();
        EXPECT(engine.renderToWavFile(wav, sr, 24));
        double outSr = 0.0;
        EXPECT(readWavFile(wav, offOut, outSr));
        EXPECT_NEAR(outSr, sr, 0.5);

        // 2. Real-time block-by-block render over exact same length
        const int totalN = juce::jmin(offOut.getNumSamples(), static_cast<int>(sr * 1.5));
        rtOut.setSize(2, totalN);
        rtOut.clear();
        engine.stop();
        engine.prepareToPlay(blockSize, sr);
        engine.setPlaybackPosition(0.0);
        engine.play();
        for (int off = 0; off < totalN; off += blockSize)
        {
            const int n = juce::jmin(blockSize, totalN - off);
            juce::AudioSourceChannelInfo info(&rtOut, off, n);
            engine.processAudioBlock(nullptr, 0, info);
        }
        engine.stop();
    };

    // Part A: Initial RT vs Offline parity (< 0.1 dB RMS), 0 NaN/Inf, peak <= -1.0 dBFS
    juce::AudioBuffer<float> rtBuf1, offBuf1;
    captureRealtimeAndOffline("s16b_parity_initial", rtBuf1, offBuf1);
    EXPECT(PerceptualProbe::allFinite(rtBuf1));
    EXPECT(PerceptualProbe::allFinite(offBuf1));

    const int cmpLen1 = juce::jmin(rtBuf1.getNumSamples(), offBuf1.getNumSamples());
    const double rtRms1 = PerceptualProbe::measureRms(rtBuf1, 0, cmpLen1);
    const double offRms1 = PerceptualProbe::measureRms(offBuf1, 0, cmpLen1);
    EXPECT(rtRms1 > 0.05 && offRms1 > 0.05);
    const double parityDelta1 = std::abs(20.0 * std::log10(offRms1 / juce::jmax(1e-12, rtRms1)));
    EXPECT(parityDelta1 < 0.1);

    const float maxPeakLin = juce::Decibels::decibelsToGain(-1.0f) + 1e-3f;
    const float rtPeak1 = juce::jmax(rtBuf1.getMagnitude(0, 0, cmpLen1), rtBuf1.getMagnitude(1, 0, cmpLen1));
    const float offPeak1 = juce::jmax(offBuf1.getMagnitude(0, 0, cmpLen1), offBuf1.getMagnitude(1, 0, cmpLen1));
    EXPECT(rtPeak1 <= maxPeakLin);
    EXPECT(offPeak1 <= maxPeakLin);

    // Part B: Live atomic parameter mutation keeps chain pointer identical AND matches subsequent offline bounce
    auto* midiTrack = engine.getTrack(0);
    EXPECT(midiTrack != nullptr);
    const auto* chainPtrBefore = (midiTrack != nullptr) ? midiTrack->getFxChainSnapshot().get() : nullptr;
    EXPECT(chainPtrBefore != nullptr);

    EXPECT(engine.setMidiTrackFXParameterLive(0, "slot_midi_clip", "output_db", -9.0f));
    EXPECT(ate.setTrackFXParameterLive(audioTrackId, "slot_aud_clip", "output_db", -6.0f));
    EXPECT(engine.setBusFXParameterLive("master", "slot_master_mb", "low_gain_db", -4.0f));

    const auto* chainPtrAfter = (midiTrack != nullptr) ? midiTrack->getFxChainSnapshot().get() : nullptr;
    EXPECT(chainPtrAfter == chainPtrBefore);

    juce::AudioBuffer<float> rtBuf2, offBuf2;
    captureRealtimeAndOffline("s16b_parity_after_live", rtBuf2, offBuf2);
    EXPECT(PerceptualProbe::allFinite(rtBuf2));
    EXPECT(PerceptualProbe::allFinite(offBuf2));

    const int cmpLen2 = juce::jmin(rtBuf2.getNumSamples(), offBuf2.getNumSamples());
    const double rtRms2 = PerceptualProbe::measureRms(rtBuf2, 0, cmpLen2);
    const double offRms2 = PerceptualProbe::measureRms(offBuf2, 0, cmpLen2);
    const double parityDelta2 = std::abs(20.0 * std::log10(offRms2 / juce::jmax(1e-12, rtRms2)));
    EXPECT(parityDelta2 < 0.1);
    EXPECT(offRms2 < offRms1 * 0.78); // Live attenuation clearly persisted into subsequent offline bounce

    // Part C: .mmg save/reload round-trips clipper, transient, multiband, ms + routing
    {
        Project::ProjectState ps;
        ps.newProject();

        const juce::var roundTripChain = makeChainVar({
            makeFxObj("rt_clip", "clipper", {
                { "drive_db", 9.5f }, { "ceiling_db", -3.0f }, { "knee", 0.45f }, { "delta", 0.0f }, { "oversample", 1.0f }, { "routing", 1.0f }
            }),
            makeFxObj("rt_tran", "transient", {
                { "attack_db", 7.5f }, { "sustain_db", -3.5f }, { "sc_hpf_hz", 180.0f }, { "sensitivity_ms", 12.0f }, { "routing", 2.0f }
            }),
            makeFxObj("rt_ms", "ms", {
                { "width", 1.35f }, { "mid_gain", 1.5f }, { "side_gain", -1.0f }, { "xover_hz", 140.0f }, { "routing", 0.0f }
            }),
            makeFxObj("rt_mb", "multiband", {
                { "xover_low_hz", 160.0f }, { "xover_high_hz", 3600.0f },
                { "low_gain_db", -2.5f }, { "mid_gain_db", 1.0f }, { "high_gain_db", 2.0f },
                { "low_width", 0.0f }, { "mid_width", 1.0f }, { "high_width", 1.25f }, { "band_solo", 0.0f }, { "routing", 0.0f }
            })
        });
        ps.setFXChainForBus("master", juce::JSON::toString(roundTripChain, true));

        const juce::File mmgFile = tmp.dir.getChildFile("s16b_fx_roundtrip.mmg");
        EXPECT(ps.saveProject(mmgFile));
        EXPECT(mmgFile.existsAsFile());

        Project::ProjectState reloaded;
        EXPECT(reloaded.loadProject(mmgFile));
        const juce::var parsed = juce::JSON::parse(reloaded.getFXChainForBus("master"));
        auto* arr = parsed.getArray();
        EXPECT(arr != nullptr && arr->size() == 4);
        if (arr != nullptr && arr->size() == 4)
        {
            auto readParam = [](const juce::var& unitVar, const char* key, float defVal) -> float {
                if (auto* params = unitVar.getProperty("parameters", juce::var()).getDynamicObject())
                    if (params->hasProperty(key))
                        return static_cast<float>(static_cast<double>(params->getProperty(key)));
                return defVal;
            };

            EXPECT((*arr)[0].getProperty("type", "").toString() == "clipper");
            EXPECT_NEAR(readParam((*arr)[0], "drive_db", 0.0f), 9.5f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[0], "oversample", 0.0f), 1.0f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[0], "routing", 0.0f), 1.0f, 1e-3f);

            EXPECT((*arr)[1].getProperty("type", "").toString() == "transient");
            EXPECT_NEAR(readParam((*arr)[1], "attack_db", 0.0f), 7.5f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[1], "sc_hpf_hz", 0.0f), 180.0f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[1], "routing", 0.0f), 2.0f, 1e-3f);

            EXPECT((*arr)[2].getProperty("type", "").toString() == "ms");
            EXPECT_NEAR(readParam((*arr)[2], "xover_hz", 0.0f), 140.0f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[2], "width", 0.0f), 1.35f, 1e-3f);

            EXPECT((*arr)[3].getProperty("type", "").toString() == "multiband");
            EXPECT_NEAR(readParam((*arr)[3], "xover_low_hz", 0.0f), 160.0f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[3], "low_gain_db", 0.0f), -2.5f, 1e-3f);
            EXPECT_NEAR(readParam((*arr)[3], "low_width", 1.0f), 0.0f, 1e-3f);
        }
    }

    std::cout << "[PASS] Slice 16B G16-DSP-5 RT vs Offline Parity, Live Mutation & .mmg Round-Trip gate passed!" << std::endl;
}

//==============================================================================
// [TEST 26] Slice 16C G16-5: Deep Synth DSP Shaping, 6-Category Drum Synth,
//           Zero-Regression Mask==0, .mmg Round-Trip, 1-Undo & Legacy Parity
//==============================================================================
void testSlice16cDeepSynthDspDrumCategoriesAndMmgRoundTrip()
{
    std::cout << "[TEST 26] Slice 16C G16-5: Deep Synth DSP Shaping, 6-Cat Drum Synth, .mmg Round-Trip & Undo..." << std::endl;

    ScopedTempDir tmp("apollo_s16c_deep_synth");
    constexpr double sr = 44100.0;
    constexpr int blockSize = 512;

    auto renderSynthNote = [&](mmg::ApolloAnalogSynth& synth,
                               int midiNote,
                               float vel,
                               double seconds,
                               double noteOffSec = -1.0) -> juce::AudioBuffer<float>
    {
        const int totalSamples = juce::jmax(blockSize, static_cast<int>(std::round(seconds * sr)));
        const int offSample = (noteOffSec >= 0.0) ? static_cast<int>(std::round(noteOffSec * sr)) : -1;
        juce::AudioBuffer<float> buf(2, totalSamples);
        buf.clear();
        synth.reset();
        synth.noteOn(midiNote, vel);
        bool sentOff = false;
        for (int pos = 0; pos < totalSamples; pos += blockSize)
        {
            const int n = juce::jmin(blockSize, totalSamples - pos);
            if (!sentOff && offSample >= 0 && pos >= offSample)
            {
                synth.noteOff(midiNote);
                sentOff = true;
            }
            juce::AudioBuffer<float> slice(buf.getArrayOfWritePointers(), 2, pos, n);
            synth.renderNextBlock(slice, 0, n);
        }
        return buf;
    };

    // 1. Zero-regression baseline: deepParamOverrideMask == 0 produces corr > 0.99999 across all 5 engines
    {
        struct EngineCase { const char* presetId; int note; };
        const EngineCase cases[] = {
            { "analog:classic_saw_lead", 60 },
            { "studio:rhodes_mk1", 60 },
            { "studio:acoustic_guitar", 55 },
            { "studio:gm_808_drum_kit", 36 },
            { "studio:warm_string_ensemble", 60 }
        };

        for (const auto& ec : cases)
        {
            mmg::ApolloAnalogSynth synthA;
            synthA.prepare(sr, blockSize);
            EXPECT(synthA.loadPresetById(ec.presetId));
            EXPECT(synthA.getDeepParamOverrideMask() == 0ULL);
            const auto baseBuf = renderSynthNote(synthA, ec.note, 0.85f, 0.45, 0.30);
            EXPECT(PerceptualProbe::allFinite(baseBuf));
            EXPECT(PerceptualProbe::measureRms(baseBuf) > 0.005);

            // Mutate deep param & drum override, then clear back to mask == 0
            synthA.setDeepParam(mmg::SynthDeepParamId::FilterCutoffHz, 600.0f);
            EXPECT(synthA.getDeepParamOverrideMask() != 0ULL);
            synthA.applyDeepParamsFromJson("");
            EXPECT(synthA.getDeepParamOverrideMask() == 0ULL);
            EXPECT(synthA.exportDeepParamsToJson().isEmpty());

            const auto restoredBuf = renderSynthNote(synthA, ec.note, 0.85f, 0.45, 0.30);
            const double corr = PerceptualProbe::measureCorrelation(baseBuf, restoredBuf);
            EXPECT(corr > 0.99999);
        }
    }

    // 2. Deep params measurably shape DSP:
    //    (a) FilterMode::HPF12 (3) @ 2000 Hz cuts ~200 Hz fundamental >= 15 dB vs LPF24 (0)
    {
        mmg::ApolloAnalogSynth synth;
        synth.prepare(sr, blockSize);
        EXPECT(synth.loadPresetById("analog:classic_saw_lead"));

        // Note 55 = G3 = 196.0 Hz fundamental
        synth.setDeepParam(mmg::SynthDeepParamId::FilterMode, 0.0f); // LPF24
        synth.setDeepParam(mmg::SynthDeepParamId::FilterCutoffHz, 2000.0f);
        synth.setDeepParam(mmg::SynthDeepParamId::FilterResonance, 0.0f);
        synth.setDeepParam(mmg::SynthDeepParamId::FilterEnvDepthHz, 0.0f);
        const auto lpfBuf = renderSynthNote(synth, 55, 0.9f, 0.55, 0.48);

        synth.setDeepParam(mmg::SynthDeepParamId::FilterMode, 3.0f); // HPF12
        synth.setDeepParam(mmg::SynthDeepParamId::FilterCutoffHz, 2000.0f);
        synth.setDeepParam(mmg::SynthDeepParamId::FilterResonance, 0.0f);
        synth.setDeepParam(mmg::SynthDeepParamId::FilterEnvDepthHz, 0.0f);
        const auto hpfBuf = renderSynthNote(synth, 55, 0.9f, 0.55, 0.48);

        const int s0 = static_cast<int>(0.08 * sr);
        const int len = static_cast<int>(0.35 * sr);
        const double lpfFundDb = PerceptualProbe::measureBandRmsDb(lpfBuf, sr, 170.0, 225.0, s0, len, 15);
        const double hpfFundDb = PerceptualProbe::measureBandRmsDb(hpfBuf, sr, 170.0, 225.0, s0, len, 15);
        const double cutDb = lpfFundDb - hpfFundDb;
        EXPECT(PerceptualProbe::allFinite(lpfBuf));
        EXPECT(PerceptualProbe::allFinite(hpfBuf));
        EXPECT(cutDb >= 15.0);
    }

    //    (b) SubSineMix boosts sub-octave (220 Hz when playing A4 = 440 Hz)
    {
        mmg::ApolloAnalogSynth synth;
        synth.prepare(sr, blockSize);
        EXPECT(synth.loadPresetById("analog:classic_saw_lead"));
        synth.setDeepParam(mmg::SynthDeepParamId::FilterCutoffHz, 8000.0f);
        synth.setDeepParam(mmg::SynthDeepParamId::FilterEnvDepthHz, 0.0f);

        synth.setDeepParam(mmg::SynthDeepParamId::SubSineMix, 0.0f);
        const auto noSubBuf = renderSynthNote(synth, 69, 0.9f, 0.50, 0.42);

        synth.setDeepParam(mmg::SynthDeepParamId::SubSineMix, 0.9f);
        const auto withSubBuf = renderSynthNote(synth, 69, 0.9f, 0.50, 0.42);

        const int s0 = static_cast<int>(0.08 * sr);
        const int len = static_cast<int>(0.32 * sr);
        const double subOffDb = PerceptualProbe::measureBandRmsDb(noSubBuf, sr, 200.0, 240.0, s0, len, 15);
        const double subOnDb = PerceptualProbe::measureBandRmsDb(withSubBuf, sr, 200.0, 240.0, s0, len, 15);
        EXPECT(subOnDb > subOffDb + 10.0);
    }

    //    (c) FmMod1Index raises FM-Tine spectral centroid
    {
        mmg::ApolloAnalogSynth synth;
        synth.prepare(sr, blockSize);
        EXPECT(synth.loadPresetById("studio:rhodes_mk1"));

        synth.setDeepParam(mmg::SynthDeepParamId::FmMod1Index, 0.25f);
        const auto softFmBuf = renderSynthNote(synth, 60, 0.9f, 0.45, 0.35);

        synth.setDeepParam(mmg::SynthDeepParamId::FmMod1Index, 7.5f);
        const auto brightFmBuf = renderSynthNote(synth, 60, 0.9f, 0.45, 0.35);

        const int s0 = static_cast<int>(0.02 * sr);
        const int len = static_cast<int>(0.25 * sr);
        const double cLow = PerceptualProbe::measureSpectralCentroidHz(softFmBuf, sr, s0, len);
        const double cHigh = PerceptualProbe::measureSpectralCentroidHz(brightFmBuf, sr, s0, len);
        EXPECT(PerceptualProbe::allFinite(softFmBuf));
        EXPECT(PerceptualProbe::allFinite(brightFmBuf));
        EXPECT(cHigh > cLow + 150.0);
    }

    // 3. 6-Category Live-13 Drum Synth: Kick override changes Kick measurably, Hat stays bit-identical,
    //    and hi-hat choke (MIDI 42 chokes MIDI 46) still holds
    {
        mmg::ApolloAnalogSynth drums;
        drums.prepare(sr, blockSize);
        EXPECT(drums.loadPresetById("studio:gm_808_drum_kit"));

        const auto kickBase = renderSynthNote(drums, 36, 0.95f, 0.55);
        const auto hatBase = renderSynthNote(drums, 42, 0.90f, 0.25);

        mmg::DrumCategoryOverride kickOv;
        kickOv.model = 2; // FM
        kickOv.tuneSemi = -5.0f;
        kickOv.decayScale = 2.0f;
        drums.setDrumCategoryOverride(mmg::DrumSynthCategory::Kick, kickOv);

        const auto kickTuned = renderSynthNote(drums, 36, 0.95f, 0.55);
        const auto hatAfterKick = renderSynthNote(drums, 42, 0.90f, 0.25);

        EXPECT(PerceptualProbe::allFinite(kickTuned));
        EXPECT(PerceptualProbe::allFinite(hatAfterKick));
        const double kickCorr = PerceptualProbe::measureCorrelation(kickBase, kickTuned);
        const double hatCorr = PerceptualProbe::measureCorrelation(hatBase, hatAfterKick);
        EXPECT(kickCorr < 0.90);
        EXPECT(hatCorr > 0.9999);

        // Hi-hat choke gate: MIDI 46 open hat choked at t = 0.08s by MIDI 42 closed hat
        auto renderOpenHatChoke = [&](bool triggerChoke) -> juce::AudioBuffer<float>
        {
            const int totalSamples = static_cast<int>(std::round(0.50 * sr));
            const int chokeSample = static_cast<int>(std::round(0.08 * sr));
            juce::AudioBuffer<float> out(2, totalSamples);
            out.clear();
            drums.reset();
            drums.noteOn(46, 0.95f);
            bool choked = false;
            for (int pos = 0; pos < totalSamples; pos += blockSize)
            {
                const int n = juce::jmin(blockSize, totalSamples - pos);
                if (triggerChoke && !choked && pos >= chokeSample)
                {
                    drums.noteOn(42, 0.90f);
                    choked = true;
                }
                juce::AudioBuffer<float> slice(out.getArrayOfWritePointers(), 2, pos, n);
                drums.renderNextBlock(slice, 0, n);
            }
            return out;
        };

        const auto openHatFree = renderOpenHatChoke(false);
        const auto openHatChoked = renderOpenHatChoke(true);
        const int tailStart = static_cast<int>(0.24 * sr);
        const int tailLen = static_cast<int>(0.20 * sr);
        const double freeTailRms = PerceptualProbe::measureRms(openHatFree, tailStart, tailLen);
        const double chokedTailRms = PerceptualProbe::measureRms(openHatChoked, tailStart, tailLen);
        EXPECT(freeTailRms > 0.004);
        EXPECT(chokedTailRms < freeTailRms * 0.25);
    }

    // 4. .mmg Save -> Load Song B -> Reload Song A restores synthDeepParamsJson (corr > 0.999, rmsDeltaDb < 0.05 dB),
    //    1-drag = 1-Undo restores baseline, and legacy .mmg without synthDeepParamsJson has absentMaxDiff < 1e-6
    {
        constexpr double bpm = 120.0;
        const juce::File songAMmg = tmp.dir.getChildFile("s16c_songA.mmg");
        const juce::File songBMmg = tmp.dir.getChildFile("s16c_songB.mmg");
        const juce::File legacyMmg = tmp.dir.getChildFile("s16c_legacy.mmg");

        auto renderEngineWav = [&](mmg::AudioEngine& eng, const juce::String& tag) -> juce::AudioBuffer<float>
        {
            const juce::File wav = tmp.dir.getChildFile(tag + ".wav");
            wav.deleteFile();
            EXPECT(eng.renderToWavFile(wav, sr, 24));
            juce::AudioBuffer<float> buf;
            double outSr = 0.0;
            EXPECT(readWavFile(wav, buf, outSr));
            EXPECT_NEAR(outSr, sr, 0.5);
            EXPECT(PerceptualProbe::allFinite(buf));
            return buf;
        };

        // Build Song A (2 tracks: VA lead with deep HPF+Sub + Drums with FM Kick override)
        AppState appA;
        auto& psA = appA.getProjectState();
        psA.newProject();
        appA.setBPM(static_cast<int>(bpm));
        psA.setPreferLiveMix(true);
        psA.getMixerNode().removeAllChildren(nullptr);
        auto t0 = psA.addMidiTrack("Lead VA", "analog:classic_saw_lead");
        auto t1 = psA.addMidiTrack("Drum Kit", "studio:gm_808_drum_kit");
        t0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        t1.setProperty(Project::IDs::midiChannel, 9, nullptr);
        psA.clearNotes();
        psA.addNote(55, 0.0, 1.5, 108, 0);
        psA.addNote(62, 2.0, 1.5, 104, 0);
        psA.addNote(36, 0.0, 0.5, 118, 9);
        psA.addNote(42, 1.0, 0.25, 100, 9);
        psA.addNote(36, 2.0, 0.5, 118, 9);

        mmg::AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        applyProjectStateCleanReloadToEngine(appA, engine, songAMmg);

        // Render clean baseline before deep edits
        const auto songABaseline = renderEngineWav(engine, "s16c_songA_baseline");

        // 10 live drags + 1 commit on track 0 = 1 Undo step
        psA.getUndoManager().clearUndoHistory();
        for (int step = 0; step < 10; ++step)
        {
            engine.setTrackSynthDeepParam(0, mmg::SynthDeepParamId::FilterCutoffHz, 600.0f + 120.0f * static_cast<float>(step));
        }
        EXPECT(!psA.getUndoManager().canUndo());
        engine.setTrackSynthDeepParam(0, mmg::SynthDeepParamId::FilterMode, 3.0f);
        engine.setTrackSynthDeepParam(0, mmg::SynthDeepParamId::FilterCutoffHz, 1800.0f);
        engine.setTrackSynthDeepParam(0, mmg::SynthDeepParamId::SubSineMix, 0.75f);
        const juce::String t0DeepJson = engine.exportTrackSynthDeepParamsJson(0);
        EXPECT(t0DeepJson.isNotEmpty());
        psA.setTrackSynthDeepParamsJson(0, t0DeepJson, true);
        EXPECT(psA.getUndoManager().canUndo());

        // Single undo restores baseline exactly
        psA.undo();
        EXPECT(!psA.getUndoManager().canUndo());
        EXPECT(psA.getTrackSynthDeepParamsJson(0).isEmpty());
        engine.applyTrackSynthDeepParamsJson(0, psA.getTrackSynthDeepParamsJson(0));
        const auto songAAfterUndo = renderEngineWav(engine, "s16c_songA_after_undo");
        EXPECT(PerceptualProbe::measureCorrelation(songABaseline, songAAfterUndo) > 0.99999);

        // Redo restores deep params on track 0, then also add Kick override on track 1
        psA.redo();
        EXPECT(psA.getTrackSynthDeepParamsJson(0).isNotEmpty());
        engine.applyTrackSynthDeepParamsJson(0, psA.getTrackSynthDeepParamsJson(0));

        mmg::DrumCategoryOverride kickOv;
        kickOv.model = 2;
        kickOv.tuneSemi = -5.0f;
        kickOv.decayScale = 2.0f;
        engine.setTrackDrumCategoryOverride(9, mmg::DrumSynthCategory::Kick, kickOv);
        const juce::String t1DeepJson = engine.exportTrackSynthDeepParamsJson(9);
        EXPECT(t1DeepJson.containsIgnoreCase("kick"));
        psA.setTrackSynthDeepParamsJson(1, t1DeepJson, true);

        const auto songARender1 = renderEngineWav(engine, "s16c_songA_render1");
        EXPECT(appA.saveProjectAs(songAMmg));
        EXPECT(songAMmg.existsAsFile());

        // Create and load Song B (different clean project)
        {
            AppState appB;
            auto& psB = appB.getProjectState();
            psB.newProject();
            appB.setBPM(100);
            psB.getMixerNode().removeAllChildren(nullptr);
            auto b0 = psB.addMidiTrack("Rhodes B", "studio:rhodes_mk1");
            b0.setProperty(Project::IDs::midiChannel, 0, nullptr);
            psB.clearNotes();
            psB.addNote(64, 0.0, 2.0, 96, 0);
            EXPECT(appB.saveProjectAs(songBMmg));
            applyProjectStateCleanReloadToEngine(appB, engine, songBMmg);
            EXPECT(engine.exportTrackSynthDeepParamsJson(0).isEmpty());
            EXPECT(engine.exportTrackSynthDeepParamsJson(9).isEmpty());
        }

        // Reload Song A -> hydrate -> verify corr > 0.999 and rmsDeltaDb < 0.05 dB
        AppState appAReloaded;
        EXPECT(appAReloaded.loadProject(songAMmg));
        EXPECT(appAReloaded.getProjectState().getTrackSynthDeepParamsJson(0).containsIgnoreCase("filterMode"));
        EXPECT(appAReloaded.getProjectState().getTrackSynthDeepParamsJson(1).containsIgnoreCase("kick"));
        applyProjectStateCleanReloadToEngine(appAReloaded, engine, songAMmg);

        const auto songARender2 = renderEngineWav(engine, "s16c_songA_render2");
        const double rtCorr = PerceptualProbe::measureCorrelation(songARender1, songARender2);
        const int cmpLen = juce::jmin(songARender1.getNumSamples(), songARender2.getNumSamples());
        const double r1 = PerceptualProbe::measureRms(songARender1, 0, cmpLen);
        const double r2 = PerceptualProbe::measureRms(songARender2, 0, cmpLen);
        const double rmsDeltaDb = std::abs(20.0 * std::log10(juce::jmax(1e-12, r2) / juce::jmax(1e-12, r1)));
        EXPECT(rtCorr > 0.999);
        EXPECT(rmsDeltaDb < 0.05);

        // Legacy .mmg without synthDeepParamsJson -> absentMaxDiff < 1e-6 vs fresh baseline
        {
            AppState appLegacy;
            auto& psL = appLegacy.getProjectState();
            psL.newProject();
            appLegacy.setBPM(static_cast<int>(bpm));
            psL.setPreferLiveMix(true);
            psL.getMixerNode().removeAllChildren(nullptr);
            auto l0 = psL.addMidiTrack("Lead Legacy", "analog:classic_saw_lead");
            l0.setProperty(Project::IDs::midiChannel, 0, nullptr);
            psL.clearNotes();
            psL.addNote(60, 0.0, 1.5, 104, 0);
            EXPECT(appLegacy.saveProjectAs(legacyMmg));
            const juce::String rawXml = legacyMmg.loadFileAsString();
            EXPECT(!rawXml.contains("synthDeepParamsJson"));

            mmg::AudioEngine engFresh;
            engFresh.prepareToPlay(blockSize, sr);
            applyProjectStateCleanReloadToEngine(appLegacy, engFresh, legacyMmg);
            const auto freshBuf = renderEngineWav(engFresh, "s16c_legacy_fresh");

            AppState appLegacyReload;
            EXPECT(appLegacyReload.loadProject(legacyMmg));
            EXPECT(appLegacyReload.getProjectState().getTrackSynthDeepParamsJson(0).isEmpty());
            mmg::AudioEngine engReload;
            engReload.prepareToPlay(blockSize, sr);
            applyProjectStateCleanReloadToEngine(appLegacyReload, engReload, legacyMmg);
            const auto reloadBuf = renderEngineWav(engReload, "s16c_legacy_reload");

            const int n = juce::jmin(freshBuf.getNumSamples(), reloadBuf.getNumSamples());
            double absentMaxDiff = 0.0;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* a = freshBuf.getReadPointer(ch);
                const float* b = reloadBuf.getReadPointer(ch);
                for (int i = 0; i < n; ++i)
                    absentMaxDiff = juce::jmax(absentMaxDiff, std::abs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
            }
            EXPECT(absentMaxDiff < 1.0e-6);
        }
    }

    std::cout << "[PASS] Slice 16C G16-5 Deep Synth DSP, 6-Cat Drum Synth, .mmg Round-Trip & Undo gate passed!" << std::endl;
}

void testSlice161StemPopOutPulseAndErrorContractGate()
{
    std::cout << "[TEST 27] Slice 16.1: Breathing Pulse Math, Truthful Local GPU Error Formatter & Inspector Polish Contracts..." << std::endl;

    // 1. Breathing pulse math: strictly [0..1], 0 at t=0, peak ~1 at half-period (0.8333s), 0 at full period (1.6667s)
    EXPECT(std::abs(MainComponent::computeNeuralStemPulseAlpha(0.0) - 0.0f) < 1.0e-5f);
    EXPECT(std::abs(MainComponent::computeNeuralStemPulseAlpha(-2.5) - 0.0f) < 1.0e-5f);
    EXPECT(std::abs(MainComponent::computeNeuralStemPulseAlpha(1.0 / 1.2) - 1.0f) < 0.01f);
    EXPECT(std::abs(MainComponent::computeNeuralStemPulseAlpha(1.0 / 0.6) - 0.0f) < 0.01f);
    for (int i = 0; i <= 50; ++i)
    {
        const float v = MainComponent::computeNeuralStemPulseAlpha(static_cast<double>(i) * 0.1);
        EXPECT(v >= 0.0f && v <= 1.0f);
    }

    // 2. Truthful Local GPU failure formatting
    {
        AgentBridgeClient::RpcResponse resp;
        resp.ok = true;
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("ok", false);
        obj->setProperty("status", "unavailable");
        obj->setProperty("error_message", "Local GPU server crashed on torch.cuda init");
        resp.result = juce::var(obj.get());
        EXPECT(MainComponent::formatNeuralStemFailure(resp) == "Local GPU server crashed on torch.cuda init");

        obj->setProperty("error_message", "Provider disabled in settings");
        EXPECT(MainComponent::formatNeuralStemFailure(resp).containsIgnoreCase("not configured"));

        obj->setProperty("error_message", "Backend not configured");
        EXPECT(MainComponent::formatNeuralStemFailure(resp).containsIgnoreCase("not configured"));
    }

    // 3. AudioStemInspector pop-out state, FX(N) live count, and NORM -16 button width
    {
        UI::AudioStemInspector stem;
        UI::AudioStemInspector::BoundStemState st;
        st.projectTrackIndex = 0;
        st.audioTrackId = 1;
        st.primaryClipId = 0;
        st.trackName = "Neural Lead";
        st.isNeuralStem = true;
        stem.bindToAudioTrack(st);
        stem.setBounds(0, 0, 680, UI::AudioStemInspector::kCompactHeight);
        EXPECT(stem.getPreferredHeight() == 124);
        EXPECT(stem.getFxCount() == 0);

        bool sawPopOutToggle = false;
        bool requestedPopOut = false;
        stem.onPopOutToggled = [&](bool want) {
            sawPopOutToggle = true;
            requestedPopOut = want;
        };
        stem.clickPopOutButtonForTest();
        EXPECT(sawPopOutToggle && requestedPopOut);

        stem.setPoppedOut(true);
        EXPECT(stem.isPoppedOut());
        EXPECT(stem.getPreferredHeight() == 0);
        stem.setFxCount(3);
        EXPECT(stem.getFxCount() == 3);
        stem.setPoppedOut(false);
        EXPECT(!stem.isPoppedOut());
        EXPECT(stem.getPreferredHeight() == 124);
    }

    // 4. ApolloSynthInspector engine pill width check (zero truncation for Analog, Drums, Ensemble)
    {
        UI::ApolloSynthInspector synth;
        const std::array<float, UI::ApolloSynthInspector::kNumMacros> defaultMacros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        synth.bindToTrack(0, "Synth Lead", "analog:classic_saw_lead", defaultMacros, defaultMacros, false);
        synth.setBounds(0, 0, 960, UI::ApolloSynthInspector::kExpandedHeight);
        const juce::Font pillFont(juce::FontOptions(10.0f, juce::Font::bold));
        int matched = 0;
        for (int i = 0; i < synth.getNumChildComponents(); ++i)
        {
            if (auto* btn = dynamic_cast<juce::TextButton*>(synth.getChildComponent(i)))
            {
                const auto txt = btn->getButtonText();
                if (txt == "Analog" || txt == "Drums" || txt == "Ensemble")
                {
                    EXPECT(btn->isVisible());
                    EXPECT(btn->getWidth() >= juce::GlyphArrangement::getStringWidthInt(pillFont, txt) + 8);
                    ++matched;
                }
            }
        }
        EXPECT(matched == 3);
    }

    std::cout << "[PASS] Slice 16.1 Breathing Pulse, Local GPU Error Formatter & Inspector Polish gate passed!" << std::endl;
}

void testSlice162SynthAuditionAndMasterWavOverlayGate()
{
    std::cout << "[TEST 28] Slice 16.2: Standalone Synth Audition (Basic/Analog/Drums/Ensemble + Master WAV Overlay)..." << std::endl;

    constexpr double sr = 48000.0;
    constexpr int blockSize = 512;
    ScopedTempDir tmp("apollo_s162_audition");

    auto renderLiveBlocks = [&](mmg::AudioEngine& eng, int numBlocks) -> juce::AudioBuffer<float>
    {
        juce::AudioBuffer<float> full(2, numBlocks * blockSize);
        full.clear();
        juce::AudioBuffer<float> chunk(2, blockSize);
        for (int b = 0; b < numBlocks; ++b)
        {
            chunk.clear();
            juce::AudioSourceChannelInfo info(&chunk, 0, blockSize);
            eng.getNextAudioBlock(info);
            for (int ch = 0; ch < 2; ++ch)
                full.copyFrom(ch, b * blockSize, chunk, ch, 0, blockSize);
        }
        return full;
    };

    // 1. Audition renders finite non-silent audio while transport is STOPPED across
    //    Basic (default_sine), Analog (analog:classic_saw_lead), Drums (studio:gm_808_drum_kit),
    //    and Ensemble (studio:warm_string_ensemble)
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        while (engine.getNumTracks() < 4)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        struct CaseSpec
        {
            const char* label;
            int trackIdx;
            const char* presetId;
            int midiNote;
            bool chordMode;
        };
        const CaseSpec cases[] = {
            { "Basic",    0, "default_sine",              60, false },
            { "Analog",   1, "analog:classic_saw_lead",   60, true  },
            { "Drums",    2, "studio:gm_808_drum_kit",    36, false },
            { "Ensemble", 3, "studio:warm_string_ensemble", 60, true }
        };

        for (const auto& c : cases)
        {
            EXPECT(!engine.isPlaying());
            EXPECT(engine.loadTrackInstrument(c.trackIdx, c.presetId));
            EXPECT(!engine.isTrackSynthAuditionActive(c.trackIdx));

            engine.triggerTrackSynthAudition(c.trackIdx, c.midiNote, 0.85f, c.chordMode);
            EXPECT(engine.isTrackSynthAuditionActive(c.trackIdx));

            const auto buf = renderLiveBlocks(engine, 20); // ~213 ms
            EXPECT(PerceptualProbe::allFinite(buf));
            const double rms = PerceptualProbe::measureRms(buf, 0, buf.getNumSamples());
            EXPECT(rms > 0.005);

            engine.stopTrackSynthAudition(c.trackIdx);
            EXPECT(!engine.isTrackSynthAuditionActive(c.trackIdx));
            // Drain release tail before next case
            (void)renderLiveBlocks(engine, 4);
        }
    }

    // 2. Audition renders audibly even when playbackMode == Master WAV (both STOPPED and PLAYING)
    {
        const juce::File silentMasterWav = tmp.dir.getChildFile("silent_master_ref.wav");
        juce::AudioBuffer<float> silentBuf(2, static_cast<int>(sr * 2.0));
        silentBuf.clear();
        EXPECT(writeWavFile(silentMasterWav, silentBuf, sr, 24));

        mmg::AudioEngine engine;
        engine.prepareToPlay(blockSize, sr);
        if (engine.getNumTracks() < 1)
            engine.addTrack("Lead Synth");
        EXPECT(engine.loadAudioFile(silentMasterWav));
        engine.setPreferLiveTracksMix(false);
        EXPECT(engine.hasAudioFileLoaded());
        EXPECT(engine.isUsingAudioFilePlayback());
        EXPECT(engine.loadTrackInstrument(0, "analog:classic_saw_lead"));

        // (a) Master WAV mode while STOPPED
        EXPECT(!engine.isPlaying());
        engine.triggerTrackSynthAudition(0, 60, 0.85f, true);
        EXPECT(engine.isTrackSynthAuditionActive(0));
        const auto stoppedMasterBuf = renderLiveBlocks(engine, 16);
        EXPECT(PerceptualProbe::allFinite(stoppedMasterBuf));
        EXPECT(PerceptualProbe::measureRms(stoppedMasterBuf, 0, stoppedMasterBuf.getNumSamples()) > 0.005);
        engine.stopTrackSynthAudition(0);
        EXPECT(!engine.isTrackSynthAuditionActive(0));

        // (b) Master WAV mode while PLAYING
        engine.play();
        EXPECT(engine.isPlaying());
        EXPECT(engine.isUsingAudioFilePlayback());
        engine.triggerTrackSynthAudition(0, 64, 0.85f, true);
        EXPECT(engine.isTrackSynthAuditionActive(0));
        const auto playingMasterBuf = renderLiveBlocks(engine, 16);
        EXPECT(PerceptualProbe::allFinite(playingMasterBuf));
        EXPECT(PerceptualProbe::measureRms(playingMasterBuf, 0, playingMasterBuf.getNumSamples()) > 0.005);
        engine.stopTrackSynthAudition(0);
        EXPECT(!engine.isTrackSynthAuditionActive(0));
        engine.stop();
        EXPECT(!engine.isPlaying());
    }

    std::cout << "[PASS] Slice 16.2 Synth Audition (4 engines + Master WAV Overlay) gate passed!" << std::endl;
}

//==============================================================================
// [TEST 29] Slice 17A Audio-Thread Crash-Repro Stress Gates:
//           G17-CRASH-AUDIO-1, G17-CRASH-AUDIO-2, G17-CRASH-AUDIO-4, G17-CRASH-AUDIO-6
//==============================================================================
void testSlice17aAudioThreadAndMasterGlueCrashHardeningGates()
{
    std::cout << "Running [TEST 29] Slice 17A Audio-Thread Crash-Repro Gates (G17-CRASH-AUDIO-1, 2, 4, 6)..." << std::endl;

    auto makeFxSlot = [](const juce::String& id,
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

    auto makeMasterGlueChainVar = [&]() -> juce::var
    {
        juce::Array<juce::var> arr;
        arr.add(makeFxSlot("mg_xover", "multiband", true, {
            { "xover_low_hz", 180.0f }, { "xover_high_hz", 3200.0f },
            { "low_gain_db", 0.5f }, { "mid_gain_db", 0.0f }, { "high_gain_db", 0.5f },
            { "low_width", 0.9f }, { "mid_width", 1.0f }, { "high_width", 1.15f },
            { "band_solo", 0.0f }
        }));
        arr.add(makeFxSlot("mg_cmp", "compressor", true, {
            { "threshold", -16.0f }, { "ratio", 2.5f }, { "attack", 15.0f },
            { "release", 120.0f }, { "makeup", 1.5f }
        }));
        arr.add(makeFxSlot("mg_clip", "clipper", true, {
            { "drive_db", 3.0f }, { "ceiling_db", -0.5f }, { "curve", 0.35f },
            { "oversample", 1.0f }, { "delta", 0.0f }, { "mix", 1.0f }
        }));
        arr.add(makeFxSlot("mg_lim", "limiter", true, {
            { "ceiling", -1.0f }, { "release", 80.0f }, { "gain", 2.0f }
        }));
        return juce::var(arr);
    };

    auto makeVocalChainVar = [&]() -> juce::var
    {
        juce::Array<juce::var> arr;
        arr.add(makeFxSlot("vc_eq", "eq", true, { { "low_gain", -2.5f }, { "high_gain", 2.5f } }));
        arr.add(makeFxSlot("vc_cmp", "compressor", true, { { "threshold", -18.0f }, { "ratio", 3.0f } }));
        arr.add(makeFxSlot("vc_rev", "reverb", true, { { "room_size", 0.55f }, { "mix", 0.22f } }));
        return juce::var(arr);
    };

    auto makeStemPunchVar = [&]() -> juce::var
    {
        juce::Array<juce::var> arr;
        arr.add(makeFxSlot("sp_tr", "transient", true, { { "attack", 0.35f }, { "sustain", -0.15f } }));
        arr.add(makeFxSlot("sp_clip", "clipper", true, { { "drive_db", 4.0f }, { "ceiling_db", -0.8f }, { "oversample", 1.0f } }));
        arr.add(makeFxSlot("sp_ms", "ms", true, { { "width", 1.15f }, { "xover_hz", 140.0f } }));
        return juce::var(arr);
    };

    //--------------------------------------------------------------------------
    // G17-CRASH-AUDIO-1: fastAnalogSynth UAF Repro (P0-AUDIO-1)
    // Load analog:gfunk_whine_lead -> audition -> switch to GM SF2 (loadSharedSF2 /
    // restoreTrackGmInstrument) while 2 threads hammer macro/deep-param + scope reads
    //--------------------------------------------------------------------------
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        if (engine.getNumTracks() == 0)
            engine.addTrack("Lead");

        const juce::File sf2File = findDefaultGmSoundFont();
        mmg::SF2Instrument sharedSf2;
        const bool hasSf2 = sf2File.existsAsFile() && sharedSf2.load(sf2File);
        if (hasSf2)
            sharedSf2.prepareToPlay(48000.0, 512);

        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        engine.triggerTrackSynthAudition(0, 60, 0.85f, false);
        {
            juce::AudioBuffer<float> tmp(2, 512);
            for (int b = 0; b < 8; ++b)
            {
                tmp.clear();
                juce::AudioSourceChannelInfo info(&tmp, 0, 512);
                engine.getNextAudioBlock(info);
            }
        }
        float scopeInit[256] = {};
        EXPECT(engine.copyTrackSynthScopeSamples(0, scopeInit, 256));

        std::atomic<bool> stopWorkers { false };
        std::atomic<int> readerIterations { 0 };
        std::thread readerThread([&]()
        {
            float scopeBuf[256];
            while (!stopWorkers.load(std::memory_order_acquire))
            {
                const int iter = readerIterations.fetch_add(1, std::memory_order_relaxed);
                (void)engine.getTrackSynthMacro(0, iter % mmg::ApolloAnalogSynth::kNumMacros);
                (void)engine.setTrackSynthMacro(0, (iter + 1) % mmg::ApolloAnalogSynth::kNumMacros,
                                                0.2f + 0.6f * static_cast<float>(iter % 10) / 10.0f);
                engine.setTrackSynthDeepParam(0, mmg::SynthDeepParamId::FilterResonance, 0.35f);
                (void)engine.exportTrackSynthDeepParamsJson(0);
                (void)engine.copyTrackSynthScopeSamples(0, scopeBuf, 256);
            }
        });

        std::thread audioThread([&]()
        {
            juce::AudioBuffer<float> blk(2, 512);
            while (!stopWorkers.load(std::memory_order_acquire))
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, 512);
                engine.getNextAudioBlock(info);
            }
        });

        for (int cycle = 0; cycle < 32; ++cycle)
        {
            if (hasSf2)
            {
                if ((cycle % 2) == 0)
                {
                    if (auto* tr = engine.getTrack(0))
                        tr->loadSharedSF2(sharedSf2, 0, cycle % 16);
                }
                else
                {
                    engine.restoreTrackGmInstrument(0, cycle % 16, 0);
                }
            }
            else
            {
                engine.restoreTrackGmInstrument(0, 0, 0);
            }
            if (cycle < 31)
            {
                EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
                engine.triggerTrackSynthAudition(0, 60 + (cycle % 7), 0.8f, false);
            }
        }

        // End on GM SF2 (loadSharedSF2) to verify scope returns false & zeroes output cleanly
        if (hasSf2)
        {
            if (auto* tr = engine.getTrack(0))
                EXPECT(tr->loadSharedSF2(sharedSf2, 0, 0));
        }
        else
        {
            engine.restoreTrackGmInstrument(0, 0, 0);
        }

        stopWorkers.store(true, std::memory_order_release);
        readerThread.join();
        audioThread.join();
        EXPECT(readerIterations.load() > 0);

        float scopeAfter[256];
        std::fill(std::begin(scopeAfter), std::end(scopeAfter), 99.0f);
        EXPECT(!engine.copyTrackSynthScopeSamples(0, scopeAfter, 256));
        bool allZeroed = true;
        for (float v : scopeAfter)
        {
            if (v != 0.0f)
            {
                allZeroed = false;
                break;
            }
        }
        EXPECT(allZeroed);
        engine.stopTrackSynthAudition(0);
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-AUDIO-2: Concurrent processAudioBlock + midiPitchWheel/CC
    // while main thread adds/removes tracks across 120 iterations (P0-AUDIO-2)
    //--------------------------------------------------------------------------
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        engine.setNativeBpm(140.0);

        // Load a dense looping MIDI sequence with PitchWheel + CC1 + Notes across ch 1..6
        // so MidiPlayer continuously dispatches midiPitchWheel / midiControlChange / notes
        // through fastTrackSlots during processAudioBlock!
        juce::MidiFile denseMidi;
        denseMidi.setTicksPerQuarterNote(960);
        for (int ch = 1; ch <= 6; ++ch)
        {
            juce::MidiMessageSequence seq;
            if (ch == 1)
                seq.addEvent(juce::MidiMessage::tempoMetaEvent(428571), 0.0);
            for (int step = 0; step < 32; ++step)
            {
                const double t = static_cast<double>(step) * 120.0;
                seq.addEvent(juce::MidiMessage::pitchWheel(ch, 8192 + ((step % 9) - 4) * 512), t);
                seq.addEvent(juce::MidiMessage::controllerEvent(ch, 1, (step * 17) % 128), t);
                seq.addEvent(juce::MidiMessage::noteOn(ch, 48 + ch * 3, (juce::uint8)96), t);
                seq.addEvent(juce::MidiMessage::noteOff(ch, 48 + ch * 3), t + 90.0);
            }
            seq.updateMatchedPairs();
            denseMidi.addTrack(seq);
        }
        engine.loadMidiData(denseMidi, false);
        while (engine.getNumTracks() < 6)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));
        engine.loadTrackInstrument(0, "analog:classic_saw_lead");
        engine.setPreferLiveTracksMix(true);
        engine.setLooping(true);
        engine.play();
        engine.triggerTrackSynthAudition(0, 60, 0.8f, false);

        std::atomic<bool> stopAudio { false };
        std::atomic<int> audioBlocks { 0 };
        std::thread audioThread([&]()
        {
            juce::AudioBuffer<float> blk(2, 512);
            while (!stopAudio.load(std::memory_order_acquire))
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, 512);
                engine.getNextAudioBlock(info);
                audioBlocks.fetch_add(1, std::memory_order_relaxed);
            }
        });

        for (int iter = 0; iter < 120; ++iter)
        {
            auto* added = engine.addTrack("TempTrack_" + juce::String(iter));
            EXPECT(added != nullptr);
            const int lastIdx = engine.getNumTracks() - 1;
            if (lastIdx >= 1)
            {
                engine.setMidiTrackFXChain(lastIdx, makeVocalChainVar());
                engine.removeTrack(lastIdx);
            }
            if ((iter % 15) == 0)
                engine.collectRetiredLiveFxChains();
        }

        stopAudio.store(true, std::memory_order_release);
        audioThread.join();
        engine.stopTrackSynthAudition(0);
        engine.stop();
        engine.collectRetiredLiveFxChains();
        EXPECT(audioBlocks.load() > 0);
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-AUDIO-4: Full User Master Glue Repro (Solo Track 0, Playing,
    // Audition Hold, Master Glue on track_0 & master, variable WASAPI block sizes,
    // live param sweeps, exportCurrentJson(), preset hot-swaps, retired GC)
    //--------------------------------------------------------------------------
    {
        constexpr double kSr = 48000.0;
        mmg::AudioEngine engine;
        engine.prepareToPlay(480, kSr);
        engine.setNativeBpm(100.0);

        // Build a looping 2-track MIDI song
        juce::MidiFile song;
        song.setTicksPerQuarterNote(960);
        juce::MidiMessageSequence leadSeq;
        leadSeq.addEvent(juce::MidiMessage::tempoMetaEvent(600000), 0.0); // 100 BPM
        for (int bar = 0; bar < 4; ++bar)
        {
            const double t0 = static_cast<double>(bar) * 960.0 * 4.0;
            leadSeq.addEvent(juce::MidiMessage::noteOn(1, 60 + (bar % 4) * 2, (juce::uint8)104), t0);
            leadSeq.addEvent(juce::MidiMessage::noteOff(1, 60 + (bar % 4) * 2), t0 + 960.0 * 3.5);
        }
        leadSeq.updateMatchedPairs();
        song.addTrack(leadSeq);

        juce::MidiMessageSequence bassSeq;
        for (int bar = 0; bar < 4; ++bar)
        {
            const double t0 = static_cast<double>(bar) * 960.0 * 4.0;
            bassSeq.addEvent(juce::MidiMessage::noteOn(2, 36, (juce::uint8)110), t0);
            bassSeq.addEvent(juce::MidiMessage::noteOff(2, 36), t0 + 960.0 * 3.5);
        }
        bassSeq.updateMatchedPairs();
        song.addTrack(bassSeq);

        engine.loadMidiData(song, false);
        while (engine.getNumTracks() < 2)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        EXPECT(engine.loadTrackInstrument(1, "analog:moog_sub_bass"));
        if (auto* t0 = engine.getTrack(0))
            t0->setSolo(true);

        engine.setPreferLiveTracksMix(true);
        engine.setLooping(true);
        engine.play();
        engine.triggerTrackSynthAudition(0, 60, 0.85f, true);

        const juce::var mgVar = makeMasterGlueChainVar();
        const juce::var vocalVar = makeVocalChainVar();
        const juce::var punchVar = makeStemPunchVar();
        EXPECT(engine.setMidiTrackFXChain(0, mgVar));
        EXPECT(engine.setBusFXChain("master", mgVar));

        std::atomic<bool> stopAudio { false };
        std::atomic<bool> anyNonFinite { false };
        std::atomic<float> maxAbsPeak { 0.0f };
        std::atomic<int> blocksRendered { 0 };

        std::thread audioThread([&]()
        {
            static constexpr int kSizes[] = { 441, 480, 512, 960, 1024 };
            juce::AudioBuffer<float> buf(2, 1024);
            int idx = 0;
            while (!stopAudio.load(std::memory_order_acquire))
            {
                const int n = kSizes[idx % 5];
                buf.clear(0, n);
                juce::AudioSourceChannelInfo info(&buf, 0, n);
                engine.getNextAudioBlock(info);
                float localPeak = 0.0f;
                for (int ch = 0; ch < 2; ++ch)
                {
                    const float* p = buf.getReadPointer(ch);
                    for (int s = 0; s < n; ++s)
                    {
                        if (!std::isfinite(p[s]))
                            anyNonFinite.store(true, std::memory_order_relaxed);
                        else
                            localPeak = juce::jmax(localPeak, std::abs(p[s]));
                    }
                }
                float prevPeak = maxAbsPeak.load(std::memory_order_relaxed);
                while (localPeak > prevPeak
                       && !maxAbsPeak.compare_exchange_weak(prevPeak, localPeak, std::memory_order_relaxed))
                {
                }
                blocksRendered.fetch_add(1, std::memory_order_relaxed);
                ++idx;
            }
        });

        for (int step = 0; step < 120; ++step)
        {
            const float norm = static_cast<float>(step % 20) / 19.0f;
            engine.setMidiTrackFXParameterLive(0, "mg_xover", "xover_low_hz", 80.0f + norm * 320.0f);
            engine.setMidiTrackFXParameterLive(0, "mg_xover", "xover_high_hz", 1800.0f + norm * 4200.0f);
            engine.setMidiTrackFXParameterLive(0, "mg_xover", "band_solo", static_cast<float>(step % 4));
            engine.setMidiTrackFXParameterLive(0, "mg_cmp", "threshold", -28.0f + norm * 18.0f);
            engine.setMidiTrackFXParameterLive(0, "mg_cmp", "ratio", 1.5f + norm * 6.5f);
            engine.setMidiTrackFXParameterLive(0, "mg_clip", "oversample", static_cast<float>(step % 2));
            engine.setMidiTrackFXParameterLive(0, "mg_clip", "delta", static_cast<float>((step / 2) % 2));
            engine.setMidiTrackFXParameterLive(0, "mg_clip", "ceiling_db", -3.0f + norm * 2.5f);
            engine.setMidiTrackFXParameterLive(0, "mg_lim", "gain", norm * 4.0f);
            engine.setMidiTrackFXParameterLive(0, "mg_lim", "routing", static_cast<float>(step % 3));

            engine.setBusFXParameterLive("master", "mg_xover", "band_solo", static_cast<float>((step + 1) % 4));
            engine.setBusFXParameterLive("master", "mg_clip", "oversample", static_cast<float>((step + 1) % 2));
            engine.setBusFXParameterLive("master", "mg_clip", "delta", 0.0f);
            engine.setBusFXParameterLive("master", "mg_lim", "ceiling", -1.0f);

            if ((step % 5) == 0)
            {
                const juce::String trackJson = engine.getMidiTrackFXChainJson(0);
                const juce::String masterJson = engine.getBusFXChainJson("master");
                EXPECT(trackJson.isNotEmpty());
                EXPECT(masterJson.isNotEmpty());
            }

            if ((step % 10) == 9)
            {
                EXPECT(engine.setMidiTrackFXChain(0, vocalVar));
                EXPECT(engine.setBusFXChain("master", punchVar));
                EXPECT(engine.setMidiTrackFXChain(0, punchVar));
                EXPECT(engine.setBusFXChain("master", mgVar));
                EXPECT(engine.setMidiTrackFXChain(0, mgVar));
                engine.collectRetiredLiveFxChains();
            }
        }

        stopAudio.store(true, std::memory_order_release);
        audioThread.join();
        engine.stopTrackSynthAudition(0);
        engine.stop();
        engine.collectRetiredLiveFxChains();

        EXPECT(blocksRendered.load() > 0);
        EXPECT(!anyNonFinite.load());
        EXPECT(maxAbsPeak.load() <= 1.0f);
        EXPECT(engine.getRetiredLiveFxChainCount() == 0);
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-AUDIO-6: VisualizationListener Register/Unregister + Free
    // 250x Under Active processAudioBlock (P1-AUDIO-1)
    //--------------------------------------------------------------------------
    {
        struct HeapVizListener : public mmg::AudioEngine::VisualizationListener
        {
            enum : uint32_t
            {
                kAliveMagic = 0xA11CE777u,
                kDeadMagic  = 0xDEADBEEFu
            };
            std::atomic<uint32_t> magic { kAliveMagic };
            std::atomic<int>* corruptCounter = nullptr;
            std::atomic<int>* callCounter = nullptr;

            ~HeapVizListener() override
            {
                magic.store(kDeadMagic, std::memory_order_release);
            }

            void audioSamplesReady(const float* left, const float* right, int numSamples) override
            {
                if (magic.load(std::memory_order_acquire) != kAliveMagic)
                {
                    if (corruptCounter != nullptr)
                        corruptCounter->fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                if (left != nullptr && right != nullptr && numSamples > 0 && callCounter != nullptr)
                    callCounter->fetch_add(1, std::memory_order_relaxed);
            }
        };

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        if (engine.getNumTracks() == 0)
            engine.addTrack("Lead");
        engine.loadTrackInstrument(0, "analog:classic_saw_lead");
        engine.triggerTrackSynthAudition(0, 60, 0.8f, false);

        std::atomic<bool> stopAudio { false };
        std::atomic<int> corruptReads { 0 };
        std::atomic<int> vizCallbacks { 0 };

        std::thread audioThread([&]()
        {
            juce::AudioBuffer<float> blk(2, 512);
            while (!stopAudio.load(std::memory_order_acquire))
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, 512);
                engine.getNextAudioBlock(info);
            }
        });

        for (int i = 0; i < 250; ++i)
        {
            auto listener = std::make_unique<HeapVizListener>();
            listener->corruptCounter = &corruptReads;
            listener->callCounter = &vizCallbacks;
            engine.addVisualizationListener(listener.get());
            std::this_thread::yield();
            engine.removeVisualizationListener(listener.get());
            listener.reset();
        }

        stopAudio.store(true, std::memory_order_release);
        audioThread.join();
        engine.stopTrackSynthAudition(0);

        EXPECT(corruptReads.load() == 0);
        EXPECT(vizCallbacks.load() >= 0);
    }

    std::cout << "[PASS] Slice 17A Audio-Thread Crash-Repro Gates (G17-CRASH-AUDIO-1, 2, 4, 6) passed!" << std::endl;
}

//==============================================================================
// [TEST 30] Slice 17C Strict Drums+Bass Conditioning Bed Gate (G17-ROLE-4)
//==============================================================================
void testSlice17cStrictDrumsBassConditioningBedGate()
{
    std::cout << "[TEST 30] Slice 17C Strict Drums+Bass Conditioning Bed Gate (G17-ROLE-4)..." << std::endl;

    // 1. Exhaustive pure rhythm-section classifier truth table
    {
        // Pure rhythm section -> TRUE
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Drums", "midi:drums") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("West Coast Bounce Kit", "studio:gm_808_drum_kit") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Percussion", "") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Track 10", "", 9) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Drum Kit", "") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("808 Sub", "studio:808_sub_glide") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Synth Bass", "analog:moog_sub_bass") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Bass", "") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Sub Bass", "gm_program:38") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Bass Guitar", "") == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("MPC Pads", "mpc_pads") == true);

        // Harmonic / melodic / vocal / stem tracks -> FALSE (must NEVER bleed into strict bed)
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Rhodes (Keys)", "studio:rhodes_mk1") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Electric Piano", "gm_program:4") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Keys", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Piano", "gm_program:0") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Organ", "gm_program:16") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Clav", "studio:funk_clav") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Warm Pad", "gm_program:89") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Neural Brass", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Brass Stabs", "gm_program:61") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Warm String Ensemble", "gm_program:48") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Electric Guitar", "studio:acoustic_guitar") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Whine Lead", "analog:classic_saw_lead") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Synth", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Synth Lead", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Moog Lead", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Choir", "studio:vocal_choir_pad") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Lead Vocal", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Audio Stem", "") == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Contrabass", "gm_program:43") == false);
    }

    ScopedTempDir tmp("apollo_s17c_strict_bed");
    constexpr double sr = 44100.0;
    constexpr double bpm = 120.0;
    constexpr int tpq = 480;

    auto addSustainedChannel = [&](juce::MidiFile& midi, int ch1Based, int midiNote, int vel)
    {
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::noteOn(ch1Based, midiNote, static_cast<juce::uint8>(vel)), 0.5 * tpq);
        seq.addEvent(juce::MidiMessage::noteOff(ch1Based, midiNote), 3.75 * tpq);
        seq.addEvent(juce::MidiMessage::noteOn(ch1Based, midiNote, static_cast<juce::uint8>(vel)), 4.5 * tpq);
        seq.addEvent(juce::MidiMessage::noteOff(ch1Based, midiNote), 7.75 * tpq);
        seq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
        seq.updateMatchedPairs();
        midi.addTrack(seq);
    };

    // 2. 4-track distinct-band Goertzel spectral proof: Drums + Bass preserved, Rhodes/Keys + Whine Lead dropped >= 25 dB
    double keysDropDb = 0.0;
    double leadDropDb = 0.0;
    double bassDeltaDb = 0.0;
    double drumDeltaDb = 0.0;
    {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        tempoSeq.updateMatchedPairs();
        midi.addTrack(tempoSeq);

        addSustainedChannel(midi, 1, 35, 92);  // Bass: B1 = 61.735 Hz
        addSustainedChannel(midi, 2, 72, 92);  // Rhodes (Keys): C5 = 523.251 Hz
        addSustainedChannel(midi, 3, 99, 100); // Whine Lead: D#7 = 2489.016 Hz

        juce::MidiMessageSequence drumSeq;
        for (int bar = 0; bar < 2; ++bar)
        {
            const double hitTick = static_cast<double>(bar * 4) * tpq;
            drumSeq.addEvent(juce::MidiMessage::noteOn(10, 36, static_cast<juce::uint8>(105)), hitTick);
            drumSeq.addEvent(juce::MidiMessage::noteOff(10, 36), hitTick + 0.25 * tpq);
            drumSeq.addEvent(juce::MidiMessage::noteOn(10, 42, static_cast<juce::uint8>(85)), hitTick);
            drumSeq.addEvent(juce::MidiMessage::noteOff(10, 42), hitTick + 0.125 * tpq);
        }
        drumSeq.addEvent(juce::MidiMessage::endOfTrack(), 8.0 * tpq);
        drumSeq.updateMatchedPairs();
        midi.addTrack(drumSeq);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        engine.resetAllTracksToCleanState();
        engine.getAudioTrackEngine().clearAllTracks();
        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(midi, false);

        while (engine.getNumTracks() <= 9)
            engine.addTrack("Track " + juce::String(engine.getNumTracks() + 1));

        auto setupSineTrack = [&](int idx, const char* name, float vol)
        {
            engine.loadTrackInstrument(idx, "");
            engine.setTrackDefaultSynthWaveform(idx, mmg::AudioEngine::DefaultSynthWaveform::Sine);
            engine.setTrackDefaultSynthParam(idx, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
            engine.setTrackDefaultSynthParam(idx, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
            engine.setTrackDefaultSynthParam(idx, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds, 0.02f);
            if (auto* tr = engine.getTrack(idx))
            {
                tr->setName(name);
                tr->setVolume(vol);
                tr->setPan(0.0f);
                tr->setMute(false);
                tr->setSolo(false);
            }
        };

        setupSineTrack(0, "Synth Bass", 0.22f);
        setupSineTrack(1, "Rhodes (Keys)", 0.22f);
        setupSineTrack(2, "Whine Lead", 0.24f);
        EXPECT(engine.loadTrackInstrument(9, "studio:gm_808_drum_kit", "West Coast Bounce Kit"));
        if (auto* dr = engine.getTrack(9))
        {
            dr->setName("West Coast Bounce Kit");
            dr->setVolume(0.30f);
            dr->setPan(0.0f);
            dr->setMute(false);
            dr->setSolo(false);
        }

        const juce::File fullRefWav = tmp.dir.getChildFile("g17_4_ref.wav");
        const juce::File brassRhythmWav = tmp.dir.getChildFile("g17_4_brass_rhythm.wav");
        const juce::File strictBedWav = tmp.dir.getChildFile("g17_4_strict_drums_bass.wav");

        mmg::AudioEngine::ConditioningBedResult refRes, brassRes, strictRes;
        EXPECT(engine.renderConditioningBedWav(fullRefWav, 1, 2, {}, &refRes, sr, 16, bpm, false));
        EXPECT(engine.renderConditioningBedWav(brassRhythmWav, 1, 2, "brass", &brassRes, sr, 16, bpm, false));
        EXPECT(engine.renderConditioningBedWav(strictBedWav, 1, 2, {}, &strictRes, sr, 16, bpm, true));

        EXPECT(brassRes.ok);
        EXPECT(brassRes.fellBackToFullMix);
        EXPECT(strictRes.ok);
        EXPECT(!strictRes.fellBackToFullMix);
        EXPECT(strictRes.matchedMidiTrackCount == 2);
        EXPECT(strictRes.mutedTrackNames.contains("Rhodes (Keys)"));
        EXPECT(strictRes.mutedTrackNames.contains("Whine Lead"));

        // Live mute/solo state strictly unchanged after strict render
        for (int i : { 0, 1, 2, 9 })
        {
            if (auto* tr = engine.getTrack(i))
            {
                EXPECT(!tr->isMuted());
                EXPECT(!tr->isSoloed());
            }
        }

        juce::AudioBuffer<float> refBuf, brassBuf, strictBuf;
        double refSr = 0.0, brassSr = 0.0, strictSr = 0.0;
        EXPECT(readWavFile(fullRefWav, refBuf, refSr));
        EXPECT(readWavFile(brassRhythmWav, brassBuf, brassSr));
        EXPECT(readWavFile(strictBedWav, strictBuf, strictSr));

        const int tonalStart = static_cast<int>(0.60 * sr);
        const int tonalLen   = static_cast<int>(1.10 * sr);
        const double refBassDb    = measureGoertzelDb(refBuf, sr, 61.735, tonalStart, tonalLen);
        const double strictBassDb = measureGoertzelDb(strictBuf, sr, 61.735, tonalStart, tonalLen);
        const double refKeysDb    = measureGoertzelDb(refBuf, sr, 523.251, tonalStart, tonalLen);
        const double brassKeysDb  = measureGoertzelDb(brassBuf, sr, 523.251, tonalStart, tonalLen);
        const double strictKeysDb = measureGoertzelDb(strictBuf, sr, 523.251, tonalStart, tonalLen);
        const double refLeadDb    = measureGoertzelDb(refBuf, sr, 2489.016, tonalStart, tonalLen);
        const double strictLeadDb = measureGoertzelDb(strictBuf, sr, 2489.016, tonalStart, tonalLen);

        keysDropDb  = refKeysDb - strictKeysDb;
        leadDropDb  = refLeadDb - strictLeadDb;
        bassDeltaDb = std::abs(strictBassDb - refBassDb);

        const int drumLen = static_cast<int>(0.20 * sr);
        const double refDrumRms    = PerceptualProbe::measureRms(refBuf, 0, drumLen);
        const double strictDrumRms = PerceptualProbe::measureRms(strictBuf, 0, drumLen);
        drumDeltaDb = std::abs(20.0 * std::log10(juce::jmax(strictDrumRms, 1e-9) / juce::jmax(refDrumRms, 1e-9)));

        EXPECT(refKeysDb > -35.0);
        EXPECT(brassKeysDb > -35.0);
        EXPECT(keysDropDb >= 25.0);
        EXPECT((brassKeysDb - strictKeysDb) >= 25.0);
        EXPECT(leadDropDb >= 25.0);
        EXPECT(bassDeltaDb <= 0.5);
        EXPECT(strictDrumRms > 0.01);
        EXPECT(drumDeltaDb <= 0.5);
    }

    // 3. Rhodes-only project: strictDrumsBassOnly=true mutes Rhodes completely (near-zero RMS) while preserving live state
    {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        tempoSeq.updateMatchedPairs();
        midi.addTrack(tempoSeq);
        addSustainedChannel(midi, 1, 72, 96); // Rhodes only

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        engine.resetAllTracksToCleanState();
        engine.getAudioTrackEngine().clearAllTracks();
        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(midi, false);
        engine.loadTrackInstrument(0, "");
        engine.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
        engine.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr = engine.getTrack(0))
        {
            tr->setName("Rhodes (Keys)");
            tr->setVolume(0.25f);
            tr->setMute(false);
            tr->setSolo(false);
        }

        const juce::File rhodesNonStrictWav = tmp.dir.getChildFile("g17_4_rhodes_nonstrict.wav");
        const juce::File rhodesStrictWav    = tmp.dir.getChildFile("g17_4_rhodes_strict.wav");
        mmg::AudioEngine::ConditioningBedResult nonStrictRes, strictRes;

        EXPECT(engine.renderConditioningBedWav(rhodesNonStrictWav, 1, 2, {}, &nonStrictRes, sr, 16, bpm, false));
        EXPECT(engine.renderConditioningBedWav(rhodesStrictWav, 1, 2, {}, &strictRes, sr, 16, bpm, true));

        EXPECT(nonStrictRes.rmsLinear > 0.01f);
        EXPECT(strictRes.ok);
        EXPECT(strictRes.matchedMidiTrackCount == 1);
        EXPECT(strictRes.mutedTrackNames.contains("Rhodes (Keys)"));
        EXPECT(strictRes.rmsLinear < 1e-4f);
        EXPECT(strictRes.peakLinear < 1e-3f);

        juce::AudioBuffer<float> strictOnlyBuf;
        double strictOnlySr = 0.0;
        EXPECT(readWavFile(rhodesStrictWav, strictOnlyBuf, strictOnlySr));
        const double strictOnlyRms = PerceptualProbe::measureRms(strictOnlyBuf, 0, strictOnlyBuf.getNumSamples());
        EXPECT(strictOnlyRms < 1e-4);

        // Live Rhodes track remains unmuted after render
        if (auto* tr = engine.getTrack(0))
            EXPECT(!tr->isMuted());
    }

    std::cout << "[PASS] Slice 17C Strict Drums+Bass Bed Gate (G17-ROLE-4) passed! "
              << "keysDrop=" << keysDropDb << " dB, leadDrop=" << leadDropDb
              << " dB, bassDelta=" << bassDeltaDb << " dB, drumDelta=" << drumDeltaDb << " dB" << std::endl;
}

//==============================================================================
// [TEST 31] Slice 21C Timpani & Orchestral Pitched Percussion Exclusion Gate (G21C-4)
//==============================================================================
void testSlice21cTimpaniAndOrchestralPercussionExclusionGate()
{
    std::cout << "[TEST 31] Slice 21C Timpani & Orchestral Percussion Exclusion Gate (G21C-4)..." << std::endl;

    // 1. Orchestral pitched percussion must NEVER be classified as pure rhythm section (even on Ch 9)
    {
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Timpani (Drums)", "midi:drums", 9) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Timpani (Drums)", "gm_program:47", 9) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Timpani", "gm_program:47", 5) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Orchestral Kettledrums", "", 9) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Tubular Bells", "gm_program:14", 6) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Gong", "", 9) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Chimes", "gm_program:14", 7) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Glockenspiel", "gm_program:9", 4) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Marimba", "gm_program:12", 4) == false);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Vibraphone", "gm_program:11", 4) == false);
    }

    // 2. All 11 real drum-kit / 808 / bass rhythm-section tracks stay true (zero regression)
    {
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Drums", "midi:drums", 9) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("West Coast Bounce Kit", "studio:gm_808_drum_kit", 9) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Percussion", "", 9) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Track 10", "", 9) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Drum Kit", "mpc_pads", 0) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("808 Sub", "studio:808_sub_glide", 1) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Synth Bass", "analog:moog_sub_bass", 1) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Bass", "", 1) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Sub Bass", "gm_program:38", 1) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Bass Guitar", "gm_program:33", 2) == true);
        EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("MPC Pads", "mpc_pads", 3) == true);
    }

    // 3. Full Symphony fixture (Strings, Choir, Cello, Brass, Flute, Timpani (Drums) on Ch 9)
    //    yields 0 pure rhythm tracks in strict drums_bass_only bed render (near-zero RMS, all 6 muted)
    {
        constexpr double sr = 44100.0;
        constexpr double bpm = 120.0;
        constexpr int tpq = 960;

        auto addSustained = [&](juce::MidiFile& mf, int oneBasedCh, int noteNum, int vel) {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(oneBasedCh, noteNum, static_cast<juce::uint8>(vel)), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(oneBasedCh, noteNum), static_cast<double>(tpq * 8));
            seq.updateMatchedPairs();
            mf.addTrack(seq);
        };

        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        {
            juce::MidiMessageSequence tempoSeq;
            tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
            tempoSeq.updateMatchedPairs();
            midi.addTrack(tempoSeq);
        }
        addSustained(midi, 1, 64, 96);  // Track 0: Strings
        addSustained(midi, 2, 67, 96);  // Track 1: Choir
        addSustained(midi, 3, 48, 96);  // Track 2: Cello
        addSustained(midi, 4, 60, 96);  // Track 3: Brass
        addSustained(midi, 5, 76, 96);  // Track 4: Flute
        addSustained(midi, 10, 41, 110); // Track 9 (Ch 10 / 0-based 9): Timpani (Drums)

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        engine.resetAllTracksToCleanState();
        engine.getAudioTrackEngine().clearAllTracks();
        engine.setNativeBpm(bpm);
        engine.setPlaybackBpm(bpm);
        engine.setPreferLiveTracksMix(true);
        engine.loadMidiData(midi, false);

        struct OrchTrackSpec { int idx; const char* name; };
        const OrchTrackSpec specs[] = {
            { 0, "Strings" },
            { 1, "Choir" },
            { 2, "Cello" },
            { 3, "Brass" },
            { 4, "Flute" },
            { 9, "Timpani (Drums)" }
        };
        for (const auto& s : specs)
        {
            engine.loadTrackInstrument(s.idx, "");
            engine.setTrackDefaultSynthWaveform(s.idx, mmg::AudioEngine::DefaultSynthWaveform::Sine);
            engine.setTrackDefaultSynthParam(s.idx, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
            engine.setTrackDefaultSynthParam(s.idx, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
            if (auto* tr = engine.getTrack(s.idx))
            {
                tr->setName(s.name);
                tr->setVolume(0.25f);
                tr->setMute(false);
                tr->setSolo(false);
            }
        }

        ScopedTempDir tmp("g21c4_symphony_bed");
        const juce::File strictWav = tmp.dir.getChildFile("symphony_strict_bed.wav");
        mmg::AudioEngine::ConditioningBedResult strictRes;
        EXPECT(engine.renderConditioningBedWav(strictWav, 1, 2, {}, &strictRes, sr, 16, bpm, true));
        EXPECT(strictRes.ok);
        EXPECT(strictRes.matchedMidiTrackCount >= 6);
        EXPECT(strictRes.mutedTrackNames.contains("Strings"));
        EXPECT(strictRes.mutedTrackNames.contains("Choir"));
        EXPECT(strictRes.mutedTrackNames.contains("Cello"));
        EXPECT(strictRes.mutedTrackNames.contains("Brass"));
        EXPECT(strictRes.mutedTrackNames.contains("Flute"));
        EXPECT(strictRes.mutedTrackNames.contains("Timpani (Drums)"));
        EXPECT(strictRes.rmsLinear < 1e-4f);
        EXPECT(strictRes.peakLinear < 1e-3f);

        // Live tracks remain unmuted after offline bed render
        for (const auto& s : specs)
            if (auto* tr = engine.getTrack(s.idx))
                EXPECT(!tr->isMuted());
    }

    std::cout << "[PASS] Slice 21C Timpani & Orchestral Percussion Exclusion Gate (G21C-4) passed!" << std::endl;
}

//==============================================================================
// [TEST 32] G21.1-A1: Timpani & Orchestral GM Preservation vs Unpinned Expansions
//==============================================================================
void testG211A1_TimpaniAndOrchestralGmPreservation()
{
    std::cout << "Running testG211A1_TimpaniAndOrchestralGmPreservation..." << std::endl;

    // 1. InstrumentCatalog::resolveDefaultForRole("Timpani (Drums)", "cinematic") must return empty
    //    even when an unpinned playable .xpm drum kit ("Kit Adventurous 108") is indexed in Drums!
    ScopedTempDir tmp("g211a1_catalog");
    const auto drumsDir = tmp.dir.getChildFile("Drums");
    drumsDir.createDirectory();

    const auto kickWav = drumsDir.getChildFile("kick_108.wav");
    {
        juce::AudioBuffer<float> buf(1, 2048);
        for (int i = 0; i < 2048; ++i)
            buf.setSample(0, i, 0.5f * std::sin(2.0f * juce::MathConstants<float>::pi * 80.0f * (float)i / 44100.0f));
        std::unique_ptr<juce::OutputStream> out(kickWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions().withSampleRate(44100.0).withNumChannels(1).withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer)
            writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }

    const auto xpmFile = drumsDir.getChildFile("Kit Adventurous 108.xpm");
    const juce::String xpmXml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<MPCVObject><Program type=\"Drum\"><ProgramName>Kit Adventurous 108</ProgramName>"
        "<Instruments><Instrument number=\"1\"><Layers><Layer number=\"1\">"
        "<Active>True</Active><SampleName>kick_108</SampleName><SampleFile>kick_108.wav</SampleFile>"
        "</Layer></Layers></Instrument></Instruments></Program></MPCVObject>\n";
    EXPECT(xpmFile.replaceWithText(xpmXml));

    mmg::InstrumentCatalog catalog;
    catalog.clear();
    const int imported = catalog.importSourceFolder(tmp.dir, false, tmp.dir);
    EXPECT(imported >= 1);

    // Sanity check: Drums in trap DOES resolve to the indexed expansion kit
    const juce::String trapDrumId = catalog.resolveDefaultForRole("Drums", "trap", true);
    EXPECT(trapDrumId.isNotEmpty());

    // Timpani (Drums) in cinematic MUST return empty (NEVER Kit Adventurous 108)
    const juce::String timpaniId = catalog.resolveDefaultForRole("Timpani (Drums)", "cinematic", true);
    EXPECT(timpaniId.isEmpty());
    EXPECT(!timpaniId.containsIgnoreCase("Adventurous"));

    // 2. AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion policy checks
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        47, 10, "Timpani (Drums)", "cinematic", "xpm", "Drums", "drum_kit"));
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        47, 9, "Timpani (Drums)", "cinematic", "xpm", "Drums", "drum_kit"));
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        43, 2, "Contrabass", "cinematic", "xpm", "Bass", "bass"));
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        60, 3, "French Horn", "cinematic", "xpm", "Brass", "brass"));
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        48, 0, "Strings", "cinematic", "xpm", "Strings", "strings"));

    // v1.0.1 beat-genre parity: generic "Drums" in trap preserves GM SF2 over unpinned expansions,
    // while explicit electronic/trap expansion kits and non-beat electronic genres MUST NOT be blocked.
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "trap", "xpm", "Drums", "drum_kit"));
    EXPECT(!mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Trap 808 Drums", "trap", "xpm", "Drums", "drum_kit"));
    EXPECT(!mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "edm", "xpm", "Drums", "drum_kit"));

    // G21A-01 compatibility: shouldPreserveGmSoundFontOverAutoSynth stays intact for sfz:custom_strings
    EXPECT(!mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        48, 0, "Strings", "cinematic", "sfz:custom_strings"));

    std::cout << "[PASS] G21.1-A1 Timpani & Orchestral GM Preservation passed!" << std::endl;
}

//==============================================================================
// [TEST 33] G21.1-A3: Click-Free EOS Fade-Out & Manual stop()/pause() De-Click
//==============================================================================
void testG211A3_ClickFreeEosAndManualStopDeclick()
{
    std::cout << "Running testG211A3_ClickFreeEosAndManualStopDeclick..." << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 256;
    constexpr int tpq = 960;

    // 1. Natural EOS on MIDI + hot Aux Hall Reverb: smooth fade-out, < 1e-6f within <= 20 ms,
    //    and zero Bar-1 note re-trigger spike!
    {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        {
            juce::MidiMessageSequence tempoSeq;
            tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
            midi.addTrack(tempoSeq);

            juce::MidiMessageSequence seq;
            // Full 1-bar clip (2.00 s = 4 beats @ 120 BPM) with hot chord sustaining right to EOS
            seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)115), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 67, (juce::uint8)115), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 60), tpq * 3.96);
            seq.addEvent(juce::MidiMessage::noteOff(1, 67), tpq * 3.96);
            seq.updateMatchedPairs();
            midi.addTrack(seq);
        }

        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        eng.loadMidiData(midi, false);
        eng.setPreferLiveTracksMix(true);
        eng.setAuxReverbSize(0.78f);
        eng.setAuxReverbDamping(0.42f);
        eng.setAuxReturnLevel(0, 1.0f);
        eng.loadTrackInstrument(0, "");
        eng.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.005f);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr = eng.getTrack(0))
        {
            tr->setVolume(0.85f);
            tr->setAuxSendLevel(0, 0.35f);
        }

        eng.play();
        const int totalBlocks = static_cast<int>(std::ceil((2.30 * sr) / blockSize));
        std::vector<float> outL;
        outL.reserve(static_cast<size_t>(totalBlocks * blockSize));
        juce::AudioBuffer<float> blk(2, blockSize);
        for (int b = 0; b < totalBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const float* p = blk.getReadPointer(0);
            for (int i = 0; i < blockSize; ++i)
                outL.push_back(p[i]);
        }
        eng.stop();

        const int preEosSample = static_cast<int>(1.80 * sr);
        float preEosPeak = 0.0f;
        for (int i = preEosSample; i < preEosSample + 2048 && i < static_cast<int>(outL.size()); ++i)
            preEosPeak = juce::jmax(preEosPeak, std::abs(outL[static_cast<size_t>(i)]));
        EXPECT(preEosPeak > 0.05f);

        // Inspect EOS transition region (1.95 s .. 2.30 s) for step clicks and silent tail
        const int eosRegionStart = static_cast<int>(1.95 * sr);
        float maxDelta = 0.0f;
        for (int i = eosRegionStart + 1; i < static_cast<int>(outL.size()); ++i)
            maxDelta = juce::jmax(maxDelta, std::abs(outL[static_cast<size_t>(i)] - outL[static_cast<size_t>(i - 1)]));
        EXPECT(maxDelta < 0.05f);

        // After 1-bar EOS (2.00 s) + 20 ms cosine fade-out + 1 block (~2.04 s onward), output MUST be < 1e-6f (zero Bar-1 re-trigger!)
        const int postFadeStart = static_cast<int>(2.04 * sr);
        float postFadePeak = 0.0f;
        for (int i = postFadeStart; i < static_cast<int>(outL.size()); ++i)
            postFadePeak = juce::jmax(postFadePeak, std::abs(outL[static_cast<size_t>(i)]));
        EXPECT(postFadePeak < 1.0e-6f);
    }

    // 2. Manual stop() & pause() mid-tone de-click: maxAdjacentDelta < 0.05f & decays < 1e-6f within <= 20 ms
    auto runManualDeclickCase = [&](bool usePause) {
        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        eng.setPreferLiveTracksMix(true);
        eng.loadTrackInstrument(0, "");
        eng.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.002f);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr = eng.getTrack(0))
            tr->setVolume(0.9f);

        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        {
            juce::MidiMessageSequence tempoSeq;
            tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
            midi.addTrack(tempoSeq);
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(1, 57, (juce::uint8)120), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 57), tpq * 8.0);
            seq.updateMatchedPairs();
            midi.addTrack(seq);
        }
        eng.loadMidiData(midi, false);
        eng.play();

        juce::AudioBuffer<float> blk(2, blockSize);
        float lastBeforeStop = 0.0f;
        // Render until last sample of block is distinctly non-zero (> 0.10f) to stress step discontinuity
        for (int b = 0; b < 40; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            lastBeforeStop = blk.getSample(0, blockSize - 1);
            if (b >= 6 && std::abs(lastBeforeStop) > 0.12f)
                break;
        }
        EXPECT(std::abs(lastBeforeStop) > 0.05f);

        if (usePause)
            eng.pause();
        else
            eng.stop();

        // Render 30 ms of post-stop blocks and verify smooth de-click decay to < 1e-6f within <= 20 ms
        const int postBlocks = static_cast<int>(std::ceil((0.035 * sr) / blockSize));
        std::vector<float> tail;
        tail.reserve(static_cast<size_t>(postBlocks * blockSize));
        for (int b = 0; b < postBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const float* p = blk.getReadPointer(0);
            for (int i = 0; i < blockSize; ++i)
                tail.push_back(p[i]);
        }

        float maxDelta = std::abs(tail[0] - lastBeforeStop);
        for (size_t i = 1; i < tail.size(); ++i)
            maxDelta = juce::jmax(maxDelta, std::abs(tail[i] - tail[i - 1]));
        EXPECT(maxDelta < 0.05f);

        const size_t twentyMsIdx = static_cast<size_t>(std::ceil(0.020 * sr));
        float peakAfter20ms = 0.0f;
        for (size_t i = twentyMsIdx; i < tail.size(); ++i)
            peakAfter20ms = juce::jmax(peakAfter20ms, std::abs(tail[i]));
        EXPECT(peakAfter20ms < 1.0e-6f);

        eng.stop();
    };

    runManualDeclickCase(false); // manual stop()
    runManualDeclickCase(true);  // manual pause()

    std::cout << "[PASS] G21.1-A3 Click-Free EOS & Manual stop()/pause() De-Click passed!" << std::endl;
}

//==============================================================================
// [TEST 34] G21.1-B3: Mix Property Auto-Switch (sendA/sendB/width/returnA/returnB)
//==============================================================================
void testG211B3_MixPropAutoSwitchContract()
{
    std::cout << "Running testG211B3_MixPropAutoSwitchContract..." << std::endl;

    constexpr double sr = 44100.0;
    ScopedTempDir tmp("g211b3_autoswitch");
    const auto masterWav = tmp.dir.getChildFile("master_ref.wav");
    {
        juce::AudioBuffer<float> buf(2, static_cast<int>(sr * 1.0));
        buf.clear();
        std::unique_ptr<juce::OutputStream> out(masterWav.createOutputStream());
        EXPECT(out != nullptr);
        juce::WavAudioFormat wav;
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions().withSampleRate(sr).withNumChannels(2).withBitsPerSample(16));
        EXPECT(writer != nullptr);
        if (writer)
            writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
    }

    Project::ProjectState ps;
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    ps.addMidiTrack("Strings", "gm_program:48");
    ps.addNote(60, 0.0, 2.0, 100, 0);

    mmg::AudioEngine eng;
    eng.prepareToPlay(512, sr);
    eng.loadMidiData(ps.exportCompedMidiFile(), false);
    EXPECT(eng.loadAudioFile(masterWav));

    // Mirror MainComponent::valueTreePropertyChanged + setPlaybackMixMode SSOT contract
    struct MixModeRouter : public juce::ValueTree::Listener
    {
        Project::ProjectState& state;
        mmg::AudioEngine& engine;
        bool arrangeMasterMode = true;
        bool mixerMasterMode = true;
        int switchCount = 0;

        MixModeRouter(Project::ProjectState& s, mmg::AudioEngine& e) : state(s), engine(e)
        {
            state.addStateListener(this);
        }
        ~MixModeRouter() override { state.removeStateListener(this); }

        void setPlaybackMixMode(bool preferLive)
        {
            engine.setPreferLiveTracksMix(preferLive);
            state.setPreferLiveMix(preferLive);
            const bool isMaster = engine.isUsingAudioFilePlayback();
            arrangeMasterMode = isMaster;
            mixerMasterMode = isMaster;
            if (preferLive)
                ++switchCount;
        }

        void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override
        {
            if (tree.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(tree))
            {
                const bool isMixProp = (property == Project::IDs::volume
                                     || property == Project::IDs::pan
                                     || property == Project::IDs::mute
                                     || property == Project::IDs::solo
                                     || property == Project::IDs::sendA
                                     || property == Project::IDs::sendB
                                     || property == Project::IDs::stereoWidth);
                if (isMixProp && engine.isUsingAudioFilePlayback() && engine.hasMidiLoaded())
                    setPlaybackMixMode(true);
            }
            else if (tree.hasType(Project::IDs::MIXER))
            {
                const bool isAuxReturnProp = (property == Project::IDs::returnALevel
                                           || property == Project::IDs::returnAMuted
                                           || property == Project::IDs::returnBLevel
                                           || property == Project::IDs::returnBMuted);
                if (isAuxReturnProp && engine.isUsingAudioFilePlayback() && engine.hasMidiLoaded())
                    setPlaybackMixMode(true);
            }
        }
    };

    MixModeRouter router(ps, eng);

    auto resetToMasterWav = [&]() {
        router.setPlaybackMixMode(false);
        EXPECT(eng.isUsingAudioFilePlayback());
        EXPECT(!ps.getPreferLiveMix());
        EXPECT(router.arrangeMasterMode);
        EXPECT(router.mixerMasterMode);
    };

    auto expectSwitchedToLive = [&]() {
        EXPECT(!eng.isUsingAudioFilePlayback());
        EXPECT(eng.isPreferLiveTracksMix());
        EXPECT(ps.getPreferLiveMix());
        EXPECT(!router.arrangeMasterMode);
        EXPECT(!router.mixerMasterMode);
    };

    resetToMasterWav();
    ps.setTrackAuxSend(0, 0, 0.42f); // sendA
    expectSwitchedToLive();

    resetToMasterWav();
    ps.setTrackAuxSend(0, 1, 0.31f); // sendB
    expectSwitchedToLive();

    resetToMasterWav();
    ps.setTrackStereoWidth(0, 1.35f); // stereoWidth
    expectSwitchedToLive();

    resetToMasterWav();
    ps.setAuxReturnLevel(0, 0.72f); // returnALevel
    expectSwitchedToLive();

    resetToMasterWav();
    ps.setAuxReturnMuted(0, true); // returnAMuted
    expectSwitchedToLive();

    resetToMasterWav();
    ps.setAuxReturnLevel(1, 0.64f); // returnBLevel
    expectSwitchedToLive();

    resetToMasterWav();
    ps.setAuxReturnMuted(1, true); // returnBMuted
    expectSwitchedToLive();

    // Master Volume/Mute works in Master WAV mode and MUST NOT force a switch to Live Mix
    resetToMasterWav();
    ps.setMasterVolume(0.82f);
    ps.setMasterMuted(true);
    EXPECT(eng.isUsingAudioFilePlayback());
    EXPECT(router.arrangeMasterMode);
    EXPECT(router.mixerMasterMode);

    std::cout << "[PASS] G21.1-B3 Mix Property Auto-Switch Contract passed!" << std::endl;
}

//==============================================================================
// [TEST 35] G21.1-C3: Orchestral Bass/Cello Pure-Rhythm Exclusion Gate
//==============================================================================
void testG211C3_OrchestralCelloRhythmSectionExclusion()
{
    std::cout << "Running testG211C3_OrchestralCelloRhythmSectionExclusion..." << std::endl;

    // Orchestral bowed strings, woodwinds, brass, and pitched percussion MUST return false
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Bass: cello", "gm_program:42", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Cello (Bass)", "gm_program:42", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Contrabass", "gm_program:43", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Bass: contrabass", "gm_program:43", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Bassoon", "gm_program:70", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Bass: bassoon", "gm_program:70", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Tuba", "gm_program:58", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Bass: tuba", "gm_program:58", 2));
    EXPECT(!mmg::AudioEngine::isTrackPureRhythmSection("Drums: timpani", "gm_program:47", 5));

    // Genuine rhythm-section tracks MUST still return true
    EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Drums", "midi:drums", 9));
    EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Bass", "gm_program:33", 1));
    EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("Sub Bass", "gm_program:38", 1));
    EXPECT(mmg::AudioEngine::isTrackPureRhythmSection("808 Sub", "analog:moog_sub_bass", 1));

    std::cout << "[PASS] G21.1-C3 Orchestral Cello Rhythm-Section Exclusion passed!" << std::endl;
}

//==============================================================================
// [TEST 36] G21.2-A1: First-Stop EOS Race & Resampler Flush
//==============================================================================
void testG212A1_FirstStopEosRaceAndResamplerFlush()
{
    std::cout << "Running testG212A1_FirstStopEosRaceAndResamplerFlush..." << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 256;
    constexpr int tpq = 960;

    // 1. Master WAV (48 kHz source played at 44.1 kHz -> active ResamplingAudioSource)
    //    Run through EOS (MutedWaitingForStop) while interleaving stop() + processAudioBlock(),
    //    asserting zero sample discontinuity (< 0.05f), zero Bar-1 leak during stop teardown,
    //    and clean restart (proving eosFadeState == Inactive and resampler flushed).
    {
        ScopedTempDir tmp("g212a1_eos_wav_race");
        const auto wavFile = tmp.dir.getChildFile("hot_48k_eos.wav");
        constexpr double wavSr = 48000.0;
        constexpr double wavDurSec = 0.80;
        const int wavSamples = static_cast<int>(wavSr * wavDurSec);
        {
            juce::AudioBuffer<float> buf(2, wavSamples);
            const double twoPi = juce::MathConstants<double>::twoPi;
            for (int i = 0; i < wavSamples; ++i)
            {
                const float s = 0.65f * static_cast<float>(std::sin(twoPi * 220.0 * static_cast<double>(i) / wavSr));
                buf.setSample(0, i, s);
                buf.setSample(1, i, s);
            }
            std::unique_ptr<juce::OutputStream> out(wavFile.createOutputStream());
            EXPECT(out != nullptr);
            juce::WavAudioFormat wav;
            auto writer = wav.createWriterFor(
                out,
                juce::AudioFormatWriterOptions().withSampleRate(wavSr).withNumChannels(2).withBitsPerSample(16));
            EXPECT(writer != nullptr);
            if (writer != nullptr)
                writer->writeFromAudioSampleBuffer(buf, 0, wavSamples);
        }

        for (int iter = 0; iter < 3; ++iter)
        {
            mmg::AudioEngine eng;
            eng.prepareToPlay(blockSize, sr);
            EXPECT(eng.loadAudioFile(wavFile));
            eng.setPreferLiveTracksMix(false);
            eng.setLooping(false);

            eng.play();

            // Render up to ~0.86 s (past 0.80 s EOS + 20 ms cosine fade-out -> MutedWaitingForStop)
            const int preStopBlocks = static_cast<int>(std::ceil((0.86 * sr) / blockSize));
            std::vector<float> outL;
            outL.reserve(static_cast<size_t>((preStopBlocks + 48) * blockSize));
            juce::AudioBuffer<float> blk(2, blockSize);

            for (int b = 0; b < preStopBlocks; ++b)
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
                eng.processAudioBlock(nullptr, 0, info);
                const float* p = blk.getReadPointer(0);
                for (int i = 0; i < blockSize; ++i)
                    outL.push_back(p[i]);
            }

            // Concurrently invoke stop() while interleaving processAudioBlock() calls
            std::atomic<bool> stopFinished { false };
            std::thread stopThread([&]() {
                eng.stop();
                stopFinished.store(true, std::memory_order_release);
            });

            int interleavedBlocks = 0;
            while (!stopFinished.load(std::memory_order_acquire) || interleavedBlocks < 16)
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
                eng.processAudioBlock(nullptr, 0, info);
                const float* p = blk.getReadPointer(0);
                for (int i = 0; i < blockSize; ++i)
                    outL.push_back(p[i]);
                ++interleavedBlocks;
                if (interleavedBlocks > 200)
                    break;
            }
            stopThread.join();

            // Verify clean Stopped state after stop() returns
            EXPECT(eng.getTransportState() == mmg::AudioEngine::TransportState::Stopped);

            // Verify active pre-EOS signal existed (~0.40 s)
            const int preEosIdx = static_cast<int>(0.40 * sr);
            float preEosPeak = 0.0f;
            for (int i = preEosIdx; i < preEosIdx + 1024 && i < static_cast<int>(outL.size()); ++i)
                preEosPeak = juce::jmax(preEosPeak, std::abs(outL[static_cast<size_t>(i)]));
            EXPECT(preEosPeak > 0.20f);

            // Verify zero sample discontinuity across EOS transition + concurrent stop() teardown
            const int eosCheckStart = static_cast<int>(0.75 * sr);
            float maxAdjacentDelta = 0.0f;
            for (int i = eosCheckStart + 1; i < static_cast<int>(outL.size()); ++i)
                maxAdjacentDelta = juce::jmax(
                    maxAdjacentDelta,
                    std::abs(outL[static_cast<size_t>(i)] - outL[static_cast<size_t>(i - 1)]));
            EXPECT(maxAdjacentDelta < 0.05f);

            // Verify zero Bar-1 leak during stop teardown (after EOS fade settles ~0.84 s onward)
            const int postFadeStart = static_cast<int>(0.84 * sr);
            float teardownLeakPeak = 0.0f;
            for (int i = postFadeStart; i < static_cast<int>(outL.size()); ++i)
                teardownLeakPeak = juce::jmax(teardownLeakPeak, std::abs(outL[static_cast<size_t>(i)]));
            EXPECT(teardownLeakPeak < 1.0e-6f);

            // Verify eosFadeState == Inactive and resampler cleanly flushed:
            // restarting play() immediately renders active audio with smooth sample-0 onset.
            eng.play();
            float restartPeak = 0.0f;
            float firstRestartSample = 0.0f;
            for (int b = 0; b < 16; ++b)
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
                eng.processAudioBlock(nullptr, 0, info);
                if (b == 0)
                    firstRestartSample = blk.getSample(0, 0);
                restartPeak = juce::jmax(restartPeak, blk.getMagnitude(0, 0, blockSize));
            }
            EXPECT(std::abs(firstRestartSample) < 0.05f);
            EXPECT(restartPeak > 0.20f);
            eng.stop();
        }
    }

    // 2. Live Mix MIDI + Aux Reverb concurrent EOS -> stop() interleaving
    {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        {
            juce::MidiMessageSequence tempoSeq;
            tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
            midi.addTrack(tempoSeq);

            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)118), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 67, (juce::uint8)118), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 60), tpq * 3.96);
            seq.addEvent(juce::MidiMessage::noteOff(1, 67), tpq * 3.96);
            seq.updateMatchedPairs();
            midi.addTrack(seq);
        }

        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        eng.loadMidiData(midi, false);
        eng.setPreferLiveTracksMix(true);
        eng.setLooping(false);
        eng.setAuxReverbSize(0.75f);
        eng.setAuxReverbDamping(0.40f);
        eng.setAuxReturnLevel(0, 1.0f);
        eng.loadTrackInstrument(0, "");
        eng.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.004f);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr = eng.getTrack(0))
        {
            tr->setVolume(0.85f);
            tr->setAuxSendLevel(0, 0.35f);
        }

        eng.play();
        const int preStopBlocks = static_cast<int>(std::ceil((2.08 * sr) / blockSize));
        std::vector<float> outL;
        outL.reserve(static_cast<size_t>((preStopBlocks + 48) * blockSize));
        juce::AudioBuffer<float> blk(2, blockSize);
        for (int b = 0; b < preStopBlocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const float* p = blk.getReadPointer(0);
            for (int i = 0; i < blockSize; ++i)
                outL.push_back(p[i]);
        }

        std::atomic<bool> stopFinished { false };
        std::thread stopThread([&]() {
            eng.stop();
            stopFinished.store(true, std::memory_order_release);
        });

        int interleavedBlocks = 0;
        while (!stopFinished.load(std::memory_order_acquire) || interleavedBlocks < 16)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const float* p = blk.getReadPointer(0);
            for (int i = 0; i < blockSize; ++i)
                outL.push_back(p[i]);
            ++interleavedBlocks;
            if (interleavedBlocks > 200)
                break;
        }
        stopThread.join();

        EXPECT(eng.getTransportState() == mmg::AudioEngine::TransportState::Stopped);

        const int eosCheckStart = static_cast<int>(1.95 * sr);
        float maxAdjacentDelta = 0.0f;
        for (int i = eosCheckStart + 1; i < static_cast<int>(outL.size()); ++i)
            maxAdjacentDelta = juce::jmax(
                maxAdjacentDelta,
                std::abs(outL[static_cast<size_t>(i)] - outL[static_cast<size_t>(i - 1)]));
        EXPECT(maxAdjacentDelta < 0.05f);

        const int postFadeStart = static_cast<int>(2.04 * sr);
        float teardownLeakPeak = 0.0f;
        for (int i = postFadeStart; i < static_cast<int>(outL.size()); ++i)
            teardownLeakPeak = juce::jmax(teardownLeakPeak, std::abs(outL[static_cast<size_t>(i)]));
        EXPECT(teardownLeakPeak < 1.0e-6f);

        // Clean restart proves eosFadeState == Inactive after stop() returns
        eng.play();
        float restartPeak = 0.0f;
        for (int b = 0; b < 20; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            restartPeak = juce::jmax(restartPeak, blk.getMagnitude(0, 0, blockSize));
        }
        EXPECT(restartPeak > 0.05f);
        eng.stop();
    }

    std::cout << "[PASS] G21.2-A1 First-Stop EOS Race & Resampler Flush passed!" << std::endl;
}

//==============================================================================
// [TEST 37] G21.3-A3: Regeneration Revert Cleanly Restores Previous MIDI & WAV
//==============================================================================
void testG213A3_RegenerationRevertRestoresPreviousMidiAndWav()
{
    std::cout << "Running testG213A3_RegenerationRevertRestoresPreviousMidiAndWav..." << std::endl;

    ScopedTempDir tmp("g213a3_regen_revert");
    const double sr = 44100.0;

    // Fixture A (pre-regeneration): 2.0 s WAV @ 44.1 kHz + 92 BPM MIDI
    const auto wavA = tmp.dir.getChildFile("song_before_regen.wav");
    const auto midiA = tmp.dir.getChildFile("song_before_regen.mid");
    EXPECT(writeWavFile(wavA, makeSineWav(2, static_cast<int>(sr * 2.0), 220.0, sr, 0.50f), sr, 24));
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(480);
        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::round(60000000.0 / 92.0))), 0.0);
        mf.addTrack(tempoTrack);
        juce::MidiMessageSequence noteTrack;
        noteTrack.addEvent(juce::MidiMessage::noteOn(1, 60, 0.8f), 0.0);
        noteTrack.addEvent(juce::MidiMessage::noteOff(1, 60), 960.0);
        mf.addTrack(noteTrack);
        EXPECT(writeMidiFileToDisk(mf, midiA));
    }

    // Fixture B (post-regeneration): 3.5 s WAV @ 44.1 kHz + 128 BPM MIDI
    const auto wavB = tmp.dir.getChildFile("song_after_regen.wav");
    const auto midiB = tmp.dir.getChildFile("song_after_regen.mid");
    EXPECT(writeWavFile(wavB, makeSineWav(2, static_cast<int>(sr * 3.5), 330.0, sr, 0.65f), sr, 24));
    {
        juce::MidiFile mf;
        mf.setTicksPerQuarterNote(480);
        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(static_cast<int>(std::round(60000000.0 / 128.0))), 0.0);
        mf.addTrack(tempoTrack);
        juce::MidiMessageSequence noteTrack;
        noteTrack.addEvent(juce::MidiMessage::noteOn(1, 67, 0.9f), 0.0);
        noteTrack.addEvent(juce::MidiMessage::noteOff(1, 67), 1440.0);
        mf.addTrack(noteTrack);
        EXPECT(writeMidiFileToDisk(mf, midiB));
    }

    AppState appState;
    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);

    // Step 1: Load original song A (MIDI A + WAV A, 92 BPM, Master WAV mode)
    appState.setBPM(92);
    appState.setGeneratedFiles(midiA, wavA);
    EXPECT(engine.loadMidiFile(midiA));
    EXPECT(engine.loadAudioFile(wavA));
    engine.setNativeBpm(92.0);
    engine.setPreferLiveTracksMix(false);

    const double origDurationSec = engine.getTotalDuration();
    const double origBpm = engine.getMidiPlayer().getBPM();
    EXPECT(std::abs(origDurationSec - 2.0) < 0.05);
    EXPECT(std::abs(origBpm - 92.0) < 0.5);
    EXPECT(appState.getGeneratedMidiFile() == midiA);
    EXPECT(appState.getGeneratedAudioFile() == wavA);

    // Capture pre-regeneration snapshot
    const juce::File snapMidi = appState.getGeneratedMidiFile();
    const juce::File snapAudio = appState.getGeneratedAudioFile();
    const int snapBpm = appState.getBPM();
    const bool snapPreferLiveMix = engine.isPreferLiveTracksMix();

    // Step 2: Simulate regeneration completing with song B (MIDI B + WAV B, 128 BPM, Live Mix)
    appState.setBPM(128);
    appState.setGeneratedFiles(midiB, wavB);
    EXPECT(engine.loadMidiFile(midiB));
    EXPECT(engine.loadAudioFile(wavB));
    engine.setNativeBpm(128.0);
    EXPECT(std::abs(engine.getTotalDuration() - 3.5) < 0.05);
    engine.setPreferLiveTracksMix(true);

    EXPECT(std::abs(engine.getMidiPlayer().getBPM() - 128.0) < 0.5);
    EXPECT(appState.getGeneratedMidiFile() == midiB);
    EXPECT(appState.getGeneratedAudioFile() == wavB);
    EXPECT(engine.isPreferLiveTracksMix() == true);

    // Step 3: Revert regeneration -> stop engine, restore AppState + AudioEngine from snapshot
    engine.stop();
    appState.setBPM(snapBpm);
    appState.setGeneratedFiles(snapMidi, snapAudio);
    EXPECT(engine.loadMidiFile(snapMidi));
    EXPECT(engine.loadAudioFile(snapAudio));
    engine.setNativeBpm(static_cast<double>(snapBpm));
    engine.setPreferLiveTracksMix(snapPreferLiveMix);

    EXPECT(appState.getBPM() == 92);
    EXPECT(appState.getGeneratedMidiFile() == midiA);
    EXPECT(appState.getGeneratedAudioFile() == wavA);
    EXPECT(engine.hasMidiLoaded());
    EXPECT(engine.hasAudioFileLoaded());
    EXPECT(engine.isPreferLiveTracksMix() == false);
    EXPECT(std::abs(engine.getTotalDuration() - origDurationSec) < 0.05);
    EXPECT(std::abs(engine.getMidiPlayer().getBPM() - 92.0) < 0.5);

    std::cout << "[PASS] G21.3-A3 Regeneration Revert Restores Previous MIDI & WAV passed!" << std::endl;
}

//==============================================================================
// [TEST 38] G22-A3: In-Place Audio Stem Clip Replacement Preserves Track State
//==============================================================================
void testG22A3_AudioStemClipInPlaceReplacementPreservesTrackState()
{
    std::cout << "Running testG22A3_AudioStemClipInPlaceReplacementPreservesTrackState..." << std::endl;

    ScopedTempDir tmp("g22a3_stem_inplace_replace");
    const double sr = 44100.0;

    // Initial stem v1: 2.0 s @ 220 Hz; Refined stem v2: 4.0 s @ 330 Hz
    const auto wavV1 = tmp.dir.getChildFile("neural_brass_v1.wav");
    const auto wavV2 = tmp.dir.getChildFile("neural_brass_v2.wav");
    EXPECT(writeWavFile(wavV1, makeSineWav(2, static_cast<int>(sr * 2.0), 220.0, sr, 0.45f), sr, 24));
    EXPECT(writeWavFile(wavV2, makeSineWav(2, static_cast<int>(sr * 4.0), 330.0, sr, 0.55f), sr, 24));

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);

    // Track 0: MIDI track (muted, must remain untouched)
    ps.addMidiTrack("Brass MIDI", "default_sine", false);
    ps.setTrackMute(0, true);

    // Track 1: Audio stem track with custom mixer settings
    auto stemTrackNode = ps.addAudioTrack("Neural Brass", 0, true);
    const int stemTrackIdx = (int)stemTrackNode.getProperty(Project::IDs::index, -1);
    const int audioTrackId = (int)stemTrackNode.getProperty(Project::IDs::audioTrackId, -1);
    EXPECT(stemTrackIdx == 1);
    EXPECT(audioTrackId > 0);

    stemTrackNode.setProperty(Project::IDs::volume, 0.63, nullptr);
    stemTrackNode.setProperty(Project::IDs::pan, -0.35, nullptr);
    stemTrackNode.setProperty(Project::IDs::mute, false, nullptr);
    stemTrackNode.setProperty(Project::IDs::solo, true, nullptr);

    auto clipNode = ps.addAudioClip(stemTrackIdx, {}, "Neural Brass",
                                    wavV1.getFullPathName(), 0.0, 120.0, 0.0, 2.0);
    const juce::String clipId = clipNode.getProperty(Project::IDs::clipId).toString();
    EXPECT(clipId.isNotEmpty());

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, sr);

    auto hydrateFromProject = [&]() {
        auto& ate = engine.getAudioTrackEngine();
        auto mixerNode = ps.getMixerNode();
        for (const auto& child : mixerNode)
        {
            if (!Project::ProjectState::isAudioTrack(child))
                continue;
            const int id = (int)child.getProperty(Project::IDs::audioTrackId, -1);
            if (id <= 0)
                continue;
            mmg::AudioTrackConfig cfg;
            cfg.trackId = id;
            cfg.name = child.getProperty(Project::IDs::name).toString();
            cfg.volume = (float)(double)child.getProperty(Project::IDs::volume, 0.8);
            cfg.pan = (float)(double)child.getProperty(Project::IDs::pan, 0.0);
            cfg.muted = (bool)child.getProperty(Project::IDs::mute, false);
            cfg.soloed = (bool)child.getProperty(Project::IDs::solo, false);
            ate.addOrUpdateTrack(cfg);

            auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
            if (clipsNode.isValid())
            {
                for (const auto& cn : clipsNode)
                {
                    if (!cn.hasType(Project::IDs::AUDIO_CLIP))
                        continue;
                    mmg::AudioClipData c;
                    c.id = cn.getProperty(Project::IDs::clipId).toString();
                    c.name = cn.getProperty(Project::IDs::name).toString();
                    c.filePath = cn.getProperty(Project::IDs::path).toString();
                    c.startBeats = (double)cn.getProperty(Project::IDs::startBeats, 0.0);
                    c.recordedBpm = (double)cn.getProperty(Project::IDs::recordedBpm, 120.0);
                    c.sourceOffsetSeconds = (double)cn.getProperty(Project::IDs::sourceOffsetSeconds, 0.0);
                    c.durationSeconds = (double)cn.getProperty(Project::IDs::durationSeconds, 0.0);
                    c.gainDb = (float)(double)cn.getProperty(Project::IDs::gainDb, 0.0);
                    ate.addClip(id, c, &engine.getAudioFormatManager());
                }
            }
        }
    };

    hydrateFromProject();

    const int initialTrackCount = ps.getMixerNode().getNumChildren();
    EXPECT(initialTrackCount == 2);
    {
        const auto clipsV1 = engine.getAudioTrackEngine().getTrackClips(audioTrackId);
        EXPECT(clipsV1.size() == 1);
        if (!clipsV1.empty())
        {
            EXPECT(clipsV1[0].filePath == wavV1.getFullPathName());
            EXPECT(std::abs(clipsV1[0].durationSeconds - 2.0) < 0.02);
        }
        mmg::AudioTrackEngine::DecodedClipView viewV1;
        EXPECT(engine.getAudioTrackEngine().getClipDecodedView(audioTrackId, clipId, viewV1));
        EXPECT(viewV1.numSamples == static_cast<int>(sr * 2.0));
    }

    // In-place clip replacement on the existing AUDIO_CLIP node (Bar 3 => startBeats 8.0, 4.0s WAV v2)
    {
        auto targetTrack = ps.findTrackNode(stemTrackIdx);
        EXPECT(targetTrack.isValid() && Project::ProjectState::isAudioTrack(targetTrack));
        auto clipsNode = targetTrack.getChildWithName(Project::IDs::AUDIO_CLIPS);
        EXPECT(clipsNode.isValid() && clipsNode.getNumChildren() == 1);
        auto targetClip = clipsNode.getChild(0);
        targetClip.setProperty(Project::IDs::path, wavV2.getFullPathName(), nullptr);
        targetClip.setProperty(Project::IDs::durationSeconds, 4.0, nullptr);
        targetClip.setProperty(Project::IDs::recordedBpm, 120.0, nullptr);
        targetClip.setProperty(Project::IDs::startBeats, 8.0, nullptr);
        targetClip.setProperty(Project::IDs::sourceOffsetSeconds, 0.0, nullptr);
        targetClip.setProperty(Project::IDs::gainDb, 0.0, nullptr);
    }

    hydrateFromProject();

    // Verify ZERO duplicate track, preserved mixer settings & MIDI track, updated WAV + duration
    EXPECT(ps.getMixerNode().getNumChildren() == initialTrackCount);
    auto trackAfter = ps.findTrackNode(stemTrackIdx);
    EXPECT(trackAfter.isValid());
    EXPECT(trackAfter.getProperty(Project::IDs::name).toString() == "Neural Brass");
    EXPECT(std::abs((double)trackAfter.getProperty(Project::IDs::volume) - 0.63) < 0.001);
    EXPECT(std::abs((double)trackAfter.getProperty(Project::IDs::pan) - (-0.35)) < 0.001);
    EXPECT((bool)trackAfter.getProperty(Project::IDs::mute) == false);
    EXPECT((bool)trackAfter.getProperty(Project::IDs::solo) == true);

    // MIDI track untouched
    auto midiTrackAfter = ps.findTrackNode(0);
    EXPECT(midiTrackAfter.isValid());
    EXPECT(!Project::ProjectState::isAudioTrack(midiTrackAfter));
    EXPECT((bool)midiTrackAfter.getProperty(Project::IDs::mute) == true);

    // AudioTrackEngine reflects updated clip path, duration, startBeats, and decoded buffer
    const auto clipsV2 = engine.getAudioTrackEngine().getTrackClips(audioTrackId);
    EXPECT(clipsV2.size() == 1);
    if (!clipsV2.empty())
    {
        EXPECT(clipsV2[0].id == clipId);
        EXPECT(clipsV2[0].filePath == wavV2.getFullPathName());
        EXPECT(std::abs(clipsV2[0].durationSeconds - 4.0) < 0.02);
        EXPECT(std::abs(clipsV2[0].startBeats - 8.0) < 0.01);
    }
    mmg::AudioTrackEngine::DecodedClipView viewV2;
    EXPECT(engine.getAudioTrackEngine().getClipDecodedView(audioTrackId, clipId, viewV2));
    EXPECT(viewV2.numSamples == static_cast<int>(sr * 4.0));

    std::cout << "[PASS] G22-A3 In-Place Audio Stem Clip Replacement Preserves Track State passed!" << std::endl;
}

//==============================================================================
// [TEST 39] Slice 22.2 Gate (G22.2-A1): Live Solo / Mute Zero-Pop Gate
//==============================================================================
void testG22_2_A1_LiveSoloMuteZeroPopGate()
{
    std::cout << "Running testG22_2_A1_LiveSoloMuteZeroPopGate..." << std::endl;

    constexpr double sr = 44100.0;
    constexpr int blockSize = 256;
    constexpr int tpq = 960;
    constexpr float kMaxPopDelta = 0.05f;
    constexpr int kSilenceSettleSamples = 1150; // ~26 ms (ramp is 12 ms = 529 samples; verifies <= 25 ms settle)

    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_g222_a1_" + juce::Uuid().toString().substring(0, 8));
    tmpDir.createDirectory();

    auto writeSineWav = [](const juce::File& file, double sampleRate, double durationSec, double freqHz, float amp) -> bool {
        const int numSamples = static_cast<int>(std::round(sampleRate * durationSec));
        juce::AudioBuffer<float> buf(2, numSamples);
        constexpr double kTwoPi = 2.0 * juce::MathConstants<double>::pi;
        for (int i = 0; i < numSamples; ++i)
        {
            const float s = amp * static_cast<float>(std::sin(kTwoPi * freqHz * static_cast<double>(i) / sampleRate));
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os(file.createOutputStream());
        if (os == nullptr)
            return false;
        auto writer = wav.createWriterFor(
            os,
            juce::AudioFormatWriterOptions().withSampleRate(sampleRate).withNumChannels(2).withBitsPerSample(16));
        if (writer == nullptr)
            return false;
        return writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    };

    const juce::File masterWav = tmpDir.getChildFile("master_220hz.wav");
    const juce::File audioStemWav = tmpDir.getChildFile("stem_330hz.wav");
    EXPECT(writeSineWav(masterWav, sr, 8.0, 220.0, 0.75f));
    EXPECT(writeSineWav(audioStemWav, sr, 8.0, 330.0, 0.70f));

    auto buildSustainedMidi = [&]() {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(tpq);
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        midi.addTrack(tempoSeq);

        juce::MidiMessageSequence seq;
        // Legato re-triggered sustained notes every 1/8 beat (~62.5 ms @ 120 BPM)
        // so live unmute cleanly re-triggers active voices within the 20-block window.
        for (int step = 0; step < 128; ++step)
        {
            const double t0 = static_cast<double>(step) * (tpq * 0.125);
            const double t1 = t0 + (tpq * 0.12);
            seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)120), t0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 60), t1);
        }
        seq.updateMatchedPairs();
        midi.addTrack(seq);
        return midi;
    };

    auto verifyWaveformClickFree = [&](const std::vector<float>& L, const std::vector<float>& R, const char* label) {
        EXPECT(!L.empty() && L.size() == R.size());
        float maxDeltaL = 0.0f;
        float maxDeltaR = 0.0f;
        bool allFinite = true;
        int printed = 0;
        for (size_t i = 0; i < L.size(); ++i)
        {
            if (!std::isfinite(L[i]) || !std::isfinite(R[i]))
            {
                allFinite = false;
                break;
            }
            if (i > 0)
            {
                const float dL = std::abs(L[i] - L[i - 1]);
                const float dR = std::abs(R[i] - R[i - 1]);
                if ((dL >= kMaxPopDelta || dR >= kMaxPopDelta) && printed < 8)
                {
                    std::cerr << "[POP-DIAG] " << label << " idx=" << i << " (blk=" << (i / blockSize)
                              << " off=" << (i % blockSize) << ") L:" << L[i - 1] << "->" << L[i]
                              << " dL=" << dL << " dR=" << dR << std::endl;
                    ++printed;
                }
                maxDeltaL = juce::jmax(maxDeltaL, dL);
                maxDeltaR = juce::jmax(maxDeltaR, dR);
            }
        }
        if (!allFinite || maxDeltaL >= kMaxPopDelta || maxDeltaR >= kMaxPopDelta)
        {
            std::cerr << "[DEBUG] " << label << " maxDeltaL=" << maxDeltaL << " maxDeltaR=" << maxDeltaR << std::endl;
        }
        EXPECT(allFinite);
        EXPECT(maxDeltaL < kMaxPopDelta);
        EXPECT(maxDeltaR < kMaxPopDelta);
    };

    auto peakInRange = [](const std::vector<float>& v, size_t start, size_t end) -> float {
        float peak = 0.0f;
        const size_t clampedEnd = juce::jmin(end, v.size());
        for (size_t i = start; i < clampedEnd; ++i)
            peak = juce::jmax(peak, std::abs(v[i]));
        return peak;
    };

    // Subtest 1: Master WAV active (hot 0.75f) + hot Audio Track A (0.70f) + silent Audio Track B
    {
        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        eng.setNativeBpm(120.0);
        eng.loadMidiData(buildSustainedMidi(), false);
        eng.loadTrackInstrument(0, "");
        eng.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.002f);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr = eng.getTrack(0))
        {
            tr->setVolume(0.80f);
            tr->setAuxSendLevel(0, 0.30f);
        }

        auto& ate = eng.getAudioTrackEngine();
        const int audioTrackA = ate.addTrack("Neural Stem A");
        const int audioTrackB = ate.addTrack("Silent Solo Probe");
        EXPECT(audioTrackA > 0 && audioTrackB > 0);
        mmg::AudioClipData clip;
        clip.id = "clip_g222_a1";
        clip.name = "Stem 330Hz";
        clip.filePath = audioStemWav.getFullPathName();
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = 8.0;
        EXPECT(ate.addClip(audioTrackA, clip, &eng.getAudioFormatManager()).isNotEmpty());
        ate.setTrackVolume(audioTrackA, 0.80f);

        EXPECT(eng.loadAudioFile(masterWav));
        EXPECT(eng.isUsingAudioFilePlayback());

        std::vector<float> outL, outR;
        juce::AudioBuffer<float> blk(2, blockSize);
        auto pump = [&](int blocks) {
            for (int b = 0; b < blocks; ++b)
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
                eng.processAudioBlock(nullptr, 0, info);
                const float* pL = blk.getReadPointer(0);
                const float* pR = blk.getReadPointer(1);
                outL.insert(outL.end(), pL, pL + blockSize);
                outR.insert(outR.end(), pR, pR + blockSize);
            }
        };

        eng.play();
        pump(10); // steady-state hot Master WAV + Audio Track A
        EXPECT(peakInRange(outL, 512, outL.size()) > 0.30f);

        // Toggle hot Audio Track A Solo ON / OFF & Mute ON / OFF live
        ate.setTrackSolo(audioTrackA, true);
        pump(20);
        EXPECT(peakInRange(outL, outL.size() - 1024, outL.size()) > 0.25f);

        ate.setTrackSolo(audioTrackA, false);
        pump(20);
        EXPECT(peakInRange(outL, outL.size() - 1024, outL.size()) > 0.30f);

        const size_t muteOnStart = outL.size();
        ate.setTrackMute(audioTrackA, true);
        pump(20);
        EXPECT(ate.getTrackMeters(audioTrackA).outputPeakL < 1.0e-4f);
        EXPECT(peakInRange(outL, muteOnStart + kSilenceSettleSamples, outL.size()) > 0.30f); // Master WAV stays hot

        ate.setTrackMute(audioTrackA, false);
        pump(20);
        EXPECT(ate.getTrackMeters(audioTrackA).outputPeakL > 0.20f);

        // Solo silent Audio Track B -> silences BOTH hot Master WAV and hot Audio Track A to < 1e-4f within <= 25 ms
        const size_t silentSoloStart = outL.size();
        ate.setTrackSolo(audioTrackB, true);
        pump(20);
        const float silencedMasterAndStemPeak = peakInRange(outL, silentSoloStart + kSilenceSettleSamples, outL.size());
        EXPECT(silencedMasterAndStemPeak < 1.0e-4f);

        // Unsolo silent Audio Track B -> restores hot Master WAV + Audio Track A cleanly
        ate.setTrackSolo(audioTrackB, false);
        pump(20);
        EXPECT(peakInRange(outL, outL.size() - 1024, outL.size()) > 0.30f);

        eng.stop();
        verifyWaveformClickFree(outL, outR, "G22.2-A1 Subtest1 MasterWAV+AudioTrack");
    }

    // Subtest 2: Live Mix active (hot MIDI Track 0 + Aux Send A 0.30f + hot Audio Track A + silent MIDI Track 1)
    {
        mmg::AudioEngine eng;
        eng.prepareToPlay(blockSize, sr);
        eng.setNativeBpm(120.0);
        eng.loadMidiData(buildSustainedMidi(), false);
        while (eng.getNumTracks() < 2)
            eng.addTrack("Track " + juce::String(eng.getNumTracks() + 1));

        eng.loadTrackInstrument(0, "");
        eng.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.002f);
        eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
        if (auto* tr0 = eng.getTrack(0))
        {
            tr0->setVolume(0.80f);
            tr0->setAuxSendLevel(0, 0.30f);
        }
        if (auto* tr1 = eng.getTrack(1))
        {
            tr1->setVolume(0.80f);
            tr1->setAuxSendLevel(0, 0.30f);
        }
        eng.setAuxReturnLevel(0, 0.70f);

        auto& ate = eng.getAudioTrackEngine();
        const int audioTrackA = ate.addTrack("Neural Stem A");
        mmg::AudioClipData clip;
        clip.id = "clip_g222_a1_s2";
        clip.name = "Stem 330Hz";
        clip.filePath = audioStemWav.getFullPathName();
        clip.startBeats = 0.0;
        clip.recordedBpm = 120.0;
        clip.durationSeconds = 8.0;
        EXPECT(ate.addClip(audioTrackA, clip, &eng.getAudioFormatManager()).isNotEmpty());
        ate.setTrackVolume(audioTrackA, 0.75f);

        EXPECT(eng.loadAudioFile(masterWav));
        eng.setPreferLiveTracksMix(true);
        EXPECT(!eng.isUsingAudioFilePlayback());

        std::vector<float> outL, outR;
        juce::AudioBuffer<float> blk(2, blockSize);
        auto pump = [&](int blocks) {
            for (int b = 0; b < blocks; ++b)
            {
                blk.clear();
                juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
                eng.processAudioBlock(nullptr, 0, info);
                const float* pL = blk.getReadPointer(0);
                const float* pR = blk.getReadPointer(1);
                outL.insert(outL.end(), pL, pL + blockSize);
                outR.insert(outR.end(), pR, pR + blockSize);
            }
        };

        eng.play();
        pump(10); // steady-state hot Live Mix MIDI + Aux Reverb + Audio Track A
        EXPECT(peakInRange(outL, 512, outL.size()) > 0.25f);

        auto* tr0 = eng.getTrack(0);
        auto* tr1 = eng.getTrack(1);
        EXPECT(tr0 != nullptr && tr1 != nullptr);

        // Toggle MIDI Track 0 Mute ON -> closes gate to < 1e-4f within <= 25 ms (5 blocks = 29 ms, check after 4 blocks = 23 ms)
        tr0->setMute(true);
        pump(4);
        EXPECT(tr0->isMixGateFullyClosed());
        EXPECT(tr0->getStereoLevels().peakL < 1.0e-4f);
        pump(16);

        // Toggle MIDI Track 0 Mute OFF -> restores MIDI track smoothly
        tr0->setMute(false);
        pump(20);
        EXPECT(tr0->getStereoLevels().peakL > 0.10f);

        // Toggle MIDI Track 0 Solo ON -> silences hot Audio Track A within <= 25 ms!
        tr0->setSolo(true);
        pump(4);
        EXPECT(ate.getTrackMeters(audioTrackA).outputPeakL < 1.0e-4f);
        pump(16);

        // Toggle MIDI Track 0 Solo OFF -> restores Audio Track A cleanly
        tr0->setSolo(false);
        pump(20);
        EXPECT(ate.getTrackMeters(audioTrackA).outputPeakL > 0.15f);

        // Mute Aux Return A then solo silent MIDI Track 1 -> full dry Live Mix output drops to < 1e-4f within <= 25 ms
        eng.setAuxReturnMuted(0, true);
        pump(6);
        const size_t fullSilenceStart = outL.size();
        tr1->setSolo(true);
        pump(20);
        EXPECT(peakInRange(outL, fullSilenceStart + kSilenceSettleSamples, outL.size()) < 1.0e-4f);

        tr1->setSolo(false);
        pump(20);
        EXPECT(peakInRange(outL, outL.size() - 1024, outL.size()) > 0.20f);

        eng.stop();
        verifyWaveformClickFree(outL, outR, "G22.2-A1 Subtest2 LiveMix+Midi+AudioTrack");
    }

    tmpDir.deleteRecursively();
    std::cout << "[PASS] G22.2-A1 Live Solo / Mute Zero-Pop Gate passed!" << std::endl;
}

//==============================================================================
// [TEST 40] Slice 22.2 Gate (G22.2-A2): Live Mode Cutover & Control Zero-Pop Gate
//==============================================================================
void testG22_2_A2_LiveModeCutoverVolPanPhaseAuxMasterZeroPopGate()
{
    std::cout << "Running testG22_2_A2_LiveModeCutoverVolPanPhaseAuxMasterZeroPopGate..." << std::endl;

    constexpr double sr = 44100.0;
    constexpr double masterWavSr = 48000.0; // Force ResamplingAudioSource (48 -> 44.1 kHz)
    constexpr int blockSize = 256;
    constexpr int tpq = 960;
    constexpr float kMaxPopDelta = 0.05f;
    constexpr int kSilenceSettleSamples = 1150;

    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_g222_a2_" + juce::Uuid().toString().substring(0, 8));
    tmpDir.createDirectory();

    auto writeSineWav = [](const juce::File& file, double sampleRate, double durationSec, double freqHz, float amp) -> bool {
        const int numSamples = static_cast<int>(std::round(sampleRate * durationSec));
        juce::AudioBuffer<float> buf(2, numSamples);
        constexpr double kTwoPi = 2.0 * juce::MathConstants<double>::pi;
        for (int i = 0; i < numSamples; ++i)
        {
            const float s = amp * static_cast<float>(std::sin(kTwoPi * freqHz * static_cast<double>(i) / sampleRate));
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> os(file.createOutputStream());
        if (os == nullptr)
            return false;
        auto writer = wav.createWriterFor(
            os,
            juce::AudioFormatWriterOptions().withSampleRate(sampleRate).withNumChannels(2).withBitsPerSample(16));
        if (writer == nullptr)
            return false;
        return writer->writeFromAudioSampleBuffer(buf, 0, numSamples);
    };

    const juce::File masterWav48k = tmpDir.getChildFile("master_48k_220hz.wav");
    const juce::File audioStemWav = tmpDir.getChildFile("stem_44k_165hz.wav");
    EXPECT(writeSineWav(masterWav48k, masterWavSr, 10.0, 220.0, 0.75f));
    EXPECT(writeSineWav(audioStemWav, sr, 10.0, 165.0, 0.70f));

    juce::MidiFile midi;
    midi.setTicksPerQuarterNote(tpq);
    {
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        midi.addTrack(tempoSeq);

        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, (juce::uint8)115), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), tpq * 20.0);
        seq.updateMatchedPairs();
        midi.addTrack(seq);
    }

    mmg::AudioEngine eng;
    eng.prepareToPlay(blockSize, sr);
    eng.setNativeBpm(120.0);
    eng.loadMidiData(midi, false);
    eng.loadTrackInstrument(0, "");
    eng.setTrackDefaultSynthWaveform(0, mmg::AudioEngine::DefaultSynthWaveform::Sine);
    eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, 0.002f);
    eng.setTrackDefaultSynthParam(0, mmg::AudioEngine::DefaultSynthParam::SustainLevel, 1.0f);
    auto* tr0 = eng.getTrack(0);
    EXPECT(tr0 != nullptr);
    if (tr0 != nullptr)
    {
        tr0->setVolume(0.80f);
        tr0->setAuxSendLevel(0, 0.30f);
    }
    eng.setAuxReverbSize(0.72f);
    eng.setAuxReverbDamping(0.45f);
    eng.setAuxReturnLevel(0, 0.80f);

    auto& ate = eng.getAudioTrackEngine();
    const int audioTrackId = ate.addTrack("Neural Brass");
    EXPECT(audioTrackId > 0);
    mmg::AudioClipData clip;
    clip.id = "clip_g222_a2";
    clip.name = "Brass 330Hz";
    clip.filePath = audioStemWav.getFullPathName();
    clip.startBeats = 0.0;
    clip.recordedBpm = 120.0;
    clip.durationSeconds = 10.0;
    EXPECT(ate.addClip(audioTrackId, clip, &eng.getAudioFormatManager()).isNotEmpty());
    ate.setTrackVolume(audioTrackId, 0.80f);

    EXPECT(eng.loadAudioFile(masterWav48k));
    EXPECT(eng.isUsingAudioFilePlayback());

    std::vector<float> allL, allR;
    allL.reserve(90000);
    allR.reserve(90000);
    juce::AudioBuffer<float> blk(2, blockSize);
    auto pump = [&](int blocks) {
        for (int b = 0; b < blocks; ++b)
        {
            blk.clear();
            juce::AudioSourceChannelInfo info(&blk, 0, blockSize);
            eng.processAudioBlock(nullptr, 0, info);
            const float* pL = blk.getReadPointer(0);
            const float* pR = blk.getReadPointer(1);
            allL.insert(allL.end(), pL, pL + blockSize);
            allR.insert(allR.end(), pR, pR + blockSize);
        }
    };

    eng.play();
    pump(15); // Steady-state 48->44.1 kHz resampled Master WAV + Audio Track

    // 1. Live cutover Master WAV -> Live Mix mid-waveform
    eng.setPreferLiveTracksMix(true);
    pump(30);

    // 2. Live MIDI Track Volume, Pan, Aux Send A, Aux Return A Mute steps
    if (tr0 != nullptr)
    {
        tr0->setVolume(0.10f); pump(10);
        tr0->setVolume(1.20f); pump(10);
        tr0->setVolume(0.80f); pump(10);

        tr0->setPan(-1.0f);    pump(10);
        tr0->setPan(1.0f);     pump(10);
        tr0->setPan(0.0f);     pump(10);

        tr0->setAuxSendLevel(0, 0.0f); pump(10);
        tr0->setAuxSendLevel(0, 0.6f); pump(10);
        tr0->setAuxSendLevel(0, 0.0f); pump(10);
        tr0->setAuxSendLevel(0, 0.3f); pump(10);
    }
    eng.setAuxReturnMuted(0, true);  pump(10);
    eng.setAuxReturnMuted(0, false); pump(10);

    // 3. Live Audio Track Volume, Pan, Phase Invert steps
    ate.setTrackVolume(audioTrackId, 0.20f);     pump(10);
    ate.setTrackVolume(audioTrackId, 0.80f);     pump(10);
    ate.setTrackPan(audioTrackId, 1.0f);         pump(10);
    ate.setTrackPan(audioTrackId, 0.0f);         pump(10);
    ate.setTrackPhaseInvert(audioTrackId, true); pump(10);
    ate.setTrackPhaseInvert(audioTrackId, false); pump(10);

    // 4. Live cutover Live Mix -> Master WAV + safety ramp masterGain steps (1.0 -> 0.25 -> 0.6 -> 1.0)
    eng.setPreferLiveTracksMix(false);
    eng.setMasterGain(0.25f); pump(8);
    eng.setMasterGain(0.60f); pump(8);
    eng.setMasterGain(1.00f); pump(14);

    // 5. Master Mute ON -> silenced floor < 1e-4f within <= 25 ms -> Master Mute OFF -> hot restore
    const size_t masterMuteStart = allL.size();
    eng.setMasterMuted(true);
    pump(10);
    float mutedPeak = 0.0f;
    for (size_t i = masterMuteStart + kSilenceSettleSamples; i < allL.size(); ++i)
        mutedPeak = juce::jmax(mutedPeak, juce::jmax(std::abs(allL[i]), std::abs(allR[i])));
    EXPECT(mutedPeak < 1.0e-4f);

    eng.setMasterMuted(false);
    pump(12);
    float unmutedPeak = 0.0f;
    for (size_t i = allL.size() - 1024; i < allL.size(); ++i)
        unmutedPeak = juce::jmax(unmutedPeak, std::abs(allL[i]));
    EXPECT(unmutedPeak > 0.20f);

    // 6. Manual stop() mid-waveform -> smooth de-click tail to < 1e-6f within <= 25 ms
    const size_t stopStart = allL.size();
    eng.stop();
    pump(10);
    float stopTailPeak = 0.0f;
    for (size_t i = stopStart + kSilenceSettleSamples; i < allL.size(); ++i)
        stopTailPeak = juce::jmax(stopTailPeak, juce::jmax(std::abs(allL[i]), std::abs(allR[i])));
    EXPECT(stopTailPeak < 1.0e-6f);

    // Assert 100% finite samples and maxAdjacentDelta < 0.05f across the ENTIRE concatenated waveform!
    bool allFinite = true;
    float maxDeltaL = 0.0f;
    float maxDeltaR = 0.0f;
    size_t worstIdx = 0;
    int printedA2 = 0;
    for (size_t i = 0; i < allL.size(); ++i)
    {
        if (!std::isfinite(allL[i]) || !std::isfinite(allR[i]))
        {
            allFinite = false;
            break;
        }
        if (i > 0)
        {
            const float dL = std::abs(allL[i] - allL[i - 1]);
            const float dR = std::abs(allR[i] - allR[i - 1]);
            if ((dL >= kMaxPopDelta || dR >= kMaxPopDelta) && printedA2 < 12)
            {
                std::cerr << "[POP-DIAG] G22.2-A2 idx=" << i << " (blk=" << (i / blockSize)
                          << " off=" << (i % blockSize) << ") L:" << allL[i - 1] << "->" << allL[i]
                          << " dL=" << dL << " dR=" << dR << std::endl;
                ++printedA2;
            }
            if (dL > maxDeltaL || dR > maxDeltaR)
                worstIdx = i;
            maxDeltaL = juce::jmax(maxDeltaL, dL);
            maxDeltaR = juce::jmax(maxDeltaR, dR);
        }
    }
    if (!allFinite || maxDeltaL >= kMaxPopDelta || maxDeltaR >= kMaxPopDelta)
    {
        std::cerr << "[DEBUG] G22.2-A2 maxDeltaL=" << maxDeltaL << " maxDeltaR=" << maxDeltaR
                  << " at sample " << worstIdx << " / " << allL.size() << std::endl;
    }
    EXPECT(allFinite);
    EXPECT(maxDeltaL < kMaxPopDelta);
    EXPECT(maxDeltaR < kMaxPopDelta);

    tmpDir.deleteRecursively();
    std::cout << "[PASS] G22.2-A2 Live Mode Cutover & Control Zero-Pop Gate passed!" << std::endl;
}

//==============================================================================
// [TEST 41] Slice 22.3 Gate (G22.3-A2): Explicit Acoustic/GM Drum Kit Preservation
//==============================================================================
void testG22_3_A2_ExplicitAcousticGmDrumKitPreservationGate()
{
    std::cout << "Running testG22_3_A2_ExplicitAcousticGmDrumKitPreservationGate..." << std::endl;

    // Explicit acoustic/GM/jazz drum kits on Ch 9 must preserve FluidR3_GM Bank 128 across beat genres
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Studio Gm Acoustic Drum Kit (Drums)", "lofi_hip_hop", "studio:acoustic_drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Studio Gm Acoustic Drum Kit (Drums)", "hip_hop", "studio:gm_acoustic_drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Studio Gm Acoustic Drum Kit (Drums)", "boom_bap", "studio:acoustic_drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Studio Gm Acoustic Drum Kit (Drums)", "neo_soul", "studio:acoustic_drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Jazz Kit (Drums)", "rnb", "studio:acoustic_drum_kit") == true);

    // Explicit electronic/808/909/trap kits & generic Drums in electronic/trap genres must still allow synth drums
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Trap 808 Drums", "trap", "studio:gm_808_drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Electronic 909 Kit", "lofi_hip_hop", "studio:acoustic_drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Drums", "trap", "studio:gm_acoustic_drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
        0, 9, "Drums", "edm", "studio:acoustic_drum_kit") == false);

    std::cout << "[PASS] G22.3-A2 Explicit Acoustic/GM Drum Kit Preservation Gate passed!" << std::endl;
}

//==============================================================================
// [TEST 42] Slice 22.4 Gate (G22.4-A1): GM/Acoustic Drum Kit Preservation Over Auto-Expansions
//==============================================================================
void testG22_4_A1_GmAcousticDrumKitPreservationOverAutoExpansionGate()
{
    std::cout << "Running testG22_4_A1_GmAcousticDrumKitPreservationOverAutoExpansionGate..." << std::endl;

    // 1. Explicit GM/acoustic drum kits must preserve FluidR3_GM.sf2 over unpinned
    //    .xpm / .sfz / .sf2 expansions across ALL genres.
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums: studio_gm_acoustic_drum_kit", "lofi", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Studio Gm Acoustic Drum Kit (Drums)", "lofi_hip_hop", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Acoustic Drum Kit", "boom_bap", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Jazz Kit (Drums)", "rnb", "xpm", "Drums", "drum_kit") == true);

    // Same preservation holds across unpinned sfz and sf2 expansion candidates too
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums: studio_gm_acoustic_drum_kit", "lofi", "sfz", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Studio Gm Acoustic Drum Kit (Drums)", "boom_bap", "sf2", "Drums", "drum_kit") == true);

    // 2. Generic "Drums" in acoustic genres (jazz, rock, blues, latin) must preserve GM SF2
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "jazz", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "rock", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "blues", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "latin", "xpm", "Drums", "drum_kit") == true);

    // 3. Non-beat electronic genres and explicit electronic/MPC expansion kits must return false
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "edm", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "house", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Trap 808 Drums", "trap", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Trap 808 Drums", "jazz", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "MPC Expansion Pad Kit", "lofi", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "MPC Expansion Pad Kit", "jazz", "xpm", "Drums", "drum_kit") == false);

    std::cout << "[PASS] G22.4-A1 GM/Acoustic Drum Kit Preservation Over Auto-Expansion Gate passed!" << std::endl;
}

//==============================================================================
// [TEST 43] Apollo v1.0.1 Track B: Beat-Genre Drum-Kit Parity Over Auto-Expansions
//==============================================================================
void testV101BeatGenreDrumKitParityOverAutoExpansionGate()
{
    std::cout << "Running testV101BeatGenreDrumKitParityOverAutoExpansionGate..." << std::endl;

    // 1. Canonical beat genres (trap, hip_hop, boom_bap, lofi + subgenres) preserve GM SF2
    //    over unpinned auto-expansion kits (.xpm, .sfz, .sf2, multisample) for deterministic
    //    Live Mix vs offline FluidSynth Master WAV drum parity.
    for (const char* srcType : { "xpm", "sfz", "sf2", "multisample", "audio", "sample" })
    {
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", "trap", srcType, "Drums", "drum_kit") == true);
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", "hip_hop", srcType, "Drums", "drum_kit") == true);
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", "boom_bap", srcType, "Drums", "drum_kit") == true);
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", "lofi", srcType, "Drums", "drum_kit") == true);
    }

    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "dark_trap", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "trap_soul", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "lofi_hip_hop", "xpm", "Drums", "drum_kit") == true);

    // 2. Normalized hyphen / space / slash / mixed-case / concatenated genre variants
    for (const char* beatVariant : {
        "TRAP", "Trap", "  trap  ", "Dark-Trap", "Trap Soul",
        "hip-hop", "Hip-Hop", "HIP HOP", "hip hop", "hip  -  hop", "hip/hop", "hiphop", "HipHop",
        "boom-bap", "Boom-Bap", "BOOM BAP", "boom bap", "boom  -  bap", "boombap", "BoomBap",
        "lo-fi", "Lo-Fi", "LO-FI", "lo fi", "lo_fi", "Lo - Fi", "LOFI", "LoFi", "Lo-Fi Hip-Hop"
    })
    {
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", beatVariant, "xpm", "Drums", "drum_kit") == true);
    }

    // Drum kit detection via itemFamily or itemCanonicalRole even when channel != 9
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 0, "Drum Kit", "hip-hop", "xpm", "Drums", "") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 0, "Beat Drums", "boom-bap", "sfz", "", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "", "lo-fi", "sf2", "Drums", "drum_kit") == true);

    // 3. Existing orchestral / acoustic behaviors remain preserved
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        47, 9, "Timpani", "trap", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "film-score", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums", "jazz", "xpm", "Drums", "drum_kit") == true);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Drums: studio_gm_acoustic_drum_kit", "edm", "xpm", "Drums", "drum_kit") == true);

    // 4. Negative / non-beat cases MUST continue returning false
    for (const char* nonBeatGenre : {
        "edm", "house", "techno", "dubstep", "electronic", "synthwave",
        "pop", "rnb", "neo_soul", "g_funk", "ambient", ""
    })
    {
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", nonBeatGenre, "xpm", "Drums", "drum_kit") == false);
    }

    // Explicit electronic / 808 / 909 / MPC / expansion kits in beat genres MUST still allow expansions
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Trap 808 Drums", "trap", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Electronic 909 Kit", "hip-hop", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "MPC Expansion Pad Kit", "boom-bap", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Sample Pad Kit", "lo-fi", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "XPM Drum Kit", "hip_hop", "xpm", "Drums", "drum_kit") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        0, 9, "Synth Drums", "lofi", "xpm", "Drums", "drum_kit") == false);

    // Non-expansion sourceTypes MUST return false even in beat genres
    for (const char* nonExpSrc : { "studio", "analog", "vst3", "" })
    {
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", "trap", nonExpSrc, "Drums", "drum_kit") == false);
        EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
            0, 9, "Drums", "hip-hop", nonExpSrc, "Drums", "drum_kit") == false);
    }

    // Melodic synth / 808 roles in beat genres MUST still allow expansions
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        38, 1, "808 Bass", "trap", "sfz", "Bass", "bass") == false);
    EXPECT(mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
        80, 2, "Synth Lead", "hip_hop", "sfz", "Lead", "lead") == false);

    std::cout << "[PASS] v1.0.1 Track B Beat-Genre Drum-Kit Parity Over Auto-Expansion Gate passed!" << std::endl;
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

    // Slice 10D-1 Two-Party Perceptual & Adversarial Gates
    testG0CalibrationAndDeterminism();
    testG1ZeroSineFallbackAdversarial();
    testG1bMpcDrumPadNoteMapUnityPitch();
    testG1cMpcKeygroupRootNoteConvention();
    testG2VirtualAnalogPerceptualGate();
    testG5GmDrumsChokeAndSpectral();

    // Slice 10D-2 Studio Synth Engines, Macros, .mmg Persistence & Undo Gates
    testG3FmElectricPianoAndClavGate();
    testG4WaveguidePluckGate();
    testG5StudioPhysicalDrumsGate();
    testG6FormantEnsembleGate();
    testG7MacrosPersistenceAndUndoGate();

    // Slice 11 Pop-Out Visualizer, Lock-Free Scope Tap, Crisp SYN Button & AI Synth Macros
    testSlice11PopOutVisualizerScopeAndAiSynthMacros();

    // Slice 11.1 Pop-Out Dock Lifecycle, Scope Mode Pill & Clean 4-Track Funk Headroom
    testSlice111PopOutDockLifecycleScopeAndCleanFunkHeadroom();

    // [TEST 20] Slice 12 ACP Planner Provider Serialization & Bar-Aligned Neural Stem Live Mix + .mmg Persistence
    testSlice12PlannerProviderAndNeuralStemLiveMixPersistence();

    // [TEST 21] Slice 13 Live Mix Per-Track, Group Bus & Master FX DSP/Lifecycle Parity
    testSlice13LiveMixPerTrackBusAndMasterFxParity();

    // [TEST 22] Slice 14 Non-Destructive Vocal/Stem Audio Import, FX-Aware Bounce & .mmg Persistence
    testSlice14NonDestructiveAudioImportFxExportAndPersistence();

    // [TEST 23] Slice 15 Rhythm-Bed Conditioning Gates (G15-3b, G15-1, G15-2, G15-3)
    testSlice15RhythmBedConditioningGates();

    // [TEST 24] Slice 16A Audio Stem .mmg Persistence, Undo & AudioStemInspector Headless Gate
    testSlice16aAudioStemPersistenceAndInspectorGate();

    // [TEST 25] Slice 16B G16-DSP-5 Real-Time vs Offline Parity, Live Mutation & .mmg Round-Trip
    testSlice16bRealtimeOfflineParityLiveMutationAndMmgRoundTrip();

    // [TEST 26] Slice 16C G16-5 Deep Synth DSP Shaping, 6-Category Drum Synth, .mmg Round-Trip & Undo
    testSlice16cDeepSynthDspDrumCategoriesAndMmgRoundTrip();

    // [TEST 27] Slice 16.1 Breathing Pulse Math, Truthful Local GPU Error Formatter & Inspector Polish Contracts
    testSlice161StemPopOutPulseAndErrorContractGate();

    // [TEST 28] Slice 16.2 Standalone Synth Audition (4 Engines + Master WAV Overlay)
    testSlice162SynthAuditionAndMasterWavOverlayGate();

    // [TEST 29] Slice 17A Audio-Thread Crash-Repro Stress Gates (G17-CRASH-AUDIO-1, 2, 4, 6)
    testSlice17aAudioThreadAndMasterGlueCrashHardeningGates();

    // [TEST 30] Slice 17C Strict Drums+Bass Conditioning Bed Gate (G17-ROLE-4)
    testSlice17cStrictDrumsBassConditioningBedGate();

    // [TEST 31] Slice 21C Timpani & Orchestral Percussion Exclusion Gate (G21C-4)
    testSlice21cTimpaniAndOrchestralPercussionExclusionGate();

    // [TEST 32..35] Slice 21.1 Gates (G21.1-A1, G21.1-A3, G21.1-B3, G21.1-C3)
    testG211A1_TimpaniAndOrchestralGmPreservation();
    testG211A3_ClickFreeEosAndManualStopDeclick();
    testG211B3_MixPropAutoSwitchContract();
    testG211C3_OrchestralCelloRhythmSectionExclusion();

    // [TEST 36] Slice 21.2 Gate (G21.2-A1)
    testG212A1_FirstStopEosRaceAndResamplerFlush();

    // [TEST 37] Slice 21.3 Gate (G21.3-A3)
    testG213A3_RegenerationRevertRestoresPreviousMidiAndWav();

    // [TEST 38] Slice 22 Gate (G22-A3)
    testG22A3_AudioStemClipInPlaceReplacementPreservesTrackState();

    // [TEST 39..40] Slice 22.2 Zero-Pop Audio Gates (G22.2-A1, G22.2-A2)
    testG22_2_A1_LiveSoloMuteZeroPopGate();
    testG22_2_A2_LiveModeCutoverVolPanPhaseAuxMasterZeroPopGate();

    // [TEST 41] Slice 22.3 Gate (G22.3-A2)
    testG22_3_A2_ExplicitAcousticGmDrumKitPreservationGate();

    // [TEST 42] Slice 22.4 Gate (G22.4-A1)
    testG22_4_A1_GmAcousticDrumKitPreservationOverAutoExpansionGate();

    // [TEST 43] Apollo v1.0.1 Track B Beat-Genre Drum-Kit Parity Gate
    testV101BeatGenreDrumKitParityOverAutoExpansionGate();

    if (gFailures == 0)
    {
        std::cout << "[PASS] All 43 ProjectLifecycleAndLiveMixTests (Slice 10C + 10D-1 + 10D-2 + Slice 11 + Slice 11.1 + Slice 12 + Slice 13 + Slice 14 + Slice 15 + Slice 16A + Slice 16B + Slice 16C + Slice 16.1 + Slice 16.2 + Slice 17A + Slice 17C + Slice 21C + Slice 21.1 + Slice 21.2 + Slice 21.3 + Slice 22 + Slice 22.2 + Slice 22.3 + Slice 22.4 + v1.0.1 Track B Gates) passed!" << std::endl;
        return 0;
    }

    std::cerr << "[FAIL] ProjectLifecycleAndLiveMixTests failed with " << gFailures << " error(s)." << std::endl;
    return 1;
}
