/*
  ==============================================================================

    Multimodal AI Music Generator
    Main Application Entry Point
    
    This file initializes the JUCE application and creates the main window.

  ==============================================================================
*/

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "MainComponent.h"
#include "Application/AppState.h"
#include "Audio/AudioEngine.h"
#include "UI/Theme/AppLookAndFeel.h"
#include "UI/Theme/LayoutConstants.h"
#include "UI/WindowUtils.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

#if JUCE_WINDOWS
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

//==============================================================================
// Application info (replaces auto-generated ProjectInfo)
namespace ProjectInfo
{
    static constexpr const char* projectName = "Apollo";
    static constexpr const char* companyName = "Apollo Audio";
    static constexpr const char* versionString = "2.0.0";
    static constexpr int versionNumber = 0x20000;
}

//==============================================================================
/**
    Main application class for the AI Music Generator.
    
    Handles application lifecycle:
    - Startup and shutdown
    - Window management
    - Global state management
*/
class MultimodalMusicGenApplication : public juce::JUCEApplication
{
public:
    //==============================================================================
    MultimodalMusicGenApplication() {}

    //==============================================================================
    const juce::String getApplicationName() override       
    { 
        return ProjectInfo::projectName; 
    }
    
    const juce::String getApplicationVersion() override    
    { 
        return ProjectInfo::versionString; 
    }
    
    bool moreThanOneInstanceAllowed() override             
    { 
        return false; 
    }

    //==============================================================================
    void initialise(const juce::String& commandLine) override
    {
        juce::ignoreUnused(commandLine);
        
        // Initialize look and feel
        lookAndFeel = std::make_unique<AppLookAndFeel>();
        juce::LookAndFeel::setDefaultLookAndFeel(lookAndFeel.get());
        
        // Initialize application state
        appState = std::make_unique<AppState>();
        
        // Initialize audio engine
        audioEngine = std::make_unique<mmg::AudioEngine>();
        auto audioError = audioEngine->initialise();
        if (audioError.isNotEmpty())
        {
            DBG("Warning: Audio engine initialization failed: " + audioError);
            // Continue anyway - user can fix audio settings later
        }
        
        // Create main window
        mainWindow = std::make_unique<MainWindow>(getApplicationName(), *appState, *audioEngine);
        
        DBG("=== AI Music Generator Started ===");
    }

    void shutdown() override
    {
        DBG("=== AI Music Generator Shutting Down ===");

        // Hard-exit watchdog started BEFORE mainWindow destruction so even if
        // ~MainComponent(), Python server stop, or a wedged Windows USB/ASIO/WASAPI/WinMM
        // driver hangs teardown, Apollo.exe can NEVER linger as a windowless zombie.
        std::atomic<bool> shutdownDone { false };
        std::thread exitWatchdog([&shutdownDone]()
        {
            for (int i = 0; i < 80; ++i) // 4.0 s grace window for clean shutdown
            {
                if (shutdownDone.load(std::memory_order_acquire))
                    return;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!shutdownDone.load(std::memory_order_acquire))
                std::_Exit(0);
        });
        
        // Save application state
        if (appState)
            appState->saveSettings();
        
        // Clean up (order matters!)
        mainWindow = nullptr;
        
        // Shutdown audio engine before destroying
        if (audioEngine)
            audioEngine->shutdown();
        audioEngine = nullptr;
        
        appState = nullptr;
        
        // Reset look and feel
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        lookAndFeel = nullptr;

        shutdownDone.store(true, std::memory_order_release);
        if (exitWatchdog.joinable())
            exitWatchdog.join();

        // Post-shutdown CRT/DLL guard: if a detached third-party WinMM/ASIO/WASAPI driver
        // thread blocks Windows DLL_PROCESS_DETACH after WinMain returns, terminate cleanly.
       #if JUCE_WINDOWS
        std::thread([]()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(2000));
            std::_Exit(0);
        }).detach();
       #endif
    }

    //==============================================================================
    void systemRequestedQuit() override
    {
        // Check for unsaved changes (recorded notes, track edits, FX, or MPC pads)
        if (appState && appState->hasUnsavedChanges())
        {
            auto options = juce::MessageBoxOptions()
                .withIconType(juce::MessageBoxIconType::QuestionIcon)
                .withTitle("Unsaved Changes")
                .withMessage("You have unsaved changes (recorded notes or project edits). Do you want to save before quitting?")
                .withButton("Save")
                .withButton("Don't Save")
                .withButton("Cancel");
            
            juce::AlertWindow::showAsync(options, [this](int result)
            {
                if (result == 1) // Save
                {
                    if (mainWindow != nullptr)
                    {
                        if (auto* mc = mainWindow->getMainComponent())
                        {
                            mc->promptSaveProject(false, false, [this](bool saved)
                            {
                                if (saved)
                                    quit();
                            });
                            return;
                        }
                    }
                    if (appState && appState->saveProject())
                        quit();
                }
                else if (result == 2) // Don't Save
                {
                    quit();
                }
                // Cancel (0 or 3) - keep Apollo open
            });
        }
        else
        {
            quit();
        }
    }

    void anotherInstanceStarted(const juce::String& commandLine) override
    {
        juce::ignoreUnused(commandLine);
        
        // Bring existing window to front
        if (mainWindow)
            mainWindow->toFront(true);
    }

    //==============================================================================
    /**
        Main application window.
        
        Manages the window frame and contains the MainComponent.
    */
    class MainWindow : public juce::DocumentWindow
    {
    public:
        MainWindow(juce::String name, AppState& state, mmg::AudioEngine& engine)
            : DocumentWindow(name,
                            juce::Desktop::getInstance().getDefaultLookAndFeel()
                                .findColour(juce::ResizableWindow::backgroundColourId),
                            DocumentWindow::allButtons),
              appState(state),
              audioEngine(engine)
        {
            setUsingNativeTitleBar(true);
            setContentOwned(new MainComponent(appState, audioEngine), true);

            #if JUCE_IOS || JUCE_ANDROID
                setFullScreen(true);
            #else
                // Always enable resizing. If we only do this on first launch,
                // restored sessions can become non-resizable.
                setResizable(true, true);

                // Set minimum size using Layout constants for responsive design
                setResizeLimits(Layout::minWindowWidth, Layout::minWindowHeight, 4096, 4096);

                // Restore window bounds from saved state
                auto savedBounds = appState.getWindowBounds();
                if (savedBounds.isEmpty())
                {
                    // Default size using Layout constants, centered
                    centreWithSize(Layout::defaultWindowWidth, Layout::defaultWindowHeight);
                }
                else
                {
                    // If the saved bounds are off-screen (monitor changes) or look like a maximized window,
                    // start at a sensible default size instead of forcing full-screen every launch.
                    const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(savedBounds);
                    const auto userArea = (display != nullptr)
                        ? display->userArea
                        : juce::Desktop::getInstance().getDisplays().getMainDisplay().userArea;

                    const bool offScreen = ! userArea.intersects(savedBounds);
                    const bool looksMaximized = savedBounds.getWidth() >= (userArea.getWidth() - 8)
                                              && savedBounds.getHeight() >= (userArea.getHeight() - 8);

                    if (offScreen || looksMaximized)
                        centreWithSize(Layout::defaultWindowWidth, Layout::defaultWindowHeight);
                    else
                        // Clamp saved bounds to current resize limits.
                        setBoundsConstrained(savedBounds);
                }
            #endif

            setVisible(true);
            WindowUtils::applyDarkTitleBar(*this);
            toFront(true);

            juce::Component::SafePointer<MainWindow> safeThis(this);
            juce::MessageManager::callAsync([safeThis]()
            {
                if (auto* win = safeThis.getComponent())
                {
                    if (!win->isMinimised())
                    {
                        win->toFront(true);
                       #if JUCE_WINDOWS
                        if (auto hwnd = static_cast<HWND>(win->getWindowHandle()))
                        {
                            if (!IsIconic(hwnd))
                                SetForegroundWindow(hwnd);
                        }
                       #endif
                    }
                }
            });
        }

        MainComponent* getMainComponent() { return dynamic_cast<MainComponent*>(getContentComponent()); }

        void closeButtonPressed() override
        {
            // Save window bounds before closing
            appState.setWindowBounds(getBounds());
            
            JUCEApplication::getInstance()->systemRequestedQuit();
        }
        
        void moved() override
        {
            DocumentWindow::moved();
            if (isVisible())
                appState.setWindowBounds(getBounds());
        }
        
        void resized() override
        {
            DocumentWindow::resized();
            if (isVisible())
                appState.setWindowBounds(getBounds());
        }

    private:
        AppState& appState;
        mmg::AudioEngine& audioEngine;
        
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };

private:
    std::unique_ptr<MainWindow> mainWindow;
    std::unique_ptr<AppState> appState;
    std::unique_ptr<mmg::AudioEngine> audioEngine;
    std::unique_ptr<AppLookAndFeel> lookAndFeel;
};

//==============================================================================
// Application instantiation
START_JUCE_APPLICATION(MultimodalMusicGenApplication)
