#include "LevelMeter.h"
#include <cmath>

namespace UI
{
    LevelMeter::LevelMeter()
    {
        startTimerHz(60); // 60 FPS refresh
    }

    LevelMeter::~LevelMeter()
    {
        stopTimer();
    }

    void LevelMeter::setLevel(float level)
    {
        // Instant attack
        if (level > currentLevel)
            currentLevel = level;
        
        if (level > currentPeak)
            currentPeak = level;
    }

    void LevelMeter::timerCallback()
    {
        if (!isShowing())
            return;

        if (currentLevel <= 0.0005f && currentPeak <= 0.0005f)
        {
            if (currentLevel != 0.0f || currentPeak != 0.0f)
            {
                currentLevel = 0.0f;
                currentPeak = 0.0f;
                repaint();
            }
            return;
        }

        // Exponential decay (consistent with logarithmic -60..0 dB display across quiet mic levels)
        currentLevel *= 0.90f;
        currentPeak *= 0.96f;
        
        if (currentLevel < 0.0005f) currentLevel = 0.0f;
        if (currentPeak < 0.0005f) currentPeak = 0.0f;

        repaint();
    }

    void LevelMeter::paint(juce::Graphics& g)
    {
        auto bounds = getLocalBounds().toFloat();
        
        // Background
        g.setColour(juce::Colours::black.withAlpha(0.5f));
        g.fillRect(bounds);

        // Logarithmic dB scale (-60 dB .. 0 dB) so quiet vocal/mic signals are clearly visible
        auto linearToDbNorm = [](float linear) -> float
        {
            if (linear <= 1e-4f)
                return 0.0f;
            const float db = juce::jmax(-60.0f, 20.0f * std::log10(linear));
            return juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
        };

        const float normalizedLevel = linearToDbNorm(currentLevel);
        const float normalizedPeak = linearToDbNorm(currentPeak);
        const float totalHeight = bounds.getHeight();

        if (normalizedLevel > 0.004f)
        {
            const float meterHeight = totalHeight * normalizedLevel;
            g.setColour(juce::Colours::green);
            if (normalizedLevel > 0.85f) g.setColour(juce::Colours::orange);
            if (normalizedLevel > 0.96f) g.setColour(juce::Colours::red);
            g.fillRect(bounds.getX(), bounds.getBottom() - meterHeight, bounds.getWidth(), meterHeight);
        }

        if (normalizedPeak > 0.004f)
        {
            const float peakY = juce::jlimit(bounds.getY(), bounds.getBottom() - 2.0f,
                                             bounds.getBottom() - totalHeight * normalizedPeak);
            g.setColour(normalizedPeak > 0.96f ? juce::Colours::red : juce::Colours::white);
            g.fillRect(bounds.getX(), peakY, bounds.getWidth(), 2.0f);
        }
    }

    void LevelMeter::resized()
    {
    }
}
