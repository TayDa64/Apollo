/*
  ==============================================================================

        PianoRollComponent.h

        Visual MIDI display with note rendering, piano keys, and playhead.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "../../Audio/AudioEngine.h"
#include "../../Project/ProjectState.h"

//==============================================================================
/**
    Represents a single MIDI note for visualization.
*/
struct MidiNoteEvent
{
    int noteNumber = 60;        // MIDI note (0-127)
    int velocity = 100;         // Note velocity (0-127)
    double startTime = 0.0;     // Start time in seconds
    double endTime = 0.0;       // End time in seconds
    int channel = 0;            // MIDI channel (0-15)
    int trackIndex = 0;         // Track index for coloring
    
    // Link to source state
    juce::ValueTree stateNode;
    
    double getDuration() const { return endTime - startTime; }
    
    // Note name helpers
    static juce::String getNoteName(int noteNum)
    {
        static const char* noteNames[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
        int octave = (noteNum / 12) - 1;
        int note = noteNum % 12;
        return juce::String(noteNames[note]) + juce::String(octave);
    }
};

//==============================================================================
/**
    Piano roll visualization component showing MIDI notes on a grid.
    
    Features:
    - Piano keyboard on left side
    - Grid with beat/bar lines
    - Notes colored by velocity/track
    - Playhead following playback
    - Zoom and scroll
    - Note inspection on hover
    - Advanced Editing (Phase 5)
*/
class PianoRollComponent : public juce::Component,
                           private mmg::AudioEngine::Listener,
                           private juce::Timer,
                           private juce::ScrollBar::Listener,
                           public Project::ProjectState::Listener
{
public:
    //==============================================================================
    PianoRollComponent(mmg::AudioEngine& engine);
    ~PianoRollComponent() override;

    //==============================================================================
    /** Bind to project state for editing */
    void setProjectState(Project::ProjectState* state);

    /** Load MIDI data from a file (Legacy / Visualization only) */
    void loadMidiFile(const juce::File& midiFile);
    
    /** Load MIDI data from MidiFile object */
    void setMidiData(const juce::MidiFile& midiFile);
    
    /** Clear all notes */
    void clearNotes();
    
    /** Set BPM for grid calculation */
    void setBPM(int bpm);
    int getCurrentBPM() const noexcept { return currentBPM; }
    
    //==============================================================================
    // Loop Region
    void setLoopRegion(double startSeconds, double endSeconds);
    void clearLoopRegion();
    bool hasLoopRegion() const { return loopRegionStart >= 0 && loopRegionEnd > loopRegionStart; }
    
    //==============================================================================
    // Note Release Visualization
    /** Enable/disable note release tail visualization (ADSR decay) */
    void setShowReleaseTails(bool show) { showReleaseTails = show; repaint(); }
    bool isShowingReleaseTails() const { return showReleaseTails; }
    
    //==============================================================================
    // Zoom controls
    void setHorizontalZoom(float zoom);  // 0.1 to 10.0
    void setMinimumDuration(double seconds);  // Set minimum playable area duration
    void setVerticalZoom(float zoom);    // 0.5 to 4.0
    float getHorizontalZoom() const { return hZoom; }
    float getVerticalZoom() const { return vZoom; }
    void zoomToFit();
    /** Slice 19B: Frame horizontal zoom & scroll cleanly onto [startBeats, endBeats] with ~12% margin + vertical note fit. */
    void frameBeatRange(double startBeats, double endBeats);
    /** Frame initial vertical viewport on this track's notes without truncating playable keys. */
    void fitVerticalToNotes();
    /** Set this track's full playable MIDI note range (expanded automatically if notes fall outside). */
    void setPlayableRange(int minPlayableNote, int maxPlayableNote);
    int getPlayableMinNote() const { return getEffectiveMinNote(); }
    int getPlayableMaxNote() const { return getEffectiveMaxNote(); }
    void resetInitialZoom() { hasInitialZoom = false; hasInitialVerticalFit = false; }  // Reset so next setProjectState triggers zoomToFit
    
    // Scroll controls (for sync with ArrangementView)
    void setScrollX(double scrollSeconds);
    double getScrollX() const { return scrollX; }
    double getPlayheadPosition() const noexcept { return playheadPosition; }

    /** Enable/disable auto-scrolling to follow the playhead during playback (standalone mode). */
    void setFollowPlayheadEnabled(bool enabled);
    bool isFollowPlayheadEnabled() const noexcept { return followPlayhead; }

    /** Trigger the standalone Fit toolbar action (fits actual song/note content, not 600s floor). */
    void triggerFitButtonForTest();

    /** Headless accessors for standalone scrollbars, geometry, and live piano-key hold state. */
    juce::ScrollBar& getHScrollBarForTest() noexcept { return hScrollBar; }
    juce::ScrollBar& getVScrollBarForTest() noexcept { return vScrollBar; }
    const juce::ScrollBar& getHScrollBarForTest() const noexcept { return hScrollBar; }
    const juce::ScrollBar& getVScrollBarForTest() const noexcept { return vScrollBar; }
    juce::Rectangle<int> getGridArea() const noexcept;
    juce::Rectangle<int> getRulerGridBadgeBounds() const noexcept;
    juce::Rectangle<int> getTimeRulerBoundsForTest() const noexcept;
    int getKeyStripWidthForTest() const noexcept { return getEffectiveKeyWidth(); }
    float getNoteRowYForTest(int noteNumber) const { return noteToY(noteNumber); }
    float getCurrentNoteRowHeight() const noexcept { return static_cast<float>(whiteKeyHeight) * vZoom; }
    bool isPianoKeyHeldForTest() const noexcept { return isPressingPianoKey; }
    int getActivePianoKeyNoteForTest() const noexcept { return activePianoKeyNote; }
    bool hasActivePianoKeyHoldPreviewForTest() const noexcept { return activePianoKeyHold.active; }

    /** Compute smallest power-of-2 bar label stride in {1, 2, 4, 8, 16, 32} preventing overlap. */
    static int computeBarLabelStep(float pixelsPerBar, float minSpacingPx) noexcept;

    /** Slice 18.2: Inspect 1-based Bar.Beat.Tick formatting (G18.2-03). */
    juce::String formatBarBeatForTest(double timeSeconds) const { return formatBarBeat(timeSeconds); }
    
    //==============================================================================
    // Track filtering
    void setTrackVisible(int trackIndex, bool visible);
    bool isTrackVisible(int trackIndex) const;
    void soloTrack(int trackIndex);  // -1 to show all
    int getSoloedTrack() const { return soloedTrack; }
    int getTrackCount() const { return trackColors.size(); }
    void setTrackCount(int count);  // Set track count from arrangement view
    juce::Colour getTrackColour(int trackIndex) const;

    /** In "All Tracks" mode, set which track should receive piano-key auditions. */
    void setAuditionTrackIndex(int trackIndex);

    /** Enable/disable translucent non-editable ghost notes from other tracks (standalone single-track mode). */
    void setShowGhostNotes(bool show);
    bool isShowingGhostNotes() const { return showGhostNotes; }

    /** Sync visual state of the standalone 16-Pad MPC Deck toggle button. */
    void setPadDeckVisible(bool visible);
    bool isPadDeckVisible() const { return padDeckVisible; }

    /** Return the active project track index for editing/recording (never negative if tracks exist). */
    int getActiveEditTrackIndex() const { return (soloedTrack >= 0) ? soloedTrack : lastAuditionTrackIndex; }

    /** Resolve project track index to AudioEngine MIDI channel / audio track index. */
    int getActiveAudioTrackIndex() const { return resolveAudioTrackIndex(getActiveEditTrackIndex()); }

    /** Insert a note into the active track at the current playhead (quantized to grid). */
    void insertNoteAtPlayhead(int noteNumber, int velocity, double lengthBeats = 0.25, bool advancePlayheadWhenStopped = true);

    /** Live visual preview of a pad/key currently being held down during Rec/Overdub before release commits it. */
    struct LiveRecordedNotePreview
    {
        int midiNote = 36;
        double startBeats = 0.0;
        double lengthBeats = 0.25;
    };

    /** Update live-held recording preview overlays on the Piano Roll (does not mutate ProjectState). */
    void setLiveRecordedNotePreviews(const std::vector<LiveRecordedNotePreview>& previews);

    /** Commit a single held-to-release recorded note at its exact [startBeats, lengthBeats] in one Undo step. */
    void commitHeldRecordedNote(int noteNumber,
                                int velocity,
                                double startBeats,
                                double lengthBeats,
                                bool advancePlayheadWhenStopped = true,
                                const juce::String& transactionName = "MPC Pad Note");

    /** Current snapped beat anchor for stopped step-record and current grid step duration in beats. */
    double getStepRecordAnchorBeat() const;
    double getGridStepBeats() const;

    /** Insert a batch of recorded notes directly at their exact beat positions (bypassing visual grid snap)
        so swung and 1/32..1/64T Note Repeat rolls record accurately and group into one Undo transaction. */
    void insertRecordedNotesBatch(const std::vector<mmg::MpcRecordedNoteEvent>& events,
                                  const juce::String& transactionName = "MPC Note Repeat",
                                  bool startNewTransaction = true);

    /** Apply MPC Timing Correct (sharing Note Repeat division & Swing%) to selected or active-track notes. */
    void quantizeActiveTrackNotes(mmg::MpcNoteRepeatDivision division, double swingPercent);

    //==============================================================================
    // Drum mode & MPC Sample Pad mode (labels keys with GM drum names or A01..A16 chop names)
    void setDrumMode(bool enabled);
    bool isDrumMode() const { return drumMode; }

    void setMpcPadMode(bool enabled);
    bool isMpcPadMode() const noexcept { return mpcPadMode; }

    /** Return the display key label for a MIDI note in the current mode
        (A01..A16 + chop/sample name in mpcPadMode, GM drum name in drumMode, else note name). */
    juce::String getKeyLabelForNote(int noteNumber) const;
    
    //==============================================================================
    // Embedded mode (for use inside ArrangementView - hides track selector)
    void setEmbeddedMode(bool embedded);
    bool isEmbeddedMode() const { return embeddedMode; }

    //==============================================================================
    // Audio / Stem Inspector overlay mode (Slice 16A: keeps top 30 px track toolbar visible)
    void setAudioInspectorOverlayMode(bool active);
    bool isAudioInspectorOverlayMode() const noexcept { return audioInspectorOverlayMode; }
    int getToolbarHeight() const noexcept { return getEffectiveToolbarHeight(); }
    juce::Rectangle<int> getTrackSelectorBounds() const noexcept { return trackSelector.getBounds(); }
    juce::String getTrackSelectorLabelForTrack(int trackIndex) const;
    
    //==============================================================================
    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;

    //==============================================================================
    /** Listener for piano roll events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void pianoRollNoteHovered(const MidiNoteEvent* note) {}
        virtual void pianoRollSeekRequested(double positionSeconds) {}
        virtual void pianoRollHorizontalZoomRequested(float newZoom) {}  // For embedded mode sync
        /** Called when the Piano Roll's track selector changes. -1 means "All Tracks". */
        virtual void pianoRollSoloTrackChanged(int soloedTrack) { juce::ignoreUnused(soloedTrack); }
        /** Called when the user toggles the 16-Pad MPC Deck button in the Piano Roll toolbar. */
        virtual void pianoRollPadDeckToggled(bool visible) { juce::ignoreUnused(visible); }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    //==============================================================================
    // ProjectState::Listener overrides
    void valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
    void valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved) override;
    void valueTreeChildOrderChanged(juce::ValueTree& parentTreeWhichHasChanged, int oldIndex, int newIndex) override;
    void valueTreeParentChanged(juce::ValueTree& treeWhoseParentHasChanged) override;

private:
    //==============================================================================
    // AudioEngine::Listener
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
    void playbackPositionChanged(double positionSeconds) override;
    void audioDeviceChanged() override {}
    
    // Timer for position updates
    void timerCallback() override;

    // ScrollBar::Listener
    void scrollBarMoved(juce::ScrollBar* scrollBarThatHasMoved, double newRangeStart) override;
    
    //==============================================================================
    // Drawing methods
    void drawStandaloneToolbar(juce::Graphics& g);
    void drawBackground(juce::Graphics& g);
    void drawTimeRuler(juce::Graphics& g);  // Bar:Beat timeline ruler
    void drawPianoKeys(juce::Graphics& g);
    void drawGridLines(juce::Graphics& g);
    void drawLoopRegion(juce::Graphics& g);
    void drawLoopBrackets(juce::Graphics& g);
    void drawNotes(juce::Graphics& g);
    void drawPlayhead(juce::Graphics& g);
    void drawNoteTooltip(juce::Graphics& g);
    void drawSelectionRect(juce::Graphics& g);
    
    //==============================================================================
    // Time formatting helpers
    juce::String formatBarBeat(double timeSeconds) const;
    void timeToBarBeat(double timeSeconds, int& bar, int& beat, int& tick) const;
    
    //==============================================================================
    // Coordinate conversion
    float timeToX(double timeSeconds) const;
    double xToTime(float x) const;
    float noteToY(int noteNumber) const;
    int yToNote(float y) const;

    //==============================================================================
    // Grid helpers (must match drawing + snapping)
    double getSecondsPerBeat() const;
    double computeCompensatedLiveBeat() const;
    int getGridDivisionsPerBeat() const;
    double snapBeatsToGrid(double beats) const;
    void ensurePlayheadVisible(bool alignLeftWhenBehind = false);
    
    // Note hit testing
    MidiNoteEvent* getNoteAt(juce::Point<float> position);

    // If a note was created via legacy visualization-only paths, it may not have a valid ValueTree.
    // This tries to re-associate it with the ProjectState NOTES node so editing (move/resize/delete) works.
    juce::ValueTree resolveNoteStateNode(const MidiNoteEvent& note) const;
    
    //==============================================================================
    mmg::AudioEngine& audioEngine;
    juce::ListenerList<Listener> listeners;
    Project::ProjectState* projectState = nullptr;
    
    // MIDI data
    juce::Array<MidiNoteEvent> notes;
    std::vector<LiveRecordedNotePreview> liveRecordedPreviews;
    double totalDuration = 60.0;
    double minimumDuration = 600.0;  // 10 minutes minimum for professional workflow
    int currentBPM = 120;

    // Track selector placement (standalone mode only): user can right-drag it along the timeline ruler.
    int trackSelectorUserX = -1;      // -1 = default anchored near key area
    bool isDraggingTrackSelector = false;
    int trackSelectorDragStartX = 0;
    int trackSelectorDragStartUserX = -1;
    
    // View state
    float hZoom = 1.0f;          // Horizontal zoom (time)
    float vZoom = 1.0f;          // Vertical zoom (notes)
    double scrollX = 0.0;        // Horizontal scroll position (seconds)
    int scrollY = 60;            // Vertical scroll position (center note)
    double playheadPosition = 0.0;
    
    // Piano key & chrome dimensions
    static constexpr int pianoKeyWidth = 60;
    static constexpr int enlargedPianoKeyWidth = 76;
    static constexpr int mpcPadKeyWidth = 136;
    static constexpr int whiteKeyHeight = 12;
    static constexpr int blackKeyWidth = 35;
    static constexpr int standaloneToolbarHeight = 30; // Track Focus, Ghost Notes, 16 Pads, Zoom, Follow bar
    static constexpr int timeRulerHeight = 24;         // Height of bar:beat time ruler
    static constexpr int scrollBarThickness = 12;      // Visible standalone H/V scrollbars

    bool shouldShowScrollBars() const noexcept { return !embeddedMode && !audioInspectorOverlayMode; }
    int getEffectiveHScrollBarHeight() const noexcept { return shouldShowScrollBars() ? scrollBarThickness : 0; }
    int getEffectiveVScrollBarWidth() const noexcept { return shouldShowScrollBars() ? scrollBarThickness : 0; }

    // Get effective key width (0 in embedded mode; widened in mpcPadMode or enlarged 2-line zoom)
    int getEffectiveKeyWidth() const noexcept
    {
        if (embeddedMode)
            return 0;
        if (mpcPadMode)
            return mpcPadKeyWidth;
        if (vZoom >= 2.0f)
            return enlargedPianoKeyWidth;
        return pianoKeyWidth;
    }
    
    // Get effective toolbar height (standalone mode only)
    int getEffectiveToolbarHeight() const { return embeddedMode ? 0 : standaloneToolbarHeight; }

    // Get effective ruler height (standalone mode only)
    int getEffectiveRulerHeight() const { return embeddedMode ? 0 : timeRulerHeight; }

    // Total vertical chrome above note grid
    int getEffectiveTopOffset() const { return getEffectiveToolbarHeight() + getEffectiveRulerHeight(); }
    
    // Note range
    static constexpr int minNote = 21;   // A0
    static constexpr int maxNote = 108;  // C8
    int playableMinNote = minNote;       // Per-track full playable lower bound (never truncates keys)
    int playableMaxNote = maxNote;       // Per-track full playable upper bound (never truncates keys)
    int embeddedMinNote = minNote;       // Effective lower bound in embedded mode (playable U track notes)
    int embeddedMaxNote = maxNote;       // Effective upper bound in embedded mode (playable U track notes)
    bool hasInitialVerticalFit = false;
    int getEffectiveMinNote() const { return embeddedMode ? embeddedMinNote : minNote; }
    int getEffectiveMaxNote() const { return embeddedMode ? embeddedMaxNote : maxNote; }
    int clampScrollY(int targetScrollY) const;
    int resolveAudioTrackIndex(int projectTrackIndex) const;
    
    // Track colors and visibility
    juce::Array<juce::Colour> trackColors;
    juce::Array<bool> trackVisible;
    int soloedTrack = 0;   // Default to Track 0 (industry-standard single-track focus; -1 = All Tracks overlay)
    bool showGhostNotes = true;  // Show translucent non-editable reference notes from other tracks
    bool padDeckVisible = false; // Togglable 16-pad Akai MPC Deck

    // Audition routing in "All Tracks" mode
    int lastAuditionTrackIndex = 0;

    // Drum-mode & MPC Sample Pad labelling
    bool drumMode = false;
    bool mpcPadMode = false;
    float savedVZoomBeforeMpcMode = 1.0f;
    bool hasSavedVZoomBeforeMpcMode = false;

    // Standalone Toolbar UI
    juce::ComboBox trackSelector;
    juce::TextButton ghostNotesButton { "Ghost" };
    juce::TextButton padDeckToggleButton { "16 Pads" };
    juce::TextButton vZoomOutButton { "V-" };
    juce::TextButton vZoomInButton { "V+" };
    juce::TextButton zoomOutButton { "-" };
    juce::TextButton zoomFitButton { "Fit" };
    juce::TextButton zoomInButton { "+" };
    juce::TextButton followPlayheadButton { "Follow" };
    bool followPlayhead = true;

    // Standalone visible scrollbars (hidden in embedded & audioInspectorOverlayMode)
    juce::ScrollBar hScrollBar { false };
    juce::ScrollBar vScrollBar { true };
    bool isSyncingScrollBars = false;
    void updateScrollBars();
    double computeActualContentEndSeconds() const;
    double computeScrollableDurationSeconds() const;
    double getVisibleDurationSeconds() const;
    double getMaxScrollXSeconds() const;

    // Sustained press-and-hold piano key audition & live/overdub recording state
    struct ActivePianoKeyHold
    {
        bool active = false;
        int midiNote = 60;
        int velocity = 108;
        int mappedPadIndex = -1;
        int audioTrackIndex = 0;
        double startBeat = 0.0;
        double pressWallSeconds = 0.0;
        double maxDurationBeats = 0.0;
        bool isGatedPlayMode = true;
        bool startedWhilePlaying = false;
    };
    bool isPressingPianoKey = false;
    int activePianoKeyNote = -1;
    int activePianoKeyAudioTrack = -1;
    ActivePianoKeyHold activePianoKeyHold;
    void startPianoKeyPress(int noteNumber, float velocity);
    void finishPianoKeyPress(bool clearPressState);

    static juce::String getGmDrumNameForNote(int noteNumber);
    static juce::String formatMpcPadCode(int padIndex, int bankIndex);
    juce::StringArray lastTrackSelectorLabels;
    void updateTrackList();
    void updateToolbarButtonStyles();
    void centerVerticalOnTrackNotes(int trackIndex);
    bool needsStandaloneVerticalCenter = true;
    bool embeddedMode = false;  // When true, hides toolbar & track selector (for ArrangementView)
    bool audioInspectorOverlayMode = false; // When true, shows top toolbar only while AudioStemInspector overlays grid
    
    // Mouse interaction
    MidiNoteEvent* hoveredNote = nullptr;
    juce::Point<float> lastMousePos;
    bool isDragging = false;
    juce::int64 clickStartTime = 0;  // For distinguishing click vs drag
    
    // Editing State
    juce::Array<juce::ValueTree> selectedNotes;

    struct DragNoteSnapshot
    {
        juce::ValueTree node;
        double startBeats = 0.0;
        double lengthBeats = 0.0;
        int noteNumber = 60;
    };

    juce::Array<DragNoteSnapshot> dragNoteSnapshots;
    bool isResizing = false;
    bool isMoving = false;
    bool isSelecting = false;
    bool isScrubbingRuler = false;
    juce::Rectangle<int> selectionRect;
    juce::Point<float> dragStartPos;
    double dragStartNoteStart = 0.0;
    int dragStartNoteNum = 0;
    
    // Loop region
    double loopRegionStart = -1.0;
    double loopRegionEnd = -1.0;
    
    // Note visualization options
    bool showReleaseTails = true;  // Show note release/decay tails
    static constexpr double defaultReleaseTime = 0.1;  // 100ms default release
    
    // Auto-zoom control - only zoom on initial load, not on incremental changes
    bool hasInitialZoom = false;
    
    // Generate track colors
    void assignTrackColors(int numTracks);
    void syncNotesFromState();
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollComponent)
};
