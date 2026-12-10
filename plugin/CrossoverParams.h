// CrossoverParams.h — dormant crossover slot management (Step 4A).
//
// A band slot is defined by its position in frequency order (slot 0 = lowest
// band). APVTS slots are fixed storage (xover_0..4, band_0..5); the sounding
// order is derived per block by sorting enabled nodes by frequency
// (dsp::normalizeXoverNodes). These message-thread helpers implement the
// user-approved add/remove-crossover workflow for the future UI; the
// validation harness drives them headless. Never called on the audio thread.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "../dsp/TransientShaper.h" // kMaxBands + Crossover (pure DSP, no JUCE)
#include "AudioParameters.h"

namespace accent::params {

// Step 4N17 dev-build product limit (editing-only configuration — no
// parameter, no automation, no settings entry): at most 4 sounding bands
// / 3 crossover nodes. Storage stays six-band (dsp::kMaxBands /
// dsp::kMaxXovers, census 58, schema 5 untouched) so raising this later
// needs no schema work; anything above the cap is ignored-and-clamped.
// Nodes beyond the cap drop in ascending frequency order (the normalized
// order): the three lowest sound. No backward compatibility with 5-node
// states: accepted dev-build policy, the plugin never shipped.
constexpr int kMaxActiveBands = 4;
constexpr int kMaxActiveXovers = kMaxActiveBands - 1; // 3, never hardcoded
static_assert(kMaxActiveBands <= dsp::kMaxBands,
              "active bands must fit six-band storage");
static_assert(kMaxActiveXovers <= dsp::kMaxXovers,
              "active crossovers must fit five-node storage");

// Number of currently ACTIVE crossover nodes (capped; frequency order
// irrelevant). Raw slot flags beyond the cap read as inactive.
inline int enabledXoverCount(juce::AudioProcessorValueTreeState& apvts) {
    int n = 0;
    for (int i = 0; i < dsp::kMaxXovers; ++i)
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::xoverEnabled(i))))
            if (p->get())
                ++n;
    return juce::jmin(n, kMaxActiveXovers);
}

// ACTIVE node frequencies in ascending order, truncated to the cap (for
// GUI row, veil, markers and tests; DSP coerces again on its own path).
inline int orderedXoverFreqs(juce::AudioProcessorValueTreeState& apvts,
                             float* outHz) {
    bool en[dsp::kMaxXovers]{};
    float hz[dsp::kMaxXovers]{};
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::xoverEnabled(i))))
            en[i] = p->get();
        if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
                apvts.getParameter(ids::xoverHz(i))))
            hz[i] = q->get();
    }
    const dsp::XoverTarget t = dsp::normalizeXoverNodes(en, hz);
    const int keep = juce::jmin(t.count, kMaxActiveXovers);
    for (int i = 0; i < keep; ++i)
        outHz[i] = t.hz[i];
    return keep;
}

// Step 4I: storing-slot index of the orderIndex-th enabled node in
// frequency order (first match; order stable for distinct frequencies,
// first-slot-wins for ties) — the rule removeCrossoverNode uses for its
// victim, now shared so gesture code addresses slots through the helper
// instead of reimplementing the order->slot map. -1 when out of range.
inline int xoverSlotForOrderIndex(juce::AudioProcessorValueTreeState& apvts,
                                  int orderIndex) {
    bool en[dsp::kMaxXovers]{};
    float hz[dsp::kMaxXovers]{};
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::xoverEnabled(i))))
            en[i] = p->get();
        if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
                apvts.getParameter(ids::xoverHz(i))))
            hz[i] = q->get();
    }
    const dsp::XoverTarget t = dsp::normalizeXoverNodes(en, hz);
    if (orderIndex < 0 || orderIndex >= t.count)
        return -1;
    // Map the ordered position back to the storing slot (first match; order
    // is stable for distinct frequencies, first-slot-wins for ties).
    bool used[dsp::kMaxXovers]{};
    for (int o = 0; o < t.count; ++o) {
        for (int i = 0; i < dsp::kMaxXovers; ++i) {
            if (en[i] && !used[i]
                && juce::approximatelyEqual(hz[i], t.hz[o])) {
                used[i] = true;
                if (o == orderIndex)
                    return i;
                break;
            }
        }
    }
    return -1;
}

namespace detail {

// Step 4D: mute/solo ride with the slot on insert/remove (a muted band
// stays muted through slot ops). Step 4E: the timing flag rides along too
// (4M1: renamed aggressive — pure value plumbing through the frozen ID).
// Default args keep existing callers (harness + 4c/4d proc tests)
// compiling unchanged.
inline void setBandTriplet(juce::AudioProcessorValueTreeState& apvts, int slot,
                           float atk, float sus, bool enabled,
                           bool mute = false, bool solo = false,
                           bool aggressive = false) {
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(ids::bandAttack(slot)))) {
        const auto& r = p->getNormalisableRange();
        p->setValueNotifyingHost(r.convertTo0to1(
            juce::jlimit(r.start, r.end, atk)));
    }
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(ids::bandSustain(slot)))) {
        const auto& r = p->getNormalisableRange();
        p->setValueNotifyingHost(r.convertTo0to1(
            juce::jlimit(r.start, r.end, sus)));
    }
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(ids::bandEnabled(slot))))
        p->setValueNotifyingHost(enabled ? 1.0f : 0.0f);
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(ids::bandMute(slot))))
        p->setValueNotifyingHost(mute ? 1.0f : 0.0f);
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(ids::bandSolo(slot))))
        p->setValueNotifyingHost(solo ? 1.0f : 0.0f);
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(ids::bandRelax(slot))))
        p->setValueNotifyingHost(aggressive ? 1.0f : 0.0f);
}

inline void getBandTriplet(juce::AudioProcessorValueTreeState& apvts, int slot,
                           float& atk, float& sus, bool& enabled,
                           bool* mute = nullptr, bool* solo = nullptr,
                           bool* aggressive = nullptr) {
    atk = 0.0f; sus = 0.0f; enabled = true;
    if (mute != nullptr) *mute = false;
    if (solo != nullptr) *solo = false;
    if (aggressive != nullptr) *aggressive = false;
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(ids::bandAttack(slot))))
        atk = p->get();
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(ids::bandSustain(slot))))
        sus = p->get();
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(ids::bandEnabled(slot))))
        enabled = p->get();
    if (mute != nullptr)
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::bandMute(slot))))
            *mute = p->get();
    if (solo != nullptr)
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::bandSolo(slot))))
            *solo = p->get();
    if (aggressive != nullptr)
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::bandRelax(slot))))
            *aggressive = p->get();
}

} // namespace detail

// Insert a crossover node at freqHz. The new node occupies the first disabled
// xover slot; bands above the insertion point shift one slot right with
// their values preserved. The new upper band starts at schema defaults
// (4N4 — zeroed processing, no longer inherits the split band). No-op
// (returns false) when all 5 nodes are already enabled. Returns true on
// insertion.
inline bool insertCrossoverNode(juce::AudioProcessorValueTreeState& apvts,
                                float freqHz) {
    // Ordered enabled frequencies + band triplets in slot order.
    bool en[dsp::kMaxXovers]{};
    float hz[dsp::kMaxXovers]{};
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::xoverEnabled(i))))
            en[i] = p->get();
        if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
                apvts.getParameter(ids::xoverHz(i))))
            hz[i] = q->get();
    }
    const dsp::XoverTarget t = dsp::normalizeXoverNodes(en, hz);
    if (t.count >= kMaxActiveXovers)
        return false; // 4N17: fourth crossover refused (documented no-op)
    // Insertion position: first enabled freq above the new one (append if none).
    int pos = t.count;
    for (int i = 0; i < t.count; ++i) {
        if (t.hz[i] > freqHz) { pos = i; break; }
    }
    // Clamp into the feasible [prev*2, next/2] window; infeasible gaps fall
    // back to the geometric mean (the per-block enforcer coerces the rest).
    const float lo = (pos > 0) ? t.hz[pos - 1] * dsp::kXoverMinRatio
                               : dsp::kXoverMinHz;
    const float hi = (pos < t.count) ? t.hz[pos] / dsp::kXoverMinRatio
                                     : dsp::kXoverMaxHz;
    float f = juce::jlimit(lo, hi, freqHz);
    if (lo > hi)
        f = (pos > 0 && pos < t.count)
              ? std::sqrt(t.hz[pos - 1] * t.hz[pos])
              : juce::jlimit(dsp::kXoverMinHz, dsp::kXoverMaxHz, freqHz);
    // Shift bands above pos right (top slot count grows by one) with values
    // preserved byte-for-byte (mute/solo/timing flag ride along, Steps
    // 4D/4E/4M1). The new upper band (pos + 1) starts at schema defaults
    // (Step 4N4): attack/sustain 0, enabled (schema default true — a fresh
    // band is live-neutral, never frozen), routing/timing flags OFF.
    // Plain setValueNotifyingHost writes, no gestures (4J/4M2 discipline —
    // attachments sync button<-param on construction, never the reverse).
    float atk[dsp::kMaxBands]{}, sus[dsp::kMaxBands]{};
    bool ben[dsp::kMaxBands]{}, mut[dsp::kMaxBands]{}, sol[dsp::kMaxBands]{};
    bool agg[dsp::kMaxBands]{};
    for (int b = 0; b <= t.count; ++b) {
        bool mu = false, so = false, ag = false;
        detail::getBandTriplet(apvts, b, atk[b], sus[b], ben[b], &mu, &so, &ag);
        mut[b] = mu; sol[b] = so; agg[b] = ag;
    }
    for (int b = t.count; b > pos; --b)
        detail::setBandTriplet(apvts, b + 1, atk[b], sus[b], ben[b],
                               mut[b], sol[b], agg[b]);
    detail::setBandTriplet(apvts, pos + 1, 0.0f, 0.0f, true,
                           false, false, false);
    // Occupy the first disabled xover slot with the new node.
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::xoverEnabled(i)))) {
            if (!p->get()) {
                p->setValueNotifyingHost(1.0f);
                if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
                        apvts.getParameter(ids::xoverHz(i)))) {
                    const auto& r = q->getNormalisableRange();
                    q->setValueNotifyingHost(r.convertTo0to1(
                        juce::jlimit(r.start, r.end, f)));
                }
                break;
            }
        }
    }
    return true;
}

// Remove the orderIndex-th enabled node in frequency order (0-based).
// The merged band keeps the LOWER-frequency neighbour's parameters;
// higher bands shift one slot left. The vacated xover slot is disabled
// (its hz value is preserved). Never errors: returns false with no state
// change when the index is out of range.
inline bool removeCrossoverNode(juce::AudioProcessorValueTreeState& apvts,
                                int orderIndex) {
    bool en[dsp::kMaxXovers]{};
    float hz[dsp::kMaxXovers]{};
    for (int i = 0; i < dsp::kMaxXovers; ++i) {
        if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                apvts.getParameter(ids::xoverEnabled(i))))
            en[i] = p->get();
        if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
                apvts.getParameter(ids::xoverHz(i))))
            hz[i] = q->get();
    }
    const dsp::XoverTarget t = dsp::normalizeXoverNodes(en, hz);
    if (orderIndex < 0 || orderIndex >= t.count)
        return false;
    // Victim via the shared order->slot helper (Step 4I: identical
    // first-match rule, now in one place).
    const int victim = xoverSlotForOrderIndex(apvts, orderIndex);
    if (victim < 0)
        return false;
    // Merge: band[orderIndex] (lower) survives; bands above shift left
    // (mute/solo/timing flag ride along, Steps 4D/4E/4M1).
    float atk[dsp::kMaxBands]{}, sus[dsp::kMaxBands]{};
    bool ben[dsp::kMaxBands]{}, mut[dsp::kMaxBands]{}, sol[dsp::kMaxBands]{};
    bool agg[dsp::kMaxBands]{};
    for (int b = 0; b <= t.count; ++b) {
        bool mu = false, so = false, ag = false;
        detail::getBandTriplet(apvts, b, atk[b], sus[b], ben[b], &mu, &so, &ag);
        mut[b] = mu; sol[b] = so; agg[b] = ag;
    }
    for (int b = orderIndex + 1; b <= t.count - 1; ++b)
        detail::setBandTriplet(apvts, b, atk[b + 1], sus[b + 1], ben[b + 1],
                               mut[b + 1], sol[b + 1], agg[b + 1]);
    // The top band slot keeps the previous top's values (harmless residue;
    // only slots 0..count-1 sound). Disable the vacated node slot.
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(ids::xoverEnabled(victim))))
        p->setValueNotifyingHost(0.0f);
    return true;
}

} // namespace accent::params
