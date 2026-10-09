// SpectrumSettingsPanel.h — modal analyzer settings (dim overlay + card).
//
// Owned by the editor, hidden by default. Opened from the FooterBar settings
// (cog) button — that pre-existing open/close mechanism is the panel's
// collapse behaviour (no separate always-visible strip was needed). Analyzer
// keeps running behind it. Closes on X, outside click, or Esc (focus is only
// grabbed while open, so DAW keys are unaffected).
// Compact order: FFT Size, Average Time, Smoothing, Tilt, Range group
// (Top/Bottom), Overlap, Window, Lookahead, Reset. No implementation
// details exposed.
// Step 4K: Overlap/Window combos surface the dormant 4H params; the
// Lookahead toggle surfaces lookahead_enabled. All attachments are static
// (constructed once, never rebound — no 4J detach-first dance needed).
// Lookahead is a processing/latency setting, not analyzer display: it rides
// in this card only to avoid a second panel, and Reset does NOT touch it.
#pragma once
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

// Lookahead on/off switch (Step 4N7): panel-local visual over the standard
// ToggleButton (no global ToggleButton restyle). Compact track + thumb
// with visibly distinct positions; state, polarity, and attachment are
// untouched (still a plain toggle underneath). Public for tests.
class LookaheadSwitch final : public juce::ToggleButton {
public:
    LookaheadSwitch();
    ~LookaheadSwitch() override = default;

    LookaheadSwitch(const LookaheadSwitch&) = delete;
    LookaheadSwitch& operator=(const LookaheadSwitch&) = delete;

protected:
    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted,
                     bool shouldDrawButtonAsDown) override;
};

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
    // Reset only the analyzer params (Step 4H: eight incl. overlap +
    // window) to their layout defaults via setValueNotifyingHost
    // (no UndoManager in this plugin). Attachments, engine, and saved DAW
    // state all follow immediately.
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
    juce::Label overlapLabel_{ "ovl", "Overlap" };
    juce::Label windowLabel_{ "win", "Window" };
    juce::Label lookaheadLabel_{ "lah", "Lookahead" };
    juce::ComboBox fftBox_, smoothBox_, tiltBox_, topBox_, bottomBox_;
    juce::ComboBox overlapBox_, windowBox_;
    juce::Slider speedSlider_;
    LookaheadSwitch lookaheadButton_;

    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> fftAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> speedAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> smoothAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> tiltAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> topAtt_, bottomAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> overlapAtt_, windowAtt_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> lookaheadAtt_;
};

} // namespace accent::gui
