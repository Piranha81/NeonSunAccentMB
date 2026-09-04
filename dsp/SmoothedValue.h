// SmoothedValue.h — pure C++20 one-pole parameter smoother.
#pragma once

#include <cmath>

namespace neon::accent::dsp {

/// One-pole smoother for continuous parameter targets.
/// `next()` returns the current value while converging on the target.
/// Deterministic, no allocation, no exceptions -> real-time safe.
class Smoother {
public:
    Smoother() = default;
    Smoother(const Smoother&) = default;
    Smoother& operator=(const Smoother&) = default;

    /// Sets the sample rate and the approximate time constant in ms.
    /// A non-positive time yields an instant jump (coeff -> 1).
    void prepare(float sampleRate, float timeMs) noexcept {
        sampleRate_ = sampleRate;
        setTime(timeMs);
    }

    void setTime(float timeMs) noexcept {
        const float tau = sampleRate_ * timeMs * 0.001f;
        coeff_ = (sampleRate_ > 0.0f && tau > 0.0f)
                     ? 1.0f - std::exp(-1.0f / tau)
                     : 1.0f;
    }

    /// Hard-resets both current and target (e.g. after prepareToPlay).
    void reset(float value) noexcept {
        current_ = value;
        target_ = value;
    }

    void setTarget(float value) noexcept { target_ = value; }

    /// Advances the smoother one sample and returns the smoothed value.
    [[nodiscard]] float next() noexcept {
        current_ += coeff_ * (target_ - current_);
        return current_;
    }

    [[nodiscard]] float current() const noexcept { return current_; }
    [[nodiscard]] float target() const noexcept { return target_; }

private:
    float sampleRate_ = 0.0f;
    float coeff_ = 1.0f;
    float current_ = 0.0f;
    float target_ = 0.0f;
};

} // namespace neon::accent::dsp

namespace accent {
    namespace dsp = neon::accent::dsp;
}