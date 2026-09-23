// PluginProcessor.h — JUCE integration for Accent.
#pragma once

#include <atomic>

#include <juce_audio_processors/juce_audio_processors.h>

#include "../dsp/SPSCRingBuffer.h"
#include "../dsp/TransientShaper.h"
#include "AudioParameters.h"
#include "SharedState.h"

namespace accent {

// Latency re-report on lookahead toggle must never run on the audio thread:
// AudioProcessor::setLatencySamples() takes the listener lock and notifies
// the wrapper (VST3 kLatencyChanged), so the toggle path only *requests* an
// update from processBlock and applies it here on the message thread.
class AudioProcessor final : public juce::AudioProcessor,
                             private juce::AsyncUpdater {
public:
    AudioProcessor();
    ~AudioProcessor() override = default;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "Accent"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& dest) override;
    void setStateInformation(const void* data, int size) override;

    juce::AudioProcessorValueTreeState apvts;
    plugin::SharedState shared;

private:
    void fillControls(dsp::Controls& c) const noexcept;
    // Lookahead latency as whole samples for the prepared rate (2 ms when
    // enabled, 0 when off). Reported via setLatencySamples in prepare and,
    // on toggle, from handleAsyncUpdate (message thread only).
    int lookaheadLatencySamples(double sampleRate, bool enabled) const noexcept;
    void handleAsyncUpdate() override;

    dsp::TransientShaper shaper_;
    std::unique_ptr<dsp::SPSCRingBuffer> spectrumFifo_;
    juce::AudioBuffer<float> monoInput_; // pre-DSP mono mix for the analyzer
    std::atomic<double> lastSampleRate_{ 0.0 };
    int preparedChannels_ = -1;
    int preparedBlock_ = 0;
    // Last value handed to setLatencySamples (-1 = never). Atomic: compared
    // on the audio thread, stored wherever setLatencySamples runs.
    std::atomic<int> reportedLatency_{ -1 };
};

} // namespace accent