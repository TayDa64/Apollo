/*
  ==============================================================================

    FXChainPanel.h
    
    Pro DAW FX Chain Rack with:
    - Left Bus/Track selector sidebar (Master, Drums, Bass, Melodic + synced Arrange Tracks)
    - Focused horizontal drag-and-drop FX rack with vector icons, bypass & delete
    - Pro rotary knob inspector + interactive live DSP curve visualizer (EQ, Comp, Sat, etc.)
    - Per-track FX persistence via ProjectState and Dock / Pop-Out toggle

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <map>
#include <memory>
#include <vector>

// Forward declaration
namespace Project { class ProjectState; }

//==============================================================================
/**
    FX unit definition representing a single effect in the chain.
*/
struct FXUnit
{
    juce::String id;          // Unique ID
    juce::String type;        // Effect type: "eq", "compressor", "reverb", "delay", "saturation", etc.
    juce::String displayName;
    bool enabled = true;
    
    std::map<juce::String, float> parameters;
    
    /** Parse from JSON */
    static FXUnit fromJSON(const juce::var& json)
    {
        FXUnit fx;
        fx.id = json.getProperty("id", "").toString();
        if (fx.id.isEmpty())
            fx.id = juce::Uuid().toString();
        fx.type = json.getProperty("type", "").toString().toLowerCase();
        fx.displayName = json.getProperty("display_name", fx.type).toString();
        fx.enabled = json.getProperty("enabled", true);
        
        if (auto* paramsObj = json.getProperty("parameters", juce::var()).getDynamicObject())
        {
            for (const auto& prop : paramsObj->getProperties())
                fx.parameters[prop.name.toString()] = static_cast<float>(prop.value);
        }
        
        return fx;
    }
    
    /** Convert to JSON */
    juce::var toJSON() const
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("id", id);
        obj->setProperty("type", type);
        obj->setProperty("display_name", displayName);
        obj->setProperty("enabled", enabled);
        
        auto* paramsObj = new juce::DynamicObject();
        for (const auto& [key, value] : parameters)
            paramsObj->setProperty(juce::Identifier(key), value);
        
        obj->setProperty("parameters", juce::var(paramsObj));
        return juce::var(obj);
    }
};

/** Canonical FX chain container alias shared with TrackDeviceStrip. */
using FXChainData = juce::Array<FXUnit>;

//==============================================================================
/**
    FX chain preset for a specific bus (master, drums, bass, melodic).
*/
struct FXChainPreset
{
    juce::String name;
    juce::String bus;
    juce::Array<FXUnit> chain;
    
    static FXChainPreset fromJSON(const juce::var& json)
    {
        FXChainPreset preset;
        preset.name = json.getProperty("name", "").toString();
        preset.bus = json.getProperty("bus", "master").toString();
        
        if (auto* chainArray = json.getProperty("chain", juce::var()).getArray())
        {
            for (const auto& fxVar : *chainArray)
                preset.chain.add(FXUnit::fromJSON(fxVar));
        }
        
        return preset;
    }
};

//==============================================================================
/**
    Visual card for a single FX unit in the focused horizontal rack.
    Supports drag-and-drop reordering, bypass LED toggle, delete (x), and context menu.
*/
class FXUnitComponent : public juce::Component,
                         public juce::DragAndDropTarget
{
public:
    FXUnitComponent(const FXUnit& unit);
    
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    
    // DragAndDropTarget implementation
    bool isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDragEnter(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDragExit(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDropped(const juce::DragAndDropTarget::SourceDetails& details) override;
    
    const FXUnit& getFXUnit() const { return fxUnit; }
    void setFXUnit(const FXUnit& unit);
    void setParameter(const juce::String& paramName, float value);
    
    void setSelected(bool selected);
    bool isSelected() const { return selected; }
    
    void setEnabled(bool enabled);
    bool isEnabled() const { return fxUnit.enabled; }
    
    void setDragHover(bool hover, bool isLeft);
    bool isDragHovering() const { return dragHover; }
    
    /** Listener for FX unit events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void fxUnitClicked(FXUnitComponent* unit) = 0;
        virtual void fxUnitToggled(FXUnitComponent* unit, bool enabled) = 0;
        virtual void fxUnitDragStarted(FXUnitComponent* unit) = 0;
        virtual void fxUnitDropped(FXUnitComponent* source, FXUnitComponent* target, bool dropLeft) = 0;
        virtual void fxUnitRemoveRequested(FXUnitComponent* unit) { juce::ignoreUnused(unit); }
        virtual void fxUnitDuplicateRequested(FXUnitComponent* unit) { juce::ignoreUnused(unit); }
        virtual void fxUnitRoutingChanged(FXUnitComponent* unit, int routingMode) { juce::ignoreUnused(unit, routingMode); }
    };
    
    void setListener(Listener* l) { listener = l; }
    int getRoutingMode() const noexcept;
    void setRoutingMode(int mode, bool notify = false);
    
private:
    juce::Colour getTypeColor() const;
    juce::String getTypeIcon() const;
    void updateRoutingButtonAppearance();
    
    FXUnit fxUnit;
    bool selected = false;
    bool dragHover = false;
    bool dragHoverLeft = false;
    Listener* listener = nullptr;
    
    juce::TextButton routingButton { "ST" };
    juce::TextButton bypassButton { "ON" };
    juce::TextButton removeButton { "x" };
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FXUnitComponent)
};

//==============================================================================
/**
    Focused horizontal FX chain strip supporting drag-and-drop reordering,
    horizontal scrolling, and adding/removing/duplicating effects.
*/
class FXChainStrip : public juce::Component,
                      public FXUnitComponent::Listener,
                      public juce::DragAndDropContainer,
                      public juce::DragAndDropTarget
{
public:
    FXChainStrip();
    ~FXChainStrip() override;
    
    void paint(juce::Graphics& g) override;
    void resized() override;
    
    // DragAndDropTarget implementation for dropping at the end of chain
    bool isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDragEnter(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDragMove(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDragExit(const juce::DragAndDropTarget::SourceDetails& details) override;
    void itemDropped(const juce::DragAndDropTarget::SourceDetails& details) override;
    
    void setChain(const juce::Array<FXUnit>& chain, bool notify = true);
    void addFXUnit(const FXUnit& unit);
    void insertFXUnit(const FXUnit& unit, int index);
    void removeFXUnit(int index);
    void removeFXUnitById(const juce::String& id);
    void clearChain(bool notify = true);
    void moveUnit(int fromIndex, int toIndex);
    bool updateUnitParameter(const juce::String& fxId, const juce::String& paramName, float value);
    void selectFirstUnit();
    bool selectUnitById(const juce::String& id);
    void clearSelection();
    
    void setBusName(const juce::String& name);
    juce::String getBusName() const { return busName; }
    
    juce::Array<FXUnit> getChain() const;
    int getIndexOfUnit(FXUnitComponent* unit) const;
    FXUnitComponent* getUnitAtIndex(int index) const;
    FXUnitComponent* getSelectedUnit() const { return selectedUnit; }
    
    /** Listener for chain changes */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void chainChanged(FXChainStrip* strip) = 0;
        virtual void fxUnitSelected(FXChainStrip* strip, FXUnitComponent* unit) = 0;
    };
    
    void addListener(Listener* l) { listeners.add(l); }
    void removeListener(Listener* l) { listeners.remove(l); }
    
private:
    void fxUnitClicked(FXUnitComponent* unit) override;
    void fxUnitToggled(FXUnitComponent* unit, bool enabled) override;
    void fxUnitDragStarted(FXUnitComponent* unit) override;
    void fxUnitDropped(FXUnitComponent* source, FXUnitComponent* target, bool dropLeft) override;
    void fxUnitRemoveRequested(FXUnitComponent* unit) override;
    void fxUnitDuplicateRequested(FXUnitComponent* unit) override;
    void fxUnitRoutingChanged(FXUnitComponent* unit, int routingMode) override;
    
    void updateLayout();
    void clearDragHovers();
    
    juce::String busName;
    juce::OwnedArray<FXUnitComponent> fxUnits;
    FXUnitComponent* selectedUnit = nullptr;
    
    bool dragHoverAtEnd = false;
    int dropIndicatorIndex = -1;
    
    juce::Label busLabel;
    juce::TextButton addButton { "+ Add FX" };
    
    juce::ListenerList<Listener> listeners;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FXChainStrip)
};

//==============================================================================
/**
    Pro FX parameter inspector featuring rotary knobs with formatted unit readouts
    and an interactive live DSP curve visualizer (EQ, Compressor, Saturation, etc.).
*/
class FXParameterPanel : public juce::Component
{
public:
    FXParameterPanel();
    
    void paint(juce::Graphics& g) override;
    void resized() override;
    
    void setFXUnit(const FXUnit& unit);
    void setUnitEnabled(bool enabled);
    void clearFXUnit();
    
    /** Listener for parameter changes */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void parameterChanged(const juce::String& fxId, 
                                       const juce::String& paramName, 
                                       float value) = 0;
        virtual void parameterLiveChanged(const juce::String& fxId,
                                          const juce::String& paramName,
                                          float value)
        {
            juce::ignoreUnused(fxId, paramName, value);
        }
    };
    
    void addListener(Listener* l) { listeners.add(l); }
    void removeListener(Listener* l) { listeners.remove(l); }
    
private:
    enum class ControlKind
    {
        Rotary,
        Toggle,
        Cycle
    };

    struct ParamSpec
    {
        juce::String displayLabel;
        juce::String paramKey;
        juce::String suffix;
        float minVal = 0.0f;
        float maxVal = 1.0f;
        float defaultVal = 0.5f;
        int decimals = 1;
        juce::String tooltip;
        ControlKind kind = ControlKind::Rotary;
        juce::StringArray cycleLabels;
    };

    void updateControls();
    void paintCurveVisualizer(juce::Graphics& g, juce::Rectangle<float> area) const;
    float getParamValue(const juce::String& key, float fallback) const;
    juce::Colour getActiveAccentColour() const;
    static juce::String formatParamValue(float val, const ParamSpec& spec);
    
    FXUnit currentUnit;
    bool hasUnit = false;
    
    juce::Label titleLabel;
    juce::Label subtitleLabel;
    juce::Rectangle<float> visualizerBounds;
    std::vector<ParamSpec> paramSpecs;
    std::vector<bool> knobDragging;
    juce::OwnedArray<juce::Component> controlWidgets;
    juce::OwnedArray<juce::Label> nameLabels;
    juce::OwnedArray<juce::Label> valueLabels;
    
    juce::ListenerList<Listener> listeners;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FXParameterPanel)
};

//==============================================================================
/**
    Main Pro FX Chain Panel:
    - Left Bus & Track selector sidebar with active FX count badges
    - Focused horizontal FX rack strip for the active bus or track
    - Pro rotary knob + live DSP curve inspector
    - Genre presets, Copy/Paste/Reset, and Dock / Pop-Out toggle
*/
class FXChainPanel : public juce::Component,
                      public FXChainStrip::Listener,
                      public FXParameterPanel::Listener,
                      public juce::ValueTree::Listener
{
public:
    FXChainPanel();
    ~FXChainPanel() override;
    
    void paint(juce::Graphics& g) override;
    void resized() override;
    
    /** Load FX chains from genre template JSON */
    void loadFromGenre(const juce::String& genreId, const juce::var& fxChainsJSON);
    
    /** Load specific preset */
    void loadPreset(const juce::String& presetName);

    /** Build the 1-click studio Vocal Chain preset (Vocal EQ -> Vocal Comp -> Vocal Plate). */
    static juce::Array<FXUnit> makeVocalChainPreset();

    /** Build the 1-click Stem Punch preset (EQ HPF -> Transient Shaper -> Peak Clipper). */
    static juce::Array<FXUnit> makeStemPunchPreset();

    /** Build the 1-click Master Glue preset (Multiband -> Bus Comp -> Peak Clipper -> Limiter). */
    static juce::Array<FXUnit> makeMasterGluePreset();

    /** Canonical FX type metadata helpers shared with TrackDeviceStrip. */
    static juce::Colour getAccentColourForFxType(const juce::String& rawType);
    static juce::String getShortCodeForFxType(const juce::String& rawType);
    static FXUnit makeDefaultUnitForType(const juce::String& rawType);
    static void drawFxTypeIcon(juce::Graphics& g, const juce::String& rawType,
                               juce::Rectangle<float> area, juce::Colour colour);

    /** Apply the 1-click studio Vocal Chain preset to the currently selected bus or track. */
    void applyVocalChainToActiveTarget();

    /** Apply the Stem Punch preset to the currently selected bus or track. */
    void applyStemPunchToActiveTarget();

    /** Apply the Master Glue preset to the currently selected bus or track. */
    void applyMasterGlueToActiveTarget();

    /** Focus the FX Chain rack on a specific Arrange / ProjectState track index ("track_<index>"). */
    void selectTrackTarget(int trackIndex);
    
    /** Reset active target or all buses to default (no FX) */
    void resetToDefault();
    
    /** Copy the current FX chains to clipboard */
    void copyChainToClipboard();
    
    /** Paste FX chains from clipboard */
    void pasteChainFromClipboard();
    
    /** Get current FX chain for a bus ("master", "drums", "bass", "melodic") or track key ("track_0") */
    juce::Array<FXUnit> getChainForBus(const juce::String& bus) const;

    /** Get current FX chain for a specific Arrange track index */
    juce::Array<FXUnit> getChainForTrack(int trackIndex) const;

    /** Get current FX chain for a linear Audio Track by its stable audioTrackId */
    juce::Array<FXUnit> getChainForAudioTrack(int audioTrackId) const;
    bool hasChainEntryForAudioTrack(int audioTrackId) const;

    /** Get current FX chain for a bus or target key as a juce::var array of FXUnit::toJSON() objects. */
    juce::var getChainVarForBus(const juce::String& bus) const;

    /** Get current FX chain for a MIDI/Arrange track index ("track_<projectTrackIndex>") as a juce::var array. */
    juce::var getChainVarForTrack(int projectTrackIndex) const;

    /** True if the given target key ("master", "drums", "bass", "melodic", "track_<idx>", "audio_track_<id>") has >= 1 enabled FX unit. */
    bool hasEnabledFxForTarget(const juce::String& targetKey) const;

    /** Total number of enabled FX units across all buses and tracks. */
    int getActiveFxCount() const;

    /** Currently selected bus or track target key in the FX Chain panel. */
    juce::String getActiveTargetKey() const { return activeTargetKey; }

    /** True when the subtle teal LIVE indicator badge is currently visible for the active target. */
    bool isLiveBadgeVisible() const;

    /** Programmatically replace the FX chain for a bus or target key, optionally persist to ProjectState, and notify listeners. */
    void setChainForBus(const juce::String& bus,
                        const juce::Array<FXUnit>& chain,
                        bool notify = true,
                        bool persistToProjectState = true);

    /** Programmatically replace the FX chain for a MIDI/Arrange track ("track_<projectTrackIndex>"). */
    void setChainForTrack(int projectTrackIndex, const juce::Array<FXUnit>& chain, bool notify = true);

    /** Convenience helper for deterministic tests to set a target chain and fire real-time sync notifications. */
    void setChainForTargetForTesting(const juce::String& targetKey, const juce::Array<FXUnit>& chain);

    /** Programmatically append an FX unit to a bus or track target, persist, and notify listeners. */
    void addUnitToTarget(const juce::String& targetKey, const FXUnit& unit, bool notify = true);

    /** Programmatically toggle enabled/bypass on a unit within a target chain, persist, and notify listeners. */
    bool setUnitEnabledForTarget(const juce::String& targetKey, int unitIndex, bool enabled, bool notify = true);

    /** Programmatically update a parameter on a unit within a target chain, persist, and notify listeners. */
    bool setUnitParameterForTarget(const juce::String& targetKey, int unitIndex, const juce::String& paramName, float value, bool notify = true);

    /** Clear all bus and track FX chains, persist to ProjectState, and optionally notify listeners. */
    void clearAllChains(bool notify = true);

    /** Refresh track list from ProjectState (also auto-updated via ValueTree::Listener) */
    void refreshTracksFromProjectState();

    /** Reflect whether this panel is currently popped out in a floating window */
    void setPoppedOutState(bool isPoppedOut);
    
    /** Get all chains (buses + per-track) as JSON for OSC transmission */
    juce::String toJSON() const;
    
    //==============================================================================
    // ProjectState Integration
    void setProjectState(Project::ProjectState* state);
    void saveToProjectState();
    void loadFromProjectState();
    
    /** Listener for FX chain events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void fxChainChanged(FXChainPanel* panel) = 0;
        virtual void fxChainPopOutRequested(bool shouldPopOut) { juce::ignoreUnused(shouldPopOut); }
        virtual void fxParameterLiveChanged(const juce::String& busName,
                                            const juce::String& slotId,
                                            const juce::String& paramKey,
                                            float value)
        {
            juce::ignoreUnused(busName, slotId, paramKey, value);
        }
    };
    
    void addListener(Listener* l) { listeners.add(l); }
    void removeListener(Listener* l) { listeners.remove(l); }
    
private:
    class TargetRowButton;
    class LiveStatusBadge;

    // FXChainStrip::Listener
    void chainChanged(FXChainStrip* strip) override;
    void fxUnitSelected(FXChainStrip* strip, FXUnitComponent* unit) override;

    // FXParameterPanel::Listener
    void parameterChanged(const juce::String& fxId, 
                          const juce::String& paramName, 
                          float value) override;
    void parameterLiveChanged(const juce::String& fxId,
                              const juce::String& paramName,
                              float value) override;

    // ValueTree::Listener (syncs Arrange tracks into sidebar)
    void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree& parent, juce::ValueTree& child) override;
    void valueTreeChildRemoved(juce::ValueTree& parent, juce::ValueTree& child, int index) override;
    void valueTreeChildOrderChanged(juce::ValueTree&, int, int) override {}
    void valueTreeParentChanged(juce::ValueTree&) override {}
    
    void applyGenrePreset(const juce::String& genreId);
    void populatePresetComboBox();
    void scheduleTrackRefresh();
    void scheduleRebuildSidebarTargets();
    void rebuildSidebarTargets();
    bool updateSidebarRowsInPlace();
    void selectTarget(juce::String targetKey);
    bool isTargetKeyValid(const juce::String& targetKey) const;
    void saveTargetToProjectState(const juce::String& targetKey);
    void syncActiveStripToStorage();
    void updateLiveStatusBadge();
    void notifyFxChainChanged();
    static juce::var chainToVarArray(const juce::Array<FXUnit>& chain);
    juce::String displayTitleForTarget(const juce::String& targetKey) const;
    
    // Header
    juce::Label titleLabel;
    juce::Label activeTargetBadge;
    std::unique_ptr<LiveStatusBadge> liveStatusBadge;
    juce::TextButton vocalChainButton { "Vocal Chain" };
    juce::ComboBox presetComboBox;
    juce::TextButton copyButton { "Copy" };
    juce::TextButton pasteButton { "Paste" };
    juce::TextButton resetButton { "Reset" };
    juce::TextButton popOutButton { "Pop Out" };
    bool poppedOut = false;
    bool pendingTrackRefresh = false;
    bool pendingSidebarRebuild = false;
    int activeSidebarClickDepth = 0;
    bool suppressChangeNotifications = false;
    
    // Left Bus & Track selector sidebar
    juce::Viewport sidebarViewport;
    juce::Component sidebarContainer;
    juce::OwnedArray<juce::Component> sidebarRows;
    
    // Focused horizontal rack for active target
    FXChainStrip activeStrip;
    
    // Pro Knob + Curve inspector
    FXParameterPanel parameterPanel;
    
    // Chain storage keyed by bus ("master","drums","bass","melodic") or track ("track_0", ...)
    std::map<juce::String, juce::Array<FXUnit>> chainsByTarget;
    juce::String activeTargetKey = "master";

    struct TrackEntry
    {
        int index = 0;
        int audioTrackId = -1;
        juce::String key;
        juce::String name;
        juce::Colour colour;
        bool isAudioTrack = false;
    };
    std::vector<TrackEntry> trackEntries;
    
    juce::String currentGenre;
    juce::StringArray availablePresets;
    juce::String clipboardJSON;
    Project::ProjectState* projectState = nullptr;
    
    juce::ListenerList<Listener> listeners;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FXChainPanel)
};
