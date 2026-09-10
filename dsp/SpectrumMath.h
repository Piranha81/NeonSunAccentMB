// SpectrumMath.h — pure C++20 display-spectrum helpers, zero JUCE.
//
// Small, exactly-specified math for the multi-resolution analyzer so it can
// be unit-tested headless: window coefficients, coherent gain, dB helpers,
// raised-cosine crossover weights, tilt curve, ballistic smoothing factors.
// The JUCE-backed engine (gui/SpectrumEngine) consumes these; no allocation
// or locking anywhere here (all functions are pure and noexcept).
#pragma once

#include <array>
#include <cmath>
#include <cstddef>

namespace neon::accent::dsp {

// Window functions offered by the analyzer. Order matches the
// "spec_window" APVTS choice (Hann default).
enum class SpecWindow : int {
    Hann = 0,
    BlackmanHarris = 1,
    Kaiser86 = 2,
    FlatTop = 3,
};

/// Kaiser beta for SpecWindow::Kaiser86 (named constant per spec).
inline constexpr double kKaiserBeta = 8.6;

/// Modified Bessel function of the first kind, order 0 (for Kaiser).
/// Series: I0(x) = sum_k (x^2/4)^k / (k!)^2. Converges in ~25 terms here.
[[nodiscard]] inline double besselI0(double x) noexcept {
    const double x2 = (x * x) / 4.0;
    double term = 1.0;
    double sum = 1.0;
    for (int k = 1; k < 64; ++k) {
        term *= x2 / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < 1e-16 * sum)
            break;
    }
    return sum;
}

/// One window coefficient, periodic (STFT) form with denominator N.
/// n in [0, N), N >= 8.
[[nodiscard]] inline double windowCoeff(SpecWindow w, std::size_t n, std::size_t N) noexcept {
    const double phase = 2.0 * 3.14159265358979323846 * static_cast<double>(n)
                       / static_cast<double>(N);
    switch (w) {
        case SpecWindow::Hann:
            return 0.5 * (1.0 - std::cos(phase));
        case SpecWindow::BlackmanHarris:
            return 0.35875 - 0.48829 * std::cos(phase) + 0.14128 * std::cos(2.0 * phase)
                 - 0.01168 * std::cos(3.0 * phase);
        case SpecWindow::Kaiser86: {
            const double r = 2.0 * static_cast<double>(n) / static_cast<double>(N - 1) - 1.0;
            const double arg = kKaiserBeta * std::sqrt(1.0 - r * r);
            return besselI0(arg) / besselI0(kKaiserBeta);
        }
        case SpecWindow::FlatTop:
            return 0.21557895 - 0.41663158 * std::cos(phase) + 0.277263158 * std::cos(2.0 * phase)
                 - 0.083578947 * std::cos(3.0 * phase) + 0.006947368 * std::cos(4.0 * phase);
    }
    return 1.0; // unreachable; keeps -Wreturn-type quiet on all compilers
}

/// Coherent gain of a window table = mean of its coefficients.
/// Magnitude normalization per spec: mag * 2 / (N * coherentGain).
[[nodiscard]] inline double coherentGain(const double* coeffs, std::size_t n) noexcept {
    double sum = 0.0;
    for (std::size_t i = 0; i < n; ++i)
        sum += coeffs[i];
    return sum / static_cast<double>(n);
}

/// Amplitude linear gain -> dB, floored to avoid log(0).
[[nodiscard]] inline float linearToDb(float v) noexcept {
    constexpr float floorLin = 1e-12f;
    const float c = v < floorLin ? floorLin : v;
    return 20.0f * std::log10(c);
}

/// Raised-cosine HF blend weight in [0,1] across the crossover band.
/// log2f = log2 of the display-bin center frequency; the band is
/// crossoverWidthOct wide centered at crossoverLog2 (LF below, HF above).
[[nodiscard]] inline float crossoverWeightHf(float log2f, float crossoverLog2,
                                             float crossoverWidthOct = 1.0f) noexcept {
    const float x = (log2f - crossoverLog2) / crossoverWidthOct + 0.5f;
    if (x <= 0.0f) return 0.0f;
    if (x >= 1.0f) return 1.0f;
    constexpr float pi = 3.14159265358979323846f;
    return 0.5f - 0.5f * std::cos(pi * x);
}

/// Tilt offset in dB: S * log2(f / refFreq), e.g. pink-noise flattening.
[[nodiscard]] inline float tiltDb(float freqHz, float slopeDbPerOct,
                                  float refFreqHz = 1000.0f) noexcept {
    return slopeDbPerOct * std::log2(freqHz / refFreqHz);
}

/// Exponential smoothing factor for time constant tau with frame time dt.
/// alpha = 1 - exp(-dt / tau). Callers pick attack vs release tau.
[[nodiscard]] inline float ballisticAlpha(float dtSec, float tauMs) noexcept {
    const float tau = tauMs * 0.001f;
    if (!(tau > 0.0f) || !(dtSec > 0.0f)) return 1.0f;
    return 1.0f - std::exp(-dtSec / tau);
}

/// dB magnitude at a fractional FFT-bin position via log-parabolic
/// interpolation across the 3 nearest bins (y0,y1,y2 at k0-1,k0,k0+1).
/// mag holds linear magnitudes, n valid bins; indices are clamped, and a
/// linear-in-dB fallback covers degenerate (coincident) cases. Floor guards
/// log(0). Used when a display bin is narrower than one FFT bin.
[[nodiscard]] inline float interpBinDb(const float* mag, std::size_t n,
                                       std::size_t k0, double frac) noexcept {
    if (mag == nullptr || n == 0) return -120.0f;
    const auto at = [&](std::size_t k) {
        if (k >= n) k = n - 1;
        const float v = mag[k] < 1e-12f ? 1e-12f : mag[k];
        return 20.0 * std::log10((double)v);
    };
    const std::size_t k1 = k0 > 0 ? k0 - 1 : 0;
    const std::size_t k2 = k0 + 1 < n ? k0 + 1 : n - 1;
    const double y0 = at(k1);
    const double y1 = at(k0 < n ? k0 : n - 1);
    const double y2 = at(k2);
    double d = frac;
    if (d < -1.0) d = -1.0;
    if (d > 1.0) d = 1.0;
    if (k1 == k0) // bottom edge: linear-in-dB toward k2
        return (float)(y1 + (d > 0.0 ? d : 0.0) * (y2 - y1));
    if (k0 == k2) // top edge: linear-in-dB toward k1
        return (float)(y1 + (d < 0.0 ? -d : 0.0) * (y0 - y1));
    return (float)(y1 + d * (y2 - y0) * 0.5 + d * d * (y0 - 2.0 * y1 + y2) * 0.5);
}

} // namespace neon::accent::dsp

// Compatibility alias (same pattern as the other dsp headers).
namespace accent {
    namespace dsp = neon::accent::dsp;
}
