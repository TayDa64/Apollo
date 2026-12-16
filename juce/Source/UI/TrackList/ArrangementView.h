/*
  ==============================================================================

    ArrangementView.h
    
    Professional DAW-style arrangement view combining:
    - Top DAW editing toolbar (Snap/Grid, Loop brace, Bar-range Regenerate, View toggle, Zoom)
    - Section/Loop strip + Timeline ruler with playhead scrubbing
    - Upgraded Track headers (inline Volume/Pan/Peak Meter, cascading instrument picker, drag-reorder)
    - Hybrid MIDI Clip Blocks (colored section regions + note silhouettes) with expandable inline Piano Roll

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "TrackHeaderComponent.h"
#include "../Agent/AgentTypes.h"
#include "../Visualization/PianoRollComponent.h"
#include "../TimelineComponent.h"
#include "../../Audio/AudioEngine.h"
#include "../../Audio/ExpansionInstrumentLoader.h"
#include "../../Project/ProjectState.h"
#include <unordered_map>

namespace UI
{

//==============================================================================
/**
    Cached mono/stereo min-max waveform envelope per audio clip asset.
    Computed once from AudioTrackEngine's decoded buffer (or AudioFormatManager fallback)
    and never re-decoded on paint().
*/
class AudioWaveformPeakCache
{
public:
    struct PeakEnvelope
    {
        std::vector<std::pair<float, float>> ch0;
        std::vector<std::pair<float, float>> ch1;
        double durationSeconds = 0.0;
        double sampleRate = 44100.0;
        bool isStereo = false;
    };

    const PeakEnvelope* getOrCompute(int audioTrackId,
                                     const juce::String& clipId,
                                     const juce::String& filePath,
                                     mmg::AudioEngine& engine);
    void clear();

private:
    std::unordered_map<std::string, PeakEnvelope> cache;
};

//==============================================================================
/**
    Track lane component - renders sleek colored MIDI Clip Blocks with mini-note
    silhouettes in collapsed mode, expands cleanly to a live editable inline
    PianoRollComponent on MIDI tracks, OR renders interactive non-destructive
    mono/stereo Waveform Audio Clips + live recording waveform overlay + expanded
    Input Trim / HPF / Phase / Monitor strip on Audio tracks.
*/
class TrackLaneContent : public juce::Component,
                         public PianoRollComponent::Listener
{
public:
    TrackLaneContent(int trackIndex, mmg::AudioEngine& engine, AudioWaveformPeakCache* peakCache = nullptr);
    ~TrackLaneContent() override;
    
    void setTrackIndex(int index);
    int getTrackIndex() const { return trackIndex; }
    
    void setTrackType(TrackType type);
    TrackType getTrackType() const { return trackType; }
    void setTrackAppearance(const juce::String& name, juce::Colour colour, bool isSelected);
    void setBPM(int bpm);
    int getCurrentBPM() const noexcept { return currentBPM; }
    void setSnapDivisionPerBar(int divPerBar) { snapDivisionPerBar = divPerBar; }
    void setPlayheadPositionSeconds(double posSec) { playheadPositionSeconds = posSec; }
    void setSelectedClipId(const juce::String& clipId);
    juce::String getSelectedClipId() const { return selectedClipId; }
    void setSelectedMidiClipId(const juce::String& clipId);
    juce::String getSelectedMidiClipId() const { return selectedMidiClipId; }

    /** Slice 19B: Headless inspection & interaction helpers for MIDI clip regions. */
    juce::Rectangle<float> getMidiClipRectForTest(const juce::String& clipId) const;
    juce::String hitTestMidiClipIdForTest(juce::Point<float> pos) const;
    bool simulateMidiClipHeaderDragForTest(const juce::String& clipId, double deltaPixels, bool altBypass = false);
    bool triggerMidiClipDoubleClickForTest(const juce::String& clipId);

    /** Toggle between Hybrid Clip Blocks (false) and Expanded Inline Piano Roll / Audio Controls (true). */
    void setExpanded(bool shouldExpand);
    bool isExpanded() const { return expanded; }
    
    void setProjectState(Project::ProjectState* state);
    void setHorizontalZoom(float zoom);
    void setScrollX(double scrollX);
    void setViewportVisibleHorizontalRange(int viewX, int viewW);
    void syncAudioControlsFromProject();
    
    // Callbacks to parent ArrangementView
    std::function<void(float)> onZoomRequested;
    std::function<void(int)> onTrackClicked;
    std::function<void(int)> onClipDoubleClicked;
    std::function<void(int, const juce::String&)> onAudioClipSelected;
    std::function<void(int, const juce::String&)> onMidiClipSelected;
    std::function<void(int, double, double)> onMidiClipOpenInPianoRoll;
    std::function<void(int, double)> onImportAudioAtBeatRequested;
    std::function<void(int)> onDeleteAudioTrackRequested;
    std::function<void(int, int)> onMonitorModeChangedFromStrip;
    
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseEnter(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;
    
    // PianoRollComponent::Listener
    void pianoRollHorizontalZoomRequested(float newZoom) override;
    
private:
    struct MiniNote
    {
        double startBeats = 0.0;
        double lengthBeats = 0.25;
        int pitch = 60;
    };

    enum class ClipDragMode
    {
        None,
        Move,
        TrimLeft,
        TrimRight,
        FadeIn,
        FadeOut
    };

    struct AudioClipHit
    {
        juce::String clipId;
        ClipDragMode mode = ClipDragMode::None;
        mmg::AudioClipData clip;
        juce::Rectangle<float> rect;
    };

    struct MidiClipHit
    {
        juce::String clipId;
        Project::MidiClipData clip;
        juce::Rectangle<float> rect;
        bool inHeader = false;
    };

    static constexpr int kAudioControlsStripHeight = 36;

    void setupAudioControlsStrip();
    void layoutAudioControlsStrip();
    void paintHybridClips(juce::Graphics& g);
    void paintAudioClips(juce::Graphics& g);
    juce::Rectangle<float> getAudioClipArea() const;
    juce::Rectangle<float> getClipRectForData(const mmg::AudioClipData& clip) const;
    juce::Rectangle<float> getMidiClipRectForData(const Project::MidiClipData& clip, double deltaBeats = 0.0) const;
    std::vector<mmg::AudioClipData> collectAudioClipsFromProject() const;
    AudioClipHit hitTestAudioClip(juce::Point<float> pos) const;
    MidiClipHit hitTestMidiClip(juce::Point<float> pos) const;
    double snapBeats(double rawBeats) const;
    double getMaxSourceDurationForClip(const mmg::AudioClipData& clip) const;
    void showAudioClipContextMenu(const mmg::AudioClipData& clip, const juce::MouseEvent& event);
    void showMidiClipContextMenu(const Project::MidiClipData& clip, const juce::MouseEvent& event);
    void showRenameMidiClipDialog(const Project::MidiClipData& clip);
    bool duplicateSelectedMidiClip();
    bool splitSelectedMidiClipAtPlayhead();
    bool deleteSelectedMidiClip();
    void showCustomClipGainDialog(const mmg::AudioClipData& clip);
    void showEmptyAudioLaneContextMenu(double clickedBeat, const juce::MouseEvent& event);

    int trackIndex = 0;
    TrackType trackType = TrackType::MIDI;
    juce::String trackName;
    juce::Colour trackColour { 0xFF00D4AA };
    bool selected = false;
    bool expanded = false;
    bool hovered = false;
    int currentBPM = 120;
    int snapDivisionPerBar = 4;
    double playheadPositionSeconds = 0.0;

    mmg::AudioEngine& audioEngine;
    Project::ProjectState* projectState = nullptr;
    AudioWaveformPeakCache* waveformCache = nullptr;
    
    // Embedded Piano Roll (shown when expanded == true && trackType != Audio)
    std::unique_ptr<PianoRollComponent> pianoRoll;

    // Inline Audio Controls Strip (shown when expanded == true && trackType == Audio)
    juce::Label trimLabel { {}, "Trim" };
    juce::Slider trimSlider;
    juce::Label hpfLabel { {}, "HPF" };
    juce::ComboBox hpfCombo;
    juce::TextButton phaseButton { juce::String::fromUTF8("\xC3\x98 Phase") };
    juce::Label monitorLabel { {}, "Monitor" };
    juce::ComboBox monitorCombo;
    bool syncingAudioControls = false;

    // Interactive Audio Clip editing state
    juce::String selectedClipId;
    ClipDragMode activeDragMode = ClipDragMode::None;
    juce::String draggingClipId;
    mmg::AudioClipData dragStartClip;
    mmg::AudioClipData dragPreviewClip;
    double dragStartMouseX = 0.0;
    double dragMaxSourceDurationSec = 0.0;
    bool dragModifiedClip = false;

    // Interactive MIDI Clip Region editing state (Slice 19B)
    juce::String selectedMidiClipId;
    bool isDraggingMidiClip = false;
    bool midiDragExceededDeadzone = false;
    juce::String draggingMidiClipId;
    Project::MidiClipData midiDragStartClip;
    double midiDragStartMouseX = 0.0;
    double midiDragPreviewDeltaBeats = 0.0;
    
    float hZoom = 1.0f;
    double scrollPosX = 0.0;
    int viewportVisibleX = 0;
    int viewportVisibleW = 800;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackLaneContent)
};


//==============================================================================
/**
    Arrangement view - main DAW-style editor combining toolbar, timeline/sections,
    upgraded track list headers, and hybrid MIDI / interactive Audio Waveform lanes.
*/
class ArrangementView : public juce::Component,
                        public juce::FileDragAndDropTarget,
                        public TrackListComponent::Listener,
                        public juce::ValueTree::Listener,
                        public juce::ScrollBar::Listener,
                        public mmg::AudioEngine::Listener,
                        private juce::Timer
{
public:
    ArrangementView(mmg::AudioEngine& engine);
    ~ArrangementView() override;
    
    //==============================================================================
    /** Listener interface for arrangement events. */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void arrangementTrackSelected(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void arrangementTrackPianoRollRequested(int trackIndex) = 0;
        virtual void arrangementMidiClipPianoRollRequested(int trackIndex, double startBeats, double endBeats)
        {
            juce::ignoreUnused(startBeats, endBeats);
            arrangementTrackPianoRollRequested(trackIndex);
        }
        virtual void arrangementRegenerateRequested(int startBar, int endBar, const juce::StringArray& tracks) {}
        virtual void arrangementTrackInstrumentSelected(int trackIndex, const juce::String& instrumentId) {}
        virtual void arrangementTrackLoadSF2Requested(int trackIndex) {}
        virtual void arrangementTrackLoadSFZRequested(int trackIndex) {}
        virtual void arrangementTrackOpenFxChainRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void arrangementTrackOpenPluginEditorRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void arrangementTrackOpenSynthInspectorRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void arrangementTrackTakePillClicked(int trackIndex, int oneBasedTakeNumber)
        {
            juce::ignoreUnused(trackIndex, oneBasedTakeNumber);
        }
        virtual void arrangementMidiTrackRecordArmChanged(int trackIndex, bool armed)
        {
            juce::ignoreUnused(trackIndex, armed);
        }
        virtual void arrangementTrackOverdubChanged(int trackIndex, bool overdub)
        {
            juce::ignoreUnused(trackIndex, overdub);
        }
        virtual void arrangementStatusMessage(const juce::String& message, bool isError)
        {
            juce::ignoreUnused(message, isError);
        }
    };
    
    void addListener(Listener* listener) { listeners.add(listener); }
    void removeListener(Listener* listener) { listeners.remove(listener); }
    
    //==============================================================================
    void setProjectState(Project::ProjectState* state);
    Project::ProjectState* getProjectState() const { return projectState; }
    void refreshFromProjectState();
    void setBPM(int bpm);
    int getCurrentBPM() const noexcept { return currentBPM; }
    /** Slice 18.2: Format time in seconds as 1-based Bar.Beat.Tick (G18.2-03). */
    juce::String formatBarBeat(double timeSeconds) const;
    void setHorizontalZoom(float zoom);
    float getHorizontalZoom() const { return hZoom; }
    void zoomToShowFullSong();
    
    TrackListComponent& getTrackList() { return trackList; }
    
    void setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory)
    {
        trackList.setAvailableInstruments(byCategory);
    }

    void setAdditionalInstrumentMenuItems(const std::vector<InstrumentMenuItem>& items)
    {
        trackList.setAdditionalInstrumentMenuItems(items);
    }

    void setInstalledVst3Plugins(const std::vector<std::pair<juce::String, juce::String>>& plugins)
    {
        trackList.setInstalledVst3Plugins(plugins);
    }

    int getSelectedTrackIndex() const { return trackList.getSelectedTrackIndex(); }
    juce::String getSelectedAudioClipId() const { return selectedAudioClipId; }
    bool deleteSelectedAudioClip();
    juce::String getSelectedMidiClipId() const { return selectedMidiClipId; }
    int getSelectedMidiClipTrackIndex() const noexcept { return selectedMidiClipTrackIndex; }
    bool duplicateSelectedMidiClip();
    bool splitSelectedMidiClipAtPlayhead();
    bool deleteSelectedMidiClip();

    /** Slice 19B: Headless test helpers for MIDI Clip Regions (G19B-01..06). */
    bool selectMidiClipForTest(int trackIndex, const juce::String& clipId);
    juce::String triggerMidiClipDuplicateForTest();
    juce::String triggerMidiClipSplitAtBeatForTest(int trackIndex, const juce::String& clipId, double splitBeat);
    bool triggerMidiClipDoubleClickForTest(int trackIndex, const juce::String& clipId);
    bool simulateMidiClipHeaderDragForTest(int trackIndex, const juce::String& clipId, double deltaPixels, bool altBypass = false);
    TrackLaneContent* getTrackLaneForTest(int trackIndex) { return (trackIndex >= 0 && trackIndex < trackLanes.size()) ? trackLanes[trackIndex] : nullptr; }
    void setSnapDivisionPerBarForTest(int divPerBar);
    void importAudioFileToTrack(int trackIndex, double targetBeat = -1.0);
    bool importAudioFileDirect(int trackIndex, const juce::File& audioFile, double targetBeat = -1.0);
    
    //==============================================================================
    // Focused Track View
    void setFocusedTrack(int trackIndex);
    int getFocusedTrack() const { return focusedTrackIndex; }
    bool hasFocusedTrack() const { return focusedTrackIndex >= 0; }
    void clearFocusedTrack() { setFocusedTrack(-1); }

    //==============================================================================
    // Slice 7 (#7a & #6): Master WAV / Live Mix fader UX & Glowing Section Highlights
    void setMasterWavPlaybackMode(bool isMasterWav);
    bool isMasterWavPlaybackMode() const noexcept { return masterWavPlaybackMode; }
    int getMixModeButtonWidth() const { return mixModeButton.getWidth(); }
    juce::TextButton& getMixModeButton() noexcept { return mixModeButton; }
    const juce::TextButton& getMixModeButton() const noexcept { return mixModeButton; }
    void refreshMixModeStateForTest() { updateMixModeButtonState(); }
    int getViewportScrollX() const noexcept { return lanesViewport.getViewPositionX(); }
    double getPlayheadPosition() const noexcept { return playheadPosition; }
    void setFollowPlayhead(bool shouldFollow)
    {
        followPlayhead = shouldFollow;
        followPlayheadButton.setToggleState(shouldFollow, juce::dontSendNotification);
    }
    bool isFollowPlayheadEnabled() const noexcept { return followPlayhead; }
    void setViewportScrollXForTest(int x)
    {
        isSyncingScroll = true;
        lanesViewport.setViewPosition(juce::jmax(0, x), lanesViewport.getViewPositionY());
        syncScrollFromViewport();
        isSyncingScroll = false;
    }
    /** Slice 22.2 (G22.2-B1): Headless scroll & header/lane alignment inspection helpers. */
    bool isLeftTrackListVerticalScrollBarShown() const noexcept;
    bool isRightLanesVerticalScrollBarVisibleForTest() const noexcept;
    int getHeaderToLaneYDeltaForTrackForTest(int projectTrackIndex) const;
    int getTrackListScrollYForTest() const noexcept;
    int getLanesScrollYForTest() const noexcept;
    void setLanesScrollYForTest(int y);
    void scrollLanesVerticallyToBottomForTest();
    std::function<void(bool isLiveMix)> onPlaybackModeToggled;

    //==============================================================================
    // Slice 9: Inline [1] [2] [3] Take Pills sync & callback
    void refreshTrackTakeBadges();

    // Slice 18B: Sync Arranger MIDI/Sample Pad track R/OVR pills (clears non-matching MIDI tracks)
    void setMidiTrackRecordOverdubState(int activeProjectTrackIndex, bool recArmed, bool overdubArmed);
    std::function<void(int trackIndex, int oneBasedTakeNumber)> onTrackTakePillClicked;
    std::function<void(int trackIndex)> onTrackOpenPluginEditorRequested;
    std::function<void(int trackIndex)> onTrackOpenSynthInspectorRequested;

    void setHighlightedSections(const juce::StringArray& sectionNames,
                                const std::vector<std::pair<int, int>>& barRanges,
                                const juce::StringArray& trackRoles);
    void clearHighlightedSections();
    bool hasHighlightedSections() const noexcept
    {
        return !highlightedBarRanges.empty() || !highlightedSectionNames.isEmpty() || !highlightedTrackRoles.isEmpty();
    }
    const juce::StringArray& getHighlightedSectionNames() const noexcept { return highlightedSectionNames; }
    const std::vector<std::pair<int, int>>& getHighlightedBarRanges() const noexcept { return highlightedBarRanges; }
    const juce::StringArray& getHighlightedTrackRoles() const noexcept { return highlightedTrackRoles; }

    /** Slice 7 Round-2: Real song sections for ruler pills & per-track highlight bounds inspection. */
    void setSongSections(const std::vector<CritiqueSectionSpec>& sections);
    const std::vector<CritiqueSectionSpec>& getSongSections() const noexcept { return songSections; }
    juce::Array<int> getHighlightedTrackIndices() const;
    std::vector<juce::Rectangle<int>> getHighlightedTrackLaneBounds() const;

    /** Slice 7.5: Exact highlight paint rects (single source of truth shared by paintOverChildren & tests)
        plus live regenerating & post-repair visual diff overlays for targeted /regenerate proof. */
    std::vector<juce::Rectangle<float>> computeActiveHighlightRects() const;
    std::vector<juce::Rectangle<float>> computeRegeneratingHighlightRects() const;
    std::vector<juce::Rectangle<float>> computeRepairedHighlightRects() const;
    void setRegeneratingHighlight(int startBar, int endBar, const juce::StringArray& tracks, bool active);
    void clearRegeneratingHighlight();
    bool isRegeneratingHighlightActive() const noexcept { return regeneratingHighlightActive; }
    int getRegeneratingStartBar() const noexcept { return regeneratingStartBar; }
    int getRegeneratingEndBar() const noexcept { return regeneratingEndBar; }
    const juce::StringArray& getRegeneratingTracks() const noexcept { return regeneratingTracks; }
    juce::String getRegeneratingBannerText() const;

    void setRepairedHighlight(int startBar,
                              int endBar,
                              const juce::StringArray& tracks,
                              const juce::String& badgeText = {});
    void clearRepairedHighlight();
    bool isRepairedHighlightActive() const noexcept { return repairedHighlightActive; }
    int getRepairedStartBar() const noexcept { return repairedStartBar; }
    int getRepairedEndBar() const noexcept { return repairedEndBar; }
    const juce::StringArray& getRepairedTracks() const noexcept { return repairedTracks; }
    juce::String getRepairedBannerText() const;

    int getSelectionStartBar() const noexcept { return juce::jmin(selectionStartBar, selectionEndBar); }
    int getSelectionEndBar() const noexcept { return juce::jmax(selectionStartBar, selectionEndBar); }
    bool hasCustomSelectionRange() const noexcept { return hasCustomLoopRange; }
    int getEstimatedSongBars() const { return estimateSongBars(); }

    // Slice 21.3: External loop bar-range sync (e.g., AudioStemInspector Loop Stem)
    void setLoopBarRangeFromExternal(int startBar0Inclusive, int endBar0Exclusive, bool enableLoop);
    void clearExternalLoopState();
    int getSelectedLoopStartBar0() const noexcept { return juce::jmin(selectionStartBar, selectionEndBar); }
    int getSelectedLoopEndBar0() const noexcept
    {
        const int s = juce::jmin(selectionStartBar, selectionEndBar);
        return juce::jmax(s + 1, juce::jmax(selectionStartBar, selectionEndBar));
    }
    bool isArrangeLoopToggleOn() const noexcept { return loopRangeEnabled && loopRangeButton.getToggleState(); }
    juce::String getLoopRangeReadoutText() const { return rangeReadoutLabel.getText(); }
    
    //==============================================================================
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;

    // FileDragAndDropTarget (drag audio files onto Audio Track lanes or empty space below)
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    // AudioEngine::Listener
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
    void audioDeviceChanged() override;
    void playbackPositionChanged(double positionSeconds) override;
    
    // TrackListComponent::Listener
    void trackSelectionChanged(int trackIndex) override;
    void trackCountChanged(int newCount) override;
    void trackExpandedChanged(int trackIndex, bool expanded) override;
    void trackInstrumentSelected(int trackIndex, const juce::String& instrumentId) override;
    void trackLoadSF2Requested(int trackIndex) override;
    void trackLoadSFZRequested(int trackIndex) override;
    void trackOpenPianoRollRequested(int trackIndex) override;
    void trackOrderChanged(int fromIndex, int toIndex) override;
    void trackColourChanged(int trackIndex, juce::Colour newColour) override;
    void trackArmChanged(int trackIndex, bool armed) override;
    void trackOverdubChanged(int trackIndex, bool overdub) override;
    void trackMonitorModeChanged(int trackIndex, int monitorMode) override;
    void trackAudioInputChanged(int trackIndex, int inputChannelIndex, bool isStereo, bool forceRetry) override;
    void trackImportAudioRequested(int trackIndex) override;
    void trackOpenFxChainRequested(int trackIndex) override;
    void trackOpenPluginEditorRequested(int trackIndex) override;
    void trackOpenSynthInspectorRequested(int trackIndex) override;
    void trackTakePillClicked(int trackIndex, int oneBasedTakeNumber) override;
    
    // ValueTree::Listener
    void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree& parent, juce::ValueTree& child) override;
    void valueTreeChildRemoved(juce::ValueTree& parent, juce::ValueTree& child, int index) override;
    void valueTreeChildOrderChanged(juce::ValueTree&, int, int) override {}
    void valueTreeParentChanged(juce::ValueTree&) override {}
    
    // ScrollBar::Listener
    void scrollBarMoved(juce::ScrollBar* scrollBar, double newRangeStart) override;

private:
    mmg::AudioEngine& audioEngine;
    Project::ProjectState* projectState = nullptr;
    juce::ListenerList<Listener> listeners;

    // Top DAW editing toolbar
    int toolbarHeight = 36;
    juce::Label snapLabel { {}, "Snap" };
    juce::ComboBox snapCombo;
    juce::TextButton loopRangeButton { "Loop" };
    juce::Label rangeReadoutLabel;
    juce::TextButton regenerateRangeButton { "Regenerate" };
    juce::TextButton mixModeButton { "Master WAV" };
    juce::TextButton followPlayheadButton { "Follow" };
    juce::TextButton viewModeButton { "Expand All" };
    juce::TextButton zoomOutButton { "-" };
    juce::TextButton zoomFitButton { "Fit" };
    juce::TextButton zoomInButton { "+" };
    bool allExpanded = false;
    bool followPlayhead = true;
    bool hasCustomLoopRange = false;
    bool masterWavPlaybackMode = false;

    // Slice 7 (#6): Critique section & track glowing highlights
    std::vector<CritiqueSectionSpec> songSections;
    juce::StringArray highlightedSectionNames;
    std::vector<std::pair<int, int>> highlightedBarRanges;
    juce::StringArray highlightedTrackRoles;
    bool doesTrackMatchHighlightedRoles(const juce::String& trackName) const;
    static bool doesTrackMatchRoleList(const juce::String& trackName, const juce::StringArray& roles);

    // Slice 7.5: Live targeted /regenerate overlay state
    bool regeneratingHighlightActive = false;
    int regeneratingStartBar = 0; // 0-based inclusive
    int regeneratingEndBar = 4;   // 0-based exclusive
    juce::StringArray regeneratingTracks;
    float regeneratingPulsePhase = 0.0f;

    // Slice 7.5 Round-2: Post-repair emerald-green visual diff confirmation highlight
    bool repairedHighlightActive = false;
    int repairedStartBar = 0; // 0-based inclusive
    int repairedEndBar = 4;   // 0-based exclusive
    juce::StringArray repairedTracks;
    juce::String repairedBadgeText;
    std::vector<juce::Rectangle<float>> computeTargetedRangeHighlightRects(int startBar,
                                                                           int endBar,
                                                                           const juce::StringArray& targetTracks) const;

    // Snap & Bar-range selection / Loop brace
    int snapDivisionPerBar = 4;  // 0 = Off, 1 = 1 Bar, 2 = 1/2, 4 = 1/4, 8 = 1/8, 16 = 1/16
    int selectionStartBar = 0;   // 0-indexed inclusive
    int selectionEndBar = 4;     // 0-indexed exclusive
    bool loopRangeEnabled = false;
    bool isDraggingRange = false;
    int rangeDragAnchorBar = 0;

    // Left panel - upgraded track headers
    TrackListComponent trackList;
    int trackListWidth = 248;
    
    // Timeline ruler (top 16px = Sections + Loop Brace, bottom 20px = Bar numbers + Playhead)
    int rulerHeight = 36;
    
    // Main content - track lanes + section banners
    class LanesCanvasComponent : public juce::Component
    {
    public:
        TrackListComponent::SectionLayoutSummary sectionLayout;
        int sectionHeaderHeight = 18;
        std::function<void()> onBackgroundClicked;
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent&) override
        {
            if (onBackgroundClicked)
                onBackgroundClicked();
        }
    };

    class SyncedViewport : public juce::Viewport
    {
    public:
        std::function<void(const juce::Rectangle<int>&)> onVisibleAreaChanged;

        void visibleAreaChanged(const juce::Rectangle<int>& newVisibleArea) override
        {
            juce::Viewport::visibleAreaChanged(newVisibleArea);
            if (onVisibleAreaChanged)
                onVisibleAreaChanged(newVisibleArea);
        }
    };

    AudioWaveformPeakCache waveformPeakCache;
    juce::OwnedArray<TrackLaneContent> trackLanes;
    SyncedViewport lanesViewport;
    LanesCanvasComponent lanesContent;
    juce::String selectedAudioClipId;
    int selectedMidiClipTrackIndex = -1;
    juce::String selectedMidiClipId;
    std::unique_ptr<juce::FileChooser> importAudioChooser;

    // External audio file drag-and-drop highlight state
    bool fileDragActive = false;
    int fileDragTargetTrackIndex = -1; // -1 = create new Audio Track
    int fileDragMouseX = 0;
    int fileDragMouseY = 0;
    static bool isSupportedAudioFile(const juce::File& file);
    int resolveTrackIndexAtArrangementY(int arrangementY) const;
    double beatFromArrangementX(float arrangementX) const;
    void ensureAudioInputForTrackWithFeedback(int trackIndex, bool forceRetry);
    
    double scrollX = 0.0;
    float hZoom = 1.0f;
    int currentBPM = 120;
    int focusedTrackIndex = -1;
    bool isSyncingScroll = false;

    // Playhead tracking & scrubbing
    double playheadPosition = 0.0;
    bool isScrubbingPlayhead = false;
    int preDragSelectionStartBar = 0;
    int preDragSelectionEndBar = 4;
    bool preDragHasCustomLoopRange = false;
    bool capturedPreDragSelection = false;
    double snapTimeSeconds(double rawSeconds) const;
    int barIndexFromRulerX(float x) const;
    void seekFromRulerX(float x);
    void updateRangeReadout();
    void updateLoopRangeButtonAppearance();
    void syncLoopRegionToEngine(bool snapPlayheadIfOutside);
    void updateMixModeButtonState();
    void scrollViewportToPlayhead(bool alignLeftWhenBehind);
    void updateTrackMeters();
    void timerCallback() override;
    
    void setupToolbar();
    void syncTrackLanes();
    void syncLaneAppearances();
    void updateLanesLayout();
    void syncScrollFromViewport();
    void drawTimelineRuler(juce::Graphics& g, juce::Rectangle<int> bounds);
    void showContextMenu(const juce::MouseEvent& event);
    int estimateSongBars() const;
    
    void timeToBarBeat(double timeSeconds, int& bar, int& beat, int& tick) const;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArrangementView)
};

} // namespace UI
