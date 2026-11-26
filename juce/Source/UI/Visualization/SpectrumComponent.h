/*
  ==============================================================================

    SpectrumComponent.h

    Tonal Balance Control 3-inspired Spectrum & Mixing Analysis Suite for Apollo.

    Key Technical Features:
    - Spectral Balance vs Curated Genre Target Curves (Fine 31-band 1/3-oct,
      Broad 4-band TBC view, and Classic 64-band FFT mode)
    - Target Blender (morph smoothly between Target A and Target B, 0..100%)
    - Built-in 6-Band Parametric + Dynamic EQ with direct interactive canvas
      nodes, live dynamic excursion curve, Band Inspector, and Auto-Match
    - Enhanced Real-Time Metering Dock:
      * Vocal Balance (Mid-band vocal formant DSP + direct vocal stem RMS)
      * Dynamics Meter (Full-band & Low-End Crest Factor, Punch vs Density)
      * Stereo Width (4-band spectral M/S width map + Phase Correlation)
    - Reference Workflow:
      * Capture custom target curves from live Apollo project
      * Import & profile offline audio reference files (WAV/MP3/FLAC/AIFF/OGG)
      * Profile external system audio (Spotify, YouTube, browser) via native
        Windows WASAPI Loopback
      * Pop-out standalone floating window support

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include "GenreTheme.h"
#include "../../Audio/TonalBalanceAnalyzer.h"
#include "../../Audio/Processors/TonalBalanceEQProcessor.h"
#include "../../Audio/WasapiLoopbackCapture.h"
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

class SpectrumComponent : public juce::Component,
                          private juce::Timer
{
public:
    //==========================================================================
    // Legacy compatibility enums (preserved for existing callers)
    enum class DisplayMode
    {
        Bars,
        Line,
        Filled,
        Glow
    };

    enum class FrequencyScale
    {
        Linear,
        Logarithmic
    };

    // TBC3-inspired primary view modes
    enum class BalanceViewMode
    {
        Fine = 0,     // 31-band 1/3-octave spline vs target corridor
        Broad = 1,    // 4-band TBC broad zones (Low / Low-Mid / High-Mid / High)
        Classic = 2   // Classic 64-band glowing FFT bars + target & EQ overlay
    };

    enum class InputSource
    {
        ApolloMix = 0,
        ExternalSystemAudio = 1
    };

    //==========================================================================
    SpectrumComponent();
    ~SpectrumComponent() override;

    //==========================================================================
    // Audio input (called from audio thread)
    void pushSamples(const float* samples, int numSamples);
    void pushSamples(const float* leftSamples, const float* rightSamples, int numSamples);
    void clear();

    void setSampleRate(double sampleRate);
    void setDirectVocalTrackRms(float rmsLinear);

    //==========================================================================
    // Engine & workspace bindings
    void setEQProcessor(Audio::TonalBalanceEQProcessor* eqProcessor);
    void setCustomCurvesDirectory(const juce::File& directory);
    void setGenreHint(const juce::String& genreName);

    void setPopOutCallback(std::function<void()> callback) { popOutCallback = std::move(callback); }
    void setPoppedOutState(bool isPoppedOut);

    // Legacy setters preserved for compatibility
    void setDisplayMode(DisplayMode mode);
    DisplayMode getDisplayMode() const { return legacyDisplayMode; }
    void setFrequencyScale(FrequencyScale scale);
    FrequencyScale getFrequencyScale() const { return frequencyScale; }
    void setTheme(const GenreTheme& theme);
    void setPeakHoldEnabled(bool enabled);
    bool isPeakHoldEnabled() const { return peakHoldEnabled; }

    //==========================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
    //==========================================================================
    void timerCallback() override;

    // Target curve management
    void reloadTargetCurves(const juce::String& selectCurveIdA = {},
                            const juce::String& selectCurveIdB = {});
    void rebuildActiveBlendedTarget();
    void setBalanceViewMode(BalanceViewMode mode);
    void setInputSource(InputSource source);
    void toggleLiveCapture();
    void importReferenceAudioFile();
    void applyAutoMatchEQ();

    // EQ inspector sync
    void selectEQBand(int bandIndex);
    void syncInspectorFromSelectedBand();
    void updateEQHeaderButtons();

    // Coordinate mapping for Spectrum + EQ canvas (20 Hz .. 20 kHz, -15 dB .. +15 dB)
    float freqToCanvasX(float freqHz) const;
    float canvasXToFreq(float x) const;
    float relativeDbToCanvasY(float db) const;
    float canvasYToRelativeDb(float y) const;
    int hitTestEQNode(juce::Point<float> pt) const;
    static juce::Colour getBandColour(int bandIndex);

    // Rendering helpers
    void drawCanvasBackground(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawFineTargetAndSpectrum(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawBroadTargetAndSpectrum(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawClassicSpectrum(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawEQOverlay(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawHoverReadout(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawMeteringDock(juce::Graphics& g, const juce::Rectangle<float>& area) const;
    void drawVocalBalanceCard(juce::Graphics& g, const juce::Rectangle<float>& card) const;
    void drawDynamicsCard(juce::Graphics& g, const juce::Rectangle<float>& card) const;
    void drawStereoWidthCard(juce::Graphics& g, const juce::Rectangle<float>& card) const;
    void drawInspectorBackground(juce::Graphics& g, const juce::Rectangle<float>& area) const;

    //==========================================================================
    // Core DSP & Capture
    Audio::TonalBalanceAnalyzer analyzer;
    Audio::TonalBalanceEQProcessor* eqProcessor = nullptr;
    Audio::WasapiLoopbackCapture loopbackCapture;
    std::atomic<double> apolloSampleRate { 44100.0 };
    std::atomic<int> inputSourceAtomic { static_cast<int>(InputSource::ApolloMix) };

    // Target Curves & Blender state
    juce::File customCurvesDir;
    std::vector<Audio::TonalTargetCurve> allCurves;
    int targetAIndex = 0;
    int targetBIndex = 1;
    float targetBlendMix = 0.0f;
    bool userPinnedTargetA = false;
    Audio::TonalTargetCurve activeTargetCurve;

    // Visual state
    BalanceViewMode viewMode = BalanceViewMode::Fine;
    DisplayMode legacyDisplayMode = DisplayMode::Glow;
    FrequencyScale frequencyScale = FrequencyScale::Logarithmic;
    GenreTheme theme = GenreTheme::defaultTheme();
    bool peakHoldEnabled = true;
    bool poppedOut = false;
    std::function<void()> popOutCallback;

    // Layout rects
    juce::Rectangle<int> canvasBounds;
    juce::Rectangle<int> inspectorBounds;
    juce::Rectangle<int> meterDockBounds;

    // Interactive EQ canvas state
    int selectedBandIndex = 0;
    int draggingBandIndex = -1;
    int hoveredBandIndex = -1;
    bool mouseInCanvas = false;
    juce::Point<float> lastMousePos;
    bool syncingInspector = false;

    // Async reference import state
    std::unique_ptr<juce::FileChooser> importFileChooser;
    juce::ThreadPool referenceImportPool { 1 };
    juce::String transientStatusText;
    int transientStatusFrames = 0;

    //==========================================================================
    // Top Toolbar Row 1 Controls (View + Target Blender + Averaging + Pop Out)
    juce::TextButton fineViewBtn { "Fine" };
    juce::TextButton broadViewBtn { "Broad" };
    juce::TextButton classicViewBtn { "Classic" };

    juce::ComboBox targetACombo;
    juce::Slider targetBlendSlider;
    juce::Label blendPercentLabel;
    juce::ComboBox targetBCombo;

    juce::ComboBox averagingCombo;
    juce::TextButton resetAvgBtn { "Rst" };
    juce::TextButton popOutBtn { "Pop Out" };

    // Top Toolbar Row 2 Controls (Source + Reference Workflow + EQ Master)
    juce::TextButton sourceApolloBtn { "Apollo Mix" };
    juce::TextButton sourceExternalBtn { "External Audio" };
    juce::Label sourceStatusLabel;

    juce::TextButton captureRefBtn { "Capture Curve" };
    juce::TextButton importRefBtn { "Import Ref..." };

    juce::TextButton eqEnableBtn { "EQ On" };
    juce::TextButton autoMatchBtn { "Auto-Match" };
    juce::TextButton resetEqBtn { "Reset EQ" };

    // Bottom EQ Band Inspector Strip Controls
    std::array<juce::TextButton, Audio::TonalBalanceEQProcessor::numBands> bandSelectBtns;
    juce::ToggleButton bandEnabledToggle { "On" };
    juce::ComboBox bandTypeCombo;
    juce::Label bandFreqLabel { {}, "Freq" };
    juce::Slider bandFreqSlider;
    juce::Label bandGainLabel { {}, "Gain" };
    juce::Slider bandGainSlider;
    juce::Label bandQLabel { {}, "Q" };
    juce::Slider bandQSlider;
    juce::TextButton bandDynToggle { "Dyn" };
    juce::Label bandThreshLabel { {}, "Thr" };
    juce::Slider bandThreshSlider;
    juce::Label bandRangeLabel { {}, "Rng" };
    juce::Slider bandRangeSlider;
    juce::Label bandDynReadoutLabel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpectrumComponent)
};
