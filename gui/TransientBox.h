// TransientBox.h — single-knob drag lane with meter, APVTS-backed (4M2).
//
// One lane = one kind (Attack or Sustain) of ONE fixed band. The owning
// BandStrip builds the lane once with static bindings; there is no rebind
// machinery (the 4J setBandIndex/bindBand/gesture-dance is gone — removed
// deliberately, not if-def'd; the S/M/A buttons moved up to the strip).
// Drag/wheel/double-click commit, tooltip text path, GR readout shape and
// per-drag gestures are unchanged. Contour, halo and GR text render in the
// band's accent (bandAccent); the lane keeps its own neutral panel.
#pragma once
#include <atomic>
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
                 Kind kind,
                 int band);
    ~TransientBox() override;

    TransientBox(const TransientBox&) = delete;
    TransientBox& operator=(const TransientBox&) = delete;

    void paint(juce::Graphics& g) override;
    void mouseEnter(const juce::MouseEvent&) override;
    void mouseExit(const juce::MouseEvent&) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent&) override;
    void mouseDoubleClick(const juce::MouseEvent&) override;
    void mouseWheelMove(const juce::MouseEvent& e,
                        const juce::MouseWheelDetails& wheel) override;
    void timerCallback() override;

    void setNeutralBounds(juce::Rectangle<int> r);
    void updateGeometry(); // immediate, no smoothing/timers

    // Fixed band (strip k == band k). No setter — lanes never rebind.
    [[nodiscard]] int band() const noexcept { return bandIndex_; }
    // Band GR readout introspection (held magnitude, dB) for tests.
    [[nodiscard]] float bandGrDbShown() const noexcept { return bandShownDb_; }
    // 4N22 Test seam: sign (+1/-1) of the effective value at the last
    // commit (what the painted "+"/"-" prefix follows).
    [[nodiscard]] float bandGrDbShownSign() const noexcept { return bandShownSign_; }
    // True while the band readout is visibly shown (hold/fade inclusive).
    [[nodiscard]] bool bandReadoutVisible() const noexcept {
        return bandReadoutAlpha_ > 0.01f && bandShownDb_ >= 0.05f;
    }
    // Step 4N23 seams (mirror bandReadoutVisible style): the directional
    // halo's visibility predicate and its direction mapping, exactly as the
    // paint block computes them. bandHaloIncrease(): true = trail above the
    // curve (increase), false = below (reduction).
    [[nodiscard]] bool bandHaloVisible() const noexcept;
    [[nodiscard]] bool bandHaloIncrease() const noexcept;

    // Knob commit path (what mouseDrag/mouseWheel call per step): clamp +
    // setValueNotifyingHost on the lane's param + geometry. Public so tests
    // drive the exact drag-commit behaviour headless.
    void setDb(float db);

    // Tooltip value display/commit: same user parameter, formatted identically
    // to the hover second line. No duplicate state.
    juce::String getDisplayValue() const;
    // Typed commit parses through the APVTS text function (percent world)
    // instead of raw dB.
    void setDisplayText(const juce::String& text);
    // Tooltip hover persistence, driven by HoverTooltip mouse events.
    void cancelTooltipHide();
    void scheduleTooltipHide();

    // Ends an open knob gesture without a mouseUp. The strip owner calls
    // this before destroying the lane on topology rebuild — a begin must
    // never lose its end.
    void cancelDrag();

    // Step 4N20: presses that land on this lane's LIVE body while it
    // extends past the strip card reach the background (SpectrumAnalyzer),
    // which forwards them here. Same path/gesture discipline as the mouse
    // handlers (no parallel state), all coordinates screen-space.
    void beginExternalDrag(const juce::Point<int>& screenPos);
    void updateExternalDrag(const juce::Point<int>& screenPos);
    void endExternalDrag();

private:
    void beginDrag(const juce::Point<int>& screenPos);
    void updateDrag(const juce::Point<int>& screenPos);
    void finishDrag();
    std::atomic<bool> geometryPending_{false};
    void parameterChanged(const juce::String& parameterID, float newValue) override;

    [[nodiscard]] juce::Colour accent() const; // bandAccent(bandIndex_)
    float getDb() const; // user-set parameter value (drives box geometry only)
    bool isEnabled() const;
    float getMeter() const; // legacy linear (unused for geometry)
    float getProcDb() const;
    void updateMeterSmoothing();
    float smoothedProcDb_ = 0.0f;
    // Band GR readout state (magnitude path — see bandGrDb; the paint adds
    // the 4N22 explicit sign; the halo keeps the global signed path).
    // Same hold/fade shape as before.
    static constexpr int kReadoutHoldTicks = 30;
    static constexpr int kReadoutFadeTicks = 9;
    // 1-second peak-pick window (30 Hz timer): maxima of the smoothed band
    // magnitude per interval so the readout steps calmly instead of
    // tracking every wobble.
    static constexpr int kReadoutIntervalTicks = 30;
    int intervalTicks_ = kReadoutIntervalTicks;
    float dbRangeFloor() const;
    float dbRangeCeil() const;

    juce::AudioProcessorValueTreeState& apvts_;
    plugin::SharedState& shared_;
    const Kind kind_;
    const int bandIndex_; // fixed at construction (strip k == band k)
    bool hovering_ = false;
    bool dragging_ = false;
    juce::Point<int> dragStartScreen_;
    float dbAtDragStart_ = 0.0f;
    juce::RangedAudioParameter* param_ = nullptr;
    juce::RangedAudioParameter* enabledParam_ = nullptr;
    juce::String paramId_;
    // Band GR readout: measured applied gain of the lane's band (Shared-
    // State, same hold/fade shape as before). 4N22: the displayed text is
    // signed (sign of the effective value at commit); bandShownDb_ stays
    // the magnitude (hold window max). Halo and glow stay on the global
    // signed path by design (4N19 — direction needs a sign, magnitudes
    // have none — documented in the handoff).
    float bandSmDb_ = 0.0f;
    float bandIntervalMax_ = -1.0e9f;
    float bandShownDb_ = 0.0f;
    float bandShownSign_ = 1.0f;
    int bandHoldTicks_ = 0;
    int bandFadeTicks_ = 0;
    float bandReadoutAlpha_ = 0.0f;
    [[nodiscard]] float bandGrDb() const;
    void updateBandSmoothing();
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
