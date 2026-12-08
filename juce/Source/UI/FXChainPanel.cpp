/*
  ==============================================================================

    FXChainPanel.cpp
    
    Pro DAW FX Chain Rack:
    - Left Bus/Track selector sidebar with live FX count badges
    - Focused horizontal drag-and-drop FX rack with vector icons, bypass & delete
    - Pro rotary knob inspector + live interactive DSP curve visualizer
    - Per-track FX persistence via ProjectState and Dock / Pop-Out toggle

  ==============================================================================
*/

#include "FXChainPanel.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include "Theme/ScientificNomenclature.h"
#include "../Project/ProjectState.h"
#include <algorithm>
#include <cmath>

namespace
{
juce::String normalizeFXType(const juce::String& rawType)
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

juce::Colour accentForFXType(const juce::String& rawType)
{
    const auto type = normalizeFXType(rawType);
    if (type == "clipper")    return juce::Colour(UI::SciTerms::Accents::kClip);
    if (type == "transient")  return juce::Colour(UI::SciTerms::Accents::kTran);
    if (type == "ms")         return juce::Colour(UI::SciTerms::Accents::kMs);
    if (type == "multiband")  return juce::Colour(UI::SciTerms::Accents::kXover);
    if (type == "eq")         return juce::Colour(UI::SciTerms::Accents::kEq);
    if (type == "compressor") return juce::Colour(UI::SciTerms::Accents::kCmp);
    if (type == "reverb")     return juce::Colour(UI::SciTerms::Accents::kRev);
    if (type == "delay")      return juce::Colour(UI::SciTerms::Accents::kDly);
    if (type == "saturation") return juce::Colour(UI::SciTerms::Accents::kSat);
    if (type == "limiter")    return juce::Colour(UI::SciTerms::Accents::kLim);
    if (type == "chorus")     return juce::Colour(UI::SciTerms::Accents::kChr);
    if (type == "filter")     return juce::Colour(UI::SciTerms::Accents::kFlt);
    return AppColours::primary;
}

juce::String shortCodeForFXType(const juce::String& rawType)
{
    const auto type = normalizeFXType(rawType);
    if (type == "clipper")    return "CLIP";
    if (type == "transient")  return "TRAN";
    if (type == "ms")         return "M/S";
    if (type == "multiband")  return "XOVER";
    if (type == "eq")         return "EQ";
    if (type == "compressor") return "CMP";
    if (type == "reverb")     return "REV";
    if (type == "delay")      return "DLY";
    if (type == "saturation") return "SAT";
    if (type == "limiter")    return "LIM";
    if (type == "chorus")     return "CHR";
    if (type == "filter")     return "FLT";
    return "FX";
}

juce::String routingLabelForMode(int mode)
{
    if (mode == 1) return "M";
    if (mode == 2) return "S";
    return "ST";
}

void drawFXVectorIcon(juce::Graphics& g, const juce::String& rawType,
                      juce::Rectangle<float> area, juce::Colour colour)
{
    const auto type = normalizeFXType(rawType);
    g.setColour(colour);
    const float cx = area.getCentreX();
    const float cy = area.getCentreY();
    const float w = juce::jmin(area.getWidth(), 24.0f);
    const float h = juce::jmin(area.getHeight(), 16.0f);
    const float left = cx - w * 0.5f;
    const float right = cx + w * 0.5f;
    const float top = cy - h * 0.5f;
    const float bottom = cy + h * 0.5f;

    juce::Path p;
    const juce::PathStrokeType stroke(1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);

    if (type == "clipper")
    {
        g.setColour(colour.withAlpha(0.45f));
        g.drawHorizontalLine((int)(top + 1.5f), left, right);
        g.drawHorizontalLine((int)(bottom - 1.5f), left, right);
        g.setColour(colour);
        p.startNewSubPath(left, bottom - 2.0f);
        p.lineTo(left + w * 0.28f, bottom - 2.0f);
        p.cubicTo(left + w * 0.36f, bottom - 2.0f, right - w * 0.36f, top + 2.0f, right - w * 0.28f, top + 2.0f);
        p.lineTo(right, top + 2.0f);
        g.strokePath(p, stroke);
    }
    else if (type == "transient")
    {
        p.startNewSubPath(left, bottom - 1.0f);
        p.lineTo(left + w * 0.22f, top);
        p.lineTo(left + w * 0.44f, cy + h * 0.05f);
        p.quadraticTo(right - w * 0.20f, cy + h * 0.12f, right, bottom - 1.0f);
        g.strokePath(p, stroke);
        g.fillEllipse(left + w * 0.22f - 2.0f, top - 1.5f, 4.0f, 4.0f);
    }
    else if (type == "ms")
    {
        // Mid vertical axis + Side stereo diamond
        g.setColour(colour.withAlpha(0.55f));
        g.drawVerticalLine((int)cx, top, bottom);
        g.setColour(colour);
        p.startNewSubPath(cx, top + 1.0f);
        p.lineTo(right - 1.0f, cy);
        p.lineTo(cx, bottom - 1.0f);
        p.lineTo(left + 1.0f, cy);
        p.closeSubPath();
        g.strokePath(p, stroke);
    }
    else if (type == "multiband")
    {
        // 3-band crossover split curves
        juce::Path lo, mid, hi;
        lo.startNewSubPath(left, top + 2.0f);
        lo.quadraticTo(left + w * 0.32f, top + 2.0f, cx - w * 0.05f, bottom - 1.0f);
        mid.startNewSubPath(left + w * 0.20f, bottom - 1.0f);
        mid.quadraticTo(cx, top - 1.0f, right - w * 0.20f, bottom - 1.0f);
        hi.startNewSubPath(cx + w * 0.05f, bottom - 1.0f);
        hi.quadraticTo(right - w * 0.32f, top + 2.0f, right, top + 2.0f);
        g.setColour(colour.withAlpha(0.75f));
        g.strokePath(lo, stroke);
        g.setColour(colour);
        g.strokePath(mid, stroke);
        g.setColour(colour.brighter(0.25f));
        g.strokePath(hi, stroke);
    }
    else if (type == "eq")
    {
        p.startNewSubPath(left, cy + h * 0.2f);
        p.cubicTo(left + w * 0.25f, cy + h * 0.2f, left + w * 0.30f, top, cx, top + h * 0.1f);
        p.cubicTo(right - w * 0.30f, top, right - w * 0.25f, bottom - h * 0.1f, right, cy);
        g.strokePath(p, stroke);
    }
    else if (type == "compressor" || type == "comp")
    {
        p.startNewSubPath(left, bottom);
        p.lineTo(cx, cy - h * 0.1f);
        p.lineTo(right, top + h * 0.15f);
        g.strokePath(p, stroke);
        g.fillEllipse(cx - 2.2f, cy - h * 0.1f - 2.2f, 4.4f, 4.4f);
    }
    else if (type == "reverb" || type == "rev")
    {
        const float r1 = juce::jmin(w, h) * 0.22f;
        const float r2 = juce::jmin(w, h) * 0.48f;
        g.fillEllipse(cx - 2.0f, cy - 2.0f, 4.0f, 4.0f);
        g.drawEllipse(cx - r1, cy - r1, r1 * 2.0f, r1 * 2.0f, 1.4f);
        g.setColour(colour.withAlpha(0.6f));
        g.drawEllipse(cx - r2, cy - r2, r2 * 2.0f, r2 * 2.0f, 1.3f);
    }
    else if (type == "delay")
    {
        const float barW = 2.6f;
        const float heights[4] = { h, h * 0.72f, h * 0.48f, h * 0.28f };
        for (int i = 0; i < 4; ++i)
        {
            const float bx = left + i * (w - barW) / 3.0f;
            g.setColour(colour.withAlpha(1.0f - i * 0.18f));
            g.fillRoundedRectangle(bx, bottom - heights[i], barW, heights[i], 1.0f);
        }
    }
    else if (type == "saturation" || type == "sat" || type == "distortion")
    {
        p.startNewSubPath(left, bottom);
        p.cubicTo(left + w * 0.35f, bottom, left + w * 0.35f, top, right, top);
        g.strokePath(p, stroke);
    }
    else if (type == "limiter" || type == "lim")
    {
        g.setColour(colour.withAlpha(0.55f));
        g.drawHorizontalLine((int)(top + 1.0f), left, right);
        g.setColour(colour);
        p.startNewSubPath(left, bottom);
        p.lineTo(cx - w * 0.1f, top + 2.0f);
        p.lineTo(right, top + 2.0f);
        g.strokePath(p, stroke);
    }
    else if (type == "chorus")
    {
        p.startNewSubPath(left, cy);
        p.cubicTo(left + w * 0.25f, top, right - w * 0.25f, bottom, right, cy);
        g.strokePath(p, stroke);

        juce::Path p2;
        p2.startNewSubPath(left, cy + 2.5f);
        p2.cubicTo(left + w * 0.25f, top + 2.5f, right - w * 0.25f, bottom + 2.5f, right, cy + 2.5f);
        g.setColour(colour.withAlpha(0.55f));
        g.strokePath(p2, stroke);
    }
    else if (type == "filter")
    {
        p.startNewSubPath(left, cy);
        p.lineTo(cx - w * 0.08f, cy);
        p.quadraticTo(cx + w * 0.05f, top, cx + w * 0.16f, cy);
        p.lineTo(right, bottom);
        g.strokePath(p, stroke);
    }
    else
    {
        p.startNewSubPath(cx, top);
        p.lineTo(right - w * 0.15f, cy);
        p.lineTo(cx, bottom);
        p.lineTo(left + w * 0.15f, cy);
        p.closeSubPath();
        g.strokePath(p, stroke);
    }
}

juce::Colour trackPaletteColour(int index)
{
    static const juce::uint32 palette[] = {
        0xFF56B6C2, 0xFFE5C07B, 0xFFC678DD, 0xFF98C379,
        0xFFE06C75, 0xFF61AFEF, 0xFFD19A66, 0xFF4EC9B0
    };
    return juce::Colour(palette[(size_t)(juce::jmax(0, index) % 8)]);
}
} // namespace

//==============================================================================
// FXUnitComponent
//==============================================================================

FXUnitComponent::FXUnitComponent(const FXUnit& unit)
    : fxUnit(unit)
{
    routingButton.setTooltip("Per-slot stereo routing: ST (Stereo), M (Mid-only center), or S (Side-only stereo difference).");
    routingButton.onClick = [this]() {
        const int nextMode = (getRoutingMode() + 1) % 3;
        setRoutingMode(nextMode, true);
    };
    updateRoutingButtonAppearance();
    addAndMakeVisible(routingButton);

    bypassButton.setClickingTogglesState(true);
    bypassButton.setToggleState(unit.enabled, juce::dontSendNotification);
    bypassButton.setButtonText(unit.enabled ? "ON" : "BYP");
    bypassButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.darker(0.15f));
    bypassButton.setColour(juce::TextButton::buttonOnColourId, AppColours::success.withAlpha(0.32f));
    bypassButton.setColour(juce::TextButton::textColourOffId, AppColours::textDisabled);
    bypassButton.setColour(juce::TextButton::textColourOnId, AppColours::success);
    bypassButton.setTooltip("Toggle effect active / bypass.");
    bypassButton.onClick = [this]() {
        const bool enabled = bypassButton.getToggleState();
        fxUnit.enabled = enabled;
        bypassButton.setButtonText(enabled ? "ON" : "BYP");
        repaint();
        if (listener != nullptr)
        {
            juce::Component::SafePointer<FXUnitComponent> safeThis(this);
            auto* l = listener;
            l->fxUnitToggled(safeThis.getComponent(), enabled);
        }
    };
    addAndMakeVisible(bypassButton);

    removeButton.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    removeButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    removeButton.setTooltip("Remove effect from chain.");
    removeButton.onClick = [this]() {
        juce::Component::SafePointer<FXUnitComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis]() {
            if (safeThis != nullptr && safeThis->listener != nullptr)
                safeThis->listener->fxUnitRemoveRequested(safeThis.getComponent());
        });
    };
    addAndMakeVisible(removeButton);
}

int FXUnitComponent::getRoutingMode() const noexcept
{
    auto it = fxUnit.parameters.find("routing");
    if (it == fxUnit.parameters.end())
        return 0;
    return juce::jlimit(0, 2, (int)std::round(it->second));
}

void FXUnitComponent::setRoutingMode(int mode, bool notify)
{
    const int clamped = juce::jlimit(0, 2, mode);
    fxUnit.parameters["routing"] = (float)clamped;
    updateRoutingButtonAppearance();
    repaint();
    if (notify && listener != nullptr)
    {
        juce::Component::SafePointer<FXUnitComponent> safeThis(this);
        auto* l = listener;
        l->fxUnitRoutingChanged(safeThis.getComponent(), clamped);
    }
}

void FXUnitComponent::updateRoutingButtonAppearance()
{
    const int mode = getRoutingMode();
    routingButton.setButtonText(routingLabelForMode(mode));
    const juce::Colour msAccent(UI::SciTerms::Accents::kMs);
    if (mode == 0)
    {
        routingButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.darker(0.10f));
        routingButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    }
    else
    {
        routingButton.setColour(juce::TextButton::buttonColourId, msAccent.withAlpha(0.28f));
        routingButton.setColour(juce::TextButton::textColourOffId, msAccent.brighter(0.25f));
    }
}

juce::Colour FXUnitComponent::getTypeColor() const
{
    return accentForFXType(fxUnit.type);
}

juce::String FXUnitComponent::getTypeIcon() const
{
    return shortCodeForFXType(fxUnit.type);
}

void FXUnitComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().reduced(2);
    auto cardBounds = bounds.toFloat();
    
    const juce::Colour accentColour = getTypeColor();
    const juce::Colour activeAccent = fxUnit.enabled ? accentColour : accentColour.withAlpha(0.3f);
    
    // Dark card background with subtle type tint
    g.setColour(fxUnit.enabled ? AppColours::surfaceAlt.interpolatedWith(accentColour, selected ? 0.18f : 0.10f)
                               : AppColours::surface.darker(0.2f));
    g.fillRoundedRectangle(cardBounds, 6.0f);

    // Colored top accent bar
    g.setColour(activeAccent);
    g.fillRoundedRectangle(cardBounds.getX() + 1.0f, cardBounds.getY() + 1.0f,
                           cardBounds.getWidth() - 2.0f, 3.5f, 2.0f);

    // Selection or idle border
    if (selected)
    {
        g.setColour(AppColours::textPrimary);
        g.drawRoundedRectangle(cardBounds.reduced(0.5f), 6.0f, 1.8f);
    }
    else
    {
        g.setColour(fxUnit.enabled ? activeAccent.withAlpha(0.45f) : AppColours::border);
        g.drawRoundedRectangle(cardBounds.reduced(0.5f), 6.0f, 1.0f);
    }
    
    // Drag hover insertion marker
    if (dragHover)
    {
        g.setColour(AppColours::primaryLight);
        if (dragHoverLeft)
            g.fillRect(bounds.getX() - 4, bounds.getY(), 3, bounds.getHeight());
        else
            g.fillRect(bounds.getRight() + 1, bounds.getY(), 3, bounds.getHeight());
    }
    
    // Content region between top utility buttons and bottom bypass button
    auto contentBounds = bounds.withTrimmedTop(18).withTrimmedBottom(20);
    auto iconBounds = contentBounds.removeFromTop(juce::jmax(14, contentBounds.getHeight() / 2))
                          .toFloat().reduced(12.0f, 1.0f);
    drawFXVectorIcon(g, fxUnit.type, iconBounds,
                     fxUnit.enabled ? accentColour.brighter(0.25f) : AppColours::textDisabled);
    
    g.setColour(fxUnit.enabled ? AppColours::textPrimary : AppColours::textDisabled);
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    g.drawFittedText(fxUnit.displayName, contentBounds.reduced(4, 0), juce::Justification::centred, 1);
}

void FXUnitComponent::resized()
{
    auto bounds = getLocalBounds().reduced(3);
    routingButton.setBounds(bounds.getX() + 2, bounds.getY() + 3, 24, 15);
    removeButton.setBounds(bounds.getRight() - 16, bounds.getY() + 3, 15, 15);
    bypassButton.setBounds(bounds.removeFromBottom(17).reduced(8, 0));
}

void FXUnitComponent::mouseDown(const juce::MouseEvent& e)
{
    if (e.mods.isRightButtonDown() || e.mods.isPopupMenu())
    {
        juce::PopupMenu menu;
        menu.addItem(1, fxUnit.enabled ? "Bypass Effect" : "Enable Effect");
        menu.addItem(2, "Duplicate Effect");
        menu.addSeparator();
        const int rMode = getRoutingMode();
        menu.addItem(10, "Routing: Stereo (ST)", true, rMode == 0);
        menu.addItem(11, "Routing: Mid Only (M)", true, rMode == 1);
        menu.addItem(12, "Routing: Side Only (S)", true, rMode == 2);
        menu.addSeparator();
        menu.addItem(3, "Remove Effect");

        juce::Component::SafePointer<FXUnitComponent> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this),
            [safeThis](int result) {
                if (safeThis == nullptr || safeThis->listener == nullptr)
                    return;
                if (result == 1)
                {
                    safeThis->setEnabled(!safeThis->fxUnit.enabled);
                    safeThis->listener->fxUnitToggled(safeThis.getComponent(), safeThis->fxUnit.enabled);
                }
                else if (result == 2)
                {
                    safeThis->listener->fxUnitDuplicateRequested(safeThis.getComponent());
                }
                else if (result == 3)
                {
                    safeThis->listener->fxUnitRemoveRequested(safeThis.getComponent());
                }
                else if (result >= 10 && result <= 12)
                {
                    safeThis->setRoutingMode(result - 10, true);
                }
            });
        return;
    }

    if (listener)
        listener->fxUnitClicked(this);
}

void FXUnitComponent::mouseDrag(const juce::MouseEvent& e)
{
    if (e.mods.isRightButtonDown())
        return;

    if (e.getDistanceFromDragStart() > 5)
    {
        if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this))
        {
            auto snapshot = createComponentSnapshot(getLocalBounds());
            if (snapshot.isValid())
            {
                const int scaledW = juce::jmax(1, (int)(getWidth() * 0.85f));
                const int scaledH = juce::jmax(1, (int)(getHeight() * 0.85f));
                auto scaledImage = snapshot.rescaled(scaledW, scaledH);
                container->startDragging(fxUnit.id, this, juce::ScaledImage(scaledImage), true, nullptr, &e.source);
                if (listener)
                    listener->fxUnitDragStarted(this);
            }
        }
    }
}

void FXUnitComponent::mouseUp(const juce::MouseEvent&)
{
    dragHover = false;
    repaint();
}

bool FXUnitComponent::isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details)
{
    return dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()) != nullptr;
}

void FXUnitComponent::itemDragEnter(const juce::DragAndDropTarget::SourceDetails& details)
{
    setDragHover(true, details.localPosition.x < getWidth() / 2);
}

void FXUnitComponent::itemDragExit(const juce::DragAndDropTarget::SourceDetails&)
{
    setDragHover(false, false);
}

void FXUnitComponent::itemDropped(const juce::DragAndDropTarget::SourceDetails& details)
{
    const bool dropLeft = details.localPosition.x < getWidth() / 2;
    if (auto* sourceUnit = dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()))
    {
        if (listener && sourceUnit != this)
            listener->fxUnitDropped(sourceUnit, this, dropLeft);
    }
    setDragHover(false, false);
}

void FXUnitComponent::setFXUnit(const FXUnit& unit)
{
    fxUnit = unit;
    bypassButton.setToggleState(unit.enabled, juce::dontSendNotification);
    bypassButton.setButtonText(unit.enabled ? "ON" : "BYP");
    updateRoutingButtonAppearance();
    repaint();
}

void FXUnitComponent::setParameter(const juce::String& paramName, float value)
{
    fxUnit.parameters[paramName] = value;
    if (paramName == "routing")
        updateRoutingButtonAppearance();
}

void FXUnitComponent::setSelected(bool sel)
{
    if (selected != sel)
    {
        selected = sel;
        repaint();
    }
}

void FXUnitComponent::setEnabled(bool enabled)
{
    fxUnit.enabled = enabled;
    bypassButton.setToggleState(enabled, juce::dontSendNotification);
    bypassButton.setButtonText(enabled ? "ON" : "BYP");
    repaint();
}

void FXUnitComponent::setDragHover(bool hover, bool isLeft)
{
    dragHover = hover;
    dragHoverLeft = isLeft;
    repaint();
}

//==============================================================================
// FXChainStrip
//==============================================================================

FXChainStrip::FXChainStrip()
{
    busLabel.setFont(juce::Font(12.5f, juce::Font::bold));
    busLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    busLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(busLabel);
    
    addButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    addButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    addButton.setTooltip("Add an effect module to this signal chain.");
    addButton.onClick = [this]() {
        juce::PopupMenu menu;
        menu.addSectionHeader("DYNAMICS");
        menu.addItem(10, "CLIP - Peak Clipper");
        menu.addItem(2,  "CMP - Compressor");
        menu.addItem(11, "TRAN - Transient Shaper");
        menu.addItem(6,  "LIM - Brickwall Limiter");
        menu.addSeparator();
        menu.addSectionHeader("TONE");
        menu.addItem(1,  "EQ - 3-Band Parametric EQ");
        menu.addItem(8,  "FLT - Resonant Filter");
        menu.addSeparator();
        menu.addSectionHeader("STEREO / SPLIT");
        menu.addItem(12, "M/S - Mid/Side Utility");
        menu.addItem(13, "XOVER - 3-Band Multiband");
        menu.addSeparator();
        menu.addSectionHeader("SPACE / COLOR");
        menu.addItem(5,  "SAT - Analog Saturation");
        menu.addItem(3,  "REV - Stereo Reverb");
        menu.addItem(4,  "DLY - Stereo Delay");
        menu.addItem(7,  "CHR - Stereo Chorus");
        
        juce::Component::SafePointer<FXChainStrip> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&addButton),
            [safeThis](int result) {
                if (safeThis == nullptr || result <= 0)
                    return;

                juce::String fxType;
                switch (result)
                {
                    case 1:  fxType = "eq";         break;
                    case 2:  fxType = "compressor"; break;
                    case 3:  fxType = "reverb";     break;
                    case 4:  fxType = "delay";      break;
                    case 5:  fxType = "saturation"; break;
                    case 6:  fxType = "limiter";    break;
                    case 7:  fxType = "chorus";     break;
                    case 8:  fxType = "filter";     break;
                    case 10: fxType = "clipper";    break;
                    case 11: fxType = "transient";  break;
                    case 12: fxType = "ms";         break;
                    case 13: fxType = "multiband";  break;
                    default: return;
                }
                safeThis->addFXUnit(FXChainPanel::makeDefaultUnitForType(fxType));
            });
    };
    addAndMakeVisible(addButton);
}

FXChainStrip::~FXChainStrip() = default;

void FXChainStrip::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();
    
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds.toFloat(), 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(bounds.toFloat().reduced(0.5f), 6.0f, 1.0f);
    
    if (fxUnits.isEmpty())
    {
        auto hintArea = bounds.withTrimmedLeft(84).withTrimmedRight(88);
        g.setColour(AppColours::textSecondary.withAlpha(0.75f));
        g.setFont(juce::Font(12.0f));
        g.drawText("No inserts active - click '+ Add FX' to insert EQ, Compressor, Reverb, Saturation...",
                   hintArea, juce::Justification::centredLeft);
    }
    else if (fxUnits.size() > 1)
    {
        g.setColour(AppColours::textSecondary.withAlpha(0.65f));
        for (int i = 0; i < fxUnits.size() - 1; ++i)
        {
            const auto leftRect = fxUnits[i]->getBounds();
            const auto rightRect = fxUnits[i + 1]->getBounds();
            const float x1 = (float)leftRect.getRight() + 2.0f;
            const float x2 = (float)rightRect.getX() - 2.0f;
            const float y = (float)leftRect.getCentreY();
            if (x2 > x1 + 3.0f)
                g.drawArrow(juce::Line<float>(x1, y, x2, y), 1.6f, 6.0f, 5.0f);
        }
    }
    
    if (dragHoverAtEnd && !fxUnits.isEmpty())
    {
        const int x = fxUnits.getLast()->getRight() + 6;
        g.setColour(AppColours::primaryLight);
        g.fillRect(x, bounds.getY() + 8, 3, bounds.getHeight() - 16);
    }
}

void FXChainStrip::resized()
{
    auto bounds = getLocalBounds().reduced(8, 6);
    busLabel.setBounds(bounds.removeFromLeft(74));
    addButton.setBounds(bounds.removeFromRight(76).withSizeKeepingCentre(74, 28));
    updateLayout();
}

bool FXChainStrip::isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details)
{
    return dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()) != nullptr;
}

void FXChainStrip::itemDragEnter(const juce::DragAndDropTarget::SourceDetails&)
{
    dragHoverAtEnd = true;
    repaint();
}

void FXChainStrip::itemDragMove(const juce::DragAndDropTarget::SourceDetails&)
{
    dragHoverAtEnd = true;
    repaint();
}

void FXChainStrip::itemDragExit(const juce::DragAndDropTarget::SourceDetails&)
{
    dragHoverAtEnd = false;
    repaint();
}

void FXChainStrip::itemDropped(const juce::DragAndDropTarget::SourceDetails& details)
{
    dragHoverAtEnd = false;
    if (auto* sourceUnit = dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()))
    {
        const int srcIdx = getIndexOfUnit(sourceUnit);
        if (srcIdx >= 0 && srcIdx < fxUnits.size() - 1)
            moveUnit(srcIdx, fxUnits.size() - 1);
    }
    clearDragHovers();
}

void FXChainStrip::setChain(const juce::Array<FXUnit>& chain, bool notify)
{
    fxUnits.clear();
    selectedUnit = nullptr;
    
    for (const auto& unit : chain)
    {
        auto* comp = new FXUnitComponent(unit);
        comp->setListener(this);
        fxUnits.add(comp);
        addAndMakeVisible(comp);
    }
    
    updateLayout();
    repaint();
    if (notify)
        listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::addFXUnit(const FXUnit& unit)
{
    insertFXUnit(unit, fxUnits.size());
}

void FXChainStrip::insertFXUnit(const FXUnit& unit, int index)
{
    auto* comp = new FXUnitComponent(unit);
    comp->setListener(this);
    const int clamped = juce::jlimit(0, fxUnits.size(), index);
    fxUnits.insert(clamped, comp);
    addAndMakeVisible(comp);
    
    updateLayout();
    fxUnitClicked(comp);
    repaint();
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::removeFXUnit(int index)
{
    if (index < 0 || index >= fxUnits.size())
        return;

    const bool wasSelected = (fxUnits[index] == selectedUnit);
    if (wasSelected)
        selectedUnit = nullptr;

    fxUnits.remove(index);
    updateLayout();

    if (wasSelected)
    {
        if (!fxUnits.isEmpty())
            fxUnitClicked(fxUnits[juce::jmin(index, fxUnits.size() - 1)]);
        else
            listeners.call([this](Listener& l) { l.fxUnitSelected(this, nullptr); });
    }

    repaint();
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::removeFXUnitById(const juce::String& id)
{
    for (int i = 0; i < fxUnits.size(); ++i)
    {
        if (fxUnits[i]->getFXUnit().id == id)
        {
            removeFXUnit(i);
            return;
        }
    }
}

void FXChainStrip::clearChain(bool notify)
{
    fxUnits.clear();
    selectedUnit = nullptr;
    updateLayout();
    repaint();
    listeners.call([this](Listener& l) { l.fxUnitSelected(this, nullptr); });
    if (notify)
        listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::moveUnit(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= fxUnits.size()) return;
    if (toIndex < 0 || toIndex >= fxUnits.size()) return;
    if (fromIndex == toIndex) return;

    fxUnits.move(fromIndex, toIndex);
    updateLayout();
    repaint();
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

bool FXChainStrip::updateUnitParameter(const juce::String& fxId, const juce::String& paramName, float value)
{
    for (auto* unit : fxUnits)
    {
        if (unit->getFXUnit().id == fxId)
        {
            unit->setParameter(paramName, value);
            return true;
        }
    }
    return false;
}

void FXChainStrip::selectFirstUnit()
{
    if (!fxUnits.isEmpty())
        fxUnitClicked(fxUnits[0]);
    else
    {
        selectedUnit = nullptr;
        listeners.call([this](Listener& l) { l.fxUnitSelected(this, nullptr); });
    }
}

bool FXChainStrip::selectUnitById(const juce::String& id)
{
    if (id.isEmpty())
        return false;

    for (auto* comp : fxUnits)
    {
        if (comp != nullptr && comp->getFXUnit().id == id)
        {
            fxUnitClicked(comp);
            return true;
        }
    }
    return false;
}

void FXChainStrip::clearSelection()
{
    if (selectedUnit != nullptr)
        selectedUnit->setSelected(false);
    selectedUnit = nullptr;
}

void FXChainStrip::setBusName(const juce::String& name)
{
    busName = name;
    busLabel.setText(name, juce::dontSendNotification);
}

juce::Array<FXUnit> FXChainStrip::getChain() const
{
    juce::Array<FXUnit> result;
    for (auto* comp : fxUnits)
        result.add(comp->getFXUnit());
    return result;
}

int FXChainStrip::getIndexOfUnit(FXUnitComponent* unit) const
{
    return fxUnits.indexOf(unit);
}

FXUnitComponent* FXChainStrip::getUnitAtIndex(int index) const
{
    if (index >= 0 && index < fxUnits.size())
        return fxUnits[index];
    return nullptr;
}

void FXChainStrip::fxUnitClicked(FXUnitComponent* unit)
{
    if (selectedUnit != nullptr && selectedUnit != unit)
        selectedUnit->setSelected(false);

    selectedUnit = unit;
    if (selectedUnit != nullptr)
        selectedUnit->setSelected(true);

    listeners.call([this, unit](Listener& l) { l.fxUnitSelected(this, unit); });
}

void FXChainStrip::fxUnitToggled(FXUnitComponent*, bool)
{
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::fxUnitDragStarted(FXUnitComponent*)
{
    clearDragHovers();
}

void FXChainStrip::fxUnitDropped(FXUnitComponent* source, FXUnitComponent* target, bool dropLeft)
{
    const int sourceIndex = getIndexOfUnit(source);
    const int targetIndex = getIndexOfUnit(target);
    if (sourceIndex >= 0 && targetIndex >= 0)
    {
        int newIndex = dropLeft ? targetIndex : targetIndex + 1;
        if (sourceIndex < newIndex)
            --newIndex;
        if (newIndex != sourceIndex)
            moveUnit(sourceIndex, newIndex);
    }
    clearDragHovers();
}

void FXChainStrip::fxUnitRemoveRequested(FXUnitComponent* unit)
{
    const int idx = getIndexOfUnit(unit);
    if (idx >= 0)
        removeFXUnit(idx);
}

void FXChainStrip::fxUnitDuplicateRequested(FXUnitComponent* unit)
{
    const int idx = getIndexOfUnit(unit);
    if (idx >= 0)
    {
        FXUnit copy = unit->getFXUnit();
        copy.id = juce::Uuid().toString();
        insertFXUnit(copy, idx + 1);
    }
}

void FXChainStrip::fxUnitRoutingChanged(FXUnitComponent*, int)
{
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::updateLayout()
{
    auto bounds = getLocalBounds().reduced(8, 6);
    bounds.removeFromLeft(78);   // Bus label
    bounds.removeFromRight(80);  // Add button

    const int count = fxUnits.size();
    if (count == 0)
        return;

    const int spacing = 14;
    const int maxUnitW = 86;
    const int minUnitW = 64;
    const int availW = juce::jmax(minUnitW, bounds.getWidth());
    const int unitW = juce::jlimit(minUnitW, maxUnitW, (availW - spacing * (count - 1)) / count);
    int x = bounds.getX();

    for (auto* unit : fxUnits)
    {
        unit->setBounds(x, bounds.getY(), unitW, bounds.getHeight());
        x += unitW + spacing;
    }
}

void FXChainStrip::clearDragHovers()
{
    dragHoverAtEnd = false;
    for (auto* unit : fxUnits)
        unit->setDragHover(false, false);
    repaint();
}

//==============================================================================
// FXParameterPanel - Pro Rotary Knobs + Interactive Live DSP Curve Visualizer
//==============================================================================

FXParameterPanel::FXParameterPanel()
{
    titleLabel.setFont(juce::Font(13.5f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    titleLabel.setText("Select an effect module above to edit parameters", juce::dontSendNotification);
    addAndMakeVisible(titleLabel);

    subtitleLabel.setFont(juce::Font(11.5f));
    subtitleLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    subtitleLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(subtitleLabel);
}

juce::Colour FXParameterPanel::getActiveAccentColour() const
{
    return hasUnit ? accentForFXType(currentUnit.type) : AppColours::primary;
}

float FXParameterPanel::getParamValue(const juce::String& key, float fallback) const
{
    auto it = currentUnit.parameters.find(key);
    if (it != currentUnit.parameters.end())
        return it->second;
    if (key == "delta")
    {
        auto alt = currentUnit.parameters.find("delta_mode");
        if (alt != currentUnit.parameters.end())
            return alt->second;
    }
    return fallback;
}

juce::String FXParameterPanel::formatParamValue(float val, const ParamSpec& spec)
{
    if (spec.kind == ControlKind::Toggle)
    {
        if (spec.cycleLabels.size() >= 2)
            return val >= 0.5f ? spec.cycleLabels[1] : spec.cycleLabels[0];
        return val >= 0.5f ? "ON" : "OFF";
    }
    if (spec.kind == ControlKind::Cycle && !spec.cycleLabels.isEmpty())
    {
        const int idx = juce::jlimit(0, spec.cycleLabels.size() - 1, (int)std::round(val));
        return spec.cycleLabels[idx];
    }
    if (spec.paramKey == "xover_hz" && val < 40.0f)
        return "OFF";
    if (spec.suffix == " Hz" && val >= 1000.0f)
        return juce::String(val / 1000.0f, 1) + " kHz";
    if (spec.suffix == "%")
        return juce::String((int)std::round(val * 100.0f)) + "%";
    if (spec.suffix == "%raw")
        return juce::String((int)std::round(val)) + "%";
    if (spec.suffix == ":1")
        return juce::String(val, 1) + ":1";
    if ((spec.suffix == " dB" || spec.suffix == " dBFS") && val > 0.05f)
        return "+" + juce::String(val, spec.decimals) + spec.suffix;
    return juce::String(val, spec.decimals) + spec.suffix;
}

void FXParameterPanel::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds, 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(bounds.reduced(0.5f), 6.0f, 1.0f);

    if (hasUnit && !visualizerBounds.isEmpty())
        paintCurveVisualizer(g, visualizerBounds);
}

void FXParameterPanel::paintCurveVisualizer(juce::Graphics& g, juce::Rectangle<float> area) const
{
    // Recessed studio DSP graph canvas
    g.setColour(AppColours::background);
    g.fillRoundedRectangle(area, 5.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(area.reduced(0.5f), 5.0f, 1.0f);

    auto inner = area.reduced(8.0f, 8.0f);
    const auto accent = getActiveAccentColour();

    // Subtle grid lines
    g.setColour(AppColours::border.withAlpha(0.45f));
    for (int i = 1; i < 4; ++i)
    {
        const float gy = inner.getY() + inner.getHeight() * (float)i / 4.0f;
        g.drawHorizontalLine((int)gy, inner.getX(), inner.getRight());
    }
    for (int i = 1; i < 5; ++i)
    {
        const float gx = inner.getX() + inner.getWidth() * (float)i / 5.0f;
        g.drawVerticalLine((int)gx, inner.getY(), inner.getBottom());
    }

    const auto type = normalizeFXType(currentUnit.type);
    juce::Path curve;
    const int samples = 64;

    if (type == "clipper")
    {
        const float driveDb = getParamValue("drive_db", 0.0f);
        const float ceilDb  = getParamValue("ceiling_db", -0.3f);
        const float knee    = juce::jlimit(0.0f, 1.0f, getParamValue("knee", 0.35f));
        const bool deltaOn  = getParamValue("delta", 0.0f) >= 0.5f;
        const float driveLin = std::pow(10.0f, driveDb / 20.0f);
        const float ceilLin  = std::pow(10.0f, ceilDb / 20.0f);
        const float thresh   = 1.0f - 0.5f * knee;

        // Unity diagonal and ceiling lines
        g.setColour(AppColours::textSecondary.withAlpha(0.30f));
        g.drawLine(inner.getX(), inner.getBottom(), inner.getRight(), inner.getY(), 1.0f);

        const float ceilPosY = inner.getCentreY() - ceilLin * (inner.getHeight() * 0.45f);
        const float ceilNegY = inner.getCentreY() + ceilLin * (inner.getHeight() * 0.45f);
        g.setColour(accent.withAlpha(0.45f));
        g.drawHorizontalLine((int)ceilPosY, inner.getX(), inner.getRight());
        g.drawHorizontalLine((int)ceilNegY, inner.getX(), inner.getRight());

        auto shapeClip = [ceilLin, knee, thresh](float xd) -> float {
            const float u = xd / juce::jmax(1.0e-5f, ceilLin);
            const float au = std::abs(u);
            const float sgn = (u >= 0.0f) ? 1.0f : -1.0f;
            float y = u;
            if (au > thresh)
            {
                if (knee < 1.0e-4f)
                    y = sgn;
                else
                {
                    const float span = juce::jmax(1.0e-4f, 1.0f - thresh);
                    y = sgn * (thresh + span * std::tanh((au - thresh) / span));
                }
            }
            return y * ceilLin;
        };

        juce::Path deltaPath;
        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float x = -1.0f + 2.0f * t;
            const float xd = x * driveLin;
            const float yc = shapeClip(xd);
            const float px = inner.getX() + t * inner.getWidth();
            const float py = inner.getCentreY() - juce::jlimit(-1.05f, 1.05f, yc) * (inner.getHeight() * 0.45f);
            if (i == 0) curve.startNewSubPath(px, py);
            else curve.lineTo(px, py);

            if (deltaOn)
            {
                const float yd = juce::jlimit(-1.05f, 1.05f, xd - yc);
                const float dy = inner.getCentreY() - yd * (inner.getHeight() * 0.45f);
                if (i == 0) deltaPath.startNewSubPath(px, dy);
                else deltaPath.lineTo(px, dy);
            }
        }
        g.setColour(deltaOn ? accent.withAlpha(0.45f) : accent);
        g.strokePath(curve, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        if (deltaOn)
        {
            g.setColour(AppColours::mpcAmber);
            g.strokePath(deltaPath, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }
    else if (type == "transient")
    {
        const float atkDb = getParamValue("attack_db", 0.0f);
        const float susDb = getParamValue("sustain_db", 0.0f);
        const float atkMul = std::pow(10.0f, atkDb / 36.0f);
        const float susMul = std::pow(10.0f, susDb / 36.0f);

        juce::Path dryCurve;
        juce::Path fillPath;
        fillPath.startNewSubPath(inner.getX(), inner.getBottom());
        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float onset = (t < 0.16f) ? std::sin((t / 0.16f) * juce::MathConstants<float>::halfPi)
                                            : std::exp(-(t - 0.16f) * 6.5f);
            const float tail = (t < 0.16f) ? 0.0f : 0.36f * std::exp(-(t - 0.16f) * 2.2f);
            const float dryEnv = juce::jlimit(0.0f, 1.0f, 0.58f * onset + tail);
            const float wetEnv = juce::jlimit(0.0f, 0.98f, 0.58f * onset * atkMul + tail * susMul);

            const float px = inner.getX() + t * inner.getWidth();
            const float dryY = inner.getBottom() - dryEnv * inner.getHeight() * 0.90f;
            const float wetY = inner.getBottom() - wetEnv * inner.getHeight() * 0.90f;
            if (i == 0)
            {
                dryCurve.startNewSubPath(px, dryY);
                curve.startNewSubPath(px, wetY);
            }
            else
            {
                dryCurve.lineTo(px, dryY);
                curve.lineTo(px, wetY);
            }
            fillPath.lineTo(px, wetY);
        }
        fillPath.lineTo(inner.getRight(), inner.getBottom());
        fillPath.closeSubPath();

        g.setColour(AppColours::textSecondary.withAlpha(0.35f));
        g.strokePath(dryCurve, juce::PathStrokeType(1.3f));
        g.setColour(accent.withAlpha(0.20f));
        g.fillPath(fillPath);
        g.setColour(accent);
        g.strokePath(curve, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    else if (type == "ms")
    {
        const float width   = juce::jlimit(0.0f, 2.0f, getParamValue("width", 1.0f));
        const float midDb   = getParamValue("mid_gain", 0.0f);
        const float sideDb  = getParamValue("side_gain", 0.0f);
        const float xoverHz = getParamValue("xover_hz", 0.0f);

        const float cx = inner.getCentreX();
        const float cy = inner.getCentreY();
        const float rx = inner.getWidth() * 0.42f * juce::jlimit(0.05f, 1.0f, (width * 0.5f) * std::pow(10.0f, sideDb / 36.0f));
        const float ry = inner.getHeight() * 0.44f * juce::jlimit(0.18f, 1.0f, 0.65f * std::pow(10.0f, midDb / 36.0f));

        // Axes
        g.setColour(AppColours::textSecondary.withAlpha(0.35f));
        g.drawHorizontalLine((int)cy, inner.getX(), inner.getRight());
        g.drawVerticalLine((int)cx, inner.getY(), inner.getBottom());

        // Stereo diamond field
        juce::Path diamond;
        diamond.startNewSubPath(cx, cy - ry);
        diamond.lineTo(cx + rx, cy);
        diamond.lineTo(cx, cy + ry);
        diamond.lineTo(cx - rx, cy);
        diamond.closeSubPath();
        g.setColour(accent.withAlpha(0.22f));
        g.fillPath(diamond);
        g.setColour(accent);
        g.strokePath(diamond, juce::PathStrokeType(2.0f));

        if (xoverHz >= 40.0f)
        {
            g.setColour(AppColours::mpcAmber);
            g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
            g.drawText("MONO < " + juce::String((int)std::round(xoverHz)) + " Hz",
                       inner.toNearestInt().removeFromBottom(14), juce::Justification::centredRight);
        }
    }
    else if (type == "multiband")
    {
        const float xlo   = juce::jlimit(60.0f, 600.0f, getParamValue("xover_low_hz", 180.0f));
        const float xhi   = juce::jlimit(1200.0f, 10000.0f, getParamValue("xover_high_hz", 3200.0f));
        const float loDb  = getParamValue("low_gain_db", 0.0f);
        const float midDb = getParamValue("mid_gain_db", 0.0f);
        const float hiDb  = getParamValue("high_gain_db", 0.0f);
        const int solo    = juce::jlimit(0, 3, (int)std::round(getParamValue("band_solo", 0.0f)));

        g.setColour(AppColours::textSecondary.withAlpha(0.35f));
        g.drawHorizontalLine((int)inner.getCentreY(), inner.getX(), inner.getRight());

        auto freqToX = [&inner](float hz) {
            const float t = juce::jlimit(0.0f, 1.0f, std::log10(juce::jmax(20.0f, hz) / 20.0f) / 3.0f);
            return inner.getX() + t * inner.getWidth();
        };
        const float x1 = freqToX(xlo);
        const float x2 = freqToX(xhi);

        auto drawBand = [&](float startX, float endX, float gainDb, juce::Colour col, bool active) {
            const float y0 = inner.getCentreY();
            const float yVal = y0 - (juce::jlimit(-18.0f, 12.0f, gainDb) / 18.0f) * (inner.getHeight() * 0.44f);
            juce::Rectangle<float> bandRect(startX, juce::jmin(y0, yVal), juce::jmax(2.0f, endX - startX), std::abs(yVal - y0));
            g.setColour(col.withAlpha(active ? 0.24f : 0.07f));
            g.fillRect(bandRect);
            g.setColour(col.withAlpha(active ? 0.95f : 0.28f));
            g.drawLine(startX, yVal, endX, yVal, 2.2f);
        };

        drawBand(inner.getX(), x1, loDb,  juce::Colour(UI::SciTerms::Accents::kEq),    solo == 0 || solo == 1);
        drawBand(x1, x2,           midDb, accent,                                      solo == 0 || solo == 2);
        drawBand(x2, inner.getRight(), hiDb, juce::Colour(UI::SciTerms::Accents::kMs), solo == 0 || solo == 3);

        // Crossover vertical markers
        g.setColour(AppColours::textPrimary.withAlpha(0.65f));
        g.drawVerticalLine((int)x1, inner.getY(), inner.getBottom());
        g.drawVerticalLine((int)x2, inner.getY(), inner.getBottom());
    }
    else if (type == "eq")
    {
        const float lowDb = getParamValue("low_gain", 0.0f);
        const float midDb = getParamValue("mid_gain", 0.0f);
        const float highDb = getParamValue("high_gain", 0.0f);
        const float rawLowFreq = getParamValue("low_freq", 180.0f);
        const float rawHighFreq = getParamValue("high_freq", 5000.0f);
        const float lowFreq = std::isfinite(rawLowFreq) ? juce::jmax(20.0f, rawLowFreq) : 180.0f;
        const float highFreq = std::isfinite(rawHighFreq) ? juce::jmax(20.0f, rawHighFreq) : 5000.0f;

        // Zero-dB reference line
        g.setColour(AppColours::textSecondary.withAlpha(0.35f));
        g.drawHorizontalLine((int)inner.getCentreY(), inner.getX(), inner.getRight());

        auto freqAtT = [](float t) { return 20.0f * std::pow(1000.0f, t); }; // 20 Hz .. 20 kHz log
        const float midFreq = std::sqrt(juce::jmax(40.0f, lowFreq) * juce::jmax(200.0f, highFreq));

        juce::Path fillPath;
        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float f = freqAtT(t);
            const float logF = std::log2(f);
            const float lowInfluence = 1.0f / (1.0f + std::exp((logF - std::log2(lowFreq)) * 2.4f));
            const float highInfluence = 1.0f / (1.0f + std::exp((std::log2(highFreq) - logF) * 2.4f));
            const float midDist = (logF - std::log2(midFreq)) / 1.15f;
            const float midInfluence = std::exp(-0.5f * midDist * midDist);

            const float db = juce::jlimit(-14.0f, 14.0f, lowDb * lowInfluence + midDb * midInfluence + highDb * highInfluence);
            const float px = inner.getX() + t * inner.getWidth();
            const float py = inner.getCentreY() - (db / 14.0f) * (inner.getHeight() * 0.46f);

            if (i == 0)
            {
                curve.startNewSubPath(px, py);
                fillPath.startNewSubPath(px, inner.getCentreY());
                fillPath.lineTo(px, py);
            }
            else
            {
                curve.lineTo(px, py);
                fillPath.lineTo(px, py);
            }
        }
        fillPath.lineTo(inner.getRight(), inner.getCentreY());
        fillPath.closeSubPath();

        g.setColour(accent.withAlpha(0.18f));
        g.fillPath(fillPath);
        g.setColour(accent);
        g.strokePath(curve, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    else if (type == "compressor" || type == "comp" || type == "limiter" || type == "lim")
    {
        const bool isLim = (type == "limiter" || type == "lim");
        const float thresh = isLim ? getParamValue("ceiling", -1.0f) : getParamValue("threshold", -18.0f);
        const float ratio = isLim ? 25.0f : juce::jmax(1.0f, getParamValue("ratio", 4.0f));
        const float makeup = isLim ? 0.0f : getParamValue("makeup", 0.0f);

        // Unity 1:1 reference line
        g.setColour(AppColours::textSecondary.withAlpha(0.35f));
        g.drawLine(inner.getX(), inner.getBottom(), inner.getRight(), inner.getY(), 1.0f);

        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float inDb = -60.0f + t * 60.0f;
            float outDb = inDb;
            if (inDb > thresh)
                outDb = thresh + (inDb - thresh) / ratio;
            outDb = juce::jlimit(-60.0f, 0.0f, outDb + makeup * 0.35f);

            const float px = inner.getX() + t * inner.getWidth();
            const float py = inner.getBottom() - ((outDb + 60.0f) / 60.0f) * inner.getHeight();
            if (i == 0) curve.startNewSubPath(px, py);
            else curve.lineTo(px, py);
        }
        g.setColour(accent);
        g.strokePath(curve, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // Knee marker dot
        const float kt = juce::jlimit(0.0f, 1.0f, (thresh + 60.0f) / 60.0f);
        const float kx = inner.getX() + kt * inner.getWidth();
        const float ky = inner.getBottom() - juce::jlimit(0.0f, 1.0f, (thresh + makeup * 0.35f + 60.0f) / 60.0f) * inner.getHeight();
        g.setColour(AppColours::textPrimary);
        g.fillEllipse(kx - 3.5f, ky - 3.5f, 7.0f, 7.0f);
    }
    else if (type == "saturation" || type == "sat" || type == "distortion")
    {
        const float rawDriveParam = getParamValue("drive", 35.0f);
        const float drive = juce::jmax(0.1f, 1.0f + (std::isfinite(rawDriveParam) ? rawDriveParam : 35.0f) * 0.09f);
        const float rawMix = getParamValue("mix", 0.5f);
        const float mix = juce::jlimit(0.0f, 1.0f, std::isfinite(rawMix) ? rawMix : 0.5f);
        const float denom = juce::jmax(1.0e-4f, std::tanh(drive));

        g.setColour(AppColours::textSecondary.withAlpha(0.3f));
        g.drawLine(inner.getX(), inner.getBottom(), inner.getRight(), inner.getY(), 1.0f);

        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float x = -1.0f + 2.0f * t;
            const float wet = std::tanh(x * drive) / denom;
            const float y = x * (1.0f - mix) + wet * mix;
            const float px = inner.getX() + t * inner.getWidth();
            const float py = inner.getCentreY() - y * (inner.getHeight() * 0.45f);
            if (i == 0) curve.startNewSubPath(px, py);
            else curve.lineTo(px, py);
        }
        g.setColour(accent);
        g.strokePath(curve, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    else if (type == "reverb" || type == "rev")
    {
        const float decay = getParamValue("decay", 2.2f);
        const float mix = getParamValue("mix", 0.3f);
        const float preDelay = getParamValue("pre_delay", 15.0f) / 100.0f;

        const float startX = inner.getX() + preDelay * inner.getWidth() * 0.25f;
        juce::Path fillPath;
        fillPath.startNewSubPath(startX, inner.getBottom());
        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float amp = std::exp(-t * (6.5f / juce::jmax(0.4f, decay))) * (0.35f + 0.65f * mix);
            const float px = startX + t * (inner.getRight() - startX);
            const float py = inner.getBottom() - amp * inner.getHeight() * 0.9f;
            if (i == 0) curve.startNewSubPath(px, py);
            else curve.lineTo(px, py);
            fillPath.lineTo(px, py);
        }
        fillPath.lineTo(inner.getRight(), inner.getBottom());
        fillPath.closeSubPath();
        g.setColour(accent.withAlpha(0.20f));
        g.fillPath(fillPath);
        g.setColour(accent);
        g.strokePath(curve, juce::PathStrokeType(2.0f));
    }
    else if (type == "delay")
    {
        const float fb = getParamValue("feedback", 0.4f);
        const float mix = getParamValue("mix", 0.35f);
        const int taps = 6;
        const float tapSpacing = inner.getWidth() / (float)(taps + 1);
        for (int i = 0; i < taps; ++i)
        {
            const float amp = std::pow(juce::jlimit(0.15f, 0.92f, fb), (float)i) * (0.4f + 0.6f * mix);
            const float h = amp * inner.getHeight() * 0.88f;
            const float x = inner.getX() + (i + 1) * tapSpacing;
            g.setColour(accent.withAlpha(1.0f - i * 0.12f));
            g.fillRoundedRectangle(x - 4.0f, inner.getBottom() - h, 8.0f, h, 2.5f);
        }
    }
    else
    {
        // Filter / Chorus smooth response curve
        const float cutoff = getParamValue("cutoff", 0.65f);
        const float res = getParamValue("resonance", 0.25f);
        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            float y = 0.65f;
            if (type == "filter")
            {
                const float knee = juce::jlimit(0.15f, 0.88f, cutoff);
                const float dist = (t - knee) / 0.08f;
                const float peak = res * 0.35f * std::exp(-0.5f * dist * dist);
                const float slope = (t > knee) ? std::max(0.05f, 0.65f - (t - knee) * 2.2f) : 0.65f;
                y = juce::jlimit(0.05f, 0.95f, slope + peak);
            }
            else
            {
                y = 0.5f + 0.32f * std::sin(t * juce::MathConstants<float>::twoPi * 2.0f);
            }
            const float px = inner.getX() + t * inner.getWidth();
            const float py = inner.getBottom() - y * inner.getHeight();
            if (i == 0) curve.startNewSubPath(px, py);
            else curve.lineTo(px, py);
        }
        g.setColour(accent);
        g.strokePath(curve, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    // Corner caption
    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    juce::String caption = currentUnit.displayName.toUpperCase() + " CURVE";
    if (type == "clipper" && getParamValue("delta", 0.0f) >= 0.5f)
        caption = "CLIP " + UI::SciTerms::symDelta() + " DELTA";
    g.drawText(caption,
               area.reduced(8.0f, 3.0f).removeFromTop(14.0f),
               juce::Justification::centredLeft);
}

void FXParameterPanel::resized()
{
    auto bounds = getLocalBounds().reduced(10, 6);

    auto header = bounds.removeFromTop(22);
    titleLabel.setBounds(header.removeFromLeft(header.getWidth() * 60 / 100));
    subtitleLabel.setBounds(header);
    bounds.removeFromTop(6);

    if (!hasUnit || controlWidgets.isEmpty())
    {
        visualizerBounds = {};
        return;
    }

    // Left: Interactive DSP curve visualizer
    const int visW = juce::jlimit(140, 235, bounds.getWidth() * 32 / 100);
    visualizerBounds = bounds.removeFromLeft(visW).toFloat();
    bounds.removeFromLeft(10);

    // Right: Responsive 1-row or 2-row grid of rotary knobs and toggle pills
    const int count = controlWidgets.size();
    const bool useTwoRows = (count > 5) || (bounds.getWidth() / juce::jmax(1, count) < 58 && count > 3);
    const int rows = useTwoRows ? 2 : 1;
    const int colsPerRow = (count + rows - 1) / rows;
    const int rowH = juce::jmax(54, bounds.getHeight() / rows);

    for (int i = 0; i < count; ++i)
    {
        const int r = i / colsPerRow;
        const int c = i % colsPerRow;
        const int itemsInThisRow = (r == rows - 1) ? (count - r * colsPerRow) : colsPerRow;
        const int colW = juce::jmax(52, bounds.getWidth() / juce::jmax(1, itemsInThisRow));

        auto cell = juce::Rectangle<int>(bounds.getX() + c * colW,
                                         bounds.getY() + r * rowH,
                                         colW,
                                         rowH).reduced(2, 2);
        const int labelH = rows == 2 ? 14 : 16;
        nameLabels[i]->setBounds(cell.removeFromTop(labelH));
        valueLabels[i]->setBounds(cell.removeFromBottom(labelH));

        if (paramSpecs[(size_t)i].kind == ControlKind::Rotary)
        {
            const int maxSide = (rows == 2) ? 46 : 64;
            const int knobSide = juce::jlimit(28, maxSide, juce::jmin(cell.getWidth(), cell.getHeight()));
            controlWidgets[i]->setBounds(cell.withSizeKeepingCentre(knobSide, knobSide));
        }
        else
        {
            const int btnW = juce::jlimit(36, 62, cell.getWidth() - 4);
            const int btnH = juce::jlimit(20, 28, cell.getHeight() - 2);
            controlWidgets[i]->setBounds(cell.withSizeKeepingCentre(btnW, btnH));
        }
    }
}

void FXParameterPanel::setFXUnit(const FXUnit& unit)
{
    currentUnit = unit;
    hasUnit = true;
    titleLabel.setText(unit.displayName + " (" + shortCodeForFXType(unit.type) + ") Inspector",
                       juce::dontSendNotification);
    setUnitEnabled(unit.enabled);
    updateControls();
    repaint();
}

void FXParameterPanel::setUnitEnabled(bool enabled)
{
    if (!hasUnit)
        return;
    currentUnit.enabled = enabled;
    subtitleLabel.setText(enabled ? "Active | Real-time atomic DSP" : "Bypassed", juce::dontSendNotification);
    subtitleLabel.setColour(juce::Label::textColourId,
                            enabled ? AppColours::success : AppColours::textDisabled);
    repaint();
}

void FXParameterPanel::clearFXUnit()
{
    hasUnit = false;
    currentUnit = {};
    titleLabel.setText("Select an effect module above to edit parameters", juce::dontSendNotification);
    subtitleLabel.setText("", juce::dontSendNotification);
    paramSpecs.clear();
    knobDragging.clear();
    controlWidgets.clear();
    nameLabels.clear();
    valueLabels.clear();
    visualizerBounds = {};
    repaint();
}

void FXParameterPanel::updateControls()
{
    paramSpecs.clear();
    knobDragging.clear();
    controlWidgets.clear();
    nameLabels.clear();
    valueLabels.clear();

    using namespace UI::SciTerms;
    const auto type = normalizeFXType(currentUnit.type);
    if (type == "clipper")
    {
        paramSpecs = {
            { "DRV dB",   "drive_db",   " dB",   0.0f,  24.0f,   0.0f, 1, tooltipFor("drive_db"), ControlKind::Rotary, {} },
            { "CEIL",     "ceiling_db", " dBFS", -18.0f, 0.0f,  -0.3f, 1, tooltipFor("ceiling_db"), ControlKind::Rotary, {} },
            { "KNEE %",   "knee",       "%",     0.0f,   1.0f,  0.35f, 0, tooltipFor("knee"), ControlKind::Rotary, {} },
            { symDelta(), "delta",      "",      0.0f,   1.0f,   0.0f, 0, tooltipFor("delta_mode"), ControlKind::Toggle, { "OFF", "DELTA" } },
            { "OS",       "oversample", "",      0.0f,   1.0f,   0.0f, 0, "Oversampling mode: 1x low latency or 2x anti-aliased clipping.", ControlKind::Toggle, { "1x", "2x" } },
            { "OUT dB",   "output_db",  " dB",  -12.0f, 12.0f,   0.0f, 1, "Post-clipper output trim level (-12 to +12 dB).", ControlKind::Rotary, {} },
            { "MIX %",    "mix",        "%",     0.0f,   1.0f,   1.0f, 0, "Dry/wet parallel clipper blend (0% dry to 100% clipped).", ControlKind::Rotary, {} }
        };
    }
    else if (type == "transient")
    {
        paramSpecs = {
            { "ATK dB",  "attack_db",      " dB", -18.0f,  18.0f,  0.0f, 1, tooltipFor("attack_db"), ControlKind::Rotary, {} },
            { "SUS dB",  "sustain_db",     " dB", -18.0f,  18.0f,  0.0f, 1, tooltipFor("sustain_db"), ControlKind::Rotary, {} },
            { "SENS ms", "sensitivity_ms", " ms",   1.0f,  30.0f, 15.0f, 0, tooltipFor("sensitivity_ms"), ControlKind::Rotary, {} },
            { "SC Hz",   "sc_hpf_hz",      " Hz",  20.0f, 500.0f, 20.0f, 0, tooltipFor("sc_hpf_hz"), ControlKind::Rotary, {} },
            { "OUT dB",  "output_db",      " dB", -12.0f,  12.0f,  0.0f, 1, "Post-transient shaper output trim (-12 to +12 dB).", ControlKind::Rotary, {} },
            { "MIX %",   "mix",            "%",     0.0f,   1.0f,  1.0f, 0, "Dry/wet parallel transient blend (0% dry to 100% wet).", ControlKind::Rotary, {} }
        };
    }
    else if (type == "ms")
    {
        paramSpecs = {
            { "WID %",    "width",     "%",    0.0f,   2.0f, 1.0f, 0, tooltipFor("width"), ControlKind::Rotary, {} },
            { "MID dB",   "mid_gain",  " dB", -12.0f, 12.0f, 0.0f, 1, tooltipFor("mid_gain"), ControlKind::Rotary, {} },
            { "SIDE dB",  "side_gain", " dB", -12.0f, 12.0f, 0.0f, 1, tooltipFor("side_gain"), ControlKind::Rotary, {} },
            { "XOVER Hz", "xover_hz",  " Hz",  0.0f, 500.0f, 0.0f, 0, "Bass-mono crossover (OFF or 40 to 500 Hz): keeps low frequencies strictly centered.", ControlKind::Rotary, {} }
        };
    }
    else if (type == "multiband")
    {
        paramSpecs = {
            { "XLO Hz", "xover_low_hz",  " Hz",   60.0f,   600.0f,  180.0f, 0, tooltipFor("xo1_hz"), ControlKind::Rotary, {} },
            { "XHI Hz", "xover_high_hz", " Hz", 1200.0f, 10000.0f, 3200.0f, 0, tooltipFor("xo2_hz"), ControlKind::Rotary, {} },
            { "LO dB",  "low_gain_db",   " dB",  -18.0f,    12.0f,    0.0f, 1, "Low band output gain (-18 to +12 dB) below XLO Hz.", ControlKind::Rotary, {} },
            { "MID dB", "mid_gain_db",   " dB",  -18.0f,    12.0f,    0.0f, 1, "Mid band output gain (-18 to +12 dB) between XLO and XHI Hz.", ControlKind::Rotary, {} },
            { "HI dB",  "high_gain_db",  " dB",  -18.0f,    12.0f,    0.0f, 1, "High band output gain (-18 to +12 dB) above XHI Hz.", ControlKind::Rotary, {} },
            { "LO W",   "low_width",     "%",      0.0f,     2.0f,    1.0f, 0, "Low band stereo width (0% mono bass, 100% unity, 200% wide).", ControlKind::Rotary, {} },
            { "MID W",  "mid_width",     "%",      0.0f,     2.0f,    1.0f, 0, "Mid band stereo width (0% mono, 100% unity, 200% wide).", ControlKind::Rotary, {} },
            { "HI W",   "high_width",    "%",      0.0f,     2.0f,    1.0f, 0, "High band stereo width (0% mono, 100% unity, 200% wide).", ControlKind::Rotary, {} },
            { "SOLO",   "band_solo",     "",       0.0f,     3.0f,    0.0f, 0, "Solo audition a single crossover band: ALL, LO, MID, or HI.", ControlKind::Cycle, { "ALL", "LO", "MID", "HI" } }
        };
    }
    else if (type == "eq")
    {
        paramSpecs = {
            { "LO dB", "low_gain",  " dB",  -12.0f,    12.0f,    0.0f, 1, "Low shelf equalizer gain (-12 to +12 dB).", ControlKind::Rotary, {} },
            { "MID dB","mid_gain",  " dB",  -12.0f,    12.0f,    0.0f, 1, "Midrange peaking equalizer gain (-12 to +12 dB).", ControlKind::Rotary, {} },
            { "HI dB", "high_gain", " dB",  -12.0f,    12.0f,    0.0f, 1, "High shelf equalizer gain (-12 to +12 dB).", ControlKind::Rotary, {} },
            { "Fc LO", "low_freq",  " Hz",   50.0f,   500.0f,  180.0f, 0, "Low shelf corner frequency (50 to 500 Hz).", ControlKind::Rotary, {} },
            { "Fc HI", "high_freq", " Hz", 1800.0f, 12000.0f, 5000.0f, 0, "High shelf corner frequency (1.8 to 12 kHz).", ControlKind::Rotary, {} }
        };
    }
    else if (type == "compressor")
    {
        paramSpecs = {
            { "THR dB",  "threshold", " dB", -60.0f,    0.0f, -18.0f, 1, "Compressor threshold (-60 to 0 dB) where gain reduction starts.", ControlKind::Rotary, {} },
            { "RAT :1",  "ratio",     ":1",    1.0f,   20.0f,   4.0f, 1, "Compression ratio (1:1 bypass to 20:1 heavy limiting).", ControlKind::Rotary, {} },
            { "ATK ms",  "attack",    " ms",   0.5f,  100.0f,  12.0f, 1, "Compressor attack time in milliseconds.", ControlKind::Rotary, {} },
            { "REL ms",  "release",   " ms",  10.0f, 1000.0f, 140.0f, 0, "Compressor release recovery time in milliseconds.", ControlKind::Rotary, {} },
            { "MKUP dB", "makeup",    " dB",   0.0f,   24.0f,   2.0f, 1, "Post-compression makeup gain (0 to +24 dB).", ControlKind::Rotary, {} }
        };
    }
    else if (type == "reverb")
    {
        paramSpecs = {
            { "SIZE %",  "room_size", "%",    0.0f,   1.0f,  0.55f, 0, "Reverb room size and reflection density.", ControlKind::Rotary, {} },
            { "DEC s",   "decay",     " s",   0.2f,  10.0f,  2.2f,  1, "Reverb tail decay duration in seconds.", ControlKind::Rotary, {} },
            { "DAMP %",  "damping",   "%",    0.0f,   1.0f,  0.45f, 0, "High-frequency absorption in the reverb tail.", ControlKind::Rotary, {} },
            { "MIX %",   "mix",       "%",    0.0f,   1.0f,  0.28f, 0, "Dry/wet stereo reverb blend.", ControlKind::Rotary, {} },
            { "PRED ms", "pre_delay", " ms",  0.0f, 100.0f, 15.0f,  0, "Initial pre-delay time before reverb reflections start.", ControlKind::Rotary, {} }
        };
    }
    else if (type == "delay")
    {
        paramSpecs = {
            { "TIME ms", "time_ms",  " ms",   20.0f,  1200.0f,  280.0f, 0, "Stereo delay echo time in milliseconds.", ControlKind::Rotary, {} },
            { "FB %",    "feedback", "%",      0.0f,     0.92f,   0.38f, 0, "Delay feedback regeneration amount.", ControlKind::Rotary, {} },
            { "MIX %",   "mix",      "%",      0.0f,     1.0f,    0.30f, 0, "Dry/wet stereo delay blend.", ControlKind::Rotary, {} },
            { "HPF Hz",  "hp_freq",  " Hz",   20.0f,  2000.0f,  160.0f, 0, "Wet delay high-pass filter cutoff.", ControlKind::Rotary, {} },
            { "LPF Hz",  "lp_freq",  " Hz", 1000.0f, 18000.0f, 6500.0f, 0, "Wet delay low-pass filter cutoff.", ControlKind::Rotary, {} }
        };
    }
    else if (type == "saturation")
    {
        paramSpecs = {
            { "DRV %",  "drive",  "%raw", 0.0f, 100.0f, 35.0f, 0, "Analog tape/tube harmonic saturation drive.", ControlKind::Rotary, {} },
            { "MIX %",  "mix",    "%",    0.0f,   1.0f,  0.5f, 0, "Dry/wet parallel saturation blend.", ControlKind::Rotary, {} },
            { "TONE %", "tone",   "%",    0.0f,   1.0f,  0.5f, 0, "Post-saturation tilt tone balance.", ControlKind::Rotary, {} },
            { "OUT dB", "output", " dB", -12.0f, 12.0f,  0.0f, 1, "Post-saturation output trim level.", ControlKind::Rotary, {} }
        };
    }
    else if (type == "limiter")
    {
        paramSpecs = {
            { "CEIL",    "ceiling", " dBFS", -12.0f,   0.0f, -1.0f, 1, tooltipFor("ceiling_db"), ControlKind::Rotary, {} },
            { "REL ms",  "release", " ms",    10.0f, 500.0f, 80.0f, 0, "Brickwall limiter release recovery time.", ControlKind::Rotary, {} },
            { "GAIN dB", "gain",    " dB",     0.0f,  18.0f,  2.0f, 1, "Pre-limiter input drive gain for loudness.", ControlKind::Rotary, {} }
        };
    }
    else if (type == "chorus")
    {
        paramSpecs = {
            { "LFO Hz", "rate",  " Hz", 0.1f, 6.0f, 1.2f, 1, "Stereo chorus modulation LFO rate in Hz.", ControlKind::Rotary, {} },
            { "DEP %",  "depth", "%",   0.0f, 1.0f, 0.45f, 0, "Stereo chorus pitch-modulation depth.", ControlKind::Rotary, {} },
            { "MIX %",  "mix",   "%",   0.0f, 1.0f, 0.35f, 0, "Dry/wet stereo chorus blend.", ControlKind::Rotary, {} }
        };
    }
    else
    {
        paramSpecs = {
            { "Fc %",  "cutoff",    "%", 0.05f, 1.0f,  0.7f,  0, "Insert resonant filter cutoff frequency.", ControlKind::Rotary, {} },
            { "Q",     "resonance", "%", 0.0f,  0.95f, 0.25f, 0, "Insert filter resonance peak emphasis.", ControlKind::Rotary, {} },
            { "MIX %", "mix",       "%", 0.0f,  1.0f,  1.0f,  0, "Dry/wet filter blend.", ControlKind::Rotary, {} }
        };
    }

    knobDragging.assign(paramSpecs.size(), false);
    const auto accent = getActiveAccentColour();

    for (size_t i = 0; i < paramSpecs.size(); ++i)
    {
        const auto spec = paramSpecs[i];
        const float initialVal = getParamValue(spec.paramKey, spec.defaultVal);
        currentUnit.parameters[spec.paramKey] = initialVal;

        auto* nLabel = nameLabels.add(new juce::Label({}, spec.displayLabel));
        nLabel->setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        nLabel->setColour(juce::Label::textColourId, AppColours::textSecondary);
        nLabel->setJustificationType(juce::Justification::centred);
        addAndMakeVisible(nLabel);

        auto* vLabel = valueLabels.add(new juce::Label({}, formatParamValue(initialVal, spec)));
        vLabel->setFont(juce::Font(juce::FontOptions(10.5f)));
        vLabel->setColour(juce::Label::textColourId, AppColours::textPrimary);
        vLabel->setJustificationType(juce::Justification::centred);
        addAndMakeVisible(vLabel);

        const juce::String tip = spec.tooltip.isNotEmpty()
            ? spec.tooltip
            : (spec.displayLabel + " parameter (double-click to reset).");

        if (spec.kind == ControlKind::Rotary)
        {
            auto* knob = new juce::Slider(juce::Slider::RotaryHorizontalVerticalDrag,
                                          juce::Slider::NoTextBox);
            controlWidgets.add(knob);
            knob->setRange(spec.minVal, spec.maxVal);
            knob->setDoubleClickReturnValue(true, spec.defaultVal);
            knob->setValue(initialVal, juce::dontSendNotification);
            knob->setColour(juce::Slider::rotarySliderFillColourId, accent);
            knob->setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
            knob->setTooltip(tip);
            addAndMakeVisible(knob);

            knob->onDragStart = [this, i]() {
                if (i < knobDragging.size())
                    knobDragging[i] = true;
            };
            knob->onValueChange = [this, i, knob, vLabel, spec]() {
                const float val = (float)knob->getValue();
                currentUnit.parameters[spec.paramKey] = val;
                vLabel->setText(formatParamValue(val, spec), juce::dontSendNotification);
                repaint();
                juce::Component::SafePointer<FXParameterPanel> safeThis(this);
                const juce::String unitId = currentUnit.id;
                listeners.call([&unitId, &spec, val](Listener& l) {
                    l.parameterLiveChanged(unitId, spec.paramKey, val);
                });
                if (safeThis == nullptr)
                    return;
                const bool isDragging = (i < safeThis->knobDragging.size()) && safeThis->knobDragging[i];
                if (!isDragging)
                {
                    listeners.call([&unitId, &spec, val](Listener& l) {
                        l.parameterChanged(unitId, spec.paramKey, val);
                    });
                }
            };
            knob->onDragEnd = [this, i, knob, spec]() {
                if (i >= knobDragging.size() || !knobDragging[i])
                    return;
                knobDragging[i] = false;
                const float val = (float)knob->getValue();
                currentUnit.parameters[spec.paramKey] = val;
                const juce::String unitId = currentUnit.id;
                listeners.call([&unitId, &spec, val](Listener& l) {
                    l.parameterChanged(unitId, spec.paramKey, val);
                });
            };
        }
        else if (spec.kind == ControlKind::Toggle)
        {
            const bool isOn = initialVal >= 0.5f;
            auto* btn = new juce::TextButton(formatParamValue(initialVal, spec));
            controlWidgets.add(btn);
            btn->setClickingTogglesState(true);
            btn->setToggleState(isOn, juce::dontSendNotification);
            btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            btn->setColour(juce::TextButton::buttonOnColourId, accent.withAlpha(0.35f));
            btn->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
            btn->setColour(juce::TextButton::textColourOnId, accent.brighter(0.25f));
            btn->setTooltip(tip);
            addAndMakeVisible(btn);

            btn->onClick = [this, btn, vLabel, spec]() {
                const float val = btn->getToggleState() ? 1.0f : 0.0f;
                currentUnit.parameters[spec.paramKey] = val;
                const auto text = formatParamValue(val, spec);
                btn->setButtonText(text);
                vLabel->setText(text, juce::dontSendNotification);
                repaint();
                listeners.call([this, &spec, val](Listener& l) {
                    l.parameterLiveChanged(currentUnit.id, spec.paramKey, val);
                    l.parameterChanged(currentUnit.id, spec.paramKey, val);
                });
            };
        }
        else
        {
            auto* btn = new juce::TextButton(formatParamValue(initialVal, spec));
            controlWidgets.add(btn);
            btn->setColour(juce::TextButton::buttonColourId,
                           initialVal > 0.5f ? accent.withAlpha(0.35f) : AppColours::surfaceAlt);
            btn->setColour(juce::TextButton::textColourOffId,
                           initialVal > 0.5f ? accent.brighter(0.25f) : AppColours::textPrimary);
            btn->setTooltip(tip);
            addAndMakeVisible(btn);

            btn->onClick = [this, btn, vLabel, spec, accent]() {
                const int countStates = juce::jmax(2, spec.cycleLabels.size());
                const int cur = (int)std::round(getParamValue(spec.paramKey, spec.defaultVal));
                const int next = (cur + 1) % countStates;
                const float val = (float)next;
                currentUnit.parameters[spec.paramKey] = val;
                const auto text = formatParamValue(val, spec);
                btn->setButtonText(text);
                btn->setColour(juce::TextButton::buttonColourId,
                               next > 0 ? accent.withAlpha(0.35f) : AppColours::surfaceAlt);
                btn->setColour(juce::TextButton::textColourOffId,
                               next > 0 ? accent.brighter(0.25f) : AppColours::textPrimary);
                vLabel->setText(text, juce::dontSendNotification);
                repaint();
                listeners.call([this, &spec, val](Listener& l) {
                    l.parameterLiveChanged(currentUnit.id, spec.paramKey, val);
                    l.parameterChanged(currentUnit.id, spec.paramKey, val);
                });
            };
        }
    }

    resized();
}

//==============================================================================
// TargetRowButton - sleek bus/track selector row with color dot & FX count badge
//==============================================================================
class FXChainPanel::LiveStatusBadge : public juce::Component,
                                      public juce::SettableTooltipClient
{
public:
    LiveStatusBadge()
    {
        setTooltip("Active in Real-Time Live Mix & Offline Export");
        setInterceptsMouseClicks(false, false);
    }

    void paint(juce::Graphics& g) override
    {
        auto b = getLocalBounds().toFloat().reduced(0.5f, 1.0f);
        if (b.getWidth() < 12.0f || b.getHeight() < 10.0f)
            return;

        const juce::Colour teal = AppColours::mpcAccent;
        g.setColour(teal.withAlpha(0.18f));
        g.fillRoundedRectangle(b, b.getHeight() * 0.5f);
        g.setColour(teal.withAlpha(0.75f));
        g.drawRoundedRectangle(b, b.getHeight() * 0.5f, 1.0f);

        const float dotSize = 5.0f;
        const float dotX = b.getX() + 6.0f;
        const float dotY = b.getCentreY() - dotSize * 0.5f;
        g.setColour(teal);
        g.fillEllipse(dotX, dotY, dotSize, dotSize);

        auto textArea = b.withTrimmedLeft(13.0f).withTrimmedRight(4.0f);
        g.setColour(teal.brighter(0.25f));
        g.setFont(juce::Font(9.5f, juce::Font::bold));
        g.drawText("LIVE", textArea, juce::Justification::centred, false);
    }
};

class FXChainPanel::TargetRowButton : public juce::Button
{
public:
    TargetRowButton(const juce::String& key, const juce::String& labelText,
                    juce::Colour dotColour, int fxCount, bool hasEnabled, bool selected)
        : juce::Button(labelText),
          targetKey(key),
          dot(dotColour),
          count(fxCount),
          hasEnabledFx(hasEnabled),
          isSelected(selected)
    {
        if (hasEnabledFx)
            setTooltip("Active in Real-Time Live Mix & Offline Export");
    }

    void paintButton(juce::Graphics& g, bool hovered, bool down) override
    {
        auto b = getLocalBounds().toFloat().reduced(2.0f, 1.0f);
        juce::Colour bg = juce::Colours::transparentBlack;
        if (isSelected)
            bg = AppColours::primary.withAlpha(0.22f);
        else if (down)
            bg = AppColours::buttonPressed;
        else if (hovered)
            bg = AppColours::surfaceAlt;

        if (!bg.isTransparent())
        {
            g.setColour(bg);
            g.fillRoundedRectangle(b, 5.0f);
        }

        if (isSelected)
        {
            g.setColour(AppColours::primary);
            g.fillRoundedRectangle(b.getX() + 1.0f, b.getY() + 4.0f, 3.0f, b.getHeight() - 8.0f, 1.5f);
        }

        auto content = getLocalBounds().reduced(10, 0);
        // Color dot
        g.setColour(dot);
        g.fillEllipse((float)content.getX(), (float)content.getCentreY() - 3.5f, 7.0f, 7.0f);
        content.removeFromLeft(13);

        // Active FX count pill on right (subtle teal highlight when enabled in real-time Live Mix)
        if (count > 0)
        {
            auto badge = content.removeFromRight(22).withSizeKeepingCentre(20, 16).toFloat();
            if (hasEnabledFx)
            {
                g.setColour(AppColours::mpcAccent.withAlpha(isSelected ? 0.35f : 0.22f));
                g.fillRoundedRectangle(badge, 8.0f);
                g.setColour(AppColours::mpcAccent.withAlpha(0.75f));
                g.drawRoundedRectangle(badge, 8.0f, 0.9f);
                g.setColour(AppColours::mpcAccent.brighter(0.25f));
            }
            else
            {
                g.setColour(AppColours::surfaceAlt.brighter(0.10f));
                g.fillRoundedRectangle(badge, 8.0f);
                g.setColour(AppColours::textDisabled);
            }
            g.setFont(juce::Font(10.5f, juce::Font::bold));
            g.drawText(juce::String(count), badge, juce::Justification::centred);
            content.removeFromRight(4);
        }

        g.setColour(isSelected ? AppColours::textPrimary : AppColours::textSecondary);
        g.setFont(juce::Font(12.0f, isSelected ? juce::Font::bold : juce::Font::plain));
        g.drawFittedText(getButtonText(), content, juce::Justification::centredLeft, 1);
    }

    void updateState(int fxCount, bool hasEnabled, bool selected)
    {
        if (count == fxCount && hasEnabledFx == hasEnabled && isSelected == selected)
            return;
        count = fxCount;
        hasEnabledFx = hasEnabled;
        isSelected = selected;
        setTooltip(hasEnabledFx ? "Active in Real-Time Live Mix & Offline Export" : "");
        repaint();
    }

    juce::String targetKey;

private:
    juce::Colour dot;
    int count = 0;
    bool hasEnabledFx = false;
    bool isSelected = false;
};

//==============================================================================
// FXChainPanel
//==============================================================================

FXChainPanel::FXChainPanel()
{
    titleLabel.setText("FX Chain", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(16.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(titleLabel);

    activeTargetBadge.setFont(juce::Font(12.0f, juce::Font::bold));
    activeTargetBadge.setColour(juce::Label::textColourId, AppColours::primaryLight);
    activeTargetBadge.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(activeTargetBadge);

    liveStatusBadge = std::make_unique<LiveStatusBadge>();
    addChildComponent(*liveStatusBadge);

    vocalChainButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF1976D2));
    vocalChainButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    vocalChainButton.setTooltip("1-click Studio Vocal Chain (Presence EQ -> Vocal Comp -> Subtle Plate Reverb) on the active track/bus");
    vocalChainButton.onClick = [this]() { applyVocalChainToActiveTarget(); };
    addAndMakeVisible(vocalChainButton);
    
    presetComboBox.setTextWhenNothingSelected("FX Preset...");
    presetComboBox.setTooltip("Load a categorized Studio FX chain or Genre preset onto the active target/buses.");
    presetComboBox.onChange = [this]() {
        const int idx = presetComboBox.getSelectedId() - 1;
        if (idx >= 0 && idx < availablePresets.size())
            loadPreset(availablePresets[idx]);
    };
    addAndMakeVisible(presetComboBox);
    
    copyButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    copyButton.setTooltip("Copy all FX chains to clipboard");
    copyButton.onClick = [this]() { copyChainToClipboard(); };
    addAndMakeVisible(copyButton);
    
    pasteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    pasteButton.setTooltip("Paste FX chains from clipboard");
    pasteButton.onClick = [this]() { pasteChainFromClipboard(); };
    pasteButton.setEnabled(false);
    addAndMakeVisible(pasteButton);

    resetButton.setColour(juce::TextButton::buttonColourId, AppColours::error.withAlpha(0.75f));
    resetButton.setTooltip("Clear FX chain for the active bus/track");
    resetButton.onClick = [this]() { resetToDefault(); };
    addAndMakeVisible(resetButton);

    popOutButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    popOutButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    popOutButton.setTooltip("Pop FX Chain out into a resizable floating window (or dock back)");
    popOutButton.onClick = [this]() {
        listeners.call([this](Listener& l) { l.fxChainPopOutRequested(!poppedOut); });
    };
    addAndMakeVisible(popOutButton);

    // Sidebar viewport
    sidebarViewport.setViewedComponent(&sidebarContainer, false);
    sidebarViewport.setScrollBarsShown(true, false);
    addAndMakeVisible(sidebarViewport);

    // Focused horizontal rack + pro inspector
    activeStrip.addListener(this);
    addAndMakeVisible(activeStrip);

    parameterPanel.addListener(this);
    addAndMakeVisible(parameterPanel);

    // Initialize clean empty bus chains and populate presets (no unsolicited FX on clean projects)
    populatePresetComboBox();
    chainsByTarget["master"].clear();
    chainsByTarget["drums"].clear();
    chainsByTarget["bass"].clear();
    chainsByTarget["melodic"].clear();
    rebuildSidebarTargets();
    selectTarget("master");
}

FXChainPanel::~FXChainPanel()
{
    if (projectState != nullptr)
        projectState->removeStateListener(this);
}

void FXChainPanel::setPoppedOutState(bool isPoppedOut)
{
    poppedOut = isPoppedOut;
    popOutButton.setButtonText(poppedOut ? "Dock" : "Pop Out");
    popOutButton.setTooltip(poppedOut ? "Dock FX Chain back into the bottom drawer"
                                      : "Pop FX Chain out into a resizable floating window");
    resized();
}

void FXChainPanel::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Header surface & divider
    g.setColour(AppColours::surface);
    g.fillRect(0, 0, getWidth(), 42);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(42, 0.0f, (float)getWidth());

    // Sidebar panel background & right divider
    const int sidebarW = juce::jlimit(148, 196, getWidth() / 5);
    g.setColour(AppColours::surface.darker(0.12f));
    g.fillRect(0, 43, sidebarW, getHeight() - 43);
    g.setColour(AppColours::border);
    g.drawVerticalLine(sidebarW, 43.0f, (float)getHeight());
}

void FXChainPanel::resized()
{
    auto bounds = getLocalBounds();

    // Header Bar (42 px)
    auto header = bounds.removeFromTop(42).reduced(10, 7);
    titleLabel.setBounds(header.removeFromLeft(78));
    header.removeFromLeft(6);

    const bool narrow = (getWidth() < 660);
    popOutButton.setBounds(header.removeFromRight(narrow ? 56 : 68));
    header.removeFromRight(4);
    resetButton.setBounds(header.removeFromRight(narrow ? 44 : 52));
    header.removeFromRight(4);
    pasteButton.setBounds(header.removeFromRight(narrow ? 44 : 52));
    header.removeFromRight(4);
    copyButton.setBounds(header.removeFromRight(narrow ? 42 : 50));
    header.removeFromRight(6);

    const int presetW = juce::jlimit(narrow ? 84 : 104, 145, header.getWidth() / 3);
    presetComboBox.setBounds(header.removeFromRight(presetW));
    header.removeFromRight(5);
    const int vocalW = narrow ? 74 : 84;
    vocalChainButton.setBounds(header.removeFromRight(juce::jmin(vocalW, juce::jmax(0, header.getWidth()))));
    header.removeFromRight(6);

    const bool showLive = hasEnabledFxForTarget(activeTargetKey);
    if (liveStatusBadge != nullptr)
        liveStatusBadge->setVisible(showLive);

    if (showLive && liveStatusBadge != nullptr && header.getWidth() > 74)
    {
        const int measuredTextW = (int)std::ceil(activeTargetBadge.getFont().getStringWidthFloat(activeTargetBadge.getText())) + 10;
        const int badgeW = 46;
        const int textW = juce::jlimit(28, juce::jmax(28, header.getWidth() - badgeW - 6), measuredTextW);
        activeTargetBadge.setBounds(header.removeFromLeft(textW));
        header.removeFromLeft(4);
        liveStatusBadge->setBounds(header.removeFromLeft(badgeW).withSizeKeepingCentre(badgeW, 18));
    }
    else
    {
        if (liveStatusBadge != nullptr)
            liveStatusBadge->setBounds({});
        activeTargetBadge.setBounds(header.getWidth() > 24 ? header : juce::Rectangle<int>());
    }

    // Body: Left Bus/Track Selector + Right Rack & Inspector
    const int sidebarW = juce::jlimit(148, 196, getWidth() / 5);
    sidebarViewport.setBounds(bounds.removeFromLeft(sidebarW).reduced(4, 6));
    if (sidebarContainer.getWidth() != sidebarViewport.getWidth())
    {
        sidebarContainer.setSize(juce::jmax(120, sidebarViewport.getWidth() - 8),
                                 sidebarContainer.getHeight());
        for (auto* child : sidebarRows)
            child->setBounds(0, child->getY(), sidebarContainer.getWidth(), child->getHeight());
    }

    auto rightArea = bounds.reduced(8, 6);
    const int stripH = juce::jlimit(76, 94, rightArea.getHeight() * 34 / 100);
    activeStrip.setBounds(rightArea.removeFromTop(stripH));
    rightArea.removeFromTop(6);
    parameterPanel.setBounds(rightArea);
}

juce::String FXChainPanel::displayTitleForTarget(const juce::String& targetKey) const
{
    if (targetKey == "master")  return "Master Bus";
    if (targetKey == "drums")   return "Drums Bus";
    if (targetKey == "bass")    return "Bass Bus";
    if (targetKey == "melodic") return "Melodic Bus";
    for (const auto& t : trackEntries)
    {
        if (t.key == targetKey)
        {
            if (t.isAudioTrack)
                return "Audio Track " + juce::String(t.index + 1) + ": " + t.name;
            return "Track " + juce::String(t.index + 1) + ": " + t.name;
        }
    }
    return targetKey;
}

void FXChainPanel::scheduleRebuildSidebarTargets()
{
    if (pendingSidebarRebuild)
        return;

    pendingSidebarRebuild = true;
    juce::Component::SafePointer<FXChainPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->pendingSidebarRebuild = false;
        if (safeThis->activeSidebarClickDepth > 0)
        {
            safeThis->scheduleRebuildSidebarTargets();
            return;
        }
        safeThis->rebuildSidebarTargets();
    });
}

bool FXChainPanel::updateSidebarRowsInPlace()
{
    bool foundActive = false;
    bool hasAnyRowButtons = false;
    for (auto* child : sidebarRows)
    {
        if (auto* rowBtn = dynamic_cast<TargetRowButton*>(child))
        {
            hasAnyRowButtons = true;
            const int count = chainsByTarget[rowBtn->targetKey].size();
            const bool enabledFx = hasEnabledFxForTarget(rowBtn->targetKey);
            const bool selected = (rowBtn->targetKey == activeTargetKey);
            if (selected)
                foundActive = true;
            rowBtn->updateState(count, enabledFx, selected);
        }
    }
    return hasAnyRowButtons && foundActive;
}

void FXChainPanel::rebuildSidebarTargets()
{
    if (activeSidebarClickDepth > 0)
    {
        scheduleRebuildSidebarTargets();
        return;
    }

    pendingSidebarRebuild = false;
    sidebarRows.clear();

    const int rowW = juce::jmax(130, sidebarViewport.getWidth() - 10);
    int y = 2;

    auto addSectionHeader = [&](const juce::String& text) {
        auto* lbl = new juce::Label({}, text);
        lbl->setFont(juce::Font(10.5f, juce::Font::bold));
        lbl->setColour(juce::Label::textColourId, AppColours::textSecondary.withAlpha(0.8f));
        lbl->setBounds(6, y, rowW - 8, 18);
        sidebarContainer.addAndMakeVisible(lbl);
        sidebarRows.add(lbl);
        y += 20;
    };

    auto addTargetRow = [&](const juce::String& key, const juce::String& name, juce::Colour dot) {
        const int count = chainsByTarget[key].size();
        const bool enabledFx = hasEnabledFxForTarget(key);
        auto* btn = new TargetRowButton(key, name, dot, count, enabledFx, key == activeTargetKey);
        btn->setBounds(0, y, rowW, 26);
        btn->onClick = [this, key]() {
            struct ScopedSidebarClickGuard
            {
                int& depth;
                explicit ScopedSidebarClickGuard(int& d) : depth(d) { ++depth; }
                ~ScopedSidebarClickGuard() { --depth; }
            } clickGuard(activeSidebarClickDepth);
            selectTarget(key);
        };
        sidebarContainer.addAndMakeVisible(btn);
        sidebarRows.add(btn);
        y += 27;
    };

    addSectionHeader("BUSES");
    addTargetRow("master",  "Master",  AppColours::primary);
    addTargetRow("drums",   "Drums",   juce::Colour(255, 195, 95));
    addTargetRow("bass",    "Bass",    juce::Colour(100, 200, 255));
    addTargetRow("melodic", "Melodic", juce::Colour(198, 148, 255));

    y += 6;
    addSectionHeader("TRACKS");
    if (trackEntries.empty())
    {
        auto* hint = new juce::Label({}, "No tracks loaded");
        hint->setFont(juce::Font(11.0f));
        hint->setColour(juce::Label::textColourId, AppColours::textDisabled);
        hint->setBounds(8, y, rowW - 10, 20);
        sidebarContainer.addAndMakeVisible(hint);
        sidebarRows.add(hint);
        y += 22;
    }
    else
    {
        for (const auto& t : trackEntries)
        {
            const juce::String prefix = t.isAudioTrack ? "[AUD] " : (juce::String(t.index + 1) + ". ");
            addTargetRow(t.key, prefix + t.name, t.colour);
        }
    }

    sidebarContainer.setSize(rowW, juce::jmax(sidebarViewport.getHeight(), y + 6));
}

void FXChainPanel::selectTarget(juce::String targetKey)
{
    activeTargetKey = targetKey;
    activeTargetBadge.setText(displayTitleForTarget(activeTargetKey), juce::dontSendNotification);

    juce::String stripLabel = targetKey;
    if (targetKey == "master") stripLabel = "Master";
    else if (targetKey == "drums") stripLabel = "Drums";
    else if (targetKey == "bass") stripLabel = "Bass";
    else if (targetKey == "melodic") stripLabel = "Melodic";
    else
    {
        for (const auto& t : trackEntries)
            if (t.key == targetKey)
                stripLabel = t.name;
    }

    activeStrip.setBusName(stripLabel);
    activeStrip.setChain(chainsByTarget[activeTargetKey], false);
    activeStrip.selectFirstUnit();
    if (!updateSidebarRowsInPlace())
        rebuildSidebarTargets();
    updateLiveStatusBadge();
    repaint();
}

void FXChainPanel::syncActiveStripToStorage()
{
    chainsByTarget[activeTargetKey] = activeStrip.getChain();
}

void FXChainPanel::updateLiveStatusBadge()
{
    const bool showLive = hasEnabledFxForTarget(activeTargetKey);
    if (liveStatusBadge != nullptr)
        liveStatusBadge->setVisible(showLive);
    resized();
}

void FXChainPanel::notifyFxChainChanged()
{
    if (suppressChangeNotifications)
        return;
    listeners.call([this](Listener& l) { l.fxChainChanged(this); });
}

juce::var FXChainPanel::chainToVarArray(const juce::Array<FXUnit>& chain)
{
    juce::Array<juce::var> arr;
    for (const auto& unit : chain)
        arr.add(unit.toJSON());
    return juce::var(arr);
}

bool FXChainPanel::isTargetKeyValid(const juce::String& targetKey) const
{
    if (targetKey == "master" || targetKey == "drums" || targetKey == "bass" || targetKey == "melodic")
        return true;
    for (const auto& t : trackEntries)
    {
        if (t.key == targetKey)
            return true;
    }
    return false;
}

void FXChainPanel::refreshTracksFromProjectState()
{
    trackEntries.clear();
    if (projectState != nullptr)
    {
        auto mixerNode = projectState->getMixerNode();
        int idx = 0;
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK))
                continue;
            const int trackIdx = child.hasProperty(Project::IDs::index)
                ? (int)child.getProperty(Project::IDs::index)
                : idx;
            juce::String name = child.getProperty(Project::IDs::name).toString().trim();
            if (name.isEmpty())
                name = "Track " + juce::String(trackIdx + 1);

            TrackEntry entry;
            entry.index = trackIdx;
            entry.isAudioTrack = Project::ProjectState::isAudioTrack(child);
            entry.audioTrackId = entry.isAudioTrack ? (int)child.getProperty(Project::IDs::audioTrackId, -1) : -1;
            entry.key = Project::ProjectState::getTrackFxBusKey(child);
            entry.name = name;
            entry.colour = entry.isAudioTrack ? juce::Colour(0xFF2196F3) : trackPaletteColour(trackIdx);
            trackEntries.push_back(entry);

            // Hydrate saved per-track FX chain if present and not yet loaded
            if (chainsByTarget.find(entry.key) == chainsByTarget.end())
            {
                const juce::String savedJson = entry.isAudioTrack
                    ? projectState->getAudioTrackFXChain(entry.audioTrackId, trackIdx)
                    : projectState->getFXChainForBus(entry.key);
                auto parsed = juce::JSON::parse(savedJson);
                juce::Array<FXUnit> loaded;
                if (auto* arr = parsed.getArray())
                    for (const auto& item : *arr)
                        loaded.add(FXUnit::fromJSON(item));
                chainsByTarget[entry.key] = loaded;
                if (entry.isAudioTrack)
                    chainsByTarget.erase(Project::ProjectState::getMidiTrackFxBusKey(trackIdx));
            }
            ++idx;
        }
    }

    if (!isTargetKeyValid(activeTargetKey))
    {
        selectTarget("master");
        return;
    }

    activeTargetBadge.setText(displayTitleForTarget(activeTargetKey), juce::dontSendNotification);
    rebuildSidebarTargets();
}

juce::Array<FXUnit> FXChainPanel::makeVocalChainPreset()
{
    juce::Array<FXUnit> chain;

    // 1. Presence & Low-Cut Vocal EQ
    FXUnit eq;
    eq.id = juce::Uuid().toString();
    eq.type = "eq";
    eq.displayName = "Vocal EQ";
    eq.enabled = true;
    eq.parameters["low_gain"]  = -3.0f;
    eq.parameters["mid_gain"]  =  1.5f;
    eq.parameters["high_gain"] =  3.0f;
    eq.parameters["low_freq"]  = 160.0f;
    eq.parameters["high_freq"] = 5000.0f;
    chain.add(eq);

    // 2. Smooth Vocal Compressor
    FXUnit comp;
    comp.id = juce::Uuid().toString();
    comp.type = "compressor";
    comp.displayName = "Vocal Comp";
    comp.enabled = true;
    comp.parameters["threshold"] = -18.0f;
    comp.parameters["ratio"]     =   3.5f;
    comp.parameters["attack"]    =   8.0f;
    comp.parameters["release"]   = 120.0f;
    comp.parameters["makeup"]    =   2.5f;
    chain.add(comp);

    // 3. Subtle Vocal Plate / Room Reverb
    FXUnit rev;
    rev.id = juce::Uuid().toString();
    rev.type = "reverb";
    rev.displayName = "Vocal Plate";
    rev.enabled = true;
    rev.parameters["room_size"] =  0.45f;
    rev.parameters["decay"]     =  1.6f;
    rev.parameters["damping"]   =  0.55f;
    rev.parameters["mix"]       =  0.20f;
    rev.parameters["pre_delay"] = 18.0f;
    chain.add(rev);

    return chain;
}

juce::Colour FXChainPanel::getAccentColourForFxType(const juce::String& rawType)
{
    return accentForFXType(rawType);
}

juce::String FXChainPanel::getShortCodeForFxType(const juce::String& rawType)
{
    return shortCodeForFXType(rawType);
}

void FXChainPanel::drawFxTypeIcon(juce::Graphics& g, const juce::String& rawType,
                                  juce::Rectangle<float> area, juce::Colour colour)
{
    drawFXVectorIcon(g, rawType, area, colour);
}

FXUnit FXChainPanel::makeDefaultUnitForType(const juce::String& rawType)
{
    FXUnit unit;
    unit.id = juce::Uuid().toString();
    unit.type = normalizeFXType(rawType);
    unit.enabled = true;

    if (unit.type == "clipper")
    {
        unit.displayName = "Clipper";
        unit.parameters["drive_db"]   = 0.0f;
        unit.parameters["ceiling_db"] = -0.3f;
        unit.parameters["knee"]       = 0.35f;
        unit.parameters["delta"]      = 0.0f;
        unit.parameters["oversample"] = 0.0f;
        unit.parameters["output_db"]  = 0.0f;
        unit.parameters["mix"]        = 1.0f;
    }
    else if (unit.type == "transient")
    {
        unit.displayName = "Transient";
        unit.parameters["attack_db"]      = 0.0f;
        unit.parameters["sustain_db"]     = 0.0f;
        unit.parameters["sensitivity_ms"] = 15.0f;
        unit.parameters["sc_hpf_hz"]      = 20.0f;
        unit.parameters["output_db"]      = 0.0f;
        unit.parameters["mix"]            = 1.0f;
    }
    else if (unit.type == "ms")
    {
        unit.displayName = "Mid/Side";
        unit.parameters["width"]     = 1.0f;
        unit.parameters["mid_gain"]  = 0.0f;
        unit.parameters["side_gain"] = 0.0f;
        unit.parameters["xover_hz"]  = 0.0f;
    }
    else if (unit.type == "multiband")
    {
        unit.displayName = "Multiband";
        unit.parameters["xover_low_hz"]  = 180.0f;
        unit.parameters["xover_high_hz"] = 3200.0f;
        unit.parameters["low_gain_db"]   = 0.0f;
        unit.parameters["mid_gain_db"]   = 0.0f;
        unit.parameters["high_gain_db"]  = 0.0f;
        unit.parameters["low_width"]     = 1.0f;
        unit.parameters["mid_width"]     = 1.0f;
        unit.parameters["high_width"]    = 1.0f;
        unit.parameters["band_solo"]     = 0.0f;
    }
    else if (unit.type == "eq")         unit.displayName = "EQ";
    else if (unit.type == "compressor") unit.displayName = "Comp";
    else if (unit.type == "reverb")     unit.displayName = "Reverb";
    else if (unit.type == "delay")      unit.displayName = "Delay";
    else if (unit.type == "saturation") unit.displayName = "Sat";
    else if (unit.type == "limiter")    unit.displayName = "Limiter";
    else if (unit.type == "chorus")     unit.displayName = "Chorus";
    else if (unit.type == "filter")     unit.displayName = "Filter";
    else                                unit.displayName = rawType.isNotEmpty() ? rawType : "FX";

    return unit;
}

juce::Array<FXUnit> FXChainPanel::makeStemPunchPreset()
{
    juce::Array<FXUnit> chain;

    // 1. Clean Low-Cut / Presence EQ
    FXUnit eq = makeDefaultUnitForType("eq");
    eq.displayName = "Stem HPF";
    eq.parameters["low_gain"]  = -4.5f;
    eq.parameters["mid_gain"]  =  1.0f;
    eq.parameters["high_gain"] =  1.5f;
    eq.parameters["low_freq"]  = 110.0f;
    eq.parameters["high_freq"] = 6000.0f;
    chain.add(eq);

    // 2. Transient Punch Shaper
    FXUnit tran = makeDefaultUnitForType("transient");
    tran.displayName = "Punch Tran";
    tran.parameters["attack_db"]      =  4.5f;
    tran.parameters["sustain_db"]     = -2.0f;
    tran.parameters["sensitivity_ms"] = 12.0f;
    tran.parameters["sc_hpf_hz"]      = 90.0f;
    tran.parameters["output_db"]      =  0.0f;
    tran.parameters["mix"]            =  1.0f;
    chain.add(tran);

    // 3. Peak Clipper for clean loudness
    FXUnit clip = makeDefaultUnitForType("clipper");
    clip.displayName = "Stem Clip";
    clip.parameters["drive_db"]   =  3.0f;
    clip.parameters["ceiling_db"] = -1.0f;
    clip.parameters["knee"]       =  0.30f;
    clip.parameters["delta"]      =  0.0f;
    clip.parameters["oversample"] =  1.0f;
    clip.parameters["output_db"]  =  0.0f;
    clip.parameters["mix"]        =  1.0f;
    chain.add(clip);

    return chain;
}

juce::Array<FXUnit> FXChainPanel::makeMasterGluePreset()
{
    juce::Array<FXUnit> chain;

    // 1. 3-Band Crossover (tight mono bass + gentle air)
    FXUnit mb = makeDefaultUnitForType("multiband");
    mb.displayName = "Master Split";
    mb.parameters["xover_low_hz"]  =  150.0f;
    mb.parameters["xover_high_hz"] = 3500.0f;
    mb.parameters["low_gain_db"]   =    0.5f;
    mb.parameters["mid_gain_db"]   =    0.0f;
    mb.parameters["high_gain_db"]  =    1.0f;
    mb.parameters["low_width"]     =    0.0f;
    mb.parameters["mid_width"]     =    1.0f;
    mb.parameters["high_width"]    =    1.15f;
    mb.parameters["band_solo"]     =    0.0f;
    chain.add(mb);

    // 2. Glue Bus Compressor
    FXUnit comp = makeDefaultUnitForType("compressor");
    comp.displayName = "Glue Comp";
    comp.parameters["threshold"] = -14.0f;
    comp.parameters["ratio"]     =   2.5f;
    comp.parameters["attack"]    =  20.0f;
    comp.parameters["release"]   = 120.0f;
    comp.parameters["makeup"]    =   1.5f;
    chain.add(comp);

    // 3. Soft Mastering Peak Clipper
    FXUnit clip = makeDefaultUnitForType("clipper");
    clip.displayName = "Soft Clip";
    clip.parameters["drive_db"]   =  2.0f;
    clip.parameters["ceiling_db"] = -0.5f;
    clip.parameters["knee"]       =  0.45f;
    clip.parameters["delta"]      =  0.0f;
    clip.parameters["oversample"] =  1.0f;
    clip.parameters["output_db"]  =  0.0f;
    clip.parameters["mix"]        =  1.0f;
    chain.add(clip);

    // 4. Final Brickwall Limiter
    FXUnit lim = makeDefaultUnitForType("limiter");
    lim.displayName = "Master Lim";
    lim.parameters["ceiling"] = -0.3f;
    lim.parameters["release"] = 60.0f;
    lim.parameters["gain"]    =  1.5f;
    chain.add(lim);

    return chain;
}

void FXChainPanel::applyVocalChainToActiveTarget()
{
    chainsByTarget[activeTargetKey] = makeVocalChainPreset();
    selectTarget(activeTargetKey);
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
}

void FXChainPanel::applyStemPunchToActiveTarget()
{
    chainsByTarget[activeTargetKey] = makeStemPunchPreset();
    selectTarget(activeTargetKey);
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
}

void FXChainPanel::applyMasterGlueToActiveTarget()
{
    chainsByTarget[activeTargetKey] = makeMasterGluePreset();
    selectTarget(activeTargetKey);
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
}

void FXChainPanel::selectTrackTarget(int trackIndex)
{
    refreshTracksFromProjectState();
    const int clampedIdx = juce::jmax(0, trackIndex);
    for (const auto& t : trackEntries)
    {
        if (t.index == clampedIdx)
        {
            selectTarget(t.key);
            return;
        }
    }
    selectTarget("track_" + juce::String(clampedIdx));
}

//==============================================================================
void FXChainPanel::loadFromGenre(const juce::String& genreId, const juce::var& fxChainsJSON)
{
    currentGenre = genreId;
    
    auto parseFXChain = [](const juce::var& json) -> juce::Array<FXUnit> {
        juce::Array<FXUnit> chain;
        if (auto* arr = json.getArray())
        {
            for (const auto& item : *arr)
            {
                FXUnit unit;
                unit.id = juce::Uuid().toString();
                if (item.isString())
                {
                    unit.type = item.toString().toLowerCase();
                    unit.displayName = item.toString();
                }
                else
                {
                    unit = FXUnit::fromJSON(item);
                }
                chain.add(unit);
            }
        }
        return chain;
    };
    
    chainsByTarget["master"]  = parseFXChain(fxChainsJSON.getProperty("master", juce::var()));
    chainsByTarget["drums"]   = parseFXChain(fxChainsJSON.getProperty("drums", juce::var()));
    chainsByTarget["bass"]    = parseFXChain(fxChainsJSON.getProperty("bass", juce::var()));
    chainsByTarget["melodic"] = parseFXChain(fxChainsJSON.getProperty("melodic", juce::var()));

    selectTarget(activeTargetKey);
    saveToProjectState();
    notifyFxChainChanged();
}

void FXChainPanel::loadPreset(const juce::String& presetName)
{
    if (presetName == "vocal_chain")
    {
        applyVocalChainToActiveTarget();
        return;
    }
    if (presetName == "stem_punch")
    {
        applyStemPunchToActiveTarget();
        return;
    }
    if (presetName == "master_glue")
    {
        applyMasterGlueToActiveTarget();
        return;
    }
    applyGenrePreset(presetName);
}

void FXChainPanel::resetToDefault()
{
    chainsByTarget[activeTargetKey].clear();
    activeStrip.clearChain(false);
    parameterPanel.clearFXUnit();
    rebuildSidebarTargets();
    updateLiveStatusBadge();
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
}

void FXChainPanel::copyChainToClipboard()
{
    syncActiveStripToStorage();
    clipboardJSON = toJSON();
    juce::SystemClipboard::copyTextToClipboard(clipboardJSON);
    pasteButton.setEnabled(true);
}

void FXChainPanel::pasteChainFromClipboard()
{
    juce::String jsonToPaste = clipboardJSON.isNotEmpty()
        ? clipboardJSON
        : juce::SystemClipboard::getTextFromClipboard();

    if (jsonToPaste.isEmpty())
        return;

    auto parsed = juce::JSON::parse(jsonToPaste);
    if (parsed.isVoid())
        return;

    auto parseFXChain = [](const juce::var& json) -> juce::Array<FXUnit> {
        juce::Array<FXUnit> chain;
        if (auto* arr = json.getArray())
            for (const auto& item : *arr)
                chain.add(FXUnit::fromJSON(item));
        return chain;
    };

    for (const auto* bus : { "master", "drums", "bass", "melodic" })
        chainsByTarget[bus] = parseFXChain(parsed.getProperty(bus, juce::var()));

    if (auto* tracksObj = parsed.getProperty("tracks", juce::var()).getDynamicObject())
    {
        for (const auto& prop : tracksObj->getProperties())
            chainsByTarget["track_" + prop.name.toString()] = parseFXChain(prop.value);
    }

    if (auto* audioTracksObj = parsed.getProperty("audio_tracks", juce::var()).getDynamicObject())
    {
        for (const auto& prop : audioTracksObj->getProperties())
            chainsByTarget["audio_track_" + prop.name.toString()] = parseFXChain(prop.value);
    }

    selectTarget(activeTargetKey);
    saveToProjectState();
    notifyFxChainChanged();
}

juce::Array<FXUnit> FXChainPanel::getChainForBus(const juce::String& bus) const
{
    auto it = chainsByTarget.find(bus);
    if (it != chainsByTarget.end())
        return it->second;
    return {};
}

juce::Array<FXUnit> FXChainPanel::getChainForTrack(int trackIndex) const
{
    if (trackIndex < 0)
        return {};
    return getChainForBus(Project::ProjectState::getMidiTrackFxBusKey(trackIndex));
}

juce::Array<FXUnit> FXChainPanel::getChainForAudioTrack(int audioTrackId) const
{
    if (audioTrackId <= 0)
        return {};
    return getChainForBus(Project::ProjectState::getAudioTrackFxBusKey(audioTrackId));
}

bool FXChainPanel::hasChainEntryForAudioTrack(int audioTrackId) const
{
    if (audioTrackId <= 0)
        return false;
    return chainsByTarget.find(Project::ProjectState::getAudioTrackFxBusKey(audioTrackId)) != chainsByTarget.end();
}

juce::var FXChainPanel::getChainVarForBus(const juce::String& bus) const
{
    return chainToVarArray(getChainForBus(bus));
}

juce::var FXChainPanel::getChainVarForTrack(int projectTrackIndex) const
{
    if (projectTrackIndex < 0)
        return juce::var(juce::Array<juce::var>());
    return chainToVarArray(getChainForTrack(projectTrackIndex));
}

bool FXChainPanel::hasEnabledFxForTarget(const juce::String& targetKey) const
{
    auto it = chainsByTarget.find(targetKey);
    if (it == chainsByTarget.end())
        return false;

    for (const auto& unit : it->second)
    {
        if (unit.enabled && unit.type.trim().isNotEmpty())
            return true;
    }
    return false;
}

int FXChainPanel::getActiveFxCount() const
{
    int total = 0;
    for (const auto& [key, chain] : chainsByTarget)
    {
        juce::ignoreUnused(key);
        for (const auto& unit : chain)
        {
            if (unit.enabled && unit.type.trim().isNotEmpty())
                ++total;
        }
    }
    return total;
}

bool FXChainPanel::isLiveBadgeVisible() const
{
    return liveStatusBadge != nullptr && liveStatusBadge->isVisible();
}

void FXChainPanel::setChainForBus(const juce::String& bus,
                                  const juce::Array<FXUnit>& chain,
                                  bool notify,
                                  bool persistToProjectState)
{
    const juce::String targetKey = bus.trim();
    if (targetKey.isEmpty())
        return;

    juce::Array<FXUnit> sanitized = chain;
    for (auto& unit : sanitized)
    {
        if (unit.id.isEmpty())
            unit.id = juce::Uuid().toString();
        unit.type = unit.type.trim().toLowerCase();
        if (unit.displayName.isEmpty())
            unit.displayName = unit.type;
    }

    chainsByTarget[targetKey] = sanitized;
    if (targetKey == activeTargetKey)
    {
        juce::String prevSelectedId;
        if (auto* sel = activeStrip.getSelectedUnit())
            prevSelectedId = sel->getFXUnit().id;

        activeStrip.setChain(sanitized, false);
        if (!activeStrip.selectUnitById(prevSelectedId))
            activeStrip.selectFirstUnit();
    }

    if (!updateSidebarRowsInPlace())
        rebuildSidebarTargets();
    updateLiveStatusBadge();
    if (persistToProjectState)
        saveTargetToProjectState(targetKey);
    if (notify)
        notifyFxChainChanged();
}

void FXChainPanel::setChainForTrack(int projectTrackIndex, const juce::Array<FXUnit>& chain, bool notify)
{
    if (projectTrackIndex < 0)
        return;
    setChainForBus(Project::ProjectState::getMidiTrackFxBusKey(projectTrackIndex), chain, notify);
}

void FXChainPanel::setChainForTargetForTesting(const juce::String& targetKey, const juce::Array<FXUnit>& chain)
{
    setChainForBus(targetKey, chain, true);
}

void FXChainPanel::addUnitToTarget(const juce::String& targetKey, const FXUnit& unit, bool notify)
{
    const juce::String key = targetKey.trim();
    if (key.isEmpty())
        return;

    auto chain = getChainForBus(key);
    FXUnit copy = unit;
    if (copy.id.isEmpty())
        copy.id = juce::Uuid().toString();
    copy.type = copy.type.trim().toLowerCase();
    if (copy.displayName.isEmpty())
        copy.displayName = copy.type;
    chain.add(copy);
    setChainForBus(key, chain, notify);
}

bool FXChainPanel::setUnitEnabledForTarget(const juce::String& targetKey, int unitIndex, bool enabled, bool notify)
{
    auto it = chainsByTarget.find(targetKey);
    if (it == chainsByTarget.end() || unitIndex < 0 || unitIndex >= it->second.size())
        return false;

    auto& unit = it->second.getReference(unitIndex);
    unit.enabled = enabled;

    if (targetKey == activeTargetKey)
    {
        if (auto* comp = activeStrip.getUnitAtIndex(unitIndex))
        {
            comp->setEnabled(enabled);
            if (activeStrip.getSelectedUnit() == comp)
                parameterPanel.setUnitEnabled(enabled);
        }
    }

    rebuildSidebarTargets();
    updateLiveStatusBadge();
    saveTargetToProjectState(targetKey);
    if (notify)
        notifyFxChainChanged();
    return true;
}

bool FXChainPanel::setUnitParameterForTarget(const juce::String& targetKey, int unitIndex,
                                             const juce::String& paramName, float value, bool notify)
{
    auto it = chainsByTarget.find(targetKey);
    if (it == chainsByTarget.end() || unitIndex < 0 || unitIndex >= it->second.size())
        return false;

    auto& unit = it->second.getReference(unitIndex);
    unit.parameters[paramName] = value;

    if (targetKey == activeTargetKey)
    {
        activeStrip.updateUnitParameter(unit.id, paramName, value);
        if (auto* sel = activeStrip.getSelectedUnit(); sel != nullptr && sel->getFXUnit().id == unit.id)
            parameterPanel.setFXUnit(sel->getFXUnit());
    }

    saveTargetToProjectState(targetKey);
    if (notify)
        notifyFxChainChanged();
    return true;
}

void FXChainPanel::clearAllChains(bool notify)
{
    for (auto& [key, chain] : chainsByTarget)
    {
        juce::ignoreUnused(key);
        chain.clear();
    }
    activeStrip.clearChain(false);
    parameterPanel.clearFXUnit();
    rebuildSidebarTargets();
    updateLiveStatusBadge();
    saveToProjectState();
    if (notify)
        notifyFxChainChanged();
}

juce::String FXChainPanel::toJSON() const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("master",  chainToVarArray(getChainForBus("master")));
    root->setProperty("drums",   chainToVarArray(getChainForBus("drums")));
    root->setProperty("bass",    chainToVarArray(getChainForBus("bass")));
    root->setProperty("melodic", chainToVarArray(getChainForBus("melodic")));

    auto* tracksObj = new juce::DynamicObject();
    auto* audioTracksObj = new juce::DynamicObject();
    bool hasTrackChains = false;
    bool hasAudioTrackChains = false;
    for (const auto& [key, chain] : chainsByTarget)
    {
        if (key.startsWith("audio_track_") && !chain.isEmpty())
        {
            audioTracksObj->setProperty(juce::Identifier(key.fromFirstOccurrenceOf("audio_track_", false, false)),
                                        chainToVarArray(chain));
            hasAudioTrackChains = true;
        }
        else if (key.startsWith("track_") && !chain.isEmpty())
        {
            tracksObj->setProperty(juce::Identifier(key.fromFirstOccurrenceOf("track_", false, false)),
                                   chainToVarArray(chain));
            hasTrackChains = true;
        }
    }
    if (hasTrackChains)
        root->setProperty("tracks", juce::var(tracksObj));
    else
        delete tracksObj;

    if (hasAudioTrackChains)
        root->setProperty("audio_tracks", juce::var(audioTracksObj));
    else
        delete audioTracksObj;

    return juce::JSON::toString(juce::var(root));
}

void FXChainPanel::chainChanged(FXChainStrip*)
{
    syncActiveStripToStorage();
    if (auto* sel = activeStrip.getSelectedUnit())
        parameterPanel.setUnitEnabled(sel->isEnabled());
    rebuildSidebarTargets();
    updateLiveStatusBadge();
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
}

void FXChainPanel::fxUnitSelected(FXChainStrip*, FXUnitComponent* unit)
{
    if (unit != nullptr)
        parameterPanel.setFXUnit(unit->getFXUnit());
    else
        parameterPanel.clearFXUnit();
}

void FXChainPanel::parameterChanged(const juce::String& fxId,
                                    const juce::String& paramName,
                                    float value)
{
    // Commit rotary knob / toggle change into the active FXUnit, persist, and notify structural sync
    activeStrip.updateUnitParameter(fxId, paramName, value);
    syncActiveStripToStorage();
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
}

void FXChainPanel::parameterLiveChanged(const juce::String& fxId,
                                        const juce::String& paramName,
                                        float value)
{
    // Lock-free live drag update: sync in-memory value and notify atomic audio listeners without chain rebuild
    activeStrip.updateUnitParameter(fxId, paramName, value);
    syncActiveStripToStorage();
    if (!suppressChangeNotifications)
    {
        listeners.call([this, &fxId, &paramName, value](Listener& l) {
            l.fxParameterLiveChanged(activeTargetKey, fxId, paramName, value);
        });
    }
}

void FXChainPanel::scheduleTrackRefresh()
{
    if (pendingTrackRefresh)
        return;

    pendingTrackRefresh = true;
    juce::Component::SafePointer<FXChainPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->pendingTrackRefresh = false;
        safeThis->refreshTracksFromProjectState();
    });
}

void FXChainPanel::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::TRACK) && property == Project::IDs::name)
        scheduleTrackRefresh();
}

void FXChainPanel::valueTreeChildAdded(juce::ValueTree&, juce::ValueTree& child)
{
    if (child.hasType(Project::IDs::TRACK) || child.hasType(Project::IDs::MIXER))
        scheduleTrackRefresh();
}

void FXChainPanel::valueTreeChildRemoved(juce::ValueTree&, juce::ValueTree& child, int)
{
    if (child.hasType(Project::IDs::TRACK))
        scheduleTrackRefresh();
}

void FXChainPanel::applyGenrePreset(const juce::String& genreId)
{
    auto createUnit = [](const juce::String& type, const juce::String& name) {
        FXUnit unit;
        unit.id = juce::Uuid().toString();
        unit.type = type.toLowerCase();
        unit.displayName = name;
        unit.enabled = true;
        return unit;
    };

    if (genreId == "trap" || genreId == "drill")
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("compressor", "Comp"),
                                      createUnit("saturation", "Sat"), createUnit("limiter", "Limiter") };
        chainsByTarget["drums"]   = { createUnit("eq", "EQ"), createUnit("compressor", "Comp"),
                                      createUnit("saturation", "Sat") };
        chainsByTarget["bass"]    = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["melodic"] = { createUnit("eq", "EQ"), createUnit("reverb", "Reverb"),
                                      createUnit("delay", "Delay") };
    }
    else if (genreId == "lofi")
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("saturation", "Sat"),
                                      createUnit("compressor", "Comp") };
        chainsByTarget["drums"]   = { createUnit("saturation", "Sat"), createUnit("filter", "Filter") };
        chainsByTarget["bass"]    = { createUnit("saturation", "Sat") };
        chainsByTarget["melodic"] = { createUnit("filter", "Filter"), createUnit("chorus", "Chorus"),
                                      createUnit("reverb", "Reverb") };
    }
    else if (genreId == "boom_bap")
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["drums"]   = { createUnit("eq", "EQ"), createUnit("compressor", "Comp"),
                                      createUnit("saturation", "Sat") };
        chainsByTarget["bass"]    = { createUnit("eq", "EQ") };
        chainsByTarget["melodic"] = { createUnit("eq", "EQ"), createUnit("reverb", "Reverb") };
    }
    else if (genreId == "house")
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("compressor", "Comp"),
                                      createUnit("limiter", "Limiter") };
        chainsByTarget["drums"]   = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["bass"]    = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["melodic"] = { createUnit("eq", "EQ"), createUnit("reverb", "Reverb"),
                                      createUnit("delay", "Delay") };
    }
    else if (genreId == "g_funk")
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["drums"]   = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["bass"]    = { createUnit("eq", "EQ"), createUnit("chorus", "Chorus") };
        chainsByTarget["melodic"] = { createUnit("eq", "EQ"), createUnit("chorus", "Chorus"),
                                      createUnit("reverb", "Reverb") };
    }
    else if (genreId == "ethiopian_traditional" || genreId == "eskista")
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["drums"]   = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["bass"]    = { createUnit("eq", "EQ") };
        chainsByTarget["melodic"] = { createUnit("eq", "EQ"), createUnit("reverb", "Reverb") };
    }
    else
    {
        chainsByTarget["master"]  = { createUnit("eq", "EQ"), createUnit("compressor", "Comp"),
                                      createUnit("limiter", "Limiter") };
        chainsByTarget["drums"]   = { createUnit("eq", "EQ"), createUnit("compressor", "Comp") };
        chainsByTarget["bass"]    = { createUnit("eq", "EQ") };
        chainsByTarget["melodic"] = { createUnit("eq", "EQ") };
    }

    currentGenre = genreId;
    selectTarget(activeTargetKey);
    saveToProjectState();
    notifyFxChainChanged();
}

void FXChainPanel::populatePresetComboBox()
{
    availablePresets = { "vocal_chain", "stem_punch", "master_glue",
                         "trap", "trap_soul", "lofi", "boom_bap", "house",
                         "drill", "g_funk", "rnb", "ethiopian_traditional", "eskista" };
    
    presetComboBox.clear(juce::dontSendNotification);
    presetComboBox.addSectionHeading("STUDIO CHAINS");
    presetComboBox.addItem("Vocal Chain (Active Target)", 1);
    presetComboBox.addItem("Stem Punch (EQ + TRAN + CLIP)", 2);
    presetComboBox.addItem("Master Glue (XOVER + CMP + CLIP + LIM)", 3);
    presetComboBox.addSeparator();
    presetComboBox.addSectionHeading("GENRE CHAINS");
    for (int i = 3; i < availablePresets.size(); ++i)
    {
        juce::String displayName = availablePresets[i].replace("_", " ");
        displayName = displayName.substring(0, 1).toUpperCase() + displayName.substring(1);
        presetComboBox.addItem(displayName, i + 1);
    }
}

//==============================================================================
// ProjectState Integration

void FXChainPanel::setProjectState(Project::ProjectState* state)
{
    if (projectState != nullptr)
        projectState->removeStateListener(this);

    projectState = state;
    if (projectState != nullptr)
    {
        projectState->addStateListener(this);
        loadFromProjectState();
    }
}

void FXChainPanel::saveTargetToProjectState(const juce::String& targetKey)
{
    if (projectState == nullptr || targetKey.isEmpty())
        return;

    auto it = chainsByTarget.find(targetKey);
    juce::Array<juce::var> arr;
    if (it != chainsByTarget.end())
    {
        for (const auto& unit : it->second)
            arr.add(unit.toJSON());
    }
    projectState->setFXChainForBus(targetKey, juce::JSON::toString(juce::var(arr)));
}

void FXChainPanel::saveToProjectState()
{
    if (projectState == nullptr)
        return;

    for (const auto& [key, chain] : chainsByTarget)
    {
        juce::ignoreUnused(chain);
        saveTargetToProjectState(key);
    }
}

void FXChainPanel::loadFromProjectState()
{
    if (projectState == nullptr)
        return;

    // Suppress fxChainChanged callbacks while hydrating persisted ProjectState
    const juce::ScopedValueSetter<bool> suppressGuard(suppressChangeNotifications, true);

    auto parseChain = [](const juce::String& json) -> juce::Array<FXUnit> {
        juce::Array<FXUnit> chain;
        auto parsed = juce::JSON::parse(json);
        if (auto* arr = parsed.getArray())
            for (const auto& item : *arr)
                chain.add(FXUnit::fromJSON(item));
        return chain;
    };

    // Unconditionally hydrate all 4 bus chains so clean projects / Song B never inherit stale Song A FX
    chainsByTarget["master"]  = parseChain(projectState->getBusFXChainJson("master"));
    chainsByTarget["drums"]   = parseChain(projectState->getBusFXChainJson("drums"));
    chainsByTarget["bass"]    = parseChain(projectState->getBusFXChainJson("bass"));
    chainsByTarget["melodic"] = parseChain(projectState->getBusFXChainJson("melodic"));

    // Clear stale per-track entries so newly loaded project's saved track_*/audio_track_* chains hydrate cleanly
    for (auto it = chainsByTarget.begin(); it != chainsByTarget.end(); )
    {
        if (it->first.startsWith("track_") || it->first.startsWith("audio_track_"))
            it = chainsByTarget.erase(it);
        else
            ++it;
    }

    // Hydrate any persisted track_* / audio_track_* FX buses present in FX_CHAINS
    auto fxChainsNode = projectState->getState().getChildWithName(Project::IDs::FX_CHAINS);
    if (fxChainsNode.isValid())
    {
        for (const auto& child : fxChainsNode)
        {
            if (!child.hasType(Project::IDs::FX_BUS))
                continue;
            const juce::String key = child.getProperty(Project::IDs::bus).toString().trim();
            if (key.startsWith("track_") || key.startsWith("audio_track_"))
                chainsByTarget[key] = parseChain(projectState->getFXChainForBus(key));
        }
    }

    refreshTracksFromProjectState();
    selectTarget(isTargetKeyValid(activeTargetKey) ? activeTargetKey : juce::String("master"));
}
