/*
  ==============================================================================

    ProgressOverlay.cpp
    
    Implementation of progress overlay.

  ==============================================================================
*/

#include "ProgressOverlay.h"
#include "Theme/ColourScheme.h"

//==============================================================================
ProgressOverlay::ProgressOverlay(AppState& state)
    : appState(state)
{
    setVisible(false);
    setAlwaysOnTop(true);
    
    // Title
    titleLabel.setText("Generating Music", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(24.0f, juce::Font::bold));
    titleLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(titleLabel);
    
    // Step label
    stepLabel.setText("Initializing...", juce::dontSendNotification);
    stepLabel.setFont(juce::Font(14.0f));
    stepLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    stepLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(stepLabel);

    // Detail label (secondary progress text)
    detailLabel.setText("", juce::dontSendNotification);
    detailLabel.setFont(juce::Font(12.0f));
    detailLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    detailLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(detailLabel);
    
    // Percent label
    percentLabel.setText("0%", juce::dontSendNotification);
    percentLabel.setFont(juce::Font(48.0f, juce::Font::bold));
    percentLabel.setColour(juce::Label::textColourId, AppColours::primary);
    percentLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(percentLabel);
    
    // Cancel / Close button - more prominent
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    cancelButton.onClick = [this] {
        if (dismissible)
        {
            hide();
            return;
        }

        // Immediately start hiding and notify listeners
        stepLabel.setText("Cancelling...", juce::dontSendNotification);
        cancelButton.setEnabled(false);
        listeners.call(&Listener::cancelRequested);
        
        // Hide after a brief delay
        juce::Component::SafePointer<ProgressOverlay> safeThis(this);
        juce::Timer::callAfterDelay(500, [safeThis] {
            if (safeThis != nullptr)
                safeThis->hide();
        });
    };
    addAndMakeVisible(cancelButton);
    
    appState.addListener(this);
}

ProgressOverlay::~ProgressOverlay()
{
    stopTimer();
    appState.removeListener(this);
}

//==============================================================================
void ProgressOverlay::paint(juce::Graphics& g)
{
    // Semi-transparent background
    g.setColour(AppColours::background.withAlpha(fadeAlpha * 0.9f));
    g.fillAll();
    
    auto bounds = getLocalBounds();
    auto centerX = bounds.getCentreX();
    auto centerY = bounds.getCentreY();
    
    // Card background
    auto cardBounds = juce::Rectangle<float>(300, 280).withCentre({ (float)centerX, (float)centerY });
    g.setColour(AppColours::surface.withAlpha(fadeAlpha));
    g.fillRoundedRectangle(cardBounds, 12.0f);
    
    g.setColour(AppColours::border.withAlpha(fadeAlpha));
    g.drawRoundedRectangle(cardBounds, 12.0f, 1.0f);
    
    // Progress ring
    auto ringBounds = juce::Rectangle<float>(100, 100).withCentre({ (float)centerX, (float)centerY - 40 });
    auto ringCenter = ringBounds.getCentre();
    auto ringRadius = ringBounds.getWidth() * 0.45f;
    
    // Background ring
    g.setColour(AppColours::surfaceAlt.withAlpha(fadeAlpha));
    g.drawEllipse(ringBounds.reduced(5), 6.0f);
    
    // Progress arc
    juce::Path progressArc;
    auto startAngle = -juce::MathConstants<float>::halfPi;
    auto endAngle = startAngle + (float)(currentProgress * juce::MathConstants<float>::twoPi);
    
    progressArc.addCentredArc(ringCenter.x, ringCenter.y, ringRadius, ringRadius,
                             0, startAngle, endAngle, true);
    
    g.setColour(AppColours::primary.withAlpha(fadeAlpha));
    g.strokePath(progressArc, juce::PathStrokeType(6.0f, juce::PathStrokeType::curved,
                                                    juce::PathStrokeType::rounded));
    
    // Spinner for indeterminate states
    if (currentProgress < 0.01)
    {
        juce::Path spinnerArc;
        auto spinStart = spinnerAngle;
        auto spinEnd = spinnerAngle + juce::MathConstants<float>::halfPi;
        
        spinnerArc.addCentredArc(ringCenter.x, ringCenter.y, ringRadius, ringRadius,
                                0, spinStart, spinEnd, true);
        
        g.setColour(AppColours::primary.withAlpha(fadeAlpha * 0.5f));
        g.strokePath(spinnerArc, juce::PathStrokeType(6.0f, juce::PathStrokeType::curved,
                                                       juce::PathStrokeType::rounded));
    }
}

void ProgressOverlay::resized()
{
    auto bounds = getLocalBounds();
    auto centerX = bounds.getCentreX();
    auto centerY = bounds.getCentreY();
    
    // Card content area
    auto cardBounds = juce::Rectangle<int>(300, 280).withCentre({ centerX, centerY });
    auto contentArea = cardBounds.reduced(20);
    
    // Title at top of card
    titleLabel.setBounds(contentArea.removeFromTop(30).withY(cardBounds.getY() + 15));
    
    // Percent label in center (overlaid on ring)
    percentLabel.setBounds(juce::Rectangle<int>(100, 60).withCentre({ centerX, centerY - 40 }));
    
    // Step label below ring
    stepLabel.setBounds(juce::Rectangle<int>(260, 22).withCentre({ centerX, centerY + 32 }));
    detailLabel.setBounds(juce::Rectangle<int>(260, 18).withCentre({ centerX, centerY + 56 }));
    
    // Cancel button at bottom
    cancelButton.setBounds(juce::Rectangle<int>(100, 32).withCentre({ centerX, cardBounds.getBottom() - 35 }));
}

void ProgressOverlay::mouseDown(const juce::MouseEvent& event)
{
    if (!dismissible)
        return;

    auto bounds = getLocalBounds();
    auto cardBounds = juce::Rectangle<int>(300, 280).withCentre(bounds.getCentre());
    if (!cardBounds.contains(event.getPosition()))
        hide();
}

bool ProgressOverlay::keyPressed(const juce::KeyPress& key)
{
    if (dismissible && key.isKeyCode(juce::KeyPress::escapeKey))
    {
        hide();
        return true;
    }
    return false;
}

//==============================================================================
void ProgressOverlay::show()
{
    currentProgress = 0.0;
    currentStep = "Initializing...";
    currentDetail = "";
    lastProgressSeconds = 0.0;
    dismissible = false;
    stepLabel.setText(currentStep, juce::dontSendNotification);
    stepLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    detailLabel.setText("", juce::dontSendNotification);
    percentLabel.setText("0%", juce::dontSendNotification);
    cancelButton.setButtonText("Cancel");
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.setEnabled(true);
    startTimeSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
    
    fadeAlpha = 0.0f;
    fadingIn = true;
    fadingOut = false;
    
    setVisible(true);
    toFront(true);
    startTimerHz(60);
}

void ProgressOverlay::hide()
{
    fadingIn = false;
    fadingOut = true;
    dismissible = false;
    // Re-enable cancel button for next time
    cancelButton.setButtonText("Cancel");
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.setEnabled(true);
}

//==============================================================================
void ProgressOverlay::onGenerationStarted()
{
    juce::Component::SafePointer<ProgressOverlay> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr)
            safeThis->show();
    });
}

void ProgressOverlay::onGenerationProgress(const GenerationProgress& progress)
{
    juce::Component::SafePointer<ProgressOverlay> safeThis(this);
    juce::MessageManager::callAsync([safeThis, progress] {
        if (safeThis == nullptr)
            return;
        safeThis->currentProgress = progress.progress;
        safeThis->currentStep = progress.stepName.isNotEmpty() ? progress.stepName : "Working...";
        safeThis->currentDetail = progress.message;
        safeThis->lastProgressSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        
        safeThis->stepLabel.setText(safeThis->currentStep, juce::dontSendNotification);
        safeThis->detailLabel.setText(safeThis->currentDetail, juce::dontSendNotification);
        const int pct = (int)(safeThis->currentProgress * 100.0);
        safeThis->percentLabel.setText(juce::String(pct) + "%", juce::dontSendNotification);
        safeThis->repaint();
    });
}

void ProgressOverlay::onGenerationCompleted(const juce::File& /*outputFile*/)
{
    juce::Component::SafePointer<ProgressOverlay> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis == nullptr)
            return;
        safeThis->currentProgress = 1.0;
        safeThis->dismissible = true;
        safeThis->stepLabel.setText("Complete!", juce::dontSendNotification);
        safeThis->detailLabel.setText("", juce::dontSendNotification);
        safeThis->percentLabel.setText("100%", juce::dontSendNotification);
        safeThis->cancelButton.setButtonText("Close");
        safeThis->cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
        safeThis->cancelButton.setEnabled(true);
        
        // Delay hide for visual feedback
        juce::Timer::callAfterDelay(350, [safeThis] {
            if (safeThis != nullptr)
                safeThis->hide();
        });
    });
}

void ProgressOverlay::onGenerationError(const juce::String& error)
{
    juce::Component::SafePointer<ProgressOverlay> safeThis(this);
    juce::MessageManager::callAsync([safeThis, error] {
        if (safeThis == nullptr)
            return;
        safeThis->dismissible = true;
        safeThis->stepLabel.setText("Error: " + error, juce::dontSendNotification);
        safeThis->detailLabel.setText("Click Close or outside to dismiss", juce::dontSendNotification);
        safeThis->stepLabel.setColour(juce::Label::textColourId, AppColours::error);
        safeThis->cancelButton.setButtonText("Close");
        safeThis->cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
        safeThis->cancelButton.setEnabled(true);
        
        // Delay hide for user to see error
        juce::Timer::callAfterDelay(2000, [safeThis] {
            if (safeThis != nullptr)
            {
                safeThis->hide();
                safeThis->stepLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            }
        });
    });
}

void ProgressOverlay::onConnectionStatusChanged(bool /*connected*/)
{
    // Not used in overlay
}

//==============================================================================
void ProgressOverlay::timerCallback()
{
    // Spinner animation
    spinnerAngle += 0.1f;
    if (spinnerAngle > juce::MathConstants<float>::twoPi)
        spinnerAngle -= juce::MathConstants<float>::twoPi;
    
    // Fade animation
    if (fadingIn)
    {
        fadeAlpha += 0.1f;
        if (fadeAlpha >= 1.0f)
        {
            fadeAlpha = 1.0f;
            fadingIn = false;
        }
    }
    else if (fadingOut)
    {
        fadeAlpha -= 0.1f;
        if (fadeAlpha <= 0.0f)
        {
            fadeAlpha = 0.0f;
            fadingOut = false;
            setVisible(false);
            stopTimer();
        }
    }

    if (isVisible() && !fadingOut)
    {
        const auto nowSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        const auto totalElapsed = (startTimeSeconds > 0.0) ? (nowSeconds - startTimeSeconds) : 0.0;
        const auto sinceProgress = (lastProgressSeconds > 0.0) ? (nowSeconds - lastProgressSeconds) : totalElapsed;

        if (currentStep.containsIgnoreCase("render") && sinceProgress > 5.0)
        {
            const int mins = (int)(totalElapsed / 60.0);
            const int secs = (int)totalElapsed % 60;
            juce::String elapsed = juce::String::formatted("%d:%02d", mins, secs);
            detailLabel.setText(currentDetail + " (elapsed " + elapsed + ")", juce::dontSendNotification);
        }
    }

    repaint();
}

//==============================================================================
void ProgressOverlay::addListener(Listener* listener)
{
    listeners.add(listener);
}

void ProgressOverlay::removeListener(Listener* listener)
{
    listeners.remove(listener);
}
