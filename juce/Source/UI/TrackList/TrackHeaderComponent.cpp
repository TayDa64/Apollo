/*
  ==============================================================================

    TrackHeaderComponent.cpp
    
    Implementation of professional DAW-style track headers.

  ==============================================================================
*/

#include "TrackHeaderComponent.h"
#include "../Mixer/MixerFaderLaw.h"
#include "../../Audio/ApolloAnalogSynth.h"
#include "../../Audio/HybridInstrument.h"
#include "../../Audio/MpcPadSampler.h"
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
constexpr int kApolloAnalogPresetBaseId = 1001000;
constexpr int kApolloStudioPresetBaseId = 1001100;
constexpr int kInstalledVst3EmptyHintId = 1001999;
constexpr int kInstalledVst3BaseId = 1002000;
constexpr int kSavedUserKitEmptyHintId = 1002999;
constexpr int kSavedUserKitBaseId = 1003000;
constexpr int kApolloHybridFactoryBaseId = 1004000;
constexpr int kApolloHybridUserEmptyHintId = 1004499;
constexpr int kApolloHybridUserBaseId = 1004500;
constexpr int kInstrumentMenuItemBaseId = 200000;
constexpr int kMaxSearchResults = 120;

juce::File& savedUserKitsDirOverrideStorage()
{
    static juce::File overrideDir;
    return overrideDir;
}

juce::File& savedHybridInstrumentsDirOverrideStorage()
{
    static juce::File overrideDir;
    return overrideDir;
}

void appendSavedUserKitsSubmenu(
    juce::PopupMenu& targetMenu,
    const std::vector<juce::File>& savedUserKits,
    const juce::String& activeKitPath)
{
    juce::PopupMenu kitsMenu;
    if (savedUserKits.empty())
    {
        kitsMenu.addItem(kSavedUserKitEmptyHintId,
                         "(No saved kits yet - use Save Kit in Pad Deck / Chop Editor)",
                         false,
                         false);
    }
    else
    {
        const juce::File activeKitFile = activeKitPath.isNotEmpty()
            ? juce::File(activeKitPath)
            : juce::File();
        for (int i = 0; i < (int)savedUserKits.size(); ++i)
        {
            const auto& kitFile = savedUserKits[(size_t)i];
            const juce::String kitName = kitFile.getFileNameWithoutExtension().trim();
            const bool isTicked = (activeKitPath.isNotEmpty()
                                   && (kitFile.getFullPathName().equalsIgnoreCase(activeKitPath)
                                       || (activeKitFile != juce::File() && kitFile == activeKitFile)));
            kitsMenu.addItem(kSavedUserKitBaseId + i,
                             kitName.isNotEmpty() ? kitName : kitFile.getFileName(),
                             true,
                             isTicked);
        }
    }
    targetMenu.addSubMenu("Saved Sample Kits (" + juce::String((int)savedUserKits.size()) + ")",
                          kitsMenu,
                          true);
}

bool isVst3InstrumentId(const juce::String& instrumentId)
{
    return instrumentId.startsWithIgnoreCase("vst3:");
}

juce::String formatVst3DisplayName(
    const juce::String& instrumentId,
    const std::vector<std::pair<juce::String, juce::String>>& installedVst3Plugins,
    const std::shared_ptr<const SharedInstrumentCatalog>& sharedCatalog)
{
    if (!isVst3InstrumentId(instrumentId))
        return {};

    juce::String baseName;
    for (const auto& [pluginId, displayName] : installedVst3Plugins)
    {
        if (instrumentId.equalsIgnoreCase(pluginId) && displayName.trim().isNotEmpty())
        {
            baseName = displayName.trim();
            break;
        }
    }

    if (baseName.isEmpty() && sharedCatalog)
    {
        const auto it = sharedCatalog->indexById.find(instrumentId.toStdString());
        if (it != sharedCatalog->indexById.end()
            && it->second >= 0
            && it->second < (int)sharedCatalog->items.size())
        {
            baseName = sharedCatalog->items[(size_t)it->second].name.trim();
        }
    }

    if (baseName.isEmpty())
    {
        baseName = instrumentId.fromFirstOccurrenceOf(":", false, false)
                       .replaceCharacter('_', ' ')
                       .trim();
    }

    if (baseName.isEmpty())
        return "VST3 Instrument (VST3)";

    if (baseName.endsWithIgnoreCase("(VST3)"))
        return baseName;

    return baseName + " (VST3)";
}

void appendInstalledVst3Submenu(
    juce::PopupMenu& targetMenu,
    const std::vector<std::pair<juce::String, juce::String>>& installedVst3Plugins,
    const juce::String& selectedInstrumentId)
{
    juce::PopupMenu vst3Menu;
    if (installedVst3Plugins.empty())
    {
        vst3Menu.addItem(kInstalledVst3EmptyHintId,
                         "(No VST3 plugins scanned - click Scan VST3)",
                         false,
                         false);
    }
    else
    {
        for (int i = 0; i < (int)installedVst3Plugins.size(); ++i)
        {
            const auto& [pluginId, displayName] = installedVst3Plugins[(size_t)i];
            const juce::String label = displayName.trim().isNotEmpty()
                ? displayName.trim()
                : pluginId.fromFirstOccurrenceOf(":", false, false);
            vst3Menu.addItem(kInstalledVst3BaseId + i,
                             label,
                             true,
                             selectedInstrumentId.equalsIgnoreCase(pluginId));
        }
    }
    targetMenu.addSubMenu("Installed VST3 (" + juce::String((int)installedVst3Plugins.size()) + ")",
                          vst3Menu,
                          true);
}

juce::String formatApolloAnalogDisplayName(const juce::String& instrumentId)
{
    if (!mmg::ApolloAnalogSynth::isApolloAnalogId(instrumentId))
        return {};

    const auto presets = mmg::ApolloAnalogSynth::getFactoryPresets();
    for (const auto& preset : presets)
    {
        if (instrumentId.equalsIgnoreCase(preset.id))
            return preset.displayName + " (Analog)";
    }

    auto slug = instrumentId.fromFirstOccurrenceOf(":", false, false).replaceCharacter('_', ' ').trim();
    if (slug.isEmpty())
        return "Apollo Analog";
    return "Apollo Analog: " + slug;
}

void appendApolloAnalogSubmenu(juce::PopupMenu& targetMenu, const juce::String& selectedInstrumentId)
{
    const auto presets = mmg::ApolloAnalogSynth::getFactoryPresets();
    juce::PopupMenu analogMenu;
    for (int i = 0; i < (int)presets.size(); ++i)
    {
        const auto& preset = presets[(size_t)i];
        const juce::String label = preset.displayName + " [" + preset.family + "]";
        analogMenu.addItem(kApolloAnalogPresetBaseId + i,
                           label,
                           true,
                           selectedInstrumentId.equalsIgnoreCase(preset.id));
    }
    targetMenu.addSubMenu("Apollo Analog (" + juce::String((int)presets.size()) + ")", analogMenu, true);
}

bool isApolloStudioId(const juce::String& instrumentId)
{
    return instrumentId.startsWithIgnoreCase("studio:");
}

juce::String formatApolloStudioDisplayName(const juce::String& instrumentId)
{
    if (!isApolloStudioId(instrumentId))
        return {};

    const auto presets = mmg::ApolloAnalogSynth::getStudioPresets();
    for (const auto& preset : presets)
    {
        if (instrumentId.equalsIgnoreCase(preset.id))
            return preset.displayName + " (Studio)";
    }

    auto slug = instrumentId.fromFirstOccurrenceOf(":", false, false).replaceCharacter('_', ' ').trim();
    if (slug.isEmpty())
        return "Apollo Studio";
    return slug + " (Studio)";
}

void appendApolloStudioSubmenu(juce::PopupMenu& targetMenu, const juce::String& selectedInstrumentId)
{
    const auto presets = mmg::ApolloAnalogSynth::getStudioPresets();

    struct StudioGroupSpec
    {
        mmg::SynthEngineType engine;
        const char* title;
    };
    static const StudioGroupSpec kGroups[] = {
        { mmg::SynthEngineType::FmElectricPiano, "FM / Electric Piano" },
        { mmg::SynthEngineType::WaveguidePluck,  "Waveguide Pluck" },
        { mmg::SynthEngineType::PhysicalDrumKit, "Physical Drums" },
        { mmg::SynthEngineType::FormantEnsemble, "Ensemble" },
        { mmg::SynthEngineType::VirtualAnalog,   "808 Bass" }
    };

    juce::PopupMenu studioMenu;
    for (const auto& grp : kGroups)
    {
        juce::PopupMenu sub;
        int count = 0;
        for (int i = 0; i < (int)presets.size(); ++i)
        {
            const auto& preset = presets[(size_t)i];
            if (preset.engineType != grp.engine)
                continue;
            const juce::String label = preset.displayName + " [" + preset.family + "]";
            sub.addItem(kApolloStudioPresetBaseId + i,
                        label,
                        true,
                        selectedInstrumentId.equalsIgnoreCase(preset.id));
            ++count;
        }
        if (count > 0)
            studioMenu.addSubMenu(juce::String(grp.title) + " (" + juce::String(count) + ")", sub, true);
    }

    targetMenu.addSubMenu("Apollo Studio (" + juce::String((int)presets.size()) + ")", studioMenu, true);
}

juce::String formatApolloHybridDisplayName(
    const juce::String& instrumentId,
    const std::vector<TrackHeaderComponent::SavedHybridInstrumentEntry>& savedUserPatches)
{
    for (const auto& entry : savedUserPatches)
    {
        if (entry.id.equalsIgnoreCase(instrumentId) && entry.displayName.isNotEmpty())
            return entry.displayName;
    }

    const auto& overrideDir = savedHybridInstrumentsDirOverrideStorage();
    const auto userDir = overrideDir.isDirectory()
        ? overrideDir
        : mmg::HybridInstrumentPatch::getDefaultInstrumentsDir();
    if (const auto resolved = mmg::HybridInstrumentPatch::resolveById(instrumentId, userDir))
    {
        if (resolved->displayName.isNotEmpty())
            return resolved->displayName;
    }

    auto slug = instrumentId.fromFirstOccurrenceOf(":", false, false).replaceCharacter('_', ' ').trim();
    if (slug.isEmpty())
        return "Apollo Hybrid";
    return slug;
}

void appendApolloHybridSubmenu(
    juce::PopupMenu& targetMenu,
    const std::vector<TrackHeaderComponent::SavedHybridInstrumentEntry>& savedUserPatches,
    const juce::String& selectedInstrumentId)
{
    const auto factoryPatches = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
    juce::PopupMenu hybridMenu;

    hybridMenu.addSectionHeader("My Custom Instruments (.apollo_inst)");
    if (savedUserPatches.empty())
    {
        hybridMenu.addItem(kApolloHybridUserEmptyHintId,
                           "(No saved custom instruments yet - click Design to create one)",
                           false,
                           false);
    }
    else
    {
        for (int i = 0; i < (int)savedUserPatches.size(); ++i)
        {
            const auto& entry = savedUserPatches[(size_t)i];
            const juce::String label = entry.family.isNotEmpty()
                ? (entry.displayName + " [" + entry.family + "]")
                : entry.displayName;
            hybridMenu.addItem(kApolloHybridUserBaseId + i,
                               label,
                               true,
                               selectedInstrumentId.equalsIgnoreCase(entry.id));
        }
    }

    hybridMenu.addSeparator();
    hybridMenu.addSectionHeader("Built-In Hybrid Archetypes (" + juce::String((int)factoryPatches.size()) + ")");
    for (int i = 0; i < (int)factoryPatches.size(); ++i)
    {
        const auto& preset = factoryPatches[(size_t)i];
        const juce::String label = preset.displayName + " [" + preset.family + "]";
        hybridMenu.addItem(kApolloHybridFactoryBaseId + i,
                           label,
                           true,
                           selectedInstrumentId.equalsIgnoreCase(preset.id));
    }

    const int totalCount = (int)savedUserPatches.size() + (int)factoryPatches.size();
    targetMenu.addSubMenu("Apollo Hybrid & Custom (" + juce::String(totalCount) + ")", hybridMenu, true);
}

// Audio input selector ComboBox IDs
constexpr int kAudioInputMonoBaseId = 100;   // 100 + channelIndex (0..15)
constexpr int kAudioInputStereoBaseId = 200; // 200 + channelIndex (0..14)
constexpr int kAudioInputRetryId = 900;      // Explicit manual retry / open audio input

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
    for (const auto& preset : mmg::ApolloAnalogSynth::getFactoryPresets())
    {
        InstrumentMenuItem analogItem;
        analogItem.id = preset.id;
        analogItem.name = preset.displayName + " (Analog)";
        analogItem.category = preset.family;
        analogItem.collection = "Apollo Analog";
        appendIfUnique(analogItem);
    }
    for (const auto& preset : mmg::ApolloAnalogSynth::getStudioPresets())
    {
        InstrumentMenuItem studioItem;
        studioItem.id = preset.id;
        studioItem.name = preset.displayName + " (Studio)";
        studioItem.category = preset.family;
        studioItem.collection = "Apollo Studio";
        appendIfUnique(studioItem);
    }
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
            || item.id.startsWith("gm_program:") || item.id.startsWith("midi:")
            || mmg::ApolloAnalogSynth::isApolloStudioSynthId(item.id))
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

    // Compact "UI" button for native VST3 plugin editor (shown ONLY when vst3: instrument is active)
    pluginEditorButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.withAlpha(0.28f));
    pluginEditorButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
    pluginEditorButton.setTooltip("Open/Close Plugin Editor");
    pluginEditorButton.setWantsKeyboardFocus(false);
    pluginEditorButton.onClick = [this]() {
        listeners.call(&Listener::trackOpenPluginEditorRequested, this);
    };
    pluginEditorButton.setVisible(false);
    addChildComponent(pluginEditorButton);

    // Compact "SYN" button for Studio Synth Controls (shown ONLY when analog:* or studio:* is active)
    synthInspectorButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAmber.withAlpha(0.28f));
    synthInspectorButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAmber);
    synthInspectorButton.getProperties().set("fontSize", 10.5f);
    synthInspectorButton.setTooltip("Open/Close Studio Synth Controls");
    synthInspectorButton.setWantsKeyboardFocus(false);
    synthInspectorButton.onClick = [this]() {
        listeners.call(&Listener::trackOpenSynthInspectorRequested, this);
    };
    synthInspectorButton.setVisible(false);
    addChildComponent(synthInspectorButton);

    // Hardware Input selector (shown ONLY on Audio Tracks)
    inputCombo.setTextWhenNothingSelected("In 1 (Mono)");
    inputCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    inputCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    inputCombo.setColour(juce::ComboBox::outlineColourId, juce::Colour(0xFF2196F3).withAlpha(0.55f));
    inputCombo.setColour(juce::ComboBox::focusedOutlineColourId, juce::Colour(0xFF2196F3));
    inputCombo.setColour(juce::ComboBox::arrowColourId, juce::Colour(0xFF2196F3));
    inputCombo.setTooltip("Select Mono or Stereo hardware audio input channel");
    inputCombo.onBeforeShowPopup = [this]() { rebuildInputCombo(); };
    inputCombo.onChange = [this]() { onInputComboChanged(); };
    inputCombo.setVisible(false);
    addChildComponent(inputCombo);

    // Quick live Vocal FX insert rack button (shown ONLY on Audio Tracks)
    fxButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF7B1FA2).withAlpha(0.32f));
    fxButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFE1BEE7));
    fxButton.setTooltip("Open Live Vocal FX Insert Chain for this Audio Track");
    fxButton.setWantsKeyboardFocus(false);
    fxButton.onClick = [this]() {
        listeners.call(&Listener::trackOpenFxChainRequested, this);
    };
    fxButton.setVisible(false);
    addChildComponent(fxButton);

    // Compact "+ Audio" import button (shown ONLY on Audio Tracks)
    importAudioButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF2196F3).withAlpha(0.24f));
    importAudioButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF90CAF9));
    importAudioButton.setTooltip("Import Audio File... (.wav, .aif, .aiff, .flac, .mp3, .ogg)");
    importAudioButton.setWantsKeyboardFocus(false);
    importAudioButton.onClick = [this]() {
        listeners.call(&Listener::trackImportAudioRequested, this);
    };
    importAudioButton.setVisible(false);
    addChildComponent(importAudioButton);
    
    // Inline expand/collapse toggle for hybrid Clip <-> Piano Roll (or Audio Controls) editing
    expandButton.setButtonText(">");
    expandButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    expandButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    expandButton.setTooltip("Expand / collapse inline Piano Roll (double-click clip also toggles)");
    expandButton.setWantsKeyboardFocus(false);
    expandButton.onClick = [this]() {
        setExpanded(!expanded);
        listeners.call(&Listener::trackExpandToggled, this, expanded);
    };
    addAndMakeVisible(expandButton);
    
    // Arm button (visible on ALL tracks: Audio + MIDI/Sample Pad)
    armButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    armButton.setColour(juce::TextButton::buttonOnColourId, AppColours::error);
    armButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    armButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    armButton.setClickingTogglesState(true);
    armButton.setTooltip("Record Arm MIDI / Sample Pad Track [R]");
    armButton.setWantsKeyboardFocus(false);
    armButton.onClick = [this]() {
        if (trackType == TrackType::Audio)
        {
            armed = armButton.getToggleState();
            if (boundTrackNode.isValid())
                boundTrackNode.setProperty(Project::IDs::armed, armed, nullptr);
            listeners.call(&Listener::trackArmToggled, this, armed);
        }
        else
        {
            const bool nextState = armButton.getToggleState();
            midiRecordArmed = nextState;
            if (nextState && midiOverdubArmed)
            {
                midiOverdubArmed = false;
                overdubButton.setToggleState(false, juce::dontSendNotification);
            }
            listeners.call(&Listener::trackArmToggled, this, nextState);
        }
        repaint();
    };
    addAndMakeVisible(armButton);

    // Overdub button (visible ONLY on MIDI / Sample Pad tracks)
    overdubButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    overdubButton.setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAmber);
    overdubButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    overdubButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    overdubButton.getProperties().set("fontSize", 9.5f);
    overdubButton.setClickingTogglesState(true);
    overdubButton.setTooltip("Overdub Arm MIDI / Sample Pad Track [OVR]");
    overdubButton.setWantsKeyboardFocus(false);
    overdubButton.onClick = [this]() {
        if (trackType == TrackType::Audio)
            return;
        const bool nextOverdub = overdubButton.getToggleState();
        midiOverdubArmed = nextOverdub;
        if (nextOverdub && midiRecordArmed)
        {
            midiRecordArmed = false;
            armButton.setToggleState(false, juce::dontSendNotification);
        }
        listeners.call(&Listener::trackOverdubToggled, this, nextOverdub);
        repaint();
    };
    addAndMakeVisible(overdubButton);

    // Input Monitor cycling pill button (Off -> Auto -> In -> Off, shown ONLY on Audio Tracks)
    monitorButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    monitorButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    monitorButton.setWantsKeyboardFocus(false);
    monitorButton.onClick = [this]() {
        const int nextMode = (monitorMode + 1) % 3;
        setMonitorMode(nextMode);
        if (boundTrackNode.isValid())
            boundTrackNode.setProperty(Project::IDs::monitorMode, monitorMode, nullptr);
        listeners.call(&Listener::trackMonitorModeChanged, this, monitorMode);
    };
    monitorButton.setVisible(false);
    addChildComponent(monitorButton);
    updateMonitorButtonAppearance();
    rebuildInputCombo();
    
    // Mute button
    muteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    muteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning);
    muteButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    muteButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    muteButton.setClickingTogglesState(true);
    muteButton.setTooltip("Mute track");
    muteButton.setWantsKeyboardFocus(false);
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
    soloButton.setWantsKeyboardFocus(false);
    soloButton.onClick = [this]() {
        soloed = soloButton.getToggleState();
        listeners.call(&Listener::trackSoloToggled, this, soloed);
        syncToProjectState();
    };
    addAndMakeVisible(soloButton);

    // Inline mini Volume slider (logarithmic -inf .. +12 dB mapped via MixerFaderLaw)
    volumeSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeSlider.setRange(0.0, 1.0, 0.0);
    volumeSlider.setValue((double)MixerFaderLaw::linearToNormalized(0.8f), juce::dontSendNotification);
    volumeSlider.setDoubleClickReturnValue(true, (double)MixerFaderLaw::kUnityNormalized);
    volumeSlider.setScrollWheelEnabled(false);
    volumeSlider.setWantsKeyboardFocus(false);
    volumeSlider.setColour(juce::Slider::trackColourId, AppColours::primary);
    volumeSlider.setColour(juce::Slider::thumbColourId, AppColours::primaryLight);
    volumeSlider.setTooltip("Track Volume (" + MixerFaderLaw::formatDbLabel(0.8f) + ", double-click for 0.0 dB)");
    volumeSlider.onValueChange = [this]() {
        const float linearGain = MixerFaderLaw::normalizedToLinear((float)volumeSlider.getValue());
        if (!masterWavBypassed)
            volumeSlider.setTooltip("Track Volume (" + MixerFaderLaw::formatDbLabel(linearGain) + ", double-click for 0.0 dB)");
        if (boundTrackNode.isValid())
            boundTrackNode.setProperty(Project::IDs::volume, linearGain, nullptr);
    };
    addAndMakeVisible(volumeSlider);

    // Inline mini Pan knob
    panSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    panSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    panSlider.setRange(-1.0, 1.0, 0.01);
    panSlider.setValue(0.0, juce::dontSendNotification);
    panSlider.setDoubleClickReturnValue(true, 0.0);
    panSlider.setScrollWheelEnabled(false);
    panSlider.setWantsKeyboardFocus(false);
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
    if (trackType != type)
    {
        trackType = type;
        if (trackType == TrackType::Audio && masterWavBypassed)
            setMasterWavBypassed(false);
        updateControlsForTrackType();
        resized();
        repaint();
    }
    else
    {
        if (trackType == TrackType::Audio && masterWavBypassed)
            setMasterWavBypassed(false);
        updateControlsForTrackType();
    }
}

void TrackHeaderComponent::updateControlsForTrackType()
{
    const bool isAudio = (trackType == TrackType::Audio);
    instrumentCombo.setVisible(!isAudio);
    inputCombo.setVisible(isAudio);
    fxButton.setVisible(isAudio);
    importAudioButton.setVisible(isAudio);
    armButton.setVisible(true);
    overdubButton.setVisible(!isAudio);
    monitorButton.setVisible(isAudio);

    armButton.setTooltip(isAudio
        ? "Record Arm Audio Track [R]"
        : "Record Arm MIDI / Sample Pad Track [R]");
    armButton.setToggleState(isAudio ? armed : midiRecordArmed, juce::dontSendNotification);
    overdubButton.setToggleState(isAudio ? false : midiOverdubArmed, juce::dontSendNotification);

    expandButton.setTooltip(isAudio
        ? "Expand / collapse tall Audio Waveform & Input Trim / HPF / Phase controls"
        : "Expand / collapse inline Piano Roll (double-click clip also toggles)");

    if (isAudio)
    {
        updateMonitorButtonAppearance();
        rebuildInputCombo();
    }
    updatePluginEditorButtonVisibility();
    updateSynthInspectorButtonVisibility();
}

void TrackHeaderComponent::updatePluginEditorButtonVisibility()
{
    const bool shouldShow = (trackType != TrackType::Audio)
        && isVst3InstrumentId(selectedInstrumentId);
    if (pluginEditorButton.isVisible() != shouldShow)
    {
        pluginEditorButton.setVisible(shouldShow);
        resized();
        repaint();
    }
}

void TrackHeaderComponent::updateSynthInspectorButtonVisibility()
{
    const bool shouldShow = (trackType != TrackType::Audio)
        && (mmg::ApolloAnalogSynth::isApolloStudioSynthId(selectedInstrumentId)
            || mmg::HybridInstrumentPatch::isHybridInstrumentId(selectedInstrumentId));
    if (synthInspectorButton.isVisible() != shouldShow)
    {
        synthInspectorButton.setVisible(shouldShow);
        resized();
        repaint();
    }
}

void TrackHeaderComponent::setMonitorMode(int mode)
{
    monitorMode = juce::jlimit(0, 2, mode);
    updateMonitorButtonAppearance();
    repaint();
}

void TrackHeaderComponent::updateMonitorButtonAppearance()
{
    if (monitorMode == 0)
    {
        monitorButton.setButtonText("I");
        monitorButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        monitorButton.setColour(juce::TextButton::textColourOffId, AppColours::textDisabled);
        monitorButton.setTooltip("Input Monitor: Off (click to cycle Off -> Auto -> In)");
    }
    else if (monitorMode == 1)
    {
        monitorButton.setButtonText("I:A");
        monitorButton.setColour(juce::TextButton::buttonColourId, AppColours::warning.withAlpha(0.28f));
        monitorButton.setColour(juce::TextButton::textColourOffId, AppColours::warning.brighter(0.25f));
        monitorButton.setTooltip("Input Monitor: Auto - live mic heard when Armed & stopped/recording (click to cycle)");
    }
    else
    {
        monitorButton.setButtonText("I:In");
        monitorButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF2196F3));
        monitorButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
        monitorButton.setTooltip("Input Monitor: In - always monitor live hardware input (click to cycle)");
    }
}

void TrackHeaderComponent::setAudioInput(int channelIndex, bool isStereo)
{
    inputChannelIndex = juce::jmax(0, channelIndex);
    stereoInput = isStereo;
    rebuildInputCombo();
}

void TrackHeaderComponent::setMasterWavBypassed(bool bypassed)
{
    const bool effective = bypassed && (trackType != TrackType::Audio);
    if (masterWavBypassed == effective)
        return;

    masterWavBypassed = effective;
    if (masterWavBypassed)
    {
        volumeSlider.setAlpha(0.45f);
        volumeSlider.setColour(juce::Slider::trackColourId, AppColours::textDisabled.withAlpha(0.55f));
        volumeSlider.setColour(juce::Slider::thumbColourId, AppColours::textSecondary.withAlpha(0.65f));
        volumeSlider.setTooltip("Track faders active in Live Mix mode - move any fader to switch to Live Mix");

        panSlider.setAlpha(0.45f);
        panSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::textDisabled.withAlpha(0.55f));
        panSlider.setColour(juce::Slider::thumbColourId, AppColours::textSecondary.withAlpha(0.65f));
        panSlider.setTooltip("Track faders active in Live Mix mode - move any fader to switch to Live Mix");
    }
    else
    {
        volumeSlider.setAlpha(1.0f);
        volumeSlider.setColour(juce::Slider::trackColourId, AppColours::primary);
        volumeSlider.setColour(juce::Slider::thumbColourId, AppColours::primaryLight);
        const float linearGain = MixerFaderLaw::normalizedToLinear((float)volumeSlider.getValue());
        volumeSlider.setTooltip("Track Volume (" + MixerFaderLaw::formatDbLabel(linearGain) + ", double-click for 0.0 dB)");

        panSlider.setAlpha(1.0f);
        panSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::accent);
        panSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        panSlider.setTooltip("Track Pan L/R (double-click to center)");
    }
    volumeSlider.repaint();
    panSlider.repaint();
    repaint();
}

void TrackHeaderComponent::setTakeInfo(int newTakeCount, int newActiveTakeOneBased, const std::vector<int>& newTakeRatings)
{
    const int clampedCount = juce::jmax(0, newTakeCount);
    const int clampedActive = (clampedCount > 0)
        ? juce::jlimit(1, clampedCount, newActiveTakeOneBased > 0 ? newActiveTakeOneBased : 1)
        : 0;

    std::vector<int> normalizedRatings;
    normalizedRatings.reserve((size_t)clampedCount);
    for (int i = 0; i < clampedCount; ++i)
    {
        int r = 0;
        if ((size_t)i < newTakeRatings.size())
            r = (newTakeRatings[(size_t)i] > 0) ? 1 : ((newTakeRatings[(size_t)i] < 0) ? -1 : 0);
        normalizedRatings.push_back(r);
    }

    const bool layoutChanged = (takeCount != clampedCount);
    const bool stateChanged = layoutChanged || (activeTakeNumber != clampedActive) || (takeRatings != normalizedRatings);
    if (!stateChanged)
        return;

    takeCount = clampedCount;
    activeTakeNumber = clampedActive;
    takeRatings = std::move(normalizedRatings);
    if (hoveredTakePillIndex >= takeCount)
        hoveredTakePillIndex = -1;

    if (layoutChanged)
        resized();
    repaint();
}

juce::Rectangle<int> TrackHeaderComponent::getTakePillBounds(int oneBasedTakeNumber) const
{
    const int idx = oneBasedTakeNumber - 1;
    if (idx >= 0 && idx < (int)takePillBounds.size())
        return takePillBounds[(size_t)idx];
    return {};
}

int TrackHeaderComponent::hitTestTakePill(juce::Point<int> pos) const
{
    for (size_t i = 0; i < takePillBounds.size(); ++i)
    {
        if (takePillBounds[i].contains(pos))
            return static_cast<int>(i) + 1;
    }
    return 0;
}

void TrackHeaderComponent::layoutTakePillsInRow(juce::Rectangle<int>& row2)
{
    takePillBounds.clear();
    if (trackType == TrackType::Audio || takeCount <= 1 || row2.getWidth() < 110)
        return;

    const int visiblePills = juce::jmin(takeCount, 6);
    constexpr int gap = 2;
    constexpr int leftPad = 4;
    const int maxPillsWidth = juce::jmax(0, row2.getWidth() - 72 - leftPad);
    if (maxPillsWidth < visiblePills * 14 + (visiblePills - 1) * gap)
        return;

    const int desiredPillW = (visiblePills <= 3) ? 20 : ((visiblePills <= 4) ? 18 : 16);
    const int pillW = juce::jlimit(14, desiredPillW, (maxPillsWidth - (visiblePills - 1) * gap) / visiblePills);
    const int totalPillsW = visiblePills * pillW + (visiblePills - 1) * gap;
    const int pillH = juce::jmin(20, row2.getHeight());

    auto pillsArea = row2.removeFromRight(totalPillsW);
    row2.removeFromRight(leftPad);

    takePillBounds.reserve((size_t)visiblePills);
    for (int i = 0; i < visiblePills; ++i)
    {
        auto slot = pillsArea.removeFromLeft(pillW).withSizeKeepingCentre(pillW, pillH);
        takePillBounds.push_back(slot);
        if (i + 1 < visiblePills)
            pillsArea.removeFromLeft(gap);
    }
}

void TrackHeaderComponent::setInputChannelNamesProvider(std::function<juce::StringArray()> provider)
{
    inputChannelNamesProvider = std::move(provider);
    if (trackType == TrackType::Audio)
        rebuildInputCombo();
}

void TrackHeaderComponent::refreshAudioInputOptions()
{
    if (trackType == TrackType::Audio)
        rebuildInputCombo();
}

void TrackHeaderComponent::rebuildInputCombo()
{
    juce::StringArray hwNames;
    if (inputChannelNamesProvider)
        hwNames = inputChannelNamesProvider();

    const int numChannels = juce::jlimit(2, 16, juce::jmax(hwNames.size(), inputChannelIndex + (stereoInput ? 2 : 1)));

    inputCombo.clear(juce::dontSendNotification);
    auto* root = inputCombo.getRootMenu();
    if (root != nullptr)
    {
        root->addSectionHeader("Mono Inputs");
        for (int ch = 0; ch < numChannels; ++ch)
        {
            juce::String label = "In " + juce::String(ch + 1) + " (Mono)";
            if (ch < hwNames.size() && hwNames[ch].trim().isNotEmpty())
            {
                auto shortName = hwNames[ch].trim();
                if (shortName.length() > 14)
                    shortName = shortName.substring(0, 14) + "...";
                label = "In " + juce::String(ch + 1) + ": " + shortName;
            }
            root->addItem(kAudioInputMonoBaseId + ch, label, true, !stereoInput && inputChannelIndex == ch);
        }

        root->addSeparator();
        root->addSectionHeader("Stereo Pairs");
        for (int ch = 0; ch + 1 < numChannels; ch += 2)
        {
            const juce::String label = "In " + juce::String(ch + 1) + "-" + juce::String(ch + 2) + " (Stereo)";
            root->addItem(kAudioInputStereoBaseId + ch, label, true, stereoInput && inputChannelIndex == ch);
        }
        // Also ensure odd-anchored stereo pair appears if explicitly configured
        if (stereoInput && (inputChannelIndex % 2) == 1 && inputChannelIndex + 1 < numChannels)
        {
            const juce::String label = "In " + juce::String(inputChannelIndex + 1) + "-" + juce::String(inputChannelIndex + 2) + " (Stereo)";
            root->addItem(kAudioInputStereoBaseId + inputChannelIndex, label, true, true);
        }

        root->addSeparator();
        root->addItem(kAudioInputRetryId, "Retry / Open Audio Input...");
    }

    const int targetId = stereoInput
        ? (kAudioInputStereoBaseId + inputChannelIndex)
        : (kAudioInputMonoBaseId + inputChannelIndex);
    inputCombo.setSelectedId(targetId, juce::dontSendNotification);
}

void TrackHeaderComponent::onInputComboChanged()
{
    const int selId = inputCombo.getSelectedId();
    if (selId == 0)
        return;

    if (selId == kAudioInputRetryId)
    {
        // Restore current display item and ask owner to force-retry duplex capture
        rebuildInputCombo();
        listeners.call(&Listener::trackAudioInputChanged, this, inputChannelIndex, stereoInput, true);
        return;
    }

    if (selId >= kAudioInputStereoBaseId && selId < kAudioInputStereoBaseId + 16)
    {
        inputChannelIndex = selId - kAudioInputStereoBaseId;
        stereoInput = true;
    }
    else if (selId >= kAudioInputMonoBaseId && selId < kAudioInputMonoBaseId + 16)
    {
        inputChannelIndex = selId - kAudioInputMonoBaseId;
        stereoInput = false;
    }
    else
    {
        return;
    }

    if (boundTrackNode.isValid())
    {
        boundTrackNode.setProperty(Project::IDs::inputChannel, inputChannelIndex, nullptr);
        boundTrackNode.setProperty(Project::IDs::stereoInput, stereoInput, nullptr);
    }
    listeners.call(&Listener::trackAudioInputChanged, this, inputChannelIndex, stereoInput, false);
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
    if (trackType == TrackType::Audio)
        armButton.setToggleState(isArmed, juce::dontSendNotification);
    repaint();
}

void TrackHeaderComponent::setMidiRecordOverdubState(bool recArmed, bool overdubArmed)
{
    midiRecordArmed = recArmed;
    midiOverdubArmed = overdubArmed && !recArmed;
    if (trackType != TrackType::Audio)
    {
        armButton.setToggleState(midiRecordArmed, juce::dontSendNotification);
        overdubButton.setToggleState(midiOverdubArmed, juce::dontSendNotification);
    }
    repaint();
}

void TrackHeaderComponent::setMeterLevel(float level)
{
    setMeterLevels(level, level);
}

void TrackHeaderComponent::setMeterLevels(float rms, float peak)
{
    auto linearToDbNorm = [](float linear) -> float
    {
        if (linear <= 1e-4f)
            return 0.0f;
        const float db = juce::Decibels::gainToDecibels(linear, -60.0f);
        return juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
    };

    const float rmsNorm = linearToDbNorm(rms);
    const float peakNorm = linearToDbNorm(peak);

    float nextRms = (rmsNorm > meterLevel) ? rmsNorm : (meterLevel * 0.84f);
    if (nextRms < 0.004f)
        nextRms = 0.0f;

    float nextPeak = (peakNorm > meterPeak) ? peakNorm : (meterPeak * 0.92f);
    if (nextPeak < 0.004f)
        nextPeak = 0.0f;

    if (std::abs(nextRms - meterLevel) > 0.006f || std::abs(nextPeak - meterPeak) > 0.006f
        || (nextRms == 0.0f && meterLevel > 0.0f) || (nextPeak == 0.0f && meterPeak > 0.0f))
    {
        meterLevel = nextRms;
        meterPeak = nextPeak;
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
    const bool isAudioTrack = (trackType == TrackType::Audio);
    const bool isMpcSample = (!isAudioTrack && selectedInstrumentId == "mpc_pads");
    trackNumberBounds = bounds.removeFromLeft(22).reduced(2, 3);
    const auto badgeBase = isAudioTrack
        ? juce::Colour(0xFF2196F3)
        : (isMpcSample ? AppColours::mpcAccent : trackColour);
    g.setColour(draggingReorder ? badgeBase.brighter(0.25f) : badgeBase.darker(0.10f));
    g.fillRoundedRectangle(trackNumberBounds.toFloat(), 4.0f);
    g.setColour(badgeBase.brighter(0.25f));
    g.drawRoundedRectangle(trackNumberBounds.toFloat().reduced(0.5f), 4.0f, 1.0f);
    
    g.setColour(juce::Colours::white);
    auto numArea = trackNumberBounds.withHeight(juce::jmin(84, trackNumberBounds.getHeight()));
    if ((isAudioTrack || isMpcSample) && numArea.getHeight() >= 42)
    {
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(juce::String(trackIndex + 1), numArea.removeFromTop(numArea.getHeight() / 2 + 4),
                   juce::Justification::centredBottom);
        g.setColour(juce::Colours::white.withAlpha(0.95f));
        g.setFont(juce::Font(7.0f, juce::Font::bold));
        g.drawText(isAudioTrack ? "AUD" : "SMP", numArea, juce::Justification::centredTop);
    }
    else
    {
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawText(juce::String(trackIndex + 1), numArea, juce::Justification::centred);
    }

    // Recessed inline live RMS + Peak meter bar
    if (!meterBounds.isEmpty())
    {
        auto mb = meterBounds.toFloat();
        g.setColour(AppColours::background);
        g.fillRoundedRectangle(mb, 2.5f);
        const bool showMeter = !muted || (isAudioTrack && (armed || monitorMode != 0));
        if (showMeter && (meterLevel > 0.004f || meterPeak > 0.004f))
        {
            const float rmsW = mb.getWidth() * meterLevel;
            if (rmsW > 0.5f)
            {
                auto meterCol = (meterPeak > 0.97f) ? AppColours::error
                              : (meterPeak > 0.88f) ? AppColours::warning
                                                    : (isAudioTrack ? juce::Colour(0xFF29B6F6) : AppColours::success);
                g.setColour(meterCol);
                g.fillRoundedRectangle(mb.withWidth(rmsW), 2.5f);
            }
            if (meterPeak > meterLevel + 0.015f)
            {
                const float peakX = mb.getX() + juce::jlimit(1.0f, mb.getWidth() - 1.5f, mb.getWidth() * meterPeak);
                g.setColour(meterPeak > 0.97f ? AppColours::error : juce::Colours::white.withAlpha(0.85f));
                g.fillRect(peakX - 1.0f, mb.getY() + 0.5f, 2.0f, mb.getHeight() - 1.0f);
            }
        }
        g.setColour(AppColours::border.withAlpha(0.7f));
        g.drawRoundedRectangle(mb, 2.5f, 0.8f);
    }

    // Slice 9: Inline [1] [2] [3] multi-take switcher pills
    if (!takePillBounds.empty())
    {
        const juce::Colour emerald(0xFF10B981);
        const juce::Colour crimson(0xFFD9534F);
        g.setFont(juce::Font(10.0f, juce::Font::bold));

        for (size_t i = 0; i < takePillBounds.size(); ++i)
        {
            const int takeNum = static_cast<int>(i) + 1;
            const bool isActive = (takeNum == activeTakeNumber);
            const bool isHovered = (static_cast<int>(i) == hoveredTakePillIndex);
            const int rating = (i < takeRatings.size()) ? takeRatings[i] : 0;
            const bool isLiked = (rating > 0);
            const bool isDisliked = (rating < 0);

            auto pillRect = takePillBounds[i].toFloat().reduced(0.5f);

            if (isActive)
            {
                g.setColour(isDisliked ? AppColours::primary.withAlpha(0.65f) : AppColours::primary);
                g.fillRoundedRectangle(pillRect, 3.5f);
                g.setColour(isLiked ? emerald.brighter(0.25f)
                                    : (isDisliked ? crimson.withAlpha(0.85f) : AppColours::primaryLight));
                g.drawRoundedRectangle(pillRect, 3.5f, isLiked ? 1.4f : 1.1f);
                g.setColour(juce::Colours::white);
            }
            else if (isLiked)
            {
                g.setColour(emerald.withAlpha(isHovered ? 0.30f : 0.18f));
                g.fillRoundedRectangle(pillRect, 3.5f);
                g.setColour(emerald.withAlpha(0.90f));
                g.drawRoundedRectangle(pillRect, 3.5f, 1.2f);
                g.setColour(AppColours::textPrimary);
            }
            else if (isDisliked)
            {
                g.setColour(AppColours::surfaceAlt.withAlpha(isHovered ? 0.50f : 0.32f));
                g.fillRoundedRectangle(pillRect, 3.5f);
                g.setColour(AppColours::border.withAlpha(0.35f));
                g.drawRoundedRectangle(pillRect, 3.5f, 0.8f);
                g.setColour(AppColours::textDisabled.withAlpha(0.55f));
            }
            else
            {
                g.setColour(isHovered ? AppColours::surfaceHighlight : AppColours::mpcControlBg);
                g.fillRoundedRectangle(pillRect, 3.5f);
                g.setColour(isHovered ? AppColours::primary.withAlpha(0.75f) : AppColours::mpcControlBorder);
                g.drawRoundedRectangle(pillRect, 3.5f, 0.9f);
                g.setColour(isHovered ? AppColours::textPrimary : AppColours::textSecondary);
            }

            g.drawText(juce::String(takeNum), takePillBounds[i], juce::Justification::centred, false);

            // Subtle emerald dot indicator for Liked takes
            if (isLiked)
            {
                g.setColour(emerald.brighter(0.2f));
                g.fillEllipse(pillRect.getRight() - 4.2f, pillRect.getY() + 1.4f, 3.0f, 3.0f);
            }
        }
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

    const bool isAudio = (trackType == TrackType::Audio);

    // Row 1 (24 px):
    //   MIDI : [>] [Track Name] [R] [OVR] [M] [S]
    //   Audio: [>] [Track Name] [R] [I]   [M] [S]
    auto row1 = headerArea.removeFromTop(24);
    expandButton.setBounds(row1.removeFromLeft(20).withSizeKeepingCentre(19, 20));
    row1.removeFromLeft(2);
    soloButton.setBounds(row1.removeFromRight(20).withSizeKeepingCentre(19, 20));
    row1.removeFromRight(2);
    muteButton.setBounds(row1.removeFromRight(20).withSizeKeepingCentre(19, 20));
    if (isAudio)
    {
        row1.removeFromRight(2);
        monitorButton.setBounds(row1.removeFromRight(28).withSizeKeepingCentre(27, 20));
        row1.removeFromRight(2);
        armButton.setBounds(row1.removeFromRight(20).withSizeKeepingCentre(20, 20));
        overdubButton.setBounds(0, 0, 0, 0);
    }
    else
    {
        monitorButton.setBounds(0, 0, 0, 0);
        row1.removeFromRight(2);
        overdubButton.setBounds(row1.removeFromRight(28).withSizeKeepingCentre(28, 20));
        row1.removeFromRight(2);
        armButton.setBounds(row1.removeFromRight(20).withSizeKeepingCentre(20, 20));
    }
    row1.removeFromRight(3);
    nameLabel.setBounds(row1);

    headerArea.removeFromTop(4);

    // Row 2 (24 px):
    //   MIDI : Cascading 3-layer Instrument selector
    //   Audio: Hardware Input selector + compact "FX" button + "+ Audio" import button
    auto row2 = headerArea.removeFromTop(24);
    if (isAudio)
    {
        takePillBounds.clear();
        instrumentCombo.setBounds(0, 0, 0, 0);
        pluginEditorButton.setBounds(0, 0, 0, 0);
        synthInspectorButton.setBounds(0, 0, 0, 0);
        importAudioButton.setBounds(row2.removeFromRight(50));
        row2.removeFromRight(3);
        fxButton.setBounds(row2.removeFromRight(28));
        row2.removeFromRight(3);
        inputCombo.setBounds(row2);
    }
    else
    {
        inputCombo.setBounds(0, 0, 0, 0);
        fxButton.setBounds(0, 0, 0, 0);
        importAudioButton.setBounds(0, 0, 0, 0);
        if (pluginEditorButton.isVisible())
        {
            pluginEditorButton.setBounds(row2.removeFromRight(24));
            row2.removeFromRight(3);
        }
        else
        {
            pluginEditorButton.setBounds(0, 0, 0, 0);
        }
        if (synthInspectorButton.isVisible())
        {
            synthInspectorButton.setBounds(row2.removeFromRight(34));
            row2.removeFromRight(3);
        }
        else
        {
            synthInspectorButton.setBounds(0, 0, 0, 0);
        }
        layoutTakePillsInRow(row2);
        instrumentCombo.setBounds(row2);
    }

    headerArea.removeFromTop(4);

    // Row 3 (24 px): [Vol slider] [Pan knob] [Peak/RMS meter]
    auto row3 = headerArea.removeFromTop(22);
    meterBounds = row3.removeFromRight(44).withSizeKeepingCentre(42, 9);
    row3.removeFromRight(4);
    panSlider.setBounds(row3.removeFromRight(24).withSizeKeepingCentre(22, 22));
    row3.removeFromRight(4);
    volumeSlider.setBounds(row3);
}

void TrackHeaderComponent::mouseMove(const juce::MouseEvent& event)
{
    const int hitTake = hitTestTakePill(event.getPosition());
    const int nextHovered = hitTake > 0 ? (hitTake - 1) : -1;
    if (nextHovered != hoveredTakePillIndex)
    {
        hoveredTakePillIndex = nextHovered;
        setMouseCursor(hoveredTakePillIndex >= 0
            ? juce::MouseCursor::PointingHandCursor
            : juce::MouseCursor::NormalCursor);
        repaint();
    }
}

void TrackHeaderComponent::mouseExit(const juce::MouseEvent&)
{
    if (hoveredTakePillIndex >= 0)
    {
        hoveredTakePillIndex = -1;
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint();
    }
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
        if (trackType == TrackType::Audio)
        {
            menu.addItem(10, "Import Audio File...");
            menu.addItem(12, "Open Vocal FX Chain...");
            menu.addItem(11, "Input Trim / HPF / Phase...");
            menu.addSeparator();
            menu.addItem(1, "Rename Track");
            menu.addSubMenu("Track Color", colourMenu);
            menu.addSeparator();
            menu.addItem(3, "Move Track Up");
            menu.addItem(4, "Move Track Down");
            menu.addSeparator();
            menu.addItem(6, "Delete Audio Track");
        }
        else
        {
            menu.addItem(1, "Rename Track");
            menu.addItem(2, "Duplicate Track");
            menu.addSubMenu("Track Color", colourMenu);
            menu.addSeparator();
            menu.addItem(3, "Move Track Up");
            menu.addItem(4, "Move Track Down");
            menu.addItem(5, "Open in Full Piano Roll");
            if (isVst3InstrumentId(selectedInstrumentId))
                menu.addItem(13, "Open/Close Plugin Editor");
            if (mmg::ApolloAnalogSynth::isApolloStudioSynthId(selectedInstrumentId))
                menu.addItem(14, "Open/Close Studio Synth Controls");
            menu.addSeparator();
            menu.addItem(6, "Delete Track");
        }
        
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
                else if (result == 10)
                    safeThis->listeners.call(&Listener::trackImportAudioRequested, safeThis.getComponent());
                else if (result == 11)
                    safeThis->listeners.call(&Listener::trackAudioControlsRequested, safeThis.getComponent());
                else if (result == 12)
                    safeThis->listeners.call(&Listener::trackOpenFxChainRequested, safeThis.getComponent());
                else if (result == 13)
                    safeThis->listeners.call(&Listener::trackOpenPluginEditorRequested, safeThis.getComponent());
                else if (result == 14)
                    safeThis->listeners.call(&Listener::trackOpenSynthInspectorRequested, safeThis.getComponent());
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
        const int hitTake = hitTestTakePill(event.getPosition());
        if (hitTake > 0)
        {
            listeners.call(&Listener::trackSelected, this);
            listeners.call(&Listener::trackTakePillClicked, this, hitTake);
            return;
        }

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
    if (Project::ProjectState::isSynthMacroProperty(property))
        return;
    if (tree == boundTrackNode)
    {
        updateFromBoundNode();
    }
}

void TrackHeaderComponent::updateFromBoundNode()
{
    if (!boundTrackNode.isValid())
        return;

    // Track type (MIDI vs Audio)
    const TrackType nodeType = Project::ProjectState::isAudioTrack(boundTrackNode)
        ? TrackType::Audio
        : TrackType::MIDI;
    if (trackType != nodeType)
    {
        trackType = nodeType;
        updateControlsForTrackType();
        resized();
    }
    else
    {
        updateControlsForTrackType();
    }
    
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
    {
        const float linearVol = (float)boundTrackNode.getProperty(Project::IDs::volume);
        volumeSlider.setValue((double)MixerFaderLaw::linearToNormalized(linearVol), juce::dontSendNotification);
        if (!masterWavBypassed)
            volumeSlider.setTooltip("Track Volume (" + MixerFaderLaw::formatDbLabel(linearVol) + ", double-click for 0.0 dB)");
    }
    if (boundTrackNode.hasProperty(Project::IDs::pan))
        panSlider.setValue((double)boundTrackNode.getProperty(Project::IDs::pan), juce::dontSendNotification);

    if (trackType == TrackType::Audio)
    {
        armed = (bool)boundTrackNode.getProperty(Project::IDs::armed, false);
        armButton.setToggleState(armed, juce::dontSendNotification);

        monitorMode = juce::jlimit(0, 2, (int)boundTrackNode.getProperty(Project::IDs::monitorMode, 1));
        updateMonitorButtonAppearance();

        inputChannelIndex = juce::jmax(0, (int)boundTrackNode.getProperty(Project::IDs::inputChannel, 0));
        stereoInput = (bool)boundTrackNode.getProperty(Project::IDs::stereoInput, false);
        rebuildInputCombo();
        repaint();
        return;
    }

    // Update instrument selection (MIDI tracks only)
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
    const auto boundKitName = boundTrackNode.getProperty(Project::IDs::mpcKitName).toString().trim();
    const auto boundKitPath = boundTrackNode.getProperty(Project::IDs::mpcKitPath).toString().trim();
    const bool mpcKitChanged = (cachedMpcKitName != boundKitName || cachedMpcKitPath != boundKitPath);
    cachedMpcKitName = boundKitName;
    cachedMpcKitPath = boundKitPath;

    const bool instrumentChanged = (selectedInstrumentId != instId);
    selectedInstrumentId = instId;
    updatePluginEditorButtonVisibility();
    updateSynthInspectorButtonVisibility();
    if (instrumentChanged || mpcKitChanged || instrumentCombo.getSelectedId() == 0 || isGeneratedMidiInstrumentId(selectedInstrumentId))
    {
        rebuildInstrumentCombo(false);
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
    if (trackType == TrackType::Audio)
    {
        if ((bool)boundTrackNode.getProperty(Project::IDs::armed, false) != armed)
            boundTrackNode.setProperty(Project::IDs::armed, armed, nullptr);
        if ((int)boundTrackNode.getProperty(Project::IDs::monitorMode, 1) != monitorMode)
            boundTrackNode.setProperty(Project::IDs::monitorMode, monitorMode, nullptr);
        if ((int)boundTrackNode.getProperty(Project::IDs::inputChannel, 0) != inputChannelIndex)
            boundTrackNode.setProperty(Project::IDs::inputChannel, inputChannelIndex, nullptr);
        if ((bool)boundTrackNode.getProperty(Project::IDs::stereoInput, false) != stereoInput)
            boundTrackNode.setProperty(Project::IDs::stereoInput, stereoInput, nullptr);
        return;
    }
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

void TrackHeaderComponent::setInstalledVst3Plugins(const std::vector<std::pair<juce::String, juce::String>>& idAndDisplayName)
{
    installedVst3Plugins = idAndDisplayName;
    catalogPopupPopulated = false;
    rebuildInstrumentCombo(false);
}

void TrackHeaderComponent::setSavedUserKitsDirectoryOverrideForTest(const juce::File& dir)
{
    savedUserKitsDirOverrideStorage() = dir;
}

void TrackHeaderComponent::setSavedHybridInstrumentsDirectoryOverrideForTest(const juce::File& dir)
{
    savedHybridInstrumentsDirOverrideStorage() = dir;
}

void TrackHeaderComponent::refreshSavedUserKits()
{
    const auto& overrideDir = savedUserKitsDirOverrideStorage();
    savedUserKits = mmg::MpcPadSampler::scanSavedUserKits(overrideDir);
}

void TrackHeaderComponent::refreshSavedHybridInstruments()
{
    const auto& overrideDir = savedHybridInstrumentsDirOverrideStorage();
    const auto userDir = overrideDir.isDirectory()
        ? overrideDir
        : mmg::HybridInstrumentPatch::getDefaultInstrumentsDir();
    const auto loaded = mmg::HybridInstrumentPatch::loadAllUserPatches(userDir);
    savedHybridInstruments.clear();
    savedHybridInstruments.reserve(loaded.size());
    for (const auto& patch : loaded)
    {
        SavedHybridInstrumentEntry entry;
        entry.id = patch.id;
        entry.displayName = patch.displayName;
        entry.family = patch.family;
        savedHybridInstruments.push_back(std::move(entry));
    }
}

bool TrackHeaderComponent::selectSavedHybridInstrumentForTest(const juce::String& nameOrId)
{
    rebuildInstrumentCombo(true);
    const juce::String target = nameOrId.trim();
    if (target.isEmpty())
        return false;

    for (int i = 0; i < (int)savedHybridInstruments.size(); ++i)
    {
        const auto& entry = savedHybridInstruments[(size_t)i];
        if (entry.id.equalsIgnoreCase(target) || entry.displayName.equalsIgnoreCase(target))
        {
            instrumentCombo.setSelectedId(kApolloHybridUserBaseId + i, juce::sendNotificationSync);
            return true;
        }
    }
    return false;
}

juce::StringArray TrackHeaderComponent::getSavedHybridInstrumentNamesForTest()
{
    rebuildInstrumentCombo(true);
    juce::StringArray names;
    for (const auto& entry : savedHybridInstruments)
        names.add(entry.displayName);
    return names;
}

bool TrackHeaderComponent::selectSavedUserKitForTest(const juce::String& kitNameOrPath)
{
    rebuildInstrumentCombo(true);
    const juce::String target = kitNameOrPath.trim();
    if (target.isEmpty())
        return false;

    for (int i = 0; i < (int)savedUserKits.size(); ++i)
    {
        const auto& kitFile = savedUserKits[(size_t)i];
        if (kitFile.getFileNameWithoutExtension().equalsIgnoreCase(target)
            || kitFile.getFileName().equalsIgnoreCase(target)
            || kitFile.getFullPathName().equalsIgnoreCase(target))
        {
            instrumentCombo.setSelectedId(kSavedUserKitBaseId + i, juce::sendNotificationSync);
            return true;
        }
    }
    return false;
}

juce::StringArray TrackHeaderComponent::getSavedUserKitNamesForTest()
{
    rebuildInstrumentCombo(true);
    juce::StringArray names;
    for (const auto& kitFile : savedUserKits)
        names.add(kitFile.getFileNameWithoutExtension());
    return names;
}

juce::PopupMenu* TrackHeaderComponent::getInstrumentRootMenuForTest()
{
    rebuildInstrumentCombo(true);
    return instrumentCombo.getRootMenu();
}

void TrackHeaderComponent::ensureCatalogPopupPopulated()
{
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

        rootMenu->addItem(kMpcSampleTrackComboId,
                          isMpcSample ? currentInstrumentDisplayName() : juce::String("Sample Pad Track"),
                          true,
                          isMpcSample);

        if (includeCatalogSubmenus)
        {
            refreshSavedUserKits();
            const juce::String activeKitPath = boundTrackNode.isValid()
                ? boundTrackNode.getProperty(Project::IDs::mpcKitPath).toString().trim()
                : juce::String();
            appendSavedUserKitsSubmenu(*rootMenu, savedUserKits, isMpcSample ? activeKitPath : juce::String());
        }

        const auto defaultIndex = findInstrumentItemIndex("default_sine");
        if (defaultIndex >= 0)
        {
            rootMenu->addItem(kDefaultInstrumentComboId, "Default (Sine)", true, isDefaultInstrumentId(selectedInstrumentId));
            compactComboInstrumentIndexById[kDefaultInstrumentComboId] = defaultIndex;
        }

        if (includeCatalogSubmenus)
        {
            refreshSavedHybridInstruments();
            rootMenu->addSeparator();
            rootMenu->addSectionHeader("Built-In Synth");
            appendApolloAnalogSubmenu(*rootMenu, selectedInstrumentId);
            appendApolloStudioSubmenu(*rootMenu, selectedInstrumentId);
            appendApolloHybridSubmenu(*rootMenu, savedHybridInstruments, selectedInstrumentId);
            appendInstalledVst3Submenu(*rootMenu, installedVst3Plugins, selectedInstrumentId);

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
    if (selectedId == kLoadSfzComboId)
    {
        listeners.call(&Listener::trackLoadSFZRequested, this);
        // Reset combo to previous selection
        if (!selectedInstrumentId.isEmpty())
            setSelectedInstrument(selectedInstrumentId);
        return;
    }

    {
        const auto analogPresets = mmg::ApolloAnalogSynth::getFactoryPresets();
        if (selectedId >= kApolloAnalogPresetBaseId
            && selectedId < kApolloAnalogPresetBaseId + (int)analogPresets.size())
        {
            const auto& chosen = analogPresets[(size_t)(selectedId - kApolloAnalogPresetBaseId)];
            selectedInstrumentId = chosen.id;
            rebuildInstrumentCombo(false);
            setSelectedInstrument(selectedInstrumentId);
            listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
            syncToProjectState();
            return;
        }
    }

    {
        const auto studioPresets = mmg::ApolloAnalogSynth::getStudioPresets();
        if (selectedId >= kApolloStudioPresetBaseId
            && selectedId < kApolloStudioPresetBaseId + (int)studioPresets.size())
        {
            const auto& chosen = studioPresets[(size_t)(selectedId - kApolloStudioPresetBaseId)];
            selectedInstrumentId = chosen.id;
            rebuildInstrumentCombo(false);
            setSelectedInstrument(selectedInstrumentId);
            listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
            syncToProjectState();
            return;
        }
    }

    {
        const auto factoryHybrids = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
        if (selectedId >= kApolloHybridFactoryBaseId
            && selectedId < kApolloHybridFactoryBaseId + (int)factoryHybrids.size())
        {
            const auto& chosen = factoryHybrids[(size_t)(selectedId - kApolloHybridFactoryBaseId)];
            selectedInstrumentId = chosen.id;
            rebuildInstrumentCombo(false);
            setSelectedInstrument(selectedInstrumentId);
            listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
            syncToProjectState();
            return;
        }
    }

    if (selectedId >= kApolloHybridUserBaseId
        && selectedId < kApolloHybridUserBaseId + (int)savedHybridInstruments.size())
    {
        const auto& chosen = savedHybridInstruments[(size_t)(selectedId - kApolloHybridUserBaseId)];
        selectedInstrumentId = chosen.id;
        rebuildInstrumentCombo(false);
        setSelectedInstrument(selectedInstrumentId);
        listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
        syncToProjectState();
        return;
    }

    if (selectedId >= kSavedUserKitBaseId
        && selectedId < kSavedUserKitBaseId + (int)savedUserKits.size())
    {
        const auto& chosenFile = savedUserKits[(size_t)(selectedId - kSavedUserKitBaseId)];
        const juce::String chosenPath = chosenFile.getFullPathName();
        selectedInstrumentId = "mpc_pads";
        rebuildInstrumentCombo(false);
        setSelectedInstrument(selectedInstrumentId);
        listeners.call(&Listener::trackInstrumentChanged, this, "mpc_kit:" + chosenPath);
        return;
    }

    if (selectedId >= kInstalledVst3BaseId
        && selectedId < kInstalledVst3BaseId + (int)installedVst3Plugins.size())
    {
        const auto& chosen = installedVst3Plugins[(size_t)(selectedId - kInstalledVst3BaseId)];
        selectedInstrumentId = chosen.first;
        rebuildInstrumentCombo(false);
        setSelectedInstrument(selectedInstrumentId);
        listeners.call(&Listener::trackInstrumentChanged, this, selectedInstrumentId);
        syncToProjectState();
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
    updatePluginEditorButtonVisibility();
    updateSynthInspectorButtonVisibility();

    if (instrumentId == "mpc_pads")
    {
        if (changed)
        {
            rebuildInstrumentCombo(false);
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
    appendApolloAnalogSubmenu(menu, selectedInstrumentId);
    appendApolloStudioSubmenu(menu, selectedInstrumentId);
    refreshSavedHybridInstruments();
    appendApolloHybridSubmenu(menu, savedHybridInstruments, selectedInstrumentId);
    appendInstalledVst3Submenu(menu, installedVst3Plugins, selectedInstrumentId);
    menu.addSeparator();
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

            {
                const auto analogPresets = mmg::ApolloAnalogSynth::getFactoryPresets();
                if (result >= kApolloAnalogPresetBaseId
                    && result < kApolloAnalogPresetBaseId + (int)analogPresets.size())
                {
                    const auto& chosen = analogPresets[(size_t)(result - kApolloAnalogPresetBaseId)];
                    safeThis->selectedInstrumentId = chosen.id;
                    safeThis->rebuildInstrumentCombo(false);
                    safeThis->setSelectedInstrument(safeThis->selectedInstrumentId);
                    safeThis->listeners.call(&Listener::trackInstrumentChanged, safeThis.getComponent(), safeThis->selectedInstrumentId);
                    safeThis->syncToProjectState();
                    return;
                }
            }

            {
                const auto studioPresets = mmg::ApolloAnalogSynth::getStudioPresets();
                if (result >= kApolloStudioPresetBaseId
                    && result < kApolloStudioPresetBaseId + (int)studioPresets.size())
                {
                    const auto& chosen = studioPresets[(size_t)(result - kApolloStudioPresetBaseId)];
                    safeThis->selectedInstrumentId = chosen.id;
                    safeThis->rebuildInstrumentCombo(false);
                    safeThis->setSelectedInstrument(safeThis->selectedInstrumentId);
                    safeThis->listeners.call(&Listener::trackInstrumentChanged, safeThis.getComponent(), safeThis->selectedInstrumentId);
                    safeThis->syncToProjectState();
                    return;
                }
            }

            {
                const auto factoryHybrids = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
                if (result >= kApolloHybridFactoryBaseId
                    && result < kApolloHybridFactoryBaseId + (int)factoryHybrids.size())
                {
                    const auto& chosen = factoryHybrids[(size_t)(result - kApolloHybridFactoryBaseId)];
                    safeThis->selectedInstrumentId = chosen.id;
                    safeThis->rebuildInstrumentCombo(false);
                    safeThis->setSelectedInstrument(safeThis->selectedInstrumentId);
                    safeThis->listeners.call(&Listener::trackInstrumentChanged, safeThis.getComponent(), safeThis->selectedInstrumentId);
                    safeThis->syncToProjectState();
                    return;
                }
            }

            if (result >= kApolloHybridUserBaseId
                && result < kApolloHybridUserBaseId + (int)safeThis->savedHybridInstruments.size())
            {
                const auto& chosen = safeThis->savedHybridInstruments[(size_t)(result - kApolloHybridUserBaseId)];
                safeThis->selectedInstrumentId = chosen.id;
                safeThis->rebuildInstrumentCombo(false);
                safeThis->setSelectedInstrument(safeThis->selectedInstrumentId);
                safeThis->listeners.call(&Listener::trackInstrumentChanged, safeThis.getComponent(), safeThis->selectedInstrumentId);
                safeThis->syncToProjectState();
                return;
            }

            if (result >= kInstalledVst3BaseId
                && result < kInstalledVst3BaseId + (int)safeThis->installedVst3Plugins.size())
            {
                const auto& chosen = safeThis->installedVst3Plugins[(size_t)(result - kInstalledVst3BaseId)];
                safeThis->selectedInstrumentId = chosen.first;
                safeThis->rebuildInstrumentCombo(false);
                safeThis->setSelectedInstrument(safeThis->selectedInstrumentId);
                safeThis->listeners.call(&Listener::trackInstrumentChanged, safeThis.getComponent(), safeThis->selectedInstrumentId);
                safeThis->syncToProjectState();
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
    {
        const auto kitName = boundTrackNode.isValid()
            ? boundTrackNode.getProperty(Project::IDs::mpcKitName).toString().trim()
            : juce::String();
        if (kitName.isNotEmpty())
            return "Sample Kit: " + kitName;
        return "Sample Pad Track";
    }

    if (isGeneratedMidiInstrumentId(selectedInstrumentId))
    {
        const auto generatedMidiInstrumentName = boundTrackNode.isValid()
            ? boundTrackNode.getProperty(Project::IDs::midiInstrumentName).toString()
            : juce::String();
        return generatedMidiInstrumentName.isNotEmpty()
            ? (generatedMidiInstrumentName + " (GM)")
            : (selectedInstrumentId.fromFirstOccurrenceOf(":", false, false) + " (GM)");
    }

    if (mmg::ApolloAnalogSynth::isApolloAnalogId(selectedInstrumentId))
        return formatApolloAnalogDisplayName(selectedInstrumentId);

    if (isApolloStudioId(selectedInstrumentId))
        return formatApolloStudioDisplayName(selectedInstrumentId);

    if (mmg::HybridInstrumentPatch::isHybridInstrumentId(selectedInstrumentId))
        return formatApolloHybridDisplayName(selectedInstrumentId, savedHybridInstruments);

    if (isVst3InstrumentId(selectedInstrumentId))
        return formatVst3DisplayName(selectedInstrumentId, installedVst3Plugins, sharedCatalog);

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
    viewport.setScrollBarsShown(false, false, false, false);
    addAndMakeVisible(viewport);
    
    // MPC-style section headers
    midiSectionHeader = std::make_unique<TrackSectionHeader>("MIDI", juce::Colour(0xFF00D4AA));
    contentComponent.addAndMakeVisible(*midiSectionHeader);
    
    audioSectionHeader = std::make_unique<TrackSectionHeader>("AUDIO", juce::Colour(0xFF2196F3));
    contentComponent.addAndMakeVisible(*audioSectionHeader);
    audioSectionHeader->setVisible(false);  // Hidden until we have audio tracks
    
    // Add track button - opens MIDI / Audio (Mono/Stereo) / MPC Sample Track menu
    addTrackButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    addTrackButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    addTrackButton.setTooltip("Add a new MIDI, Audio (Mono/Stereo), or Sample Pad Track");
    addTrackButton.setWantsKeyboardFocus(false);
    addTrackButton.onClick = [this]() {
        showAddTrackMenu();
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
        if (!installedVst3Plugins.empty())
            header->setInstalledVst3Plugins(installedVst3Plugins);
        if (inputChannelNamesProvider)
            header->setInputChannelNamesProvider(inputChannelNamesProvider);
        header->setMasterWavBypassed(masterWavPlaybackMode && header->getTrackType() != TrackType::Audio);
    }
    
    updateLayout();
    listeners.call(&Listener::trackCountChanged, count);
}

void TrackListComponent::showAddTrackMenu()
{
    juce::PopupMenu menu;
    menu.addItem(1, "+ MIDI Track");
    menu.addSeparator();
    menu.addItem(2, "+ Audio Track (Mono)");
    menu.addItem(3, "+ Audio Track (Stereo)");
    menu.addSeparator();
    menu.addItem(4, "+ Sample Pad Track");

    juce::Component::SafePointer<TrackListComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetComponent(&addTrackButton)
        .withMinimumWidth(190),
        [safeThis](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            if (result == 1)
                safeThis->addTrack(TrackType::MIDI);
            else if (result == 2)
                safeThis->addAudioTrack(false);
            else if (result == 3)
                safeThis->addAudioTrack(true);
            else if (result == 4)
                safeThis->addMpcSampleTrack();
        });
}

void TrackListComponent::setInputChannelNamesProvider(std::function<juce::StringArray()> provider)
{
    inputChannelNamesProvider = std::move(provider);
    for (auto* header : trackHeaders)
        header->setInputChannelNamesProvider(inputChannelNamesProvider);
}

void TrackListComponent::refreshAudioInputOptions()
{
    for (auto* header : trackHeaders)
        header->refreshAudioInputOptions();
}

void TrackListComponent::addAudioTrack(bool stereoInput, const juce::String& name)
{
    if (projectState != nullptr)
    {
        auto trackNode = projectState->addAudioTrack(name, 0, stereoInput);
        if (trackNode.isValid())
        {
            const int newIdx = (int)trackNode.getProperty(Project::IDs::index, trackHeaders.size());
            bindToProject(*projectState);
            selectTrack(newIdx);
            return;
        }
    }

    int index = trackHeaders.size();
    auto* header = trackHeaders.add(new TrackHeaderComponent(index));
    header->setTrackType(TrackType::Audio);
    header->setAudioInput(0, stereoInput);
    header->setTrackColour(juce::Colour(0xFF2196F3));
    header->setTrackName(name.isNotEmpty() ? name : ("Audio " + juce::String(index + 1)));
    header->addListener(this);
    if (inputChannelNamesProvider)
        header->setInputChannelNamesProvider(inputChannelNamesProvider);
    header->setMasterWavBypassed(false);
    contentComponent.addAndMakeVisible(header);
    updateLayout();
    selectTrack(index);
    listeners.call(&Listener::trackCountChanged, trackHeaders.size());
}

void TrackListComponent::addMpcSampleTrack(const juce::String& name)
{
    if (projectState != nullptr)
    {
        auto trackNode = projectState->addMidiTrack(name.isNotEmpty() ? name : "Sample Pad Track", "mpc_pads");
        if (trackNode.isValid())
        {
            const int newIdx = (int)trackNode.getProperty(Project::IDs::index, trackHeaders.size());
            bindToProject(*projectState);
            selectTrack(newIdx);
            listeners.call(&Listener::trackInstrumentSelected, newIdx, juce::String("mpc_pads"));
            return;
        }
    }

    addTrack(TrackType::MIDI, name.isNotEmpty() ? name : "Sample Pad Track");
    const int newIdx = trackHeaders.size() - 1;
    if (auto* h = getTrackHeader(newIdx))
        h->setSelectedInstrument("mpc_pads");
    listeners.call(&Listener::trackInstrumentSelected, newIdx, juce::String("mpc_pads"));
}

void TrackListComponent::addTrack(TrackType type, const juce::String& name)
{
    if (type == TrackType::Audio)
    {
        addAudioTrack(false, name);
        return;
    }

    if (projectState != nullptr)
    {
        auto trackNode = projectState->addMidiTrack(name);
        if (trackNode.isValid())
        {
            const int newIdx = (int)trackNode.getProperty(Project::IDs::index, trackHeaders.size());
            bindToProject(*projectState);
            selectTrack(newIdx);
            return;
        }
    }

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
    if (!installedVst3Plugins.empty())
        header->setInstalledVst3Plugins(installedVst3Plugins);
    if (inputChannelNamesProvider)
        header->setInputChannelNamesProvider(inputChannelNamesProvider);
    header->setMasterWavBypassed(masterWavPlaybackMode && header->getTrackType() != TrackType::Audio);
    
    updateLayout();
    selectTrack(index);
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

    if (srcType == TrackType::MIDI && projectState != nullptr)
    {
        auto srcNode = projectState->findTrackNode(index);
        juce::String effectiveInst = srcInst;
        if (effectiveInst.isEmpty() && srcNode.isValid())
            effectiveInst = srcNode.getProperty(Project::IDs::instrumentId).toString();
        if (effectiveInst.isEmpty())
            effectiveInst = "default_sine";

        const bool hasSrcProgram = srcNode.isValid() && srcNode.hasProperty(Project::IDs::midiProgram);
        const int srcProgram = hasSrcProgram ? (int)srcNode.getProperty(Project::IDs::midiProgram) : -1;
        const juce::String srcMidiInstName = srcNode.isValid()
            ? srcNode.getProperty(Project::IDs::midiInstrumentName).toString()
            : juce::String();
        const juce::String srcPath = srcNode.isValid()
            ? srcNode.getProperty(Project::IDs::path).toString()
            : juce::String();
        const juce::String srcPluginState = srcNode.isValid()
            ? srcNode.getProperty(Project::IDs::pluginStateBase64).toString()
            : juce::String();
        const juce::String srcPluginFormat = srcNode.isValid()
            ? srcNode.getProperty(Project::IDs::pluginFormat).toString()
            : juce::String();

        // Always allocate a fresh non-drum MIDI channel (never colliding on GM Drum Ch 9)
        const int freshMidiChannel = projectState->allocateNextMelodicMidiChannel();
        auto dupNode = projectState->addMidiTrack(newName, effectiveInst);
        if (dupNode.isValid())
        {
            const int newIdx = (int)dupNode.getProperty(Project::IDs::index, trackHeaders.size());
            dupNode.setProperty(Project::IDs::instrumentId, effectiveInst, nullptr);
            dupNode.setProperty(Project::IDs::midiChannel, freshMidiChannel, nullptr);
            if (hasSrcProgram && srcProgram >= 0)
                dupNode.setProperty(Project::IDs::midiProgram, srcProgram, nullptr);
            if (srcMidiInstName.isNotEmpty())
                dupNode.setProperty(Project::IDs::midiInstrumentName, srcMidiInstName, nullptr);
            if (srcPath.isNotEmpty())
                dupNode.setProperty(Project::IDs::path, srcPath, nullptr);
            if (srcPluginState.isNotEmpty())
                projectState->setTrackPluginStateBase64(newIdx, srcPluginState, srcPluginFormat);
            if (srcNode.isValid())
            {
                for (const auto& propId : Project::ProjectState::getSynthMacroPropertyIds())
                {
                    if (srcNode.hasProperty(propId))
                        dupNode.setProperty(propId, srcNode.getProperty(propId), nullptr);
                }
                if (srcNode.hasProperty(Project::IDs::synthMacroSource))
                    dupNode.setProperty(Project::IDs::synthMacroSource, srcNode.getProperty(Project::IDs::synthMacroSource), nullptr);
                if (srcNode.hasProperty(Project::IDs::synthUserPresetId))
                    dupNode.setProperty(Project::IDs::synthUserPresetId, srcNode.getProperty(Project::IDs::synthUserPresetId), nullptr);
            }

            // Clone notes for the duplicated track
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

            // Clone expressive MIDI events for the duplicated track
            auto midiEventsNode = projectState->getState().getChildWithName(Project::IDs::MIDI_EVENTS);
            if (midiEventsNode.isValid())
            {
                juce::Array<juce::ValueTree> eventClones;
                for (const auto& ev : midiEventsNode)
                {
                    if (ev.hasType(Project::IDs::MIDI_EVENT)
                        && (int)ev.getProperty(Project::IDs::channel, 0) == index)
                    {
                        auto copy = ev.createCopy();
                        copy.setProperty(Project::IDs::channel, newIdx, nullptr);
                        eventClones.add(copy);
                    }
                }
                for (auto& c : eventClones)
                    midiEventsNode.addChild(c, -1, nullptr);
            }

            bindToProject(*projectState);
            if (auto* dup = getTrackHeader(newIdx))
            {
                dup->setTrackColour(srcColour);
                dup->setSelectedInstrument(effectiveInst);
            }
            selectTrack(newIdx);
            listeners.call(&Listener::trackInstrumentSelected, newIdx, effectiveInst);
            return;
        }
    }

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

void TrackListComponent::setMasterWavPlaybackMode(bool isMasterWav)
{
    const bool changed = (masterWavPlaybackMode != isMasterWav);
    masterWavPlaybackMode = isMasterWav;
    for (auto* header : trackHeaders)
    {
        if (header != nullptr)
            header->setMasterWavBypassed(isMasterWav && header->getTrackType() != TrackType::Audio);
    }
    if (changed)
        repaint();
}

int TrackListComponent::getTrackHeightFor(int index) const
{
    if (index >= 0 && index < trackHeaders.size() && trackHeaders[index]->isExpanded())
        return expandedTrackHeight;
    return trackHeight;
}

void TrackListComponent::removeTrack(int index)
{
    if (projectState != nullptr)
    {
        if (projectState->removeTrack(index))
        {
            bindToProject(*projectState);
            return;
        }
        return;
    }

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

const TrackHeaderComponent* TrackListComponent::getTrackHeader(int index) const
{
    if (index >= 0 && index < trackHeaders.size())
        return trackHeaders[index];
    return nullptr;
}

void TrackListComponent::setBottomScrollPadding(int padPx)
{
    const int clamped = juce::jmax(0, padPx);
    if (bottomScrollPadding != clamped)
    {
        bottomScrollPadding = clamped;
        updateLayout();
    }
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
    const int prevSelected = selectedTrackIndex;

    // Preserve expanded state by track index across rebinds
    std::vector<bool> prevExpanded((size_t)trackHeaders.size(), false);
    for (int i = 0; i < trackHeaders.size(); ++i)
        prevExpanded[(size_t)i] = trackHeaders[i]->isExpanded();
    
    // Collect tracks from project state ordered by IDs::index
    auto mixerNode = state.getMixerNode();
    std::vector<juce::ValueTree> trackNodes;
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
            if (child.hasType(Project::IDs::TRACK))
                trackNodes.push_back(child);
    }

    std::stable_sort(trackNodes.begin(), trackNodes.end(), [](const juce::ValueTree& a, const juce::ValueTree& b) {
        return (int)a.getProperty(Project::IDs::index, 0) < (int)b.getProperty(Project::IDs::index, 0);
    });
    
    // If no tracks, create 4 defaults via getTrackNode
    if (trackNodes.empty())
    {
        for (int i = 0; i < 4; ++i)
        {
            auto node = state.getTrackNode(i);
            if (node.isValid())
                trackNodes.push_back(node);
        }
    }
    
    // Update track count and bind to nodes
    setTrackCount((int)trackNodes.size());
    
    for (int i = 0; i < trackHeaders.size(); ++i)
    {
        auto trackNode = trackNodes[(size_t)i];
        trackHeaders[i]->setTrackIndex(i);
        if (inputChannelNamesProvider)
            trackHeaders[i]->setInputChannelNamesProvider(inputChannelNamesProvider);
        bool isAudio = false;
        if (trackNode.isValid())
        {
            isAudio = Project::ProjectState::isAudioTrack(trackNode);
            trackHeaders[i]->setTrackType(isAudio ? TrackType::Audio : TrackType::MIDI);
            if (isAudio)
                trackHeaders[i]->setTrackColour(juce::Colour(0xFF2196F3));
            trackHeaders[i]->bindToTrackNode(trackNode);
        }
        trackHeaders[i]->setMasterWavBypassed(masterWavPlaybackMode && !isAudio);
        if ((size_t)i < prevExpanded.size())
            trackHeaders[i]->setExpanded(prevExpanded[(size_t)i]);
    }
    
    updateLayout();
    refreshTrackTakeBadges();

    // Preserve selection if still valid, else select first track
    if (!trackHeaders.isEmpty())
        selectTrack(juce::jlimit(0, trackHeaders.size() - 1, prevSelected));
}

void TrackListComponent::refreshTrackTakeBadges()
{
    for (int i = 0; i < trackHeaders.size(); ++i)
    {
        if (projectState != nullptr)
        {
            const int count = projectState->getTakeCountForTrack(i);
            const int active = projectState->getActiveTakeNumberForTrack(i);
            const auto ratings = projectState->getTakeRatingsForTrack(i);
            trackHeaders[i]->setTakeInfo(count, active, ratings);
        }
        else
        {
            trackHeaders[i]->setTakeInfo(0, 0, {});
        }
    }
}

void TrackListComponent::setMidiTrackRecordOverdubState(int activeProjectTrackIndex, bool recArmed, bool overdubArmed)
{
    for (int i = 0; i < trackHeaders.size(); ++i)
    {
        auto* header = trackHeaders[i];
        if (header == nullptr || header->getTrackType() == TrackType::Audio)
            continue;

        if (i == activeProjectTrackIndex)
            header->setMidiRecordOverdubState(recArmed, overdubArmed);
        else
            header->setMidiRecordOverdubState(false, false);
    }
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
    if (track == nullptr)
        return;
    DBG("Track " + juce::String(track->getTrackIndex() + 1) + " arm: " + (armed ? "ON" : "OFF"));
    listeners.call(&Listener::trackArmChanged, track->getTrackIndex(), armed);
}

void TrackListComponent::trackOverdubToggled(TrackHeaderComponent* track, bool overdub)
{
    if (track == nullptr)
        return;
    DBG("Track " + juce::String(track->getTrackIndex() + 1) + " overdub: " + (overdub ? "ON" : "OFF"));
    listeners.call(&Listener::trackOverdubChanged, track->getTrackIndex(), overdub);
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

void TrackListComponent::trackMonitorModeChanged(TrackHeaderComponent* track, int monitorMode)
{
    if (track != nullptr)
        listeners.call(&Listener::trackMonitorModeChanged, track->getTrackIndex(), monitorMode);
}

void TrackListComponent::trackAudioInputChanged(TrackHeaderComponent* track, int inputChannelIndex, bool isStereo, bool forceRetry)
{
    if (track != nullptr)
        listeners.call(&Listener::trackAudioInputChanged, track->getTrackIndex(), inputChannelIndex, isStereo, forceRetry);
}

void TrackListComponent::trackImportAudioRequested(TrackHeaderComponent* track)
{
    if (track != nullptr)
        listeners.call(&Listener::trackImportAudioRequested, track->getTrackIndex());
}

void TrackListComponent::trackAudioControlsRequested(TrackHeaderComponent* track)
{
    if (track == nullptr)
        return;
    if (!track->isExpanded())
    {
        track->setExpanded(true);
        updateLayout();
        listeners.call(&Listener::trackExpandedChanged, track->getTrackIndex(), true);
    }
    selectTrack(track->getTrackIndex());
}

void TrackListComponent::trackOpenFxChainRequested(TrackHeaderComponent* track)
{
    if (track != nullptr)
        listeners.call(&Listener::trackOpenFxChainRequested, track->getTrackIndex());
}

void TrackListComponent::trackOpenPluginEditorRequested(TrackHeaderComponent* track)
{
    if (track != nullptr)
        listeners.call(&Listener::trackOpenPluginEditorRequested, track->getTrackIndex());
}

void TrackListComponent::trackOpenSynthInspectorRequested(TrackHeaderComponent* track)
{
    if (track != nullptr)
        listeners.call(&Listener::trackOpenSynthInspectorRequested, track->getTrackIndex());
}

void TrackListComponent::trackTakePillClicked(TrackHeaderComponent* track, int oneBasedTakeNumber)
{
    if (track != nullptr)
        listeners.call(&Listener::trackTakePillClicked, track->getTrackIndex(), oneBasedTakeNumber);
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

void TrackListComponent::setInstalledVst3Plugins(const std::vector<std::pair<juce::String, juce::String>>& idAndDisplayName)
{
    installedVst3Plugins = idAndDisplayName;
    for (auto* header : trackHeaders)
        header->setInstalledVst3Plugins(installedVst3Plugins);
}

//==============================================================================
TrackListComponent::SectionLayoutSummary TrackListComponent::computeVerticalLayout() const
{
    SectionLayoutSummary summary;
    int y = 0;

    int midiCount = 0;
    int audioCount = 0;
    for (auto* header : trackHeaders)
    {
        if (header->getTrackType() == TrackType::Audio)
            ++audioCount;
        else
            ++midiCount;
    }

    if (midiCount > 0)
    {
        summary.hasMidi = true;
        summary.midiHeaderY = y;
        y += sectionHeaderHeight;

        for (int i = 0; i < trackHeaders.size(); ++i)
        {
            if (trackHeaders[i]->getTrackType() != TrackType::Audio)
            {
                const int h = getTrackHeightFor(i);
                summary.tracks.push_back({ i, y, h, false });
                y += h;
            }
        }
    }

    if (audioCount > 0)
    {
        summary.hasAudio = true;
        summary.audioHeaderY = y;
        y += sectionHeaderHeight;

        for (int i = 0; i < trackHeaders.size(); ++i)
        {
            if (trackHeaders[i]->getTrackType() == TrackType::Audio)
            {
                const int h = getTrackHeightFor(i);
                summary.tracks.push_back({ i, y, h, true });
                y += h;
            }
        }
    }

    summary.totalHeight = y;
    return summary;
}

void TrackListComponent::updateLayout()
{
    int width = viewport.getWidth();
    if (width <= 0) width = 240;  // Fallback width

    const auto layout = computeVerticalLayout();

    if (layout.hasMidi)
    {
        midiSectionHeader->setVisible(true);
        midiSectionHeader->setBounds(0, layout.midiHeaderY, width, sectionHeaderHeight);
    }
    else
    {
        midiSectionHeader->setVisible(false);
    }

    if (layout.hasAudio)
    {
        audioSectionHeader->setVisible(true);
        audioSectionHeader->setBounds(0, layout.audioHeaderY, width, sectionHeaderHeight);
    }
    else
    {
        audioSectionHeader->setVisible(false);
    }

    for (const auto& entry : layout.tracks)
    {
        if (entry.trackIndex >= 0 && entry.trackIndex < trackHeaders.size())
            trackHeaders[entry.trackIndex]->setBounds(0, entry.y, width, entry.height);
    }

    const int minHeight = viewport.getMaximumVisibleHeight();
    contentComponent.setSize(width, juce::jmax(layout.totalHeight + bottomScrollPadding, minHeight));
}

juce::Colour TrackListComponent::getNextTrackColour()
{
    int index = trackHeaders.size() % trackColours.size();
    return trackColours[index];
}

} // namespace UI
