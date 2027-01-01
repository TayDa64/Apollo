/*
  ==============================================================================

    ExpansionBrowserPanel.cpp

    Implementation of the unified Instrument Catalog & Expansion browser UI.

  ==============================================================================
*/

#include "ExpansionBrowserPanel.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include "Theme/ThemeManager.h"
#include <map>

namespace
{
constexpr const char* kAllPacksId = "__all__";
constexpr const char* kPackIdPrefix = "pack:";
} // namespace

//==============================================================================
// ExpansionCard
//==============================================================================

ExpansionCard::ExpansionCard(const ExpansionInfo& info)
    : expansionInfo(info)
{
    enableToggle.setButtonText("");
    enableToggle.setToggleState(info.enabled, juce::dontSendNotification);
    enableToggle.onClick = [this] {
        bool newEnabled = enableToggle.getToggleState();
        expansionInfo.enabled = newEnabled;
        if (listener)
            listener->expansionEnableToggled(this, newEnabled);
        repaint();
    };

    // Hide enable toggle on virtual "All Packs" or built-in "Apollo Analog" cards
    const bool isVirtualCard = (info.id == kAllPacksId || info.id == juce::String(kPackIdPrefix) + "Apollo Analog");
    if (!isVirtualCard)
        addAndMakeVisible(enableToggle);
}

void ExpansionCard::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().reduced(2);

    // Background
    juce::Colour bgColour = ThemeManager::getCurrentScheme().windowBackground;
    if (selected)
        bgColour = ThemeManager::getCurrentScheme().accent.withAlpha(0.3f);
    else if (hovered)
        bgColour = bgColour.brighter(0.1f);

    g.setColour(bgColour);
    g.fillRoundedRectangle(bounds.toFloat(), 6.0f);

    // Border
    g.setColour(selected ? ThemeManager::getCurrentScheme().accent
                        : ThemeManager::getCurrentScheme().outline);
    g.drawRoundedRectangle(bounds.toFloat(), 6.0f, selected ? 2.0f : 1.0f);

    // Content
    auto contentBounds = bounds.reduced(8);

    // Name
    g.setColour(ThemeManager::getCurrentScheme().text);
    g.setFont(juce::Font(14.0f).boldened());
    g.drawText(expansionInfo.name,
               contentBounds.removeFromTop(20),
               juce::Justification::centredLeft);

    // Instrument count
    g.setFont(juce::Font(11.0f));
    g.setColour(ThemeManager::getCurrentScheme().textSecondary);
    g.drawText(juce::String(expansionInfo.instrumentCount) + " instruments",
               contentBounds.removeFromTop(16),
               juce::Justification::centredLeft);

    // Target genres / metadata
    if (!expansionInfo.targetGenres.isEmpty())
    {
        auto genreText = expansionInfo.targetGenres.joinIntoString(", ");
        g.setColour(ThemeManager::getCurrentScheme().accent);
        g.setFont(juce::Font(10.0f));
        g.drawText(genreText,
                   contentBounds.removeFromTop(14),
                   juce::Justification::centredLeft);
    }

    // Enabled indicator
    if (!expansionInfo.enabled)
    {
        g.setColour(juce::Colours::red.withAlpha(0.5f));
        g.setFont(juce::Font(10.0f));
        g.drawText("(Disabled)", bounds, juce::Justification::topRight);
    }
}

void ExpansionCard::resized()
{
    auto bounds = getLocalBounds().reduced(8);
    enableToggle.setBounds(bounds.removeFromRight(24).removeFromTop(24));
}

void ExpansionCard::mouseEnter(const juce::MouseEvent&)
{
    hovered = true;
    repaint();
}

void ExpansionCard::mouseExit(const juce::MouseEvent&)
{
    hovered = false;
    repaint();
}

void ExpansionCard::mouseDown(const juce::MouseEvent&)
{
    if (listener)
        listener->expansionCardClicked(this);
}

void ExpansionCard::setSelected(bool sel)
{
    selected = sel;
    repaint();
}

void ExpansionCard::setEnabled(bool enabled)
{
    expansionInfo.enabled = enabled;
    enableToggle.setToggleState(enabled, juce::dontSendNotification);
    repaint();
}

//==============================================================================
// ExpansionListComponent
//==============================================================================

ExpansionListComponent::ExpansionListComponent()
{
    viewport.setViewedComponent(&contentComponent, false);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);
}

ExpansionListComponent::~ExpansionListComponent()
{
    clearExpansions();
}

void ExpansionListComponent::paint(juce::Graphics& g)
{
    g.fillAll(ThemeManager::getCurrentScheme().windowBackground);
}

void ExpansionListComponent::paintOverChildren(juce::Graphics& g)
{
    if (!cards.isEmpty())
        return;

    auto bounds = getLocalBounds().reduced(16);
    g.setColour(ThemeManager::getCurrentScheme().textSecondary);
    g.setFont(juce::Font(12.0f));
    g.drawFittedText(emptyStateMessage, bounds, juce::Justification::centred, 4);
}

void ExpansionListComponent::resized()
{
    viewport.setBounds(getLocalBounds());
    updateLayout();
}

void ExpansionListComponent::setExpansions(const juce::Array<ExpansionInfo>& expansions)
{
    clearExpansions();

    for (const auto& exp : expansions)
    {
        auto* card = cards.add(new ExpansionCard(exp));
        card->setListener(this);
        contentComponent.addAndMakeVisible(card);
    }

    updateLayout();
}

void ExpansionListComponent::clearExpansions()
{
    selectedCard = nullptr;
    cards.clear();
    repaint();
}

void ExpansionListComponent::setEmptyStateMessage(const juce::String& message)
{
    emptyStateMessage = message;
    repaint();
}

void ExpansionListComponent::selectExpansionById(const juce::String& expansionId)
{
    clearSelection();
    for (auto* card : cards)
    {
        if (card->getInfo().id == expansionId)
        {
            selectedCard = card;
            selectedCard->setSelected(true);
            return;
        }
    }
}

const ExpansionInfo* ExpansionListComponent::getSelectedExpansion() const
{
    if (selectedCard)
        return &selectedCard->getInfo();
    return nullptr;
}

void ExpansionListComponent::clearSelection()
{
    if (selectedCard)
    {
        selectedCard->setSelected(false);
        selectedCard = nullptr;
    }
}

void ExpansionListComponent::expansionCardClicked(ExpansionCard* card)
{
    if (selectedCard == card)
        return;

    clearSelection();

    selectedCard = card;
    selectedCard->setSelected(true);

    listeners.call(&Listener::expansionSelected, card->getInfo());
}

void ExpansionListComponent::expansionEnableToggled(ExpansionCard* card, bool enabled)
{
    listeners.call(&Listener::expansionEnableChanged, card->getInfo().id, enabled);
}

void ExpansionListComponent::updateLayout()
{
    const int cardHeight = 76;
    const int padding = 4;

    int y = padding;
    int width = juce::jmax(80, viewport.getWidth() - viewport.getScrollBarThickness() - padding * 2);

    for (auto* card : cards)
    {
        card->setBounds(padding, y, width, cardHeight);
        y += cardHeight + padding;
    }

    contentComponent.setSize(viewport.getWidth(), y + padding);
}

//==============================================================================
// ExpansionInstrumentList
//==============================================================================

ExpansionInstrumentList::ExpansionInstrumentList()
    : table("InstrumentTable", this)
{
    // Setup columns (Role/Family -> Pack -> Clean Name visibility)
    table.getHeader().addColumn("Name", 1, 210, 110, 380);
    table.getHeader().addColumn("Family", 2, 84, 60, 130);
    table.getHeader().addColumn("Pack", 3, 130, 80, 220);
    table.getHeader().addColumn("Role / Tags", 4, 170, 90, 340);

    table.setMultipleSelectionEnabled(false);
    table.setRowHeight(24);
    table.setColour(juce::ListBox::backgroundColourId, ThemeManager::getCurrentScheme().windowBackground);

    addAndMakeVisible(table);
}

ExpansionInstrumentList::~ExpansionInstrumentList() = default;

void ExpansionInstrumentList::paint(juce::Graphics& g)
{
    g.fillAll(ThemeManager::getCurrentScheme().windowBackground);
}

void ExpansionInstrumentList::paintOverChildren(juce::Graphics& g)
{
    if (!filteredInstruments.isEmpty())
        return;

    auto bounds = getLocalBounds().reduced(18);
    g.setColour(ThemeManager::getCurrentScheme().textSecondary);
    g.setFont(juce::Font(12.0f));
    g.drawFittedText(emptyStateMessage, bounds, juce::Justification::centred, 4);
}

void ExpansionInstrumentList::resized()
{
    table.setBounds(getLocalBounds());
}

void ExpansionInstrumentList::setInstruments(const juce::Array<ExpansionInstrumentInfo>& instruments)
{
    allInstruments = instruments;
    applyFilter();
}

void ExpansionInstrumentList::clearInstruments()
{
    allInstruments.clear();
    filteredInstruments.clear();
    table.updateContent();
    repaint();
}

void ExpansionInstrumentList::setFilter(const juce::String& filter)
{
    filterText = filter;
    applyFilter();
}

void ExpansionInstrumentList::setFamilyFilter(const juce::String& family)
{
    familyFilter = family.isEmpty() ? juce::String("All") : family;
    applyFilter();
}

void ExpansionInstrumentList::setEmptyStateMessage(const juce::String& message)
{
    emptyStateMessage = message;
    repaint();
}

const ExpansionInstrumentInfo* ExpansionInstrumentList::getSelectedInstrument() const
{
    const int selectedRow = table.getSelectedRow();
    if (selectedRow >= 0 && selectedRow < filteredInstruments.size())
        return &filteredInstruments.getReference(selectedRow);
    return nullptr;
}

void ExpansionInstrumentList::applyFilter()
{
    filteredInstruments.clear();

    const bool filterAll = familyFilter.isEmpty() || familyFilter.equalsIgnoreCase("All");
    const bool filterHybrid = familyFilter.equalsIgnoreCase("Hybrid");
    const bool filterAnalog = familyFilter.equalsIgnoreCase("Analog");
    const bool filterVst3 = familyFilter.equalsIgnoreCase("VST3");
    const juce::String familyLower = familyFilter.toLowerCase();
    const juce::String filterLower = filterText.trim().toLowerCase();

    for (const auto& inst : allInstruments)
    {
        if (filterHybrid)
        {
            if (inst.sourceType != "apollo_inst" && !mmg::HybridInstrumentPatch::isHybridInstrumentId(inst.id))
                continue;
        }
        else if (filterAnalog)
        {
            if (inst.sourceType != "apollo_analog" && !inst.expansion.equalsIgnoreCase("Apollo Analog"))
                continue;
        }
        else if (filterVst3)
        {
            if (inst.sourceType != "vst3" && !inst.id.startsWithIgnoreCase("vst3:"))
                continue;
        }
        else if (!filterAll)
        {
            const juce::String catLower = inst.category.toLowerCase();
            bool familyMatch = (catLower == familyLower);
            if (!familyMatch && familyLower == "lead" && (catLower == "synth" || catLower == "leads"))
                familyMatch = true;
            if (!familyMatch && familyLower == "drums" && (catLower == "drumkits" || catLower == "drum"))
                familyMatch = true;
            if (!familyMatch)
                continue;
        }

        if (filterLower.isNotEmpty())
        {
            const juce::String haystack = (inst.name + " "
                                           + inst.category + " "
                                           + inst.expansion + " "
                                           + inst.role + " "
                                           + inst.pinnedRole + " "
                                           + inst.tags.joinIntoString(" ")).toLowerCase();
            if (!haystack.contains(filterLower))
                continue;
        }

        filteredInstruments.add(inst);
    }

    if (allInstruments.isEmpty() && filterLower.isEmpty())
        emptyStateMessage = "Select a pack or import a folder to browse instruments.";
    else if (filteredInstruments.isEmpty() && (filterLower.isNotEmpty() || !filterAll))
        emptyStateMessage = "No instruments match the current family filter and search query.";

    table.updateContent();
    table.repaint();
    repaint();
}

int ExpansionInstrumentList::getNumRows()
{
    return filteredInstruments.size();
}

void ExpansionInstrumentList::paintRowBackground(juce::Graphics& g, int rowNumber,
                                                  int width, int height, bool rowIsSelected)
{
    juce::ignoreUnused(width, height);
    auto colour = ThemeManager::getCurrentScheme().windowBackground;
    if (rowIsSelected)
        colour = ThemeManager::getCurrentScheme().accent.withAlpha(0.3f);
    else if (rowNumber % 2)
        colour = colour.brighter(0.03f);

    g.fillAll(colour);
}

void ExpansionInstrumentList::paintCell(juce::Graphics& g, int rowNumber, int columnId,
                                         int width, int height, bool rowIsSelected)
{
    if (rowNumber >= filteredInstruments.size())
        return;

    const auto& inst = filteredInstruments[rowNumber];

    juce::Colour textColour = rowIsSelected ? ThemeManager::getCurrentScheme().text
                                            : ThemeManager::getCurrentScheme().textSecondary;
    if (columnId == 1 && (inst.favorite || inst.pinnedRole.isNotEmpty()))
        textColour = AppColours::mpcAmber;
    else if (columnId == 3 && inst.sourceType == "apollo_analog")
        textColour = AppColours::mpcAccent;
    else if (columnId == 3 && inst.sourceType == "vst3")
        textColour = AppColours::primaryLight;

    g.setColour(textColour);
    g.setFont(juce::Font(12.0f));

    juce::String text;
    switch (columnId)
    {
        case 1:
        {
            if (inst.favorite)
                text += "[*] ";
            text += inst.name;
            if (inst.pinnedRole.isNotEmpty())
                text += " [PIN:" + inst.pinnedRole + "]";
            break;
        }
        case 2:
            text = inst.category;
            break;
        case 3:
            text = inst.expansion;
            break;
        case 4:
        {
            const juce::String tagStr = inst.tags.joinIntoString(", ");
            if (inst.role.isNotEmpty() && tagStr.isNotEmpty())
                text = inst.role + " | " + tagStr;
            else if (inst.role.isNotEmpty())
                text = inst.role;
            else
                text = tagStr;
            break;
        }
        default:
            break;
    }

    g.drawText(text, 4, 0, width - 8, height, juce::Justification::centredLeft, true);
}

void ExpansionInstrumentList::selectedRowsChanged(int lastRowSelected)
{
    if (lastRowSelected >= 0 && lastRowSelected < filteredInstruments.size())
    {
        listeners.call(&Listener::instrumentSelected, filteredInstruments[lastRowSelected]);
    }
}

void ExpansionInstrumentList::cellClicked(int rowNumber, int columnId, const juce::MouseEvent& event)
{
    juce::ignoreUnused(columnId);
    if (rowNumber < 0 || rowNumber >= filteredInstruments.size())
        return;

    table.selectRow(rowNumber);

    if (event.mods.isPopupMenu())
    {
        listeners.call(&Listener::instrumentContextMenuRequested, filteredInstruments[rowNumber], event);
    }
}

void ExpansionInstrumentList::cellDoubleClicked(int rowNumber, int columnId, const juce::MouseEvent&)
{
    juce::ignoreUnused(columnId);
    if (rowNumber >= 0 && rowNumber < filteredInstruments.size())
    {
        listeners.call(&Listener::instrumentActivated, filteredInstruments[rowNumber]);
    }
}

//==============================================================================
// ResolutionTestPanel
//==============================================================================

ResolutionTestPanel::ResolutionTestPanel()
{
    // Setup UI
    instructionLabel.setText("Diagnostic: Test Backend Semantic Resolution (optional - not required to import)", juce::dontSendNotification);
    instructionLabel.setFont(juce::Font(12.5f, juce::Font::bold));
    instructionLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(instructionLabel);

    instrumentInput.setTextToShowWhenEmpty("Instrument name (e.g. krar, 808, synth bass)...", AppColours::textSecondary);
    instrumentInput.setFont(juce::Font(12.5f));
    addAndMakeVisible(instrumentInput);

    // Add common genres
    genreCombo.addItem("trap", 1);
    genreCombo.addItem("g_funk", 2);
    genreCombo.addItem("rnb", 3);
    genreCombo.addItem("lofi", 4);
    genreCombo.addItem("eskista", 5);
    genreCombo.addItem("boom_bap", 6);
    genreCombo.addItem("house", 7);
    genreCombo.addItem("drill", 8);
    genreCombo.addItem("ethio_jazz", 9);
    genreCombo.setSelectedId(1, juce::dontSendNotification);
    addAndMakeVisible(genreCombo);

    testButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    testButton.onClick = [this] { onTestClicked(); };
    addAndMakeVisible(testButton);

    // Result labels
    resultNameLabel.setFont(juce::Font(12.5f, juce::Font::bold));
    resultNameLabel.setColour(juce::Label::textColourId, AppColours::primaryLight);
    addAndMakeVisible(resultNameLabel);

    resultMatchLabel.setFont(juce::Font(12.0f));
    resultMatchLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(resultMatchLabel);

    resultPathLabel.setFont(juce::Font(11.5f));
    resultPathLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(resultPathLabel);

    resultNoteLabel.setFont(juce::Font(11.5f));
    resultNoteLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(resultNoteLabel);
}

void ResolutionTestPanel::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();

    // Background
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds.toFloat(), Layout::borderRadiusMD);

    // Border
    g.setColour(AppColours::borderSubtle);
    g.drawRoundedRectangle(bounds.toFloat().reduced(0.5f), Layout::borderRadiusMD, 1.0f);
}

void ResolutionTestPanel::resized()
{
    auto bounds = getLocalBounds().reduced(12, 8);

    // Row 1: Title
    instructionLabel.setBounds(bounds.removeFromTop(20));
    bounds.removeFromTop(6);

    // Row 2: Input controls
    auto inputRow = bounds.removeFromTop(28);
    instrumentInput.setBounds(inputRow.removeFromLeft(240));
    inputRow.removeFromLeft(8);
    genreCombo.setBounds(inputRow.removeFromLeft(130));
    inputRow.removeFromLeft(8);
    testButton.setBounds(inputRow.removeFromLeft(96));

    bounds.removeFromTop(8);

    // Row 3: Results
    resultNameLabel.setBounds(bounds.removeFromTop(18));
    resultMatchLabel.setBounds(bounds.removeFromTop(17));
    resultPathLabel.setBounds(bounds.removeFromTop(16));
    resultNoteLabel.setBounds(bounds.removeFromTop(16));
}

void ResolutionTestPanel::showPending(const juce::String& instrument, const juce::String& genre)
{
    resultNameLabel.setColour(juce::Label::textColourId, ThemeManager::getCurrentScheme().accent);
    resultNameLabel.setText("Resolving \"" + instrument + "\"...", juce::dontSendNotification);
    resultMatchLabel.setText("Checking for a matched or fallback/default expansion result for genre: " + genre,
                             juce::dontSendNotification);
    resultPathLabel.setText("", juce::dontSendNotification);
    resultNoteLabel.setText("", juce::dontSendNotification);
}

void ResolutionTestPanel::showResult(const ResolvedInstrumentInfo& result)
{
    const auto matchType = result.matchType.toLowerCase();
    const bool isFallbackLike = matchType == "default" || matchType.contains("fallback");

    if (result.path.isEmpty())
    {
        resultNameLabel.setColour(juce::Label::textColourId, juce::Colours::orange);
        resultNameLabel.setText("No expansion match found", juce::dontSendNotification);
        resultMatchLabel.setText("No match - manual browse needed", juce::dontSendNotification);
        resultPathLabel.setText("", juce::dontSendNotification);
        resultNoteLabel.setText(result.note.isNotEmpty() ? result.note
                                                         : "Try another search term or browse the expansion/instrument lists manually.",
                                juce::dontSendNotification);
        return;
    }

    resultNameLabel.setColour(juce::Label::textColourId,
                              isFallbackLike ? juce::Colours::orange : ThemeManager::getCurrentScheme().accent);
    resultNameLabel.setText((isFallbackLike ? "Fallback/default suggestion: " : "Matched: ")
                            + result.name + " (" + result.source + ")",
                            juce::dontSendNotification);

    // Format match type with confidence
    juce::String matchStr = isFallbackLike
        ? ("Fallback/default result (" + juce::String(result.confidence * 100, 0) + "%) - manual browse may still be needed")
        : ("Matched via " + result.matchType + " (" + juce::String(result.confidence * 100, 0) + "%)");
    resultMatchLabel.setText(matchStr, juce::dontSendNotification);

    // Truncate path for display
    auto displayPath = result.path;
    if (displayPath.length() > 60)
        displayPath = "..." + displayPath.substring(displayPath.length() - 57);
    resultPathLabel.setText(displayPath, juce::dontSendNotification);

    auto note = result.note;
    if (note.isEmpty() && isFallbackLike)
        note = "Fallback/default result - browse the expansion lists manually if this is not the instrument you wanted.";
    resultNoteLabel.setText(note, juce::dontSendNotification);
}

void ResolutionTestPanel::showFailure(const juce::String& message)
{
    resultNameLabel.setColour(juce::Label::textColourId, juce::Colours::red);
    resultNameLabel.setText("Resolution failed", juce::dontSendNotification);
    resultMatchLabel.setText("No match result returned", juce::dontSendNotification);
    resultPathLabel.setText("", juce::dontSendNotification);
    resultNoteLabel.setText(message, juce::dontSendNotification);
}

void ResolutionTestPanel::clear()
{
    resultNameLabel.setText("", juce::dontSendNotification);
    resultMatchLabel.setText("", juce::dontSendNotification);
    resultPathLabel.setText("", juce::dontSendNotification);
    resultNoteLabel.setText("", juce::dontSendNotification);
}

void ResolutionTestPanel::onTestClicked()
{
    auto instrument = instrumentInput.getText().trim();
    if (instrument.isEmpty())
    {
        showFailure("Enter an instrument name to test resolution. Fallback/default suggestions are shown only after a real query.");
        return;
    }

    auto genre = genreCombo.getText();

    if (listener)
        listener->resolveRequested(instrument, genre);
}

//==============================================================================
// ExpansionBrowserPanel
//==============================================================================

namespace
{
std::function<void(const juce::String& initialPatchId)>& getDefaultInstrumentDesignerHandler()
{
    static std::function<void(const juce::String& initialPatchId)> handler;
    return handler;
}
} // namespace

void ExpansionBrowserPanel::setDefaultInstrumentDesignerHandler(
    std::function<void(const juce::String& initialPatchId)> handler)
{
    getDefaultInstrumentDesignerHandler() = std::move(handler);
}

ExpansionBrowserPanel::ExpansionBrowserPanel()
{
    // Window header
    headerTitleLabel.setFont(juce::Font(18.0f, juce::Font::bold));
    headerTitleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    headerTitleLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(headerTitleLabel);

    headerSubtitleLabel.setFont(juce::Font(12.0f));
    headerSubtitleLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    headerSubtitleLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(headerSubtitleLabel);

    // Toolbar buttons
    importButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    importButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    importButton.onClick = [this] { onImportClicked(); };
    addAndMakeVisible(importButton);

    scanButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    scanButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    scanButton.onClick = [this] { onScanClicked(); };
    addAndMakeVisible(scanButton);

    scanVst3Button.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.withAlpha(0.28f));
    scanVst3Button.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
    scanVst3Button.setTooltip("Scan installed native VST3 instrument plugins (crash-safe background scan)");
    scanVst3Button.onClick = [this] { onScanVst3Clicked(); };
    addAndMakeVisible(scanVst3Button);

    designInstrumentButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    designInstrumentButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF5AD2C5));
    designInstrumentButton.setTooltip("Open Grand Instrument Designer to create or edit a custom .apollo_inst hybrid instrument");
    designInstrumentButton.onClick = [this]()
    {
        juce::String initialId;
        if (const auto* sel = instrumentList.getSelectedInstrument())
        {
            if (mmg::HybridInstrumentPatch::isHybridInstrumentId(sel->id) || sel->sourceType == "apollo_inst")
                initialId = sel->id;
        }
        if (onOpenInstrumentDesignerRequested)
            onOpenInstrumentDesignerRequested(initialId);
        else if (auto& defaultHandler = getDefaultInstrumentDesignerHandler())
            defaultHandler(initialId);
        listeners.call(&Listener::openInstrumentDesignerRequested, initialId);
    };
    addAndMakeVisible(designInstrumentButton);

    refreshButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    refreshButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    refreshButton.onClick = [this] { onRefreshClicked(); };
    addAndMakeVisible(refreshButton);

    // Hybrid import toggle: Zero-Copy by default
    copyIntoLibraryToggle.setToggleState(false, juce::dontSendNotification);
    copyIntoLibraryToggle.setColour(juce::ToggleButton::textColourId, AppColours::textSecondary);
    copyIntoLibraryToggle.setTooltip(
        "When checked, imported folders are copied into ~/.apollo/library before indexing. "
        "Leave unchecked for instant zero-copy indexing.");
    addAndMakeVisible(copyIntoLibraryToggle);

    // Search
    searchLabel.setFont(juce::Font(12.5f));
    searchLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    searchLabel.attachToComponent(&searchBox, true);
    searchBox.setFont(juce::Font(12.5f));
    searchBox.setTextToShowWhenEmpty("Search instruments, roles, tags...", AppColours::textSecondary);
    searchBox.onTextChange = [this] { onSearchChanged(); };
    addAndMakeVisible(searchBox);

    // Family filter pills
    for (const auto& familyName : familyFilterNames)
    {
        auto* pill = familyFilterButtons.add(new juce::TextButton(familyName));
        pill->onClick = [this, familyName] { setActiveFamilyFilter(familyName); };
        addAndMakeVisible(pill);
    }
    updateFamilyPillAppearance();

    // Compact action buttons for selected catalog item
    favoriteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    favoriteButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    favoriteButton.setTooltip("Toggle favorite on the selected instrument");
    favoriteButton.onClick = [this] {
        if (const auto* sel = instrumentList.getSelectedInstrument())
            toggleFavoriteForItem(sel->id);
    };
    addAndMakeVisible(favoriteButton);

    pinDefaultButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    pinDefaultButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    pinDefaultButton.setTooltip("Pin or unpin the selected instrument as default for its role");
    pinDefaultButton.onClick = [this] {
        if (const auto* sel = instrumentList.getSelectedInstrument())
        {
            if (sel->pinnedRole.isNotEmpty())
            {
                pinItemForRole(sel->id, {});
            }
            else
            {
                const juce::String defaultRole = sel->role.isNotEmpty()
                    ? sel->role.toLowerCase()
                    : sel->category.toLowerCase();
                pinItemForRole(sel->id, defaultRole);
            }
        }
    };
    addAndMakeVisible(pinDefaultButton);

    retagButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    retagButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    retagButton.setTooltip("Re-tag the selected instrument family (persists across rescans)");
    retagButton.onClick = [this] {
        if (const auto* sel = instrumentList.getSelectedInstrument())
            showRetagMenuForItem(sel->id);
    };
    addAndMakeVisible(retagButton);
    updateCatalogActionButtons();

    statusLabel.setFont(juce::Font(12.0f));
    statusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    statusLabel.setJustificationType(juce::Justification::centredLeft);
    statusLabel.setTooltip(statusLabel.getText());
    addAndMakeVisible(statusLabel);

    // Lists
    expansionList.addListener(this);
    addAndMakeVisible(expansionList);

    instrumentList.addListener(this);
    addAndMakeVisible(instrumentList);

    // Resolution panel
    resolutionPanel.setListener(this);
    addAndMakeVisible(resolutionPanel);
}

ExpansionBrowserPanel::~ExpansionBrowserPanel()
{
    expansionList.removeListener(this);
    instrumentList.removeListener(this);
}

void ExpansionBrowserPanel::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Header bar background
    auto headerBg = getLocalBounds().removeFromTop(56);
    g.setColour(AppColours::surface);
    g.fillRect(headerBg);
    g.setColour(AppColours::borderSubtle);
    g.drawHorizontalLine(55, 0.0f, (float)getWidth());
}

void ExpansionBrowserPanel::resized()
{
    auto bounds = getLocalBounds();

    // Header bar (56px)
    auto headerArea = bounds.removeFromTop(56).reduced(14, 6);
    headerTitleLabel.setBounds(headerArea.removeFromTop(24));
    headerSubtitleLabel.setBounds(headerArea.removeFromTop(18));

    bounds = bounds.reduced(12, 8);

    // Toolbar row 1: Import, Scan Folder, Scan VST3, Refresh, Copy into Apollo Library toggle, Search box
    auto toolbar = bounds.removeFromTop(30);
    importButton.setBounds(toolbar.removeFromLeft(130));
    toolbar.removeFromLeft(6);
    scanButton.setBounds(toolbar.removeFromLeft(100));
    toolbar.removeFromLeft(6);
    scanVst3Button.setBounds(toolbar.removeFromLeft(88));
    toolbar.removeFromLeft(6);
    designInstrumentButton.setBounds(toolbar.removeFromLeft(78));
    toolbar.removeFromLeft(6);
    refreshButton.setBounds(toolbar.removeFromLeft(68));
    toolbar.removeFromLeft(8);

    const int searchWidth = juce::jlimit(160, 240, toolbar.getWidth() / 3);
    auto searchArea = toolbar.removeFromRight(searchWidth);
    searchBox.setBounds(searchArea.withTrimmedLeft(52));

    toolbar.removeFromRight(8);
    copyIntoLibraryToggle.setBounds(toolbar.removeFromLeft(juce::jmin(185, juce::jmax(0, toolbar.getWidth()))));

    bounds.removeFromTop(6);

    // Toolbar row 2: Family filter pills on left, quick item action buttons on right
    auto filterRow = bounds.removeFromTop(26);
    auto actionArea = filterRow.removeFromRight(246);
    retagButton.setBounds(actionArea.removeFromRight(76));
    actionArea.removeFromRight(6);
    pinDefaultButton.setBounds(actionArea.removeFromRight(84));
    actionArea.removeFromRight(6);
    favoriteButton.setBounds(actionArea.removeFromRight(74));
    filterRow.removeFromRight(8);

    const int pillCount = familyFilterButtons.size();
    if (pillCount > 0)
    {
        const int gap = 4;
        const int pillWidth = juce::jlimit(38, 68, (filterRow.getWidth() - gap * (pillCount - 1)) / pillCount);
        for (int i = 0; i < pillCount; ++i)
        {
            familyFilterButtons[i]->setBounds(filterRow.removeFromLeft(pillWidth));
            filterRow.removeFromLeft(gap);
        }
    }

    bounds.removeFromTop(6);
    statusLabel.setBounds(bounds.removeFromTop(20).reduced(2, 0));

    bounds.removeFromTop(6);

    // Resolution diagnostic panel at bottom
    resolutionPanel.setBounds(bounds.removeFromBottom(136));
    bounds.removeFromBottom(8);

    // Split remaining space between expansion/pack list and instrument list
    auto contentBounds = bounds;
    auto leftWidth = juce::jlimit(210, 290, contentBounds.getWidth() / 3);

    expansionList.setBounds(contentBounds.removeFromLeft(leftWidth));
    contentBounds.removeFromLeft(8);
    instrumentList.setBounds(contentBounds);
}

//==============================================================================
// Unified Instrument Catalog (catalog.v1) Integration
//==============================================================================

void ExpansionBrowserPanel::setCatalog(mmg::InstrumentCatalog* catalogPtr)
{
    catalog = catalogPtr;
    if (catalog != nullptr)
    {
        selectedCatalogPackFilter = kAllPacksId;
        refreshFromCatalog();
    }
    updateCatalogActionButtons();
}

void ExpansionBrowserPanel::refreshFromCatalog()
{
    if (catalog == nullptr)
        return;

    const auto& allItems = catalog->getAllItems();
    const auto& allSources = catalog->getSources();

    // Count items per pack name and track packs originating from VST3 plugins
    std::map<juce::String, int> packCounts;
    std::map<juce::String, int> packVst3Counts;
    for (const auto& item : allItems)
    {
        packCounts[item.packName]++;
        if (item.sourceType == "vst3")
            packVst3Counts[item.packName]++;
    }

    // Build pack cards: All Packs -> Apollo Analog -> Imported Packs
    juce::Array<ExpansionInfo> packCards;

    ExpansionInfo allCard;
    allCard.id = kAllPacksId;
    allCard.name = "All Packs";
    allCard.instrumentCount = static_cast<int>(allItems.size());
    allCard.targetGenres.add("Unified Catalog");
    allCard.enabled = true;
    packCards.add(allCard);

    if (packCounts.count("Apollo Analog") > 0)
    {
        ExpansionInfo analogCard;
        analogCard.id = juce::String(kPackIdPrefix) + "Apollo Analog";
        analogCard.name = "Apollo Analog";
        analogCard.instrumentCount = packCounts["Apollo Analog"];
        analogCard.targetGenres.add("Built-in VA Synth");
        analogCard.enabled = true;
        packCards.add(analogCard);
    }

    juce::StringArray seenPacks;
    seenPacks.add("Apollo Analog");

    for (const auto& src : allSources)
    {
        if (seenPacks.contains(src.packName))
            continue;
        seenPacks.add(src.packName);

        ExpansionInfo srcCard;
        srcCard.id = juce::String(kPackIdPrefix) + src.packName;
        srcCard.name = src.packName;
        srcCard.path = src.rootPath;
        srcCard.instrumentCount = packCounts[src.packName];
        srcCard.targetGenres.add(src.copiedToLibrary ? "Apollo Library Copy" : "Zero-Copy Link");
        srcCard.enabled = true;
        packCards.add(srcCard);
    }

    for (const auto& [packName, count] : packCounts)
    {
        if (seenPacks.contains(packName) || packName.isEmpty())
            continue;
        seenPacks.add(packName);

        ExpansionInfo extraCard;
        extraCard.id = juce::String(kPackIdPrefix) + packName;
        extraCard.name = packName;
        extraCard.instrumentCount = count;
        const bool isVst3Pack = (packVst3Counts[packName] == count && count > 0);
        extraCard.targetGenres.add(isVst3Pack ? "Native VST3" : "Indexed Pack");
        extraCard.enabled = true;
        packCards.add(extraCard);
    }

    expansions = packCards;
    expansionList.setEmptyStateMessage("No packs in catalog yet. Import or scan a folder.");
    expansionList.setExpansions(expansions);

    if (selectedCatalogPackFilter.isEmpty())
        selectedCatalogPackFilter = kAllPacksId;

    expansionList.selectExpansionById(selectedCatalogPackFilter);
    populateCatalogInstrumentsForSelection();
    updateCatalogActionButtons();
}

void ExpansionBrowserPanel::populateCatalogInstrumentsForSelection()
{
    if (catalog == nullptr)
        return;

    const auto matches = catalog->search(searchBox.getText(), activeFamilyFilter);
    juce::Array<ExpansionInstrumentInfo> rows;

    const bool filterByPack = selectedCatalogPackFilter.isNotEmpty()
        && selectedCatalogPackFilter != kAllPacksId
        && selectedCatalogPackFilter.startsWith(kPackIdPrefix);
    const juce::String requiredPackName = filterByPack
        ? selectedCatalogPackFilter.substring(juce::String(kPackIdPrefix).length())
        : juce::String();

    for (const auto& item : matches)
    {
        if (filterByPack && !item.packName.equalsIgnoreCase(requiredPackName))
            continue;
        rows.add(ExpansionInstrumentInfo::fromCatalogItem(item));
    }

    // Clear table's internal filters when catalog already filtered by query & family
    instrumentList.setFamilyFilter("All");
    instrumentList.setFilter({});
    instrumentList.setInstruments(rows);

    juce::String summary = "Showing " + juce::String(rows.size()) + " catalog instruments";
    if (!activeFamilyFilter.equalsIgnoreCase("All"))
        summary += " [" + activeFamilyFilter + "]";
    if (filterByPack)
        summary += " in " + requiredPackName;
    summary += " (right-click any row to Favorite, Pin Default, or Re-Tag).";

    statusLabel.setText(summary, juce::dontSendNotification);
    statusLabel.setTooltip(summary);
}

void ExpansionBrowserPanel::setActiveFamilyFilter(const juce::String& family)
{
    activeFamilyFilter = family.isEmpty() ? juce::String("All") : family;
    updateFamilyPillAppearance();

    if (catalog != nullptr)
    {
        if ((activeFamilyFilter.equalsIgnoreCase("VST3")
                && selectedCatalogPackFilter == juce::String(kPackIdPrefix) + "Apollo Analog")
            || (activeFamilyFilter.equalsIgnoreCase("Analog")
                && selectedCatalogPackFilter.isNotEmpty()
                && selectedCatalogPackFilter != kAllPacksId
                && selectedCatalogPackFilter != juce::String(kPackIdPrefix) + "Apollo Analog"))
        {
            selectedCatalogPackFilter = kAllPacksId;
            expansionList.selectExpansionById(kAllPacksId);
        }
        populateCatalogInstrumentsForSelection();
    }
    else
    {
        instrumentList.setFamilyFilter(activeFamilyFilter);
    }
}

void ExpansionBrowserPanel::setVst3ScanStatus(const juce::String& statusText, bool isScanning)
{
    vst3Scanning = isScanning;
    scanVst3Button.setEnabled(!isScanning);
    scanVst3Button.setButtonText(isScanning ? "Scanning..." : "Scan VST3");

    if (statusText.isNotEmpty())
    {
        statusLabel.setText(statusText, juce::dontSendNotification);
        statusLabel.setTooltip(statusText);
    }
    statusLabel.setColour(juce::Label::textColourId,
                          isScanning ? AppColours::mpcAccentStrong : AppColours::textSecondary);
    statusLabel.repaint();
}

void ExpansionBrowserPanel::setSearchQuery(const juce::String& query)
{
    searchBox.setText(query, juce::dontSendNotification);
    onSearchChanged();
}

void ExpansionBrowserPanel::setCopyIntoLibraryEnabled(bool shouldCopy)
{
    copyIntoLibraryToggle.setToggleState(shouldCopy, juce::dontSendNotification);
}

bool ExpansionBrowserPanel::toggleFavoriteForItem(const juce::String& instrumentId)
{
    if (catalog == nullptr || instrumentId.isEmpty())
        return false;

    const auto* item = catalog->findById(instrumentId);
    if (item == nullptr)
        return false;

    const bool newFav = !item->favorite;
    catalog->setUserOverride(item->id,
                             item->family,
                             item->canonicalRole,
                             item->displayName,
                             item->tags,
                             newFav,
                             item->pinnedRole);
    catalog->saveToDisk();
    refreshFromCatalog();
    listeners.call(&ExpansionBrowserPanel::Listener::catalogItemOverrideChanged, instrumentId);
    return true;
}

bool ExpansionBrowserPanel::pinItemForRole(const juce::String& instrumentId, const juce::String& role)
{
    if (catalog == nullptr || instrumentId.isEmpty())
        return false;

    const auto* item = catalog->findById(instrumentId);
    if (item == nullptr)
        return false;

    catalog->setUserOverride(item->id,
                             item->family,
                             item->canonicalRole,
                             item->displayName,
                             item->tags,
                             item->favorite,
                             role);
    catalog->saveToDisk();
    refreshFromCatalog();
    listeners.call(&ExpansionBrowserPanel::Listener::catalogItemOverrideChanged, instrumentId);
    return true;
}

bool ExpansionBrowserPanel::retagItemFamily(const juce::String& instrumentId, const juce::String& newFamily)
{
    if (catalog == nullptr || instrumentId.isEmpty() || newFamily.trim().isEmpty())
        return false;

    const auto* item = catalog->findById(instrumentId);
    if (item == nullptr)
        return false;

    catalog->setUserOverride(item->id,
                             newFamily.trim(),
                             item->canonicalRole,
                             item->displayName,
                             item->tags,
                             item->favorite,
                             item->pinnedRole);
    catalog->saveToDisk();
    refreshFromCatalog();
    listeners.call(&ExpansionBrowserPanel::Listener::catalogItemOverrideChanged, instrumentId);
    return true;
}

void ExpansionBrowserPanel::updateFamilyPillAppearance()
{
    for (int i = 0; i < familyFilterButtons.size(); ++i)
    {
        auto* btn = familyFilterButtons[i];
        const bool isActive = familyFilterNames[i].equalsIgnoreCase(activeFamilyFilter);
        btn->setColour(juce::TextButton::buttonColourId,
                       isActive ? AppColours::primary : AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId,
                       isActive ? juce::Colours::white : AppColours::textSecondary);
        btn->repaint();
    }
}

void ExpansionBrowserPanel::updateCatalogActionButtons()
{
    const auto* sel = instrumentList.getSelectedInstrument();
    const bool enabled = (catalog != nullptr && sel != nullptr);

    favoriteButton.setEnabled(enabled);
    pinDefaultButton.setEnabled(enabled);
    retagButton.setEnabled(enabled);

    if (enabled)
    {
        favoriteButton.setButtonText(sel->favorite ? "Unfavorite" : "Favorite");
        pinDefaultButton.setButtonText(sel->pinnedRole.isNotEmpty() ? "Unpin" : "Pin Default");
    }
    else
    {
        favoriteButton.setButtonText("Favorite");
        pinDefaultButton.setButtonText("Pin Default");
    }
}

void ExpansionBrowserPanel::showInstrumentContextMenu(const ExpansionInstrumentInfo& info)
{
    if (catalog == nullptr || info.id.isEmpty())
        return;

    juce::PopupMenu menu;
    menu.addSectionHeader(info.name + " (" + info.category + ")");
    menu.addItem(1, info.favorite ? "Remove Favorite" : "Mark as Favorite", true, info.favorite);

    const juce::String quickRole = info.role.isNotEmpty()
        ? info.role.toLowerCase()
        : info.category.toLowerCase();
    if (info.pinnedRole.isNotEmpty())
        menu.addItem(2, "Unpin Default (" + info.pinnedRole + ")", true, true);
    else
        menu.addItem(2, "Pin as Default for " + quickRole, true, false);

    // Pin for specific role submenu
    juce::PopupMenu pinSubMenu;
    const juce::StringArray pinRoles = { "drums", "bass", "keys", "lead", "pad", "brass", "strings", "guitar", "fx" };
    for (int i = 0; i < pinRoles.size(); ++i)
    {
        pinSubMenu.addItem(100 + i, pinRoles[i], true, info.pinnedRole.equalsIgnoreCase(pinRoles[i]));
    }
    pinSubMenu.addSeparator();
    pinSubMenu.addItem(199, "Clear Pin", info.pinnedRole.isNotEmpty(), false);
    menu.addSubMenu("Pin as Default for Role", pinSubMenu);

    // Re-Tag Family submenu
    juce::PopupMenu familySubMenu;
    const juce::StringArray families = mmg::InstrumentCatalog::getCanonicalFamilies();
    for (int i = 0; i < families.size(); ++i)
    {
        familySubMenu.addItem(200 + i, families[i], true, info.category.equalsIgnoreCase(families[i]));
    }
    menu.addSubMenu("Re-Tag Family", familySubMenu);

    const juce::String itemId = info.id;
    const juce::String currentPinned = info.pinnedRole;
    juce::Component::SafePointer<ExpansionBrowserPanel> safeThis(this);

    menu.showMenuAsync(juce::PopupMenu::Options(),
        [safeThis, itemId, quickRole, currentPinned, pinRoles, families](int choice)
        {
            if (safeThis == nullptr || choice == 0)
                return;

            if (choice == 1)
            {
                safeThis->toggleFavoriteForItem(itemId);
            }
            else if (choice == 2)
            {
                safeThis->pinItemForRole(itemId, currentPinned.isNotEmpty() ? juce::String() : quickRole);
            }
            else if (choice >= 100 && choice < 100 + pinRoles.size())
            {
                safeThis->pinItemForRole(itemId, pinRoles[choice - 100]);
            }
            else if (choice == 199)
            {
                safeThis->pinItemForRole(itemId, {});
            }
            else if (choice >= 200 && choice < 200 + families.size())
            {
                safeThis->retagItemFamily(itemId, families[choice - 200]);
            }
        });
}

void ExpansionBrowserPanel::showRetagMenuForItem(const juce::String& instrumentId)
{
    if (catalog == nullptr || instrumentId.isEmpty())
        return;

    const auto* item = catalog->findById(instrumentId);
    if (item == nullptr)
        return;

    juce::PopupMenu familyMenu;
    const juce::StringArray families = mmg::InstrumentCatalog::getCanonicalFamilies();
    for (int i = 0; i < families.size(); ++i)
        familyMenu.addItem(1 + i, families[i], true, item->family.equalsIgnoreCase(families[i]));

    juce::Component::SafePointer<ExpansionBrowserPanel> safeThis(this);
    familyMenu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&retagButton),
        [safeThis, instrumentId, families](int choice)
        {
            if (safeThis != nullptr && choice >= 1 && choice <= families.size())
                safeThis->retagItemFamily(instrumentId, families[choice - 1]);
        });
}

//==============================================================================
// Legacy OSC Expansion API (100% preserved)
//==============================================================================

void ExpansionBrowserPanel::loadExpansionsFromJSON(const juce::String& json)
{
    // If local unified catalog is attached, keep the catalog view authoritative
    if (catalog != nullptr)
    {
        refreshFromCatalog();
        return;
    }

    expansions.clear();

    auto parsed = juce::JSON::parse(json);

    if (auto* expArray = parsed.getProperty("expansions", juce::var()).getArray())
    {
        for (const auto& exp : *expArray)
        {
            expansions.add(ExpansionInfo::fromJSON(exp));
        }
    }

    expansionList.setEmptyStateMessage("No expansions loaded. Import an expansion or scan a folder to populate this list.");
    expansionList.setExpansions(expansions);

    // Auto-select first expansion
    if (!expansions.isEmpty())
    {
        selectedExpansionId = expansions[0].id;
        statusLabel.setText("Loaded " + juce::String(expansions.size()) + " expansions. Select one to browse its instruments.", juce::dontSendNotification);
        statusLabel.setTooltip(statusLabel.getText());
        listeners.call(&ExpansionBrowserPanel::Listener::requestInstrumentsOSC, selectedExpansionId);
    }
    else
    {
        selectedExpansionId.clear();
        instrumentList.clearInstruments();
        instrumentList.setEmptyStateMessage("No expansion is selected yet. Import or scan expansions to browse instruments.");
        resolutionPanel.clear();
        statusLabel.setText("No expansions found. Import a pack or scan a folder; resolution cannot match anything yet.", juce::dontSendNotification);
        statusLabel.setTooltip(statusLabel.getText());
    }
}

void ExpansionBrowserPanel::loadInstrumentsFromJSON(const juce::String& json)
{
    if (catalog != nullptr)
    {
        populateCatalogInstrumentsForSelection();
        return;
    }

    juce::Array<ExpansionInstrumentInfo> instruments;

    auto parsed = juce::JSON::parse(json);

    if (auto* instArray = parsed.getArray())
    {
        for (const auto& inst : *instArray)
        {
            instruments.add(ExpansionInstrumentInfo::fromJSON(inst));
        }
    }

    if (instruments.isEmpty())
    {
        instrumentList.setEmptyStateMessage("The selected expansion has no instruments. Manual browse or another pack may be needed.");
        statusLabel.setText("Selected expansion has no instruments. Manual browse or another pack may be needed.", juce::dontSendNotification);
    }
    else
    {
        instrumentList.setEmptyStateMessage("Search this expansion or select a different one if you need another source.");
        statusLabel.setText("Loaded " + juce::String(instruments.size()) + " instruments from the selected expansion.", juce::dontSendNotification);
    }

    statusLabel.setTooltip(statusLabel.getText());
    instrumentList.setFamilyFilter(activeFamilyFilter);
    instrumentList.setInstruments(instruments);
}

void ExpansionBrowserPanel::showResolutionResult(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    auto result = ResolvedInstrumentInfo::fromJSON(parsed);
    resolutionPanel.showResult(result);

    const auto matchType = result.matchType.toLowerCase();
    const bool isFallbackLike = matchType == "default" || matchType.contains("fallback");
    if (result.path.isEmpty())
        statusLabel.setText("Resolution: no match found - manual browse needed.", juce::dontSendNotification);
    else if (isFallbackLike)
        statusLabel.setText("Resolution: fallback/default suggestion returned - manual browse may still be needed.", juce::dontSendNotification);
    else
        statusLabel.setText("Resolution: matched " + result.name + " via " + result.matchType + ".", juce::dontSendNotification);

    statusLabel.setTooltip(statusLabel.getText());
}

void ExpansionBrowserPanel::showResolutionPending(const juce::String& instrument, const juce::String& genre)
{
    resolutionPanel.showPending(instrument, genre);
    statusLabel.setText("Resolving \"" + instrument + "\" for genre " + genre + "...", juce::dontSendNotification);
    statusLabel.setTooltip(statusLabel.getText());
}

void ExpansionBrowserPanel::showResolutionFailure(const juce::String& message)
{
    resolutionPanel.showFailure(message);
    statusLabel.setText("Resolution failed. See the result note for details.", juce::dontSendNotification);
    statusLabel.setTooltip(message);
}

void ExpansionBrowserPanel::requestExpansionList()
{
    if (catalog != nullptr)
    {
        catalog->refreshChangedSourcesOnly();
        refreshFromCatalog();
    }
    listeners.call(&ExpansionBrowserPanel::Listener::requestExpansionListOSC);
}

void ExpansionBrowserPanel::requestExpansionInstruments(const juce::String& expansionId)
{
    selectedExpansionId = expansionId;
    if (catalog != nullptr)
    {
        selectedCatalogPackFilter = expansionId;
        populateCatalogInstrumentsForSelection();
        return;
    }

    statusLabel.setText("Loading instruments for the selected expansion...", juce::dontSendNotification);
    statusLabel.setTooltip(statusLabel.getText());
    listeners.call(&ExpansionBrowserPanel::Listener::requestInstrumentsOSC, expansionId);
}

//==============================================================================
// Internal Listener Handlers
//==============================================================================

void ExpansionBrowserPanel::expansionSelected(const ExpansionInfo& info)
{
    selectedExpansionId = info.id;
    if (catalog != nullptr)
    {
        selectedCatalogPackFilter = info.id;
        populateCatalogInstrumentsForSelection();
        updateCatalogActionButtons();
        return;
    }

    statusLabel.setText("Selected expansion: " + info.name + ". Loading instruments...", juce::dontSendNotification);
    statusLabel.setTooltip(statusLabel.getText());
    listeners.call(&ExpansionBrowserPanel::Listener::requestInstrumentsOSC, info.id);
}

void ExpansionBrowserPanel::expansionEnableChanged(const juce::String& expansionId, bool enabled)
{
    DBG("Expansion enable changed: " + expansionId + " -> " + (enabled ? "enabled" : "disabled"));
    listeners.call(&ExpansionBrowserPanel::Listener::requestExpansionEnableOSC, expansionId, enabled);
}

void ExpansionBrowserPanel::instrumentSelected(const ExpansionInstrumentInfo& info)
{
    DBG("Instrument selected: " + info.name);
    updateCatalogActionButtons();
    statusLabel.setText("Selected: " + info.name + " [" + info.category + "] (" + info.expansion + ")",
                        juce::dontSendNotification);
    statusLabel.setTooltip(statusLabel.getText());
}

void ExpansionBrowserPanel::instrumentActivated(const ExpansionInstrumentInfo& info)
{
    DBG("Instrument activated: " + info.name + " at " + info.path);
    statusLabel.setText("Activated instrument: " + info.name + " (" + info.expansion + ")",
                        juce::dontSendNotification);
    statusLabel.setTooltip(statusLabel.getText());

    if (catalog != nullptr)
    {
        if (const auto* item = catalog->findById(info.id))
            listeners.call(&ExpansionBrowserPanel::Listener::catalogInstrumentActivated, *item);
    }
}

void ExpansionBrowserPanel::instrumentContextMenuRequested(const ExpansionInstrumentInfo& info,
                                                           const juce::MouseEvent&)
{
    updateCatalogActionButtons();
    showInstrumentContextMenu(info);
}

void ExpansionBrowserPanel::resolveRequested(const juce::String& instrument, const juce::String& genre)
{
    listeners.call(&ExpansionBrowserPanel::Listener::requestResolveOSC, instrument, genre);
}

void ExpansionBrowserPanel::onImportClicked()
{
    auto chooser = std::make_shared<juce::FileChooser>(
        "Select Expansion Pack Folder (deep nested folders are discovered automatically)",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "",
        true);

    juce::Component::SafePointer<ExpansionBrowserPanel> safeThis(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safeThis, chooser](const juce::FileChooser& fc)
        {
            if (safeThis == nullptr)
                return;
            auto results = fc.getResults();
            if (!results.isEmpty())
            {
                const auto folder = results[0];
                const bool copyIntoLib = safeThis->copyIntoLibraryToggle.getToggleState();

                if (safeThis->catalog != nullptr)
                {
                    const int indexed = safeThis->catalog->importSourceFolder(folder, copyIntoLib);
                    safeThis->catalog->saveToDisk();
                    safeThis->selectedCatalogPackFilter = juce::String(kPackIdPrefix) + folder.getFileName();
                    safeThis->refreshFromCatalog();
                    const juce::String msg = "Imported " + juce::String(indexed) + " instruments from "
                        + folder.getFileName() + (copyIntoLib ? " (copied to Apollo Library)." : " (zero-copy).");
                    safeThis->statusLabel.setText(msg, juce::dontSendNotification);
                    safeThis->statusLabel.setTooltip(msg);
                }
                else
                {
                    safeThis->statusLabel.setText("Importing expansion from " + folder.getFileName() + "...",
                                                  juce::dontSendNotification);
                }

                safeThis->listeners.call(&ExpansionBrowserPanel::Listener::catalogImportFolderRequested,
                                         folder, copyIntoLib);
                safeThis->listeners.call(&ExpansionBrowserPanel::Listener::requestImportExpansionOSC,
                                         folder.getFullPathName());
            }
        });
}

void ExpansionBrowserPanel::onScanClicked()
{
    auto chooser = std::make_shared<juce::FileChooser>(
        "Select Expansions Directory to Scan",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "",
        true);

    juce::Component::SafePointer<ExpansionBrowserPanel> safeThis(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [safeThis, chooser](const juce::FileChooser& fc)
        {
            if (safeThis == nullptr)
                return;
            auto results = fc.getResults();
            if (!results.isEmpty())
            {
                const auto folder = results[0];
                const bool copyIntoLib = safeThis->copyIntoLibraryToggle.getToggleState();

                if (safeThis->catalog != nullptr)
                {
                    const int indexed = safeThis->catalog->importSourceFolder(folder, copyIntoLib);
                    safeThis->catalog->saveToDisk();
                    safeThis->selectedCatalogPackFilter = kAllPacksId;
                    safeThis->refreshFromCatalog();
                    const juce::String msg = "Scanned " + juce::String(indexed) + " instruments from "
                        + folder.getFileName() + (copyIntoLib ? " (copied to Apollo Library)." : " (zero-copy).");
                    safeThis->statusLabel.setText(msg, juce::dontSendNotification);
                    safeThis->statusLabel.setTooltip(msg);
                }
                else
                {
                    safeThis->statusLabel.setText("Scanning expansions in " + folder.getFileName() + "...",
                                                  juce::dontSendNotification);
                }

                safeThis->listeners.call(&ExpansionBrowserPanel::Listener::catalogImportFolderRequested,
                                         folder, copyIntoLib);
                safeThis->listeners.call(&ExpansionBrowserPanel::Listener::requestScanExpansionsOSC,
                                         folder.getFullPathName());
            }
        });
}

void ExpansionBrowserPanel::onScanVst3Clicked()
{
    if (vst3Scanning)
        return;

    setVst3ScanStatus("Scanning VST3 plugins...", true);
    listeners.call(&ExpansionBrowserPanel::Listener::scanVst3PluginsRequested);
}

void ExpansionBrowserPanel::onRefreshClicked()
{
    if (catalog != nullptr)
    {
        const int refreshed = catalog->refreshChangedSourcesOnly();
        if (refreshed > 0)
            catalog->saveToDisk();
        refreshFromCatalog();
        const juce::String msg = refreshed > 0
            ? ("Refreshed " + juce::String(refreshed) + " modified source folder(s).")
            : "Catalog up to date (all source folders unchanged).";
        statusLabel.setText(msg, juce::dontSendNotification);
        statusLabel.setTooltip(msg);
    }
    else
    {
        statusLabel.setText("Refreshing expansion list...", juce::dontSendNotification);
        statusLabel.setTooltip(statusLabel.getText());
    }

    listeners.call(&ExpansionBrowserPanel::Listener::requestExpansionListOSC);
}

void ExpansionBrowserPanel::onSearchChanged()
{
    if (catalog != nullptr)
    {
        populateCatalogInstrumentsForSelection();
        return;
    }

    instrumentList.setFilter(searchBox.getText());
    if (searchBox.getText().trim().isNotEmpty())
    {
        statusLabel.setText("Filtering instruments in the selected expansion...", juce::dontSendNotification);
        statusLabel.setTooltip(statusLabel.getText());
    }
}
