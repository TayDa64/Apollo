/*
  ==============================================================================

    AppState.cpp
    
    Implementation of application state management.

  ==============================================================================
*/

#include "AppState.h"
#include "AppConfig.h"
#include <vector>

namespace
{
    bool hasKnownAssetFileExtension(const juce::String& pathStr)
    {
        const auto lower = pathStr.trim().toLowerCase();
        return lower.endsWith(".sf2")
            || lower.endsWith(".sfz")
            || lower.endsWith(".wav")
            || lower.endsWith(".mp3")
            || lower.endsWith(".flac")
            || lower.endsWith(".aif")
            || lower.endsWith(".aiff")
            || lower.endsWith(".ogg")
            || lower.endsWith(".mid")
            || lower.endsWith(".midi");
    }

    bool extractPrefixedInstrumentPath(const juce::String& instrumentId,
                                       juce::String& prefixOut,
                                       juce::String& payloadOut)
    {
        static const char* const kPrefixes[] = { "sample:", "sf2:", "sfz:" };
        for (const char* p : kPrefixes)
        {
            const juce::String prefix(p);
            if (instrumentId.startsWith(prefix))
            {
                const juce::String payload = instrumentId.substring(prefix.length());
                if (payload.isEmpty())
                    return false;
                prefixOut = prefix;
                payloadOut = payload;
                return true;
            }
        }
        return false;
    }

    bool looksLikeRelativeAssetPath(const juce::String& payload, const juce::File& baseDir)
    {
        if (payload.isEmpty() || juce::File::isAbsolutePath(payload))
            return false;
        if (baseDir.getChildFile(payload).existsAsFile())
            return true;
        return payload.containsChar('/')
            || payload.containsChar('\\')
            || hasKnownAssetFileExtension(payload);
    }
}

//==============================================================================
AppState::AppState()
{
    loadSettings();
    projectState.addStateListener(this);
}

AppState::~AppState()
{
    projectState.removeStateListener(this);
    saveSettings();
}

//==============================================================================
juce::File AppState::getSettingsFile() const
{
    auto appDataDir = juce::File::getSpecialLocation(
        juce::File::userApplicationDataDirectory
    ).getChildFile(AppConfig::companyName)
     .getChildFile(AppConfig::appName);
    
    appDataDir.createDirectory();
    
    return appDataDir.getChildFile("settings.xml");
}

void AppState::loadSettings()
{
    juce::PropertiesFile::Options options;
    options.applicationName = AppConfig::appName;
    options.filenameSuffix = ".xml";
    options.folderName = AppConfig::companyName;
    options.osxLibrarySubFolder = "Application Support";
    
    settings = std::make_unique<juce::PropertiesFile>(getSettingsFile(), options);

    if (settings)
    {
        cachedPlanTier = ApolloMonetization::planTierFromString(
            settings->getValue("planTier", "free"));

        const auto savedFeedUrl = settings->getValue("sponsorFeedUrl", "").trim();
        cachedSponsorFeedUrl = ApolloMonetization::isSafeHttpsUrl(savedFeedUrl)
            ? savedFeedUrl
            : juce::String();
    }

    cachedLicenseState = licenseManager.loadCachedLicense();
    if (cachedLicenseState.isEntitled())
    {
        cachedPlanTier = cachedLicenseState.planTier;
    }
    else if (cachedLicenseState.status == "expired" || cachedLicenseState.status == "revoked")
    {
        cachedPlanTier = ApolloMonetization::PlanTier::Free;
    }

    loadSponsorDailyImpressionsFromSettings();
}

void AppState::saveSettings()
{
    if (settings)
        settings->saveIfNeeded();
}

//==============================================================================
juce::Rectangle<int> AppState::getWindowBounds() const
{
    if (!settings)
        return {};
    
    return juce::Rectangle<int>(
        settings->getIntValue("windowX", 0),
        settings->getIntValue("windowY", 0),
        settings->getIntValue("windowWidth", 0),
        settings->getIntValue("windowHeight", 0)
    );
}

void AppState::setWindowBounds(const juce::Rectangle<int>& bounds)
{
    if (!settings)
        return;
    
    settings->setValue("windowX", bounds.getX());
    settings->setValue("windowY", bounds.getY());
    settings->setValue("windowWidth", bounds.getWidth());
    settings->setValue("windowHeight", bounds.getHeight());
}

//==============================================================================
void AppState::newProject()
{
    projectState.newProject();
    currentProjectFile = juce::File();
    currentGeneration = GenerationState();
    hasGeneratedContent = false;
    referenceBpm = 0;
    unsavedChanges = false;

    listeners.call(&Listener::onNewProjectCreated);
    listeners.call(&Listener::onSessionContextChanged);
}

bool AppState::loadProject(const juce::File& file)
{
    if (!file.existsAsFile())
        return false;
    
    // Try loading with ProjectState (XML/ValueTree)
    if (projectState.loadProject(file))
    {
        auto projectDir = file.getParentDirectory();
        currentGeneration = GenerationState();
        hasGeneratedContent = false;
        referenceBpm = 0;

        // Sync legacy state from ProjectState
        auto genNode = projectState.getState().getChildWithName(Project::IDs::GENERATION);
        if (genNode.isValid())
        {
            currentGeneration.prompt = genNode.getProperty(Project::IDs::prompt);
            const int loadedBpm = (int)genNode.getProperty(Project::IDs::bpm, 90);
            currentGeneration.bpm = (loadedBpm >= 40 && loadedBpm <= 240) ? loadedBpm : 90;
            currentGeneration.key = genNode.getProperty(Project::IDs::key);
            currentGeneration.genre = genNode.getProperty(Project::IDs::genre);
            
            juce::String midiPath = genNode.getProperty(Project::IDs::midiPath).toString();
            if (midiPath.isNotEmpty())
            {
                currentGeneration.midiFile = juce::File::isAbsolutePath(midiPath)
                    ? juce::File(midiPath)
                    : projectDir.getChildFile(midiPath);
                genNode.setProperty(Project::IDs::midiPath, currentGeneration.midiFile.getFullPathName(), nullptr);
            }
                
            juce::String audioPath = genNode.getProperty(Project::IDs::audioPath).toString();
            if (audioPath.isNotEmpty())
            {
                currentGeneration.audioFile = juce::File::isAbsolutePath(audioPath)
                    ? juce::File(audioPath)
                    : projectDir.getChildFile(audioPath);
                genNode.setProperty(Project::IDs::audioPath, currentGeneration.audioFile.getFullPathName(), nullptr);
            }
        }
        
        // Resolve TRACK paths (and nested AUDIO_CLIP / prefixed instrumentId paths): relative -> absolute
        auto mixerNode = projectState.getMixerNode();
        if (mixerNode.isValid())
        {
            for (auto child : mixerNode)
            {
                if (child.hasType(Project::IDs::TRACK))
                {
                    juce::String pathStr = child.getProperty(Project::IDs::path).toString();
                    if (pathStr.isNotEmpty() && !juce::File::isAbsolutePath(pathStr))
                    {
                        auto resolved = projectDir.getChildFile(pathStr);
                        child.setProperty(Project::IDs::path, resolved.getFullPathName(), nullptr);
                    }

                    juce::String instPrefix;
                    juce::String instPayload;
                    const juce::String instId = child.getProperty(Project::IDs::instrumentId).toString();
                    if (extractPrefixedInstrumentPath(instId, instPrefix, instPayload)
                        && looksLikeRelativeAssetPath(instPayload, projectDir))
                    {
                        auto resolved = projectDir.getChildFile(instPayload);
                        child.setProperty(Project::IDs::instrumentId,
                                          instPrefix + resolved.getFullPathName(),
                                          nullptr);
                    }

                    auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
                    if (clipsNode.isValid())
                    {
                        for (auto clipNode : clipsNode)
                        {
                            if (!clipNode.hasType(Project::IDs::AUDIO_CLIP))
                                continue;
                            const juce::String clipPath = clipNode.getProperty(Project::IDs::path).toString();
                            if (clipPath.isNotEmpty() && !juce::File::isAbsolutePath(clipPath))
                            {
                                auto resolved = projectDir.getChildFile(clipPath);
                                clipNode.setProperty(Project::IDs::path, resolved.getFullPathName(), nullptr);
                            }
                        }
                    }
                }
            }
        }
        
        // Resolve INSTRUMENT paths: relative -> absolute
        auto instsNode = projectState.getInstrumentsNode();
        if (instsNode.isValid())
        {
            for (auto child : instsNode)
            {
                if (child.hasType(Project::IDs::INSTRUMENT))
                {
                    juce::String pathStr = child.getProperty(Project::IDs::path).toString();
                    if (pathStr.isNotEmpty() && !juce::File::isAbsolutePath(pathStr))
                    {
                        auto resolved = projectDir.getChildFile(pathStr);
                        child.setProperty(Project::IDs::path, resolved.getFullPathName(), nullptr);
                    }
                }
            }
        }
        
        projectState.markClean();
        currentProjectFile = file;
        unsavedChanges = false;
        hasGeneratedContent = hasGeneratedOrLoadedContent();
        referenceBpm = (hasGeneratedContent && currentGeneration.bpm >= 40 && currentGeneration.bpm <= 240)
            ? currentGeneration.bpm
            : 0;
        addRecentFile(file);

        listeners.call(&Listener::onProjectLoaded, file);
        listeners.call(&Listener::onSessionContextChanged);
        return true;
    }
    
    // Fallback to legacy JSON loading
    auto json = juce::JSON::parse(file);
    if (json.isObject())
    {
        auto* obj = json.getDynamicObject();
        if (obj)
        {
            currentGeneration = GenerationState();
            hasGeneratedContent = false;
            referenceBpm = 0;

            currentGeneration.prompt = obj->getProperty("prompt").toString();
            const int loadedBpm = (int)obj->getProperty("bpm");
            currentGeneration.bpm = (loadedBpm >= 40 && loadedBpm <= 240) ? loadedBpm : 90;
            currentGeneration.key = obj->getProperty("key").toString();
            currentGeneration.genre = obj->getProperty("genre").toString();
            
            if (auto midiPath = obj->getProperty("midiPath").toString(); midiPath.isNotEmpty())
                currentGeneration.midiFile = file.getParentDirectory().getChildFile(midiPath);
            
            if (auto audioPath = obj->getProperty("audioPath").toString(); audioPath.isNotEmpty())
                currentGeneration.audioFile = file.getParentDirectory().getChildFile(audioPath);
            
            // Initialize ProjectState with loaded data
            projectState.newProject();
            projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
            
            currentProjectFile = file;
            unsavedChanges = false;
            hasGeneratedContent = hasGeneratedOrLoadedContent();
            referenceBpm = (hasGeneratedContent && currentGeneration.bpm >= 40 && currentGeneration.bpm <= 240)
                ? currentGeneration.bpm
                : 0;
            addRecentFile(file);
            listeners.call(&Listener::onProjectLoaded, file);
            listeners.call(&Listener::onSessionContextChanged);
            return true;
        }
    }
    
    return false;
}

bool AppState::saveProject()
{
    if (currentProjectFile == juce::File())
        return false;
    
    return saveProjectAs(currentProjectFile);
}

bool AppState::saveProjectAs(const juce::File& file)
{
    // Direct MIDI export when user saves with .mid / .midi extension
    if (file.hasFileExtension(".mid;.midi"))
    {
        auto midi = projectState.exportToMidiFile();
        file.deleteFile();
        if (auto outStream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream()))
        {
            if (midi.writeTo(*outStream))
            {
                outStream->flush();
                unsavedChanges = false;
                projectState.markClean();
                addRecentFile(file);
                return true;
            }
        }
        return false;
    }

    // Ensure ProjectState is up to date
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    
    // Snapshot all live absolute paths, convert to relative for portable .mmg XML,
    // and ALWAYS restore every in-memory path back to absolute right after writing XML.
    auto projectDir = file.getParentDirectory();
    const juce::File prevProjectDir = (currentProjectFile != juce::File())
        ? currentProjectFile.getParentDirectory()
        : projectDir;

    struct PathPropertyRestore
    {
        juce::ValueTree node;
        juce::Identifier property;
        juce::String absoluteValue;
    };
    std::vector<PathPropertyRestore> absolutePathsToRestore;

    auto relativizeAndRecord = [&](juce::ValueTree node,
                                   const juce::Identifier& prop,
                                   const juce::File& absFile,
                                   const juce::String& prefix = {})
    {
        const juce::String resolvedAbs = absFile.getFullPathName();
        absolutePathsToRestore.push_back({ node, prop, prefix + resolvedAbs });
        const juce::String relative = absFile.getRelativePathFrom(projectDir).replaceCharacter('\\', '/');
        node.setProperty(prop, prefix + relative, nullptr);
    };

    auto genNode = projectState.getState().getChildWithName(Project::IDs::GENERATION);
    if (genNode.isValid())
    {
        const bool hasMidiFile = currentGeneration.midiFile.existsAsFile();
        const bool hasAudioFile = currentGeneration.audioFile.existsAsFile();

        if (hasMidiFile || hasAudioFile)
        {
            if (hasMidiFile)
                relativizeAndRecord(genNode, Project::IDs::midiPath, currentGeneration.midiFile);
            else if (genNode.hasProperty(Project::IDs::midiPath))
            {
                const juce::String existingMidi = genNode.getProperty(Project::IDs::midiPath).toString();
                if (existingMidi.isNotEmpty())
                {
                    juce::File absMidi = juce::File::isAbsolutePath(existingMidi)
                        ? juce::File(existingMidi)
                        : prevProjectDir.getChildFile(existingMidi);
                    relativizeAndRecord(genNode, Project::IDs::midiPath, absMidi);
                }
            }

            if (hasAudioFile)
                relativizeAndRecord(genNode, Project::IDs::audioPath, currentGeneration.audioFile);
            else if (genNode.hasProperty(Project::IDs::audioPath))
            {
                const juce::String existingAudio = genNode.getProperty(Project::IDs::audioPath).toString();
                if (existingAudio.isNotEmpty())
                {
                    juce::File absAudio = juce::File::isAbsolutePath(existingAudio)
                        ? juce::File(existingAudio)
                        : prevProjectDir.getChildFile(existingAudio);
                    relativizeAndRecord(genNode, Project::IDs::audioPath, absAudio);
                }
            }
        }
        else
        {
            const juce::String existingMidi = genNode.getProperty(Project::IDs::midiPath).toString();
            if (existingMidi.isNotEmpty())
            {
                juce::File absMidi = juce::File::isAbsolutePath(existingMidi)
                    ? juce::File(existingMidi)
                    : prevProjectDir.getChildFile(existingMidi);
                relativizeAndRecord(genNode, Project::IDs::midiPath, absMidi);
            }

            const juce::String existingAudio = genNode.getProperty(Project::IDs::audioPath).toString();
            if (existingAudio.isNotEmpty())
            {
                juce::File absAudio = juce::File::isAbsolutePath(existingAudio)
                    ? juce::File(existingAudio)
                    : prevProjectDir.getChildFile(existingAudio);
                relativizeAndRecord(genNode, Project::IDs::audioPath, absAudio);
            }
        }
    }
    
    auto mixerNode = projectState.getMixerNode();
    if (mixerNode.isValid())
    {
        for (auto child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK))
            {
                const juce::String trackPath = child.getProperty(Project::IDs::path).toString();
                if (trackPath.isNotEmpty())
                {
                    juce::File absFile = juce::File::isAbsolutePath(trackPath)
                        ? juce::File(trackPath)
                        : prevProjectDir.getChildFile(trackPath);
                    relativizeAndRecord(child, Project::IDs::path, absFile);
                }

                juce::String instPrefix;
                juce::String instPayload;
                const juce::String instId = child.getProperty(Project::IDs::instrumentId).toString();
                if (extractPrefixedInstrumentPath(instId, instPrefix, instPayload))
                {
                    if (juce::File::isAbsolutePath(instPayload))
                    {
                        relativizeAndRecord(child, Project::IDs::instrumentId, juce::File(instPayload), instPrefix);
                    }
                    else if (looksLikeRelativeAssetPath(instPayload, prevProjectDir))
                    {
                        relativizeAndRecord(child, Project::IDs::instrumentId, prevProjectDir.getChildFile(instPayload), instPrefix);
                    }
                }

                auto clipsNode = child.getChildWithName(Project::IDs::AUDIO_CLIPS);
                if (clipsNode.isValid())
                {
                    for (auto clipNode : clipsNode)
                    {
                        if (!clipNode.hasType(Project::IDs::AUDIO_CLIP))
                            continue;
                        const juce::String clipPath = clipNode.getProperty(Project::IDs::path).toString();
                        if (clipPath.isNotEmpty())
                        {
                            juce::File absFile = juce::File::isAbsolutePath(clipPath)
                                ? juce::File(clipPath)
                                : prevProjectDir.getChildFile(clipPath);
                            relativizeAndRecord(clipNode, Project::IDs::path, absFile);
                        }
                    }
                }
            }
        }
    }
    
    auto instsNode = projectState.getInstrumentsNode();
    if (instsNode.isValid())
    {
        for (auto child : instsNode)
        {
            if (child.hasType(Project::IDs::INSTRUMENT))
            {
                const juce::String instPath = child.getProperty(Project::IDs::path).toString();
                if (instPath.isNotEmpty())
                {
                    juce::File absFile = juce::File::isAbsolutePath(instPath)
                        ? juce::File(instPath)
                        : prevProjectDir.getChildFile(instPath);
                    relativizeAndRecord(child, Project::IDs::path, absFile);
                }
            }
        }
    }

    const bool saved = projectState.saveProject(file);

    // ALWAYS restore every live in-memory path back to absolute so live playback and
    // subsequent Save As calls to other directories never see stale relative paths.
    for (auto& restore : absolutePathsToRestore)
        restore.node.setProperty(restore.property, restore.absoluteValue, nullptr);

    if (saved)
    {
        projectState.markClean();
        currentProjectFile = file;
        unsavedChanges = false;
        addRecentFile(file);
        return true;
    }
    
    return false;
}

juce::File AppState::getDefaultSaveDirectory() const
{
    auto lastOut = getLastOutputPath();
    if (lastOut.isNotEmpty())
    {
        juce::File dir(lastOut);
        if (dir.isDirectory())
            return dir;
    }

    auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    auto cur = exeDir;
    for (int i = 0; i < 6 && cur.exists(); ++i)
    {
        auto candidate = cur.getChildFile("output");
        if (candidate.isDirectory())
            return candidate;
        auto parent = cur.getParentDirectory();
        if (parent == cur)
            break;
        cur = parent;
    }

    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
}

//==============================================================================
juce::StringArray AppState::getRecentFiles() const
{
    juce::StringArray files;
    
    if (settings)
    {
        auto recentStr = settings->getValue("recentFiles", "");
        files.addTokens(recentStr, ";", "");
        files.removeEmptyStrings();
    }
    
    return files;
}

void AppState::addRecentFile(const juce::File& file)
{
    if (!settings)
        return;
    
    auto files = getRecentFiles();
    files.removeString(file.getFullPathName());
    files.insert(0, file.getFullPathName());
    
    // Keep only last 10 files
    while (files.size() > 10)
        files.remove(files.size() - 1);
    
    settings->setValue("recentFiles", files.joinIntoString(";"));
}

void AppState::clearRecentFiles()
{
    if (settings)
        settings->setValue("recentFiles", "");
}

//==============================================================================
juce::String AppState::getLastInstrumentPath() const
{
    return settings ? settings->getValue("lastInstrumentPath", "") : "";
}

void AppState::setLastInstrumentPath(const juce::String& path)
{
    if (settings)
        settings->setValue("lastInstrumentPath", path);
}

juce::String AppState::getLastOutputPath() const
{
    return settings ? settings->getValue("lastOutputPath", "") : "";
}

void AppState::setLastOutputPath(const juce::String& path)
{
    if (settings)
        settings->setValue("lastOutputPath", path);
}

int AppState::getServerPort() const
{
    return settings ? settings->getIntValue("serverPort", 9000) : 9000;
}

void AppState::setServerPort(int port)
{
    if (settings)
        settings->setValue("serverPort", port);
}

//==============================================================================
// Commercial Plan Tier, Entitlements & Generation Sponsor Settings (Slice 22.1)
juce::String AppState::getTodayDateKey()
{
    return juce::Time::getCurrentTime().formatted("%Y-%m-%d");
}

ApolloMonetization::PlanTier AppState::getPlanTier() const
{
    return cachedPlanTier;
}

void AppState::setPlanTier(ApolloMonetization::PlanTier tier)
{
    cachedPlanTier = tier;
    if (settings)
    {
        settings->setValue("planTier", ApolloMonetization::planTierToString(tier));
        settings->saveIfNeeded();
    }
}

void AppState::setLicenseState(const ApolloMonetization::LicenseState& state)
{
    cachedLicenseState = state;
    setPlanTier(state.isEntitled() ? state.planTier : ApolloMonetization::PlanTier::Free);
}

ApolloMonetization::EntitlementState AppState::getEntitlementState() const
{
    const auto tier = getPlanTier();
    int64_t balanceMicro = 0;
    int64_t monthlyGrantMicro = 0;
    bool sponsorsOnFree = true;
    bool allowByok = true;

    if (settings)
    {
        balanceMicro = (int64_t)settings->getValue("creditsBalanceMicroUsd", "0").getLargeIntValue();
        monthlyGrantMicro = (int64_t)settings->getValue("monthlyGrantMicroUsd", "0").getLargeIntValue();
        sponsorsOnFree = settings->getBoolValue("sponsorsEnabled", true);
        allowByok = settings->getBoolValue("allowByokOverride", true);
    }

    auto state = ApolloMonetization::EntitlementState::forPlanTier(
        tier, sponsorsOnFree, balanceMicro, monthlyGrantMicro);
    state.allowByokOverride = allowByok;
    state.normalize();
    return state;
}

bool AppState::shouldShowGenerationSponsors() const
{
    return getEntitlementState().shouldShowSponsors();
}

juce::String AppState::getSponsorFeedUrl() const
{
    if (settings)
    {
        const auto saved = settings->getValue("sponsorFeedUrl", cachedSponsorFeedUrl).trim();
        return ApolloMonetization::isSafeHttpsUrl(saved) ? saved : juce::String();
    }
    return cachedSponsorFeedUrl;
}

void AppState::setSponsorFeedUrl(const juce::String& url)
{
    const auto trimmed = url.trim();
    if (trimmed.isEmpty())
    {
        cachedSponsorFeedUrl.clear();
    }
    else if (ApolloMonetization::isSafeHttpsUrl(trimmed))
    {
        cachedSponsorFeedUrl = trimmed;
    }
    else
    {
        // Reject unsafe non-HTTPS URLs rather than persisting them
        return;
    }

    if (settings)
    {
        settings->setValue("sponsorFeedUrl", cachedSponsorFeedUrl);
        settings->saveIfNeeded();
    }
}

void AppState::loadSponsorDailyImpressionsFromSettings() const
{
    const auto today = getTodayDateKey();
    sponsorImpressionDateKey = today;
    sponsorDailyImpressionCounts.clear();

    if (!settings)
        return;

    const auto rawJson = settings->getValue("sponsorDailyImpressionsJson", "").trim();
    if (rawJson.isEmpty())
        return;

    const auto parsed = juce::JSON::parse(rawJson);
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return;

    if (root->getProperty("date").toString().trim() != today)
        return;

    if (auto* countsObj = root->getProperty("counts").getDynamicObject())
    {
        for (const auto& prop : countsObj->getProperties())
        {
            const auto slotKey = prop.name.toString().trim();
            const int count = (int)prop.value;
            if (slotKey.isNotEmpty() && count > 0)
                sponsorDailyImpressionCounts[slotKey] = count;
        }
    }
}

void AppState::persistSponsorDailyImpressionsToSettings()
{
    if (!settings)
        return;

    juce::DynamicObject::Ptr countsObj = new juce::DynamicObject();
    for (const auto& kv : sponsorDailyImpressionCounts)
    {
        if (kv.first.isNotEmpty() && kv.second > 0)
            countsObj->setProperty(kv.first, kv.second);
    }

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("date", sponsorImpressionDateKey);
    root->setProperty("counts", juce::var(countsObj.get()));

    settings->setValue("sponsorDailyImpressionsJson", juce::JSON::toString(juce::var(root.get()), true));
    settings->saveIfNeeded();
}

int AppState::getSponsorDailyImpressionCount(const juce::String& slotId) const
{
    const auto key = slotId.trim();
    if (key.isEmpty())
        return 0;

    const auto today = getTodayDateKey();
    if (sponsorImpressionDateKey != today)
    {
        sponsorImpressionDateKey = today;
        sponsorDailyImpressionCounts.clear();
    }

    const auto it = sponsorDailyImpressionCounts.find(key);
    return (it != sponsorDailyImpressionCounts.end()) ? it->second : 0;
}

int AppState::incrementSponsorDailyImpressionCount(const juce::String& slotId)
{
    const auto key = slotId.trim();
    if (key.isEmpty())
        return 0;

    const auto today = getTodayDateKey();
    if (sponsorImpressionDateKey != today)
    {
        sponsorImpressionDateKey = today;
        sponsorDailyImpressionCounts.clear();
    }

    const int nextCount = ++sponsorDailyImpressionCounts[key];
    persistSponsorDailyImpressionsToSettings();
    return nextCount;
}

void AppState::resetSponsorDailyImpressions()
{
    sponsorImpressionDateKey = getTodayDateKey();
    sponsorDailyImpressionCounts.clear();
    persistSponsorDailyImpressionsToSettings();
}

//==============================================================================
// Generation parameter accessors
void AppState::notifyGenerationCompleted(const juce::File& f)
{
    hasGeneratedContent = true;
    if (currentGeneration.bpm >= 40 && currentGeneration.bpm <= 240)
        referenceBpm = currentGeneration.bpm;
    listeners.call(&Listener::onGenerationCompleted, f);
    listeners.call(&Listener::onSessionContextChanged);
}

int AppState::getBPM() const
{
    return currentGeneration.bpm;
}

void AppState::setBPM(int newBPM)
{
    currentGeneration.bpm = newBPM;
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    unsavedChanges = true;
    listeners.call(&Listener::onTransportBpmChanged, newBPM);
    listeners.call(&Listener::onSessionContextChanged);
}

juce::String AppState::getKey() const
{
    return currentGeneration.key;
}

void AppState::setKey(const juce::String& newKey)
{
    currentGeneration.key = newKey;
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    unsavedChanges = true;
    listeners.call(&Listener::onSessionContextChanged);
}

juce::String AppState::getGenre() const
{
    return currentGeneration.genre;
}

void AppState::setGenre(const juce::String& newGenre)
{
    currentGeneration.genre = newGenre;
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    unsavedChanges = true;
    listeners.call(&Listener::onSessionContextChanged);
}

void AppState::applyGenerationParameters(int bpm, const juce::String& genre)
{
    const bool hasValidBpm = (bpm >= 40 && bpm <= 240);
    if (hasValidBpm)
        currentGeneration.bpm = bpm;
    if (genre.isNotEmpty())
        currentGeneration.genre = genre;
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    unsavedChanges = true;
    if (hasValidBpm)
        listeners.call(&Listener::onTransportBpmChanged, currentGeneration.bpm);
    listeners.call(&Listener::onSessionContextChanged);
}

void AppState::syncGenerationFromProjectState()
{
    auto genNode = projectState.getState().getChildWithName(Project::IDs::GENERATION);
    if (!genNode.isValid())
        return;
    const int restoredBpm = (int)genNode.getProperty(Project::IDs::bpm, currentGeneration.bpm);
    if (restoredBpm >= 40 && restoredBpm <= 240)
        currentGeneration.bpm = restoredBpm;
    currentGeneration.prompt = genNode.getProperty(Project::IDs::prompt, currentGeneration.prompt).toString();
    currentGeneration.key = genNode.getProperty(Project::IDs::key, currentGeneration.key).toString();
    currentGeneration.genre = genNode.getProperty(Project::IDs::genre, currentGeneration.genre).toString();
    listeners.call(&Listener::onTransportBpmChanged, currentGeneration.bpm);
    listeners.call(&Listener::onSessionContextChanged);
}

void AppState::setReferenceBPM(int bpm)
{
    if (bpm >= 40 && bpm <= 240)
    {
        referenceBpm = bpm;
        hasGeneratedContent = true;
        listeners.call(&Listener::onSessionContextChanged);
    }
}

void AppState::setBPMAndReference(int bpm)
{
    const int clamped = juce::jlimit(40, 240, bpm);
    currentGeneration.bpm = clamped;
    referenceBpm = clamped;
    hasGeneratedContent = true;
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    unsavedChanges = true;
    listeners.call(&Listener::onTransportBpmChanged, clamped);
    listeners.call(&Listener::onSessionContextChanged);
}

void AppState::clearReferenceBPM()
{
    referenceBpm = 0;
    hasGeneratedContent = false;
    listeners.call(&Listener::onSessionContextChanged);
}

bool AppState::hasGeneratedOrLoadedContent() const
{
    if (hasGeneratedContent)
        return true;
    if (currentGeneration.midiFile.existsAsFile() || currentGeneration.audioFile.existsAsFile())
        return true;

    const auto root = const_cast<Project::ProjectState&>(projectState).getState();
    const auto notesNode = root.getChildWithName(Project::IDs::NOTES);
    if (notesNode.isValid() && notesNode.getNumChildren() > 0)
        return true;

    const auto mixerNode = root.getChildWithName(Project::IDs::MIXER);
    if (mixerNode.isValid())
    {
        for (int i = 0; i < mixerNode.getNumChildren(); ++i)
        {
            const auto trackNode = mixerNode.getChild(i);
            if (!trackNode.hasType(Project::IDs::TRACK))
                continue;
            const auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
            if (clipsNode.isValid() && clipsNode.getNumChildren() > 0)
                return true;
        }
    }
    return false;
}

bool AppState::isBpmDivergedFromReference() const
{
    return referenceBpm >= 40
        && currentGeneration.bpm >= 40
        && currentGeneration.bpm != referenceBpm
        && hasGeneratedOrLoadedContent();
}

int AppState::getDurationBars() const
{
    return durationBars;
}

void AppState::setDurationBars(int bars)
{
    durationBars = bars;
    unsavedChanges = true;
    listeners.call(&Listener::onSessionContextChanged);
}

int AppState::getNumTakes() const
{
    return numTakes;
}

void AppState::setNumTakes(int takes)
{
    numTakes = juce::jmax(1, takes);
    unsavedChanges = true;
    listeners.call(&Listener::onSessionContextChanged);
}

juce::String AppState::getPrompt() const
{
    return currentGeneration.prompt;
}

void AppState::setPrompt(const juce::String& newPrompt)
{
    currentGeneration.prompt = newPrompt;
    projectState.setGenerationData(currentGeneration.prompt, currentGeneration.bpm, currentGeneration.key, currentGeneration.genre);
    unsavedChanges = true;
}

bool AppState::isGenerating() const
{
    return generating;
}

void AppState::setGenerating(bool isGenerating)
{
    generating = isGenerating;
    
    if (isGenerating)
    {
        listeners.call([](Listener& l) { l.onGenerationStarted(); });
    }
    else
    {
        listeners.call([](Listener& l) { l.onGenerationFinished(); });
    }
}

juce::File AppState::getOutputFile() const
{
    return currentGeneration.audioFile;
}

void AppState::setOutputFile(const juce::File& file)
{
    currentGeneration.audioFile = file;
    projectState.setGeneratedFiles(
        currentGeneration.midiFile.getFullPathName(),
        currentGeneration.audioFile.getFullPathName());
    unsavedChanges = true;
}

juce::File AppState::getGeneratedMidiFile() const
{
    return currentGeneration.midiFile;
}

juce::File AppState::getGeneratedAudioFile() const
{
    return currentGeneration.audioFile;
}

void AppState::setGeneratedFiles(const juce::File& midiFile, const juce::File& audioFile)
{
    currentGeneration.midiFile = midiFile;
    currentGeneration.audioFile = audioFile;
    projectState.setGeneratedFiles(
        currentGeneration.midiFile.getFullPathName(),
        currentGeneration.audioFile.getFullPathName());
    unsavedChanges = true;
}

void AppState::setGeneratedMidiFile(const juce::File& midiFile)
{
    currentGeneration.midiFile = midiFile;
    projectState.setGeneratedFiles(
        currentGeneration.midiFile.getFullPathName(),
        currentGeneration.audioFile.getFullPathName());
    unsavedChanges = true;
}

//==============================================================================
// Progress management
void AppState::setProgress(const GenerationProgress& progress)
{
    currentProgress = progress;
    listeners.call([&progress](Listener& l) { l.onProgressChanged(progress); });
}

GenerationProgress AppState::getProgress() const
{
    return currentProgress;
}

//==============================================================================
// Listener management
void AppState::addListener(Listener* listener)
{
    listeners.add(listener);
}

void AppState::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
// Pending Reference Management
void AppState::setPendingReference(const juce::String& url, int bpm, const juce::String& key, const juce::String& genre)
{
    pendingReferenceUrl = url;
    lastAnalysisBpm = bpm;
    lastAnalysisKey = key;
    lastAnalysisGenre = genre;
}

void AppState::clearPendingReference()
{
    pendingReferenceUrl = "";
    lastAnalysisBpm = 0;
    lastAnalysisKey = "";
    lastAnalysisGenre = "";
}

//==============================================================================
// ValueTree::Listener (reactive workspace context sync)
void AppState::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::TRACK) && property == Project::IDs::name)
        listeners.call(&Listener::onSessionContextChanged);
}

void AppState::valueTreeChildAdded(juce::ValueTree& parent, juce::ValueTree& child)
{
    if (parent.hasType(Project::IDs::MIXER)
        || child.hasType(Project::IDs::MIXER)
        || child.hasType(Project::IDs::TRACK)
        || child.hasType(Project::IDs::AUDIO_CLIP))
    {
        listeners.call(&Listener::onSessionContextChanged);
    }
}

void AppState::valueTreeChildRemoved(juce::ValueTree& parent, juce::ValueTree& child, int /*index*/)
{
    if (parent.hasType(Project::IDs::MIXER)
        || child.hasType(Project::IDs::MIXER)
        || child.hasType(Project::IDs::TRACK)
        || child.hasType(Project::IDs::AUDIO_CLIP))
    {
        listeners.call(&Listener::onSessionContextChanged);
    }
}
