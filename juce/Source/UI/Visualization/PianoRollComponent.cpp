/*
  ==============================================================================

    PianoRollComponent.cpp
    
    Implementation of the piano roll visualization.

  ==============================================================================
*/

#include "PianoRollComponent.h"
#include "../Theme/ColourScheme.h"

#include <limits>
#include <numeric>

//==============================================================================
PianoRollComponent::PianoRollComponent(mmg::AudioEngine& engine)
    : audioEngine(engine)
{
    // Enable mouse interaction
    setInterceptsMouseClicks(true, true);
    setWantsKeyboardFocus(true);
    
    audioEngine.addListener(this);
    startTimerHz(30);  // Update at 30fps
    
    // Set default scroll to middle C area
    scrollY = 60;
    
    // Setup Standalone Toolbar: Track Focus selector + Ghost Notes + 16 Pads Deck toggle
    addAndMakeVisible(trackSelector);
    trackSelector.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    trackSelector.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    trackSelector.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    trackSelector.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    trackSelector.onChange = [this] {
        const int selectedId = trackSelector.getSelectedId();
        if (selectedId <= 0)
            return;

        soloedTrack = (selectedId == 1) ? -1 : (selectedId - 2);
        selectedNotes.clear();
        hoveredNote = nullptr;

        if (soloedTrack >= 0)
        {
            lastAuditionTrackIndex = soloedTrack;
            centerVerticalOnTrackNotes(soloedTrack);
        }

        updateToolbarButtonStyles();
        listeners.call(&PianoRollComponent::Listener::pianoRollSoloTrackChanged, soloedTrack);
        repaint();
    };

    ghostNotesButton.setClickingTogglesState(true);
    ghostNotesButton.setToggleState(showGhostNotes, juce::dontSendNotification);
    ghostNotesButton.setTooltip("Show translucent non-editable ghost notes from other tracks for harmonic/rhythmic reference");
    ghostNotesButton.onClick = [this] {
        setShowGhostNotes(ghostNotesButton.getToggleState());
    };
    addAndMakeVisible(ghostNotesButton);

    padDeckToggleButton.setClickingTogglesState(true);
    padDeckToggleButton.setToggleState(padDeckVisible, juce::dontSendNotification);
    padDeckToggleButton.setTooltip("Toggle 16-Pad Sample Deck (samples, .xpm kits, live chopping, QWERTY & MIDI controllers)");
    padDeckToggleButton.onClick = [this] {
        padDeckVisible = padDeckToggleButton.getToggleState();
        updateToolbarButtonStyles();
        listeners.call(&PianoRollComponent::Listener::pianoRollPadDeckToggled, padDeckVisible);
        repaint();
    };
    addAndMakeVisible(padDeckToggleButton);

    vZoomOutButton.setTooltip("Decrease key row height (Shift+Wheel down)");
    vZoomOutButton.onClick = [this] { setVerticalZoom(vZoom / 1.25f); };
    addAndMakeVisible(vZoomOutButton);

    vZoomInButton.setTooltip("Enlarge key row height for 2-line labels (Shift+Wheel up)");
    vZoomInButton.onClick = [this] { setVerticalZoom(vZoom * 1.25f); };
    addAndMakeVisible(vZoomInButton);

    zoomOutButton.setTooltip("Zoom out horizontally (Ctrl+Wheel down)");
    zoomOutButton.onClick = [this] { setHorizontalZoom(hZoom / 1.25f); };
    addAndMakeVisible(zoomOutButton);

    zoomFitButton.setTooltip("Fit song/note content horizontally and center vertically");
    zoomFitButton.onClick = [this] { zoomToFit(); };
    addAndMakeVisible(zoomFitButton);

    zoomInButton.setTooltip("Zoom in horizontally (Ctrl+Wheel up)");
    zoomInButton.onClick = [this] { setHorizontalZoom(hZoom * 1.25f); };
    addAndMakeVisible(zoomInButton);

    followPlayheadButton.setClickingTogglesState(true);
    followPlayheadButton.setToggleState(followPlayhead, juce::dontSendNotification);
    followPlayheadButton.setTooltip("Auto-scroll to follow the playhead during playback (manual pan pauses Follow)");
    followPlayheadButton.onClick = [this] {
        setFollowPlayheadEnabled(followPlayheadButton.getToggleState());
    };
    addAndMakeVisible(followPlayheadButton);

    hScrollBar.setAutoHide(false);
    vScrollBar.setAutoHide(false);
    hScrollBar.addListener(this);
    vScrollBar.addListener(this);
    addAndMakeVisible(hScrollBar);
    addAndMakeVisible(vScrollBar);

    updateToolbarButtonStyles();
    
    DBG("PianoRollComponent created");
}

PianoRollComponent::~PianoRollComponent()
{
    if (activePianoKeyNote >= 0 && activePianoKeyAudioTrack >= 0)
        audioEngine.stopLiveKeyNote(activePianoKeyAudioTrack, activePianoKeyNote);
    activePianoKeyHold.active = false;
    activePianoKeyNote = -1;
    activePianoKeyAudioTrack = -1;
    isPressingPianoKey = false;

    hScrollBar.removeListener(this);
    vScrollBar.removeListener(this);

    if (projectState)
        projectState->removeStateListener(this);
        
    audioEngine.removeListener(this);
    stopTimer();
}

void PianoRollComponent::visibilityChanged()
{
    if (!isVisible() && isPressingPianoKey)
        finishPianoKeyPress(true);
}

//==============================================================================
void PianoRollComponent::setProjectState(Project::ProjectState* state)
{
    if (projectState)
        projectState->removeStateListener(this);
        
    projectState = state;
    
    if (projectState)
    {
        needsStandaloneVerticalCenter = true;
        projectState->addStateListener(this);
        syncNotesFromState();
    }
}

void PianoRollComponent::syncNotesFromState()
{
    if (!projectState)
        return;

    // Clear raw pointer into notes array BEFORE clearing/reallocating notes to prevent use-after-free
    hoveredNote = nullptr;
    notes.clearQuick();
    // Do NOT clear selection here, as it breaks drag operations.
    // Instead, we validate selection at the end.
    
    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (!notesNode.isValid())
        return;
    
    double secondsPerBeat = 60.0 / currentBPM;
    totalDuration = 0.0;
    
    int maxTrackIndex = 0;
    
    // Also count tracks from mixer node to ensure all tracks show in dropdown
    auto mixerNode = projectState->getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK))
            {
                int idx = child.getProperty(Project::IDs::index);
                maxTrackIndex = juce::jmax(maxTrackIndex, idx);
            }
        }
    }

    const int numNoteChildren = notesNode.getNumChildren();
    const bool filterToSoloTrack = embeddedMode && soloedTrack >= 0;
    if (!filterToSoloTrack)
        notes.ensureStorageAllocated(numNoteChildren);
    
    for (int i = 0; i < numNoteChildren; ++i)
    {
        auto child = notesNode.getChild(i);
        if (child.hasType(Project::IDs::NOTE))
        {
            const int trackIdx = (int)child.getProperty(Project::IDs::channel);
            const double startBeats = (double)child.getProperty(Project::IDs::start);
            const double lengthBeats = (double)child.getProperty(Project::IDs::length);
            const double endTime = (startBeats + lengthBeats) * secondsPerBeat;

            totalDuration = juce::jmax(totalDuration, endTime);
            maxTrackIndex = juce::jmax(maxTrackIndex, trackIdx);

            if (filterToSoloTrack && trackIdx != soloedTrack)
                continue;

            MidiNoteEvent note;
            note.noteNumber = (int)child.getProperty(Project::IDs::noteNumber);
            note.velocity = (int)child.getProperty(Project::IDs::velocity);
            note.channel = trackIdx; // This is actually track index in our model
            note.startTime = startBeats * secondsPerBeat;
            note.endTime = endTime;
            note.trackIndex = trackIdx;
            note.stateNode = child;
            
            notes.add(note);
        }
    }
    
    // Validate selection - remove nodes that no longer belong to the active NOTES tree
    // (atomic NOTES subtree swaps detach the old NOTES container without unparenting its NOTE children)
    for (int i = selectedNotes.size() - 1; i >= 0; --i)
    {
        if (!selectedNotes[i].isValid() || selectedNotes[i].getParent() != notesNode)
            selectedNotes.remove(i);
    }
    
    assignTrackColors(maxTrackIndex + 1);
    
    // Ensure minimum duration for playable area
    totalDuration = juce::jmax(totalDuration, minimumDuration);
    
    updateTrackList();
    
    // In embedded mode, auto-zoom to fit the notes for this track ONLY on initial load
    // Don't auto-zoom when user adds/modifies notes (they may have zoomed in to edit)
    if (embeddedMode && !hasInitialZoom)
    {
        zoomToFit();
        hasInitialZoom = true;
    }
    else if (!embeddedMode && needsStandaloneVerticalCenter && soloedTrack >= 0 && !notes.isEmpty())
    {
        centerVerticalOnTrackNotes(soloedTrack);
        needsStandaloneVerticalCenter = false;
    }
    
    updateScrollBars();
    repaint();
}

//==============================================================================
void PianoRollComponent::loadMidiFile(const juce::File& midiFile)
{
    DBG("PianoRollComponent::loadMidiFile - projectState=" << juce::String::toHexString((juce::pointer_sized_int)projectState));
    
    // Reset initial zoom / framing flags so we frame notes on new file
    hasInitialZoom = false;
    needsStandaloneVerticalCenter = true;
    
    // Legacy support - import into project state if available
    if (projectState)
    {
        DBG("  Calling projectState->importMidiFile...");
        projectState->importMidiFile(midiFile);
        DBG("  Import complete, checking notes...");
        auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
        DBG("  NOTES node has " << notesNode.getNumChildren() << " children after import");
        // syncNotesFromState will be called via listener callback
    }
    else
    {
        DBG("  WARNING: projectState is NULL, using fallback visualization-only mode!");
        // Fallback to visualization-only mode
        juce::FileInputStream stream(midiFile);
        if (stream.openedOk())
        {
            juce::MidiFile midi;
            if (midi.readFrom(stream))
            {
                setMidiData(midi);
            }
        }
    }
}

void PianoRollComponent::setMidiData(const juce::MidiFile& midiFile)
{
    // This is the legacy visualization-only path
    hoveredNote = nullptr;
    notes.clear();
    juce::MidiFile midiCopy = midiFile;
    midiCopy.convertTimestampTicksToSeconds();
    
    totalDuration = 0.0;
    int numTracks = midiCopy.getNumTracks();
    
    for (int trackIndex = 0; trackIndex < numTracks; ++trackIndex)
    {
        const juce::MidiMessageSequence* track = midiCopy.getTrack(trackIndex);
        if (track == nullptr) continue;
        
        std::map<int, std::vector<std::pair<double, int>>> activeNotes;
        
        for (int i = 0; i < track->getNumEvents(); ++i)
        {
            auto* event = track->getEventPointer(i);
            const auto& msg = event->message;
            double time = msg.getTimeStamp();
            
            if (msg.isNoteOn() && msg.getVelocity() > 0)
            {
                activeNotes[msg.getNoteNumber()].push_back({ time, msg.getVelocity() });
            }
            else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
            {
                auto& noteStarts = activeNotes[msg.getNoteNumber()];
                if (!noteStarts.empty())
                {
                    auto [startTime, velocity] = noteStarts.front();
                    noteStarts.erase(noteStarts.begin());
                    
                    MidiNoteEvent note;
                    note.noteNumber = msg.getNoteNumber();
                    note.velocity = velocity;
                    note.startTime = startTime;
                    note.endTime = time;
                    note.channel = msg.getChannel();
                    note.trackIndex = trackIndex;
                    
                    notes.add(note);
                    totalDuration = juce::jmax(totalDuration, time);
                }
            }
        }
    }
    
    totalDuration = juce::jmax(totalDuration, 1.0);
    assignTrackColors(numTracks);
    zoomToFit();
    repaint();
}

void PianoRollComponent::clearNotes()
{
    hoveredNote = nullptr;
    if (projectState)
        projectState->clearNotes();
    else
        notes.clear();
        
    repaint();
}

void PianoRollComponent::setBPM(int bpm)
{
    const int clamped = juce::jlimit(30, 300, bpm);
    const bool bpmChanged = (clamped != currentBPM);
    currentBPM = clamped;

    if (!bpmChanged && !notes.isEmpty())
        return;

    // Re-sync to update note X coordinates (seconds) and scrollbar/grid scale for new BPM
    syncNotesFromState();
    updateScrollBars();
    repaint();
}

//==============================================================================
void PianoRollComponent::setLoopRegion(double startSeconds, double endSeconds)
{
    if (startSeconds >= 0 && endSeconds > startSeconds)
    {
        loopRegionStart = startSeconds;
        loopRegionEnd = endSeconds;
        repaint();
    }
}

void PianoRollComponent::clearLoopRegion()
{
    loopRegionStart = -1.0;
    loopRegionEnd = -1.0;
    repaint();
}

//==============================================================================
void PianoRollComponent::setHorizontalZoom(float zoom)
{
    hZoom = juce::jlimit(0.1f, 10.0f, zoom);
    updateScrollBars();
    repaint();
}

void PianoRollComponent::setScrollX(double scrollSeconds)
{
    scrollX = juce::jmax(0.0, scrollSeconds);
    updateScrollBars();
    repaint();
}

void PianoRollComponent::setFollowPlayheadEnabled(bool enabled)
{
    const bool changed = (followPlayhead != enabled);
    followPlayhead = enabled;
    followPlayheadButton.setToggleState(followPlayhead, juce::dontSendNotification);
    updateToolbarButtonStyles();
    if (changed && followPlayhead)
    {
        ensurePlayheadVisible(false);
        updateScrollBars();
    }
    repaint();
}

void PianoRollComponent::triggerFitButtonForTest()
{
    zoomToFit();
}

juce::Rectangle<int> PianoRollComponent::getGridArea() const noexcept
{
    return getLocalBounds()
        .withTrimmedLeft(getEffectiveKeyWidth())
        .withTrimmedTop(getEffectiveTopOffset())
        .withTrimmedRight(getEffectiveVScrollBarWidth())
        .withTrimmedBottom(getEffectiveHScrollBarHeight());
}

juce::Rectangle<int> PianoRollComponent::getTimeRulerBoundsForTest() const noexcept
{
    const int rulerH = getEffectiveRulerHeight();
    if (rulerH <= 0)
        return {};
    const int rightLimit = juce::jmax(0, getWidth() - getEffectiveVScrollBarWidth());
    return { 0, getEffectiveToolbarHeight(), rightLimit, rulerH };
}

juce::Rectangle<int> PianoRollComponent::getRulerGridBadgeBounds() const noexcept
{
    const int toolbarH = getEffectiveToolbarHeight();
    const int rulerH = getEffectiveRulerHeight();
    if (rulerH <= 0)
        return {};

    const int rightLimit = juce::jmax(0, getWidth() - getEffectiveVScrollBarWidth());
    const int gridDiv = getGridDivisionsPerBeat();
    const int denom = 4 * juce::jmax(1, gridDiv);
    const juce::String gridLabel = "Grid: 1/" + juce::String(denom);
    const juce::Font badgeFont(juce::FontOptions(11.0f));
    const int textW = static_cast<int>(std::ceil(juce::GlyphArrangement::getStringWidth(badgeFont, gridLabel)));
    const int pillW = juce::jmax(58, textW + 14);
    const int pillH = juce::jmax(14, rulerH - 6);
    const int pillX = juce::jmax(getEffectiveKeyWidth() + 4, rightLimit - pillW - 4);
    const int pillY = toolbarH + (rulerH - pillH) / 2;
    const int clampedW = juce::jmax(0, juce::jmin(pillW, rightLimit - pillX - 2));
    return { pillX, pillY, clampedW, pillH };
}

int PianoRollComponent::computeBarLabelStep(float pixelsPerBar, float minSpacingPx) noexcept
{
    const float safeMinSpacing = juce::jmax(1.0f, minSpacingPx);
    const float safePpb = juce::jmax(0.01f, pixelsPerBar);
    static constexpr int kSteps[] = { 1, 2, 4, 8, 16, 32 };
    for (int stride : kSteps)
    {
        if (static_cast<float>(stride) * safePpb >= safeMinSpacing)
            return stride;
    }
    return 32;
}

double PianoRollComponent::getVisibleDurationSeconds() const
{
    const int gridW = juce::jmax(1, getGridArea().getWidth());
    return static_cast<double>(gridW) / (100.0 * static_cast<double>(juce::jmax(0.1f, hZoom)));
}

double PianoRollComponent::computeActualContentEndSeconds() const
{
    double maxSoloNoteEnd = 0.0;
    double maxAnyNoteEnd = 0.0;
    for (const auto& note : notes)
    {
        maxAnyNoteEnd = juce::jmax(maxAnyNoteEnd, note.endTime);
        if (soloedTrack >= 0 && note.trackIndex == soloedTrack)
            maxSoloNoteEnd = juce::jmax(maxSoloNoteEnd, note.endTime);
    }

    double contentEnd = (soloedTrack >= 0 && maxSoloNoteEnd > 0.0) ? maxSoloNoteEnd : maxAnyNoteEnd;
    if (contentEnd <= 0.0)
    {
        const double engineDur = audioEngine.getTotalDuration();
        if (engineDur > 0.0)
            contentEnd = engineDur;
    }
    if (hasLoopRegion())
        contentEnd = juce::jmax(contentEnd, loopRegionEnd);
    return contentEnd;
}

double PianoRollComponent::computeScrollableDurationSeconds() const
{
    const double secondsPerBar = juce::jmax(0.5, getSecondsPerBeat() * 4.0);
    const double contentEnd = computeActualContentEndSeconds();
    const double engineDur = audioEngine.getTotalDuration();
    const double visibleSec = getVisibleDurationSeconds();

    double dur = juce::jmax(16.0 * secondsPerBar, contentEnd + 8.0 * secondsPerBar);
    if (engineDur > 0.0)
        dur = juce::jmax(dur, engineDur + 8.0 * secondsPerBar);
    dur = juce::jmax(dur, scrollX + visibleSec + 4.0 * secondsPerBar);
    dur = juce::jmax(dur, playheadPosition + 4.0 * secondsPerBar);
    return dur;
}

double PianoRollComponent::getMaxScrollXSeconds() const
{
    const double totalRange = computeScrollableDurationSeconds();
    const double visibleSec = getVisibleDurationSeconds();
    return juce::jmax(0.0, totalRange - visibleSec);
}

void PianoRollComponent::updateScrollBars()
{
    if (isSyncingScrollBars || !shouldShowScrollBars())
        return;

    juce::ScopedValueSetter<bool> guard(isSyncingScrollBars, true);

    const double totalRange = computeScrollableDurationSeconds();
    const double visibleSec = juce::jmin(totalRange, getVisibleDurationSeconds());
    scrollX = juce::jlimit(0.0, juce::jmax(0.0, totalRange - visibleSec), scrollX);
    hScrollBar.setRangeLimits(0.0, totalRange, juce::dontSendNotification);
    hScrollBar.setCurrentRange(scrollX, visibleSec, juce::dontSendNotification);

    const int effMin = getEffectiveMinNote();
    const int effMax = getEffectiveMaxNote();
    const double totalNotes = static_cast<double>(juce::jmax(1, effMax - effMin + 1));
    const float noteH = juce::jmax(1.0f, static_cast<float>(whiteKeyHeight) * vZoom);
    const double visibleNotes = juce::jmin(
        totalNotes,
        static_cast<double>(juce::jmax(1, getGridArea().getHeight())) / static_cast<double>(noteH));
    const double topNote = static_cast<double>(scrollY) + visibleNotes * 0.5;
    const double maxScrollPos = juce::jmax(0.0, totalNotes - visibleNotes);
    const double vPos = juce::jlimit(0.0, maxScrollPos, static_cast<double>(effMax) + 0.5 - topNote);
    vScrollBar.setRangeLimits(0.0, totalNotes, juce::dontSendNotification);
    vScrollBar.setCurrentRange(vPos, visibleNotes, juce::dontSendNotification);
}

void PianoRollComponent::scrollBarMoved(juce::ScrollBar* scrollBarThatHasMoved, double newRangeStart)
{
    if (isSyncingScrollBars)
        return;

    if (scrollBarThatHasMoved == &hScrollBar)
    {
        const double nextX = juce::jmax(0.0, newRangeStart);
        if (std::abs(nextX - scrollX) > 1.0e-5)
        {
            scrollX = nextX;
            if (audioEngine.isPlaying() && followPlayhead)
                setFollowPlayheadEnabled(false);
            repaint();
        }
    }
    else if (scrollBarThatHasMoved == &vScrollBar)
    {
        const int effMax = getEffectiveMaxNote();
        const float noteH = juce::jmax(1.0f, static_cast<float>(whiteKeyHeight) * vZoom);
        const double visibleNotes = static_cast<double>(juce::jmax(1, getGridArea().getHeight())) / static_cast<double>(noteH);
        const double topNote = static_cast<double>(effMax) + 0.5 - newRangeStart;
        const int targetCenter = static_cast<int>(std::round(topNote - visibleNotes * 0.5));
        const int clamped = clampScrollY(targetCenter);
        if (clamped != scrollY)
        {
            scrollY = clamped;
            repaint();
        }
    }
}

void PianoRollComponent::setMinimumDuration(double seconds)
{
    minimumDuration = seconds;
    totalDuration = juce::jmax(totalDuration, minimumDuration);
    updateScrollBars();
    repaint();
}

void PianoRollComponent::setVerticalZoom(float zoom)
{
    const int prevKeyW = getEffectiveKeyWidth();
    vZoom = juce::jlimit(0.5f, 4.0f, zoom);
    scrollY = clampScrollY(scrollY);
    if (!embeddedMode && getEffectiveKeyWidth() != prevKeyW)
        resized();
    updateScrollBars();
    repaint();
}

void PianoRollComponent::zoomToFit()
{
    const double secondsPerBar = juce::jmax(0.5, getSecondsPerBeat() * 4.0);
    const double contentEnd = computeActualContentEndSeconds();
    const double targetDuration = (contentEnd > 0.0)
        ? juce::jmax(4.0 * secondsPerBar, contentEnd + secondsPerBar)
        : (8.0 * secondsPerBar);

    const float availableWidth = static_cast<float>(getGridArea().getWidth());
    if (availableWidth > 20.0f && targetDuration > 0.0)
    {
        const float targetPixelsPerSecond = availableWidth / static_cast<float>(targetDuration);
        hZoom = juce::jlimit(0.1f, 10.0f, targetPixelsPerSecond / 100.0f);
    }
    
    int minNoteFound = 127, maxNoteFound = 0;
    for (const auto& note : notes)
    {
        // When soloed to a track, only consider notes from that track
        if (soloedTrack >= 0 && note.trackIndex != soloedTrack)
            continue;
            
        minNoteFound = juce::jmin(minNoteFound, note.noteNumber);
        maxNoteFound = juce::jmax(maxNoteFound, note.noteNumber);
    }
    
    if (minNoteFound <= maxNoteFound)
    {
        scrollY = clampScrollY((minNoteFound + maxNoteFound) / 2);
        
        // In embedded mode, tighten vertical zoom & playable range to this track's notes
        if (embeddedMode)
            fitVerticalToNotes();
    }
    else if (mpcPadMode)
    {
        scrollY = clampScrollY(43);
    }
    
    scrollX = 0.0;
    updateScrollBars();
    repaint();
}

void PianoRollComponent::frameBeatRange(double startBeats, double endBeats)
{
    const double safeStartBeats = juce::jmax(0.0, startBeats);
    const double safeEndBeats = juce::jmax(safeStartBeats + 0.5, endBeats);
    const double secPerBeat = juce::jmax(0.05, getSecondsPerBeat());

    const double startSec = safeStartBeats * secPerBeat;
    const double endSec = safeEndBeats * secPerBeat;
    const double spanSec = juce::jmax(secPerBeat * 0.5, endSec - startSec);
    const double marginSec = spanSec * 0.12;
    const double targetDuration = spanSec + 2.0 * marginSec;

    const float availableWidth = static_cast<float>(getGridArea().getWidth());
    if (availableWidth > 20.0f && targetDuration > 0.0)
    {
        const float targetPixelsPerSecond = availableWidth / static_cast<float>(targetDuration);
        hZoom = juce::jlimit(0.1f, 10.0f, targetPixelsPerSecond / 100.0f);
    }

    const double desiredScrollX = juce::jmax(0.0, startSec - marginSec);
    scrollX = juce::jlimit(0.0, getMaxScrollXSeconds(), desiredScrollX);
    hasInitialZoom = true;

    fitVerticalToNotes();
    updateScrollBars();
    repaint();
}

void PianoRollComponent::setPlayableRange(int minPlayableNote, int maxPlayableNote)
{
    const int lo = juce::jlimit(0, 127, juce::jmin(minPlayableNote, maxPlayableNote));
    const int hi = juce::jlimit(lo + 11, 127, juce::jmax(minPlayableNote, maxPlayableNote));
    playableMinNote = lo;
    playableMaxNote = hi;
    if (embeddedMode)
        fitVerticalToNotes();
}

int PianoRollComponent::clampScrollY(int targetScrollY) const
{
    const int effMin = getEffectiveMinNote();
    const int effMax = getEffectiveMaxNote();
    const int viewportHeight = juce::jmax(0, getGridArea().getHeight());
    if (viewportHeight <= 0)
        return juce::jlimit(effMin, effMax, targetScrollY);

    const float noteHeight = juce::jmax(1.0f, whiteKeyHeight * vZoom);
    const int halfVisible = juce::jmax(1, (int)std::floor((float)viewportHeight / (2.0f * noteHeight)));
    const int minScroll = effMin + halfVisible;
    const int maxScroll = effMax - halfVisible;
    if (minScroll <= maxScroll)
        return juce::jlimit(minScroll, maxScroll, targetScrollY);

    return (effMin + effMax) / 2;
}

int PianoRollComponent::resolveAudioTrackIndex(int projectTrackIndex) const
{
    if (projectState != nullptr && projectTrackIndex >= 0)
    {
        auto trackNode = projectState->getTrackNode(projectTrackIndex);
        if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
            return (int)trackNode.getProperty(Project::IDs::midiChannel);
    }
    return projectTrackIndex;
}

void PianoRollComponent::fitVerticalToNotes()
{
    int minNoteFound = 127;
    int maxNoteFound = 0;

    for (const auto& note : notes)
    {
        if (soloedTrack >= 0 && note.trackIndex != soloedTrack)
            continue;
        minNoteFound = juce::jmin(minNoteFound, note.noteNumber);
        maxNoteFound = juce::jmax(maxNoteFound, note.noteNumber);
    }

    // Never truncate playable keys: embeddedMinNote/MaxNote spans the instrument's
    // full playable range unioned with any notes present in this track.
    const int hardFloor = drumMode ? 0 : minNote;
    const int hardCeil = drumMode ? 127 : maxNote;
    int rangeLow = juce::jlimit(hardFloor, hardCeil, playableMinNote);
    int rangeHigh = juce::jlimit(hardFloor, hardCeil, playableMaxNote);

    if (minNoteFound <= maxNoteFound)
    {
        rangeLow = juce::jmin(rangeLow, juce::jlimit(hardFloor, hardCeil, minNoteFound - 2));
        rangeHigh = juce::jmax(rangeHigh, juce::jlimit(hardFloor, hardCeil, maxNoteFound + 2));
    }
    embeddedMinNote = rangeLow;
    embeddedMaxNote = rangeHigh;

    // Frame the initial viewport cleanly on the played notes (without locking out
    // the rest of the playable keyboard, which remains scrollable above/below).
    if (minNoteFound <= maxNoteFound)
    {
        const int activeLow = juce::jlimit(embeddedMinNote, embeddedMaxNote, minNoteFound - 2);
        const int activeHigh = juce::jlimit(embeddedMinNote, embeddedMaxNote, maxNoteFound + 2);
        const int activeSpan = juce::jmax(12, activeHigh - activeLow + 1);

        if (embeddedMode && getHeight() > 0)
        {
            const float targetNoteHeight = (float)getHeight() / (float)activeSpan;
            vZoom = juce::jlimit(0.70f, 1.50f, targetNoteHeight / (float)whiteKeyHeight);
        }

        scrollY = clampScrollY((activeLow + activeHigh) / 2);
    }
    else
    {
        if (embeddedMode && getHeight() > 0)
            vZoom = 1.0f;
        scrollY = clampScrollY(drumMode ? 42 : juce::jlimit(embeddedMinNote, embeddedMaxNote, 60));
    }

    hasInitialVerticalFit = (getHeight() > 0);
    repaint();
}

//==============================================================================
void PianoRollComponent::setTrackVisible(int trackIndex, bool visible)
{
    if (trackIndex >= 0 && trackIndex < trackVisible.size())
    {
        trackVisible.set(trackIndex, visible);
        repaint();
    }
}

bool PianoRollComponent::isTrackVisible(int trackIndex) const
{
    if (trackIndex >= 0 && trackIndex < trackVisible.size())
        return trackVisible[trackIndex];
    return true;
}

void PianoRollComponent::soloTrack(int trackIndex)
{
    const bool changed = (soloedTrack != trackIndex);
    if (changed && isPressingPianoKey)
        finishPianoKeyPress(true);

    soloedTrack = trackIndex;
    if (soloedTrack >= 0)
        lastAuditionTrackIndex = soloedTrack;

    if (changed)
    {
        selectedNotes.clear();
        hoveredNote = nullptr;
    }

    if (!embeddedMode)
    {
        const int targetId = (soloedTrack < 0) ? 1 : (soloedTrack + 2);
        if (trackSelector.getSelectedId() != targetId)
            trackSelector.setSelectedId(targetId, juce::dontSendNotification);
        updateToolbarButtonStyles();
    }

    if (changed && embeddedMode && projectState != nullptr)
    {
        syncNotesFromState();
        fitVerticalToNotes();
    }
    else
    {
        if (changed && !embeddedMode && soloedTrack >= 0)
            centerVerticalOnTrackNotes(soloedTrack);
        updateScrollBars();
        repaint();
    }
}

void PianoRollComponent::setShowGhostNotes(bool show)
{
    if (showGhostNotes == show && ghostNotesButton.getToggleState() == show)
        return;

    showGhostNotes = show;
    ghostNotesButton.setToggleState(showGhostNotes, juce::dontSendNotification);
    updateToolbarButtonStyles();
    repaint();
}

void PianoRollComponent::setPadDeckVisible(bool visible)
{
    if (padDeckVisible == visible && padDeckToggleButton.getToggleState() == visible)
        return;

    padDeckVisible = visible;
    padDeckToggleButton.setToggleState(padDeckVisible, juce::dontSendNotification);
    updateToolbarButtonStyles();
    repaint();
}

void PianoRollComponent::centerVerticalOnTrackNotes(int trackIndex)
{
    if (trackIndex < 0)
        return;

    int minFound = 127;
    int maxFound = 0;
    for (const auto& note : notes)
    {
        if (note.trackIndex != trackIndex)
            continue;
        minFound = juce::jmin(minFound, note.noteNumber);
        maxFound = juce::jmax(maxFound, note.noteNumber);
    }

    if (minFound <= maxFound)
        scrollY = clampScrollY((minFound + maxFound) / 2);
}

void PianoRollComponent::setLiveRecordedNotePreviews(const std::vector<LiveRecordedNotePreview>& previews)
{
    if (liveRecordedPreviews.empty() && previews.empty())
        return;
    liveRecordedPreviews = previews;
    repaint();
}

double PianoRollComponent::getStepRecordAnchorBeat() const
{
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return 0.0;
    const double currentPos = audioEngine.isPlaying() ? audioEngine.getPlaybackPosition() : playheadPosition;
    return snapBeatsToGrid(juce::jmax(0.0, currentPos / secondsPerBeat));
}

double PianoRollComponent::getGridStepBeats() const
{
    const int gridDiv = juce::jmax(1, getGridDivisionsPerBeat());
    return 1.0 / (double)gridDiv;
}

void PianoRollComponent::commitHeldRecordedNote(int noteNumber,
                                                int velocity,
                                                double startBeats,
                                                double lengthBeats,
                                                bool advancePlayheadWhenStopped,
                                                const juce::String& transactionName)
{
    if (projectState == nullptr)
        return;

    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return;

    const int targetTrack = juce::jmax(0, getActiveEditTrackIndex());
    const double exactStartBeats = juce::jmax(0.0, startBeats);
    const double exactLenBeats = juce::jmax(1.0 / 32.0, lengthBeats);

    projectState->getUndoManager().beginNewTransaction(transactionName.isNotEmpty() ? transactionName : "MPC Pad Note");
    projectState->addNote(juce::jlimit(0, 127, noteNumber),
                          exactStartBeats,
                          exactLenBeats,
                          juce::jlimit(1, 127, velocity),
                          targetTrack);

    if (!audioEngine.isPlaying() && advancePlayheadWhenStopped)
    {
        const double stepBeats = getGridStepBeats();
        const double advanceBeats = juce::jmax(stepBeats, exactLenBeats);
        playheadPosition = juce::jmax(playheadPosition, (exactStartBeats + advanceBeats) * secondsPerBeat);
        audioEngine.setPlaybackPosition(playheadPosition, false);
        listeners.call(&PianoRollComponent::Listener::pianoRollSeekRequested, playheadPosition);

        const auto gridArea = getGridArea();
        if (!embeddedMode && gridArea.getWidth() > 40)
        {
            const float px = timeToX(playheadPosition);
            if (px > static_cast<float>(gridArea.getRight()) - 36.0f)
            {
                const double visibleSeconds = static_cast<double>(gridArea.getWidth()) / (100.0 * static_cast<double>(hZoom));
                scrollX = juce::jmax(0.0, playheadPosition - visibleSeconds * 0.25);
            }
        }
    }
    updateScrollBars();
    repaint();
}

void PianoRollComponent::insertNoteAtPlayhead(int noteNumber,
                                              int velocity,
                                              double lengthBeats,
                                              bool advancePlayheadWhenStopped)
{
    if (projectState == nullptr)
        return;

    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return;

    const int targetTrack = juce::jmax(0, getActiveEditTrackIndex());
    double startBeat = audioEngine.isPlaying()
        ? computeCompensatedLiveBeat()
        : juce::jmax(0.0, playheadPosition / secondsPerBeat);
    startBeat = snapBeatsToGrid(startBeat);

    const int gridDiv = juce::jmax(1, getGridDivisionsPerBeat());
    const double stepBeats = 1.0 / (double)gridDiv;
    const double noteLenBeats = (lengthBeats > 0.0) ? lengthBeats : stepBeats;

    projectState->getUndoManager().beginNewTransaction("MPC Pad Note");
    projectState->addNote(juce::jlimit(0, 127, noteNumber),
                          startBeat,
                          noteLenBeats,
                          juce::jlimit(1, 127, velocity),
                          targetTrack);

    if (!audioEngine.isPlaying() && advancePlayheadWhenStopped)
    {
        playheadPosition = (startBeat + stepBeats) * secondsPerBeat;
        audioEngine.setPlaybackPosition(playheadPosition, false);
        listeners.call(&PianoRollComponent::Listener::pianoRollSeekRequested, playheadPosition);

        // Keep newly stepped notes in view as recording extends past bar 1
        if (!embeddedMode && getWidth() > getEffectiveKeyWidth() + 40)
        {
            const float px = timeToX(playheadPosition);
            if (px > (float)getWidth() - 36.0f)
            {
                const double visibleSeconds = (double)(getWidth() - getEffectiveKeyWidth()) / (100.0 * (double)hZoom);
                scrollX = juce::jmax(0.0, playheadPosition - visibleSeconds * 0.25);
            }
        }
    }
    repaint();
}

void PianoRollComponent::insertRecordedNotesBatch(const std::vector<mmg::MpcRecordedNoteEvent>& events,
                                                  const juce::String& transactionName,
                                                  bool startNewTransaction)
{
    if (projectState == nullptr || events.empty())
        return;

    const int targetTrack = juce::jmax(0, getActiveEditTrackIndex());
    bool beganFirst = false;
    if (startNewTransaction)
    {
        projectState->getUndoManager().beginNewTransaction(transactionName);
        beganFirst = true;
    }

    double maxStoppedAdvanceBeat = -1.0;
    for (size_t i = 0; i < events.size(); ++i)
    {
        const auto& ev = events[i];
        if (ev.startsNewUndoTransaction && !(beganFirst && i == 0))
            projectState->getUndoManager().beginNewTransaction(transactionName);

        // Intentionally bypass snapBeatsToGrid() to preserve exact swung / 1/32..1/64T Note Repeat timing
        const double exactStartBeats = juce::jmax(0.0, ev.startBeats);
        const double exactLenBeats = juce::jmax(1.0 / 96.0, ev.lengthBeats);
        projectState->addNote(juce::jlimit(0, 127, ev.midiNote),
                              exactStartBeats,
                              exactLenBeats,
                              juce::jlimit(1, 127, ev.velocity),
                              targetTrack);

        if (ev.fromStoppedClock)
        {
            const double stepBeats = mmg::MpcNoteRepeatEngine::getDivisionBeats(
                audioEngine.getMpcNoteRepeatEngine().getDivision());
            maxStoppedAdvanceBeat = juce::jmax(maxStoppedAdvanceBeat, exactStartBeats + juce::jmax(stepBeats, exactLenBeats));
        }
    }

    if (maxStoppedAdvanceBeat >= 0.0 && !audioEngine.isPlaying())
    {
        const double secondsPerBeat = getSecondsPerBeat();
        if (secondsPerBeat > 0.0)
        {
            playheadPosition = maxStoppedAdvanceBeat * secondsPerBeat;
            audioEngine.setPlaybackPosition(playheadPosition, false);
            listeners.call(&PianoRollComponent::Listener::pianoRollSeekRequested, playheadPosition);

            if (!embeddedMode && getWidth() > getEffectiveKeyWidth() + 40)
            {
                const float px = timeToX(playheadPosition);
                if (px > (float)getWidth() - 36.0f)
                {
                    const double visibleSeconds = (double)(getWidth() - getEffectiveKeyWidth()) / (100.0 * (double)hZoom);
                    scrollX = juce::jmax(0.0, playheadPosition - visibleSeconds * 0.25);
                }
            }
        }
    }

    repaint();
}

void PianoRollComponent::quantizeActiveTrackNotes(mmg::MpcNoteRepeatDivision division, double swingPercent)
{
    if (projectState == nullptr)
        return;

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (!notesNode.isValid())
        return;

    const int targetTrack = juce::jmax(0, getActiveEditTrackIndex());
    juce::Array<juce::ValueTree> targets;

    if (!selectedNotes.isEmpty())
    {
        for (const auto& sel : selectedNotes)
        {
            if (sel.isValid() && sel.isAChildOf(notesNode))
                targets.add(sel);
        }
    }
    else
    {
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            auto child = notesNode.getChild(i);
            if (child.hasType(Project::IDs::NOTE) && (int)child.getProperty(Project::IDs::channel) == targetTrack)
                targets.add(child);
        }
    }

    if (targets.isEmpty())
        return;

    projectState->getUndoManager().beginNewTransaction("MPC Timing Correct");
    for (auto& node : targets)
    {
        const double rawStart = (double)node.getProperty(Project::IDs::start, 0.0);
        const int noteNum = (int)node.getProperty(Project::IDs::noteNumber, 60);
        const double quantized = mmg::MpcNoteRepeatEngine::quantizeBeatWithSwing(rawStart, division, swingPercent);
        if (std::abs(quantized - rawStart) > 1.0e-6)
            projectState->moveNote(node, quantized, noteNum);
    }

    repaint();
}

void PianoRollComponent::updateToolbarButtonStyles()
{
    const bool singleTrackMode = (soloedTrack >= 0);
    ghostNotesButton.setEnabled(singleTrackMode);
    ghostNotesButton.setToggleState(showGhostNotes, juce::dontSendNotification);

    const bool ghostActive = singleTrackMode && showGhostNotes;
    ghostNotesButton.setColour(juce::TextButton::buttonColourId,
                               ghostActive ? AppColours::mpcAccent.withAlpha(0.22f) : AppColours::mpcControlRaised);
    ghostNotesButton.setColour(juce::TextButton::buttonOnColourId,
                               ghostActive ? AppColours::mpcAccent.withAlpha(0.28f) : AppColours::mpcControlRaised);
    ghostNotesButton.setColour(juce::TextButton::textColourOffId,
                               singleTrackMode ? AppColours::textSecondary : AppColours::textDisabled);
    ghostNotesButton.setColour(juce::TextButton::textColourOnId,
                               singleTrackMode ? AppColours::mpcAccentStrong : AppColours::textDisabled);

    padDeckToggleButton.setToggleState(padDeckVisible, juce::dontSendNotification);
    padDeckToggleButton.setColour(juce::TextButton::buttonColourId,
                                  padDeckVisible ? AppColours::mpcAmber.withAlpha(0.24f) : AppColours::mpcControlRaised);
    padDeckToggleButton.setColour(juce::TextButton::buttonOnColourId,
                                  padDeckVisible ? AppColours::mpcAmber.withAlpha(0.30f) : AppColours::mpcControlRaised);
    padDeckToggleButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    padDeckToggleButton.setColour(juce::TextButton::textColourOnId, AppColours::mpcAmber);

    auto styleMiniButton = [](juce::TextButton& btn)
    {
        btn.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::buttonOnColourId, AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
    };
    styleMiniButton(vZoomOutButton);
    styleMiniButton(vZoomInButton);
    styleMiniButton(zoomOutButton);
    styleMiniButton(zoomFitButton);
    styleMiniButton(zoomInButton);

    followPlayheadButton.setToggleState(followPlayhead, juce::dontSendNotification);
    followPlayheadButton.setColour(juce::TextButton::buttonColourId,
                                   followPlayhead ? AppColours::primary.withAlpha(0.26f) : AppColours::mpcControlRaised);
    followPlayheadButton.setColour(juce::TextButton::buttonOnColourId,
                                   followPlayhead ? AppColours::primary.withAlpha(0.32f) : AppColours::mpcControlRaised);
    followPlayheadButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    followPlayheadButton.setColour(juce::TextButton::textColourOnId, AppColours::primary.brighter(0.35f));
}

void PianoRollComponent::setAuditionTrackIndex(int trackIndex)
{
    if (trackIndex < 0)
        return;

    // Only affects key audition when we're not explicitly soloing a track.
    lastAuditionTrackIndex = trackIndex;
    repaint();
}

void PianoRollComponent::setDrumMode(bool enabled)
{
    if (drumMode == enabled)
        return;
    drumMode = enabled;
    repaint();
}

void PianoRollComponent::setMpcPadMode(bool enabled)
{
    if (mpcPadMode == enabled)
        return;

    mpcPadMode = enabled;

    if (!embeddedMode)
    {
        if (mpcPadMode)
        {
            if (!hasSavedVZoomBeforeMpcMode)
            {
                savedVZoomBeforeMpcMode = vZoom;
                hasSavedVZoomBeforeMpcMode = true;
            }
            if (vZoom < 2.5f)
                vZoom = 2.6f; // 12 * 2.6 = 31.2 px per row (crisp 2-line pad rows)

            // Center on mapped pad range when track has no notes yet so A01..A16 are visible immediately.
            bool trackHasNotes = false;
            for (const auto& n : notes)
            {
                if (soloedTrack < 0 || n.trackIndex == soloedTrack)
                {
                    trackHasNotes = true;
                    break;
                }
            }
            if (!trackHasNotes)
            {
                const auto& sampler = audioEngine.getMpcPadSamplerForTrack(getActiveAudioTrackIndex());
                int minPadNote = 127;
                int maxPadNote = 0;
                for (int p = 0; p < mmg::MpcPadSampler::numPads; ++p)
                {
                    const int mn = sampler.getPadConfig(p).midiNote;
                    if (mn >= minNote && mn <= maxNote)
                    {
                        minPadNote = juce::jmin(minPadNote, mn);
                        maxPadNote = juce::jmax(maxPadNote, mn);
                    }
                }
                scrollY = clampScrollY((minPadNote <= maxPadNote) ? ((minPadNote + maxPadNote) / 2) : 43);
            }
            else
            {
                scrollY = clampScrollY(scrollY);
            }
        }
        else if (hasSavedVZoomBeforeMpcMode)
        {
            vZoom = juce::jlimit(0.5f, 4.0f, savedVZoomBeforeMpcMode);
            hasSavedVZoomBeforeMpcMode = false;
            scrollY = clampScrollY(scrollY);
        }
    }

    resized();
    updateScrollBars();
    repaint();
}

juce::String PianoRollComponent::getGmDrumNameForNote(int noteNumber)
{
    switch (noteNumber)
    {
        case 35: return "Acoustic Bass Drum";
        case 36: return "Kick";
        case 37: return "Rimshot";
        case 38: return "Snare";
        case 39: return "Clap";
        case 40: return "Snare (Alt)";
        case 41: return "Low Tom";
        case 42: return "Closed Hat";
        case 43: return "High Floor Tom";
        case 44: return "Pedal Hat";
        case 45: return "Low Tom (Alt)";
        case 46: return "Open Hat";
        case 47: return "Mid Tom";
        case 48: return "Hi Mid Tom";
        case 49: return "Crash";
        case 50: return "High Tom";
        case 51: return "Ride";
        case 52: return "China";
        case 54: return "Tambourine";
        case 55: return "Splash";
        case 56: return "Cowbell";
        case 57: return "Crash 2";
        case 59: return "Ride 2";
        case 60: return "Hi Bongo";
        case 61: return "Low Bongo";
        case 62: return "Mute Conga";
        case 63: return "Open Conga";
        case 64: return "Low Conga";
        default: return {};
    }
}

juce::String PianoRollComponent::formatMpcPadCode(int padIndex, int bankIndex)
{
    const int bank = juce::jlimit(0, 3, bankIndex);
    const char bankChar = static_cast<char>('A' + bank);
    const int padNum = juce::jlimit(1, mmg::MpcPadSampler::numPads, padIndex + 1);
    return juce::String::charToString(bankChar)
        + (padNum < 10 ? "0" : "")
        + juce::String(padNum);
}

juce::String PianoRollComponent::getKeyLabelForNote(int noteNumber) const
{
    if (mpcPadMode)
    {
        const int audioCh = getActiveAudioTrackIndex();
        const auto& sampler = audioEngine.getMpcPadSamplerForTrack(audioCh);
        const int padIdx = sampler.findPadIndexForMidiNote(noteNumber);
        if (padIdx >= 0)
        {
            const juce::String code = formatMpcPadCode(padIdx, audioEngine.getMpcPadBank());
            const auto cfg = sampler.getPadConfig(padIdx);
            const juce::String padName = cfg.name.trim();
            if (padName.isNotEmpty())
                return code + " " + padName;
            return code + " " + MidiNoteEvent::getNoteName(noteNumber);
        }
        return MidiNoteEvent::getNoteName(noteNumber);
    }

    if (drumMode)
    {
        const juce::String gmName = getGmDrumNameForNote(noteNumber);
        if (gmName.isNotEmpty())
            return gmName;
    }

    return MidiNoteEvent::getNoteName(noteNumber);
}

void PianoRollComponent::startPianoKeyPress(int noteNumber, float velocity)
{
    const int clampedNote = juce::jlimit(getEffectiveMinNote(), getEffectiveMaxNote(), noteNumber);
    const float clampedVel = juce::jlimit(0.05f, 1.0f, velocity);
    const int targetTrack = juce::jmax(0, getActiveEditTrackIndex());
    const int audioCh = resolveAudioTrackIndex(targetTrack);

    lastAuditionTrackIndex = targetTrack;
    isPressingPianoKey = true;
    activePianoKeyNote = clampedNote;
    activePianoKeyAudioTrack = audioCh;

    audioEngine.startLiveKeyNote(audioCh, clampedNote, clampedVel);

    if (audioEngine.isRecordingArmed() && projectState != nullptr)
    {
        const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
        const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
        const double effectiveBpm = bpm * rate;
        const bool playing = audioEngine.isPlaying();
        auto& nr = audioEngine.getMpcNoteRepeatEngine();

        double startBeat = 0.0;
        if (playing)
        {
            const double rawBeat = computeCompensatedLiveBeat();
            startBeat = nr.isQuantizeEnabled()
                ? mmg::MpcNoteRepeatEngine::quantizeBeatWithSwing(rawBeat, nr.getDivision(), nr.getSwingPercent())
                : rawBeat;
        }
        else
        {
            startBeat = getStepRecordAnchorBeat();
        }

        int mappedPad = -1;
        double maxSliceBeats = 0.0;
        bool isGated = true;
        const auto& trackSampler = audioEngine.getMpcPadSamplerForTrack(audioCh);
        if (mpcPadMode || audioEngine.isTrackMpcSampleOnly(audioCh) || trackSampler.hasAnyCustomSamples())
        {
            mappedPad = trackSampler.findPadIndexForMidiNote(clampedNote);
            if (mappedPad >= 0 && trackSampler.hasCustomSample(mappedPad))
            {
                const double sliceSec = trackSampler.getPadSliceDurationSeconds(mappedPad);
                if (sliceSec > 0.0)
                    maxSliceBeats = sliceSec * (effectiveBpm / 60.0);
                isGated = (trackSampler.getPadConfig(mappedPad).playMode == mmg::MpcPadPlayMode::NoteOn);
            }
        }

        activePianoKeyHold.active = true;
        activePianoKeyHold.midiNote = clampedNote;
        activePianoKeyHold.velocity = juce::jlimit(1, 127, static_cast<int>(std::round(clampedVel * 127.0f)));
        activePianoKeyHold.mappedPadIndex = mappedPad;
        activePianoKeyHold.audioTrackIndex = audioCh;
        activePianoKeyHold.startBeat = juce::jmax(0.0, startBeat);
        activePianoKeyHold.pressWallSeconds = juce::Time::getMillisecondCounterHiRes() * 0.001;
        activePianoKeyHold.maxDurationBeats = maxSliceBeats;
        activePianoKeyHold.isGatedPlayMode = isGated;
        activePianoKeyHold.startedWhilePlaying = playing;
    }

    repaint();
}

void PianoRollComponent::finishPianoKeyPress(bool clearPressState)
{
    if (activePianoKeyNote >= 0 && activePianoKeyAudioTrack >= 0)
        audioEngine.stopLiveKeyNote(activePianoKeyAudioTrack, activePianoKeyNote);

    if (activePianoKeyHold.active)
    {
        const auto hold = activePianoKeyHold;
        activePianoKeyHold.active = false;

        const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
        const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
        const double nowWall = juce::Time::getMillisecondCounterHiRes() * 0.001;
        double rawHeldBeats = juce::jmax(0.0, (nowWall - hold.pressWallSeconds) * ((bpm * rate) / 60.0));

        if (hold.startedWhilePlaying && audioEngine.isPlaying())
        {
            const double curBeat = computeCompensatedLiveBeat();
            if (curBeat >= hold.startBeat)
                rawHeldBeats = curBeat - hold.startBeat;
        }

        const double finalBeats = mmg::MpcPadSampler::computeHeldRecordedDurationBeats(
            rawHeldBeats,
            getGridStepBeats(),
            hold.maxDurationBeats,
            hold.isGatedPlayMode);

        commitHeldRecordedNote(hold.midiNote,
                               hold.velocity,
                               hold.startBeat,
                               finalBeats,
                               !hold.startedWhilePlaying,
                               "Piano Key Note");
    }

    activePianoKeyNote = -1;
    activePianoKeyAudioTrack = -1;
    if (clearPressState)
        isPressingPianoKey = false;
    repaint();
}

void PianoRollComponent::setTrackCount(int count)
{
    // Force reassign track colors to ensure dropdown shows all tracks
    if (count > 0)
    {
        assignTrackColors(count);
        updateTrackList();
    }
}

juce::Colour PianoRollComponent::getTrackColour(int trackIndex) const
{
    if (trackIndex >= 0 && trackIndex < trackColors.size())
        return trackColors[trackIndex];
    return AppColours::primary;
}

void PianoRollComponent::assignTrackColors(int numTracks)
{
    // Always update to match requested count
    if (numTracks == trackColors.size()) return;
    
    trackColors.clear();
    trackVisible.clear();
    
    juce::Array<juce::Colour> palette = {
        juce::Colour(0xFFE91E63), juce::Colour(0xFF2196F3), juce::Colour(0xFF4CAF50),
        juce::Colour(0xFFFF9800), juce::Colour(0xFF9C27B0), juce::Colour(0xFF00BCD4),
        juce::Colour(0xFFFFEB3B), juce::Colour(0xFFF44336),
    };
    
    for (int i = 0; i < numTracks; ++i)
    {
        trackColors.add(palette[i % palette.size()]);
        trackVisible.add(true);
    }
}

void PianoRollComponent::updateTrackList()
{
    // Don't rebuild if menu is open
    if (trackSelector.isPopupActive()) return;
    
    const int numTracks = trackColors.size();
    auto mixerNode = projectState ? projectState->getMixerNode() : juce::ValueTree();

    juce::StringArray newLabels;
    juce::Array<bool> isAudioFlags;
    newLabels.ensureStorageAllocated(numTracks);
    isAudioFlags.ensureStorageAllocated(numTracks);

    for (int i = 0; i < numTracks; ++i)
    {
        juce::String name = "Track " + juce::String(i + 1);
        bool isAudio = false;
        bool isNeuralStem = false;

        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (child.hasType(Project::IDs::TRACK) && (int)child.getProperty(Project::IDs::index) == i)
                {
                    juce::String trackName = child.getProperty(Project::IDs::name);
                    if (trackName.isNotEmpty())
                        name = juce::String(i + 1) + ". " + trackName;

                    isAudio = Project::ProjectState::isAudioTrack(child);
                    if (isAudio)
                    {
                        const auto lowerName = trackName.toLowerCase();
                        if (lowerName.contains("stem") || lowerName.contains("neural"))
                        {
                            isNeuralStem = true;
                        }
                        else
                        {
                            auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
                            if (clipsNode.isValid())
                            {
                                for (const auto& clipChild : clipsNode)
                                {
                                    if (!clipChild.hasType(Project::IDs::AUDIO_CLIP))
                                        continue;
                                    const auto clipPath = clipChild.getProperty(Project::IDs::path).toString().toLowerCase();
                                    if (clipPath.contains("neural_stem_"))
                                    {
                                        isNeuralStem = true;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
            }
        }

        if (isAudio)
            name = (isNeuralStem ? "[STEM] " : "[AUD] ") + name;

        newLabels.add(name);
        isAudioFlags.add(isAudio);
    }

    // Clamp active track if track count shrank
    if (soloedTrack >= numTracks && numTracks > 0)
        soloedTrack = 0;

    const bool needsRebuild = (newLabels != lastTrackSelectorLabels)
                           || (trackSelector.indexOfItemId(1) < 0);
    if (needsRebuild)
    {
        lastTrackSelectorLabels = newLabels;
        trackSelector.clear(juce::dontSendNotification);

        // Group MIDI tracks first, then Audio / Stems section, preserving exact IDs (trackIdx + 2)
        int midiAdded = 0;
        int audioCount = 0;
        for (int i = 0; i < numTracks; ++i)
        {
            if (isAudioFlags[i])
            {
                ++audioCount;
            }
            else
            {
                trackSelector.addItem(newLabels[i], i + 2);
                ++midiAdded;
            }
        }

        if (audioCount > 0)
        {
            if (midiAdded > 0)
                trackSelector.addSeparator();
            trackSelector.addSectionHeading("Audio / Stems");
            for (int i = 0; i < numTracks; ++i)
            {
                if (isAudioFlags[i])
                    trackSelector.addItem(newLabels[i], i + 2);
            }
        }

        if (numTracks > 0)
            trackSelector.addSeparator();
        trackSelector.addItem("All Tracks (Overlay)", 1);
    }
    
    // Restore / synchronize selection
    if (soloedTrack == -1)
        trackSelector.setSelectedId(1, juce::dontSendNotification);
    else if (soloedTrack >= 0 && soloedTrack < numTracks)
        trackSelector.setSelectedId(soloedTrack + 2, juce::dontSendNotification);

    updateToolbarButtonStyles();
}

juce::String PianoRollComponent::getTrackSelectorLabelForTrack(int trackIndex) const
{
    const int targetId = (trackIndex < 0) ? 1 : (trackIndex + 2);
    const int idx = trackSelector.indexOfItemId(targetId);
    return (idx >= 0) ? trackSelector.getItemText(idx) : juce::String();
}

//==============================================================================
void PianoRollComponent::paint(juce::Graphics& g)
{
    if (!embeddedMode && audioInspectorOverlayMode)
    {
        g.fillAll(AppColours::background);
        drawStandaloneToolbar(g);
        return;
    }

    drawBackground(g);
    drawGridLines(g);
    drawLoopRegion(g);  // Draw loop region behind notes
    drawNotes(g);
    
    if (isSelecting)
        drawSelectionRect(g);
        
    // Only draw piano keys when NOT in embedded mode
    if (!embeddedMode)
        drawPianoKeys(g);

    drawTimeRuler(g);        // Bar:Beat timeline ruler above grid
    drawLoopBrackets(g);     // Loop bracket caps visible on top of ruler
    drawPlayhead(g);         // Playhead over ruler + grid
    drawStandaloneToolbar(g); // Dedicated top toolbar (Track Focus, Ghost, 16 Pads, Zoom, Follow)

    // Cleanly fill standalone scrollbar corner & bottom-left key footer
    if (shouldShowScrollBars())
    {
        const int sb = scrollBarThickness;
        const int keyW = getEffectiveKeyWidth();
        g.setColour(AppColours::surfaceAlt);
        g.fillRect(0, getHeight() - sb, keyW, sb);
        g.setColour(AppColours::surfaceRaised);
        g.fillRect(getWidth() - sb, getHeight() - sb, sb, sb);
        g.fillRect(getWidth() - sb, getEffectiveToolbarHeight(), sb, getEffectiveRulerHeight());
        g.setColour(AppColours::border);
        g.drawHorizontalLine(getHeight() - sb, 0.0f, static_cast<float>(getWidth()));
        g.drawVerticalLine(getWidth() - sb, static_cast<float>(getEffectiveToolbarHeight()), static_cast<float>(getHeight()));
    }
    
    if (hoveredNote != nullptr)
        drawNoteTooltip(g);
}

void PianoRollComponent::drawStandaloneToolbar(juce::Graphics& g)
{
    const int toolbarHeight = getEffectiveToolbarHeight();
    if (toolbarHeight <= 0)
        return;

    auto bar = getLocalBounds().removeFromTop(toolbarHeight);
    g.setColour(AppColours::surfaceRaised);
    g.fillRect(bar);

    g.setColour(AppColours::border);
    g.drawHorizontalLine(bar.getBottom() - 1, (float)bar.getX(), (float)bar.getRight());

    // Active track color swatch on far left
    const int swatchX = 8;
    const int swatchY = (toolbarHeight - 10) / 2;
    const auto activeCol = audioInspectorOverlayMode
        ? AppColours::mpcAccent
        : ((soloedTrack >= 0) ? getTrackColour(soloedTrack) : AppColours::primary);
    g.setColour(activeCol);
    g.fillRoundedRectangle((float)swatchX, (float)swatchY, 10.0f, 10.0f, 3.0f);
    g.setColour(activeCol.brighter(0.35f));
    g.drawRoundedRectangle((float)swatchX, (float)swatchY, 10.0f, 10.0f, 3.0f, 1.0f);

    // Subtle "Track" label next to swatch when width allows (hidden in narrow split mode)
    if (getWidth() >= 340)
    {
        g.setColour(AppColours::textSecondary);
        g.setFont(11.0f);
        g.drawText("Track", 22, 0, 38, toolbarHeight, juce::Justification::centredLeft, false);
    }

    // Compact mode status between left and right toolbar clusters (only if clean space exists)
    const int leftEdge = (audioInspectorOverlayMode ? trackSelector.getRight() : padDeckToggleButton.getRight()) + 10;
    const int rightEdge = audioInspectorOverlayMode
        ? (getWidth() - 10)
        : (vZoomOutButton.isVisible() ? (vZoomOutButton.getX() - 10) : (getWidth() - 10));
    if (rightEdge - leftEdge > 95)
    {
        juce::String modeHint;
        if (audioInspectorOverlayMode)
            modeHint = "Audio / Stem Inspector";
        else if (soloedTrack < 0)
            modeHint = "Overlay: All Tracks";
        else if (mpcPadMode)
            modeHint = showGhostNotes ? "Sample Pads - Ghost ON" : "Sample Pads - Solo";
        else if (showGhostNotes)
            modeHint = drumMode ? "Drum Focus - Ghost ON" : "Track Focus - Ghost ON";
        else
            modeHint = drumMode ? "Drum Focus - Solo" : "Track Focus - Solo";

        g.setColour(AppColours::textSecondary.withAlpha(0.75f));
        g.setFont(10.5f);
        g.drawText(modeHint,
                   leftEdge,
                   0,
                   rightEdge - leftEdge,
                   toolbarHeight,
                   juce::Justification::centredRight,
                   true);
    }
}

void PianoRollComponent::drawBackground(juce::Graphics& g)
{
    g.fillAll(AppColours::background);
    
    const auto noteArea = getGridArea();
    juce::Graphics::ScopedSaveState clipState(g);
    g.reduceClipRegion(noteArea);

    float noteHeight = whiteKeyHeight * vZoom;
    int visibleNotes = (int)(noteArea.getHeight() / noteHeight) + 3;
    int startNote = scrollY - visibleNotes / 2;
    
    const int effMinNote = getEffectiveMinNote();
    const int effMaxNote = getEffectiveMaxNote();

    // In embedded mode (inside ArrangementView's horizontal Viewport), pin pitch labels
    // and the subtle vertical playable-range indicator to the visible horizontal slice.
    int visibleLeftX = noteArea.getX();
    int visibleRightX = noteArea.getRight();
    if (embeddedMode)
    {
        if (auto* vp = findParentComponentOfClass<juce::Viewport>())
        {
            if (auto* viewed = vp->getViewedComponent())
            {
                const auto localVis = getLocalArea(viewed, vp->getViewArea());
                visibleLeftX = juce::jmax(noteArea.getX(), localVis.getX());
                visibleRightX = juce::jmin(noteArea.getRight(), localVis.getRight());
            }
        }
    }

    const int activeAudioCh = getActiveAudioTrackIndex();
    const auto& activePadSampler = audioEngine.getMpcPadSamplerForTrack(activeAudioCh);

    for (int i = 0; i < visibleNotes; ++i)
    {
        int noteNum = startNote + i;
        if (noteNum < effMinNote || noteNum > effMaxNote) continue;
        
        float y = noteToY(noteNum);
        bool isBlackKey = juce::MidiMessage::isMidiNoteBlack(noteNum);
        
        g.setColour(isBlackKey ? AppColours::surface.darker(0.1f) : AppColours::surface);
        g.fillRect(noteArea.getX(), (int)y, noteArea.getWidth(), (int)std::ceil(noteHeight));

        if (embeddedMode && noteHeight >= 9.0f)
        {
            const bool isOctaveC = (noteNum % 12 == 0);
            const bool isMappedMpcPad = mpcPadMode && (activePadSampler.findPadIndexForMidiNote(noteNum) >= 0);
            if (isMappedMpcPad || drumMode || isOctaveC || noteNum == effMinNote || noteNum == effMaxNote)
            {
                juce::String label;
                if (mpcPadMode)
                {
                    if (isMappedMpcPad || isOctaveC || noteNum == effMinNote || noteNum == effMaxNote)
                        label = getKeyLabelForNote(noteNum);
                }
                else if (drumMode)
                {
                    label = getGmDrumNameForNote(noteNum);
                    if (label.isEmpty() && isOctaveC)
                        label = MidiNoteEvent::getNoteName(noteNum);
                }
                else
                {
                    label = MidiNoteEvent::getNoteName(noteNum);
                }

                if (label.isNotEmpty())
                {
                    const int labelW = mpcPadMode ? 128 : 56;
                    g.setColour(AppColours::textSecondary.withAlpha((isOctaveC || isMappedMpcPad) ? 0.68f : 0.45f));
                    g.setFont(juce::jmin(9.5f, noteHeight - 1.5f));
                    g.drawText(label, visibleLeftX + 4, (int)y, labelW, (int)noteHeight,
                               juce::Justification::centredLeft, true);
                }
            }
        }
    }

    // Subtle vertical playable-range indicator on the visible right edge in embedded mode
    // so users immediately see that full playable keys are scrollable above/below.
    if (embeddedMode && visibleRightX - visibleLeftX > 80 && effMaxNote > effMinNote && getHeight() > 24)
    {
        const float totalKeys = (float)(effMaxNote - effMinNote + 1);
        const float visibleKeySpan = juce::jmin(totalKeys, (float)getHeight() / juce::jmax(1.0f, noteHeight));
        if (visibleKeySpan < totalKeys - 0.5f)
        {
            const float trackTop = 4.0f;
            const float trackH = (float)getHeight() - 8.0f;
            const float thumbFrac = juce::jlimit(0.10f, 1.0f, visibleKeySpan / totalKeys);
            const float thumbH = juce::jmax(14.0f, trackH * thumbFrac);

            const float topVisibleNote = juce::jlimit((float)effMinNote, (float)effMaxNote,
                                                      (float)scrollY + visibleKeySpan * 0.5f);
            const float maxScrollSpan = juce::jmax(1.0f, totalKeys - visibleKeySpan);
            const float posFrac = juce::jlimit(0.0f, 1.0f, ((float)effMaxNote - topVisibleNote) / maxScrollSpan);
            const float thumbY = trackTop + posFrac * (trackH - thumbH);

            const float barX = (float)(visibleRightX - 7);
            g.setColour(AppColours::background.withAlpha(0.35f));
            g.fillRoundedRectangle(barX, trackTop, 4.0f, trackH, 2.0f);
            g.setColour(AppColours::textSecondary.withAlpha(0.45f));
            g.fillRoundedRectangle(barX, thumbY, 4.0f, thumbH, 2.0f);
        }
    }
}

void PianoRollComponent::drawTimeRuler(juce::Graphics& g)
{
    const int keyWidth = getEffectiveKeyWidth();
    const int toolbarHeight = getEffectiveToolbarHeight();
    const int rulerHeight = getEffectiveRulerHeight();
    
    // Skip drawing ruler in embedded mode - ArrangementView has its own timeline ruler
    if (rulerHeight <= 0)
        return;
    
    const int rightLimit = juce::jmax(keyWidth, getWidth() - getEffectiveVScrollBarWidth());
    auto rulerBounds = juce::Rectangle<int>(0, toolbarHeight, rightLimit, rulerHeight);
    
    // Background
    g.setColour(AppColours::surface.darker(0.1f));
    g.fillRect(rulerBounds);
    
    // Border at bottom
    g.setColour(AppColours::border);
    g.drawHorizontalLine(rulerBounds.getBottom() - 1, (float)rulerBounds.getX(), (float)rulerBounds.getRight());
    
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return;

    const int gridDiv = getGridDivisionsPerBeat();
    const int denom = 4 * juce::jmax(1, gridDiv);
    const juce::String gridLabel = "Grid: 1/" + juce::String(denom);
    const auto gridPill = getRulerGridBadgeBounds();
    const int labelClipRight = juce::jmax(keyWidth, gridPill.getX() - 4);

    const float pixelsPerBeat = (float)(secondsPerBeat * (double)(100.0f * hZoom));
    const float pixelsPerBar = pixelsPerBeat * 4.0f;
    const bool showBeatNumbers = pixelsPerBeat >= 65.0f;
    
    // Calculate visible time range
    const double startTime = juce::jmax(0.0, scrollX);
    const double endTime = scrollX + static_cast<double>(juce::jmax(1, rightLimit - keyWidth)) / (100.0 * static_cast<double>(hZoom));
    
    const double startBeats = startTime / secondsPerBeat;
    const double endBeats = endTime / secondsPerBeat;
    const int startSub = juce::jmax(0, (int)std::floor(startBeats * (double)gridDiv) - gridDiv * 4);
    const int endSub = (int)std::ceil(endBeats * (double)gridDiv) + gridDiv * 4;

    const int barSubDiv = gridDiv * 4;
    const float pixelsPerSubdivision = (gridDiv > 0) ? (pixelsPerBeat / (float)gridDiv) : pixelsPerBeat;
    const bool showFractionLabels = (pixelsPerSubdivision >= 22.0f);

    // Keep bar/beat/fraction labels from colliding.
    const int labelBandH = juce::jmax(1, rulerHeight / 2);
    const int fractionLabelY = rulerBounds.getY();
    const int beatLabelY = rulerBounds.getY() + labelBandH;

    const juce::Font barFont(juce::FontOptions(13.0f, juce::Font::bold)); // ~3px larger than beat numbers
    const juce::Font beatFont(juce::FontOptions(10.0f));
    const juce::Font fracFont(juce::FontOptions(9.0f));

    // Power-of-2 bar-label stride + hard right-edge collision guard (prevents 28/29 overlap)
    const int maxVisibleBar = juce::jmax(1, (endSub / juce::jmax(1, barSubDiv)) + 1);
    const float maxBarTextW = std::ceil(juce::GlyphArrangement::getStringWidth(barFont, juce::String(juce::jmax(99, maxVisibleBar))));
    const float minBarSpacingPx = juce::jmax(32.0f, maxBarTextW + 10.0f);
    const int barLabelStep = computeBarLabelStep(pixelsPerBar, minBarSpacingPx);

    // Avoid too-dense fraction labels when grid is 1/16+.
    const int minSubLabelStep = (gridDiv >= 4) ? juce::jmax(1, gridDiv / 2) : 1; // cap at 1/8 in 4/4
    const int computedLabelStep = (pixelsPerSubdivision > 0.0f)
        ? juce::jmax(1, (int)std::ceil(20.0f / pixelsPerSubdivision))
        : 1;
    const int subLabelStep = juce::jmin(barSubDiv, juce::jmax(minSubLabelStep, computedLabelStep));

    auto formatBarFraction = [barSubDiv](int posInBar) -> juce::String
    {
        if (posInBar <= 0 || barSubDiv <= 0)
            return {};

        const int gcd = juce::jmax(1, std::gcd(posInBar, barSubDiv));
        const int num = posInBar / gcd;
        const int den = barSubDiv / gcd;
        return juce::String(num) + "/" + juce::String(den);
    };

    float lastBarLabelRightX = -1.0e9f;
    float lastFractionLabelX = -1.0e9f;
    auto canDrawFractionLabelAt = [&lastFractionLabelX](float x) -> bool
    {
        constexpr float minLabelSpacingPx = 26.0f;
        if (x - lastFractionLabelX < minLabelSpacingPx)
            return false;
        lastFractionLabelX = x;
        return true;
    };

    {
        juce::Graphics::ScopedSaveState rulerClip(g);
        g.reduceClipRegion(juce::Rectangle<int>(keyWidth, rulerBounds.getY(),
                                                juce::jmax(0, labelClipRight - keyWidth),
                                                rulerBounds.getHeight()));

        for (int subIndex = startSub; subIndex <= endSub; ++subIndex)
        {
            const double time = ((double)subIndex / (double)gridDiv) * secondsPerBeat;
            const float x = timeToX(time);
            if (x < (float)keyWidth || x > (float)labelClipRight)
                continue;

            const bool isBar = (subIndex % (gridDiv * 4)) == 0;
            const bool isBeat = (subIndex % gridDiv) == 0;
            
            if (isBar)
            {
                // Bar marker - tall line
                g.setColour(AppColours::textPrimary);
                g.drawVerticalLine((int)x, (float)rulerBounds.getY() + 10, (float)rulerBounds.getBottom());
                
                const int barIndex = subIndex / (gridDiv * 4);
                if ((barIndex % barLabelStep) == 0)
                {
                    const juce::String barText = juce::String(barIndex + 1);
                    const float labelW = std::ceil(juce::GlyphArrangement::getStringWidth(barFont, barText)) + 4.0f;
                    const float labelLeft = x + 3.0f;
                    const float labelRight = labelLeft + labelW;
                    if (labelLeft >= lastBarLabelRightX + 4.0f && labelRight <= static_cast<float>(labelClipRight))
                    {
                        g.setFont(barFont);
                        g.setColour(AppColours::textPrimary.withAlpha(0.95f));
                        g.drawText(barText,
                                   static_cast<int>(labelLeft),
                                   fractionLabelY,
                                   static_cast<int>(labelW),
                                   labelBandH,
                                   juce::Justification::centredLeft,
                                   false);
                        lastBarLabelRightX = labelRight;
                    }
                }
            }
            else if (isBeat)
            {
                // Beat marker - short line
                g.setColour(AppColours::textSecondary.withAlpha(0.5f));
                g.drawVerticalLine((int)x, (float)rulerBounds.getBottom() - 6, (float)rulerBounds.getBottom());

                if (showBeatNumbers && (x + 18.0f) <= static_cast<float>(labelClipRight))
                {
                    const int beatIndex = (subIndex / gridDiv) % 4; // 0..3 in 4/4
                    const juce::String beatText = juce::String(beatIndex + 1);
                    g.setColour(AppColours::textSecondary.withAlpha(0.85f));
                    g.setFont(beatFont);
                    g.drawText(beatText, (int)x + 2, beatLabelY, 16, rulerHeight - labelBandH,
                               juce::Justification::centredLeft);
                }

                const int posInBar = (barSubDiv > 0) ? (subIndex % barSubDiv) : 0;
                if (showFractionLabels && !showBeatNumbers && posInBar > 0 && (posInBar % subLabelStep) == 0
                    && (x + 36.0f) <= static_cast<float>(labelClipRight))
                {
                    const auto frac = formatBarFraction(posInBar);
                    if (frac.isNotEmpty() && canDrawFractionLabelAt(x))
                    {
                        g.setColour(AppColours::textSecondary.withAlpha(0.60f));
                        g.setFont(fracFont);
                        g.drawText(frac, (int)x + 2, fractionLabelY, 34, labelBandH,
                                   juce::Justification::centredLeft);
                    }
                }
            }
            else
            {
                g.setColour(AppColours::textSecondary.withAlpha(0.25f));
                g.drawVerticalLine((int)x, (float)rulerBounds.getBottom() - 3, (float)rulerBounds.getBottom());

                const int posInBar = (barSubDiv > 0) ? (subIndex % barSubDiv) : 0;
                if (showFractionLabels && posInBar > 0 && (posInBar % subLabelStep) == 0
                    && (x + 36.0f) <= static_cast<float>(labelClipRight))
                {
                    const auto frac = formatBarFraction(posInBar);
                    if (frac.isNotEmpty() && canDrawFractionLabelAt(x))
                    {
                        g.setColour(AppColours::textSecondary.withAlpha(0.50f));
                        g.setFont(fracFont);
                        g.drawText(frac, (int)x + 2, fractionLabelY, 34, labelBandH,
                                   juce::Justification::centredLeft);
                    }
                }
            }
        }
    }

    // Opaque right-aligned Grid: 1/X pill (never overlaps bar numbers)
    if (gridPill.getWidth() > 24 && gridPill.getHeight() > 8)
    {
        g.setColour(AppColours::surfaceRaised);
        g.fillRoundedRectangle(gridPill.toFloat(), 3.0f);
        g.setColour(AppColours::border);
        g.drawRoundedRectangle(gridPill.toFloat(), 3.0f, 1.0f);
        g.setColour(AppColours::textSecondary.withAlpha(0.92f));
        g.setFont(11.0f);
        g.drawText(gridLabel, gridPill, juce::Justification::centred, false);
    }
    
    // Draw current position in bar:beat format at left side
    if (!embeddedMode)
    {
        juce::String timeStr = formatBarBeat(playheadPosition);
        g.setColour(AppColours::accent);
        g.setFont(11.0f);
        auto textBounds = juce::Rectangle<int>(rulerBounds.getX(), rulerBounds.getY(), keyWidth, rulerHeight);
        g.fillRect(textBounds);
        g.setColour(AppColours::textPrimary);
        g.drawText(timeStr, textBounds.reduced(4, 0), juce::Justification::centred);
    }
}

void PianoRollComponent::drawPianoKeys(juce::Graphics& g)
{
    const int keyWidth = getEffectiveKeyWidth();
    if (keyWidth <= 0)
        return;

    const int topOffset = getEffectiveTopOffset();
    const int bottomTrim = getEffectiveHScrollBarHeight();
    auto keyArea = getLocalBounds().removeFromLeft(keyWidth).withTrimmedTop(topOffset).withTrimmedBottom(bottomTrim);
    juce::Graphics::ScopedSaveState clipState(g);
    g.reduceClipRegion(keyArea);

    g.setColour(AppColours::surfaceAlt);
    g.fillRect(keyArea);
    
    const float noteHeight = static_cast<float>(whiteKeyHeight) * vZoom;
    const bool twoLineMode = (noteHeight >= 26.0f);
    const int visibleNotes = static_cast<int>(static_cast<float>(keyArea.getHeight()) / juce::jmax(1.0f, noteHeight)) + 3;
    const int startNote = scrollY - visibleNotes / 2;
    
    const int effMinNote = getEffectiveMinNote();
    const int effMaxNote = getEffectiveMaxNote();
    const int activeAudioCh = getActiveAudioTrackIndex();
    const auto& trackSampler = audioEngine.getMpcPadSamplerForTrack(activeAudioCh);
    const int bankIdx = audioEngine.getMpcPadBank();

    for (int i = 0; i < visibleNotes; ++i)
    {
        const int noteNum = startNote + i;
        if (noteNum < effMinNote || noteNum > effMaxNote)
            continue;
        
        const float y = noteToY(noteNum);
        const int rowY = static_cast<int>(y);
        const int rowH = juce::jmax(1, static_cast<int>(std::ceil(noteHeight)));
        const bool isBlackKey = juce::MidiMessage::isMidiNoteBlack(noteNum);
        const bool isPressed = isPressingPianoKey && (activePianoKeyNote == noteNum);

        if (mpcPadMode)
        {
            const int padIdx = trackSampler.findPadIndexForMidiNote(noteNum);
            const bool isMapped = (padIdx >= 0);
            const bool isMuted = isMapped && audioEngine.isMpcPadMutedForTrack(activeAudioCh, padIdx);

            // Flat full-width pad-lane key row (no half-width black-key overlay)
            juce::Colour rowBg = isMapped ? AppColours::mpcControlBg : AppColours::surfaceSunken;
            if (isMuted)
                rowBg = rowBg.darker(0.25f);
            if (isPressed)
                rowBg = AppColours::mpcAmber.interpolatedWith(AppColours::surfaceRaised, 0.45f);

            g.setColour(rowBg);
            g.fillRect(0, rowY, keyWidth - 1, rowH);

            if (isPressed)
            {
                g.setColour(AppColours::mpcAmber);
                g.fillRect(0, rowY, 3, rowH);
            }

            g.setColour(AppColours::border);
            g.drawHorizontalLine(rowY + rowH - 1, 0.0f, static_cast<float>(keyWidth));

            const juce::String noteNameStr = MidiNoteEvent::getNoteName(noteNum);

            if (twoLineMode)
            {
                const int line1H = juce::jmax(12, rowH / 2);
                const int line2Y = rowY + line1H;
                const int line2H = juce::jmax(10, rowH - line1H - 1);

                if (isMapped)
                {
                    const juce::String padCode = formatMpcPadCode(padIdx, bankIdx);
                    const auto cfg = trackSampler.getPadConfig(padIdx);
                    const juce::String sampleName = cfg.name.trim().isNotEmpty() ? cfg.name.trim() : noteNameStr;

                    // Line 1: [A01] accent pill + MIDI note (C1) + optional [M] mute pill
                    const int pillX = 4;
                    const int pillW = 30;
                    const int pillH = juce::jmax(11, juce::jmin(14, line1H - 2));
                    const int pillY = rowY + juce::jmax(1, (line1H - pillH) / 2);
                    const auto pillBg = isMuted ? AppColours::error.withAlpha(0.75f)
                                                : (isPressed ? AppColours::mpcAmber : AppColours::mpcAmber.withAlpha(0.85f));
                    g.setColour(pillBg);
                    g.fillRoundedRectangle(static_cast<float>(pillX), static_cast<float>(pillY),
                                           static_cast<float>(pillW), static_cast<float>(pillH), 3.0f);
                    g.setColour(juce::Colours::black);
                    g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
                    g.drawText(padCode, pillX, pillY, pillW, pillH, juce::Justification::centred, false);

                    int noteLabelRight = keyWidth - 4;
                    if (isMuted)
                    {
                        const int muteW = 20;
                        const int muteX = keyWidth - muteW - 4;
                        g.setColour(AppColours::error.withAlpha(0.90f));
                        g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
                        g.drawText("[M]", muteX, rowY, muteW, line1H, juce::Justification::centredRight, false);
                        noteLabelRight = muteX - 2;
                    }

                    const int noteLabelX = pillX + pillW + 4;
                    g.setColour(isPressed ? juce::Colours::black : AppColours::textSecondary);
                    g.setFont(9.5f);
                    g.drawText(noteNameStr, noteLabelX, rowY, juce::jmax(10, noteLabelRight - noteLabelX), line1H,
                               juce::Justification::centredLeft, true);

                    // Line 2: chop/sample name (crisp 10.5pt, elided only if exceeding lane width)
                    g.setColour(isPressed ? juce::Colours::black
                                          : (isMuted ? AppColours::textDisabled : AppColours::textPrimary));
                    g.setFont(10.5f);
                    g.drawText(sampleName, 5, line2Y, juce::jmax(12, keyWidth - 9), line2H,
                               juce::Justification::centredLeft, true);
                }
                else
                {
                    // Unmapped note in mpcPadMode: Line 1 = note name, Line 2 = Unmapped (NEVER GM Kick/Snare)
                    g.setColour(isPressed ? juce::Colours::black : AppColours::textSecondary);
                    g.setFont(10.0f);
                    g.drawText(noteNameStr, 5, rowY, keyWidth - 9, line1H, juce::Justification::centredLeft, false);

                    g.setColour(isPressed ? juce::Colours::black.withAlpha(0.75f) : AppColours::textDisabled);
                    g.setFont(9.5f);
                    g.drawText("Unmapped", 5, line2Y, keyWidth - 9, line2H, juce::Justification::centredLeft, true);
                }
            }
            else
            {
                // Single-line compact collapse when zoomed out (< 26 px) with zero clipping
                if (isMapped)
                {
                    juce::String line = "[" + formatMpcPadCode(padIdx, bankIdx) + "] ";
                    const auto cfg = trackSampler.getPadConfig(padIdx);
                    line += cfg.name.trim().isNotEmpty() ? cfg.name.trim() : noteNameStr;
                    if (isMuted)
                        line += " [M]";
                    g.setColour(isPressed ? juce::Colours::black
                                          : (isMuted ? AppColours::textDisabled : AppColours::textPrimary));
                    g.setFont(juce::jlimit(8.0f, 10.0f, noteHeight - 2.0f));
                    g.drawText(line, 4, rowY, juce::jmax(8, keyWidth - 7), rowH,
                               juce::Justification::centredLeft, true);
                }
                else if (noteNum % 12 == 0 || noteHeight >= 11.0f)
                {
                    g.setColour(isPressed ? juce::Colours::black : AppColours::textSecondary.withAlpha(0.7f));
                    g.setFont(juce::jlimit(8.0f, 9.5f, noteHeight - 2.0f));
                    g.drawText(noteNameStr, 4, rowY, juce::jmax(8, keyWidth - 7), rowH,
                               juce::Justification::centredLeft, true);
                }
            }
            continue;
        }

        if (drumMode && twoLineMode)
        {
            // Enlarged 2-line GM drum lanes: Line 1 = note name (C1), Line 2 = GM drum name (Kick)
            juce::Colour rowBg = isBlackKey ? AppColours::surfaceSunken : AppColours::surfaceRaised;
            if (isPressed)
                rowBg = AppColours::primary.interpolatedWith(AppColours::surfaceRaised, 0.35f);

            g.setColour(rowBg);
            g.fillRect(0, rowY, keyWidth - 1, rowH);
            g.setColour(AppColours::border);
            g.drawHorizontalLine(rowY + rowH - 1, 0.0f, static_cast<float>(keyWidth));

            const int line1H = juce::jmax(11, rowH / 2);
            const int line2Y = rowY + line1H;
            const int line2H = juce::jmax(10, rowH - line1H - 1);
            const juce::String noteNameStr = MidiNoteEvent::getNoteName(noteNum);
            const juce::String gmName = getGmDrumNameForNote(noteNum);

            g.setColour(isPressed ? juce::Colours::white : AppColours::textSecondary);
            g.setFont(9.5f);
            g.drawText(noteNameStr, 4, rowY, keyWidth - 8, line1H, juce::Justification::centredLeft, false);

            g.setColour(isPressed ? juce::Colours::white
                                  : (gmName.isNotEmpty() ? AppColours::textPrimary : AppColours::textDisabled));
            g.setFont(10.5f);
            g.drawText(gmName.isNotEmpty() ? gmName : noteNameStr,
                       4, line2Y, keyWidth - 8, line2H,
                       juce::Justification::centredLeft, true);
            continue;
        }

        // Standard chromatic / compact drum piano keys with pressed-key highlight
        if (isBlackKey)
        {
            g.setColour(isPressed ? AppColours::primary : juce::Colours::black);
            g.fillRect(0, rowY, blackKeyWidth, rowH);
            if (isPressed)
            {
                g.setColour(AppColours::primary.withAlpha(0.28f));
                g.fillRect(blackKeyWidth, rowY, juce::jmax(0, keyWidth - blackKeyWidth - 1), rowH);
            }
        }
        else
        {
            g.setColour(isPressed ? AppColours::primary.interpolatedWith(juce::Colours::white, 0.35f)
                                  : juce::Colours::white);
            g.fillRect(0, rowY, keyWidth - 1, rowH);
            g.setColour(AppColours::border);
            g.drawHorizontalLine(rowY + rowH - 1, 0.0f, static_cast<float>(keyWidth));
        }

        const int noteInOctave = noteNum % 12;
        if (twoLineMode)
        {
            const int line1H = juce::jmax(11, rowH / 2);
            const int line2Y = rowY + line1H;
            const int line2H = juce::jmax(10, rowH - line1H - 1);
            const int labelX = isBlackKey ? (blackKeyWidth + 3) : 4;
            const int labelW = juce::jmax(10, keyWidth - labelX - 3);
            const juce::String noteNameStr = MidiNoteEvent::getNoteName(noteNum);

            g.setColour(isBlackKey ? juce::Colours::white : juce::Colours::black);
            g.setFont(10.0f);
            g.drawText(noteNameStr, labelX, rowY, labelW, line1H, juce::Justification::centredLeft, true);

            g.setColour(isBlackKey ? juce::Colours::lightgrey : juce::Colours::dimgrey);
            g.setFont(9.0f);
            g.drawText("MIDI " + juce::String(noteNum), labelX, line2Y, labelW, line2H,
                       juce::Justification::centredLeft, true);
        }
        else if (drumMode || noteInOctave == 0 || vZoom >= 1.5f)
        {
            g.setColour(isBlackKey ? juce::Colours::white : juce::Colours::black);
            g.setFont(juce::jlimit(7.5f, 10.0f, noteHeight - 2.0f));

            const juce::String label = getKeyLabelForNote(noteNum);
            const int labelX = isBlackKey ? blackKeyWidth + 2 : 2;
            g.drawText(label, labelX, rowY, juce::jmax(8, keyWidth - labelX - 2), rowH,
                       juce::Justification::centredLeft, true);
        }
    }

    g.setColour(AppColours::border);
    g.drawVerticalLine(keyWidth - 1, static_cast<float>(keyArea.getY()), static_cast<float>(keyArea.getBottom()));
}

void PianoRollComponent::drawGridLines(juce::Graphics& g)
{
    // In embedded mode, ArrangementView draws the unified grid lines
    // to ensure perfect alignment between timeline ruler and track lanes
    if (embeddedMode)
        return;
    
    const auto noteArea = getGridArea();
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0 || noteArea.isEmpty())
        return;

    const float pixelsPerSecond = 100.0f * hZoom;
    const int gridDiv = getGridDivisionsPerBeat();
    
    const double startTime = juce::jmax(0.0, scrollX);
    const double endTime = scrollX + static_cast<double>(noteArea.getWidth()) / static_cast<double>(pixelsPerSecond);
    
    g.setColour(AppColours::border.withAlpha(0.3f));

    const double startBeats = startTime / secondsPerBeat;
    const double endBeats = endTime / secondsPerBeat;
    const int startSub = juce::jmax(0, (int)std::floor(startBeats * (double)gridDiv) - gridDiv * 2);
    const int endSub = (int)std::ceil(endBeats * (double)gridDiv) + gridDiv * 2;

    for (int subIndex = startSub; subIndex <= endSub; ++subIndex)
    {
        const double time = ((double)subIndex / (double)gridDiv) * secondsPerBeat;
        const float x = timeToX(time);
        if (x >= (float)noteArea.getX() && x < (float)noteArea.getRight())
        {
            const bool isBar = (subIndex % (gridDiv * 4)) == 0;
            const bool isBeat = (subIndex % gridDiv) == 0;
            if (isBar)
            {
                g.setColour(AppColours::border.withAlpha(0.6f));
                g.drawVerticalLine((int)x, (float)noteArea.getY(), (float)noteArea.getBottom());
            }
            else if (isBeat)
            {
                g.setColour(AppColours::border.withAlpha(0.25f));
                g.drawVerticalLine((int)x, (float)noteArea.getY(), (float)noteArea.getBottom());
            }
            else
            {
                g.setColour(AppColours::border.withAlpha(0.12f));
                g.drawVerticalLine((int)x, (float)noteArea.getY(), (float)noteArea.getBottom());
            }
        }
    }
}

//==============================================================================
double PianoRollComponent::getSecondsPerBeat() const
{
    if (currentBPM <= 0)
        return 0.0;
    return 60.0 / (double)currentBPM;
}

double PianoRollComponent::computeCompensatedLiveBeat() const
{
    return juce::jmax(0.0, audioEngine.getLiveRecordBeatPosition());
}

int PianoRollComponent::getGridDivisionsPerBeat() const
{
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return 1;

    const float pixelsPerSecond = 100.0f * hZoom;
    const float pixelsPerBeat = (float)(secondsPerBeat * (double)pixelsPerSecond);

    // 1 = quarter notes, 2 = eighth notes, 4 = sixteenth notes
    // Lower thresholds so 1/16 becomes reachable without extreme zoom.
    if (pixelsPerBeat >= 90.0f) return 4;
    if (pixelsPerBeat >= 50.0f)  return 2;
    return 1;
}

double PianoRollComponent::snapBeatsToGrid(double beats) const
{
    const int gridDiv = getGridDivisionsPerBeat();
    if (gridDiv <= 1)
        return std::round(beats);
    return std::round(beats * (double)gridDiv) / (double)gridDiv;
}

void PianoRollComponent::drawLoopRegion(juce::Graphics& g)
{
    if (!hasLoopRegion())
        return;
    
    const auto gridArea = getGridArea();
    if (gridArea.isEmpty())
        return;

    float startX = timeToX(loopRegionStart);
    float endX = timeToX(loopRegionEnd);
    
    // Clamp to visible grid area
    startX = juce::jmax(startX, static_cast<float>(gridArea.getX()));
    endX = juce::jmin(endX, static_cast<float>(gridArea.getRight()));
    
    if (endX <= startX)
        return;
    
    // Draw loop region background (semi-transparent cyan) in the note grid below toolbar+ruler
    const float loopTop = static_cast<float>(gridArea.getY());
    const float loopBottom = static_cast<float>(gridArea.getBottom());
    const float loopH = juce::jmax(0.0f, loopBottom - loopTop);
    juce::Colour loopColour = juce::Colour(0xFF00BCD4);  // Cyan
    g.setColour(loopColour.withAlpha(0.1f));
    g.fillRect(startX, loopTop, endX - startX, loopH);
    
    // Draw loop region borders
    g.setColour(loopColour.withAlpha(0.6f));
    g.drawLine(startX, loopTop, startX, loopBottom, 2.0f);
    g.drawLine(endX, loopTop, endX, loopBottom, 2.0f);
}

void PianoRollComponent::drawLoopBrackets(juce::Graphics& g)
{
    if (!hasLoopRegion())
        return;

    float startX = timeToX(loopRegionStart);
    float endX = timeToX(loopRegionEnd);

    const int keyWidth = getEffectiveKeyWidth();
    const int rightLimit = getWidth() - getEffectiveVScrollBarWidth();
    startX = juce::jmax(startX, static_cast<float>(keyWidth));
    endX = juce::jmin(endX, static_cast<float>(rightLimit));
    if (endX <= startX)
        return;

    // Draw loop brackets at the top of the time ruler (or top of component in embedded mode)
    const float loopTop = (float)getEffectiveToolbarHeight();
    const float bracketHeight = 8.0f;
    const float bracketWidth = 5.0f;
    const juce::Colour loopColour(0xFF00BCD4);

    g.setColour(loopColour.withAlpha(0.85f));

    // Start bracket [
    g.drawLine(startX, loopTop, startX, loopTop + bracketHeight, 2.0f);
    g.drawLine(startX, loopTop, startX + bracketWidth, loopTop, 2.0f);
    g.drawLine(startX, loopTop + bracketHeight, startX + bracketWidth, loopTop + bracketHeight, 2.0f);

    // End bracket ]
    g.drawLine(endX, loopTop, endX, loopTop + bracketHeight, 2.0f);
    g.drawLine(endX, loopTop, endX - bracketWidth, loopTop, 2.0f);
    g.drawLine(endX, loopTop + bracketHeight, endX - bracketWidth, loopTop + bracketHeight, 2.0f);
}

void PianoRollComponent::drawNotes(juce::Graphics& g)
{
    const float noteHeight = whiteKeyHeight * vZoom;
    const auto gridArea = getGridArea();
    if (gridArea.isEmpty())
        return;
    const int keyWidth = gridArea.getX();
    const int topOffset = gridArea.getY();
    const int rightLimit = gridArea.getRight();
    const int bottomLimit = gridArea.getBottom();

    juce::Graphics::ScopedSaveState clipState(g);
    g.reduceClipRegion(gridArea);

    // Pass 1 (Standalone single-track mode): draw translucent non-editable Ghost Notes
    // from other tracks underneath the active track's notes for harmonic/rhythmic reference.
    if (!embeddedMode && soloedTrack >= 0 && showGhostNotes)
    {
        for (const auto& note : notes)
        {
            if (note.trackIndex == soloedTrack)
                continue;
            if (!isTrackVisible(note.trackIndex))
                continue;

            float x = timeToX(note.startTime);
            const float endX = timeToX(note.endTime);
            const float y = noteToY(note.noteNumber);
            float width = juce::jmax(2.0f, endX - x);

            if (endX < keyWidth || x > rightLimit) continue;
            if (y + noteHeight < topOffset || y > bottomLimit) continue;

            if (x < keyWidth)
            {
                width -= (keyWidth - x);
                x = (float)keyWidth;
            }

            const auto ghostBase = getTrackColour(note.trackIndex).interpolatedWith(AppColours::textSecondary, 0.55f);
            juce::Rectangle<float> ghostRect(x, y + 1.5f, juce::jmax(2.0f, width), juce::jmax(2.0f, noteHeight - 3.0f));
            g.setColour(ghostBase.withAlpha(0.16f));
            g.fillRoundedRectangle(ghostRect, 2.0f);
            g.setColour(ghostBase.withAlpha(0.28f));
            g.drawRoundedRectangle(ghostRect, 2.0f, 0.85f);
        }
    }

    // Pass 2: Active track (or All Tracks Overlay) editable notes on top
    for (const auto& note : notes)
    {
        if (soloedTrack >= 0 && note.trackIndex != soloedTrack)
            continue;
        
        if (!isTrackVisible(note.trackIndex)) continue;
        
        float x = timeToX(note.startTime);
        float endX = timeToX(note.endTime);
        float y = noteToY(note.noteNumber);
        float width = juce::jmax(2.0f, endX - x);
        
        if (endX < keyWidth || x > rightLimit) continue;
        if (y + noteHeight < topOffset || y > bottomLimit) continue;
        
        if (x < keyWidth)
        {
            width -= (keyWidth - x);
            x = (float)keyWidth;
        }
        
        juce::Colour noteColour = getTrackColour(note.trackIndex);
        float velocityBrightness = 0.5f + (note.velocity / 127.0f) * 0.5f;
        noteColour = noteColour.withMultipliedBrightness(velocityBrightness);
        
        // Selection highlight
        bool isSelected = selectedNotes.contains(note.stateNode);
        if (isSelected)
            noteColour = juce::Colours::white;
        else if (&note == hoveredNote)
            noteColour = noteColour.brighter(0.3f);
        
        juce::Rectangle<float> noteRect(x, y + 1, width, noteHeight - 2);
        
        // Draw note release tail (decay visualization)
        if (showReleaseTails && !isSelected)
        {
            double releaseTime = defaultReleaseTime * (note.velocity / 127.0f);
            float releaseEndX = timeToX(note.endTime + releaseTime);
            float releaseWidth = releaseEndX - endX;
            
            if (releaseWidth > 0 && releaseEndX <= rightLimit)
            {
                juce::ColourGradient gradient(
                    noteColour.withAlpha(0.6f), endX, y + noteHeight / 2,
                    noteColour.withAlpha(0.0f), releaseEndX, y + noteHeight / 2,
                    false
                );
                g.setGradientFill(gradient);
                g.fillRoundedRectangle(endX, y + 2, releaseWidth, noteHeight - 4, 2.0f);
            }
        }
        
        // Draw main note body
        g.setColour(noteColour);
        g.fillRoundedRectangle(noteRect, 2.0f);
        
        g.setColour(noteColour.darker(0.3f));
        g.drawRoundedRectangle(noteRect, 2.0f, 1.0f);
        
        // Draw velocity indicator (small bar at note start)
        float velocityHeight = (noteHeight - 4) * (note.velocity / 127.0f);
        g.setColour(noteColour.brighter(0.4f));
        g.fillRect(x + 1, y + 2 + (noteHeight - 4 - velocityHeight), 2.0f, velocityHeight);
    }

    // Pass 3: Glowing live-held recording preview bars (stretch in real time as pad/key is held)
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat > 0.0)
    {
        auto drawLivePreviewBar = [&](int midiNote, double startBeats, double lengthBeats)
        {
            const float x = timeToX(startBeats * secondsPerBeat);
            const float endX = timeToX((startBeats + juce::jmax(1.0 / 32.0, lengthBeats)) * secondsPerBeat);
            const float width = juce::jmax(6.0f, endX - x);
            const float y = noteToY(midiNote);

            if (x + width < keyWidth || x > rightLimit || y + noteHeight < topOffset || y > bottomLimit)
                return;

            const juce::Rectangle<float> liveRect(x, y + 1.0f, width, juce::jmax(2.0f, noteHeight - 2.0f));
            g.setColour(AppColours::error.withAlpha(0.55f));
            g.fillRoundedRectangle(liveRect, 2.5f);
            g.setColour(AppColours::mpcAmber);
            g.drawRoundedRectangle(liveRect, 2.5f, 1.4f);
        };

        for (const auto& lp : liveRecordedPreviews)
            drawLivePreviewBar(lp.midiNote, lp.startBeats, lp.lengthBeats);

        // Independent piano-key hold preview (never clobbered by Pad Deck's 30 Hz preview clear)
        if (activePianoKeyHold.active)
        {
            const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
            const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
            const double nowWall = juce::Time::getMillisecondCounterHiRes() * 0.001;
            double liveBeats = juce::jmax(0.0, (nowWall - activePianoKeyHold.pressWallSeconds) * ((bpm * rate) / 60.0));
            if (activePianoKeyHold.startedWhilePlaying && audioEngine.isPlaying())
            {
                const double curBeat = computeCompensatedLiveBeat();
                if (curBeat >= activePianoKeyHold.startBeat)
                    liveBeats = curBeat - activePianoKeyHold.startBeat;
            }
            const double previewBeats = mmg::MpcPadSampler::computeHeldRecordedDurationBeats(
                liveBeats,
                getGridStepBeats(),
                activePianoKeyHold.maxDurationBeats,
                activePianoKeyHold.isGatedPlayMode);
            drawLivePreviewBar(activePianoKeyHold.midiNote, activePianoKeyHold.startBeat, previewBeats);
        }
    }
}

void PianoRollComponent::drawSelectionRect(juce::Graphics& g)
{
    g.setColour(juce::Colours::white.withAlpha(0.2f));
    g.fillRect(selectionRect);
    g.setColour(juce::Colours::white.withAlpha(0.5f));
    g.drawRect(selectionRect);
}

void PianoRollComponent::drawPlayhead(juce::Graphics& g)
{
    const float x = timeToX(playheadPosition);
    const auto gridArea = getGridArea();
    const float topY = static_cast<float>(getEffectiveToolbarHeight());
    const float bottomY = static_cast<float>(gridArea.getBottom());
    if (x >= static_cast<float>(gridArea.getX()) && x <= static_cast<float>(gridArea.getRight()))
    {
        g.setColour(AppColours::primary);
        g.drawVerticalLine((int)x, topY, bottomY);
        juce::Path triangle;
        triangle.addTriangle(x - 5, topY, x + 5, topY, x, topY + 8.0f);
        g.fillPath(triangle);
    }
}

void PianoRollComponent::drawNoteTooltip(juce::Graphics& g)
{
    if (hoveredNote == nullptr) return;
    
    // Build tooltip with note/pad/drum label and bar:beat position
    juce::String text = getKeyLabelForNote(hoveredNote->noteNumber);
    const juce::String rawNote = MidiNoteEvent::getNoteName(hoveredNote->noteNumber);
    if ((mpcPadMode || drumMode) && text != rawNote)
        text += " (" + rawNote + ")";
    text += " | Vel: " + juce::String(hoveredNote->velocity);
    text += " | " + formatBarBeat(hoveredNote->startTime);
    text += " | " + juce::String(hoveredNote->getDuration() * 1000.0, 0) + "ms";
    
    g.setFont(12.0f);
    int textWidth = (int)g.getCurrentFont().getStringWidthFloat(text) + 12;
    int textHeight = 20;
    
    int x = (int)lastMousePos.x + 10;
    int y = (int)lastMousePos.y - textHeight - 5;
    
    const int rightLimit = getWidth() - getEffectiveVScrollBarWidth();
    if (x + textWidth > rightLimit) x = rightLimit - textWidth - 5;
    if (y < 0) y = (int)lastMousePos.y + 15;
    
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle((float)x, (float)y, (float)textWidth, (float)textHeight, 4.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle((float)x, (float)y, (float)textWidth, (float)textHeight, 4.0f, 1.0f);
    g.setColour(AppColours::textPrimary);
    g.drawText(text, x + 6, y, textWidth - 12, textHeight, juce::Justification::centredLeft);
}

//==============================================================================
float PianoRollComponent::timeToX(double timeSeconds) const
{
    // In embedded mode, parent viewport handles scrolling, so don't subtract scrollX
    double effectiveScroll = embeddedMode ? 0.0 : scrollX;
    return (float)getEffectiveKeyWidth() + (float)((timeSeconds - effectiveScroll) * 100.0 * hZoom);
}

double PianoRollComponent::xToTime(float x) const
{
    // In embedded mode, parent viewport handles scrolling, so don't add scrollX
    double effectiveScroll = embeddedMode ? 0.0 : scrollX;
    return effectiveScroll + (x - getEffectiveKeyWidth()) / (100.0 * hZoom);
}

float PianoRollComponent::noteToY(int noteNumber) const
{
    const float noteHeight = static_cast<float>(whiteKeyHeight) * vZoom;
    const auto gridArea = getGridArea();
    const float viewportCenterY = static_cast<float>(gridArea.getY()) + static_cast<float>(gridArea.getHeight()) * 0.5f;
    const int noteOffset = scrollY - noteNumber;
    return viewportCenterY + static_cast<float>(noteOffset) * noteHeight;
}

int PianoRollComponent::yToNote(float y) const
{
    const float noteHeight = juce::jmax(1.0f, static_cast<float>(whiteKeyHeight) * vZoom);
    const auto gridArea = getGridArea();
    const float viewportCenterY = static_cast<float>(gridArea.getY()) + static_cast<float>(gridArea.getHeight()) * 0.5f;
    const int noteOffset = static_cast<int>(std::floor((y - viewportCenterY) / noteHeight));
    return juce::jlimit(getEffectiveMinNote(), getEffectiveMaxNote(), scrollY - noteOffset);
}

//==============================================================================
// Time formatting helpers
void PianoRollComponent::timeToBarBeat(double timeSeconds, int& bar, int& beat, int& tick) const
{
    if (currentBPM <= 0)
    {
        bar = 0; beat = 0; tick = 0;
        return;
    }

    const double secondsPerBeat = 60.0 / (double)currentBPM;
    const double beatsTotal = juce::jmax(0.0, timeSeconds) / secondsPerBeat;
    const int totalTicks = (int)std::floor(beatsTotal * 480.0 + 1.0e-6);
    const int beatsInt = totalTicks / 480;
    bar = beatsInt / 4;      // 4/4 time signature, 0-indexed
    beat = beatsInt % 4;     // 0-indexed beats (0-3)
    tick = totalTicks % 480; // 480 ticks per beat (standard MIDI)
}

juce::String PianoRollComponent::formatBarBeat(double timeSeconds) const
{
    int bar = 0, beat = 0, tick = 0;
    timeToBarBeat(timeSeconds, bar, beat, tick);

    // Format as 1-based "Bar.Beat.Tick" matching ArrangementView and Transport (e.g. "1.1.000")
    return juce::String(bar + 1) + "." + juce::String(beat + 1) + "." + juce::String(tick).paddedLeft('0', 3);
}

MidiNoteEvent* PianoRollComponent::getNoteAt(juce::Point<float> position)
{
    if (!getGridArea().toFloat().contains(position))
        return nullptr;
    float noteHeight = whiteKeyHeight * vZoom;
    
    for (auto& note : notes)
    {
        if (soloedTrack >= 0 && note.trackIndex != soloedTrack) continue;
        if (!isTrackVisible(note.trackIndex)) continue;
        
        float x = timeToX(note.startTime);
        float endX = timeToX(note.endTime);
        float y = noteToY(note.noteNumber);
        
        juce::Rectangle<float> noteRect(x, y, endX - x, noteHeight);
        // Expand hit area slightly (esp. horizontally) so edge resize is easier to grab.
        if (noteRect.expanded(6.0f, 2.0f).contains(position))
            return &note;
    }
    return nullptr;
}

juce::ValueTree PianoRollComponent::resolveNoteStateNode(const MidiNoteEvent& note) const
{
    if (projectState == nullptr)
        return {};

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (!notesNode.isValid())
        return {};

    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return {};

    const double targetStartBeats = note.startTime / secondsPerBeat;
    const double targetLengthBeats = note.getDuration() / secondsPerBeat;

    // First try a tight match.
    constexpr double tolBeats = 1.0e-3;
    for (const auto& child : notesNode)
    {
        if (!child.hasType(Project::IDs::NOTE))
            continue;

        const int childNote = (int)child.getProperty(Project::IDs::noteNumber);
        const int childTrack = (int)child.getProperty(Project::IDs::channel);
        if (childNote != note.noteNumber || childTrack != note.trackIndex)
            continue;

        const double childStart = (double)child.getProperty(Project::IDs::start);
        const double childLength = (double)child.getProperty(Project::IDs::length);

        if (std::abs(childStart - targetStartBeats) <= tolBeats && std::abs(childLength - targetLengthBeats) <= tolBeats)
            return child;
    }

    // Fallback: pick the closest matching note by start/length.
    double bestScore = std::numeric_limits<double>::infinity();
    juce::ValueTree best;
    for (const auto& child : notesNode)
    {
        if (!child.hasType(Project::IDs::NOTE))
            continue;

        const int childNote = (int)child.getProperty(Project::IDs::noteNumber);
        const int childTrack = (int)child.getProperty(Project::IDs::channel);
        if (childNote != note.noteNumber || childTrack != note.trackIndex)
            continue;

        const double childStart = (double)child.getProperty(Project::IDs::start);
        const double childLength = (double)child.getProperty(Project::IDs::length);

        const double score = std::abs(childStart - targetStartBeats) + std::abs(childLength - targetLengthBeats);
        if (score < bestScore)
        {
            bestScore = score;
            best = child;
        }
    }

    // Only accept the fallback if it's reasonably close.
    if (best.isValid() && bestScore <= 0.05)
        return best;

    return {};
}

//==============================================================================
void PianoRollComponent::setEmbeddedMode(bool embedded)
{
    const bool changed = (embeddedMode != embedded);
    if (embedded && isPressingPianoKey)
        finishPianoKeyPress(true);

    embeddedMode = embedded;
    const bool showStandaloneControls = !embedded && !audioInspectorOverlayMode;
    trackSelector.setVisible(!embedded);
    ghostNotesButton.setVisible(showStandaloneControls);
    padDeckToggleButton.setVisible(showStandaloneControls);
    vZoomOutButton.setVisible(showStandaloneControls);
    vZoomInButton.setVisible(showStandaloneControls);
    zoomOutButton.setVisible(showStandaloneControls);
    zoomFitButton.setVisible(showStandaloneControls);
    zoomInButton.setVisible(showStandaloneControls);
    followPlayheadButton.setVisible(showStandaloneControls);
    hScrollBar.setVisible(showStandaloneControls);
    vScrollBar.setVisible(showStandaloneControls);

    resized();
    if (changed && projectState != nullptr)
        syncNotesFromState();
    else
        repaint();
}

void PianoRollComponent::setAudioInspectorOverlayMode(bool active)
{
    if (audioInspectorOverlayMode == active)
        return;

    if (active && isPressingPianoKey)
        finishPianoKeyPress(true);

    audioInspectorOverlayMode = active;
    if (!embeddedMode)
    {
        const bool showStandaloneControls = !active;
        trackSelector.setVisible(true);
        ghostNotesButton.setVisible(showStandaloneControls);
        padDeckToggleButton.setVisible(showStandaloneControls);
        vZoomOutButton.setVisible(showStandaloneControls);
        vZoomInButton.setVisible(showStandaloneControls);
        zoomOutButton.setVisible(showStandaloneControls);
        zoomFitButton.setVisible(showStandaloneControls);
        zoomInButton.setVisible(showStandaloneControls);
        followPlayheadButton.setVisible(showStandaloneControls);
        hScrollBar.setVisible(showStandaloneControls);
        vScrollBar.setVisible(showStandaloneControls);
    }
    if (active)
    {
        selectedNotes.clear();
        hoveredNote = nullptr;
    }
    resized();
    repaint();
}

void PianoRollComponent::resized() 
{
    if (!embeddedMode)
    {
        const int toolbarHeight = getEffectiveToolbarHeight();
        const int controlH = 22;
        const int y = (toolbarHeight - controlH) / 2;
        const int totalW = getWidth();
        const int rightMargin = 6;
        const int gap = (totalW >= 420) ? 5 : 3;

        const bool showMiniControls = !audioInspectorOverlayMode;
        int rightClusterLeft = totalW - rightMargin;
        if (showMiniControls)
        {
            const int followW = (totalW >= 480) ? 46 : 40;
            const int hBtnW = 22;
            const int fitW = (totalW >= 480) ? 30 : 26;
            const int vBtnW = 24;
            const int tightGap = 2;

            int rx = totalW - rightMargin;
            rx -= followW;
            followPlayheadButton.setBounds(rx, y, followW, controlH);

            rx -= (4 + hBtnW);
            zoomInButton.setBounds(rx, y, hBtnW, controlH);

            rx -= (tightGap + fitW);
            zoomFitButton.setBounds(rx, y, fitW, controlH);

            rx -= (tightGap + hBtnW);
            zoomOutButton.setBounds(rx, y, hBtnW, controlH);

            rx -= (5 + vBtnW);
            vZoomInButton.setBounds(rx, y, vBtnW, controlH);

            rx -= (tightGap + vBtnW);
            vZoomOutButton.setBounds(rx, y, vBtnW, controlH);

            rightClusterLeft = rx - gap;
        }

        // Hide "Track" text label on narrow widths so Track selector, Ghost, and 16 Pads always fit
        const int selectorX = (totalW >= 340) ? 62 : 24;
        const int ghostW = (totalW >= 460) ? 56 : 44;
        const int padW = (totalW >= 460) ? 66 : 52;
        const int leftBudget = juce::jmax(64, rightClusterLeft - selectorX);
        const int reservedButtonsW = showMiniControls ? (ghostW + padW + gap * 2) : 0;
        const int maxSelectorW = juce::jmax(64, leftBudget - reservedButtonsW);
        const int desiredSelectorW = juce::jlimit(84, 200, totalW / 4);
        const int selectorW = juce::jmin(desiredSelectorW, maxSelectorW);

        trackSelector.setBounds(selectorX, y, selectorW, controlH);

        if (showMiniControls)
        {
            const int ghostX = selectorX + selectorW + gap;
            ghostNotesButton.setBounds(ghostX, y, ghostW, controlH);

            const int padX = ghostX + ghostW + gap;
            padDeckToggleButton.setBounds(padX, y, juce::jmin(padW, juce::jmax(44, rightClusterLeft - padX)), controlH);
        }

        const bool showBars = shouldShowScrollBars();
        hScrollBar.setVisible(showBars);
        vScrollBar.setVisible(showBars);
        if (showBars)
        {
            const int keyW = getEffectiveKeyWidth();
            const int topOff = getEffectiveTopOffset();
            const int sb = scrollBarThickness;
            const int hW = juce::jmax(0, totalW - keyW - sb);
            const int vH = juce::jmax(0, getHeight() - topOff - sb);
            hScrollBar.setBounds(keyW, getHeight() - sb, hW, sb);
            vScrollBar.setBounds(totalW - sb, topOff, sb, vH);
            scrollY = clampScrollY(scrollY);
            updateScrollBars();
        }
    }
    else
    {
        hScrollBar.setVisible(false);
        vScrollBar.setVisible(false);
        if (!hasInitialVerticalFit)
            fitVerticalToNotes();
        else
            scrollY = clampScrollY(scrollY);
    }
}

void PianoRollComponent::mouseDown(const juce::MouseEvent& event)
{
    grabKeyboardFocus();
    lastMousePos = event.position;
    dragStartPos = event.position;

    const int toolbarHeight = getEffectiveToolbarHeight();
    const int topOffset = getEffectiveTopOffset();
    if (!embeddedMode && (event.y < toolbarHeight || audioInspectorOverlayMode))
        return;
    
    if (event.mods.isLeftButtonDown())
    {
        clickStartTime = juce::Time::currentTimeMillis();

        // Top time ruler (standalone mode): grab playhead handle to scrub; double-click ruler to move playhead.
        if (!embeddedMode && event.y >= toolbarHeight && event.y < topOffset && event.x > getEffectiveKeyWidth())
        {
            const float playheadX = timeToX(playheadPosition);
            if (std::abs(event.position.x - playheadX) <= 12.0f)
            {
                isScrubbingRuler = true;
                double time = juce::jmax(0.0, xToTime(event.position.x));
                playheadPosition = time;
                audioEngine.setPlaybackPosition(time);
                listeners.call(&PianoRollComponent::Listener::pianoRollSeekRequested, time);
                repaint();
            }
            return;
        }

        // Piano keys area: sustained press-and-hold audition & live/overdub recording.
        if (event.x <= getEffectiveKeyWidth())
        {
            const auto gridArea = getGridArea();
            if (event.y < topOffset || event.y >= gridArea.getBottom())
                return;
            const int noteNum = yToNote(event.position.y);
            startPianoKeyPress(noteNum, 0.85f);
            return;
        }
        
        auto* note = getNoteAt(event.position);
        
        if (note)
        {
            // Ensure we have a valid state node for editing.
            if (projectState != nullptr && !note->stateNode.isValid())
            {
                auto resolved = resolveNoteStateNode(*note);
                if (resolved.isValid())
                    note->stateNode = resolved;
            }

            // Play the note for feedback on the track's actual MIDI audio channel
            audioEngine.playNote(resolveAudioTrackIndex(note->trackIndex), note->noteNumber, note->velocity / 127.0f);
            lastAuditionTrackIndex = note->trackIndex;

            // Clicked on a note
            if (event.mods.isShiftDown())
            {
                // Toggle selection
                if (note->stateNode.isValid())
                {
                    if (selectedNotes.contains(note->stateNode))
                        selectedNotes.removeFirstMatchingValue(note->stateNode);
                    else
                        selectedNotes.add(note->stateNode);
                }
            }
            else
            {
                // Select only this note (unless already selected)
                if (note->stateNode.isValid())
                {
                    if (!selectedNotes.contains(note->stateNode))
                    {
                        selectedNotes.clear();
                        selectedNotes.add(note->stateNode);
                    }
                }
            }
            
            // Check for resize (right edge)
            const float startX = timeToX(note->startTime);
            const float endX = timeToX(note->endTime);
            const float widthPx = endX - startX;
            const float edgeGrabPx = juce::jlimit(6.0f, 14.0f, widthPx * 0.25f);
            if (event.position.x >= (endX - edgeGrabPx))
            {
                isResizing = true;
                isMoving = false;
            }
            else
            {
                isMoving = true;
                isResizing = false;
            }
            
            dragStartNoteStart = note->startTime;
            dragStartNoteNum = note->noteNumber;
            
            if (projectState && !selectedNotes.isEmpty())
            {
                projectState->getUndoManager().beginNewTransaction(isResizing ? "Resize Note" : "Move Note");

                // Snapshot note state at drag start so snapped movement/resizing can accumulate
                // (incremental deltas + snapping can otherwise get "stuck" and never cross a grid threshold).
                dragNoteSnapshots.clear();
                dragNoteSnapshots.ensureStorageAllocated(selectedNotes.size());
                for (const auto& node : selectedNotes)
                {
                    if (!node.isValid())
                        continue;
                    DragNoteSnapshot snap;
                    snap.node = node;
                    snap.startBeats = (double)node.getProperty(Project::IDs::start);
                    snap.lengthBeats = (double)node.getProperty(Project::IDs::length);
                    snap.noteNumber = (int)node.getProperty(Project::IDs::noteNumber);
                    dragNoteSnapshots.add(snap);
                }
            }
        }
        else
        {
            // Clicked on empty space
            if (!event.mods.isShiftDown())
                selectedNotes.clear();
                
            isSelecting = true;
            selectionRect.setPosition(event.position.toInt());
            selectionRect.setSize(0, 0);
        }
        
        repaint();
    }
    else if (event.mods.isMiddleButtonDown())
    {
        isDragging = true; // Pan
    }
}

void PianoRollComponent::mouseDrag(const juce::MouseEvent& event)
{
    if (isPressingPianoKey)
    {
        const int nextNote = yToNote(event.position.y);
        if (nextNote != activePianoKeyNote)
        {
            finishPianoKeyPress(false);
            startPianoKeyPress(nextNote, 0.85f);
        }
        return;
    }

    if (isScrubbingRuler)
    {
        double time = juce::jmax(0.0, xToTime(event.position.x));
        playheadPosition = time;
        audioEngine.setPlaybackPosition(time);
        listeners.call(&PianoRollComponent::Listener::pianoRollSeekRequested, time);
        repaint();
        return;
    }

    if (isDraggingTrackSelector)
    {
        const int deltaX = event.x - trackSelectorDragStartX;
        trackSelectorUserX = juce::jmax(0, trackSelectorDragStartUserX + deltaX);
        resized();
        repaint();
        return;
    }

    if (isDragging) // Pan
    {
        const float deltaX = event.position.x - lastMousePos.x;
        const float deltaY = event.position.y - lastMousePos.y;
        const double nextScrollX = juce::jlimit(0.0, getMaxScrollXSeconds(),
                                                scrollX - static_cast<double>(deltaX) / (100.0 * static_cast<double>(hZoom)));
        if (std::abs(nextScrollX - scrollX) > 1.0e-5)
        {
            scrollX = nextScrollX;
            if (audioEngine.isPlaying() && followPlayhead)
                setFollowPlayheadEnabled(false);
        }
        const float noteHeight = static_cast<float>(whiteKeyHeight) * vZoom;
        scrollY = clampScrollY(scrollY + static_cast<int>(deltaY / juce::jmax(1.0f, noteHeight)));
        lastMousePos = event.position;
        updateScrollBars();
        repaint();
        return;
    }
    
    if (!projectState) return;
    
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return;

    auto updateCachedNoteFromState = [this, secondsPerBeat](const juce::ValueTree& noteNode)
    {
        if (!noteNode.isValid())
            return;

        const int newNoteNumber = (int)noteNode.getProperty(Project::IDs::noteNumber);
        const int newTrackIndex = (int)noteNode.getProperty(Project::IDs::channel);
        const double startBeats = (double)noteNode.getProperty(Project::IDs::start);
        const double lengthBeats = (double)noteNode.getProperty(Project::IDs::length);

        for (auto& cached : notes)
        {
            if (cached.stateNode == noteNode)
            {
                cached.noteNumber = newNoteNumber;
                cached.channel = newTrackIndex;
                cached.trackIndex = newTrackIndex;
                cached.startTime = startBeats * secondsPerBeat;
                cached.endTime = (startBeats + lengthBeats) * secondsPerBeat;
                break;
            }
        }
    };
    
    if (isMoving)
    {
        const float deltaX = event.position.x - dragStartPos.x;
        const double deltaTimeSeconds = deltaX / (100.0 * hZoom);
        const double deltaBeats = deltaTimeSeconds / secondsPerBeat;
        const int deltaNote = yToNote(event.position.y) - yToNote(dragStartPos.y);

        // Prefer snapshots if available (snap-friendly). Fallback to selectedNotes if not.
        if (!dragNoteSnapshots.isEmpty())
        {
            for (const auto& snap : dragNoteSnapshots)
            {
                auto node = snap.node;
                if (!node.isValid())
                    continue;

                double newStart = snap.startBeats + deltaBeats;
                int newNoteNum = snap.noteNumber + deltaNote;

                newStart = juce::jmax(0.0, newStart);
                if (!event.mods.isAltDown())
                    newStart = snapBeatsToGrid(newStart);

                newNoteNum = juce::jlimit(0, 127, newNoteNum);

                projectState->moveNote(node, newStart, newNoteNum);
                updateCachedNoteFromState(node);
            }
        }
        else
        {
            for (auto& node : selectedNotes)
            {
                if (!node.isValid())
                    continue;
                const double start = (double)node.getProperty(Project::IDs::start);
                const int noteNum = (int)node.getProperty(Project::IDs::noteNumber);

                double newStart = juce::jmax(0.0, start + deltaBeats);
                if (!event.mods.isAltDown())
                    newStart = snapBeatsToGrid(newStart);

                const int newNoteNum = juce::jlimit(0, 127, noteNum + deltaNote);
                projectState->moveNote(node, newStart, newNoteNum);
                updateCachedNoteFromState(node);
            }
        }
        repaint();
    }
    else if (isResizing)
    {
        const float deltaX = event.position.x - dragStartPos.x;
        const double deltaTimeSeconds = deltaX / (100.0 * hZoom);
        const double deltaBeats = deltaTimeSeconds / secondsPerBeat;

        const int gridDiv = getGridDivisionsPerBeat();
        const double minStepBeats = (gridDiv > 0) ? (1.0 / (double)gridDiv) : 0.1;

        if (!dragNoteSnapshots.isEmpty())
        {
            for (const auto& snap : dragNoteSnapshots)
            {
                auto node = snap.node;
                if (!node.isValid())
                    continue;

                double newLen = snap.lengthBeats + deltaBeats;

                if (!event.mods.isAltDown())
                {
                    newLen = snapBeatsToGrid(newLen);
                    newLen = juce::jmax(minStepBeats, newLen);
                }
                else
                {
                    newLen = juce::jmax(0.1, newLen);
                }

                projectState->resizeNote(node, newLen);
                updateCachedNoteFromState(node);
            }
        }
        else
        {
            for (auto& node : selectedNotes)
            {
                if (!node.isValid())
                    continue;

                const double currentLen = (double)node.getProperty(Project::IDs::length);
                double newLen = currentLen + deltaBeats;

                if (!event.mods.isAltDown())
                {
                    newLen = snapBeatsToGrid(newLen);
                    newLen = juce::jmax(minStepBeats, newLen);
                }
                else
                {
                    newLen = juce::jmax(0.1, newLen);
                }

                projectState->resizeNote(node, newLen);
                updateCachedNoteFromState(node);
            }
        }
        repaint();
    }
    else if (isSelecting)
    {
        selectionRect.setBounds(
            juce::jmin((int)dragStartPos.x, event.x),
            juce::jmin((int)dragStartPos.y, event.y),
            std::abs(event.x - (int)dragStartPos.x),
            std::abs(event.y - (int)dragStartPos.y)
        );
        
        // Update selection based on rect - respecting track filter
        selectedNotes.clear();
        for (auto& note : notes)
        {
            // Skip notes from other tracks when in solo/embedded mode
            if (soloedTrack >= 0 && note.trackIndex != soloedTrack) continue;
            if (!isTrackVisible(note.trackIndex)) continue;
            
            float x = timeToX(note.startTime);
            float endX = timeToX(note.endTime);
            float y = noteToY(note.noteNumber);
            float h = whiteKeyHeight * vZoom;
            
            juce::Rectangle<float> noteRect(x, y, endX - x, h);
            if (selectionRect.toFloat().intersects(noteRect))
            {
                selectedNotes.add(note.stateNode);
            }
        }
        repaint();
    }
}

void PianoRollComponent::mouseUp(const juce::MouseEvent& /*event*/)
{
    if (isPressingPianoKey)
    {
        finishPianoKeyPress(true);
        return;
    }

    if (isScrubbingRuler)
    {
        isScrubbingRuler = false;
        return;
    }

    if (isDraggingTrackSelector)
    {
        isDraggingTrackSelector = false;
        return;
    }

    if (isSelecting)
    {
        isSelecting = false;
        repaint();
    }
    
    isMoving = false;
    isResizing = false;
    isDragging = false;
}

void PianoRollComponent::mouseDoubleClick(const juce::MouseEvent& event)
{
    if (event.x <= getEffectiveKeyWidth()) return;

    const int toolbarHeight = getEffectiveToolbarHeight();
    const int topOffset = getEffectiveTopOffset();
    if (!embeddedMode && (event.y < toolbarHeight || audioInspectorOverlayMode))
        return;

    // Standalone timeline ruler: double-click activates/moves playhead (never adds a note)
    if (!embeddedMode && event.y >= toolbarHeight && event.y < topOffset)
    {
        double time = juce::jmax(0.0, xToTime(event.position.x));
        playheadPosition = time;
        audioEngine.setPlaybackPosition(time);
        listeners.call(&PianoRollComponent::Listener::pianoRollSeekRequested, time);
        repaint();
        return;
    }

    if (!projectState) return;
    
    // Only allow adding notes if a specific track is selected (to know where to put it)
    // Or default to track 0 if "All" is selected?
    // Better: Default to track 0, or the last selected note's track.
    int targetTrack = (soloedTrack >= 0) ? soloedTrack : lastAuditionTrackIndex;
    
    double time = xToTime(event.position.x);
    int noteNum = yToNote(event.position.y);
    
    const double secondsPerBeat = getSecondsPerBeat();
    if (secondsPerBeat <= 0.0)
        return;
    double beat = time / secondsPerBeat;

    // Snap to grid (adaptive, up to 1/16)
    beat = snapBeatsToGrid(beat);
    
    projectState->getUndoManager().beginNewTransaction("Add Note");
    projectState->addNote(noteNum, beat, 1.0, 100, targetTrack);
    
    // Play the new note on the track's actual MIDI audio channel
    audioEngine.playNote(resolveAudioTrackIndex(targetTrack), noteNum, 100.0f / 127.0f);
}

bool PianoRollComponent::keyPressed(const juce::KeyPress& key)
{
    if (key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
    {
        if (!selectedNotes.isEmpty() && projectState)
        {
            // Copy nodes to a local array first, as deletion triggers syncNotesFromState
            // which can invalidate the selectedNotes during iteration
            juce::Array<juce::ValueTree> nodesToDelete;
            for (auto& note : selectedNotes)
            {
                if (note.isValid())
                    nodesToDelete.add(note);
            }
            
            // Clear selection BEFORE deletion to prevent accessing invalid nodes
            selectedNotes.clear();
            
            projectState->getUndoManager().beginNewTransaction("Delete Notes");
            
            // Use batch delete for better performance
            projectState->deleteNotes(nodesToDelete);
            
            return true;
        }
    }
    return false;
}

void PianoRollComponent::mouseMove(const juce::MouseEvent& event)
{
    lastMousePos = event.position;
    auto* note = getNoteAt(event.position);
    
    if (note != hoveredNote)
    {
        hoveredNote = note;
        listeners.call(&PianoRollComponent::Listener::pianoRollNoteHovered, note);
        repaint();
    }
    
    // Cursor updates
    if (note)
    {
        const float startX = timeToX(note->startTime);
        const float endX = timeToX(note->endTime);
        const float widthPx = endX - startX;
        const float edgeGrabPx = juce::jlimit(6.0f, 14.0f, widthPx * 0.25f);
        if (event.position.x >= (endX - edgeGrabPx))
            setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        else
            setMouseCursor(juce::MouseCursor::NormalCursor);
    }
    else
    {
        setMouseCursor(juce::MouseCursor::NormalCursor);
    }
}

void PianoRollComponent::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    auto panHorizontally = [this](double signedDelta, double speedMultiplier)
    {
        const double deltaSec = signedDelta * (speedMultiplier / juce::jmax(0.1, static_cast<double>(hZoom)));
        const double maxX = getMaxScrollXSeconds();
        const double nextX = juce::jlimit(0.0, maxX, scrollX + deltaSec);
        scrollX = nextX;
        if (audioEngine.isPlaying() && followPlayhead)
            setFollowPlayheadEnabled(false);
        updateScrollBars();
        repaint();
    };

    const bool ctrlDown = event.mods.isCtrlDown() || event.mods.isCommandDown();
    const bool shiftDown = event.mods.isShiftDown();
    const bool altDown = event.mods.isAltDown() || juce::ModifierKeys::getCurrentModifiersRealtime().isAltDown();
    const int toolbarH = getEffectiveToolbarHeight();
    const int topOff = getEffectiveTopOffset();
    const bool overTimeRuler = !embeddedMode && !audioInspectorOverlayMode
                            && event.y >= toolbarH && event.y < topOff;

    if (ctrlDown)
    {
        // Ctrl+scroll = horizontal zoom (time axis) - consistent with ArrangementView
        const float zoomFactor = wheel.deltaY > 0.0f ? 1.15f : 0.87f;
        const float newZoom = juce::jlimit(0.1f, 10.0f, hZoom * zoomFactor);
        
        if (embeddedMode)
        {
            // In embedded mode, request parent to handle zoom for synchronization
            listeners.call(&PianoRollComponent::Listener::pianoRollHorizontalZoomRequested, newZoom);
        }
        else
        {
            hZoom = newZoom;
            updateScrollBars();
            repaint();
        }
        return;
    }

    if (overTimeRuler)
    {
        // Direct scroll over the time ruler pans horizontally without needing any modifier key!
        const double d = (std::abs(wheel.deltaY) > 1.0e-4f)
            ? -static_cast<double>(wheel.deltaY)
            : -static_cast<double>(wheel.deltaX);
        if (std::abs(d) > 1.0e-5)
            panHorizontally(d, 2.5);
        return;
    }

    if (shiftDown)
    {
        // Windows WM_MOUSEHWHEEL translated from Shift+Wheel sends deltaX != 0, deltaY == 0
        if (!embeddedMode && std::abs(wheel.deltaX) > 1.0e-4f && std::abs(wheel.deltaY) <= 1.0e-4f)
        {
            panHorizontally(-static_cast<double>(wheel.deltaX), 2.5);
            return;
        }

        // Shift+scroll = vertical zoom (note height)
        const int prevKeyW = getEffectiveKeyWidth();
        const float zoomFactor = wheel.deltaY > 0.0f ? 1.15f : 0.87f;
        vZoom = juce::jlimit(0.5f, 4.0f, vZoom * zoomFactor);
        scrollY = clampScrollY(scrollY);
        if (!embeddedMode && getEffectiveKeyWidth() != prevKeyW)
            resized();
        updateScrollBars();
        repaint();
        return;
    }

    if (embeddedMode)
    {
        if (std::abs(wheel.deltaY) > 0.0001f)
        {
            const int step = (wheel.deltaY > 0.0f ? 1 : -1)
                           * juce::jmax(1, (int)std::round(std::abs(wheel.deltaY) * 6.0f));
            const int nextScrollY = clampScrollY(scrollY + step);
            if (nextScrollY != scrollY)
            {
                scrollY = nextScrollY;
                repaint();
                return;
            }
        }

        // Already at top/bottom boundary of this track's playable keys: forward to ArrangementView
        if (auto* parent = getParentComponent())
            parent->mouseWheelMove(event.getEventRelativeTo(parent), wheel);
        return;
    }

    if (altDown)
    {
        // Bulletproof Windows Alt+Wheel horizontal pan: consume BOTH deltaY and deltaX (WM_MOUSEHWHEEL)
        const double d = (std::abs(wheel.deltaY) > 1.0e-4f)
            ? -static_cast<double>(wheel.deltaY)
            : -static_cast<double>(wheel.deltaX);
        if (std::abs(d) > 1.0e-5)
            panHorizontally(d, 2.5);
        return;
    }

    bool changed = false;
    if (std::abs(wheel.deltaX) > 0.001f)
    {
        panHorizontally(-static_cast<double>(wheel.deltaX), 2.0);
        changed = true;
    }

    if (std::abs(wheel.deltaY) > 0.0001f)
    {
        const int scrollAmount = static_cast<int>(wheel.deltaY * 8.0f);
        if (scrollAmount != 0)
        {
            scrollY = clampScrollY(scrollY + scrollAmount);
            updateScrollBars();
            changed = true;
        }
    }

    if (changed)
        repaint();
}

void PianoRollComponent::mouseExit(const juce::MouseEvent& /*event*/)
{
    if (hoveredNote != nullptr)
    {
        hoveredNote = nullptr;
        listeners.call(&PianoRollComponent::Listener::pianoRollNoteHovered, nullptr);
        repaint();
    }
}

//==============================================================================
void PianoRollComponent::ensurePlayheadVisible(bool alignLeftWhenBehind)
{
    if (embeddedMode || !followPlayhead)
        return;

    if (playheadPosition <= 0.01)
    {
        scrollX = 0.0;
        updateScrollBars();
        return;
    }

    const int viewW = getGridArea().getWidth();
    if (viewW <= 40)
        return;

    const double pixelsPerSecond = 100.0 * (double)juce::jmax(0.1f, hZoom);
    const double visibleSeconds = (double)viewW / pixelsPerSecond;
    if (visibleSeconds <= 0.0)
        return;

    const double prevScrollX = scrollX;
    if (playheadPosition < scrollX)
    {
        if (playheadPosition <= 0.01 || alignLeftWhenBehind)
            scrollX = juce::jmax(0.0, playheadPosition);
        else
            scrollX = juce::jmax(0.0, playheadPosition - visibleSeconds * 0.12);
    }
    else if (playheadPosition > scrollX + visibleSeconds * 0.90)
    {
        scrollX = juce::jmax(0.0, playheadPosition - visibleSeconds * 0.15);
    }

    if (std::abs(scrollX - prevScrollX) > 1.0e-5)
        updateScrollBars();
}

void PianoRollComponent::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    juce::Component::SafePointer<PianoRollComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, newState]() {
        if (safeThis == nullptr)
            return;
        if (newState == mmg::AudioEngine::TransportState::Stopped)
        {
            if (safeThis->activePianoKeyHold.active && safeThis->activePianoKeyHold.startedWhilePlaying)
                safeThis->finishPianoKeyPress(true);
            safeThis->playheadPosition = 0.0;
            safeThis->ensurePlayheadVisible(true);
        }
        else
        {
            safeThis->playheadPosition = safeThis->audioEngine.getPlaybackPosition();
            if (newState == mmg::AudioEngine::TransportState::Playing
                || newState == mmg::AudioEngine::TransportState::Starting)
            {
                safeThis->ensurePlayheadVisible(false);
            }
        }
        safeThis->repaint();
    });
}

void PianoRollComponent::playbackPositionChanged(double positionSeconds)
{
    playheadPosition = positionSeconds;
    juce::Component::SafePointer<PianoRollComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis != nullptr)
        {
            if (!safeThis->isScrubbingRuler)
                safeThis->ensurePlayheadVisible(safeThis->playheadPosition <= 0.01);
            safeThis->repaint();
        }
    });
}

void PianoRollComponent::timerCallback()
{
    if (activePianoKeyHold.active && activePianoKeyHold.startedWhilePlaying)
    {
        if (!audioEngine.isPlaying())
        {
            finishPianoKeyPress(true);
        }
        else
        {
            const double curBeat = computeCompensatedLiveBeat();
            if (curBeat + 0.05 < activePianoKeyHold.startBeat)
                finishPianoKeyPress(true);
        }
    }

    if (!isShowing())
        return;

    if (audioEngine.isPlaying())
    {
        playheadPosition = audioEngine.getPlaybackPosition();
        ensurePlayheadVisible(false);
        repaint();
    }
    else if (activePianoKeyHold.active)
    {
        repaint();
    }
}

//==============================================================================
void PianoRollComponent::addListener(Listener* listener) { listeners.add(listener); }
void PianoRollComponent::removeListener(Listener* listener) { listeners.remove(listener); }

//==============================================================================
// ProjectState::Listener overrides
void PianoRollComponent::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::NOTE))
    {
        syncNotesFromState();
    }
    else if (tree.hasType(Project::IDs::MPC_PADS) || tree.hasType(Project::IDs::PAD))
    {
        repaint();
    }
    else if (tree.hasType(Project::IDs::TRACK))
    {
        if (property == Project::IDs::name || property == Project::IDs::trackType)
            updateTrackList();
        if (property == Project::IDs::mpcKitName
            || property == Project::IDs::mpcKitPath
            || property == Project::IDs::instrumentId)
            repaint();
    }
    else if (tree.hasType(Project::IDs::AUDIO_CLIP) && property == Project::IDs::path)
    {
        updateTrackList();
    }
}

void PianoRollComponent::valueTreeChildAdded(juce::ValueTree& parent, juce::ValueTree& child)
{
    juce::ignoreUnused(parent);
    if (child.hasType(Project::IDs::NOTE) || child.hasType(Project::IDs::NOTES))
        syncNotesFromState();
    else if (child.hasType(Project::IDs::TRACK) || child.hasType(Project::IDs::AUDIO_CLIP))
        syncNotesFromState();
    else if (child.hasType(Project::IDs::MPC_PADS) || child.hasType(Project::IDs::PAD))
        repaint();
}

void PianoRollComponent::valueTreeChildRemoved(juce::ValueTree& parent, juce::ValueTree& child, int index)
{
    juce::ignoreUnused(parent, index);
    if (child.hasType(Project::IDs::NOTE))
        syncNotesFromState();
    else if (child.hasType(Project::IDs::TRACK) || child.hasType(Project::IDs::AUDIO_CLIP))
        syncNotesFromState();
    else if (child.hasType(Project::IDs::MPC_PADS) || child.hasType(Project::IDs::PAD))
        repaint();
}

void PianoRollComponent::valueTreeChildOrderChanged(juce::ValueTree&, int, int) {}
void PianoRollComponent::valueTreeParentChanged(juce::ValueTree&) {}
