// IconButtons.cpp — drawn speaker + bolt (Steps 4M3/4N8).
//
// Simplified clean paths (documented): the speaker is a cabinet rect +
// cone triangle, identical for Normal and Solo (4N8: only the colour
// changes); Mute adds a full-box X strike-through. The bolt is a filled
// hexagon-ish polygon. No image assets. Everything is built in a 24x24
// space and scaled to the button bounds, so strokes stay proportional
// at 6-band strip sizes.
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

// Power mark (Steps 4N9/4N12, canonical geometry, documented): open ring
// (14 px box, top gap half-angle 0.55 rad — U+23FB style, never a full
// circle) + vertical stub centred on the gap, starting above the ring
// (y 2.5) and running 1.5 px past the centre so the slash crosses its
// shaft — the 4N9 stub ended exactly ON the slash (12,12), merging the
// two strokes into one blob. One diagonal slash at 45°, symmetric about
// the centre (12,12), passing through ring and stub alike. Same artwork
// in both states; state shows only in brightness/inversion. Stroke
// 2.0*s like the speaker — one family.
juce::Path powerMark() {
    juce::Path p;
    constexpr float pi = 3.14159265358979323846f;
    // NOTE: JUCE arc angles start at 12 o'clock (not 3 o'clock) — the 4N9
    // code used a -pi/2 origin, which parked the gap at 9 o'clock and left
    // the stub striking solid ring. No pi/2 term: gap centred at the top.
    p.addArc(5.0f, 6.0f, 14.0f, 14.0f, 0.55f, -0.55f + 2.0f * pi,
             true); // ring, gap at top
    p.startNewSubPath(12.0f, 2.5f);
    p.lineTo(12.0f, 14.5f); // stub: above ring, past centre (was 12.0)
    p.startNewSubPath(6.0f, 18.0f);
    p.lineTo(18.0f, 6.0f); // slash: 45°, centred (was 5.5/18.5-18.5/5.5)
    return p;
}

// Lightning bolt, filled polygon (simplified: single hexagon-ish shape,
// no inner shading facet). Step 4N12: spans y 0.5-23.5 = 23.0 px tall
// (literal; was 2.5-21.5 = 19.0, nominal 20) — same 6-vertex character,
// same scale path (area + fitTo untouched), so the screen glyph grows
// with the artwork. Fits the 30x26 button with ~3.4 px clearance.
juce::Path bolt() {
    juce::Path p;
    p.startNewSubPath(13.5f, 0.5f);
    p.lineTo(7.0f, 13.5f);
    p.lineTo(11.0f, 13.5f);
    p.lineTo(10.0f, 23.5f);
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
    // Step 4N8 visual contract: Normal and Solo use EXACTLY the same base
    // path, transform, strokes, and position — only the colour differs
    // (neutral vs reserved red). Mute draws that same base in red plus
    // the diagonal strike-through. Toggle state is meaningless for a
    // tri-state (cycles via onClick); paint reads state_ only.
    juce::Colour col = Theme::textDim();
    if (state_ != State::Off)
        col = kListenRed;
    if (isDown)
        col = col.withMultipliedLightness(0.85f);
    else if (isOver)
        col = col.withMultipliedLightness(1.15f);
    // Step 4N12: glyph shifted right by the 1.0 px literal — the speaker
    // silhouette (cabinet + cone, x 4-15 of 24) sits left of the shared
    // optical axis; buttons and bounds stay put. State-independent, so
    // the 4N8 Off==Solo identity still holds exactly.
    const auto area =
        getLocalBounds().toFloat().reduced(2.0f).translated(1.0f, 0.0f);
    const float s = fitScale(area);
    const auto t = fitTo(area);
    g.setColour(col);
    juce::Path base = speakerBase();
    base.applyTransform(t);
    g.strokePath(base, juce::PathStrokeType(2.0f * s, juce::PathStrokeType::curved,
                                            juce::PathStrokeType::rounded));
    if (state_ == State::Mute) {
        juce::Path mark = muteCross();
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

BypassButton::BypassButton() : juce::Button("Bypass") {
    setClickingTogglesState(true); // toggle + onClick fire per click (4J pattern)
    setWantsKeyboardFocus(false);  // never steal DAW keys
}

void BypassButton::setBypassed(bool b) {
    if (b == bypassed_)
        return;
    bypassed_ = b;
    repaint();
}

void BypassButton::paintButton(juce::Graphics& g, bool isOver, bool isDown) {
    // Inactive: dim icon on dark. Active (bypassed): inverted neutral chip
    // + dark icon (bolt-ON convention) — never red, never band-tinted.
    const auto bounds = getLocalBounds().toFloat();
    if (bypassed_) {
        g.setColour(juce::Colour(0xFFF5F5F5)); // near-white chip
        if (isDown)
            g.setColour(juce::Colour(0xFFD8D8D8));
        else if (isOver)
            g.setColour(juce::Colour(0xFFFFFFFF));
        g.fillRoundedRectangle(bounds.reduced(1.0f), 5.0f);
    }
    juce::Colour glyph = bypassed_ ? juce::Colour(0xFF0C0D10) // dark on chip
                                   : Theme::textDim().withAlpha(0.55f);
    if (!bypassed_) {
        if (isDown)
            glyph = glyph.withMultipliedLightness(0.85f);
        else if (isOver)
            glyph = glyph.withMultipliedLightness(1.2f);
    }
    const auto area = bounds.reduced(2.0f);
    juce::Path mark = powerMark();
    mark.applyTransform(fitTo(area));
    g.setColour(glyph);
    g.strokePath(mark, juce::PathStrokeType(2.0f * fitScale(area),
                                            juce::PathStrokeType::curved,
                                            juce::PathStrokeType::rounded));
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
