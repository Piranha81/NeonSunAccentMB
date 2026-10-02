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
    // Speaker tri-state: clicks cycle the two params (no attachment can
    // express one-button-two-params; the listener below mirrors external
    // edits back into the icon — visuals only, never writes).
    listenButton_.onClick = [this] { clickListen(); };
    addAndMakeVisible(listenButton_);

    // Lightning: standard toggle + static ButtonAttachment (built once,
    // never recreated — 4M2 discipline unchanged).
    aggrButton_.setTooltip(juce::String(
        juce::CharPointer_UTF8("Aggressive: off \xE2\x80\x94 click to enable")));
    addAndMakeVisible(aggrButton_);

    aggrAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        apvts_, params::ids::bandRelax(band_), aggrButton_);

    addAndMakeVisible(attackBox_);
    addAndMakeVisible(sustainBox_);
    attackBox_.addComponentListener(this);
    sustainBox_.addComponentListener(this);

    apvts_.addParameterListener(params::ids::bandSolo(band_), this);
    apvts_.addParameterListener(params::ids::bandMute(band_), this);
    apvts_.addParameterListener(params::ids::bandRelax(band_), this);
    refreshListenVisuals();
}

BandStrip::~BandStrip() {
    attackBox_.removeComponentListener(this);
    sustainBox_.removeComponentListener(this);
    apvts_.removeParameterListener(params::ids::bandSolo(band_), this);
    apvts_.removeParameterListener(params::ids::bandMute(band_), this);
    apvts_.removeParameterListener(params::ids::bandRelax(band_), this);
}

juce::Rectangle<int> BandStrip::frameBounds() const {
    // Manual union (no API risk): both lanes, strip-local coords.
    const auto a = attackBox_.getBounds();
    const auto b = sustainBox_.getBounds();
    const int x = juce::jmin(a.getX(), b.getX());
    const int y = juce::jmin(a.getY(), b.getY());
    const int r = juce::jmax(a.getRight(), b.getRight());
    const int bot = juce::jmax(a.getBottom(), b.getBottom());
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

void BandStrip::parameterChanged(const juce::String& parameterID, float) {
    if (parameterID != params::ids::bandSolo(band_)
        && parameterID != params::ids::bandMute(band_)
        && parameterID != params::ids::bandRelax(band_))
        return;
    // External edits (automation/state load) may arrive off the message
    // thread — marshal like every other parameterChanged (TransientBox).
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr
        && !juce::MessageManager::getInstance()->isThisTheMessageThread()) {
        juce::MessageManager::callAsync([this] { refreshListenVisuals(); });
        return;
    }
    refreshListenVisuals();
}

void BandStrip::refreshListenVisuals() {
    // 4N1 hover-only tooltips: state-aware (state AND next action), shown
    // by JUCE only while hovering the button — nothing is painted or
    // reserved as a visible row for them.
    listenButton_.setListenState(listenState());
    switch (listenState()) {
        case ListenButton::State::Off:
            listenButton_.setTooltip(juce::String(
                juce::CharPointer_UTF8("Solo/Mute: off \xE2\x80\x94 hover/click for Solo")));
            break;
        case ListenButton::State::Solo:
            listenButton_.setTooltip(juce::String(
                juce::CharPointer_UTF8("Solo/Mute: Solo \xE2\x80\x94 hover/click for Mute")));
            break;
        case ListenButton::State::Mute:
            listenButton_.setTooltip(juce::String(
                juce::CharPointer_UTF8("Solo/Mute: Mute \xE2\x80\x94 hover/click to clear")));
            break;
    }
    const bool aggr = apvts_.getRawParameterValue(params::ids::bandRelax(band_))->load() >= 0.5f;
    aggrButton_.setTooltip(juce::String(juce::CharPointer_UTF8(
        aggr ? "Aggressive: on \xE2\x80\x94 click to disable"
             : "Aggressive: off \xE2\x80\x94 click to enable")));
    repaint();
}

void BandStrip::cancelDragForRebuild() {
    attackBox_.cancelDrag();
    sustainBox_.cancelDrag();
}

void BandStrip::resized() {
    // Icon column centred between the lanes (mockup): speaker on top,
    // lightning below — no caption rows (4N1: tooltips carry state/action).
    // 4N1 reclaimed space both ways: column 52->30, lane gap 4->3, mid gap
    // 5->4. Buttons keep fixed 26x22 hit targets at every strip size (22 px
    // minimum height); lanes fill the rest and sit closer together.
    constexpr int pad = 4;
    constexpr int laneGap = 3; // was 4
    constexpr int iconColW = 30; // was 52 (26 px buttons + 2 px margins)
    constexpr int iconBtn = 26, iconBtnH = 22;
    constexpr int midGap = 4; // was 5
    const int laneW = juce::jmax(20, (getWidth() - pad * 2 - iconColW - laneGap * 2) / 2);
    const int laneH = juce::jmax(20, getHeight() - pad * 2);
    attackBox_.setNeutralBounds(juce::Rectangle<int>(pad, pad, laneW, laneH));
    const int colX = pad + laneW + laneGap;
    sustainBox_.setNeutralBounds(
        juce::Rectangle<int>(colX + iconColW + laneGap, pad, laneW, laneH));
    const int btnX = colX + (iconColW - iconBtn) / 2;
    const int contentH = iconBtnH + midGap + iconBtnH;
    int y = pad + juce::jmax(0, (laneH - contentH) / 2);
    listenButton_.setBounds(btnX, y, iconBtn, iconBtnH);
    y += iconBtnH + midGap;
    aggrButton_.setBounds(btnX, y, iconBtn, iconBtnH);
}

} // namespace accent::gui
