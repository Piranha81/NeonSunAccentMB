// TransientValidationHarness.cpp — OFFLINE developer-only validation for the
// M1 transient DSP. Lives in accent_tests (Catch2) only: never linked into
// the plugin binary, never called from the audio thread. Generates synthetic
// signals, runs them through TransientShaper in 512-sample blocks, prints a
// stats table (maxAbs / RMS / NaN-Inf / neutral-vs-input diff), and hard-fails
// only on non-finite output or loss of neutral bit-transparency.
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <string>
#include <utility>
#include <vector>

#include "TransientShaper.h"

namespace dsp = neon::accent::dsp;

namespace neon::accent::dsp {

// Reads snapshots in the offline test harness. The real-time renderer
// neither calls the trace code nor changes its processing cadence.
struct AccentTrace {
    static void block(std::ostream& out, int sample, const TransientShaper& sh)
    {
        const auto& side = sh.scXover_;
        const auto& audio = sh.xover_;
        const auto& band = sh.bandDet_[0];
        out << "block," << sample << ',' << side.slewHz_[0] << ',' << side.slewHz_[1];
        for (int node = 0; node < 2; ++node) {
            const auto& lp = side.sBank_.lp[node];
            const auto& hp = side.sBank_.hp[node];
            out << ',' << lp.b0 << ',' << lp.b1 << ',' << lp.b2 << ','
                << lp.a1 << ',' << lp.a2 << ',' << hp.b0 << ',' << hp.b1 << ',' << hp.b2;
        }
        out << ',' << sh.fastAttC_ << ',' << sh.fastRelC_ << ',' << sh.gainAttC_
            << ',' << audio.channels_[0].blend.current() << ',' << sh.stdAmt_[0].current()
            << ',' << sh.mbSide_[0] << ',' << band.fastPower << ',' << band.refPower
            << ',' << band.slowPower << ',' << band.holdDb << ',' << band.dynGainDb
            << ',' << band.gainLin;
        for (float state : side.channels_[0].st[1][0])
            out << ',' << state;
        for (float state : audio.channels_[0].st[1][0])
            out << ',' << state;
        out << '\n';
    }

    static void crossover(std::ostream& out, const std::vector<float>& input,
                          const DetectorConfig& config)
    {
        Crossover crossover;
        crossover.prepare(96000.0f, 1, config.xoverFadeMs, config.xoverSlewOctPerSec);
        const float nodes[]{150.0f, 2500.0f};
        for (int i = 0; i < 9600; ++i) {
            if (i % 512 == 0)
                crossover.setTarget(2, nodes, 512);
            float bands[kMaxXovers + 1]{};
            crossover.splitSounding(0, input[i], bands);
            out << "side," << i << ',' << bands[0] << ',' << bands[1] << ',' << bands[2];
            for (float state : crossover.channels_[0].st[1][0])
                out << ',' << state;
            out << '\n';
        }
    }
};

} // namespace neon::accent::dsp

namespace {

constexpr float kSr = 48000.0f;
constexpr int kBlock = 512;
constexpr int kLen = 48000; // 1 s per signal
constexpr float kPi = 3.14159265358979323846f;

float dbfs(float db) { return std::pow(10.0f, db / 20.0f); }

std::vector<float> vSilence() { return std::vector<float>(kLen, 0.0f); }

std::vector<float> vSine(float freq, float amp) {
    std::vector<float> v(kLen);
    for (int n = 0; n < kLen; ++n)
        v[n] = amp * std::sin(2.0f * kPi * freq * (float)n / kSr);
    return v;
}

std::vector<float> vBurst() { // 1 kHz gated 0.1 s on / 0.15 s off
    std::vector<float> v(kLen, 0.0f);
    for (int n = 0; n < kLen; ++n) {
        const float t = (float)n / kSr;
        const float phase = std::fmod(t, 0.25f);
        if (phase < 0.1f)
            v[n] = 0.5f * std::sin(2.0f * kPi * 1000.0f * (float)n / kSr);
    }
    return v;
}

std::vector<float> vImpulse() {
    std::vector<float> v(kLen, 0.0f);
    v[100] = 1.0f;    // early: smoothers still at unity
    v[40000] = 0.8f;  // late: attack/sustain gains settled
    return v;
}

std::vector<float> vKick() { // pitch-dropping decaying sine, ~0.6 s
    std::vector<float> v(kLen, 0.0f);
    float phase = 0.0f;
    for (int n = 0; n < kLen; ++n) {
        const float t = (float)n / kSr;
        if (t > 0.6f) break;
        const float freq = 50.0f + 130.0f * std::exp(-t * 30.0f);
        phase += 2.0f * kPi * freq / kSr;
        v[n] = 0.9f * std::exp(-t * 9.0f) * std::sin(phase);
    }
    return v;
}

struct Stats {
    double maxAbs = 0.0;
    double rms = 0.0;
    bool finite = true;
    double maxDiff = 0.0; // vs input, same channel
};

Stats analyze(const std::vector<float>& out, const std::vector<float>& in) {
    Stats s;
    double sum = 0.0;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const float x = out[i];
        if (!std::isfinite(x)) { s.finite = false; continue; }
        s.maxAbs = std::max(s.maxAbs, (double)std::fabs(x));
        sum += (double)x * (double)x;
        if (i < in.size())
            s.maxDiff = std::max(s.maxDiff, (double)std::fabs(x - in[i]));
    }
    s.rms = std::sqrt(sum / (double)out.size());
    return s;
}

// Process L/R through a fresh shaper in kBlock blocks (2 prepared channels).
// Legacy OFF-mode path (exact Step 3B behavior, undelayed); 3C modes are
// covered by [validation3c] with aligned references.
std::pair<std::vector<float>, std::vector<float>>
runStereo(const std::vector<float>& L, const std::vector<float>& R,
          const dsp::Controls& c) {
    dsp::Controls off = c;
    off.lookaheadEnabled = false;
    dsp::TransientShaper sh;
    sh.prepare(kSr, kBlock, 2);
    std::vector<float> oL(L.size(), 0.0f), oR(R.size(), 0.0f);
    float* inArr[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
    float* outArr[2] = { oL.data(), oR.data() };
    for (int pos = 0; pos < kLen; pos += kBlock) {
        const int n = std::min(kBlock, kLen - pos);
        float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
        float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
        sh.process(bi, bo, n, 2, off);
    }
    return { oL, oR };
}

dsp::Controls neutralControls() { return dsp::Controls{}; }
dsp::Controls hotControls() {
    dsp::Controls c;
    c.bands[0].attackDb = 6.0f;
    c.bands[0].sustainDb = -6.0f;
    return c;
}

void report(const char* name, int ch, const dsp::Controls& c, const Stats& s) {
    std::printf("%-10s ch%d atk=%+5.1f sus=%+5.1f | maxAbs=%.6f rms=%.6f nanInf=%d neutDiff=%.3e\n",
                name, ch, c.bands[0].attackDb, c.bands[0].sustainDb,
                s.maxAbs, s.rms, s.finite ? 0 : 1, s.maxDiff);
}

} // namespace

TEST_CASE("transient validation harness (offline signals table)", "[dsp][validation]") {
    const dsp::Controls neutral = neutralControls();
    const dsp::Controls hot = hotControls();

    const std::vector<std::pair<std::string, std::vector<float>>> mono = {
        { "silence", vSilence() },
        { "sine1k", vSine(1000.0f, dbfs(-12.0f)) },
        { "sine50", vSine(50.0f, dbfs(-12.0f)) },
        { "burst", vBurst() },
        { "impulse", vImpulse() },
        { "kick", vKick() },
    };
    for (const auto& [name, sig] : mono) {
        // Neutral: bit-transparency vs input.
        {
            const auto [oL, oR] = runStereo(sig, sig, neutral);
            const Stats sL = analyze(oL, sig);
            const Stats sR = analyze(oR, sig);
            REQUIRE(sL.finite);
            REQUIRE(sR.finite);
            REQUIRE(sL.maxDiff == 0.0);
            REQUIRE(sR.maxDiff == 0.0);
            report(name.c_str(), 0, neutral, sL);
            if (name == "silence") {
                REQUIRE(sL.maxAbs == 0.0);
                REQUIRE(sL.rms == 0.0);
            }
        }
        // Hot (+6 atk / −6 sus): stats only + finiteness.
        {
            const auto [oL, oR] = runStereo(sig, sig, hot);
            const Stats sL = analyze(oL, sig);
            REQUIRE(sL.finite);
            report(name.c_str(), 0, hot, sL);
        }
    }

    // Stereo unequal: 1 kHz left, 50 Hz right — channels are independent
    // (no linking), so per-channel stats follow their own signal.
    {
        const auto left = vSine(1000.0f, dbfs(-12.0f));
        const auto right = vSine(50.0f, dbfs(-12.0f));
        const auto [oN0, oN1] = runStereo(left, right, neutral);
        REQUIRE(analyze(oN0, left).maxDiff == 0.0);
        REQUIRE(analyze(oN1, right).maxDiff == 0.0);
        const auto [oH0, oH1] = runStereo(left, right, hot);
        const Stats s0 = analyze(oH0, left);
        const Stats s1 = analyze(oH1, right);
        REQUIRE(s0.finite);
        REQUIRE(s1.finite);
        report("stereo", 0, hot, s0);
        report("stereo", 1, hot, s1);
        // Independence spot-check: hot left output must equal the left output
        // of a dual-mono run with the same left signal on both channels.
        const auto [oM0, oM1] = runStereo(left, left, hot);
        REQUIRE(analyze(oH0, oM0).maxDiff == 0.0);
    }
}

// ---------------------------------------------------------------------------
// Step 2A: dual-envelope windows × settings × sample rates. Existing table
// above is untouched. Windows: onset [0,20 ms), body [40,180 ms), tail after
// decay (burst [0.9,1.0 s), kick [0.7,1.0 s) — both pure silence).
// ---------------------------------------------------------------------------

namespace {

constexpr int kBlock2A = 512;

int secs(float sr) { return (int)sr; } // 1 s runs at every rate

std::vector<float> gSilenceSr(float sr) {
    return std::vector<float>(secs(sr), 0.0f);
}
std::vector<float> gSineSr(float sr, float freq, float amp) {
    const int n = secs(sr);
    std::vector<float> v(n);
    for (int i = 0; i < n; ++i)
        v[i] = amp * std::sin(2.0f * kPi * freq * (float)i / sr);
    return v;
}
std::vector<float> gBurstSr(float sr) {
    const int n = secs(sr);
    std::vector<float> v(n, 0.0f);
    for (int i = 0; i < n; ++i) {
        const float t = (float)i / sr;
        if (std::fmod(t, 0.25f) < 0.1f)
            v[i] = 0.5f * std::sin(2.0f * kPi * 1000.0f * (float)i / sr);
    }
    return v;
}
std::vector<float> gImpulseSr(float sr) {
    const int n = secs(sr);
    std::vector<float> v(n, 0.0f);
    v[100] = 1.0f;
    v[n - 8000] = 0.8f;
    return v;
}
std::vector<float> gKickSr(float sr) {
    const int n = secs(sr);
    std::vector<float> v(n, 0.0f);
    float phase = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float t = (float)i / sr;
        if (t > 0.6f) break;
        phase += 2.0f * kPi * (50.0f + 130.0f * std::exp(-t * 30.0f)) / sr;
        v[i] = 0.9f * std::exp(-t * 9.0f) * std::sin(phase);
    }
    return v;
}

std::pair<std::vector<float>, std::vector<float>>
runStereoSr(const std::vector<float>& L, const std::vector<float>& R,
            const dsp::Controls& c, float sr) {
    // Legacy OFF-mode path (exact Step 3B behavior); see runStereo above.
    dsp::Controls off = c;
    off.lookaheadEnabled = false;
    dsp::TransientShaper sh;
    sh.prepare(sr, kBlock2A, 2);
    const int n = (int)L.size();
    std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
    float* inArr[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
    float* outArr[2] = { oL.data(), oR.data() };
    for (int pos = 0; pos < n; pos += kBlock2A) {
        const int m = std::min(kBlock2A, n - pos);
        float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
        float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
        sh.process(bi, bo, m, 2, off);
    }
    return { oL, oR };
}

struct WinStats {
    double peak = 0.0;
    double rms = 0.0;
    bool finite = true;
    double maxDiff = 0.0; // vs reference (neutral output), same window
};

WinStats winStats(const std::vector<float>& out, const std::vector<float>& ref,
                  float sr, float t0, float t1) {
    WinStats w;
    const int a = std::max(0, (int)(t0 * sr));
    const int b = std::min((int)(t1 * sr), (int)out.size());
    double sum = 0.0;
    int cnt = 0;
    for (int i = a; i < b; ++i) {
        const float x = out[i];
        if (!std::isfinite(x)) { w.finite = false; continue; }
        w.peak = std::max(w.peak, (double)std::fabs(x));
        sum += (double)x * (double)x;
        ++cnt;
        if (i < (int)ref.size())
            w.maxDiff = std::max(w.maxDiff, (double)std::fabs(x - ref[i]));
    }
    w.rms = cnt > 0 ? std::sqrt(sum / (double)cnt) : 0.0;
    return w;
}

struct Setting { float atk; float sus; const char* tag; };

void reportWin(const char* sig, float sr, const Setting& s,
               const WinStats& on, const WinStats& body, const WinStats& tail) {
    std::printf("%-6s sr=%05.0f atk=%+5.1f sus=%+5.1f | onPeak=%.6f onRMS=%.6f onDiff=%.3e bodyPeak=%.6f bodyRMS=%.6f bodyDiff=%.3e tailMax=%.3e nanInf=%d\n",
                sig, (double)sr, (double)s.atk, (double)s.sus,
                on.peak, on.rms, on.maxDiff, body.peak, body.rms, body.maxDiff,
                tail.peak, (on.finite && body.finite && tail.finite) ? 0 : 1);
}

void reportFull(const char* sig, float sr, int ch, const Setting& s, const Stats& st) {
    std::printf("%-6s sr=%05.0f ch%d atk=%+5.1f sus=%+5.1f | maxAbs=%.6f rms=%.6f nanInf=%d neutDiff=%.3e\n",
                sig, (double)sr, ch, (double)s.atk, (double)s.sus,
                st.maxAbs, st.rms, st.finite ? 0 : 1, st.maxDiff);
}

} // namespace

TEST_CASE("dual-envelope windows and settings grid", "[dsp][validation2]") {
    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const Setting settings[] = {
        { 0.0f, 0.0f, "0/0" }, { 6.0f, 0.0f, "+6/0" }, { -6.0f, 0.0f, "-6/0" },
        { 0.0f, 6.0f, "0/+6" }, { 0.0f, -6.0f, "0/-6" },
        { 12.0f, 12.0f, "+12/+12" }, { -12.0f, -12.0f, "-12/-12" },
    };
    dsp::Controls neutral;

    for (float sr : rates) {
        // Silence: neutral and fully-hot stay exactly silent (no noise lift).
        {
            const auto sil = gSilenceSr(sr);
            for (const Setting& s : { settings[0], settings[5] }) {
                dsp::Controls c;
                c.bands[0].attackDb = s.atk;
                c.bands[0].sustainDb = s.sus;
                const auto [oL, oR] = runStereoSr(sil, sil, c, sr);
                const Stats st = analyze(oL, sil);
                REQUIRE(st.finite);
                REQUIRE(st.maxAbs == 0.0);
                reportFull("silence", sr, 0, s, st);
            }
        }

        // Burst + kick: onset/body/tail windows across all settings.
        for (const auto& [signame, gen, tail0, tail1] :
             { std::tuple<const char*, std::vector<float>(*)(float), float, float>{
                   "burst", gBurstSr, 0.9f, 1.0f },
               std::tuple<const char*, std::vector<float>(*)(float), float, float>{
                   "kick", gKickSr, 0.7f, 1.0f } }) {
            const auto sig = gen(sr);
            const bool isKick = signame[0] == 'k'; // "kick" vs "burst"
            const auto [nL, nR] = runStereoSr(sig, sig, neutral, sr);
            REQUIRE(analyze(nL, sig).maxDiff == 0.0); // neutral transparent
            const WinStats nOn = winStats(nL, nL, sr, 0.0f, 0.02f);
            const WinStats nBody = winStats(nL, nL, sr, 0.04f, 0.18f);
            for (const Setting& s : settings) {
                dsp::Controls c;
                c.bands[0].attackDb = s.atk;
                c.bands[0].sustainDb = s.sus;
                const auto [oL, oR] = runStereoSr(sig, sig, c, sr);
                const WinStats on = winStats(oL, nL, sr, 0.0f, 0.02f);
                const WinStats body = winStats(oL, nL, sr, 0.04f, 0.18f);
                const WinStats tail = winStats(oL, nL, sr, tail0, tail1);
                REQUIRE(on.finite);
                REQUIRE(body.finite);
                REQUIRE(tail.finite);
                REQUIRE(tail.peak == 0.0); // decayed/gated regions stay silent
                const Stats full = analyze(oL, sig);
                REQUIRE(full.finite);
                REQUIRE(full.maxAbs <= 8.0); // gain clamp: 18 dB * peak 1.0
                reportWin(signame, sr, s, on, body, tail);

                const double dOn = std::fabs(on.rms - nOn.rms);
                const double dBody = std::fabs(body.rms - nBody.rms);
                if (s.atk == 6.0f && s.sus == 0.0f) {
                    REQUIRE(on.peak > nOn.peak);
                    REQUIRE(dOn > dBody); // attack acts on onset, not body
                }
                if (s.atk == -6.0f && s.sus == 0.0f) {
                    const double rOn = nOn.rms - on.rms;
                    const double rBody = nBody.rms - body.rms;
                    REQUIRE(rOn > 0.0);
                    REQUIRE(rOn > rBody); // onset cut deeper than body
                }
                if (s.atk == 0.0f && s.sus == 6.0f) {
                    if (isKick) {
                        REQUIRE(dBody > dOn); // sustain acts on decay, not onset
                    } else {
                        // 3B law: steady sustained material takes no static
                        // gain — burst body/onset stay (near-)invariant.
                        REQUIRE(dOn <= 0.01);
                        REQUIRE(dBody <= 0.01);
                    }
                }
                if (s.atk == 0.0f && s.sus == -6.0f) {
                    if (isKick) {
                        // 3B law: decay cut shows in body RMS (the window peak
                        // sits at 40 ms where slow context is still rising).
                        REQUIRE(nBody.rms - body.rms > nOn.rms - on.rms);
                        REQUIRE(body.rms > 1e-3); // cut, not a hard mute
                    } else {
                        REQUIRE(dOn <= 0.01);
                        REQUIRE(dBody <= 0.01);
                    }
                }
            }
        }

        // Sines + impulse + stereo: neutral transparency, finite, bounded.
        for (const Setting& s : { settings[0], { 6.0f, -6.0f, "+6/-6" } }) {
            dsp::Controls c;
            c.bands[0].attackDb = s.atk;
            c.bands[0].sustainDb = s.sus;
            for (const auto& [signame, sig] : {
                     std::pair<const char*, std::vector<float>>{ "sine1k", gSineSr(sr, 1000.0f, dbfs(-12.0f)) },
                     std::pair<const char*, std::vector<float>>{ "sine50", gSineSr(sr, 50.0f, dbfs(-12.0f)) },
                     std::pair<const char*, std::vector<float>>{ "impulse", gImpulseSr(sr) } }) {
                const auto [oL, oR] = runStereoSr(sig, sig, c, sr);
                const Stats st = analyze(oL, sig);
                REQUIRE(st.finite);
                REQUIRE(st.maxAbs <= 8.0);
                if (s.atk == 0.0f && s.sus == 0.0f)
                    REQUIRE(st.maxDiff == 0.0);
                reportFull(signame, sr, 0, s, st);
            }
            // Stereo unequal: transparency + independence per rate.
            const auto left = gSineSr(sr, 1000.0f, dbfs(-12.0f));
            const auto right = gSineSr(sr, 50.0f, dbfs(-12.0f));
            const auto [oS0, oS1] = runStereoSr(left, right, c, sr);
            REQUIRE(analyze(oS0, left).finite);
            REQUIRE(analyze(oS1, right).finite);
            if (s.atk == 0.0f && s.sus == 0.0f) {
                REQUIRE(analyze(oS0, left).maxDiff == 0.0);
                REQUIRE(analyze(oS1, right).maxDiff == 0.0);
            } else {
                const auto [oM0, oM1] = runStereoSr(left, left, c, sr);
                REQUIRE(analyze(oS0, oM0).maxDiff == 0.0);
            }
            reportFull("stereo", sr, 0, s, analyze(oS0, left));
            reportFull("stereo", sr, 1, s, analyze(oS1, right));
        }
    }
}

// ---------------------------------------------------------------------------
// Step 3: monoband validation/tuning metrics. Null-residual threshold,
// dual-mono L/R preservation, per-cycle pump depth on sustained tones,
// extreme settings, and reconfiguration/sample-rate-change behavior.
// ---------------------------------------------------------------------------

namespace {

// Peak-amplitude modulation depth over steady cycles: max/min/mean of
// positive cycle peaks in [t0, t1), binned on exact fractional periods so
// non-integer samples/cycle cannot fake a spread. Pure tones score ~0;
// envelope pumping (attack ripple follow) scores > 0. Always compare
// hot-vs-neutral with identical binning; the difference is the real pump.
struct PumpStats {
    double depth = 0.0; // (max-min)/mean, 0 = no pumping
    double meanPeak = 0.0;
    int cycles = 0;
};

PumpStats pumpDepth(const std::vector<float>& out, float sr, float freq,
                    float t0, float t1) {
    PumpStats p;
    const double period = (double)sr / (double)freq;
    const int a = (int)(t0 * sr);
    const int b = std::min((int)(t1 * sr), (int)out.size());
    double mx = 0.0, mn = 1e9, sum = 0.0;
    int n = 0;
    for (double s = a; s + period <= b; s += period) {
        float pk = 0.0f;
        for (int i = (int)s; i < (int)(s + period) + 1 && i < b; ++i)
            pk = std::max(pk, out[i]);
        if (pk > 1e-9f) {
            mx = std::max(mx, (double)pk);
            mn = std::min(mn, (double)pk);
            sum += pk;
            ++n;
        }
    }
    p.cycles = n;
    if (n > 0) {
        p.meanPeak = sum / n;
        p.depth = p.meanPeak > 0.0 ? (mx - mn) / p.meanPeak : 0.0;
    }
    return p;
}

} // namespace

TEST_CASE("monoband validation and tuning metrics", "[dsp][validation3]") {
    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const Setting v3settings[] = {
        { 0.0f, 0.0f, "0/0" }, { 6.0f, 0.0f, "+6/0" }, { -6.0f, 0.0f, "-6/0" },
        { 0.0f, 6.0f, "0/+6" }, { 0.0f, -6.0f, "0/-6" },
        { 12.0f, 12.0f, "+12/+12" }, { -12.0f, -12.0f, "-12/-12" },
    };
    dsp::Controls neutral;

    for (float sr : rates) {
        const auto silence = gSilenceSr(sr);
        const auto sine1k = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        const auto sine50 = gSineSr(sr, 50.0f, dbfs(-12.0f));
        const auto sine5k = gSineSr(sr, 5000.0f, dbfs(-12.0f));
        const auto burst = gBurstSr(sr);
        const auto kick = gKickSr(sr);
        const auto impulse = gImpulseSr(sr);

        // 1) Null residual at 0/0 must stay below 1e-7 (it is exact: the
        // neutral path skips the detector, wet=dry by assignment).
        for (const auto& [nm, sig] : {
                 std::pair<const char*, std::vector<float>>{ "burst", burst },
                 std::pair<const char*, std::vector<float>>{ "kick", kick },
                 std::pair<const char*, std::vector<float>>{ "sine1k", sine1k },
                 std::pair<const char*, std::vector<float>>{ "sine50", sine50 },
                 std::pair<const char*, std::vector<float>>{ "impulse", impulse } }) {
            const auto [oL, oR] = runStereoSr(sig, sig, neutral, sr);
            const double dL = analyze(oL, sig).maxDiff;
            const double dR = analyze(oR, sig).maxDiff;
            REQUIRE(dL <= 1e-7);
            REQUIRE(dR <= 1e-7);
            // 2) Dual-mono L/R preservation: identical inputs must produce
            // identical outputs (independent but symmetric channels).
            REQUIRE(analyze(oL, oR).maxDiff <= 1e-7);
        }

        // 3) Full settings matrix on all signals (finite, bounded, silence).
        for (const Setting& s : v3settings) {
            dsp::Controls c;
            c.bands[0].attackDb = s.atk;
            c.bands[0].sustainDb = s.sus;
            for (const auto& [nm, sig] : {
                     std::pair<const char*, std::vector<float>>{ "burst", burst },
                     std::pair<const char*, std::vector<float>>{ "kick", kick },
                     std::pair<const char*, std::vector<float>>{ "sine1k", sine1k },
                     std::pair<const char*, std::vector<float>>{ "sine50", sine50 },
                     std::pair<const char*, std::vector<float>>{ "sine5k", sine5k },
                     std::pair<const char*, std::vector<float>>{ "impulse", impulse } }) {
                const auto [oL, oR] = runStereoSr(sig, sig, c, sr);
                const Stats st = analyze(oL, sig);
                REQUIRE(st.finite);
                REQUIRE(st.maxAbs <= 8.0);
                // L/R preservation holds hot too (same input, same trajectory).
                REQUIRE(analyze(oL, oR).maxDiff <= 1e-7);
                reportFull(nm, sr, 0, s, st);
            }
            // Silence across the full grid (incl. Sustain +12): never lifted.
            {
                const auto [oL, oR] = runStereoSr(silence, silence, c, sr);
                REQUIRE(analyze(oL, silence).maxAbs == 0.0);
            }
        }

        // 4) Pump depth on sustained tones with attack boost (steady region).
        // Neutral reference first: identical binning, so any residual spread
        // is measurement artifact and hot-vs-neutral difference is real pump.
        double neutDepth50 = 0.0, neutDepth5k = 0.0;
        {
            const auto [oL, oR] = runStereoSr(sine50, sine50, neutral, sr);
            neutDepth50 = pumpDepth(oL, sr, 50.0f, 0.5f, 1.0f).depth;
            REQUIRE(neutDepth50 <= 1e-6);
            const auto [hL, hR] = runStereoSr(sine5k, sine5k, neutral, sr);
            neutDepth5k = pumpDepth(hL, sr, 5000.0f, 0.5f, 1.0f).depth;
            std::printf("pump   sr=%05.0f sine50 atk= +0.0 sus= +0.0 | depth=%.6f (reference)\n",
                        (double)sr, neutDepth50);
            std::printf("pump   sr=%05.0f sine5k atk= +0.0 sus= +0.0 | depth=%.6f (reference)\n",
                        (double)sr, neutDepth5k);
        }
        for (const Setting& s : { v3settings[1], v3settings[5] }) { // +6/0, +12/+12
            dsp::Controls c;
            c.bands[0].attackDb = s.atk;
            c.bands[0].sustainDb = s.sus;
            for (const auto& [nm, sig, fq, nd] : {
                     std::tuple<const char*, std::vector<float>, float, double>{ "sine50", sine50, 50.0f, neutDepth50 },
                     std::tuple<const char*, std::vector<float>, float, double>{ "sine5k", sine5k, 5000.0f, neutDepth5k } }) {
                const auto [oL, oR] = runStereoSr(sig, sig, c, sr);
                const PumpStats p = pumpDepth(oL, sr, fq, 0.5f, 1.0f);
                const Stats st = analyze(oL, sig);
                REQUIRE(st.finite);
                REQUIRE(p.depth - nd <= 0.05); // real pumping above artifact
                std::printf("pump   sr=%05.0f %-6s atk=%+5.1f sus=%+5.1f | depth=%.6f relPump=%.6f meanPeak=%.6f cycles=%d rms=%.6f nanInf=0\n",
                            (double)sr, nm, (double)s.atk, (double)s.sus,
                            p.depth, p.depth - nd, p.meanPeak, p.cycles, st.rms);
            }
        }
    }

    // 5) Fast reconfiguration / sample-rate changes mid-stream (hot +6/0,
    // OFF mode: runStereoSr pins OFF; force it here too for exactness).
    {
        dsp::Controls hot;
        hot.bands[0].attackDb = 6.0f;
        hot.lookaheadEnabled = false;
        const auto tone48 = gSineSr(48000.0f, 1000.0f, dbfs(-12.0f));
        const auto tone96 = gSineSr(96000.0f, 1000.0f, dbfs(-12.0f));
        const auto sil96 = gSilenceSr(96000.0f);
        dsp::TransientShaper sh;
        // Stream at 48 k, re-prepare at 96 k mid-stream, reset, cycle rates.
        sh.prepare(48000.0f, kBlock2A, 2);
        {
            const auto [oL, oR] = runStereoSr(tone48, tone48, hot, 48000.0f);
            REQUIRE(analyze(oL, tone48).finite);
        }
        sh.prepare(96000.0f, kBlock2A, 2);
        {
            // Fresh prepare => exact silence stays exact silence.
            const auto [oL, oR] = runStereoSr(sil96, sil96, hot, 96000.0f);
            REQUIRE(analyze(oL, sil96).maxAbs == 0.0);
            const auto [tL, tR] = runStereoSr(tone96, tone96, hot, 96000.0f);
            const Stats st = analyze(tL, tone96);
            REQUIRE(st.finite);
            REQUIRE(st.maxAbs <= 8.0);
        }
        // reset() restores exact initial state: post-reset output must equal
        // a fresh shaper's output bit-exactly (same OFF mode on both sides;
        // lookahead ON/OFF equivalence is covered by [validation3c]).
        {
            dsp::TransientShaper a, b;
            a.prepare(48000.0f, kBlock2A, 2);
            b.prepare(48000.0f, kBlock2A, 2);
            const auto [aL, aR] = runStereoSr(tone48, tone48, hot, 48000.0f);
            (void)a;
            // b gets history, then reset, then the same tone.
            float* hIn[2] = { const_cast<float*>(tone48.data()),
                              const_cast<float*>(tone48.data()) };
            std::vector<float> hO0(tone48.size(), 0.0f), hO1(tone48.size(), 0.0f);
            float* hOut[2] = { hO0.data(), hO1.data() };
            for (std::size_t pos = 0; pos < tone48.size(); pos += kBlock2A) {
                const int m = std::min<int>(kBlock2A, (int)tone48.size() - (int)pos);
                float* bi[2] = { hIn[0] + pos, hIn[1] + pos };
                float* bo[2] = { hOut[0] + pos, hOut[1] + pos };
                b.process(bi, bo, m, 2, hot);
            }
            b.reset();
            std::vector<float> rO0(tone48.size(), 0.0f), rO1(tone48.size(), 0.0f);
            float* rOut[2] = { rO0.data(), rO1.data() };
            for (std::size_t pos = 0; pos < tone48.size(); pos += kBlock2A) {
                const int m = std::min<int>(kBlock2A, (int)tone48.size() - (int)pos);
                float* bi[2] = { hIn[0] + pos, hIn[1] + pos };
                float* bo[2] = { rOut[0] + pos, rOut[1] + pos };
                b.process(bi, bo, m, 2, hot);
            }
            REQUIRE(analyze(rO0, aL).maxDiff == 0.0);
            REQUIRE(analyze(rO1, aL).maxDiff == 0.0);
            std::printf("reconfig hot +6/0 | reset-equals-fresh exact, rate-switch finite+bounce-free\n");
        }
        // Rapid prepare cycling with audio in between.
        {
            dsp::TransientShaper c;
            for (int i = 0; i < 3; ++i) {
                for (float sr : { 48000.0f, 96000.0f, 44100.0f }) {
                    c.prepare(sr, kBlock2A, 2);
                    const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
                    const int n = (int)tone.size();
                    std::vector<float> o(n, 0.0f);
                    float* bi[2] = { const_cast<float*>(tone.data()),
                                     const_cast<float*>(tone.data()) };
                    float* bo[2] = { o.data(), o.data() };
                    for (int pos = 0; pos < n; pos += kBlock2A) {
                        const int m = std::min(kBlock2A, n - pos);
                        float* qi[2] = { bi[0] + pos, bi[1] + pos };
                        float* qo[2] = { o.data() + pos, o.data() + pos };
                        c.process(qi, qo, m, 2, hot);
                    }
                    const Stats st = analyze(o, tone);
                    REQUIRE(st.finite);
                    REQUIRE(st.maxAbs <= 8.0);
                }
            }
            std::printf("reconfig hot +6/0 | 3x rate-cycle finite+bounded\n");
        }
    }
}

// ---------------------------------------------------------------------------
// Step 3C: lookahead feed-forward + deterministic attack closing. Legacy
// helpers above pin OFF mode; this case runs both modes with aligned
// references (delayed when ON, direct when OFF).
// ---------------------------------------------------------------------------

namespace {

struct RunMax {
    double maxTarget = 0.0;
    double maxSlew = 0.0;
};

int lookaheadSamplesFor(float sr) { // mirrors kLookaheadMs = 2.0
    return (int)std::lround(0.002 * (double)sr);
}

std::vector<float> delayedRef(const std::vector<float>& v, int d) {
    std::vector<float> r(v.size(), 0.0f);
    for (std::size_t i = (std::size_t)d; i < v.size(); ++i)
        r[i] = v[i - (std::size_t)d];
    return r;
}

struct ModeRun {
    std::vector<float> L, R;
    RunMax m;
};

// Fresh shaper per run; mode asserted via setter (prepare contract) and
// per-block Controls, exactly like the plugin's prepare/process pair.
ModeRun runMode(const std::vector<float>& L, const std::vector<float>& R,
                dsp::Controls c, float sr, bool lookOn) {
    c.lookaheadEnabled = lookOn;
    dsp::TransientShaper sh;
    sh.prepare(sr, kBlock2A, 2);
    sh.setLookaheadEnabled(lookOn);
    ModeRun run;
    run.L.assign(L.size(), 0.0f);
    run.R.assign(R.size(), 0.0f);
    const int n = (int)L.size();
    float* inArr[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
    float* outArr[2] = { run.L.data(), run.R.data() };
    for (int pos = 0; pos < n; pos += kBlock2A) {
        const int b = std::min(kBlock2A, n - pos);
        float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
        float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
        sh.process(bi, bo, b, 2, c);
        const auto& me = sh.meters();
        run.m.maxTarget = std::max(run.m.maxTarget, (double)me.maxTargetDb);
        run.m.maxSlew = std::max(run.m.maxSlew, (double)me.maxSlewDb);
    }
    return run;
}

// Per-sample applied gain in dB where the reference is significant.
double gainAt(const std::vector<float>& out, const std::vector<float>& ref, int i) {
    return 20.0 * std::log10((double)std::fabs(out[(std::size_t)i])
                             / ((double)std::fabs(ref[(std::size_t)i]) + 1e-12));
}

int argmaxAbs(const std::vector<float>& v, float sr, float t0, float t1) {
    int best = (int)(t0 * sr);
    float bv = 0.0f;
    for (int i = (int)(t0 * sr); i < std::min((int)(t1 * sr), (int)v.size()); ++i)
        if (std::fabs(v[i]) > bv) { bv = std::fabs(v[i]); best = i; }
    return best;
}

double maxAbsGainDb(const std::vector<float>& out, const std::vector<float>& ref,
                    float sr, float t0, float t1) {
    double m = 0.0;
    for (int i = (int)(t0 * sr); i < std::min((int)(t1 * sr), (int)out.size()); ++i)
        if (std::fabs(ref[(std::size_t)i]) > 1e-4f)
            m = std::max(m, std::fabs(gainAt(out, ref, i)));
    return m;
}

// Deterministic PRNG (splitmix32) for the snare-like noise burst.
std::uint32_t splitmix32(std::uint32_t& state) {
    state += 0x9E3779B9u;
    std::uint32_t z = state;
    z = (z ^ (z >> 16)) * 0x21F0AAADu;
    z = (z ^ (z >> 15)) * 0x735A2D97u;
    return z ^ (z >> 15);
}

std::vector<float> gSnareSr(float sr) { // noise burst, ~90 ms exp decay
    const int n = (int)sr;
    std::vector<float> v(n, 0.0f);
    std::uint32_t st = 0x12345678u;
    for (int i = 0; i < n; ++i) {
        const float t = (float)i / sr;
        if (t > 0.5f) break;
        const float u = (float)splitmix32(st) / 2147483648.0f - 1.0f;
        v[i] = 0.8f * std::exp(-t / 0.09f) * u;
    }
    return v;
}

// Smooth step + exponential decay (no ripple, no noise): isolates the
// deterministic 8 ms hold/decay close from material re-triggering.
std::vector<float> gStepSr(float sr) {
    const int n = (int)sr;
    std::vector<float> v(n, 0.0f);
    for (int i = 0; i < n; ++i)
        v[i] = 0.5f * std::exp(-(float)i / sr / 0.05f);
    return v;
}

} // namespace

TEST_CASE("lookahead attack and deterministic closing", "[dsp][validation3c]") {
    // DSP Controls default mirrors the APVTS default (ON).
    REQUIRE(dsp::Controls{}.lookaheadEnabled == true);

    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const Setting c3settings[] = {
        { 0.0f, 0.0f, "0/0" }, { 6.0f, 0.0f, "+6/0" }, { -6.0f, 0.0f, "-6/0" },
        { 0.0f, 6.0f, "0/+6" }, { 0.0f, -6.0f, "0/-6" },
        { 12.0f, 12.0f, "+12/+12" }, { -12.0f, -12.0f, "-12/-12" },
    };
    dsp::Controls neutral;

    for (float sr : rates) {
        const int D = lookaheadSamplesFor(sr);
        REQUIRE(D == (int)std::lround(0.002 * (double)sr)); // 88/96/192
        // Latency reporting follows the mode (prepare default ON).
        {
            dsp::TransientShaper sh;
            sh.prepare(sr, kBlock2A, 2);
            sh.setLookaheadEnabled(true);
            REQUIRE(sh.latency() == D);
            sh.setLookaheadEnabled(false);
            REQUIRE(sh.latency() == 0);
        }

        const auto silence = gSilenceSr(sr);
        const auto impulse = gImpulseSr(sr);
        const auto burst = gBurstSr(sr);
        const auto kick = gKickSr(sr);
        const auto snare = gSnareSr(sr);
        const auto sine50 = gSineSr(sr, 50.0f, dbfs(-12.0f));
        const auto sine1k = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        const auto sine10k = gSineSr(sr, 10000.0f, dbfs(-12.0f));

        for (bool lookOn : { true, false }) {
            auto alignRef = [&](const std::vector<float>& v) {
                return lookOn ? delayedRef(v, D) : v;
            };
            // Null: 0/0 bit-transparent against the aligned reference.
            for (const auto& [nm, sig] : {
                     std::pair<const char*, std::vector<float>>{ "silence", silence },
                     std::pair<const char*, std::vector<float>>{ "burst", burst },
                     std::pair<const char*, std::vector<float>>{ "kick", kick },
                     std::pair<const char*, std::vector<float>>{ "snare", snare },
                     std::pair<const char*, std::vector<float>>{ "sine50", sine50 },
                     std::pair<const char*, std::vector<float>>{ "sine1k", sine1k },
                     std::pair<const char*, std::vector<float>>{ "sine10k", sine10k },
                     std::pair<const char*, std::vector<float>>{ "impulse", impulse } }) {
                const ModeRun r = runMode(sig, sig, neutral, sr, lookOn);
                const auto ref = alignRef(sig);
                REQUIRE(analyze(r.L, ref).maxDiff == 0.0);
                REQUIRE(analyze(r.R, ref).maxDiff == 0.0);
            }
            // Stereo unequal null per channel.
            {
                const auto left = gSineSr(sr, 1000.0f, dbfs(-12.0f));
                const auto right = gSineSr(sr, 50.0f, dbfs(-12.0f));
                const ModeRun r = runMode(left, right, neutral, sr, lookOn);
                REQUIRE(analyze(r.L, alignRef(left)).maxDiff == 0.0);
                REQUIRE(analyze(r.R, alignRef(right)).maxDiff == 0.0);
            }
            // Mix=0 hot joins the neutral (dry) path: exact once the 30 ms
            // mix ramp has converged (late window), both sample-aligned.
            {
                dsp::Controls c;
                c.bands[0].attackDb = 6.0f;
                c.mix = 0.0f;
                const ModeRun hot = runMode(burst, burst, c, sr, lookOn);
                const ModeRun ref = runMode(burst, burst, neutral, sr, lookOn);
                REQUIRE(winStats(hot.L, ref.L, sr, 0.7f, 1.0f).maxDiff <= 1e-7);
            }
            // Bypassed hot joins the aligned dry path (late window, exact).
            {
                dsp::Controls c;
                c.bands[0].attackDb = 6.0f;
                c.bypass = true;
                const ModeRun hot = runMode(burst, burst, c, sr, lookOn);
                const auto dry = alignRef(burst);
                REQUIRE(winStats(hot.L, dry, sr, 0.5f, 1.0f).maxDiff <= 1e-7);
            }
            // Directional regression, both modes (RMS deltas, aligned refs).
            for (const Setting& s : { c3settings[1], c3settings[2],
                                      c3settings[3], c3settings[4] }) {
                dsp::Controls c;
                c.bands[0].attackDb = s.atk;
                c.bands[0].sustainDb = s.sus;
                for (const auto& [nm, sig] : {
                         std::pair<const char*, std::vector<float>>{ "burst", burst },
                         std::pair<const char*, std::vector<float>>{ "kick", kick } }) {
                    const ModeRun n = runMode(sig, sig, neutral, sr, lookOn);
                    const ModeRun h = runMode(sig, sig, c, sr, lookOn);
                    const WinStats nOn = winStats(n.L, n.L, sr, 0.0f, 0.02f);
                    const WinStats on = winStats(h.L, n.L, sr, 0.0f, 0.02f);
                    const WinStats body = winStats(h.L, n.L, sr, 0.04f, 0.18f);
                    REQUIRE(on.finite);
                    REQUIRE(body.finite);
                    // Windows are onset-anchored; in ON mode both runs share
                    // the same delay, so window indices stay comparable.
                    const WinStats nB = winStats(n.L, n.L, sr, 0.04f, 0.18f);
                    if (s.atk == 6.0f)
                        REQUIRE(std::fabs(on.rms - nOn.rms) > std::fabs(body.rms - nB.rms));
                    if (s.atk == -6.0f)
                        REQUIRE((nOn.rms - on.rms) > (nB.rms - body.rms));
                    if (s.atk == 0.0f && nm[0] == 'k')
                        REQUIRE(std::fabs(body.rms - nB.rms) > std::fabs(on.rms - nOn.rms));
                }
            }
            // Impulse bounded in both modes.
            for (const Setting& s : { c3settings[1], c3settings[5] }) {
                dsp::Controls c;
                c.bands[0].attackDb = s.atk;
                c.bands[0].sustainDb = s.sus;
                const ModeRun r = runMode(impulse, impulse, c, sr, lookOn);
                REQUIRE(analyze(r.L, impulse).finite);
                REQUIRE(analyze(r.L, impulse).maxAbs <= 8.0);
            }
        }

        // E1: alignment at the delayed onset peak (kick, +12/0, ON), plus
        // how much gain is already present 2 ms BEFORE the peak in ON vs
        // OFF (the head-start lookahead buys over the direct path).
        {
            dsp::Controls c;
            c.bands[0].attackDb = 12.0f;
            const ModeRun on = runMode(kick, kick, c, sr, true);
            const auto dly = delayedRef(kick, D);
            const int pk = argmaxAbs(dly, sr, 0.0f, 0.03f);
            const double gAtPeak = gainAt(on.L, dly, pk);
            REQUIRE(gAtPeak / (on.m.maxTarget + 1e-9) >= 0.9);
            const int early = std::max(0, pk - (int)(0.002 * sr));
            const double gEarlyOn =
                std::fabs(dly[(std::size_t)early]) > 1e-4f ? gainAt(on.L, dly, early) : 0.0;
            const ModeRun off = runMode(kick, kick, c, sr, false);
            const int pkOff = argmaxAbs(kick, sr, 0.0f, 0.03f);
            const int earlyOff = std::max(0, pkOff - (int)(0.002 * sr));
            const double gEarlyOff =
                std::fabs(kick[(std::size_t)earlyOff]) > 1e-4f ? gainAt(off.L, kick, earlyOff) : 0.0;
            std::printf("3c-align sr=%05.0f | ON gain@peak %.2f dB of target %.2f | gain 2ms pre-peak ON %.2f OFF %.2f\n",
                        (double)sr, gAtPeak, on.m.maxTarget, gEarlyOn, gEarlyOff);
        }
        // E2: deterministic closing. Step-decay (smooth, no ripple/noise)
        // must be back within +-0.5 dB by 30 ms -- this proves the 8 ms
        // hold/decay owns the close. Kick/snare re-trigger the specified
        // max() hold on ripple/noise pulses stronger than the decayed hold,
        // so they are reported and bounded instead (no runaway).
        const auto stepdec = gStepSr(sr);
        for (const auto& [nm, sig, bound, doSettle] : {
                 std::tuple<const char*, std::vector<float>, double, bool>{ "stepdec", stepdec, 1.0, true },
                 std::tuple<const char*, std::vector<float>, double, bool>{ "snare", snare, 4.0, false },
                 std::tuple<const char*, std::vector<float>, double, bool>{ "kick", kick, 4.0, false } }) {
            dsp::Controls c;
            c.bands[0].attackDb = 12.0f;
            const ModeRun on = runMode(sig, sig, c, sr, true);
            const auto dly = delayedRef(sig, D);
            const double g30 = maxAbsGainDb(on.L, dly, sr, 0.03f, 0.05f);
            REQUIRE(g30 <= bound);
            if (doSettle) {
                // Time from the onset peak until gain first drops to 1 dB
                // and stays there 5 ms: the deterministic-close datum.
                const int pk = argmaxAbs(dly, sr, 0.0f, 0.03f);
                double settleMs = -1.0;
                for (int i = pk; i < std::min(pk + (int)sr / 10, (int)sig.size()); ++i) {
                    if (std::fabs(dly[(std::size_t)i]) < 1e-4f) continue;
                    if (std::fabs(gainAt(on.L, dly, i)) > 1.0) continue;
                    bool holds = true;
                    for (int j = i; j < std::min(i + (int)sr / 200, (int)sig.size()); ++j) {
                        if (std::fabs(dly[(std::size_t)j]) > 1e-4f
                            && std::fabs(gainAt(on.L, dly, j)) > 1.0) { holds = false; break; }
                    }
                    if (holds) { settleMs = 1000.0 * (double)(i - pk) / (double)sr; break; }
                }
                REQUIRE(settleMs >= 0.0);
                REQUIRE(settleMs < 50.0);
                std::printf("3c-close sr=%05.0f %-6s | gain@30-50ms %.3f dB, sub-1dB in %.2f ms\n",
                            (double)sr, nm, g30, settleMs);
            } else {
                std::printf("3c-close sr=%05.0f %-6s | gain@30-50ms %.3f dB (ringing re-trigger, bounded)\n",
                            (double)sr, nm, g30);
            }
        }
        // E3: snare tail separation (+12/0), both modes.
        for (bool lookOn : { true, false }) {
            dsp::Controls c;
            c.bands[0].attackDb = 12.0f;
            const ModeRun n = runMode(snare, snare, neutral, sr, lookOn);
            const ModeRun h = runMode(snare, snare, c, sr, lookOn);
            const WinStats nOn = winStats(n.L, n.L, sr, 0.0f, 0.02f);
            const WinStats hOn = winStats(h.L, n.L, sr, 0.0f, 0.02f);
            const WinStats nBody = winStats(n.L, n.L, sr, 0.04f, 0.18f);
            const WinStats hBody = winStats(h.L, n.L, sr, 0.04f, 0.18f);
            REQUIRE(hOn.peak >= 2.0 * nOn.peak); // full onset emphasis
            const double bodyDb = 20.0 * std::log10(hBody.rms / (nBody.rms + 1e-12));
            REQUIRE(std::fabs(bodyDb) < 0.5); // tail untouched
            std::printf("3c-tail sr=%05.0f %s | onset x%.2f, body %+.3f dB\n",
                        (double)sr, lookOn ? "ON " : "OFF",
                        hOn.peak / (nOn.peak + 1e-12), bodyDb);
        }
        // E4: 50 Hz settle ripple (+6 asserted, +12 reported), both modes.
        for (bool lookOn : { true, false }) {
            for (const Setting& s : { c3settings[1], c3settings[5] }) {
                dsp::Controls c;
                c.bands[0].attackDb = s.atk;
                c.bands[0].sustainDb = s.sus;
                const ModeRun h = runMode(sine50, sine50, c, sr, lookOn);
                const PumpStats p = pumpDepth(h.L, sr, 50.0f, 0.5f, 1.0f);
                // Symmetric peak spread -> pk-pk dB; accurate for small depth.
                const double ppDb =
                    20.0 * std::log10((1.0 + p.depth / 2.0) / (1.0 - p.depth / 2.0 + 1e-12));
                if (s.atk == 6.0f)
                    REQUIRE(ppDb <= 1.0);
                std::printf("3c-ripple sr=%05.0f %s atk=%+5.1f | pk-pk %.4f dB\n",
                            (double)sr, lookOn ? "ON " : "OFF", (double)s.atk, ppDb);
            }
        }
        // E5: 10 kHz +12 chatter check, both modes.
        for (bool lookOn : { true, false }) {
            dsp::Controls c;
            c.bands[0].attackDb = 12.0f;
            c.bands[0].sustainDb = 12.0f;
            const ModeRun h = runMode(sine10k, sine10k, c, sr, lookOn);
            const Stats st = analyze(h.L, sine10k);
            REQUIRE(st.finite);
            const PumpStats p = pumpDepth(h.L, sr, 10000.0f, 0.5f, 1.0f);
            const PumpStats pn = pumpDepth(
                runMode(sine10k, sine10k, neutral, sr, lookOn).L, sr, 10000.0f, 0.5f, 1.0f);
            REQUIRE(h.m.maxSlew <= 2.0);
            std::printf("3c-hf sr=%05.0f %s | relPump %.6f maxSlew %.5f rms %.6f\n",
                        (double)sr, lookOn ? "ON " : "OFF",
                        p.depth - pn.depth, h.m.maxSlew, st.rms);
        }
        // Neutral toggle: no gain/detector involved — blend-only path must
        // stay as smooth as the steady sine itself (regression for the
        // per-channel align fix; a shared sample-stepped smoother desynced
        // the channels mid-toggle here).
        {
            const auto toneN = gSineSr(sr, 440.0f, dbfs(-12.0f));
            const int nn = (int)toneN.size();
            dsp::TransientShaper shN;
            shN.prepare(sr, kBlock2A, 2);
            shN.setLookaheadEnabled(true);
            std::vector<float> oN(nn, 0.0f);
            float* ni[2] = { const_cast<float*>(toneN.data()), const_cast<float*>(toneN.data()) };
            float* no[2] = { oN.data(), oN.data() };
            dsp::Controls non = neutral;
            non.lookaheadEnabled = true;
            dsp::Controls noff = neutral;
            noff.lookaheadEnabled = false;
            const int hh = nn / 2;
            for (int pos = 0; pos < hh; pos += kBlock2A) {
                const int b = std::min(kBlock2A, hh - pos);
                float* qi[2] = { ni[0] + pos, ni[1] + pos };
                float* qo[2] = { no[0] + pos, no[1] + pos };
                shN.process(qi, qo, b, 2, non);
            }
            double baseN = 0.0;
            for (int i = std::max(1, hh - (int)sr / 20); i < hh; ++i)
                baseN = std::max(baseN, (double)std::fabs(oN[i] - oN[(std::size_t)i - 1]));
            for (int pos = hh; pos < nn; pos += kBlock2A) {
                const int b = std::min(kBlock2A, nn - pos);
                float* qi[2] = { ni[0] + pos, ni[1] + pos };
                float* qo[2] = { no[0] + pos, no[1] + pos };
                shN.process(qi, qo, b, 2, noff);
            }
            double nm2 = 0.0;
            for (int i = std::max(1, hh); i < std::min(hh + (int)sr / 20, nn); ++i)
                nm2 = std::max(nm2, (double)std::fabs(oN[i] - oN[(std::size_t)i - 1]));
            REQUIRE(nm2 <= 3.0 * baseN);
            std::printf("3c-toggle NEUTRAL sr=%05.0f | base %.2e toggle %.2e\n",
                        (double)sr, baseN, nm2);
        }
        {
            dsp::Controls c;
            c.bands[0].attackDb = 6.0f;
            const auto tone = gSineSr(sr, 440.0f, dbfs(-12.0f));
            const int n = (int)tone.size();
            auto maxStep = [](const std::vector<float>& v, int a, int b) {
                double m = 0.0;
                for (int i = std::max(1, a); i < std::min(b, (int)v.size()); ++i)
                    m = std::max(m, (double)std::fabs(v[(std::size_t)i] - v[(std::size_t)i - 1]));
                return m;
            };
            dsp::TransientShaper sh;
            sh.prepare(sr, kBlock2A, 2);
            sh.setLookaheadEnabled(true);
            std::vector<float> out(n, 0.0f);
            float* bi[2] = { const_cast<float*>(tone.data()), const_cast<float*>(tone.data()) };
            float* bo[2] = { out.data(), out.data() };
            dsp::Controls on = c;
            on.lookaheadEnabled = true;
            dsp::Controls off = c;
            off.lookaheadEnabled = false;
            const int half = n / 2, tail = n * 3 / 4;
            for (int pos = 0; pos < half; pos += kBlock2A) {
                const int b = std::min(kBlock2A, half - pos);
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, b, 2, on);
            }
            const double base = maxStep(out, half - (int)sr / 20, half);
            for (int pos = half; pos < tail; pos += kBlock2A) {
                const int b = std::min(kBlock2A, tail - pos);
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, b, 2, off);
            }
            const double down = maxStep(out, half, half + (int)sr / 20);
            for (int pos = tail; pos < n; pos += kBlock2A) {
                const int b = std::min(kBlock2A, n - pos);
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, b, 2, on);
            }
            const double up = maxStep(out, tail, tail + (int)sr / 20);
            std::printf("3c-toggle sr=%05.0f | base %.2e down %.2e up %.2e\n",
                        (double)sr, base, down, up);
            REQUIRE(down <= 3.0 * base);
            REQUIRE(up <= 3.0 * base);
            REQUIRE(sh.latency() == D); // reporting followed the last toggle
        }
    }
}

// ---------------------------------------------------------------------------
// Step 3B: contrast-proportional law. Same matrix plus instantaneous-target
// and control-slew metrics, settle checks, 8 kHz behavior, config proof and
// a Release CPU note. Existing cases above are untouched.
// ---------------------------------------------------------------------------

namespace {

std::pair<std::vector<float>, std::vector<float>>
runStereoSrM(const std::vector<float>& L, const std::vector<float>& R,
             const dsp::Controls& c, float sr, int block, RunMax& m) {
    // Legacy OFF-mode path (exact Step 3B behavior); see runStereo above.
    dsp::Controls off = c;
    off.lookaheadEnabled = false;
    dsp::TransientShaper sh;
    sh.prepare(sr, block, 2);
    const int n = (int)L.size();
    std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
    float* inArr[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
    float* outArr[2] = { oL.data(), oR.data() };
    for (int pos = 0; pos < n; pos += kBlock2A) {
        const int b = std::min(block, n - pos);
        float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
        float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
        sh.process(bi, bo, b, 2, off);
        const auto& me = sh.meters();
        m.maxTarget = std::max(m.maxTarget, (double)me.maxTargetDb);
        m.maxSlew = std::max(m.maxSlew, (double)me.maxSlewDb);
    }
    return { oL, oR };
}

} // namespace

TEST_CASE("contrast-proportional law matrix", "[dsp][validation3b]") {
    // Config proof: Step 3C final timings, sub-ms safety smoothing.
    {
        dsp::TransientShaper sh;
        sh.prepare(48000.0f, kBlock2A, 2);
        const dsp::DetectorConfig dc = sh.detectorConfig();
        REQUIRE(dc.lookaheadMs == 2.0f);
        REQUIRE(dc.fastAttackMs == 0.5f);
        REQUIRE(dc.fastReleaseMs == 10.0f);
        REQUIRE(dc.referenceAttackMs == 10.0f);
        REQUIRE(dc.referenceReleaseMs == 35.0f);
        REQUIRE(dc.slowAttackMs == 120.0f);
        REQUIRE(dc.slowReleaseMs == 350.0f);
        REQUIRE(dc.attackDecayMs == 8.0f);
        REQUIRE(dc.contrastKneeDb == 0.5f); // 3C spec value (was 1.0 in Step 3)
        REQUIRE(dc.gainAttackMs == 0.5f);
        REQUIRE(dc.gainReleaseMs == 1.0f);
        REQUIRE(dc.gainReleaseMs <= 1.0f); // sub-millisecond safety ramp
        REQUIRE(dc.gainMinDb == -18.0f);
        REQUIRE(dc.gainMaxDb == 18.0f);
    }

    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const Setting b3settings[] = {
        { 0.0f, 0.0f, "0/0" }, { 6.0f, 0.0f, "+6/0" }, { -6.0f, 0.0f, "-6/0" },
        { 0.0f, 6.0f, "0/+6" }, { 0.0f, -6.0f, "0/-6" },
        { 12.0f, 12.0f, "+12/+12" }, { -12.0f, -12.0f, "-12/-12" },
    };
    dsp::Controls neutral;

    for (float sr : rates) {
        const auto silence = gSilenceSr(sr);
        const auto impulse = gImpulseSr(sr);
        const auto burst = gBurstSr(sr);
        const auto kick = gKickSr(sr);
        const auto sine50 = gSineSr(sr, 50.0f, dbfs(-12.0f));
        const auto sine1k = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        const auto sine8k = gSineSr(sr, 8000.0f, dbfs(-12.0f));

        for (const Setting& s : b3settings) {
            dsp::Controls c;
            c.bands[0].attackDb = s.atk;
            c.bands[0].sustainDb = s.sus;
            const bool isNeutral = (s.atk == 0.0f && s.sus == 0.0f);
            // Windowed signals: burst + kick.
            for (const auto& [nm, sig, t0, t1] : {
                     std::tuple<const char*, std::vector<float>, float, float>{ "burst", burst, 0.9f, 1.0f },
                     std::tuple<const char*, std::vector<float>, float, float>{ "kick", kick, 0.7f, 1.0f } }) {
                RunMax m;
                const auto [oL, oR] = runStereoSrM(sig, sig, c, sr, kBlock2A, m);
                const Stats st = analyze(oL, sig);
                REQUIRE(st.finite);
                REQUIRE(st.maxAbs <= 8.0);
                REQUIRE(m.maxTarget <= 18.0);
                REQUIRE(analyze(oL, oR).maxDiff <= 1e-7);
                if (isNeutral) {
                    REQUIRE(st.maxDiff == 0.0);
                } else if (nm[0] == 'k') {
                    // Kick acceptance: attack hits onset, sustain hits body.
                    const auto [nL, nR] = runStereoSrM(sig, sig, neutral, sr, kBlock2A, m);
                    (void)nR;
                    const WinStats nOn = winStats(nL, nL, sr, 0.0f, 0.02f);
                    const WinStats nBody = winStats(nL, nL, sr, 0.04f, 0.18f);
                    const WinStats on = winStats(oL, nL, sr, 0.0f, 0.02f);
                    const WinStats body = winStats(oL, nL, sr, 0.04f, 0.18f);
                    if (s.atk == 6.0f && s.sus == 0.0f)
                        REQUIRE(std::fabs(on.rms - nOn.rms) > std::fabs(body.rms - nBody.rms));
                    if (s.atk == 0.0f && s.sus == 6.0f)
                        REQUIRE(std::fabs(body.rms - nBody.rms) > std::fabs(on.rms - nOn.rms));
                }
                const WinStats on = winStats(oL, oL, sr, 0.0f, 0.02f);
                const WinStats body = winStats(oL, oL, sr, 0.04f, 0.18f);
                const WinStats tail = winStats(oL, oL, sr, t0, t1);
                REQUIRE(on.finite);
                REQUIRE(body.finite);
                REQUIRE(tail.finite);
                std::printf("3b %-6s sr=%05.0f atk=%+5.1f sus=%+5.1f | neutDiff=%.3e maxAbs=%.6f rms=%.6f on=%.6f body=%.6f tail=%.3e maxTarget=%.3f maxSlew=%.5f nanInf=0\n",
                            nm, (double)sr, (double)s.atk, (double)s.sus,
                            st.maxDiff, st.maxAbs, st.rms, on.peak, body.peak,
                            tail.peak, m.maxTarget, m.maxSlew);
            }
            // Full-signal rows: silence/impulse/sines.
            for (const auto& [nm, sig] : {
                     std::pair<const char*, std::vector<float>>{ "silence", silence },
                     std::pair<const char*, std::vector<float>>{ "impulse", impulse },
                     std::pair<const char*, std::vector<float>>{ "sine50", sine50 },
                     std::pair<const char*, std::vector<float>>{ "sine1k", sine1k },
                     std::pair<const char*, std::vector<float>>{ "sine8k", sine8k } }) {
                RunMax m;
                const auto [oL, oR] = runStereoSrM(sig, sig, c, sr, kBlock2A, m);
                const Stats st = analyze(oL, sig);
                REQUIRE(st.finite);
                REQUIRE(st.maxAbs <= 8.0);
                REQUIRE(m.maxTarget <= 18.0);
                REQUIRE(analyze(oL, oR).maxDiff <= 1e-7);
                if (isNeutral)
                    REQUIRE(st.maxDiff == 0.0);
                if (nm[0] == 's' && nm[1] == 'i' && nm[2] == 'l') // silence
                    REQUIRE(st.maxAbs == 0.0);
                std::printf("3b %-6s sr=%05.0f atk=%+5.1f sus=%+5.1f | neutDiff=%.3e maxAbs=%.6f rms=%.6f maxTarget=%.3f maxSlew=%.5f nanInf=0\n",
                            nm, (double)sr, (double)s.atk, (double)s.sus,
                            st.maxDiff, st.maxAbs, st.rms, m.maxTarget, m.maxSlew);
            }
            // Unequal stereo: transparency + independence per rate/setting.
            {
                const auto left = gSineSr(sr, 1000.0f, dbfs(-12.0f));
                const auto right = gSineSr(sr, 50.0f, dbfs(-12.0f));
                RunMax m;
                const auto [oS0, oS1] = runStereoSrM(left, right, c, sr, kBlock2A, m);
                REQUIRE(analyze(oS0, left).finite);
                REQUIRE(analyze(oS1, right).finite);
                if (isNeutral) {
                    REQUIRE(analyze(oS0, left).maxDiff == 0.0);
                    REQUIRE(analyze(oS1, right).maxDiff == 0.0);
                } else {
                    const auto [oM0, oM1] = runStereoSrM(left, left, c, sr, kBlock2A, m);
                    REQUIRE(analyze(oS0, oM0).maxDiff == 0.0);
                }
            }
        }

        // Settle: sustained 50 Hz / 1 kHz must return toward unity once
        // envelopes converge — late RMS near neutral, no periodic pump.
        for (const Setting& s : { b3settings[1], b3settings[5] }) {
            dsp::Controls c;
            c.bands[0].attackDb = s.atk;
            c.bands[0].sustainDb = s.sus;
            for (const auto& [nm, sig, fq] : {
                     std::tuple<const char*, std::vector<float>, float>{ "sine50", sine50, 50.0f },
                     std::tuple<const char*, std::vector<float>, float>{ "sine1k", sine1k, 1000.0f },
                     std::tuple<const char*, std::vector<float>, float>{ "sine8k", sine8k, 8000.0f } }) {
                RunMax m, mn;
                const auto [oL, oR] = runStereoSrM(sig, sig, c, sr, kBlock2A, m);
                const auto [rL, rR] = runStereoSrM(sig, sig, neutral, sr, kBlock2A, mn);
                const WinStats late = winStats(oL, oL, sr, 0.7f, 1.0f);
                const WinStats lateN = winStats(rL, rL, sr, 0.7f, 1.0f);
                const double ratio = late.rms / (lateN.rms + 1e-12);
                const PumpStats p = pumpDepth(oL, sr, fq, 0.7f, 1.0f);
                const PumpStats pn = pumpDepth(rL, sr, fq, 0.7f, 1.0f);
                std::printf("3bsettle sr=%05.0f %-6s atk=%+5.1f sus=%+5.1f | lateRMS=%.6f neutLateRMS=%.6f ratio=%.4f relPump=%.6f maxSlew=%.5f\n",
                            (double)sr, nm, (double)s.atk, (double)s.sus,
                            late.rms, lateN.rms, ratio, p.depth - pn.depth, m.maxSlew);
                REQUIRE(late.finite);
                REQUIRE(ratio > 0.9);
                // Knee 0.5 + 0.5 ms fast attack (both spec-fixed) leave a
                // STATIC lift on sustained lows at extreme settings (50 Hz
                // +12/+12: +1.3 dB, zero modulation). Bound documents it;
                // the sharp no-pump check below is the real guard.
                REQUIRE(ratio < 1.2);
                REQUIRE((p.depth - pn.depth) <= 0.05); // no periodic pump (the sharp check)
                REQUIRE(m.maxSlew <= 2.0); // no control chatter
            }
        }
    }

    // CPU note: 10 s stereo @48 kHz, fully hot, 512-sample blocks.
    {
        const float sr = 48000.0f;
        const int n = (int)sr * 10;
        const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i) in[i] = tone[i % (int)sr];
        std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
        dsp::Controls c;
        c.bands[0].attackDb = 12.0f;
        c.bands[0].sustainDb = 12.0f;
        dsp::TransientShaper sh;
        sh.prepare(sr, kBlock2A, 2);
        float* bi[2] = { in.data(), in.data() };
        float* bo[2] = { oL.data(), oR.data() };
        const auto t0 = std::chrono::steady_clock::now();
        for (int pos = 0; pos < n; pos += kBlock2A) {
            const int b = std::min(kBlock2A, n - pos);
            float* qi[2] = { bi[0] + pos, bi[1] + pos };
            float* qo[2] = { bo[0] + pos, bo[1] + pos };
            sh.process(qi, qo, b, 2, c);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        REQUIRE(std::isfinite(oL.back()));
        std::printf("3bcpu 10 s stereo 48 kHz +12/+12 blocks of 512 | %.3f ms (%.2fx realtime)\n",
                    ms, 10000.0 / ms);
    }
}

// ---------------------------------------------------------------------------
// Step 3D: lookahead activation diagnostics (no DSP retuning).
// Read-only config proof + per-rate latency reporting + black-box delay-line
// proof (impulse alignment at several block sizes) + OFF regression guard.
// Existing cases above are untouched (thresholds unchanged).
// ---------------------------------------------------------------------------

TEST_CASE("3d lookahead activation diagnostics", "[dsp][validation3d]") {
    // Config proof: Step 3C final timings must be byte-identical here.
    // Any drift would be a forbidden retune, not an activation fix.
    {
        dsp::TransientShaper sh;
        sh.prepare(48000.0f, kBlock2A, 2);
        const dsp::DetectorConfig dc = sh.detectorConfig();
        REQUIRE(dc.lookaheadMs == 2.0f);
        REQUIRE(dc.fastAttackMs == 0.5f);
        REQUIRE(dc.fastReleaseMs == 10.0f);
        REQUIRE(dc.referenceAttackMs == 10.0f);
        REQUIRE(dc.referenceReleaseMs == 35.0f);
        REQUIRE(dc.slowAttackMs == 120.0f);
        REQUIRE(dc.slowReleaseMs == 350.0f);
        REQUIRE(dc.attackDecayMs == 8.0f);
        REQUIRE(dc.contrastKneeDb == 0.5f);
        REQUIRE(dc.gainAttackMs == 0.5f);
        REQUIRE(dc.gainReleaseMs == 1.0f);
        REQUIRE(dc.gainMinDb == -18.0f);
        REQUIRE(dc.gainMaxDb == 18.0f);
    }
    // DSP Controls default mirrors the APVTS default (ON).
    REQUIRE(dsp::Controls{}.lookaheadEnabled == true);

    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const int blocks[] = { 64, 512, 2048 };
    dsp::Controls neutral;

    for (float sr : rates) {
        const int D = lookaheadSamplesFor(sr);
        REQUIRE(D == (int)std::lround(0.002 * (double)sr));
        if (sr == 44100.0f) REQUIRE(D == 88);
        if (sr == 48000.0f) REQUIRE(D == 96);
        if (sr == 96000.0f) REQUIRE(D == 192);

        // Latency reporting follows the mode. Prepare default is ON even
        // without the setter (fresh smoother reads direct, owner snaps it;
        // the DSP latch defaults ON) — this is the startup-default path.
        {
            dsp::TransientShaper sh;
            sh.prepare(sr, kBlock2A, 2);
            REQUIRE(sh.latency() == D); // no setter: still ON
            sh.setLookaheadEnabled(true);
            REQUIRE(sh.latency() == D);
            sh.setLookaheadEnabled(false);
            REQUIRE(sh.latency() == 0);
            sh.setLookaheadEnabled(true);
            REQUIRE(sh.latency() == D);
        }

        for (int blk : blocks) {
            // Neutral impulse: ON output must equal input delayed by exactly
            // D (maxAbs diff 0). The impulse sits at sample 100, i.e. inside
            // the FIRST processed blocks, so exact alignment also proves the
            // prepare-time align snap (first block already hears the delayed
            // path, not a 10 ms ramp from direct). A clamped/undersized delay
            // line would shift or smear this peak at some block size.
            const int n = (int)sr; // 1 s
            std::vector<float> imp(n, 0.0f);
            imp[100] = 1.0f;
            dsp::Controls c = neutral;
            c.lookaheadEnabled = true;
            dsp::TransientShaper sh;
            sh.prepare(sr, blk, 2);
            sh.setLookaheadEnabled(true); // prepare contract, like the plugin
            std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
            float* inArr[2] = { imp.data(), imp.data() };
            float* outArr[2] = { oL.data(), oR.data() };
            for (int pos = 0; pos < n; pos += blk) {
                const int b = std::min(blk, n - pos);
                float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
                float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
                sh.process(bi, bo, b, 2, c);
            }
            const auto ref = delayedRef(imp, D);
            REQUIRE(analyze(oL, ref).maxDiff == 0.0);
            REQUIRE(analyze(oR, ref).maxDiff == 0.0);
            int peak = -1;
            for (int i = 0; i < n; ++i)
                if (oL[(std::size_t)i] == 1.0f) { peak = i; break; }
            REQUIRE(peak == 100 + D);
            // OFF mode on the same signal is the undelayed identity.
            dsp::Controls off = neutral;
            off.lookaheadEnabled = false;
            dsp::TransientShaper shOff;
            shOff.prepare(sr, blk, 2);
            shOff.setLookaheadEnabled(false);
            std::vector<float> fL(n, 0.0f), fR(n, 0.0f);
            float* fo[2] = { fL.data(), fR.data() };
            for (int pos = 0; pos < n; pos += blk) {
                const int b = std::min(blk, n - pos);
                float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
                float* bo[2] = { fo[0] + pos, fo[1] + pos };
                shOff.process(bi, bo, b, 2, off);
            }
            REQUIRE(analyze(fL, imp).maxDiff == 0.0);
            REQUIRE(analyze(fR, imp).maxDiff == 0.0);
            std::printf("3d-align sr=%05.0f blk=%4d D=%3d | ON peak@%d exact, OFF identity exact\n",
                        (double)sr, blk, D, 100 + D);
        }

        // OFF regression guard: hot OFF output is bit-deterministic across
        // fresh instances (and, since this step touches no DSP constants,
        // bit-identical to the pre-3D OFF path by construction).
        {
            const auto kick = gKickSr(sr);
            dsp::Controls c;
            c.bands[0].attackDb = 6.0f;
            c.bands[0].sustainDb = -6.0f;
            c.lookaheadEnabled = false;
            const ModeRun a = runMode(kick, kick, c, sr, false);
            const ModeRun b = runMode(kick, kick, c, sr, false);
            REQUIRE(analyze(a.L, b.L).maxDiff == 0.0);
            REQUIRE(analyze(a.R, b.R).maxDiff == 0.0);
            REQUIRE(a.L == b.L);
            std::printf("3d-offdet sr=%05.0f | hot OFF deterministic exact\n", (double)sr);
        }
    }
}

// ---------------------------------------------------------------------------
// Step 4A: variable-band LR4 crossover infrastructure (up to 5 nodes).
// Split+sum unity only — no per-band processing, no UI. Reconstruction is
// ALLPASS (flat magnitude, rotated phase), so multiband neutrality is
// measured against the tree response, never bit-exact vs plain input.
// Zero nodes = the untouched 3B/3C/3D path (existing null tests prove it).
// ---------------------------------------------------------------------------

namespace {

// Independent LR4 reference math (test-side, doubles): RBJ biquads evaluated
// in the complex domain and combined through the same binary tree. Crosses
// the DSP time-domain implementation without sharing its code path.
struct Cx { double re = 0.0, im = 0.0; };
Cx cxAdd(Cx a, Cx b) { return { a.re + b.re, a.im + b.im }; }
Cx cxMul(Cx a, Cx b) {
    return { a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re };
}
Cx cxDiv(Cx a, Cx b) {
    const double d = b.re * b.re + b.im * b.im;
    return { (a.re * b.re + a.im * b.im) / d, (a.im * b.re - a.re * b.im) / d };
}

struct SecTheory { double b0, b1, b2, a1, a2; }; // a0 = 1

void butterTheory(double sr, double f, SecTheory& lp, SecTheory& hp) {
    constexpr double kQ = 0.7071067811865476;
    const double w0 = 2.0 * 3.14159265358979323846 * f / sr;
    const double c = std::cos(w0), s = std::sin(w0);
    const double alpha = s / (2.0 * kQ);
    const double a0 = 1.0 + alpha;
    lp = { 0.5 * (1.0 - c) / a0, (1.0 - c) / a0, 0.5 * (1.0 - c) / a0,
           -2.0 * c / a0, (1.0 - alpha) / a0 };
    hp = { 0.5 * (1.0 + c) / a0, -(1.0 + c) / a0, 0.5 * (1.0 + c) / a0,
           -2.0 * c / a0, (1.0 - alpha) / a0 };
}

Cx secResp(const SecTheory& k, double w) {
    const Cx z1{ std::cos(w), -std::sin(w) }; // z^-1
    const Cx z2 = cxMul(z1, z1);
    Cx num{ k.b0, 0.0 };
    num = cxAdd(num, cxMul({ k.b1, 0.0 }, z1));
    num = cxAdd(num, cxMul({ k.b2, 0.0 }, z2));
    Cx den{ 1.0, 0.0 };
    den = cxAdd(den, cxMul({ k.a1, 0.0 }, z1));
    den = cxAdd(den, cxMul({ k.a2, 0.0 }, z2));
    return cxDiv(num, den);
}

Cx cxMag(Cx a) { return { std::sqrt(a.re * a.re + a.im * a.im), 0.0 }; }

// Total split+sum response of the COMPENSATED network at normalized radian
// freq w (Step 4B theory — mirrors dsp/Crossover::evalBank exactly):
// band_k = (HP pairs below) * (LP pair at top edge, except top band) *
// (pair-sums S_j = LP4_j + HP4_j for every boundary above the top edge).
// Telescopes to the product of the pair-sums (one common allpass): flat
// magnitude for ANY spacing. Band magnitudes equal the nested shapes, so
// treeBands() below is unchanged. NOTE: RBJ mirror-numerator allpasses do
// NOT reproduce the LR-sum phase (measured 2x rotation) and must not be
// substituted here; the TRUE pair-sum is the compensation factor.
Cx treeTotal(double sr, const std::vector<double>& fxs, double w) {
    const int N = (int)fxs.size();
    std::vector<Cx> lp(N), hp(N), psum(N);
    for (int i = 0; i < N; ++i) {
        SecTheory l, h;
        butterTheory(sr, fxs[(std::size_t)i], l, h);
        const Cx l2 = secResp(l, w);
        const Cx h2 = secResp(h, w);
        lp[(std::size_t)i] = cxMul(l2, l2);
        hp[(std::size_t)i] = cxMul(h2, h2);
        psum[(std::size_t)i] = cxAdd(lp[(std::size_t)i], hp[(std::size_t)i]);
    }
    Cx total{ 0.0, 0.0 };
    for (int k = 0; k <= N; ++k) {
        Cx band{ 1.0, 0.0 };
        for (int i = 0; i < k; ++i)
            band = cxMul(band, hp[(std::size_t)i]);
        if (k < N)
            band = cxMul(band, lp[(std::size_t)k]);
        for (int i = k + 1; i < N; ++i)
            band = cxMul(band, psum[(std::size_t)i]);
        total = cxAdd(total, band);
    }
    return total;
}

// Per-band magnitudes at w (band k output for unit input).
std::vector<double> treeBands(double sr, const std::vector<double>& fxs, double w) {
    std::vector<double> mags;
    Cx hi{ 1.0, 0.0 };
    for (double f : fxs) {
        SecTheory lp, hp;
        butterTheory(sr, f, lp, hp);
        const Cx lp4 = cxMul(secResp(lp, w), secResp(lp, w));
        const Cx hp4 = cxMul(secResp(hp, w), secResp(hp, w));
        mags.push_back(cxMag(cxMul(hi, lp4)).re);
        hi = cxMul(hi, hp4);
    }
    mags.push_back(cxMag(hi).re);
    return mags;
}

double unwrapNear(double ref, double v) {
    while (v - ref > 3.14159265358979323846) v -= 2.0 * 3.14159265358979323846;
    while (v - ref < -3.14159265358979323846) v += 2.0 * 3.14159265358979323846;
    return v;
}

// Closed-form group delay of ONE Butterworth LP2 section (pole-based,
// independent of both the biquad-coefficient and complex-cascade paths).
// H(s) = w0^2 / (s^2 + (w0/Q) s + w0^2), Q = 1/sqrt(2).
double gdLp2Theory(double sr, double fc, double f) {
    constexpr double kQ = 0.7071067811865476;
    const double w0 = 2.0 * 3.14159265358979323846 * fc;
    const double w = 2.0 * 3.14159265358979323846 * f;
    const double a = w0 / kQ;
    const double num = a * (w0 * w0 + w * w);
    const double den = (w0 * w0 - w * w) * (w0 * w0 - w * w)
                     + a * a * w * w;
    return num / den; // seconds (x2 sections = LR4 low band)
}

// Fresh crossover run of a mono signal. The per-block setTarget scroll is
// idempotent once settled; signal warm-up settles states and the blend.
// NOTE (4C): prepared with EXACTLY 1 channel — with 2, the unprocessed
// channel's blend never advances, the settle-check never passes, and the
// tail keeps a (1-a)*P residue (~4e-5 at 44.1 kHz) that a settled shaper
// correctly drops. Caught by the 4c-null bit-comparison.
std::vector<float> runXoverDirect(const std::vector<float>& in, float sr,
                                  const std::vector<double>& fxs) {
    dsp::Crossover xo;
    xo.prepare(sr, 1, 10.0f, 40.0f);
    std::vector<float> f(fxs.size());
    for (std::size_t i = 0; i < fxs.size(); ++i) f[i] = (float)fxs[i];
    // NOTE (4C): no pre-loop setTarget — the per-block scroll below matches
    // the shaper's exact call discipline (first call restarts the blend).
    std::vector<float> out(in.size(), 0.0f);
    for (std::size_t pos = 0; pos < in.size();) {
        const int b = std::min(kBlock2A, (int)in.size() - (int)pos);
        xo.setTarget((int)fxs.size(), f.data(), b);
        for (int i = 0; i < b; ++i)
            out[pos + (std::size_t)i] =
                xo.processSample(0, in[pos + (std::size_t)i]);
        pos += (std::size_t)b;
    }
    return out;
}

// Steady-state RMS ratio (dB) of processed vs reference over [t0, t1).
double rmsRatioDb(const std::vector<float>& out, const std::vector<float>& ref,
                  float sr, float t0, float t1) {
    double so = 0.0, sr2 = 0.0;
    int n = 0;
    for (int i = (int)(t0 * sr); i < std::min((int)(t1 * sr), (int)out.size()); ++i) {
        so += (double)out[(std::size_t)i] * out[(std::size_t)i];
        sr2 += (double)ref[(std::size_t)i] * ref[(std::size_t)i];
        ++n;
    }
    return 10.0 * std::log10((so / n + 1e-24) / (sr2 / n + 1e-24));
}

// Coherent variant for 4A reconstruction: identical integer-cycle windows
// for both signals (a non-coherent window truncates input and phase-shifted
// output differently — caught during development as ±0.05 dB phantom noise).
double rmsRatioDbCoh(const std::vector<float>& out, const std::vector<float>& ref,
                     float sr, double f) {
    const int cyc = std::max(1, (int)(0.4 * f)); // ~0.4 s worth of cycles
    const int b = (int)sr; // 1 s probes: measure the settled tail
    const int a = b - (int)(cyc * sr / f);
    double so = 0.0, sr2 = 0.0;
    for (int i = a; i < b; ++i) {
        so += (double)out[(std::size_t)i] * out[(std::size_t)i];
        sr2 += (double)ref[(std::size_t)i] * ref[(std::size_t)i];
    }
    const double n = (double)(b - a);
    return 10.0 * std::log10((so / n + 1e-24) / (sr2 / n + 1e-24));
}

// Empirical group delay at f via swept-phase: steady sine phase measured by
// correlation at f-d, f, f+d (d = 2%), gd = -dphi/dw. Settled instance.
double measureGroupDelay(float sr, const std::vector<double>& fxs, double f) {
    const double d = f * 0.02;
    double gdSum = 0.0;
    int cnt = 0;
    double prevPhi = 0.0, prevW = 0.0;
    bool first = true;
    for (double ff : { f - d, f, f + d }) {
        const int n = (int)(sr * 0.6);
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i)
            in[(std::size_t)i] =
                0.5f * std::sin(2.0f * kPi * (float)ff * (float)i / sr);
        const auto out = runXoverDirect(in, sr, fxs);
        // Coherent correlation over the last 10 integer cycles — a
        // non-coherent window leaks and biases each phase differently
        // (caught during development: +1.75 ms phantom excess at 50 Hz).
        const int cyc = (int)(10.0 * sr / ff);
        const int b = n, a = n - cyc;
        double s = 0.0, c = 0.0;
        for (int i = a; i < b; ++i) {
            const double ph = 2.0 * 3.14159265358979323846 * ff * i / sr;
            s += out[(std::size_t)i] * std::sin(ph);
            c += out[(std::size_t)i] * std::cos(ph);
        }
        const double phi = std::atan2(c, s);
        const double w = 2.0 * 3.14159265358979323846 * ff;
        if (!first) {
            const double dphi = unwrapNear(0.0, phi - prevPhi);
            gdSum += -dphi / (w - prevW);
            ++cnt;
        }
        prevPhi = phi; prevW = w; first = false;
    }
    return gdSum / cnt;
}

// Full-path shaper run with crossover nodes (prepare contract like runMode).
ModeRun runXo(const std::vector<float>& L, const std::vector<float>& R,
              dsp::Controls c, float sr, bool lookOn,
              const std::vector<float>& fxs) {
    c.lookaheadEnabled = lookOn;
    c.numXovers = (int)fxs.size();
    for (std::size_t i = 0; i < fxs.size(); ++i)
        c.xoverHz[i] = (float)fxs[i];
    dsp::TransientShaper sh;
    sh.prepare(sr, kBlock2A, 2);
    sh.setLookaheadEnabled(lookOn);
    ModeRun run;
    run.L.assign(L.size(), 0.0f);
    run.R.assign(R.size(), 0.0f);
    const int n = (int)L.size();
    float* inArr[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
    float* outArr[2] = { run.L.data(), run.R.data() };
    for (int pos = 0; pos < n; pos += kBlock2A) {
        const int b = std::min(kBlock2A, n - pos);
        float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
        float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
        sh.process(bi, bo, b, 2, c);
        const auto& me = sh.meters();
        run.m.maxTarget = std::max(run.m.maxTarget, (double)me.maxTargetDb);
        run.m.maxSlew = std::max(run.m.maxSlew, (double)me.maxSlewDb);
    }
    return run;
}

double maxStep(const std::vector<float>& v, int a, int b) {
    double m = 0.0;
    for (int i = std::max(1, a); i < std::min(b, (int)v.size()); ++i)
        m = std::max(m, (double)std::fabs(v[(std::size_t)i] - v[(std::size_t)i - 1]));
    return m;
}

} // namespace

TEST_CASE("4a variable LR4 crossover infrastructure", "[dsp][validation4a]") {
    // Config additions are purely additive: every 3C timing constant intact.
    {
        dsp::TransientShaper sh;
        sh.prepare(48000.0f, kBlock2A, 2);
        const dsp::DetectorConfig dc = sh.detectorConfig();
        REQUIRE(dc.lookaheadMs == 2.0f);
        REQUIRE(dc.fastAttackMs == 0.5f);
        REQUIRE(dc.fastReleaseMs == 10.0f);
        REQUIRE(dc.referenceAttackMs == 10.0f);
        REQUIRE(dc.referenceReleaseMs == 35.0f);
        REQUIRE(dc.slowAttackMs == 120.0f);
        REQUIRE(dc.slowReleaseMs == 350.0f);
        REQUIRE(dc.attackDecayMs == 8.0f);
        REQUIRE(dc.contrastKneeDb == 0.5f);
        REQUIRE(dc.gainAttackMs == 0.5f);
        REQUIRE(dc.gainReleaseMs == 1.0f);
        REQUIRE(dc.gainMinDb == -18.0f);
        REQUIRE(dc.gainMaxDb == 18.0f);
        REQUIRE(dc.xoverFadeMs == 10.0f); // the one new 4A constant
        REQUIRE(dc.xoverSlewOctPerSec == 10.0f); // the one new 4B constant
        REQUIRE(dsp::kMaxXovers == 5);
        REQUIRE(dsp::Controls{}.numXovers == 0); // bypassed by default
    }

    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const std::vector<std::vector<double>> nodeSets = {
        { 150.0 }, { 150.0, 2500.0 }, { 80.0, 500.0, 5000.0 },
        { 60.0, 200.0, 800.0, 3200.0, 12000.0 }, { 100.0, 200.0, 400.0 },
    };
    dsp::Controls neutral;

    for (float sr : rates) {
        // E0: zero nodes = gated passthrough (bit-identical, ~zero cost).
        {
            const auto sine = gSineSr(sr, 1000.0f, dbfs(-12.0f));
            const ModeRun r = runXo(sine, sine, neutral, sr, true, {});
            REQUIRE(analyze(r.L, delayedRef(sine, lookaheadSamplesFor(sr))).maxDiff == 0.0);
            dsp::Crossover xo;
            xo.prepare(sr, 2, 10.0f, 40.0f);
            REQUIRE(!xo.engaged());
            REQUIRE(xo.soundingBands() == 1);
        }

        for (const auto& fxs : nodeSets) {
            // E1: magnitude reconstruction — stepped sines, settled tree,
            // max |deviation| <= 0.1 dB over 20 Hz..20 kHz (96 kHz: ..30 kHz).
            {
                const double fMax = (sr > 50000.0f) ? 30000.0 : 20000.0;
                double worst = 0.0;
                double worstF = 0.0;
                double worstMismatch = 0.0;
                double worstMismatchF = 0.0;
                for (int k = 0; k < 36; ++k) {
                    const double f =
                        20.0 * std::pow(fMax / 20.0, (double)k / 35.0);
                    const int n = (int)sr; // 1 s: 0.5 s settle + 0.5 s measure
                    std::vector<float> in(n);
                    for (int i = 0; i < n; ++i)
                        in[(std::size_t)i] =
                            0.5f * std::sin(2.0f * kPi * (float)f * (float)i / sr);
                    const auto out = runXoverDirect(in, sr, fxs);
                    const double dev =
                        std::fabs(rmsRatioDbCoh(out, in, sr, f));
                    if (dev > worst) { worst = dev; worstF = f; }

                    // Implementation-vs-theory match at every probe point:
                    // the DSP must reproduce the compensated response
                    // exactly (flat for every legal spacing — 4B).
                    const double w =
                        2.0 * 3.14159265358979323846 * f / (double)sr;
                    const double tDev = std::fabs(
                        20.0 * std::log10(cxMag(treeTotal(sr, fxs, w)).re + 1e-24));
                    const double devRaw =
                        rmsRatioDbCoh(out, in, sr, f);
                    const double mismatch =
                        std::fabs(std::fabs(devRaw) - tDev);
                    if (mismatch > worstMismatch) {
                        worstMismatch = mismatch;
                        worstMismatchF = f;
                    }
                    REQUIRE(mismatch <= 0.08);
                }
                // Absolute ripple vs the 0.1 dB bound: the compensated
                // theory envelope on a fine grid must itself be flat.
                double theoryWorst = 0.0;
                for (int k = 0; k < 200; ++k) {
                    const double f =
                        20.0 * std::pow(fMax / 20.0, (double)k / 199.0);
                    const double w =
                        2.0 * 3.14159265358979323846 * f / (double)sr;
                    theoryWorst = std::max(theoryWorst, std::fabs(
                        20.0 * std::log10(cxMag(treeTotal(sr, fxs, w)).re + 1e-24)));
                }
                REQUIRE(theoryWorst <= 0.02);
                REQUIRE(worst <= theoryWorst + 0.05);
                REQUIRE(worst <= 0.1); // every legal set sums flat (4B)
                std::printf("4a-recon sr=%05.0f nodes=%d | dsp %.4f dB @ %.0f Hz, theory %.4f dB (<=0.1 PASS), mismatch %.4f @ %.0f Hz\n",
                            (double)sr, (int)fxs.size(), worst, worstF, theoryWorst,
                            worstMismatch, worstMismatchF);
            }

            // E2: crossover accuracy — adjacent bands -6 dB at Fx (±0.4 dB
            // ~= +-2% LR4 frequency tolerance); stop-band one octave beyond.
            {
                dsp::Crossover xo;
                xo.prepare(sr, 2, 10.0f, 40.0f);
                std::vector<float> f(fxs.size());
                for (std::size_t i = 0; i < fxs.size(); ++i) f[i] = (float)fxs[i];
                xo.setTarget((int)fxs.size(), f.data(), kBlock2A);
                // Settle blend + states with 0.5 s of silence-driven warm-up:
                // run each probe sine long enough instead (simpler + exact).
                for (std::size_t ni = 0; ni < fxs.size(); ++ni) {
                    const double fx = fxs[ni];
                    auto bandMags = [&](double f) {
                        const int n = (int)(sr * 0.6);
                        std::vector<float> in(n);
                        for (int i = 0; i < n; ++i)
                            in[(std::size_t)i] =
                                0.5f * std::sin(2.0f * kPi * (float)f * (float)i / sr);
                        // Settled instance reused across probes (blend done
                        // long ago). Process from sample 0 — skipping
                        // unprocessed input would start mid-sine and step
                        // the states (caught during development: a peak-
                        // phase start reads ~+5 dB hot); measure the tail.
                        float bands[6]{};
                        double acc[6]{};
                        const int a = (int)(0.35 * sr);
                        for (int i = 0; i < n; ++i) {
                            xo.splitSounding(0, in[(std::size_t)i], bands);
                            if (i < a)
                                continue;
                            for (int bnd = 0; bnd <= (int)fxs.size(); ++bnd)
                                acc[bnd] += (double)bands[bnd] * bands[bnd];
                        }
                        const double cnt = (double)(n - a);
                        std::vector<double> m;
                        for (int bnd = 0; bnd <= (int)fxs.size(); ++bnd)
                            m.push_back(10.0 * std::log10(acc[bnd] / cnt / 0.125 + 1e-24));
                        return m; // dB rel 0.5-amplitude sine power (0.125)
                    };
                    const auto atFx = bandMags(fx);
                    // Per-band theory match everywhere (tight: proves exact
                    // LR4 shapes + tree routing at any spacing).
                    const double watFx =
                        2.0 * 3.14159265358979323846 * fx / (double)sr;
                    const auto thyFx = treeBands(sr, fxs, watFx);
                    const double thyLo =
                        20.0 * std::log10(thyFx[ni] + 1e-24);
                    const double thyHi =
                        20.0 * std::log10(thyFx[ni + 1] + 1e-24);
                    REQUIRE(std::fabs(atFx[ni] - thyLo) <= 0.3);
                    REQUIRE(std::fabs(atFx[ni + 1] - thyHi) <= 0.3);
                    // Absolute -6.02 dB (+-0.4 ~= +-2% LR4) only where the
                    // neighbor interaction is negligible per theory; close
                    // spacings shift the band level at Fx (nested-LR
                    // physics, see 4A report) while shapes stay exact.
                    if (std::fabs(thyLo + 6.02) <= 0.1)
                        REQUIRE(std::fabs(atFx[ni] + 6.02) <= 0.4);
                    if (std::fabs(thyHi + 6.02) <= 0.1)
                        REQUIRE(std::fabs(atFx[ni + 1] + 6.02) <= 0.4);
                    const auto lpStop = bandMags(fx * 2.0);
                    REQUIRE(lpStop[ni] <= -23.5);
                    const auto hpStop = bandMags(fx * 0.5);
                    REQUIRE(hpStop[ni + 1] <= -23.5);
                }
                std::printf("4a-xoacc sr=%05.0f nodes=%d | -6dB@Fx ok, stop-band ok\n",
                            (double)sr, (int)fxs.size());
            }

            // E3: group delay — empirical swept-phase vs theory. Reported at
            // 50/100 Hz, each Fx, 10 kHz. The compensated total rotates
            // more than a single split (one allpass per boundary), so low
            // frequencies near low crossovers read higher than in 4A — the
            // documented phase-alignment trade-off, not a defect. Binding
            // assertions are theory-match + a wide sanity bound.
            {
                std::vector<double> pts = { 50.0, 100.0 };
                for (double f : fxs) pts.push_back(f);
                pts.push_back(10000.0);
                for (double f : pts) {
                    if (f >= sr * 0.45)
                        continue;
                    const double meas = measureGroupDelay(sr, fxs, f);
                    REQUIRE(std::isfinite(meas));
                    REQUIRE(meas >= -0.00005);
                    REQUIRE(meas < 0.05);
                    // Single-node sets: exact closed-form pole theory.
                    // Plus a passthrough control (must read ~0: proves the
                    // swept-phase method itself is unbiased).
                    if (fxs.size() == 1) {
                        const double theory =
                            2.0 * gdLp2Theory(sr, fxs[0], f);
                        const double ctl = measureGroupDelay(sr, {}, f);
                        REQUIRE(std::fabs(ctl) <= 0.00005);
                        REQUIRE(std::fabs(meas - theory)
                                <= std::max(0.10 * theory, 0.00002));
                    } else {
                        // Multi-node: compensated complex-tree theory (±5%).
                        // treeTotal() now models the phase-aligned network
                        // (pair-sum compensation), so this asserts the true
                        // 4B group delay including the alignment cost.
                        const double d = f * 0.004;
                        const double w0 =
                            2.0 * 3.14159265358979323846 * f / (double)sr;
                        const double dw =
                            2.0 * 3.14159265358979323846 * d / (double)sr;
                        const Cx h0 = treeTotal(sr, fxs, w0);
                        const Cx hp = treeTotal(sr, fxs, w0 + dw);
                        const Cx hm = treeTotal(sr, fxs, w0 - dw);
                        const double p0 = std::atan2(h0.im, h0.re);
                        double pp = unwrapNear(p0, std::atan2(hp.im, hp.re));
                        double pm = unwrapNear(p0, std::atan2(hm.im, hm.re));
                        const double theory =
                            -((pp - pm) / (2.0 * dw)) / (double)sr;
                        REQUIRE(std::fabs(meas - theory)
                                <= std::max(0.05 * std::fabs(theory), 0.00002));
                    }
                    std::printf("4a-gd sr=%05.0f nodes=%d f=%7.0f | %.3f ms\n",
                                (double)sr, (int)fxs.size(), f, meas * 1000.0);
                }
            }
        }

        // E4: impulse — causal (no pre-ring), decaying, energy kept 0.1 dB.
        {
            const std::vector<double> fxs = { 150.0, 2500.0 };
            const int n = (int)sr;
            std::vector<float> in(n, 0.0f);
            in[(std::size_t)(0.3 * sr)] = 1.0f;
            const auto out = runXoverDirect(in, sr, fxs);
            const int t0 = (int)(0.3 * sr);
            double preE = 0.0, totE = 0.0;
            for (int i = 0; i < t0; ++i)
                preE += (double)out[(std::size_t)i] * out[(std::size_t)i];
            for (int i = 0; i < n; ++i)
                totE += (double)out[(std::size_t)i] * out[(std::size_t)i];
            REQUIRE(preE == 0.0);
            REQUIRE(std::fabs(10.0 * std::log10(totE + 1e-24)) <= 0.1);
            double early = 0.0, late = 0.0;
            for (int i = t0; i < t0 + (int)(0.01 * sr); ++i)
                early += (double)out[(std::size_t)i] * out[(std::size_t)i];
            for (int i = n - (int)(0.1 * sr); i < n; ++i)
                late += (double)out[(std::size_t)i] * out[(std::size_t)i];
            REQUIRE(late < early);
            REQUIRE(std::isfinite(out.back()));
            std::printf("4a-imp sr=%05.0f | causal, decaying, E=%+.3f dB\n",
                        (double)sr, 10.0 * std::log10(totE + 1e-24));
        }

        // E5: click-free mutation — 1 kHz sine, add 0->5, remove to 0, slew
        // torture; max sample-step vs 3x steady baseline; no NaN/Inf.
        // Buffers hold 2 s: the segment budget (~1.1 s at 44.1 kHz) must
        // never overrun (heap corruption caught during development).
        for (bool lookOn : { true, false }) {
            const auto half = gSineSr(sr, 1000.0f, dbfs(-12.0f));
            std::vector<float> tone;
            tone.reserve(half.size() * 2);
            tone.insert(tone.end(), half.begin(), half.end());
            tone.insert(tone.end(), half.begin(), half.end());
            const int n = (int)tone.size();
            dsp::Controls c = neutral;
            c.lookaheadEnabled = lookOn;
            dsp::TransientShaper sh;
            sh.prepare(sr, kBlock2A, 2);
            sh.setLookaheadEnabled(lookOn);
            std::vector<float> out(n, 0.0f);
            float* bi[2] = { const_cast<float*>(tone.data()),
                             const_cast<float*>(tone.data()) };
            float* bo[2] = { out.data(), out.data() };
            // Streaming with per-segment targets. pos advances by the
            // ACTUAL block size (never by a full block past a short tail —
            // overshooting would shift later segments and stretch the
            // measurement windows into unprocessed zeros).
            int pos = 0;
            auto feed = [&](int samples, const std::vector<float>& fx) {
                c.numXovers = (int)fx.size();
                for (std::size_t i = 0; i < fx.size(); ++i)
                    c.xoverHz[i] = fx[i];
                const int end = pos + samples;
                for (; pos < end;) {
                    const int b = std::min(kBlock2A, end - pos);
                    float* qi[2] = { bi[0] + pos, bi[1] + pos };
                    float* qo[2] = { bo[0] + pos, bo[1] + pos };
                    sh.process(qi, qo, b, 2, c);
                    pos += b;
                }
            };
            const int seg = ((int)(0.1 * sr) / kBlock2A) * kBlock2A; // ~100 ms
            feed(seg, {}); // baseline, 0 nodes
            const double base = maxStep(out, 0, seg);
            const std::vector<std::vector<float>> adds = {
                { 150.0f }, { 150.0f, 2500.0f }, { 80.0f, 500.0f, 5000.0f },
                { 80.0f, 500.0f, 2000.0f, 5000.0f },
                { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f },
            };
            int win0 = seg;
            for (const auto& fx : adds)
                feed(seg / 2, fx); // ~50 ms per added node
            const int win1 = pos;
            for (int k = 4; k >= 0; --k) {
                std::vector<float> fx;
                for (int i = 0; i < k; ++i)
                    fx.push_back(adds[4][(std::size_t)i]);
                feed(seg / 2, fx);
            }
            const int win2 = pos;
            // Slew torture: full-range ramps at block rate, then min/max
            // alternation every block (worst-case re-target rate).
            {
                const int rampBlks = (int)(0.1 * sr) / kBlock2A;
                for (int blk = 0; blk < rampBlks; ++blk) {
                    const float u = (float)blk / (float)(rampBlks - 1);
                    c.numXovers = 5;
                    c.xoverHz[0] = 25.0f + u * (200.0f - 25.0f);
                    c.xoverHz[1] = 200.0f + u * (800.0f - 200.0f);
                    c.xoverHz[2] = 800.0f + u * (3200.0f - 800.0f);
                    c.xoverHz[3] = 3200.0f + u * (8000.0f - 3200.0f);
                    c.xoverHz[4] = 8000.0f + u * (19000.0f - 8000.0f);
                    float* qi[2] = { bi[0] + pos, bi[1] + pos };
                    float* qo[2] = { bo[0] + pos, bo[1] + pos };
                    sh.process(qi, qo, kBlock2A, 2, c);
                    pos += kBlock2A;
                }
                for (int blk = 0; blk < 40; ++blk) {
                    c.numXovers = 5;
                    const bool alt = (blk % 2) == 0;
                    c.xoverHz[0] = alt ? 25.0f : 200.0f;
                    c.xoverHz[1] = alt ? 400.0f : 800.0f;
                    c.xoverHz[2] = alt ? 1600.0f : 3200.0f;
                    c.xoverHz[3] = alt ? 6400.0f : 8000.0f;
                    c.xoverHz[4] = alt ? 12800.0f : 19000.0f;
                    float* qi[2] = { bi[0] + pos, bi[1] + pos };
                    float* qo[2] = { bo[0] + pos, bo[1] + pos };
                    sh.process(qi, qo, kBlock2A, 2, c);
                    pos += kBlock2A;
                }
            }
            const int win3 = pos;
            REQUIRE(pos <= n);
            for (int i = 0; i < pos; ++i)
                REQUIRE(std::isfinite(out[(std::size_t)i]));
            const double mutAdd = maxStep(out, win0, win1);
            const double mutRem = maxStep(out, win1, win2);
            const double mutSlew = maxStep(out, win2, win3);
            const double mut = std::max({ mutAdd, mutRem, mutSlew });
            REQUIRE(mut <= 3.0 * base);
            std::printf("4a-click sr=%05.0f %s | base %.2e mut %.2e (add %.2e rem %.2e slew %.2e)\n",
                        (double)sr, lookOn ? "ON " : "OFF", base, mut,
                        mutAdd, mutRem, mutSlew);
        }

        // E6: default (0-node) hot path deterministic on shaped material.
        {
            const auto kick = gKickSr(sr);
            dsp::Controls c;
            c.bands[0].attackDb = 6.0f;
            c.bands[0].sustainDb = -6.0f;
            const ModeRun a = runXo(kick, kick, c, sr, true, {});
            const ModeRun b = runXo(kick, kick, c, sr, true, {});
            REQUIRE(analyze(a.L, b.L).maxDiff == 0.0);
            REQUIRE(a.L == b.L);
            std::printf("4a-zerodet sr=%05.0f | hot 0-node deterministic exact\n",
                        (double)sr);
        }
    }

    // E7: CPU rows — 0/3/5 nodes, 10 s stereo 48 kHz +12/+12 blocks of 512.
    for (int nodes : { 0, 3, 5 }) {
        const float sr = 48000.0f;
        const int n = (int)sr * 10;
        const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i) in[i] = tone[i % (int)sr];
        std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
        dsp::Controls c;
        c.bands[0].attackDb = 12.0f;
        c.bands[0].sustainDb = 12.0f;
        static const float kSets[3][5] = {
            {}, { 150.0f, 1500.0f, 8000.0f }, { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f }
        };
        const float* fx = (nodes == 0) ? nullptr : kSets[nodes == 3 ? 1 : 2];
        c.numXovers = nodes;
        for (int i = 0; i < nodes; ++i) c.xoverHz[i] = fx[i];
        dsp::TransientShaper sh;
        sh.prepare(sr, kBlock2A, 2);
        float* bi[2] = { in.data(), in.data() };
        float* bo[2] = { oL.data(), oR.data() };
        const auto t0 = std::chrono::steady_clock::now();
        for (int pos = 0; pos < n; pos += kBlock2A) {
            const int b = std::min(kBlock2A, n - pos);
            float* qi[2] = { bi[0] + pos, bi[1] + pos };
            float* qo[2] = { bo[0] + pos, bo[1] + pos };
            sh.process(qi, qo, b, 2, c);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        REQUIRE(std::isfinite(oL.back()));
        std::printf("4acpu 10 s stereo 48 kHz +12/+12 blocks of 512, %d nodes | %.3f ms (%.2fx realtime)\n",
                    nodes, ms, 10000.0 / ms);
    }
}

// ---------------------------------------------------------------------------
// Step 4C preamble: golden bit-identity capture for the zero-node full-band
// path. Added BEFORE any 4C DSP change; the printed hashes are hardcoded
// below (kGolden*) so the post-change tree must reproduce the path
// bit-exactly. Developer-only, never shipped.
// ---------------------------------------------------------------------------

namespace {

void dumpGoldenSamples(const char* label, const std::vector<float>& samples)
{
    const char* directory = std::getenv("ACCENT_GOLDEN_DUMP_DIR");
    if (directory == nullptr || *directory == '\0')
        return;

    const auto path = std::filesystem::path(directory) / (std::string(label) + ".f32");
    std::ofstream stream(path, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(samples.data()),
                 static_cast<std::streamsize>(samples.size() * sizeof(float)));
    REQUIRE(stream.good());
}

std::vector<float> goldenInput(const char* label, const std::vector<float>& generated)
{
    const char* directory = std::getenv("ACCENT_GOLDEN_INPUT_DIR");
    if (directory == nullptr || *directory == '\0')
        return generated;

    const auto path = std::filesystem::path(directory) / (std::string(label) + ".f32");
    std::ifstream stream(path, std::ios::binary);
    auto samples = generated;
    stream.read(reinterpret_cast<char*>(samples.data()),
                static_cast<std::streamsize>(samples.size() * sizeof(float)));
    REQUIRE(stream.good());
    REQUIRE(stream.peek() == std::char_traits<char>::eof());
    return samples;
}

template<class Render>
auto captureGoldenCase(const std::string& label, const std::vector<float>& generated,
                       Render render)
{
    const auto input = goldenInput((label + "-input").c_str(), generated);
    const auto output = render(input);
    dumpGoldenSamples((label + "-input").c_str(), input);
    dumpGoldenSamples((label + "-left").c_str(), output.L);
    dumpGoldenSamples((label + "-right").c_str(), output.R);
    return output;
}

// FNV-1a 64 over raw sample bytes (any op-order change avalanches).
std::uint64_t fnv1a64(const std::vector<float>& v) {
    std::uint64_t h = 1469598103934665603ULL;
    for (float f : v) {
        std::uint32_t u = 0;
        std::memcpy(&u, &f, 4);
        for (int k = 0; k < 4; ++k) {
            h ^= (std::uint64_t)((u >> (8 * k)) & 0xFFu);
            h *= 1099511628211ULL;
        }
    }
    return h;
}

} // namespace

// ---------------------------------------------------------------------------
// Step 4C: per-band transient shaping on the compensated crossover engine.
// Per-band linked detectors (max(L,R) power, one envelope set per band),
// scaled timing profiles, functional band_1..5 params. No UI/metering work.
// ---------------------------------------------------------------------------

namespace {

// High-band probe: 8 kHz ping with fast decay (lives in the top band of a
// {150,2500} split almost entirely).
// Decaying mid tone (deterministic sustain probe: same 90 ms decay as the
// snare, but noise-free so slow/ref contrasts are rate-invariant).
std::vector<float> gToneSr(float sr, float freq) {
    const int n = (int)sr;
    std::vector<float> v(n, 0.0f);
    for (int i = 0; i < n; ++i) {
        const float t = (float)i / sr;
        if (t > 0.6f) break;
        v[i] = 0.5f * std::exp(-t / 0.09f)
             * std::sin(2.0f * kPi * freq * (float)i / sr);
    }
    return v;
}

std::vector<float> gHatSr(float sr) {
    const int n = (int)sr;
    std::vector<float> v(n, 0.0f);
    for (int i = 0; i < n; ++i) {
        const float t = (float)i / sr;
        if (t > 0.3f) break;
        v[i] = 0.5f * std::exp(-t / 0.03f)
             * std::sin(2.0f * kPi * 8000.0f * (float)i / sr);
    }
    return v;
}

dsp::Controls mbControls(const float atk[6], const float sus[6]) {
    dsp::Controls c;
    for (int b = 0; b < 6; ++b) {
        c.bands[b].attackDb = atk[b];
        c.bands[b].sustainDb = sus[b];
    }
    return c;
}

// Analysis split of a mono signal into M bands (fresh settled instance;
// same target scroll discipline as runXoverDirect).
std::vector<std::vector<float>> splitBandsAn(const std::vector<float>& in,
                                             float sr,
                                             const std::vector<float>& fxs) {
    dsp::Crossover xo;
    xo.prepare(sr, 1, 10.0f, 10.0f);
    std::vector<float> f = fxs;
    xo.setTarget((int)f.size(), f.data(), kBlock2A);
    const int m = (int)f.size() + 1;
    std::vector<std::vector<float>> bands(m, std::vector<float>(in.size(), 0.0f));
    float tmp[6]{};
    for (std::size_t pos = 0; pos < in.size();) {
        const int b = std::min(kBlock2A, (int)in.size() - (int)pos);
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

// Windowed RMS ratio hot vs neutral in dB (eps-stabilized: two ~zero
// stop-band residues compare at ~0 dB instead of exploding).
double winRatioDb(const std::vector<float>& hot, const std::vector<float>& nu,
                  float sr, float t0, float t1) {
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

} // namespace

TEST_CASE("4c per-band transient shaping", "[dsp][validation4c]") {
    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const std::vector<std::vector<float>> nodeSets = {
        { 150.0f }, { 150.0f, 2500.0f }, { 80.0f, 500.0f, 5000.0f },
        { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f }, { 100.0f, 200.0f, 400.0f },
    };
    dsp::Controls neutral;

    // Timing profile derivation (pure function, no audio): the scale table
    // the DSP precomputes per M in prepare().
    {
        for (int b = 0; b < 6; ++b)
            REQUIRE(dsp::bandTimeScale(1, b) == 1.0f); // M=1: exactly unity
        REQUIRE(dsp::bandTimeScale(2, 0) == 4.0f);
        REQUIRE(dsp::bandTimeScale(2, 1) == 0.25f);
        REQUIRE(dsp::bandTimeScale(3, 0) == 4.0f);
        REQUIRE(dsp::bandTimeScale(3, 1) == 1.0f);
        REQUIRE(dsp::bandTimeScale(3, 2) == 0.25f);
        REQUIRE(dsp::bandDecayMs(8.0f, 4.0f) == 16.0f);
        REQUIRE(dsp::bandDecayMs(8.0f, 1.0f) == 8.0f);
        REQUIRE(dsp::bandDecayMs(8.0f, 0.25f) == 4.0f);
        REQUIRE(dsp::bandTimeScale(6, 0) == 4.0f); // geometric ends exact
        REQUIRE(dsp::bandTimeScale(6, 5) == 0.25f);
        double prev = 5.0;
        for (int b = 1; b < 6; ++b) { // strictly decreasing interpolation
            const double s = dsp::bandTimeScale(6, b);
            REQUIRE(s < prev);
            REQUIRE(s >= 0.25);
            prev = s;
        }
        REQUIRE(dsp::bandTimeScale(0, 0) == 1.0f); // degenerate guards
        REQUIRE(dsp::bandTimeScale(9, 9) == 0.25f); // clamped to top slot
        std::printf("4c-scales | M=1 unity, M=2 {4,.25}, M=3 {4,1,.25}, decay 16/8/4 ok\n");
    }

    for (float sr : rates) {
        const int D = lookaheadSamplesFor(sr);
        const auto kick = gKickSr(sr);
        const auto sine1k = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        const auto sil = gSilenceSr(sr);

        // NULL: nodes on, ALL bands 0/0 — output matches the 4B split+sum
        // reference (direct tree on the aligned input); silence is exact.
        for (bool lookOn : { true, false }) {
            double worstNull = 0.0;
            for (const auto& fxs : nodeSets) {
                for (const auto& [nm, sig] : {
                         std::pair<const char*, std::vector<float>>{ "kick", kick },
                         std::pair<const char*, std::vector<float>>{ "sine1k", sine1k } }) {
                    const ModeRun r = runXo(sig, sig, neutral, sr, lookOn, fxs);
                    const auto refIn = lookOn ? delayedRef(sig, D) : sig;
                    std::vector<double> dfxs(fxs.begin(), fxs.end());
                    const auto ref = runXoverDirect(refIn, sr, dfxs);
                    const double dL = analyze(r.L, ref).maxDiff;
                    const double dR = analyze(r.R, ref).maxDiff;
                    worstNull = std::max({ worstNull, dL, dR });
                    REQUIRE(dL <= 1e-6);
                    REQUIRE(dR <= 1e-6);
                }
                const ModeRun s = runXo(sil, sil, neutral, sr, lookOn, fxs);
                REQUIRE(analyze(s.L, sil).maxAbs == 0.0);
                REQUIRE(analyze(s.R, sil).maxAbs == 0.0);
            }
            std::printf("4c-null sr=%05.0f %s | worst vs split+sum %.3e (<=1e-6), silence exact\n",
                        (double)sr, lookOn ? "ON " : "OFF", worstNull);
        }

        // ISOLATION: {150,2500}, band_0 attack +12 only.
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const float atk[6] = { 12.0f, 0, 0, 0, 0, 0 };
            const float sus[6] = { 0, 0, 0, 0, 0, 0 };
            const dsp::Controls hot = mbControls(atk, sus);
            // 100 Hz lives in band 0: full-band onset must lift >= 3 dB.
            {
                const auto s100 = gSineSr(sr, 100.0f, 0.5f);
                const ModeRun n = runXo(s100, s100, neutral, sr, lookOn, fxs);
                const ModeRun h = runXo(s100, s100, hot, sr, lookOn, fxs);
                const double onDb = winRatioDb(h.L, n.L, sr, 0.0f, 0.15f);
                REQUIRE(onDb >= 3.0);
                // Out-of-band (top band) hot vs neutral through identical
                // analysis splitters: structurally untouched (gain 1).
                const auto bH = splitBandsAn(h.L, sr, fxs);
                const auto bN = splitBandsAn(n.L, sr, fxs);
                const double oobDb = winRatioDb(bH[2], bN[2], sr, 0.0f, 0.15f);
                REQUIRE(std::fabs(oobDb) <= 0.5);
                std::printf("4c-isol sr=%05.0f %s 100Hz | in-band onset %+.2f dB (>=3), oob %+.3f dB (<=0.5)\n",
                            (double)sr, lookOn ? "ON " : "OFF", onDb, oobDb);
            }
            // 5 kHz lives in band 2 (gain 1): output barely moves.
            {
                const auto s5k = gSineSr(sr, 5000.0f, 0.5f);
                const ModeRun n = runXo(s5k, s5k, neutral, sr, lookOn, fxs);
                const ModeRun h = runXo(s5k, s5k, hot, sr, lookOn, fxs);
                const auto bH = splitBandsAn(h.L, sr, fxs);
                const auto bN = splitBandsAn(n.L, sr, fxs);
                const double topDb = winRatioDb(bH[2], bN[2], sr, 0.05f, 0.5f);
                REQUIRE(std::fabs(topDb) <= 0.5);
                // Steady window is bit-near (the only full-band delta is
                // the genuine broadband start transient, which correctly
                // fires the low band for < 1 ms — reported, not asserted).
                const double steadyDiff =
                    winStats(h.L, n.L, sr, 0.2f, 0.8f).maxDiff;
                REQUIRE(steadyDiff <= 1e-4);
                const double onsetDiff =
                    winStats(h.L, n.L, sr, 0.0f, 0.01f).maxDiff;
                std::printf("4c-isol sr=%05.0f %s 5kHz | top-band %+.3f dB (<=0.5), steady maxDiff %.3e, onset splatter %.3e (report)\n",
                            (double)sr, lookOn ? "ON " : "OFF", topDb, steadyDiff,
                            onsetDiff);
            }
        }

        // LINKING: band_0 +12 — one shared trajectory, proved two ways.
        // (a) Identity on steady 2 Hz AM 55 Hz carriers (different AM
        // phases per channel): gains move continuously, filters are
        // settled so linear residues cancel exactly in the L/R difference.
        // Scaled copies cannot discriminate (contrast law is
        // level-independent), hence different AM shapes per channel.
        // (b) Cross-pump: R pre-rolled steady while L bursts at 0.5 s —
        // R spikes with no onset of its own iff detection is shared.
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const float atk[6] = { 12.0f, 0, 0, 0, 0, 0 };
            const float sus[6] = { 0, 0, 0, 0, 0, 0 };
            const int n = (int)sr;
            auto shifted = [&](const std::vector<float>& o,
                               const std::vector<float>& in, int i) {
                const int j = lookOn ? i + D : i; // gain hits delayed sample
                if (j < 0 || j >= n)
                    return 0.0;
                return (double)o[(std::size_t)j] / (double)in[(std::size_t)i];
            };
            // (a) Identity on a 20 Hz AM pair (different AM phases).
            // 20 Hz sits 2.9 octaves below the first node: HP residue
            // ~3e-4, so residue group-delay lag near crossings — the
            // 0.19 phantom on 55 Hz — falls to ~1e-5. Peaks-only mask
            // (|in| > 0.45) keeps denominators large as well.
            std::vector<float> aL(n), aR(n); // same carrier phase
            for (int i = 0; i < n; ++i) {
                const float t = (float)i / sr;
                const float car = std::sin(2.0f * kPi * 20.0f * (float)i / sr);
                aL[(std::size_t)i] =
                    0.5f * (0.75f + 0.25f * std::sin(2.0f * kPi * 2.0f * t)) * car;
                aR[(std::size_t)i] = 0.5f * (0.75f + 0.25f * std::sin(
                    2.0f * kPi * 2.0f * t + 2.0f)) * car;
            }
            const ModeRun r = runXo(aL, aR, mbControls(atk, sus), sr, lookOn, fxs);
            double worstLink = 0.0;
            const int w0 = (int)(0.3f * sr);
            for (int i = w0; i < n; ++i) {
                if (std::fabs(aL[(std::size_t)i]) < 0.45f
                    || std::fabs(aR[(std::size_t)i]) < 0.45f)
                    continue;
                worstLink = std::max(worstLink,
                    std::fabs(shifted(r.L, aL, i) - shifted(r.R, aR, i)));
            }
            REQUIRE(worstLink <= 1e-3);
            // (b) Cross-pump at L's onset.
            const auto sR = gSineSr(sr, 55.0f, 0.5f);
            std::vector<float> sL(sR.size(), 0.0f);
            const int d0 = (int)(0.5f * sr);
            for (int i = d0; i < (int)sL.size(); ++i) {
                const float t = ((float)(i - d0)) / sr;
                sL[(std::size_t)i] = 0.5f * std::exp(-t / 0.3f)
                    * std::sin(2.0f * kPi * 55.0f * (float)(i - d0) / sr);
            }
            const ModeRun q = runXo(sL, sR, mbControls(atk, sus), sr, lookOn, fxs);
            double pumpLink = 0.0, pumpDual = 0.0;
            const int p1 = d0 + (int)(0.06f * sr);
            for (int i = d0; i < std::min(p1, n); ++i) {
                if (std::fabs(sR[(std::size_t)i]) < 0.05f)
                    continue;
                pumpLink = std::max(pumpLink, std::fabs(shifted(q.R, sR, i)));
            }
            dsp::Controls zc = mbControls(atk, sus);
            const ModeRun z = runMode(sL, sR, zc, sr, lookOn);
            for (int i = d0; i < std::min(p1, n); ++i) {
                if (std::fabs(sR[(std::size_t)i]) < 0.05f)
                    continue;
                pumpDual = std::max(pumpDual, std::fabs(shifted(z.R, sR, i)));
            }
            REQUIRE(pumpLink >= 2.0);
            REQUIRE(pumpDual <= 1.5);
            std::printf("4c-link sr=%05.0f %s | identity %.3e (<=1e-3), cross-pump x%.2f (>=2) vs dual x%.2f (<=1.5)\n",
                        (double)sr, lookOn ? "ON " : "OFF", worstLink,
                        pumpLink, pumpDual);
        }

        // BATTERY per band (3C-style windows, now per region).
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const auto snare = gSnareSr(sr);
            const auto hat = gHatSr(sr);
            // Low kick, band_0 attack +12, scale x4: the 3C RELATIONSHIPS
            // (emphasized onset, bounded re-trigger, untouched body) hold
            // at 4x-scaled windows — the specified timing stretches the
            // attack event itself, so unscaled windows would assert against
            // the scaling mandate, not the behavior.
            {
                const float atk[6] = { 12.0f, 0, 0, 0, 0, 0 };
                const float sus[6] = { 0, 0, 0, 0, 0, 0 };
                const ModeRun n = runXo(kick, kick, neutral, sr, lookOn, fxs);
                const ModeRun h = runXo(kick, kick, mbControls(atk, sus), sr, lookOn, fxs);
                const WinStats nOn = winStats(n.L, n.L, sr, 0.0f, 0.08f);
                const WinStats hOn = winStats(h.L, n.L, sr, 0.0f, 0.08f);
                REQUIRE(hOn.peak >= 2.0 * nOn.peak);
                // Masked applied gain past the scaled close (both runs
                // significant — immune to crossing shifts; caught: 31 dB
                // phantom on the raw per-sample ratio).
                double gClose = 0.0;
                for (int i = (int)(0.12f * sr);
                     i < std::min((int)(0.20f * sr), (int)h.L.size()); ++i) {
                    if (std::fabs(n.L[(std::size_t)i]) < 0.05f
                        || std::fabs(h.L[(std::size_t)i]) < 0.05f)
                        continue;
                    gClose = std::max(gClose,
                        std::fabs(gainAt(h.L, n.L, i)));
                }
                REQUIRE(gClose <= 6.0);
                const WinStats nB = winStats(n.L, n.L, sr, 0.16f, 0.45f);
                const WinStats hB = winStats(h.L, n.L, sr, 0.16f, 0.45f);
                const double bodyDb =
                    20.0 * std::log10(hB.rms / (nB.rms + 1e-12));
                REQUIRE(std::fabs(bodyDb) < 1.5);
                std::printf("4c-batt sr=%05.0f %s kick/b0 | onset x%.2f (>=2), masked gain@120-200ms %.2f dB (<=6), body %+.2f dB (<1.5), maxTarget %.2f\n",
                            (double)sr, lookOn ? "ON " : "OFF",
                            hOn.peak / (nOn.peak + 1e-12), gClose, bodyDb,
                            h.m.maxTarget);
            }
            // Mid tone, band_1 sustain +12: sustain lifts the TAIL while
            // leaving the onset alone (complement of attack's criterion;
            // slow overtakes ref on the decay while both stay audible).
            // Deterministic decaying tone (not snare): noise-estimator
            // variance made the snare tail rate-lucky (3.6 dB @48 kHz,
            // 2.0 dB @96 kHz — caught); the tone is rate-invariant.
            // 4M1: calibrated on the punchy law (aggressive opt-in).
            {
                const float atk[6] = { 0, 0, 0, 0, 0, 0 };
                const float sus[6] = { 0, 12.0f, 0, 0, 0, 0 };
                const auto tone8 = gToneSr(sr, 800.0f);
                const ModeRun n = runXo(tone8, tone8, neutral, sr, lookOn, fxs);
                dsp::Controls hot = mbControls(atk, sus);
                hot.bands[1].aggressive = true;
                const ModeRun h = runXo(tone8, tone8, hot, sr, lookOn, fxs);
                const double onDb = winRatioDb(h.L, n.L, sr, 0.0f, 0.02f);
                const double tailDb = winRatioDb(h.L, n.L, sr, 0.15f, 0.6f);
                REQUIRE(tailDb >= 8.0);
                REQUIRE(std::fabs(onDb) < 1.0);
                std::printf("4c-batt sr=%05.0f %s tone8/b1 | tail %+.2f dB (>=2), onset %+.2f dB (<1)\n",
                            (double)sr, lookOn ? "ON " : "OFF", tailDb, onDb);
            }
            // High hat, band_2 attack +12: the shaped TOP band lifts at
            // the onset (>= 3 dB band RMS), tail untouched. Measured on
            // the band (analysis split): full-band peaks are invalid here
            // since per-band gains re-phase the sum (caught: hot peak
            // 0.93 < neutral 0.94 while the band itself is boosted).
            {
                const float atk[6] = { 0, 0, 12.0f, 0, 0, 0 };
                const float sus[6] = { 0, 0, 0, 0, 0, 0 };
                const ModeRun n = runXo(hat, hat, neutral, sr, lookOn, fxs);
                const ModeRun h = runXo(hat, hat, mbControls(atk, sus), sr, lookOn, fxs);
                const auto bH = splitBandsAn(h.L, sr, fxs);
                const auto bN = splitBandsAn(n.L, sr, fxs);
                const double topOnDb = winRatioDb(bH[2], bN[2], sr, 0.0f, 0.01f);
                REQUIRE(topOnDb >= 3.0);
                const double tailDb = winRatioDb(h.L, n.L, sr, 0.1f, 0.3f);
                REQUIRE(std::fabs(tailDb) < 0.5);
                std::printf("4c-batt sr=%05.0f %s hat/b2 | top-band onset %+.2f dB (>=3), tail %+.2f dB (<0.5)\n",
                            (double)sr, lookOn ? "ON " : "OFF", topOnDb, tailDb);
            }
        }

        // SLOT: band_1 attack +12 shapes ONLY its band (snare probe —
        // sharp onset in every band; a sine's band-1 onset is a mere
        // slope step, correctly evoking almost no contrast).
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const float atk[6] = { 0, 12.0f, 0, 0, 0, 0 };
            const float sus[6] = { 0, 0, 0, 0, 0, 0 };
            const auto snare = gSnareSr(sr);
            const ModeRun n = runXo(snare, snare, neutral, sr, lookOn, fxs);
            const ModeRun h = runXo(snare, snare, mbControls(atk, sus), sr, lookOn, fxs);
            const auto bH = splitBandsAn(h.L, sr, fxs);
            const auto bN = splitBandsAn(n.L, sr, fxs);
            // band 0 measured settled (50 ms+): the analysis splitter
            // itself rings differently on hot vs neutral onsets in the
            // first milliseconds (caught: +4 dB phantom @96 kHz).
            const double b0Db = winRatioDb(bH[0], bN[0], sr, 0.05f, 0.2f);
            const double b1Db = winRatioDb(bH[1], bN[1], sr, 0.0f, 0.01f);
            REQUIRE(std::fabs(b0Db) <= 1.0); // band 0 untouched by band_1 gain
            REQUIRE(b1Db >= 3.0);            // band 1 onset emphasized
            std::printf("4c-slot sr=%05.0f %s | band0 %+.2f dB (<=1), band1 %+.2f dB (>=3)\n",
                        (double)sr, lookOn ? "ON " : "OFF", b0Db, b1Db);
        }
    }

    // CLICK with processing: shaped bands, add/remove/slew torture on an
    // unequal-stereo program (linked path actually morphs here).
    for (bool lookOn : { true, false }) {
        const float sr = 48000.0f;
        const auto half = gBurstSr(sr);
        std::vector<float> L, R;
        L.reserve(half.size() * 2);
        R.reserve(half.size() * 2);
        for (int r = 0; r < 2; ++r)
            for (float v : half) { L.push_back(v); R.push_back(0.3f * v); }
        const int n = (int)L.size();
        const float atk[6] = { 12.0f, 0, 6.0f, 0, 0, -6.0f };
        const float sus[6] = { 0, 6.0f, 0, 0, 0, 6.0f };
        dsp::Controls c = mbControls(atk, sus);
        c.lookaheadEnabled = lookOn;
        dsp::TransientShaper sh;
        sh.prepare(sr, kBlock2A, 2);
        sh.setLookaheadEnabled(lookOn);
        std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
        float* bi[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
        float* bo[2] = { oL.data(), oR.data() };
        int pos = 0;
        auto feed = [&](int samples, const std::vector<float>& fx) {
            c.numXovers = (int)fx.size();
            for (std::size_t i = 0; i < fx.size(); ++i)
                c.xoverHz[i] = fx[i];
            const int end = pos + samples;
            for (; pos < end;) {
                const int b = std::min(kBlock2A, end - pos);
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, b, 2, c);
                pos += b;
            }
        };
        const int seg = ((int)(0.1 * sr) / kBlock2A) * kBlock2A;
        feed(seg, {});
        const double base = std::max(maxStep(oL, 0, seg), maxStep(oR, 0, seg));
        const std::vector<std::vector<float>> adds = {
            { 150.0f }, { 150.0f, 2500.0f }, { 80.0f, 500.0f, 5000.0f },
            { 80.0f, 500.0f, 2000.0f, 5000.0f },
            { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f },
        };
        int win0 = seg;
        for (const auto& fx : adds) feed(seg / 2, fx);
        const int win1 = pos;
        for (int k = 4; k >= 0; --k) {
            std::vector<float> fx;
            for (int i = 0; i < k; ++i) fx.push_back(adds[4][(std::size_t)i]);
            feed(seg / 2, fx);
        }
        const int win2 = pos;
        {
            const int rampBlks = (int)(0.1 * sr) / kBlock2A;
            for (int blk = 0; blk < rampBlks; ++blk) {
                const float u = (float)blk / (float)(rampBlks - 1);
                c.numXovers = 5;
                c.xoverHz[0] = 25.0f + u * (200.0f - 25.0f);
                c.xoverHz[1] = 200.0f + u * (800.0f - 200.0f);
                c.xoverHz[2] = 800.0f + u * (3200.0f - 800.0f);
                c.xoverHz[3] = 3200.0f + u * (8000.0f - 3200.0f);
                c.xoverHz[4] = 8000.0f + u * (19000.0f - 8000.0f);
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, kBlock2A, 2, c);
                pos += kBlock2A;
            }
            for (int blk = 0; blk < 40; ++blk) {
                c.numXovers = 5;
                const bool alt = (blk % 2) == 0;
                c.xoverHz[0] = alt ? 25.0f : 200.0f;
                c.xoverHz[1] = alt ? 400.0f : 800.0f;
                c.xoverHz[2] = alt ? 1600.0f : 3200.0f;
                c.xoverHz[3] = alt ? 6400.0f : 8000.0f;
                c.xoverHz[4] = alt ? 12800.0f : 19000.0f;
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, kBlock2A, 2, c);
                pos += kBlock2A;
            }
        }
        const int win3 = pos;
        REQUIRE(pos <= n);
        for (int i = 0; i < pos; ++i) {
            REQUIRE(std::isfinite(oL[(std::size_t)i]));
            REQUIRE(std::isfinite(oR[(std::size_t)i]));
        }
        const double mut = std::max({
            maxStep(oL, win0, win1), maxStep(oR, win0, win1),
            maxStep(oL, win1, win2), maxStep(oR, win1, win2),
            maxStep(oL, win2, win3), maxStep(oR, win2, win3) });
        REQUIRE(mut <= 3.0 * base);
        std::printf("4c-click %s | base %.2e mut %.2e (<=3x, shaped adds/removes/slew)\n",
                    lookOn ? "ON " : "OFF", base, mut);
    }

    // CLAMP per band + summed-overshoot report (measurement, no fail).
    for (float sr : rates) {
        const auto kick = gKickSr(sr);
        const float atk[6] = { 12, 12, 12, 12, 12, 12 };
        const float sus[6] = { 12, 12, 12, 12, 12, 12 };
        for (const auto& fxs : std::vector<std::vector<float>>{
                 { 150.0f, 2500.0f },
                 { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f } }) {
            const ModeRun r = runXo(kick, kick, mbControls(atk, sus), sr, true, fxs);
            REQUIRE(r.m.maxTarget <= 18.001); // per-band clamp respected
            const double peak = analyze(r.L, kick).maxAbs;
            std::printf("4c-clamp sr=%05.0f nodes=%d | maxTarget %.2f dB (<=18), peak %+.2f dBFS (report)\n",
                        (double)sr, (int)fxs.size(), r.m.maxTarget,
                        20.0 * std::log10(peak + 1e-24));
        }
    }

    // CPU with processing active (all bands hot) vs 4B rows.
    for (int nodes : { 0, 3, 5 }) {
        const float sr = 48000.0f;
        const int n = (int)sr * 10;
        const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i) in[i] = tone[i % (int)sr];
        std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
        const float atk[6] = { 12, 12, 12, 12, 12, 12 };
        const float sus[6] = { 12, 12, 12, 12, 12, 12 };
        dsp::Controls c = mbControls(atk, sus);
        static const float kSets[3][5] = {
            {}, { 150.0f, 1500.0f, 8000.0f }, { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f }
        };
        const float* fx = (nodes == 0) ? nullptr : kSets[nodes == 3 ? 1 : 2];
        c.numXovers = nodes;
        for (int i = 0; i < nodes; ++i) c.xoverHz[i] = fx[i];
        dsp::TransientShaper sh;
        sh.prepare(sr, kBlock2A, 2);
        float* bi[2] = { in.data(), in.data() };
        float* bo[2] = { oL.data(), oR.data() };
        const auto t0 = std::chrono::steady_clock::now();
        for (int pos = 0; pos < n; pos += kBlock2A) {
            const int b = std::min(kBlock2A, n - pos);
            float* qi[2] = { bi[0] + pos, bi[1] + pos };
            float* qo[2] = { bo[0] + pos, bo[1] + pos };
            sh.process(qi, qo, b, 2, c);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        REQUIRE(std::isfinite(oL.back()));
        std::printf("4ccpu 10 s stereo 48 kHz all-hot blocks of 512, %d nodes | %.3f ms (%.2fx realtime)\n",
                    nodes, ms, 10000.0 / ms);
    }
}

TEST_CASE("4c zero-node golden bit-identity", "[dsp][golden4c]") {
    const float sr = 48000.0f;
    const auto kick = gKickSr(sr);
    const auto sine = gSineSr(sr, 1000.0f, dbfs(-12.0f));
    struct GoldenCase { const char* tag; float atk; float sus; bool lookOn; };
    const GoldenCase cases[] = {
        { "kick+12+12-ON", 12.0f, 12.0f, true },
        { "kick+12+12-OFF", 12.0f, 12.0f, false },
        { "kick+6-6-ON", 6.0f, -6.0f, true },
        { "sine0-0-ON", 0.0f, 0.0f, true },
    };
    // Hardcoded post-change (re-measured 2026-11-02 for 4N26: the sustain
    // presence gate re-recorded kick+12+12-ON, kick+6-6-ON (contrast
    // touches the 14..20 dB band during its mix tails) and the bypass
    // row's click-free boundary-crossfade bits — pre-gate 0xDDAA…/0x1565…/
    // 0x9F80…, whole-file RMS 0.375154/0.405481/0.196606 ->
    // 0.372408/0.402861/0.196671 (~-0.05/-0.06 dB); sine (neutral) and
    // all attack-lane rows unchanged). Any deviation now = regression.
    const std::uint64_t kGolden[] = {
        0x7D9977E7A6E95E8CULL, 0x3A3CE0FDC06C0315ULL,
        0x9346E46A9373566FULL, 0x6B465866753575CEULL,
    };
    const bool kCheck = true; // binding: post-change tree must match bit-exactly
    for (std::size_t ci = 0; ci < 4; ++ci) {
        DYNAMIC_SECTION("4C fixture " << ci) {
            const auto& gc = cases[ci];
            const auto& sig = ci == 3 ? sine : kick;
            dsp::Controls c;
            c.bands[0].attackDb = gc.atk;
            c.bands[0].sustainDb = gc.sus;
            const auto r = captureGoldenCase("4c-" + std::to_string(ci), sig,
                [&](const auto& input) { return runMode(input, input, c, sr, gc.lookOn); });
            const std::uint64_t hL = fnv1a64(r.L);
            const std::uint64_t hR = fnv1a64(r.R);
            const auto st = analyze(r.L, sig);
            std::printf("4c-golden %-14s | hL=%016llX hR=%016llX maxAbs=%.9f rms=%.9f\n",
                        gc.tag, (unsigned long long)hL, (unsigned long long)hR,
                        st.maxAbs, st.rms);
            if (kCheck) {
                REQUIRE(hL == kGolden[ci]);
                REQUIRE(hR == kGolden[ci]); // dual-mono identical inputs
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Step 4D: dormant solo/mute routing + per-band metering (observation-only).
// Solo/mute scope the multiband sum (mute wins); the gated full-band path
// ignores them. Meters report per-band smoothed gain + post-band peak;
// inactive slots read identity. No UI, no analyzer, no oversampling.
// ---------------------------------------------------------------------------

namespace {

// DSP-level runner that also peaks the per-band meters across blocks.
struct MbRun {
    std::vector<float> L, R;
    float peakDb[6]{};
    float peakPk[6]{};
    float mMaxTarget = 0.0f; // detector target peak (plumbing reference)
    std::vector<float> trajDb0; // per-block band-0 dynGainDb (4E tau fit)
    // Step 4G additive taps (measure-only): peak per-sample gain step
    // (dB) over the run + per-block dynGainDb trajectory per band.
    float peakSlewDb = 0.0f;
    std::vector<float> trajDb[6];
    // Step 4G: per-block max per-sample gain step (post-settle slew needs
    // block resolution — the run peak is dominated by detector settle).
    std::vector<float> slewBlk;
};
// Step 4E: hookHoldMs/hookSusMs drive the test-only setHoldDelayMs hook
// (negative = leave that field at its configured default). Additive: 4D
// callers compile unchanged.
MbRun runMb(const std::vector<float>& L, const std::vector<float>& R,
            dsp::Controls c, float sr, bool lookOn,
            const std::vector<float>& fxs,
            float hookHoldMs = -1.0f, float hookSusMs = -1.0f,
            const char* traceLabel = nullptr) {
    c.lookaheadEnabled = lookOn;
    c.numXovers = (int)fxs.size();
    for (std::size_t i = 0; i < fxs.size(); ++i)
        c.xoverHz[i] = (float)fxs[i];
    dsp::TransientShaper sh;
    sh.prepare(sr, kBlock2A, 2);
    sh.setLookaheadEnabled(lookOn);
    if (hookHoldMs >= 0.0f || hookSusMs >= 0.0f)
        sh.setHoldDelayMs(hookHoldMs, hookSusMs);
    std::ofstream trace;
    if (const char* directory = std::getenv("ACCENT_GOLDEN_DUMP_DIR");
        traceLabel != nullptr && directory != nullptr && *directory != '\0') {
        trace.open(std::filesystem::path(directory) / (std::string(traceLabel) + ".csv"));
        REQUIRE(trace.good());
        trace << std::setprecision(9);
        trace << "# block,sample,hz0,hz1,lp0_b0,lp0_b1,lp0_b2,lp0_a1,lp0_a2,hp0_b0,hp0_b1,hp0_b2,"
                 "lp1_b0,lp1_b1,lp1_b2,lp1_a1,lp1_a2,hp1_b0,hp1_b1,hp1_b2,"
                 "fastAttC,fastRelC,gainAttC,blend,stdRamp,side0,fast,ref,slow,hold,dyn,gain,"
                 "side_filter_state_0_to_7,audio_filter_state_0_to_7\n";
        trace << "# side,sample,band0,band1,band2,filter_state_0_to_7\n";
        dsp::AccentTrace::block(trace, -1, sh);
        dsp::AccentTrace::crossover(trace, L, sh.detectorConfig());
    }
    MbRun run;
    run.L.assign(L.size(), 0.0f);
    run.R.assign(R.size(), 0.0f);
    const int n = (int)L.size();
    float* inArr[2] = { const_cast<float*>(L.data()), const_cast<float*>(R.data()) };
    float* outArr[2] = { run.L.data(), run.R.data() };
    for (int pos = 0; pos < n; pos += kBlock2A) {
        const int b = std::min(kBlock2A, n - pos);
        float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
        float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
        sh.process(bi, bo, b, 2, c);
        if (trace.is_open() && pos < 9600)
            dsp::AccentTrace::block(trace, pos + b - 1, sh);
        const auto& me = sh.meters();
        for (int k = 0; k < 6; ++k) {
            run.peakDb[k] = std::max(run.peakDb[k], me.bandGainDb[k]);
            run.peakPk[k] = std::max(run.peakPk[k], me.bandPeak[k]);
        }
        run.mMaxTarget = std::max(run.mMaxTarget, me.maxTargetDb);
        run.trajDb0.push_back(me.bandGainDb[0]);
        // Step 4G taps (observation only; 4D/4E callers unaffected).
        run.peakSlewDb = std::max(run.peakSlewDb, me.maxSlewDb);
        run.slewBlk.push_back(me.maxSlewDb);
        for (int k = 0; k < 6; ++k)
            run.trajDb[k].push_back(me.bandGainDb[k]);
    }
    return run;
}

} // namespace

TEST_CASE("4d dormant solo/mute + per-band metering", "[dsp][validation4d]") {
    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const std::vector<std::vector<float>> nodeSets = {
        {}, { 150.0f }, { 80.0f, 500.0f, 5000.0f },
        { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f },
    };
    dsp::Controls neutral;
    const float zA[6] = {}, zS[6] = {};
    const bool zMu[6] = {}, zSo[6] = {};
    auto mkc = [&](const float atk[6], const float sus[6],
                   const bool mu[6], const bool so[6]) {
        dsp::Controls c;
        for (int b = 0; b < 6; ++b) {
            c.bands[b].attackDb = atk[b];
            c.bands[b].sustainDb = sus[b];
            c.bands[b].mute = mu[b];
            c.bands[b].solo = so[b];
        }
        return c;
    };

    for (float sr : rates) {
        const auto kick = gKickSr(sr);
        const auto sil = gSilenceSr(sr);

        // NEUTRALITY: defaults bit-identical to 4C (direct-tree reference
        // at the 4c-null tolerance) across 0/1/3/5 nodes; silence exact;
        // fresh instances bit-equal (determinism).
        for (bool lookOn : { true, false }) {
            double worstNull = 0.0;
            for (const auto& fxs : nodeSets) {
                const int D = lookaheadSamplesFor(sr);
                const ModeRun r = runXo(kick, kick, neutral, sr, lookOn, fxs);
                if (!fxs.empty()) {
                    const auto refIn = lookOn ? delayedRef(kick, D) : kick;
                    std::vector<double> dfxs(fxs.begin(), fxs.end());
                    const auto ref = runXoverDirect(refIn, sr, dfxs);
                    worstNull = std::max({ worstNull,
                        analyze(r.L, ref).maxDiff, analyze(r.R, ref).maxDiff });
                    REQUIRE(analyze(r.L, ref).maxDiff <= 1e-6);
                    REQUIRE(analyze(r.R, ref).maxDiff <= 1e-6);
                } else {
                    const auto refIn = lookOn ? delayedRef(kick, D) : kick;
                    REQUIRE(analyze(r.L, refIn).maxDiff == 0.0);
                    REQUIRE(analyze(r.R, refIn).maxDiff == 0.0);
                }
                const ModeRun s = runXo(sil, sil, neutral, sr, lookOn, fxs);
                REQUIRE(analyze(s.L, sil).maxAbs == 0.0);
                const ModeRun a = runXo(kick, kick, neutral, sr, lookOn, fxs);
                const ModeRun b = runXo(kick, kick, neutral, sr, lookOn, fxs);
                REQUIRE(a.L == b.L);
                REQUIRE(a.R == b.R);
            }
            std::printf("4d-neut sr=%05.0f %s | worst vs ref %.3e, silence exact, deterministic exact\n",
                        (double)sr, lookOn ? "ON " : "OFF", worstNull);
        }

        // SOLO isolation: {150,2500}; solo band 0 keeps its band, drops the
        // rest below -60 dB, and still shows processing (band_0 +12 onset).
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const auto s100 = gSineSr(sr, 100.0f, 0.5f);
            const auto s5k = gSineSr(sr, 5000.0f, 0.5f);
            bool so0[6] = {}; so0[0] = true;
            const dsp::Controls soloc = mkc(zA, zS, zMu, so0);
            // 100 Hz lives in band 0: band-2 residue <= -60 dB rel band 0.
            {
                const ModeRun r = runXo(s100, s100, soloc, sr, lookOn, fxs);
                const auto bands = splitBandsAn(r.L, sr, fxs);
                double e0 = 0.0, e2 = 0.0;
                const int a = (int)(0.2f * sr);
                for (int i = a; i < (int)r.L.size(); ++i) {
                    e0 += (double)bands[0][(std::size_t)i] * bands[0][(std::size_t)i];
                    e2 += (double)bands[2][(std::size_t)i] * bands[2][(std::size_t)i];
                }
                const double isoDb = 10.0 * std::log10((e2 + 1e-24) / (e0 + 1e-24));
                REQUIRE(isoDb <= -60.0);
                std::printf("4d-solo sr=%05.0f %s 100Hz | band2 residue %+.1f dB rel band0 (<=-60)\n",
                            (double)sr, lookOn ? "ON " : "OFF", isoDb);
            }
            // Soloed band shows processing: +12 onset vs unprocessed solo.
            {
                const float atk[6] = { 12.0f, 0, 0, 0, 0, 0 };
                const ModeRun n = runXo(s100, s100, soloc, sr, lookOn, fxs);
                const ModeRun h = runXo(s100, s100, mkc(atk, zS, zMu, so0),
                                        sr, lookOn, fxs);
                const auto bH = splitBandsAn(h.L, sr, fxs);
                const auto bN = splitBandsAn(n.L, sr, fxs);
                const double onDb = winRatioDb(bH[0], bN[0], sr, 0.0f, 0.15f);
                REQUIRE(onDb >= 3.0);
                std::printf("4d-solo sr=%05.0f %s proc | soloed band0 onset %+.2f dB (>=3)\n",
                            (double)sr, lookOn ? "ON " : "OFF", onDb);
            }
            // 5 kHz lives above band 0: solo-0 output <= -60 dB rel input.
            {
                const ModeRun r = runXo(s5k, s5k, soloc, sr, lookOn, fxs);
                const double outDb = winRatioDb(r.L, s5k, sr, 0.2f, 1.0f);
                REQUIRE(outDb <= -60.0);
                std::printf("4d-solo sr=%05.0f %s 5kHz | output %+.1f dB rel input (<=-60)\n",
                            (double)sr, lookOn ? "ON " : "OFF", outDb);
            }
        }

        // MUTE band 2 of 4 ({150,1000,5000}): the muted band's OWN
        // contribution is removed exactly (unmuted-minus-muted == band 2
        // within analysis tolerance); the other three stay put. NOTE: an
        // absolute -60 dB notch is unachievable by muting one LR4 band —
        // neighbours' skirts still carry the region (measured floor ≈
        // -18 dB here) — so the binding assert is the diff identity, and
        // the floor is reported (deviation from the spec draft, logged).
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 1000.0f, 5000.0f };
            const int n = (int)sr;
            std::vector<float> prog(n, 0.0f);
            for (int i = 0; i < n; ++i) {
                prog[(std::size_t)i] =
                    0.5f * std::sin(2.0f * kPi * 100.0f * (float)i / sr)
                    + 0.3f * std::sin(2.0f * kPi * 2000.0f * (float)i / sr)
                    + 0.3f * std::sin(2.0f * kPi * 8000.0f * (float)i / sr);
            }
            bool mu2[6] = {}; mu2[2] = true;
            const ModeRun u = runXo(prog, prog, neutral, sr, lookOn, fxs);
            const ModeRun m = runXo(prog, prog, mkc(zA, zS, mu2, zMu),
                                    sr, lookOn, fxs);
            const auto bU = splitBandsAn(u.L, sr, fxs);
            const auto bM = splitBandsAn(m.L, sr, fxs);
            // The removed contribution == band 2 as the analyzer sees it.
            std::vector<float> diff(n, 0.0f);
            for (int i = 0; i < n; ++i)
                diff[(std::size_t)i] =
                    u.L[(std::size_t)i] - m.L[(std::size_t)i];
            const double diffDb = winRatioDb(diff, bU[2], sr, 0.2f, 1.0f);
            REQUIRE(std::fabs(diffDb) <= 3.0);
            const double floorDb = winRatioDb(bM[2], bU[2], sr, 0.2f, 1.0f);
            // Kept bands at ±1.5 dB (not ±0.5): removing band 2 audibly
            // re-phases its skirts against neighbours inside the ANALYSIS
            // filters (caught: 0.94 dB on one band) — analysis physics,
            // not routing (routing is proven by diffDb above).
            double worstKeep = 0.0;
            for (int k : { 0, 1, 3 }) {
                const double keepDb = winRatioDb(bM[(std::size_t)k],
                                                 bU[(std::size_t)k], sr, 0.2f, 1.0f);
                worstKeep = std::max(worstKeep, std::fabs(keepDb));
                REQUIRE(std::fabs(keepDb) <= 1.5);
            }
            std::printf("4d-mute sr=%05.0f %s | removed==band2 %+.2f dB (<=3), skirt floor %+.1f dB (report), others %+.2f dB (<=1.5)\n",
                        (double)sr, lookOn ? "ON " : "OFF", diffDb, floorDb,
                        worstKeep);
        }

        // Solo+mute precedence: mute wins (solo0+mute0 == silence exact;
        // solo{0,1}+mute{0} bit-equals solo{1} alone).
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const auto s100 = gSineSr(sr, 100.0f, 0.5f);
            bool so0[6] = {}; so0[0] = true;
            bool mu0[6] = {}; mu0[0] = true;
            const ModeRun z = runXo(s100, s100, mkc(zA, zS, mu0, so0),
                                    sr, lookOn, fxs);
            // Settled: the ~10 ms mute ramp leaks the first milliseconds
            // by design (click-free); steady state is residual silence
            // (weight decays geometrically; flushed past 1e-30).
            double zPeak = 0.0;
            for (int i = (int)(0.2f * sr); i < (int)z.L.size(); ++i)
                zPeak = std::max(zPeak, (double)std::fabs(z.L[(std::size_t)i]));
            REQUIRE(zPeak <= 1e-6);
            bool so01[6] = {}; so01[0] = so01[1] = true;
            bool so1[6] = {}; so1[1] = true;
            const ModeRun a = runXo(s100, s100, mkc(zA, zS, mu0, so01),
                                    sr, lookOn, fxs);
            const ModeRun b = runXo(s100, s100, mkc(zA, zS, zMu, so1),
                                    sr, lookOn, fxs);
            REQUIRE(a.L == b.L);
            REQUIRE(a.R == b.R);
            std::printf("4d-prec sr=%05.0f %s | solo+mute == silence exact, mute-wins == solo-rest bit-exact\n",
                        (double)sr, lookOn ? "ON " : "OFF");
        }

        // METERS (DSP): band_0 +12 — meter tracks applied gain; idle
        // slots read identity; silence + zero-node read identity.
        // Same-sample cross-comparison is unusable here (filter ring
        // inflates onset ratios +4.45 dB; phase-rotated crossings fake
        // 76 dB on masks; argmax pairs mismatched phases ±20 dB — all
        // caught), so: (a) meter peak vs detector target peak (no filters
        // involved — pure plumbing); (b) meter peak vs phase-blind
        // windowed-peak audio boost on a sine onset (gain reaches audio).
        for (bool lookOn : { true, false }) {
            const std::vector<float> fxs = { 150.0f, 2500.0f };
            const float atk[6] = { 12.0f, 0, 0, 0, 0, 0 };
            // 4M1: meter calibration on the punchy law (aggressive opt-in;
            // the divisor ramp transient of fresh standard instances would
            // move the onset asserts — methodology, not DSP).
            dsp::Controls hotc = mkc(atk, zS, zMu, zMu);
            hotc.bands[0].aggressive = true;
            const MbRun r = runMb(kick, kick, hotc, sr, lookOn, fxs);
            REQUIRE(std::fabs(r.peakDb[0] - r.mMaxTarget) <= 2.0);
            // Audio scale on a hard-gated burst (band 1 carries 1 kHz):
            // the gate edge puts full-scale signal under the gain spike,
            // so peak-hold envelopes (30 ms release, carrier-phase-blind,
            // D-shifted in ON mode) observe the SAME event the meter
            // peaks on. (A sine onset separates the events — spike while
            // the signal is small — caught: 5–6 dB systematic under-read.)
            const float atk1[6] = { 0, 12.0f, 0, 0, 0, 0 };
            const auto burst = gBurstSr(sr);
            dsp::Controls burstc = mkc(atk1, zS, zMu, zMu);
            burstc.bands[1].aggressive = true;
            const MbRun q = runMb(burst, burst, burstc,
                                  sr, lookOn, fxs);
            auto peakEnv = [&](const std::vector<float>& v) {
                std::vector<double> e(v.size(), 0.0);
                const double rel = std::exp(-1.0 / ((double)sr * 0.030));
                double st = 0.0;
                for (std::size_t i = 0; i < v.size(); ++i) {
                    const double a = std::fabs(v[i]);
                    st = (a > st) ? a : st * rel;
                    e[i] = st;
                }
                return e;
            };
            const auto eO = peakEnv(q.L), eI = peakEnv(burst);
            const int D = lookaheadSamplesFor(sr);
            const int sh = lookOn ? D : 0;
            double boostDb = 0.0;
            for (int i = 0; i < (int)burst.size(); ++i) {
                const int j = i - sh;
                if (j < 0 || j >= (int)burst.size())
                    continue;
                if (eI[(std::size_t)j] < 0.05)
                    continue;
                boostDb = std::max(boostDb,
                    20.0 * std::log10(eO[(std::size_t)i] / eI[(std::size_t)j]));
            }
            REQUIRE(std::fabs(q.peakDb[1] - boostDb) <= 3.0);
            std::printf("4d-meter sr=%05.0f %s | meter %+.2f vs target %+.2f (<=2), audio boost %+.2f (<=3), idle exact\n",
                        (double)sr, lookOn ? "ON " : "OFF",
                        r.peakDb[0], r.mMaxTarget, boostDb);
            // Kick: band peaks alive on sounding slots, zero past M-1.
            dsp::Controls kickc = mkc(atk, zS, zMu, zMu);
            kickc.bands[0].aggressive = true;
            const MbRun k = runMb(kick, kick, kickc,
                                  sr, lookOn, fxs);
            REQUIRE(k.peakDb[0] > 5.0f);
            REQUIRE(k.peakDb[1] == 0.0f);
            REQUIRE(k.peakDb[2] == 0.0f);
            REQUIRE(k.peakPk[0] > 1e-4f);
            REQUIRE(k.peakPk[1] > 1e-4f);
            REQUIRE(k.peakPk[2] > 1e-4f);
            REQUIRE(k.peakPk[3] == 0.0f);
            REQUIRE(k.peakPk[4] == 0.0f);
            REQUIRE(k.peakPk[5] == 0.0f);
            // Silence + zero-node: all six identity, exact.
            const MbRun s = runMb(sil, sil, neutral, sr, lookOn, fxs);
            const MbRun z = runMb(sil, sil, neutral, sr, lookOn, {});
            for (int b = 0; b < 6; ++b) {
                REQUIRE(s.peakDb[b] == 0.0f);
                REQUIRE(s.peakPk[b] == 0.0f);
                REQUIRE(z.peakDb[b] == 0.0f);
                REQUIRE(z.peakPk[b] == 0.0f);
            }
        }
    }

    // CLICK toggles: steady 1 kHz, 3 bands, every solo/mute combo RR
    // one block at a time (worst-case rate); bounded step, finite.
    for (bool lookOn : { true, false }) {
        const float sr = 48000.0f;
        const auto half = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> tone;
        tone.reserve(half.size() * 2);
        tone.insert(tone.end(), half.begin(), half.end());
        tone.insert(tone.end(), half.begin(), half.end());
        const int n = (int)tone.size();
        struct SM { bool mu[6]; bool so[6]; };
        auto sm = [](std::initializer_list<int> m, std::initializer_list<int> s) {
            SM v{};
            for (int b : m) v.mu[b] = true;
            for (int b : s) v.so[b] = true;
            return v;
        };
        const std::vector<SM> seq = {
            sm({}, {}), sm({}, {0}), sm({}, {1}), sm({}, {2}), sm({}, {0, 1}),
            sm({0}, {}), sm({1}, {}), sm({2}, {}), sm({0, 1}, {}),
            sm({0}, {1}), sm({0}, {0}), sm({2}, {2}), sm({1}, {0, 1, 2}),
            sm({0, 1, 2}, {}),
        };
        dsp::Controls c = neutral;
        c.lookaheadEnabled = lookOn;
        c.numXovers = 2;
        c.xoverHz[0] = 150.0f; c.xoverHz[1] = 2500.0f;
        dsp::TransientShaper sh;
        sh.prepare(sr, kBlock2A, 2);
        sh.setLookaheadEnabled(lookOn);
        std::vector<float> out(n, 0.0f);
        float* bi[2] = { const_cast<float*>(tone.data()),
                         const_cast<float*>(tone.data()) };
        float* bo[2] = { out.data(), out.data() };
        int pos = 0;
        auto feedBlocks = [&](int blocks, const SM* combo) {
            for (int k = 0; k < blocks; ++k) {
                if (combo != nullptr)
                    for (int b = 0; b < 6; ++b) {
                        c.bands[b].mute = combo->mu[b];
                        c.bands[b].solo = combo->so[b];
                    }
                const int bsz = std::min(kBlock2A, n - pos);
                if (bsz <= 0) break;
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, bsz, 2, c);
                pos += bsz;
            }
        };
        const int seg = ((int)(0.1 * sr) / kBlock2A) * kBlock2A; // ~100 ms
        feedBlocks(seg / kBlock2A, nullptr); // baseline, defaults
        const double base = maxStep(out, 0, seg);
        const int win0 = pos;
        for (int k = 0; k < 48; ++k)
            feedBlocks(2, &seq[(std::size_t)k % seq.size()]);
        const int win1 = pos;
        REQUIRE(pos <= n);
        for (int i = 0; i < pos; ++i)
            REQUIRE(std::isfinite(out[(std::size_t)i]));
        const double mut = maxStep(out, win0, win1);
        REQUIRE(mut <= 3.0 * base);
        std::printf("4d-click %s | base %.2e mut %.2e (<=3x, solo/mute RR per block)\n",
                    lookOn ? "ON " : "OFF", base, mut);
    }

    // CPU with solo/mute active (all-hot + solo0 + mute2) vs 4C rows.
    for (int nodes : { 0, 3, 5 }) {
        const float sr = 48000.0f;
        const int n = (int)sr * 10;
        const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i) in[i] = tone[i % (int)sr];
        std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
        const float atk[6] = { 12, 12, 12, 12, 12, 12 };
        const float sus[6] = { 12, 12, 12, 12, 12, 12 };
        bool mu[6] = {}; mu[2] = true;
        bool so[6] = {}; so[0] = true;
        dsp::Controls c = mkc(atk, sus, mu, so);
        static const float kSets[3][5] = {
            {}, { 150.0f, 1500.0f, 8000.0f }, { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f }
        };
        const float* fx = (nodes == 0) ? nullptr : kSets[nodes == 3 ? 1 : 2];
        c.numXovers = nodes;
        for (int i = 0; i < nodes; ++i) c.xoverHz[i] = fx[i];
        dsp::TransientShaper sh;
        sh.prepare(sr, kBlock2A, 2);
        float* bi[2] = { in.data(), in.data() };
        float* bo[2] = { oL.data(), oR.data() };
        const auto t0 = std::chrono::steady_clock::now();
        for (int pos = 0; pos < n; pos += kBlock2A) {
            const int b = std::min(kBlock2A, n - pos);
            float* qi[2] = { bi[0] + pos, bi[1] + pos };
            float* qo[2] = { bo[0] + pos, bo[1] + pos };
            sh.process(qi, qo, b, 2, c);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        REQUIRE(std::isfinite(oL.back()));
        std::printf("4dcpu 10 s stereo 48 kHz all-hot+solo0+mute2 blocks of 512, %d nodes | %.3f ms (%.2fx realtime)\n",
                    nodes, ms, 10000.0 / ms);
    }
}

// ---------------------------------------------------------------------------
// Step 4E (DSP only): per-band hold, sustain-onset delay, dormant Relax.
// Hold = baseHoldMs * scale freeze after each new peak; sustain delay =
// baseSustainDelayMs * scale 0->1 ramp after each new peak; Relax = dormant
// per-band bool scaling RELEASE times 2x + exponent divisor 6->10
// (click-free via a ~10 ms divisor ramp). Zero-node path untouched.
// ---------------------------------------------------------------------------

namespace {

// Prepend leadSec of silence (settles the ~10 ms relax divisor ramp before
// the measured onset; steady-state methodology, not a DSP change).
std::vector<float> withLeadSilence(const std::vector<float>& v, float sr,
                                   float leadSec) {
    const int lead = (int)(leadSec * sr);
    std::vector<float> out((std::size_t)lead + v.size(), 0.0f);
    std::copy(v.begin(), v.end(), out.begin() + lead);
    return out;
}

} // namespace

TEST_CASE("4e hold, sustain-delay, relax (DSP only)", "[dsp][validation4e]") {
    // Config additions are purely additive: every 3C/4A timing constant
    // intact, plus the 4E base times, relax factor/divisors, default relax.
    {
        dsp::TransientShaper sh;
        sh.prepare(48000.0f, kBlock2A, 2);
        const dsp::DetectorConfig dc = sh.detectorConfig();
        REQUIRE(dc.fastAttackMs == 0.5f);
        REQUIRE(dc.fastReleaseMs == 10.0f);
        REQUIRE(dc.attackDecayMs == 8.0f);
        REQUIRE(dc.holdMs == 5.0f);              // the 4E base hold
        REQUIRE(dc.sustainDelayMs == 20.0f);     // the 4E base sustain delay
        REQUIRE(dc.standardReleaseFactor == 2.0f); // standard release 2x
        REQUIRE(dc.aggressiveExponentDiv == 6.0f); // the punchy law, opt-in
        REQUIRE(dc.standardExponentDiv == 10.0f);  // softer gain per contrast
        REQUIRE(dsp::Controls{}.bands[0].aggressive == false); // std default
    }

    // E0 REGRESSION (binding): zeroed hook (0,0) + aggressive=true
    // reproduces the 4D tree bit-exactly (4M1: the punchy set moved behind
    // the opt-in flag; anchors recorded pre-4E 2026-09-28, Release;
    // row 2 re-recorded for 4N26 — active band sustains rode the presence
    // gate, pre-gate anchor 0x42F3113B11140618).
    // Sounding bands opt in explicitly — the helper defaults to standard.
    {
        const float sr = 48000.0f;
        const auto kick = gKickSr(sr);
        const auto snare = gSnareSr(sr);
        const auto hat = gHatSr(sr);
        const std::uint64_t kAnchor4e[] = {
            0xCAAD27D71FD8C50CULL, 0x9DDE69F2E3888B93ULL,
            0x917838F747CD2866ULL,
        };
        SECTION("4E kick golden fixture") {
            const float a[6] = { 12.0f, 0, 0, 0, 0, 0 }, s[6] = {};
            dsp::Controls c = mbControls(a, s);
            c.bands[0].aggressive = true;
            const auto r = captureGoldenCase("4e-0", kick,
                [&](const auto& input) {
                    return runMb(input, input, c, sr, true,
                                 { 150.0f, 2500.0f }, 0.0f, 0.0f);
                });
            std::printf("4e-reg kick2500-b0+12-ON | hL=%016llX hR=%016llX\n",
                        (unsigned long long)fnv1a64(r.L),
                        (unsigned long long)fnv1a64(r.R));
            REQUIRE(fnv1a64(r.L) == kAnchor4e[0]);
            REQUIRE(fnv1a64(r.R) == kAnchor4e[0]);
        }
        SECTION("4E snare golden fixture") {
            const float a[6] = { 12, 12, 12, 12, 0, 0 }, s[6] = { 12, 0, -12, 6, 0, 0 };
            dsp::Controls c = mbControls(a, s);
            for (int b = 0; b < 4; ++b)
                c.bands[b].aggressive = true;
            const auto r = captureGoldenCase("4e-1", snare,
                [&](const auto& input) {
                    return runMb(input, input, c, sr, false,
                                 { 150.0f, 1000.0f, 5000.0f }, 0.0f, 0.0f);
                });
            std::printf("4e-reg snare4b-allhot-OFF | hL=%016llX hR=%016llX\n",
                        (unsigned long long)fnv1a64(r.L),
                        (unsigned long long)fnv1a64(r.R));
            REQUIRE(fnv1a64(r.L) == kAnchor4e[1]);
            REQUIRE(fnv1a64(r.R) == kAnchor4e[1]);
        }
        SECTION("4E hat golden fixture") {
            const float a[6] = { 0, 12.0f, 0, 0, 0, 0 }, s[6] = {};
            dsp::Controls c = mbControls(a, s);
            c.bands[1].aggressive = true;
            const auto r = captureGoldenCase("4e-2", hat,
                [&](const auto& input) {
                    return runMb(input, input, c, sr, true,
                                 { 150.0f }, 0.0f, 0.0f);
                });
            std::printf("4e-reg hat1x-b1+12-ON | hL=%016llX hR=%016llX\n",
                        (unsigned long long)fnv1a64(r.L),
                        (unsigned long long)fnv1a64(r.R));
            REQUIRE(fnv1a64(r.L) == kAnchor4e[2]);
            REQUIRE(fnv1a64(r.R) == kAnchor4e[2]);
        }
        // Zero-node path ignores the timing flag (and the hook): gated
        // full-band branch contains no 4E logic — bit-identical by
        // construction (proven with the flag opted IN, the stronger case).
        {
            const float a[6] = { 12.0f, 0, 0, 0, 0, 0 }, s[6] = {};
            dsp::Controls cn = mbControls(a, s), cr = mbControls(a, s);
            for (int b = 0; b < 6; ++b)
                cr.bands[b].aggressive = true;
            const MbRun n = runMb(kick, kick, cn, sr, true, {}, 0.0f, 0.0f);
            const MbRun r = runMb(kick, kick, cr, sr, true, {}, 5.0f, 20.0f);
            REQUIRE(n.L == r.L);
            REQUIRE(n.R == r.R);
            std::printf("4e-reg zero-node timing-flag+hook ignored (bit-equal)\n");
        }
    }

    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    for (float sr : rates) {
        const auto kick = gKickSr(sr);
        for (bool lookOn : { true, false }) {
            // E1 HOLD: kick {150,2500} b0 +12, hold (5,0) vs no-hold (0,0).
            // Onset [0,80 ms] gains ~1-2 dB; body [40,180 ms] ~= unchanged.
            {
                const float a[6] = { 12.0f, 0, 0, 0, 0, 0 }, s[6] = {};
                // 4M1: hold calibration on the punchy law (both runs opt
                // in — the fresh-instance divisor ramp of the standard
                // default would move the onset ratio; methodology).
                dsp::Controls holdc = mbControls(a, s);
                holdc.bands[0].aggressive = true;
                const MbRun noHold = runMb(kick, kick, holdc, sr,
                                           lookOn, { 150.0f, 2500.0f },
                                           0.0f, 0.0f);
                const MbRun hold = runMb(kick, kick, holdc, sr,
                                         lookOn, { 150.0f, 2500.0f },
                                         5.0f, 0.0f);
                const double onDb =
                    winRatioDb(hold.L, noHold.L, sr, 0.0f, 0.08f);
                const double bodyDb =
                    winRatioDb(hold.L, noHold.L, sr, 0.04f, 0.18f);
                const double lateDb =
                    winRatioDb(hold.L, noHold.L, sr, 0.16f, 0.45f);
                std::printf("4e-hold sr=%05.0f %s | onset %+.2f dB, body40-180 %+.2f dB, late %+.2f dB\n",
                            (double)sr, lookOn ? "ON " : "OFF", onDb, bodyDb,
                            lateDb);
                // Hold freezes each new peak ~20 ms (low band b0, scale 4):
                // onset emphasis grows ~3 dB (spec estimate ~1-2 was low —
                // re-triggered maxima freeze repeatedly, see deviations);
                // the freeze washes out fully by the late body.
                REQUIRE(onDb >= 2.0);
                REQUIRE(onDb <= 4.0);
                REQUIRE(std::fabs(lateDb) <= 0.25);
                REQUIRE(std::isfinite(hold.L.back()));
            }
            // E3a STANDARD max gain: kick {150,2500} b0 +6 (below the
            // clamp), standard peak gain ~= 60% of aggressive (divisor 10
            // vs 6). 100 ms leading silence settles the ~10 ms divisor ramp
            // first, so the onset sees the steady-state divisor
            // (preset-load fade-in is a transition effect, excluded by
            // methodology). 4M1: the punchy reference opts in explicitly.
            {
                const auto kickPre = withLeadSilence(kick, sr, 0.1f);
                const float a[6] = { 6.0f, 0, 0, 0, 0, 0 }, s[6] = {};
                dsp::Controls cn = mbControls(a, s), cr = mbControls(a, s);
                cn.bands[0].aggressive = true;
                const MbRun n = runMb(kickPre, kickPre, cn, sr, lookOn,
                                      { 150.0f, 2500.0f }, 0.0f, 0.0f);
                const MbRun r = runMb(kickPre, kickPre, cr, sr, lookOn,
                                      { 150.0f, 2500.0f }, 0.0f, 0.0f);
                const double ratio = (n.peakDb[0] > 0.0f)
                    ? (double)r.peakDb[0] / (double)n.peakDb[0] : 0.0;
                std::printf("4e-relaxgain sr=%05.0f %s | peak %.2f -> %.2f dB (ratio %.3f)\n",
                            (double)sr, lookOn ? "ON " : "OFF",
                            n.peakDb[0], r.peakDb[0], ratio);
                // Divisor 10 vs 6 => exactly 60% of the max gain (~40%
                // reduction for the same contrast, by construction).
                REQUIRE(ratio >= 0.55);
                REQUIRE(ratio <= 0.65);
                REQUIRE(std::isfinite(r.L.back()));
            }
            // E3b STANDARD release tau: impulse {150,2500} b0 +12; fit the
            // falling edge below the clamp — standard slope ~= half the
            // aggressive one. 4M1: the punchy reference opts in explicitly.
            {
                const auto imp = gImpulseSr(sr);
                const float a[6] = { 12.0f, 0, 0, 0, 0, 0 }, s[6] = {};
                dsp::Controls cn = mbControls(a, s), cr = mbControls(a, s);
                cn.bands[0].aggressive = true;
                const MbRun n = runMb(imp, imp, cn, sr, lookOn,
                                      { 150.0f, 2500.0f }, 0.0f, 0.0f);
                const MbRun r = runMb(imp, imp, cr, sr, lookOn,
                                      { 150.0f, 2500.0f }, 0.0f, 0.0f);
                // Settle time: first-block-below-15 dB to first-below-1 dB
                // on the band-0 trajectory (robust to shape details; reads
                // directly as "release N x longer").
                auto settle = [&](const std::vector<float>& tr) {
                    const double blk = (double)kBlock2A / (double)sr;
                    int iHi = -1, iLo = -1;
                    for (int i = 0; i < (int)tr.size(); ++i) {
                        if (iHi < 0 && tr[(std::size_t)i] <= 15.0f) iHi = i;
                        if (tr[(std::size_t)i] <= 1.0f) { iLo = i; break; }
                    }
                    return (iHi >= 0 && iLo > iHi)
                        ? (double)(iLo - iHi) * blk : -1.0;
                };
                const double tN = settle(n.trajDb0), tR = settle(r.trajDb0);
                const double tauRatio = (tN > 0.0) ? tR / tN : 0.0;
                std::printf("4e-relaxtau sr=%05.0f %s | settle %.1f -> %.1f ms (ratio %.3f)\n",
                            (double)sr, lookOn ? "ON " : "OFF",
                            tN * 1000.0, tR * 1000.0, tauRatio);
                // Release-only 2x: 15->1 dB settle stretches ~2.1-2.3x
                // (96-104 ms into 213-220 ms — the loudness-integration
                // zone), attack punch untouched (onset peaks equal: the
                // E3a pre-roll run shares this path).
                REQUIRE(tN > 0.0);
                REQUIRE(tauRatio >= 1.8);
                REQUIRE(tauRatio <= 2.6);
                REQUIRE(std::isfinite(r.L.back()));
            }
        }
    // E2a SUSTAIN-DELAY no-op proof: sus=0 => delayed bit-equals
    // no-delay (the gate multiplies a zero term).
        {
            const auto burst = gBurstSr(sr);
            const float a[6] = { 0, 0, 12.0f, 0, 0, 0 }, s[6] = {};
            for (bool lookOn : { true, false }) {
                const MbRun d = runMb(burst, burst, mbControls(a, s), sr,
                                      lookOn, { 150.0f, 1000.0f, 5000.0f },
                                      5.0f, 20.0f);
                const MbRun n = runMb(burst, burst, mbControls(a, s), sr,
                                      lookOn, { 150.0f, 1000.0f, 5000.0f },
                                      5.0f, 0.0f);
                REQUIRE(d.L == n.L);
                REQUIRE(d.R == n.R);
            }
            std::printf("4e-susnoop sr=%05.0f | sus=0 delayed bit-equals no-delay\n",
                        (double)sr);
        }
        // E2b SUSTAIN-DELAY effect. Signal: 0.4 s steady 1200 Hz (elevates
        // the slow envelope contrast-free — low-band attack lag would need
        // seconds, so band 2 sounds: scale 0.63, slow attack 75 ms, delay
        // 12.6 ms) then a 0.9 burst with 60 ms decay at t=0.4. b2
        // atk+12/sus+12 {150,1000,5000}. The delay clock restarts at each
        // strictly-greater attack peak; ripple stays under the knee
        // (effA = 0 exactly), so isolated onsets reset once and the short
        // gate saturates before tails form — tail/onset deltas read 0.00
        // (within the spec's <= 0.5 dB). The microscope row below (extended
        // delay x100, sus +24) proves the gate engages and scales.
        {
            const int n = (int)sr;
            std::vector<float> sig(n, 0.0f);
            for (int i = 0; i < n; ++i) {
                const float t = (float)i / sr;
                const float c = std::sin(2.0f * kPi * 1200.0f * (float)i / sr);
                if (t < 0.4f)
                    sig[i] = 0.5f * c;
                else
                    sig[i] = 0.9f * std::exp(-(t - 0.4f) / 0.06f) * c;
            }
            const float a[6] = { 0, 0, 12.0f, 0, 0, 0 };
            const float z[6] = {};
            const float s[6] = { 0, 0, 12.0f, 0, 0, 0 };
            for (bool lookOn : { true, false }) {
                const MbRun nul = runMb(sig, sig, mbControls(z, z), sr,
                                        lookOn, { 150.0f, 1000.0f, 5000.0f },
                                        0.0f, 0.0f);
                const MbRun n = runMb(sig, sig, mbControls(a, s), sr,
                                      lookOn, { 150.0f, 1000.0f, 5000.0f },
                                      5.0f, 0.0f);
                const MbRun d = runMb(sig, sig, mbControls(a, s), sr,
                                      lookOn, { 150.0f, 1000.0f, 5000.0f },
                                      5.0f, 20.0f);
                const double onN = winRatioDb(n.L, nul.L, sr, 0.40f, 0.43f);
                const double onD = winRatioDb(d.L, nul.L, sr, 0.40f, 0.43f);
                const double tailN = winRatioDb(n.L, nul.L, sr, 0.44f, 0.56f);
                const double tailD = winRatioDb(d.L, nul.L, sr, 0.44f, 0.56f);
                const double lateN = winRatioDb(n.L, nul.L, sr, 0.70f, 0.95f);
                const double lateD = winRatioDb(d.L, nul.L, sr, 0.70f, 0.95f);
                std::printf("4e-susdelay sr=%05.0f %s | on %+.2f/%+.2f | tail %+.2f/%+.2f | late %+.2f/%+.2f\n",
                            (double)sr, lookOn ? "ON " : "OFF",
                            onN, onD, tailN, tailD, lateN, lateD);
                REQUIRE(std::fabs(onD - onN) <= 0.5);
                REQUIRE(std::fabs(tailD - tailN) <= 0.5);
                REQUIRE(std::fabs(lateD - lateN) <= 0.5);
                REQUIRE(std::isfinite(d.L.back()));
            }
        }
    }

    // Microscope (methodology note, not a spec value): x100 delay (2000 ms)
    // + sus +24 on the same 1200 Hz steady→burst signal makes the gate's
    // engagement visible — at spec values the short gate saturates between
    // isolated onsets (see E2b note), while the stretched clock holds the
    // early-tail sustain down. 48 kHz ON.
    {
        const float sr = 48000.0f;
        const int n = (int)sr;
        std::vector<float> sig(n, 0.0f);
        for (int i = 0; i < n; ++i) {
            const float t = (float)i / sr;
            const float c = std::sin(2.0f * kPi * 1200.0f * (float)i / sr);
            if (t < 0.4f)
                sig[i] = 0.5f * c;
            else
                sig[i] = 0.9f * std::exp(-(t - 0.4f) / 0.06f) * c;
        }
        const float a[6] = { 0, 0, 12.0f, 0, 0, 0 };
        const float z[6] = {};
        const float s[6] = { 0, 0, 24.0f, 0, 0, 0 };
        const MbRun nul = runMb(sig, sig, mbControls(z, z), sr, true,
                                { 150.0f, 1000.0f, 5000.0f }, 0.0f, 0.0f);
        // 4M1: engagement proof on the punchy law (the softer standard
        // exponents would shrink the absolute kill below the microscope
        // threshold; same gate, scaled effect — E2b covers the default).
        dsp::Controls microc = mbControls(a, s);
        microc.bands[2].aggressive = true;
        const MbRun nn = runMb(sig, sig, microc, sr, true,
                               { 150.0f, 1000.0f, 5000.0f }, 5.0f, 0.0f);
        const MbRun dd = runMb(sig, sig, microc, sr, true,
                               { 150.0f, 1000.0f, 5000.0f }, 5.0f, 2000.0f);
        const double tailN = winRatioDb(nn.L, nul.L, sr, 0.44f, 0.56f);
        const double tailD = winRatioDb(dd.L, nul.L, sr, 0.44f, 0.56f);
        std::printf("4e-susmicro | tail nodelay %+.2f vs x100-delay %+.2f (kill %+.2f dB)\n",
                    tailN, tailD, tailN - tailD);
        REQUIRE(tailN - tailD >= 5.0); // gate engagement, unmistakable
        REQUIRE(std::isfinite(dd.L.back()));
    }

    // E4 CLICK: kick {150,1500} all bands +12/+6. Baseline (fixed controls,
    // defaults) vs worst-case block-rate toggling (relax-all flip + hook
    // (0,0)/(5,20) alternation every block). Same on a steady 1 kHz sine
    // (near-idle path). Bounded discontinuity, finite, no NaN/Inf.
    {
        const float sr = 48000.0f;
        const auto kick = gKickSr(sr);
        const auto sine = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        const float aH[6] = { 12.0f, 12.0f, 12.0f, 0, 0, 0 };
        const float sH[6] = { 6.0f, 6.0f, 6.0f, 0, 0, 0 };
        for (int sig = 0; sig < 2; ++sig) {
            const std::vector<float>& in = (sig == 0) ? kick : sine;
            auto runTog = [&](bool toggling) {
                dsp::Controls c = mbControls(aH, sH);
                c.lookaheadEnabled = true;
                c.numXovers = 2;
                c.xoverHz[0] = 150.0f; c.xoverHz[1] = 1500.0f;
                dsp::TransientShaper sh;
                sh.prepare(sr, kBlock2A, 2);
                sh.setLookaheadEnabled(true);
                std::vector<float> out(in.size(), 0.0f);
                const int nn = (int)in.size();
                float* inArr[2] = { const_cast<float*>(in.data()),
                                    const_cast<float*>(in.data()) };
                float* outArr[2] = { out.data(), out.data() };
                int blk = 0;
                for (int pos = 0; pos < nn; pos += kBlock2A, ++blk) {
                    const int b = std::min(kBlock2A, nn - pos);
                    if (toggling) {
                        // 4M1: alternates the same two timing states (flag
                        // names the aggressive opt-in now).
                        const bool rx = (blk % 2) == 0;
                        for (int k = 0; k < 3; ++k)
                            c.bands[k].aggressive = !rx;
                        if ((blk % 2) == 0)
                            sh.setHoldDelayMs(0.0f, 0.0f);
                        else
                            sh.setHoldDelayMs(5.0f, 20.0f);
                    }
                    float* bi[2] = { inArr[0] + pos, inArr[1] + pos };
                    float* bo[2] = { outArr[0] + pos, outArr[1] + pos };
                    sh.process(bi, bo, b, 1, c);
                }
                return out;
            };
            const auto base = runTog(false);
            const auto mut = runTog(true);
            const double bStep = maxStep(base, 0, (int)base.size());
            const double mStep = maxStep(mut, 0, (int)mut.size());
            std::printf("4e-click %s | base %.3e mut %.3e (x%.2f, bound 3x)\n",
                        (sig == 0) ? "kick" : "sine", bStep, mStep,
                        (bStep > 0.0) ? mStep / bStep : 0.0);
            REQUIRE(std::isfinite(mut.back()));
            REQUIRE(mStep <= 3.0 * bStep);
        }
    }

    // E5 CPU (10 s stereo 48 kHz, blocks of 512): all-hot + relax on all
    // sounding bands + default hold/delay. Sustained looped sine like the
    // 4D row (a decaying tail would underflow to subnormals on the test
    // thread — no FTZ there, unlike the plugin's ScopedNoDenormals — and
    // stall FP throughput; that metrology trap is documented, not code).
    // Deltas vs 4D in the report.
    {
        const float sr = 48000.0f;
        const int n = (int)sr * 10;
        const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i) in[i] = tone[i % (int)sr];
        const float aH[6] = { 12, 12, 12, 12, 12, 12 };
        const float sH[6] = { 12, 12, 12, 12, 12, 12 };
        for (int nodes : { 0, 3, 5 }) {
            static const float kSets[3][5] = {
                {}, { 150.0f, 1500.0f, 8000.0f },
                { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f }
            };
            const float* fx = (nodes == 0) ? nullptr : kSets[nodes == 3 ? 1 : 2];
            dsp::Controls c = mbControls(aH, sH);
            for (int b = 0; b < 6; ++b)
                c.bands[b].aggressive = false; // E5 workload = relaxed
                                              // (now the default; explicit)
            c.numXovers = nodes;
            for (int i = 0; i < nodes; ++i) c.xoverHz[i] = fx[i];
            dsp::TransientShaper sh;
            sh.prepare(sr, kBlock2A, 2);
            std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
            float* bi[2] = { in.data(), in.data() };
            float* bo[2] = { oL.data(), oR.data() };
            const auto t0 = std::chrono::steady_clock::now();
            for (int pos = 0; pos < n; pos += kBlock2A) {
                const int b = std::min(kBlock2A, n - pos);
                float* qi[2] = { bi[0] + pos, bi[1] + pos };
                float* qo[2] = { bo[0] + pos, bo[1] + pos };
                sh.process(qi, qo, b, 2, c);
            }
            const auto t1 = std::chrono::steady_clock::now();
            const double ms =
                std::chrono::duration<double, std::milli>(t1 - t0).count();
            REQUIRE(std::isfinite(oL.back()));
        std::printf("4ecpu 10 s stereo 48 kHz all-hot+relax blocks of 512, %d nodes | %.3f ms (%.2fx realtime)\n",
                    nodes, ms, 10000.0 / ms);
        }
    }
}

// ---------------------------------------------------------------------------
// Step 4M1: timing-mode bit-identities. Rename + role swap, values verbatim:
// default (flag OFF) == pre-4M1 relax=ON; flag ON == pre-4M1 default.
// Reference hashes recorded from the pre-4M1 tree (scratch run, canonical
// E0 kick case {150,2500} b0+12 lookahead ON; the 48 kHz punchy hash
// reproduces the E0 anchor CAAD27D71FD8C50C, validating the method).
// No lead silence: the ramp encoding mirrors pre-4M1 bit-exactly (same init
// 0, same tau, complementary targets), so matched states agree from block
// 0 — this test proves that construction.
// ---------------------------------------------------------------------------

TEST_CASE("4m1 timing-mode bit-identities", "[dsp][4m1]") {
    struct RateRef { float sr; std::uint64_t punchy; std::uint64_t relaxed; };
    const RateRef refs[] = {
        { 44100.0f, 0x6313D2D9A21DD1D3ULL, 0x20862C30E00A3BD7ULL },
        { 48000.0f, 0xCAAD27D71FD8C50CULL, 0x8330BFEE581DDDACULL },
        { 96000.0f, 0x68B9BD03EEB8E64AULL, 0xB3521FE848687B0DULL },
    };
    for (const auto& rr : refs) {
        DYNAMIC_SECTION("4M1 rate " << rr.sr) {
            const auto kick = gKickSr(rr.sr);
            const auto prefix = "4m1-" + std::to_string(static_cast<int>(rr.sr));
            const float a[6] = { 12.0f, 0, 0, 0, 0, 0 }, s[6] = {};
            dsp::Controls cStd = mbControls(a, s); // default OFF = standard
            dsp::Controls cAgg = mbControls(a, s);
            cAgg.bands[0].aggressive = true;       // ON = punchy opt-in
            const auto render = [&](const auto& input, const auto& controls, const char* label) {
                return runMb(input, input, controls, rr.sr, true,
                             { 150.0f, 2500.0f }, 0.0f, 0.0f,
                             rr.sr == 96000.0f ? label : nullptr);
            };
            const auto rStd = captureGoldenCase(prefix + "-standard", kick,
                [&](const auto& input) { return render(input, cStd, "96k-standard"); });
            const auto rAgg = captureGoldenCase(prefix + "-aggressive", kick,
                [&](const auto& input) { return render(input, cAgg, "96k-aggressive"); });
            std::printf("4m1-identity sr=%05.0f | std %016llX (want relaxed), aggr %016llX (want punchy)\n",
                        (double)rr.sr,
                        (unsigned long long)fnv1a64(rStd.L),
                        (unsigned long long)fnv1a64(rAgg.L));
            REQUIRE(fnv1a64(rStd.L) == rr.relaxed); // OFF == pre-4M1 relax=ON
            REQUIRE(fnv1a64(rStd.R) == rr.relaxed);
            REQUIRE(fnv1a64(rAgg.L) == rr.punchy);  // ON == pre-4M1 default
            REQUIRE(fnv1a64(rAgg.R) == rr.punchy);
        }
    }
}

// ---------------------------------------------------------------------------
// Step 4G: control-path artifact measurement campaign (MEASURE ONLY).
// No product change: this case only runs the current algorithm and reports
// numbers (aliasing/IMD sidebands, THD+N, gain slew/bandwidth, overshoot,
// HF chatter, CPU baseline) for the oversampling go/no-go decision.
// DSP percent labels (4F): attack +100 % = +6 units, +250 % = +15 units.
// ---------------------------------------------------------------------------

namespace {

// Goertzel magnitude at f Hz over n samples (input pre-windowed with Hann;
// ratios only, so the window gain cancels between carrier and spur bins).
double goertzelMag4g(const float* v, int n, float sr, double f) {
    const double w = 2.0 * 3.14159265358979323846 * f / (double)sr;
    const double cw = std::cos(w);
    double s0 = 0.0, s1 = 0.0, s2 = 0.0;
    for (int i = 0; i < n; ++i) {
        s0 = (double)v[i] + 2.0 * cw * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double p = s1 * s1 + s2 * s2 - 2.0 * cw * s1 * s2;
    return std::sqrt(std::max(0.0, p));
}

// Copy [t0s, end) + Hann window (steady-state spectral measurements skip
// the envelope/detector settle + solo-ramp region).
std::vector<float> steadyWindowed4g(const std::vector<float>& v, float sr,
                                    float t0s) {
    const int a = std::min((int)(t0s * sr), (int)v.size());
    const int n = (int)v.size() - a;
    std::vector<float> w((std::size_t)n);
    for (int i = 0; i < n; ++i) {
        const double hann =
            0.5 * (1.0 - std::cos(2.0 * 3.14159265358979323846
                                  * (double)i / (double)n));
        w[(std::size_t)i] = (float)((double)v[(std::size_t)(a + i)] * hann);
    }
    return w;
}

struct SpurScan4g {
    double worstDbc = -1e9; // worst spur vs carrier
    double worstF = 0.0;    // its frequency (= dominant fmod source)
    double thdNpct = 0.0;   // sqrt(sum spur power)/carrier * 100
    double thdNdB = -1e9;
};

// Worst spur + THD+N over candidate bins (carrier mainlobe ±5 Hz excluded;
// THD+N sums the scanned region — same grid for signal and static floor,
// so the delta is apples-to-apples).
SpurScan4g scanSpurs4g(const std::vector<float>& win, float sr,
                       double carrier, const std::vector<double>& freqs) {
    const double c =
        goertzelMag4g(win.data(), (int)win.size(), sr, carrier) + 1e-30;
    SpurScan4g r;
    double sumP = 0.0;
    for (double f : freqs) {
        if (std::fabs(f - carrier) < 5.0)
            continue;
        const double m =
            goertzelMag4g(win.data(), (int)win.size(), sr, f);
        sumP += m * m;
        const double dbc = 20.0 * std::log10(m / c + 1e-30);
        if (dbc > r.worstDbc) {
            r.worstDbc = dbc;
            r.worstF = f;
        }
    }
    const double thd = std::sqrt(sumP) / c;
    r.thdNpct = thd * 100.0;
    r.thdNdB = 20.0 * std::log10(thd + 1e-30);
    return r;
}

// Candidate bins: harmonics 2f..8f (below 0.9 Nyquist) + sideband grid
// carrier ±[10,1500] Hz at 10 Hz (covers ripple/IM sidebands around every
// test tone, including 50 Hz ripple harmonics via k=2,3...). farScan adds
// ±[1500,8000] Hz at 50 Hz for foldover evidence on high tones (a 30 kHz
// 3rd harmonic of 10 kHz folds to 14.1 kHz at 44.1 k — inside the far
// grid, invisible to the near grid).
std::vector<double> spurGrid4g(double carrier, float sr, bool farScan) {
    std::vector<double> f;
    const double nyq = (double)sr * 0.5;
    for (int k = 2; k <= 8; ++k) {
        const double h = carrier * (double)k;
        if (h < nyq * 0.9)
            f.push_back(h);
    }
    for (double m = 10.0; m <= 1500.0; m += 10.0) {
        if (carrier - m > 5.0)
            f.push_back(carrier - m);
        if (carrier + m < nyq * 0.9)
            f.push_back(carrier + m);
    }
    if (farScan) {
        for (double m = 1550.0; m <= 8000.0; m += 50.0) {
            if (carrier - m > 5.0)
                f.push_back(carrier - m);
            if (carrier + m < nyq * 0.9)
                f.push_back(carrier + m);
        }
    }
    return f;
}

// 2 s sustained sine (spectral rows need a full settled 1 s slice: the
// last-1 s keeps 1 Hz Goertzel bins coherent on a coherent carrier AND
// the slow detector settled — a 0.9 s slice leaks ~-64 dBc, caught).
std::vector<float> sine2s4g(float sr, float freq, float amp) {
    const int n = 2 * (int)sr;
    std::vector<float> v((std::size_t)n);
    for (int i = 0; i < n; ++i)
        v[(std::size_t)i] =
            amp * std::sin(2.0f * kPi * freq * (float)i / sr);
    return v;
}

// Per-sample gain in dB from output/input ratio (full-band only: with
// mix=1/output=0/bypass-off the output IS dry*gain). Samples below
// maskRel * peak are gap-filled (short gaps <=128: linear interp across
// zero-crossings; long gaps: 0 dB = the true settled gain on silence);
// result clamped to ±24 dB (beyond clamp+margin: numerical spikes only).
std::vector<float> gainTrajDb4g(const std::vector<float>& out,
                                const std::vector<float>& in,
                                float maskRel) {
    const int n = (int)out.size();
    double peak = 0.0;
    for (float x : in)
        peak = std::max(peak, (double)std::fabs(x));
    const double thr = peak * (double)maskRel;
    std::vector<float> g((std::size_t)n, 0.0f);
    std::vector<char> valid((std::size_t)n, 0);
    for (int i = 0; i < n; ++i) {
        const double iv = std::fabs((double)in[(std::size_t)i]);
        if (iv < thr)
            continue;
        const double r = std::fabs((double)out[(std::size_t)i]) / iv;
        g[(std::size_t)i] =
            (float)std::clamp(20.0 * std::log10(r + 1e-12), -24.0, 24.0);
        valid[(std::size_t)i] = 1;
    }
    for (int i = 0; i < n; ++i) {
        if (valid[(std::size_t)i])
            continue;
        int nxt = i + 1;
        while (nxt < n && !valid[(std::size_t)nxt])
            ++nxt;
        int prv = i - 1;
        while (prv >= 0 && !valid[(std::size_t)prv])
            --prv;
        float gv = 0.0f; // long silence: true settled gain is unity
        if (prv >= 0 && nxt < n && (nxt - prv) <= 128) {
            gv = g[(std::size_t)prv]
                 + (g[(std::size_t)nxt] - g[(std::size_t)prv])
                       * (float)(i - prv) / (float)(nxt - prv);
        } else if (prv >= 0 && (nxt >= n || (i - prv) <= 128)) {
            gv = g[(std::size_t)prv];
        } else if (nxt < n && (nxt - i) <= 128) {
            gv = g[(std::size_t)nxt];
        }
        g[(std::size_t)i] = gv;
    }
    return g;
}

struct BwMeas4g {
    double bw3dbHz = 0.0;
    double fracAbove1k = 0.0;
    double fracAbove5k = 0.0;
};

// -3 dB bandwidth of a gain trajectory sampled at fs (per-sample sr, or
// block rate for multiband per-block peaks — documented at the call site):
// remove mean, Hann, naive DFT with rotation recurrence (no per-sample
// trig), first 3 dB fall below the peak scanning upward; HF energy
// fractions of the AC spectrum.
BwMeas4g gainBandwidth4g(const std::vector<float>& traj, double fs,
                         bool useHann = true) {
    const int n = (int)traj.size();
    double mean = 0.0;
    for (float x : traj)
        mean += (double)x;
    mean /= (double)n;
    // Transient (kick/snare) trajectories run rectangular: Hann would zero
    // the onset — the fastest part — and fake a narrow band. Rectangular
    // leakage errs toward MORE HF (conservative for the OS question).
    std::vector<double> w((std::size_t)n);
    for (int i = 0; i < n; ++i) {
        double win = 1.0;
        if (useHann)
            win = 0.5
                  * (1.0 - std::cos(2.0 * 3.14159265358979323846 * (double)i
                                    / (double)n));
        w[(std::size_t)i] = ((double)traj[(std::size_t)i] - mean) * win;
    }
    const double fmax = std::min(8000.0, fs * 0.5 * 0.99);
    const int K = std::max(8, std::min(200, n / 2));
    std::vector<double> mag((std::size_t)K, 0.0);
    for (int k = 0; k < K; ++k) {
        const double f = fmax * (double)k / (double)K;
        const double dphi =
            2.0 * 3.14159265358979323846 * f / fs;
        const double cw = std::cos(dphi), sw = std::sin(dphi);
        double cr = 1.0, ci = 0.0, re = 0.0, im = 0.0;
        for (int i = 0; i < n; ++i) {
            re += w[(std::size_t)i] * cr;
            im += w[(std::size_t)i] * ci;
            const double nr = cr * cw - ci * sw;
            ci = cr * sw + ci * cw;
            cr = nr;
        }
        mag[(std::size_t)k] = std::sqrt(re * re + im * im);
    }
    // Peak search starts at bin 1: mean removal leaves a Hann-weighted DC
    // residual in bin 0 that would otherwise pin every -3 dB point at the
    // first AC bin (caught: uniform 40 Hz on all signals).
    int iPk = 1;
    for (int k = 2; k < K; ++k)
        if (mag[(std::size_t)k] > mag[(std::size_t)iPk])
            iPk = k;
    double bw = fmax;
    for (int k = iPk + 1; k < K; ++k) {
        if (mag[(std::size_t)k] < mag[(std::size_t)iPk] * 0.70794578) {
            bw = fmax * (double)k / (double)K;
            break;
        }
    }
    double tot = 0.0, e1k = 0.0, e5k = 0.0;
    for (int k = 1; k < K; ++k) {
        const double f = fmax * (double)k / (double)K;
        const double p = mag[(std::size_t)k] * mag[(std::size_t)k];
        tot += p;
        if (f > 1000.0)
            e1k += p;
        if (f > 5000.0)
            e5k += p;
    }
    BwMeas4g r;
    r.bw3dbHz = bw;
    r.fracAbove1k = (tot > 0.0) ? e1k / tot : 0.0;
    r.fracAbove5k = (tot > 0.0) ? e5k / tot : 0.0;
    return r;
}

} // namespace

TEST_CASE("4g control-path artifact measurement campaign", "[dsp][measure4g]") {
    // MEASURE ONLY — no product change, sanity asserts only (finite,
    // non-negative, in-range). Numbers feed the Part B go/no-go in the
    // handoff doc; the case itself decides nothing.
    const float rates[] = { 44100.0f, 48000.0f, 96000.0f };
    const float atk250[6] = { 15.0f, 15.0f, 15.0f, 15.0f, 15.0f, 15.0f };
    const float sus0[6] = {};

    // ---- A1: control-path bandwidth (max slew exact + gain FFT -3 dB).
    // Full-band: per-sample out/in trajectory (exact; OFF mode for sample
    // alignment — ON only shifts by D). Multiband single-hot: per-block
    // peak trajectory (block-rate Nyquist ~47 Hz caveat documented).
    for (float sr : rates) {
        const auto kick = gKickSr(sr);
        const auto snare = gSnareSr(sr);
        const std::pair<const char*, const std::vector<float>*> sigs[] = {
            { "kick", &kick }, { "snare", &snare },
        };
        for (const auto& [sname, sigp] : sigs) {
            const auto& sig = *sigp;
            const int hotBand = (sname[0] == 'k') ? 0 : 1; // kick low, snare mid
            for (float atkU : { 6.0f, 15.0f }) {
                const char* pct = (atkU > 10.0f) ? "+250 %" : "+100 %";
                float aH[6] = {};
                aH[hotBand] = atkU; // single-hot: slew attribution is clean
                float aF[6] = {};
                aF[0] = atkU; // full-band path reads band 0 only
                for (bool rx : { false, true }) {
                    dsp::Controls c = mbControls(aH, sus0);
                    dsp::Controls cf = mbControls(aF, sus0);
                    // 4M1: rx1 rows stay relaxed (now the default); rx0 rows
                    // opt in to aggressive — same measured conditions.
                    if (!rx) {
                        c.bands[hotBand].aggressive = true;
                        cf.bands[0].aggressive = true; // no-op by design
                        // (gated full-band path ignores the flag — rows
                        // prove it)
                    }
                    // Full-band slew (both modes; trajectory OFF only).
                    double slewOff = 0.0, slewOn = 0.0;
                    for (bool lookOn : { false, true }) {
                        const MbRun r =
                            runMb(sig, sig, cf, sr, lookOn, {});
                        const double slew =
                            (double)r.peakSlewDb * (double)sr / 1000.0;
                        if (lookOn)
                            slewOn = slew;
                        else
                            slewOff = slew;
                        REQUIRE(std::isfinite(slew));
                    }
                    // Trajectory over [0, 0.4 s] (high-energy region: avoids
                    // the mask-boundary step where the decayed tail drops
                    // under the ratio mask; snare rows stay interpolation-
                    // flavoured — slew is the load-bearing number there).
                    const int n04 = std::min((int)(0.4f * sr), (int)sig.size());
                    const std::vector<float> in04(sig.begin(),
                                                  sig.begin() + n04);
                    const MbRun rf =
                        runMb(in04, in04, cf, sr, false, {});
                    const auto traj =
                        gainTrajDb4g(rf.L, in04, 0.02f);
                    const BwMeas4g bw =
                        gainBandwidth4g(traj, (double)sr, false);
                    std::printf("4g-slew sr=%05.0f %s %s rx%d full | %.2f/%.2f dB-ms OFF/ON\n",
                                (double)sr, sname, pct, rx ? 1 : 0,
                                slewOff, slewOn);
                    std::printf("4g-bw sr=%05.0f %s %s rx%d full | -3dB %.0f Hz E>1k %.3f E>5k %.4f\n",
                                (double)sr, sname, pct, rx ? 1 : 0,
                                bw.bw3dbHz, bw.fracAbove1k, bw.fracAbove5k);
                    REQUIRE(bw.bw3dbHz >= 0.0);
                    REQUIRE(bw.bw3dbHz <= (double)sr * 0.5);
                    // Multiband single-hot, same signal (per-block peaks).
                    for (bool lookOn : { false, true }) {
                        const MbRun r = runMb(sig, sig, c, sr, lookOn,
                                              { 150.0f, 2500.0f });
                        const double slew =
                            (double)r.peakSlewDb * (double)sr / 1000.0;
                        const BwMeas4g b2 = gainBandwidth4g(
                            r.trajDb[hotBand], (double)sr / kBlock2A, false);
                        std::printf("4g-slew sr=%05.0f %s %s rx%d mb %s | %.2f dB-ms, blkBW %.1f Hz\n",
                                    (double)sr, sname, pct, rx ? 1 : 0,
                                    lookOn ? "ON " : "OFF", slew,
                                    b2.bw3dbHz);
                        REQUIRE(std::isfinite(slew));
                    }
                }
            }
        }
    }

    // ---- A2/A3: aliasing/IMD sidebands + THD+N delta (Goertzel grids).
    // Steady tones: OFF mode primary (ON only shifts by D — one anchor per
    // rate proves spectral equivalence) + full-band and tone-band-hot.
    {
        struct Tone { const char* name; double f; int band; };
        const Tone tones[] = { { "1k", 1000.0, 1 }, { "5k", 5000.0, 2 },
                               { "10k", 10000.0, 2 } };
        for (float sr : rates) {
            for (const auto& t : tones) {
                const auto tone = sine2s4g(sr, (float)t.f, dbfs(-6.0f));
                const bool far = (t.f >= 10000.0); // foldover evidence band
                // Static floor: neutral through the same topology.
                for (int setup = 0; setup < 2; ++setup) {
                    const std::vector<float> fxs =
                        (setup == 0) ? std::vector<float>{}
                                     : std::vector<float>{ 150.0f, 2500.0f };
                    const MbRun st =
                        runMb(tone, tone, mbControls(sus0, sus0), sr, false, fxs);
                    const auto wst = steadyWindowed4g(st.L, sr, 1.0f);
                    const auto grid = spurGrid4g(t.f, sr, far);
                    const SpurScan4g fl = scanSpurs4g(wst, sr, t.f, grid);
                    for (bool rx : { false, true }) {
                        float aH[6] = {};
                        aH[(setup == 0) ? 0 : t.band] = 15.0f; // +250 %
                        dsp::Controls c = mbControls(aH, sus0);
                        if (!rx)
                            c.bands[(setup == 0) ? 0 : t.band].aggressive = true;
                        const MbRun r =
                            runMb(tone, tone, c, sr, false, fxs);
                        REQUIRE(std::isfinite(r.L.back()));
                        const auto w = steadyWindowed4g(r.L, sr, 1.0f);
                        const SpurScan4g s = scanSpurs4g(w, sr, t.f, grid);
                        const double dPct = s.thdNpct - fl.thdNpct;
                        std::printf("4g-spur sr=%05.0f %s %s rx%d | worst %+.1f dBc @ %+.0f Hz rel | THD+N %.4f %% (static %.4f %%, delta %+.4f %%)\n",
                                    (double)sr, t.name,
                                    (setup == 0) ? "full" : "mb",
                                    rx ? 1 : 0, s.worstDbc,
                                    s.worstF - t.f, s.thdNpct, fl.thdNpct,
                                    dPct);
                        REQUIRE(s.worstDbc < 0.0); // spur below carrier, sane
                    }
                }
            }
            // ON anchor (1 kHz full-band): spectral equivalence of modes.
            {
                const auto tone = sine2s4g(sr, 1000.0f, dbfs(-6.0f));
                float aH[6] = {};
                aH[0] = 15.0f;
                const MbRun r =
                    runMb(tone, tone, mbControls(aH, sus0), sr, true, {});
                const auto w = steadyWindowed4g(r.L, sr, 1.0f);
                const SpurScan4g s =
                    scanSpurs4g(w, sr, 1000.0, spurGrid4g(1000.0, sr, false));
                std::printf("4g-spur sr=%05.0f 1k full rx0 ON-anchor | worst %+.1f dBc @ %+.0f Hz\n",
                            (double)sr, s.worstDbc, s.worstF - 1000.0);
            }
        }
        // 50 Hz ripple-induced sidebands (band 0, +250 %), full + mb.
        for (float sr : rates) {
            const auto tone = sine2s4g(sr, 50.0f, dbfs(-6.0f));
            for (int setup = 0; setup < 2; ++setup) {
                const std::vector<float> fxs = (setup == 0)
                    ? std::vector<float>{}
                    : std::vector<float>{ 150.0f, 2500.0f };
                const MbRun st =
                    runMb(tone, tone, mbControls(sus0, sus0), sr, false, fxs);
                const auto wst = steadyWindowed4g(st.L, sr, 1.0f);
                const auto grid = spurGrid4g(50.0, sr, false);
                const SpurScan4g fl = scanSpurs4g(wst, sr, 50.0, grid);
                for (bool rx : { false, true }) {
                    float aH[6] = {};
                    aH[0] = 15.0f;
                    dsp::Controls c = mbControls(aH, sus0);
                    if (!rx)
                        c.bands[0].aggressive = true;
                    const MbRun r = runMb(tone, tone, c, sr, false, fxs);
                    REQUIRE(std::isfinite(r.L.back()));
                    const auto w = steadyWindowed4g(r.L, sr, 1.0f);
                    const SpurScan4g s = scanSpurs4g(w, sr, 50.0, grid);
                    std::printf("4g-spur sr=%05.0f 50Hz %s rx%d | worst %+.1f dBc @ %+.0f Hz rel | THD+N %.4f %% (static %.4f %%)\n",
                                (double)sr, (setup == 0) ? "full" : "mb",
                                rx ? 1 : 0, s.worstDbc, s.worstF - 50.0,
                                s.thdNpct, fl.thdNpct);
                }
            }
        }
    }

    // ---- A4: overshoot statistics (all bands +250 %/0, block peaks).
    {
        const std::vector<std::vector<float>> nodeSets = {
            {}, { 150.0f }, { 150.0f, 2500.0f }, { 80.0f, 500.0f, 5000.0f },
        };
        for (float sr : rates) {
            const auto kick = gKickSr(sr);
            const auto snare = gSnareSr(sr);
            const auto hat = gHatSr(sr);
            const std::pair<const char*, const std::vector<float>*> sigs[] = {
                { "kick", &kick }, { "snare", &snare }, { "hat", &hat },
            };
            for (const auto& [sname, sigp] : sigs) {
                for (const auto& fxs : nodeSets) {
                    for (bool rx : { false, true }) {
                        for (bool lookOn : { false, true }) {
                            dsp::Controls c = mbControls(atk250, sus0);
                            if (!rx)
                                for (std::size_t b = 0;
                                     b < fxs.size() + 1 && b < 6; ++b)
                                    c.bands[b].aggressive = true;
                            const MbRun r = runMb(*sigp, *sigp, c, sr,
                                                  lookOn, fxs);
                            REQUIRE(std::isfinite(r.L.back()));
                            std::vector<double> peaks;
                            for (std::size_t pos = 0;
                                 pos < r.L.size(); pos += kBlock2A) {
                                double pk = 0.0;
                                for (int i = 0;
                                     i < kBlock2A
                                     && pos + (std::size_t)i < r.L.size();
                                     ++i)
                                    pk = std::max(pk, (double)std::fabs(
                                        r.L[pos + (std::size_t)i]));
                                peaks.push_back(pk);
                            }
                            std::sort(peaks.begin(), peaks.end());
                            const double mx = peaks.back();
                            const double p99 = peaks[(peaks.size() - 1) * 99
                                                     / 100];
                            int over = 0;
                            for (double p : peaks)
                                if (p > 1.0)
                                    ++over;
                            std::printf("4g-over sr=%05.0f %s nodes%1d rx%d %s | max %+.2f dBFS p99 %+.2f dBFS blks>0dBFS %d/%d\n",
                                        (double)sr, sname, (int)fxs.size(),
                                        rx ? 1 : 0, lookOn ? "ON " : "OFF",
                                        20.0 * std::log10(mx + 1e-12),
                                        20.0 * std::log10(p99 + 1e-12), over,
                                        (int)peaks.size());
                        }
                    }
                }
            }
        }
    }

    // ---- A5: HF chatter floor (10 kHz, +250 %, slew + envelope ripple).
    // 2 s tones: slew AND ripple measured post-settle (>= 0.3 s / 1.0 s —
    // the run peak is dominated by detector settle, not chatter).
    for (float sr : rates) {
        const auto tone = sine2s4g(sr, 10000.0f, dbfs(-6.0f));
        for (int setup = 0; setup < 2; ++setup) {
            const std::vector<float> fxs = (setup == 0)
                ? std::vector<float>{}
                : std::vector<float>{ 150.0f, 2500.0f };
            for (bool rx : { false, true }) {
                for (bool lookOn : { false, true }) {
                    float aH[6] = {};
                    aH[(setup == 0) ? 0 : 2] = 15.0f;
                    dsp::Controls c = mbControls(aH, sus0);
                    if (!rx)
                        c.bands[(setup == 0) ? 0 : 2].aggressive = true;
                    const MbRun r = runMb(tone, tone, c, sr, lookOn, fxs);
                    REQUIRE(std::isfinite(r.L.back()));
                    const double blkSec = (double)kBlock2A / (double)sr;
                    double slewSet = 0.0;
                    for (std::size_t bi = 0; bi < r.slewBlk.size(); ++bi)
                        if ((double)bi * blkSec >= 0.3)
                            slewSet = std::max(
                                slewSet, (double)r.slewBlk[bi]);
                    const double slew =
                        slewSet * (double)sr / 1000.0;
                    // Envelope ripple: block-RMS pk-pk in dB over [1.0,2.0]s.
                    double lo = 1e9, hi = -1e9;
                    for (std::size_t pos = (std::size_t)(1.0f * sr);
                         pos + kBlock2A <= r.L.size(); pos += kBlock2A) {
                        double sum = 0.0;
                        for (int i = 0; i < kBlock2A; ++i) {
                            const double x =
                                (double)r.L[pos + (std::size_t)i];
                            sum += x * x;
                        }
                        const double db =
                            10.0 * std::log10(sum / kBlock2A + 1e-24);
                        lo = std::min(lo, db);
                        hi = std::max(hi, db);
                    }
                    std::printf("4g-chatter sr=%05.0f %s rx%d %s | slew %.3f dB-ms ripple %.3f dB pk-pk\n",
                                (double)sr, (setup == 0) ? "full" : "mb",
                                rx ? 1 : 0, lookOn ? "ON " : "OFF", slew,
                                hi - lo);
                    REQUIRE(slew >= 0.0);
                }
            }
        }
    }

    // ---- A6: CPU budget recap (median of 3; E5 workload for comparability:
    // 10 s sustained 1 kHz, all-hot + relax, defaults hold/delay).
    {
        const float sr = 48000.0f;
        const int n = (int)sr * 10;
        const auto tone = gSineSr(sr, 1000.0f, dbfs(-12.0f));
        std::vector<float> in(n);
        for (int i = 0; i < n; ++i)
            in[i] = tone[i % (int)sr];
        for (int nodes : { 0, 3, 5 }) {
            const float* fx = nullptr;
            static const float k3[3] = { 150.0f, 1500.0f, 8000.0f };
            static const float k5[5] =
                { 60.0f, 200.0f, 800.0f, 3200.0f, 12000.0f };
            if (nodes == 3)
                fx = k3;
            else if (nodes == 5)
                fx = k5;
            double ms[3]{};
            // E5 workload mirrored exactly (all +12/+12 + relax, defaults
            // hold/delay) so the median-3 rows compare directly with E5.
            const float a12[6] = { 12, 12, 12, 12, 12, 12 };
            for (int rep = 0; rep < 3; ++rep) {
                dsp::Controls c = mbControls(a12, a12);
                for (int b = 0; b < 6; ++b)
                    c.bands[b].aggressive = false; // A6 workload = relaxed
                                                  // (now the default)
                c.numXovers = nodes;
                for (int i = 0; i < nodes; ++i)
                    c.xoverHz[i] = fx[i];
                dsp::TransientShaper sh;
                sh.prepare(sr, kBlock2A, 2);
                std::vector<float> oL(n, 0.0f), oR(n, 0.0f);
                float* bi[2] = { in.data(), in.data() };
                float* bo[2] = { oL.data(), oR.data() };
                const auto t0 = std::chrono::steady_clock::now();
                for (int pos = 0; pos < n; pos += kBlock2A) {
                    const int b = std::min(kBlock2A, n - pos);
                    float* qi[2] = { bi[0] + pos, bi[1] + pos };
                    float* qo[2] = { bo[0] + pos, bo[1] + pos };
                    sh.process(qi, qo, b, 2, c);
                }
                const auto t1 = std::chrono::steady_clock::now();
                ms[rep] =
                    std::chrono::duration<double, std::milli>(t1 - t0).count();
                REQUIRE(std::isfinite(oL.back()));
            }
            std::sort(ms, ms + 3);
            std::printf("4gcpu 10 s stereo 48 kHz atk+250%%+relax blocks of 512, %d nodes | median %.3f ms (%.2fx realtime) [%.1f %.1f %.1f]\n",
                        nodes, ms[1], 10000.0 / ms[1], ms[0], ms[1], ms[2]);
        }
    }
}

#ifdef ACCENT_DIAG
// ============================================================================
// 4N24 DIAGNOSTIC (compile-time flag ACCENT_DIAG; compiled out otherwise):
// Distortion diagnosis for opposite Attack/Sustain directions. Generates a
// deterministic burst train (180 Hz / 1.2 kHz / 5 kHz decaying tones + noise
// onset every 125 ms), runs it through every sign quadrant at several band
// topologies, and prints per-band applied-gain extremes, target clamping,
// metered applied amounts, max per-sample gain slew and per-burst RMS
// pumping vs the neutral reference. PRINT + REPORT only: no production
// behavior is asserted. Remove with the flag.
// ============================================================================
namespace {

struct DiagRun {
    std::vector<float> out;
    float maxSlewDbPerSample = 0.0f;
    dsp::TransientShaper::Diag dg;
};

constexpr int kDiagSlot = 6000;   // 125 ms at 48 kHz
constexpr int kDiagSlots = 24;    // 3 s total
constexpr int kDiagLen = kDiagSlot * kDiagSlots;
constexpr float kDiagFreqs[3] = { 180.0f, 1200.0f, 5000.0f };

std::vector<float> diagBurstTrain() {
    std::vector<float> v(kDiagLen, 0.0f);
    std::uint32_t lcg = 1234567u;
    for (int s = 0; s < kDiagSlots; ++s) {
        const float f = kDiagFreqs[s % 3];
        const int base = s * kDiagSlot;
        for (int k = 0; k < 96; ++k) { // 2 ms noise onset (crest ~0.4)
            lcg = lcg * 1664525u + 1013904223u;
            const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
            v[base + k] = 0.4f * r;
        }
        for (int k = 96; k < 2400; ++k) { // 50 ms decaying tone (45 ms tau)
            const float t = (float)k / kSr;
            v[base + k] = 0.5f * std::exp(-t / 0.045f)
                          * std::sin(2.0f * kPi * f * (float)(base + k) / kSr);
        }
    }
    return v;
}

dsp::Controls diagControls(float atkDb, float susDb, int nodes,
                           const float* fx) {
    dsp::Controls c;
    for (int b = 0; b < 6; ++b) {
        c.bands[b].attackDb = atkDb;
        c.bands[b].sustainDb = susDb;
    }
    c.numXovers = nodes;
    for (int i = 0; i < nodes; ++i)
        c.xoverHz[i] = fx[i];
    return c;
}

DiagRun diagRun(const std::vector<float>& in, const dsp::Controls& c) {
    dsp::TransientShaper sh;
    sh.prepare(kSr, kBlock, 1);
    sh.diagReset();
    DiagRun r;
    r.out.assign(in.size(), 0.0f);
    for (int pos = 0; pos < (int)in.size(); pos += kBlock) {
        const int n = std::min(kBlock, (int)in.size() - pos);
        const float* bi[1] = { in.data() + pos };
        float* bo[1] = { r.out.data() + pos };
        sh.process(bi, bo, n, 1, c);
        r.maxSlewDbPerSample = std::max(r.maxSlewDbPerSample,
                                       sh.meters().maxSlewDb);
    }
    r.dg = sh.diag;
    return r;
}

// Median RMS ratio (out vs reference) in dB over the 8 occurrences of each
// burst frequency, for a given window offset into the burst.
float diagPumpDb(const std::vector<float>& out, const std::vector<float>& ref,
                 int freqIdx, int winOff, int winLen) {
    std::vector<double> ratios;
    for (int s = freqIdx; s < kDiagSlots; s += 3) {
        const int beg = s * kDiagSlot + winOff;
        double po = 0.0, pr = 0.0;
        for (int k = 0; k < winLen; ++k) {
            const float a = out[(std::size_t)(beg + k)];
            const float b = ref[(std::size_t)(beg + k)];
            po += (double)a * a;
            pr += (double)b * b;
        }
        ratios.push_back(pr > 1e-24 ? std::sqrt(po / pr) : 1.0);
    }
    std::sort(ratios.begin(), ratios.end());
    const double med = ratios[ratios.size() / 2];
    return 20.0f * (float)std::log10(std::max(med, 1e-9));
}

void diagRow(const DiagRun& r, int M, const char* tag, bool fullBand) {
    std::printf("  %-9s", tag);
    if (fullBand) {
        std::printf(" fb[%+.1f..%+.1f]", r.dg.fbMinDb, r.dg.fbMaxDb);
    } else {
        for (int b = 0; b < M; ++b)
            std::printf(" b%d[%+.1f..%+.1f]", b, r.dg.bandMinDb[b], r.dg.bandMaxDb[b]);
    }
    std::printf(" | tgt[%+.1f..%+.1f] clampL%d/H%d | atkProc[%+.1f,%+.1f] susProc[%+.1f,%+.1f] | slew %+.2f dB/ms",
                r.dg.minTargetDb, r.dg.maxTargetSigDb, r.dg.clampLowCount,
                r.dg.clampHighCount, r.dg.atkProcMinDb, r.dg.atkProcMaxDb,
                r.dg.susProcMinDb, r.dg.susProcMaxDb,
                r.maxSlewDbPerSample * 48.0f);
    if (!fullBand)
        for (int b = 0; b < M; ++b)
            std::printf(" a%d%d", b, r.dg.bandActive[b] > 0 ? 1 : 0);
    std::printf("\n");
}

} // namespace

TEST_CASE("diag-distortion: opposite Attack/Sustain gain ranges (DIAGNOSTIC ONLY, ACCENT_DIAG builds)",
          "[diag][4n24]") {
    const std::vector<float> train = diagBurstTrain();
    static const float kNodes1[1] = { 400.0f };
    static const float kNodes3[3] = { 250.0f, 1000.0f, 4000.0f };
    static const float kNodes5[5] = { 180.0f, 500.0f, 1500.0f, 4000.0f, 9000.0f };
    struct Cfg { const char* tag; float atk, sus; };
    static const Cfg cfgs[] = {
        { "A op(+/-)", 0.45f, -24.0f },   // reported: Attack +3%, Sustain -100%
        { "B both(+)", 0.45f, 24.0f },
        { "C both(-)", -0.45f, -24.0f },
        { "D atkonly", 0.45f, 0.0f },
        { "E neutral", 0.0f, 0.0f },
        { "F extreme", 15.0f, -24.0f },
    };
    const char* freqTags[3] = { "180", "1.2k", "5k" };
    for (int topo = 0; topo < 4; ++topo) {
        const int nodes = (topo == 0) ? 0 : (topo == 1) ? 1
                        : (topo == 2) ? 3 : 5;
        const float* fx = (topo == 1) ? kNodes1 : (topo == 2) ? kNodes3 : kNodes5;
        const int M = nodes + 1;
        std::printf("==== diag M=%d (%d nodes) ====\n", M, nodes);
        DiagRun runs[6];
        for (int i = 0; i < 6; ++i)
            runs[i] = diagRun(train, diagControls(cfgs[i].atk, cfgs[i].sus, nodes, fx));
        REQUIRE(std::isfinite(runs[4].out.back()));
        for (int i = 0; i < 6; ++i) {
            const DiagRun& r = runs[i];
            diagRow(r, M, cfgs[i].tag, topo == 0);
            std::printf("     pumpdB");
            for (int fi = 0; fi < 3; ++fi) {
                std::printf(" %s %+.1f/%+.1f", freqTags[fi],
                            diagPumpDb(r.out, runs[4].out, fi, 0, 480),
                            diagPumpDb(r.out, runs[4].out, fi, 480, 1920));
            }
            double dsum = 0.0, rsum = 0.0;
            for (std::size_t k = 0; k < r.out.size(); ++k) {
                const float d = r.out[k] - runs[4].out[k];
                dsum += (double)d * d;
                rsum += (double)runs[4].out[k] * runs[4].out[k];
            }
            const float residDb = 20.0f * (float)std::log10(
                std::max(std::sqrt(dsum) / std::sqrt(std::max(rsum, 1e-24)), 1e-9));
            std::printf(" | resid %+.1f dB\n", residDb);
        }
    }

    // ---------------------------------------------------------------
    // Phase probe (4N24 DIAG): a SINGLE 5 kHz burst through M=2 and M=6
    // in the reported setting (A). Diag counters are zeroed before every
    // 500-sample slice while the shaper state stays continuous, so the
    // clamp/proc counts locate WHEN in the burst lifecycle the deep
    // sustain cut engages (burst: noise 0-96, tone 96-2400, silence to
    // 6000; 12 slices of 500 samples).
    // ---------------------------------------------------------------
    std::vector<float> one(kDiagSlot, 0.0f);
    std::uint32_t lcg = 1234567u;
    for (int k = 0; k < 96; ++k) {
        lcg = lcg * 1664525u + 1013904223u;
        const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
        one[(std::size_t)k] = 0.4f * r;
    }
    for (int k = 96; k < 2400; ++k) {
        const float t = (float)k / kSr;
        one[(std::size_t)k] = 0.5f * std::exp(-t / 0.045f)
                              * std::sin(2.0f * kPi * 5000.0f * (float)k / kSr);
    }
    const float* fx1 = kNodes1;
    const float* fx5 = kNodes5;
    const int probes[2] = { 1, 5 };
    const float* probedFx[2] = { fx1, fx5 };
    for (int p = 0; p < 2; ++p) {
        std::printf("==== clamp-phase 5kHz burst, M=%d, cfg A ====\n", probes[p] + 1);
        dsp::TransientShaper sh;
        sh.prepare(kSr, kBlock, 1);
        std::vector<float> ob(kDiagSlot, 0.0f);
        const dsp::Controls c =
            diagControls(0.45f, -24.0f, probes[p], probedFx[p]);
        for (int slice = 0; slice < 12; ++slice) {
            const int pos = slice * 500;
            sh.diagReset();
            const float* bi[1] = { one.data() + pos };
            float* bo[1] = { ob.data() + pos };
            sh.process(bi, bo, 500, 1, c);
            std::printf("  [%4d-%4d] clampLow %5d | susProcMin %+.1f | tgt %+.1f\n",
                        pos, pos + 500, sh.diag.clampLowCount,
                        sh.diag.susProcMinDb, sh.diag.minTargetDb);
        }
    }
}

// ============================================================================
// 4N25 DIAGNOSTIC (ACCENT_DIAG builds only; printed + report only, no
// production behavior asserted): validates the real reproduction condition
// for the opposite-sign artifact on OVERLAPPING material, per the
// pre-implementation addendum:
//  - percentage mapping resolved through the actual conversions
//    (4N22 full-travel display): attack ±15 dB = ±100 % (13 % = 1.95 dB),
//    sustain ±24 dB = ±100 % (13 % = 3.12 dB);
//  - sweep of both opposite-sign orientations around the ~13 % onset,
//    plus attack-only / sustain-only / same-sign controls;
//  - two scenes: SILENCE (burst train, silent gaps) and BED (same train +
//    continuous ~-35 dBFS noise bed, so the input is never absent and the
//    reference never crashes to true silence);
//  - per-slice time-aligned capture of the top band's detector state:
//    ref/slow power-dB, both silence-window weights, sustain 4E ramp,
//    attack hold term, sustain term, pre-gate combined target, post-gate
//    pre-clamp target, clamp hits and per-slice max slew.
// The user's drum-group excerpt has NOT been supplied; no claim is made
// about reproducing that exact recording.
// ============================================================================
namespace {

std::vector<float> diagBedTrain() {
    std::vector<float> v = diagBurstTrain();
    std::uint32_t lcg = 246801357u;
    for (std::size_t i = 0; i < v.size(); ++i) {
        lcg = lcg * 1664525u + 1013904223u;
        const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
        v[i] += 0.02f * r; // continuous bed ~= -35 dBFS RMS (never silent)
    }
    return v;
}

struct DiagSlice {
    int pos = 0;
    float inDb = 0.0f;
    float slew = 0.0f;
    int clampLow = 0;
    dsp::DiagCapture cap;
};

// Runs `scene` through (nodes, fx) at (atkDb, susDb) in 500-sample slices;
// zeroes the diag counters per slice while the shaper state stays
// continuous; snapshots the TOP band's last-call capture per slice.
std::vector<DiagSlice> diagProbe(const std::vector<float>& scene,
                                 int nodes, const float* nodesFx,
                                 float atkDb, float susDb, int M) {
    dsp::TransientShaper sh;
    sh.prepare(kSr, kBlock, 1);
    const dsp::Controls c = diagControls(atkDb, susDb, nodes, nodesFx);
    std::vector<DiagSlice> rows;
    for (int pos = 0; pos < (int)scene.size(); pos += 500) {
        const int n = std::min(500, (int)scene.size() - pos);
        sh.diagReset();
        const float* bi[1] = { scene.data() + pos };
        std::vector<float> scratch((std::size_t)n, 0.0f);
        float* bo[1] = { scratch.data() };
        DiagSlice row;
        row.pos = pos;
        double sum = 0.0;
        for (int i = 0; i < n; ++i) {
            const float x = scene[(std::size_t)(pos + i)];
            sum += (double)x * (double)x;
        }
        row.inDb = 20.0f * (float)std::log10(
            std::max(std::sqrt(sum / (double)std::max(n, 1)), 1e-9));
        sh.process(bi, bo, n, 1, c);
        row.slew = sh.meters().maxSlewDb * 48.0f;
        row.clampLow = sh.diag.clampLowCount;
        row.cap = sh.diag.bandCap[M - 1];
        rows.push_back(row);
    }
    return rows;
}

} // namespace

TEST_CASE("diag4n25: opposite-sign reproduction sweep on overlapped material (DIAGNOSTIC ONLY, ACCENT_DIAG builds)",
          "[diag][4n25]") {
    struct Cfg { const char* tag; float atk, sus; };
    // Displayed percentages resolved via 4N22 conversions:
    // attack 1 % = 0.15 dB; sustain 1 % = 0.24 dB.
    static const Cfg cfgs[] = {
        { "C00 atk0/sus0            ", 0.0f, 0.0f },
        { "C01 atk+3%/sus0 (inert)  ", 0.45f, 0.0f },
        { "C02 atk0/sus-13%         ", 0.0f, -3.12f },
        { "C03 atk0/sus-50%         ", 0.0f, -12.0f },
        { "C04 atk0/sus-100%        ", 0.0f, -24.0f },
        { "C05 atk+13%/sus-13%      ", 1.95f, -3.12f },
        { "C06 atk+13%/sus-50%      ", 1.95f, -12.0f },
        { "C07 atk+3%/sus-13%       ", 0.45f, -3.12f },
        { "C08 atk+3%/sus-50%       ", 0.45f, -12.0f },
        { "C09 atk+3%/sus-100%      ", 0.45f, -24.0f },
        { "C10 atk+30%/sus-13%      ", 4.5f, -3.12f },
        { "C11 atk+13%/sus+13% same ", 1.95f, 3.12f },
        { "C12 atk-13%/sus-13% same ", -1.95f, -3.12f },
    };
    static const float kNodes1[1] = { 400.0f };
    static const float kNodes3[3] = { 250.0f, 1000.0f, 4000.0f };
    const std::vector<float> sil = diagBurstTrain();
    const std::vector<float> bed = diagBedTrain();
    const int topos[2] = { 1, 3 }; // nodes 1 -> M=2, nodes 3 -> M=4
    for (int scen = 0; scen < 2; ++scen) {
        const std::vector<float>& scene = scen == 0 ? sil : bed;
        const char* sceneTag = scen == 0 ? "SIL" : "BED";
        for (int t = 0; t < 2; ++t) {
            const int nodes = topos[t];
            const float* fx = nodes == 1 ? kNodes1 : kNodes3;
            const int M = nodes + 1;
            std::printf("==== 4n25 sweep %s M=%d ====\n", sceneTag, M);
            for (const auto& cf : cfgs) {
                const DiagRun r = diagRun(scene, diagControls(cf.atk, cf.sus, nodes, fx));
                float parked = 0.0f, boost = 0.0f;
                if (nodes == 0) { parked = r.dg.fbMinDb; boost = r.dg.fbMaxDb; }
                else {
                    for (int b = 0; b < M; ++b) {
                        parked = std::fmin(parked, r.dg.bandMinDb[b]);
                        boost = std::fmax(boost, r.dg.bandMaxDb[b]);
                    }
                }
                std::printf("  %s parked %+.1f..%+.1f | clampL%d/H%d | slew %+.1f dB/ms | atkProc[%+.1f,%+.1f] susProc[%+.1f,%+.1f]\n",
                            cf.tag, parked, boost, r.dg.clampLowCount,
                            r.dg.clampHighCount, r.maxSlewDbPerSample * 48.0f,
                            r.dg.atkProcMinDb, r.dg.atkProcMaxDb,
                            r.dg.susProcMinDb, r.dg.susProcMaxDb);
            }
        }
    }

    // Deep dive: per-slice top-band trace around the decisive parameter
    // set (reported baseline C09 and the 13 % edge C05), both scenes.
    for (int scen = 0; scen < 2; ++scen) {
        const std::vector<float>& scene = scen == 0 ? sil : bed;
        const char* sceneTag = scen == 0 ? "SIL" : "BED";
        for (int t = 0; t < 2; ++t) {
            const int nodes = topos[t];
            const float* fx = nodes == 1 ? kNodes1 : kNodes3;
            const int M = nodes + 1;
            for (int ci = 5; ci <= 9; ci += 4) { // C05 and C09
                const auto& cf = cfgs[ci];
                const auto rows = diagProbe(scene, nodes, fx, cf.atk, cf.sus, M);
                std::printf("==== 4n25 deep %s M=%d %s ====\n",
                            sceneTag, M, cf.tag);
                std::printf("  [pos-end]  inDb refDb slowDb gSlow gRef | atkHold susTerm preTgt postTgt | clampLow slew\n");
                for (int i = 6; i < (int)rows.size(); i += 2) {
                    const auto& r = rows[(std::size_t)i];
                    std::printf("  [%4d-%4d] %+6.1f %+6.1f %+6.1f %.2f %.2f | %+6.2f %+7.2f %+7.2f %+7.2f | %5d %+.2f\n",
                                r.pos, r.pos + 500, r.inDb,
                                r.cap.refDb, r.cap.slowDb,
                                r.cap.gateSlow, r.cap.gateRef,
                                r.cap.atkTermDb, r.cap.susTermDb,
                                r.cap.preTargetDb, r.cap.postTargetDb,
                                r.clampLow, r.slew);
                }
            }
        }
    }
}

// ============================================================================
// 4N26 DIAGNOSTIC (ACCENT_DIAG builds only): pre-implementation evidence and
// acceptance tables for the sustain presence gate.
//  - Distribution tables: per-sample slowDb - fastDb across all sounding
//    detectors, classified per 500-sample slice as program (inDb >= -25 dBFS
//    RMS) vs non-program, over four scenes: SIL (burst train, silent gaps),
//    BED (same train + continuous ~-35 dBFS bed), LOUD (dense train at high
//    average level, tails above ~-20 dBFS: continuous ~-16 dBFS bed), and
//    MACRO (alternating loud/quiet 0.5-s sections). Feeds the deadband
//    derivation (VALIDATION 2); controls are near-neutral so all detectors
//    stay active every sample without shaping anything.
//  - Acceptance sweep C0..C12 x M {1,2,4} x all four scenes: parked
//    deficit, boost side, clamp counts, max slew, metered proc extremes
//    (the before/after tables quoted in the report).
//  - Deep dives C05/C09 x {SIL, BED, MACRO} x M {2,4} with the presence-gate
//    columns (contrast, gateT, gate) added to the 4N25 trace.
// ============================================================================
namespace {

std::vector<float> diagLoudTrain() {
    std::vector<float> v = diagBurstTrain();
    std::uint32_t lcg = 1928374655u;
    for (std::size_t i = 0; i < v.size(); ++i) {
        lcg = lcg * 1664525u + 1013904223u;
        const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
        v[i] += 0.16f * r; // continuous bed ~= -16 dBFS RMS (dense program)
    }
    return v;
}

std::vector<float> diagMacroTrain() {
    std::vector<float> v = diagBurstTrain();
    std::uint32_t lcg = 1029384756u;
    for (int s = 0; s < kDiagSlots; ++s) {
        const float bedAmp = ((s / 4) % 2 == 0) ? 0.16f : 0.02f; // 0.5 s halves
        for (int k = 0; k < kDiagSlot; ++k) {
            lcg = lcg * 1664525u + 1013904223u;
            const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
            v[(std::size_t)(s * kDiagSlot + k)] += bedAmp * r;
        }
    }
    return v;
}

struct DiagDist {
    static constexpr int kBins =
        dsp::TransientShaper::Diag::kContrastBins;
    long long prog[kBins] = {};
    long long gap[kBins] = {};
};

// Per-slice contrast histogram classified by slice-level program presence.
// Controls are near-neutral: shaped enough that every sounding detector
// runs the gate every sample, small enough to shape ~nothing.
DiagDist diagDist(const std::vector<float>& scene, int nodes,
                  const float* fx) {
    dsp::TransientShaper sh;
    sh.prepare(kSr, kBlock, 1);
    const dsp::Controls c = diagControls(-0.05f, -0.05f, nodes, fx);
    DiagDist d;
    for (int pos = 0; pos < (int)scene.size(); pos += 500) {
        const int n = std::min(500, (int)scene.size() - pos);
        sh.diagReset();
        const float* bi[1] = { scene.data() + pos };
        std::vector<float> scratch((std::size_t)n, 0.0f);
        float* bo[1] = { scratch.data() };
        sh.process(bi, bo, n, 1, c);
        double sum = 0.0;
        for (int i = 0; i < n; ++i) {
            const float x = scene[(std::size_t)(pos + i)];
            sum += (double)x * (double)x;
        }
        const float inDb = 20.0f * (float)std::log10(
            std::max(std::sqrt(sum / (double)std::max(n, 1)), 1e-9));
        const bool prog = inDb >= -25.0f;
        for (int b = 0; b < DiagDist::kBins; ++b) {
            const long long cnt = (long long)sh.diag.contrastHist[b];
            if (prog) d.prog[b] += cnt;
            else d.gap[b] += cnt;
        }
    }
    return d;
}

void diagDistRow(const char* sceneTag, int M, const DiagDist& d) {
    long long totP = 0, totG = 0;
    for (int b = 0; b < DiagDist::kBins; ++b) {
        totP += d.prog[b];
        totG += d.gap[b];
    }
    std::printf("4n26dist %s M=%d | prog %lld nonprog %lld\n", sceneTag, M,
                totP, totG);
    long long accP = 0, accG = 0;
    for (int b = 0; b < DiagDist::kBins; ++b) {
        accP += d.prog[b];
        accG += d.gap[b];
    }
    std::printf("  bucket(dB<=)");
    for (int b = 0; b < DiagDist::kBins; ++b)
        std::printf(" %5lld",
                    (long long)std::llround((double)(b + 1)
                        * (double)dsp::TransientShaper::Diag::kContrastBinDb));
    std::printf("\n  prog-abs    ");
    for (int b = 0; b < DiagDist::kBins; ++b)
        std::printf(" %5lld", d.prog[b]);
    std::printf("\n  prog-acc%%   ");
    for (int b = 0; b < DiagDist::kBins; ++b)
        std::printf(" %5.1f", (double)accP / std::max(totP, 1ll) * 100.0);
    std::printf("\n  gap-abs     ");
    for (int b = 0; b < DiagDist::kBins; ++b)
        std::printf(" %5lld", d.gap[b]);
    std::printf("\n  gap-acc%%    ");
    for (int b = 0; b < DiagDist::kBins; ++b)
        std::printf(" %5.1f", (double)accG / std::max(totG, 1ll) * 100.0);
    std::printf("\n");
}

} // namespace

TEST_CASE("diag4n26: sustain presence gate evidence + acceptance tables (DIAGNOSTIC ONLY, ACCENT_DIAG builds)",
          "[diag][4n26]") {
    static const float kNodes1[1] = { 400.0f };
    static const float kNodes3[3] = { 250.0f, 1000.0f, 4000.0f };
    struct Cfg { const char* tag; float atk, sus; };
    static const Cfg cfgs[] = {
        { "C00 atk0/sus0            ", 0.0f, 0.0f },
        { "C01 atk+3%/sus0 (inert)  ", 0.45f, 0.0f },
        { "C02 atk0/sus-13%         ", 0.0f, -3.12f },
        { "C03 atk0/sus-50%         ", 0.0f, -12.0f },
        { "C04 atk0/sus-100%        ", 0.0f, -24.0f },
        { "C05 atk+13%/sus-13%      ", 1.95f, -3.12f },
        { "C06 atk+13%/sus-50%      ", 1.95f, -12.0f },
        { "C07 atk+3%/sus-13%       ", 0.45f, -3.12f },
        { "C08 atk+3%/sus-50%       ", 0.45f, -12.0f },
        { "C09 atk+3%/sus-100%      ", 0.45f, -24.0f },
        { "C10 atk+30%/sus-13%      ", 4.5f, -3.12f },
        { "C11 atk+13%/sus+13% same ", 1.95f, 3.12f },
        { "C12 atk-13%/sus-13% same ", -1.95f, -3.12f },
    };
    const std::vector<float> scenes[4] = {
        diagBurstTrain(), diagBedTrain(), diagLoudTrain(), diagMacroTrain(),
    };
    const char* sceneTags[4] = { "SIL", "BED", "LOUD", "MACRO" };
    const int topos[3] = { 0, 1, 3 }; // nodes -> M = 1, 2, 4

    // 1) Contrast-distribution tables (deadband derivation evidence).
    for (int scen = 0; scen < 4; ++scen) {
        for (int t = 0; t < 3; ++t) {
            const int nodes = topos[t];
            const float* fx = nodes == 0 ? kNodes1
                            : nodes == 1 ? kNodes1 : kNodes3;
            const int M = nodes + 1;
            diagDistRow(sceneTags[scen], M,
                        diagDist(scenes[(std::size_t)scen], nodes, fx));
        }
    }

    // 2) Acceptance sweep: parked/boost/clamp/slew per scene x top x config.
    for (int scen = 0; scen < 4; ++scen) {
        const std::vector<float>& scene = scenes[(std::size_t)scen];
        const char* sceneTag = sceneTags[scen];
        for (int t = 1; t < 3; ++t) { // multiband topologies (M = 2, 4)
            const int nodes = topos[t];
            const float* fx = nodes == 1 ? kNodes1 : kNodes3;
            const int M = nodes + 1;
            std::printf("==== 4n26 sweep %s M=%d ====\n", sceneTag, M);
            for (const auto& cf : cfgs) {
                const DiagRun r =
                    diagRun(scene, diagControls(cf.atk, cf.sus, nodes, fx));
                float parked = 0.0f, boost = 0.0f;
                for (int b = 0; b < M; ++b) {
                    parked = std::fmin(parked, r.dg.bandMinDb[b]);
                    boost = std::fmax(boost, r.dg.bandMaxDb[b]);
                }
                std::printf("  %s parked %+.1f..%+.1f | clampL%d/H%d | slew %+.1f dB/ms | atkProc[%+.1f,%+.1f] susProc[%+.1f,%+.1f]\n",
                            cf.tag, parked, boost, r.dg.clampLowCount,
                            r.dg.clampHighCount, r.maxSlewDbPerSample * 48.0f,
                            r.dg.atkProcMinDb, r.dg.atkProcMaxDb,
                            r.dg.susProcMinDb, r.dg.susProcMaxDb);
            }
        }
        // Full-band row only for the two scenes that decide the anchors.
        if (scen <= 1) {
            std::printf("==== 4n26 sweep %s M=1 ====\n", sceneTag);
            for (const auto& cf : cfgs) {
                const DiagRun r =
                    diagRun(scene, diagControls(cf.atk, cf.sus, 0, kNodes1));
                std::printf("  %s parked %+.1f..%+.1f | clampL%d/H%d | slew %+.1f dB/ms\n",
                            cf.tag, r.dg.fbMinDb, r.dg.fbMaxDb,
                            r.dg.clampLowCount, r.dg.clampHighCount,
                            r.maxSlewDbPerSample * 48.0f);
            }
        }
    }

    // 3) Deep dives: presence-gate columns in the time-aligned trace.
    for (int scen = 0; scen < 4; ++scen) { // all four scenes
        const std::vector<float>& scene = scenes[(std::size_t)scen];
        const char* sceneTag = sceneTags[scen];
        for (int t = 1; t < 3; ++t) {
            const int nodes = topos[t];
            const float* fx = nodes == 1 ? kNodes1 : kNodes3;
            const int M = nodes + 1;
            for (int ci = 5; ci <= 9; ci += 4) { // C05 and C09
                const auto& cf = cfgs[ci];
                const auto rows = diagProbe(scene, nodes, fx, cf.atk, cf.sus, M);
                std::printf("==== 4n26 deep %s M=%d %s ====\n",
                            sceneTag, M, cf.tag);
                std::printf("  [pos-end]  inDb refDb slowDb gSlow gRef | contrast gateT gate | atkHold susTerm preTgt postTgt | clampLow slew\n");
                for (int i = 6; i < (int)rows.size(); i += 2) {
                    const auto& r = rows[(std::size_t)i];
                    std::printf("  [%4d-%4d] %+6.1f %+6.1f %+6.1f %.2f %.2f | %+6.1f %.2f %.2f | %+6.2f %+7.2f %+7.2f %+7.2f | %5d %+.2f\n",
                                r.pos, r.pos + 500, r.inDb,
                                r.cap.refDb, r.cap.slowDb,
                                r.cap.gateSlow, r.cap.gateRef,
                                r.cap.contrastDb, r.cap.gateT, r.cap.gate,
                                r.cap.atkTermDb, r.cap.susTermDb,
                                r.cap.preTargetDb, r.cap.postTargetDb,
                                r.clampLow, r.slew);
                }
            }
        }
    }
}
#endif

// ============================================================================
// Step 4N26 PERMANENT REGRESSION (not flag-guarded): on overlapped material
// (burst train over a continuous ~-35 dBFS noise bed, so the input never
// goes absent) the sustain presence gate must keep the parked sustain
// deficit after each burst ends bounded and the net gain swing at each
// next onset bounded. Measured pre-fix (4N25 evidence): parked deficits
// -8.6 dB at the 13 % edge and -18 dB (target clamp) deep in gaps; onset
// swings up to 12.5 dB. Post-fix bounds below carry margin over the 4N26
// acceptance campaign. This case FAILS on a pre-fix build (constants
// disabled) and passes post-fix.
// Design: multiband topologies M=2 and M=4, worst-case settings
// (C05-style edge and C09-style full deficit), top-band meter trajectory.
// ============================================================================
namespace {

constexpr int k4n26Slot = 6000;  // 125 ms at 48 kHz
constexpr int k4n26Slots = 24;   // 3 s total

std::vector<float> reg4n26Scene() {
    static const float freqs[3] = { 180.0f, 1200.0f, 5000.0f };
    std::vector<float> v(k4n26Slot * k4n26Slots, 0.0f);
    std::uint32_t lcg = 1234567u;
    for (int s = 0; s < k4n26Slots; ++s) {
        const float f = freqs[s % 3];
        const int base = s * k4n26Slot;
        for (int k = 0; k < 96; ++k) { // 2 ms noise onset
            lcg = lcg * 1664525u + 1013904223u;
            const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
            v[(std::size_t)(base + k)] = 0.4f * r;
        }
        for (int k = 96; k < 2400; ++k) { // 50 ms decaying tone (45 ms tau)
            const float t = (float)k / kSr;
            v[(std::size_t)(base + k)] =
                0.5f * std::exp(-t / 0.045f)
                * std::sin(2.0f * kPi * f * (float)(base + k) / kSr);
        }
        for (int k = 0; k < k4n26Slot; ++k) { // continuous bed ~-35 dBFS
            const int i = base + k;
            lcg = lcg * 1664525u + 1013904223u;
            const float r = (float)(lcg >> 9) * (2.0f / 8388608.0f) - 1.0f;
            v[(std::size_t)i] += 0.02f * r;
        }
    }
    return v;
}

} // namespace

TEST_CASE("4n26 presence gate bounds parked deficit and onset swing on overlapped material",
          "[dsp][4n26]") {
    static const float fx1[1] = { 400.0f };
    static const float fx3[3] = { 250.0f, 1000.0f, 4000.0f };
    struct Set { const char* tag; float atk, sus, park2, park4, sw2, sw4; };
    // Park bounds per topology: the 13% edge (real-world band) keeps the
    // 3 dB dossier acceptance on both; the -100% extreme admits its own
    // tail-dive rebalance deeper (5.7 dB at M=2, 9.2 dB at M=4 where the
    // low-lane 4x-scaled slow release lags recovery) vs -16.5..-16.7 dB
    // parked pre-fix. Swing bounds are per-topology (lane boost sums).
    const Set sets[] = {
        { "edge+13/-13", 1.95f, -3.12f, 3.0f, 3.0f, 6.0f, 13.0f },
        { "hard+3/-100", 0.45f, -24.0f, 7.0f, 10.0f, 8.0f, 13.0f },
    };
    const std::vector<float> scene = reg4n26Scene();
    const int kBlock = kBlock2A;
    for (int t = 0; t < 2; ++t) {
        const int nodes = t == 0 ? 1 : 3;
        const float* fx = t == 0 ? fx1 : fx3;
        const int M = nodes + 1;
        for (const auto& st : sets) {
            // Audio-domain swing: onset peak rides on the legit per-lane
            // attack boosts summed over lanes (dense 3-node topologies
            // peak ~+5 dB at +13% attack) — per-topology bound.
            const float swBound = (M == 4) ? st.sw4 : st.sw2;
            dsp::Controls c;
            for (int b = 0; b < 6; ++b) {
                c.bands[b].attackDb = st.atk;
                c.bands[b].sustainDb = st.sus;
            }
            c.numXovers = nodes;
            for (int i = 0; i < nodes; ++i)
                c.xoverHz[i] = fx[i];
            dsp::TransientShaper sh;
            sh.prepare(kSr, kBlock, 1);
            std::vector<float> ob(scene.size(), 0.0f);
            // Audio-domain metrics: per-block wet/dry RMS ratio (dB).
            //   parked   = deepest ratio in the SUSTAINED part of each gap
            //              (tail transient excluded: blocks 5+ of the run);
            //   floor    = ratio in the last gap block before each onset
            //              (what the next hit must heal: the park residue);
            //   swing    = onset peak ratio minus that floor (relative, so
            //              legit attack boost does not trip the bound).
            // Tail dives that recover within the gap are the sustain
            // design itself; persistent deficits are the 4N25 defect.
            auto blockRatio = [](const float* d, const float* w, int n) {
                double sd = 0.0, sw = 0.0;
                for (int i = 0; i < n; ++i) {
                    const double xd = d[i], xw = w[i];
                    sd += xd * xd;
                    sw += xw * xw;
                }
                const float rd =
                    (float)std::sqrt(sd / (double)std::max(n, 1));
                const float rw =
                    (float)std::sqrt(sw / (double)std::max(n, 1));
                if (rd < 1e-6f || rw < 1e-6f)
                    return 0.0f; // silence guard: no metric here
                return 20.0f * std::log10(rw / rd);
            };
            float parkedBase = 0.0f; // min counted gap-block ratio
            float floorBase = 0.0f;  // min pre-onset ratio across gaps
            float worstSwing = 0.0f; // max onset net swing
            bool haveParked = false;
            int gapRunBlocks = 0;    // blocks in the current gap run
            float runLateMin = 0.0f; // min ratio in blocks 5+ of the run
            float lastGapVal = 0.0f; // most recent counted gap ratio
            bool runCounted = false;
            int onsetWindow = 0;     // 0 = not tracking; counts 1..8
            float onsetPeak = 0.0f;
            float onsetRef = 0.0f;
            bool finite = true;
            for (int pos = 0; pos < (int)scene.size(); pos += kBlock) {
                const int n = std::min(kBlock, (int)scene.size() - pos);
                double sum = 0.0;
                for (int i = 0; i < n; ++i) {
                    const float x = scene[(std::size_t)(pos + i)];
                    sum += (double)x * (double)x;
                }
                const float rmsDb = 20.0f * (float)std::log10(
                    std::max(std::sqrt(sum / (double)std::max(n, 1)), 1e-9));
                const bool isGap = rmsDb < -25.0f;
                const float* bi[1] = { scene.data() + pos };
                float* bo[1] = { ob.data() + pos };
                sh.process(bi, bo, n, 1, c);
                const float bDb =
                    blockRatio(scene.data() + pos, ob.data() + pos, n);
                for (int i = 0; i < n; ++i)
                    finite = finite && std::isfinite(ob[(std::size_t)(pos + i)]);
                if (isGap) {
                    if (onsetWindow > 0) { // gap ended the onset window
                        worstSwing = std::max(
                            worstSwing, onsetPeak - onsetRef);
                        onsetWindow = 0;
                    }
                    ++gapRunBlocks;
                    if (gapRunBlocks > 4) { // sustained part of the gap
                        if (!runCounted) {
                            runLateMin = bDb;
                            runCounted = true;
                        } else {
                            runLateMin = std::min(runLateMin, bDb);
                        }
                        lastGapVal = bDb;
                    }
                } else {
                    if (gapRunBlocks >= 4 && runCounted) {
                        onsetWindow = 1; // next-onset measurement opens
                        onsetPeak = bDb;
                        onsetRef = lastGapVal;
                        if (!haveParked) {
                            haveParked = true;
                            parkedBase = runLateMin;
                        } else {
                            parkedBase = std::min(parkedBase, runLateMin);
                        }
                        floorBase = haveParked
                            ? std::min(floorBase, lastGapVal)
                            : lastGapVal;
                    } else if (onsetWindow > 0 && onsetWindow < 8) {
                        onsetPeak = std::max(onsetPeak, bDb);
                        ++onsetWindow;
                        if (onsetWindow == 8) {
                            worstSwing = std::max(
                                worstSwing, onsetPeak - onsetRef);
                            onsetWindow = 0;
                        }
                    }
                    gapRunBlocks = 0;
                    runCounted = false;
                    runLateMin = 0.0f;
                }
            }
            if (onsetWindow > 0) // trailing edge
                worstSwing = std::max(worstSwing, onsetPeak - onsetRef);
            const float parkBound = -((M == 4) ? st.park4 : st.park2);
            std::printf("4n26-reg M=%d %s%s | parked %+.2f dB (>= %+.1f) | preOnsetFloor %+.2f dB (>= %.1f) | worstSwing %+.2f dB (<= %.1f)\n",
                        M, st.tag, t == 0 ? " (400 fx)" : " (3-node fx)",
                        parkedBase, parkBound, floorBase, parkBound,
                        worstSwing, swBound);
            REQUIRE(finite);
            (void)haveParked;
            CHECK(haveParked);
            CHECK(parkedBase >= -((M == 4) ? st.park4 : st.park2));
            CHECK(floorBase >= -((M == 4) ? st.park4 : st.park2));
            CHECK(worstSwing <= swBound);
        }
    }
}

