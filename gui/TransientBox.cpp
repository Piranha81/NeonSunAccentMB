// TransientBox.cpp — fixed-band drag lane (4M2: no rebind machinery).
#include "TransientBox.h"
#include "AccentLookAndFeel.h"
#include "AccentEditor.h"
#include "BandAccentPalette.h"
#include "HoverTooltip.h"
#include "../dsp/TransientShaper.h"
#include "../dsp/SpectrumMath.h"
#include "../plugin/AudioParameters.h"
#include "../plugin/CrossoverParams.h"
#include <cmath>

namespace accent::gui {

namespace {

// Per-kind envelope metrics (reference half-image shapes). Static geometry
// anchored to the neutral center; shared by the painted curve and the halo
// contour so the two can never drift apart. Segments are kept straight
// where the reference is straight (chord-aligned control points); curvature
// lives only in the peak rounding, the decay ease, and the sustain knee.
constexpr float kEnvH = 25.2f; // 4M4: 28.0->25.2 (direct -10%)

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
    e.peakY = juce::jmax(topLimit, zeroY - 30.8f); // 4M4: 34.2->30.8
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
                           Kind kind,
                           int band)
    : apvts_(apvts), shared_(shared), kind_(kind),
      bandIndex_(juce::jlimit(0, 5, band)) {
    // Step 4M2: fixed-band lane. The kind param + enabled flag bind once
    // here and never move (the strip owns the S/M/A toggles now — no
    // ButtonAttachments in the lane at all, so the 4J teardown race class
    // cannot occur). Writes nothing, opens no gestures.
    paramId_ = (kind_ == Kind::Attack) ? params::ids::bandAttack(bandIndex_)
                                       : params::ids::bandSustain(bandIndex_);
    param_ = apvts_.getParameter(paramId_);
    enabledParam_ = apvts_.getParameter(params::ids::bandEnabled(bandIndex_));
    apvts_.addParameterListener(paramId_, this);
    setRepaintsOnMouseActivity(true);

    startTimerHz(30); // glow-meter smoothing cadence only
}

TransientBox::~TransientBox() {
    stopTimer();
    apvts_.removeParameterListener(paramId_, this);
}

void TransientBox::cancelDrag() {
    // Owner-side drag abort (topology rebuild destroys the lane): close an
    // open knob gesture here so the host never sees a begin without its
    // end. The lane forgets the drag; a later mouseUp is a harmless no-op.
    if (dragging_) {
        if (param_ != nullptr)
            param_->endChangeGesture();
        dragging_ = false;
    }
}

juce::Colour TransientBox::accent() const {
    return bandAccent(bandIndex_);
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

float TransientBox::bandGrDb() const {
    // Step 4N19: each lane shows ONLY its own module's magnitude. The DSP
    // bandGainDb is the full band's applied-gain magnitude; without
    // per-module decomposition in multiband mode we approximate by
    // measuring whether THIS module shapes (param non-neutral) and scaling
    // the full magnitude by the module's share. 0 dB (neutral) -> 0
    // readout; disabled -> 0.
    if (!isEnabled())
        return 0.0f;
    if (bandIndex_ < 0 || bandIndex_ >= dsp::kMaxBands)
        return 0.0f;
    // Step 4N21: zero-Node mode (no active crossovers) is the legacy
    // single-band path — the shaper leaves bandGainDb at the '{}' identity
    // (0 dB) there, so the readout would never engage. The exact
    // lane-local applied value already published for the glow meter
    // (attackProcDb/sustainProcDb — the source the graphical metering
    // reads) IS per-module and signed in that mode; use it. Multiband keeps
    // the share path below (procDb fields are dominant-band there, not
    // band-local) — its source publishes magnitude (>= 0), so the signed
    // display naturally reads "+" there (4N22 Change A: the sign follows
    // the effective value; per-band signed meters would need new DSP
    // state, out of scope).
    if (params::enabledXoverCount(apvts_) == 0) {
        // Neutral lane stays its neutral display (4N19 contract; the DSP
        // publishes 0 procDb for neutral params, so this only pins it).
        if (std::fabs(getDb()) < 0.05f)
            return 0.0f;
        return kind_ == Kind::Attack
                   ? shared_.attackProcDb.load(std::memory_order_acquire)
                   : shared_.sustainProcDb.load(std::memory_order_acquire);
    }
    const float raw = shared_.bandGainDb[(std::size_t)bandIndex_].load(std::memory_order_acquire);
    const float db = getDb();
    const float absParam = std::fabs(db);
    // Per-module share of total shaping magnitude (approximate, no new
    // DSP state). Neutral param => zero contribution; fully shaped => full.
    const float share = (absParam < 0.05f) ? 0.0f
                                         : juce::jlimit(0.0f, 1.0f,
                                                        absParam / 24.0f);
    return raw * share;
}

void TransientBox::updateBandSmoothing() {
    // Same taus/shape as the glow smoother: calm stepping, never geometry.
    // 4N22 (signed effective value): the rise/fall decision reads the
    // MAGNITUDE trajectory — a 0 -> -10 dB collapse is a rise of the
    // applied-gain amount (fast 300 ms tau), while a collapse back toward
    // zero decays slowly (600 ms). Magnitude targets (multiband share
    // path) are byte-identical to the pre-4N22 behaviour.
    const float target = bandGrDb();
    constexpr float dtMs = 33.333f;
    const bool rising = std::fabs(target) > std::fabs(bandSmDb_);
    const float tauMs = rising ? 300.0f : 600.0f;
    const float coeff = 1.0f - std::exp(-dtMs / tauMs);
    bandSmDb_ += (target - bandSmDb_) * coeff;
    if (std::fabs(bandSmDb_ - target) < 0.01f)
        bandSmDb_ = target;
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
    const juce::String id = (kind_ == Kind::Attack)
        ? params::ids::bandAttack(bandIndex_)
        : params::ids::bandSustain(bandIndex_);
    if (auto* v = apvts_.getRawParameterValue(id))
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
    // Step 4J (4F pending): delegate to the APVTS text function (percent
    // world, e.g. "+22 %") instead of local dB formatting.
    if (!isEnabled() || param_ == nullptr)
        return "--";
    return param_->getText(param_->getValue(), 32);
}

void TransientBox::setDisplayText(const juce::String& text) {
    // Typed commit parses through the same APVTS text function (percent
    // -> units); single source of truth downstream (setDb). 4N22 accepted
    // forms: "50 %", "+50 %", "50%", "-37%" — sign and spacing optional,
    // parsed by the bound percentValue; out-of-range entries clamp via the
    // jlimit below (no new clamp). Bare dB input was never supported
    // (4F percent only), so nothing is dropped.
    if (param_ == nullptr)
        return;
    const float norm = param_->getValueForText(text); // normalised (JUCE 8)
    const auto& r = param_->getNormalisableRange();
    setDb(r.convertFrom0to1(juce::jlimit(0.0f, 1.0f, norm)));
    showHoverTip(); // refresh tooltip second line after typed commit
}
bool TransientBox::isEnabled() const {
    if (auto* v = apvts_.getRawParameterValue(params::ids::bandEnabled(bandIndex_)))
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

bool TransientBox::bandHaloVisible() const noexcept {
    // Exact predicate the paint block gates the directional halo with:
    // smoothed DSP activity + enabled + non-neutral lane parameter.
    if (std::fabs(smoothedProcDb_) < 0.05f)
        return false;
    if (!isEnabled())
        return false;
    return std::fabs(getDb()) >= 0.05f;
}

bool TransientBox::bandHaloIncrease() const noexcept {
    // Step 4N23 (rendering only): the halo direction source.
    // Single-band (zero-node) mode: the smoothed value is the exact
    // per-module signed applied amount — its sign is authoritative and the
    // numeric readout is signed the same way.
    // Multiband mode: the SharedState procDb fields publish the dominant
    // band's terms picked by score across ALL sounding bands (dsp/
    // TransientShaper.cpp starting at ~700) — not band-local — so their sign
    // can carry another band's or module's polarity (the user report:
    // Attack +3 %, Sustain -100 %, 2 bands: the ATTACK halo pulled down by
    // the score-picked negative term while the lane's numeric readout — the
    // 4N19 share path — was correctly positive). The renderer must not
    // borrow that polarity: this lane's own signed intent is its user
    // parameter, so the direction follows getDb(); magnitude and reach
    // still come from the smoothed DSP value. 4N19 neutrality is untouched:
    // a neutral lane fails the shared gates in bandHaloVisible().
    if (params::enabledXoverCount(apvts_) == 0)
        return smoothedProcDb_ > 0.0f;
    return getDb() >= 0.0f;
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
                                             bounds.getY() + 3.6f); // 4M4: 4.0->3.6
        juce::Path env;
        if (kind_ == Kind::Attack)
            buildAttackContour(env, eg);
        else
            buildSustainContour(env, eg);
        g.setColour(accent()); // the lane's control indicator (was neutral grey)
        // Step 4M3: stroke scales with lane width (6-band lanes are ~30 px;
        // full-size lanes keep the 4.9 px reference stroke).
        g.strokePath(env, juce::PathStrokeType(juce::jlimit(2.0f, 4.9f, curveW * 0.045f),
                                              juce::PathStrokeType::curved,
                                              juce::PathStrokeType::rounded));
    }
    // One-sided directional halo — driven exclusively by smoothed DSP dB.
    // Strictly above the curve for gain increase, strictly below for reduction.
    // Applied along the ENTIRE curve length; never clipped by the center line
    // (only by the box bounds). No GlowEffect / symmetric radial blur.
    // Step 4N23: visibility predicate and DIRECTION live in bandHaloVisible()
    // / bandHaloIncrease() (shared with the test seams); magnitude and reach
    // still come from the smoothed DSP value, exactly as before.
    {
        const float meterDb = smoothedProcDb_;
        if (bandHaloVisible()) {
            const float paramDb = getDb(); // scale only — never the drive
            const bool isIncrease = bandHaloIncrease();
            // Reach normalized so proc == param drives the extreme point to
            // the inner box edge. Magnitude still follows the smoothed DSP
            // value; 4N23 fixes only the direction source.
            const float norm = juce::jlimit(0.0f, 1.0f,
                                            std::fabs(meterDb) / std::fabs(paramDb));
            if (norm > 0.0f) {
                // Same per-kind contour as the painted curve (never drifts).
                const EnvelopeGeom eg = envelopeGeom(curveLeft, curveW, curveBaseY,
                                                     bounds.getY() + 3.6f); // 4M4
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
                        g.setColour(accent().withAlpha(
                            juce::jlimit(0.0f, 0.50f, alpha)));
                        g.strokePath(shifted, juce::PathStrokeType(
                            3.4f - 2.0f * t, juce::PathStrokeType::curved,
                            juce::PathStrokeType::rounded));
                    }
                }
            }
        }
    }
    // Dynamic processing readout: measured applied gain of the active band
    // (SharedState peak, NOT the user param, NOT the global meter). 4N22
    // Change A: explicit sign from the effective value ("+6.0 dB" /
    // "-6.0 dB"); magnitude > 0 by the gate below, so zero never paints.
    // The halo above keeps the global signed path. Anchored to the neutral
    // center, just below it and clear of both curves' strokes; sustain sits
    // slightly left where its curve is still flat. Drawn last so it stays
    // legible over the glow trail.
    if (bandReadoutAlpha_ > 0.01f && bandShownDb_ >= 0.05f) {
        const juce::String sign(bandShownSign_ < 0.0f ? "-" : "+");
        juce::String rt = sign + juce::String(bandShownDb_, 1) + " dB";
        const float readoutCY = curveBaseY + 18.0f; // 4M4: 20.0->18.0
        // Step 4M3: readout scales with lane width (narrow 6-band lanes get
        // a smaller face; values are unaffected — tests assert the number).
        const float readoutW = juce::jmin(76.0f, (float)getWidth() * 0.92f);
        const float readoutCX = curveLeft + curveW * 0.5f
                               + (kind_ == Kind::Sustain ? -18.0f : 0.0f);
        juce::Rectangle<float> rr(readoutCX - readoutW * 0.5f, readoutCY - 7.0f,
                                  readoutW, 14.0f); // 4M4: 8.0/16.0->7.0/14.0
        g.setFont(juce::FontOptions(getWidth() >= 100 ? 15.0f : 11.0f));
        // Heavy black padding around every glyph so the value reads over
        // glow: solid 2px border plus a soft 3px halo ring.
        for (int ox = -3; ox <= 3; ++ox)
            for (int oy = -3; oy <= 3; ++oy) {
                if (ox == 0 && oy == 0) continue;
                const int m = juce::jmax(std::abs(ox), std::abs(oy));
                if (m == 3)
                    g.setColour(juce::Colours::black.withAlpha(0.30f * bandReadoutAlpha_));
                else
                    g.setColour(juce::Colours::black.withAlpha(bandReadoutAlpha_));
                g.drawText(rt, rr.translated((float)ox, (float)oy),
                           juce::Justification::centred, false);
            }
        // GR readout in the band accent (meter shading); the strip owns
        // identity now — no per-lane header (mockup reference).
        g.setColour(accent().withAlpha(bandReadoutAlpha_));
        g.drawText(rt, rr, juce::Justification::centred, false);
    }
}

void TransientBox::showHoverTip() {
    // Same shared tooltip, font, style, and hover behavior as all controls;
    // content only: name + current user-set value (APVTS text, never DSP data).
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
    beginDrag(e.getScreenPosition());
}

void TransientBox::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging_) return;
    updateDrag(e.getScreenPosition());
}

void TransientBox::mouseUp(const juce::MouseEvent&) {
    // Balances the mouseDown begin (a no-op after cancelDrag, which
    // already closed the gesture and cleared the flag).
    finishDrag();
}

// Step 4N20 external routing: identical path, screen-space coordinates
// supplied by the background (SpectrumAnalyzer) — one implementation, no
// parallel state between in-lane and background-initiated drags.
void TransientBox::beginExternalDrag(const juce::Point<int>& screenPos) {
    beginDrag(screenPos);
}

void TransientBox::updateExternalDrag(const juce::Point<int>& screenPos) {
    updateDrag(screenPos);
}

void TransientBox::endExternalDrag() {
    finishDrag();
}

void TransientBox::beginDrag(const juce::Point<int>& screenPos) {
    dragging_ = true;
    // One APVTS gesture per knob drag (host undo = one entry). Closed on
    // mouseUp, or on cancelDrag when the owner rebuilds mid-drag (the
    // param is fixed — no reopen dance anymore).
    if (param_ != nullptr)
        param_->beginChangeGesture();
    // Capture in stable screen space so updateGeometry() resizing the box
    // does not shift the drag origin mid-drag.
    dragStartScreen_ = screenPos;
    dbAtDragStart_ = getDb();
}

void TransientBox::updateDrag(const juce::Point<int>& screenPos) {
    // Always derive from original drag-start, never accumulate and never
    // depend on local TransientBox coordinates (which shift during resize).
    int dy = dragStartScreen_.y - screenPos.y; // up = increase
    float span = dbRangeCeil() - dbRangeFloor();
    // 250 pixels covers full span
    float delta = (float)dy / 250.0f * span;
    setDb(dbAtDragStart_ + delta);
    if (hovering_) showHoverTip(); // keep second hover line current while dragging
}

void TransientBox::finishDrag() {
    if (dragging_ && param_ != nullptr)
        param_->endChangeGesture();
    dragging_ = false;
    repaint();
}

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
    updateMeterSmoothing(); // halo source (global signed path, untouched)
    // Band GR readout: same peak-pick/hold/fade shape as before, fed by
    // the lane's fixed-band magnitude (unsigned by construction). A quiet
    // window falls through to the hold (~1 s) then fade (never static).
    updateBandSmoothing();
    // Peak-pick the magnitude (4N22: the effective value is signed in the
    // legacy path, so the window max must compare |x|); the sign is taken
    // from the live effective value when the interval commits.
    bandIntervalMax_ = juce::jmax(bandIntervalMax_, std::fabs(bandSmDb_));
    if (--intervalTicks_ <= 0) {
        intervalTicks_ = kReadoutIntervalTicks;
        const float candidate = bandIntervalMax_;
        bandIntervalMax_ = -1.0e9f;
        if (candidate >= 0.05f) {
            bandShownDb_ = candidate;
            bandShownSign_ = bandSmDb_ < 0.0f ? -1.0f : 1.0f;
            bandHoldTicks_ = kReadoutHoldTicks;
            bandFadeTicks_ = kReadoutFadeTicks;
            bandReadoutAlpha_ = 1.0f;
        }
    }
    if (bandReadoutAlpha_ > 0.01f && bandShownDb_ >= 0.05f
        && bandSmDb_ >= 0.05f) {
        // Fresh activity inside the current window: keep the hold alive so a
        // lone quiet window can't start the fade mid-processing.
        bandHoldTicks_ = kReadoutHoldTicks;
        bandFadeTicks_ = kReadoutFadeTicks;
        bandReadoutAlpha_ = 1.0f;
    } else if (bandHoldTicks_ > 0) {
        --bandHoldTicks_;
    } else if (bandFadeTicks_ > 0) {
        --bandFadeTicks_;
        bandReadoutAlpha_ = (float)bandFadeTicks_ / (float)kReadoutFadeTicks;
    } else {
        bandReadoutAlpha_ = 0.0f;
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
