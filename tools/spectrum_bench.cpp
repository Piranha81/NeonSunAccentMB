// spectrum_bench.cpp — headless CPU measurement for the spectrum engine.
//
// Feeds deterministic synthetic audio (sines + noise) through a SharedState
// ring exactly like processBlock does (ring write + epoch bump, paced in
// real time), lets the engine worker chew it, and reports worker CPU as a
// percentage of one core. Requires ACC_SPECTRUM_PERF (set by CMake).
//
// Usage: spectrum_bench [seconds-per-config, default 12]
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

#include "../dsp/SPSCRingBuffer.h"
#include "../gui/SpectrumEngine.h"
#include "../plugin/SharedState.h"

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 512;

// Deterministic broadband-ish feed so both LF and HF paths stay active.
void fillBlock(std::vector<float>& out, std::size_t n, std::uint64_t& phase,
               std::mt19937& rng) {
    std::uniform_real_distribution<float> noise(-0.05f, 0.05f);
    for (std::size_t i = 0; i < n; ++i, ++phase) {
        const double t = (double)phase / kSampleRate;
        const double s = 0.30 * std::sin(2.0 * 3.141592653589793 * 55.0 * t)
                       + 0.25 * std::sin(2.0 * 3.141592653589793 * 1000.0 * t)
                       + 0.15 * std::sin(2.0 * 3.141592653589793 * 8000.0 * t)
                       + (double)noise(rng);
        out[i] = (float)(s * 0.7);
    }
}

double runConfig(accent::plugin::SharedState& shared,
                 accent::gui::SpectrumEngine& engine,
                 const accent::gui::AnalyzerSettings& s, double seconds) {
    engine.setSettings(s);
    engine.setRunning(true);
    engine.takeCpuNanos(); // discard reconfig transient

    accent::dsp::SPSCRingBuffer* ring = shared.spectrum;
    std::vector<float> block((std::size_t)kBlock);
    std::mt19937 rng(42);
    std::uint64_t phase = 0;
    const auto blockNs =
        std::chrono::nanoseconds((long long)(1e9 * (double)kBlock / kSampleRate));
    const int blocks = (int)(seconds / ((double)kBlock / kSampleRate));
    auto next = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; ++b) {
        next += blockNs;
        fillBlock(block, (std::size_t)kBlock, phase, rng);
        // Mimic processBlock: mono tap (already mono here) + ring + epoch.
        ring->write(block.data(), (std::size_t)kBlock);
        shared.spectrumEpoch.fetch_add(1u, std::memory_order_relaxed);
        std::this_thread::sleep_until(next);
    }
    engine.setRunning(false);
    const std::uint64_t nanos = engine.takeCpuNanos();
    const auto bd = engine.takePerfBreakdown();
    const double audioNs = seconds * 1e9;
    std::printf("  [wakes=%llu fftsLf=%llu fftsHf=%llu merges=%llu | drain=%.2fms fft=%.2fms merge=%.2fms]\n",
                (unsigned long long)bd.wakes, (unsigned long long)bd.fftsLf,
                (unsigned long long)bd.fftsHf, (unsigned long long)bd.merges,
                (double)bd.drainNs / 1e6, (double)bd.fftNs / 1e6,
                (double)bd.mergeNs / 1e6);
    (void)audioNs;
    return (double)nanos / (seconds * 1e9) * 100.0;
}

} // namespace

// Verification protocol #2: 1 kHz sine at -6 dBFS must read -6 dB +/- 1 dB
// (validates window coherent-gain normalization end to end; tilt is 0 dB at
// 1 kHz by construction). Returns true on pass.
bool sineCheck(accent::plugin::SharedState& shared,
               accent::gui::SpectrumEngine& engine) {
    accent::gui::AnalyzerSettings s; // defaults (Hann, tilt 4.5, Live)
    engine.setSettings(s);
    engine.setRunning(true);

    accent::dsp::SPSCRingBuffer* ring = shared.spectrum;
    std::vector<float> block((std::size_t)kBlock, 0.0f);
    std::uint64_t phase = 0;
    const auto blockNs =
        std::chrono::nanoseconds((long long)(1e9 * (double)kBlock / kSampleRate));
    auto next = std::chrono::steady_clock::now();
    const int blocks = (int)(3.0 / ((double)kBlock / kSampleRate));
    for (int b = 0; b < blocks; ++b) {
        next += blockNs;
        for (std::size_t i = 0; i < block.size(); ++i, ++phase) {
            const double t = (double)phase / kSampleRate;
            block[i] = (float)(0.5 * std::sin(2.0 * 3.141592653589793 * 1000.0 * t));
        }
        ring->write(block.data(), block.size());
        shared.spectrumEpoch.fetch_add(1u, std::memory_order_relaxed);
        std::this_thread::sleep_until(next);
    }
    // Let ballistics settle, then read the latest published frame.
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    accent::gui::DisplayFrame f;
    for (int i = 0; i < 40 && !engine.pullSnapshot(f); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

    engine.setRunning(false);

    int argmax = 0;
    for (int b = 1; b < accent::gui::kDisplayBins; ++b)
        if (f.db[(std::size_t)b] > f.db[(std::size_t)argmax])
            argmax = b;
    // Bin center near 1 kHz: 20 * 1000^((b+0.5)/512).
    const double fPeak = 20.0 * std::pow(1000.0, ((double)argmax + 0.5) / 512.0);
    const float vPeak = f.db[(std::size_t)argmax];
    const bool freqOk = std::abs(fPeak - 1000.0) < 100.0;
    const bool levelOk = vPeak > -7.0f && vPeak < -5.0f;
    std::printf("sine 1kHz -6dBFS: peak %.0f Hz @ %.2f dB -> %s\n", fPeak, (double)vPeak,
                (freqOk && levelOk && f.hasSignal) ? "PASS" : "FAIL");
    return freqOk && levelOk && f.hasSignal;
}

int main(int argc, char** argv) {
    double seconds = 12.0;
    if (argc > 1) seconds = std::max(2.0, std::atof(argv[1]));

    accent::plugin::SharedState shared;
    accent::dsp::SPSCRingBuffer ring(32768);
    shared.spectrum = &ring;
    shared.sampleRateHz.store(kSampleRate, std::memory_order_release);

    accent::gui::SpectrumEngine engine(shared);

    accent::gui::AnalyzerSettings def; // defaults: 16384 / 1024 / 75 %
    const double pctDef = runConfig(shared, engine, def, seconds);

    accent::gui::AnalyzerSettings max = def;
    max.lfSize = 16384;
    max.hfSize = 2048;
    max.overlapPct = 75;
    const double pctMax = runConfig(shared, engine, max, seconds);

    // Informational worst hop-rate corner (min-hop guard engaged: HF hop is
    // forced to 5 ms instead of the natural 64-sample hop at 87.5 %).
    accent::gui::AnalyzerSettings worstHop = def;
    worstHop.lfSize = 8192;
    worstHop.hfSize = 512;
    worstHop.overlapPct = 87;
    const double pctHop = runConfig(shared, engine, worstHop, seconds);

    std::printf("spectrum_bench sr=%.0f block=%d seconds/config=%.1f\n", kSampleRate,
                kBlock, seconds);
    std::printf("default  (LF16384/HF1024/75%%): %.3f%% of one core\n", pctDef);
    std::printf("max      (LF16384/HF2048/75%%): %.3f%% of one core\n", pctMax);
    std::printf("worst-hop (LF8192/HF512/87.5%%): %.3f%% of one core\n", pctHop);
    std::printf("budget: default<=1%% %s, max<=2%% %s\n",
                pctDef <= 1.0 ? "PASS" : "FAIL", pctMax <= 2.0 ? "PASS" : "FAIL");
    const bool sineOk = sineCheck(shared, engine);
    return (pctDef <= 1.0 && pctMax <= 2.0 && sineOk) ? 0 : 2;
}
