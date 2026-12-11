/*
  ==============================================================================

    MixerFaderLaw.h

    Pure header-only logarithmic dB fader taper, gain conversion, and ASCII
    formatting utilities for Apollo's Pro Studio Mixer (-inf to +12.0 dB).

    3-segment analytically invertible console taper (norm p in [0.0, 1.0]):
      - p in [0.00, 0.02]: linear amplitude fade 0.0 -> 0.001 (-inf to -60 dB)
      - p in [0.02, 0.75]: linear in dB -60.0 dB -> 0.0 dB (unity at 0.75)
      - p in [0.75, 1.00]: linear in dB  0.0 dB -> +12.0 dB (+6 dB at 0.875)

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>

namespace UI
{
namespace MixerFaderLaw
{
    static constexpr float kMinGainDb           = -60.0f;
    static constexpr float kMaxGainDb           = 12.0f;
    static constexpr float kMaxLinearGain       = 3.9810717f; // 10^(12 / 20)
    static constexpr float kUnityNormalized     = 0.75f;
    static constexpr float kFadeFloorNormalized = 0.02f;
    static constexpr float kFadeFloorLinear     = 0.001f;     // 10^(-60 / 20)
    static constexpr float kNegInfDb            = -100.0f;
    static constexpr float kNegInfLinear        = 1.0e-5f;

    /** Convert dB to linear amplitude gain (clamped to [0.0, kMaxLinearGain]). */
    inline float dbToLinear(float db) noexcept
    {
        if (!std::isfinite(db) || db <= kNegInfDb)
            return 0.0f;
        if (db >= kMaxGainDb)
            return kMaxLinearGain;
        if (std::abs(db) <= 1.0e-7f)
            return 1.0f;
        return std::clamp(std::pow(10.0f, db * 0.05f), 0.0f, kMaxLinearGain);
    }

    /** Convert linear amplitude gain to dB (returns kNegInfDb for <= kNegInfLinear). */
    inline float linearToDb(float lin) noexcept
    {
        if (!std::isfinite(lin) || lin <= kNegInfLinear)
            return kNegInfDb;
        const float clamped = (std::min)(lin, kMaxLinearGain);
        if (std::abs(clamped - 1.0f) <= 1.0e-7f)
            return 0.0f;
        return 20.0f * std::log10(clamped);
    }

    /** Map normalized fader position [0.0, 1.0] to linear gain [0.0, kMaxLinearGain]. */
    inline float normalizedToLinear(float norm) noexcept
    {
        if (!std::isfinite(norm) || norm <= 0.0f)
            return 0.0f;
        if (norm >= 1.0f)
            return kMaxLinearGain;

        if (norm <= kFadeFloorNormalized)
            return kFadeFloorLinear * (norm / kFadeFloorNormalized);

        if (std::abs(norm - kUnityNormalized) <= 1.0e-7f)
            return 1.0f;

        if (norm < kUnityNormalized)
        {
            const float t = (norm - kFadeFloorNormalized) / (kUnityNormalized - kFadeFloorNormalized);
            const float db = kMinGainDb + (0.0f - kMinGainDb) * t;
            return dbToLinear(db);
        }

        const float t = (norm - kUnityNormalized) / (1.0f - kUnityNormalized);
        const float db = kMaxGainDb * t;
        return dbToLinear(db);
    }

    /** Exact inverse of normalizedToLinear: linear gain [0.0, kMaxLinearGain] -> [0.0, 1.0]. */
    inline float linearToNormalized(float lin) noexcept
    {
        if (!std::isfinite(lin) || lin <= 0.0f)
            return 0.0f;
        if (lin >= kMaxLinearGain)
            return 1.0f;
        if (std::abs(lin - 1.0f) <= 1.0e-7f)
            return kUnityNormalized;

        if (lin <= kFadeFloorLinear)
            return std::clamp(kFadeFloorNormalized * (lin / kFadeFloorLinear), 0.0f, kFadeFloorNormalized);

        const float db = 20.0f * std::log10(lin);
        if (db <= 0.0f)
        {
            const float t = (db - kMinGainDb) / (0.0f - kMinGainDb);
            return std::clamp(kFadeFloorNormalized + t * (kUnityNormalized - kFadeFloorNormalized),
                              kFadeFloorNormalized, kUnityNormalized);
        }

        const float t = db / kMaxGainDb;
        return std::clamp(kUnityNormalized + t * (1.0f - kUnityNormalized),
                          kUnityNormalized, 1.0f);
    }

    /** Map a dB value (-inf .. +12 dB) to normalized fader position [0.0, 1.0] (for scale ticks). */
    inline float dbToNormalized(float db) noexcept
    {
        if (!std::isfinite(db) || db <= kNegInfDb)
            return 0.0f;
        if (db >= kMaxGainDb)
            return 1.0f;
        if (std::abs(db) <= 1.0e-7f)
            return kUnityNormalized;
        if (db < kMinGainDb)
            return linearToNormalized(dbToLinear(db));
        if (db < 0.0f)
        {
            const float t = (db - kMinGainDb) / (0.0f - kMinGainDb);
            return std::clamp(kFadeFloorNormalized + t * (kUnityNormalized - kFadeFloorNormalized),
                              kFadeFloorNormalized, kUnityNormalized);
        }
        const float t = db / kMaxGainDb;
        return std::clamp(kUnityNormalized + t * (1.0f - kUnityNormalized),
                          kUnityNormalized, 1.0f);
    }

    /** Alias matching UI console scale callers. */
    inline float dbToNorm(float db) noexcept { return dbToNormalized(db); }
    inline float linearGainToNorm(float lin) noexcept { return linearToNormalized(lin); }
    inline float normToLinearGain(float norm) noexcept { return normalizedToLinear(norm); }

    /** Format a linear gain as a clean ASCII dB readout ("-inf", "-6.0 dB", "0.0 dB", "+6.0 dB", "+12.0 dB"). */
    inline juce::String formatDbLabel(float linearGain)
    {
        if (!std::isfinite(linearGain) || linearGain <= 1.0e-4f)
            return "-inf";

        const float clamped = (std::min)(linearGain, kMaxLinearGain);
        const float db = 20.0f * std::log10(clamped);
        const float rounded = std::round(db * 10.0f) * 0.1f;

        if (std::abs(rounded) < 0.05f)
            return "0.0 dB";
        if (rounded > 0.0f)
            return "+" + juce::String(rounded, 1) + " dB";
        return juce::String(rounded, 1) + " dB";
    }
} // namespace MixerFaderLaw
} // namespace UI
