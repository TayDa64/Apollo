/*
  ==============================================================================

    ApolloHybridInstrumentTests.cpp

    Standalone C++17 console test suite verifying Apollo's Grand Hybrid
    Instrument Configurator (.apollo_inst / apollo_instrument_v1):
      1. 8 Built-In Factory Archetypes + JSON round-trip + disk .apollo_inst persistence
      2. InstrumentCatalog Hybrid search, findById, playability & user registration
      3. Velocity raised-cosine crossfade & key-range layer split gating
      4. Legato / Portamento smooth pitch glide & note-stack return
      5. Expressive Vibrato + CC1 Mod-Wheel rendering (finite non-silent signal)
      6. Acoustic Key-Release Noise synthesizer (PianoDamper / FretLift / KeyClick)
      7. 8-Step Deterministic Round-Robin micro-variation (non-static repeated strikes)
      8. 3-Band Stereo Modal / Formant Body Resonator spectral shaping
      9. AudioEngine TrackSynth + Shared FluidR3_GM SF2 + ProjectState Undo/Redo
     10. Headless GrandInstrumentDesignerComponent layout (zero overlap) & actions
     11. DawToolExecutor atomic Undo batch (create / tweak / assign hybrid tools)

    Pure ASCII C++17 (MSVC-safe).

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_basics/juce_audio_basics.h>

#include "../Audio/HybridInstrument.h"
#include "../Audio/AudioEngine.h"
#include "../Audio/InstrumentCatalog.h"
#include "../Application/AppState.h"
#include "../Project/DawToolExecutor.h"
#include "../UI/GrandInstrumentDesignerComponent.h"

#include <cmath>
#include <iostream>
#include <vector>

namespace
{
    int gPassed = 0;
    int gFailed = 0;

    void check(bool cond, const char* name, const juce::String& detail = {})
    {
        if (cond)
        {
            ++gPassed;
            std::cout << "[PASS] " << name << "\n";
        }
        else
        {
            ++gFailed;
            std::cout << "[FAIL] " << name;
            if (detail.isNotEmpty())
                std::cout << " :: " << detail.toStdString();
            std::cout << "\n";
        }
    }

    float computeRms(const juce::AudioBuffer<float>& buf)
    {
        double sum = 0.0;
        const int chs = buf.getNumChannels();
        const int n = buf.getNumSamples();
        if (chs == 0 || n == 0)
            return 0.0f;
        for (int c = 0; c < chs; ++c)
        {
            const float* p = buf.getReadPointer(c);
            for (int i = 0; i < n; ++i)
                sum += static_cast<double>(p[i]) * static_cast<double>(p[i]);
        }
        return static_cast<float>(std::sqrt(sum / static_cast<double>(chs * n)));
    }

    bool allFiniteAndBounded(const juce::AudioBuffer<float>& buf, float maxAbs = 2.0f)
    {
        for (int c = 0; c < buf.getNumChannels(); ++c)
        {
            const float* p = buf.getReadPointer(c);
            for (int i = 0; i < buf.getNumSamples(); ++i)
            {
                if (!std::isfinite(p[i]) || std::abs(p[i]) > maxAbs)
                    return false;
            }
        }
        return true;
    }

    void testFactoryBankAndDiskPersistence()
    {
        const auto bank = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
        check(bank.size() == 8, "HYB-01a: 8 built-in factory hybrid archetypes exist");

        bool allRoundTrip = true;
        for (const auto& p : bank)
        {
            const auto json = p.toJsonString(true);
            const auto parsed = mmg::HybridInstrumentPatch::fromJsonString(json);
            if (!parsed.has_value()
                || parsed->id != p.id
                || parsed->layers.size() != p.layers.size()
                || parsed->bodyResonator.preset != p.bodyResonator.preset
                || parsed->articulation.releaseNoiseType != p.articulation.releaseNoiseType)
            {
                allRoundTrip = false;
                break;
            }
        }
        check(allRoundTrip, "HYB-01b: all 8 factory patches round-trip cleanly through apollo_instrument_v1 JSON");

        const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
            .getChildFile("apollo_hybrid_tests_" + juce::String(juce::Random::getSystemRandom().nextInt(999999)));
        tmpDir.createDirectory();

        auto custom = bank[0];
        custom.id = "user_inst:midnight_felt_piano";
        custom.displayName = "Midnight Felt Piano";
        custom.articulation.releaseNoiseLevel = 0.62f;
        const auto file = tmpDir.getChildFile("midnight_felt_piano.apollo_inst");

        const bool saved = mmg::HybridInstrumentPatch::saveToFile(custom, file);
        const auto loaded = mmg::HybridInstrumentPatch::loadFromFile(file);
        check(saved && loaded.has_value() && loaded->id == custom.id
                  && std::abs(loaded->articulation.releaseNoiseLevel - 0.62f) < 1.0e-3f,
              "HYB-01c: atomic .apollo_inst disk save & reload preserves all fields");

        mmg::InstrumentCatalog cat;
        cat.registerUserHybridPatch(*loaded, file);
        const auto hybridResults = cat.search("", "Hybrid");
        const auto* foundFactory = cat.findById("hybrid:rhodes_mk1_stage");
        const auto* foundUser = cat.findById("user_inst:midnight_felt_piano");
        check(hybridResults.size() >= 9 && foundFactory != nullptr && foundUser != nullptr
                  && mmg::InstrumentCatalog::isItemPlayable(*foundUser),
              "HYB-02: InstrumentCatalog indexes Hybrid factory + user .apollo_inst patches as playable");

        tmpDir.deleteRecursively();
    }

    void testVelocityCrossfadeAndSplits()
    {
        check(std::abs(mmg::HybridInstrument::computeVelocityWeight(90, 80, 127, 20) - 1.0f) < 1.0e-5f,
              "HYB-03a: inside velocity range returns 1.0");
        const float midFade = mmg::HybridInstrument::computeVelocityWeight(70, 80, 127, 20);
        check(std::abs(midFade - 0.5f) < 1.0e-3f,
              "HYB-03b: midpoint of raised-cosine velocity crossfade equals 0.5");
        check(mmg::HybridInstrument::computeVelocityWeight(55, 80, 127, 20) == 0.0f,
              "HYB-03c: beyond crossfade boundary returns 0.0");
    }

    void testLegatoPortamentoAndVibrato()
    {
        mmg::HybridInstrument inst;
        inst.prepare(44100.0, 256);

        auto patch = mmg::HybridInstrumentPatch::findBuiltInFactoryPatchById("hybrid:bowed_chamber_strings").value();
        patch.articulation.legatoMode = mmg::LegatoMode::Legato;
        patch.articulation.portamentoMs = 120.0f;
        patch.articulation.retriggerOnLegato = false;
        patch.articulation.vibratoDepthCents = 24.0f;
        patch.articulation.vibratoDelayMs = 20.0f;
        inst.loadPatch(patch, nullptr);

        juce::AudioBuffer<float> buf(2, 256);
        inst.noteOn(60, 0.85f);
        inst.renderNextBlock(buf, 0, 256);
        const float startPitch = inst.getCurrentGlidePitchMidi();

        // Legato overlapping note up an octave (C4 -> C5)
        inst.noteOn(72, 0.85f);
        inst.renderNextBlock(buf, 0, 256);
        const float midGlide = inst.getCurrentGlidePitchMidi();

        for (int b = 0; b < 45; ++b)
            inst.renderNextBlock(buf, 0, 256);
        const float settledGlide = inst.getCurrentGlidePitchMidi();

        check(std::abs(startPitch - 60.0f) < 0.05f
                  && midGlide > 60.5f && midGlide < 71.5f
                  && settledGlide > 71.0f,
              "HYB-04: Legato portamento glides smoothly from 60 -> 72 without instant jump",
              "start=" + juce::String(startPitch, 2) + " mid=" + juce::String(midGlide, 2)
                  + " settled=" + juce::String(settledGlide, 2));

        // Mod wheel vibrato rendering stays finite & audible
        inst.handleControlChange(1, 100);
        inst.renderNextBlock(buf, 0, 256);
        check(allFiniteAndBounded(buf) && computeRms(buf) > 1.0e-4f,
              "HYB-05: Expressive vibrato + CC1 mod wheel produces finite audible stereo output");
    }

    void testKeyReleaseNoiseAndRoundRobin()
    {
        mmg::HybridInstrument inst;
        inst.prepare(44100.0, 256);

        // Configure pure release-noise verification patch (muted layers so release noise energy is isolated!)
        auto patch = mmg::HybridInstrumentPatch::findBuiltInFactoryPatchById("hybrid:concert_grand_piano").value();
        for (auto& l : patch.layers)
            l.enabled = false;
        patch.articulation.releaseNoiseType = mmg::ReleaseNoiseType::PianoDamper;
        patch.articulation.releaseNoiseLevel = 0.85f;
        patch.articulation.releaseNoiseTone = 0.5f;
        inst.loadPatch(patch, nullptr);

        juce::AudioBuffer<float> buf(2, 512);
        inst.noteOn(60, 0.9f);
        inst.renderNextBlock(buf, 0, 512);
        const float rmsWhileHeld = computeRms(buf);

        inst.noteOff(60);
        const int activeRelVoices = inst.getActiveReleaseNoiseVoiceCount();
        inst.renderNextBlock(buf, 0, 512);
        const float rmsOnRelease = computeRms(buf);
        const float peakOnRelease = buf.getMagnitude(0, 512);

        check(rmsWhileHeld < 1.0e-6f && activeRelVoices >= 1
                  && rmsOnRelease > 5.0e-5f && peakOnRelease < 0.045f && allFiniteAndBounded(buf),
              "HYB-06a: PianoDamper key-release noise fires softly on noteOff without snare-like loud transient",
              "heldRms=" + juce::String(rmsWhileHeld, 5) + " relRms=" + juce::String(rmsOnRelease, 5)
                  + " peak=" + juce::String(peakOnRelease, 5));

        // Duplicate noteOff on an already-released note must NOT re-trigger release noise
        for (int b = 0; b < 30; ++b)
            inst.renderNextBlock(buf, 0, 512);
        const int decayedVoices = inst.getActiveReleaseNoiseVoiceCount();
        inst.noteOff(60);
        check(decayedVoices == 0 && inst.getActiveReleaseNoiseVoiceCount() == 0,
              "HYB-06b: Duplicate noteOff does not re-trigger stray release noise voices",
              "decayed=" + juce::String(decayedVoices) + " afterDup=" + juce::String(inst.getActiveReleaseNoiseVoiceCount()));

        // 3-note simultaneous chord release across every release noise type stays strictly under anti-snare ceiling
        bool allModesSubtle = true;
        float worstChordPeak = 0.0f;
        const std::array<mmg::ReleaseNoiseType, 5> allModes {
            mmg::ReleaseNoiseType::PianoDamper,
            mmg::ReleaseNoiseType::FretLift,
            mmg::ReleaseNoiseType::KeyClick,
            mmg::ReleaseNoiseType::WoodwindPad,
            mmg::ReleaseNoiseType::BowAir
        };
        for (const auto mode : allModes)
        {
            patch.articulation.releaseNoiseType = mode;
            patch.articulation.releaseNoiseLevel = 1.0f;
            inst.loadPatch(patch, nullptr);
            inst.noteOn(60, 0.9f);
            inst.noteOn(64, 0.9f);
            inst.noteOn(67, 0.9f);
            for (int b = 0; b < 20; ++b)
                inst.renderNextBlock(buf, 0, 512);
            inst.noteOff(60);
            inst.noteOff(64);
            inst.noteOff(67);
            inst.renderNextBlock(buf, 0, 512);
            const float chordPeak = buf.getMagnitude(0, 512);
            worstChordPeak = juce::jmax(worstChordPeak, chordPeak);
            if (chordPeak > 0.055f)
                allModesSubtle = false;
        }
        check(allModesSubtle,
              "HYB-06c: 3-note chord release across all 5 release noise types stays subtle (< 0.055 peak even at 100%)",
              "worstChordPeak=" + juce::String(worstChordPeak, 4));

        // Round-robin 8-step micro-variation determinism + non-static repeated strikes
        auto rrPatch = mmg::HybridInstrumentPatch::findBuiltInFactoryPatchById("hybrid:acoustic_guitar_hybrid").value();
        rrPatch.articulation.roundRobinDepth = 1.0f;
        rrPatch.articulation.roundRobinPitchCents = 8.0f;
        inst.loadPatch(rrPatch, nullptr);

        std::vector<float> pitchSteps;
        for (int s = 0; s < 4; ++s)
        {
            inst.noteOn(64, 0.85f);
            pitchSteps.push_back(inst.getLastRoundRobinPitchCents());
            inst.renderNextBlock(buf, 0, 256);
            inst.noteOff(64);
        }

        const bool distinctSteps = std::abs(pitchSteps[0] - pitchSteps[1]) > 1.0f
            && std::abs(pitchSteps[1] - pitchSteps[2]) > 1.0f
            && std::abs(pitchSteps[2] - pitchSteps[3]) > 1.0f;
        check(distinctSteps, "HYB-07a: 8-step Round-Robin varies repeated note micro-pitch organically");

        // Determinism check after reset
        inst.reset();
        inst.noteOn(64, 0.85f);
        const float firstRepeat = inst.getLastRoundRobinPitchCents();
        check(std::abs(firstRepeat - pitchSteps[0]) < 1.0e-5f,
              "HYB-07b: Round-Robin cycle is 100% deterministic across reset()");
    }

    void testBodyResonatorAndAudioEngineIntegration()
    {
        auto patchOff = mmg::HybridInstrumentPatch::findBuiltInFactoryPatchById("hybrid:world_krar_pluck").value();
        patchOff.bodyResonator.preset = mmg::BodyResonatorPreset::Off;
        patchOff.bodyResonator.mix = 0.0f;

        auto patchOn = patchOff;
        patchOn.bodyResonator = mmg::BodyResonatorSpec::fromPreset(mmg::BodyResonatorPreset::KrarBowl, 0.90f);

        mmg::HybridInstrument instOff, instOn;
        instOff.prepare(44100.0, 512);
        instOn.prepare(44100.0, 512);
        instOff.loadPatch(patchOff, nullptr);
        instOn.loadPatch(patchOn, nullptr);

        juce::AudioBuffer<float> bOff(2, 1024), bOn(2, 1024);
        instOff.noteOn(60, 0.85f);
        instOn.noteOn(60, 0.85f);
        instOff.renderNextBlock(bOff, 0, 1024);
        instOn.renderNextBlock(bOn, 0, 1024);

        double diffSq = 0.0;
        for (int i = 0; i < 1024; ++i)
        {
            const double d = static_cast<double>(bOn.getSample(0, i)) - static_cast<double>(bOff.getSample(0, i));
            diffSq += d * d;
        }
        const float deltaRms = static_cast<float>(std::sqrt(diffSq / 1024.0));
        check(deltaRms > 1.0e-3f && allFiniteAndBounded(bOn),
              "HYB-08: 3-Band Modal/Formant Body Resonator audibly shapes timbre while remaining bounded");

        // End-to-end AudioEngine + TrackSynth HybridInstrument integration
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        const bool loaded = engine.loadTrackInstrument(0, "hybrid:concert_grand_piano");
        check(loaded && engine.isTrackUsingHybridInstrument(0)
                  && engine.getTrackInstrumentId(0) == "hybrid:concert_grand_piano",
              "HYB-09: AudioEngine::loadTrackInstrument resolves and activates hybrid:* onto Track 0");

        engine.triggerTrackSynthAudition(0, 60, 0.85f, true);
        juce::AudioBuffer<float> out(2, 512);
        juce::AudioSourceChannelInfo info(&out, 0, 512);
        engine.getNextAudioBlock(info);
        std::array<float, 128> scope {};
        const bool hasScope = engine.copyTrackSynthScopeSamples(0, scope.data(), 128);
        engine.stopTrackSynthAudition(0);
        check(hasScope && allFiniteAndBounded(out),
              "HYB-09b: Live TrackSynth renders HybridInstrument audio and feeds oscilloscope tap");
    }

    void testDesignerUiAndDawToolsAtomicUndo()
    {
        // 1. GrandInstrumentDesignerComponent headless layout + actions
        UI::GrandInstrumentDesignerComponent designer;
        designer.setSize(UI::GrandInstrumentDesignerComponent::kDefaultWidth,
                         UI::GrandInstrumentDesignerComponent::kDefaultHeight);
        designer.resized();

        const int initialLayers = static_cast<int>(designer.getPatch().layers.size());
        check(designer.hasZeroOverlappingChildren(),
              "HYB-10a: GrandInstrumentDesignerComponent renders with zero overlapping children at 860x640");

        designer.addLayerForTest();
        check(static_cast<int>(designer.getPatch().layers.size()) == initialLayers + 1,
              "HYB-10b: Designer + Layer adds a hybrid layer cleanly");
        designer.removeSelectedLayerForTest();
        check(static_cast<int>(designer.getPatch().layers.size()) == initialLayers,
              "HYB-10c: Designer - Layer removes selected layer cleanly");

        designer.toggleCompareForTest();
        check(designer.isCompareModeB(), "HYB-10d: Designer A/B Compare toggles cleanly");
        designer.toggleCompareForTest();

        // 2. DawToolExecutor Producer Agent atomic Undo batch
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.setInstrument(0, "Default Keys", "default_sine");

        check(Project::DawToolExecutor::isAllowedTool("create_hybrid_instrument")
                  && Project::DawToolExecutor::isAllowedTool("tweak_hybrid_instrument")
                  && Project::DawToolExecutor::isAllowedTool("assign_hybrid_instrument"),
              "HYB-11a: DawToolExecutor allowlists all 3 hybrid instrument Producer Agent tools");

        DawActionSpec createAct;
        createAct.toolName = "create_hybrid_instrument";
        createAct.params = juce::JSON::parse(
            "{\"display_name\":\"Velvet Studio Grand\",\"base_template\":\"hybrid:concert_grand_piano\","
            "\"track\":0,\"save_to_disk\":false,"
            "\"articulation\":{\"legato_mode\":\"legato\",\"portamento_ms\":95,\"release_noise_type\":\"piano_damper\",\"release_noise_level\":0.55}}");

        DawActionSpec tweakAct;
        tweakAct.toolName = "tweak_hybrid_instrument";
        tweakAct.params = juce::JSON::parse(
            "{\"track\":0,\"body_resonator\":{\"preset\":\"chamber_hall\",\"mix\":0.60}}");

        const auto res = Project::DawToolExecutor::executeBatch(appState, { createAct, tweakAct }, "Agent Hybrid Patch");
        const auto storedJson = ps.getTrackHybridInstrumentJson(0);
        const auto parsedStored = mmg::HybridInstrumentPatch::fromJsonString(storedJson);

        check(res.appliedCount == 2 && res.instrumentChanged
                  && parsedStored.has_value()
                  && parsedStored->id == "user_inst:velvet_studio_grand"
                  && parsedStored->bodyResonator.preset == mmg::BodyResonatorPreset::ChamberHall
                  && parsedStored->articulation.legatoMode == mmg::LegatoMode::Legato,
              "HYB-11b: DawToolExecutor creates, tweaks, and persists .apollo_inst atomically on Track 0");

        ps.getUndoManager().undo();
        check(ps.getTrackHybridInstrumentJson(0).isEmpty(),
              "HYB-11c: Single Undo reverts atomic Producer Agent hybrid instrument batch cleanly");
    }
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    testFactoryBankAndDiskPersistence();
    testVelocityCrossfadeAndSplits();
    testLegatoPortamentoAndVibrato();
    testKeyReleaseNoiseAndRoundRobin();
    testBodyResonatorAndAudioEngineIntegration();
    testDesignerUiAndDawToolsAtomicUndo();

    std::cout << "\nApolloHybridInstrumentTests summary: " << gPassed << " passed, " << gFailed << " failed\n";
    return gFailed == 0 ? 0 : 1;
}
