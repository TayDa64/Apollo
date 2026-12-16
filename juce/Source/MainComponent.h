/*
  ==============================================================================

    MainComponent.h
    
    Root UI component containing all application panels and managing layout.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_osc/juce_osc.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "Communication/OSCBridge.h"
#include "Communication/PythonManager.h"
#include "UI/TransportComponent.h"
#include "UI/PromptPanel.h"
#include "UI/ProgressOverlay.h"
#include "UI/RecentFilesPanel.h"
#include "UI/TimelineComponent.h"
#include "UI/VisualizationPanel.h"
#include "UI/GenreSelector.h"
#include "UI/InstrumentBrowserPanel.h"
#include "UI/FXChainPanel.h"
#include "UI/ExpansionBrowserPanel.h"
#include "UI/Mixer/MixerComponent.h"
#include "UI/TakeLaneComponent.h"
#include "UI/ControlsWindow.h"
#include "UI/FloatingToolWindow.h"
#include "UI/Theme/LayoutConstants.h"
#include "UI/Mastering/MasteringSuitePanel.h"

//==============================================================================
/**
    Main component that serves as the root of the UI hierarchy.
    
    Layout:
    +-------------------------------------------------------------------------+
    |  Transport Bar (play/pause/stop, position, BPM)                         |
    +-------------------------------------------------------------------------+
    |                           |                                             |
    |   Prompt Panel            |          Recent Files / Visualization       |
    |   (text input,            |          (file browser, piano roll)         |
    |    generate btn)          |                                             |
    |                           |                                             |
    +---------------------------+---------------------------------------------+
    |  Status Bar / Quick Actions                                             |
    +-------------------------------------------------------------------------+
*/
class MainComponent : public juce::Component,
                      public AppState::Listener,
                      public OSCBridge::Listener,
                      public PromptPanel::Listener,
                      public ProgressOverlay::Listener,
                      public VisualizationPanel::Listener,
                      public GenreSelector::Listener,
                      public InstrumentBrowserPanel::Listener,
                      public FXChainPanel::Listener,
                      public ExpansionBrowserPanel::Listener,
                      public TakeLanePanel::Listener,
                      public TimelineComponent::Listener,
                      public TransportComponent::Listener,
                      public Project::ProjectState::Listener,
                      public ControlsPanel::Listener,
                      public MasteringSuitePanel::Listener,
                      public juce::Timer,
                      private mmg::AudioEngine::Listener
{
public:
    //==============================================================================
    MainComponent(AppState& state, mmg::AudioEngine& engine);
    ~MainComponent() override;

    enum class GenerationStatus
    {
        Idle,
        RequestSent,
        Acknowledged,
        Completed,
        Cancelled,
        Error
    };

    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseUp(const juce::MouseEvent& event) override;

    //==============================================================================
    // AppState::Listener
    void onNewProjectCreated() override;
    void onProjectLoaded(const juce::File& file) override;
    
    //==============================================================================
    // OSCBridge::Listener
    void onConnectionStatusChanged(bool connected) override;
    void onProgress(float percent, const juce::String& step, const juce::String& message) override;
    void onGenerationAcknowledged(const juce::String& requestId, const juce::String& taskId) override;
    void onGenerationComplete(const GenerationResult& result) override;
    void onError(int code, const juce::String& message) override;
    void onAnalyzeResultReceived(const AnalyzeResult& result) override;
    void onAnalyzeError(int code, const juce::String& message) override;
    void onSchemaVersionWarning(int clientVersion, int serverVersion, const juce::String& message) override;
    
    //==============================================================================
    // OSCBridge::Listener - Instruments & Genres
    void onInstrumentsLoaded(const juce::String& json) override;
    void onGenresReceived(const juce::String& json) override;
    
    //==============================================================================
    // PromptPanel::Listener & ProgressOverlay::Listener
    void generateRequested(const juce::String& prompt) override;
    void cancelRequested() override;
    void sponsorClicked(const juce::String& url,
                        const juce::String& slotId,
                        const juce::String& sponsorName) override;
    void overlayMinimizedToStatusBar() override;
    void analyzeUrlRequested(const juce::String& url) override;
    void agentChatRequested(const AgentChatRequest& request) override;
    void agentCancelRequested(const juce::String& requestId) override;
    void agentSettingsGetRequested() override;
    void agentSettingsUpdateRequested(const juce::String& patchJson) override;
    void agentUsageGetRequested() override;
    void agentUsageResetRequested(const juce::String& hostId) override;
    void agentMemoryGetRequested(const juce::String& projectId) override;
    void agentMemoryFeedbackRequested(const juce::String& feedbackJson) override;
    void agentProviderProbeRequested(const juce::String& providerId) override;
    void agentProviderLoginRequested(const juce::String& providerId, const juce::String& methodId) override;
    void agentProviderKeySetRequested(const juce::String& providerId, const juce::String& apiKey) override;
    void agentProviderKeyDeleteRequested(const juce::String& providerId) override;
    void agentRegistryGetRequested() override;
    void agentApplyParametersRequested(int bpm, const juce::String& genre, bool undoable) override;
    void agentApplyDawActionsRequested(const std::vector<DawActionSpec>& actions,
                                       const juce::String& transactionName) override;
    void agentUndoRequested() override;
    void sidebarCollapseToggled(bool collapsed) override;
    
    //==============================================================================
    // VisualizationPanel::Listener
    void fileSelected(const juce::File& file) override;
    void analyzeFileRequested(const juce::File& file) override;
    void importAudioToTrackRequested(const juce::File& audioFile, bool atPlayhead, bool copyToImports) override;
    void loadAudioAsMasterReferenceRequested(const juce::File& audioFile) override;
    void regenerateRequested(int startBar, int endBar, const juce::StringArray& tracks) override;
    void trackInstrumentSelected(int trackIndex, const juce::String& instrumentId) override;
    void trackLoadSF2Requested(int trackIndex) override;
    void trackLoadSFZRequested(int trackIndex) override;
    void trackOpenFxChainRequested(int trackIndex) override;
    void spectrumPopOutRequested() override;
    void browserPopOutRequested() override;
    void browserAnalyzeUrlRequested(const juce::String& url) override;
    void browserAttachUrlChanged(bool attached, const juce::String& url) override;
    void browserAskAgentRequested(const juce::String& url, const juce::String& note) override;
    void browserSendToSamplerRequested(const juce::String& url) override;
    void statusMessageRequested(const juce::String& message, bool isError) override;
    void midiRecordDisarmed() override;
    
    //==============================================================================
    // GenreSelector::Listener
    void genreChanged(const juce::String& genreId, const GenreTemplate& genre) override;
    
    //==============================================================================
    // InstrumentBrowserPanel::Listener
    void instrumentChosen(const InstrumentInfo& info) override;
    void requestLibraryInstruments() override;
    void addInstrumentFolderRequested(const juce::File& folder) override;
    
    //==============================================================================
    // FXChainPanel::Listener
    void fxChainChanged(FXChainPanel* panel) override;
    void fxChainPopOutRequested(bool shouldPopOut) override;
    void fxParameterLiveChanged(const juce::String& busName,
                                const juce::String& slotId,
                                const juce::String& paramKey,
                                float value) override;
    
    //==============================================================================
    // ExpansionBrowserPanel::Listener
    void requestExpansionListOSC() override;
    void requestInstrumentsOSC(const juce::String& expansionId) override;
    void requestResolveOSC(const juce::String& instrument, const juce::String& genre) override;
    void requestImportExpansionOSC(const juce::String& path) override;
    void requestScanExpansionsOSC(const juce::String& directory) override;
    void requestExpansionEnableOSC(const juce::String& expansionId, bool enabled) override;
    void catalogImportFolderRequested(const juce::File& folder, bool copyIntoLibrary) override;
    void catalogItemOverrideChanged(const juce::String& instrumentId) override;
    void catalogInstrumentActivated(const mmg::CatalogItem& item) override;
    void scanVst3PluginsRequested() override;
    
    //==============================================================================
    // OSCBridge::Listener expansion callbacks
    void onExpansionListReceived(const juce::String& json) override;
    void onExpansionInstrumentsReceived(const juce::String& json) override;
    void onExpansionResolveReceived(const juce::String& json) override;
    
    //==============================================================================
    // OSCBridge::Listener take callbacks
    void onTakesAvailable(const juce::String& json) override;
    void onTakeSelected(const juce::String& track, const juce::String& takeId) override;
    void onTakeRendered(const juce::String& track, const juce::String& outputPath) override;

    //==============================================================================
    // OSCBridge::Listener Producer Agent Bridge callbacks
    void onAgentStreamChunkReceived(const AgentStreamChunk& chunk) override;
    void onAgentReplyReceived(const AgentChatReply& reply) override;
    void onAgentProvidersReceived(const juce::String& json) override;
    void onAgentSettingsReceived(const juce::String& json) override;
    void onAgentUsageReceived(const juce::String& json) override;
    void onAgentMemoryReceived(const juce::String& json) override;
    void onAgentProviderProbeReceived(const juce::String& json) override;
    void onAgentProviderLoginReceived(const juce::String& json) override;
    void onAgentRegistryReceived(const juce::String& json) override;
    void onAgentBrowserInfoReceived(const juce::String& json) override;
    
    //==============================================================================
    // TakeLanePanel::Listener
    void takeSelected(const juce::String& track, const juce::String& takeId, const juce::String& midiPath) override;
    void takePlayRequested(const juce::String& track, const juce::String& takeId, const juce::String& midiPath) override;
    void takeStopRequested(const juce::String& track) override;
    void renderTakesRequested() override;
    void commitCompRequested() override;
    void revertCompRequested() override;
    void takeRatingChanged(const juce::String& track, const juce::String& takeId, int rating) override;
    void pickFavoritesRequested() override;
    void saveCompMasterWavRequested() override;
    void saveCompLiveMixWavRequested() override;
    void saveCompMidiRequested() override;
    void saveCompProjectRequested() override;
    void closeTakeLanesRequested() override;
    
    //==============================================================================
    // ProjectState::Listener overrides
    void valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved) override;
    void valueTreeChildOrderChanged(juce::ValueTree& parentTreeWhichHasChanged, int oldIndex, int newIndex) override {}
    void valueTreeParentChanged(juce::ValueTree& treeWhoseParentHasChanged) override {}
    
    //==============================================================================
    // TimelineComponent::Listener overrides
    void timelineSeekRequested(double positionSeconds) override;
    void loopRegionChanged(double startSeconds, double endSeconds) override;
    
    //==============================================================================
    // TransportComponent::Listener overrides
    void transportPlayRequested() override {}
    void transportPauseRequested() override {}
    void transportStopRequested() override;
    void transportRecordRequested() override;
    void transportClickToggled(bool enabled) override;
    void transportCountInChanged(int bars) override;
    void transportPositionChanged(double newPosition) override {}
    void transportBPMChanged(int newBPM) override;
    void toolsMenuItemSelected(int itemId) override;
    void transportSaveRequested(bool forceSaveAs, bool exportMidiOnly) override;
    void transportExportMixWavRequested() override;
    void transportOpenFileRequested(const juce::File& file) override;

    /** Save current project (.mmg) or recorded MIDI (.mid), prompting Save As when untitled. */
    void promptSaveProject(bool forceSaveAs = false,
                           bool exportMidiOnly = false,
                           std::function<void(bool)> onComplete = {});

    /** Export a 24-bit stereo full mixdown WAV (backing + Audio Tracks + FX + Tonal Balance EQ). */
    void promptExportMixWav();

    /** Export/copy the rendered backend Master WAV to a user-chosen .wav file. */
    void promptExportMasterWav();

    /** Bounce the current Live Mix (track faders/mutes/solos + MIDI stems + Audio Tracks + FX) to a 24-bit stereo WAV. */
    void promptExportLiveMixWav();

    /** Slice 14: Non-destructively import a vocal/stem/audio file onto a new stereo Audio Track (project preserved). */
    bool importAudioFileAsTrack(const juce::File& audioFile, bool atPlayhead = false, bool copyToImports = false);

    /** Slice 14: Compute quantized beat position for audio track import (Bar 1 or nearest 1/4 beat at playhead). */
    static inline double computeImportStartBeats(bool atPlayhead, double playbackPositionSec, double bpm)
    {
        if (!atPlayhead)
            return 0.0;
        const double safeBpm = (bpm > 0.0) ? bpm : 120.0;
        const double rawBeats = juce::jmax(0.0, playbackPositionSec) * (safeBpm / 60.0);
        if (rawBeats < 0.05)
            return 0.0;
        const double snapped = std::round(rawBeats * 4.0) / 4.0;
        return snapped < 0.05 ? 0.0 : snapped;
    }

    /** Slice 14: Format a clean Audio Track title from an imported audio filename. */
    static inline juce::String formatImportedAudioTrackTitle(const juce::File& audioFile)
    {
        juce::String stem = audioFile.getFileNameWithoutExtension()
                                .replaceCharacter('_', ' ')
                                .replaceCharacter('-', ' ')
                                .trim();
        while (stem.contains("  "))
            stem = stem.replace("  ", " ");
        if (stem.isEmpty())
            return "Audio Track";
        if (stem.length() > 36)
            stem = stem.substring(0, 36).trim();
        return stem;
    }

    /** Slice 14: Copy an imported audio file into output/imports with a unique non-overwriting filename when requested. */
    static inline juce::File resolveUniqueImportTargetFile(const juce::File& sourceFile,
                                                           const juce::File& importsDir,
                                                           bool copyToImports)
    {
        if (!copyToImports || !sourceFile.existsAsFile())
            return sourceFile;

        importsDir.createDirectory();
        if (sourceFile.isAChildOf(importsDir))
            return sourceFile;

        const juce::String baseStem = sourceFile.getFileNameWithoutExtension().trim().isNotEmpty()
            ? sourceFile.getFileNameWithoutExtension().trim()
            : juce::String("imported_audio");
        const juce::String ext = sourceFile.getFileExtension();

        juce::File candidate = importsDir.getChildFile(baseStem + ext);
        int suffix = 1;
        while (candidate.exists())
        {
            candidate = importsDir.getChildFile(baseStem + "_" + juce::String(suffix) + ext);
            ++suffix;
        }

        return sourceFile.copyFileTo(candidate) ? candidate : juce::File();
    }

    /** Slice 15/17C: Normalize neural stem conditioning mode ("drums_bass_only" | "rhythm_bed" | "full_mix" | "prompt_only"). */
    static inline juce::String normalizeNeuralStemConditioningMode(const juce::String& mode)
    {
        const auto lower = mode.trim().toLowerCase();
        if (lower == "drums_bass_only" || lower == "full_mix" || lower == "prompt_only" || lower == "rhythm_bed")
            return lower;
        if (lower == "none")
            return "prompt_only";
        return "rhythm_bed";
    }

    /** Slice 17C: Split compound key/mode strings (e.g. "G dorian", "F# phrygian", "A harmonic minor")
        into separate tonic key + mode fields so "key of G dorian minor" can never occur. */
    struct SplitKeyAndMode
    {
        juce::String key;
        juce::String mode;
    };

    static inline SplitKeyAndMode splitCompoundKeyAndMode(const juce::String& rawKey,
                                                          const juce::String& fallbackMode = "minor")
    {
        juce::String safeFallback = fallbackMode.trim().toLowerCase();
        if (safeFallback.isEmpty())
            safeFallback = "minor";

        const juce::String trimmed = rawKey.trim();
        if (trimmed.isEmpty())
            return { "C", safeFallback };

        juce::StringArray tokens;
        tokens.addTokens(trimmed, " \t\r\n", "");
        tokens.removeEmptyStrings();
        if (tokens.isEmpty())
            return { "C", safeFallback };

        auto normalizeNoteRoot = [](const juce::String& tok) -> juce::String
        {
            if (tok.isEmpty())
                return "C";
            juce::String out;
            out += juce::CharacterFunctions::toUpperCase(tok[0]);
            if (tok.length() > 1)
                out += tok.substring(1);
            return out.substring(0, 16);
        };

        auto isPitchLetter = [](juce::juce_wchar c) -> bool
        {
            return (c >= 'A' && c <= 'G') || (c >= 'a' && c <= 'g');
        };

        if (tokens.size() == 1)
        {
            const juce::String tok = tokens[0];
            if (isPitchLetter(tok[0]))
            {
                int rootLen = 1;
                if (tok.length() > 1 && (tok[1] == '#' || tok[1] == 'b'))
                    rootLen = 2;

                const juce::String root = normalizeNoteRoot(tok.substring(0, rootLen));
                const juce::String suffix = tok.substring(rootLen).trim().toLowerCase();
                if (suffix.isEmpty())
                    return { root, safeFallback };
                if (suffix == "m" || suffix == "min" || suffix == "minor")
                    return { root, "minor" };
                if (suffix == "maj" || suffix == "major")
                    return { root, "major" };
                return { root, suffix.substring(0, 32) };
            }
            return { normalizeNoteRoot(tok), safeFallback };
        }

        const juce::String root = normalizeNoteRoot(tokens[0]);
        juce::StringArray modeTokens;
        for (int i = 1; i < tokens.size(); ++i)
            modeTokens.add(tokens[i].toLowerCase());

        juce::String mode = modeTokens.joinIntoString(" ").trim();
        if (mode == "min" || mode == "m")
            mode = "minor";
        else if (mode == "maj")
            mode = "major";
        if (mode.isEmpty())
            mode = safeFallback;

        return { root, mode.substring(0, 32) };
    }

    /** Slice 15: Delete crash leftover conditioning bed WAVs older than maxAgeMs (default 1 hour). */
    static inline void cleanupStaleStemBeds(const juce::File& bedDir, juce::int64 maxAgeMs = 3600000)
    {
        if (!bedDir.isDirectory())
            return;
        const juce::int64 nowMs = juce::Time::currentTimeMillis();
        for (const auto& f : bedDir.findChildFiles(juce::File::findFiles, false, "*.wav"))
        {
            if (nowMs - f.getLastModificationTime().toMilliseconds() > maxAgeMs)
                f.deleteFile();
        }
    }

    /** Slice 12/15/17C: Build JSON-RPC stems/generate payload with split key/mode, conditioning_mode,
        conditioning_mix_level, guidance_scale, output_dir, and conditioning_prewindowed. */
    static inline juce::String buildNeuralStemRpcPayload(const VisualizationPanel::NeuralStemUiRequest& req,
                                                         const juce::String& reqId,
                                                         const juce::String& genre,
                                                         double bpm,
                                                         const juce::String& key,
                                                         const juce::File& conditioningWav,
                                                         const juce::File& outputStemsDir = juce::File(),
                                                         bool conditioningPrewindowed = false)
    {
        juce::DynamicObject::Ptr p = new juce::DynamicObject();
        const juce::String role = req.role.trim().isNotEmpty() ? req.role.trim() : juce::String("lead");
        const juce::String mode = normalizeNeuralStemConditioningMode(req.conditioningMode);
        const auto splitKey = splitCompoundKeyAndMode(key, "minor");
        const auto condParams = VisualizationPanel::resolveConditionedStemParamsForRole(role, req.bedFollowPreset, mode);
        const bool hasCondBed = (mode != "prompt_only" && conditioningWav.existsAsFile());

        double resolvedMixLevel = 0.0;
        if (hasCondBed)
        {
            resolvedMixLevel = (req.conditioningMixLevel >= 0.0)
                ? juce::jlimit(0.0, 1.0, req.conditioningMixLevel)
                : condParams.conditioningMixLevel;
            if (mode == "full_mix")
                resolvedMixLevel = juce::jmin(0.20, resolvedMixLevel);
            else if (mode == "rhythm_bed" && VisualizationPanel::isMelodicTimbralStemRole(role))
                resolvedMixLevel = juce::jmin(0.22, resolvedMixLevel);
        }

        double resolvedGuidanceScale = 10.0;
        if (req.guidanceScale >= 0.0)
            resolvedGuidanceScale = juce::jlimit(0.0, 30.0, req.guidanceScale);
        else if (hasCondBed)
            resolvedGuidanceScale = condParams.guidanceScale;

        p->setProperty("role", role);
        p->setProperty("prompt", req.prompt.trim().isNotEmpty() ? req.prompt.trim() : ("expressive " + role + " stem"));
        p->setProperty("genre", genre);
        p->setProperty("bpm", bpm);
        p->setProperty("key", splitKey.key);
        p->setProperty("mode", splitKey.mode);
        p->setProperty("start_bar", juce::jmax(1, req.startBar));
        p->setProperty("duration_bars", juce::jlimit(1, 32, req.durationBars));
        p->setProperty("conditioning_mode", mode);
        p->setProperty("conditioning_mix_level", resolvedMixLevel);
        p->setProperty("guidance_scale", resolvedGuidanceScale);
        const int effectiveSeed = (req.seed > 0)
            ? req.seed
            : (juce::Random::getSystemRandom().nextInt(0x7FFFFFFE) + 1);
        p->setProperty("seed", effectiveSeed);
        if (outputStemsDir != juce::File())
            p->setProperty("output_dir", outputStemsDir.getFullPathName());
        if (hasCondBed)
        {
            p->setProperty("conditioning_audio_path", conditioningWav.getFullPathName());
            if (conditioningPrewindowed)
                p->setProperty("conditioning_prewindowed", true);
        }
        return juce::JSON::toString(AgentBridgeClient::buildJsonRpcEnvelope("stems/generate", juce::var(p.get()), reqId), true);
    }

    /** Slice 16.1: Smooth 0.6 Hz breathing cycle [0..1] for bottom-right Neural Stem generating pill. */
    static inline float computeNeuralStemPulseAlpha(double elapsedSeconds) noexcept
    {
        const double safeElapsed = juce::jmax(0.0, elapsedSeconds);
        constexpr double kTwoPi = 2.0 * juce::MathConstants<double>::pi;
        const double wave = 0.5 * (1.0 - std::cos(kTwoPi * 0.6 * safeElapsed));
        return juce::jlimit(0.0f, 1.0f, static_cast<float>(wave));
    }

    /** Slice 12/16.1: Format Neural Stem RPC error truthfully (preserving Local GPU error details). */
    static inline juce::String formatNeuralStemFailure(const AgentBridgeClient::RpcResponse& resp)
    {
        auto* resObj = resp.result.getDynamicObject();
        const juce::String status = resObj ? resObj->getProperty("status").toString() : juce::String();
        const juce::String errMsg = resObj ? resObj->getProperty("error_message").toString().trim() : juce::String();
        if (status.equalsIgnoreCase("unavailable"))
        {
            if (errMsg.isNotEmpty()
                && !errMsg.containsIgnoreCase("disabled")
                && !errMsg.containsIgnoreCase("not configured"))
            {
                return errMsg;
            }
            return "Neural Stems not configured - open Settings -> Neural Stems";
        }
        if (errMsg.isNotEmpty())
            return errMsg;
        return resp.errorMessage.isNotEmpty() ? resp.errorMessage : juce::String("Neural Stem generation failed");
    }

    /** Slice 22.2: Format Neural Stem added status with truthful muted track list & Live Mix switch notice. */
    static inline juce::String formatNeuralStemAddedStatusText(const juce::String& roleTitle,
                                                               int bar,
                                                               const juce::StringArray& mutedNames,
                                                               bool switchedToLiveMix)
    {
        juce::String status = "Added Neural " + roleTitle + " stem at Bar " + juce::String(bar);
        if (!mutedNames.isEmpty())
        {
            if (switchedToLiveMix)
                status += " (muted " + mutedNames.joinIntoString(", ") + "; switched to Live Mix - click Master WAV to A/B)";
            else
                status += " (muted " + mutedNames.joinIntoString(", ") + ")";
        }
        return status;
    }

    /** Slice 10C guard: returns true if a generated asset path/ID is a raw single-shot audio file (.wav/.aif/.flac/etc.). */
    static inline bool isSingleShotAudioSamplePath(const juce::String& pathOrId)
    {
        juce::String p = pathOrId.trim();
        if (p.startsWithIgnoreCase("sample:"))
            p = p.substring(7).trim();
        const juce::String lower = p.toLowerCase();
        return lower.endsWith(".wav")
            || lower.endsWith(".wave")
            || lower.endsWith(".aif")
            || lower.endsWith(".aiff")
            || lower.endsWith(".flac")
            || lower.endsWith(".mp3")
            || lower.endsWith(".ogg");
    }

    /** Slice 10C guard: returns true if an asset path/ID is a verified multi-sample definition or polyphonic synth. */
    static inline bool isMultiSampleOrSynthAsset(const juce::String& pathOrId)
    {
        const juce::String lower = pathOrId.trim().toLowerCase();
        if (lower.startsWith("analog:")
            || lower.startsWith("sf2:")
            || lower.startsWith("sfz:")
            || lower.startsWith("xpm:")
            || lower.startsWith("expansion:")
            || lower.startsWith("vst3:"))
        {
            return true;
        }
        return lower.endsWith(".sf2")
            || lower.endsWith(".sfz")
            || lower.endsWith(".xpm");
    }

    /** Slice 10C guard: returns true if track name or category denotes a polyphonic melodic/chord role. */
    static inline bool isPolyphonicMelodicRole(const juce::String& trackName,
                                               const juce::String& category,
                                               bool isDrumChannel)
    {
        if (isDrumChannel)
            return false;

        const juce::String combined = (trackName + " " + category).toLowerCase();
        static constexpr const char* kMelodicKeywords[] = {
            "bass", "808", "sub",
            "key", "keys", "piano", "rhodes", "clav", "epiano", "organ", "wurlitzer",
            "synth", "pad", "lead", "chord", "melody", "arp", "pluck",
            "guitar", "gtr",
            "string", "strings", "violin", "viola", "cello", "orchestra",
            "brass", "horn", "trumpet", "trombone", "sax", "flute", "woodwind",
            "choir", "vocal", "krar", "masinko", "washint", "begena"
        };
        for (const char* kw : kMelodicKeywords)
        {
            if (combined.contains(kw))
                return true;
        }
        return false;
    }

    /** Slice 10C guard: blocks raw single-shot WAV clobbering of polyphonic melodic/GM tracks during generation,
        while allowing verified multi-sample Expansion/XPM/SFZ/SF2 and ApolloAnalog/VST3 definitions. */
    static inline bool shouldAllowGeneratedAutoBindAsset(const juce::String& trackName,
                                                         const juce::String& category,
                                                         const juce::String& existingInstrumentId,
                                                         bool isDrumChannel,
                                                         const juce::String& candidatePathOrId)
    {
        if (candidatePathOrId.trim().isEmpty())
            return false;

        if (isMultiSampleOrSynthAsset(candidatePathOrId))
            return true;

        if (isSingleShotAudioSamplePath(candidatePathOrId))
        {
            const bool isGmTrack = existingInstrumentId.startsWithIgnoreCase("gm_program:")
                                || existingInstrumentId.startsWithIgnoreCase("midi:");
            if (isGmTrack || isPolyphonicMelodicRole(trackName, category, isDrumChannel))
                return false;
            if (!existingInstrumentId.equalsIgnoreCase("mpc_pads"))
                return false;
        }

        return false;
    }

    //==============================================================================
    // Timer callback for UI updates
    void timerCallback() override;

    //==============================================================================
    // Key listener
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

private:
    //==============================================================================
    // State
    AppState& appState;
    mmg::AudioEngine& audioEngine;
    std::unique_ptr<PythonManager> pythonManager;
    std::unique_ptr<OSCBridge> oscBridge;
    
    //==============================================================================
    // UI Components
    class SidebarResizeHandle;
    std::unique_ptr<TransportComponent> transportBar;
    std::unique_ptr<juce::FileChooser> saveProjectFileChooser;
    std::unique_ptr<juce::FileChooser> exportMixWavChooser;
    std::unique_ptr<juce::FileChooser> exportMasterWavChooser;
    std::unique_ptr<juce::FileChooser> exportCompFileChooser;
    std::atomic<bool> mixExportInProgress { false };
    std::atomic<uint64_t> songLoadEpoch { 0 };
    std::thread mixExportThread;
    std::unique_ptr<TimelineComponent> timelineComponent;
    std::unique_ptr<PromptPanel> promptPanel;
    std::unique_ptr<SidebarResizeHandle> sidebarResizeHandle;
    int customSidebarWidth = 360;  // Draggable width for the Agent Rail (clamped 280..560)
    std::unique_ptr<ProgressOverlay> progressOverlay;
    std::unique_ptr<VisualizationPanel> visualizationPanel;
    
  juce::int64 lastBackendConnectAttemptMs = 0;
    // NB Phase 2: Genre-aware components
    std::unique_ptr<GenreSelector> genreSelector;
    std::unique_ptr<InstrumentBrowserPanel> instrumentBrowser;
    std::unique_ptr<FXChainPanel> fxChainPanel;
    std::unique_ptr<ExpansionBrowserPanel> expansionBrowser;
    std::unique_ptr<UI::MixerComponent> mixerComponent;
    std::unique_ptr<TakeLanePanel> takeLanePanel;  // Take lanes for comping
    
    // Floating windows for Instruments and Expansions (MPC-style)
    std::unique_ptr<FloatingToolWindow> instrumentsWindow;
    std::unique_ptr<FloatingToolWindow> expansionsWindow;
    std::unique_ptr<FloatingToolWindow> fxChainWindow;
    bool fxChainPoppedOut = false;
    std::unique_ptr<ControlsWindow> controlsWindow;
    std::unique_ptr<FloatingToolWindow> masteringWindow;  // Mastering Suite floating window
    std::unique_ptr<MasteringSuitePanel> masteringSuitePanel;
    std::unique_ptr<FloatingToolWindow> spectrumWindow;   // Spectrum / Tonal Balance floating window
    bool spectrumPoppedOut = false;
    std::unique_ptr<FloatingToolWindow> browserWindow;    // Studio Browser floating window
    bool browserPoppedOut = false;

    // Floating VST3 plugin editor windows (keyed by project track index; always destroyed BEFORE unloading plugin)
    std::map<int, std::unique_ptr<mmg::PluginEditorWindow>> trackPluginEditorWindows;
    
    // Bottom panel visibility state (for FX Chain and Mixer)
    bool bottomPanelVisible = false;
    int currentBottomTool = 0;  // 0 = none, 2 = FX Chain, 4 = Mixer
    
    // Placeholder areas (will be replaced with actual components)
    juce::Rectangle<int> visualizationArea;
    juce::Rectangle<int> bottomPanelArea;
    
    //==============================================================================
    // Layout constants - now use Layout:: namespace from LayoutConstants.h
    // These are kept for backward compatibility but prefer using Layout:: directly
    static constexpr int transportHeight = Layout::transportHeightDefault;

    //==============================================================================
    void handleGenerationCompleteAsync(const GenerationResult& result);
    void syncProjectClockToNativeBpm(double bpm, bool updateProjectStateBpm = true);
    void applyRuntimeBpmChange(int newBPM, bool preserveGenerationBpmInVarispeed = false);
    void syncTrackAudioFromProjectState();
    void hydrateAudioTracksFromProjectState(bool clearExisting = true);
    void syncAllAudioTrackFxChainsToEngine();
    void syncAllLiveFxChainsToEngine()
    {
        auto& ps = appState.getProjectState();

        static constexpr const char* kLiveFxBuses[] = { "master", "drums", "bass", "melodic" };
        for (const char* busName : kLiveFxBuses)
        {
            const juce::String bus(busName);
            const juce::var chainVar = (fxChainPanel != nullptr)
                ? fxChainPanel->getChainVarForBus(bus)
                : juce::JSON::parse(ps.getBusFXChainJson(bus));
            audioEngine.setBusFXChain(bus, chainVar);
        }

        bool syncedMidiSlots[16] = {};
        if (auto mixerNode = ps.getMixerNode(); mixerNode.isValid())
        {
            for (int i = 0; i < mixerNode.getNumChildren(); ++i)
            {
                auto child = mixerNode.getChild(i);
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;

                const int projectIdx = (int)child.getProperty(Project::IDs::index, i);
                const int midiEngineIdx = resolveAudioTrackIndexForProjectTrack(projectIdx);
                if (midiEngineIdx < 0 || midiEngineIdx >= 16)
                    continue;

                syncedMidiSlots[midiEngineIdx] = true;
                const juce::var chainVar = (fxChainPanel != nullptr)
                    ? fxChainPanel->getChainVarForTrack(projectIdx)
                    : juce::JSON::parse(ps.getTrackFXChainJson(projectIdx));
                audioEngine.setMidiTrackFXChain(midiEngineIdx, chainVar);
            }
        }

        for (int slot = 0; slot < 16; ++slot)
        {
            if (!syncedMidiSlots[slot])
                audioEngine.clearMidiTrackFXChain(slot);
        }

        syncAllAudioTrackFxChainsToEngine();
        audioEngine.collectRetiredLiveFxChains();
    }

    bool hasEstablishedWorkProject()
    {
        if (audioEngine.hasMidiLoaded()
            || audioEngine.hasAudioFileLoaded()
            || audioEngine.getAudioTrackEngine().getNumTracks() > 0
            || appState.hasGeneratedOrLoadedContent()
            || appState.getCurrentProjectFile().existsAsFile())
        {
            return true;
        }
        const auto notesNode = appState.getProjectState().getState().getChildWithName(Project::IDs::NOTES);
        return notesNode.isValid() && notesNode.getNumChildren() > 0;
    }

    bool shouldBounceMasterWavExport(const juce::File& masterWav)
    {
        return audioEngine.isPreferLiveTracksMix()
            || !masterWav.existsAsFile()
            || audioEngine.getAudioTrackEngine().hasAnyClips()
            || (fxChainPanel != nullptr && fxChainPanel->getActiveFxCount() > 0)
            || audioEngine.getBusFXChainJson("master").trim().length() > 2
            || appState.getProjectState().getBusFXChainJson("master").trim().length() > 2;
    }
    void openFxChainForTrack(int projectTrackIndex);
    void toggleGlobalAudioRecord();
    void beginAudioRecordingNow();
    void stopAndCommitAudioRecording(bool stopTransport);
    void handleSandboxMidiHandoff(const juce::File& midiFile);
    void handleSandboxAudioHandoff(const juce::File& audioFile);
    int resolveAudioTrackIndexForProjectTrack(int projectTrackIndex) const;
    void applyDefaultSynthSettingsForTrackFromProjectState(int trackIndex);
    void applyGeneratedInstrumentSamples(const GenerationResult& result);
    void applyGeneratedInstrumentPatchSubset(const GenerationResult& result);
    void applyCatalogRoleRoutingForMidiTracks(const juce::String& genreHint);
    void applyAiSynthMacrosFromGenerationResult(const juce::String& synthMacrosJson);
    void syncInstrumentDropdownsFromCatalog();
    void syncCatalogImportToBackendAsync(const juce::File& folder, bool copyIntoLibrary);
    void syncVst3PluginsToCatalogAndUi(bool saveCatalog);
    void syncVst3PluginsToBackendAsync(const std::vector<mmg::ScannedPluginInfo>& plugins);
    void handleTrackOpenPluginEditorRequested(int trackIndex);
    void closePluginEditorWindowForTrack(int trackIndex, bool persistStateFirst = true);
    void closeAllPluginEditorWindows(bool persistStateFirst = true);
    void persistTrackPluginStateToProject(int trackIndex);
    void persistAllTrackPluginStatesToProject();
    bool localExpansionsInitialized = false;
    static constexpr int timelineHeight = Layout::timelineHeightDefault;
    static constexpr int promptPanelWidth = Layout::sidebarWidthDefault;
    static constexpr int padding = Layout::paddingSM;
    
    //==============================================================================
    // State
    bool serverConnected = false;
    bool notifyingConnectionStatus = false;
    float currentProgress = 0.0f;
    juce::String currentStatus = "Ready";
    bool isNeuralStemGenerating = false;
    double neuralStemPulseStartMs = 0.0;
    juce::Rectangle<int> statusBarRightBounds;
    juce::String currentGenre = "auto";  // Default genre (synced with GenreSelector)
    juce::String currentSongPrompt;
    juce::String currentSongGenre;
    juce::String currentSongKey;
    juce::String currentSongMode;
    juce::String currentSongMidiPath;
    juce::String promptSnapshotAtSongLoad;
    juce::String genreSnapshotAtSongLoad;
    bool lastRequestWasRegeneration = false;
    bool preferLiveMixBeforeRegeneration = false;
    bool initialInstrumentsRequested = false;
    AnalyzeResult lastAnalyzeResult;  // Store last analysis for Apply action

    GenerationStatus generationStatus = GenerationStatus::Idle;
    juce::String generationRequestId;
    juce::String generationTaskId; // From backend status (used for JSON-RPC polling/cancel)
    int jsonRpcMissingResultPolls = 0;
    juce::Time generationRequestTime;
    juce::Time generationAckTime;
    juce::Time generationCompleteTime;

    // JSON-RPC polling fallback: drives progress/complete even if OSC /progress or /complete is missed.
    bool jsonRpcPollInFlight = false;
    juce::int64 lastJsonRpcPollMs = 0;
    static constexpr int jsonRpcPollIntervalMs = 750;
    static constexpr int jsonRpcTimeoutMs = 2000;
    void pollJsonRpcStatus();

    // Debounce for backend connectivity warnings.
    juce::int64 lastBackendNotConnectedWarningMs = 0;

    // Apply-once overrides injected into the next /generate and /regenerate request.
    juce::var nextGenerateOverrides;
    juce::var nextRegenerateOverrides;

    // Take comping: snapshot of original per-track notes (keyed by track index).
    std::map<int, juce::ValueTree> takeCompSnapshots;
    bool masteringReferenceAnalysisPending = false;
    bool takeRenderPending = false;
    bool expansionResolvePending = false;
    bool suppressProjectMidiSync = false;
    bool suppressAutoLiveMixSwitch = false;
    bool pendingProjectMidiSync = false;
    bool pendingMidiSyncAfterLiveRecord = false;
    bool applyingGeneratedInstruments = false;
    bool pendingAudioRecordAfterCountIn = false;
    bool audioRecordStartedFromStopped = false;
    bool midiRecordStartedFromStopped = false;
    juce::int64 lastOscReconnectAttemptMs = 0;
    void scheduleProjectMidiSync();
    void flushPendingLiveRecordMidiSync();
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
    void transportLoopWrapped() override;
    
    //==============================================================================
    void startPythonServer();
    void stopPythonServer();
    void setupOSCConnection();
    void setupBottomPanel();
    void showToolWindow(int toolId);  // 1=Instruments, 2=FX, 3=Expansions, 4=Mixer, 5=Takes, 6=Controls, 7=Mastering
    void hideBottomPanel();

    // Returns true when OSC is connected. If Python is running but OSC isn't ready yet,
    // this updates the status bar (non-modal) instead of showing a misleading warning.
    bool ensureBackendConnected(const juce::String& actionLabel);

    static int parseTakeNumberFromId(const juce::String& takeId);
    int resolveTakeTrackIndex(const juce::String& trackName);
    int resolveTrackIndexForName(const juce::String& trackName);
    juce::File resolveTakeMidiFile(const juce::String& midiPath) const;
    bool projectHasMultiTakes() const;
    void syncTakeLanesForCurrentProject(const juce::String& explicitTakesJson = {}, bool autoOpenPanel = true);
    void syncTakesToggleChipState();
    void clearTakeLanePlayingBadges();
    bool applyTakeCompToProject(const juce::String& track, const juce::String& takeId, const juce::String& midiPath);
    void reloadCompedMidiIntoLiveMix(bool startPlaybackIfStopped);
    void handleTrackTakePillClicked(int trackIndex, int oneBasedTakeNumber);
    std::map<juce::String, juce::String> collectSelectedTakesForRender() const;
    void sendTakePreferenceRsiAsync(const juce::String& track, const juce::String& takeId, int rating);

    // Take audition: keep the main project MIDI intact and restore it after audition.
    juce::MidiFile auditionBackupMidi;
    bool hasAuditionBackupMidi = false;
    void applyGenreTheme(const juce::String& genreId);
    void refreshGenrePacksCatalog();
    void handleGenreMixChanged(const GenreMixRecipeSpec& recipe, bool active);
    void handleOrchestrateVocalOverdubRequested();
    void handleRepairGenerationRequested(const juce::String& diagnosticJson);
    void handleSaveProducerCritique(const ProducerFeedbackPayload& payload);
    void handleRepairHighlightedRequested(const ProducerFeedbackPayload& payload);
    void requestNeuralStemGeneration(const VisualizationPanel::NeuralStemUiRequest& req);
    bool addNeuralStemAudioTrack(const juce::String& role,
                                 const juce::File& audioFile,
                                 int startBar,
                                 double bpm,
                                 bool muteMatchingMidiTrack = false);
    void handleRefineStemRequested(int projectTrackIdx, int audioTrackId, int clipOrdinal);
    bool replaceNeuralStemAudioClipInPlace(int projectTrackIdx,
                                           int clipOrdinal,
                                           const juce::String& role,
                                           const juce::File& audioFile,
                                           int startBar,
                                           double bpm);
    static juce::String inferStemRoleFromTrackName(const juce::String& trackName);

    juce::StringArray muteMatchingMidiTracksForStemRole(const juce::String& role)
    {
        juce::StringArray mutedNames;
        const juce::String normRole = role.trim().toLowerCase();
        if (normRole.isEmpty())
            return mutedNames;
        auto& ps = appState.getProjectState();
        auto mixer = ps.getMixerNode();
        juce::Array<int> toMute;
        for (int i = 0; i < mixer.getNumChildren(); ++i)
        {
            const auto child = mixer.getChild(i);
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;
            if ((bool)child.getProperty(Project::IDs::mute, false))
                continue;
            const int trackIdx = (int)child.getProperty(Project::IDs::index, i);
            juce::String trackName = child.getProperty(Project::IDs::name).toString().trim();
            if (trackName.isEmpty())
                trackName = "Track " + juce::String(trackIdx + 1);
            juce::String instId = child.getProperty(Project::IDs::instrumentId).toString().trim();
            if (instId.isEmpty())
            {
                const int ch = child.hasProperty(Project::IDs::midiChannel) ? (int)child.getProperty(Project::IDs::midiChannel) : trackIdx;
                if (ch == 9) instId = "midi:drums";
                else if (child.hasProperty(Project::IDs::midiProgram))
                    instId = "gm_program:" + juce::String((int)child.getProperty(Project::IDs::midiProgram, 0));
            }
            if (mmg::AudioEngine::doesTrackMatchStemRole(trackName, instId, normRole))
            {
                toMute.add(trackIdx);
                mutedNames.add(trackName);
            }
        }
        if (!toMute.isEmpty())
        {
            juce::ScopedValueSetter<bool> syncGuard(suppressProjectMidiSync, true);
            juce::ScopedValueSetter<bool> autoLiveMixGuard(suppressAutoLiveMixSwitch, true);
            for (int idx : toMute)
                ps.setTrackMute(idx, true);
        }
        return mutedNames;
    }

    juce::String formatNeuralStemAddedStatus(const juce::String& roleTitle,
                                             int bar,
                                             const juce::StringArray& mutedNames,
                                             bool switchedToLiveMix = false) const
    {
        return formatNeuralStemAddedStatusText(roleTitle, bar, mutedNames, switchedToLiveMix);
    }

    void runDeferredNeuralStemBedRender(const VisualizationPanel::NeuralStemUiRequest& req,
                                        const juce::String& reqId,
                                        const juce::String& role,
                                        const juce::String& mode,
                                        int startBar,
                                        int bars,
                                        double bpm,
                                        const juce::File& stemsDir,
                                        const juce::File& bedFile)
    {
        if (!isNeuralStemGenerating)
            neuralStemPulseStartMs = juce::Time::getMillisecondCounterHiRes();
        isNeuralStemGenerating = true;
        const juce::String bedLabel = (mode == "drums_bass_only")
            ? " Drums+Bass bed..."
            : (mode == "rhythm_bed" ? " rhythm bed..." : " full-mix bed...");
        notifyNeuralStemStatus("Rendering Bar " + juce::String(startBar) + "-" + juce::String(startBar + bars - 1)
                               + bedLabel, AppColours::info, false);
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::Timer::callAfterDelay(30, [safeThis, req, reqId, role, mode, startBar, bars, bpm, stemsDir, bedFile]() {
            if (safeThis == nullptr) return;
            mmg::AudioEngine::ConditioningBedResult bedRes;
            const bool strictDrumsBassOnly = (mode == "drums_bass_only");
            const bool ok = safeThis->audioEngine.renderConditioningBedWav(
                bedFile, startBar, bars,
                mode == "rhythm_bed" ? role : juce::String(),
                &bedRes, 44100.0, 16, bpm,
                strictDrumsBassOnly);
            const bool usingBed = ok && bedRes.peakLinear >= 1e-3f;
            if (!usingBed)
            {
                bedFile.deleteFile();
                safeThis->notifyNeuralStemStatus(
                    (strictDrumsBassOnly ? "No Drums/Bass tracks for strict bed - generating " : "Rhythm bed render failed - generating ")
                    + formatNeuralStemRoleTitle(role) + " from prompt only",
                    AppColours::warning);
            }
            safeThis->dispatchNeuralStemRpc(req, reqId, role, mode, startBar, bpm, stemsDir, bedFile, usingBed);
        });
    }

    void applyAutoLevelGainToStemClip(int trackIdx, const juce::String& clipId)
    {
        if (trackIdx < 0 || clipId.isEmpty())
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId <= 0)
            return;
        mmg::AudioTrackEngine::DecodedClipView view;
        if (!audioEngine.getAudioTrackEngine().getClipDecodedView(audioTrackId, clipId, view)
            || view.buffer == nullptr || view.numSamples <= 0)
            return;
        const float autoGainDb = mmg::StemLoudnessAnalyzer::computeAutoLevelGainDb(*view.buffer, view.sampleRate);
        if (std::abs(autoGainDb) <= 0.05f)
            return;
        auto clipNode = ps.findAudioClipNode(clipId);
        if (clipNode.isValid())
            clipNode.setProperty(Project::IDs::gainDb, autoGainDb, nullptr);
        audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipId, autoGainDb);
    }

    static inline void ensureLocalStemServerReadyForGenerate(juce::Component::SafePointer<MainComponent> safeThis,
                                                             const juce::String& endpoint)
    {
        auto buildRpcJson = [](const juce::String& method, const juce::var& params, const juce::String& id) {
            return juce::JSON::toString(AgentBridgeClient::buildJsonRpcEnvelope(method, params, id), true);
        };

        juce::DynamicObject::Ptr statusParams = new juce::DynamicObject();
        statusParams->setProperty("schema_version", SCHEMA_VERSION);
        const auto statusResp = postNeuralStemRpcSync(
            endpoint, "stem_status_pre", buildRpcJson("stems/server_status", juce::var(statusParams.get()), "stem_status_pre"),
            4000, "stems/server_status");
        auto* statusObj = statusResp.result.getDynamicObject();
        if (!statusResp.ok || statusObj == nullptr)
            return;

        const juce::String state = statusObj->getProperty("state").toString().trim().toLowerCase();
        const bool localDetected = static_cast<bool>(statusObj->getProperty("local_install_detected"));
        const bool serverStale = statusObj->hasProperty("server_stale")
            && static_cast<bool>(statusObj->getProperty("server_stale"));
        if ((!serverStale && state != "stopped") || !localDetected)
            return;

        auto postStatus = [safeThis](const juce::String& msg) {
            juce::MessageManager::callAsync([safeThis, msg]() {
                if (safeThis != nullptr)
                {
                    if (!safeThis->isNeuralStemGenerating)
                        safeThis->neuralStemPulseStartMs = juce::Time::getMillisecondCounterHiRes();
                    safeThis->isNeuralStemGenerating = true;
                    safeThis->notifyNeuralStemStatus(msg, AppColours::info, false);
                }
            });
        };

        postStatus(serverStale
            ? "Recycling updated local GPU Stem Server (loading weights)..."
            : "Starting local GPU Stem Server (loading weights)...");

        juce::DynamicObject::Ptr startParams = new juce::DynamicObject();
        startParams->setProperty("schema_version", SCHEMA_VERSION);
        startParams->setProperty("preload", true);
        startParams->setProperty("wait_for_http_seconds", 5.0);
        (void)postNeuralStemRpcSync(
            endpoint, "stem_start_local", buildRpcJson("stems/start_local", juce::var(startParams.get()), "stem_start_local"),
            15000, "stems/start_local");

        const juce::int64 startMs = juce::Time::currentTimeMillis();
        constexpr juce::int64 kMaxWaitMs = 90000;
        juce::String lastMsg;
        int pollIdx = 0;

        while (juce::Time::currentTimeMillis() - startMs < kMaxWaitMs)
        {
            if (safeThis == nullptr)
                return;

            juce::Thread::sleep(500);
            if (safeThis == nullptr)
                return;

            const juce::String pollId = "stem_status_" + juce::String(++pollIdx);
            juce::DynamicObject::Ptr pollParams = new juce::DynamicObject();
            pollParams->setProperty("schema_version", SCHEMA_VERSION);
            const auto pollResp = postNeuralStemRpcSync(
                endpoint, pollId, buildRpcJson("stems/server_status", juce::var(pollParams.get()), pollId),
                4000, "stems/server_status");
            auto* pollObj = pollResp.result.getDynamicObject();
            if (!pollResp.ok || pollObj == nullptr)
                continue;

            const juce::String pollState = pollObj->getProperty("state").toString().trim().toLowerCase();
            const bool pollWarm = static_cast<bool>(pollObj->getProperty("warm"));
            const bool pollAvail = static_cast<bool>(pollObj->getProperty("available"));
            if (pollState == "ready" || pollState == "warm" || pollState == "offloaded"
                || pollState == "idle_cold" || pollWarm
                || (pollAvail && pollState != "starting" && pollState != "loading_weights")
                || pollState == "error" || pollState == "failed")
            {
                break;
            }

            const juce::String detail = pollObj->getProperty("detail").toString().trim();
            const int elapsedSec = static_cast<int>((juce::Time::currentTimeMillis() - startMs) / 1000);
            const juce::String progressMsg = detail.isNotEmpty()
                ? (detail + " (" + juce::String(elapsedSec) + "s)")
                : ("Starting local GPU Stem Server (" + juce::String(elapsedSec) + "s)...");
            if (progressMsg != lastMsg)
            {
                lastMsg = progressMsg;
                postStatus(progressMsg);
            }
        }
    }

    void dispatchNeuralStemRpc(const VisualizationPanel::NeuralStemUiRequest& req,
                               const juce::String& reqId,
                               const juce::String& role,
                               const juce::String& mode,
                               int startBar,
                               double bpm,
                               const juce::File& stemsDir,
                               const juce::File& bedFile,
                               bool usingBed)
    {
        const juce::String roleTitle = formatNeuralStemRoleTitle(role);
        const int replaceTrackIdx = req.replaceProjectTrackIndex;
        const int replaceClipOrd = req.replaceClipOrdinal;
        const juce::String suffix = usingBed
            ? (mode == "drums_bass_only"
                ? " (conditioned on Drums+Bass bed)..."
                : (mode == "rhythm_bed" ? " (conditioned on rhythm bed)..." : " (conditioned on full mix)..."))
            : "...";
        const juce::String generatingMsg = (replaceTrackIdx >= 0 ? "Refining Neural " : "Generating Neural ")
            + roleTitle + " stem" + suffix;
        if (!isNeuralStemGenerating)
            neuralStemPulseStartMs = juce::Time::getMillisecondCounterHiRes();
        isNeuralStemGenerating = true;
        notifyNeuralStemStatus(generatingMsg, AppColours::info, false);

        const juce::String endpoint = promptPanel ? promptPanel->getRsiBridgeClient().getEndpointUrl() : juce::String("http://127.0.0.1:8765");
        auto isAutoOrEmptyGenre = [](const juce::String& g) {
            const auto t = g.trim();
            return t.isEmpty()
                || t.equalsIgnoreCase("auto")
                || t.equalsIgnoreCase("auto-detect")
                || t.equalsIgnoreCase("auto_detect");
        };
        juce::String genre = !isAutoOrEmptyGenre(currentSongGenre)
            ? currentSongGenre.trim()
            : (!isAutoOrEmptyGenre(currentGenre) ? currentGenre.trim() : juce::String());
        if (isAutoOrEmptyGenre(genre))
        {
            const juce::String promptLower = (currentSongPrompt + " " + req.prompt).toLowerCase();
            if (promptLower.contains("symphon")
                || promptLower.contains("orchestr")
                || promptLower.contains("cinematic")
                || promptLower.contains("french horn")
                || promptLower.contains("timpani")
                || promptLower.contains("cello"))
            {
                genre = "cinematic";
            }
            else
            {
                genre = currentSongGenre.isNotEmpty() ? currentSongGenre : currentGenre;
            }
        }
        const juce::String payload = buildNeuralStemRpcPayload(req, reqId, genre, bpm, currentSongKey,
                                                               usingBed ? bedFile : juce::File(),
                                                               stemsDir, usingBed);
        const bool muteMatching = req.muteMatchingMidiTrack;

        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::Thread::launch([safeThis, endpoint, reqId, payload, role, startBar, bpm, bedFile, muteMatching, replaceTrackIdx, replaceClipOrd, generatingMsg]() {
            ensureLocalStemServerReadyForGenerate(safeThis, endpoint);
            if (safeThis == nullptr)
                return;
            juce::MessageManager::callAsync([safeThis, generatingMsg]() {
                if (safeThis != nullptr)
                    safeThis->notifyNeuralStemStatus(generatingMsg, AppColours::info, false);
            });
            const auto resp = postNeuralStemRpcSync(endpoint, reqId, payload, 360000);
            juce::MessageManager::callAsync([safeThis, resp, role, startBar, bpm, bedFile, muteMatching, replaceTrackIdx, replaceClipOrd]() {
                if (bedFile != juce::File())
                    bedFile.deleteFile();
                if (safeThis == nullptr)
                    return;
                safeThis->isNeuralStemGenerating = false;
                if (!safeThis->statusBarRightBounds.isEmpty())
                    safeThis->repaint(safeThis->statusBarRightBounds);
                else
                    safeThis->repaint();
                if (safeThis->visualizationPanel != nullptr)
                    safeThis->visualizationPanel->refreshRecentFiles();
                auto* resObj = resp.result.getDynamicObject();
                const juce::String audioPath = (resp.ok && resObj != nullptr && (bool)resObj->getProperty("ok"))
                    ? resObj->getProperty("audio_path").toString()
                    : juce::String();
                bool applied = false;
                if (audioPath.isNotEmpty())
                {
                    if (replaceTrackIdx >= 0)
                        applied = safeThis->replaceNeuralStemAudioClipInPlace(replaceTrackIdx, replaceClipOrd, role, juce::File(audioPath), startBar, bpm);
                    else
                        applied = safeThis->addNeuralStemAudioTrack(role, juce::File(audioPath), startBar, bpm, muteMatching);
                }
                if (!applied)
                    safeThis->notifyNeuralStemStatus(formatNeuralStemFailure(resp), AppColours::warning);
            });
        });
    }

    void notifyNeuralStemStatus(const juce::String& msg, juce::Colour colour, bool showInChat = true)
    {
        currentStatus = msg;
        if (transportBar != nullptr)
            transportBar->showTransientStatus(msg, colour);
        if (showInChat && promptPanel != nullptr)
            promptPanel->showStatusNotice("Neural Stems", msg);
        repaint();
    }

    static inline juce::String formatNeuralStemRoleTitle(const juce::String& role)
    {
        juce::String cleaned = role.trim().replaceCharacter('_', ' ');
        if (cleaned.isEmpty())
            return "Lead";
        juce::String out;
        bool capNext = true;
        for (int i = 0; i < cleaned.length(); ++i)
        {
            const auto ch = cleaned[i];
            if (juce::CharacterFunctions::isWhitespace(ch))
            {
                out += ' ';
                capNext = true;
            }
            else
            {
                out += capNext ? juce::CharacterFunctions::toUpperCase(ch) : juce::CharacterFunctions::toLowerCase(ch);
                capNext = false;
            }
        }
        return out.trim();
    }

    static inline AgentBridgeClient::RpcResponse postNeuralStemRpcSync(const juce::String& endpointUrl,
                                                                       const juce::String& reqId,
                                                                       const juce::String& payloadJson,
                                                                       int timeoutMs = 360000,
                                                                       const juce::String& method = "stems/generate")
    {
        AgentBridgeClient::RpcResponse resp;
        resp.method = method;
        resp.requestId = reqId;
        juce::URL url = juce::URL(endpointUrl).withPOSTData(payloadJson);
        int statusCode = 0;
        auto opts = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                        .withExtraHeaders("Content-Type: application/json\r\n")
                        .withConnectionTimeoutMs(timeoutMs)
                        .withStatusCode(&statusCode);
        if (auto stream = url.createInputStream(opts))
        {
            resp = AgentBridgeClient::RpcResponse::fromJsonString(method, reqId, stream->readEntireStreamAsString());
            if (statusCode >= 400 && resp.ok)
            {
                resp.ok = false;
                resp.errorCode = statusCode;
                resp.errorMessage = "HTTP status " + juce::String(statusCode);
            }
        }
        else
        {
            resp.ok = false;
            resp.errorCode = -32001;
            resp.errorMessage = "Unable to connect to JSON-RPC bridge";
        }
        return resp;
    }
    void dispatchTargetedSectionRegenerate(int startBar,
                                           int endBar,
                                           const juce::StringArray& tracks,
                                           const juce::String& critiquePromptOverride,
                                           const juce::StringArray& sectionNames = {});
    void revertLastRegeneration();
    void setPlaybackMixMode(bool preferLiveMix,
                            const juce::String& statusOverride = {},
                            bool allowSafetyRamp = false);
    void syncPlaybackModeAndSafetyRamp(bool allowSafetyRamp);
    void startMasterWavSafetyRamp();
    void tickMasterWavSafetyRamp();
    void syncPromptPanelContextForSynthesis();
    void persistDurationPresetToProjectState();
    void restoreDurationPresetFromProjectState();
    std::vector<CritiqueSectionSpec> extractSongSectionsForCritique(const GenerationResult* result = nullptr) const;

    // Slice 7.5: Active targeted /regenerate context for Arranger overlay & Agent Rail confirmation
    bool pendingTargetedRegen = false;
    int pendingRegenStartBar = 0; // 0-based inclusive
    int pendingRegenEndBar = 4;   // 0-based exclusive
    juce::StringArray pendingRegenTracks;
    juce::StringArray pendingRegenSections;

    // Slice 21.3: Pre-regeneration snapshot for 1-click Revert on Regeneration Complete card
    struct PreRegenSnapshot
    {
        bool valid = false;
        juce::File prevMidiFile;
        juce::File prevAudioFile;
        int prevBpm = 0;
        juce::String prevGenre;
        juce::String prevKey;
        juce::String prevMode;
        juce::String prevPrompt;
        bool prevPreferLiveMix = false;
    };
    PreRegenSnapshot preRegenSnapshot;

    // Slice 7 / 22.2 playback mode sync & smooth Master WAV gain-safety ramp state
    bool lastMasterWavPlaybackMode = false;
    bool lastSyncedCanToggle = false;
    bool playbackModeSyncedOnce = false;
    bool masterWavSafetyRampActive = false;
    bool suppressMasterWavSafetyRamp = false;
    float masterWavSafetyRampStartGain = 0.25f;
    float masterWavSafetyRampTargetGain = 1.0f;
    float masterWavSafetyRampLastGain = 1.0f;
    juce::int64 masterWavSafetyRampStartMs = 0;

    juce::String findLatestRecordedAudioWavPath() const;
    void applyAnalysisResult(const AnalyzeResult& result);
    void scanLocalExpansions();  // Scan local expansion packs and populate instruments
    void drawPlaceholder(juce::Graphics& g, juce::Rectangle<int> area, 
                        const juce::String& label, juce::Colour colour);

    // ControlsPanel::Listener
    void controlsApplyGlobalRequested(const juce::var& overrides) override;
    void controlsClearGlobalRequested(const juce::StringArray& keys) override;
    void controlsApplyNextRequestRequested(const juce::var& overrides, ControlsPanel::NextScope scope) override;
    void controlsClearNextRequestRequested() override;
    
    //==============================================================================
    // MasteringSuitePanel::Listener
    void masteringSettingsChanged(MasteringSuitePanel* panel) override;
    void applyMasteringRequested(const juce::String& processorType, const juce::var& settings) override;
    void analyzeReferenceRequested(const juce::File& file) override;
    void separateStemsRequested(const juce::File& file) override;

    void updateControlsNextOverridesUi();
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};
