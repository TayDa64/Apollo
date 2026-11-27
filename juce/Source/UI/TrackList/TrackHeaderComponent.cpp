/*
  ==============================================================================

    TrackHeaderComponent.cpp
    
    Implementation of professional DAW-style track headers.

  ==============================================================================
*/

#include "TrackHeaderComponent.h"
#include "../Theme/ThemeManager.h"
#include "../Theme/LayoutConstants.h"
#include <algorithm>
#include <unordered_set>

namespace UI
{

namespace
{
constexpr int kDefaultInstrumentComboId = 1;
constexpr int kCurrentInstrumentComboId = 2;
constexpr int kMpcSampleTrackComboId = 3;
constexpr int kLoadSf2ComboId = 1000000;
constexpr int kLoadSfzComboId = 1000001;
constexpr int kBrowseInstrumentsComboId = 1000002;
constexpr int kGeneratedMidiDisplayComboId = 1000003;
constexpr int kSearchMenuResultId = 1000004;
constexpr int kInstrumentMenuItemBaseId = 200000;
constexpr int kMaxSearchResults = 120;

InstrumentMenuItem makeDefaultInstrumentMenuItem()
{
    InstrumentMenuItem defaultItem;
    defaultItem.id = "default_sine";
    defaultItem.name = "Default (Sine)";
    defaultItem.category = "Default";
    return defaultItem;
}

bool stripLeadingDisplayToken(juce::String& displayName, const juce::String& token)
{
    auto trimmed = displayName.trim();
    if (!trimmed.startsWithIgnoreCase(token) || trimmed.length() <= token.length())
        return false;

    const auto separator = trimmed[token.length()];
    if (separator != '-' && separator != '_' && separator != ' ')
        return false;

    displayName = trimmed.substring(token.length() + 1).trim();
    return true;
}

juce::String menuCategoryLabel(juce::String category)
{
    auto label = category.fromLastOccurrenceOf(juce::String::fromUTF8("\xC2\xB7"), false, false).trim();
    if (label.isEmpty())
        label = category.trim();
    return label.toLowerCase();
}

juce::String cleanInstrumentMenuDisplayName(juce::String name, const juce::String& category)
{
    const auto originalName = name;
    auto displayName = name.trim();

    bool strippedSourcePrefix = true;
    while (strippedSourcePrefix && displayName.isNotEmpty())
    {
        strippedSourcePrefix = stripLeadingDisplayToken(displayName, "Inst")
                               || stripLeadingDisplayToken(displayName, "RnB");
    }

    const auto label = menuCategoryLabel(category);
    if (label == "bass")
        stripLeadingDisplayToken(displayName, "Bass");
    else if (label == "keys")
        stripLeadingDisplayToken(displayName, "Keys");
    else if (label == "synth")
        stripLeadingDisplayToken(displayName, "Synth");
    else if (label == "pad")
        stripLeadingDisplayToken(displayName, "Pad");
    else if (label == "guitar")
        stripLeadingDisplayToken(displayName, "Guitar");
    else if (label == "strings")
        stripLeadingDisplayToken(displayName, "Strings");
    else if (label == "brass")
        stripLeadingDisplayToken(displayName, "Brass");
    else if (label == "fx")
        stripLeadingDisplayToken(displayName, "FX");
    else if (label == "drums" || label == "drumkits")
    {
        for (const auto& role : { juce::String("Kick"), juce::String("Snare"), juce::String("Hat"), juce::String("Clap") })
        {
            if (stripLeadingDisplayToken(displayName, role))
                break;
        }
    }

    return displayName.isNotEmpty() ? displayName : originalName;
}

juce::String normalizeInstrumentTypeLabel(const juce::String& rawCategory)
{
    auto clean = rawCategory.fromLastOccurrenceOf(juce::String::fromUTF8("\xC2\xB7"), false, false).trim();
    if (clean.isEmpty())
        clean = rawCategory.trim();
    const auto lower = clean.toLowerCase();

    if (lower.contains("drum") || lower.contains("perc") || lower.contains("kit")) return "Drums";
    if (lower.contains("bass") || lower.contains("808")) return "Bass";
    if (lower.contains("key") || lower.contains("piano") || lower.contains("organ") || lower.contains("rhodes")) return "Keys";
    if (lower.contains("guitar") || lower.contains("gtr")) return "Guitar";
    if (lower.contains("string") || lower.contains("violin") || lower.contains("cello")) return "Strings";
    if (lower.contains("brass") || lower.contains("horn") || lower.contains("sax") || lower.contains("trumpet")) return "Brass";
    if (lower.contains("synth") || lower.contains("lead") || lower.contains("pluck") || lower.contains("arp")) return "Synth";
    if (lower.contains("pad") || lower.contains("choir") || lower.contains("vocal")) return "Pad";
    if (lower.contains("ethio") || lower.contains("krar") || lower.contains("masenqo") || lower.contains("washint") || lower.contains("kebero")) return "Ethiopian";
    if (lower == "fx" || lower.contains("sfx") || lower.contains("effect")) return "FX";
    return clean.isNotEmpty() ? (clean.substring(0, 1).toUpperCase() + clean.substring(1)) : juce::String("Other");
}

int instrumentTypeOrderRank(const juce::String& typeLabel)
{
    if (typeLabel == "Drums") return 0;
    if (typeLabel == "Bass") return 1;
    if (typeLabel == "Keys") return 2;
    if (typeLabel == "Guitar") return 3;
    if (typeLabel == "Strings") return 4;
    if (typeLabel == "Brass") return 5;
    if (typeLabel == "Synth") return 6;
    if (typeLabel == "Pad") return 7;
    if (typeLabel == "Ethiopian") return 8;
    if (typeLabel == "FX") return 9;
    return 10;
}

juce::String displayCategoryOrOther(const juce::String& category)
{
    return normalizeInstrumentTypeLabel(category);
}

void appendAlphabeticalPagedItems(juce::PopupMenu& targetMenu,
                                  const std::vector<int>& itemIndexes,
                                  const std::vector<InstrumentMenuItem>& allItems,
                                  const juce::String& selectedInstrumentId,
                                  int baseMenuId)
{
    constexpr size_t kPageSize = 22;
    if (itemIndexes.size() <= kPageSize)
    {
        for (const int idx : itemIndexes)
        {
            const auto& item = allItems[(size_t)idx];
            targetMenu.addItem(baseMenuId + idx, item.name, true, item.id == selectedInstrumentId);
        }
        return;
    }

    for (size_t start = 0; start < itemIndexes.size(); start += kPageSize)
    {
        const size_t end = std::min(itemIndexes.size(), start + kPageSize);
        const auto firstChar = allItems[(size_t)itemIndexes[start]].name.substring(0, 1).toUpperCase();
        const auto lastChar = allItems[(size_t)itemIndexes[end - 1]].name.substring(0, 1).toUpperCase();
        juce::String pageLabel = firstChar + "-" + lastChar + " (" + juce::String((int)(end - start)) + ")";

        juce::PopupMenu pageMenu;
        for (size_t i = start; i < end; ++i)
        {
            const int idx = itemIndexes[i];
            const auto& item = allItems[(size_t)idx];
            pageMenu.addItem(baseMenuId + idx, item.name, true, item.id == selectedInstrumentId);
        }
        targetMenu.addSubMenu(pageLabel, pageMenu, true);
    }
}

std::shared_ptr<const SharedInstrumentCatalog> buildCatalogFromItemLists(
    const std::vector<InstrumentMenuItem>& expansionItems,
    const std::vector<InstrumentMenuItem>& additionalItems)
{
    auto catalog = std::make_shared<SharedInstrumentCatalog>();
    catalog->items.reserve(1 + expansionItems.size() + additionalItems.size());
    catalog->indexById.reserve(1 + expansionItems.size() + additionalItems.size());

    std::unordered_set<std::string> seenLowerIds;
    seenLowerIds.reserve(1 + expansionItems.size() + additionalItems.size());

    auto appendIfUnique = [&](const InstrumentMenuItem& item)
    {
        if (item.id.isEmpty())
            return;

        // Match previous juce::StringArray::contains() case-insensitive uniqueness semantics in O(1)
        const auto lowerKey = item.id.toLowerCase().toStdString();
        if (!seenLowerIds.insert(lowerKey).second)
            return;

        const int idx = (int)catalog->items.size();
        catalog->items.push_back(item);
        catalog->indexById[item.id.toStdString()] = idx;
    };

    appendIfUnique(makeDefaultInstrumentMenuItem());
    for (const auto& item : expansionItems)
        appendIfUnique(item);
    for (const auto& item : additionalItems)
        appendIfUnique(item);

    // Pre-group & pre-sort Layer 1 (Type) -> Layer 2 (Collection) -> Layer 3 (Instrument indices)
    std::map<juce::String, std::map<juce::String, std::vector<int>>> byTypeAndCollection;
    for (int i = 0; i < (int)catalog->items.size(); ++i)
    {
        const auto& item = catalog->items[(size_t)i];
        if (item.id.isEmpty() || item.id == "default_sine"
            || item.id.startsWith("gm_program:") || item.id.startsWith("midi:"))
            continue;

        const auto typeLabel = normalizeInstrumentTypeLabel(item.category);
        const auto collectionLabel = item.collection.trim().isNotEmpty()
            ? item.collection.trim()
            : juce::String("User Library");

        byTypeAndCollection[typeLabel][collectionLabel].push_back(i);
    }

    std::vector<juce::String> sortedTypes;
    sortedTypes.reserve(byTypeAndCollection.size());
    for (const auto& [typeLabel, _] : byTypeAndCollection)
        sortedTypes.push_back(typeLabel);

    std::sort(sortedTypes.begin(), sortedTypes.end(), [](const juce::String& a, const juce::String& b) {
        const int ra = instrumentTypeOrderRank(a);
        const int rb = instrumentTypeOrderRank(b);
        if (ra != rb) return ra < rb;
        return a.compareIgnoreCase(b) < 0;
    });

    catalog->browseGroups.reserve(sortedTypes.size());
    for (const auto& typeLabel : sortedTypes)
    {
        SharedInstrumentCatalog::TypeGroup group;
        group.typeLabel = typeLabel;
        auto& collections = byTypeAndCollection[typeLabel];
        group.collections.reserve(collections.size());
        for (auto& [collectionName, idxs] : collections)
        {
            std::sort(idxs.begin(), idxs.end(), [&catalog](int a, int b) {
                return catalog->items[(size_t)a].name.compareIgnoreCase(catalog->items[(size_t)b].name) < 0;
            });
            group.totalCount += (int)idxs.size();
            group.collections.emplace_back(collectionName, std::move(idxs));
        }
        catalog->browseGroups.push_back(std::move(group));
    }

    return catalog;
}

const std::shared_ptr<const SharedInstrumentCatalog>& getDefaultSharedCatalog()
{
    static const auto defaultCatalog = buildCatalogFromItemLists({}, {});
    return defaultCatalog;
}

void appendMultiLayerCatalogSubmenus(juce::PopupMenu& rootMenu,
                                     const SharedInstrumentCatalog& catalog,
                                     const juce::String& selectedInstrumentId,
                                     int baseMenuId)
{
    if (catalog.browseGroups.empty())
    {
        rootMenu.addItem(baseMenuId - 5, "No scanned instruments yet (use Tools -> Instruments)", false, false);
        return;
    }

    for (const auto& group : catalog.browseGroups)
    {
        juce::PopupMenu typeMenu;
        if (group.collections.size() == 1 && group.totalCount <= 22)
        {
            appendAlphabeticalPagedItems(typeMenu, group.collections.front().second, catalog.items, selectedInstrumentId, baseMenuId);
        }
        else
        {
            for (const auto& [collectionName, idxs] : group.collections)
            {
                juce::PopupMenu collectionMenu;
                appendAlphabeticalPagedItems(collectionMenu, idxs, catalog.items, selectedInstrumentId, baseMenuId);
                typeMenu.addSubMenu(collectionName + " (" + juce::String((int)idxs.size()) + ")", collectionMenu, true);
            }
        }

        rootMenu.addSubMenu(group.typeLabel + " (" + juce::String(group.totalCount) + ")", typeMenu, true);
    }
}

bool isGeneratedMidiInstrumentId(const juce::String& instrumentId)
{
    return instrumentId.startsWith("gm_program:") || instrumentId.startsWith("midi:");
}

bool isDefaultInstrumentId(const juce::String& instrumentId)
{
    return instrumentId == "default_sine";
}

bool isBrowseCatalogItem(const InstrumentMenuItem& item)
{
    return item.id.isNotEmpty()
           && !isDefaultInstrumentId(item.id)
           && !isGeneratedMidiInstrumentId(item.id);
}

juce::String searchSummaryLabel(const juce::String& query, int shown, int total)
{
    auto label = "Search Results for \"" + query + "\" (" + juce::String(shown);
    if (total > shown)
        label += " of " + juce::String(total);
    label += ")";
    return label;
}
}

//==============================================================================
// TrackHeaderComponent
//==============================================================================

TrackHeaderComponent::TrackHeaderComponent(int index)
    : trackIndex(index),
      sharedCatalog(getDefaultSharedCatalog())
{
    trackName = "Track " + juce::String(index + 1);
    
    // Name label (editable on double-click, single line) - MPC style compact
    nameLabel.setText(trackName, juce::dontSendNotification);
    nameLabel.setFont(juce::Font(Layout::fontSizeSM).boldened());
    nameLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    nameLabel.setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    nameLabel.setEditable(false, true);  // Double-click to edit
    nameLabel.setMinimumHorizontalScale(1.0f);
    nameLabel.setJustificationType(juce::Justification::centredLeft);
    nameLabel.onTextChange = [this]() { onNameEdited(); };
    addAndMakeVisible(nameLabel);
    
    // Instrument/Kit dropdown (MPC style; full catalog submenus populated lazily on click)
    instrumentCombo.setTextWhenNothingSelected("Select Instrument...");
    instrumentCombo.addItem("Default (Sine)", kDefaultInstrumentComboId);
    instrumentCombo.setSelectedId(kDefaultInstrumentComboId, juce::dontSendNotification);
    instrumentCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    instrumentCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    instrumentCombo.setColour(juce::ComboBox::outlineColourId, AppColours::mpcControlBorder.withAlpha(0.85f));
    instrumentCombo.setColour(juce::ComboBox::focusedOutlineColourId, AppColours::mpcAccentStrong);
    instrumentCombo.setColour(juce::ComboBox::arrowColourId, AppColours::mpcAccentStrong);
    instrumentCombo.onBeforeShowPopup = [this]() { ensureCatalogPopupPopulated(); };
    instrumentCombo.onChange = [this]() { onInstrumentSelected(); };
    addAndMakeVisible(instrumentCombo);
    
    // Inline expand/collapse toggle for hybrid Clip <-> Piano Roll editing
    expandButton.setButtonText(">");
    expandButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    expandButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    expandButton.setTooltip("Expand / collapse inline Piano Roll (double-click clip also toggles)");
    expandButton.onClick = [this]() {
        setExpanded(!expanded);
        listeners.call(&Listener::trackExpandToggled, this, expanded);
    };
    addAndMakeVisible(expandButton);
    
    // Arm button (hidden in compact DAW header)
    armButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    armButton.setColour(juce::TextButton::buttonOnColourId, AppColours::error);
    armButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    armButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    armButton.setClickingTogglesState(true);
    armButton.setTooltip("Record Arm");
    armButton.onClick = [this]() {
        armed = armButton.getToggleState();
        listeners.call(&Listener::trackArmToggled, this, armed);
        syncToProjectState();
    };
    armButton.setVisible(false);
    addAndMakeVisible(armButton);
    
    // Mute button
    muteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    muteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning);
    muteButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    muteButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    muteButton.setClickingTogglesState(true);
    muteButton.setTooltip("Mute track");
    muteButton.onClick = [this]() {
        muted = muteButton.getToggleState();
        listeners.call(&Listener::trackMuteToggled, this, muted);
        syncToProjectState();
    };
    addAndMakeVisible(muteButton);
    
    // Solo button
    soloButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    soloButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    soloButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    soloButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    soloButton.setClickingTogglesState(true);
    soloButton.setTooltip("Solo track");
    soloButton.onClick = [this]() {
        soloed = soloButton.getToggleState();
        listeners.call(&Listener::trackSoloToggled, this, soloed);
        syncToProjectState();
    };
    addAndMakeVisible(soloButton);

    // Inline mini Volume slider
    volumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider.setRange(0.0, 1.0, 0.01);
    volumeSlider.setValue(0.8, juce::dontSendNotification);
    volumeSlider.setDoubleClickReturnValue(true, 0.8);
    volumeSlider.setColour(juce::Slider::trackColourId, AppColours::primary);
    volumeSlider.setColour(juce::Slider::thumbColourId, AppColours::primaryLight);
    volumeSlider.setTooltip("Track Volume (double-click to reset)");
    volumeSlider.onValueChange = [this]() {
        if (boundTrackNode.isValid())
            boundTrackNode.setProperty(Project::IDs::volume, (float)volumeSlider.getValue(), nullptr);
    };
    addAndMakeVisible(volumeSlider);

    // Inline mini Pan knob
    panSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    panSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    panSlider.setRange(-1.0, 1.0, 0.01);
    panSlider.setValue(0.0, juce::dontSendNotification);
    panSlider.setDoubleClickReturnValue(true, 0.0);
    panSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::accent);
    panSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
    panSlider.setTooltip("Track Pan L/R (double-click to center)");
    panSlider.onValueChange = [this]() {
        if (boundTrackNode.isValid())
            boundTrackNode.setProperty(Project::IDs::pan, (float)panSlider.getValue(), nullptr);
    };
    addAndMakeVisible(panSlider);
}

TrackHeaderComponent::~TrackHeaderComponent()
{
    if (boundTrackNode.isValid())
        boundTrackNode.removeListener(this);
}

//==============================================================================
void TrackHeaderComponent::setTrackIndex(int index)
{
    trackIndex = index;
    if (trackName.startsWith("Track "))
        setTrackName("Track " + juce::String(index + 1));
    repaint();
}

void TrackHeaderComponent::setTrackName(const juce::String& name)
{
    trackName = name;
    nameLabel.setText(name, juce::dontSendNotification);
    syncToProjectState();
    repaint();
}

void TrackHeaderComponent::setTrackType(TrackType type)
{
    trackType = type;
    repaint();
}

void TrackHeaderComponent::setTrackColour(juce::Colour colour)
{
    trackColour = colour;
    repaint();
}

void TrackHeaderComponent::setSelected(bool isSelected)
{
    if (selected != isSelected)
    {
        selected = isSelected;
        repaint();
    }
}

void TrackHeaderComponent::setExpanded(bool isExpanded)
{
    if (expanded != isExpanded)
    {
        expanded = isExpanded;
        expandButton.setButtonText(expanded ? "v" : ">");
        expandButton.setColour(juce::TextButton::buttonColourId,
                               expanded ? AppColours::primary.withAlpha(0.35f) : AppColours::surfaceAlt);
        repaint();
    }
}

void TrackHeaderComponent::setArmed(bool isArmed)
{
    armed = isArmed;
    armButton.setToggleState(isArmed, juce::dontSendNotification);
    repaint();
}

void TrackHeaderComponent::setMeterLevel(float level)
{
    const float clamped = juce::jlimit(0.0f, 1.0f, level);
    if (std::abs(clamped - meterLevel) > 0.015f)
    {
        meterLevel = clamped;
        if (!meterBounds.isEmpty())
            repaint(meterBounds.expanded(1));
    }
}

void TrackHeaderComponent::bindToTrackNode(juce::ValueTree node)
{
    if (boundTrackNode.isValid())
        boundTrackNode.removeListener(this);
    
    boundTrackNode = node;
    
    if (boundTrackNode.isValid())
    {
        boundTrackNode.addListener(this);
        updateFromBoundNode();
    }
}

//==============================================================================
void TrackHeaderComponent::addListener(Listener* listener)
{
    listeners.add(listener);
}

void TrackHeaderComponent::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
void TrackHeaderComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();
    auto rowBounds = bounds.toFloat().reduced(1.0f, 1.0f);
    
    // Dark DAW track header surface
    juce::Colour bgColour = selected ? AppColours::rowSelected : AppColours::surface;
    g.setColour(bgColour);
    g.fillRoundedRectangle(rowBounds, 4.0f);
    
    // Left colored Track # badge (also serves as vertical drag-reorder handle)
    const bool isMpcSample = (selectedInstrumentId == "mpc_pads");
    trackNumberBounds = bounds.removeFromLeft(22).reduced(2, 3);
    const auto badgeBase = isMpcSample ? AppColours::mpcAccent : trackColour;
    g.setColour(draggingReorder ? badgeBase.brighter(0.25f) : badgeBase.darker(0.10f));
    g.fillRoundedRectangle(trackNumberBounds.toFloat(), 4.0f);
    g.setColour(badgeBase.brighter(0.25f));
    g.drawRoundedRectangle(trackNumberBounds.toFloat().reduced(0.5f), 4.0f, 1.0f);
    
    g.setColour(juce::Colours::white);
    auto numArea = trackNumberBounds.withHeight(juce::jmin(84, trackNumberBounds.getHeight()));
    if (isMpcSample && numArea.getHeight() >= 42)
    {
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(juce::String(trackIndex + 1), numArea.removeFromTop(numArea.getHeight() / 2 + 4),
                   juce::Justification::centredBottom);
        g.setColour(juce::Colours::white.withAlpha(0.92f));
        g.setFont(juce::Font(7.0f, juce::Font::bold));
        g.drawText("SMP", numArea, juce::Justification::centredTop);
    }
    else
    {
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText(juce::String(trackIndex + 1), numArea, juce::Justification::centred);
    }

    // Recessed inline live peak meter bar
    if (!meterBounds.isEmpty())
    {
        auto mb = meterBounds.toFloat();
        g.setColour(AppColours::background);
        g.fillRoundedRectangle(mb, 2.5f);
        if (meterLevel > 0.01f && !muted)
        {
            const float fillW = mb.getWidth() * meterLevel;
            auto fillRect = mb.withWidth(fillW);
            auto meterCol = (meterLevel > 0.85f) ? AppColours::error
                          : (meterLevel > 0.65f) ? AppColours::warning
                                                 : AppColours::success;
            g.setColour(meterCol);
            g.fillRoundedRectangle(fillRect, 2.5f);
        }
        g.setColour(AppColours::border.withAlpha(0.7f));
        g.drawRoundedRectangle(mb, 2.5f, 0.8f);
    }
    
    // Bottom separator + selection ring
    g.setColour(AppColours::border);
    g.drawHorizontalLine(getHeight() - 1, 0.0f, (float)getWidth());
    if (selected)
    {
        g.setColour(AppColours::primary.withAlpha(0.85f));
        g.drawRoundedRectangle(rowBounds.reduced(0.5f), 4.0f, 1.4f);
    }
}

void TrackHeaderComponent::resized()
{
    auto bounds = getLocalBounds();
    bounds.removeFromLeft(22);  // Colored track number badge

    // Keep the 3-row header controls pinned cleanly in the top 88 px even when expanded
    auto headerArea = bounds.removeFromTop(juce::jmin(88, bounds.getHeight())).reduced(5, 4);

    // Row 1 (24 px): [>] [Track Name] [M] [S]
    auto row1 = headerArea.removeFromTop(24);
    expandButton.setBounds(row1.removeFromLeft(22).withSizeKeepingCentre(20, 20));
    row1.removeFromLeft(3);
    soloButton.setBounds(row1.removeFromRight(22).withSizeKeepingCentre(21, 20));
    row1.removeFromRight(3);
    muteButton.setBounds(row1.removeFromRight(22).withSizeKeepingCentre(21, 20));
    row1.removeFromRight(4);
    nameLabel.setBounds(row1);

    headerArea.removeFromTop(4);

    // Row 2 (24 px): Cascading 3-layer Instrument selector
    auto row2 = headerArea.removeFromTop(24);
    instrumentCombo.setBounds(row2);

    headerArea.removeFromTop(4);

    // Row 3 (24 px): [Vol slider] [Pan knob] [Peak meter]
    auto row3 = headerArea.removeFromTop(22);
    meterBounds = row3.removeFromRight(42).withSizeKeepingCentre(40, 8);
    row3.removeFromRight(4);
    panSlider.setBounds(row3.removeFromRight(24).withSizeKeepingCentre(22, 22));
    row3.removeFromRight(4);
    volumeSlider.setBounds(row3);

    armButton.setBounds(0, 0, 0, 0);
}

void TrackHeaderComponent::mouseDown(const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
    {
        juce::PopupMenu colourMenu;
        struct Swatch { const char* name; juce::uint32 argb; };
        const Swatch swatches[] = {
            { "Teal",   0xFF00D4AA }, { "Blue",   0xFF2196F3 },
            { "Green",  0xFF4CAF50 }, { "Orange", 0xFFFF6B00 },
            { "Purple", 0xFF9C27B0 }, { "Pink",   0xFFE91E63 },
            { "Amber",  0xFFFFCA28 }, { "Red",    0xFFF44336 }
        };
        for (int i = 0; i < 8; ++i)
            colourMenu.addItem(100 + i, swatches[i].name, true, trackColour == juce::Colour(swatches[i].argb));

        juce::PopupMenu menu;
        menu.addItem(1, "Rename Track");
        menu.addItem(2, "Duplicate Track");
        menu.addSubMenu("Track Color", colourMenu);
        menu.addSeparator();
        menu.addItem(3, "Move Track Up");
        menu.addItem(4, "Move Track Down");
        menu.addItem(5, "Open in Full Piano Roll");
        menu.addSeparator();
        menu.addItem(6, "Delete Track");
        
        juce::Component::SafePointer<TrackHeaderComponent> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
            juce::Rectangle<int>(event.getScreenX(), event.getScreenY(), 1, 1)),
            [safeThis](int result) {
                if (safeThis == nullptr || result <= 0)
                    return;
                if (result == 1)
                    safeThis->nameLabel.showEditor();
                else if (result == 2)
                    safeThis->listeners.call(&Listener::trackDuplicateRequested, safeThis.getComponent());
                else if (result == 3)
                    safeThis->listeners.call(&Listener::trackMoveRequested, safeThis.getComponent(), -1);
                else if (result == 4)
                    safeThis->listeners.call(&Listener::trackMoveRequested, safeThis.getComponent(), 1);
                else if (result == 5)
                    safeThis->listeners.call(&Listener::trackOpenPianoRollRequested, safeThis.getComponent());
                else if (result == 6)
                    safeThis->listeners.call(&Listener::trackDeleteRequested, safeThis.getComponent());
                else if (result >= 100 && result < 108)
                {
                    static const juce::uint32 argbs[] = {
                        0xFF00D4AA, 0xFF2196F3, 0xFF4CAF50, 0xFFFF6B00,
                        0xFF9C27B0, 0xFFE91E63, 0xFFFFCA28, 0xFFF44336
                    };
                    auto col = juce::Colour(argbs[result - 100]);
                    safeThis->setTrackColour(col);
                    safeThis->listeners.call(&Listener::trackColourChanged, safeThis.getComponent(), col);
                }
            });
    }
    else
    {
        listeners.call(&Listener::trackSelected, this);
        if (trackNumberBounds.contains(event.getPosition()))
        {
            draggingReorder = true;
            dragStartScreenY = event.getScreenY();
            repaint();
        }
    }
}

void TrackHeaderComponent::mouseDrag(const juce::MouseEvent& event)
{
    if (!draggingReorder)
        return;

    const int deltaY = event.getScreenY() - dragStartScreenY;
    if (deltaY <= -42)
    {
        dragStartScreenY = event.getScreenY();
        listeners.call(&Listener::trackMoveRequested, this, -1);
    }
    else if (deltaY >= 42)
    {
        dragStartScreenY = event.getScreenY();
        listeners.call(&Listener::trackMoveRequested, this, 1);
    }
}

void TrackHeaderComponent::mouseUp(const juce::MouseEvent&)
{
    if (draggingReorder)
    {
        draggingReorder = false;
        repaint();
    }
}

void TrackHeaderComponent::mouseDoubleClick(const juce::MouseEvent& event)
{
    // Double-click on name area to edit
    if (nameLabel.getBounds().contains(event.getPosition()))
    {
        nameLabel.showEditor();
    }
}

//==============================================================================
void TrackHeaderComponent::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    juce::ignoreUnused(property);
    if (tree == boundTrackNode)
    {
        updateFromBoundNode();
    }
}

void TrackHeaderComponent::updateFromBoundNode()
{
    if (!boundTrackNode.isValid())
        return;
    
    // Update name
    juce::String name = boundTrackNode.getProperty(Project::IDs::name);
    if (name.isNotEmpty())
    {
        trackName = name;
        nameLabel.setText(name, juce::dontSendNotification);
    }
    
    // Update mute/solo/volume/pan
    muted = boundTrackNode.getProperty(Project::IDs::mute);
    soloed = boundTrackNode.getProperty(Project::IDs::solo);
    
    muteButton.setToggleState(muted, juce::dontSendNotification);
    soloButton.setToggleState(soloed, juce::dontSendNotification);

    if (boundTrackNode.hasProperty(Project::IDs::volume))
        volumeSlider.setValue((double)boundTrackNode.getProperty(Project::IDs::volume), juce::dontSendNotification);
    if (boundTrackNode.hasProperty(Project::IDs::pan))
        panSlider.setValue((double)boundTrackNode.getProperty(Project::IDs::pan), juce::dontSendNotification);

    // Update instrument selection (rebuild root menu so MIDI/assigned items exist before selecting)
    auto instIdVar = boundTrackNode.getProperty(Project::IDs::instrumentId);
    juce::String instId = instIdVar.toString();
    if (instId.isEmpty())
    {
        const auto midiName = boundTrackNode.getProperty(Project::IDs::midiInstrumentName).toString();
        if (midiName.isNotEmpty())
            instId = "gm_program:" + midiName;
        else
            instId = "default_sine";
    }
    const bool instrumentChanged = (selectedInstrumentId != instId);
    selectedInstrumentId = instId;
    if (instrumentChanged || instrumentCombo.getSelectedId() == 0 || isGeneratedMidiInstrumentId(selectedInstrumentId))
    {
        rebuildInstrumentCombo();
    }
    
    repaint();
}

void TrackHeaderComponent::syncToProjectState()
{
    if (!boundTrackNode.isValid())
        return;
    
    if (boundTrackNode.getProperty(Project::IDs::name).toString() != trackName)
        boundTrackNode.setProperty(Project::IDs::name, trackName, nullptr);
    if ((bool)boundTrackNode.getProperty(Project::IDs::mute) != muted)
        boundTrackNode.setProperty(Project::IDs::mute, muted, nullptr);
    if ((bool)boundTrackNode.getProperty(Project::IDs::solo) != soloed)
        boundTrackNode.setProperty(Project::IDs::solo, soloed, nullptr);
    if (!selectedInstrumentId.isEmpty()
        && boundTrackNode.getProperty(Project::IDs::instrumentId).toString() != selectedInstrumentId)
        boundTrackNode.setProperty(Project::IDs::instrumentId, selectedInstrumentId, nullptr);
}

void TrackHeaderComponent::onNameEdited()
{
    trackName = nameLabel.getText();
    listeners.call(&Listener::trackNameChanged, this, trackName);
    syncToProjectState();
}

std::shared_ptr<const SharedInstrumentCatalog> TrackHeaderComponent::buildSharedInstrumentCatalog(
    const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory,
    const std::vector<InstrumentMenuItem>& additionalItems)
{
    std::vector<InstrumentMenuItem> expansionItems;
    size_t estimatedExpansionCount = 0;
    for (const auto& [_, instruments] : byCategory)
        estimatedExpansionCount += instruments.size();
    expansionItems.reserve(estimatedExpansionCount);

    for (const auto& [category, instruments] : byCategory)
    {
        for (const auto* inst : instruments)
        {
            if (inst == nullptr)
                continue;
            InstrumentMenuItem item;
            item.id = inst->id;
            item.name = cleanInstrumentMenuDisplayName(inst->name, category);
            item.category = normalizeInstrumentTypeLabel(category);
            item.collection = inst->expansionName.trim().isNotEmpty()
                ? inst->expansionName.trim()
                : juce::String("Expansions");
            expansionItems.push_back(std::move(item));
        }
    }

    return buildCatalogFromItemLists(expansionItems, additionalItems);
}

void TrackHeaderComponent::setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory)
{
    expansionInstrumentItems.clear();
    
    // Add instruments from each category with collection (expansion pack name) metadata
    for (const auto& [category, instruments] : byCategory)
    {
        for (const auto* inst : instruments)
        {
            if (inst == nullptr)
                continue;
            InstrumentMenuItem item;
            item.id = inst->id;
            item.name = cleanInstrumentMenuDisplayName(inst->name, category);
            item.category = normalizeInstrumentTypeLabel(category);
            item.collection = inst->expansionName.trim().isNotEmpty()
                ? inst->expansionName.trim()
                : juce::String("Expansions");
            expansionInstrumentItems.push_back(std::move(item));
        }
    }
    
    setSharedInstrumentCatalog(buildCatalogFromItemLists(expansionInstrumentItems, additionalInstrumentItems));
}

void TrackHeaderComponent::setAdditionalInstrumentMenuItems(const std::vector<InstrumentMenuItem>& items)
{
    additionalInstrumentItems = items;
    setSharedInstrumentCatalog(buildCatalogFromItemLists(expansionInstrumentItems, additionalInstrumentItems));
}

void TrackHeaderComponent::setInstrumentCatalog(
    const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory,
    const std::vector<InstrumentMenuItem>& additionalItems)
{
    expansionInstrumentItems.clear();
    for (const auto& [category, instruments] : byCategory)
    {
        for (const auto* inst : instruments)
        {
            if (inst == nullptr)
                continue;
            InstrumentMenuItem item;
            item.id = inst->id;
            item.name = cleanInstrumentMenuDisplayName(inst->name, category);
            item.category = normalizeInstrumentTypeLabel(category);
            item.collection = inst->expansionName.trim().isNotEmpty()
                ? inst->expansionName.trim()
                : juce::String("Expansions");
            expansionInstrumentItems.push_back(std::move(item));
        }
    }

    additionalInstrumentItems = additionalItems;
    setSharedInstrumentCatalog(buildCatalogFromItemLists(expansionInstrumentItems, additionalInstrumentItems));
}

void TrackHeaderComponent::setSharedInstrumentCatalog(std::shared_ptr<const SharedInstrumentCatalog> catalog)
{
    sharedCatalog = catalog ? std::move(catalog) : getDefaultSharedCatalog();
    catalogPopupPopulated = false;
    rebuildInstrumentCombo(false);
}

void TrackHeaderComponent::ensureCatalogPopupPopulated()
{
    if (!catalogPopupPopulated)
        rebuildInstrumentCombo(true);
}

void TrackHeaderComponent::rebuildInstrumentCombo(bool includeCatalogSubmenus)
{
    if (!sharedCatalog)
        sharedCatalog = getDefaultSharedCatalog();

    instrumentCombo.clear(juce::dontSendNotification);
    compactComboInstrumentIndexById.clear();
    catalogPopupPopulated = includeCatalogSubmenus;

    const bool hasGeneratedMidiProgram = isGeneratedMidiInstrumentId(selectedInstrumentId);
    const auto generatedMidiInstrumentName = boundTrackNode.isValid()
        ? boundTrackNode.getProperty(Project::IDs::midiInstrumentName).toString()
        : juce::String();

    auto* rootMenu = instrumentCombo.getRootMenu();
    if (rootMenu != nullptr)
    {
        rootMenu->addSectionHeader("Track Instrument");

        const bool hasSongGmInfo = generatedMidiInstrumentName.isNotEmpty();
        if (hasGeneratedMidiProgram || hasSongGmInfo)
        {
            const juce::String gmLabel = generatedMidiInstrumentName.isNotEmpty()
                ? (generatedMidiInstrumentName + " (GM)")
                : currentInstrumentDisplayName();
            rootMenu->addItem(kGeneratedMidiDisplayComboId, gmLabel, true, hasGeneratedMidiProgram);
        }

        const bool isMpcSample = (selectedInstrumentId == "mpc_pads");
        const auto currentIndex = findInstrumentItemIndex(selectedInstrumentId);
        if (!selectedInstrumentId.isEmpty() && !isDefaultInstrumentId(selectedInstrumentId) && !hasGeneratedMidiProgram && !isMpcSample)
        {
            rootMenu->addItem(kCurrentInstrumentComboId, currentInstrumentDisplayName(), true, true);
            if (currentIndex >= 0)
                compactComboInstrumentIndexById[kCurrentInstrumentComboId] = currentIndex;
        }

        rootMenu->addItem(kMpcSampleTrackComboId, "MPC Sample Track", true, isMpcSample);

        const auto defaultIndex = findInstrumentItemIndex("default_sine");
        if (defaultIndex >= 0)
        {
            rootMenu->addItem(kDefaultInstrumentComboId, "Default (Sine)", true, isDefaultInstrumentId(selectedInstrumentId));
            compactComboInstrumentIndexById[kDefaultInstrumentComboId] = defaultIndex;
        }

        if (includeCatalogSubmenus)
        {
            rootMenu->addSeparator();
            rootMenu->addItem(kSearchMenuResultId, "Search Instruments...");
            rootMenu->addSeparator();
            rootMenu->addSectionHeader("Browse by Type -> Collection");

            appendMultiLayerCatalogSubmenus(*rootMenu, *sharedCatalog, selectedInstrumentId, kInstrumentMenuItemBaseId);

            rootMenu->addSeparator();
            rootMenu->addSectionHeader("External Instruments");
            rootMenu->addItem(kLoadSf2ComboId, "Load SF2/SoundFont...");
            rootMenu->addItem(kLoadSfzComboId, "Load SFZ Instrument...");
        }
    }
    
    // Select the current instrument or default
    if (!selectedInstrumentId.isEmpty())
        setSelectedInstrument(selectedInstrumentId);
    else if (!sharedCatalog->items.empty())
        instrumentCombo.setSelectedId(kDefaultInstrumentComboId, juce::dontSendNotification);
}

void TrackHeaderComponent::onInstrumentSelected()
{
    int selectedId = instrumentCombo.getSelectedId();
    if (selectedId == 0)
        return;

    if (selectedId == kCurrentInstrumentComboId && compactComboInstrumentIndexById.count(kCurrentInstrumentComboId) == 0)
    {
        // Re-selected the currently active song-assigned sample/external instrument
        setSelectedInstrument(selectedInstrumentId);
        return;
    }

    if (auto mappedIndex = compactComboInstrumentIndexById.find(selectedId); mappedIndex != compactComboInstrumentIndexById.end())
    {
        selectInstrumentMenuItem(mappedIndex->second);
        return;
    }

    if (selectedId == kMpcSampleTrackComboId)
    {
        selectedInstrumentId = "mpc_pads";
        rebuildInstrumentCombo(false);
        setSelectedInstrument(selectedInstrumentId);
        listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
        syncToProjectState();
        return;
    }

    if (selectedId == kSearchMenuResultId)
    {
        if (!selectedInstrumentId.isEmpty())
            setSelectedInstrument(selectedInstrumentId);
        showInstrumentSearchDialog();
        return;
    }

    if (selectedId == kBrowseInstrumentsComboId)
    {
        if (!selectedInstrumentId.isEmpty())
            setSelectedInstrument(selectedInstrumentId);
        showInstrumentBrowserMenu();
        return;
    }

    if (selectedId == kGeneratedMidiDisplayComboId)
    {
        // Restore this track's original song GM SoundFont instrument
        juce::String gmId = selectedInstrumentId;
        if (!isGeneratedMidiInstrumentId(gmId))
        {
            const bool isDrum = boundTrackNode.isValid()
                && boundTrackNode.hasProperty(Project::IDs::midiChannel)
                && (int)boundTrackNode.getProperty(Project::IDs::midiChannel) == 9;
            if (isDrum)
            {
                gmId = "midi:drums";
            }
            else if (boundTrackNode.isValid() && boundTrackNode.hasProperty(Project::IDs::midiProgram))
            {
                gmId = "gm_program:" + juce::String((int)boundTrackNode.getProperty(Project::IDs::midiProgram));
            }
            else
            {
                const auto midiName = boundTrackNode.isValid()
                    ? boundTrackNode.getProperty(Project::IDs::midiInstrumentName).toString()
                    : juce::String("Acoustic Grand Piano");
                gmId = "gm_program:" + midiName;
            }
        }
        selectedInstrumentId = gmId;
        rebuildInstrumentCombo();
        setSelectedInstrument(selectedInstrumentId);
        listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
        syncToProjectState();
        return;
    }
    
    // Handle special SoundFont loading options
    if (selectedId == kLoadSf2ComboId)
    {
        listeners.call(&Listener::trackLoadSF2Requested, this);
        // Reset combo to previous selection
        if (!selectedInstrumentId.isEmpty())
            setSelectedInstrument(selectedInstrumentId);
        return;
    }
    else if (selectedId == kLoadSfzComboId)
    {
        listeners.call(&Listener::trackLoadSFZRequested, this);
        // Reset combo to previous selection
        if (!selectedInstrumentId.isEmpty())
            setSelectedInstrument(selectedInstrumentId);
        return;
    }

    if (selectedId >= kInstrumentMenuItemBaseId && selectedId < kLoadSf2ComboId)
    {
        selectInstrumentMenuItem(selectedId - kInstrumentMenuItemBaseId);
        return;
    }
}

void TrackHeaderComponent::setSelectedInstrument(const juce::String& instrumentId)
{
    const bool changed = (selectedInstrumentId != instrumentId);
    selectedInstrumentId = instrumentId;

    if (instrumentId == "mpc_pads")
    {
        if (instrumentCombo.indexOfItemId(kMpcSampleTrackComboId) < 0 && changed)
        {
            rebuildInstrumentCombo();
            return;
        }
        instrumentCombo.setSelectedId(kMpcSampleTrackComboId, juce::dontSendNotification);
        repaint();
        return;
    }

    if (isDefaultInstrumentId(instrumentId))
    {
        if (instrumentCombo.indexOfItemId(kDefaultInstrumentComboId) < 0 && changed)
        {
            rebuildInstrumentCombo();
            return;
        }
        if (compactComboInstrumentIndexById.count(kDefaultInstrumentComboId) > 0)
            instrumentCombo.setSelectedId(kDefaultInstrumentComboId, juce::dontSendNotification);
        if (changed)
            repaint();
        return;
    }

    if (isGeneratedMidiInstrumentId(instrumentId))
    {
        if (instrumentCombo.indexOfItemId(kGeneratedMidiDisplayComboId) < 0 && changed)
        {
            rebuildInstrumentCombo();
            return;
        }
        instrumentCombo.setSelectedId(kGeneratedMidiDisplayComboId, juce::dontSendNotification);
        if (changed)
            repaint();
        return;
    }

    if (!instrumentId.isEmpty())
    {
        if (changed || instrumentCombo.indexOfItemId(kCurrentInstrumentComboId) < 0)
        {
            if (changed)
            {
                rebuildInstrumentCombo();
                return;
            }
        }
        instrumentCombo.setSelectedId(kCurrentInstrumentComboId, juce::dontSendNotification);
        return;
    }
    
    // If not found, select default
    if (compactComboInstrumentIndexById.count(kDefaultInstrumentComboId) > 0)
        instrumentCombo.setSelectedId(kDefaultInstrumentComboId, juce::dontSendNotification);
}

void TrackHeaderComponent::showInstrumentBrowserMenu()
{
    if (!sharedCatalog)
        sharedCatalog = getDefaultSharedCatalog();

    juce::PopupMenu menu;
    menu.addItem(kSearchMenuResultId, "Search Instruments...");
    menu.addSeparator();

    appendMultiLayerCatalogSubmenus(menu, *sharedCatalog, selectedInstrumentId, kInstrumentMenuItemBaseId);

    juce::Component::SafePointer<TrackHeaderComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetComponent(&instrumentCombo)
        .withMinimumWidth(240),
        [safeThis](int result) mutable {
            if (safeThis == nullptr || result == 0)
                return;

            if (result == kSearchMenuResultId)
            {
                safeThis->showInstrumentSearchDialog();
                return;
            }

            if (result >= kInstrumentMenuItemBaseId && result < kLoadSf2ComboId)
                safeThis->selectInstrumentMenuItem(result - kInstrumentMenuItemBaseId);
        });
}

void TrackHeaderComponent::showInstrumentSearchDialog()
{
    auto* dialog = new juce::AlertWindow("Search Instruments",
        "Enter part of an instrument name or category. Multiple words narrow the search.",
        juce::MessageBoxIconType::QuestionIcon,
        this);

    dialog->addTextEditor("query", "", "Search:");
    dialog->addButton("Search", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<TrackHeaderComponent> safeThis(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, dialog](int result) mutable {
            if (result == 1 && safeThis != nullptr)
            {
                auto query = dialog->getTextEditorContents("query").trim();
                if (query.isNotEmpty())
                    safeThis->showInstrumentSearchResults(query);
                else
                    safeThis->showInstrumentBrowserMenu();
            }
        }), true);
}

void TrackHeaderComponent::showInstrumentSearchResults(const juce::String& query)
{
    if (!sharedCatalog)
        sharedCatalog = getDefaultSharedCatalog();
    const auto& catalogItems = sharedCatalog->items;

    juce::StringArray tokens;
    tokens.addTokens(query.toLowerCase(), " \t\r\n", "\"'");
    tokens.removeEmptyStrings();

    std::map<juce::String, std::vector<int>> matchesByCategory;
    int totalMatches = 0;

    for (int i = 0; i < (int)catalogItems.size(); ++i)
    {
        const auto& item = catalogItems[(size_t)i];
        if (!isBrowseCatalogItem(item))
            continue;

        const auto haystack = (item.name + " " + item.category + " " + item.collection).toLowerCase();
        bool matches = true;
        for (const auto& token : tokens)
        {
            if (!haystack.contains(token))
            {
                matches = false;
                break;
            }
        }

        if (!matches)
            continue;

        ++totalMatches;
        if (totalMatches <= kMaxSearchResults)
            matchesByCategory[displayCategoryOrOther(item.category)].push_back(i);
    }

    juce::PopupMenu menu;
    menu.addItem(kSearchMenuResultId, "Search Again...");
    menu.addSeparator();

    const auto shownMatches = juce::jmin(totalMatches, kMaxSearchResults);
    menu.addItem(kSearchMenuResultId + 3, searchSummaryLabel(query, shownMatches, totalMatches), false, false);

    if (totalMatches == 0)
    {
        menu.addItem(kSearchMenuResultId + 1, "No matching instruments", false, false);
    }
    else
    {
        for (const auto& [category, itemIndexes] : matchesByCategory)
        {
            juce::PopupMenu categoryMenu;
            for (const auto itemIndex : itemIndexes)
            {
                const auto& item = catalogItems[(size_t)itemIndex];
                categoryMenu.addItem(kInstrumentMenuItemBaseId + itemIndex,
                                     item.name,
                                     true,
                                     item.id == selectedInstrumentId);
            }

            menu.addSubMenu(category, categoryMenu, true);
        }

        if (totalMatches > kMaxSearchResults)
        {
            menu.addSeparator();
            menu.addItem(kSearchMenuResultId + 2,
                         "Refine search to see more than " + juce::String(kMaxSearchResults) + " matches",
                         false,
                         false);
        }
    }

    juce::Component::SafePointer<TrackHeaderComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetComponent(&instrumentCombo)
        .withMinimumWidth(260),
        [safeThis](int result) mutable {
            if (safeThis == nullptr || result == 0)
                return;

            if (result == kSearchMenuResultId)
            {
                safeThis->showInstrumentSearchDialog();
                return;
            }

            if (result >= kInstrumentMenuItemBaseId)
                safeThis->selectInstrumentMenuItem(result - kInstrumentMenuItemBaseId);
        });
}

void TrackHeaderComponent::selectInstrumentMenuItem(int instrumentItemIndex)
{
    if (!sharedCatalog)
        sharedCatalog = getDefaultSharedCatalog();
    if (instrumentItemIndex < 0 || instrumentItemIndex >= (int)sharedCatalog->items.size())
        return;

    const auto& item = sharedCatalog->items[(size_t)instrumentItemIndex];
    if (item.id.isEmpty() || isGeneratedMidiInstrumentId(item.id))
        return;

    selectedInstrumentId = item.id;
    rebuildInstrumentCombo(false);
    setSelectedInstrument(selectedInstrumentId);
    listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
    syncToProjectState();
}

int TrackHeaderComponent::findInstrumentItemIndex(const juce::String& instrumentId) const
{
    if (instrumentId.isEmpty() || !sharedCatalog)
        return -1;

    const auto it = sharedCatalog->indexById.find(instrumentId.toStdString());
    return it != sharedCatalog->indexById.end() ? it->second : -1;
}

juce::String TrackHeaderComponent::currentInstrumentDisplayName() const
{
    if (selectedInstrumentId == "mpc_pads")
        return "MPC Sample Track";

    if (isGeneratedMidiInstrumentId(selectedInstrumentId))
    {
        const auto generatedMidiInstrumentName = boundTrackNode.isValid()
            ? boundTrackNode.getProperty(Project::IDs::midiInstrumentName).toString()
            : juce::String();
        return generatedMidiInstrumentName.isNotEmpty()
            ? (generatedMidiInstrumentName + " (GM)")
            : (selectedInstrumentId.fromFirstOccurrenceOf(":", false, false) + " (GM)");
    }

    const auto index = findInstrumentItemIndex(selectedInstrumentId);
    if (index >= 0 && sharedCatalog && index < (int)sharedCatalog->items.size())
        return sharedCatalog->items[(size_t)index].name;

    if (isDefaultInstrumentId(selectedInstrumentId) || selectedInstrumentId.isEmpty())
        return "Default (Sine)";

    if (selectedInstrumentId.startsWith("sample:"))
    {
        const auto samplePath = selectedInstrumentId.fromFirstOccurrenceOf(":", false, false);
        auto sampleName = juce::File(samplePath).getFileNameWithoutExtension();
        if (sampleName.isNotEmpty())
            return sampleName;
    }

    return selectedInstrumentId;
}

//==============================================================================
// TrackListComponent
//==============================================================================

TrackListComponent::TrackListComponent()
{
    viewport.setViewedComponent(&contentComponent, false);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);
    
    // MPC-style section headers
    midiSectionHeader = std::make_unique<TrackSectionHeader>("MIDI", juce::Colour(0xFF00D4AA));
    contentComponent.addAndMakeVisible(*midiSectionHeader);
    
    audioSectionHeader = std::make_unique<TrackSectionHeader>("AUDIO", juce::Colour(0xFF2196F3));
    contentComponent.addAndMakeVisible(*audioSectionHeader);
    audioSectionHeader->setVisible(false);  // Hidden until we have audio tracks
    
    // Add track button - clean DAW style
    addTrackButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    addTrackButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    addTrackButton.setTooltip("Add a new MIDI track");
    addTrackButton.onClick = [this]() {
        addTrack(TrackType::MIDI);
    };
    addAndMakeVisible(addTrackButton);
    
    // Create default tracks
    setTrackCount(4);
}

TrackListComponent::~TrackListComponent()
{
    for (auto* header : trackHeaders)
        header->removeListener(this);
}

//==============================================================================
void TrackListComponent::setTrackCount(int count)
{
    // Remove excess
    while (trackHeaders.size() > count)
    {
        trackHeaders.getLast()->removeListener(this);
        trackHeaders.removeLast();
    }
    
    // Add new tracks
    while (trackHeaders.size() < count)
    {
        int index = trackHeaders.size();
        auto* header = trackHeaders.add(new TrackHeaderComponent(index));
        header->setTrackColour(getNextTrackColour());
        header->addListener(this);
        contentComponent.addAndMakeVisible(header);
        
        // Attach shared pre-built instrument catalog in O(1)
        if (sharedCatalog)
            header->setSharedInstrumentCatalog(sharedCatalog);
    }
    
    updateLayout();
    listeners.call(&Listener::trackCountChanged, count);
}

void TrackListComponent::addTrack(TrackType type, const juce::String& name)
{
    int index = trackHeaders.size();
    auto* header = trackHeaders.add(new TrackHeaderComponent(index));
    header->setTrackType(type);
    header->setTrackColour(getNextTrackColour());
    
    if (name.isNotEmpty())
        header->setTrackName(name);
    else
        header->setTrackName("Track " + juce::String(index + 1));
    
    header->addListener(this);
    contentComponent.addAndMakeVisible(header);
    
    // Attach shared pre-built instrument catalog in O(1)
    if (sharedCatalog)
        header->setSharedInstrumentCatalog(sharedCatalog);
    
    // Also add to project state if bound
    if (projectState)
    {
        // getTrackNode will create the track if it doesn't exist
        auto trackNode = projectState->getTrackNode(index);
        if (trackNode.isValid())
        {
            // Set the track name in the project state
            trackNode.setProperty(Project::IDs::name, header->getTrackName(), nullptr);
            header->bindToTrackNode(trackNode);
        }
    }
    
    updateLayout();
    listeners.call(&Listener::trackCountChanged, trackHeaders.size());
}

void TrackListComponent::duplicateTrack(int index)
{
    if (index < 0 || index >= trackHeaders.size())
        return;

    auto* src = trackHeaders[index];
    const auto newName = src->getTrackName() + " Copy";
    const auto srcColour = src->getTrackColour();
    const auto srcInst = src->getSelectedInstrumentId();
    const auto srcType = src->getTrackType();

    addTrack(srcType, newName);
    const int newIdx = trackHeaders.size() - 1;
    if (auto* dup = getTrackHeader(newIdx))
    {
        dup->setTrackColour(srcColour);
        if (srcInst.isNotEmpty())
            dup->setSelectedInstrument(srcInst);
    }

    // Clone notes for the duplicated track if ProjectState is bound
    if (projectState != nullptr)
    {
        auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
        if (notesNode.isValid())
        {
            juce::Array<juce::ValueTree> clones;
            for (const auto& note : notesNode)
            {
                if (note.hasType(Project::IDs::NOTE)
                    && (int)note.getProperty(Project::IDs::channel, 0) == index)
                {
                    auto copy = note.createCopy();
                    copy.setProperty(Project::IDs::channel, newIdx, nullptr);
                    clones.add(copy);
                }
            }
            for (auto& c : clones)
                notesNode.addChild(c, -1, nullptr);
        }
    }

    selectTrack(newIdx);
}

void TrackListComponent::moveTrack(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= trackHeaders.size()) return;
    if (toIndex < 0 || toIndex >= trackHeaders.size()) return;
    if (fromIndex == toIndex) return;

    trackHeaders.move(fromIndex, toIndex);
    for (int i = 0; i < trackHeaders.size(); ++i)
        trackHeaders[i]->setTrackIndex(i);

    if (selectedTrackIndex == fromIndex)
        selectedTrackIndex = toIndex;
    else if (fromIndex < selectedTrackIndex && selectedTrackIndex <= toIndex)
        --selectedTrackIndex;
    else if (toIndex <= selectedTrackIndex && selectedTrackIndex < fromIndex)
        ++selectedTrackIndex;

    updateLayout();
    listeners.call(&Listener::trackOrderChanged, fromIndex, toIndex);
}

void TrackListComponent::setAllTracksExpanded(bool shouldExpand)
{
    for (auto* header : trackHeaders)
        header->setExpanded(shouldExpand);

    updateLayout();
    for (int i = 0; i < trackHeaders.size(); ++i)
        listeners.call(&Listener::trackExpandedChanged, i, shouldExpand);
}

int TrackListComponent::getTrackHeightFor(int index) const
{
    if (index >= 0 && index < trackHeaders.size() && trackHeaders[index]->isExpanded())
        return expandedTrackHeight;
    return trackHeight;
}

void TrackListComponent::removeTrack(int index)
{
    if (index >= 0 && index < trackHeaders.size())
    {
        trackHeaders[index]->removeListener(this);
        trackHeaders.remove(index);
        
        // Re-index remaining tracks
        for (int i = index; i < trackHeaders.size(); ++i)
            trackHeaders[i]->setTrackIndex(i);
        
        // Adjust selection
        if (selectedTrackIndex >= trackHeaders.size())
            selectedTrackIndex = trackHeaders.size() - 1;
        
        updateLayout();
        listeners.call(&Listener::trackCountChanged, trackHeaders.size());
    }
}

TrackHeaderComponent* TrackListComponent::getTrackHeader(int index)
{
    if (index >= 0 && index < trackHeaders.size())
        return trackHeaders[index];
    return nullptr;
}

void TrackListComponent::selectTrack(int index)
{
    if (index >= 0 && index < trackHeaders.size())
    {
        // Deselect previous
        if (selectedTrackIndex >= 0 && selectedTrackIndex < trackHeaders.size())
            trackHeaders[selectedTrackIndex]->setSelected(false);
        
        selectedTrackIndex = index;
        trackHeaders[index]->setSelected(true);
        
        listeners.call(&Listener::trackSelectionChanged, index);
    }
}

void TrackListComponent::bindToProject(Project::ProjectState& state)
{
    projectState = &state;
    
    // Get tracks from project state
    auto mixerNode = state.getMixerNode();
    juce::StringArray trackNames;
    
    for (const auto& child : mixerNode)
    {
        if (child.hasType(Project::IDs::TRACK))
            trackNames.add(child.getProperty(Project::IDs::name));
    }
    
    // If no tracks, create defaults
    if (trackNames.isEmpty())
    {
        for (int i = 0; i < 4; ++i)
            trackNames.add("Track " + juce::String(i + 1));
    }
    
    // Update track count and bind to nodes
    setTrackCount(trackNames.size());
    
    for (int i = 0; i < trackHeaders.size(); ++i)
    {
        trackHeaders[i]->setTrackName(trackNames[i]);
        
        auto trackNode = state.getTrackNode(i);
        if (trackNode.isValid())
            trackHeaders[i]->bindToTrackNode(trackNode);
    }
    
    // Select first track
    if (!trackHeaders.isEmpty())
        selectTrack(0);
}

//==============================================================================
void TrackListComponent::addListener(Listener* listener)
{
    listeners.add(listener);
}

void TrackListComponent::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
void TrackListComponent::paint(juce::Graphics& g)
{
    g.fillAll(ThemeManager::getCurrentScheme().background);
}

void TrackListComponent::resized()
{
    auto bounds = getLocalBounds();
    
    // Add track button at bottom
    addTrackButton.setBounds(bounds.removeFromBottom(28).reduced(4, 3));
    
    // Viewport takes rest
    viewport.setBounds(bounds);
    
    updateLayout();
}

//==============================================================================
void TrackListComponent::trackSelected(TrackHeaderComponent* track)
{
    selectTrack(track->getTrackIndex());
}

void TrackListComponent::trackExpandToggled(TrackHeaderComponent* track, bool expanded)
{
    updateLayout();
    listeners.call(&Listener::trackExpandedChanged, track->getTrackIndex(), expanded);
}

void TrackListComponent::trackArmToggled(TrackHeaderComponent* track, bool armed)
{
    DBG("Track " + juce::String(track->getTrackIndex() + 1) + " arm: " + (armed ? "ON" : "OFF"));
}

void TrackListComponent::trackMuteToggled(TrackHeaderComponent* track, bool muted)
{
    DBG("Track " + juce::String(track->getTrackIndex() + 1) + " mute: " + (muted ? "ON" : "OFF"));
}

void TrackListComponent::trackSoloToggled(TrackHeaderComponent* track, bool soloed)
{
    DBG("Track " + juce::String(track->getTrackIndex() + 1) + " solo: " + (soloed ? "ON" : "OFF"));
}

void TrackListComponent::trackNameChanged(TrackHeaderComponent* track, const juce::String& newName)
{
    DBG("Track " + juce::String(track->getTrackIndex() + 1) + " renamed to: " + newName);
}

void TrackListComponent::trackDeleteRequested(TrackHeaderComponent* track)
{
    int index = track->getTrackIndex();
    
    // Don't allow deleting the last track
    if (trackHeaders.size() <= 1)
    {
        DBG("Cannot delete the last track");
        return;
    }
    
    DBG("Track " + juce::String(index + 1) + " delete requested");
    removeTrack(index);
}

void TrackListComponent::trackInstrumentChanged(TrackHeaderComponent* track, const juce::String& instrumentId)
{
    int index = track->getTrackIndex();
    DBG("Track " + juce::String(index + 1) + " instrument changed to: " + instrumentId);
    listeners.call(&Listener::trackInstrumentSelected, index, instrumentId);
}

void TrackListComponent::trackLoadSF2Requested(TrackHeaderComponent* track)
{
    int index = track->getTrackIndex();
    DBG("Track " + juce::String(index + 1) + " load SF2 requested");
    listeners.call(&Listener::trackLoadSF2Requested, index);
}

void TrackListComponent::trackLoadSFZRequested(TrackHeaderComponent* track)
{
    int index = track->getTrackIndex();
    DBG("Track " + juce::String(index + 1) + " load SFZ requested");
    listeners.call(&Listener::trackLoadSFZRequested, index);
}

void TrackListComponent::trackDuplicateRequested(TrackHeaderComponent* track)
{
    if (track != nullptr)
        duplicateTrack(track->getTrackIndex());
}

void TrackListComponent::trackMoveRequested(TrackHeaderComponent* track, int delta)
{
    if (track == nullptr)
        return;
    const int fromIdx = track->getTrackIndex();
    const int toIdx = juce::jlimit(0, trackHeaders.size() - 1, fromIdx + delta);
    if (toIdx != fromIdx)
        moveTrack(fromIdx, toIdx);
}

void TrackListComponent::trackOpenPianoRollRequested(TrackHeaderComponent* track)
{
    if (track != nullptr)
        listeners.call(&Listener::trackOpenPianoRollRequested, track->getTrackIndex());
}

void TrackListComponent::trackColourChanged(TrackHeaderComponent* track, juce::Colour newColour)
{
    if (track != nullptr)
        listeners.call(&Listener::trackColourChanged, track->getTrackIndex(), newColour);
}

void TrackListComponent::rebuildSharedCatalog()
{
    sharedCatalog = TrackHeaderComponent::buildSharedInstrumentCatalog(
        availableInstruments,
        additionalInstrumentMenuItems);

    for (auto* header : trackHeaders)
        header->setSharedInstrumentCatalog(sharedCatalog);
}

void TrackListComponent::setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory)
{
    availableInstruments = byCategory;
    rebuildSharedCatalog();
}

void TrackListComponent::setAdditionalInstrumentMenuItems(const std::vector<InstrumentMenuItem>& items)
{
    additionalInstrumentMenuItems = items;
    rebuildSharedCatalog();
}

//==============================================================================
void TrackListComponent::updateLayout()
{
    int y = 0;
    int width = viewport.getWidth() - viewport.getScrollBarThickness();
    if (width <= 0) width = 240;  // Fallback width
    
    // Count MIDI and Audio tracks
    int midiCount = 0;
    int audioCount = 0;
    for (auto* header : trackHeaders)
    {
        if (header->getTrackType() == TrackType::Audio)
            audioCount++;
        else
            midiCount++;
    }
    
    // MIDI section header
    if (midiCount > 0)
    {
        midiSectionHeader->setVisible(true);
        midiSectionHeader->setBounds(0, y, width, sectionHeaderHeight);
        y += sectionHeaderHeight;
        
        for (int i = 0; i < trackHeaders.size(); ++i)
        {
            auto* header = trackHeaders[i];
            if (header->getTrackType() != TrackType::Audio)
            {
                const int h = getTrackHeightFor(i);
                header->setBounds(0, y, width, h);
                y += h;
            }
        }
    }
    
    // AUDIO section header
    if (audioCount > 0)
    {
        audioSectionHeader->setVisible(true);
        audioSectionHeader->setBounds(0, y, width, sectionHeaderHeight);
        y += sectionHeaderHeight;
        
        for (int i = 0; i < trackHeaders.size(); ++i)
        {
            auto* header = trackHeaders[i];
            if (header->getTrackType() == TrackType::Audio)
            {
                const int h = getTrackHeightFor(i);
                header->setBounds(0, y, width, h);
                y += h;
            }
        }
    }
    else
    {
        audioSectionHeader->setVisible(false);
    }
    
    contentComponent.setSize(width, y);
}

juce::Colour TrackListComponent::getNextTrackColour()
{
    int index = trackHeaders.size() % trackColours.size();
    return trackColours[index];
}

} // namespace UI
