// AudioParameters.cpp
#include "AudioParameters.h"

#include <juce_core/juce_core.h>

#include "../dsp/TransientShaper.h"

namespace accent::params {

using namespace juce;

namespace {

// dB range: center (0) + bipolar extent. 0 dB neutral.
juce::AudioParameterFloat* gainParam(const String& id, const String& name,
                                     float floor, float ceiling) {
    return new juce::AudioParameterFloat(
        id, name, juce::NormalisableRange<float>(floor, ceiling, 0.01f),
        dsp::dbToLinear(0.0f) /* normalized center peaks at 0 dB */,
        juce::AudioParameterFloatAttributes{}.withStringFromValueFunction(
            [](float v, int) { return juce::String(v, 2) + " dB"; }) //
            .withValueFromStringFunction([](const String& s) { return s.getFloatValue(); }));
}

} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout createLayout() {
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    constexpr int bands = dsp::kMaxBands;

    for (int b = 0; b < bands; ++b) {
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            ids::bandAttack(b), "Band " + juce::String(b + 1) + " Attack",
            juce::NormalisableRange<float>(dsp::kAttackDbFloor,
                                           dsp::kAttackDbCeil, 0.01f),
            0.0f,
            juce::AudioParameterFloatAttributes{}
                .withStringFromValueFunction(
                    [](float v, int) { return juce::String(v, 2) + " dB"; })
                .withValueFromStringFunction([](const String& s) { return s.getFloatValue(); })));

        layout.add(std::make_unique<juce::AudioParameterFloat>(
            ids::bandSustain(b), "Band " + juce::String(b + 1) + " Sustain",
            juce::NormalisableRange<float>(dsp::kSustainDbFloor,
                                           dsp::kSustainDbCeil, 0.01f),
            0.0f,
            juce::AudioParameterFloatAttributes{}
                .withStringFromValueFunction(
                    [](float v, int) { return juce::String(v, 2) + " dB"; })
                .withValueFromStringFunction([](const String& s) { return s.getFloatValue(); })));

        // Double-click reset flag: when false the band is neutral & meter frozen.
        layout.add(std::make_unique<juce::AudioParameterBool>(
            ids::bandEnabled(b), "Band " + juce::String(b + 1) + " Enabled", true));
    }

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        ids::mix, "Mix", juce::NormalisableRange<float>(0.0f, 1.0f, 0.01f), 1.0f,
        juce::AudioParameterFloatAttributes{}
            .withLabel("mix")
            .withStringFromValueFunction(
                [](float v, int) { return juce::String(roundToInt(v * 100.0f)) + "%"; })
            .withValueFromStringFunction([](const String& s) { return s.getFloatValue() / 100.0f; })));

    layout.add(std::make_unique<juce::AudioParameterFloat>(
        ids::output, "Output",
        juce::NormalisableRange<float>(dsp::kOutputDbFloor, dsp::kOutputDbCeil, 0.1f),
        0.0f,
        juce::AudioParameterFloatAttributes{}
            .withStringFromValueFunction(
                [](float v, int) { return juce::String(v, 1) + " dB"; })
            .withValueFromStringFunction([](const String& s) { return s.getFloatValue(); })));

    layout.add(std::make_unique<juce::AudioParameterBool>(ids::bypass, "Bypass", false));

    layout.add(std::make_unique<juce::AudioParameterBool>(
        ids::lookaheadEnabled, "Lookahead", true,
        juce::AudioParameterBoolAttributes{}.withAutomatable(false)));

    // Spectrum analyzer display settings: persisted per session, never
    // automated (DAW session recall + existing state save/restore carry them).
    const auto nonAutoChoice = [](const String& id, const String& name,
                                  const StringArray& items, int defIdx) {
        return std::make_unique<juce::AudioParameterChoice>(
            id, name, items, defIdx,
            juce::AudioParameterChoiceAttributes{}.withAutomatable(false));
    };
    const auto nonAutoFloat = [](const String& id, const String& name, float lo,
                                 float hi, float step, float defVal,
                                 float skewCentre = 0.0f) {
        juce::NormalisableRange<float> range(lo, hi, step);
        if (skewCentre > lo && skewCentre < hi)
            range.setSkewForCentre(skewCentre); // logarithmic slider feel
        return std::make_unique<juce::AudioParameterFloat>(
            id, name, range, defVal,
            juce::AudioParameterFloatAttributes{}.withAutomatable(false));
    };

    layout.add(nonAutoChoice(ids::specFftSize, "Spectrum FFT Size", specFftSizeItems(), 2));
    layout.add(nonAutoFloat(ids::specSpeed, "Spectrum Average Time", 50.0f, 3000.0f,
                            1.0f, 300.0f, 300.0f));
    layout.add(nonAutoChoice(ids::specSmooth, "Spectrum Smoothing", specSmoothItems(), 1));
    layout.add(nonAutoChoice(ids::specTiltDb, "Spectrum Tilt", specTiltDbItems(), 2));
    layout.add(nonAutoChoice(ids::specTop, "Spectrum Top", specTopItems(), 2));
    layout.add(nonAutoChoice(ids::specBottom, "Spectrum Bottom", specBottomItems(), 4));

    return layout;
}

} // namespace accent::params