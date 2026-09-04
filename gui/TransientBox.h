// TransientBox.h — A/S draggable box with meter, APVTS-backed.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../plugin/SharedState.h"

namespace accent::gui {

class TransientBox final : public juce::Component {
public:
    enum class Kind { Attack, Sustain };
    TransientBox(juce::AudioProcessorValueTreeState& apvts,
                 plugin::SharedState& shared,
                 Kind kind);
    ~TransientBox() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void timerCallback();

private:
    float getDb() const;
    void setDb(float db);
    bool isEnabled() const;
    float getMeter() const; // linear 0..~5
    juce::String getLabel() const { return kind_ == Kind::Attack ? "A" : "S"; }
    float dbRangeFloor() const;
    float dbRangeCeil() const;

    juce::AudioProcessorValueTreeState& apvts_;
    plugin::SharedState& shared_;
    Kind kind_;
    bool hovering_ = false;
    bool dragging_ = false;
    juce::Point<int> dragStart_;
    float dbAtDragStart_ = 0.0f;
    juce::RangedAudioParameter* param_ = nullptr;
    juce::RangedAudioParameter* enabledParam_ = nullptr;
};

} // namespace accent::gui
