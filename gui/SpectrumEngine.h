// SpectrumEngine.h — dual-resolution display spectrum engine (message/worker
// threads only; never the audio thread).
//
// Two independent STFT paths (LF long window, HF short window) fed by the
// pre-DSP mono ring in SharedState, merged into ~512 log display bins,
// smoothed with asymmetric ballistics, and published through preallocated
// double buffers. The audio thread only writes the ring (+ a relaxed epoch
// counter); all FFTs, tables, and allocations below happen off it.
//
// Dependencies are juce_core (Thread/atomics) + juce_dsp (FFT) only, so the
// headless bench tool can link this without any GUI modules.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>

#include "../dsp/SpectrumMath.h"
#include "../plugin/SharedState.h"

namespace accent::gui {

// Display bins, log-spaced from kMinFreqHz to kMaxFreqHz.
inline constexpr int kDisplayBins = 512;
inline constexpr float kMinFreqHz = 20.0f;
inline constexpr float kMaxFreqHz = 20000.0f;
// Raised-cosine crossover band (one octave wide) centered here: LF below,
// HF above. Named constant per spec.
inline constexpr float kCrossoverHz = 400.0f;
// Silence floor/hide threshold (kept from the previous analyzer).
inline constexpr float kSilenceThresholdDb = -80.0f;
inline constexpr int kSilenceFramesToHide = 15;
// Preallocated maxima: biggest supported FFT on either path.
inline constexpr int kMaxFftSize = 16384;
// Minimum hop durations so small blocks cannot explode CPU (fixed 75 %
// overlap on both paths keeps the natural hops well above these).
inline constexpr double kMinHopSecLf = 0.010;
inline constexpr double kMinHopSecHf = 0.005;
// Supported LF sizes (indices match the spec_fft_size APVTS choice).
// Step 4H: 1024 joins the set (index 0); default moves 8192 -> 4096.
inline constexpr int kLfSizes[] = { 1024, 2048, 4096, 8192, 16384 };
// HF path size (fixed; follows the selected window like the LF path).
inline constexpr int kHfSize = 1024;
// Supported overlap fractions (indices match the spec_overlap APVTS
// choice). Hop per path = size * (1 - overlap); the min-hop guards below
// still floor tiny hops so small sizes cannot explode CPU.
inline constexpr float kOverlapFracs[] = { 0.0f, 0.5f, 0.75f, 0.875f };

// Plain settings snapshot. The component builds this from APVTS on the
// message thread; the bench builds it directly. No APVTS dependency here.
struct AnalyzerSettings {
    int fftSize = 4096;         // LF path: 1024 / 2048 / 4096 / 8192 / 16384
    int windowIdx = 0;          // dsp::SpecWindow order: Hann default
    float overlapFrac = 0.75f;  // STFT overlap: 0 / 0.5 / 0.75 / 0.875
    float speedMs = 300.0f;     // release/averaging time: 50..3000
    float smoothOct = 0.0f;     // fractional-octave smoothing: 0 = off
    float tiltDbPerOct = 4.5f;  // 0 / 3 / 4.5 / 6
    // Note: the Top/Bottom display window lives in the component only
    // (APVTS -> SpectrumAnalyzer); the engine always works unclipped.
};

// One published frame: display-bin dB values, per-bin empty mask (no FFT
// bin contributes — e.g. above Nyquist — so the view must skip them), plus
// signal presence.
struct DisplayFrame {
    std::array<float, kDisplayBins> db{};
    std::array<bool, kDisplayBins> empty{};
    float peakDb = -120.0f;
    bool hasSignal = false;
};

class SpectrumEngine {
public:
    explicit SpectrumEngine(plugin::SharedState& shared);
    ~SpectrumEngine();

    SpectrumEngine(const SpectrumEngine&) = delete;
    SpectrumEngine& operator=(const SpectrumEngine&) = delete;

    // Message thread: swap in new user settings (takes effect at the next
    // worker wake; FFT objects are recreated on the worker thread).
    void setSettings(const AnalyzerSettings& s);

    // Message thread: visibility gating. Stopped = worker sleeps
    // indefinitely and publishes nothing (zero analysis cost).
    void setRunning(bool running);

    // Message thread (30 Hz timer): copy the latest frame if newer than the
    // last pull. Returns true when fresh data was copied.
    bool pullSnapshot(DisplayFrame& out);

    // Production mono tap behind a small function so a post-DSP tap can be
    // added later. processBlock keeps its own inline mix (untouched RT path);
    // the bench uses this for feed parity.
    [[nodiscard]] static float tapMono(float left, float right) noexcept {
        return (left + right) * 0.5f;
    }

    // Accumulated worker CPU nanoseconds since the last call (perf builds
    // only; returns 0 otherwise). Lock-free integer exchange.
    std::uint64_t takeCpuNanos() noexcept;

    // Step 4H test/diagnostics surface: number of worker config builds
    // (FFT/window/map recreation) since construction. A quiesced settings
    // change builds exactly once; rapid bursts coalesce (fewer). Additive
    // atomic counter — no behaviour change.
    [[nodiscard]] std::uint64_t configBuilds() const noexcept {
        return configBuilds_.load(std::memory_order_relaxed);
    }

#ifdef ACC_SPECTRUM_PERF
    struct PerfBreakdown {
        std::uint64_t wakes = 0;
        std::uint64_t fftsLf = 0;
        std::uint64_t fftsHf = 0;
        std::uint64_t merges = 0;
        std::uint64_t drainNs = 0;
        std::uint64_t fftNs = 0;
        std::uint64_t mergeNs = 0;
    };
    // Copy-and-reset the breakdown counters (perf builds only).
    PerfBreakdown takePerfBreakdown();
#endif

private:
    struct PathConfig {
        int n = 0;
        int hop = 0;
        std::shared_ptr<std::vector<float>> window; // precomputed table
        double coherentGain = 0.5;
        std::unique_ptr<juce::dsp::FFT> fft; // recreated on reconfig
    };

    struct BinMap {
        int lo = 0;
        int count = 0; // FFT bins in [fLo, fHi): power-mean mode
        // Display bin narrower than one FFT bin: log-parabolic dB
        // interpolation at the bin center instead of nearest-bin sampling.
        bool interp = false;
        int interpC = 0;      // center FFT bin
        float interpFrac = 0.0f; // fractional offset in bins, [-0.5, 0.5]
        float weight = 0.0f;  // path blend weight (0 = path unused here)
    };

    struct BinEntry {
        BinMap lf;
        BinMap hf;
        float tiltDb = 0.0f;
        float centerLog2 = 0.0f;
        bool empty = false; // no contributing FFT bin on any used path
    };

    struct Config {
        double sampleRate = 48000.0;
        AnalyzerSettings settings;
        PathConfig lf;
        PathConfig hf;
        std::vector<BinEntry> bins; // kDisplayBins entries
        int smoothRadius = 0; // display bins (±) for fractional-octave smoothing
        double lfInvBinHz = 0.0; // 1 / LF bin width: power-density normalization
        double hfInvBinHz = 0.0; // 1 / HF bin width (paths share one unit)
    };

    struct PathRuntime {
        std::vector<float> staging; // cap 2 * kMaxFftSize, reused forever
        int staged = 0;
        std::vector<float> fftData; // 2 * kMaxFftSize
        std::vector<float> mag;     // kMaxFftSize / 2 linear magnitudes
        bool fresh = false;
    };

    class Worker;

    std::shared_ptr<const Config> buildConfig(const AnalyzerSettings& s, double sampleRate);
    // dB -> power via the precomputed table (worker only).
    [[nodiscard]] float dbToPower(float db) const noexcept;
    void checkConfig(); // worker: adopt pending settings / sample-rate change
    void drainRing();   // worker: move ring samples into path staging
    bool processPath(const PathConfig& cfg, PathRuntime& rt); // worker: hops → FFTs
    void mergePublish(double dtSec); // worker: merge maps + ballistics + swap
    void runWorker();   // worker thread body

    plugin::SharedState& shared_;

    // Precomputed window tables (all windows × all sizes), built once in the
    // ctor. Key: (windowIndex, size).
    std::map<std::pair<int, int>, std::shared_ptr<std::vector<float>>> windowTables_;
    std::map<std::pair<int, int>, double> windowGains_;

    // Immutable config publication (message + worker threads only, never RT).
    std::mutex configMutex_;
    std::shared_ptr<const Config> active_;
    std::shared_ptr<const Config> pending_;
    AnalyzerSettings stagedSettings_;
    bool settingsDirty_ = true;

    PathRuntime lfRt_;
    PathRuntime hfRt_;
    std::vector<float> drainTmp_; // ring drain scratch, preallocated

    // Ballistics + smoothing scratch (worker only, preallocated).
    std::array<float, kDisplayBins> smooth_{};
    std::array<float, kDisplayBins> smoothTmp_{};
    // dB -> power lookup (0.02 dB steps over [-120, 0], ~24 KB): the
    // fractional-octave smoother needs one power conversion per bin in its
    // window per merge; a table keeps the max corner inside budget.
    std::vector<float> dbToPowLUT_;
    int silenceCounter_ = 0;
    bool lastHasSignal_ = false;

    // Snapshot double buffer (preallocated) + atomic front index. The reader
    // loads the index once per frame; individual float loads are single
    // aligned reads, so a mid-copy swap can at worst mix one old/new frame
    // transiently — invisible and never torn within a float.
    std::array<DisplayFrame, 2> frames_;
    std::atomic<int> front_{ 0 };
    int lastDelivered_ = -1; // message thread only

    std::chrono::steady_clock::time_point lastPublish_;

    std::atomic<bool> running_{ false };
    std::uint64_t lastEpoch_ = 0; // worker only
    std::atomic<std::uint64_t> configBuilds_{ 0 }; // worker ++, anyone reads

#ifdef ACC_SPECTRUM_PERF
    std::atomic<std::uint64_t> cpuNanos_{ 0 };
    std::atomic<std::uint64_t> statWakes_{ 0 };
    std::atomic<std::uint64_t> statFftsLf_{ 0 };
    std::atomic<std::uint64_t> statFftsHf_{ 0 };
    std::atomic<std::uint64_t> statMerges_{ 0 };
    std::atomic<std::uint64_t> statDrainNs_{ 0 };
    std::atomic<std::uint64_t> statFftNs_{ 0 };
    std::atomic<std::uint64_t> statMergeNs_{ 0 };
#endif

    std::unique_ptr<Worker> worker_;
};

} // namespace accent::gui
