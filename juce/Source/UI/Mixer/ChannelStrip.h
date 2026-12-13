#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>
#include "LevelMeter.h"
#include "MixerFaderLaw.h"
#include <functional>

namespace UI
{
    class ChannelStrip : public juce::Component
    {
    public:
        enum class StripRole
        {
            Track = 0,
            AuxReturn = 1
        };

        class Listener
        {
        public:
            virtual ~Listener() = default;
            virtual void channelStripVolumeChanged(ChannelStrip*, float /*linearGain*/) {}
            virtual void channelStripSendChanged(ChannelStrip*, int /*busIndex*/, float /*level*/) {}
        };

        explicit ChannelStrip(const juce::String& trackName, StripRole role = StripRole::Track);
        ~ChannelStrip() override;

        void paint(juce::Graphics& g) override;
        void resized() override;
        void mouseDown(const juce::MouseEvent& event) override;

        // Accessors for controls
        juce::Slider& getVolumeSlider() { return volumeSlider; }
        juce::Slider& getPanSlider() { return panSlider; }
        juce::Slider& getWidthSlider() { return widthSlider; }
        juce::Slider& getSendASlider() { return sendASlider; }
        juce::Slider& getSendBSlider() { return sendBSlider; }
        juce::ToggleButton& getMuteButton() { return muteButton; }
        juce::ToggleButton& getSoloButton() { return soloButton; }
        LevelMeter& getLevelMeter() noexcept { return levelMeter; }
        const LevelMeter& getLevelMeter() const noexcept { return levelMeter; }

        // Logarithmic dB fader linear gain helpers (0.0 .. 3.9810717 [+12 dB])
        void setVolumeLinear(float linearGain, juce::NotificationType notification = juce::dontSendNotification);
        float getVolumeLinear() const noexcept;

        // Aux Send A (bus 0 = REV) and Send B (bus 1 = DLY) helpers (0.0 .. 1.0)
        void setSendLevel(int busIndex, float level, juce::NotificationType notification = juce::dontSendNotification);
        float getSendLevel(int busIndex) const noexcept;

        // Metering
        void updateLevel(float level);
        void updateStereoLevels(float rmsL, float rmsR, float peakL, float peakR);
        void updateStereoLevels(const mmg::StereoMeterLevels& levels);
        void stepMeterBallistics(float dtSeconds);

        // Identity & visual role
        void setName(const juce::String& newName);
        juce::String getStripName() const { return nameLabel.getText(); }
        void setIsAudioTrack(bool isAudio);
        bool isAudioTrack() const noexcept { return audioTrack; }
        void setInstrumentLabel(const juce::String& text);
        void setAccentColour(juce::Colour colour);
        StripRole getStripRole() const noexcept { return stripRole; }
        bool isAuxReturn() const noexcept { return stripRole == StripRole::AuxReturn; }

        void setSelected(bool selected);
        bool isSelected() const noexcept { return selected; }

        void setMasterWavBypassed(bool bypassed);
        bool isMasterWavBypassed() const noexcept { return masterWavBypassed; }

        // Listener registration
        void addListener(Listener* listener) { listeners.add(listener); }
        void removeListener(Listener* listener) { listeners.remove(listener); }

        // Headless test helpers
        void setFaderLinearGainForTest(float linearGain);
        void setSendLevelForTest(int busIndex, float level);
        juce::String getDisplayedDbLabel() const { return dbLabel.getText(); }

        // Callbacks
        std::function<void()> onSelectionChange;
        std::function<void()> onFxClicked;
        std::function<void(float)> onVolumeLinearChanged;
        std::function<void(int, float)> onSendChanged;

    private:
        void updateDbReadout(float linearGain);
        void updateSendTooltip(int busIndex, float level);
        void configureControlsForRole();
        void applyMasterWavBypassVisuals();

        StripRole stripRole = StripRole::Track;
        juce::Colour accentColour;

        juce::Label nameLabel;
        juce::Label instrumentLabel;
        juce::Label dbLabel;
        juce::Label panLabel;
        juce::Label widthLabel;
        juce::Label sendALabel;
        juce::Label sendBLabel;

        juce::Slider volumeSlider;
        juce::Slider panSlider;
        juce::Slider widthSlider;
        juce::Slider sendASlider;
        juce::Slider sendBSlider;

        juce::TextButton fxButton { "FX" };
        juce::ToggleButton muteButton;
        juce::ToggleButton soloButton;
        LevelMeter levelMeter;

        bool selected = false;
        bool audioTrack = false;
        bool masterWavBypassed = false;
        bool suppressValueCallbacks = false;
        juce::Rectangle<int> topBadgeBounds;
        juce::Rectangle<int> faderTickBounds;

        juce::ListenerList<Listener> listeners;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChannelStrip)
    };
}
