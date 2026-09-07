// TransientBox.h — A/S draggable box with meter, APVTS-backed.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../plugin/SharedState.h"

namespace accent::gui {

class TransientBox final : public juce::Component,
                           private juce::AudioProcessorValueTreeState::Listener,
                           private juce::Label::Listener {
public:
    enum class Kind { Attack, Sustain };
    TransientBox(juce::AudioProcessorValueTreeState& apvts,
                 plugin::SharedState& shared,
                 Kind kind);
    ~TransientBox() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void timerCallback();

    void setNeutralBounds(juce::Rectangle<int> r);
    void updateGeometry(); // immediate, no smoothing/timers

private:
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void labelTextChanged(juce::Label* labelThatHasChanged) override;
    void editorShown(juce::Label* label, juce::TextEditor& editor) override;

    float getDb() const; // user-set parameter value (drives box geometry only)
    void setDb(float db);
    bool isEnabled() const;
    float getMeter() const; // legacy linear (unused for geometry)
    // Actual real-time DSP processing amount in dB for the future meter.
    // Reads SharedState::{attack,sustain}ProcDb (audio thread); 0 = none.
    // Not used by paint/geometry in this step — exposed for later visualization.
    float getProcDb() const;
    juce::String getLabel() const { return kind_ == Kind::Attack ? "A" : "S"; }
    float dbRangeFloor() const;
    float dbRangeCeil() const;

    juce::AudioProcessorValueTreeState& apvts_;
    plugin::SharedState& shared_;
    Kind kind_;
    bool hovering_ = false;
    bool dragging_ = false;
    juce::Point<int> dragStartScreen_;
    float dbAtDragStart_ = 0.0f;
    juce::RangedAudioParameter* param_ = nullptr;
    juce::RangedAudioParameter* enabledParam_ = nullptr;
    juce::String paramId_;
    juce::Rectangle<int> neutralBounds_;
    bool hasNeutral_ = false;

    // Editable numeric parameter field (hover-only) — alternative input to the
    // existing APVTS parameter. No new param, no separate state.
    std::unique_ptr<juce::Label> editField_;
    void syncEditFieldText();
};

} // namespace accent::gui
