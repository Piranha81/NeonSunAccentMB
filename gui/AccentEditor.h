// AccentEditor.h — main AudioProcessorEditor, FAB-inspired layout.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent {
class AudioProcessor;
namespace plugin { struct SharedState; }
namespace gui {
class HeaderBar;
class FooterBar;
class BandArea;
class BypassVeil;
class AccentLookAndFeel;
class HoverTooltip;
class SpectrumSettingsOverlay;
}
}

namespace accent::gui {

class AccentEditor final : public juce::AudioProcessorEditor {
public:
    AccentEditor(AudioProcessor& proc,
                 juce::AudioProcessorValueTreeState& apvts,
                 plugin::SharedState& shared);
    ~AccentEditor() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;
    HoverTooltip* getHoverTooltip() const { return hoverTooltip_.get(); }
    // General hover presenter for setTooltip() controls (strip icons now,
    // Bypass later — any component with tooltip text is served; no
    // per-strip presenters). Exposed for tests.
    juce::TooltipWindow* getTooltipWindow() const noexcept { return tooltipWindow_.get(); }

private:
    AudioProcessor& proc_;
    juce::AudioProcessorValueTreeState& apvts_;
    plugin::SharedState& shared_;
    std::unique_ptr<AccentLookAndFeel> laf_;
    std::unique_ptr<HeaderBar> header_;
    std::unique_ptr<BandArea> bandArea_;
    std::unique_ptr<FooterBar> footer_;
    // Step 4N13: bypass veil — fullscreen, above lanes/header/footer,
    // below hover tips and the settings overlay (add order), mouse-transparent.
    std::unique_ptr<BypassVeil> veil_;
    std::unique_ptr<HoverTooltip> hoverTooltip_;
    std::unique_ptr<SpectrumSettingsOverlay> settingsOverlay_;
    std::unique_ptr<juce::TooltipWindow> tooltipWindow_;
};

} // namespace accent::gui
