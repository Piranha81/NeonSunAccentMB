// CustomKnob.cpp — Meier Crossfeed rotary style, Lit Accent, top=zero/default
#include "CustomKnob.h"
#include "AccentLookAndFeel.h"
#include "AccentEditor.h"
#include "HoverTooltip.h"
#include <algorithm>

namespace accent::gui {

namespace {
juce::Path makeArc(float cx, float cy, float r, float start, float end) {
    juce::Path p;
    p.addCentredArc(cx, cy, r, r, 0.0f, juce::jmin(start, end), juce::jmax(start, end), true);
    return p;
}
}

CustomKnob::CustomKnob(juce::AudioProcessorValueTreeState& apvts,
                       const juce::String& paramId,
                       const juce::String& label,
                       const juce::String& suffix)
    : apvts_(apvts), paramId_(paramId), label_(label), suffix_(suffix) {
    param_ = apvts.getParameter(paramId);
    setRepaintsOnMouseActivity(true);
}

float CustomKnob::getValue() const {
    if (auto* p = apvts_.getRawParameterValue(paramId_))
        return p->load();
    return 0.0f;
}

void CustomKnob::setValue(float v) {
    if (!param_) return;
    auto& range = param_->getNormalisableRange();
    v = std::clamp(v, range.start, range.end);
    float norm = range.convertTo0to1(v);
    param_->setValueNotifyingHost(norm);
}

juce::String CustomKnob::getDisplayText() const {
    float v = getValue();
    if (paramId_ == "mix")
        return juce::String(juce::roundToInt(v * 100.0f)) + "%";
    return juce::String(v, 1) + suffix_;
}

void CustomKnob::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    const float diameter = Theme::kButtonH; // 36 — 20% bigger, same as Power/Settings
    // Center whole knob+numbers height-wise in controls box (value below, knob above, gap 4)
    const float valueH = 12.0f;
    const float gap = 4.0f;
    const float totalH = diameter + valueH + gap;
    float knobY = bounds.getCentreY() - totalH * 0.5f;
    juce::Rectangle<float> knobRect = juce::Rectangle<float>(diameter, diameter).withCentre({ bounds.getCentreX(), knobY + diameter * 0.5f });
    auto valueArea = juce::Rectangle<float>(bounds.getX(), knobY + diameter + gap, bounds.getWidth(), valueH);
    float radius = diameter * 0.5f;
    juce::Point<float> centre = knobRect.getCentre();

    // --- Meier-style rotary geometry — per spec, rotated 90° from previous ---
    // Mix: 360° crown starting at top (now 3 o'clock after 90° cw) when 100%
    // Output: centered on top (now 3 o'clock after 90°), 180° each side to bottom
    const float top = 0.0f; // was 1.5π (12 o'clock) — rotated 90° clockwise to 3 o'clock
    float startAngle = 0.0f, endAngle = 0.0f, valueAngle = top;
    if (paramId_ == "mix") {
        const float sweep = 2.0f * juce::MathConstants<float>::pi; // 360°
        float norm = param_ ? param_->getNormalisableRange().convertTo0to1(getValue()) : 0.0f;
        startAngle = top;
        endAngle = top + sweep; // full circle
        valueAngle = top + norm * sweep;
    } else if (paramId_ == "output") {
        // Bipolar 180° each side to bottom per spec: 0dB top, +12dB right-bottom, -24dB left-bottom
        const float sweepHalf = 1.0f * juce::MathConstants<float>::pi; // 180° each side to bottom (90°)
        startAngle = top - sweepHalf; // 90° bottom (via left)
        endAngle = top + sweepHalf;   // 450° bottom (via right) — both meet at bottom
        float v = getValue();
        if (v < 0.0f) {
            float normNeg = juce::jlimit(0.0f, 1.0f, (0.0f - v) / 24.0f);
            valueAngle = top - normNeg * sweepHalf;
        } else {
            float normPos = juce::jlimit(0.0f, 1.0f, v / 12.0f);
            valueAngle = top + normPos * sweepHalf;
        }
    } else {
        float norm = 0.5f, normDefault = 0.5f;
        if (param_) {
            auto& range = param_->getNormalisableRange();
            norm = range.convertTo0to1(getValue());
            float defVal = range.start;
            normDefault = range.convertTo0to1(defVal);
        }
        const float sweep = 1.5f * juce::MathConstants<float>::pi;
        startAngle = top - normDefault * sweep;
        endAngle = startAngle + sweep;
        valueAngle = startAngle + norm * sweep;
    }

    const float arcRadius = radius * 0.82f;
    const float trackW = juce::jmax(1.5f, diameter * 0.045f);
    const bool enabled = isEnabled();
    const float baseAlpha = enabled ? 1.0f : 0.40f;
    const auto accent = Theme::accent().withMultipliedAlpha(baseAlpha);
    const auto trackCol = Theme::surface1().withMultipliedAlpha(0.85f * baseAlpha);

    // Inactive track
    {
        auto inactive = makeArc(centre.x, centre.y, arcRadius, startAngle, endAngle);
        g.setColour(trackCol);
        g.strokePath(inactive, juce::PathStrokeType(trackW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    // Active arc with three-pass glow (Meier) — from top to value for Mix/Output
    {
        juce::Path active;
        if (paramId_ == "output") {
            // Bipolar: active from top to value (either direction)
            active = makeArc(centre.x, centre.y, arcRadius, juce::jmin(top, valueAngle), juce::jmax(top, valueAngle));
        } else if (paramId_ == "mix") {
            // Mix: active clockwise from top
            if (std::abs(valueAngle - top) < 0.01f) {
                // At 0% no arc, just dot at top
                active = juce::Path();
            } else {
                active = makeArc(centre.x, centre.y, arcRadius, top, valueAngle);
                // For full 360° at 100%, makeArc from top to top+360° will be full circle via jmin/jmax? Need to handle wrap
                if (std::abs(valueAngle - (top + 2.0f * juce::MathConstants<float>::pi)) < 0.01f) {
                    // Full circle — draw full ellipse
                    active.clear();
                    active.addEllipse(centre.x - arcRadius, centre.y - arcRadius, arcRadius * 2.0f, arcRadius * 2.0f);
                }
            }
        } else {
            auto activeTmp = makeArc(centre.x, centre.y, arcRadius, startAngle, valueAngle);
            active = activeTmp;
        }
        // Wide low-alpha glow
        g.setColour(accent.withAlpha(0.10f));
        g.strokePath(active, juce::PathStrokeType(trackW * 2.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        // Medium glow
        g.setColour(accent.withAlpha(0.28f));
        g.strokePath(active, juce::PathStrokeType(trackW * 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        // Core
        g.setColour(accent);
        g.strokePath(active, juce::PathStrokeType(trackW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        // Dot at value end
        const float dotR = trackW * 0.55f;
        const float dotX = centre.x + arcRadius * std::sin(valueAngle);
        const float dotY = centre.y - arcRadius * std::cos(valueAngle);
        g.setColour(accent);
        g.fillEllipse(dotX - dotR, dotY - dotR, dotR * 2.0f, dotR * 2.0f);
    }

    // Knob body with subtle depth gradient (Meier)
    const float bodyRadius = radius * 0.70f; // 1 - 0.30 inset
    auto bodyRect = juce::Rectangle<float>(centre.x - bodyRadius, centre.y - bodyRadius, bodyRadius * 2.0f, bodyRadius * 2.0f);
    const auto fg = Theme::surface1();
    juce::Point<float> hiPt(centre.x - bodyRadius * 0.45f, centre.y - bodyRadius * 0.45f);
    juce::ColourGradient bodyGrad(fg.withMultipliedLightness(1.20f), hiPt.getX(), hiPt.getY(),
                                  fg.withMultipliedLightness(0.70f), centre.x + bodyRadius * 0.55f, centre.y + bodyRadius * 0.55f, true);
    g.setGradientFill(bodyGrad);
    g.fillEllipse(bodyRect);
    g.setColour(juce::Colour(0xFF000000).withAlpha(0.55f * baseAlpha));
    g.drawEllipse(bodyRect, 1.0f);
    // Top highlight
    {
        const float hlR = bodyRadius * 0.55f;
        auto hlRect = juce::Rectangle<float>(centre.x - hlR, centre.y - bodyRadius * 0.78f, hlR * 2.0f, bodyRadius * 0.30f);
        g.setColour(juce::Colour(0xFFFFFFFF).withAlpha(0.05f * baseAlpha));
        g.fillEllipse(hlRect);
    }

    // Value text below knob
    g.setColour(Theme::text());
    g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
    g.drawText(getDisplayText(), valueArea, juce::Justification::centred);
}

void CustomKnob::paintOverChildren(juce::Graphics& g) {
    juce::ignoreUnused(g);
    // Hover label is handled by parent FooterBar for alignment; no per-knob label
}

void CustomKnob::resized() {}
void CustomKnob::mouseEnter(const juce::MouseEvent& e) {
    juce::Component::mouseEnter(e); repaint();
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) tip->showFor(this, label_);
    }
}
void CustomKnob::mouseExit(const juce::MouseEvent& e) {
    juce::Component::mouseExit(e); repaint();
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) tip->hideTip();
    }
}

void CustomKnob::mouseDown(const juce::MouseEvent& e) {
    dragging_ = true;
    dragStart_ = e.getPosition();
    valueAtDragStart_ = getValue();
}
void CustomKnob::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging_ || !param_) return;
    const int dy = dragStart_.y - e.getPosition().y;
    const int dx = e.getPosition().x - dragStart_.x;
    float delta = (float)dy * 0.01f + (float)dx * 0.002f;
    auto& range = param_->getNormalisableRange();
    float span = range.end - range.start;
    float newVal = valueAtDragStart_ + delta * span;
    newVal = std::clamp(newVal, range.start, range.end);
    setValue(newVal);
    repaint();
}
void CustomKnob::mouseUp(const juce::MouseEvent&) { dragging_ = false; repaint(); }
void CustomKnob::mouseWheelMove(const juce::MouseEvent& e,
                                const juce::MouseWheelDetails& wheel) {
    // Step 3E: minimal wheel editing — one shared span-fraction step via the
    // exact drag-commit path (setValue: clamp + setValueNotifyingHost, so the
    // host sees wheel edits exactly like drags). Wheel-up increases; the
    // isReversed term keeps physical-up = increase on all platforms (JUCE
    // Slider convention). No focus change, no other control affected.
    if (!param_ || e.mods.isAnyMouseButtonDown() || wheel.deltaY == 0.0f
        || e.eventTime == lastWheelTime_)
        return;
    lastWheelTime_ = e.eventTime;
    const float dir = (wheel.deltaY * (wheel.isReversed ? -1.0f : 1.0f)) > 0.0f
                      ? 1.0f : -1.0f;
    auto& range = param_->getNormalisableRange();
    const float step = (range.end - range.start) * Theme::kWheelStepSpan
                     * (e.mods.isShiftDown() ? 0.1f : 1.0f);
    setValue(getValue() + dir * step);
    repaint();
}
void CustomKnob::mouseDoubleClick(const juce::MouseEvent&) {
    if (!param_) return;
    if (paramId_ == "mix") setValue(1.0f);
    else if (paramId_ == "output") setValue(0.0f);
    repaint();
}

} // namespace accent::gui
