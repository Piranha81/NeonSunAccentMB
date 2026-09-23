// CustomKnob.h — rotary knob for Mix / Output, APVTS-backed.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

class CustomKnob final : public juce::Component {
public:
    CustomKnob(juce::AudioProcessorValueTreeState& apvts,
               const juce::String& paramId,
               const juce::String& label,
               const juce::String& suffix = "");
    ~CustomKnob() override = default;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e,
                        const juce::MouseWheelDetails& wheel) override;

private:
    float getValue() const;
    void setValue(float v);
    juce::String getDisplayText() const;

    juce::AudioProcessorValueTreeState& apvts_;
    juce::String paramId_;
    juce::String label_;
    juce::String suffix_;
    juce::RangedAudioParameter* param_ = nullptr;
    // Step 3E: last wheel event time (dedupes platform duplicate events so
    // one notch is exactly one step — same guard as juce::Slider).
    juce::Time lastWheelTime_;
    bool dragging_ = false;
    juce::Point<int> dragStart_;
    float valueAtDragStart_ = 0.0f;
};

} // namespace accent::gui
