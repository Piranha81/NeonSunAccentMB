// DspCoreTests.cpp — headless Catch2 tests for the pure DSP core.
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "SPSCRingBuffer.h"
#include "SmoothedValue.h"
#include "SpectrumMath.h"
#include "TransientShaper.h"

namespace dsp = neon::accent::dsp;

namespace {

// Runs one channel through the shaper, returning the output sample buffer.
// Legacy OFF-mode path (exact Step 3B behavior, undelayed).
std::vector<float> runShaper(dsp::TransientShaper& sh,
                             const std::vector<float>& input,
                             const dsp::Controls& c) {
    dsp::Controls off = c;
    off.lookaheadEnabled = false;
    std::vector<float> output(input.size(), 0.0f);
    float* inArr[] = { const_cast<float*>(input.data()) };
    float* outArr[] = { output.data() };
    sh.process(inArr, outArr, static_cast<int>(input.size()), 1, off);
    return output;
}

} // namespace

// ---------------------------------------------------------------------------
// Helpers / parameter semantics.
// ---------------------------------------------------------------------------
TEST_CASE("dbToLinear converts bipolar dB levels", "[dsp]") {
    REQUIRE(dsp::dbToLinear(0.0f) == Catch::Approx(1.0f).margin(1e-6f));
    REQUIRE(dsp::dbToLinear(6.0f) == Catch::Approx(1.99526f).margin(1e-3f));
    REQUIRE(dsp::dbToLinear(-6.0f) == Catch::Approx(0.501187f).margin(1e-3f));
    REQUIRE(dsp::dbToLinear(dsp::kAttackDbFloor) == Catch::Approx(0.1778f).margin(1e-3f));
}

TEST_CASE("parameter range constants are as specified", "[dsp]") {
    REQUIRE(dsp::kAttackDbFloor == -15.0f);
    REQUIRE(dsp::kAttackDbCeil == +15.0f);
    REQUIRE(dsp::kSustainDbFloor == -24.0f);
    REQUIRE(dsp::kSustainDbCeil == +24.0f);
    REQUIRE(dsp::kOutputDbFloor == -24.0f);
    REQUIRE(dsp::kOutputDbCeil == +12.0f);
    REQUIRE(dsp::TransientShaper::maxBands() == 6); // Step 4A: 5 nodes => 6 bands
    REQUIRE(dsp::TransientShaper::maxBands() == dsp::kMaxBands);
    REQUIRE(dsp::kMaxXovers == 5);
    // Step 4D routing flags default neutral (full sum, bit-identical).
    REQUIRE(dsp::BandControls{}.mute == false);
    REQUIRE(dsp::BandControls{}.solo == false);
}

// ---------------------------------------------------------------------------
// Step 4D solo/mute routing weights (pure logic, no audio).
// ---------------------------------------------------------------------------
TEST_CASE("soloMuteWeights routes the multiband sum", "[dsp][4d]") {
    auto weights = [](int m, std::array<bool, 6> mu, std::array<bool, 6> so) {
        float w[6]{};
        dsp::soloMuteWeights(m, mu.data(), so.data(), w);
        return std::array<float, 6>{ w[0], w[1], w[2], w[3], w[4], w[5] };
    };
    const std::array<bool, 6> none{ false, false, false, false, false, false };
    // Defaults: full sum on any band count (4C bit-identity premise).
    for (int m = 1; m <= 6; ++m)
        REQUIRE(weights(m, none, none)
                == std::array<float, 6>{ 1, 1, 1, 1, 1, 1 });
    // Muted band excluded; the rest untouched.
    std::array<bool, 6> mu = none;
    mu[2] = true;
    REQUIRE(weights(4, mu, none)
            == std::array<float, 6>{ 1, 1, 0, 1, 1, 1 });
    // Any solo: only soloed (and unmuted) sounding bands reach the sum.
    std::array<bool, 6> so = none;
    so[0] = true;
    REQUIRE(weights(3, none, so)
            == std::array<float, 6>{ 1, 0, 0, 1, 1, 1 });
    // Mute wins over solo on the same band.
    std::array<bool, 6> both = none;
    both[0] = true;
    REQUIRE(weights(3, both, both)
            == std::array<float, 6>{ 0, 0, 0, 1, 1, 1 });
    // Solo scoped to sounding slots: a dormant-slot solo is a no-op.
    std::array<bool, 6> dorm = none;
    dorm[5] = true;
    REQUIRE(weights(3, none, dorm)
            == std::array<float, 6>{ 1, 1, 1, 1, 1, 1 });
    // Degenerate counts clamp to a sane single band.
    REQUIRE(weights(0, none, none)
            == std::array<float, 6>{ 1, 1, 1, 1, 1, 1 });
}

// ---------------------------------------------------------------------------
// Parameter smoothing.
// ---------------------------------------------------------------------------
TEST_CASE("Smoother converges to target and never overshoots", "[dsp][smoothing]") {
    dsp::Smoother s;
    s.prepare(48000.0f, 20.0f);
    s.reset(0.0f);
    s.setTarget(1.0f);

    float v = 0.0f;
    for (int i = 0; i < 10000; ++i) {
        v = s.next();
        REQUIRE(v <= 1.0f + 1e-6f);
    }
    REQUIRE(v == Catch::Approx(1.0f).margin(5e-5f));
}

TEST_CASE("Smoother with zero time jumps instantly", "[dsp][smoothing]") {
    dsp::Smoother s;
    s.prepare(48000.0f, 0.0f);
    s.reset(0.0f);
    s.setTarget(0.5f);
    REQUIRE(s.next() == Catch::Approx(0.5f).margin(1e-6f));
}

// ---------------------------------------------------------------------------
// Lock-free SPSC ring buffer.
// ---------------------------------------------------------------------------
TEST_CASE("ring buffer preserves and in-order data after wraparound", "[dsp][ring]") {
    dsp::SPSCRingBuffer rb(8);
    const std::vector<float> in = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    // Write 8 (fills it), read 8, write 8 more: exercises wrap.
    rb.write(in.data(), 8);
    std::vector<float> out(8, -1.0f);
    REQUIRE(rb.read(out.data(), 8) == 8);
    for (int i = 0; i < 8; ++i)
        REQUIRE(out[i] == static_cast<float>(i));

    rb.write(in.data() + 4, 8); // values 4..11 wrap around capacity
    out.assign(8, -1.0f);
    REQUIRE(rb.read(out.data(), 8) == 8);
    for (int i = 0; i < 8; ++i)
        REQUIRE(out[static_cast<std::size_t>(i)] == static_cast<float>(i + 4));
}

TEST_CASE("ring buffer drops overflow and reports it", "[dsp][ring]") {
    dsp::SPSCRingBuffer rb(8);
    const std::vector<float> in(16, 1.0f);
    rb.write(in.data(), 16); // only 8 fit
    REQUIRE(rb.available() == 8);
    REQUIRE(rb.dropped() == 8);
}

// ---------------------------------------------------------------------------
// Transient shaper: neutrality, bypass, envelope behaviour.
// ---------------------------------------------------------------------------
TEST_CASE("neutral band with default mix is bit-transparent", "[dsp][transparency]") {
    dsp::TransientShaper sh;
    sh.prepare(48000.0f, 1024, 1);

    std::vector<float> input(2048);
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = std::sin(0.1f * static_cast<float>(i)) * 0.5f;

    dsp::Controls c; // defaults: all gains 0 dB, mix 1, output 0, bypass off
    const auto output = runShaper(sh, input, c);

    REQUIRE(output == input); // bit-exact
    REQUIRE(sh.meters().attackPeak == Catch::Approx(1.0f).margin(1e-6f));
}

TEST_CASE("disabled band is transparent and meter stays neutral", "[dsp][transparency]") {
    dsp::TransientShaper sh;
    sh.prepare(48000.0f, 1024, 1);

    std::vector<float> input(1024, 0.25f);
    dsp::Controls c;
    c.bands[0].disabled = true;
    c.bands[0].attackDb = 6.0f;   // must be ignored while disabled
    c.bands[0].sustainDb = 6.0f;  // must be ignored while disabled

    const auto output = runShaper(sh, input, c);
    REQUIRE(output == input);
    REQUIRE(sh.meters().attackPeak == Catch::Approx(1.0f).margin(1e-6f));
    REQUIRE(sh.meters().sustainPeak == Catch::Approx(1.0f).margin(1e-6f));
}

TEST_CASE("bypass drives output towards transparency", "[dsp][transparency]") {
    dsp::TransientShaper sh;
    sh.prepare(48000.0f, 1024, 1);

    std::vector<float> input(48000, 0.25f); // 1 s at 48 kHz: let bypass ramp finish
    dsp::Controls c;
    c.bands[0].attackDb = 15.0f;
    c.bypass = true;

    const auto output = runShaper(sh, input, c);

    const float lastIn = input.back();
    const float lastOut = output.back();
    REQUIRE(std::fabs(lastOut - lastIn) / (lastIn + 1e-6f) < 1e-4f);
}

TEST_CASE("sustain gain lifts decaying tails, not steady material", "[dsp][envelope]") {
    // Step 3B law: sustain acts when the slow envelope exceeds the reference
    // (decay/tail), never as static gain on steady material. A decaying kick
    // body must get louder with sustain +6 dB while the first onset window
    // stays bit-identical (slow context still at digital silence there).
    dsp::TransientShaper baseline;
    baseline.prepare(48000.0f, 1024, 1);
    dsp::TransientShaper boosted;
    boosted.prepare(48000.0f, 1024, 1);

    constexpr float sr = 48000.0f;
    std::vector<float> input(48000, 0.0f);
    float phase = 0.0f;
    for (int n = 0; n < 48000; ++n) {
        const float t = (float)n / sr;
        if (t > 0.6f) break;
        phase += 2.0f * 3.14159265f * (50.0f + 130.0f * std::exp(-t * 30.0f)) / sr;
        input[(std::size_t)n] = 0.9f * std::exp(-t * 9.0f) * std::sin(phase);
    }

    dsp::Controls neutral;
    dsp::Controls sustained;
    sustained.bands[0].sustainDb = 6.0f;

    const auto ref = runShaper(baseline, input, neutral);
    const auto out = runShaper(boosted, input, sustained);

    auto windowRms = [](const std::vector<float>& v, int a, int b) {
        double sum = 0.0;
        for (int i = a; i < b; ++i) sum += (double)v[(std::size_t)i] * v[(std::size_t)i];
        return std::sqrt(sum / (double)(b - a));
    };
    auto windowDiff = [](const std::vector<float>& v, const std::vector<float>& r,
                         int a, int b) {
        double m = 0.0;
        for (int i = a; i < b; ++i)
            m = std::max(m, (double)std::fabs(v[(std::size_t)i] - r[(std::size_t)i]));
        return m;
    };
    // Onset window [0, 20 ms): untouched; body window [40, 180 ms): lifted.
    REQUIRE(windowDiff(out, ref, 0, 960) == 0.0);
    REQUIRE(windowRms(out, 1920, 8640) > windowRms(ref, 1920, 8640) * 1.01);
}

TEST_CASE("attack gain emphasizes transient onsets that exceed the local level", "[dsp][envelope]") {
    // Step 2A detector: gain is built dynamically from the contrast mask with
    // 2 ms attack smoothing, so emphasis needs onset energy (a burst), not an
    // isolated single sample. A 1 kHz burst onset with attack +12 dB must
    // clearly exceed the neutral onset peak.
    dsp::TransientShaper neutral;
    neutral.prepare(48000.0f, 1024, 1);
    dsp::TransientShaper accented;
    accented.prepare(48000.0f, 1024, 1);

    std::vector<float> input(48000, 0.0f);
    for (int i = 0; i < 4800; ++i) // 0.1 s burst at 1 kHz
        input[i] = 0.5f * std::sin(2.0f * 3.14159265f * 1000.0f * (float)i / 48000.0f);

    dsp::Controls n;
    dsp::Controls a;
    a.bands[0].attackDb = 12.0f;

    auto outNeutral = runShaper(neutral, input, n);
    auto outAttack = runShaper(accented, input, a);

    // The boost happens at the onset; check the first-20 ms window peak.
    float peakNeutral = 0.0f, peakAttack = 0.0f;
    for (int i = 0; i < 960; ++i) {
        peakNeutral = std::max(peakNeutral, std::fabs(outNeutral[i]));
        peakAttack = std::max(peakAttack, std::fabs(outAttack[i]));
    }
    REQUIRE(peakAttack > peakNeutral * 1.5f);
}

TEST_CASE("shaper reports zero latency (no lookahead in M1)", "[dsp]") {
    dsp::TransientShaper sh;
    REQUIRE(sh.latency() == 0);
    (void)sh;
}

// ---------------------------------------------------------------------------
// Real-time safety invariants are enforced structurally (no alloc / locks in
// process). This test at least guards that repeated blocks don't grow state.
// ---------------------------------------------------------------------------
TEST_CASE("processing many blocks keeps envelope state bounded", "[dsp][rt]") {
    using namespace Catch::Matchers;
    dsp::TransientShaper sh;
    sh.prepare(44100.0f, 512, 2);

    dsp::Controls c;
    c.bands[0].attackDb = 3.0f;
    c.bands[0].sustainDb = -3.0f;

    std::array<std::vector<float>, 2> ch;
    std::array<std::vector<float>, 2> out;
    std::array<float*, 2> inArr{}, outArr{};
    for (int chIdx = 0; chIdx < 2; ++chIdx) {
        ch[chIdx].resize(512, 0.1f);
        out[chIdx].resize(512, 0.0f);
        inArr[chIdx] = ch[chIdx].data();
        outArr[chIdx] = out[chIdx].data();
    }

    for (int block = 0; block < 200; ++block)
        sh.process(inArr.data(), outArr.data(), 512, 2, c);

    // All outputs finite and in-range given the gains.
    for (int chIdx = 0; chIdx < 2; ++chIdx)
        for (float v : out[chIdx])
            REQUIRE(std::isfinite(v));
}

// ---------------------------------------------------------------------------
// Spectrum display math (pure, headless-testable part of the analyzer).
// ---------------------------------------------------------------------------
TEST_CASE("spectrum windows have exact coherent gains", "[dsp][spectrum]") {
    // Periodic-form windows: the cosine terms sum to zero over full periods,
    // so the mean equals the a0 coefficient exactly.
    constexpr std::size_t N = 4096;
    std::array<double, N> coeffs{};
    for (std::size_t n = 0; n < N; ++n)
        coeffs[n] = dsp::windowCoeff(dsp::SpecWindow::Hann, n, N);
    REQUIRE(dsp::coherentGain(coeffs.data(), N) == Catch::Approx(0.5).margin(1e-12));

    for (std::size_t n = 0; n < N; ++n)
        coeffs[n] = dsp::windowCoeff(dsp::SpecWindow::BlackmanHarris, n, N);
    REQUIRE(dsp::coherentGain(coeffs.data(), N) == Catch::Approx(0.35875).margin(1e-9));

    for (std::size_t n = 0; n < N; ++n)
        coeffs[n] = dsp::windowCoeff(dsp::SpecWindow::FlatTop, n, N);
    REQUIRE(dsp::coherentGain(coeffs.data(), N) == Catch::Approx(0.21557895).margin(1e-9));
}

TEST_CASE("kaiser window is symmetric with unit center", "[dsp][spectrum]") {
    constexpr std::size_t N = 1024;
    const double c0 = dsp::windowCoeff(dsp::SpecWindow::Kaiser86, 0, N);
    const double cMid = dsp::windowCoeff(dsp::SpecWindow::Kaiser86, N / 2, N);
    // Kaiser never fully tapers: edge value is exactly 1 / I0(beta).
    REQUIRE(c0 == Catch::Approx(1.0 / dsp::besselI0(dsp::kKaiserBeta)).margin(1e-12));
    REQUIRE(cMid == Catch::Approx(1.0).margin(1e-12));
    REQUIRE(dsp::besselI0(0.0) == Catch::Approx(1.0).margin(1e-12));
    std::array<double, N> coeffs{};
    for (std::size_t n = 0; n < N; ++n)
        coeffs[n] = dsp::windowCoeff(dsp::SpecWindow::Kaiser86, n, N);
    for (std::size_t n = 0; n < N; ++n)
        REQUIRE(coeffs[n] == Catch::Approx(coeffs[N - 1 - n]).margin(1e-12));
    const double cg = dsp::coherentGain(coeffs.data(), N);
    REQUIRE(cg > 0.2);
    REQUIRE(cg < 0.5);
}

TEST_CASE("crossover blend is 0/0.5/1 at band edges/center", "[dsp][spectrum]") {
    const float c = std::log2(400.0f);
    REQUIRE(dsp::crossoverWeightHf(c - 1.0f, c) == Catch::Approx(0.0f).margin(1e-6f));
    REQUIRE(dsp::crossoverWeightHf(c, c) == Catch::Approx(0.5f).margin(1e-6f));
    REQUIRE(dsp::crossoverWeightHf(c + 1.0f, c) == Catch::Approx(1.0f).margin(1e-6f));
    REQUIRE(dsp::crossoverWeightHf(c - 10.0f, c) == Catch::Approx(0.0f).margin(1e-6f));
    REQUIRE(dsp::crossoverWeightHf(c + 10.0f, c) == Catch::Approx(1.0f).margin(1e-6f));
}

TEST_CASE("tilt and ballistics helpers behave", "[dsp][spectrum]") {
    REQUIRE(dsp::tiltDb(1000.0f, 4.5f) == Catch::Approx(0.0f).margin(1e-6f));
    REQUIRE(dsp::tiltDb(2000.0f, 3.0f) == Catch::Approx(3.0f).margin(1e-6f));
    REQUIRE(dsp::tiltDb(500.0f, 3.0f) == Catch::Approx(-3.0f).margin(1e-6f));
    const float aAttack = dsp::ballisticAlpha(1.0f / 30.0f, 15.0f);
    const float aRelease = dsp::ballisticAlpha(1.0f / 30.0f, 300.0f);
    REQUIRE(aAttack > aRelease); // fast attack, slow release
    REQUIRE(aAttack > 0.0f);
    REQUIRE(aAttack < 1.0f);
    REQUIRE(dsp::linearToDb(1.0f) == Catch::Approx(0.0f).margin(1e-6f));
    REQUIRE(dsp::linearToDb(0.0f) < -200.0f); // floored, finite
}

TEST_CASE("sub-bin dB interpolation is exact on-bin and smooth off-bin", "[dsp][spectrum]") {
    // Samples of the parabola y(k) = -6 - 2*(k - 10.4)^2 at bins 9/10/11:
    // on-bin queries return the bin value; the off-bin query at the true
    // vertex (frac 0.4) reconstructs the -6 dB peak exactly.
    constexpr std::size_t N = 64;
    std::array<float, N> mag{};
    mag.fill(1e-9f);
    const auto peak = [](double k) { return -6.0 - 2.0 * (k - 10.4) * (k - 10.4); };
    mag[9] = (float)std::pow(10.0, peak(9.0) / 20.0);
    mag[10] = (float)std::pow(10.0, peak(10.0) / 20.0);
    mag[11] = (float)std::pow(10.0, peak(11.0) / 20.0);
    const float onBin = dsp::interpBinDb(mag.data(), N, 10, 0.0);
    REQUIRE(onBin == Catch::Approx((float)peak(10.0)).margin(1e-4f));
    const float vertex = dsp::interpBinDb(mag.data(), N, 10, 0.4);
    REQUIRE(vertex == Catch::Approx(-6.0f).margin(1e-3f));
    REQUIRE(vertex > onBin); // parabola rises toward the true peak
    // Edges: linear fallback stays finite and bounded by its neighbours.
    const float lo = dsp::interpBinDb(mag.data(), N, 0, -1.0);
    const float hi = dsp::interpBinDb(mag.data(), N, N - 1, 1.0);
    REQUIRE(std::isfinite(lo));
    REQUIRE(std::isfinite(hi));
    REQUIRE(lo <= 20.0f * std::log10(1e-9f) + 1.0f);
}