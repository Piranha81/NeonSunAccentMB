// AudioParameters.h — stable, versioned APVTS parameter definition.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace accent::params {

// Stable snake_case IDs. Bands are indexed so multi-band (M2+) reuses the same
// scheme with band_0_.. band_3_.. without breaking automation.
namespace ids {
inline juce::String bandAttack(int band) {
    return "band_" + juce::String(band) + "_attack";
}
inline juce::String bandSustain(int band) {
    return "band_" + juce::String(band) + "_sustain";
}
inline juce::String bandEnabled(int band) {
    return "band_" + juce::String(band) + "_enabled";
}
inline const juce::String mix    = "mix";
inline const juce::String output = "output";
inline const juce::String bypass = "bypass";
} // namespace ids

// Identifies the parameter-schema version inside saved state.
inline constexpr const char* kSchemaVersionLabel = "schema_version";
inline constexpr int         kSchemaVersion = 1;

/// Builds the full APVTS parameter layout (M1: one band + global controls).
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace accent::params