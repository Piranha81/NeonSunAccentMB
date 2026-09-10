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
AnalyzerSettings readAnalyzerSettings(juce::AudioProcessorValueTreeState& apvts) {
    AnalyzerSettings s;
    auto choice = [&](const juce::String& id, int fallback) {
        if (auto* p = dynamic_cast<juce::AudioParameterChoice*>(apvts.getParameter(id)))
            return p->getIndex();
        return fallback;
    };
    auto value = [&](const juce::String& id, float fallback) {
        if (auto* v = apvts.getRawParameterValue(id))
            return v->load();
        return fallback;
    };
    const int fftIdx = choice(params::ids::specFftSize, 2);
    const int fftSizes[] = { 2048, 4096, 8192, 16384 };
    s.fftSize = fftSizes[juce::jlimit(0, 3, fftIdx)];
    s.speedMs = value(params::ids::specSpeed, 300.0f);
    const float smooths[] = { 0.0f, 1.0f / 12.0f, 1.0f / 6.0f, 1.0f / 3.0f, 1.0f };
    s.smoothOct = smooths[juce::jlimit(0, 4, choice(params::ids::specSmooth, 0))];
    const float tilts[] = { 0.0f, 3.0f, 4.5f, 6.0f };
    s.tiltDbPerOct = tilts[juce::jlimit(0, 3, choice(params::ids::specTiltDb, 2))];
    const int rangeIdx = choice(params::ids::specRange, 1);
    s.rangeDb = (rangeIdx == 0) ? 60 : ((rangeIdx == 2) ? 120 : 90);
    return s;
}

} // namespace

SpectrumAnalyzer::SpectrumAnalyzer(juce::AudioProcessorValueTreeState& apvts,
                                   plugin::SharedState& shared)
    : apvts_(apvts), engine_(shared) {
    for (int b = 0; b < kDisplayBins; ++b)
        binNorm_[(std::size_t)b] = binNorm(b);
    static const juce::StringArray kSpecIds = {
        params::ids::specFftSize, params::ids::specSpeed, params::ids::specSmooth,
        params::ids::specTiltDb, params::ids::specRange,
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
        params::ids::specTiltDb, params::ids::specRange,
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
    rangeDb_ = s.rangeDb;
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
    // horizontal grid — dB scale 0 top to -140 bottom, every 10 dB, same style, starts after numeric label
    {
        g.setColour(Theme::grid());
        auto dbGridToY = [&](float db) {
            float norm = (db + 140.0f) / 140.0f;
            return bounds.getBottom() - norm * bounds.getHeight();
        };
        const int labelW = 32;
        const int gap = 4;
        for (int db = 0; db >= -140; db -= 10) {
            float y = dbGridToY((float)db);
            float startX = bounds.getX();
            if (db != -140) startX = bounds.getX() + 4 + labelW + gap; // couple pixels gap after label
            float w = bounds.getRight() - startX;
            g.fillRect(juce::Rectangle<float>(startX, y, w, 0.5f));
        }
    }

    // freq labels — 10 labeled log positions, Xk formatting, base placement
    g.setColour(Theme::textDim().withAlpha(0.5f));
    g.setFont(juce::FontOptions(15.0f));
    {
        const float labeled[] = {20,50,100,200,500,1000,2000,5000,10000,20000};
        for (float f : labeled) {
            float x = freqToX(f);
            juce::String t = f >= 1000 ? juce::String((int)(f/1000)) + "k" : juce::String((int)f);
            juce::Rectangle<int> r;
            if (f == 20.0f) {
                r = juce::Rectangle<int>((int)x + 2, (int)bounds.getBottom() - 12, 32, 12);
                g.drawText(t, r, juce::Justification::centredLeft);
            } else if (f == 20000.0f) {
                r = juce::Rectangle<int>((int)x - 34, (int)bounds.getBottom() - 12, 32, 12);
                g.drawText(t, r, juce::Justification::centredRight);
            } else {
                r = juce::Rectangle<int>((int)x - 16, (int)bounds.getBottom() - 12, 32, 12);
                g.drawText(t, r, juce::Justification::centred);
            }
        }
    }
    // dB labels — same style as freq labels, numeric only, no -140, gap before grid line
    {
        g.setColour(Theme::textDim().withAlpha(0.5f));
        g.setFont(juce::FontOptions(15.0f));
        auto dbGridToY = [&](float db) {
            float norm = (db + 140.0f) / 140.0f;
            return bounds.getBottom() - norm * bounds.getHeight();
        };
        for (int db = 0; db >= -130; db -= 10) {
            float y = dbGridToY((float)db);
            juce::String t = juce::String(db);
            juce::Rectangle<int> r((int)bounds.getX() + 4, (int)y - 6, 32, 12);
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

    const float range = (float)juce::jmax(20, rangeDb_);
    auto dbToY = [&](float db) {
        const float c = juce::jlimit(-range, 0.0f, db);
        const float norm = (c + range) / range;
        return bounds.getBottom() - norm * bounds.getHeight();
    };

    // Per-pixel stroke: bins are aggregated per screen column (max dB wins),
    // so the trace is continuous with no bin-quantization steps. Bins with
    // no contributing FFT bins break the path and are never rendered.
    const float x0 = bounds.getX();
    const float w = bounds.getWidth();
    bool penDown = false;
    bool any = false;
    int curCol = -1;
    float bestY = 0.0f; // loudest (min y) in the pending column
    float firstX = x0, endX = x0;
    const auto drawColPoint = [&](int col, float y) {
        const float x = x0 + juce::jlimit(0.0f, w - 1.0f, (float)col);
        const float yc = juce::jlimit(bounds.getY(), bounds.getBottom(), y);
        if (!penDown) {
            curvePath_.startNewSubPath(x, yc);
            penDown = true;
            firstX = x;
        } else {
            curvePath_.lineTo(x, yc);
        }
        endX = x;
        any = true;
    };
    for (int b = 0; b < kDisplayBins; ++b) {
        if (frame_.empty[(std::size_t)b]) {
            if (curCol >= 0) {
                drawColPoint(curCol, bestY);
                curCol = -1;
            }
            penDown = false; // break: empty bins are never rendered
            continue;
        }
        const float y = dbToY(frame_.db[(std::size_t)b]);
        int col = (int)(binNorm_[(std::size_t)b] * w);
        if (col < 0) col = 0;
        if (col > (int)w) col = (int)w;
        if (curCol < 0) {
            curCol = col;
            bestY = y;
        } else if (col == curCol) {
            if (y < bestY) bestY = y;
        } else {
            drawColPoint(curCol, bestY);
            curCol = col;
            bestY = y;
        }
    }
    if (curCol >= 0) drawColPoint(curCol, bestY);
    if (!any) return;
    // Fill drops vertically at the last drawn point: no diagonal tail.
    fillPath_ = curvePath_;
    fillPath_.lineTo(endX, bounds.getBottom());
    fillPath_.lineTo(firstX, bounds.getBottom());
    fillPath_.closeSubPath();
    hasCurve_ = true;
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
