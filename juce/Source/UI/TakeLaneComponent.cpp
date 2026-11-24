/*
  ==============================================================================

    TakeLaneComponent.cpp
    
    Implementation of take lane UI components.

  ==============================================================================
*/

#include "TakeLaneComponent.h"
#include "Theme/ColourScheme.h"

//==============================================================================
// TakeLaneItem
//==============================================================================

TakeLaneItem::TakeLaneItem(const TakeLane& take)
    : takeLane(take)
{
    playButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    stopButton.setColour(juce::TextButton::buttonColourId, AppColours::error.withAlpha(0.85f));

    for (auto* b : { &muteButton, &soloButton, &keepButton, &favoriteButton })
    {
        b->setClickingTogglesState(true);
        b->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        b->setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    }
    muteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::error);
    soloButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning);
    keepButton.setColour(juce::TextButton::buttonOnColourId, AppColours::success);
    favoriteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::accent);

    muteButton.setTooltip("Mute this take");
    soloButton.setTooltip("Solo this take");
    keepButton.setTooltip("Keep this take");
    favoriteButton.setTooltip("Favorite this take");
    playButton.setTooltip("Audition this take");
    stopButton.setTooltip("Stop audition");

    playButton.onClick = [this]()
    {
        if (onPlayClicked)
            onPlayClicked(takeLane.takeId, takeLane.midiPath);
    };
    stopButton.onClick = [this]()
    {
        if (onStopClicked)
            onStopClicked();
    };
    muteButton.onClick = [this]()
    {
        setMuted(muteButton.getToggleState());
        if (onMuteToggled)
            onMuteToggled(takeLane.takeId, muted);
    };
    soloButton.onClick = [this]()
    {
        setSolo(soloButton.getToggleState());
        if (onSoloToggled)
            onSoloToggled(takeLane.takeId, solo);
    };
    keepButton.onClick = [this]()
    {
        setKept(keepButton.getToggleState());
        if (onKeepToggled)
            onKeepToggled(takeLane.takeId, kept);
    };
    favoriteButton.onClick = [this]()
    {
        setFavorite(favoriteButton.getToggleState());
        if (onFavoriteToggled)
            onFavoriteToggled(takeLane.takeId, favorite);
    };

    addAndMakeVisible(playButton);
    addAndMakeVisible(stopButton);
    addAndMakeVisible(muteButton);
    addAndMakeVisible(soloButton);
    addAndMakeVisible(keepButton);
    addAndMakeVisible(favoriteButton);
}

void TakeLaneItem::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    
    // Background
    juce::Colour bgColour;
    if (playing)
        bgColour = AppColours::success.withAlpha(selected ? 0.28f : 0.18f);
    else if (selected)
        bgColour = AppColours::primary.withAlpha(0.22f);
    else if (hovered)
        bgColour = AppColours::surfaceAlt.brighter(0.08f);
    else
        bgColour = AppColours::surfaceAlt;
    
    g.setColour(bgColour);
    g.fillRoundedRectangle(bounds.reduced(1.0f), Layout::borderRadiusSM);

    g.setColour(selected ? AppColours::primary.withAlpha(0.65f) : AppColours::border);
    g.drawRoundedRectangle(bounds.reduced(1.0f), Layout::borderRadiusSM, 1.0f);
    
    // Selection indicator bar
    if (selected)
    {
        g.setColour(AppColours::primary);
        g.fillRoundedRectangle(bounds.withWidth(4.0f).reduced(0.0f, 3.0f), 2.0f);
    }

    // Dynamic middle content region between left Play/Stop and right M/S/K/F buttons
    auto contentArea = getLocalBounds().withTrimmedLeft(102).withTrimmedRight(120);

    // Keep/Favorite mini pills on right edge of content area
    if (kept || favorite)
    {
        auto indicatorArea = contentArea.removeFromRight(42).reduced(0, 6);
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        if (kept)
        {
            g.setColour(AppColours::success);
            g.drawText("K", indicatorArea.removeFromLeft(18), juce::Justification::centred);
        }
        if (favorite)
        {
            g.setColour(AppColours::warning);
            g.drawText("F", indicatorArea.removeFromLeft(18), juce::Justification::centred);
        }
    }
    
    // Take ID
    const int idWidth = juce::jmin(140, juce::jmax(80, contentArea.getWidth() / 2));
    auto idArea = contentArea.removeFromLeft(idWidth);
    g.setColour(muted ? AppColours::textDisabled : AppColours::textPrimary);
    g.setFont(juce::Font(13.0f, juce::Font::bold));
    g.drawFittedText(takeLane.takeId, idArea, juce::Justification::centredLeft, 1);

    contentArea.removeFromLeft(6);
    
    // Variation type badge
    if (contentArea.getWidth() >= 68)
    {
        auto badgeArea = contentArea.removeFromLeft(72);
        auto badgeBounds = badgeArea.withSizeKeepingCentre(68, 20).toFloat();
        juce::Colour badgeColour;
        
        if (takeLane.variationType == "rhythm")
            badgeColour = AppColours::error;
        else if (takeLane.variationType == "pitch")
            badgeColour = AppColours::primary;
        else if (takeLane.variationType == "timing")
            badgeColour = AppColours::success;
        else
            badgeColour = AppColours::accent;
        
        g.setColour(badgeColour.withAlpha(0.25f));
        g.fillRoundedRectangle(badgeBounds, 4.0f);
        g.setColour(badgeColour.withAlpha(0.8f));
        g.drawRoundedRectangle(badgeBounds, 4.0f, 1.0f);
        
        g.setColour(AppColours::textPrimary);
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText(takeLane.variationType, badgeBounds, juce::Justification::centred);

        contentArea.removeFromLeft(8);
    }
    
    // Seed (readable secondary text)
    if (contentArea.getWidth() >= 60)
    {
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(11.5f));
        g.drawFittedText("seed: " + juce::String(takeLane.seed), contentArea, juce::Justification::centredLeft, 1);
    }
}

void TakeLaneItem::resized()
{
    auto bounds = getLocalBounds().reduced(6, 4);

    auto left = bounds.removeFromLeft(92);
    playButton.setBounds(left.removeFromLeft(44).reduced(2));
    stopButton.setBounds(left.removeFromLeft(44).reduced(2));

    auto right = bounds.removeFromRight(110);
    favoriteButton.setBounds(right.removeFromRight(24).reduced(2));
    keepButton.setBounds(right.removeFromRight(24).reduced(2));
    soloButton.setBounds(right.removeFromRight(24).reduced(2));
    muteButton.setBounds(right.removeFromRight(24).reduced(2));
}

void TakeLaneItem::mouseDown(const juce::MouseEvent& e)
{
    if (!selected && onSelected)
        onSelected(takeLane.takeId, takeLane.midiPath);
}

void TakeLaneItem::mouseEnter(const juce::MouseEvent& e)
{
    hovered = true;
    repaint();
}

void TakeLaneItem::mouseExit(const juce::MouseEvent& e)
{
    hovered = false;
    repaint();
}

void TakeLaneItem::setSelected(bool shouldBeSelected)
{
    if (selected != shouldBeSelected)
    {
        selected = shouldBeSelected;
        repaint();
    }
}

void TakeLaneItem::setPlaying(bool shouldBePlaying)
{
    if (playing != shouldBePlaying)
    {
        playing = shouldBePlaying;
        repaint();
    }
}

void TakeLaneItem::setMuted(bool shouldBeMuted)
{
    muted = shouldBeMuted;
    muteButton.setToggleState(muted, juce::dontSendNotification);
    repaint();
}

void TakeLaneItem::setSolo(bool shouldBeSolo)
{
    solo = shouldBeSolo;
    soloButton.setToggleState(solo, juce::dontSendNotification);
    repaint();
}

void TakeLaneItem::setKept(bool shouldBeKept)
{
    kept = shouldBeKept;
    keepButton.setToggleState(kept, juce::dontSendNotification);
    repaint();
}

void TakeLaneItem::setFavorite(bool shouldBeFavorite)
{
    favorite = shouldBeFavorite;
    favoriteButton.setToggleState(favorite, juce::dontSendNotification);
    repaint();
}

//==============================================================================
// TrackTakeLaneContainer
//==============================================================================

TrackTakeLaneContainer::TrackTakeLaneContainer(const juce::String& name)
    : trackName(name)
{
    headerLabel.setText(trackName.toUpperCase(), juce::dontSendNotification);
    headerLabel.setFont(juce::Font(13.0f, juce::Font::bold));
    headerLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(headerLabel);
}

int TrackTakeLaneContainer::getPreferredHeight() const
{
    const int numTakes = takeItems.size();
    const int takesHeight = numTakes > 0 ? (takeItemSpacing + numTakes * (takeItemHeight + takeItemSpacing)) : 0;
    return headerHeight + takesHeight + Layout::paddingSM;
}

void TrackTakeLaneContainer::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    
    // Container background
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds, Layout::borderRadiusMD);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(bounds.reduced(0.5f), Layout::borderRadiusMD, 1.0f);
    
    // Header separator
    g.setColour(AppColours::border.brighter(0.15f));
    g.fillRect(Layout::paddingMD, headerHeight - 1, getWidth() - Layout::paddingMD * 2, 1);
}

void TrackTakeLaneContainer::resized()
{
    auto bounds = getLocalBounds();
    
    headerLabel.setBounds(bounds.removeFromTop(headerHeight).reduced(Layout::paddingMD, 0));
    
    // Layout take items
    int y = headerHeight + takeItemSpacing;
    for (auto* item : takeItems)
    {
        item->setBounds(Layout::paddingSM, y, bounds.getWidth() - Layout::paddingSM * 2, takeItemHeight);
        y += takeItemHeight + takeItemSpacing;
    }
}

void TrackTakeLaneContainer::setTakes(const std::vector<TakeLane>& takes)
{
    takeItems.clear();
    selectedTakeId.clear();
    playingTakeId.clear();
    
    for (const auto& take : takes)
    {
        auto* item = new TakeLaneItem(take);
        item->onSelected = [this](const juce::String& takeId, const juce::String& midiPath)
        {
            handleTakeSelected(takeId, midiPath);
        };
        item->onPlayClicked = [this](const juce::String& takeId, const juce::String& midiPath)
        {
            handlePlayRequested(takeId, midiPath);
        };
        item->onStopClicked = [this]()
        {
            handleStopRequested();
        };
        auto updateAlpha = [this]()
        {
            bool anySolo = false;
            for (auto* i : takeItems)
                anySolo = anySolo || i->isSolo();

            for (auto* i : takeItems)
            {
                float a = 1.0f;
                if (i->isMuted())
                    a = 0.50f;
                if (anySolo && !i->isSolo())
                    a = 0.35f;
                i->setAlpha(a);
            }
        };

        item->onSoloToggled = [updateAlpha](const juce::String&, bool)
        {
            updateAlpha();
        };
        item->onMuteToggled = [updateAlpha](const juce::String&, bool)
        {
            updateAlpha();
        };
        takeItems.add(item);
        addAndMakeVisible(item);
    }
    
    // Select first take by default
    if (!takeItems.isEmpty())
    {
        takeItems[0]->setSelected(true);
        selectedTakeId = takeItems[0]->getTakeLane().takeId;
    }
    
    resized();
}

void TrackTakeLaneContainer::clearTakes()
{
    takeItems.clear();
    selectedTakeId.clear();
    resized();
}

void TrackTakeLaneContainer::selectTake(const juce::String& takeId)
{
    for (auto* item : takeItems)
    {
        bool shouldSelect = (item->getTakeLane().takeId == takeId);
        item->setSelected(shouldSelect);
    }
    selectedTakeId = takeId;
}

void TrackTakeLaneContainer::handlePlayRequested(const juce::String& takeId, const juce::String& midiPath)
{
    playingTakeId = takeId;
    for (auto* item : takeItems)
        item->setPlaying(item->getTakeLane().takeId == takeId);

    if (onPlayRequested)
        onPlayRequested(trackName, takeId, midiPath);
}

void TrackTakeLaneContainer::handleStopRequested()
{
    playingTakeId.clear();
    for (auto* item : takeItems)
        item->setPlaying(false);

    if (onStopRequested)
        onStopRequested(trackName);
}

void TrackTakeLaneContainer::handleTakeSelected(const juce::String& takeId, const juce::String& midiPath)
{
    selectTake(takeId);
    
    if (onTakeSelected)
    onTakeSelected(trackName, takeId, midiPath);
}

//==============================================================================
// TakeLanePanel
//==============================================================================

TakeLanePanel::TakeLanePanel()
{
    titleLabel.setText("Take Lanes", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(18.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(titleLabel);

    helperLabel.setText("Render sends the current selected-takes comp arrangement only. Commit/Revert affect local comp state only.",
                        juce::dontSendNotification);
    helperLabel.setFont(juce::Font(12.0f));
    helperLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    helperLabel.setJustificationType(juce::Justification::centredLeft);
    helperLabel.setTooltip("Render Current Comp requests a backend render of the current selected-takes arrangement only. Commit/Revert only affect local comp state in the app.");
    addAndMakeVisible(helperLabel);

    statusLabel.setFont(juce::Font(12.0f, juce::Font::bold));
    statusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    statusLabel.setJustificationType(juce::Justification::centredLeft);
    statusLabel.setText("Select takes per track to build the local comp.", juce::dontSendNotification);
    statusLabel.setTooltip("Select takes per track to build the local comp.");
    addAndMakeVisible(statusLabel);
    
    renderButton.setColour(juce::TextButton::buttonColourId, AppColours::success);
    renderButton.setTooltip("Render the current selected-takes comp arrangement through the existing backend contract. This is not arbitrary row export.");
    renderButton.onClick = [this]() { handleRenderClicked(); };
    addAndMakeVisible(renderButton);

    commitButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    commitButton.setTooltip("Commit the current local comp state in the app. This does not publish or export audio.");
    commitButton.onClick = [this]() { handleCommitClicked(); };
    addAndMakeVisible(commitButton);

    revertButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    revertButton.setTooltip("Revert the local comp state back to the pre-selection notes. This does not undo a backend render/export.");
    revertButton.onClick = [this]() { handleRevertClicked(); };
    addAndMakeVisible(revertButton);
    
    emptyLabel.setText("Generate music with multiple takes to see options here.\nThis panel builds a local comp; Render Current Comp sends only that arrangement.",
                       juce::dontSendNotification);
    emptyLabel.setFont(juce::Font(13.5f));
    emptyLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    emptyLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(emptyLabel);
    
    viewport.setViewedComponent(&containerHolder, false);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);
}

TakeLanePanel::~TakeLanePanel()
{
}

void TakeLanePanel::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Header surface & divider
    g.setColour(AppColours::surface);
    g.fillRect(0, 0, getWidth(), 78);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(78, 0.0f, (float)getWidth());
}

void TakeLanePanel::resized()
{
    auto bounds = getLocalBounds();
    
    // Header
    auto headerBounds = bounds.removeFromTop(78).reduced(Layout::paddingMD, Layout::paddingSM);
    auto buttonRow = headerBounds.removeFromTop(30);
    titleLabel.setBounds(buttonRow.removeFromLeft(180));
    renderButton.setBounds(buttonRow.removeFromRight(180).reduced(0, 1));
    buttonRow.removeFromRight(Layout::paddingSM);
    revertButton.setBounds(buttonRow.removeFromRight(140).reduced(0, 1));
    buttonRow.removeFromRight(Layout::paddingSM);
    commitButton.setBounds(buttonRow.removeFromRight(140).reduced(0, 1));

    headerBounds.removeFromTop(4);
    helperLabel.setBounds(headerBounds.removeFromTop(16));
    statusLabel.setBounds(headerBounds.removeFromTop(16));
    
    // Main content area
    bounds.reduce(Layout::paddingMD, Layout::paddingSM);
    
    if (trackContainers.isEmpty())
    {
        emptyLabel.setVisible(true);
        viewport.setVisible(false);
        emptyLabel.setBounds(bounds);
    }
    else
    {
        emptyLabel.setVisible(false);
        viewport.setVisible(true);
        viewport.setBounds(bounds);
        updateLayout();
    }
}

void TakeLanePanel::setAvailableTakes(const juce::String& takesJson)
{
    clearAllTakes();
    
    auto json = juce::JSON::parse(takesJson);
    if (!json.isObject())
        return;
    
    auto* obj = json.getDynamicObject();
    if (!obj)
        return;
    
    // Check for "tracks" key (direct response) or root object (tracks as keys)
    auto tracksVar = obj->getProperty("tracks");
    auto* tracksObj = tracksVar.isObject() ? tracksVar.getDynamicObject() : obj;
    
    if (!tracksObj)
        return;
    
    for (const auto& prop : tracksObj->getProperties())
    {
        juce::String trackName = prop.name.toString();
        auto takesArray = prop.value;
        
        if (!takesArray.isArray())
            continue;
        
        std::vector<TakeLane> takes;
        for (int i = 0; i < takesArray.size(); ++i)
        {
            takes.push_back(TakeLane::fromJson(takesArray[i]));
        }
        
        if (!takes.empty())
        {
            auto* container = new TrackTakeLaneContainer(trackName);
            container->setTakes(takes);
            container->onTakeSelected = [this](const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
            {
                handleTrackTakeSelected(track, takeId, midiPath);
            };
            container->onPlayRequested = [this](const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
            {
                handlePlayRequested(track, takeId, midiPath);
            };
            container->onStopRequested = [this](const juce::String& track)
            {
                handleStopRequested(track);
            };
            trackContainers.add(container);
            containerHolder.addAndMakeVisible(container);
        }
    }

    if (trackContainers.isEmpty())
    {
        setStatusMessage("No takes available yet. Generate with Takes > 1 to build a local comp.", AppColours::textSecondary);
    }
    else
    {
        setStatusMessage("Takes ready. Select one take per track to update the local comp.", AppColours::textSecondary);
    }
    
    resized();
}

void TakeLanePanel::clearAllTakes()
{
    trackContainers.clear();
    setStatusMessage("Select takes per track to build the local comp.", AppColours::textSecondary);
    resized();
}

void TakeLanePanel::confirmTakeSelection(const juce::String& track, const juce::String& takeId)
{
    for (auto* container : trackContainers)
    {
        if (container->getTrackName() == track)
        {
            container->selectTake(takeId);
            break;
        }
    }

    setStatusMessage("Current comp selection confirmed: " + track + " / " + takeId, AppColours::success);
}

void TakeLanePanel::setStatusMessage(const juce::String& text, juce::Colour colour)
{
    statusLabel.setText(text, juce::dontSendNotification);
    statusLabel.setColour(juce::Label::textColourId, colour);
    statusLabel.setTooltip(text);
}

void TakeLanePanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void TakeLanePanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

void TakeLanePanel::handleTrackTakeSelected(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    setStatusMessage("Selected " + takeId + " for " + track + " in the local comp.", AppColours::primary);

    listeners.call([track, takeId, midiPath](Listener& l)
    {
        l.takeSelected(track, takeId, midiPath);
    });
}

void TakeLanePanel::handlePlayRequested(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    listeners.call([track, takeId, midiPath](Listener& l)
    {
        l.takePlayRequested(track, takeId, midiPath);
    });
}

void TakeLanePanel::handleStopRequested(const juce::String& track)
{
    listeners.call([track](Listener& l)
    {
        l.takeStopRequested(track);
    });
}

void TakeLanePanel::handleRenderClicked()
{
    setStatusMessage("Queued render of the current comp arrangement...", AppColours::warning);

    listeners.call([](Listener& l)
    {
        l.renderTakesRequested();
    });
}

void TakeLanePanel::handleCommitClicked()
{
    setStatusMessage("Committed the current local comp state.", AppColours::success);

    listeners.call([](Listener& l)
    {
        l.commitCompRequested();
    });
}

void TakeLanePanel::handleRevertClicked()
{
    setStatusMessage("Reverting to the previous local comp state...", AppColours::warning);

    listeners.call([](Listener& l)
    {
        l.revertCompRequested();
    });
}

void TakeLanePanel::updateLayout()
{
    int totalHeight = 0;
    for (auto* container : trackContainers)
        totalHeight += container->getPreferredHeight() + Layout::paddingMD;

    containerHolder.setBounds(0, 0, juce::jmax(0, viewport.getWidth() - 12), totalHeight);

    int y = 0;
    for (auto* container : trackContainers)
    {
        const int h = container->getPreferredHeight();
        container->setBounds(0, y, containerHolder.getWidth(), h);
        y += h + Layout::paddingMD;
    }
}
