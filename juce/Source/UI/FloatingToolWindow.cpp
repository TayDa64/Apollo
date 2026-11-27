/*
  ==============================================================================

    FloatingToolWindow.cpp

  ==============================================================================
*/

#include "FloatingToolWindow.h"
#include "WindowUtils.h"

#if JUCE_WINDOWS
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace WindowUtils
{
void applyDarkTitleBar(juce::TopLevelWindow& window)
{
#if JUCE_WINDOWS
    auto* peer = window.getPeer();
    if (peer == nullptr)
        return;

    HWND hwnd = static_cast<HWND>(peer->getNativeHandle());
    if (hwnd == nullptr)
        return;

    using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static DwmSetWindowAttributeFn setAttrFn = []() -> DwmSetWindowAttributeFn {
        if (HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll"))
            return reinterpret_cast<DwmSetWindowAttributeFn>(::GetProcAddress(dwm, "DwmSetWindowAttribute"));
        return nullptr;
    }();

    if (setAttrFn == nullptr)
        return;

    // Enable dark title bar on Windows 10 20H1+ (attr 20) and older Win10 1809/1903 (attr 19)
    const BOOL useDarkMode = TRUE;
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    constexpr DWORD kDwmwaUseImmersiveDarkModeLegacy = 19;
    if (FAILED(setAttrFn(hwnd, kDwmwaUseImmersiveDarkMode, &useDarkMode, sizeof(useDarkMode))))
        setAttrFn(hwnd, kDwmwaUseImmersiveDarkModeLegacy, &useDarkMode, sizeof(useDarkMode));

    // Match Windows 11 caption & text colour to Apollo's AppColours::surface (#252526) & textPrimary (#E6E6EC)
    constexpr DWORD kDwmwaCaptionColor = 35;
    constexpr DWORD kDwmwaTextColor = 36;
    const COLORREF captionColor = RGB(0x25, 0x25, 0x26);
    const COLORREF textColor = RGB(0xE6, 0xE6, 0xEC);
    setAttrFn(hwnd, kDwmwaCaptionColor, &captionColor, sizeof(captionColor));
    setAttrFn(hwnd, kDwmwaTextColor, &textColor, sizeof(textColor));
#else
    juce::ignoreUnused(window);
#endif
}
} // namespace WindowUtils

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
    WindowUtils::applyDarkTitleBar(*this);
    resized();
    toFront(true);
}

void FloatingToolWindow::closeButtonPressed()
{
    // Graceful exit: hide the tool window, keep app running.
    setVisible(false);
    if (onWindowClosed)
        onWindowClosed();
}

bool FloatingToolWindow::keyPressed(const juce::KeyPress& key)
{
    if (onKeyPressed && onKeyPressed(key))
        return true;
    return juce::DocumentWindow::keyPressed(key);
}

bool FloatingToolWindow::keyStateChanged(bool isKeyDown)
{
    if (onKeyStateChanged && onKeyStateChanged(isKeyDown))
        return true;
    return juce::DocumentWindow::keyStateChanged(isKeyDown);
}
