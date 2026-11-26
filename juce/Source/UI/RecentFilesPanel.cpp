/*
  ==============================================================================

    RecentFilesPanel.cpp
    
    Implementation of the recent files browser panel with file management.

  ==============================================================================
*/

#include "RecentFilesPanel.h"
#include "Theme/ColourScheme.h"

//==============================================================================
// FileListBox implementation
//==============================================================================
RecentFilesPanel::FileListBox::FileListBox(RecentFilesPanel& o)
    : juce::ListBox({}, nullptr), owner(o)
{
    setModel(this);
    setRowHeight(60);
    setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    setColour(juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
}

int RecentFilesPanel::FileListBox::getNumRows()
{
    return owner.files.size();
}

void RecentFilesPanel::FileListBox::paintListBoxItem(int rowNumber, juce::Graphics& g,
                                                     int width, int height, bool rowIsSelected)
{
    if (rowNumber < 0 || rowNumber >= owner.files.size())
        return;
    
    const auto& info = owner.files[rowNumber];
    auto bounds = juce::Rectangle<int>(0, 0, width, height);
    
    // Background
    if (rowIsSelected)
    {
        g.setColour(AppColours::primary.withAlpha(0.2f));
        g.fillRoundedRectangle(bounds.reduced(2).toFloat(), 6.0f);
    }
    else if (rowNumber == owner.selectedRow)
    {
        g.setColour(AppColours::surface.brighter(0.1f));
        g.fillRoundedRectangle(bounds.reduced(2).toFloat(), 6.0f);
    }
    
    bounds = bounds.reduced(8, 4);
    
    // Left side - Icon with project or genre abbreviation
    auto iconArea = bounds.removeFromLeft(44);
    g.setColour((info.isProject ? AppColours::mpcAccent : AppColours::primary).withAlpha(0.85f));
    g.fillRoundedRectangle(iconArea.reduced(4).toFloat(), 8.0f);
    
    // Project badge ("PRJ") or genre abbreviation as icon
    g.setColour(info.isProject ? AppColours::background : AppColours::textPrimary);
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    juce::String badgeText = info.isProject ? juce::String("PRJ")
                                            : info.genre.substring(0, 3).toUpperCase();
    if (badgeText.isEmpty()) badgeText = "???";
    g.drawText(badgeText, iconArea, juce::Justification::centred);
    
    bounds.removeFromLeft(8);
    
    // Right side - Date/size
    auto rightArea = bounds.removeFromRight(80);
    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(11.0f));
    g.drawText(info.dateString, rightArea.removeFromTop(rightArea.getHeight() / 2), 
               juce::Justification::centredRight);
    g.drawText(info.sizeString, rightArea, juce::Justification::centredRight);
    
    bounds.removeFromRight(8);
    
    // Main content - Name and details
    auto nameArea = bounds.removeFromTop(24);
    g.setColour(AppColours::textPrimary);
    g.setFont(juce::Font(14.0f, juce::Font::bold));
    g.drawText(info.displayName, nameArea, juce::Justification::centredLeft, true);
    
    // Details line (Project tag, BPM, Key, Seed, Prompt snippet)
    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(12.0f));
    juce::String details;
    if (info.isProject)
        details += "Apollo Project";
    if (info.bpm > 0)
    {
        if (details.isNotEmpty()) details += "  |  ";
        details += juce::String(info.bpm) + " BPM";
    }
    if (info.key.isNotEmpty())
    {
        if (details.isNotEmpty()) details += "  |  ";
        details += info.key;
    }
    if (info.seed != 0)
    {
        if (details.isNotEmpty()) details += "  |  ";
        details += "seed " + juce::String(info.seed);
    }
    if (info.promptSnippet.isNotEmpty())
    {
        if (details.isNotEmpty()) details += "  |  ";
        details += info.promptSnippet;
    }
    g.drawText(details, bounds, juce::Justification::centredLeft);
}

void RecentFilesPanel::FileListBox::listBoxItemClicked(int row, const juce::MouseEvent& e)
{
    DBG("RecentFilesPanel: Click on row " << row);
    owner.selectedRow = row;
    repaint();
    
    // Right-click shows context menu
    if (e.mods.isRightButtonDown() || e.mods.isPopupMenu())
    {
        owner.showContextMenu(row);
    }
    // Single left-click only selects, does NOT load
    // Loading happens on double-click for consistency
}

void RecentFilesPanel::FileListBox::listBoxItemDoubleClicked(int row, const juce::MouseEvent&)
{
    if (row >= 0 && row < owner.files.size())
    {
        owner.selectedRow = row;
        owner.loadSelectedFile();
    }
}

juce::String RecentFilesPanel::FileListBox::getTooltipForRow(int row)
{
    if (row >= 0 && row < owner.files.size())
    {
        const auto& info = owner.files[row];
        juce::String tooltip;
        tooltip << info.displayName << "\n"
                << info.file.getFullPathName() << "\n"
                << "Modified: " << info.lastModified.toString(true, true) << "\n"
                << "Size: " << info.sizeString << "\n\n"
                << (info.seed != 0 ? ("Seed: " + juce::String(info.seed) + "\n") : juce::String())
                << (info.generatedAtIso.isNotEmpty() ? ("Generated: " + info.generatedAtIso + "\n") : juce::String())
                << (info.promptSnippet.isNotEmpty() ? ("Prompt: " + info.promptSnippet + "\n") : juce::String())
                << (info.hasAnalysis
                        ? ("Analysis: genre_match=" + juce::String(info.genreMatchScore, 2)
                           + ", drums=" + (info.drumsPresent ? "yes" : "no") + "\n\n")
                        : juce::String())
                << "Right-click for options";
        return tooltip;
    }
    return {};
}

//==============================================================================
// RecentFilesPanel implementation
//==============================================================================
RecentFilesPanel::RecentFilesPanel(AppState& state, mmg::AudioEngine& engine)
    : appState(state),
      audioEngine(engine)
{
    // Title
    titleLabel.setFont(juce::Font(15.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(titleLabel);
    
    // Refresh button
    refreshButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    refreshButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    refreshButton.setTooltip("Refresh file list");
    refreshButton.onClick = [this] { refresh(); };
    addAndMakeVisible(refreshButton);
    
    // Open folder button
    openFolderButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    openFolderButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    openFolderButton.setTooltip("Open output folder in Explorer");
    openFolderButton.onClick = [this] { revealInExplorer(); };
    addAndMakeVisible(openFolderButton);
    
    // Delete button
    deleteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    deleteButton.setColour(juce::TextButton::textColourOffId, AppColours::error);
    deleteButton.setTooltip("Delete selected file");
    deleteButton.onClick = [this] { deleteSelectedFile(); };
    addAndMakeVisible(deleteButton);
    
    // File list
    fileList = std::make_unique<FileListBox>(*this);
    addAndMakeVisible(*fileList);
    
    // Empty state label
    emptyLabel.setFont(juce::Font(14.0f));
    emptyLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    emptyLabel.setJustificationType(juce::Justification::centred);
    addChildComponent(emptyLabel);
    
    // Default output directory - relative to app
    auto appDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    // Navigate up from build folder to find output
    auto possibleOutputDir = appDir.getParentDirectory().getParentDirectory()
                                   .getParentDirectory().getParentDirectory()
                                   .getChildFile("output");
    
    if (possibleOutputDir.isDirectory())
    {
        setOutputDirectory(possibleOutputDir);
    }
    
    // Start gentle auto-refresh timer (only polls asynchronously when the Files tab is visible)
    startTimer(3000);
}

RecentFilesPanel::~RecentFilesPanel()
{
    stopTimer();
    ++scanGeneration;
    scanPool.removeAllJobs(true, 2000);
}

//==============================================================================
void RecentFilesPanel::paint(juce::Graphics& g)
{
    // Background
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 8.0f);
    
    // Border
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 8.0f, 1.0f);

    // Subtle header divider
    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawHorizontalLine(44, 12.0f, (float)getWidth() - 12.0f);
}

void RecentFilesPanel::resized()
{
    auto bounds = getLocalBounds().reduced(12);
    
    // Header row
    auto headerRow = bounds.removeFromTop(28);
    
    // Compact action buttons on the right
    deleteButton.setBounds(headerRow.removeFromRight(36).withSizeKeepingCentre(36, 24));
    headerRow.removeFromRight(4);
    openFolderButton.setBounds(headerRow.removeFromRight(44).withSizeKeepingCentre(44, 24));
    headerRow.removeFromRight(4);
    refreshButton.setBounds(headerRow.removeFromRight(44).withSizeKeepingCentre(44, 24));
    headerRow.removeFromRight(6);

    titleLabel.setBounds(headerRow);
    
    bounds.removeFromTop(10);
    
    // File list fills remaining space
    fileList->setBounds(bounds);
    emptyLabel.setBounds(bounds);
    
    // Show/hide empty state
    bool hasFiles = !files.isEmpty();
    fileList->setVisible(hasFiles);
    emptyLabel.setVisible(!hasFiles);
}

void RecentFilesPanel::visibilityChanged()
{
    if (isShowing() && outputDirectory.isDirectory())
    {
        const auto now = juce::Time::getCurrentTime();
        if (lastScanTime == juce::Time() || (now - lastScanTime).inSeconds() >= 1.0)
            scanDirectory(false);
    }
}

//==============================================================================
void RecentFilesPanel::setOutputDirectory(const juce::File& directory)
{
    if (directory.isDirectory())
    {
        outputDirectory = directory;
        DBG("RecentFilesPanel: Set output directory to " << directory.getFullPathName());
        scanDirectory(true);
    }
}

void RecentFilesPanel::refresh()
{
    DBG("RecentFilesPanel: Manual refresh triggered");
    scanDirectory(true);
}

namespace
{
juce::String extractFileNameFromPath(const juce::String& path)
{
    const int lastSlash = path.lastIndexOfAnyOf("\\/");
    return lastSlash >= 0 ? path.substring(lastSlash + 1) : path;
}
} // namespace

void RecentFilesPanel::ensureMetadataIndexLoaded(ScanCache& cache, const juce::File& directory)
{
    const auto metadataFile = directory.getChildFile("project_metadata.json");
    if (!metadataFile.existsAsFile())
    {
        if (!cache.metadataByMidiLower.empty() || cache.metadataSize != -1)
        {
            cache.metadataPath.clear();
            cache.metadataModTimeMs = 0;
            cache.metadataSize = -1;
            ++cache.metadataVersion;
            cache.metadataByMidiLower.clear();
        }
        return;
    }

    const auto fullPath = metadataFile.getFullPathName();
    const auto modTimeMs = metadataFile.getLastModificationTime().toMilliseconds();
    const auto fileSize = metadataFile.getSize();
    if (cache.metadataPath == fullPath
        && cache.metadataModTimeMs == modTimeMs
        && cache.metadataSize == fileSize)
    {
        return; // Cached index is still fresh
    }

    cache.metadataPath = fullPath;
    cache.metadataModTimeMs = modTimeMs;
    cache.metadataSize = fileSize;
    ++cache.metadataVersion;
    cache.metadataByMidiLower.clear();

    juce::var json;
    if (auto stream = std::unique_ptr<juce::FileInputStream>(metadataFile.createInputStream()))
        json = juce::JSON::parse(stream->readEntireStreamAsString());

    auto* rootObj = json.getDynamicObject();
    if (rootObj == nullptr)
        return;

    auto indexEntry = [&cache](const juce::var& entry)
    {
        auto* entryObj = entry.getDynamicObject();
        if (entryObj == nullptr)
            return;

        auto outputs = entryObj->getProperty("outputs");
        auto* outputsObj = outputs.getDynamicObject();
        if (outputsObj == nullptr)
            return;

        const auto midiPath = outputsObj->getProperty("midi").toString().trim();
        if (midiPath.isEmpty())
            return;

        const auto midiKey = extractFileNameFromPath(midiPath).toLowerCase().toStdString();
        if (midiKey.empty())
            return;

        CachedMetadataEntry meta;
        const auto promptStr = entryObj->getProperty("prompt").toString().trim();
        if (promptStr.isNotEmpty())
            meta.promptSnippet = promptStr.substring(0, 70);

        if (entryObj->hasProperty("seed"))
        {
            auto seedVar = entryObj->getProperty("seed");
            if (seedVar.isInt() || seedVar.isInt64())
                meta.seed = (juce::int64)seedVar;
            else if (seedVar.isDouble())
                meta.seed = (juce::int64)(double)seedVar;
        }

        meta.generatedAtIso = entryObj->getProperty("generated_at").toString().trim();

        if (auto* parsedObj = entryObj->getProperty("parsed").getDynamicObject())
        {
            const auto parsedGenre = parsedObj->getProperty("genre").toString().trim();
            const auto parsedKey = parsedObj->getProperty("key").toString().trim();
            auto bpmVar = parsedObj->getProperty("bpm");
            if (parsedGenre.isNotEmpty() && !parsedGenre.equalsIgnoreCase("auto"))
                meta.genre = parsedGenre;
            if (bpmVar.isInt())
                meta.bpm = (int)bpmVar;
            else if (bpmVar.isDouble())
                meta.bpm = (int)std::round((double)bpmVar);
            if (parsedKey.isNotEmpty())
                meta.key = parsedKey;
        }

        cache.metadataByMidiLower[midiKey] = std::move(meta);
    };

    for (const auto& histKey : { juce::Identifier("history"), juce::Identifier("generation_history") })
    {
        auto hist = rootObj->getProperty(histKey);
        if (auto* arr = hist.getArray())
        {
            for (const auto& entry : *arr)
                indexEntry(entry);
        }
    }

    indexEntry(rootObj->getProperty("current"));
}

void RecentFilesPanel::scanDirectory(bool forceReload)
{
    if (!outputDirectory.isDirectory())
    {
        DBG("RecentFilesPanel: Output directory not set or invalid");
        return;
    }

    if (!forceReload && scanInFlight.load())
        return;

    const auto dir = outputDirectory;
    const auto cache = scanCache;
    const uint64_t expectedGen = ++scanGeneration;
    scanInFlight.store(true);

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    scanPool.addJob([safeThis, dir, cache, expectedGen, forceReload]()
    {
        struct DirEntry
        {
            juce::File file;
            juce::Time lastModified;
            juce::int64 size = 0;
            juce::int64 reportModMs = 0;
            juce::int64 reportSize = -1;
        };

        std::vector<DirEntry> entries;
        entries.reserve(64);

        for (const auto& iter : juce::RangedDirectoryIterator(dir, false, "*.mid;*.midi;*.mmg", juce::File::findFiles))
        {
            entries.push_back({
                iter.getFile(),
                iter.getModificationTime(),
                iter.getFileSize(),
                0,
                -1
            });
        }

        std::sort(entries.begin(), entries.end(),
                  [](const DirEntry& a, const DirEntry& b)
                  {
                      if (a.lastModified != b.lastModified)
                          return a.lastModified > b.lastModified;
                      return a.file.getFileName().compareIgnoreCase(b.file.getFileName()) < 0;
                  });

        const int totalFoundCount = (int)entries.size();
        const int maxFiles = juce::jmin(50, totalFoundCount);

        // Build lightweight directory signature (including sibling *_render_report.json stat)
        // so background polls skip UI updates when unchanged yet still detect async render reports.
        const auto metadataFile = dir.getChildFile("project_metadata.json");
        const bool metadataExists = metadataFile.existsAsFile();
        const juce::int64 metadataModMs = metadataExists
            ? metadataFile.getLastModificationTime().toMilliseconds()
            : 0;
        const juce::int64 metadataSize = metadataExists ? metadataFile.getSize() : -1;
        juce::String signature;
        signature.preallocateBytes((size_t)(maxFiles * 64 + 64));
        signature << totalFoundCount << "|" << metadataModMs << "|" << metadataSize;
        for (int i = 0; i < maxFiles; ++i)
        {
            auto& e = entries[(size_t)i];
            const auto reportFile = e.file.getSiblingFile(e.file.getFileNameWithoutExtension() + "_render_report.json");
            if (reportFile.existsAsFile())
            {
                e.reportModMs = reportFile.getLastModificationTime().toMilliseconds();
                e.reportSize = reportFile.getSize();
            }
            signature << "|" << e.file.getFileName()
                      << ":" << e.lastModified.toMilliseconds()
                      << ":" << e.size
                      << ":" << e.reportModMs
                      << ":" << e.reportSize;
        }

        juce::Array<FileInfo> scannedFiles;
        bool shouldDeliver = true;
        {
            const juce::ScopedLock sl(cache->lock);
            if (!forceReload && cache->lastDirectorySignature == signature)
            {
                shouldDeliver = false;
            }
            else
            {
                ensureMetadataIndexLoaded(*cache, dir);

                const auto now = juce::Time::getCurrentTime();
                scannedFiles.ensureStorageAllocated(maxFiles);

                for (int i = 0; i < maxFiles; ++i)
                {
                    const auto& e = entries[(size_t)i];
                    const auto fullPathStd = e.file.getFullPathName().toStdString();
                    const juce::int64 fileModMs = e.lastModified.toMilliseconds();

                    auto it = cache->fileCache.find(fullPathStd);
                    if (it != cache->fileCache.end()
                        && it->second.fileModTimeMs == fileModMs
                        && it->second.fileSize == e.size
                        && it->second.metadataVersion == cache->metadataVersion
                        && it->second.reportModTimeMs == e.reportModMs
                        && it->second.reportSize == e.reportSize)
                    {
                        FileInfo cachedInfo = it->second.info;
                        cachedInfo.dateString = formatRelativeDate(e.lastModified, now);
                        scannedFiles.add(std::move(cachedInfo));
                    }
                    else
                    {
                        FileInfo built = buildFileInfo(e.file, e.lastModified, e.size, *cache, now);
                        CachedFileRecord rec;
                        rec.fileModTimeMs = fileModMs;
                        rec.fileSize = e.size;
                        rec.metadataVersion = cache->metadataVersion;
                        rec.reportModTimeMs = e.reportModMs;
                        rec.reportSize = e.reportSize;
                        rec.info = built;
                        cache->fileCache[fullPathStd] = std::move(rec);
                        scannedFiles.add(std::move(built));
                    }
                }

                cache->lastDirectorySignature = signature;
            }
        }

        juce::MessageManager::callAsync([safeThis, expectedGen, shouldDeliver,
                                         scannedFiles = std::move(scannedFiles), totalFoundCount]() mutable
        {
            if (safeThis == nullptr)
                return;

            if (safeThis->scanGeneration.load() != expectedGen)
                return;

            safeThis->scanInFlight.store(false);
            safeThis->lastScanTime = juce::Time::getCurrentTime();

            if (shouldDeliver)
                safeThis->applyScanResults(std::move(scannedFiles), totalFoundCount);
        });
    });
}

void RecentFilesPanel::applyScanResults(juce::Array<FileInfo> scannedFiles, int totalFoundCount)
{
    juce::String previouslySelectedPath;
    if (selectedRow >= 0 && selectedRow < files.size())
        previouslySelectedPath = files[selectedRow].file.getFullPathName();

    files = std::move(scannedFiles);
    lastFileCount = totalFoundCount;

    selectedRow = -1;
    if (previouslySelectedPath.isNotEmpty())
    {
        for (int i = 0; i < files.size(); ++i)
        {
            if (files[i].file.getFullPathName() == previouslySelectedPath)
            {
                selectedRow = i;
                break;
            }
        }
    }

    if (fileList)
    {
        fileList->updateContent();
        if (selectedRow >= 0)
            fileList->selectRow(selectedRow, false, true);
        fileList->repaint();
    }

    bool hasFiles = !files.isEmpty();
    if (fileList) fileList->setVisible(hasFiles);
    emptyLabel.setVisible(!hasFiles);

    DBG("RecentFilesPanel: Async scan complete, showing " << files.size() << " of " << totalFoundCount << " files");
}

RecentFilesPanel::FileInfo RecentFilesPanel::buildFileInfo(const juce::File& file,
                                                           const juce::Time& lastModified,
                                                           juce::int64 fileSize,
                                                           const ScanCache& cache,
                                                           const juce::Time& now)
{
    FileInfo info;
    info.file = file;
    info.lastModified = lastModified;
    info.dateString = formatRelativeDate(lastModified, now);
    info.sizeString = formatFileSize(fileSize);
    info.isProject = file.hasFileExtension(".mmg");

    // Extract generation metadata from Apollo project (.mmg XML) files
    bool metadataUsed = false;
    if (info.isProject)
    {
        if (auto xml = juce::XmlDocument::parse(file))
        {
            if (auto* genEl = xml->getChildByName("GENERATION"))
            {
                const auto p = genEl->getStringAttribute("prompt").trim();
                const auto g = genEl->getStringAttribute("genre").trim();
                const auto k = genEl->getStringAttribute("key").trim();
                const int b = genEl->getIntAttribute("bpm", 0);
                if (p.isNotEmpty())
                {
                    info.promptSnippet = p.substring(0, 70);
                    metadataUsed = true;
                }
                if (g.isNotEmpty() && !g.equalsIgnoreCase("auto")) info.genre = g;
                if (b > 0) info.bpm = b;
                if (k.isNotEmpty()) info.key = k;
            }
        }
        if (info.genre.isEmpty())
            info.genre = "Project";
    }

    // O(1) lookup in the pre-parsed project_metadata.json index
    const auto midiKey = file.getFileName().toLowerCase().toStdString();
    if (!info.isProject)
    if (auto it = cache.metadataByMidiLower.find(midiKey); it != cache.metadataByMidiLower.end())
    {
        const auto& meta = it->second;
        info.promptSnippet = meta.promptSnippet;
        info.generatedAtIso = meta.generatedAtIso;
        info.seed = meta.seed;
        if (meta.genre.isNotEmpty()) info.genre = meta.genre;
        if (meta.bpm > 0) info.bpm = meta.bpm;
        if (meta.key.isNotEmpty()) info.key = meta.key;
        metadataUsed = info.promptSnippet.isNotEmpty();
    }

    // Parse filename fallback for any fields not provided by metadata:
    // Example: trap_soul_92.0bpm_Gminor_20251209_125555.mid
    auto nameWithoutExt = file.getFileNameWithoutExtension();
    auto parts = juce::StringArray::fromTokens(nameWithoutExt, "_", "");
    
    if (parts.size() >= 1)
    {
        if (info.genre.isEmpty())
        {
            juce::String genreParts;
            int i = 0;
            while (i < parts.size() && !parts[i].containsAnyOf("0123456789"))
            {
                if (genreParts.isNotEmpty()) genreParts += " ";
                genreParts += parts[i];
                ++i;
            }
            info.genre = genreParts.isEmpty() ? "Unknown" : genreParts;
        }
        
        for (const auto& part : parts)
        {
            if (info.bpm <= 0 && part.containsIgnoreCase("bpm"))
            {
                info.bpm = part.getIntValue();
            }
            else if (info.key.isEmpty() && (part.containsIgnoreCase("major") || part.containsIgnoreCase("minor")))
            {
                juce::String keyStr = part;
                keyStr = keyStr.replace("sharp", "#");
                keyStr = keyStr.replace("minor", " minor");
                keyStr = keyStr.replace("major", " major");
                info.key = keyStr;
            }
        }
    }
    
    // Create unique, scannable display name from filename (prompt snippet appears on details line)
    auto base = nameWithoutExt.replaceCharacter('_', ' ').trim();
    if (base.isEmpty())
        base = (metadataUsed && info.promptSnippet.isNotEmpty()) ? info.promptSnippet : info.genre;

    info.displayName = base.trim();
    if (info.displayName.length() > 0)
        info.displayName = info.displayName.substring(0, 1).toUpperCase()
                         + info.displayName.substring(1);

    // Render report (optional): provide analysis proof for quality gating.
    auto reportFile = file.getSiblingFile(nameWithoutExt + "_render_report.json");
    if (reportFile.existsAsFile())
    {
        juce::var reportJson;
        if (auto stream = std::unique_ptr<juce::FileInputStream>(reportFile.createInputStream()))
            reportJson = juce::JSON::parse(stream->readEntireStreamAsString());

        if (auto* reportObj = reportJson.getDynamicObject())
        {
            auto analysisVar = reportObj->getProperty("audio_analysis");
            if (auto* analysisObj = analysisVar.getDynamicObject())
            {
                auto scoreVar = analysisObj->getProperty("genre_match_score");
                if (scoreVar.isDouble() || scoreVar.isInt())
                    info.genreMatchScore = (double) scoreVar;

                auto drumsVar = analysisObj->getProperty("drums");
                if (auto* drumsObj = drumsVar.getDynamicObject())
                    info.drumsPresent = (bool) drumsObj->getProperty("drums_present");

                info.hasAnalysis = (info.genreMatchScore >= 0.0);
            }
        }
    }
    
    return info;
}

juce::String RecentFilesPanel::formatRelativeDate(const juce::Time& time, const juce::Time& now)
{
    auto diff = now - time;
    
    if (diff.inDays() < 1)
    {
        if (diff.inHours() < 1)
        {
            int mins = (int)diff.inMinutes();
            if (mins < 1) return "Just now";
            return juce::String(mins) + " min ago";
        }
        int hours = (int)diff.inHours();
        return juce::String(hours) + " hr ago";
    }
    else if (diff.inDays() < 2)
    {
        return "Yesterday";
    }
    else if (diff.inDays() < 7)
    {
        return juce::String((int)diff.inDays()) + " days ago";
    }
    else
    {
        return time.toString(false, false, false, true); // "Dec 9, 2025"
    }
}

juce::String RecentFilesPanel::formatFileSize(juce::int64 bytes)
{
    if (bytes < 1024)
        return juce::String(bytes) + " B";
    else if (bytes < 1024 * 1024)
        return juce::String(bytes / 1024) + " KB";
    else
        return juce::String::formatted("%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

void RecentFilesPanel::loadSelectedFile()
{
    if (isLoadingFile)
        return;

    DBG("RecentFilesPanel::loadSelectedFile - selectedRow=" << selectedRow);
    
    if (selectedRow >= 0 && selectedRow < files.size())
    {
        juce::ScopedValueSetter<bool> loadingGuard(isLoadingFile, true);
        const auto info = files[selectedRow];
        DBG("  Loading file: " << info.file.getFullPathName());

        if (!info.file.existsAsFile())
        {
            DBG("  File no longer exists on disk, refreshing list...");
            refresh();
            return;
        }
        
        const bool isProject = info.file.hasFileExtension(".mmg");
        const bool isMidi = info.file.hasFileExtension(".mid;.midi");
        const bool isAudio = info.file.hasFileExtension(".wav;.wave;.aiff;.aif;.flac;.mp3;.ogg");

        if (isMidi)
        {
            const bool loaded = audioEngine.loadMidiFile(info.file);
            juce::ignoreUnused(loaded);
            DBG("  AudioEngine MIDI load result: " << (loaded ? "SUCCESS" : "FAILED"));
        }
        else if (isAudio && listeners.isEmpty())
        {
            // When listeners are attached (MainComponent), MainComponent::fileSelected loads the audio file once.
            const bool loaded = audioEngine.loadAudioFile(info.file);
            juce::ignoreUnused(loaded);
            DBG("  AudioEngine audio load result: " << (loaded ? "SUCCESS" : "FAILED"));
        }
        
        // Notify listeners so Arrange/Piano Roll/MainComponent hydrate metadata, tracks, BPM, and mastered WAV (or load .mmg project)
        listeners.call(&Listener::fileSelected, info.file);
        DBG("  Notified listeners");
        
        // Only apply filename BPM fallback if the file isn't a project and MIDI didn't provide native tempo
        if (!isProject && info.bpm > 0 && (!isMidi || audioEngine.getMidiPlayer().getBPM() <= 0.0))
            appState.setBPM(info.bpm);
    }
    else
    {
        DBG("  Invalid selectedRow or files empty");
    }
}

//==============================================================================
// File Management Operations
//==============================================================================
void RecentFilesPanel::showContextMenu(int row)
{
    if (row < 0 || row >= files.size())
        return;
    
    selectedRow = row;
    const auto& info = files[row];
    
    juce::PopupMenu menu;
    menu.addItem(1, info.isProject ? "Open Project" : "Load File", true);
    menu.addItem(8, "Export to WAV...", !info.isProject);
    menu.addSeparator();
    menu.addItem(2, "Show in Explorer", true);
    menu.addItem(3, info.isProject ? "Export Project to..." : "Export MIDI to...", true);
    menu.addItem(4, "Rename...", true);
    menu.addSeparator();
    menu.addItem(5, "Delete", true);
    menu.addSeparator();
    menu.addItem(6, "Delete ALL Files...", true);
    
    menu.showMenuAsync(juce::PopupMenu::Options(),
        [this, info](int result) {
            switch (result)
            {
                case 1: loadSelectedFile(); break;
                case 8: exportToWav(); break;  // New handler
                case 2: revealInExplorer(); break;
                case 3: exportSelectedFile(); break;
                case 4: renameSelectedFile(); break;
                case 5: deleteSelectedFile(); break;
                case 6: deleteAllFiles(); break;
                default: break;
            }
        });
}

void RecentFilesPanel::exportToWav()
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;
    
    const auto& info = files[selectedRow];
    const auto midiFile = info.file;
    
    // Create default WAV filename (same name but .wav extension)
    auto defaultWavFile = midiFile.getParentDirectory()
                                  .getChildFile(midiFile.getFileNameWithoutExtension() + ".wav");
    
    auto chooser = std::make_shared<juce::FileChooser>(
        "Export to WAV",
        defaultWavFile,
        "*.wav"
    );
    
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser, midiFile](const juce::FileChooser& fc)
        {
            auto destFile = fc.getResult();
            if (destFile != juce::File{})
            {
                // Ensure .wav extension
                if (!destFile.hasFileExtension(".wav"))
                    destFile = destFile.withFileExtension("wav");
                
                // Load the MIDI file first
                if (!audioEngine.loadMidiFile(midiFile))
                {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::WarningIcon,
                        "Export Failed",
                        "Could not load the MIDI file for rendering."
                    );
                    return;
                }
                
                // Show progress message
                juce::AlertWindow::showMessageBoxAsync(
                    juce::MessageBoxIconType::InfoIcon,
                    "Exporting...",
                    "Rendering MIDI to WAV. This may take a moment..."
                );
                
                // Render to WAV (on background thread would be better, but this works for now)
                juce::MessageManager::callAsync([this, destFile, midiFile]()
                {
                    if (audioEngine.renderToWavFile(destFile))
                    {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::MessageBoxIconType::InfoIcon,
                            "Export Complete",
                            "Successfully exported to:\n\n" + destFile.getFullPathName()
                        );
                        
                        // Optionally reveal in explorer
                        destFile.revealToUser();
                    }
                    else
                    {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::MessageBoxIconType::WarningIcon,
                            "Export Failed",
                            "Could not render the MIDI file to WAV."
                        );
                    }
                });
            }
        });
}

void RecentFilesPanel::deleteSelectedFile()
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;
    
    const auto fileToDelete = files[selectedRow].file;
    const auto fileName = fileToDelete.getFileName();
    
    // Use async confirmation dialog
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Delete File")
            .withMessage("Are you sure you want to delete:\n\n" + fileName + "\n\nThis will move the file to Recycle Bin.")
            .withButton("Delete")
            .withButton("Cancel"),
        [this, fileToDelete](int result)
        {
            if (result == 1)  // Delete button clicked
            {
                // Move to recycle bin instead of permanent delete
                if (fileToDelete.moveToTrash())
                {
                    DBG("RecentFilesPanel: Moved to trash: " << fileToDelete.getFullPathName());
                    refresh();
                }
                else
                {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::WarningIcon,
                        "Delete Failed",
                        "Could not delete the file. It may be in use by another application."
                    );
                }
            }
        });
}

void RecentFilesPanel::exportSelectedFile()
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;
    
    const auto srcFile = files[selectedRow].file;
    const auto srcExt = srcFile.getFileExtension();
    const bool isMidi = srcFile.hasFileExtension(".mid;.midi");
    
    auto chooser = std::make_shared<juce::FileChooser>(
        isMidi ? "Export MIDI File" : "Export File",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
            .getChildFile(srcFile.getFileName()),
        isMidi ? "*.mid;*.midi" : (srcExt.isNotEmpty() ? ("*" + srcExt) : "*.*")
    );
    
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this, chooser, srcFile, srcExt](const juce::FileChooser& fc)
        {
            auto destFile = fc.getResult();
            if (destFile != juce::File{})
            {
                // Preserve source extension if user didn't provide one
                if (destFile.getFileExtension().isEmpty() && srcExt.isNotEmpty())
                    destFile = destFile.withFileExtension(srcExt.substring(1));
                
                if (srcFile.copyFileTo(destFile))
                {
                    DBG("RecentFilesPanel: Exported to: " << destFile.getFullPathName());
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::InfoIcon,
                        "Export Complete",
                        "File exported successfully to:\n\n" + destFile.getFullPathName()
                    );
                }
                else
                {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::WarningIcon,
                        "Export Failed",
                        "Could not export the file. Please check the destination path."
                    );
                }
            }
        });
}

void RecentFilesPanel::revealInExplorer()
{
    if (selectedRow >= 0 && selectedRow < files.size())
    {
        // Reveal specific file
        files[selectedRow].file.revealToUser();
    }
    else if (outputDirectory.isDirectory())
    {
        // Open folder
        outputDirectory.startAsProcess();
    }
}

void RecentFilesPanel::renameSelectedFile()
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;
    
    const auto& info = files[selectedRow];
    
    // Create input dialog
    auto* aw = new juce::AlertWindow("Rename File", 
                                     "Enter new name:", 
                                     juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("newName", info.file.getFileNameWithoutExtension(), "New name:");
    aw->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    
    aw->enterModalState(true, juce::ModalCallbackFunction::create(
        [this, aw, info](int result) {
            if (result == 1)
            {
                auto newName = aw->getTextEditorContents("newName").trim();
                if (newName.isNotEmpty())
                {
                    const auto ext = info.file.getFileExtension();
                    auto newFile = info.file.getParentDirectory()
                                       .getChildFile(newName + (ext.isNotEmpty() ? ext : ".mid"));
                    
                    if (newFile.exists())
                    {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::MessageBoxIconType::WarningIcon,
                            "Rename Failed",
                            "A file with that name already exists."
                        );
                    }
                    else if (info.file.moveFileTo(newFile))
                    {
                        DBG("RecentFilesPanel: Renamed to: " << newFile.getFullPathName());
                        this->refresh();
                    }
                    else
                    {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::MessageBoxIconType::WarningIcon,
                            "Rename Failed",
                            "Could not rename the file."
                        );
                    }
                }
            }
            delete aw;
        }), true);
}

void RecentFilesPanel::deleteAllFiles()
{
    if (files.isEmpty())
        return;
    
    const int fileCount = files.size();
    
    // Collect all file paths before showing dialog (since files array may change)
    juce::Array<juce::File> filesToDelete;
    for (const auto& info : files)
        filesToDelete.add(info.file);
    
    // Confirm deletion with count using async dialog
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Delete All Files")
            .withMessage("Are you sure you want to delete ALL " + juce::String(fileCount) + " files?\n\n"
                        "Files will be moved to the Recycle Bin.")
            .withButton("Delete All")
            .withButton("Cancel"),
        [this, filesToDelete](int result)
        {
            if (result == 1)  // Delete All clicked
            {
                int deleted = 0;
                int failed = 0;
                
                for (const auto& file : filesToDelete)
                {
                    if (file.moveToTrash())
                        deleted++;
                    else
                        failed++;
                }
                
                DBG("RecentFilesPanel: Deleted " << deleted << " files, " << failed << " failed");
                
                if (failed > 0)
                {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::WarningIcon,
                        "Partial Deletion",
                        "Deleted " + juce::String(deleted) + " files.\n" +
                        juce::String(failed) + " files could not be deleted (may be in use)."
                    );
                }
                
                refresh();
            }
        });
}

//==============================================================================
void RecentFilesPanel::timerCallback()
{
    // Avoid disk polling on the UI thread when the Files tab is hidden;
    // visibilityChanged() and refresh() trigger immediate async scans when needed.
    if (!isShowing() || !outputDirectory.isDirectory())
        return;

    scanDirectory(false);
}

//==============================================================================
void RecentFilesPanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void RecentFilesPanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}
