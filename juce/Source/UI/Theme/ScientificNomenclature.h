/*
  ==============================================================================

    ScientificNomenclature.h

    Canonical single-source lookup for Apollo short scientific DSP labels,
    parameter keys, units, group badges, accent colors, and plain-English
    hover tooltips across Synth, Audio/Neural Stem, and FX Chain controls.

    Pure ASCII source (MSVC-safe); Unicode display glyphs are constructed at
    runtime via juce::String::fromUTF8 helpers.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>

#include <array>
#include <cstddef>
#include <cstring>

namespace UI
{
namespace SciTerms
{

//==============================================================================
// Pure-ASCII UTF-8 Unicode Glyph Helpers
//==============================================================================

inline juce::String symPhase()     { return juce::String::fromUTF8("\xC3\x98"); } // U+00D8 (Latin O with stroke)
inline juce::String symDelta()     { return juce::String::fromUTF8("\xCE\x94"); } // U+0394 (Greek capital Delta)
inline juce::String symCents()     { return juce::String::fromUTF8("\xC2\xA2"); } // U+00A2 (Cent sign)
inline juce::String symBeta()      { return juce::String::fromUTF8("\xCE\xB2"); } // U+03B2 (Greek small beta)
inline juce::String symArrow()     { return juce::String::fromUTF8("\xE2\x86\x92"); } // U+2192 (Rightwards arrow)
inline juce::String symDegree()    { return juce::String::fromUTF8("\xC2\xB0"); } // U+00B0 (Degree sign)
inline juce::String symPlusMinus() { return juce::String::fromUTF8("\xC2\xB1"); } // U+00B1 (Plus-minus sign)
inline juce::String symInfinity()  { return juce::String::fromUTF8("\xE2\x88\x9E"); } // U+221E (Infinity)
inline juce::String symTimes()     { return juce::String::fromUTF8("\xC3\x97"); } // U+00D7 (Multiplication sign)
inline juce::String symMidDot()    { return juce::String::fromUTF8("\xC2\xB7"); } // U+00B7 (Middle dot)

//==============================================================================
// Canonical Group Accent Palette (ARGB)
//==============================================================================

namespace Accents
{
    inline constexpr juce::uint32 kOsc   = 0xFFFFB74D; // Warm amber (mpcAmber)
    inline constexpr juce::uint32 kVcf   = 0xFF38BDF8; // Cyan-blue
    inline constexpr juce::uint32 kEnv   = 0xFF66BB6A; // Envelope green (categoryStrings)
    inline constexpr juce::uint32 kLfo   = 0xFFB388FF; // Modulation violet (categorySynths)
    inline constexpr juce::uint32 kStem  = 0xFF00D4AA; // Studio stem teal (mpcAccent)
    inline constexpr juce::uint32 kClip  = 0xFFFF5252; // Clipper coral-red
    inline constexpr juce::uint32 kTran  = 0xFFAEEA00; // Transient lime
    inline constexpr juce::uint32 kCmp   = 0xFFFFC35F; // Compressor gold
    inline constexpr juce::uint32 kLim   = 0xFFF5E060; // Limiter yellow
    inline constexpr juce::uint32 kMs    = 0xFF26C6DA; // Mid/Side cyan
    inline constexpr juce::uint32 kXover = 0xFFAB47BC; // Multiband crossover purple
    inline constexpr juce::uint32 kEq    = 0xFF4FC3F7; // EQ sky blue
    inline constexpr juce::uint32 kSat   = 0xFFFF7043; // Saturation warm orange
    inline constexpr juce::uint32 kRev   = 0xFF7E57C2; // Reverb deep violet
    inline constexpr juce::uint32 kDly   = 0xFF29B6F6; // Delay azure
    inline constexpr juce::uint32 kChr   = 0xFFF48FB1; // Chorus rose
    inline constexpr juce::uint32 kFlt   = 0xFF38BDF8; // Filter cyan-blue
}

//==============================================================================
// Canonical Control Nomenclature Specification
//==============================================================================

struct ControlSpec
{
    const char* shortLabel;
    const char* paramKey;
    const char* unit;
    const char* tooltip;
    const char* groupBadge;
    juce::uint32 accentArgb;
};

//==============================================================================
// Synth Control Specs
//==============================================================================

inline constexpr ControlSpec kSynthOsc {
    "OSC", "osc", "",
    "Oscillator / sound generator section (waveform, harmonics, sub, and synthesis voice).",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthWave {
    "WAVE", "osc1Wave", "",
    "Primary oscillator waveform shape (Sine, Triangle, Sawtooth, or Pulse/Square).",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthOsc2 {
    "OSC2", "osc2Mix", "%",
    "Secondary oscillator waveform and blend level relative to Oscillator 1.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthDet {
    "DET", "osc2DetuneCents", "cents",
    "Fine detune of Oscillator 2 in cents (-50 to +50) for warm analog chorus thickness.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthSemi {
    "SEMI", "osc2SemitoneOffset", "st",
    "Coarse pitch offset of Oscillator 2 in semitones (-24 to +24) for fifths or octave layering.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthPw {
    "PW %", "osc1PulseWidth", "%",
    "Pulse-width duty cycle (10% to 90%) controlling hollow, nasal, or reed-like timbre.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthSubDb {
    "SUB dB", "subSineMix", "dB",
    "Sub-oscillator (-1 octave pure sine) blend level for solid low-end weight.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthFmBeta {
    "FM b", "fmMod1BaseIndex", "",
    "FM modulation index (beta): controls electric-piano tine brightness and harmonic complexity.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthFmRatio {
    "FM r", "fmMod1Ratio", "",
    "FM modulator-to-carrier frequency ratio determining harmonic or bell-like overtones.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthPick {
    "PICK %", "wgPickPosition", "%",
    "Karplus-Strong waveguide pluck position along the string (near bridge vs. center).",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthT60 {
    "T60 s", "wgT60Sec", "s",
    "Physical string decay time in seconds to -60 dB.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthFormant {
    "F1/F2 Hz", "formantF1Hz", "Hz",
    "Parallel vocal and string formant filter center frequencies for ensemble resonance.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthDropSt {
    "DROP st", "pitchDropSemitones", "st",
    "Pitch-envelope drop in semitones for 808 sub-bass and kick drum transient punch.",
    "OSC", Accents::kOsc
};
inline constexpr ControlSpec kSynthVcf {
    "VCF", "filterType", "",
    "Voltage-controlled filter topology: 24 dB/oct Low-Pass, 12 dB/oct High-Pass, or Band-Pass.",
    "VCF", Accents::kVcf
};
inline constexpr ControlSpec kSynthFc {
    "Fc Hz", "filterCutoffHz", "Hz",
    "Filter cutoff frequency controlling overall brightness and spectral ceiling.",
    "VCF", Accents::kVcf
};
inline constexpr ControlSpec kSynthQ {
    "Q", "filterResonance", "",
    "Filter resonance peak emphasis right around the cutoff frequency.",
    "VCF", Accents::kVcf
};
inline constexpr ControlSpec kSynthDrvDb {
    "DRV dB", "filterDrive", "dB",
    "Pre-filter analog saturation drive adding harmonic warmth and grit.",
    "VCF", Accents::kVcf
};
inline constexpr ControlSpec kSynthEnvToFc {
    "ENV->Fc", "filterEnvDepthHz", "%",
    "Filter envelope modulation depth sweeping cutoff frequency on each note.",
    "VCF", Accents::kVcf
};
inline constexpr ControlSpec kSynthKeyTrack {
    "KEY %", "filterKeyTrack", "%",
    "Keyboard tracking: opens filter cutoff proportionally as you play higher MIDI notes.",
    "VCF", Accents::kVcf
};
inline constexpr ControlSpec kSynthEnvA {
    "ENV A", "ampAttackSec", "s",
    "Amplitude envelope attack time: how quickly the note fades in after key press.",
    "ENV", Accents::kEnv
};
inline constexpr ControlSpec kSynthEnvD {
    "ENV D", "ampDecaySec", "s",
    "Amplitude envelope decay time from initial peak down to the sustain level.",
    "ENV", Accents::kEnv
};
inline constexpr ControlSpec kSynthEnvS {
    "ENV S", "ampSustain", "%",
    "Amplitude envelope sustain level held while a MIDI key remains pressed.",
    "ENV", Accents::kEnv
};
inline constexpr ControlSpec kSynthEnvR {
    "ENV R", "ampReleaseSec", "s",
    "Amplitude envelope release tail duration after note-off.",
    "ENV", Accents::kEnv
};
inline constexpr ControlSpec kSynthLfoHz {
    "LFO Hz", "vibratoRateHz", "Hz",
    "Low-frequency oscillator rate in Hz for vibrato, tremolo, or filter motion.",
    "LFO", Accents::kLfo
};
inline constexpr ControlSpec kSynthModPct {
    "MOD %", "defaultSynthLfoDepth", "%",
    "LFO modulation depth controlling intensity of pitch, filter, or amplitude motion.",
    "LFO", Accents::kLfo
};
inline constexpr ControlSpec kSynthGlideMs {
    "GLIDE ms", "glideMs", "ms",
    "Portamento pitch glide time in milliseconds between consecutive legato notes.",
    "MOD", Accents::kLfo
};
inline constexpr ControlSpec kSynthVelToVca {
    "VEL->VCA", "velocityToFilter", "%",
    "MIDI velocity sensitivity controlling dynamic loudness and filter brightness response.",
    "MOD", Accents::kLfo
};
inline constexpr ControlSpec kSynthBreath {
    "BRTH %", "breath", "%",
    "Air, bow noise, and acoustic transient breath character blend.",
    "MOD", Accents::kLfo
};
inline constexpr ControlSpec kSynthSpace {
    "SPC %", "space", "%",
    "Built-in stereo micro-ambience, diffuser depth, and chorus width.",
    "MOD", Accents::kLfo
};

//==============================================================================
// Audio & Neural Stem Track Specs
//==============================================================================

inline constexpr ControlSpec kStemGainDb {
    "GAIN dB", "clipGainDb", "dB",
    "Non-destructive pre-FX clip gain (-24 to +24 dB) to lift quiet neural stems or tame hot audio.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemTrimDb {
    "TRIM dB", "gainTrimDb", "dB",
    "Pre-fader track playback trim (-24 to +24 dB) applied before HPF/LPF and insert FX.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemLufs {
    "LUFS", "approxLufs", "LUFS",
    "Estimated integrated stem loudness (target -16 to -14 LUFS for balanced studio mixing).",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemNorm16 {
    "NORM -16", "autoNormalize16", "LUFS",
    "One-click non-destructive normalize: sets Clip Gain to target -16 LUFS while capping peaks safely.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemPkDbfs {
    "PK dBFS", "peakDbfs", "dBFS",
    "Live stereo peak meter in dBFS (turns red above -0.5 dBFS to warn of digital clipping).",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemHpfFc {
    "HPF Fc", "hpfCutoffHz", "Hz",
    "Continuous 2nd-order high-pass filter cutoff (Off or 20 to 2000 Hz) to clean sub-bass rumble.",
    "STEM", Accents::kVcf
};
inline constexpr ControlSpec kStemLpfFc {
    "LPF Fc", "lpfCutoffHz", "Hz",
    "Continuous 2nd-order low-pass filter cutoff (400 Hz to 20 kHz / Off) to smooth harsh highs.",
    "STEM", Accents::kVcf
};
inline constexpr ControlSpec kStemPhase {
    "PHASE", "phaseInvert", "",
    "Invert audio track polarity (180-degree phase flip) to resolve phase cancellation between stems.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemFadeIn {
    "FIN ms", "fadeInSeconds", "ms",
    "Non-destructive clip fade-in ramp duration in milliseconds for click-free starts.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemFadeOut {
    "FOUT ms", "fadeOutSeconds", "ms",
    "Non-destructive clip fade-out ramp duration in milliseconds for smooth tails.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemPan {
    "PAN", "pan", "",
    "Equal-power stereo pan position from Left (L100) through Center (C) to Right (R100).",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemLoop {
    "LOOP", "clipLoopEnabled", "",
    "Non-destructive Looplet toggle: repeats the selected Start..End region seamlessly with de-click crossfade.",
    "STEM", Accents::kStem
};
inline constexpr ControlSpec kStemRev {
    "REV", "clipReverse", "",
    "Non-destructive clip reverse playback (reads audio backward without modifying source WAV).",
    "STEM", Accents::kStem
};

//==============================================================================
// FX Chain Module & Parameter Specs
//==============================================================================

inline constexpr ControlSpec kFxClip {
    "CLIP", "fx_clipper", "",
    "Peak Clipper / Waveshaper: shaves transients cleanly for punch and loudness with Delta audition.",
    "DYN", Accents::kClip
};
inline constexpr ControlSpec kFxClipDrvDb {
    "DRV dB", "drive_db", "dB",
    "Input drive pushed into the clipper ceiling (0 to +24 dB) for louder perceived punch.",
    "CLIP", Accents::kClip
};
inline constexpr ControlSpec kFxClipCeil {
    "CEIL", "ceiling_db", "dBFS",
    "Maximum peak ceiling (-12 to 0 dBFS) where clipping or limiting engages.",
    "CLIP", Accents::kClip
};
inline constexpr ControlSpec kFxClipKnee {
    "KNEE %", "knee", "%",
    "Clipping curve transition from transparent hard-clip (0%) to warm rounded soft-clip (100%).",
    "CLIP", Accents::kClip
};
inline constexpr ControlSpec kFxClipDelta {
    "DELTA", "delta_mode", "",
    "Delta audition: solo ONLY the clipped peaks and harmonic difference removed from the dry signal.",
    "CLIP", Accents::kClip
};
inline constexpr ControlSpec kFxTran {
    "TRAN", "fx_transient", "",
    "Transient Shaper: independently enhance or soften drum/instrument attack snap and sustain tail.",
    "DYN", Accents::kTran
};
inline constexpr ControlSpec kFxTranAtkDb {
    "ATK dB", "attack_db", "dB",
    "Transient attack boost or cut (-15 to +15 dB) for crisper drum punch or softer pad onset.",
    "TRAN", Accents::kTran
};
inline constexpr ControlSpec kFxTranSusDb {
    "SUS dB", "sustain_db", "dB",
    "Sustain body/tail boost or tighten (-15 to +15 dB) for roomier decay or tighter gating.",
    "TRAN", Accents::kTran
};
inline constexpr ControlSpec kFxTranScHz {
    "SC Hz", "sc_hpf_hz", "Hz",
    "Internal sidechain high-pass filter (20 to 500 Hz) so sub-bass does not misfire transient detection.",
    "TRAN", Accents::kTran
};
inline constexpr ControlSpec kFxTranSensMs {
    "SENS ms", "sensitivity_ms", "ms",
    "Fast envelope detector window (1 to 30 ms) governing transient detection responsiveness.",
    "TRAN", Accents::kTran
};
inline constexpr ControlSpec kFxMs {
    "M/S", "fx_ms", "",
    "Mid/Side Stereo Utility: shape stereo width, independent Mid/Side levels, and bass-mono crossover.",
    "M/S", Accents::kMs
};
inline constexpr ControlSpec kFxMsWid {
    "WID %", "width", "%",
    "Stereo width (0% = mono sum, 100% = unity stereo, 200% = emphasized side image).",
    "M/S", Accents::kMs
};
inline constexpr ControlSpec kFxMsMidDb {
    "MID dB", "mid_gain", "dB",
    "Independent center (Mid / L+R) channel gain (-12 to +12 dB).",
    "M/S", Accents::kMs
};
inline constexpr ControlSpec kFxMsSideDb {
    "SIDE dB", "side_gain", "dB",
    "Independent stereo difference (Side / L-R) channel gain (-12 to +12 dB).",
    "M/S", Accents::kMs
};
inline constexpr ControlSpec kFxXover {
    "XOVER", "fx_multiband", "",
    "3-Band Linkwitz-Riley Crossover: split Low, Mid, and High bands with independent level and solo.",
    "FX", Accents::kXover
};
inline constexpr ControlSpec kFxXloHz {
    "XLO Hz", "xo1_hz", "Hz",
    "Low-to-Mid crossover split frequency (60 to 500 Hz) separating sub/bass from midrange body.",
    "XOVER", Accents::kXover
};
inline constexpr ControlSpec kFxXhiHz {
    "XHI Hz", "xo2_hz", "Hz",
    "Mid-to-High crossover split frequency (1 to 8 kHz) separating presence from top-end air.",
    "XOVER", Accents::kXover
};
inline constexpr ControlSpec kFxEq {
    "EQ", "fx_eq", "",
    "3-Band Parametric Equalizer: sculpt low-end weight, midrange clarity, and high-frequency air.",
    "FX", Accents::kEq
};
inline constexpr ControlSpec kFxCmp {
    "CMP", "fx_compressor", "",
    "Dynamic Range Compressor: control peaks, glue grooves, and add punch with makeup gain.",
    "DYN", Accents::kCmp
};
inline constexpr ControlSpec kFxSat {
    "SAT", "fx_saturation", "",
    "Analog Tape / Tube Saturator: enrich harmonics with drive, tilt tone, and parallel wet blend.",
    "FX", Accents::kSat
};
inline constexpr ControlSpec kFxLim {
    "LIM", "fx_limiter", "",
    "Brickwall Peak Limiter: maximize loudness while preventing output peaks from exceeding ceiling.",
    "DYN", Accents::kLim
};
inline constexpr ControlSpec kFxRev {
    "REV", "fx_reverb", "",
    "Stereo Room / Plate Reverb: add spatial depth with room size, decay, HF damping, and pre-delay.",
    "FX", Accents::kRev
};
inline constexpr ControlSpec kFxDly {
    "DLY", "fx_delay", "",
    "Stereo Feedback Delay: rhythmic echoes with wet high-pass/low-pass band limiting.",
    "FX", Accents::kDly
};
inline constexpr ControlSpec kFxChr {
    "CHR", "fx_chorus", "",
    "Stereo Chorus: lush pitch-modulated widening with LFO rate, depth, and wet mix.",
    "FX", Accents::kChr
};
inline constexpr ControlSpec kFxFlt {
    "FLT", "fx_filter", "",
    "Insert Resonant Filter: shape frequency content with cutoff, Q resonance, and dry/wet mix.",
    "FX", Accents::kFlt
};

//==============================================================================
// Master Lookup Table & Helpers
//==============================================================================

inline constexpr ControlSpec kAllSpecs[] = {
    // Synth (29)
    kSynthOsc, kSynthWave, kSynthOsc2, kSynthDet, kSynthSemi,
    kSynthPw, kSynthSubDb, kSynthFmBeta, kSynthFmRatio, kSynthPick,
    kSynthT60, kSynthFormant, kSynthDropSt, kSynthVcf, kSynthFc,
    kSynthQ, kSynthDrvDb, kSynthEnvToFc, kSynthKeyTrack, kSynthEnvA,
    kSynthEnvD, kSynthEnvS, kSynthEnvR, kSynthLfoHz, kSynthModPct,
    kSynthGlideMs, kSynthVelToVca, kSynthBreath, kSynthSpace,
    // Audio Stem (13)
    kStemGainDb, kStemTrimDb, kStemLufs, kStemNorm16, kStemPkDbfs,
    kStemHpfFc, kStemLpfFc, kStemPhase, kStemFadeIn, kStemFadeOut,
    kStemPan, kStemLoop, kStemRev,
    // FX (25)
    kFxClip, kFxClipDrvDb, kFxClipCeil, kFxClipKnee, kFxClipDelta,
    kFxTran, kFxTranAtkDb, kFxTranSusDb, kFxTranScHz, kFxTranSensMs,
    kFxMs, kFxMsWid, kFxMsMidDb, kFxMsSideDb, kFxXover,
    kFxXloHz, kFxXhiHz, kFxEq, kFxCmp, kFxSat,
    kFxLim, kFxRev, kFxDly, kFxChr, kFxFlt
};

inline constexpr std::size_t specCount() noexcept
{
    return sizeof(kAllSpecs) / sizeof(kAllSpecs[0]);
}

inline const ControlSpec* findSpecByKey(const char* paramKey) noexcept
{
    if (paramKey == nullptr || *paramKey == '\0')
        return nullptr;

    for (const auto& spec : kAllSpecs)
    {
        if (std::strcmp(spec.paramKey, paramKey) == 0)
            return &spec;
    }
    return nullptr;
}

inline const ControlSpec* findSpecByLabel(const char* shortLabel) noexcept
{
    if (shortLabel == nullptr || *shortLabel == '\0')
        return nullptr;

    for (const auto& spec : kAllSpecs)
    {
        if (std::strcmp(spec.shortLabel, shortLabel) == 0)
            return &spec;
    }
    return nullptr;
}

inline juce::Colour accentColour(const ControlSpec& spec) noexcept
{
    return juce::Colour(spec.accentArgb);
}

inline juce::String tooltipFor(const char* paramKey, const char* fallback = "")
{
    if (const auto* spec = findSpecByKey(paramKey))
        return juce::String(spec->tooltip);
    return fallback != nullptr ? juce::String(fallback) : juce::String();
}

/** Format a control's display label with crisp Unicode scientific glyphs while keeping source pure ASCII. */
inline juce::String displayLabel(const ControlSpec& spec)
{
    const juce::String raw(spec.shortLabel);
    if (raw == "PHASE")
        return symPhase();
    if (raw == "DELTA")
        return symDelta();
    if (raw == "DET")
        return "DET " + symCents();
    if (raw == "FM b")
        return "FM " + symBeta();
    if (raw == "ENV->Fc")
        return "ENV" + symArrow() + "Fc";
    if (raw == "VEL->VCA")
        return "VEL" + symArrow() + "VCA";
    return raw;
}

inline juce::String displayLabelForKey(const char* paramKey, const char* fallback = "")
{
    if (const auto* spec = findSpecByKey(paramKey))
        return displayLabel(*spec);
    return fallback != nullptr ? juce::String(fallback) : juce::String();
}

} // namespace SciTerms
} // namespace UI
