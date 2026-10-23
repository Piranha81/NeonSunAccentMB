// SpectrumMath.h — pure C++20 display-spectrum helpers, zero JUCE.
//
// Small, exactly-specified math for the multi-resolution analyzer so it can
// be unit-tested headless: window coefficients, coherent gain, dB helpers,
// raised-cosine crossover weights, tilt curve, ballistic smoothing factors,
// log display mapping, crossover-label formatting, STFT hop derivation.
// The JUCE-backed engine (gui/SpectrumEngine) and the spectrum component
// consume these; no allocation or locking anywhere here (all functions are
// pure and noexcept).
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <string>

#include "Crossover.h" // kXoverMinHz/MaxHz/MinRatio (pure DSP, zero JUCE)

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

// Display ballistics attack time from the release/average time (Step 4H):
// fast display attack, slow release. attack ~= speed / 20 (300 ms release
// => 15 ms attack).
[[nodiscard]] inline float ballisticAttackMs(float speedMs) noexcept {
    if (!(speedMs > 0.0f)) return 1.0f;
    const float a = speedMs / 20.0f;
    if (a < 1.0f) return 1.0f;
    if (a > 500.0f) return 500.0f;
    return a;
}

/// STFT hop in samples for a window size and overlap fraction
/// (overlap 0.75 => hop N/4). At least 1 sample; callers apply their own
/// CPU floor on top.
[[nodiscard]] inline int hopSamples(int size, float overlapFrac) noexcept {
    if (size < 8) return 1;
    float ov = overlapFrac;
    if (!(ov >= 0.0f)) ov = 0.0f;
    if (ov > 0.95f) ov = 0.95f;
    int hop = (int)std::lround((float)size * (1.0f - ov));
    return (hop < 1) ? 1 : hop;
}

/// Snap an overlap fraction to the supported analyzer set
/// {0, 0.5, 0.75, 0.875} (nearest; ties go to the larger overlap).
/// Keeps direct (non-APVTS) engine callers on defined behaviour.
[[nodiscard]] inline float sanitiseOverlapFrac(float ov) noexcept {
    constexpr float kSupported[] = { 0.0f, 0.5f, 0.75f, 0.875f };
    float best = kSupported[0];
    float bestD = 1e9f;
    for (float s : kSupported) {
        const float d = (ov < s) ? (s - ov) : (ov - s);
        if (d < bestD - 1e-9f || (d <= bestD + 1e-9f && s > best)) {
            bestD = d;
            best = s;
        }
    }
    return best;
}

// Log display mapping (Step 4H centralised helper): 512 log bins over
// 20 Hz..20 kHz, fc(b) = 20 * 1000^((b + 0.5) / 512). binNorm is the
// 0..1 x position shared by the engine merge tables, the curve, the grid
// labels and the crossover overlay, so all four always align.
// freqToNorm is the same mapping for arbitrary frequencies (clamped).
inline constexpr double kDisplayMapMinHz = 20.0;
inline constexpr double kDisplayMapMaxHz = 20000.0;
inline constexpr int kDisplayMapBins = 512;

[[nodiscard]] inline double displayBinNorm(int b) noexcept {
    int bb = (b < 0) ? 0 : b;
    if (bb > kDisplayMapBins - 1) bb = kDisplayMapBins - 1;
    const double fc =
        20.0 * std::pow(1000.0, ((double)bb + 0.5) / (double)kDisplayMapBins);
    return (std::log10(fc) - std::log10(kDisplayMapMinHz))
         / (std::log10(kDisplayMapMaxHz) - std::log10(kDisplayMapMinHz));
}

[[nodiscard]] inline double freqToNorm(double freqHz) noexcept {
    double f = freqHz;
    if (!(f >= kDisplayMapMinHz)) return 0.0;
    if (!(f <= kDisplayMapMaxHz)) return 1.0;
    return (std::log10(f) - std::log10(kDisplayMapMinHz))
         / (std::log10(kDisplayMapMaxHz) - std::log10(kDisplayMapMinHz));
}

/// Inverse of freqToNorm: normalised position -> frequency in Hz.
/// Outside [0, 1] clamps to the map edges (20 Hz / 20 kHz). Round-trips
/// freqToNorm within ~1 ulp (hit-testing + double-click placement).
[[nodiscard]] inline double normToFreq(double norm) noexcept {
    if (!(norm > 0.0)) return kDisplayMapMinHz;
    if (!(norm < 1.0)) return kDisplayMapMaxHz;
    return kDisplayMapMinHz
         * std::pow(kDisplayMapMaxHz / kDisplayMapMinHz, norm);
}

/// Minimum usable horizontal footprint of one band card, px (Step 4N18):
/// == the existing min card width, decomposed (not invented): 2 x ~31 px
/// lanes + 32.8 px icon column + 2 x 3 px lane gaps + 2 x 4 px strip padding
/// = 108.8 -> 110. Lanes stay above their 20 px tree floor with margin.
/// Display-geometry only (viewport px); frequency mapping stays in
/// freqToNorm/normToFreq. UI drag/insert limits derive from this; layout
/// never places a card wider than its interval.
constexpr int kMinBandFootprintPx = 110;

/// Legal crossover window in Hz (Step 4N18): keeps kMinBandFootprintPx
/// inside BOTH adjacent bands of the span [spanLoPx, spanHiPx] (neighbour
/// nodes or plot edges, viewport px, stable caller-side geometry — never
/// the dragged node's own candidate, so no feedback/jitter). Returns
/// feasible=false when even the minimum footprints don't fit (callers deny
/// without writes); loHz/hiHz then read the full display range so a missed
/// check degrades to the old ratio-only behaviour instead of jumping.
/// Pure: unit-tested headless.
struct FootprintWindowHz {
    double loHz = kDisplayMapMinHz;
    double hiHz = kDisplayMapMaxHz;
    bool feasible = false;
};

[[nodiscard]] inline FootprintWindowHz footprintWindowHz(double spanLoPx,
                                                        double spanHiPx,
                                                        double plotW) noexcept {
    FootprintWindowHz r;
    if (!(plotW > 0.0))
        return r;
    const double lo = spanLoPx + (double)kMinBandFootprintPx;
    const double hi = spanHiPx - (double)kMinBandFootprintPx;
    if (!(hi >= lo))
        return r;
    r.loHz = normToFreq(lo / plotW);
    r.hiHz = normToFreq(hi / plotW);
    r.feasible = true;
    return r;
}

/// Drag constraint solver for crossover nodes (Step 4I): clamps a wanted
/// frequency to [25, 20000] Hz and to min-ratio 2.0 against the sounding
/// neighbours (0 = no neighbour on that side). Never reorders: with both
/// neighbours the feasible window is honoured, and an infeasible window
/// (neighbours tighter than the ratio — only via external edits) stops at
/// the nearer bound. Pure: the component calls it per mouse move;
/// unit-tested headless.
[[nodiscard]] inline double dragClampHz(double wantHz, double prevHz,
                                       double nextHz) noexcept {
    double lo = (double)kXoverMinHz;
    double hi = (double)kXoverMaxHz;
    if (prevHz > 0.0) {
        const double need = prevHz * (double)kXoverMinRatio;
        if (need > lo) lo = need;
    }
    if (nextHz > 0.0) {
        const double need = nextHz / (double)kXoverMinRatio;
        if (need < hi) hi = need;
    }
    if (lo > hi) {
        // Infeasible: stop at the nearer bound (no pass-through).
        const double dLo = (wantHz >= lo) ? (wantHz - lo) : (lo - wantHz);
        const double dHi = (wantHz >= hi) ? (wantHz - hi) : (hi - wantHz);
        return (dLo <= dHi) ? lo : hi;
    }
    if (wantHz < lo) return lo;
    if (wantHz > hi) return hi;
    return wantHz;
}

/// Crossover-node label for the analyzer overlay (Step 4H, read-only):
/// integer Hz below 1 kHz ("150", "500"), trimmed kilo above
/// ("1k", "1.5k", "2.5k", "12k", "20k"). std::string: zero JUCE here,
// the component converts on paint.
[[nodiscard]] inline std::string formatXoverLabelHz(double freqHz) {
    if (!(freqHz >= 1000.0)) {
        const long h = std::lround(freqHz);
        return std::to_string(h < 0 ? 0 : h);
    }
    const double k = freqHz / 1000.0;
    const long rounded10 = std::lround(k * 10.0);
    const long whole = rounded10 / 10;
    const long frac = rounded10 % 10;
    std::string s = std::to_string(whole);
    if (frac != 0) {
        s += ".";
        s += (char)('0' + frac);
    }
    s += "k";
    return s;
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
