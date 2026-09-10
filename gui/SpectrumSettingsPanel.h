// SpectrumSettingsPanel.h — modal analyzer settings (dim overlay + card).
//
// Owned by the editor, hidden by default. Opened from the FooterBar settings
// (cog) button. Analyzer keeps running behind it. Closes on X, outside click,
// or Esc (focus is only grabbed while open, so DAW keys are unaffected).
#pragma once
#include <functional>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

class SpectrumSettingsOverlay final
    : public juce::Component,
      private juce::AudioProcessorValueTreeState::Listener {
public:
    explicit SpectrumSettingsOverlay(juce::AudioProcessorValueTreeState& apvts);
    ~SpectrumSettingsOverlay() override;

    SpectrumSettingsOverlay(const SpectrumSettingsOverlay&) = delete;
    SpectrumSettingsOverlay& operator=(const SpectrumSettingsOverlay&) = delete;

    void showPanel();
    void hidePanel();
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;

private:
    void parameterChanged(const juce::String& id, float) override;
    void updatePeakFallEnabled();

    juce::AudioProcessorValueTreeState& apvts_;
    juce::Rectangle<int> cardBounds_;

    juce::TextButton closeButton_{ "close" };
    juce::Label titleLabel_{ "title", "Spectrum" };
    juce::Label lfLabel_{ "lf", "LF size" };
    juce::Label hfLabel_{ "hf", "HF size" };
    juce::Label overlapLabel_{ "ov", "Overlap" };
    juce::Label windowLabel_{ "win", "Window" };
    juce::Label attackLabel_{ "atk", "Attack" };
    juce::Label releaseLabel_{ "rel", "Release" };
    juce::Label tiltLabel_{ "tilt", "Tilt" };
    juce::Label rangeLabel_{ "range", "Range" };
    juce::Label modeLabel_{ "mode", "Mode" };
    juce::Label fallLabel_{ "fall", "Peak fall" };
    juce::ComboBox lfBox_, hfBox_, overlapBox_, windowBox_;
    juce::ComboBox tiltBox_, rangeBox_, modeBox_;
    juce::Slider attackSlider_, releaseSlider_, fallSlider_;

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> lfAtt_, hfAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> overlapAtt_, windowAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> tiltAtt_, rangeAtt_, modeAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attackAtt_, releaseAtt_, fallAtt_;
};

} // namespace accent::gui
