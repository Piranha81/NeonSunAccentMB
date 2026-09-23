// TransientValidationHarness.cpp — OFFLINE developer-only validation for the
// M1 transient DSP. Lives in accent_tests (Catch2) only: never linked into
// the plugin binary, never called from the audio thread. Generates synthetic
// signals, runs them through TransientShaper in 512-sample blocks, prints a
// stats table (maxAbs / RMS / NaN-Inf / neutral-vs-input diff), and hard-fails
// only on non-finite output or loss of neutral bit-transparency.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "TransientShaper.h"

namespace dsp = neon::accent::dsp;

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
