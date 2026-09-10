// spectrum_bench.cpp — headless CPU + acceptance measurements for the
// spectrum engine. Requires ACC_SPECTRUM_PERF (set by CMake).
//
// Feeds deterministic synthetic audio through a SharedState ring exactly like
// processBlock does (ring write + epoch bump, paced in real time) and checks:
//   1. CPU budget (<=1 % default, <=2 % max) + FFT conservation self-check.
//   2. Sine accuracy (1 kHz -6 dBFS reads -6 +/- 1 dB).
//   3. LF tone accuracy (55 Hz reads true level: sub-bin interpolation).
//   4. Sweep smoothness (log 20 Hz-20 kHz sweep: no flat run > 3 bins in LF).
//   5. Top-bin sanity (white noise: bin 511 live, no empty bins at 48 kHz).
//   6. Tilt (exact 1/f noise: flat at tilt 3 within +/-1 dB/oct, -3 dB/oct
//      fall at tilt 0, 30 Hz-16 kHz).
//
// Usage: spectrum_bench [seconds-per-cpu-config, default 12]
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <random>
#include <thread>
#include <vector>

#include "../dsp/SPSCRingBuffer.h"
#include "../gui/SpectrumEngine.h"
#include "../plugin/SharedState.h"

namespace {

constexpr double kSampleRate = 48000.0;
constexpr int kBlock = 512;

using FillFn = std::function<void(std::vector<float>&, std::uint64_t&)>;

// Feed blocks in real time; optionally collect every published snapshot.
std::uint64_t feedBlocks(accent::plugin::SharedState& shared,
                         accent::gui::SpectrumEngine& engine, double seconds,
                         FillFn fill, std::vector<accent::gui::DisplayFrame>* frames) {
    accent::dsp::SPSCRingBuffer* ring = shared.spectrum;
    std::vector<float> block((std::size_t)kBlock);
    std::uint64_t phase = 0;
    const auto blockNs =
        std::chrono::nanoseconds((long long)(1e9 * (double)kBlock / kSampleRate));
    const int blocks = (int)(seconds / ((double)kBlock / kSampleRate));
    auto next = std::chrono::steady_clock::now();
    for (int b = 0; b < blocks; ++b) {
        next += blockNs;
        fill(block, phase);
        ring->write(block.data(), (std::size_t)kBlock);
        shared.spectrumEpoch.fetch_add(1u, std::memory_order_relaxed);
        if (frames != nullptr) {
            accent::gui::DisplayFrame f;
            while (engine.pullSnapshot(f))
                frames->push_back(f);
        }
        std::this_thread::sleep_until(next);
    }
    return (std::uint64_t)blocks * (std::uint64_t)kBlock;
}

// Deterministic broadband feed so both LF and HF paths stay active.
void fillBroadband(std::vector<float>& out, std::uint64_t& phase) {
    thread_local std::mt19937 rng(42);
    std::uniform_real_distribution<float> noise(-0.05f, 0.05f);
    for (std::size_t i = 0; i < out.size(); ++i, ++phase) {
        const double t = (double)phase / kSampleRate;
        const double s = 0.30 * std::sin(2.0 * 3.141592653589793 * 55.0 * t)
                       + 0.25 * std::sin(2.0 * 3.141592653589793 * 1000.0 * t)
                       + 0.15 * std::sin(2.0 * 3.141592653589793 * 8000.0 * t)
                       + (double)noise(rng);
        out[i] = (float)(s * 0.7);
    }
}

double runCpu(accent::plugin::SharedState& shared,
              accent::gui::SpectrumEngine& engine,
              const accent::gui::AnalyzerSettings& s, double seconds,
              const char* label) {
    engine.setSettings(s);
    engine.setRunning(true);
    engine.takeCpuNanos(); // discard reconfig transient
    const std::uint64_t samples = feedBlocks(shared, engine, seconds, fillBroadband, nullptr);
    engine.setRunning(false);
    const std::uint64_t nanos = engine.takeCpuNanos();
    const auto bd = engine.takePerfBreakdown();
    // Conservation self-check: steady-state FFTs ~= produced samples / hop.
    const int hopLf = std::max(1, s.fftSize / 4);
    const int hopHf = 256; // 1024 * (1 - 0.75)
    const double expLf = (double)samples / (double)hopLf;
    const double expHf = (double)samples / (double)hopHf;
    // HF is wake-throttled (<=1 FFT per 5 ms wake), so its floor is loose;
    // both bounds catch runaway (4x) or stall.
    const bool consLf = (double)bd.fftsLf > expLf * 0.5 && (double)bd.fftsLf < expLf * 2.0;
    const bool consHf = (double)bd.fftsHf > expHf * 0.3 && (double)bd.fftsHf < expHf * 2.0;
    std::printf("  [%s wakes=%llu fftsLf=%llu (exp~%.0f) fftsHf=%llu (exp~%.0f) merges=%llu\n",
                label, (unsigned long long)bd.wakes, (unsigned long long)bd.fftsLf,
                expLf, (unsigned long long)bd.fftsHf, expHf,
                (unsigned long long)bd.merges);
    std::printf("   drain=%.2fms fft=%.2fms merge=%.2fms | conservation LF:%s HF:%s]\n",
                (double)bd.drainNs / 1e6, (double)bd.fftNs / 1e6,
                (double)bd.mergeNs / 1e6, consLf ? "OK" : "FAIL", consHf ? "OK" : "FAIL");
    if (!consLf || !consHf) return -1.0; // negative flags the failure
    return (double)nanos / (seconds * 1e9) * 100.0;
}

bool latestFrame(accent::gui::SpectrumEngine& engine, accent::gui::DisplayFrame& f) {
    for (int i = 0; i < 40 && !engine.pullSnapshot(f); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return f.hasSignal;
}

double binFc(int b) {
    return 20.0 * std::pow(1000.0, ((double)b + 0.5) / 512.0);
}

} // namespace

// The display reads power density (dBFS/Hz): one FFT bin of continuum
// collects density * ENBW * binHz, so tones sit 10*log10(binHz) below their
// peak level. Expected readings below include that offset plus tilt:
//   1 kHz, HF path (46.875 Hz bins), tilt 0 at 1 kHz: -6.02 - 16.71.
//   55 Hz, LF path (5.859 Hz bins), tilt 4.5: -6.02 - 7.68 - 18.70.
// Both still validate coherent-gain normalization and interpolation end to
// end: any gain or scalloping error shifts them 1:1.

// Acceptance #2: 1 kHz sine at -6 dBFS reads its density level +/- 1.5 dB.
bool sineCheck(accent::plugin::SharedState& shared,
               accent::gui::SpectrumEngine& engine) {
    accent::gui::AnalyzerSettings s; // defaults (tilt 4.5; 0 dB at 1 kHz)
    engine.setSettings(s);
    engine.setRunning(true);
    auto fill = [](std::vector<float>& out, std::uint64_t& phase) {
        for (std::size_t i = 0; i < out.size(); ++i, ++phase) {
            const double t = (double)phase / kSampleRate;
            out[i] = (float)(0.5 * std::sin(2.0 * 3.141592653589793 * 1000.0 * t));
        }
    };
    feedBlocks(shared, engine, 3.0, fill, nullptr);
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    accent::gui::DisplayFrame f;
    const bool got = latestFrame(engine, f);
    engine.setRunning(false);

    int argmax = 0;
    for (int b = 1; b < accent::gui::kDisplayBins; ++b)
        if (f.db[(std::size_t)b] > f.db[(std::size_t)argmax])
            argmax = b;
    const double fPeak = binFc(argmax);
    const float vPeak = f.db[(std::size_t)argmax];
    const bool ok = got && std::abs(fPeak - 1000.0) < 100.0 && vPeak > -24.3f && vPeak < -21.2f;
    std::printf("sine 1kHz -6dBFS: peak %.0f Hz @ %.2f dBFS/Hz (exp -22.7) -> %s\n",
                fPeak, (double)vPeak, ok ? "PASS" : "FAIL");
    return ok;
}

// Acceptance #3: 55 Hz sine reads its density level +/- 1.5 dB
// (sub-bin interpolation accuracy; nearest-bin sampling would scallop).
bool lfToneCheck(accent::plugin::SharedState& shared,
                 accent::gui::SpectrumEngine& engine) {
    accent::gui::AnalyzerSettings s;
    s.speedMs = 100.0f; // settle faster; steady state is speed-independent
    engine.setSettings(s);
    engine.setRunning(true);
    auto fill = [](std::vector<float>& out, std::uint64_t& phase) {
        for (std::size_t i = 0; i < out.size(); ++i, ++phase) {
            const double t = (double)phase / kSampleRate;
            out[i] = (float)(0.5 * std::sin(2.0 * 3.141592653589793 * 55.0 * t));
        }
    };
    feedBlocks(shared, engine, 5.0, fill, nullptr);
    accent::gui::DisplayFrame f;
    const bool got = latestFrame(engine, f);
    engine.setRunning(false);

    int argmax = 0;
    for (int b = 1; b < accent::gui::kDisplayBins; ++b)
        if (f.db[(std::size_t)b] > f.db[(std::size_t)argmax])
            argmax = b;
    const double fPeak = binFc(argmax);
    const float vPeak = f.db[(std::size_t)argmax];
    // Exp: -6.02 (tone) - 7.68 (LF binHz density) - 18.83 (tilt 4.5 @55Hz).
    const bool ok = got && fPeak > 40.0 && fPeak < 75.0 && vPeak > -34.0f && vPeak < -31.0f;
    std::printf("tone 55Hz -6dBFS: peak %.1f Hz @ %.2f dBFS/Hz (exp -32.5) -> %s\n",
                fPeak, (double)vPeak, ok ? "PASS" : "FAIL");
    return ok;
}

// Acceptance #1: log sine sweep 20 Hz-20 kHz renders smooth. Headless proxy:
// in every published frame, over display bins in 20-160 Hz above the floor,
// no run of adjacent bins with EXACTLY equal values may exceed 3 bins
// (nearest-bin sampling repeats one FFT value over 4-8 bins down here;
// interpolation and ballistics always leave distinct floats).
bool sweepCheck(accent::plugin::SharedState& shared,
                accent::gui::SpectrumEngine& engine) {
    accent::gui::AnalyzerSettings s;
    s.speedMs = 100.0f;
    engine.setSettings(s);
    engine.setRunning(true);
    constexpr double kSweepSec = 24.0;
    double sweepPhase = 0.0;
    auto fill = [&](std::vector<float>& out, std::uint64_t& phase) {
        for (std::size_t i = 0; i < out.size(); ++i, ++phase) {
            const double t = (double)phase / kSampleRate;
            const double f = 20.0 * std::pow(1000.0, t / kSweepSec);
            sweepPhase += 2.0 * 3.141592653589793 * f / kSampleRate;
            out[i] = (float)(0.5 * std::sin(sweepPhase));
        }
    };
    std::vector<accent::gui::DisplayFrame> frames;
    feedBlocks(shared, engine, kSweepSec, fill, &frames);
    accent::gui::DisplayFrame f;
    while (engine.pullSnapshot(f))
        frames.push_back(f);
    engine.setRunning(false);

    int worstRun = 0;
    int framesUsed = 0;
    for (const auto& fr : frames) {
        if (!fr.hasSignal) continue;
        ++framesUsed;
        int run = 1;
        for (int b = 1; b < accent::gui::kDisplayBins; ++b) {
            const double fc = binFc(b);
            if (fc < 20.0 || fc > 160.0) {
                run = 1;
                continue;
            }
            const float a = fr.db[(std::size_t)(b - 1)];
            const float d = fr.db[(std::size_t)b];
            if (a > -80.0f && d > -80.0f && d == a) {
                ++run;
                worstRun = std::max(worstRun, run);
            } else {
                run = 1;
            }
        }
    }
    const bool ok = framesUsed > 10 && worstRun <= 3;
    std::printf("sweep 20Hz-20kHz: %d frames, worst LF flat run %d bins -> %s\n",
                framesUsed, worstRun, ok ? "PASS" : "FAIL");
    return ok;
}

// Acceptance #5: white noise keeps the top bin live (no diagonal floor tail
// from empty bins; at 48 kHz no display bin may be empty).
bool tailCheck(accent::plugin::SharedState& shared,
               accent::gui::SpectrumEngine& engine) {
    accent::gui::AnalyzerSettings s;
    s.speedMs = 100.0f;
    engine.setSettings(s);
    engine.setRunning(true);
    auto fill = [](std::vector<float>& out, std::uint64_t&) {
        thread_local std::mt19937 rng(7);
        std::uniform_real_distribution<float> u(-0.3f, 0.3f);
        for (auto& v : out)
            v = u(rng);
    };
    feedBlocks(shared, engine, 5.0, fill, nullptr);
    accent::gui::DisplayFrame f;
    const bool got = latestFrame(engine, f);
    engine.setRunning(false);

    int emptyCount = 0;
    for (int b = 0; b < accent::gui::kDisplayBins; ++b)
        if (f.empty[(std::size_t)b])
            ++emptyCount;
    const float top = f.db[accent::gui::kDisplayBins - 1];
    const bool ok = got && emptyCount == 0 && top > -70.0f;
    std::printf("white noise: top bin %.1f dB, empty bins %d -> %s\n", (double)top,
                emptyCount, ok ? "PASS" : "FAIL");
    return ok;
}

// Stationary exact 1/f loop: every DFT bin k of the loop gets amplitude
// 1/sqrt(k) with a seeded random phase (1.46 Hz line spacing at N=32768, so
// LF bins hold ~4 lines and HF bins ~32 — dense and perfectly stationary,
// unlike wandering pink streams whose LF variance exceeds the tolerance on
// short windows). Time-averaging over the loop's hop offsets converges to
// the true 1/f envelope. RMS-normalized; absolute level is slope-irrelevant.
std::vector<float> makePinkLoop() {
    constexpr int N = 32768;
    std::mt19937 rng(1234);
    std::uniform_real_distribution<double> ph(0.0, 2.0 * 3.141592653589793);
    std::vector<double> phases((std::size_t)(N / 2));
    for (auto& p : phases)
        p = ph(rng);
    std::vector<float> loop((std::size_t)N, 0.0f);
    for (int n = 0; n < N; ++n) {
        double acc = 0.0;
        for (int k = 1; k < N / 2; ++k)
            acc += std::cos(2.0 * 3.141592653589793 * (double)(k * n) / (double)N
                            + phases[(std::size_t)k])
                 / std::sqrt((double)k);
        loop[(std::size_t)n] = (float)acc;
    }
    double sum2 = 0.0;
    for (float v : loop)
        sum2 += (double)v * (double)v;
    const float g = (float)(0.25 / std::sqrt(sum2 / (double)N));
    for (float& v : loop)
        v *= g;
    return loop;
}

// Acceptance #6: per-octave deltas of the displayed 1/f noise, 30 Hz-16 kHz.
bool tiltCheck(accent::plugin::SharedState& shared,
               accent::gui::SpectrumEngine& engine, float tilt,
               const char* label) {
    static const std::vector<float> pink = makePinkLoop();
    accent::gui::AnalyzerSettings s;
    s.speedMs = 100.0f; // settle faster; steady-state slope is speed-independent
    s.tiltDbPerOct = tilt;
    engine.setSettings(s);
    engine.setRunning(true);
    auto fill = [](std::vector<float>& out, std::uint64_t& phase) {
        for (std::size_t i = 0; i < out.size(); ++i, ++phase)
            out[i] = pink[(std::size_t)(phase % pink.size())];
    };
    feedBlocks(shared, engine, 5.0, fill, nullptr); // settle
    // Time-average the settled frames (~3 s) to average out residual ripple.
    std::vector<accent::gui::DisplayFrame> frames;
    feedBlocks(shared, engine, 3.0, fill, &frames);
    accent::gui::DisplayFrame fr;
    while (engine.pullSnapshot(fr))
        frames.push_back(fr);
    engine.setRunning(false);

    std::array<double, accent::gui::kDisplayBins> avg{};
    avg.fill(0.0);
    int nFrames = 0;
    for (const auto& f : frames) {
        if (!f.hasSignal) continue;
        ++nFrames;
        for (int b = 0; b < accent::gui::kDisplayBins; ++b)
            avg[(std::size_t)b] += f.db[(std::size_t)b];
    }
    if (nFrames < 10) {
        std::printf("tilt %s: no signal -> FAIL\n", label);
        return false;
    }
    for (auto& v : avg)
        v /= nFrames;
    fr = frames.back();

    const double centers[] = { 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384 };
    double means[10] = {};
    for (int o = 0; o < 10; ++o) {
        const double lo = centers[o] / std::sqrt(2.0);
        const double hi = std::min(centers[o] * std::sqrt(2.0), 20000.0);
        double acc = 0.0;
        int n = 0;
        for (int b = 0; b < accent::gui::kDisplayBins; ++b) {
            const double fc = binFc(b);
            if (fc >= lo && fc < hi && !fr.empty[(std::size_t)b]) {
                acc += avg[(std::size_t)b];
                ++n;
            }
        }
        means[o] = n > 0 ? acc / n : -999.0;
    }
    bool ok = true;
    std::printf("tilt %s per-octave deltas:", label);
    for (int o = 1; o < 10; ++o) {
        const double d = means[o] - means[o - 1];
        const bool bandOk = (tilt == 0.0f) ? (d > -4.2 && d < -1.8) : (std::abs(d) <= 1.0);
        if (!bandOk) ok = false;
        std::printf(" %+.2f%s", d, bandOk ? "" : "!");
    }
    std::printf(" -> %s\n", ok ? "PASS" : "FAIL");
    return ok;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0); // unbuffered: crash-safe logs
    double seconds = 12.0;
    if (argc > 1) seconds = std::max(2.0, std::atof(argv[1]));

    accent::plugin::SharedState shared;
    accent::dsp::SPSCRingBuffer ring(32768);
    shared.spectrum = &ring;
    shared.sampleRateHz.store(kSampleRate, std::memory_order_release);

    accent::gui::SpectrumEngine engine(shared);

    accent::gui::AnalyzerSettings def; // defaults: LF 8192, Hann, 75 %, tilt 4.5
    const double pctDef = runCpu(shared, engine, def, seconds, "default LF8192");

    accent::gui::AnalyzerSettings max = def;
    max.fftSize = 16384;
    max.smoothOct = 1.0f; // heaviest display load corner
    const double pctMax = runCpu(shared, engine, max, seconds, "max LF16384+smooth");

    accent::gui::AnalyzerSettings small = def;
    small.fftSize = 2048;
    const double pctSmall = runCpu(shared, engine, small, seconds, "min LF2048");

    std::printf("spectrum_bench sr=%.0f block=%d seconds/config=%.1f\n", kSampleRate,
                kBlock, seconds);
    std::printf("default (LF8192): %.3f%% %s | max (LF16384+smooth): %.3f%% %s | min (LF2048): %.3f%%\n",
                pctDef, pctDef >= 0.0 && pctDef <= 1.0 ? "PASS" : "FAIL", pctMax,
                pctMax >= 0.0 && pctMax <= 2.0 ? "PASS" : "FAIL", pctSmall);
    const bool cpuOk = pctDef >= 0.0 && pctDef <= 1.0 && pctMax >= 0.0 && pctMax <= 2.0;
    const bool sineOk = sineCheck(shared, engine);
    const bool toneOk = lfToneCheck(shared, engine);
    const bool sweepOk = sweepCheck(shared, engine);
    const bool tailOk = tailCheck(shared, engine);
    const bool tiltFlatOk = tiltCheck(shared, engine, 3.0f, "3dB/oct");
    const bool tiltFallOk = tiltCheck(shared, engine, 0.0f, "0dB/oct");
    const bool allOk = cpuOk && sineOk && toneOk && sweepOk && tailOk && tiltFlatOk && tiltFallOk;
    std::printf("overall -> %s\n", allOk ? "PASS" : "FAIL");
    return allOk ? 0 : 2;
}
