// BandArea.cpp — spectrum + per-band strip row (4M2).
#include "BandArea.h"
#include "AccentLookAndFeel.h"
#include "BandAccentPalette.h"
#include "SpectrumAnalyzer.h"
#include "BandStrip.h"
#include "TransientBox.h"
#include "../plugin/CrossoverParams.h"
#include "../dsp/SpectrumMath.h"
#include "../dsp/TransientShaper.h"

namespace accent::gui {

namespace {

// Step 4N13 veil look (documented literals only): single translucent
// black tint + 1 px hard edges. Never red, never band-accent saturated —
// hairlines and meter traces stay perceivable through the 0.28 fill.
constexpr juce::uint32 kVeilFill = 0x47000000; // black, alpha 71/255 = 0.28
constexpr juce::uint32 kVeilEdge = 0x73000000; // black, alpha 115/255 = 0.45

} // namespace

BypassVeil::BypassVeil(juce::AudioProcessorValueTreeState& apvts)
    : apvts_(apvts) {
    // Paint-only overlay: hit-testing passes through to knobs, lanes and
    // icon buttons underneath (asserted 4N13).
    setInterceptsMouseClicks(false, false);
    // Static listeners on every region-defining param (slots are fixed
    // storage — no rebinding, ever). Freq listeners make drag/add/remove
    // repaint directly; the 30 Hz topology poll is not involved.
    for (int b = 0; b < dsp::kMaxBands; ++b)
        apvts_.addParameterListener(params::ids::bandEnabled(b), this);
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        apvts_.addParameterListener(params::ids::xoverEnabled(i), this);
        apvts_.addParameterListener(params::ids::xoverHz(i), this);
    }
}

BypassVeil::~BypassVeil() {
    for (int b = 0; b < dsp::kMaxBands; ++b)
        apvts_.removeParameterListener(params::ids::bandEnabled(b), this);
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        apvts_.removeParameterListener(params::ids::xoverEnabled(i), this);
        apvts_.removeParameterListener(params::ids::xoverHz(i), this);
    }
}

int BypassVeil::bandCount() const {
    return juce::jlimit(1, params::kMaxActiveBands,
                        params::enabledXoverCount(apvts_) + 1);
}

bool BypassVeil::isBypassed(int band) const {
    if (auto* v = apvts_.getRawParameterValue(params::ids::bandEnabled(band)))
        return v->load() < 0.5f; // inverted UI mapping (4N9)
    return false;
}

juce::Rectangle<int> BypassVeil::bandRect(int band) const {
    const int n = bandCount();
    if (band < 0 || band >= n || !isBypassed(band))
        return {};
    float fxs[5]{};
    if (params::orderedXoverFreqs(apvts_, fxs) + 1 != n)
        return {}; // transient mismatch: fail open (no veil), never crash
    // Band interval [lo, hi], same mapping as the cards (4N3): display
    // bounds at the ends, sounding nodes between. Full height — header
    // to footer — within the band's frequency segment.
    const double lo = (band == 0) ? 20.0 : (double)fxs[band - 1];
    const double hi = (band == n - 1) ? 20000.0 : (double)fxs[band];
    const double W = (double)getWidth();
    const int x0 = (int)(dsp::freqToNorm(lo) * W);
    const int x1 = (int)(dsp::freqToNorm(hi) * W);
    if (x1 <= x0)
        return {};
    return { x0, 0, x1 - x0, getHeight() };
}

void BypassVeil::paint(juce::Graphics& g) {
    const int n = bandCount();
    g.setColour(juce::Colour(kVeilFill));
    for (int k = 0; k < n; ++k) {
        const auto r = bandRect(k);
        if (!r.isEmpty())
            g.fillRect(r);
    }
    g.setColour(juce::Colour(kVeilEdge));
    for (int k = 0; k < n; ++k) {
        const auto r = bandRect(k);
        if (r.isEmpty())
            continue;
        g.fillRect(r.getX(), 0, 1, getHeight()); // left hard edge
        if (r.getWidth() > 1)
            g.fillRect(r.getRight() - 1, 0, 1, getHeight()); // right edge
    }
}

void BypassVeil::parameterChanged(const juce::String&, float) {
    // Same marshal as the strips (external edits may arrive off the
    // message thread); regions stay live-read, so any param change is a
    // repaint — no state to sync, nothing to go stale.
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr
        && !juce::MessageManager::getInstance()->isThisTheMessageThread()) {
        juce::MessageManager::callAsync([this] { repaint(); });
        return;
    }
    repaint();
}

BandArea::BandArea(juce::AudioProcessorValueTreeState& apvts, plugin::SharedState& shared)
    : apvts_(apvts), shared_(shared) {
    spectrum_ = std::make_unique<SpectrumAnalyzer>(apvts_, shared_);
    addAndMakeVisible(*spectrum_);

    rebuildStrips(1); // zero nodes = single band; timer grows the row
    setOpaque(false);
    startTimerHz(30);
}

BandArea::~BandArea() { stopTimer(); }

void BandArea::pollBandTopology() {
    // Enabled-node count + 1 sounding band, clamped to the table. Always
    // relayouts afterwards: node drags move frequencies (card centres)
    // with no count change, and the cards must track them.
    // 4N17 dev-build cap: at most kMaxActiveBands sounding cards (the
    // helper count is already capped; the ceiling states it explicitly).
    const int bands = juce::jlimit(1, params::kMaxActiveBands,
                                   params::enabledXoverCount(apvts_) + 1);
    if (bands == (int)strips_.size()) {
        layoutStrips();
        return;
    }
    rebuildStrips(bands);
}

void BandArea::rebuildStrips(int bands) {
    // Topology shrinks/grows: strips die, they never rebind. Any open knob
    // gesture ends FIRST (else the host keeps a begin without its end).
    for (auto& s : strips_)
        s->cancelDragForRebuild();
    strips_.clear();
    for (int k = 0; k < bands; ++k) {
        auto strip = std::make_unique<BandStrip>(apvts_, shared_, k);
        addAndMakeVisible(*strip);
        strips_.push_back(std::move(strip));
    }
    layoutStrips(); // place the new row now (no waiting for a resize)
}

void BandArea::layoutStrips() {
    // Step 4N3 frequency-proportional cards: each strip centres on its
    // band's log-frequency midpoint, mapped with the analyzer's shared
    // freqToNorm (no second mapping — same helper, same fullscreen
    // bounds, so cards sit over their spectrum regions by construction).
    // Card width follows the band's pixel width, contained in its own
    // interval (4N18 — never wider, positioned inside); centres clamp to
    // the interval, not just the screen. Vertical footprint unchanged
    // (4M4 owns height). Pure layout: reads params, never writes them.
    const int n = (int)strips_.size();
    if (n <= 0)
        return;
    constexpr int gap = 6; // horizontal gap (unchanged); verticals untouched
    // 4M4 direct -10%: 64->58, 104->94, margin 60->54 (constant 94 at all
    // supported heights, as before — the responsive term never engages).
    const int stripH = juce::jlimit(58, 94, (getHeight() - 54) / 3);
    const int y0 = (getHeight() - stripH) / 2;
    float fxs[5]{};
    const int m = params::orderedXoverFreqs(apvts_, fxs); // enabled, ascending
    if (m + 1 != n) {
        // Defensive (rebuild keeps them in sync — should not happen):
        // equal centered row, previous behaviour, never crash.
        const int stripW = juce::jlimit(dsp::kMinBandFootprintPx, 440,
                                        (getWidth() - (n - 1) * gap) / n);
        const int totalW = n * stripW + (n - 1) * gap;
        int x = (getWidth() - totalW) / 2;
        for (auto& s : strips_) {
            s->setBounds(x, y0, stripW, stripH);
            x += stripW + gap;
        }
        return;
    }
    const float W = (float)getWidth();
    for (int k = 0; k < n; ++k) {
        // Band interval [lo, hi]: display bounds at the ends (20/20k),
        // sounding nodes between (slot == storage invariant).
        const double lo = (k == 0) ? 20.0 : (double)fxs[k - 1];
        const double hi = (k == n - 1) ? 20000.0 : (double)fxs[k];
        const double n0 = dsp::freqToNorm(lo);
        const double n1 = dsp::freqToNorm(hi);
        const double mid = 0.5 * (n0 + n1); // log-centre (NOT raw-Hz midpoint)
        const int x0 = (int)(n0 * W);
        const int x1 = (int)(n1 * W);
        const int iw = juce::jmax(0, x1 - x0);
        // Step 4N18 containment: width responsive to the band's pixel
        // width, but NEVER wider than its own interval (card rect stays
        // inside [x0, x1], positioned within it — no neighbour spill, no
        // screen-edge cascade). UI drag/insert constraints keep intervals
        // >= kMinBandFootprintPx, so UI states always lay out full-size;
        // externally recalled narrower intervals render cramped-but-
        // contained (params never rewritten by layout).
        int stripW = juce::jlimit(dsp::kMinBandFootprintPx, 440, iw - gap);
        if (stripW > iw)
            stripW = iw;
        int x = (int)(mid * (double)getWidth()) - stripW / 2;
        x = juce::jlimit(x0, juce::jmax(x0, x1 - stripW), x);
        strips_[(std::size_t)k]->setBounds(x, y0, stripW, stripH);
    }
}

void BandArea::resized() {
    spectrum_->setBounds(getLocalBounds());
    layoutStrips();
}

TransientBox* BandArea::transientBoxAt(juce::Point<int> areaPos) noexcept {
    for (int i = (int)strips_.size() - 1; i >= 0; --i) {
        auto& s = strips_[(std::size_t)i];
        if (s == nullptr)
            continue;
        const auto sp = s->getPosition();
        for (auto* box : { &s->attackBox(), &s->sustainBox() }) {
            if (box->getBounds().translated(sp.x, sp.y).contains(areaPos))
                return box;
        }
    }
    return nullptr;
}

void BandArea::paint(juce::Graphics& g) {
    // Fullscreen main section — edges flush with plugin window, no rounded container.
    // SpectrumAnalyzer now owns the background (surface0). Keep BandArea itself transparent
    // so the spectrum shows through edge-to-edge.
    juce::ignoreUnused(g);
}

void BandArea::paintOverChildren(juce::Graphics& g) {
    // Step 4N11 asymmetric outlines: one thin accent hairline per lane
    // plus a narrow connector around the icon buttons, drawn here (owner
    // coords, unclipped) from the LIVE part rects — each follows ONLY its
    // own part, so an expanded attack never moves the sustain outline and
    // vice versa. No union rect, no divider through controls or buttons.
    // Decoration only: this never clips, masks, or resizes children
    // (lanes keep their bounds and hit areas).
    for (const auto& s : strips_) {
        if (s == nullptr)
            continue;
        const auto sp = s->getPosition();
        const juce::Rectangle<int> parts[3] = {
            s->attackFrame(), s->sustainFrame(), s->iconFrame()
        };
        g.setColour(bandAccent(s->band()).withAlpha(0.55f));
        for (const auto& part : parts) {
            const auto r = part.translated(sp.x, sp.y).toFloat();
            if (r.isEmpty())
                continue;
            g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
        }
    }
    if (!showPlus_) return;
    // circled + following X, centered vertically on box area
    const int r = 14;
    int y = getHeight() / 2;
    int x = juce::jlimit(r + 4, getWidth() - r - 4, hoverPos_.x);
    juce::Rectangle<int> circ(x - r, y - r, r * 2, r * 2);
    g.setColour(Theme::text().withAlpha(0.85f));
    g.drawEllipse(circ.toFloat(), 1.2f);
    // plus
    g.fillRect(juce::Rectangle<float>((float)x - 6, (float)y - 1, 12, 2));
    g.fillRect(juce::Rectangle<float>((float)x - 1, (float)y - 6, 2, 12));
}

void BandArea::mouseMove(const juce::MouseEvent& e) {
    hoverPos_ = e.getPosition();
    bool over = getLocalBounds().contains(e.getPosition());
    if (over != showPlus_) { showPlus_ = over; repaint(); }
    else if (showPlus_) repaint();
}

void BandArea::mouseExit(const juce::MouseEvent&) {
    showPlus_ = false; repaint();
}

void BandArea::timerCallback() {
    // Step 4N3 change detection (count AND positions — a node drag moves
    // frequencies with no count change). Exact float compare: params move
    // discretely, so any bit change means relayout; idle ticks do nothing
    // (same cost class as before — a handful of atomic reads).
    float fxs[5]{};
    const int m = params::orderedXoverFreqs(apvts_, fxs);
    bool moved = (m != lastNodes_);
    if (!moved)
        for (int i = 0; i < m; ++i)
            if (fxs[i] != lastHz_[i]) {
                moved = true;
                break;
            }
    if (!moved)
        return;
    lastNodes_ = m;
    for (int i = 0; i < 5; ++i)
        lastHz_[i] = (i < m) ? fxs[i] : 0.0f;
    pollBandTopology(); // rebuild on count change + always relayout
}

} // namespace accent::gui
