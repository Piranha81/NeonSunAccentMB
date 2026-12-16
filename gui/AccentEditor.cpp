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
    veil_ = std::make_unique<BypassVeil>(apvts_);
    hoverTooltip_ = std::make_unique<HoverTooltip>();
    settingsOverlay_ = std::make_unique<SpectrumSettingsOverlay>(apvts_);
    // Step 4N6: single editor-owned hover presenter for setTooltip()
    // controls (default 700 ms delay). One instance for the whole editor
    // (never per strip); member-owned so it dies with the editor, hiding
    // any live tip. Desktop-parented (not an editor child): avoids any
    // child-teardown interplay and lets tips overflow editor edges.
    // Serves present and future controls alike (strip icons, Bypass).
    tooltipWindow_ = std::make_unique<juce::TooltipWindow>(nullptr);

    footer_->onSettingsClicked = [this] {
        if (settingsOverlay_) settingsOverlay_->showPanel();
    };

    addAndMakeVisible(*bandArea_);
    addAndMakeVisible(*header_);
    addAndMakeVisible(*footer_);
    addAndMakeVisible(*veil_); // above lanes/header/footer, below hover + settings
    addChildComponent(*hoverTooltip_); // on top, initially hidden
    addChildComponent(*settingsOverlay_); // modal, on top of everything

    // Step 4M4: direct -10% heights (widths untouched): default 680->612,
    // min 600->540, max 1080->972.
    setResizable(true, true);
    setResizeLimits(800, 540, 1920, 972);
    setSize(1000, 612);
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
    const int headerH = 49; // 4M4: 54->49 (content fits: 37 px logo + subtitle)
    header_->setBounds(0, 0, headerW, headerH);

    // Controls box flush bottom+right — hard-coded literals (no scaling expr)
    const int footerW = 213; // was 250 -> 213 for 30 pct less right empty (36 -> 25)
    const int footerH = 58; // 4M4: 64->58 (children 52/36 fit; knobY recentres)
    const int fx = getWidth() - footerW;
    const int fy = getHeight() - footerH;
    footer_->setBounds(fx, fy, footerW, footerH);
    veil_->setBounds(getLocalBounds()); // fullscreen: same bounds as the spectrum
    settingsOverlay_->setBounds(getLocalBounds());

    // Hover tooltip already positioned dynamically in showFor
}

} // namespace accent::gui
