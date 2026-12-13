#include "MasterChannelStrip.h"
#include "../Theme/ColourScheme.h"
#include <cmath>

namespace UI
{
    namespace
    {
        const juce::Colour kMasterAccent(0xFFFFB74D);
        const juce::Colour kClipActiveRed(0xFFFF2A2A);
        const juce::Colour kResetConfirmTeal(0xFF00D4AA);

        juce::String formatPeakDbfs(float linearPeak)
        {
            if (!std::isfinite(linearPeak) || linearPeak <= 1.0e-4f)
                return "-inf";
            const float db = 20.0f * std::log10(linearPeak);
            const float rounded = std::round(db * 10.0f) * 0.1f;
            if (std::abs(rounded) < 0.05f)
                return "0.0 dB";
            if (rounded > 0.0f)
                return "+" + juce::String(rounded, 1) + " dB";
            return juce::String(rounded, 1) + " dB";
        }
    }

    MasterChannelStrip::MasterChannelStrip()
    {
        // Header
        headerLabel.setText("MASTER", juce::dontSendNotification);
        headerLabel.setJustificationType(juce::Justification::centred);
        headerLabel.setColour(juce::Label::textColourId, kMasterAccent);
        headerLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        addAndMakeVisible(headerLabel);

        // Single full-width clickable Peak Hold / Clip Reset button
        peakResetButton.setButtonText("-inf");
        peakResetButton.setTooltip("Master Peak Hold (click to reset peak & clip)");
        peakResetButton.setWantsKeyboardFocus(false);
        peakResetButton.onClick = [this]() { clearClip(); };
        addAndMakeVisible(peakResetButton);

        // Master Mute button
        muteButton.setButtonText("M");
        muteButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.06f));
        muteButton.setColour(juce::TextButton::buttonOnColourId, AppColours::error);
        muteButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        muteButton.setTooltip("Mute Master Bus");
        muteButton.setWantsKeyboardFocus(false);
        muteButton.onClick = [this]()
        {
            if (!suppressCallbacks && onMasterMuteChanged)
                onMasterMuteChanged(muteButton.getToggleState());
        };
        addAndMakeVisible(muteButton);

        // Logarithmic dB Master Fader (-inf .. +12 dB, unity 0.0 dB at 0.75)
        volumeSlider.setSliderStyle(juce::Slider::LinearVertical);
        volumeSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        volumeSlider.setRange(0.0, 1.0, 0.0);
        volumeSlider.setValue((double)MixerFaderLaw::kUnityNormalized, juce::dontSendNotification);
        volumeSlider.setDoubleClickReturnValue(true, (double)MixerFaderLaw::kUnityNormalized);
        volumeSlider.setScrollWheelEnabled(false);
        volumeSlider.setColour(juce::Slider::thumbColourId, kMasterAccent);
        volumeSlider.setColour(juce::Slider::trackColourId, kMasterAccent.withAlpha(0.85f));
        volumeSlider.setColour(juce::Slider::backgroundColourId, AppColours::surfaceAlt);
        volumeSlider.onValueChange = [this]()
        {
            const float linearGain = getMasterVolumeLinear();
            updateDbReadout(linearGain);
            if (!suppressCallbacks && onMasterVolumeLinearChanged)
                onMasterVolumeLinearChanged(linearGain);
        };
        addAndMakeVisible(volumeSlider);

        // Stereo Level Meter
        levelMeter.onClipCleared = [this]()
        {
            clearClip();
        };
        addAndMakeVisible(levelMeter);

        // Live Fader dB value readout
        dbLabel.setJustificationType(juce::Justification::centred);
        dbLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        dbLabel.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        addAndMakeVisible(dbLabel);

        updateDbReadout(1.0f);
        updatePeakAndClipUi();
    }

    MasterChannelStrip::~MasterChannelStrip() = default;

    void MasterChannelStrip::updateDbReadout(float linearGain)
    {
        const auto text = MixerFaderLaw::formatDbLabel(linearGain);
        dbLabel.setText(text, juce::dontSendNotification);
        dbLabel.setColour(juce::Label::textColourId,
                          linearGain > 1.005f ? kMasterAccent : AppColours::textPrimary);
        volumeSlider.setTooltip("Master Bus Volume: " + text + " (double-click for 0.0 dB)");
    }

    void MasterChannelStrip::updatePeakAndClipUi()
    {
        const bool clipped = levelMeter.isClipped();

        juce::String nextText;
        juce::Colour nextBg;
        juce::Colour nextFg;

        if (clipped)
        {
            const float peakLin = juce::jmax(1.0f, juce::jmax(heldPeakLinear, levelMeter.getMaxPeakHoldLinear()));
            const float db = 20.0f * std::log10(peakLin);
            const float rounded = juce::jmax(0.0f, std::round(db * 10.0f) * 0.1f);
            nextText = "CLIP +" + juce::String(rounded, 1);
            nextBg = kClipActiveRed;
            nextFg = juce::Colours::white;
        }
        else if (resetDisplayHoldSec > 0.0f)
        {
            nextText = "-inf";
            nextBg = kResetConfirmTeal.withAlpha(0.24f);
            nextFg = kResetConfirmTeal;
        }
        else
        {
            nextText = formatPeakDbfs(heldPeakLinear);
            nextBg = AppColours::surfaceSunken;
            nextFg = (heldPeakLinear > 0.707f) ? kMasterAccent : AppColours::textSecondary;
        }

        if (!peakButtonUiInitialized || nextText != lastPeakButtonText)
        {
            lastPeakButtonText = nextText;
            peakResetButton.setButtonText(nextText);
        }
        if (!peakButtonUiInitialized || nextBg != lastPeakButtonBg)
        {
            lastPeakButtonBg = nextBg;
            peakResetButton.setColour(juce::TextButton::buttonColourId, nextBg);
        }
        if (!peakButtonUiInitialized || nextFg != lastPeakButtonFg)
        {
            lastPeakButtonFg = nextFg;
            peakResetButton.setColour(juce::TextButton::textColourOffId, nextFg);
        }
        peakButtonUiInitialized = true;
    }

    void MasterChannelStrip::setMasterVolumeLinear(float linearGain, juce::NotificationType notification)
    {
        const float clamped = juce::jlimit(0.0f, MixerFaderLaw::kMaxLinearGain,
                                           std::isfinite(linearGain) ? linearGain : 1.0f);
        const float norm = MixerFaderLaw::linearToNormalized(clamped);

        const bool prevSuppress = suppressCallbacks;
        suppressCallbacks = true;
        volumeSlider.setValue((double)norm, juce::dontSendNotification);
        suppressCallbacks = prevSuppress;

        updateDbReadout(clamped);

        if (notification != juce::dontSendNotification && onMasterVolumeLinearChanged)
            onMasterVolumeLinearChanged(clamped);
    }

    float MasterChannelStrip::getMasterVolumeLinear() const noexcept
    {
        return MixerFaderLaw::normalizedToLinear((float)volumeSlider.getValue());
    }

    void MasterChannelStrip::setMasterMuted(bool muted, juce::NotificationType notification)
    {
        const bool prevSuppress = suppressCallbacks;
        suppressCallbacks = true;
        muteButton.setToggleState(muted, juce::dontSendNotification);
        suppressCallbacks = prevSuppress;

        if (notification != juce::dontSendNotification && onMasterMuteChanged)
            onMasterMuteChanged(muted);
    }

    void MasterChannelStrip::setFaderLinearGainForTest(float linearGain)
    {
        setMasterVolumeLinear(linearGain, juce::sendNotificationSync);
    }

    void MasterChannelStrip::setMutedForTest(bool muted)
    {
        setMasterMuted(muted, juce::sendNotificationSync);
    }

    void MasterChannelStrip::updateStereoLevels(const mmg::StereoMeterLevels& levels)
    {
        updateStereoLevels(levels.rmsL, levels.rmsR, levels.peakL, levels.peakR);
    }

    void MasterChannelStrip::updateStereoLevels(float rmsL, float rmsR, float peakL, float peakR)
    {
        levelMeter.setStereoLevels(rmsL, rmsR, peakL, peakR);
        const float safeRmsL = (std::isfinite(rmsL) && rmsL > 0.0f) ? rmsL : 0.0f;
        const float safeRmsR = (std::isfinite(rmsR) && rmsR > 0.0f) ? rmsR : 0.0f;
        const float safePeakL = (std::isfinite(peakL) && peakL > 0.0f) ? peakL : 0.0f;
        const float safePeakR = (std::isfinite(peakR) && peakR > 0.0f) ? peakR : 0.0f;
        const float instantPeak = juce::jmax(juce::jmax(safePeakL, safePeakR),
                                             juce::jmax(safeRmsL, safeRmsR));

        if (levelMeter.isClipped() || instantPeak >= LevelMeter::kClipThresholdLinear)
        {
            resetDisplayHoldSec = 0.0f;
            if (instantPeak > heldPeakLinear)
                heldPeakLinear = instantPeak;
        }
        else if (resetDisplayHoldSec <= 0.0f)
        {
            if (instantPeak > heldPeakLinear)
                heldPeakLinear = instantPeak;
        }

        updatePeakAndClipUi();
    }

    void MasterChannelStrip::stepMeterBallistics(float dtSeconds)
    {
        levelMeter.stepBallistics(dtSeconds);
        if (resetDisplayHoldSec > 0.0f && std::isfinite(dtSeconds) && dtSeconds > 0.0f)
            resetDisplayHoldSec = juce::jmax(0.0f, resetDisplayHoldSec - dtSeconds);
        updatePeakAndClipUi();
    }

    void MasterChannelStrip::clearClip() noexcept
    {
        if (clearingClip)
            return;

        clearingClip = true;
        heldPeakLinear = 0.0f;
        resetDisplayHoldSec = kResetDisplayHoldSeconds;
        levelMeter.clearPeakAndClip();
        updatePeakAndClipUi();
        clearingClip = false;
    }

    void MasterChannelStrip::paint(juce::Graphics& g)
    {
        auto bounds = getLocalBounds();

        // Elevated studio master strip surface
        g.fillAll(AppColours::surface.darker(0.08f));

        // Top gold/amber accent banner
        g.setColour(kMasterAccent.withAlpha(0.14f));
        g.fillRect(bounds.withHeight(24));
        g.setColour(kMasterAccent);
        g.fillRect(bounds.withHeight(3));

        // Outer border
        g.setColour(AppColours::border.brighter(0.15f));
        g.drawRect(bounds, 1);

        // Subtle separators
        g.setColour(AppColours::border.withAlpha(0.6f));
        const int topSepY = muteButton.getBottom() + 3;
        if (topSepY > 24 && topSepY < dbLabel.getY() - 12)
            g.drawHorizontalLine(topSepY, 4.0f, (float)getWidth() - 4.0f);

        const int botSepY = dbLabel.getY() - 2;
        if (botSepY > topSepY + 10)
            g.drawHorizontalLine(botSepY, 4.0f, (float)getWidth() - 4.0f);

        // Calibrated dB Scale Tick Ruler (+12, +6, 0, -6, -12, -24, -48, -inf)
        if (!rulerBounds.isEmpty() && volumeSlider.getHeight() > 24)
        {
            struct TickSpec
            {
                float db;
                const char* label;
            };
            static const TickSpec kTicks[] = {
                {  12.0f, "+12"  },
                {   6.0f, "+6"   },
                {   0.0f, "0"    },
                {  -6.0f, "-6"   },
                { -12.0f, "-12"  },
                { -24.0f, "-24"  },
                { -48.0f, "-48"  },
                { -100.0f, "-inf" }
            };

            g.setFont(juce::Font(juce::FontOptions(8.5f)));
            const int tickRight = rulerBounds.getRight();
            const int textWidth = juce::jmax(10, rulerBounds.getWidth() - 5);

            int lastLabelY = -1000;
            for (const auto& tick : kTicks)
            {
                const float norm = (tick.db <= MixerFaderLaw::kNegInfDb)
                    ? 0.0f
                    : MixerFaderLaw::dbToNormalized(tick.db);
                const int y = volumeSlider.getY()
                    + static_cast<int>(std::round(volumeSlider.getPositionOfValue((double)norm)));
                const bool isUnity = (std::abs(tick.db) < 0.01f);

                g.setColour(isUnity ? kMasterAccent : AppColours::textDisabled.withAlpha(0.75f));
                g.drawHorizontalLine(y, (float)(tickRight - (isUnity ? 5 : 3)), (float)tickRight);

                if (std::abs(y - lastLabelY) >= 9)
                {
                    g.setColour(isUnity ? kMasterAccent : AppColours::textSecondary.withAlpha(0.80f));
                    g.drawText(tick.label,
                               rulerBounds.getX(),
                               y - 5,
                               textWidth,
                               10,
                               juce::Justification::centredRight,
                               false);
                    lastLabelY = y;
                }
            }
        }
    }

    void MasterChannelStrip::resized()
    {
        auto area = getLocalBounds().reduced(4);

        // Header ("MASTER")
        headerLabel.setBounds(area.removeFromTop(18));
        area.removeFromTop(3);

        // Single full-width clickable Peak Hold / Clip Reset button
        auto peakRow = area.removeFromTop(18);
        peakResetButton.setBounds(peakRow);
        area.removeFromTop(3);

        // Master Mute button
        auto muteRow = area.removeFromTop(18);
        muteButton.setBounds(muteRow.reduced(14, 0));
        area.removeFromTop(5);

        // Bottom fader dB label
        dbLabel.setBounds(area.removeFromBottom(16));
        area.removeFromBottom(3);

        // Center section: [dB Ruler] [Fader] [Wide Stereo Meter]
        auto meterArea = area.removeFromRight(22);
        levelMeter.setBounds(meterArea);
        area.removeFromRight(3);

        const int rulerW = juce::jlimit(22, 30, area.getWidth() - 28);
        rulerBounds = area.removeFromLeft(rulerW);
        area.removeFromLeft(2);

        const int faderW = juce::jmin(34, juce::jmax(18, area.getWidth()));
        volumeSlider.setBounds(area.withSizeKeepingCentre(faderW, juce::jmax(24, area.getHeight())));
    }
}
