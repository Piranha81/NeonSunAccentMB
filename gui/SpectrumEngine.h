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
// Minimum hop durations so small blocks + high overlap cannot explode CPU.
inline constexpr double kMinHopSecLf = 0.010;
inline constexpr double kMinHopSecHf = 0.005;
// Supported sizes (indices match the spec_* APVTS choices).
inline constexpr int kLfSizes[] = { 8192, 16384 };
inline constexpr int kHfSizes[] = { 512, 1024, 2048 };

// Analysis mode (matches the spec_mode choice order).
enum class AnalyzerMode : int { Live = 0, RtAvg = 1, RtMax = 2 };

// Plain settings snapshot. The component builds this from APVTS on the
// message thread; the bench builds it directly. No APVTS dependency here.
struct AnalyzerSettings {
    int lfSize = 16384;
    int hfSize = 1024;
    int overlapPct = 75; // 0 / 50 / 75 / 87 (87 means 87.5 %)
    dsp::SpecWindow window = dsp::SpecWindow::Hann;
    float attackMs = 15.0f;   // 5..50
    float releaseMs = 300.0f; // 100..1000
    float tiltDbPerOct = 4.5f; // 0 / 1.5 / 3 / 4.5 / 6
    int rangeDb = 90;          // 60 / 90 / 120 (paint mapping + floor only)
    AnalyzerMode mode = AnalyzerMode::Live;
    float peakFallDbS = 6.0f; // RT Max fall rate, dB/s
};

// One published frame: display-bin dB values plus signal presence.
struct DisplayFrame {
    std::array<float, kDisplayBins> db{};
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
        int count = 0;
        bool useMax = false; // display bin narrower than an FFT bin
        float weight = 0.0f; // path blend weight (0 = path unused here)
    };

    struct BinEntry {
        BinMap lf;
        BinMap hf;
        float tiltDb = 0.0f;
        float centerLog2 = 0.0f;
    };

    struct Config {
        double sampleRate = 48000.0;
        AnalyzerSettings settings;
        PathConfig lf;
        PathConfig hf;
        std::vector<BinEntry> bins; // kDisplayBins entries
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

    // Ballistics state (worker only).
    std::array<float, kDisplayBins> smooth_{};
    std::array<float, kDisplayBins> peakHold_{};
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
