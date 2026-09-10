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
// Analyzer (spectrum) settings, panel v2. Non-automatable: session-
// persisted display preferences only, never DSP. All v1 analyzer IDs were
// removed, so stale DAW state falls back to defaults instead of loading
// mismatched values (only spec_range kept: identical items and order).
// Schema stays at version 1.
inline const juce::String specFftSize = "spec_fft_size";
inline const juce::String specSpeed   = "spec_speed";
inline const juce::String specSmooth  = "spec_smooth";
inline const juce::String specTiltDb  = "spec_tilt_db";
inline const juce::String specRange   = "spec_range";
} // namespace ids

// Shared choice item lists so the layout and the settings panel cannot drift.
inline juce::StringArray specFftSizeItems() { return { "2048", "4096", "8192", "16384" }; }
inline juce::StringArray specSmoothItems()  { return { "Off", "1/12", "1/6", "1/3", "1/1" }; }
inline juce::StringArray specTiltDbItems()  { return { "0", "3", "4.5", "6" }; }
inline juce::StringArray specRangeItems()   { return { "60", "90", "120" }; }

// Identifies the parameter-schema version inside saved state.
inline constexpr const char* kSchemaVersionLabel = "schema_version";
inline constexpr int         kSchemaVersion = 1;

/// Builds the full APVTS parameter layout (M1: one band + global controls).
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace accent::params