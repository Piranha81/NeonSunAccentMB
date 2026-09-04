// PluginProcessor.h — JUCE integration for Accent.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "../dsp/SPSCRingBuffer.h"
#include "../dsp/TransientShaper.h"
#include "AudioParameters.h"
#include "SharedState.h"

namespace accent {

class AudioProcessor final : public juce::AudioProcessor {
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

    dsp::TransientShaper shaper_;
    std::unique_ptr<dsp::SPSCRingBuffer> spectrumFifo_;
    juce::AudioBuffer<float> monoInput_; // pre-DSP mono mix for the analyzer
    double lastSampleRate_ = 0.0;
    int preparedChannels_ = -1;
    int preparedBlock_ = 0;
};

} // namespace accent