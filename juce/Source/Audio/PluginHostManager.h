/*
  ==============================================================================

    PluginHostManager.h

    Crash-safe VST3 plugin discovery, dead-man's-pedal blacklisting, fast XML
    cache persistence (<5ms startup), background async scanning, and hosted
    instrument factory for Apollo.

  ==============================================================================
*/

#pragma once

#include "HostedPluginInstrument.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace mmg
{

//==============================================================================
struct ScannedPluginInfo
{
    juce::String id;
    juce::String displayName;
    juce::String manufacturer;
    juce::String category;
    juce::String fileOrIdentifier;
    juce::String formatName;
    bool isInstrument = true;
};

//==============================================================================
/**
    Manages VST3 plugin search paths, crash-safe scanning (dead-man's pedal),
    persistent KnownPluginList XML caching, and IHostedInstrument instantiation.
*/
class PluginHostManager
{
public:
    PluginHostManager();
    ~PluginHostManager();

    //==========================================================================
    // Standard Paths & Deterministic ID Helpers
    //==========================================================================

    /** Returns platform-standard VST3 search directories. */
    static juce::FileSearchPath getDefaultVst3SearchPaths();

    /** Default known plugins XML cache: ~/.apollo/vst3_plugins.xml */
    static juce::File getDefaultKnownPluginsFile();

    /** Default crash-protection dead-man's-pedal file: ~/.apollo/vst3_deadmanspedal.txt */
    static juce::File getDefaultDeadMansPedalFile();

    /** Default user custom VST3 search paths JSON: ~/.apollo/vst3_paths.json */
    static juce::File getDefaultCustomPathsFile();

    /** Deterministic stable catalog ID: "vst3:<sanitized_name>_<hex_uid>". */
    static juce::String makeVst3CatalogId(const juce::PluginDescription& desc);

    /** Returns true if instrumentId has a valid "vst3:" prefix and non-empty body. */
    static bool isVst3Id(const juce::String& instrumentId);

    /** Returns true if this binary was compiled with JUCE_PLUGINHOST_VST3 enabled. */
    static bool isVst3HostingEnabled() noexcept;

    //==========================================================================
    // Persistence & Search Paths
    //==========================================================================

    /** Loads cached KnownPluginList XML from disk (<5ms startup).
        Also absorbs any pending dead-man's-pedal entries into the blacklist. */
    bool loadKnownPluginsFromDisk(const juce::File& xmlFile = getDefaultKnownPluginsFile());

    /** Atomically writes KnownPluginList XML to disk via juce::TemporaryFile. */
    bool saveKnownPluginsToDisk(const juce::File& xmlFile = getDefaultKnownPluginsFile()) const;

    /** Adds a user-specified VST3 search directory (deduplicated). */
    void addCustomSearchPath(const juce::File& folder);

    /** Removes a previously added custom VST3 search directory. */
    void removeCustomSearchPath(const juce::File& folder);

    /** Removes all custom VST3 search directories. */
    void clearCustomSearchPaths();

    /** Returns default platform VST3 paths combined with any custom search paths. */
    juce::FileSearchPath getAllSearchPaths() const;

    /** Loads custom search paths from JSON (~/.apollo/vst3_paths.json). */
    bool loadCustomSearchPathsFromDisk(const juce::File& jsonFile = getDefaultCustomPathsFile());

    /** Atomically saves custom search paths to JSON via juce::TemporaryFile. */
    bool saveCustomSearchPathsToDisk(const juce::File& jsonFile = getDefaultCustomPathsFile()) const;

    /** Overrides the dead-man's-pedal file path (useful for isolated unit tests). */
    void setDeadMansPedalFile(const juce::File& file);

    /** Returns the active dead-man's-pedal file path. */
    juce::File getDeadMansPedalFile() const;

    //==========================================================================
    // Crash-Safe VST3 Discovery
    //==========================================================================

    /**
        Synchronously scans the provided directories for VST3 plugins using
        juce::PluginDirectoryScanner with dead-man's-pedal crash protection.
        Any plugin left in deadMansPedalFile from a prior crash is automatically
        blacklisted before scanning continues.

        Returns the total count of known VST3 instrument plugins after scanning.
    */
    int scanVst3FoldersSync(const juce::FileSearchPath& paths,
                            std::function<void(const juce::String& currentPlugin, float progress)> onProgress = nullptr);

    /**
        Runs VST3 folder scanning on a background juce::Thread so the UI thread
        never blocks. Invokes onProgress and onComplete on the JUCE message thread
        via juce::MessageManager::callAsync.
    */
    void scanVst3FoldersAsync(std::function<void(const juce::String&, float)> onProgress,
                              std::function<void(int instrumentCount)> onComplete);

    /** Returns true while an async background scan thread is active. */
    bool isScanning() const noexcept;

    /** Requests cancellation of an active background scan and waits for it to stop. */
    void cancelAsyncScan();

    //==========================================================================
    // Query & Instantiation
    //==========================================================================

    /** Returns all known instrument plugins, deterministically sorted by name/id. */
    std::vector<ScannedPluginInfo> getInstrumentPlugins() const;

    /** Finds a PluginDescription matching a catalog ID ("vst3:...") or JUCE identifier string. */
    std::optional<juce::PluginDescription> findDescriptionById(const juce::String& vst3Id) const;

    /** Instantiates and prepares a hosted VST3 instrument for the given catalog ID. */
    std::unique_ptr<IHostedInstrument> createHostedInstrument(const juce::String& vst3Id,
                                                              double sampleRate,
                                                              int blockSize,
                                                              juce::String& outError);

    /** Direct read-only access to the underlying KnownPluginList. */
    const juce::KnownPluginList& getKnownPluginList() const;

    /** Adds a PluginDescription directly to the known list (useful for tests). */
    bool registerPluginDescription(const juce::PluginDescription& desc);

    /** Clears all known plugin descriptions and blacklisted entries. */
    void clearKnownPlugins();

private:
    class ScanWorkerThread;

    int scanVst3FoldersInternal(const juce::FileSearchPath& paths,
                                const std::function<void(const juce::String&, float)>& onProgress,
                                const std::atomic<bool>* cancelFlag);
    void applyDeadMansPedalBlacklist(const juce::File& pedalFile);

    juce::AudioPluginFormatManager formatManager;
    juce::KnownPluginList knownPlugins;

    mutable juce::CriticalSection configLock;
    juce::CriticalSection scanLock;

    juce::FileSearchPath customSearchPaths;
    juce::File deadMansPedalFile;

    std::shared_ptr<std::atomic<bool>> aliveToken;
    std::atomic<bool> scanning { false };
    std::atomic<bool> cancelRequested { false };
    std::unique_ptr<ScanWorkerThread> scanThread;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginHostManager)
};

} // namespace mmg
