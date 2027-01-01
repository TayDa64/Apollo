/*
  ==============================================================================

    GrandInstrumentDesignerComponent.h

    Apollo Grand Instrument Designer — Dedicated JUCE floating studio workbench
    for authoring, layering, auditioning, and saving timbre-accurate custom
    .apollo_inst (apollo_instrument_v1) hybrid instruments with zero paid packs:
      - Up to 4 hybrid layers (Apollo 5 DSP engines + bundled FluidR3_GM SF2)
      - Key-range splits, velocity windows & smooth raised-cosine crossfades
      - Articulation & Expression Deck: Legato/Portamento, Expressive Vibrato,
        Key-Release Noise (Damper/Fret/KeyClick/Pad/BowAir), Round-Robin depth
      - 3-Band Stereo Modal/Formant Acoustic Body Resonator + Live Oscilloscope
      - A/B Compare, Live Audition (Note / Chord / Round-Robin Burst), and
        1-Click Save to ~/.apollo/instruments/*.apollo_inst + InstrumentCatalog

    Pure ASCII C++17 (MSVC-safe).

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../Audio/HybridInstrument.h"

#include <array>
#include <functional>
#include <vector>

namespace UI
{

class GrandInstrumentDesignerComponent : public juce::Component,
                                         private juce::Timer
{
public:
    static constexpr int kDefaultWidth  = 860;
    static constexpr int kDefaultHeight = 640;

    GrandInstrumentDesignerComponent();
    ~GrandInstrumentDesignerComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    //==========================================================================
    // Binding & Patch State
    //==========================================================================
    void bindToTrack(int trackIndex,
                     const juce::String& trackName,
                     const mmg::HybridInstrumentPatch& initialPatch);

    void setPatch(const mmg::HybridInstrumentPatch& patch, bool updateBaselineA = false);
    const mmg::HybridInstrumentPatch& getPatch() const noexcept { return currentPatch; }
    int getBoundTrackIndex() const noexcept { return boundTrackIndex; }
    int getSelectedLayerIndex() const noexcept { return selectedLayerIndex; }
    bool isCompareModeB() const noexcept { return compareModeB; }

    void setStatusText(const juce::String& message, bool isError = false);
    juce::String getStatusText() const { return statusLabel.getText(); }

    void setScopeSampleProvider(std::function<bool(float*, int)> provider);
    void refreshTemplateList(const juce::File& userDir = mmg::HybridInstrumentPatch::getDefaultInstrumentsDir());

    // Headless layout & interaction verification helpers
    bool hasZeroOverlappingChildren() const noexcept;
    void selectLayerForTest(int layerIdx);
    void addLayerForTest();
    void removeSelectedLayerForTest();
    void toggleCompareForTest();
    void triggerSaveForTest();

    //==========================================================================
    // Callbacks
    //==========================================================================
    std::function<void(const mmg::HybridInstrumentPatch& patch)> onPatchLiveChanged;
    std::function<void(const mmg::HybridInstrumentPatch& patch)> onPatchCommitted;
    std::function<bool(const mmg::HybridInstrumentPatch& patch, juce::String& outMessage)> onSaveToCatalogRequested;
    std::function<void(int midiNote, bool chordMode, bool roundRobinBurst)> onAuditionRequested;
    std::function<void()> onAuditionStopped;

private:
    void timerCallback() override;

    void syncControlsFromPatch();
    void syncLayerEditorFromPatch();
    void syncArticulationFromPatch();
    void syncBodyResonatorFromPatch();
    void emitLiveChange();
    void emitCommittedChange();
    void setupRotarySlider(juce::Slider& slider, juce::Label& label,
                           const juce::String& caption,
                           double minVal, double maxVal, double step,
                           const juce::String& suffix,
                           std::function<void(float)> onValueChanged);
    void populateSourcePresetCombo(mmg::HybridSourceKind kind);

    int boundTrackIndex = 0;
    juce::String boundTrackName = "Track 1";

    mmg::HybridInstrumentPatch currentPatch;
    mmg::HybridInstrumentPatch baselinePatchA;
    mmg::HybridInstrumentPatch compareStashB;
    bool compareModeB = false;
    bool updatingUi = false;
    int selectedLayerIndex = 0;

    std::vector<mmg::HybridInstrumentPatch> templateCatalog;

    // Scope visualization state
    std::function<bool(float*, int)> scopeProvider;
    std::array<float, 256> scopeSamples {};
    bool scopeActive = false;
    juce::Rectangle<int> scopeRect;
    juce::Rectangle<int> layerPanelRect;
    juce::Rectangle<int> artPanelRect;
    juce::Rectangle<int> bodyPanelRect;

    // Top bar controls
    juce::Label titleLabel;
    juce::ComboBox templateCombo;
    juce::TextEditor nameEditor;
    juce::ComboBox familyCombo;
    juce::TextButton compareBtn   { "A/B" };
    juce::TextButton auditionNoteBtn { "Play C4" };
    juce::TextButton auditionChordBtn { "Chord" };
    juce::TextButton auditionRrBtn { "RR x4" };
    juce::TextButton saveCatalogBtn { "Save .apollo_inst" };

    // Layer tabs & controls
    std::array<juce::TextButton, 4> layerTabButtons;
    juce::TextButton addLayerBtn    { "+ Layer" };
    juce::TextButton removeLayerBtn { "- Layer" };
    juce::ToggleButton layerEnabledToggle { "Active" };
    juce::ToggleButton layerSoloToggle    { "Solo" };
    juce::ComboBox sourceKindCombo;
    juce::ComboBox sourcePresetCombo;

    juce::Slider layerLevelSlider, layerPanSlider, layerTransposeSlider, layerDetuneSlider;
    juce::Label  layerLevelLabel,  layerPanLabel,  layerTransposeLabel,  layerDetuneLabel;

    juce::Slider layerLowNoteSlider, layerHighNoteSlider, layerLowVelSlider, layerHighVelSlider, layerVelXfadeSlider;
    juce::Label  layerLowNoteLabel,  layerHighNoteLabel,  layerLowVelLabel,  layerHighVelLabel,  layerVelXfadeLabel;

    juce::Slider layerCutoffSlider, layerResoSlider;
    juce::Label  layerCutoffLabel,  layerResoLabel;

    // Articulation & Expression Deck
    juce::ComboBox legatoModeCombo;
    juce::ToggleButton retriggerLegatoToggle { "Retrigger" };
    juce::Slider portamentoSlider, vibRateSlider, vibDepthSlider, vibDelaySlider, vibModWheelSlider;
    juce::Label  portamentoLabel,  vibRateLabel,  vibDepthLabel,  vibDelayLabel,  vibModWheelLabel;

    juce::ComboBox releaseNoiseCombo;
    juce::Slider releaseLevelSlider, releaseToneSlider;
    juce::Label  releaseLevelLabel,  releaseToneLabel;

    juce::Slider rrDepthSlider, rrPitchSlider, rrBrightSlider, rrLevelSlider;
    juce::Label  rrDepthLabel,  rrPitchLabel,  rrBrightLabel,  rrLevelLabel;

    // Body Resonator & Master
    juce::ComboBox bodyPresetCombo;
    juce::Slider bodyMixSlider, masterGainSlider;
    juce::Label  bodyMixLabel,  masterGainLabel;
    juce::Slider band1HzSlider, band1DbSlider, band2HzSlider, band2DbSlider, band3HzSlider, band3DbSlider;
    juce::Label  band1HzLabel,  band1DbLabel,  band2HzLabel,  band2DbLabel,  band3HzLabel,  band3DbLabel;

    // Footer status
    juce::Label statusLabel;
    bool statusIsError = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GrandInstrumentDesignerComponent)
};

} // namespace UI
