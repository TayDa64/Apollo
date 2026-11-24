/*
  ==============================================================================

    FXChainPanel.cpp
    
    Implementation of the FX chain visual editor with drag-and-drop reordering.

  ==============================================================================
*/

#include "FXChainPanel.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include "../Project/ProjectState.h"

namespace
{
void drawFXVectorIcon(juce::Graphics& g, const juce::String& type,
                      juce::Rectangle<float> area, juce::Colour colour)
{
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
        // Smooth bell/shelf EQ curve
        p.startNewSubPath(left, cy + h * 0.2f);
        p.cubicTo(left + w * 0.25f, cy + h * 0.2f, left + w * 0.30f, top, cx, top + h * 0.1f);
        p.cubicTo(right - w * 0.30f, top, right - w * 0.25f, bottom - h * 0.1f, right, cy);
        g.strokePath(p, stroke);
    }
    else if (type == "compressor" || type == "comp")
    {
        // Dynamics knee transfer curve
        p.startNewSubPath(left, bottom);
        p.lineTo(cx, cy - h * 0.1f);
        p.lineTo(right, top + h * 0.15f);
        g.strokePath(p, stroke);
        g.fillEllipse(cx - 2.2f, cy - h * 0.1f - 2.2f, 4.4f, 4.4f);
    }
    else if (type == "reverb" || type == "rev")
    {
        // Concentric acoustic reflections
        const float r1 = juce::jmin(w, h) * 0.22f;
        const float r2 = juce::jmin(w, h) * 0.48f;
        g.fillEllipse(cx - 2.0f, cy - 2.0f, 4.0f, 4.0f);
        g.drawEllipse(cx - r1, cy - r1, r1 * 2.0f, r1 * 2.0f, 1.4f);
        g.setColour(colour.withAlpha(0.6f));
        g.drawEllipse(cx - r2, cy - r2, r2 * 2.0f, r2 * 2.0f, 1.3f);
    }
    else if (type == "delay")
    {
        // Decaying echo bars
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
        // Soft-clipping S-curve
        p.startNewSubPath(left, bottom);
        p.cubicTo(left + w * 0.35f, bottom, left + w * 0.35f, top, right, top);
        g.strokePath(p, stroke);
    }
    else if (type == "limiter")
    {
        // Brickwall ceiling line + clipped signal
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
        // Dual detuned sine waves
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
        // Low-pass filter slope with slight resonance peak
        p.startNewSubPath(left, cy);
        p.lineTo(cx - w * 0.08f, cy);
        p.quadraticTo(cx + w * 0.05f, top, cx + w * 0.16f, cy);
        p.lineTo(right, bottom);
        g.strokePath(p, stroke);
    }
    else
    {
        // Generic FX node diamond
        p.startNewSubPath(cx, top);
        p.lineTo(right - w * 0.15f, cy);
        p.lineTo(cx, bottom);
        p.lineTo(left + w * 0.15f, cy);
        p.closeSubPath();
        g.strokePath(p, stroke);
    }
}
} // namespace

//==============================================================================
// FXUnitComponent
//==============================================================================

FXUnitComponent::FXUnitComponent(const FXUnit& unit)
    : fxUnit(unit)
{
    enableButton.setToggleState(unit.enabled, juce::dontSendNotification);
    enableButton.onClick = [this]() {
        fxUnit.enabled = enableButton.getToggleState();
        if (listener)
            listener->fxUnitToggled(this, fxUnit.enabled);
        repaint();
    };
    addAndMakeVisible(enableButton);
}

juce::Colour FXUnitComponent::getTypeColor() const
{
    if (fxUnit.type == "eq" || fxUnit.type == "equalizer")
        return juce::Colour(100, 200, 255);  // Blue
    if (fxUnit.type == "compressor" || fxUnit.type == "comp")
        return juce::Colour(255, 200, 100);  // Orange
    if (fxUnit.type == "reverb" || fxUnit.type == "rev")
        return juce::Colour(200, 150, 255);  // Purple
    if (fxUnit.type == "delay")
        return juce::Colour(150, 255, 200);  // Cyan/Green
    if (fxUnit.type == "saturation" || fxUnit.type == "sat" || fxUnit.type == "distortion")
        return juce::Colour(255, 100, 100);  // Red
    if (fxUnit.type == "limiter")
        return juce::Colour(255, 255, 100);  // Yellow
    if (fxUnit.type == "chorus")
        return juce::Colour(100, 255, 200);  // Teal
    if (fxUnit.type == "filter")
        return juce::Colour(255, 150, 200);  // Pink
    
    return juce::Colours::grey;
}

juce::String FXUnitComponent::getTypeIcon() const
{
    if (fxUnit.type == "eq" || fxUnit.type == "equalizer")
        return "~";  // Changed from ≈
    if (fxUnit.type == "compressor" || fxUnit.type == "comp")
        return "O";  // Changed from ◉
    if (fxUnit.type == "reverb" || fxUnit.type == "rev")
        return "@";  // Changed from ◎
    if (fxUnit.type == "delay")
        return "D";  // Changed from ⟳
    if (fxUnit.type == "saturation" || fxUnit.type == "sat" || fxUnit.type == "distortion")
        return "!";  // Changed from ⚡
    if (fxUnit.type == "limiter")
        return "=";  // Changed from ▬
    if (fxUnit.type == "chorus")
        return "<>";  // Changed from ◇
    if (fxUnit.type == "filter")
        return "F";  // Changed from ∿
    
    return "*";  // Changed from ●
}

void FXUnitComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().reduced(2);
    auto cardBounds = bounds.toFloat();
    
    const juce::Colour accentColour = getTypeColor();
    const juce::Colour activeAccent = fxUnit.enabled ? accentColour : accentColour.withAlpha(0.35f);
    
    // Dark card background with subtle type-color tint
    g.setColour(fxUnit.enabled ? AppColours::surfaceAlt.interpolatedWith(accentColour, 0.14f)
                               : AppColours::surface.darker(0.15f));
    g.fillRoundedRectangle(cardBounds, 6.0f);

    // Colored top accent bar
    g.setColour(activeAccent);
    g.fillRoundedRectangle(cardBounds.getX() + 1.0f, cardBounds.getY() + 1.0f,
                           cardBounds.getWidth() - 2.0f, 3.5f, 2.0f);

    // Card border / selection ring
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
    
    // Draw drag hover indicator
    if (dragHover)
    {
        g.setColour(AppColours::primaryLight);
        if (dragHoverLeft)
            g.fillRect(bounds.getX() - 4, bounds.getY(), 4, bounds.getHeight());
        else
            g.fillRect(bounds.getRight(), bounds.getY(), 4, bounds.getHeight());
    }
    
    // Content region above enable toggle button
    auto contentBounds = bounds.withTrimmedTop(5).withTrimmedBottom(20);
    auto iconBounds = contentBounds.removeFromTop(juce::jmax(18, contentBounds.getHeight() / 2)).toFloat().reduced(4.0f, 2.0f);
    drawFXVectorIcon(g, fxUnit.type, iconBounds, fxUnit.enabled ? accentColour.brighter(0.25f) : AppColours::textDisabled);
    
    // Name
    g.setColour(fxUnit.enabled ? AppColours::textPrimary : AppColours::textDisabled);
    g.setFont(juce::Font(11.5f, juce::Font::bold));
    g.drawFittedText(fxUnit.displayName, contentBounds.reduced(2, 0), juce::Justification::centred, 1);
}

void FXUnitComponent::resized()
{
    auto bounds = getLocalBounds();
    enableButton.setBounds(bounds.removeFromBottom(20).reduced(5, 2));
}

void FXUnitComponent::mouseDown(const juce::MouseEvent& e)
{
    if (listener)
        listener->fxUnitClicked(this);
}

void FXUnitComponent::mouseDrag(const juce::MouseEvent& e)
{
    // Start drag after threshold
    if (e.getDistanceFromDragStart() > 5)
    {
        // Find our DragAndDropContainer
        if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor(this))
        {
            // Create a snapshot for drag image
            auto snapshot = createComponentSnapshot(getLocalBounds());
            
            // Scale it down slightly for better visual
            auto scaledImage = snapshot.rescaled(
                (int)(getWidth() * 0.8f), 
                (int)(getHeight() * 0.8f)
            );
            
            // Start the drag - use our ID as the description
            container->startDragging(fxUnit.id, this, 
                juce::ScaledImage(scaledImage), true, nullptr,
                &e.source);
            
            if (listener)
                listener->fxUnitDragStarted(this);
        }
    }
}

void FXUnitComponent::mouseUp(const juce::MouseEvent& e)
{
    // Clear any drag hover state
    dragHover = false;
    repaint();
}

bool FXUnitComponent::isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details)
{
    // Accept drops from other FXUnitComponents
    return dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()) != nullptr;
}

void FXUnitComponent::itemDragEnter(const juce::DragAndDropTarget::SourceDetails& details)
{
    // Determine if drop on left or right half
    bool isLeft = details.localPosition.x < getWidth() / 2;
    setDragHover(true, isLeft);
}

void FXUnitComponent::itemDragExit(const juce::DragAndDropTarget::SourceDetails& /*details*/)
{
    setDragHover(false, false);
}

void FXUnitComponent::itemDropped(const juce::DragAndDropTarget::SourceDetails& details)
{
    bool dropLeft = details.localPosition.x < getWidth() / 2;
    
    if (auto* sourceUnit = dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()))
    {
        if (listener && sourceUnit != this)
        {
            listener->fxUnitDropped(sourceUnit, this, dropLeft);
        }
    }
    
    setDragHover(false, false);
}

void FXUnitComponent::setFXUnit(const FXUnit& unit)
{
    fxUnit = unit;
    enableButton.setToggleState(unit.enabled, juce::dontSendNotification);
    repaint();
}

void FXUnitComponent::setSelected(bool sel)
{
    selected = sel;
    repaint();
}

void FXUnitComponent::setEnabled(bool enabled)
{
    fxUnit.enabled = enabled;
    enableButton.setToggleState(enabled, juce::dontSendNotification);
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
    busLabel.setFont(juce::Font(13.0f, juce::Font::bold));
    busLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(busLabel);
    
    addButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    addButton.setTooltip("Add effect to this bus");
    addButton.onClick = [this]() {
        // Show FX selection menu
        juce::PopupMenu menu;
        menu.addItem(1, "EQ");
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
                if (safeThis != nullptr && result > 0)
                {
                    FXUnit newUnit;
                    newUnit.id = juce::Uuid().toString();
                    
                    switch (result)
                    {
                        case 1: newUnit.type = "eq"; newUnit.displayName = "EQ"; break;
                        case 2: newUnit.type = "compressor"; newUnit.displayName = "Comp"; break;
                        case 3: newUnit.type = "reverb"; newUnit.displayName = "Reverb"; break;
                        case 4: newUnit.type = "delay"; newUnit.displayName = "Delay"; break;
                        case 5: newUnit.type = "saturation"; newUnit.displayName = "Sat"; break;
                        case 6: newUnit.type = "limiter"; newUnit.displayName = "Limiter"; break;
                        case 7: newUnit.type = "chorus"; newUnit.displayName = "Chorus"; break;
                        case 8: newUnit.type = "filter"; newUnit.displayName = "Filter"; break;
                    }
                    
                    safeThis->addFXUnit(newUnit);
                }
            });
    };
    addAndMakeVisible(addButton);
}

FXChainStrip::~FXChainStrip() {}

void FXChainStrip::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();
    
    // Background
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds.toFloat(), 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(bounds.toFloat().reduced(0.5f), 6.0f, 1.0f);
    
    // Draw connection lines between FX units
    if (fxUnits.size() > 1)
    {
        g.setColour(AppColours::textSecondary.withAlpha(0.6f));
        
        auto chainBounds = bounds;
        chainBounds.removeFromLeft(70);  // Bus label
        chainBounds.removeFromRight(35); // Add button
        
        int unitWidth = 65;
        int spacing = 15;
        int y = chainBounds.getCentreY();
        
        for (int i = 0; i < fxUnits.size() - 1; ++i)
        {
            int x1 = chainBounds.getX() + (i + 1) * (unitWidth + spacing) - spacing/2;
            int x2 = x1 + spacing;
            
            // Arrow line
            g.drawArrow(juce::Line<float>((float)x1, (float)y, (float)x2, (float)y), 1.8f, 7.0f, 5.5f);
        }
    }
    
    // Draw drop indicator at end if dragging to end of chain
    if (dragHoverAtEnd)
    {
        auto chainBounds = bounds;
        chainBounds.removeFromLeft(70);
        chainBounds.removeFromRight(35);
        
        int unitWidth = 60;
        int spacing = 15;
        int x = chainBounds.getX() + (int)fxUnits.size() * (unitWidth + spacing);
        
        g.setColour(AppColours::primaryLight);
        g.fillRect(x, bounds.getY() + 5, 4, bounds.getHeight() - 10);
    }
}

void FXChainStrip::resized()
{
    auto bounds = getLocalBounds();
    
    busLabel.setBounds(bounds.removeFromLeft(70));
    addButton.setBounds(bounds.removeFromRight(30).reduced(2, 8));
    
    updateLayout();
}

bool FXChainStrip::isInterestedInDragSource(const juce::DragAndDropTarget::SourceDetails& details)
{
    return dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()) != nullptr;
}

void FXChainStrip::itemDragEnter(const juce::DragAndDropTarget::SourceDetails& /*details*/)
{
    dragHoverAtEnd = true;
    repaint();
}

void FXChainStrip::itemDragMove(const juce::DragAndDropTarget::SourceDetails& details)
{
    // Calculate if we're hovering past all units
    auto chainBounds = getLocalBounds();
    chainBounds.removeFromLeft(70);
    chainBounds.removeFromRight(35);
    
    int unitWidth = 60;
    int spacing = 15;
    int chainEndX = chainBounds.getX() + (int)fxUnits.size() * (unitWidth + spacing);
    
    // Show indicator only when hovering past the last unit
    bool wasDragHoverAtEnd = dragHoverAtEnd;
    dragHoverAtEnd = details.localPosition.x > chainEndX - 30;
    
    if (wasDragHoverAtEnd != dragHoverAtEnd)
        repaint();
}

void FXChainStrip::itemDragExit(const juce::DragAndDropTarget::SourceDetails& /*details*/)
{
    dragHoverAtEnd = false;
    repaint();
}

void FXChainStrip::itemDropped(const juce::DragAndDropTarget::SourceDetails& details)
{
    if (auto* sourceUnit = dynamic_cast<FXUnitComponent*>(details.sourceComponent.get()))
    {
        // Check if this came from this strip or another
        auto* sourceStrip = sourceUnit->findParentComponentOfClass<FXChainStrip>();
        
        if (sourceStrip == this)
        {
            // Move within same strip - move to end
            int sourceIndex = getIndexOfUnit(sourceUnit);
            if (sourceIndex >= 0 && sourceIndex < fxUnits.size() - 1)
            {
                moveUnit(sourceIndex, fxUnits.size() - 1);
            }
        }
        else if (sourceStrip != nullptr)
        {
            // Moving from another strip
            FXUnit unitCopy = sourceUnit->getFXUnit();
            unitCopy.id = juce::Uuid().toString();  // New ID for the copy
            
            sourceStrip->removeFXUnitById(sourceUnit->getFXUnit().id);
            addFXUnit(unitCopy);
        }
    }
    
    dragHoverAtEnd = false;
    repaint();
}

void FXChainStrip::setChain(const juce::Array<FXUnit>& chain)
{
    clearChain();
    
    for (const auto& unit : chain)
        addFXUnit(unit);
}

void FXChainStrip::addFXUnit(const FXUnit& unit)
{
    auto* comp = fxUnits.add(new FXUnitComponent(unit));
    comp->setListener(this);
    addAndMakeVisible(comp);
    updateLayout();
    
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::insertFXUnit(const FXUnit& unit, int index)
{
    index = juce::jlimit(0, fxUnits.size(), index);
    
    auto* comp = new FXUnitComponent(unit);
    comp->setListener(this);
    fxUnits.insert(index, comp);
    addAndMakeVisible(comp);
    updateLayout();
    
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::removeFXUnit(int index)
{
    if (index >= 0 && index < fxUnits.size())
    {
        if (fxUnits[index] == selectedUnit)
            selectedUnit = nullptr;
        
        fxUnits.remove(index);
        updateLayout();
        
        listeners.call([this](Listener& l) { l.chainChanged(this); });
    }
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

void FXChainStrip::clearChain()
{
    selectedUnit = nullptr;
    fxUnits.clear();
}

void FXChainStrip::moveUnit(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= fxUnits.size() ||
        toIndex < 0 || toIndex >= fxUnits.size() ||
        fromIndex == toIndex)
        return;
    
    fxUnits.move(fromIndex, toIndex);
    updateLayout();
    
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::setBusName(const juce::String& name)
{
    busName = name;
    busLabel.setText(name + ":", juce::dontSendNotification);
}

juce::Array<FXUnit> FXChainStrip::getChain() const
{
    juce::Array<FXUnit> chain;
    for (auto* comp : fxUnits)
        chain.add(comp->getFXUnit());
    return chain;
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
    if (selectedUnit && selectedUnit != unit)
        selectedUnit->setSelected(false);
    
    selectedUnit = unit;
    selectedUnit->setSelected(true);
    
    listeners.call([this, unit](Listener& l) { l.fxUnitSelected(this, unit); });
}

void FXChainStrip::fxUnitToggled(FXUnitComponent* unit, bool enabled)
{
    juce::ignoreUnused(unit, enabled);
    listeners.call([this](Listener& l) { l.chainChanged(this); });
}

void FXChainStrip::fxUnitDragStarted(FXUnitComponent* unit)
{
    juce::ignoreUnused(unit);
    // Clear any existing hover states
    clearDragHovers();
}

void FXChainStrip::fxUnitDropped(FXUnitComponent* source, FXUnitComponent* target, bool dropLeft)
{
    int sourceIndex = getIndexOfUnit(source);
    int targetIndex = getIndexOfUnit(target);
    
    // Check if source is in this strip
    if (sourceIndex >= 0)
    {
        // Same strip reordering
        int newIndex = dropLeft ? targetIndex : targetIndex + 1;
        
        // Adjust for removal
        if (sourceIndex < newIndex)
            newIndex--;
        
        if (newIndex != sourceIndex)
            moveUnit(sourceIndex, newIndex);
    }
    else
    {
        // Source is from another strip - need to copy/move
        auto* sourceStrip = source->findParentComponentOfClass<FXChainStrip>();
        if (sourceStrip != nullptr)
        {
            FXUnit unitCopy = source->getFXUnit();
            unitCopy.id = juce::Uuid().toString();
            
            sourceStrip->removeFXUnitById(source->getFXUnit().id);
            
            int newIndex = dropLeft ? targetIndex : targetIndex + 1;
            insertFXUnit(unitCopy, newIndex);
        }
    }
    
    clearDragHovers();
}

void FXChainStrip::updateLayout()
{
    auto bounds = getLocalBounds();
    bounds.removeFromLeft(70);  // Bus label
    bounds.removeFromRight(35); // Add button
    bounds = bounds.reduced(5);
    
    int unitWidth = 60;
    int spacing = 15;
    int x = bounds.getX();
    
    for (auto* unit : fxUnits)
    {
        unit->setBounds(x, bounds.getY(), unitWidth, bounds.getHeight());
        x += unitWidth + spacing;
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
// FXParameterPanel
//==============================================================================

FXParameterPanel::FXParameterPanel()
{
    titleLabel.setFont(juce::Font(14.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    titleLabel.setText("Select an effect to edit", juce::dontSendNotification);
    addAndMakeVisible(titleLabel);
}

void FXParameterPanel::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds();
    
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds.toFloat(), 4.0f);
    
    // Top border
    g.setColour(AppColours::border);
    g.drawLine(0.0f, 0.5f, (float)getWidth(), 0.5f, 1.0f);
}

void FXParameterPanel::resized()
{
    auto bounds = getLocalBounds().reduced(10, 5);
    
    titleLabel.setBounds(bounds.removeFromTop(25));
    bounds.removeFromTop(5);
    
    // Layout sliders in a grid
    int sliderHeight = 30;
    int y = bounds.getY();
    
    for (int i = 0; i < sliders.size(); ++i)
    {
        auto row = bounds.removeFromTop(sliderHeight);
        
        if (i < labels.size())
            labels[i]->setBounds(row.removeFromLeft(80));
        
        sliders[i]->setBounds(row);
    }
}

void FXParameterPanel::setFXUnit(const FXUnit& unit)
{
    currentUnit = unit;
    hasUnit = true;
    
    titleLabel.setText(unit.displayName + " Parameters", juce::dontSendNotification);
    
    updateSliders();
}

void FXParameterPanel::clearFXUnit()
{
    hasUnit = false;
    currentUnit = {};
    titleLabel.setText("Select an effect to edit", juce::dontSendNotification);
    sliders.clear();
    labels.clear();
    repaint();
}

void FXParameterPanel::updateSliders()
{
    sliders.clear();
    labels.clear();
    
    // Create sliders based on FX type
    std::vector<std::pair<juce::String, std::pair<float, float>>> params;
    
    if (currentUnit.type == "eq" || currentUnit.type == "equalizer")
    {
        params = {
            {"Low", {-12.0f, 12.0f}},
            {"Mid", {-12.0f, 12.0f}},
            {"High", {-12.0f, 12.0f}},
            {"Low Freq", {50.0f, 500.0f}},
            {"High Freq", {2000.0f, 12000.0f}}
        };
    }
    else if (currentUnit.type == "compressor" || currentUnit.type == "comp")
    {
        params = {
            {"Threshold", {-60.0f, 0.0f}},
            {"Ratio", {1.0f, 20.0f}},
            {"Attack", {0.1f, 100.0f}},
            {"Release", {10.0f, 1000.0f}},
            {"Makeup", {0.0f, 24.0f}}
        };
    }
    else if (currentUnit.type == "reverb" || currentUnit.type == "rev")
    {
        params = {
            {"Size", {0.0f, 1.0f}},
            {"Decay", {0.1f, 10.0f}},
            {"Damping", {0.0f, 1.0f}},
            {"Mix", {0.0f, 1.0f}},
            {"Pre-Delay", {0.0f, 100.0f}}
        };
    }
    else if (currentUnit.type == "delay")
    {
        params = {
            {"Time", {1.0f, 2000.0f}},
            {"Feedback", {0.0f, 0.95f}},
            {"Mix", {0.0f, 1.0f}},
            {"HP Filter", {20.0f, 2000.0f}},
            {"LP Filter", {1000.0f, 20000.0f}}
        };
    }
    else if (currentUnit.type == "saturation" || currentUnit.type == "sat")
    {
        params = {
            {"Drive", {0.0f, 100.0f}},
            {"Mix", {0.0f, 1.0f}},
            {"Tone", {0.0f, 1.0f}},
            {"Output", {-12.0f, 12.0f}}
        };
    }
    else if (currentUnit.type == "limiter")
    {
        params = {
            {"Ceiling", {-12.0f, 0.0f}},
            {"Release", {10.0f, 500.0f}}
        };
    }
    
    for (const auto& [name, range] : params)
    {
        auto* label = labels.add(new juce::Label({}, name));
        label->setColour(juce::Label::textColourId, juce::Colours::lightgrey);
        addAndMakeVisible(label);
        
        auto* slider = sliders.add(new juce::Slider(juce::Slider::LinearHorizontal, 
                                                     juce::Slider::TextBoxRight));
        slider->setRange(range.first, range.second);
        slider->setColour(juce::Slider::trackColourId, juce::Colour(60, 60, 100));
        slider->setColour(juce::Slider::thumbColourId, juce::Colour(100, 150, 255));
        
        // Set current value if exists
        auto it = currentUnit.parameters.find(name.toLowerCase().replaceCharacter(' ', '_'));
        if (it != currentUnit.parameters.end())
            slider->setValue(it->second, juce::dontSendNotification);
        else
            slider->setValue((range.first + range.second) / 2.0f, juce::dontSendNotification);
        
        juce::String paramName = name.toLowerCase().replaceCharacter(' ', '_');
        slider->onValueChange = [this, paramName]() {
            // Find the slider and notify
            for (int i = 0; i < sliders.size(); ++i)
            {
                if (auto* s = sliders[i])
                {
                    listeners.call([&](Listener& l) {
                        l.parameterChanged(currentUnit.id, paramName, (float)s->getValue());
                    });
                    break;
                }
            }
        };
        
        addAndMakeVisible(slider);
    }
    
    resized();
}

//==============================================================================
// FXChainPanel
//==============================================================================

FXChainPanel::FXChainPanel()
{
    titleLabel.setText("FX Chain", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(18.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    
    presetComboBox.setTextWhenNothingSelected("Select Preset...");
    presetComboBox.onChange = [this]() {
        int idx = presetComboBox.getSelectedItemIndex();
        if (idx >= 0 && idx < availablePresets.size())
            loadPreset(availablePresets[idx]);
    };
    
    resetButton.setColour(juce::TextButton::buttonColourId, AppColours::error.withAlpha(0.75f));
    resetButton.onClick = [this]() { resetToDefault(); };
    
    copyButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    copyButton.setTooltip("Copy current FX chain to clipboard");
    copyButton.onClick = [this]() { copyChainToClipboard(); };
    
    pasteButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    pasteButton.setTooltip("Paste FX chain from clipboard");
    pasteButton.onClick = [this]() { pasteChainFromClipboard(); };
    pasteButton.setEnabled(false);  // Disabled until something is copied
    
    addAndMakeVisible(titleLabel);
    addAndMakeVisible(presetComboBox);
    addAndMakeVisible(resetButton);
    addAndMakeVisible(copyButton);
    addAndMakeVisible(pasteButton);
    
    // Setup bus strips
    masterStrip.setBusName("Master");
    drumsStrip.setBusName("Drums");
    bassStrip.setBusName("Bass");
    melodicStrip.setBusName("Melodic");
    
    masterStrip.addListener(this);
    drumsStrip.addListener(this);
    bassStrip.addListener(this);
    melodicStrip.addListener(this);
    
    addAndMakeVisible(masterStrip);
    addAndMakeVisible(drumsStrip);
    addAndMakeVisible(bassStrip);
    addAndMakeVisible(melodicStrip);
    
    parameterPanel.addListener(this);
    addAndMakeVisible(parameterPanel);
    
    // Populate presets
    populatePresetComboBox();
}

FXChainPanel::~FXChainPanel() {}

void FXChainPanel::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);
    
    // Header background + subtle bottom divider
    g.setColour(AppColours::surface);
    g.fillRect(0, 0, getWidth(), 48);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(48, 0.0f, (float)getWidth());
}

void FXChainPanel::resized()
{
    auto bounds = getLocalBounds();
    
    // Header using FlexBox for responsive layout
    auto header = bounds.removeFromTop(48).reduced(Layout::paddingMD, Layout::paddingSM);
    
    juce::FlexBox headerFlex = Layout::createRowFlex(juce::FlexBox::JustifyContent::spaceBetween);
    headerFlex.items.add(juce::FlexItem(titleLabel).withWidth(110.0f).withHeight(30.0f));
    headerFlex.items.add(juce::FlexItem().withFlex(1.0f));  // Spacer
    headerFlex.items.add(juce::FlexItem(presetComboBox).withWidth(160.0f).withHeight(30.0f).withMargin({0, Layout::paddingSM, 0, 0}));
    headerFlex.items.add(juce::FlexItem(copyButton).withWidth(56.0f).withHeight(30.0f).withMargin({0, Layout::paddingSM, 0, Layout::paddingSM}));
    headerFlex.items.add(juce::FlexItem(pasteButton).withWidth(56.0f).withHeight(30.0f).withMargin({0, Layout::paddingSM, 0, 0}));
    headerFlex.items.add(juce::FlexItem(resetButton).withWidth(56.0f).withHeight(30.0f));
    headerFlex.performLayout(header);
    
    // Parameter panel (bottom) - adaptive height
    int paramHeight = juce::jmax(120, juce::jmin(200, bounds.getHeight() / 3));
    parameterPanel.setBounds(bounds.removeFromBottom(paramHeight));
    
    // Bus strips - calculate height based on available space
    bounds = bounds.reduced(Layout::paddingSM);
    int numStrips = 4;
    int totalGaps = (numStrips - 1) * Layout::componentGapSM;
    int availableForStrips = bounds.getHeight() - totalGaps;
    int stripHeight = juce::jmax(45, juce::jmin(70, availableForStrips / numStrips));
    
    masterStrip.setBounds(bounds.removeFromTop(stripHeight));
    bounds.removeFromTop(Layout::componentGapSM);
    drumsStrip.setBounds(bounds.removeFromTop(stripHeight));
    bounds.removeFromTop(Layout::componentGapSM);
    bassStrip.setBounds(bounds.removeFromTop(stripHeight));
    bounds.removeFromTop(Layout::componentGapSM);
    melodicStrip.setBounds(bounds.removeFromTop(stripHeight));
}

void FXChainPanel::loadFromGenre(const juce::String& genreId, const juce::var& fxChainsJSON)
{
    currentGenre = genreId;
    
    // Parse FX chains for each bus
    auto parseFXChain = [](const juce::var& json) -> juce::Array<FXUnit> {
        juce::Array<FXUnit> chain;
        if (auto* arr = json.getArray())
        {
            for (const auto& item : *arr)
            {
                FXUnit unit;
                unit.id = juce::Uuid().toString();
                
                // Handle both string format ("EQ") and object format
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
    
    // Load chains
    masterStrip.setChain(parseFXChain(fxChainsJSON.getProperty("master", juce::var())));
    drumsStrip.setChain(parseFXChain(fxChainsJSON.getProperty("drums", juce::var())));
    bassStrip.setChain(parseFXChain(fxChainsJSON.getProperty("bass", juce::var())));
    melodicStrip.setChain(parseFXChain(fxChainsJSON.getProperty("melodic", juce::var())));
}

void FXChainPanel::loadPreset(const juce::String& presetName)
{
    applyGenrePreset(presetName);
}

void FXChainPanel::resetToDefault()
{
    masterStrip.clearChain();
    drumsStrip.clearChain();
    bassStrip.clearChain();
    melodicStrip.clearChain();
    parameterPanel.clearFXUnit();
    
    listeners.call([this](Listener& l) { l.fxChainChanged(this); });
}

void FXChainPanel::copyChainToClipboard()
{
    // Store the current FX chain as JSON
    clipboardJSON = toJSON();
    
    // Also copy to system clipboard for external paste
    juce::SystemClipboard::copyTextToClipboard(clipboardJSON);
    
    // Enable paste button
    pasteButton.setEnabled(true);
    
    DBG("FX Chain copied to clipboard");
}

void FXChainPanel::pasteChainFromClipboard()
{
    // Try internal clipboard first, then system clipboard
    juce::String jsonToPaste = clipboardJSON;
    
    if (jsonToPaste.isEmpty())
    {
        // Try system clipboard
        jsonToPaste = juce::SystemClipboard::getTextFromClipboard();
    }
    
    if (jsonToPaste.isEmpty())
    {
        DBG("Nothing to paste - clipboard empty");
        return;
    }
    
    // Parse and apply the FX chain
    auto parsed = juce::JSON::parse(jsonToPaste);
    if (parsed.isVoid())
    {
        DBG("Failed to parse clipboard JSON");
        return;
    }
    
    // Helper to parse a chain array
    auto parseFXChain = [](const juce::var& json) -> juce::Array<FXUnit> {
        juce::Array<FXUnit> chain;
        if (auto* arr = json.getArray())
        {
            for (const auto& item : *arr)
            {
                chain.add(FXUnit::fromJSON(item));
            }
        }
        return chain;
    };
    
    // Apply to each strip
    masterStrip.setChain(parseFXChain(parsed.getProperty("master", juce::var())));
    drumsStrip.setChain(parseFXChain(parsed.getProperty("drums", juce::var())));
    bassStrip.setChain(parseFXChain(parsed.getProperty("bass", juce::var())));
    melodicStrip.setChain(parseFXChain(parsed.getProperty("melodic", juce::var())));
    
    // Notify listeners
    listeners.call([this](Listener& l) { l.fxChainChanged(this); });
    
    DBG("FX Chain pasted from clipboard");
}

juce::Array<FXUnit> FXChainPanel::getChainForBus(const juce::String& bus) const
{
    if (bus == "master") return masterStrip.getChain();
    if (bus == "drums") return drumsStrip.getChain();
    if (bus == "bass") return bassStrip.getChain();
    if (bus == "melodic") return melodicStrip.getChain();
    return {};
}

juce::String FXChainPanel::toJSON() const
{
    auto* root = new juce::DynamicObject();
    
    auto chainToVar = [](const juce::Array<FXUnit>& chain) -> juce::var {
        juce::Array<juce::var> arr;
        for (const auto& unit : chain)
            arr.add(unit.toJSON());
        return juce::var(arr);
    };
    
    root->setProperty("master", chainToVar(masterStrip.getChain()));
    root->setProperty("drums", chainToVar(drumsStrip.getChain()));
    root->setProperty("bass", chainToVar(bassStrip.getChain()));
    root->setProperty("melodic", chainToVar(melodicStrip.getChain()));
    
    return juce::JSON::toString(juce::var(root));
}

void FXChainPanel::chainChanged(FXChainStrip* strip)
{
    juce::ignoreUnused(strip);
    
    // Auto-save to ProjectState when chain changes
    saveToProjectState();
    
    listeners.call([this](Listener& l) { l.fxChainChanged(this); });
}

void FXChainPanel::fxUnitSelected(FXChainStrip* strip, FXUnitComponent* unit)
{
    // Deselect from other strips
    if (strip != &masterStrip) { /* deselect in masterStrip */ }
    if (strip != &drumsStrip) { /* deselect in drumsStrip */ }
    if (strip != &bassStrip) { /* deselect in bassStrip */ }
    if (strip != &melodicStrip) { /* deselect in melodicStrip */ }
    
    if (unit)
        parameterPanel.setFXUnit(unit->getFXUnit());
    else
        parameterPanel.clearFXUnit();
}

void FXChainPanel::parameterChanged(const juce::String& fxId, 
                                     const juce::String& paramName, 
                                     float value)
{
    // Update the FX unit parameter
    // This would need to find the unit by ID and update it
    
    listeners.call([this](Listener& l) { l.fxChainChanged(this); });
}

void FXChainPanel::applyGenrePreset(const juce::String& genreId)
{
    // Hardcoded genre presets matching Python genres.json
    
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
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp"), 
                               createUnit("saturation", "Sat"), createUnit("limiter", "Limiter") });
        drumsStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp"), 
                              createUnit("saturation", "Sat") });
        bassStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        melodicStrip.setChain({ createUnit("eq", "EQ"), createUnit("reverb", "Reverb"), 
                                createUnit("delay", "Delay") });
    }
    else if (genreId == "lofi")
    {
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("saturation", "Sat"), 
                               createUnit("comp", "Comp") });
        drumsStrip.setChain({ createUnit("saturation", "Sat"), createUnit("filter", "Filter") });
        bassStrip.setChain({ createUnit("saturation", "Sat") });
        melodicStrip.setChain({ createUnit("filter", "Filter"), createUnit("chorus", "Chorus"), 
                                createUnit("reverb", "Reverb") });
    }
    else if (genreId == "boom_bap")
    {
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        drumsStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp"), 
                              createUnit("saturation", "Sat") });
        bassStrip.setChain({ createUnit("eq", "EQ") });
        melodicStrip.setChain({ createUnit("eq", "EQ"), createUnit("reverb", "Reverb") });
    }
    else if (genreId == "house")
    {
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp"), 
                               createUnit("limiter", "Limiter") });
        drumsStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        bassStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        melodicStrip.setChain({ createUnit("eq", "EQ"), createUnit("reverb", "Reverb"), 
                                createUnit("delay", "Delay") });
    }
    else if (genreId == "g_funk")
    {
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        drumsStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        bassStrip.setChain({ createUnit("eq", "EQ"), createUnit("chorus", "Chorus") });
        melodicStrip.setChain({ createUnit("eq", "EQ"), createUnit("chorus", "Chorus"), 
                                createUnit("reverb", "Reverb") });
    }
    else if (genreId == "ethiopian_traditional" || genreId == "eskista")
    {
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        drumsStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        bassStrip.setChain({ createUnit("eq", "EQ") });
        melodicStrip.setChain({ createUnit("eq", "EQ"), createUnit("reverb", "Reverb") });
    }
    else
    {
        // Default minimal chain
        masterStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp"), 
                               createUnit("limiter", "Limiter") });
        drumsStrip.setChain({ createUnit("eq", "EQ"), createUnit("comp", "Comp") });
        bassStrip.setChain({ createUnit("eq", "EQ") });
        melodicStrip.setChain({ createUnit("eq", "EQ") });
    }
    
    currentGenre = genreId;
    listeners.call([this](Listener& l) { l.fxChainChanged(this); });
}

void FXChainPanel::populatePresetComboBox()
{
    availablePresets = { "trap", "trap_soul", "lofi", "boom_bap", "house", 
                         "drill", "g_funk", "rnb", "ethiopian_traditional", "eskista" };
    
    presetComboBox.clear(juce::dontSendNotification);
    int id = 1;
    for (const auto& preset : availablePresets)
    {
        juce::String displayName = preset;
        displayName = displayName.replace("_", " ");
        displayName = displayName.substring(0, 1).toUpperCase() + displayName.substring(1);
        
        presetComboBox.addItem(displayName, id++);
    }
}

//==============================================================================
// ProjectState Integration

void FXChainPanel::setProjectState(Project::ProjectState* state)
{
    projectState = state;
    
    // Load existing FX chains from project state
    if (projectState != nullptr)
    {
        loadFromProjectState();
    }
}

void FXChainPanel::saveToProjectState()
{
    if (projectState == nullptr)
        return;
    
    // Save each bus chain to project state
    auto chainToJSON = [](const juce::Array<FXUnit>& chain) -> juce::String {
        juce::Array<juce::var> arr;
        for (const auto& unit : chain)
            arr.add(unit.toJSON());
        return juce::JSON::toString(juce::var(arr));
    };
    
    projectState->setFXChainForBus("master", chainToJSON(masterStrip.getChain()));
    projectState->setFXChainForBus("drums", chainToJSON(drumsStrip.getChain()));
    projectState->setFXChainForBus("bass", chainToJSON(bassStrip.getChain()));
    projectState->setFXChainForBus("melodic", chainToJSON(melodicStrip.getChain()));
    
    DBG("FX chains saved to ProjectState");
}

void FXChainPanel::loadFromProjectState()
{
    if (projectState == nullptr)
        return;
    
    // Parse JSON and set chains
    auto parseChain = [](const juce::String& json) -> juce::Array<FXUnit> {
        juce::Array<FXUnit> chain;
        auto parsed = juce::JSON::parse(json);
        if (auto* arr = parsed.getArray())
        {
            for (const auto& item : *arr)
                chain.add(FXUnit::fromJSON(item));
        }
        return chain;
    };
    
    auto masterJSON = projectState->getFXChainForBus("master");
    auto drumsJSON = projectState->getFXChainForBus("drums");
    auto bassJSON = projectState->getFXChainForBus("bass");
    auto melodicJSON = projectState->getFXChainForBus("melodic");
    
    // Only load if there's actually saved data
    auto masterChain = parseChain(masterJSON);
    auto drumsChain = parseChain(drumsJSON);
    auto bassChain = parseChain(bassJSON);
    auto melodicChain = parseChain(melodicJSON);
    
    // If all chains are empty, don't override - keep existing preset
    if (masterChain.isEmpty() && drumsChain.isEmpty() && 
        bassChain.isEmpty() && melodicChain.isEmpty())
    {
        DBG("No FX chains found in ProjectState, keeping current preset");
        return;
    }
    
    masterStrip.setChain(masterChain);
    drumsStrip.setChain(drumsChain);
    bassStrip.setChain(bassChain);
    melodicStrip.setChain(melodicChain);
    
    DBG("FX chains loaded from ProjectState");
}
