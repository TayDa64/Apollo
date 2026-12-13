#include "ChannelStrip.h"
#include "../Theme/ColourScheme.h"
#include <cmath>

namespace UI
{
    namespace
    {
        const juce::Colour kAudioTrackBlue(0xFF2196F3);
        const juce::Colour kRevSendTeal(0xFF00D4AA);
        const juce::Colour kDlySendAmber(0xFFFFB74D);

        void setupCompactCaption(juce::Label& label, const juce::String& text, juce::Colour colour)
        {
            label.setText(text, juce::dontSendNotification);
            label.setJustificationType(juce::Justification::centred);
            label.setColour(juce::Label::textColourId, colour);
            label.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
            label.setInterceptsMouseClicks(false, false);
        }
    }

    ChannelStrip::ChannelStrip(const juce::String& trackName, StripRole role)
        : stripRole(role),
          accentColour(role == StripRole::AuxReturn ? kRevSendTeal : AppColours::primary)
    {
        // Track / Return name
        nameLabel.setText(trackName, juce::dontSendNotification);
        nameLabel.setJustificationType(juce::Justification::centred);
        nameLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        nameLabel.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        nameLabel.setMinimumHorizontalScale(0.75f);
        addAndMakeVisible(nameLabel);

        // Subtle MIDI / Sample Pad instrument label (hidden on Audio Tracks and Aux Returns)
        instrumentLabel.setJustificationType(juce::Justification::centred);
        instrumentLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        instrumentLabel.setFont(juce::Font(juce::FontOptions(9.0f)));
        instrumentLabel.setMinimumHorizontalScale(0.75f);
        addChildComponent(instrumentLabel);

        // Live dB value label
        dbLabel.setJustificationType(juce::Justification::centred);
        dbLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        dbLabel.setFont(juce::Font(juce::FontOptions(10.0f)));
        addAndMakeVisible(dbLabel);

        // Compact rotary captions
        setupCompactCaption(panLabel, "PAN", AppColours::textSecondary);
        setupCompactCaption(widthLabel, "WID", AppColours::textSecondary);
        setupCompactCaption(sendALabel, "REV", kRevSendTeal.withAlpha(0.90f));
        setupCompactCaption(sendBLabel, "DLY", kDlySendAmber.withAlpha(0.90f));
        addChildComponent(panLabel);
        addChildComponent(widthLabel);
        addChildComponent(sendALabel);
        addChildComponent(sendBLabel);

        // Logarithmic dB Volume fader (normalized 0.0..1.0 mapped via MixerFaderLaw; 0.75 = 0.0 dB unity)
        const float initialLinear = (stripRole == StripRole::AuxReturn) ? 1.0f : 0.8f;
        volumeSlider.setSliderStyle(juce::Slider::LinearVertical);
        volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange(0.0, 1.0, 0.0);
        volumeSlider.setValue((double)MixerFaderLaw::linearToNormalized(initialLinear), juce::dontSendNotification);
        volumeSlider.setDoubleClickReturnValue(true, (double)MixerFaderLaw::kUnityNormalized);
        volumeSlider.setScrollWheelEnabled(false);
        volumeSlider.setColour(juce::Slider::thumbColourId, accentColour);
        volumeSlider.setColour(juce::Slider::trackColourId, accentColour.withAlpha(0.85f));
        volumeSlider.setColour(juce::Slider::backgroundColourId, AppColours::surfaceAlt);
        volumeSlider.onValueChange = [this]()
        {
            const float linearGain = getVolumeLinear();
            updateDbReadout(linearGain);
            if (!suppressValueCallbacks)
            {
                if (onVolumeLinearChanged)
                    onVolumeLinearChanged(linearGain);
                listeners.call(&Listener::channelStripVolumeChanged, this, linearGain);
            }
        };
        addAndMakeVisible(volumeSlider);
        updateDbReadout(initialLinear);

        // Pan rotary
        panSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        panSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        panSlider.setRange(-1.0, 1.0, 0.0);
        panSlider.setValue(0.0, juce::dontSendNotification);
        panSlider.setDoubleClickReturnValue(true, 0.0);
        panSlider.setScrollWheelEnabled(false);
        panSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::accent);
        panSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        panSlider.setTooltip("Stereo Pan L/R (double-click to center)");
        addChildComponent(panSlider);

        // Width rotary (MIDI / Sample tracks)
        widthSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        widthSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        widthSlider.setRange(0.0, 2.0, 0.0);
        widthSlider.setValue(1.0, juce::dontSendNotification);
        widthSlider.setDoubleClickReturnValue(true, 1.0);
        widthSlider.setScrollWheelEnabled(false);
        widthSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::primary);
        widthSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        widthSlider.setTooltip("Stereo Width: 0% (mono) to 200% (extra wide)");
        addChildComponent(widthSlider);

        // Aux Send A (Reverb) rotary: 0.0 .. 1.0
        sendASlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        sendASlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        sendASlider.setRange(0.0, 1.0, 0.0);
        sendASlider.setValue(0.0, juce::dontSendNotification);
        sendASlider.setDoubleClickReturnValue(true, 0.0);
        sendASlider.setScrollWheelEnabled(false);
        sendASlider.setColour(juce::Slider::rotarySliderFillColourId, kRevSendTeal);
        sendASlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        sendASlider.onValueChange = [this]()
        {
            const float level = (float)sendASlider.getValue();
            updateSendTooltip(0, level);
            if (!suppressValueCallbacks)
            {
                if (onSendChanged)
                    onSendChanged(0, level);
                listeners.call(&Listener::channelStripSendChanged, this, 0, level);
            }
        };
        updateSendTooltip(0, 0.0f);
        addChildComponent(sendASlider);

        // Aux Send B (Delay) rotary: 0.0 .. 1.0
        sendBSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        sendBSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        sendBSlider.setRange(0.0, 1.0, 0.0);
        sendBSlider.setValue(0.0, juce::dontSendNotification);
        sendBSlider.setDoubleClickReturnValue(true, 0.0);
        sendBSlider.setScrollWheelEnabled(false);
        sendBSlider.setColour(juce::Slider::rotarySliderFillColourId, kDlySendAmber);
        sendBSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        sendBSlider.onValueChange = [this]()
        {
            const float level = (float)sendBSlider.getValue();
            updateSendTooltip(1, level);
            if (!suppressValueCallbacks)
            {
                if (onSendChanged)
                    onSendChanged(1, level);
                listeners.call(&Listener::channelStripSendChanged, this, 1, level);
            }
        };
        updateSendTooltip(1, 0.0f);
        addChildComponent(sendBSlider);

        // Live FX insert quick button (shown on Audio Tracks)
        fxButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF7B1FA2).withAlpha(0.35f));
        fxButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFE1BEE7));
        fxButton.setTooltip("Open Live Vocal FX Insert Chain for this Audio Track");
        fxButton.onClick = [this]()
        {
            if (onFxClicked)
                onFxClicked();
        };
        fxButton.setVisible(false);
        addChildComponent(fxButton);

        // Mute / Solo buttons
        muteButton.setButtonText("M");
        muteButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.05f));
        muteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::error);
        muteButton.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
        muteButton.setTooltip(stripRole == StripRole::AuxReturn ? "Mute Aux Return" : "Mute Track");

        soloButton.setButtonText("S");
        soloButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.05f));
        soloButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning);
        soloButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
        soloButton.setTooltip("Solo Track");

        addAndMakeVisible(muteButton);
        addChildComponent(soloButton);

        // Stereo Level Meter
        addAndMakeVisible(levelMeter);

        configureControlsForRole();
    }

    ChannelStrip::~ChannelStrip() = default;

    void ChannelStrip::configureControlsForRole()
    {
        const bool isAux = (stripRole == StripRole::AuxReturn);

        panSlider.setVisible(!isAux);
        panLabel.setVisible(!isAux);
        sendASlider.setVisible(!isAux);
        sendBSlider.setVisible(!isAux);
        sendALabel.setVisible(!isAux);
        sendBLabel.setVisible(!isAux);
        soloButton.setVisible(!isAux);

        widthSlider.setVisible(!isAux && !audioTrack);
        widthLabel.setVisible(!isAux && !audioTrack);
        fxButton.setVisible(!isAux && audioTrack);
    }

    void ChannelStrip::updateDbReadout(float linearGain)
    {
        const auto label = MixerFaderLaw::formatDbLabel(linearGain);
        dbLabel.setText(label, juce::dontSendNotification);
        const bool isBoost = linearGain > 1.005f;
        dbLabel.setColour(juce::Label::textColourId,
                          masterWavBypassed
                              ? AppColours::textDisabled
                              : (isBoost ? AppColours::mpcAmber : AppColours::textSecondary));
        if (masterWavBypassed)
        {
            volumeSlider.setTooltip(
                "Master WAV reference active - move any MIDI fader or click Live Mix for per-track mixing");
        }
        else
        {
            volumeSlider.setTooltip(
                (stripRole == StripRole::AuxReturn ? "Aux Return Level: " : "Channel Volume: ")
                + label + " (double-click for 0.0 dB)");
        }
    }

    void ChannelStrip::updateSendTooltip(int busIndex, float level)
    {
        if (masterWavBypassed)
        {
            if (busIndex == 0)
                sendASlider.setTooltip("Master WAV reference active - adjust REV send or click Live Mix for Aux buses");
            else if (busIndex == 1)
                sendBSlider.setTooltip("Master WAV reference active - adjust DLY send or click Live Mix for Aux buses");
            return;
        }

        const int pct = juce::jlimit(0, 100, static_cast<int>(std::round(level * 100.0f)));
        if (busIndex == 0)
            sendASlider.setTooltip("Aux Send A (Reverb): " + juce::String(pct) + "% (double-click to reset)");
        else if (busIndex == 1)
            sendBSlider.setTooltip("Aux Send B (Delay): " + juce::String(pct) + "% (double-click to reset)");
    }

    void ChannelStrip::setVolumeLinear(float linearGain, juce::NotificationType notification)
    {
        const float clamped = juce::jlimit(0.0f, MixerFaderLaw::kMaxLinearGain,
                                           std::isfinite(linearGain) ? linearGain : 0.0f);
        const float norm = MixerFaderLaw::linearToNormalized(clamped);

        const bool prevSuppress = suppressValueCallbacks;
        suppressValueCallbacks = true;
        volumeSlider.setValue((double)norm, juce::dontSendNotification);
        suppressValueCallbacks = prevSuppress;

        updateDbReadout(clamped);

        if (notification != juce::dontSendNotification)
        {
            if (onVolumeLinearChanged)
                onVolumeLinearChanged(clamped);
            listeners.call(&Listener::channelStripVolumeChanged, this, clamped);
        }
    }

    float ChannelStrip::getVolumeLinear() const noexcept
    {
        return MixerFaderLaw::normalizedToLinear((float)volumeSlider.getValue());
    }

    void ChannelStrip::setSendLevel(int busIndex, float level, juce::NotificationType notification)
    {
        const float clamped = juce::jlimit(0.0f, 1.0f, std::isfinite(level) ? level : 0.0f);
        const bool prevSuppress = suppressValueCallbacks;
        suppressValueCallbacks = true;
        if (busIndex == 0)
            sendASlider.setValue((double)clamped, juce::dontSendNotification);
        else if (busIndex == 1)
            sendBSlider.setValue((double)clamped, juce::dontSendNotification);
        suppressValueCallbacks = prevSuppress;

        updateSendTooltip(busIndex, clamped);

        if (notification != juce::dontSendNotification && (busIndex == 0 || busIndex == 1))
        {
            if (onSendChanged)
                onSendChanged(busIndex, clamped);
            listeners.call(&Listener::channelStripSendChanged, this, busIndex, clamped);
        }
    }

    float ChannelStrip::getSendLevel(int busIndex) const noexcept
    {
        if (busIndex == 0)
            return (float)sendASlider.getValue();
        if (busIndex == 1)
            return (float)sendBSlider.getValue();
        return 0.0f;
    }

    void ChannelStrip::setFaderLinearGainForTest(float linearGain)
    {
        setVolumeLinear(linearGain, juce::sendNotificationSync);
    }

    void ChannelStrip::setSendLevelForTest(int busIndex, float level)
    {
        setSendLevel(busIndex, level, juce::sendNotificationSync);
    }

    void ChannelStrip::paint(juce::Graphics& g)
    {
        auto bounds = getLocalBounds();

        // Strip surface background
        g.fillAll(stripRole == StripRole::AuxReturn
                      ? AppColours::surface.darker(0.12f)
                      : AppColours::surface.darker(0.22f));

        // Top accent bar and badge for Audio Track or Aux Return
        if (stripRole == StripRole::AuxReturn)
        {
            g.setColour(accentColour.withAlpha(0.12f));
            g.fillRect(bounds.withHeight(24));
            g.setColour(accentColour);
            g.fillRect(bounds.withHeight(3));

            if (!topBadgeBounds.isEmpty())
            {
                g.setColour(accentColour.withAlpha(0.26f));
                g.fillRoundedRectangle(topBadgeBounds.toFloat(), 3.0f);
                g.setColour(accentColour);
                g.drawRoundedRectangle(topBadgeBounds.toFloat().reduced(0.5f), 3.0f, 1.0f);
                g.setColour(AppColours::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
                g.drawText("AUX", topBadgeBounds, juce::Justification::centred);
            }
        }
        else if (audioTrack)
        {
            g.setColour(kAudioTrackBlue.withAlpha(0.10f));
            g.fillRect(bounds.withHeight(24));
            g.setColour(kAudioTrackBlue);
            g.fillRect(bounds.withHeight(3));

            if (!topBadgeBounds.isEmpty())
            {
                g.setColour(kAudioTrackBlue);
                g.fillRoundedRectangle(topBadgeBounds.toFloat(), 3.0f);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
                g.drawText("AUD", topBadgeBounds, juce::Justification::centred);
            }
        }

        // Etched logarithmic dB scale ticks alongside fader
        if (!faderTickBounds.isEmpty() && volumeSlider.getHeight() > 20)
        {
            static constexpr float kTicksDb[] = { 12.0f, 6.0f, 0.0f, -6.0f, -12.0f, -24.0f, -48.0f };
            for (const float db : kTicksDb)
            {
                const float norm = MixerFaderLaw::dbToNormalized(db);
                const float tickY = (float)volumeSlider.getY() + volumeSlider.getPositionOfValue((double)norm);
                const bool isUnity = (std::abs(db) < 0.01f);
                const float tickAlpha = masterWavBypassed ? 0.30f : (isUnity ? 0.95f : 0.65f);
                g.setColour((isUnity && !masterWavBypassed)
                                ? accentColour.withAlpha(tickAlpha)
                                : AppColours::textDisabled.withAlpha(tickAlpha));
                const float xLeft = isUnity ? (float)faderTickBounds.getX() : (float)faderTickBounds.getX() + 2.0f;
                const float xRight = (float)faderTickBounds.getRight();
                g.drawHorizontalLine(static_cast<int>(std::round(tickY)), xLeft, xRight);
            }
        }

        // Selection highlight or strip border
        if (selected && stripRole == StripRole::Track)
        {
            g.setColour(AppColours::accent.withAlpha(0.10f));
            g.fillRect(bounds);
            g.setColour(AppColours::accent);
            g.drawRect(bounds, 2);
        }
        else
        {
            g.setColour(AppColours::border);
            g.drawRect(bounds, 1);
        }

        // Subtle horizontal separators
        g.setColour(AppColours::border.withAlpha(0.55f));
        const int sepTopY = muteButton.getBottom() + 3;
        if (sepTopY > 10 && sepTopY < dbLabel.getY() - 10)
            g.drawHorizontalLine(sepTopY, 4.0f, (float)getWidth() - 4.0f);

        const int sepBotY = dbLabel.getY() - 2;
        if (sepBotY > sepTopY + 10)
            g.drawHorizontalLine(sepBotY, 4.0f, (float)getWidth() - 4.0f);
    }

    void ChannelStrip::resized()
    {
        auto area = getLocalBounds().reduced(4);

        // Footer: Name, optional instrument label, live dB readout
        nameLabel.setBounds(area.removeFromBottom(16));
        if (stripRole == StripRole::Track && !audioTrack && instrumentLabel.getText().isNotEmpty())
        {
            instrumentLabel.setVisible(true);
            instrumentLabel.setBounds(area.removeFromBottom(11));
        }
        else
        {
            instrumentLabel.setVisible(false);
            instrumentLabel.setBounds(0, 0, 0, 0);
        }
        dbLabel.setBounds(area.removeFromBottom(13));
        area.removeFromBottom(3);

        if (stripRole == StripRole::AuxReturn)
        {
            // Aux Return top badge + Mute button
            auto badgeRow = area.removeFromTop(18);
            topBadgeBounds = badgeRow.withSizeKeepingCentre(40, 14);
            area.removeFromTop(4);

            auto muteRow = area.removeFromTop(18);
            muteButton.setBounds(muteRow.reduced(8, 0));
            area.removeFromTop(6);

            panSlider.setBounds(0, 0, 0, 0);
            panLabel.setBounds(0, 0, 0, 0);
            widthSlider.setBounds(0, 0, 0, 0);
            widthLabel.setBounds(0, 0, 0, 0);
            sendASlider.setBounds(0, 0, 0, 0);
            sendBSlider.setBounds(0, 0, 0, 0);
            sendALabel.setBounds(0, 0, 0, 0);
            sendBLabel.setBounds(0, 0, 0, 0);
            fxButton.setBounds(0, 0, 0, 0);
            soloButton.setBounds(0, 0, 0, 0);
        }
        else
        {
            // Track strip: Pan/Width (or Badge + Pan/FX), Sends (REV + DLY), Mute/Solo
            if (audioTrack)
            {
                auto badgeRow = area.removeFromTop(16);
                topBadgeBounds = badgeRow.withSizeKeepingCentre(40, 14);
                area.removeFromTop(2);

                auto panFxRow = area.removeFromTop(30);
                const int halfW = panFxRow.getWidth() / 2;
                auto leftCol = panFxRow.removeFromLeft(halfW);
                panLabel.setBounds(leftCol.removeFromBottom(9));
                const int knobSize = juce::jmin(22, juce::jmin(leftCol.getWidth(), leftCol.getHeight()));
                panSlider.setBounds(leftCol.withSizeKeepingCentre(knobSize, knobSize));

                fxButton.setVisible(true);
                fxButton.setBounds(panFxRow.reduced(2, 4));

                widthSlider.setVisible(false);
                widthSlider.setBounds(0, 0, 0, 0);
                widthLabel.setVisible(false);
                widthLabel.setBounds(0, 0, 0, 0);
            }
            else
            {
                topBadgeBounds = {};
                fxButton.setVisible(false);
                fxButton.setBounds(0, 0, 0, 0);
                widthSlider.setVisible(true);
                widthLabel.setVisible(true);

                auto panWidthRow = area.removeFromTop(34);
                const int halfW = panWidthRow.getWidth() / 2;
                auto leftCol = panWidthRow.removeFromLeft(halfW);
                auto rightCol = panWidthRow;

                panLabel.setBounds(leftCol.removeFromBottom(10));
                widthLabel.setBounds(rightCol.removeFromBottom(10));
                const int knobSize = juce::jmin(24, juce::jmin(leftCol.getWidth(), leftCol.getHeight()));
                panSlider.setBounds(leftCol.withSizeKeepingCentre(knobSize, knobSize));
                widthSlider.setBounds(rightCol.withSizeKeepingCentre(knobSize, knobSize));
            }

            area.removeFromTop(2);

            // Compact Aux Send A (REV) & Send B (DLY) rotary row
            auto sendsRow = area.removeFromTop(34);
            const int halfSendW = sendsRow.getWidth() / 2;
            auto sendACol = sendsRow.removeFromLeft(halfSendW);
            auto sendBCol = sendsRow;

            sendALabel.setBounds(sendACol.removeFromBottom(10));
            sendBLabel.setBounds(sendBCol.removeFromBottom(10));
            const int sendKnobSize = juce::jmin(24, juce::jmin(sendACol.getWidth(), sendACol.getHeight()));
            sendASlider.setBounds(sendACol.withSizeKeepingCentre(sendKnobSize, sendKnobSize));
            sendBSlider.setBounds(sendBCol.withSizeKeepingCentre(sendKnobSize, sendKnobSize));

            area.removeFromTop(2);

            // Mute / Solo row
            auto buttonArea = area.removeFromTop(18);
            const int buttonWidth = buttonArea.getWidth() / 2;
            muteButton.setBounds(buttonArea.removeFromLeft(buttonWidth).reduced(2, 0));
            soloButton.setBounds(buttonArea.reduced(2, 0));
            area.removeFromTop(5);
        }

        // Remaining center section: Ticks + Fader + Stereo LevelMeter
        const int meterWidth = (stripRole == StripRole::AuxReturn) ? 16 : 18;
        auto meterArea = area.removeFromRight(meterWidth);
        levelMeter.setBounds(meterArea.reduced(1, 0));

        area.removeFromRight(3);

        // Etched dB ticks strip on left of fader
        const int tickW = juce::jmin(8, juce::jmax(0, area.getWidth() - 28));
        if (tickW >= 4)
        {
            faderTickBounds = area.removeFromLeft(tickW);
            area.removeFromLeft(1);
        }
        else
        {
            faderTickBounds = {};
        }

        const int faderW = juce::jmin(36, juce::jmax(16, area.getWidth()));
        volumeSlider.setBounds(area.withSizeKeepingCentre(faderW, juce::jmax(24, area.getHeight())));
    }

    void ChannelStrip::mouseDown(const juce::MouseEvent& event)
    {
        juce::ignoreUnused(event);
        if (stripRole == StripRole::Track && onSelectionChange)
            onSelectionChange();
    }

    void ChannelStrip::setSelected(bool isSelected)
    {
        if (selected != isSelected)
        {
            selected = isSelected;
            repaint();
        }
    }

    void ChannelStrip::setMasterWavBypassed(bool bypassed)
    {
        const bool effective = bypassed && stripRole == StripRole::Track && !audioTrack;
        if (masterWavBypassed == effective)
            return;

        masterWavBypassed = effective;
        applyMasterWavBypassVisuals();
    }

    void ChannelStrip::applyMasterWavBypassVisuals()
    {
        const float controlAlpha = masterWavBypassed ? 0.45f : 1.0f;
        const float captionAlpha = masterWavBypassed ? 0.45f : 1.0f;

        volumeSlider.setAlpha(controlAlpha);
        panSlider.setAlpha(controlAlpha);
        widthSlider.setAlpha(controlAlpha);
        sendASlider.setAlpha(controlAlpha);
        sendBSlider.setAlpha(controlAlpha);
        levelMeter.setAlpha(masterWavBypassed ? 0.40f : 1.0f);

        panLabel.setAlpha(captionAlpha);
        widthLabel.setAlpha(captionAlpha);
        sendALabel.setAlpha(captionAlpha);
        sendBLabel.setAlpha(captionAlpha);
        dbLabel.setAlpha(masterWavBypassed ? 0.55f : 1.0f);
        nameLabel.setAlpha(masterWavBypassed ? 0.78f : 1.0f);
        instrumentLabel.setAlpha(masterWavBypassed ? 0.60f : 1.0f);

        if (masterWavBypassed)
        {
            const auto dimTrack = AppColours::textDisabled.withAlpha(0.55f);
            const auto dimThumb = AppColours::textSecondary.withAlpha(0.65f);
            volumeSlider.setColour(juce::Slider::thumbColourId, dimThumb);
            volumeSlider.setColour(juce::Slider::trackColourId, dimTrack);
            panSlider.setColour(juce::Slider::rotarySliderFillColourId, dimTrack);
            panSlider.setColour(juce::Slider::thumbColourId, dimThumb);
            widthSlider.setColour(juce::Slider::rotarySliderFillColourId, dimTrack);
            widthSlider.setColour(juce::Slider::thumbColourId, dimThumb);
            sendASlider.setColour(juce::Slider::rotarySliderFillColourId, dimTrack);
            sendASlider.setColour(juce::Slider::thumbColourId, dimThumb);
            sendBSlider.setColour(juce::Slider::rotarySliderFillColourId, dimTrack);
            sendBSlider.setColour(juce::Slider::thumbColourId, dimThumb);

            panSlider.setTooltip("Master WAV reference active - move pan or click Live Mix for per-track mixing");
            widthSlider.setTooltip("Master WAV reference active - move width or click Live Mix for per-track mixing");
        }
        else
        {
            volumeSlider.setColour(juce::Slider::thumbColourId, accentColour);
            volumeSlider.setColour(juce::Slider::trackColourId, accentColour.withAlpha(0.85f));
            panSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::accent);
            panSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
            widthSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::primary);
            widthSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
            sendASlider.setColour(juce::Slider::rotarySliderFillColourId, kRevSendTeal);
            sendASlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
            sendBSlider.setColour(juce::Slider::rotarySliderFillColourId, kDlySendAmber);
            sendBSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);

            panSlider.setTooltip("Stereo Pan L/R (double-click to center)");
            widthSlider.setTooltip("Stereo Width: 0% (mono) to 200% (extra wide)");
        }

        updateDbReadout(getVolumeLinear());
        updateSendTooltip(0, getSendLevel(0));
        updateSendTooltip(1, getSendLevel(1));
        repaint();
    }

    void ChannelStrip::updateLevel(float level)
    {
        levelMeter.setLevel(level);
    }

    void ChannelStrip::updateStereoLevels(float rmsL, float rmsR, float peakL, float peakR)
    {
        levelMeter.setStereoLevels(rmsL, rmsR, peakL, peakR);
    }

    void ChannelStrip::updateStereoLevels(const mmg::StereoMeterLevels& levels)
    {
        levelMeter.setStereoLevels(levels);
    }

    void ChannelStrip::stepMeterBallistics(float dtSeconds)
    {
        levelMeter.stepBallistics(dtSeconds);
    }

    void ChannelStrip::setName(const juce::String& newName)
    {
        nameLabel.setText(newName, juce::dontSendNotification);
    }

    void ChannelStrip::setAccentColour(juce::Colour colour)
    {
        accentColour = colour;
        if (!masterWavBypassed)
        {
            volumeSlider.setColour(juce::Slider::thumbColourId, accentColour);
            volumeSlider.setColour(juce::Slider::trackColourId, accentColour.withAlpha(0.85f));
        }
        repaint();
    }

    void ChannelStrip::setIsAudioTrack(bool isAudio)
    {
        if (stripRole == StripRole::AuxReturn)
            return;

        if (audioTrack != isAudio)
        {
            audioTrack = isAudio;
            if (audioTrack)
                masterWavBypassed = false;
            accentColour = audioTrack ? kAudioTrackBlue : AppColours::primary;
            applyMasterWavBypassVisuals();
            if (audioTrack)
                instrumentLabel.setText({}, juce::dontSendNotification);
            configureControlsForRole();
            resized();
            repaint();
        }
    }

    void ChannelStrip::setInstrumentLabel(const juce::String& text)
    {
        if (audioTrack || stripRole == StripRole::AuxReturn)
        {
            instrumentLabel.setText({}, juce::dontSendNotification);
            return;
        }
        if (instrumentLabel.getText() != text)
        {
            instrumentLabel.setText(text, juce::dontSendNotification);
            resized();
        }
    }
}
