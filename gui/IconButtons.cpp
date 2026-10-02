// IconButtons.cpp — drawn speaker + bolt (Step 4M3).
//
// Simplified clean paths (documented): the speaker is a cabinet rect +
// cone triangle with state marks (waves for solo, full-box X for mute);
// the bolt is a filled hexagon-ish polygon. No image assets. Everything is
// built in a 24x24 space and scaled to the button bounds, so strokes stay
// proportional at 6-band strip sizes.
#include "IconButtons.h"
#include "AccentLookAndFeel.h"

namespace accent::gui {

namespace {

// The ONLY red on screen: listen states (solo/mute). Bright system red —
// clearly distinct from the amber band accent (45°) and the gold theme
// accent (H=38). Verified: no other widget paints red.
const juce::Colour kListenRed(0xFFFF3B30);

constexpr float kBox = 24.0f; // design space for all icon paths

float fitScale(const juce::Rectangle<float>& area) {
    return juce::jmax(0.5f, juce::jmin(area.getWidth(), area.getHeight()) / kBox);
}

juce::AffineTransform fitTo(const juce::Rectangle<float>& area) {
    const float s = fitScale(area);
    return juce::AffineTransform::scale(s, s).translated(
        area.getCentreX() - 12.0f * s, area.getCentreY() - 12.0f * s);
}

// Speaker cabinet + cone, shared by all three listen states.
juce::Path speakerBase() {
    juce::Path p;
    p.addRoundedRectangle(4.0f, 9.0f, 5.0f, 6.0f, 1.0f); // cabinet
    p.startNewSubPath(9.0f, 9.0f);
    p.lineTo(15.0f, 5.0f);
    p.lineTo(15.0f, 19.0f);
    p.lineTo(9.0f, 15.0f);
    p.closeSubPath(); // cone
    return p;
}

// Solo sound waves: two arcs right of the cone (simplified: symmetric
// ±0.9 rad arcs instead of tapered wavefronts).
juce::Path soloWaves() {
    juce::Path p;
    p.addArc(11.0f, 8.0f, 8.0f, 8.0f, -0.9f, 0.9f, false);
    p.addArc(7.5f, 4.5f, 15.0f, 15.0f, -0.9f, 0.9f, false);
    return p;
}

// Mute cross: full-box X (simplified: diagonal strokes over the speaker
// instead of a clipped badge).
juce::Path muteCross() {
    juce::Path p;
    p.startNewSubPath(4.5f, 4.5f);
    p.lineTo(19.5f, 19.5f);
    p.startNewSubPath(19.5f, 4.5f);
    p.lineTo(4.5f, 19.5f);
    return p;
}

// Lightning bolt, filled polygon (simplified: single hexagon-ish shape,
// no inner shading facet).
juce::Path bolt() {
    juce::Path p;
    p.startNewSubPath(13.5f, 2.5f);
    p.lineTo(7.5f, 13.5f);
    p.lineTo(11.5f, 13.5f);
    p.lineTo(10.0f, 21.5f);
    p.lineTo(17.0f, 10.0f);
    p.lineTo(12.8f, 10.0f);
    p.closeSubPath();
    return p;
}

} // namespace

ListenButton::ListenButton() : juce::Button("Listen") {
    setClickingTogglesState(true); // toggle + onClick fire per click (4J pattern)
    setWantsKeyboardFocus(false);  // never steal DAW keys
}

void ListenButton::setListenState(State s) {
    if (s == state_)
        return;
    state_ = s;
    repaint();
}

void ListenButton::paintButton(juce::Graphics& g, bool isOver, bool isDown) {
    // Toggle state is meaningless for a tri-state (cycles via onClick);
    // paint reads state_ only. Greyscale except the reserved listen red.
    juce::Colour col = Theme::textDim();
    if (state_ != State::Off)
        col = kListenRed;
    if (isDown)
        col = col.withMultipliedLightness(0.85f);
    else if (isOver)
        col = col.withMultipliedLightness(1.15f);
    const auto area = getLocalBounds().toFloat().reduced(2.0f);
    const float s = fitScale(area);
    const auto t = fitTo(area);
    g.setColour(col);
    juce::Path base = speakerBase();
    base.applyTransform(t);
    g.strokePath(base, juce::PathStrokeType(2.0f * s, juce::PathStrokeType::curved,
                                            juce::PathStrokeType::rounded));
    juce::Path mark;
    if (state_ == State::Solo)
        mark = soloWaves();
    else if (state_ == State::Mute)
        mark = muteCross();
    if (!mark.isEmpty()) {
        mark.applyTransform(t);
        g.strokePath(mark, juce::PathStrokeType(2.0f * s,
                                               juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
    }
}

BoltButton::BoltButton() : juce::ToggleButton("") {
    setClickingTogglesState(true);
    setWantsKeyboardFocus(false); // never steal DAW keys
}

void BoltButton::paintButton(juce::Graphics& g, bool isOver, bool isDown) {
    // OFF: dark icon on dark (subtle). ON: inverted — light background,
    // dark bolt (mockup). Greyscale always, never band-tinted.
    const auto bounds = getLocalBounds().toFloat();
    if (getToggleState()) {
        g.setColour(juce::Colour(0xFFF5F5F5)); // near-white (theme textOnAccent light)
        if (isDown)
            g.setColour(juce::Colour(0xFFD8D8D8));
        else if (isOver)
            g.setColour(juce::Colour(0xFFFFFFFF));
        g.fillRoundedRectangle(bounds.reduced(1.0f), 5.0f);
    }
    juce::Colour boltCol = getToggleState()
        ? juce::Colour(0xFF0C0D10) // near-black on the light chip
        : Theme::textDim().withAlpha(0.55f); // quiet on dark
    if (!getToggleState()) {
        if (isDown)
            boltCol = boltCol.withMultipliedLightness(0.85f);
        else if (isOver)
            boltCol = boltCol.withMultipliedLightness(1.2f);
    }
    const auto area = bounds.reduced(3.0f);
    juce::Path b = bolt();
    b.applyTransform(fitTo(area));
    g.setColour(boltCol);
    g.fillPath(b);
}

} // namespace accent::gui
