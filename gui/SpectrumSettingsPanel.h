// SpectrumSettingsPanel.h — modal analyzer settings (dim overlay + card).
//
// Owned by the editor, hidden by default. Opened from the FooterBar settings
// (cog) button. Analyzer keeps running behind it. Closes on X, outside click,
// or Esc (focus is only grabbed while open, so DAW keys are unaffected).
// Compact order: FFT Size, Average Time, Smoothing, Tilt, Range group
// (Top/Bottom), Reset. No implementation details exposed.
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
    // Reset only the six analyzer params to their layout defaults via
    // setValueNotifyingHost (no UndoManager in this plugin). Attachments,
    // engine, and saved DAW state all follow immediately.
    void resetAnalyzerSettings();

    juce::AudioProcessorValueTreeState& apvts_;
    juce::Rectangle<int> cardBounds_;

    juce::TextButton closeButton_{ "close" };
    juce::TextButton resetButton_{ "reset" };
    juce::Label titleLabel_{ "title", "Spectrum" };
    juce::Label fftLabel_{ "fft", "FFT Size" };
    juce::Label speedLabel_{ "spd", "Average Time" };
    juce::Label smoothLabel_{ "sm", "Smoothing" };
    juce::Label tiltLabel_{ "tilt", "Tilt" };
    juce::Label rangeLabel_{ "rng", "Range" };
    juce::Label topLabel_{ "top", "Top" };
    juce::Label bottomLabel_{ "bot", "Bottom" };
    juce::ComboBox fftBox_, smoothBox_, tiltBox_, topBox_, bottomBox_;
    juce::Slider speedSlider_;

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> fftAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> speedAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> smoothAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> tiltAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> topAtt_, bottomAtt_;
};

} // namespace accent::gui
