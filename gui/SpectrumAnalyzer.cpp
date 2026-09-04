// SpectrumAnalyzer.cpp
#include "SpectrumAnalyzer.h"
#include "AccentLookAndFeel.h"
#include <algorithm>
#include <cmath>

namespace accent::gui {

SpectrumAnalyzer::SpectrumAnalyzer(plugin::SharedState& shared) : shared_(shared) {
    magnitudes_.fill(-100.0f);
    smoothed_.fill(-100.0f);
    startTimerHz(30);
}

void SpectrumAnalyzer::resized() {}

void SpectrumAnalyzer::pushSamples() {
    if (!shared_.spectrum) return;
    const int want = 512;
    std::array<float, 512> tmp{};
    std::size_t avail = shared_.spectrum->available();
    while (avail >= (std::size_t)want) {
        std::size_t n = shared_.spectrum->read(tmp.data(), want);
        avail -= n;
        for (std::size_t i = 0; i < n; ++i) {
            fifo_[fifoPos_] = tmp[i];
            if (++fifoPos_ == kFftSize) {
                // prepare FFT
                std::copy(fifo_.begin(), fifo_.end(), fftData_.begin());
                // apply window
                window_.multiplyWithWindowingTable(fftData_.data(), kFftSize);
                fft_.performFrequencyOnlyForwardTransform(fftData_.data());
                for (int j = 0; j < kFftSize / 2; ++j) {
                    float v = fftData_[j];
                    float mag = v / (float)kFftSize;
                    float db = juce::Decibels::gainToDecibels(mag + 1e-9f);
                    db = juce::jlimit(-100.0f, 0.0f, db);
                    smoothed_[j] = 0.7f * smoothed_[j] + 0.3f * db;
                    magnitudes_[j] = smoothed_[j];
                }
                // Best-quality hasSignal detection for hiding baseline when silent
                {
                    float peak = -100.0f;
                    for (int j = 1; j < kFftSize / 2; ++j) peak = juce::jmax(peak, magnitudes_[j]);
                    if (peak > kSilenceThresholdDb) {
                        hasSignal_ = true;
                        silenceCounter_ = 0;
                    } else {
                        if (++silenceCounter_ > kSilenceFramesToHide) hasSignal_ = false;
                    }
                }
                fifoPos_ = 0;
                nextFFTBlockReady_ = true;
            }
        }
    }
}

void SpectrumAnalyzer::timerCallback() {
    pushSamples();
    bool needsRepaint = false;
    if (nextFFTBlockReady_) {
        nextFFTBlockReady_ = false;
        needsRepaint = true;
    } else if (fifoPos_ > 0) {
        for (auto& s : smoothed_) s = std::max(-100.0f, s - 0.5f);
        // Update hasSignal while decaying
        float peak = -100.0f;
        for (int j = 1; j < kFftSize / 2; ++j) peak = juce::jmax(peak, smoothed_[j]);
        if (peak > kSilenceThresholdDb) { hasSignal_ = true; silenceCounter_ = 0; }
        else if (++silenceCounter_ > kSilenceFramesToHide) hasSignal_ = false;
        needsRepaint = true;
    } else {
        // No fifo progress, still decay hasSignal
        if (hasSignal_) {
            float peak = -100.0f;
            for (int j = 1; j < kFftSize / 2; ++j) peak = juce::jmax(peak, smoothed_[j]);
            if (peak <= kSilenceThresholdDb && ++silenceCounter_ > kSilenceFramesToHide) {
                hasSignal_ = false;
                needsRepaint = true;
            }
        }
    }
    if (needsRepaint) repaint();
}

void SpectrumAnalyzer::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    // Fullscreen — edges coincide with plugin window, no rounded container, no margins.
    g.setColour(Theme::surface0());
    g.fillRect(bounds);

    // border — keep subtle
    g.setColour(Theme::grid());
    g.drawRect(bounds, 0.8f);

    const float sampleRate = 48000.0f;
    const float minFreq = 20.0f;
    const float maxFreq = sampleRate * 0.5f;
    const float logMin = std::log10(minFreq);
    const float logMax = std::log10(maxFreq);
    const float logRange = logMax - logMin;

    auto freqToX = [&](float freq) {
        float logF = std::log10(juce::jlimit(minFreq, maxFreq, freq));
        float norm = (logF - logMin) / logRange;
        return bounds.getX() + norm * bounds.getWidth();
    };
    auto dbToY = [&](float db) {
        float norm = (db + 100.0f) / 100.0f;
        return bounds.getBottom() - norm * bounds.getHeight();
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

    // If no signal, hide the lighter line entirely (no baseline at -100)
    if (!hasSignal_) {
        // Still draw freq labels for context, but no spectrum line/fill
    } else {
        // spectrum path — log frequency 20..Nyquist, left-flush, no low-freq ramp
        juce::Path path;
        juce::Path fillPath;
        bool first = true;
        float firstY = bounds.getBottom();

        // Best-quality left-flush: start exactly at left bound (20Hz) with first valid magnitude,
        // not at 0Hz bottom. Find first valid bin to seed firstY.
        int firstValid = -1;
        for (int i = 1; i < kFftSize / 2; ++i) {
            float freq = (float)i * sampleRate / (float)kFftSize;
            if (freq < minFreq || freq > maxFreq) continue;
            firstValid = i;
            firstY = juce::jlimit(bounds.getY(), bounds.getBottom(), dbToY(magnitudes_[i]));
            break;
        }
        if (firstValid != -1) {
            // Start at left edge with first valid Y — horizontal, no diagonal ramp from bottom
            path.startNewSubPath(bounds.getX(), firstY);
            first = false;
            for (int i = firstValid; i < kFftSize / 2; ++i) {
                float freq = (float)i * sampleRate / (float)kFftSize;
                if (freq < minFreq || freq > maxFreq) continue;
                // Skip the firstValid already used as start, line to subsequent points
                if (i == firstValid) continue;
                float x = freqToX(freq);
                float y = juce::jlimit(bounds.getY(), bounds.getBottom(), dbToY(magnitudes_[i]));
                path.lineTo(x, y);
            }
        }
        if (!first) {
            // Fill under curve — left edge vertical at firstY, not diagonal from bottom
            fillPath = path;
            fillPath.lineTo(bounds.getRight(), bounds.getBottom());
            fillPath.lineTo(bounds.getX(), bounds.getBottom());
            fillPath.lineTo(bounds.getX(), firstY);
            fillPath.closeSubPath();

            juce::Colour fillCol = Theme::spectrumFill().withAlpha(0.18f);
            g.setColour(fillCol);
            g.fillPath(fillPath);
            g.setColour(Theme::spectrumLine().withAlpha(0.85f));
            g.strokePath(path, juce::PathStrokeType(1.2f));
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

} // namespace accent::gui
