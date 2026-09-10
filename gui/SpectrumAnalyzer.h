// SpectrumAnalyzer.h — pre-DSP input spectrum display, engine-backed.
//
// The component owns a SpectrumEngine (dual-resolution STFT on a worker
// thread) and only renders its published snapshots on a 30 Hz timer. It never
// touches audio data, the ring buffer, or FFTs itself.
#pragma once
#include <array>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "../plugin/SharedState.h"
#include "SpectrumEngine.h"

namespace accent::gui {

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

private:
    void timerCallback() override;
    void parameterChanged(const juce::String& id, float) override;
    // Message thread: APVTS -> engine settings + cached paint range.
    void applySettings();
    void paintGrid(juce::Graphics& g, juce::Rectangle<float> bounds);
    void rebuildCurve(juce::Rectangle<float> bounds);

    juce::AudioProcessorValueTreeState& apvts_;
    SpectrumEngine engine_;
    DisplayFrame frame_;
    bool hasFrame_ = false;
    float topDb_ = -20.0f;   // display window top, dBFS (spec_top)
    float bottomDb_ = -100.0f; // display window bottom, dBFS (spec_bottom)
    std::array<float, kDisplayBins> binNorm_{}; // x positions 0..1, rate-independent
    juce::Image gridImage_;
    bool gridDirty_ = true;
    juce::Path curvePath_;
    juce::Path fillPath_;
    bool hasCurve_ = false;
};

} // namespace accent::gui
