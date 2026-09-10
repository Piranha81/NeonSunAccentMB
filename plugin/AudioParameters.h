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
// Analyzer (spectrum) settings. Non-automatable: session-persisted display
// preferences only, never DSP. Stable IDs; appended after M1 params so old
// sessions load with defaults (schema stays at version 1).
inline const juce::String specLfSize   = "spec_lf_size";
inline const juce::String specHfSize   = "spec_hf_size";
inline const juce::String specOverlap  = "spec_overlap";
inline const juce::String specWindow   = "spec_window";
inline const juce::String specAttack   = "spec_attack";
inline const juce::String specRelease  = "spec_release";
inline const juce::String specTilt     = "spec_tilt";
inline const juce::String specRange    = "spec_range";
inline const juce::String specMode     = "spec_mode";
inline const juce::String specPeakFall = "spec_peak_fall";
} // namespace ids

// Shared choice item lists so the layout and the settings panel cannot drift.
inline juce::StringArray specLfSizeItems()   { return { "8192", "16384" }; }
inline juce::StringArray specHfSizeItems()   { return { "512", "1024", "2048" }; }
inline juce::StringArray specOverlapItems()  { return { "0%", "50%", "75%", "87.5%" }; }
inline juce::StringArray specWindowItems()   { return { "Hann", "Blackman-Harris", "Kaiser 8.6", "Flat-top" }; }
inline juce::StringArray specTiltItems()     { return { "0", "1.5", "3", "4.5", "6" }; }
inline juce::StringArray specRangeItems()    { return { "60", "90", "120" }; }
inline juce::StringArray specModeItems()     { return { "Live", "RT Avg", "RT Max" }; }

// Identifies the parameter-schema version inside saved state.
inline constexpr const char* kSchemaVersionLabel = "schema_version";
inline constexpr int         kSchemaVersion = 1;

/// Builds the full APVTS parameter layout (M1: one band + global controls).
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace accent::params