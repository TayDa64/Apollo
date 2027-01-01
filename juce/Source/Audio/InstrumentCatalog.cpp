/*
  ==============================================================================

    InstrumentCatalog.cpp

    Implementation of mmg::InstrumentCatalog (catalog.v1).
    Shares ~/.apollo/instrument_catalog.json atomically with Python backend.

  ==============================================================================
*/

#include "InstrumentCatalog.h"
#include <algorithm>
#include <cmath>
#include <cctype>
#include <functional>

namespace mmg
{

namespace
{

double currentUnixTimeSeconds()
{
    return static_cast<double>(juce::Time::getCurrentTime().toMilliseconds()) / 1000.0;
}

juce::StringArray tokenizeLower(const juce::String& text)
{
    juce::StringArray tokens;
    juce::String current;

    auto flushToken = [&]()
    {
        if (current.isNotEmpty())
        {
            tokens.add(current.toLowerCase());
            current.clear();
        }
    };

    for (int i = 0; i < text.length(); ++i)
    {
        const juce::juce_wchar ch = text[i];
        const bool isAlphaNum = juce::CharacterFunctions::isLetterOrDigit(ch);
        if (!isAlphaNum)
        {
            flushToken();
            continue;
        }

        // Split camelCase transitions (e.g. "WarmPad" -> "warm", "pad")
        if (current.isNotEmpty()
            && juce::CharacterFunctions::isUpperCase(ch)
            && juce::CharacterFunctions::isLowerCase(current.getLastCharacter()))
        {
            flushToken();
        }

        current += ch;
    }
    flushToken();

    return tokens;
}

bool tokenMatchesPrefixOrExact(const juce::String& tok, const char* key)
{
    const juce::String k(key);
    if (tok == k)
        return true;

    // Match key followed strictly by digits (e.g. "ld02", "rhds73", "kit01", "sub808")
    if (tok.startsWith(k) && tok.length() > k.length())
    {
        const juce::String tail = tok.substring(k.length());
        if (tail.containsOnly("0123456789"))
            return true;
    }

    return false;
}

bool hasAnyToken(const juce::StringArray& tokens, std::initializer_list<const char*> candidates)
{
    for (const auto& tok : tokens)
    {
        for (const char* cand : candidates)
        {
            if (tokenMatchesPrefixOrExact(tok, cand))
                return true;
        }
    }
    return false;
}

bool hasAnySubstringToken(const juce::StringArray& tokens, std::initializer_list<const char*> substrings)
{
    for (const auto& tok : tokens)
    {
        for (const char* sub : substrings)
        {
            if (tok.contains(sub))
                return true;
        }
    }
    return false;
}

void addUniqueTag(juce::StringArray& tags, const juce::String& tag)
{
    const juce::String trimmed = tag.trim().toLowerCase();
    if (trimmed.isNotEmpty() && !tags.contains(trimmed))
        tags.add(trimmed);
}

juce::String fnv1aHex8(const juce::String& text)
{
    uint32_t hash = 2166136261u;
    const auto utf8 = text.toUTF8();
    const char* ptr = utf8.getAddress();
    for (size_t i = 0; ptr[i] != '\0'; ++i)
    {
        hash ^= static_cast<uint8_t>(ptr[i]);
        hash *= 16777619u;
    }
    return juce::String::toHexString(static_cast<int>(hash)).paddedLeft('0', 8).substring(0, 8).toLowerCase();
}

juce::String normalizeRoleToken(const juce::String& text)
{
    return text.trim().toLowerCase()
        .replaceCharacter(' ', '_')
        .replaceCharacter('-', '_');
}

bool matchesRoleOrFamily(const juce::String& candidate,
                         const juce::String& requestedLower,
                         const juce::String& derivedRole,
                         const juce::String& derivedFamily)
{
    const juce::String cand = normalizeRoleToken(candidate);
    if (cand.isEmpty())
        return false;

    const juce::String reqNorm = normalizeRoleToken(requestedLower);
    const juce::String roleNorm = normalizeRoleToken(derivedRole);
    const juce::String famNorm = normalizeRoleToken(derivedFamily);

    if (cand == reqNorm)
        return true;
    if (roleNorm.isNotEmpty() && cand == roleNorm)
        return true;
    if (famNorm.isNotEmpty() && cand == famNorm)
        return true;

    // Handle plural/singular role aliases (e.g. "leads" vs "lead", "pads" vs "pad")
    if (famNorm.isNotEmpty())
    {
        if (cand == famNorm + "s" || famNorm == cand + "s")
            return true;
    }

    return false;
}

bool isExpansionOrSampleSource(const juce::String& sourceType)
{
    return sourceType == "xpm"
        || sourceType == "sfz"
        || sourceType == "sf2"
        || sourceType == "multisample_folder"
        || sourceType == "multisample"
        || sourceType == "audio"
        || sourceType == "sample";
}

bool isSpecificSubRole(const juce::String& roleNorm)
{
    return roleNorm == "rhodes"
        || roleNorm == "wurlitzer"
        || roleNorm == "clavinet"
        || roleNorm == "piano"
        || roleNorm == "organ"
        || roleNorm == "strings"
        || roleNorm == "brass"
        || roleNorm == "brass_stabs"
        || roleNorm == "sax"
        || roleNorm == "trumpet"
        || roleNorm == "guitar"
        || roleNorm == "krar"
        || roleNorm == "harp"
        || roleNorm == "flute";
}

bool hasSubRoleConflict(const juce::String& targetRole, const juce::String& candidateRole)
{
    const juce::String t = normalizeRoleToken(targetRole);
    if (!isSpecificSubRole(t))
        return false;

    const juce::String c = normalizeRoleToken(candidateRole);
    if (c.isEmpty() || c == "unknown")
        return true;

    if (c == t)
        return false;

    if ((t == "brass" && c == "brass_stabs") || (t == "brass_stabs" && c == "brass"))
        return false;

    return true;
}

bool isExistingAudioFile(const juce::File& file)
{
    return file.existsAsFile() && file.getSize() > 0
        && (file.hasFileExtension("wav")
            || file.hasFileExtension("flac")
            || file.hasFileExtension("aif")
            || file.hasFileExtension("aiff"));
}

bool resolveExistingXpmSample(const juce::File& xpmDir, const juce::String& rawRef)
{
    const juce::String ref = rawRef.trim().replaceCharacter('\\', '/');
    if (ref.isEmpty())
        return false;

    if (juce::File::isAbsolutePath(ref))
    {
        if (isExistingAudioFile(juce::File(ref)))
            return true;
    }

    auto checkInDir = [](const juce::File& dir, const juce::String& relName) -> bool
    {
        if (!dir.isDirectory() || relName.isEmpty())
            return false;

        if (isExistingAudioFile(dir.getChildFile(relName)))
            return true;

        static const char* kAudioExts[] = { ".wav", ".WAV", ".flac", ".FLAC", ".aif", ".AIF", ".aiff", ".AIFF" };
        for (const char* ext : kAudioExts)
        {
            const juce::File withExt = dir.getChildFile(relName + ext);
            if (withExt.existsAsFile() && withExt.getSize() > 0)
                return true;
        }
        return false;
    };

    const juce::File parentDir = xpmDir.getParentDirectory();
    const juce::File searchDirs[] = {
        xpmDir,
        xpmDir.getChildFile("Samples"),
        xpmDir.getChildFile("samples"),
        parentDir,
        parentDir.getChildFile("Samples"),
        parentDir.getChildFile("samples")
    };

    for (const auto& dir : searchDirs)
    {
        if (checkInDir(dir, ref))
            return true;
    }

    if (ref.containsChar('/'))
    {
        const juce::String leaf = ref.fromLastOccurrenceOf("/", false, false);
        for (const auto& dir : searchDirs)
        {
            if (checkInDir(dir, leaf))
                return true;
        }
    }

    return false;
}

bool xmlHasPlayableXpmLayer(const juce::XmlElement& element, const juce::File& xpmDir)
{
    if (element.getTagName().equalsIgnoreCase("Layer"))
    {
        if (const auto* activeEl = element.getChildByName("Active"))
        {
            if (activeEl->getAllSubText().trim().equalsIgnoreCase("false"))
                return false;
        }

        if (const auto* sampleFileEl = element.getChildByName("SampleFile"))
        {
            const juce::String ref = sampleFileEl->getAllSubText().trim();
            if (ref.isNotEmpty() && resolveExistingXpmSample(xpmDir, ref))
                return true;
        }

        if (const auto* sampleNameEl = element.getChildByName("SampleName"))
        {
            const juce::String ref = sampleNameEl->getAllSubText().trim();
            if (ref.isNotEmpty() && resolveExistingXpmSample(xpmDir, ref))
                return true;
        }

        return false;
    }

    for (const auto* child : element.getChildIterator())
    {
        if (child != nullptr && xmlHasPlayableXpmLayer(*child, xpmDir))
            return true;
    }

    return false;
}

bool isSfzFilePlayable(const juce::File& sfzFile)
{
    if (!sfzFile.existsAsFile() || sfzFile.getSize() <= 0)
        return false;

    const juce::String content = sfzFile.loadFileAsString();
    if (content.isEmpty())
        return false;

    const juce::File baseDir = sfzFile.getParentDirectory();
    juce::String defaultPath;

    juce::StringArray lines;
    lines.addLines(content);

    for (auto line : lines)
    {
        const int commentPos = line.indexOf("//");
        if (commentPos >= 0)
            line = line.substring(0, commentPos);
        line = line.trim();
        if (line.isEmpty())
            continue;

        int pos = 0;
        while (pos < line.length())
        {
            const juce::String tail = line.substring(pos);
            const int dpIdx = tail.indexOfIgnoreCase("default_path=");
            const int smIdx = tail.indexOfIgnoreCase("sample=");

            int matchRel = -1;
            bool isDefaultPath = false;
            int prefixLen = 0;

            if (dpIdx >= 0 && (smIdx < 0 || dpIdx < smIdx))
            {
                matchRel = dpIdx;
                isDefaultPath = true;
                prefixLen = 13;
            }
            else if (smIdx >= 0)
            {
                matchRel = smIdx;
                isDefaultPath = false;
                prefixLen = 7;
            }
            else
            {
                break;
            }

            const int matchPos = pos + matchRel;
            if (matchPos > 0)
            {
                const juce::juce_wchar prev = line[matchPos - 1];
                if (!juce::CharacterFunctions::isWhitespace(prev) && prev != '>')
                {
                    pos = matchPos + prefixLen;
                    continue;
                }
            }

            const int valStart = matchPos + prefixLen;
            int valEnd = line.length();

            const juce::String afterVal = line.substring(valStart);
            const int nextLt = afterVal.indexOfChar('<');
            const int nextEq = afterVal.indexOfChar('=');

            if (nextLt >= 0 && (nextEq < 0 || nextLt < nextEq))
            {
                valEnd = valStart + nextLt;
            }
            else if (nextEq >= 0)
            {
                int wordStart = valStart + nextEq - 1;
                while (wordStart > valStart && !juce::CharacterFunctions::isWhitespace(line[wordStart - 1]))
                    --wordStart;
                if (wordStart > valStart)
                    valEnd = wordStart;
            }

            const juce::String val = line.substring(valStart, valEnd).trim().unquoted().replaceCharacter('\\', '/');
            pos = valEnd;

            if (isDefaultPath)
            {
                defaultPath = val;
                continue;
            }

            if (val.isEmpty())
                continue;

            juce::File candidate;
            if (juce::File::isAbsolutePath(val))
            {
                candidate = juce::File(val);
            }
            else if (defaultPath.isNotEmpty())
            {
                juce::String combined = defaultPath;
                if (!combined.endsWithChar('/') && !val.startsWithChar('/'))
                    combined += "/";
                combined += val;
                candidate = juce::File::isAbsolutePath(combined)
                    ? juce::File(combined)
                    : baseDir.getChildFile(combined);
            }
            else
            {
                candidate = baseDir.getChildFile(val);
            }

            if (candidate.existsAsFile() && candidate.getSize() > 0)
                return true;
        }
    }

    return false;
}

} // namespace

//==============================================================================
InstrumentCatalog::InstrumentCatalog()
{
    updatedAt = currentUnixTimeSeconds();
    ensureBuiltInPresetsSeeded();
}

//==============================================================================
// Standard Paths & Factory Metadata
//==============================================================================

juce::File InstrumentCatalog::getDefaultCatalogFile()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("instrument_catalog.json");
}

juce::File InstrumentCatalog::getDefaultLibraryDir()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("library");
}

std::vector<CatalogItem> InstrumentCatalog::getBuiltInAnalogPresets()
{
    auto makePreset = [](const char* id,
                         const char* displayName,
                         const char* family,
                         const char* canonicalRole,
                         std::initializer_list<const char*> tagList)
    {
        CatalogItem item;
        item.id = id;
        item.displayName = displayName;
        item.family = family;
        item.canonicalRole = canonicalRole;
        item.packName = "Apollo Analog";
        item.sourceType = "apollo_analog";
        item.path = "";
        item.pinnedRole = "";
        item.favorite = false;
        item.userEdited = false;
        for (const char* t : tagList)
            item.tags.add(t);
        return item;
    };

    return {
        makePreset("analog:gfunk_whine_lead", "G-Funk Whine Lead", "Lead", "whine_lead",
                   { "g_funk", "west_coast", "glide", "monophonic", "analog" }),
        makePreset("analog:moog_sub_bass", "Moog Sub Bass", "Bass", "moog_bass",
                   { "g_funk", "funk", "sub", "moog", "analog" }),
        makePreset("analog:warm_analog_pad", "Warm Analog Pad", "Pad", "warm_pad",
                   { "warm", "sustained", "chorus", "analog", "g_funk", "rnb" }),
        makePreset("analog:poly_synth_brass", "Poly Synth Brass", "Brass", "brass_stabs",
                   { "brass", "funk", "g_funk", "punchy", "analog" }),
        makePreset("analog:talkbox_lead", "Talkbox Synth Lead", "Lead", "talkbox_lead",
                   { "g_funk", "funk", "formant", "analog" }),
        makePreset("analog:classic_saw_lead", "Classic Saw Lead", "Lead", "synth_lead",
                   { "lead", "saw", "glide", "analog" }),
        makePreset("analog:funk_clav_synth", "Funk Clav Synth", "Keys", "clavinet",
                   { "funk", "g_funk", "plucky", "analog" }),
        makePreset("analog:lofi_warm_keys", "Lo-Fi Warm Keys", "Keys", "rhodes",
                   { "lofi", "rnb", "warm", "keys", "analog" })
    };
}

std::vector<CatalogItem> InstrumentCatalog::getBuiltInStudioPresets()
{
    auto makeStudioPreset = [](const char* id,
                               const char* displayName,
                               const char* family,
                               const char* canonicalRole,
                               std::initializer_list<const char*> tagList)
    {
        CatalogItem item;
        item.id = id;
        item.displayName = displayName;
        item.family = family;
        item.canonicalRole = canonicalRole;
        item.packName = "Apollo Studio";
        item.sourceType = "apollo_studio";
        item.path = "";
        item.pinnedRole = "";
        item.favorite = false;
        item.userEdited = false;
        for (const char* t : tagList)
            item.tags.add(t);
        return item;
    };

    return {
        makeStudioPreset("studio:808_sub_glide", "808 Glide Sub Bass", "Bass", "808_bass",
                         { "trap", "trap_soul", "drill", "rnb", "808", "sub", "glide", "studio" }),
        makeStudioPreset("studio:rhodes_mk1", "Suitcase Rhodes MkI", "Keys", "rhodes",
                         { "rnb", "neo_soul", "lofi", "jazz", "ethio_jazz", "rhodes", "ep", "fm", "studio" }),
        makeStudioPreset("studio:wurlitzer_200a", "Wurlitzer 200A EP", "Keys", "wurlitzer",
                         { "neo_soul", "classic_rock", "rnb", "lofi", "wurlitzer", "ep", "fm", "studio" }),
        makeStudioPreset("studio:clavinet_d6", "Funk Clavinet D6", "Keys", "clavinet",
                         { "g_funk", "funk", "boom_bap", "clavinet", "fm", "studio" }),
        makeStudioPreset("studio:fm_solid_bass", "FM Solid Bass", "Bass", "synth_bass",
                         { "house", "rnb", "g_funk", "ethio_jazz", "fm", "bass", "studio" }),
        makeStudioPreset("studio:crystal_dx_bell", "Crystal FM Bells", "Keys", "keys",
                         { "trap_soul", "rnb", "ambient", "lofi", "bell", "fm", "dx", "studio" }),
        makeStudioPreset("studio:acoustic_guitar", "Acoustic & Pluck Guitar", "Guitar", "guitar",
                         { "lofi", "rnb", "trap_soul", "rock", "indie_rock", "acoustic", "pluck", "studio" }),
        makeStudioPreset("studio:upright_acoustic_bass", "Upright Acoustic Bass", "Bass", "acoustic_bass",
                         { "jazz", "boom_bap", "lofi", "ethio_jazz", "upright", "acoustic", "pluck", "begena", "studio" }),
        makeStudioPreset("studio:ethiopian_krar", "Ethiopian Krar (Lyre)", "Guitar", "guitar",
                         { "ethiopian", "ethio_jazz", "ethiopian_traditional", "eskista", "krar", "lyre", "pluck", "studio" }),
        makeStudioPreset("studio:concert_harp", "Concert Harp", "Strings", "strings",
                         { "cinematic", "classical", "ambient", "trap_soul", "harp", "pluck", "studio" }),
        makeStudioPreset("studio:gm_808_drum_kit", "Apollo 808/909 Drum Kit", "Drums", "drum_kit",
                         { "trap", "trap_soul", "g_funk", "house", "rnb", "808", "909", "drums", "studio" }),
        makeStudioPreset("studio:gm_acoustic_drum_kit", "Apollo Studio Acoustic Kit", "Drums", "drum_kit",
                         { "boom_bap", "rock", "jazz", "lofi", "ethiopian", "ethio_jazz", "acoustic", "drums", "studio" }),
        makeStudioPreset("studio:warm_string_ensemble", "Warm String Ensemble", "Strings", "strings",
                         { "cinematic", "classical", "rnb", "trap_soul", "ethiopian", "masenqo", "ensemble", "studio" }),
        makeStudioPreset("studio:section_brass_horns", "Section Brass Horns", "Brass", "brass_stabs",
                         { "ethio_jazz", "boom_bap", "jazz", "cinematic", "g_funk", "horns", "brass", "ensemble", "studio" }),
        makeStudioPreset("studio:vocal_choir_pad", "Vocal & Choir Pad", "Pad", "warm_pad",
                         { "rnb", "trap_soul", "cinematic", "ambient", "vocal", "choir", "ensemble", "studio" }),
        makeStudioPreset("studio:airy_flute_washint", "Airy Flute / Washint", "Lead", "synth_lead",
                         { "ethiopian", "ethio_jazz", "classical", "lofi", "flute", "washint", "ensemble", "studio" })
    };
}

const CatalogItem* InstrumentCatalog::findBuiltInStudioPresetById(const juce::String& id)
{
    if (id.isEmpty())
        return nullptr;

    static const std::vector<CatalogItem> kStudioPresets = getBuiltInStudioPresets();
    for (const auto& preset : kStudioPresets)
    {
        if (preset.id.equalsIgnoreCase(id))
            return &preset;
    }
    return nullptr;
}

std::vector<CatalogItem> InstrumentCatalog::getBuiltInHybridPresets()
{
    std::vector<CatalogItem> out;
    const auto bank = HybridInstrumentPatch::getBuiltInFactoryPatches();
    out.reserve(bank.size());
    for (const auto& patch : bank)
    {
        CatalogItem item;
        item.id = patch.id;
        item.displayName = patch.displayName;
        item.family = patch.family;
        item.canonicalRole = patch.canonicalRole;
        item.packName = "Apollo Hybrid Studio";
        item.sourceType = "apollo_inst";
        item.path = "";
        item.pinnedRole = "";
        item.favorite = false;
        item.userEdited = false;
        item.tags = patch.tags;
        item.tags.addIfNotAlreadyThere("apollo_inst");
        item.tags.addIfNotAlreadyThere("hybrid");
        out.push_back(std::move(item));
    }
    return out;
}

const CatalogItem* InstrumentCatalog::findBuiltInHybridPresetById(const juce::String& id)
{
    if (id.isEmpty())
        return nullptr;

    static const std::vector<CatalogItem> kHybridPresets = getBuiltInHybridPresets();
    for (const auto& preset : kHybridPresets)
    {
        if (preset.id.equalsIgnoreCase(id))
            return &preset;
    }
    return nullptr;
}

bool InstrumentCatalog::registerUserHybridPatch(const HybridInstrumentPatch& patch, const juce::File& patchFile)
{
    CatalogItem item;
    item.id = patch.id;
    item.displayName = patch.displayName;
    item.family = patch.family;
    item.canonicalRole = patch.canonicalRole;
    item.packName = patch.id.startsWithIgnoreCase("user_inst:") ? "Apollo User Instruments" : "Apollo Hybrid Studio";
    item.sourceType = "apollo_inst";
    item.path = patchFile.getFullPathName();
    item.pinnedRole = "";
    item.favorite = false;
    item.userEdited = patch.id.startsWithIgnoreCase("user_inst:");
    item.tags = patch.tags;
    item.tags.addIfNotAlreadyThere("apollo_inst");
    item.tags.addIfNotAlreadyThere("hybrid");

    auto it = itemIndexById.find(item.id);
    if (it != itemIndexById.end() && it->second < items.size())
    {
        item.favorite = items[it->second].favorite;
        item.pinnedRole = items[it->second].pinnedRole;
        items[it->second] = std::move(item);
    }
    else
    {
        itemIndexById[item.id] = items.size();
        items.push_back(std::move(item));
    }
    applyAllUserOverrides();
    return true;
}

int InstrumentCatalog::refreshUserHybridInstruments(const juce::File& userDir)
{
    if (!userDir.isDirectory())
        return 0;

    int indexed = 0;
    const auto files = userDir.findChildFiles(juce::File::findFiles, false, "*.apollo_inst");
    for (const auto& f : files)
    {
        if (auto patch = HybridInstrumentPatch::loadFromFile(f))
        {
            if (registerUserHybridPatch(*patch, f))
                ++indexed;
        }
    }
    return indexed;
}

juce::StringArray InstrumentCatalog::getCanonicalFamilies()
{
    return { "Drums", "Bass", "Keys", "Lead", "Pad", "Strings", "Brass", "Guitar", "FX", "Unknown" };
}

//==============================================================================
// Deterministic Breadcrumb / Metadata Classifier
//==============================================================================

juce::String InstrumentCatalog::cleanDisplayNameFromRaw(const juce::String& rawName)
{
    juce::String s = rawName.trim();

    // Strip common vendor prefixes repeatedly (e.g. "Inst-04_", "Inst-", "RnB-", "03_", "01-")
    bool stripped = true;
    while (stripped && s.isNotEmpty())
    {
        stripped = false;
        const juce::String lower = s.toLowerCase();

        // Strip leading "inst-NN_" / "inst_NN_" / "inst-" / "rnb-" / "rnb_" / "mpc-"
        for (const char* prefix : { "inst", "rnb", "mpc", "exp" })
        {
            const juce::String p(prefix);
            if (lower.startsWith(p) && s.length() > p.length())
            {
                const juce::juce_wchar sep = s[p.length()];
                if (sep == '-' || sep == '_' || sep == ' ')
                {
                    s = s.substring(p.length() + 1).trim();
                    stripped = true;
                    break;
                }
            }
        }
        if (stripped)
            continue;

        // Strip leading numeric index prefixes like "04_", "03-", "001 "
        int digitEnd = 0;
        while (digitEnd < s.length() && juce::CharacterFunctions::isDigit(s[digitEnd]))
            ++digitEnd;
        if (digitEnd > 0 && digitEnd <= 3 && digitEnd < s.length())
        {
            const juce::juce_wchar sep = s[digitEnd];
            if (sep == '_' || sep == '-' || sep == ' ')
            {
                // Preserve "808" when it is the musical name (e.g. "808_Bass")
                const juce::String digits = s.substring(0, digitEnd);
                if (digits != "808" && digits != "909" && digits != "303" && digits != "707")
                {
                    s = s.substring(digitEnd + 1).trim();
                    stripped = true;
                }
            }
        }
    }

    // Replace underscores and hyphens with spaces, collapse whitespace
    s = s.replaceCharacter('_', ' ').replaceCharacter('-', ' ');
    juce::StringArray words;
    words.addTokens(s, " \t", "");
    words.removeEmptyStrings();

    if (words.isEmpty())
        return rawName.trim();

    juce::StringArray titled;
    for (const auto& w : words)
    {
        const juce::String upper = w.toUpperCase();
        if (upper == "FX" || upper == "GF" || upper == "WC" || upper == "EP"
            || upper == "FM" || upper == "DX" || upper == "B3" || upper == "RNB"
            || upper == "808" || upper == "909" || upper == "303")
        {
            titled.add(upper);
        }
        else if (w.length() == 1)
        {
            titled.add(w.toUpperCase());
        }
        else
        {
            titled.add(w.substring(0, 1).toUpperCase() + w.substring(1).toLowerCase());
        }
    }

    return titled.joinIntoString(" ");
}

juce::String InstrumentCatalog::normalizeFamilyName(const juce::String& family)
{
    const juce::String f = family.trim().toLowerCase();
    if (f == "drums" || f == "drum" || f == "drumkits" || f == "percussion") return "Drums";
    if (f == "bass" || f == "sub") return "Bass";
    if (f == "keys" || f == "key" || f == "piano" || f == "organ") return "Keys";
    if (f == "lead" || f == "leads" || f == "synth" || f == "synths") return "Lead";
    if (f == "pad" || f == "pads") return "Pad";
    if (f == "strings" || f == "string") return "Strings";
    if (f == "brass" || f == "horns" || f == "horn") return "Brass";
    if (f == "guitar" || f == "guitars") return "Guitar";
    if (f == "fx" || f == "sfx" || f == "vocals" || f == "vocal") return "FX";
    if (f == "unknown" || f.isEmpty()) return "Unknown";
    return family.substring(0, 1).toUpperCase() + family.substring(1);
}

CatalogClassification InstrumentCatalog::classifyAsset(const juce::File& assetPath,
                                                       const juce::File& rootFolder,
                                                       const juce::String& xpmProgramType)
{
    CatalogClassification out;

    const juce::String stem = assetPath.isDirectory()
        ? assetPath.getFileName()
        : assetPath.getFileNameWithoutExtension();
    out.displayName = cleanDisplayNameFromRaw(stem);

    juce::String relPath;
    if (rootFolder.exists())
        relPath = assetPath.getRelativePathFrom(rootFolder).replaceCharacter('\\', '/');
    else
        relPath = assetPath.getFileName();

    // Split folder breadcrumb tokens vs filename tokens so filename cues win on ambiguity
    const int lastSlash = relPath.lastIndexOfChar('/');
    const juce::String folderPart = lastSlash >= 0 ? relPath.substring(0, lastSlash) : juce::String();
    const juce::StringArray folderTokens = tokenizeLower(folderPart);
    const juce::StringArray nameTokens = tokenizeLower(stem);

    juce::StringArray allTokens;
    for (const auto& t : folderTokens) allTokens.add(t);
    for (const auto& t : nameTokens) allTokens.add(t);

    // Genre & style tags from breadcrumb + filename
    if (hasAnyToken(allTokens, { "gf", "gfunk" }) || (allTokens.contains("g") && allTokens.contains("funk")))
        addUniqueTag(out.tags, "g_funk");
    if (hasAnyToken(allTokens, { "wc", "westcoast" }) || (allTokens.contains("west") && allTokens.contains("coast")))
        addUniqueTag(out.tags, "west_coast");
    if (hasAnyToken(allTokens, { "rnb", "soul" }))
        addUniqueTag(out.tags, "rnb");
    if (hasAnyToken(allTokens, { "lofi", "vinyl", "dusty" }))
        addUniqueTag(out.tags, "lofi");
    if (hasAnyToken(allTokens, { "trap", "drill" }))
        addUniqueTag(out.tags, "trap");
    if (hasAnyToken(allTokens, { "funk", "funky" }))
        addUniqueTag(out.tags, "funk");
    if (hasAnyToken(allTokens, { "warm", "analog", "vintage", "retro" }))
        addUniqueTag(out.tags, "warm");

    const juce::String progTypeLower = xpmProgramType.trim().toLowerCase();
    const bool isXpmDrumProgram = progTypeLower.contains("drum");

    // 1. Drums / Percussion
    if (isXpmDrumProgram
        || hasAnyToken(nameTokens, { "drum", "drums", "drumkit", "kit", "kits", "kick", "bd", "snare", "sd",
                                     "clap", "cp", "hat", "hats", "hihat", "hh", "openhat", "closedhat",
                                     "perc", "percussion", "rim", "rimshot", "tom", "toms", "cym", "cymbal",
                                     "crash", "ride", "shaker", "cowbell", "tamb", "conga", "bongo", "break" })
        || hasAnyToken(folderTokens, { "drum", "drums", "drumkits", "kits", "kicks", "snares", "hihats", "perc", "percussion" }))
    {
        out.family = "Drums";
        if (hasAnyToken(nameTokens, { "kit", "drumkit", "drums" }) || isXpmDrumProgram)
            out.canonicalRole = "drum_kit";
        else if (hasAnyToken(nameTokens, { "kick", "bd" }))
            out.canonicalRole = "kick";
        else if (hasAnyToken(nameTokens, { "snare", "sd", "rim", "rimshot" }))
            out.canonicalRole = "snare";
        else if (hasAnyToken(nameTokens, { "clap", "cp" }))
            out.canonicalRole = "clap";
        else if (hasAnyToken(nameTokens, { "hat", "hats", "hihat", "hh", "openhat", "closedhat" }))
            out.canonicalRole = "hihat";
        else if (hasAnyToken(nameTokens, { "cym", "cymbal", "crash", "ride" }))
            out.canonicalRole = "cymbal";
        else
            out.canonicalRole = "percussion";

        addUniqueTag(out.tags, "drums");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 2. Pad (check Pad before Strings so "Warm_Str_Pad.sfz" classifies as Pad with strings tag)
    if (hasAnyToken(nameTokens, { "pad", "pads", "atmos", "atmosphere", "ambient", "drone", "swell", "texture" })
        || hasAnyToken(folderTokens, { "pad", "pads", "atmospheres", "ambient" }))
    {
        out.family = "Pad";
        out.canonicalRole = "warm_pad";
        addUniqueTag(out.tags, "pad");
        if (hasAnyToken(allTokens, { "str", "string", "strings" }))
            addUniqueTag(out.tags, "strings");
        return out;
    }

    // 3. Lead / Synth Lead
    if (hasAnyToken(nameTokens, { "lead", "leads", "ld", "whine", "whistle", "talkbox", "vocoder", "mono", "saw", "sq", "square" })
        || hasAnyToken(folderTokens, { "lead", "leads", "synthlead", "synthleads" }))
    {
        out.family = "Lead";
        if (hasAnyToken(allTokens, { "talkbox", "vocoder" }))
            out.canonicalRole = "talkbox_lead";
        else if (hasAnyToken(allTokens, { "whine", "whistle", "gf", "gfunk", "wc", "westcoast" }))
            out.canonicalRole = "whine_lead";
        else
            out.canonicalRole = "synth_lead";

        addUniqueTag(out.tags, "lead");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 4. Bass (check before Keys/Guitar so "Bass" wins over "Synth")
    if (hasAnyToken(nameTokens, { "bass", "bs", "sub", "808", "moog", "reese", "slapbass", "upright" })
        || hasAnySubstringToken(nameTokens, { "bass", "808" })
        || hasAnyToken(folderTokens, { "bass", "basses", "sub", "subs", "808", "808s" }))
    {
        out.family = "Bass";
        if (hasAnyToken(allTokens, { "808" }) || hasAnySubstringToken(allTokens, { "808" }))
            out.canonicalRole = "808_bass";
        else if (hasAnyToken(allTokens, { "moog", "minimoog" }))
            out.canonicalRole = "moog_bass";
        else if (hasAnyToken(allTokens, { "sub" }))
            out.canonicalRole = "sub_bass";
        else if (hasAnyToken(allTokens, { "synth", "reese", "analog" }))
            out.canonicalRole = "synth_bass";
        else
            out.canonicalRole = "bass";

        addUniqueTag(out.tags, "bass");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 5. Keys (Rhodes, Wurlitzer, Piano, Clavinet, Organ)
    if (hasAnyToken(nameTokens, { "keys", "key", "piano", "pno", "rhodes", "rhds", "wurli", "wurlitzer",
                                  "ep", "epiano", "clav", "clavinet", "organ", "org", "b3", "hammond",
                                  "harpsichord", "celesta", "electricpiano", "dx7" })
        || hasAnySubstringToken(nameTokens, { "rhodes", "rhds", "wurli", "piano", "clav", "organ" })
        || hasAnyToken(folderTokens, { "keys", "keyboards", "piano", "pianos", "rhodes", "organs", "ep" }))
    {
        out.family = "Keys";
        if (hasAnyToken(allTokens, { "rhodes", "rhds", "ep", "epiano" }) || hasAnySubstringToken(allTokens, { "rhds", "rhodes" }))
            out.canonicalRole = "rhodes";
        else if (hasAnyToken(allTokens, { "wurli", "wurlitzer" }) || hasAnySubstringToken(allTokens, { "wurli" }))
            out.canonicalRole = "wurlitzer";
        else if (hasAnyToken(allTokens, { "clav", "clavinet" }) || hasAnySubstringToken(allTokens, { "clav" }))
            out.canonicalRole = "clavinet";
        else if (hasAnyToken(allTokens, { "organ", "org", "b3", "hammond" }))
            out.canonicalRole = "organ";
        else
            out.canonicalRole = "piano";

        addUniqueTag(out.tags, "keys");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 6. Brass
    if (hasAnyToken(nameTokens, { "brass", "brs", "horn", "horns", "trumpet", "trp", "sax", "saxophone",
                                  "trombone", "tuba", "stab", "stabs", "flugel" })
        || hasAnyToken(folderTokens, { "brass", "horns", "woodwinds" }))
    {
        out.family = "Brass";
        if (hasAnyToken(allTokens, { "sax", "saxophone" }))
            out.canonicalRole = "sax";
        else if (hasAnyToken(allTokens, { "trumpet", "trp" }))
            out.canonicalRole = "trumpet";
        else
            out.canonicalRole = "brass_stabs";

        addUniqueTag(out.tags, "brass");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 7. Strings
    if (hasAnyToken(nameTokens, { "strings", "string", "str", "violin", "viola", "cello", "contrabass",
                                  "orch", "orchestra", "orchestral", "ensemble", "pizz", "pizzicato", "harp" })
        || hasAnyToken(folderTokens, { "strings", "orchestral", "orchestra" }))
    {
        out.family = "Strings";
        out.canonicalRole = "strings";
        addUniqueTag(out.tags, "strings");
        return out;
    }

    // 8. Guitar / Plucked Strings
    if (hasAnyToken(nameTokens, { "guitar", "guitars", "gtr", "gt", "acoustic", "nylon", "strat", "tele",
                                  "funkgtr", "wah", "pluck", "plucks", "krar", "oud", "sitar", "banjo", "ukulele" })
        || hasAnySubstringToken(nameTokens, { "guitar", "gtr" })
        || hasAnyToken(folderTokens, { "guitar", "guitars", "gtr", "plucks" }))
    {
        out.family = "Guitar";
        out.canonicalRole = "guitar";
        addUniqueTag(out.tags, "guitar");
        return out;
    }

    // 9. FX / Vocals / Risers
    if (hasAnyToken(nameTokens, { "fx", "sfx", "riser", "sweep", "impact", "downlifter", "uplifter",
                                  "transition", "noise", "vox", "vocal", "vocals", "choir", "chant", "vinyl" })
        || hasAnyToken(folderTokens, { "fx", "sfx", "effects", "risers", "vocals", "vox" }))
    {
        out.family = "FX";
        out.canonicalRole = hasAnyToken(allTokens, { "vox", "vocal", "vocals", "choir" }) ? "vocal" : "fx";
        addUniqueTag(out.tags, "fx");
        return out;
    }

    // 10. Generic Synth fallback -> Lead
    if (hasAnyToken(nameTokens, { "synth", "syn", "poly", "arp", "bell", "bells", "mallet", "marimba", "vibe", "vibraphone" })
        || hasAnyToken(folderTokens, { "synth", "synths", "arps", "bells", "mallets" }))
    {
        out.family = "Lead";
        out.canonicalRole = "synth_lead";
        addUniqueTag(out.tags, "synth");
        return out;
    }

    out.family = "Unknown";
    out.canonicalRole = "unknown";
    return out;
}

CatalogClassification InstrumentCatalog::classifyVst3Plugin(const Vst3PluginRecord& plugin)
{
    CatalogClassification out;
    out.displayName = plugin.displayName.trim();
    if (out.displayName.isEmpty())
        out.displayName = plugin.id.fromFirstOccurrenceOf(":", false, false).trim();
    if (out.displayName.isEmpty())
        out.displayName = "VST3 Instrument";

    const juce::StringArray nameTokens = tokenizeLower(out.displayName);
    const juce::StringArray catTokens = tokenizeLower(plugin.category);
    const juce::StringArray mfgTokens = tokenizeLower(plugin.manufacturer);

    juce::StringArray allTokens;
    for (const auto& t : nameTokens) allTokens.add(t);
    for (const auto& t : catTokens) allTokens.add(t);

    addUniqueTag(out.tags, "vst3");

    // 1. Drums / Percussion
    if (hasAnyToken(allTokens, { "drum", "drums", "drumkit", "kit", "kits", "drummer", "perc", "percussion",
                                 "kick", "snare", "beat", "battery", "ezdrummer", "superior", "addictive",
                                 "powerdrumkit", "mtpower", "xo", "atlas" })
        || hasAnySubstringToken(allTokens, { "drum", "perc" }))
    {
        out.family = "Drums";
        out.canonicalRole = "drum_kit";
        addUniqueTag(out.tags, "drums");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 2. Bass
    if (hasAnyToken(allTokens, { "bass", "sub", "808", "trilian", "sublab", "303", "tb303", "sh101", "moog", "reese" })
        || hasAnySubstringToken(allTokens, { "bass", "808", "sublab" }))
    {
        out.family = "Bass";
        if (hasAnyToken(allTokens, { "808", "sublab" }) || hasAnySubstringToken(allTokens, { "808" }))
            out.canonicalRole = "808_bass";
        else if (hasAnyToken(allTokens, { "moog", "minimoog" }))
            out.canonicalRole = "moog_bass";
        else if (hasAnyToken(allTokens, { "acoustic", "upright", "electric", "modo" }))
            out.canonicalRole = "bass";
        else
            out.canonicalRole = "synth_bass";

        addUniqueTag(out.tags, "bass");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 3. Keys (Piano, EP, Organ, Clav, Keyscape, Pianoteq, Dexed)
    if (hasAnyToken(allTokens, { "keys", "key", "keyscape", "piano", "pianoteq", "rhodes", "wurli", "wurlitzer",
                                 "ep", "epiano", "organ", "b3", "hammond", "clav", "clavinet", "harpsichord",
                                 "celesta", "ivory", "dx7", "dexed", "lounge", "stage73", "addictivekeys" })
        || hasAnySubstringToken(allTokens, { "piano", "keyscape", "rhodes", "wurli", "organ", "clav" }))
    {
        out.family = "Keys";
        if (hasAnyToken(allTokens, { "rhodes", "ep", "epiano", "lounge", "stage73" }))
            out.canonicalRole = "rhodes";
        else if (hasAnyToken(allTokens, { "organ", "b3", "hammond" }))
            out.canonicalRole = "organ";
        else if (hasAnyToken(allTokens, { "clav", "clavinet" }))
            out.canonicalRole = "clavinet";
        else if (hasAnyToken(allTokens, { "piano", "pianoteq", "ivory" }) || hasAnySubstringToken(allTokens, { "piano" }))
            out.canonicalRole = "piano";
        else
            out.canonicalRole = "keys";

        addUniqueTag(out.tags, "keys");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 4. Pad / Atmosphere / Choir
    if (hasAnyToken(allTokens, { "pad", "pads", "atmos", "atmosphere", "ambient", "drone", "texture", "choir", "omnisphere" })
        || hasAnySubstringToken(allTokens, { "atmos", "ambient" }))
    {
        out.family = "Pad";
        out.canonicalRole = "warm_pad";
        addUniqueTag(out.tags, "pad");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 5. Strings / Orchestral
    if (hasAnyToken(allTokens, { "string", "strings", "violin", "viola", "cello", "orch", "orchestra", "orchestral",
                                 "symphony", "ensemble", "bbc", "harp" })
        || hasAnySubstringToken(allTokens, { "string", "orch" }))
    {
        out.family = "Strings";
        out.canonicalRole = "strings";
        addUniqueTag(out.tags, "strings");
        return out;
    }

    // 6. Brass / Horns / Woodwinds
    if (hasAnyToken(allTokens, { "brass", "horn", "horns", "trumpet", "sax", "saxophone", "trombone", "tuba", "woodwind" })
        || hasAnySubstringToken(allTokens, { "brass", "trumpet", "sax" }))
    {
        out.family = "Brass";
        if (hasAnyToken(allTokens, { "sax", "saxophone" }))
            out.canonicalRole = "sax";
        else if (hasAnyToken(allTokens, { "trumpet" }))
            out.canonicalRole = "trumpet";
        else
            out.canonicalRole = "brass_stabs";

        addUniqueTag(out.tags, "brass");
        addUniqueTag(out.tags, out.canonicalRole);
        return out;
    }

    // 7. Guitar / Plucked
    if (hasAnyToken(allTokens, { "guitar", "guitars", "gtr", "strat", "tele", "nylon", "banjo", "mandolin", "ukulele", "sitar", "pluck" })
        || hasAnySubstringToken(allTokens, { "guitar" }))
    {
        out.family = "Guitar";
        out.canonicalRole = "guitar";
        addUniqueTag(out.tags, "guitar");
        return out;
    }

    // 8. FX / Vocals
    if (hasAnyToken(allTokens, { "fx", "sfx", "riser", "noise", "vox", "vocal", "vocals", "vocoder", "talkbox" }))
    {
        out.family = "FX";
        out.canonicalRole = hasAnyToken(allTokens, { "vox", "vocal", "vocals", "vocoder", "talkbox" }) ? "vocal" : "fx";
        addUniqueTag(out.tags, "fx");
        return out;
    }

    // 9. Multi-instrument / Sampler (Spitfire LABS, Kontakt, DecentSampler, Sforzando, UVI, Halion)
    if (hasAnyToken(allTokens, { "labs", "kontakt", "sampler", "decentsampler", "sforzando", "halion", "uvi", "workstation" })
        || hasAnyToken(mfgTokens, { "spitfire" }))
    {
        out.family = "Keys";
        out.canonicalRole = "keys";
        addUniqueTag(out.tags, "sampler");
        addUniqueTag(out.tags, "keys");
        return out;
    }

    // 10. Synth / Lead (Vital, Serum, OB-Xd, Diva, Surge, Pigments, Massive, Sylenth, Prophet, Juno, generic Synth)
    if (hasAnyToken(allTokens, { "synth", "synths", "synthesizer", "lead", "leads", "vital", "serum", "obxd", "ob",
                                 "diva", "surge", "pigments", "massive", "sylenth", "sylenth1", "prophet", "juno",
                                 "jupiter", "wavetable", "analog", "poly", "mono", "fm", "modular", "arp", "zebra",
                                 "hive", "repro", "helm", "tyrell", "odin", "odin2", "cardinal", "vcv" })
        || hasAnySubstringToken(allTokens, { "synth", "obxd", "ob-xd" }))
    {
        out.family = "Lead";
        out.canonicalRole = "synth_lead";
        addUniqueTag(out.tags, "synth");
        addUniqueTag(out.tags, "lead");
        return out;
    }

    // Generic VST3 Instrument fallback: map cleanly to Lead (synth_lead) so VST3 synths remain browsable
    out.family = "Lead";
    out.canonicalRole = "synth_lead";
    addUniqueTag(out.tags, "synth");
    return out;
}

//==============================================================================
// Persistence (catalog.v1 JSON)
//==============================================================================

bool InstrumentCatalog::loadFromDisk(const juce::File& file)
{
    sources.clear();
    items.clear();
    userOverrides.clear();
    itemIndexById.clear();

    if (!file.existsAsFile())
    {
        updatedAt = currentUnixTimeSeconds();
        ensureBuiltInPresetsSeeded();
        return false;
    }

    const juce::String rawJson = file.loadFileAsString();
    const juce::var parsed = juce::JSON::parse(rawJson);
    if (!parsed.isObject())
    {
        updatedAt = currentUnixTimeSeconds();
        ensureBuiltInPresetsSeeded();
        return false;
    }

    updatedAt = static_cast<double>(parsed.getProperty("updated_at", currentUnixTimeSeconds()));

    // Parse sources
    if (auto* sourcesArr = parsed.getProperty("sources", juce::var()).getArray())
    {
        sources.reserve(static_cast<size_t>(sourcesArr->size()));
        for (const auto& sVar : *sourcesArr)
        {
            if (!sVar.isObject())
                continue;
            CatalogSource src;
            src.rootPath = sVar.getProperty("root_path", "").toString();
            src.packName = sVar.getProperty("pack_name", "").toString();
            src.copiedToLibrary = static_cast<bool>(sVar.getProperty("copied_to_library", false));
            src.dirMtimeNs = static_cast<juce::int64>(sVar.getProperty("dir_mtime_ns", 0));
            src.fileCount = static_cast<int>(sVar.getProperty("file_count", 0));
            if (src.rootPath.isNotEmpty())
                sources.push_back(std::move(src));
        }
    }

    // Parse items
    if (auto* itemsArr = parsed.getProperty("items", juce::var()).getArray())
    {
        items.reserve(static_cast<size_t>(itemsArr->size()) + 8);
        for (const auto& iVar : *itemsArr)
        {
            if (!iVar.isObject())
                continue;
            CatalogItem item;
            item.id = iVar.getProperty("id", "").toString();
            if (item.id.isEmpty())
                continue;
            item.displayName = iVar.getProperty("display_name", item.id).toString();
            item.family = normalizeFamilyName(iVar.getProperty("family", "Unknown").toString());
            item.canonicalRole = iVar.getProperty("canonical_role", "").toString();
            item.packName = iVar.getProperty("pack_name", "").toString();
            item.sourceType = iVar.getProperty("source_type", "").toString();
            item.path = iVar.getProperty("path", "").toString();
            item.pinnedRole = iVar.getProperty("pinned_role", "").toString();
            item.favorite = static_cast<bool>(iVar.getProperty("favorite", false));
            item.userEdited = static_cast<bool>(iVar.getProperty("user_edited", false));

            if (auto* tagsArr = iVar.getProperty("tags", juce::var()).getArray())
            {
                for (const auto& t : *tagsArr)
                {
                    const juce::String ts = t.toString().trim();
                    if (ts.isNotEmpty() && !item.tags.contains(ts))
                        item.tags.add(ts);
                }
            }

            items.push_back(std::move(item));
        }
    }

    // Parse user_overrides
    if (auto* ovObj = parsed.getProperty("user_overrides", juce::var()).getDynamicObject())
    {
        for (const auto& kv : ovObj->getProperties())
        {
            const juce::String id = kv.name.toString();
            const juce::var& v = kv.value;
            if (id.isEmpty() || !v.isObject())
                continue;

            CatalogUserOverride ov;
            ov.displayName = v.getProperty("display_name", "").toString();
            ov.family = v.getProperty("family", "").toString();
            ov.canonicalRole = v.getProperty("canonical_role", "").toString();
            ov.pinnedRole = v.getProperty("pinned_role", "").toString();
            ov.favorite = static_cast<bool>(v.getProperty("favorite", false));
            if (auto* tagsArr = v.getProperty("tags", juce::var()).getArray())
            {
                for (const auto& t : *tagsArr)
                {
                    const juce::String ts = t.toString().trim();
                    if (ts.isNotEmpty() && !ov.tags.contains(ts))
                        ov.tags.add(ts);
                }
            }
            userOverrides[id] = std::move(ov);
        }
    }

    ensureBuiltInPresetsSeeded();
    applyAllUserOverrides();
    rebuildIndex();
    return true;
}

bool InstrumentCatalog::saveToDisk(const juce::File& file) const
{
    const juce::File parentDir = file.getParentDirectory();
    if (!parentDir.exists() && !parentDir.createDirectory())
        return false;

    auto* rootObj = new juce::DynamicObject();
    rootObj->setProperty("schema_version", kSchemaVersion);
    rootObj->setProperty("catalog_format", juce::String(kCatalogFormat));
    rootObj->setProperty("updated_at", updatedAt > 0.0 ? updatedAt : currentUnixTimeSeconds());

    // Sources array
    juce::Array<juce::var> sourcesArr;
    for (const auto& src : sources)
    {
        auto* sObj = new juce::DynamicObject();
        sObj->setProperty("root_path", src.rootPath);
        sObj->setProperty("pack_name", src.packName);
        sObj->setProperty("copied_to_library", src.copiedToLibrary);
        sObj->setProperty("dir_mtime_ns", src.dirMtimeNs);
        sObj->setProperty("file_count", src.fileCount);
        sourcesArr.add(juce::var(sObj));
    }
    rootObj->setProperty("sources", sourcesArr);

    // Items array
    juce::Array<juce::var> itemsArr;
    for (const auto& item : items)
    {
        auto* iObj = new juce::DynamicObject();
        iObj->setProperty("id", item.id);
        iObj->setProperty("display_name", item.displayName);
        iObj->setProperty("family", item.family);
        iObj->setProperty("canonical_role", item.canonicalRole);
        iObj->setProperty("pack_name", item.packName);
        iObj->setProperty("source_type", item.sourceType);
        iObj->setProperty("path", item.path);

        juce::Array<juce::var> tagsArr;
        for (const auto& tag : item.tags)
            tagsArr.add(tag);
        iObj->setProperty("tags", tagsArr);

        iObj->setProperty("favorite", item.favorite);
        iObj->setProperty("pinned_role", item.pinnedRole);
        iObj->setProperty("user_edited", item.userEdited);
        itemsArr.add(juce::var(iObj));
    }
    rootObj->setProperty("items", itemsArr);

    // User overrides object
    auto* overridesObj = new juce::DynamicObject();
    for (const auto& [id, ov] : userOverrides)
    {
        auto* oObj = new juce::DynamicObject();
        oObj->setProperty("display_name", ov.displayName);
        oObj->setProperty("family", ov.family);
        oObj->setProperty("canonical_role", ov.canonicalRole);

        juce::Array<juce::var> tagsArr;
        for (const auto& tag : ov.tags)
            tagsArr.add(tag);
        oObj->setProperty("tags", tagsArr);

        oObj->setProperty("favorite", ov.favorite);
        oObj->setProperty("pinned_role", ov.pinnedRole);
        overridesObj->setProperty(id, juce::var(oObj));
    }
    rootObj->setProperty("user_overrides", juce::var(overridesObj));

    const juce::String jsonText = juce::JSON::toString(juce::var(rootObj), false);

    // Atomic write: write to temp file in same directory, then atomically replace target
    juce::TemporaryFile tempFile(file);
    if (!tempFile.getFile().replaceWithText(jsonText, false, false, "\n"))
        return false;

    return tempFile.overwriteTargetFileWithTemporary();
}

void InstrumentCatalog::clear()
{
    sources.clear();
    items.clear();
    userOverrides.clear();
    itemIndexById.clear();
    updatedAt = currentUnixTimeSeconds();
    ensureBuiltInPresetsSeeded();
}

//==============================================================================
// Hybrid Import & Incremental Refresh
//==============================================================================

int InstrumentCatalog::importSourceFolder(const juce::File& folder,
                                          bool copyIntoLibrary,
                                          const juce::File& libraryRoot)
{
    if (!folder.isDirectory())
        return 0;

    juce::String packName = folder.getFileName().trim();
    if (packName.isEmpty())
        packName = "Imported Pack";

    juce::File effectiveRoot = folder;
    bool didCopy = false;

    if (copyIntoLibrary)
    {
        if (!libraryRoot.exists())
            libraryRoot.createDirectory();

        juce::String safeFolderName = packName.retainCharacters("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 _-()").trim();
        if (safeFolderName.isEmpty())
            safeFolderName = "Imported_Pack";

        juce::File destDir = libraryRoot.getChildFile(safeFolderName);
        if (normalizePathKey(destDir.getFullPathName()) != normalizePathKey(folder.getFullPathName()))
        {
            if (copyDirectoryRecursive(folder, destDir, 0))
            {
                effectiveRoot = destDir;
                didCopy = true;
            }
        }
        else
        {
            didCopy = true;
        }
    }

    return indexSourceRootInPlace(effectiveRoot, packName, didCopy);
}

int InstrumentCatalog::refreshChangedSourcesOnly()
{
    int refreshedSources = 0;

    // Take snapshot of source list since indexSourceRootInPlace updates sources in place
    const std::vector<CatalogSource> existingSources = sources;
    for (const auto& src : existingSources)
    {
        juce::File rootDir(src.rootPath);
        if (!rootDir.isDirectory())
            continue;

        const DirFingerprint fp = computeDirectoryFingerprint(rootDir, 16);
        if (fp.maxMtimeNs == src.dirMtimeNs && fp.fileCount == src.fileCount)
            continue;

        indexSourceRootInPlace(rootDir, src.packName, src.copiedToLibrary);
        ++refreshedSources;
    }

    return refreshedSources;
}

//==============================================================================
// Native VST3 Plugin Integration
//==============================================================================

int InstrumentCatalog::upsertVst3Plugins(const std::vector<Vst3PluginRecord>& plugins)
{
    // Remove stale sourceType == "vst3" entries while keeping userOverrides intact
    items.erase(
        std::remove_if(items.begin(), items.end(),
                       [](const CatalogItem& existing)
                       {
                           return existing.sourceType == "vst3";
                       }),
        items.end());

    std::vector<juce::String> seenIdsLower;
    seenIdsLower.reserve(plugins.size());

    int addedCount = 0;
    for (const auto& rec : plugins)
    {
        juce::String pluginId = rec.id.trim();
        if (pluginId.isEmpty())
        {
            const juce::String slug = sanitizeSlug(rec.displayName).substring(0, 32);
            const juce::String hash = fnv1aHex8(rec.displayName + ":" + rec.manufacturer + ":" + rec.fileOrIdentifier);
            pluginId = "vst3:" + (slug.isNotEmpty() ? (slug + "_") : juce::String()) + hash;
        }
        else if (!pluginId.startsWithIgnoreCase("vst3:"))
        {
            pluginId = "vst3:" + pluginId;
        }

        const juce::String lowerId = pluginId.toLowerCase();
        if (std::find(seenIdsLower.begin(), seenIdsLower.end(), lowerId) != seenIdsLower.end())
            continue;
        seenIdsLower.push_back(lowerId);

        const CatalogClassification cls = classifyVst3Plugin(rec);

        CatalogItem item;
        item.id = pluginId;
        item.displayName = cls.displayName;
        item.family = normalizeFamilyName(cls.family);
        item.canonicalRole = cls.canonicalRole;
        item.packName = rec.manufacturer.trim().isNotEmpty()
            ? rec.manufacturer.trim()
            : juce::String("VST3 Plugins");
        item.sourceType = "vst3";
        item.path = rec.fileOrIdentifier.trim().replaceCharacter('\\', '/');
        item.tags = cls.tags;
        addUniqueTag(item.tags, "vst3");
        item.favorite = false;
        item.pinnedRole = "";
        item.userEdited = false;

        items.push_back(std::move(item));
        ++addedCount;
    }

    updatedAt = currentUnixTimeSeconds();
    ensureBuiltInPresetsSeeded();
    applyAllUserOverrides();
    rebuildIndex();

    return addedCount;
}

int InstrumentCatalog::indexSourceRootInPlace(const juce::File& effectiveRoot,
                                              const juce::String& packName,
                                              bool copiedToLibrary)
{
    const juce::String normalizedRoot = toForwardSlashPath(effectiveRoot);
    const juce::String rootKey = normalizePathKey(normalizedRoot);
    const DirFingerprint fp = computeDirectoryFingerprint(effectiveRoot, 16);

    std::vector<CatalogItem> discovered;

    std::function<void(const juce::File&, int, bool)> walkDir =
        [&](const juce::File& dir, int depth, bool parentHasStructuredPrograms)
    {
        if (depth > 16 || !dir.isDirectory())
            return;

        juce::Array<juce::File> xpmFiles;
        juce::Array<juce::File> sfzFiles;
        juce::Array<juce::File> sf2Files;
        juce::Array<juce::File> audioFiles;

        auto childFiles = dir.findChildFiles(juce::File::findFiles, false);
        std::sort(childFiles.begin(), childFiles.end(),
                  [](const juce::File& a, const juce::File& b)
                  {
                      return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
                  });

        for (const auto& f : childFiles)
        {
            if (f.getFileName().startsWithChar('.'))
                continue;
            if (f.hasFileExtension("xpm"))
                xpmFiles.add(f);
            else if (f.hasFileExtension("sfz"))
                sfzFiles.add(f);
            else if (f.hasFileExtension("sf2"))
                sf2Files.add(f);
            else if (isAudioExtension(f))
                audioFiles.add(f);
        }

        auto addAssetItem = [&](const juce::File& target,
                                const juce::String& sourceType,
                                const juce::String& xpmProgType)
        {
            const juce::String relPath = target.getRelativePathFrom(effectiveRoot).replaceCharacter('\\', '/');
            const CatalogClassification cls = classifyAsset(target, effectiveRoot, xpmProgType);

            CatalogItem item;
            item.id = makeStableItemId(sourceType, packName, relPath);
            item.displayName = cls.displayName;
            item.family = cls.family;
            item.canonicalRole = cls.canonicalRole;
            item.packName = packName;
            item.sourceType = sourceType;
            item.path = toForwardSlashPath(target);
            item.tags = cls.tags;
            addUniqueTag(item.tags, sourceType);
            item.favorite = false;
            item.pinnedRole = "";
            item.userEdited = false;
            discovered.push_back(std::move(item));
        };

        for (const auto& xpm : xpmFiles)
            addAssetItem(xpm, "xpm", readXpmProgramTypeFast(xpm));

        for (const auto& sfz : sfzFiles)
            addAssetItem(sfz, "sfz", {});

        for (const auto& sf2 : sf2Files)
            addAssetItem(sf2, "sf2", {});

        const bool hasStructuredPrograms = !xpmFiles.isEmpty() || !sfzFiles.isEmpty();
        const bool isBackingSamplesSubdir = parentHasStructuredPrograms
            && (dir.getFileName().equalsIgnoreCase("samples")
                || dir.getFileName().equalsIgnoreCase("wav")
                || dir.getFileName().equalsIgnoreCase("audio"));

        if (!audioFiles.isEmpty() && !hasStructuredPrograms && !isBackingSamplesSubdir)
        {
            int noteNamedCount = 0;
            for (const auto& af : audioFiles)
            {
                if (isNoteNamedAudioStem(af.getFileNameWithoutExtension()))
                    ++noteNamedCount;
            }

            if (audioFiles.size() > 6 && noteNamedCount * 10 >= audioFiles.size() * 6)
            {
                // Collapse note-named multisample folder into one clean instrument entry
                addAssetItem(dir, "multisample_folder", {});
            }
            else
            {
                for (const auto& af : audioFiles)
                    addAssetItem(af, "audio", {});
            }
        }

        if (depth == 16)
            return;

        auto subDirs = dir.findChildFiles(juce::File::findDirectories, false);
        std::sort(subDirs.begin(), subDirs.end(),
                  [](const juce::File& a, const juce::File& b)
                  {
                      return a.getFileName().compareIgnoreCase(b.getFileName()) < 0;
                  });

        for (const auto& sub : subDirs)
        {
            if (shouldSkipDir(sub.getFileName()))
                continue;
            walkDir(sub, depth + 1, hasStructuredPrograms);
        }
    };

    walkDir(effectiveRoot, 0, false);

    // Update or add source entry
    bool updatedExistingSource = false;
    for (auto& src : sources)
    {
        if (normalizePathKey(src.rootPath) == rootKey)
        {
            src.rootPath = normalizedRoot;
            src.packName = packName;
            src.copiedToLibrary = copiedToLibrary;
            src.dirMtimeNs = fp.maxMtimeNs;
            src.fileCount = fp.fileCount;
            updatedExistingSource = true;
            break;
        }
    }
    if (!updatedExistingSource)
    {
        CatalogSource src;
        src.rootPath = normalizedRoot;
        src.packName = packName;
        src.copiedToLibrary = copiedToLibrary;
        src.dirMtimeNs = fp.maxMtimeNs;
        src.fileCount = fp.fileCount;
        sources.push_back(std::move(src));
    }

    // Remove previous items originating under this rootPath (never remove built-in apollo_analog or vst3 plugins)
    const juce::String rootPrefix = rootKey + "/";
    items.erase(
        std::remove_if(items.begin(), items.end(),
                       [&](const CatalogItem& existing)
                       {
                           if (existing.sourceType == "apollo_analog"
                               || existing.sourceType == "apollo_studio"
                               || existing.sourceType == "vst3")
                               return false;
                           const juce::String itemKey = normalizePathKey(existing.path);
                           return itemKey == rootKey || itemKey.startsWith(rootPrefix);
                       }),
        items.end());

    // Append newly discovered items
    const int discoveredCount = static_cast<int>(discovered.size());
    for (auto& item : discovered)
        items.push_back(std::move(item));

    updatedAt = currentUnixTimeSeconds();
    ensureBuiltInPresetsSeeded();
    applyAllUserOverrides();
    rebuildIndex();

    return discoveredCount;
}

//==============================================================================
// Persistent User Overrides
//==============================================================================

void InstrumentCatalog::setUserOverride(const juce::String& instrumentId,
                                        const juce::String& family,
                                        const juce::String& canonicalRole,
                                        const juce::String& displayName,
                                        const juce::StringArray& tags,
                                        bool favorite,
                                        const juce::String& pinnedRole)
{
    if (instrumentId.isEmpty())
        return;

    const CatalogItem* existing = findById(instrumentId);

    CatalogUserOverride ov;
    ov.displayName = displayName.trim().isNotEmpty()
        ? displayName.trim()
        : (existing ? existing->displayName : juce::String());
    ov.family = family.trim().isNotEmpty()
        ? normalizeFamilyName(family)
        : (existing ? existing->family : juce::String());
    ov.canonicalRole = canonicalRole.trim().isNotEmpty()
        ? canonicalRole.trim().toLowerCase()
        : (existing ? existing->canonicalRole : juce::String());
    ov.tags = !tags.isEmpty()
        ? tags
        : (existing ? existing->tags : juce::StringArray());
    ov.favorite = favorite;
    ov.pinnedRole = pinnedRole.trim().toLowerCase();

    // If pinning this instrument to a role, unpin any other item currently pinned to that exact role
    if (ov.pinnedRole.isNotEmpty())
    {
        for (auto& [otherId, otherOv] : userOverrides)
        {
            if (otherId != instrumentId && otherOv.pinnedRole.equalsIgnoreCase(ov.pinnedRole))
                otherOv.pinnedRole.clear();
        }
        for (auto& item : items)
        {
            if (item.id != instrumentId && item.pinnedRole.equalsIgnoreCase(ov.pinnedRole))
                item.pinnedRole.clear();
        }
    }

    userOverrides[instrumentId] = ov;
    updatedAt = currentUnixTimeSeconds();
    applyAllUserOverrides();
    rebuildIndex();
}

void InstrumentCatalog::clearUserOverride(const juce::String& instrumentId)
{
    userOverrides.erase(instrumentId);
    if (auto it = itemIndexById.find(instrumentId); it != itemIndexById.end() && it->second < items.size())
    {
        items[it->second].userEdited = false;
        items[it->second].pinnedRole.clear();
        items[it->second].favorite = false;
    }
    updatedAt = currentUnixTimeSeconds();
}

//==============================================================================
// Query & Role-Aware Default Routing
//==============================================================================

std::vector<CatalogItem> InstrumentCatalog::getItemsByFamily(const juce::String& family) const
{
    return search({}, family);
}

std::vector<CatalogItem> InstrumentCatalog::getVst3Instruments() const
{
    return search({}, "VST3");
}

std::vector<CatalogItem> InstrumentCatalog::search(const juce::String& query,
                                                   const juce::String& familyFilter) const
{
    const juce::String famTrim = familyFilter.trim();
    const bool filterAll = famTrim.isEmpty() || famTrim.equalsIgnoreCase("All");
    const bool filterAnalog = famTrim.equalsIgnoreCase("Analog") || famTrim.equalsIgnoreCase("Apollo Analog");
    const bool filterStudio = famTrim.equalsIgnoreCase("Studio") || famTrim.equalsIgnoreCase("Apollo Studio");
    const bool filterHybrid = famTrim.equalsIgnoreCase("Hybrid")
        || famTrim.equalsIgnoreCase("Apollo Hybrid")
        || famTrim.equalsIgnoreCase("Custom Instruments");
    const bool filterVst3 = famTrim.equalsIgnoreCase("VST3")
        || famTrim.equalsIgnoreCase("VST3 Plugins")
        || famTrim.equalsIgnoreCase("Plugins");
    const juce::String famNorm = (!filterAll && !filterAnalog && !filterStudio && !filterHybrid && !filterVst3)
        ? normalizeFamilyName(famTrim)
        : juce::String();

    const juce::StringArray queryTokens = tokenizeLower(query);

    auto matchesQuery = [&](const CatalogItem& item) -> bool
    {
        if (queryTokens.isEmpty())
            return true;

        const juce::String haystack = (item.displayName + " "
                                       + item.family + " "
                                       + item.canonicalRole + " "
                                       + item.packName + " "
                                       + item.sourceType + " "
                                       + item.pinnedRole + " "
                                       + item.tags.joinIntoString(" ") + " "
                                       + item.id).toLowerCase();

        for (const auto& qt : queryTokens)
        {
            if (!haystack.contains(qt))
                return false;
        }
        return true;
    };

    std::vector<CatalogItem> results;
    results.reserve(items.size() + 16);

    if (filterStudio)
    {
        for (const auto& studioItem : getBuiltInStudioPresets())
        {
            if (matchesQuery(studioItem))
                results.push_back(studioItem);
        }
    }
    else if (filterHybrid)
    {
        for (const auto& item : items)
        {
            if (item.sourceType == "apollo_inst" && matchesQuery(item))
                results.push_back(item);
        }
        for (const auto& hybridItem : getBuiltInHybridPresets())
        {
            if (itemIndexById.find(hybridItem.id) != itemIndexById.end())
                continue;
            if (matchesQuery(hybridItem))
                results.push_back(hybridItem);
        }
    }
    else
    {
        for (const auto& item : items)
        {
            if (filterAnalog)
            {
                if (item.sourceType != "apollo_analog")
                    continue;
            }
            else if (filterVst3)
            {
                if (item.sourceType != "vst3")
                    continue;
            }
            else if (!filterAll)
            {
                if (!item.family.equalsIgnoreCase(famNorm))
                    continue;
            }

            if (!matchesQuery(item))
                continue;

            results.push_back(item);
        }

        // Include built-in Apollo Studio & Hybrid presets on explicit text queries (while keeping
        // empty-query "All" / family browse counts backward-compatible with Slice 10A/10B tests).
        if (!filterAnalog && !filterVst3 && !queryTokens.isEmpty())
        {
            for (const auto& studioItem : getBuiltInStudioPresets())
            {
                if (itemIndexById.find(studioItem.id) != itemIndexById.end())
                    continue;
                if (!filterAll && !studioItem.family.equalsIgnoreCase(famNorm))
                    continue;
                if (!matchesQuery(studioItem))
                    continue;
                results.push_back(studioItem);
            }
            for (const auto& hybridItem : getBuiltInHybridPresets())
            {
                if (itemIndexById.find(hybridItem.id) != itemIndexById.end())
                    continue;
                if (!filterAll && !hybridItem.family.equalsIgnoreCase(famNorm))
                    continue;
                if (!matchesQuery(hybridItem))
                    continue;
                results.push_back(hybridItem);
            }
        }
    }

    // Sort cleanly: Favorites first, then Pinned, then Family -> Pack -> Clean Display Name
    std::sort(results.begin(), results.end(),
              [](const CatalogItem& a, const CatalogItem& b)
              {
                  if (a.favorite != b.favorite)
                      return a.favorite > b.favorite;
                  const bool aPinned = a.pinnedRole.isNotEmpty();
                  const bool bPinned = b.pinnedRole.isNotEmpty();
                  if (aPinned != bPinned)
                      return aPinned > bPinned;
                  const int famCmp = a.family.compareIgnoreCase(b.family);
                  if (famCmp != 0)
                      return famCmp < 0;
                  const int packCmp = a.packName.compareIgnoreCase(b.packName);
                  if (packCmp != 0)
                      return packCmp < 0;
                  return a.displayName.compareIgnoreCase(b.displayName) < 0;
              });

    return results;
}

const CatalogItem* InstrumentCatalog::findById(const juce::String& id) const
{
    auto it = itemIndexById.find(id);
    if (it != itemIndexById.end() && it->second < items.size())
        return &items[it->second];
    if (auto* studio = findBuiltInStudioPresetById(id))
        return studio;
    return findBuiltInHybridPresetById(id);
}

bool InstrumentCatalog::isItemPlayable(const CatalogItem& item)
{
    const juce::String st = item.sourceType.trim().toLowerCase();
    if (st == "apollo_analog" || st == "apollo_studio" || st == "apollo_inst" || st == "vst3")
        return true;

    const juce::String trimmedPath = item.path.trim();
    if (trimmedPath.isEmpty())
        return false;

    const juce::File assetFile(trimmedPath);

    if (st == "xpm")
    {
        if (!assetFile.existsAsFile() || assetFile.getSize() <= 0)
            return false;

        const auto xml = juce::XmlDocument::parse(assetFile);
        if (xml == nullptr)
            return false;

        return xmlHasPlayableXpmLayer(*xml, assetFile.getParentDirectory());
    }

    if (st == "sfz")
        return isSfzFilePlayable(assetFile);

    if (st == "sf2" || st == "audio" || st == "sample")
        return assetFile.existsAsFile() && assetFile.getSize() > 0;

    if (st == "multisample_folder" || st == "multisample")
    {
        if (!assetFile.isDirectory())
            return false;

        const auto childFiles = assetFile.findChildFiles(juce::File::findFiles, false);
        for (const auto& f : childFiles)
        {
            if (isExistingAudioFile(f))
                return true;
        }
        return false;
    }

    return false;
}

juce::String InstrumentCatalog::resolveDefaultForRole(const juce::String& roleOrTrackName,
                                                      const juce::String& genre,
                                                      bool requirePlayable) const
{
    const juce::String reqLower = roleOrTrackName.trim().toLowerCase();
    const juce::String genreLower = genre.trim().toLowerCase();
    if (reqLower.isEmpty())
        return {};

    const juce::StringArray reqTokens = tokenizeLower(reqLower);
    const juce::StringArray genreTokens = tokenizeLower(genreLower);

    // Derive target family and canonical role hint from role/track name
    juce::String targetFamily;
    juce::String targetRole;

    // Slice 21.1: Detect orchestral pitched percussion BEFORE generic "drum" tokens so
    // "Timpani (Drums)" / "Drums: timpani" / pitched mallets never hijack into an unpinned
    // drum kit expansion (e.g. Kit Adventurous 108). Explicit user-pinned items still win
    // in Priority 1, while unpinned lookup returns {} so caller falls back to GM SF2 Prog 47.
    if (hasAnyToken(reqTokens, { "timpani", "timpanis", "tympani", "kettledrum", "kettledrums",
                                 "tubular", "glockenspiel", "marimba", "vibraphone",
                                 "xylophone", "celesta", "celeste", "chime", "chimes",
                                 "gong", "gongs", "tamtam" })
        || reqLower.contains("timpani")
        || reqLower.contains("tympani")
        || reqLower.contains("kettledrum"))
    {
        targetFamily = "OrchestralPercussion";
        targetRole = "timpani";
    }
    else if (hasAnyToken(reqTokens, { "drum", "drums", "drumkit", "kit", "kick", "snare", "hat", "hihat", "perc", "percussion" })
             || reqLower.contains("drum"))
    {
        targetFamily = "Drums";
        targetRole = "drum_kit";
    }
    else if (hasAnyToken(reqTokens, { "flute", "washint", "panflute", "shakuhachi", "piccolo" })
             || reqLower.contains("flute") || reqLower.contains("washint"))
    {
        targetFamily = "Lead";
        targetRole = "flute";
    }
    else if (hasAnyToken(reqTokens, { "talkbox", "vocoder" }))
    {
        targetFamily = "Lead";
        targetRole = "talkbox_lead";
    }
    else if (hasAnyToken(reqTokens, { "whine", "whistle" }))
    {
        targetFamily = "Lead";
        targetRole = "whine_lead";
    }
    else if (hasAnyToken(reqTokens, { "lead", "leads", "synthlead", "melody" }) || reqLower.contains("lead"))
    {
        targetFamily = "Lead";
        targetRole = "synth_lead";
    }
    else if (hasAnyToken(reqTokens, { "moog", "sub", "808", "synthbass", "bass", "begena" }) || reqLower.contains("bass"))
    {
        targetFamily = "Bass";
        if (hasAnyToken(reqTokens, { "acoustic", "upright", "begena", "contrabass" }))
            targetRole = "acoustic_bass";
        else if (hasAnyToken(reqTokens, { "moog", "sub", "synth", "synthbass" })
                 || reqLower.contains("moog") || reqLower.contains("synth_bass") || reqLower.contains("sub_bass"))
            targetRole = "moog_bass";
        else
            targetRole = "bass";
    }
    else if (hasAnyToken(reqTokens, { "pad", "pads", "atmos", "ambient", "warmpad", "choir" }) || reqLower.contains("pad"))
    {
        targetFamily = "Pad";
        if (hasAnyToken(reqTokens, { "choir", "vocal", "vox" }))
            targetRole = "vocal_pad";
        else
            targetRole = "warm_pad";
    }
    else if (hasAnyToken(reqTokens, { "brass", "horn", "horns", "stab", "stabs", "trumpet", "trombone", "sax", "saxophone" }) || reqLower.contains("brass"))
    {
        targetFamily = "Brass";
        if (hasAnyToken(reqTokens, { "sax", "saxophone" }))
            targetRole = "sax";
        else if (hasAnyToken(reqTokens, { "trumpet", "trp" }))
            targetRole = "trumpet";
        else
            targetRole = "brass_stabs";
    }
    else if (hasAnyToken(reqTokens, { "clav", "clavinet" }))
    {
        targetFamily = "Keys";
        targetRole = "clavinet";
    }
    else if (hasAnyToken(reqTokens, { "rhodes", "rhds", "wurli", "wurlitzer", "ep", "epiano", "keys", "piano", "pno", "organ", "org", "b3", "hammond", "chords" }) || reqLower.contains("key"))
    {
        targetFamily = "Keys";
        if (hasAnyToken(reqTokens, { "wurli", "wurlitzer" }))
            targetRole = "wurlitzer";
        else if (hasAnyToken(reqTokens, { "rhodes", "rhds", "ep", "epiano" }))
            targetRole = "rhodes";
        else if (hasAnyToken(reqTokens, { "organ", "org", "b3", "hammond" }))
            targetRole = "organ";
        else if (hasAnyToken(reqTokens, { "piano", "pno" }))
            targetRole = "piano";
        else
            targetRole = "keys";
    }
    else if (hasAnyToken(reqTokens, { "string", "strings", "violin", "cello", "orch", "harp", "masenqo", "masinko" }))
    {
        targetFamily = "Strings";
        targetRole = hasAnyToken(reqTokens, { "harp" }) ? "harp" : "strings";
    }
    else if (hasAnyToken(reqTokens, { "guitar", "gtr", "krar", "lyre", "pluck" }))
    {
        targetFamily = "Guitar";
        targetRole = hasAnyToken(reqTokens, { "krar", "lyre" }) ? "krar" : "guitar";
    }
    else if (hasAnyToken(reqTokens, { "fx", "sfx", "riser", "vocal", "vox" }))
    {
        targetFamily = "FX";
        targetRole = "fx";
    }

    // -------------------------------------------------------------------------
    // Priority 1: User-pinned item matching requested role or family
    //             (honors User-Pinned VST3, Apollo Analog, or Expansion items)
    // -------------------------------------------------------------------------
    for (const auto& item : items)
    {
        if (item.pinnedRole.isEmpty())
            continue;
        if (requirePlayable && !isItemPlayable(item))
            continue;

        if (matchesRoleOrFamily(item.pinnedRole, reqLower, targetRole, targetFamily))
            return item.id;
    }

    // Secondary Priority 1 pass: generic family/synth requests (e.g. "Bass", "Synth Bass",
    // "Lead", "Drums") honor a pinned role belonging to that same family (e.g. "synth_bass").
    if (targetFamily.isNotEmpty() && targetFamily != "Unknown")
    {
        const juce::String reqNorm = normalizeRoleToken(reqLower);
        const juce::String famNorm = normalizeRoleToken(targetFamily);
        const bool isGenericFamilyReq = (reqNorm == famNorm)
            || (reqNorm == famNorm + "s")
            || (famNorm == reqNorm + "s")
            || (reqNorm == "synth_" + famNorm);

        if (isGenericFamilyReq)
        {
            for (const auto& item : items)
            {
                if (item.pinnedRole.isEmpty())
                    continue;
                if (requirePlayable && !isItemPlayable(item))
                    continue;

                const juce::String pinNorm = normalizeRoleToken(item.pinnedRole);
                const bool pinMatchesFam = pinNorm.endsWith("_" + famNorm)
                    || pinNorm.startsWith(famNorm + "_")
                    || (famNorm == "drums" && (pinNorm == "drum_kit" || pinNorm == "drum"))
                    || (famNorm == "keys" && (pinNorm == "piano" || pinNorm == "rhodes" || pinNorm == "wurlitzer"
                                              || pinNorm == "clavinet" || pinNorm == "organ"));
                if (pinMatchesFam)
                    return item.id;
            }
        }
    }

    // Helper to pick best indexed Expansion / SFZ / sample item in a family
    auto findBestExpansionInFamily = [&](const juce::String& fam) -> juce::String
    {
        const CatalogItem* best = nullptr;
        int bestScore = -1;

        for (const auto& item : items)
        {
            if (!isExpansionOrSampleSource(item.sourceType))
                continue;
            if (!item.family.equalsIgnoreCase(fam))
                continue;
            if (hasSubRoleConflict(targetRole, item.canonicalRole))
                continue;
            if (requirePlayable && !isItemPlayable(item))
                continue;

            int score = 10;
            if (item.sourceType == "xpm" || item.sourceType == "sfz")
                score += 20;
            else if (item.sourceType == "multisample_folder" || item.sourceType == "multisample" || item.sourceType == "sf2")
                score += 12;

            if (item.favorite)
                score += 15;
            if (targetRole.isNotEmpty() && item.canonicalRole.equalsIgnoreCase(targetRole))
                score += 18;
            for (const auto& gt : genreTokens)
            {
                if (item.tags.contains(gt) || item.packName.toLowerCase().contains(gt))
                    score += 10;
            }
            if (genreLower.isNotEmpty() && item.tags.contains(genreLower))
                score += 10;

            if (score > bestScore)
            {
                bestScore = score;
                best = &item;
            }
        }

        return best ? best->id : juce::String();
    };

    auto returnAnalogIfPresent = [&](const char* presetId) -> juce::String
    {
        if (const auto* found = findById(presetId))
        {
            if (!requirePlayable || isItemPlayable(*found))
                return found->id;
        }
        return {};
    };

    const bool isGFunkGenre = genreLower.contains("g_funk") || genreLower.contains("gfunk")
        || genreLower.contains("west_coast") || genreLower.contains("funk");
    const bool isLofiGenre = genreLower.contains("lofi") || genreLower.contains("lo_fi")
        || genreLower.contains("rnb");

    // -------------------------------------------------------------------------
    // Priority 2: Curated Apollo Analog for Synth Lead / Synth Bass / Pad /
    //             Synth Brass, indexed Expansion/SFZ when playable, and curated
    //             Apollo Studio built-in defaults when no playable expansion matches
    // -------------------------------------------------------------------------
    if (targetFamily == "Lead")
    {
        if (targetRole == "flute")
        {
            if (requirePlayable)
                return returnAnalogIfPresent("studio:airy_flute_washint");
            return {};
        }
        if (targetRole == "talkbox_lead")
            return returnAnalogIfPresent("analog:talkbox_lead");
        if (targetRole == "whine_lead" || isGFunkGenre
            || hasAnyToken(reqTokens, { "sine", "gfunk", "west" }))
            return returnAnalogIfPresent("analog:gfunk_whine_lead");
        return returnAnalogIfPresent("analog:classic_saw_lead");
    }

    if (targetFamily == "Bass")
    {
        const bool isAcousticBass = hasAnyToken(reqTokens, { "acoustic", "upright", "slap", "electric", "fretless", "begena", "contrabass" });
        if (!isAcousticBass && (targetRole == "moog_bass" || isGFunkGenre
                                || hasAnyToken(reqTokens, { "synth", "moog", "sub", "808" })
                                || reqLower == "bass"))
        {
            return returnAnalogIfPresent("analog:moog_sub_bass");
        }
        const juce::String expBass = findBestExpansionInFamily("Bass");
        if (expBass.isNotEmpty())
            return expBass;
        if (!isAcousticBass)
            return returnAnalogIfPresent("analog:moog_sub_bass");
        if (requirePlayable)
            return returnAnalogIfPresent("studio:upright_acoustic_bass");
        return {};
    }

    if (targetFamily == "Pad")
    {
        if (requirePlayable && targetRole == "vocal_pad")
            return returnAnalogIfPresent("studio:vocal_choir_pad");
        return returnAnalogIfPresent("analog:warm_analog_pad");
    }

    if (targetFamily == "Brass")
    {
        const bool isSoloAcousticHorn = hasAnyToken(reqTokens, { "sax", "saxophone", "solo" });
        const bool isSectionHorns = hasAnyToken(reqTokens, { "horn", "horns", "section", "trumpet", "trombone", "acoustic", "orchestral" })
            && !hasAnyToken(reqTokens, { "synth", "poly" });
        if (!isSoloAcousticHorn && !(requirePlayable && isSectionHorns))
            return returnAnalogIfPresent("analog:poly_synth_brass");
        const juce::String expBrass = findBestExpansionInFamily("Brass");
        if (expBrass.isNotEmpty())
            return expBrass;
        if (requirePlayable)
            return returnAnalogIfPresent("studio:section_brass_horns");
        return {};
    }

    if (targetFamily == "OrchestralPercussion")
    {
        // Unpinned orchestral pitched percussion always falls back to GM SoundFont (e.g. Prog 47 Timpani)
        return {};
    }

    if (targetFamily == "Drums")
    {
        return findBestExpansionInFamily("Drums");
    }

    if (targetFamily == "Keys")
    {
        // Prefer indexed Expansion / SFZ for Keys when installed
        const juce::String expKeys = findBestExpansionInFamily("Keys");
        if (expKeys.isNotEmpty())
            return expKeys;

        if (requirePlayable)
        {
            if (targetRole == "rhodes")
                return returnAnalogIfPresent("studio:rhodes_mk1");
            if (targetRole == "wurlitzer")
                return returnAnalogIfPresent("studio:wurlitzer_200a");
            if (targetRole == "clavinet")
                return returnAnalogIfPresent("studio:clavinet_d6");
        }

        if (targetRole == "clavinet")
            return returnAnalogIfPresent("analog:funk_clav_synth");
        if (isLofiGenre || hasAnyToken(reqTokens, { "lofi", "warm" }))
            return returnAnalogIfPresent("analog:lofi_warm_keys");
        return {};
    }

    if (targetFamily.isNotEmpty() && targetFamily != "Unknown")
    {
        const juce::String expMatch = findBestExpansionInFamily(targetFamily);
        if (expMatch.isNotEmpty())
            return expMatch;

        if (requirePlayable)
        {
            if (targetFamily == "Guitar")
            {
                if (targetRole == "krar")
                    return returnAnalogIfPresent("studio:ethiopian_krar");
                return returnAnalogIfPresent("studio:acoustic_guitar");
            }
            if (targetFamily == "Strings")
            {
                if (targetRole == "harp")
                    return returnAnalogIfPresent("studio:concert_harp");
                return returnAnalogIfPresent("studio:warm_string_ensemble");
            }
        }
    }

    // -------------------------------------------------------------------------
    // Priority 3: Empty string -> caller falls back to GM SF2
    // -------------------------------------------------------------------------
    return {};
}

//==============================================================================
// Internal Helpers
//==============================================================================

void InstrumentCatalog::ensureBuiltInPresetsSeeded()
{
    rebuildIndex();
    const auto presets = getBuiltInAnalogPresets();
    std::vector<CatalogItem> missing;

    for (const auto& preset : presets)
    {
        if (itemIndexById.find(preset.id) == itemIndexById.end())
            missing.push_back(preset);
    }

    if (!missing.empty())
    {
        // Insert missing built-in presets at the front so Apollo Analog is always prominent
        items.insert(items.begin(), missing.begin(), missing.end());
        rebuildIndex();
    }
}

void InstrumentCatalog::applyOverrideToItem(CatalogItem& item, const CatalogUserOverride& ov) const
{
    if (ov.displayName.isNotEmpty())
        item.displayName = ov.displayName;
    if (ov.family.isNotEmpty())
        item.family = normalizeFamilyName(ov.family);
    if (ov.canonicalRole.isNotEmpty())
        item.canonicalRole = ov.canonicalRole;
    if (!ov.tags.isEmpty())
        item.tags = ov.tags;
    item.favorite = ov.favorite;
    item.pinnedRole = ov.pinnedRole;
    item.userEdited = true;
}

void InstrumentCatalog::applyAllUserOverrides()
{
    for (auto& item : items)
    {
        auto it = userOverrides.find(item.id);
        if (it != userOverrides.end())
            applyOverrideToItem(item, it->second);
    }
}

void InstrumentCatalog::rebuildIndex()
{
    itemIndexById.clear();
    for (size_t i = 0; i < items.size(); ++i)
        itemIndexById[items[i].id] = i;
}

bool InstrumentCatalog::shouldSkipDir(const juce::String& dirName)
{
    if (dirName.isEmpty())
        return true;
    if (dirName.startsWithChar('.') || dirName.startsWithChar('_'))
        return true;
    if (dirName.equalsIgnoreCase("__MACOSX") || dirName.equalsIgnoreCase(".git"))
        return true;
    return false;
}

bool InstrumentCatalog::isAudioExtension(const juce::File& file)
{
    return file.hasFileExtension("wav")
        || file.hasFileExtension("flac")
        || file.hasFileExtension("aif")
        || file.hasFileExtension("aiff");
}

bool InstrumentCatalog::isNoteNamedAudioStem(const juce::String& stem)
{
    // Match note tokens like C3, D#4, F#2, Bb1, Ab5, or 3-digit MIDI note numbers (024..108)
    // as delimited tokens or trailing suffixes.
    juce::StringArray tokens;
    tokens.addTokens(stem, "_- ", "");
    tokens.removeEmptyStrings();

    for (const auto& tok : tokens)
    {
        const juce::String t = tok.trim();
        if (t.length() >= 2 && t.length() <= 4)
        {
            const juce::juce_wchar noteChar = juce::CharacterFunctions::toUpperCase(t[0]);
            if (noteChar >= 'A' && noteChar <= 'G')
            {
                int idx = 1;
                if (idx < t.length() && (t[idx] == '#' || t[idx] == 'b' || t[idx] == 'B' || t[idx] == 's' || t[idx] == 'S'))
                    ++idx;
                if (idx < t.length())
                {
                    if (t[idx] == '-' && idx + 1 < t.length())
                        ++idx;
                    const juce::String oct = t.substring(idx);
                    if (oct.length() == 1 && juce::CharacterFunctions::isDigit(oct[0]))
                        return true;
                }
            }
        }

        // Check 3-digit MIDI pitch token like "036", "060", "072"
        if (t.length() == 3 && t.containsOnly("0123456789"))
        {
            const int midi = t.getIntValue();
            if (midi >= 24 && midi <= 108)
                return true;
        }
    }

    return false;
}

juce::String InstrumentCatalog::normalizePathKey(const juce::String& pathStr)
{
    juce::String norm = pathStr.trim().replaceCharacter('\\', '/');
    while (norm.endsWithChar('/') && norm.length() > 1)
        norm = norm.dropLastCharacters(1);
    return norm.toLowerCase();
}

juce::String InstrumentCatalog::toForwardSlashPath(const juce::File& file)
{
    return file.getFullPathName().replaceCharacter('\\', '/');
}

juce::String InstrumentCatalog::sanitizeSlug(const juce::String& text)
{
    return text.toLowerCase()
        .replaceCharacter(' ', '_')
        .replaceCharacter('-', '_')
        .replaceCharacter('/', '_')
        .retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_");
}

juce::String InstrumentCatalog::makeStableItemId(const juce::String& sourceType,
                                                 const juce::String& packName,
                                                 const juce::String& relativePath)
{
    const juce::String packSlug = sanitizeSlug(packName).substring(0, 24);
    const juce::String relNorm = relativePath.replaceCharacter('\\', '/').toLowerCase();
    const juce::String hash = fnv1aHex8(sourceType + ":" + packSlug + ":" + relNorm);

    juce::String leaf = relNorm.containsChar('/')
        ? relNorm.fromLastOccurrenceOf("/", false, false)
        : relNorm;
    const int dotPos = leaf.lastIndexOfChar('.');
    if (dotPos > 0)
        leaf = leaf.substring(0, dotPos);
    const juce::String stemSlug = sanitizeSlug(leaf).substring(0, 24);

    juce::String id = sourceType + ":" + packSlug;
    if (stemSlug.isNotEmpty())
        id += ":" + stemSlug;
    id += ":" + hash;
    return id;
}

juce::String InstrumentCatalog::readXpmProgramTypeFast(const juce::File& xpmFile)
{
    juce::FileInputStream stream(xpmFile);
    if (!stream.openedOk())
        return {};

    char buffer[2049] = {};
    const int bytesRead = stream.read(buffer, 2048);
    if (bytesRead <= 0)
        return {};
    buffer[bytesRead] = '\0';

    const juce::String header = juce::String::fromUTF8(buffer, bytesRead);
    const int progPos = header.indexOfIgnoreCase("<Program");
    if (progPos < 0)
        return {};

    const int closePos = header.indexOfChar(progPos, '>');
    if (closePos < 0)
        return {};

    const juce::String tag = header.substring(progPos, closePos + 1);
    const int typePos = tag.indexOfIgnoreCase("type=");
    if (typePos < 0)
        return {};

    const int firstQuote = tag.indexOfChar(typePos, '"');
    if (firstQuote < 0)
        return {};
    const int secondQuote = tag.indexOfChar(firstQuote + 1, '"');
    if (secondQuote < 0)
        return {};

    return tag.substring(firstQuote + 1, secondQuote).trim();
}

InstrumentCatalog::DirFingerprint InstrumentCatalog::computeDirectoryFingerprint(const juce::File& rootDir,
                                                                                 int maxDepth)
{
    DirFingerprint fp;
    if (!rootDir.isDirectory())
        return fp;

    auto recordTime = [&](const juce::File& f)
    {
        const juce::int64 ns = f.getLastModificationTime().toMilliseconds() * 1000000LL;
        if (ns > fp.maxMtimeNs)
            fp.maxMtimeNs = ns;
    };

    std::function<void(const juce::File&, int)> scanFp = [&](const juce::File& dir, int depth)
    {
        if (depth > maxDepth || !dir.isDirectory())
            return;

        recordTime(dir);

        auto childFiles = dir.findChildFiles(juce::File::findFiles, false);
        for (const auto& f : childFiles)
        {
            if (f.getFileName().startsWithChar('.'))
                continue;
            ++fp.fileCount;
            recordTime(f);
        }

        if (depth == maxDepth)
            return;

        auto subDirs = dir.findChildFiles(juce::File::findDirectories, false);
        for (const auto& sub : subDirs)
        {
            if (shouldSkipDir(sub.getFileName()))
                continue;
            scanFp(sub, depth + 1);
        }
    };

    scanFp(rootDir, 0);
    return fp;
}

bool InstrumentCatalog::copyDirectoryRecursive(const juce::File& srcDir,
                                               const juce::File& dstDir,
                                               int depth)
{
    if (depth > 16 || !srcDir.isDirectory())
        return false;

    if (!dstDir.exists() && !dstDir.createDirectory())
        return false;

    auto childFiles = srcDir.findChildFiles(juce::File::findFiles, false);
    for (const auto& f : childFiles)
    {
        if (f.getFileName().startsWithChar('.'))
            continue;
        const juce::File targetFile = dstDir.getChildFile(f.getFileName());
        if (!f.copyFileTo(targetFile))
            return false;
    }

    auto subDirs = srcDir.findChildFiles(juce::File::findDirectories, false);
    for (const auto& sub : subDirs)
    {
        if (shouldSkipDir(sub.getFileName()))
            continue;
        if (!copyDirectoryRecursive(sub, dstDir.getChildFile(sub.getFileName()), depth + 1))
            return false;
    }

    return true;
}

} // namespace mmg
