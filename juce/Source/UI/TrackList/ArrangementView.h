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
#include "../Visualization/PianoRollComponent.h"
#include "../TimelineComponent.h"
#include "../../Audio/AudioEngine.h"
#include "../../Audio/ExpansionInstrumentLoader.h"
#include "../../Project/ProjectState.h"

namespace UI
{

//==============================================================================
/**
    Track lane component - renders sleek colored MIDI Clip Blocks with mini-note
    silhouettes in collapsed mode, and expands cleanly to a live editable inline
    PianoRollComponent on chevron toggle or clip double-click.
*/
class TrackLaneContent : public juce::Component,
                         public PianoRollComponent::Listener
{
public:
    TrackLaneContent(int trackIndex, mmg::AudioEngine& engine);
    ~TrackLaneContent() override;
    
    void setTrackIndex(int index);
    int getTrackIndex() const { return trackIndex; }
    
    void setTrackType(TrackType type);
    void setTrackAppearance(const juce::String& name, juce::Colour colour, bool isSelected);
    void setBPM(int bpm);

    /** Toggle between Hybrid Clip Blocks (false) and Expanded Inline Piano Roll (true). */
    void setExpanded(bool shouldExpand);
    bool isExpanded() const { return expanded; }
    
    void setProjectState(Project::ProjectState* state);
    void setHorizontalZoom(float zoom);
    void setScrollX(double scrollX);
    
    // Callbacks to parent ArrangementView
    std::function<void(float)> onZoomRequested;
    std::function<void(int)> onTrackClicked;
    std::function<void(int)> onClipDoubleClicked;
    
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseEnter(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    
    // PianoRollComponent::Listener
    void pianoRollHorizontalZoomRequested(float newZoom) override;
    
private:
    struct MiniNote
    {
        double startBeats = 0.0;
        double lengthBeats = 0.25;
        int pitch = 60;
    };

    void paintHybridClips(juce::Graphics& g);

    int trackIndex = 0;
    TrackType trackType = TrackType::MIDI;
    juce::String trackName;
    juce::Colour trackColour { 0xFF00D4AA };
    bool selected = false;
    bool expanded = false;
    bool hovered = false;
    int currentBPM = 120;

    mmg::AudioEngine& audioEngine;
    Project::ProjectState* projectState = nullptr;
    
    // Embedded Piano Roll (shown when expanded == true)
    std::unique_ptr<PianoRollComponent> pianoRoll;
    
    float hZoom = 1.0f;
    double scrollPosX = 0.0;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackLaneContent)
};


//==============================================================================
/**
    Arrangement view - main DAW-style editor combining toolbar, timeline/sections,
    upgraded track list headers, and hybrid clip/piano-roll lanes.
*/
class ArrangementView : public juce::Component,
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
        virtual void arrangementRegenerateRequested(int startBar, int endBar, const juce::StringArray& tracks) {}
        virtual void arrangementTrackInstrumentSelected(int trackIndex, const juce::String& instrumentId) {}
        virtual void arrangementTrackLoadSF2Requested(int trackIndex) {}
        virtual void arrangementTrackLoadSFZRequested(int trackIndex) {}
    };
    
    void addListener(Listener* listener) { listeners.add(listener); }
    void removeListener(Listener* listener) { listeners.remove(listener); }
    
    //==============================================================================
    void setProjectState(Project::ProjectState* state);
    Project::ProjectState* getProjectState() const { return projectState; }
    void refreshFromProjectState();
    void setBPM(int bpm);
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

    int getSelectedTrackIndex() const { return trackList.getSelectedTrackIndex(); }
    
    //==============================================================================
    // Focused Track View
    void setFocusedTrack(int trackIndex);
    int getFocusedTrack() const { return focusedTrackIndex; }
    bool hasFocusedTrack() const { return focusedTrackIndex >= 0; }
    void clearFocusedTrack() { setFocusedTrack(-1); }
    
    //==============================================================================
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;

    // AudioEngine::Listener
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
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
    
    // Main content - track lanes
    juce::OwnedArray<TrackLaneContent> trackLanes;
    juce::Viewport lanesViewport;
    juce::Component lanesContent;
    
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
    void syncLoopRegionToEngine(bool snapPlayheadIfOutside);
    void updateMixModeButtonState();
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
    juce::String formatBarBeat(double timeSeconds) const;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ArrangementView)
};

} // namespace UI
