// BandStrip.cpp — per-band card: two fixed lanes + icon column + accent hairline.
#include "BandStrip.h"
#include "../plugin/AudioParameters.h"

namespace accent::gui {

BandStrip::BandStrip(juce::AudioProcessorValueTreeState& apvts,
                     plugin::SharedState& shared,
                     int band)
    : apvts_(apvts),
      band_(juce::jlimit(0, 5, band)),
      attackBox_(apvts, shared, TransientBox::Kind::Attack, band_),
      sustainBox_(apvts, shared, TransientBox::Kind::Sustain, band_) {
    // Bypass: inverted UI mapping (Bypass ON = Enabled OFF); the listener
    // below mirrors external edits back into the icon — visuals only,
    // never writes. No attachment can express inverted polarity.
    bypassButton_.onClick = [this] { clickBypass(); };
    addAndMakeVisible(bypassButton_);

    // Speaker tri-state: clicks cycle the two params (no attachment can
    // express one-button-two-params; the listener below mirrors external
    // edits back into the icon — visuals only, never writes).
    listenButton_.onClick = [this] { clickListen(); };
    addAndMakeVisible(listenButton_);

    // Lightning: standard toggle + static ButtonAttachment (built once,
    // never recreated — 4M2 discipline unchanged).
    aggrButton_.setTooltip(juce::String(
        juce::CharPointer_UTF8("Aggressive: off"))); // 4N14: name + state only
    addAndMakeVisible(aggrButton_);

    aggrAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        apvts_, params::ids::bandRelax(band_), aggrButton_);

    addAndMakeVisible(attackBox_);
    addAndMakeVisible(sustainBox_);
    // Step 4N10 clip chain: lanes expand beyond the strip card via
    // updateGeometry (value-driven), and the halo trail overshoots the
    // lane top by up to ~7 px by design. JUCE clips every child to each
    // ancestor's bounds (verified in paintComponentAndChildren), so the
    // expanded lanes + halo tips were cut at the strip (4M2 regression —
    // pre-4M boxes were direct fullscreen children). Opting strip AND
    // lanes out of ancestor clipping restores the full rendering extent;
    // lane bounds stay the single geometry source (frames, hits, neutral
    // restore all read them — nothing recalibrated). Hit-testing is
    // bounds-based and untouched: overflow paint is visual-only and can
    // never steal events (expansion is vertical-only; neighbours sit
    // side by side). Overdraw cost is bounded tiny overflow, same as
    // pre-4M fullscreen boxes.
    setPaintingIsUnclipped(true);
    attackBox_.setPaintingIsUnclipped(true);
    sustainBox_.setPaintingIsUnclipped(true);
    attackBox_.addComponentListener(this);
    sustainBox_.addComponentListener(this);

    apvts_.addParameterListener(params::ids::bandEnabled(band_), this);
    apvts_.addParameterListener(params::ids::bandSolo(band_), this);
    apvts_.addParameterListener(params::ids::bandMute(band_), this);
    apvts_.addParameterListener(params::ids::bandRelax(band_), this);
    refreshIconVisuals();
}

BandStrip::~BandStrip() {
    attackBox_.removeComponentListener(this);
    sustainBox_.removeComponentListener(this);
    apvts_.removeParameterListener(params::ids::bandEnabled(band_), this);
    apvts_.removeParameterListener(params::ids::bandSolo(band_), this);
    apvts_.removeParameterListener(params::ids::bandMute(band_), this);
    apvts_.removeParameterListener(params::ids::bandRelax(band_), this);
}

juce::Rectangle<int> BandStrip::attackFrame() const {
    auto r = attackBox_.getBounds();
    r.expand(kFramePad, kFramePad);
    return r;
}

juce::Rectangle<int> BandStrip::sustainFrame() const {
    auto r = sustainBox_.getBounds();
    r.expand(kFramePad, kFramePad);
    return r;
}

juce::Rectangle<int> BandStrip::iconFrame() const {
    // Narrow connector around the three icon buttons (manual union, no
    // API risk). Independent of both lanes by construction.
    const auto b0 = bypassButton_.getBounds();
    const auto b1 = listenButton_.getBounds();
    const auto b2 = aggrButton_.getBounds();
    const int x = juce::jmin(b0.getX(), juce::jmin(b1.getX(), b2.getX()));
    const int y = juce::jmin(b0.getY(), juce::jmin(b1.getY(), b2.getY()));
    const int r = juce::jmax(b0.getRight(),
                             juce::jmax(b1.getRight(), b2.getRight()));
    const int bot = juce::jmax(b0.getBottom(),
                               juce::jmax(b1.getBottom(), b2.getBottom()));
    juce::Rectangle<int> u(x, y, juce::jmax(0, r - x), juce::jmax(0, bot - y));
    u.expand(kFramePad, kFramePad);
    return u;
}

void BandStrip::componentMovedOrResized(juce::Component&, bool, bool) {
    if (auto* p = getParentComponent())
        p->repaint();
}

ListenButton::State BandStrip::listenState() const {
    const bool solo = apvts_.getRawParameterValue(params::ids::bandSolo(band_))->load() >= 0.5f;
    const bool mute = apvts_.getRawParameterValue(params::ids::bandMute(band_))->load() >= 0.5f;
    if (mute)
        return ListenButton::State::Mute; // precedence mirror (host-driven both-ON shows MUTE)
    if (solo)
        return ListenButton::State::Solo;
    return ListenButton::State::Off;
}

void BandStrip::clickListen() {
    // OFF -> SOLO -> MUTE -> OFF. A host-driven both-ON lands on OFF
    // (documented edge). Only changing params are written, and both
    // belong to this band — neighbouring bands stay byte-identical.
    auto setFlag = [this](const juce::String& id, bool v) {
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts_.getParameter(id)))
            if (p->get() != v)
                p->setValueNotifyingHost(v ? 1.0f : 0.0f);
    };
    const auto st = listenState();
    if (st == ListenButton::State::Off) {
        setFlag(params::ids::bandSolo(band_), true);
    } else if (st == ListenButton::State::Solo) {
        setFlag(params::ids::bandSolo(band_), false);
        setFlag(params::ids::bandMute(band_), true);
    } else {
        setFlag(params::ids::bandSolo(band_), false);
        setFlag(params::ids::bandMute(band_), false);
    }
    // The APVTS listener fires synchronously on these writes and refreshes
    // the icon — no separate visual sync needed on this path.
}

[[nodiscard]] static bool readEnabled(juce::AudioProcessorValueTreeState& apvts,
                                      int band) {
    if (auto* v = apvts.getRawParameterValue(params::ids::bandEnabled(band)))
        return v->load() >= 0.5f;
    return true;
}

bool BandStrip::isBypassed() const {
    return !readEnabled(apvts_, band_); // inverted UI mapping (4N9)
}

void BandStrip::clickBypass() {
    // Bypass toggle: Bypass ON writes Enabled OFF (and back). Only this
    // band's flag, only on change — values stored untouched, unbypass
    // restores them exactly.
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts_.getParameter(params::ids::bandEnabled(band_)))) {
        const bool wantEnabled = isBypassed(); // unbypass iff bypassed
        if (p->get() != wantEnabled)
            p->setValueNotifyingHost(wantEnabled ? 1.0f : 0.0f);
    }
    // The APVTS listener fires synchronously on the write and refreshes
    // the icon — no separate visual sync needed on this path.
}

void BandStrip::parameterChanged(const juce::String& parameterID, float) {
    if (parameterID != params::ids::bandEnabled(band_)
        && parameterID != params::ids::bandSolo(band_)
        && parameterID != params::ids::bandMute(band_)
        && parameterID != params::ids::bandRelax(band_))
        return;
    // External edits (automation/state load) may arrive off the message
    // thread — marshal like every other parameterChanged (TransientBox).
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr
        && !juce::MessageManager::getInstance()->isThisTheMessageThread()) {
        juce::MessageManager::callAsync([this] { refreshIconVisuals(); });
        return;
    }
    refreshIconVisuals();
}

void BandStrip::refreshIconVisuals() {
    // Hover tooltips: name + current state only (4N14 — no trailing click
    // hints; hover only informs, never writes). Shown by the editor-owned
    // TooltipWindow while hovering; nothing painted or reserved as rows.
    // Both-ON (host edge) displays Mute; its tooltip matches.
    bypassButton_.setBypassed(isBypassed());
    if (isBypassed())
        bypassButton_.setTooltip(juce::String(
            juce::CharPointer_UTF8("Bypass: on")));
    else
        bypassButton_.setTooltip(juce::String(
            juce::CharPointer_UTF8("Bypass: off")));
    listenButton_.setListenState(listenState());
    switch (listenState()) {
        case ListenButton::State::Off:
            listenButton_.setTooltip(juce::String(
                juce::CharPointer_UTF8("Solo/Mute: off")));
            break;
        case ListenButton::State::Solo:
            listenButton_.setTooltip(juce::String(
                juce::CharPointer_UTF8("Solo/Mute: Solo")));
            break;
        case ListenButton::State::Mute:
            listenButton_.setTooltip(juce::String(
                juce::CharPointer_UTF8("Solo/Mute: Mute")));
            break;
    }
    const bool aggr = apvts_.getRawParameterValue(params::ids::bandRelax(band_))->load() >= 0.5f;
    aggrButton_.setTooltip(juce::String(juce::CharPointer_UTF8(
        aggr ? "Aggressive: on"
             : "Aggressive: off")));
    repaint();
}

void BandStrip::cancelDragForRebuild() {
    attackBox_.cancelDrag();
    sustainBox_.cancelDrag();
}

void BandStrip::resized() {
    // Icon column centred between the lanes: Bypass on top, speaker in
    // the middle, lightning below — no caption rows (tooltips carry
    // state/action). 4N9: buttons 26x22 -> 30x26 (artwork +~20% with the
    // same 2 px padding, hit targets grow too); column 30->34, lane gap
    // stays 3, mid gap 4->3. Content 3x26+2x3 = 84 px fits lane height 86
    // (strip 94); lanes fill the rest. 4N12: side margins 2 -> 1.4 px each
    // (-30%, literals — never a multiplier), column 34 -> 32.8, buttons
    // stay 30x26 (hit areas untouched). Pixels force 1 + 2 = 3 px total
    // (round of 2.8); lanes fill the rest.
    constexpr int pad = 4;
    constexpr int laneGap = 3;
    constexpr float iconColW = 32.8f; // 30 px buttons + 2.8 px side padding
    constexpr float iconSidePad = 1.4f; // per-side literal; rounds to 1 left
    constexpr int iconBtn = 30, iconBtnH = 26;
    constexpr int midGap = 3;
    const int laneW = juce::jmax(
        20, int((float(getWidth()) - float(pad * 2) - iconColW - float(laneGap * 2)) / 2.0f));
    const int laneH = juce::jmax(20, getHeight() - pad * 2);
    attackBox_.setNeutralBounds(juce::Rectangle<int>(pad, pad, laneW, laneH));
    const int colX = pad + laneW + laneGap;
    sustainBox_.setNeutralBounds(juce::Rectangle<int>(
        colX + juce::roundToInt(iconColW) + laneGap, pad, laneW, laneH));
    const int btnX = colX + juce::roundToInt(iconSidePad); // +1 (right takes 2)
    const int contentH = iconBtnH + midGap + iconBtnH + midGap + iconBtnH;
    int y = pad + juce::jmax(0, (laneH - contentH) / 2);
    bypassButton_.setBounds(btnX, y, iconBtn, iconBtnH);
    y += iconBtnH + midGap;
    listenButton_.setBounds(btnX, y, iconBtn, iconBtnH);
    y += iconBtnH + midGap;
    aggrButton_.setBounds(btnX, y, iconBtn, iconBtnH);
}

} // namespace accent::gui
