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

#include "Crossover.h"
#include "SmoothedValue.h"

namespace neon::accent::dsp {

/// Maximum crossover bands (Step 4A: up to 5 nodes => up to 6 bands).
/// Band 0 carries the audible full-band path; bands 1..5 hold dormant
/// parameters until per-band processing arrives (Step 4C). NOTE: the
/// multiband-handoff doc still quotes the M1 reservation of 4 — superseded
/// here by the user-approved 4A decision (6 bands), recorded in the report.
constexpr int kMaxBands = 6;
// Band slots 0..kMaxXovers double as the compensation index range.
static_assert(kMaxXovers + 1 == kMaxBands,
              "crossover compensation slots must cover all bands");

/// Per-band envelope-timing scale (Step 4C): M = active bands (nodes+1),
/// i = slot 0..M-1 (0 = lowest). M == 1 is exactly 1.0 (full-band
/// constants, bit-identical); M >= 2 gives band0 x4 .. top x0.25 with
/// geometric interpolation (4^((M-1-2i)/(M-1))). Pure function so the
/// harness unit-tests the table without running audio.
[[nodiscard]] inline float bandTimeScale(int numBands, int band) noexcept {
    if (numBands <= 1)
        return 1.0f;
    const int m = (numBands < 2) ? 2 : ((numBands > kMaxBands) ? kMaxBands : numBands);
    const int i = (band < 0) ? 0 : ((band > m - 1) ? m - 1 : band);
    const float expo = (float)(m - 1 - 2 * i) / (float)(m - 1);
    return std::pow(4.0f, expo);
}

/// Per-band attack-decay time: 8 ms * sqrt(scale) (M = 3: 16/8/4 ms).
/// Knee, exponent mapping, clamps and the gain smoother stay GLOBAL.
[[nodiscard]] inline float bandDecayMs(float attackDecayMs, float scale) noexcept {
    return attackDecayMs * std::sqrt(scale);
}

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
    // Step 4N26 sustain presence gate (relative anchor — no absolute dBFS).
    // The sustain contrast loses meaning once the fast envelope has fallen
    // far below the slow one: the running material ended while the slow
    // context is still parked high — the exact state that pins the target
    // at gainMinDb across gaps and whiplashes the next onset (root cause
    // measured in 4N24/4N25). Keying on slow-vs-fast instead of the
    // silence window's absolute power floor keeps the gate framing on the
    // material's own dynamics: material near the fast envelope keeps the
    // gate fully open, stemming the term the moment the fast envelope
    // collapses. Shape: 1.0 at slowDb - fastDb <= contrastGateDb, fading
    // over contrastGateWidthDb; then one-pole time smoothing (gateOpenMs /
    // gateCloseMs, band time-scaled like the other per-band times). No
    // latch, no new parameters (compile-time constants here; census stays
    // 58 / schema 5). Values derived from the 4N26 contrast campaign.
    float contrastGateDb = 14.0f;
    float contrastGateWidthDb = 6.0f;
    float gateOpenMs = 2.0f;
    float gateCloseMs = 2.0f;
    // Safety smoother for targetGainDb (zipper/noise suppression only —
    // the envelope relationships drive the trajectory, not this ramp).
    float gainAttackMs  = 0.5f;
    float gainReleaseMs = 1.0f;
    // Final safety clamp for the combined dB target (only limit allowed).
    float gainMinDb = -18.0f;
    float gainMaxDb = +18.0f;
    // Path-alignment crossfade on lookahead toggle (click-free).
    float alignTimeMs = 10.0f;
    // Crossover reconfiguration crossfade on node add/remove or frequency
    // move (click-free). New constant for 4A; no existing timing is altered.
    float xoverFadeMs = 10.0f;
    // Crossover retune slew limit, octaves per second (Step 4B): effective
    // node frequencies glide toward the target at most this fast, so even
    // block-rate full-range teleportation becomes bounded small steps per
    // block instead of one full-range filter jump. Ramps and musical moves
    // (few oct/s) track with negligible lag; only teleports get eased.
    // 10 oct/s keeps block-alternating min/max torture under the 3x click
    // bound (measured); new slots still snap (masked by blend-from-0).
    float xoverSlewOctPerSec = 10.0f;
    // Step 4E base times (multiband ONLY — the gated full-band path ignores
    // them, so zero-node output stays bit-identical). Per-band actual times
    // scale by the band's timing scale: holdMs_b = holdMs * scale_b (and
    // likewise for sustainDelayMs). Standard timing scales NEITHER. The
    // developer test hook setHoldDelayMs() zeroes them for the 4D-identity
    // regression; the plugin never calls it.
    float holdMs = 5.0f;          // attack peak-hold freeze after each new peak
    float sustainDelayMs = 20.0f; // sustain-term 0->1 ramp after each new peak
    // Step 4M1 timing modes (rename + role swap, values verbatim from 4E):
    // the relaxed set is the STANDARD (default); the former standard set is
    // the opt-in AGGRESSIVE mode. Release times (fast/ref/slow release +
    // attack-decay) multiply by standardReleaseFactor when NOT aggressive;
    // attack times, hold and sustain-delay do not scale either way. The
    // contrast exponent divisor is aggressiveExponentDiv at the aggressive
    // end, standardExponentDiv at the standard end (softer gain per
    // contrast, ~40% less max gain). 2x release lands at ~100-200 ms
    // (loudness integration zone), reducing perceived distortion; Aggressive
    // preserves the former default attack punch.
    float standardReleaseFactor = 2.0f;
    float aggressiveExponentDiv = 6.0f;  // the punchy law, opt-in since 4M1
    float standardExponentDiv = 10.0f;
    // Guards log(0), ratios and denormals.
    float epsilon = 1e-12f;
};

/// Per-band controls. 0 dB attack/sustain is neutral for that band.
struct BandControls {
    float attackDb   = 0.0f;
    float sustainDb  = 0.0f;
    bool  disabled   = false; // double-click reset: module off, meter frozen
    // Step 4D: dormant routing flags (persisted APVTS, UI-invisible).
    // Muted bands are excluded from the output sum; when any SOUNDING slot
    // is soloed, only soloed (and unmuted) bands reach the sum. Mute wins
    // over solo on the same band. Evaluated in the multiband branch only —
    // the gated full-band path ignores them (bit-identical by construction).
    bool  mute = false;
    bool  solo = false;
    // Step 4M1: Aggressive toggle (persisted APVTS band_N_relax — the ID is
    // frozen, ON = aggressive). Default OFF = the relaxed standard timing:
    // release-only 2x + softer exponent (divisor 10 vs 6) for this band;
    // hold/sustain-delay unaffected. Multiband branch only — the gated
    // full-band path ignores it (bit-identical by construction).
    // Toggled click-free via a ~10 ms divisor ramp (stdAmt_).
    bool  aggressive = false;
};

/// Per-band audibility weights for the multiband sum (Step 4D). Pure
/// function so the harness unit-tests the routing without running audio.
/// soundingBands = M (only slots < M are evaluated); non-sounding slots
/// read 1.0 (unused by the sum). Solo is scoped to sounding slots, so
/// soloing a dormant slot is an audible no-op; mute wins over solo.
inline void soloMuteWeights(int soundingBands, const bool* mute,
                            const bool* solo, float* weights) noexcept {
    const int m = (soundingBands < 1) ? 1
        : ((soundingBands > kMaxBands) ? kMaxBands : soundingBands);
    bool anySolo = false;
    for (int b = 0; b < m; ++b)
        anySolo = anySolo || solo[b];
    for (int b = 0; b < kMaxBands; ++b) {
        if (b >= m) { weights[b] = 1.0f; continue; }
        if (mute[b]) { weights[b] = 0.0f; continue; }
        weights[b] = (!anySolo || solo[b]) ? 1.0f : 0.0f;
    }
}

/// Whole-shape parameter set delivered by the plugin each block.
struct Controls {
    std::array<BandControls, kMaxBands> bands{};
    float mix      = 1.0f;  // 0..1 dry/wet
    float outputDb = 0.0f;  // -24..+12 post gain
    bool  bypass   = false; // global bypass (click-free ramp)
    bool  lookaheadEnabled = true; // 2 ms feed-forward detector (APVTS mirror)
    // Crossover node target (Step 4A): ascending Hz, already coerced
    // plugin-side (sorted, min-ratio). 0 = bypassed, bit-identical path.
    std::array<float, kMaxXovers> xoverHz{};
    int numXovers = 0; // active node count, 0..kMaxXovers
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
    // Step 4D per-band meters (published to SharedState, observation-only).
    // bandGainDb[b]: peak |smoothed applied gain| over the block, in dB —
    // the band's dynGainDb trajectory (safety smoother 0.5/1.0 ms), same
    // per-block cadence as maxTargetDb. bandPeak[b]: peak |shaped band
    // sample| over the block, linear, for the future UI. Inactive
    // (non-sounding) slots report identity (0 dB gain, 0 peak); the
    // zero-node full-band path leaves all six at identity. Muted or
    // soloed-out bands still report (processing runs; routing only gates
    // the sum). Appended after all prior fields: existing offsets stay.
    std::array<float, kMaxBands> bandGainDb{};
    std::array<float, kMaxBands> bandPeak{};
};

#ifdef ACCENT_DIAG
// ============================================================================
// 4N25/4N26 DIAGNOSTIC-ONLY per-detector-call snapshot (compile-time flag
// ACCENT_DIAG). Filled by TransientShaper::detectorCore when the caller
// passes a capture slot; read by the developer validation harness to trace
// when deep gain cuts engage relative to signal presence (4N25) and to
// record the sustain-gate contrast distribution (4N26). Compiled out of
// every production preset; removed together with the flag.
// ============================================================================
struct DiagCapture {
    float refDb = 0.0f;      // reference envelope power-dB at this sample
    float slowDb = 0.0f;     // slow envelope power-dB
    float gateSlow = 1.0f;   // silence-window weight, slow side (0..1)
    float gateRef = 1.0f;    // silence-window weight, ref side (0..1)
    float susGate = 1.0f;    // 4E sustain-onset ramp weight (0..1)
    float atkTermDb = 0.0f;  // attack term dB pre-gates (hold trajectory)
    float susTermDb = 0.0f;  // sustain term dB after 4E ramp, pre-gates
    float preTargetDb = 0.0f;  // combined target BEFORE silence gates
    float postTargetDb = 0.0f; // combined target AFTER gates, BEFORE clamp
    // 4N26 additions: sustain presence gate evidence. contrastDb is the
    // slowDb - fastDb anchor the gate keys on; gateT/gate are the gate's
    // per-sample target and time-smoothed state (last of prior calls only —
    // histogram/sub-sample statistics for 4N25 work; Diag::contrastHist).
    float fastDb = 0.0f;     // fast envelope power-dB
    float contrastDb = 0.0f; // slowDb - fastDb (presence-gate anchor)
    float gateT = 1.0f;      // presence-gate target weight this sample
    float gate = 1.0f;       // presence-gate state after time smoothing
};
#endif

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
    /// Test/dev hook (Step 4E): override the hold/sustain-delay base times
    /// in ms. The plugin never calls this (hold/delay are not parameters).
    /// (0, 0) reproduces the 4D trajectory exactly (regression anchor);
    /// negative values leave that field at its configured default.
    /// Takes effect on the next processed block (samples derived per block).
    void setHoldDelayMs(float holdMs, float susDelayMs) noexcept;

private:
    friend struct AccentTrace;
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
        // Step 4N26 sustain presence gate (time-smoothed 0..1 weight on the
        // sustain term). Full-band state lives here like every other
        // detector state; seeded across topology handoffs for continuity.
        float presenceGate = 1.0f;
        // Step 4E counter binding slots. The full-band path always passes
        // holdSamples = susDelaySamples = 0, so the shared core never reads
        // or writes these (zeroed in prepare, otherwise untouched) — they
        // exist only so the reference parameters have something to bind to.
        int holdLeft4e = 0;
        int susSince4e = 0;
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
    // Variable LR4 splitter (Step 4A: split+sum unity; Step 4C applies
    // per-band gains between split and sum). Audio tree runs on the
    // aligned (delayed-when-ON) path; adds no latency.
    Crossover xover_{};
    // Sidechain tree (Step 4C): independent instance + states, fed the
    // UNDELAYED input; its S-bank bands drive the linked band detectors.
    // Driven with the same per-block target so its slew trajectory matches
    // the audio tree's; its blend is never read (S bank only).
    Crossover scXover_{};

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
    // 4N26 presence-gate full-band coefficients (band rows carry their own).
    float gateOpenC_ = 1.0f;
    float gateCloseC_ = 1.0f;

    /// Per-band envelope coefficients for one (M, slot) cell: same seven
    /// followers as the full-band path, precomputed in prepare() for every
    /// M = 1..6 (row 1 reproduces the full-band constants bit-exactly).
    /// Knee/exponents/clamps/gain smoother are GLOBAL (members above).
    struct BandCoeffs {
        float fastAtt = 1.0f, fastRel = 1.0f;
        float refAtt = 1.0f, refRel = 1.0f;
        float slowAtt = 1.0f, slowRel = 1.0f;
        float decay = 1.0f;
        // Step 4N26 presence-gate one-pole coefficients (time-scaled like
        // the envelope releases; row 1 = full-band constants exactly).
        float gateOpen = 1.0f, gateClose = 1.0f;
    };
    // [M][slot], M = 1..kMaxBands (row 0 unused); only slots < M sound.
    BandCoeffs bandTable_[kMaxBands + 1][kMaxBands]{};

    /// Linked per-band detector state (Step 4C): ONE envelope set per band
    /// fed with max(L, R) band power, so both channels share the band's
    /// gain trajectory. Silent while zero nodes sound (full-band path owns
    /// detection then, bit-identical to before).
    struct BandDet {
        float fastPower = 0.0f;
        float refPower = 0.0f;
        float slowPower = 0.0f;
        float holdDb = 0.0f;    // peak-held attack target (per-band decay)
        float dynGainDb = 0.0f; // smoothed dynamic gain (global smoother)
        float gainLin = 1.0f;   // current linear gain (both channels)
        // 4N26 sustain presence gate state (same law as the full-band
        // member; seeded across 0->N / N->0 handoffs for continuity).
        float presenceGate = 1.0f;
        // Step 4E per-band counters (the only new state this step adds):
        // holdLeft freezes the peak hold (samples remaining); susSincePeak
        // counts samples since the last new peak for the sustain-delay ramp.
        // Both bounded (holdLeft <= holdSamples, susSincePeak <= susDelay).
        int holdLeft = 0;
        int susSincePeak = 0;
    };
    std::array<BandDet, kMaxBands> bandDet_{};
    // Frozen per-band gains at the last crossover blend restart: the P bank
    // keeps sounding with these while the S bank uses live gains, so the
    // output never snaps (filter-state snapshot equivalent for gains).
    std::array<float, kMaxBands> frozenGain_{
        { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f } };
    int prevNumXovers_ = 0; // topology tracker for band reset/seed
    bool wasXover_ = false; // gate-off tracker (seeds full-band from band 0)
    // Step 4D solo/mute audibility ramps (one per slot, ~10 ms fade
    // convention shared with the xover blend: prepared with xoverFadeMs).
    // Stepped per sample in the band loop; slot-indexed like frozen gains
    // (same weight feeds both blend banks). Untouched at zero nodes.
    std::array<Smoother, kMaxBands> soloW_;
    // Step 4M1 timing-mode ramps (one per slot, ~10 ms): 0 = aggressive
    // (divisor exactly 6), 1 = standard (divisor exactly 10). Ramps the
    // exponent step click-free on mid-block toggles; release-time changes
    // need no ramp (envelope state is continuous, only the rate bends).
    // Stepped per sample in the band loop like soloW_. Untouched at zero
    // nodes. Encoding mirrors the pre-4M1 relax ramp bit-exactly (same
    // init 0, same tau, complementary targets), so matched logical states
    // reproduce identical trajectories from block 0 — see the 4M1 test.
    std::array<Smoother, kMaxBands> stdAmt_;
    // Per-sample scratch (prepare-sized by channel count; reused, never
    // allocated in process): dry, aligned dry, sidechain bands (nch x 6).
    std::vector<float> mbDry_, mbAlign_, mbSide_;

    // Shared detector/gain core: three power envelopes, contrast law,
    // peak-hold attack close, silence gates, ±18 clamp, safety smoother.
    // Full-band AND per-band paths call it with IDENTICAL op order, so the
    // zero-node path stays bit-identical. Returns the linear gain; effA /
    // effS / target feed the caller's metering. gainActive=false takes the
    // settled-neutral fast path (envelopes still track for instant
    // re-engagement; gain math is identically unity and skipped).
    // Step 4E tail parameters (multiband only — the full-band path passes
    // holdSamples = susDelaySamples = 0, which selects the legacy op order
    // exactly: immediate decay, sustain gate x1.0): holdSamples freezes
    // each new attack peak for that many samples (holdLeft counts down);
    // susDelaySamples ramps the sustain term 0->1 over that many samples
    // after each new peak (susSincePeak counts up, clamped). The sustain
    // counter also resets on re-engagement (see the !gainActive branch),
    // so automation engages swell-free.
    static float detectorCore(const DetectorConfig& dc, float power,
                              float atkExp, float susExp,
                              const BandCoeffs& ke,
                              float gainAttC, float gainRelC,
                              float& fast, float& ref, float& slow,
                              float& hold, float& dyn,
                              float& effA, float& effS, float& target,
                              float& maxTargetDb, float& maxSlewDb,
                              bool gainActive,
                              int holdSamples, int& holdLeft,
                              int susDelaySamples, int& susSincePeak,
                              float& presenceGate
#ifdef ACCENT_DIAG
                              , DiagCapture* cap = nullptr
#endif
                              ) noexcept;
    void resetBandDets() noexcept; // all linked states to neutral (unity)
    void seedBandsFromFullBand(int chCount) noexcept; // 0->N continuity
    void seedFullBandFromBand0(int chCount) noexcept; // N->0 continuity

public:
#ifdef ACCENT_DIAG
    // ==================================================================
    // 4N24 DIAGNOSTIC-ONLY capture (compile-time flag ACCENT_DIAG).
    // Compiled out of every production preset; removed together with the
    // flag. Never read by the plugin; public only so the developer
    // validation harness can quantify band gain ranges, target clamping
    // and metered applied amounts over a run (distortion diagnosis step).
    // ==================================================================
    struct Diag {
        float fbMinDb = 0.0f, fbMaxDb = 0.0f; // full-band dyn gain run min/max
        float bandMinDb[kMaxBands]{};         // per-band dyn gain run min/max
        float bandMaxDb[kMaxBands]{};
        int   bandActive[kMaxBands]{};        // per-band samples with active gain math
        float minTargetDb = 0.0f;             // min/max combined target dB (0 = none)
        float maxTargetSigDb = 0.0f;
        int   clampLowCount = 0;              // samples whose target hit a clamp
        int   clampHighCount = 0;
        float atkProcMinDb = 0.0f;            // metered actual applied dB extremes
        float atkProcMaxDb = 0.0f;
        float susProcMinDb = 0.0f;
        float susProcMaxDb = 0.0f;
        // 4N26 contrast distribution (per-sample slowDb - fastDb across all
        // sounding detectors): 6 dB buckets, 0..72, last bucket = >= 72.
        static constexpr int kContrastBins = 13; // 0..11 scaled + overflow
        static constexpr float kContrastBinDb = 6.0f;
        int contrastHist[kContrastBins]{};
        DiagCapture fbCap;                    // last-call snapshots (4N25)
        DiagCapture bandCap[kMaxBands]{};
    };
    Diag diag{};                      // aggregates over a run; diagReset()
    void diagReset() noexcept;        // zeroes the aggregate before a run
#endif

private:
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
