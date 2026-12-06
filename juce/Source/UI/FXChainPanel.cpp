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
#include "../Project/ProjectState.h"
#include <cmath>

namespace
{
juce::Colour accentForFXType(const juce::String& rawType)
{
    const auto type = rawType.toLowerCase();
    if (type == "eq" || type == "equalizer")
        return juce::Colour(100, 200, 255);  // Sky Blue
    if (type == "compressor" || type == "comp")
        return juce::Colour(255, 195, 95);   // Amber
    if (type == "reverb" || type == "rev")
        return juce::Colour(198, 148, 255);  // Violet
    if (type == "delay")
        return juce::Colour(110, 238, 190);  // Mint
    if (type == "saturation" || type == "sat" || type == "distortion")
        return juce::Colour(255, 110, 105);  // Coral Red
    if (type == "limiter" || type == "lim")
        return juce::Colour(245, 224, 96);   // Gold
    if (type == "chorus")
        return juce::Colour(90, 235, 215);   // Teal
    if (type == "filter")
        return juce::Colour(255, 140, 200);  // Rose
    return AppColours::primary;
}

void drawFXVectorIcon(juce::Graphics& g, const juce::String& rawType,
                      juce::Rectangle<float> area, juce::Colour colour)
{
    const auto type = rawType.toLowerCase();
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

    if (type == "eq" || type == "equalizer")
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
    bypassButton.setClickingTogglesState(true);
    bypassButton.setToggleState(unit.enabled, juce::dontSendNotification);
    bypassButton.setButtonText(unit.enabled ? "ON" : "BYP");
    bypassButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.darker(0.15f));
    bypassButton.setColour(juce::TextButton::buttonOnColourId, AppColours::success.withAlpha(0.32f));
    bypassButton.setColour(juce::TextButton::textColourOffId, AppColours::textDisabled);
    bypassButton.setColour(juce::TextButton::textColourOnId, AppColours::success);
    bypassButton.setTooltip("Toggle effect active / bypass");
    bypassButton.onClick = [this]() {
        fxUnit.enabled = bypassButton.getToggleState();
        bypassButton.setButtonText(fxUnit.enabled ? "ON" : "BYP");
        if (listener)
            listener->fxUnitToggled(this, fxUnit.enabled);
        repaint();
    };
    addAndMakeVisible(bypassButton);

    removeButton.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
    removeButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    removeButton.setTooltip("Remove effect from chain");
    removeButton.onClick = [this]() {
        if (listener)
            listener->fxUnitRemoveRequested(this);
    };
    addAndMakeVisible(removeButton);
}

juce::Colour FXUnitComponent::getTypeColor() const
{
    return accentForFXType(fxUnit.type);
}

juce::String FXUnitComponent::getTypeIcon() const
{
    if (fxUnit.type == "eq" || fxUnit.type == "equalizer") return "EQ";
    if (fxUnit.type == "compressor" || fxUnit.type == "comp") return "CMP";
    if (fxUnit.type == "reverb" || fxUnit.type == "rev") return "REV";
    if (fxUnit.type == "delay") return "DLY";
    if (fxUnit.type == "saturation" || fxUnit.type == "sat" || fxUnit.type == "distortion") return "SAT";
    if (fxUnit.type == "limiter" || fxUnit.type == "lim") return "LIM";
    if (fxUnit.type == "chorus") return "CHR";
    if (fxUnit.type == "filter") return "FLT";
    return "FX";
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
    
    // Content region above bypass button
    auto contentBounds = bounds.withTrimmedTop(6).withTrimmedBottom(20);
    auto iconBounds = contentBounds.removeFromTop(juce::jmax(18, contentBounds.getHeight() / 2))
                          .toFloat().reduced(12.0f, 1.0f);
    drawFXVectorIcon(g, fxUnit.type, iconBounds,
                     fxUnit.enabled ? accentColour.brighter(0.25f) : AppColours::textDisabled);
    
    g.setColour(fxUnit.enabled ? AppColours::textPrimary : AppColours::textDisabled);
    g.setFont(juce::Font(11.5f, juce::Font::bold));
    g.drawFittedText(fxUnit.displayName, contentBounds.reduced(4, 0), juce::Justification::centred, 1);
}

void FXUnitComponent::resized()
{
    auto bounds = getLocalBounds().reduced(3);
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
            auto scaledImage = snapshot.rescaled((int)(getWidth() * 0.85f), (int)(getHeight() * 0.85f));
            container->startDragging(fxUnit.id, this, juce::ScaledImage(scaledImage), true, nullptr, &e.source);
            if (listener)
                listener->fxUnitDragStarted(this);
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
    repaint();
}

void FXUnitComponent::setParameter(const juce::String& paramName, float value)
{
    fxUnit.parameters[paramName] = value;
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
    addButton.setTooltip("Add an effect module to this signal chain");
    addButton.onClick = [this]() {
        juce::PopupMenu menu;
        menu.addItem(1, "EQ (3-Band Parametric)");
        menu.addItem(2, "Compressor");
        menu.addItem(3, "Reverb");
        menu.addItem(4, "Delay");
        menu.addItem(5, "Saturation");
        menu.addItem(6, "Limiter");
        menu.addItem(7, "Chorus");
        menu.addItem(8, "Filter");
        
        juce::Component::SafePointer<FXChainStrip> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&addButton),
            [safeThis](int result) {
                if (safeThis == nullptr || result <= 0)
                    return;

                FXUnit newUnit;
                newUnit.id = juce::Uuid().toString();
                newUnit.enabled = true;
                switch (result)
                {
                    case 1: newUnit.type = "eq";         newUnit.displayName = "EQ";      break;
                    case 2: newUnit.type = "compressor"; newUnit.displayName = "Comp";    break;
                    case 3: newUnit.type = "reverb";     newUnit.displayName = "Reverb";  break;
                    case 4: newUnit.type = "delay";      newUnit.displayName = "Delay";   break;
                    case 5: newUnit.type = "saturation"; newUnit.displayName = "Sat";     break;
                    case 6: newUnit.type = "limiter";    newUnit.displayName = "Limiter"; break;
                    case 7: newUnit.type = "chorus";     newUnit.displayName = "Chorus";  break;
                    case 8: newUnit.type = "filter";     newUnit.displayName = "Filter";  break;
                    default: return;
                }
                safeThis->addFXUnit(newUnit);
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
// FXParameterPanel — Pro Rotary Knobs + Interactive Live DSP Curve Visualizer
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
    return fallback;
}

juce::String FXParameterPanel::formatParamValue(float val, const ParamSpec& spec)
{
    if (spec.suffix == " Hz" && val >= 1000.0f)
        return juce::String(val / 1000.0f, 1) + " kHz";
    if (spec.suffix == "%")
        return juce::String((int)std::round(val * 100.0f)) + "%";
    if (spec.suffix == ":1")
        return juce::String(val, 1) + ":1";
    if (spec.suffix == " dB" && val > 0.05f)
        return "+" + juce::String(val, spec.decimals) + " dB";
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

    const auto type = currentUnit.type.toLowerCase();
    juce::Path curve;
    const int samples = 64;

    if (type == "eq" || type == "equalizer")
    {
        const float lowDb = getParamValue("low_gain", 0.0f);
        const float midDb = getParamValue("mid_gain", 0.0f);
        const float highDb = getParamValue("high_gain", 0.0f);
        const float lowFreq = getParamValue("low_freq", 180.0f);
        const float highFreq = getParamValue("high_freq", 5000.0f);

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
        const float drive = 1.0f + getParamValue("drive", 35.0f) * 0.09f;
        const float mix = getParamValue("mix", 0.5f);

        g.setColour(AppColours::textSecondary.withAlpha(0.3f));
        g.drawLine(inner.getX(), inner.getBottom(), inner.getRight(), inner.getY(), 1.0f);

        for (int i = 0; i <= samples; ++i)
        {
            const float t = (float)i / (float)samples;
            const float x = -1.0f + 2.0f * t;
            const float wet = std::tanh(x * drive) / std::tanh(drive);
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
    g.drawText(currentUnit.displayName.toUpperCase() + " CURVE",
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

    if (!hasUnit || knobs.isEmpty())
    {
        visualizerBounds = {};
        return;
    }

    // Left: Interactive DSP curve visualizer
    const int visW = juce::jlimit(150, 250, bounds.getWidth() * 36 / 100);
    visualizerBounds = bounds.removeFromLeft(visW).toFloat();
    bounds.removeFromLeft(12);

    // Right: Evenly spaced rotary knob columns
    const int count = knobs.size();
    const int colW = juce::jmax(58, bounds.getWidth() / juce::jmax(1, count));
    for (int i = 0; i < count; ++i)
    {
        auto col = bounds.removeFromLeft(colW).reduced(3, 0);
        nameLabels[i]->setBounds(col.removeFromTop(16));
        valueLabels[i]->setBounds(col.removeFromBottom(16));

        const int knobSide = juce::jlimit(36, 68, juce::jmin(col.getWidth(), col.getHeight()));
        knobs[i]->setBounds(col.withSizeKeepingCentre(knobSide, knobSide));
    }
}

void FXParameterPanel::setFXUnit(const FXUnit& unit)
{
    currentUnit = unit;
    hasUnit = true;
    titleLabel.setText(unit.displayName + " Inspector", juce::dontSendNotification);
    setUnitEnabled(unit.enabled);
    updateControls();
    repaint();
}

void FXParameterPanel::setUnitEnabled(bool enabled)
{
    if (!hasUnit)
        return;
    currentUnit.enabled = enabled;
    subtitleLabel.setText(enabled ? "Active | Real-time curve" : "Bypassed", juce::dontSendNotification);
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
    knobs.clear();
    nameLabels.clear();
    valueLabels.clear();
    visualizerBounds = {};
    repaint();
}

void FXParameterPanel::updateControls()
{
    paramSpecs.clear();
    knobs.clear();
    nameLabels.clear();
    valueLabels.clear();

    const auto type = currentUnit.type.toLowerCase();
    if (type == "eq" || type == "equalizer")
    {
        paramSpecs = {
            { "Low",      "low_gain",  " dB", -12.0f,  12.0f,    0.0f, 1 },
            { "Mid",      "mid_gain",  " dB", -12.0f,  12.0f,    0.0f, 1 },
            { "High",     "high_gain", " dB", -12.0f,  12.0f,    0.0f, 1 },
            { "Low Freq", "low_freq",  " Hz",  50.0f, 500.0f,  180.0f, 0 },
            { "Hi Freq",  "high_freq", " Hz", 1800.0f, 12000.0f, 5000.0f, 0 }
        };
    }
    else if (type == "compressor" || type == "comp")
    {
        paramSpecs = {
            { "Thresh",  "threshold", " dB", -60.0f,    0.0f, -18.0f, 1 },
            { "Ratio",   "ratio",     ":1",    1.0f,   20.0f,   4.0f, 1 },
            { "Attack",  "attack",    " ms",   0.5f,  100.0f,  12.0f, 1 },
            { "Release", "release",   " ms",  10.0f, 1000.0f, 140.0f, 0 },
            { "Makeup",  "makeup",    " dB",   0.0f,   24.0f,   2.0f, 1 }
        };
    }
    else if (type == "reverb" || type == "rev")
    {
        paramSpecs = {
            { "Size",      "room_size", "%",    0.0f,   1.0f,  0.55f, 0 },
            { "Decay",     "decay",     " s",   0.2f,  10.0f,  2.2f,  1 },
            { "Damping",   "damping",   "%",    0.0f,   1.0f,  0.45f, 0 },
            { "Mix",       "mix",       "%",    0.0f,   1.0f,  0.28f, 0 },
            { "Pre-Delay", "pre_delay", " ms",  0.0f, 100.0f, 15.0f,  0 }
        };
    }
    else if (type == "delay")
    {
        paramSpecs = {
            { "Time",     "time_ms",  " ms",  20.0f, 1200.0f, 280.0f, 0 },
            { "Feedback", "feedback", "%",     0.0f,    0.92f,  0.38f, 0 },
            { "Mix",      "mix",      "%",     0.0f,    1.0f,   0.30f, 0 },
            { "HP Cut",   "hp_freq",  " Hz",  20.0f, 2000.0f, 160.0f, 0 },
            { "LP Cut",   "lp_freq",  " Hz", 1000.0f, 18000.0f, 6500.0f, 0 }
        };
    }
    else if (type == "saturation" || type == "sat" || type == "distortion")
    {
        paramSpecs = {
            { "Drive",  "drive",  "%",    0.0f,  100.0f, 35.0f, 0 },
            { "Mix",    "mix",    "%",    0.0f,    1.0f,  0.5f, 0 },
            { "Tone",   "tone",   "%",    0.0f,    1.0f,  0.5f, 0 },
            { "Output", "output", " dB", -12.0f,  12.0f,  0.0f, 1 }
        };
    }
    else if (type == "limiter" || type == "lim")
    {
        paramSpecs = {
            { "Ceiling", "ceiling", " dB", -12.0f,   0.0f,  -1.0f, 1 },
            { "Release", "release", " ms",  10.0f, 500.0f,  80.0f, 0 },
            { "Gain",    "gain",    " dB",   0.0f,  18.0f,   2.0f, 1 }
        };
    }
    else if (type == "chorus")
    {
        paramSpecs = {
            { "Rate",  "rate",  " Hz", 0.1f, 6.0f, 1.2f, 1 },
            { "Depth", "depth", "%",   0.0f, 1.0f, 0.45f, 0 },
            { "Mix",   "mix",   "%",   0.0f, 1.0f, 0.35f, 0 }
        };
    }
    else
    {
        paramSpecs = {
            { "Cutoff",    "cutoff",    "%", 0.05f, 1.0f, 0.7f, 0 },
            { "Resonance", "resonance", "%", 0.0f,  0.95f, 0.25f, 0 },
            { "Mix",       "mix",       "%", 0.0f,  1.0f, 1.0f, 0 }
        };
    }

    const auto accent = getActiveAccentColour();

    for (size_t i = 0; i < paramSpecs.size(); ++i)
    {
        const auto& spec = paramSpecs[i];
        const float initialVal = getParamValue(spec.paramKey, spec.defaultVal);
        currentUnit.parameters[spec.paramKey] = initialVal;

        auto* nLabel = nameLabels.add(new juce::Label({}, spec.displayLabel));
        nLabel->setFont(juce::Font(11.5f, juce::Font::bold));
        nLabel->setColour(juce::Label::textColourId, AppColours::textSecondary);
        nLabel->setJustificationType(juce::Justification::centred);
        addAndMakeVisible(nLabel);

        auto* knob = knobs.add(new juce::Slider(juce::Slider::RotaryHorizontalVerticalDrag,
                                                juce::Slider::NoTextBox));
        knob->setRange(spec.minVal, spec.maxVal);
        knob->setDoubleClickReturnValue(true, spec.defaultVal);
        knob->setValue(initialVal, juce::dontSendNotification);
        knob->setColour(juce::Slider::rotarySliderFillColourId, accent);
        knob->setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        knob->setTooltip(spec.displayLabel + " (double-click to reset)");
        addAndMakeVisible(knob);

        auto* vLabel = valueLabels.add(new juce::Label({}, formatParamValue(initialVal, spec)));
        vLabel->setFont(juce::Font(11.0f));
        vLabel->setColour(juce::Label::textColourId, AppColours::textPrimary);
        vLabel->setJustificationType(juce::Justification::centred);
        addAndMakeVisible(vLabel);

        knob->onValueChange = [this, knob, vLabel, spec]() {
            const float val = (float)knob->getValue();
            currentUnit.parameters[spec.paramKey] = val;
            vLabel->setText(formatParamValue(val, spec), juce::dontSendNotification);
            repaint();
            listeners.call([this, &spec, val](Listener& l) {
                l.parameterChanged(currentUnit.id, spec.paramKey, val);
            });
        };
    }

    resized();
}

//==============================================================================
// TargetRowButton — sleek bus/track selector row with color dot & FX count badge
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
    
    presetComboBox.setTextWhenNothingSelected("Genre Preset...");
    presetComboBox.onChange = [this]() {
        int idx = presetComboBox.getSelectedItemIndex();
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

void FXChainPanel::rebuildSidebarTargets()
{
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
        btn->onClick = [this, key]() { selectTarget(key); };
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

void FXChainPanel::selectTarget(const juce::String& targetKey)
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

void FXChainPanel::applyVocalChainToActiveTarget()
{
    chainsByTarget[activeTargetKey] = makeVocalChainPreset();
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

void FXChainPanel::setChainForBus(const juce::String& bus, const juce::Array<FXUnit>& chain, bool notify)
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
        activeStrip.setChain(sanitized, false);
        activeStrip.selectFirstUnit();
    }

    rebuildSidebarTargets();
    updateLiveStatusBadge();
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
    // Persist live rotary knob change into the active FXUnit & storage
    activeStrip.updateUnitParameter(fxId, paramName, value);
    syncActiveStripToStorage();
    saveTargetToProjectState(activeTargetKey);
    notifyFxChainChanged();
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
    availablePresets = { "vocal_chain", "trap", "trap_soul", "lofi", "boom_bap", "house",
                         "drill", "g_funk", "rnb", "ethiopian_traditional", "eskista" };
    
    presetComboBox.clear(juce::dontSendNotification);
    int id = 1;
    for (const auto& preset : availablePresets)
    {
        juce::String displayName = (preset == "vocal_chain")
            ? juce::String("Vocal Chain (Active Track)")
            : preset.replace("_", " ");
        if (preset != "vocal_chain")
            displayName = displayName.substring(0, 1).toUpperCase() + displayName.substring(1);
        presetComboBox.addItem(displayName, id++);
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
