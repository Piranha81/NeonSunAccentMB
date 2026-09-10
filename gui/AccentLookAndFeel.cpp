// AccentLookAndFeel.cpp — Lit Accent implementation B.4-B.7
#include "AccentLookAndFeel.h"

namespace accent::gui {

AccentLookAndFeel::AccentLookAndFeel() {
    setColour(juce::ResizableWindow::backgroundColourId, Theme::surface0());
    startTimerHz(60);
}
AccentLookAndFeel::~AccentLookAndFeel() { stopTimer(); }

juce::Font AccentLookAndFeel::getTextButtonFont(juce::TextButton& button, int) {
    // B.3 neutral grotesque sans, 550-650 weight, 0.42-0.46*H, 0-0.01em tracking
    if (button.getProperties().contains("labelFont")) // e.g. panel Reset button
        return juce::Font(juce::FontOptions(13.0f).withName("Inter"));
    return juce::Font(juce::FontOptions(Theme::kLabelSize).withName("Inter").withStyle("Medium"));
}
juce::Font AccentLookAndFeel::getPopupMenuFont() {
    return juce::Font(juce::FontOptions(21.0f).withName("Inter")); // was 13.0 -> 21.0 hard-coded
}

float AccentLookAndFeel::getAnimatedT(juce::Button* b, float target) const {
    targetT_[b] = target;
    auto it = animT_.find(b);
    float cur = (it == animT_.end() ? target : it->second);
    // snap if reduced-motion (no animation) — JUCE has no OS setting, use 0ms snap if desired
    // otherwise smooth via timerCallback lerp; paint just interpolates current snapshot
    return cur;
}

juce::Colour AccentLookAndFeel::getLitFill(juce::Button& b, bool isOn, bool isOver, bool isDown, float t) const {
    juce::ignoreUnused(b);
    // B.4: ON = accent, OFF = surface1, t interpolates, hover/pressed are lightness tweaks
    juce::Colour onFill = Theme::accent();
    if (isDown) onFill = Theme::accentPressed();
    else if (isOver) onFill = Theme::accentHover();
    juce::Colour offFill = Theme::surface1();
    if (isDown) offFill = offFill.withMultipliedLightness(1.03f);
    else if (isOver) offFill = offFill.withMultipliedLightness(1.015f);
    // t drives surface1->accent
    return offFill.interpolatedWith(onFill, t);
}
juce::Colour AccentLookAndFeel::getLitBorder(juce::Button& b, bool isOn, float t) const {
    juce::ignoreUnused(b);
    juce::Colour off = Theme::hairline();
    juce::Colour on  = Theme::accentEdge();
    return off.interpolatedWith(on, t);
}
juce::Colour AccentLookAndFeel::getLitText(juce::Button& b, bool isOn, bool isOver, float t) const {
    juce::ignoreUnused(b);
    juce::Colour off = Theme::textMuted();
    if (isOver && !isOn) off = off.withMultipliedLightness(1.09f);
    juce::Colour on = Theme::textOnAccent();
    return off.interpolatedWith(on, t);
}

void AccentLookAndFeel::drawButtonBackground(juce::Graphics& g, juce::Button& button,
                                             const juce::Colour&, bool isOver, bool isDown) {
    bool isOn = button.getToggleState();
    if (button.getProperties().contains("invertLit") && (bool)button.getProperties()["invertLit"])
        isOn = !isOn;
    const bool enabled = button.isEnabled();
    const bool isRound = button.getProperties().contains("isRound") && (bool)button.getProperties()["isRound"];
    const bool noBackground = button.getProperties().contains("noBackground") && (bool)button.getProperties()["noBackground"];
    const float target = isOn ? 1.0f : 0.0f;
    const float t = getAnimatedT(&button, target);
    const float alpha = enabled ? 1.0f : 0.40f;

    auto bounds = button.getLocalBounds().toFloat();
    const bool isPower = button.getProperties().contains("isPower") && (bool)button.getProperties()["isPower"];
    // Different approach: Power visual size is fixed kPowerVisual (48) independent of cell,
    // but cell itself will be larger (48 vs 36) so no clipping, visibly bigger.
    const float H = isRound
                    ? (isPower ? Theme::kPowerVisual : Theme::kButtonH)
                    : Theme::kButtonH;
    const float r = isRound ? H * 0.5f : Theme::kRadius;
    juce::Rectangle<float> inner;
    if (isRound) {
        juce::Point<float> centre = bounds.getCentre();
        if (noBackground) centre.y -= 6.0f;
        inner = juce::Rectangle<float>(H, H).withCentre(centre).reduced(0.5f);
    } else {
        inner = bounds.reduced(1.0f);
    }

    if (noBackground) {
        // Power: ON = accent (darkish yellow, same as crowns), OFF = light grey, no glow, starts ON
        // Settings: same ghost, no glow
        return;
    }

    // Fill
    juce::Colour fill = getLitFill(button, isOn, isOver, isDown, t).withMultipliedAlpha(alpha);
    g.setColour(fill);
    if (isRound) g.fillEllipse(inner);
    else g.fillRoundedRectangle(inner, r);

    // Border 1px
    juce::Colour border = getLitBorder(button, isOn, t).withMultipliedAlpha(alpha);
    g.setColour(border);
    if (isRound) g.drawEllipse(inner, 1.0f);
    else g.drawRoundedRectangle(inner.reduced(0.5f), r, 1.0f);

    // ON extras: glow + top hi highlight (sub-perceptual)
    if (t > 0.01f && enabled) {
        // glow
        float glowAlpha = 0.14f * t * alpha; // 10-18%
        if (isRound) {
            // for round, draw expanded ellipse glow
            juce::Colour glow = Theme::accentGlow().withAlpha(glowAlpha);
            g.setColour(glow);
            // approximate blur by 2 concentric expanded ellipses
            g.fillEllipse(inner.expanded(3.0f));
            g.setColour(Theme::accentGlow().withAlpha(glowAlpha * 0.6f));
            g.fillEllipse(inner.expanded(6.0f));
        } else {
            juce::Colour glow = Theme::accentGlow().withAlpha(glowAlpha);
            g.setColour(glow);
            g.fillRoundedRectangle(inner.expanded(4.0f), r + 4.0f);
        }
        // hi highlight 1px top inner
        if (t > 0.5f) {
            auto hi = inner.removeFromTop(1.0f).reduced(r * 0.3f, 0.0f);
            g.setColour(Theme::accentHi().withMultipliedAlpha(t * alpha));
            if (isRound) g.drawEllipse(inner, 1.0f);
            else g.fillRoundedRectangle(hi, 0.5f);
        }
    }

    // pressed scale 0.98 (handled via slight inset already; no geometry change per spec, just subtle)
    juce::ignoreUnused(H);
}

void AccentLookAndFeel::drawButtonText(juce::Graphics& g, juce::TextButton& button,
                                       bool isOver, bool isDown) {
    bool isOn = button.getToggleState();
    if (button.getProperties().contains("invertLit") && (bool)button.getProperties()["invertLit"])
        isOn = !isOn;
    const bool enabled = button.isEnabled();
    const bool isRound = button.getProperties().contains("isRound") && (bool)button.getProperties()["isRound"];
    const bool noBackground = button.getProperties().contains("noBackground") && (bool)button.getProperties()["noBackground"];
    const bool isPower = button.getProperties().contains("isPower") && (bool)button.getProperties()["isPower"];
    const bool isPowerNoBg = isPower && noBackground;
    const float t = getAnimatedT(&button, isOn ? 1.0f : 0.0f);
    juce::Colour col;
    if (isPowerNoBg) {
        // Power: ON = accent (darkish yellow, same as crowns), OFF = light grey, no glow, starts ON
        col = isOn ? Theme::accent() : Theme::textMuted();
        if (isOver && !isOn) col = col.withMultipliedLightness(1.09f);
        col = col.withMultipliedAlpha(enabled ? 1.0f : 0.40f);
    } else if (noBackground) {
        // Settings ghost: use bright text so it's visible on surface1 (not muted which was invisible)
        col = Theme::text().withMultipliedAlpha(enabled ? 0.95f : 0.40f);
        if (isOver) col = col.withMultipliedLightness(1.08f);
    } else {
        col = getLitText(button, isOn, isOver, t).withMultipliedAlpha(enabled ? 1.0f : 0.40f);
    }
    g.setColour(col);
    auto font = getTextButtonFont(button, button.getHeight());
    g.setFont(font);
    if (isRound) {
        if (noBackground) {
            // Power & Settings same 36px cell — 30.0 -> 48.0 hard-coded (60 pct increase)
            const float sz = 48.0f;
            g.setFont(juce::Font(juce::FontOptions(sz, juce::Font::bold).withName("Segoe UI Symbol")));
        } else {
            g.setFont(juce::FontOptions(26.0f, juce::Font::bold)); // was 16.0 -> 26.0 hard-coded
        }
    }
    float xOff = 0.0f, yOff = 0.0f; // per-button optical nudge, e.g. panel close "x"
    if (button.getProperties().contains("textXOffsetPx"))
        xOff = (float)button.getProperties()["textXOffsetPx"];
    if (button.getProperties().contains("textYOffsetPx"))
        yOff = (float)button.getProperties()["textYOffsetPx"];
    g.drawText(button.getButtonText(),
               button.getLocalBounds().toFloat().translated(xOff, yOff),
               juce::Justification::centred, false);
}

void AccentLookAndFeel::drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                                         bool isOver, bool isDown) {
    // Reuse same Lit logic for ToggleButton
    juce::TextButton proxy(button.getButtonText());
    proxy.setToggleState(button.getToggleState(), juce::dontSendNotification);
    proxy.setBounds(button.getLocalBounds());
    proxy.getProperties().set("isRound", button.getProperties()["isRound"]);
    proxy.setEnabled(button.isEnabled());
    drawButtonBackground(g, proxy, {}, isOver, isDown);
    drawButtonText(g, proxy, isOver, isDown);
}

void AccentLookAndFeel::drawCornerResizer(juce::Graphics& g, int w, int h, bool isMouseOver, bool isMouseDragging) {
    // Liked style — add another line (now 4) as requested, subtle dark handle
    auto bounds = juce::Rectangle<int>(w - 16, h - 16, 16, 16).toFloat();
    g.setColour(Theme::textMuted().withAlpha(isMouseOver ? 0.6f : 0.35f));
    for (int i = 0; i < 4; ++i) {
        float x1 = bounds.getRight() - 4.0f - i * 4.0f;
        float y1 = bounds.getBottom() - 4.0f;
        float x2 = bounds.getRight() - 4.0f;
        float y2 = bounds.getBottom() - 4.0f - i * 4.0f;
        g.drawLine(x1, y1, x2, y2, 1.0f);
    }
    juce::ignoreUnused(isMouseDragging);
}

void AccentLookAndFeel::drawResizableFrame(juce::Graphics& g, int w, int h, const juce::BorderSize<int>& border) {
    // Remove white horizontal bar at bottom — fill with dark surface0, 1px hairline
    juce::ignoreUnused(border);
    g.setColour(Theme::surface0());
    g.fillRect(0, 0, w, h);
    // Draw 1px top edge of frame as hairline to separate from content, not white
    g.setColour(Theme::hairline().withAlpha(0.5f));
    g.fillRect(0, h - 1, w, 1);
}

void AccentLookAndFeel::timerCallback() {
    bool needsRepaint = false;
    for (auto& kv : targetT_) {
        auto* b = kv.first;
        float target = kv.second;
        float cur = animT_[b];
        // 150ms ~ 9 frames at 60Hz, lerp 0.25 per tick gives ~120-180ms settle
        float next = cur + (target - cur) * 0.35f;
        if (std::abs(next - target) < 0.01f) next = target;
        if (next != cur) {
            animT_[b] = next;
            needsRepaint = true;
            if (b != nullptr && b->isVisible()) b->repaint();
        } else {
            animT_[b] = cur;
        }
    }
    // also clean up destroyed buttons (weak check via target existence)
    juce::ignoreUnused(needsRepaint);
}

} // namespace accent::gui
