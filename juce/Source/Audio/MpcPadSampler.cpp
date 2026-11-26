/*
  ==============================================================================

    MpcPadSampler.cpp

    Implementation of the 16-pad Akai MPC-style polyphonic sampler engine.

  ==============================================================================
*/

#include "MpcPadSampler.h"
#include <cmath>
#include <limits>
#include <map>

namespace mmg
{

namespace
{
constexpr double kMaxPadSampleSeconds = 20.0;

struct DefaultPadSpec
{
    const char* name;
    int midiNote;
    int keyCode;
};

// Authentic Akai MPC Bank A ergonomic mapping (Pad 1 = bottom-left -> Pad 16 = top-right):
// Row 3 (bottom, A01-A04): Z X C V -> Kick, Snare, Closed Hat, Open Hat
// Row 2 (A05-A08):         A S D F -> Clap, Rim, Snare 2, Pedal Hat
// Row 1 (A09-A12):         Q W E R -> Low Tom, Mid Tom, High Tom, Crash
// Row 0 (top, A13-A16):    1 2 3 4 -> Ride, Tamb, Cowbell, Perc
constexpr DefaultPadSpec kDefaultBankA[MpcPadSampler::numPads] = {
    { "Kick",       36, 'Z' }, // Pad 1  (A01)
    { "Snare",      38, 'X' }, // Pad 2  (A02)
    { "Closed Hat", 42, 'C' }, // Pad 3  (A03)
    { "Open Hat",   46, 'V' }, // Pad 4  (A04)
    { "Clap",       39, 'A' }, // Pad 5  (A05)
    { "Rimshot",    37, 'S' }, // Pad 6  (A06)
    { "Snare 2",    40, 'D' }, // Pad 7  (A07)
    { "Pedal Hat",  44, 'F' }, // Pad 8  (A08)
    { "Low Tom",    43, 'Q' }, // Pad 9  (A09)
    { "Mid Tom",    47, 'W' }, // Pad 10 (A10)
    { "High Tom",   50, 'E' }, // Pad 11 (A11)
    { "Crash",      49, 'R' }, // Pad 12 (A12)
    { "Ride",       51, '1' }, // Pad 13 (A13)
    { "Tambourine", 54, '2' }, // Pad 14 (A14)
    { "Cowbell",    56, '3' }, // Pad 15 (A15)
    { "Perc",       60, '4' }  // Pad 16 (A16)
};

int normalizeKeyCode(int keyCode)
{
    if (keyCode >= 'a' && keyCode <= 'z')
        return keyCode - ('a' - 'A');
    return keyCode;
}

float normalizeXpmPan(float rawPan)
{
    // MPC XPM files store pan in [0.0 .. 1.0] where 0.5 is center.
    // If already negative (e.g. from bipolar config), clamp directly.
    if (rawPan >= 0.0f && rawPan <= 1.0f)
        return juce::jlimit(-1.0f, 1.0f, (rawPan - 0.5f) * 2.0f);
    return juce::jlimit(-1.0f, 1.0f, rawPan);
}

} // namespace

//==============================================================================
MpcPadSampler::MpcPadSampler()
{
    resetAllPadsToDefaults();
}

MpcPadConfig MpcPadSampler::createDefaultPadConfig(int padIndex)
{
    MpcPadConfig cfg;
    const int idx = juce::jlimit(0, numPads - 1, padIndex);
    cfg.padIndex = idx;
    cfg.name = kDefaultBankA[idx].name;
    cfg.midiNote = kDefaultBankA[idx].midiNote;
    cfg.keyCode = kDefaultBankA[idx].keyCode;
    cfg.sourceType = MpcPadSourceType::TrackNote;
    cfg.rootNote = cfg.midiNote;
    cfg.volume = 1.0f;
    cfg.pan = 0.0f;
    cfg.tuneSemitones = 0.0f;
    cfg.muteGroup = 0;
    cfg.sampleStartFrac = 0.0f;
    cfg.sampleEndFrac = 1.0f;
    return cfg;
}

juce::String MpcPadSampler::keyCodeToDisplayName(int keyCode)
{
    const int norm = normalizeKeyCode(keyCode);
    if (norm <= 0)
        return "--";

    if ((norm >= '0' && norm <= '9') || (norm >= 'A' && norm <= 'Z'))
        return juce::String::charToString((juce::juce_wchar)norm);

    if (norm >= 33 && norm <= 126)
        return juce::String::charToString((juce::juce_wchar)norm);

    return "#" + juce::String(norm);
}

int MpcPadSampler::findPadIndexForNumpadScanCode(unsigned int scanCode,
                                                 bool isExtended,
                                                 unsigned int virtualKey)
{
    // Physical 16-key ten-key numpad visual 4x4 alignment (NumLock OFF):
    //   Row 3 (top, A13..A16):    7   /   *   -
    //   Row 2      (A09..A12):    4   8   9   +
    //   Row 1      (A05..A08):    1   5   6   3
    //   Row 0 (bot, A01..A04):    0   2   .  ENT
    //
    // Dedicated navigation keys (Home/Up/PgUp/Left/Right/End/Down/PgDn/Ins/Del)
    // always have isExtended == true on Windows, whereas Numpad 0-9 and '.' have
    // isExtended == false. Conversely, Numpad Enter (0x1C) and Numpad '/' (0x35)
    // have isExtended == true, while Main Enter and Main '/' have isExtended == false.
    if (isExtended)
    {
        if (scanCode == 0x1C && (virtualKey == 0 || virtualKey == 0x0D)) // VK_RETURN (Numpad Enter)
            return 3;  // A04
        if (scanCode == 0x35 && (virtualKey == 0 || virtualKey == 0x6F)) // VK_DIVIDE (Numpad /)
            return 13; // A14
        return -1;
    }

    switch (scanCode)
    {
        case 0x52: return 0;  // Numpad 0  -> A01
        case 0x50: return 1;  // Numpad 2  -> A02
        case 0x53: return 2;  // Numpad .  -> A03
        case 0x4F: return 4;  // Numpad 1  -> A05
        case 0x4C: return 5;  // Numpad 5  -> A06 (VK_CLEAR when NumLock OFF)
        case 0x4D: return 6;  // Numpad 6  -> A07
        case 0x51: return 7;  // Numpad 3  -> A08
        case 0x4B: return 8;  // Numpad 4  -> A09
        case 0x48: return 9;  // Numpad 8  -> A10
        case 0x49: return 10; // Numpad 9  -> A11
        case 0x4E: return 11; // Numpad +  -> A12
        case 0x47: return 12; // Numpad 7  -> A13
        case 0x37:
            // Guard against PrintScreen (VK_SNAPSHOT = 0x2C); Numpad '*' is VK_MULTIPLY (0x6A)
            if (virtualKey != 0 && virtualKey != 0x6A)
                return -1;
            return 14;        // Numpad *  -> A15
        case 0x4A: return 15; // Numpad -  -> A16
        default:   return -1;
    }
}

juce::String MpcPadSampler::getNumpadKeyBadgeForPad(int padIndex)
{
    static constexpr const char* kBadges[numPads] = {
        "0",   "2",  ".",  "ENT", // A01..A04
        "1",   "5",  "6",  "3",   // A05..A08
        "4",   "8",  "9",  "+",   // A09..A12
        "7",   "/",  "*",  "-"    // A13..A16
    };
    if (padIndex < 0 || padIndex >= numPads)
        return "--";
    return kBadges[padIndex];
}

void MpcPadSampler::resetAllPadsToDefaults()
{
    const juce::ScopedLock sl(samplerLock);
    for (int i = 0; i < numPads; ++i)
    {
        pads[(size_t)i].config = createDefaultPadConfig(i);
        pads[(size_t)i].sample.reset();
    }
    for (auto& v : voices)
    {
        v.active = false;
        v.sample.reset();
    }
}

void MpcPadSampler::clearPadToTrackNote(int padIndex)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;

    const juce::ScopedLock sl(samplerLock);
    auto& slot = pads[(size_t)padIndex];
    const auto def = createDefaultPadConfig(padIndex);
    slot.config.sourceType = MpcPadSourceType::TrackNote;
    slot.config.samplePath.clear();
    slot.config.instrumentId.clear();
    slot.config.name = def.name;
    slot.config.rootNote = slot.config.midiNote;
    slot.config.volume = 1.0f;
    slot.config.pan = 0.0f;
    slot.config.tuneSemitones = 0.0f;
    slot.sample.reset();

    for (auto& v : voices)
    {
        if (v.active && v.padIndex == padIndex)
            v.releasing = true;
    }
}

void MpcPadSampler::clearAllCustomSamples()
{
    const juce::ScopedLock sl(samplerLock);
    for (int i = 0; i < numPads; ++i)
    {
        auto& slot = pads[(size_t)i];
        const auto def = createDefaultPadConfig(i);
        slot.config.sourceType = MpcPadSourceType::TrackNote;
        slot.config.samplePath.clear();
        slot.config.instrumentId.clear();
        slot.config.name = def.name;
        slot.config.rootNote = slot.config.midiNote;
        slot.config.volume = 1.0f;
        slot.config.pan = 0.0f;
        slot.config.tuneSemitones = 0.0f;
        slot.sample.reset();
    }
    for (auto& v : voices)
    {
        v.active = false;
        v.sample.reset();
    }
}

//==============================================================================
void MpcPadSampler::prepareToPlay(double sampleRate, int /*samplesPerBlock*/)
{
    const juce::ScopedLock sl(samplerLock);
    currentSampleRate = (sampleRate > 0.0) ? sampleRate : 44100.0;
}

void MpcPadSampler::releaseResources()
{
    allNotesOff();
}

void MpcPadSampler::allNotesOff()
{
    const juce::ScopedLock sl(samplerLock);
    for (auto& v : voices)
    {
        v.active = false;
        v.sample.reset();
    }
}

//==============================================================================
MpcPadConfig MpcPadSampler::getPadConfig(int padIndex) const
{
    if (padIndex < 0 || padIndex >= numPads)
        return createDefaultPadConfig(0);

    const juce::ScopedLock sl(samplerLock);
    return pads[(size_t)padIndex].config;
}

void MpcPadSampler::setPadConfig(int padIndex, const MpcPadConfig& config)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;

    const juce::ScopedLock sl(samplerLock);
    auto sanitized = config;
    sanitized.padIndex = padIndex;
    sanitized.midiNote = juce::jlimit(0, 127, sanitized.midiNote);
    sanitized.rootNote = juce::jlimit(0, 127, sanitized.rootNote);
    sanitized.keyCode = normalizeKeyCode(sanitized.keyCode);
    sanitized.volume = juce::jlimit(0.0f, 1.5f, sanitized.volume);
    sanitized.pan = juce::jlimit(-1.0f, 1.0f, sanitized.pan);
    sanitized.tuneSemitones = juce::jlimit(-12.0f, 12.0f, sanitized.tuneSemitones);
    sanitized.sampleStartFrac = juce::jlimit(0.0f, 0.99f, sanitized.sampleStartFrac);
    sanitized.sampleEndFrac = juce::jlimit(sanitized.sampleStartFrac + 0.01f, 1.0f, sanitized.sampleEndFrac);

    if (sanitized.keyCode != 0)
    {
        for (int i = 0; i < numPads; ++i)
        {
            if (i != padIndex && normalizeKeyCode(pads[(size_t)i].config.keyCode) == sanitized.keyCode)
                pads[(size_t)i].config.keyCode = 0;
        }
    }

    pads[(size_t)padIndex].config = sanitized;
    if (sanitized.sourceType == MpcPadSourceType::TrackNote)
        pads[(size_t)padIndex].sample.reset();
}

void MpcPadSampler::setPadName(int padIndex, const juce::String& name)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.name = name;
}

void MpcPadSampler::setPadMidiNote(int padIndex, int midiNote)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    auto& cfg = pads[(size_t)padIndex].config;
    const int clamped = juce::jlimit(0, 127, midiNote);
    if (cfg.sourceType == MpcPadSourceType::SampleFile && cfg.rootNote == cfg.midiNote)
        cfg.rootNote = clamped;
    cfg.midiNote = clamped;
}

void MpcPadSampler::setPadRootNote(int padIndex, int rootNote)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.rootNote = juce::jlimit(0, 127, rootNote);
}

void MpcPadSampler::setPadMuteGroup(int padIndex, int muteGroup)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.muteGroup = juce::jmax(0, muteGroup);
}

void MpcPadSampler::setPadKeyCode(int padIndex, int keyCode)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;

    const int norm = normalizeKeyCode(keyCode);
    const juce::ScopedLock sl(samplerLock);
    if (norm != 0)
    {
        for (int i = 0; i < numPads; ++i)
        {
            if (i != padIndex && normalizeKeyCode(pads[(size_t)i].config.keyCode) == norm)
                pads[(size_t)i].config.keyCode = 0;
        }
    }
    pads[(size_t)padIndex].config.keyCode = norm;
}

void MpcPadSampler::setPadVolume(int padIndex, float volume)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.volume = juce::jlimit(0.0f, 1.5f, volume);
}

void MpcPadSampler::setPadPan(int padIndex, float pan)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.pan = juce::jlimit(-1.0f, 1.0f, pan);
}

void MpcPadSampler::setPadTuneSemitones(int padIndex, float semitones)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.tuneSemitones = juce::jlimit(-12.0f, 12.0f, semitones);
}

bool MpcPadSampler::hasCustomSample(int padIndex) const
{
    if (padIndex < 0 || padIndex >= numPads)
        return false;
    const juce::ScopedLock sl(samplerLock);
    return pads[(size_t)padIndex].sample != nullptr
        && pads[(size_t)padIndex].sample->lengthInSamples > 0;
}

bool MpcPadSampler::hasAnyCustomSamples() const
{
    const juce::ScopedLock sl(samplerLock);
    for (const auto& slot : pads)
    {
        if (slot.sample != nullptr && slot.sample->lengthInSamples > 0)
            return true;
    }
    return false;
}

int MpcPadSampler::findPadIndexForMidiNote(int midiNote) const
{
    const juce::ScopedLock sl(samplerLock);
    for (int i = 0; i < numPads; ++i)
    {
        if (pads[(size_t)i].config.midiNote == midiNote)
            return i;
    }
    return -1;
}

int MpcPadSampler::findPadIndexForKeyCode(int keyCode) const
{
    const int norm = normalizeKeyCode(keyCode);
    if (norm <= 0)
        return -1;

    const juce::ScopedLock sl(samplerLock);
    for (int i = 0; i < numPads; ++i)
    {
        if (normalizeKeyCode(pads[(size_t)i].config.keyCode) == norm)
            return i;
    }
    return -1;
}

//==============================================================================
std::shared_ptr<const MpcPadSampleData> MpcPadSampler::decodeSampleFile(const juce::File& file,
                                                                        juce::AudioFormatManager& formatManager)
{
    if (!file.existsAsFile())
        return nullptr;

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
        return nullptr;

    const int numChannels = juce::jlimit(1, 2, (int)reader->numChannels);
    const int maxSamples = (int)std::round(kMaxPadSampleSeconds * reader->sampleRate);
    const int numSamples = (int)juce::jmin<juce::int64>(reader->lengthInSamples, (juce::int64)maxSamples);
    if (numSamples <= 0)
        return nullptr;

    auto data = std::make_shared<MpcPadSampleData>();
    data->sampleRate = reader->sampleRate;
    data->lengthInSamples = numSamples;
    data->sampleName = file.getFileNameWithoutExtension();
    data->sourceFile = file;
    data->buffer.setSize(numChannels, numSamples + 4, false, true, false);

    if (!reader->read(&data->buffer, 0, numSamples, 0, true, numChannels > 1))
        return nullptr;

    return data;
}

bool MpcPadSampler::loadSampleForPad(int padIndex,
                                     const juce::File& audioFile,
                                     juce::AudioFormatManager& formatManager,
                                     const juce::String& customName,
                                     int customRootNote)
{
    if (padIndex < 0 || padIndex >= numPads)
        return false;

    auto decoded = decodeSampleFile(audioFile, formatManager);
    if (!decoded)
        return false;

    const juce::ScopedLock sl(samplerLock);
    auto& slot = pads[(size_t)padIndex];
    slot.sample = std::move(decoded);
    slot.config.sourceType = MpcPadSourceType::SampleFile;
    slot.config.samplePath = audioFile.getFullPathName();
    slot.config.instrumentId.clear();
    slot.config.name = customName.isNotEmpty() ? customName : audioFile.getFileNameWithoutExtension();
    slot.config.rootNote = (customRootNote >= 0 && customRootNote <= 127)
        ? customRootNote
        : slot.config.midiNote;
    slot.config.sampleStartFrac = 0.0f;
    slot.config.sampleEndFrac = 1.0f;
    return true;
}

bool MpcPadSampler::loadInstrumentForPad(int padIndex,
                                         const juce::String& instrumentId,
                                         const ExpansionInstrumentLoader& loader,
                                         juce::AudioFormatManager& formatManager)
{
    if (padIndex < 0 || padIndex >= numPads)
        return false;

    const auto* def = loader.getInstrument(instrumentId);
    if (def == nullptr || def->zones.empty())
        return false;

    int targetNote = 60;
    {
        const juce::ScopedLock sl(samplerLock);
        targetNote = pads[(size_t)padIndex].config.midiNote;
    }

    // Pick best matching zone for this pad's MIDI note (or nearest zone)
    const SampleZone* bestZone = nullptr;
    int bestDistance = std::numeric_limits<int>::max();
    for (const auto& zone : def->zones)
    {
        if (!zone.sampleFile.existsAsFile())
            continue;
        if (targetNote >= zone.lowNote && targetNote <= zone.highNote)
        {
            const int dist = std::abs(targetNote - zone.rootNote);
            if (dist < bestDistance)
            {
                bestDistance = dist;
                bestZone = &zone;
            }
        }
    }

    if (bestZone == nullptr)
    {
        for (const auto& zone : def->zones)
        {
            if (!zone.sampleFile.existsAsFile())
                continue;
            const int dist = std::abs(targetNote - zone.rootNote);
            if (dist < bestDistance)
            {
                bestDistance = dist;
                bestZone = &zone;
            }
        }
    }

    if (bestZone == nullptr)
        return false;

    auto decoded = decodeSampleFile(bestZone->sampleFile, formatManager);
    if (!decoded)
        return false;

    const juce::ScopedLock sl(samplerLock);
    auto& slot = pads[(size_t)padIndex];
    slot.sample = std::move(decoded);
    slot.config.sourceType = MpcPadSourceType::Instrument;
    slot.config.instrumentId = instrumentId;
    slot.config.samplePath = bestZone->sampleFile.getFullPathName();
    slot.config.name = def->name;
    slot.config.rootNote = def->isChromatic
        ? juce::jlimit(0, 127, bestZone->rootNote)
        : slot.config.midiNote;
    slot.config.sampleStartFrac = 0.0f;
    slot.config.sampleEndFrac = 1.0f;
    return true;
}

//==============================================================================
juce::File MpcPadSampler::resolveXpmSampleFile(const juce::File& xpmFile,
                                               const juce::String& rawPathOrName)
{
    const auto trimmed = rawPathOrName.trim();
    if (trimmed.isEmpty())
        return {};

    // Absolute path check
    if (juce::File::isAbsolutePath(trimmed))
    {
        juce::File absFile(trimmed);
        if (absFile.existsAsFile())
            return absFile;
    }

    const auto xpmDir = xpmFile.getParentDirectory();
    const auto parentDir = xpmDir.getParentDirectory();
    const auto normalized = trimmed.replaceCharacter('\\', '/');

    auto tryCandidate = [](const juce::File& candidate) -> juce::File
    {
        if (candidate.existsAsFile())
            return candidate;
        if (!candidate.hasFileExtension(".wav;.WAV;.aif;.aiff;.flac;.ogg;.mp3"))
        {
            static const char* const exts[] = { ".wav", ".WAV", ".aif", ".aiff", ".flac" };
            for (const char* ext : exts)
            {
                auto withExt = candidate.getSiblingFile(candidate.getFileName() + ext);
                if (withExt.existsAsFile())
                    return withExt;
            }
        }
        return {};
    };

    // 1. Handle "[ProjectData]/Samples/..." relative to xpmDir or parentDir
    if (normalized.startsWithIgnoreCase("[ProjectData]/"))
    {
        const auto afterTag = normalized.fromFirstOccurrenceOf("/", false, false);
        if (auto f = tryCandidate(xpmDir.getChildFile(afterTag)); f.existsAsFile())
            return f;
        if (auto f = tryCandidate(parentDir.getChildFile(normalized)); f.existsAsFile())
            return f;
    }

    // 2. Relative directly from xpmDir
    if (auto f = tryCandidate(xpmDir.getChildFile(normalized)); f.existsAsFile())
        return f;

    // 3. Relative from xpmDir/Samples/
    const auto leafName = normalized.containsChar('/')
        ? normalized.fromLastOccurrenceOf("/", false, false)
        : normalized;
    if (auto f = tryCandidate(xpmDir.getChildFile("Samples").getChildFile(leafName)); f.existsAsFile())
        return f;

    // 4. Direct sibling by leaf name
    if (auto f = tryCandidate(xpmDir.getChildFile(leafName)); f.existsAsFile())
        return f;

    // 5. Parent directory fallback
    if (auto f = tryCandidate(parentDir.getChildFile(normalized)); f.existsAsFile())
        return f;

    return {};
}

MpcXpmLoadResult MpcPadSampler::loadXpmKit(const juce::File& xpmFile,
                                           juce::AudioFormatManager& formatManager)
{
    MpcXpmLoadResult result;
    if (!xpmFile.existsAsFile())
    {
        result.errorMessage = "XPM file not found";
        return result;
    }

    auto xml = juce::XmlDocument::parse(xpmFile);
    if (xml == nullptr)
    {
        result.errorMessage = "Invalid XML in XPM file";
        return result;
    }

    // Prepare staged pad updates off-lock so audio thread is never blocked during disk reads.
    // Start each pad from clean Bank A defaults while preserving the user's QWERTY key bindings
    // so loading a new kit never leaks stale samples/settings from a previous kit.
    struct StagedPad
    {
        bool populated = false;
        MpcPadConfig config;
        std::shared_ptr<const MpcPadSampleData> sample;
    };
    std::array<StagedPad, numPads> staged;
    {
        const juce::ScopedLock sl(samplerLock);
        for (int i = 0; i < numPads; ++i)
        {
            staged[(size_t)i].config = createDefaultPadConfig(i);
            staged[(size_t)i].config.keyCode = pads[(size_t)i].config.keyCode;
        }
    }

    // -------------------------------------------------------------------------
    // Variant A: Apollo / MPC-Export DrumProgram format:
    //   <MPCVObject Type="DrumProgram"><PadBanks><Bank Name="A"><Pad Number="0">...
    // -------------------------------------------------------------------------
    if (auto* padBanks = xml->getChildByName("PadBanks"))
    {
        result.programType = xml->getStringAttribute("Type", "DrumProgram");
        if (auto* meta = xml->getChildByName("Metadata"))
        {
            if (auto* nameEl = meta->getChildByName("Name"))
                result.programName = nameEl->getAllSubText().trim();
        }
        if (result.programName.isEmpty())
            result.programName = xpmFile.getFileNameWithoutExtension();

        juce::XmlElement* bankA = nullptr;
        for (auto* bank : padBanks->getChildWithTagNameIterator("Bank"))
        {
            if (bank->getStringAttribute("Name").equalsIgnoreCase("A"))
            {
                bankA = bank;
                break;
            }
            if (bankA == nullptr)
                bankA = bank;
        }

        if (bankA != nullptr)
        {
            for (auto* padEl : bankA->getChildWithTagNameIterator("Pad"))
            {
                const int padIdx = padEl->getIntAttribute("Number", -1);
                if (padIdx < 0 || padIdx >= numPads)
                    continue;

                juce::String sampleRef;
                if (auto* layers = padEl->getChildByName("Layers"))
                {
                    for (auto* layer : layers->getChildWithTagNameIterator("Layer"))
                    {
                        if (auto* fp = layer->getChildByName("FilePath"))
                            sampleRef = fp->getAllSubText().trim();
                        if (sampleRef.isEmpty())
                        {
                            if (auto* sn = layer->getChildByName("SampleName"))
                                sampleRef = sn->getAllSubText().trim();
                        }
                        if (sampleRef.isNotEmpty())
                            break;
                    }
                }

                auto& dst = staged[(size_t)padIdx];
                if (auto* nameEl = padEl->getChildByName("Name"))
                {
                    const auto n = nameEl->getAllSubText().trim();
                    if (n.isNotEmpty())
                        dst.config.name = n;
                }
                if (auto* noteEl = padEl->getChildByName("MidiNote"))
                    dst.config.midiNote = juce::jlimit(0, 127, noteEl->getAllSubText().getIntValue());
                if (auto* volEl = padEl->getChildByName("Volume"))
                    dst.config.volume = juce::jlimit(0.0f, 1.5f, (float)volEl->getAllSubText().getDoubleValue());
                if (auto* panEl = padEl->getChildByName("Pan"))
                    dst.config.pan = normalizeXpmPan((float)panEl->getAllSubText().getDoubleValue());
                if (auto* tuneEl = padEl->getChildByName("Tune"))
                    dst.config.tuneSemitones = juce::jlimit(-12.0f, 12.0f, (float)tuneEl->getAllSubText().getDoubleValue());
                if (auto* mgEl = padEl->getChildByName("MuteGroup"))
                    dst.config.muteGroup = juce::jmax(0, mgEl->getAllSubText().getIntValue());

                dst.config.rootNote = dst.config.midiNote;

                if (sampleRef.isNotEmpty())
                {
                    auto sampleFile = resolveXpmSampleFile(xpmFile, sampleRef);
                    auto decoded = decodeSampleFile(sampleFile, formatManager);
                    if (decoded != nullptr)
                    {
                        dst.sample = std::move(decoded);
                        dst.config.sourceType = MpcPadSourceType::SampleFile;
                        dst.config.samplePath = sampleFile.getFullPathName();
                        dst.config.instrumentId.clear();
                        if (dst.config.name.isEmpty())
                            dst.config.name = sampleFile.getFileNameWithoutExtension();
                        dst.populated = true;
                        result.padsLoaded++;
                    }
                    else
                    {
                        result.missingSamples++;
                    }
                }
            }
        }
    }
    else
    {
        // ---------------------------------------------------------------------
        // Variant B: Akai MPC 2.x Expansion Program format:
        //   <MPCVObject><Program type="Drum|Keygroup">
        //     <ProgramName>...</ProgramName>
        //     <PadNoteMap><PadNote number="1"><Note>36</Note></PadNote>...</PadNoteMap>
        //     <Instruments><Instrument number="1"><Layers><Layer>...</Layer></Layers></Instrument>...
        // ---------------------------------------------------------------------
        auto* program = xml->getChildByName("Program");
        if (program == nullptr)
        {
            if (auto* mpcv = xml->getChildByName("MPCVObject"))
                program = mpcv->getChildByName("Program");
        }
        if (program == nullptr)
        {
            result.errorMessage = "No Program or PadBanks element found in XPM file";
            return result;
        }

        result.programType = program->getStringAttribute("type", "Drum");
        if (auto* nameEl = program->getChildByName("ProgramName"))
            result.programName = nameEl->getAllSubText().trim();
        if (result.programName.isEmpty())
            result.programName = xpmFile.getFileNameWithoutExtension();

        // Parse optional PadNoteMap (1-based pad number -> MIDI note)
        std::map<int, int> padNoteMap;
        if (auto* pnm = program->getChildByName("PadNoteMap"))
        {
            for (auto* pn : pnm->getChildWithTagNameIterator("PadNote"))
            {
                const int padNum1 = pn->getIntAttribute("number", 0);
                if (auto* noteEl = pn->getChildByName("Note"))
                {
                    if (padNum1 >= 1 && padNum1 <= numPads)
                        padNoteMap[padNum1 - 1] = juce::jlimit(0, 127, noteEl->getAllSubText().getIntValue());
                }
            }
        }

        auto* instruments = program->getChildByName("Instruments");
        if (instruments == nullptr)
        {
            result.errorMessage = "No Instruments element found in XPM program";
            return result;
        }

        const bool isKeygroup = result.programType.equalsIgnoreCase("Keygroup");

        if (isKeygroup)
        {
            // Collect zones and populate Bank A pads chromatically (C2..D#3 or pad's MIDI note)
            struct ParsedZone
            {
                int lowNote = 0;
                int highNote = 127;
                int rootNote = 60;
                float volume = 1.0f;
                float pan = 0.0f;
                juce::File sampleFile;
                juce::String sampleName;
            };
            std::vector<ParsedZone> zones;

            for (auto* inst : instruments->getChildWithTagNameIterator("Instrument"))
            {
                int lowNote = 0;
                int highNote = 127;
                if (auto* ln = inst->getChildByName("LowNote"))
                    lowNote = juce::jlimit(0, 127, ln->getAllSubText().getIntValue());
                if (auto* hn = inst->getChildByName("HighNote"))
                    highNote = juce::jlimit(0, 127, hn->getAllSubText().getIntValue());

                auto* layers = inst->getChildByName("Layers");
                if (layers == nullptr)
                    continue;

                for (auto* layer : layers->getChildWithTagNameIterator("Layer"))
                {
                    if (auto* act = layer->getChildByName("Active"))
                    {
                        if (act->getAllSubText().equalsIgnoreCase("false"))
                            continue;
                    }

                    juce::String sampleRef;
                    if (auto* sf = layer->getChildByName("SampleFile"))
                        sampleRef = sf->getAllSubText().trim();
                    if (sampleRef.isEmpty())
                    {
                        if (auto* sn = layer->getChildByName("SampleName"))
                            sampleRef = sn->getAllSubText().trim();
                    }
                    if (sampleRef.isEmpty())
                        continue;

                    auto resolved = resolveXpmSampleFile(xpmFile, sampleRef);
                    if (!resolved.existsAsFile())
                    {
                        result.missingSamples++;
                        continue;
                    }

                    ParsedZone z;
                    z.lowNote = lowNote;
                    z.highNote = highNote;
                    z.sampleFile = resolved;
                    z.sampleName = resolved.getFileNameWithoutExtension();
                    if (auto* rn = layer->getChildByName("RootNote"))
                    {
                        const int xpmRoot = rn->getAllSubText().getIntValue();
                        z.rootNote = juce::jlimit(0, 127, xpmRoot > 0 ? xpmRoot - 1 : 60);
                    }
                    if (auto* vol = layer->getChildByName("Volume"))
                        z.volume = juce::jlimit(0.0f, 1.5f, (float)vol->getAllSubText().getDoubleValue());
                    if (auto* pan = layer->getChildByName("Pan"))
                        z.pan = normalizeXpmPan((float)pan->getAllSubText().getDoubleValue());
                    zones.push_back(std::move(z));
                    break; // Use primary active velocity layer per keygroup zone
                }
            }

            // Cache decoded buffers by file path so shared keygroup zones decode once
            std::map<juce::String, std::shared_ptr<const MpcPadSampleData>> decodedCache;
            for (int padIdx = 0; padIdx < numPads && !zones.empty(); ++padIdx)
            {
                const int targetNote = 48 + padIdx; // C3..D#4 chromatic bank
                const ParsedZone* best = nullptr;
                int bestDist = std::numeric_limits<int>::max();
                for (const auto& z : zones)
                {
                    if (targetNote >= z.lowNote && targetNote <= z.highNote)
                    {
                        const int dist = std::abs(targetNote - z.rootNote);
                        if (dist < bestDist)
                        {
                            bestDist = dist;
                            best = &z;
                        }
                    }
                }
                if (best == nullptr)
                {
                    for (const auto& z : zones)
                    {
                        const int dist = std::abs(targetNote - z.rootNote);
                        if (dist < bestDist)
                        {
                            bestDist = dist;
                            best = &z;
                        }
                    }
                }
                if (best == nullptr)
                    continue;

                const auto key = best->sampleFile.getFullPathName();
                auto it = decodedCache.find(key);
                if (it == decodedCache.end())
                    it = decodedCache.emplace(key, decodeSampleFile(best->sampleFile, formatManager)).first;

                if (it->second != nullptr)
                {
                    auto& dst = staged[(size_t)padIdx];
                    dst.sample = it->second;
                    dst.config.sourceType = MpcPadSourceType::SampleFile;
                    dst.config.samplePath = key;
                    dst.config.instrumentId.clear();
                    dst.config.midiNote = targetNote;
                    dst.config.rootNote = best->rootNote;
                    dst.config.name = result.programName + " " + juce::MidiMessage::getMidiNoteName(targetNote, true, true, 3);
                    dst.config.volume = best->volume;
                    dst.config.pan = best->pan;
                    dst.config.tuneSemitones = 0.0f;
                    dst.populated = true;
                    result.padsLoaded++;
                }
            }
        }
        else
        {
            // Drum program: map Instrument elements to Bank A pads (0..15)
            // Build reverse lookup (MIDI note -> pad index) from PadNoteMap so Akai MPC 2.x
            // 128-instrument drum programs land on the exact mapped pads.
            std::map<int, int> noteToPad;
            for (const auto& [padIdxMapped, mappedNote] : padNoteMap)
            {
                if (padIdxMapped >= 0 && padIdxMapped < numPads)
                    noteToPad.emplace(mappedNote, padIdxMapped);
            }

            int fallbackPadIdx = 0;
            for (auto* inst : instruments->getChildWithTagNameIterator("Instrument"))
            {
                auto* layers = inst->getChildByName("Layers");
                if (layers == nullptr)
                    continue;

                juce::String sampleRef;
                float vol = 1.0f;
                float pan = 0.0f;
                float tune = 0.0f;
                for (auto* layer : layers->getChildWithTagNameIterator("Layer"))
                {
                    if (auto* act = layer->getChildByName("Active"))
                    {
                        if (act->getAllSubText().equalsIgnoreCase("false"))
                            continue;
                    }
                    if (auto* sf = layer->getChildByName("SampleFile"))
                        sampleRef = sf->getAllSubText().trim();
                    if (sampleRef.isEmpty())
                    {
                        if (auto* sn = layer->getChildByName("SampleName"))
                            sampleRef = sn->getAllSubText().trim();
                    }
                    if (sampleRef.isNotEmpty())
                    {
                        if (auto* volEl = layer->getChildByName("Volume"))
                            vol = juce::jlimit(0.0f, 1.5f, (float)volEl->getAllSubText().getDoubleValue());
                        if (auto* panEl = layer->getChildByName("Pan"))
                            pan = normalizeXpmPan((float)panEl->getAllSubText().getDoubleValue());
                        if (auto* tuneEl = layer->getChildByName("TuneCoarse"))
                            tune = juce::jlimit(-12.0f, 12.0f, (float)tuneEl->getAllSubText().getDoubleValue());
                        break;
                    }
                }

                if (sampleRef.isEmpty())
                    continue;

                // Resolve pad index:
                // 1) Reverse lookup via PadNoteMap (explicit LowNote==HighNote, or MPC 2.x 1-based MIDI note = instNum - 1)
                // 2) Direct 1..16 Instrument number when PadNoteMap is absent or has no match
                // 3) Sequential fallback
                int padIdx = -1;
                const int instNum = inst->getIntAttribute("number", -1);

                if (!noteToPad.empty())
                {
                    auto tryMatchNote = [&](int candidateMidiNote) -> bool
                    {
                        auto it = noteToPad.find(candidateMidiNote);
                        if (it != noteToPad.end() && !staged[(size_t)it->second].populated)
                        {
                            padIdx = it->second;
                            return true;
                        }
                        return false;
                    };

                    if (auto* ln = inst->getChildByName("LowNote"))
                    {
                        if (auto* hn = inst->getChildByName("HighNote"))
                        {
                            const int lo = ln->getAllSubText().getIntValue();
                            const int hi = hn->getAllSubText().getIntValue();
                            if (lo == hi)
                                tryMatchNote(lo);
                        }
                    }

                    // In Akai MPC 2.x Drum XPMs, <Instrument number="1..128"> corresponds to MIDI note (number - 1)
                    if (padIdx < 0 && instNum >= 1 && instNum <= 128)
                        tryMatchNote(instNum - 1);

                    // Fallback for 0-based or direct-MIDI-note exporters
                    if (padIdx < 0 && instNum >= 0 && instNum <= 127)
                        tryMatchNote(instNum);
                }

                if (padIdx < 0 && instNum >= 1 && instNum <= numPads && !staged[(size_t)(instNum - 1)].populated)
                {
                    padIdx = instNum - 1;
                }
                else if (padIdx < 0)
                {
                    while (fallbackPadIdx < numPads && staged[(size_t)fallbackPadIdx].populated)
                        fallbackPadIdx++;
                    if (fallbackPadIdx < numPads)
                        padIdx = fallbackPadIdx++;
                }

                if (padIdx < 0 || padIdx >= numPads)
                    continue;

                auto sampleFile = resolveXpmSampleFile(xpmFile, sampleRef);
                auto decoded = decodeSampleFile(sampleFile, formatManager);
                if (decoded == nullptr)
                {
                    result.missingSamples++;
                    continue;
                }

                auto& dst = staged[(size_t)padIdx];
                dst.sample = std::move(decoded);
                dst.config.sourceType = MpcPadSourceType::SampleFile;
                dst.config.samplePath = sampleFile.getFullPathName();
                dst.config.instrumentId.clear();
                dst.config.name = sampleFile.getFileNameWithoutExtension();
                if (auto it = padNoteMap.find(padIdx); it != padNoteMap.end())
                    dst.config.midiNote = it->second;
                dst.config.rootNote = dst.config.midiNote;
                dst.config.volume = vol;
                dst.config.pan = pan;
                dst.config.tuneSemitones = tune;
                if (auto* mg = inst->getChildByName("MuteGroup"))
                    dst.config.muteGroup = juce::jmax(0, mg->getAllSubText().getIntValue());
                dst.populated = true;
                result.padsLoaded++;
            }
        }
    }

    if (result.padsLoaded <= 0)
    {
        if (result.errorMessage.isEmpty())
            result.errorMessage = result.missingSamples > 0
                ? ("Could not locate " + juce::String(result.missingSamples) + " sample file(s) referenced by XPM")
                : "No playable pad samples found in XPM file";
        return result;
    }

    // Commit staged kit atomically under lock, replacing all 16 pads cleanly so stale
    // samples from any previous kit never leak. Old buffers are released outside the lock.
    std::array<std::shared_ptr<const MpcPadSampleData>, numPads> retiredPadSamples;
    std::array<std::shared_ptr<const MpcPadSampleData>, maxVoices> retiredVoiceSamples;
    {
        const juce::ScopedLock sl(samplerLock);
        for (int i = 0; i < numPads; ++i)
        {
            retiredPadSamples[(size_t)i] = std::move(pads[(size_t)i].sample);
            if (staged[(size_t)i].populated)
            {
                pads[(size_t)i].config = staged[(size_t)i].config;
                pads[(size_t)i].sample = std::move(staged[(size_t)i].sample);
            }
            else
            {
                auto cleanCfg = createDefaultPadConfig(i);
                cleanCfg.keyCode = staged[(size_t)i].config.keyCode;
                pads[(size_t)i].config = cleanCfg;
                pads[(size_t)i].sample.reset();
            }
        }
        for (size_t v = 0; v < voices.size(); ++v)
        {
            voices[v].active = false;
            retiredVoiceSamples[v] = std::move(voices[v].sample);
        }
    }

    result.success = true;
    return result;
}

//==============================================================================
void MpcPadSampler::startVoiceLocked(int padIndex, const PadSlot& slot, float velocity)
{
    if (slot.sample == nullptr || slot.sample->lengthInSamples <= 0)
        return;

    // Pick a free voice, or steal the oldest active voice
    PadVoice* chosen = nullptr;
    int oldestAge = -1;
    for (auto& v : voices)
    {
        if (!v.active)
        {
            chosen = &v;
            break;
        }
        if (v.ageSamples > oldestAge)
        {
            oldestAge = v.ageSamples;
            chosen = &v;
        }
    }

    if (chosen == nullptr)
        return;

    const double playbackSr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const double sourceSr = (slot.sample->sampleRate > 0.0) ? slot.sample->sampleRate : playbackSr;
    const double semitoneOffset = (double)(slot.config.midiNote - slot.config.rootNote)
                                + (double)slot.config.tuneSemitones;
    const double pitchMul = std::pow(2.0, semitoneOffset / 12.0);

    const float clampedVel = juce::jlimit(0.05f, 1.0f, velocity);
    const float velCurve = std::pow(clampedVel, 0.85f);
    constexpr float headroom = 0.78f;
    const float baseGain = velCurve * juce::jlimit(0.0f, 1.5f, slot.config.volume) * headroom;

    const float p = juce::jlimit(-1.0f, 1.0f, slot.config.pan);
    const float angle = (p + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);

    const int totalLen = slot.sample->lengthInSamples;
    const double startPos = juce::jlimit(0.0, (double)juce::jmax(0, totalLen - 2),
                                         (double)slot.config.sampleStartFrac * (double)totalLen);
    const double endPos = juce::jlimit(startPos + 1.0, (double)totalLen,
                                       (double)slot.config.sampleEndFrac * (double)totalLen);

    chosen->active = true;
    chosen->padIndex = padIndex;
    chosen->midiNote = slot.config.midiNote;
    chosen->sample = slot.sample;
    chosen->samplePosition = startPos;
    chosen->endSamplePosition = endPos;
    chosen->pitchRatio = pitchMul * (sourceSr / playbackSr);
    chosen->leftGain = baseGain * std::cos(angle) * 1.41421356f;
    chosen->rightGain = baseGain * std::sin(angle) * 1.41421356f;
    chosen->ageSamples = 0;
    chosen->releasing = false;
    chosen->envGain = 0.0f;
    chosen->attackStep = 1.0f / juce::jmax(1.0f, (float)(0.0015 * playbackSr)); // 1.5 ms anti-click attack
    chosen->releaseStep = 1.0f / juce::jmax(1.0f, (float)(0.020 * playbackSr)); // 20 ms smooth release
}

bool MpcPadSampler::triggerPad(int padIndex, float velocity)
{
    if (padIndex < 0 || padIndex >= numPads)
        return false;

    const juce::ScopedLock sl(samplerLock);
    const auto& slot = pads[(size_t)padIndex];
    if (slot.sample == nullptr || slot.sample->lengthInSamples <= 0)
        return false;

    startVoiceLocked(padIndex, slot, velocity);
    return true;
}

void MpcPadSampler::releasePad(int padIndex)
{
    // Phase 1 plays samples as MPC-style one-shots so drum & sample hits ring out naturally.
    // (Voice release / gated playback & choke groups will expand in Round 2 Part 2.)
    juce::ignoreUnused(padIndex);
}

bool MpcPadSampler::triggerByMidiNote(int midiNote, float velocity)
{
    const juce::ScopedLock sl(samplerLock);
    bool triggered = false;
    for (int i = 0; i < numPads; ++i)
    {
        const auto& slot = pads[(size_t)i];
        if (slot.config.midiNote == midiNote
            && slot.sample != nullptr
            && slot.sample->lengthInSamples > 0)
        {
            startVoiceLocked(i, slot, velocity);
            triggered = true;
        }
    }
    return triggered;
}

void MpcPadSampler::releaseByMidiNote(int midiNote)
{
    juce::ignoreUnused(midiNote);
}

//==============================================================================
void MpcPadSampler::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                    int startSample,
                                    int numSamples)
{
    if (numSamples <= 0 || outputBuffer.getNumChannels() <= 0)
        return;

    const juce::ScopedLock sl(samplerLock);

    float* outL = outputBuffer.getWritePointer(0, startSample);
    float* outR = outputBuffer.getNumChannels() > 1
        ? outputBuffer.getWritePointer(1, startSample)
        : nullptr;

    for (auto& voice : voices)
    {
        if (!voice.active || voice.sample == nullptr)
            continue;

        const auto& sampleBuf = voice.sample->buffer;
        const int maxIdx = voice.sample->lengthInSamples - 1;
        if (maxIdx <= 0)
        {
            voice.active = false;
            continue;
        }

        const float* inL = sampleBuf.getReadPointer(0);
        const float* inR = (sampleBuf.getNumChannels() > 1) ? sampleBuf.getReadPointer(1) : inL;

        for (int i = 0; i < numSamples; ++i)
        {
            const int pos = (int)voice.samplePosition;
            if (pos < 0 || voice.samplePosition >= voice.endSamplePosition || pos >= maxIdx)
            {
                voice.active = false;
                break;
            }

            if (voice.releasing)
            {
                voice.envGain -= voice.releaseStep;
                if (voice.envGain <= 0.0f)
                {
                    voice.active = false;
                    break;
                }
            }
            else if (voice.envGain < 1.0f)
            {
                voice.envGain = juce::jmin(1.0f, voice.envGain + voice.attackStep);
            }

            const float frac = (float)(voice.samplePosition - (double)pos);
            const float invFrac = 1.0f - frac;

            const float l = (inL[pos] * invFrac + inL[pos + 1] * frac) * voice.leftGain * voice.envGain;
            const float r = (inR[pos] * invFrac + inR[pos + 1] * frac) * voice.rightGain * voice.envGain;

            if (outR != nullptr)
            {
                outL[i] += l;
                outR[i] += r;
            }
            else
            {
                outL[i] += (l + r) * 0.5f;
            }

            voice.samplePosition += voice.pitchRatio;
            voice.ageSamples++;
        }
    }
}

} // namespace mmg
