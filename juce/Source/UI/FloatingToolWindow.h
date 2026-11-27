/*
  ==============================================================================

    FloatingToolWindow.h

    Simple reusable floating window that hides on close.
    Used for tool panels (Instruments, Expansions, etc.) without transferring
    ownership of the content component.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

class FloatingToolWindow : public juce::DocumentWindow
{
public:
    FloatingToolWindow(const juce::String& title,
                       juce::Colour backgroundColour,
                       juce::Component* content);

    void present(int preferredWidth,
                 int preferredHeight,
                 juce::Component* referenceComponent = nullptr);

    void closeButtonPressed() override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    std::function<void()> onWindowClosed;
    std::function<bool(const juce::KeyPress&)> onKeyPressed;
    std::function<bool(bool)> onKeyStateChanged;

private:
    bool hasBeenPresented = false;
};
