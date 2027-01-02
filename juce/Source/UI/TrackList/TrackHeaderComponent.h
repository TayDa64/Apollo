/*
  ==============================================================================

    TrackHeaderComponent.h
    
    Professional DAW-style track header with:
    - Track type indicator (MIDI/Audio)
    - Color-coded track identification
    - Arm/Monitor/Mute/Solo buttons
    - Input selector
    - Expand/collapse for piano roll

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../../Project/ProjectState.h"
#include "../../Audio/ExpansionInstrumentLoader.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace UI
{

//==============================================================================
/**
    Track types supported by the system.
*/
enum class TrackType
{
    MIDI,
    Audio,
    Master
};

//==============================================================================
/**
    Instrument category and instrument list for UI.
*/
struct InstrumentMenuItem
{
    juce::String id;
    juce::String name;
    juce::String category;
    juce::String collection;
};

//==============================================================================
/**
    Pre-deduplicated, pre-grouped immutable instrument catalog shared across all
    TrackHeaderComponent instances so song switches never copy/dedup/sort thousands
    of instruments per track header.
*/
struct SharedInstrumentCatalog
{
    struct TypeGroup
    {
        juce::String typeLabel;
        int totalCount = 0;
        std::vector<std::pair<juce::String, std::vector<int>>> collections;
    };

    std::vector<InstrumentMenuItem> items;
    std::unordered_map<std::string, int> indexById;
    std::vector<TypeGroup> browseGroups;
};

//==============================================================================
/**
    Individual track header component - displays track info and controls.
    Similar to Pro Tools/Ableton track headers.
*/
class TrackHeaderComponent : public juce::Component,
                              public juce::ValueTree::Listener
{
public:
    TrackHeaderComponent(int trackIndex = 0);
    ~TrackHeaderComponent() override;

    //==============================================================================
    /** Set the track index this header represents. */
    void setTrackIndex(int index);
    int getTrackIndex() const { return trackIndex; }
    
    /** Set the track name. */
    void setTrackName(const juce::String& name);
    juce::String getTrackName() const { return trackName; }
    
    /** Set the track type (MIDI/Audio/Master). */
    void setTrackType(TrackType type);
    TrackType getTrackType() const { return trackType; }
    
    /** Set the track color for identification. */
    void setTrackColour(juce::Colour colour);
    juce::Colour getTrackColour() const { return trackColour; }
    
    /** Get/set selected state. */
    void setSelected(bool isSelected);
    bool isSelected() const { return selected; }
    
    /** Get/set expanded state (shows piano roll). */
    void setExpanded(bool isExpanded);
    bool isExpanded() const { return expanded; }
    
    /** Get/set arm state (Audio tracks). */
    void setArmed(bool isArmed);
    bool isArmed() const { return armed; }

    /** Slice 18B: Set/query MIDI/Sample Pad track R (Record Arm) & OVR (Overdub) pills without triggering listeners. */
    void setMidiRecordOverdubState(bool recArmed, bool overdubArmed);
    bool isMidiRecordArmed() const noexcept { return midiRecordArmed; }
    bool isMidiOverdubArmed() const noexcept { return midiOverdubArmed; }
    bool isOverdubButtonVisible() const noexcept { return overdubButton.isVisible(); }
    bool isArmButtonVisible() const noexcept { return armButton.isVisible(); }
    void triggerArmButtonClickForTest() { armButton.triggerClick(); }
    void triggerOverdubButtonClickForTest() { overdubButton.triggerClick(); }

    /** Get/set Audio Track monitor mode (0 = Off, 1 = Auto, 2 = In). */
    void setMonitorMode(int mode);
    int getMonitorMode() const { return monitorMode; }

    /** Get/set Audio Track hardware input channel & mono/stereo flag. */
    void setAudioInput(int channelIndex, bool isStereo);
    int getInputChannelIndex() const { return inputChannelIndex; }
    bool isStereoInput() const { return stereoInput; }

    /** Provider returning available hardware input channel names from AudioEngine. */
    void setInputChannelNamesProvider(std::function<juce::StringArray()> provider);

    /** Refresh Audio Track hardware input dropdown after audio device/mode changes. */
    void refreshAudioInputOptions();

    /** Update live peak meter readout (0.0 .. 1.0). */
    void setMeterLevel(float level);
    void setMeterLevels(float rms, float peak);
    bool isMuted() const { return muted; }
    bool isSoloed() const { return soloed; }
    float getVolume() const { return (float)volumeSlider.getValue(); }

    /** Slice 7 (#7a): Dim/tint track volume & pan controls when Master WAV playback bypasses Live Mix faders. */
    void setMasterWavBypassed(bool bypassed);
    bool isMasterWavBypassed() const noexcept { return masterWavBypassed; }
    juce::String getVolumeSliderTooltip() { return volumeSlider.getTooltip(); }

    /** Slice 9: Inline [1] [2] [3] multi-take switcher pills (hidden when takeCount <= 1). */
    void setTakeInfo(int takeCount, int activeTakeOneBased, const std::vector<int>& takeRatings = {});
    int getTakeCount() const noexcept { return takeCount; }
    int getActiveTakeNumber() const noexcept { return activeTakeNumber; }
    const std::vector<int>& getTakeRatings() const noexcept { return takeRatings; }
    juce::Rectangle<int> getTakePillBounds(int oneBasedTakeNumber) const;
    
    /** Bind to a project state track node. */
    void bindToTrackNode(juce::ValueTree trackNode);
    
    //==============================================================================
    // Instrument Selection
    //==============================================================================
    
    /** Set available instruments from expansion loader. */
    void setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory);

    /** Set additional catalog instruments to append after expansion-loader instruments. */
    void setAdditionalInstrumentMenuItems(const std::vector<InstrumentMenuItem>& items);

    /** Set both expansion and additional instrument catalogs in one rebuild pass. */
    void setInstrumentCatalog(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory,
                              const std::vector<InstrumentMenuItem>& additionalItems);

    /** Attach a pre-built shared instrument catalog (O(1), zero per-header catalog copying). */
    void setSharedInstrumentCatalog(std::shared_ptr<const SharedInstrumentCatalog> catalog);

    /** Set discovered native VST3 instruments ({vst3Id, displayName}) for the Installed VST3 submenu. */
    void setInstalledVst3Plugins(const std::vector<std::pair<juce::String, juce::String>>& idAndDisplayName);

    /** Returns true when the compact "UI" VST3 plugin editor button is currently visible. */
    bool isPluginEditorButtonVisible() const { return pluginEditorButton.isVisible(); }

    /** Returns true when the compact "SYN" Studio Synth Inspector button is currently visible. */
    bool isSynthInspectorButtonVisible() const { return synthInspectorButton.isVisible(); }

    /** Returns the current local bounds of the "SYN" Studio Synth Inspector button. */
    juce::Rectangle<int> getSynthInspectorButtonBounds() const noexcept { return synthInspectorButton.getBounds(); }

    /** Build a deduplicated, pre-grouped catalog once for sharing across track headers. */
    static std::shared_ptr<const SharedInstrumentCatalog> buildSharedInstrumentCatalog(
        const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory,
        const std::vector<InstrumentMenuItem>& additionalItems);
    
    /** Get currently selected instrument ID. */
    juce::String getSelectedInstrumentId() const { return selectedInstrumentId; }
    
    /** Set the current instrument (by ID). */
    void setSelectedInstrument(const juce::String& instrumentId);

    /** Returns the clean human-readable display label for the currently selected instrument. */
    juce::String getDisplayedInstrumentName() const { return currentInstrumentDisplayName(); }

    /** Slice 18B: Override Saved Sample Kits scan directory for isolated deterministic tests. */
    static void setSavedUserKitsDirectoryOverrideForTest(const juce::File& dir);

    struct SavedHybridInstrumentEntry
    {
        juce::String id;
        juce::String displayName;
        juce::String family;
    };

    /** Override saved .apollo_inst instruments scan directory for isolated deterministic tests. */
    static void setSavedHybridInstrumentsDirectoryOverrideForTest(const juce::File& dir);

    /** Slice 18B: Headless test helpers for Saved Sample Kits popup menu inspection & selection. */
    bool selectSavedUserKitForTest(const juce::String& kitNameOrPath);
    juce::StringArray getSavedUserKitNamesForTest();
    bool selectSavedHybridInstrumentForTest(const juce::String& nameOrId);
    juce::StringArray getSavedHybridInstrumentNamesForTest();
    juce::PopupMenu* getInstrumentRootMenuForTest();
    
    //==============================================================================
    /** Listener interface for track events. */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        
        virtual void trackSelected(TrackHeaderComponent* track) = 0;
        virtual void trackExpandToggled(TrackHeaderComponent* track, bool expanded) = 0;
        virtual void trackArmToggled(TrackHeaderComponent* track, bool armed) = 0;
        virtual void trackOverdubToggled(TrackHeaderComponent* track, bool overdub) { juce::ignoreUnused(track, overdub); }
        virtual void trackMuteToggled(TrackHeaderComponent* track, bool muted) = 0;
        virtual void trackSoloToggled(TrackHeaderComponent* track, bool soloed) = 0;
        virtual void trackNameChanged(TrackHeaderComponent* track, const juce::String& newName) = 0;
        virtual void trackDeleteRequested(TrackHeaderComponent* track) = 0;
        virtual void trackInstrumentChanged(TrackHeaderComponent* track, const juce::String& instrumentId) = 0;
        virtual void trackLoadSF2Requested(TrackHeaderComponent* track) {}
        virtual void trackLoadSFZRequested(TrackHeaderComponent* track) {}
        virtual void trackDuplicateRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackMoveRequested(TrackHeaderComponent* track, int delta) { juce::ignoreUnused(track, delta); }
        virtual void trackOpenPianoRollRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackColourChanged(TrackHeaderComponent* track, juce::Colour newColour) { juce::ignoreUnused(track, newColour); }
        virtual void trackMonitorModeChanged(TrackHeaderComponent* track, int monitorMode) { juce::ignoreUnused(track, monitorMode); }
        virtual void trackAudioInputChanged(TrackHeaderComponent* track, int inputChannelIndex, bool isStereo, bool forceRetry)
        {
            juce::ignoreUnused(track, inputChannelIndex, isStereo, forceRetry);
        }
        virtual void trackImportAudioRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackAudioControlsRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackOpenFxChainRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackOpenPluginEditorRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackOpenSynthInspectorRequested(TrackHeaderComponent* track) { juce::ignoreUnused(track); }
        virtual void trackTakePillClicked(TrackHeaderComponent* track, int oneBasedTakeNumber)
        {
            juce::ignoreUnused(track, oneBasedTakeNumber);
        }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);
    
    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseDoubleClick(const juce::MouseEvent& event) override;
    
    // ValueTree::Listener
    void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree&, juce::ValueTree&) override {}
    void valueTreeChildRemoved(juce::ValueTree&, juce::ValueTree&, int) override {}
    void valueTreeChildOrderChanged(juce::ValueTree&, int, int) override {}
    void valueTreeParentChanged(juce::ValueTree&) override {}

private:
    int trackIndex = 0;
    juce::String trackName = "Track 1";
    TrackType trackType = TrackType::MIDI;
    juce::Colour trackColour = juce::Colours::cyan;
    bool selected = false;
    bool expanded = false;
    bool armed = false;
    bool midiRecordArmed = false;
    bool midiOverdubArmed = false;
    bool muted = false;
    bool soloed = false;
    bool masterWavBypassed = false;
    int monitorMode = 1; // 0 = Off, 1 = Auto, 2 = In
    int inputChannelIndex = 0;
    bool stereoInput = false;
    float meterLevel = 0.0f;
    float meterPeak = 0.0f;
    bool draggingReorder = false;
    int dragStartScreenY = 0;
    
    juce::ValueTree boundTrackNode;
    std::function<juce::StringArray()> inputChannelNamesProvider;
    
    // Instrument selection
    juce::String selectedInstrumentId;
    juce::String cachedMpcKitName;
    juce::String cachedMpcKitPath;
    std::vector<juce::File> savedUserKits;
    std::vector<SavedHybridInstrumentEntry> savedHybridInstruments;
    std::vector<InstrumentMenuItem> expansionInstrumentItems;
    std::vector<InstrumentMenuItem> additionalInstrumentItems;
    std::vector<std::pair<juce::String, juce::String>> installedVst3Plugins;
    std::shared_ptr<const SharedInstrumentCatalog> sharedCatalog;
    std::map<int, int> compactComboInstrumentIndexById;
    bool catalogPopupPopulated = false;
    
    class LazyCatalogComboBox : public juce::ComboBox
    {
    public:
        std::function<void()> onBeforeShowPopup;
        void showPopup() override
        {
            if (onBeforeShowPopup)
                onBeforeShowPopup();
            juce::ComboBox::showPopup();
        }
    };

    class CompactSynthButton : public juce::TextButton
    {
    public:
        using juce::TextButton::TextButton;

        void paintButton(juce::Graphics& g,
                         bool shouldDrawButtonAsHighlighted,
                         bool shouldDrawButtonAsDown) override
        {
            auto bounds = getLocalBounds().toFloat().reduced(0.5f, 0.5f);
            juce::Colour bg = findColour(juce::TextButton::buttonColourId);
            juce::Colour fg = findColour(juce::TextButton::textColourOffId);
            if (!isEnabled())
            {
                bg = bg.withMultipliedAlpha(0.35f);
                fg = fg.withMultipliedAlpha(0.45f);
            }
            else if (shouldDrawButtonAsDown)
            {
                bg = bg.brighter(0.28f);
            }
            else if (shouldDrawButtonAsHighlighted)
            {
                bg = bg.brighter(0.16f);
            }

            g.setColour(bg);
            g.fillRoundedRectangle(bounds, 4.0f);
            g.setColour(fg.withAlpha(0.65f));
            g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

            g.setColour(fg);
            g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
            g.drawText(getButtonText(), getLocalBounds().reduced(2, 0),
                       juce::Justification::centred, false);
        }
    };

    // UI Components
    juce::Label nameLabel;
    LazyCatalogComboBox instrumentCombo;  // Cascading 3-layer instrument/kit selector (MIDI tracks)
    juce::TextButton pluginEditorButton { "UI" }; // Open/Close VST3 plugin editor (MIDI tracks with vst3: only)
    CompactSynthButton synthInspectorButton { "SYN" }; // Open/Close Studio Synth Controls (analog:* / studio:* only)
    LazyCatalogComboBox inputCombo;       // Hardware input selector (Audio tracks)
    juce::TextButton fxButton { "FX" };   // Quick live vocal FX chain button (Audio tracks)
    juce::TextButton importAudioButton { "+ Audio" }; // Import audio file button (Audio tracks)
    juce::TextButton expandButton { ">" };
    juce::TextButton armButton { "R" };
    juce::TextButton overdubButton { "OVR" };
    juce::TextButton monitorButton { "I" };
    juce::TextButton muteButton { "M" };
    juce::TextButton soloButton { "S" };
    juce::Slider volumeSlider;
    juce::Slider panSlider;
    
    // Track areas (for paint)
    juce::Rectangle<int> trackNumberBounds;  // Colored track number badge (also vertical drag handle)
    juce::Rectangle<int> meterBounds;        // Inline live peak meter bar

    // Slice 9: Inline take switcher pills
    int takeCount = 0;
    int activeTakeNumber = 0;
    std::vector<int> takeRatings;
    std::vector<juce::Rectangle<int>> takePillBounds;
    int hoveredTakePillIndex = -1;

    int hitTestTakePill(juce::Point<int> pos) const;
    void layoutTakePillsInRow(juce::Rectangle<int>& row2);
    
    juce::ListenerList<Listener> listeners;
    
    void updateFromBoundNode();
    void syncToProjectState();
    void updateControlsForTrackType();
    void updatePluginEditorButtonVisibility();
    void updateSynthInspectorButtonVisibility();
    void updateMonitorButtonAppearance();
    void rebuildInputCombo();
    void onInputComboChanged();
    void onNameEdited();
    void onInstrumentSelected();
    void refreshSavedUserKits();
    void refreshSavedHybridInstruments();
    void rebuildInstrumentCombo(bool includeCatalogSubmenus = false);
    void ensureCatalogPopupPopulated();
    void showInstrumentBrowserMenu();
    void showInstrumentSearchDialog();
    void showInstrumentSearchResults(const juce::String& query);
    void selectInstrumentMenuItem(int instrumentItemIndex);
    int findInstrumentItemIndex(const juce::String& instrumentId) const;
    juce::String currentInstrumentDisplayName() const;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackHeaderComponent)
};


//==============================================================================
/**
    MPC-style section header for grouping tracks by type.
*/
class TrackSectionHeader : public juce::Component
{
public:
    TrackSectionHeader(const juce::String& title, juce::Colour colour)
        : sectionTitle(title), sectionColour(colour) {}
    
    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds();
        
        // Dark background like MPC
        g.setColour(juce::Colour(0xFF1A1A1A));
        g.fillRect(bounds);
        
        // Section title
        g.setColour(sectionColour);
        g.setFont(juce::Font(9.0f).boldened());
        g.drawText(sectionTitle, bounds.reduced(8, 0), juce::Justification::centredLeft);
        
        // Bottom border
        g.setColour(sectionColour.withAlpha(0.3f));
        g.drawHorizontalLine(getHeight() - 1, 0.0f, (float)getWidth());
    }
    
private:
    juce::String sectionTitle;
    juce::Colour sectionColour;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackSectionHeader)
};


//==============================================================================
/**
    Track list component containing all track headers.
    Similar to MPC track list with MIDI/Audio section headers.
*/
class TrackListComponent : public juce::Component,
                            public TrackHeaderComponent::Listener
{
public:
    TrackListComponent();
    ~TrackListComponent() override;
    
    //==============================================================================
    /** Set the number of tracks. */
    void setTrackCount(int count);
    int getTrackCount() const { return trackHeaders.size(); }
    
    /** Add a new track. */
    void addTrack(TrackType type = TrackType::MIDI, const juce::String& name = "");
    void addAudioTrack(bool stereoInput, const juce::String& name = "");
    void addMpcSampleTrack(const juce::String& name = "Sample Pad Track");

    /** Provider returning available hardware input channel names from AudioEngine. */
    void setInputChannelNamesProvider(std::function<juce::StringArray()> provider);

    /** Refresh Audio Track hardware input dropdown after audio device/mode changes. */
    void refreshAudioInputOptions();

    /** Section-ordered vertical layout shared by TrackListComponent & ArrangementView. */
    struct TrackVerticalLayout
    {
        int trackIndex = -1;
        int y = 0;
        int height = 0;
        bool isAudio = false;
    };

    struct SectionLayoutSummary
    {
        bool hasMidi = false;
        int midiHeaderY = 0;
        bool hasAudio = false;
        int audioHeaderY = 0;
        int totalHeight = 0;
        std::vector<TrackVerticalLayout> tracks;
    };

    SectionLayoutSummary computeVerticalLayout() const;

    /** Duplicate an existing track (header + metadata). */
    void duplicateTrack(int index);

    /** Move a track from one index to another. */
    void moveTrack(int fromIndex, int toIndex);

    /** Expand or collapse inline Piano Roll across all tracks. */
    void setAllTracksExpanded(bool shouldExpand);

    /** Slice 7 (#7a): Visually dim/tint track faders while Master WAV playback mode is active. */
    void setMasterWavPlaybackMode(bool isMasterWav);
    bool isMasterWavPlaybackMode() const noexcept { return masterWavPlaybackMode; }
    
    /** Remove a track. */
    void removeTrack(int index);
    
    /** Get track header at index. */
    TrackHeaderComponent* getTrackHeader(int index);
    const TrackHeaderComponent* getTrackHeader(int index) const;
    
    /** Get currently selected track index. */
    int getSelectedTrackIndex() const { return selectedTrackIndex; }
    
    /** Set the selected track. */
    void selectTrack(int index);
    
    /** Bind to project state. */
    void bindToProject(Project::ProjectState& projectState);

    /** Slice 9: Sync inline take pill counts, active takes, and ratings from bound ProjectState. */
    void refreshTrackTakeBadges();

    /** Slice 18B: Set active MIDI/Sample Pad track R/OVR pills and clear all other MIDI tracks. */
    void setMidiTrackRecordOverdubState(int activeProjectTrackIndex, bool recArmed, bool overdubArmed);
    
    /** Set available instruments for all tracks (from expansion loader). */
    void setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory);

    /** Set additional/manual catalog instruments for all tracks. */
    void setAdditionalInstrumentMenuItems(const std::vector<InstrumentMenuItem>& items);

    /** Set discovered native VST3 instruments ({vst3Id, displayName}) for all current & future tracks. */
    void setInstalledVst3Plugins(const std::vector<std::pair<juce::String, juce::String>>& idAndDisplayName);
    
    /** Get collapsed track height or per-track dynamic height (expanded vs clip mode). */
    int getTrackHeight() const { return trackHeight; }
    int getTrackHeightFor(int index) const;
    void setTrackHeight(int height) { trackHeight = height; updateLayout(); }
    
    /** Get section header height for layout alignment. */
    int getSectionHeaderHeight() const { return sectionHeaderHeight; }

    /** Extra bottom scroll padding (px) to keep left header maxScrollY matched with right lanes viewport. */
    void setBottomScrollPadding(int padPx);
    int getBottomScrollPadding() const noexcept { return bottomScrollPadding; }
    
    /** Get the viewport for scroll synchronization. */
    juce::Viewport& getViewport() { return viewport; }
    const juce::Viewport& getViewport() const noexcept { return viewport; }
    
    //==============================================================================
    /** Listener interface. */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void trackSelectionChanged(int trackIndex) = 0;
        virtual void trackCountChanged(int newCount) = 0;
        virtual void trackExpandedChanged(int trackIndex, bool expanded) = 0;
        virtual void trackInstrumentSelected(int trackIndex, const juce::String& instrumentId) {}
        virtual void trackLoadSF2Requested(int trackIndex) {}
        virtual void trackLoadSFZRequested(int trackIndex) {}
        virtual void trackOpenPianoRollRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackOrderChanged(int fromIndex, int toIndex) { juce::ignoreUnused(fromIndex, toIndex); }
        virtual void trackColourChanged(int trackIndex, juce::Colour newColour) { juce::ignoreUnused(trackIndex, newColour); }
        virtual void trackArmChanged(int trackIndex, bool armed) { juce::ignoreUnused(trackIndex, armed); }
        virtual void trackOverdubChanged(int trackIndex, bool overdub) { juce::ignoreUnused(trackIndex, overdub); }
        virtual void trackMonitorModeChanged(int trackIndex, int monitorMode) { juce::ignoreUnused(trackIndex, monitorMode); }
        virtual void trackAudioInputChanged(int trackIndex, int inputChannelIndex, bool isStereo, bool forceRetry)
        {
            juce::ignoreUnused(trackIndex, inputChannelIndex, isStereo, forceRetry);
        }
        virtual void trackImportAudioRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackOpenFxChainRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackOpenPluginEditorRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackOpenSynthInspectorRequested(int trackIndex) { juce::ignoreUnused(trackIndex); }
        virtual void trackTakePillClicked(int trackIndex, int oneBasedTakeNumber)
        {
            juce::ignoreUnused(trackIndex, oneBasedTakeNumber);
        }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);
    
    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    
    // TrackHeaderComponent::Listener
    void trackSelected(TrackHeaderComponent* track) override;
    void trackExpandToggled(TrackHeaderComponent* track, bool expanded) override;
    void trackArmToggled(TrackHeaderComponent* track, bool armed) override;
    void trackOverdubToggled(TrackHeaderComponent* track, bool overdub) override;
    void trackMuteToggled(TrackHeaderComponent* track, bool muted) override;
    void trackSoloToggled(TrackHeaderComponent* track, bool soloed) override;
    void trackNameChanged(TrackHeaderComponent* track, const juce::String& newName) override;
    void trackDeleteRequested(TrackHeaderComponent* track) override;
    void trackInstrumentChanged(TrackHeaderComponent* track, const juce::String& instrumentId) override;
    void trackLoadSF2Requested(TrackHeaderComponent* track) override;
    void trackLoadSFZRequested(TrackHeaderComponent* track) override;
    void trackDuplicateRequested(TrackHeaderComponent* track) override;
    void trackMoveRequested(TrackHeaderComponent* track, int delta) override;
    void trackOpenPianoRollRequested(TrackHeaderComponent* track) override;
    void trackColourChanged(TrackHeaderComponent* track, juce::Colour newColour) override;
    void trackMonitorModeChanged(TrackHeaderComponent* track, int monitorMode) override;
    void trackAudioInputChanged(TrackHeaderComponent* track, int inputChannelIndex, bool isStereo, bool forceRetry) override;
    void trackImportAudioRequested(TrackHeaderComponent* track) override;
    void trackAudioControlsRequested(TrackHeaderComponent* track) override;
    void trackOpenFxChainRequested(TrackHeaderComponent* track) override;
    void trackOpenPluginEditorRequested(TrackHeaderComponent* track) override;
    void trackOpenSynthInspectorRequested(TrackHeaderComponent* track) override;
    void trackTakePillClicked(TrackHeaderComponent* track, int oneBasedTakeNumber) override;

private:
    juce::OwnedArray<TrackHeaderComponent> trackHeaders;
    Project::ProjectState* projectState = nullptr;
    std::function<juce::StringArray()> inputChannelNamesProvider;
    void showAddTrackMenu();
    
    // Available instruments for track selection (cached and shared across all headers)
    std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>> availableInstruments;
    std::vector<InstrumentMenuItem> additionalInstrumentMenuItems;
    std::vector<std::pair<juce::String, juce::String>> installedVst3Plugins;
    std::shared_ptr<const SharedInstrumentCatalog> sharedCatalog;
    void rebuildSharedCatalog();
    
    int selectedTrackIndex = 0;
    bool masterWavPlaybackMode = false;
    int trackHeight = 92;           // Sleek hybrid clip row height
    int expandedTrackHeight = 216;  // Expanded inline Piano Roll height
    int sectionHeaderHeight = 18;   // Section header height
    int bottomScrollPadding = 0;    // Symmetric scroll padding for exact lane bottom alignment
    
    // Section headers
    std::unique_ptr<TrackSectionHeader> midiSectionHeader;
    std::unique_ptr<TrackSectionHeader> audioSectionHeader;
    
    // Track colors palette
    juce::Array<juce::Colour> trackColours = {
        juce::Colour(0xFF00D4AA),  // Teal
        juce::Colour(0xFF2196F3),  // Blue
        juce::Colour(0xFF4CAF50),  // Green
        juce::Colour(0xFFFF6B00),  // Orange
        juce::Colour(0xFF9C27B0),  // Purple
        juce::Colour(0xFFE91E63),  // Pink
        juce::Colour(0xFFFFCA28),  // Amber
        juce::Colour(0xFFF44336),  // Red
    };
    
    juce::TextButton addTrackButton { "+ Add Track" };
    
    juce::Viewport viewport;
    juce::Component contentComponent;
    
    juce::ListenerList<Listener> listeners;
    
    void updateLayout();
    juce::Colour getNextTrackColour();
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackListComponent)
};

} // namespace UI
