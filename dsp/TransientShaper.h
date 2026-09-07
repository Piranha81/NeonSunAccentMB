// TransientShaper.h — pure C++20 transient/sustain gain-splitting shaper.
//
// This file must stay free of any JUCE dependency. It consumes plain structs
// and raw audio buffers and runs entirely on the real-time thread (pre-allocated
// state, no allocation, no locks, no exceptions).
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "SmoothedValue.h"

namespace neon::accent::dsp {

/// Maximum number of future crossover bands. M1 activates band 0 only; the
/// constant keeps the parameter/DSP layout stable for later milestones.
constexpr int kMaxBands = 4;

/// Convert a bipolar gain in dBs to a linear multiply.
[[nodiscard]] inline float dbToLinear(float db) noexcept {
    return std::pow(10.0f, 0.05f * db);
}

constexpr float kAttackDbFloor   = -15.0f;
constexpr float kAttackDbCeil    = +15.0f;
constexpr float kSustainDbFloor  = -24.0f;
constexpr float kSustainDbCeil   = +24.0f;
constexpr float kOutputDbFloor   = -24.0f;
constexpr float kOutputDbCeil    = +12.0f;

/// Per-band controls. 0 dB attack/sustain is neutral for that band.
struct BandControls {
    float attackDb   = 0.0f;
    float sustainDb  = 0.0f;
    bool  disabled   = false; // double-click reset: module off, meter frozen
};

/// Whole-shape parameter set delivered by the plugin each block.
struct Controls {
    std::array<BandControls, kMaxBands> bands{};
    float mix      = 1.0f;  // 0..1 dry/wet
    float outputDb = 0.0f;  // -24..+12 post gain
    bool  bypass   = false; // global bypass (click-free ramp)
};

/// Peak modulation gains within the last processed block (legacy, param-derived).
/// Neutral = 1.0; an emphasized band reads > 1.0, de-emphasized < 1.0.
/// NOTE: These mirror the user-set parameter targets (smoothed). They do NOT
/// represent measured audio activity and must not drive future meters alone.
struct Meters {
    float attackPeak  = 1.0f;
    float sustainPeak = 1.0f;
    // Actual real-time DSP processing amount applied to audio, in dB, per section.
    // 0.0 = no input, bypassed/disabled, or no gain/cut actually applied.
    // Driven only by measured signal + applied gain, never by the parameter alone.
    // Intended for the future meter glow; box geometry uses the user parameter only.
    float attackProcDb  = 0.0f;
    float sustainProcDb = 0.0f;
};

class TransientShaper {
public:
    TransientShaper() = default;
    TransientShaper(const TransientShaper&) = delete;
    TransientShaper& operator=(const TransientShaper&) = delete;

    void prepare(float sampleRate, int maxBlockSize, int numChannels) noexcept;
    void reset() noexcept;

    /// `in` and `out` may alias (in-place processing). numChannels must be the
    /// count prepared for. Returns nothing; meters are read out afterwards.
    void process(const float* const* in, float* const* out,
                 int numSamples, int numChannels,
                 const Controls& c) noexcept;

    [[nodiscard]] const Meters& meters() const noexcept { return meters_; }
    [[nodiscard]] int latency() const noexcept { return 0; }
    [[nodiscard]] static constexpr int maxBands() noexcept { return kMaxBands; }

private:
    struct Channel {
        Smoother attackGain;    // smoothed attack multiplier
        Smoother sustainGain;   // smoothed sustain multiplier
        Smoother outputGain;    // smoothed output trim
        Smoother mixValue;      // smoothed dry/wet
        Smoother bypassLevel;   // 1 = process, 0 = transparent
        float detector = 0.0f;  // fast peak envelope
        float floor    = 0.0f;  // slow sustain floor
    };

    static constexpr float kDetectorAttackMs  = 1.0f;
    static constexpr float kDetectorReleaseMs = 40.0f;
    static constexpr float kParamTimeMs       = 30.0f;
    static constexpr float kBypassTimeMs      = 8.0f;

    std::vector<Channel> channels_;
    Meters meters_{};
    float sampleRate_ = 0.0f;
    int   numChannels_ = 0;

    // Precomputed envelope one-pole coefficients (from prepare).
    float detAttC_ = 1.0f;
    float detRelC_ = 1.0f;
    float floorRiseC_ = 1.0f;
    float floorFallC_ = 1.0f;
};

/// Flush a float value to zero if it fell below the denormal threshold.
[[nodiscard]] inline float flushDenormal(float v) noexcept {
    return (std::fabs(v) < 1e-30f) ? 0.0f : v;
}

} // namespace neon::accent::dsp

// Compatibility alias so plugin code can use `accent::dsp` without the `neon::` prefix.
namespace accent {
    namespace dsp = neon::accent::dsp;
}