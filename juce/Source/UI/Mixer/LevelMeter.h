#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_events/juce_events.h>
#include "../../Audio/AudioEngine.h"
#include <functional>

namespace UI
{
    /**
     * Studio-grade dual-channel stereo L/R level meter with:
     * - Logarithmic -60..0 dBFS scaling (green -> amber > -12 dB -> red > -3 dB)
     * - Independent L/R RMS bars and 1.5 s peak-hold caps with smooth ballistic decay
     * - Independent L/R clickable clip latch (>= 1.0 linear / 0.0 dBFS)
     * - Centralized 30 Hz ballistics stepping via stepBallistics(dtSeconds)
     * - Backward-compatible mono setLevel(float)
     */
    class LevelMeter : public juce::Component,
                       public juce::SettableTooltipClient
    {
    public:
        static constexpr float kMinDb = -60.0f;
        static constexpr float kAmberThresholdDb = -12.0f;
        static constexpr float kRedThresholdDb = -3.0f;
        static constexpr float kPeakHoldSeconds = 1.5f;
        static constexpr float kDecayDbPerSecond = 20.0f;
        static constexpr float kClipThresholdLinear = 1.0f;

        LevelMeter();
        ~LevelMeter() override;

        void paint(juce::Graphics& g) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent& event) override;

        /** Legacy mono update (feeds both L & R channels). */
        void setLevel(float level);

        /** Stereo L/R RMS and peak update (linear amplitude, 0.0 to 1.0+). */
        void setStereoLevels(float rmsL, float rmsR, float peakL, float peakR);

        /** Stereo L/R update from AudioEngine / AudioTrackEngine snapshot. */
        void setStereoLevels(const mmg::StereoMeterLevels& levels);

        /** Step RMS release and peak-hold decay ballistics (called at 30 Hz by MixerComponent). */
        void stepBallistics(float dtSeconds);

        bool isClipped() const noexcept { return clippedL || clippedR; }
        bool isLeftClipped() const noexcept { return clippedL; }
        bool isRightClipped() const noexcept { return clippedR; }
        void clearClip() noexcept;
        void clearPeakAndClip() noexcept;
        void reset() noexcept;

        float getDisplayedRmsL() const noexcept { return currentRmsL; }
        float getDisplayedRmsR() const noexcept { return currentRmsR; }
        float getPeakHoldL() const noexcept { return peakHoldL; }
        float getPeakHoldR() const noexcept { return peakHoldR; }
        float getMaxPeakHoldLinear() const noexcept { return juce::jmax(peakHoldL, peakHoldR); }

        std::function<void()> onClipCleared;

    private:
        static float sanitizeLevel(float value) noexcept;
        static float linearToMeterNorm(float linear) noexcept;
        static float decayLinearByDb(float linear, float dbDrop) noexcept;

        void paintChannelBar(juce::Graphics& g,
                             juce::Rectangle<float> barBounds,
                             juce::Rectangle<float> clipBounds,
                             float rmsLinear,
                             float peakHoldLinear,
                             bool clipped) const;

        float targetRmsL = 0.0f;
        float targetRmsR = 0.0f;
        float currentRmsL = 0.0f;
        float currentRmsR = 0.0f;

        float peakHoldL = 0.0f;
        float peakHoldR = 0.0f;
        float peakHoldTimerL = 0.0f;
        float peakHoldTimerR = 0.0f;

        bool clippedL = false;
        bool clippedR = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LevelMeter)
    };
}
