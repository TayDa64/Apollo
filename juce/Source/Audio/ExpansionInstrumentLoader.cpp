/*
  ==============================================================================

    ExpansionInstrumentLoader.cpp
    
    Implementation of expansion/XPM parsing and instrument catalog building.

  ==============================================================================
*/

#include "ExpansionInstrumentLoader.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>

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

    // Parse each discovered XPM file across all subfolders BEFORE taking loaderLock
    // so slow disk/XML I/O never blocks audio or UI lookups.
    std::vector<InstrumentDefinition> parsedInstruments;
    for (const auto& xpmFile : xpmFiles)
    {
        InstrumentDefinition instrument;
        bool hasExplicitProgramType = false;

        if (parseXpmFileInternal(xpmFile, instrument, &hasExplicitProgramType))
        {
            const juce::String pathCategory = categorizeInstrumentFromPath(xpmFile, expansionFolder, instrument.name);
            if (pathCategory.isNotEmpty())
                instrument.category = pathCategory;

            if (!hasExplicitProgramType)
            {
                instrument.isChromatic = (instrument.category == "bass" ||
                                          instrument.category == "keys" ||
                                          instrument.category == "synth" ||
                                          instrument.category == "pad" ||
                                          instrument.category == "guitar" ||
                                          instrument.category == "lead" ||
                                          instrument.category == "brass" ||
                                          instrument.category == "strings");
            }

            instrument.expansionName = expansion.name;
            instrument.expansionPath = xpmFile.getParentDirectory();
            parsedInstruments.push_back(std::move(instrument));
        }
    }

    if (parsedInstruments.empty())
        return false;

    const juce::ScopedLock lock(loaderLock);

    // Resolve expansion ID collisions across sibling folders without clobbering existing entries.
    // Re-scanning the exact same folder path merges cleanly in place; a different folder path
    // with the same base ID gets a deterministic disambiguated ID.
    juce::String targetExpId = expansion.id;
    bool mergingIntoExistingSamePath = false;
    {
        auto existingExpIt = expansions.find(targetExpId);
        if (existingExpIt != expansions.end())
        {
            if (existingExpIt->second.path == expansion.path)
            {
                mergingIntoExistingSamePath = true;
            }
            else
            {
                const juce::String parentSlug = sanitizeId(expansionFolder.getParentDirectory().getFileName());
                if (parentSlug.isNotEmpty() && parentSlug != targetExpId)
                    targetExpId = targetExpId + "_" + parentSlug;

                const juce::String baseExpId = targetExpId;
                int expDisambig = 2;
                while (expansions.find(targetExpId) != expansions.end()
                       && expansions[targetExpId].path != expansion.path)
                {
                    targetExpId = baseExpId + "_" + juce::String(expDisambig++);
                }

                if (expansions.find(targetExpId) != expansions.end()
                    && expansions[targetExpId].path == expansion.path)
                {
                    mergingIntoExistingSamePath = true;
                }
            }
        }
    }

    expansion.id = targetExpId;
    ExpansionDefinition& targetExp = mergingIntoExistingSamePath ? expansions[targetExpId] : expansion;

    for (auto& instrument : parsedInstruments)
    {
        instrument.expansionId = targetExpId;

        // Disambiguate duplicate instrument IDs across sibling folders while preserving
        // backward-compatible sanitizeId(programName) for unique instruments.
        if (instrumentLookup.find(instrument.id) != instrumentLookup.end()
            && instrumentLookup[instrument.id].xpmFile != instrument.xpmFile)
        {
            const juce::String parentSlug = sanitizeId(instrument.xpmFile.getParentDirectory().getFileName());
            if (parentSlug.isNotEmpty())
                instrument.id = instrument.id + "_" + parentSlug;
            int disambig = 2;
            const juce::String baseId = instrument.id;
            while (instrumentLookup.find(instrument.id) != instrumentLookup.end()
                   && instrumentLookup[instrument.id].xpmFile != instrument.xpmFile)
            {
                instrument.id = baseId + "_" + juce::String(disambig++);
            }
        }

        // Add or update in target expansion category list
        auto& catVec = targetExp.instruments[instrument.category];
        bool replacedExisting = false;
        if (mergingIntoExistingSamePath)
        {
            for (auto& existingInst : catVec)
            {
                if (existingInst.xpmFile == instrument.xpmFile || existingInst.id == instrument.id)
                {
                    existingInst = instrument;
                    replacedExisting = true;
                    break;
                }
            }
        }
        if (!replacedExisting)
            catVec.push_back(instrument);

        if (!targetExp.categories.contains(instrument.category))
            targetExp.categories.add(instrument.category);

        // Add or update quick lookup
        instrumentLookup[instrument.id] = instrument;

        DBG("  Loaded: " << instrument.name << " (" << instrument.category << ") with "
            << instrument.zones.size() << " zones");
    }

    const int totalCount = targetExp.getTotalInstrumentCount();
    if (totalCount > 0)
    {
        const juce::String expName = targetExp.name;
        if (!mergingIntoExistingSamePath)
            expansions[targetExpId] = std::move(expansion);
        DBG("  Expansion loaded: " << expName << " (" << targetExpId << ") with " << totalCount << " instruments");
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
    const juce::ScopedLock lock(loaderLock);
    expansions.clear();
    instrumentLookup.clear();
}

//==============================================================================
// Catalog Access
//==============================================================================

const std::map<juce::String, ExpansionDefinition>& ExpansionInstrumentLoader::getExpansions() const
{
    const juce::ScopedLock lock(loaderLock);
    return expansions;
}

std::map<juce::String, ExpansionDefinition> ExpansionInstrumentLoader::getExpansionsSnapshot() const
{
    const juce::ScopedLock lock(loaderLock);
    return expansions;
}

const ExpansionDefinition* ExpansionInstrumentLoader::getExpansion(const juce::String& id) const
{
    const juce::ScopedLock lock(loaderLock);
    auto it = expansions.find(id);
    return it != expansions.end() ? &it->second : nullptr;
}

std::map<juce::String, std::vector<const InstrumentDefinition*>> 
ExpansionInstrumentLoader::getInstrumentsByCategory() const
{
    const juce::ScopedLock lock(loaderLock);
    std::map<juce::String, std::vector<const InstrumentDefinition*>> result;
    
    for (const auto& [expId, expansion] : expansions)
    {
        for (const auto& [category, instruments] : expansion.instruments)
        {
            for (const auto& inst : instruments)
            {
                auto lookupIt = instrumentLookup.find(inst.id);
                if (lookupIt != instrumentLookup.end())
                    result[category].push_back(&lookupIt->second);
            }
        }
    }
    
    return result;
}

const InstrumentDefinition* ExpansionInstrumentLoader::getInstrument(const juce::String& instrumentId) const
{
    const juce::ScopedLock lock(loaderLock);
    auto it = instrumentLookup.find(instrumentId);
    return it != instrumentLookup.end() ? &it->second : nullptr;
}

bool ExpansionInstrumentLoader::getInstrumentCopy(const juce::String& instrumentId,
                                                  InstrumentDefinition& outInstrument) const
{
    const juce::ScopedLock lock(loaderLock);
    auto it = instrumentLookup.find(instrumentId);
    if (it == instrumentLookup.end())
        return false;
    outInstrument = it->second;
    return true;
}

bool ExpansionInstrumentLoader::loadXpmFileDirectly(const juce::File& xpmFile,
                                                    InstrumentDefinition& outInstrument) const
{
    outInstrument = InstrumentDefinition();

    if (!xpmFile.existsAsFile())
        return false;

    bool hasExplicitProgramType = false;
    if (!parseXpmFileInternal(xpmFile, outInstrument, &hasExplicitProgramType))
        return false;

    const juce::File xpmDir = xpmFile.getParentDirectory();
    const juce::String pathCategory = categorizeInstrumentFromPath(xpmFile, xpmDir, outInstrument.name);
    if (pathCategory.isNotEmpty())
        outInstrument.category = pathCategory;

    if (!hasExplicitProgramType)
    {
        outInstrument.isChromatic = (outInstrument.category == "bass" ||
                                     outInstrument.category == "keys" ||
                                     outInstrument.category == "synth" ||
                                     outInstrument.category == "pad" ||
                                     outInstrument.category == "guitar" ||
                                     outInstrument.category == "lead" ||
                                     outInstrument.category == "brass" ||
                                     outInstrument.category == "strings");
    }

    outInstrument.expansionPath = xpmDir;
    outInstrument.expansionName = xpmDir.getFileName();
    outInstrument.expansionId = sanitizeId(outInstrument.expansionName);

    return !outInstrument.zones.empty();
}

std::vector<const InstrumentDefinition*> 
ExpansionInstrumentLoader::getInstrumentsInCategory(const juce::String& category) const
{
    const juce::ScopedLock lock(loaderLock);
    std::vector<const InstrumentDefinition*> result;
    
    for (const auto& [expId, expansion] : expansions)
    {
        auto it = expansion.instruments.find(category);
        if (it != expansion.instruments.end())
        {
            for (const auto& inst : it->second)
            {
                auto lookupIt = instrumentLookup.find(inst.id);
                if (lookupIt != instrumentLookup.end())
                    result.push_back(&lookupIt->second);
            }
        }
    }
    
    return result;
}

juce::StringArray ExpansionInstrumentLoader::getCategories() const
{
    const juce::ScopedLock lock(loaderLock);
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
    const juce::ScopedLock lock(loaderLock);
    int total = 0;
    for (const auto& [id, exp] : expansions)
        total += exp.getTotalInstrumentCount();
    return total;
}

//==============================================================================
// XPM Parsing
//==============================================================================

namespace
{
bool tryParsePitchToken(const juce::String& token, int& outSemitone, int& outOctave)
{
    const juce::String t = token.trim();
    if (t.length() < 2 || t.length() > 4)
        return false;

    const juce::juce_wchar letter = juce::CharacterFunctions::toUpperCase(t[0]);
    int pitchClass = -1;
    switch (letter)
    {
        case 'C': pitchClass = 0; break;
        case 'D': pitchClass = 2; break;
        case 'E': pitchClass = 4; break;
        case 'F': pitchClass = 5; break;
        case 'G': pitchClass = 7; break;
        case 'A': pitchClass = 9; break;
        case 'B': pitchClass = 11; break;
        default: return false;
    }

    int idx = 1;
    if (idx < t.length())
    {
        const juce::juce_wchar acc = t[idx];
        if (acc == '#')
        {
            pitchClass += 1;
            ++idx;
        }
        else if (acc == 'b' || acc == 'B')
        {
            // Accept lowercase 'b' (and uppercase 'B' if followed by digit/minus) as flat
            if (idx + 1 < t.length() && (juce::CharacterFunctions::isDigit(t[idx + 1]) || t[idx + 1] == '-'))
            {
                pitchClass -= 1;
                ++idx;
            }
        }
    }

    if (idx >= t.length())
        return false;

    bool negativeOctave = false;
    if (t[idx] == '-')
    {
        negativeOctave = true;
        ++idx;
    }

    if (idx != t.length() - 1 || !juce::CharacterFunctions::isDigit(t[idx]))
        return false;

    int octave = (int)(t[idx] - '0');
    if (negativeOctave)
        octave = -octave;

    if (octave < -2 || octave > 8)
        return false;

    outSemitone = pitchClass;
    outOctave = octave;
    return true;
}
} // namespace

int ExpansionInstrumentLoader::inferRootNoteFromSampleName(const juce::String& sampleName,
                                                           int lowNote,
                                                           int highNote)
{
    const int clampedLow = juce::jlimit(0, 127, lowNote);
    const int clampedHigh = juce::jlimit(clampedLow, 127, highNote);

    // Split on whitespace, underscore, dot, slashes, parentheses, brackets (keep '-' so C-1 stays intact)
    juce::StringArray primaryTokens;
    primaryTokens.addTokens(sampleName, " \t_./\\()[]", "");
    primaryTokens.removeEmptyStrings(true);

    // Inspect from right to left because pitch tokens usually appear at the end of sample names.
    for (int i = primaryTokens.size() - 1; i >= 0; --i)
    {
        const juce::String& chunk = primaryTokens[i];
        juce::StringArray candidates;
        candidates.add(chunk);

        // Also extract hyphen-separated suffix candidates (handling both "Piano-C4" and "Piano-C-1").
        int dashPos = chunk.lastIndexOfChar('-');
        while (dashPos > 0)
        {
            candidates.add(chunk.substring(dashPos + 1));
            dashPos = chunk.substring(0, dashPos).lastIndexOfChar('-');
        }

        for (const auto& candidate : candidates)
        {
            int semitone = 0;
            int octave = 0;
            if (tryParsePitchToken(candidate, semitone, octave))
            {
                const int stdMidi = (octave + 1) * 12 + semitone; // C4 = 60
                const int mpcMidi = (octave + 2) * 12 + semitone; // C3 = 60 (Akai MPC convention)

                const bool stdValid = (stdMidi >= 0 && stdMidi <= 127);
                const bool mpcValid = (mpcMidi >= 0 && mpcMidi <= 127);
                const bool stdInZone = stdValid && (stdMidi >= clampedLow && stdMidi <= clampedHigh);
                const bool mpcInZone = mpcValid && (mpcMidi >= clampedLow && mpcMidi <= clampedHigh);

                if (stdInZone && !mpcInZone)
                    return stdMidi;
                if (mpcInZone && !stdInZone)
                    return mpcMidi;
                if (stdInZone && mpcInZone)
                    return stdMidi;

                if (stdValid && mpcValid)
                {
                    const int midpoint = (clampedLow + clampedHigh) / 2;
                    return (std::abs(stdMidi - midpoint) <= std::abs(mpcMidi - midpoint)) ? stdMidi : mpcMidi;
                }
                if (stdValid)
                    return stdMidi;
                if (mpcValid)
                    return mpcMidi;
            }
        }
    }

    // Fallback when no note token exists in sampleName: midpoint for narrow zones, else C4 (60).
    if (clampedHigh - clampedLow <= 24)
        return (clampedLow + clampedHigh) / 2;

    return 60;
}

juce::File ExpansionInstrumentLoader::resolveSampleFile(const juce::File& xpmDir,
                                                        const juce::String& sampleName,
                                                        const juce::String& sampleFileHint)
{
    const juce::File samplesDir = xpmDir.getChildFile("Samples");
    const juce::File parentDir = xpmDir.getParentDirectory();

    if (sampleFileHint.isNotEmpty())
    {
        if (juce::File::isAbsolutePath(sampleFileHint))
        {
            juce::File absFile(sampleFileHint);
            if (absFile.existsAsFile())
                return absFile;
        }

        const juce::File hintCandidates[] = {
            xpmDir.getChildFile(sampleFileHint),
            samplesDir.getChildFile(sampleFileHint),
            parentDir.getChildFile(sampleFileHint)
        };
        for (const auto& candidate : hintCandidates)
        {
            if (candidate.existsAsFile())
                return candidate;
        }
    }

    if (sampleName.isNotEmpty())
    {
        const juce::File nameCandidates[] = {
            xpmDir.getChildFile(sampleName + ".WAV"),
            xpmDir.getChildFile(sampleName + ".wav"),
            xpmDir.getChildFile(sampleName),
            samplesDir.getChildFile(sampleName + ".wav"),
            samplesDir.getChildFile(sampleName + ".WAV"),
            samplesDir.getChildFile(sampleName),
            parentDir.getChildFile(sampleName + ".wav"),
            parentDir.getChildFile(sampleName + ".WAV"),
            xpmDir.getChildFile(sampleName + ".aif"),
            xpmDir.getChildFile(sampleName + ".aiff"),
            xpmDir.getChildFile(sampleName + ".flac"),
            samplesDir.getChildFile(sampleName + ".aif"),
            samplesDir.getChildFile(sampleName + ".aiff"),
            samplesDir.getChildFile(sampleName + ".flac")
        };
        for (const auto& candidate : nameCandidates)
        {
            if (candidate.existsAsFile())
                return candidate;
        }
    }

    return {};
}

bool ExpansionInstrumentLoader::parseXpmFile(const juce::File& xpmFile, InstrumentDefinition& outInstrument) const
{
    return parseXpmFileInternal(xpmFile, outInstrument, nullptr);
}

bool ExpansionInstrumentLoader::parseXpmFileInternal(const juce::File& xpmFile,
                                                     InstrumentDefinition& outInstrument,
                                                     bool* outHasExplicitProgramType) const
{
    if (outHasExplicitProgramType != nullptr)
        *outHasExplicitProgramType = false;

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
    // XPM files have structure: <MPCVObject><Program type="Keygroup">... or <Program type="Drum">...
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

    const juce::String programType = program->getStringAttribute("type").trim();
    const bool isDrumProgram = programType.equalsIgnoreCase("Drum");
    const bool isKeygroupProgram = programType.equalsIgnoreCase("Keygroup");
    if (outHasExplicitProgramType != nullptr)
        *outHasExplicitProgramType = (isDrumProgram || isKeygroupProgram);
    
    // Get program name
    auto* nameElement = program->getChildByName("ProgramName");
    juce::String programName = nameElement ? nameElement->getAllSubText().trim() : xpmFile.getFileNameWithoutExtension();
    if (programName.isEmpty())
        programName = xpmFile.getFileNameWithoutExtension();
    
    outInstrument.xpmFile = xpmFile;
    outInstrument.name = programName;
    outInstrument.category = categorizeInstrument(programName);
    outInstrument.id = sanitizeId(programName);
    
    // Parse instrument settings
    auto* monoElement = program->getChildByName("Mono");
    outInstrument.isMono = monoElement && monoElement->getAllSubText().trim().equalsIgnoreCase("true");
    
    auto* polyElement = program->getChildByName("Program_Polyphony");
    outInstrument.polyphony = polyElement ? polyElement->getAllSubText().trim().getIntValue() : 8;
    if (outInstrument.polyphony < 1) outInstrument.polyphony = 8;

    bool parsedVolumeAttack = false;
    bool parsedVolumeRelease = false;
    if (auto* progAttackEl = program->getChildByName("VolumeAttack"))
    {
        const juce::String txt = progAttackEl->getAllSubText().trim();
        if (txt.isNotEmpty())
        {
            outInstrument.attack = juce::jlimit(0.0f, 5.0f, (float)txt.getDoubleValue());
            parsedVolumeAttack = true;
        }
    }
    if (auto* progReleaseEl = program->getChildByName("VolumeRelease"))
    {
        const juce::String txt = progReleaseEl->getAllSubText().trim();
        if (txt.isNotEmpty())
        {
            const float rawRelease = (float)txt.getDoubleValue();
            outInstrument.release = juce::jlimit(0.005f, 5.0f, rawRelease > 0.0f ? rawRelease : 0.01f);
            parsedVolumeRelease = true;
        }
    }

    // Parse Akai MPC <PadNoteMap> (supports both real Akai <PadNote number="N"> and <Pad number="N">)
    std::map<int, int> padNoteMap;
    if (auto* padNoteMapEl = program->getChildByName("PadNoteMap"))
    {
        for (auto* padEl : padNoteMapEl->getChildIterator())
        {
            const juce::String tag = padEl->getTagName();
            if (!tag.equalsIgnoreCase("PadNote") && !tag.equalsIgnoreCase("Pad"))
                continue;

            juce::String padNumStr = padEl->getStringAttribute("number").trim();
            if (padNumStr.isEmpty())
                padNumStr = padEl->getStringAttribute("Number").trim();
            if (padNumStr.isEmpty())
                continue;

            const int padNum = padNumStr.getIntValue();
            int mappedNoteVal = -1;

            auto* noteEl = padEl->getChildByName("Note");
            if (!noteEl)
                noteEl = padEl->getChildByName("MidiNote");
            if (noteEl)
            {
                const juce::String noteTxt = noteEl->getAllSubText().trim();
                if (noteTxt.isNotEmpty())
                    mappedNoteVal = noteTxt.getIntValue();
            }
            else if (padEl->hasAttribute("note"))
            {
                mappedNoteVal = padEl->getIntAttribute("note", -1);
            }

            if (mappedNoteVal >= 0 && mappedNoteVal <= 127)
                padNoteMap[padNum] = mappedNoteVal;
        }
    }
    
    // Parse instruments (key zones or drum pads)
    auto* instruments = program->getChildByName("Instruments");
    if (!instruments)
    {
        DBG("    No Instruments element in: " << xpmFile.getFileName());
        return false;
    }
    
    DBG("    Found Instruments element");

    const juce::File xpmDir = xpmFile.getParentDirectory();
    
    // Each Instrument element defines a keygroup zone or a drum pad
    int zoneCount = 0;
    int instCounter = 0;
    for (auto* inst : instruments->getChildIterator())
    {
        if (inst->getTagName() != "Instrument")
            continue;

        ++instCounter;
        int instNum = instCounter;
        if (inst->hasAttribute("number"))
            instNum = inst->getIntAttribute("number", instCounter);
        else if (inst->hasAttribute("Number"))
            instNum = inst->getIntAttribute("Number", instCounter);
        
        int lowNote = 0, highNote = 127;
        
        // Get note range for this zone
        auto* lowNoteEl = inst->getChildByName("LowNote");
        auto* highNoteEl = inst->getChildByName("HighNote");
        
        if (lowNoteEl)
            lowNote = juce::jlimit(0, 127, lowNoteEl->getAllSubText().trim().getIntValue());
        if (highNoteEl)
            highNote = juce::jlimit(0, 127, highNoteEl->getAllSubText().trim().getIntValue());
        if (highNote < lowNote)
            std::swap(lowNote, highNote);

        // Resolve single MIDI note for Akai MPC Drum programs via PadNoteMap
        int drumMappedNote = -1;
        if (isDrumProgram)
        {
            auto padIt = padNoteMap.find(instNum);
            if (padIt != padNoteMap.end())
                drumMappedNote = juce::jlimit(0, 127, padIt->second);
            else if (lowNoteEl && highNoteEl && lowNote == highNote && lowNote > 0 && lowNote <= 127)
                drumMappedNote = lowNote;
            else
                drumMappedNote = juce::jlimit(0, 127, 35 + instNum);
        }
        
        // Parse layers (samples) within this instrument
        auto* layers = inst->getChildByName("Layers");
        if (!layers)
            continue;

        bool loadedZoneInThisInst = false;
        
        for (auto* layer : layers->getChildIterator())
        {
            if (layer->getTagName() != "Layer")
                continue;
            
            auto* activeEl = layer->getChildByName("Active");
            if (activeEl && activeEl->getAllSubText().trim().equalsIgnoreCase("false"))
                continue;
            
            auto* sampleNameEl = layer->getChildByName("SampleName");
            auto* sampleFileEl = layer->getChildByName("SampleFile");
            const juce::String sampleName = sampleNameEl ? sampleNameEl->getAllSubText().trim() : juce::String();
            const juce::String sampleFileHint = sampleFileEl ? sampleFileEl->getAllSubText().trim() : juce::String();
            if (sampleName.isEmpty() && sampleFileHint.isEmpty())
                continue;
            
            const juce::File sampleFile = resolveSampleFile(xpmDir, sampleName, sampleFileHint);
            if (!sampleFile.existsAsFile())
            {
                DBG("    Sample not found: " << (sampleName.isNotEmpty() ? sampleName : sampleFileHint));
                continue;
            }
            
            SampleZone zone;
            zone.sampleName = sampleName.isNotEmpty() ? sampleName : sampleFile.getFileNameWithoutExtension();
            zone.sampleFile = sampleFile;

            if (isDrumProgram)
            {
                zone.lowNote = drumMappedNote;
                zone.highNote = drumMappedNote;
                zone.rootNote = drumMappedNote;
            }
            else
            {
                zone.lowNote = lowNote;
                zone.highNote = highNote;

                // Akai MPC 2.10 Keygroup convention:
                // <RootNote>0</RootNote> means Auto/Unset; <RootNote>N</RootNote> (N >= 1) means MIDI note N - 1.
                auto* rootNoteEl = layer->getChildByName("RootNote");
                if (!rootNoteEl)
                    rootNoteEl = inst->getChildByName("RootNote");

                int xpmRootNote = 0;
                if (rootNoteEl)
                    xpmRootNote = rootNoteEl->getAllSubText().trim().getIntValue();

                if (xpmRootNote > 0)
                    zone.rootNote = juce::jlimit(0, 127, xpmRootNote - 1);
                else
                    zone.rootNote = inferRootNoteFromSampleName(zone.sampleName, zone.lowNote, zone.highNote);
            }
            
            // Get velocity range
            auto* velStartEl = layer->getChildByName("VelStart");
            auto* velEndEl = layer->getChildByName("VelEnd");
            if (velStartEl)
                zone.lowVelocity = juce::jlimit(0, 127, velStartEl->getAllSubText().trim().getIntValue());
            if (velEndEl)
                zone.highVelocity = juce::jlimit(0, 127, velEndEl->getAllSubText().trim().getIntValue());
            if (zone.highVelocity < zone.lowVelocity)
                std::swap(zone.lowVelocity, zone.highVelocity);
            
            // Get volume and pan
            auto* volumeEl = layer->getChildByName("Volume");
            auto* panEl = layer->getChildByName("Pan");
            if (volumeEl)
                zone.volume = (float)volumeEl->getAllSubText().trim().getDoubleValue();
            if (panEl)
                zone.pan = (float)panEl->getAllSubText().trim().getDoubleValue();

            outInstrument.zones.push_back(zone);
            zoneCount++;
            loadedZoneInThisInst = true;
        }

        // Capture <VolumeAttack> and <VolumeRelease> from the first active instrument with loaded zones
        if (loadedZoneInThisInst)
        {
            if (!parsedVolumeAttack)
            {
                if (auto* instAttackEl = inst->getChildByName("VolumeAttack"))
                {
                    const juce::String txt = instAttackEl->getAllSubText().trim();
                    if (txt.isNotEmpty())
                    {
                        outInstrument.attack = juce::jlimit(0.0f, 5.0f, (float)txt.getDoubleValue());
                        parsedVolumeAttack = true;
                    }
                }
            }
            if (!parsedVolumeRelease)
            {
                if (auto* instReleaseEl = inst->getChildByName("VolumeRelease"))
                {
                    const juce::String txt = instReleaseEl->getAllSubText().trim();
                    if (txt.isNotEmpty())
                    {
                        const float rawRelease = (float)txt.getDoubleValue();
                        outInstrument.release = juce::jlimit(0.005f, 5.0f, rawRelease > 0.0f ? rawRelease : 0.01f);
                        parsedVolumeRelease = true;
                    }
                }
            }
        }
    }
    
    DBG("    Total zones loaded: " << zoneCount);
    
    // Determine if chromatic: Drum programs are always non-chromatic; Keygroup programs are always chromatic.
    if (isDrumProgram)
    {
        outInstrument.isChromatic = false;
    }
    else if (isKeygroupProgram)
    {
        outInstrument.isChromatic = true;
    }
    else
    {
        outInstrument.isChromatic = (outInstrument.category == "bass" ||
                                     outInstrument.category == "keys" ||
                                     outInstrument.category == "synth" ||
                                     outInstrument.category == "pad" ||
                                     outInstrument.category == "guitar" ||
                                     outInstrument.category == "lead" ||
                                     outInstrument.category == "brass" ||
                                     outInstrument.category == "strings");
    }
    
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
