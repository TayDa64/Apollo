/*
  ==============================================================================

    ExpansionBrowserPanel.h

    UI for browsing, importing, and managing Apollo's Unified Instrument Catalog
    (catalog.v1) and instrument expansion packs.
    Communicates with local mmg::InstrumentCatalog and Python backend via OSC.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include "../Application/AppState.h"
#include "../Audio/InstrumentCatalog.h"

//==============================================================================
/**
    Information about an expansion pack from the Python backend or catalog.
*/
struct ExpansionInfo
{
    juce::String id;
    juce::String name;
    juce::String path;
    juce::String author;
    juce::String description;
    int instrumentCount = 0;
    juce::StringArray targetGenres;
    bool enabled = true;
    int priority = 100;

    /** Parse from JSON object */
    static ExpansionInfo fromJSON(const juce::var& json)
    {
        ExpansionInfo info;
        info.id = json.getProperty("id", "").toString();
        info.name = json.getProperty("name", "").toString();
        info.path = json.getProperty("path", "").toString();
        info.author = json.getProperty("author", "").toString();
        info.description = json.getProperty("description", "").toString();
        info.instrumentCount = json.getProperty("instruments_count", 0);
        info.enabled = json.getProperty("enabled", true);
        info.priority = json.getProperty("priority", 100);

        if (auto* genres = json.getProperty("target_genres", juce::var()).getArray())
        {
            for (const auto& genre : *genres)
                info.targetGenres.add(genre.toString());
        }

        return info;
    }
};

//==============================================================================
/**
    Information about an instrument within an expansion or unified catalog.
*/
struct ExpansionInstrumentInfo
{
    juce::String id;
    juce::String name;
    juce::String originalName;
    juce::String path;
    juce::String expansion;
    juce::String category;
    juce::String subcategory;
    juce::String role;
    juce::StringArray tags;

    // Unified catalog.v1 metadata (optional, default-initialized for full backward compatibility)
    juce::String sourceType;
    juce::String pinnedRole;
    bool favorite = false;
    bool userEdited = false;

    /** Parse from JSON object */
    static ExpansionInstrumentInfo fromJSON(const juce::var& json)
    {
        ExpansionInstrumentInfo info;
        info.id = json.getProperty("id", "").toString();
        info.originalName = json.getProperty("name", "").toString();
        info.name = json.getProperty("display_name", sanitiseDisplayName(info.originalName)).toString();
        info.path = json.getProperty("path", "").toString();
        info.expansion = json.getProperty("expansion", "").toString();
        info.category = json.getProperty("category", "").toString();
        info.subcategory = json.getProperty("subcategory", "").toString();
        info.role = json.getProperty("role", "").toString();
        info.sourceType = json.getProperty("source_type", "").toString();
        info.pinnedRole = json.getProperty("pinned_role", "").toString();
        info.favorite = static_cast<bool>(json.getProperty("favorite", false));
        info.userEdited = static_cast<bool>(json.getProperty("user_edited", false));

        if (auto* tagsArray = json.getProperty("tags", juce::var()).getArray())
        {
            for (const auto& tag : *tagsArray)
                info.tags.add(tag.toString());
        }

        return info;
    }

    /** Build from mmg::CatalogItem */
    static ExpansionInstrumentInfo fromCatalogItem(const mmg::CatalogItem& item)
    {
        ExpansionInstrumentInfo info;
        info.id = item.id;
        info.name = item.displayName;
        info.originalName = item.displayName;
        info.path = item.path;
        info.expansion = item.packName;
        info.category = item.family;
        info.role = item.canonicalRole;
        info.tags = item.tags;
        info.sourceType = item.sourceType;
        info.pinnedRole = item.pinnedRole;
        info.favorite = item.favorite;
        info.userEdited = item.userEdited;
        return info;
    }

    static juce::String sanitiseDisplayName(juce::String name)
    {
        auto displayName = name;
        bool stripped = true;
        while (stripped && displayName.isNotEmpty())
        {
            stripped = false;
            auto lower = displayName.toLowerCase();
            for (const auto& prefix : { juce::String("rnb"), juce::String("inst") })
            {
                if (lower.startsWith(prefix) && displayName.length() > prefix.length())
                {
                    const auto separator = displayName[prefix.length()];
                    if (separator == '-' || separator == '_' || separator == ' ')
                    {
                        displayName = displayName.substring(prefix.length() + 1);
                        stripped = true;
                        break;
                    }
                }
            }
        }
        return displayName;
    }
};

//==============================================================================
/**
    Instrument resolution result from intelligent matching.
*/
struct ResolvedInstrumentInfo
{
    juce::String path;
    juce::String name;
    juce::String source;
    juce::String matchType;  // exact, mapped, semantic, spectral, default
    float confidence = 0.0f;
    juce::String note;
    juce::String requested;
    juce::String genre;

    /** Parse from JSON */
    static ResolvedInstrumentInfo fromJSON(const juce::var& json)
    {
        ResolvedInstrumentInfo info;
        info.path = json.getProperty("path", "").toString();
        info.name = json.getProperty("name", "").toString();
        info.source = json.getProperty("source", "").toString();
        info.matchType = json.getProperty("match_type", "default").toString();
        info.confidence = static_cast<float>(json.getProperty("confidence", 0.0));
        info.note = json.getProperty("note", "").toString();
        info.requested = json.getProperty("requested", "").toString();
        info.genre = json.getProperty("genre", "").toString();
        return info;
    }
};

//==============================================================================
/**
    Card component displaying an expansion pack or catalog source.
*/
class ExpansionCard : public juce::Component
{
public:
    ExpansionCard(const ExpansionInfo& info);

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent&) override;

    const ExpansionInfo& getInfo() const { return expansionInfo; }

    void setSelected(bool selected);
    bool isSelected() const { return selected; }

    /** Update the enabled state */
    void setEnabled(bool enabled);

    /** Listener for card events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void expansionCardClicked(ExpansionCard* card) = 0;
        virtual void expansionEnableToggled(ExpansionCard* card, bool enabled) = 0;
    };

    void setListener(Listener* l) { listener = l; }

private:
    ExpansionInfo expansionInfo;
    bool hovered = false;
    bool selected = false;
    Listener* listener = nullptr;

    juce::ToggleButton enableToggle;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ExpansionCard)
};

//==============================================================================
/**
    List of expansion cards with scrolling.
*/
class ExpansionListComponent : public juce::Component,
                                public ExpansionCard::Listener
{
public:
    ExpansionListComponent();
    ~ExpansionListComponent() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;

    void resized() override;

    void setExpansions(const juce::Array<ExpansionInfo>& expansions);
    void clearExpansions();
    void setEmptyStateMessage(const juce::String& message);
    void selectExpansionById(const juce::String& expansionId);

    const ExpansionInfo* getSelectedExpansion() const;
    void clearSelection();

    /** Listener for selection changes */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void expansionSelected(const ExpansionInfo& info) = 0;
        virtual void expansionEnableChanged(const juce::String& expansionId, bool enabled) = 0;
    };

    void addListener(Listener* l) { listeners.add(l); }
    void removeListener(Listener* l) { listeners.remove(l); }

private:
    void expansionCardClicked(ExpansionCard* card) override;
    void expansionEnableToggled(ExpansionCard* card, bool enabled) override;
    void updateLayout();

    juce::OwnedArray<ExpansionCard> cards;
    ExpansionCard* selectedCard = nullptr;
    juce::ListenerList<Listener> listeners;
    juce::String emptyStateMessage { "No expansions loaded. Import an expansion or scan a folder to populate this list." };

    juce::Viewport viewport;
    juce::Component contentComponent;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ExpansionListComponent)
};

//==============================================================================
/**
    Instrument list within an expansion or unified catalog.
*/
class ExpansionInstrumentList : public juce::Component,
                                 public juce::TableListBoxModel
{
public:
    ExpansionInstrumentList();
    ~ExpansionInstrumentList() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;

    void resized() override;

    void setInstruments(const juce::Array<ExpansionInstrumentInfo>& instruments);
    void clearInstruments();
    void setFilter(const juce::String& filter);
    void setFamilyFilter(const juce::String& family);
    void setEmptyStateMessage(const juce::String& message);
    int getDisplayedCount() const { return filteredInstruments.size(); }
    const ExpansionInstrumentInfo* getSelectedInstrument() const;

    // TableListBoxModel
    int getNumRows() override;
    void paintRowBackground(juce::Graphics& g, int rowNumber, int width, int height, bool rowIsSelected) override;
    void paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height, bool rowIsSelected) override;
    void selectedRowsChanged(int lastRowSelected) override;
    void cellClicked(int rowNumber, int columnId, const juce::MouseEvent& event) override;
    void cellDoubleClicked(int rowNumber, int columnId, const juce::MouseEvent&) override;

    /** Listener for instrument events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void instrumentSelected(const ExpansionInstrumentInfo& info) = 0;
        virtual void instrumentActivated(const ExpansionInstrumentInfo& info) = 0;
        virtual void instrumentContextMenuRequested(const ExpansionInstrumentInfo& info,
                                                    const juce::MouseEvent& event)
        {
            juce::ignoreUnused(info, event);
        }
    };

    void addListener(Listener* l) { listeners.add(l); }
    void removeListener(Listener* l) { listeners.remove(l); }

private:
    juce::TableListBox table;
    juce::Array<ExpansionInstrumentInfo> allInstruments;
    juce::Array<ExpansionInstrumentInfo> filteredInstruments;
    juce::String filterText;
    juce::String familyFilter { "All" };
    juce::String emptyStateMessage { "Select an expansion to browse its instruments." };

    juce::ListenerList<Listener> listeners;

    void applyFilter();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ExpansionInstrumentList)
};

//==============================================================================
/**
    Resolution test panel - shows results of intelligent instrument matching.
*/
class ResolutionTestPanel : public juce::Component
{
public:
    ResolutionTestPanel();

    void paint(juce::Graphics& g) override;
    void resized() override;

    void showResult(const ResolvedInstrumentInfo& result);
    void showPending(const juce::String& instrument, const juce::String& genre);
    void showFailure(const juce::String& message);
    void clear();

    /** Listener for test requests */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void resolveRequested(const juce::String& instrument, const juce::String& genre) = 0;
    };

    void setListener(Listener* l) { listener = l; }

private:
    juce::Label instructionLabel { {}, "Test Instrument Resolution" };
    juce::TextEditor instrumentInput;
    juce::ComboBox genreCombo;
    juce::TextButton testButton { "Resolve" };

    juce::Label resultNameLabel { {}, "" };
    juce::Label resultPathLabel { {}, "" };
    juce::Label resultMatchLabel { {}, "" };
    juce::Label resultNoteLabel { {}, "" };

    Listener* listener = nullptr;

    void onTestClicked();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ResolutionTestPanel)
};

//==============================================================================
/**
    Main expansion & unified instrument catalog browser panel.

    Layout:
    +-------------------------------------------------------------------------+
    | [Import...] [Scan Folder...] [Scan VST3] [Refresh] [x] Copy [Search...] |
    | [All] [Analog] [VST3] [Drums] [Bass] [Keys] [Lead] [Pad] [Brass] [Str]  |
    +----------------------------+--------------------------------------------+
    | Packs / Sources            | Instruments (Role -> Pack -> Clean Name)   |
    | - All Packs                | [Favorite] [Pin Default] [Re-Tag Family]   |
    | - Apollo Analog (8)        | Name       | Family | Pack   | Role / Tags |
    | - Funk O Rama (52)         | ...        |        |        |             |
    +----------------------------+--------------------------------------------+
    | Resolution Test                                                         |
    +-------------------------------------------------------------------------+
*/
class ExpansionBrowserPanel : public juce::Component,
                               public ExpansionListComponent::Listener,
                               public ExpansionInstrumentList::Listener,
                               public ResolutionTestPanel::Listener
{
public:
    //==============================================================================
    ExpansionBrowserPanel();
    ~ExpansionBrowserPanel() override;

    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;

    //==============================================================================
    // Unified Instrument Catalog (catalog.v1) Integration
    //==============================================================================

    /** Attach a local mmg::InstrumentCatalog pointer and refresh UI immediately. */
    void setCatalog(mmg::InstrumentCatalog* catalogPtr);

    /** Returns the attached catalog pointer (or nullptr if running in legacy OSC mode). */
    mmg::InstrumentCatalog* getCatalog() const { return catalog; }

    /** Rebuilds the pack list and filtered instrument table from the attached catalog. */
    void refreshFromCatalog();

    /** Programmatically select a family filter pill ("All", "Analog", "VST3", "Drums", ...). */
    void setActiveFamilyFilter(const juce::String& family);
    juce::String getActiveFamilyFilter() const { return activeFamilyFilter; }

    /** Update live non-blocking VST3 scan status and Scan VST3 button state. */
    void setVst3ScanStatus(const juce::String& statusText, bool isScanning);
    bool isVst3Scanning() const { return vst3Scanning; }

    /** Programmatically set search query text. */
    void setSearchQuery(const juce::String& query);

    /** Hybrid import toggle: Copy into ~/.apollo/library vs Zero-Copy. */
    bool isCopyIntoLibraryEnabled() const { return copyIntoLibraryToggle.getToggleState(); }
    void setCopyIntoLibraryEnabled(bool shouldCopy);

    /** Number of currently visible rows in the instrument list. */
    int getDisplayedInstrumentCount() const { return instrumentList.getDisplayedCount(); }

    /** Direct catalog override actions (persists to catalog & fires catalogItemOverrideChanged). */
    bool toggleFavoriteForItem(const juce::String& instrumentId);
    bool pinItemForRole(const juce::String& instrumentId, const juce::String& role);
    bool retagItemFamily(const juce::String& instrumentId, const juce::String& newFamily);

    //==============================================================================
    // Legacy OSC Expansion API (100% preserved)
    //==============================================================================

    /** Load expansions data from JSON (received via OSC) */
    void loadExpansionsFromJSON(const juce::String& json);

    /** Load instruments for an expansion from JSON */
    void loadInstrumentsFromJSON(const juce::String& json);

    /** Show resolution result */
    void showResolutionResult(const juce::String& json);
    void showResolutionPending(const juce::String& instrument, const juce::String& genre);
    void showResolutionFailure(const juce::String& message);

    /** Request expansion list from Python backend */
    void requestExpansionList();

    /** Request instruments for an expansion */
    void requestExpansionInstruments(const juce::String& expansionId);

    //==============================================================================
    /** Listener for actions requiring OSC communication or catalog wiring */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void requestExpansionListOSC() = 0;
        virtual void requestInstrumentsOSC(const juce::String& expansionId) = 0;
        virtual void requestResolveOSC(const juce::String& instrument, const juce::String& genre) = 0;
        virtual void requestImportExpansionOSC(const juce::String& path) = 0;
        virtual void requestScanExpansionsOSC(const juce::String& directory) = 0;
        virtual void requestExpansionEnableOSC(const juce::String& expansionId, bool enabled) = 0;

        /** Optional catalog.v1 callbacks (default-bodied so existing listeners never break). */
        virtual void catalogImportFolderRequested(const juce::File& folder, bool copyIntoLibrary)
        {
            juce::ignoreUnused(folder, copyIntoLibrary);
        }

        virtual void catalogItemOverrideChanged(const juce::String& instrumentId)
        {
            juce::ignoreUnused(instrumentId);
        }

        virtual void catalogInstrumentActivated(const mmg::CatalogItem& item)
        {
            juce::ignoreUnused(item);
        }

        /** Optional Slice 10B callback fired when user clicks "Scan VST3". */
        virtual void scanVst3PluginsRequested() {}

        /** Optional callback fired when user opens the Grand Instrument Designer. */
        virtual void openInstrumentDesignerRequested(const juce::String& initialPatchId)
        {
            juce::ignoreUnused(initialPatchId);
        }
    };

    void addListener(Listener* l) { listeners.add(l); }
    void removeListener(Listener* l) { listeners.remove(l); }

    std::function<void(const juce::String& initialPatchId)> onOpenInstrumentDesignerRequested;

    /** Process-wide fallback handler so "+ Design" opens the active Grand Instrument Designer
        even when the parent host has not wired a per-instance callback. */
    static void setDefaultInstrumentDesignerHandler(std::function<void(const juce::String& initialPatchId)> handler);

private:
    //==============================================================================
    // ExpansionListComponent::Listener
    void expansionSelected(const ExpansionInfo& info) override;
    void expansionEnableChanged(const juce::String& expansionId, bool enabled) override;

    // ExpansionInstrumentList::Listener
    void instrumentSelected(const ExpansionInstrumentInfo& info) override;
    void instrumentActivated(const ExpansionInstrumentInfo& info) override;
    void instrumentContextMenuRequested(const ExpansionInstrumentInfo& info,
                                        const juce::MouseEvent& event) override;

    // ResolutionTestPanel::Listener
    void resolveRequested(const juce::String& instrument, const juce::String& genre) override;

    //==============================================================================
    void onImportClicked();
    void onScanClicked();
    void onScanVst3Clicked();
    void onRefreshClicked();
    void onSearchChanged();
    void updateFamilyPillAppearance();
    void updateCatalogActionButtons();
    void populateCatalogInstrumentsForSelection();
    void showInstrumentContextMenu(const ExpansionInstrumentInfo& info);
    void showRetagMenuForItem(const juce::String& instrumentId);

    //==============================================================================
    // Header & Toolbar
    juce::Label headerTitleLabel { {}, "Instrument Catalog & Expansions" };
    juce::Label headerSubtitleLabel { {}, "Browse Apollo Analog, native VST3 plugins, and imported packs by Role/Family, or import folders zero-copy." };
    juce::TextButton importButton { "Import Expansion..." };
    juce::TextButton scanButton { "Scan Folder..." };
    juce::TextButton scanVst3Button { "Scan VST3" };
    juce::TextButton designInstrumentButton { "+ Design" };
    juce::TextButton refreshButton { "Refresh" };
    juce::ToggleButton copyIntoLibraryToggle { "Copy into Apollo Library" };
    juce::TextEditor searchBox;
    juce::Label searchLabel { {}, "Search:" };
    juce::Label statusLabel { {}, "Browse Apollo Analog presets, scan VST3 plugins, or import a pack folder." };

    // Family filter pills
    juce::StringArray familyFilterNames { "All", "Hybrid", "Analog", "VST3", "Drums", "Bass", "Keys", "Lead", "Pad", "Brass", "Strings" };
    juce::OwnedArray<juce::TextButton> familyFilterButtons;
    juce::String activeFamilyFilter { "All" };
    bool vst3Scanning = false;

    // Quick catalog item action buttons (for selected row)
    juce::TextButton favoriteButton { "Favorite" };
    juce::TextButton pinDefaultButton { "Pin Default" };
    juce::TextButton retagButton { "Re-Tag..." };

    // Main content
    ExpansionListComponent expansionList;
    ExpansionInstrumentList instrumentList;

    // Resolution test panel
    ResolutionTestPanel resolutionPanel;

    // Data
    mmg::InstrumentCatalog* catalog = nullptr;
    juce::Array<ExpansionInfo> expansions;
    juce::String selectedExpansionId;
    juce::String selectedCatalogPackFilter; // Empty or "__all__" = All Packs

    // Listeners
    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ExpansionBrowserPanel)
};
