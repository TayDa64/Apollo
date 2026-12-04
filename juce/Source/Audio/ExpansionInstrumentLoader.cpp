/*
  ==============================================================================

    ExpansionInstrumentLoader.cpp
    
    Implementation of expansion/XPM parsing and instrument catalog building.

  ==============================================================================
*/

#include "ExpansionInstrumentLoader.h"
#include <algorithm>

namespace mmg
{

//==============================================================================
ExpansionInstrumentLoader::ExpansionInstrumentLoader() {}

bool ExpansionInstrumentLoader::shouldSkipDirectoryName(const juce::String& dirName)
{
    if (dirName.isEmpty())
        return true;
    if (dirName.startsWithChar('.') || dirName.startsWithChar('_'))
        return true;
    if (dirName.equalsIgnoreCase("__MACOSX") || dirName.equalsIgnoreCase(".git"))
        return true;
    return false;
}

void ExpansionInstrumentLoader::collectXpmFilesRecursive(const juce::File& folder,
                                                         int currentDepth,
                                                         int maxDepth,
                                                         juce::Array<juce::File>& outFiles)
{
    if (currentDepth > maxDepth || !folder.isDirectory())
        return;

    auto childFiles = folder.findChildFiles(juce::File::findFiles, false);
    for (const auto& file : childFiles)
    {
        if (file.hasFileExtension("xpm"))
            outFiles.add(file);
    }

    if (currentDepth == maxDepth)
        return;

    auto subDirs = folder.findChildFiles(juce::File::findDirectories, false);
    for (const auto& subDir : subDirs)
    {
        if (shouldSkipDirectoryName(subDir.getFileName()))
            continue;

        collectXpmFilesRecursive(subDir, currentDepth + 1, maxDepth, outFiles);
    }
}

//==============================================================================
// Scanning
//==============================================================================

bool ExpansionInstrumentLoader::scanExpansion(const juce::File& expansionFolder)
{
    if (!expansionFolder.isDirectory())
        return false;

    DBG("ExpansionInstrumentLoader: Scanning " << expansionFolder.getFullPathName());

    // Collect ALL .xpm files recursively across all nested and sibling subfolders (up to depth 10)
    juce::Array<juce::File> xpmFiles;
    collectXpmFilesRecursive(expansionFolder, 0, 10, xpmFiles);

    if (xpmFiles.isEmpty())
    {
        DBG("  No XPM files found");
        return false;
    }

    // Sort deterministically by full path so ordering is stable across filesystems
    std::sort(xpmFiles.begin(), xpmFiles.end(),
              [](const juce::File& a, const juce::File& b)
              {
                  return a.getFullPathName().compareIgnoreCase(b.getFullPathName()) < 0;
              });

    DBG("  Found " << xpmFiles.size() << " XPM files");

    // Determine expansion root & display name
    // If all XPM files live directly inside a single nested folder with a different name
    // (classic MPC wrapper /Pack/Pack-1.0/Pack/*.xpm), keep clean expansion metadata.
    juce::File commonContentFolder = expansionFolder;
    {
        bool allSameParent = true;
        juce::File firstParent = xpmFiles[0].getParentDirectory();
        for (int i = 1; i < xpmFiles.size(); ++i)
        {
            if (xpmFiles[i].getParentDirectory() != firstParent)
            {
                allSameParent = false;
                break;
            }
        }
        if (allSameParent && firstParent.exists())
            commonContentFolder = firstParent;
    }

    ExpansionDefinition expansion;
    expansion.path = expansionFolder;
    expansion.name = expansionFolder.getFileName();

    // Try to extract version from root folder name (e.g. "Funk o Rama-1.0.5")
    juce::String parentName = expansionFolder.getFileName();
    auto dashIndex = parentName.lastIndexOf("-");
    if (dashIndex > 0)
    {
        juce::String suffix = parentName.substring(dashIndex + 1).trim();
        if (suffix.isNotEmpty() && suffix.containsOnly("0123456789."))
        {
            expansion.version = suffix;
            expansion.name = parentName.substring(0, dashIndex).trim();
        }
    }

    if (expansion.name.isEmpty())
        expansion.name = commonContentFolder.getFileName();

    expansion.id = sanitizeId(expansion.name);

    // Parse each discovered XPM file across all subfolders
    for (const auto& xpmFile : xpmFiles)
    {
        InstrumentDefinition instrument;

        if (parseXpmFile(xpmFile, instrument))
        {
            const juce::String pathCategory = categorizeInstrumentFromPath(xpmFile, expansionFolder, instrument.name);
            if (pathCategory.isNotEmpty())
                instrument.category = pathCategory;

            instrument.isChromatic = (instrument.category == "bass" ||
                                      instrument.category == "keys" ||
                                      instrument.category == "synth" ||
                                      instrument.category == "pad" ||
                                      instrument.category == "guitar" ||
                                      instrument.category == "lead" ||
                                      instrument.category == "brass" ||
                                      instrument.category == "strings");

            instrument.expansionId = expansion.id;
            instrument.expansionName = expansion.name;
            instrument.expansionPath = xpmFile.getParentDirectory();

            // Disambiguate duplicate instrument IDs across sibling folders while preserving
            // backward-compatible sanitizeId(programName) for unique instruments.
            if (instrumentLookup.find(instrument.id) != instrumentLookup.end()
                && instrumentLookup[instrument.id].xpmFile != xpmFile)
            {
                juce::String parentSlug = sanitizeId(xpmFile.getParentDirectory().getFileName());
                if (parentSlug.isNotEmpty())
                    instrument.id = instrument.id + "_" + parentSlug;
                int disambig = 2;
                juce::String baseId = instrument.id;
                while (instrumentLookup.find(instrument.id) != instrumentLookup.end()
                       && instrumentLookup[instrument.id].xpmFile != xpmFile)
                {
                    instrument.id = baseId + "_" + juce::String(disambig++);
                }
            }

            // Add to category
            expansion.instruments[instrument.category].push_back(instrument);
            if (!expansion.categories.contains(instrument.category))
                expansion.categories.add(instrument.category);

            // Add to lookup
            instrumentLookup[instrument.id] = instrument;

            DBG("  Loaded: " << instrument.name << " (" << instrument.category << ") with "
                << instrument.zones.size() << " zones");
        }
    }

    if (expansion.getTotalInstrumentCount() > 0)
    {
        const juce::String expId = expansion.id;
        const juce::String expName = expansion.name;
        const int totalCount = expansion.getTotalInstrumentCount();
        expansions[expId] = std::move(expansion);
        DBG("  Expansion loaded: " << expName << " with " << totalCount << " instruments");
        return true;
    }

    return false;
}

int ExpansionInstrumentLoader::scanExpansionsDirectory(const juce::File& expansionsDir)
{
    if (!expansionsDir.isDirectory())
        return 0;

    int count = 0;
    auto subDirs = expansionsDir.findChildFiles(juce::File::findDirectories, false);

    for (const auto& dir : subDirs)
    {
        if (shouldSkipDirectoryName(dir.getFileName()))
            continue;
        if (scanExpansion(dir))
            count++;
    }

    if (count == 0)
    {
        // Also support pointing directly at a single expansion folder containing XPMs
        if (scanExpansion(expansionsDir))
            count = 1;
    }

    DBG("ExpansionInstrumentLoader: Loaded " << count << " expansions with "
        << getTotalInstrumentCount() << " total instruments");

    return count;
}

void ExpansionInstrumentLoader::clear()
{
    expansions.clear();
    instrumentLookup.clear();
}

//==============================================================================
// Catalog Access
//==============================================================================

const ExpansionDefinition* ExpansionInstrumentLoader::getExpansion(const juce::String& id) const
{
    auto it = expansions.find(id);
    return it != expansions.end() ? &it->second : nullptr;
}

std::map<juce::String, std::vector<const InstrumentDefinition*>> 
ExpansionInstrumentLoader::getInstrumentsByCategory() const
{
    std::map<juce::String, std::vector<const InstrumentDefinition*>> result;
    
    for (const auto& [expId, expansion] : expansions)
    {
        for (const auto& [category, instruments] : expansion.instruments)
        {
            for (const auto& inst : instruments)
            {
                result[category].push_back(&instrumentLookup.at(inst.id));
            }
        }
    }
    
    return result;
}

const InstrumentDefinition* ExpansionInstrumentLoader::getInstrument(const juce::String& instrumentId) const
{
    auto it = instrumentLookup.find(instrumentId);
    return it != instrumentLookup.end() ? &it->second : nullptr;
}

std::vector<const InstrumentDefinition*> 
ExpansionInstrumentLoader::getInstrumentsInCategory(const juce::String& category) const
{
    std::vector<const InstrumentDefinition*> result;
    
    for (const auto& [expId, expansion] : expansions)
    {
        auto it = expansion.instruments.find(category);
        if (it != expansion.instruments.end())
        {
            for (const auto& inst : it->second)
            {
                result.push_back(&instrumentLookup.at(inst.id));
            }
        }
    }
    
    return result;
}

juce::StringArray ExpansionInstrumentLoader::getCategories() const
{
    juce::StringArray categories;
    
    for (const auto& [expId, expansion] : expansions)
    {
        for (const auto& cat : expansion.categories)
        {
            if (!categories.contains(cat))
                categories.add(cat);
        }
    }
    
    // Sort in preferred order
    juce::StringArray sortedCategories;
    juce::StringArray preferredOrder = { "bass", "keys", "synth", "pad", "drums", "drumkits", "guitar", "vocals", "fx" };
    
    for (const auto& preferred : preferredOrder)
    {
        if (categories.contains(preferred))
            sortedCategories.add(preferred);
    }
    
    // Add any remaining
    for (const auto& cat : categories)
    {
        if (!sortedCategories.contains(cat))
            sortedCategories.add(cat);
    }
    
    return sortedCategories;
}

int ExpansionInstrumentLoader::getTotalInstrumentCount() const
{
    int total = 0;
    for (const auto& [id, exp] : expansions)
        total += exp.getTotalInstrumentCount();
    return total;
}

//==============================================================================
// XPM Parsing
//==============================================================================

bool ExpansionInstrumentLoader::parseXpmFile(const juce::File& xpmFile, InstrumentDefinition& outInstrument)
{
    // Parse XML structure of XPM file
    auto xml = juce::XmlDocument::parse(xpmFile);
    
    if (!xml)
    {
        DBG("  Failed to parse: " << xpmFile.getFileName());
        return false;
    }
    
    DBG("  Parsing XPM: " << xpmFile.getFileName());
    DBG("    Root element: " << xml->getTagName());
    
    // Navigate to Program element
    // XPM files have structure: <MPCVObject><Program type="Keygroup">...
    auto* program = xml->getChildByName("Program");
    if (!program)
    {
        // Try MPCVObject wrapper
        auto* mpcvObj = xml->getChildByName("MPCVObject");
        if (mpcvObj)
            program = mpcvObj->getChildByName("Program");
        
        // Or the root might be MPCVObject itself
        if (!program && xml->getTagName() == "MPCVObject")
            program = xml->getChildByName("Program");
    }
    
    if (!program)
    {
        DBG("    No Program element found in: " << xpmFile.getFileName());
        return false;
    }
    
    DBG("    Found Program element");
    
    // Get program name
    auto* nameElement = program->getChildByName("ProgramName");
    juce::String programName = nameElement ? nameElement->getAllSubText() : xpmFile.getFileNameWithoutExtension();
    
    outInstrument.xpmFile = xpmFile;
    outInstrument.name = programName;
    outInstrument.category = categorizeInstrument(programName);
    outInstrument.id = sanitizeId(programName);
    
    // Parse instrument settings
    auto* monoElement = program->getChildByName("Mono");
    outInstrument.isMono = monoElement && monoElement->getAllSubText().equalsIgnoreCase("true");
    
    auto* polyElement = program->getChildByName("Program_Polyphony");
    outInstrument.polyphony = polyElement ? polyElement->getAllSubText().getIntValue() : 8;
    if (outInstrument.polyphony < 1) outInstrument.polyphony = 8;
    
    // Parse instruments (key zones)
    auto* instruments = program->getChildByName("Instruments");
    if (!instruments)
    {
        DBG("    No Instruments element in: " << xpmFile.getFileName());
        return false;
    }
    
    DBG("    Found Instruments element");
    
    // Each Instrument element defines a key zone
    int zoneCount = 0;
    for (auto* inst : instruments->getChildIterator())
    {
        if (inst->getTagName() != "Instrument")
            continue;
        
        int lowNote = 0, highNote = 127;
        
        // Get note range for this zone
        auto* lowNoteEl = inst->getChildByName("LowNote");
        auto* highNoteEl = inst->getChildByName("HighNote");
        
        if (lowNoteEl)
            lowNote = lowNoteEl->getAllSubText().getIntValue();
        if (highNoteEl)
            highNote = highNoteEl->getAllSubText().getIntValue();
        
        // Parse layers (samples) within this instrument
        auto* layers = inst->getChildByName("Layers");
        if (!layers)
            continue;
        
        for (auto* layer : layers->getChildIterator())
        {
            if (layer->getTagName() != "Layer")
                continue;
            
            auto* activeEl = layer->getChildByName("Active");
            if (activeEl && activeEl->getAllSubText().equalsIgnoreCase("false"))
                continue;
            
            auto* sampleNameEl = layer->getChildByName("SampleName");
            if (!sampleNameEl)
                continue;
            
            juce::String sampleName = sampleNameEl->getAllSubText();
            if (sampleName.isEmpty())
                continue;
            
            SampleZone zone;
            zone.sampleName = sampleName;
            zone.lowNote = lowNote;
            zone.highNote = highNote;
            
            // Get root note
            auto* rootNoteEl = layer->getChildByName("RootNote");
            if (rootNoteEl)
            {
                int xpmRootNote = rootNoteEl->getAllSubText().getIntValue();
                // XPM uses a different numbering - convert to standard MIDI
                // XPM: C0 = 25, standard MIDI: C0 = 24
                zone.rootNote = xpmRootNote - 1;  // Approximate conversion
            }
            
            // Get velocity range
            auto* velStartEl = layer->getChildByName("VelStart");
            auto* velEndEl = layer->getChildByName("VelEnd");
            if (velStartEl)
                zone.lowVelocity = velStartEl->getAllSubText().getIntValue();
            if (velEndEl)
                zone.highVelocity = velEndEl->getAllSubText().getIntValue();
            
            // Get volume and pan
            auto* volumeEl = layer->getChildByName("Volume");
            auto* panEl = layer->getChildByName("Pan");
            if (volumeEl)
                zone.volume = (float)volumeEl->getAllSubText().getDoubleValue();
            if (panEl)
                zone.pan = (float)panEl->getAllSubText().getDoubleValue();
            
            // Resolve sample file path relative to the XPM's own directory (or Samples/ subfolder)
            const juce::File xpmDir = xpmFile.getParentDirectory();
            juce::File sampleFile = xpmDir.getChildFile(sampleName + ".WAV");
            if (!sampleFile.existsAsFile())
                sampleFile = xpmDir.getChildFile(sampleName + ".wav");
            if (!sampleFile.existsAsFile())
                sampleFile = xpmDir.getChildFile(sampleName);
            if (!sampleFile.existsAsFile())
                sampleFile = xpmDir.getChildFile("Samples").getChildFile(sampleName + ".wav");
            if (!sampleFile.existsAsFile())
                sampleFile = xpmDir.getChildFile("Samples").getChildFile(sampleName + ".WAV");
            
            if (sampleFile.existsAsFile())
            {
                zone.sampleFile = sampleFile;
                outInstrument.zones.push_back(zone);
                zoneCount++;
            }
            else
            {
                DBG("    Sample not found: " << sampleName << " at " << sampleFile.getFullPathName());
            }
        }
    }
    
    DBG("    Total zones loaded: " << zoneCount);
    
    // Determine if chromatic based on category
    outInstrument.isChromatic = (outInstrument.category == "bass" || 
                                  outInstrument.category == "keys" ||
                                  outInstrument.category == "synth" ||
                                  outInstrument.category == "pad");
    
    return !outInstrument.zones.empty();
}

juce::String ExpansionInstrumentLoader::categorizeInstrument(const juce::String& filename) const
{
    for (const auto& pattern : categoryPatterns)
    {
        if (filename.startsWithIgnoreCase(pattern.prefix))
            return pattern.category;
    }
    return "other";
}

juce::String ExpansionInstrumentLoader::categorizeInstrumentFromPath(const juce::File& xpmFile,
                                                                     const juce::File& rootFolder,
                                                                     const juce::String& programName) const
{
    // Preserve exact legacy prefix classification when it matches
    const juce::String legacyCat = categorizeInstrument(programName);
    if (legacyCat != "other")
        return legacyCat;

    const juce::String relPath = xpmFile.getRelativePathFrom(rootFolder).replaceCharacter('\\', '/');
    const juce::String combined = (relPath + " " + programName).toLowerCase();

    if (combined.contains("drumkit") || combined.contains("kit-") || combined.contains("/kits/") || combined.contains(" kit"))
        return "drumkits";
    if (combined.contains("drum") || combined.contains("kick") || combined.contains("snare")
        || combined.contains("hihat") || combined.contains("hi-hat") || combined.contains("perc")
        || combined.contains("clap") || combined.contains("cymbal"))
        return "drums";
    if (combined.contains("bass") || combined.contains("808") || combined.contains("sub") || combined.contains("moog"))
        return "bass";
    if (combined.contains("pad") || combined.contains("atmos") || combined.contains("drone"))
        return "pad";
    if (combined.contains("key") || combined.contains("piano") || combined.contains("rhodes")
        || combined.contains("rhds") || combined.contains("wurli") || combined.contains("clav")
        || combined.contains("organ"))
        return "keys";
    if (combined.contains("lead") || combined.contains("synth") || combined.contains("whine")
        || combined.contains("whistle") || combined.contains("talkbox") || combined.contains("saw"))
        return "synth";
    if (combined.contains("brass") || combined.contains("horn") || combined.contains("trumpet") || combined.contains("sax"))
        return "brass";
    if (combined.contains("string") || combined.contains("violin") || combined.contains("cello") || combined.contains("orch"))
        return "strings";
    if (combined.contains("guitar") || combined.contains("gtr") || combined.contains("krar"))
        return "guitar";
    if (combined.contains("vocal") || combined.contains("vox") || combined.contains("choir"))
        return "vocals";
    if (combined.contains("/fx/") || combined.contains("_fx") || combined.contains("-fx")
        || combined.contains("riser") || combined.contains("sweep") || combined.contains("impact"))
        return "fx";

    return "other";
}

juce::String ExpansionInstrumentLoader::sanitizeId(const juce::String& name) const
{
    juce::String id = name.toLowerCase()
                          .replace(" ", "_")
                          .replace("-", "_")
                          .retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_");
    return id;
}

} // namespace mmg
