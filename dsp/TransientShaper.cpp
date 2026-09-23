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

    // Integer lookahead delay for this rate; delay line holds the delay plus
    // a full max block so taps stay valid across block boundaries.
    lookaheadSamples_ = (int)std::lround(dc.lookaheadMs * 0.001f * sampleRate);
    if (lookaheadSamples_ < 0)
        lookaheadSamples_ = 0;
    const int delayCap = lookaheadSamples_ + std::max(maxBlockSize, 1) + 1;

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
        ch.delayBuf_.assign((std::size_t)delayCap, 0.0f);
        ch.delayPos = 0;
    }
}

void TransientShaper::setLookaheadEnabled(bool on) noexcept {
    lookaheadEnabled_ = on;
    for (auto& ch : channels_)
        ch.alignMix.reset(on ? 1.0f : 0.0f);
}

void TransientShaper::reset() noexcept {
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
    const auto& band = c.bands[0]; // M1: single band active.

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

    const DetectorConfig& dc = detectorCfg_;
    const float eps = dc.epsilon;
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
                const float power = dry * dry;
                float fast = ch.fastPower;
                float ref  = ch.referencePower;
                float slow = ch.slowPower;
                fast += (power > fast ? fastAttC_ : fastRelC_) * (power - fast);
                ref  += (power > ref  ? refAttC_  : refRelC_)  * (power - ref);
                slow += (power > slow ? slowAttC_ : slowRelC_) * (power - slow);
                fast = flushDenormal(fast);
                ref  = flushDenormal(ref);
                slow = flushDenormal(slow);
                ch.fastPower = fast;
                ch.referencePower = ref;
                ch.slowPower = slow;

                // Non-negative contrasts vs the shared reference envelope.
                // Attack lives only when fast > ref; sustain only when
                // slow > ref. Soft knee suppresses noise; large genuine
                // contrasts are never capped here.
                const float atkContrast =
                    std::max(0.0f, 10.0f * std::log10((fast + eps) / (ref + eps)));
                const float susContrast =
                    std::max(0.0f, 10.0f * std::log10((slow + eps) / (ref + eps)));
                const float effA = std::max(0.0f, atkContrast - dc.contrastKneeDb);
                const float effS = std::max(0.0f, susContrast - dc.contrastKneeDb);

                // Contrast-proportional target (ratio/exponent law).
                // Attack contribution goes through a deterministic
                // peak-hold + fixed 8 ms exponential close: stronger onsets
                // re-trigger via max(), weaker ones are masked. Sign-aware
                // (valley for cuts) so Attack−6 keeps working; the literal
                // max() alone would pin cuts at 0 dB.
                const float atkRaw = atkExp * effA;
                float hold = ch.attackHoldDb;
                if (atkRaw >= 0.0f) {
                    if (hold < 0.0f)
                        hold = 0.0f;
                    hold = std::max(atkRaw, hold * attackDecayC_);
                } else {
                    if (hold > 0.0f)
                        hold = 0.0f;
                    hold = std::min(atkRaw, hold * attackDecayC_);
                }
                hold = flushDenormal(hold);
                ch.attackHoldDb = hold;

                float target = hold + susExp * effS;

                // Soft silence suppression (multiplicative only): full target
                // above −70 dBFS envelope power, fading to exactly 0 at −90.
                // Gated by BOTH slow and reference power: after a transient
                // dies, slow stays elevated for seconds while the reference
                // collapses, which would otherwise park the target at the
                // clamp and dump +18 dB onto whatever arrives next. The
                // reference gate releases parked gain; at real onsets the
                // reference reaches signal level within ~1 sample, so attack
                // arrival is unaffected.
                const float slowDb = 10.0f * std::log10(slow + eps);
                const float refDb = 10.0f * std::log10(ref + eps);
                target *= smoothstep(dc.silenceFloorDb, dc.silenceFullDb, slowDb);
                target *= smoothstep(dc.silenceFloorDb, dc.silenceFullDb, refDb);

                // Only the final target may be limited (existing safety clamp).
                target = std::clamp(target, dc.gainMinDb, dc.gainMaxDb);

                // Safety smoother only (anti-zipper); the trajectory is set
                // by the envelope relationships, not by this ramp.
                float g = ch.dynGainDb;
                g += (target > g ? gainAttC_ : gainRelC_) * (target - g);
                maxSlewDb = std::max(maxSlewDb, std::fabs(g - ch.dynGainDb));
                g = flushDenormal(g);
                ch.dynGainDb = g;
                maxTargetDb = std::max(maxTargetDb, std::fabs(target));

                wet = dry * std::pow(10.0f, g * 0.05f);

                // Path alignment: the same gain hits the delayed sample and
                // the direct sample; the align crossfade blends the two
                // complete paths (0 = direct/3B, 1 = lookahead). At settled
                // 0/1 this collapses exactly to one path.
                const float gainLin = std::pow(10.0f, g * 0.05f);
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
            dst[s] = byp * processed + (1.0f - byp) * dryAlign;
        }
    }

    if (meterActive) {
        // Legacy param-derived peaks (kept for existing tests/callers).
        atkPeak = atkLin;
        susPeak = susLin;
    }

    meters_.attackPeak = atkPeak;
    meters_.sustainPeak = susPeak;

    // Actual DSP processing amounts in dB for the meter glow/readout.
    // Exactly 0.0f when bypassed/disabled/neutral, silent, term inactive,
    // or applied gain is neutral. Never derived from the parameter alone:
    // best*Score stays negative unless measured input + term activity
    // (effective contrast > 0) were observed.
    // (Terms are already dB: normalized exponent times effective contrast.)
    float atkProcDb = 0.0f, susProcDb = 0.0f;
    if (meterActive) {
        if (bestAtkScore >= 0.0f)
            atkProcDb = (std::fabs(atkAtBest) < kMeterDbEpsilon) ? 0.0f : atkAtBest;
        if (bestSusScore >= 0.0f)
            susProcDb = (std::fabs(susAtBest) < kMeterDbEpsilon) ? 0.0f : susAtBest;
    }
    meters_.attackProcDb = atkProcDb;
    meters_.sustainProcDb = susProcDb;
    meters_.maxTargetDb = maxTargetDb;
    meters_.maxSlewDb = maxSlewDb;
}

} // namespace neon::accent::dsp