/*
  ==============================================================================

    GenerationSummaryDialog.h

    Dedicated generation completion summary dialog with:
    - Always-visible Close button + native X button
    - Escape key dismissal
    - Click-away-to-close (clicking outside the dialog dismisses it)
    - Monitor-safe centering and bounds clamping

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include "WindowUtils.h"

class GenerationSummaryDialog : public juce::DialogWindow
{
public:
    struct Details
    {
        juce::String audioPath;
        juce::String midiPath;
        double durationSeconds = 0.0;
        juce::String stagePreset;
    };

    static void showAsync(const Details& details, juce::Component* referenceComponent)
    {
        auto* dialog = new GenerationSummaryDialog(details, referenceComponent);
        dialog->enterModalState(true, nullptr, true);
    }

private:
    class Content : public juce::Component
    {
    public:
        Content(const Details& details, std::function<void()> onDismiss)
            : dismissCallback(std::move(onDismiss))
        {
            titleLabel.setText("Generation Complete", juce::dontSendNotification);
            titleLabel.setFont(juce::Font(18.0f, juce::Font::bold));
            titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(titleLabel);

            juce::String summary;
            if (details.audioPath.isNotEmpty())
                summary += "Audio: " + juce::File(details.audioPath).getFileName() + "\n";
            if (details.midiPath.isNotEmpty())
                summary += "MIDI: " + juce::File(details.midiPath).getFileName() + "\n";
            if (details.durationSeconds > 0.0)
                summary += "Duration: " + juce::String(details.durationSeconds, 1) + "s\n";
            if (details.stagePreset.isNotEmpty())
                summary += "Stage: " + details.stagePreset + "\n";
            summary += "\nRecent Files updated. Full details are shown in the Last Generation banner.";

            summaryLabel.setText(summary, juce::dontSendNotification);
            summaryLabel.setFont(juce::Font(13.0f));
            summaryLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            summaryLabel.setJustificationType(juce::Justification::topLeft);
            addAndMakeVisible(summaryLabel);

            const juce::File audioFile(details.audioPath);
            if (details.audioPath.isNotEmpty() && audioFile.existsAsFile())
            {
                auto* btn = actionButtons.add(new juce::TextButton("Open Audio"));
                btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
                btn->onClick = [audioFile, cb = dismissCallback]() {
                    audioFile.startAsProcess();
                    if (cb) cb();
                };
                addAndMakeVisible(btn);
            }

            const juce::File revealTarget(details.audioPath.isNotEmpty() ? details.audioPath : details.midiPath);
            if (revealTarget.existsAsFile())
            {
                auto* btn = actionButtons.add(new juce::TextButton("Reveal Folder"));
                btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
                btn->onClick = [revealTarget, cb = dismissCallback]() {
                    revealTarget.revealToUser();
                    if (cb) cb();
                };
                addAndMakeVisible(btn);
            }

            const juce::File midiFile(details.midiPath);
            if (details.midiPath.isNotEmpty() && midiFile.existsAsFile())
            {
                auto* btn = actionButtons.add(new juce::TextButton("Open MIDI"));
                btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
                btn->onClick = [midiFile, cb = dismissCallback]() {
                    midiFile.startAsProcess();
                    if (cb) cb();
                };
                addAndMakeVisible(btn);
            }

            closeButton.setButtonText("Close");
            closeButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
            closeButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
            closeButton.onClick = [cb = dismissCallback]() {
                if (cb) cb();
            };
            addAndMakeVisible(closeButton);

            setSize(500, 260);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(AppColours::surface);
            g.setColour(AppColours::border);
            g.drawRect(getLocalBounds(), 1);
        }

        void resized() override
        {
            auto bounds = getLocalBounds().reduced(18);
            titleLabel.setBounds(bounds.removeFromTop(28));
            bounds.removeFromTop(10);

            auto buttonRow = bounds.removeFromBottom(34);
            bounds.removeFromBottom(12);
            summaryLabel.setBounds(bounds);

            // Always put Close prominently on the right; remaining action buttons flow from left.
            const int closeW = 92;
            closeButton.setBounds(buttonRow.removeFromRight(closeW));
            buttonRow.removeFromRight(10);

            const int numActions = actionButtons.size();
            if (numActions > 0)
            {
                const int gap = 8;
                const int totalGap = gap * juce::jmax(0, numActions - 1);
                const int btnW = juce::jlimit(84, 118, (buttonRow.getWidth() - totalGap) / numActions);
                for (int i = 0; i < numActions; ++i)
                {
                    actionButtons[i]->setBounds(buttonRow.removeFromLeft(btnW));
                    if (i + 1 < numActions)
                        buttonRow.removeFromLeft(gap);
                }
            }
        }

    private:
        std::function<void()> dismissCallback;
        juce::Label titleLabel;
        juce::Label summaryLabel;
        juce::OwnedArray<juce::TextButton> actionButtons;
        juce::TextButton closeButton;
    };

    GenerationSummaryDialog(const Details& details, juce::Component* referenceComponent)
        : juce::DialogWindow("Generation Summary",
                             AppColours::surface,
                             true,  // escapeKeyTriggersCloseButton
                             true)  // addToDesktop
    {
        setUsingNativeTitleBar(true);
        setResizable(false, false);

        juce::Component::SafePointer<GenerationSummaryDialog> safeThis(this);
        auto dismiss = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->closeButtonPressed();
        };

        auto* content = new Content(details, dismiss);
        setContentOwned(content, true);

        WindowUtils::fitAndCentreWindow(*this, 520, 270, referenceComponent);
        setVisible(true);
        WindowUtils::applyDarkTitleBar(*this);
        toFront(true);
    }

    void closeButtonPressed() override
    {
        if (isCurrentlyModal())
            exitModalState(0);
        else
            setVisible(false);
    }

    void inputAttemptWhenModal() override
    {
        // Click-away-to-close: clicking outside the dialog dismisses it cleanly.
        closeButtonPressed();
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (key.isKeyCode(juce::KeyPress::escapeKey) || key.isKeyCode(juce::KeyPress::returnKey))
        {
            closeButtonPressed();
            return true;
        }
        return juce::DialogWindow::keyPressed(key);
    }
};
