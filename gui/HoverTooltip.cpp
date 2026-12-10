// HoverTooltip.cpp — popup box above control, Lit style, on top.
#include "HoverTooltip.h"
#include "TransientBox.h"
#include "AccentLookAndFeel.h"

namespace accent::gui {

// Hover-label font: Inter Medium 15.0, matching the readout size. Layout
// measures from this font, so the popup sizes itself accordingly.
static juce::Font hoverLabelFont() {
    return juce::Font(juce::FontOptions(15.0f).withName("Inter").withStyle("Medium"));
}

HoverTooltip::HoverTooltip() {
    setOpaque(false);
    setVisible(false);
    // Must receive mouse events so hovering the tooltip sustains it and the
    // Attack/Sustain value line is clickable to edit (no visual change).
    setInterceptsMouseClicks(true, false);

    valueLabel_ = std::make_unique<juce::Label>("value", "");
    valueLabel_->setEditable(true, true, false);
    valueLabel_->setJustificationType(juce::Justification::centred);
    valueLabel_->setColour(juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    valueLabel_->setColour(juce::Label::textColourId, Theme::text());
    valueLabel_->setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
    valueLabel_->setColour(juce::Label::outlineWhenEditingColourId, juce::Colours::transparentBlack);
    valueLabel_->setFont(hoverLabelFont());
    valueLabel_->setVisible(false);
    valueLabel_->addListener(this);
    addChildComponent(*valueLabel_);
}

HoverTooltip::~HoverTooltip() {
    if (valueLabel_) valueLabel_->removeListener(this);
}

void HoverTooltip::paint(juce::Graphics& g) {
    if (!showing_ || lines_.isEmpty()) return;
    auto bounds = getLocalBounds().toFloat().reduced(2.0f);
    // Background: surface1 with hairline, rounded 6, subtle shadow
    const float r = 6.0f;
    g.setColour(Theme::surface1());
    g.fillRoundedRectangle(bounds, r);
    g.setColour(Theme::hairline());
    g.drawRoundedRectangle(bounds.reduced(0.5f), r, 1.0f);
    // Text centered, one centered row per line. Row 1 of a two-line tip is
    // drawn by the editable value label (identical look); skip it here to
    // avoid double-drawing.
    g.setColour(Theme::text());
    g.setFont(hoverLabelFont());
    auto inset = getLocalBounds().reduced(2);
    const int n = juce::jmax(1, lines_.size());
    const int rowH = inset.getHeight() / n;
    for (int i = 0; i < lines_.size(); ++i) {
        if (n > 1 && i == 1 && valueLabel_ && valueLabel_->isVisible())
            continue;
        auto row = inset.withY(inset.getY() + rowH * i)
                       .withHeight(i == n - 1 ? inset.getHeight() - rowH * i : rowH)
                       .toFloat();
        g.drawText(lines_[i], row, juce::Justification::centred);
    }
}

void HoverTooltip::showFor(juce::Component* target, const juce::String& text) {
    if (target == nullptr) { hideTip(); return; }
    juce::StringArray lines;
    lines.add(text);
    layoutFor(target, lines);
}

void HoverTooltip::showForLines(juce::Component* target, const juce::String& line1,
                                const juce::String& line2) {
    if (target == nullptr) { hideTip(); return; }
    juce::StringArray lines;
    lines.add(line1);
    lines.add(line2);
    layoutFor(target, lines);
}

void HoverTooltip::layoutFor(juce::Component* target, const juce::StringArray& lines) {
    target_ = target;
    lines_ = lines;
    showing_ = true;

    // Size popup: width from text content + horizontal padding (never from the
    // hovered control's width); height fits all centered lines.
    const int padX = 12;
    const int padY = 6;
    juce::Font f = hoverLabelFont();
    int textW = 0;
    for (const auto& ln : lines_)
        textW = juce::jmax(textW, (int)std::ceil(juce::GlyphArrangement::getStringWidth(f, ln)));
    int w = textW + padX * 2;
    w = juce::jlimit(40, 200, w);
    const int lineH = (int)std::ceil(f.getHeight());
    const int h = lineH * juce::jmax(1, lines_.size()) + padY * 2;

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
    // Second line (Attack/Sustain value) is an editable label placed exactly
    // over its painted row; single-line tips keep it hidden.
    if (valueLabel_) {
        if (lines_.size() > 1) {
            auto inset = getLocalBounds().reduced(2);
            const int rows = juce::jmax(1, lines_.size());
            const int rh = inset.getHeight() / rows;
            valueLabel_->setBounds(inset.withY(inset.getY() + rh)
                                         .withHeight(inset.getHeight() - rh));
            if (!valueLabel_->isBeingEdited())
                valueLabel_->setText(lines_[1], juce::dontSendNotification);
            valueLabel_->setVisible(true);
        } else {
            valueLabel_->setVisible(false);
        }
    }
    setVisible(true);
    toFront(false);
    repaint();
}

bool HoverTooltip::isEditingValue() const {
    return valueLabel_ != nullptr && valueLabel_->isBeingEdited();
}

void HoverTooltip::labelTextChanged(juce::Label* labelThatHasChanged) {
    if (labelThatHasChanged != valueLabel_.get() || valueLabel_ == nullptr)
        return;
    // Commit on Enter: the label commits via setText (sendNotification),
    // while layoutFor sync uses dontSendNotification so there is no loop.
    if (valueLabel_->isBeingEdited())
        return;
    auto* box = dynamic_cast<TransientBox*>(target_);
    if (box == nullptr) {
        if (lines_.size() > 1)
            valueLabel_->setText(lines_[1], juce::dontSendNotification);
        return;
    }
    juce::String txt = labelThatHasChanged->getText().trim();
    if (txt.isEmpty()) {
        valueLabel_->setText(box->getDisplayValue(), juce::dontSendNotification);
        return;
    }
    // Step 4J (4F pending): parse through the APVTS text function (the box
    // owns the rule — percent world, e.g. "+22 %"). The zero-guard still
    // rejects non-numeric garbage before anything commits.
    const double parsed = txt.getDoubleValue();
    if (juce::approximatelyEqual(parsed, 0.0) && !txt.containsChar('0')) {
        valueLabel_->setText(box->getDisplayValue(), juce::dontSendNotification);
        return;
    }
    box->setDisplayText(txt); // param text fn + jlimit + APVTS + tip refresh
}

void HoverTooltip::editorShown(juce::Label* label, juce::TextEditor& editor) {
    if (label != valueLabel_.get())
        return;
    // Dark borderless editor matching the tooltip (no visual change otherwise).
    editor.setColour(juce::TextEditor::backgroundColourId, Theme::surface1());
    editor.setColour(juce::TextEditor::textColourId, Theme::text());
    editor.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    editor.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    editor.setColour(juce::TextEditor::highlightColourId, Theme::text().withAlpha(0.25f));
    editor.setJustification(juce::Justification::centred);
    editor.selectAll();
}

void HoverTooltip::hideTip() {
    showing_ = false;
    target_ = nullptr;
    setVisible(false);
}

void HoverTooltip::mouseEnter(const juce::MouseEvent&) {
    // Moving onto the tooltip cancels the target box's 1 s hide countdown,
    // so the label stays on while hovered (same shared tooltip for all).
    if (showing_ && target_ != nullptr) {
        if (auto* tr = dynamic_cast<TransientBox*>(target_))
            tr->cancelTooltipHide();
    }
}

void HoverTooltip::mouseExit(const juce::MouseEvent&) {
    // Leaving the tooltip restarts the hide countdown unless the target box
    // itself is hovered (moving back onto the box is handled by its mouseEnter).
    if (showing_ && target_ != nullptr) {
        if (auto* tr = dynamic_cast<TransientBox*>(target_))
            tr->scheduleTooltipHide();
    }
}

} // namespace accent::gui
