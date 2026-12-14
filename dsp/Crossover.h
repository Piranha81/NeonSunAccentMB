// Crossover.h — real-time-safe variable-band LR4 crossover infrastructure.
//
// Minimum-phase 4th-order Linkwitz-Riley splits (24 dB/oct): each node
// cascades two identical 2nd-order Butterworth sections (RBJ cookbook,
// Q = 1/sqrt(2)) for the lowpass and two for the highpass. Step 4B wires
// the splits as a PHASE-ALIGNED parallel network (not a nested tree):
// every band crosses every boundary exactly once (HP pairs below its slot,
// one LP pair at its top edge) plus an all-pass compensation pair-sum for
// every boundary above it, so the ensemble sums to one common allpass.
// Band magnitudes are exactly the nested-tree shapes; only the phases are
// repaired (nested trees ripple at close spacings — see the handoff doc).
//
// Up to kMaxXovers nodes => up to kMaxBands bands. Split+sum unity only
// (a later step applies per-band gains between split() and the sum).
// No latency is added (IIR only).
//
// Real-time rules: prepare() preallocates everything (dual filter banks x
// channels x 5 nodes, incl. compensation states); process never allocates,
// locks, or does I/O. Must stay free of any JUCE dependency (see
// TransientShaper.h).
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "SmoothedValue.h"

namespace neon::accent::dsp {

/// Maximum crossover nodes (=> kMaxBands bands). Fixed at compile time so
/// APVTS slots and all state can be preallocated; the active count is
/// runtime-variable (0 = bypassed, bit-identical passthrough).
constexpr int kMaxXovers = 5;

// Dormant xover parameter limits (single source of truth; the APVTS ranges
// in plugin/AudioParameters.cpp mirror these).
constexpr float kXoverMinHz   = 25.0f;
constexpr float kXoverMaxHz   = 20000.0f;
constexpr float kXoverMinRatio = 2.0f; // one octave between adjacent nodes

/// Coerced node target: enabled frequencies sorted low..high with the
/// minimum adjacent ratio enforced. Pure function so the plugin (audio
/// thread, no allocation) and the harness share one implementation.
struct XoverTarget {
    int count = 0;
    std::array<float, kMaxXovers> hz{};
};

[[nodiscard]] inline XoverTarget
normalizeXoverNodes(const bool* enabled, const float* hz) noexcept {
    XoverTarget t;
    // Collect enabled, clamped to range (insertion sort: at most 5).
    for (int i = 0; i < kMaxXovers; ++i) {
        if (!enabled[i])
            continue;
        float f = hz[i];
        f = (f < kXoverMinHz) ? kXoverMinHz : (f > kXoverMaxHz ? kXoverMaxHz : f);
        int p = t.count;
        while (p > 0 && t.hz[p - 1] > f) {
            t.hz[p] = t.hz[p - 1];
            --p;
        }
        t.hz[p] = f;
        ++t.count;
    }
    // Enforce the minimum adjacent ratio by raising (deterministic). A final
    // hard clamp keeps the top inside the range if raising overshoots; only
    // reachable via pathological host automation (the setter level clamps).
    for (int i = 1; i < t.count; ++i) {
        const float need = t.hz[i - 1] * kXoverMinRatio;
        if (t.hz[i] < need)
            t.hz[i] = need;
    }
    for (int i = 0; i < t.count; ++i)
        if (t.hz[i] > kXoverMaxHz)
            t.hz[i] = kXoverMaxHz;
    return t;
}

/// Variable LR4 splitting tree with click-free reconfiguration.
///
/// Dual-bank design: bank P holds the pre-change sound, bank S the target.
/// Output = (1-a)*sum(P) + a*sum(S) with a 10 ms per-channel crossfade.
/// S states are always preserved across retunes (even topology changes):
/// snapping them would jump the output through any nonzero blend weight;
/// old states in new filters converge within milliseconds under the blend.
/// When settled with zero nodes the caller gates around processSample, so
/// the bypass path costs ~nothing and stays bit-identical.
class Crossover {
public:
    Crossover() = default;
    Crossover(const Crossover&) = delete;
    Crossover& operator=(const Crossover&) = delete;

    void prepare(float sampleRate, int numChannels, float fadeMs,
                 float slewOctPerSec) noexcept;
    void reset() noexcept;

    /// Per-block target from Controls (sorted, coerced plugin-side).
    /// Starts (or re-targets) the ~10 ms blend when the key changes.
    /// Effective node frequencies slew toward the target (octaves/sec
    /// limit), so coefficients never teleport; blockSize carries the
    /// calling block length for a time-consistent slew step.
    /// NOTE (4B): blockSize parameter added for the slew step; callers
    /// pass their processing block size (see TransientShaper::process).
    /// Returns true when the blend (re)started from a P snapshot this
    /// call (Step 4C: the owner freezes per-band gains for the P bank then).
    /// Plain bool (no nodiscard) so existing callers ignoring it stay clean.
    bool setTarget(int count, const float* hz, int blockSize) noexcept;

    /// True while any filtering must be evaluated (blending or nodes on).
    /// When false with zero nodes the caller passes audio through untouched.
    [[nodiscard]] bool engaged() const noexcept {
        return blending_ || sCount_ > 0;
    }
    /// Sounding band count (S bank; 1 when gated).
    [[nodiscard]] int soundingBands() const noexcept { return sCount_ + 1; }
    /// Pre-change band count (P bank; meaningful while blending).
    [[nodiscard]] int prevBands() const noexcept { return pBank_.count + 1; }

    /// Per-sample split+sum with blend (call only when engaged()).
    [[nodiscard]] float processSample(int chIdx, float x) noexcept;

    /// Split x through the sounding (S) bank into bands[0..kMaxBands).
    /// Returns the band count. Step 4C: the sidechain tree and the
    /// analysis harness read UNDELAYED band signals through this.
    int splitSounding(int chIdx, float x, float* bands) noexcept;

    /// Per-sample split of BOTH banks for per-band shaping (Step 4C).
    /// Advances the blend exactly once (same timing as processSample):
    /// fills bandsS[0..sCount] always; fills bandsP[0..pCount] and returns
    /// the blend weight a while blending, else returns 1.0 (S only).
    /// The caller applies per-band gains to each bank's bands and mixes
    /// (1-a)*sumP + a*sumS itself. Call only when engaged().
    float splitBlended(int chIdx, float x, float* bandsP, float* bandsS) noexcept;

private:
    friend struct AccentTrace;
    struct Bank {
        int count = 0;
        std::array<float, kMaxXovers> freqs{};
        // Per-node section coefficients (shared across channels).
        struct Coeffs { float b0, b1, b2, a1, a2; };
        std::array<Coeffs, kMaxXovers> lp{};
        std::array<Coeffs, kMaxXovers> hp{};
    };
    struct Channel {
        // Filter states for both banks: [bank][node][8] =
        // LP z1/z2 x2 sections, then HP z1/z2 x2 sections (chain + band LPs).
        float st[2][kMaxXovers][8]{};
        // Compensation states: [bank][band][node][8] = LP z1/z2 x2, then
        // HP z1/z2 x2, of the pair-sum S_j = LP4_j + HP4_j applied to band
        // b. Band slots run 0..kMaxXovers (== kMaxBands - 1, statically
        // tied in TransientShaper.h); only node > band slots sound.
        float cst[2][kMaxXovers + 1][kMaxXovers][8]{};
        Smoother blend; // 0 = P sound, 1 = S sound
    };

    static void design(float sampleRate, float freqHz,
                       Bank::Coeffs& lp, Bank::Coeffs& hp) noexcept;
    // Record the target key (count + freqs) for change detection.
    static void retuneTarget(Bank& b, int count, const float* hz) noexcept;
    // (Re)design section coefficients from the EFFECTIVE (slewed) freqs.
    static void retuneCoeffs(Bank& b, float sampleRate, int count,
                             const float* hz) noexcept;
    // One LR4 pair (two identical cascaded sections) through 4 state floats.
    static float runPair(const Bank::Coeffs& k, float* st, float x) noexcept;
    // Pair-sum S_j = LP4_j + HP4_j (the all-pass compensation factor at
    // node j), with its own states (first 4 = LP path, next 4 = HP path).
    static float runComp(const Bank& b, int node, float* st, float x) noexcept;
    // Evaluate one bank's compensated network for channel ch into
    // bands[0..count]. bankIdx selects the state bank (0 = P, 1 = S).
    // Returns the top band (callers that only need bands[] ignore it).
    float evalBank(const Bank& b, int bankIdx, int ch, float x,
                   float* bands) noexcept;
    [[nodiscard]] float evalBankSum(const Bank& b, int bankIdx, int ch,
                                    float x) noexcept;

    float sampleRate_ = 0.0f;
    float slewOctPerSec_ = 40.0f;
    std::vector<Channel> channels_;
    Bank pBank_{}; // pre-change sound during a blend
    Bank sBank_{}; // target bank (freqs = target; coeffs = slewed)
    int sCount_ = 0;
    bool blending_ = false;
    // Effective (slewed) sounding frequencies for the S bank. Newly
    // activated slots snap to target; sounding slots glide toward it.
    float slewHz_[kMaxXovers]{};
};

} // namespace neon::accent::dsp

namespace accent {
    namespace dsp = neon::accent::dsp;
}
