// TransientShaper.cpp — implementation of the transient/sustain gain splitter.
#include "TransientShaper.h"

#include <algorithm>

namespace neon::accent::dsp {

namespace {

// One-pole approach coefficient for a time constant `seconds` at `sr`.
constexpr float onePoleCoeff(float sr, float seconds) noexcept {
    return sr > 0.0f && seconds > 0.0f ? 1.0f - std::exp(-1.0f / (sr * seconds))
                                       : 1.0f;
}

constexpr float clamp01(float v) noexcept { return std::clamp(v, 0.0f, 1.0f); }

// Continuous 0..1 step with smooth edges (no hard threshold).
inline float smoothstep(float a, float b, float x) noexcept {
    const float u = clamp01((x - a) / (b - a));
    return u * u * (3.0f - 2.0f * u);
}

// Thresholds for actual-processing detection (all constexpr, no state).
// attackProcDb/sustainProcDb stay exactly 0.0f unless all gates pass:
// input present + section weight present + applied gain non-neutral.
constexpr float kMeterSilenceLin  = 1e-6f; // ~-120 dBFS: below = "no input signal"
constexpr float kMeterDbEpsilon   = 0.05f; // below = "no gain/cut", snapped to 0

} // namespace

// Shared detector/gain core. Op order below is LOAD-BEARING for the
// zero-node bit-identity proof ([golden4c]): the full-band path executed
// these exact statements inline before 4C; the helper only parametrizes
// the coefficient source. Do not reorder without re-recording goldens.
float TransientShaper::detectorCore(const DetectorConfig& dc, float power,
                                    float atkExp, float susExp,
                                    const BandCoeffs& ke,
                                    float gainAttC, float gainRelC,
                                    float& fast, float& ref, float& slow,
                                    float& hold, float& dyn,
                                    float& effA, float& effS, float& target,
                                    float& maxTargetDb,
                                    float& maxSlewDb,
                                    bool gainActive,
                                    int holdSamples, int& holdLeft,
                                    int susDelaySamples,
                                    int& susSincePeak,
                                    float& presenceGate
#ifdef ACCENT_DIAG
                                    , DiagCapture* cap
#endif
                                    ) noexcept {
    const float eps = dc.epsilon;
    fast += (power > fast ? ke.fastAtt : ke.fastRel) * (power - fast);
    ref  += (power > ref  ? ke.refAtt  : ke.refRel)  * (power - ref);
    slow += (power > slow ? ke.slowAtt : ke.slowRel) * (power - slow);
    fast = flushDenormal(fast);
    ref  = flushDenormal(ref);
    slow = flushDenormal(slow);
    if (!gainActive) {
        // Settled-neutral: hold/dyn are exactly 0, exponents are 0, so the
        // block below would compute target 0, gain 1, no meter scoring.
        // Skipped identically (envelopes above still track the signal).
        // Step 4E: re-arm the sustain-delay counter (gated: the full-band
        // path passes susDelaySamples = 0 and never touches it), so the
        // next engagement swells in over the delay instead of thumping.
        if (susDelaySamples > 0)
            susSincePeak = 0;
        effA = effS = target = 0.0f;
        return 1.0f;
    }

    // Non-negative contrasts vs the shared reference envelope.
    // Attack lives only when fast > ref; sustain only when
    // slow > ref. Soft knee suppresses noise; large genuine
    // contrasts are never capped here.
    const float atkContrast =
        std::max(0.0f, 10.0f * std::log10((fast + eps) / (ref + eps)));
    const float susContrast =
        std::max(0.0f, 10.0f * std::log10((slow + eps) / (ref + eps)));
    effA = std::max(0.0f, atkContrast - dc.contrastKneeDb);
    effS = std::max(0.0f, susContrast - dc.contrastKneeDb);

    // Contrast-proportional target (ratio/exponent law).
    // Attack contribution goes through a deterministic
    // peak-hold + fixed exponential close: stronger onsets
    // re-trigger via max(), weaker ones are masked. Sign-aware
    // (valley for cuts) so Attack−6 keeps working; the literal
    // max() alone would pin cuts at 0 dB.
    const float atkRaw = atkExp * effA;
    // Step 4E hold: each new peak re-triggers the freeze (holdLeft =
    // holdSamples); while frozen the peak is held flat, then the legacy
    // exponential close resumes. holdSamples = 0 selects the legacy
    // max/min line exactly (same operands, same order — bit-identical).
    if (atkRaw >= 0.0f) {
        if (hold < 0.0f)
            hold = 0.0f;
        const float decayed = hold * ke.decay;
        if (holdSamples > 0 && atkRaw > hold) {
            hold = atkRaw;
            holdLeft = holdSamples;
            if (susDelaySamples > 0)
                susSincePeak = 0; // sustain ramp restarts at each new peak
        } else if (holdSamples > 0 && holdLeft > 0) {
            --holdLeft; // frozen at the peak: no decay this sample
        } else {
            hold = std::max(atkRaw, decayed);
        }
    } else {
        if (hold > 0.0f)
            hold = 0.0f;
        const float decayed = hold * ke.decay;
        if (holdSamples > 0 && atkRaw < hold) {
            hold = atkRaw;
            holdLeft = holdSamples;
            if (susDelaySamples > 0)
                susSincePeak = 0;
        } else if (holdSamples > 0 && holdLeft > 0) {
            --holdLeft;
        } else {
            hold = std::min(atkRaw, decayed);
        }
    }
    hold = flushDenormal(hold);

    // Step 4E sustain-onset delay: the sustain term swells 0->1 linearly
    // over susDelaySamples after each new peak (susSincePeak counts up,
    // clamped at the delay). susDelaySamples = 0 multiplies by exactly
    // 1.0f (IEEE identity — bit-identical to the legacy line).
    float susGate = 1.0f;
    if (susDelaySamples > 0) {
        if (susSincePeak < susDelaySamples) {
            susGate = (float)susSincePeak / (float)susDelaySamples;
            ++susSincePeak;
        }
    }

    // Power dB of the parked envelopes. Both suppression weights below
    // (silence window + presence gate) read these; one log10 pair per
    // envelope per sample.
    const float slowDb = 10.0f * std::log10(slow + eps);
    const float refDb = 10.0f * std::log10(ref + eps);
    const float fastDb = 10.0f * std::log10(fast + eps);

    // Step 4N26 sustain presence gate (relative anchor, no absolute
    // dBFS): the sustain contrast would keep meaning "duck the
    // section" only while the fast envelope sits near the slow one —
    // material actually sounding. Once the fast envelope collapses
    // (material ended, slow context parked high), the contrast runs
    // away and the term pins the target at the clamp, so it is
    // suppressed here. Smooth in the contrast domain (smoothstep over
    // contrastGateWidthDb from contrastGateDb) AND in time (one-pole,
    // band time-scaled open/close like every other per-band time);
    // no latch. Onsets are untouched: fast spikes above slow, so the
    // gate target is 1 within a few samples.
    const float presenceTarget = 1.0f - smoothstep(
        dc.contrastGateDb, dc.contrastGateDb + dc.contrastGateWidthDb,
        slowDb - fastDb);
    presenceGate += (presenceTarget > presenceGate
                         ? ke.gateOpen : ke.gateClose)
                    * (presenceTarget - presenceGate);
    presenceGate = flushDenormal(presenceGate);

    target = hold + susExp * effS * susGate * presenceGate;

    // Soft silence suppression (multiplicative only): full target
    // above −70 dBFS envelope power, fading to exactly 0 at −90.
    // Gated by BOTH slow and reference power: after a transient
    // dies, slow stays elevated for seconds while the reference
    // collapses, which would otherwise park the target at the
    // clamp and dump +18 dB onto whatever arrives next. The
    // reference gate releases parked gain; at real onsets the
    // reference reaches signal level within ~1 sample, so attack
    // arrival is unaffected.
    // Power dB values were formed above (slowDb / refDb / fastDb);
    // both suppression weights read only these.
#ifdef ACCENT_DIAG
    // 4N26 DIAG: named locals let the capture see the silence weights;
    // same ops and order as the flag-off path (identity preserved).
    const float gateSlow = smoothstep(dc.silenceFloorDb, dc.silenceFullDb, slowDb);
    const float gateRef = smoothstep(dc.silenceFloorDb, dc.silenceFullDb, refDb);
    const float preTargetDb = target;
    target *= gateSlow;
    target *= gateRef;
    if (cap) {
        cap->refDb = refDb;
        cap->slowDb = slowDb;
        cap->gateSlow = gateSlow;
        cap->gateRef = gateRef;
        cap->susGate = susGate;
        cap->atkTermDb = hold;
        cap->susTermDb = susExp * effS * susGate;
        cap->preTargetDb = preTargetDb;
        cap->postTargetDb = target;
        // 4N26: presence-gate evidence over the same window.
        cap->fastDb = fastDb;
        cap->contrastDb = slowDb - fastDb;
        cap->gateT = presenceTarget;
        cap->gate = presenceGate;
    }
#else
    target *= smoothstep(dc.silenceFloorDb, dc.silenceFullDb, slowDb);
    target *= smoothstep(dc.silenceFloorDb, dc.silenceFullDb, refDb);
#endif

    // Only the final target may be limited (existing safety clamp).
    target = std::clamp(target, dc.gainMinDb, dc.gainMaxDb);

    // Safety smoother only (anti-zipper); the trajectory is set
    // by the envelope relationships, not by this ramp.
    float g = dyn;
    g += (target > g ? gainAttC : gainRelC) * (target - g);
    maxSlewDb = std::max(maxSlewDb, std::fabs(g - dyn));
    g = flushDenormal(g);
    dyn = g;
    maxTargetDb = std::max(maxTargetDb, std::fabs(target));

    return std::pow(10.0f, g * 0.05f);
}

void TransientShaper::resetBandDets() noexcept {
    for (auto& b : bandDet_)
        b = BandDet{};
}

#ifdef ACCENT_DIAG
void TransientShaper::diagReset() noexcept {
    diag = {};
}
#endif

void TransientShaper::seedBandsFromFullBand(int chCount) noexcept {
    // 0->N continuity: live band gains start where the full-band path was,
    // so the frozen P snapshot reproduces the current sound bit-exactly.
    // Envelopes seed from the channel-averaged full-band powers (plausible,
    // self-correcting within ms); hold/gain copy exactly (what matters).
    const int n = std::clamp(chCount, 1, numChannels_);
    float f = 0.0f, r = 0.0f, s = 0.0f, h = 0.0f, g = 0.0f;
    for (int ch = 0; ch < n; ++ch) {
        const Channel& c = channels_[(std::size_t)ch];
        f += c.fastPower; r += c.referencePower; s += c.slowPower;
        h += c.attackHoldDb; g += c.dynGainDb;
    }
    const float inv = 1.0f / (float)n;
    const float gl = std::pow(10.0f, (g * inv) * 0.05f);
    float gate = 0.0f;
    for (int ch = 0; ch < n; ++ch)
        gate += channels_[(std::size_t)ch].presenceGate;
    gate *= inv;
    for (auto& b : bandDet_) {
        b.fastPower = f * inv; b.refPower = r * inv; b.slowPower = s * inv;
        b.holdDb = h * inv; b.dynGainDb = g * inv; b.gainLin = gl;
        b.presenceGate = gate; // 4N26: seeded like the gain (continuity)
        b.holdLeft = 0; b.susSincePeak = 0; // fresh tracking (deterministic)
    }
}

void TransientShaper::seedFullBandFromBand0(int chCount) noexcept {
    // N->0 continuity at gate-off: the full-band detectors resume from the
    // settled band-0 state (adapted to current signal during the blend
    // tail, when the sidechain already hears the full signal). Gains copy
    // exactly; envelopes are plausible and self-correct within ms.
    const BandDet& b0 = bandDet_[0];
    const int n = std::clamp(chCount, 1, numChannels_);
    for (int ch = 0; ch < n; ++ch) {
        Channel& c = channels_[(std::size_t)ch];
        c.fastPower = b0.fastPower;
        c.referencePower = b0.refPower;
        c.slowPower = b0.slowPower;
        c.attackHoldDb = b0.holdDb;
        c.dynGainDb = b0.dynGainDb;
        c.presenceGate = b0.presenceGate; // 4N26: gain-continuity seeding
    }
}

void TransientShaper::prepare(float sampleRate, int maxBlockSize,
                              int numChannels) noexcept {
    (void)maxBlockSize; // no per-block work buffers needed (in-place)
    sampleRate_ = sampleRate;
    numChannels_ = std::max(numChannels, 1);

    const DetectorConfig& dc = detectorCfg_;
    fastAttC_ = onePoleCoeff(sampleRate, dc.fastAttackMs * 0.001f);
    fastRelC_ = onePoleCoeff(sampleRate, dc.fastReleaseMs * 0.001f);
    refAttC_  = onePoleCoeff(sampleRate, dc.referenceAttackMs * 0.001f);
    refRelC_  = onePoleCoeff(sampleRate, dc.referenceReleaseMs * 0.001f);
    slowAttC_ = onePoleCoeff(sampleRate, dc.slowAttackMs * 0.001f);
    slowRelC_ = onePoleCoeff(sampleRate, dc.slowReleaseMs * 0.001f);
    gainAttC_ = onePoleCoeff(sampleRate, dc.gainAttackMs * 0.001f);
    gainRelC_ = onePoleCoeff(sampleRate, dc.gainReleaseMs * 0.001f);
    attackDecayC_ = std::exp(-1.0f / ((dc.attackDecayMs * 0.001f) * sampleRate));
    // 4N26 presence-gate full-band coefficients (band rows use the scale).
    gateOpenC_  = onePoleCoeff(sampleRate, dc.gateOpenMs * 0.001f);
    gateCloseC_ = onePoleCoeff(sampleRate, dc.gateCloseMs * 0.001f);

    // Per-band timing table (Step 4C): every M = 1..6 fully derived here —
    // no pow/div/sqrt anywhere near the sample loop. Row 1 reproduces the
    // full-band constants bit-exactly (scale exactly 1.0).
    for (int m = 1; m <= kMaxBands; ++m) {
        for (int b = 0; b < kMaxBands; ++b) {
            const float sc = bandTimeScale(m, b);
            BandCoeffs& ke = bandTable_[m][b];
            ke.fastAtt = onePoleCoeff(sampleRate, dc.fastAttackMs * sc * 0.001f);
            ke.fastRel = onePoleCoeff(sampleRate, dc.fastReleaseMs * sc * 0.001f);
            ke.refAtt  = onePoleCoeff(sampleRate, dc.referenceAttackMs * sc * 0.001f);
            ke.refRel  = onePoleCoeff(sampleRate, dc.referenceReleaseMs * sc * 0.001f);
            ke.slowAtt = onePoleCoeff(sampleRate, dc.slowAttackMs * sc * 0.001f);
            ke.slowRel = onePoleCoeff(sampleRate, dc.slowReleaseMs * sc * 0.001f);
            ke.decay   = std::exp(-1.0f / ((bandDecayMs(dc.attackDecayMs, sc) * 0.001f)
                                           * sampleRate));
            // 4N26: gate smoothing stays unscaled — contrast crossings are
            // lane-local, and scaled gate times re-legitimate the deficit
            // (measured: scaled close re-parks the -100% extreme on M=4).
            ke.gateOpen = onePoleCoeff(sampleRate, dc.gateOpenMs * 0.001f);
            ke.gateClose = onePoleCoeff(sampleRate, dc.gateCloseMs * 0.001f);
        }
    }

    // Integer lookahead delay for this rate; delay line holds the delay plus
    // a full max block so taps stay valid across block boundaries.
    lookaheadSamples_ = (int)std::lround(dc.lookaheadMs * 0.001f * sampleRate);
    if (lookaheadSamples_ < 0)
        lookaheadSamples_ = 0;
    const int delayCap = lookaheadSamples_ + std::max(maxBlockSize, 1) + 1;

    // Crossover banks sized for the 5-node maximum (silent while default
    // 0-node target holds; no latency added — IIR only).
    xover_.prepare(sampleRate, numChannels_, dc.xoverFadeMs,
                   dc.xoverSlewOctPerSec);
    scXover_.prepare(sampleRate, numChannels_, dc.xoverFadeMs,
                     dc.xoverSlewOctPerSec);

    // Multiband per-sample scratch (reused; never allocated in process).
    mbDry_.assign((std::size_t)numChannels_, 0.0f);
    mbAlign_.assign((std::size_t)numChannels_, 0.0f);
    mbSide_.assign((std::size_t)numChannels_ * kMaxBands, 0.0f);
    resetBandDets();
    frozenGain_.fill(1.0f);
    prevNumXovers_ = 0;
    wasXover_ = false;
    // Step 4D solo/mute ramps: neutral at 1.0 (full sum); per-block targets
    // steer from here, so preset-loaded solos fade in click-free (~10 ms).
    for (auto& w : soloW_) {
        w.prepare(sampleRate, dc.xoverFadeMs);
        w.reset(1.0f);
    }
    // Step 4M1 timing-mode ramps: neutral at 0.0 (aggressive end, divisor
    // exactly 6); per-block targets steer from here, so preset-loaded
    // standard states fade in click-free (~10 ms, like pre-4M1 relax loads).
    for (auto& r : stdAmt_) {
        r.prepare(sampleRate, dc.xoverFadeMs);
        r.reset(0.0f);
    }

    channels_.clear();
    channels_.resize(numChannels_);
    for (auto& ch : channels_) {
        ch.attackGain.prepare(sampleRate, kParamTimeMs);
        ch.sustainGain.prepare(sampleRate, kParamTimeMs);
        ch.outputGain.prepare(sampleRate, kParamTimeMs);
        ch.mixValue.prepare(sampleRate, kParamTimeMs);
        ch.bypassLevel.prepare(sampleRate, kBypassTimeMs);
        ch.alignMix.prepare(sampleRate, dc.alignTimeMs);
        // NOTE: align is intentionally NOT reset here. A fresh smoother reads
        // 0.0 (direct path); the owner asserts the mode via
        // setLookaheadEnabled() right after prepare, which snaps it.
        ch.attackGain.reset(1.0f);
        ch.sustainGain.reset(1.0f);
        ch.outputGain.reset(1.0f);
        ch.mixValue.reset(1.0f);
        ch.bypassLevel.reset(1.0f);
        ch.fastPower = 0.0f;
        ch.referencePower = 0.0f;
        ch.slowPower = 0.0f;
        ch.dynGainDb = 0.0f;
        ch.attackHoldDb = 0.0f;
        ch.presenceGate = 1.0f;
        ch.holdLeft4e = 0;
        ch.susSince4e = 0;
        ch.delayBuf_.assign((std::size_t)delayCap, 0.0f);
        ch.delayPos = 0;
    }
}

void TransientShaper::setLookaheadEnabled(bool on) noexcept {
    lookaheadEnabled_ = on;
    for (auto& ch : channels_)
        ch.alignMix.reset(on ? 1.0f : 0.0f);
}

void TransientShaper::setHoldDelayMs(float holdMs, float susDelayMs) noexcept {
    if (holdMs >= 0.0f)
        detectorCfg_.holdMs = holdMs;
    if (susDelayMs >= 0.0f)
        detectorCfg_.sustainDelayMs = susDelayMs;
}

void TransientShaper::reset() noexcept {
    xover_.reset();
    scXover_.reset();
    resetBandDets();
    frozenGain_.fill(1.0f);
    prevNumXovers_ = 0;
    wasXover_ = false;
    for (auto& w : soloW_)
        w.reset(1.0f); // neutral; per-block targets steer from here
    for (auto& r : stdAmt_)
        r.reset(0.0f); // aggressive end; per-block targets steer from here
    for (auto& ch : channels_) {
        ch.attackGain.reset(1.0f);
        ch.sustainGain.reset(1.0f);
        ch.outputGain.reset(1.0f);
        ch.mixValue.reset(1.0f);
        ch.bypassLevel.reset(1.0f);
        ch.fastPower = 0.0f;
        ch.referencePower = 0.0f;
        ch.slowPower = 0.0f;
        ch.dynGainDb = 0.0f;
        ch.attackHoldDb = 0.0f;
        ch.presenceGate = 1.0f;
        std::fill(ch.delayBuf_.begin(), ch.delayBuf_.end(), 0.0f);
        ch.delayPos = 0;
    }
    meters_ = {};
}

void TransientShaper::process(const float* const* in, float* const* out,
                              int numSamples, int numChannels,
                              const Controls& c) noexcept {
    if (numSamples <= 0)
        return;

    const int chCount = std::min<int>(std::max(numChannels, 1), numChannels_);
    const auto& band = c.bands[0]; // full-band path controls (0 nodes).

    // A band is "shaped" only when it applies a non-neutral gain and is not
    // disabled and not fully bypassed. The neutral case is bit-transparent.
    const bool fullyBypassed = c.bypass;
    const bool disabled = band.disabled;
    const bool shaped =
        !fullyBypassed && !disabled && (band.attackDb != 0.0f ||
                                        band.sustainDb != 0.0f);

    const float atkTarget = disabled ? 0.0f : band.attackDb;
    const float susTarget = disabled ? 0.0f : band.sustainDb;
    const float atkLin = dbToLinear(atkTarget);
    const float susLin = dbToLinear(susTarget);
    const float outLin = dbToLinear(c.outputDb);
    const float mixTarget = std::clamp(c.mix, 0.0f, 1.0f);
    const float bypassTarget = fullyBypassed ? 0.0f : 1.0f;

    const bool meterActive = shaped; // no metering while bypassed/disabled/neutral

    // Lookahead mode latches per block; the align crossfade ramps ~10 ms on
    // toggle so the path switch is click-free. NOTE: the delay tap below
    // always uses the full lookahead depth — only the blend switches. (An
    // earlier revision flipped the tap with the mode, which jumped the
    // "delayed" signal's phase under a stale blend. Caught by 3c-toggle.)
    lookaheadEnabled_ = c.lookaheadEnabled;
    // NOTE: no align setTarget here — each channel owns its crossfade and
    // aims it per block below, so all channels stay sample-synchronous
    // (a shared sample-stepped smoother would advance once per channel per
    // sample and desync them mid-toggle; caught by 3c-toggle).

    // Crossover target latches per block (sorted + coerced plugin-side);
    // the tree crossfades internally over ~10 ms on add/remove/move.
    // Zero nodes = bypassed: the gate below keeps the path bit-identical
    // at ~zero cost. The splitter runs on the aligned (delayed-when-ON)
    // signal; the detector still reads undelayed full-band input.
    // Step 4C: the sidechain tree shadows the same target (its S bank feeds
    // the linked band detectors); setTarget reports blend restarts so gains
    // can be frozen for the P bank exactly when states snapshot.
    const bool restarted = xover_.setTarget(c.numXovers, c.xoverHz.data(), numSamples);
    scXover_.setTarget(c.numXovers, c.xoverHz.data(), numSamples);
    const bool useXover = xover_.engaged();

    // Step 4C handoff bookkeeping. Full-band-only cost: three compares.
    const int countNow = std::clamp(c.numXovers, 0, kMaxXovers);
    const bool countChanged = (countNow != prevNumXovers_);
    if (countChanged && prevNumXovers_ == 0 && countNow > 0 && chCount > 0)
        seedBandsFromFullBand(chCount);
    if (restarted)
        for (int b = 0; b < kMaxBands; ++b)
            frozenGain_[(std::size_t)b] = bandDet_[(std::size_t)b].gainLin;
    if (countChanged && prevNumXovers_ > 0)
        resetBandDets(); // N->M / N->0: fresh slots + shifted content
    if (wasXover_ && !useXover && chCount > 0)
        seedFullBandFromBand0(chCount);
    if (countChanged)
        prevNumXovers_ = countNow;
    wasXover_ = useXover;
    // Sounding slots this block (S bank; 1 when gated).
    const int mBands = useXover ? xover_.soundingBands() : 1;

    const DetectorConfig& dc = detectorCfg_;
    // Normalized exponents: parameters translate natural envelope contrast
    // into gain; the material sets the instantaneous amount. ±6 dB = ×1.
    const float atkExp = atkTarget / 6.0f;
    const float susExp = susTarget / 6.0f;

    meters_ = {}; // peaks neutral (1.0), proc dB neutral (0.0) by default
    float atkPeak = 1.0f;
    float susPeak = 1.0f;
    // Actual-processing trackers: applied dB contribution sampled at each
    // contrast term's own peak activity. Initialized off-scale; only
    // overwritten when measured input + term activity were observed.
    float atkAtBest = 0.0f, susAtBest = 0.0f;
    float bestAtkScore = -1.0f, bestSusScore = -1.0f;
    float maxTargetDb = 0.0f;
    float maxSlewDb = 0.0f;

    // Full-band coefficient view for the shared core (members, unchanged).
    const BandCoeffs fullKe{ fastAttC_, fastRelC_, refAttC_, refRelC_,
                             slowAttC_, slowRelC_, attackDecayC_,
                             gateOpenC_, gateCloseC_ };

    // Step 4C per-band parameters (sounding slots only). Gated behind
    // useXover so the zero-node path pays nothing here.
    // Step 4E: raw dB ride per block (the exponent divisor ramps per sample
    // for click-free timing-mode toggles); hold/sustain-delay sample counts
    // derive from the band timing scale; standard (non-aggressive) bands
    // copy the table row with 2x release times (attack times untouched).
    float atkDbB[kMaxBands]{}, susDbB[kMaxBands]{};
    float atkLinB[kMaxBands]{}, susLinB[kMaxBands]{};
    int holdSmpsB[kMaxBands]{}, susSmpsB[kMaxBands]{};
    BandCoeffs keUse[kMaxBands]{};
    bool shapedB[kMaxBands]{};
    bool bandMeter = false;
    const BandCoeffs* const bandKe = bandTable_[mBands];
    // Step 4D per-band meter accumulators (peak over the block; inactive
    // slots keep identity 0). Written to meters_ at the end; the zero-node
    // path never touches them (stays at the {} default).
    float bandDb[kMaxBands]{}, bandPk[kMaxBands]{};
    if (useXover) {
        for (int b = 0; b < mBands; ++b) {
            const auto& bc = c.bands[(std::size_t)b];
            const float at = bc.disabled ? 0.0f : bc.attackDb;
            const float su = bc.disabled ? 0.0f : bc.sustainDb;
            atkDbB[b] = at;
            susDbB[b] = su;
            atkLinB[b] = dbToLinear(at);
            susLinB[b] = dbToLinear(su);
            shapedB[b] = !fullyBypassed && !bc.disabled
                         && (bc.attackDb != 0.0f || bc.sustainDb != 0.0f);
            if (shapedB[b])
                bandMeter = true;
            // Step 4E per-band sample counts (a handful of flops per block;
            // no pow/div/sqrt near the loop beyond this derivation).
            const float sc = bandTimeScale(mBands, b);
            holdSmpsB[b] = (int)std::lround(
                (double)dc.holdMs * (double)sc * (double)sampleRate_ * 0.001);
            susSmpsB[b] = (int)std::lround((double)dc.sustainDelayMs
                * (double)sc * (double)sampleRate_ * 0.001);
            // Step 4M1 standard timing: release-only 2x (attack rows
            // untouched). Operands verbatim from 4E — only the condition
            // negated (flag now names the aggressive opt-in).
            keUse[b] = bandKe[b];
            if (!bc.aggressive && !fullyBypassed && !bc.disabled) {
                const float sx = dc.standardReleaseFactor;
                keUse[b].fastRel = onePoleCoeff(sampleRate_,
                    dc.fastReleaseMs * sx * sc * 0.001f);
                keUse[b].refRel = onePoleCoeff(sampleRate_,
                    dc.referenceReleaseMs * sx * sc * 0.001f);
                keUse[b].slowRel = onePoleCoeff(sampleRate_,
                    dc.slowReleaseMs * sx * sc * 0.001f);
                keUse[b].decay = std::exp(-1.0f
                    / ((bandDecayMs(dc.attackDecayMs * sx, sc) * 0.001f)
                       * sampleRate_));
            }
        }
        // Step 4M1 timing-mode targets (all six slots, like soloW_: never
        // read for non-sounding slots; ramping resumes coherently if they
        // sound again). Bypassed/disabled bands hold the aggressive divisor.
        for (int b = 0; b < kMaxBands; ++b) {
            const bool useStd = useXover && b < mBands
                                && !c.bands[(std::size_t)b].aggressive
                                && !fullyBypassed
                                && !c.bands[(std::size_t)b].disabled;
            stdAmt_[(std::size_t)b].setTarget(useStd ? 1.0f : 0.0f);
        }
        // Step 4D solo/mute targets (pure routing logic, unit-tested).
        // Gated with everything else multiband: the full-band path never
        // sees these flags, so zero-node behaviour is untouched.
        bool mutes[kMaxBands]{}, solos[kMaxBands]{};
        for (int b = 0; b < mBands; ++b) {
            mutes[b] = c.bands[(std::size_t)b].mute;
            solos[b] = c.bands[(std::size_t)b].solo;
        }
        float wt[kMaxBands]{};
        soloMuteWeights(mBands, mutes, solos, wt);
        for (int b = 0; b < kMaxBands; ++b)
            soloW_[(std::size_t)b].setTarget(wt[b]);
    }
    const bool meterOn = useXover ? bandMeter : meterActive;

    if (!useXover) {
    for (int chIdx = 0; chIdx < chCount; ++chIdx) {
        const float* src = in[chIdx];
        float* dst = out[chIdx];
        Channel& ch = channels_[chIdx];

        ch.outputGain.setTarget(outLin);
        ch.mixValue.setTarget(mixTarget);
        ch.bypassLevel.setTarget(bypassTarget);
        ch.alignMix.setTarget(lookaheadEnabled_ ? 1.0f : 0.0f);

        for (int s = 0; s < numSamples; ++s) {
            const float dry = src[s];
            float wet = dry;
            float dryAlign = dry;

            // Lookahead audio delay (always pushed; always tapped at full
            // depth — the mode blend below selects the path, never the tap).
            float delayed = 0.0f;
            {
                const int cap = (int)ch.delayBuf_.size();
                if (cap > 0) {
                    ch.delayBuf_[(std::size_t)ch.delayPos] = dry;
                    int tap = ch.delayPos - lookaheadSamples_;
                    tap %= cap;
                    if (tap < 0)
                        tap += cap;
                    delayed = ch.delayBuf_[(std::size_t)tap];
                    if (++ch.delayPos >= cap)
                        ch.delayPos = 0;
                } else {
                    delayed = dry;
                }
            }

            if (shaped) {
                // Three-envelope differential detector (per channel, power).
                // Reads the UNDELAYED input in both modes; gain lands on the
                // delayed sample when lookahead is on (feed-forward).
                // Step 4C: shared core (identical op order to the inline
                // block it replaces — see the bit-identity note there).
                const float power = dry * dry;
                float effA = 0.0f, effS = 0.0f, target = 0.0f;
                const float gainLin = detectorCore(
                    dc, power, atkExp, susExp, fullKe, gainAttC_, gainRelC_,
                    ch.fastPower, ch.referencePower, ch.slowPower,
                    ch.attackHoldDb, ch.dynGainDb,
                    effA, effS, target, maxTargetDb, maxSlewDb,
                    true, // full-band always runs the complete core
                    // Step 4E neutral zeros: legacy decay + sustain x1.0
                    // (identical ops — the zero-node golden hashes prove it).
                    0, ch.holdLeft4e, 0, ch.susSince4e, ch.presenceGate
#ifdef ACCENT_DIAG
                    , &diag.fbCap
#endif
                    );
#ifdef ACCENT_DIAG
                // 4N24 DIAG: full-band applied-gain/target extremes + clamp hits.
                if (ch.dynGainDb != 0.0f) {
                    diag.fbMinDb = std::fmin(diag.fbMinDb, ch.dynGainDb);
                    diag.fbMaxDb = std::fmax(diag.fbMaxDb, ch.dynGainDb);
                }
                diag.minTargetDb = std::fmin(diag.minTargetDb, target);
                diag.maxTargetSigDb = std::fmax(diag.maxTargetSigDb, target);
                if (target <= dc.gainMinDb) ++diag.clampLowCount;
                if (target >= dc.gainMaxDb) ++diag.clampHighCount;
                // 4N26 DIAG: contrast distribution (per sounding sample).
                {
                    const float cDb = diag.fbCap.contrastDb;
                    int bin = (int)(cDb * (1.0f / Diag::kContrastBinDb));
                    if (bin >= Diag::kContrastBins)
                        bin = Diag::kContrastBins - 1;
                    ++diag.contrastHist[bin];
                }
#endif

                // Path alignment: the same gain hits the delayed sample and
                // the direct sample; the align crossfade blends the two
                // complete paths (0 = direct/3B, 1 = lookahead). At settled
                // 0/1 this collapses exactly to one path.
                const float a = ch.alignMix.next();
                wet = dry * gainLin;
                wet = a * (delayed * gainLin) + (1.0f - a) * wet;
                dryAlign = a * delayed + (1.0f - a) * dry;

                // Metering: per-term applied dB (clamped like audio) sampled
                // at each term's own peak activity. Observation only.
                const float absVal = std::fabs(dry);
                if (absVal >= kMeterSilenceLin) {
                    const float atkTerm =
                        std::clamp(atkExp * effA, dc.gainMinDb, dc.gainMaxDb);
                    const float atkScore = absVal * std::fabs(atkTerm);
                    if (effA > 0.0f && atkScore > bestAtkScore) {
                        bestAtkScore = atkScore;
                        atkAtBest = atkTerm;
                    }
                    const float susTerm =
                        std::clamp(susExp * effS, dc.gainMinDb, dc.gainMaxDb);
                    const float susScore = absVal * std::fabs(susTerm);
                    if (effS > 0.0f && susScore > bestSusScore) {
                        bestSusScore = susScore;
                        susAtBest = susTerm;
                    }
                }
            } else {
                // Even unshaped, wet AND dry follow the align crossfade so
                // mix=0 / bypassed / neutral outputs stay sample-aligned
                // with the processed path (all delayed when ON).
                const float a = ch.alignMix.next();
                wet = a * delayed + (1.0f - a) * dry;
                dryAlign = wet;
            }

            const float mix = ch.mixValue.next();
            const float outGain = ch.outputGain.next();
            const float processed = (mix * (wet - dryAlign) + dryAlign) * outGain;

            const float byp = ch.bypassLevel.next();
            float y = byp * processed + (1.0f - byp) * dryAlign;
            dst[s] = y;
        }
    }
    } else {
        // Step 4C per-band linked path (runs only while nodes sound).
        // Architecture per sample: (1) per-channel delay/align on the full
        // signal (same ops as the unshaped full-band path); (2) sidechain
        // split of the UNDELAYED dry through the independent tree;
        // (3) ONE linked detector per band on max(L,R) band power with the
        // band's timing row; (4) audio split of the ALIGNED signal through
        // both blend banks, per-bank gains, blend; (5) global mix/output/
        // bypass with the aligned dry (same formulas as full-band).
        for (int chIdx = 0; chIdx < chCount; ++chIdx) {
            Channel& ch = channels_[(std::size_t)chIdx];
            ch.outputGain.setTarget(outLin);
            ch.mixValue.setTarget(mixTarget);
            ch.bypassLevel.setTarget(bypassTarget);
            ch.alignMix.setTarget(lookaheadEnabled_ ? 1.0f : 0.0f);
        }
        for (int s = 0; s < numSamples; ++s) {
            for (int chIdx = 0; chIdx < chCount; ++chIdx) {
                Channel& ch = channels_[(std::size_t)chIdx];
                const float dry = in[chIdx][s];
                float delayed = 0.0f;
                {
                    const int cap = (int)ch.delayBuf_.size();
                    if (cap > 0) {
                        ch.delayBuf_[(std::size_t)ch.delayPos] = dry;
                        int tap = ch.delayPos - lookaheadSamples_;
                        tap %= cap;
                        if (tap < 0)
                            tap += cap;
                        delayed = ch.delayBuf_[(std::size_t)tap];
                        if (++ch.delayPos >= cap)
                            ch.delayPos = 0;
                    } else {
                        delayed = dry;
                    }
                }
                const float a = ch.alignMix.next();
                mbDry_[(std::size_t)chIdx] = dry;
                mbAlign_[(std::size_t)chIdx] = a * delayed + (1.0f - a) * dry;
            }
            for (int chIdx = 0; chIdx < chCount; ++chIdx)
                scXover_.splitSounding(chIdx, mbDry_[(std::size_t)chIdx],
                                       &mbSide_[(std::size_t)chIdx * kMaxBands]);
            // Step 4D audibility ramps (~10 ms; slot-indexed, shared by
            // both blend banks below). All six step every sample so every
            // slot's ramp stays live (P-bank extras included); defaults
            // ride at exactly 1.0. Flushed: a muted-then-idle weight must
            // not park in denormal range (same convention as detectors).
            float wB[kMaxBands]{};
            for (int b = 0; b < kMaxBands; ++b)
                wB[b] = flushDenormal(soloW_[(std::size_t)b].next());
            for (int b = 0; b < mBands; ++b) {
                float pwr = 0.0f;
                for (int chIdx = 0; chIdx < chCount; ++chIdx) {
                    const float v =
                        mbSide_[(std::size_t)chIdx * kMaxBands + b];
                    pwr = std::max(pwr, v * v);
                }
                BandDet& bd = bandDet_[(std::size_t)b];
                float effA = 0.0f, effS = 0.0f, target = 0.0f;
                // Step 4M1 timing-mode ramp (~10 ms, click-free toggles):
                // settled 0.0 reproduces exactly 6.0 (aggressive end) and
                // settled 1.0 exactly 10.0 (standard end) — same division
                // operands as pre-4M1, so matched states are bit-identical.
                const float sMix =
                    flushDenormal(stdAmt_[(std::size_t)b].next());
                const float sDiv = dc.aggressiveExponentDiv
                    + (dc.standardExponentDiv - dc.aggressiveExponentDiv)
                      * sMix;
                const float aX = atkDbB[b] / sDiv;
                const float sX = susDbB[b] / sDiv;
                // Settled-neutral bands skip the gain math (envelopes still
                // track, so automation re-engages from live state). Active
                // while shaped or while hold/dyn are still relaxing.
                const bool active = shapedB[b] || bd.dynGainDb != 0.0f
                                    || bd.holdDb != 0.0f;
                bd.gainLin = detectorCore(
                    dc, pwr, aX, sX, keUse[b],
                    gainAttC_, gainRelC_,
                    bd.fastPower, bd.refPower, bd.slowPower,
                    bd.holdDb, bd.dynGainDb,
                    effA, effS, target, maxTargetDb, maxSlewDb, active,
                    holdSmpsB[b], bd.holdLeft, susSmpsB[b], bd.susSincePeak,
                    bd.presenceGate
#ifdef ACCENT_DIAG
                    , &diag.bandCap[b]
#endif
                    );
#ifdef ACCENT_DIAG
                // 4N24 DIAG: per-band applied-gain extremes + clamp hits.
                if (bd.dynGainDb != 0.0f) {
                    diag.bandMinDb[b] = std::fmin(diag.bandMinDb[b], bd.dynGainDb);
                    diag.bandMaxDb[b] = std::fmax(diag.bandMaxDb[b], bd.dynGainDb);
                }
                if (active) ++diag.bandActive[b];
                diag.minTargetDb = std::fmin(diag.minTargetDb, target);
                diag.maxTargetSigDb = std::fmax(diag.maxTargetSigDb, target);
                if (target <= dc.gainMinDb) ++diag.clampLowCount;
                if (target >= dc.gainMaxDb) ++diag.clampHighCount;
                // 4N26 DIAG: contrast distribution (per sounding sample).
                {
                    const float cDb = diag.bandCap[b].contrastDb;
                    int bin = (int)(cDb * (1.0f / Diag::kContrastBinDb));
                    if (bin >= Diag::kContrastBins)
                        bin = Diag::kContrastBins - 1;
                    ++diag.contrastHist[bin];
                }
#endif
                // Step 4D per-band meter: peak |smoothed applied gain|.
                bandDb[b] = std::max(bandDb[b], std::fabs(bd.dynGainDb));
                // Metering: same per-term scoring as full-band; absVal is
                // the linked peak amplitude (observation only).
                const float absVal = std::sqrt(pwr);
                if (bandMeter && absVal >= kMeterSilenceLin) {
                    const float atkTerm = std::clamp(aX * effA,
                                                     dc.gainMinDb, dc.gainMaxDb);
                    const float atkScore = absVal * std::fabs(atkTerm);
                    if (effA > 0.0f && atkScore > bestAtkScore) {
                        bestAtkScore = atkScore;
                        atkAtBest = atkTerm;
                    }
                    const float susTerm = std::clamp(sX * effS,
                                                     dc.gainMinDb, dc.gainMaxDb);
                    const float susScore = absVal * std::fabs(susTerm);
                    if (effS > 0.0f && susScore > bestSusScore) {
                        bestSusScore = susScore;
                        susAtBest = susTerm;
                    }
                }
            }
            for (int chIdx = 0; chIdx < chCount; ++chIdx) {
                Channel& ch = channels_[(std::size_t)chIdx];
                float bP[kMaxBands]{}, bS[kMaxBands]{};
                const float ab = xover_.splitBlended(
                    chIdx, mbAlign_[(std::size_t)chIdx], bP, bS);
                float wet;
                if (ab >= 1.0f - 1e-6f) {
                    float sum = 0.0f;
                    for (int b = 0; b < mBands; ++b) {
                        // Step 4D: audibility weight gates the shaped band
                        // (w=1.0 default is IEEE-exact: 4C bit-identity holds).
                        // bandPk tracks the POST-gain band level for meters.
                        const float sb =
                            bS[b] * (wB[b] * bandDet_[(std::size_t)b].gainLin);
                        bandPk[b] = std::max(bandPk[b], std::fabs(sb));
                        sum += sb;
                    }
                    wet = sum;
                } else {
                    const int mP =
                        std::clamp(xover_.prevBands(), 1, kMaxBands);
                    float sP = 0.0f, sS = 0.0f;
                    for (int b = 0; b < mP; ++b) {
                        const float pb =
                            bP[b] * (wB[b] * frozenGain_[(std::size_t)b]);
                        bandPk[b] = std::max(bandPk[b], std::fabs(pb));
                        sP += pb;
                    }
                    for (int b = 0; b < mBands; ++b) {
                        const float sb =
                            bS[b] * (wB[b] * bandDet_[(std::size_t)b].gainLin);
                        bandPk[b] = std::max(bandPk[b], std::fabs(sb));
                        sS += sb;
                    }
                    wet = (1.0f - ab) * sP + ab * sS;
                }
                const float dryAlign = mbAlign_[(std::size_t)chIdx];
                const float mix = ch.mixValue.next();
                const float outGain = ch.outputGain.next();
                const float processed =
                    (mix * (wet - dryAlign) + dryAlign) * outGain;
                const float byp = ch.bypassLevel.next();
                out[chIdx][s] = byp * processed + (1.0f - byp) * dryAlign;
            }
        }
        if (bandMeter) {
            // Legacy peaks aggregate as the max across shaped sounding
            // bands (no metering rework: same Meters fields, same meaning).
            atkPeak = 0.0f;
            susPeak = 0.0f;
            for (int b = 0; b < mBands; ++b) {
                if (!shapedB[b])
                    continue;
                atkPeak = std::max(atkPeak, atkLinB[b]);
                susPeak = std::max(susPeak, susLinB[b]);
            }
        }
    }

    if (meterOn && !useXover) {
        // Legacy param-derived peaks (kept for existing tests/callers).
        atkPeak = atkLin;
        susPeak = susLin;
    }

    meters_.attackPeak = atkPeak;
    meters_.sustainPeak = susPeak;
    // Step 4D per-band meters (multiband accumulators above; the zero-node
    // path leaves the {} identity: 0 dB gain, 0 peak on all six).
    for (int b = 0; b < kMaxBands; ++b) {
        meters_.bandGainDb[(std::size_t)b] = bandDb[b];
        meters_.bandPeak[(std::size_t)b] = bandPk[b];
    }

    // Actual DSP processing amounts in dB for the meter glow/readout.
    // Exactly 0.0f when bypassed/disabled/neutral, silent, term inactive,
    // or applied gain is neutral. Never derived from the parameter alone:
    // best*Score stays negative unless measured input + term activity
    // (effective contrast > 0) were observed.
    // (Terms are already dB: normalized exponent times effective contrast.)
    float atkProcDb = 0.0f, susProcDb = 0.0f;
    if (meterOn) {
        if (bestAtkScore >= 0.0f)
            atkProcDb = (std::fabs(atkAtBest) < kMeterDbEpsilon) ? 0.0f : atkAtBest;
        if (bestSusScore >= 0.0f)
            susProcDb = (std::fabs(susAtBest) < kMeterDbEpsilon) ? 0.0f : susAtBest;
    }
    meters_.attackProcDb = atkProcDb;
    meters_.sustainProcDb = susProcDb;
    meters_.maxTargetDb = maxTargetDb;
    meters_.maxSlewDb = maxSlewDb;
#ifdef ACCENT_DIAG
    // 4N24 DIAG: metered actual applied amounts over the run (0 = none).
    const bool aPro = std::fabs(atkProcDb) >= 0.05f;
    const bool sPro = std::fabs(susProcDb) >= 0.05f;
    if (aPro) {
        diag.atkProcMinDb = std::fmin(diag.atkProcMinDb, atkProcDb);
        diag.atkProcMaxDb = std::fmax(diag.atkProcMaxDb, atkProcDb);
    }
    if (sPro) {
        diag.susProcMinDb = std::fmin(diag.susProcMinDb, susProcDb);
        diag.susProcMaxDb = std::fmax(diag.susProcMaxDb, susProcDb);
    }
#endif
}

} // namespace neon::accent::dsp