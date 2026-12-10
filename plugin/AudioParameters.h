// AudioParameters.h — stable, versioned APVTS parameter definition.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace accent::params {

// Stable snake_case IDs. Bands are indexed so multiband reuses the same
// scheme with band_0_.. band_5_.. without breaking automation. Step 4A:
// band_0_* stay public exactly as before; bands 1..5 are dormant
// (persisted, non-automatable, UI-invisible) until per-band processing (4B).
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
// Step 4D dormant routing flags (persisted, non-automatable, UI-invisible).
// Muted bands leave the output sum; solo scopes the sum to soloed+unmuted
// sounding bands (mute wins on the same band). Defaults keep neutrality.
inline juce::String bandMute(int band) {
    return "band_" + juce::String(band) + "_mute";
}
inline juce::String bandSolo(int band) {
    return "band_" + juce::String(band) + "_solo";
}
// Step 4M1 Aggressive toggle. The ID is frozen ("band_N_relax", never
// renamed — AGENTS.md) but the meaning flipped: ON = Aggressive timing,
// OFF (default) = the relaxed standard timing (release-only 2x + softer
// exponent, divisor 10 vs 6; hold/sustain-delay unaffected). Persisted,
// non-automatable. State-break vs pre-4M1 sessions is accepted (dev builds
// only): a stored true now selects the punchy set, not the relaxed one.
inline juce::String bandRelax(int band) {
    return "band_" + juce::String(band) + "_relax";
}
// Crossover nodes xover_0..xover_4 (Step 4A, dormant layer): enabled is a
// persisted non-automatable setting (lookahead convention); hz is
// automatable 25..20000 Hz. Frequency order defines band slots.
inline juce::String xoverEnabled(int node) {
    return "xover_" + juce::String(node) + "_enabled";
}
inline juce::String xoverHz(int node) {
    return "xover_" + juce::String(node) + "_hz";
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
// Step 4H dormant analyzer quality params (persisted, non-automatable,
// UI-invisible until the settings-panel step): STFT overlap and window.
// Order of specWindow items matches dsp::SpecWindow (Hann default).
inline const juce::String specOverlap = "spec_overlap";
inline const juce::String specWindow  = "spec_window";
// Vertical display window (dBFS). Ranges are disjoint by construction —
// top in {0..-40}, bottom in {-60..-130} — so bottomDb < topDb always holds,
// including the narrow zoom Top=-40 / Bottom=-60.
inline const juce::String specTop    = "spec_top";
inline const juce::String specBottom = "spec_bottom";
} // namespace ids

// Shared choice item lists so the layout and the settings panel cannot drift.
// Step 4H: 1024 joins the FFT sizes (default moves 8192 -> 4096 —
// display-only; saved v4 sessions holding index 2 retune resolution
// 8192 -> 4096 on reload, documented in the handoff).
inline juce::StringArray specFftSizeItems() { return { "1024", "2048", "4096", "8192", "16384" }; }
inline juce::StringArray specOverlapItems() { return { "0 %", "50 %", "75 %", "87.5 %" }; }
inline juce::StringArray specWindowItems() { return { "Hann", "Blackman-Harris", "Kaiser", "Flat-top" }; }
inline juce::StringArray specSmoothItems()  { return { "Off", "1/12 octave", "1/6 octave", "1/3 octave", "1 octave" }; }
inline juce::StringArray specTiltDbItems()  { return { "0", "3", "4.5", "6" }; }
inline juce::StringArray specTopItems()     { return { "0", "-10", "-20", "-30", "-40" }; }
inline juce::StringArray specBottomItems()  { return { "-60", "-70", "-80", "-90", "-100", "-110", "-120", "-130" }; }

// Identifies the parameter-schema version inside saved state.
// Step 4A bumps 1 -> 2 (added band_4/5_* + xover_*); Step 4D bumps 2 -> 3
// (added band_0..5_mute/solo); Step 4E bumps 3 -> 4 (added
// band_0..5_relax); Step 4H bumps 4 -> 5 (added spec_overlap/spec_window).
// Older states load with coherent defaults for the missing keys
// (mute/solo default false = neutral; timing flag default false = the 4M1
// relaxed standard; overlap 75 %, window Hann = previous fixed behaviour);
// unknown or future versions are still refused outright (never
// mis-applied).
inline constexpr const char* kSchemaVersionLabel = "schema_version";
inline constexpr int         kSchemaVersion = 5;

/// Builds the full APVTS parameter layout (band 0 + global controls public;
/// bands 1..5 and crossover nodes dormant until later milestones).
juce::AudioProcessorValueTreeState::ParameterLayout createLayout();

} // namespace accent::params