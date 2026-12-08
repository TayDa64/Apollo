/*
  ==============================================================================

    RecentFilesPanel.h

    Multi-Colored Studio Workspace Folder Browser with recursive audio,
    project, stem, take, export, and import discovery plus non-destructive
    audio-to-track import callbacks.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../Application/AppState.h"
#include "../Audio/AudioEngine.h"
#include <array>
#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>

//==============================================================================
/**
    Studio Workspace File Browser showing projects, exports, generated songs,
    stems/takes, and imported audio/vocals from the output workspace.
*/
class RecentFilesPanel : public juce::Component,
                         public juce::Timer,
                         public juce::FileBrowserListener
{
public:
    //==============================================================================
    enum class WorkspaceFolder
    {
        All = 0,
        Projects,
        Exports,
        Generated,
        Stems,
        Imports
    };

    static constexpr int kNumWorkspaceFolders = 6;

    //==============================================================================
    struct FileInfo
    {
        juce::File file;
        juce::String displayName;       // Formatted name (genre, bpm, key or stem title)
        juce::String dateString;        // "Just now", "Yesterday", "Dec 9, 2025"
        juce::String sizeString;        // "12 KB"
        juce::String relativeSubfolder; // Subfolder relative to outputRoot (e.g. "exports")
        juce::Time lastModified;
        WorkspaceFolder folder = WorkspaceFolder::Generated;

        // Optional rich metadata (best-effort from project_metadata.json or .mmg XML)
        juce::String promptSnippet;
        juce::String generatedAtIso;
        juce::int64 seed = 0;
        double genreMatchScore = -1.0;
        bool drumsPresent = false;
        bool hasAnalysis = false;
        bool isProject = false;
        bool isMidi = false;
        bool isAudio = false;

        // Parsed from filename or metadata
        juce::String genre;
        int bpm = 0;
        juce::String key;
    };

    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void fileSelected(const juce::File& file) = 0;

        // Optional: request analysis of an audio file via OSC
        virtual void analyzeFileRequested(const juce::File& file) { juce::ignoreUnused(file); }

        // Optional: non-destructive import of an audio file onto a new Audio Track
        virtual void importAudioToTrackRequested(const juce::File& audioFile,
                                                 bool atPlayhead,
                                                 bool copyToImports)
        {
            juce::ignoreUnused(audioFile, atPlayhead, copyToImports);
        }

        // Optional: explicit audition of an audio file as Master Reference WAV
        virtual void loadAudioAsMasterReferenceRequested(const juce::File& audioFile)
        {
            juce::ignoreUnused(audioFile);
        }

        // Optional: chop an audio file into 16 MPC pads (or open in MPC Sample Chop Editor)
        virtual void chopAudioFileToPadsRequested(const juce::File& audioFile,
                                                  int chopModeId,
                                                  bool openChopEditor)
        {
            juce::ignoreUnused(audioFile, chopModeId, openChopEditor);
        }
    };

    //==============================================================================
    static WorkspaceFolder classifyFile(const juce::File& file, const juce::File& outputRoot);
    static juce::Colour getFolderColour(WorkspaceFolder folder);
    static juce::String getFolderName(WorkspaceFolder folder);
    static juce::String getFolderPillLabel(WorkspaceFolder folder);
    static bool isAudioFile(const juce::File& file);

    //==============================================================================
    RecentFilesPanel(AppState& state, mmg::AudioEngine& engine);
    ~RecentFilesPanel() override;

    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    //==============================================================================
    /** Set the root workspace directory to scan recursively for studio files. */
    void setOutputDirectory(const juce::File& directory);

    /** Manually refresh the file list. */
    void refresh();

    /** Get the number of currently visible files (backward-compatible alias). */
    int getFileCount() const { return files.size(); }

    //==============================================================================
    // Folder filtering, search, and deterministic test helpers
    void setActiveFolder(WorkspaceFolder folder);
    WorkspaceFolder getActiveFolder() const noexcept { return activeFolder; }
    int getFolderFileCount(WorkspaceFolder folder) const;
    void setSearchQuery(const juce::String& query);
    int getVisibleFileCount() const { return files.size(); }
    int getTotalFileCount() const { return allFiles.size(); }
    void scanDirectorySynchronouslyForTest();
    void triggerImportSelectedToTrackForTest(bool atPlayhead = false, bool copyToImports = false);
    void selectRowForTest(int row);
    juce::File getVisibleFileAt(int row) const;
    WorkspaceFolder getVisibleFileFolderAt(int row) const;
    bool isAddToTrackButtonEnabled() const { return addToTrackButton.isEnabled(); }
    bool isChopToPadsButtonEnabled() const noexcept { return chopToPadsButton.isEnabled(); }
    bool triggerChopSelectedToPadsForTest(int chopModeId = 0, bool openChopEditor = false);

    //==============================================================================
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    //==============================================================================
    // Timer callback for auto-refresh
    void timerCallback() override;

    // FileBrowserListener (not currently used but available)
    void selectionChanged() override {}
    void fileClicked(const juce::File&, const juce::MouseEvent&) override {}
    void fileDoubleClicked(const juce::File&) override {}
    void browserRootChanged(const juce::File&) override {}

private:
    //==============================================================================
    class FolderButton : public juce::Button
    {
    public:
        FolderButton(WorkspaceFolder folderType,
                     const juce::String& fullTitle,
                     const juce::String& compactTitle,
                     juce::Colour accentColour);

        void setCount(int newCount);
        void setActive(bool shouldBeActive);
        void setCompactMode(bool compact);
        WorkspaceFolder getFolder() const noexcept { return folder; }

        void paintButton(juce::Graphics& g,
                         bool shouldDrawButtonAsHighlighted,
                         bool shouldDrawButtonAsDown) override;

    private:
        WorkspaceFolder folder;
        juce::String fullLabel;
        juce::String compactLabel;
        juce::Colour accent;
        int fileCount = 0;
        bool active = false;
        bool compactMode = false;
    };

    //==============================================================================
    class FileListBox : public juce::ListBox,
                        public juce::ListBoxModel
    {
    public:
        explicit FileListBox(RecentFilesPanel& owner);

        // ListBoxModel
        int getNumRows() override;
        void paintListBoxItem(int rowNumber, juce::Graphics& g,
                              int width, int height, bool rowIsSelected) override;
        void listBoxItemClicked(int row, const juce::MouseEvent& e) override;
        void listBoxItemDoubleClicked(int row, const juce::MouseEvent& e) override;
        void selectedRowsChanged(int lastRowSelected) override;
        juce::String getTooltipForRow(int row) override;

    private:
        RecentFilesPanel& owner;
    };

    //==============================================================================
    AppState& appState;
    mmg::AudioEngine& audioEngine;
    juce::ListenerList<Listener> listeners;

    //==============================================================================
    // UI Components
    juce::Label titleLabel { {}, "Studio Files" };
    juce::TextEditor searchEditor;
    juce::TextButton importAudioButton { "+ Import" };
    juce::TextButton addToTrackButton { "+ Track" };
    juce::TextButton chopToPadsButton { "16 Pads" };
    juce::TextButton refreshButton { "Sync" };
    juce::TextButton openFolderButton { "Open" };
    juce::TextButton deleteButton { "Del" };
    std::array<std::unique_ptr<FolderButton>, kNumWorkspaceFolders> folderButtons;
    std::unique_ptr<FileListBox> fileList;
    juce::Label emptyLabel { {}, "No files found.\nGenerate some music or import audio!" };

    // Layout metrics updated in resized() for clean divider rendering in paint()
    int headerDividerY = 44;
    int railDividerX = -1;

    //==============================================================================
    // State
    juce::File outputDirectory;
    juce::Array<FileInfo> allFiles;
    juce::Array<FileInfo> files;
    std::array<int, kNumWorkspaceFolders> folderCounts {};
    WorkspaceFolder activeFolder = WorkspaceFolder::All;
    juce::String searchQuery;
    juce::Time lastScanTime;
    int selectedRow = -1;
    int lastFileCount = 0;
    bool isLoadingFile = false;

    // Background scan infrastructure (keeps disk/JSON I/O completely off the UI thread)
    struct CachedMetadataEntry
    {
        juce::String promptSnippet;
        juce::String generatedAtIso;
        juce::int64 seed = 0;
        juce::String genre;
        int bpm = 0;
        juce::String key;
    };

    struct CachedFileRecord
    {
        juce::int64 fileModTimeMs = 0;
        juce::int64 fileSize = 0;
        uint64_t metadataVersion = 0;
        juce::int64 reportModTimeMs = 0;
        juce::int64 reportSize = -1;
        FileInfo info;
    };

    struct ScanCache
    {
        juce::CriticalSection lock;
        juce::String rootDirectoryPath;
        juce::String metadataPath;
        juce::int64 metadataModTimeMs = 0;
        juce::int64 metadataSize = -1;
        uint64_t metadataVersion = 0;
        std::unordered_map<std::string, CachedMetadataEntry> metadataByMidiLower;
        std::unordered_map<std::string, CachedFileRecord> fileCache;
        juce::String lastDirectorySignature;
    };

    struct ScanResult
    {
        juce::Array<FileInfo> scannedFiles;
        int totalFoundCount = 0;
        bool shouldDeliver = true;
    };

    std::shared_ptr<ScanCache> scanCache { std::make_shared<ScanCache>() };
    std::atomic<uint64_t> scanGeneration { 0 };
    std::atomic<bool> scanInFlight { false };
    juce::ThreadPool scanPool { 1 };

    //==============================================================================
    static int folderToIndex(WorkspaceFolder folder) noexcept;
    static ScanResult performDirectoryScan(const juce::File& dir, ScanCache& cache, bool forceReload);
    void scanDirectory(bool forceReload = true);
    static void ensureMetadataIndexLoaded(ScanCache& cache, const juce::File& directory);
    static FileInfo buildFileInfo(const juce::File& file,
                                  const juce::File& outputRoot,
                                  const juce::Time& lastModified,
                                  juce::int64 fileSize,
                                  const ScanCache& cache,
                                  const juce::Time& now);
    static juce::String formatRelativeDate(const juce::Time& time, const juce::Time& now);
    static juce::String formatFileSize(juce::int64 bytes);
    void applyScanResults(juce::Array<FileInfo> scannedFiles, int totalFoundCount);
    void rebuildFilteredFiles();
    void updateFolderButtonStates();
    void updateActionButtonStates();
    void updateEmptyStateMessage();
    void handleRowDoubleClicked(int row);
    void showExportDoubleClickMenu(int row);
    void loadSelectedFile();
    void browseAndImportExternalAudio();
    void importSelectedAudioToTrack(bool atPlayhead, bool copyToImports);
    void chopSelectedAudioToPads(int chopModeId, bool openChopEditor);
    void auditionSelectedAsMasterReference();

    // File management operations
    void showContextMenu(int row);
    void deleteSelectedFile();
    void exportSelectedFile();
    void exportToWav();
    void revealInExplorer();
    void renameSelectedFile();
    void deleteAllFiles();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RecentFilesPanel)
};
