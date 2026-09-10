// SharedState.h — lock-free hand-off from the audio thread to the message
// thread. Contains only atomics and a pointer to the (plugin-owned) SPSC ring
// buffer used for the spectrum analysis. Never touched under a lock.
#pragma once

#include <atomic>
#include <cstdint>

#include "../dsp/SPSCRingBuffer.h"
#include "../dsp/TransientShaper.h"

namespace accent::plugin {

struct SharedState {
    // Legacy smoothed band modulation gains (user-parameter-derived).
    // 1.0 = neutral; >1.0 emphasis, <1.0 de-emphasis. Kept for compatibility;
    // box geometry and legacy callers use the APVTS parameter, not these.
    std::atomic<float> attackMeter{1.0f};
    std::atomic<float> sustainMeter{1.0f};

    // Actual real-time DSP processing amount, in dB, per section (audio thread
    // writes with release, UI reads with acquire; never touch UI objects here).
    // 0.0f = no input, bypassed/disabled/neutral, section inactive, or neutral gain.
    // For the future meter glow only; box geometry uses the user parameter only.
    std::atomic<float> attackProcDb{0.0f};
    std::atomic<float> sustainProcDb{0.0f};

    // Owned by the AudioProcessor; the GUI reads it for spectrum analysis.
    dsp::SPSCRingBuffer* spectrum = nullptr;

    // Current sample rate for analyzer bin mapping (audio thread writes on
    // prepare, worker thread reads; acquire/release, never locked).
    std::atomic<double> sampleRateHz{ 48000.0 };

    // Lock-free "block ready" signal for the analyzer worker: bumped once per
    // processBlock (relaxed increment alongside the ring write). The worker
    // uses it to wake promptly; it never blocks or waits on the RT thread.
    std::atomic<std::uint64_t> spectrumEpoch{ 0 };
};

} // namespace accent::plugin