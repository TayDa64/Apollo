/*
  ==============================================================================

    FloatingToolWindow.cpp

  ==============================================================================
*/

#include "FloatingToolWindow.h"
#include "WindowUtils.h"

FloatingToolWindow::FloatingToolWindow(const juce::String& title,
                                       juce::Colour backgroundColour,
                                       juce::Component* content)
    : juce::DocumentWindow(title, backgroundColour, juce::DocumentWindow::allButtons)
{
    setUsingNativeTitleBar(true);
    setResizable(true, false);

    // Content is owned elsewhere (e.g., MainComponent unique_ptr), so do NOT take ownership.
    if (content != nullptr)
        content->setVisible(true);
    setContentNonOwned(content, false);

    setVisible(false);
}

void FloatingToolWindow::present(int preferredWidth,
                                 int preferredHeight,
                                 juce::Component* referenceComponent)
{
    if (auto* content = getContentComponent())
        content->setVisible(true);

    if (isMinimised())
        setMinimised(false);

    if (!hasBeenPresented)
    {
        WindowUtils::fitAndCentreWindow(*this, preferredWidth, preferredHeight, referenceComponent);
        hasBeenPresented = true;
    }
    else
    {
        WindowUtils::constrainWindowToMonitor(*this, referenceComponent);
    }

    setVisible(true);
    resized();
    toFront(true);
}

void FloatingToolWindow::closeButtonPressed()
{
    // Graceful exit: hide the tool window, keep app running.
    setVisible(false);
}
