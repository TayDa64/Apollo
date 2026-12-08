/*
  ==============================================================================

    RecentFilesPanel.cpp

    Implementation of the Multi-Colored Studio Workspace Folder Browser
    with recursive audio/project/stem/import discovery and non-destructive
    audio-to-track import callbacks.

  ==============================================================================
*/

#include "RecentFilesPanel.h"
#include "Theme/ColourScheme.h"
#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <vector>

namespace
{
constexpr int kMaxScannedFiles = 250;
constexpr int kLeftRailMinPanelWidth = 500;
constexpr int kLeftRailWidth = 168;
constexpr int kSingleRowHeaderMinWidth = 640;

juce::String extractFileNameFromPath(const juce::String& path)
{
    const int lastSlash = path.lastIndexOfAnyOf("\\/");
    return lastSlash >= 0 ? path.substring(lastSlash + 1) : path;
}

bool hasHiddenOrInternalSegment(const juce::String& normalizedRelPath)
{
    auto segments = juce::StringArray::fromTokens(normalizedRelPath, "/", "");
    if (segments.isEmpty())
        return false;

    // Check every directory segment (everything before the final filename)
    for (int i = 0; i < segments.size() - 1; ++i)
    {
        const auto& seg = segments[i];
        if (seg.startsWithChar('_') || seg.startsWithChar('.'))
            return true;
    }

    // Also ignore dotfiles such as .DS_Store
    if (segments[segments.size() - 1].startsWithChar('.'))
        return true;

    return false;
}

bool classifyByFolderSegment(const juce::String& lowerSegment, RecentFilesPanel::WorkspaceFolder& outFolder)
{
    if (lowerSegment == "exports")
    {
        outFolder = RecentFilesPanel::WorkspaceFolder::Exports;
        return true;
    }
    if (lowerSegment == "stems" || lowerSegment == "takes")
    {
        outFolder = RecentFilesPanel::WorkspaceFolder::Stems;
        return true;
    }
    if (lowerSegment == "imports" || lowerSegment == "recordings")
    {
        outFolder = RecentFilesPanel::WorkspaceFolder::Imports;
        return true;
    }
    return false;
}

bool hasExportAudioFilenamePattern(const juce::String& stemLower)
{
    return stemLower.endsWith("_master")
        || stemLower.endsWith("_live_mix")
        || stemLower.endsWith("_comp_master")
        || stemLower.contains("_mixdown");
}

bool hasStemAudioFilenamePattern(const juce::String& stemLower)
{
    return stemLower.contains("_stem")
        || stemLower.contains("_take");
}

bool hasVocalAudioFilenamePattern(const juce::String& stemLower)
{
    return stemLower.contains("_vocal");
}
} // namespace

//==============================================================================
// Static workspace classification & palette helpers
//==============================================================================
int RecentFilesPanel::folderToIndex(WorkspaceFolder folder) noexcept
{
    const int idx = static_cast<int>(folder);
    return (idx >= 0 && idx < kNumWorkspaceFolders) ? idx : 0;
}

bool RecentFilesPanel::isAudioFile(const juce::File& file)
{
    return file.hasFileExtension(".wav;.wave;.flac;.mp3;.aiff;.aif;.ogg");
}

RecentFilesPanel::WorkspaceFolder RecentFilesPanel::classifyFile(const juce::File& file,
                                                                 const juce::File& outputRoot)
{
    if (file.hasFileExtension(".mmg"))
        return WorkspaceFolder::Projects;

    if (file.hasFileExtension(".mid;.midi"))
        return WorkspaceFolder::Generated;

    if (!isAudioFile(file))
        return WorkspaceFolder::All;

    // Inspect directory segments relative to outputRoot (or immediate parent if outside/unset)
    if (outputRoot != juce::File() && file.isAChildOf(outputRoot))
    {
        const auto parentDir = file.getParentDirectory();
        if (parentDir != outputRoot)
        {
            const auto relDir = parentDir.getRelativePathFrom(outputRoot)
                                         .replaceCharacter('\\', '/')
                                         .toLowerCase();
            auto segments = juce::StringArray::fromTokens(relDir, "/", "");
            for (const auto& seg : segments)
            {
                WorkspaceFolder matched = WorkspaceFolder::Imports;
                if (classifyByFolderSegment(seg, matched))
                    return matched;
            }
        }
    }
    else
    {
        const auto parentName = file.getParentDirectory().getFileName().toLowerCase();
        WorkspaceFolder matched = WorkspaceFolder::Imports;
        if (classifyByFolderSegment(parentName, matched))
            return matched;
    }

    // Fallback to studio filename conventions
    const auto stemLower = file.getFileNameWithoutExtension().toLowerCase();
    if (hasExportAudioFilenamePattern(stemLower))
        return WorkspaceFolder::Exports;
    if (hasStemAudioFilenamePattern(stemLower))
        return WorkspaceFolder::Stems;
    if (hasVocalAudioFilenamePattern(stemLower))
        return WorkspaceFolder::Imports;

    // Any other standalone audio file belongs to Imports & Vocals
    return WorkspaceFolder::Imports;
}

juce::Colour RecentFilesPanel::getFolderColour(WorkspaceFolder folder)
{
    switch (folder)
    {
        case WorkspaceFolder::All:       return juce::Colour(0xff94a3b8);
        case WorkspaceFolder::Projects:  return juce::Colour(0xff4e8df5);
        case WorkspaceFolder::Exports:   return juce::Colour(0xff34d399);
        case WorkspaceFolder::Generated: return juce::Colour(0xff22d3ee);
        case WorkspaceFolder::Stems:     return juce::Colour(0xffa78bfa);
        case WorkspaceFolder::Imports:   return juce::Colour(0xfff59e0b);
        default:                         return juce::Colour(0xff94a3b8);
    }
}

juce::String RecentFilesPanel::getFolderName(WorkspaceFolder folder)
{
    switch (folder)
    {
        case WorkspaceFolder::All:       return "All Files";
        case WorkspaceFolder::Projects:  return "Projects";
        case WorkspaceFolder::Exports:   return "Exports & Masters";
        case WorkspaceFolder::Generated: return "Generated Songs";
        case WorkspaceFolder::Stems:     return "Stems & Takes";
        case WorkspaceFolder::Imports:   return "Imports & Vocals";
        default:                         return "All Files";
    }
}

juce::String RecentFilesPanel::getFolderPillLabel(WorkspaceFolder folder)
{
    switch (folder)
    {
        case WorkspaceFolder::All:       return "ALL";
        case WorkspaceFolder::Projects:  return "PROJ";
        case WorkspaceFolder::Exports:   return "MASTER";
        case WorkspaceFolder::Generated: return "SONG";
        case WorkspaceFolder::Stems:     return "STEM";
        case WorkspaceFolder::Imports:   return "AUDIO";
        default:                         return "FILE";
    }
}

//==============================================================================
// FolderButton implementation
//==============================================================================
RecentFilesPanel::FolderButton::FolderButton(WorkspaceFolder folderType,
                                             const juce::String& fullTitle,
                                             const juce::String& compactTitle,
                                             juce::Colour accentColour)
    : juce::Button(fullTitle),
      folder(folderType),
      fullLabel(fullTitle),
      compactLabel(compactTitle),
      accent(accentColour)
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setTooltip("Filter by " + fullTitle);
}

void RecentFilesPanel::FolderButton::setCount(int newCount)
{
    if (fileCount != newCount)
    {
        fileCount = juce::jmax(0, newCount);
        repaint();
    }
}

void RecentFilesPanel::FolderButton::setActive(bool shouldBeActive)
{
    if (active != shouldBeActive)
    {
        active = shouldBeActive;
        repaint();
    }
}

void RecentFilesPanel::FolderButton::setCompactMode(bool compact)
{
    if (compactMode != compact)
    {
        compactMode = compact;
        repaint();
    }
}

void RecentFilesPanel::FolderButton::paintButton(juce::Graphics& g,
                                                 bool shouldDrawButtonAsHighlighted,
                                                 bool shouldDrawButtonAsDown)
{
    auto bounds = getLocalBounds().toFloat();

    if (active)
    {
        g.setColour(accent.withAlpha(shouldDrawButtonAsDown ? 0.28f : 0.18f));
        g.fillRoundedRectangle(bounds, 6.0f);
        g.setColour(accent.withAlpha(0.60f));
        g.drawRoundedRectangle(bounds.reduced(0.5f), 6.0f, 1.0f);
    }
    else if (shouldDrawButtonAsHighlighted || shouldDrawButtonAsDown)
    {
        g.setColour(AppColours::surfaceRaised.withAlpha(shouldDrawButtonAsDown ? 0.95f : 0.72f));
        g.fillRoundedRectangle(bounds, 6.0f);
    }

    if (compactMode)
    {
        auto inner = getLocalBounds().reduced(5, 2);
        auto dotArea = inner.removeFromLeft(8);
        g.setColour(accent);
        g.fillEllipse((float)dotArea.getX(),
                      (float)dotArea.getCentreY() - 3.0f,
                      6.0f,
                      6.0f);
        inner.removeFromLeft(3);

        g.setColour(active ? AppColours::textPrimary : AppColours::textSecondary);
        g.setFont(juce::Font(11.0f, active ? juce::Font::bold : juce::Font::plain));
        const auto text = compactLabel + " (" + juce::String(fileCount) + ")";
        g.drawText(text, inner, juce::Justification::centredLeft, true);
        return;
    }

    // Left 3px accent bar when active
    if (active)
    {
        auto bar = bounds.withWidth(3.0f).reduced(0.0f, 3.0f);
        g.setColour(accent);
        g.fillRoundedRectangle(bar, 1.5f);
    }

    auto inner = getLocalBounds().reduced(8, 3);
    inner.removeFromLeft(2);

    // Colored dot indicator
    auto dotArea = inner.removeFromLeft(12);
    g.setColour(accent);
    g.fillEllipse((float)dotArea.getX() + 1.0f,
                  (float)dotArea.getCentreY() - 4.0f,
                  8.0f,
                  8.0f);

    inner.removeFromLeft(5);

    // Count pill on right
    const auto countStr = juce::String(fileCount);
    const int pillW = juce::jmax(22, countStr.length() * 7 + 12);
    auto countBounds = inner.removeFromRight(pillW).withSizeKeepingCentre(pillW, 18);
    g.setColour(active ? accent.withAlpha(0.26f) : AppColours::surfaceSunken);
    g.fillRoundedRectangle(countBounds.toFloat(), 9.0f);
    g.setColour(active ? accent.brighter(0.25f) : AppColours::textSecondary);
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    g.drawText(countStr, countBounds, juce::Justification::centred, false);

    inner.removeFromRight(4);

    // Folder title
    g.setColour(active ? AppColours::textPrimary : AppColours::textSecondary);
    g.setFont(juce::Font(12.0f, active ? juce::Font::bold : juce::Font::plain));
    g.drawText(fullLabel, inner, juce::Justification::centredLeft, true);
}

//==============================================================================
// FileListBox implementation
//==============================================================================
RecentFilesPanel::FileListBox::FileListBox(RecentFilesPanel& o)
    : juce::ListBox({}, nullptr), owner(o)
{
    setModel(this);
    setRowHeight(62);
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
    const auto folderColour = RecentFilesPanel::getFolderColour(info.folder);
    const bool isSelected = rowIsSelected || (rowNumber == owner.selectedRow);

    auto cardBounds = juce::Rectangle<int>(0, 0, width, height).reduced(2, 2);

    // Row card background
    if (isSelected)
    {
        g.setColour(folderColour.withAlpha(0.16f));
        g.fillRoundedRectangle(cardBounds.toFloat(), 6.0f);
        g.setColour(folderColour.withAlpha(0.55f));
        g.drawRoundedRectangle(cardBounds.toFloat().reduced(0.5f), 6.0f, 1.0f);
    }
    else if ((rowNumber % 2) == 1)
    {
        g.setColour(AppColours::surfaceAlt.withAlpha(0.35f));
        g.fillRoundedRectangle(cardBounds.toFloat(), 6.0f);
    }

    // Sleek 3px left folder-color accent bar
    auto accentBar = juce::Rectangle<float>((float)cardBounds.getX() + 1.0f,
                                            (float)cardBounds.getY() + 4.0f,
                                            3.0f,
                                            (float)cardBounds.getHeight() - 8.0f);
    g.setColour(folderColour);
    g.fillRoundedRectangle(accentBar, 1.5f);

    auto content = cardBounds.reduced(8, 5);
    content.removeFromLeft(4); // Clear the 3px accent bar

    // Compact colored folder pill (PROJ / MASTER / SONG / STEM / AUDIO)
    auto pillColumn = content.removeFromLeft(56);
    auto pillBounds = pillColumn.withSizeKeepingCentre(54, 22);
    g.setColour(folderColour.withAlpha(0.20f));
    g.fillRoundedRectangle(pillBounds.toFloat(), 5.0f);
    g.setColour(folderColour.withAlpha(0.75f));
    g.drawRoundedRectangle(pillBounds.toFloat().reduced(0.5f), 5.0f, 1.0f);
    g.setColour(folderColour.brighter(0.30f));
    g.setFont(juce::Font(10.0f, juce::Font::bold));
    g.drawText(RecentFilesPanel::getFolderPillLabel(info.folder),
               pillBounds,
               juce::Justification::centred,
               false);

    content.removeFromLeft(8);

    // Right side - Date & size
    auto rightArea = content.removeFromRight(84);
    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(11.0f));
    g.drawText(info.dateString,
               rightArea.removeFromTop(rightArea.getHeight() / 2),
               juce::Justification::centredRight,
               true);
    g.drawText(info.sizeString,
               rightArea,
               juce::Justification::centredRight,
               true);

    content.removeFromRight(8);

    // Top line - Filename + optional compact subfolder badge
    auto topRow = content.removeFromTop(24);
    if (info.relativeSubfolder.isNotEmpty() && topRow.getWidth() > 160)
    {
        const auto folderHint = info.relativeSubfolder + "/";
        const int hintW = juce::jlimit(44, 110, folderHint.length() * 6 + 12);
        auto hintBounds = topRow.removeFromRight(hintW).withSizeKeepingCentre(hintW, 18);
        g.setColour(AppColours::surfaceSunken);
        g.fillRoundedRectangle(hintBounds.toFloat(), 4.0f);
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(10.0f));
        g.drawText(folderHint, hintBounds.reduced(4, 0), juce::Justification::centred, true);
        topRow.removeFromRight(6);
    }

    g.setColour(AppColours::textPrimary);
    g.setFont(juce::Font(13.5f, juce::Font::bold));
    g.drawText(info.displayName, topRow, juce::Justification::centredLeft, true);

    // Bottom details line - preserves genre/BPM/key/audit badges + audio format/folder details
    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(11.5f));
    juce::String details;

    auto appendDetail = [&details](const juce::String& part)
    {
        if (part.isEmpty())
            return;
        if (details.isNotEmpty())
            details += " | ";
        details += part;
    };

    if (info.isProject)
    {
        appendDetail("Apollo Project");
    }
    else if (info.isAudio)
    {
        auto ext = info.file.getFileExtension().trimCharactersAtStart(".").toUpperCase();
        if (ext.isEmpty())
            ext = "AUDIO";
        appendDetail(ext);
        if (info.folder == WorkspaceFolder::Exports)
            appendDetail("Master / Mix");
        else if (info.folder == WorkspaceFolder::Stems)
            appendDetail("Stem / Take");
        else
            appendDetail("Audio / Vocal");
    }
    else if (info.genre.isNotEmpty())
    {
        appendDetail(info.genre);
    }

    if (info.bpm > 0)
        appendDetail(juce::String(info.bpm) + " BPM");

    if (info.key.isNotEmpty())
        appendDetail(info.key);

    if (info.hasAnalysis)
    {
        const int pct = juce::roundToInt(juce::jlimit(0.0, 1.0, info.genreMatchScore) * 100.0);
        juce::String auditText = "Audit " + juce::String(pct) + "%";
        if (info.drumsPresent)
            auditText += " +Drums";
        appendDetail(auditText);
    }

    if (info.seed != 0)
        appendDetail("seed " + juce::String(info.seed));

    if (info.promptSnippet.isNotEmpty())
        appendDetail(info.promptSnippet);

    g.drawText(details, content, juce::Justification::centredLeft, true);
}

void RecentFilesPanel::FileListBox::listBoxItemClicked(int row, const juce::MouseEvent& e)
{
    DBG("RecentFilesPanel: Click on row " << row);
    owner.selectedRow = row;
    owner.updateActionButtonStates();
    repaint();

    if (e.mods.isRightButtonDown() || e.mods.isPopupMenu())
    {
        owner.showContextMenu(row);
    }
}

void RecentFilesPanel::FileListBox::listBoxItemDoubleClicked(int row, const juce::MouseEvent&)
{
    owner.handleRowDoubleClicked(row);
}

void RecentFilesPanel::FileListBox::selectedRowsChanged(int lastRowSelected)
{
    owner.selectedRow = (lastRowSelected >= 0 && lastRowSelected < owner.files.size())
                            ? lastRowSelected
                            : -1;
    owner.updateActionButtonStates();
    repaint();
}

juce::String RecentFilesPanel::FileListBox::getTooltipForRow(int row)
{
    if (row >= 0 && row < owner.files.size())
    {
        const auto& info = owner.files[row];
        juce::String tooltip;
        tooltip << info.displayName << " [" << RecentFilesPanel::getFolderName(info.folder) << "]\n"
                << info.file.getFullPathName() << "\n"
                << "Modified: " << info.lastModified.toString(true, true) << "\n"
                << "Size: " << info.sizeString << "\n";

        if (info.relativeSubfolder.isNotEmpty())
            tooltip << "Folder: " << info.relativeSubfolder << "/\n";

        if (info.seed != 0)
            tooltip << "Seed: " << juce::String(info.seed) << "\n";
        if (info.generatedAtIso.isNotEmpty())
            tooltip << "Generated: " << info.generatedAtIso << "\n";
        if (info.promptSnippet.isNotEmpty())
            tooltip << "Prompt: " << info.promptSnippet << "\n";
        if (info.hasAnalysis)
        {
            tooltip << "Analysis: genre_match=" << juce::String(info.genreMatchScore, 2)
                    << ", drums=" << (info.drumsPresent ? "yes" : "no") << "\n";
        }

        tooltip << "\n";
        if (info.isAudio)
        {
            if (info.folder == WorkspaceFolder::Exports)
                tooltip << "Double-click to add as Audio Track or audition Master Reference WAV\n";
            else
                tooltip << "Double-click to add as Audio Track (keeps current project)\n";
        }
        else
        {
            tooltip << "Double-click to open\n";
        }
        tooltip << "Right-click for options";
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

    // Compact search box
    searchEditor.setMultiLine(false);
    searchEditor.setReturnKeyStartsNewLine(false);
    searchEditor.setScrollbarsShown(false);
    searchEditor.setFont(juce::Font(12.0f));
    searchEditor.setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
    searchEditor.setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
    searchEditor.setColour(juce::TextEditor::focusedOutlineColourId, AppColours::inputFocus);
    searchEditor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
    searchEditor.setTextToShowWhenEmpty("Search files, vocals, projects...", AppColours::textSecondary);
    searchEditor.onTextChange = [this]()
    {
        searchQuery = searchEditor.getText().trim();
        rebuildFilteredFiles();
    };
    addAndMakeVisible(searchEditor);

    // + Import button (imports external audio into output/imports/ + adds Audio Track)
    const auto importsAccent = getFolderColour(WorkspaceFolder::Imports);
    importAudioButton.setColour(juce::TextButton::buttonColourId, importsAccent.withAlpha(0.24f));
    importAudioButton.setColour(juce::TextButton::textColourOffId, importsAccent.brighter(0.35f));
    importAudioButton.setTooltip("Import external audio/vocal into workspace imports/ and add as an Audio Track");
    importAudioButton.onClick = [this] { browseAndImportExternalAudio(); };
    addAndMakeVisible(importAudioButton);

    // + Track button (enabled when an audio file is selected)
    const auto stemsAccent = getFolderColour(WorkspaceFolder::Stems);
    addToTrackButton.setColour(juce::TextButton::buttonColourId, stemsAccent.withAlpha(0.22f));
    addToTrackButton.setColour(juce::TextButton::textColourOffId, stemsAccent.brighter(0.35f));
    addToTrackButton.setTooltip("Add selected audio file as a new Audio Track without replacing the current project");
    addToTrackButton.onClick = [this] { importSelectedAudioToTrack(false, false); };
    addToTrackButton.setEnabled(false);
    addAndMakeVisible(addToTrackButton);

    // 16 Pads quick-chop button (enabled when an audio file is selected)
    chopToPadsButton.setWantsKeyboardFocus(false);
    chopToPadsButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.withAlpha(0.22f));
    chopToPadsButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
    chopToPadsButton.setTooltip("Chop selected audio file into 16 MPC Pads (Equal 16)");
    chopToPadsButton.onClick = [this] { chopSelectedAudioToPads(0, false); };
    chopToPadsButton.setEnabled(false);
    addAndMakeVisible(chopToPadsButton);

    // Sync button
    refreshButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    refreshButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    refreshButton.setTooltip("Refresh workspace files");
    refreshButton.onClick = [this] { refresh(); };
    addAndMakeVisible(refreshButton);

    // Open folder button
    openFolderButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    openFolderButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    openFolderButton.setTooltip("Reveal selected file or open workspace folder in Explorer");
    openFolderButton.onClick = [this] { revealInExplorer(); };
    addAndMakeVisible(openFolderButton);

    // Delete button
    deleteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    deleteButton.setColour(juce::TextButton::textColourOffId, AppColours::error);
    deleteButton.setTooltip("Move selected file to Recycle Bin");
    deleteButton.onClick = [this] { deleteSelectedFile(); };
    deleteButton.setEnabled(false);
    addAndMakeVisible(deleteButton);

    // Color-coded workspace folder buttons
    struct FolderSpec
    {
        WorkspaceFolder folder;
        const char* compactName;
    };
    static constexpr FolderSpec kFolderSpecs[kNumWorkspaceFolders] = {
        { WorkspaceFolder::All,       "All" },
        { WorkspaceFolder::Projects,  "Proj" },
        { WorkspaceFolder::Exports,   "Exports" },
        { WorkspaceFolder::Generated, "Songs" },
        { WorkspaceFolder::Stems,     "Stems" },
        { WorkspaceFolder::Imports,   "Imports" }
    };

    for (int i = 0; i < kNumWorkspaceFolders; ++i)
    {
        const auto folderType = kFolderSpecs[i].folder;
        folderButtons[(size_t)i] = std::make_unique<FolderButton>(
            folderType,
            getFolderName(folderType),
            kFolderSpecs[i].compactName,
            getFolderColour(folderType));
        folderButtons[(size_t)i]->onClick = [this, folderType]()
        {
            setActiveFolder(folderType);
        };
        addAndMakeVisible(*folderButtons[(size_t)i]);
    }
    updateFolderButtonStates();

    // File list
    fileList = std::make_unique<FileListBox>(*this);
    addAndMakeVisible(*fileList);

    // Empty state label
    emptyLabel.setFont(juce::Font(13.5f));
    emptyLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    emptyLabel.setJustificationType(juce::Justification::centred);
    addChildComponent(emptyLabel);

    // Default output directory - relative to app executable
    auto appDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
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

    // Header horizontal divider
    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawHorizontalLine(headerDividerY, 10.0f, (float)getWidth() - 10.0f);

    // Optional left folder rail vertical divider
    if (railDividerX > 0)
    {
        g.setColour(AppColours::border.withAlpha(0.65f));
        g.drawVerticalLine(railDividerX, (float)headerDividerY + 4.0f, (float)getHeight() - 10.0f);
    }
}

void RecentFilesPanel::resized()
{
    auto bounds = getLocalBounds().reduced(10);
    const int panelWidth = getWidth();

    if (panelWidth >= kSingleRowHeaderMinWidth)
    {
        auto headerRow = bounds.removeFromTop(28);

        titleLabel.setBounds(headerRow.removeFromLeft(88));
        headerRow.removeFromLeft(6);

        deleteButton.setBounds(headerRow.removeFromRight(34).withSizeKeepingCentre(34, 24));
        headerRow.removeFromRight(3);
        openFolderButton.setBounds(headerRow.removeFromRight(42).withSizeKeepingCentre(42, 24));
        headerRow.removeFromRight(3);
        refreshButton.setBounds(headerRow.removeFromRight(42).withSizeKeepingCentre(42, 24));
        headerRow.removeFromRight(3);
        chopToPadsButton.setBounds(headerRow.removeFromRight(56).withSizeKeepingCentre(56, 24));
        headerRow.removeFromRight(3);
        addToTrackButton.setBounds(headerRow.removeFromRight(56).withSizeKeepingCentre(56, 24));
        headerRow.removeFromRight(3);
        importAudioButton.setBounds(headerRow.removeFromRight(62).withSizeKeepingCentre(62, 24));
        headerRow.removeFromRight(6);

        searchEditor.setBounds(headerRow.withSizeKeepingCentre(headerRow.getWidth(), 24));
        headerDividerY = headerRow.getBottom() + 5;
        bounds.removeFromTop(10);
    }
    else
    {
        auto headerRow = bounds.removeFromTop(26);
        const bool veryNarrow = (panelWidth < 420);
        const int gap = veryNarrow ? 2 : 3;
        const int delW = veryNarrow ? 28 : 30;
        const int openW = veryNarrow ? 34 : 38;
        const int syncW = veryNarrow ? 34 : 38;
        const int padsW = veryNarrow ? 46 : 52;
        const int trackW = veryNarrow ? 46 : 52;
        const int importW = veryNarrow ? 52 : 58;

        deleteButton.setBounds(headerRow.removeFromRight(delW).withSizeKeepingCentre(delW, 22));
        headerRow.removeFromRight(gap);
        openFolderButton.setBounds(headerRow.removeFromRight(openW).withSizeKeepingCentre(openW, 22));
        headerRow.removeFromRight(gap);
        refreshButton.setBounds(headerRow.removeFromRight(syncW).withSizeKeepingCentre(syncW, 22));
        headerRow.removeFromRight(gap);
        chopToPadsButton.setBounds(headerRow.removeFromRight(padsW).withSizeKeepingCentre(padsW, 22));
        headerRow.removeFromRight(gap);
        addToTrackButton.setBounds(headerRow.removeFromRight(trackW).withSizeKeepingCentre(trackW, 22));
        headerRow.removeFromRight(gap);
        importAudioButton.setBounds(headerRow.removeFromRight(importW).withSizeKeepingCentre(importW, 22));
        headerRow.removeFromRight(4);

        titleLabel.setBounds(headerRow);

        bounds.removeFromTop(5);
        auto searchRow = bounds.removeFromTop(24);
        searchEditor.setBounds(searchRow);

        headerDividerY = searchRow.getBottom() + 5;
        bounds.removeFromTop(10);
    }

    // Folder rail (left column >= 500px) or compact top strip (< 500px)
    if (panelWidth >= kLeftRailMinPanelWidth)
    {
        auto railArea = bounds.removeFromLeft(kLeftRailWidth);
        railDividerX = railArea.getRight() + 4;
        bounds.removeFromLeft(10);

        const int itemH = 30;
        const int gap = 4;
        for (int i = 0; i < kNumWorkspaceFolders; ++i)
        {
            if (auto* btn = folderButtons[(size_t)i].get())
            {
                btn->setCompactMode(false);
                btn->setBounds(railArea.removeFromTop(itemH));
                railArea.removeFromTop(gap);
            }
        }
    }
    else
    {
        railDividerX = -1;
        auto stripArea = bounds.removeFromTop(26);
        const int gap = 3;
        const int totalGaps = gap * (kNumWorkspaceFolders - 1);
        const int chipW = juce::jmax(32, (stripArea.getWidth() - totalGaps) / kNumWorkspaceFolders);

        for (int i = 0; i < kNumWorkspaceFolders; ++i)
        {
            if (auto* btn = folderButtons[(size_t)i].get())
            {
                btn->setCompactMode(true);
                const int w = (i == kNumWorkspaceFolders - 1) ? stripArea.getWidth() : chipW;
                btn->setBounds(stripArea.removeFromLeft(w));
                if (i < kNumWorkspaceFolders - 1)
                    stripArea.removeFromLeft(gap);
            }
        }
        bounds.removeFromTop(6);
    }

    // File list fills remaining space
    if (fileList != nullptr)
        fileList->setBounds(bounds);
    emptyLabel.setBounds(bounds);

    const bool hasFiles = !files.isEmpty();
    if (fileList != nullptr)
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

void RecentFilesPanel::setActiveFolder(WorkspaceFolder folder)
{
    if (activeFolder == folder)
        return;

    activeFolder = folder;
    updateFolderButtonStates();
    rebuildFilteredFiles();
    repaint();
}

int RecentFilesPanel::getFolderFileCount(WorkspaceFolder folder) const
{
    return folderCounts[(size_t)folderToIndex(folder)];
}

void RecentFilesPanel::setSearchQuery(const juce::String& query)
{
    const auto trimmed = query.trim();
    if (searchEditor.getText() != query)
        searchEditor.setText(query, juce::dontSendNotification);

    if (searchQuery != trimmed)
    {
        searchQuery = trimmed;
        rebuildFilteredFiles();
    }
}

void RecentFilesPanel::scanDirectorySynchronouslyForTest()
{
    if (!outputDirectory.isDirectory())
    {
        applyScanResults({}, 0);
        return;
    }

    // Invalidate any in-flight async scans so stale results cannot overwrite this sync scan
    ++scanGeneration;
    scanInFlight.store(false);

    auto result = performDirectoryScan(outputDirectory, *scanCache, true);
    lastScanTime = juce::Time::getCurrentTime();
    applyScanResults(std::move(result.scannedFiles), result.totalFoundCount);
}

void RecentFilesPanel::triggerImportSelectedToTrackForTest(bool atPlayhead, bool copyToImports)
{
    int rowToUse = selectedRow;
    if (rowToUse < 0 && !files.isEmpty())
    {
        for (int i = 0; i < files.size(); ++i)
        {
            if (files[i].isAudio)
            {
                rowToUse = i;
                break;
            }
        }
    }

    if (rowToUse >= 0 && rowToUse < files.size())
    {
        selectedRow = rowToUse;
        const auto& info = files[rowToUse];
        if (info.isAudio && info.file.existsAsFile())
        {
            listeners.call(&Listener::importAudioToTrackRequested, info.file, atPlayhead, copyToImports);
        }
    }
}

bool RecentFilesPanel::triggerChopSelectedToPadsForTest(int chopModeId, bool openChopEditor)
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return false;

    const auto& info = files[selectedRow];
    if (!info.isAudio || !info.file.existsAsFile())
        return false;

    listeners.call(&Listener::chopAudioFileToPadsRequested, info.file, chopModeId, openChopEditor);
    return true;
}

void RecentFilesPanel::selectRowForTest(int row)
{
    if (row >= 0 && row < files.size())
    {
        selectedRow = row;
        if (fileList != nullptr)
            fileList->selectRow(row, false, true);
    }
    else
    {
        selectedRow = -1;
        if (fileList != nullptr)
            fileList->deselectAllRows();
    }
    updateActionButtonStates();
}

juce::File RecentFilesPanel::getVisibleFileAt(int row) const
{
    if (row >= 0 && row < files.size())
        return files[row].file;
    return {};
}

RecentFilesPanel::WorkspaceFolder RecentFilesPanel::getVisibleFileFolderAt(int row) const
{
    if (row >= 0 && row < files.size())
        return files[row].folder;
    return WorkspaceFolder::All;
}

//==============================================================================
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

RecentFilesPanel::ScanResult RecentFilesPanel::performDirectoryScan(const juce::File& dir,
                                                                    ScanCache& cache,
                                                                    bool forceReload)
{
    ScanResult result;
    if (!dir.isDirectory())
        return result;

    struct DirEntry
    {
        juce::File file;
        juce::String relativePath;
        juce::Time lastModified;
        juce::int64 size = 0;
        juce::int64 reportModMs = 0;
        juce::int64 reportSize = -1;
    };

    std::vector<DirEntry> rawEntries;
    rawEntries.reserve(128);
    std::unordered_set<std::string> rootMidiStems;

    const juce::String wildcards = "*.mmg;*.mid;*.midi;*.wav;*.wave;*.flac;*.mp3;*.aiff;*.aif;*.ogg";
    for (const auto& iter : juce::RangedDirectoryIterator(dir, true, wildcards, juce::File::findFiles))
    {
        const auto file = iter.getFile();
        const auto relPath = file.getRelativePathFrom(dir).replaceCharacter('\\', '/');
        if (hasHiddenOrInternalSegment(relPath))
            continue;

        if (file.getParentDirectory() == dir && file.hasFileExtension(".mid;.midi"))
            rootMidiStems.insert(file.getFileNameWithoutExtension().toLowerCase().toStdString());

        rawEntries.push_back({
            file,
            relPath,
            iter.getModificationTime(),
            iter.getFileSize(),
            0,
            -1
        });
    }

    // Deduplicate sibling auto-rendered backing .wav files directly in dir that match a root .mid
    // while keeping ALL exports, masters, live mixes, stems, takes, vocals, recordings, and imports.
    std::vector<DirEntry> entries;
    entries.reserve(rawEntries.size());
    for (auto& entry : rawEntries)
    {
        if (entry.file.hasFileExtension(".wav") && entry.file.getParentDirectory() == dir)
        {
            const auto stemLower = entry.file.getFileNameWithoutExtension().toLowerCase();
            const bool isDistinctAudioAsset = hasExportAudioFilenamePattern(stemLower)
                                              || hasStemAudioFilenamePattern(stemLower)
                                              || hasVocalAudioFilenamePattern(stemLower);
            if (!isDistinctAudioAsset
                && rootMidiStems.find(stemLower.toStdString()) != rootMidiStems.end())
            {
                continue;
            }
        }
        entries.push_back(std::move(entry));
    }

    std::sort(entries.begin(), entries.end(),
              [](const DirEntry& a, const DirEntry& b)
              {
                  if (a.lastModified != b.lastModified)
                      return a.lastModified > b.lastModified;
                  return a.relativePath.compareIgnoreCase(b.relativePath) < 0;
              });

    result.totalFoundCount = (int)entries.size();
    const int maxFiles = juce::jmin(kMaxScannedFiles, result.totalFoundCount);

    // Build lightweight directory signature (including sibling *_render_report.json stat for MIDI songs)
    const auto metadataFile = dir.getChildFile("project_metadata.json");
    const bool metadataExists = metadataFile.existsAsFile();
    const juce::int64 metadataModMs = metadataExists
        ? metadataFile.getLastModificationTime().toMilliseconds()
        : 0;
    const juce::int64 metadataSize = metadataExists ? metadataFile.getSize() : -1;

    juce::String signature;
    signature.preallocateBytes((size_t)(maxFiles * 80 + 64));
    signature << result.totalFoundCount << "|" << metadataModMs << "|" << metadataSize;
    for (int i = 0; i < maxFiles; ++i)
    {
        auto& e = entries[(size_t)i];
        if (e.file.hasFileExtension(".mid;.midi"))
        {
            const auto reportFile = e.file.getSiblingFile(e.file.getFileNameWithoutExtension() + "_render_report.json");
            if (reportFile.existsAsFile())
            {
                e.reportModMs = reportFile.getLastModificationTime().toMilliseconds();
                e.reportSize = reportFile.getSize();
            }
        }
        signature << "|" << e.relativePath
                  << ":" << e.lastModified.toMilliseconds()
                  << ":" << e.size
                  << ":" << e.reportModMs
                  << ":" << e.reportSize;
    }

    {
        const juce::ScopedLock sl(cache.lock);
        const auto rootPath = dir.getFullPathName();
        if (cache.rootDirectoryPath != rootPath)
        {
            cache.rootDirectoryPath = rootPath;
            cache.fileCache.clear();
            cache.lastDirectorySignature.clear();
        }

        if (!forceReload && cache.lastDirectorySignature == signature)
        {
            result.shouldDeliver = false;
            return result;
        }

        ensureMetadataIndexLoaded(cache, dir);

        const auto now = juce::Time::getCurrentTime();
        result.scannedFiles.ensureStorageAllocated(maxFiles);

        for (int i = 0; i < maxFiles; ++i)
        {
            const auto& e = entries[(size_t)i];
            const auto fullPathStd = e.file.getFullPathName().toStdString();
            const juce::int64 fileModMs = e.lastModified.toMilliseconds();

            auto it = cache.fileCache.find(fullPathStd);
            if (it != cache.fileCache.end()
                && it->second.fileModTimeMs == fileModMs
                && it->second.fileSize == e.size
                && it->second.metadataVersion == cache.metadataVersion
                && it->second.reportModTimeMs == e.reportModMs
                && it->second.reportSize == e.reportSize)
            {
                FileInfo cachedInfo = it->second.info;
                cachedInfo.dateString = formatRelativeDate(e.lastModified, now);
                result.scannedFiles.add(std::move(cachedInfo));
            }
            else
            {
                FileInfo built = buildFileInfo(e.file, dir, e.lastModified, e.size, cache, now);
                CachedFileRecord rec;
                rec.fileModTimeMs = fileModMs;
                rec.fileSize = e.size;
                rec.metadataVersion = cache.metadataVersion;
                rec.reportModTimeMs = e.reportModMs;
                rec.reportSize = e.reportSize;
                rec.info = built;
                cache.fileCache[fullPathStd] = std::move(rec);
                result.scannedFiles.add(std::move(built));
            }
        }

        cache.lastDirectorySignature = signature;
    }

    return result;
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
        auto result = performDirectoryScan(dir, *cache, forceReload);

        juce::MessageManager::callAsync([safeThis, expectedGen,
                                         result = std::move(result)]() mutable
        {
            if (safeThis == nullptr)
                return;

            if (safeThis->scanGeneration.load() != expectedGen)
                return;

            safeThis->scanInFlight.store(false);
            safeThis->lastScanTime = juce::Time::getCurrentTime();

            if (result.shouldDeliver)
                safeThis->applyScanResults(std::move(result.scannedFiles), result.totalFoundCount);
        });
    });
}

void RecentFilesPanel::applyScanResults(juce::Array<FileInfo> scannedFiles, int totalFoundCount)
{
    allFiles = std::move(scannedFiles);
    lastFileCount = totalFoundCount;

    folderCounts.fill(0);
    folderCounts[(size_t)folderToIndex(WorkspaceFolder::All)] = allFiles.size();
    for (const auto& info : allFiles)
    {
        const int idx = folderToIndex(info.folder);
        if (idx > 0 && idx < kNumWorkspaceFolders)
            ++folderCounts[(size_t)idx];
    }

    updateFolderButtonStates();
    rebuildFilteredFiles();

    DBG("RecentFilesPanel: Scan complete, showing " << files.size()
        << " visible of " << allFiles.size() << " total (" << totalFoundCount << " found)");
}

void RecentFilesPanel::rebuildFilteredFiles()
{
    juce::String previouslySelectedPath;
    if (selectedRow >= 0 && selectedRow < files.size())
        previouslySelectedPath = files[selectedRow].file.getFullPathName();

    files.clearQuick();
    files.ensureStorageAllocated(allFiles.size());

    const auto queryLower = searchQuery.toLowerCase();
    const bool hasQuery = queryLower.isNotEmpty();

    for (const auto& info : allFiles)
    {
        if (activeFolder != WorkspaceFolder::All && info.folder != activeFolder)
            continue;

        if (hasQuery)
        {
            const bool matched = info.displayName.toLowerCase().contains(queryLower)
                              || info.file.getFileName().toLowerCase().contains(queryLower)
                              || info.relativeSubfolder.toLowerCase().contains(queryLower)
                              || info.genre.toLowerCase().contains(queryLower)
                              || info.key.toLowerCase().contains(queryLower)
                              || info.promptSnippet.toLowerCase().contains(queryLower)
                              || getFolderName(info.folder).toLowerCase().contains(queryLower)
                              || getFolderPillLabel(info.folder).toLowerCase().contains(queryLower);
            if (!matched)
                continue;
        }

        files.add(info);
    }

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

    if (fileList != nullptr)
    {
        fileList->updateContent();
        if (selectedRow >= 0)
            fileList->selectRow(selectedRow, false, true);
        else
            fileList->deselectAllRows();
        fileList->repaint();
    }

    updateEmptyStateMessage();
    updateActionButtonStates();

    const bool hasFiles = !files.isEmpty();
    if (fileList != nullptr)
        fileList->setVisible(hasFiles);
    emptyLabel.setVisible(!hasFiles);
}

void RecentFilesPanel::updateFolderButtonStates()
{
    for (int i = 0; i < kNumWorkspaceFolders; ++i)
    {
        if (auto* btn = folderButtons[(size_t)i].get())
        {
            const auto folder = btn->getFolder();
            btn->setCount(folderCounts[(size_t)folderToIndex(folder)]);
            btn->setActive(folder == activeFolder);
        }
    }
}

void RecentFilesPanel::updateActionButtonStates()
{
    const bool hasValidSelection = (selectedRow >= 0 && selectedRow < files.size());
    const bool audioSelected = hasValidSelection && files[selectedRow].isAudio;
    addToTrackButton.setEnabled(audioSelected);
    chopToPadsButton.setEnabled(audioSelected);
    deleteButton.setEnabled(hasValidSelection);
}

void RecentFilesPanel::updateEmptyStateMessage()
{
    if (allFiles.isEmpty())
    {
        emptyLabel.setText("No studio files found.\nGenerate music or click + Import to add audio!",
                           juce::dontSendNotification);
    }
    else if (searchQuery.isNotEmpty())
    {
        emptyLabel.setText("No files matching \"" + searchQuery + "\" in " + getFolderName(activeFolder) + ".",
                           juce::dontSendNotification);
    }
    else
    {
        emptyLabel.setText("No files in " + getFolderName(activeFolder) + ".",
                           juce::dontSendNotification);
    }
}

RecentFilesPanel::FileInfo RecentFilesPanel::buildFileInfo(const juce::File& file,
                                                           const juce::File& outputRoot,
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
    info.folder = classifyFile(file, outputRoot);
    info.isProject = file.hasFileExtension(".mmg");
    info.isMidi = file.hasFileExtension(".mid;.midi");
    info.isAudio = isAudioFile(file);

    if (outputRoot != juce::File() && file.isAChildOf(outputRoot))
    {
        const auto parent = file.getParentDirectory();
        if (parent != outputRoot)
            info.relativeSubfolder = parent.getRelativePathFrom(outputRoot).replaceCharacter('\\', '/');
    }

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

    // O(1) lookup in the pre-parsed project_metadata.json index (for generated MIDI songs)
    if (info.isMidi)
    {
        const auto midiKey = file.getFileName().toLowerCase().toStdString();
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
    }

    // Parse filename fallback for any fields not provided by metadata:
    // Example: trap_soul_92.0bpm_Gminor_20251209_125555.mid
    auto nameWithoutExt = file.getFileNameWithoutExtension();
    auto parts = juce::StringArray::fromTokens(nameWithoutExt, "_", "");

    if (parts.size() >= 1)
    {
        if (info.isMidi && info.genre.isEmpty())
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

    // Create unique, scannable display name from filename
    auto base = nameWithoutExt.replaceCharacter('_', ' ').trim();
    if (base.isEmpty())
        base = (metadataUsed && info.promptSnippet.isNotEmpty()) ? info.promptSnippet : info.genre;

    info.displayName = base.trim();
    if (info.displayName.length() > 0)
        info.displayName = info.displayName.substring(0, 1).toUpperCase()
                         + info.displayName.substring(1);

    // Render report (optional): provide analysis proof for generated MIDI songs
    if (info.isMidi)
    {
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
                        info.genreMatchScore = (double)scoreVar;

                    auto drumsVar = analysisObj->getProperty("drums");
                    if (auto* drumsObj = drumsVar.getDynamicObject())
                        info.drumsPresent = (bool)drumsObj->getProperty("drums_present");

                    info.hasAnalysis = (info.genreMatchScore >= 0.0);
                }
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

//==============================================================================
// Non-destructive interactions & session loading
//==============================================================================
void RecentFilesPanel::handleRowDoubleClicked(int row)
{
    if (row < 0 || row >= files.size())
        return;

    selectedRow = row;
    updateActionButtonStates();
    const auto info = files[row];

    if (!info.file.existsAsFile())
    {
        refresh();
        return;
    }

    // Projects (.mmg) and Generated Songs (.mid/.midi) open the session as before
    if (info.isProject || info.isMidi)
    {
        loadSelectedFile();
        return;
    }

    // Audio files are strictly non-destructive on double-click
    if (info.isAudio)
    {
        if (info.folder == WorkspaceFolder::Exports)
        {
            showExportDoubleClickMenu(row);
        }
        else
        {
            // Stems, Takes, Imports, and Vocals add directly onto a new Audio Track
            listeners.call(&Listener::importAudioToTrackRequested, info.file, false, false);
        }
    }
}

void RecentFilesPanel::showExportDoubleClickMenu(int row)
{
    if (row < 0 || row >= files.size())
        return;

    const auto audioFile = files[row].file;
    juce::PopupMenu menu;
    menu.addItem(1, "Add as Audio Track (Keep Project)");
    menu.addItem(2, "Audition as Master Reference WAV");

    juce::PopupMenu::Options opts;
    if (fileList != nullptr)
    {
        const auto rowLocal = fileList->getRowPosition(row, true);
        opts = opts.withTargetScreenArea(fileList->localAreaToGlobal(rowLocal));
    }

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    menu.showMenuAsync(opts,
        [safeThis, audioFile](int result)
        {
            if (safeThis == nullptr || !audioFile.existsAsFile())
                return;

            if (result == 1)
            {
                safeThis->listeners.call(&Listener::importAudioToTrackRequested, audioFile, false, false);
            }
            else if (result == 2)
            {
                if (safeThis->listeners.isEmpty())
                    safeThis->audioEngine.loadAudioFile(audioFile);
                safeThis->listeners.call(&Listener::loadAudioAsMasterReferenceRequested, audioFile);
            }
        });
}

void RecentFilesPanel::browseAndImportExternalAudio()
{
    const auto initialDir = outputDirectory.isDirectory()
        ? outputDirectory
        : juce::File::getSpecialLocation(juce::File::userMusicDirectory);

    auto chooser = std::make_shared<juce::FileChooser>(
        "Import Audio / Vocal into Studio Workspace",
        initialDir,
        "*.wav;*.wave;*.flac;*.mp3;*.aiff;*.aif;*.ogg"
    );

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, chooser](const juce::FileChooser& fc)
        {
            if (safeThis == nullptr)
                return;

            const auto chosen = fc.getResult();
            if (chosen.existsAsFile())
            {
                safeThis->listeners.call(&Listener::importAudioToTrackRequested, chosen, false, true);
            }
        });
}

void RecentFilesPanel::importSelectedAudioToTrack(bool atPlayhead, bool copyToImports)
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;

    const auto info = files[selectedRow];
    if (!info.isAudio)
        return;

    if (!info.file.existsAsFile())
    {
        refresh();
        return;
    }

    listeners.call(&Listener::importAudioToTrackRequested, info.file, atPlayhead, copyToImports);
}

void RecentFilesPanel::chopSelectedAudioToPads(int chopModeId, bool openChopEditor)
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;

    const auto info = files[selectedRow];
    if (!info.isAudio)
        return;

    if (!info.file.existsAsFile())
    {
        refresh();
        return;
    }

    listeners.call(&Listener::chopAudioFileToPadsRequested, info.file, chopModeId, openChopEditor);
}

void RecentFilesPanel::auditionSelectedAsMasterReference()
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;

    const auto info = files[selectedRow];
    if (!info.isAudio)
        return;

    if (!info.file.existsAsFile())
    {
        refresh();
        return;
    }

    if (listeners.isEmpty())
        audioEngine.loadAudioFile(info.file);
    listeners.call(&Listener::loadAudioAsMasterReferenceRequested, info.file);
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
        const bool isAudio = isAudioFile(info.file);

        if (isMidi)
        {
            const bool loaded = audioEngine.loadMidiFile(info.file);
            juce::ignoreUnused(loaded);
            DBG("  AudioEngine MIDI load result: " << (loaded ? "SUCCESS" : "FAILED"));
        }
        else if (isAudio && listeners.isEmpty())
        {
            const bool loaded = audioEngine.loadAudioFile(info.file);
            juce::ignoreUnused(loaded);
            DBG("  AudioEngine audio load result: " << (loaded ? "SUCCESS" : "FAILED"));
        }

        // Notify listeners so Arrange/Piano Roll/MainComponent hydrate metadata, tracks, BPM, or load .mmg project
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
    updateActionButtonStates();
    const auto info = files[row];

    juce::PopupMenu menu;
    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);

    if (info.isAudio)
    {
        menu.addItem(10, "Add as Audio Track at Bar 1 (Keep Project)", true);
        menu.addItem(11, "Add as Audio Track at Playhead (Keep Project)", true);
        menu.addItem(12, "Audition as Master Reference WAV", true);
        menu.addSeparator();
        menu.addItem(14, "Chop into 16 MPC Pads (Equal 16)", true);
        menu.addItem(15, "Chop into 16 MPC Pads (Transient)", true);
        menu.addItem(16, "Open in MPC Sample Chop Editor...", true);
        menu.addSeparator();
        menu.addItem(13, "Analyze Reference Audio", true);
        menu.addSeparator();
        menu.addItem(2, "Reveal in Explorer", true);
        menu.addItem(3, "Export Copy to...", true);
        menu.addItem(4, "Rename...", true);
        menu.addSeparator();
        menu.addItem(5, "Delete", true);

        menu.showMenuAsync(juce::PopupMenu::Options(),
            [safeThis, audioFile = info.file](int result)
            {
                if (safeThis == nullptr)
                    return;

                switch (result)
                {
                    case 10: safeThis->importSelectedAudioToTrack(false, false); break;
                    case 11: safeThis->importSelectedAudioToTrack(true, false); break;
                    case 12: safeThis->auditionSelectedAsMasterReference(); break;
                    case 14: safeThis->chopSelectedAudioToPads(0, false); break;
                    case 15: safeThis->chopSelectedAudioToPads(1, false); break;
                    case 16: safeThis->chopSelectedAudioToPads(0, true); break;
                    case 13:
                        if (audioFile.existsAsFile())
                            safeThis->listeners.call(&Listener::analyzeFileRequested, audioFile);
                        break;
                    case 2: safeThis->revealInExplorer(); break;
                    case 3: safeThis->exportSelectedFile(); break;
                    case 4: safeThis->renameSelectedFile(); break;
                    case 5: safeThis->deleteSelectedFile(); break;
                    default: break;
                }
            });
        return;
    }

    menu.addItem(1, info.isProject ? "Open Project" : "Load Song", true);
    menu.addItem(8, "Export to WAV...", info.isMidi);
    menu.addSeparator();
    menu.addItem(2, "Reveal in Explorer", true);
    menu.addItem(3, info.isProject ? "Export Project to..." : "Export MIDI to...", true);
    menu.addItem(4, "Rename...", true);
    menu.addSeparator();
    menu.addItem(5, "Delete", true);
    menu.addSeparator();
    menu.addItem(6, "Delete ALL Files...", true);

    menu.showMenuAsync(juce::PopupMenu::Options(),
        [safeThis](int result)
        {
            if (safeThis == nullptr)
                return;

            switch (result)
            {
                case 1: safeThis->loadSelectedFile(); break;
                case 8: safeThis->exportToWav(); break;
                case 2: safeThis->revealInExplorer(); break;
                case 3: safeThis->exportSelectedFile(); break;
                case 4: safeThis->renameSelectedFile(); break;
                case 5: safeThis->deleteSelectedFile(); break;
                case 6: safeThis->deleteAllFiles(); break;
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

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    chooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, chooser, midiFile](const juce::FileChooser& fc)
        {
            if (safeThis == nullptr)
                return;

            auto destFile = fc.getResult();
            if (destFile != juce::File{})
            {
                if (!destFile.hasFileExtension(".wav"))
                    destFile = destFile.withFileExtension("wav");

                if (!safeThis->audioEngine.loadMidiFile(midiFile))
                {
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::MessageBoxIconType::WarningIcon,
                        "Export Failed",
                        "Could not load the MIDI file for rendering."
                    );
                    return;
                }

                juce::AlertWindow::showMessageBoxAsync(
                    juce::MessageBoxIconType::InfoIcon,
                    "Exporting...",
                    "Rendering MIDI to WAV. This may take a moment..."
                );

                juce::MessageManager::callAsync([safeThis, destFile]()
                {
                    if (safeThis == nullptr)
                        return;

                    if (safeThis->audioEngine.renderToWavFile(destFile))
                    {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::MessageBoxIconType::InfoIcon,
                            "Export Complete",
                            "Successfully exported to:\n\n" + destFile.getFullPathName()
                        );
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

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Delete File")
            .withMessage("Are you sure you want to delete:\n\n" + fileName + "\n\nThis will move the file to Recycle Bin.")
            .withButton("Delete")
            .withButton("Cancel"),
        [safeThis, fileToDelete](int result)
        {
            if (safeThis == nullptr)
                return;

            if (result == 1)
            {
                if (fileToDelete.moveToTrash())
                {
                    DBG("RecentFilesPanel: Moved to trash: " << fileToDelete.getFullPathName());
                    safeThis->refresh();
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
        [chooser, srcFile, srcExt](const juce::FileChooser& fc)
        {
            auto destFile = fc.getResult();
            if (destFile != juce::File{})
            {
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
        files[selectedRow].file.revealToUser();
    }
    else if (outputDirectory.isDirectory())
    {
        outputDirectory.startAsProcess();
    }
}

void RecentFilesPanel::renameSelectedFile()
{
    if (selectedRow < 0 || selectedRow >= files.size())
        return;

    const auto info = files[selectedRow];

    auto* aw = new juce::AlertWindow("Rename File",
                                     "Enter new name:",
                                     juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("newName", info.file.getFileNameWithoutExtension(), "New name:");
    aw->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    aw->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, aw, info](int result)
        {
            if (result == 1 && safeThis != nullptr)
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
                        safeThis->refresh();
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

    juce::Array<juce::File> filesToDelete;
    for (const auto& info : files)
        filesToDelete.add(info.file);

    juce::Component::SafePointer<RecentFilesPanel> safeThis(this);
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle("Delete All Files")
            .withMessage("Are you sure you want to delete ALL " + juce::String(fileCount) + " visible files?\n\n"
                         "Files will be moved to the Recycle Bin.")
            .withButton("Delete All")
            .withButton("Cancel"),
        [safeThis, filesToDelete](int result)
        {
            if (safeThis == nullptr)
                return;

            if (result == 1)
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

                safeThis->refresh();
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
