#include "LevelMeter.h"
#include "../Theme/ColourScheme.h"
#include <algorithm>
#include <cmath>

namespace UI
{
    namespace
    {
        constexpr float kMeterSilenceLinear = 0.0005f;
        const juce::Colour kMeterGreen(0xFF2ECC71);
        const juce::Colour kMeterAmber(0xFFFFB74D);
        const juce::Colour kMeterRed(0xFFFF3B30);
        const juce::Colour kClipIdleBg(0xFF2A1818);
        const juce::Colour kClipActiveRed(0xFFFF2A2A);
    }

    LevelMeter::LevelMeter()
    {
        setTooltip("Stereo L/R Level Meter (click to reset peak & clip)");
    }

    LevelMeter::~LevelMeter() = default;

    float LevelMeter::sanitizeLevel(float value) noexcept
    {
        if (!std::isfinite(value) || value <= 0.0f)
            return 0.0f;
        return value;
    }

    float LevelMeter::linearToMeterNorm(float linear) noexcept
    {
        if (!std::isfinite(linear) || linear <= 1.0e-4f)
            return 0.0f;
        const float db = juce::jlimit(kMinDb, 0.0f, 20.0f * std::log10(linear));
        return juce::jlimit(0.0f, 1.0f, (db - kMinDb) / (0.0f - kMinDb));
    }

    float LevelMeter::decayLinearByDb(float linear, float dbDrop) noexcept
    {
        if (linear <= kMeterSilenceLinear || dbDrop <= 0.0f)
            return linear <= kMeterSilenceLinear ? 0.0f : linear;

        const float factor = std::pow(10.0f, -dbDrop * 0.05f);
        const float decayed = linear * factor;
        return decayed < kMeterSilenceLinear ? 0.0f : decayed;
    }

    void LevelMeter::setLevel(float level)
    {
        setStereoLevels(level, level, level, level);
    }

    void LevelMeter::setStereoLevels(const mmg::StereoMeterLevels& levels)
    {
        setStereoLevels(levels.rmsL, levels.rmsR, levels.peakL, levels.peakR);
    }

    void LevelMeter::setStereoLevels(float rmsL, float rmsR, float peakL, float peakR)
    {
        const float safeRmsL = sanitizeLevel(rmsL);
        const float safeRmsR = sanitizeLevel(rmsR);
        const float safePeakL = sanitizeLevel(peakL);
        const float safePeakR = sanitizeLevel(peakR);

        targetRmsL = safeRmsL;
        targetRmsR = safeRmsR;

        bool changed = false;

        // Instant attack on RMS bars
        if (safeRmsL > currentRmsL)
        {
            currentRmsL = safeRmsL;
            changed = true;
        }
        if (safeRmsR > currentRmsR)
        {
            currentRmsR = safeRmsR;
            changed = true;
        }

        // Peak-hold update (holds peak for kPeakHoldSeconds before ballistic release)
        const float effectivePeakL = juce::jmax(safePeakL, safeRmsL);
        const float effectivePeakR = juce::jmax(safePeakR, safeRmsR);

        if (effectivePeakL >= peakHoldL && effectivePeakL > kMeterSilenceLinear)
        {
            peakHoldL = effectivePeakL;
            peakHoldTimerL = kPeakHoldSeconds;
            changed = true;
        }
        if (effectivePeakR >= peakHoldR && effectivePeakR > kMeterSilenceLinear)
        {
            peakHoldR = effectivePeakR;
            peakHoldTimerR = kPeakHoldSeconds;
            changed = true;
        }

        // Latched clip indicator (>= 1.0 linear / 0.0 dBFS)
        if (safePeakL >= kClipThresholdLinear && !clippedL)
        {
            clippedL = true;
            changed = true;
        }
        if (safePeakR >= kClipThresholdLinear && !clippedR)
        {
            clippedR = true;
            changed = true;
        }

        if (changed && isShowing())
            repaint();
    }

    void LevelMeter::stepBallistics(float dtSeconds)
    {
        const float dt = juce::jlimit(0.0f, 0.25f, std::isfinite(dtSeconds) ? dtSeconds : 0.0f);
        if (dt <= 0.0f)
            return;

        const float prevRmsL = currentRmsL;
        const float prevRmsR = currentRmsR;
        const float prevPeakL = peakHoldL;
        const float prevPeakR = peakHoldR;

        const float dbDrop = kDecayDbPerSecond * dt;

        // Smooth release for RMS bars toward target
        if (currentRmsL > targetRmsL)
            currentRmsL = juce::jmax(targetRmsL, decayLinearByDb(currentRmsL, dbDrop));
        else
            currentRmsL = targetRmsL;

        if (currentRmsR > targetRmsR)
            currentRmsR = juce::jmax(targetRmsR, decayLinearByDb(currentRmsR, dbDrop));
        else
            currentRmsR = targetRmsR;

        if (currentRmsL < kMeterSilenceLinear) currentRmsL = 0.0f;
        if (currentRmsR < kMeterSilenceLinear) currentRmsR = 0.0f;

        // Peak-hold countdown and decay
        if (peakHoldTimerL > 0.0f)
            peakHoldTimerL = juce::jmax(0.0f, peakHoldTimerL - dt);
        else if (peakHoldL > 0.0f)
            peakHoldL = juce::jmax(currentRmsL, decayLinearByDb(peakHoldL, dbDrop));

        if (peakHoldTimerR > 0.0f)
            peakHoldTimerR = juce::jmax(0.0f, peakHoldTimerR - dt);
        else if (peakHoldR > 0.0f)
            peakHoldR = juce::jmax(currentRmsR, decayLinearByDb(peakHoldR, dbDrop));

        if (peakHoldL < kMeterSilenceLinear) peakHoldL = 0.0f;
        if (peakHoldR < kMeterSilenceLinear) peakHoldR = 0.0f;

        const bool visualChanged =
            (std::abs(prevRmsL - currentRmsL) > 1.0e-5f)
            || (std::abs(prevRmsR - currentRmsR) > 1.0e-5f)
            || (std::abs(prevPeakL - peakHoldL) > 1.0e-5f)
            || (std::abs(prevPeakR - peakHoldR) > 1.0e-5f);

        if (visualChanged && isShowing())
            repaint();
    }

    void LevelMeter::clearClip() noexcept
    {
        const bool wasClipped = clippedL || clippedR;
        clippedL = false;
        clippedR = false;
        if (wasClipped)
        {
            if (isShowing())
                repaint();
            if (onClipCleared)
                onClipCleared();
        }
    }

    void LevelMeter::clearPeakAndClip() noexcept
    {
        const bool wasActive = clippedL || clippedR || peakHoldL > 0.0f || peakHoldR > 0.0f;
        peakHoldL = 0.0f;
        peakHoldR = 0.0f;
        peakHoldTimerL = 0.0f;
        peakHoldTimerR = 0.0f;
        clippedL = false;
        clippedR = false;
        if (wasActive)
        {
            if (isShowing())
                repaint();
            if (onClipCleared)
                onClipCleared();
        }
    }

    void LevelMeter::reset() noexcept
    {
        targetRmsL = 0.0f;
        targetRmsR = 0.0f;
        currentRmsL = 0.0f;
        currentRmsR = 0.0f;
        peakHoldL = 0.0f;
        peakHoldR = 0.0f;
        peakHoldTimerL = 0.0f;
        peakHoldTimerR = 0.0f;
        clippedL = false;
        clippedR = false;
        if (isShowing())
            repaint();
    }

    void LevelMeter::mouseDown(const juce::MouseEvent& event)
    {
        juce::ignoreUnused(event);
        const bool wasActive = clippedL || clippedR || peakHoldL > 0.0f || peakHoldR > 0.0f;
        clearPeakAndClip();
        if (!wasActive && onClipCleared)
            onClipCleared();
    }

    void LevelMeter::paintChannelBar(juce::Graphics& g,
                                     juce::Rectangle<float> barBounds,
                                     juce::Rectangle<float> clipBounds,
                                     float rmsLinear,
                                     float peakHoldLinear,
                                     bool clipped) const
    {
        // Top clip latch LED
        g.setColour(clipped ? kClipActiveRed : kClipIdleBg);
        g.fillRect(clipBounds);

        // Bar well background
        g.setColour(juce::Colours::black.withAlpha(0.55f));
        g.fillRect(barBounds);

        const float barHeight = barBounds.getHeight();
        if (barHeight <= 1.0f)
            return;

        const float amberNorm = (kAmberThresholdDb - kMinDb) / (0.0f - kMinDb); // 0.80 (-12 dB)
        const float redNorm   = (kRedThresholdDb - kMinDb) / (0.0f - kMinDb);   // 0.95 (-3 dB)

        const float normRms = linearToMeterNorm(rmsLinear);
        if (normRms > 0.004f)
        {
            const float bottom = barBounds.getBottom();
            const float x = barBounds.getX();
            const float w = barBounds.getWidth();

            // Green segment: 0 .. min(normRms, amberNorm)
            const float greenTop = juce::jmin(normRms, amberNorm);
            if (greenTop > 0.0f)
            {
                const float h = barHeight * greenTop;
                g.setColour(kMeterGreen);
                g.fillRect(x, bottom - h, w, h);
            }

            // Amber segment: amberNorm .. min(normRms, redNorm)
            if (normRms > amberNorm)
            {
                const float amberTop = juce::jmin(normRms, redNorm);
                const float yTop = bottom - barHeight * amberTop;
                const float yBot = bottom - barHeight * amberNorm;
                g.setColour(kMeterAmber);
                g.fillRect(x, yTop, w, juce::jmax(1.0f, yBot - yTop));
            }

            // Red segment: redNorm .. normRms
            if (normRms > redNorm)
            {
                const float yTop = bottom - barHeight * normRms;
                const float yBot = bottom - barHeight * redNorm;
                g.setColour(kMeterRed);
                g.fillRect(x, yTop, w, juce::jmax(1.0f, yBot - yTop));
            }
        }

        // Peak-hold cap
        const float normPeak = linearToMeterNorm(peakHoldLinear);
        if (normPeak > 0.004f)
        {
            const float peakY = juce::jlimit(barBounds.getY(),
                                             barBounds.getBottom() - 2.0f,
                                             barBounds.getBottom() - barHeight * normPeak);
            juce::Colour peakColour = juce::Colours::white.withAlpha(0.92f);
            if (normPeak > redNorm || clipped)
                peakColour = kMeterRed;
            else if (normPeak > amberNorm)
                peakColour = kMeterAmber;

            g.setColour(peakColour);
            g.fillRect(barBounds.getX(), peakY, barBounds.getWidth(), 2.0f);
        }
    }

    void LevelMeter::paint(juce::Graphics& g)
    {
        auto bounds = getLocalBounds().toFloat();
        if (bounds.getWidth() < 4.0f || bounds.getHeight() < 10.0f)
            return;

        // Outer meter housing
        g.setColour(AppColours::surfaceSunken);
        g.fillRoundedRectangle(bounds, 2.0f);
        g.setColour(AppColours::borderSubtle);
        g.drawRoundedRectangle(bounds.reduced(0.5f), 2.0f, 1.0f);

        auto inner = bounds.reduced(1.5f);
        const float clipHeight = juce::jmin(5.0f, inner.getHeight() * 0.10f);
        auto clipRow = inner.removeFromTop(clipHeight);
        inner.removeFromTop(1.5f);

        const float gap = inner.getWidth() >= 10.0f ? 2.0f : 1.0f;
        const float chWidth = juce::jmax(1.0f, (inner.getWidth() - gap) * 0.5f);

        auto leftClip  = clipRow.withWidth(chWidth);
        auto rightClip = clipRow.withLeft(clipRow.getRight() - chWidth);
        auto leftBar   = inner.withWidth(chWidth);
        auto rightBar  = inner.withLeft(inner.getRight() - chWidth);

        paintChannelBar(g, leftBar, leftClip, currentRmsL, peakHoldL, clippedL);
        paintChannelBar(g, rightBar, rightClip, currentRmsR, peakHoldR, clippedR);
    }

    void LevelMeter::resized()
    {
    }
}
