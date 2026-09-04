// SpectrumAnalyzer.h — pre-DSP input spectrum, FIFO + message-thread FFT.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_dsp/juce_dsp.h>
#include "../plugin/SharedState.h"

namespace accent::gui {

class SpectrumAnalyzer final : public juce::Component, private juce::Timer {
public:
    explicit SpectrumAnalyzer(plugin::SharedState& shared);
    ~SpectrumAnalyzer() override = default;
    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    void timerCallback() override;
    void pushSamples();

    plugin::SharedState& shared_;
    static constexpr int kFftOrder = 11; // 2048
    static constexpr int kFftSize  = 1 << kFftOrder;
    juce::dsp::FFT fft_{ kFftOrder };
    juce::dsp::WindowingFunction<float> window_{ kFftSize, juce::dsp::WindowingFunction<float>::hann };
    std::array<float, kFftSize> fifo_{};
    std::array<float, kFftSize * 2> fftData_{};
    std::array<float, kFftSize / 2> magnitudes_{};
    std::array<float, kFftSize / 2> smoothed_{};
    int fifoPos_ = 0;
    bool nextFFTBlockReady_ = false;
    bool hasSignal_ = false;
    int silenceCounter_ = 0;
    static constexpr float kSilenceThresholdDb = -80.0f;
    static constexpr int kSilenceFramesToHide = 15; // ~0.5s at 30Hz
};

} // namespace accent::gui
