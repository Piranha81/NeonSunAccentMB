// SharedState.h — lock-free hand-off from the audio thread to the message
// thread. Contains only atomics and a pointer to the (plugin-owned) SPSC ring
// buffer used for the spectrum analysis. Never touched under a lock.
#pragma once

#include <atomic>

#include "../dsp/SPSCRingBuffer.h"
#include "../dsp/TransientShaper.h"

namespace accent::plugin {

struct SharedState {
    // Smoothed band modulation gains published each block by the audio thread.
    // 1.0 = neutral; >1.0 emphasis, <1.0 de-emphasis.
    std::atomic<float> attackMeter{1.0f};
    std::atomic<float> sustainMeter{1.0f};

    // Owned by the AudioProcessor; the GUI reads it for spectrum analysis.
    dsp::SPSCRingBuffer* spectrum = nullptr;
};

} // namespace accent::plugin