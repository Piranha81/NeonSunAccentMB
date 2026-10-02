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
    const int bands = juce::jlimit(1, dsp::kMaxBands,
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
    // Card width follows the band's pixel width (min clamp for narrow
    // bands, documented); centres clamp in-bounds. Vertical footprint
    // unchanged (4M4 owns height).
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
        const int stripW = juce::jlimit(110, 440, (getWidth() - (n - 1) * gap) / n);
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
        const int iw = juce::jmax(0, (int)(n1 * W) - (int)(n0 * W));
        // Width responsive to the band's pixel width; narrow bands take
        // the 110 px min clamp (documented below). Centre at the mapped
        // midpoint, clamped in-bounds (first/last bands with wide cards
        // shift; everything stays on-screen — never clipped).
        const int stripW = juce::jlimit(110, 440, iw - gap);
        int x = (int)(mid * (double)getWidth()) - stripW / 2;
        x = juce::jlimit(0, juce::jmax(0, getWidth() - stripW), x);
        strips_[(std::size_t)k]->setBounds(x, y0, stripW, stripH);
    }
    // Documented overlap case: min-clamped (110 px) cards on narrow bands
    // can cover a neighbour's edge (e.g. a sub-octave top band whose card
    // also takes the right-edge clamp). Only min-clamp inflation causes
    // this — standard spacings stay clear, and nothing ever leaves the
    // screen (area clamp above).
}

void BandArea::resized() {
    spectrum_->setBounds(getLocalBounds());
    layoutStrips();
}

void BandArea::paint(juce::Graphics& g) {
    // Fullscreen main section — edges flush with plugin window, no rounded container.
    // SpectrumAnalyzer now owns the background (surface0). Keep BandArea itself transparent
    // so the spectrum shows through edge-to-edge.
    juce::ignoreUnused(g);
}

void BandArea::paintOverChildren(juce::Graphics& g) {
    // Step 4N2 clip-safe band frames: one thin accent hairline per strip,
    // drawn here (owner coords) around the LIVE lane union + padding, so
    // expanded lanes are never cut by a fixed frame. Decoration only: this
    // never clips, masks, or resizes children (lanes keep their bounds and
    // hit areas). No fallback needed — the following hairline IS the frame.
    for (const auto& s : strips_) {
        if (s == nullptr)
            continue;
        const auto sp = s->getPosition();
        const auto r = s->frameBounds().translated(sp.x, sp.y).toFloat();
        if (r.isEmpty())
            continue;
        g.setColour(bandAccent(s->band()).withAlpha(0.55f));
        g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, 1.0f);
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
