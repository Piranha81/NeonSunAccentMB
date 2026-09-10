// BandArea.cpp
#include "BandArea.h"
#include "AccentLookAndFeel.h"
#include "SpectrumAnalyzer.h"
#include "TransientBox.h"

namespace accent::gui {

BandArea::BandArea(juce::AudioProcessorValueTreeState& apvts, plugin::SharedState& shared)
    : apvts_(apvts), shared_(shared) {
    spectrum_ = std::make_unique<SpectrumAnalyzer>(apvts_, shared_);
    addAndMakeVisible(*spectrum_);

    attackBox_ = std::make_unique<TransientBox>(apvts_, shared_, TransientBox::Kind::Attack);
    sustainBox_ = std::make_unique<TransientBox>(apvts_, shared_, TransientBox::Kind::Sustain);
    addAndMakeVisible(*attackBox_);
    addAndMakeVisible(*sustainBox_);

    setOpaque(false);
    startTimerHz(30);
}

BandArea::~BandArea() { stopTimer(); }

void BandArea::resized() {
    auto b = getLocalBounds();
    spectrum_->setBounds(b);
    // two boxes side-by-side centered — symmetrical, identical, ~1/3 height calculated in code.
    // Neutral/default geometry only; per-box expansion from user param is applied immediately
    // inside setNeutralBounds()->updateGeometry() (no timers/smoothing).
    const int boxW = juce::jlimit(132, 216, getWidth() / 5);
    const int prevH = juce::jlimit(192, 312, getHeight() - 60);
    const int boxH = juce::jlimit(64, 104, prevH / 3);
    const int gap = 6;
    int totalW = boxW * 2 + gap;
    int x0 = (getWidth() - totalW) / 2;
    int y0 = (getHeight() - boxH) / 2;
    attackBox_->setNeutralBounds(juce::Rectangle<int>(x0, y0, boxW, boxH));
    sustainBox_->setNeutralBounds(juce::Rectangle<int>(x0 + boxW + gap, y0, boxW, boxH));
}

void BandArea::paint(juce::Graphics& g) {
    // Fullscreen main section — edges flush with plugin window, no rounded container.
    // SpectrumAnalyzer now owns the background (surface0). Keep BandArea itself transparent
    // so the spectrum shows through edge-to-edge.
    juce::ignoreUnused(g);
}

void BandArea::paintOverChildren(juce::Graphics& g) {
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
    // repaint boxes for meter
    attackBox_->repaint();
    sustainBox_->repaint();
}

} // namespace accent::gui
