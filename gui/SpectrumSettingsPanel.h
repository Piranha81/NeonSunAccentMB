// SpectrumSettingsPanel.h — modal analyzer settings (dim overlay + card).
//
// Owned by the editor, hidden by default. Opened from the FooterBar settings
// (cog) button. Analyzer keeps running behind it. Closes on X, outside click,
// or Esc (focus is only grabbed while open, so DAW keys are unaffected).
// Panel v2: exactly five controls (FFT size, Speed, Smoothing, Tilt, Range),
// all bound to non-automatable APVTS params; everything else is an internal
// engine constant (Hann, 75 % overlap, 10 ms attack, HF 1024, Live, 400 Hz).
#pragma once
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

class SpectrumSettingsOverlay final : public juce::Component {
public:
    explicit SpectrumSettingsOverlay(juce::AudioProcessorValueTreeState& apvts);

    SpectrumSettingsOverlay(const SpectrumSettingsOverlay&) = delete;
    SpectrumSettingsOverlay& operator=(const SpectrumSettingsOverlay&) = delete;

    void showPanel();
    void hidePanel();
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;

private:
    juce::Rectangle<int> cardBounds_;

    juce::TextButton closeButton_{ "close" };
    juce::Label titleLabel_{ "title", "Spectrum" };
    juce::Label fftLabel_{ "fft", "FFT size" };
    juce::Label speedLabel_{ "spd", "Speed" };
    juce::Label smoothLabel_{ "sm", "Smoothing" };
    juce::Label tiltLabel_{ "tilt", "Tilt" };
    juce::Label rangeLabel_{ "range", "Range" };
    juce::ComboBox fftBox_, smoothBox_, tiltBox_, rangeBox_;
    juce::Slider speedSlider_;

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> fftAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> speedAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> smoothAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> tiltAtt_, rangeAtt_;
};

} // namespace accent::gui
