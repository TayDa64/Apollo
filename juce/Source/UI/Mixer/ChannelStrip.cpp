#include "ChannelStrip.h"
#include "../Theme/ColourScheme.h"

namespace UI
{
    ChannelStrip::ChannelStrip(const juce::String& trackName)
    {
        // Name
        nameLabel.setText(trackName, juce::dontSendNotification);
        nameLabel.setJustificationType(juce::Justification::centred);
        nameLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        nameLabel.setFont(12.0f);
        addAndMakeVisible(nameLabel);

        // Subtle MIDI instrument label (hidden on Audio Tracks)
        instrumentLabel.setJustificationType(juce::Justification::centred);
        instrumentLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        instrumentLabel.setFont(9.5f);
        addChildComponent(instrumentLabel);

        // Volume
        volumeSlider.setSliderStyle(juce::Slider::LinearVertical);
        volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange(0.0, 1.0, 0.01); // Linear gain for now
        volumeSlider.setValue(0.8, juce::dontSendNotification);
        volumeSlider.setDoubleClickReturnValue(true, 0.8);
        volumeSlider.setColour(juce::Slider::thumbColourId, AppColours::primary);
        volumeSlider.setColour(juce::Slider::trackColourId, AppColours::primary.withAlpha(0.85f));
        volumeSlider.setColour(juce::Slider::backgroundColourId, AppColours::surfaceAlt);
        volumeSlider.setTooltip("Channel Volume");
        addAndMakeVisible(volumeSlider);

        // Pan
        panSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        panSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        panSlider.setRange(-1.0, 1.0);
        panSlider.setValue(0.0);
        panSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::accent);
        panSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        addAndMakeVisible(panSlider);

        // Width (stereo width control)
        widthSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        widthSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        widthSlider.setRange(0.0, 2.0);  // 0=mono, 1=normal, 2=extra wide
        widthSlider.setValue(1.0);       // Default: no change
        widthSlider.setColour(juce::Slider::rotarySliderFillColourId, AppColours::primary);
        widthSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        widthSlider.setTooltip("Stereo Width: 0% (mono) to 200% (extra wide)");
        addAndMakeVisible(widthSlider);

        // Live FX insert quick button (shown on Audio Tracks)
        fxButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF7B1FA2).withAlpha(0.35f));
        fxButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFFE1BEE7));
        fxButton.setTooltip("Open Live Vocal FX Insert Chain for this Audio Track");
        fxButton.onClick = [this]() {
            if (onFxClicked)
                onFxClicked();
        };
        fxButton.setVisible(false);
        addChildComponent(fxButton);

        // Mute/Solo
        muteButton.setButtonText("M");
        muteButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.05f));
        muteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::error);
        muteButton.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
        
        soloButton.setButtonText("S");
        soloButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.05f));
        soloButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning);
        soloButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);

        addAndMakeVisible(muteButton);
        addAndMakeVisible(soloButton);

        // Meter
        addAndMakeVisible(levelMeter);
    }

    ChannelStrip::~ChannelStrip()
    {
    }

    void ChannelStrip::paint(juce::Graphics& g)
    {
        auto bounds = getLocalBounds();
        
        // Background
        g.fillAll(AppColours::surface.darker(0.2f));

        // Audio Track blue top accent & AUD badge
        if (audioTrack)
        {
            const juce::Colour audBlue(0xFF2196F3);
            g.setColour(audBlue.withAlpha(0.10f));
            g.fillRect(bounds.withHeight(28));
            g.setColour(audBlue);
            g.fillRect(bounds.withHeight(3));

            if (!audioBadgeBounds.isEmpty())
            {
                g.setColour(audBlue);
                g.fillRoundedRectangle(audioBadgeBounds.toFloat(), 4.0f);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(10.0f, juce::Font::bold));
                g.drawText("AUD", audioBadgeBounds, juce::Justification::centred);
            }
        }
        
        // Selection highlight
        if (selected)
        {
            g.setColour(AppColours::accent.withAlpha(0.12f));
            g.fillRect(bounds);
            g.setColour(AppColours::accent);
            g.drawRect(bounds, 2);
        }
        else
        {
            g.setColour(AppColours::border);
            g.drawRect(bounds, 1);
        }
        
        // Separator lines
        g.setColour(AppColours::border.withAlpha(0.6f));
        const int sepY = muteButton.getBottom() + 4;
        if (sepY > 10 && sepY < getHeight() - 30)
            g.drawHorizontalLine(sepY, 5.0f, (float)getWidth() - 5.0f);
        // Line above name
        g.drawHorizontalLine(getHeight() - 25, 5.0f, (float)getWidth() - 5.0f);
    }

    void ChannelStrip::resized()
    {
        auto area = getLocalBounds().reduced(4);

        // Name at bottom
        nameLabel.setBounds(area.removeFromBottom(20));
        if (!audioTrack && instrumentLabel.getText().isNotEmpty())
        {
            instrumentLabel.setVisible(true);
            instrumentLabel.setBounds(area.removeFromBottom(14));
        }
        else
        {
            instrumentLabel.setVisible(false);
            instrumentLabel.setBounds(0, 0, 0, 0);
        }
        area.removeFromBottom(4); // Gap

        if (audioTrack)
        {
            // Distinct blue AUD badge at top of Audio Track strip
            auto badgeRow = area.removeFromTop(22);
            audioBadgeBounds = badgeRow.withSizeKeepingCentre(44, 16);
            area.removeFromTop(4);

            // Pan knob
            auto panArea = area.removeFromTop(38);
            panSlider.setBounds(panArea.withSizeKeepingCentre(34, 34));
            area.removeFromTop(4);

            // Quick Live FX insert button on Audio Track channel strip
            fxButton.setVisible(true);
            auto fxArea = area.removeFromTop(20);
            fxButton.setBounds(fxArea.reduced(8, 0));
            area.removeFromTop(4);

            // Hide MIDI-only stereo width knob on linear Audio Tracks
            widthSlider.setVisible(false);
            widthSlider.setBounds(0, 0, 0, 0);
        }
        else
        {
            audioBadgeBounds = {};
            fxButton.setVisible(false);
            fxButton.setBounds(0, 0, 0, 0);
            widthSlider.setVisible(true);

            // Pan at top
            auto panArea = area.removeFromTop(40);
            panSlider.setBounds(panArea.withSizeKeepingCentre(36, 36));
            
            area.removeFromTop(4); // Gap

            // Width below pan
            auto widthArea = area.removeFromTop(40);
            widthSlider.setBounds(widthArea.withSizeKeepingCentre(36, 36));
            
            area.removeFromTop(4); // Gap
        }

        // Mute/Solo
        auto buttonArea = area.removeFromTop(20);
        int buttonWidth = buttonArea.getWidth() / 2;
        muteButton.setBounds(buttonArea.removeFromLeft(buttonWidth).reduced(2, 0));
        soloButton.setBounds(buttonArea.reduced(2, 0));
        
        area.removeFromTop(8); // Gap

        // Meter and Fader
        // Meter on the right, 10px wide
        auto meterArea = area.removeFromRight(12);
        levelMeter.setBounds(meterArea.reduced(2, 0));
        
        area.removeFromRight(4); // Gap
        
        // Fader centered in remaining space
        // Restrict width to make it look like a fader, not a huge block
        volumeSlider.setBounds(area.withSizeKeepingCentre(juce::jmin(40, area.getWidth()), area.getHeight()));
    }

    void ChannelStrip::mouseDown(const juce::MouseEvent& event)
    {
        if (onSelectionChange)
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

    void ChannelStrip::updateLevel(float level)
    {
        levelMeter.setLevel(level);
    }

    void ChannelStrip::setName(const juce::String& newName)
    {
        nameLabel.setText(newName, juce::dontSendNotification);
    }

    void ChannelStrip::setIsAudioTrack(bool isAudio)
    {
        if (audioTrack != isAudio)
        {
            audioTrack = isAudio;
            volumeSlider.setColour(juce::Slider::thumbColourId,
                                   audioTrack ? juce::Colour(0xFF2196F3) : AppColours::primary);
            volumeSlider.setColour(juce::Slider::trackColourId,
                                   (audioTrack ? juce::Colour(0xFF2196F3) : AppColours::primary).withAlpha(0.85f));
            if (audioTrack)
                instrumentLabel.setText({}, juce::dontSendNotification);
            resized();
            repaint();
        }
    }

    void ChannelStrip::setInstrumentLabel(const juce::String& text)
    {
        if (audioTrack)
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
