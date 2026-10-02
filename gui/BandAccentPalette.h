// BandAccentPalette.h — fixed per-band accent table (Step 4M2).
//
// Pure function bandAccent(int index) -> juce::Colour. FIXED indexed table
// for bands 0..5 — never generative, never theme-derived, so strip accents
// are stable across sessions and hosts. Construction matches the Theme
// accent-ramp family (S 0.55, L 0.52) so all six read equally on the dark
// background. Out-of-range indices clamp into the table (never crashes).
//
// Reserved: the red sector (~340°-20°) and near-red oranges below ~30° are
// EXCLUDED — red is reserved for the solo/mute state and must stay the most
// prominent colour on screen. Solo/mute/aggressive buttons are never tinted
// by this palette (neutral theme rendering, as before).
//
// Documented deltas vs the brief's seed values:
// - band 3 amber 40° -> 45°: the seed collides with the H=38 theme accent
//   (button ON-states); 45° stays amber while clearly distinct from it.
// - band 5 "~90°-teal side" -> 165° (teal-cyan): 90° is yellow-green, not
//   teal, and would crowd the amber/green neighbours; the teal-side reading
//   keeps every adjacent pair >= 45° apart.
#pragma once
#include <juce_graphics/juce_graphics.h>

namespace accent::gui {

inline juce::Colour bandAccent(int index) noexcept {
    static constexpr float kHues[6] = {
        180.0f, // 0 teal (brand-consistent with the NeonSun logo)
        230.0f, // 1 blue
        285.0f, // 2 violet
        45.0f,  // 3 amber (delta: 40° seed collides with H=38 theme accent)
        120.0f, // 4 green
        165.0f, // 5 teal-cyan (delta: teal-side reading of the seed)
    };
    static constexpr int kBands = 6;
    const int k = juce::jlimit(0, kBands - 1, index);
    return juce::Colour::fromHSL(kHues[k] / 360.0f, 0.55f, 0.52f, 1.0f);
}

} // namespace accent::gui
