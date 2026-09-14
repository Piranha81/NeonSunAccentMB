// SpectrumAnalyzer.cpp — engine-backed spectrum display.
//
// Display-only: a 30 Hz timer pulls the latest published DisplayFrame from
// the worker-thread engine and repaints. No audio data, ring access, FFT, or
// allocation happens here (or on the audio thread).
#include "SpectrumAnalyzer.h"
#include "AccentLookAndFeel.h"
#include "../plugin/AudioParameters.h"

#include <algorithm>
#include <cmath>

namespace accent::gui {

namespace {

// Display-bin center frequencies must match the engine merge tables:
// fc(b) = 20 * 1000^((b + 0.5) / 512). x positions use the same log mapping
// as the grid labels below (exactly 20 Hz..20 kHz across the width) so the
// curve always aligns with the frequency labels and ends at the right edge.
constexpr float kMapMinHz = 20.0f;
constexpr float kMapMaxHz = 20000.0f;

float binNorm(int b) noexcept {
    const double fc = 20.0 * std::pow(1000.0, ((double)b + 0.5) / (double)kDisplayBins);
    const double n = (std::log10(fc) - std::log10((double)kMapMinHz))
                   / (std::log10((double)kMapMaxHz) - std::log10((double)kMapMinHz));
    return (float)n;
}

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
    const int fftIdx = choiceIdx(apvts, params::ids::specFftSize, 2);
    const int fftSizes[] = { 2048, 4096, 8192, 16384 };
    s.fftSize = fftSizes[juce::jlimit(0, 3, fftIdx)];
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
    for (int b = 0; b < kDisplayBins; ++b)
        binNorm_[(std::size_t)b] = binNorm(b);
    static const juce::StringArray kSpecIds = {
        params::ids::specFftSize, params::ids::specSpeed, params::ids::specSmooth,
        params::ids::specTiltDb, params::ids::specTop, params::ids::specBottom,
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

void SpectrumAnalyzer::timerCallback() {
    if (!isShowing()) {
        // Hidden: no snapshot, no repaint, worker asleep — zero analysis
        // cost. The timer itself stays alive as a cheap watchdog tick.
        engine_.setRunning(false);
        return;
    }
    engine_.setRunning(true); // idempotent; heals a missed visibilityChanged
    DisplayFrame f;
    if (engine_.pullSnapshot(f)) {
        frame_ = f;
        hasFrame_ = true;
        rebuildCurve(getLocalBounds().toFloat());
        repaint();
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

    const float minFreq = 20.0f;
    const float maxFreq = 20000.0f;
    const float logMin = std::log10(minFreq);
    const float logMax = std::log10(maxFreq);
    const float logRange = logMax - logMin;

    auto freqToX = [&](float freq) {
        float logF = std::log10(juce::jlimit(minFreq, maxFreq, freq));
        float norm = (logF - logMin) / logRange;
        return bounds.getX() + norm * bounds.getWidth();
    };

    // vertical grid — meaningful log-spaced frequencies, all same style
    {
        g.setColour(Theme::grid());
        const float labelH = 12.0f;
        const float gapAbove = 2.0f;
        const float unlabeled[] = {30,40,60,70,80,90, 300,400,600,700,800,900, 3000,4000,6000,7000,8000,9000};
        for (float f : unlabeled) {
            float x = freqToX(f);
            g.fillRect(juce::Rectangle<float>(x, bounds.getY(), 0.5f, bounds.getHeight()));
        }
        const float labeled[] = {20,50,100,200,500,1000,2000,5000,10000,20000};
        for (float f : labeled) {
            float x = freqToX(f);
            float h = bounds.getHeight();
            if (f != 20.0f && f != 20000.0f) h -= (labelH + gapAbove);
            g.fillRect(juce::Rectangle<float>(x, bounds.getY(), 0.5f, h));
        }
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
    const juce::Font dbFont(juce::FontOptions(15.0f));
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
    g.setFont(juce::FontOptions(15.0f));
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
