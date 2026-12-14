// Crossover.cpp — variable LR4 tree implementation.
#include "Crossover.h"

#include <algorithm>

namespace neon::accent::dsp {

namespace {

// 2nd-order Butterworth Q (both LR4 sections share it).
constexpr float kButterQ = 0.70710678f;

} // namespace

void Crossover::design(float sampleRate, float freqHz,
                       Bank::Coeffs& lp, Bank::Coeffs& hp) noexcept {
    float f = (freqHz < 1.0f) ? 1.0f : freqHz;
    const float nyq = sampleRate * 0.5f;
    if (f >= nyq)
        f = nyq * 0.999f;
    // RBJ cookbook lowpass/highpass, Q = 1/sqrt(2).
    const float w0 = 2.0f * 3.14159265358979323846f * f / sampleRate;
    const float c = std::cos(w0);
    const float s = std::sin(w0);
    const float alpha = s / (2.0f * kButterQ);
    const float a0 = 1.0f + alpha;
    const float a1 = -2.0f * c / a0;
    const float a2 = (1.0f - alpha) / a0;
    const float omc = 1.0f - c;
    lp.b0 = 0.5f * omc / a0;
    lp.b1 = omc / a0;
    lp.b2 = lp.b0;
    lp.a1 = a1;
    lp.a2 = a2;
    const float opc = 1.0f + c;
    hp.b0 = 0.5f * opc / a0;
    hp.b1 = -opc / a0;
    hp.b2 = hp.b0;
    hp.a1 = a1;
    hp.a2 = a2;
}

void Crossover::retuneTarget(Bank& b, int count, const float* hz) noexcept {
    b.count = std::clamp(count, 0, kMaxXovers);
    for (int i = 0; i < b.count; ++i)
        b.freqs[(std::size_t)i] = hz[i];
}

void Crossover::retuneCoeffs(Bank& b, float sampleRate, int count,
                             const float* hz) noexcept {
    if (sampleRate <= 0.0f)
        return; // pre-prepare: record config only (prepare zeroes it anyway)
    for (int i = 0; i < std::clamp(count, 0, kMaxXovers); ++i)
        design(sampleRate, hz[i], b.lp[(std::size_t)i], b.hp[(std::size_t)i]);
}

void Crossover::prepare(float sampleRate, int numChannels, float fadeMs,
                      float slewOctPerSec) noexcept {
    sampleRate_ = sampleRate;
    slewOctPerSec_ = (slewOctPerSec > 0.0f) ? slewOctPerSec : 40.0f;
    const int nch = std::max(numChannels, 1);
    channels_.clear();
    channels_.resize((std::size_t)nch);
    for (auto& ch : channels_) {
        for (auto& bank : ch.st)
            for (auto& node : bank)
                for (float& v : node)
                    v = 0.0f;
        for (auto& bank : ch.cst)
            for (auto& band : bank)
                for (auto& node : band)
                    for (float& v : node)
                        v = 0.0f;
        ch.blend.prepare(sampleRate, fadeMs);
        ch.blend.reset(1.0f); // settled passthrough (zero nodes by default)
    }
    pBank_ = Bank{};
    sBank_ = Bank{};
    sCount_ = 0;
    blending_ = false;
    for (float& v : slewHz_)
        v = 0.0f;
}

void Crossover::reset() noexcept {
    for (auto& ch : channels_) {
        for (auto& bank : ch.st)
            for (auto& node : bank)
                for (float& v : node)
                    v = 0.0f;
        for (auto& bank : ch.cst)
            for (auto& band : bank)
                for (auto& node : band)
                    for (float& v : node)
                        v = 0.0f;
        ch.blend.reset(1.0f);
    }
    pBank_ = Bank{};
    sBank_ = Bank{};
    sCount_ = 0;
    blending_ = false;
    for (float& v : slewHz_)
        v = 0.0f;
}

bool Crossover::setTarget(int count, const float* hz, int blockSize) noexcept {
    count = std::clamp(count, 0, kMaxXovers);
    bool restarted = false;
    // Settle check first: a completed blend leaves S as the sounding bank.
    if (blending_) {
        bool settled = true;
        for (const auto& ch : channels_) {
            if (ch.blend.current() < 1.0f - 1e-4f) { settled = false; break; }
        }
        if (settled)
            blending_ = false;
    }
    // Target-key change (count or any frequency) drives flights; the slew
    // morph below advances on EVERY call so held targets keep converging.
    bool keyChanged = (count != sBank_.count);
    if (!keyChanged) {
        for (int i = 0; i < count; ++i) {
            if (sBank_.freqs[(std::size_t)i] != hz[i]) { keyChanged = true; break; }
        }
    }
    // Topology changes always (re)start the flight from the current sound:
    // a fresh tree's new-node transient would otherwise slam in at a nearly
    // settled blend weight. Frequency morphs continue the running blend so
    // fast slews track without relocking.
    const bool topoChanged = (count != sBank_.count);
    if (keyChanged && (!blending_ || topoChanged)) {
        // Snapshot the current sound into P, restart the blend from it
        // (a = 0): the output never snaps (P == old S, bit-exact).
        pBank_ = sBank_;
        for (auto& ch : channels_) {
            for (int b = 0; b < kMaxXovers; ++b)
                for (int v = 0; v < 8; ++v)
                    ch.st[0][b][v] = ch.st[1][b][v];
            for (int band = 0; band <= kMaxXovers; ++band)
                for (int nd = 0; nd < kMaxXovers; ++nd)
                    for (int v = 0; v < 8; ++v)
                        ch.cst[0][band][nd][v] = ch.cst[1][band][nd][v];
            ch.blend.reset(0.0f);
            ch.blend.setTarget(1.0f);
        }
        blending_ = true;
        restarted = true;
    }
    // Record the target key, then advance the effective (slewed) freqs and
    // retune S from them (re-targets mid-flight keep continuity: the blend
    // factor is never snapped). Newly activated slots snap to target (no
    // valid history to glide from); sounding slots glide at most the
    // per-block octave step, so coefficients never teleport even under
    // block-rate full-range automation. S states are ALWAYS preserved —
    // even across node-count changes: snapping them to zero would jump the
    // output instantaneously (biquad output depends on states directly),
    // leaking through any nonzero blend weight. Old states in new filters
    // give a bounded transient that decays with the new time constants
    // while the output blend masks the convergence.
    const int oldCount = sBank_.count;
    retuneTarget(sBank_, count, hz);
    bool moved = false;
    if (count > 0) {
        if (sampleRate_ <= 0.0f) {
            for (int i = 0; i < count; ++i)
                slewHz_[i] = (hz[i] < 1.0f) ? 1.0f : hz[i];
            moved = true;
        } else {
            const float maxStep =
                slewOctPerSec_ * (float)std::max(blockSize, 1) / sampleRate_;
            for (int i = 0; i < count; ++i) {
                const float t = (hz[i] < 1.0f) ? 1.0f : hz[i];
                if (i >= oldCount) {
                    if (slewHz_[i] != t) { slewHz_[i] = t; moved = true; }
                    continue; // fresh slot: snap (masked by blend-from-0)
                }
                float cur = slewHz_[i];
                if (cur < 1.0f)
                    cur = t; // no valid history (e.g. after prepare): snap
                const float d =
                    std::clamp(std::log2(t) - std::log2(cur), -maxStep, maxStep);
                const float nv = std::exp2(std::log2(cur) + d);
                if (nv != cur) { slewHz_[i] = nv; moved = true; }
            }
        }
    }
    if (moved)
        retuneCoeffs(sBank_, sampleRate_, count, slewHz_);
    sCount_ = sBank_.count;
    return restarted;
}

float Crossover::runPair(const Bank::Coeffs& k, float* st, float x) noexcept {
#ifdef ACCENT_DF2T_PROBE
#pragma clang fp contract(off)
#endif
    // One LR4 pair: two identical cascaded DF2T sections, states st[0..3].
    float t = k.b0 * x + st[0];
    st[0] = k.b1 * x - k.a1 * t + st[1];
    st[1] = k.b2 * x - k.a2 * t;
    float y = k.b0 * t + st[2];
    st[2] = k.b1 * t - k.a1 * y + st[3];
    st[3] = k.b2 * t - k.a2 * y;
    return y;
}

float Crossover::runComp(const Bank& b, int node, float* st, float x) noexcept {
    // Pair-sum S_j = LP4_j + HP4_j (the all-pass compensation factor at
    // node j): both cascades evaluated on x with independent states
    // (st[0..3] LP path, st[4..7] HP path) and added. Uses the node's own
    // lp/hp coefficients — no new coefficient math anywhere.
    const auto& lp = b.lp[(std::size_t)node];
    const auto& hp = b.hp[(std::size_t)node];
    return runPair(lp, st, x) + runPair(hp, st + 4, x);
}

float Crossover::evalBank(const Bank& b, int bankIdx, int ch, float x,
                          float* bands) noexcept {
    Channel& chs = channels_[(std::size_t)ch];
    // Phase-aligned network: shared HP chain (h[i+1] = HP_i(h[i])), one LP
    // pair per band edge, and pair-sum compensation for every boundary
    // above each band's top edge. Band k (0-indexed) therefore crosses
    // every boundary exactly once, and the ensemble sums to the product of
    // the pair-sums (one common allpass — exact flat reconstruction).
    // Band magnitudes equal the nested-tree shapes; only phases are fixed.
    float h = x;
    float lo[kMaxXovers]{};
    int n = 0;
    for (; n < b.count; ++n) {
        lo[(std::size_t)n] =
            runPair(b.lp[(std::size_t)n], chs.st[bankIdx][n], h);
        h = runPair(b.hp[(std::size_t)n], chs.st[bankIdx][n] + 4, h);
    }
    bands[n] = h; // top band: HP pairs only
    for (int k = 0; k < n; ++k) {
        float y = lo[(std::size_t)k];
        for (int j = k + 1; j < n; ++j)
            y = runComp(b, j, chs.cst[bankIdx][k][j], y);
        bands[k] = y;
    }
    return h; // top band (callers sum bands[0..count] themselves)
}

float Crossover::evalBankSum(const Bank& b, int bankIdx, int ch, float x) noexcept {
    float bands[kMaxXovers + 1]{};
    evalBank(b, bankIdx, ch, x, bands);
    float sum = 0.0f;
    for (int i = 0; i <= b.count; ++i)
        sum += bands[i];
    return sum;
}

float Crossover::processSample(int chIdx, float x) noexcept {
    if (channels_.empty())
        return x; // pre-prepare: passthrough (prepare() establishes state)
    const int ch = (chIdx < 0) ? 0
        : (chIdx >= (int)channels_.size() ? (int)channels_.size() - 1 : chIdx);
    Channel& chs = channels_[(std::size_t)ch];
    const float a = chs.blend.next();
    const float sumS = (sBank_.count > 0) ? evalBankSum(sBank_, 1, ch, x) : x;
    if (!blending_ || a >= 1.0f - 1e-6f)
        return sumS;
    const float sumP = (pBank_.count > 0) ? evalBankSum(pBank_, 0, ch, x) : x;
    return (1.0f - a) * sumP + a * sumS;
}

float Crossover::splitBlended(int chIdx, float x, float* bandsP,
                              float* bandsS) noexcept {
    if (channels_.empty()) {
        bandsS[0] = x;
        return 1.0f;
    }
    const int ch = (chIdx < 0) ? 0
        : (chIdx >= (int)channels_.size() ? (int)channels_.size() - 1 : chIdx);
    Channel& chs = channels_[(std::size_t)ch];
    const float a = chs.blend.next(); // same once-per-sample cadence as below
    evalBank(sBank_, 1, ch, x, bandsS);
    if (!blending_ || a >= 1.0f - 1e-6f)
        return 1.0f;
    evalBank(pBank_, 0, ch, x, bandsP);
    return a;
}

int Crossover::splitSounding(int chIdx, float x, float* bands) noexcept {
    if (channels_.empty()) {
        bands[0] = x;
        return 1;
    }
    const int ch = (chIdx < 0) ? 0
        : (chIdx >= (int)channels_.size() ? (int)channels_.size() - 1 : chIdx);
    if (sBank_.count <= 0) {
        bands[0] = x;
        return 1;
    }
    evalBank(sBank_, 1, ch, x, bands);
    return sBank_.count + 1;
}

} // namespace neon::accent::dsp
