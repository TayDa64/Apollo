/*
  ==============================================================================

    TrackDeviceStrip.cpp

    Implementation of the Ableton Live 13-inspired inline horizontal Track
    Device Strip with Slot 0 inspector host, compact/expanded inline FX cards,
    micro-rotary controls, scientific tooltips, and contextual '+' insert menu.

    Pure ASCII source (MSVC-safe).

  ==============================================================================
*/

#include "TrackDeviceStrip.h"
#include "AudioStemInspector.h"
#include "Theme/ColourScheme.h"
#include "Theme/ScientificNomenclature.h"

#include <algorithm>
#include <cmath>

namespace UI
{

namespace
{
struct InlineControlSpec
{
    juce::String label;
    juce::String paramKey;
    juce::String suffix;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    float defaultVal = 0.0f;
    int decimals = 1;
    juce::String tooltip;
    bool isToggle = false;
    bool isCycle = false;
    juce::StringArray cycleLabels;
};

juce::String normalizeInlineFxType(const juce::String& rawType)
{
    const auto t = rawType.trim().toLowerCase();
    if (t == "clip" || t == "clipper") return "clipper";
    if (t == "tran" || t == "transient" || t == "transient_shaper") return "transient";
    if (t == "ms" || t == "m/s" || t == "midside" || t == "mid_side") return "ms";
    if (t == "multiband" || t == "xover" || t == "mb") return "multiband";
    if (t == "equalizer" || t == "eq") return "eq";
    if (t == "comp" || t == "compressor") return "compressor";
    if (t == "rev" || t == "reverb") return "reverb";
    if (t == "dly" || t == "delay") return "delay";
    if (t == "sat" || t == "saturation" || t == "distortion") return "saturation";
    if (t == "lim" || t == "limiter") return "limiter";
    if (t == "chr" || t == "chorus") return "chorus";
    if (t == "flt" || t == "filter") return "filter";
    return t;
}

juce::String routingText(int mode)
{
    if (mode == 1) return "M";
    if (mode == 2) return "S";
    return "ST";
}

juce::String formatInlineValue(float val, const InlineControlSpec& spec)
{
    if (spec.isToggle)
    {
        if (spec.cycleLabels.size() >= 2)
            return val >= 0.5f ? spec.cycleLabels[1] : spec.cycleLabels[0];
        return val >= 0.5f ? "ON" : "OFF";
    }
    if (spec.isCycle && !spec.cycleLabels.isEmpty())
    {
        const int idx = juce::jlimit(0, spec.cycleLabels.size() - 1, (int)std::round(val));
        return spec.cycleLabels[idx];
    }
    if (spec.paramKey == "xover_hz" && val < 40.0f)
        return "OFF";
    if (spec.suffix == " Hz" && val >= 1000.0f)
        return juce::String(val / 1000.0f, 1) + "k";
    if (spec.suffix == "%")
        return juce::String((int)std::round(val * 100.0f)) + "%";
    if (spec.suffix == "%raw")
        return juce::String((int)std::round(val)) + "%";
    if (spec.suffix == ":1")
        return juce::String(val, 1) + ":1";
    if ((spec.suffix == " dB" || spec.suffix == " dBFS") && val > 0.05f)
        return "+" + juce::String(val, spec.decimals);
    return juce::String(val, spec.decimals);
}

std::vector<InlineControlSpec> getInlineSpecsForType(const juce::String& rawType)
{
    using namespace SciTerms;
    const auto type = normalizeInlineFxType(rawType);

    if (type == "clipper")
    {
        return {
            { "DRV dB",   "drive_db",   " dB",   0.0f,  24.0f,  0.0f, 1, tooltipFor("drive_db"), false, false, {} },
            { "CEIL",     "ceiling_db", " dBFS", -18.0f, 0.0f, -0.3f, 1, tooltipFor("ceiling_db"), false, false, {} },
            { "KNEE %",   "knee",       "%",     0.0f,   1.0f, 0.35f, 0, tooltipFor("knee"), false, false, {} },
            { symDelta(), "delta",      "",      0.0f,   1.0f,  0.0f, 0, tooltipFor("delta_mode"), true, false, { "OFF", symDelta() } }
        };
    }
    if (type == "transient")
    {
        return {
            { "ATK dB",  "attack_db",      " dB", -18.0f,  18.0f,  0.0f, 1, tooltipFor("attack_db"), false, false, {} },
            { "SUS dB",  "sustain_db",     " dB", -18.0f,  18.0f,  0.0f, 1, tooltipFor("sustain_db"), false, false, {} },
            { "SENS ms", "sensitivity_ms", " ms",   1.0f,  30.0f, 15.0f, 0, tooltipFor("sensitivity_ms"), false, false, {} },
            { "SC Hz",   "sc_hpf_hz",      " Hz",  20.0f, 500.0f, 20.0f, 0, tooltipFor("sc_hpf_hz"), false, false, {} }
        };
    }
    if (type == "ms")
    {
        return {
            { "WID %",   "width",     "%",    0.0f,   2.0f, 1.0f, 0, tooltipFor("width"), false, false, {} },
            { "MID dB",  "mid_gain",  " dB", -12.0f, 12.0f, 0.0f, 1, tooltipFor("mid_gain"), false, false, {} },
            { "SIDE dB", "side_gain", " dB", -12.0f, 12.0f, 0.0f, 1, tooltipFor("side_gain"), false, false, {} },
            { "XOVER",   "xover_hz",  " Hz",  0.0f, 500.0f, 0.0f, 0, "Bass-mono crossover (OFF or 40 to 500 Hz): keeps low frequencies centered.", false, false, {} }
        };
    }
    if (type == "multiband")
    {
        return {
            { "LO dB",  "low_gain_db",  " dB", -18.0f, 12.0f, 0.0f, 1, "Low band output gain (-18 to +12 dB) below XLO Hz.", false, false, {} },
            { "MID dB", "mid_gain_db",  " dB", -18.0f, 12.0f, 0.0f, 1, "Mid band output gain (-18 to +12 dB) between XLO and XHI Hz.", false, false, {} },
            { "HI dB",  "high_gain_db", " dB", -18.0f, 12.0f, 0.0f, 1, "High band output gain (-18 to +12 dB) above XHI Hz.", false, false, {} },
            { "SOLO",   "band_solo",    "",      0.0f,  3.0f, 0.0f, 0, "Audition a single crossover band: ALL, LO, MID, or HI.", false, true, { "ALL", "LO", "MID", "HI" } }
        };
    }
    if (type == "eq")
    {
        return {
            { "LO dB",  "low_gain",  " dB", -12.0f,  12.0f,   0.0f, 1, "Low shelf equalizer gain (-12 to +12 dB).", false, false, {} },
            { "MID dB", "mid_gain",  " dB", -12.0f,  12.0f,   0.0f, 1, "Midrange peaking equalizer gain (-12 to +12 dB).", false, false, {} },
            { "HI dB",  "high_gain", " dB", -12.0f,  12.0f,   0.0f, 1, "High shelf equalizer gain (-12 to +12 dB).", false, false, {} },
            { "Fc LO",  "low_freq",  " Hz",  50.0f, 500.0f, 180.0f, 0, "Low shelf corner frequency (50 to 500 Hz).", false, false, {} }
        };
    }
    if (type == "compressor")
    {
        return {
            { "THR dB", "threshold", " dB", -60.0f,   0.0f, -18.0f, 1, "Compressor threshold (-60 to 0 dB).", false, false, {} },
            { "RAT",    "ratio",     ":1",    1.0f,  20.0f,   4.0f, 1, "Compression ratio (1:1 to 20:1).", false, false, {} },
            { "ATK ms", "attack",    " ms",   0.5f, 100.0f,  12.0f, 1, "Compressor attack time in milliseconds.", false, false, {} },
            { "MKUP",   "makeup",    " dB",   0.0f,  24.0f,   2.0f, 1, "Post-compression makeup gain (0 to +24 dB).", false, false, {} }
        };
    }
    if (type == "limiter")
    {
        return {
            { "CEIL",   "ceiling", " dBFS", -12.0f,   0.0f, -1.0f, 1, tooltipFor("ceiling_db"), false, false, {} },
            { "REL ms", "release", " ms",    10.0f, 500.0f, 80.0f, 0, "Brickwall limiter release recovery time.", false, false, {} },
            { "GAIN",   "gain",    " dB",     0.0f,  18.0f,  2.0f, 1, "Pre-limiter input drive gain for loudness.", false, false, {} }
        };
    }
    if (type == "saturation")
    {
        return {
            { "DRV %",  "drive",  "%raw", 0.0f, 100.0f, 35.0f, 0, "Analog tape/tube harmonic saturation drive.", false, false, {} },
            { "TONE %", "tone",   "%",    0.0f,   1.0f,  0.5f, 0, "Post-saturation tilt tone balance.", false, false, {} },
            { "OUT dB", "output", " dB", -12.0f, 12.0f,  0.0f, 1, "Post-saturation output trim level.", false, false, {} },
            { "MIX %",  "mix",    "%",    0.0f,   1.0f,  0.5f, 0, "Dry/wet parallel saturation blend.", false, false, {} }
        };
    }
    if (type == "reverb")
    {
        return {
            { "SIZE %", "room_size", "%",   0.0f,  1.0f, 0.55f, 0, "Reverb room size and reflection density.", false, false, {} },
            { "DEC s",  "decay",     " s",  0.2f, 10.0f,  2.2f, 1, "Reverb tail decay duration in seconds.", false, false, {} },
            { "DAMP %", "damping",   "%",   0.0f,  1.0f, 0.45f, 0, "High-frequency absorption in the reverb tail.", false, false, {} },
            { "MIX %",  "mix",       "%",   0.0f,  1.0f, 0.28f, 0, "Dry/wet stereo reverb blend.", false, false, {} }
        };
    }
    if (type == "delay")
    {
        return {
            { "TIME",  "time_ms",  " ms", 20.0f, 1200.0f, 280.0f, 0, "Stereo delay echo time in milliseconds.", false, false, {} },
            { "FB %",  "feedback", "%",    0.0f,    0.92f, 0.38f, 0, "Delay feedback regeneration amount.", false, false, {} },
            { "HPF",   "hp_freq",  " Hz", 20.0f, 2000.0f, 160.0f, 0, "Wet delay high-pass filter cutoff.", false, false, {} },
            { "MIX %", "mix",      "%",    0.0f,    1.0f,  0.30f, 0, "Dry/wet stereo delay blend.", false, false, {} }
        };
    }
    if (type == "chorus")
    {
        return {
            { "LFO Hz", "rate",  " Hz", 0.1f, 6.0f, 1.2f, 1, "Stereo chorus modulation LFO rate in Hz.", false, false, {} },
            { "DEP %",  "depth", "%",   0.0f, 1.0f, 0.45f, 0, "Stereo chorus pitch-modulation depth.", false, false, {} },
            { "MIX %",  "mix",   "%",   0.0f, 1.0f, 0.35f, 0, "Dry/wet stereo chorus blend.", false, false, {} }
        };
    }

    return {
        { "Fc %",  "cutoff",    "%", 0.05f, 1.0f,  0.7f,  0, "Insert resonant filter cutoff frequency.", false, false, {} },
        { "Q",     "resonance", "%", 0.0f,  0.95f, 0.25f, 0, "Insert filter resonance peak emphasis.", false, false, {} },
        { "MIX %", "mix",       "%", 0.0f,  1.0f,  1.0f,  0, "Dry/wet filter blend.", false, false, {} }
    };
}

bool checkChildrenNonOverlapping(const juce::Component& parent) noexcept
{
    const auto parentBounds = parent.getLocalBounds();
    const int n = parent.getNumChildComponents();
    for (int i = 0; i < n; ++i)
    {
        const auto* a = parent.getChildComponent(i);
        if (a == nullptr || !a->isVisible() || a->getBounds().isEmpty())
            continue;

        const auto ra = a->getBounds();
        if (!parentBounds.contains(ra))
            return false;

        for (int j = i + 1; j < n; ++j)
        {
            const auto* b = parent.getChildComponent(j);
            if (b == nullptr || !b->isVisible() || b->getBounds().isEmpty())
                continue;
            if (ra.intersects(b->getBounds()))
                return false;
        }
    }
    return true;
}

bool checkInteractiveTooltips(const juce::Component& root, const juce::Component* skipSubtree) noexcept
{
    if (&root == skipSubtree)
        return true;

    const bool isInteractive = (dynamic_cast<const juce::Button*>(&root) != nullptr)
                            || (dynamic_cast<const juce::Slider*>(&root) != nullptr)
                            || (dynamic_cast<const juce::ComboBox*>(&root) != nullptr);
    if (isInteractive)
    {
        auto* tipClient = dynamic_cast<juce::TooltipClient*>(const_cast<juce::Component*>(&root));
        if (tipClient == nullptr || tipClient->getTooltip().trim().isEmpty())
            return false;
    }

    const int n = root.getNumChildComponents();
    for (int i = 0; i < n; ++i)
    {
        const auto* child = root.getChildComponent(i);
        if (child != nullptr && !checkInteractiveTooltips(*child, skipSubtree))
            return false;
    }
    return true;
}

} // namespace

//==============================================================================
// CompactBusCard - built-in Slot 0 card when inspecting Master / Drums / Bass / Melodic
//==============================================================================
class TrackDeviceStrip::CompactBusCard : public juce::Component
{
public:
    CompactBusCard() = default;

    void setBusInfo(const juce::String& name, juce::Colour accent, int activeFxCount, int totalFxCount)
    {
        busName = name;
        busAccent = accent;
        enabledCount = activeFxCount;
        totalCount = totalFxCount;
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(1.0f);
        g.setColour(AppColours::mpcControlBg);
        g.fillRoundedRectangle(b, 5.0f);
        g.setColour(busAccent.withAlpha(0.75f));
        g.fillRoundedRectangle(b.getX() + 1.0f, b.getY() + 1.0f, b.getWidth() - 2.0f, 3.0f, 1.5f);
        g.setColour(AppColours::border);
        g.drawRoundedRectangle(b, 5.0f, 1.0f);

        auto inner = getLocalBounds().reduced(8, 8);
        auto topRow = inner.removeFromTop(18);
        auto badge = topRow.removeFromLeft(36).toFloat();
        g.setColour(busAccent.withAlpha(0.24f));
        g.fillRoundedRectangle(badge, 3.0f);
        g.setColour(busAccent.brighter(0.25f));
        g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        g.drawText("BUS", badge, juce::Justification::centred);

        topRow.removeFromLeft(6);
        g.setColour(AppColours::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawFittedText(busName, topRow, juce::Justification::centredLeft, 1);

        inner.removeFromTop(6);
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(10.5f)));
        const juce::String statusLine = (totalCount > 0)
            ? (juce::String(enabledCount) + " / " + juce::String(totalCount) + " active inserts")
            : juce::String("No bus inserts - click '+'");
        g.drawFittedText(statusLine, inner.removeFromTop(18), juce::Justification::centredLeft, 1);

        g.setColour(AppColours::textDisabled);
        g.setFont(juce::Font(juce::FontOptions(9.5f)));
        g.drawFittedText("Signal flow " + SciTerms::symArrow() + " Inline FX",
                         inner.removeFromBottom(16), juce::Justification::centredLeft, 1);
    }

private:
    juce::String busName = "Master Bus";
    juce::Colour busAccent = AppColours::primary;
    int enabledCount = 0;
    int totalCount = 0;
};

//==============================================================================
// InlineFxCard - Compact (76x90) or Expanded (210x90) inline FX slot card
//==============================================================================
class TrackDeviceStrip::InlineFxCard : public juce::Component
{
public:
    InlineFxCard(const FXUnit& unit, bool isExpanded)
        : fxUnit(unit), expanded(isExpanded)
    {
        routingButton.setTooltip("Per-slot stereo routing: ST (Stereo), M (Mid-only center), or S (Side-only stereo difference).");
        routingButton.onClick = [this]() {
            const int next = (getRoutingMode() + 1) % 3;
            fxUnit.parameters["routing"] = (float)next;
            updateRoutingStyle();
            repaint();
            juce::Component::SafePointer<InlineFxCard> safeCard(this);
            if (safeCard != nullptr && safeCard->onRoutingChanged)
                safeCard->onRoutingChanged(next);
        };
        updateRoutingStyle();
        addAndMakeVisible(routingButton);

        bypassButton.setClickingTogglesState(true);
        bypassButton.setToggleState(fxUnit.enabled, juce::dontSendNotification);
        bypassButton.setTooltip("Toggle this FX module active (ON) or bypassed (BYP).");
        bypassButton.onClick = [this]() {
            const bool enabled = bypassButton.getToggleState();
            fxUnit.enabled = enabled;
            updateBypassStyle();
            repaint();
            juce::Component::SafePointer<InlineFxCard> safeCard(this);
            if (safeCard != nullptr && safeCard->onBypassToggled)
                safeCard->onBypassToggled(enabled);
        };
        updateBypassStyle();
        addAndMakeVisible(bypassButton);

        removeButton.setButtonText("x");
        removeButton.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
        removeButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        removeButton.setTooltip("Remove this FX module from the signal chain.");
        removeButton.onClick = [this]() {
            juce::Component::SafePointer<InlineFxCard> safeCard(this);
            if (safeCard != nullptr && safeCard->onRemoveClicked)
                safeCard->onRemoveClicked();
        };
        addAndMakeVisible(removeButton);

        if (expanded)
            buildExpandedControls();
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(1.0f);
        const juce::Colour accent = FXChainPanel::getAccentColourForFxType(fxUnit.type);
        const juce::Colour activeAccent = fxUnit.enabled ? accent : accent.withAlpha(0.32f);

        g.setColour(fxUnit.enabled
                        ? AppColours::surfaceAlt.interpolatedWith(accent, expanded ? 0.14f : 0.08f)
                        : AppColours::surface.darker(0.22f));
        g.fillRoundedRectangle(b, 5.0f);

        // 3 px top type-color bar
        g.setColour(activeAccent);
        g.fillRoundedRectangle(b.getX() + 1.0f, b.getY() + 1.0f, b.getWidth() - 2.0f, 3.0f, 1.5f);

        // Border
        g.setColour(expanded ? activeAccent : (fxUnit.enabled ? activeAccent.withAlpha(0.45f) : AppColours::border));
        g.drawRoundedRectangle(b, 5.0f, expanded ? 1.5f : 1.0f);

        const juce::String code = FXChainPanel::getShortCodeForFxType(fxUnit.type);
        if (expanded)
        {
            // Header code label left of utility buttons
            auto titleArea = juce::Rectangle<int>(7, 6, 100, 15);
            g.setColour(fxUnit.enabled ? AppColours::textPrimary : AppColours::textDisabled);
            g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            g.drawFittedText(code, titleArea, juce::Justification::centredLeft, 1);
        }
        else
        {
            // Compact card center: vector icon + scientific short code
            auto iconArea = juce::Rectangle<float>(12.0f, 25.0f, (float)getWidth() - 24.0f, 18.0f);
            FXChainPanel::drawFxTypeIcon(g, fxUnit.type, iconArea,
                                         fxUnit.enabled ? accent.brighter(0.25f) : AppColours::textDisabled);

            auto codeArea = juce::Rectangle<int>(4, 46, getWidth() - 8, 18);
            g.setColour(fxUnit.enabled ? AppColours::textPrimary : AppColours::textDisabled);
            g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            g.drawFittedText(code, codeArea, juce::Justification::centred, 1);
        }
    }

    void resized() override
    {
        const int w = getWidth();
        const int h = getHeight();
        if (!expanded)
        {
            routingButton.setBounds(4, 7, 24, 15);
            removeButton.setBounds(w - 20, 7, 16, 15);
            bypassButton.setBounds(8, h - 21, w - 16, 16);
            return;
        }

        // Expanded card (210 x 90)
        removeButton.setBounds(w - 24, 6, 20, 15);
        bypassButton.setBounds(w - 64, 6, 36, 15);
        routingButton.setBounds(w - 94, 6, 26, 15);

        const int count = controlWidgets.size();
        if (count == 0)
            return;

        auto body = juce::Rectangle<int>(4, 23, w - 8, h - 26);
        const int colW = body.getWidth() / count;
        for (int i = 0; i < count; ++i)
        {
            auto col = juce::Rectangle<int>(body.getX() + i * colW, body.getY(), colW, body.getHeight()).reduced(1, 0);
            nameLabels[i]->setBounds(col.removeFromTop(12));
            valueLabels[i]->setBounds(col.removeFromBottom(13));
            if (specs[(size_t)i].isToggle || specs[(size_t)i].isCycle)
            {
                const int bw = juce::jlimit(30, 42, col.getWidth() - 2);
                const int bh = juce::jlimit(18, 24, col.getHeight() - 4);
                controlWidgets[i]->setBounds(col.withSizeKeepingCentre(bw, bh));
            }
            else
            {
                const int side = juce::jmin(32, juce::jmin(col.getWidth(), col.getHeight()));
                controlWidgets[i]->setBounds(col.withSizeKeepingCentre(side, side));
            }
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        if (e.mods.isLeftButtonDown() && onCardClicked)
            onCardClicked();
    }

    const juce::String& getUnitId() const noexcept { return fxUnit.id; }
    const juce::String& getUnitType() const noexcept { return fxUnit.type; }
    bool isExpanded() const noexcept { return expanded; }

    bool isAnyKnobDragging() const noexcept
    {
        for (bool d : knobDragging)
            if (d)
                return true;
        return false;
    }

    void updateUnitInPlace(const FXUnit& unit)
    {
        fxUnit = unit;
        bypassButton.setToggleState(fxUnit.enabled, juce::dontSendNotification);
        updateBypassStyle();
        updateRoutingStyle();

        if (expanded)
        {
            const juce::Colour accent = FXChainPanel::getAccentColourForFxType(fxUnit.type);
            for (size_t i = 0; i < specs.size() && (int)i < controlWidgets.size(); ++i)
            {
                const auto& spec = specs[i];
                const float val = readParam(spec.paramKey, spec.defaultVal);
                fxUnit.parameters[spec.paramKey] = val;

                if (spec.isToggle)
                {
                    if (auto* btn = dynamic_cast<juce::TextButton*>(controlWidgets[(int)i]))
                    {
                        const auto txt = formatInlineValue(val, spec);
                        btn->setToggleState(val >= 0.5f, juce::dontSendNotification);
                        btn->setButtonText(txt);
                        if ((int)i < valueLabels.size())
                            valueLabels[(int)i]->setText(txt, juce::dontSendNotification);
                    }
                }
                else if (spec.isCycle)
                {
                    if (auto* btn = dynamic_cast<juce::TextButton*>(controlWidgets[(int)i]))
                    {
                        const int cur = (int)std::round(val);
                        const auto txt = formatInlineValue(val, spec);
                        btn->setButtonText(txt);
                        btn->setColour(juce::TextButton::buttonColourId,
                                       cur > 0 ? accent.withAlpha(0.38f) : AppColours::mpcControlRaised);
                        btn->setColour(juce::TextButton::textColourOffId,
                                       cur > 0 ? accent.brighter(0.28f) : AppColours::textPrimary);
                        if ((int)i < valueLabels.size())
                            valueLabels[(int)i]->setText(txt, juce::dontSendNotification);
                    }
                }
                else
                {
                    const bool isDragging = (i < knobDragging.size()) && knobDragging[i];
                    if (!isDragging)
                    {
                        if (auto* knob = dynamic_cast<juce::Slider*>(controlWidgets[(int)i]))
                        {
                            knob->setValue(val, juce::dontSendNotification);
                            if ((int)i < valueLabels.size())
                                valueLabels[(int)i]->setText(formatInlineValue(val, spec), juce::dontSendNotification);
                        }
                    }
                }
            }
        }

        repaint();
    }

    std::function<void()> onCardClicked;
    std::function<void(bool enabled)> onBypassToggled;
    std::function<void(int routingMode)> onRoutingChanged;
    std::function<void()> onRemoveClicked;
    std::function<void(const juce::String& paramKey, float value)> onParamLiveChanged;
    std::function<void(const juce::String& paramKey, float value)> onParamCommitted;
    std::function<void()> onCardDragEnded;

private:
    int getRoutingMode() const noexcept
    {
        auto it = fxUnit.parameters.find("routing");
        if (it == fxUnit.parameters.end())
            return 0;
        return juce::jlimit(0, 2, (int)std::round(it->second));
    }

    float readParam(const juce::String& key, float fallback) const
    {
        auto it = fxUnit.parameters.find(key);
        if (it != fxUnit.parameters.end())
            return it->second;
        if (key == "delta")
        {
            auto alt = fxUnit.parameters.find("delta_mode");
            if (alt != fxUnit.parameters.end())
                return alt->second;
        }
        return fallback;
    }

    void updateRoutingStyle()
    {
        const int mode = getRoutingMode();
        routingButton.setButtonText(routingText(mode));
        const juce::Colour msAccent(SciTerms::Accents::kMs);
        if (mode == 0)
        {
            routingButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.darker(0.12f));
            routingButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        }
        else
        {
            routingButton.setColour(juce::TextButton::buttonColourId, msAccent.withAlpha(0.30f));
            routingButton.setColour(juce::TextButton::textColourOffId, msAccent.brighter(0.25f));
        }
    }

    void updateBypassStyle()
    {
        bypassButton.setButtonText(fxUnit.enabled ? "ON" : "BYP");
        bypassButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.darker(0.15f));
        bypassButton.setColour(juce::TextButton::buttonOnColourId, AppColours::success.withAlpha(0.32f));
        bypassButton.setColour(juce::TextButton::textColourOffId, AppColours::textDisabled);
        bypassButton.setColour(juce::TextButton::textColourOnId, AppColours::success);
    }

    void buildExpandedControls()
    {
        specs = getInlineSpecsForType(fxUnit.type);
        knobDragging.assign(specs.size(), false);
        const juce::Colour accent = FXChainPanel::getAccentColourForFxType(fxUnit.type);

        for (size_t i = 0; i < specs.size(); ++i)
        {
            const auto spec = specs[i];
            const float initVal = readParam(spec.paramKey, spec.defaultVal);
            fxUnit.parameters[spec.paramKey] = initVal;

            auto* nLbl = nameLabels.add(new juce::Label({}, spec.label));
            nLbl->setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
            nLbl->setColour(juce::Label::textColourId, AppColours::textSecondary);
            nLbl->setJustificationType(juce::Justification::centred);
            nLbl->setInterceptsMouseClicks(false, false);
            addAndMakeVisible(nLbl);

            auto* vLbl = valueLabels.add(new juce::Label({}, formatInlineValue(initVal, spec)));
            vLbl->setFont(juce::Font(juce::FontOptions(9.0f)));
            vLbl->setColour(juce::Label::textColourId, AppColours::textPrimary);
            vLbl->setJustificationType(juce::Justification::centred);
            vLbl->setInterceptsMouseClicks(false, false);
            addAndMakeVisible(vLbl);

            const juce::String tip = spec.tooltip.isNotEmpty()
                ? spec.tooltip
                : (spec.label + " parameter (double-click to reset).");

            if (spec.isToggle)
            {
                const bool on = initVal >= 0.5f;
                auto* btn = new juce::TextButton(formatInlineValue(initVal, spec));
                controlWidgets.add(btn);
                btn->setClickingTogglesState(true);
                btn->setToggleState(on, juce::dontSendNotification);
                btn->setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
                btn->setColour(juce::TextButton::buttonOnColourId, accent.withAlpha(0.38f));
                btn->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
                btn->setColour(juce::TextButton::textColourOnId, accent.brighter(0.28f));
                btn->setTooltip(tip);
                addAndMakeVisible(btn);

                btn->onClick = [this, btn, vLbl, spec]() {
                    const float val = btn->getToggleState() ? 1.0f : 0.0f;
                    fxUnit.parameters[spec.paramKey] = val;
                    const auto txt = formatInlineValue(val, spec);
                    btn->setButtonText(txt);
                    vLbl->setText(txt, juce::dontSendNotification);
                    juce::Component::SafePointer<InlineFxCard> safeCard(this);
                    if (safeCard != nullptr && safeCard->onParamLiveChanged)
                        safeCard->onParamLiveChanged(spec.paramKey, val);
                    if (safeCard != nullptr && safeCard->onParamCommitted)
                        safeCard->onParamCommitted(spec.paramKey, val);
                };
            }
            else if (spec.isCycle)
            {
                auto* btn = new juce::TextButton(formatInlineValue(initVal, spec));
                controlWidgets.add(btn);
                btn->setColour(juce::TextButton::buttonColourId,
                               initVal > 0.5f ? accent.withAlpha(0.38f) : AppColours::mpcControlRaised);
                btn->setColour(juce::TextButton::textColourOffId,
                               initVal > 0.5f ? accent.brighter(0.28f) : AppColours::textPrimary);
                btn->setTooltip(tip);
                addAndMakeVisible(btn);

                btn->onClick = [this, btn, vLbl, spec, accent]() {
                    const int states = juce::jmax(2, spec.cycleLabels.size());
                    const int cur = (int)std::round(readParam(spec.paramKey, spec.defaultVal));
                    const int next = (cur + 1) % states;
                    const float val = (float)next;
                    fxUnit.parameters[spec.paramKey] = val;
                    const auto txt = formatInlineValue(val, spec);
                    btn->setButtonText(txt);
                    btn->setColour(juce::TextButton::buttonColourId,
                                   next > 0 ? accent.withAlpha(0.38f) : AppColours::mpcControlRaised);
                    btn->setColour(juce::TextButton::textColourOffId,
                                   next > 0 ? accent.brighter(0.28f) : AppColours::textPrimary);
                    vLbl->setText(txt, juce::dontSendNotification);
                    juce::Component::SafePointer<InlineFxCard> safeCard(this);
                    if (safeCard != nullptr && safeCard->onParamLiveChanged)
                        safeCard->onParamLiveChanged(spec.paramKey, val);
                    if (safeCard != nullptr && safeCard->onParamCommitted)
                        safeCard->onParamCommitted(spec.paramKey, val);
                };
            }
            else
            {
                auto* knob = new juce::Slider(juce::Slider::RotaryHorizontalVerticalDrag,
                                              juce::Slider::NoTextBox);
                controlWidgets.add(knob);
                knob->setRange(spec.minVal, spec.maxVal);
                knob->setDoubleClickReturnValue(true, spec.defaultVal);
                knob->setValue(initVal, juce::dontSendNotification);
                knob->setColour(juce::Slider::rotarySliderFillColourId, accent);
                knob->setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
                knob->setTooltip(tip);
                addAndMakeVisible(knob);

                knob->onDragStart = [this, i]() {
                    if (i < knobDragging.size())
                        knobDragging[i] = true;
                };
                knob->onValueChange = [this, i, knob, vLbl, spec]() {
                    const float val = (float)knob->getValue();
                    fxUnit.parameters[spec.paramKey] = val;
                    vLbl->setText(formatInlineValue(val, spec), juce::dontSendNotification);
                    juce::Component::SafePointer<InlineFxCard> safeCard(this);
                    if (safeCard != nullptr && safeCard->onParamLiveChanged)
                        safeCard->onParamLiveChanged(spec.paramKey, val);
                    if (safeCard == nullptr)
                        return;
                    const bool isDragging = (i < safeCard->knobDragging.size()) && safeCard->knobDragging[i];
                    if (!isDragging && safeCard->onParamCommitted)
                        safeCard->onParamCommitted(spec.paramKey, val);
                };
                knob->onDragEnd = [this, i, knob, spec]() {
                    if (i >= knobDragging.size() || !knobDragging[i])
                        return;
                    knobDragging[i] = false;
                    const float val = (float)knob->getValue();
                    fxUnit.parameters[spec.paramKey] = val;
                    juce::Component::SafePointer<InlineFxCard> safeCard(this);
                    if (safeCard != nullptr && safeCard->onParamCommitted)
                        safeCard->onParamCommitted(spec.paramKey, val);
                    if (safeCard != nullptr && safeCard->onCardDragEnded)
                        safeCard->onCardDragEnded();
                };
            }
        }
    }

    FXUnit fxUnit;
    bool expanded = false;

    juce::TextButton routingButton { "ST" };
    juce::TextButton bypassButton { "ON" };
    juce::TextButton removeButton { "x" };

    std::vector<InlineControlSpec> specs;
    std::vector<bool> knobDragging;
    juce::OwnedArray<juce::Component> controlWidgets;
    juce::OwnedArray<juce::Label> nameLabels;
    juce::OwnedArray<juce::Label> valueLabels;
};

//==============================================================================
// FxRackCanvas - horizontal strip inside fxViewport painting signal-flow arrows
//==============================================================================
class TrackDeviceStrip::FxRackCanvas : public juce::Component
{
public:
    FxRackCanvas(juce::OwnedArray<InlineFxCard>& cardsRef, juce::TextButton& addBtnRef)
        : cards(cardsRef), addBtn(addBtnRef) {}

    void paint(juce::Graphics& g) override
    {
        g.fillAll(AppColours::surfaceSunken);

        g.setColour(AppColours::textSecondary.withAlpha(0.60f));
        for (int i = 0; i < cards.size(); ++i)
        {
            const auto leftRect = cards[i]->getBounds();
            const auto rightRect = (i + 1 < cards.size()) ? cards[i + 1]->getBounds() : addBtn.getBounds();
            const float x1 = (float)leftRect.getRight() + 2.0f;
            const float x2 = (float)rightRect.getX() - 2.0f;
            const float y = (float)leftRect.getCentreY();
            if (x2 > x1 + 3.0f)
                g.drawArrow(juce::Line<float>(x1, y, x2, y), 1.4f, 5.0f, 4.5f);
        }
    }

private:
    juce::OwnedArray<InlineFxCard>& cards;
    juce::TextButton& addBtn;
};

//==============================================================================
// TrackDeviceStrip
//==============================================================================

TrackDeviceStrip::TrackDeviceStrip()
{
    collapseButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    collapseButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    collapseButton.setTooltip("Collapse or expand the inline Track Device Strip.");
    collapseButton.onClick = [this]() { setCollapsed(!collapsed); };
    addAndMakeVisible(collapseButton);

    busPivotCombo.addItem("Track",   1);
    busPivotCombo.addItem("Master",  2);
    busPivotCombo.addItem("Drums",   3);
    busPivotCombo.addItem("Bass",    4);
    busPivotCombo.addItem("Melodic", 5);
    busPivotCombo.setSelectedId(1, juce::dontSendNotification);
    busPivotCombo.setTooltip("Switch inline device strip target between active Track and Mix Buses (Master, Drums, Bass, Melodic).");
    busPivotCombo.onChange = [this]() {
        if (updatingControls)
            return;
        const int id = busPivotCombo.getSelectedId();
        juce::String chosen = trackTargetBusKey;
        if (id == 2) chosen = "master";
        else if (id == 3) chosen = "drums";
        else if (id == 4) chosen = "bass";
        else if (id == 5) chosen = "melodic";

        if (chosen != activeBusKey)
        {
            activeBusKey = chosen;
            selectedSlotIndex = -1;
            updateSlotZeroVisibility();
            resized();
            repaint();
            if (onTargetBusSelected)
                onTargetBusSelected(activeBusKey);
        }
    };
    addAndMakeVisible(busPivotCombo);

    openFxDrawerButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    openFxDrawerButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    openFxDrawerButton.setTooltip("Open the full FX Chain Rack drawer with interactive DSP curves and all parameters.");
    openFxDrawerButton.onClick = [this]() {
        if (onOpenFullFxDrawerRequested)
            onOpenFullFxDrawerRequested(activeBusKey);
    };
    addAndMakeVisible(openFxDrawerButton);

    compactBusCard = std::make_unique<CompactBusCard>();
    slotZeroHost.addChildComponent(*compactBusCard);
    addAndMakeVisible(slotZeroHost);

    fxRackCanvas = std::make_unique<FxRackCanvas>(fxCards, addFxButton);

    addFxButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    addFxButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccent);
    addFxButton.setTooltip("Insert an FX module or studio chain preset into this track or bus.");
    addFxButton.onClick = [this]() { showInsertMenu(); };
    fxRackCanvas->addAndMakeVisible(addFxButton);

    fxViewport.setViewedComponent(fxRackCanvas.get(), false);
    fxViewport.setScrollBarsShown(false, true, false, true);
    fxViewport.setScrollBarThickness(6);
    addAndMakeVisible(fxViewport);

    updateSlotZeroVisibility();
    layoutFxRackContent();
}

TrackDeviceStrip::~TrackDeviceStrip()
{
    if (slotZeroComponent != nullptr && slotZeroComponent->getParentComponent() == &slotZeroHost)
        slotZeroHost.removeChildComponent(slotZeroComponent);
    fxViewport.setViewedComponent(nullptr, false);
}

bool TrackDeviceStrip::isBusTargetKey(const juce::String& key) const noexcept
{
    return key == "master" || key == "drums" || key == "bass" || key == "melodic";
}

bool TrackDeviceStrip::shouldHideSlotZeroArea() const noexcept
{
    return externalInspectorDocked && !isBusTargetKey(activeBusKey) && (slotZeroComponent == nullptr);
}

juce::String TrackDeviceStrip::displayNameForActiveTarget() const
{
    if (activeBusKey == "master")  return "Master Bus";
    if (activeBusKey == "drums")   return "Drums Bus";
    if (activeBusKey == "bass")    return "Bass Bus";
    if (activeBusKey == "melodic") return "Melodic Bus";
    return trackTargetName;
}

juce::String TrackDeviceStrip::badgeForActiveTarget() const
{
    if (isBusTargetKey(activeBusKey))
        return "BUS";
    return slotZeroBadge.isNotEmpty() ? slotZeroBadge : juce::String("SYNTH");
}

juce::Colour TrackDeviceStrip::accentForActiveTarget() const
{
    if (activeBusKey == "master")  return AppColours::primary;
    if (activeBusKey == "drums")   return juce::Colour(SciTerms::Accents::kCmp);
    if (activeBusKey == "bass")    return juce::Colour(SciTerms::Accents::kEq);
    if (activeBusKey == "melodic") return juce::Colour(SciTerms::Accents::kRev);
    return slotZeroAccent;
}

void TrackDeviceStrip::setSlotZeroComponent(juce::Component* comp,
                                            const juce::String& badge,
                                            juce::Colour accent)
{
    if (slotZeroComponent != nullptr && slotZeroComponent != comp)
    {
        if (slotZeroComponent->getParentComponent() == &slotZeroHost)
            slotZeroHost.removeChildComponent(slotZeroComponent);
    }

    slotZeroComponent = comp;
    if (badge.trim().isNotEmpty())
        slotZeroBadge = badge.trim().toUpperCase();
    slotZeroAccent = accent;

    if (slotZeroComponent != nullptr)
        slotZeroHost.addAndMakeVisible(slotZeroComponent);

    updateSlotZeroVisibility();
    resized();
    repaint();
}

void TrackDeviceStrip::setTargetInfo(const juce::String& trackBusKey,
                                     const juce::String& targetName,
                                     const juce::String& badge,
                                     juce::Colour accent)
{
    const bool wasFollowingTrack = !isBusTargetKey(activeBusKey);
    if (trackBusKey.trim().isNotEmpty())
        trackTargetBusKey = trackBusKey.trim();
    if (targetName.trim().isNotEmpty())
        trackTargetName = targetName.trim();
    if (badge.trim().isNotEmpty())
        slotZeroBadge = badge.trim().toUpperCase();
    slotZeroAccent = accent;

    if (wasFollowingTrack)
        activeBusKey = trackTargetBusKey;

    syncBusPivotCombo();
    updateSlotZeroVisibility();
    resized();
    repaint();
}

void TrackDeviceStrip::setFxChain(const juce::String& busKey, const FXChainData& chain)
{
    const juce::String cleanKey = busKey.trim();
    juce::String previouslySelectedId;
    if (selectedSlotIndex >= 0 && selectedSlotIndex < currentChain.size())
        previouslySelectedId = currentChain[selectedSlotIndex].id;

    if (cleanKey.isNotEmpty())
    {
        activeBusKey = cleanKey;
        if (!isBusTargetKey(cleanKey))
            trackTargetBusKey = cleanKey;
    }

    currentChain = chain;

    selectedSlotIndex = -1;
    if (previouslySelectedId.isNotEmpty())
    {
        for (int i = 0; i < currentChain.size(); ++i)
        {
            if (currentChain[i].id == previouslySelectedId)
            {
                selectedSlotIndex = i;
                break;
            }
        }
    }

    syncBusPivotCombo();
    updateSlotZeroVisibility();

    // Fast path: when card count, slot IDs, normalized types, and expansion state match,
    // update existing InlineFxCards in place with zero component destruction.
    bool canUpdateInPlace = (fxCards.size() == currentChain.size());
    if (canUpdateInPlace)
    {
        for (int i = 0; i < currentChain.size(); ++i)
        {
            const auto* card = fxCards[i];
            if (card == nullptr
                || card->getUnitId() != currentChain[i].id
                || normalizeInlineFxType(card->getUnitType()) != normalizeInlineFxType(currentChain[i].type)
                || card->isExpanded() != (i == selectedSlotIndex))
            {
                canUpdateInPlace = false;
                break;
            }
        }
    }

    if (canUpdateInPlace)
    {
        for (int i = 0; i < currentChain.size(); ++i)
            fxCards[i]->updateUnitInPlace(currentChain[i]);
        layoutFxRackContent();
    }
    else
    {
        rebuildFxCards();
    }

    resized();
    repaint();
}

void TrackDeviceStrip::setDeepMode(bool shouldUseDeepHeight)
{
    if (deepMode == shouldUseDeepHeight)
        return;
    deepMode = shouldUseDeepHeight;
    if (onPreferredHeightChanged)
        onPreferredHeightChanged();
    resized();
    repaint();
}

void TrackDeviceStrip::setExternalInspectorDocked(bool externalDocked)
{
    if (externalInspectorDocked == externalDocked)
        return;
    externalInspectorDocked = externalDocked;
    updateSlotZeroVisibility();
    resized();
    repaint();
}

void TrackDeviceStrip::setHeaderVisible(bool visible)
{
    if (headerVisible == visible)
        return;
    headerVisible = visible;
    if (!headerVisible && collapsed)
        collapsed = false;
    updateSlotZeroVisibility();
    resized();
    repaint();
    if (onPreferredHeightChanged)
        onPreferredHeightChanged();
}

int TrackDeviceStrip::getPreferredHeight() const noexcept
{
    if (!headerVisible)
    {
        if (collapsed)
            return 0;
        return (deepMode ? kDeepMaxHeight : kStandardHeight) - kHeaderHeight;
    }
    if (collapsed)
        return kCollapsedHeight;
    return deepMode ? kDeepMaxHeight : kStandardHeight;
}

void TrackDeviceStrip::setCollapsed(bool shouldCollapse)
{
    if (collapsed == shouldCollapse)
        return;
    collapsed = shouldCollapse;
    collapseButton.setButtonText(collapsed ? ">" : "v");
    updateSlotZeroVisibility();
    resized();
    repaint();
    if (onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void TrackDeviceStrip::syncBusPivotCombo()
{
    const juce::ScopedValueSetter<bool> guard(updatingControls, true);
    int targetId = 1;
    if (activeBusKey == "master")       targetId = 2;
    else if (activeBusKey == "drums")   targetId = 3;
    else if (activeBusKey == "bass")    targetId = 4;
    else if (activeBusKey == "melodic") targetId = 5;
    busPivotCombo.setSelectedId(targetId, juce::dontSendNotification);
}

void TrackDeviceStrip::updateSlotZeroVisibility()
{
    const bool showBody = !collapsed;
    const bool hideSlotZero = shouldHideSlotZeroArea();
    slotZeroHost.setVisible(showBody && !hideSlotZero);
    fxViewport.setVisible(showBody);

    const bool useBusCard = !hideSlotZero && (isBusTargetKey(activeBusKey) || (slotZeroComponent == nullptr));
    if (slotZeroComponent != nullptr)
        slotZeroComponent->setVisible(showBody && !hideSlotZero && !useBusCard);

    if (compactBusCard != nullptr)
    {
        compactBusCard->setVisible(showBody && useBusCard);
        int activeCount = 0;
        for (const auto& u : currentChain)
            if (u.enabled)
                ++activeCount;
        compactBusCard->setBusInfo(displayNameForActiveTarget(), accentForActiveTarget(),
                                   activeCount, currentChain.size());
    }
}

bool TrackDeviceStrip::isAnyCardDragging() const noexcept
{
    for (const auto* card : fxCards)
        if (card != nullptr && card->isAnyKnobDragging())
            return true;
    return false;
}

void TrackDeviceStrip::scheduleRebuildFxCards()
{
    if (pendingCardRebuild)
        return;

    pendingCardRebuild = true;
    juce::Component::SafePointer<TrackDeviceStrip> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->pendingCardRebuild = false;
        if (safeThis->activeChildCallbackDepth > 0 || safeThis->isAnyCardDragging())
        {
            safeThis->deferredRebuildRequested = true;
            if (!safeThis->isAnyCardDragging())
                safeThis->scheduleRebuildFxCards();
            return;
        }
        safeThis->rebuildFxCards();
        safeThis->resized();
        safeThis->repaint();
    });
}

void TrackDeviceStrip::rebuildFxCards()
{
    if (activeChildCallbackDepth > 0 || isAnyCardDragging())
    {
        deferredRebuildRequested = true;
        if (!isAnyCardDragging())
            scheduleRebuildFxCards();
        return;
    }

    deferredRebuildRequested = false;
    pendingCardRebuild = false;
    fxCards.clear();

    struct ScopedChildCallbackGuard
    {
        TrackDeviceStrip& owner;
        explicit ScopedChildCallbackGuard(TrackDeviceStrip& strip) : owner(strip)
        {
            ++owner.activeChildCallbackDepth;
        }
        ~ScopedChildCallbackGuard()
        {
            --owner.activeChildCallbackDepth;
            if (owner.activeChildCallbackDepth == 0
                && owner.deferredRebuildRequested
                && !owner.isAnyCardDragging())
            {
                owner.scheduleRebuildFxCards();
            }
        }
    };

    auto findSlotIndex = [this](const juce::String& slotId, int fallbackIndex) -> int {
        if (slotId.isNotEmpty())
        {
            for (int idx = 0; idx < currentChain.size(); ++idx)
                if (currentChain[idx].id == slotId)
                    return idx;
            return -1;
        }
        return (fallbackIndex >= 0 && fallbackIndex < currentChain.size()) ? fallbackIndex : -1;
    };

    for (int i = 0; i < currentChain.size(); ++i)
    {
        const bool isExpanded = (i == selectedSlotIndex);
        auto* card = fxCards.add(new InlineFxCard(currentChain[i], isExpanded));
        const juce::String slotId = currentChain[i].id;

        card->onCardClicked = [this, i, slotId, findSlotIndex]() {
            const int slotIdx = findSlotIndex(slotId, i);
            if (slotIdx < 0)
                return;
            selectedSlotIndex = (selectedSlotIndex == slotIdx) ? -1 : slotIdx;
            scheduleRebuildFxCards();
        };

        card->onBypassToggled = [this, i, slotId, findSlotIndex](bool enabled) {
            ScopedChildCallbackGuard cbGuard(*this);
            const int slotIdx = findSlotIndex(slotId, i);
            if (slotIdx >= 0 && slotIdx < currentChain.size())
            {
                currentChain.getReference(slotIdx).enabled = enabled;
                updateSlotZeroVisibility();
                emitChainChanged();
                repaint();
            }
        };

        card->onRoutingChanged = [this, i, slotId, findSlotIndex](int routingMode) {
            ScopedChildCallbackGuard cbGuard(*this);
            const int slotIdx = findSlotIndex(slotId, i);
            if (slotIdx >= 0 && slotIdx < currentChain.size())
            {
                currentChain.getReference(slotIdx).parameters["routing"] = (float)routingMode;
                emitChainChanged();
            }
        };

        card->onRemoveClicked = [safeThis = juce::Component::SafePointer<TrackDeviceStrip>(this), i, slotId]() {
            juce::MessageManager::callAsync([safeThis, i, slotId]() {
                if (safeThis == nullptr)
                    return;
                int removeIdx = -1;
                if (slotId.isNotEmpty())
                {
                    for (int idx = 0; idx < safeThis->currentChain.size(); ++idx)
                    {
                        if (safeThis->currentChain[idx].id == slotId)
                        {
                            removeIdx = idx;
                            break;
                        }
                    }
                }
                else if (i >= 0 && i < safeThis->currentChain.size())
                {
                    removeIdx = i;
                }
                if (removeIdx < 0 || removeIdx >= safeThis->currentChain.size())
                    return;

                safeThis->currentChain.remove(removeIdx);
                if (safeThis->selectedSlotIndex == removeIdx)
                    safeThis->selectedSlotIndex = -1;
                else if (safeThis->selectedSlotIndex > removeIdx)
                    --safeThis->selectedSlotIndex;
                safeThis->updateSlotZeroVisibility();
                safeThis->rebuildFxCards();
                safeThis->layoutFxRackContent();
                safeThis->emitChainChanged();
                safeThis->repaint();
            });
        };

        card->onParamLiveChanged = [this, i, slotId, findSlotIndex](const juce::String& paramKey, float value) {
            ScopedChildCallbackGuard cbGuard(*this);
            const int slotIdx = findSlotIndex(slotId, i);
            if (slotIdx >= 0 && slotIdx < currentChain.size())
                currentChain.getReference(slotIdx).parameters[paramKey] = value;
            emitParamLiveChanged(slotId, paramKey, value);
        };

        card->onParamCommitted = [this, i, slotId, findSlotIndex](const juce::String& paramKey, float value) {
            ScopedChildCallbackGuard cbGuard(*this);
            const int slotIdx = findSlotIndex(slotId, i);
            if (slotIdx >= 0 && slotIdx < currentChain.size())
                currentChain.getReference(slotIdx).parameters[paramKey] = value;
            emitChainChanged();
        };

        card->onCardDragEnded = [this]() {
            if (deferredRebuildRequested && activeChildCallbackDepth == 0 && !isAnyCardDragging())
                scheduleRebuildFxCards();
        };

        fxRackCanvas->addAndMakeVisible(card);
    }

    layoutFxRackContent();
}

void TrackDeviceStrip::layoutFxRackContent()
{
    if (fxRackCanvas == nullptr)
        return;

    const int gap = 12;
    int x = 6;
    const int y = 2;

    for (int i = 0; i < fxCards.size(); ++i)
    {
        const int cardW = (i == selectedSlotIndex) ? kExpandedCardWidth : kCompactCardWidth;
        fxCards[i]->setBounds(x, y, cardW, kCardHeight);
        x += cardW + gap;
    }

    addFxButton.setBounds(x, y, kInsertButtonWidth, kCardHeight);
    x += kInsertButtonWidth + 8;

    const int contentW = juce::jmax(fxViewport.getWidth(), x);
    fxRackCanvas->setSize(contentW, kCardHeight + 4);
    fxRackCanvas->repaint();
}

void TrackDeviceStrip::showInsertMenu(juce::Component* targetComponent)
{
    juce::PopupMenu menu;
    menu.addSectionHeader("DYNAMICS");
    menu.addItem(10, "CLIP - Peak Clipper");
    menu.addItem(11, "CMP - Compressor");
    menu.addItem(12, "TRAN - Transient Shaper");
    menu.addItem(13, "LIM - Brickwall Limiter");
    menu.addSeparator();
    menu.addSectionHeader("TONE");
    menu.addItem(20, "EQ - 3-Band Parametric EQ");
    menu.addItem(21, "FLT - Resonant Filter");
    menu.addSeparator();
    menu.addSectionHeader("STEREO / SPLIT");
    menu.addItem(30, "M/S - Mid/Side Utility");
    menu.addItem(31, "XOVER - 3-Band Multiband");
    menu.addSeparator();
    menu.addSectionHeader("SPACE / COLOR");
    menu.addItem(40, "SAT - Analog Saturation");
    menu.addItem(41, "REV - Stereo Reverb");
    menu.addItem(42, "DLY - Stereo Delay");
    menu.addItem(43, "CHR - Stereo Chorus");
    menu.addSeparator();
    menu.addSectionHeader("PRESETS");
    menu.addItem(50, "Vocal Chain (EQ + CMP + REV)");
    menu.addItem(51, "Stem Punch (EQ + TRAN + CLIP)");
    menu.addItem(52, "Master Glue (XOVER + CMP + CLIP + LIM)");
    menu.addSeparator();
    menu.addItem(60, "Open Full FX Rack");

    juce::Component::SafePointer<TrackDeviceStrip> safeThis(this);
    juce::Component* anchor = (targetComponent != nullptr) ? targetComponent : &addFxButton;
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(anchor),
        [safeThis](int result) {
            if (safeThis == nullptr || result <= 0)
                return;

            switch (result)
            {
                case 10: safeThis->insertFxForTest("clipper");    break;
                case 11: safeThis->insertFxForTest("compressor"); break;
                case 12: safeThis->insertFxForTest("transient");  break;
                case 13: safeThis->insertFxForTest("limiter");    break;
                case 20: safeThis->insertFxForTest("eq");         break;
                case 21: safeThis->insertFxForTest("filter");     break;
                case 30: safeThis->insertFxForTest("ms");         break;
                case 31: safeThis->insertFxForTest("multiband");  break;
                case 40: safeThis->insertFxForTest("saturation"); break;
                case 41: safeThis->insertFxForTest("reverb");     break;
                case 42: safeThis->insertFxForTest("delay");      break;
                case 43: safeThis->insertFxForTest("chorus");     break;
                case 50: safeThis->applyPresetToActiveBus("vocal_chain"); break;
                case 51: safeThis->applyPresetToActiveBus("stem_punch");  break;
                case 52: safeThis->applyPresetToActiveBus("master_glue"); break;
                case 60:
                    if (safeThis->onOpenFullFxDrawerRequested)
                        safeThis->onOpenFullFxDrawerRequested(safeThis->activeBusKey);
                    break;
                default: break;
            }
        });
}

void TrackDeviceStrip::applyPresetToActiveBus(const juce::String& presetId)
{
    if (presetId == "vocal_chain")
        currentChain = FXChainPanel::makeVocalChainPreset();
    else if (presetId == "stem_punch")
        currentChain = FXChainPanel::makeStemPunchPreset();
    else if (presetId == "master_glue")
        currentChain = FXChainPanel::makeMasterGluePreset();
    else
        return;

    selectedSlotIndex = currentChain.isEmpty() ? -1 : 0;
    updateSlotZeroVisibility();
    rebuildFxCards();
    layoutFxRackContent();
    emitChainChanged();
    repaint();
}

void TrackDeviceStrip::emitChainChanged()
{
    if (onFxChainChanged)
        onFxChainChanged(activeBusKey, currentChain);
}

void TrackDeviceStrip::emitParamLiveChanged(const juce::String& slotId,
                                            const juce::String& paramKey,
                                            float value)
{
    if (onFxParamLiveChanged)
        onFxParamLiveChanged(activeBusKey, slotId, paramKey, value);
}

void TrackDeviceStrip::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();
    g.fillAll(AppColours::surface);

    // Top border divider
    g.setColour(AppColours::border);
    g.drawHorizontalLine(0, 0.0f, (float)bounds.getWidth());

    if (headerVisible)
    {
        // Header bar background
        auto headerArea = bounds.removeFromTop(kHeaderHeight);
        g.setColour(AppColours::surfaceAlt.darker(0.15f));
        g.fillRect(headerArea);
        g.setColour(AppColours::borderSubtle);
        g.drawHorizontalLine(kHeaderHeight - 1, 0.0f, (float)bounds.getWidth());

        // Target badge pill & name in header (between collapseButton and right-side controls)
        const int leftStart = collapseButton.getRight() + 6;
        const int rightLimit = busPivotCombo.getX() - 8;
        if (rightLimit > leftStart + 40)
        {
            const juce::String badge = badgeForActiveTarget();
            const juce::Colour accent = accentForActiveTarget();
            const int badgeW = juce::jlimit(34, 52, badge.length() * 7 + 12);
            auto badgeRect = juce::Rectangle<float>((float)leftStart, 5.0f, (float)badgeW, 16.0f);
            g.setColour(accent.withAlpha(0.22f));
            g.fillRoundedRectangle(badgeRect, 3.5f);
            g.setColour(accent.withAlpha(0.75f));
            g.drawRoundedRectangle(badgeRect, 3.5f, 0.9f);
            g.setColour(accent.brighter(0.25f));
            g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
            g.drawText(badge, badgeRect, juce::Justification::centred);

            const int nameX = leftStart + badgeW + 6;
            const int maxNameW = collapsed ? juce::jmin(150, rightLimit - nameX) : (rightLimit - nameX);
            if (maxNameW > 20)
            {
                g.setColour(AppColours::textPrimary);
                g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
                g.drawFittedText(displayNameForActiveTarget(),
                                 juce::Rectangle<int>(nameX, 3, maxNameW, 20),
                                 juce::Justification::centredLeft, 1);
            }

            // Collapsed mini signal-flow pills: [SLOT 0] -> [EQ] -> [CLIP] -> [+]
            if (collapsed)
            {
                int px = nameX + maxNameW + 10;
                const juce::String arrow = SciTerms::symArrow();
                auto drawPill = [&](const juce::String& text, juce::Colour col, bool active) -> bool {
                    const int pw = juce::jmax(24, text.length() * 6 + 10);
                    if (px + pw > rightLimit)
                        return false;
                    auto pr = juce::Rectangle<float>((float)px, 5.0f, (float)pw, 16.0f);
                    g.setColour(col.withAlpha(active ? 0.22f : 0.08f));
                    g.fillRoundedRectangle(pr, 3.5f);
                    g.setColour(col.withAlpha(active ? 0.70f : 0.30f));
                    g.drawRoundedRectangle(pr, 3.5f, 0.8f);
                    g.setColour(active ? AppColours::textPrimary : AppColours::textDisabled);
                    g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
                    g.drawText(text, pr, juce::Justification::centred);
                    px += pw + 3;
                    return true;
                };
                auto drawArrow = [&]() -> bool {
                    if (px + 12 > rightLimit)
                        return false;
                    g.setColour(AppColours::textSecondary);
                    g.setFont(juce::Font(juce::FontOptions(10.0f)));
                    g.drawText(arrow, px, 5, 11, 16, juce::Justification::centred);
                    px += 12;
                    return true;
                };

                if (drawPill(badge, accent, true))
                {
                    for (const auto& unit : currentChain)
                    {
                        if (!drawArrow())
                            break;
                        if (!drawPill(FXChainPanel::getShortCodeForFxType(unit.type),
                                      FXChainPanel::getAccentColourForFxType(unit.type),
                                      unit.enabled))
                            break;
                    }
                    if (drawArrow())
                        drawPill("+", AppColours::mpcAccent, true);
                }
            }
        }
    }

    // Vertical seam divider between Slot 0 and Inline FX rack when expanded
    if (!collapsed && slotZeroHost.isVisible() && fxViewport.isVisible())
    {
        const int seamX = slotZeroHost.getRight() + 3;
        const float seamTop = headerVisible ? ((float)kHeaderHeight + 4.0f) : 4.0f;
        g.setColour(AppColours::border);
        g.drawVerticalLine(seamX, seamTop, (float)getHeight() - 4.0f);
    }
}

void TrackDeviceStrip::resized()
{
    auto bounds = getLocalBounds();
    if (headerVisible)
    {
        auto header = bounds.removeFromTop(kHeaderHeight);

        const int btnY = 3;
        const int btnH = 20;
        collapseButton.setVisible(true);
        busPivotCombo.setVisible(true);
        openFxDrawerButton.setVisible(true);

        collapseButton.setBounds(6, btnY, 22, btnH);

        const int rightPad = 6;
        const int drawerW = 64;
        const int comboW = 104;
        openFxDrawerButton.setBounds(header.getRight() - rightPad - drawerW, btnY, drawerW, btnH);
        busPivotCombo.setBounds(openFxDrawerButton.getX() - 6 - comboW, btnY, comboW, btnH);
    }
    else
    {
        collapseButton.setVisible(false);
        collapseButton.setBounds({});
        busPivotCombo.setVisible(false);
        busPivotCombo.setBounds({});
        openFxDrawerButton.setVisible(false);
        openFxDrawerButton.setBounds({});
    }

    if (collapsed)
    {
        slotZeroHost.setBounds({});
        fxViewport.setBounds({});
        return;
    }

    auto body = bounds.reduced(6, 2);
    if (shouldHideSlotZeroArea())
    {
        slotZeroHost.setBounds({});
        if (compactBusCard != nullptr)
            compactBusCard->setBounds({});
        fxViewport.setBounds(body);
        layoutFxRackContent();
        return;
    }

    const int totalW = body.getWidth();
    const bool useBusCard = isBusTargetKey(activeBusKey) || (slotZeroComponent == nullptr);

    int slot0W = 180;
    if (!useBusCard)
    {
        // Responsive Slot 0 width: 340 px @ 880 px up to 520 px @ 2100 px
        const float norm = juce::jlimit(0.0f, 1.0f, (float)(getWidth() - 880) / (2100.0f - 880.0f));
        slot0W = (int)std::round(340.0f + norm * (520.0f - 340.0f));
    }

    const int gap = 6;
    const int minFxW = 120;
    slot0W = juce::jlimit(120, juce::jmax(120, totalW - gap - minFxW), slot0W);

    auto slot0Area = body.removeFromLeft(slot0W);
    slotZeroHost.setBounds(slot0Area);

    if (slotZeroComponent != nullptr && slotZeroComponent->isVisible())
        slotZeroComponent->setBounds(slotZeroHost.getLocalBounds());
    if (compactBusCard != nullptr && compactBusCard->isVisible())
        compactBusCard->setBounds(slotZeroHost.getLocalBounds());

    body.removeFromLeft(gap);
    fxViewport.setBounds(body);
    layoutFxRackContent();
}

//==============================================================================
// Headless Test Helpers
//==============================================================================

void TrackDeviceStrip::insertFxForTest(const juce::String& type)
{
    FXUnit unit = FXChainPanel::makeDefaultUnitForType(type);
    currentChain.add(unit);
    selectedSlotIndex = currentChain.size() - 1;
    updateSlotZeroVisibility();
    rebuildFxCards();
    layoutFxRackContent();
    emitChainChanged();
    repaint();
}

void TrackDeviceStrip::selectFxSlotForTest(int index)
{
    if (index < 0 || index >= currentChain.size())
        selectedSlotIndex = -1;
    else
        selectedSlotIndex = index;

    rebuildFxCards();
    layoutFxRackContent();
    repaint();
}

bool TrackDeviceStrip::toggleFxBypassForTest(int index)
{
    if (index < 0 || index >= currentChain.size())
        return false;

    auto& unit = currentChain.getReference(index);
    unit.enabled = !unit.enabled;
    updateSlotZeroVisibility();
    rebuildFxCards();
    layoutFxRackContent();
    emitChainChanged();
    repaint();
    return true;
}

bool TrackDeviceStrip::setFxParameterForTest(int index,
                                             const juce::String& paramKey,
                                             float value,
                                             bool liveOnly)
{
    if (index < 0 || index >= currentChain.size())
        return false;

    auto& unit = currentChain.getReference(index);
    unit.parameters[paramKey] = value;
    emitParamLiveChanged(unit.id, paramKey, value);
    if (!liveOnly)
    {
        rebuildFxCards();
        layoutFxRackContent();
        emitChainChanged();
    }
    repaint();
    return true;
}

bool TrackDeviceStrip::hasZeroOverlappingChildren() const noexcept
{
    if (!checkChildrenNonOverlapping(*this))
        return false;

    if (!collapsed)
    {
        if (fxRackCanvas != nullptr && !checkChildrenNonOverlapping(*fxRackCanvas))
            return false;

        for (const auto* card : fxCards)
        {
            if (card != nullptr && !checkChildrenNonOverlapping(*card))
                return false;
        }
    }

    return true;
}

bool TrackDeviceStrip::allControlsHaveTooltips() const noexcept
{
    return checkInteractiveTooltips(*this, slotZeroComponent);
}

//==============================================================================
// StemStudioPopOutContent (declared in AudioStemInspector.h)
//==============================================================================

StemStudioPopOutContent::StemStudioPopOutContent(AudioStemInspector* inspectorToHost)
    : hostedInspector(inspectorToHost)
{
    if (hostedInspector != nullptr)
    {
        hostedInspector->setLayoutMode(AudioStemInspector::LayoutMode::FullEditor);
        addAndMakeVisible(*hostedInspector);
    }

    attachedFxStrip.setExternalInspectorDocked(true);
    attachedFxStrip.setHeaderVisible(false);
    attachedFxStrip.setCollapsed(false);
    attachedFxStrip.setVisible(false);
    addChildComponent(attachedFxStrip);

    attachedFxStrip.onFxChainChanged = [this](const juce::String& busKey, const FXChainData& chain) {
        if (busKey.trim().isNotEmpty())
            currentBusKey = busKey.trim();
        cachedChain = chain;
        if (hostedInspector != nullptr)
            hostedInspector->setFxCount(chain.size());
        refreshDrawerHeader();
        repaint();
        if (onFxChainChanged)
            onFxChainChanged(currentBusKey, chain);
    };

    attachedFxStrip.onFxParamLiveChanged = [this](const juce::String& busKey,
                                                  const juce::String& slotId,
                                                  const juce::String& paramKey,
                                                  float value) {
        if (onFxParamLiveChanged)
            onFxParamLiveChanged(busKey, slotId, paramKey, value);
    };

    attachedFxStrip.onOpenFullFxDrawerRequested = [this](const juce::String& busKey) {
        if (onOpenFullFxDrawerRequested)
            onOpenFullFxDrawerRequested(busKey);
    };

    drawerToggleButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    drawerToggleButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    drawerToggleButton.setTooltip("Expand or collapse the inline FX Chain drawer.");
    drawerToggleButton.onClick = [this]() {
        setFxDrawerExpanded(!fxDrawerExpanded);
    };
    addAndMakeVisible(drawerToggleButton);

    quickAddFxButton.getProperties().set("fontSize", 10.5);
    quickAddFxButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    quickAddFxButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccent);
    quickAddFxButton.setTooltip("Insert an FX module or studio chain preset onto this stem track.");
    quickAddFxButton.onClick = [this]() {
        attachedFxStrip.showInsertMenu(&quickAddFxButton);
    };
    addAndMakeVisible(quickAddFxButton);

    fullFxRackButton.getProperties().set("fontSize", 10.5);
    fullFxRackButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    fullFxRackButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    fullFxRackButton.setTooltip("Open the full FX Chain Rack drawer with interactive DSP curves.");
    fullFxRackButton.onClick = [this]() {
        if (onOpenFullFxDrawerRequested)
            onOpenFullFxDrawerRequested(currentBusKey);
    };
    addAndMakeVisible(fullFxRackButton);

    refreshDrawerHeader();
}

StemStudioPopOutContent::~StemStudioPopOutContent()
{
    detachHostedInspector();
}

void StemStudioPopOutContent::detachHostedInspector()
{
    if (hostedInspector != nullptr)
    {
        if (hostedInspector->getParentComponent() == this)
            removeChildComponent(hostedInspector);
        hostedInspector = nullptr;
    }
}

void StemStudioPopOutContent::setFxChain(const juce::String& busKey, const FXChainData& chain)
{
    if (busKey.trim().isNotEmpty())
        currentBusKey = busKey.trim();
    cachedChain = chain;
    attachedFxStrip.setFxChain(currentBusKey, chain);
    if (hostedInspector != nullptr)
        hostedInspector->setFxCount(chain.size());
    refreshDrawerHeader();
    repaint();
}

void StemStudioPopOutContent::setTargetInfo(const juce::String& busKey, const juce::String& trackName)
{
    if (busKey.trim().isNotEmpty())
        currentBusKey = busKey.trim();
    if (trackName.trim().isNotEmpty())
        currentTrackName = trackName.trim();

    const juce::String badge = (hostedInspector != nullptr)
        ? hostedInspector->getBadgeText()
        : juce::String("STEM");
    const juce::Colour accent = (badge == "STEM")
        ? SciTerms::accentColour(SciTerms::kStemGainDb)
        : AppColours::info;

    attachedFxStrip.setTargetInfo(currentBusKey, currentTrackName, badge, accent);
    refreshDrawerHeader();
    repaint();
}

void StemStudioPopOutContent::setFxDrawerExpanded(bool expanded)
{
    if (fxDrawerExpanded == expanded)
        return;
    fxDrawerExpanded = expanded;
    attachedFxStrip.setVisible(fxDrawerExpanded);
    refreshDrawerHeader();
    resized();
    repaint();
    if (onFxDrawerToggled)
        onFxDrawerToggled(fxDrawerExpanded);
}

juce::String StemStudioPopOutContent::getDrawerSummaryText() const
{
    const juce::String chevron = fxDrawerExpanded ? "v" : ">";
    const int n = cachedChain.size();
    juce::String text = chevron + " FX Chain (" + juce::String(n) + "): ";
    if (n == 0)
    {
        text += "No inserts";
        return text;
    }

    for (int i = 0; i < n; ++i)
    {
        if (i > 0)
            text += " -> ";
        text += FXChainPanel::getShortCodeForFxType(cachedChain[i].type);
    }
    return text;
}

juce::Rectangle<int> StemStudioPopOutContent::getHostedInspectorBounds() const noexcept
{
    if (hostedInspector != nullptr && hostedInspector->getParentComponent() == this)
        return hostedInspector->getBounds();
    return {};
}

bool StemStudioPopOutContent::hasZeroOverlappingChildren() const noexcept
{
    if (!checkChildrenNonOverlapping(*this))
        return false;
    if (fxDrawerExpanded && !attachedFxStrip.hasZeroOverlappingChildren())
        return false;
    return true;
}

void StemStudioPopOutContent::refreshDrawerHeader()
{
    drawerToggleButton.setButtonText(fxDrawerExpanded ? "v" : ">");
}

void StemStudioPopOutContent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::surface);

    if (!fxDrawerHeaderBounds.isEmpty())
    {
        g.setColour(AppColours::surfaceAlt.darker(0.15f));
        g.fillRect(fxDrawerHeaderBounds);
        g.setColour(AppColours::border);
        g.drawHorizontalLine(fxDrawerHeaderBounds.getY(),
                             static_cast<float>(fxDrawerHeaderBounds.getX()),
                             static_cast<float>(fxDrawerHeaderBounds.getRight()));
        g.setColour(AppColours::borderSubtle);
        g.drawHorizontalLine(fxDrawerHeaderBounds.getBottom() - 1,
                             static_cast<float>(fxDrawerHeaderBounds.getX()),
                             static_cast<float>(fxDrawerHeaderBounds.getRight()));

        if (!drawerSummaryBounds.isEmpty())
        {
            const int n = cachedChain.size();
            juce::String label = "FX Chain (" + juce::String(n) + "): ";
            if (n == 0)
            {
                label += "No inserts";
            }
            else
            {
                for (int i = 0; i < n; ++i)
                {
                    if (i > 0)
                        label += " " + SciTerms::symArrow() + " ";
                    label += FXChainPanel::getShortCodeForFxType(cachedChain[i].type);
                }
            }

            g.setColour(n > 0 ? AppColours::textPrimary : AppColours::textSecondary);
            g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            g.drawFittedText(label, drawerSummaryBounds, juce::Justification::centredLeft, 1);
        }
    }
}

void StemStudioPopOutContent::resized()
{
    auto area = getLocalBounds();
    if (area.isEmpty())
    {
        fxDrawerBounds = {};
        fxDrawerHeaderBounds = {};
        fxDrawerBodyBounds = {};
        drawerSummaryBounds = {};
        attachedFxStrip.setVisible(false);
        attachedFxStrip.setBounds({});
        return;
    }

    const int targetDrawerH = fxDrawerExpanded
        ? juce::jmin(kFxDrawerExpandedHeight, juce::jmax(kFxDrawerCollapsedHeight, area.getHeight() / 2))
        : kFxDrawerCollapsedHeight;
    const int drawerH = juce::jmin(targetDrawerH, area.getHeight());

    fxDrawerBounds = area.removeFromBottom(drawerH);
    auto drawerRemaining = fxDrawerBounds;
    fxDrawerHeaderBounds = drawerRemaining.removeFromTop(juce::jmin(kFxDrawerCollapsedHeight, drawerRemaining.getHeight()));
    fxDrawerBodyBounds = fxDrawerExpanded ? drawerRemaining : juce::Rectangle<int>();

    // Header row controls: [> / v]  FX Chain (N): REV -> XOVER    [+ FX] [Full FX Rack]
    auto hdr = fxDrawerHeaderBounds.reduced(6, 4);
    const int btnH = juce::jmin(20, hdr.getHeight());
    drawerToggleButton.setBounds(hdr.removeFromLeft(22).withSizeKeepingCentre(22, btnH));
    hdr.removeFromLeft(6);

    const int rackBtnW = 88;
    const int addBtnW = 46;
    if (hdr.getWidth() >= rackBtnW + addBtnW + 12)
    {
        fullFxRackButton.setVisible(true);
        fullFxRackButton.setBounds(hdr.removeFromRight(rackBtnW).withSizeKeepingCentre(rackBtnW, btnH));
        hdr.removeFromRight(6);

        quickAddFxButton.setVisible(true);
        quickAddFxButton.setBounds(hdr.removeFromRight(addBtnW).withSizeKeepingCentre(addBtnW, btnH));
        hdr.removeFromRight(6);
    }
    else
    {
        fullFxRackButton.setVisible(false);
        fullFxRackButton.setBounds({});
        quickAddFxButton.setVisible(false);
        quickAddFxButton.setBounds({});
    }
    drawerSummaryBounds = hdr;

    if (fxDrawerExpanded && !fxDrawerBodyBounds.isEmpty())
    {
        attachedFxStrip.setVisible(true);
        attachedFxStrip.setBounds(fxDrawerBodyBounds);
    }
    else
    {
        attachedFxStrip.setVisible(false);
        attachedFxStrip.setBounds({});
    }

    if (hostedInspector != nullptr && hostedInspector->getParentComponent() == this)
    {
        hostedInspector->setVisible(!area.isEmpty());
        hostedInspector->setBounds(area);
    }
}

void StemStudioPopOutContent::mouseUp(const juce::MouseEvent& event)
{
    if (fxDrawerHeaderBounds.contains(event.getPosition()))
        setFxDrawerExpanded(!fxDrawerExpanded);
}

} // namespace UI
