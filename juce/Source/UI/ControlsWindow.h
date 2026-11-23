/*
  ==============================================================================

    ControlsWindow.h

    Floating window wrapper for ControlsPanel.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "ControlsPanel.h"

class ControlsWindow : public juce::DocumentWindow
{
public:
    explicit ControlsWindow();

    void present(juce::Component* referenceComponent = nullptr);
    void closeButtonPressed() override;
    void resized() override;

    ControlsPanel* getControlsPanel() const;

private:
    class ScrollableHost : public juce::Component
    {
    public:
        explicit ScrollableHost(ControlsPanel* panelToOwn);
        void resized() override;
        ControlsPanel* getPanel() const { return panel; }

    private:
        juce::Viewport viewport;
        ControlsPanel* panel = nullptr;
    };

    bool hasBeenPresented = false;
};
