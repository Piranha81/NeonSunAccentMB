// AccentEditor.cpp
#include "AccentEditor.h"
#include "AccentLookAndFeel.h"
#include "HeaderBar.h"
#include "FooterBar.h"
#include "BandArea.h"
#include "HoverTooltip.h"
#include "SpectrumSettingsPanel.h"
#include "../plugin/PluginProcessor.h"

namespace accent::gui {

AccentEditor::AccentEditor(AudioProcessor& proc,
                           juce::AudioProcessorValueTreeState& apvts,
                           plugin::SharedState& shared)
    : juce::AudioProcessorEditor(proc), proc_(proc), apvts_(apvts), shared_(shared) {
    laf_ = std::make_unique<AccentLookAndFeel>();
    setLookAndFeel(laf_.get());

    bandArea_ = std::make_unique<BandArea>(apvts_, shared_);
    header_ = std::make_unique<HeaderBar>();
    footer_ = std::make_unique<FooterBar>(apvts_);
    hoverTooltip_ = std::make_unique<HoverTooltip>();
    settingsOverlay_ = std::make_unique<SpectrumSettingsOverlay>(apvts_);

    footer_->onSettingsClicked = [this] {
        if (settingsOverlay_) settingsOverlay_->showPanel();
    };

    addAndMakeVisible(*bandArea_);
    addAndMakeVisible(*header_);
    addAndMakeVisible(*footer_);
    addChildComponent(*hoverTooltip_); // on top, initially hidden
    addChildComponent(*settingsOverlay_); // modal, on top of everything

    setResizable(true, true);
    setResizeLimits(800, 600, 1920, 1080);
    setSize(1000, 680);
}

void AccentEditor::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    // gradient background
    juce::ColourGradient grad(Theme::backgroundTop(), 0, 0, Theme::backgroundBottom(), 0, (float)getHeight(), false);
    g.setGradientFill(grad);
    g.fillRect(bounds);
}

void AccentEditor::resized() {
    // Main section fullscreen — edges flush with window (no margins)
    bandArea_->setBounds(getLocalBounds());

    // Title box flush top+left — restored previous width (compaction not needed)
    const int headerW = 242; // restored from 220
    const int headerH = 54;
    header_->setBounds(0, 0, headerW, headerH);

    // Controls box flush bottom+right — hard-coded literals (no scaling expr)
    const int footerW = 213; // was 250 -> 213 for 30 pct less right empty (36 -> 25)
    const int footerH = 64; // was 72 -> 64 with 40 pct margin reduction (10 -> 6)
    const int fx = getWidth() - footerW;
    const int fy = getHeight() - footerH;
    footer_->setBounds(fx, fy, footerW, footerH);
    settingsOverlay_->setBounds(getLocalBounds());

    // Hover tooltip already positioned dynamically in showFor
}

} // namespace accent::gui
