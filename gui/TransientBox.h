// TransientBox.h — A/S draggable box with meter, APVTS-backed.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "../plugin/SharedState.h"

namespace accent::gui {

class TransientBox final : public juce::Component,
                           private juce::AudioProcessorValueTreeState::Listener,
                           private juce::Timer {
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
    void mouseWheelMove(const juce::MouseEvent& e,
                        const juce::MouseWheelDetails& wheel) override;
    void timerCallback() override; // meter smoothing only — never geometry

    void setNeutralBounds(juce::Rectangle<int> r);
    void updateGeometry(); // immediate, no smoothing/timers

    // Tooltip value display/commit: same user parameter, formatted identically
    // to the hover second line. No duplicate state.
    juce::String getDisplayValue() const;
    void setDisplayValue(float db);
    // Tooltip hover persistence, driven by HoverTooltip mouse events.
    void cancelTooltipHide();
    void scheduleTooltipHide();

private:
    void parameterChanged(const juce::String& parameterID, float newValue) override;

    float getDb() const; // user-set parameter value (drives box geometry only)
    void setDb(float db);
    bool isEnabled() const;
    float getMeter() const; // legacy linear (unused for geometry)
    float getProcDb() const;
    void updateMeterSmoothing();
    float smoothedProcDb_ = 0.0f;
    // Dynamic processing readout (DSP proc dB only, never the user param):
    // holds the last active value ~1 s after audio stops, then fades out.
    // Driven from the 30 Hz timer alongside the glow meter.
    float shownProcDb_ = 0.0f;
    int holdTicks_ = 0;
    int fadeTicks_ = 0;
    float readoutAlpha_ = 0.0f;
    static constexpr int kReadoutHoldTicks = 30;
    static constexpr int kReadoutFadeTicks = 9;
    // 1 s peak-pick window (30 Hz timer): extremes of the smoothed DSP proc
    // dB per interval so the readout steps calmly instead of tracking every
    // wobble. Published max when gaining, min when cutting.
    static constexpr int kReadoutIntervalTicks = 30;
    float intervalMaxDb_ = -1.0e9f;
    float intervalMinDb_ = 1.0e9f;
    int intervalTicks_ = kReadoutIntervalTicks;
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
    // Step 3E: last wheel event time (dedupes platform duplicate events so
    // one notch is exactly one step — same guard as juce::Slider).
    juce::Time lastWheelTime_;

    // 1-second tooltip persistence after mouseExit (only visibility).
    int tooltipDelayMs_ = 0; // ms countdown (30 Hz tick ≈ 30 ms decrement)
    bool tooltipDelayActive_ = false;
    bool tooltipShouldShow_ = false;

    // Two-line hover label (name + signed user dB) via the shared tooltip.
    void showHoverTip();
};

} // namespace accent::gui
