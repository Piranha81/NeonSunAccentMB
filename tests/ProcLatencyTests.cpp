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
#include "../plugin/CrossoverParams.h"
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

// ---------------------------------------------------------------------------
// Step 4A extensions: crossover nodes add no latency, survive state
// round-trips, and process finite audio through the real processor.
// ---------------------------------------------------------------------------

TEST_CASE("4a: nodes add no latency and process finite audio", "[proc][4a]") {
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        accent::AudioProcessor proc; // default ON
        REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 150.0f));
        REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 2500.0f));
        proc.prepareToPlay(sr, 512);
        // Latency reporting unchanged by the crossover (IIR only).
        REQUIRE(proc.getLatencySamples() == expectedLatency(sr, true));
        // Run finite audio (neutral 0/0) through the split+sum path.
        juce::AudioBuffer<float> buf(2, 4096);
        buf.clear();
        for (int i = 0; i < 4096; ++i) {
            const float t = (float)i / (float)sr;
            const float s = 0.25f * std::sin(2.0f * 3.14159265f * 440.0f * t);
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        juce::MidiBuffer midi;
        for (int pos = 0; pos < 4096; pos += 512) {
            juce::AudioBuffer<float> blk(2, 512);
            for (int ch = 0; ch < 2; ++ch)
                blk.copyFrom(ch, 0, buf, ch, pos, 512);
            proc.processBlock(blk, midi);
            for (int ch = 0; ch < 2; ++ch)
                buf.copyFrom(ch, pos, blk, ch, 0, 512);
        }
        for (int ch = 0; ch < 2; ++ch) {
            const float* p = buf.getReadPointer(ch);
            for (int i = 2048; i < 4096; ++i) // post-blend steady region
                REQUIRE(std::isfinite(p[i]));
            double rms = 0.0;
            for (int i = 2048; i < 4096; ++i)
                rms += (double)p[i] * p[i];
            rms = std::sqrt(rms / 2048.0);
            // Allpass reconstruction: level preserved within 0.5 dB of the
            // 0.25-amplitude sine's RMS (0.25/sqrt(2)).
            const double refRms = 0.25 / std::sqrt(2.0);
            REQUIRE(rms > refRms / std::pow(10.0, 0.5 / 20.0));
            REQUIRE(rms < refRms * std::pow(10.0, 0.5 / 20.0));
        }
        std::printf("4a-proc sr=%05.0f | 2 nodes, latency %d, finite, level kept\n",
                    sr, proc.getLatencySamples());
        proc.releaseResources();
    }
}

// ---------------------------------------------------------------------------
// Step 4C: dormant band triplets are functional end-to-end (still
// UI-invisible). band_1_attack shapes only band 1 through the real APVTS
// -> fillControls -> DSP chain; band_0 vs band_1 gains address different
// bands (slot routing, not a global alias).
// ---------------------------------------------------------------------------

namespace {

// Fresh analysis split (settled-instance discipline shared with the DSP
// harness): returns per-band signals for one channel.
std::vector<std::vector<float>> procSplitBands(const std::vector<float>& in,
                                               double sr,
                                               const std::vector<float>& fxs) {
    accent::dsp::Crossover xo;
    xo.prepare((float)sr, 1, 10.0f, 10.0f);
    std::vector<float> f = fxs;
    const int m = (int)f.size() + 1;
    std::vector<std::vector<float>> bands(m, std::vector<float>(in.size(), 0.0f));
    float tmp[6]{};
    for (std::size_t pos = 0; pos < in.size();) {
        const int b = std::min(512, (int)in.size() - (int)pos);
        xo.setTarget((int)f.size(), f.data(), b);
        for (int i = 0; i < b; ++i) {
            xo.splitSounding(0, in[pos + (std::size_t)i], tmp);
            for (int k = 0; k < m; ++k)
                bands[(std::size_t)k][pos + (std::size_t)i] = tmp[k];
        }
        pos += (std::size_t)b;
    }
    return bands;
}

double procBandRmsDb(const std::vector<float>& hot, const std::vector<float>& nu,
                     double sr, double t0, double t1) {
    const int a = std::max(0, (int)(t0 * sr));
    const int b = std::min((int)(t1 * sr), (int)hot.size());
    double sh = 0.0, sn = 0.0;
    int n = 0;
    for (int i = a; i < b && i < (int)nu.size(); ++i) {
        sh += (double)hot[(std::size_t)i] * hot[(std::size_t)i];
        sn += (double)nu[(std::size_t)i] * nu[(std::size_t)i];
        ++n;
    }
    return 10.0 * std::log10((sh / n + 1e-24) / (sn / n + 1e-24));
}

void runProc(accent::AudioProcessor& proc, juce::AudioBuffer<float>& buf) {
    juce::MidiBuffer midi;
    const int n = buf.getNumSamples();
    for (int pos = 0; pos < n; pos += 512) {
        juce::AudioBuffer<float> blk(2, 512);
        const int m = std::min(512, n - pos);
        for (int ch = 0; ch < 2; ++ch)
            blk.copyFrom(ch, 0, buf, ch, pos, m);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = m; i < 512; ++i)
                blk.setSample(ch, i, 0.0f);
        proc.processBlock(blk, midi);
        for (int ch = 0; ch < 2; ++ch)
            buf.copyFrom(ch, pos, blk, ch, 0, m);
    }
}

} // namespace

TEST_CASE("4c: dormant band params shape only their band end-to-end", "[proc][4c]") {
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        const int n = (int)(sr * 0.1); // 100 ms: onset + blend + settle
        std::vector<float> sig(n);
        for (int i = 0; i < n; ++i) {
            const float t = (float)i / (float)sr;
            sig[(std::size_t)i] = 0.9f * std::exp(-t / 0.08f)
                * std::sin(2.0f * 3.14159265f * 110.0f * (float)i / (float)sr);
        }
        auto runWith = [&](int hotBand, float atk) {
            accent::AudioProcessor proc;
            REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 150.0f));
            REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 2500.0f));
            if (hotBand >= 0)
                accent::params::detail::setBandTriplet(
                    proc.apvts, hotBand, atk, 0.0f, true);
            proc.prepareToPlay(sr, 512);
            juce::AudioBuffer<float> buf(2, n);
            for (int i = 0; i < n; ++i) {
                buf.setSample(0, i, sig[(std::size_t)i]);
                buf.setSample(1, i, sig[(std::size_t)i]);
            }
            runProc(proc, buf);
            std::vector<float> out(n);
            for (int i = 0; i < n; ++i)
                out[(std::size_t)i] = buf.getSample(0, i);
            proc.releaseResources();
            return out;
        };
        const auto out0 = runWith(-1, 0.0f); // neutral, nodes on
        const auto out1 = runWith(1, 12.0f); // band_1 +12
        const auto out2 = runWith(0, 12.0f); // band_0 +12
        for (auto v : out1) REQUIRE(std::isfinite(v));
        for (auto v : out2) REQUIRE(std::isfinite(v));
        const std::vector<float> fxs = { 150.0f, 2500.0f };
        const auto b0 = procSplitBands(out0, sr, fxs);
        const auto b1 = procSplitBands(out1, sr, fxs);
        const double b0Db = procBandRmsDb(b1[0], b0[0], sr, 0.05, 0.1);
        const double b1Db = procBandRmsDb(b1[1], b0[1], sr, 0.0, 0.02);
        REQUIRE(std::fabs(b0Db) <= 1.0); // band 0 untouched by band_1 gain
        REQUIRE(b1Db >= 3.0);            // band 1 onset emphasized
        double slotDiff = 0.0; // band_0 vs band_1 gains: different bands
        for (int i = 0; i < n; ++i)
            slotDiff = std::max(slotDiff,
                (double)std::fabs(out1[(std::size_t)i] - out2[(std::size_t)i]));
        REQUIRE(slotDiff > 1e-2);
        std::printf("4c-proc sr=%05.0f | band0 %+.2f dB (<=1), band1 %+.2f dB (>=3), slotDiff %.3e\n",
                    sr, b0Db, b1Db, slotDiff);
    }
}

TEST_CASE("4d: per-band meters publish through SharedState", "[proc][4d]") {
    // End-to-end: real processor, nodes {150,2500}, band_0 +12 on a
    // sustained 100 Hz sine. shared.bandGainDb[0] tracks the applied gain
    // (last block), idle slots read identity, global meter unaffected.
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        const int n = (int)(sr * 0.5); // 500 ms sustained
        accent::AudioProcessor proc;
        REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 150.0f));
        REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 2500.0f));
        accent::params::detail::setBandTriplet(proc.apvts, 0, 12.0f, 0.0f, true);
        proc.prepareToPlay(sr, 512);
        juce::AudioBuffer<float> buf(2, n);
        for (int i = 0; i < n; ++i) {
            const float s = 0.5f * std::sin(2.0f * 3.14159265f * 100.0f
                                            * (float)i / (float)sr);
            buf.setSample(0, i, s);
            buf.setSample(1, i, s);
        }
        runProc(proc, buf);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
                REQUIRE(std::isfinite(buf.getSample(ch, i)));
        const float g0 = proc.shared.bandGainDb[0].load(std::memory_order_acquire);
        const float g1 = proc.shared.bandGainDb[1].load(std::memory_order_acquire);
        const float g2 = proc.shared.bandGainDb[2].load(std::memory_order_acquire);
        const float p0 = proc.shared.bandPeak[0].load(std::memory_order_acquire);
        const float p3 = proc.shared.bandPeak[3].load(std::memory_order_acquire);
        const float p5 = proc.shared.bandPeak[5].load(std::memory_order_acquire);
        REQUIRE(g0 > 0.5f);   // ripple-driven gain alive on the last block
        REQUIRE(g1 == 0.0f);  // idle slots: identity, exact
        REQUIRE(g2 == 0.0f);
        REQUIRE(p0 > 0.1f);   // band 0 carries the sine
        REQUIRE(p3 == 0.0f);  // inactive slots: no peak, exact
        REQUIRE(p5 == 0.0f);
        // Global meter still driven by measured processing (unchanged).
        const float ag = proc.shared.attackProcDb.load(std::memory_order_acquire);
        REQUIRE(ag != 0.0f);
        std::printf("4d-proc-meter sr=%05.0f | g0 %+.2f dB (>0.5), idle exact, p0 %.3f, global %+.2f dB\n",
                    sr, g0, p0, ag);
        proc.releaseResources();
    }
}

TEST_CASE("4e: relax toggle shapes its band end-to-end", "[proc][4e]") {
    // End-to-end: real processor, nodes {150,2500}, band_0 +12 with relax
    // on/off on a delayed onset (50 ms silence settles the ~10 ms divisor
    // fade-in first, so the onset sees the steady-state divisor).
    // Relaxed onset peak ~= 60% of plain (divisor 10 vs 6).
    for (double sr : { 44100.0, 48000.0, 96000.0 }) {
        const int n = (int)(sr * 0.25); // 50 ms silence + 200 ms onset
        const int on = (int)(sr * 0.05);
        auto runWith = [&](bool relax) {
            accent::AudioProcessor proc;
            REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 150.0f));
            REQUIRE(accent::params::insertCrossoverNode(proc.apvts, 2500.0f));
            accent::params::detail::setBandTriplet(
                proc.apvts, 0, 12.0f, 0.0f, true, false, false, relax);
            proc.prepareToPlay(sr, 512);
            juce::AudioBuffer<float> buf(2, n);
            for (int i = 0; i < n; ++i) {
                float s = 0.0f;
                if (i >= on) {
                    const float t = (float)(i - on) / (float)sr;
                    s = 0.9f * std::exp(-t / 0.08f)
                        * std::sin(2.0f * 3.14159265f * 110.0f
                                   * (float)i / (float)sr);
                }
                buf.setSample(0, i, s);
                buf.setSample(1, i, s);
            }
            runProc(proc, buf);
            std::vector<float> out(n);
            for (int i = 0; i < n; ++i) {
                REQUIRE(std::isfinite(buf.getSample(0, i)));
                out[(std::size_t)i] = buf.getSample(0, i);
            }
            proc.releaseResources();
            double peak = 0.0;
            const int a = on, b = std::min(n, on + (int)(sr * 0.03));
            for (int i = a; i < b; ++i)
                peak = std::max(peak, (double)std::fabs(out[(std::size_t)i]));
            return peak;
        };
        const double plain = runWith(false);
        const double relaxed = runWith(true);
        const double ratio = (plain > 0.0) ? relaxed / plain : 0.0;
        std::printf("4e-proc-relax sr=%05.0f | onset peak %.4f -> %.4f (ratio %.3f)\n",
                    sr, plain, relaxed, ratio);
        REQUIRE(plain > 0.0);
        // Output-peak ratio dilutes the exact 0.600 gain ratio (the two
        // trajectories peak on different carrier samples); direction +
        // zone is the wiring proof (measured ~0.71 at 44.1 kHz).
        REQUIRE(ratio >= 0.45);
        REQUIRE(ratio <= 0.8);
    }
}

TEST_CASE("4a: node state survives real save/load", "[proc][4a]") {
    accent::AudioProcessor src;
    REQUIRE(accent::params::insertCrossoverNode(src.apvts, 150.0f));
    REQUIRE(accent::params::insertCrossoverNode(src.apvts, 2500.0f));
    accent::AudioProcessor dst;
    saveTo(src, dst);
    REQUIRE(accent::params::enabledXoverCount(dst.apvts) == 2);
    float f[5]{};
    REQUIRE(accent::params::orderedXoverFreqs(dst.apvts, f) == 2);
    REQUIRE(f[0] == 150.0f);
    REQUIRE(f[1] == 2500.0f);
    dst.prepareToPlay(48000.0, 512);
    REQUIRE(dst.getLatencySamples() == 96); // still the lookahead value
    src.releaseResources();
    dst.releaseResources();
}
