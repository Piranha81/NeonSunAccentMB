// SpectrumAnalyzer.cpp — engine-backed spectrum display.
//
// Display-only: a 30 Hz timer pulls the latest published DisplayFrame from
// the worker-thread engine and repaints. No audio data, ring access, FFT, or
// allocation happens here (or on the audio thread).
#include "SpectrumAnalyzer.h"
#include "AccentLookAndFeel.h"
#include "BandAccentPalette.h"
#include "BandArea.h"
#include "BandStrip.h"
#include "TransientBox.h"
#include "../plugin/AudioParameters.h"
#include "../plugin/CrossoverParams.h"

#include <algorithm>
#include <cmath>

namespace accent::gui {

namespace {

// Message thread: APVTS choices -> plain engine settings (engine stays
// APVTS-free so the headless bench can drive it directly).
int choiceIdx(juce::AudioProcessorValueTreeState& apvts, const juce::String& id,
              int fallback) {
    if (auto* p = dynamic_cast<juce::AudioParameterChoice*>(apvts.getParameter(id)))
        return p->getIndex();
    return fallback;
}

AnalyzerSettings readAnalyzerSettings(juce::AudioProcessorValueTreeState& apvts) {
    AnalyzerSettings s;
    // Step 4H: 1024 joins the size list (default 4096); overlap + window
    // follow their dormant settings (75 % + Hann = previous behaviour).
    const int fftIdx = choiceIdx(apvts, params::ids::specFftSize, 2);
    const int fftSizes[] = { 1024, 2048, 4096, 8192, 16384 };
    s.fftSize = fftSizes[juce::jlimit(0, 4, fftIdx)];
    s.windowIdx = juce::jlimit(0, 3, choiceIdx(apvts, params::ids::specWindow, 0));
    const float overlaps[] = { 0.0f, 0.5f, 0.75f, 0.875f };
    s.overlapFrac = overlaps[juce::jlimit(0, 3, choiceIdx(apvts, params::ids::specOverlap, 2))];
    if (auto* v = apvts.getRawParameterValue(params::ids::specSpeed))
        s.speedMs = v->load();
    const float smooths[] = { 0.0f, 1.0f / 12.0f, 1.0f / 6.0f, 1.0f / 3.0f, 1.0f };
    s.smoothOct = smooths[juce::jlimit(0, 4, choiceIdx(apvts, params::ids::specSmooth, 1))];
    const float tilts[] = { 0.0f, 3.0f, 4.5f, 6.0f };
    s.tiltDbPerOct = tilts[juce::jlimit(0, 3, choiceIdx(apvts, params::ids::specTiltDb, 2))];
    return s;
}

// Display window from the Range group. The Top/Bottom item ranges are
// disjoint by construction (top >= -40 > -60 >= bottom), so bottomDb <
// topDb always holds through the UI; the guard covers stale programmatic
// state by pulling Bottom to the nearest valid value.
void readDisplayWindow(juce::AudioProcessorValueTreeState& apvts, float& topDb,
                       float& bottomDb) {
    const float tops[] = { 0.0f, -10.0f, -20.0f, -30.0f, -40.0f };
    const float bottoms[] = { -60.0f, -70.0f, -80.0f, -90.0f,
                              -100.0f, -110.0f, -120.0f, -130.0f };
    topDb = tops[juce::jlimit(0, 4, choiceIdx(apvts, params::ids::specTop, 2))];
    bottomDb = bottoms[juce::jlimit(0, 7, choiceIdx(apvts, params::ids::specBottom, 4))];
    if (!(bottomDb < topDb)) bottomDb = topDb - 10.0f;
}

} // namespace

SpectrumAnalyzer::SpectrumAnalyzer(juce::AudioProcessorValueTreeState& apvts,
                                   plugin::SharedState& shared)
    : apvts_(apvts), engine_(shared) {
    // Step 4H centralised mapping: one shared helper drives the curve, the
    // grid labels and the crossover overlay, so all three always align.
    for (int b = 0; b < kDisplayBins; ++b)
        binNorm_[(std::size_t)b] = (float)dsp::displayBinNorm(b);
    static const juce::StringArray kSpecIds = {
        params::ids::specFftSize, params::ids::specSpeed, params::ids::specSmooth,
        params::ids::specTiltDb, params::ids::specTop, params::ids::specBottom,
        params::ids::specOverlap, params::ids::specWindow,
    };
    for (const auto& id : kSpecIds)
        apvts_.addParameterListener(id, this);
    applySettings();
    engine_.setRunning(isShowing());
    startTimerHz(30);
}

SpectrumAnalyzer::~SpectrumAnalyzer() {
    stopTimer();
    static const juce::StringArray kSpecIds = {
        params::ids::specFftSize, params::ids::specSpeed, params::ids::specSmooth,
        params::ids::specTiltDb, params::ids::specTop, params::ids::specBottom,
        params::ids::specOverlap, params::ids::specWindow,
    };
    for (const auto& id : kSpecIds)
        apvts_.removeParameterListener(id, this);
}

void SpectrumAnalyzer::parameterChanged(const juce::String& id, float) {
    if (!id.startsWith("spec_")) return;
    // APVTS may call from any thread; marshal to the message thread.
    juce::MessageManager::callAsync([this] { applySettings(); });
}

void SpectrumAnalyzer::applySettings() {
    const AnalyzerSettings s = readAnalyzerSettings(apvts_);
    readDisplayWindow(apvts_, topDb_, bottomDb_);
    gridDirty_ = true;
    engine_.setSettings(s);
}

void SpectrumAnalyzer::visibilityChanged() {
    // Fast path for the hidden case (worker sleeps immediately). The showing
    // case is enforced by timerCallback below, so a missed notification can
    // never stall the analyzer: first frame appears within one tick (~33 ms).
    // Editor close destroys us (RAII joins the worker).
    engine_.setRunning(isShowing());
}

void SpectrumAnalyzer::pollXoverOverlay() {
    // Step 4H: read-only crossover markers. Fresh atomic reads like every
    // other control (fillControls convention); cached here so paint only
    // touches plain floats. Deliberately polled — no listener storms for
    // slow-moving display values. Step 4N17: at most kMaxActiveXovers
    // markers (ascending frequency order) via the shared capped helper —
    // cache slots are positional (paint/hit/order only), storage identity
    // resolves live through xoverSlotForOrderIndex on gestures.
    float fxs[5]{};
    const int m = params::orderedXoverFreqs(apvts_, fxs);
    bool changed = false;
    int enabled = 0;
    for (int n = 0; n < 5; ++n) {
        const bool en = n < m;
        const float hz = en ? fxs[n] : 0.0f;
        if (en != xoverEn_[n] || (en && hz != xoverHz_[n])) {
            xoverEn_[n] = en;
            xoverHz_[n] = hz;
            changed = true;
        }
        if (en)
            ++enabled;
    }
    // Step 4I: defensive selection clamp for EXTERNAL topology changes
    // (component-initiated add/remove shift precisely at the gesture site;
    // host-driven edits land here). Bands = enabled + 1, slots 0..enabled.
    if (selectedBand_ > enabled) {
        selectedBand_ = enabled;
        changed = true;
    }
    // Add-refused cue expiry (300 ms flash, timer-driven).
    if (denyRelX_ >= 0.0f
        && juce::Time::getMillisecondCounter() > denyUntil_) {
        denyRelX_ = -1.0f;
        changed = true;
    }
    if (changed)
        gridDirty_ = true; // markers live in the cached grid image
}

// ---- Step 4I interaction (message thread only) ----
namespace {
constexpr float kNodeHitPx = 8.0f;
constexpr int kClickSlopPx = 4;
} // namespace

void SpectrumAnalyzer::orderedMarks(float* freqs, int& count) const {
    count = 0;
    for (int n = 0; n < 5; ++n) {
        if (!xoverEn_[n])
            continue;
        const double f = (double)xoverHz_[n];
        if (f >= 20.0 && f <= 20000.0)
            freqs[count++] = (float)f;
    }
    std::sort(freqs, freqs + count);
}

int SpectrumAnalyzer::hitNode(float xPos, juce::Rectangle<float> bounds) const {
    float marks[5]{};
    int n = 0;
    orderedMarks(marks, n);
    const float w = bounds.getWidth();
    if (!(w > 0.0f))
        return -1;
    for (int i = 0; i < n; ++i) {
        const float mx =
            bounds.getX() + (float)dsp::freqToNorm((double)marks[i]) * w;
        if (std::fabs(xPos - mx) <= kNodeHitPx)
            return i; // frequency-order index (slot-resolved by callers)
    }
    return -1;
}

int SpectrumAnalyzer::bandAtX(float xPos, juce::Rectangle<float> bounds) const {
    float marks[5]{};
    int n = 0;
    orderedMarks(marks, n);
    const float w = bounds.getWidth();
    if (!(w > 0.0f))
        return 0;
    const float rel = (xPos - bounds.getX()) / w;
    int slot = 0;
    while (slot < n && rel >= (float)dsp::freqToNorm((double)marks[slot]))
        ++slot;
    return slot; // 0..n (n + 1 sounding bands)
}

double SpectrumAnalyzer::freqAtX(float xPos, juce::Rectangle<float> bounds) const {
    const float w = bounds.getWidth();
    if (!(w > 0.0f))
        return 20.0;
    return dsp::normToFreq((double)(xPos - bounds.getX()) / (double)w);
}

void SpectrumAnalyzer::mouseDown(const juce::MouseEvent& e) {
    laneDrag_ = nullptr;
    pressLeft_ = e.mods.isLeftButtonDown();
    pressOnNode_ = false;
    grabbedSlot_ = -1;
    dragOrder_ = -1;
    if (!pressLeft_)
        return; // left-button gestures only
    // Step 4N20: expanded lane bodies overflow their fixed strip cards, so
    // JUCE delivers those points here (background) — same routing as the
    // 4N16 double-click, LIVE body geometry only (bounds grow/shrink with
    // the param, neutral regions return to analyzer behavior
    // automatically). Body priority over nodes/add: one gesture, hovered
    // icon column and card interiors never reach this path.
    if (auto* area = findParentComponentOfClass<BandArea>()) {
        const auto at = area->getLocalPoint(this, e.getPosition());
        if (auto* box = area->transientBoxAt(at)) {
            box->beginExternalDrag(e.getScreenPosition());
            laneDrag_ = box;
            return;
        }
    }
    pressX_ = e.x;
    pressY_ = e.y;
    const int hit = hitNode((float)e.x, getLocalBounds().toFloat());
    if (hit >= 0) {
        // Slot-resolved through the shared helper (never reimplemented):
        // the slot is stable for the gesture (drag clamp forbids reorder).
        const int slot = params::xoverSlotForOrderIndex(apvts_, hit);
        if (slot >= 0) {
            pressOnNode_ = true;
            grabbedSlot_ = slot;
            dragOrder_ = hit;
        }
    }
}

void SpectrumAnalyzer::beginNodeDrag() {
    auto* p = dynamic_cast<juce::AudioParameterFloat*>(
        apvts_.getParameter(params::ids::xoverHz(grabbedSlot_)));
    if (p == nullptr) {
        grabbedSlot_ = -1;
        dragOrder_ = -1;
        pressOnNode_ = false;
        return;
    }
    p->beginChangeGesture(); // host undo records one gesture per drag
    gestureOpen_ = true;
}

void SpectrumAnalyzer::dragNodeTo(float xPos, juce::Rectangle<float> bounds) {
    if (grabbedSlot_ < 0 || dragOrder_ < 0)
        return;
    auto* p = dynamic_cast<juce::AudioParameterFloat*>(
        apvts_.getParameter(params::ids::xoverHz(grabbedSlot_)));
    if (p == nullptr)
        return;
    // Fresh neighbours every move (message-thread atomic reads); the clamp
    // forbids crossing, so dragOrder_ stays valid for the whole gesture.
    // A topology change from elsewhere mid-drag bails safely instead.
    float fxs[5]{};
    const int m = params::orderedXoverFreqs(apvts_, fxs);
    if (dragOrder_ >= m)
        return;
    const double prev =
        (dragOrder_ > 0) ? (double)fxs[dragOrder_ - 1] : 0.0;
    const double next =
        (dragOrder_ < m - 1) ? (double)fxs[dragOrder_ + 1] : 0.0;
    const double clamped =
        dsp::dragClampHz(freqAtX(xPos, bounds), prev, next);
    // Step 4N18 footprint: intersect with the window keeping the minimum
    // footprint inside BOTH adjacent bands. Span from the OTHER nodes +
    // viewport only (never this node's own candidate — no feedback, no
    // retreating boundary); blocked drags resume by nearest-bound mapping.
    // Infeasible spans (external narrow states) keep the ratio clamp only.
    double f = clamped;
    const double plotW = (double)bounds.getWidth();
    if (plotW > 0.0) {
        const double spanLo = (dragOrder_ > 0)
            ? dsp::freqToNorm((double)fxs[dragOrder_ - 1]) * plotW
            : 0.0;
        const double spanHi = (dragOrder_ < m - 1)
            ? dsp::freqToNorm((double)fxs[dragOrder_ + 1]) * plotW
            : plotW;
        const auto win = dsp::footprintWindowHz(spanLo, spanHi, plotW);
        if (win.feasible)
            f = juce::jlimit(win.loHz, win.hiHz, clamped);
    }
    const auto& r = p->getNormalisableRange();
    // Mouse-event rate IS the coalescing (standard JUCE drag pattern):
    // the DSP slew limiter (10 oct/s) + blend keep audio click-free.
    p->setValueNotifyingHost(
        r.convertTo0to1(juce::jlimit(r.start, r.end, (float)f)));
}

void SpectrumAnalyzer::dragOrderIndexTo(int orderIndex, float xPos) {
    // Test seam (Step 4N18): drives the exact node-drag commit path
    // headless (slot resolution + both clamps + param write, no gesture),
    // bypassing only the peer-gated marker cache that mouseDown would
    // normally fill. Slot resolution mirrors mouseDown via the same live
    // helper; state cleared afterwards like mouseUp.
    const int slot = params::xoverSlotForOrderIndex(apvts_, orderIndex);
    if (slot < 0)
        return;
    grabbedSlot_ = slot;
    dragOrder_ = orderIndex;
    pressOnNode_ = true;
    dragNodeTo(xPos, getLocalBounds().toFloat());
    grabbedSlot_ = -1;
    dragOrder_ = -1;
    pressOnNode_ = false;
}

void SpectrumAnalyzer::endNodeDrag() {
    if (gestureOpen_ && grabbedSlot_ >= 0)
        if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
                apvts_.getParameter(params::ids::xoverHz(grabbedSlot_))))
            p->endChangeGesture();
    gestureOpen_ = false;
    grabbedSlot_ = -1;
    dragOrder_ = -1;
}

TransientBox* SpectrumAnalyzer::laneDragTarget() {
    // Validate against the live topology: the box pointer is only
    // COMPARED (never dereferenced before this), so a topology rebuild
    // mid-gesture neutralizes the drag instead of dangling.
    if (laneDrag_ == nullptr)
        return nullptr;
    auto* area = findParentComponentOfClass<BandArea>();
    if (area == nullptr)
        return nullptr;
    for (int i = 0; i < area->stripCount(); ++i) {
        auto* s = area->strip(i);
        if (s == nullptr)
            continue;
        if (laneDrag_ == &s->attackBox() || laneDrag_ == &s->sustainBox())
            return laneDrag_;
    }
    return nullptr;
}

void SpectrumAnalyzer::mouseDrag(const juce::MouseEvent& e) {
    if (laneDrag_ != nullptr) {
        // Step 4N20: forward background-initiated lane drags through the
        // lane's own path (screen-space, same commit code).
        if (auto* box = laneDragTarget())
            box->updateExternalDrag(e.getScreenPosition());
        else
            laneDrag_ = nullptr; // owner rebuilt mid-gesture
        return;
    }
    if (!pressLeft_ || !pressOnNode_ || grabbedSlot_ < 0)
        return;
    if (!gestureOpen_) {
        if (std::abs(e.x - pressX_) <= kClickSlopPx
            && std::abs(e.y - pressY_) <= kClickSlopPx)
            return; // still a potential click
        beginNodeDrag();
        if (!gestureOpen_)
            return;
    }
    dragNodeTo((float)e.x, getLocalBounds().toFloat());
}

void SpectrumAnalyzer::mouseUp(const juce::MouseEvent& e) {
    if (!pressLeft_) {
        pressOnNode_ = false;
        return;
    }
    pressLeft_ = false;
    if (laneDrag_ != nullptr) {
        // Step 4N20: close the forwarded lane gesture (validated; a lane
        // rebuilt mid-gesture already ended its gesture via cancelDrag).
        if (auto* box = laneDragTarget())
            box->endExternalDrag();
        laneDrag_ = nullptr;
        pressOnNode_ = false;
        grabbedSlot_ = -1;
        dragOrder_ = -1;
        return;
    }
    if (gestureOpen_) {
        endNodeDrag(); // a drag happened: no click interpretation
    } else if (pressOnNode_) {
        // Node press without drag: no-op (double-click handles remove).
    } else if (std::abs(e.x - pressX_) <= kClickSlopPx
               && std::abs(e.y - pressY_) <= kClickSlopPx) {
        // Band click: toggle slot selection (editor state only).
        const int slot = bandAtX((float)e.x, getLocalBounds().toFloat());
        selectedBand_ = (selectedBand_ == slot) ? -1 : slot;
        gridDirty_ = true;
        repaint();
    }
    pressOnNode_ = false;
    grabbedSlot_ = -1;
    dragOrder_ = -1;
}

void SpectrumAnalyzer::mouseMove(const juce::MouseEvent& e) {
    const int hit = hitNode((float)e.x, getLocalBounds().toFloat());
    setMouseCursor(hit >= 0 ? juce::MouseCursor::LeftRightResizeCursor
                            : juce::MouseCursor::NormalCursor);
}

void SpectrumAnalyzer::mouseDoubleClick(const juce::MouseEvent& e) {
    if (!e.mods.isLeftButtonDown())
        return; // double-click fires on the second press (button down)
    // Step 4N16: expanded lane bodies overflow their fixed strip cards,
    // so JUCE delivers those points here (background) instead of to the
    // lane. The current body keeps priority over add/remove: run the
    // lane's existing reset action once and consume (return — no
    // fall-through, no redispatch into the newly exposed area). Live
    // geometry only: shrunk regions resume analyzer behavior below.
    // Events the owner routed elsewhere (buttons, lanes in-card, header,
    // footer) never reach this path — z-priority preserved.
    if (auto* area = findParentComponentOfClass<BandArea>()) {
        const auto at = area->getLocalPoint(this, e.getPosition());
        if (auto* box = area->transientBoxAt(at)) {
            box->mouseDoubleClick(e); // existing reset, body ignores coords
            return;
        }
    }
    const auto bounds = getLocalBounds().toFloat();
    const int hit = hitNode((float)e.x, bounds);
    if (hit >= 0) {
        // Remove ON the node via the existing helper (merge keeps LOWER).
        if (params::removeCrossoverNode(apvts_, hit)) {
            // Selection follows slot semantics: bands above the merged
            // slot shift left (the merged-away upper band joins below).
            if (selectedBand_ > hit)
                --selectedBand_;
            gridDirty_ = true;
            repaint();
        }
        return;
    }
    // Add on empty area via the existing insert helper (clamps into the
    // feasible window; infeasible/full-house returns false). 4N17: the
    // house is full at kMaxActiveXovers (capped count) — the fourth
    // crossover takes the existing deny path (no writes, no gesture).
    float fxs[5]{};
    const int m = params::orderedXoverFreqs(apvts_, fxs);
    const double want = freqAtX((float)e.x, bounds);
    if (m >= params::kMaxActiveXovers) {
        denyRelX_ =
            (bounds.getWidth() > 0.0f)
                ? ((float)e.x - bounds.getX()) / bounds.getWidth()
                : 0.5f;
        denyUntil_ = juce::Time::getMillisecondCounter() + 300;
        gridDirty_ = true;
        repaint();
        return;
    }
    int pos = m;
    for (int i = 0; i < m; ++i) {
        if ((double)fxs[i] > want) {
            pos = i;
            break;
        }
    }
    // Step 4N18: the new node must leave room for BOTH resulting cards.
    // Span from the neighbours at the insertion position (or plot edges);
    // deny (existing feedback, no writes) when even the minimum
    // footprints don't fit. Otherwise pre-clamp want into the footprint
    // window so the helper's ratio clamp starts from a feasible candidate
    // (a ratio clamp can still shave below it in edge cases — layout
    // containment backstops that without overlap or node moves).
    double wantF = want;
    {
        const double plotW = (double)bounds.getWidth();
        if (plotW > 0.0) {
            const double spanLo = (pos > 0)
                ? dsp::freqToNorm((double)fxs[pos - 1]) * plotW
                : 0.0;
            const double spanHi = (pos < m)
                ? dsp::freqToNorm((double)fxs[pos]) * plotW
                : plotW;
            const auto win = dsp::footprintWindowHz(spanLo, spanHi, plotW);
            if (!win.feasible) {
                denyRelX_ = ((float)e.x - bounds.getX()) / plotW;
                denyUntil_ = juce::Time::getMillisecondCounter() + 300;
                gridDirty_ = true;
                repaint();
                return;
            }
            wantF = juce::jlimit(win.loHz, win.hiHz, want);
        }
    }
    if (params::insertCrossoverNode(apvts_, (float)wantF)) {
        // Selection follows slot semantics: bands above the insertion
        // point shift right (the split band keeps its lower slot).
        if (selectedBand_ > pos)
            ++selectedBand_;
        gridDirty_ = true;
        repaint();
    } else {
        denyRelX_ =
            (bounds.getWidth() > 0.0f)
                ? ((float)e.x - bounds.getX()) / bounds.getWidth()
                : 0.5f;
        denyUntil_ = juce::Time::getMillisecondCounter() + 300;
        gridDirty_ = true;
        repaint();
    }
}

void SpectrumAnalyzer::timerCallback() {
    if (!isShowing()) {
        // Hidden: no snapshot, no repaint, worker asleep — zero analysis
        // cost. The timer itself stays alive as a cheap watchdog tick.
        engine_.setRunning(false);
        return;
    }
    engine_.setRunning(true); // idempotent; heals a missed visibilityChanged
    pollXoverOverlay();
    DisplayFrame f;
    if (engine_.pullSnapshot(f)) {
        frame_ = f;
        hasFrame_ = true;
        rebuildCurve(getLocalBounds().toFloat());
        repaint();
    } else if (gridDirty_) {
        repaint(); // overlay moved with no fresh frame (e.g. nodes edited
                   // while silent): refresh the cached grid promptly
    }
}

void SpectrumAnalyzer::resized() {
    gridDirty_ = true;
    if (hasFrame_) rebuildCurve(getLocalBounds().toFloat());
}

void SpectrumAnalyzer::paintGrid(juce::Graphics& g, juce::Rectangle<float> bounds) {
    // Fullscreen — edges coincide with plugin window, no rounded container, no margins.
    g.setColour(Theme::surface0());
    g.fillRect(bounds);

    // border — keep subtle
    g.setColour(Theme::grid());
    g.drawRect(bounds, 0.8f);

    // Step 4H centralised mapping: identical helper as the curve bins, so
    // grid, labels, curve and overlay share one log axis by construction.
    auto freqToX = [&](float freq) {
        const float norm = (float)dsp::freqToNorm((double)freq);
        return bounds.getX() + norm * bounds.getWidth();
    };

    // vertical grid — meaningful log-spaced frequencies. Step 4H: the
    // upper member of each labeled octave pair (200, 1000, 2000, 10000 —
    // each an octave above another labeled tick) draws bold.
    {
        const float labelH = 12.0f;
        const float gapAbove = 2.0f;
        const float unlabeled[] = {30,40,60,70,80,90, 300,400,600,700,800,900, 3000,4000,6000,7000,8000,9000};
        g.setColour(Theme::grid());
        for (float f : unlabeled) {
            float x = freqToX(f);
            g.fillRect(juce::Rectangle<float>(x, bounds.getY(), 0.5f, bounds.getHeight()));
        }
        const float labeled[] = {20,50,100,200,500,1000,2000,5000,10000,20000};
        for (float f : labeled) {
            const bool bold = (f == 200.0f || f == 1000.0f || f == 2000.0f
                               || f == 10000.0f);
            g.setColour(bold ? Theme::grid().withAlpha(0.85f) : Theme::grid());
            float x = freqToX(f);
            float h = bounds.getHeight();
            if (f != 20.0f && f != 20000.0f) h -= (labelH + gapAbove);
            g.fillRect(juce::Rectangle<float>(x, bounds.getY(), bold ? 1.0f : 0.5f, h));
        }
        g.setColour(Theme::grid());
    }
    // Horizontal grid + dB labels: exact 10 dB steps from Top to Bottom,
    // inclusive, using the same mapping as the curve (no hardcoded levels).
    const float gridSpan = juce::jmax(1.0f, topDb_ - bottomDb_);
    auto dbGridToY = [&](float db) {
        const float n = (topDb_ - db) / gridSpan;
        return bounds.getY() + juce::jlimit(0.0f, 1.0f, n) * bounds.getHeight();
    };
    const int gridTop = (int)std::lround(topDb_);
    const int gridBottom = (int)std::lround(bottomDb_);
    // Per-row line starts: each line begins 2px past its own number's glyphs
    // (same font as the labels) — the same proximity the vertical lines keep
    // to the freq labels. Left-aligned numbers vary in width ("-100" vs
    // "-30"), so a shared start X could hug only the widest one.
    const juce::Font dbFont(juce::FontOptions(14.0f));
    {
        g.setColour(Theme::grid());
        const float gap = 2.0f; // line-to-glyph gap, mirrors vertical gapAbove
        for (int db = gridTop; db >= gridBottom; db -= 10) {
            const float y = dbGridToY((float)db);
            const float glyphW = juce::GlyphArrangement::getStringWidth(dbFont, juce::String(db));
            const float startX = bounds.getX() + 4.0f + glyphW + gap;
            const float w = bounds.getRight() - startX;
            if (w > 0.0f)
                g.fillRect(juce::Rectangle<float>(startX, y, w, 0.5f));
        }
    }

    // freq labels — 10 labeled log positions, Xk formatting, base placement
    g.setColour(Theme::textDim().withAlpha(0.5f));
    g.setFont(juce::FontOptions(14.0f));
    {
        const float labeled[] = {20,50,100,200,500,1000,2000,5000,10000,20000};
        for (float f : labeled) {
            if (f == 20.0f) continue; // no "20" text: collides with the dB labels
            float x = freqToX(f);
            juce::String t = f >= 1000 ? juce::String((int)(f/1000)) + "k" : juce::String((int)f);
            juce::Rectangle<int> r;
            if (f == 20000.0f) {
                r = juce::Rectangle<int>((int)x - 34, (int)bounds.getBottom() - 12, 32, 12);
                g.drawText(t, r, juce::Justification::centredRight);
            } else {
                r = juce::Rectangle<int>((int)x - 16, (int)bounds.getBottom() - 12, 32, 12);
                g.drawText(t, r, juce::Justification::centred);
            }
        }
    }
    // dB labels — same style as freq labels, Top..Bottom step 10, inclusive.
    {
        g.setColour(Theme::textDim().withAlpha(0.5f));
        g.setFont(dbFont);
        for (int db = gridTop; db >= gridBottom; db -= 10) {
            const float y = dbGridToY((float)db);
            juce::String t = juce::String(db);
            juce::Rectangle<int> r((int)bounds.getX() + 4, (int)y - 6, 38, 12);
            if (r.getY() < (int)bounds.getY()) r.setY((int)bounds.getY());
            if (r.getBottom() > (int)bounds.getBottom()) r.setY((int)bounds.getBottom() - 12);
            g.drawText(t, r, juce::Justification::centredLeft);
        }
    }

    // Step 4H read-only crossover overlay (cached APVTS values, message
    // thread only; zero nodes => nothing beyond the spectrum). Band
    // regions get a whisper-quiet alternating shade (alpha 0.035 — chosen
    // over lines-only after judging the curve/fill/grid stack: the shade
    // reads as grouping without competing with the trace); markers stand
    // above with a subtle top label ("150", "2.5k"). Purely observational
    // — editing gestures are the next step, not this one.
    {
        float marks[5]{};
        int nMarks = 0;
        for (int n = 0; n < 5; ++n) {
            if (!xoverEn_[n])
                continue;
            const double f = (double)xoverHz_[n];
            if (f >= 20.0 && f <= 20000.0)
                marks[nMarks++] = (float)f;
        }
        if (nMarks > 0) {
            std::sort(marks, marks + nMarks);
            // Band shading first (under everything else in this block).
            // Step 4I: the selected sounding slot gets a clear-but-quiet
            // emphasis (alpha 0.10 vs the 0.035 alternating whisper).
            {
                float edges[7]{};
                edges[0] = 20.0f;
                for (int i = 0; i < nMarks; ++i)
                    edges[i + 1] = marks[i];
                edges[nMarks + 1] = 20000.0f;
                for (int i = 0; i <= nMarks; ++i) {
                    const bool sel = (i == selectedBand_);
                    const bool alt = (i % 2 == 0);
                    if (!sel && !alt)
                        continue;
                    // Step 4M2: the selected band region takes the band's
                    // own accent (node markers below keep the generic
                    // theme accent — regions only).
                    g.setColour(sel ? bandAccent(i).withAlpha(0.10f)
                                    : Theme::textDim().withAlpha(0.035f));
                    const float x0 = freqToX(edges[i]);
                    const float x1 = freqToX(edges[i + 1]);
                    if (x1 > x0)
                        g.fillRect(juce::Rectangle<float>(
                            x0, bounds.getY(), x1 - x0, bounds.getHeight()));
                }
            }
            g.setColour(Theme::accent().withAlpha(0.55f));
            g.setFont(juce::FontOptions(12.0f));
            for (int i = 0; i < nMarks; ++i) {
                const float x = freqToX(marks[i]);
                g.fillRect(juce::Rectangle<float>(x - 0.5f, bounds.getY(),
                                                  1.0f, bounds.getHeight()));
                const juce::String t =
                    juce::String(dsp::formatXoverLabelHz((double)marks[i]));
                const int tw = juce::jmax(24, (int)juce::GlyphArrangement::getStringWidth(
                                                       g.getCurrentFont(), t)
                                                 + 8);
                int lx = (int)x - tw / 2;
                if (lx < (int)bounds.getX())
                    lx = (int)bounds.getX();
                if (lx + tw > (int)bounds.getRight())
                    lx = (int)bounds.getRight() - tw;
                g.drawText(t, juce::Rectangle<int>(lx, (int)bounds.getY() + 2,
                                                   tw, 14),
                           juce::Justification::centred);
            }
        }
        // Step 4I add-refused cue: brief hollow tick where the user
        // double-clicked (full house / infeasible position). Timer-expired.
        if (denyRelX_ >= 0.0f && bounds.getWidth() > 0.0f) {
            const float x = bounds.getX() + denyRelX_ * bounds.getWidth();
            g.setColour(Theme::accent().withAlpha(0.45f));
            g.drawEllipse(juce::Rectangle<float>(x - 6.0f, bounds.getY() + 18.0f,
                                                 12.0f, 12.0f),
                          1.0f);
        }
    }
}

void SpectrumAnalyzer::rebuildCurve(juce::Rectangle<float> bounds) {
    curvePath_.clear();
    fillPath_.clear();
    hasCurve_ = false;
    if (!hasFrame_ || !frame_.hasSignal || bounds.getWidth() < 1.0f) return;
    const float span = topDb_ - bottomDb_;
    if (!(span > 0.0f)) return;

    // Display mapping, shared with grid/labels/fill: normalizedY gives 0 at
    // Top and 1 at Bottom; values outside clip to the plot edges.
    auto dbToY = [&](float db) {
        const float n = (topDb_ - db) / span;
        return bounds.getY() + juce::jlimit(0.0f, 1.0f, n) * bounds.getHeight();
    };
    // +1 above Top, 0 inside, -1 below Bottom.
    auto classify = [&](float db) {
        return (db > topDb_) ? 1 : ((db < bottomDb_) ? -1 : 0);
    };

    // Per-pixel stroke: bins are aggregated per screen column (max dB wins),
    // so the trace is continuous with no bin-quantization steps. Bins with
    // no contributing FFT bins break the path and are never rendered.
    // Segments whose endpoints are both outside the SAME side are omitted,
    // so narrow windows never show artificial lines along the plot edge;
    // each fill subpath drops vertically to the bottom (no diagonal tail).
    const float x0 = bounds.getX();
    const float w = bounds.getWidth();
    bool penDown = false;
    bool any = false;
    int curCol = -1;
    float bestDb = 0.0f; // loudest in the pending column
    float subFirstX = x0, lastX = x0;
    int prevCls = 0;
    bool havePrev = false;
    const auto colX = [&](int col) {
        return x0 + juce::jlimit(0.0f, w - 1.0f, (float)col);
    };
    const auto startSub = [&](float x, float y) {
        curvePath_.startNewSubPath(x, y);
        fillPath_.startNewSubPath(x, y);
        penDown = true;
        subFirstX = x;
        lastX = x;
        any = true;
    };
    const auto lineSub = [&](float x, float y) {
        curvePath_.lineTo(x, y);
        fillPath_.lineTo(x, y);
        lastX = x;
    };
    const auto endSub = [&] {
        if (!penDown) return;
        fillPath_.lineTo(lastX, bounds.getBottom());
        fillPath_.lineTo(subFirstX, bounds.getBottom());
        fillPath_.closeSubPath();
        penDown = false;
    };
    const auto emitCol = [&](int col, float db) {
        const float x = colX(col);
        const float y = dbToY(db);
        if (!penDown) startSub(x, y);
        else lineSub(x, y);
    };
    for (int b = 0; b < kDisplayBins; ++b) {
        if (frame_.empty[(std::size_t)b]) {
            if (curCol >= 0) {
                emitCol(curCol, bestDb);
                prevCls = classify(bestDb);
                havePrev = true;
                curCol = -1;
            }
            endSub(); // break: empty bins are never rendered
            havePrev = false;
            continue;
        }
        const float db = frame_.db[(std::size_t)b];
        int col = (int)(binNorm_[(std::size_t)b] * w);
        if (col < 0) col = 0;
        if (col > (int)w) col = (int)w;
        if (curCol < 0) {
            curCol = col;
            bestDb = db;
        } else if (col == curCol) {
            if (db > bestDb) bestDb = db;
        } else {
            const int cCls = classify(bestDb);
            if (penDown && havePrev && prevCls == cCls && cCls != 0) {
                // Both outside the same side: omit the segment, but anchor
                // the next subpath at the clipped edge so re-entry connects.
                endSub();
                startSub(colX(curCol), dbToY(bestDb));
            } else {
                emitCol(curCol, bestDb);
            }
            prevCls = cCls;
            havePrev = true;
            curCol = col;
            bestDb = db;
        }
    }
    if (curCol >= 0) {
        const int cCls = classify(bestDb);
        if (penDown && havePrev && prevCls == cCls && cCls != 0) {
            endSub();
            startSub(colX(curCol), dbToY(bestDb));
            endSub();
        } else {
            emitCol(curCol, bestDb);
        }
    }
    endSub();
    hasCurve_ = any;
}

void SpectrumAnalyzer::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    if (bounds.isEmpty()) return;
    if (gridDirty_ || !gridImage_.isValid()
        || gridImage_.getWidth() != getWidth() || gridImage_.getHeight() != getHeight()) {
        gridImage_ = juce::Image(juce::Image::ARGB, juce::jmax(1, getWidth()),
                                 juce::jmax(1, getHeight()), true);
        juce::Graphics gi(gridImage_);
        paintGrid(gi, juce::Rectangle<float>(0.0f, 0.0f, (float)gridImage_.getWidth(),
                                             (float)gridImage_.getHeight()));
        gridDirty_ = false;
    }
    g.drawImageAt(gridImage_, 0, 0);
    // If no signal, hide the curve entirely (labels/grid stay for context).
    if (hasCurve_ && hasFrame_ && frame_.hasSignal) {
        juce::Colour fillCol = Theme::spectrumFill().withAlpha(0.18f);
        g.setColour(fillCol);
        g.fillPath(fillPath_);
        g.setColour(Theme::spectrumLine().withAlpha(0.85f));
        g.strokePath(curvePath_, juce::PathStrokeType(1.2f));
    }
}

} // namespace accent::gui
