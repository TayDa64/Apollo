/*
  ==============================================================================

    ControlsWindow.cpp

  ==============================================================================
*/

#include "ControlsWindow.h"
#include "Theme/ColourScheme.h"
#include "WindowUtils.h"

ControlsWindow::ScrollableHost::ScrollableHost(ControlsPanel* panelToOwn)
    : panel(panelToOwn)
{
    viewport.setViewedComponent(panel, true);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);
}

void ControlsWindow::ScrollableHost::resized()
{
    viewport.setBounds(getLocalBounds());
    if (panel != nullptr)
    {
        const int scrollW = viewport.getScrollBarThickness();
        const int contentW = juce::jmax(520, getWidth() - scrollW);
        const int contentH = juce::jmax(710, getHeight());
        panel->setBounds(0, 0, contentW, contentH);
    }
}

ControlsWindow::ControlsWindow()
    : juce::DocumentWindow(
        "Generation Controls",
        AppColours::background,
        juce::DocumentWindow::allButtons)
{
    setUsingNativeTitleBar(true);
    setResizable(true, false);

    auto* host = new ScrollableHost(new ControlsPanel());
    host->setSize(640, 700);
    setContentOwned(host, true);

    WindowUtils::fitAndCentreWindow(*this, 640, 700, nullptr);
    setVisible(false);
}

void ControlsWindow::present(juce::Component* referenceComponent)
{
    if (isMinimised())
        setMinimised(false);

    if (!hasBeenPresented)
    {
        WindowUtils::fitAndCentreWindow(*this, 640, 700, referenceComponent);
        hasBeenPresented = true;
    }
    else
    {
        WindowUtils::constrainWindowToMonitor(*this, referenceComponent);
    }

    setVisible(true);
    WindowUtils::applyDarkTitleBar(*this);
    resized();
    toFront(true);
}

void ControlsWindow::resized()
{
    juce::DocumentWindow::resized();
}

void ControlsWindow::closeButtonPressed()
{
    setVisible(false);
}

ControlsPanel* ControlsWindow::getControlsPanel() const
{
    if (auto* host = dynamic_cast<ScrollableHost*>(getContentComponent()))
        return host->getPanel();
    return nullptr;
}
