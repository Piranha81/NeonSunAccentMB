// TransientBox.cpp
#include "TransientBox.h"
#include "AccentLookAndFeel.h"
#include "AccentEditor.h"
#include "HoverTooltip.h"
#include "../dsp/TransientShaper.h"
#include <cmath>

namespace accent::gui {

namespace {

// Per-kind envelope metrics (reference half-image shapes). Static geometry
// anchored to the neutral center; shared by the painted curve and the halo
// contour so the two can never drift apart. Segments are kept straight
// where the reference is straight (chord-aligned control points); curvature
// lives only in the peak rounding, the decay ease, and the sustain knee.
constexpr float kEnvH = 28.0f;

struct EnvelopeGeom {
    float left = 0.0f;
    float w = 0.0f;
    float right = 0.0f;
    float startY = 0.0f;   // attack rise origin (bottom-left)
    float peakX = 0.0f;
    float peakY = 0.0f;    // attack apex height (drawn exactly)
    float plateauY = 0.0f; // flat level shared by both boxes (center)
    float kneeX = 0.0f;    // sustain knee (flat-to-diagonal joint)
    float tailEndY = 0.0f; // sustain release end (bottom-right)
};

EnvelopeGeom envelopeGeom(float left, float w, float zeroY, float topLimit) {
    EnvelopeGeom e;
    e.left = left;
    e.w = w;
    e.right = left + w;
    e.startY = zeroY + kEnvH * 0.84f;
    e.peakX = left + w * 0.57f;
    e.peakY = juce::jmax(topLimit, zeroY - 34.2f);
    e.plateauY = zeroY;
    e.kneeX = left + w * 0.47f;
    e.tailEndY = zeroY + kEnvH * 0.84f;
    return e;
}

// Attack (left half-image): straight rise, softly rounded peak at the exact
// target height, straight fall, small blend into a short horizontal stub at
// plateau level — so it meets the sustain flat in the center.
void buildAttackContour(juce::Path& p, const EnvelopeGeom& e) {
    // Mirrored fall line: same angle as the rise (straight), reaching the
    // plateau level near the right edge.
    const float riseSlope = (e.startY - e.peakY) / (e.peakX - e.left);
    auto onFall = [&](float x) { return e.peakY + (x - e.peakX) * riseSlope; };
    // Unit directions of rise and fall (screen coords, y down).
    float rdx = e.peakX - e.left, rdy = e.peakY - e.startY;
    const float rl = std::sqrt(rdx * rdx + rdy * rdy);
    rdx /= rl; rdy /= rl;
    // Blend-start placed well left of the stub so the ~0.14w ease spreads
    // the ~21-degree turn gradually. A shorter ease bends immediately with
    // high initial curvature, which renders as a kink bump at B0 under the
    // 4.9px rounded stroke despite the C1 tangent match.
    const float b0x = e.right - e.w * 0.24f;
    float wdx = b0x - e.peakX, wdy = onFall(b0x) - e.peakY;
    const float wl = std::sqrt(wdx * wdx + wdy * wdy);
    wdx /= wl; wdy /= wl;
    // Rounded peak: quadratic around a lifted virtual corner; the lift
    // cancels the quadratic sagitta so the drawn apex keeps peakY exactly.
    constexpr float kPeakR = 9.0f;
    const float cx = e.peakX - 0.5f * kPeakR * (wdx - rdx);
    const float cy = e.peakY - 0.5f * kPeakR * (wdy - rdy);
    const float r0x = cx - kPeakR * rdx, r0y = cy - kPeakR * rdy;
    const float d0x = cx + kPeakR * wdx, d0y = cy + kPeakR * wdy;
    p.startNewSubPath(e.left, e.startY);
    // Straight rise to the rounding start (chord controls, no scoop).
    p.cubicTo(e.left + (r0x - e.left) / 3.0f,
              e.startY + (r0y - e.startY) / 3.0f,
              e.left + 2.0f * (r0x - e.left) / 3.0f,
              e.startY + 2.0f * (r0y - e.startY) / 3.0f,
              r0x, r0y);
    p.quadraticTo(cx, cy, d0x, d0y);
    // Straight fall to the blend start, leaving D0 exactly along the peak
    // exit tangent and arriving at B0 exactly along the same fall ray, so
    // the joint into the plateau blend stays C1 (no kink bump). Both
    // controls lie on the fall ray (wdx,wdy), never on the d0->b0 chord.
    const float b0y = onFall(b0x);
    const float fdx = b0x - d0x, fdy = b0y - d0y;
    const float fl = std::sqrt(fdx * fdx + fdy * fdy);
    const float c1x = d0x + wdx * fl / 3.0f, c1y = d0y + wdy * fl / 3.0f;
    p.cubicTo(c1x, c1y,
              b0x - wdx * fl / 3.0f, b0y - wdy * fl / 3.0f,
              b0x, b0y);
    // Small blend into the short horizontal stub at plateau level. C1 on
    // both ends: first control on the fall ray with a short (~1/3) lead-out
    // so the curve leaves the diagonal without bulging above the chord,
    // second control on the plateau level for a horizontal arrival.
    const float h0x = e.right - e.w * 0.10f;
    const float e1x = b0x + (h0x - b0x) / 3.0f;
    p.cubicTo(e1x, onFall(e1x), h0x - e.w * 0.03f, e.plateauY, h0x, e.plateauY);
    p.lineTo(e.right, e.plateauY);
}

// Sustain (right half-image): flat line, tight knee, straight diagonal to
// bottom-right (chord-aligned middle, no scoop).
void buildSustainContour(juce::Path& p, const EnvelopeGeom& e) {
    p.startNewSubPath(e.left, e.plateauY);
    p.lineTo(e.kneeX, e.plateauY);
    const float drop = e.tailEndY - e.plateauY;
    const float run = e.right - e.kneeX;
    p.cubicTo(e.kneeX + e.w * 0.05f, e.plateauY,
              e.right - e.w * 0.13f, e.tailEndY - e.w * 0.13f * (drop / run),
              e.right, e.tailEndY);
}

} // namespace

TransientBox::TransientBox(juce::AudioProcessorValueTreeState& apvts,
                           plugin::SharedState& shared,
                           Kind kind)
    : apvts_(apvts), shared_(shared), kind_(kind) {
    const juce::String id = kind == Kind::Attack ? "band_0_attack" : "band_0_sustain";
    paramId_ = id;
    param_ = apvts.getParameter(id);
    enabledParam_ = apvts.getParameter("band_0_enabled");
    setRepaintsOnMouseActivity(true);
    apvts_.addParameterListener(paramId_, this);

    startTimerHz(30); // glow-meter smoothing cadence only
}

TransientBox::~TransientBox() {
    stopTimer();
    apvts_.removeParameterListener(paramId_, this);
}

void TransientBox::updateMeterSmoothing() {
    // Source is exclusively the DSP-to-UI path (getProcDb); never the user
    // parameter, box size, drag distance, numeric field, or timer animation.
    const float target = getProcDb();
    constexpr float dtMs = 33.333f;
    const bool rising = std::fabs(target) > std::fabs(smoothedProcDb_);
    const float tauMs = rising ? 300.0f : 600.0f;
    const float coeff = 1.0f - std::exp(-dtMs / tauMs);
    smoothedProcDb_ += (target - smoothedProcDb_) * coeff;
    if (std::fabs(smoothedProcDb_ - target) < 0.01f)
        smoothedProcDb_ = target;
}

void TransientBox::setNeutralBounds(juce::Rectangle<int> r) {
    neutralBounds_ = r;
    hasNeutral_ = true;
    updateGeometry();
}

void TransientBox::parameterChanged(const juce::String& parameterID, float) {
    if (parameterID != paramId_)
        return;
    // Geometry must update immediately on param change, on message thread (no timers/smoothing).
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr
        && !juce::MessageManager::getInstance()->isThisTheMessageThread()) {
        juce::MessageManager::callAsync([this] { updateGeometry(); });
        return;
    }
    updateGeometry();
}

void TransientBox::updateGeometry() {
    if (!hasNeutral_)
        return;
    // Max expansion: 2/3 of center-to-edge, calculated in code, symmetrical for Attack/Sustain.
    int winH = 0;
    if (auto* editor = findParentComponentOfClass<AccentEditor>())
        winH = editor->getHeight();
    if (winH <= 0)
        winH = getParentHeight();
    if (winH <= 0)
        winH = neutralBounds_.getHeight() * 4;
    const int centerY = winH / 2;
    const int maxUp = (centerY * 2) / 3;
    const int maxDown = ((winH - centerY) * 2) / 3;

    const int baseX = neutralBounds_.getX();
    const int baseY = neutralBounds_.getY();
    const int baseW = neutralBounds_.getWidth();
    const int baseH = neutralBounds_.getHeight();

    const float db = getDb();
    int extraUp = 0, extraDown = 0;
    if (db > 0.05f) {
        const float norm = juce::jlimit(0.0f, 1.0f, db / dbRangeCeil());
        extraUp = (int)(norm * (float)maxUp);
    } else if (db < -0.05f) {
        const float norm = juce::jlimit(0.0f, 1.0f, (-db) / (-dbRangeFloor()));
        extraDown = (int)(norm * (float)maxDown);
    }
    // Positive expands only upper (bottom fixed), negative only lower (top fixed).
    // 0 dB restores neutral.
    const int newH = baseH + extraUp + extraDown;
    const int newY = baseY - extraUp;
    juce::Rectangle<int> newBounds(baseX, newY, baseW, newH);
    if (newBounds != getBounds())
        setBounds(newBounds);
}

float TransientBox::dbRangeFloor() const {
    return kind_ == Kind::Attack ? dsp::kAttackDbFloor : dsp::kSustainDbFloor;
}
float TransientBox::dbRangeCeil() const {
    return kind_ == Kind::Attack ? dsp::kAttackDbCeil : dsp::kSustainDbCeil;
}

float TransientBox::getDb() const {
    if (auto* v = apvts_.getRawParameterValue(kind_ == Kind::Attack ? "band_0_attack" : "band_0_sustain"))
        return v->load();
    return 0.0f;
}
void TransientBox::setDb(float db) {
    if (!param_) return;
    auto& r = param_->getNormalisableRange();
    db = juce::jlimit(r.start, r.end, db);
    param_->setValueNotifyingHost(r.convertTo0to1(db));
    // re-enable on drag
    if (enabledParam_) {
        enabledParam_->setValueNotifyingHost(1.0f);
    }
    updateGeometry();
}

juce::String TransientBox::getDisplayValue() const {
    if (!isEnabled())
        return "--";
    const float db = getDb();
    if (db > -0.05f && db < 0.05f) return "0.0 dB";
    if (db > 0.0f) return "+" + juce::String(db, 1) + " dB";
    return juce::String(db, 1) + " dB";
}

void TransientBox::setDisplayValue(float db) {
    setDb(db); // single source of truth: jlimit + APVTS + updateGeometry
    showHoverTip(); // refresh tooltip second line after typed commit
}
bool TransientBox::isEnabled() const {
    if (auto* v = apvts_.getRawParameterValue("band_0_enabled"))
        return v->load() >= 0.5f;
    return true;
}
float TransientBox::getMeter() const {
    float lin = kind_ == Kind::Attack ? shared_.attackMeter.load(std::memory_order_acquire)
                                      : shared_.sustainMeter.load(std::memory_order_acquire);
    if (!isEnabled()) return 1.0f;
    return lin;
}
float TransientBox::getProcDb() const {
    // Glow-meter source: actual DSP processing dB, 0 = none.
    // Box geometry uses getDb() (user param); never mixed.
    float db = kind_ == Kind::Attack ? shared_.attackProcDb.load(std::memory_order_acquire)
                                     : shared_.sustainProcDb.load(std::memory_order_acquire);
    if (!isEnabled()) return 0.0f;
    return db;
}

void TransientBox::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    const bool enabled = isEnabled();
    const float db = getDb();
    const float floor = dbRangeFloor();
    const float ceil  = dbRangeCeil();
    const float norm = (db - floor) / (ceil - floor); // 0..1
    juce::ignoreUnused(norm);
    juce::ignoreUnused(db);

    // background panel — keep base background, borders, existing opacity behavior
    const float corner = 6.0f;
    juce::Colour bg = hovering_ ? Theme::panelHover() : Theme::panel();
    bg = bg.withAlpha(enabled ? 0.78f : 0.45f);
    g.setColour(bg);
    g.fillRoundedRectangle(bounds, corner);

    // border
    g.setColour(juce::Colour(0xFF3A3A40));
    g.drawRoundedRectangle(bounds.reduced(0.5f), corner, 1.0f);

    const float zeroNorm = (0.0f - floor) / (ceil - floor);
    juce::ignoreUnused(zeroNorm);
    // Fixed curve baseline: anchored to neutral center so size/shape/position do not scale with expansion.
    // Uses neutral dimensions only; current bounds height is ignored for curve geometry.
    float curveBaseY;
    float curveW;
    if (hasNeutral_) {
        const int neutralCenterParentY = neutralBounds_.getCentreY();
        const int currentTopParentY = getBounds().getY();
        curveBaseY = (float)(neutralCenterParentY - currentTopParentY);
        curveW = (float)neutralBounds_.getWidth();
    } else {
        curveBaseY = bounds.getHeight() * 0.5f;
        curveW = bounds.getWidth();
    }
    float curveLeft = bounds.getX() + (bounds.getWidth() - curveW) * 0.5f;

    // Per-kind contour (reference half-image shape); color, stroke width,
    // and drag behavior unchanged.
    {
        const EnvelopeGeom eg = envelopeGeom(curveLeft, curveW, curveBaseY,
                                             bounds.getY() + 4.0f);
        juce::Path env;
        if (kind_ == Kind::Attack)
            buildAttackContour(env, eg);
        else
            buildSustainContour(env, eg);
        g.setColour(juce::Colour(0xFF35363B));
        g.strokePath(env, juce::PathStrokeType(4.9f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
    // One-sided directional halo — driven exclusively by smoothed DSP dB.
    // Strictly above the curve for gain increase, strictly below for reduction.
    // Applied along the ENTIRE curve length; never clipped by the center line
    // (only by the box bounds). No GlowEffect / symmetric radial blur.
    {
        const float meterDb = smoothedProcDb_;
        if (std::fabs(meterDb) >= 0.05f) {
            const float paramDb = getDb(); // scale only — never the drive
            if (std::fabs(paramDb) >= 0.05f) {
                const bool isIncrease = meterDb > 0.0f;
                // Reach normalized so proc == param drives the extreme point to
                // the inner box edge. Direction always follows procDb.
                const float norm = juce::jlimit(0.0f, 1.0f,
                                                std::fabs(meterDb) / std::fabs(paramDb));
                if (norm > 0.0f) {
                    // Same per-kind contour as the painted curve (never drifts).
                    const EnvelopeGeom eg = envelopeGeom(curveLeft, curveW, curveBaseY,
                                                         bounds.getY() + 4.0f);
                    juce::Path contour;
                    float extremeY = curveBaseY;
                    if (kind_ == Kind::Attack) {
                        buildAttackContour(contour, eg);
                        extremeY = isIncrease ? eg.peakY : eg.startY;
                    } else {
                        buildSustainContour(contour, eg);
                        extremeY = isIncrease ? eg.plateauY : eg.tailEndY;
                    }
                    const float innerTop = bounds.getY() + 1.0f;
                    const float innerBottom = bounds.getBottom() - 1.0f;
                    const float dist = isIncrease ? (extremeY - innerTop)
                                                  : (innerBottom - extremeY);
                    const float reach = juce::jmax(0.0f, dist + 8.0f) * norm;
                    if (reach > 0.5f) {
                        // Visible tapered trail: copies shifted ONLY in the
                        // processing direction, slightly thinner with distance
                        // and only slightly more transparent. Outer edge follows
                        // the contour; clipped only by the box bounds.
                        constexpr int steps = 16;
                        const float baseAlpha = 0.34f + 0.14f * norm;
                        for (int i = 1; i <= steps; ++i) {
                            const float t = (float)i / (float)steps;
                            const float offset = reach * t;
                            const float alpha = baseAlpha * (1.0f - 0.22f * t);
                            juce::Path shifted = contour;
                            shifted.applyTransform(juce::AffineTransform::translation(
                                0.0f, isIncrease ? -offset : offset));
                            g.setColour(juce::Colour(0xFFB4B6BE).withAlpha(
                                juce::jlimit(0.0f, 0.50f, alpha)));
                            g.strokePath(shifted, juce::PathStrokeType(
                                3.4f - 2.0f * t, juce::PathStrokeType::curved,
                                juce::PathStrokeType::rounded));
                        }
                    }
                }
            }
        }
    }
    // Dynamic processing readout: actual applied DSP gain (smoothed proc dB,
    // same source as the glow meter — never the user-set param). Anchored to
    // the neutral center, just below it and clear of both curves' strokes;
    // sustain sits slightly left where its curve is still flat. Drawn last so
    // it stays legible over the glow trail.
    if (readoutAlpha_ > 0.01f && std::fabs(shownProcDb_) >= 0.05f) {
        juce::String rt = (shownProcDb_ > 0.0f ? juce::String("+") : juce::String())
                        + juce::String(shownProcDb_, 1) + " dB";
        const float readoutCY = curveBaseY + 20.0f;
        constexpr float readoutW = 76.0f;
        const float readoutCX = curveLeft + curveW * 0.5f
                              + (kind_ == Kind::Sustain ? -18.0f : 0.0f);
        juce::Rectangle<float> rr(readoutCX - readoutW * 0.5f, readoutCY - 8.0f,
                                  readoutW, 16.0f);
        g.setFont(juce::FontOptions(15.0f));
        // Heavy black padding around every glyph so the value reads over
        // glow: solid 2px border plus a soft 3px halo ring.
        for (int ox = -3; ox <= 3; ++ox)
            for (int oy = -3; oy <= 3; ++oy) {
                if (ox == 0 && oy == 0) continue;
                const int m = juce::jmax(std::abs(ox), std::abs(oy));
                if (m == 3)
                    g.setColour(juce::Colours::black.withAlpha(0.30f * readoutAlpha_));
                else
                    g.setColour(juce::Colours::black.withAlpha(readoutAlpha_));
                g.drawText(rt, rr.translated((float)ox, (float)oy),
                           juce::Justification::centred, false);
            }
        g.setColour(Theme::textDim().withAlpha(readoutAlpha_));
        g.drawText(rt, rr, juce::Justification::centred, false);
    }
}

void TransientBox::resized() {}
void TransientBox::showHoverTip() {
    // Same shared tooltip, font, style, and hover behavior as all controls;
    // content only: name + current user-set value (signed dB, never DSP data).
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) {
            tip->showForLines(this,
                              kind_ == Kind::Attack ? "Attack" : "Sustain",
                              getDisplayValue());
        }
    }
}
void TransientBox::mouseEnter(const juce::MouseEvent&) {
    hovering_ = true; repaint();
    tooltipDelayActive_ = false;
    tooltipDelayMs_ = 0;
    tooltipShouldShow_ = true;
    showHoverTip();
}
void TransientBox::mouseExit(const juce::MouseEvent&) {
    hovering_ = false; repaint();
    scheduleTooltipHide();
}

void TransientBox::cancelTooltipHide() {
    tooltipDelayActive_ = false;
    tooltipDelayMs_ = 0;
    tooltipShouldShow_ = true;
}

void TransientBox::scheduleTooltipHide() {
    if (!hovering_) {
        tooltipDelayMs_ = 1000;
        tooltipDelayActive_ = true;
        tooltipShouldShow_ = false; // hidden after ~1 s unless tooltip hover cancels
    }
}

void TransientBox::mouseDown(const juce::MouseEvent& e) {
    dragging_ = true;
    // Capture in stable screen space so updateGeometry() resizing the box
    // does not shift the drag origin mid-drag.
    dragStartScreen_ = e.getScreenPosition();
    dbAtDragStart_ = getDb();
}

void TransientBox::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging_) return;
    // Always derive from original drag-start, never accumulate and never
    // depend on local TransientBox coordinates (which shift during resize).
    int dy = dragStartScreen_.y - e.getScreenPosition().y; // up = increase
    float span = dbRangeCeil() - dbRangeFloor();
    // 250 pixels covers full span
    float delta = (float)dy / 250.0f * span;
    setDb(dbAtDragStart_ + delta);
    if (hovering_) showHoverTip(); // keep second hover line current while dragging
}
void TransientBox::mouseUp(const juce::MouseEvent&) { dragging_ = false; repaint(); }

void TransientBox::mouseWheelMove(const juce::MouseEvent& e,
                                  const juce::MouseWheelDetails& wheel) {
    // Step 3E: minimal wheel editing — one shared span-fraction step via the
    // exact drag-commit path (setDb: clamp + setValueNotifyingHost, so the
    // host sees wheel edits exactly like drags). Wheel-up increases; the
    // isReversed term keeps physical-up = increase on all platforms (JUCE
    // Slider convention). No focus change, no other control affected.
    if (e.mods.isAnyMouseButtonDown() || wheel.deltaY == 0.0f
        || e.eventTime == lastWheelTime_)
        return;
    lastWheelTime_ = e.eventTime;
    const float dir = (wheel.deltaY * (wheel.isReversed ? -1.0f : 1.0f)) > 0.0f
                      ? 1.0f : -1.0f;
    const float span = dbRangeCeil() - dbRangeFloor();
    const float step = span * Theme::kWheelStepSpan
                     * (e.mods.isShiftDown() ? 0.1f : 1.0f);
    setDb(getDb() + dir * step);
    if (hovering_) showHoverTip(); // keep second hover line current
    repaint();
}

void TransientBox::mouseDoubleClick(const juce::MouseEvent&) {
    // Bug fix: double-click resets only this control to 0 dB, no bypass/disable of either
    if (param_) {
        auto& r = param_->getNormalisableRange();
        param_->setValueNotifyingHost(r.convertTo0to1(0.0f));
    }
    updateGeometry();
    if (hovering_) showHoverTip(); // reset second hover line to 0.0 dB
    repaint();
}

void TransientBox::timerCallback() {
    updateMeterSmoothing();
    // Readout peak-picks the same smoothed DSP proc dB as the glow meter:
    // extremes accumulate over each 1 s window, then publish once — max when
    // gaining, min when cutting — so the value steps calmly. A quiet window
    // falls through to the hold (~1 s) then fade (never a static 0.0 dB).
    intervalMaxDb_ = juce::jmax(intervalMaxDb_, smoothedProcDb_);
    intervalMinDb_ = juce::jmin(intervalMinDb_, smoothedProcDb_);
    if (--intervalTicks_ <= 0) {
        intervalTicks_ = kReadoutIntervalTicks;
        const float candidate = smoothedProcDb_ >= 0.0f ? intervalMaxDb_ : intervalMinDb_;
        intervalMaxDb_ = -1.0e9f;
        intervalMinDb_ = 1.0e9f;
        if (std::fabs(candidate) >= 0.05f) {
            shownProcDb_ = candidate;
            holdTicks_ = kReadoutHoldTicks;
            fadeTicks_ = kReadoutFadeTicks;
            readoutAlpha_ = 1.0f;
        }
    }
    if (readoutAlpha_ > 0.01f && std::fabs(shownProcDb_) >= 0.05f
        && std::fabs(smoothedProcDb_) >= 0.05f) {
        // Fresh activity inside the current window: keep the hold alive so a
        // lone quiet window can't start the fade mid-processing.
        holdTicks_ = kReadoutHoldTicks;
        fadeTicks_ = kReadoutFadeTicks;
        readoutAlpha_ = 1.0f;
    } else if (holdTicks_ > 0) {
        --holdTicks_;
    } else if (fadeTicks_ > 0) {
        --fadeTicks_;
        readoutAlpha_ = (float)fadeTicks_ / (float)kReadoutFadeTicks;
    } else {
        readoutAlpha_ = 0.0f;
    }
    repaint();
    // Keep tooltip visible briefly (~1 s) after mouseExit so user can
    // move onto the label and click the numeric value.
    if (tooltipDelayActive_) {
        tooltipDelayMs_ -= 30; // ~30 Hz tick decrement (ms countdown, not tick count)
        if (tooltipDelayMs_ <= 0) {
            // Never hide mid-edit: keep waiting while the tooltip value editor is open.
            bool editing = false;
            if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
                if (auto* tip = ed->getHoverTooltip())
                    editing = tip->isEditingValue();
            }
            if (editing) {
                tooltipDelayMs_ = 1000;
            } else {
                tooltipDelayActive_ = false;
                tooltipDelayMs_ = 0;
                tooltipShouldShow_ = false;
                if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
                    if (auto* tip = ed->getHoverTooltip()) tip->hideTip();
                }
            }
        }
    }
}

} // namespace accent::gui
