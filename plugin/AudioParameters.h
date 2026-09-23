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
// Lookahead detector toggle. Persisted session setting (same non-automatable
// convention as spec_*), default ON. Dormant in the UI for now: it will be
// surfaced later in a dedicated plugin-settings panel, so no editor binds it
// yet. Fully functional via state load; DSP mirrors it per block.
inline const juce::String lookaheadEnabled = "lookahead_enabled";
// Analyzer (spectrum) settings, panel v2. Non-automatable: session-
// persisted display preferences only, never DSP. All v1 analyzer IDs were
// removed, so stale DAW state falls back to defaults instead of loading
// mismatched values (only spec_range kept: identical items and order).
// Schema stays at version 1.
inline const juce::String specFftSize = "spec_fft_size";
inline const juce::String specSpeed   = "spec_speed";
inline const juce::String specSmooth  = "spec_smooth";
inline const juce::String specTiltDb  = "spec_tilt_db";
// Vertical display window (dBFS). Ranges are disjoint by construction —
// top in {0..-40}, bottom in {-60..-130} — so bottomDb < topDb always holds,
// including the narrow zoom Top=-40 / Bottom=-60.
inline const juce::String specTop    = "spec_top";
inline const juce::String specBottom = "spec_bottom";
} // namespace ids

// Shared choice item lists so the layout and the settings panel cannot drift.
inline juce::StringArray specFftSizeItems() { return { "2048", "4096", "8192", "16384" }; }
inline juce::StringArray specSmoothItems()  { return { "Off", "1/12 octave", "1/6 octave", "1/3 octave", "1 octave" }; }
inline juce::StringArray specTiltDbItems()  { return { "0", "3", "4.5", "6" }; }
inline juce::StringArray specTopItems()     { return { "0", "-10", "-20", "-30", "-40" }; }
inline juce::StringArray specBottomItems()  { return { "-60", "-70", "-80", "-90", "-100", "-110", "-120", "-130" }; }

// Identifies the parameter-schema version inside saved state.
inline constexpr const char* kSchemaVersionLabel = "schema_version";
inline constexpr int         kSchemaVersion = 1;

/// Builds the full APVTS parameter layout (M1: one band + global controls).
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace accent::params