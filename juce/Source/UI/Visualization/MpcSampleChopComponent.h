/*
  ==============================================================================

    MpcSampleChopComponent.h

    Akai MPC-style Sample Chop Editor & Live Sampling Studio:
    - Dockable inside MpcPadDeckComponent ([Pads | Chop]) OR popped out into a
      spacious FloatingToolWindow while keeping the 16 pads visible.
    - Interactive zoomable stereo waveform with draggable slice handles,
      pad badges (A01..A16), zero-crossing snap, manual double-click splits,
      and click-to-audition.
    - 4 Chop modes: Threshold (transient onset), Regions (4/8/16), BPM Grid +
      MPC Auto-Repitch, and Lazy Chop (live pad-tap slicing via MPC Studio Mk2,
      QWERTY, 10-Key Numpad, or mouse).
    - 3 Live Sampling capture workflows straight into the Chop Editor:
      1. App / System Audio (Windows WASAPI Process Loopback: YouTube in Chrome/Edge,
         Spotify, Apple Music, Tidal, VLC, or All System Audio excl. Apollo)
         with threshold auto-start + pre-roll + live peak meter.
      2. Master Resample (Free / 2 / 4 / 8 Bars locked to Project BPM).
      3. Direct YouTube / Audio URL Sample Grab (yt-dlp + ffmpeg).

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../../Audio/AudioEngine.h"
#include "../../Audio/MpcSampleChopper.h"
#include "../../Audio/MpcSampleCaptureEngine.h"
#include "../../Audio/WasapiLoopbackCapture.h"
#include "../../Project/ProjectState.h"
#include <functional>
#include <memory>
#include <vector>

class MpcSampleChopComponent : public juce::Component,
                               public juce::FileDragAndDropTarget,
                               private mmg::AudioEngine::VisualizationListener,
                               private juce::Timer
{
public:
    enum class ChopMode
    {
        Threshold = 0,
        Regions   = 1,
        BpmGrid   = 2,
        LazyChop  = 3
    };

    enum class CaptureTab
    {
        AppOrSystem = 0,
        MasterResample = 1,
        YouTubeUrl = 2
    };

    enum class ResampleSource
    {
        MicLineStereo = 0,
        MicCh1Mono = 1,
        MicCh2Mono = 2,
        MasterMix = 3,
        MasterPlusMic = 4
    };

    MpcSampleChopComponent(mmg::AudioEngine& engine, Project::ProjectState* state);
    ~MpcSampleChopComponent() override;

    //==========================================================================
    void setProjectState(Project::ProjectState* state);
    void setActiveAudioTrackIndex(int audioTrackIndex) { activeAudioTrackIndex = juce::jmax(0, audioTrackIndex); }
    void setPoppedOutState(bool poppedOut);
    bool isPoppedOut() const noexcept { return poppedOut; }

    /** Load an audio file from disk directly into the Chop Editor. */
    bool loadAudioFile(const juce::File& file);

    /** Load an already-decoded immutable shared sample buffer (e.g. from a pad or capture). */
    void loadSharedSample(std::shared_ptr<const mmg::MpcPadSampleData> sample,
                          double hintBpm = 0.0,
                          const juce::String& statusMsg = {},
                          bool autoSliceOnLoad = true);

    /** Load an already-decoded shared sample buffer together with precomputed chop slices
        (zero-copy handoff from AudioStemInspector / Stem Studio). */
    void loadSharedSampleWithSlices(std::shared_ptr<const mmg::MpcPadSampleData> sample,
                                    const std::vector<mmg::MpcChopSlice>& initialSlices,
                                    double hintBpm = 0.0,
                                    const juce::String& statusMsg = {});

    int getNumSlices() const noexcept { return static_cast<int>(slices.size()); }
    std::shared_ptr<const mmg::MpcPadSampleData> getLoadedSample() const noexcept { return loadedSample; }

    /** Delete/merge the currently selected slice (returns true if a slice was removed). */
    bool deleteSelectedSlice();

    /** Discard current sample from editor (and remove unsaved temp capture WAV if applicable). */
    void discardCurrentSample(bool deleteTempWavFile = true);

    /** Called by MpcPadDeckComponent / AudioEngine when a pad is tapped during Lazy Chop mode. */
    bool handleLazyChopPadTap(int padIndex);
    bool isLazyChopActive() const noexcept { return lazyChopSession.isActive(); }
    int getLazyChopAssignedCount() const noexcept { return lazyChopSession.getNumDroppedSlices(); }
    void stopLazyChop(bool keepSlices = true);

    /** Stop any active preview playback or live capture cleanly. */
    void stopAllActivity();

    /** Switch active capture source sub-tab (App/System, Mic/Resample, or YouTube URL). */
    void setCaptureTab(CaptureTab tab);
    CaptureTab getActiveCaptureTab() const noexcept { return activeCaptureTab; }

    /** Prefill the YouTube capture tab with URL, start, and duration (typed API for Studio Browser sync). */
    void prefillYouTubeSection(const juce::String& url,
                               double startSeconds,
                               double durationSeconds,
                               double videoDurationSeconds = 0.0);

    // Slice 18C test getters & helpers
    juce::String getYouTubeUrlText() const { return urlEditor.getText(); }
    juce::String getYouTubeStartText() const { return urlStartEditor.getText(); }
    juce::String getYouTubeEndText() const { return urlEndEditor.getText(); }
    double getYouTubeDurationSeconds() const;
    bool hasCleanYouTubeAndWaveBarLayoutForTest() const;
    void triggerYouTubeSyncButtonForTest();

    /** Headless test helper: apply current slices to pads (or create a new Sample Track). */
    bool triggerApplySlicesToPadsForTest(bool createNewSampleTrack = false)
    {
        return applySlicesToPads(createNewSampleTrack);
    }

    // Callbacks to parent MpcPadDeckComponent
    std::function<void(bool shouldPopOut)> onPopOutRequested;
    std::function<void()> onRequestBrowserSync;
    std::function<int(const juce::String& sampleName, bool createNewSampleTrack)> onPrepareTrackForApply;
    std::function<void(int padsAssigned,
                       const juce::String& sampleName,
                       bool createNewSampleTrack,
                       const juce::String& summary)> onChopsApplied;
    std::function<void(const juce::String& suggestedKitName)> onSaveKitRequested;
    std::function<void(bool lazyActive, int assignedCount)> onLazyChopStateChanged;
    std::function<void(const juce::String& status)> onStatusMessage;

    //==========================================================================
    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    void mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) override;

    //==========================================================================
    // FileDragAndDropTarget overrides
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    // AudioEngine::VisualizationListener (audio thread -> lock-free click-free Master & Mic/Line tap)
    void audioSamplesReady(const float* leftSamples, const float* rightSamples, int numSamples) override;
    void audioSamplesAndInputReady(const float* masterLeft,
                                   const float* masterRight,
                                   const juce::AudioBuffer<float>* hardwareInput,
                                   int inputStartSample,
                                   int numSamples) override;

    // Timer (30 Hz playhead, capture metering, auto-stop finalization)
    void timerCallback() override;

    //==========================================================================
    // Internal helpers
    void browseAndLoadAudioFile();
    void refreshAudioAppsList();
    void setChopMode(ChopMode mode);
    void syncYouTubeDurationComboToSpan(double durSec);
    void syncYouTubeEndFromStartAndDuration();
    void syncYouTubeDurationFromStartEnd();
    void autoExtractYouTubeTimestampIfStartZero();
    void runCurrentAutoChop();
    void startLazyChop();
    bool applySlicesToPads(bool createNewSampleTrack = false);
    juce::File resolveCurrentSongAudioFile() const;
    void openAudioFileBrowser();
    void auditionSlice(int sliceIndex);
    void auditionFullSample();
    void handleCaptureCompleted(mmg::MpcCaptureResult result);
    void splitAtPlayheadOrSelectedMidpoint();
    void resetToSingleWholeSlice();
    void startResampleOrMicCapture();
    void stopResampleTransportIfOwned();

    // Waveform geometry & rendering cache
    void rebuildWaveformCache();
    int64_t xToSample(int x) const;
    float sampleToX(int64_t sampleIndex) const;
    int findSliceAtSample(int64_t sampleIndex) const;
    struct BoundaryHit { int sliceIndex = -1; bool isStart = true; };
    BoundaryHit hitTestSliceBoundary(juce::Point<int> pt) const;
    void showWaveformContextMenu(juce::Point<int> screenPos, int64_t clickSample, int clickedSlice);

    void updateControlVisibilityAndStyles();
    void dismissTextEditorFocus();
    void emitStatus(const juce::String& text);
    double getProjectBpm() const;

    //==========================================================================
    mmg::AudioEngine& audioEngine;
    Project::ProjectState* projectState = nullptr;
    int activeAudioTrackIndex = 0;
    bool poppedOut = false;

    // Loaded chop source & slices
    std::shared_ptr<const mmg::MpcPadSampleData> loadedSample;
    std::vector<mmg::MpcChopSlice> slices;
    int selectedSliceIndex = -1;
    mmg::MpcLazyChopSession lazyChopSession;

    // Live capture engine (App/System WASAPI Loopback, Master Resample, YouTube URL)
    mmg::MpcSampleCaptureEngine captureEngine;
    std::vector<Audio::WasapiAudioAppInfo> detectedAudioApps;
    bool visualizationListenerAttached = false;
    std::atomic<bool> captureCompletionPending { false };
    std::mutex pendingResultMutex;
    mmg::MpcCaptureResult pendingCaptureResult;

    // Waveform zoom/scroll & cached min/max peaks
    double viewStartFrac = 0.0;
    double viewEndFrac = 1.0;
    std::vector<float> peakMinCache;
    std::vector<float> peakMaxCache;
    int cachedPeakWidth = 0;
    double cachedPeakStartFrac = -1.0;
    double cachedPeakEndFrac = -1.0;
    const mmg::MpcPadSampleData* cachedPeakSamplePtr = nullptr;

    // Interactive mouse drag state on waveform
    juce::Rectangle<int> waveformBounds;
    juce::Rectangle<int> captureStripBounds;
    juce::Rectangle<int> meterBounds;
    BoundaryHit draggedBoundary;
    BoundaryHit hoveredBoundary;
    bool draggingWaveformPan = false;
    int panAnchorX = 0;
    double panAnchorStartFrac = 0.0;
    bool isFileDragOver = false;

    // Top bar controls
    juce::TextButton loadFileButton { "Load Audio..." };
    juce::TextButton tabAppButton { "App / Sys" };
    juce::TextButton tabResampleButton { "Mic / Resample" };
    juce::TextButton tabUrlButton { "YouTube" };
    juce::TextButton popOutButton { "Pop Out" };

    // Capture strip: App / System Loopback
    juce::ComboBox appSourceCombo;
    juce::TextButton refreshAppsButton { "Scan" };
    juce::TextButton threshAutoToggle { "Auto" };
    juce::TextButton appRecordButton { "Sample" };

    // Capture strip: Mic / Line & Master Resample (click-free)
    juce::ComboBox resampleSourceCombo;
    juce::ComboBox resampleBarsCombo;
    juce::TextButton retakeButton { "Retake" };
    juce::TextButton resampleButton { "Rec Mic" };

    // Pre-allocated audio-thread scratch for Mic / Master+Mic routing (zero allocs)
    std::atomic<int> activeResampleSource { (int)ResampleSource::MicLineStereo };
    std::vector<float> resampleScratchL;
    std::vector<float> resampleScratchR;
    bool startedTransportForResample = false;
    juce::File lastCapturedWavFile;
    bool lastCaptureSavedOrApplied = false;

    // Capture strip: YouTube / Audio URL
    juce::TextEditor urlEditor;
    juce::Label urlStartLabel;
    juce::TextEditor urlStartEditor;
    juce::Label urlEndLabel;
    juce::TextEditor urlEndEditor;
    juce::ComboBox urlDurationCombo;
    juce::TextButton urlSyncFromBrowserButton { "Sync" };
    juce::TextButton urlGrabButton { "Grab" };
    bool syncingYouTubeRangeControls = false;
    double activeYouTubeDurationSec = 30.0;
    double lastKnownVideoDurationSec = 0.0;

    // Waveform toolbar controls
    juce::TextButton playPreviewButton { "Play" };
    juce::TextButton splitSliceButton { "+ Split" };
    juce::TextButton deleteSliceButton { "Del Slice" };
    juce::TextButton clearSlicesButton { "1 Whole" };
    juce::TextButton discardSampleButton { "Discard" };
    juce::TextButton zoomInButton { "+" };
    juce::TextButton zoomOutButton { "-" };
    juce::TextButton zoomFitButton { "Fit" };
    juce::TextButton zeroSnapToggle { "No-Click" };

    // Chop mode controls
    juce::ComboBox chopModeCombo;
    juce::Slider thresholdSensSlider;
    juce::ComboBox minSliceMsCombo;
    juce::ComboBox regionCountCombo;
    juce::Slider sampleBpmSlider;
    juce::ComboBox beatsPerSliceCombo;
    juce::TextButton autoRepitchToggle { "Repitch" };
    juce::TextButton sliceNowButton { "Auto-Chop" };

    // Lazy chop controls
    juce::TextButton lazyStartButton { "Start Lazy" };
    juce::TextButton lazyTapButton { "Tap Slice" };
    juce::TextButton lazyUndoButton { "Undo" };

    // Apply row controls
    juce::ComboBox applyChokeCombo;
    juce::TextButton applyPlayModeButton { "Hold" };
    juce::TextButton applyToPadsButton { "Apply" };
    juce::TextButton applyToNewTrackButton { "+ Sample Trk" };
    juce::TextButton saveKitButton { "Save Kit" };

    CaptureTab activeCaptureTab = CaptureTab::AppOrSystem;
    ChopMode activeChopMode = ChopMode::Threshold;
    bool zeroSnapEnabled = true;
    bool autoRepitchEnabled = false;
    bool thresholdAutoStartEnabled = true;
    bool wasPlayingPreview = false;
    bool wasCaptureBusy = false;
    mmg::MpcPadPlayMode applyPlayMode = mmg::MpcPadPlayMode::NoteOn;

    std::unique_ptr<juce::FileChooser> activeFileChooser;
    juce::String statusText { "Load WAV, record YouTube/Spotify via App Loopback, grab URL, or Resample Master" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MpcSampleChopComponent)
};
