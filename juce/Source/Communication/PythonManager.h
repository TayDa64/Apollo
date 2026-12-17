/*
  ==============================================================================

    PythonManager.h
    
    Manages the Python backend process.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <atomic>
#include <functional>
#include <memory>
#include <thread>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

//==============================================================================
/**
    Manages the Python backend server process.
    
    Can automatically start and stop the Python server.
*/
class PythonManager
{
public:
    //==============================================================================
    PythonManager();
    ~PythonManager();
    
    //==============================================================================
    /**
        Start the Python server.
        
        @param pythonPath   Path to Python executable (auto-detect if empty)
        @param scriptPath   Path to main.py
        @param port         Server port
        @param verbose      Enable verbose output
        @return             True if server started successfully or existing server is reused
    */
    bool startServer(const juce::String& pythonPath = {},
                    const juce::String& scriptPath = {},
                    int port = 9000,
                    bool verbose = true);

    /**
        Start the Python server asynchronously on a worker thread and invoke
        onComplete on the JUCE message thread (if running) when finished.
    */
    void startServerAsync(const juce::String& pythonPath = {},
                          const juce::String& scriptPath = {},
                          int port = 9000,
                          bool verbose = false,
                          std::function<void(bool)> onComplete = {});
    
    /**
        Stop the Python server.
    */
    void stopServer();
    
    /**
        Check if server is running.
    */
    bool isRunning() const;
    
    /**
        Get process ID of running server.
    */
    int getProcessId() const;
    
    //==============================================================================
    /**
        Fast non-blocking check whether a UDP server is already bound to the given port.
    */
    static bool isPortAlreadyInUse(int port) noexcept;

    /**
        Resolve bundled standalone Python executable relative to an executable directory.
        Returns <exeDir>/python/python.exe on Windows (or <exeDir>/python/bin/python3 on POSIX)
        if it exists as a file, otherwise an empty juce::File.
    */
    static juce::File resolveBundledPythonInDir(const juce::File& exeDir);

    /**
        Resolve standalone installed working directory when multimodal_gen lives beside the executable.
        Returns exeDir if <exeDir>/multimodal_gen exists as a directory, otherwise an empty juce::File.
    */
    static juce::File resolveStandaloneWorkingDir(const juce::File& exeDir);

    /**
        Find Python executable on the system.
    */
    static juce::String findPython();
    
    /**
        Find the main.py script relative to the executable.
    */
    static juce::File findMainScript();

private:
    //==============================================================================
    mutable juce::CriticalSection processLock;
    std::shared_ptr<std::atomic<bool>> aliveToken { std::make_shared<std::atomic<bool>>(true) };
    std::thread asyncLaunchThread;
    std::unique_ptr<juce::ChildProcess> process;
#if JUCE_WINDOWS
    HANDLE serverProcessHandle = nullptr;
    DWORD serverPid = 0;
#endif
    int serverPort = 0;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PythonManager)
};
