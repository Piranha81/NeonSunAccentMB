// SpectrumAnalyzer.h — pre-DSP input spectrum display, engine-backed.
//
// The component owns a SpectrumEngine (dual-resolution STFT on a worker
// thread) and only renders its published snapshots on a 30 Hz timer. It never
// touches audio data, the ring buffer, or FFTs itself.
#pragma once
#include <atomic>
#include <array>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "../plugin/SharedState.h"
#include "SpectrumEngine.h"

namespace accent::gui {

class TransientBox;

class SpectrumAnalyzer final : public juce::Component,
                               private juce::Timer,
                               private juce::AudioProcessorValueTreeState::Listener {
public:
    SpectrumAnalyzer(juce::AudioProcessorValueTreeState& apvts,
                     plugin::SharedState& shared);
    ~SpectrumAnalyzer() override;
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;

    // Step 4J: selection source of truth (4I slot model, -1 = none).
    // Polled by the owner at timer cadence — no new classes, no callbacks.
    [[nodiscard]] int getSelectedBand() const noexcept { return selectedBand_; }
    // Test seam (Step 4N18): drives the exact node-drag commit path
    // headless — see the .cpp note. Production code never calls this.
    void dragOrderIndexTo(int orderIndex, float xPos);

private:
    void timerCallback() override;
    std::atomic<bool> settingsPending_{false};
    void parameterChanged(const juce::String& id, float) override;
    // Message thread: APVTS -> engine settings + cached paint range.
    void applySettings();
    void paintGrid(juce::Graphics& g, juce::Rectangle<float> bounds);
    void rebuildCurve(juce::Rectangle<float> bounds);
    // Step 4I interaction (all message thread; hit-testing uses the
    // centralised freqToNorm mapping — no parallel conversion code).
    int hitNode(float xPos, juce::Rectangle<float> bounds) const; // order idx or -1
    int bandAtX(float xPos, juce::Rectangle<float> bounds) const; // sounding slot
    double freqAtX(float xPos, juce::Rectangle<float> bounds) const;
    void orderedMarks(float* freqs, int& count) const; // cached markers, ascending
    void beginNodeDrag();
    void dragNodeTo(float xPos, juce::Rectangle<float> bounds);
    void endNodeDrag();
    // Step 4N20: re-validates the captured background lane drag against
    // the live strip topology (comparison only — never dereferences a
    // disposed lane) so a mid-gesture rebuild can't dangle.
    TransientBox* laneDragTarget();
    TransientBox* laneDrag_ = nullptr; // external lane drag, null = none

    juce::AudioProcessorValueTreeState& apvts_;
    SpectrumEngine engine_;
    DisplayFrame frame_;
    bool hasFrame_ = false;
    float topDb_ = -20.0f;   // display window top, dBFS (spec_top)
    float bottomDb_ = -100.0f; // display window bottom, dBFS (spec_bottom)
    // Step 4H read-only crossover overlay: enabled node frequencies cached
    // on the message thread at timer cadence (poll, no listeners). Zero
    // enabled nodes => nothing drawn beyond the spectrum.
    float xoverHz_[5] = {};
    bool xoverEn_[5] = {};
    void pollXoverOverlay(); // sets gridDirty_ when the marker set changes
    // Step 4I gestures + band selection (message thread only; editor
    // state, never APVTS/persisted — see the handoff slot semantics).
    int grabbedSlot_ = -1;   // xover storage slot under drag, -1 = none
    int dragOrder_ = -1;      // frequency-order index of the grabbed node
    bool gestureOpen_ = false; // APVTS begin/end gesture around the drag
    int pressX_ = 0, pressY_ = 0;
    bool pressOnNode_ = false;
    bool pressLeft_ = false;  // left button started the press (mods at
                              // release are unreliable — latch at press)
    int selectedBand_ = -1;  // sounding-band slot, -1 = none
    float denyRelX_ = -1.0f; // add-refused cue (bounds-relative x), <0 = off
    juce::uint32 denyUntil_ = 0;
    std::array<float, kDisplayBins> binNorm_{}; // x positions 0..1, rate-independent
    juce::Image gridImage_;
    bool gridDirty_ = true;
    juce::Path curvePath_;
    juce::Path fillPath_;
    bool hasCurve_ = false;
};

} // namespace accent::gui
