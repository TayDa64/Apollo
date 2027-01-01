/*
  ==============================================================================

    VisualizationPanel.h
    
    Tabbed panel containing Piano Roll, Waveform, Spectrum, and Recent Files views.
    Phase 6: Piano Roll Visualization
    Phase 7: Waveform & Spectrum Visualization

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Visualization/PianoRollComponent.h"
#include "Visualization/MpcPadDeckComponent.h"
#include "Visualization/WaveformComponent.h"
#include "Visualization/SpectrumComponent.h"
#include "Visualization/GenreTheme.h"
#include "TrackList/ArrangementView.h"
#include "Agent/AgentTypes.h"
#include "RecentFilesPanel.h"
#include "ApolloSynthInspector.h"
#include "GrandInstrumentDesignerComponent.h"
#include "AudioStemInspector.h"
#include "TrackDeviceStrip.h"
#include "FloatingToolWindow.h"
#include "Browser/StudioBrowserComponent.h"
#include "../Application/AppState.h"
#include "../Audio/AudioEngine.h"
#include "../Audio/StemLoudnessAnalyzer.h"
#include "../Audio/ExpansionInstrumentLoader.h"

//==============================================================================
/**
    Tabbed container for visualization components.
    
    Tabs:
    - Piano Roll: MIDI note visualization
    - Waveform: Real-time audio waveform
    - Spectrum: FFT frequency analyzer
    - Recent Files: List of generated files
*/
class VisualizationPanel : public juce::Component,
                           public RecentFilesPanel::Listener,
                           public PianoRollComponent::Listener,
                           public MpcPadDeckComponent::Listener,
                           public UI::ArrangementView::Listener,
                           private juce::ValueTree::Listener,
                           private juce::Timer,
                           private mmg::AudioEngine::Listener,
                           private mmg::AudioEngine::VisualizationListener
{
public:
    //==============================================================================
    VisualizationPanel(AppState& state, mmg::AudioEngine& engine);
    ~VisualizationPanel() override;

    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    
    //==============================================================================
    /** Load MIDI file into piano roll */
    void loadMidiFile(const juce::File& midiFile);
    
    /** Set output directory for recent files panel */
    void setOutputDirectory(const juce::File& directory);
    
    /** Refresh recent files list */
    void refreshRecentFiles();

    /** Direct access to the Studio Workspace Files panel. */
    RecentFilesPanel* getRecentFilesPanel() { return recentFiles.get(); }
    const RecentFilesPanel* getRecentFilesPanel() const { return recentFiles.get(); }

    /** Direct access to the MPC 16-Pad Deck (Slice 17B integration & headless verification). */
    MpcPadDeckComponent* getMpcPadDeck() { return mpcPadDeck.get(); }
    const MpcPadDeckComponent* getMpcPadDeck() const { return mpcPadDeck.get(); }

    /** Direct access to ArrangementView (Slice 18B headless verification). */
    UI::ArrangementView* getArrangementView() { return arrangementView.get(); }
    const UI::ArrangementView* getArrangementView() const { return arrangementView.get(); }
    UI::ArrangementView* getArrangementViewForTest() const noexcept { return arrangementView.get(); }

    /** Slice 18B: Bidirectional MIDI/Sample Pad Record & Overdub arming state for Transport Rec routing. */
    bool isMidiRecordOrOverdubArmed() const noexcept;
    void setMidiRecordOverdubState(bool rec, bool ovr);
    
    /** Switch to a specific tab (0=Piano Roll, 1=Waveform, 2=Spectrum, 3=Files) */
    void showTab(int index);
    
    /** Set BPM for piano roll grid */
    void setBPM(int bpm);
    
    /** Set genre for themed visualizations */
    void setGenre(const juce::String& genre);

    /** Display the latest generation result summary above the active visualization. */
    void setGenerationResultSummary(const juce::String& playbackMode,
                                    const juce::String& fileName,
                                    const juce::String& renderer,
                                    const juce::String& stage,
                                    const juce::String& diagnosticLine);
    void clearGenerationResultSummary();
    
    /** Set/clear loop region on piano roll */
    void setLoopRegion(double startSeconds, double endSeconds);
    void clearLoopRegion();
    
    /** Set available instruments for track selection and MPC pad assignment. */
    void setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory)
    {
        if (arrangementView)
            arrangementView->setAvailableInstruments(byCategory);
        if (mpcPadDeck)
            mpcPadDeck->setAvailableInstruments(byCategory);
    }

    /** Set additional/manual catalog instruments for track dropdowns and MPC pad assignment. */
    void setAdditionalInstrumentMenuItems(const std::vector<UI::InstrumentMenuItem>& items)
    {
        if (arrangementView)
            arrangementView->setAdditionalInstrumentMenuItems(items);
        if (mpcPadDeck)
            mpcPadDeck->setAdditionalInstrumentMenuItems(items);
    }

    /** Set scanned VST3 plugins for track header dropdown submenus. */
    void setInstalledVst3Plugins(const std::vector<std::pair<juce::String, juce::String>>& plugins)
    {
        if (arrangementView)
            arrangementView->setInstalledVst3Plugins(plugins);
    }

    /** Route QWERTY key presses to the MPC 16-Pad Deck (Piano Roll, Arrange sample track, or armed MIDI rec). */
    bool handlePadKeyPressed(const juce::KeyPress& key);

    /** Release any held QWERTY pad keys on keyboard state change (e.g., on Arrange tab). */
    void handlePadKeyStateChanged();

    /** Reload persisted MPC pad assignments after loading/creating a project. */
    void refreshMpcPadsFromProjectState();

    /** Slice 10D-2: Apollo Studio Synth Inspector access & sync. */
    UI::ApolloSynthInspector* getSynthInspector() { return synthInspector.get(); }
    const UI::ApolloSynthInspector* getSynthInspector() const { return synthInspector.get(); }
    void refreshSynthInspectorFromProjectState();
    void openSynthInspectorForTrack(int trackIndex);
    void setSynthInspectorPoppedOut(bool shouldPopOut);
    bool isSynthInspectorPoppedOut() const noexcept { return synthInspector != nullptr && synthInspector->isPoppedOut(); }
    bool hasSynthInspectorPopOutWindow() const noexcept { return synthInspectorPopOutWindow != nullptr; }
    UI::ApolloSynthInspector* getSynthInspectorForTest() { return synthInspector.get(); }
    UI::GrandInstrumentDesignerComponent* getHybridDesignerForTest() { return hybridDesigner.get(); }
    void openGrandInstrumentDesignerForTrack(int trackIndex, const juce::String& initialPatchId = {});
    void closeGrandInstrumentDesigner();
    bool isDefaultSynthGroupVisible() const noexcept { return defaultSynthGroup.isVisible(); }
    void setSynthInspectorPoppedOutForTest(bool shouldPopOut) { setSynthInspectorPoppedOut(shouldPopOut); }
    void simulateSynthPopOutWindowClosedForTest();
    bool isSynthAuditionActiveForTest() const noexcept;

    /** Slice 16A/16.1/16.2: First-class Audio & Neural Stem Inspector + Pop-Out Stem Studio access & headless helpers. */
    UI::AudioStemInspector* getAudioStemInspector() { return audioStemInspector.get(); }
    const UI::AudioStemInspector* getAudioStemInspector() const { return audioStemInspector.get(); }
    bool isAudioStemInspectorVisible() const noexcept { return audioStemInspector != nullptr && audioStemInspector->isVisible(); }
    void refreshAudioStemInspectorFromProjectState();
    void setStemStudioPoppedOut(bool shouldPopOut);
    bool isStemStudioPoppedOut() const noexcept { return audioStemInspector != nullptr && audioStemInspector->isPoppedOut(); }
    UI::StemStudioPopOutContent* getStemStudioPopOutContent() { return stemStudioPopOutContent.get(); }
    const UI::StemStudioPopOutContent* getStemStudioPopOutContent() const { return stemStudioPopOutContent.get(); }
    void closeStemStudioPopOutForTest();
    bool isStemAuditionActive() const noexcept { return stemAuditionSnapshot.active; }
    void stopStemAuditionIfActive();
    void stopSynthAuditionIfActive();
    /** Slice 21.2: Notify host (MainComponent) when 1-click Loop Stem changes the transport loop region. */
    std::function<void(double startSeconds, double endSeconds, bool enabled)> onStemTransportLoopRegionChanged;
    /** Slice 22: Forward AudioStemInspector 1-click Agentic Refine request to MainComponent. */
    std::function<void(int projectTrackIdx, int audioTrackId, int clipOrdinal)> onRefineStemRequested;
    void syncAudioStemTransportLoopState();
    PianoRollComponent* getPianoRollComponent() { return pianoRoll.get(); }
    const PianoRollComponent* getPianoRollComponent() const { return pianoRoll.get(); }
    void selectTrackForTest(int trackIndex) { arrangementTrackSelected(trackIndex); }
    void selectPianoRollTrackForTest(int trackIndex) { if (pianoRoll != nullptr) pianoRoll->soloTrack(trackIndex); pianoRollSoloTrackChanged(trackIndex); }
    void requestTrackPianoRollForTest(int trackIndex) { arrangementTrackPianoRollRequested(trackIndex); }

    /** Slice 16B: Ableton Live 13-inspired Track Device Strip (inline FX rack + bus pivot). */
    UI::TrackDeviceStrip* getTrackDeviceStrip() { return trackDeviceStrip.get(); }
    const UI::TrackDeviceStrip* getTrackDeviceStrip() const { return trackDeviceStrip.get(); }
    bool isTrackDeviceStripVisible() const noexcept { return trackDeviceStrip != nullptr && trackDeviceStrip->isVisible(); }
    void refreshTrackDeviceStripFromProjectState();
    void setExternalFxDrawerOpen(bool open);
    int getSynthInspectorRefreshCountForTest() const noexcept { return synthInspectorRefreshCountForTest; }
    void resetSynthInspectorRefreshCountForTest() noexcept { synthInspectorRefreshCountForTest = 0; }
    int getTrackDeviceStripRefreshCountForTest() const noexcept { return trackDeviceStripRefreshCountForTest; }
    void resetTrackDeviceStripRefreshCountForTest() noexcept { trackDeviceStripRefreshCountForTest = 0; }
    std::function<void(const juce::String& busKey, const FXChainData& chain)> onDeviceStripFxChainChanged;
    std::function<void(const juce::String& busKey)> onDeviceStripOpenFullFxDrawerRequested;

    /** Currently selected track index in ArrangementView. */
    int getSelectedTrackIndex() const
    {
        return arrangementView ? arrangementView->getSelectedTrackIndex() : selectedTrackIndex;
    }

    /** Delete the currently selected Audio Clip in ArrangementView (if any). */
    bool deleteSelectedAudioClip()
    {
        return arrangementView ? arrangementView->deleteSelectedAudioClip() : false;
    }

    /** Refresh ArrangementView layout & waveform clips after recording or project changes. */
    void refreshArrangementView()
    {
        if (arrangementView)
            arrangementView->repaint();
    }

    /** Slice 7 (#7a): Dim/tint track faders in Master WAV mode & restore brightness in Live Mix mode. */
    void setMasterWavPlaybackMode(bool isMasterWav);
    bool isMasterWavPlaybackMode() const;
    int getMixModeButtonWidth() const;
    std::function<void(bool isLiveMix)> onPlaybackModeToggled;
    std::function<void()> onMidiRecordDisarmed;
    std::function<void(int trackIndex, int oneBasedTakeNumber)> onTrackTakePillClicked;
    std::function<void(int trackIndex)> onTrackOpenPluginEditorRequested;

    /** Slice 9.1: Compact Takes drawer toggle chip (visible ONLY when current song has takes). */
    void setTakesToggleAvailable(bool hasTakes, bool isOpen);
    bool isTakesToggleAvailable() const noexcept { return takesToggleAvailable; }
    bool isTakesToggleActive() const noexcept { return takesToggleOpen; }
    bool isTakesToggleVisible() const { return takesToggleButton.isVisible(); }
    void refreshTrackTakeBadges();
    std::function<void()> onToggleTakeLanesRequested;

    /** Slice 12/15/17C: Compact + Stem Arrange trigger & lightweight bar-aligned stem request dialog. */
    struct NeuralStemUiRequest
    {
        juce::String role;
        juce::String prompt;
        int startBar = 1;
        int durationBars = 8;
        juce::String conditioningMode = "rhythm_bed"; // "drums_bass_only" | "rhythm_bed" | "full_mix" | "prompt_only"
        bool muteMatchingMidiTrack = true;
        double conditioningMixLevel = -1.0;           // < 0 => auto-resolve from role + conditioningMode
        double guidanceScale = -1.0;                  // < 0 => auto-resolve from role + conditioningMode
        juce::String bedFollowPreset = "balanced";    // "balanced" | "independent" | "tight"
        int replaceProjectTrackIndex = -1;            // >= 0 => replace existing stem clip in-place
        int replaceClipOrdinal = -1;                  // clip ordinal on replaceProjectTrackIndex
        int seed = 0;                                 // 0 => fresh random seed; > 0 => explicit seed
    };
    struct StemRoleDefaults
    {
        juce::String conditioningMode = "prompt_only";
        juce::String bedFollowPreset = "balanced";
        double conditioningMixLevel = 0.0;
        double guidanceScale = 10.0;
    };
    struct StemConditionedParams
    {
        juce::String bedFollowPreset = "balanced";
        double conditioningMixLevel = 0.25;
        double guidanceScale = 13.5;
    };
    std::function<void(const NeuralStemUiRequest&)> onGenerateNeuralStemRequested;
    std::function<void()> onOpenStemSetupRequested;
    bool isGenerateStemButtonVisible() const noexcept { return generateStemButton.isVisible(); }
    void triggerGenerateNeuralStemForTest(const NeuralStemUiRequest& req);
    juce::String describeStemBed(const juce::String& role, const juce::String& conditioningMode) const;
    juce::String describeStemConditioningGuidance(const juce::String& role,
                                                  const juce::String& conditioningMode,
                                                  const juce::String& bedFollowPreset = "balanced") const;
    juce::StringArray getMatchingMidiTrackNamesForRole(const juce::String& role) const;
    bool hasMatchingMidiTrackForRole(const juce::String& role) const;
    bool hasPureRhythmSectionTracks() const;
    static juce::String defaultPromptForStemRole(const juce::String& role, const juce::String& genre = {});
    static bool isMelodicTimbralStemRole(const juce::String& role) noexcept;
    static StemConditionedParams resolveConditionedStemParamsForRole(
        const juce::String& role,
        const juce::String& bedFollowPreset = "balanced",
        const juce::String& conditioningMode = "drums_bass_only");
    static StemRoleDefaults resolveDefaultStemSettingsForRole(const juce::String& role,
                                                              const juce::String& bedFollowPreset = "balanced",
                                                              bool hasPureRhythmTracks = true);

    /** Slice 7 (#6): Render glowing section & track highlights on the Arranger timeline. */
    void setHighlightedSections(const juce::StringArray& sectionNames,
                                const std::vector<std::pair<int, int>>& barRanges,
                                const juce::StringArray& trackRoles);
    void clearHighlightedSections();
    bool hasHighlightedSections() const;
    const juce::StringArray& getHighlightedSectionNames() const;
    const std::vector<std::pair<int, int>>& getHighlightedBarRanges() const;
    const juce::StringArray& getHighlightedTrackRoles() const;

    /** Slice 7 Round-2: Pass real song sections to Arranger ruler & inspect per-track highlight bounds. */
    void setSongSections(const std::vector<CritiqueSectionSpec>& sections);
    const std::vector<CritiqueSectionSpec>& getSongSections() const;
    juce::Array<int> getHighlightedTrackIndices() const;
    std::vector<juce::Rectangle<int>> getHighlightedTrackLaneBounds() const;

    /** Slice 7.5: Exact highlight paint rects & live targeted /regenerate + post-repair overlays. */
    std::vector<juce::Rectangle<float>> getPaintedHighlightRects() const;
    std::vector<juce::Rectangle<float>> getRegeneratingHighlightRects() const;
    std::vector<juce::Rectangle<float>> getRepairedHighlightRects() const;
    void setRegeneratingHighlight(int startBar, int endBar, const juce::StringArray& tracks, bool active);
    void clearRegeneratingHighlight();
    bool isRegeneratingHighlightActive() const;
    juce::String getRegeneratingBannerText() const;
    void setRepairedHighlight(int startBar,
                              int endBar,
                              const juce::StringArray& tracks,
                              const juce::String& badgeText = {});
    void clearRepairedHighlight();
    bool isRepairedHighlightActive() const;
    juce::String getRepairedBannerText() const;
    int getSelectionStartBar() const;
    int getSelectionEndBar() const;
    bool hasCustomSelectionRange() const;
    int getEstimatedSongBars() const;
    juce::Rectangle<int> getTrackLaneScreenBounds(int trackIndex) const;

    /** Access the Spectrum / Tonal Balance suite component for pop-out floating window docking. */
    SpectrumComponent* getSpectrumComponent() { return spectrum.get(); }
    void setSpectrumPoppedOut(bool poppedOut);
    bool isSpectrumPoppedOut() const { return spectrumPoppedOut; }

    /** Access the lazy Studio Browser component for pop-out floating window docking & info updates. */
    StudioBrowserComponent* getStudioBrowserComponent() { return studioBrowser.get(); }
    StudioBrowserComponent* getStudioBrowser() { return studioBrowser.get(); }
    const StudioBrowserComponent* getStudioBrowser() const { return studioBrowser.get(); }
    void setBrowserPoppedOut(bool poppedOut);
    bool isBrowserPoppedOut() const { return browserPoppedOut; }
    void showBrowserTab() { showTab(5); }
    /** Slice 22.1: Validate URL, focus Studio Browser (docked tab or popped-out window), switch to Web mode, and open in a new tab. */
    bool openUrlInBrowserTab(const juce::String& url, const juce::String& title = {});
    int getCurrentTab() const noexcept { return currentTab; }

    /** Open the MPC Live Sampler YouTube/URL tab and prefill it with the given browser URL or selection. */
    bool sendSelectionToSampler(const StudioBrowserComponent::SamplerCaptureSelection& sel);
    bool sendUrlToSampler(const juce::String& url);
    
    //==============================================================================
    // Forward listener interface
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void fileSelected(const juce::File& file) = 0;
        virtual void analyzeFileRequested(const juce::File& file) { juce::ignoreUnused(file); }
        virtual void importAudioToTrackRequested(const juce::File& audioFile,
                                                 bool atPlayhead,
                                                 bool copyToImports)
        {
            juce::ignoreUnused(audioFile, atPlayhead, copyToImports);
        }
        virtual void loadAudioAsMasterReferenceRequested(const juce::File& audioFile)
        {
            juce::ignoreUnused(audioFile);
        }
        virtual void regenerateRequested(int startBar, int endBar, const juce::StringArray& tracks) { juce::ignoreUnused(startBar, endBar, tracks); }
        virtual void trackInstrumentSelected(int trackIndex, const juce::String& instrumentId) { juce::ignoreUnused(trackIndex, instrumentId); }
        virtual void trackLoadSF2Requested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackLoadSFZRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackOpenFxChainRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void spectrumPopOutRequested() {}
        virtual void browserPopOutRequested() {}
        virtual void browserAnalyzeUrlRequested(const juce::String& url) { juce::ignoreUnused(url); }
        virtual void browserAttachUrlChanged(bool attached, const juce::String& url)
        {
            juce::ignoreUnused(attached, url);
        }
        virtual void browserAskAgentRequested(const juce::String& url, const juce::String& note)
        {
            juce::ignoreUnused(url, note);
        }
        virtual void browserSendToSamplerRequested(const juce::String& url) { juce::ignoreUnused(url); }
        virtual void statusMessageRequested(const juce::String& message, bool isError)
        {
            juce::ignoreUnused(message, isError);
        }
        virtual void midiRecordDisarmed() {}
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

private:
    //==============================================================================
    // RecentFilesPanel::Listener
    void fileSelected(const juce::File& file) override;
    void analyzeFileRequested(const juce::File& file) override;
    void importAudioToTrackRequested(const juce::File& audioFile,
                                     bool atPlayhead,
                                     bool copyToImports) override;
    void loadAudioAsMasterReferenceRequested(const juce::File& audioFile) override;
    void chopAudioFileToPadsRequested(const juce::File& audioFile,
                                      int chopModeId,
                                      bool openChopEditor) override;
    
    // PianoRollComponent::Listener
    void pianoRollNoteHovered(const MidiNoteEvent* note) override;
    void pianoRollSeekRequested(double positionSeconds) override;
    void pianoRollSoloTrackChanged(int soloedTrack) override;
    void pianoRollPadDeckToggled(bool visible) override;

    // MpcPadDeckComponent::Listener
    void mpcPadNoteRecorded(int midiNote, int velocity) override;
    void mpcPadHeldNoteCommitted(int midiNote,
                                 int velocity,
                                 double startBeats,
                                 double lengthBeats,
                                 bool advanceStoppedPlayhead) override;
    void mpcPadLiveHoldPreviewsChanged(const std::vector<MpcPadDeckComponent::LiveRecordedHoldPreview>& previews) override;
    double mpcPadRequestStepRecordAnchorBeat() override;
    double mpcPadRequestGridStepBeats() override;
    void mpcChopsAppliedToTrack(const juce::String& sampleName, bool createNewSampleTrack) override;
    int mpcPrepareTrackForChopApply(const juce::String& sampleName, bool createNewSampleTrack) override;
    void mpcPadRecordOverdubStateChanged(int projectTrackIndex, bool rec, bool ovr) override;
    void mpcPadNotesBatchRecorded(const std::vector<mmg::MpcRecordedNoteEvent>& events,
                                  bool startNewTransaction) override;
    void mpcQuantizeTrackRequested(mmg::MpcNoteRepeatDivision division, double swingPercent) override;
    void mpcPadStatusMessage(const juce::String& message) override;
    
    // ArrangementView::Listener
    void arrangementTrackSelected(int trackIndex) override;
    void arrangementTrackPianoRollRequested(int trackIndex) override;
    void arrangementMidiClipPianoRollRequested(int trackIndex, double startBeats, double endBeats) override;
    void arrangementRegenerateRequested(int startBar, int endBar, const juce::StringArray& tracks) override;
    void arrangementTrackInstrumentSelected(int trackIndex, const juce::String& instrumentId) override;
    void arrangementTrackLoadSF2Requested(int trackIndex) override;
    void arrangementTrackLoadSFZRequested(int trackIndex) override;
    void arrangementTrackOpenFxChainRequested(int trackIndex) override;
    void arrangementMidiTrackRecordArmChanged(int trackIndex, bool armed) override;
    void arrangementTrackOverdubChanged(int trackIndex, bool overdub) override;
    void arrangementStatusMessage(const juce::String& message, bool isError) override;
    
    // AudioEngine::Listener (Akai MPC hardware workspace controls & transport audition sync)
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
    void mpcHardwareActionReceived(mmg::MpcHardwareAction action, int value, bool isPressed) override;

    // juce::ValueTree::Listener (sync ProjectState synthMacro* and audio stem changes -> AudioEngine & Inspectors)
    void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved) override;
    void valueTreeChildOrderChanged(juce::ValueTree&, int, int) override {}
    void valueTreeParentChanged(juce::ValueTree&) override {}

    // juce::Timer (live meters & playhead feed for AudioStemInspector when visible)
    void timerCallback() override;

    // AudioEngine::VisualizationListener (called from audio thread)
    void audioSamplesReady(const float* leftSamples, 
                           const float* rightSamples, 
                           int numSamples) override;
    
    //==============================================================================
    AppState& appState;
    mmg::AudioEngine& audioEngine;
    juce::ListenerList<Listener> listeners;
    
    // Theme manager for smooth transitions
    GenreThemeManager themeManager;
    
    // Tab buttons
    juce::TextButton arrangeTab { "Arrange" };
    juce::TextButton pianoRollTab { "Piano Roll" };
    juce::TextButton waveformTab { "Waveform" };
    juce::TextButton spectrumTab { "Spectrum" };
    juce::TextButton recentFilesTab { "Files" };
    juce::TextButton browserTab { "Browser" };

    // Slice 9.1: Compact Takes drawer toggle chip (visible ONLY when song has takes)
    juce::TextButton takesToggleButton { "Takes" };
    bool takesToggleAvailable = false;
    bool takesToggleOpen = false;
    void updateTakesToggleButtonStyle();

    // Slice 12: Compact + Stem Arrange trigger button & lightweight non-blocking request dialog
    juce::TextButton generateStemButton { "+ Stem" };
    std::unique_ptr<juce::DialogWindow> neuralStemDialogWindow;
    void openNeuralStemRequestDialog();
    void dismissNeuralStemRequestDialog();
    
    // Content panels
    std::unique_ptr<UI::ArrangementView> arrangementView;
    std::unique_ptr<PianoRollComponent> pianoRoll;
    std::unique_ptr<MpcPadDeckComponent> mpcPadDeck;
    bool mpcPadDeckVisible = false;
    std::unique_ptr<WaveformComponent> waveform;
    std::unique_ptr<SpectrumComponent> spectrum;
    bool spectrumPoppedOut = false;
    juce::Label spectrumPoppedOutLabel { {}, "Spectrum / Tonal Balance is open in a floating window.\nClose the floating window or click Dock to return it here." };
    std::unique_ptr<RecentFilesPanel> recentFiles;
    std::unique_ptr<StudioBrowserComponent> studioBrowser;
    bool browserPoppedOut = false;
    juce::Label browserPoppedOutLabel { {}, "Studio Browser is open in a floating window.\nClose the floating window or click Dock to return it here." };
    
    // Track info label (shows hovered note info or visualization mode)
    juce::Label infoLabel;

    struct GenerationResultSummary
    {
        juce::String playbackMode;
        juce::String fileName;
        juce::String renderer;
        juce::String stage;
        juce::String diagnosticLine;
    };

    GenerationResultSummary generationResultSummary;
    bool hasGenerationResultSummary = false;
    void paintGenerationResultSummary(juce::Graphics& g, juce::Rectangle<int> bounds) const;

    // Default Synth ("Default (Sine)") controls
    juce::GroupComponent defaultSynthGroup;
    juce::Label defaultSynthTitle;
    juce::ComboBox defaultSynthWaveform;
    juce::Label defaultSynthWaveformLabel;
    juce::Slider defaultSynthAttack;
    juce::Label defaultSynthAttackLabel;
    juce::Slider defaultSynthRelease;
    juce::Label defaultSynthReleaseLabel;
    juce::Slider defaultSynthCutoff;
    juce::Label defaultSynthCutoffLabel;
    juce::Slider defaultSynthLfoRate;
    juce::Label defaultSynthLfoRateLabel;
    juce::Slider defaultSynthLfoDepth;
    juce::Label defaultSynthLfoDepthLabel;

    int selectedTrackIndex = 0;
    juce::Array<juce::String> trackInstrumentIds;
    void updateDefaultSynthControlsVisibility();
    void syncDefaultSynthControlsFromProject(int trackIndex);
    void persistDefaultSynthControlToProject(int trackIndex, const juce::Identifier& prop, const juce::var& value);
    void applyDefaultSynthControlsToEngine(int trackIndex);

    bool isUpdatingDefaultSynthControls = false;

    // Slice 10D-2: Compact Apollo Studio Synth Inspector (additive; defaultSynthGroup untouched)
    std::unique_ptr<UI::ApolloSynthInspector> synthInspector;
    std::unique_ptr<FloatingToolWindow> synthInspectorPopOutWindow;
    // Grand Instrument Configurator: Floating multi-layer hybrid instrument workbench
    std::unique_ptr<UI::GrandInstrumentDesignerComponent> hybridDesigner;
    std::unique_ptr<FloatingToolWindow> hybridDesignerWindow;
    bool isUpdatingSynthInspector = false;
    bool isChangingSynthPopOut = false;

    // Slice 16.2: Standalone Built-in Synth Audition state
    int activeSynthAuditionChannel = -1;
    bool activeSynthAuditionHold = false;
    uint32_t synthAuditionReleaseGen = 0;

    // Slice 16A/16.1/16.2: First-class Audio & Neural Stem Inspector + Floating Stem Studio Pop-Out
    std::unique_ptr<UI::AudioStemInspector> audioStemInspector;
    std::unique_ptr<FloatingToolWindow> stemStudioPopOutWindow;
    std::unique_ptr<UI::StemStudioPopOutContent> stemStudioPopOutContent;
    bool isUpdatingAudioStemInspector = false;
    bool isChangingStemPopOut = false;
    juce::String boundAudioStemClipId;
    juce::String boundAudioStemBusKey;
    int boundAudioStemTrackId = -1;
    double boundAudioStemClipStartSec = 0.0;
    double boundAudioStemClipDurSec = 0.0;

    struct StemAuditionSnapshot
    {
        bool active = false;
        int projectTrackIndex = -1;
        int audioTrackId = -1;
        std::vector<std::pair<int, bool>> prevAudioTrackSolos;
        std::vector<std::pair<int, bool>> prevAudioTrackMutes;
        std::vector<std::pair<int, bool>> prevMidiTrackMutes;
        bool prevWasPlaying = false;
        bool prevLooping = false;
        double prevLoopStart = -1.0;
        double prevLoopEnd = -1.0;
        double prevPlayhead = 0.0;
        bool prevPreferLiveTracksMix = true;
    };
    StemAuditionSnapshot stemAuditionSnapshot;
    bool isRestoringStemAudition = false;
    void startStemAudition(int trackIndex, int clipOrdinal);
    bool resolveStemClipTimelineRange(int trackIndex,
                                      int clipOrdinal,
                                      double& outStartSec,
                                      double& outEndSec,
                                      juce::String& outStemName) const;
    void handleTransportLoopStemToggled(int trackIndex, int clipOrdinal, bool shouldLoopStemRange);
    juce::String resolveAudioClipIdForInspector(int trackIndex, int clipOrdinal) const;
    std::shared_ptr<const juce::AudioBuffer<float>> resolveDecodedAudioForClip(int audioTrackId,
                                                                               const juce::String& clipId,
                                                                               const juce::String& filePath,
                                                                               double& outSampleRate) const;

    // Slice 17B: Zero-Copy Stem / Vocal / Loop -> 16 MPC Pads & Undo/Redo Sync
    struct ResolvedStemChopSource
    {
        std::shared_ptr<const mmg::MpcPadSampleData> wrappedSample;
        int audioTrackId = -1;
        juce::String clipId;
        juce::String displayName;
        float clipGainDb = 0.0f;
        float trackGainTrimDb = 0.0f;
        bool loopEnabled = false;
        float loopStartFrac = 0.0f;
        float loopEndFrac = 1.0f;
        bool clipReverse = false;
        double sourceOffsetSeconds = 0.0;
        double clipDurationSeconds = 0.0;
    };

    bool isUpdatingMpcPads = false;
    bool pendingMpcPadsUndoSync = false;
    bool pendingMidiClipPlaybackSync = false;
    bool isSyncingMidiRecordState = false;
    bool lastMidiRecordArmed = false;
    std::shared_ptr<const mmg::MpcPadSampleData> cachedStemChopPreviewSample;
    void syncMidiRecordPillToFocusedTrack(int projectTrackIndex);
    void notifyMidiRecordDisarmed();
    std::vector<mmg::MpcChopSlice> cachedStemChopPreviewSlices;

    bool resolveStemChopSource(int trackIdx, int clipOrdinal, ResolvedStemChopSource& outSource) const;
    static mmg::StemChopRequest buildStemChopRequest(const UI::AudioStemInspector::StemChopUiOptions& opts,
                                                     const ResolvedStemChopSource& src,
                                                     double projectBpm);
    std::shared_ptr<const mmg::MpcPadSampleData> lookupOrDecodeAudioFileZeroCopy(const juce::File& audioFile) const;
    void clearStemChopPreviewCache();
    void handleStemChopPreviewRequested(int trackIdx, int clipOrdinal, const UI::AudioStemInspector::StemChopUiOptions& opts);
    void handleStemChopPreviewSliceClicked(int sliceIdx);
    void handleStemChopToPadsRequested(int trackIdx, int clipOrdinal, const UI::AudioStemInspector::StemChopUiOptions& opts);
    void handleOpenStemInChopEditorRequested(int trackIdx, int clipOrdinal, const UI::AudioStemInspector::StemChopUiOptions& opts);
    bool commitSharedSampleChopsToPads(std::shared_ptr<const mmg::MpcPadSampleData> wrappedSample,
                                       const std::vector<mmg::MpcChopSlice>& slices,
                                       const mmg::MpcChopApplyOptions& applyOpts,
                                       const juce::String& sampleDisplayName,
                                       const juce::String& statusSummary);
    void scheduleMpcPadsReloadFromProjectState();
    void scheduleMidiClipPlaybackSync();

    // Slice 16B: Inline horizontal Track Device Strip (docked on Tab 0 & Tab 1 when not FullEditor)
    std::unique_ptr<UI::TrackDeviceStrip> trackDeviceStrip;
    bool isUpdatingTrackDeviceStrip = false;
    bool pendingTrackDeviceStripRefresh = false;
    uint32_t trackDeviceStripRefreshGen = 0;
    int synthInspectorRefreshCountForTest = 0;
    int trackDeviceStripRefreshCountForTest = 0;
    bool externalFxDrawerOpen = false;
    bool trackDeviceStripCollapsedBeforeDrawer = false;
    void scheduleTrackDeviceStripRefresh();
    void applyTrackDeviceStripFxChainToEngine(const juce::String& busKey, const FXChainData& chain);
    void applyTrackDeviceStripLiveParamToEngine(const juce::String& busKey,
                                                const juce::String& slotId,
                                                const juce::String& paramKey,
                                                float value);
    static FXChainData parseFxChainJsonString(const juce::String& jsonText);
    static juce::var serializeFxChainToVar(const FXChainData& chain);

    // Track mode flags (e.g., drum kit vs chromatic)
    juce::Array<bool> trackIsDrumKit;
    
    // Current tab
    int currentTab = 0;  // Start with Piano Roll
    
    // Tab management
    void updateTabButtons();
    void updateTheme();

    void updatePianoRollDrumModeForCurrentSoloTrack();
    void syncMpcPadDeckTrackContext();
    void syncArrangeSampleTrackFlag();
    
    static constexpr int tabHeight = 28;
    static constexpr int generationResultSummaryHeight = 76;
    static constexpr int numTabs = 6;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VisualizationPanel)
};
