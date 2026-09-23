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

/// Central detector/dynamics configuration. Every internal timing constant
/// lives here — no scattered literals in the implementation. Shaped for a
/// future multiband derivation/override per band.
struct DetectorConfig {
    // 2 ms lookahead (toggleable): detector reads ahead, gain hits delayed
    // audio. Default ON; exact zero-latency path when disabled.
    float lookaheadMs = 2.0f;
    // Three power-envelope followers (per channel, independent dual-mono).
    float fastAttackMs      = 0.5f;   // onset capture (lookahead absorbs lag)
    float fastReleaseMs     = 10.0f;  // eased LF ripple; closing owned below
    float referenceAttackMs = 10.0f;  // near-term body/context
    float referenceReleaseMs = 35.0f;
    float slowAttackMs      = 120.0f; // longer-term sustain context
    float slowReleaseMs     = 350.0f;
    // Deterministic attack-window closing: peak-hold + fixed exponential
    // decay back toward unity. Owns the closing shape (not the smoother).
    float attackDecayMs = 8.0f;
    // Soft knee (dead zone) for contrasts: suppresses numerical/noise
    // modulation. Never caps large genuine contrasts (no upper clamp).
    float contrastKneeDb = 0.5f;
    // Silence suppression window (slow AND reference power dBFS): broad,
    // soft, multiplicative only — never a hard gate, never the sustain model.
    float silenceFloorDb = -90.0f;
    float silenceFullDb  = -70.0f;
    // Safety smoother for targetGainDb (zipper/noise suppression only —
    // the envelope relationships drive the trajectory, not this ramp).
    float gainAttackMs  = 0.5f;
    float gainReleaseMs = 1.0f;
    // Final safety clamp for the combined dB target (only limit allowed).
    float gainMinDb = -18.0f;
    float gainMaxDb = +18.0f;
    // Path-alignment crossfade on lookahead toggle (click-free).
    float alignTimeMs = 10.0f;
    // Guards log(0), ratios and denormals.
    float epsilon = 1e-12f;
};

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
    bool  lookaheadEnabled = true; // 2 ms feed-forward detector (APVTS mirror)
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
    // Offline/analysis only (never published to SharedState/UI): per-block
    // peak of |instantaneous target gain| and of the smoothed-gain
    // sample-to-sample delta. Used by the developer validation harness.
    float maxTargetDb = 0.0f;
    float maxSlewDb   = 0.0f;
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
    [[nodiscard]] int latency() const noexcept {
        return lookaheadEnabled_ ? lookaheadSamples_ : 0;
    }
    [[nodiscard]] static constexpr int maxBands() noexcept { return kMaxBands; }
    [[nodiscard]] DetectorConfig detectorConfig() const noexcept { return detectorCfg_; }
    /// Mirrors the persisted lookahead toggle (plugin calls in prepare and on
    /// toggle so reported latency and the align crossfade start correctly).
    void setLookaheadEnabled(bool on) noexcept;

private:
    struct Channel {
        Smoother attackGain;    // retained: prepared/reset (legacy param path)
        Smoother sustainGain;   // retained: prepared/reset (legacy param path)
        Smoother outputGain;    // smoothed output trim
        Smoother mixValue;      // smoothed dry/wet
        Smoother bypassLevel;   // 1 = process, 0 = transparent
        float fastPower = 0.0f;      // fast power envelope (per channel)
        float referencePower = 0.0f; // near-term body/context (per channel)
        float slowPower = 0.0f;      // longer-term sustain context (per channel)
        float dynGainDb = 0.0f;      // smoothed dynamic gain (dB, 0 = unity)
        float attackHoldDb = 0.0f;   // peak-held attack target, fixed decay
        // Path-alignment crossfade (per channel like every other smoother:
        // a shared sample-stepped smoother would advance once per channel
        // per sample, so channels would hear different blends mid-toggle).
        Smoother alignMix;
        std::vector<float> delayBuf_; // lookahead audio delay (prepare-sized)
        int delayPos = 0;            // write index into delayBuf_
    };

    static constexpr float kParamTimeMs       = 30.0f;
    static constexpr float kBypassTimeMs      = 8.0f;

    std::vector<Channel> channels_;
    Meters meters_{};
    float sampleRate_ = 0.0f;
    int   numChannels_ = 0;

    DetectorConfig detectorCfg_{};
    bool lookaheadEnabled_ = true; // latched per block + via setter
    int lookaheadSamples_ = 0;     // integer delay for the current rate

    // Precomputed one-pole coefficients from prepare (sample-rate aware).
    float fastAttC_ = 1.0f;
    float fastRelC_ = 1.0f;
    float refAttC_ = 1.0f;
    float refRelC_ = 1.0f;
    float slowAttC_ = 1.0f;
    float slowRelC_ = 1.0f;
    float gainAttC_ = 1.0f;
    float gainRelC_ = 1.0f;
    float attackDecayC_ = 1.0f; // fixed exponential closing of the attack hold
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