#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>
#include "LevelMeter.h"
#include "MixerFaderLaw.h"
#include <functional>

namespace UI
{
    /**
     * Dedicated right-docked Master Bus channel strip:
     * - "MASTER" accent header
     * - Single full-width clickable Peak Hold / Clip Reset button
     * - Master Mute (M) button
     * - Calibrated dB scale tick ruler (+12, +6, 0, -6, -12, -24, -48, -inf)
     * - Logarithmic dB fader (-inf .. +12 dB via MixerFaderLaw, double-click 0.0 dB)
     * - Wide stereo L/R LevelMeter with peak hold & clip latch
     * - Live fader dB value readout
     */
    class MasterChannelStrip : public juce::Component
    {
    public:
        MasterChannelStrip();
        ~MasterChannelStrip() override;

        void paint(juce::Graphics& g) override;
        void resized() override;

        // Controls access
        juce::Slider& getVolumeSlider() noexcept { return volumeSlider; }
        juce::ToggleButton& getMuteButton() noexcept { return muteButton; }
        LevelMeter& getLevelMeter() noexcept { return levelMeter; }
        const LevelMeter& getLevelMeter() const noexcept { return levelMeter; }

        // Master volume & mute state (linear gain 0.0 .. 3.9810717 [+12 dB])
        void setMasterVolumeLinear(float linearGain, juce::NotificationType notification = juce::dontSendNotification);
        float getMasterVolumeLinear() const noexcept;
        void setMasterMuted(bool muted, juce::NotificationType notification = juce::dontSendNotification);
        bool isMasterMuted() const noexcept { return muteButton.getToggleState(); }

        // Stereo metering & clip latch
        void updateStereoLevels(const mmg::StereoMeterLevels& levels);
        void updateStereoLevels(float rmsL, float rmsR, float peakL, float peakR);
        void stepMeterBallistics(float dtSeconds);
        bool isClipped() const noexcept { return levelMeter.isClipped(); }
        void clearClip() noexcept;

        // Readout / headless test helpers
        juce::String getDisplayedDbLabel() const { return dbLabel.getText(); }
        juce::String getDisplayedPeakDbLabel() const { return peakResetButton.getButtonText(); }
        bool isResetFeedbackActive() const noexcept { return resetDisplayHoldSec > 0.0f && !levelMeter.isClipped(); }
        void setFaderLinearGainForTest(float linearGain);
        void setMutedForTest(bool muted);
        void triggerClipResetClickForTest() { clearClip(); }

        // Callbacks
        std::function<void(float)> onMasterVolumeLinearChanged;
        std::function<void(bool)> onMasterMuteChanged;

    private:
        void updateDbReadout(float linearGain);
        void updatePeakAndClipUi();

        juce::Label headerLabel;
        juce::TextButton peakResetButton { "-inf" };
        juce::ToggleButton muteButton;
        juce::Slider volumeSlider;
        LevelMeter levelMeter;
        juce::Label dbLabel;

        juce::Rectangle<int> rulerBounds;
        float heldPeakLinear = 0.0f;
        float resetDisplayHoldSec = 0.0f;
        bool clearingClip = false;
        bool suppressCallbacks = false;

        juce::String lastPeakButtonText;
        juce::Colour lastPeakButtonBg;
        juce::Colour lastPeakButtonFg;
        bool peakButtonUiInitialized = false;

        static constexpr float kResetDisplayHoldSeconds = 0.25f;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MasterChannelStrip)
    };
}
