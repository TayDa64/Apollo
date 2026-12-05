/*
  ==============================================================================

    PluginHostManager.cpp

    Implementation of mmg::PluginHostManager.

  ==============================================================================
*/

#include "PluginHostManager.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mmg
{

namespace
{

uint32_t fnv1a32(const juce::String& text) noexcept
{
    const auto utf8 = text.toRawUTF8();
    uint32_t hash = 2166136261u;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(utf8); *p != 0; ++p)
    {
        hash ^= static_cast<uint32_t>(*p);
        hash *= 16777619u;
    }
    return hash;
}

juce::String toLowerHex8(uint32_t value)
{
    static constexpr char kHexDigits[] = "0123456789abcdef";
    char buf[9];
    for (int i = 7; i >= 0; --i)
    {
        buf[i] = kHexDigits[value & 0x0fu];
        value >>= 4;
    }
    buf[8] = '\0';
    return juce::String(buf);
}

juce::String sanitizeSlug(const juce::String& rawName)
{
    juce::String slug;
    bool prevUnderscore = false;

    const juce::String trimmed = rawName.trim().toLowerCase();
    for (int i = 0; i < trimmed.length(); ++i)
    {
        const juce::juce_wchar ch = trimmed[i];
        const bool isAsciiLower = (ch >= 'a' && ch <= 'z');
        const bool isAsciiDigit = (ch >= '0' && ch <= '9');

        if (isAsciiLower || isAsciiDigit)
        {
            slug += ch;
            prevUnderscore = false;
        }
        else if (!prevUnderscore && slug.isNotEmpty())
        {
            slug += '_';
            prevUnderscore = true;
        }
    }

    while (slug.endsWithChar('_'))
        slug = slug.dropLastCharacters(1);

    if (slug.isEmpty())
        slug = "plugin";

    return slug;
}

bool pathsMatchPlatform(const juce::File& a, const juce::File& b)
{
#if JUCE_WINDOWS
    return a.getFullPathName().equalsIgnoreCase(b.getFullPathName());
#else
    return a.getFullPathName() == b.getFullPathName();
#endif
}

void addUniquePath(juce::FileSearchPath& target, const juce::File& folder)
{
    const juce::String fullPath = folder.getFullPathName().trim();
    if (fullPath.isEmpty())
        return;

    const int count = target.getNumPaths();
    for (int i = 0; i < count; ++i)
    {
        if (pathsMatchPlatform(target[i], folder))
            return;
    }

    target.add(folder);
}

bool writeTextAtomically(const juce::File& targetFile, const juce::String& content)
{
    const juce::File parentDir = targetFile.getParentDirectory();
    if (parentDir != juce::File() && !parentDir.exists())
        parentDir.createDirectory();

    juce::TemporaryFile tempFile(targetFile);
    if (!tempFile.getFile().replaceWithText(content, false, false, "\n"))
        return false;

    return tempFile.overwriteTargetFileWithTemporary();
}

} // namespace

//==============================================================================
class PluginHostManager::ScanWorkerThread : public juce::Thread
{
public:
    ScanWorkerThread(PluginHostManager& ownerIn,
                     juce::FileSearchPath pathsToScanIn,
                     std::function<void(const juce::String&, float)> onProgressIn,
                     std::function<void(int)> onCompleteIn,
                     std::shared_ptr<std::atomic<bool>> aliveTokenIn)
        : juce::Thread("ApolloVst3Scanner"),
          owner(ownerIn),
          pathsToScan(std::move(pathsToScanIn)),
          onProgress(std::move(onProgressIn)),
          onComplete(std::move(onCompleteIn)),
          aliveToken(std::move(aliveTokenIn))
    {
    }

    void run() override
    {
        auto token = aliveToken;
        auto progressCb = onProgress;

        auto bridgedProgress = [token, progressCb](const juce::String& pluginName, float progress)
        {
            if (!progressCb || !token->load(std::memory_order_acquire))
                return;

            if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            {
                juce::MessageManager::callAsync([token, progressCb, pluginName, progress]()
                {
                    if (token->load(std::memory_order_acquire))
                        progressCb(pluginName, progress);
                });
            }
            else
            {
                progressCb(pluginName, progress);
            }
        };

        const int instrumentCount = owner.scanVst3FoldersInternal(pathsToScan,
                                                                  bridgedProgress,
                                                                  &owner.cancelRequested);
        owner.scanning.store(false, std::memory_order_release);

        if (onComplete && token->load(std::memory_order_acquire) && !threadShouldExit())
        {
            auto completeCb = onComplete;
            if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            {
                juce::MessageManager::callAsync([token, completeCb, instrumentCount]()
                {
                    if (token->load(std::memory_order_acquire))
                        completeCb(instrumentCount);
                });
            }
            else
            {
                completeCb(instrumentCount);
            }
        }
    }

private:
    PluginHostManager& owner;
    juce::FileSearchPath pathsToScan;
    std::function<void(const juce::String&, float)> onProgress;
    std::function<void(int)> onComplete;
    std::shared_ptr<std::atomic<bool>> aliveToken;
};

//==============================================================================
PluginHostManager::PluginHostManager()
    : deadMansPedalFile(getDefaultDeadMansPedalFile()),
      aliveToken(std::make_shared<std::atomic<bool>>(true))
{
#if JUCE_PLUGINHOST_VST3
    formatManager.addFormat(std::make_unique<juce::VST3PluginFormat>());
#endif
}

PluginHostManager::~PluginHostManager()
{
    aliveToken->store(false, std::memory_order_release);
    cancelAsyncScan();
}

//==============================================================================
// Standard Paths & Deterministic ID Helpers
//==============================================================================

juce::FileSearchPath PluginHostManager::getDefaultVst3SearchPaths()
{
    juce::FileSearchPath paths;

#if JUCE_WINDOWS
    const juce::String commonProgramFiles = juce::SystemStats::getEnvironmentVariable(
        "COMMONPROGRAMFILES", "C:\\Program Files\\Common Files");
    addUniquePath(paths, juce::File(commonProgramFiles).getChildFile("VST3"));
    addUniquePath(paths, juce::File("C:\\Program Files\\Common Files\\VST3"));

    const juce::String localAppData = juce::SystemStats::getEnvironmentVariable(
        "LOCALAPPDATA",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory)
            .getChildFile("AppData")
            .getChildFile("Local")
            .getFullPathName());
    addUniquePath(paths,
                  juce::File(localAppData)
                      .getChildFile("Programs")
                      .getChildFile("Common")
                      .getChildFile("VST3"));
#elif JUCE_MAC
    addUniquePath(paths, juce::File("/Library/Audio/Plug-Ins/VST3"));
    addUniquePath(paths,
                  juce::File::getSpecialLocation(juce::File::userHomeDirectory)
                      .getChildFile("Library")
                      .getChildFile("Audio")
                      .getChildFile("Plug-Ins")
                      .getChildFile("VST3"));
#else
    addUniquePath(paths,
                  juce::File::getSpecialLocation(juce::File::userHomeDirectory)
                      .getChildFile(".vst3"));
    addUniquePath(paths, juce::File("/usr/lib/vst3"));
    addUniquePath(paths, juce::File("/usr/local/lib/vst3"));
#endif

    return paths;
}

juce::File PluginHostManager::getDefaultKnownPluginsFile()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("vst3_plugins.xml");
}

juce::File PluginHostManager::getDefaultDeadMansPedalFile()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("vst3_deadmanspedal.txt");
}

juce::File PluginHostManager::getDefaultCustomPathsFile()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("vst3_paths.json");
}

juce::String PluginHostManager::makeVst3CatalogId(const juce::PluginDescription& desc)
{
    const juce::String rawName = desc.name.trim().isNotEmpty()
        ? desc.name
        : (desc.descriptiveName.trim().isNotEmpty() ? desc.descriptiveName : juce::String("plugin"));
    const juce::String slug = sanitizeSlug(rawName);

    uint32_t uidValue = 0u;
    if (desc.uniqueId != 0)
        uidValue = static_cast<uint32_t>(desc.uniqueId);
    else if (desc.deprecatedUid != 0)
        uidValue = static_cast<uint32_t>(desc.deprecatedUid);
    else
        uidValue = fnv1a32(desc.fileOrIdentifier + "|" + rawName);

    return "vst3:" + slug + "_" + toLowerHex8(uidValue);
}

bool PluginHostManager::isVst3Id(const juce::String& instrumentId)
{
    const juce::String trimmed = instrumentId.trim();
    return trimmed.startsWithIgnoreCase("vst3:") && trimmed.length() > 5;
}

bool PluginHostManager::isVst3HostingEnabled() noexcept
{
#if JUCE_PLUGINHOST_VST3
    return true;
#else
    return false;
#endif
}

//==============================================================================
// Persistence & Search Paths
//==============================================================================

bool PluginHostManager::loadKnownPluginsFromDisk(const juce::File& xmlFile)
{
    if (!xmlFile.existsAsFile())
        return false;

    auto parsedXml = juce::XmlDocument::parse(xmlFile);
    if (parsedXml == nullptr)
        return false;

    knownPlugins.recreateFromXml(*parsedXml);

    juce::File pedalFile;
    {
        const juce::ScopedLock lock(configLock);
        pedalFile = deadMansPedalFile;
    }
    applyDeadMansPedalBlacklist(pedalFile);

    return true;
}

bool PluginHostManager::saveKnownPluginsToDisk(const juce::File& xmlFile) const
{
    auto xml = knownPlugins.createXml();
    if (xml == nullptr)
        return false;

    return writeTextAtomically(xmlFile, xml->toString());
}

void PluginHostManager::addCustomSearchPath(const juce::File& folder)
{
    const juce::ScopedLock lock(configLock);
    addUniquePath(customSearchPaths, folder);
}

void PluginHostManager::removeCustomSearchPath(const juce::File& folder)
{
    const juce::ScopedLock lock(configLock);
    juce::FileSearchPath filtered;
    const int count = customSearchPaths.getNumPaths();
    for (int i = 0; i < count; ++i)
    {
        if (!pathsMatchPlatform(customSearchPaths[i], folder))
            filtered.add(customSearchPaths[i]);
    }
    customSearchPaths = filtered;
}

void PluginHostManager::clearCustomSearchPaths()
{
    const juce::ScopedLock lock(configLock);
    customSearchPaths = juce::FileSearchPath();
}

juce::FileSearchPath PluginHostManager::getAllSearchPaths() const
{
    juce::FileSearchPath combined = getDefaultVst3SearchPaths();

    const juce::ScopedLock lock(configLock);
    const int count = customSearchPaths.getNumPaths();
    for (int i = 0; i < count; ++i)
        addUniquePath(combined, customSearchPaths[i]);

    return combined;
}

bool PluginHostManager::loadCustomSearchPathsFromDisk(const juce::File& jsonFile)
{
    if (!jsonFile.existsAsFile())
        return false;

    const juce::var parsed = juce::JSON::parse(jsonFile);
    if (!parsed.isObject())
        return false;

    const juce::var pathsVar = parsed.getProperty("paths", juce::var());
    if (!pathsVar.isArray())
        return false;

    juce::FileSearchPath loaded;
    if (const auto* arr = pathsVar.getArray())
    {
        for (const auto& entry : *arr)
        {
            const juce::String p = entry.toString().trim();
            if (p.isNotEmpty())
                addUniquePath(loaded, juce::File(p));
        }
    }

    const juce::ScopedLock lock(configLock);
    customSearchPaths = loaded;
    return true;
}

bool PluginHostManager::saveCustomSearchPathsToDisk(const juce::File& jsonFile) const
{
    juce::Array<juce::var> pathEntries;
    {
        const juce::ScopedLock lock(configLock);
        const int count = customSearchPaths.getNumPaths();
        for (int i = 0; i < count; ++i)
            pathEntries.add(customSearchPaths[i].getFullPathName());
    }

    auto* rootObj = new juce::DynamicObject();
    rootObj->setProperty("schema_version", 1);
    rootObj->setProperty("paths", juce::var(pathEntries));

    const juce::String jsonText = juce::JSON::toString(juce::var(rootObj), false);
    return writeTextAtomically(jsonFile, jsonText);
}

void PluginHostManager::setDeadMansPedalFile(const juce::File& file)
{
    const juce::ScopedLock lock(configLock);
    deadMansPedalFile = file;
}

juce::File PluginHostManager::getDeadMansPedalFile() const
{
    const juce::ScopedLock lock(configLock);
    return deadMansPedalFile;
}

//==============================================================================
// Crash-Safe VST3 Discovery
//==============================================================================

void PluginHostManager::applyDeadMansPedalBlacklist(const juce::File& pedalFile)
{
    if (!pedalFile.existsAsFile())
        return;

    juce::StringArray crashedEntries;
    pedalFile.readLines(crashedEntries);
    for (const auto& rawLine : crashedEntries)
    {
        const juce::String entry = rawLine.trim();
        if (entry.isNotEmpty())
            knownPlugins.addToBlacklist(entry);
    }
}

int PluginHostManager::scanVst3FoldersSync(
    const juce::FileSearchPath& paths,
    std::function<void(const juce::String& currentPlugin, float progress)> onProgress)
{
    return scanVst3FoldersInternal(paths, onProgress, nullptr);
}

int PluginHostManager::scanVst3FoldersInternal(
    const juce::FileSearchPath& paths,
    const std::function<void(const juce::String&, float)>& onProgress,
    const std::atomic<bool>* cancelFlag)
{
    const juce::ScopedLock lock(scanLock);

    juce::File pedalFile;
    {
        const juce::ScopedLock cfgLock(configLock);
        pedalFile = deadMansPedalFile;
    }

    // Absorb any plugin path left in the dead-man's-pedal file from a prior crash
    // BEFORE invoking the scanner, even if no VST3 files are present or VST3 hosting is off.
    applyDeadMansPedalBlacklist(pedalFile);

    if (pedalFile != juce::File())
    {
        const juce::File parentDir = pedalFile.getParentDirectory();
        if (parentDir != juce::File() && !parentDir.exists())
            parentDir.createDirectory();
    }

    bool cancelled = false;

#if JUCE_PLUGINHOST_VST3
    juce::AudioPluginFormat* vst3Format = nullptr;
    for (auto* fmt : formatManager.getFormats())
    {
        if (fmt != nullptr && fmt->getName().equalsIgnoreCase("VST3"))
        {
            vst3Format = fmt;
            break;
        }
    }

    if (vst3Format != nullptr && paths.getNumPaths() > 0)
    {
        juce::PluginDirectoryScanner scanner(knownPlugins,
                                             *vst3Format,
                                             paths,
                                             true,
                                             pedalFile,
                                             false);

        while (true)
        {
            if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_acquire))
            {
                cancelled = true;
                break;
            }

            const juce::String nextName = scanner.getNextPluginFileThatWillBeScanned();
            if (nextName.isEmpty())
                break;

            if (onProgress)
                onProgress(nextName, scanner.getProgress());

            juce::String scannedName;
            const bool hasMore = scanner.scanNextFile(true, scannedName);

            if (onProgress)
            {
                const juce::String reportName = scannedName.isNotEmpty() ? scannedName : nextName;
                onProgress(reportName, scanner.getProgress());
            }

            if (!hasMore)
                break;
        }
    }
#else
    juce::ignoreUnused(paths, onProgress, cancelFlag);
#endif

    // Clear stale entries from dead-man's pedal once absorbed into knownPlugins blacklist
    // and the scan finished cleanly without crashing or cancellation.
    if (!cancelled && pedalFile.existsAsFile())
        pedalFile.replaceWithText({}, false, false, "\n");

    return static_cast<int>(getInstrumentPlugins().size());
}

void PluginHostManager::scanVst3FoldersAsync(
    std::function<void(const juce::String&, float)> onProgress,
    std::function<void(int instrumentCount)> onComplete)
{
    cancelAsyncScan();

    cancelRequested.store(false, std::memory_order_release);
    scanning.store(true, std::memory_order_release);

    scanThread = std::make_unique<ScanWorkerThread>(*this,
                                                    getAllSearchPaths(),
                                                    std::move(onProgress),
                                                    std::move(onComplete),
                                                    aliveToken);
    scanThread->startThread();
}

bool PluginHostManager::isScanning() const noexcept
{
    return scanning.load(std::memory_order_acquire);
}

void PluginHostManager::cancelAsyncScan()
{
    cancelRequested.store(true, std::memory_order_release);

    if (scanThread != nullptr)
    {
        scanThread->signalThreadShouldExit();
        scanThread->stopThread(5000);
        scanThread.reset();
    }

    scanning.store(false, std::memory_order_release);
}

//==============================================================================
// Query & Instantiation
//==============================================================================

std::vector<ScannedPluginInfo> PluginHostManager::getInstrumentPlugins() const
{
    std::vector<ScannedPluginInfo> results;
    const auto types = knownPlugins.getTypes();
    results.reserve(static_cast<size_t>(types.size()));

    for (const auto& desc : types)
    {
        if (!desc.isInstrument)
            continue;

        if (desc.pluginFormatName.isNotEmpty()
            && !desc.pluginFormatName.equalsIgnoreCase("VST3"))
        {
            continue;
        }

        ScannedPluginInfo info;
        info.id = makeVst3CatalogId(desc);
        info.displayName = desc.name.isNotEmpty() ? desc.name : desc.descriptiveName;
        info.manufacturer = desc.manufacturerName;
        info.category = desc.category;
        info.fileOrIdentifier = desc.fileOrIdentifier;
        info.formatName = desc.pluginFormatName.isNotEmpty() ? desc.pluginFormatName : "VST3";
        info.isInstrument = desc.isInstrument;
        results.push_back(std::move(info));
    }

    std::sort(results.begin(), results.end(),
              [](const ScannedPluginInfo& a, const ScannedPluginInfo& b)
              {
                  const int nameCmp = a.displayName.compareIgnoreCase(b.displayName);
                  if (nameCmp != 0)
                      return nameCmp < 0;
                  return a.id < b.id;
              });

    return results;
}

std::optional<juce::PluginDescription> PluginHostManager::findDescriptionById(
    const juce::String& vst3Id) const
{
    const juce::String trimmed = vst3Id.trim();
    if (trimmed.isEmpty())
        return std::nullopt;

    const auto types = knownPlugins.getTypes();
    for (const auto& desc : types)
    {
        if (makeVst3CatalogId(desc).equalsIgnoreCase(trimmed)
            || desc.createIdentifierString() == trimmed)
        {
            return desc;
        }
    }

    return std::nullopt;
}

std::unique_ptr<IHostedInstrument> PluginHostManager::createHostedInstrument(
    const juce::String& vst3Id,
    double sampleRate,
    int blockSize,
    juce::String& outError)
{
    outError.clear();

    const auto descOpt = findDescriptionById(vst3Id);
    if (!descOpt.has_value())
    {
        outError = "VST3 plugin not found in known plugin list: " + vst3Id;
        return nullptr;
    }

    const juce::PluginDescription& desc = *descOpt;

    if (desc.fileOrIdentifier.isNotEmpty()
        && knownPlugins.getBlacklistedFiles().contains(desc.fileOrIdentifier))
    {
        outError = "VST3 plugin is blacklisted after a previous crash: " + desc.name;
        return nullptr;
    }

#if !JUCE_PLUGINHOST_VST3
    juce::ignoreUnused(sampleRate, blockSize);
    outError = "VST3 hosting is not enabled in this build (JUCE_PLUGINHOST_VST3=0).";
    return nullptr;
#else
    const double safeRate = (sampleRate > 0.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    const int safeBlockSize = juce::jmax(1, blockSize);

    auto instance = formatManager.createPluginInstance(desc, safeRate, safeBlockSize, outError);
    if (instance == nullptr)
    {
        if (outError.isEmpty())
            outError = "Failed to instantiate VST3 plugin: " + desc.name;
        return nullptr;
    }

    const juce::String stableId = makeVst3CatalogId(desc);
    const juce::String displayName = desc.name.isNotEmpty() ? desc.name : desc.descriptiveName;
    const juce::String fmtName = desc.pluginFormatName.isNotEmpty() ? desc.pluginFormatName : "VST3";

    auto hosted = std::make_unique<Vst3HostedInstrument>(std::move(instance),
                                                         stableId,
                                                         displayName,
                                                         fmtName);
    hosted->prepare(safeRate, safeBlockSize);
    return hosted;
#endif
}

const juce::KnownPluginList& PluginHostManager::getKnownPluginList() const
{
    return knownPlugins;
}

bool PluginHostManager::registerPluginDescription(const juce::PluginDescription& desc)
{
    return knownPlugins.addType(desc);
}

void PluginHostManager::clearKnownPlugins()
{
    knownPlugins.clear();
    knownPlugins.clearBlacklistedFiles();
}

} // namespace mmg
