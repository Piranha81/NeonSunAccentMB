// SpectrumEngine.cpp — dual-resolution STFT worker + snapshot publication.
//
// Threading contract (see header):
//   audio thread : ring write + relaxed epoch bump only (existing code).
//   worker thread: ring drain, STFT, merge, ballistics, snapshot swap.
//   message thread: setSettings/setRunning/pullSnapshot.
// Config (immutable snapshot + mutex) and snapshot index (atomic) are the
// only cross-thread state; neither is ever touched by the audio thread.
#include "SpectrumEngine.h"

#include <cmath>
#include <cstring>

namespace accent::gui {

namespace {

constexpr float kFloorDb = -120.0f;
constexpr int kDrainCap = 2 * kMaxFftSize;
constexpr double kPublishIdleSec = 0.12;

int sanitiseSize(int v, const int* table, int count, int fallback) noexcept {
    for (int i = 0; i < count; ++i)
        if (table[i] == v) return v;
    return fallback;
}

} // namespace

class SpectrumEngine::Worker : public juce::Thread {
public:
    explicit Worker(SpectrumEngine& owner)
        : juce::Thread("AccentSpectrum"), owner_(owner) {}
    void run() override { owner_.runWorker(); }

private:
    SpectrumEngine& owner_;
};

float SpectrumEngine::dbToPower(float db) const noexcept {
    int idx = (int)((db + 120.0f) * 50.0f);
    if (idx < 0) idx = 0;
    if (idx > 6000) idx = 6000;
    return dbToPowLUT_[(std::size_t)idx];
}

SpectrumEngine::SpectrumEngine(plugin::SharedState& shared) : shared_(shared) {
    // Precompute the window tables once (all windows x all supported
    // sizes; Step 4H). Coherent gain is the measured mean — no magic
    // constants downstream. ~0.5 MB total, message-thread one-off.
    const int sizes[] = { 1024, 2048, 4096, 8192, 16384 };
    const dsp::SpecWindow wins[] = {
        dsp::SpecWindow::Hann, dsp::SpecWindow::BlackmanHarris,
        dsp::SpecWindow::Kaiser86, dsp::SpecWindow::FlatTop,
    };
    for (int wi = 0; wi < 4; ++wi) {
        for (int s : sizes) {
            auto table = std::make_shared<std::vector<float>>((std::size_t)s);
            double sum = 0.0;
            for (int n = 0; n < s; ++n) {
                const double c = dsp::windowCoeff(wins[wi], (std::size_t)n,
                                                  (std::size_t)s);
                (*table)[(std::size_t)n] = (float)c;
                sum += c;
            }
            windowTables_[{ wi, s }] = table;
            windowGains_[{ wi, s }] = sum / (double)s;
        }
    }

    lfRt_.staging.assign((std::size_t)(2 * kMaxFftSize), 0.0f);
    hfRt_.staging.assign((std::size_t)(2 * kMaxFftSize), 0.0f);
    lfRt_.fftData.assign((std::size_t)(2 * kMaxFftSize), 0.0f);
    hfRt_.fftData.assign((std::size_t)(2 * kMaxFftSize), 0.0f);
    lfRt_.mag.assign((std::size_t)(kMaxFftSize / 2), 0.0f);
    hfRt_.mag.assign((std::size_t)(kMaxFftSize / 2), 0.0f);
    drainTmp_.assign((std::size_t)kDrainCap, 0.0f);
    smooth_.fill(kFloorDb);
    smoothTmp_.fill(kFloorDb);
    dbToPowLUT_.assign(6001, 0.0f);
    for (int i = 0; i < 6001; ++i)
        dbToPowLUT_[(std::size_t)i] = std::pow(10.0f, (-120.0f + 0.02f * (float)i) * 0.1f);
    for (auto& f : frames_) {
        f.db.fill(kFloorDb);
        f.empty.fill(false);
    }
    lastPublish_ = std::chrono::steady_clock::now();

    worker_ = std::make_unique<Worker>(*this);
    // Default thread priority: the worker is event-driven with 5 ms sleeps
    // and measured at <= 1 % of one core, so it cannot starve audio or UI.
    worker_->startThread();
}

SpectrumEngine::~SpectrumEngine() {
    if (worker_) {
        worker_->signalThreadShouldExit();
        worker_->notify();
        worker_->stopThread(2000);
    }
}

void SpectrumEngine::setSettings(const AnalyzerSettings& s) {
    std::lock_guard<std::mutex> lock(configMutex_);
    stagedSettings_ = s;
    settingsDirty_ = true;
    if (worker_) worker_->notify(); // message thread: plain wake, no RT involvement
}

void SpectrumEngine::setRunning(bool running) {
    const bool was = running_.exchange(running);
    if (running && !was && worker_) worker_->notify();
}

bool SpectrumEngine::pullSnapshot(DisplayFrame& out) {
    const int idx = front_.load(std::memory_order_acquire);
    if (idx == lastDelivered_) return false;
    lastDelivered_ = idx;
    out = frames_[(std::size_t)idx];
    return true;
}

std::uint64_t SpectrumEngine::takeCpuNanos() noexcept {
#ifdef ACC_SPECTRUM_PERF
    return cpuNanos_.exchange(0, std::memory_order_relaxed);
#else
    return 0;
#endif
}

#ifdef ACC_SPECTRUM_PERF
SpectrumEngine::PerfBreakdown SpectrumEngine::takePerfBreakdown() {
    PerfBreakdown b;
    b.wakes = statWakes_.exchange(0, std::memory_order_relaxed);
    b.fftsLf = statFftsLf_.exchange(0, std::memory_order_relaxed);
    b.fftsHf = statFftsHf_.exchange(0, std::memory_order_relaxed);
    b.merges = statMerges_.exchange(0, std::memory_order_relaxed);
    b.drainNs = statDrainNs_.exchange(0, std::memory_order_relaxed);
    b.fftNs = statFftNs_.exchange(0, std::memory_order_relaxed);
    b.mergeNs = statMergeNs_.exchange(0, std::memory_order_relaxed);
    return b;
}
#endif

std::shared_ptr<const SpectrumEngine::Config>
SpectrumEngine::buildConfig(const AnalyzerSettings& s, double sampleRate) {
    auto cfg = std::make_shared<Config>();
    cfg->sampleRate = sampleRate > 0.0 ? sampleRate : 48000.0;
    cfg->settings = s;

    const int lfN = sanitiseSize(s.fftSize, kLfSizes, 5, 4096);
    // Window follows the setting on both paths (Step 4H; was hard Hann).
    int wIdx = s.windowIdx;
    if (wIdx < 0) wIdx = 0;
    if (wIdx > 3) wIdx = 3;
    // Overlap follows the setting on both paths (Step 4H; was fixed 75 %).
    const float ov = dsp::sanitiseOverlapFrac(s.overlapFrac);

    auto buildPath = [&](PathConfig& pc, int n, double minHopSec) {
        pc.n = n;
        int hop = dsp::hopSamples(n, ov);
        const int minHop = (int)std::ceil(cfg->sampleRate * minHopSec);
        if (hop < minHop) hop = minHop; // hard CPU guard
        pc.hop = hop;
        pc.window = windowTables_[{ wIdx, n }];
        pc.coherentGain = windowGains_[{ wIdx, n }];
        int order = 0;
        for (int t = n; t > 1; t >>= 1) ++order;
        pc.fft = std::make_unique<juce::dsp::FFT>(order);
    };
    buildPath(cfg->lf, lfN, kMinHopSecLf);
    buildPath(cfg->hf, kHfSize, kMinHopSecHf);
    // Power-density normalization: one FFT bin of continuum collects
    // density * ENBW * binHz, so per-bin powers differ by the bin-width
    // ratio between paths (8x here = 9 dB). Dividing by binHz puts both
    // paths in dBFS/Hz; the blend is then seamless for broadband content
    // at any crossover position, and continuum levels never jump when the
    // FFT size or sample rate changes. (Sub-bin tones read low by
    // 10*log10(binHz) — inherent to any consistent multi-resolution scale.)
    cfg->lfInvBinHz = (double)cfg->lf.n / cfg->sampleRate;
    cfg->hfInvBinHz = (double)cfg->hf.n / cfg->sampleRate;

    // Fractional-octave smoothing radius in display bins (log-uniform pitch).
    const double logPitchOct = std::log2(1000.0) / (double)kDisplayBins;
    cfg->smoothRadius = (s.smoothOct > 0.0f)
        ? (int)std::lround((double)(s.smoothOct * 0.5f) / logPitchOct)
        : 0;

    // 512 log bins, 20 Hz..20 kHz. Per bin: contributing FFT ranges per path
    // — power-mean over ALL FFT bins whose center falls in [fLo, fHi), or
    // log-parabolic dB interpolation at the bin center when the display bin
    // is narrower than one FFT bin — plus the raised-cosine crossover weight.
    // Tilt is precomputed here and applied exactly once, after the merge.
    cfg->bins.resize((std::size_t)kDisplayBins);
    const double logRatio = std::log(20000.0 / 20.0);
    const float crossLog2 = std::log2(kCrossoverHz);
    const float tilt = s.tiltDbPerOct;
    const double nyquist = cfg->sampleRate * 0.5;
    for (int b = 0; b < kDisplayBins; ++b) {
        BinEntry e;
        const double fLo = 20.0 * std::exp(logRatio * (double)b / (double)kDisplayBins);
        const double fHi = 20.0 * std::exp(logRatio * (double)(b + 1) / (double)kDisplayBins);
        const double fc = std::sqrt(fLo * fHi);
        const float log2fc = std::log2((float)fc);
        e.centerLog2 = log2fc;
        e.tiltDb = dsp::tiltDb((float)fc, tilt);
        const float wHf = dsp::crossoverWeightHf(log2fc, crossLog2, 1.0f);
        const float wLf = 1.0f - wHf;

        auto mapPath = [&](BinMap& m, const PathConfig& pc, float w) {
            m.weight = w;
            m.count = 0;
            m.interp = false;
            if (w <= 0.0f) return;
            const double binHz = cfg->sampleRate / (double)pc.n;
            const int topBin = juce::jmin(
                pc.n / 2 - 1, (int)std::floor((nyquist - 1e-3) / binHz));
            int lo = (int)std::ceil(fLo / binHz);
            int hi = (int)std::floor((fHi - 1e-4) / binHz);
            if (lo < 1) lo = 1;
            if (hi > topBin) hi = topBin;
            if (hi >= lo) {
                m.lo = lo; // wide bin: power-mean over all covered FFT bins
                m.count = hi - lo + 1;
                return;
            }
            if (fLo >= nyquist || topBin < 1) return; // zero contributing bins
            // Narrow bin: interpolate the dB magnitude at the bin center.
            const double kPos = fc / binHz;
            int k0 = (int)std::lround(kPos);
            if (k0 < 0) k0 = 0;
            if (k0 > topBin) k0 = topBin;
            m.interp = true;
            m.interpC = k0;
            m.interpFrac = (float)(kPos - (double)k0);
        };
        mapPath(e.lf, cfg->lf, wLf);
        mapPath(e.hf, cfg->hf, wHf);
        const bool lfOk = e.lf.count > 0 || e.lf.interp;
        const bool hfOk = e.hf.count > 0 || e.hf.interp;
        e.empty = !(lfOk || hfOk);
        cfg->bins[(std::size_t)b] = e;
    }
    return cfg;
}

void SpectrumEngine::checkConfig() {
    bool rebuild = false;
    AnalyzerSettings s;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        if (settingsDirty_) {
            s = stagedSettings_;
            settingsDirty_ = false;
            rebuild = true;
        }
    }
    const double sr = shared_.sampleRateHz.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        if (!rebuild) {
            s = stagedSettings_;
            rebuild = (active_ == nullptr)
                   || (sr > 0.0 && std::abs(sr - active_->sampleRate) > 1.0);
        }
    }
    if (rebuild) {
        auto cfg = buildConfig(s, sr > 0.0 ? sr : 48000.0);
        {
            std::lock_guard<std::mutex> lock(configMutex_);
            active_ = cfg;
        }
        configBuilds_.fetch_add(1, std::memory_order_relaxed);
        lfRt_.staged = 0;
        hfRt_.staged = 0;
        lfRt_.fresh = false;
        hfRt_.fresh = false;
        smooth_.fill(kFloorDb);
        smoothTmp_.fill(kFloorDb);
        silenceCounter_ = 0;
        lastHasSignal_ = false;
    }
}

void SpectrumEngine::drainRing() {
    dsp::SPSCRingBuffer* ring = shared_.spectrum;
    if (ring == nullptr) return;
    std::size_t avail = ring->available();
    std::size_t total = 0;
    while (avail > 0 && total < drainTmp_.size()) {
        const std::size_t want = std::min(avail, drainTmp_.size() - total);
        const std::size_t n = ring->read(drainTmp_.data() + total, want);
        if (n == 0) break;
        total += n;
        avail -= n;
    }
    if (total == 0) return;
    for (PathRuntime* rt : { &lfRt_, &hfRt_ }) {
        const std::size_t cap = rt->staging.size();
        if ((std::size_t)rt->staged + total > cap) {
            const std::size_t drop = (std::size_t)rt->staged + total - cap;
            std::memmove(rt->staging.data(), rt->staging.data() + drop,
                         ((std::size_t)rt->staged - drop) * sizeof(float));
            rt->staged -= (int)drop;
        }
        std::memcpy(rt->staging.data() + rt->staged, drainTmp_.data(), total * sizeof(float));
        rt->staged += (int)total;
    }
}

bool SpectrumEngine::processPath(const PathConfig& cfg, PathRuntime& rt) {
    if (cfg.n <= 0 || cfg.fft == nullptr || cfg.window == nullptr) return false;
    // Latest-wins, never queue: if more than one hop is pending (burst or
    // tiny hop), skip straight to the newest full window and drop the stale
    // hops without FFTing them. Steady state therefore costs ~1 FFT per hop.
    if (rt.staged >= cfg.n + cfg.hop) {
        const int drop = rt.staged - cfg.n;
        std::memmove(rt.staging.data(), rt.staging.data() + drop,
                     (std::size_t)cfg.n * sizeof(float));
        rt.staged = cfg.n;
    }
    if (rt.staged < cfg.n) return false;
    const auto& win = *cfg.window;
    const float norm = 2.0f / ((float)cfg.n * (float)cfg.coherentGain);
    float* dst = rt.fftData.data();
    for (int i = 0; i < cfg.n; ++i)
        dst[i] = rt.staging[(std::size_t)i] * win[(std::size_t)i];
    // Non-negative frequencies only: identical magnitudes in [0, N/2) for
    // roughly half the butterfly work (display needs nothing else).
    cfg.fft->performFrequencyOnlyForwardTransform(dst, true);
    const int half = cfg.n / 2;
    for (int i = 0; i < half; ++i)
        rt.mag[(std::size_t)i] = dst[i] * norm;
    const int remain = rt.staged - cfg.hop;
    std::memmove(rt.staging.data(), rt.staging.data() + cfg.hop,
                 (std::size_t)remain * sizeof(float));
    rt.staged = remain;
    rt.fresh = true;
    return true;
}

void SpectrumEngine::mergePublish(double dtSec) {
    std::shared_ptr<const Config> cfg;
    {
        std::lock_guard<std::mutex> lock(configMutex_);
        cfg = active_;
    }
    if (cfg == nullptr || cfg->bins.size() != (std::size_t)kDisplayBins) return;

    const AnalyzerSettings& s = cfg->settings;
    const float release = juce::jlimit(10.0f, 3000.0f, s.speedMs);
    // Step 4H: fast display attack ~= speed / 20 (was a fixed 10 ms).
    const float aAtt = dsp::ballisticAlpha((float)dtSec,
                                           dsp::ballisticAttackMs(release));
    const float aRel = dsp::ballisticAlpha((float)dtSec, release);

    // Pass 1: per-path power-DENSITY estimates in dBFS/Hz (mean over covered
    // FFT bins, or interpolated at the center for narrow bins), power-domain
    // crossover blend, single dB conversion with tilt applied exactly once,
    // then asymmetric ballistics into scratch.
    for (int b = 0; b < kDisplayBins; ++b) {
        const BinEntry& e = cfg->bins[(std::size_t)b];
        double density = 0.0;
        auto agg = [&](const BinMap& m, const std::vector<float>& mag,
                       double invBinHz) -> double {
            if (m.weight <= 0.0f) return 0.0;
            if (m.interp) {
                const float db = dsp::interpBinDb(mag.data(), mag.size(),
                                                  (std::size_t)m.interpC,
                                                  (double)m.interpFrac);
                return (double)m.weight * invBinHz * (double)dbToPower(db);
            }
            if (m.count <= 0) return 0.0;
            double acc = 0.0;
            for (int i = 0; i < m.count; ++i) {
                const float v = mag[(std::size_t)(m.lo + i)];
                acc += (double)v * (double)v;
            }
            return (double)m.weight * (acc / (double)m.count) * invBinHz;
        };
        density += agg(e.lf, lfRt_.mag, cfg->lfInvBinHz);
        density += agg(e.hf, hfRt_.mag, cfg->hfInvBinHz);
        // Single log conversion per display bin per frame; tilt rotates the
        // display around the 1 kHz pivot, applied once after the merge.
        float db = 10.0f * (float)std::log10(density + 1e-24) + e.tiltDb;
        if (db < kFloorDb) db = kFloorDb;
        if (db > 0.0f) db = 0.0f;

        float& sm = smooth_[(std::size_t)b];
        const float a = (db > sm) ? aAtt : aRel;
        sm += (db - sm) * a;
        smoothTmp_[(std::size_t)b] = sm;
    }

    // Pass 2: fractional-octave smoothing of the final dB bins (moving
    // power-average over a log window; off = plain copy). Peak tracks the
    // displayed (post-smoothing) values.
    DisplayFrame& back = frames_[(std::size_t)(1 - front_.load(std::memory_order_relaxed))];
    const int radius = cfg->smoothRadius;
    float peak = kFloorDb;
    for (int b = 0; b < kDisplayBins; ++b) {
        float out = smoothTmp_[(std::size_t)b];
        if (radius > 0) {
            const int slo = juce::jmax(0, b - radius);
            const int shi = juce::jmin(kDisplayBins - 1, b + radius);
            double acc = 0.0;
            int n = 0;
            for (int i = slo; i <= shi; ++i) {
                if (cfg->bins[(std::size_t)i].empty) continue;
                acc += dbToPower(smoothTmp_[(std::size_t)i]);
                ++n;
            }
            out = (n > 0) ? (float)(10.0 * std::log10(acc / (double)n)) : kFloorDb;
            if (out < kFloorDb) out = kFloorDb;
            if (out > 0.0f) out = 0.0f;
        }
        if (cfg->bins[(std::size_t)b].empty) out = kFloorDb;
        if (out > peak) peak = out;
        back.db[(std::size_t)b] = out;
        back.empty[(std::size_t)b] = cfg->bins[(std::size_t)b].empty;
    }

    // Silence auto-hide (kept from the previous analyzer): the curve keeps
    // decaying through ballistics while the flag holds ~0.5 s.
    if (peak > kSilenceThresholdDb) {
        silenceCounter_ = 0;
        lastHasSignal_ = true;
    } else if (++silenceCounter_ > kSilenceFramesToHide) {
        lastHasSignal_ = false;
    }
    back.peakDb = peak;
    back.hasSignal = lastHasSignal_;
    front_.exchange(1 - front_.load(std::memory_order_relaxed), std::memory_order_release);
}

void SpectrumEngine::runWorker() {
    while (!worker_->threadShouldExit()) {
        if (!running_.load(std::memory_order_acquire)) {
            worker_->wait(-1); // indefinite sleep: zero cost while hidden
            continue;
        }
#ifdef ACC_SPECTRUM_PERF
        const auto t0 = std::chrono::steady_clock::now();
#endif
        checkConfig();
        const std::uint64_t epoch = shared_.spectrumEpoch.load(std::memory_order_acquire);
        const bool advanced = (epoch != lastEpoch_);
        lastEpoch_ = epoch;
        const auto now = std::chrono::steady_clock::now();
        const double sincePublish =
            std::chrono::duration<double>(now - lastPublish_).count();

        if (advanced || sincePublish > 0.010) drainRing();
#ifdef ACC_SPECTRUM_PERF
        const auto tDrain = std::chrono::steady_clock::now();
#endif

        // Grab the immutable snapshot; shared_ptr keeps it alive all wake.
        // processPath only reads it (FFT entry point is const) and touches
        // worker-private runtime buffers, so no lock is held during DSP.
        std::shared_ptr<const Config> cfg;
        {
            std::lock_guard<std::mutex> lock(configMutex_);
            cfg = active_;
        }
        bool didFft = false;
#ifdef ACC_SPECTRUM_PERF
        bool didLf = false, didHf = false;
#endif
        if (cfg != nullptr) {
            const bool lf = processPath(cfg->lf, lfRt_);
            const bool hf = processPath(cfg->hf, hfRt_);
            didFft = lf || hf;
#ifdef ACC_SPECTRUM_PERF
            didLf = lf;
            didHf = hf;
#endif
        }
#ifdef ACC_SPECTRUM_PERF
        const auto tFft = std::chrono::steady_clock::now();
#endif

        const double dt = std::chrono::duration<double>(now - lastPublish_).count();
        // Display-rate throttle: merge+ballistics publish at most ~30 Hz even
        // though hops (and FFTs) run faster. Ballistics dt is the true publish
        // interval. Fully settled silence publishes nothing at all.
        const bool settled =
            !didFft && silenceCounter_ > kSilenceFramesToHide + 30;
        if (!settled && ((didFft && dt >= 1.0 / 30.0) || dt > kPublishIdleSec)) {
            mergePublish(std::min(std::max(dt, 0.005), 0.25));
            lastPublish_ = std::chrono::steady_clock::now();
#ifdef ACC_SPECTRUM_PERF
            statMerges_.fetch_add(1, std::memory_order_relaxed);
#endif
        }
#ifdef ACC_SPECTRUM_PERF
        const auto tEnd = std::chrono::steady_clock::now();
        const auto ns = [](auto a, auto b) {
            return (std::uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(b - a)
                .count();
        };
        cpuNanos_.fetch_add(ns(t0, tEnd), std::memory_order_relaxed);
        statDrainNs_.fetch_add(ns(t0, tDrain), std::memory_order_relaxed);
        statFftNs_.fetch_add(ns(tDrain, tFft), std::memory_order_relaxed);
        statMergeNs_.fetch_add(ns(tFft, tEnd), std::memory_order_relaxed);
        statWakes_.fetch_add(1, std::memory_order_relaxed);
        if (didLf) statFftsLf_.fetch_add(1, std::memory_order_relaxed);
        if (didHf) statFftsHf_.fetch_add(1, std::memory_order_relaxed);
#endif
        worker_->wait(5);
    }
}

} // namespace accent::gui
