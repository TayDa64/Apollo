/*
  ==============================================================================

    MainComponent.cpp
    
    Implementation of the root UI component.

  ==============================================================================
*/

#include "MainComponent.h"
#include "Project/DawToolExecutor.h"
#include "UI/GenerationSummaryDialog.h"
#include "UI/Theme/ColourScheme.h"
#include "UI/Theme/LayoutConstants.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
constexpr const char* kSampleInstrumentPrefix = "sample:";
constexpr const char* kGenerateLogName = "juce_generate.log";

bool isSampleInstrumentId(const juce::String& instrumentId)
{
    return instrumentId.startsWithIgnoreCase(kSampleInstrumentPrefix);
}

bool isDefaultSynthInstrumentId(const juce::String& instrumentId)
{
    return instrumentId.isEmpty() || instrumentId == "default_sine";
}

bool isGeneratedMidiProgramInstrumentId(const juce::String& instrumentId)
{
    return instrumentId.startsWithIgnoreCase("gm_program:")
        || instrumentId.startsWithIgnoreCase("midi:");
}

juce::File sampleFileFromInstrumentId(const juce::String& instrumentId)
{
    auto path = instrumentId.fromFirstOccurrenceOf(kSampleInstrumentPrefix, false, false).trim();
    return juce::File(path);
}

void parseExplicitGmProgramAndBank(const juce::ValueTree& trackNode,
                                   const juce::String& instrumentId,
                                   int audioTrackIndex,
                                   int& outProgram,
                                   int& outBank)
{
    outProgram = -1;
    outBank = 0;

    bool isDrum = (audioTrackIndex == 9)
        || instrumentId.equalsIgnoreCase("midi:drums")
        || instrumentId.equalsIgnoreCase("gm_program:drums");

    if (trackNode.isValid())
    {
        if (trackNode.hasProperty(Project::IDs::midiProgram))
        {
            const int prog = (int)trackNode.getProperty(Project::IDs::midiProgram, -1);
            if (prog >= 0 && prog <= 127)
                outProgram = prog;
        }
        const auto midiInstName = trackNode.getProperty(Project::IDs::midiInstrumentName).toString();
        const auto trackName = trackNode.getProperty(Project::IDs::name).toString();
        if (midiInstName.containsIgnoreCase("drum") || trackName.equalsIgnoreCase("drums"))
            isDrum = true;
    }

    if (instrumentId.startsWithIgnoreCase("gm_program:"))
    {
        const juce::String suffix = instrumentId.substring(11).trim();
        if (suffix.equalsIgnoreCase("drums"))
        {
            isDrum = true;
            if (outProgram < 0)
                outProgram = 0;
        }
        else if (suffix.isNotEmpty() && suffix.containsOnly("0123456789"))
        {
            outProgram = juce::jlimit(0, 127, suffix.getIntValue());
        }
    }

    if (isDrum)
    {
        outBank = 128;
        if (outProgram < 0)
            outProgram = 0;
    }
    else
    {
        outBank = 0;
    }
}

juce::String normalizeGeneratedMultiSampleInstrumentId(const juce::String& candidatePathOrId)
{
    const juce::String trimmed = candidatePathOrId.trim();
    const juce::String lower = trimmed.toLowerCase();
    if (lower.startsWith("analog:")
        || lower.startsWith("sf2:")
        || lower.startsWith("sfz:")
        || lower.startsWith("xpm:")
        || lower.startsWith("expansion:")
        || lower.startsWith("vst3:"))
    {
        return trimmed;
    }

    const juce::File assetFile(trimmed);
    if (!assetFile.existsAsFile())
        return {};

    if (lower.endsWith(".sf2"))
        return "sf2:" + assetFile.getFullPathName();
    if (lower.endsWith(".sfz"))
        return "sfz:" + assetFile.getFullPathName();
    if (lower.endsWith(".xpm"))
        return assetFile.getFullPathName();

    return {};
}

juce::var parseInstrumentCatalogPayload(const juce::String& json)
{
    auto parsedJSON = juce::JSON::parse(json);
    if (parsedJSON.isVoid())
        return {};

    // Backend may send a compact OSC payload plus a manifest file to avoid size limits.
    auto manifestVar = parsedJSON.getProperty("manifest_path", juce::var());
    if (manifestVar.isString())
    {
        juce::File manifestFile(manifestVar.toString());
        if (manifestFile.existsAsFile())
        {
            auto manifestJSON = juce::JSON::parse(manifestFile.loadFileAsString());
            if (!manifestJSON.isVoid())
                parsedJSON = manifestJSON;
        }
    }

    return parsedJSON;
}

int libraryDropdownCategoryRank(const juce::String& category)
{
    const auto label = category.fromLastOccurrenceOf(juce::String::fromUTF8("\xC2\xB7"), false, false).trim().toLowerCase();

    if (label == "bass") return 0;
    if (label == "keys") return 1;
    if (label == "guitar") return 2;
    if (label == "strings") return 3;
    if (label == "brass") return 4;
    if (label == "drums") return 5;
    if (label == "fx") return 6;
    if (label == "synth") return 7;
    if (label == "pad") return 8;
    return 9;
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

juce::String libraryDropdownCategoryLabel(juce::String category)
{
    auto label = category.fromLastOccurrenceOf(juce::String::fromUTF8("\xC2\xB7"), false, false).trim();
    if (label.isEmpty())
        label = category.trim();
    return label.toLowerCase();
}

juce::String cleanLibraryDropdownDisplayName(juce::String name, const juce::String& category)
{
    const auto originalName = name;
    auto displayName = name.trim();

    bool strippedSourcePrefix = true;
    while (strippedSourcePrefix && displayName.isNotEmpty())
    {
        strippedSourcePrefix = stripLeadingDisplayToken(displayName, "Inst")
                               || stripLeadingDisplayToken(displayName, "RnB");
    }

    const auto label = libraryDropdownCategoryLabel(category);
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

juce::String categorizeLibraryInstrument(const InstrumentInfo& info)
{
    juce::String text = (info.category + " " + info.subcategory + " " + info.name + " " + info.filename).toLowerCase();
    if (!info.tags.isEmpty())
        text << " " << info.tags.joinIntoString(" ").toLowerCase();

    auto hasAny = [&text](std::initializer_list<const char*> terms)
    {
        for (const auto* term : terms)
        {
            if (text.contains(term))
                return true;
        }
        return false;
    };

    if (hasAny({ "bass", "808", "sub" })) return "Bass";
    if (hasAny({ "key", "keys", "piano", "rhodes", "clav", "epiano", "organ", "hammond" })) return "Keys";
    if (hasAny({ "guitar", "gtr" })) return "Guitar";
    if (hasAny({ "string", "strings", "violin", "viola", "cello", "ensemble" })) return "Strings";
    if (hasAny({ "brass", "horn", "trumpet", "trombone", "sax" })) return "Brass";
    if (hasAny({ "drum", "kick", "snare", "clap", "hat", "hihat", "perc", "percussion", "tom", "cymbal", "rim" })) return "Drums";
    if (hasAny({ "fx", "sfx", "effect", "riser", "impact", "sweep", "noise", "texture" })) return "FX";
    if (hasAny({ "pad", "atmos", "choir", "voice", "vocal" })) return "Pad";
    if (hasAny({ "synth", "lead", "pluck", "arp", "analog" })) return "Synth";

    return "Other";
}

juce::String libraryDropdownDisplayName(const InstrumentInfo& info, const juce::File& sampleFile, const juce::String& sectionCategory)
{
    auto displayName = InstrumentInfo::sanitiseDisplayName(info.name).trim();
    if (displayName.isEmpty())
        displayName = InstrumentInfo::sanitiseDisplayName(info.originalName).trim();
    if (displayName.isEmpty())
        displayName = InstrumentInfo::sanitiseDisplayName(sampleFile.getFileNameWithoutExtension()).trim();
    if (displayName.isEmpty())
        displayName = sampleFile.getFileName();

    return cleanLibraryDropdownDisplayName(displayName, sectionCategory);
}

juce::String extractCollectionNameForSample(const juce::File& sampleFile)
{
    auto dir = sampleFile.getParentDirectory();
    for (int depth = 0; depth < 4 && dir.exists(); ++depth)
    {
        auto parent = dir.getParentDirectory();
        const auto parentName = parent.getFileName().toLowerCase();
        if (parentName == "expansions" || parentName == "instruments" || parentName == "samples")
            return dir.getFileName();
        dir = parent;
    }
    const auto fallback = sampleFile.getParentDirectory().getFileName();
    return fallback.isNotEmpty() ? fallback : juce::String("User Library");
}

std::vector<UI::InstrumentMenuItem> buildLibraryDropdownItemsFromCatalog(const juce::String& json)
{
    std::vector<UI::InstrumentMenuItem> items;
    auto parsedJSON = parseInstrumentCatalogPayload(json);
    auto* instrumentsObj = parsedJSON.getProperty("instruments", juce::var()).getDynamicObject();
    if (instrumentsObj == nullptr)
        return items;

    std::set<std::string> seenIds;
    std::set<std::string> seenPaths;

    for (const auto& prop : instrumentsObj->getProperties())
    {
        auto* arr = prop.value.getArray();
        if (arr == nullptr)
            continue;

        for (const auto& instVar : *arr)
        {
            auto info = InstrumentInfo::fromJSON(instVar);
            if (info.category.isEmpty())
                info.category = prop.name.toString();

            juce::File sampleFile(info.absolutePath);
            if (!sampleFile.existsAsFile())
                continue;

            const auto absolutePath = sampleFile.getFullPathName();
            const auto pathKey = absolutePath.toLowerCase().toStdString();
            const auto itemId = juce::String(kSampleInstrumentPrefix) + absolutePath;
            const auto idKey = itemId.toLowerCase().toStdString();

            if (seenPaths.find(pathKey) != seenPaths.end() || seenIds.find(idKey) != seenIds.end())
                continue;

            seenPaths.insert(pathKey);
            seenIds.insert(idKey);

            const auto displayCategory = categorizeLibraryInstrument(info);

            UI::InstrumentMenuItem item;
            item.id = itemId;
            item.name = libraryDropdownDisplayName(info, sampleFile, displayCategory);
            item.category = displayCategory;
            item.collection = extractCollectionNameForSample(sampleFile);
            items.push_back(item);
        }
    }

    std::sort(items.begin(), items.end(), [](const UI::InstrumentMenuItem& a, const UI::InstrumentMenuItem& b)
    {
        const int categoryRankA = libraryDropdownCategoryRank(a.category);
        const int categoryRankB = libraryDropdownCategoryRank(b.category);
        if (categoryRankA != categoryRankB)
            return categoryRankA < categoryRankB;

        const auto categoryA = a.category.toLowerCase();
        const auto categoryB = b.category.toLowerCase();
        if (categoryA != categoryB)
            return categoryA < categoryB;

        const auto nameA = a.name.toLowerCase();
        const auto nameB = b.name.toLowerCase();
        if (nameA != nameB)
            return nameA < nameB;

        return a.id.toLowerCase() < b.id.toLowerCase();
    });

    return items;
}

juce::String sampleLayerPathHintFromPatch(const juce::var& patchVar)
{
    auto* patchObj = patchVar.getDynamicObject();
    if (patchObj == nullptr)
        return {};

    auto sampleLayers = patchObj->getProperty("sample_layers");
    auto* sampleLayerArray = sampleLayers.getArray();
    if (sampleLayerArray == nullptr || sampleLayerArray->size() != 1)
        return {};

    auto* layerObj = (*sampleLayerArray)[0].getDynamicObject();
    if (layerObj == nullptr)
        return {};

    return layerObj->getProperty("path_hint").toString().trim();
}

bool isRockFamilyGenre(const juce::String& genre)
{
    if (genre.isEmpty())
        return false;

    const auto g = genre.toLowerCase().replaceCharacter('_', ' ');

    // Exact matches
    if (g == "rock")
        return true;

    // Rock family genres (check contains to handle variations like "classic_rock", "classic rock", etc.)
    return g.contains("rock") && (g.contains("classic") || g.contains("alternative") ||
                                    g.contains("grunge") || g.contains("punk") ||
                                    g.contains("indie") || g.contains("hard") ||
                                    g.contains("soft") || g.contains("prog"));
}

std::vector<juce::String> preferredCategoriesForTrack(const juce::String& trackName, const juce::String& genre)
{
    const auto name = trackName.toLowerCase();
    const bool isRock = isRockFamilyGenre(genre);

    // Explicit guitar mention in track name always prefers guitar first
    if (name.contains("guitar"))
        return { "guitar", "keys", "synth", "pad", "strings", "brass" };

    if (name.contains("drum") || name.contains("perc"))
        return { "kick", "snare", "clap", "hihat", "perc", "drums" };

    if (name.contains("bass") || name.contains("808"))
        return { "bass", "808" };

    if (name.contains("chord") || name.contains("pad") || name.contains("keys") || name.contains("piano"))
    {
        if (isRock)
            return { "guitar", "pad", "keys", "synth", "strings", "brass" };
        return { "pad", "keys", "synth", "strings", "brass" };
    }

    if (name.contains("melody") || name.contains("lead") || name.contains("arp"))
    {
        if (isRock)
            return { "guitar", "synth", "keys", "strings", "brass", "pad" };
        return { "synth", "keys", "strings", "brass", "pad" };
    }

    return { "synth", "keys", "pad", "strings", "brass", "bass" };
}

juce::var findMetadataEntryForMidi(const juce::File& midiFile)
{
    auto metadataFile = midiFile.getParentDirectory().getChildFile("project_metadata.json");
    if (!metadataFile.existsAsFile())
        return {};

    // Cache the parsed project_metadata.json index by (path, mtime, size) so loading a song
    // performs O(1) hash lookups instead of re-reading and re-parsing 150KB+ JSON 4x per load.
    struct ProjectMetadataIndexCache
    {
        juce::CriticalSection lock;
        juce::String metadataPath;
        juce::int64 modTimeMs = 0;
        juce::int64 fileSize = -1;
        std::unordered_map<std::string, juce::var> byMidiLower;
    };

    static ProjectMetadataIndexCache cache;

    const auto targetKey = midiFile.getFileName().toLowerCase().toStdString();
    if (targetKey.empty())
        return {};

    const auto fullPath = metadataFile.getFullPathName();
    const auto modTimeMs = metadataFile.getLastModificationTime().toMilliseconds();
    const auto fileSize = metadataFile.getSize();

    const juce::ScopedLock sl(cache.lock);
    if (cache.metadataPath != fullPath
        || cache.modTimeMs != modTimeMs
        || cache.fileSize != fileSize)
    {
        cache.metadataPath = fullPath;
        cache.modTimeMs = modTimeMs;
        cache.fileSize = fileSize;
        cache.byMidiLower.clear();

        auto json = juce::JSON::parse(metadataFile);
        if (auto* obj = json.getDynamicObject())
        {
            auto indexEntry = [&](const juce::var& entry)
            {
                if (auto* entryObj = entry.getDynamicObject())
                {
                    auto outputs = entryObj->getProperty("outputs");
                    if (auto* outputsObj = outputs.getDynamicObject())
                    {
                        const auto midiRel = outputsObj->getProperty("midi").toString().trim();
                        if (midiRel.isNotEmpty())
                        {
                            const int lastSlash = midiRel.lastIndexOfAnyOf("\\/");
                            const auto fileName = lastSlash >= 0 ? midiRel.substring(lastSlash + 1) : midiRel;
                            const auto key = fileName.toLowerCase().toStdString();
                            if (!key.empty())
                                cache.byMidiLower[key] = entry;
                        }
                    }
                }
            };

            // Lowest priority first so newest generation_history entry and current always win
            for (const auto& histKey : { juce::Identifier("history"), juce::Identifier("generation_history") })
            {
                auto history = obj->getProperty(histKey);
                if (auto* arr = history.getArray())
                {
                    for (int i = 0; i < arr->size(); ++i)
                        indexEntry((*arr)[i]);
                }
            }

            indexEntry(obj->getProperty("current"));
        }
    }

    auto it = cache.byMidiLower.find(targetKey);
    if (it != cache.byMidiLower.end())
        return it->second;

    return {};
}

void parseSongContextFromFilename(const juce::File& midiFile,
                                  juce::String& outGenre,
                                  juce::String& outKey,
                                  juce::String& outMode,
                                  int* outBpm = nullptr)
{
    // Canonical Apollo/MUSE filename:
    //   <genre>_<bpm>bpm_<key><scale>[_regen_bX-Y][_YYYYMMDD_HHMMSS]
    const auto stem = midiFile.getFileNameWithoutExtension().trim();
    if (stem.isEmpty())
        return;

    const auto tokens = juce::StringArray::fromTokens(stem, "_", "");
    int bpmIdx = -1;
    for (int i = 1; i < tokens.size(); ++i)
    {
        const auto tok = tokens[i].toLowerCase();
        if (tok.endsWith("bpm") && tok.dropLastCharacters(3).containsOnly("0123456789") && tok.length() > 3)
        {
            bpmIdx = i;
            break;
        }
    }
    if (bpmIdx < 1)
        return;

    if (outBpm != nullptr && *outBpm <= 0)
    {
        const int parsedBpm = tokens[bpmIdx].dropLastCharacters(3).getIntValue();
        if (parsedBpm >= 20 && parsedBpm <= 300)
            *outBpm = parsedBpm;
    }

    if (outGenre.isEmpty())
    {
        juce::StringArray genreParts;
        for (int i = 0; i < bpmIdx; ++i)
            genreParts.add(tokens[i]);
        const auto parsedGenre = genreParts.joinIntoString("_").trim();
        if (parsedGenre.isNotEmpty() && !parsedGenre.equalsIgnoreCase("auto"))
            outGenre = parsedGenre;
    }

    if (bpmIdx + 1 < tokens.size())
    {
        const auto keyScale = tokens[bpmIdx + 1].trim();
        if (keyScale.isNotEmpty())
        {
            juce::String keyPart = keyScale.substring(0, 1).toUpperCase();
            juce::String rest = keyScale.substring(1);
            if (rest.startsWithIgnoreCase("sharp"))
            {
                keyPart += "#";
                rest = rest.substring(5);
            }
            else if (rest.startsWithIgnoreCase("flat"))
            {
                keyPart += "b";
                rest = rest.substring(4);
            }
            else if (rest.startsWith("#") || rest.startsWith("b"))
            {
                keyPart += rest.substring(0, 1);
                rest = rest.substring(1);
            }

            if (outKey.isEmpty() && keyPart.isNotEmpty())
                outKey = keyPart;
            if (outMode.isEmpty() && rest.isNotEmpty())
            {
                auto modeText = rest.toLowerCase();
                // Preserve two-part scale names split by underscore (e.g. pentatonic_major, tizita_major, harmonic_minor)
                if (bpmIdx + 2 < tokens.size())
                {
                    const auto nextTok = tokens[bpmIdx + 2].toLowerCase();
                    if (nextTok == "major" || nextTok == "minor")
                        modeText << "_" << nextTok;
                }
                outMode = modeText;
            }
        }
    }
}

void hydrateSongContextFromMidiFile(const juce::File& midiFile,
                                    juce::String& outPrompt,
                                    juce::String& outGenre,
                                    juce::String& outKey,
                                    juce::String& outMode,
                                    GenerationResult* outHydrated = nullptr,
                                    int* outBpm = nullptr)
{
    if (!midiFile.existsAsFile())
        return;

    // 1. project_metadata.json (current + generation_history)
    if (auto entry = findMetadataEntryForMidi(midiFile); auto* entryObj = entry.getDynamicObject())
    {
        const auto savedPrompt = entryObj->getProperty("prompt").toString().trim();
        if (savedPrompt.isNotEmpty())
            outPrompt = savedPrompt;

        if (auto parsed = entryObj->getProperty("parsed"); auto* parsedObj = parsed.getDynamicObject())
        {
            const auto parsedGenre = parsedObj->getProperty("genre").toString().trim();
            if (parsedGenre.isNotEmpty() && !parsedGenre.equalsIgnoreCase("auto"))
            {
                outGenre = parsedGenre;
                if (outHydrated != nullptr)
                    outHydrated->genre = parsedGenre;
            }
            if (outBpm != nullptr && *outBpm <= 0)
            {
                const int parsedBpm = (int)std::round((double)parsedObj->getProperty("bpm"));
                if (parsedBpm >= 20 && parsedBpm <= 300)
                    *outBpm = parsedBpm;
            }
            const auto parsedKey = parsedObj->getProperty("key").toString().trim();
            if (parsedKey.isNotEmpty())
                outKey = parsedKey;
            const auto parsedScale = parsedObj->getProperty("scale").toString().trim();
            if (parsedScale.isNotEmpty())
                outMode = parsedScale;
        }
        if (outHydrated != nullptr)
        {
            if (auto outputs = entryObj->getProperty("outputs"); auto* outputsObj = outputs.getDynamicObject())
            {
                outHydrated->instrumentsUsed = outputsObj->getProperty("instruments_used");
                outHydrated->instrumentPatches = outputsObj->getProperty("instrument_patches");
                outHydrated->rendererPath = outputsObj->getProperty("renderer_path").toString().trim();
                outHydrated->orchestralStagePresetResolved = outputsObj->getProperty("orchestral_stage_preset_resolved").toString().trim();
            }
        }
    }

    // 2. Sibling *_render_report.json fallback
    auto reportFile = midiFile.getParentDirectory().getChildFile(midiFile.getFileNameWithoutExtension() + "_render_report.json");
    if (reportFile.existsAsFile())
    {
        auto reportJson = juce::JSON::parse(reportFile);
        if (auto* reportObj = reportJson.getDynamicObject())
        {
            if (outGenre.isEmpty())
            {
                auto g = reportObj->getProperty("genre_normalized").toString().trim();
                if (g.isEmpty())
                {
                    if (auto pm = reportObj->getProperty("prompt_meta"); auto* pmObj = pm.getDynamicObject())
                        g = pmObj->getProperty("genre").toString().trim();
                }
                if (g.isNotEmpty() && !g.equalsIgnoreCase("auto"))
                {
                    outGenre = g;
                    if (outHydrated != nullptr)
                        outHydrated->genre = g;
                }
            }
            if (outBpm != nullptr && *outBpm <= 0)
            {
                if (auto pm = reportObj->getProperty("prompt_meta"); auto* pmObj = pm.getDynamicObject())
                {
                    const int b = (int)std::round((double)pmObj->getProperty("bpm"));
                    if (b >= 20 && b <= 300)
                        *outBpm = b;
                }
            }
            if (outKey.isEmpty())
            {
                if (auto pm = reportObj->getProperty("prompt_meta"); auto* pmObj = pm.getDynamicObject())
                {
                    const auto k = pmObj->getProperty("key").toString().trim();
                    if (k.isNotEmpty())
                        outKey = k;
                }
            }
            if (outHydrated != nullptr)
            {
                if (outHydrated->rendererPath.isEmpty())
                    outHydrated->rendererPath = reportObj->getProperty("renderer_path").toString().trim();
                if (outHydrated->instrumentPatches.isVoid())
                    outHydrated->instrumentPatches = reportObj->getProperty("instrument_patches");
            }
        }
    }

    // 3. Canonical filename fallback (<genre>_<bpm>bpm_<key><scale>_...)
    parseSongContextFromFilename(midiFile, outGenre, outKey, outMode, outBpm);
    if (outHydrated != nullptr && outGenre.isNotEmpty())
        outHydrated->genre = outGenre;
}

juce::var loadGeneratedOutputPropertyForCurrentMidi(const juce::String& midiPath,
                                                    const juce::String& propertyName)
{
    if (midiPath.isEmpty())
        return {};

    auto entry = findMetadataEntryForMidi(juce::File(midiPath));
    if (auto* entryObj = entry.getDynamicObject())
    {
        auto outputs = entryObj->getProperty("outputs");
        if (auto* outputsObj = outputs.getDynamicObject())
            return outputsObj->getProperty(juce::Identifier(propertyName));
    }

    return {};
}

juce::File findSiblingMasteredAudioForMidi(const juce::File& midiFile)
{
    if (!midiFile.existsAsFile())
        return {};

    // 1. Check project_metadata.json outputs.audio first
    auto entry = findMetadataEntryForMidi(midiFile);
    if (auto* entryObj = entry.getDynamicObject())
    {
        auto outputs = entryObj->getProperty("outputs");
        if (auto* outputsObj = outputs.getDynamicObject())
        {
            auto audioRel = outputsObj->getProperty("audio").toString().trim();
            if (audioRel.isNotEmpty())
            {
                juce::File direct(audioRel);
                if (direct.existsAsFile())
                    return direct;
                auto inSameDir = midiFile.getParentDirectory().getChildFile(juce::File(audioRel).getFileName());
                if (inSameDir.existsAsFile())
                    return inSameDir;
            }
        }
    }

    // 2. Fall back to sibling audio file sharing the exact same basename
    for (const auto* ext : { ".wav", ".wave", ".flac", ".aiff", ".aif" })
    {
        auto candidate = midiFile.withFileExtension(ext);
        if (candidate.existsAsFile())
            return candidate;
    }

    return {};
}

std::vector<juce::String> patchFamilyKeywords(const juce::String& family)
{
    const auto normalized = family.toLowerCase();

    if (normalized == "guitar") return { "guitar", "gtr" };
    if (normalized == "keys") return { "keys", "piano", "rhodes", "clav", "epiano" };
    if (normalized == "bass") return { "bass", "808" };
    if (normalized == "synth") return { "synth", "analog" };
    if (normalized == "pad") return { "pad", "pads" };
    if (normalized == "brass") return { "brass", "horn", "trumpet", "trombone", "sax" };
    if (normalized == "strings") return { "strings", "violin", "cello", "ensemble" };
    if (normalized == "organ") return { "organ", "hammond", "drawbar" };
    if (normalized == "choir") return { "choir", "voice", "voices", "vocal" };
    if (normalized == "ethiopian_string") return { "krar", "masenqo", "begena", "ethio" };
    if (normalized == "ethiopian_flute") return { "washint", "flute", "reed" };

    return { normalized };
}

bool trackNameContainsAnyFamilyHint(const juce::String& trackName)
{
    static const std::vector<juce::String> knownHints = {
        "guitar", "gtr", "keys", "piano", "rhodes", "clav", "epiano",
        "bass", "synth", "organ", "hammond", "drawbar", "choir", "voice",
        "strings", "violin", "cello", "brass", "horn", "trumpet", "trombone",
        "sax", "krar", "masenqo", "washint", "begena", "flute", "reed"
    };

    const auto lowerName = trackName.toLowerCase();
    for (const auto& hint : knownHints)
    {
        if (lowerName.contains(hint))
            return true;
    }

    return false;
}

bool trackNameMatchesPatchFamily(const juce::String& trackName, const juce::String& family)
{
    const auto lowerName = trackName.toLowerCase();
    for (const auto& keyword : patchFamilyKeywords(family))
    {
        if (keyword.isNotEmpty() && lowerName.contains(keyword))
            return true;
    }

    return false;
}

bool trackNameMatchesPatchRole(const juce::String& trackName, const juce::String& role)
{
    const auto lowerName = trackName.toLowerCase();
    const auto normalizedRole = role.toLowerCase();

    if (normalizedRole == "bass")
        return lowerName.contains("bass") || lowerName.contains("808");

    if (normalizedRole == "chords")
        return lowerName.contains("chord") || lowerName.contains("guitar") || lowerName.contains("keys")
               || lowerName.contains("piano") || lowerName.contains("rhodes") || lowerName.contains("clav");

    if (normalizedRole == "melody")
        return lowerName.contains("melody") || lowerName.contains("lead") || lowerName.contains("arp")
               || lowerName.contains("hook") || lowerName.contains("solo") || lowerName.contains("synth")
               || lowerName.contains("brass") || lowerName.contains("horn") || lowerName.contains("trumpet")
               || lowerName.contains("trombone") || lowerName.contains("sax") || lowerName.contains("flute")
               || lowerName.contains("washint") || lowerName.contains("krar") || lowerName.contains("masenqo");

    if (normalizedRole == "pad")
        return lowerName.contains("pad") || lowerName.contains("strings") || lowerName.contains("organ")
               || lowerName.contains("choir");

    if (normalizedRole == "drone")
        return lowerName.contains("drone") || lowerName.contains("begena");

    if (normalizedRole == "drums" || normalizedRole == "perc")
        return lowerName.contains("drum") || lowerName.contains("perc");

    return false;
}

std::vector<juce::String> previewCategoriesForPatchFamily(const juce::String& family)
{
    const auto normalized = family.toLowerCase();

    if (normalized == "guitar") return { "guitar" };
    if (normalized == "keys") return { "keys" };
    if (normalized == "bass") return { "bass" };
    if (normalized == "synth") return { "synth" };
    if (normalized == "pad") return { "pad" };
    if (normalized == "brass") return { "brass" };
    if (normalized == "strings") return { "strings" };
    if (normalized == "organ") return { "keys", "pad" };
    if (normalized == "choir") return { "pad" };

    return {};
}

bool trackNameSupportsPatchFamily(const juce::String& trackName,
                                  const juce::String& genre,
                                  const juce::String& family)
{
    if (trackNameMatchesPatchFamily(trackName, family))
        return true;

    if (trackNameContainsAnyFamilyHint(trackName))
        return false;

    const auto previewCategories = previewCategoriesForPatchFamily(family);
    if (previewCategories.empty())
        return false;

    const auto preferred = preferredCategoriesForTrack(trackName, genre);
    for (const auto& category : previewCategories)
    {
        for (const auto& preferredCategory : preferred)
        {
            if (preferredCategory.equalsIgnoreCase(category))
                return true;
        }
    }

    return false;
}

juce::File inferRenderReportFile(const GenerationResult& result)
{
    if (result.renderReportPath.isNotEmpty())
    {
        juce::File explicitReport(result.renderReportPath);
        if (explicitReport.existsAsFile())
            return explicitReport;
    }

    auto candidateFor = [](const juce::String& path) -> juce::File
    {
        if (path.isEmpty())
            return {};
        juce::File file(path);
        if (!file.existsAsFile())
            return {};
        return file.getSiblingFile(file.getFileNameWithoutExtension() + "_render_report.json");
    };

    auto audioReport = candidateFor(result.audioPath);
    if (audioReport.existsAsFile())
        return audioReport;

    auto midiReport = candidateFor(result.midiPath);
    if (midiReport.existsAsFile())
        return midiReport;

    return {};
}

juce::String varArrayToCsv(const juce::var& value, int maxItems = 4)
{
    juce::StringArray out;
    if (auto* arr = value.getArray())
    {
        for (int i = 0; i < arr->size() && i < maxItems; ++i)
            out.add((*arr)[i].toString());
    }
    return out.joinIntoString(", ");
}

bool appendProgramSummary(juce::String& summary, const juce::var& statuses)
{
    if (!statuses.isArray())
        return false;

    auto* statusArray = statuses.getArray();
    juce::StringArray programBits;
    for (int i = 0; i < statusArray->size() && programBits.size() < 6; ++i)
    {
        if (auto* obj = (*statusArray)[i].getDynamicObject())
        {
            auto track = obj->getProperty("track_name").toString();
            auto names = varArrayToCsv(obj->getProperty("gm_program_names"), 3);
            auto family = obj->getProperty("patch_family").toString();
            auto sourceQuality = obj->getProperty("source_quality").toString();
            if (names.isNotEmpty())
            {
                juce::String bit;
                bit << track << "=" << names;
                if (sourceQuality.isNotEmpty())
                    bit << " [" << sourceQuality << "]";
                programBits.add(bit);
            }
            else if (family.isNotEmpty())
            {
                juce::String bit;
                bit << track << "=" << family;
                programBits.add(bit);
            }
        }
    }

    if (programBits.isEmpty())
        return false;

    summary << "Programs: " << programBits.joinIntoString("; ") << "\n";
    return true;
}

bool appendPipelineStageSummary(juce::String& summary, const juce::var& stages)
{
    if (!stages.isObject())
        return false;

    auto* stagesObj = stages.getDynamicObject();
    if (stagesObj == nullptr)
        return false;

    juce::StringArray stageNames;
    for (const auto& prop : stagesObj->getProperties())
    {
        auto name = prop.name.toString().upToFirstOccurrenceOf(".", false, false);
        if (name.isNotEmpty() && !stageNames.contains(name))
            stageNames.add(name);
    }

    if (!stageNames.isEmpty())
        summary << "Stages: " << stageNames.joinIntoString(", ") << "\n";

    auto profile = stagesObj->getProperty("fluidsynth_file_mastering.profile").toString();
    auto gainFloor = stagesObj->getProperty("fluidsynth_file_mastering.gain_floor").toString();
    auto reverb = stagesObj->getProperty("fluidsynth_file_mastering.reverb_send").toString();
    if (profile.isNotEmpty()) summary << "Profile: " << profile << "\n";
    if (reverb.isNotEmpty()) summary << "Reverb send: " << reverb << "\n";
    if (gainFloor.isNotEmpty()) summary << "Gain floor: " << gainFloor << "\n";

    return !stageNames.isEmpty() || profile.isNotEmpty() || reverb.isNotEmpty() || gainFloor.isNotEmpty();
}

void appendAnalysisSummary(juce::String& summary, const juce::var& rootVar)
{
    if (auto* root = rootVar.getDynamicObject())
    {
        if (auto audioAnalysis = root->getProperty("audio_analysis"); audioAnalysis.isObject())
        {
            if (auto* analysisObj = audioAnalysis.getDynamicObject())
            {
                summary << "Analysis: "
                        << (static_cast<bool>(analysisObj->getProperty("passed")) ? "passed" : "needs review")
                        << ", score=" << analysisObj->getProperty("genre_match_score").toString()
                        << "\n";
            }
        }
    }
}

juce::String summarizeRenderReport(const GenerationResult& result)
{
    juce::String summary;
    bool hasRenderer = false;
    bool hasPrograms = false;
    bool hasStages = false;

    if (result.rendererPath.isNotEmpty())
    {
        summary << "Renderer: " << result.rendererPath << "\n";
        hasRenderer = true;
    }

    if (result.trackProgramsJson.isNotEmpty())
        hasPrograms = appendProgramSummary(summary, juce::JSON::parse(result.trackProgramsJson));

    if (result.pipelineStagesJson.isNotEmpty())
        hasStages = appendPipelineStageSummary(summary, juce::JSON::parse(result.pipelineStagesJson));

    auto reportFile = inferRenderReportFile(result);
    if (!reportFile.existsAsFile())
        return summary.isNotEmpty() ? summary : "Render report: (not found)\n";

    auto parsed = juce::JSON::parse(reportFile);
    if (!parsed.isObject())
        return summary.isNotEmpty() ? summary : "Render report: (unreadable)\n";

    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return summary.isNotEmpty() ? summary : "Render report: (unreadable)\n";

    if (!hasRenderer)
        summary << "Renderer: " << root->getProperty("renderer_path").toString() << "\n";

    if (!hasPrograms)
        appendProgramSummary(summary, root->getProperty("track_realization_statuses"));

    appendAnalysisSummary(summary, parsed);

    if (!hasStages)
        appendPipelineStageSummary(summary, root->getProperty("pipeline_stages"));

    return summary;
}

juce::String firstUsefulGenerationDiagnosticLine(const juce::String& summary)
{
    juce::StringArray lines;
    lines.addLines(summary);

    for (const auto& line : lines)
    {
        const auto trimmed = line.trim();
        const auto lower = trimmed.toLowerCase();
        if (trimmed.isNotEmpty()
            && (lower.startsWith("programs:")
                || lower.startsWith("stages:")
                || lower.startsWith("profile:")
                || lower.startsWith("gain floor:")
                || lower.startsWith("reverb send:")))
            return trimmed;
    }

    return {};
}

juce::String summaryValueAfterPrefix(const juce::String& summary, const juce::String& prefix)
{
    juce::StringArray lines;
    lines.addLines(summary);

    for (const auto& line : lines)
    {
        const auto trimmed = line.trim();
        if (trimmed.startsWithIgnoreCase(prefix))
            return trimmed.fromFirstOccurrenceOf(prefix, false, true).trim();
    }

    return {};
}

juce::String compactRendererBadgeText(const juce::String& renderer)
{
    const auto trimmed = renderer.trim();
    if (trimmed.isEmpty())
        return {};

    if (trimmed.containsChar('/') || trimmed.containsChar('\\'))
    {
        const auto fileName = juce::File(trimmed).getFileNameWithoutExtension();
        if (fileName.isNotEmpty())
            return fileName;
    }

    return trimmed;
}

struct DefaultSynthPreviewSubset
{
    bool hasWaveform = false;
    int waveformId = 1;
    bool hasAttack = false;
    float attackSeconds = 0.001f;
    bool hasDecay = false;
    float decaySeconds = 0.0f;
    bool hasSustain = false;
    float sustainLevel = 1.0f;
    bool hasRelease = false;
    float releaseSeconds = 0.2f;
    bool hasCutoff = false;
    float cutoffHz = 16000.0f;
    bool hasCutoffVelocityDelta = false;
    float cutoffVelocityDeltaHz = 0.0f;
    bool hasLfoRate = false;
    float lfoRateHz = 0.0f;
    bool hasLfoDepth = false;
    float lfoDepth = 0.0f;

    bool hasAnyValue() const
    {
        return hasWaveform || hasAttack || hasDecay || hasSustain || hasRelease
               || hasCutoff || hasCutoffVelocityDelta || hasLfoRate || hasLfoDepth;
    }
};

int waveformIdForPatchAlgorithm(const juce::String& algorithm)
{
    const auto normalized = algorithm.toLowerCase();

    if (normalized == "sine") return 1;
    if (normalized == "triangle") return 2;
    if (normalized == "saw") return 3;
    if (normalized == "square" || normalized == "pulse") return 4;

    // The bounded JUCE preview path only supports sine/triangle/saw/square.
    // Richer/physical-model algorithms such as FM or Karplus-Strong therefore
    // fold down to a harmonic-safe Saw fallback for default-synth preview only.
    return 3;
}

DefaultSynthPreviewSubset buildDefaultSynthPreviewSubset(const juce::var& patchVar)
{
    DefaultSynthPreviewSubset subset;

    auto* patchObj = patchVar.getDynamicObject();
    if (patchObj == nullptr)
        return subset;

    auto synthesisVoice = patchObj->getProperty("synthesis_voice");
    auto* voiceObj = synthesisVoice.getDynamicObject();
    if (voiceObj == nullptr)
        return subset;

    if (auto oscillators = voiceObj->getProperty("oscillators"); oscillators.isArray() && oscillators.size() > 0)
    {
        if (auto* primaryOscillator = oscillators[0].getDynamicObject())
        {
            subset.hasWaveform = true;
            subset.waveformId = juce::jlimit(1, 4,
                                             waveformIdForPatchAlgorithm(primaryOscillator->getProperty("algorithm").toString()));
        }
    }

    if (auto ampEnvelope = voiceObj->getProperty("amp_envelope"); ampEnvelope.isObject())
    {
        if (auto* ampEnvelopeObj = ampEnvelope.getDynamicObject())
        {
            subset.hasAttack = true;
            subset.attackSeconds = juce::jlimit(0.001f, 2.0f,
                                                0.001f * (float)ampEnvelopeObj->getProperty("attack_ms"));

            const auto decayMs = ampEnvelopeObj->getProperty("decay_ms");
            if (!decayMs.isVoid())
            {
                subset.hasDecay = true;
                subset.decaySeconds = juce::jlimit(0.0f, 5.0f,
                                                   0.001f * (float)decayMs);
            }

            const auto sustainLevel = ampEnvelopeObj->getProperty("sustain_level");
            if (!sustainLevel.isVoid())
            {
                subset.hasSustain = true;
                subset.sustainLevel = juce::jlimit(0.0f, 1.0f,
                                                   (float)sustainLevel);
            }

            subset.hasRelease = true;
            subset.releaseSeconds = juce::jlimit(0.01f, 5.0f,
                                                 0.001f * (float)ampEnvelopeObj->getProperty("release_ms"));
        }
    }

    if (auto filter = voiceObj->getProperty("filter"); filter.isObject())
    {
        if (auto* filterObj = filter.getDynamicObject())
        {
            if (filterObj->getProperty("mode").toString().equalsIgnoreCase("lowpass"))
            {
                subset.hasCutoff = true;
                subset.cutoffHz = juce::jlimit(50.0f, 20000.0f,
                                               (float)filterObj->getProperty("cutoff_hz"));
            }
        }
    }

    if (auto velocityMap = voiceObj->getProperty("velocity_map"); velocityMap.isObject())
    {
        if (auto* velocityMapObj = velocityMap.getDynamicObject())
        {
            const auto cutoffDeltaHz = velocityMapObj->getProperty("cutoff_delta_hz");
            if (!cutoffDeltaHz.isVoid())
            {
                subset.hasCutoffVelocityDelta = true;
                subset.cutoffVelocityDeltaHz = juce::jlimit(-20000.0f, 20000.0f,
                                                            (float)cutoffDeltaHz);
            }
        }
    }

    if (auto lfos = voiceObj->getProperty("lfos"); lfos.isArray())
    {
        for (int i = 0; i < lfos.size(); ++i)
        {
            if (auto* lfoObj = lfos[i].getDynamicObject())
            {
                if (!lfoObj->getProperty("target").toString().equalsIgnoreCase("amp"))
                    continue;

                subset.hasLfoRate = true;
                subset.lfoRateHz = juce::jlimit(0.0f, 20.0f,
                                                (float)lfoObj->getProperty("rate_hz"));
                subset.hasLfoDepth = true;
                subset.lfoDepth = juce::jlimit(0.0f, 1.0f,
                                               (float)lfoObj->getProperty("depth"));
                break;
            }
        }
    }

    return subset;
}

juce::File resolveDefaultOutputDir()
{
    auto appDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();

    juce::Array<juce::File> candidates = {
        appDir.getParentDirectory().getParentDirectory().getParentDirectory().getParentDirectory().getChildFile("output"),
        appDir.getSiblingFile("output"),
        juce::File("C:/dev/AI Music Generator/multimodal-ai-music-gen/output")
    };

    for (const auto& dir : candidates)
    {
        if (dir.isDirectory())
            return dir;
    }

    // Fallback: use app dir / output even if it doesn't exist yet.
    return appDir.getSiblingFile("output");
}

void appendGenerateLog(const juce::File& outputDir, const juce::String& requestId, const juce::String& prompt)
{
    auto logFile = outputDir.getChildFile(kGenerateLogName);
    auto timestamp = juce::Time::getCurrentTime().toString(true, true);
    auto line = timestamp + " | request_id=" + requestId + " | prompt=" + prompt + "\n";
    logFile.appendText(line);
}

juce::String formatGenerationStatus(MainComponent::GenerationStatus status,
                                    const juce::String& requestId,
                                    const juce::Time& sentTime,
                                    const juce::Time& ackTime,
                                    const juce::Time& doneTime)
{
    juce::String statusLabel = "Idle";
    switch (status)
    {
        case MainComponent::GenerationStatus::RequestSent: statusLabel = "Request sent"; break;
        case MainComponent::GenerationStatus::Acknowledged: statusLabel = "Ack received"; break;
        case MainComponent::GenerationStatus::Completed: statusLabel = "Complete"; break;
        case MainComponent::GenerationStatus::Cancelled: statusLabel = "Cancelled"; break;
        case MainComponent::GenerationStatus::Error: statusLabel = "Error"; break;
        case MainComponent::GenerationStatus::Idle:
        default: break;
    }

    juce::String timeLabel;
    if (status == MainComponent::GenerationStatus::RequestSent)
        timeLabel = sentTime.toString(true, true);
    else if (status == MainComponent::GenerationStatus::Acknowledged)
        timeLabel = ackTime.toString(true, true);
    else if (status == MainComponent::GenerationStatus::Completed)
        timeLabel = doneTime.toString(true, true);

    juce::String idShort = requestId;
    if (idShort.length() > 8)
        idShort = idShort.substring(0, 8);

    juce::String out = "Gen: " + statusLabel;
    if (idShort.isNotEmpty())
        out += " (" + idShort + ")";
    if (timeLabel.isNotEmpty())
        out += " @ " + timeLabel;
    return out;
}

juce::String analysisDisplayKey(const AnalyzeResult& result)
{
    if (result.key.isEmpty())
        return {};

    auto key = result.key;
    if (result.mode == "minor")
        key << "m";
    else if (result.mode.isNotEmpty() && result.mode != "major")
        key << " " << result.mode;
    return key;
}

juce::String buildAnalyzeSummary(const AnalyzeResult& result)
{
    juce::StringArray parts;
    if (result.bpm > 0.0f)
        parts.add("BPM " + juce::String(result.bpm, 1));
    if (auto key = analysisDisplayKey(result); key.isNotEmpty())
        parts.add("Key " + key);
    if (result.estimatedGenre.isNotEmpty())
        parts.add("Genre " + result.estimatedGenre);
    if (result.styleTags.size() > 0)
        parts.add("Tags " + result.styleTags.joinIntoString(", "));

    if (parts.isEmpty())
        return "Reference hints returned via /analyze.";

    return parts.joinIntoString(" | ");
}

juce::String buildAnalyzeDetail(const AnalyzeResult& result)
{
    if (result.promptHints.isNotEmpty())
        return "Prompt hints: " + result.promptHints;

    if (result.styleTags.size() > 0)
        return "Hints only - no settings have been auto-applied.";

    return "Hints only - no auto-apply, no in-panel spectrum/apply path.";
}

bool isResolutionFallbackLike(const ResolvedInstrumentInfo& result)
{
    const auto matchType = result.matchType.toLowerCase();
    return matchType == "default" || matchType.contains("fallback");
}

void includeVisibleBounds(juce::Rectangle<int>& aggregate, const juce::Component* component)
{
    if (component == nullptr || ! component->isVisible())
        return;

    const auto bounds = component->getBounds();
    if (bounds.isEmpty())
        return;

    aggregate = aggregate.isEmpty() ? bounds : aggregate.getUnion(bounds);
}

juce::Rectangle<int> makeShellBounds(juce::Rectangle<int> bounds,
                                     const juce::Rectangle<int>& limit,
                                     int horizontalPad,
                                     int verticalPad)
{
    if (bounds.isEmpty())
        return {};

    return bounds.expanded(horizontalPad, verticalPad).getIntersection(limit);
}

void drawShellWell(juce::Graphics& g,
                   juce::Rectangle<int> bounds,
                   juce::Colour accentColour,
                   bool accentOnTop = true)
{
    if (bounds.isEmpty())
        return;

    auto outer = bounds.toFloat();
    const float radius = Layout::borderRadiusLG;

    g.setColour(AppColours::surfaceRaised.withAlpha(0.38f));
    g.fillRoundedRectangle(outer, radius);

    auto inner = outer.reduced(1.0f);
    g.setColour(AppColours::surfaceSunken.withAlpha(0.82f));
    g.fillRoundedRectangle(inner, juce::jmax(0.0f, radius - 1.0f));

    g.setColour(juce::Colours::black.withAlpha(0.24f));
    g.drawRoundedRectangle(outer, radius, 1.0f);

    g.setColour(AppColours::borderSubtle.withAlpha(0.95f));
    g.drawRoundedRectangle(inner, juce::jmax(0.0f, radius - 1.0f), 1.0f);

    auto accentBounds = bounds.reduced(Layout::paddingLG, Layout::paddingSM);
    if (accentBounds.isEmpty())
        return;

    accentBounds = accentOnTop ? accentBounds.removeFromTop(Layout::paddingXS)
                               : accentBounds.removeFromLeft(Layout::paddingXS);

    if (accentBounds.isEmpty())
        return;

    g.setColour(accentColour.withAlpha(0.52f));
    g.fillRoundedRectangle(accentBounds.toFloat(), Layout::borderRadiusSM);
}

void drawStatusSegment(juce::Graphics& g,
                       juce::Rectangle<int> bounds,
                       juce::Colour accentColour)
{
    if (bounds.isEmpty())
        return;

    auto outer = bounds.toFloat();
    const float radius = Layout::borderRadiusSM;

    g.setColour(AppColours::mpcControlBg.withAlpha(0.96f));
    g.fillRoundedRectangle(outer, radius);

    auto inner = outer.reduced(0.75f);
    g.setColour(AppColours::surfaceSunken.withAlpha(0.55f));
    g.fillRoundedRectangle(inner, juce::jmax(0.0f, radius - 0.75f));

    g.setColour(AppColours::mpcControlBorder.withAlpha(0.72f));
    g.drawRoundedRectangle(inner, juce::jmax(0.0f, radius - 0.75f), 1.0f);

    auto accentBounds = bounds.reduced(Layout::paddingSM, Layout::paddingXS).removeFromTop(Layout::paddingXS);
    if (! accentBounds.isEmpty())
    {
        g.setColour(accentColour.withAlpha(0.48f));
        g.fillRoundedRectangle(accentBounds.toFloat(), Layout::borderRadiusSM);
    }
}
}

//==============================================================================
// Draggable vertical splitter between the full-vertical Agent Rail and Arrange
//==============================================================================
class MainComponent::SidebarResizeHandle : public juce::Component,
                                           public juce::SettableTooltipClient
{
public:
    SidebarResizeHandle()
    {
        setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
        setTooltip("Drag to resize Agent sidebar (double-click to reset)");
    }

    void paint(juce::Graphics& g) override
    {
        const float cx = (float)getWidth() * 0.5f;
        const float cy = (float)getHeight() * 0.5f;

        g.setColour(dragging ? AppColours::primary
                             : (hovered ? AppColours::textSecondary.withAlpha(0.75f)
                                        : AppColours::border.withAlpha(0.55f)));
        g.fillRoundedRectangle(cx - 1.0f, 8.0f, 2.0f, (float)getHeight() - 16.0f, 1.0f);

        // Center grip indicator pill
        g.setColour(dragging ? AppColours::primaryLight
                             : (hovered ? AppColours::textPrimary
                                        : AppColours::textSecondary.withAlpha(0.6f)));
        g.fillRoundedRectangle(cx - 2.0f, cy - 20.0f, 4.0f, 40.0f, 2.0f);
    }

    void mouseEnter(const juce::MouseEvent&) override { hovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hovered = false; repaint(); }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dragging = true;
        dragStartScreenX = e.getScreenX();
        if (onDragStarted)
            onDragStarted();
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (onDragged)
            onDragged(e.getScreenX() - dragStartScreenX);
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        dragging = false;
        repaint();
    }

    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (onResetRequested)
            onResetRequested();
    }

    std::function<void()> onDragStarted;
    std::function<void(int)> onDragged;
    std::function<void()> onResetRequested;

private:
    bool hovered = false;
    bool dragging = false;
    int dragStartScreenX = 0;
};

//==============================================================================
MainComponent::MainComponent(AppState& state, mmg::AudioEngine& engine)
    : appState(state),
      audioEngine(engine)
{
    appState.addListener(this);

    // Listen to project state changes
    appState.getProjectState().addStateListener(this);
    audioEngine.addListener(this);

    // Set size with enforced minimum dimensions for responsive design
    setSize(Layout::defaultWindowWidth, Layout::defaultWindowHeight);
    
    // Create Python manager and attempt to auto-start the server
    pythonManager = std::make_unique<PythonManager>();
    startPythonServer();
    
    // Create UI components
    transportBar = std::make_unique<TransportComponent>(appState, audioEngine);
    transportBar->addListener(this);  // Listen for Tools menu
    transportBar->setToolActiveProvider([this](int toolId) -> bool {
        switch (toolId)
        {
            case 1: return instrumentsWindow != nullptr && instrumentsWindow->isVisible();
            case 2: return bottomPanelVisible && currentBottomTool == 2;
            case 3: return expansionsWindow != nullptr && expansionsWindow->isVisible();
            case 4: return bottomPanelVisible && currentBottomTool == 4;
            case 5: return bottomPanelVisible && currentBottomTool == 5;
            case 6: return controlsWindow != nullptr && controlsWindow->isVisible();
            case 7: return masteringWindow != nullptr && masteringWindow->isVisible();
            case 8: return spectrumPoppedOut && spectrumWindow != nullptr && spectrumWindow->isVisible();
            default: return false;
        }
    });
    transportBar->setVisible(true);
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        transportBar->onExportMasterWavRequested = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->promptExportMasterWav();
        };
        transportBar->onExportLiveMixWavRequested = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->promptExportLiveMixWav();
        };
    }
    addAndMakeVisible(*transportBar);
    
    // Timeline component - hidden (we use ArrangementView's timeline ruler instead)
    // Keeping for backward compatibility but not displayed
    timelineComponent = std::make_unique<TimelineComponent>(appState, audioEngine);
    timelineComponent->setBPM(appState.getBPM());
    timelineComponent->addListener(this);
    timelineComponent->setVisible(false);  // Hidden - MPC-style single timeline in arrangement
    
    promptPanel = std::make_unique<PromptPanel>(appState);
    promptPanel->addListener(this);
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        promptPanel->onGenrePacksChanged = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->refreshGenrePacksCatalog();
        };
        promptPanel->onOrchestrateVocalOverdubRequested = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->handleOrchestrateVocalOverdubRequested();
        };
        promptPanel->onRepairGenerationRequested = [safeThis](const juce::String& diagJson) {
            if (safeThis != nullptr)
                safeThis->handleRepairGenerationRequested(diagJson);
        };
        promptPanel->onHighlightedSectionsChanged = [safeThis](
            const juce::StringArray& sectionNames,
            const std::vector<std::pair<int, int>>& barRanges,
            const juce::StringArray& trackRoles) {
            if (safeThis != nullptr && safeThis->visualizationPanel != nullptr)
                safeThis->visualizationPanel->setHighlightedSections(sectionNames, barRanges, trackRoles);
        };
        promptPanel->onSaveProducerCritique = [safeThis](const ProducerFeedbackPayload& payload) {
            if (safeThis != nullptr)
                safeThis->handleSaveProducerCritique(payload);
        };
        promptPanel->onRepairHighlightedRequested = [safeThis](const ProducerFeedbackPayload& payload) {
            if (safeThis != nullptr)
                safeThis->handleRepairHighlightedRequested(payload);
        };
        promptPanel->onRevertRegenerationRequested = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->revertLastRegeneration();
        };
        promptPanel->isNeuralStemInFlight = [safeThis]() {
            return safeThis != nullptr && safeThis->isNeuralStemGenerating;
        };
        promptPanel->onReplaceStemFromAgent = [safeThis](const PromptPanel::StemRefineContext& ctx,
                                                         const juce::String& stemPrompt,
                                                         const juce::String& conditioningMode) {
            if (safeThis == nullptr)
                return;
            VisualizationPanel::NeuralStemUiRequest req;
            req.role = ctx.role.trim().isNotEmpty() ? ctx.role.trim() : juce::String("lead");
            req.prompt = stemPrompt.trim();
            req.startBar = juce::jmax(1, ctx.startBar);
            req.durationBars = juce::jlimit(1, 32, ctx.durationBars);
            req.conditioningMode = normalizeNeuralStemConditioningMode(
                conditioningMode.trim().isNotEmpty() ? conditioningMode : ctx.conditioningMode);
            req.muteMatchingMidiTrack = false;
            req.replaceProjectTrackIndex = ctx.projectTrackIndex;
            req.replaceClipOrdinal = ctx.clipOrdinal;
            safeThis->requestNeuralStemGeneration(req);
        };
        promptPanel->onNewStemFromAgent = [safeThis](const PromptPanel::StemRefineContext& ctx,
                                                     const juce::String& stemPrompt,
                                                     const juce::String& conditioningMode) {
            if (safeThis == nullptr)
                return;
            VisualizationPanel::NeuralStemUiRequest req;
            req.role = ctx.role.trim().isNotEmpty() ? ctx.role.trim() : juce::String("lead");
            req.prompt = stemPrompt.trim();
            req.startBar = juce::jmax(1, ctx.startBar);
            req.durationBars = juce::jlimit(1, 32, ctx.durationBars);
            req.conditioningMode = normalizeNeuralStemConditioningMode(
                conditioningMode.trim().isNotEmpty() ? conditioningMode : ctx.conditioningMode);
            req.muteMatchingMidiTrack = false;
            safeThis->requestNeuralStemGeneration(req);
        };
    }
    promptPanel->setVisible(true);
    addAndMakeVisible(*promptPanel);

    sidebarResizeHandle = std::make_unique<SidebarResizeHandle>();
    {
        auto dragStartWidth = std::make_shared<int>(customSidebarWidth);
        sidebarResizeHandle->onDragStarted = [this, dragStartWidth]() {
            *dragStartWidth = customSidebarWidth;
        };
        sidebarResizeHandle->onDragged = [this, dragStartWidth](int deltaX) {
            const int maxW = juce::jmax(340, juce::jmin(560, getWidth() / 2));
            const int clamped = juce::jlimit(280, maxW, *dragStartWidth + deltaX);
            if (clamped != customSidebarWidth)
            {
                customSidebarWidth = clamped;
                resized();
            }
        };
        sidebarResizeHandle->onResetRequested = [this]() {
            customSidebarWidth = 360;
            resized();
        };
    }
    addAndMakeVisible(*sidebarResizeHandle);
    
    // Visualization panel with tabbed interface (Piano Roll + Recent Files)
    visualizationPanel = std::make_unique<VisualizationPanel>(appState, audioEngine);
    visualizationPanel->addListener(this);
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        visualizationPanel->onPlaybackModeToggled = [safeThis](bool isLiveMix) {
            if (safeThis != nullptr)
                safeThis->setPlaybackMixMode(isLiveMix, {}, !isLiveMix);
        };
        visualizationPanel->onStemTransportLoopRegionChanged = [safeThis](double startSec, double endSec, bool enabled) {
            if (safeThis == nullptr || safeThis->timelineComponent == nullptr)
                return;
            if (enabled && startSec >= 0.0 && endSec > startSec)
                safeThis->timelineComponent->setLoopRegion(startSec, endSec);
            else
                safeThis->timelineComponent->clearLoopRegion();
        };
        visualizationPanel->onTrackTakePillClicked = [safeThis](int trackIndex, int oneBasedTakeNumber) {
            if (safeThis != nullptr)
                safeThis->handleTrackTakePillClicked(trackIndex, oneBasedTakeNumber);
        };
        visualizationPanel->onTrackOpenPluginEditorRequested = [safeThis](int trackIndex) {
            if (safeThis != nullptr)
                safeThis->handleTrackOpenPluginEditorRequested(trackIndex);
        };
        visualizationPanel->onToggleTakeLanesRequested = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->showToolWindow(5);
        };
        visualizationPanel->onOpenStemSetupRequested = [safeThis]() {
            if (safeThis != nullptr && safeThis->promptPanel != nullptr)
                safeThis->promptPanel->openNeuralStemsSettingsDialog();
        };
        visualizationPanel->onGenerateNeuralStemRequested = [safeThis](const VisualizationPanel::NeuralStemUiRequest& req) {
            if (safeThis != nullptr)
                safeThis->requestNeuralStemGeneration(req);
        };
        visualizationPanel->onRefineStemRequested = [safeThis](int projectTrackIdx, int audioTrackId, int clipOrdinal) {
            if (safeThis != nullptr)
                safeThis->handleRefineStemRequested(projectTrackIdx, audioTrackId, clipOrdinal);
        };
        visualizationPanel->onDeviceStripFxChainChanged = [safeThis](const juce::String& busKey, const FXChainData& chain) {
            if (safeThis == nullptr)
                return;
            if (safeThis->fxChainPanel != nullptr)
                safeThis->fxChainPanel->setChainForBus(busKey, chain, false, false);
            if (safeThis->oscBridge != nullptr && safeThis->oscBridge->isConnected() && safeThis->fxChainPanel != nullptr)
                safeThis->oscBridge->sendFXChain(safeThis->fxChainPanel->toJSON());
        };
        visualizationPanel->onDeviceStripOpenFullFxDrawerRequested = [safeThis](const juce::String& busKey) {
            if (safeThis == nullptr)
                return;
            if (busKey.startsWith("track_"))
            {
                safeThis->openFxChainForTrack(busKey.fromFirstOccurrenceOf("track_", false, false).getIntValue());
            }
            else if (busKey.startsWith("audio_track_"))
            {
                const int audioId = busKey.fromFirstOccurrenceOf("audio_track_", false, false).getIntValue();
                auto node = safeThis->appState.getProjectState().getAudioTrackNodeByAudioId(audioId);
                const int projIdx = node.isValid() ? (int)node.getProperty(Project::IDs::index, 0) : 0;
                safeThis->openFxChainForTrack(projIdx);
            }
            else if (!(safeThis->bottomPanelVisible && safeThis->currentBottomTool == 2) && !safeThis->fxChainPoppedOut)
            {
                safeThis->showToolWindow(2);
            }
            else if (safeThis->fxChainPoppedOut && safeThis->fxChainWindow != nullptr)
            {
                safeThis->fxChainWindow->toFront(true);
            }
        };
    }
    visualizationPanel->setVisible(true);
    addAndMakeVisible(*visualizationPanel);

    if (auto* browser = visualizationPanel->getStudioBrowserComponent())
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        browser->onSandboxMidiHandoff = [safeThis](const juce::File& midiFile) {
            if (safeThis != nullptr)
                safeThis->handleSandboxMidiHandoff(midiFile);
        };
        browser->onSandboxAudioHandoff = [safeThis](const juce::File& audioFile) {
            if (safeThis != nullptr)
                safeThis->handleSandboxAudioHandoff(audioFile);
        };
    }
    
    // Set output directory for visualization panel - use a more reliable path
    auto appDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    
    // Try multiple possible output locations (including AppState's canonical save directory)
    juce::Array<juce::File> possibleOutputDirs = {
        appDir.getParentDirectory().getParentDirectory().getParentDirectory().getParentDirectory().getChildFile("output"),
        appDir.getSiblingFile("output"),
        appState.getDefaultSaveDirectory(),
        juce::File("C:/dev/AI Music Generator/multimodal-ai-music-gen/output")
    };
    
    for (auto& dir : possibleOutputDirs)
    {
        if (dir.isDirectory())
        {
            visualizationPanel->setOutputDirectory(dir);
            break;
        }
    }
    
    progressOverlay = std::make_unique<ProgressOverlay>(appState);
    progressOverlay->addListener(this);
    addChildComponent(*progressOverlay); // Hidden by default
    
    // NB Phase 2: Genre-aware components
    setupBottomPanel();
    syncTakesToggleChipState();
    
    // Force a layout update
    resized();
    
    // Start timer for status updates (OSC setup happens in first timer callback)
    // Start timer at 30 Hz so Count-In -> Recording transitions within ~16 ms
    // and deferred AudioTrackEngine asset GC runs smoothly on the message thread.
    startTimerHz(30);
    
    // Scan expansions immediately at startup
    scanLocalExpansions();

    // Slice 18.2: Sync single project clock (AudioEngine nativeAudioBpm, GENERATION.bpm,
    // Arrange, Piano Roll, Timeline, Transport) to AppState's initial BPM on startup.
    const int startupBpm = juce::jlimit(40, 240, appState.getBPM());
    syncProjectClockToNativeBpm((double)startupBpm, true);
    if (transportBar)
        transportBar->setBPM(startupBpm, false);
    appState.markClean();

    // Apply any persisted per-track state (instrument + Default Synth params) to the audio engine.
    // This avoids needing to click through tracks after startup or project load.
    syncTrackAudioFromProjectState();
}

MainComponent::~MainComponent()
{
    appState.removeListener(this);
    appState.getProjectState().removeStateListener(this);
    audioEngine.removeListener(this);
    stopTimer();

    // Always detach & destroy hosted VST3 plugin editors BEFORE audio engine or track teardown
    closeAllPluginEditorWindows(false);
    audioEngine.getPluginHostManager().cancelAsyncScan();
    
    // Close floating windows
    instrumentsWindow.reset();
    expansionsWindow.reset();
    controlsWindow.reset();
    masteringWindow.reset();
    if (spectrumWindow)
    {
        spectrumWindow->setVisible(false);
        spectrumWindow->clearContentComponent();
        spectrumWindow.reset();
    }
    if (spectrumPoppedOut && visualizationPanel)
        visualizationPanel->setSpectrumPoppedOut(false);
    spectrumPoppedOut = false;
    if (browserWindow)
    {
        if (visualizationPanel && visualizationPanel->getStudioBrowserComponent() != nullptr)
            visualizationPanel->getStudioBrowserComponent()->prepareForPeerReparent();
        browserWindow->setVisible(false);
        browserWindow->clearContentComponent();
        browserWindow.reset();
    }
    if (browserPoppedOut && visualizationPanel)
        visualizationPanel->setBrowserPoppedOut(false);
    browserPoppedOut = false;
    
    // Send graceful shutdown to Python server before cleaning up
    stopPythonServer();
    
    if (oscBridge)
        oscBridge->removeListener(this);
    
    if (transportBar)
        transportBar->removeListener(this);
    
    if (visualizationPanel)
        visualizationPanel->removeListener(this);
    
    if (genreSelector)
        genreSelector->removeListener(this);
    
    if (instrumentBrowser)
        instrumentBrowser->removeListener(this);
    
    if (fxChainWindow)
        fxChainWindow.reset();

    if (fxChainPanel)
        fxChainPanel->removeListener(this);
    
    if (expansionBrowser)
        expansionBrowser->removeListener(this);

    if (mixExportThread.joinable())
        mixExportThread.join();

    if (masterWavSafetyRampActive)
    {
        audioEngine.setMasterGain(masterWavSafetyRampTargetGain);
        masterWavSafetyRampActive = false;
    }
}

void MainComponent::syncProjectClockToNativeBpm(double bpm, bool updateProjectStateBpm)
{
    const double safeBpm = (std::isfinite(bpm) && bpm > 0.0) ? bpm : 120.0;
    const double clamped = juce::jlimit(40.0, 240.0, safeBpm);
    const int rounded = juce::jlimit(40, 240, (int)std::round(clamped));

    audioEngine.setNativeBpm(clamped);
    if (updateProjectStateBpm)
        appState.getProjectState().setGenerationBpm(clamped, false);

    if (visualizationPanel)
        visualizationPanel->setBPM(rounded);
    if (timelineComponent)
        timelineComponent->setBPM(rounded);
}

void MainComponent::applyRuntimeBpmChange(int newBPM, bool preserveGenerationBpmInVarispeed)
{
    const int clamped = juce::jlimit(40, 240, newBPM);
    const bool hasAudioAssets = audioEngine.hasAudioFileLoaded()
                             || audioEngine.getAudioTrackEngine().hasAnyClips();

    if (!hasAudioAssets)
    {
        // Pure MIDI-only / blank session: keep a single unified clock at clamped BPM
        // so nativeAudioBpm == GENERATION.bpm == MidiPlayer == UI rulers (playbackRateRatio == 1.0).
        const double prevNativeBpm = audioEngine.getNativeBpm();
        const double safePrevBpm = (std::isfinite(prevNativeBpm) && prevNativeBpm > 0.0) ? prevNativeBpm : 120.0;
        const double curBeat = juce::jmax(0.0, audioEngine.getPlaybackPosition()) * (safePrevBpm / 60.0);
        const bool hadLoop = audioEngine.hasLoopRegion();
        const double loopStartBeats = hadLoop ? juce::jmax(0.0, audioEngine.getLoopRegionStart()) * (safePrevBpm / 60.0) : 0.0;
        const double loopEndBeats = hadLoop ? juce::jmax(0.0, audioEngine.getLoopRegionEnd()) * (safePrevBpm / 60.0) : 0.0;

        const auto genNode = appState.getProjectState().getState().getChildWithName(Project::IDs::GENERATION);
        const bool genMatches = genNode.isValid()
                             && genNode.hasProperty(Project::IDs::bpm)
                             && std::abs((double)genNode.getProperty(Project::IDs::bpm) - (double)clamped) < 0.01;
        syncProjectClockToNativeBpm((double)clamped, !genMatches);

        const auto notesNode = appState.getProjectState().getState().getChildWithName(Project::IDs::NOTES);
        const bool hasNotes = notesNode.isValid() && notesNode.getNumChildren() > 0;
        if (audioEngine.hasMidiLoaded() || hasNotes)
            audioEngine.updateMidiDataPreservingTransport(appState.getProjectState().exportCompedMidiFile());

        if (hadLoop && loopEndBeats > loopStartBeats)
        {
            const double secPerBeat = 60.0 / (double)clamped;
            audioEngine.setLoopRegion(loopStartBeats * secPerBeat, loopEndBeats * secPerBeat);
        }

        if (curBeat > 0.0)
            audioEngine.setPlaybackPosition(curBeat * (60.0 / (double)clamped), false);
    }
    else
    {
        // Varispeed mode (Master WAV or linear Audio Clips present):
        // Scale playback speed via playbackRateRatio while keeping UI rulers locked to nativeAudioBpm
        // so playhead, notes, audio waveforms, loop region, and click stay sample-locked.
        const double nativeBpm = audioEngine.getNativeBpm();
        const double safeNativeBpm = (std::isfinite(nativeBpm) && nativeBpm > 0.0) ? nativeBpm : 120.0;
        const int lockedNativeBpm = juce::jlimit(40, 240, (int)std::round(safeNativeBpm));

        audioEngine.setPlaybackBpm((double)clamped);
        if (!preserveGenerationBpmInVarispeed)
            appState.getProjectState().setGenerationBpm(safeNativeBpm, false);

        if (visualizationPanel)
            visualizationPanel->setBPM(lockedNativeBpm);
        if (timelineComponent)
            timelineComponent->setBPM(lockedNativeBpm);
    }
}

//==============================================================================
// AppState::Listener
void MainComponent::onNewProjectCreated()
{
    songLoadEpoch.fetch_add(1, std::memory_order_acq_rel);
    closeAllPluginEditorWindows(false);
    audioEngine.stop();
    (void)audioEngine.loadAudioFile(juce::File());
    audioEngine.clearMidiFile();
    audioEngine.resetAllTracksToCleanState();
    audioEngine.getAudioTrackEngine().clearAllTracks();
    const int initialBpm = juce::jlimit(40, 240, appState.getBPM());
    syncProjectClockToNativeBpm((double)initialBpm, true);
    if (transportBar)
        transportBar->setBPM(initialBpm, false);
    if (fxChainPanel)
        fxChainPanel->loadFromProjectState();
    syncTrackAudioFromProjectState();
    audioEngine.getMpcPadSampler().resetAllPadsToDefaults();
    if (visualizationPanel)
        visualizationPanel->refreshMpcPadsFromProjectState();
    syncTakeLanesForCurrentProject({}, false);
    appState.getProjectState().setPreferLiveMix(audioEngine.isPreferLiveTracksMix());
    syncPlaybackModeAndSafetyRamp(false);
    appState.markClean();
}

void MainComponent::onProjectLoaded(const juce::File& file)
{
    // 1. Increment monotonic songLoadEpoch & close any open VST3 plugin editor windows safely
    songLoadEpoch.fetch_add(1, std::memory_order_acq_rel);
    closeAllPluginEditorWindows(false);

    juce::ScopedValueSetter<bool> autoLiveMixGuard(suppressAutoLiveMixSwitch, true);
    suppressProjectMidiSync = true;
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis != nullptr)
        {
            safeThis->suppressProjectMidiSync = false;
            safeThis->appState.markClean();
        }
    });

    // 2. Clean-slate reset of all 16 MIDI channels, mix states, expressive CCs, and Audio Tracks
    audioEngine.resetAllTracksToCleanState();
    audioEngine.getAudioTrackEngine().clearAllTracks();

    auto& projectState = appState.getProjectState();
    const int loadedBpm = juce::jlimit(40, 240, appState.getBPM());
    const auto loadedGenNode = projectState.getState().getChildWithName(Project::IDs::GENERATION);
    const double existingGenBpm = (loadedGenNode.isValid() && loadedGenNode.hasProperty(Project::IDs::bpm))
        ? (double)loadedGenNode.getProperty(Project::IDs::bpm)
        : 0.0;
    const bool needsGenBpm = !(std::isfinite(existingGenBpm) && existingGenBpm > 20.0 && existingGenBpm <= 320.0);
    syncProjectClockToNativeBpm((double)loadedBpm, needsGenBpm);

    // 3. Export lossless comped MIDI (preserving <MIDI_EVENTS> CCs/PitchBend and active takes)
    auto midi = projectState.exportCompedMidiFile();
    audioEngine.loadMidiData(midi, false);

    if (fxChainPanel)
        fxChainPanel->loadFromProjectState();

    // 4. Synchronously restore all track instruments (ApolloAnalog, explicit GM, SF2, SFZ, VST3 + state,
    //    Expansion, sample, mpc_pads, default_sine), vol/pan/mute/solo, and Audio Tracks
    syncTrackAudioFromProjectState();

    // 5. Resolve GENERATION.audioPath (or sibling Master WAV) and reload Master WAV, then restore preferLiveMix
    juce::File masterAudioFile = appState.getGeneratedAudioFile();
    if (!masterAudioFile.existsAsFile())
    {
        auto genNode = projectState.getState().getChildWithName(Project::IDs::GENERATION);
        if (genNode.isValid())
        {
            const juce::String audioPathProp = genNode.getProperty(Project::IDs::audioPath).toString().trim();
            if (audioPathProp.isNotEmpty())
            {
                masterAudioFile = juce::File::isAbsolutePath(audioPathProp)
                    ? juce::File(audioPathProp)
                    : file.getParentDirectory().getChildFile(audioPathProp);
            }
        }
    }

    const juce::File loadedMidiFile = appState.getGeneratedMidiFile();
    if (!masterAudioFile.existsAsFile() && loadedMidiFile.existsAsFile())
        masterAudioFile = findSiblingMasteredAudioForMidi(loadedMidiFile);

    if (loadedMidiFile.existsAsFile())
        currentSongMidiPath = loadedMidiFile.getFullPathName();
    else
        currentSongMidiPath.clear();

    if (masterAudioFile.existsAsFile())
        audioEngine.loadAudioFile(masterAudioFile);

    const bool savedPreferLiveMix = projectState.getPreferLiveMix();
    audioEngine.setPreferLiveTracksMix(savedPreferLiveMix);

    if (transportBar)
        transportBar->setBPM(loadedBpm, false);
    if (visualizationPanel)
    {
        visualizationPanel->setBPM(loadedBpm);
        visualizationPanel->refreshMpcPadsFromProjectState();
        visualizationPanel->refreshSynthInspectorFromProjectState();
        visualizationPanel->clearHighlightedSections();
    }
    if (timelineComponent)
        timelineComponent->setBPM(loadedBpm);

    restoreDurationPresetFromProjectState();
    syncPromptPanelContextForSynthesis();
    {
        const auto sections = extractSongSectionsForCritique(nullptr);
        if (promptPanel)
        {
            promptPanel->setSongSectionsForCritique(sections);
            promptPanel->syncSongTracksForCritiqueFromProjectState();
        }
        if (visualizationPanel)
            visualizationPanel->setSongSections(sections);
    }
    syncPlaybackModeAndSafetyRamp(false);

    // 6. Sync Take Lanes (restoring serialized <TAKES> if present, or clearing/hiding if 1-take)
    syncTakeLanesForCurrentProject({}, true);

    appState.markClean();
    appState.notifySessionContextChanged();
    currentStatus = "Opened project: " + file.getFileName();
    repaint();
}

//==============================================================================
void MainComponent::hydrateAudioTracksFromProjectState(bool clearExisting)
{
    auto& audioTrackEngine = audioEngine.getAudioTrackEngine();
    if (clearExisting)
        audioTrackEngine.clearAllTracks();

    auto mixerNode = appState.getProjectState().getMixerNode();
    if (!mixerNode.isValid())
        return;

    auto projectFile = appState.getCurrentProjectFile();
    auto projectDir = projectFile.existsAsFile() ? projectFile.getParentDirectory() : juce::File();

    for (const auto& child : mixerNode)
    {
        if (!Project::ProjectState::isAudioTrack(child))
            continue;

        const int audioTrackId = (int)child.getProperty(Project::IDs::audioTrackId, -1);
        if (audioTrackId <= 0)
            continue;

        mmg::AudioTrackConfig cfg;
        cfg.trackId = audioTrackId;
        cfg.name = child.getProperty(Project::IDs::name).toString();
        cfg.volume = (float)(double)child.getProperty(Project::IDs::volume, 0.8f);
        cfg.pan = (float)(double)child.getProperty(Project::IDs::pan, 0.0f);
        cfg.muted = (bool)child.getProperty(Project::IDs::mute, false);
        cfg.soloed = (bool)child.getProperty(Project::IDs::solo, false);
        cfg.armed = (bool)child.getProperty(Project::IDs::armed, false);
        cfg.inputTrimDb = (float)(double)child.getProperty(Project::IDs::inputTrimDb, 0.0f);
        cfg.gainTrimDb = (float)(double)child.getProperty(Project::IDs::gainTrimDb, 0.0f);
        cfg.phaseInvert = (bool)child.getProperty(Project::IDs::phaseInvert, false);
        cfg.hpfMode = static_cast<mmg::AudioHpfMode>((int)child.getProperty(Project::IDs::hpfMode, 0));
        cfg.hpfCutoffHz = (float)(double)child.getProperty(Project::IDs::hpfCutoffHz, 0.0f);
        cfg.lpfCutoffHz = (float)(double)child.getProperty(Project::IDs::lpfCutoffHz, 20000.0f);
        cfg.inputChannelIndex = (int)child.getProperty(Project::IDs::inputChannel, 0);
        cfg.isStereoInput = (bool)child.getProperty(Project::IDs::stereoInput, false);
        cfg.monitorMode = static_cast<mmg::AudioMonitorMode>((int)child.getProperty(Project::IDs::monitorMode, 1));
        audioTrackEngine.addOrUpdateTrack(cfg);

        auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
        if (clipsNode.isValid())
        {
            for (const auto& clipNode : clipsNode)
            {
                if (!clipNode.hasType(Project::IDs::AUDIO_CLIP))
                    continue;

                mmg::AudioClipData clip;
                clip.id = clipNode.getProperty(Project::IDs::clipId).toString();
                clip.name = clipNode.getProperty(Project::IDs::name).toString();
                juce::String pathStr = clipNode.getProperty(Project::IDs::path).toString();
                if (pathStr.isNotEmpty() && !juce::File::isAbsolutePath(pathStr) && projectDir.isDirectory())
                    pathStr = projectDir.getChildFile(pathStr).getFullPathName();
                clip.filePath = pathStr;
                clip.startBeats = (double)clipNode.getProperty(Project::IDs::startBeats, 0.0);
                clip.recordedBpm = (double)clipNode.getProperty(Project::IDs::recordedBpm, 120.0);
                clip.sourceOffsetSeconds = (double)clipNode.getProperty(Project::IDs::sourceOffsetSeconds, 0.0);
                clip.durationSeconds = (double)clipNode.getProperty(Project::IDs::durationSeconds, 0.0);
                clip.gainDb = (float)(double)clipNode.getProperty(Project::IDs::gainDb, 0.0f);
                clip.fadeInSeconds = (double)clipNode.getProperty(Project::IDs::fadeInSeconds, 0.0);
                clip.fadeOutSeconds = (double)clipNode.getProperty(Project::IDs::fadeOutSeconds, 0.0);
                clip.muted = (bool)clipNode.getProperty(Project::IDs::clipMuted, false);
                clip.colour = static_cast<uint32_t>((juce::int64)clipNode.getProperty(Project::IDs::colour, (juce::int64)0xff2ec4b6u));
                clip.loopEnabled = (bool)clipNode.getProperty(Project::IDs::clipLoopEnabled, false);
                clip.loopStartFrac = (float)(double)clipNode.getProperty(Project::IDs::clipLoopStartFrac, 0.0f);
                clip.loopEndFrac = (float)(double)clipNode.getProperty(Project::IDs::clipLoopEndFrac, 1.0f);
                clip.reverse = (bool)clipNode.getProperty(Project::IDs::clipReverse, false);

                audioTrackEngine.addClip(audioTrackId, clip, &audioEngine.getAudioFormatManager());
            }
        }

        // Restore persisted per-track live FX insert chain into AudioTrackEngine
        // (uses stable audio_track_<audioTrackId> with fallback to legacy positional track_<index>)
        const int trackIdx = (int)child.getProperty(Project::IDs::index, -1);
        const juce::String fxJson = appState.getProjectState().getAudioTrackFXChain(audioTrackId, trackIdx);
        audioTrackEngine.setTrackFXChainFromJsonString(audioTrackId, fxJson);
    }
}

void MainComponent::syncAllAudioTrackFxChainsToEngine()
{
    auto& ps = appState.getProjectState();
    auto& audioTrackEngine = audioEngine.getAudioTrackEngine();
    auto mixerNode = ps.getMixerNode();
    if (!mixerNode.isValid())
        return;

    for (const auto& child : mixerNode)
    {
        if (!Project::ProjectState::isAudioTrack(child))
            continue;

        const int audioTrackId = (int)child.getProperty(Project::IDs::audioTrackId, -1);
        const int trackIdx = (int)child.getProperty(Project::IDs::index, -1);
        if (audioTrackId <= 0)
            continue;

        if (fxChainPanel != nullptr && fxChainPanel->hasChainEntryForAudioTrack(audioTrackId))
        {
            auto chain = fxChainPanel->getChainForAudioTrack(audioTrackId);
            juce::Array<juce::var> chainArray;
            for (const auto& fx : chain)
                chainArray.add(fx.toJSON());
            audioTrackEngine.setTrackFXChain(audioTrackId, juce::var(chainArray));
        }
        else
        {
            const juce::String fxJson = ps.getAudioTrackFXChain(audioTrackId, trackIdx);
            audioTrackEngine.setTrackFXChainFromJsonString(audioTrackId, fxJson);
        }
    }
}

void MainComponent::openFxChainForTrack(int projectTrackIndex)
{
    if (!fxChainPanel)
        return;

    if (fxChainPoppedOut && fxChainWindow)
    {
        if (fxChainWindow->isVisible())
            fxChainWindow->toFront(true);
        else
            fxChainWindow->present(920, 520, this);
    }
    else
    {
        bottomPanelVisible = true;
        currentBottomTool = 2;
        fxChainPanel->setVisible(true);
        if (mixerComponent) mixerComponent->setVisible(false);
        if (takeLanePanel) takeLanePanel->setVisible(false);
        syncTakesToggleChipState();
        resized();
    }

    fxChainPanel->selectTrackTarget(projectTrackIndex);
}

void MainComponent::syncTrackAudioFromProjectState()
{
    auto& projectState = appState.getProjectState();
    auto mixerNode = projectState.getMixerNode();
    if (!mixerNode.isValid())
        return;

    juce::ScopedValueSetter<bool> guard(applyingGeneratedInstruments, true);
    const juce::String genreHint = appState.getGenre();

    for (auto child : mixerNode)
    {
        if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
            continue;

        const int trackIndex = (int)child.getProperty(Project::IDs::index, 0);
        const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
        if (audioTrackIndex < 0)
            continue;

        while (audioEngine.getNumTracks() <= audioTrackIndex)
            audioEngine.addTrack("Track " + juce::String(audioEngine.getNumTracks() + 1));

        juce::String instrumentId = child.getProperty(Project::IDs::instrumentId).toString().trim();
        if (instrumentId.isEmpty())
        {
            if (audioTrackIndex == 9)
                instrumentId = "midi:drums";
            else if (child.hasProperty(Project::IDs::midiProgram))
                instrumentId = "gm_program:" + juce::String((int)child.getProperty(Project::IDs::midiProgram, 0));
            else
                instrumentId = "default_sine";
        }

        const juce::String roleHint = child.getProperty(Project::IDs::name).toString().trim();
        const bool isMpcTrack = (instrumentId == "mpc_pads");
        audioEngine.setTrackMpcSampleOnly(audioTrackIndex, isMpcTrack);

        if (isMpcTrack)
        {
            audioEngine.loadTrackInstrument(audioTrackIndex, "mpc_pads");
        }
        else if (isGeneratedMidiProgramInstrumentId(instrumentId))
        {
            int explicitProgram = -1;
            int explicitBank = 0;
            parseExplicitGmProgramAndBank(child, instrumentId, audioTrackIndex, explicitProgram, explicitBank);
            audioEngine.restoreTrackGmInstrument(audioTrackIndex, explicitProgram, explicitBank);
        }
        else if (mmg::ApolloAnalogSynth::isApolloStudioSynthId(instrumentId))
        {
            audioEngine.loadTrackInstrument(audioTrackIndex, instrumentId, roleHint, genreHint);
            if (projectState.hasAnyTrackSynthMacros(trackIndex))
            {
                for (int m = 0; m < mmg::ApolloAnalogSynth::kNumMacros; ++m)
                    if (projectState.hasTrackSynthMacro(trackIndex, m))
                        audioEngine.setTrackSynthMacro(audioTrackIndex, m, projectState.getTrackSynthMacro(trackIndex, m, 0.5f));
            }
            const juce::String deepJson = projectState.getTrackSynthDeepParamsJson(trackIndex);
            if (deepJson.isNotEmpty())
                audioEngine.applyTrackSynthDeepParamsJson(audioTrackIndex, deepJson);
        }
        else if (mmg::PluginHostManager::isVst3Id(instrumentId))
        {
            if (audioEngine.loadTrackInstrument(audioTrackIndex, instrumentId, roleHint, genreHint) && audioEngine.getTrackInstrumentId(audioTrackIndex) == instrumentId)
            {
                const juce::String savedState = projectState.getTrackPluginStateBase64(trackIndex);
                if (savedState.isNotEmpty())
                    audioEngine.loadTrackPluginStateBase64(audioTrackIndex, savedState);
            }
        }
        else if (instrumentId == "default_sine")
        {
            audioEngine.loadTrackInstrument(audioTrackIndex, "");
            applyDefaultSynthSettingsForTrackFromProjectState(trackIndex);
        }
        else if (isSampleInstrumentId(instrumentId))
        {
            auto sampleFile = sampleFileFromInstrumentId(instrumentId);
            if (!sampleFile.existsAsFile())
            {
                const juce::String fallbackPath = child.getProperty(Project::IDs::path).toString().trim();
                if (fallbackPath.isNotEmpty())
                    sampleFile = juce::File(fallbackPath);
            }
            if (sampleFile.existsAsFile())
                audioEngine.loadInstrument(audioTrackIndex, sampleFile, sampleFile.getFileNameWithoutExtension());
        }
        else
        {
            bool loaded = audioEngine.loadTrackInstrument(audioTrackIndex, instrumentId, roleHint, genreHint);
            if (!loaded)
            {
                const juce::String fallbackPath = child.getProperty(Project::IDs::path).toString().trim();
                const juce::File fallbackFile(fallbackPath);
                if (fallbackFile.existsAsFile())
                {
                    if (instrumentId.startsWithIgnoreCase("sf2:") || fallbackFile.hasFileExtension(".sf2"))
                        audioEngine.loadTrackInstrument(audioTrackIndex, "sf2:" + fallbackFile.getFullPathName(), roleHint, genreHint);
                    else if (instrumentId.startsWithIgnoreCase("sfz:") || fallbackFile.hasFileExtension(".sfz"))
                        audioEngine.loadTrackInstrument(audioTrackIndex, "sfz:" + fallbackFile.getFullPathName(), roleHint, genreHint);
                }
            }
        }
        if (!isMpcTrack && !isGeneratedMidiProgramInstrumentId(instrumentId) && instrumentId != "default_sine" && !isSampleInstrumentId(instrumentId))
            if (const auto actualId = audioEngine.getTrackInstrumentId(audioTrackIndex); actualId.isNotEmpty() && actualId != instrumentId)
                child.setProperty(Project::IDs::instrumentId, actualId, nullptr);

        // Explicitly push mix parameters (volume, pan, mute, solo) for EVERY MIDI track
        if (auto* track = audioEngine.getTrack(audioTrackIndex))
        {
            if (roleHint.isNotEmpty())
                track->setName(roleHint);
            track->setVolume((float)(double)child.getProperty(Project::IDs::volume, 0.8f));
            track->setPan((float)(double)child.getProperty(Project::IDs::pan, 0.0f));
            track->setMute((bool)child.getProperty(Project::IDs::mute, false));
            track->setSolo((bool)child.getProperty(Project::IDs::solo, false));
        }
    }

    hydrateAudioTracksFromProjectState(false);
    syncAllLiveFxChainsToEngine();
}

int MainComponent::resolveAudioTrackIndexForProjectTrack(int projectTrackIndex) const
{
    if (projectTrackIndex < 0)
        return projectTrackIndex;

    auto trackNode = appState.getProjectState().findTrackNode(projectTrackIndex);
    if (Project::ProjectState::isAudioTrack(trackNode))
        return -1;
    if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
        return (int)trackNode.getProperty(Project::IDs::midiChannel);

    return projectTrackIndex;
}

void MainComponent::applyDefaultSynthSettingsForTrackFromProjectState(int trackIndex)
{
    auto trackNode = appState.getProjectState().findTrackNode(trackIndex);
    if (!trackNode.isValid() || Project::ProjectState::isAudioTrack(trackNode))
        return;

    const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
    const int wfId = (int)trackNode.getProperty(Project::IDs::defaultSynthWaveform, 1);
    mmg::AudioEngine::DefaultSynthWaveform waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Sine;
    switch (wfId)
    {
        case 2: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Triangle; break;
        case 3: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Saw; break;
        case 4: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Square; break;
        case 1:
        default: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Sine; break;
    }

    audioEngine.setTrackDefaultSynthWaveform(audioTrackIndex, waveformEnum);

    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::AttackSeconds,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthAttack, 0.001f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::DecaySeconds,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthDecay, 0.0f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::SustainLevel,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthSustain, 1.0f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthRelease, 0.2f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::CutoffHz,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthCutoff, 16000.0f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::CutoffVelocityDeltaHz,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthCutoffVelocityDelta, 0.0f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::LfoRateHz,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthLfoRate, 5.0f));
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                          mmg::AudioEngine::DefaultSynthParam::LfoDepth,
                                          (float)trackNode.getProperty(Project::IDs::defaultSynthLfoDepth, 0.0f));
}

void MainComponent::applyGeneratedInstrumentSamples(const GenerationResult& result)
{
    juce::ScopedValueSetter<bool> guard(applyingGeneratedInstruments, true);
    juce::var instrumentsVar = result.instrumentsUsed;

    // Fallback to project_metadata.json if result didn't include instruments or sent an empty list.
    auto* directInstrumentArray = instrumentsVar.getArray();
    if (directInstrumentArray == nullptr || directInstrumentArray->isEmpty())
        instrumentsVar = loadGeneratedOutputPropertyForCurrentMidi(result.midiPath, "instruments_used");

    if (!instrumentsVar.isArray())
    {
        DBG("MainComponent: No instruments_used data available for auto-mapping.");
        return;
    }

    std::map<juce::String, juce::var> instrumentByCategory;
    if (auto* arr = instrumentsVar.getArray())
    {
        for (const auto& entry : *arr)
        {
            if (auto* instObj = entry.getDynamicObject())
            {
                auto category = instObj->getProperty("category").toString().toLowerCase();
                auto path = instObj->getProperty("path").toString();
                if (category.isNotEmpty() && path.isNotEmpty() && instrumentByCategory.find(category) == instrumentByCategory.end())
                    instrumentByCategory[category] = entry;
            }
        }
    }

    if (instrumentByCategory.empty())
    {
        DBG("MainComponent: instruments_used present but empty after filtering.");
        return;
    }

    auto mixerNode = appState.getProjectState().getMixerNode();
    if (!mixerNode.isValid())
        return;

    for (const auto& child : mixerNode)
    {
        if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
            continue;

        const int trackIndex = (int)child.getProperty(Project::IDs::index, 0);
        const auto trackName = child.getProperty(Project::IDs::name).toString();
        const bool isDrumChannelTrack = child.hasProperty(Project::IDs::midiChannel)
            && (int)child.getProperty(Project::IDs::midiChannel) == 9;
        auto existingId = child.getProperty(Project::IDs::instrumentId).toString();
        if (!isDefaultSynthInstrumentId(existingId) && !isGeneratedMidiProgramInstrumentId(existingId))
            continue;
        // Keep full GM Drum Kit on Channel 10 rather than mapping one single-shot WAV across all pads
        if (isDrumChannelTrack)
            continue;

        juce::var selected;
        auto preferred = preferredCategoriesForTrack(trackName, result.genre);
        for (const auto& cat : preferred)
        {
            auto it = instrumentByCategory.find(cat);
            if (it != instrumentByCategory.end())
            {
                selected = it->second;
                break;
            }
        }

        if (selected.isVoid() || !selected.isObject())
        {
            // If we can't find a category match for this track, keep the default synth.
            // This prevents drum samples from being assigned to melodic tracks when
            // instruments_used only contains drum categories.
            if (preferred.empty())
                selected = instrumentByCategory.begin()->second;
            else
                continue;
        }

        auto* selectedObj = selected.getDynamicObject();
        if (!selectedObj)
            continue;

        auto samplePath = selectedObj->getProperty("path").toString();
        auto sampleName = selectedObj->getProperty("name").toString();
        auto sampleCategory = selectedObj->getProperty("category").toString();
        if (samplePath.isEmpty())
            continue;

        // Slice 10C: NEVER overwrite polyphonic melodic/chord/GM tracks with raw single-shot WAV files.
        // Only bind verified multi-sample Expansion/XPM/SFZ/SF2 or ApolloAnalog definitions here.
        if (!shouldAllowGeneratedAutoBindAsset(trackName, sampleCategory, existingId, isDrumChannelTrack, samplePath))
            continue;

        const juce::String normalizedId = normalizeGeneratedMultiSampleInstrumentId(samplePath);
        if (normalizedId.isEmpty())
            continue;

        juce::File assetFile(samplePath);
        if (sampleName.isEmpty())
            sampleName = assetFile.existsAsFile() ? assetFile.getFileNameWithoutExtension() : normalizedId;

        auto trackNode = appState.getProjectState().getTrackNode(trackIndex);
        if (trackNode.isValid())
        {
            trackNode.setProperty(Project::IDs::instrumentId, normalizedId, nullptr);
            if (assetFile.existsAsFile())
                trackNode.setProperty(Project::IDs::path, assetFile.getFullPathName(), nullptr);
        }

        if (assetFile.existsAsFile())
            appState.getProjectState().setInstrument(trackIndex, sampleName, assetFile.getFullPathName());
        trackInstrumentSelected(trackIndex, normalizedId);
    }
}

void MainComponent::applyGeneratedInstrumentPatchSubset(const GenerationResult& result)
{
    juce::ScopedValueSetter<bool> guard(applyingGeneratedInstruments, true);
    juce::var patchesVar = result.instrumentPatches;

    // Fallback to project_metadata.json if result didn't include patches or sent an empty list.
    auto* directPatchArray = patchesVar.getArray();
    if (directPatchArray == nullptr || directPatchArray->isEmpty())
        patchesVar = loadGeneratedOutputPropertyForCurrentMidi(result.midiPath, "instrument_patches");

    if (!patchesVar.isArray())
    {
        DBG("MainComponent: No instrument_patches data available for default-synth preview adapter.");
        return;
    }

    auto mixerNode = appState.getProjectState().getMixerNode();
    if (!mixerNode.isValid())
        return;

    struct EligibleDefaultSynthTrack
    {
        int index = -1;
        juce::String name;
    };

    std::vector<EligibleDefaultSynthTrack> eligibleTracks;
    for (const auto& child : mixerNode)
    {
        if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
            continue;

        const auto instrumentId = child.getProperty(Project::IDs::instrumentId).toString();
        if (!isDefaultSynthInstrumentId(instrumentId) && !isGeneratedMidiProgramInstrumentId(instrumentId))
            continue;

        eligibleTracks.push_back({
            (int)child.getProperty(Project::IDs::index, 0),
            child.getProperty(Project::IDs::name).toString()
        });
    }

    if (eligibleTracks.empty())
    {
        DBG("MainComponent: No default-synth tracks remained eligible for InstrumentPatch preview mapping.");
        return;
    }

    std::map<int, std::vector<juce::var>> matchedPatchesByTrack;

    if (auto* patchArray = patchesVar.getArray())
    {
        for (const auto& patchVar : *patchArray)
        {
            auto* patchObj = patchVar.getDynamicObject();
            if (patchObj == nullptr)
                continue;

            const auto trackRole = patchObj->getProperty("track_role").toString().toLowerCase();

            juce::String family;
            if (auto patchProfile = patchObj->getProperty("patch_profile"); patchProfile.isObject())
            {
                if (auto* patchProfileObj = patchProfile.getDynamicObject())
                    family = patchProfileObj->getProperty("family").toString().toLowerCase();
            }

            if (trackRole.isEmpty() || family.isEmpty())
                continue;

            std::vector<int> candidateTracks;
            for (const auto& track : eligibleTracks)
            {
                if (!trackNameMatchesPatchRole(track.name, trackRole))
                    continue;

                if (!trackNameSupportsPatchFamily(track.name, result.genre, family))
                    continue;

                candidateTracks.push_back(track.index);
            }

            if (candidateTracks.size() == 1)
                matchedPatchesByTrack[candidateTracks.front()].push_back(patchVar);
        }
    }

    if (matchedPatchesByTrack.empty())
    {
        DBG("MainComponent: instrument_patches were present but no default-synth tracks matched conservatively.");
        return;
    }

    for (const auto& track : eligibleTracks)
    {
        auto it = matchedPatchesByTrack.find(track.index);
        if (it == matchedPatchesByTrack.end())
            continue;

        if (it->second.size() != 1)
        {
            DBG("MainComponent: Skipping ambiguous InstrumentPatch match for track " << track.index
                << " (" << track.name << ")");
            continue;
        }

        const auto& matchedPatchVar = it->second.front();
        if (auto samplePathHint = sampleLayerPathHintFromPatch(matchedPatchVar); samplePathHint.isNotEmpty())
        {
            auto trackNode = appState.getProjectState().getTrackNode(track.index);
            const juce::String existingTrackInstId = trackNode.isValid()
                ? trackNode.getProperty(Project::IDs::instrumentId).toString()
                : juce::String();
            const bool isDrumTrack = trackNode.isValid()
                && trackNode.hasProperty(Project::IDs::midiChannel)
                && (int)trackNode.getProperty(Project::IDs::midiChannel) == 9;
            juce::String patchCategory;
            if (auto* patchObj = matchedPatchVar.getDynamicObject())
                patchCategory = patchObj->getProperty("track_role").toString();

            // Slice 10C: NEVER clobber polyphonic melodic/GM tracks with raw single-shot WAV sample hints.
            // Only bind verified multi-sample SF2/SFZ/XPM or ApolloAnalog definitions.
            if (shouldAllowGeneratedAutoBindAsset(track.name, patchCategory, existingTrackInstId, isDrumTrack, samplePathHint))
            {
                const juce::String normalizedId = normalizeGeneratedMultiSampleInstrumentId(samplePathHint);
                if (normalizedId.isNotEmpty())
                {
                    juce::File assetFile(samplePathHint);
                    auto assetName = assetFile.existsAsFile()
                        ? assetFile.getFileNameWithoutExtension()
                        : normalizedId;
                    if (assetName.isEmpty())
                    {
                        if (auto* patchObj = matchedPatchVar.getDynamicObject())
                            assetName = patchObj->getProperty("display_name").toString();
                    }

                    if (trackNode.isValid())
                    {
                        trackNode.setProperty(Project::IDs::instrumentId, normalizedId, nullptr);
                        if (assetFile.existsAsFile())
                            trackNode.setProperty(Project::IDs::path, assetFile.getFullPathName(), nullptr);
                    }

                    if (assetFile.existsAsFile())
                        appState.getProjectState().setInstrument(track.index, assetName, assetFile.getFullPathName());
                    trackInstrumentSelected(track.index, normalizedId);
                    continue;
                }
            }
        }

        // Keep shared FluidR3_GM SoundFont audio intact when available (or preloading);
        // only fall back to Default Synth patch approximation if no GM SoundFont is available.
        if (audioEngine.isDefaultGmSoundFontAvailableOrLoading())
            continue;

        const auto subset = buildDefaultSynthPreviewSubset(matchedPatchVar);
        if (!subset.hasAnyValue())
            continue;

        auto trackNode = appState.getProjectState().getTrackNode(track.index);
        if (!trackNode.isValid())
            continue;

        trackNode.setProperty(Project::IDs::instrumentId, "default_sine", nullptr);

        if (subset.hasWaveform)
            trackNode.setProperty(Project::IDs::defaultSynthWaveform, subset.waveformId, nullptr);
        if (subset.hasAttack)
            trackNode.setProperty(Project::IDs::defaultSynthAttack, subset.attackSeconds, nullptr);
        if (subset.hasDecay)
            trackNode.setProperty(Project::IDs::defaultSynthDecay, subset.decaySeconds, nullptr);
        if (subset.hasSustain)
            trackNode.setProperty(Project::IDs::defaultSynthSustain, subset.sustainLevel, nullptr);
        if (subset.hasRelease)
            trackNode.setProperty(Project::IDs::defaultSynthRelease, subset.releaseSeconds, nullptr);
        if (subset.hasCutoff)
            trackNode.setProperty(Project::IDs::defaultSynthCutoff, subset.cutoffHz, nullptr);
        if (subset.hasCutoffVelocityDelta)
            trackNode.setProperty(Project::IDs::defaultSynthCutoffVelocityDelta, subset.cutoffVelocityDeltaHz, nullptr);
        if (subset.hasLfoRate)
            trackNode.setProperty(Project::IDs::defaultSynthLfoRate, subset.lfoRateHz, nullptr);
        if (subset.hasLfoDepth)
            trackNode.setProperty(Project::IDs::defaultSynthLfoDepth, subset.lfoDepth, nullptr);

        // Reuse the existing default-synth seam so the engine stays aligned with the
        // per-track project state without touching mastering/live-FX routing.
        trackInstrumentSelected(track.index, "default_sine");
    }
}

//==============================================================================
void MainComponent::setupOSCConnection()
{
    oscBridge = std::make_unique<OSCBridge>(9001, 9000);
    oscBridge->addListener(this);
    
    if (!oscBridge->connect())
    {
        DBG("Warning: Could not establish OSC connection");
    }
}

//==============================================================================
void MainComponent::setupBottomPanel()
{
    // Create all components first before adding listeners
    
    // Genre Selector - positioned above prompt panel
    genreSelector = std::make_unique<GenreSelector>();
    addAndMakeVisible(*genreSelector);
    
    // Instrument Browser - will be shown in floating window
    instrumentBrowser = std::make_unique<InstrumentBrowserPanel>(audioEngine.getDeviceManager());
    // NOT added to this component - goes in floating window
    
    // FX Chain Panel - shown in bottom panel when triggered
    fxChainPanel = std::make_unique<FXChainPanel>();
    fxChainPanel->setProjectState(&appState.getProjectState());
    addChildComponent(*fxChainPanel);
    
    // Expansion Browser Panel - will be shown in floating window
    expansionBrowser = std::make_unique<ExpansionBrowserPanel>();
    expansionBrowser->setCatalog(&audioEngine.getInstrumentCatalog());
    // NOT added to this component - goes in floating window
    
    // Mixer Component - shown in bottom panel when triggered
    mixerComponent = std::make_unique<UI::MixerComponent>();
    mixerComponent->bindToProject(appState.getProjectState());
    mixerComponent->setAudioEngine(&audioEngine);
    
    // Initialize mixer strips from project state
    juce::StringArray trackNames;
    auto mixerNode = appState.getProjectState().getMixerNode();
    for (const auto& child : mixerNode)
    {
        if (child.hasType(Project::IDs::TRACK))
            trackNames.add(child.getProperty(Project::IDs::name));
    }
    if (trackNames.isEmpty())
    {
        for (int i = 0; i < 4; ++i)
            trackNames.add("Track " + juce::String(i + 1));
    }
    mixerComponent->setTracks(trackNames);
    mixerComponent->onTrackFxRequested = [this](int trackIdx) {
        openFxChainForTrack(trackIdx);
    };
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        mixerComponent->onPlaybackModeToggled = [safeThis](bool preferLiveMix) {
            if (safeThis != nullptr)
                safeThis->setPlaybackMixMode(preferLiveMix, {}, !preferLiveMix);
        };
    }
    addChildComponent(*mixerComponent);
    
    // Take Lane Panel - shown in bottom panel when triggered
    takeLanePanel = std::make_unique<TakeLanePanel>();
    addChildComponent(*takeLanePanel);
    
    // Now add listeners AFTER all components are created
    genreSelector->addListener(this);
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        genreSelector->onGenreMixChanged = [safeThis](const GenreMixRecipeSpec& recipe, bool active) {
            if (safeThis != nullptr)
                safeThis->handleGenreMixChanged(recipe, active);
        };
    }
    instrumentBrowser->addListener(this);
    fxChainPanel->addListener(this);
    expansionBrowser->addListener(this);
    takeLanePanel->addListener(this);
    
    // Sync currentGenre from GenreSelector's initial state (defaults to "auto")
    currentGenre = genreSelector->getSelectedGenreId();
    syncPromptPanelContextForSynthesis();
    syncPlaybackModeAndSafetyRamp(false);
    
    // Request initial instrument data
    if (instrumentBrowser)
        instrumentBrowser->requestInstrumentData();
}

void MainComponent::statusMessageRequested(const juce::String& message, bool isError)
{
    currentStatus = message;
    if (transportBar)
        transportBar->showTransientStatus(message, isError ? AppColours::error : AppColours::primaryLight);
    repaint();
}

void MainComponent::midiRecordDisarmed()
{
    flushPendingLiveRecordMidiSync();
}

void MainComponent::transportStopRequested()
{
    if (audioEngine.getAudioTrackEngine().isCountingIn() || pendingAudioRecordAfterCountIn)
    {
        audioEngine.getAudioTrackEngine().cancelCountIn();
        pendingAudioRecordAfterCountIn = false;
        currentStatus = "Count-In cancelled";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::textSecondary);
        repaint();
        return;
    }

    if (audioEngine.isAudioRecording())
        stopAndCommitAudioRecording(false); // TransportComponent::stopClicked() stops audioEngine right after

    if (hasAuditionBackupMidi)
    {
        audioEngine.loadMidiData(auditionBackupMidi);
        hasAuditionBackupMidi = false;
        clearTakeLanePlayingBadges();
    }

    midiRecordStartedFromStopped = false;
    flushPendingLiveRecordMidiSync();
    if (transportBar)
        transportBar->refreshTransportButtonStates();
}

void MainComponent::transportRecordRequested()
{
    toggleGlobalAudioRecord();
}

void MainComponent::transportClickToggled(bool enabled)
{
    currentStatus = enabled ? "Metronome Click ON" : "Metronome Click OFF";
    repaint();
}

void MainComponent::transportCountInChanged(int bars)
{
    currentStatus = (bars > 0)
        ? ("Count-In: " + juce::String(bars) + " Bar" + (bars > 1 ? "s" : ""))
        : "Count-In: Off";
    repaint();
}

void MainComponent::toggleGlobalAudioRecord()
{
    auto& ate = audioEngine.getAudioTrackEngine();

    // 1. Pressing Rec during Count-In cancels Count-In cleanly
    if (ate.isCountingIn() || pendingAudioRecordAfterCountIn)
    {
        ate.cancelCountIn();
        pendingAudioRecordAfterCountIn = false;
        if (visualizationPanel)
            if (auto* browser = visualizationPanel->getStudioBrowserComponent())
                browser->pauseSandboxForAudioRecording(false);
        currentStatus = "Count-In cancelled";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::textSecondary);
        repaint();
        return;
    }

    // 2. Pressing Rec while recording finishes & commits clips (stops transport for single-pass,
    //    or punches out cleanly while continuing playback if punched in mid-play)
    if (audioEngine.isAudioRecording())
    {
        stopAndCommitAudioRecording(audioRecordStartedFromStopped);
        return;
    }

    // 3. Ensure at least one Audio Track is armed; if none armed, route MIDI/Sample Pad Rec or auto-arm Audio Track
    auto& ps = appState.getProjectState();
    if (!ate.hasAnyArmedTrack())
    {
        const int selIdx = visualizationPanel ? visualizationPanel->getSelectedTrackIndex() : -1;
        const bool midiRecArmed = (visualizationPanel != nullptr && visualizationPanel->isMidiRecordOrOverdubArmed())
                                  || audioEngine.isRecordingArmed();
        const bool selectedIsMidi = (selIdx >= 0 && !ps.isTrackAudio(selIdx));

        if (midiRecArmed || selectedIsMidi)
        {
            bool punchedOut = false;
            if (audioEngine.isRecordingArmed() && audioEngine.isPlaying())
            {
                punchedOut = true;
                if (visualizationPanel)
                    visualizationPanel->setMidiRecordOverdubState(false, false);
                else
                    audioEngine.setRecordingArmed(false);

                flushPendingLiveRecordMidiSync();

                const bool shouldStop = midiRecordStartedFromStopped;
                midiRecordStartedFromStopped = false;
                if (shouldStop)
                    audioEngine.stop();
                currentStatus = shouldStop ? "MIDI/Pad Recording stopped" : "MIDI/Pad Recording punched out";
            }
            else
            {
                if (visualizationPanel)
                {
                    const bool keepOvr = visualizationPanel->getMpcPadDeck() != nullptr
                                         && visualizationPanel->getMpcPadDeck()->isOverdubEnabled();
                    visualizationPanel->setMidiRecordOverdubState(!keepOvr, keepOvr);
                }
                else
                {
                    audioEngine.setRecordingArmed(true);
                }
                midiRecordStartedFromStopped = !audioEngine.isPlaying();
                if (!audioEngine.isPlaying())
                    audioEngine.play();
                currentStatus = "Recording MIDI / Pads...";
            }
            if (transportBar)
            {
                transportBar->refreshTransportButtonStates();
                transportBar->showTransientStatus(currentStatus,
                                                  punchedOut ? AppColours::textSecondary : AppColours::mpcAmber);
            }
            repaint();
            return;
        }

        if (selIdx >= 0 && ps.isTrackAudio(selIdx))
        {
            ps.setAudioTrackParam(selIdx, Project::IDs::armed, true);
        }
        else
        {
            const juce::String msg = "Arm an Audio or MIDI/Sample Track [R] to record";
            currentStatus = msg;
            if (transportBar)
                transportBar->showTransientStatus(msg, AppColours::warning);
            repaint();
            return;
        }
    }

    // 4. Activate full-duplex audio input on demand with non-blocking error feedback
    const int requiredInCh = ate.getRequiredInputChannelsForArmedTracks();
    const juce::String inErr = audioEngine.ensureAudioInputOpen(requiredInCh, false);
    if (inErr.isNotEmpty())
    {
        currentStatus = inErr;
        if (transportBar)
            transportBar->showTransientStatus(inErr, AppColours::error);
        repaint();
        return;
    }

    audioRecordStartedFromStopped = !audioEngine.isPlaying();

    // 5. Run Count-In when configured and starting from stopped; punch-in immediately if already playing
    const int ciBars = ate.getCountInBars();
    if (ciBars > 0 && !audioEngine.isPlaying())
    {
        pendingAudioRecordAfterCountIn = true;
        if (visualizationPanel)
            if (auto* browser = visualizationPanel->getStudioBrowserComponent())
                browser->pauseSandboxForAudioRecording(true);
        const double bpm = juce::jlimit(40.0, 240.0, (double)appState.getBPM());
        ate.startCountIn(ciBars, bpm);
        currentStatus = "Count-In (" + juce::String(ciBars) + " bar" + (ciBars > 1 ? "s" : "") + ")...";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    beginAudioRecordingNow();
}

void MainComponent::beginAudioRecordingNow()
{
    pendingAudioRecordAfterCountIn = false;

    juce::File recordingsDir;
    const auto projFile = appState.getCurrentProjectFile();
    if (projFile.existsAsFile())
    {
        recordingsDir = projFile.getParentDirectory()
                            .getChildFile(projFile.getFileNameWithoutExtension() + "_files")
                            .getChildFile("audio")
                            .getChildFile("recordings");
    }

    if (!audioEngine.startAudioRecording(recordingsDir))
    {
        if (visualizationPanel)
            if (auto* browser = visualizationPanel->getStudioBrowserComponent())
                browser->pauseSandboxForAudioRecording(false);
        const auto err = audioEngine.getLastAudioInputError();
        currentStatus = err.isNotEmpty() ? err : "Could not start Audio Track recording";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::error);
        repaint();
        return;
    }

    // Real-time audio recording guardrail: pause Wasm sandbox VM (0% CPU contention)
    if (visualizationPanel)
        if (auto* browser = visualizationPanel->getStudioBrowserComponent())
            browser->pauseSandboxForAudioRecording(true);

    currentStatus = "Recording Audio Track(s)...";
    if (transportBar)
        transportBar->showTransientStatus(currentStatus, AppColours::error);
    repaint();
}

void MainComponent::stopAndCommitAudioRecording(bool stopTransport)
{
    pendingAudioRecordAfterCountIn = false;
    audioEngine.getAudioTrackEngine().cancelCountIn();

    auto createdClips = audioEngine.stopAudioRecording(true);
    if (visualizationPanel)
        if (auto* browser = visualizationPanel->getStudioBrowserComponent())
            browser->pauseSandboxForAudioRecording(false);
    if (stopTransport && audioEngine.isPlaying())
        audioEngine.stop();

    if (!createdClips.empty())
    {
        auto& ps = appState.getProjectState();
        ps.getUndoManager().beginNewTransaction("Record Audio Take");

        int committed = 0;
        for (const auto& [audioTrackId, clip] : createdClips)
        {
            auto trackNode = ps.getAudioTrackNodeByAudioId(audioTrackId);
            if (!trackNode.isValid())
                continue;
            const int trackIdx = (int)trackNode.getProperty(Project::IDs::index, -1);
            if (trackIdx < 0)
                continue;

            ps.addAudioClip(trackIdx,
                            clip.id,
                            clip.name,
                            clip.filePath,
                            clip.startBeats,
                            clip.recordedBpm,
                            clip.sourceOffsetSeconds,
                            clip.durationSeconds,
                            clip.gainDb,
                            clip.fadeInSeconds,
                            clip.fadeOutSeconds,
                            clip.muted,
                            clip.colour,
                            /*beginTransaction=*/false);
            ++committed;
        }

        currentStatus = "Recorded " + juce::String(committed) + " audio clip" + (committed != 1 ? "s" : "");
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::success);
        if (visualizationPanel)
            visualizationPanel->refreshArrangementView();
    }
    else
    {
        currentStatus = "Recording stopped (no audio captured)";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::textSecondary);
    }

    audioRecordStartedFromStopped = false;
    repaint();
}

void MainComponent::transportBPMChanged(int newBPM)
{
    const int clamped = juce::jlimit(40, 240, newBPM);
    applyRuntimeBpmChange(clamped, false);

    syncPromptPanelContextForSynthesis();
    currentStatus = "Tempo: " + juce::String(clamped) + " BPM";
    repaint();
}

void MainComponent::toolsMenuItemSelected(int itemId)
{
    if (itemId == 9)
    {
        scanVst3PluginsRequested();
        return;
    }
    showToolWindow(itemId);
}

void MainComponent::transportSaveRequested(bool forceSaveAs, bool exportMidiOnly)
{
    promptSaveProject(forceSaveAs, exportMidiOnly);
}

void MainComponent::transportExportMixWavRequested()
{
    promptExportMixWav();
}

void MainComponent::promptExportMixWav()
{
    if (mixExportInProgress.load())
    {
        currentStatus = "Mixdown WAV export already in progress...";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    if (audioEngine.isAudioRecording() || audioEngine.getAudioTrackEngine().isCountingIn())
    {
        currentStatus = "Stop audio recording before exporting Mix WAV.";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    if (!audioEngine.hasPlayableContent() || audioEngine.getTotalDuration() <= 0.0001)
    {
        currentStatus = "Nothing to export - generate, load, or record audio first.";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::error);
        repaint();
        return;
    }

    juce::File suggestedDir = appState.getDefaultSaveDirectory();
    juce::String projectName = appState.getCurrentProjectFile().existsAsFile()
        ? appState.getCurrentProjectFile().getFileNameWithoutExtension()
        : ("apollo_session_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"));
    juce::File initialTarget = suggestedDir.getChildFile(projectName + "_mix.wav");

    exportMixWavChooser = std::make_unique<juce::FileChooser>(
        "Export Mix WAV (24-bit Stereo)...",
        initialTarget,
        "*.wav");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto chooserFlags = juce::FileBrowserComponent::saveMode
                      | juce::FileBrowserComponent::canSelectFiles
                      | juce::FileBrowserComponent::warnAboutOverwriting;

    exportMixWavChooser->launchAsync(chooserFlags, [safeThis](const juce::FileChooser& fc) {
        if (safeThis == nullptr)
            return;

        auto chosen = fc.getResult();
        if (chosen == juce::File())
            return;

        if (!chosen.hasFileExtension(".wav"))
            chosen = chosen.withFileExtension(".wav");

        if (safeThis->mixExportInProgress.exchange(true))
            return;

        const double sr = safeThis->audioEngine.getSampleRate() > 0.0
            ? safeThis->audioEngine.getSampleRate()
            : 44100.0;

        safeThis->currentStatus = "Exporting 24-bit Mix WAV: " + chosen.getFileName() + "...";
        if (safeThis->transportBar)
            safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::primary);
        safeThis->repaint();

        if (safeThis->mixExportThread.joinable())
            safeThis->mixExportThread.join();

        mmg::AudioEngine* enginePtr = &safeThis->audioEngine;
        safeThis->mixExportThread = std::thread([safeThis, enginePtr, chosen, sr]() {
            const bool ok = enginePtr->renderToWavFile(chosen, sr, 24);

            juce::MessageManager::callAsync([safeThis, chosen, ok]() {
                if (safeThis == nullptr)
                    return;

                safeThis->mixExportInProgress.store(false);
                if (ok)
                {
                    safeThis->currentStatus = "Exported 24-bit Mix WAV: " + chosen.getFileName();
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::success);
                    if (safeThis->visualizationPanel)
                        safeThis->visualizationPanel->refreshRecentFiles();
                }
                else
                {
                    safeThis->currentStatus = "Failed to export Mix WAV: " + chosen.getFileName();
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::error);
                }
                safeThis->repaint();
            });
        });
    });
}

void MainComponent::promptExportMasterWav()
{
    if (mixExportInProgress.load())
    {
        currentStatus = "WAV export already in progress...";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    if (audioEngine.isAudioRecording() || audioEngine.getAudioTrackEngine().isCountingIn())
    {
        currentStatus = "Stop audio recording before exporting Master WAV.";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    const bool hasAnySource = audioEngine.hasAudioFileLoaded()
        || audioEngine.hasMidiLoaded()
        || audioEngine.getAudioTrackEngine().hasAnyClips();
    if (!hasAnySource)
    {
        currentStatus = "No audio, MIDI, or Audio Tracks loaded to export.";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    const juce::File masterWav = audioEngine.getLoadedAudioFile();
    juce::File suggestedDir = resolveDefaultOutputDir().getChildFile("exports");
    suggestedDir.createDirectory();
    juce::String projectName = appState.getCurrentProjectFile().existsAsFile()
        ? appState.getCurrentProjectFile().getFileNameWithoutExtension()
        : (masterWav.existsAsFile()
            ? masterWav.getFileNameWithoutExtension()
            : ("apollo_session_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S")));
    juce::File initialTarget = suggestedDir.getChildFile(projectName + "_master.wav");

    exportMasterWavChooser = std::make_unique<juce::FileChooser>(
        "Export Master WAV...",
        initialTarget,
        "*.wav");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto chooserFlags = juce::FileBrowserComponent::saveMode
                      | juce::FileBrowserComponent::canSelectFiles
                      | juce::FileBrowserComponent::warnAboutOverwriting;

    exportMasterWavChooser->launchAsync(chooserFlags, [safeThis](const juce::FileChooser& fc) {
        if (safeThis == nullptr)
            return;

        auto chosen = fc.getResult();
        if (chosen == juce::File())
            return;

        if (!chosen.hasFileExtension(".wav"))
            chosen = chosen.withFileExtension(".wav");

        chosen.getParentDirectory().createDirectory();

        const juce::File currentMasterWav = safeThis->audioEngine.getLoadedAudioFile();
        if (safeThis->shouldBounceMasterWavExport(currentMasterWav))
        {
            safeThis->syncAllLiveFxChainsToEngine();
            if (safeThis->mixExportInProgress.exchange(true))
                return;

            const double sr = safeThis->audioEngine.getSampleRate() > 0.0
                ? safeThis->audioEngine.getSampleRate()
                : 44100.0;

            safeThis->currentStatus = "Bouncing 24-bit Master WAV: " + chosen.getFileName() + "...";
            if (safeThis->transportBar)
                safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::primary);
            safeThis->repaint();

            if (safeThis->mixExportThread.joinable())
                safeThis->mixExportThread.join();

            mmg::AudioEngine* enginePtr = &safeThis->audioEngine;
            safeThis->mixExportThread = std::thread([safeThis, enginePtr, chosen, sr]() {
                const bool ok = enginePtr->renderToWavFile(chosen, sr, 24);

                juce::MessageManager::callAsync([safeThis, chosen, ok]() {
                    if (safeThis == nullptr)
                        return;

                    safeThis->mixExportInProgress.store(false);
                    if (ok)
                    {
                        safeThis->currentStatus = "Exported 24-bit Master WAV: " + chosen.getFileName();
                        if (safeThis->transportBar)
                            safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::success);
                        if (safeThis->visualizationPanel)
                            safeThis->visualizationPanel->refreshRecentFiles();
                    }
                    else
                    {
                        safeThis->currentStatus = "Failed to export Master WAV: " + chosen.getFileName();
                        if (safeThis->transportBar)
                            safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::error);
                    }
                    safeThis->repaint();
                });
            });
            return;
        }

        const bool ok = (currentMasterWav == chosen) ? true : currentMasterWav.copyFileTo(chosen);
        if (ok)
        {
            safeThis->currentStatus = "Exported Master WAV: " + chosen.getFileName();
            if (safeThis->transportBar)
                safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::success);
            if (safeThis->visualizationPanel)
                safeThis->visualizationPanel->refreshRecentFiles();
        }
        else
        {
            safeThis->currentStatus = "Failed to export Master WAV: " + chosen.getFileName();
            if (safeThis->transportBar)
                safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::error);
        }
        safeThis->repaint();
    });
}

void MainComponent::promptExportLiveMixWav()
{
    if (mixExportInProgress.load())
    {
        currentStatus = "Live Mix WAV export already in progress...";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    if (audioEngine.isAudioRecording() || audioEngine.getAudioTrackEngine().isCountingIn())
    {
        currentStatus = "Stop audio recording before exporting Live Mix WAV.";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    if ((!audioEngine.hasMidiLoaded() && !audioEngine.getAudioTrackEngine().hasAnyClips())
        || audioEngine.getTotalDuration() <= 0.0001)
    {
        currentStatus = "No Live Mix MIDI stems or Audio Tracks loaded to bounce.";
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::error);
        repaint();
        return;
    }

    juce::File suggestedDir = appState.getDefaultSaveDirectory();
    juce::String projectName = appState.getCurrentProjectFile().existsAsFile()
        ? appState.getCurrentProjectFile().getFileNameWithoutExtension()
        : ("apollo_session_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"));
    juce::File initialTarget = suggestedDir.getChildFile(projectName + "_live_mix.wav");

    exportMixWavChooser = std::make_unique<juce::FileChooser>(
        "Export Live Mix WAV (24-bit Stereo)...",
        initialTarget,
        "*.wav");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto chooserFlags = juce::FileBrowserComponent::saveMode
                      | juce::FileBrowserComponent::canSelectFiles
                      | juce::FileBrowserComponent::warnAboutOverwriting;

    exportMixWavChooser->launchAsync(chooserFlags, [safeThis](const juce::FileChooser& fc) {
        if (safeThis == nullptr)
            return;

        auto chosen = fc.getResult();
        if (chosen == juce::File())
            return;

        if (!chosen.hasFileExtension(".wav"))
            chosen = chosen.withFileExtension(".wav");

        if (safeThis->mixExportInProgress.exchange(true))
            return;

        const double sr = safeThis->audioEngine.getSampleRate() > 0.0
            ? safeThis->audioEngine.getSampleRate()
            : 44100.0;

        // Force Live Mix path during offline bounce while preserving user's prior playback mode and faders.
        const bool prevPreferLive = safeThis->audioEngine.isPreferLiveTracksMix();
        safeThis->suppressMasterWavSafetyRamp = true;
        if (!prevPreferLive)
            safeThis->audioEngine.setPreferLiveTracksMix(true);

        safeThis->currentStatus = "Bouncing 24-bit Live Mix WAV: " + chosen.getFileName() + "...";
        if (safeThis->transportBar)
            safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::primary);
        safeThis->repaint();

        if (safeThis->mixExportThread.joinable())
            safeThis->mixExportThread.join();

        mmg::AudioEngine* enginePtr = &safeThis->audioEngine;
        safeThis->mixExportThread = std::thread([safeThis, enginePtr, chosen, sr, prevPreferLive]() {
            const bool ok = enginePtr->renderToWavFile(chosen, sr, 24);

            juce::MessageManager::callAsync([safeThis, chosen, ok, prevPreferLive]() {
                if (safeThis == nullptr)
                    return;

                if (!prevPreferLive)
                    safeThis->audioEngine.setPreferLiveTracksMix(false);
                safeThis->suppressMasterWavSafetyRamp = false;
                safeThis->syncPlaybackModeAndSafetyRamp(false);
                safeThis->mixExportInProgress.store(false);

                if (ok)
                {
                    safeThis->currentStatus = "Exported 24-bit Live Mix WAV: " + chosen.getFileName();
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::success);
                    if (safeThis->visualizationPanel)
                        safeThis->visualizationPanel->refreshRecentFiles();
                }
                else
                {
                    safeThis->currentStatus = "Failed to export Live Mix WAV: " + chosen.getFileName();
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::error);
                }
                safeThis->repaint();
            });
        });
    });
}

void MainComponent::transportOpenFileRequested(const juce::File& file)
{
    if (!file.existsAsFile())
        return;

    if (file.hasFileExtension(".mmg"))
    {
        if (!appState.loadProject(file))
        {
            currentStatus = "Failed to open project: " + file.getFileName();
            repaint();
        }
        return;
    }

    if (RecentFilesPanel::isAudioFile(file))
    {
        if (hasEstablishedWorkProject())
        {
            juce::PopupMenu menu;
            menu.addItem(1, "Add as Audio Track (Keep Current Project)");
            menu.addItem(2, "Add as Audio Track & Copy to Imports Folder");
            menu.addSeparator();
            menu.addItem(3, "Audition as Master Reference WAV (Keep Tracks)");

            juce::Component::SafePointer<MainComponent> safeThis(this);
            auto options = transportBar != nullptr
                ? juce::PopupMenu::Options().withTargetComponent(transportBar.get())
                : juce::PopupMenu::Options();

            menu.showMenuAsync(options, [safeThis, file](int result) {
                if (safeThis == nullptr || result == 0)
                    return;
                if (result == 1)
                    safeThis->importAudioFileAsTrack(file, false, false);
                else if (result == 2)
                    safeThis->importAudioFileAsTrack(file, false, true);
                else if (result == 3)
                    safeThis->loadAudioAsMasterReferenceRequested(file);
            });
            return;
        }

        if (RecentFilesPanel::classifyFile(file, resolveDefaultOutputDir()) == RecentFilesPanel::WorkspaceFolder::Exports)
            loadAudioAsMasterReferenceRequested(file);
        else
            importAudioFileAsTrack(file, false, false);
        return;
    }

    if (file.hasFileExtension(".mid;.midi"))
    {
        audioEngine.loadMidiFile(file);
        if (visualizationPanel)
            visualizationPanel->loadMidiFile(file);
    }
    fileSelected(file);
}

bool MainComponent::importAudioFileAsTrack(const juce::File& audioFile,
                                           bool atPlayhead,
                                           bool copyToImports)
{
    if (!audioFile.existsAsFile())
    {
        currentStatus = "Audio file not found: " + audioFile.getFileName();
        if (transportBar != nullptr)
            transportBar->showTransientStatus(currentStatus, AppColours::error);
        repaint();
        return false;
    }

    double durationSec = 0.0;
    {
        std::unique_ptr<juce::AudioFormatReader> reader(
            audioEngine.getAudioFormatManager().createReaderFor(audioFile));
        if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        {
            currentStatus = "Unsupported or unreadable audio file: " + audioFile.getFileName();
            if (transportBar != nullptr)
                transportBar->showTransientStatus(currentStatus, AppColours::error);
            repaint();
            return false;
        }
        durationSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    }

    const juce::File importsDir = resolveDefaultOutputDir().getChildFile("imports");
    const juce::File targetFile = resolveUniqueImportTargetFile(audioFile, importsDir, copyToImports);
    if (!targetFile.existsAsFile())
    {
        currentStatus = "Failed to copy audio file into Imports folder: " + audioFile.getFileName();
        if (transportBar != nullptr)
            transportBar->showTransientStatus(currentStatus, AppColours::error);
        repaint();
        return false;
    }

    const double bpm = static_cast<double>(juce::jlimit(40, 240, appState.getBPM()));
    const double startBeats = computeImportStartBeats(atPlayhead, audioEngine.getPlaybackPosition(), bpm);
    const juce::String trackTitle = formatImportedAudioTrackTitle(targetFile);
    const juce::String clipName = targetFile.getFileNameWithoutExtension().trim().isNotEmpty()
        ? targetFile.getFileNameWithoutExtension().trim()
        : trackTitle;

    auto& ps = appState.getProjectState();
    const auto trackNode = ps.addAudioTrack(trackTitle, 0, true);
    const int trackIdx = (int)trackNode.getProperty(Project::IDs::index, -1);
    if (trackIdx < 0)
        return false;

    ps.addAudioClip(trackIdx, {}, clipName, targetFile.getFullPathName(), startBeats, bpm, 0.0, durationSec);
    hydrateAudioTracksFromProjectState(false);
    syncAllLiveFxChainsToEngine();

    if (visualizationPanel != nullptr)
    {
        visualizationPanel->refreshArrangementView();
        visualizationPanel->refreshRecentFiles();
    }

    currentStatus = "Imported '" + targetFile.getFileName() + "' onto new Audio Track (project preserved)";
    if (transportBar != nullptr)
        transportBar->showTransientStatus(currentStatus, AppColours::success);
    repaint();
    return true;
}

void MainComponent::importAudioToTrackRequested(const juce::File& audioFile,
                                                bool atPlayhead,
                                                bool copyToImports)
{
    importAudioFileAsTrack(audioFile, atPlayhead, copyToImports);
}

void MainComponent::loadAudioAsMasterReferenceRequested(const juce::File& audioFile)
{
    if (!audioFile.existsAsFile())
        return;

    if (audioEngine.loadAudioFile(audioFile))
    {
        appState.getProjectState().setPreferLiveMix(audioEngine.isPreferLiveTracksMix());
        syncPlaybackModeAndSafetyRamp(false);
        currentStatus = "Auditioning Master Reference: " + audioFile.getFileName();
        if (transportBar != nullptr)
            transportBar->showTransientStatus(currentStatus, AppColours::info);
        if (visualizationPanel != nullptr)
        {
            visualizationPanel->setGenerationResultSummary(
                "Master Reference",
                audioFile.getFileName(),
                {},
                {},
                "Auditioning Master Reference WAV (tracks & FX preserved)");
        }
    }
    else
    {
        currentStatus = "Failed to load Master Reference: " + audioFile.getFileName();
        if (transportBar != nullptr)
            transportBar->showTransientStatus(currentStatus, AppColours::error);
    }
    repaint();
}

void MainComponent::promptSaveProject(bool forceSaveAs,
                                      bool exportMidiOnly,
                                      std::function<void(bool)> onComplete)
{
    if (!forceSaveAs && !exportMidiOnly && appState.getCurrentProjectFile().existsAsFile())
    {
        appState.getProjectState().setPreferLiveMix(audioEngine.isPreferLiveTracksMix());
        persistAllTrackPluginStatesToProject();
        persistDurationPresetToProjectState();
        const bool ok = appState.saveProject();
        currentStatus = ok
            ? ("Saved project: " + appState.getCurrentProjectFile().getFileName())
            : "Failed to save project";
        if (ok && visualizationPanel)
            visualizationPanel->refreshRecentFiles();
        repaint();
        if (onComplete)
            onComplete(ok);
        return;
    }

    const juce::String defaultExt = exportMidiOnly ? ".mid" : ".mmg";
    const juce::String wildcard = exportMidiOnly ? "*.mid" : "*.mmg;*.mid";
    const juce::String title = exportMidiOnly
        ? "Export Recorded MIDI..."
        : "Save Apollo Project (.mmg) or MIDI (.mid)...";

    juce::File suggestedDir = appState.getDefaultSaveDirectory();
    juce::String baseName = appState.getCurrentProjectFile().existsAsFile()
        ? appState.getCurrentProjectFile().getFileNameWithoutExtension()
        : ("apollo_session_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"));
    juce::File initialTarget = suggestedDir.getChildFile(baseName + defaultExt);

    saveProjectFileChooser = std::make_unique<juce::FileChooser>(title, initialTarget, wildcard);
    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto chooserFlags = juce::FileBrowserComponent::saveMode
                      | juce::FileBrowserComponent::canSelectFiles
                      | juce::FileBrowserComponent::warnAboutOverwriting;

    saveProjectFileChooser->launchAsync(chooserFlags, [safeThis, defaultExt, onComplete](const juce::FileChooser& fc) {
        if (safeThis == nullptr)
            return;

        auto chosen = fc.getResult();
        if (chosen == juce::File())
        {
            if (onComplete)
                onComplete(false);
            return;
        }

        if (!chosen.hasFileExtension(".mmg;.mid;.midi"))
            chosen = chosen.withFileExtension(defaultExt);

        safeThis->appState.getProjectState().setPreferLiveMix(safeThis->audioEngine.isPreferLiveTracksMix());
        safeThis->persistAllTrackPluginStatesToProject();
        safeThis->persistDurationPresetToProjectState();
        const bool ok = safeThis->appState.saveProjectAs(chosen);
        safeThis->currentStatus = ok
            ? ("Saved: " + chosen.getFileName())
            : ("Failed to save: " + chosen.getFileName());
        if (ok && safeThis->visualizationPanel)
            safeThis->visualizationPanel->refreshRecentFiles();
        safeThis->repaint();

        if (onComplete)
            onComplete(ok);
    });
}

void MainComponent::showToolWindow(int toolId)
{
    // 1 = Instruments (floating), 2 = FX Chain (bottom), 3 = Expansions (floating),
    // 4 = Mixer (bottom), 5 = Takes (bottom), 6 = Controls (floating), 7 = Mastering Suite (floating)
    
    switch (toolId)
    {
        case 1: // Instruments - floating window
        {
            if (!instrumentsWindow)
            {
                instrumentsWindow = std::make_unique<FloatingToolWindow>(
                    "Instrument Library",
                    AppColours::background,
                    instrumentBrowser.get());
            }
            instrumentsWindow->present(860, 640, this);
            
            // Only trigger scan if not already scanning and no instruments are loaded yet
            if (instrumentBrowser && !instrumentBrowser->isScanInProgress() && !instrumentBrowser->hasLoadedInstruments())
                instrumentBrowser->requestInstrumentData();
            break;
        }
        
        case 2: // FX Chain - bottom drawer (or floating when popped out)
        {
            if (fxChainPoppedOut && fxChainWindow)
            {
                if (fxChainWindow->isVisible())
                    fxChainWindow->toFront(true);
                else
                    fxChainWindow->present(920, 520, this);
                if (fxChainPanel)
                    fxChainPanel->refreshTracksFromProjectState();
            }
            else if (currentBottomTool == 2 && bottomPanelVisible)
            {
                hideBottomPanel();
            }
            else
            {
                bottomPanelVisible = true;
                currentBottomTool = 2;
                if (fxChainPanel)
                {
                    fxChainPanel->refreshTracksFromProjectState();
                    fxChainPanel->setVisible(true);
                }
                if (mixerComponent) mixerComponent->setVisible(false);
                if (takeLanePanel) takeLanePanel->setVisible(false);
                syncTakesToggleChipState();
                resized();
            }
            break;
        }
        
        case 3: // Expansions - floating window
        {
            if (!expansionsWindow)
            {
                expansionsWindow = std::make_unique<FloatingToolWindow>(
                    "Expansion Packs",
                    AppColours::background,
                    expansionBrowser.get());
            }
            expansionsWindow->present(900, 660, this);
            
            // Refresh local unified catalog immediately, then request backend list if needed
            if (expansionBrowser)
            {
                expansionBrowser->refreshFromCatalog();
                expansionBrowser->requestExpansionList();
            }
            break;
        }

        case 6: // Controls - floating window
        {
            if (!controlsWindow)
            {
                controlsWindow = std::make_unique<ControlsWindow>();
                if (auto* panel = controlsWindow->getControlsPanel())
                    panel->addListener(this);
            }

            updateControlsNextOverridesUi();
            controlsWindow->present(this);
            break;
        }
        
        case 4: // Mixer - bottom panel
        {
            if (currentBottomTool == 4 && bottomPanelVisible)
            {
                hideBottomPanel();
            }
            else
            {
                bottomPanelVisible = true;
                currentBottomTool = 4;
                if (fxChainPanel && !fxChainPoppedOut) fxChainPanel->setVisible(false);
                if (mixerComponent)
                {
                    mixerComponent->syncTracksFromProjectNow();
                    mixerComponent->setVisible(true);
                }
                if (takeLanePanel) takeLanePanel->setVisible(false);
                syncPlaybackModeAndSafetyRamp(false);
                syncTakesToggleChipState();
                resized();
            }
            break;
        }
        
        case 5: // Takes - bottom panel
        {
            if (currentBottomTool == 5 && bottomPanelVisible)
            {
                hideBottomPanel();
            }
            else
            {
                if (takeLanePanel && !takeLanePanel->hasTakes() && appState.getProjectState().hasAnyTakes())
                    takeLanePanel->setAvailableTakes(appState.getProjectState().buildTakesJsonFromProject());

                bottomPanelVisible = true;
                currentBottomTool = 5;
                if (fxChainPanel && !fxChainPoppedOut) fxChainPanel->setVisible(false);
                if (mixerComponent) mixerComponent->setVisible(false);
                if (takeLanePanel) takeLanePanel->setVisible(true);
                syncTakesToggleChipState();
                resized();
            }
            break;
        }
        
        case 7: // Mastering Suite - floating window
        {
            if (!masteringSuitePanel)
            {
                masteringSuitePanel = std::make_unique<MasteringSuitePanel>();
                masteringSuitePanel->addListener(this);
            }
            
            if (!masteringWindow)
            {
                masteringWindow = std::make_unique<FloatingToolWindow>(
                    "Mastering Suite",
                    AppColours::background,
                    masteringSuitePanel.get());
            }
            masteringWindow->present(940, 700, this);
            break;
        }

        case 8: // Spectrum / Tonal Balance - standalone floating window
        {
            if (!visualizationPanel || visualizationPanel->getSpectrumComponent() == nullptr)
                break;

            if (spectrumPoppedOut && spectrumWindow && spectrumWindow->isVisible())
            {
                spectrumWindow->toFront(true);
                break;
            }

            visualizationPanel->setSpectrumPoppedOut(true);
            spectrumPoppedOut = true;

            if (!spectrumWindow)
            {
                spectrumWindow = std::make_unique<FloatingToolWindow>(
                    "Apollo Spectrum — Tonal Balance Control",
                    AppColours::background,
                    visualizationPanel->getSpectrumComponent());

                juce::Component::SafePointer<MainComponent> safeThis(this);
                spectrumWindow->onWindowClosed = [safeThis]() {
                    if (safeThis == nullptr)
                        return;
                    if (safeThis->spectrumWindow)
                        safeThis->spectrumWindow->clearContentComponent();
                    safeThis->spectrumPoppedOut = false;
                    if (safeThis->visualizationPanel)
                        safeThis->visualizationPanel->setSpectrumPoppedOut(false);
                };
            }
            else
            {
                spectrumWindow->setContentNonOwned(visualizationPanel->getSpectrumComponent(), false);
            }

            spectrumWindow->present(1080, 640, this);
            break;
        }
    }
}

void MainComponent::spectrumPopOutRequested()
{
    if (spectrumPoppedOut)
    {
        if (spectrumWindow)
        {
            spectrumWindow->setVisible(false);
            spectrumWindow->clearContentComponent();
        }
        spectrumPoppedOut = false;
        if (visualizationPanel)
            visualizationPanel->setSpectrumPoppedOut(false);
    }
    else
    {
        showToolWindow(8);
    }
}

void MainComponent::browserPopOutRequested()
{
    if (!visualizationPanel)
        return;

    auto* browser = visualizationPanel->getStudioBrowserComponent();
    if (browser == nullptr)
        return;

    if (browserPoppedOut)
    {
        browser->prepareForPeerReparent();
        if (browserWindow)
        {
            browserWindow->setVisible(false);
            browserWindow->clearContentComponent();
        }
        browserPoppedOut = false;
        visualizationPanel->setBrowserPoppedOut(false);
        // Explicitly clicking Dock always brings the docked Browser tab into view!
        visualizationPanel->showBrowserTab();
        return;
    }

    // Tear down any WebView2 child HWND attached to MainComponent BEFORE moving to FloatingToolWindow
    browser->prepareForPeerReparent();
    visualizationPanel->setBrowserPoppedOut(true);
    browserPoppedOut = true;

    if (!browserWindow)
    {
        browserWindow = std::make_unique<FloatingToolWindow>(
            "Apollo Studio Browser",
            AppColours::background,
            browser);
        browserWindow->setColour(juce::ResizableWindow::backgroundColourId, AppColours::background);

        juce::Component::SafePointer<MainComponent> safeThis(this);
        browserWindow->onWindowClosed = [safeThis]() {
            if (safeThis == nullptr)
                return;
            if (safeThis->visualizationPanel)
            {
                if (auto* b = safeThis->visualizationPanel->getStudioBrowserComponent())
                    b->prepareForPeerReparent();
            }
            if (safeThis->browserWindow)
                safeThis->browserWindow->clearContentComponent();
            safeThis->browserPoppedOut = false;
            if (safeThis->visualizationPanel)
                safeThis->visualizationPanel->setBrowserPoppedOut(false);
        };
    }
    else
    {
        browserWindow->setColour(juce::ResizableWindow::backgroundColourId, AppColours::background);
        browserWindow->setContentNonOwned(browser, false);
    }

    browserWindow->present(1120, 720, this);
    if (!browser->isActivated())
        browser->activateBrowser();
    else
        browser->reattachWebViewsForNewPeer();
}

void MainComponent::browserAnalyzeUrlRequested(const juce::String& url)
{
    analyzeUrlRequested(url);
}

void MainComponent::browserAttachUrlChanged(bool attached, const juce::String& url)
{
    if (promptPanel)
        promptPanel->setActiveBrowserUrl(attached ? url : juce::String());
}

void MainComponent::browserAskAgentRequested(const juce::String& url, const juce::String& note)
{
    if (promptPanel)
        promptPanel->prefillComposerForBrowserReference(url, note);
}

void MainComponent::browserSendToSamplerRequested(const juce::String& url)
{
    if (visualizationPanel && visualizationPanel->sendUrlToSampler(url))
    {
        currentStatus = "Sent URL to Live Sampler -> " + url;
        repaint();
    }
    else
    {
        currentStatus = "Could not open Live Sampler URL input";
        repaint();
    }
}

void MainComponent::handleSandboxMidiHandoff(const juce::File& midiFile)
{
    if (!midiFile.existsAsFile())
        return;

    audioEngine.loadMidiFile(midiFile);
    if (visualizationPanel)
    {
        visualizationPanel->loadMidiFile(midiFile);
        visualizationPanel->showTab(0);
    }
    fileSelected(midiFile);
    currentStatus = "Loaded sandbox MIDI -> " + midiFile.getFileName();
    if (transportBar)
        transportBar->showTransientStatus(currentStatus, AppColours::success);
    repaint();
}

void MainComponent::handleSandboxAudioHandoff(const juce::File& audioFile)
{
    if (!audioFile.existsAsFile() || !visualizationPanel)
        return;

    visualizationPanel->showTab(1);

    // Ensure 16-Pad Deck is visible on Piano Roll
    for (int i = 0; i < visualizationPanel->getNumChildComponents(); ++i)
    {
        if (auto* pr = dynamic_cast<PianoRollComponent*>(visualizationPanel->getChildComponent(i)))
        {
            for (int j = 0; j < pr->getNumChildComponents(); ++j)
            {
                if (auto* btn = dynamic_cast<juce::TextButton*>(pr->getChildComponent(j)))
                {
                    if (btn->getButtonText().equalsIgnoreCase("16 Pads") && !btn->getToggleState())
                    {
                        btn->triggerClick();
                        break;
                    }
                }
            }
            break;
        }
    }

    MpcSampleChopComponent* chopComp = nullptr;
    for (int i = 0; i < visualizationPanel->getNumChildComponents(); ++i)
    {
        if (auto* deck = dynamic_cast<MpcPadDeckComponent*>(visualizationPanel->getChildComponent(i)))
        {
            for (int j = 0; j < deck->getNumChildComponents(); ++j)
            {
                if (auto* btn = dynamic_cast<juce::TextButton*>(deck->getChildComponent(j)))
                {
                    if (btn->getButtonText().equalsIgnoreCase("Chop"))
                    {
                        btn->triggerClick();
                        break;
                    }
                }
            }
            for (int j = 0; j < deck->getNumChildComponents(); ++j)
            {
                if (auto* found = dynamic_cast<MpcSampleChopComponent*>(deck->getChildComponent(j)))
                {
                    chopComp = found;
                    break;
                }
            }
            break;
        }
    }

    if (chopComp == nullptr)
    {
        auto& desktop = juce::Desktop::getInstance();
        for (int i = 0; i < desktop.getNumComponents(); ++i)
        {
            if (auto* win = dynamic_cast<juce::DocumentWindow*>(desktop.getComponent(i)))
            {
                if (auto* found = dynamic_cast<MpcSampleChopComponent*>(win->getContentComponent()))
                {
                    chopComp = found;
                    break;
                }
            }
        }
    }

    if (chopComp != nullptr && chopComp->loadAudioFile(audioFile))
    {
        currentStatus = "Loaded sandbox WAV into Live Sampler -> " + audioFile.getFileName();
        if (transportBar)
            transportBar->showTransientStatus(currentStatus, AppColours::success);
        repaint();
        return;
    }

    fileSelected(audioFile);
}

void MainComponent::controlsApplyGlobalRequested(const juce::var& overrides)
{
    if (!ensureBackendConnected("Apply global controls"))
        return;

    oscBridge->sendControlsSet(overrides);
    currentStatus = "Applied global controls";
    repaint();
}

void MainComponent::controlsClearGlobalRequested(const juce::StringArray& keys)
{
    if (!ensureBackendConnected("Clear global controls"))
        return;

    oscBridge->sendControlsClear(keys);
    currentStatus = "Cleared global controls";
    repaint();
}

bool MainComponent::ensureBackendConnected(const juce::String& actionLabel)
{
    if (oscBridge && oscBridge->isConnected())
        return true;

    const auto now = juce::Time::currentTimeMillis();

    // Always attempt to (re)connect when an action requires the backend.
    // This covers the common case where the server is started externally
    // (e.g. `npm run start:server`) so pythonManager->isRunning() is false.
    constexpr juce::int64 connectAttemptIntervalMs = 1000;
    constexpr juce::int64 connectGracePeriodMs = 2000;
    if (now - lastBackendConnectAttemptMs > connectAttemptIntervalMs)
    {
        lastBackendConnectAttemptMs = now;
        setupOSCConnection();
        repaint();
    }

    const bool pythonRunning = (pythonManager && pythonManager->isRunning());
    if (pythonRunning || (now - lastBackendConnectAttemptMs) < connectGracePeriodMs)
    {
        // Server is likely coming up or reconnecting; avoid spamming a modal warning.
        currentStatus = actionLabel + " (waiting for server connection...)";
        repaint();
        return false;
    }

    // Server isn't running; show a debounced warning.
    if (now - lastBackendNotConnectedWarningMs > 2500)
    {
        lastBackendNotConnectedWarningMs = now;
        juce::AlertWindow::showMessageBoxAsync(
            juce::MessageBoxIconType::WarningIcon,
            "Not Connected",
            "Python backend is not connected.\n\n"
            "Start the server with:\n"
            "npm run start:server\n\n"
            "(or) python -m multimodal_gen.server --verbose"
        );
    }

    currentStatus = "Server Offline";
    repaint();
    return false;
}

void MainComponent::hideBottomPanel()
{
    bottomPanelVisible = false;
    currentBottomTool = 0;
    if (fxChainPanel) fxChainPanel->setVisible(false);
    if (mixerComponent) mixerComponent->setVisible(false);
    if (takeLanePanel) takeLanePanel->setVisible(false);
    syncTakesToggleChipState();
    resized();
}

void MainComponent::applyGenreTheme(const juce::String& genreId)
{
    currentGenre = genreId;
    
    // Guard against being called before components are ready
    // Apply theme to visualization panel
    if (visualizationPanel)
        visualizationPanel->setGenre(genreId);
    
    // Apply genre-specific FX chain preset
    if (fxChainPanel)
        fxChainPanel->loadPreset(genreId);
    
    // Filter instruments by genre
    if (instrumentBrowser)
        instrumentBrowser->setGenreFilter(genreId);
    
    DBG("Applied genre theme: " + genreId);
}

void MainComponent::refreshGenrePacksCatalog()
{
    if (oscBridge && serverConnected)
        oscBridge->sendGenresRequest();

    if (promptPanel)
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        promptPanel->getRsiBridgeClient().listGenrePacks(
            false,
            [safeThis](const AgentBridgeClient::RpcResponse& resp) {
                if (safeThis == nullptr || !resp.ok || !resp.result.isObject())
                    return;
                const auto json = juce::JSON::toString(resp.result, true);
                juce::MessageManager::callAsync([safeThis, json]() {
                    if (safeThis != nullptr && safeThis->genreSelector != nullptr)
                        safeThis->genreSelector->loadFromJSON(json);
                });
            });
    }
}

void MainComponent::handleGenreMixChanged(const GenreMixRecipeSpec& recipe, bool active)
{
    if (!active)
    {
        currentStatus = "Genre mix cleared";
        syncPromptPanelContextForSynthesis();
        if (promptPanel)
            promptPanel->showStatusNotice("Genre Mix", "Cleared - single genre mode");
        repaint();
        return;
    }

    const juce::String mixLabel = recipe.displayName.isNotEmpty() ? recipe.displayName : recipe.baseGenre;
    currentStatus = "Genre mix active: " + mixLabel;
    syncPromptPanelContextForSynthesis();
    if (promptPanel)
    {
        promptPanel->showStatusNotice("Genre Mix", "Composing " + mixLabel + "...");
        juce::Component::SafePointer<MainComponent> safeThis(this);
        promptPanel->requestComposeGenreMix(
            recipe,
            [safeThis, mixLabel](const AgentBridgeClient::RpcResponse& resp) {
                if (safeThis == nullptr)
                    return;
                juce::MessageManager::callAsync([safeThis, mixLabel, resp]() {
                    if (safeThis == nullptr)
                        return;
                    if (resp.ok && resp.result.isObject())
                    {
                        auto name = resp.result.getProperty("display_name", mixLabel).toString();
                        if (name.isEmpty())
                            name = mixLabel;
                        safeThis->currentStatus = "Genre mix ready: " + name;
                        if (safeThis->promptPanel)
                            safeThis->promptPanel->showStatusNotice("Genre Mix", "Ready: " + name);
                    }
                    else if (resp.errorMessage.isNotEmpty())
                    {
                        safeThis->currentStatus = "Genre mix preview offline: " + mixLabel;
                        if (safeThis->promptPanel)
                            safeThis->promptPanel->showStatusNotice("Genre Mix", "Active locally: " + mixLabel);
                    }
                    safeThis->repaint();
                });
            });
    }
    repaint();
}

juce::String MainComponent::findLatestRecordedAudioWavPath() const
{
    auto mixerNode = appState.getProjectState().getMixerNode();
    if (!mixerNode.isValid())
        return {};

    auto projectFile = appState.getCurrentProjectFile();
    auto projectDir = projectFile.existsAsFile() ? projectFile.getParentDirectory() : juce::File();
    const int selectedTrackIdx = visualizationPanel ? visualizationPanel->getSelectedTrackIndex() : -1;

    auto resolveClipWav = [&projectDir](const juce::ValueTree& clipNode) -> juce::String {
        juce::String pathStr = clipNode.getProperty(Project::IDs::path).toString().trim();
        if (pathStr.isEmpty())
            return {};
        if (!juce::File::isAbsolutePath(pathStr) && projectDir.isDirectory())
            pathStr = projectDir.getChildFile(pathStr).getFullPathName();
        juce::File f(pathStr);
        if (f.existsAsFile())
            return f.getFullPathName();
        return {};
    };

    // 1. Prefer the currently selected Audio Track's most recent clip
    if (selectedTrackIdx >= 0)
    {
        auto selTrack = appState.getProjectState().findTrackNode(selectedTrackIdx);
        if (Project::ProjectState::isAudioTrack(selTrack))
        {
            auto clipsNode = selTrack.getChildWithName(Project::IDs::AUDIO_CLIPS);
            if (clipsNode.isValid())
            {
                for (int i = clipsNode.getNumChildren() - 1; i >= 0; --i)
                {
                    auto clipNode = clipsNode.getChild(i);
                    if (clipNode.hasType(Project::IDs::AUDIO_CLIP))
                    {
                        auto resolved = resolveClipWav(clipNode);
                        if (resolved.isNotEmpty())
                            return resolved;
                    }
                }
            }
        }
    }

    // 2. Fallback to the most recent clip on any Audio Track
    for (int t = mixerNode.getNumChildren() - 1; t >= 0; --t)
    {
        auto child = mixerNode.getChild(t);
        if (!Project::ProjectState::isAudioTrack(child))
            continue;
        auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
        if (!clipsNode.isValid())
            continue;
        for (int i = clipsNode.getNumChildren() - 1; i >= 0; --i)
        {
            auto clipNode = clipsNode.getChild(i);
            if (clipNode.hasType(Project::IDs::AUDIO_CLIP))
            {
                auto resolved = resolveClipWav(clipNode);
                if (resolved.isNotEmpty())
                    return resolved;
            }
        }
    }

    return {};
}

void MainComponent::handleOrchestrateVocalOverdubRequested()
{
    if (!promptPanel)
        return;

    VocalOverdubRequestSpec req;
    req.wavPath = findLatestRecordedAudioWavPath();
    req.genreId = currentGenre;
    req.bpm = (double)juce::jlimit(40, 240, appState.getBPM());
    const auto [tsNum, tsDen] = PromptPanel::extractPromptTimeSignature(currentSongPrompt, currentGenre);
    req.timeSigNum = tsNum;
    req.timeSigDen = tsDen;
    req.totalBars = appState.getDurationBars();
    req.dawState = Project::DawToolExecutor::captureDawStateVar(appState);
    req.vocalPocketEnabled = true;

    const bool hasWav = req.wavPath.isNotEmpty();
    currentStatus = hasWav
        ? "Orchestrating vocal overdub from recorded take..."
        : "Orchestrating proactive vocal-ready pocket...";
    promptPanel->showStatusNotice("Vocal Overdub", hasWav ? "Analyzing vocal take..." : "Carving vocal-ready pocket...");
    repaint();

    juce::Component::SafePointer<MainComponent> safeThis(this);
    promptPanel->requestOrchestrateVocalOverdub(
        req,
        [safeThis, hasWav](const AgentBridgeClient::RpcResponse& resp) {
            if (safeThis == nullptr)
                return;
            juce::MessageManager::callAsync([safeThis, hasWav, resp]() {
                if (safeThis == nullptr)
                    return;
                if (!resp.ok || !resp.result.isObject())
                {
                    const auto err = resp.errorMessage.isNotEmpty()
                        ? resp.errorMessage
                        : juce::String("Backend unavailable for vocal overdub orchestration");
                    safeThis->currentStatus = "Vocal overdub failed: " + err;
                    if (safeThis->promptPanel)
                        safeThis->promptPanel->showStatusNotice("Error", err);
                    safeThis->repaint();
                    return;
                }

                std::vector<DawActionSpec> actions;
                if (auto* arr = resp.result.getProperty("daw_actions", {}).getArray())
                {
                    for (const auto& item : *arr)
                        actions.push_back(DawActionSpec::fromVar(item));
                }

                if (!actions.empty())
                {
                    safeThis->agentApplyDawActionsRequested(actions, "Vocal Overdub Orchestration");
                }
                else
                {
                    const auto summary = resp.result.getProperty("summary", {}).toString();
                    safeThis->currentStatus = summary.isNotEmpty()
                        ? summary
                        : (hasWav ? "Vocal overdub analysis complete" : "Vocal-ready pocket prepared");
                }

                if (safeThis->promptPanel)
                {
                    const auto mode = resp.result.getProperty("mode", hasWav ? "recorded_take" : "vocal_ready").toString();
                    safeThis->promptPanel->showStatusNotice(
                        "Vocal Overdub",
                        mode + " | " + juce::String((int)actions.size()) + " DAW actions applied");
                }
                safeThis->repaint();
            });
        });
}

void MainComponent::handleRepairGenerationRequested(const juce::String& diagnosticJson)
{
    if (!promptPanel)
        return;

    VerifierDiagnosticInfo diag;
    if (diagnosticJson.trim().isNotEmpty())
    {
        auto parsed = juce::JSON::parse(diagnosticJson);
        if (parsed.isObject())
            diag = VerifierDiagnosticInfo::fromVar(parsed);
    }

    const juce::String repairPrompt = diag.buildRepairPrompt();
    if (!serverConnected || !oscBridge)
    {
        currentStatus = "Repair prompt prepared (connect backend to dispatch)";
        promptPanel->showStatusNotice("Repair Ready", "Connect backend to run surgical repair");
        repaint();
        return;
    }

    AgentChatRequest req;
    req.generateRequestId();
    req.threadId = promptPanel->getActiveThreadId();
    req.projectId = appState.getCurrentProjectFile().getFileNameWithoutExtension();
    req.providerId = promptPanel->getSelectedProviderId();
    req.agencyMode = promptPanel->getAgencyMode();
    req.mode = "refine";
    req.message = repairPrompt.isNotEmpty() ? repairPrompt : juce::String("Repair failing verifier gates in active arrangement");
    req.activePrompt = currentSongPrompt;
    req.genre = diag.genreId.isNotEmpty() ? diag.genreId : currentGenre;
    req.bpm = appState.getBPM();
    req.key = appState.getKey();
    req.bars = appState.getDurationBars();
    req.vocalPocket = promptPanel->isVocalPocketEnabled();
    req.numTakes = appState.getNumTakes();
    req.stream = true;
    req.sessionContext = promptPanel->getSessionContext();

    currentStatus = "Dispatching 1-click verifier repair...";
    promptPanel->showStatusNotice("Repair", "Sending surgical repair turn...");
    agentChatRequested(req);
    repaint();
}

void MainComponent::setPlaybackMixMode(bool preferLiveMix,
                                       const juce::String& statusOverride,
                                       bool allowSafetyRamp)
{
    audioEngine.setPreferLiveTracksMix(preferLiveMix);
    appState.getProjectState().setPreferLiveMix(preferLiveMix);

    const bool canToggle = audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded();
    syncPlaybackModeAndSafetyRamp(allowSafetyRamp);

    if (statusOverride.isNotEmpty())
    {
        currentStatus = statusOverride;
    }
    else if (canToggle)
    {
        const bool isMasterWav = audioEngine.isUsingAudioFilePlayback();
        currentStatus = isMasterWav
            ? "Master WAV reference active (MIDI track faders & Aux sends bypassed; click Live Mix or move a fader to mix live)"
            : "Live Mix active (per-track Vol / Pan / M / S / Aux sends enabled; click Master WAV to A/B)";
    }

    repaint();
}

void MainComponent::syncPlaybackModeAndSafetyRamp(bool allowSafetyRamp)
{
    const bool isMasterWav = audioEngine.isUsingAudioFilePlayback();
    const bool canToggle = audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded();
    const bool stateChanged = !playbackModeSyncedOnce
        || (isMasterWav != lastMasterWavPlaybackMode)
        || (canToggle != lastSyncedCanToggle);

    if (visualizationPanel
        && (stateChanged || visualizationPanel->isMasterWavPlaybackMode() != isMasterWav))
    {
        visualizationPanel->setMasterWavPlaybackMode(isMasterWav);
    }
    if (mixerComponent
        && (stateChanged || mixerComponent->isMasterWavPlaybackMode() != isMasterWav))
    {
        mixerComponent->setMasterWavPlaybackMode(isMasterWav, canToggle);
    }

    const bool modeChanged = (isMasterWav != lastMasterWavPlaybackMode);
    const bool switchedLiveToMaster = (playbackModeSyncedOnce && !lastMasterWavPlaybackMode && isMasterWav);
    lastMasterWavPlaybackMode = isMasterWav;
    lastSyncedCanToggle = canToggle;
    playbackModeSyncedOnce = true;

    if (modeChanged)
    {
        if (switchedLiveToMaster && allowSafetyRamp && !suppressMasterWavSafetyRamp
            && audioEngine.isPlaying()
            && audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded())
        {
            startMasterWavSafetyRamp();
        }
        else if (!isMasterWav && masterWavSafetyRampActive)
        {
            audioEngine.setMasterGain(masterWavSafetyRampTargetGain);
            masterWavSafetyRampActive = false;
        }
    }
}

void MainComponent::startMasterWavSafetyRamp()
{
    if (!audioEngine.isPlaying())
        return;

    const float targetGain = masterWavSafetyRampActive
        ? masterWavSafetyRampTargetGain
        : audioEngine.getMasterGain();
    if (targetGain <= 0.08f)
        return;

    // Estimate Live Mix fader average so Master WAV fades in gently without a headphone volume spike.
    float avgTrackVol = 0.0f;
    int activeTracks = 0;
    auto mixerNode = appState.getProjectState().getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(child))
            {
                const bool muted = (bool)child.getProperty(Project::IDs::mute, false);
                avgTrackVol += muted ? 0.0f : (float)(double)child.getProperty(Project::IDs::volume, 0.8f);
                ++activeTracks;
            }
        }
    }
    const float liveFactor = (activeTracks > 0)
        ? juce::jlimit(0.18f, 0.45f, (avgTrackVol / (float)activeTracks) * 0.55f)
        : 0.25f;

    masterWavSafetyRampTargetGain = targetGain;
    masterWavSafetyRampStartGain = targetGain * liveFactor;
    masterWavSafetyRampLastGain = masterWavSafetyRampStartGain;
    masterWavSafetyRampStartMs = juce::Time::currentTimeMillis();
    masterWavSafetyRampActive = true;
    audioEngine.setMasterGain(masterWavSafetyRampStartGain);
}

void MainComponent::tickMasterWavSafetyRamp()
{
    if (!masterWavSafetyRampActive)
        return;

    // Respect immediate manual Master Volume adjustments during ramp.
    if (std::abs(audioEngine.getMasterGain() - masterWavSafetyRampLastGain) > 0.03f)
    {
        masterWavSafetyRampActive = false;
        return;
    }

    constexpr double kRampDurationMs = 400.0;
    const double elapsedMs = (double)(juce::Time::currentTimeMillis() - masterWavSafetyRampStartMs);
    const double t = juce::jlimit(0.0, 1.0, elapsedMs / kRampDurationMs);
    const double eased = t * t * (3.0 - 2.0 * t);
    const float nextGain = masterWavSafetyRampStartGain
        + (float)eased * (masterWavSafetyRampTargetGain - masterWavSafetyRampStartGain);
    masterWavSafetyRampLastGain = nextGain;
    audioEngine.setMasterGain(nextGain);

    if (t >= 1.0)
    {
        audioEngine.setMasterGain(masterWavSafetyRampTargetGain);
        masterWavSafetyRampActive = false;
    }
}

void MainComponent::syncPromptPanelContextForSynthesis()
{
    if (!promptPanel)
        return;

    juce::String genreDisplay = currentGenre;
    juce::String activeMixLabel;
    if (genreSelector)
    {
        const auto selectedDisplay = genreSelector->getSelectedGenreDisplayName().trim();
        if (selectedDisplay.isNotEmpty())
            genreDisplay = selectedDisplay;
        activeMixLabel = genreSelector->getActiveMixSummaryLabel().trim();
    }
    promptPanel->setActiveGenreAndBpmForPromptSynthesis(genreDisplay, activeMixLabel, appState.getBPM());
}

void MainComponent::persistDurationPresetToProjectState()
{
    if (!promptPanel)
        return;

    auto& root = appState.getProjectState().getState();
    auto genNode = root.getChildWithName(Project::IDs::GENERATION);
    if (!genNode.isValid())
    {
        genNode = juce::ValueTree(Project::IDs::GENERATION);
        root.addChild(genNode, -1, nullptr);
    }

    const int presetId = promptPanel->getSelectedDurationPresetId();
    genNode.setProperty(juce::Identifier("durationPreset"), presetId, nullptr);
    genNode.setProperty(Project::IDs::bars, appState.getDurationBars(), nullptr);
    genNode.setProperty(Project::IDs::durationSeconds, promptPanel->getLastResolvedDurationSeconds(), nullptr);
}

void MainComponent::restoreDurationPresetFromProjectState()
{
    if (!promptPanel)
        return;

    auto genNode = appState.getProjectState().getState().getChildWithName(Project::IDs::GENERATION);
    if (!genNode.isValid())
        return;

    const juce::Identifier kDurationPresetId("durationPreset");
    if (genNode.hasProperty(kDurationPresetId))
    {
        const int savedPreset = (int)genNode.getProperty(kDurationPresetId, PromptPanel::kDurationAutoId);
        if (savedPreset > 0)
            promptPanel->setSelectedDurationPreset(savedPreset, false);
    }
    else if (genNode.hasProperty(Project::IDs::bars))
    {
        const int savedBars = juce::jlimit(4, 256, (int)genNode.getProperty(Project::IDs::bars, 8));
        appState.setDurationBars(savedBars);
        if (savedBars == 8 || savedBars == 16 || savedBars == 32 || savedBars == 64)
            promptPanel->setSelectedDurationPreset(savedBars, false);
    }
}

std::vector<CritiqueSectionSpec> MainComponent::extractSongSectionsForCritique(const GenerationResult* result) const
{
    std::vector<CritiqueSectionSpec> out;

    double totalSec = 0.0;
    if (result != nullptr && result->duration > 0.5f)
        totalSec = (double)result->duration;
    if (totalSec <= 0.5)
        totalSec = audioEngine.getMidiPlayer().getTotalDuration();
    if (totalSec <= 0.5)
        totalSec = audioEngine.getTotalDuration();

    double bpm = audioEngine.getMidiPlayer().getBPM();
    if (bpm < 30.0)
        bpm = (double)juce::jlimit(40, 240, appState.getBPM());

    int totalBars = appState.getDurationBars();
    if (totalSec > 0.5 && bpm >= 30.0)
        totalBars = juce::jmax(4, (int)std::round(totalSec / ((60.0 / bpm) * 4.0)));
    totalBars = juce::jlimit(4, 256, totalBars);

    // 0. Prefer structured /complete sections array directly when provided by backend (Slice 7.5)
    if (result != nullptr && !result->sectionSpecs.empty())
        return result->sectionSpecs;

    // 1. Try reading exact section bar ranges from sibling render report JSON
    const juce::String midiPath = (result != nullptr && result->midiPath.isNotEmpty())
        ? result->midiPath
        : currentSongMidiPath;
    if (midiPath.isNotEmpty())
    {
        juce::File midiFile(midiPath);
        auto parseSectionsArray = [&out](const juce::var& arrVar) {
            if (!arrVar.isArray())
                return;
            int cursorBar = 1;
            for (const auto& item : *arrVar.getArray())
            {
                if (auto* obj = item.getDynamicObject())
                {
                    CritiqueSectionSpec spec;
                    spec.name = obj->getProperty("name").toString().trim();
                    spec.sectionType = obj->getProperty("section_type").toString().trim();
                    if (spec.sectionType.isEmpty())
                        spec.sectionType = obj->getProperty("type").toString().trim();
                    if (spec.name.isEmpty())
                        spec.name = spec.sectionType.isNotEmpty() ? spec.sectionType : ("Section " + juce::String((int)out.size() + 1));

                    const int bars = obj->hasProperty("bars") ? juce::jmax(1, (int)obj->getProperty("bars")) : 0;
                    if (obj->hasProperty("start_bar") && obj->hasProperty("end_bar"))
                    {
                        int s = (int)obj->getProperty("start_bar");
                        int e = (int)obj->getProperty("end_bar");
                        if (s <= 0)
                        {
                            spec.startBar = s + 1;
                            spec.endBar = juce::jmax(spec.startBar, e);
                        }
                        else
                        {
                            spec.startBar = s;
                            spec.endBar = juce::jmax(spec.startBar, e);
                        }
                        cursorBar = spec.endBar + 1;
                    }
                    else
                    {
                        const int span = (bars > 0) ? bars : 4;
                        spec.startBar = cursorBar;
                        spec.endBar = cursorBar + span - 1;
                        cursorBar = spec.endBar + 1;
                    }
                    out.push_back(spec);
                }
            }
        };

        if (midiFile.existsAsFile())
        {
            auto reportFile = midiFile.getParentDirectory().getChildFile(
                midiFile.getFileNameWithoutExtension() + "_render_report.json");
            if (reportFile.existsAsFile())
            {
                auto parsed = juce::JSON::parse(reportFile);
                if (auto* obj = parsed.getDynamicObject())
                {
                    parseSectionsArray(obj->getProperty("sections"));
                    if (out.empty())
                    {
                        if (auto plan = obj->getProperty("score_plan"); auto* planObj = plan.getDynamicObject())
                            parseSectionsArray(planObj->getProperty("sections"));
                    }
                }
            }

            // Also inspect project_metadata.json when render report lacks sections
            if (out.empty())
            {
                if (auto metaEntry = findMetadataEntryForMidi(midiFile); auto* metaObj = metaEntry.getDynamicObject())
                {
                    parseSectionsArray(metaObj->getProperty("sections"));
                    if (out.empty())
                    {
                        if (auto outputs = metaObj->getProperty("outputs"); auto* outObj = outputs.getDynamicObject())
                            parseSectionsArray(outObj->getProperty("sections"));
                    }
                    if (out.empty())
                    {
                        if (auto plan = metaObj->getProperty("score_plan"); auto* planObj = plan.getDynamicObject())
                            parseSectionsArray(planObj->getProperty("sections"));
                    }
                }
            }
        }
    }

    if (!out.empty())
        return out;

    // 2. Fall back to GenerationResult::sections names (preserving Bridge, Pre-Chorus, Solo, Outro)
    juce::StringArray names;
    if (result != nullptr && !result->sections.isEmpty())
    {
        std::map<juce::String, int> seenCounts;
        for (const auto& rawName : result->sections)
        {
            auto trimmed = rawName.trim();
            if (trimmed.isEmpty())
                continue;
            const auto key = trimmed.toLowerCase();
            const int countSoFar = ++seenCounts[key];
            if (countSoFar > 1 && !trimmed.containsAnyOf("0123456789"))
                trimmed = trimmed + " " + juce::String(countSoFar);
            names.add(trimmed);
        }
    }
    if (names.isEmpty())
    {
        if (totalBars <= 16)
            names = { "Intro", "Verse 1", "Chorus 1", "Bridge", "Outro" };
        else if (totalBars < 48)
            names = { "Intro", "Verse 1", "Chorus 1", "Verse 2", "Bridge", "Chorus 2", "Outro" };
        else
            names = { "Intro", "Verse 1", "Pre-Chorus", "Chorus 1", "Verse 2", "Chorus 2", "Bridge", "Solo", "Final Chorus", "Outro" };
    }

    const int count = juce::jmax(1, names.size());
    int barCursor = 1;
    for (int i = 0; i < count; ++i)
    {
        const int remainingBars = juce::jmax(1, totalBars - barCursor + 1);
        const int remainingSections = count - i;
        const int span = (i == count - 1)
            ? remainingBars
            : juce::jmax(1, remainingBars / remainingSections);

        CritiqueSectionSpec spec;
        spec.name = names[i].trim();
        if (spec.name.isEmpty())
            spec.name = "Section " + juce::String(i + 1);
        spec.sectionType = spec.name.toLowerCase().replaceCharacter(' ', '_');
        spec.startBar = barCursor;
        spec.endBar = juce::jmax(barCursor, barCursor + span - 1);
        out.push_back(spec);
        barCursor = spec.endBar + 1;
    }

    return out;
}

void MainComponent::handleSaveProducerCritique(const ProducerFeedbackPayload& payload)
{
    if (!promptPanel)
        return;

    ProducerFeedbackPayload enriched = payload;
    if (enriched.genreId.trim().isEmpty())
        enriched.genreId = currentSongGenre.isNotEmpty() ? currentSongGenre : currentGenre;
    if (enriched.sessionId.trim().isEmpty())
    {
        auto projName = appState.getCurrentProjectFile().getFileNameWithoutExtension().trim();
        enriched.sessionId = projName.isNotEmpty() ? projName : promptPanel->getActiveThreadId();
    }
    if (enriched.signalType.trim().isEmpty())
        enriched.signalType = (enriched.binaryLabel < 0) ? "undone" : "manual_edit";

    juce::String targetDesc = enriched.highlightedSections.isEmpty()
        ? juce::String("song")
        : enriched.highlightedSections.joinIntoString(", ");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    promptPanel->getRsiBridgeClient().recordRsiFeedback(
        enriched,
        [safeThis, targetDesc](const AgentBridgeClient::RpcResponse& resp) {
            if (safeThis == nullptr)
                return;
            juce::MessageManager::callAsync([safeThis, targetDesc, resp]() {
                if (safeThis == nullptr)
                    return;
                if (resp.ok)
                {
                    safeThis->currentStatus = "Saved critique for " + targetDesc;
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::success);
                    if (safeThis->promptPanel)
                        safeThis->promptPanel->showStatusNotice("Critique", safeThis->currentStatus);
                }
                else
                {
                    const auto err = resp.errorMessage.isNotEmpty()
                        ? resp.errorMessage
                        : juce::String("Backend unavailable for critique persistence");
                    safeThis->currentStatus = "Critique save failed: " + err;
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::error);
                    if (safeThis->promptPanel)
                        safeThis->promptPanel->showStatusNotice("Critique Error", err);
                }
                safeThis->repaint();
            });
        });
}

void MainComponent::handleRepairHighlightedRequested(const ProducerFeedbackPayload& payload)
{
    if (!promptPanel)
        return;

    ProducerFeedbackPayload enriched = payload;
    if (enriched.genreId.trim().isEmpty())
        enriched.genreId = currentSongGenre.isNotEmpty() ? currentSongGenre : currentGenre;
    if (enriched.sessionId.trim().isEmpty())
    {
        auto projName = appState.getCurrentProjectFile().getFileNameWithoutExtension().trim();
        enriched.sessionId = projName.isNotEmpty() ? projName : promptPanel->getActiveThreadId();
    }

    // Resolve immediate 0-based [initStartBar, initEndBar) so track-only critiques (e.g. Lead without section chip)
    // and section-only critiques (e.g. Bridge across all tracks) ALWAYS have a valid regeneration target.
    int initStartBar = (std::numeric_limits<int>::max)();
    int initEndBar = -1;
    for (const auto& range : enriched.highlightedBarRanges)
    {
        const int sb0 = juce::jmax(0, range.first - 1);
        const int eb0 = juce::jmax(sb0 + 1, range.second);
        initStartBar = juce::jmin(initStartBar, sb0);
        initEndBar = juce::jmax(initEndBar, eb0);
    }
    if (initStartBar >= initEndBar)
    {
        if (visualizationPanel != nullptr && visualizationPanel->hasCustomSelectionRange())
        {
            initStartBar = juce::jmax(0, visualizationPanel->getSelectionStartBar());
            initEndBar = juce::jmax(initStartBar + 1, visualizationPanel->getSelectionEndBar());
        }
        else
        {
            const int fallbackBars = juce::jmax(4,
                visualizationPanel != nullptr
                    ? visualizationPanel->getEstimatedSongBars()
                    : appState.getDurationBars());
            initStartBar = 0;
            initEndBar = fallbackBars;
        }
        enriched.highlightedBarRanges.emplace_back(initStartBar + 1, initEndBar);
    }

    const juce::String sectionLabel = enriched.highlightedSections.isEmpty()
        ? juce::String("selected range")
        : enriched.highlightedSections.joinIntoString(", ");
    const juce::String tracksBracket = enriched.highlightedTracks.isEmpty()
        ? juce::String(" [All Tracks]")
        : (" [" + enriched.highlightedTracks.joinIntoString(", ") + "]");
    const juce::String startMsg = "Regenerating " + sectionLabel
        + " (bars " + juce::String(initStartBar + 1) + "-" + juce::String(initEndBar) + ")"
        + tracksBracket + " with your critique...";

    currentStatus = startMsg;
    if (transportBar)
        transportBar->showTransientStatus(startMsg, AppColours::primary);
    promptPanel->appendRegenerationNoticeCard("Targeted Section Repair", startMsg, false);
    if (visualizationPanel)
        visualizationPanel->setRegeneratingHighlight(initStartBar, initEndBar, enriched.highlightedTracks, true);
    repaint();

    juce::Component::SafePointer<MainComponent> safeThis(this);
    promptPanel->getRsiBridgeClient().repairHighlightedSections(
        enriched,
        {},
        currentSongMidiPath,
        promptPanel->getSelectedProviderId(),
        [safeThis, enriched, initStartBar, initEndBar](const AgentBridgeClient::RpcResponse& resp) {
            if (safeThis == nullptr)
                return;
            juce::MessageManager::callAsync([safeThis, enriched, initStartBar, initEndBar, resp]() {
                if (safeThis == nullptr)
                    return;

                const bool oscReady = (safeThis->oscBridge != nullptr)
                    && (safeThis->serverConnected || safeThis->oscBridge->isConnected());

                if (resp.ok && resp.result.isObject())
                {
                    std::vector<DawActionSpec> actions;
                    if (auto* arr = resp.result.getProperty("daw_actions", {}).getArray())
                    {
                        for (const auto& item : *arr)
                            actions.push_back(DawActionSpec::fromVar(item));
                    }

                    if (!actions.empty())
                        safeThis->agentApplyDawActionsRequested(actions, "Repair Highlighted Sections");

                    // Resolve target bar range (0-based [startBar, endBar)) and tracks in priority order:
                    // 1. regeneration_targets (0-based [start_bar, end_bar))
                    // 2. repaired_bar_ranges (1-based inclusive)
                    // 3. user's highlightedBarRanges / resolved fallback [initStartBar, initEndBar)
                    int minStartBar = (std::numeric_limits<int>::max)();
                    int maxEndBar = -1;
                    juce::StringArray mergedTracks;
                    if (auto* targets = resp.result.getProperty("regeneration_targets", {}).getArray())
                    {
                        for (const auto& tItem : *targets)
                        {
                            if (auto* tObj = tItem.getDynamicObject())
                            {
                                const int sb = tObj->hasProperty("start_bar")
                                    ? juce::jmax(0, (int)tObj->getProperty("start_bar"))
                                    : 0;
                                const int eb = tObj->hasProperty("end_bar")
                                    ? juce::jmax(sb, (int)tObj->getProperty("end_bar"))
                                    : sb;
                                if (eb > sb)
                                {
                                    minStartBar = juce::jmin(minStartBar, sb);
                                    maxEndBar = juce::jmax(maxEndBar, eb);
                                }
                                if (auto* trArr = tObj->getProperty("target_tracks").getArray())
                                {
                                    for (const auto& tr : *trArr)
                                        mergedTracks.addIfNotAlreadyThere(tr.toString());
                                }
                            }
                        }
                    }

                    if (minStartBar >= maxEndBar)
                    {
                        if (auto* repRanges = resp.result.getProperty("repaired_bar_ranges", {}).getArray())
                        {
                            for (const auto& rItem : *repRanges)
                            {
                                if (auto* pairArr = rItem.getArray(); pairArr != nullptr && pairArr->size() >= 2)
                                {
                                    const int sb0 = juce::jmax(0, (int)(*pairArr)[0] - 1);
                                    const int eb0 = juce::jmax(sb0 + 1, (int)(*pairArr)[1]);
                                    minStartBar = juce::jmin(minStartBar, sb0);
                                    maxEndBar = juce::jmax(maxEndBar, eb0);
                                }
                            }
                        }
                        if (auto* repTracks = resp.result.getProperty("repaired_tracks", {}).getArray())
                        {
                            for (const auto& tr : *repTracks)
                                mergedTracks.addIfNotAlreadyThere(tr.toString());
                        }
                    }

                    if (minStartBar >= maxEndBar)
                    {
                        minStartBar = initStartBar;
                        maxEndBar = initEndBar;
                    }
                    if (mergedTracks.isEmpty() && !enriched.highlightedTracks.isEmpty())
                        mergedTracks = enriched.highlightedTracks;

                    // Combine user's Markdown opinion with any applied_changes notes for the regenerate prompt
                    juce::StringArray critiqueParts;
                    if (enriched.opinionMarkdown.trim().isNotEmpty())
                        critiqueParts.add(enriched.opinionMarkdown.trim());
                    if (auto* changes = resp.result.getProperty("applied_changes", {}).getArray())
                    {
                        for (const auto& ch : *changes)
                        {
                            const auto cText = ch.toString().trim();
                            if (cText.isNotEmpty() && critiqueParts.size() < 4)
                                critiqueParts.add(cText);
                        }
                    }
                    const juce::String critiquePrompt = critiqueParts.joinIntoString("; ");

                    if (oscReady && minStartBar < maxEndBar)
                    {
                        safeThis->dispatchTargetedSectionRegenerate(
                            minStartBar, maxEndBar, mergedTracks, critiquePrompt, enriched.highlightedSections);
                        return;
                    }

                    if (safeThis->visualizationPanel)
                        safeThis->visualizationPanel->clearRegeneratingHighlight();
                    auto summary = resp.result.getProperty("summary", {}).toString().trim();
                    if (summary.isEmpty())
                        summary = "Saved critique & applied " + juce::String((int)actions.size()) + " repair actions (connect backend to regenerate audio)";
                    safeThis->currentStatus = summary;
                    if (safeThis->transportBar)
                        safeThis->transportBar->showTransientStatus(summary, AppColours::warning);
                    if (safeThis->promptPanel)
                        safeThis->promptPanel->showStatusNotice("Repair", summary);
                    safeThis->repaint();
                    return;
                }

                // Guaranteed fallback: even if JSON-RPC repair endpoint fails/times out,
                // ALWAYS dispatch targeted OSC /regenerate when OSC is connected!
                if (oscReady && initStartBar < initEndBar)
                {
                    safeThis->dispatchTargetedSectionRegenerate(
                        initStartBar, initEndBar, enriched.highlightedTracks, enriched.opinionMarkdown, enriched.highlightedSections);
                    return;
                }

                if (safeThis->visualizationPanel)
                    safeThis->visualizationPanel->clearRegeneratingHighlight();
                const auto err = resp.errorMessage.isNotEmpty()
                    ? resp.errorMessage
                    : juce::String("Backend disconnected - connect backend to run targeted regeneration");
                safeThis->currentStatus = "Highlighted repair failed: " + err;
                if (safeThis->transportBar)
                    safeThis->transportBar->showTransientStatus(safeThis->currentStatus, AppColours::error);
                if (safeThis->promptPanel)
                    safeThis->promptPanel->appendRegenerationNoticeCard("Repair Unavailable", err, false);
                safeThis->repaint();
            });
        });
}

void MainComponent::applyAnalysisResult(const AnalyzeResult& result)
{
    // Apply BPM if confidence is above threshold (0.5)
    if (result.bpm > 0.0f && result.bpmConfidence >= 0.5f)
    {
        const int bpm = juce::jlimit(40, 240, static_cast<int>(result.bpm + 0.5f));  // Round to nearest int
        appState.setBPM(bpm);
        applyRuntimeBpmChange(bpm, false);

        DBG("Applied BPM from analysis: " << bpm);
    }
    
    // Apply key if confidence is above threshold
    if (result.key.isNotEmpty() && result.keyConfidence >= 0.5f)
    {
        juce::String fullKey = result.key;
        if (result.mode.isNotEmpty())
            fullKey += " " + result.mode;
        
        appState.setKey(fullKey);
        DBG("Applied key from analysis: " << fullKey);
    }
    
    // Apply estimated genre if confidence is high enough and genre selector is available
    if (result.estimatedGenre.isNotEmpty() && result.genreConfidence >= 0.6f && genreSelector)
    {
        // Map common genre names to our genre IDs
        juce::String genreId = result.estimatedGenre.toLowerCase().replace(" ", "_");
        
        // Attempt to set the genre - GenreSelector will validate
        genreSelector->setSelectedGenre(genreId);
        DBG("Applied genre from analysis: " << genreId);
    }
    
    // Apply prompt hints to prompt panel and log an analysis card in the Agent chat thread
    if (promptPanel)
    {
        if (result.promptHints.isNotEmpty())
        {
            promptPanel->appendToPrompt(result.promptHints);
            DBG("Applied prompt hints: " << result.promptHints);
        }
        promptPanel->appendReferenceAnalysisCard(buildAnalyzeSummary(result), result.promptHints);
    }
    
    // Persist analysis in ProjectState for save/load
    auto projectState = appState.getProjectState().getState();
    auto analysisNode = projectState.getOrCreateChildWithName("LastAnalysis", nullptr);
    analysisNode.setProperty("bpm", result.bpm, nullptr);
    analysisNode.setProperty("bpmConfidence", result.bpmConfidence, nullptr);
    analysisNode.setProperty("key", result.key, nullptr);
    analysisNode.setProperty("mode", result.mode, nullptr);
    analysisNode.setProperty("keyConfidence", result.keyConfidence, nullptr);
    analysisNode.setProperty("estimatedGenre", result.estimatedGenre, nullptr);
    analysisNode.setProperty("genreConfidence", result.genreConfidence, nullptr);
    analysisNode.setProperty("promptHints", result.promptHints, nullptr);
    
    currentStatus = "Analysis applied";
    repaint();
}

void MainComponent::scanLocalExpansions()
{
    localExpansionsInitialized = true;

    auto& catalog = audioEngine.getInstrumentCatalog();
    catalog.loadFromDisk();

    // Fast startup VST3 cache load (<5ms, zero blocking folder scan):
    // upsert any previously scanned VST3 instruments into catalog & UI dropdowns.
    audioEngine.getPluginHostManager().loadKnownPluginsFromDisk();
    syncVst3PluginsToCatalogAndUi(false);

    // Fast startup path: when catalog.v1 already has registered sources on disk,
    // only refresh roots whose mtime or file count changed (<5ms on unchanged packs)
    // and populate dropdowns immediately without blocking startup on a full rescan.
    if (!catalog.getSources().empty())
    {
        const int refreshed = catalog.refreshChangedSourcesOnly();
        if (refreshed > 0)
            catalog.saveToDisk();

        syncInstrumentDropdownsFromCatalog();

        // Populate ExpansionInstrumentLoader asynchronously for any registered XPM packs
        // without blocking UI startup.
        juce::Array<juce::File> sourceDirs;
        for (const auto& src : catalog.getSources())
        {
            juce::File rootDir(src.rootPath);
            if (rootDir.isDirectory())
                sourceDirs.addIfNotAlreadyThere(rootDir);
        }
        if (!sourceDirs.isEmpty() && audioEngine.getExpansionLoader().getTotalInstrumentCount() == 0)
        {
            juce::Component::SafePointer<MainComponent> safeThis(this);
            juce::Thread::launch([safeThis, sourceDirs]() {
                if (safeThis == nullptr)
                    return;
                for (const auto& dir : sourceDirs)
                    safeThis->audioEngine.scanExpansions(dir);
                juce::MessageManager::callAsync([safeThis]() {
                    if (safeThis != nullptr)
                        safeThis->syncInstrumentDropdownsFromCatalog();
                });
            });
        }
        return;
    }

    // Determine expansions directory relative to the executable
    auto appDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    
    DBG("MainComponent::scanLocalExpansions - Starting initial expansion scan");
    
    // Try local repo, persisted user folders, and sibling expansion directories
    juce::Array<juce::File> possibleExpansionDirs;
    auto savedFolders = juce::StringArray::fromTokens(appState.getLastInstrumentPath(), ";", "");
    for (const auto& saved : savedFolders)
    {
        juce::File dir(saved.trim());
        if (dir.isDirectory())
            possibleExpansionDirs.addIfNotAlreadyThere(dir);
    }

    possibleExpansionDirs.addIfNotAlreadyThere(
        appDir.getParentDirectory()  // MultimodalMusicGen_artefacts
              .getParentDirectory()  // build
              .getParentDirectory()  // juce
              .getParentDirectory()  // apollo
              .getChildFile("expansions"));
    possibleExpansionDirs.addIfNotAlreadyThere(
        appDir.getParentDirectory()
              .getParentDirectory()
              .getParentDirectory()
              .getParentDirectory()
              .getParentDirectory()
              .getChildFile("expansions"));
    possibleExpansionDirs.addIfNotAlreadyThere(juce::File("C:/dev/MUSE-ai/expansions"));
    possibleExpansionDirs.addIfNotAlreadyThere(juce::File("C:/dev/AI Music Generator/expansions"));
    
    for (auto& dir : possibleExpansionDirs)
    {
        if (dir.isDirectory())
        {
            DBG("  Found expansions directory: " << dir.getFullPathName());
            int count = audioEngine.scanExpansions(dir);
            DBG("  Scanned " << count << " expansions");

            catalog.importSourceFolder(dir, false);
            catalog.saveToDisk();
            
            // Get total instrument count
            int totalInstruments = 0;
            auto instrumentsByCategory = audioEngine.getInstrumentsByCategory();
            for (const auto& [cat, instruments] : instrumentsByCategory)
            {
                DBG("    Category '" << cat << "': " << instruments.size() << " instruments");
                totalInstruments += (int)instruments.size();
            }
            
            DBG("  Total instruments loaded: " << totalInstruments);
            
            if (totalInstruments > 0)
            {
                currentStatus = "Loaded " + juce::String(totalInstruments) + " expansion instruments";
            }
            break;  // Stop after finding first valid directory
        }
    }

    syncInstrumentDropdownsFromCatalog();
}

void MainComponent::syncInstrumentDropdownsFromCatalog()
{
    auto& catalog = audioEngine.getInstrumentCatalog();

    std::vector<UI::InstrumentMenuItem> catalogMenuItems;
    const auto& allItems = catalog.getAllItems();
    catalogMenuItems.reserve(allItems.size());
    for (const auto& item : allItems)
    {
        UI::InstrumentMenuItem menuItem;
        menuItem.id = item.id;
        menuItem.name = item.displayName;
        menuItem.category = item.family;
        menuItem.collection = item.packName;
        catalogMenuItems.push_back(std::move(menuItem));
    }

    if (visualizationPanel)
    {
        auto instrumentsByCategory = audioEngine.getInstrumentsByCategory();
        if (!instrumentsByCategory.empty())
            visualizationPanel->setAvailableInstruments(instrumentsByCategory);
        visualizationPanel->setAdditionalInstrumentMenuItems(catalogMenuItems);

        std::vector<std::pair<juce::String, juce::String>> installedVst3;
        const auto vst3Items = catalog.getVst3Instruments();
        installedVst3.reserve(vst3Items.size());
        for (const auto& item : vst3Items)
            installedVst3.emplace_back(item.id, item.displayName);
        visualizationPanel->setInstalledVst3Plugins(installedVst3);
    }

    if (expansionBrowser)
        expansionBrowser->refreshFromCatalog();
}

void MainComponent::applyCatalogRoleRoutingForMidiTracks(const juce::String& genreHint)
{
    auto mixerNode = appState.getProjectState().getMixerNode();
    if (!mixerNode.isValid())
        return;

    const juce::String effectiveGenre = genreHint.trim().isNotEmpty()
        ? genreHint.trim()
        : (currentSongGenre.trim().isNotEmpty() ? currentSongGenre.trim() : currentGenre.trim());
    const juce::String genreLower = effectiveGenre.toLowerCase();
    const bool isGFunkLikeGenre = genreLower.contains("g_funk")
        || genreLower.contains("gfunk")
        || genreLower.contains("west_coast")
        || genreLower.contains("funk");

    const auto& catalog = audioEngine.getInstrumentCatalog();
    juce::ScopedValueSetter<bool> guard(applyingGeneratedInstruments, true);

    for (auto child : mixerNode)
    {
        if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
            continue;

        const int trackIndex = (int)child.getProperty(Project::IDs::index, 0);
        const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
        if (audioTrackIndex < 0)
            continue;

        const juce::String existingId = child.getProperty(Project::IDs::instrumentId).toString().trim();
        const bool isDefaultOrGm = existingId.isEmpty()
            || existingId.equalsIgnoreCase("default_sine")
            || isGeneratedMidiProgramInstrumentId(existingId);

        // Respect any explicit analog:*, mpc_pads, sample:*, expansion, SFZ, or SF2 selection
        if (!isDefaultOrGm)
            continue;

        juce::String roleQuery = child.getProperty(Project::IDs::name).toString().trim();
        const juce::String midiInstName = child.getProperty(Project::IDs::midiInstrumentName).toString().trim();
        if (roleQuery.isEmpty() || roleQuery.startsWithIgnoreCase("Track "))
            roleQuery = midiInstName;
        if (roleQuery.isEmpty())
            continue;

        const int midiChannel = child.hasProperty(Project::IDs::midiChannel)
            ? (int)child.getProperty(Project::IDs::midiChannel)
            : audioTrackIndex;
        int midiProgram = child.hasProperty(Project::IDs::midiProgram)
            ? (int)child.getProperty(Project::IDs::midiProgram)
            : -1;
        if (midiProgram < 0)
            midiProgram = audioEngine.getMidiPlayer().getInitialChannelProgram(midiChannel);

        const juce::String resolvedId = catalog.resolveDefaultForRole(roleQuery, effectiveGenre, true);
        if (resolvedId.isEmpty())
            continue;

        const auto* catItem = catalog.findById(resolvedId);
        bool shouldApply = false;

        if (catItem != nullptr && catItem->pinnedRole.isNotEmpty())
        {
            // Priority 1: User-pinned favorite for this role always wins
            shouldApply = true;
        }
        else if (mmg::ApolloAnalogSynth::isApolloAnalogId(resolvedId))
        {
            // Priority 2: Route Synth Lead, Synth Bass, Pad, and Synth Brass to Apollo Analog.
            // Leave Drums, Clavinet, Rhodes, Piano, Guitar, and Acoustic instruments on GM SF2
            // unless user-pinned above.
            if (audioEngine.isDefaultGmSoundFontAvailableOrLoading()
                && mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(
                    midiProgram, midiChannel, roleQuery, effectiveGenre, resolvedId))
            {
                shouldApply = false;
            }
            else if (midiChannel != 9)
            {
                const bool isTargetAnalogSynthPreset =
                    resolvedId.equalsIgnoreCase("analog:gfunk_whine_lead")
                    || resolvedId.equalsIgnoreCase("analog:talkbox_lead")
                    || resolvedId.equalsIgnoreCase("analog:classic_saw_lead")
                    || resolvedId.equalsIgnoreCase("analog:moog_sub_bass")
                    || resolvedId.equalsIgnoreCase("analog:warm_analog_pad")
                    || resolvedId.equalsIgnoreCase("analog:poly_synth_brass");

                if (isTargetAnalogSynthPreset)
                {
                    if (resolvedId.equalsIgnoreCase("analog:moog_sub_bass"))
                    {
                        const juce::String qLower = roleQuery.toLowerCase();
                        const bool explicitSynthBassName = qLower.contains("moog")
                            || qLower.contains("synth")
                            || qLower.contains("sub")
                            || qLower.contains("808");
                        const bool isAcousticOrElectricGmBass = (midiProgram >= 32 && midiProgram <= 37);
                        if (!isAcousticOrElectricGmBass || explicitSynthBassName || isGFunkLikeGenre)
                            shouldApply = true;
                    }
                    else
                    {
                        shouldApply = true;
                    }
                }
            }
        }
        else if (catItem != nullptr
                 && (catItem->sourceType == "xpm"
                     || catItem->sourceType == "sfz"
                     || catItem->sourceType == "sf2"))
        {
            // Priority 3: Apply unpinned user-indexed Expansion/SFZ/SF2 only when GM SoundFont
            // preservation does not apply (e.g. preserve Timpani / orchestral GM over expansion kits).
            const bool preserveGm = audioEngine.isDefaultGmSoundFontAvailableOrLoading()
                && mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoExpansion(
                    midiProgram,
                    midiChannel,
                    roleQuery,
                    effectiveGenre,
                    catItem->sourceType,
                    catItem->family,
                    catItem->canonicalRole);
            shouldApply = !preserveGm;
        }

        if (!shouldApply)
            continue;

        while (audioEngine.getNumTracks() <= audioTrackIndex)
            audioEngine.addTrack("Track " + juce::String(audioEngine.getNumTracks() + 1));

        if (audioEngine.loadTrackInstrument(audioTrackIndex, resolvedId, roleQuery, effectiveGenre))
        {
            const auto id = audioEngine.getTrackInstrumentId(audioTrackIndex);
            child.setProperty(Project::IDs::instrumentId, id.isNotEmpty() ? id : resolvedId, nullptr);
        }
    }
}

void MainComponent::applyAiSynthMacrosFromGenerationResult(const juce::String& synthMacrosJson)
{
    const auto specs = GenerationResult::parseAiSynthMacros(synthMacrosJson);
    auto& ps = appState.getProjectState();
    auto mixerNode = ps.getMixerNode();
    if (specs.empty() || !mixerNode.isValid()) return;
    const auto& catalog = audioEngine.getInstrumentCatalog();
    const juce::String genre = currentSongGenre.trim().isNotEmpty()
        ? currentSongGenre.trim()
        : (appState.getGenre().trim().isNotEmpty() ? appState.getGenre().trim() : currentGenre.trim());
    juce::ScopedValueSetter<bool> guard(applyingGeneratedInstruments, true);
    for (const auto& spec : specs)
    {
        if (!mmg::ApolloAnalogSynth::isApolloStudioSynthId(spec.preset)) continue;
        juce::ValueTree target;
        for (int pass = 0; pass < 3 && !target.isValid(); ++pass)
            for (auto c : mixerNode)
                if (c.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(c))
                {
                    const auto nm = c.getProperty(Project::IDs::name).toString().trim();
                    const auto mi = c.getProperty(Project::IDs::midiInstrumentName).toString().trim();
                    if ((pass == 0 && spec.trackIndex >= 0 && (int)c.getProperty(Project::IDs::index, -1) == spec.trackIndex)
                        || (pass == 1 && spec.trackName.isNotEmpty() && (nm.equalsIgnoreCase(spec.trackName) || mi.equalsIgnoreCase(spec.trackName)))
                        || (pass == 2 && spec.trackRole.isNotEmpty() && (nm.containsIgnoreCase(spec.trackRole) || mi.containsIgnoreCase(spec.trackRole))))
                    { target = c; break; }
                }
        if (!target.isValid()) continue;
        const int projIdx = (int)target.getProperty(Project::IDs::index, -1), audioCh = resolveAudioTrackIndexForProjectTrack(projIdx);
        const auto trackName = target.getProperty(Project::IDs::name).toString().trim();
        const auto* curCat = catalog.findById(target.getProperty(Project::IDs::instrumentId).toString().trim());
        const auto* roleCat = catalog.findById(catalog.resolveDefaultForRole(trackName, genre, true));
        if (audioCh < 0 || (curCat && curCat->pinnedRole.isNotEmpty()) || (roleCat && roleCat->pinnedRole.isNotEmpty())) continue;
        const int midiCh = target.hasProperty(Project::IDs::midiChannel) ? (int)target.getProperty(Project::IDs::midiChannel) : audioCh;
        int midiProg = target.hasProperty(Project::IDs::midiProgram) ? (int)target.getProperty(Project::IDs::midiProgram) : -1;
        if (midiProg < 0) midiProg = audioEngine.getMidiPlayer().getInitialChannelProgram(midiCh);
        if (audioEngine.isDefaultGmSoundFontAvailableOrLoading()
            && mmg::AudioEngine::shouldPreserveGmSoundFontOverAutoSynth(midiProg, midiCh, trackName, genre, spec.preset)) continue;
        while (audioEngine.getNumTracks() <= audioCh) audioEngine.addTrack("Track " + juce::String(audioEngine.getNumTracks() + 1));
        if (!audioEngine.loadTrackInstrument(audioCh, spec.preset, trackName, genre)) continue;
        target.setProperty(Project::IDs::instrumentId, spec.preset, nullptr); ps.clearTrackSynthMacros(projIdx, false);
        for (int i = 0; i < 8; ++i)
            if (spec.hasMacro[(size_t)i]) { audioEngine.setTrackSynthMacro(audioCh, i, spec.macros[(size_t)i]); ps.setTrackSynthMacro(projIdx, i, spec.macros[(size_t)i], false); }
        target.setProperty(Project::IDs::synthMacroSource, spec.source.isNotEmpty() ? spec.source : "ai", nullptr);
        if (spec.macrosJson.isNotEmpty()) target.setProperty(Project::IDs::synthMacroAiBaseline, spec.macrosJson, nullptr);
    }
    if (visualizationPanel) visualizationPanel->refreshSynthInspectorFromProjectState();
}

void MainComponent::syncCatalogImportToBackendAsync(const juce::File& folder, bool copyIntoLibrary)
{
    if (!folder.isDirectory())
        return;

    const juce::String endpointUrl = "http://127.0.0.1:8765/jsonrpc";
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("folder", folder.getFullPathName().replaceCharacter('\\', '/'));
    params->setProperty("copy_into_library", copyIntoLibrary);

    const auto envelope = AgentBridgeClient::buildJsonRpcEnvelope("catalog/import",
                                                                  juce::var(params.get()),
                                                                  juce::Uuid().toString());
    const juce::String postData = juce::JSON::toString(envelope, false);
    const int timeoutMs = jsonRpcTimeoutMs;

    std::thread([endpointUrl, postData, timeoutMs]() {
        try
        {
            const juce::URL url = juce::URL(endpointUrl).withPOSTData(postData);
            auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                               .withHttpRequestCmd("POST")
                               .withExtraHeaders("Content-Type: application/json\r\n")
                               .withConnectionTimeoutMs(timeoutMs)
                               .withNumRedirectsToFollow(0);
            if (auto stream = std::unique_ptr<juce::InputStream>(url.createInputStream(options)))
                juce::ignoreUnused(stream->readEntireStreamAsString());
        }
        catch (...)
        {
            // Never block UI if backend JSON-RPC server is offline
        }
    }).detach();
}

void MainComponent::syncVst3PluginsToCatalogAndUi(bool saveCatalog)
{
    auto& hostMgr = audioEngine.getPluginHostManager();
    auto& catalog = audioEngine.getInstrumentCatalog();

    const auto scanned = hostMgr.getInstrumentPlugins();
    std::vector<mmg::Vst3PluginRecord> records;
    records.reserve(scanned.size());
    for (const auto& info : scanned)
    {
        mmg::Vst3PluginRecord rec;
        rec.id = info.id;
        rec.displayName = info.displayName;
        rec.manufacturer = info.manufacturer;
        rec.category = info.category;
        rec.fileOrIdentifier = info.fileOrIdentifier;
        records.push_back(std::move(rec));
    }

    catalog.upsertVst3Plugins(records);
    if (saveCatalog)
        catalog.saveToDisk();

    syncInstrumentDropdownsFromCatalog();
}

void MainComponent::syncVst3PluginsToBackendAsync(const std::vector<mmg::ScannedPluginInfo>& plugins)
{
    const juce::String endpointUrl = "http://127.0.0.1:8765/jsonrpc";

    juce::Array<juce::var> pluginsArray;
    for (const auto& info : plugins)
    {
        juce::DynamicObject::Ptr entry = new juce::DynamicObject();
        entry->setProperty("id", info.id);
        entry->setProperty("display_name", info.displayName);
        entry->setProperty("manufacturer", info.manufacturer);
        entry->setProperty("category", info.category);
        entry->setProperty("file_or_identifier", info.fileOrIdentifier);
        pluginsArray.add(juce::var(entry.get()));
    }

    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("plugins", pluginsArray);

    const auto envelope = AgentBridgeClient::buildJsonRpcEnvelope("catalog/register_vst3",
                                                                  juce::var(params.get()),
                                                                  juce::Uuid().toString());
    const juce::String postData = juce::JSON::toString(envelope, false);
    const int timeoutMs = jsonRpcTimeoutMs;

    std::thread([endpointUrl, postData, timeoutMs]() {
        try
        {
            const juce::URL url = juce::URL(endpointUrl).withPOSTData(postData);
            auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                               .withHttpRequestCmd("POST")
                               .withExtraHeaders("Content-Type: application/json\r\n")
                               .withConnectionTimeoutMs(timeoutMs)
                               .withNumRedirectsToFollow(0);
            if (auto stream = std::unique_ptr<juce::InputStream>(url.createInputStream(options)))
                juce::ignoreUnused(stream->readEntireStreamAsString());
        }
        catch (...)
        {
            // Never block UI if backend JSON-RPC server is offline
        }
    }).detach();
}

void MainComponent::scanVst3PluginsRequested()
{
    if (!mmg::PluginHostManager::isVst3HostingEnabled())
    {
        currentStatus = "VST3 hosting is not enabled in this build";
        if (expansionBrowser)
            expansionBrowser->setVst3ScanStatus("VST3 unavailable", false);
        repaint();
        return;
    }

    auto& hostMgr = audioEngine.getPluginHostManager();
    if (hostMgr.isScanning())
    {
        currentStatus = "VST3 plugin scan already in progress...";
        repaint();
        return;
    }

    currentStatus = "Scanning VST3 plugins...";
    if (expansionBrowser)
        expansionBrowser->setVst3ScanStatus("Scanning VST3...", true);
    repaint();

    juce::Component::SafePointer<MainComponent> safeThis(this);
    hostMgr.scanVst3FoldersAsync(
        [safeThis](const juce::String& currentPlugin, float progress) {
            if (safeThis == nullptr)
                return;
            const int pct = juce::jlimit(0, 100, (int)std::round(progress * 100.0f));
            const juce::String msg = currentPlugin.isNotEmpty()
                ? ("Scanning VST3 (" + juce::String(pct) + "%): " + currentPlugin)
                : ("Scanning VST3 (" + juce::String(pct) + "%)...");
            if (safeThis->expansionBrowser)
                safeThis->expansionBrowser->setVst3ScanStatus(msg, true);
            safeThis->currentStatus = msg;
            safeThis->repaint();
        },
        [safeThis](int instrumentCount) {
            if (safeThis == nullptr)
                return;
            auto& mgr = safeThis->audioEngine.getPluginHostManager();
            mgr.saveKnownPluginsToDisk();
            safeThis->syncVst3PluginsToCatalogAndUi(true);
            safeThis->syncVst3PluginsToBackendAsync(mgr.getInstrumentPlugins());

            const juce::String doneMsg = "VST3 ready (" + juce::String(instrumentCount) + ")";
            if (safeThis->expansionBrowser)
                safeThis->expansionBrowser->setVst3ScanStatus(doneMsg, false);
            safeThis->currentStatus = "VST3 scan complete: " + juce::String(instrumentCount) + " instruments found";
            safeThis->repaint();
        });
}

void MainComponent::persistTrackPluginStateToProject(int trackIndex)
{
    if (trackIndex < 0 || appState.getProjectState().isTrackAudio(trackIndex))
        return;

    const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
    if (audioTrackIndex < 0)
        return;

    if (audioEngine.getTrackHostedInstrument(audioTrackIndex) == nullptr)
        return;

    const juce::String stateB64 = audioEngine.saveTrackPluginStateBase64(audioTrackIndex);
    if (stateB64.isNotEmpty())
        appState.getProjectState().setTrackPluginStateBase64(trackIndex, stateB64, "VST3");
}

void MainComponent::persistAllTrackPluginStatesToProject()
{
    auto mixerNode = appState.getProjectState().getMixerNode();
    if (!mixerNode.isValid())
        return;

    for (const auto& child : mixerNode)
    {
        if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
            continue;

        const int trackIndex = (int)child.getProperty(Project::IDs::index, 0);
        persistTrackPluginStateToProject(trackIndex);
    }
}

void MainComponent::closePluginEditorWindowForTrack(int trackIndex, bool persistStateFirst)
{
    auto it = trackPluginEditorWindows.find(trackIndex);
    if (it == trackPluginEditorWindows.end())
        return;

    if (persistStateFirst)
        persistTrackPluginStateToProject(trackIndex);

    // Move out of map before detaching/destroying to guarantee re-entrancy safety
    auto window = std::move(it->second);
    trackPluginEditorWindows.erase(it);
    if (window)
        window->detachEditor();
}

void MainComponent::closeAllPluginEditorWindows(bool persistStateFirst)
{
    if (persistStateFirst)
        persistAllTrackPluginStatesToProject();

    auto windowsToClose = std::move(trackPluginEditorWindows);
    trackPluginEditorWindows.clear();
    for (auto& [trackIdx, window] : windowsToClose)
    {
        juce::ignoreUnused(trackIdx);
        if (window)
            window->detachEditor();
    }
}

void MainComponent::handleTrackOpenPluginEditorRequested(int trackIndex)
{
    if (trackIndex < 0 || appState.getProjectState().isTrackAudio(trackIndex))
        return;

    // Toggle existing editor window (close if visible, otherwise bring to front)
    auto existingIt = trackPluginEditorWindows.find(trackIndex);
    if (existingIt != trackPluginEditorWindows.end() && existingIt->second != nullptr)
    {
        if (existingIt->second->isVisible())
        {
            closePluginEditorWindowForTrack(trackIndex, true);
            return;
        }
        existingIt->second->setVisible(true);
        existingIt->second->toFront(true);
        return;
    }

    const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
    auto* hosted = (audioTrackIndex >= 0) ? audioEngine.getTrackHostedInstrument(audioTrackIndex) : nullptr;
    auto* processor = (hosted != nullptr) ? hosted->getAudioProcessor() : nullptr;
    if (hosted == nullptr || processor == nullptr)
    {
        currentStatus = "No hosted VST3 plugin loaded on Track " + juce::String(trackIndex + 1);
        repaint();
        return;
    }

    const juce::String windowTitle = "Track " + juce::String(trackIndex + 1) + " - " + hosted->getPluginName();
    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto editorWindow = std::make_unique<mmg::PluginEditorWindow>(
        windowTitle,
        *processor,
        [safeThis, trackIndex]() {
            if (safeThis == nullptr)
                return;
            safeThis->persistTrackPluginStateToProject(trackIndex);
            juce::MessageManager::callAsync([safeThis, trackIndex]() {
                if (safeThis != nullptr)
                    safeThis->closePluginEditorWindowForTrack(trackIndex, false);
            });
        },
        true);

    trackPluginEditorWindows[trackIndex] = std::move(editorWindow);
}

//==============================================================================
void MainComponent::paint(juce::Graphics& g)
{
    // Background
    g.fillAll(AppColours::background);

    const int adaptivePadding = Layout::getAdaptivePadding(getWidth());
    auto shellBounds = getLocalBounds()
                           .withTrimmedTop(transportBar ? transportBar->getBottom() : 0)
                           .withTrimmedBottom(Layout::statusBarHeight)
                           .reduced(Layout::paddingSM, Layout::paddingXS);

    juce::Rectangle<int> workflowBounds;
    includeVisibleBounds(workflowBounds, genreSelector.get());
    includeVisibleBounds(workflowBounds, promptPanel.get());

    const auto workflowShell = makeShellBounds(workflowBounds,
                                               shellBounds,
                                               Layout::paddingSM,
                                               Layout::paddingSM);
    const auto mainShell = makeShellBounds(visualizationArea,
                                           shellBounds,
                                           Layout::paddingSM,
                                           Layout::paddingSM);
    const auto bottomShell = bottomPanelVisible
                                 ? makeShellBounds(bottomPanelArea,
                                                   shellBounds,
                                                   Layout::paddingSM,
                                                   Layout::paddingSM)
                                 : juce::Rectangle<int>();

    drawShellWell(g, workflowShell, AppColours::mpcAmber);
    drawShellWell(g, mainShell, AppColours::mpcAccent);
    if (bottomPanelVisible)
        drawShellWell(g, bottomShell, AppColours::mpcAccentStrong);

    if (! workflowShell.isEmpty() && ! mainShell.isEmpty())
    {
        const int gap = mainShell.getX() - workflowShell.getRight();
        if (gap > Layout::paddingSM)
        {
            juce::Rectangle<int> separator((workflowShell.getRight() + mainShell.getX()) / 2 - 1,
                                           workflowShell.getY() + adaptivePadding,
                                           2,
                                           juce::jmin(workflowShell.getBottom(), mainShell.getBottom()) - workflowShell.getY() - (adaptivePadding * 2));
            if (! separator.isEmpty())
            {
                g.setColour(AppColours::mpcAccent.withAlpha(0.18f));
                g.fillRoundedRectangle(separator.toFloat(), Layout::borderRadiusSM);
            }
        }
    }

    if (! mainShell.isEmpty() && ! bottomShell.isEmpty())
    {
        const int gap = bottomShell.getY() - mainShell.getBottom();
        if (gap > Layout::paddingSM)
        {
            juce::Rectangle<int> separator(mainShell.getX() + adaptivePadding,
                                           (mainShell.getBottom() + bottomShell.getY()) / 2 - 1,
                                           mainShell.getWidth() - (adaptivePadding * 2),
                                           2);
            if (! separator.isEmpty())
            {
                g.setColour(AppColours::mpcAccentStrong.withAlpha(0.16f));
                g.fillRoundedRectangle(separator.toFloat(), Layout::borderRadiusSM);
            }
        }
    }
    
    // Status bar at bottom - clear, single source of truth for connection status
    auto statusArea = getLocalBounds().removeFromBottom(Layout::statusBarHeight).reduced(Layout::paddingSM, Layout::paddingXS);
    auto statusFrame = statusArea;

    g.setColour(AppColours::surfaceRaised.withAlpha(0.78f));
    g.fillRoundedRectangle(statusFrame.toFloat(), Layout::borderRadiusMD);

    g.setColour(AppColours::surfaceSunken.withAlpha(0.92f));
    g.fillRoundedRectangle(statusFrame.reduced(1).toFloat(), Layout::borderRadiusMD);

    g.setColour(AppColours::borderSubtle.withAlpha(0.95f));
    g.drawRoundedRectangle(statusFrame.toFloat().reduced(0.5f), Layout::borderRadiusMD, 1.0f);

    auto statusAccent = statusFrame.reduced(Layout::paddingLG, Layout::paddingXS).removeFromTop(Layout::paddingXS);
    if (! statusAccent.isEmpty())
    {
        g.setColour(AppColours::mpcAccent.withAlpha(0.30f));
        g.fillRoundedRectangle(statusAccent.toFloat(), Layout::borderRadiusSM);
    }

    auto statusContent = statusFrame.reduced(Layout::paddingSM, Layout::paddingXS);
    
    // Connection status (left side) - use clear icon and text
    juce::String connectionText;
    juce::Colour connectionColour;
    if (serverConnected)
    {
        connectionText = juce::String(juce::CharPointer_UTF8("\xE2\x97\x8F Server Connected"));
        connectionColour = AppColours::success;
    }
    else
    {
        connectionText = juce::String(juce::CharPointer_UTF8("\xE2\x97\x8B Server Offline - Start with: python main.py --server"));
        connectionColour = AppColours::warning;
    }
    
    const int connectionWidth = juce::jmin(380, juce::jmax(280, statusContent.getWidth() / 2));
    const int rightWidth = juce::jmin(320, juce::jmax(260, statusContent.getWidth() / 3));

    auto connectionArea = statusContent.removeFromLeft(connectionWidth).reduced(Layout::paddingXS, 0);
    auto rightArea = statusContent.removeFromRight(rightWidth);
    auto statusTextArea = rightArea.removeFromRight(juce::jmin(170, juce::jmax(140, rightArea.getWidth() - 120))).reduced(Layout::paddingXS, 0);
    auto generationArea = rightArea.reduced(Layout::paddingXS, 0);
    auto genreArea = statusContent.reduced(Layout::paddingXS, 0);

    drawStatusSegment(g, connectionArea, connectionColour);
    drawStatusSegment(g, genreArea, AppColours::mpcAmber);
    drawStatusSegment(g, generationArea, AppColours::mpcAccent);
    drawStatusSegment(g, statusTextArea, AppColours::mpcAccentStrong);

    g.setFont(Layout::fontSizeSM);
    g.setColour(connectionColour);
    g.drawText(connectionText,
               connectionArea.reduced(Layout::paddingMD, 0),
               juce::Justification::centredLeft,
               true);

    // Current genre indicator (center) - show display name from GenreSelector
    g.setColour(AppColours::textSecondary);
    juce::String genreDisplay = currentGenre;
    if (genreSelector)
    {
        if (auto* tmpl = genreSelector->getSelectedGenre())
            genreDisplay = tmpl->displayName;
    }
        g.drawText("Genre: " + genreDisplay,
                             genreArea.reduced(Layout::paddingMD, 0),
                             juce::Justification::centred,
                             true);

    // Generation pipeline status (right, left aligned)
    g.setColour(AppColours::textSecondary);
    auto genStatusText = formatGenerationStatus(generationStatus,
                                                generationRequestId,
                                                generationRequestTime,
                                                generationAckTime,
                                                generationCompleteTime);
        g.drawText(genStatusText,
                             generationArea.reduced(Layout::paddingMD, 0),
                             juce::Justification::centredLeft,
                             true);
    
    // Current activity status (right side)
    statusBarRightBounds = statusTextArea;
    const bool overlayMinimizedActive = (progressOverlay != nullptr
                                         && progressOverlay->isMinimizedToStatusBar()
                                         && appState.isGenerating());
    if (isNeuralStemGenerating || overlayMinimizedActive)
    {
        const double elapsedSec = juce::jmax(
            0.0,
            (juce::Time::getMillisecondCounterHiRes() - neuralStemPulseStartMs) * 0.001);
        const float pulse = computeNeuralStemPulseAlpha(elapsedSec);
        const auto pill = statusTextArea.toFloat().reduced(0.5f);
        const auto pillAccent = isNeuralStemGenerating ? AppColours::mpcAccent : AppColours::primary;
        const auto pillStrong = isNeuralStemGenerating ? AppColours::mpcAccentStrong : AppColours::primaryLight;

        g.setColour(pillAccent.withAlpha(0.12f + 0.30f * pulse));
        g.fillRoundedRectangle(pill, Layout::borderRadiusSM);
        g.setColour(pillStrong.withAlpha(0.35f + 0.55f * pulse));
        g.drawRoundedRectangle(pill, Layout::borderRadiusSM, 1.25f);

        auto textRow = statusTextArea.reduced(Layout::paddingMD, 0);
        auto dotSlot = textRow.removeFromLeft(12);
        constexpr float kDotSize = 6.0f;
        const juce::Rectangle<float> dotBounds(
            static_cast<float>(dotSlot.getCentreX()) - kDotSize * 0.5f,
            static_cast<float>(dotSlot.getCentreY()) - kDotSize * 0.5f,
            kDotSize,
            kDotSize);
        g.setColour(pillStrong.withAlpha(0.45f + 0.55f * pulse));
        g.fillEllipse(dotBounds);

        g.setColour(AppColours::textPrimary.interpolatedWith(pillStrong, 0.25f + 0.25f * pulse));
        g.drawText(currentStatus,
                   textRow,
                   juce::Justification::centredRight,
                   true);
    }
    else
    {
        g.setColour(AppColours::textSecondary);
        g.drawText(currentStatus,
                   statusTextArea.reduced(Layout::paddingMD, 0),
                   juce::Justification::centredRight,
                   true);
    }
  }

void MainComponent::mouseUp(const juce::MouseEvent& event)
{
    if (progressOverlay != nullptr
        && progressOverlay->isMinimizedToStatusBar()
        && statusBarRightBounds.contains(event.getPosition()))
    {
        progressOverlay->expandFromStatusBar();
        if (appState.isGenerating())
            currentStatus = "Generating...";
        if (!statusBarRightBounds.isEmpty())
            repaint(statusBarRightBounds);
        else
            repaint();
        return;
    }

    juce::Component::mouseUp(event);
}

void MainComponent::resized()
{
    auto bounds = getLocalBounds();
    
    if (bounds.isEmpty())
        return;  // Guard against zero-size
    
    // Enforce minimum size for responsive design
    const int effectiveWidth = juce::jmax(bounds.getWidth(), Layout::minWindowWidth);
    const int effectiveHeight = juce::jmax(bounds.getHeight(), Layout::minWindowHeight);
    
    // Get adaptive values based on window size
    const int adaptivePadding = Layout::getAdaptivePadding(effectiveWidth);
    const int adaptiveSidebarWidth = Layout::getAdaptiveSidebarWidth(effectiveWidth);
    
    // Reserve space for status bar
    bounds.removeFromBottom(Layout::statusBarHeight);
    
    // Transport bar at top (use adaptive height)
    int transportH = effectiveHeight > 700 ? Layout::transportHeightDefault : Layout::transportHeightMin;
    if (transportBar)
    {
        transportBar->setBounds(bounds.removeFromTop(transportH));
        transportBar->setVisible(true);
    }
    
    // NO separate timeline - ArrangementView has its own ruler (MPC/ProTools style)
    // timelineComponent stays hidden
    
    // Main content area below Transport and above Status Bar
    auto contentArea = bounds.reduced(adaptivePadding);

    // Full-vertical Left Producer Agent Rail (collapsible to 34px edge rail, draggable 280..560px)
    const bool sidebarCollapsed = (promptPanel != nullptr && promptPanel->isCollapsed());
    const int maxSidebarWidth = juce::jmax(340, juce::jmin(560, contentArea.getWidth() / 2));
    const int expandedSidebarWidth = juce::jlimit(280, maxSidebarWidth, customSidebarWidth);
    const int leftRailWidth = sidebarCollapsed
        ? PromptPanel::kCollapsedWidth
        : expandedSidebarWidth;
    auto leftColumnBounds = contentArea.removeFromLeft(leftRailWidth);

    if (sidebarCollapsed)
    {
        if (genreSelector)
            genreSelector->setVisible(false);

        if (promptPanel)
        {
            promptPanel->setBounds(leftColumnBounds);
            promptPanel->setVisible(true);
        }

        if (sidebarResizeHandle)
            sidebarResizeHandle->setVisible(false);

        contentArea.removeFromLeft(adaptivePadding);
    }
    else
    {
        // Genre selector docked at top of the full-vertical Agent rail
        if (genreSelector)
        {
            genreSelector->setBounds(leftColumnBounds.removeFromTop(58));
            genreSelector->setVisible(true);
        }

        leftColumnBounds.removeFromTop(adaptivePadding);

        // Prompt / Agent panel fills full remaining vertical height
        if (promptPanel)
        {
            promptPanel->setBounds(leftColumnBounds);
            promptPanel->setVisible(true);
        }

        // Draggable vertical splitter between Agent rail and main DAW workspace
        auto splitterBounds = contentArea.removeFromLeft(juce::jmax(8, adaptivePadding));
        if (sidebarResizeHandle)
        {
            sidebarResizeHandle->setBounds(splitterBounds);
            sidebarResizeHandle->setVisible(true);
        }
    }

    // Right workspace: Bottom docked drawer (FX Chain / Mixer / Takes) sits below Arrange/Visualization
    if (bottomPanelVisible)
    {
        int bottomPanelHeight = Layout::getAdaptiveBottomPanelHeight(contentArea.getHeight());
        if (currentBottomTool == 2 && !fxChainPoppedOut)
            bottomPanelHeight = juce::jlimit(268, juce::jmax(280, (contentArea.getHeight() * 46) / 100), 300);
        else if (currentBottomTool == 5 && takeLanePanel)
            bottomPanelHeight = juce::jlimit(140,
                                             juce::jmax(180, (contentArea.getHeight() * 32) / 100),
                                             takeLanePanel->getPreferredPanelHeight());

        bottomPanelArea = contentArea.removeFromBottom(bottomPanelHeight);
        contentArea.removeFromBottom(adaptivePadding);
        
        if (fxChainPanel && currentBottomTool == 2 && !fxChainPoppedOut)
            fxChainPanel->setBounds(bottomPanelArea);
        if (mixerComponent && currentBottomTool == 4)
            mixerComponent->setBounds(bottomPanelArea);
        if (takeLanePanel && currentBottomTool == 5)
            takeLanePanel->setBounds(bottomPanelArea);
    }

    // Visualization / Arrange panel takes remaining workspace space
    visualizationArea = contentArea;
    
    if (visualizationPanel)
    {
        visualizationPanel->setBounds(visualizationArea);
        visualizationPanel->setVisible(true);
    }
    
    // Progress overlay covers the whole component
    if (progressOverlay)
        progressOverlay->setBounds(getLocalBounds());
    
    // Force repaint
    repaint();
}

//==============================================================================
void MainComponent::drawPlaceholder(juce::Graphics& g, juce::Rectangle<int> area,
                                   const juce::String& label, juce::Colour colour)
{
    // Background
    g.setColour(colour);
    g.fillRoundedRectangle(area.toFloat(), 6.0f);
    
    // Border
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(area.toFloat(), 6.0f, 1.0f);
    
    // Label
    g.setColour(AppColours::textSecondary.withAlpha(0.5f));
    g.setFont(16.0f);
    g.drawText(label, area, juce::Justification::centred);
}

//==============================================================================
void MainComponent::onConnectionStatusChanged(bool connected)
{
    if (notifyingConnectionStatus)
        return;

    juce::ScopedValueSetter<bool> reentrancyGuard(notifyingConnectionStatus, true);
    serverConnected = connected;
    currentStatus = connected ? "Ready" : "Server not running";
    appState.notifyConnectionStatusChanged(connected, static_cast<AppState::Listener*>(this));
    
    if (connected && oscBridge)
    {
        oscBridge->sendAgentProvidersRequest();
        oscBridge->sendAgentSettingsGet();
        oscBridge->sendAgentUsageGet();
        oscBridge->sendAgentMemoryGet(appState.getCurrentProjectFile().getFileNameWithoutExtension());
        oscBridge->sendAgentRegistryGet();
        oscBridge->sendAgentBrowserInfoGet();
        refreshGenrePacksCatalog();
    }

    if (connected && !initialInstrumentsRequested)
    {
        if (instrumentBrowser)
        {
            DBG("MainComponent: Auto-scanning instruments...");
            instrumentBrowser->requestInstrumentData();
        }
        
        if (expansionBrowser)
        {
            DBG("MainComponent: Auto-scanning expansions...");
            // Request list first (in case server already scanned)
            requestExpansionListOSC();

            // Scan first valid local/user/sibling expansions directory instead of legacy ../expansions
            juce::File expansionsDir;
            auto savedFolders = juce::StringArray::fromTokens(appState.getLastInstrumentPath(), ";", "");
            for (const auto& saved : savedFolders)
            {
                juce::File dir(saved.trim());
                if (dir.isDirectory())
                {
                    expansionsDir = dir;
                    break;
                }
            }
            if (!expansionsDir.isDirectory())
            {
                auto dir = juce::File::getCurrentWorkingDirectory();
                for (int depth = 0; depth < 6 && dir.exists(); ++depth)
                {
                    auto candidate = dir.getChildFile("expansions");
                    if (candidate.isDirectory())
                    {
                        expansionsDir = candidate;
                        break;
                    }
                    dir = dir.getParentDirectory();
                }
            }
            if (!expansionsDir.isDirectory())
            {
                for (const auto* siblingPath : { "C:/dev/MUSE-ai/expansions", "C:/dev/AI Music Generator/expansions" })
                {
                    juce::File siblingDir(siblingPath);
                    if (siblingDir.isDirectory())
                    {
                        expansionsDir = siblingDir;
                        break;
                    }
                }
            }
            if (expansionsDir.isDirectory())
                requestScanExpansionsOSC(expansionsDir.getFullPathName());
        }
        
        initialInstrumentsRequested = true;
    }
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
    {
        if (safeThis != nullptr)
            safeThis->repaint();
    });
}

void MainComponent::onProgress(float percent, const juce::String& step, const juce::String& message)
{
    if (step == "discovering_instruments")
    {
        if (instrumentBrowser)
            instrumentBrowser->updateScanProgress(percent, message);
        currentStatus = message.isNotEmpty() ? message : "Scanning instrument library...";
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis]()
        {
            if (safeThis != nullptr)
                safeThis->repaint();
        });
        return;
    }

    currentProgress = percent;
    currentStatus = message;

    GenerationProgress progress;
    progress.progress = percent;
    progress.stepName = step.isNotEmpty() ? step : message;
    progress.message = message;
    appState.notifyGenerationProgress(progress);
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
    {
        if (safeThis != nullptr)
            safeThis->repaint();
    });
}

void MainComponent::onGenerationComplete(const GenerationResult& result)
{
    currentProgress = 1.0f;
    {
        const bool hasMasteredAudio = result.audioPath.isNotEmpty();
        juce::File outputFile(hasMasteredAudio
                                  ? result.audioPath
                                  : result.midiPath);
        currentStatus = outputFile.existsAsFile()
                            ? (juce::String(hasMasteredAudio
                                                ? "Generated backend mastered reference: "
                                                : "Generated dry/unmastered MIDI preview/fallback: ")
                               + outputFile.getFileNameWithoutExtension()
                               + (hasMasteredAudio ? "" : " (no live FX/mastering)"))
                            : juce::String(hasMasteredAudio
                                               ? "Generation complete: backend mastered reference"
                                               : "Generation complete: dry/unmastered MIDI preview/fallback (no live FX/mastering)");
    }
    generationStatus = GenerationStatus::Completed;
    generationCompleteTime = juce::Time::getCurrentTime();
    songLoadEpoch.fetch_add(1, std::memory_order_acq_rel);
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, result]()
    {
        if (safeThis != nullptr)
            safeThis->handleGenerationCompleteAsync(result);
    });
}

void MainComponent::handleGenerationCompleteAsync(const GenerationResult& result)
{
            songLoadEpoch.fetch_add(1, std::memory_order_acq_rel);

            // Track BOTH generated MIDI and Master WAV files in AppState so .mmg saves preserve both paths
            juce::File midiFile(result.midiPath);
            juce::File audioFile(result.audioPath);
            juce::File outputFile(audioFile.existsAsFile() ? audioFile : midiFile);
            appState.setGeneratedFiles(midiFile, audioFile);

            // Slice 7.5: Sync structured /complete sections (incl. Bridge & Solo) BEFORE notifyGenerationCompleted
            // so newly created Critique cards and the Arranger ruler immediately receive the exact sections.
            {
                const auto preSections = extractSongSectionsForCritique(&result);
                if (promptPanel)
                    promptPanel->setSongSectionsForCritique(preSections);
                if (visualizationPanel)
                    visualizationPanel->setSongSections(preSections);
            }

            // Slice 7.5: Clear live regenerating overlay & prepare crisp Agent Rail confirmation card for /regenerate
            const bool isTargetedRegenCompletion = lastRequestWasRegeneration || pendingTargetedRegen || result.isRegeneration;
            if (visualizationPanel)
                visualizationPanel->clearRegeneratingHighlight();

            int repairedStart0 = 0;
            int repairedEnd0 = 0;
            juce::StringArray repairedTracksFinal;
            juce::String repairedBadgeText;
            juce::String regenConfirmMsg;
            if (isTargetedRegenCompletion)
            {
                const int s1 = (result.regeneratedStartBar > 0)
                    ? result.regeneratedStartBar
                    : (pendingRegenStartBar + 1);
                const int e1 = (result.regeneratedEndBar >= s1)
                    ? result.regeneratedEndBar
                    : juce::jmax(s1, pendingRegenEndBar);
                repairedStart0 = juce::jmax(0, s1 - 1);
                repairedEnd0 = juce::jmax(repairedStart0 + 1, e1);
                repairedTracksFinal = !result.regeneratedTracks.isEmpty()
                    ? result.regeneratedTracks
                    : pendingRegenTracks;
                const juce::String tracksBracket = repairedTracksFinal.isEmpty()
                    ? juce::String(" [All Tracks]")
                    : (" [" + repairedTracksFinal.joinIntoString(", ") + "]");

                repairedBadgeText = "REPAIRED BARS " + juce::String(s1) + "-" + juce::String(e1);
                if (!repairedTracksFinal.isEmpty())
                    repairedBadgeText << " [" << repairedTracksFinal.joinIntoString(", ") << "]";
                if (result.changedNoteCount > 0)
                {
                    repairedBadgeText << ": " << juce::String(result.changedNoteCount)
                                      << (result.changedNoteCount == 1 ? " note updated" : " notes updated");
                }

                regenConfirmMsg = "Regenerated bars " + juce::String(s1) + "-" + juce::String(e1) + tracksBracket;
                if (result.changedNoteCount > 0)
                {
                    regenConfirmMsg << " (" << juce::String(result.changedNoteCount)
                                    << (result.changedNoteCount == 1 ? " note updated)" : " notes updated)");
                }
                regenConfirmMsg << " cleanly!";

                if (promptPanel)
                    promptPanel->setNextCompletionCardOverride("Regeneration Complete", regenConfirmMsg, preRegenSnapshot.valid);
                if (transportBar)
                    transportBar->showTransientStatus(regenConfirmMsg, AppColours::success);
            }
            pendingTargetedRegen = false;
            pendingRegenTracks.clear();
            pendingRegenSections.clear();
        
        // Slice 22.1: Remember if user clicked through a sponsor card into Studio Browser before
        // notifyGenerationCompleted resets minimizedToStatusBar, so summary modal never stomps the browser.
        const bool overlayWasMinimizedToBrowser = (progressOverlay != nullptr
                                                   && progressOverlay->isMinimizedToStatusBar());

        // IMPORTANT: Notify all AppState listeners that generation is complete
        // This must happen BEFORE setGenerating(false) to ensure proper UI reset
        appState.notifyGenerationCompleted(outputFile);
        
        // Now reset generating state
        appState.setGenerating(false);

        // Slice 6.5: Forward verifier_diagnostic + audio_audit to active generation card and refresh GEPA proposals
        if (promptPanel)
        {
            juce::String diagJson = result.verifierDiagnosticJson;
            if (diagJson.isEmpty() && result.hasVerifierDiagnostic)
                diagJson = juce::JSON::toString(result.verifierDiagnostic.toVar(), true);
            const juce::String audioAuditJson = result.audioAuditJson;
            if (diagJson.isNotEmpty() || audioAuditJson.isNotEmpty())
            {
                juce::Component::SafePointer<PromptPanel> safePanel(promptPanel.get());
                juce::MessageManager::callAsync([safePanel, diagJson, audioAuditJson]() {
                    if (safePanel != nullptr)
                        safePanel->displayGenerationDiagnostic(diagJson, audioAuditJson);
                });
            }
            if (serverConnected)
                promptPanel->refreshRsiProposals();
        }
        
            // Refresh the visualization panel to show the new file
            if (visualizationPanel)
            {
                if (outputFile.existsAsFile())
                    visualizationPanel->setOutputDirectory(outputFile.getParentDirectory());
                visualizationPanel->refreshRecentFiles();
            }
        
        const bool wasRegen = lastRequestWasRegeneration;
        const bool restoreLiveMix = wasRegen && preferLiveMixBeforeRegeneration;
        lastRequestWasRegeneration = false;
        preferLiveMixBeforeRegeneration = false;

        struct TrackMixSnapshot {
            float volume = 0.8f;
            float pan = 0.0f;
            bool mute = false;
            bool solo = false;
            juce::String instrumentId;
            juce::String samplePath;
        };
        std::map<juce::String, TrackMixSnapshot> preRegenMixByName;
        std::vector<TrackMixSnapshot> preRegenMixByIndex;
        if (wasRegen)
        {
            auto mixerNode = appState.getProjectState().getMixerNode();
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;
                TrackMixSnapshot snap;
                snap.volume = (float)(double)child.getProperty(Project::IDs::volume, 0.8f);
                snap.pan = (float)(double)child.getProperty(Project::IDs::pan, 0.0f);
                snap.mute = (bool)child.getProperty(Project::IDs::mute, false);
                snap.solo = (bool)child.getProperty(Project::IDs::solo, false);
                snap.instrumentId = child.getProperty(Project::IDs::instrumentId).toString();
                snap.samplePath = child.getProperty(Project::IDs::path).toString();
                const auto nameKey = child.getProperty(Project::IDs::name).toString().trim().toLowerCase();
                if (nameKey.isNotEmpty())
                    preRegenMixByName[nameKey] = snap;
                preRegenMixByIndex.push_back(snap);
            }
        }

        // Load the generated MIDI file for visualization and as an unmastered preview/fallback.
        if (result.midiPath.isNotEmpty())
        {
            juce::File midiFile(result.midiPath);
            if (midiFile.existsAsFile())
            {
                currentSongMidiPath = midiFile.getFullPathName();
                audioEngine.loadMidiFile(midiFile);
                // Also load into piano roll
                if (visualizationPanel)
                {
                    // Importing a generated MIDI into ProjectState creates note nodes for
                    // Arrange/Piano Roll. Those ValueTree notifications must not immediately
                    // re-export a simplified MIDI preview and erase the original program changes
                    // or clear the backend mastered WAV reference.
                    juce::ScopedValueSetter<bool> autoLiveMixGuard(suppressAutoLiveMixSwitch, true);
                    suppressProjectMidiSync = true;
                    visualizationPanel->loadMidiFile(midiFile);
                    if (projectHasMultiTakes())
                    {
                        audioEngine.loadMidiData(appState.getProjectState().exportCompedMidiFile());
                        takeCompSnapshots.clear();
                    }

                    // Apply backend sample/patch hints and smart catalog role routing first, then re-apply
                    // the user's pre-regeneration Vol/Pan/Mute/Solo & custom instrument overrides so
                    // Live Mix customizations survive sectional regeneration.
                    applyGeneratedInstrumentSamples(result);
                    applyGeneratedInstrumentPatchSubset(result);
                    if (result.genre.trim().isNotEmpty() && !result.genre.trim().equalsIgnoreCase("auto"))
                        currentSongGenre = result.genre.trim();
                    const juce::String genGenre = currentSongGenre.trim().isNotEmpty()
                        ? currentSongGenre.trim()
                        : (appState.getGenre().trim().isNotEmpty() ? appState.getGenre().trim() : currentGenre.trim());
                    applyCatalogRoleRoutingForMidiTracks(genGenre);
                    applyAiSynthMacrosFromGenerationResult(result.synthMacrosJson);

                    if (!wasRegen)
                    {
                        const auto revBus = mmg::AudioEngine::computeDefaultAuxReverbBusParams(genGenre);
                        audioEngine.setAuxReverbSize(revBus.roomSize);
                        audioEngine.setAuxReverbDamping(revBus.damping);
                        auto mixerNode = appState.getProjectState().getMixerNode();
                        for (auto child : mixerNode)
                        {
                            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                                continue;
                            const int trackIdx = (int)child.getProperty(Project::IDs::index, -1);
                            const int audioCh = resolveAudioTrackIndexForProjectTrack(trackIdx);
                            if (trackIdx < 0 || audioCh < 0)
                                continue;
                            const int midiCh = child.hasProperty(Project::IDs::midiChannel) ? (int)child.getProperty(Project::IDs::midiChannel) : audioCh;
                            int midiProg = child.hasProperty(Project::IDs::midiProgram) ? (int)child.getProperty(Project::IDs::midiProgram) : -1;
                            if (midiProg < 0) midiProg = audioEngine.getMidiPlayer().getInitialChannelProgram(midiCh);
                            const float seedSendA = mmg::AudioEngine::computeDefaultAuxReverbSeed(
                                genGenre, child.getProperty(Project::IDs::name).toString().trim(), midiProg, midiCh);
                            child.setProperty(Project::IDs::sendA, juce::jlimit(0.0f, 1.0f, seedSendA), nullptr);
                            audioEngine.setTrackAuxSend(audioCh, 0, seedSendA);
                        }
                    }

                    if (wasRegen && (!preRegenMixByName.empty() || !preRegenMixByIndex.empty()))
                    {
                        auto mixerNode = appState.getProjectState().getMixerNode();
                        size_t idx = 0;
                        for (auto child : mixerNode)
                        {
                            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                                continue;
                            const auto nameKey = child.getProperty(Project::IDs::name).toString().trim().toLowerCase();
                            const TrackMixSnapshot* match = nullptr;
                            if (auto it = preRegenMixByName.find(nameKey); it != preRegenMixByName.end())
                                match = &it->second;
                            else if (idx < preRegenMixByIndex.size())
                                match = &preRegenMixByIndex[idx];
                            if (match != nullptr)
                            {
                                child.setProperty(Project::IDs::volume, match->volume, nullptr);
                                child.setProperty(Project::IDs::pan, match->pan, nullptr);
                                child.setProperty(Project::IDs::mute, match->mute, nullptr);
                                child.setProperty(Project::IDs::solo, match->solo, nullptr);
                                if (match->instrumentId.isNotEmpty() && !match->instrumentId.equalsIgnoreCase("default_sine"))
                                    child.setProperty(Project::IDs::instrumentId, match->instrumentId, nullptr);
                                if (match->samplePath.isNotEmpty())
                                    child.setProperty(Project::IDs::path, match->samplePath, nullptr);
                            }
                            ++idx;
                        }
                        syncTrackAudioFromProjectState();
                    }

                    // Slice 22: If a targeted MIDI repair updated a currently muted MIDI track, unmute it so the repair is audible
                    if (isTargetedRegenCompletion && !repairedTracksFinal.isEmpty())
                    {
                        auto mixerNode = appState.getProjectState().getMixerNode();
                        juce::StringArray unmutedRepairedTracks;
                        for (auto child : mixerNode)
                        {
                            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                                continue;
                            if (!(bool)child.getProperty(Project::IDs::mute, false))
                                continue;
                            const juce::String trackName = child.getProperty(Project::IDs::name).toString().trim();
                            const juce::String trackLower = trackName.toLowerCase();
                            juce::String instId = child.getProperty(Project::IDs::instrumentId).toString().trim();
                            if (instId.isEmpty() && child.hasProperty(Project::IDs::midiProgram))
                                instId = "gm_program:" + juce::String((int)child.getProperty(Project::IDs::midiProgram, 0));
                            bool matchesRepaired = false;
                            for (const auto& repTrack : repairedTracksFinal)
                            {
                                const juce::String repLower = repTrack.trim().toLowerCase();
                                if (repLower.isEmpty())
                                    continue;
                                if (trackLower == repLower
                                    || trackLower.contains(repLower)
                                    || repLower.contains(trackLower)
                                    || mmg::AudioEngine::doesTrackMatchStemRole(trackName, instId, repLower))
                                {
                                    matchesRepaired = true;
                                    break;
                                }
                            }
                            if (matchesRepaired)
                            {
                                child.setProperty(Project::IDs::mute, false, nullptr);
                                unmutedRepairedTracks.add(trackName.isNotEmpty() ? trackName : juce::String("MIDI"));
                            }
                        }
                        if (!unmutedRepairedTracks.isEmpty())
                        {
                            syncTrackAudioFromProjectState();
                            const juce::String unmuteNote = " (unmuted repaired MIDI track: "
                                + unmutedRepairedTracks.joinIntoString(", ") + ")";
                            regenConfirmMsg << unmuteNote;
                            if (transportBar)
                                transportBar->showTransientStatus(regenConfirmMsg, AppColours::success);
                        }
                    }

                    juce::Component::SafePointer<MainComponent> safeThis(this);
                    juce::MessageManager::callAsync([safeThis]() {
                        if (safeThis != nullptr)
                            safeThis->suppressProjectMidiSync = false;
                    });
                }
                else
                {
                    applyGeneratedInstrumentSamples(result);
                    applyGeneratedInstrumentPatchSubset(result);
                }

                if (result.audioPath.isEmpty())
                    currentStatus = "Loaded dry/unmastered MIDI preview/fallback: "
                                    + midiFile.getFileNameWithoutExtension()
                                    + " (no live FX/mastering)";
            }
        }

        // Sync native song BPM and song context (genre / key / mode) for Regenerate parity
        {
            if (result.genre.trim().isNotEmpty() && !result.genre.trim().equalsIgnoreCase("auto"))
                currentSongGenre = result.genre.trim();
            if (result.key.trim().isNotEmpty())
            {
                currentSongKey = result.key.trim();
                appState.setKey(currentSongKey);
            }
            if (result.midiPath.isNotEmpty())
            {
                hydrateSongContextFromMidiFile(juce::File(result.midiPath),
                                               currentSongPrompt,
                                               currentSongGenre,
                                               currentSongKey,
                                               currentSongMode);
                if (currentSongKey.isNotEmpty())
                    appState.setKey(currentSongKey);
            }
            promptSnapshotAtSongLoad = promptPanel ? promptPanel->getPromptText().trim() : juce::String();
            genreSnapshotAtSongLoad = currentGenre.trim();

            double songBpm = audioEngine.getMidiPlayer().getBPM();
            if (songBpm <= 0.0)
                songBpm = (double)appState.getBPM();
            const int roundedBpm = juce::jlimit(40, 240, (int)std::round(songBpm));
            audioEngine.setNativeBpm(songBpm);
            if (currentSongGenre.isNotEmpty())
                appState.setGenre(currentSongGenre);
            appState.setBPMAndReference(roundedBpm);
            if (transportBar)
                transportBar->setBPM(roundedBpm, false);
            if (visualizationPanel)
                visualizationPanel->setBPM(roundedBpm);
            if (timelineComponent)
                timelineComponent->setBPM(roundedBpm);
            appState.notifySessionContextChanged();
        }

        // Prefer the backend-rendered/mastered audio for playback, while keeping MIDI loaded above
        // for visualization and as a fallback if the audio file cannot be loaded.
        bool backendMasteredReferenceLoaded = false;
        if (result.audioPath.isNotEmpty())
        {
            juce::File audioFile(result.audioPath);
            if (audioFile.existsAsFile())
            {
                if (audioEngine.loadAudioFile(audioFile))
                {
                    backendMasteredReferenceLoaded = true;
                    juce::String loadedMessage = (wasRegen ? "Regenerated section loaded: " : "Loaded backend mastered reference: ")
                                                 + audioFile.getFileNameWithoutExtension();
                    juce::StringArray provenance;
                    const auto renderer = result.rendererPath.trim();
                    const auto stage = result.orchestralStagePresetResolved.trim();
                    if (renderer.isNotEmpty())
                        provenance.add(renderer);
                    if (stage.isNotEmpty())
                        provenance.add(juce::String("stage ") + stage);
                    if (!provenance.isEmpty())
                        loadedMessage << " | " << provenance.joinIntoString(" | ");
                    currentStatus = loadedMessage;
                }
                else
                    currentStatus = "Backend mastered reference load failed; using dry/unmastered MIDI preview/fallback (no live FX/mastering)";
            }
            else
            {
                currentStatus = "Backend mastered reference missing; using dry/unmastered MIDI preview/fallback (no live FX/mastering)";
            }
        }

        if (restoreLiveMix && audioEngine.hasMidiLoaded())
        {
            setPlaybackMixMode(true, "Regenerated section loaded in Live Mix mode (click Master WAV to A/B)");
        }

        const auto renderSummary = summarizeRenderReport(result);
        if (visualizationPanel)
        {
            auto playbackMode = (restoreLiveMix && audioEngine.hasMidiLoaded())
                ? juce::String("Live Multi-Track Mix")
                : (backendMasteredReferenceLoaded ? juce::String("Backend mastered reference")
                                                  : juce::String("Dry MIDI fallback"));
            auto displayedFile = juce::File(backendMasteredReferenceLoaded && result.audioPath.isNotEmpty()
                                                ? result.audioPath
                                                : result.midiPath);
            auto fileName = displayedFile.getFileName();
            if (fileName.isEmpty())
                fileName = outputFile.getFileName();

            auto renderer = compactRendererBadgeText(result.rendererPath);
            if (renderer.isEmpty())
                renderer = compactRendererBadgeText(summaryValueAfterPrefix(renderSummary, "Renderer:"));

            auto stage = result.orchestralStagePresetResolved.trim();
            if (stage.isEmpty())
                stage = result.orchestralStagePreset.trim();

            visualizationPanel->setGenerationResultSummary(playbackMode,
                                                           fileName,
                                                           renderer,
                                                           stage,
                                                           firstUsefulGenerationDiagnosticLine(renderSummary));
            visualizationPanel->clearHighlightedSections();
            if (isTargetedRegenCompletion && repairedEnd0 > repairedStart0)
                visualizationPanel->setRepairedHighlight(repairedStart0, repairedEnd0, repairedTracksFinal, repairedBadgeText);
            else
                visualizationPanel->clearRepairedHighlight();
        }

        // Slice 7: Sync active song sections for Critique chips, Arranger ruler, prompt synthesis context, and Master WAV fader state
        syncPromptPanelContextForSynthesis();
        {
            const auto sections = extractSongSectionsForCritique(&result);
            if (promptPanel)
            {
                promptPanel->setSongSectionsForCritique(sections);
                promptPanel->syncSongTracksForCritiqueFromProjectState();
            }
            if (visualizationPanel)
                visualizationPanel->setSongSections(sections);
        }
        if (mixerComponent)
            mixerComponent->syncTracksFromProjectNow();
        appState.getProjectState().setPreferLiveMix(audioEngine.isPreferLiveTracksMix());
        syncPlaybackModeAndSafetyRamp(false);
        
        // Slice 9.1 SSOT take-lane lifecycle sync (populates takes for multi-take songs,
        // immediately clears & hides Take Lanes drawer when a 1-take generation completes).
        syncTakeLanesForCurrentProject(result.takesJson, true);

        // Slice 22.1: Strict zero-extension overlay handoff (idempotent if already closed).
        if (progressOverlay != nullptr)
            progressOverlay->notifyGenerationReady();

        // Suppress completion summary modal when user is actively hovering a sponsor card or
        // browsing a clicked sponsor tab so no modal stomps the ad or Studio Browser.
        const bool suppressSummaryDialog = overlayWasMinimizedToBrowser
            || (progressOverlay != nullptr
                && (progressOverlay->isHoverHeldComplete() || progressOverlay->isMinimizedToStatusBar()));
        if (!suppressSummaryDialog)
        {
            // Show compact, monitor-clamped completion summary with Close button, X button, Escape, and click-away dismissal.
            // Full diagnostics are kept in the persistent Last Generation banner/status.
            GenerationSummaryDialog::Details summaryDetails;
            summaryDetails.audioPath = result.audioPath;
            summaryDetails.midiPath = result.midiPath;
            summaryDetails.durationSeconds = result.duration;
            summaryDetails.stagePreset = result.orchestralStagePresetResolved;
            GenerationSummaryDialog::showAsync(summaryDetails, this);
        }
        
        repaint();
}

void MainComponent::onError(int code, const juce::String& message)
{
    if (takeRenderPending)
    {
        takeRenderPending = false;
        currentStatus = "Current comp render failed";

        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, message]()
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->takeLanePanel)
                safeThis->takeLanePanel->setStatusMessage("Current comp render failed: " + message, AppColours::error);
            safeThis->repaint();
        });
        return;
    }

    if (expansionResolvePending)
    {
        expansionResolvePending = false;
        currentStatus = "Expansion resolution failed";

        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, message]()
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->expansionBrowser)
                safeThis->expansionBrowser->showResolutionFailure(message);
            safeThis->repaint();
        });
        return;
    }

    if (instrumentBrowser && instrumentBrowser->isScanInProgress()
        && (code == 400 || code == 401 || (code == 102 && message.containsIgnoreCase("instrument"))))
    {
        currentStatus = "Instrument scan failed: " + message;
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, message]()
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->instrumentBrowser)
                safeThis->instrumentBrowser->notifyScanFailed(message);
            safeThis->repaint();
        });
        return;
    }

    currentStatus = "Error: " + message;

    if (!appState.isGenerating())
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, message]()
        {
            if (safeThis == nullptr)
                return;
            juce::AlertWindow::showMessageBoxAsync(
                juce::MessageBoxIconType::WarningIcon,
                "Backend Error",
                message
            );

            safeThis->repaint();
        });
        return;
    }

    generationStatus = GenerationStatus::Error;
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, message]()
    {
        if (safeThis == nullptr)
            return;
        // Notify all AppState listeners about the error first
        safeThis->appState.notifyGenerationError(message);
        
        // Then reset generating state
        safeThis->lastRequestWasRegeneration = false;
        safeThis->preferLiveMixBeforeRegeneration = false;
        safeThis->pendingTargetedRegen = false;
        safeThis->pendingRegenTracks.clear();
        safeThis->pendingRegenSections.clear();
        if (safeThis->visualizationPanel)
            safeThis->visualizationPanel->clearRegeneratingHighlight();
        safeThis->appState.setGenerating(false);
        
        juce::AlertWindow::showMessageBoxAsync(
            juce::MessageBoxIconType::WarningIcon,
            "Generation Error",
            message
        );
        
        safeThis->repaint();
    });
}

void MainComponent::onAnalyzeResultReceived(const AnalyzeResult& result)
{
    const bool isMasteringReferenceAnalyze = masteringReferenceAnalysisPending;
    masteringReferenceAnalysisPending = false;

    currentStatus = "Analysis complete";
    
    // Store last analysis result for potential apply action
    lastAnalyzeResult = result;

    // Store the pending reference in AppState for use in generation
    // The source_url is inside the 'analysis' object in the response
    juce::String sourceUrl;
    auto json = juce::JSON::parse(result.rawJson);
    if (auto* obj = json.getDynamicObject())
    {
        // The source_url is inside the 'analysis' object
        if (auto analysisVar = obj->getProperty("analysis"); analysisVar.isObject())
        {
            if (auto* analysisObj = analysisVar.getDynamicObject())
            {
                sourceUrl = analysisObj->getProperty("source_url").toString();
            }
        }
        
        // Fallback: check top-level properties (for backward compatibility)
        if (sourceUrl.isEmpty())
            sourceUrl = obj->getProperty("source_path").toString();
        if (sourceUrl.isEmpty())
            sourceUrl = obj->getProperty("source_url").toString();
        if (sourceUrl.isEmpty())
            sourceUrl = obj->getProperty("path").toString();
        if (sourceUrl.isEmpty())
            sourceUrl = obj->getProperty("url").toString();
    }
    
    // Store the analysis result in AppState for inclusion in generation request
    if (result.success && sourceUrl.isNotEmpty())
    {
        juce::String fullKey = result.key;
        if (result.mode == "minor")
            fullKey += "m";
        
        appState.setPendingReference(
            sourceUrl,
            static_cast<int>(result.bpm + 0.5f),
            fullKey,
            result.estimatedGenre
        );
        
        DBG("MainComponent: Stored pending reference: " << sourceUrl 
            << " (" << result.bpm << " BPM, " << fullKey << ", " << result.estimatedGenre << ")");
    }

    const auto summary = buildAnalyzeSummary(result);
    const auto detail = buildAnalyzeDetail(result);

    if (isMasteringReferenceAnalyze)
    {
        currentStatus = result.success ? "Reference hints ready (not auto-applied)"
                                       : "Reference analyze failed";

        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, result, summary, detail]()
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->masteringSuitePanel)
            {
                if (result.success)
                    safeThis->masteringSuitePanel->setReferenceAnalysisResult(summary, detail);
                else
                    safeThis->masteringSuitePanel->setReferenceAnalysisFailure("Analyze returned no usable reference hints.");
            }

            safeThis->repaint();
        });
        return;
    }

    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, result]()
    {
        if (safeThis == nullptr)
            return;
        juce::String msg;
        msg += "Analysis complete!\n\n";
        if (result.bpm > 0.0f)
            msg += "BPM: " + juce::String(result.bpm, 1) + " (conf " + juce::String(result.bpmConfidence, 2) + ")\n";
        if (result.key.isNotEmpty())
            msg += "Key: " + result.key + " " + result.mode + " (conf " + juce::String(result.keyConfidence, 2) + ")\n";
        if (result.estimatedGenre.isNotEmpty())
            msg += "Estimated genre: " + result.estimatedGenre + " (conf " + juce::String(result.genreConfidence, 2) + ")\n";
        if (result.styleTags.size() > 0)
            msg += "Style tags: " + result.styleTags.joinIntoString(", ") + "\n";
        if (result.promptHints.isNotEmpty())
            msg += "\nPrompt hints: " + result.promptHints;
        
        msg += "\n\nWould you like to apply these settings to the current session?";
        
        // Use AlertWindow with OK/Cancel to offer Apply action
        auto* window = new juce::AlertWindow(
            "Analyze Result",
            msg,
            juce::MessageBoxIconType::InfoIcon
        );
        
        window->addButton("Apply", 1, juce::KeyPress(juce::KeyPress::returnKey));
        window->addButton("Close", 0, juce::KeyPress(juce::KeyPress::escapeKey));
        
        window->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, result](int buttonClicked)
        {
            if (safeThis == nullptr)
                return;
            if (buttonClicked == 1)  // Apply clicked
            {
                safeThis->applyAnalysisResult(result);
            }
        }), true);

        safeThis->repaint();
    });
}

void MainComponent::onAnalyzeError(int code, const juce::String& message)
{
    const bool isMasteringReferenceAnalyze = masteringReferenceAnalysisPending;
    masteringReferenceAnalysisPending = false;

    currentStatus = "Analyze error";

    if (isMasteringReferenceAnalyze)
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, message]()
        {
            if (safeThis == nullptr)
                return;
            if (safeThis->masteringSuitePanel)
                safeThis->masteringSuitePanel->setReferenceAnalysisFailure(message);

            safeThis->currentStatus = "Reference analyze failed";
            safeThis->repaint();
        });
        return;
    }

    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, code, message]()
    {
        juce::ignoreUnused(code);
        if (safeThis == nullptr)
            return;
        juce::AlertWindow::showMessageBoxAsync(
            juce::MessageBoxIconType::WarningIcon,
            "Analyze Error",
            message
        );
        safeThis->repaint();
    });
}

void MainComponent::onSchemaVersionWarning(int clientVersion, int serverVersion, const juce::String& message)
{
    juce::ignoreUnused(clientVersion, serverVersion);
    
    // Surface schema version warning in status bar (non-blocking)
    currentStatus = "Warning: " + message;
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, message]()
    {
        if (safeThis == nullptr)
            return;
        // Show a toast-like notification (use AlertWindow for simplicity, but non-modal)
        juce::AlertWindow::showMessageBoxAsync(
            juce::MessageBoxIconType::WarningIcon,
            "Protocol Version Mismatch",
            message + "\n\nGeneration will proceed with best-effort compatibility."
        );
        safeThis->repaint();
    });
}

//==============================================================================
// PromptPanel::Listener
void MainComponent::generateRequested(const juce::String& prompt)
{
    // Prevent duplicate generation requests
    if (appState.isGenerating())
    {
        DBG("Generation already in progress, ignoring request");
        return;
    }
    
    if (ensureBackendConnected("Generate"))
    {
        if (visualizationPanel)
            visualizationPanel->clearRepairedHighlight();

        juce::String effectivePrompt = prompt.trim();
        if (effectivePrompt.isEmpty() && promptPanel)
        {
            syncPromptPanelContextForSynthesis();
            effectivePrompt = promptPanel->synthesizeDefaultPromptIfEmpty();
        }

        GenerationRequest request;
        request.generateRequestId();
        request.prompt = effectivePrompt;
        request.genre = currentGenre;  // Pass genre from GenreSelector
        int effectiveBpm = appState.getBPM();
        {
            // If user explicitly typed a BPM in the prompt (e.g. "96 bpm"), respect it over the passive Transport BPM
            auto lowerPrompt = effectivePrompt.toLowerCase();
            int searchPos = 0;
            while (searchPos < lowerPrompt.length())
            {
                const int bpmIdx = lowerPrompt.indexOf(searchPos, "bpm");
                if (bpmIdx < 0)
                    break;
                const bool afterOk = (bpmIdx + 3 >= lowerPrompt.length())
                    || !juce::CharacterFunctions::isLetterOrDigit(lowerPrompt[bpmIdx + 3]);
                int endNum = bpmIdx - 1;
                while (endNum >= 0 && juce::CharacterFunctions::isWhitespace(lowerPrompt[endNum]))
                    --endNum;
                int startNum = endNum;
                while (startNum >= 0 && juce::CharacterFunctions::isDigit(lowerPrompt[startNum]))
                    --startNum;
                ++startNum;
                const bool beforeOk = (startNum <= 0)
                    || !juce::CharacterFunctions::isLetterOrDigit(lowerPrompt[startNum - 1]);
                if (afterOk && beforeOk && startNum <= endNum)
                {
                    const int parsedBpm = lowerPrompt.substring(startNum, endNum + 1).getIntValue();
                    if (parsedBpm >= 40 && parsedBpm <= 240)
                    {
                        effectiveBpm = parsedBpm;
                        break;
                    }
                }
                searchPos = bpmIdx + 3;
            }
        }
        request.bpm = effectiveBpm;
        request.bars = appState.getDurationBars();
        request.numTakes = appState.getNumTakes();
        request.renderAudio = true;
        if (promptPanel != nullptr)
        {
            request.plannerProvider = promptPanel->getSelectedPlannerProviderId();
            request.plannerProviderLabel = promptPanel->getSelectedPlannerProviderDisplayName();
        }

        if (effectivePrompt.isNotEmpty())
        {
            currentSongPrompt = effectivePrompt;
            appState.setPrompt(currentSongPrompt);
        }
        if (currentGenre.trim().isNotEmpty() && !currentGenre.trim().equalsIgnoreCase("auto"))
            currentSongGenre = currentGenre.trim();

        auto outputDir = resolveDefaultOutputDir();
        request.outputDir = outputDir.getFullPathName();
        appendGenerateLog(outputDir, request.requestId, request.prompt);

        lastRequestWasRegeneration = false;
        preferLiveMixBeforeRegeneration = false;
        generationStatus = GenerationStatus::RequestSent;
        generationRequestId = request.requestId;
        generationTaskId.clear();
        jsonRpcPollInFlight = false;
        lastJsonRpcPollMs = 0;
        jsonRpcMissingResultPolls = 0;
        generationRequestTime = juce::Time::getCurrentTime();
        
        // Include reference URL if an analysis was performed
        if (appState.hasAnalyzedReference())
        {
            request.referenceUrl = appState.getPendingReferenceUrl();
            DBG("MainComponent: Including reference URL in generation: " << request.referenceUrl);
        }

        // Apply-once per-request overrides (sent via options) + Slice 6.5 PromptPanel duration/vocal_pocket options
        {
            juce::DynamicObject::Ptr mergedOptions = new juce::DynamicObject();
            if (promptPanel)
            {
                const auto panelOpts = promptPanel->buildGenerationOptionsVar();
                if (auto* panelObj = panelOpts.getDynamicObject())
                {
                    for (const auto& prop : panelObj->getProperties())
                        mergedOptions->setProperty(prop.name, prop.value);
                }
            }

            if (nextGenerateOverrides.isObject())
            {
                if (auto* obj = nextGenerateOverrides.getDynamicObject())
                {
                    for (const auto& prop : obj->getProperties())
                        mergedOptions->setProperty(prop.name, prop.value);

                    // If duration_bars provided, keep the legacy bars field aligned for this request.
                    if (obj->hasProperty("duration_bars"))
                        request.bars = (int) obj->getProperty("duration_bars");
                }

                // Clear after one use
                nextGenerateOverrides = juce::var();
                updateControlsNextOverridesUi();
            }

            if (mergedOptions->hasProperty("duration_seconds"))
                request.durationSeconds = (double) mergedOptions->getProperty("duration_seconds");
            if (mergedOptions->hasProperty("explicit_duration"))
                request.explicitDuration = (bool) mergedOptions->getProperty("explicit_duration");
            if (mergedOptions->hasProperty("vocal_pocket"))
                request.vocalPocket = (bool) mergedOptions->getProperty("vocal_pocket");

            if (!mergedOptions->getProperties().isEmpty())
                request.options = juce::var(mergedOptions.get());
        }

        // Slice 6.5: Forward active Role-Slot Genre Mix recipe if configured in GenreSelector
        if (genreSelector && genreSelector->hasActiveGenreMix())
            request.genreMixJson = genreSelector->getActiveGenreMixJson();
        
        // Collect instrument paths from loaded tracks
        auto& projectState = appState.getProjectState();
        auto mixerNode = projectState.getMixerNode();
        
        for (const auto& child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(child))
            {
                juce::String instrumentPath = child.getProperty(Project::IDs::path).toString();
                if (instrumentPath.isNotEmpty())
                {
                    request.instrumentPaths.add(instrumentPath);
                    DBG("Adding instrument to generation: " << instrumentPath);
                }
            }
        }
        
        // Also get currently selected instrument if any
        if (instrumentBrowser)
        {
            const InstrumentInfo* selected = instrumentBrowser->getSelectedInstrument();
            if (selected && selected->absolutePath.isNotEmpty())
            {
                // Avoid duplicates
                if (!request.instrumentPaths.contains(selected->absolutePath))
                {
                    request.instrumentPaths.add(selected->absolutePath);
                    DBG("Adding selected instrument to generation: " << selected->absolutePath);
                }
            }
        }
        
        oscBridge->sendGenerate(request);
        appState.setGenerating(true);
    }
}

void MainComponent::cancelRequested()
{
    if (oscBridge)
    {
        oscBridge->sendCancel();
    }
    
    // Notify listeners about the cancellation (treated as an error for UI reset purposes)
    appState.notifyGenerationError("Cancelled by user");
    
    // Reset generating state immediately on user cancel
    appState.setGenerating(false);
    lastRequestWasRegeneration = false;
    preferLiveMixBeforeRegeneration = false;
    pendingTargetedRegen = false;
    pendingRegenTracks.clear();
    pendingRegenSections.clear();
    if (visualizationPanel)
        visualizationPanel->clearRegeneratingHighlight();
    currentStatus = "Generation cancelled";
    generationStatus = GenerationStatus::Cancelled;
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]()
    {
        if (safeThis != nullptr)
            safeThis->repaint();
    });
}

void MainComponent::sponsorClicked(const juce::String& url,
                                   const juce::String& slotId,
                                   const juce::String& sponsorName)
{
    juce::ignoreUnused(slotId);
    if (visualizationPanel != nullptr)
        visualizationPanel->openUrlInBrowserTab(url, sponsorName);

    currentStatus = "Generating in background... (click status pill to expand)";
    if (!isNeuralStemGenerating)
        neuralStemPulseStartMs = juce::Time::getMillisecondCounterHiRes();

    if (!statusBarRightBounds.isEmpty())
        repaint(statusBarRightBounds);
    else
        repaint();
}

void MainComponent::overlayMinimizedToStatusBar()
{
    if (appState.isGenerating())
        currentStatus = "Generating in background... (click status pill to expand)";
    if (!isNeuralStemGenerating)
        neuralStemPulseStartMs = juce::Time::getMillisecondCounterHiRes();

    if (!statusBarRightBounds.isEmpty())
        repaint(statusBarRightBounds);
    else
        repaint();
}

void MainComponent::agentChatRequested(const AgentChatRequest& request)
{
    if (!oscBridge || !serverConnected)
        return;

    AgentChatRequest enriched = request;
    if (enriched.genre.isEmpty())
        enriched.genre = currentGenre;
    if (enriched.bpm <= 0)
        enriched.bpm = appState.getBPM();
    if (enriched.sessionContext.attached)
    {
        if (enriched.sessionContext.genre.isEmpty())
            enriched.sessionContext.genre = currentGenre;
        if (enriched.sessionContext.bpm <= 0)
            enriched.sessionContext.bpm = appState.getBPM();
        if (enriched.sessionContext.key.isEmpty())
            enriched.sessionContext.key = appState.getKey();
    }
    oscBridge->sendAgentChat(enriched);
}

void MainComponent::agentCancelRequested(const juce::String& requestId)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentCancel(requestId);
}

void MainComponent::agentSettingsGetRequested()
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentSettingsGet();
}

void MainComponent::agentSettingsUpdateRequested(const juce::String& patchJson)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentSettingsUpdate(patchJson);
}

void MainComponent::agentUsageGetRequested()
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentUsageGet();
}

void MainComponent::agentUsageResetRequested(const juce::String& hostId)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentUsageReset(hostId);
}

void MainComponent::agentMemoryGetRequested(const juce::String& projectId)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentMemoryGet(projectId);
}

void MainComponent::agentMemoryFeedbackRequested(const juce::String& feedbackJson)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentMemoryFeedback(feedbackJson);
}

void MainComponent::agentProviderProbeRequested(const juce::String& providerId)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentProviderProbe(providerId);
}

void MainComponent::agentProviderLoginRequested(const juce::String& providerId, const juce::String& methodId)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentProviderLogin(providerId, methodId);
}

void MainComponent::agentProviderKeySetRequested(const juce::String& providerId, const juce::String& apiKey)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentProviderKeySet(providerId, apiKey);
}

void MainComponent::agentProviderKeyDeleteRequested(const juce::String& providerId)
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentProviderKeyDelete(providerId);
}

void MainComponent::agentRegistryGetRequested()
{
    if (oscBridge && serverConnected)
        oscBridge->sendAgentRegistryGet();
}

void MainComponent::agentApplyParametersRequested(int bpm, const juce::String& genre, bool undoable)
{
    juce::ignoreUnused(undoable);
    const juce::String effectiveGenre = genre.isNotEmpty() ? genre : currentGenre;
    appState.applyGenerationParameters(bpm, effectiveGenre);

    if (bpm >= 40 && bpm <= 240)
    {
        applyRuntimeBpmChange(bpm, false);
        if (transportBar)
            transportBar->setBPM(bpm, false);
    }

    if (genre.isNotEmpty())
    {
        currentGenre = genre;
        if (genreSelector)
            genreSelector->setSelectedGenre(genre);
    }
}

void MainComponent::agentApplyDawActionsRequested(const std::vector<DawActionSpec>& actions,
                                                  const juce::String& transactionName)
{
    if (actions.empty())
        return;

    const auto result = Project::DawToolExecutor::executeBatch(appState, actions, transactionName);

    if (result.bpmChanged && result.newBpm >= 40 && result.newBpm <= 240)
    {
        applyRuntimeBpmChange(result.newBpm, true);
        if (transportBar)
            transportBar->setBPM(result.newBpm, false);
    }

    if (result.genreChanged && result.newGenre.isNotEmpty())
    {
        currentGenre = result.newGenre;
        if (genreSelector)
            genreSelector->setSelectedGenre(result.newGenre);
        if (visualizationPanel)
            visualizationPanel->setGenre(result.newGenre);
    }

    if (result.fxChanged)
    {
        if (fxChainPanel)
            fxChainPanel->loadFromProjectState();
        syncAllLiveFxChainsToEngine();
        if (oscBridge && serverConnected)
            oscBridge->sendFXChain(appState.getProjectState().getAllFXChainsJSON());
    }

    if (result.midiChanged)
    {
        scheduleProjectMidiSync();
        if (visualizationPanel)
            visualizationPanel->refreshArrangementView();
    }

    if (result.hasSandboxScript && visualizationPanel)
    {
        if (!browserPoppedOut)
            visualizationPanel->showBrowserTab();
        else if (browserWindow)
            browserWindow->toFront(true);

        if (auto* browser = visualizationPanel->getStudioBrowserComponent())
        {
            browser->runSandboxScript(result.sandboxScriptTitle,
                                      result.sandboxScriptBody,
                                      result.sandboxTimeoutSeconds);
        }
    }

    if (result.appliedCount > 0)
    {
        if (result.hasSandboxScript && result.appliedCount == 1)
        {
            currentStatus = "Dispatched sandbox script -> " + result.sandboxScriptTitle;
        }
        else
        {
            currentStatus = "Applied " + juce::String(result.appliedCount)
                + (result.appliedCount == 1 ? " DAW action" : " DAW actions")
                + " (Ctrl+Z to undo)";
            if (result.masteringPresetChanged && result.masteringPreset.isNotEmpty())
                currentStatus += " | Mastering: " + result.masteringPreset;
            if (result.hasSandboxScript && result.sandboxScriptTitle.isNotEmpty())
                currentStatus += " | Sandbox: " + result.sandboxScriptTitle;
        }
    }
    else if (!result.rejectedReasons.isEmpty())
    {
        currentStatus = "DAW actions skipped: " + result.rejectedReasons[0];
    }
    repaint();
}

void MainComponent::agentUndoRequested()
{
    appState.getProjectState().undo();
    Project::DawToolExecutor::syncAppStateFromProjectState(appState);

    const int restoredBpm = juce::jlimit(40, 240, appState.getBPM());
    applyRuntimeBpmChange(restoredBpm, true);
    if (transportBar)
        transportBar->setBPM(restoredBpm, false);
    if (visualizationPanel)
        visualizationPanel->refreshArrangementView();

    const auto restoredGenre = appState.getGenre();
    if (restoredGenre.isNotEmpty())
    {
        currentGenre = restoredGenre;
        if (genreSelector)
            genreSelector->setSelectedGenre(restoredGenre);
        if (visualizationPanel)
            visualizationPanel->setGenre(restoredGenre);
    }

    if (fxChainPanel)
        fxChainPanel->loadFromProjectState();
    syncAllLiveFxChainsToEngine();
    if (oscBridge && serverConnected)
        oscBridge->sendFXChain(appState.getProjectState().getAllFXChainsJSON());

    scheduleProjectMidiSync();
    currentStatus = "Undid last Apollo Agent action";
    repaint();
}

void MainComponent::sidebarCollapseToggled(bool collapsed)
{
    juce::ignoreUnused(collapsed);
    resized();
    repaint();
}

void MainComponent::onAgentStreamChunkReceived(const AgentStreamChunk& chunk)
{
    if (promptPanel)
        promptPanel->appendAgentStreamChunk(chunk);
}

void MainComponent::onAgentReplyReceived(const AgentChatReply& reply)
{
    // Agency Modes are enforced inside PromptPanel::applyAgentReplyOnMessageThread:
    // - Ask: never auto-mutates transport/BPM/genre; requires explicit confirmation
    // - 1-Click: renders clickable action cards (e.g. Set BPM / Generate This) without silent mutation
    // - Auto: calls agentApplyParametersRequested (single undoable transaction) + surfaces Undo Auto
    if (promptPanel)
        promptPanel->appendAgentReply(reply);
}

void MainComponent::onAgentProvidersReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateProvidersFromJson(json);
}

void MainComponent::onAgentSettingsReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateAgentSettingsFromJson(json);
}

void MainComponent::onAgentUsageReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateAgentUsageFromJson(json);
}

void MainComponent::onAgentMemoryReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateAgentMemoryFromJson(json);
}

void MainComponent::onAgentProviderProbeReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateAgentProviderProbeFromJson(json);
}

void MainComponent::onAgentProviderLoginReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateAgentProviderLoginFromJson(json);
}

void MainComponent::onAgentRegistryReceived(const juce::String& json)
{
    if (promptPanel)
        promptPanel->updateAgentRegistryFromJson(json);
}

void MainComponent::onAgentBrowserInfoReceived(const juce::String& json)
{
    if (visualizationPanel)
    {
        if (auto* browser = visualizationPanel->getStudioBrowserComponent())
            browser->updateBrowserInfoFromJson(json);
    }
}

//==============================================================================
// VisualizationPanel::Listener
void MainComponent::fileSelected(const juce::File& file)
{
    songLoadEpoch.fetch_add(1, std::memory_order_acq_rel);

    if (file.hasFileExtension(".mmg"))
    {
        if (!appState.loadProject(file))
        {
            currentStatus = "Failed to open project: " + file.getFileName();
            repaint();
        }
        return;
    }

    // Suppress queued ProjectState note-add sync callbacks triggered by VisualizationPanel::loadMidiFile
    // so they never re-export stripped MIDI back over AudioEngine or clear the mastered WAV reference.
    juce::ScopedValueSetter<bool> autoLiveMixGuard(suppressAutoLiveMixSwitch, true);
    suppressProjectMidiSync = true;
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis != nullptr)
        {
            safeThis->suppressProjectMidiSync = false;
            safeThis->appState.markClean();
        }
    });

    if (file.hasFileExtension(".wav;.wave;.aiff;.aif;.flac;.mp3;.ogg"))
    {
        if (audioEngine.loadAudioFile(file))
        {
            const auto siblingMidi = file.withFileExtension(".mid");
            appState.setGeneratedFiles(siblingMidi.existsAsFile() ? siblingMidi : juce::File(), file);
            currentSongPrompt.clear();
            currentSongGenre.clear();
            currentSongKey.clear();
            currentSongMode.clear();
            if (siblingMidi.existsAsFile())
            {
                currentSongMidiPath = siblingMidi.getFullPathName();
                int hydratedBpm = 0;
                hydrateSongContextFromMidiFile(siblingMidi,
                                               currentSongPrompt,
                                               currentSongGenre,
                                               currentSongKey,
                                               currentSongMode,
                                               nullptr,
                                               &hydratedBpm);
                if (currentSongKey.isNotEmpty())
                    appState.setKey(currentSongKey);
                if (currentSongGenre.isNotEmpty())
                    appState.setGenre(currentSongGenre);
                if (hydratedBpm >= 40 && hydratedBpm <= 240)
                {
                    audioEngine.setNativeBpm((double)hydratedBpm);
                    appState.setBPMAndReference(hydratedBpm);
                    if (transportBar)
                        transportBar->setBPM(hydratedBpm, false);
                    if (visualizationPanel)
                        visualizationPanel->setBPM(hydratedBpm);
                    if (timelineComponent)
                        timelineComponent->setBPM(hydratedBpm);
                }
            }
            else
            {
                currentSongMidiPath.clear();
            }
            promptSnapshotAtSongLoad = promptPanel ? promptPanel->getPromptText().trim() : juce::String();
            genreSnapshotAtSongLoad = currentGenre.trim();
            currentStatus = "Loaded audio file/reference: " + file.getFileName();
            if (visualizationPanel)
            {
                visualizationPanel->setGenerationResultSummary(
                    "Audio reference",
                    file.getFileName(),
                    {},
                    {},
                    "Loaded audio file directly from Files");
            }
        }
        else
        {
            currentStatus = "Failed to load audio file: " + file.getFileName();
        }
    }
    else if (file.hasFileExtension(".mid;.midi"))
    {
        // Clear previous song's context before hydrating metadata for the newly selected file
        currentSongPrompt.clear();
        currentSongGenre.clear();
        currentSongKey.clear();
        currentSongMode.clear();
        currentSongMidiPath = file.getFullPathName();

        // Hydrate saved metadata from project_metadata.json (current / generation_history),
        // sibling *_render_report.json, and canonical filename fallback.
        GenerationResult hydrated;
        hydrated.midiPath = file.getFullPathName();
        hydrated.genre = currentGenre;

        hydrateSongContextFromMidiFile(file,
                                       currentSongPrompt,
                                       currentSongGenre,
                                       currentSongKey,
                                       currentSongMode,
                                       &hydrated);
        if (currentSongKey.isNotEmpty())
            appState.setKey(currentSongKey);
        promptSnapshotAtSongLoad = promptPanel ? promptPanel->getPromptText().trim() : juce::String();
        genreSnapshotAtSongLoad = currentGenre.trim();

        const auto rendererBadge = compactRendererBadgeText(hydrated.rendererPath);
        const auto stageBadge = hydrated.orchestralStagePresetResolved;

        // Restore sample & patch preview bindings + smart catalog role routing for MIDI fallback
        applyGeneratedInstrumentSamples(hydrated);
        applyGeneratedInstrumentPatchSubset(hydrated);
        applyCatalogRoleRoutingForMidiTracks(hydrated.genre.isNotEmpty() ? hydrated.genre : currentGenre);

        // Sync native song BPM to AudioEngine, Transport slider, and grids
        {
            double songBpm = audioEngine.getMidiPlayer().getBPM();
            if (songBpm <= 0.0)
                songBpm = (double)appState.getBPM();
            const int roundedBpm = juce::jlimit(40, 240, (int)std::round(songBpm));
            audioEngine.setNativeBpm(songBpm);
            if (currentSongGenre.isNotEmpty())
                appState.setGenre(currentSongGenre);
            appState.setBPMAndReference(roundedBpm);
            if (transportBar)
                transportBar->setBPM(roundedBpm, false);
            if (visualizationPanel)
                visualizationPanel->setBPM(roundedBpm);
            if (timelineComponent)
                timelineComponent->setBPM(roundedBpm);
            appState.notifySessionContextChanged();
        }

        // Replace raw multi-take MIDI in AudioEngine with clean active-take comped MIDI
        // so Live Mix plays ONLY active takes (never stacked _Take_N tracks).
        if (appState.getProjectState().hasAnyTakes())
            audioEngine.loadMidiData(appState.getProjectState().exportCompedMidiFile());

        // Prefer the sibling mastered WAV for authentic playback while keeping MIDI loaded in Arrange/Piano Roll
        const auto siblingAudio = findSiblingMasteredAudioForMidi(file);
        if (siblingAudio.existsAsFile() && audioEngine.loadAudioFile(siblingAudio))
        {
            appState.setGeneratedFiles(file, siblingAudio);
            currentStatus = "Loaded backend mastered reference: " + siblingAudio.getFileNameWithoutExtension();
            if (visualizationPanel)
            {
                visualizationPanel->setGenerationResultSummary(
                    "Backend mastered reference",
                    siblingAudio.getFileName(),
                    rendererBadge,
                    stageBadge,
                    "Loaded from Files with original mastered WAV & Arrange tracks");
            }
        }
        else
        {
            appState.setGeneratedFiles(file, juce::File());
            currentStatus = "Loaded dry/unmastered MIDI preview/fallback: " + file.getFileName()
                            + " (no live FX/mastering)";
            if (visualizationPanel)
            {
                visualizationPanel->setGenerationResultSummary(
                    "Dry MIDI fallback",
                    file.getFileName(),
                    rendererBadge,
                    stageBadge,
                    "No sibling mastered WAV found; playing dry MIDI preview");
            }
        }
    }
    else
    {
        currentStatus = "Loaded: " + file.getFileName();
    }

    {
        const auto sections = extractSongSectionsForCritique(nullptr);
        if (promptPanel)
        {
            promptPanel->setSongSectionsForCritique(sections);
            promptPanel->syncSongTracksForCritiqueFromProjectState();
        }
        if (visualizationPanel)
        {
            visualizationPanel->setSongSections(sections);
            visualizationPanel->clearHighlightedSections();
        }
    }
    syncPromptPanelContextForSynthesis();
    if (mixerComponent)
        mixerComponent->syncTracksFromProjectNow();
    appState.getProjectState().setPreferLiveMix(audioEngine.isPreferLiveTracksMix());
    syncPlaybackModeAndSafetyRamp(false);

    if (file.hasFileExtension(".wav;.wave;.aiff;.aif;.flac;.mp3;.ogg"))
    {
        // Standalone audio file reference: never leave stale Take Lanes open from a prior song
        hasAuditionBackupMidi = false;
        takeCompSnapshots.clear();
        if (takeLanePanel)
            takeLanePanel->clearAllTakes();
        if (bottomPanelVisible && currentBottomTool == 5)
        {
            bottomPanelVisible = false;
            currentBottomTool = 0;
            if (takeLanePanel)
                takeLanePanel->setVisible(false);
        }
        if (visualizationPanel)
            visualizationPanel->setTakesToggleAvailable(false, false);
        resized();
    }
    else
    {
        syncTakeLanesForCurrentProject({}, true);
    }

    juce::MessageManager::callAsync([safeThis]()
    {
        if (safeThis != nullptr)
            safeThis->repaint();
    });
}

void MainComponent::analyzeFileRequested(const juce::File& file)
{
    masteringReferenceAnalysisPending = false;

    if (!ensureBackendConnected("Analyze"))
        return;

    currentStatus = "Analyzing: " + file.getFileName();
    oscBridge->sendAnalyzeFile(file, false);
    repaint();
}

void MainComponent::onGenerationAcknowledged(const juce::String& requestId, const juce::String& taskId)
{
    if (generationRequestId.isNotEmpty() && requestId.isNotEmpty() && requestId != generationRequestId)
        return;

    generationStatus = GenerationStatus::Acknowledged;
    generationAckTime = juce::Time::getCurrentTime();
    if (taskId.isNotEmpty())
        generationTaskId = taskId;
    repaint();
}

void MainComponent::regenerateRequested(int startBar, int endBar, const juce::StringArray& tracks)
{
    dispatchTargetedSectionRegenerate(startBar, endBar, tracks, {});
}

void MainComponent::revertLastRegeneration()
{
    if (!preRegenSnapshot.valid)
        return;

    const PreRegenSnapshot snap = preRegenSnapshot;
    preRegenSnapshot = PreRegenSnapshot{};

    if (!snap.prevMidiFile.existsAsFile() && !snap.prevAudioFile.existsAsFile())
    {
        currentStatus = "Cannot revert regeneration - previous MIDI/WAV files no longer exist";
        repaint();
        return;
    }

    audioEngine.stop();
    songLoadEpoch.fetch_add(1, std::memory_order_acq_rel);

    if (visualizationPanel)
        visualizationPanel->clearRepairedHighlight();

    juce::ScopedValueSetter<bool> autoLiveMixGuard(suppressAutoLiveMixSwitch, true);
    suppressProjectMidiSync = true;
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis != nullptr)
        {
            safeThis->suppressProjectMidiSync = false;
            safeThis->appState.markClean();
        }
    });

    currentSongGenre = snap.prevGenre;
    currentSongKey = snap.prevKey;
    currentSongMode = snap.prevMode;
    currentSongPrompt = snap.prevPrompt;
    currentSongMidiPath = snap.prevMidiFile.existsAsFile()
        ? snap.prevMidiFile.getFullPathName()
        : juce::String();
    if (currentSongGenre.isNotEmpty())
        appState.setGenre(currentSongGenre);
    if (currentSongKey.isNotEmpty())
        appState.setKey(currentSongKey);

    if (snap.prevBpm > 0)
    {
        const int clampedBpm = juce::jlimit(40, 240, snap.prevBpm);
        audioEngine.setNativeBpm((double)clampedBpm);
        appState.setBPM(clampedBpm);
        appState.setBPMAndReference(clampedBpm);
        if (transportBar)
            transportBar->setBPM(clampedBpm, false);
        if (visualizationPanel)
            visualizationPanel->setBPM(clampedBpm);
        if (timelineComponent)
            timelineComponent->setBPM(clampedBpm);
    }

    appState.setGeneratedFiles(snap.prevMidiFile, snap.prevAudioFile);

    if (snap.prevMidiFile.existsAsFile())
    {
        audioEngine.loadMidiFile(snap.prevMidiFile);
        if (visualizationPanel)
            visualizationPanel->loadMidiFile(snap.prevMidiFile);
        const juce::String routeGenre = currentSongGenre.trim().isNotEmpty()
            ? currentSongGenre.trim()
            : (appState.getGenre().trim().isNotEmpty() ? appState.getGenre().trim() : currentGenre.trim());
        applyCatalogRoleRoutingForMidiTracks(routeGenre);
        if (appState.getProjectState().hasAnyTakes())
            audioEngine.loadMidiData(appState.getProjectState().exportCompedMidiFile());
    }

    if (snap.prevAudioFile.existsAsFile())
        audioEngine.loadAudioFile(snap.prevAudioFile);

    const juce::String statusMsg = "Reverted regeneration - restored previous MIDI & Master WAV";
    setPlaybackMixMode(snap.prevPreferLiveMix, statusMsg, false);
    appState.notifySessionContextChanged();
    if (transportBar)
        transportBar->showTransientStatus(statusMsg, AppColours::success);
    if (visualizationPanel)
        visualizationPanel->refreshRecentFiles();
}

void MainComponent::dispatchTargetedSectionRegenerate(int startBar,
                                                      int endBar,
                                                      const juce::StringArray& tracks,
                                                      const juce::String& critiquePromptOverride,
                                                      const juce::StringArray& sectionNames)
{
    DBG("MainComponent: Regenerate requested bars " << startBar << "-" << endBar);

    if (appState.isGenerating())
    {
        DBG("Generation/regeneration already in progress, ignoring request");
        return;
    }

    if (!ensureBackendConnected("Regenerate"))
    {
        if (visualizationPanel)
            visualizationPanel->clearRegeneratingHighlight();
        return;
    }

    const int safeStart = juce::jmax(0, startBar);
    const int safeEnd = juce::jmax(safeStart + 1, endBar);

    {
        RegenerationRequest request;
        request.generateRequestId();
        request.startBar = safeStart;
        request.endBar = safeEnd;
        request.tracks = tracks;
        request.seedStrategy = "new";
        
        // Pass user's active prompt, BPM, key, mode, and genre choices.
        // Only treat PromptPanel text as an override if the user edited it after loading
        // the current song; otherwise preserve the loaded song's hydrated prompt & genre.
        juce::String typedPrompt;
        juce::String negativePrompt;
        if (promptPanel)
        {
            typedPrompt = promptPanel->getPromptText().trim();
            negativePrompt = promptPanel->getNegativePromptText().trim();
        }
        const bool userTypedNewPrompt = typedPrompt.isNotEmpty()
            && !typedPrompt.equalsIgnoreCase(promptSnapshotAtSongLoad.trim())
            && !typedPrompt.equalsIgnoreCase(currentSongPrompt.trim());

        juce::String activePrompt = userTypedNewPrompt
            ? typedPrompt
            : (currentSongPrompt.trim().isNotEmpty() ? currentSongPrompt.trim() : typedPrompt);
        if (activePrompt.isEmpty() && promptPanel)
            activePrompt = promptPanel->getCombinedPrompt().trim();
        if (activePrompt.isEmpty())
            activePrompt = appState.getPrompt().trim();

        const juce::String cleanCritique = critiquePromptOverride
            .replace("\r\n", " ")
            .replace("\r", " ")
            .replace("\n", " ")
            .trim()
            .substring(0, 400);
        if (cleanCritique.isNotEmpty())
        {
            activePrompt = activePrompt.isNotEmpty()
                ? (activePrompt + " | Critique repair: " + cleanCritique)
                : cleanCritique;
        }
        if (negativePrompt.isNotEmpty() && !activePrompt.containsIgnoreCase("negative prompt:"))
            activePrompt += " negative prompt: " + negativePrompt;
        request.prompt = activePrompt;

        request.bpm = appState.getBPM();
        request.key = currentSongKey.trim().isNotEmpty()
            ? currentSongKey.trim()
            : appState.getKey().trim();
        request.mode = currentSongMode.trim();

        const bool userChangedGenreAfterSongLoad = currentGenre.trim().isNotEmpty()
            && !currentGenre.trim().equalsIgnoreCase(genreSnapshotAtSongLoad.trim());
        const bool hasExplicitSelectedGenre = userChangedGenreAfterSongLoad
            && !currentGenre.trim().equalsIgnoreCase("auto")
            && !currentGenre.trim().equalsIgnoreCase("auto-detect")
            && !currentGenre.trim().equalsIgnoreCase("auto_detect");
        if (hasExplicitSelectedGenre)
            request.genre = currentGenre.trim();
        else if (!userTypedNewPrompt && currentSongGenre.trim().isNotEmpty() && !currentSongGenre.trim().equalsIgnoreCase("auto"))
            request.genre = currentSongGenre.trim();
        else if (!userChangedGenreAfterSongLoad)
            request.genre = "auto";
        else
            request.genre = currentGenre.trim();

        // Build extraOptions with source_midi (for true bar-range splicing), output_dir,
        // active track instruments, and any armed overrides.
        juce::DynamicObject::Ptr mergedOptions = new juce::DynamicObject();
        auto outputDir = resolveDefaultOutputDir();
        mergedOptions->setProperty("output_dir", outputDir.getFullPathName());
        mergedOptions->setProperty("render_audio", true);
        if (cleanCritique.isNotEmpty())
            mergedOptions->setProperty("critique_markdown", cleanCritique);
        if (currentSongMidiPath.isNotEmpty() && juce::File(currentSongMidiPath).existsAsFile())
            mergedOptions->setProperty("source_midi", currentSongMidiPath);

        juce::Array<juce::var> instPaths;
        juce::StringArray seenInstPaths;
        auto addUniqueInstPath = [&instPaths, &seenInstPaths](const juce::String& pathStr) {
            const auto trimmed = pathStr.trim();
            if (trimmed.isNotEmpty() && !seenInstPaths.contains(trimmed, true))
            {
                seenInstPaths.add(trimmed);
                instPaths.add(trimmed);
            }
        };
        auto mixerNode = appState.getProjectState().getMixerNode();
        for (const auto& child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(child))
            {
                addUniqueInstPath(child.getProperty(Project::IDs::path).toString());
                const auto instId = child.getProperty(Project::IDs::instrumentId).toString();
                if (instId.startsWithIgnoreCase(kSampleInstrumentPrefix))
                    addUniqueInstPath(instId.fromFirstOccurrenceOf(":", false, false));
            }
        }
        if (!instPaths.isEmpty())
            mergedOptions->setProperty("instruments", instPaths);

        // Apply-once per-request overrides (merged on top so explicit overrides win)
        if (nextRegenerateOverrides.isObject())
        {
            if (auto* extraObj = nextRegenerateOverrides.getDynamicObject())
            {
                for (const auto& prop : extraObj->getProperties())
                    mergedOptions->setProperty(prop.name, prop.value);
            }
            nextRegenerateOverrides = juce::var();
            updateControlsNextOverridesUi();
        }
        request.extraOptions = juce::var(mergedOptions.get());

        lastRequestWasRegeneration = true;
        preferLiveMixBeforeRegeneration = audioEngine.isPreferLiveTracksMix();
        preRegenSnapshot = PreRegenSnapshot{};
        preRegenSnapshot.prevMidiFile = appState.getGeneratedMidiFile();
        if (!preRegenSnapshot.prevMidiFile.existsAsFile() && currentSongMidiPath.isNotEmpty())
            preRegenSnapshot.prevMidiFile = juce::File(currentSongMidiPath);
        preRegenSnapshot.prevAudioFile = appState.getGeneratedAudioFile();
        preRegenSnapshot.prevBpm = appState.getBPM();
        preRegenSnapshot.prevGenre = currentSongGenre;
        preRegenSnapshot.prevKey = currentSongKey;
        preRegenSnapshot.prevMode = currentSongMode;
        preRegenSnapshot.prevPrompt = currentSongPrompt;
        preRegenSnapshot.prevPreferLiveMix = preferLiveMixBeforeRegeneration;
        preRegenSnapshot.valid = preRegenSnapshot.prevMidiFile.existsAsFile()
            || preRegenSnapshot.prevAudioFile.existsAsFile();
        pendingTargetedRegen = true;
        pendingRegenStartBar = safeStart;
        pendingRegenEndBar = safeEnd;
        pendingRegenTracks = tracks;
        pendingRegenSections = sectionNames;
        generationStatus = GenerationStatus::RequestSent;
        generationRequestId = request.requestId;
        generationTaskId.clear();
        jsonRpcPollInFlight = false;
        lastJsonRpcPollMs = 0;
        jsonRpcMissingResultPolls = 0;
        generationRequestTime = juce::Time::getCurrentTime();

        const juce::String sectionDesc = sectionNames.isEmpty()
            ? juce::String("section")
            : sectionNames.joinIntoString(", ");
        const juce::String tracksBracket = tracks.isEmpty()
            ? juce::String(" [All Tracks]")
            : (" [" + tracks.joinIntoString(", ") + "]");
        const juce::String regenLabel = "Regenerating " + sectionDesc
            + " (bars " + juce::String(safeStart + 1) + "-" + juce::String(safeEnd) + ")"
            + tracksBracket + "...";

        if (visualizationPanel)
            visualizationPanel->setRegeneratingHighlight(safeStart, safeEnd, tracks, true);
        
        oscBridge->sendRegenerate(request);
        appState.setGenerating(true);

        // Immediately push crisp progress state so ProgressOverlay & status banner show exact bars/tracks
        GenerationProgress initProg;
        initProg.progress = 0.05f;
        initProg.stepName = "Regenerating Section";
        initProg.message = regenLabel;
        appState.notifyGenerationProgress(initProg);
        
        currentStatus = regenLabel;
        if (transportBar)
            transportBar->showTransientStatus(regenLabel, AppColours::primary);
        if (promptPanel)
            promptPanel->showStatusNotice("Regenerating", regenLabel);
        repaint();
    }
}

void MainComponent::controlsApplyNextRequestRequested(const juce::var& overrides, ControlsPanel::NextScope scope)
{
    if (scope == ControlsPanel::NextScope::GenerateOnly)
    {
        nextGenerateOverrides = overrides;
    }
    else if (scope == ControlsPanel::NextScope::RegenerateOnly)
    {
        nextRegenerateOverrides = overrides;
    }
    else
    {
        nextGenerateOverrides = overrides;
        nextRegenerateOverrides = overrides;
    }

    updateControlsNextOverridesUi();
    currentStatus = "Armed overrides for next request";
    repaint();
}

void MainComponent::controlsClearNextRequestRequested()
{
    nextGenerateOverrides = juce::var();
    nextRegenerateOverrides = juce::var();

    updateControlsNextOverridesUi();
    currentStatus = "Cleared next-request overrides";
    repaint();
}

void MainComponent::updateControlsNextOverridesUi()
{
    if (!controlsWindow)
        return;

    if (auto* panel = controlsWindow->getControlsPanel())
    {
        const bool gen = nextGenerateOverrides.isObject();
        const bool regen = nextRegenerateOverrides.isObject();
        panel->setNextOverridesIndicator(gen, regen);
    }
}

//==============================================================================
// MasteringSuitePanel::Listener implementation
void MainComponent::masteringSettingsChanged(MasteringSuitePanel* /*panel*/)
{
    // Handle mastering UI-only settings changes
    currentStatus = "Mastering UI settings changed locally only; no backend apply path is wired and live preview stays dry/unmastered";
    repaint();
}

void MainComponent::applyMasteringRequested(const juce::String& processorType, const juce::var& settings)
{
    DBG("Mastering process requested: " << processorType << " with settings: " << juce::JSON::toString(settings));

    juce::ignoreUnused(processorType, settings);

    currentStatus = "Mastering apply unavailable: no backend action is wired and live preview stays dry/unmastered";
    repaint();
}

void MainComponent::analyzeReferenceRequested(const juce::File& file)
{
    masteringReferenceAnalysisPending = false;

    if (!ensureBackendConnected("Analyze reference"))
    {
        if (masteringSuitePanel)
            masteringSuitePanel->setReferenceAnalysisFailure("Backend unavailable. Reference Analyze needs the server connection.");
        return;
    }
    
    DBG("Reference analysis requested for: " << file.getFullPathName());

    masteringReferenceAnalysisPending = true;
    if (masteringSuitePanel)
        masteringSuitePanel->setReferenceAnalysisPending(file.getFileName());

    currentStatus = "Analyzing reference hints: " + file.getFileName();
    oscBridge->sendAnalyzeFile(file, false);
    repaint();
}

void MainComponent::separateStemsRequested(const juce::File& file)
{
    DBG("Stem separation requested for: " << file.getFullPathName());

    juce::ignoreUnused(file);

    currentStatus = "Stem separation unavailable: no backend action is wired yet";
    repaint();
}

void MainComponent::trackInstrumentSelected(int trackIndex, const juce::String& instrumentId)
{
    if (appState.getProjectState().isTrackAudio(trackIndex))
        return;

    // Safe editor teardown: ALWAYS close & destroy any open PluginEditorWindow
    // BEFORE unloading or replacing this track's hosted plugin.
    closePluginEditorWindowForTrack(trackIndex, false);

    const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
    const bool isUserAction = !applyingGeneratedInstruments && !suppressAutoLiveMixSwitch;
    DBG("MainComponent: Track " << trackIndex << " (MIDI ch " << audioTrackIndex << ") instrument selected: " << instrumentId);

    if (isUserAction && !mmg::PluginHostManager::isVst3Id(instrumentId))
        appState.getProjectState().clearTrackPluginState(trackIndex);

    // Ensure AudioEngine has enough tracks for generated multi-track songs (0..15)
    while (audioTrackIndex >= 0 && audioEngine.getNumTracks() <= audioTrackIndex)
        audioEngine.addTrack("Track " + juce::String(audioEngine.getNumTracks() + 1));

    if (instrumentId == "mpc_pads")
    {
        audioEngine.loadTrackInstrument(audioTrackIndex, "mpc_pads");
        if (isUserAction)
        {
            const juce::String statusMsg = "Set Track " + juce::String(trackIndex + 1) + " to Sample Pad Track";
            if (audioEngine.hasAudioFileLoaded()
                && audioEngine.hasMidiLoaded()
                && !audioEngine.isPreferLiveTracksMix())
            {
                setPlaybackMixMode(true, statusMsg, false);
            }
            else
            {
                currentStatus = statusMsg;
                repaint();
            }
        }
        return;
    }

    if (isGeneratedMidiProgramInstrumentId(instrumentId))
    {
        auto trackNode = appState.getProjectState().getTrackNode(trackIndex);
        int explicitProgram = -1;
        int explicitBank = 0;
        parseExplicitGmProgramAndBank(trackNode, instrumentId, audioTrackIndex, explicitProgram, explicitBank);
        audioEngine.restoreTrackGmInstrument(audioTrackIndex, explicitProgram, explicitBank);
        const auto gmName = trackNode.isValid()
            ? trackNode.getProperty(Project::IDs::midiInstrumentName).toString()
            : juce::String();
        if (isUserAction)
        {
            const juce::String statusMsg = gmName.isNotEmpty()
                ? ("Restored GM instrument: " + gmName + " on Track " + juce::String(trackIndex + 1))
                : ("Restored GM instrument on Track " + juce::String(trackIndex + 1));
            if (audioEngine.hasAudioFileLoaded()
                && audioEngine.hasMidiLoaded()
                && !audioEngine.isPreferLiveTracksMix())
            {
                setPlaybackMixMode(true, statusMsg + " (Live Mix)", false);
            }
            else
            {
                currentStatus = statusMsg;
                repaint();
            }
        }
        return;
    }

    auto maybeEnableLiveMixForUserInstrument = [this, isUserAction]() {
        if (isUserAction
            && audioEngine.hasAudioFileLoaded()
            && audioEngine.hasMidiLoaded()
            && !audioEngine.isPreferLiveTracksMix())
        {
            setPlaybackMixMode(true, {}, false);
        }
    };

    const auto roleHint = appState.getProjectState().getTrackNode(trackIndex).getProperty(Project::IDs::name).toString().trim();
    const auto genreHint = appState.getGenre();
    auto reconcileTrackId = [this, trackIndex, audioTrackIndex, instrumentId]() {
        if (const auto id = audioEngine.getTrackInstrumentId(audioTrackIndex); id.isNotEmpty() && id != instrumentId)
            if (auto tn = appState.getProjectState().getTrackNode(trackIndex); tn.isValid()) tn.setProperty(Project::IDs::instrumentId, id, nullptr);
    };
    juce::Component::SafePointer<MainComponent> safeThis(this);
    const uint64_t expectedEpoch = songLoadEpoch.load(std::memory_order_acquire);
    
    // Load the instrument for this track
    if (isSampleInstrumentId(instrumentId))
    {
        auto sampleFile = sampleFileFromInstrumentId(instrumentId);
        if (!sampleFile.existsAsFile())
        {
            DBG("MainComponent: Sample instrument missing: " << sampleFile.getFullPathName());
            return;
        }

        if (isUserAction)
        {
            currentStatus = "Loading sample...";
            repaint();
        }

        juce::Thread::launch([safeThis, expectedEpoch, trackIndex, audioTrackIndex, sampleFile, isUserAction]() {
            if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                return;
            safeThis->audioEngine.loadInstrument(audioTrackIndex, sampleFile, sampleFile.getFileNameWithoutExtension());

            if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                return;

            juce::MessageManager::callAsync([safeThis, expectedEpoch, trackIndex, audioTrackIndex, isUserAction, name = sampleFile.getFileNameWithoutExtension()]() {
                if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                    return;
                if (isUserAction)
                {
                    const juce::String statusMsg = "Loaded " + name + " on Track " + juce::String(trackIndex + 1) + " (Live Mix)";
                    if (safeThis->audioEngine.hasAudioFileLoaded()
                        && safeThis->audioEngine.hasMidiLoaded()
                        && !safeThis->audioEngine.isPreferLiveTracksMix())
                    {
                        safeThis->setPlaybackMixMode(true, statusMsg, false);
                    }
                    else
                    {
                        safeThis->currentStatus = statusMsg;
                        safeThis->repaint();
                    }
                    if (!safeThis->audioEngine.isPlaying())
                        safeThis->audioEngine.playNote(audioTrackIndex, 60, 0.70f, 0.28f);
                }
            });
        });
    }
    else if (mmg::ApolloAnalogSynth::isApolloStudioSynthId(instrumentId))
    {
        // Built-in Apollo Studio/Analog DSP synth loads synchronously in <0.1ms (zero thread latency)
        const bool ok = audioEngine.loadTrackInstrument(audioTrackIndex, instrumentId, roleHint, genreHint);
        reconcileTrackId();
        if (ok && isUserAction)
        {
            maybeEnableLiveMixForUserInstrument();
            if (!audioEngine.isPlaying())
                audioEngine.playNote(audioTrackIndex, 60, 0.72f, 0.30f);
            auto* tr = audioEngine.getTrack(audioTrackIndex);
            const juce::String presetName = (tr != nullptr && tr->getInstrumentName().isNotEmpty())
                ? tr->getInstrumentName()
                : instrumentId;
            currentStatus = "Loaded Apollo Analog: " + presetName + " on Track " + juce::String(trackIndex + 1) + " (Live Mix)";
            repaint();
        }
    }
    else if (mmg::PluginHostManager::isVst3Id(instrumentId))
    {
        const bool ok = audioEngine.loadTrackInstrument(audioTrackIndex, instrumentId, roleHint, genreHint);
        reconcileTrackId();
        if (ok && audioEngine.getTrackInstrumentId(audioTrackIndex) == instrumentId)
        {
            if (isUserAction)
            {
                appState.getProjectState().clearTrackPluginState(trackIndex);
                maybeEnableLiveMixForUserInstrument();
                if (!audioEngine.isPlaying())
                    audioEngine.playNote(audioTrackIndex, 60, 0.72f, 0.30f);
                auto* tr = audioEngine.getTrack(audioTrackIndex);
                const juce::String pluginName = (tr != nullptr && tr->getInstrumentName().isNotEmpty())
                    ? tr->getInstrumentName()
                    : instrumentId;
                currentStatus = "Loaded VST3: " + pluginName + " on Track " + juce::String(trackIndex + 1) + " (Live Mix)";
            }
            else
            {
                const juce::String savedState = appState.getProjectState().getTrackPluginStateBase64(trackIndex);
                if (savedState.isNotEmpty())
                    audioEngine.loadTrackPluginStateBase64(audioTrackIndex, savedState);
            }
            repaint();
        }
        else if (isUserAction)
        {
            currentStatus = "Failed to load VST3 plugin: " + instrumentId;
            repaint();
        }
    }
    else if (instrumentId == "default_sine")
    {
        // Reset to simple sine synth (quick operation, no async needed)
        audioEngine.loadTrackInstrument(audioTrackIndex, "");

        // Apply persisted Default Synth settings immediately (so playback matches without selecting tracks).
        applyDefaultSynthSettingsForTrackFromProjectState(trackIndex);
        maybeEnableLiveMixForUserInstrument();
    }
    else
    {
        // Show loading status
        if (isUserAction)
        {
            currentStatus = "Loading instrument...";
            repaint();
        }
        
        // Load instrument asynchronously to avoid blocking UI (cancelled if songLoadEpoch changes)
        juce::Thread::launch([safeThis, expectedEpoch, trackIndex, audioTrackIndex, instrumentId, roleHint, genreHint, isUserAction]() {
            if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                return;
            bool success = safeThis->audioEngine.loadTrackInstrument(audioTrackIndex, instrumentId, roleHint, genreHint);

            if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                return;
            
            // Update UI on message thread
            juce::MessageManager::callAsync([safeThis, expectedEpoch, trackIndex, audioTrackIndex, success, instrumentId, isUserAction]() {
                if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                    return;
                if (const auto id = safeThis->audioEngine.getTrackInstrumentId(audioTrackIndex); id.isNotEmpty() && id != instrumentId)
                    if (auto tn = safeThis->appState.getProjectState().getTrackNode(trackIndex); tn.isValid()) tn.setProperty(Project::IDs::instrumentId, id, nullptr);
                if (success)
                {
                    if (isUserAction)
                    {
                        const juce::String statusMsg = "Loaded instrument on Track " + juce::String(trackIndex + 1) + " (Live Mix)";
                        if (safeThis->audioEngine.hasAudioFileLoaded()
                            && safeThis->audioEngine.hasMidiLoaded()
                            && !safeThis->audioEngine.isPreferLiveTracksMix())
                        {
                            safeThis->setPlaybackMixMode(true, statusMsg, false);
                        }
                        else
                        {
                            safeThis->currentStatus = statusMsg;
                        }
                        if (!safeThis->audioEngine.isPlaying())
                            safeThis->audioEngine.playNote(audioTrackIndex, 60, 0.70f, 0.28f);
                    }
                }
                else
                {
                    if (isUserAction)
                        safeThis->currentStatus = "Failed to load instrument";
                    DBG("Failed to load instrument: " << instrumentId);
                }
                safeThis->repaint();
            });
        });
    }
}

void MainComponent::trackLoadSF2Requested(int trackIndex)
{
    if (appState.getProjectState().isTrackAudio(trackIndex))
        return;

    const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
    const uint64_t expectedEpoch = songLoadEpoch.load(std::memory_order_acquire);
    juce::Component::SafePointer<MainComponent> safeThis(this);
    DBG("MainComponent: Track " << trackIndex << " (MIDI ch " << audioTrackIndex << ") load SF2 requested");
    
    auto fileChooser = std::make_shared<juce::FileChooser>(
        "Load SoundFont (SF2)",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.sf2"
    );
    
    fileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, expectedEpoch, trackIndex, audioTrackIndex, fileChooser](const juce::FileChooser& chooser) {
            if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                return;

            auto result = chooser.getResult();
            if (result.existsAsFile())
            {
                safeThis->currentStatus = "Loading SF2...";
                safeThis->repaint();
                safeThis->closePluginEditorWindowForTrack(trackIndex, false);
                safeThis->appState.getProjectState().clearTrackPluginState(trackIndex);

                while (audioTrackIndex >= 0 && safeThis->audioEngine.getNumTracks() <= audioTrackIndex)
                    safeThis->audioEngine.addTrack("Track " + juce::String(safeThis->audioEngine.getNumTracks() + 1));

                const juce::String sf2InstId = "sf2:" + result.getFullPathName();

                // Load SF2 on background thread (cancelled if songLoadEpoch changes)
                juce::Thread::launch([safeThis, expectedEpoch, trackIndex, audioTrackIndex, sf2InstId, file = result]() {
                    if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                        return;

                    bool success = false;
                    if (auto* track = safeThis->audioEngine.getTrack(audioTrackIndex))
                        success = track->loadSF2(file, 0, sf2InstId);

                    if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                        return;

                    juce::MessageManager::callAsync([safeThis, expectedEpoch, trackIndex, sf2InstId, file, success]() {
                        if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                            return;

                        if (success)
                        {
                            {
                                juce::ScopedValueSetter<bool> guard(safeThis->applyingGeneratedInstruments, true);
                                auto trackNode = safeThis->appState.getProjectState().getTrackNode(trackIndex);
                                if (trackNode.isValid())
                                {
                                    trackNode.setProperty(Project::IDs::instrumentId, sf2InstId, nullptr);
                                    trackNode.setProperty(Project::IDs::path, file.getFullPathName(), nullptr);
                                }
                                safeThis->appState.getProjectState().setInstrument(
                                    trackIndex,
                                    file.getFileNameWithoutExtension(),
                                    file.getFullPathName());
                            }
                            const juce::String statusMsg = "Loaded: " + file.getFileName() + " (Live Mix)";
                            if (safeThis->audioEngine.hasAudioFileLoaded()
                                && safeThis->audioEngine.hasMidiLoaded()
                                && !safeThis->audioEngine.isPreferLiveTracksMix())
                            {
                                safeThis->setPlaybackMixMode(true, statusMsg, false);
                            }
                            else
                            {
                                safeThis->currentStatus = statusMsg;
                            }
                        }
                        else
                        {
                            safeThis->currentStatus = "Failed to load SF2";
                        }
                        safeThis->repaint();
                    });
                });
            }
        });
}

void MainComponent::trackLoadSFZRequested(int trackIndex)
{
    if (appState.getProjectState().isTrackAudio(trackIndex))
        return;

    const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
    const uint64_t expectedEpoch = songLoadEpoch.load(std::memory_order_acquire);
    juce::Component::SafePointer<MainComponent> safeThis(this);
    DBG("MainComponent: Track " << trackIndex << " (MIDI ch " << audioTrackIndex << ") load SFZ requested");
    
    auto fileChooser = std::make_shared<juce::FileChooser>(
        "Load SFZ Instrument",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.sfz"
    );
    
    fileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, expectedEpoch, trackIndex, audioTrackIndex, fileChooser](const juce::FileChooser& chooser) {
            if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                return;

            auto result = chooser.getResult();
            if (result.existsAsFile())
            {
                safeThis->currentStatus = "Loading SFZ...";
                safeThis->repaint();
                safeThis->closePluginEditorWindowForTrack(trackIndex, false);
                safeThis->appState.getProjectState().clearTrackPluginState(trackIndex);

                while (audioTrackIndex >= 0 && safeThis->audioEngine.getNumTracks() <= audioTrackIndex)
                    safeThis->audioEngine.addTrack("Track " + juce::String(safeThis->audioEngine.getNumTracks() + 1));

                const juce::String sfzInstId = "sfz:" + result.getFullPathName();

                // Load SFZ on background thread (cancelled if songLoadEpoch changes)
                juce::Thread::launch([safeThis, expectedEpoch, trackIndex, audioTrackIndex, sfzInstId, file = result]() {
                    if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                        return;

                    bool success = false;
                    if (auto* track = safeThis->audioEngine.getTrack(audioTrackIndex))
                        success = track->loadSFZ(file, sfzInstId);

                    if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                        return;

                    juce::MessageManager::callAsync([safeThis, expectedEpoch, trackIndex, sfzInstId, file, success]() {
                        if (safeThis == nullptr || safeThis->songLoadEpoch.load(std::memory_order_acquire) != expectedEpoch)
                            return;

                        if (success)
                        {
                            {
                                juce::ScopedValueSetter<bool> guard(safeThis->applyingGeneratedInstruments, true);
                                auto trackNode = safeThis->appState.getProjectState().getTrackNode(trackIndex);
                                if (trackNode.isValid())
                                {
                                    trackNode.setProperty(Project::IDs::instrumentId, sfzInstId, nullptr);
                                    trackNode.setProperty(Project::IDs::path, file.getFullPathName(), nullptr);
                                }
                                safeThis->appState.getProjectState().setInstrument(
                                    trackIndex,
                                    file.getFileNameWithoutExtension(),
                                    file.getFullPathName());
                            }
                            const juce::String statusMsg = "Loaded: " + file.getFileName() + " (Live Mix)";
                            if (safeThis->audioEngine.hasAudioFileLoaded()
                                && safeThis->audioEngine.hasMidiLoaded()
                                && !safeThis->audioEngine.isPreferLiveTracksMix())
                            {
                                safeThis->setPlaybackMixMode(true, statusMsg, false);
                            }
                            else
                            {
                                safeThis->currentStatus = statusMsg;
                            }
                        }
                        else
                        {
                            safeThis->currentStatus = "Failed to load SFZ";
                        }
                        safeThis->repaint();
                    });
                });
            }
        });
}

void MainComponent::analyzeUrlRequested(const juce::String& url)
{
    masteringReferenceAnalysisPending = false;

    if (!ensureBackendConnected("Analyze URL"))
        return;

    currentStatus = "Analyzing URL...";
    oscBridge->sendAnalyzeUrl(url, false);
    repaint();
}

//==============================================================================
// GenreSelector::Listener
void MainComponent::genreChanged(const juce::String& genreId, const GenreTemplate& genre)
{
    DBG("Genre changed to: " + genreId);
    applyGenreTheme(genreId);
    
    // Update app state BPM & genre based on genre template
    int midBpm = (genre.bpmMin + genre.bpmMax) / 2;
    appState.setGenre(genreId);
    appState.setBPM(midBpm);
    if (!audioEngine.hasAudioFileLoaded() && !audioEngine.getAudioTrackEngine().hasAnyClips())
        applyRuntimeBpmChange(midBpm, false);
    syncPromptPanelContextForSynthesis();
    
    currentStatus = "Genre: " + genre.displayName;
    repaint();
}

//==============================================================================
// InstrumentBrowserPanel::Listener
void MainComponent::instrumentChosen(const InstrumentInfo& info)
{
    DBG("Instrument chosen: " + info.name + " (" + info.category + ")");
    currentStatus = "Selected: " + info.name;
    
    juce::File sampleFile(info.absolutePath);
    if (sampleFile.existsAsFile())
    {
        int trackIndex = 0;
        if (mixerComponent)
            trackIndex = mixerComponent->getSelectedTrackIndex();

        const int audioTrackIndex = resolveAudioTrackIndexForProjectTrack(trackIndex);
        while (audioTrackIndex >= 0 && audioEngine.getNumTracks() <= audioTrackIndex)
            audioEngine.addTrack("Track " + juce::String(audioEngine.getNumTracks() + 1));

        audioEngine.loadInstrument(audioTrackIndex, sampleFile, info.name);
        const juce::String statusMsg = "Loaded " + info.name + " to Track " + juce::String(trackIndex + 1) + " (Live Mix)";
        if (audioEngine.hasAudioFileLoaded()
            && audioEngine.hasMidiLoaded()
            && !audioEngine.isPreferLiveTracksMix())
        {
            setPlaybackMixMode(true, statusMsg, false);
        }
        else
        {
            currentStatus = statusMsg;
        }
        
        // Update ProjectState to reflect the change in the mixer and track header
        auto trackNode = appState.getProjectState().getTrackNode(trackIndex);
        if (trackNode.isValid())
        {
            trackNode.setProperty(Project::IDs::instrumentId,
                                  juce::String(kSampleInstrumentPrefix) + sampleFile.getFullPathName(),
                                  nullptr);
            // Also store the path for persistence
            trackNode.setProperty(Project::IDs::path, info.absolutePath, nullptr);
        }
    }
    else
    {
        currentStatus = "File not found: " + info.filename;
    }
    
    repaint();
}

void MainComponent::onInstrumentsLoaded(const juce::String& json)
{
    DBG("MainComponent: Instruments loaded from server");
    const auto libraryDropdownItems = buildLibraryDropdownItemsFromCatalog(json);
    if (visualizationPanel)
    {
        auto merged = libraryDropdownItems;
        std::set<juce::String> seen;
        for (const auto& i : merged) seen.insert(i.id);
        for (const auto& i : audioEngine.getInstrumentCatalog().getAllItems())
            if (seen.insert(i.id).second) merged.push_back({ i.id, i.displayName, i.family, i.packName });
        visualizationPanel->setAdditionalInstrumentMenuItems(merged);
    }

    if (instrumentBrowser)
    {
        instrumentBrowser->loadFromJSON(json);
        currentStatus = libraryDropdownItems.empty()
            ? "Instrument library loaded"
            : "Instrument library loaded (" + juce::String((int)libraryDropdownItems.size()) + " track dropdown choices)";
        repaint();
    }
}

void MainComponent::onGenresReceived(const juce::String& json)
{
    if (json.trim().isEmpty())
        return;

    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, json]() {
        if (safeThis != nullptr && safeThis->genreSelector != nullptr)
            safeThis->genreSelector->loadFromJSON(json);
    });
}

void MainComponent::requestLibraryInstruments()
{
    if (!ensureBackendConnected("Request instruments"))
    {
        if (instrumentBrowser)
            instrumentBrowser->notifyScanFailed("Backend offline - waiting for server connection...");
        return;
    }

    {
        DBG("MainComponent: Requesting library instruments");

        juce::StringArray paths;
        std::set<std::string> seenPaths;
        auto addDirectoryIfValid = [&paths, &seenPaths](const juce::File& dir) {
            if (!dir.isDirectory())
                return;
            const auto full = dir.getFullPathName();
            const auto key = full.toLowerCase().toStdString();
            if (seenPaths.insert(key).second)
                paths.add(full);
        };

        // 1. User-configured folders saved via "Add Folder..."
        auto savedFolders = juce::StringArray::fromTokens(appState.getLastInstrumentPath(), ";", "");
        for (const auto& saved : savedFolders)
        {
            const auto trimmed = saved.trim();
            if (trimmed.isNotEmpty())
                addDirectoryIfValid(juce::File(trimmed));
        }

        // 2. Repo-local instruments/ and expansions/ directories
        bool hasLocalExpansions = false;
        juce::Array<juce::File> startPoints;
        startPoints.add(juce::File::getCurrentWorkingDirectory());
        startPoints.add(juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory());

        for (auto start : startPoints)
        {
            auto dir = start;
            for (int depth = 0; depth < 8 && dir.exists(); ++depth)
            {
                addDirectoryIfValid(dir.getChildFile("instruments"));
                auto expDir = dir.getChildFile("expansions");
                if (expDir.isDirectory())
                {
                    addDirectoryIfValid(expDir);
                    hasLocalExpansions = true;
                }
                dir = dir.getParentDirectory();
            }
        }

        // 3. First available sibling local expansion library if no repo-local expansions exist (never bundled)
        if (!hasLocalExpansions)
        {
            for (const auto* siblingPath : { "C:/dev/MUSE-ai/expansions", "C:/dev/AI Music Generator/expansions" })
            {
                juce::File siblingDir(siblingPath);
                if (siblingDir.isDirectory())
                {
                    addDirectoryIfValid(siblingDir);
                    break;
                }
            }
        }

        oscBridge->sendGetInstruments(paths);
    }
}

void MainComponent::addInstrumentFolderRequested(const juce::File& folder)
{
    if (!folder.isDirectory())
        return;

    auto savedFolders = juce::StringArray::fromTokens(appState.getLastInstrumentPath(), ";", "");
    savedFolders.removeEmptyStrings(true);
    const auto fullPath = folder.getFullPathName();

    bool alreadyPresent = false;
    for (const auto& existing : savedFolders)
    {
        if (existing.trim().equalsIgnoreCase(fullPath))
        {
            alreadyPresent = true;
            break;
        }
    }

    if (!alreadyPresent)
    {
        savedFolders.add(fullPath);
        appState.setLastInstrumentPath(savedFolders.joinIntoString(";"));
        appState.saveSettings();
    }

    // Immediately scan local expansions and index into unified catalog.v1 for Arrange track dropdowns
    audioEngine.scanExpansions(folder);
    audioEngine.getInstrumentCatalog().importSourceFolder(folder, false);
    audioEngine.getInstrumentCatalog().saveToDisk();
    syncInstrumentDropdownsFromCatalog();

    currentStatus = "Added instrument folder: " + folder.getFileName();
    repaint();
}

//==============================================================================
// FXChainPanel::Listener
void MainComponent::fxChainChanged(FXChainPanel* panel)
{
    if (panel == nullptr) return;
    
    DBG("FX chain updated");
    
    syncAllLiveFxChainsToEngine();
    if (visualizationPanel != nullptr)
        visualizationPanel->refreshTrackDeviceStripFromProjectState();

    currentStatus = "Live Mix FX active (Master, Buses, MIDI & Audio Tracks synced in real time)";
    
    // Also send to Python backend for offline render parity
    if (oscBridge && oscBridge->isConnected())
    {
        auto fxJson = panel->toJSON();
        oscBridge->sendFXChain(fxJson);
        DBG("FX chain sent to server");
    }
    
    repaint();
}

void MainComponent::fxParameterLiveChanged(const juce::String& busName,
                                           const juce::String& slotId,
                                           const juce::String& paramKey,
                                           float value)
{
    const juce::String key = busName.trim();
    if (key == "master" || key == "drums" || key == "bass" || key == "melodic")
        audioEngine.setBusFXParameterLive(key, slotId, paramKey, value);
    else if (key.startsWith("audio_track_"))
    {
        const int audioId = key.fromFirstOccurrenceOf("audio_track_", false, false).getIntValue();
        if (audioId > 0)
            audioEngine.getAudioTrackEngine().setTrackFXParameterLive(audioId, slotId, paramKey, value);
    }
    else if (key.startsWith("track_"))
    {
        const int projIdx = key.fromFirstOccurrenceOf("track_", false, false).getIntValue();
        const int midiCh = resolveAudioTrackIndexForProjectTrack(projIdx);
        if (midiCh >= 0 && midiCh < 16)
            audioEngine.setMidiTrackFXParameterLive(midiCh, slotId, paramKey, value);
    }
}

void MainComponent::trackOpenFxChainRequested(int trackIndex)
{
    openFxChainForTrack(trackIndex);
}

void MainComponent::fxChainPopOutRequested(bool shouldPopOut)
{
    if (!fxChainPanel || shouldPopOut == fxChainPoppedOut)
        return;

    if (shouldPopOut)
    {
        removeChildComponent(fxChainPanel.get());
        fxChainPoppedOut = true;
        fxChainPanel->setPoppedOutState(true);

        if (currentBottomTool == 2 && bottomPanelVisible)
        {
            bottomPanelVisible = false;
            currentBottomTool = 0;
        }

        if (!fxChainWindow)
        {
            fxChainWindow = std::make_unique<FloatingToolWindow>(
                "FX Chain Rack",
                AppColours::background,
                fxChainPanel.get());

            juce::Component::SafePointer<MainComponent> safeThis(this);
            fxChainWindow->onWindowClosed = [safeThis]() {
                if (safeThis != nullptr && safeThis->fxChainPoppedOut)
                    safeThis->fxChainPopOutRequested(false);
            };
        }
        else
        {
            fxChainPanel->setVisible(true);
            fxChainWindow->setContentNonOwned(fxChainPanel.get(), false);
        }

        fxChainPanel->refreshTracksFromProjectState();
        fxChainWindow->present(920, 520, this);
        syncTakesToggleChipState();
        resized();
    }
    else
    {
        if (fxChainWindow)
        {
            fxChainWindow->setVisible(false);
            fxChainWindow->clearContentComponent();
        }

        fxChainPoppedOut = false;
        fxChainPanel->setPoppedOutState(false);
        addChildComponent(*fxChainPanel);

        bottomPanelVisible = true;
        currentBottomTool = 2;
        fxChainPanel->refreshTracksFromProjectState();
        fxChainPanel->setVisible(true);
        if (mixerComponent) mixerComponent->setVisible(false);
        if (takeLanePanel) takeLanePanel->setVisible(false);
        syncTakesToggleChipState();
        resized();
    }
}

//==============================================================================
// ExpansionBrowserPanel::Listener
void MainComponent::requestExpansionListOSC()
{
    if (!ensureBackendConnected("Request expansion list"))
        return;

    DBG("MainComponent: Requesting expansion list");
    oscBridge->sendExpansionList();
}

void MainComponent::requestInstrumentsOSC(const juce::String& expansionId)
{
    if (!ensureBackendConnected("Request expansion instruments"))
        return;

    DBG("MainComponent: Requesting instruments for expansion: " + expansionId);
    oscBridge->sendExpansionInstruments(expansionId);
}

void MainComponent::requestResolveOSC(const juce::String& instrument, const juce::String& genre)
{
    expansionResolvePending = false;

    if (!ensureBackendConnected("Resolve expansion instrument"))
        return;

    DBG("MainComponent: Resolving instrument: " + instrument + " for genre: " + genre);

    expansionResolvePending = true;
    if (expansionBrowser)
        expansionBrowser->showResolutionPending(instrument, genre);

    currentStatus = "Resolving expansion instrument: " + instrument;
    oscBridge->sendExpansionResolve(instrument, genre);
}

void MainComponent::requestImportExpansionOSC(const juce::String& path)
{
    if (!ensureBackendConnected("Import expansion"))
        return;

    DBG("MainComponent: Importing expansion from: " + path);

    // Persist the user-selected expansion folder and immediately update local Arrange track dropdowns
    juce::File folder(path);
    if (folder.isDirectory())
        addInstrumentFolderRequested(folder);

    oscBridge->sendExpansionImport(path);

    // Refresh expansion list and instrument catalog after import
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::Timer::callAfterDelay(1000, [safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->requestExpansionListOSC();
        if (safeThis->instrumentBrowser && !safeThis->instrumentBrowser->isScanInProgress())
            safeThis->instrumentBrowser->requestInstrumentData(true);
    });
}

void MainComponent::requestScanExpansionsOSC(const juce::String& directory)
{
    if (!ensureBackendConnected("Scan expansions"))
        return;

    DBG("MainComponent: Scanning expansions in: " + directory);

    juce::File folder(directory);
    if (folder.isDirectory())
        addInstrumentFolderRequested(folder);

    oscBridge->sendExpansionScan(directory);

    // Refresh expansion list after scan
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::Timer::callAfterDelay(2000, [safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->requestExpansionListOSC();
    });
}

void MainComponent::requestExpansionEnableOSC(const juce::String& expansionId, bool enabled)
{
    if (!ensureBackendConnected("Enable/disable expansion"))
        return;

    DBG("MainComponent: Setting expansion " + expansionId + " enabled=" + (enabled ? "true" : "false"));
    oscBridge->sendExpansionEnable(expansionId, enabled);

    // Refresh expansion list to get updated state
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::Timer::callAfterDelay(500, [safeThis]() {
        if (safeThis != nullptr)
            safeThis->requestExpansionListOSC();
    });
}

void MainComponent::catalogImportFolderRequested(const juce::File& folder, bool copyIntoLibrary)
{
    if (!folder.isDirectory())
        return;

    // Persist folder in user library settings without duplicating entries
    auto savedFolders = juce::StringArray::fromTokens(appState.getLastInstrumentPath(), ";", "");
    const auto fullPath = folder.getFullPathName();
    bool alreadyPresent = false;
    for (const auto& existing : savedFolders)
    {
        if (existing.trim().equalsIgnoreCase(fullPath))
        {
            alreadyPresent = true;
            break;
        }
    }
    if (!alreadyPresent)
    {
        savedFolders.add(fullPath);
        appState.setLastInstrumentPath(savedFolders.joinIntoString(";"));
        appState.saveSettings();
    }

    // ExpansionBrowserPanel already indexed folder into local catalog and saved to disk;
    // update track dropdowns immediately and populate ExpansionInstrumentLoader + backend asynchronously.
    syncInstrumentDropdownsFromCatalog();

    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::Thread::launch([safeThis, folder]() {
        if (safeThis == nullptr)
            return;
        safeThis->audioEngine.scanExpansions(folder);
        juce::MessageManager::callAsync([safeThis]() {
            if (safeThis != nullptr)
                safeThis->syncInstrumentDropdownsFromCatalog();
        });
    });

    syncCatalogImportToBackendAsync(folder, copyIntoLibrary);

    if (oscBridge && oscBridge->isConnected())
        oscBridge->sendExpansionScan(fullPath);

    currentStatus = juce::String(copyIntoLibrary ? "Copied & indexed pack: " : "Indexed pack (zero-copy): ")
                    + folder.getFileName();
    repaint();
}

void MainComponent::catalogItemOverrideChanged(const juce::String& instrumentId)
{
    audioEngine.getInstrumentCatalog().saveToDisk();
    syncInstrumentDropdownsFromCatalog();
    currentStatus = "Saved instrument catalog preference for " + instrumentId;
    repaint();
}

void MainComponent::catalogInstrumentActivated(const mmg::CatalogItem& item)
{
    if (item.id.isEmpty())
        return;

    int targetTrack = visualizationPanel ? visualizationPanel->getSelectedTrackIndex() : 0;
    if (targetTrack < 0 || appState.getProjectState().isTrackAudio(targetTrack))
    {
        // Find first non-audio MIDI track
        targetTrack = -1;
        auto mixerNode = appState.getProjectState().getMixerNode();
        for (const auto& child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(child))
            {
                targetTrack = (int)child.getProperty(Project::IDs::index, 0);
                break;
            }
        }
    }

    if (targetTrack < 0)
        return;

    auto trackNode = appState.getProjectState().getTrackNode(targetTrack);
    if (trackNode.isValid())
        trackNode.setProperty(Project::IDs::instrumentId, item.id, nullptr);

    trackInstrumentSelected(targetTrack, item.id);
}

//==============================================================================
// OSCBridge::Listener expansion callbacks
void MainComponent::onExpansionListReceived(const juce::String& json)
{
    DBG("MainComponent: Received expansion list");
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, json]() {
        if (safeThis != nullptr && safeThis->expansionBrowser)
            safeThis->expansionBrowser->loadExpansionsFromJSON(json);
    });
}

void MainComponent::onExpansionInstrumentsReceived(const juce::String& json)
{
    DBG("MainComponent: Received expansion instruments");
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, json]() {
        if (safeThis != nullptr && safeThis->expansionBrowser)
            safeThis->expansionBrowser->loadInstrumentsFromJSON(json);
    });
}

void MainComponent::onExpansionResolveReceived(const juce::String& json)
{
    DBG("MainComponent: Received resolution result");
    expansionResolvePending = false;
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, json]() {
        if (safeThis == nullptr)
            return;
        auto parsed = juce::JSON::parse(json);
        auto result = ResolvedInstrumentInfo::fromJSON(parsed);

        if (safeThis->expansionBrowser)
            safeThis->expansionBrowser->showResolutionResult(json);

        if (result.path.isEmpty())
            safeThis->currentStatus = "Expansion resolve: no match found";
        else if (isResolutionFallbackLike(result))
            safeThis->currentStatus = "Expansion resolve: fallback/default suggestion returned";
        else
            safeThis->currentStatus = "Expansion resolve: matched " + result.name;

        safeThis->repaint();
    });
}

//==============================================================================
// OSCBridge::Listener take callbacks
void MainComponent::onTakesAvailable(const juce::String& json)
{
    DBG("MainComponent: Received takes available");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, json]() {
        if (safeThis == nullptr)
            return;

        safeThis->syncTakeLanesForCurrentProject(json, true);
        if (safeThis->takeLanePanel && safeThis->takeLanePanel->hasTakes())
        {
            safeThis->takeLanePanel->setStatusMessage(
                "Takes ready. Click any take to comp live, Like favorites, then Save Comp.",
                AppColours::textSecondary);
        }
    });
}

void MainComponent::onTakeSelected(const juce::String& track, const juce::String& takeId)
{
    DBG("MainComponent: Take selected - " << track << " / " << takeId);
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, track, takeId]() {
        if (safeThis == nullptr)
            return;
        if (safeThis->takeLanePanel)
        {
            safeThis->takeLanePanel->confirmTakeSelection(track, takeId);
            safeThis->takeLanePanel->setStatusMessage("Current comp selection confirmed: " + track + " / " + takeId,
                                            AppColours::success);
        }
        
        safeThis->currentStatus = "Current comp selection confirmed: " + track + " / " + takeId;
        safeThis->repaint();
    });
}

void MainComponent::onTakeRendered(const juce::String& track, const juce::String& outputPath)
{
    DBG("MainComponent: Take rendered - " << track << " -> " << outputPath);
    takeRenderPending = false;
    
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, track, outputPath]() {
        juce::ignoreUnused(track);
        if (safeThis == nullptr)
            return;
        // Load the rendered audio
        juce::File audioFile(outputPath);
        if (audioFile.existsAsFile())
        {
            safeThis->audioEngine.loadAudioFile(audioFile);
            safeThis->appState.getProjectState().setPreferLiveMix(safeThis->audioEngine.isPreferLiveTracksMix());
            safeThis->syncPlaybackModeAndSafetyRamp(false);

            if (safeThis->visualizationPanel)
                safeThis->visualizationPanel->refreshRecentFiles();

            const juce::String msg = "Mastered comp WAV ready: " + audioFile.getFileName();
            if (safeThis->takeLanePanel)
                safeThis->takeLanePanel->setStatusMessage(msg, AppColours::success);
            if (safeThis->transportBar)
                safeThis->transportBar->showTransientStatus(msg, AppColours::success);

            safeThis->currentStatus = msg;
        }
        else
        {
            const juce::String msg = "Comp render reported, but output file was not found.";
            if (safeThis->takeLanePanel)
                safeThis->takeLanePanel->setStatusMessage(msg, AppColours::warning);
            if (safeThis->transportBar)
                safeThis->transportBar->showTransientStatus(msg, AppColours::warning);

            safeThis->currentStatus = msg;
        }

        safeThis->repaint();
    });
}

//==============================================================================
// TakeLanePanel::Listener implementation
void MainComponent::takeSelected(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    DBG("MainComponent: User selected take - " << track << " / " << takeId << " (" << midiPath << ")");

    const bool prevSuppress = suppressProjectMidiSync;
    suppressProjectMidiSync = true;
    const bool applied = applyTakeCompToProject(track, takeId, midiPath);
    suppressProjectMidiSync = prevSuppress;
    pendingProjectMidiSync = false;

    // Ensure Live Mix playback updates immediately and switches cleanly out of backend WAV reference.
    if (applied)
    {
        if (hasAuditionBackupMidi)
        {
            hasAuditionBackupMidi = false;
            clearTakeLanePlayingBadges();
        }
        reloadCompedMidiIntoLiveMix(false);
    }

    // Send selection to server via OSC (for persistence / future render comp)
    if (oscBridge)
        oscBridge->sendSelectTake(track, takeId);

    const int takeNum = parseTakeNumberFromId(takeId);
    const juce::String takeLabel = takeNum >= 1 ? ("Take " + juce::String(takeNum)) : takeId;
    currentStatus = applied
        ? ("Live Mix comp updated: " + track + " -> " + takeLabel)
        : ("Selected take for comp: " + track + " -> " + takeLabel);

    if (takeLanePanel)
        takeLanePanel->setStatusMessage(currentStatus, applied ? AppColours::primary : AppColours::warning);
    repaint();
}

void MainComponent::takePlayRequested(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    DBG("MainComponent: User requested take playback - " << track << " / " << takeId << " (" << midiPath << ")");

    auto& projectState = appState.getProjectState();
    const int trackIndex = resolveTakeTrackIndex(track);
    const int takeNum = parseOneBasedTakeIndex(takeId);

    // Primary path: real in-memory per-take solo audition directly from ProjectState
    if (trackIndex >= 0 && takeNum >= 1 && projectState.hasTakesForTrack(trackIndex))
    {
        const auto soloTakeMidi = projectState.exportSingleTakeMidiFile(trackIndex, takeNum);
        if (soloTakeMidi.getNumTracks() >= 2)
        {
            if (!hasAuditionBackupMidi)
            {
                auditionBackupMidi = projectState.exportCompedMidiFile();
                hasAuditionBackupMidi = true;
            }

            audioEngine.stop();
            audioEngine.loadMidiData(soloTakeMidi);
            if (audioEngine.hasAudioFileLoaded() && !audioEngine.isPreferLiveTracksMix())
                setPlaybackMixMode(true, {}, false);
            else
                syncPlaybackModeAndSafetyRamp(false);
            audioEngine.play();

            currentStatus = "Auditioning solo take: " + TrackTakeLaneContainer::formatShortTrackName(track)
                            + " (Take " + juce::String(takeNum) + ")";
            if (takeLanePanel)
                takeLanePanel->setStatusMessage(currentStatus, AppColours::primary);
            repaint();
            return;
        }
    }

    // Fallback: legacy per-take MIDI file on disk
    juce::File midiFile = resolveTakeMidiFile(midiPath);
    if (!midiFile.existsAsFile())
    {
        clearTakeLanePlayingBadges();
        currentStatus = "Take MIDI not found: " + track + " / " + takeId;
        if (takeLanePanel)
            takeLanePanel->setStatusMessage(currentStatus, AppColours::warning);
        repaint();
        return;
    }

    // Audition should not modify the main project state/visualization. Back up the current
    // project MIDI so we can restore after the audition.
    if (!hasAuditionBackupMidi)
    {
        auditionBackupMidi = projectState.exportCompedMidiFile();
        hasAuditionBackupMidi = true;
    }

    audioEngine.stop();
    if (audioEngine.loadMidiFile(midiFile))
    {
        if (audioEngine.hasAudioFileLoaded() && !audioEngine.isPreferLiveTracksMix())
            setPlaybackMixMode(true, {}, false);
        else
            syncPlaybackModeAndSafetyRamp(false);
        audioEngine.play();
        currentStatus = "Auditioning take: " + TrackTakeLaneContainer::formatShortTrackName(track)
                        + " / " + (takeNum >= 1 ? ("Take " + juce::String(takeNum)) : takeId);
        if (takeLanePanel)
            takeLanePanel->setStatusMessage(currentStatus, AppColours::primary);
    }
    else
    {
        clearTakeLanePlayingBadges();
        currentStatus = "Failed to load take MIDI: " + midiFile.getFileName();
        if (takeLanePanel)
            takeLanePanel->setStatusMessage(currentStatus, AppColours::warning);
    }

    repaint();
}

void MainComponent::takeStopRequested(const juce::String& track)
{
    juce::ignoreUnused(track);
    audioEngine.stop();

    // Restore full comped Live Mix playback MIDI after audition.
    if (hasAuditionBackupMidi)
    {
        audioEngine.loadMidiData(auditionBackupMidi);
        hasAuditionBackupMidi = false;
    }
    else if (projectHasMultiTakes())
    {
        audioEngine.loadMidiData(appState.getProjectState().exportCompedMidiFile());
    }

    clearTakeLanePlayingBadges();

    currentStatus = "Audition stopped";
    if (takeLanePanel)
        takeLanePanel->setStatusMessage(currentStatus, AppColours::textSecondary);
    repaint();
}

void MainComponent::renderTakesRequested()
{
    DBG("MainComponent: User requested render of selected takes");

    takeRenderPending = false;

    if (!ensureBackendConnected("Render current comp"))
    {
        if (takeLanePanel)
            takeLanePanel->setStatusMessage("Backend unavailable: Render Current Comp needs the server connection.",
                                            AppColours::warning);
        return;
    }
    
    if (oscBridge)
    {
        TakeRenderRequest request;
        request.generateRequestId();
        request.useComp = true;
        request.selectedTakes = collectSelectedTakesForRender();
        
        auto outputDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
            .getParentDirectory().getParentDirectory().getParentDirectory()
            .getParentDirectory().getChildFile("output");
        request.outputPath = outputDir.getFullPathName();
        
        oscBridge->sendRenderTake(request);
        takeRenderPending = true;
        
        if (takeLanePanel)
            takeLanePanel->setStatusMessage("Queued backend render of the current comp arrangement...", AppColours::warning);

        currentStatus = "Rendering current comp arrangement...";
        repaint();
    }
    else if (takeLanePanel)
    {
        takeLanePanel->setStatusMessage("Backend unavailable: no render transport is connected.", AppColours::warning);
    }
}

void MainComponent::commitCompRequested()
{
    takeCompSnapshots.clear();
    currentStatus = "Local comp state committed";
    if (takeLanePanel)
        takeLanePanel->setStatusMessage("Local comp state committed.", AppColours::success);
    repaint();
}

void MainComponent::revertCompRequested()
{
    auto& projectState = appState.getProjectState();
    const bool prevSuppress = suppressProjectMidiSync;
    suppressProjectMidiSync = true;

    std::map<juce::String, juce::String> resetSent;
    auto mixerNode = projectState.getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;
            const int idx = (int)child.getProperty(Project::IDs::index, -1);
            if (idx >= 0 && projectState.hasTakesForTrack(idx))
            {
                projectState.switchTrackToTake(idx, 1);
                juce::String baseName = projectState.getTakeBaseNameForTrack(idx);
                if (baseName.isEmpty())
                    baseName = child.getProperty(Project::IDs::name).toString().trim();
                juce::String takeId = projectState.getTakeIdForTrack(idx, 1);
                if (takeId.isEmpty())
                    takeId = "take_001";

                if (takeLanePanel)
                    takeLanePanel->setSelectedTakeForTrack(baseName, takeId, false);
                if (oscBridge && baseName.isNotEmpty())
                    oscBridge->sendSelectTake(baseName, takeId);
                resetSent[baseName.toLowerCase()] = takeId;
            }
        }
    }

    for (auto& kv : takeCompSnapshots)
    {
        if (!projectState.hasTakesForTrack(kv.first))
            projectState.restoreNotesForTrack(kv.first, kv.second);
    }
    takeCompSnapshots.clear();

    if (takeLanePanel)
    {
        const auto panelSelections = takeLanePanel->getSelectedTakesMap();
        for (const auto& kv : panelSelections)
        {
            if (resetSent.find(kv.first.toLowerCase()) == resetSent.end() && oscBridge)
                oscBridge->sendSelectTake(kv.first, kv.second);
        }
    }

    suppressProjectMidiSync = prevSuppress;
    pendingProjectMidiSync = false;

    reloadCompedMidiIntoLiveMix(false);
    hasAuditionBackupMidi = false;

    currentStatus = "Comp reset to Take 1 across all tracks";
    if (takeLanePanel)
        takeLanePanel->setStatusMessage(currentStatus, AppColours::warning);
    if (transportBar)
        transportBar->showTransientStatus(currentStatus, AppColours::warning);
    repaint();
}

void MainComponent::takeRatingChanged(const juce::String& track, const juce::String& takeId, int rating)
{
    const int trackIndex = resolveTakeTrackIndex(track);
    const int takeNumber = parseTakeNumberFromId(takeId);
    if (trackIndex >= 0 && takeNumber >= 1)
        appState.getProjectState().setTakeRatingForTrack(trackIndex, takeNumber, rating);

    sendTakePreferenceRsiAsync(track, takeId, rating);

    const juce::String takeLabel = takeNumber >= 1 ? ("Take " + juce::String(takeNumber)) : takeId;
    const juce::String actionLabel = (rating > 0) ? "Liked" : ((rating < 0) ? "Disliked" : "Cleared rating for");
    const juce::String msg = actionLabel + " " + track + " " + takeLabel;
    if (takeLanePanel)
    {
        const auto col = (rating > 0) ? AppColours::success
                                      : ((rating < 0) ? AppColours::warning : AppColours::textSecondary);
        takeLanePanel->setStatusMessage(msg, col);
    }
}

void MainComponent::pickFavoritesRequested()
{
    auto& projectState = appState.getProjectState();
    const bool prevSuppress = suppressProjectMidiSync;
    suppressProjectMidiSync = true;

    int appliedTracks = 0;
    const auto selectedMap = takeLanePanel ? takeLanePanel->getSelectedTakesMap()
                                           : std::map<juce::String, juce::String>{};

    if (!selectedMap.empty())
    {
        for (const auto& kv : selectedMap)
        {
            const juce::String midiPath = takeLanePanel ? takeLanePanel->getTakeMidiPath(kv.first, kv.second)
                                                        : juce::String();
            if (applyTakeCompToProject(kv.first, kv.second, midiPath))
                ++appliedTracks;
            if (oscBridge)
                oscBridge->sendSelectTake(kv.first, kv.second);
        }
    }
    else
    {
        auto mixerNode = projectState.getMixerNode();
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;
                const int idx = (int)child.getProperty(Project::IDs::index, -1);
                if (idx >= 0 && projectState.hasTakesForTrack(idx))
                {
                    const int preferredTake = projectState.getPreferredTakeNumberForTrack(idx);
                    if (preferredTake >= 1 && projectState.switchTrackToTake(idx, preferredTake))
                    {
                        ++appliedTracks;
                        const juce::String baseName = projectState.getTakeBaseNameForTrack(idx);
                        const juce::String takeId = projectState.getTakeIdForTrack(idx, preferredTake);
                        if (oscBridge && baseName.isNotEmpty() && takeId.isNotEmpty())
                            oscBridge->sendSelectTake(baseName, takeId);
                    }
                }
            }
        }
    }

    suppressProjectMidiSync = prevSuppress;
    pendingProjectMidiSync = false;

    reloadCompedMidiIntoLiveMix(true);
    hasAuditionBackupMidi = false;

    const juce::String msg = "Playing favored mix (" + juce::String(appliedTracks) + " tracks)";
    currentStatus = msg;
    if (takeLanePanel)
        takeLanePanel->setStatusMessage(msg, AppColours::success);
    if (transportBar)
        transportBar->showTransientStatus(msg, AppColours::success);
    repaint();
}

void MainComponent::saveCompMasterWavRequested()
{
    takeRenderPending = false;

    if (!ensureBackendConnected("Export Mastered Comp WAV"))
    {
        if (takeLanePanel)
            takeLanePanel->setStatusMessage("Backend unavailable: Export Master WAV needs the server connection.",
                                            AppColours::warning);
        return;
    }

    if (!oscBridge)
    {
        if (takeLanePanel)
            takeLanePanel->setStatusMessage("Backend unavailable: no render transport is connected.",
                                            AppColours::warning);
        return;
    }

    juce::File suggestedDir = appState.getDefaultSaveDirectory();
    juce::String projectName = appState.getCurrentProjectFile().existsAsFile()
        ? appState.getCurrentProjectFile().getFileNameWithoutExtension()
        : ("apollo_comp_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"));
    juce::File initialTarget = suggestedDir.getChildFile(projectName + "_comp_master.wav");

    exportCompFileChooser = std::make_unique<juce::FileChooser>(
        "Export Mastered Comp WAV",
        initialTarget,
        "*.wav");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto chooserFlags = juce::FileBrowserComponent::saveMode
                      | juce::FileBrowserComponent::canSelectFiles
                      | juce::FileBrowserComponent::warnAboutOverwriting;

    exportCompFileChooser->launchAsync(chooserFlags, [safeThis](const juce::FileChooser& fc) {
        if (safeThis == nullptr)
            return;

        auto chosen = fc.getResult();
        if (chosen == juce::File())
            return;

        if (!chosen.hasFileExtension(".wav"))
            chosen = chosen.withFileExtension(".wav");

        chosen.getParentDirectory().createDirectory();
        safeThis->takeCompSnapshots.clear();

        if (!safeThis->oscBridge)
            return;

        TakeRenderRequest request;
        request.generateRequestId();
        request.useComp = true;
        request.selectedTakes = safeThis->collectSelectedTakesForRender();
        request.outputPath = chosen.getFullPathName();

        safeThis->oscBridge->sendRenderTake(request);
        safeThis->takeRenderPending = true;

        const juce::String msg = "Rendering mastered comp WAV: " + chosen.getFileName() + "...";
        safeThis->currentStatus = msg;
        if (safeThis->takeLanePanel)
            safeThis->takeLanePanel->setStatusMessage(msg, AppColours::warning);
        if (safeThis->transportBar)
            safeThis->transportBar->showTransientStatus(msg, AppColours::primary);
        safeThis->repaint();
    });
}

void MainComponent::saveCompLiveMixWavRequested()
{
    takeCompSnapshots.clear();
    if (projectHasMultiTakes())
        reloadCompedMidiIntoLiveMix(false);
    if (takeLanePanel)
        takeLanePanel->setStatusMessage("Choose destination to bounce 24-bit Live Mix comp WAV...", AppColours::primary);
    promptExportLiveMixWav();
}

void MainComponent::saveCompMidiRequested()
{
    juce::File suggestedDir = appState.getDefaultSaveDirectory();
    juce::String projectName = appState.getCurrentProjectFile().existsAsFile()
        ? appState.getCurrentProjectFile().getFileNameWithoutExtension()
        : ("apollo_comp_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"));
    juce::File initialTarget = suggestedDir.getChildFile(projectName + "_comp.mid");

    exportCompFileChooser = std::make_unique<juce::FileChooser>(
        "Export Comped MIDI",
        initialTarget,
        "*.mid");

    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto chooserFlags = juce::FileBrowserComponent::saveMode
                      | juce::FileBrowserComponent::canSelectFiles
                      | juce::FileBrowserComponent::warnAboutOverwriting;

    exportCompFileChooser->launchAsync(chooserFlags, [safeThis](const juce::FileChooser& fc) {
        if (safeThis == nullptr)
            return;

        auto chosen = fc.getResult();
        if (chosen == juce::File())
            return;

        if (!chosen.hasFileExtension(".mid;.midi"))
            chosen = chosen.withFileExtension(".mid");

        chosen.getParentDirectory().createDirectory();
        safeThis->takeCompSnapshots.clear();

        const auto compedMidi = safeThis->appState.getProjectState().exportCompedMidiFile();
        bool ok = false;
        if (chosen.existsAsFile())
            chosen.deleteFile();
        if (auto outStream = chosen.createOutputStream())
        {
            ok = compedMidi.writeTo(*outStream);
            outStream->flush();
        }

        const juce::String msg = ok
            ? ("Exported comped MIDI: " + chosen.getFileName())
            : ("Failed to export comped MIDI: " + chosen.getFileName());
        safeThis->currentStatus = msg;
        if (safeThis->takeLanePanel)
            safeThis->takeLanePanel->setStatusMessage(msg, ok ? AppColours::success : AppColours::error);
        if (safeThis->transportBar)
            safeThis->transportBar->showTransientStatus(msg, ok ? AppColours::success : AppColours::error);
        if (ok && safeThis->visualizationPanel)
            safeThis->visualizationPanel->refreshRecentFiles();
        safeThis->repaint();
    });
}

void MainComponent::saveCompProjectRequested()
{
    takeCompSnapshots.clear();
    if (takeLanePanel)
        takeLanePanel->setStatusMessage("Comp committed; choose project file to save (.mmg)...", AppColours::primary);
    promptSaveProject(true, false);
}

void MainComponent::closeTakeLanesRequested()
{
    if (bottomPanelVisible && currentBottomTool == 5)
    {
        bottomPanelVisible = false;
        currentBottomTool = 0;
    }
    if (takeLanePanel)
        takeLanePanel->setVisible(false);
    syncTakesToggleChipState();
    resized();
}

int MainComponent::parseTakeNumberFromId(const juce::String& takeId)
{
    return ::parseOneBasedTakeIndex(takeId);
}

int MainComponent::resolveTakeTrackIndex(const juce::String& trackName)
{
    const int byTakeBase = appState.getProjectState().findTrackIndexForTakeBaseName(trackName);
    if (byTakeBase >= 0)
        return byTakeBase;
    return resolveTrackIndexForName(trackName);
}

int MainComponent::resolveTrackIndexForName(const juce::String& trackName)
{
    const auto trimmed = trackName.trim();
    if (trimmed.isEmpty())
        return -1;

    const auto nameLower = trimmed.toLowerCase();
    const int colonPos = nameLower.indexOfChar(':');
    const auto rolePrefix = (colonPos > 0) ? nameLower.substring(0, colonPos).trim() : nameLower;

    auto extractPrefix = [](const juce::String& s) -> juce::String
    {
        const auto low = s.trim().toLowerCase();
        const int col = low.indexOfChar(':');
        auto head = (col > 0) ? low.substring(0, col) : low;
        const int br = head.indexOfChar('[');
        if (br > 0)
            head = head.substring(0, br);
        const int pr = head.indexOfChar('(');
        if (pr > 0)
            head = head.substring(0, pr);
        return head.trim();
    };

    auto mixerNode = appState.getProjectState().getMixerNode();
    if (mixerNode.isValid())
    {
        // 1. Exact case-insensitive match
        for (auto child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;
            const auto n = child.getProperty(Project::IDs::name).toString().trim().toLowerCase();
            if (n.isNotEmpty() && n == nameLower)
                return (int)child.getProperty(Project::IDs::index);
        }

        // 2. Colon-prefix role match
        if (rolePrefix.isNotEmpty())
        {
            for (auto child : mixerNode)
            {
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;
                const auto n = child.getProperty(Project::IDs::name).toString().trim();
                if (n.isEmpty())
                    continue;
                const auto childPrefix = extractPrefix(n);
                if (childPrefix == rolePrefix || n.toLowerCase().contains("(" + rolePrefix + ")"))
                    return (int)child.getProperty(Project::IDs::index);
            }
        }

        // 3. Bidirectional case-insensitive substring fallback
        for (auto child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;
            const auto n = child.getProperty(Project::IDs::name).toString().trim().toLowerCase();
            if (n.isNotEmpty() && (n.contains(nameLower) || nameLower.contains(n)
                                   || (rolePrefix.isNotEmpty() && n.contains(rolePrefix))))
                return (int)child.getProperty(Project::IDs::index);
        }
    }

    // Common role fallbacks
    const auto roleKey = rolePrefix.isNotEmpty() ? rolePrefix : nameLower;
    if (roleKey == "drums" || roleKey == "drum") return 0;
    if (roleKey == "bass" || roleKey == "808") return 1;
    if (roleKey == "chords" || roleKey == "keys") return 2;
    if (roleKey == "melody" || roleKey == "lead") return 3;

    return -1;
}

juce::File MainComponent::resolveTakeMidiFile(const juce::String& midiPath) const
{
    if (midiPath.trim().isEmpty())
        return juce::File();

    juce::File midiFile(midiPath);
    if (midiFile.existsAsFile())
        return midiFile;

    auto cwdCandidate = juce::File::getCurrentWorkingDirectory().getChildFile(midiPath);
    if (cwdCandidate.existsAsFile())
        return cwdCandidate;

    auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    auto exeCandidate = exeDir.getChildFile(midiPath);
    if (exeCandidate.existsAsFile())
        return exeCandidate;

    return juce::File();
}

bool MainComponent::projectHasMultiTakes() const
{
    return appState.getProjectState().hasAnyTakes();
}

void MainComponent::syncTakesToggleChipState()
{
    if (!visualizationPanel)
        return;

    const bool hasTakes = (takeLanePanel != nullptr && takeLanePanel->hasTakes())
                          || appState.getProjectState().hasAnyTakes();
    const bool isOpen = bottomPanelVisible && currentBottomTool == 5;
    visualizationPanel->setTakesToggleAvailable(hasTakes, isOpen);
    visualizationPanel->setExternalFxDrawerOpen(bottomPanelVisible && currentBottomTool == 2 && !fxChainPoppedOut);
}

void MainComponent::clearTakeLanePlayingBadges()
{
    if (!takeLanePanel)
        return;

    std::function<void(juce::Component&)> walk = [&](juce::Component& comp)
    {
        if (auto* container = dynamic_cast<TrackTakeLaneContainer*>(&comp))
        {
            container->clearPlayingState();
            return;
        }
        for (int i = 0; i < comp.getNumChildComponents(); ++i)
        {
            if (auto* child = comp.getChildComponent(i))
                walk(*child);
        }
    };
    walk(*takeLanePanel);
}

void MainComponent::syncTakeLanesForCurrentProject(const juce::String& explicitTakesJson, bool autoOpenPanel)
{
    hasAuditionBackupMidi = false;
    takeCompSnapshots.clear();

    auto& projectState = appState.getProjectState();
    bool populated = false;

    if (takeLanePanel)
    {
        // Case A: explicit backend takes JSON (e.g. /complete or /takes/available)
        if (explicitTakesJson.isNotEmpty())
        {
            takeLanePanel->setAvailableTakes(explicitTakesJson);
            populated = takeLanePanel->hasTakes();
        }

        // Case B: project MIDI itself contains collapsed multi-take tracks (e.g. loaded from Files)
        if (!populated && projectState.hasAnyTakes())
        {
            takeLanePanel->setAvailableTakes(projectState.buildTakesJsonFromProject());
            populated = takeLanePanel->hasTakes();
        }
    }

    if (populated && takeLanePanel)
    {
        // Sync active take selections & ratings from ProjectState into TakeLanePanel
        auto mixerNode = projectState.getMixerNode();
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;
                const int idx = (int)child.getProperty(Project::IDs::index, -1);
                if (idx < 0 || !projectState.hasTakesForTrack(idx))
                    continue;

                juce::String baseName = projectState.getTakeBaseNameForTrack(idx);
                if (baseName.isEmpty())
                    baseName = child.getProperty(Project::IDs::name).toString().trim();
                if (baseName.isEmpty())
                    continue;

                const int activeNum = projectState.getActiveTakeNumberForTrack(idx);
                if (activeNum >= 1)
                    takeLanePanel->setSelectedTakeForTrack(baseName, juce::String(activeNum), false);

                const auto ratings = projectState.getTakeRatingsForTrack(idx);
                for (size_t i = 0; i < ratings.size(); ++i)
                {
                    if (ratings[i] != 0)
                        takeLanePanel->setTakeRatingForTrack(baseName, juce::String((int)i + 1), ratings[i]);
                }
            }
        }

        if (autoOpenPanel)
        {
            bottomPanelVisible = true;
            currentBottomTool = 5;
            if (fxChainPanel && !fxChainPoppedOut) fxChainPanel->setVisible(false);
            if (mixerComponent) mixerComponent->setVisible(false);
            takeLanePanel->setVisible(true);
        }

        const bool drawerOpen = bottomPanelVisible && currentBottomTool == 5;
        if (visualizationPanel)
        {
            visualizationPanel->setTakesToggleAvailable(true, drawerOpen);
            visualizationPanel->refreshTrackTakeBadges();
        }

        resized();
        repaint();
        return;
    }

    // Case C: 1-take song / no takes -> immediately clear & hide Take Lanes drawer
    if (takeLanePanel)
        takeLanePanel->clearAllTakes();
    takeCompSnapshots.clear();

    if (bottomPanelVisible && currentBottomTool == 5)
    {
        bottomPanelVisible = false;
        currentBottomTool = 0;
        if (takeLanePanel)
            takeLanePanel->setVisible(false);
    }

    if (visualizationPanel)
    {
        visualizationPanel->setTakesToggleAvailable(false, false);
        visualizationPanel->refreshTrackTakeBadges();
    }

    resized();
    repaint();
}

bool MainComponent::applyTakeCompToProject(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    auto& projectState = appState.getProjectState();
    const int trackIndex = resolveTakeTrackIndex(track);
    if (trackIndex < 0)
        return false;

    const int takeNumber = parseTakeNumberFromId(takeId);
    if (takeNumber >= 1 && projectState.hasTakesForTrack(trackIndex))
        return projectState.switchTrackToTake(trackIndex, takeNumber);

    auto midiFile = resolveTakeMidiFile(midiPath);
    if (!midiFile.existsAsFile())
        return false;

    if (takeCompSnapshots.find(trackIndex) == takeCompSnapshots.end())
        takeCompSnapshots[trackIndex] = projectState.copyNotesForTrack(trackIndex);

    return projectState.replaceNotesForTrackFromMidiFile(trackIndex, midiFile);
}

void MainComponent::reloadCompedMidiIntoLiveMix(bool startPlaybackIfStopped)
{
    const auto compedMidi = appState.getProjectState().exportCompedMidiFile();
    const bool wasPlaying = audioEngine.isPlaying();

    if (audioEngine.hasAudioFileLoaded())
    {
        if (!audioEngine.isPreferLiveTracksMix())
            setPlaybackMixMode(true, {}, false);
        audioEngine.updateMidiDataPreservingTransport(compedMidi);
        if ((wasPlaying || startPlaybackIfStopped) && !audioEngine.isPlaying())
            audioEngine.play();
    }
    else
    {
        if (wasPlaying)
            audioEngine.updateMidiDataPreservingTransport(compedMidi);
        else
            audioEngine.loadMidiData(compedMidi);

        if (startPlaybackIfStopped && !audioEngine.isPlaying())
            audioEngine.play();
    }

    syncPlaybackModeAndSafetyRamp(false);
}

void MainComponent::handleTrackTakePillClicked(int trackIndex, int oneBasedTakeNumber)
{
    auto& projectState = appState.getProjectState();
    if (trackIndex < 0 || oneBasedTakeNumber < 1 || !projectState.hasTakesForTrack(trackIndex))
        return;

    const bool prevSuppress = suppressProjectMidiSync;
    suppressProjectMidiSync = true;
    const bool switched = projectState.switchTrackToTake(trackIndex, oneBasedTakeNumber);
    suppressProjectMidiSync = prevSuppress;
    pendingProjectMidiSync = false;

    if (!switched)
        return;

    if (hasAuditionBackupMidi)
    {
        hasAuditionBackupMidi = false;
        clearTakeLanePlayingBadges();
    }
    reloadCompedMidiIntoLiveMix(false);

    juce::String baseName = projectState.getTakeBaseNameForTrack(trackIndex);
    juce::String displayName;
    if (auto trackNode = projectState.findTrackNode(trackIndex); trackNode.isValid())
        displayName = trackNode.getProperty(Project::IDs::name).toString().trim();
    if (baseName.isEmpty())
        baseName = displayName;
    juce::String takeId = projectState.getTakeIdForTrack(trackIndex, oneBasedTakeNumber);
    if (takeId.isEmpty())
        takeId = "take_" + juce::String(oneBasedTakeNumber).paddedLeft('0', 3);

    if (takeLanePanel)
    {
        if (baseName.isNotEmpty())
            takeLanePanel->setSelectedTakeForTrack(baseName, takeId, false);
        if (displayName.isNotEmpty() && !displayName.equalsIgnoreCase(baseName))
            takeLanePanel->setSelectedTakeForTrack(displayName, takeId, false);
    }

    if (oscBridge && baseName.isNotEmpty())
        oscBridge->sendSelectTake(baseName, takeId);

    const juce::String msg = "Live Mix comp: " + TrackTakeLaneContainer::formatShortTrackName(baseName)
                             + " -> Take " + juce::String(oneBasedTakeNumber);
    currentStatus = msg;
    if (takeLanePanel)
        takeLanePanel->setStatusMessage(msg, AppColours::primary);
    repaint();
}

std::map<juce::String, juce::String> MainComponent::collectSelectedTakesForRender() const
{
    std::map<juce::String, juce::String> selected;
    if (takeLanePanel)
        selected = takeLanePanel->getSelectedTakesMap();

    const auto& projectState = appState.getProjectState();
    auto mixerNode = const_cast<Project::ProjectState&>(projectState).getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;
            const int idx = (int)child.getProperty(Project::IDs::index, -1);
            if (idx < 0 || !projectState.hasTakesForTrack(idx))
                continue;

            juce::String baseName = projectState.getTakeBaseNameForTrack(idx);
            if (baseName.isEmpty())
                baseName = child.getProperty(Project::IDs::name).toString().trim();
            const int activeNum = projectState.getActiveTakeNumberForTrack(idx);
            juce::String takeId = projectState.getTakeIdForTrack(idx, activeNum);
            if (takeId.isEmpty() && activeNum >= 1)
                takeId = "take_" + juce::String(activeNum).paddedLeft('0', 3);

            if (baseName.isEmpty() || takeId.isEmpty())
                continue;

            bool alreadyPresent = false;
            for (const auto& kv : selected)
            {
                if (kv.first.equalsIgnoreCase(baseName))
                {
                    alreadyPresent = true;
                    break;
                }
            }
            if (!alreadyPresent)
                selected[baseName] = takeId;
        }
    }

    return selected;
}

void MainComponent::sendTakePreferenceRsiAsync(const juce::String& track, const juce::String& takeId, int rating)
{
    const juce::String ratingStr = (rating > 0) ? "like" : ((rating < 0) ? "dislike" : "clear");
    const juce::String genreStr = currentSongGenre.isNotEmpty() ? currentSongGenre : currentGenre;
    const int bpmVal = appState.getBPM();
    const juce::String promptStr = currentSongPrompt;
    const juce::String endpointUrl = promptPanel
        ? promptPanel->getRsiBridgeClient().getEndpointUrl()
        : juce::String("http://127.0.0.1:8765");

    juce::String sessionId = appState.getCurrentProjectFile().getFileNameWithoutExtension().trim();
    if (sessionId.isEmpty() && promptPanel)
        sessionId = promptPanel->getActiveThreadId();

    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("track", track);
    params->setProperty("take_id", takeId);
    params->setProperty("rating", ratingStr);
    if (genreStr.isNotEmpty())
        params->setProperty("genre", genreStr);
    if (bpmVal > 0)
        params->setProperty("bpm", bpmVal);
    if (promptStr.isNotEmpty())
        params->setProperty("prompt", promptStr);
    if (sessionId.isNotEmpty())
        params->setProperty("session_id", sessionId);

    const auto envelope = AgentBridgeClient::buildJsonRpcEnvelope("rsi/record_take_preference",
                                                                  juce::var(params.get()),
                                                                  juce::Uuid().toString());
    const juce::String postData = juce::JSON::toString(envelope, false);
    const int timeoutMs = jsonRpcTimeoutMs;

    std::thread([endpointUrl, postData, timeoutMs]() {
        try
        {
            const juce::URL url = juce::URL(endpointUrl).withPOSTData(postData);
            auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                               .withHttpRequestCmd("POST")
                               .withExtraHeaders("Content-Type: application/json\r\n")
                               .withConnectionTimeoutMs(timeoutMs)
                               .withNumRedirectsToFollow(0);
            if (auto stream = std::unique_ptr<juce::InputStream>(url.createInputStream(options)))
                juce::ignoreUnused(stream->readEntireStreamAsString());
        }
        catch (...)
        {
            // Fail silently if backend is offline; never block UI.
        }
    }).detach();
}

bool MainComponent::addNeuralStemAudioTrack(const juce::String& role, const juce::File& audioFile, int startBar, double bpm, bool muteMatchingMidiTrack)
{
    std::unique_ptr<juce::AudioFormatReader> reader(audioFile.existsAsFile() ? audioEngine.getAudioFormatManager().createReaderFor(audioFile) : nullptr);
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return false;
    const juce::String roleTitle = formatNeuralStemRoleTitle(role);
    const int bar = juce::jmax(1, startBar);
    auto& ps = appState.getProjectState();
    const int trackIdx = (int)ps.addAudioTrack("Neural " + roleTitle, 0, true).getProperty(Project::IDs::index, -1);
    if (trackIdx < 0)
        return false;
    auto clipNode = ps.addAudioClip(trackIdx, {}, "Neural " + roleTitle, audioFile.getFullPathName(),
                                    static_cast<double>(bar - 1) * 4.0, bpm > 0.0 ? bpm : 120.0, 0.0,
                                    static_cast<double>(reader->lengthInSamples) / reader->sampleRate);
    const juce::StringArray mutedNames = muteMatchingMidiTrack ? muteMatchingMidiTracksForStemRole(role) : juce::StringArray();
    bool switchedToLiveMix = false;
    if (!mutedNames.isEmpty() && audioEngine.isUsingAudioFilePlayback() && audioEngine.hasMidiLoaded())
    {
        setPlaybackMixMode(true, {}, false);
        switchedToLiveMix = true;
    }
    hydrateAudioTracksFromProjectState(false);
    applyAutoLevelGainToStemClip(trackIdx, clipNode.getProperty(Project::IDs::clipId).toString());
    if (visualizationPanel != nullptr)
        visualizationPanel->refreshArrangementView();
    notifyNeuralStemStatus(formatNeuralStemAddedStatus(roleTitle, bar, mutedNames, switchedToLiveMix), AppColours::success);
    return true;
}

juce::String MainComponent::inferStemRoleFromTrackName(const juce::String& trackName)
{
    juce::String cleaned = trackName.trim().toLowerCase();
    if (cleaned.startsWith("neural "))
        cleaned = cleaned.substring(7).trim();
    else if (cleaned.startsWith("ai "))
        cleaned = cleaned.substring(3).trim();
    if (cleaned.endsWith(" stem"))
        cleaned = cleaned.dropLastCharacters(5).trim();

    if (cleaned.contains("vocal") || cleaned.contains("choir") || cleaned.contains("voice") || cleaned.contains("vox"))
        return "vocal_texture";
    if (cleaned.contains("brass") || cleaned.contains("horn") || cleaned.contains("trumpet") || cleaned.contains("trombone"))
        return "brass";
    if (cleaned.contains("string") || cleaned.contains("violin") || cleaned.contains("viola") || cleaned.contains("cello"))
        return "strings";
    if (cleaned.contains("woodwind") || cleaned.contains("flute") || cleaned.contains("oboe")
        || cleaned.contains("clarinet") || cleaned.contains("bassoon"))
        return "woodwinds";
    if (cleaned.contains("guitar"))
        return "guitar";
    if (cleaned.contains("pad") || cleaned.contains("atmos") || cleaned.contains("ambient"))
        return "pad";
    if (cleaned.contains("piano") || cleaned.contains("keys") || cleaned.contains("rhodes") || cleaned.contains("organ"))
        return "keys";
    if (cleaned.contains("bass") || cleaned.contains("808") || cleaned.contains("sub"))
        return "bass";
    if (cleaned.contains("drum") || cleaned.contains("perc") || cleaned.contains("kit"))
        return "drums";
    if (cleaned.contains("solo"))
        return "solo";
    if (cleaned.contains("lead") || cleaned.contains("synth") || cleaned.contains("melody"))
        return "lead";
    return "lead";
}

void MainComponent::handleRefineStemRequested(int projectTrackIdx, int audioTrackId, int clipOrdinal)
{
    if (promptPanel == nullptr)
        return;

    auto& ps = appState.getProjectState();
    auto trackNode = (projectTrackIdx >= 0) ? ps.findTrackNode(projectTrackIdx) : juce::ValueTree();
    if (!trackNode.isValid() || !Project::ProjectState::isAudioTrack(trackNode))
        trackNode = (audioTrackId > 0) ? ps.getAudioTrackNodeByAudioId(audioTrackId) : juce::ValueTree();
    if (!trackNode.isValid() || !Project::ProjectState::isAudioTrack(trackNode))
        return;

    const int resolvedTrackIdx = (int)trackNode.getProperty(Project::IDs::index, projectTrackIdx);
    const int resolvedAudioTrackId = (int)trackNode.getProperty(Project::IDs::audioTrackId, audioTrackId);
    juce::String trackName = trackNode.getProperty(Project::IDs::name).toString().trim();
    if (trackName.isEmpty())
        trackName = "Audio " + juce::String(resolvedTrackIdx + 1);

    juce::ValueTree chosenClipNode;
    int chosenOrdinal = -1;
    auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
    if (clipsNode.isValid())
    {
        int ordinal = 0;
        for (const auto& child : clipsNode)
        {
            if (!child.hasType(Project::IDs::AUDIO_CLIP))
                continue;
            if (!chosenClipNode.isValid())
            {
                chosenClipNode = child;
                chosenOrdinal = ordinal;
            }
            if (ordinal == clipOrdinal)
            {
                chosenClipNode = child;
                chosenOrdinal = ordinal;
                break;
            }
            ++ordinal;
        }
    }

    const juce::String chosenClipId = chosenClipNode.isValid()
        ? chosenClipNode.getProperty(Project::IDs::clipId).toString()
        : juce::String();
    const double bpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(juce::jlimit(40, 240, appState.getBPM())));

    double clipStartSec = 0.0;
    double clipDurSec = 0.0;
    float approxLufs = -120.0f;
    float peakDbfs = -120.0f;
    bool foundEngineClip = false;

    if (resolvedAudioTrackId > 0)
    {
        auto& ate = audioEngine.getAudioTrackEngine();
        const auto engineClips = ate.getTrackClips(resolvedAudioTrackId);
        const mmg::AudioClipData* chosenClip = nullptr;
        for (const auto& c : engineClips)
        {
            if (chosenClipId.isNotEmpty() && c.id == chosenClipId)
            {
                chosenClip = &c;
                break;
            }
            if (chosenClip == nullptr)
                chosenClip = &c;
        }
        if (chosenClip != nullptr)
        {
            foundEngineClip = true;
            clipStartSec = juce::jmax(0.0, chosenClip->startBeats * (60.0 / bpm));
            double maxAvailableSec = 0.0;
            mmg::AudioTrackEngine::DecodedClipView view;
            if (ate.getClipDecodedView(resolvedAudioTrackId, chosenClip->id, view)
                && view.buffer != nullptr && view.buffer->getNumSamples() > 0 && view.sampleRate > 0.0)
            {
                const double totalSec = static_cast<double>(view.buffer->getNumSamples()) / view.sampleRate;
                maxAvailableSec = juce::jmax(0.0, totalSec - juce::jmax(0.0, chosenClip->sourceOffsetSeconds));
                const auto metrics = mmg::StemLoudnessAnalyzer::analyzeBuffer(*view.buffer, view.sampleRate);
                approxLufs = metrics.approxLufs;
                peakDbfs = metrics.peakDbfs;
            }
            if (chosenClip->durationSeconds > 0.0)
            {
                clipDurSec = (chosenClip->loopEnabled || maxAvailableSec <= 0.0)
                    ? chosenClip->durationSeconds
                    : juce::jmin(chosenClip->durationSeconds, maxAvailableSec);
            }
            else if (maxAvailableSec > 0.0)
            {
                clipDurSec = maxAvailableSec;
            }
        }
    }

    if (!foundEngineClip && chosenClipNode.isValid())
    {
        clipStartSec = juce::jmax(0.0,
            static_cast<double>(chosenClipNode.getProperty(Project::IDs::startBeats, 0.0)) * (60.0 / bpm));
        clipDurSec = juce::jmax(0.0,
            static_cast<double>(chosenClipNode.getProperty(Project::IDs::durationSeconds, 0.0)));
    }

    const double secPerBar = (60.0 / bpm) * 4.0;
    const int startBar = juce::jmax(1, static_cast<int>(std::floor(clipStartSec / secPerBar + 1.0e-4)) + 1);
    const double clipEndSec = clipStartSec + juce::jmax(0.0, clipDurSec);
    const int durationBars = (clipEndSec > clipStartSec + 0.05)
        ? juce::jlimit(1, 32, juce::jmax(1, static_cast<int>(std::round((clipEndSec - clipStartSec) / secPerBar))))
        : 8;

    auto isAutoOrEmptyGenre = [](const juce::String& g) {
        const auto t = g.trim();
        return t.isEmpty()
            || t.equalsIgnoreCase("auto")
            || t.equalsIgnoreCase("auto-detect")
            || t.equalsIgnoreCase("auto_detect");
    };
    juce::String songGenre = !isAutoOrEmptyGenre(currentSongGenre)
        ? currentSongGenre.trim()
        : (!isAutoOrEmptyGenre(currentGenre) ? currentGenre.trim() : appState.getGenre().trim());
    const juce::String effectiveSongPrompt = currentSongPrompt.trim().isNotEmpty()
        ? currentSongPrompt.trim()
        : promptPanel->getPromptText().trim();
    if (isAutoOrEmptyGenre(songGenre))
    {
        const juce::String promptLower = (effectiveSongPrompt + " " + trackName).toLowerCase();
        if (promptLower.contains("symphon")
            || promptLower.contains("orchestr")
            || promptLower.contains("cinematic")
            || promptLower.contains("french horn")
            || promptLower.contains("timpani")
            || promptLower.contains("cello")
            || promptLower.contains("violin")
            || promptLower.contains("strings")
            || promptLower.contains("brass"))
        {
            songGenre = "cinematic";
        }
    }

    const juce::String rawKey = currentSongKey.trim().isNotEmpty()
        ? currentSongKey.trim()
        : appState.getKey().trim();
    const auto splitKm = splitCompoundKeyAndMode(rawKey, currentSongMode);

    juce::StringArray sectionParts;
    const auto sections = extractSongSectionsForCritique(nullptr);
    for (const auto& sec : sections)
    {
        const juce::String label = sec.name.trim().isNotEmpty() ? sec.name.trim() : sec.sectionType.trim();
        sectionParts.add("Bars " + juce::String(juce::jmax(1, sec.startBar)) + "-"
                         + juce::String(juce::jmax(sec.startBar, sec.endBar))
                         + (label.isNotEmpty() ? (" " + label) : juce::String()));
    }

    juce::StringArray activeTrackNames;
    auto mixerNode = ps.getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK))
                continue;
            const juce::String tName = child.getProperty(Project::IDs::name).toString().trim();
            if (tName.isNotEmpty())
                activeTrackNames.add(tName);
        }
    }

    const juce::String role = inferStemRoleFromTrackName(trackName);
    const juce::String genreLower = songGenre.toLowerCase();
    const bool isOrchestralGenre = genreLower.contains("orchestr")
        || genreLower.contains("symphon")
        || genreLower.contains("cinematic")
        || genreLower.contains("classical")
        || genreLower.contains("film");
    const bool hasPureRhythm = (visualizationPanel != nullptr && visualizationPanel->hasPureRhythmSectionTracks());
    const juce::String defaultConditioningMode = (isOrchestralGenre || !hasPureRhythm)
        ? juce::String("prompt_only")
        : juce::String("drums_bass_only");

    PromptPanel::StemRefineContext ctx;
    ctx.projectTrackIndex = resolvedTrackIdx;
    ctx.audioTrackId = resolvedAudioTrackId;
    ctx.clipOrdinal = chosenOrdinal;
    ctx.trackName = trackName;
    ctx.role = role;
    ctx.startBar = startBar;
    ctx.durationBars = durationBars;
    ctx.approxLufs = approxLufs;
    ctx.peakDbfs = peakDbfs;
    ctx.conditioningMode = defaultConditioningMode;
    ctx.songGenre = songGenre;
    ctx.songBpm = static_cast<int>(std::round(bpm));
    ctx.songKey = splitKm.key;
    ctx.songMode = splitKm.mode;
    ctx.songPrompt = effectiveSongPrompt;
    ctx.songSectionsSummary = sectionParts.joinIntoString("; ");
    ctx.activeTracksSummary = activeTrackNames.joinIntoString(", ");

    promptPanel->triggerAgenticStemRefine(ctx);
}

bool MainComponent::replaceNeuralStemAudioClipInPlace(int projectTrackIdx,
                                                      int clipOrdinal,
                                                      const juce::String& role,
                                                      const juce::File& audioFile,
                                                      int startBar,
                                                      double bpm)
{
    std::unique_ptr<juce::AudioFormatReader> reader(audioFile.existsAsFile()
        ? audioEngine.getAudioFormatManager().createReaderFor(audioFile)
        : nullptr);
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return false;

    const double durationSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    const juce::String roleTitle = formatNeuralStemRoleTitle(role);
    const int bar = juce::jmax(1, startBar);
    const double safeBpm = bpm > 0.0 ? bpm : 120.0;
    const double startBeats = static_cast<double>(bar - 1) * 4.0;

    auto& ps = appState.getProjectState();
    auto trackNode = (projectTrackIdx >= 0) ? ps.findTrackNode(projectTrackIdx) : juce::ValueTree();
    if (!trackNode.isValid() || !Project::ProjectState::isAudioTrack(trackNode))
        return addNeuralStemAudioTrack(role, audioFile, startBar, bpm, false);

    juce::ValueTree targetClipNode;
    auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
    if (clipsNode.isValid())
    {
        int ordinal = 0;
        for (auto child : clipsNode)
        {
            if (!child.hasType(Project::IDs::AUDIO_CLIP))
                continue;
            if (!targetClipNode.isValid())
                targetClipNode = child;
            if (ordinal == clipOrdinal)
            {
                targetClipNode = child;
                break;
            }
            ++ordinal;
        }
    }

    juce::String clipIdStr;
    if (targetClipNode.isValid())
    {
        targetClipNode.setProperty(Project::IDs::path, audioFile.getFullPathName(), nullptr);
        targetClipNode.setProperty(Project::IDs::durationSeconds, durationSec, nullptr);
        targetClipNode.setProperty(Project::IDs::recordedBpm, safeBpm, nullptr);
        targetClipNode.setProperty(Project::IDs::startBeats, startBeats, nullptr);
        targetClipNode.setProperty(Project::IDs::sourceOffsetSeconds, 0.0, nullptr);
        targetClipNode.setProperty(Project::IDs::gainDb, 0.0, nullptr);
        clipIdStr = targetClipNode.getProperty(Project::IDs::clipId).toString();
    }
    else
    {
        auto clipNode = ps.addAudioClip(projectTrackIdx, {}, "Neural " + roleTitle,
                                        audioFile.getFullPathName(), startBeats, safeBpm, 0.0, durationSec);
        clipIdStr = clipNode.getProperty(Project::IDs::clipId).toString();
    }

    hydrateAudioTracksFromProjectState(false);
    applyAutoLevelGainToStemClip(projectTrackIdx, clipIdStr);
    if (visualizationPanel != nullptr)
    {
        visualizationPanel->refreshArrangementView();
        visualizationPanel->refreshAudioStemInspectorFromProjectState();
    }
    notifyNeuralStemStatus("Replaced Neural " + roleTitle + " stem in-place", AppColours::success);
    return true;
}

void MainComponent::requestNeuralStemGeneration(const VisualizationPanel::NeuralStemUiRequest& req)
{
    if (isNeuralStemGenerating)
    {
        notifyNeuralStemStatus("Neural stem generation already in progress...", AppColours::info, false);
        return;
    }

    isNeuralStemGenerating = true;
    neuralStemPulseStartMs = juce::Time::getMillisecondCounterHiRes();
    if (!statusBarRightBounds.isEmpty())
        repaint(statusBarRightBounds);

    const double bpm = static_cast<double>(juce::jlimit(40, 240, appState.getBPM()));
    const int startBar = juce::jmax(1, req.startBar);
    const int bars = juce::jlimit(1, 32, req.durationBars);
    const juce::String role = req.role.trim().isNotEmpty() ? req.role.trim() : juce::String("lead");
    const juce::String mode = normalizeNeuralStemConditioningMode(req.conditioningMode);
    const juce::String reqId = "stem_" + juce::Uuid().toString().substring(0, 8);
    const juce::File outRoot = resolveDefaultOutputDir();
    const juce::File stemsDir = outRoot.getChildFile("stems");
    const juce::File bedDir = outRoot.getChildFile("_runtime").getChildFile("stem_beds");
    stemsDir.createDirectory();
    bedDir.createDirectory();
    cleanupStaleStemBeds(bedDir);
    if (mode == "prompt_only")
        dispatchNeuralStemRpc(req, reqId, role, mode, startBar, bpm, stemsDir, juce::File(), false);
    else
        runDeferredNeuralStemBedRender(req, reqId, role, mode, startBar, bars, bpm, stemsDir, bedDir.getChildFile(reqId + "_bed.wav"));
}

//==============================================================================
// ProjectState::Listener overrides
void MainComponent::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::TRACK))
    {
        if (Project::ProjectState::isAudioTrack(tree))
        {
            // Route Audio Track parameters directly to AudioTrackEngine — NEVER touch MIDI tracks
            // and NEVER auto-switch Master WAV into Live MIDI Mix!
            const int audioTrackId = (int)tree.getProperty(Project::IDs::audioTrackId, -1);
            if (audioTrackId > 0)
            {
                auto& ate = audioEngine.getAudioTrackEngine();
                if (!ate.hasTrack(audioTrackId))
                    hydrateAudioTracksFromProjectState(false);

                if (property == Project::IDs::volume)
                    ate.setTrackVolume(audioTrackId, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::pan)
                    ate.setTrackPan(audioTrackId, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::mute)
                    ate.setTrackMute(audioTrackId, (bool)tree.getProperty(property));
                else if (property == Project::IDs::solo)
                    ate.setTrackSolo(audioTrackId, (bool)tree.getProperty(property));
                else if (property == Project::IDs::sendA)
                    ate.setTrackAuxSend(audioTrackId, 0, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::sendB)
                    ate.setTrackAuxSend(audioTrackId, 1, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::name)
                    ate.setTrackName(audioTrackId, tree.getProperty(property).toString());
                else if (property == Project::IDs::armed)
                    ate.setTrackArmed(audioTrackId, (bool)tree.getProperty(property));
                else if (property == Project::IDs::inputTrimDb)
                    ate.setTrackInputTrimDb(audioTrackId, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::gainTrimDb)
                    ate.setTrackGainTrimDb(audioTrackId, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::phaseInvert)
                    ate.setTrackPhaseInvert(audioTrackId, (bool)tree.getProperty(property));
                else if (property == Project::IDs::hpfMode)
                    ate.setTrackHpfMode(audioTrackId, static_cast<mmg::AudioHpfMode>((int)tree.getProperty(property)));
                else if (property == Project::IDs::hpfCutoffHz)
                    ate.setTrackHpfCutoffHz(audioTrackId, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::lpfCutoffHz)
                    ate.setTrackLpfCutoffHz(audioTrackId, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::inputChannel || property == Project::IDs::stereoInput)
                    ate.setTrackInputChannel(audioTrackId,
                                             (int)tree.getProperty(Project::IDs::inputChannel, 0),
                                             (bool)tree.getProperty(Project::IDs::stereoInput, false));
                else if (property == Project::IDs::monitorMode)
                    ate.setTrackMonitorMode(audioTrackId, static_cast<mmg::AudioMonitorMode>((int)tree.getProperty(property)));
            }
            return;
        }

        const bool isMixProp = (property == Project::IDs::volume
                             || property == Project::IDs::pan
                             || property == Project::IDs::mute
                             || property == Project::IDs::solo
                             || property == Project::IDs::sendA
                             || property == Project::IDs::sendB
                             || property == Project::IDs::stereoWidth);
        if (isMixProp || property == Project::IDs::name)
        {
            const int audioTrackIndex = tree.hasProperty(Project::IDs::midiChannel)
                ? (int)tree.getProperty(Project::IDs::midiChannel)
                : (int)tree.getProperty(Project::IDs::index);

            while (audioTrackIndex >= 0 && audioEngine.getNumTracks() <= audioTrackIndex)
                audioEngine.addTrack("Track " + juce::String(audioEngine.getNumTracks() + 1));

            if (auto* track = audioEngine.getTrack(audioTrackIndex))
            {
                if (property == Project::IDs::volume)
                    track->setVolume((float)(double)tree.getProperty(property));
                else if (property == Project::IDs::pan)
                    track->setPan((float)(double)tree.getProperty(property));
                else if (property == Project::IDs::mute)
                    track->setMute((bool)tree.getProperty(property));
                else if (property == Project::IDs::solo)
                    track->setSolo((bool)tree.getProperty(property));
                else if (property == Project::IDs::sendA)
                    audioEngine.setTrackAuxSend(audioTrackIndex, 0, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::sendB)
                    audioEngine.setTrackAuxSend(audioTrackIndex, 1, (float)(double)tree.getProperty(property));
                else if (property == Project::IDs::name)
                    track->setName(tree.getProperty(property).toString());
            }

            // Option A: Auto-switch from stereo Master WAV to live per-track MIDI mix
            // when the user edits any MIDI track mix/send/width control so edits are heard live.
            if (isMixProp
                && !suppressAutoLiveMixSwitch
                && audioEngine.isUsingAudioFilePlayback()
                && audioEngine.hasMidiLoaded())
            {
                setPlaybackMixMode(true, "Switched to Live Mix - Mixer edit active");
            }
        }
    }
    else if (tree.hasType(Project::IDs::MIXER))
    {
        const bool isAuxReturnProp = (property == Project::IDs::returnALevel
                                   || property == Project::IDs::returnAMuted
                                   || property == Project::IDs::returnBLevel
                                   || property == Project::IDs::returnBMuted);
        if (isAuxReturnProp)
        {
            if (property == Project::IDs::returnALevel)
                audioEngine.setAuxReturnLevel(0, (float)(double)tree.getProperty(property, 1.0));
            else if (property == Project::IDs::returnAMuted)
                audioEngine.setAuxReturnMuted(0, (bool)tree.getProperty(property, false));
            else if (property == Project::IDs::returnBLevel)
                audioEngine.setAuxReturnLevel(1, (float)(double)tree.getProperty(property, 1.0));
            else if (property == Project::IDs::returnBMuted)
                audioEngine.setAuxReturnMuted(1, (bool)tree.getProperty(property, false));

            if (!suppressAutoLiveMixSwitch
                && audioEngine.isUsingAudioFilePlayback()
                && audioEngine.hasMidiLoaded())
            {
                setPlaybackMixMode(true, "Switched to Live Mix - Mixer edit active");
            }
        }
    }
    else if (tree.hasType(Project::IDs::AUDIO_CLIP))
    {
        auto clipsParent = tree.getParent();
        auto trackParent = clipsParent.isValid() ? clipsParent.getParent() : juce::ValueTree();
        if (Project::ProjectState::isAudioTrack(trackParent))
        {
            const int audioTrackId = (int)trackParent.getProperty(Project::IDs::audioTrackId, -1);
            if (audioTrackId > 0)
            {
                mmg::AudioClipData clip;
                clip.id = tree.getProperty(Project::IDs::clipId).toString();
                clip.name = tree.getProperty(Project::IDs::name).toString();
                juce::String pathStr = tree.getProperty(Project::IDs::path).toString();
                if (pathStr.isNotEmpty() && !juce::File::isAbsolutePath(pathStr))
                {
                    auto projectFile = appState.getCurrentProjectFile();
                    if (projectFile != juce::File())
                    {
                        auto projectDir = projectFile.getParentDirectory();
                        if (projectDir.isDirectory())
                            pathStr = projectDir.getChildFile(pathStr).getFullPathName();
                    }
                }
                clip.filePath = pathStr;
                clip.startBeats = (double)tree.getProperty(Project::IDs::startBeats, 0.0);
                clip.recordedBpm = (double)tree.getProperty(Project::IDs::recordedBpm, 120.0);
                clip.sourceOffsetSeconds = (double)tree.getProperty(Project::IDs::sourceOffsetSeconds, 0.0);
                clip.durationSeconds = (double)tree.getProperty(Project::IDs::durationSeconds, 0.0);
                clip.gainDb = (float)(double)tree.getProperty(Project::IDs::gainDb, 0.0f);
                clip.fadeInSeconds = (double)tree.getProperty(Project::IDs::fadeInSeconds, 0.0);
                clip.fadeOutSeconds = (double)tree.getProperty(Project::IDs::fadeOutSeconds, 0.0);
                clip.muted = (bool)tree.getProperty(Project::IDs::clipMuted, false);
                clip.colour = static_cast<uint32_t>((juce::int64)tree.getProperty(Project::IDs::colour, (juce::int64)0xff2ec4b6u));
                clip.loopEnabled = (bool)tree.getProperty(Project::IDs::clipLoopEnabled, false);
                clip.loopStartFrac = (float)(double)tree.getProperty(Project::IDs::clipLoopStartFrac, 0.0f);
                clip.loopEndFrac = (float)(double)tree.getProperty(Project::IDs::clipLoopEndFrac, 1.0f);
                clip.reverse = (bool)tree.getProperty(Project::IDs::clipReverse, false);
                audioEngine.getAudioTrackEngine().updateClip(audioTrackId, clip);
            }
        }
    }
    else if (tree.hasType(Project::IDs::NOTE))
    {
        // Note changed (moved, resized) — update live MIDI sequence in place without
        // wiping the loaded Master WAV reference or resetting playhead position.
        scheduleProjectMidiSync();
    }
}

void MainComponent::scheduleProjectMidiSync()
{
    if (suppressProjectMidiSync)
        return;

    if (audioEngine.isPlaying() && audioEngine.isRecordingArmed())
    {
        pendingMidiSyncAfterLiveRecord = true;
        return;
    }

    if (pendingProjectMidiSync)
        return;

    pendingProjectMidiSync = true;
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr)
            return;

        safeThis->pendingProjectMidiSync = false;
        if (safeThis->suppressProjectMidiSync)
            return;

        if (safeThis->audioEngine.isPlaying() && safeThis->audioEngine.isRecordingArmed())
        {
            safeThis->pendingMidiSyncAfterLiveRecord = true;
            return;
        }

        auto midi = safeThis->appState.getProjectState().exportCompedMidiFile();
        safeThis->audioEngine.updateMidiDataPreservingTransport(midi);
    });
}

void MainComponent::flushPendingLiveRecordMidiSync()
{
    if (!pendingMidiSyncAfterLiveRecord || suppressProjectMidiSync)
        return;

    pendingMidiSyncAfterLiveRecord = false;
    auto midi = appState.getProjectState().exportCompedMidiFile();
    audioEngine.updateMidiDataPreservingTransport(midi);
}

void MainComponent::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    if (newState == mmg::AudioEngine::TransportState::Stopped
        || newState == mmg::AudioEngine::TransportState::Paused)
    {
        flushPendingLiveRecordMidiSync();
    }
}

void MainComponent::transportLoopWrapped()
{
    flushPendingLiveRecordMidiSync();
}

void MainComponent::valueTreeChildAdded(juce::ValueTree& parent, juce::ValueTree& child)
{
    if (child.hasType(Project::IDs::NOTE))
    {
        scheduleProjectMidiSync();
    }
    else if (Project::ProjectState::isAudioTrack(child)
             || child.hasType(Project::IDs::AUDIO_CLIP)
             || child.hasType(Project::IDs::MIXER))
    {
        juce::ignoreUnused(parent);
        hydrateAudioTracksFromProjectState(false);
    }
}

void MainComponent::valueTreeChildRemoved(juce::ValueTree& parent, juce::ValueTree& child, int index)
{
    juce::ignoreUnused(index);
    if (child.hasType(Project::IDs::NOTE))
    {
        scheduleProjectMidiSync();
    }
    else if (Project::ProjectState::isAudioTrack(child))
    {
        const int audioTrackId = (int)child.getProperty(Project::IDs::audioTrackId, -1);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().removeTrack(audioTrackId);
    }
    else if (child.hasType(Project::IDs::TRACK) && parent.hasType(Project::IDs::MIXER))
    {
        // Close any open VST3 plugin editor windows safely before track indices shift or plugins unload
        closeAllPluginEditorWindows(false);
        int audioTrackIndex = -1;
        if (child.hasProperty(Project::IDs::midiChannel))
        {
            audioTrackIndex = (int)child.getProperty(Project::IDs::midiChannel);
        }
        else
        {
            const int removedTrackIndex = (int)child.getProperty(Project::IDs::index, -1);
            audioTrackIndex = resolveAudioTrackIndexForProjectTrack(removedTrackIndex);
        }
        if (audioTrackIndex >= 0)
            audioEngine.unloadTrackHostedInstrument(audioTrackIndex);
    }
    else if (child.hasType(Project::IDs::AUDIO_CLIP) && parent.hasType(Project::IDs::AUDIO_CLIPS))
    {
        auto trackParent = parent.getParent();
        if (Project::ProjectState::isAudioTrack(trackParent))
        {
            const int audioTrackId = (int)trackParent.getProperty(Project::IDs::audioTrackId, -1);
            const juce::String clipId = child.getProperty(Project::IDs::clipId).toString();
            if (audioTrackId > 0 && clipId.isNotEmpty())
                audioEngine.getAudioTrackEngine().removeClip(audioTrackId, clipId);
        }
    }
}

//==============================================================================
// TimelineComponent::Listener
void MainComponent::timelineSeekRequested(double positionSeconds)
{
    audioEngine.setPlaybackPosition(positionSeconds);
}

void MainComponent::loopRegionChanged(double startSeconds, double endSeconds)
{
    // Sync loop region to PianoRoll via VisualizationPanel
    if (visualizationPanel)
    {
        if (startSeconds >= 0 && endSeconds > startSeconds)
            visualizationPanel->setLoopRegion(startSeconds, endSeconds);
        else
            visualizationPanel->clearLoopRegion();
    }
    
    DBG("MainComponent: Loop region changed: " << startSeconds << " - " << endSeconds);
}

//==============================================================================
void MainComponent::startPythonServer()
{
    if (pythonManager && !pythonManager->isRunning())
    {
        DBG("MainComponent: Attempting to auto-start Python server asynchronously...");
        currentStatus = "Server starting...";

        juce::Component::SafePointer<MainComponent> safeThis(this);
        pythonManager->startServerAsync({}, {}, 9000, true, [safeThis](bool started)
        {
            if (safeThis == nullptr)
                return;

            if (started)
            {
                DBG("MainComponent: Python server started successfully");
                if (safeThis->currentStatus == "Server starting...")
                    safeThis->currentStatus = "Server ready";
            }
            else
            {
                DBG("MainComponent: Could not auto-start Python server");
                safeThis->currentStatus = "Server not found - start manually with: python main.py --server";
            }
            safeThis->repaint();
        });
    }
}

void MainComponent::stopPythonServer()
{
    // Send graceful shutdown via OSC first
    if (oscBridge && oscBridge->isConnected())
    {
        DBG("MainComponent: Sending shutdown command to Python server...");
        oscBridge->sendShutdown();
        
        // Give the server a moment to process the shutdown
        juce::Thread::sleep(500);
    }
    
    // Then stop the managed process
    if (pythonManager)
    {
        DBG("MainComponent: Stopping Python server process...");
        pythonManager->stopServer();
    }
}

void MainComponent::pollJsonRpcStatus()
{
    if (generationTaskId.isEmpty() || generationStatus == GenerationStatus::Completed
        || generationStatus == GenerationStatus::Error || generationStatus == GenerationStatus::Cancelled)
        return;

    jsonRpcPollInFlight = true;
    lastJsonRpcPollMs = juce::Time::currentTimeMillis();

    const auto taskId = generationTaskId;
    const int timeoutMs = jsonRpcTimeoutMs;
    juce::Component::SafePointer<MainComponent> safeThis(this);

    std::thread([safeThis, taskId, timeoutMs]()
    {
        juce::String responseText;
        juce::var responseJson;
        juce::String errorText;

        try
        {
            const juce::URL baseUrl("http://127.0.0.1:8765");

            juce::DynamicObject::Ptr req = new juce::DynamicObject();
            req->setProperty("jsonrpc", "2.0");
            req->setProperty("id", 1);
            req->setProperty("method", "get_status");

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("task_id", taskId);
            req->setProperty("params", juce::var(params.get()));

            const auto postData = juce::JSON::toString(juce::var(req.get()), false);
            const auto url = baseUrl.withPOSTData(postData);

            auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                               .withHttpRequestCmd("POST")
                               .withExtraHeaders("Content-Type: application/json\r\n")
                               .withConnectionTimeoutMs(timeoutMs)
                               .withNumRedirectsToFollow(0);

            if (auto stream = std::unique_ptr<juce::InputStream>(url.createInputStream(options)))
            {
                responseText = stream->readEntireStreamAsString();
                responseJson = juce::JSON::parse(responseText);
            }
            else
            {
                errorText = "No response (connection failed)";
            }
        }
        catch (const std::exception& e)
        {
            errorText = "Exception: " + juce::String(e.what());
        }
        catch (...)
        {
            errorText = "Unknown exception";
        }

        juce::MessageManager::callAsync([safeThis, taskId, responseJson, responseText, errorText]()
        {
            juce::ignoreUnused(responseText);
            if (safeThis == nullptr)
                return;
            safeThis->jsonRpcPollInFlight = false;

            // If the user started a new generation, ignore stale polls.
            if (taskId != safeThis->generationTaskId)
                return;

            if (errorText.isNotEmpty())
                return;

            if (!responseJson.isObject())
                return;

            auto* top = responseJson.getDynamicObject();
            if (!top)
                return;

            auto resultVar = top->getProperty("result");
            if (!resultVar.isObject())
                return;

            auto* statusObj = resultVar.getDynamicObject();
            if (!statusObj)
                return;

            const bool found = (bool) statusObj->getProperty("found");
            if (!found)
                return;

            // Progress (optional)
            if (auto progressVar = statusObj->getProperty("progress"); progressVar.isObject())
            {
                if (auto* progObj = progressVar.getDynamicObject())
                {
                    const float percent = (float) progObj->getProperty("percent");
                    const juce::String step = progObj->getProperty("step").toString();
                    const juce::String message = progObj->getProperty("message").toString();
                    if (message.isNotEmpty() || step.isNotEmpty())
                        safeThis->onProgress(percent, step, message.isNotEmpty() ? message : step);
                }
            }

            const juce::String status = statusObj->getProperty("status").toString().toLowerCase();
            if (status == "completed" || status == "failed" || status == "cancelled")
            {
                // If we didn't receive an OSC /complete, synthesize completion from JSON-RPC.
                if (auto resVar = statusObj->getProperty("result"); resVar.isObject())
                {
                    const auto resJsonStr = juce::JSON::toString(resVar, true);
                    const auto genResult = GenerationResult::fromJson(resJsonStr);

                    // Stop polling before dispatching completion UI.
                    safeThis->generationTaskId.clear();

                    if (genResult.success)
                        safeThis->onGenerationComplete(genResult);
                    else
                        safeThis->onError(genResult.errorCode != 0 ? genResult.errorCode : 201,
                                genResult.errorMessage.isNotEmpty() ? genResult.errorMessage
                                                                   : ("Generation " + status));
                    safeThis->jsonRpcMissingResultPolls = 0;
                }
                else
                {
                    safeThis->jsonRpcMissingResultPolls += 1;
                    safeThis->currentStatus = "Finalizing result...";
                    if (safeThis->jsonRpcMissingResultPolls >= 5)
                    {
                        safeThis->generationTaskId.clear();
                        safeThis->onError(201, "Backend reported completion but no result payload was returned");
                        safeThis->jsonRpcMissingResultPolls = 0;
                    }
                }
            }
        });
    }).detach();
}

//==============================================================================
void MainComponent::timerCallback()
{
    // 0. Keep Master WAV fader dim state synced and advance any active gain-safety ramp
    syncPlaybackModeAndSafetyRamp(true);
    tickMasterWavSafetyRamp();

    // 0b. Lightweight breathing pulse repaint while Neural Stem or minimized background generation is active
    const bool minimizedGenActive = (progressOverlay != nullptr
                                     && progressOverlay->isMinimizedToStatusBar()
                                     && appState.isGenerating());
    if (isNeuralStemGenerating || minimizedGenActive)
    {
        if (!statusBarRightBounds.isEmpty())
            repaint(statusBarRightBounds);
        else
            repaint(getLocalBounds().removeFromBottom(Layout::statusBarHeight));
    }

    // 1. Check Count-In completion (30 Hz -> launches audio recording cleanly on downbeat)
    auto& ate = audioEngine.getAudioTrackEngine();
    if (pendingAudioRecordAfterCountIn && ate.consumeCountInFinishedFlag())
    {
        beginAudioRecordingNow();
    }

    // 2. Collect retired AudioTrackEngine buffers and Live FX chains safely on the message thread
    ate.collectRetiredAssets();
    audioEngine.collectRetiredLiveFxChains();

    // Delayed OSC setup on first timer call
    if (!oscBridge)
    {
        setupOSCConnection();
        
        // Only scan local expansions if startup did not already initialize catalog/expansions
        if (!localExpansionsInitialized)
            scanLocalExpansions();
        return;
    }
    
    if (!localExpansionsInitialized)
        scanLocalExpansions();
    
    // Periodic health check (throttled to ~500 ms so 30 Hz timer never spams OSC connects)
    const auto nowMs = juce::Time::currentTimeMillis();
    if (!oscBridge->isConnected() && (nowMs - lastOscReconnectAttemptMs >= 500))
    {
        lastOscReconnectAttemptMs = nowMs;
        oscBridge->connect();
    }

    // JSON-RPC polling fallback for generation observability.
    // This fixes "hung" UX when OSC /progress or /complete is missed but the backend is still working.
    if ((generationStatus == GenerationStatus::RequestSent || generationStatus == GenerationStatus::Acknowledged)
        && generationTaskId.isNotEmpty())
    {
        if (!jsonRpcPollInFlight && (lastJsonRpcPollMs == 0 || nowMs - lastJsonRpcPollMs >= jsonRpcPollIntervalMs))
            pollJsonRpcStatus();
    }
}

//==============================================================================
bool MainComponent::keyPressed(const juce::KeyPress& key)
{
    // Ctrl+S / Ctrl+Shift+S: Save Project / Save As (works anywhere in the window)
    if (key.getModifiers().isCommandDown() && (key.getKeyCode() == 'S' || key.getKeyCode() == 's'))
    {
        promptSaveProject(key.getModifiers().isShiftDown(), false);
        return true;
    }

    // ==========================================================================
    // Skip global shortcuts if a TextEditor has keyboard focus
    // This allows normal text editing (paste, cut, copy, etc.)
    // ==========================================================================
    auto* focusedComponent = juce::Component::getCurrentlyFocusedComponent();
    if (dynamic_cast<juce::TextEditor*>(focusedComponent) != nullptr)
    {
        // Let text editing keys pass through to TextEditor
        // Only handle Escape to unfocus
        if (key.isKeyCode(juce::KeyPress::escapeKey))
        {
            focusedComponent->giveAwayKeyboardFocus();
            currentStatus = "Exited text input";
            return true;
        }
        // Don't consume any other keys - let TextEditor handle them
        return false;
    }

    // Slice 16.2: Never let stray Enter inside AudioStemInspector, ApolloSynthInspector,
    // or StemStudioPopOutContent bubble to unrelated buttons (e.g., Test Tone or Reset).
    if (key.isKeyCode(juce::KeyPress::returnKey) && focusedComponent != nullptr)
    {
        if (dynamic_cast<UI::AudioStemInspector*>(focusedComponent) != nullptr
            || dynamic_cast<UI::ApolloSynthInspector*>(focusedComponent) != nullptr
            || dynamic_cast<UI::StemStudioPopOutContent*>(focusedComponent) != nullptr
            || focusedComponent->findParentComponentOfClass<UI::AudioStemInspector>() != nullptr
            || focusedComponent->findParentComponentOfClass<UI::ApolloSynthInspector>() != nullptr
            || focusedComponent->findParentComponentOfClass<UI::StemStudioPopOutContent>() != nullptr)
        {
            return true;
        }
    }

    // Route QWERTY pad keys & active Key Learn capture to the MPC 16-Pad Deck when visible
    if (visualizationPanel && visualizationPanel->handlePadKeyPressed(key))
        return true;
    
    // ==========================================================================
    // Transport Controls (DAW-standard shortcuts)
    // ==========================================================================
    
    // Space: Toggle Play/Pause (or stop & commit active Audio Track recording / cancel Count-In)
    if (key.isKeyCode(juce::KeyPress::spaceKey))
    {
        if (audioEngine.getAudioTrackEngine().isCountingIn() || pendingAudioRecordAfterCountIn)
        {
            audioEngine.getAudioTrackEngine().cancelCountIn();
            pendingAudioRecordAfterCountIn = false;
            currentStatus = "Count-In cancelled";
            repaint();
            return true;
        }
        if (audioEngine.isAudioRecording())
        {
            stopAndCommitAudioRecording(true);
            return true;
        }
        if (audioEngine.isPlaying())
            audioEngine.pause();
        else
            audioEngine.play();

        if (audioEngine.isPlaying())
        {
            if (audioEngine.hasAudioFileLoaded())
                currentStatus = "Playing loaded audio file/reference";
            else if (audioEngine.hasMidiLoaded())
                currentStatus = "Playing dry/unmastered MIDI preview (no live FX/mastering)";
            else
                currentStatus = "Playing";
        }
        else
        {
            if (audioEngine.hasAudioFileLoaded())
                currentStatus = "Paused loaded audio file/reference";
            else if (audioEngine.hasMidiLoaded())
                currentStatus = "Paused dry/unmastered MIDI preview (no live FX/mastering)";
            else
                currentStatus = "Paused";
        }
        return true;
    }
    
    // Home: Return to start (position 0)
    if (key.isKeyCode(juce::KeyPress::homeKey))
    {
        if (key.getModifiers().isShiftDown() && timelineComponent && timelineComponent->hasLoopRegion())
        {
            // Shift+Home: Go to loop start
            audioEngine.setPlaybackPosition(timelineComponent->getLoopRegionStart());
            currentStatus = "At loop start";
        }
        else
        {
            // Home: Go to start
            audioEngine.setPlaybackPosition(0.0);
            currentStatus = "At start";
        }
        return true;
    }
    
    // End: Go to end of track
    if (key.isKeyCode(juce::KeyPress::endKey))
    {
        if (key.getModifiers().isShiftDown() && timelineComponent && timelineComponent->hasLoopRegion())
        {
            // Shift+End: Go to loop end
            audioEngine.setPlaybackPosition(timelineComponent->getLoopRegionEnd());
            currentStatus = "At loop end";
        }
        else
        {
            // End: Go to end
            double duration = audioEngine.getTotalDuration();
            if (duration > 0)
            {
                audioEngine.setPlaybackPosition(duration);
                currentStatus = "At end";
            }
        }
        return true;
    }
    
    // Shift+Up / Shift+Down: laptop-friendly jump to song start / track end (no Home/End keys needed)
    if ((key.isKeyCode(juce::KeyPress::upKey) || key.isKeyCode(juce::KeyPress::downKey))
        && key.getModifiers().isShiftDown() && !key.getModifiers().isCommandDown()
        && !key.getModifiers().isAltDown())
    {
        if (key.isKeyCode(juce::KeyPress::upKey))
        {
            audioEngine.setPlaybackPosition(0.0);
            currentStatus = "At start";
        }
        else
        {
            const double duration = audioEngine.getTotalDuration();
            if (duration > 0)
            {
                audioEngine.setPlaybackPosition(duration);
                currentStatus = "At end";
            }
        }
        return true;
    }

    // R: Global Audio Track Record toggle (guarded above against TextEditor & MPC QWERTY pad keys)
    if ((key.getKeyCode() == 'R' || key.getKeyCode() == 'r')
        && !key.getModifiers().isCommandDown() && !key.getModifiers().isAltDown())
    {
        toggleGlobalAudioRecord();
        return true;
    }

    // C: Metronome Click toggle
    if ((key.getKeyCode() == 'C' || key.getKeyCode() == 'c')
        && !key.getModifiers().isCommandDown() && !key.getModifiers().isAltDown())
    {
        auto& ate = audioEngine.getAudioTrackEngine();
        const bool nextClick = !ate.isClickEnabled();
        ate.setClickEnabled(nextClick);
        currentStatus = nextClick ? "Metronome Click ON" : "Metronome Click OFF";
        if (transportBar)
        {
            transportBar->syncClickAndCountInFromEngine();
            transportBar->showTransientStatus(currentStatus, AppColours::primaryLight);
        }
        repaint();
        return true;
    }

    // L: Toggle loop on/off
    if (key.isKeyCode('l') && !key.getModifiers().isCommandDown())
    {
        bool currentLooping = audioEngine.isLooping();
        audioEngine.setLooping(!currentLooping);
        currentStatus = audioEngine.isLooping() ? "Loop ON" : "Loop OFF";
        return true;
    }

    // Delete/Backspace: Delete selected Audio Clip first if one is selected in Arrange View
    if ((key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
        && visualizationPanel && visualizationPanel->deleteSelectedAudioClip())
    {
        currentStatus = "Deleted audio clip";
        repaint();
        return true;
    }
    
    // Delete/Backspace on loop region: Clear loop
    if ((key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
        && timelineComponent && timelineComponent->hasLoopRegion())
    {
        timelineComponent->clearLoopRegion();
        currentStatus = "Loop region cleared";
        return true;
    }
    
    // ==========================================================================
    // Navigation (Bar/Beat Skipping)
    // ==========================================================================
    
    // Arrow keys for navigation
    if (key.isKeyCode(juce::KeyPress::leftKey) || key.isKeyCode(juce::KeyPress::rightKey))
    {
        double currentPos = audioEngine.getPlaybackPosition();
        const double nativeBpm = audioEngine.getNativeBpm();
        const double bpm = (std::isfinite(nativeBpm) && nativeBpm > 0.0)
            ? nativeBpm
            : (double)juce::jlimit(40, 240, appState.getBPM());
        double secondsPerBeat = 60.0 / bpm;
        double secondsPerBar = secondsPerBeat * 4.0;  // Assume 4/4 time

        // Laptop-friendly absolute jumps (checked before the relative skips below):
        //   Ctrl+Shift+Left/Right = song start / track end
        //   Alt+Left/Right        = active loop region start / end (falls back to song start / track end)
        {
            const auto mods = key.getModifiers();
            const bool isRight = key.isKeyCode(juce::KeyPress::rightKey);
            const bool ctrlShift = mods.isCommandDown() && mods.isShiftDown();
            const bool altOnly = mods.isAltDown() && !mods.isCommandDown() && !mods.isShiftDown();

            if (ctrlShift || altOnly)
            {
                const bool useLoop = altOnly && timelineComponent && timelineComponent->hasLoopRegion();
                if (isRight)
                {
                    const double duration = audioEngine.getTotalDuration();
                    if (useLoop)
                    {
                        audioEngine.setPlaybackPosition(timelineComponent->getLoopRegionEnd());
                        currentStatus = "At loop end";
                    }
                    else if (duration > 0)
                    {
                        audioEngine.setPlaybackPosition(duration);
                        currentStatus = "At end";
                    }
                }
                else if (useLoop)
                {
                    audioEngine.setPlaybackPosition(timelineComponent->getLoopRegionStart());
                    currentStatus = "At loop start";
                }
                else
                {
                    audioEngine.setPlaybackPosition(0.0);
                    currentStatus = "At start";
                }
                return true;
            }
        }
        
        double skipAmount;
        juce::String skipType;
        
        if (key.getModifiers().isShiftDown())
        {
            // Shift+Arrow: Fine control (1 beat)
            skipAmount = secondsPerBeat;
            skipType = "beat";
        }
        else if (key.getModifiers().isCommandDown())
        {
            // Ctrl+Arrow: Skip 4 bars
            skipAmount = secondsPerBar * 4.0;
            skipType = "4 bars";
        }
        else
        {
            // Arrow: Skip 1 bar
            skipAmount = secondsPerBar;
            skipType = "bar";
        }
        
        double newPos;
        if (key.isKeyCode(juce::KeyPress::rightKey))
        {
            newPos = juce::jmin(currentPos + skipAmount, audioEngine.getTotalDuration());
            currentStatus = "Skip forward " + skipType;
        }
        else
        {
            newPos = juce::jmax(currentPos - skipAmount, 0.0);
            currentStatus = "Skip back " + skipType;
        }
        
        audioEngine.setPlaybackPosition(newPos);
        return true;
    }
    
    // ==========================================================================
    // Undo/Redo (Standard shortcuts)
    // ==========================================================================
    
    // Undo: Ctrl+Z / Redo: Ctrl+Shift+Z (match both uppercase VK_Z on Windows and lowercase 'z')
    if (key.getModifiers().isCommandDown() && (key.getKeyCode() == 'Z' || key.getKeyCode() == 'z'))
    {
        if (key.getModifiers().isShiftDown())
        {
            // Redo: Ctrl+Shift+Z
            appState.getProjectState().redo();
            currentStatus = "Redo";
        }
        else
        {
            // Undo: Ctrl+Z
            appState.getProjectState().undo();
            currentStatus = "Undo";
        }
        repaint();
        return true;
    }
    
    // Redo: Ctrl+Y (Windows standard; match both uppercase VK_Y and lowercase 'y')
    if (key.getModifiers().isCommandDown() && (key.getKeyCode() == 'Y' || key.getKeyCode() == 'y'))
    {
        appState.getProjectState().redo();
        currentStatus = "Redo";
        repaint();
        return true;
    }
    
    // ==========================================================================
    // Quick Generation (G key)
    // ==========================================================================
    
    // G: Focus prompt panel (for quick generation)
    if (key.isKeyCode('g') && !key.getModifiers().isCommandDown() && !key.getModifiers().isAltDown())
    {
        if (promptPanel)
        {
            // This would focus the prompt input - requires grabKeyboardFocus on the TextEditor
            // For now, just indicate the intent
            currentStatus = "Press Enter in prompt to generate";
        }
        return true;
    }
    
    // Escape: Stop playback / recording or cancel count-in
    if (key.isKeyCode(juce::KeyPress::escapeKey))
    {
        if (audioEngine.getAudioTrackEngine().isCountingIn() || pendingAudioRecordAfterCountIn)
        {
            audioEngine.getAudioTrackEngine().cancelCountIn();
            pendingAudioRecordAfterCountIn = false;
            currentStatus = "Count-In cancelled";
            repaint();
            return true;
        }
        if (audioEngine.isAudioRecording())
        {
            stopAndCommitAudioRecording(true);
            return true;
        }
        if (audioEngine.isPlaying())
        {
            audioEngine.stop();
            currentStatus = "Stopped";
        }
        return true;
    }
    
    return false;
}

bool MainComponent::keyStateChanged(bool /*isKeyDown*/)
{
    if (visualizationPanel != nullptr)
        visualizationPanel->handlePadKeyStateChanged();
    return false;
}
