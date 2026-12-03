/*
  ==============================================================================

    GenreSelector.cpp
    
    Genre selection component implementation with 29 built-in GenrePack v1
    defaults, live /genres + genre/list_packs ingestion, and Role-Slot Genre Mix
    popover dialog (Slice 6.5).

  ==============================================================================
*/

#include "GenreSelector.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"

//==============================================================================
class GenreSelector::GenreMixPopover : public juce::Component
{
public:
    GenreMixPopover(GenreSelector& ownerSelector,
                    const juce::StringArray& genreIds,
                    const std::map<juce::String, GenreTemplate>& genreMap,
                    const GenreMixRecipeSpec& initialRecipe,
                    bool hadActiveMix,
                    const juce::String& fallbackBaseGenre)
        : owner(ownerSelector)
    {
        titleLabel.setText("Role-Slot Genre Mix", juce::dontSendNotification);
        titleLabel.setFont(juce::Font(juce::FontOptions(13.5f, juce::Font::bold)));
        titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        addAndMakeVisible(titleLabel);

        subtitleLabel.setText("Blend groove, harmony, bass, lead, and mix targets across genres.", juce::dontSendNotification);
        subtitleLabel.setFont(juce::Font(juce::FontOptions(11.0f)));
        subtitleLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        addAndMakeVisible(subtitleLabel);

        // Collect concrete genre IDs (exclude "auto")
        for (const auto& id : genreIds)
        {
            if (id.isNotEmpty() && id != "auto")
                concreteIds.add(id);
        }
        if (concreteIds.isEmpty())
            concreteIds.add("trap");

        auto populateCombo = [this, &genreMap](juce::ComboBox& cb, bool includeBaseOption) {
            cb.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
            cb.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
            cb.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
            cb.setColour(juce::ComboBox::arrowColourId, AppColours::primaryLight);

            int itemId = 1;
            if (includeBaseOption)
                cb.addItem("(Base)", itemId++);
            for (const auto& id : concreteIds)
            {
                auto it = genreMap.find(id);
                const juce::String label = (it != genreMap.end() && it->second.displayName.isNotEmpty())
                    ? it->second.displayName
                    : id;
                cb.addItem(label, itemId++);
            }
            cb.setSelectedId(1, juce::dontSendNotification);
        };

        auto initLabel = [this](juce::Label& lbl, const juce::String& text) {
            lbl.setText(text, juce::dontSendNotification);
            lbl.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
            lbl.setColour(juce::Label::textColourId, AppColours::textPrimary);
            lbl.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(lbl);
        };

        initLabel(baseLabel, "Base Genre:");
        initLabel(rhythmLabel, "Rhythm:");
        initLabel(harmonyLabel, "Harmony:");
        initLabel(bassLabel, "Bass:");
        initLabel(leadLabel, "Lead:");
        initLabel(mixTargetsLabel, "Mix Targets:");

        populateCombo(baseCombo, false);
        populateCombo(rhythmCombo, true);
        populateCombo(harmonyCombo, true);
        populateCombo(bassCombo, true);
        populateCombo(leadCombo, true);
        populateCombo(mixTargetsCombo, true);

        addAndMakeVisible(baseCombo);
        addAndMakeVisible(rhythmCombo);
        addAndMakeVisible(harmonyCombo);
        addAndMakeVisible(bassCombo);
        addAndMakeVisible(leadCombo);
        addAndMakeVisible(mixTargetsCombo);

        const juce::String effectiveBase = (hadActiveMix && initialRecipe.baseGenre.isNotEmpty())
            ? initialRecipe.baseGenre
            : ((fallbackBaseGenre.isNotEmpty() && fallbackBaseGenre != "auto") ? fallbackBaseGenre : concreteIds[0]);

        selectGenre(baseCombo, effectiveBase, false);
        if (hadActiveMix)
        {
            selectGenre(rhythmCombo, initialRecipe.slots.rhythm, true);
            selectGenre(harmonyCombo, initialRecipe.slots.harmony, true);
            selectGenre(bassCombo, initialRecipe.slots.bass, true);
            selectGenre(leadCombo, initialRecipe.slots.lead, true);
            selectGenre(mixTargetsCombo, initialRecipe.slots.mixTargets, true);
        }

        clearBtn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        clearBtn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        clearBtn.onClick = [this]() {
            owner.clearGenreMix(true);
            dismissPopover();
        };
        addAndMakeVisible(clearBtn);

        applyBtn.setColour(juce::TextButton::buttonColourId, AppColours::primary);
        applyBtn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        applyBtn.onClick = [this]() {
            GenreMixRecipeSpec recipe;
            recipe.baseGenre = selectedGenreFrom(baseCombo, false);
            recipe.slots.rhythm = selectedGenreFrom(rhythmCombo, true);
            recipe.slots.harmony = selectedGenreFrom(harmonyCombo, true);
            recipe.slots.bass = selectedGenreFrom(bassCombo, true);
            recipe.slots.lead = selectedGenreFrom(leadCombo, true);
            recipe.slots.mixTargets = selectedGenreFrom(mixTargetsCombo, true);
            owner.setActiveGenreMix(recipe, true);
            dismissPopover();
        };
        addAndMakeVisible(applyBtn);

        setSize(320, 272);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(AppColours::surface);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(12, 10);
        titleLabel.setBounds(r.removeFromTop(20));
        subtitleLabel.setBounds(r.removeFromTop(16));
        r.removeFromTop(8);

        auto layoutRow = [&r](juce::Label& lbl, juce::ComboBox& cb) {
            auto row = r.removeFromTop(26);
            lbl.setBounds(row.removeFromLeft(92));
            row.removeFromLeft(6);
            cb.setBounds(row);
            r.removeFromTop(5);
        };

        layoutRow(baseLabel, baseCombo);
        layoutRow(rhythmLabel, rhythmCombo);
        layoutRow(harmonyLabel, harmonyCombo);
        layoutRow(bassLabel, bassCombo);
        layoutRow(leadLabel, leadCombo);
        layoutRow(mixTargetsLabel, mixTargetsCombo);

        r.removeFromTop(6);
        auto btnRow = r.removeFromBottom(28);
        applyBtn.setBounds(btnRow.removeFromRight(96));
        btnRow.removeFromRight(8);
        clearBtn.setBounds(btnRow.removeFromRight(96));
    }

private:
    void selectGenre(juce::ComboBox& cb, const juce::String& genreId, bool hasBaseOption)
    {
        if (genreId.isEmpty())
        {
            cb.setSelectedId(1, juce::dontSendNotification);
            return;
        }
        const int idx = concreteIds.indexOf(genreId);
        if (idx >= 0)
            cb.setSelectedId(idx + (hasBaseOption ? 2 : 1), juce::dontSendNotification);
    }

    juce::String selectedGenreFrom(const juce::ComboBox& cb, bool hasBaseOption) const
    {
        const int selId = cb.getSelectedId();
        if (hasBaseOption && selId <= 1)
            return {};
        const int idx = selId - (hasBaseOption ? 2 : 1);
        if (idx >= 0 && idx < concreteIds.size())
            return concreteIds[idx];
        return {};
    }

    void dismissPopover()
    {
        if (auto* callout = findParentComponentOfClass<juce::CallOutBox>())
            callout->dismiss();
    }

    GenreSelector& owner;
    juce::StringArray concreteIds;

    juce::Label titleLabel;
    juce::Label subtitleLabel;
    juce::Label baseLabel;
    juce::Label rhythmLabel;
    juce::Label harmonyLabel;
    juce::Label bassLabel;
    juce::Label leadLabel;
    juce::Label mixTargetsLabel;

    juce::ComboBox baseCombo;
    juce::ComboBox rhythmCombo;
    juce::ComboBox harmonyCombo;
    juce::ComboBox bassCombo;
    juce::ComboBox leadCombo;
    juce::ComboBox mixTargetsCombo;

    juce::TextButton clearBtn { "Clear Mix" };
    juce::TextButton applyBtn { "Apply Mix" };
};

//==============================================================================
GenreSelector::GenreSelector()
{
    // Setup genre combo box
    genreCombo.setTextWhenNothingSelected("Select Genre...");
    genreCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
    genreCombo.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
    genreCombo.setColour(juce::ComboBox::focusedOutlineColourId, AppColours::focusRing);
    genreCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    genreCombo.setColour(juce::ComboBox::arrowColourId, AppColours::primaryLight);
    genreCombo.addListener(this);
    addAndMakeVisible(genreCombo);
    
    // Setup label
    genreLabel.setJustificationType(juce::Justification::right);
    genreLabel.setFont(juce::Font(Layout::fontSizeMD, juce::Font::bold));
    genreLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(genreLabel);

    // Setup compact Mix pill button
    mixButton.setTooltip("Open Role-Slot Genre Mix composer");
    mixButton.onClick = [this]() { openGenreMixPopover(); };
    addAndMakeVisible(mixButton);
    
    // Setup info labels
    bpmRangeLabel.setFont(juce::Font(Layout::fontSizeSM));
    bpmRangeLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(bpmRangeLabel);
    
    swingLabel.setFont(juce::Font(Layout::fontSizeSM));
    swingLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(swingLabel);
    
    hihatLabel.setFont(juce::Font(Layout::fontSizeSM));
    hihatLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(hihatLabel);
    
    // Color indicator (small colored rectangle)
    addAndMakeVisible(colorIndicator);
    
    // Load all 29 built-in GenrePack v1 defaults + Auto
    loadDefaults();
    updateMixButtonAppearance();
}

GenreSelector::~GenreSelector()
{
    genreCombo.removeListener(this);
}

//==============================================================================
void GenreSelector::paint(juce::Graphics& g)
{
    auto panelBounds = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(AppColours::surface.withAlpha(0.78f));
    g.fillRoundedRectangle(panelBounds, Layout::borderRadiusMD);
    g.setColour(genreMixActive ? AppColours::accent.withAlpha(0.75f) : AppColours::borderSubtle);
    g.drawRoundedRectangle(panelBounds, Layout::borderRadiusMD, 1.0f);

    // Draw color indicator for current genre
    auto indicatorBounds = colorIndicator.getBounds().toFloat();
    if (!indicatorBounds.isEmpty())
    {
        auto color = getThemeColor();
        g.setColour(color);
        g.fillRoundedRectangle(indicatorBounds, Layout::borderRadiusSM);
        
        g.setColour(color.brighter(0.3f).withAlpha(0.85f));
        g.drawRoundedRectangle(indicatorBounds, Layout::borderRadiusSM, 1.0f);
    }
}

void GenreSelector::resized()
{
    auto bounds = getLocalBounds().reduced(Layout::paddingMD, 5);
    
    // Compact responsive top row: [Genre] [dot] [content-fitted Genre pill] [Mix pill]
    auto topRow = bounds.removeFromTop(26);
    auto bottomRow = bounds;
    
    genreLabel.setJustificationType(juce::Justification::centredLeft);
    genreLabel.setBounds(topRow.removeFromLeft(48));
    topRow.removeFromLeft(4);
    
    colorIndicator.setBounds(topRow.removeFromLeft(12).withSizeKeepingCentre(10, 10));
    topRow.removeFromLeft(6);

    const int mixBtnW = genreMixActive ? 62 : 44;
    const int gapW = 6;
    const int maxComboW = juce::jmax(76, topRow.getWidth() - mixBtnW - gapW);
    
    // Measure selected genre text so the dropdown hugs its content snugly
    const juce::String selectedText = genreCombo.getText().isNotEmpty()
        ? genreCombo.getText()
        : juce::String("Auto");
    const int textW = juce::Font(13.5f).getStringWidth(selectedText);
    const int fittedComboW = juce::jlimit(76, maxComboW, textW + 34);
    genreCombo.setBounds(topRow.removeFromLeft(fittedComboW));

    topRow.removeFromLeft(gapW);
    mixButton.setBounds(topRow.removeFromLeft(juce::jmin(mixBtnW, topRow.getWidth())).reduced(0, 1));
    
    // Bottom row - compact metadata readout
    if (bottomRow.getHeight() > 0)
    {
        bottomRow.removeFromTop(4);
        auto infoHeight = juce::jmin(16, bottomRow.getHeight());
        auto infoRow = bottomRow.removeFromTop(infoHeight);
        
        int labelWidth = infoRow.getWidth() / 3;
        bpmRangeLabel.setBounds(infoRow.removeFromLeft(labelWidth));
        swingLabel.setBounds(infoRow.removeFromLeft(labelWidth));
        hihatLabel.setBounds(infoRow);
    }
}

//==============================================================================
void GenreSelector::loadFromJSON(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isVoid())
    {
        DBG("GenreSelector: Failed to parse JSON");
        return;
    }

    // Unwrap JSON-RPC result envelope if present
    juce::var root = parsed;
    if (auto* parsedObj = parsed.getDynamicObject())
    {
        if (parsedObj->hasProperty("result") && parsedObj->getProperty("result").isObject())
            root = parsedObj->getProperty("result");
    }

    std::map<juce::String, GenreTemplate> nextGenres;
    juce::StringArray nextOrder;

    auto addGenreTemplate = [&nextGenres, &nextOrder](const GenreTemplate& tmpl) {
        if (tmpl.id.isEmpty())
            return;
        if (nextGenres.count(tmpl.id) == 0)
            nextOrder.add(tmpl.id);
        nextGenres[tmpl.id] = tmpl;
    };

    // Always ensure Auto option is available first when server omits it
    auto ensureAutoFirst = [&]() {
        if (nextGenres.count("auto") == 0)
        {
            GenreTemplate autoTmpl;
            autoTmpl.id = "auto";
            autoTmpl.displayName = "Auto";
            autoTmpl.family = "auto";
            autoTmpl.themeColor = juce::Colour(0xFF607D8B);
            autoTmpl.bpmMin = 60;
            autoTmpl.bpmMax = 180;
            autoTmpl.bpmDefault = 100;
            autoTmpl.swingAmount = 0.0f;
            autoTmpl.hihatRolls = false;
            autoTmpl.hihatDensity = "8th";
            nextGenres["auto"] = autoTmpl;
            nextOrder.insert(0, "auto");
        }
    };

    // Format 1: /genres map {"genres": {"trap": {...}, ...}}
    auto genresVar = root.getProperty("genres", juce::var());
    if (auto* genresMap = genresVar.getDynamicObject())
    {
        for (const auto& prop : genresMap->getProperties())
        {
            juce::String genreId = prop.name.toString();
            addGenreTemplate(GenreTemplate::fromJSON(genreId, prop.value));
        }
    }
    // Format 2: array under "genres" or "packs" (genre/list_packs)
    else if (auto* genresArr = genresVar.getArray())
    {
        for (const auto& item : *genresArr)
        {
            if (item.isObject())
            {
                const auto gid = item.getProperty("id", "").toString();
                addGenreTemplate(GenreTemplate::fromJSON(gid, item));
            }
        }
    }
    else if (auto* packsArr = root.getProperty("packs", juce::var()).getArray())
    {
        for (const auto& item : *packsArr)
        {
            if (item.isObject())
            {
                const auto gid = item.getProperty("id", "").toString();
                addGenreTemplate(GenreTemplate::fromJSON(gid, item));
            }
        }
    }

    if (nextGenres.empty())
        return;

    ensureAutoFirst();

    genres = std::move(nextGenres);
    genreOrder = std::move(nextOrder);
    genreCombo.clear(juce::dontSendNotification);

    int itemId = 1;
    for (const auto& id : genreOrder)
    {
        auto it = genres.find(id);
        if (it != genres.end())
            genreCombo.addItem(it->second.displayName, itemId++);
    }
    
    // Restore current selection or fallback to auto/first
    if (genres.count(currentGenreId) > 0)
    {
        setSelectedGenre(currentGenreId);
    }
    else if (genres.count("auto") > 0)
    {
        setSelectedGenre("auto");
    }
    else if (!genreOrder.isEmpty())
    {
        setSelectedGenre(genreOrder[0]);
    }
    
    updateInfoDisplay();
    resized();
    repaint();
}

void GenreSelector::loadDefaults()
{
    genres.clear();
    genreOrder.clear();
    genreCombo.clear(juce::dontSendNotification);
    
    // Hardcoded defaults matching all 29 built-in GenrePack v1 packs + Auto
    struct DefaultGenre {
        const char* id;
        const char* name;
        const char* family;
        const char* color;
        int bpmMin, bpmMax, bpmDefault;
        float swing;
        bool hihatRolls;
        const char* hihatDensity;
    };
    
    const DefaultGenre defaults[] = {
        { "auto",                  "Auto",                  "auto",            "#607D8B",  60, 180, 100, 0.00f, false, "8th"          },
        { "amapiano",              "Amapiano",              "afro_electronic", "#FF6D00", 110, 117, 114, 0.20f, false, "16th_shaker"  },
        { "tezeta_6_8",            "Tezeta 6/8",            "ethiopian",       "#2E7D32",  92, 116, 104, 0.16f, false, "ride_brushed" },
        { "dark_trap",             "Dark Trap",             "hiphop",          "#B71C1C", 132, 152, 140, 0.00f, true,  "16th"         },
        { "classic_rock",          "Classic Rock",          "rock",            "#FFA726",  88, 128, 108, 0.04f, false, "8th"          },
        { "grunge",                "Grunge",                "rock",            "#6D4C41",  84, 126, 104, 0.02f, false, "8th"          },
        { "punk_rock",             "Punk Rock",             "rock",            "#FFCA28", 140, 192, 168, 0.00f, false, "8th"          },
        { "indie_rock",            "Indie Rock",            "rock",            "#26A69A",  96, 138, 118, 0.02f, false, "8th"          },
        { "alternative_rock",      "Alternative Rock",      "rock",            "#EF5350",  92, 136, 116, 0.02f, false, "8th"          },
        { "ethio_jazz",            "Ethio-Jazz",            "ethiopian",       "#43A047",  88, 122, 105, 0.18f, false, "ride_brushed" },
        { "eskista",               "Eskista",               "ethiopian",       "#8BC34A", 110, 155, 132, 0.14f, false, "none"         },
        { "funk",                  "Funk",                  "funk",            "#FFB300", 104, 120, 112, 0.12f, false, "16th"         },
        { "g_funk",                "G-Funk (West Coast)",   "hiphop",          "#9C27B0",  86,  98,  92, 0.17f, false, "8th"          },
        { "trap",                  "Trap",                  "hiphop",          "#FF1744", 130, 165, 142, 0.00f, true,  "16th"         },
        { "trap_soul",             "Trap Soul",             "hiphop",          "#E91E63",  74, 100,  84, 0.08f, false, "8th"          },
        { "boom_bap",              "Boom Bap",              "hiphop",          "#795548",  84, 100,  92, 0.14f, false, "8th"          },
        { "drill",                 "Drill",                 "hiphop",          "#37474F", 138, 150, 144, 0.00f, true,  "16th"         },
        { "lofi",                  "Lo-Fi",                 "hiphop",          "#FF9800",  68,  94,  82, 0.16f, false, "8th"          },
        { "rnb",                   "R&B",                   "rnb_soul",        "#673AB7",  65, 104,  84, 0.10f, false, "8th"          },
        { "neo_soul",              "Neo-Soul",              "rnb_soul",        "#7E57C2",  68,  98,  88, 0.18f, false, "8th"          },
        { "jazz",                  "Jazz",                  "jazz",            "#1E88E5",  90, 172, 124, 0.24f, false, "ride_swing"   },
        { "house",                 "House",                 "electronic",      "#00BCD4", 118, 132, 124, 0.05f, false, "8th_offbeat"  },
        { "afrobeats",             "Afrobeats",             "afro_electronic", "#FB8C00",  98, 118, 106, 0.14f, false, "16th_shaker"  },
        { "pop",                   "Pop",                   "pop",             "#EC407A",  98, 130, 116, 0.02f, false, "8th"          },
        { "rock",                  "Rock",                  "rock",            "#FF7043",  92, 142, 112, 0.02f, false, "8th"          },
        { "west_coast",            "West Coast",            "hiphop",          "#8E24AA",  86, 104,  94, 0.16f, false, "8th"          },
        { "ethiopian",             "Ethiopian",             "ethiopian",       "#388E3C",  88, 136, 112, 0.14f, false, "none"         },
        { "ethiopian_traditional", "Ethiopian Traditional", "ethiopian",       "#4CAF50",  80, 130, 108, 0.12f, false, "none"         },
        { "cinematic",             "Cinematic",             "orchestral",      "#5C6BC0",  60, 128,  84, 0.00f, false, "none"         },
        { "classical",             "Classical",             "orchestral",      "#8D6E63",  56, 152,  96, 0.00f, false, "none"         },
        { "ambient",               "Ambient",               "orchestral",      "#26C6DA",  52,  86,  68, 0.00f, false, "none"         },
    };
    
    int itemId = 1;
    for (const auto& d : defaults)
    {
        GenreTemplate t;
        t.id = d.id;
        t.displayName = d.name;
        t.family = d.family;
        t.source = "builtin";
        t.themeColor = GenreTemplate::parseColorString(d.color);
        t.bpmMin = d.bpmMin;
        t.bpmMax = d.bpmMax;
        t.bpmDefault = d.bpmDefault;
        t.swingAmount = d.swing;
        t.hihatRolls = d.hihatRolls;
        t.hihatDensity = d.hihatDensity;
        
        genres[t.id] = t;
        genreOrder.add(t.id);  // Preserve insertion order for combo box mapping
        genreCombo.addItem(t.displayName, itemId++);
    }
    
    // Select Auto as default - let AI determine genre from prompt
    setSelectedGenre("auto");
}

//==============================================================================
juce::String GenreSelector::getSelectedGenreId() const
{
    return currentGenreId;
}

juce::String GenreSelector::getSelectedGenreDisplayName() const
{
    if (auto* tmpl = getSelectedGenre())
        return tmpl->displayName;
    return currentGenreId;
}

const GenreTemplate* GenreSelector::getSelectedGenre() const
{
    auto it = genres.find(currentGenreId);
    return (it != genres.end()) ? &it->second : nullptr;
}

void GenreSelector::setSelectedGenre(const juce::String& genreId)
{
    if (genres.count(genreId) == 0)
        return;
    
    currentGenreId = genreId;
    
    // Find the combo box item using genreOrder (preserves insertion order)
    int index = genreOrder.indexOf(genreId);
    if (index >= 0)
    {
        genreCombo.setSelectedId(index + 1, juce::dontSendNotification);  // ComboBox IDs are 1-based
    }
    
    updateInfoDisplay();
    resized();
    repaint();
}

juce::Colour GenreSelector::getThemeColor() const
{
    if (auto* tmpl = getSelectedGenre())
        return tmpl->themeColor;
    return juce::Colour(0xFF808080);
}

int GenreSelector::getDefaultBPM() const
{
    if (auto* tmpl = getSelectedGenre())
        return tmpl->bpmDefault;
    return 120;
}

std::pair<int, int> GenreSelector::getBPMRange() const
{
    if (auto* tmpl = getSelectedGenre())
        return { tmpl->bpmMin, tmpl->bpmMax };
    return { 60, 180 };
}

float GenreSelector::getSwingAmount() const
{
    if (auto* tmpl = getSelectedGenre())
        return tmpl->swingAmount;
    return 0.0f;
}

bool GenreSelector::usesHihatRolls() const
{
    if (auto* tmpl = getSelectedGenre())
        return tmpl->hihatRolls;
    return false;
}

juce::StringArray GenreSelector::getAvailableGenres() const
{
    juce::StringArray result;
    for (const auto& id : genreOrder)
    {
        if (genres.count(id) > 0)
            result.add(id);
    }
    return result;
}

//==============================================================================
juce::String GenreSelector::getActiveGenreMixJson() const
{
    if (!genreMixActive)
        return {};
    return juce::JSON::toString(activeGenreMix.toVar(1), true);
}

juce::String GenreSelector::getActiveMixSummaryLabel() const
{
    if (!genreMixActive)
        return {};
    auto labelForId = [this](const juce::String& id) -> juce::String {
        auto it = genres.find(id);
        if (it != genres.end() && it->second.displayName.isNotEmpty())
            return it->second.displayName;
        return id;
    };
    juce::StringArray parts;
    if (activeGenreMix.baseGenre.isNotEmpty())
        parts.add(labelForId(activeGenreMix.baseGenre));
    if (activeGenreMix.slots.rhythm.isNotEmpty())
        parts.add(labelForId(activeGenreMix.slots.rhythm) + " rhythm");
    if (activeGenreMix.slots.harmony.isNotEmpty())
        parts.add(labelForId(activeGenreMix.slots.harmony) + " harmony");
    if (activeGenreMix.slots.bass.isNotEmpty())
        parts.add(labelForId(activeGenreMix.slots.bass) + " bass");
    if (activeGenreMix.slots.lead.isNotEmpty())
        parts.add(labelForId(activeGenreMix.slots.lead) + " lead");
    if (parts.size() <= 1)
        return parts.isEmpty() ? juce::String() : (parts[0] + " mix");
    return parts.joinIntoString(" + ") + " mix";
}

void GenreSelector::setActiveGenreMix(const GenreMixRecipeSpec& recipe, bool notify)
{
    GenreMixRecipeSpec normalized = recipe;
    if (normalized.baseGenre.isEmpty() || normalized.baseGenre == "auto")
    {
        normalized.baseGenre = (currentGenreId.isNotEmpty() && currentGenreId != "auto")
            ? currentGenreId
            : juce::String("trap");
    }

    activeGenreMix = std::move(normalized);
    genreMixActive = true;

    if (genres.count(activeGenreMix.baseGenre) > 0 && currentGenreId != activeGenreMix.baseGenre)
        setSelectedGenre(activeGenreMix.baseGenre);

    updateMixButtonAppearance();
    updateInfoDisplay();
    resized();
    repaint();

    if (notify && onGenreMixChanged)
        onGenreMixChanged(activeGenreMix, true);
}

void GenreSelector::clearGenreMix(bool notify)
{
    const bool wasActive = genreMixActive;
    genreMixActive = false;
    activeGenreMix = GenreMixRecipeSpec{};

    updateMixButtonAppearance();
    updateInfoDisplay();
    resized();
    repaint();

    if (notify && wasActive && onGenreMixChanged)
        onGenreMixChanged(activeGenreMix, false);
}

int GenreSelector::countActiveMixSlots(const GenreMixRecipeSpec& recipe)
{
    int count = 0;
    if (recipe.slots.rhythm.isNotEmpty()) ++count;
    if (recipe.slots.harmony.isNotEmpty()) ++count;
    if (recipe.slots.bass.isNotEmpty()) ++count;
    if (recipe.slots.lead.isNotEmpty()) ++count;
    if (recipe.slots.form.isNotEmpty()) ++count;
    if (recipe.slots.mixTargets.isNotEmpty()) ++count;
    return count;
}

void GenreSelector::updateMixButtonAppearance()
{
    if (genreMixActive)
    {
        const int slotCount = countActiveMixSlots(activeGenreMix);
        mixButton.setButtonText(slotCount > 0 ? ("Mix (" + juce::String(slotCount) + ")") : "Mix*");
        mixButton.setColour(juce::TextButton::buttonColourId, AppColours::accent);
        mixButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);

        juce::StringArray parts;
        parts.add("Base: " + activeGenreMix.baseGenre);
        if (activeGenreMix.slots.rhythm.isNotEmpty())
            parts.add("Rhythm: " + activeGenreMix.slots.rhythm);
        if (activeGenreMix.slots.harmony.isNotEmpty())
            parts.add("Harmony: " + activeGenreMix.slots.harmony);
        if (activeGenreMix.slots.bass.isNotEmpty())
            parts.add("Bass: " + activeGenreMix.slots.bass);
        if (activeGenreMix.slots.lead.isNotEmpty())
            parts.add("Lead: " + activeGenreMix.slots.lead);
        if (activeGenreMix.slots.mixTargets.isNotEmpty())
            parts.add("Mix: " + activeGenreMix.slots.mixTargets);
        mixButton.setTooltip("Active Role-Slot Mix | " + parts.joinIntoString(" | "));
    }
    else
    {
        mixButton.setButtonText("Mix");
        mixButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        mixButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        mixButton.setTooltip("Open Role-Slot Genre Mix composer");
    }
}

void GenreSelector::openGenreMixPopover()
{
    auto content = std::make_unique<GenreMixPopover>(
        *this, genreOrder, genres, activeGenreMix, genreMixActive, currentGenreId);
    auto* topLevel = getTopLevelComponent();
    if (topLevel != nullptr)
    {
        const auto targetArea = topLevel->getLocalArea(this, mixButton.getBounds());
        juce::CallOutBox::launchAsynchronously(std::move(content), targetArea, topLevel);
    }
    else
    {
        juce::CallOutBox::launchAsynchronously(std::move(content), mixButton.getScreenBounds(), nullptr);
    }
}

//==============================================================================
void GenreSelector::addListener(Listener* listener)
{
    listeners.add(listener);
}

void GenreSelector::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
void GenreSelector::comboBoxChanged(juce::ComboBox* comboBox)
{
    if (comboBox != &genreCombo)
        return;
    
    int selectedId = genreCombo.getSelectedId();
    
    // Use genreOrder vector (preserves insertion order) instead of iterating std::map (alphabetical)
    int index = selectedId - 1;  // ComboBox IDs are 1-based
    if (index >= 0 && index < genreOrder.size())
    {
        currentGenreId = genreOrder[index];
        DBG("GenreSelector: Selected index " + juce::String(index) + " -> genre: " + currentGenreId);
    }
    
    updateInfoDisplay();
    resized();
    notifyListeners();
    repaint();
}

void GenreSelector::updateInfoDisplay()
{
    auto* tmpl = getSelectedGenre();
    if (!tmpl)
    {
        bpmRangeLabel.setText("", juce::dontSendNotification);
        swingLabel.setText("", juce::dontSendNotification);
        hihatLabel.setText("", juce::dontSendNotification);
        return;
    }
    
    // BPM range
    bpmRangeLabel.setText(
        juce::String::formatted("BPM: %d-%d", tmpl->bpmMin, tmpl->bpmMax),
        juce::dontSendNotification);
    
    // Swing
    if (tmpl->swingAmount > 0.0f)
    {
        swingLabel.setText(
            juce::String::formatted("Swing: %.0f%%", tmpl->swingAmount * 100.0f),
            juce::dontSendNotification);
    }
    else
    {
        swingLabel.setText("No swing", juce::dontSendNotification);
    }
    
    // Hi-hat / active mix indicator (compact without crowding normal mode)
    if (genreMixActive)
    {
        const int slotCount = countActiveMixSlots(activeGenreMix);
        hihatLabel.setText("Mix: " + activeGenreMix.baseGenre + " (+" + juce::String(slotCount) + ")",
                           juce::dontSendNotification);
        hihatLabel.setColour(juce::Label::textColourId, AppColours::accent);
    }
    else
    {
        hihatLabel.setText(
            tmpl->hihatRolls ? "16th HH rolls" : ("HH: " + tmpl->hihatDensity),
            juce::dontSendNotification);
        hihatLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    }
}

void GenreSelector::notifyListeners()
{
    auto* tmpl = getSelectedGenre();
    if (tmpl)
    {
        listeners.call([this, tmpl](Listener& l) {
            l.genreChanged(currentGenreId, *tmpl);
        });
    }
}
