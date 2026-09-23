// ProcLatencyTests.cpp — processor-level lookahead latency/persistence tests.
//
// Instantiates the real accent::AudioProcessor headless (no editor created)
// and drives prepare/processBlock directly on the test thread. Covers what
// the DSP/APVTS tests cannot: fresh-instance latency reporting, message-loop
// toggle updates, and end-to-end state save/load -> reported latency.
// Runs in accent_proc_tests (isolated JUCE-linked target).
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <cmath>
#include <cstdio>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_events/juce_events.h>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "../plugin/AudioParameters.h"
#include "../plugin/PluginProcessor.h"

namespace {

// Message queue is created on demand (function-local static: fully
// constructed before first use, unlike a TU-global, which segfaulted).
struct JuceInit {
    JuceInit() { init = std::make_unique<juce::ScopedJuceInitialiser_GUI>(); }
    std::unique_ptr<juce::ScopedJuceInitialiser_GUI> init;
};
JuceInit& juceInit() {
    static JuceInit instance;
    return instance;
}

// Pumps the main-thread message queue directly, bounded and repeatable.
// Why not a worker loop: JUCE posts to a main-thread-owned hidden window,
// so a worker GetMessage loop never sees the messages (and its join hangs).
// Why not stopDispatchLoop: it permanently fails all future posts
// process-wide (both verified against the JUCE 8.0.13 sources).
void pumpUntilApplied(accent::AudioProcessor& proc, int wantLatency, int timeoutMs) {
#if JUCE_WINDOWS
    const auto deadline = juce::Time::currentTimeMillis() + timeoutMs;
    while (proc.getLatencySamples() != wantLatency
           && juce::Time::currentTimeMillis() < deadline) {
        MSG msg;
        while (::PeekMessage(&msg, NULL, 0, 0, PM_REMOVE) != 0) {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
        }
        juce::Thread::sleep(1);
    }
#else
    // No verifiable headless pump on this platform (see report); the DSP +
    // layout halves are still covered by the other suites.
    juce::Thread::sleep(timeoutMs);
#endif
}

void setLookahead(accent::AudioProcessor& proc, bool on) {
    auto* q = dynamic_cast<juce::AudioParameterBool*>(
        proc.apvts.getParameter(accent::params::ids::lookaheadEnabled));
    REQUIRE(q != nullptr);
    // Driven through the APVTS ValueTree — the same path state load and
    // host automation funnel into (also what the persistence test uses).
    proc.apvts.getParameterAsValue(accent::params::ids::lookaheadEnabled)
        .setValue(on ? 1.0f : 0.0f);
    REQUIRE(q->get() == on);
}

void processSilence(accent::AudioProcessor& proc, int samples = 512) {
    juce::AudioBuffer<float> buf(2, samples);
    buf.clear();
    juce::MidiBuffer midi;
    proc.processBlock(buf, midi);
}

void saveTo(accent::AudioProcessor& src, accent::AudioProcessor& dst) {
    juce::MemoryBlock mb;
    src.getStateInformation(mb);
    dst.setStateInformation(mb.getData(), (int)mb.getSize());
}

int expectedLatency(double sampleRate, bool on) {
    return on ? (int)std::lround(0.002 * sampleRate) : 0;
}

} // namespace

TEST_CASE("fresh processor reports lookahead latency", "[proc][latency]") {
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        accent::AudioProcessor proc; // no state loaded: default ON
        proc.prepareToPlay(sr, 512);
        REQUIRE(proc.getLatencySamples() == expectedLatency(sr, true));
        proc.releaseResources();
    }
    REQUIRE(expectedLatency(44100.0, true) == 88);
    REQUIRE(expectedLatency(48000.0, true) == 96);
    REQUIRE(expectedLatency(96000.0, true) == 192);
}

TEST_CASE("latency follows toggle through the message thread", "[proc][latency]") {
    (void)juceInit(); // ensure the message queue exists before posting
    accent::AudioProcessor proc;
    proc.prepareToPlay(48000.0, 512);
    REQUIRE(proc.getLatencySamples() == 96);

    setLookahead(proc, false);
    processSilence(proc); // audio thread only *requests* the update...
    REQUIRE(proc.getLatencySamples() == 96); // ...nothing dispatched yet
    pumpUntilApplied(proc, 0, 1000); // ...message thread applies it
    REQUIRE(proc.getLatencySamples() == 0);

    setLookahead(proc, true);
    processSilence(proc);
    pumpUntilApplied(proc, 96, 1000);
    REQUIRE(proc.getLatencySamples() == 96);
    proc.releaseResources();
}

TEST_CASE("latency follows persisted state", "[proc][latency]") {
    accent::AudioProcessor src;
    setLookahead(src, false);
    accent::AudioProcessor dstOff;
    saveTo(src, dstOff);
    dstOff.prepareToPlay(48000.0, 512);
    REQUIRE(dstOff.getLatencySamples() == 0); // OFF survives reload

    setLookahead(src, true);
    accent::AudioProcessor dstOn;
    saveTo(src, dstOn);
    dstOn.prepareToPlay(48000.0, 512);
    REQUIRE(dstOn.getLatencySamples() == 96); // ON survives reload

    src.releaseResources();
    dstOff.releaseResources();
    dstOn.releaseResources();
}

// ---------------------------------------------------------------------------
// Step 3D extensions: full-rate coverage + processed-path impulse alignment.
// Existing cases above are untouched; these only add the matrix the 3D spec
// requires (all rates x both modes, persistence at all rates, toggle at all
// rates, and end-to-end delay proof through processBlock).
// ---------------------------------------------------------------------------

TEST_CASE("3d: fresh OFF reports zero at all rates", "[proc][latency3d]") {
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        accent::AudioProcessor proc;
        setLookahead(proc, false); // existing developer/test hook, before prepare
        proc.prepareToPlay(sr, 512);
        REQUIRE(proc.getLatencySamples() == 0);
        REQUIRE(proc.getLatencySamples() == expectedLatency(sr, false));
        proc.releaseResources();
    }
}

TEST_CASE("3d: persisted state at all rates", "[proc][latency3d]") {
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        accent::AudioProcessor src;
        setLookahead(src, false);
        accent::AudioProcessor dstOff;
        saveTo(src, dstOff);
        dstOff.prepareToPlay(sr, 512);
        REQUIRE(dstOff.getLatencySamples() == 0);
        REQUIRE(dstOff.getLatencySamples() == expectedLatency(sr, false));

        setLookahead(src, true);
        accent::AudioProcessor dstOn;
        saveTo(src, dstOn);
        dstOn.prepareToPlay(sr, 512);
        REQUIRE(dstOn.getLatencySamples() == expectedLatency(sr, true));

        src.releaseResources();
        dstOff.releaseResources();
        dstOn.releaseResources();
    }
    // No state load => default ON (fresh instance, all rates).
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        accent::AudioProcessor proc;
        proc.prepareToPlay(sr, 512);
        REQUIRE(proc.getLatencySamples() == expectedLatency(sr, true));
        proc.releaseResources();
    }
}

TEST_CASE("3d: toggle ON->OFF->ON at all rates", "[proc][latency3d]") {
    (void)juceInit();
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        const int d = expectedLatency(sr, true);
        accent::AudioProcessor proc;
        proc.prepareToPlay(sr, 512);
        REQUIRE(proc.getLatencySamples() == d);

        setLookahead(proc, false);
        processSilence(proc);
        REQUIRE(proc.getLatencySamples() == d); // nothing dispatched yet
        pumpUntilApplied(proc, 0, 1000);
        REQUIRE(proc.getLatencySamples() == 0);

        setLookahead(proc, true);
        processSilence(proc);
        pumpUntilApplied(proc, d, 1000);
        REQUIRE(proc.getLatencySamples() == d);
        proc.releaseResources();
    }
}

TEST_CASE("3d: impulse alignment through processBlock when ON", "[proc][latency3d]") {
    // Neutral 0/0 output must equal the input delayed by exactly D samples
    // (black-box proof the delay line is in the path and latency is honest).
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        const int d = expectedLatency(sr, true);
        accent::AudioProcessor proc; // default ON, neutral 0/0
        proc.prepareToPlay(sr, 512);
        REQUIRE(proc.getLatencySamples() == d);

        const int n = 4096;
        juce::AudioBuffer<float> buf(2, n);
        buf.clear();
        buf.setSample(0, 100, 1.0f);
        buf.setSample(1, 100, 1.0f);
        juce::MidiBuffer midi;
        // Single block larger than prepared 512: processor clamps to prepared
        // capacity per its RT-safe contract, so feed in 512-sample blocks.
        for (int pos = 0; pos < n; pos += 512) {
            juce::AudioBuffer<float> view(buf.getArrayOfWritePointers(), 2, pos, 512);
            // NOTE: AudioBuffer view shares channels; process in place.
            juce::AudioBuffer<float> blk(2, 512);
            for (int ch = 0; ch < 2; ++ch)
                blk.copyFrom(ch, 0, buf, ch, pos, 512);
            proc.processBlock(blk, midi);
            for (int ch = 0; ch < 2; ++ch)
                buf.copyFrom(ch, pos, blk, ch, 0, 512);
        }
        // Peak must have moved by exactly D; everything else ~0.
        for (int ch = 0; ch < 2; ++ch) {
            const float* p = buf.getReadPointer(ch);
            int peak = -1;
            float peakVal = 0.0f;
            for (int i = 0; i < n; ++i) {
                if (std::fabs(p[i]) > peakVal) { peakVal = std::fabs(p[i]); peak = i; }
            }
            REQUIRE(peak == 100 + d);
            REQUIRE(peakVal == Catch::Approx(1.0f).margin(1e-6f));
            double maxElse = 0.0;
            for (int i = 0; i < n; ++i) {
                if (i == peak) continue;
                maxElse = std::max(maxElse, (double)std::fabs(p[i]));
            }
            REQUIRE(maxElse == Catch::Approx(0.0).margin(1e-6));
        }
        std::printf("3d-proc-align sr=%05.0f | D=%d peak@%d exact\n",
                    sr, d, 100 + d);
        proc.releaseResources();
    }
}
