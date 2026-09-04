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

} // namespace

void TransientShaper::prepare(float sampleRate, int maxBlockSize,
                              int numChannels) noexcept {
    (void)maxBlockSize; // no per-block work buffers needed (in-place)
    sampleRate_ = sampleRate;
    numChannels_ = std::max(numChannels, 1);

    detAttC_ = onePoleCoeff(sampleRate, kDetectorAttackMs * 0.001f);
    detRelC_ = onePoleCoeff(sampleRate, kDetectorReleaseMs * 0.001f);
    floorRiseC_ = onePoleCoeff(sampleRate, 0.300f);
    floorFallC_ = onePoleCoeff(sampleRate, 0.120f);

    channels_.clear();
    channels_.resize(numChannels_);
    for (auto& ch : channels_) {
        ch.attackGain.prepare(sampleRate, kParamTimeMs);
        ch.sustainGain.prepare(sampleRate, kParamTimeMs);
        ch.outputGain.prepare(sampleRate, kParamTimeMs);
        ch.mixValue.prepare(sampleRate, kParamTimeMs);
        ch.bypassLevel.prepare(sampleRate, kBypassTimeMs);

        ch.attackGain.reset(1.0f);
        ch.sustainGain.reset(1.0f);
        ch.outputGain.reset(1.0f);
        ch.mixValue.reset(1.0f);
        ch.bypassLevel.reset(1.0f);
        ch.detector = 0.0f;
        ch.floor = 0.0f;
    }
}

void TransientShaper::reset() noexcept {
    for (auto& ch : channels_) {
        ch.attackGain.reset(1.0f);
        ch.sustainGain.reset(1.0f);
        ch.outputGain.reset(1.0f);
        ch.mixValue.reset(1.0f);
        ch.bypassLevel.reset(1.0f);
        ch.detector = 0.0f;
        ch.floor = 0.0f;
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

    meters_ = {}; // all neutral (1.0) by default
    float atkPeak = 1.0f;
    float susPeak = 1.0f;

    for (int chIdx = 0; chIdx < chCount; ++chIdx) {
        const float* src = in[chIdx];
        float* dst = out[chIdx];
        Channel& ch = channels_[chIdx];

        ch.attackGain.setTarget(atkLin);
        ch.sustainGain.setTarget(susLin);
        ch.outputGain.setTarget(outLin);
        ch.mixValue.setTarget(mixTarget);
        ch.bypassLevel.setTarget(bypassTarget);

        for (int s = 0; s < numSamples; ++s) {
            const float dry = src[s];
            float wet = dry;
            float curAtk = ch.attackGain.next();
            float curSus = ch.sustainGain.next();

            if (shaped) {
                // Peak detector for transient presence.
                const float absVal = std::fabs(dry);
                if (absVal >= ch.detector)
                    ch.detector += detAttC_ * (absVal - ch.detector);
                else
                    ch.detector += detRelC_ * (absVal - ch.detector);
                ch.detector = flushDenormal(ch.detector);

                // A slow floor that lags transients: when the fast envelope
                // sits well above the floor we are in a transient, otherwise
                // the signal is in its sustain/decay region.
                if (ch.detector >= ch.floor)
                    ch.floor += floorRiseC_ * (ch.detector - ch.floor);
                else
                    ch.floor += floorFallC_ * (ch.detector - ch.floor);
                ch.floor = flushDenormal(ch.floor);

                const float t = (ch.detector > 1e-9f)
                                    ? clamp01((ch.detector - ch.floor) / ch.detector)
                                    : 0.0f;
                const float susW = 1.0f - t;

                const float amp = curAtk * t + curSus * susW;
                wet = dry * amp;

                // Meters are intentionally the smoothed targets — they show
                // the amount of emphasis/de-emphasis applied, not the
                // instantaneous t/s weighting (which is audio-rate).
                (void)susW;
            } else {
                wet = dry;
            }

            const float mix = ch.mixValue.next();
            const float outGain = ch.outputGain.next();
            const float processed = (mix * (wet - dry) + dry) * outGain;

            const float byp = ch.bypassLevel.next();
            dst[s] = byp * processed + (1.0f - byp) * dry;
        }
    }

    if (meterActive) {
        atkPeak = atkLin;
        susPeak = susLin;
    }

    meters_.attackPeak = atkPeak;
    meters_.sustainPeak = susPeak;
}

} // namespace neon::accent::dsp