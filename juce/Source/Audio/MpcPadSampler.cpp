/*
  ==============================================================================

    MpcPadSampler.cpp

    Implementation of the 16-pad Akai MPC-style polyphonic sampler engine.

  ==============================================================================
*/

#include "MpcPadSampler.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace mmg
{

namespace
{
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

bool parseXmlBool(const juce::String& raw, bool fallback)
{
    const auto t = raw.trim().toLowerCase();
    if (t == "true" || t == "1" || t == "yes" || t == "on")
        return true;
    if (t == "false" || t == "0" || t == "no" || t == "off")
        return false;
    return fallback;
}

MpcPadPlayMode parseXpmPlayMode(const juce::XmlElement* container, MpcPadPlayMode fallback)
{
    if (container == nullptr)
        return fallback;

    if (auto* tm = container->getChildByName("TriggerMode"))
    {
        const auto txt = tm->getAllSubText().trim().toLowerCase();
        if (txt == "1" || txt == "noteon" || txt == "note on" || txt == "note_on" || txt == "gated")
            return MpcPadPlayMode::NoteOn;
        if (txt == "0" || txt == "oneshot" || txt == "one shot" || txt == "one_shot")
            return MpcPadPlayMode::OneShot;
    }
    if (auto* os = container->getChildByName("OneShot"))
    {
        return parseXmlBool(os->getAllSubText(), true)
            ? MpcPadPlayMode::OneShot
            : MpcPadPlayMode::NoteOn;
    }
    return fallback;
}

MpcPadPolyphonyMode parseXpmPolyphonyMode(const juce::XmlElement* container, MpcPadPolyphonyMode fallback)
{
    if (container == nullptr)
        return fallback;

    if (auto* mono = container->getChildByName("Mono"))
    {
        return parseXmlBool(mono->getAllSubText(), false)
            ? MpcPadPolyphonyMode::Mono
            : MpcPadPolyphonyMode::Poly;
    }
    if (auto* poly = container->getChildByName("Polyphony"))
    {
        const auto txt = poly->getAllSubText().trim().toLowerCase();
        if (txt == "mono" || txt == "1")
            return MpcPadPolyphonyMode::Mono;
        if (txt == "poly" || txt.getIntValue() > 1 || txt == "0")
            return MpcPadPolyphonyMode::Poly;
    }
    return fallback;
}

void parseXpmEnvelopeMs(const juce::XmlElement* container, MpcPadConfig& cfg)
{
    if (container == nullptr)
        return;

    if (auto* el = container->getChildByName("VolumeAttack"))
        cfg.attackMs = juce::jlimit(0.0f, 5000.0f, (float)el->getAllSubText().getDoubleValue());
    else if (auto* el2 = container->getChildByName("AttackMs"))
        cfg.attackMs = juce::jlimit(0.0f, 5000.0f, (float)el2->getAllSubText().getDoubleValue());

    if (auto* el = container->getChildByName("VolumeDecay"))
        cfg.decayMs = juce::jlimit(0.0f, 10000.0f, (float)el->getAllSubText().getDoubleValue());
    else if (auto* el2 = container->getChildByName("DecayMs"))
        cfg.decayMs = juce::jlimit(0.0f, 10000.0f, (float)el2->getAllSubText().getDoubleValue());

    if (auto* el = container->getChildByName("VolumeRelease"))
        cfg.releaseMs = juce::jlimit(2.0f, 5000.0f, (float)el->getAllSubText().getDoubleValue());
    else if (auto* el2 = container->getChildByName("ReleaseMs"))
        cfg.releaseMs = juce::jlimit(2.0f, 5000.0f, (float)el2->getAllSubText().getDoubleValue());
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
    cfg.gainDb = 0.0f;
    cfg.pan = 0.0f;
    cfg.tuneSemitones = 0.0f;
    cfg.muteGroup = 0;
    cfg.muteTargets = { -1, -1, -1, -1 };
    cfg.playMode = MpcPadPlayMode::OneShot;
    cfg.polyphonyMode = MpcPadPolyphonyMode::Poly;
    cfg.padMuted = false;
    cfg.reverse = false;
    cfg.sliceStartSample = 0;
    cfg.sliceEndSample = 0;
    cfg.sampleStartFrac = 0.0f;
    cfg.sampleEndFrac = 1.0f;
    cfg.attackMs = 1.5f;
    cfg.decayMs = 0.0f;
    cfg.releaseMs = 25.0f;
    cfg.filterCutoffHz = 20000.0f;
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

juce::String MpcPadSampler::makeCanonicalSampleCacheKey(const juce::File& file)
{
    if (file == juce::File())
        return {};

    auto target = file.isSymbolicLink() ? file.getLinkedTarget() : file;
    auto path = target.getFullPathName().replaceCharacter('\\', '/');
   #if JUCE_WINDOWS || JUCE_MAC
    path = path.toLowerCase();
   #endif
    return path;
}

void MpcPadSampler::syncSliceBoundsAndFractions(MpcPadConfig& cfg, int totalLen)
{
    if (totalLen <= 0)
    {
        cfg.sliceStartSample = juce::jmax<int64_t>(0, cfg.sliceStartSample);
        cfg.sliceEndSample = juce::jmax<int64_t>(0, cfg.sliceEndSample);
        cfg.sampleStartFrac = juce::jlimit(0.0f, 0.999f, cfg.sampleStartFrac);
        cfg.sampleEndFrac = juce::jlimit(cfg.sampleStartFrac + 0.001f, 1.0f, cfg.sampleEndFrac);
        return;
    }

    const int64_t len64 = static_cast<int64_t>(totalLen);
    if (cfg.sliceEndSample > cfg.sliceStartSample && cfg.sliceEndSample > 0)
    {
        cfg.sliceStartSample = juce::jlimit<int64_t>(0, juce::jmax<int64_t>(0, len64 - 1), cfg.sliceStartSample);
        cfg.sliceEndSample = juce::jlimit<int64_t>(cfg.sliceStartSample + 1, len64, cfg.sliceEndSample);
        cfg.sampleStartFrac = (float)((double)cfg.sliceStartSample / (double)len64);
        cfg.sampleEndFrac = (float)((double)cfg.sliceEndSample / (double)len64);
    }
    else
    {
        cfg.sampleStartFrac = juce::jlimit(0.0f, 0.999f, cfg.sampleStartFrac);
        cfg.sampleEndFrac = juce::jlimit(cfg.sampleStartFrac + 0.001f, 1.0f, cfg.sampleEndFrac);
        cfg.sliceStartSample = juce::jlimit<int64_t>(0, juce::jmax<int64_t>(0, len64 - 1),
                                                     (int64_t)std::llround((double)cfg.sampleStartFrac * (double)len64));
        cfg.sliceEndSample = juce::jlimit<int64_t>(cfg.sliceStartSample + 1, len64,
                                                   (int64_t)std::llround((double)cfg.sampleEndFrac * (double)len64));
    }
}

void MpcPadSampler::resetAllPadsToDefaults()
{
    std::array<std::shared_ptr<const MpcPadSampleData>, numPads> retiredPadSamples;
    std::array<std::shared_ptr<const MpcPadSampleData>, maxVoices> retiredVoiceSamples;
    std::shared_ptr<const MpcPadSampleData> retiredPreview;
    {
        const juce::ScopedLock sl(samplerLock);
        for (int i = 0; i < numPads; ++i)
        {
            pads[(size_t)i].config = createDefaultPadConfig(i);
            retiredPadSamples[(size_t)i] = std::move(pads[(size_t)i].sample);
        }
        for (size_t i = 0; i < voices.size(); ++i)
        {
            voices[i].active = false;
            retiredVoiceSamples[i] = std::move(voices[i].sample);
        }
        chopPreview.active = false;
        retiredPreview = std::move(chopPreview.sample);
        chopPreviewActive.store(false, std::memory_order_relaxed);
        chopPreviewSamplePos.store(0, std::memory_order_relaxed);
        hasActiveVoicesFlag.store(false, std::memory_order_release);
    }
}

void MpcPadSampler::copyPadSlotsFrom(const MpcPadSampler& other)
{
    if (this == &other)
        return;

    // Copy source slots under other's lock first, then swap into destination under this's lock
    // so two sampler locks are never held simultaneously (zero deadlock risk), and retire
    // overwritten sample shared_ptrs strictly outside samplerLock.
    std::array<PadSlot, numPads> copiedSlots;
    {
        const juce::ScopedLock sl(other.samplerLock);
        copiedSlots = other.pads;
    }

    std::array<std::shared_ptr<const MpcPadSampleData>, numPads> retiredPadSamples;
    std::array<std::shared_ptr<const MpcPadSampleData>, maxVoices> retiredVoiceSamples;
    {
        const juce::ScopedLock sl(samplerLock);
        for (size_t i = 0; i < static_cast<size_t>(numPads); ++i)
        {
            retiredPadSamples[i] = std::move(pads[i].sample);
            pads[i].config = std::move(copiedSlots[i].config);
            pads[i].sample = std::move(copiedSlots[i].sample);
        }
        for (size_t v = 0; v < voices.size(); ++v)
        {
            if (!voices[v].active && voices[v].sample != nullptr)
                retiredVoiceSamples[v] = std::move(voices[v].sample);
        }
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
    slot.config.gainDb = 0.0f;
    slot.config.pan = 0.0f;
    slot.config.tuneSemitones = 0.0f;
    slot.config.muteGroup = 0;
    slot.config.muteTargets = { -1, -1, -1, -1 };
    slot.config.playMode = MpcPadPlayMode::OneShot;
    slot.config.polyphonyMode = MpcPadPolyphonyMode::Poly;
    slot.config.padMuted = false;
    slot.config.reverse = false;
    slot.config.sliceStartSample = 0;
    slot.config.sliceEndSample = 0;
    slot.config.sampleStartFrac = 0.0f;
    slot.config.sampleEndFrac = 1.0f;
    slot.config.attackMs = 1.5f;
    slot.config.decayMs = 0.0f;
    slot.config.releaseMs = 25.0f;
    slot.config.filterCutoffHz = 20000.0f;
    slot.sample.reset();

    for (auto& v : voices)
    {
        if (v.active && v.padIndex == padIndex)
            v.choking = true;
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
        slot.config.gainDb = 0.0f;
        slot.config.pan = 0.0f;
        slot.config.tuneSemitones = 0.0f;
        slot.config.muteGroup = 0;
        slot.config.muteTargets = { -1, -1, -1, -1 };
        slot.config.playMode = MpcPadPlayMode::OneShot;
        slot.config.polyphonyMode = MpcPadPolyphonyMode::Poly;
        slot.config.padMuted = false;
        slot.config.reverse = false;
        slot.config.sliceStartSample = 0;
        slot.config.sliceEndSample = 0;
        slot.config.sampleStartFrac = 0.0f;
        slot.config.sampleEndFrac = 1.0f;
        slot.config.attackMs = 1.5f;
        slot.config.decayMs = 0.0f;
        slot.config.releaseMs = 25.0f;
        slot.config.filterCutoffHz = 20000.0f;
        slot.sample.reset();
    }
    for (auto& v : voices)
    {
        v.active = false;
        v.sample.reset();
    }
    hasActiveVoicesFlag.store(false, std::memory_order_release);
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
    chopPreview.active = false;
    chopPreview.sample.reset();
    chopPreviewActive.store(false, std::memory_order_relaxed);
    hasActiveVoicesFlag.store(false, std::memory_order_release);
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
    sanitized.gainDb = std::isfinite(sanitized.gainDb)
        ? juce::jlimit(-24.0f, 24.0f, sanitized.gainDb)
        : 0.0f;
    sanitized.pan = juce::jlimit(-1.0f, 1.0f, sanitized.pan);
    sanitized.tuneSemitones = juce::jlimit(-24.0f, 24.0f, sanitized.tuneSemitones);
    sanitized.muteGroup = juce::jlimit(0, kMaxMuteGroup, sanitized.muteGroup);
    for (auto& t : sanitized.muteTargets)
        t = (t >= 0 && t < numPads) ? t : -1;
    sanitized.attackMs = juce::jlimit(0.0f, 5000.0f, sanitized.attackMs);
    sanitized.decayMs = juce::jlimit(0.0f, 10000.0f, sanitized.decayMs);
    sanitized.releaseMs = juce::jlimit(2.0f, 5000.0f, sanitized.releaseMs);
    sanitized.filterCutoffHz = juce::jlimit(80.0f, 20000.0f, sanitized.filterCutoffHz);

    const int sampleLen = (pads[(size_t)padIndex].sample != nullptr)
        ? pads[(size_t)padIndex].sample->lengthInSamples
        : 0;
    syncSliceBoundsAndFractions(sanitized, sampleLen);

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
    pads[(size_t)padIndex].config.muteGroup = juce::jlimit(0, kMaxMuteGroup, muteGroup);
}

void MpcPadSampler::setPadMuteTargets(int padIndex, const std::array<int, kNumMuteTargets>& targets)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    auto& dst = pads[(size_t)padIndex].config.muteTargets;
    for (int i = 0; i < kNumMuteTargets; ++i)
        dst[(size_t)i] = (targets[(size_t)i] >= 0 && targets[(size_t)i] < numPads) ? targets[(size_t)i] : -1;
}

void MpcPadSampler::setPadMuteTarget(int padIndex, int slotIndex, int targetPadIndex)
{
    if (padIndex < 0 || padIndex >= numPads || slotIndex < 0 || slotIndex >= kNumMuteTargets)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.muteTargets[(size_t)slotIndex] =
        (targetPadIndex >= 0 && targetPadIndex < numPads) ? targetPadIndex : -1;
}

void MpcPadSampler::setPadPlayMode(int padIndex, MpcPadPlayMode mode)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.playMode = mode;
}

void MpcPadSampler::setPadPolyphonyMode(int padIndex, MpcPadPolyphonyMode mode)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.polyphonyMode = mode;
}

void MpcPadSampler::setPadMuted(int padIndex, bool muted)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.padMuted = muted;
    if (muted)
    {
        for (auto& v : voices)
        {
            if (v.active && v.padIndex == padIndex)
                v.choking = true;
        }
    }
}

bool MpcPadSampler::isPadMuted(int padIndex) const
{
    if (padIndex < 0 || padIndex >= numPads)
        return false;
    const juce::ScopedLock sl(samplerLock);
    return pads[(size_t)padIndex].config.padMuted;
}

void MpcPadSampler::setPadReverse(int padIndex, bool reverse)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.reverse = reverse;
}

void MpcPadSampler::setPadSliceBounds(int padIndex, int64_t startSample, int64_t endSample)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    auto& slot = pads[(size_t)padIndex];
    const int len = (slot.sample != nullptr) ? slot.sample->lengthInSamples : 0;
    slot.config.sliceStartSample = juce::jmax<int64_t>(0, startSample);
    if (endSample <= 0)
    {
        if (len > 0)
        {
            slot.config.sliceEndSample = (int64_t)len;
        }
        else
        {
            slot.config.sliceEndSample = 0;
            slot.config.sampleStartFrac = 0.0f;
            slot.config.sampleEndFrac = 1.0f;
        }
    }
    else
    {
        slot.config.sliceEndSample = endSample;
    }

    if (len > 0)
        syncSliceBoundsAndFractions(slot.config, len);
}

void MpcPadSampler::setPadSliceFractions(int padIndex, float startFrac, float endFrac)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    auto& slot = pads[(size_t)padIndex];
    slot.config.sampleStartFrac = juce::jlimit(0.0f, 0.999f, startFrac);
    slot.config.sampleEndFrac = juce::jlimit(slot.config.sampleStartFrac + 0.001f, 1.0f, endFrac);
    slot.config.sliceStartSample = 0;
    slot.config.sliceEndSample = 0;
    const int len = (slot.sample != nullptr) ? slot.sample->lengthInSamples : 0;
    if (len > 0)
        syncSliceBoundsAndFractions(slot.config, len);
}

void MpcPadSampler::setPadEnvelope(int padIndex, float attackMs, float decayMs, float releaseMs)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    auto& cfg = pads[(size_t)padIndex].config;
    cfg.attackMs = juce::jlimit(0.0f, 5000.0f, attackMs);
    cfg.decayMs = juce::jlimit(0.0f, 10000.0f, decayMs);
    cfg.releaseMs = juce::jlimit(2.0f, 5000.0f, releaseMs);
}

void MpcPadSampler::setPadFilterCutoffHz(int padIndex, float cutoffHz)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.filterCutoffHz = juce::jlimit(80.0f, 20000.0f, cutoffHz);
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

void MpcPadSampler::setPadGainDb(int padIndex, float gainDb)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;
    const juce::ScopedLock sl(samplerLock);
    pads[(size_t)padIndex].config.gainDb = std::isfinite(gainDb)
        ? juce::jlimit(-24.0f, 24.0f, gainDb)
        : 0.0f;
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
    pads[(size_t)padIndex].config.tuneSemitones = juce::jlimit(-24.0f, 24.0f, semitones);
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

bool MpcPadSampler::isMidiNoteMuted(int midiNote) const
{
    const juce::ScopedLock sl(samplerLock);
    bool anyMuted = false;
    for (const auto& slot : pads)
    {
        if (slot.config.midiNote != midiNote)
            continue;
        if (!slot.config.padMuted && slot.sample != nullptr && slot.sample->lengthInSamples > 0)
            return false;
        if (slot.config.padMuted)
            anyMuted = true;
    }
    return anyMuted;
}

double MpcPadSampler::getPadSliceDurationSeconds(int padIndex) const
{
    if (padIndex < 0 || padIndex >= numPads)
        return 0.0;

    const juce::ScopedLock sl(samplerLock);
    const auto& slot = pads[(size_t)padIndex];
    if (slot.sample == nullptr || slot.sample->lengthInSamples <= 0 || slot.sample->sampleRate <= 0.0)
        return 0.0;

    const int totalLen = slot.sample->lengthInSamples;
    double startPos = 0.0;
    double endPos = (double)totalLen;
    if (slot.config.sliceEndSample > slot.config.sliceStartSample && slot.config.sliceEndSample > 0)
    {
        startPos = juce::jlimit(0.0, (double)juce::jmax(0, totalLen - 1), (double)slot.config.sliceStartSample);
        endPos = juce::jlimit(startPos + 1.0, (double)totalLen, (double)slot.config.sliceEndSample);
    }
    else
    {
        startPos = juce::jlimit(0.0, (double)juce::jmax(0, totalLen - 1),
                                (double)slot.config.sampleStartFrac * (double)totalLen);
        endPos = juce::jlimit(startPos + 1.0, (double)totalLen,
                              (double)slot.config.sampleEndFrac * (double)totalLen);
    }

    const double semitoneOffset = (double)(slot.config.midiNote - slot.config.rootNote)
                                + (double)slot.config.tuneSemitones;
    const double pitchMul = juce::jmax(1.0e-4, std::pow(2.0, semitoneOffset / 12.0));
    return juce::jmax(0.0, (endPos - startPos) / (slot.sample->sampleRate * pitchMul));
}

double MpcPadSampler::computeHeldRecordedDurationBeats(double heldBeats,
                                                       double minBeats,
                                                       double maxSliceBeats,
                                                       bool isGatedPlayMode) noexcept
{
    const double safeMin = juce::jmax(1.0 / 32.0, minBeats);
    double dur = juce::jmax(0.0, heldBeats);

    if (isGatedPlayMode)
    {
        // Gated / Hold mode: honor exact hold duration down to a crisp 1/32 minimum tap floor
        dur = juce::jmax(1.0 / 32.0, dur);
    }
    else
    {
        // One-Shot mode: quick tap records at least one grid step; holding extends up to slice end
        dur = juce::jmax(safeMin, dur);
    }

    if (maxSliceBeats > 0.0)
    {
        // Cap at the sample slice's natural end so holding past end-of-sample doesn't record dead silence
        const double cap = juce::jmax(1.0 / 32.0, maxSliceBeats);
        dur = juce::jmin(dur, cap);
    }

    return dur;
}

juce::File MpcPadSampler::getDefaultUserKitsDirectory()
{
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Apollo")
        .getChildFile("UserKits");
}

std::vector<juce::File> MpcPadSampler::scanSavedUserKits(const juce::File& kitsDir)
{
    std::vector<juce::File> results;
    const juce::File dir = (kitsDir != juce::File()) ? kitsDir : getDefaultUserKitsDirectory();
    if (!dir.isDirectory())
        return results;

    juce::Array<juce::File> found;
    dir.findChildFiles(found, juce::File::findFiles, true, "*.xpm");
    results.reserve((size_t)found.size());
    for (const auto& f : found)
    {
        if (f.existsAsFile())
            results.push_back(f);
    }

    std::sort(results.begin(), results.end(),
              [](const juce::File& a, const juce::File& b) {
                  return a.getFileNameWithoutExtension().compareIgnoreCase(b.getFileNameWithoutExtension()) < 0;
              });
    return results;
}

std::shared_ptr<const MpcPadSampleData> MpcPadSampler::getPadSampleData(int padIndex) const
{
    if (padIndex < 0 || padIndex >= numPads)
        return nullptr;
    const juce::ScopedLock sl(samplerLock);
    return pads[(size_t)padIndex].sample;
}

int MpcPadSampler::getActiveVoiceCount() const
{
    const juce::ScopedLock sl(samplerLock);
    int count = 0;
    for (const auto& v : voices)
    {
        if (v.active)
            ++count;
    }
    return count;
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
                                                                        juce::AudioFormatManager& formatManager,
                                                                        double maxSeconds)
{
    if (!file.existsAsFile())
        return nullptr;

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
        return nullptr;

    const int numChannels = juce::jlimit(1, 2, (int)reader->numChannels);
    const double cappedSeconds = juce::jlimit(1.0, kMaxChopSourceSeconds, maxSeconds > 0.0 ? maxSeconds : kMaxChopSourceSeconds);
    const juce::int64 maxSamples = (juce::int64)std::llround(cappedSeconds * reader->sampleRate);
    const int numSamples = (int)juce::jmin<juce::int64>(reader->lengthInSamples, maxSamples);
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

std::shared_ptr<MpcPadSampleData> MpcPadSampler::wrapSharedAudioBuffer(
    std::shared_ptr<const juce::AudioBuffer<float>> buf,
    double sampleRate,
    const juce::String& sampleName,
    const juce::File& sourceFile)
{
    if (buf == nullptr || buf->getNumChannels() <= 0 || buf->getNumSamples() <= 0)
        return nullptr;

    const double sr = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : 44100.0;
    const int64_t maxSamples = static_cast<int64_t>(std::llround(kMaxChopSourceSeconds * sr));
    const int cappedLen = static_cast<int>(juce::jmin<int64_t>(
        static_cast<int64_t>(buf->getNumSamples()), maxSamples));
    if (cappedLen <= 0)
        return nullptr;

    auto data = std::make_shared<MpcPadSampleData>();
    data->sharedBuffer = std::move(buf);
    data->sampleRate = sr;
    data->lengthInSamples = cappedLen;
    data->sampleName = sampleName.isNotEmpty()
        ? sampleName
        : sourceFile.getFileNameWithoutExtension();
    data->sourceFile = sourceFile;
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

    auto decoded = decodeSampleFile(audioFile, formatManager, kMaxChopSourceSeconds);
    if (!decoded)
        return false;

    return loadSharedSampleForPad(padIndex, std::move(decoded), 0, 0, customName, customRootNote);
}

bool MpcPadSampler::loadSharedSampleForPad(int padIndex,
                                           std::shared_ptr<const MpcPadSampleData> sharedSample,
                                           int64_t sliceStartSample,
                                           int64_t sliceEndSample,
                                           const juce::String& customName,
                                           int customRootNote)
{
    if (padIndex < 0 || padIndex >= numPads || sharedSample == nullptr || sharedSample->lengthInSamples <= 0)
        return false;

    // Retire overwritten pad sample and inactive voice references outside samplerLock
    std::shared_ptr<const MpcPadSampleData> retiredPadSample;
    std::array<std::shared_ptr<const MpcPadSampleData>, maxVoices> retiredVoiceSamples;
    {
        const juce::ScopedLock sl(samplerLock);
        auto& slot = pads[(size_t)padIndex];
        const int totalLen = sharedSample->lengthInSamples;

        retiredPadSample = std::move(slot.sample);
        slot.sample = std::move(sharedSample);
        slot.config.sourceType = MpcPadSourceType::SampleFile;
        slot.config.samplePath = slot.sample->sourceFile.getFullPathName();
        slot.config.instrumentId.clear();
        slot.config.name = customName.isNotEmpty() ? customName : slot.sample->sampleName;
        slot.config.rootNote = (customRootNote >= 0 && customRootNote <= 127)
            ? customRootNote
            : slot.config.midiNote;

        if (sliceEndSample > sliceStartSample && sliceEndSample > 0)
        {
            slot.config.sliceStartSample = sliceStartSample;
            slot.config.sliceEndSample = sliceEndSample;
        }
        else
        {
            slot.config.sliceStartSample = 0;
            slot.config.sliceEndSample = totalLen;
        }
        syncSliceBoundsAndFractions(slot.config, totalLen);

        for (size_t v = 0; v < voices.size(); ++v)
        {
            if (!voices[v].active && voices[v].sample != nullptr)
                retiredVoiceSamples[v] = std::move(voices[v].sample);
        }
    }
    return true;
}

int MpcPadSampler::applyChopsToPads(std::shared_ptr<const MpcPadSampleData> sharedSample,
                                    const std::vector<MpcChopSlice>& slices,
                                    int startPadIndex,
                                    int muteGroupForChops,
                                    float repitchSemitones,
                                    MpcPadPlayMode playMode)
{
    MpcChopApplyOptions opts;
    opts.startPadIndex = startPadIndex;
    opts.muteGroup = muteGroupForChops;
    opts.repitchSemitones = repitchSemitones;
    opts.playMode = playMode;
    opts.bakedGainDb = 0.0f;
    opts.bakedReverse = false;
    return applyChopsToPads(std::move(sharedSample), slices, opts);
}

int MpcPadSampler::applyChopsToPads(std::shared_ptr<const MpcPadSampleData> sharedSample,
                                    const std::vector<MpcChopSlice>& slices,
                                    const MpcChopApplyOptions& options)
{
    if (sharedSample == nullptr || sharedSample->lengthInSamples <= 0 || slices.empty())
        return 0;

    const int startIdx = juce::jlimit(0, numPads - 1, options.startPadIndex);
    const int clampedMg = juce::jlimit(0, kMaxMuteGroup, options.muteGroup);
    const float clampedTune = std::isfinite(options.repitchSemitones)
        ? juce::jlimit(-24.0f, 24.0f, options.repitchSemitones)
        : 0.0f;
    const float clampedGainDb = std::isfinite(options.bakedGainDb)
        ? juce::jlimit(-24.0f, 24.0f, options.bakedGainDb)
        : 0.0f;
    const int totalLen = sharedSample->lengthInSamples;
    const juce::String baseName = sharedSample->sampleName.isNotEmpty()
        ? sharedSample->sampleName
        : juce::String("Chop");

    // Collect valid slices off-lock so reverse-order mapping works cleanly
    std::array<MpcChopSlice, numPads> validSlices {};
    int validCount = 0;
    for (const auto& s : slices)
    {
        if (s.endSample <= s.startSample)
            continue;
        if (validCount < numPads)
            validSlices[(size_t)validCount++] = s;
    }
    if (validCount <= 0)
        return 0;

    // Retire overwritten pad samples & inactive voice refs outside samplerLock
    std::array<std::shared_ptr<const MpcPadSampleData>, numPads> retiredPadSamples;
    std::array<std::shared_ptr<const MpcPadSampleData>, maxVoices> retiredVoiceSamples;
    int assigned = 0;

    {
        const juce::ScopedLock sl(samplerLock);

        const int availablePads = numPads - startIdx;
        const int assignCount = juce::jmin(validCount, availablePads);

        for (int k = 0; k < assignCount; ++k)
        {
            const int padIdx = startIdx + k;
            const int srcIdx = options.bakedReverse ? (validCount - 1 - k) : k;
            const auto& slice = validSlices[(size_t)srcIdx];

            auto& slot = pads[(size_t)padIdx];
            retiredPadSamples[(size_t)padIdx] = std::move(slot.sample);
            slot.sample = sharedSample; // Zero-copy shared immutable buffer
            slot.config.sourceType = MpcPadSourceType::SampleFile;
            slot.config.samplePath = sharedSample->sourceFile.getFullPathName();
            slot.config.instrumentId.clear();
            slot.config.name = baseName + " #" + juce::String(k + 1);
            slot.config.rootNote = slot.config.midiNote;
            slot.config.tuneSemitones = clampedTune;
            slot.config.muteGroup = clampedMg;
            slot.config.playMode = options.playMode;
            slot.config.polyphonyMode = MpcPadPolyphonyMode::Mono;
            slot.config.padMuted = false;
            if (slot.config.volume <= 0.01f)
                slot.config.volume = 1.0f;
            slot.config.gainDb = clampedGainDb;
            slot.config.reverse = options.bakedReverse;
            slot.config.sliceStartSample = juce::jlimit<int64_t>(0, totalLen - 1, slice.startSample);
            slot.config.sliceEndSample = juce::jlimit<int64_t>(slot.config.sliceStartSample + 1, totalLen, slice.endSample);
            syncSliceBoundsAndFractions(slot.config, totalLen);
            ++assigned;
        }

        // When replacing a full bank from A01, clear any stale custom samples left on trailing pads
        // (preserving user MIDI note & QWERTY bindings) so old kits never bleed or get saved into UserKits.
        if (startIdx == 0 && assigned > 0)
        {
            for (int padIdx = assigned; padIdx < numPads; ++padIdx)
            {
                auto& slot = pads[(size_t)padIdx];
                if (slot.sample != nullptr || slot.config.sourceType != MpcPadSourceType::TrackNote)
                {
                    const int keptMidiNote = slot.config.midiNote;
                    const int keptKeyCode = slot.config.keyCode;
                    slot.config = createDefaultPadConfig(padIdx);
                    slot.config.midiNote = keptMidiNote;
                    slot.config.rootNote = keptMidiNote;
                    slot.config.keyCode = keptKeyCode;
                    retiredPadSamples[(size_t)padIdx] = std::move(slot.sample);
                }
            }
            for (size_t v = 0; v < voices.size(); ++v)
            {
                if (voices[v].active)
                    voices[v].choking = true;
                else if (voices[v].sample != nullptr)
                    retiredVoiceSamples[v] = std::move(voices[v].sample);
            }
        }
        else
        {
            for (size_t v = 0; v < voices.size(); ++v)
            {
                if (!voices[v].active && voices[v].sample != nullptr)
                    retiredVoiceSamples[v] = std::move(voices[v].sample);
            }
        }
    }

    return assigned;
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

    InstrumentDefinition copyWithId = *def;
    if (instrumentId.isNotEmpty())
        copyWithId.id = instrumentId;
    return loadInstrumentForPad(padIndex, copyWithId, formatManager);
}

bool MpcPadSampler::loadInstrumentForPad(int padIndex,
                                         const InstrumentDefinition& def,
                                         juce::AudioFormatManager& formatManager,
                                         const juce::String& customName,
                                         int customRootNote)
{
    if (padIndex < 0 || padIndex >= numPads || def.zones.empty())
        return false;

    int targetNote = 60;
    {
        const juce::ScopedLock sl(samplerLock);
        targetNote = pads[(size_t)padIndex].config.midiNote;
    }

    // Pick best matching zone for this pad's MIDI note (or nearest zone)
    const SampleZone* bestZone = nullptr;
    int bestDistance = std::numeric_limits<int>::max();
    for (const auto& zone : def.zones)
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
        for (const auto& zone : def.zones)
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

    auto decoded = decodeSampleFile(bestZone->sampleFile, formatManager, kMaxChopSourceSeconds);
    if (!decoded)
        return false;

    std::shared_ptr<const MpcPadSampleData> retiredPadSample;
    {
        const juce::ScopedLock sl(samplerLock);
        auto& slot = pads[(size_t)padIndex];
        const int totalLen = decoded->lengthInSamples;
        retiredPadSample = std::move(slot.sample);
        slot.sample = std::move(decoded);
        slot.config.sourceType = MpcPadSourceType::Instrument;
        slot.config.instrumentId = def.id;
        slot.config.samplePath = bestZone->sampleFile.getFullPathName();
        slot.config.name = customName.isNotEmpty() ? customName : def.name;
        if (customRootNote >= 0 && customRootNote <= 127)
            slot.config.rootNote = customRootNote;
        else
            slot.config.rootNote = def.isChromatic
                ? juce::jlimit(0, 127, bestZone->rootNote)
                : slot.config.midiNote;
        slot.config.sliceStartSample = 0;
        slot.config.sliceEndSample = totalLen;
        syncSliceBoundsAndFractions(slot.config, totalLen);
    }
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
        std::array<int, kNumMuteTargets> rawMuteTargetValues { 0, 0, 0, 0 };
        bool muteTargetsArePadIndices = false;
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

    // Canonical-path decoded cache shared across ALL XPM branches so multi-slice kits
    // referencing one master stem decode once and share zero-copy buffers.
    std::map<juce::String, std::shared_ptr<const MpcPadSampleData>> decodedCache;
    auto decodeCached = [&](const juce::File& sampleFile) -> std::shared_ptr<const MpcPadSampleData>
    {
        if (!sampleFile.existsAsFile())
            return nullptr;
        const auto cacheKey = makeCanonicalSampleCacheKey(sampleFile);
        auto it = decodedCache.find(cacheKey);
        if (it != decodedCache.end())
            return it->second;
        auto decoded = decodeSampleFile(sampleFile, formatManager, kMaxChopSourceSeconds);
        decodedCache.emplace(cacheKey, decoded);
        return decoded;
    };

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
                int64_t sliceStart = 0;
                int64_t sliceEnd = 0;
                bool reverse = false;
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
                        {
                            if (auto* ss = layer->getChildByName("SliceStart"))
                                sliceStart = juce::jmax<int64_t>(0, ss->getAllSubText().getLargeIntValue());
                            if (auto* se = layer->getChildByName("SliceEnd"))
                                sliceEnd = juce::jmax<int64_t>(0, se->getAllSubText().getLargeIntValue());
                            if (auto* rev = layer->getChildByName("Reverse"))
                                reverse = parseXmlBool(rev->getAllSubText(), false);
                            break;
                        }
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
                    dst.config.tuneSemitones = juce::jlimit(-24.0f, 24.0f, (float)tuneEl->getAllSubText().getDoubleValue());
                if (auto* mgEl = padEl->getChildByName("MuteGroup"))
                    dst.config.muteGroup = juce::jlimit(0, kMaxMuteGroup, mgEl->getAllSubText().getIntValue());
                if (auto* ss = padEl->getChildByName("SliceStart"))
                    sliceStart = juce::jmax<int64_t>(0, ss->getAllSubText().getLargeIntValue());
                if (auto* se = padEl->getChildByName("SliceEnd"))
                    sliceEnd = juce::jmax<int64_t>(0, se->getAllSubText().getLargeIntValue());
                if (auto* rev = padEl->getChildByName("Reverse"))
                    reverse = parseXmlBool(rev->getAllSubText(), reverse);

                dst.config.playMode = parseXpmPlayMode(padEl, MpcPadPlayMode::OneShot);
                dst.config.polyphonyMode = parseXpmPolyphonyMode(padEl, MpcPadPolyphonyMode::Poly);
                dst.config.reverse = reverse;
                parseXpmEnvelopeMs(padEl, dst.config);

                for (int t = 0; t < kNumMuteTargets; ++t)
                {
                    if (auto* mt = padEl->getChildByName("MuteTarget" + juce::String(t + 1)))
                    {
                        const auto txt = mt->getAllSubText().trim();
                        if (txt.isEmpty() || !txt.containsOnly("-0123456789"))
                        {
                            dst.config.muteTargets[(size_t)t] = -1;
                        }
                        else
                        {
                            const int val = txt.getIntValue();
                            dst.config.muteTargets[(size_t)t] = (val >= 0 && val < numPads) ? val : -1;
                        }
                    }
                }

                dst.config.rootNote = dst.config.midiNote;

                if (sampleRef.isNotEmpty())
                {
                    auto sampleFile = resolveXpmSampleFile(xpmFile, sampleRef);
                    auto decoded = decodeCached(sampleFile);
                    if (decoded != nullptr)
                    {
                        const int totalLen = decoded->lengthInSamples;
                        dst.sample = std::move(decoded);
                        dst.config.sourceType = MpcPadSourceType::SampleFile;
                        dst.config.samplePath = sampleFile.getFullPathName();
                        dst.config.instrumentId.clear();
                        if (dst.config.name.isEmpty())
                            dst.config.name = sampleFile.getFileNameWithoutExtension();
                        dst.config.sliceStartSample = sliceStart;
                        dst.config.sliceEndSample = (sliceEnd > sliceStart) ? sliceEnd : totalLen;
                        syncSliceBoundsAndFractions(dst.config, totalLen);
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
            // Collect zones and populate Bank A pads chromatically (C3..D#4 or pad's MIDI note)
            struct ParsedZone
            {
                int lowNote = 0;
                int highNote = 127;
                int rootNote = 60;
                float volume = 1.0f;
                float pan = 0.0f;
                int64_t sliceStart = 0;
                int64_t sliceEnd = 0;
                bool reverse = false;
                MpcPadPlayMode playMode = MpcPadPlayMode::NoteOn;
                MpcPadPolyphonyMode polyMode = MpcPadPolyphonyMode::Poly;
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

                const auto instPlayMode = parseXpmPlayMode(inst, MpcPadPlayMode::NoteOn);
                const auto instPolyMode = parseXpmPolyphonyMode(inst, MpcPadPolyphonyMode::Poly);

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
                    z.playMode = instPlayMode;
                    z.polyMode = instPolyMode;
                    if (auto* rn = layer->getChildByName("RootNote"))
                    {
                        const int xpmRoot = rn->getAllSubText().getIntValue();
                        z.rootNote = juce::jlimit(0, 127, xpmRoot > 0 ? xpmRoot - 1 : 60);
                    }
                    if (auto* vol = layer->getChildByName("Volume"))
                        z.volume = juce::jlimit(0.0f, 1.5f, (float)vol->getAllSubText().getDoubleValue());
                    if (auto* pan = layer->getChildByName("Pan"))
                        z.pan = normalizeXpmPan((float)pan->getAllSubText().getDoubleValue());
                    if (auto* ss = layer->getChildByName("SliceStart"))
                        z.sliceStart = juce::jmax<int64_t>(0, ss->getAllSubText().getLargeIntValue());
                    if (auto* se = layer->getChildByName("SliceEnd"))
                        z.sliceEnd = juce::jmax<int64_t>(0, se->getAllSubText().getLargeIntValue());
                    if (auto* rev = layer->getChildByName("Reverse"))
                        z.reverse = parseXmlBool(rev->getAllSubText(), false);
                    zones.push_back(std::move(z));
                    break; // Use primary active velocity layer per keygroup zone
                }
            }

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

                auto decoded = decodeCached(best->sampleFile);
                if (decoded != nullptr)
                {
                    const int totalLen = decoded->lengthInSamples;
                    auto& dst = staged[(size_t)padIdx];
                    dst.sample = std::move(decoded);
                    dst.config.sourceType = MpcPadSourceType::SampleFile;
                    dst.config.samplePath = best->sampleFile.getFullPathName();
                    dst.config.instrumentId.clear();
                    dst.config.midiNote = targetNote;
                    dst.config.rootNote = best->rootNote;
                    dst.config.name = result.programName + " " + juce::MidiMessage::getMidiNoteName(targetNote, true, true, 3);
                    dst.config.volume = best->volume;
                    dst.config.pan = best->pan;
                    dst.config.tuneSemitones = 0.0f;
                    dst.config.playMode = best->playMode;
                    dst.config.polyphonyMode = best->polyMode;
                    dst.config.reverse = best->reverse;
                    dst.config.sliceStartSample = best->sliceStart;
                    dst.config.sliceEndSample = (best->sliceEnd > best->sliceStart) ? best->sliceEnd : totalLen;
                    syncSliceBoundsAndFractions(dst.config, totalLen);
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
                juce::String sampleDisplayName;
                float vol = 1.0f;
                float pan = 0.0f;
                float tune = 0.0f;
                int64_t sliceStart = 0;
                int64_t sliceEnd = 0;
                bool reverse = false;

                for (auto* layer : layers->getChildWithTagNameIterator("Layer"))
                {
                    if (auto* act = layer->getChildByName("Active"))
                    {
                        if (act->getAllSubText().equalsIgnoreCase("false"))
                            continue;
                    }
                    if (auto* sf = layer->getChildByName("SampleFile"))
                        sampleRef = sf->getAllSubText().trim();
                    if (auto* sn = layer->getChildByName("SampleName"))
                    {
                        sampleDisplayName = sn->getAllSubText().trim();
                        if (sampleRef.isEmpty())
                            sampleRef = sampleDisplayName;
                    }
                    if (sampleRef.isNotEmpty())
                    {
                        if (auto* volEl = layer->getChildByName("Volume"))
                            vol = juce::jlimit(0.0f, 1.5f, (float)volEl->getAllSubText().getDoubleValue());
                        if (auto* panEl = layer->getChildByName("Pan"))
                            pan = normalizeXpmPan((float)panEl->getAllSubText().getDoubleValue());
                        if (auto* tuneEl = layer->getChildByName("TuneCoarse"))
                            tune = juce::jlimit(-24.0f, 24.0f, (float)tuneEl->getAllSubText().getDoubleValue());
                        if (auto* ss = layer->getChildByName("SliceStart"))
                            sliceStart = juce::jmax<int64_t>(0, ss->getAllSubText().getLargeIntValue());
                        if (auto* se = layer->getChildByName("SliceEnd"))
                            sliceEnd = juce::jmax<int64_t>(0, se->getAllSubText().getLargeIntValue());
                        if (auto* rev = layer->getChildByName("Reverse"))
                            reverse = parseXmlBool(rev->getAllSubText(), false);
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
                auto decoded = decodeCached(sampleFile);
                if (decoded == nullptr)
                {
                    result.missingSamples++;
                    continue;
                }

                // Also accept Instrument-level SliceStart/SliceEnd/Reverse overrides if present
                if (auto* ss = inst->getChildByName("SliceStart"))
                    sliceStart = juce::jmax<int64_t>(0, ss->getAllSubText().getLargeIntValue());
                if (auto* se = inst->getChildByName("SliceEnd"))
                    sliceEnd = juce::jmax<int64_t>(0, se->getAllSubText().getLargeIntValue());
                if (auto* rev = inst->getChildByName("Reverse"))
                    reverse = parseXmlBool(rev->getAllSubText(), reverse);

                const int totalLen = decoded->lengthInSamples;
                auto& dst = staged[(size_t)padIdx];
                dst.sample = std::move(decoded);
                dst.config.sourceType = MpcPadSourceType::SampleFile;
                dst.config.samplePath = sampleFile.getFullPathName();
                dst.config.instrumentId.clear();
                dst.config.name = sampleDisplayName.isNotEmpty()
                    ? sampleDisplayName
                    : sampleFile.getFileNameWithoutExtension();
                if (auto it = padNoteMap.find(padIdx); it != padNoteMap.end())
                    dst.config.midiNote = it->second;
                dst.config.rootNote = dst.config.midiNote;
                dst.config.volume = vol;
                dst.config.pan = pan;
                dst.config.tuneSemitones = tune;
                if (auto* mg = inst->getChildByName("MuteGroup"))
                    dst.config.muteGroup = juce::jlimit(0, kMaxMuteGroup, mg->getAllSubText().getIntValue());

                dst.config.playMode = parseXpmPlayMode(inst, MpcPadPlayMode::OneShot);
                dst.config.polyphonyMode = parseXpmPolyphonyMode(inst, MpcPadPolyphonyMode::Poly);
                dst.config.reverse = reverse;
                parseXpmEnvelopeMs(inst, dst.config);

                for (int t = 0; t < kNumMuteTargets; ++t)
                {
                    if (auto* mt = inst->getChildByName("MuteTarget" + juce::String(t + 1)))
                        dst.rawMuteTargetValues[(size_t)t] = mt->getAllSubText().trim().getIntValue();
                }

                dst.config.sliceStartSample = sliceStart;
                dst.config.sliceEndSample = (sliceEnd > sliceStart) ? sliceEnd : totalLen;
                syncSliceBoundsAndFractions(dst.config, totalLen);

                dst.populated = true;
                result.padsLoaded++;
            }

            // Second pass: resolve Akai MPC 2.x <MuteTarget1..4> MIDI notes to pad indices (0..15)
            std::map<int, int> finalNoteToPad = noteToPad;
            for (int p = 0; p < numPads; ++p)
            {
                if (staged[(size_t)p].populated)
                    finalNoteToPad.emplace(staged[(size_t)p].config.midiNote, p);
            }
            for (int p = 0; p < numPads; ++p)
            {
                auto& s = staged[(size_t)p];
                if (!s.populated)
                    continue;
                for (int t = 0; t < kNumMuteTargets; ++t)
                {
                    const int rawVal = s.rawMuteTargetValues[(size_t)t];
                    if (rawVal <= 0)
                    {
                        s.config.muteTargets[(size_t)t] = -1;
                        continue;
                    }
                    auto it = finalNoteToPad.find(rawVal);
                    if (it != finalNoteToPad.end())
                        s.config.muteTargets[(size_t)t] = it->second;
                    else
                        s.config.muteTargets[(size_t)t] = -1;
                }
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
bool MpcPadSampler::exportXpmKit(const juce::File& xpmFile,
                                 const juce::String& programName,
                                 bool copySamplesAlongside) const
{
    if (xpmFile == juce::File())
        return false;

    // Snapshot pad slots under lock so disk I/O runs completely off-lock
    std::array<PadSlot, numPads> snapshot;
    {
        const juce::ScopedLock sl(samplerLock);
        snapshot = pads;
    }

    const auto xpmDir = xpmFile.getParentDirectory();
    if (!xpmDir.exists())
        xpmDir.createDirectory();

    const juce::String resolvedProgramName = programName.trim().isNotEmpty()
        ? programName.trim()
        : xpmFile.getFileNameWithoutExtension();

    juce::XmlElement root("MPCVObject");
    auto* versionEl = root.createNewChildElement("Version");
    versionEl->createNewChildElement("File_Version")->addTextElement("2.1");
    versionEl->createNewChildElement("Application")->addTextElement("Apollo");
    versionEl->createNewChildElement("Application_Version")->addTextElement("2.0.0");

    auto* programEl = root.createNewChildElement("Program");
    programEl->setAttribute("type", "Drum");
    programEl->createNewChildElement("ProgramName")->addTextElement(resolvedProgramName);

    auto* padNoteMapEl = programEl->createNewChildElement("PadNoteMap");
    for (int i = 0; i < numPads; ++i)
    {
        auto* pn = padNoteMapEl->createNewChildElement("PadNote");
        pn->setAttribute("number", i + 1);
        pn->createNewChildElement("Note")->addTextElement(juce::String(snapshot[(size_t)i].config.midiNote));
    }

    auto* instrumentsEl = programEl->createNewChildElement("Instruments");
    std::map<juce::String, juce::String> copiedCanonicalToRel;
    std::map<juce::String, juce::String> destNameToCanonical;
    std::map<const MpcPadSampleData*, juce::String> exportedInMemToRel;

    for (int i = 0; i < numPads; ++i)
    {
        const auto& slot = snapshot[(size_t)i];
        if (slot.sample == nullptr || slot.sample->lengthInSamples <= 0)
            continue;

        const auto& cfg = slot.config;
        auto* instEl = instrumentsEl->createNewChildElement("Instrument");
        // Akai MPC 2.x Drum convention: Instrument number = MIDI note + 1 (1..128)
        instEl->setAttribute("number", cfg.midiNote + 1);
        instEl->createNewChildElement("LowNote")->addTextElement(juce::String(cfg.midiNote));
        instEl->createNewChildElement("HighNote")->addTextElement(juce::String(cfg.midiNote));

        const bool isOneShot = (cfg.playMode == MpcPadPlayMode::OneShot);
        const bool isMono = (cfg.polyphonyMode == MpcPadPolyphonyMode::Mono);
        instEl->createNewChildElement("OneShot")->addTextElement(isOneShot ? "True" : "False");
        instEl->createNewChildElement("TriggerMode")->addTextElement(isOneShot ? "0" : "1");
        instEl->createNewChildElement("Mono")->addTextElement(isMono ? "True" : "False");
        instEl->createNewChildElement("Polyphony")->addTextElement(isMono ? "1" : "16");
        instEl->createNewChildElement("MuteGroup")->addTextElement(juce::String(juce::jlimit(0, kMaxMuteGroup, cfg.muteGroup)));

        for (int t = 0; t < kNumMuteTargets; ++t)
        {
            const int targetPad = cfg.muteTargets[(size_t)t];
            const int targetMidiNote = (targetPad >= 0 && targetPad < numPads)
                ? snapshot[(size_t)targetPad].config.midiNote
                : 0;
            instEl->createNewChildElement("MuteTarget" + juce::String(t + 1))
                  ->addTextElement(juce::String(targetMidiNote));
        }

        instEl->createNewChildElement("VolumeAttack")->addTextElement(juce::String(cfg.attackMs, 2));
        instEl->createNewChildElement("VolumeDecay")->addTextElement(juce::String(cfg.decayMs, 2));
        instEl->createNewChildElement("VolumeRelease")->addTextElement(juce::String(cfg.releaseMs, 2));

        // Resolve exported sample file path
        juce::File srcFile = slot.sample->sourceFile.existsAsFile()
            ? slot.sample->sourceFile
            : juce::File(cfg.samplePath);
        juce::String exportedSampleRef = cfg.samplePath;

        if (srcFile.existsAsFile())
        {
            if (copySamplesAlongside)
            {
                const auto canonKey = makeCanonicalSampleCacheKey(srcFile);
                auto it = copiedCanonicalToRel.find(canonKey);
                if (it != copiedCanonicalToRel.end())
                {
                    exportedSampleRef = it->second;
                }
                else
                {
                    auto samplesDir = xpmDir.getChildFile("Samples");
                    samplesDir.createDirectory();
                    const juce::String baseStem = srcFile.getFileNameWithoutExtension();
                    const juce::String ext = srcFile.getFileExtension();
                    juce::File destFile = samplesDir.getChildFile(srcFile.getFileName());
                    int suffix = 1;
                    while (true)
                    {
                        const juce::String destKey = destFile.getFileName().toLowerCase();
                        auto usedIt = destNameToCanonical.find(destKey);
                        if (usedIt == destNameToCanonical.end() || usedIt->second == canonKey)
                            break;
                        destFile = samplesDir.getChildFile(baseStem + "_" + juce::String(suffix++) + ext);
                    }
                    if (makeCanonicalSampleCacheKey(destFile) != canonKey)
                        srcFile.copyFileTo(destFile);
                    exportedSampleRef = destFile.getRelativePathFrom(xpmDir).replaceCharacter('\\', '/');
                    copiedCanonicalToRel.emplace(canonKey, exportedSampleRef);
                    destNameToCanonical.emplace(destFile.getFileName().toLowerCase(), canonKey);
                }
            }
            else if (srcFile.isAChildOf(xpmDir))
            {
                exportedSampleRef = srcFile.getRelativePathFrom(xpmDir).replaceCharacter('\\', '/');
            }
            else
            {
                exportedSampleRef = srcFile.getFullPathName();
            }
        }
        else if (copySamplesAlongside && slot.sample != nullptr && slot.sample->lengthInSamples > 0)
        {
            // Fallback for in-memory samples (or moved/deleted source WAVs): write 24-bit WAV alongside the XPM
            // so the saved User Kit is ALWAYS 100% self-contained!
            if (auto it = exportedInMemToRel.find(slot.sample.get()); it != exportedInMemToRel.end())
            {
                exportedSampleRef = it->second;
            }
            else
            {
                auto samplesDir = xpmDir.getChildFile("Samples");
                samplesDir.createDirectory();
                juce::String rawStem = slot.sample->sampleName.trim();
                if (rawStem.isEmpty())
                    rawStem = "pad_" + juce::String(i + 1) + "_sample";
                juce::String safeStem;
                for (auto ch : rawStem)
                    safeStem += (juce::CharacterFunctions::isLetterOrDigit(ch) || ch == '_' || ch == '-') ? ch : '_';
                if (safeStem.isEmpty())
                    safeStem = "sample";

                juce::File destFile = samplesDir.getChildFile(safeStem + ".wav");
                int suffix = 1;
                while (destNameToCanonical.count(destFile.getFileName().toLowerCase()) > 0)
                    destFile = samplesDir.getChildFile(safeStem + "_" + juce::String(suffix++) + ".wav");

                destFile.deleteFile();
                if (auto outStream = std::unique_ptr<juce::FileOutputStream>(destFile.createOutputStream()))
                {
                    juce::WavAudioFormat wavFormat;
                    const double sr = (slot.sample->sampleRate > 0.0) ? slot.sample->sampleRate : 44100.0;
                    const auto& exportBuf = slot.sample->getBuffer();
                    const unsigned int numCh = (unsigned int)juce::jlimit(1, 2, exportBuf.getNumChannels());
                    if (auto writer = std::unique_ptr<juce::AudioFormatWriter>(
                            wavFormat.createWriterFor(outStream.get(), sr, numCh, 24, {}, 0)))
                    {
                        outStream.release();
                        const int writeLen = juce::jmin(slot.sample->lengthInSamples, exportBuf.getNumSamples());
                        writer->writeFromAudioSampleBuffer(exportBuf, 0, writeLen);
                        exportedSampleRef = destFile.getRelativePathFrom(xpmDir).replaceCharacter('\\', '/');
                        exportedInMemToRel.emplace(slot.sample.get(), exportedSampleRef);
                        destNameToCanonical.emplace(destFile.getFileName().toLowerCase(),
                                                    makeCanonicalSampleCacheKey(destFile));
                    }
                }
            }
        }

        auto* layersEl = instEl->createNewChildElement("Layers");
        auto* layerEl = layersEl->createNewChildElement("Layer");
        layerEl->setAttribute("number", 1);
        layerEl->createNewChildElement("Active")->addTextElement("True");
        layerEl->createNewChildElement("Volume")->addTextElement(juce::String(cfg.volume, 4));
        // MPC XPM pan is [0.0 .. 1.0] where 0.5 is center
        const float xpmPan = juce::jlimit(0.0f, 1.0f, cfg.pan * 0.5f + 0.5f);
        layerEl->createNewChildElement("Pan")->addTextElement(juce::String(xpmPan, 4));
        layerEl->createNewChildElement("TuneCoarse")->addTextElement(juce::String(cfg.tuneSemitones, 3));
        layerEl->createNewChildElement("SampleName")->addTextElement(cfg.name.isNotEmpty() ? cfg.name : srcFile.getFileNameWithoutExtension());
        layerEl->createNewChildElement("SampleFile")->addTextElement(exportedSampleRef);

        const int64_t totalLen = static_cast<int64_t>(slot.sample->lengthInSamples);
        const int64_t sStart = juce::jlimit<int64_t>(0, juce::jmax<int64_t>(0, totalLen - 1), cfg.sliceStartSample);
        const int64_t sEnd = (cfg.sliceEndSample > sStart)
            ? juce::jmin<int64_t>(totalLen, cfg.sliceEndSample)
            : totalLen;
        layerEl->createNewChildElement("SliceStart")->addTextElement(juce::String(sStart));
        layerEl->createNewChildElement("SliceEnd")->addTextElement(juce::String(sEnd));
        layerEl->createNewChildElement("Reverse")->addTextElement(cfg.reverse ? "True" : "False");
    }

    return root.writeTo(xpmFile);
}

//==============================================================================
void MpcPadSampler::chokeVoicesLocked(int padIndex, const PadSlot& slot)
{
    const int mg = slot.config.muteGroup;
    const bool isMono = (slot.config.polyphonyMode == MpcPadPolyphonyMode::Mono);
    const auto& targets = slot.config.muteTargets;

    for (auto& v : voices)
    {
        if (!v.active || v.choking)
            continue;

        bool shouldChoke = false;

        // 1. Per-pad Mono polyphony chokes prior voices of the same pad
        if (isMono && v.padIndex == padIndex)
            shouldChoke = true;

        // 2. Shared Mute Group (1..32) chokes all active voices in the same group
        if (!shouldChoke && mg > 0 && v.muteGroup == mg)
            shouldChoke = true;

        // 3. Unilateral Mute Targets (up to 4 specific pad indices)
        if (!shouldChoke)
        {
            for (int t : targets)
            {
                if (t >= 0 && v.padIndex == t)
                {
                    shouldChoke = true;
                    break;
                }
            }
        }

        if (shouldChoke)
            v.choking = true;
    }
}

void MpcPadSampler::startVoiceLocked(int padIndex,
                                     const PadSlot& slot,
                                     float velocity,
                                     const MpcVoiceOverride& voiceOverride)
{
    if (slot.sample == nullptr || slot.sample->lengthInSamples <= 0 || slot.config.padMuted)
        return;

    // Enforce Mono polyphony, Mute Group (1..32), and unilateral Mute Targets before allocating voice
    chokeVoicesLocked(padIndex, slot);

    // Pick a free voice; if full, prefer oldest choking/releasing voice; else oldest active voice
    PadVoice* chosen = nullptr;
    PadVoice* oldestReleasing = nullptr;
    int oldestReleasingAge = -1;
    PadVoice* oldestActive = nullptr;
    int oldestActiveAge = -1;

    for (auto& v : voices)
    {
        if (!v.active)
        {
            chosen = &v;
            break;
        }
        if ((v.choking || v.releasing) && v.ageSamples > oldestReleasingAge)
        {
            oldestReleasingAge = v.ageSamples;
            oldestReleasing = &v;
        }
        if (v.ageSamples > oldestActiveAge)
        {
            oldestActiveAge = v.ageSamples;
            oldestActive = &v;
        }
    }

    if (chosen == nullptr)
        chosen = (oldestReleasing != nullptr) ? oldestReleasing : oldestActive;
    if (chosen == nullptr)
        return;

    const double playbackSr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const double sourceSr = (slot.sample->sampleRate > 0.0) ? slot.sample->sampleRate : playbackSr;
    const double semitoneOffset = (double)(slot.config.midiNote - slot.config.rootNote)
                                + (double)slot.config.tuneSemitones
                                + (double)voiceOverride.tuneSemitonesOffset;
    const double pitchMul = std::pow(2.0, semitoneOffset / 12.0);
    const double pitchRatio = juce::jmax(1.0e-4, pitchMul * (sourceSr / playbackSr));

    const float clampedVel = juce::jlimit(0.05f, 1.0f, velocity);
    const float velCurve = std::pow(clampedVel, 0.85f);
    constexpr float headroom = 0.78f;
    const float clampedGainDb = std::isfinite(slot.config.gainDb)
        ? juce::jlimit(-24.0f, 24.0f, slot.config.gainDb)
        : 0.0f;
    const float padGainLin = juce::Decibels::decibelsToGain(clampedGainDb);
    const float baseGain = velCurve * juce::jlimit(0.0f, 1.5f, slot.config.volume) * padGainLin * headroom;

    const float p = juce::jlimit(-1.0f, 1.0f, slot.config.pan);
    const float angle = (p + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);

    const int totalLen = slot.sample->lengthInSamples;
    double startPos = 0.0;
    double endPos = (double)totalLen;
    if (slot.config.sliceEndSample > slot.config.sliceStartSample && slot.config.sliceEndSample > 0)
    {
        startPos = juce::jlimit(0.0, (double)juce::jmax(0, totalLen - 1), (double)slot.config.sliceStartSample);
        endPos = juce::jlimit(startPos + 1.0, (double)totalLen, (double)slot.config.sliceEndSample);
    }
    else
    {
        startPos = juce::jlimit(0.0, (double)juce::jmax(0, totalLen - 1),
                                (double)slot.config.sampleStartFrac * (double)totalLen);
        endPos = juce::jlimit(startPos + 1.0, (double)totalLen,
                              (double)slot.config.sampleEndFrac * (double)totalLen);
    }

    // 3 ms anti-click end-of-slice ramp (clamped to at most 45% of slice playback duration)
    const double sliceOutSamples = juce::jmax(1.0, (endPos - startPos) / pitchRatio);
    const double targetRampSamples = juce::jmax(1.0, 0.003 * playbackSr);
    const double endRampSamples = juce::jmin(targetRampSamples, sliceOutSamples * 0.45);

    const float attackMs = juce::jmax(1.0f, slot.config.attackMs);
    const float decayMs = (voiceOverride.decayMsOverride >= 0.0f)
        ? voiceOverride.decayMsOverride
        : slot.config.decayMs;
    const float releaseMs = juce::jmax(2.0f, slot.config.releaseMs);
    const float cutoffHz = (voiceOverride.filterCutoffHzOverride > 0.0f)
        ? juce::jlimit(80.0f, 20000.0f, voiceOverride.filterCutoffHzOverride)
        : juce::jlimit(80.0f, 20000.0f, slot.config.filterCutoffHz);

    chosen->active = true;
    chosen->padIndex = padIndex;
    chosen->midiNote = slot.config.midiNote;
    chosen->muteGroup = slot.config.muteGroup;
    chosen->playMode = slot.config.playMode;
    chosen->reverse = slot.config.reverse;
    chosen->sample = slot.sample;
    chosen->sliceStartPosition = startPos;
    chosen->sliceEndPosition = endPos;
    chosen->samplePosition = slot.config.reverse
        ? juce::jmax(startPos, endPos - 1.0)
        : startPos;
    chosen->endRampSamples = endRampSamples;
    chosen->pitchRatio = pitchRatio;
    chosen->leftGain = baseGain * std::cos(angle) * 1.41421356f;
    chosen->rightGain = baseGain * std::sin(angle) * 1.41421356f;
    chosen->ageSamples = 0;

    chosen->attackPhase = true;
    chosen->releasing = false;
    chosen->choking = false;
    chosen->envGain = 0.0f;
    chosen->attackStep = 1.0f / juce::jmax(1.0f, (float)((double)attackMs * 0.001 * playbackSr));
    chosen->releaseStep = 1.0f / juce::jmax(1.0f, (float)((double)releaseMs * 0.001 * playbackSr));
    chosen->chokeStep = 1.0f / juce::jmax(1.0f, (float)(0.004 * playbackSr)); // 4 ms click-free choke fade

    if (decayMs > 0.5f)
    {
        chosen->hasDecay = true;
        // Exponential decay reaching ~1% (-40 dB) at decayMs
        const double decaySamples = juce::jmax(1.0, (double)decayMs * 0.001 * playbackSr);
        chosen->decayCoeff = (float)std::exp(-4.605170185988091 / decaySamples);
    }
    else
    {
        chosen->hasDecay = false;
        chosen->decayCoeff = 1.0f;
    }

    if (cutoffHz < 19500.0f)
    {
        chosen->filterActive = true;
        const double w = juce::jmin(0.49 * playbackSr, (double)cutoffHz);
        chosen->filterAlpha = 1.0f - (float)std::exp(-2.0 * juce::MathConstants<double>::pi * w / playbackSr);
    }
    else
    {
        chosen->filterActive = false;
        chosen->filterAlpha = 1.0f;
    }
    chosen->lpL1 = 0.0f;
    chosen->lpL2 = 0.0f;
    chosen->lpR1 = 0.0f;
    chosen->lpR2 = 0.0f;
    hasActiveVoicesFlag.store(true, std::memory_order_release);
}

bool MpcPadSampler::triggerPad(int padIndex, float velocity, const MpcVoiceOverride& voiceOverride)
{
    if (padIndex < 0 || padIndex >= numPads)
        return false;

    const juce::ScopedLock sl(samplerLock);
    const auto& slot = pads[(size_t)padIndex];
    if (slot.config.padMuted || slot.sample == nullptr || slot.sample->lengthInSamples <= 0)
        return false;

    startVoiceLocked(padIndex, slot, velocity, voiceOverride);
    return true;
}

void MpcPadSampler::releasePad(int padIndex)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;

    const juce::ScopedLock sl(samplerLock);
    for (auto& v : voices)
    {
        if (v.active && v.padIndex == padIndex
            && v.playMode == MpcPadPlayMode::NoteOn
            && !v.choking)
        {
            v.releasing = true;
        }
    }
}

void MpcPadSampler::chokeMatchingPads(int sourcePadIndex)
{
    if (sourcePadIndex < 0 || sourcePadIndex >= numPads)
        return;

    const juce::ScopedLock sl(samplerLock);
    chokeVoicesLocked(sourcePadIndex, pads[(size_t)sourcePadIndex]);
}

void MpcPadSampler::chokePadVoices(int padIndex)
{
    if (padIndex < 0 || padIndex >= numPads)
        return;

    const juce::ScopedLock sl(samplerLock);
    for (auto& v : voices)
    {
        if (v.active && v.padIndex == padIndex)
            v.choking = true;
    }
}

bool MpcPadSampler::triggerByMidiNote(int midiNote, float velocity, const MpcVoiceOverride& voiceOverride)
{
    const juce::ScopedLock sl(samplerLock);
    bool triggered = false;
    for (int i = 0; i < numPads; ++i)
    {
        const auto& slot = pads[(size_t)i];
        if (slot.config.midiNote == midiNote
            && !slot.config.padMuted
            && slot.sample != nullptr
            && slot.sample->lengthInSamples > 0)
        {
            startVoiceLocked(i, slot, velocity, voiceOverride);
            triggered = true;
        }
    }
    return triggered;
}

void MpcPadSampler::releaseByMidiNote(int midiNote)
{
    const juce::ScopedLock sl(samplerLock);
    for (auto& v : voices)
    {
        if (!v.active || v.choking || v.playMode != MpcPadPlayMode::NoteOn)
            continue;

        const bool matchesNote = (v.midiNote == midiNote)
            || (v.padIndex >= 0 && v.padIndex < numPads && pads[(size_t)v.padIndex].config.midiNote == midiNote);
        if (matchesNote)
            v.releasing = true;
    }
}

//==============================================================================
void MpcPadSampler::startChopPreview(std::shared_ptr<const MpcPadSampleData> sharedSample,
                                     int64_t startSample,
                                     int64_t endSample,
                                     bool loop,
                                     float gain)
{
    std::shared_ptr<const MpcPadSampleData> retiredPreview;
    {
        const juce::ScopedLock sl(samplerLock);
        retiredPreview = std::move(chopPreview.sample);
        if (sharedSample == nullptr || sharedSample->lengthInSamples <= 1)
        {
            chopPreview.active = false;
            chopPreviewActive.store(false, std::memory_order_relaxed);
            chopPreviewSamplePos.store(0, std::memory_order_relaxed);
            return;
        }

        const int64_t totalLen = static_cast<int64_t>(sharedSample->lengthInSamples);
        const int64_t s = juce::jlimit<int64_t>(0, totalLen - 1, startSample);
        const int64_t e = (endSample > s) ? juce::jmin(totalLen, endSample) : totalLen;

        const double sr = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
        const double srcSr = (sharedSample->sampleRate > 0.0) ? sharedSample->sampleRate : sr;

        chopPreview.sample = std::move(sharedSample);
        chopPreview.startPosition = static_cast<double>(s);
        chopPreview.endPosition = static_cast<double>(e);
        chopPreview.samplePosition = static_cast<double>(s);
        chopPreview.pitchRatio = juce::jlimit(0.1, 8.0, srcSr / sr);
        chopPreview.loop = loop;
        chopPreview.gain = juce::jlimit(0.0f, 1.5f, gain);
        chopPreview.envGain = 0.0f;
        chopPreview.attackStep = 1.0f / (float)juce::jmax(1.0, 0.0015 * sr);
        chopPreview.endRampSamples = juce::jmax(16.0, 0.003 * sr);
        chopPreview.active = true;

        chopPreviewSamplePos.store(s, std::memory_order_relaxed);
        chopPreviewActive.store(true, std::memory_order_relaxed);
    }
}

void MpcPadSampler::stopChopPreview()
{
    std::shared_ptr<const MpcPadSampleData> retiredPreview;
    {
        const juce::ScopedLock sl(samplerLock);
        chopPreview.active = false;
        retiredPreview = std::move(chopPreview.sample);
        chopPreviewActive.store(false, std::memory_order_relaxed);
    }
}

//==============================================================================
void MpcPadSampler::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                    int startSample,
                                    int numSamples)
{
    if (numSamples <= 0 || outputBuffer.getNumChannels() <= 0 || startSample < 0)
        return;

    const int available = outputBuffer.getNumSamples() - startSample;
    if (available <= 0)
        return;
    numSamples = juce::jmin(numSamples, available);

    const juce::ScopedLock sl(samplerLock);

    float* outL = outputBuffer.getWritePointer(0, startSample);
    float* outR = outputBuffer.getNumChannels() > 1
        ? outputBuffer.getWritePointer(1, startSample)
        : nullptr;

    bool anyActiveVoice = false;
    for (auto& voice : voices)
    {
        if (!voice.active)
            continue;
        if (voice.sample == nullptr)
        {
            voice.active = false;
            continue;
        }

        const auto& sampleBuf = voice.sample->getBuffer();
        const int totalLen = juce::jmin(voice.sample->lengthInSamples, sampleBuf.getNumSamples());
        const int maxValidIdx = totalLen - 1;
        if (maxValidIdx < 0 || sampleBuf.getNumChannels() <= 0)
        {
            voice.active = false;
            continue;
        }

        const int minSliceIdx = juce::jlimit(0, maxValidIdx, (int)std::floor(voice.sliceStartPosition));
        const int maxSliceIdx = juce::jlimit(minSliceIdx, maxValidIdx, (int)std::ceil(voice.sliceEndPosition) - 1);

        const float* inL = sampleBuf.getReadPointer(0);
        const float* inR = (sampleBuf.getNumChannels() > 1) ? sampleBuf.getReadPointer(1) : inL;

        for (int i = 0; i < numSamples; ++i)
        {
            // Check directional slice boundaries
            if (voice.reverse)
            {
                if (voice.samplePosition < voice.sliceStartPosition)
                {
                    voice.active = false;
                    break;
                }
            }
            else
            {
                if (voice.samplePosition >= voice.sliceEndPosition)
                {
                    voice.active = false;
                    break;
                }
            }

            // Envelope state machine: Choke (4ms) > Release (NoteOn) > Attack > Decay
            if (voice.choking)
            {
                voice.envGain -= voice.chokeStep;
                if (voice.envGain <= 0.0f)
                {
                    voice.active = false;
                    break;
                }
            }
            else if (voice.releasing)
            {
                voice.envGain -= voice.releaseStep;
                if (voice.envGain <= 0.0f)
                {
                    voice.active = false;
                    break;
                }
            }
            else if (voice.attackPhase)
            {
                voice.envGain += voice.attackStep;
                if (voice.envGain >= 1.0f)
                {
                    voice.envGain = 1.0f;
                    voice.attackPhase = false;
                }
            }
            else if (voice.hasDecay)
            {
                voice.envGain *= voice.decayCoeff;
                if (voice.envGain < 0.0005f)
                {
                    voice.active = false;
                    break;
                }
            }

            // Anti-click end-of-slice linear ramp (2-4 ms)
            const double remainingSrc = voice.reverse
                ? (voice.samplePosition - voice.sliceStartPosition)
                : (voice.sliceEndPosition - voice.samplePosition);
            const double remainingOut = remainingSrc / voice.pitchRatio;
            float endRampGain = 1.0f;
            if (voice.endRampSamples > 0.0 && remainingOut < voice.endRampSamples)
                endRampGain = juce::jlimit(0.0f, 1.0f, (float)(remainingOut / voice.endRampSamples));

            // Safe linear interpolation strictly bounded inside [minSliceIdx, maxSliceIdx]
            const double clampedPos = juce::jlimit((double)minSliceIdx, (double)maxSliceIdx, voice.samplePosition);
            const int idx0 = juce::jlimit(minSliceIdx, maxSliceIdx, (int)std::floor(clampedPos));
            const int idx1 = juce::jmin(idx0 + 1, maxSliceIdx);
            const float frac = (float)(clampedPos - (double)idx0);
            const float invFrac = 1.0f - frac;

            float sampleL = inL[idx0] * invFrac + inL[idx1] * frac;
            float sampleR = inR[idx0] * invFrac + inR[idx1] * frac;

            // Optional 2-pole (12 dB/oct) per-voice low-pass filter (pad filter & 16-Level Filter)
            if (voice.filterActive)
            {
                const float a = voice.filterAlpha;
                voice.lpL1 += a * (sampleL - voice.lpL1);
                voice.lpL2 += a * (voice.lpL1 - voice.lpL2);
                sampleL = voice.lpL2;

                voice.lpR1 += a * (sampleR - voice.lpR1);
                voice.lpR2 += a * (voice.lpR1 - voice.lpR2);
                sampleR = voice.lpR2;
            }

            const float envTotal = voice.envGain * endRampGain;
            const float l = sampleL * voice.leftGain * envTotal;
            const float r = sampleR * voice.rightGain * envTotal;

            if (outR != nullptr)
            {
                outL[i] += l;
                outR[i] += r;
            }
            else
            {
                outL[i] += (l + r) * 0.5f;
            }

            voice.samplePosition += voice.reverse ? -voice.pitchRatio : voice.pitchRatio;
            voice.ageSamples++;
        }

        if (voice.active)
            anyActiveVoice = true;
    }

    hasActiveVoicesFlag.store(anyActiveVoice, std::memory_order_release);

    // Render Chop Editor preview / Lazy Chop audition voice if active
    if (chopPreview.active && chopPreview.sample != nullptr)
    {
        const auto& sampleBuf = chopPreview.sample->getBuffer();
        const int totalLen = juce::jmin(chopPreview.sample->lengthInSamples, sampleBuf.getNumSamples());
        const int maxValidIdx = totalLen - 1;
        if (maxValidIdx < 0 || sampleBuf.getNumChannels() <= 0)
        {
            chopPreview.active = false;
            chopPreviewActive.store(false, std::memory_order_relaxed);
        }
        else
        {
            const int minIdx = juce::jlimit(0, maxValidIdx, (int)std::floor(chopPreview.startPosition));
            const int maxIdx = juce::jlimit(minIdx, maxValidIdx, (int)std::ceil(chopPreview.endPosition) - 1);
            const float* inL = sampleBuf.getReadPointer(0);
            const float* inR = (sampleBuf.getNumChannels() > 1) ? sampleBuf.getReadPointer(1) : inL;

            for (int i = 0; i < numSamples; ++i)
            {
                if (chopPreview.samplePosition >= chopPreview.endPosition)
                {
                    if (chopPreview.loop)
                    {
                        chopPreview.samplePosition = chopPreview.startPosition;
                        chopPreview.envGain = 0.0f;
                    }
                    else
                    {
                        chopPreview.active = false;
                        chopPreviewActive.store(false, std::memory_order_relaxed);
                        break;
                    }
                }

                if (chopPreview.envGain < 1.0f)
                    chopPreview.envGain = juce::jmin(1.0f, chopPreview.envGain + chopPreview.attackStep);

                const double remOut = (chopPreview.endPosition - chopPreview.samplePosition) / chopPreview.pitchRatio;
                float endRamp = 1.0f;
                if (chopPreview.endRampSamples > 0.0 && remOut < chopPreview.endRampSamples)
                    endRamp = juce::jlimit(0.0f, 1.0f, (float)(remOut / chopPreview.endRampSamples));

                const double clampedPos = juce::jlimit((double)minIdx, (double)maxIdx, chopPreview.samplePosition);
                const int idx0 = juce::jlimit(minIdx, maxIdx, (int)std::floor(clampedPos));
                const int idx1 = juce::jmin(idx0 + 1, maxIdx);
                const float frac = (float)(clampedPos - (double)idx0);
                const float invFrac = 1.0f - frac;

                const float sL = (inL[idx0] * invFrac + inL[idx1] * frac) * chopPreview.gain * chopPreview.envGain * endRamp;
                const float sR = (inR[idx0] * invFrac + inR[idx1] * frac) * chopPreview.gain * chopPreview.envGain * endRamp;

                if (outR != nullptr)
                {
                    outL[i] += sL;
                    outR[i] += sR;
                }
                else
                {
                    outL[i] += (sL + sR) * 0.5f;
                }

                chopPreview.samplePosition += chopPreview.pitchRatio;
            }

            chopPreviewSamplePos.store(
                juce::jlimit<int64_t>(0, (int64_t)totalLen, (int64_t)std::llround(chopPreview.samplePosition)),
                std::memory_order_relaxed);
        }
    }
}

} // namespace mmg
