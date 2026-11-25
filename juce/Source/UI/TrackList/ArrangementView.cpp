/*
  ==============================================================================

    ArrangementView.cpp
    
    Implementation of the upgraded DAW Arrangement View:
    - Top DAW editing toolbar (Snap/Grid, Loop brace, Bar-range Regenerate, View toggle, Zoom)
    - Song section markers + draggable Loop/Selection brace + Timeline ruler
    - Hybrid MIDI Clip Blocks with mini-note silhouettes + expandable inline Piano Roll
    - Live per-track peak meter updates and drag-reorder / duplicate / color sync

  ==============================================================================
*/

#include "ArrangementView.h"
#include "../Theme/ColourScheme.h"
#include "../Theme/ThemeManager.h"
#include <cmath>
#include <map>

namespace UI
{

namespace
{
juce::String sectionNameForBar(int barStart, int totalBars)
{
    if (barStart == 0)
        return "Intro";
    if (totalBars >= 12 && barStart >= totalBars - 4)
        return "Outro";
    const int sectionIdx = (barStart / 4) % 4;
    if (sectionIdx == 1) return "Verse";
    if (sectionIdx == 2) return "Chorus";
    if (sectionIdx == 3) return "Bridge";
    return "Section";
}
} // namespace

//==============================================================================
// TrackLaneContent — Hybrid MIDI Clip Blocks <-> Expandable Inline Piano Roll
//==============================================================================

TrackLaneContent::TrackLaneContent(int index, mmg::AudioEngine& engine)
    : trackIndex(index), audioEngine(engine)
{
    pianoRoll = std::make_unique<PianoRollComponent>(engine);
    pianoRoll->soloTrack(trackIndex);
    pianoRoll->setEmbeddedMode(true);
    pianoRoll->setMinimumDuration(600.0);
    pianoRoll->addListener(this);
    pianoRoll->setVisible(false);  // Collapsed by default: Hybrid MIDI Clip Blocks
    addChildComponent(*pianoRoll);
}

TrackLaneContent::~TrackLaneContent()
{
    if (pianoRoll)
        pianoRoll->removeListener(this);
}

void TrackLaneContent::setTrackIndex(int index)
{
    trackIndex = index;
    if (pianoRoll)
        pianoRoll->soloTrack(index);
    repaint();
}

void TrackLaneContent::setTrackType(TrackType type)
{
    trackType = type;
    if (pianoRoll)
        pianoRoll->setVisible(expanded && type != TrackType::Audio);
    repaint();
}

namespace
{
void applyPlayableRangeForTrack(PianoRollComponent& roll,
                                const Project::ProjectState* state,
                                int trackIndex,
                                const juce::String& trackName)
{
    bool isDrums = false;
    juce::String hint = trackName.toLowerCase();

    if (state != nullptr && trackIndex >= 0)
    {
        auto trackNode = const_cast<Project::ProjectState*>(state)->getTrackNode(trackIndex);
        if (trackNode.isValid())
        {
            if (trackNode.hasProperty(Project::IDs::midiChannel)
                && (int)trackNode.getProperty(Project::IDs::midiChannel) == 9)
                isDrums = true;

            hint << " " << trackNode.getProperty(Project::IDs::midiInstrumentName).toString().toLowerCase();
            hint << " " << trackNode.getProperty(Project::IDs::instrumentId).toString().toLowerCase();
        }
    }

    if (hint.contains("drum") || hint.contains("perc") || hint.contains("kit")
        || hint.contains("hihat") || hint.contains("snare") || hint.contains("kick"))
    {
        isDrums = true;
    }

    roll.setDrumMode(isDrums);
    if (isDrums)
        roll.setPlayableRange(35, 81);      // Full GM drum kit range (B0–A5)
    else if (hint.contains("bass") || hint.contains("808") || hint.contains("sub"))
        roll.setPlayableRange(24, 64);      // Full playable bass range (C1–E4)
    else if (hint.contains("guitar") || hint.contains("gtr"))
        roll.setPlayableRange(40, 88);      // Full playable guitar range (E2–E6)
    else
        roll.setPlayableRange(21, 108);     // Full 88-key range (A0–C8) — never truncates playable keys
}
} // namespace

void TrackLaneContent::setTrackAppearance(const juce::String& name, juce::Colour colour, bool isSelected)
{
    const bool nameChanged = (trackName != name);
    trackName = name;
    trackColour = colour;
    selected = isSelected;
    if (nameChanged && pianoRoll)
        applyPlayableRangeForTrack(*pianoRoll, projectState, trackIndex, trackName);
    repaint();
}

void TrackLaneContent::setBPM(int bpm)
{
    if (bpm > 0 && currentBPM != bpm)
    {
        currentBPM = bpm;
        repaint();
    }
}

void TrackLaneContent::setExpanded(bool shouldExpand)
{
    if (expanded == shouldExpand)
        return;

    expanded = shouldExpand;
    if (pianoRoll)
    {
        pianoRoll->setVisible(expanded && trackType != TrackType::Audio);
        if (expanded)
        {
            pianoRoll->setHorizontalZoom(hZoom);
            applyPlayableRangeForTrack(*pianoRoll, projectState, trackIndex, trackName);
            // Reset vertical fit so PianoRollComponent::resized() fits cleanly to the
            // actual expanded height (216 px) once ArrangementView::updateLayout() runs.
            pianoRoll->resetInitialZoom();
            pianoRoll->setBounds(getLocalBounds());
            if (getHeight() >= 160)
                pianoRoll->fitVerticalToNotes();
        }
    }
    repaint();
}

void TrackLaneContent::setProjectState(Project::ProjectState* state)
{
    projectState = state;
    if (pianoRoll && state)
    {
        pianoRoll->setProjectState(state);
        pianoRoll->resetInitialZoom();
        pianoRoll->setHorizontalZoom(hZoom);
        applyPlayableRangeForTrack(*pianoRoll, projectState, trackIndex, trackName);
        pianoRoll->fitVerticalToNotes();
    }
    repaint();
}

void TrackLaneContent::setHorizontalZoom(float zoom)
{
    hZoom = zoom;
    if (pianoRoll)
        pianoRoll->setHorizontalZoom(zoom);
    repaint();
}

void TrackLaneContent::setScrollX(double scroll)
{
    scrollPosX = scroll;
    if (pianoRoll)
        pianoRoll->setScrollX(scroll);
    repaint();
}

void TrackLaneContent::pianoRollHorizontalZoomRequested(float newZoom)
{
    if (onZoomRequested)
        onZoomRequested(newZoom);
}

void TrackLaneContent::mouseDown(const juce::MouseEvent& event)
{
    if (event.mods.isLeftButtonDown() && onTrackClicked)
        onTrackClicked(trackIndex);
}

void TrackLaneContent::mouseDoubleClick(const juce::MouseEvent& event)
{
    juce::ignoreUnused(event);
    if (onClipDoubleClicked)
        onClipDoubleClicked(trackIndex);
}

void TrackLaneContent::mouseEnter(const juce::MouseEvent&)
{
    hovered = true;
    if (!expanded)
        repaint();
}

void TrackLaneContent::mouseExit(const juce::MouseEvent&)
{
    hovered = false;
    if (!expanded)
        repaint();
}

void TrackLaneContent::paint(juce::Graphics& g)
{
    auto bgColour = AppColours::background;
    if (selected)
        bgColour = bgColour.interpolatedWith(AppColours::primary, 0.06f);
    else if (trackIndex % 2 == 1)
        bgColour = bgColour.brighter(0.025f);

    g.fillAll(bgColour);

    if (!expanded)
        paintHybridClips(g);

    // Subtle lane bottom divider
    g.setColour(AppColours::border.withAlpha(0.6f));
    g.drawHorizontalLine(getHeight() - 1, 0.0f, (float)getWidth());
}

void TrackLaneContent::paintHybridClips(juce::Graphics& g)
{
    if (projectState == nullptr)
        return;

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (!notesNode.isValid())
        return;

    const double bpm = (currentBPM > 0)
        ? (double)currentBPM
        : (double)projectState->getState().getProperty(Project::IDs::bpm, 120.0);
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, bpm);
    const float pixelsPerSecond = 100.0f * hZoom;

    // Collect notes belonging to this track and group into 4-bar clip blocks
    std::map<int, std::vector<MiniNote>> notesByClipBlock;
    int minPitch = 127;
    int maxPitch = 0;
    int highestBar = 0;

    for (int i = 0; i < notesNode.getNumChildren(); ++i)
    {
        auto n = notesNode.getChild(i);
        if (!n.hasType(Project::IDs::NOTE))
            continue;
        if ((int)n.getProperty(Project::IDs::channel, 0) != trackIndex)
            continue;

        MiniNote mn;
        mn.startBeats = (double)n.getProperty(Project::IDs::start, 0.0);
        mn.lengthBeats = juce::jmax(0.125, (double)n.getProperty(Project::IDs::length, 0.25));
        mn.pitch = (int)n.getProperty(Project::IDs::noteNumber, 60);

        minPitch = juce::jmin(minPitch, mn.pitch);
        maxPitch = juce::jmax(maxPitch, mn.pitch);

        const int barIdx = juce::jmax(0, (int)std::floor(mn.startBeats / 4.0));
        const int endBar = juce::jmax(barIdx + 1, (int)std::ceil((mn.startBeats + mn.lengthBeats) / 4.0));
        highestBar = juce::jmax(highestBar, endBar);

        const int blockStartBar = (barIdx / 4) * 4;
        notesByClipBlock[blockStartBar].push_back(mn);
    }

    if (notesByClipBlock.empty())
    {
        g.setColour(AppColours::textDisabled.withAlpha(0.6f));
        g.setFont(juce::Font(11.5f));
        g.drawText("Empty MIDI lane - double-click to open Piano Roll",
                   12, 0, 320, getHeight(), juce::Justification::centredLeft);
        return;
    }

    const int pitchSpan = juce::jmax(12, maxPitch - minPitch + 4);
    const int totalBars = juce::jmax(8, ((highestBar + 3) / 4) * 4);
    const auto clipBoundsVis = g.getClipBounds();

    for (const auto& [blockStartBar, blockNotes] : notesByClipBlock)
    {
        const double clipStartSec = (double)blockStartBar * 4.0 * secondsPerBeat;
        const double clipEndSec = (double)(blockStartBar + 4) * 4.0 * secondsPerBeat;
        const float x1 = (float)(clipStartSec * pixelsPerSecond) + 2.0f;
        const float x2 = (float)(clipEndSec * pixelsPerSecond) - 2.0f;

        if (x2 < (float)clipBoundsVis.getX() - 10.0f || x1 > (float)clipBoundsVis.getRight() + 10.0f)
            continue;

        const auto clipRect = juce::Rectangle<float>(x1, 5.0f, juce::jmax(18.0f, x2 - x1), (float)getHeight() - 11.0f);

        // Clip body
        g.setColour(trackColour.withAlpha(selected ? 0.22f : (hovered ? 0.19f : 0.15f)));
        g.fillRoundedRectangle(clipRect, 5.0f);

        // Colored clip header bar
        auto headerRect = clipRect.withHeight(18.0f);
        g.setColour(trackColour.withAlpha(selected ? 0.85f : 0.68f));
        g.fillRoundedRectangle(headerRect, 4.0f);

        // Clip title (Section - TrackName)
        const juce::String clipTitle = sectionNameForBar(blockStartBar, totalBars)
            + (trackName.isNotEmpty() ? (" - " + trackName) : juce::String());
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(10.5f, juce::Font::bold));
        g.drawFittedText(clipTitle, headerRect.toNearestInt().reduced(6, 0),
                         juce::Justification::centredLeft, 1);

        // Subtle border
        g.setColour(selected ? trackColour.brighter(0.2f) : trackColour.withAlpha(0.55f));
        g.drawRoundedRectangle(clipRect.reduced(0.5f), 5.0f, selected ? 1.4f : 1.0f);

        // Mini-MIDI note silhouettes inside clip body
        auto noteArea = clipRect.withTrimmedTop(21.0f).reduced(3.0f, 3.0f);
        if (noteArea.getHeight() >= 8.0f)
        {
            g.setColour(trackColour.brighter(0.45f).withAlpha(0.92f));
            const float noteH = juce::jlimit(2.0f, 5.5f, noteArea.getHeight() / (float)juce::jmin(18, pitchSpan));
            for (const auto& mn : blockNotes)
            {
                const float nx1 = (float)(mn.startBeats * secondsPerBeat * pixelsPerSecond);
                const float nx2 = (float)((mn.startBeats + mn.lengthBeats) * secondsPerBeat * pixelsPerSecond);
                const float clampedX1 = juce::jmax(noteArea.getX(), nx1);
                const float clampedW = juce::jmax(2.5f, juce::jmin(noteArea.getRight(), nx2) - clampedX1);
                if (clampedX1 >= noteArea.getRight())
                    continue;

                const float normPitch = (float)(mn.pitch - minPitch) / (float)pitchSpan;
                const float ny = noteArea.getBottom() - noteH - normPitch * (noteArea.getHeight() - noteH);
                g.fillRoundedRectangle(clampedX1, ny, clampedW, noteH, 1.0f);
            }
        }
    }
}

void TrackLaneContent::resized()
{
    if (pianoRoll && expanded)
    {
        pianoRoll->setBounds(getLocalBounds());
        pianoRoll->setHorizontalZoom(hZoom);
    }
}


//==============================================================================
// ArrangementView
//==============================================================================

ArrangementView::ArrangementView(mmg::AudioEngine& engine)
    : audioEngine(engine)
{
    setupToolbar();

    // Track list on left
    trackList.addListener(this);
    addAndMakeVisible(trackList);
    
    // Lanes viewport
    lanesViewport.setViewedComponent(&lanesContent, false);
    lanesViewport.setScrollBarsShown(true, true);
    addAndMakeVisible(lanesViewport);
    
    // Synchronize scrollbars
    lanesViewport.getVerticalScrollBar().addListener(this);
    lanesViewport.getHorizontalScrollBar().addListener(this);
    trackList.getViewport().getVerticalScrollBar().addListener(this);
    
    // Listen to AudioEngine for playhead & live meter updates
    audioEngine.addListener(this);
    playheadPosition = audioEngine.getPlaybackPosition();
    startTimerHz(30);

    syncTrackLanes();
    updateRangeReadout();
    updateMixModeButtonState();
}

ArrangementView::~ArrangementView()
{
    stopTimer();
    audioEngine.removeListener(this);

    lanesViewport.getVerticalScrollBar().removeListener(this);
    lanesViewport.getHorizontalScrollBar().removeListener(this);
    trackList.getViewport().getVerticalScrollBar().removeListener(this);
    
    if (projectState)
        projectState->removeStateListener(this);
    
    trackList.removeListener(this);
}

void ArrangementView::setupToolbar()
{
    snapLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    snapLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    snapLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(snapLabel);

    snapCombo.addItem("Off", 1);
    snapCombo.addItem("1 Bar", 2);
    snapCombo.addItem("1/2", 3);
    snapCombo.addItem("1/4", 4);
    snapCombo.addItem("1/8", 5);
    snapCombo.addItem("1/16", 6);
    snapCombo.setSelectedId(4, juce::dontSendNotification);
    snapCombo.setTooltip("Grid snap resolution for ruler scrubbing and bar-range selection");
    snapCombo.onChange = [this]() {
        switch (snapCombo.getSelectedId())
        {
            case 1: snapDivisionPerBar = 0;  break;
            case 2: snapDivisionPerBar = 1;  break;
            case 3: snapDivisionPerBar = 2;  break;
            case 4: snapDivisionPerBar = 4;  break;
            case 5: snapDivisionPerBar = 8;  break;
            case 6: snapDivisionPerBar = 16; break;
            default: snapDivisionPerBar = 4; break;
        }
        repaint();
    };
    addAndMakeVisible(snapCombo);

    loopRangeButton.setClickingTogglesState(true);
    loopRangeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    loopRangeButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    loopRangeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loopRangeButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    loopRangeButton.setTooltip("Toggle playback loop brace (drag top strip of ruler to adjust bar range)");
    loopRangeButton.onClick = [this]() {
        loopRangeEnabled = loopRangeButton.getToggleState();
        hasCustomLoopRange = hasCustomLoopRange || loopRangeEnabled;
        syncLoopRegionToEngine(loopRangeEnabled);
        audioEngine.setLooping(loopRangeEnabled);
        repaint();
    };
    addAndMakeVisible(loopRangeButton);

    rangeReadoutLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    rangeReadoutLabel.setColour(juce::Label::textColourId, AppColours::primaryLight);
    rangeReadoutLabel.setJustificationType(juce::Justification::centred);
    rangeReadoutLabel.setTooltip("Active bar range for Loop & Regenerate (drag top strip of ruler to select bars; double-click ruler to move playhead)");
    addAndMakeVisible(rangeReadoutLabel);

    regenerateRangeButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    regenerateRangeButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    regenerateRangeButton.setTooltip("Regenerate the selected bar range through the backend (/regenerate)");
    regenerateRangeButton.onClick = [this]() {
        juce::StringArray targetTracks;
        if (focusedTrackIndex >= 0)
        {
            if (auto* h = trackList.getTrackHeader(focusedTrackIndex))
                targetTracks.add(h->getTrackName());
        }
        const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
        const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
        listeners.call([&](Listener& l) {
            l.arrangementRegenerateRequested(sBar, eBar, targetTracks);
        });
    };
    addAndMakeVisible(regenerateRangeButton);

    mixModeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    mixModeButton.setColour(juce::TextButton::buttonOnColourId, AppColours::accent);
    mixModeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    mixModeButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    mixModeButton.setTooltip("Toggle between Mastered WAV render and Live Multi-Track Mix (Vol/Pan/M/S active in Live Mix)");
    mixModeButton.onClick = [this]() {
        if (audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded())
        {
            audioEngine.setPreferLiveTracksMix(!audioEngine.isPreferLiveTracksMix());
            updateMixModeButtonState();
        }
    };
    addAndMakeVisible(mixModeButton);

    followPlayheadButton.setClickingTogglesState(true);
    followPlayheadButton.setToggleState(true, juce::dontSendNotification);
    followPlayheadButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    followPlayheadButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    followPlayheadButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    followPlayheadButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    followPlayheadButton.setTooltip("Auto-scroll timeline viewport to follow playhead during playback");
    followPlayheadButton.onClick = [this]() {
        followPlayhead = followPlayheadButton.getToggleState();
    };
    addAndMakeVisible(followPlayheadButton);

    viewModeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    viewModeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    viewModeButton.setTooltip("Toggle all tracks between Hybrid Clip Blocks and Expanded Inline Piano Roll");
    viewModeButton.onClick = [this]() {
        allExpanded = !allExpanded;
        viewModeButton.setButtonText(allExpanded ? "Clips View" : "Expand All");
        trackList.setAllTracksExpanded(allExpanded);
    };
    addAndMakeVisible(viewModeButton);

    for (auto* btn : { &zoomOutButton, &zoomFitButton, &zoomInButton })
    {
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        addAndMakeVisible(*btn);
    }
    zoomOutButton.setTooltip("Zoom out timeline");
    zoomFitButton.setTooltip("Fit entire arrangement in view");
    zoomInButton.setTooltip("Zoom in timeline");

    zoomOutButton.onClick = [this]() { setHorizontalZoom(hZoom * 0.8f); };
    zoomFitButton.onClick = [this]() { zoomToShowFullSong(); };
    zoomInButton.onClick  = [this]() { setHorizontalZoom(hZoom * 1.25f); };
}

//==============================================================================
void ArrangementView::setProjectState(Project::ProjectState* state)
{
    if (projectState == state && projectState != nullptr)
    {
        refreshFromProjectState();
        return;
    }

    if (projectState)
        projectState->removeStateListener(this);
    
    projectState = state;
    
    if (projectState)
    {
        projectState->addStateListener(this);
        for (auto* lane : trackLanes)
            lane->setProjectState(projectState);
        refreshFromProjectState();
    }
}

void ArrangementView::refreshFromProjectState()
{
    if (!projectState)
        return;

    // Pick up newly imported native song BPM before syncing lanes and fitting song zoom
    if (auto genNode = projectState->getState().getChildWithName(Project::IDs::GENERATION);
        genNode.isValid() && genNode.hasProperty(Project::IDs::bpm))
    {
        const int importedBpm = juce::jlimit(40, 240, (int)std::round((double)genNode.getProperty(Project::IDs::bpm)));
        if (importedBpm >= 40 && importedBpm <= 240)
            currentBPM = importedBpm;
    }

    trackList.bindToProject(*projectState);
    syncTrackLanes();

    for (auto* lane : trackLanes)
        lane->setBPM(currentBPM);

    syncLaneAppearances();
    hasCustomLoopRange = false;
    updateMixModeButtonState();
    zoomToShowFullSong();
}

void ArrangementView::zoomToShowFullSong()
{
    if (!projectState)
        return;
    
    double maxTime = 0.0;
    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (notesNode.isValid())
    {
        double bpm = (currentBPM > 0)
            ? (double)currentBPM
            : (double)projectState->getState().getProperty(Project::IDs::bpm, 120.0);
        double secondsPerBeat = 60.0 / juce::jmax(40.0, bpm);
        
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            auto noteNode = notesNode.getChild(i);
            double startBeats = noteNode.getProperty(Project::IDs::start);
            double lengthBeats = noteNode.getProperty(Project::IDs::length);
            double endTime = (startBeats + lengthBeats) * secondsPerBeat;
            maxTime = juce::jmax(maxTime, endTime);
        }
    }
    
    maxTime = juce::jmax(maxTime * 1.12, 16.0);
    int viewportWidth = lanesViewport.getWidth() - 20;
    if (viewportWidth > 0 && maxTime > 0)
    {
        float pixelsPerSecond = (float)viewportWidth / (float)maxTime;
        float newZoom = pixelsPerSecond / 100.0f;
        setHorizontalZoom(juce::jlimit(0.15f, 3.0f, newZoom));
    }
}

void ArrangementView::setBPM(int bpm)
{
    currentBPM = juce::jlimit(40, 240, bpm);
    for (auto* lane : trackLanes)
        lane->setBPM(currentBPM);
    if (hasCustomLoopRange || loopRangeEnabled)
        syncLoopRegionToEngine(false);
    repaint();
}

void ArrangementView::setHorizontalZoom(float zoom)
{
    hZoom = juce::jlimit(0.1f, 10.0f, zoom);
    for (auto* lane : trackLanes)
        lane->setHorizontalZoom(hZoom);
    updateLanesLayout();
    repaint();
}

//==============================================================================
void ArrangementView::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Top DAW toolbar surface
    auto toolbarBounds = getLocalBounds().removeFromTop(toolbarHeight);
    g.setColour(AppColours::surface);
    g.fillRect(toolbarBounds);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(toolbarHeight - 1, 0.0f, (float)getWidth());
    
    // Timeline ruler directly below toolbar
    auto rulerBounds = getLocalBounds().withTrimmedTop(toolbarHeight).removeFromTop(rulerHeight);
    auto headerCorner = rulerBounds.removeFromLeft(trackListWidth);
    g.setColour(AppColours::surface.darker(0.12f));
    g.fillRect(headerCorner);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(headerCorner.getBottom() - 1, (float)headerCorner.getX(), (float)headerCorner.getRight());
    g.drawVerticalLine(headerCorner.getRight() - 1, (float)headerCorner.getY(), (float)headerCorner.getBottom());

    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    g.drawText("TRACKS", headerCorner.reduced(10, 0), juce::Justification::centredLeft);

    drawTimelineRuler(g, rulerBounds);
    
    if (hasFocusedTrack())
    {
        auto* header = trackList.getTrackHeader(focusedTrackIndex);
        juce::String focusLabel = "FOCUSED: " + (header ? header->getTrackName() : "Track " + juce::String(focusedTrackIndex + 1))
                                + " (Right-click to exit)";
        g.setColour(AppColours::accent);
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(focusLabel, rulerBounds.reduced(10, 0), juce::Justification::centredRight);
    }
}

void ArrangementView::resized()
{
    auto bounds = getLocalBounds();

    // Top DAW Editing Toolbar (36 px)
    auto toolbar = bounds.removeFromTop(toolbarHeight).reduced(8, 5);
    snapLabel.setBounds(toolbar.removeFromLeft(34));
    toolbar.removeFromLeft(4);
    snapCombo.setBounds(toolbar.removeFromLeft(66));
    toolbar.removeFromLeft(6);
    loopRangeButton.setBounds(toolbar.removeFromLeft(48));
    toolbar.removeFromLeft(5);
    rangeReadoutLabel.setBounds(toolbar.removeFromLeft(70));
    toolbar.removeFromLeft(5);
    regenerateRangeButton.setBounds(toolbar.removeFromLeft(86));

    zoomInButton.setBounds(toolbar.removeFromRight(26));
    toolbar.removeFromRight(3);
    zoomFitButton.setBounds(toolbar.removeFromRight(34));
    toolbar.removeFromRight(3);
    zoomOutButton.setBounds(toolbar.removeFromRight(26));
    toolbar.removeFromRight(6);
    viewModeButton.setBounds(toolbar.removeFromRight(78));
    toolbar.removeFromRight(6);
    followPlayheadButton.setBounds(toolbar.removeFromRight(52));
    toolbar.removeFromRight(6);
    mixModeButton.setBounds(toolbar.removeFromRight(84));

    // Timeline ruler space
    bounds.removeFromTop(rulerHeight);
    
    // Track list on left
    trackList.setBounds(bounds.removeFromLeft(trackListWidth));
    
    // Lanes viewport takes remaining area
    lanesViewport.setBounds(bounds);
    updateLanesLayout();
}

void ArrangementView::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    if (event.mods.isCtrlDown() || event.mods.isCommandDown())
    {
        float zoomFactor = wheel.deltaY > 0 ? 1.15f : 0.87f;
        setHorizontalZoom(hZoom * zoomFactor);
    }
    else
    {
        lanesViewport.mouseWheelMove(event, wheel);
    }
}

double ArrangementView::snapTimeSeconds(double rawSeconds) const
{
    if (snapDivisionPerBar <= 0 || currentBPM <= 0)
        return juce::jmax(0.0, rawSeconds);

    const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
    const double step = secondsPerBar / (double)snapDivisionPerBar;
    return juce::jmax(0.0, std::round(rawSeconds / step) * step);
}

int ArrangementView::barIndexFromRulerX(float x) const
{
    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f || currentBPM <= 0)
        return 0;

    const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
    const double timeSec = ((double)(x - (float)trackListWidth) + (double)lanesViewport.getViewPositionX()) / (double)pixelsPerSecond;
    return juce::jmax(0, (int)std::floor(timeSec / secondsPerBar));
}

void ArrangementView::mouseDown(const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
    {
        showContextMenu(event);
        return;
    }

    const int rulerTop = toolbarHeight;
    const int rulerBottom = toolbarHeight + rulerHeight;
    if (event.mods.isLeftButtonDown() && event.y >= rulerTop && event.y <= rulerBottom && event.x >= trackListWidth)
    {
        // Top 16px of ruler (section/loop strip) or Shift-click sets bar range for Loop & Regenerate
        if (event.y < rulerTop + 16 || event.mods.isShiftDown())
        {
            if (event.getNumberOfClicks() <= 1)
            {
                preDragSelectionStartBar = selectionStartBar;
                preDragSelectionEndBar = selectionEndBar;
                preDragHasCustomLoopRange = hasCustomLoopRange;
                capturedPreDragSelection = true;
            }
            isDraggingRange = true;
            hasCustomLoopRange = true;
            rangeDragAnchorBar = barIndexFromRulerX(event.position.x);
            selectionStartBar = rangeDragAnchorBar;
            selectionEndBar = rangeDragAnchorBar + 1;
            updateRangeReadout();
            syncLoopRegionToEngine(false);
            repaint();
        }
        else
        {
            capturedPreDragSelection = false;
            // Playhead is activated via double-click in the timeline ruler, or by grabbing
            // directly on the playhead handle itself to scrub smoothly.
            const double pixelsPerSecond = 100.0 * (double)hZoom;
            const double playheadScreenX = (double)trackListWidth
                                         + playheadPosition * pixelsPerSecond
                                         - (double)lanesViewport.getViewPositionX();
            if (std::abs((double)event.position.x - playheadScreenX) <= 12.0)
            {
                isScrubbingPlayhead = true;
                seekFromRulerX(event.position.x);
            }
        }
    }
}

void ArrangementView::mouseDoubleClick(const juce::MouseEvent& event)
{
    const int rulerTop = toolbarHeight;
    const int rulerBottom = toolbarHeight + rulerHeight;
    if (event.mods.isLeftButtonDown()
        && event.y >= rulerTop && event.y <= rulerBottom
        && event.x >= trackListWidth)
    {
        // Double-click in the timeline ruler activates/moves the playhead to that position.
        // If the first click landed in the top 16px loop strip, restore the previous bar
        // range so double-clicking to move the playhead never destroys a highlighted chorus.
        isDraggingRange = false;
        if (capturedPreDragSelection)
        {
            selectionStartBar = preDragSelectionStartBar;
            selectionEndBar = preDragSelectionEndBar;
            hasCustomLoopRange = preDragHasCustomLoopRange;
            capturedPreDragSelection = false;
            updateRangeReadout();
            syncLoopRegionToEngine(false);
        }
        seekFromRulerX(event.position.x);
        repaint();
    }
}

void ArrangementView::mouseDrag(const juce::MouseEvent& event)
{
    if (isDraggingRange)
    {
        const int curBar = barIndexFromRulerX(event.position.x);
        selectionStartBar = juce::jmin(rangeDragAnchorBar, curBar);
        selectionEndBar = juce::jmax(rangeDragAnchorBar, curBar) + 1;
        updateRangeReadout();
        syncLoopRegionToEngine(false);
        repaint();
    }
    else if (isScrubbingPlayhead)
    {
        seekFromRulerX(event.position.x);
    }
}

void ArrangementView::mouseUp(const juce::MouseEvent&)
{
    if (isDraggingRange)
    {
        isDraggingRange = false;
        syncLoopRegionToEngine(loopRangeEnabled);
        repaint();
    }
    if (isScrubbingPlayhead)
    {
        isScrubbingPlayhead = false;
        repaint();
    }
}

void ArrangementView::updateRangeReadout()
{
    const int s = juce::jmin(selectionStartBar, selectionEndBar) + 1;
    const int e = juce::jmax(selectionStartBar, selectionEndBar);
    rangeReadoutLabel.setText("Bars " + juce::String(s) + "-" + juce::String(juce::jmax(s, e)),
                              juce::dontSendNotification);
}

void ArrangementView::syncLoopRegionToEngine(bool snapPlayheadIfOutside)
{
    if (currentBPM <= 0)
        return;

    const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
    const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
    const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
    const double loopStartSec = (double)sBar * secondsPerBar;
    const double loopEndSec = (double)eBar * secondsPerBar;

    if (hasCustomLoopRange || loopRangeEnabled)
        audioEngine.setLoopRegion(loopStartSec, loopEndSec);
    else
        audioEngine.setLoopRegion(-1.0, -1.0);

    if (snapPlayheadIfOutside)
    {
        const double curPos = audioEngine.getPlaybackPosition();
        if (curPos < loopStartSec - 0.01 || curPos >= loopEndSec - 0.01)
        {
            playheadPosition = loopStartSec;
            audioEngine.setPlaybackPosition(loopStartSec);
        }
    }
}

void ArrangementView::updateMixModeButtonState()
{
    const bool hasAudio = audioEngine.hasAudioFileLoaded();
    const bool hasMidi = audioEngine.hasMidiLoaded();

    if (hasAudio && hasMidi)
    {
        const bool live = audioEngine.isPreferLiveTracksMix();
        mixModeButton.setEnabled(true);
        mixModeButton.setToggleState(live, juce::dontSendNotification);
        mixModeButton.setButtonText(live ? "Live Mix" : "Master WAV");
    }
    else if (hasAudio)
    {
        mixModeButton.setEnabled(false);
        mixModeButton.setToggleState(false, juce::dontSendNotification);
        mixModeButton.setButtonText("Master WAV");
    }
    else
    {
        mixModeButton.setEnabled(false);
        mixModeButton.setToggleState(true, juce::dontSendNotification);
        mixModeButton.setButtonText("Live Mix");
    }
}

void ArrangementView::seekFromRulerX(float x)
{
    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f)
        return;

    const int viewportScrollX = lanesViewport.getViewPositionX();
    double timeSeconds = ((double)(x - (float)trackListWidth) + (double)viewportScrollX) / (double)pixelsPerSecond;
    timeSeconds = snapTimeSeconds(timeSeconds);

    const double totalDuration = audioEngine.getTotalDuration();
    if (totalDuration > 0.0)
        timeSeconds = juce::jmin(timeSeconds, totalDuration);

    playheadPosition = timeSeconds;
    audioEngine.setPlaybackPosition(timeSeconds);
    repaint();
}

void ArrangementView::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    juce::Component::SafePointer<ArrangementView> safeThis(this);
    juce::MessageManager::callAsync([safeThis, newState]() {
        if (safeThis == nullptr)
            return;
        if (newState == mmg::AudioEngine::TransportState::Stopped)
            safeThis->playheadPosition = 0.0;
        else
            safeThis->playheadPosition = safeThis->audioEngine.getPlaybackPosition();
        safeThis->updateTrackMeters();
        safeThis->repaint();
    });
}

void ArrangementView::playbackPositionChanged(double positionSeconds)
{
    juce::Component::SafePointer<ArrangementView> safeThis(this);
    juce::MessageManager::callAsync([safeThis, positionSeconds]() {
        if (safeThis == nullptr)
            return;
        safeThis->playheadPosition = positionSeconds;
        safeThis->repaint();
    });
}

void ArrangementView::updateTrackMeters()
{
    const int count = trackList.getTrackCount();
    if (!audioEngine.isPlaying() || projectState == nullptr || currentBPM <= 0)
    {
        for (int i = 0; i < count; ++i)
            if (auto* h = trackList.getTrackHeader(i))
                h->setMeterLevel(0.0f);
        return;
    }

    bool anySolo = false;
    for (int i = 0; i < count; ++i)
        if (auto* h = trackList.getTrackHeader(i))
            if (h->isSoloed())
                anySolo = true;

    const double currentBeat = playheadPosition * ((double)currentBPM / 60.0);
    std::vector<float> peaks((size_t)juce::jmax(1, count), 0.0f);

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (notesNode.isValid())
    {
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            auto n = notesNode.getChild(i);
            if (!n.hasType(Project::IDs::NOTE))
                continue;
            const double s = (double)n.getProperty(Project::IDs::start, 0.0);
            const double l = (double)n.getProperty(Project::IDs::length, 0.25);
            if (currentBeat >= s && currentBeat <= s + l)
            {
                const int ch = (int)n.getProperty(Project::IDs::channel, 0);
                if (ch >= 0 && ch < count)
                {
                    const float vel = juce::jlimit(0.15f, 1.0f, (float)(int)n.getProperty(Project::IDs::velocity, 96) / 127.0f);
                    const float decay = (float)juce::jlimit(0.35, 1.0, 1.0 - (currentBeat - s) / juce::jmax(0.25, l) * 0.55);
                    peaks[(size_t)ch] = juce::jmax(peaks[(size_t)ch], vel * decay);
                }
            }
        }
    }

    for (int i = 0; i < count; ++i)
    {
        if (auto* h = trackList.getTrackHeader(i))
        {
            const bool audible = !h->isMuted() && (!anySolo || h->isSoloed());
            h->setMeterLevel(audible ? (peaks[(size_t)i] * h->getVolume()) : 0.0f);
        }
    }
}

void ArrangementView::timerCallback()
{
    if (!isShowing())
        return;

    // Keep Loop pill and Master WAV / Live Mix pill synced with AudioEngine state
    const bool engineLooping = audioEngine.isLooping();
    if (loopRangeEnabled != engineLooping)
    {
        loopRangeEnabled = engineLooping;
        loopRangeButton.setToggleState(loopRangeEnabled, juce::dontSendNotification);
        if (loopRangeEnabled && hasCustomLoopRange)
            syncLoopRegionToEngine(audioEngine.isPlaying());
        repaint();
    }
    updateMixModeButtonState();

    if (audioEngine.isPlaying() && !isScrubbingPlayhead)
    {
        double pos = audioEngine.getPlaybackPosition();

        // Enforce active Loop brace range (both start and end bounds)
        if (loopRangeEnabled && hasCustomLoopRange && currentBPM > 0)
        {
            const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
            const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
            const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
            const double loopStartSec = (double)sBar * secondsPerBar;
            const double loopEndSec = (double)eBar * secondsPerBar;
            if (pos < loopStartSec - 0.02 || pos >= loopEndSec)
            {
                pos = loopStartSec;
                playheadPosition = loopStartSec;
                audioEngine.setPlaybackPosition(loopStartSec);
            }
        }

        if (std::abs(pos - playheadPosition) > 0.005)
        {
            playheadPosition = pos;

            // Playhead auto-follow: keep playhead smoothly visible in the Arrange viewport & ruler
            if (followPlayhead)
            {
                const int viewW = lanesViewport.getWidth();
                if (viewW > 48)
                {
                    const double pixelsPerSecond = 100.0 * (double)hZoom;
                    const double playheadContentX = playheadPosition * pixelsPerSecond;
                    const int viewX = lanesViewport.getViewPositionX();
                    if (playheadContentX < (double)viewX + 8.0
                        || playheadContentX > (double)viewX + (double)viewW * 0.82)
                    {
                        const int targetX = juce::jmax(0, (int)std::round(playheadContentX - (double)viewW * 0.16));
                        isSyncingScroll = true;
                        lanesViewport.setViewPosition(targetX, lanesViewport.getViewPositionY());
                        syncScrollFromViewport();
                        isSyncingScroll = false;
                    }
                }
            }

            repaint();
        }
        updateTrackMeters();
    }
}

void ArrangementView::showContextMenu(const juce::MouseEvent& event)
{
    juce::PopupMenu menu;
    int clickedTrackIndex = -1;
    auto localPos = event.position;
    
    if (localPos.x > trackListWidth && localPos.y > toolbarHeight + rulerHeight)
    {
        int y = (int)localPos.y - (toolbarHeight + rulerHeight) + lanesViewport.getViewPositionY() - trackList.getSectionHeaderHeight();
        int currentY = 0;
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            int h = trackLanes[i]->getHeight();
            if (y >= currentY && y < currentY + h)
            {
                clickedTrackIndex = i;
                break;
            }
            currentY += h;
        }
    }
    
    if (clickedTrackIndex >= 0)
    {
        auto* header = trackList.getTrackHeader(clickedTrackIndex);
        juce::String trackName = header ? header->getTrackName() : "Track " + juce::String(clickedTrackIndex + 1);
        
        if (focusedTrackIndex == clickedTrackIndex)
            menu.addItem(1, "Exit Focus View");
        else
            menu.addItem(2, "Focus: " + trackName);
        
        menu.addSeparator();
        menu.addItem(3, (header && header->isExpanded()) ? "Collapse to Clips" : "Expand Inline Piano Roll");
        menu.addItem(7, "Open in Full Piano Roll");
        menu.addItem(8, "Duplicate Track");
        menu.addSeparator();
        menu.addItem(20, "Regenerate Track (" + rangeReadoutLabel.getText() + ")");
        menu.addItem(21, "Regenerate All Tracks (" + rangeReadoutLabel.getText() + ")");
        menu.addSeparator();
        menu.addItem(6, "Delete Track", trackList.getTrackCount() > 1);
    }
    else if (hasFocusedTrack())
    {
        menu.addItem(1, "Exit Focus View");
    }
    
    menu.addSeparator();
    menu.addItem(10, "Zoom to Fit");
    menu.addItem(11, "Reset Zoom (100%)");
    
    juce::Component::SafePointer<ArrangementView> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
        juce::Rectangle<int>(event.getScreenX(), event.getScreenY(), 1, 1)),
        [safeThis, clickedTrackIndex](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            switch (result)
            {
                case 1: safeThis->clearFocusedTrack(); break;
                case 2: safeThis->setFocusedTrack(clickedTrackIndex); break;
                case 3:
                    if (auto* h = safeThis->trackList.getTrackHeader(clickedTrackIndex))
                    {
                        h->setExpanded(!h->isExpanded());
                        safeThis->trackExpandedChanged(clickedTrackIndex, h->isExpanded());
                    }
                    break;
                case 6:
                    if (clickedTrackIndex >= 0)
                    {
                        if (safeThis->focusedTrackIndex == clickedTrackIndex)
                            safeThis->clearFocusedTrack();
                        else if (safeThis->focusedTrackIndex > clickedTrackIndex)
                            safeThis->focusedTrackIndex--;
                        safeThis->trackList.removeTrack(clickedTrackIndex);
                    }
                    break;
                case 7:
                    if (clickedTrackIndex >= 0)
                        safeThis->trackOpenPianoRollRequested(clickedTrackIndex);
                    break;
                case 8:
                    if (clickedTrackIndex >= 0)
                        safeThis->trackList.duplicateTrack(clickedTrackIndex);
                    break;
                case 10: safeThis->zoomToShowFullSong(); break;
                case 11: safeThis->setHorizontalZoom(1.0f); break;
                case 20:
                    if (clickedTrackIndex >= 0)
                    {
                        juce::StringArray tracks;
                        if (auto* h = safeThis->trackList.getTrackHeader(clickedTrackIndex))
                            tracks.add(h->getTrackName());
                        else
                            tracks.add("Track " + juce::String(clickedTrackIndex + 1));
                        safeThis->listeners.call([&](Listener& l) {
                            l.arrangementRegenerateRequested(safeThis->selectionStartBar, safeThis->selectionEndBar, tracks);
                        });
                    }
                    break;
                case 21:
                {
                    juce::StringArray emptyTracks;
                    safeThis->listeners.call([&](Listener& l) {
                        l.arrangementRegenerateRequested(safeThis->selectionStartBar, safeThis->selectionEndBar, emptyTracks);
                    });
                    break;
                }
                default: break;
            }
        });
}

void ArrangementView::setFocusedTrack(int trackIndex)
{
    if (focusedTrackIndex == trackIndex)
        return;
    focusedTrackIndex = trackIndex;
    if (focusedTrackIndex >= 0)
        trackList.selectTrack(focusedTrackIndex);
    updateLanesLayout();
    repaint();
}

//==============================================================================
void ArrangementView::trackSelectionChanged(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackSelected, trackIndex);
    syncLaneAppearances();
}

void ArrangementView::trackCountChanged(int)
{
    syncTrackLanes();
}

void ArrangementView::trackExpandedChanged(int trackIndex, bool expanded)
{
    if (trackIndex >= 0 && trackIndex < trackLanes.size())
        trackLanes[trackIndex]->setExpanded(expanded);
    trackList.resized();
    updateLanesLayout();
    repaint();
}

void ArrangementView::trackOpenPianoRollRequested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackPianoRollRequested, trackIndex);
}

void ArrangementView::trackOrderChanged(int fromIndex, int toIndex)
{
    if (fromIndex >= 0 && fromIndex < trackLanes.size()
        && toIndex >= 0 && toIndex < trackLanes.size())
    {
        trackLanes.move(fromIndex, toIndex);
        for (int i = 0; i < trackLanes.size(); ++i)
            trackLanes[i]->setTrackIndex(i);
        syncLaneAppearances();
        updateLanesLayout();
        repaint();
    }
}

void ArrangementView::trackColourChanged(int trackIndex, juce::Colour)
{
    juce::ignoreUnused(trackIndex);
    syncLaneAppearances();
}

void ArrangementView::trackInstrumentSelected(int trackIndex, const juce::String& instrumentId)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackInstrumentSelected, trackIndex, instrumentId);
}

void ArrangementView::trackLoadSF2Requested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackLoadSF2Requested, trackIndex);
}

void ArrangementView::trackLoadSFZRequested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackLoadSFZRequested, trackIndex);
}

//==============================================================================
void ArrangementView::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::TRACK) && property == Project::IDs::name)
        syncLaneAppearances();
    else if (tree.hasType(Project::IDs::NOTE))
        repaint();
}

void ArrangementView::valueTreeChildAdded(juce::ValueTree&, juce::ValueTree& child)
{
    if (child.hasType(Project::IDs::NOTES) && projectState)
    {
        // Atomic bulk import (MIXER already swapped immediately before NOTES):
        // rebuild headers, lanes, mix button, and song zoom in one single pass.
        refreshFromProjectState();
    }
    else if (child.hasType(Project::IDs::TRACK) && projectState)
    {
        trackList.bindToProject(*projectState);
        syncTrackLanes();
    }
    else if (child.hasType(Project::IDs::NOTE))
    {
        for (auto* lane : trackLanes)
            lane->repaint();
    }
}

void ArrangementView::valueTreeChildRemoved(juce::ValueTree&, juce::ValueTree& child, int)
{
    if (child.hasType(Project::IDs::TRACK))
        syncTrackLanes();
    else if (child.hasType(Project::IDs::NOTE))
        for (auto* lane : trackLanes)
            lane->repaint();
}

//==============================================================================
void ArrangementView::scrollBarMoved(juce::ScrollBar* scrollBar, double newRangeStart)
{
    if (isSyncingScroll)
        return;
    
    isSyncingScroll = true;
    if (scrollBar == &lanesViewport.getVerticalScrollBar())
    {
        trackList.getViewport().setViewPosition(
            trackList.getViewport().getViewPositionX(), (int)newRangeStart);
    }
    else if (scrollBar == &trackList.getViewport().getVerticalScrollBar())
    {
        lanesViewport.setViewPosition(
            lanesViewport.getViewPositionX(), (int)newRangeStart);
    }
    else if (scrollBar == &lanesViewport.getHorizontalScrollBar())
    {
        syncScrollFromViewport();
    }
    isSyncingScroll = false;
    repaint();
}

void ArrangementView::syncScrollFromViewport()
{
    float pixelsPerSecond = 100.0f * hZoom;
    scrollX = lanesViewport.getViewPositionX() / pixelsPerSecond;
    for (auto* lane : trackLanes)
        if (lane != nullptr && lane->isExpanded())
            lane->repaint();
    repaint();
}

//==============================================================================
void ArrangementView::syncTrackLanes()
{
    int trackCount = trackList.getTrackCount();
    while (trackLanes.size() > trackCount)
        trackLanes.removeLast();
    
    while (trackLanes.size() < trackCount)
    {
        int laneIndex = trackLanes.size();
        auto* lane = trackLanes.add(new TrackLaneContent(laneIndex, audioEngine));
        lane->onZoomRequested = [this](float newZoom) { setHorizontalZoom(newZoom); };
        lane->onTrackClicked = [this](int idx) { trackList.selectTrack(idx); };
        lane->onClipDoubleClicked = [this](int idx) {
            if (auto* header = trackList.getTrackHeader(idx))
            {
                header->setExpanded(!header->isExpanded());
                trackExpandedChanged(idx, header->isExpanded());
            }
        };
        if (projectState)
            lane->setProjectState(projectState);
        lane->setBPM(currentBPM);
        lane->setHorizontalZoom(hZoom);
        lanesContent.addAndMakeVisible(lane);
    }
    
    syncLaneAppearances();
    updateLanesLayout();
}

void ArrangementView::syncLaneAppearances()
{
    const int selIdx = trackList.getSelectedTrackIndex();
    for (int i = 0; i < trackLanes.size(); ++i)
    {
        if (auto* h = trackList.getTrackHeader(i))
            trackLanes[i]->setTrackAppearance(h->getTrackName(), h->getTrackColour(), i == selIdx);
    }
}

void ArrangementView::updateLanesLayout()
{
    const int sectionHeaderOffset = trackList.getSectionHeaderHeight();
    int y = sectionHeaderOffset;
    const float totalDuration = 600.0f;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int contentWidth = juce::jmax(juce::jmax(1000, lanesViewport.getWidth()), (int)(totalDuration * pixelsPerSecond));
    const int viewportHeight = lanesViewport.getHeight();
    
    if (focusedTrackIndex >= 0 && focusedTrackIndex < trackLanes.size())
    {
        const int focusedHeight = juce::jmax(220, viewportHeight / 2);
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            if (i == focusedTrackIndex)
            {
                trackLanes[i]->setVisible(true);
                trackLanes[i]->setExpanded(true);
                trackLanes[i]->setBounds(0, 0, contentWidth, focusedHeight);
            }
            else
            {
                trackLanes[i]->setVisible(false);
            }
        }
        lanesContent.setSize(contentWidth, focusedHeight);
    }
    else
    {
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            trackLanes[i]->setVisible(true);
            const int h = trackList.getTrackHeightFor(i);
            trackLanes[i]->setBounds(0, y, contentWidth, h);
            y += h;
        }
        lanesContent.setSize(contentWidth, juce::jmax(y, viewportHeight));
    }
}

int ArrangementView::estimateSongBars() const
{
    int highestBar = 8;
    if (projectState != nullptr)
    {
        auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
        if (notesNode.isValid())
        {
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto n = notesNode.getChild(i);
                if (!n.hasType(Project::IDs::NOTE)) continue;
                const double endBeat = (double)n.getProperty(Project::IDs::start, 0.0)
                                     + (double)n.getProperty(Project::IDs::length, 0.25);
                highestBar = juce::jmax(highestBar, (int)std::ceil(endBeat / 4.0));
            }
        }
    }
    return juce::jmax(8, ((highestBar + 3) / 4) * 4);
}

void ArrangementView::drawTimelineRuler(juce::Graphics& g, juce::Rectangle<int> bounds)
{
    g.setColour(AppColours::surface);
    g.fillRect(bounds);

    auto sectionStrip = bounds.removeFromTop(16);
    g.setColour(AppColours::surface.darker(0.14f));
    g.fillRect(sectionStrip);
    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawHorizontalLine(sectionStrip.getBottom() - 1, (float)sectionStrip.getX(), (float)sectionStrip.getRight());
    g.drawHorizontalLine(bounds.getBottom() - 1, (float)bounds.getX(), (float)bounds.getRight());
    
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
    const double secondsPerBar = secondsPerBeat * 4.0;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int viewportScrollX = lanesViewport.getViewPositionX();

    // Draw song section pills in top 16px strip
    {
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(sectionStrip);
        const int totalBars = estimateSongBars();
        for (int b = 0; b < totalBars; b += 4)
        {
            const float sx = (float)sectionStrip.getX() + (float)((double)b * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            const float sw = (float)(4.0 * secondsPerBar * pixelsPerSecond);
            if (sx + sw < sectionStrip.getX() || sx > sectionStrip.getRight())
                continue;

            auto pill = juce::Rectangle<float>(sx + 1.0f, (float)sectionStrip.getY() + 1.0f, juce::jmax(18.0f, sw - 2.0f), 13.0f);
            g.setColour(AppColours::surfaceAlt);
            g.fillRoundedRectangle(pill, 3.0f);
            g.setColour(AppColours::textSecondary);
            g.setFont(juce::Font(9.5f, juce::Font::bold));
            g.drawFittedText(sectionNameForBar(b, totalBars), pill.toNearestInt().reduced(4, 0),
                             juce::Justification::centredLeft, 1);
        }

        // Draw active Loop / Selection Brace on top strip
        const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
        const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
        const float lx1 = (float)sectionStrip.getX() + (float)((double)sBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        const float lx2 = (float)sectionStrip.getX() + (float)((double)eBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        if (lx2 > sectionStrip.getX() && lx1 < sectionStrip.getRight())
        {
            auto brace = juce::Rectangle<float>(lx1, (float)sectionStrip.getY() + 1.0f, juce::jmax(6.0f, lx2 - lx1), 13.0f);
            const auto braceCol = loopRangeEnabled ? AppColours::primary : AppColours::accent;
            g.setColour(braceCol.withAlpha(loopRangeEnabled ? 0.55f : 0.30f));
            g.fillRoundedRectangle(brace, 3.0f);
            g.setColour(braceCol);
            g.drawRoundedRectangle(brace, 3.0f, 1.3f);
        }
    }

    // Draw 1-indexed Bar numbers in bottom 20px strip
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    for (double time = 0.0; time < 600.0; time += secondsPerBar)
    {
        float x = bounds.getX() + (float)(time * pixelsPerSecond) - viewportScrollX;
        if (x < bounds.getX() - 40 || x > bounds.getRight() + 40)
            continue;
        
        int bar, beat, tick;
        timeToBarBeat(time, bar, beat, tick);
        g.setColour(AppColours::textPrimary);
        g.drawText(juce::String(bar + 1), (int)x + 4, bounds.getY(), 36, bounds.getHeight(),
                   juce::Justification::centredLeft);
    }
}

void ArrangementView::paintOverChildren(juce::Graphics& g)
{
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
    const double secondsPerBar = secondsPerBeat * 4.0;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int viewportScrollX = lanesViewport.getViewPositionX();

    auto chooseGridDivisionsPerBeat = [](float pixelsPerBeat) {
        if (pixelsPerBeat >= 140.0f) return 4;
        if (pixelsPerBeat >= 80.0f)  return 2;
        return 1;
    };
    const float pixelsPerBeat = (float)(secondsPerBeat * pixelsPerSecond);
    const int gridDiv = chooseGridDivisionsPerBeat(pixelsPerBeat);
    const double stepSeconds = secondsPerBeat / (double)gridDiv;
    
    auto gridArea = getLocalBounds().withTrimmedTop(toolbarHeight);
    gridArea.removeFromLeft(trackListWidth);
    const int rulerTop = toolbarHeight;
    const int rulerBottom = toolbarHeight + rulerHeight;
    const int lanesBottom = gridArea.getBottom();

    // Shaded Loop / Regenerate bar-range overlay across lanes
    {
        juce::Graphics::ScopedSaveState clipState(g);
        g.reduceClipRegion(gridArea.withTop(rulerBottom));
        const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
        const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
        const float rx1 = (float)gridArea.getX() + (float)((double)sBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        const float rx2 = (float)gridArea.getX() + (float)((double)eBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        if (rx2 > gridArea.getX() && rx1 < gridArea.getRight())
        {
            const auto rangeCol = loopRangeEnabled ? AppColours::primary : AppColours::accent;
            g.setColour(rangeCol.withAlpha(loopRangeEnabled ? 0.08f : 0.04f));
            g.fillRect(rx1, (float)rulerBottom, rx2 - rx1, (float)(lanesBottom - rulerBottom));
            g.setColour(rangeCol.withAlpha(0.45f));
            g.drawVerticalLine((int)rx1, (float)rulerBottom, (float)lanesBottom);
            g.drawVerticalLine((int)rx2, (float)rulerBottom, (float)lanesBottom);
        }
    }
    
    // Unified bar/beat grid lines
    for (double time = 0.0; time < 600.0; time += stepSeconds)
    {
        float x = gridArea.getX() + (float)(time * pixelsPerSecond) - viewportScrollX;
        if (x < gridArea.getX() - 2 || x > gridArea.getRight() + 2)
            continue;
        
        const double beats = time / secondsPerBeat;
        const int subIndex = (int)std::llround(beats * (double)gridDiv);
        const bool isBar = (subIndex % (gridDiv * 4)) == 0;
        const bool isBeat = (subIndex % gridDiv) == 0;
        
        if (isBar)
        {
            g.setColour(AppColours::border.withAlpha(0.65f));
            g.drawLine(x, (float)(rulerTop + 16), x, (float)lanesBottom, 1.3f);
        }
        else if (isBeat)
        {
            g.setColour(AppColours::border.withAlpha(0.24f));
            g.drawVerticalLine((int)x, (float)rulerBottom, (float)lanesBottom);
            g.setColour(AppColours::textSecondary.withAlpha(0.35f));
            g.drawVerticalLine((int)x, (float)(rulerBottom - 5), (float)rulerBottom);
        }
        else
        {
            g.setColour(AppColours::border.withAlpha(0.11f));
            g.drawVerticalLine((int)x, (float)rulerBottom, (float)lanesBottom);
        }
    }

    // Playhead cap in ruler + full-height vertical playhead line
    {
        const float playheadX = (float)gridArea.getX() + (float)(playheadPosition * pixelsPerSecond) - (float)viewportScrollX;
        if (playheadX >= (float)gridArea.getX() - 8.0f && playheadX <= (float)gridArea.getRight() + 8.0f)
        {
            juce::Graphics::ScopedSaveState clipState(g);
            g.reduceClipRegion(gridArea);

            const auto accent = AppColours::primaryLight;
            g.setColour(accent);
            g.drawLine(playheadX, (float)(rulerTop + 18), playheadX, (float)lanesBottom, 2.0f);

            juce::Path handle;
            handle.startNewSubPath(playheadX - 6.5f, (float)(rulerTop + 16));
            handle.lineTo(playheadX + 6.5f, (float)(rulerTop + 16));
            handle.lineTo(playheadX + 6.5f, (float)(rulerTop + 23));
            handle.lineTo(playheadX, (float)(rulerTop + 30));
            handle.lineTo(playheadX - 6.5f, (float)(rulerTop + 23));
            handle.closeSubPath();

            g.setColour(accent);
            g.fillPath(handle);
            g.setColour(juce::Colours::white.withAlpha(0.9f));
            g.strokePath(handle, juce::PathStrokeType(1.0f));

            if (isScrubbingPlayhead)
            {
                const int secs = juce::jmax(0, (int)playheadPosition);
                const juce::String pill = juce::String(secs / 60) + ":" + juce::String(secs % 60).paddedLeft('0', 2);
                const int pillW = 44;
                const int pillH = 16;
                int pillX = (int)playheadX + 10;
                if (pillX + pillW > gridArea.getRight() - 4)
                    pillX = (int)playheadX - pillW - 10;
                juce::Rectangle<int> pillRect(pillX, rulerTop + 18, pillW, pillH);
                g.setColour(AppColours::surfaceAlt);
                g.fillRoundedRectangle(pillRect.toFloat(), 4.0f);
                g.setColour(accent);
                g.drawRoundedRectangle(pillRect.toFloat(), 4.0f, 1.0f);
                g.setColour(AppColours::textPrimary);
                g.setFont(10.5f);
                g.drawText(pill, pillRect, juce::Justification::centred);
            }
        }
    }
}

//==============================================================================
void ArrangementView::timeToBarBeat(double timeSeconds, int& bar, int& beat, int& tick) const
{
    if (currentBPM <= 0)
    {
        bar = 0; beat = 0; tick = 0;
        return;
    }
    const double secondsPerBeat = 60.0 / (double)currentBPM;
    const double beatsTotal = timeSeconds / secondsPerBeat;
    const int beatsInt = (int)beatsTotal;
    bar = beatsInt / 4;
    beat = beatsInt % 4;
    tick = (int)((beatsTotal - beatsInt) * 480.0);
}

juce::String ArrangementView::formatBarBeat(double timeSeconds) const
{
    int bar, beat, tick;
    timeToBarBeat(timeSeconds, bar, beat, tick);
    return juce::String(bar + 1) + "." + juce::String(beat + 1) + "." + juce::String(tick).paddedLeft('0', 3);
}

} // namespace UI
