/*
  ==============================================================================

    WindowUtils.h

    Shared window positioning and monitor-bounds clamping helpers so popups,
    dialogs, and floating tool windows always remain fully inside the active
    monitor's usable work area (respecting taskbar and DPI scaling).

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace WindowUtils
{

/** Apply native Windows DWM dark title bar + dark caption colour (no-op on non-Windows). */
void applyDarkTitleBar(juce::TopLevelWindow& window);

inline juce::Rectangle<int> getSafeMonitorArea(juce::Component* referenceComponent = nullptr)
{
    auto& displays = juce::Desktop::getInstance().getDisplays();
    const juce::Displays::Display* display = nullptr;

    if (referenceComponent != nullptr)
    {
        auto* topLevel = referenceComponent->getTopLevelComponent();
        const auto refBounds = (topLevel != nullptr) ? topLevel->getScreenBounds()
                                                     : referenceComponent->getScreenBounds();
        if (!refBounds.isEmpty())
            display = displays.getDisplayForRect(refBounds);
    }

    if (display == nullptr)
        display = displays.getPrimaryDisplay();

    if (display == nullptr)
        return juce::Rectangle<int>(0, 0, 1280, 720);

    return display->userArea;
}

inline void fitAndCentreWindow(juce::TopLevelWindow& window,
                               int preferredWidth,
                               int preferredHeight,
                               juce::Component* referenceComponent = nullptr)
{
    const auto userArea = getSafeMonitorArea(referenceComponent != nullptr ? referenceComponent : &window);

    // Account for Windows native title bar + window frame borders so the title bar
    // and close button never clip off the top or edges of the monitor.
    const bool nativeTitleBar = window.isUsingNativeTitleBar();
    const int topFrameMargin = nativeTitleBar ? 42 : 14;
    const int sideFrameMargin = nativeTitleBar ? 16 : 14;
    const int bottomFrameMargin = nativeTitleBar ? 16 : 14;

    const auto usableClientBounds = juce::Rectangle<int>(
        userArea.getX() + sideFrameMargin,
        userArea.getY() + topFrameMargin,
        juce::jmax(320, userArea.getWidth() - sideFrameMargin * 2),
        juce::jmax(220, userArea.getHeight() - topFrameMargin - bottomFrameMargin));

    const int clampedWidth = juce::jlimit(280, usableClientBounds.getWidth(), preferredWidth);
    const int clampedHeight = juce::jlimit(180, usableClientBounds.getHeight(), preferredHeight);

    juce::Point<int> targetCentre = usableClientBounds.getCentre();
    if (referenceComponent != nullptr)
    {
        auto* topLevel = referenceComponent->getTopLevelComponent();
        const auto refBounds = (topLevel != nullptr) ? topLevel->getScreenBounds()
                                                     : referenceComponent->getScreenBounds();
        if (!refBounds.isEmpty())
            targetCentre = refBounds.getCentre();
    }

    juce::Rectangle<int> bounds(0, 0, clampedWidth, clampedHeight);
    bounds.setCentre(targetCentre);

    if (bounds.getX() < usableClientBounds.getX())
        bounds.setX(usableClientBounds.getX());
    if (bounds.getY() < usableClientBounds.getY())
        bounds.setY(usableClientBounds.getY());
    if (bounds.getRight() > usableClientBounds.getRight())
        bounds.setX(usableClientBounds.getRight() - bounds.getWidth());
    if (bounds.getBottom() > usableClientBounds.getBottom())
        bounds.setY(usableClientBounds.getBottom() - bounds.getHeight());

    // Final safety clamp in case window size equals usableClientBounds
    bounds.setX(juce::jmax(usableClientBounds.getX(), bounds.getX()));
    bounds.setY(juce::jmax(usableClientBounds.getY(), bounds.getY()));

    window.setBounds(bounds);
}

inline void constrainWindowToMonitor(juce::TopLevelWindow& window,
                                     juce::Component* referenceComponent = nullptr)
{
    const auto currentBounds = window.getBounds();
    if (currentBounds.isEmpty())
    {
        fitAndCentreWindow(window, 600, 480, referenceComponent);
        return;
    }

    const auto userArea = getSafeMonitorArea(referenceComponent != nullptr ? referenceComponent : &window);
    const bool nativeTitleBar = window.isUsingNativeTitleBar();
    const int topFrameMargin = nativeTitleBar ? 42 : 14;
    const int sideFrameMargin = nativeTitleBar ? 16 : 14;
    const int bottomFrameMargin = nativeTitleBar ? 16 : 14;

    const auto usableClientBounds = juce::Rectangle<int>(
        userArea.getX() + sideFrameMargin,
        userArea.getY() + topFrameMargin,
        juce::jmax(320, userArea.getWidth() - sideFrameMargin * 2),
        juce::jmax(220, userArea.getHeight() - topFrameMargin - bottomFrameMargin));

    auto clamped = currentBounds;
    clamped.setWidth(juce::jlimit(280, usableClientBounds.getWidth(), clamped.getWidth()));
    clamped.setHeight(juce::jlimit(180, usableClientBounds.getHeight(), clamped.getHeight()));

    if (clamped.getX() < usableClientBounds.getX())
        clamped.setX(usableClientBounds.getX());
    if (clamped.getY() < usableClientBounds.getY())
        clamped.setY(usableClientBounds.getY());
    if (clamped.getRight() > usableClientBounds.getRight())
        clamped.setX(usableClientBounds.getRight() - clamped.getWidth());
    if (clamped.getBottom() > usableClientBounds.getBottom())
        clamped.setY(usableClientBounds.getBottom() - clamped.getHeight());

    clamped.setX(juce::jmax(usableClientBounds.getX(), clamped.getX()));
    clamped.setY(juce::jmax(usableClientBounds.getY(), clamped.getY()));

    window.setBounds(clamped);
}

} // namespace WindowUtils
