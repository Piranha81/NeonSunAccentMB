// HoverTooltip.cpp — popup box above control, Lit style, on top.
#include "HoverTooltip.h"
#include "AccentLookAndFeel.h"

namespace accent::gui {

HoverTooltip::HoverTooltip() {
    setOpaque(false);
    setVisible(false);
    setInterceptsMouseClicks(false, false);
}

void HoverTooltip::paint(juce::Graphics& g) {
    if (!showing_ || text_.isEmpty()) return;
    auto bounds = getLocalBounds().toFloat().reduced(2.0f);
    // Background: surface1 with hairline, rounded 6, subtle shadow
    const float r = 6.0f;
    g.setColour(Theme::surface1());
    g.fillRoundedRectangle(bounds, r);
    g.setColour(Theme::hairline());
    g.drawRoundedRectangle(bounds.reduced(0.5f), r, 1.0f);
    // Text centered, Inter Medium 10.0 -> 16.0 hard-coded
    g.setColour(Theme::text());
    g.setFont(juce::Font(juce::FontOptions(16.0f).withName("Inter").withStyle("Medium")));
    g.drawText(text_, bounds, juce::Justification::centred);
}

void HoverTooltip::showFor(juce::Component* target, const juce::String& text) {
    if (target == nullptr) { hideTip(); return; }
    target_ = target;
    text_ = text;
    showing_ = true;

    // Size popup: width based on text + pad, height 22
    const int padX = 12;
    const int h = 22;
    juce::Font f(juce::FontOptions(16.0f).withName("Inter").withStyle("Medium"));
    int textW = (int)std::ceil(juce::GlyphArrangement::getStringWidth(f, text));
    int w = textW + padX * 2;
    w = juce::jlimit(40, 120, w);

    // Position above target, centered horizontally, 6px gap
    if (auto* parent = getParentComponent()) {
        auto targetBounds = target->getBounds();
        // Convert target bounds to parent coordinates if target not direct child
        // target is child of BandArea/Footer etc, which are children of editor
        // We need target bounds in parent (editor) coordinates
        juce::Rectangle<int> targetInParent = parent->getLocalArea(target->getParentComponent(), targetBounds);
        int x = targetInParent.getCentreX() - w / 2;
        int y = targetInParent.getY() - h - 6;
        // Keep inside parent
        x = juce::jlimit(2, parent->getWidth() - w - 2, x);
        y = juce::jlimit(2, parent->getHeight() - h - 2, y);
        setBounds(x, y, w, h);
    } else {
        setBounds(0, 0, w, h);
    }
    setVisible(true);
    toFront(false);
    repaint();
}

void HoverTooltip::hideTip() {
    showing_ = false;
    target_ = nullptr;
    setVisible(false);
}

} // namespace accent::gui
