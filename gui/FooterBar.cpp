// FooterBar.cpp — intruding panel bottom-right, round Lit buttons.
#include "FooterBar.h"
#include "AccentLookAndFeel.h"
#include "AccentEditor.h"
#include "HoverTooltip.h"

namespace accent::gui {

FooterBar::FooterBar(juce::AudioProcessorValueTreeState& apvts)
    : apvts_(apvts) {
    setOpaque(false);
    startTimerHz(30);

    // Mix/output knobs — Lit accent, same size/color as buttons, top=zero/default, only value shown
    mixKnob_ = std::make_unique<CustomKnob>(apvts_, "mix", "Mix");
    outputKnob_ = std::make_unique<CustomKnob>(apvts_, "output", "Output", " dB");
    addAndMakeVisible(*mixKnob_);
    addAndMakeVisible(*outputKnob_);

    // Power — twice as big (58px), standalone, no glow, ON=accent same as crowns, OFF=light grey
    powerButton_.setButtonText(juce::String::fromUTF8(u8"\u23FB")); // power symbol
    powerButton_.setClickingTogglesState(true);
    powerButton_.getProperties().set("isRound", true);
    powerButton_.getProperties().set("noBackground", true);
    powerButton_.getProperties().set("isPower", true); // 58px, no glow
    powerButton_.setWantsKeyboardFocus(false);
    powerButton_.setTooltip("Power");
    addAndMakeVisible(powerButton_);
    // Manual inverted sync: APVTS "bypass" true = bypassed (OFF), power toggle true = lit (ON)
    apvts_.addParameterListener("bypass", this);
    updateBypassButtonFromParam();
    powerButton_.onClick = [this] {
        bool isLit = powerButton_.getToggleState();
        bool newBypass = !isLit;
        if (auto* p = apvts_.getParameter("bypass")) {
            auto& range = p->getNormalisableRange();
            float norm = range.convertTo0to1(newBypass ? 1.0f : 0.0f);
            p->setValueNotifyingHost(norm);
        }
    };

    // Settings — standalone, no circle, same size/theme as Mix/Output
    settingsButton_.setButtonText(juce::String::fromUTF8(u8"\u2699")); // gear
    settingsButton_.setClickingTogglesState(false);
    settingsButton_.getProperties().set("isRound", true);
    settingsButton_.getProperties().set("noBackground", true);
    settingsButton_.setTooltip("Settings");
    settingsButton_.setEnabled(true);
    settingsButton_.onClick = [this] {
        if (onSettingsClicked) onSettingsClicked();
    };
    addAndMakeVisible(settingsButton_);
    powerButton_.addMouseListener(this, false);
    settingsButton_.addMouseListener(this, false);
    updateChildOpacity();
}

FooterBar::~FooterBar() {
    stopTimer();
    apvts_.removeParameterListener("bypass", this);
}

void FooterBar::parameterChanged(const juce::String&, float) {
    bypassPending_.store(true, std::memory_order_release);
}

void FooterBar::timerCallback() {
    if (bypassPending_.exchange(false, std::memory_order_acquire))
        updateBypassButtonFromParam();
    repaint();
}
void FooterBar::updateBypassButtonFromParam() {
    if (auto* v = apvts_.getRawParameterValue("bypass")) {
        bool isBypassed = v->load() >= 0.5f;
        bool isLit = !isBypassed;
        powerButton_.setToggleState(isLit, juce::dontSendNotification);
        powerButton_.repaint();
    }
}

void FooterBar::mouseEnter(const juce::MouseEvent& e) {
    // Opacity depends only on hover of this box itself
    if (!isHovered_) { isHovered_ = true; updateChildOpacity(); repaint(); }
    auto* comp = e.eventComponent;
    juce::String label;
    if (comp == &powerButton_) label = "Power";
    else if (comp == &settingsButton_) label = "Settings";
    else { repaint(); return; }
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) tip->showFor(comp, label);
    }
    repaint();
}
void FooterBar::mouseExit(const juce::MouseEvent& e) {
    // Only clear hover when mouse leaves this box entirely (not when moving between children)
    auto posInThis = e.getEventRelativeTo(this).getPosition();
    bool stillInside = getLocalBounds().contains(posInThis);
    if (!stillInside && isHovered_) { isHovered_ = false; updateChildOpacity(); repaint(); }
    auto* comp = e.eventComponent;
    if (comp == &powerButton_ || comp == &settingsButton_) {
        if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
            if (auto* tip = ed->getHoverTooltip()) tip->hideTip();
        }
    }
    repaint();
}
void FooterBar::mouseMove(const juce::MouseEvent& e) {
    juce::ignoreUnused(e);
    // Keep hover consistent if mouse is inside without enter (e.g. after drag)
    bool inside = isMouseOver(true);
    if (inside != isHovered_) { isHovered_ = inside; updateChildOpacity(); repaint(); }
    else repaint();
}
void FooterBar::updateChildOpacity() {
    const float a = isHovered_ ? 0.98f : 0.42f;
    if (mixKnob_) mixKnob_->setAlpha(a);
    if (outputKnob_) outputKnob_->setAlpha(a);
    powerButton_.setAlpha(a);
    settingsButton_.setAlpha(a);
}

void FooterBar::paint(juce::Graphics& g) {
    // Controls box same as title box — hover drives opacity only
    auto bounds = getLocalBounds().toFloat();
    const float r = 24.0f;
    const float bgAlpha = isHovered_ ? 0.96f : 0.42f;
    const float borderAlpha = isHovered_ ? 0.95f : 0.35f;
    g.setColour(Theme::surface1().withAlpha(bgAlpha));
    juce::Path p;
    p.addRoundedRectangle(bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight(),
                          r, r, true, false, false, false);
    g.fillPath(p);
    g.setColour(Theme::hairline().withAlpha(borderAlpha));
    g.strokePath(p, juce::PathStrokeType(1.0f));
}

void FooterBar::paintOverChildren(juce::Graphics& g) {
    juce::ignoreUnused(g);
    // Hover labels now handled by HoverTooltip popup on top (general module), not bottom
}

void FooterBar::resized() {
    // All 4 controls 36px aligned, tight side padding (hard-coded 40 pct reduction)
    const int footerW = getWidth();
    const int footerH = getHeight();
    const int handleReserve = 5; // was 8 -> 5
    const int pad = 2; // was 4 -> 2
    const int knobW = 36;
    const int knobH = 52;
    const int btnS = 36;
    const int gap = 8; // was 14 -> 8
    const int totalW = 4 * knobW; // 144
    const int innerW = footerW - 2 * pad - handleReserve; // 250-> 204 with new pad/handle
    const int startX = pad + (innerW - totalW - 3 * gap) / 2; // ~22 left with new values
    const int knobY = (footerH - knobH) / 2; // 4M4: 3 in 58 (children fit unchanged)
    const int btnY = knobY;
    mixKnob_->setBounds(startX + 0 * (knobW + gap), knobY, knobW, knobH);
    outputKnob_->setBounds(startX + 1 * (knobW + gap), knobY, knobW, knobH);
    settingsButton_.setBounds(startX + 2 * (knobW + gap), btnY, btnS, btnS);
    powerButton_.setBounds(startX + 3 * (knobW + gap), btnY, btnS, btnS);
}

} // namespace accent::gui
