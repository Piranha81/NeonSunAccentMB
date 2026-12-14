// AudioParameters.cpp
#include "AudioParameters.h"

#include <cmath>

#include <juce_core/juce_core.h>

#include "../dsp/TransientShaper.h"

namespace accent::params {

using namespace juce;

namespace {

juce::NormalisableRange<float> bandGainRange(float start, float end)
{
    constexpr float step = 0.01f;
#if defined(__APPLE__) && defined(__clang__)
    // Keep the existing step and separate float rounding used by the x64
    // builds. Fusing this snap operation can move the neutral point off zero.
    using Range = juce::NormalisableRange<float>;
    Range range(start, end, Range::ValueRemapFunction{}, Range::ValueRemapFunction{},
        Range::ValueRemapFunction{[](float low, float high, float value) {
            #pragma clang fp contract(off)
            const auto steps = std::floor((value - low) / step + 0.5f);
            return juce::jlimit(low, high, low + step * steps);
        }});
    range.interval = step;
    return range;
#else
    return {start, end, step};
#endif
}

// Step 4F: percent display for attack/sustain (DISPLAY ONLY — ranges,
// values, automation, state chunks all unchanged).
// Step 4N22 (Change B): full-travel normalization. The end of travel is
// 100 %: attack scales by |kAttackDbCeil| (+/-15 dB), sustain by
// |kSustainDbCeil| (+/-24 dB) — the previous absolute "6 dB == 100 %"
// reading (attack +250 % / sustain +400 % at full travel) is gone. The
// maxima come from the existing DSP range constants; no new tuning
// constant. Signed integer percent + "%" suffix with an explicit sign:
// +50 % shows "+50 %", reduction "-37 %", zero never signs (rounding
// makes "-0 %" impossible). One helper shared by all 12 parameters; each
// parameter binds its own module maximum at creation (the text functions
// receive no ID). The gain law itself (aggressiveExponentDiv) is DSP
// territory and stays untouched.
juce::String percentText(float v, float maxAbs, int /*maxLen*/) {
    const int pct = juce::roundToInt((double)v / (double)maxAbs * 100.0);
    return (pct > 0 ? juce::String("+") : juce::String()) + juce::String(pct)
           + " %";
}
float percentValue(const juce::String& s, float maxAbs) {
    // Accepted typed forms (4N22): "50 %", "+50 %", "-37 %", "50%" and
    // "-37%" — sign and spacing optional (getFloatValue parses the leading
    // signed number); bare dB values were never supported (4F percent
    // only). Out-of-range entries clamp through the consuming paths.
    return (float)((double)s.getFloatValue() / 100.0 * (double)maxAbs);
}

} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout createLayout() {
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    constexpr int bands = dsp::kMaxBands;

    for (int b = 0; b < bands; ++b) {
        // Step 4A: band 0 stays public exactly as before; bands 1..5 are
        // dormant (persisted, non-automatable, UI-invisible) until per-band
        // processing arrives. NOTE: band_1..3 attack/sustain/enabled were
        // automatable before 4A (inert, no DSP read them); the 4A spec
        // mandates dormant for slots 1..5, so they flip here (reported).
        const bool dormant = (b > 0);
        const auto dormFloat = [dormant](juce::AudioParameterFloatAttributes a) {
            return dormant ? a.withAutomatable(false) : a;
        };
        // Step 4F: percent display (label + text functions only; range,
        // default, mapping, automation, state all byte-identical).
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            ids::bandAttack(b), "Band " + juce::String(b + 1) + " Attack",
            bandGainRange(dsp::kAttackDbFloor, dsp::kAttackDbCeil),
            0.0f,
            dormFloat(juce::AudioParameterFloatAttributes{}
                .withLabel("%")
                .withStringFromValueFunction(
                    [maxAbs = std::fabs(dsp::kAttackDbCeil)](float v, int ml) {
                        return percentText(v, maxAbs, ml);
                    })
                .withValueFromStringFunction(
                    [maxAbs = std::fabs(dsp::kAttackDbCeil)](const juce::String& s) {
                        return percentValue(s, maxAbs);
                    }))));

        layout.add(std::make_unique<juce::AudioParameterFloat>(
            ids::bandSustain(b), "Band " + juce::String(b + 1) + " Sustain",
            bandGainRange(dsp::kSustainDbFloor, dsp::kSustainDbCeil),
            0.0f,
            dormFloat(juce::AudioParameterFloatAttributes{}
                .withLabel("%")
                .withStringFromValueFunction(
                    [maxAbs = std::fabs(dsp::kSustainDbCeil)](float v, int ml) {
                        return percentText(v, maxAbs, ml);
                    })
                .withValueFromStringFunction(
                    [maxAbs = std::fabs(dsp::kSustainDbCeil)](const juce::String& s) {
                        return percentValue(s, maxAbs);
                    }))));

        // Double-click reset flag: when false the band is neutral & meter frozen.
        if (dormant) {
            layout.add(std::make_unique<juce::AudioParameterBool>(
                ids::bandEnabled(b), "Band " + juce::String(b + 1) + " Enabled", true,
                juce::AudioParameterBoolAttributes{}.withAutomatable(false)));
        } else {
            layout.add(std::make_unique<juce::AudioParameterBool>(
                ids::bandEnabled(b), "Band " + juce::String(b + 1) + " Enabled", true));
        }

        // Step 4D dormant routing flags (all six slots, band 0 included):
        // persisted session settings, never automated, UI-invisible.
        // Defaults (false/false) keep the sum bit-identical (weights ride
        // at exactly 1.0). Solo/mute scope the multiband sum only; the
        // gated full-band path ignores them.
        for (int r = 0; r < 2; ++r) {
            const bool isMute = (r == 0);
            layout.add(std::make_unique<juce::AudioParameterBool>(
                isMute ? ids::bandMute(b) : ids::bandSolo(b),
                "Band " + juce::String(b + 1) + (isMute ? " Mute" : " Solo"),
                false,
                juce::AudioParameterBoolAttributes{}.withAutomatable(false)));
        }
        // Step 4M1 Aggressive toggle (all six slots, band 0 included):
        // same dormant convention; ID and default false unchanged. Default
        // OFF is now the relaxed standard (divisor 10, 2x releases); ON
        // selects the punchy set (divisor exactly 6, unscaled releases).
        layout.add(std::make_unique<juce::AudioParameterBool>(
            ids::bandRelax(b), "Band " + juce::String(b + 1) + " Aggressive",
            false,
            juce::AudioParameterBoolAttributes{}.withAutomatable(false)));
    }

    // Crossover nodes (Step 4A, dormant layer): enabled = persisted setting,
    // hz = automatable 25..20000 Hz with log feel. Defaults are a coherent
    // log-spaced set (all nodes disabled, so single-band behaviour).
    // Frequency order among enabled nodes defines the band slots.
    constexpr float kDefXoverHz[dsp::kMaxXovers] =
        { 150.0f, 500.0f, 1500.0f, 5000.0f, 12000.0f };
    for (int n = 0; n < dsp::kMaxXovers; ++n) {
        layout.add(std::make_unique<juce::AudioParameterBool>(
            ids::xoverEnabled(n), "Crossover " + juce::String(n + 1) + " Enabled",
            false,
            juce::AudioParameterBoolAttributes{}.withAutomatable(false)));
        juce::NormalisableRange<float> hzRange(dsp::kXoverMinHz,
                                               dsp::kXoverMaxHz, 0.1f);
        hzRange.setSkewForCentre(700.0f); // log feel for host automation
        layout.add(std::make_unique<juce::AudioParameterFloat>(
            ids::xoverHz(n), "Crossover " + juce::String(n + 1) + " Hz",
            hzRange, kDefXoverHz[n],
            juce::AudioParameterFloatAttributes{}
                .withStringFromValueFunction(
                    [](float v, int) { return juce::String(v, 0) + " Hz"; })
                .withValueFromStringFunction([](const String& s) { return s.getFloatValue(); })));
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

    // Step 4H: 1024 joins the size list; default 4096 (index 2). Overlap
    // and window are new dormant settings (persisted, never automated,
    // UI-invisible until the settings-panel step): 75 % overlap + Hann
    // reproduce the previous fixed behaviour exactly.
    layout.add(nonAutoChoice(ids::specFftSize, "Spectrum FFT Size", specFftSizeItems(), 2));
    layout.add(nonAutoChoice(ids::specOverlap, "Spectrum Overlap", specOverlapItems(), 2));
    layout.add(nonAutoChoice(ids::specWindow, "Spectrum Window", specWindowItems(), 0));
    layout.add(nonAutoFloat(ids::specSpeed, "Spectrum Average Time", 50.0f, 3000.0f,
                            1.0f, 300.0f, 300.0f));
    layout.add(nonAutoChoice(ids::specSmooth, "Spectrum Smoothing", specSmoothItems(), 1));
    layout.add(nonAutoChoice(ids::specTiltDb, "Spectrum Tilt", specTiltDbItems(), 2));
    layout.add(nonAutoChoice(ids::specTop, "Spectrum Top", specTopItems(), 2));
    layout.add(nonAutoChoice(ids::specBottom, "Spectrum Bottom", specBottomItems(), 4));

    return layout;
}

} // namespace accent::params
