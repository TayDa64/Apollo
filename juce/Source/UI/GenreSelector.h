/*
  ==============================================================================

    GenreSelector.h
    
    Genre selection component that loads GenrePack v1 templates from Python backend
    and provides a compact Role-Slot Genre Mix popover (Slice 6.5).
    Part of NB Phase 2: JUCE Framework & UI Standardization.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <map>
#include <utility>
#include "../Application/AppState.h"
#include "Agent/AgentTypes.h"

//==============================================================================
/**
    Genre template data loaded from GenrePack v1 / genres.json via Python backend.
*/
struct GenreTemplate
{
    juce::String id;           // e.g., "trap", "g_funk", "amapiano", "tezeta_6_8"
    juce::String displayName;  // e.g., "Trap", "G-Funk", "Amapiano"
    juce::String family;       // e.g., "hiphop", "afro_electronic", "ethiopian", "rock"
    juce::String source = "builtin"; // "builtin" | "user" | "dropin"
    juce::Colour themeColor;   // UI accent color for this genre
    
    // Tempo settings
    int bpmMin = 60;
    int bpmMax = 180;
    int bpmDefault = 120;
    float swingAmount = 0.0f;
    
    // Drum configuration
    bool hihatRolls = false;
    bool halfTimeSnare = false;
    juce::String hihatDensity = "8th";
    
    // Default instruments
    juce::StringArray defaultInstruments;
    juce::StringArray forbiddenElements;
    
    // FX chains
    juce::StringArray fxChainMaster;
    juce::StringArray fxChainDrums;
    
    // Spectral profile hints
    float subBassPresence = 0.5f;
    float brightness = 0.5f;
    float warmth = 0.5f;
    juce::String character808 = "clean";

    static juce::Colour parseColorString(const juce::String& raw, juce::Colour fallback = juce::Colour(0xFF808080))
    {
        auto s = raw.trim();
        if (s.isEmpty())
            return fallback;
        if (s.startsWithChar('#'))
            s = s.substring(1);
        if (s.length() == 6)
            s = "ff" + s;
        if (s.length() == 8)
            return juce::Colour::fromString(s);
        return fallback;
    }

    static juce::Colour colourForFamily(const juce::String& familyName)
    {
        const auto fam = familyName.trim().toLowerCase();
        if (fam == "hiphop" || fam == "hip_hop")
            return juce::Colour(0xFFFF1744);
        if (fam == "afro_electronic")
            return juce::Colour(0xFFFF6D00);
        if (fam == "ethiopian")
            return juce::Colour(0xFF4CAF50);
        if (fam == "rock")
            return juce::Colour(0xFFFF7043);
        if (fam == "rnb_soul" || fam == "rnb")
            return juce::Colour(0xFF7E57C2);
        if (fam == "funk")
            return juce::Colour(0xFFFFB300);
        if (fam == "jazz")
            return juce::Colour(0xFF1E88E5);
        if (fam == "electronic")
            return juce::Colour(0xFF00BCD4);
        if (fam == "pop")
            return juce::Colour(0xFFEC407A);
        if (fam == "orchestral")
            return juce::Colour(0xFF5C6BC0);
        return juce::Colour(0xFF607D8B);
    }
    
    /** Parse from JSON object (supports flat /genres map entries and GenrePack v1 objects) */
    static GenreTemplate fromJSON(const juce::String& genreId, const juce::var& json)
    {
        GenreTemplate t;
        t.id = genreId.isNotEmpty() ? genreId : json.getProperty("id", "").toString();
        t.displayName = json.getProperty("display_name", t.id).toString();
        if (t.displayName.isEmpty())
            t.displayName = t.id;
        if (t.id == "g_funk" && t.displayName.equalsIgnoreCase("G-Funk"))
            t.displayName = "G-Funk (West Coast)";
        t.family = json.getProperty("family", "").toString();
        t.source = json.getProperty("source", "builtin").toString();

        // Parse color (with family fallback when not provided by genre/list_packs)
        juce::String colorStr = json.getProperty("color", "").toString();
        t.themeColor = parseColorString(colorStr, colourForFamily(t.family));

        // Support nested rhythm object (raw GenrePack v1) or flat keys
        const auto rhythmVar = json.getProperty("rhythm", juce::var());
        const auto& tempoSrc = rhythmVar.isObject() ? rhythmVar : json;
        
        // Parse BPM range
        if (auto* bpmRange = tempoSrc.getProperty("bpm_range", juce::var()).getArray())
        {
            if (bpmRange->size() >= 2)
            {
                t.bpmMin = static_cast<int>(static_cast<double>((*bpmRange)[0]));
                t.bpmMax = static_cast<int>(static_cast<double>((*bpmRange)[1]));
            }
        }
        if (tempoSrc.hasProperty("default_bpm"))
            t.bpmDefault = static_cast<int>(static_cast<double>(tempoSrc.getProperty("default_bpm", 120)));
        else
            t.bpmDefault = (t.bpmMin + t.bpmMax) / 2;

        if (tempoSrc.hasProperty("swing"))
            t.swingAmount = static_cast<float>(static_cast<double>(tempoSrc.getProperty("swing", 0.0)));
        else if (tempoSrc.hasProperty("default_swing"))
            t.swingAmount = static_cast<float>(static_cast<double>(tempoSrc.getProperty("default_swing", 0.0)));
        
        // Parse drum config
        t.hihatRolls = static_cast<bool>(tempoSrc.getProperty("hihat_rolls", false));
        t.halfTimeSnare = static_cast<bool>(tempoSrc.getProperty("half_time_snare", false));
        const auto hhDensity = tempoSrc.getProperty("hihat_density", "").toString();
        if (hhDensity.isNotEmpty())
            t.hihatDensity = hhDensity;
        
        // Parse instruments
        if (auto* instruments = json.getProperty("instruments", juce::var()).getArray())
        {
            for (const auto& inst : *instruments)
                t.defaultInstruments.add(inst.toString());
        }
        
        // Parse forbidden
        if (auto* forbidden = json.getProperty("forbidden", juce::var()).getArray())
        {
            for (const auto& elem : *forbidden)
                t.forbiddenElements.add(elem.toString());
        }
        
        return t;
    }
};

//==============================================================================
/**
    Genre selector component with visual theme support and Role-Slot Genre Mix popover.
    
    Features:
    - Dropdown selector for all 29+ GenrePack v1 genres + Auto + user drop-ins
    - Compact Mix pill button opening Role-Slot Genre Mix popover
    - Color-coded UI based on selected genre
    - BPM range, swing amount, and hi-hat indicator
*/
class GenreSelector : public juce::Component,
                      public juce::ComboBox::Listener
{
public:
    //==============================================================================
    GenreSelector();
    ~GenreSelector() override;

    //==============================================================================
    void paint(juce::Graphics&) override;
    void resized() override;
    
    //==============================================================================
    /** Load genre templates from JSON manifest (/genres map or genre/list_packs array) */
    void loadFromJSON(const juce::String& json);
    
    /** Load all 29 built-in GenrePack v1 defaults + Auto (fallback if backend unavailable) */
    void loadDefaults();
    
    /** Get the currently selected genre ID */
    juce::String getSelectedGenreId() const;

    /** Get the display name of the currently selected genre */
    juce::String getSelectedGenreDisplayName() const;
    
    /** Get the currently selected genre template */
    const GenreTemplate* getSelectedGenre() const;
    
    /** Set the selected genre by ID */
    void setSelectedGenre(const juce::String& genreId);
    
    /** Get the theme color for the current genre */
    juce::Colour getThemeColor() const;
    
    /** Get the default BPM for the current genre */
    int getDefaultBPM() const;
    
    /** Get the BPM range for the current genre */
    std::pair<int, int> getBPMRange() const;
    
    /** Get swing amount for current genre (0.0 - 1.0) */
    float getSwingAmount() const;
    
    /** Check if current genre uses hi-hat rolls */
    bool usesHihatRolls() const;
    
    /** Get all available genre IDs */
    juce::StringArray getAvailableGenres() const;

    //==============================================================================
    // Role-Slot Genre Mix (Slice 6.5)
    bool hasActiveGenreMix() const { return genreMixActive; }
    const GenreMixRecipeSpec& getActiveGenreMix() const { return activeGenreMix; }
    juce::String getActiveGenreMixJson() const;
    juce::String getActiveMixSummaryLabel() const;
    void setActiveGenreMix(const GenreMixRecipeSpec& recipe, bool notify = true);
    void clearGenreMix(bool notify = true);
    juce::String getMixButtonText() const { return mixButton.getButtonText(); }

    /** Fired whenever the active Role-Slot Genre Mix is applied or cleared. */
    std::function<void(const GenreMixRecipeSpec&, bool active)> onGenreMixChanged;
    
    //==============================================================================
    /** Listener for genre selection changes */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void genreChanged(const juce::String& genreId, const GenreTemplate& genre) = 0;
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

private:
    //==============================================================================
    class GenreMixPopover;

    void comboBoxChanged(juce::ComboBox* comboBox) override;
    void updateInfoDisplay();
    void updateMixButtonAppearance();
    void openGenreMixPopover();
    void notifyListeners();
    static int countActiveMixSlots(const GenreMixRecipeSpec& recipe);
    
    //==============================================================================
    juce::ComboBox genreCombo;
    juce::Label genreLabel { {}, "Genre:" };
    juce::TextButton mixButton { "Mix" };
    
    // Info display
    juce::Label bpmRangeLabel;
    juce::Label swingLabel;
    juce::Label hihatLabel;
    
    // Color indicator
    juce::Component colorIndicator;
    
    // Genre templates
    std::map<juce::String, GenreTemplate> genres;
    juce::StringArray genreOrder;  // Preserves combo box item order (std::map iterates alphabetically!)
    juce::String currentGenreId = "auto";

    // Active Role-Slot Genre Mix state
    bool genreMixActive = false;
    GenreMixRecipeSpec activeGenreMix;
    
    // Listeners
    juce::ListenerList<Listener> listeners;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GenreSelector)
};
