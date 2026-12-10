// ParamLayoutTests.cpp — APVTS-level checks for persisted setting params.
//
// Verifies lookahead_enabled exists with default ON and non-automatable,
// and survives a real copyState/replaceState round-trip (the persistence
// mechanism shared with spec_*). Dormant in the UI by construction: no
// editor binds it (verified by grep, see handoff doc). Runs in
// accent_param_tests (isolated JUCE-linked target), never in the plugin
// binary or on the audio thread.
#include <catch2/catch_test_macros.hpp>

#include <juce_audio_processors/juce_audio_processors.h>

#include "../plugin/AudioParameters.h"
#include "../plugin/CrossoverParams.h"

namespace {

namespace params = accent::params;

float getBandAtk(juce::AudioProcessorValueTreeState& apvts, int b) {
    return dynamic_cast<juce::AudioParameterFloat*>(
        apvts.getParameter(params::ids::bandAttack(b)))->get();
}
float getBandSus(juce::AudioProcessorValueTreeState& apvts, int b) {
    return dynamic_cast<juce::AudioParameterFloat*>(
        apvts.getParameter(params::ids::bandSustain(b)))->get();
}
void setBandAtkSus(juce::AudioProcessorValueTreeState& apvts, int b,
                   float atk, float sus) {
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(params::ids::bandAttack(b)))) {
        const auto& r = p->getNormalisableRange();
        p->setValueNotifyingHost(r.convertTo0to1(
            juce::jlimit(r.start, r.end, atk)));
    }
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(params::ids::bandSustain(b)))) {
        const auto& r = p->getNormalisableRange();
        p->setValueNotifyingHost(r.convertTo0to1(
            juce::jlimit(r.start, r.end, sus)));
    }
}
void setXover(juce::AudioProcessorValueTreeState& apvts, int n,
              bool enabled, float hz) {
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(params::ids::xoverEnabled(n))))
        p->setValueNotifyingHost(enabled ? 1.0f : 0.0f);
    if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
            apvts.getParameter(params::ids::xoverHz(n)))) {
        const auto& r = q->getNormalisableRange();
        q->setValueNotifyingHost(r.convertTo0to1(
            juce::jlimit(r.start, r.end, hz)));
    }
}

class StubProcessor final : public juce::AudioProcessor {
public:
    StubProcessor()
        : apvts(*this, nullptr, "PARAMETERS", accent::params::createLayout()) {}
    void prepareToPlay(double, int) override {}
    void releaseResources() override {}
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    const juce::String getName() const override { return "Stub"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    juce::AudioProcessorValueTreeState apvts;
};

juce::AudioParameterBool* findLookahead(juce::AudioProcessorValueTreeState& apvts) {
    auto* p = apvts.getParameter(accent::params::ids::lookaheadEnabled);
    return dynamic_cast<juce::AudioParameterBool*>(p);
}

} // namespace

TEST_CASE("lookahead toggle layout", "[params]") {
    StubProcessor proc;
    auto* p = findLookahead(proc.apvts);
    REQUIRE(p != nullptr);
    REQUIRE(p->get() == true); // default ON
    REQUIRE(p->isAutomatable() == false); // persisted setting, not automated

    // Layout census via the state tree (Step 4H): 6 bands x (attack +
    // sustain + enabled + mute + solo + relax) + mix + output + bypass +
    // lookahead + 8 spec_* + 5 xover (enabled + hz) = 58. Automatable:
    // band_0 x3 + mix/output/bypass + 5 xover_hz = 11 (bands 1..5 +
    // xover_enabled + mute/solo/relax/spec_* dormant).
    REQUIRE(proc.apvts.state.getNumChildren() == 58);
    int automatable = 0;
    for (int i = 0; i < proc.apvts.state.getNumChildren(); ++i) {
        const auto id = proc.apvts.state.getChild(i).getProperty("id").toString();
        if (auto* q = proc.apvts.getParameter(id))
            if (q->isAutomatable())
                ++automatable;
    }
    REQUIRE(automatable == 11);
}

TEST_CASE("lookahead toggle survives state save/load", "[params]") {
    StubProcessor src;
    REQUIRE(findLookahead(src.apvts)->get() == true);
    findLookahead(src.apvts)->setValueNotifyingHost(0.0f); // turn OFF
    REQUIRE(findLookahead(src.apvts)->get() == false);

    // Same round-trip the plugin uses in get/setStateInformation
    // (minus the schema_version attribute, which is orthogonal here).
    juce::ValueTree tree = src.apvts.copyState();

    StubProcessor dst; // fresh instance defaults back ON...
    REQUIRE(findLookahead(dst.apvts)->get() == true);
    dst.apvts.replaceState(tree); // ...then loads the saved OFF.
    REQUIRE(findLookahead(dst.apvts)->get() == false);
}

// ---------------------------------------------------------------------------
// Step 4A: dormant crossover layer (bands 0..5, xover 0..4). Band 0 stays
// public exactly as before; slots 1..5 + xover nodes are persisted,
// non-automatable (hz automatable), UI-invisible.
// ---------------------------------------------------------------------------

TEST_CASE("4a crossover dormant layout", "[params][4a]") {
    StubProcessor proc;
    // Band 0 public, unchanged.
    REQUIRE(dynamic_cast<juce::AudioParameterFloat*>(
        proc.apvts.getParameter(params::ids::bandAttack(0)))->isAutomatable());
    REQUIRE(dynamic_cast<juce::AudioParameterFloat*>(
        proc.apvts.getParameter(params::ids::bandSustain(0)))->isAutomatable());
    REQUIRE(proc.apvts.getParameter(params::ids::bandEnabled(0))->isAutomatable());
    // Slots 1..5 fully dormant with neutral defaults.
    for (int b = 1; b <= 5; ++b) {
        auto* a = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(params::ids::bandAttack(b)));
        auto* s = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(params::ids::bandSustain(b)));
        REQUIRE(a != nullptr);
        REQUIRE(s != nullptr);
        REQUIRE(!a->isAutomatable());
        REQUIRE(!s->isAutomatable());
        REQUIRE(a->get() == 0.0f);
        REQUIRE(s->get() == 0.0f);
        REQUIRE(!proc.apvts.getParameter(params::ids::bandEnabled(b))->isAutomatable());
        REQUIRE(dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::bandEnabled(b)))->get() == true);
    }
    // Xover nodes: disabled by default, hz defaults coherent + ranged.
    constexpr float kDefHz[5] = { 150.0f, 500.0f, 1500.0f, 5000.0f, 12000.0f };
    for (int n = 0; n < 5; ++n) {
        auto* e = dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::xoverEnabled(n)));
        auto* h = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(params::ids::xoverHz(n)));
        REQUIRE(e != nullptr);
        REQUIRE(h != nullptr);
        REQUIRE(e->get() == false); // zero nodes => single band by default
        REQUIRE(!e->isAutomatable());
        REQUIRE(h->isAutomatable());
        REQUIRE(h->get() == kDefHz[n]);
        const auto& r = h->getNormalisableRange();
        REQUIRE(r.start == 25.0f);
        REQUIRE(r.end == 20000.0f);
    }
    REQUIRE(params::enabledXoverCount(proc.apvts) == 0);
}

TEST_CASE("4a slot insert/remove semantics", "[params][4a]") {
    StubProcessor proc;
    // Known 2-node set with distinct per-slot band params (4N17: the 4th
    // node is refused, so insert/remove scenarios run at the 3-node max).
    setXover(proc.apvts, 0, true, 200.0f);
    setXover(proc.apvts, 1, true, 1000.0f);
    setBandAtkSus(proc.apvts, 0, 1.0f, -1.0f);
    setBandAtkSus(proc.apvts, 1, 2.0f, -2.0f);
    setBandAtkSus(proc.apvts, 2, 3.0f, -3.0f);
    float f[5]{};
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 2);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 1000.0f);

    // Insert 450 Hz between bands 0 and 1 (the feasible window between 200
    // and 1000 Hz under the 2.0 ratio rule is [400, 500]): bands above shift
    // one slot right with values preserved; the new upper band starts at
    // schema defaults (4N4: zeroed, no longer inherits the split band).
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 3);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 450.0f);
    REQUIRE(f[2] == 1000.0f);
    REQUIRE(getBandAtk(proc.apvts, 0) == 1.0f);
    REQUIRE(getBandAtk(proc.apvts, 1) == 2.0f);
    REQUIRE(getBandAtk(proc.apvts, 2) == 0.0f); // 4N4: new band zeroed
    REQUIRE(getBandAtk(proc.apvts, 3) == 3.0f); // shifted right
    REQUIRE(getBandSus(proc.apvts, 2) == 0.0f);
    REQUIRE(getBandSus(proc.apvts, 3) == -3.0f);

    // Remove the 450 Hz node (order index 1): merged band keeps the LOWER
    // neighbour's params (band 1 == 2.0 dB), higher bands shift left
    // (removal semantics unchanged by 4N4).
    REQUIRE(params::removeCrossoverNode(proc.apvts, 1));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 2);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 2);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 1000.0f);
    REQUIRE(getBandAtk(proc.apvts, 1) == 2.0f); // lower neighbour kept
    REQUIRE(getBandAtk(proc.apvts, 2) == 3.0f); // shifted left
    REQUIRE(getBandSus(proc.apvts, 1) == -2.0f);
    REQUIRE(getBandSus(proc.apvts, 2) == -3.0f);

    // Removal never errors: out-of-range indices are no-ops.
    REQUIRE(!params::removeCrossoverNode(proc.apvts, 2));
    REQUIRE(!params::removeCrossoverNode(proc.apvts, -1));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 2);

    // Insertion at the 3-node maximum is a no-op (4N17: fourth refused).
    REQUIRE(params::insertCrossoverNode(proc.apvts, 8000.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);
    REQUIRE(!params::insertCrossoverNode(proc.apvts, 9000.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);

    // Infeasible insertion coerces instead of erroring: 600 Hz cannot sit
    // between 200 and 1000 Hz (feasible window [400, 500]), so it clamps.
    StubProcessor tight;
    setXover(tight.apvts, 0, true, 200.0f);
    setXover(tight.apvts, 1, true, 1000.0f);
    REQUIRE(params::insertCrossoverNode(tight.apvts, 600.0f));
    REQUIRE(params::orderedXoverFreqs(tight.apvts, f) == 3);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 500.0f);
    REQUIRE(f[2] == 1000.0f);
}

TEST_CASE("4n17: four-band cap — counts, refuse, remove-add, raw reads", "[params][4n17]") {
    // Single configuration value drives the product limit (editing-only,
    // no parameter): 4 bands, crossovers derived - 1 (never a literal 3
    // in product code; the literal below pins the dev-build value only).
    static_assert(accent::params::kMaxActiveBands == 4, "dev-build cap");
    static_assert(accent::params::kMaxActiveXovers == 3, "derived cap value");
    StubProcessor proc;
    float f[5]{};
    // Fresh instance reaches band counts 1..4 (0..3 nodes).
    REQUIRE(params::enabledXoverCount(proc.apvts) == 0);
    REQUIRE(params::insertCrossoverNode(proc.apvts, 150.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 1);
    REQUIRE(params::insertCrossoverNode(proc.apvts, 500.0f));
    REQUIRE(params::insertCrossoverNode(proc.apvts, 1500.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 3);
    REQUIRE(f[0] == 150.0f);
    REQUIRE(f[1] == 500.0f);
    REQUIRE(f[2] == 1500.0f);
    // Fourth refused: clean no-op (documented false, state untouched).
    REQUIRE(!params::insertCrossoverNode(proc.apvts, 5000.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 3);
    REQUIRE(f[2] == 1500.0f);
    // Remove-then-add on a full instance re-enables insertion correctly.
    REQUIRE(params::removeCrossoverNode(proc.apvts, 0));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 2);
    REQUIRE(params::insertCrossoverNode(proc.apvts, 5000.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 3);
    REQUIRE(f[2] == 5000.0f);
    // Direct host-style writes beyond the cap: the read path treats the
    // highest node as inactive (drops beyond third in frequency order).
    StubProcessor raw;
    setXover(raw.apvts, 0, true, 150.0f);
    setXover(raw.apvts, 1, true, 500.0f);
    setXover(raw.apvts, 2, true, 1500.0f);
    setXover(raw.apvts, 3, true, 5000.0f);
    setXover(raw.apvts, 4, true, 12000.0f);
    REQUIRE(params::enabledXoverCount(raw.apvts) == 3);
    REQUIRE(params::orderedXoverFreqs(raw.apvts, f) == 3);
    REQUIRE(f[0] == 150.0f);
    REQUIRE(f[1] == 500.0f);
    REQUIRE(f[2] == 1500.0f);
    // Storage untouched: all five slots still exist with values intact.
    auto* h3 = dynamic_cast<juce::AudioParameterFloat*>(
        raw.apvts.getParameter(params::ids::xoverHz(3)));
    auto* h4 = dynamic_cast<juce::AudioParameterFloat*>(
        raw.apvts.getParameter(params::ids::xoverHz(4)));
    REQUIRE(h3->get() == 5000.0f);
    REQUIRE(h4->get() == 12000.0f);
    std::printf("4n17-cap | 1..4 bands, 4th refused, remove-add, raw reads capped\n");
}

TEST_CASE("4a crossover persistence and upgrade", "[params][4a]") {
    StubProcessor src;
    setXover(src.apvts, 0, true, 150.0f);
    setXover(src.apvts, 3, true, 2500.0f);
    setBandAtkSus(src.apvts, 2, 6.0f, -6.0f);

    juce::ValueTree tree = src.apvts.copyState();
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    float f[5]{};
    REQUIRE(params::enabledXoverCount(dst.apvts) == 2);
    REQUIRE(params::orderedXoverFreqs(dst.apvts, f) == 2);
    REQUIRE(f[0] == 150.0f);
    REQUIRE(f[1] == 2500.0f);
    REQUIRE(getBandAtk(dst.apvts, 2) == 6.0f);
    REQUIRE(getBandSus(dst.apvts, 2) == -6.0f);

    // Old-session upgrade: strip every 4A key (xover_* + band_4/5_*) from the
    // saved tree to mimic a version-1 session, then load into a FRESH
    // instance (the host path) — missing keys fall back to coherent
    // single-band defaults while band_0 values survive. (On a dirty
    // instance JUCE keeps current values for missing keys — pre-existing
    // semantics shared by every parameter, verified against the 8.0.13
    // replaceState/flush sources.)
    setBandAtkSus(src.apvts, 0, 3.0f, -3.0f);
    juce::ValueTree oldTree = src.apvts.copyState();
    for (int i = oldTree.getNumChildren() - 1; i >= 0; --i) {
        const auto id = oldTree.getChild(i).getProperty("id").toString();
        if (id.startsWith("xover_") || id.startsWith("band_4_")
            || id.startsWith("band_5_"))
            oldTree.removeChild(i, nullptr);
    }
    StubProcessor upgraded;
    upgraded.apvts.replaceState(oldTree);
    REQUIRE(params::enabledXoverCount(upgraded.apvts) == 0); // single band
    REQUIRE(getBandAtk(upgraded.apvts, 0) == 3.0f);          // band_0 survives
    REQUIRE(getBandSus(upgraded.apvts, 0) == -3.0f);

    // Dirty frequency input coerces coherently: descending + ratio violation
    // sorts ascending with the one-octave minimum enforced.
    StubProcessor dirty;
    setXover(dirty.apvts, 0, true, 5000.0f);
    setXover(dirty.apvts, 1, true, 100.0f);
    setXover(dirty.apvts, 2, true, 150.0f); // 150 < 100*2: must rise to 200
    REQUIRE(params::orderedXoverFreqs(dirty.apvts, f) == 3);
    REQUIRE(f[0] == 100.0f);
    REQUIRE(f[1] == 200.0f);
    REQUIRE(f[2] == 5000.0f);
}

// ---------------------------------------------------------------------------
// Step 4D: dormant solo/mute per slot (all six bands, band 0 included).
// Persisted, non-automatable, UI-invisible; defaults keep neutrality.
// Schema v2 -> v3 (new params, same convention as 4A).
// ---------------------------------------------------------------------------

namespace {

bool getBandMute(juce::AudioProcessorValueTreeState& apvts, int b) {
    return dynamic_cast<juce::AudioParameterBool*>(
        apvts.getParameter(params::ids::bandMute(b)))->get();
}
bool getBandSolo(juce::AudioProcessorValueTreeState& apvts, int b) {
    return dynamic_cast<juce::AudioParameterBool*>(
        apvts.getParameter(params::ids::bandSolo(b)))->get();
}
void setBandMuteSolo(juce::AudioProcessorValueTreeState& apvts, int b,
                     bool mute, bool solo) {
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(params::ids::bandMute(b))))
        p->setValueNotifyingHost(mute ? 1.0f : 0.0f);
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(params::ids::bandSolo(b))))
        p->setValueNotifyingHost(solo ? 1.0f : 0.0f);
}

} // namespace

TEST_CASE("4d solo/mute dormant layout", "[params][4d]") {
    StubProcessor proc;
    REQUIRE(params::kSchemaVersion == 5); // bumped 4 -> 5 by 4H (spec overlap/window)
    for (int b = 0; b <= 5; ++b) {
        auto* m = dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::bandMute(b)));
        auto* s = dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::bandSolo(b)));
        REQUIRE(m != nullptr);
        REQUIRE(s != nullptr);
        REQUIRE(m->get() == false); // neutral defaults: full sum
        REQUIRE(s->get() == false);
        REQUIRE(!m->isAutomatable());
        REQUIRE(!s->isAutomatable());
    }
}

TEST_CASE("4d solo/mute persistence and upgrade", "[params][4d]") {
    StubProcessor src;
    setBandMuteSolo(src.apvts, 0, true, false);
    setBandMuteSolo(src.apvts, 2, false, true);
    setBandMuteSolo(src.apvts, 2, true, true); // mute+solo: both persist
    setXover(src.apvts, 0, true, 150.0f);
    setBandAtkSus(src.apvts, 2, 6.0f, -6.0f);

    // v3 round-trip preserves routing flags alongside everything else.
    juce::ValueTree tree = src.apvts.copyState();
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    REQUIRE(getBandMute(dst.apvts, 0) == true);
    REQUIRE(getBandSolo(dst.apvts, 0) == false);
    REQUIRE(getBandMute(dst.apvts, 2) == true);
    REQUIRE(getBandSolo(dst.apvts, 2) == true);
    REQUIRE(getBandMute(dst.apvts, 1) == false);
    REQUIRE(getBandSolo(dst.apvts, 1) == false);
    REQUIRE(params::enabledXoverCount(dst.apvts) == 1);
    REQUIRE(getBandAtk(dst.apvts, 2) == 6.0f);

    // v2-session upgrade: strip every 4D key (band_*_mute/solo) to mimic a
    // version-2 session, then load into a FRESH instance — missing keys
    // fall back to neutral (false/false = full sum) while the rest
    // survives. Same JUCE replaceState semantics the 4A upgrade relies on.
    setBandAtkSus(src.apvts, 0, 3.0f, -3.0f);
    juce::ValueTree oldTree = src.apvts.copyState();
    for (int i = oldTree.getNumChildren() - 1; i >= 0; --i) {
        const auto id = oldTree.getChild(i).getProperty("id").toString();
        if (id.endsWith("_mute") || id.endsWith("_solo"))
            oldTree.removeChild(i, nullptr);
    }
    StubProcessor upgraded;
    upgraded.apvts.replaceState(oldTree);
    for (int b = 0; b <= 5; ++b) {
        REQUIRE(getBandMute(upgraded.apvts, b) == false);
        REQUIRE(getBandSolo(upgraded.apvts, b) == false);
    }
    REQUIRE(getBandAtk(upgraded.apvts, 0) == 3.0f); // band_0 survives
    REQUIRE(params::enabledXoverCount(upgraded.apvts) == 1);
}

TEST_CASE("4d mute/solo ride with insert/remove slots", "[params][4d]") {
    StubProcessor proc;
    setXover(proc.apvts, 0, true, 200.0f);
    setXover(proc.apvts, 1, true, 1000.0f);
    setBandMuteSolo(proc.apvts, 1, true, false);  // band 1 muted
    setBandMuteSolo(proc.apvts, 2, false, true);  // band 2 soloed
    // Insert 450 Hz between bands 1 and 2: bands above shift right with
    // their routing flags; the new upper band starts flags OFF (4N4).
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    REQUIRE(getBandMute(proc.apvts, 1) == true);  // split band keeps mute
    REQUIRE(getBandMute(proc.apvts, 2) == false); // 4N4: new band flags OFF
    REQUIRE(getBandSolo(proc.apvts, 2) == false);
    REQUIRE(getBandSolo(proc.apvts, 3) == true);  // shifted right
    // Remove the 450 Hz node (order index 1): merge keeps the LOWER
    // neighbour's flags; higher bands shift left.
    REQUIRE(params::removeCrossoverNode(proc.apvts, 1));
    REQUIRE(getBandMute(proc.apvts, 1) == true);  // lower neighbour kept
    REQUIRE(getBandMute(proc.apvts, 2) == false);
    REQUIRE(getBandSolo(proc.apvts, 2) == true);  // shifted left
}

// ---------------------------------------------------------------------------
// Step 4I: order->slot helper for gesture code (CrossoverParams, shared
// with removeCrossoverNode — single first-match rule, no reimplementation).
// ---------------------------------------------------------------------------

TEST_CASE("4i order-to-slot mapping follows frequency order", "[params][4i]") {
    StubProcessor proc;
    // Nodes on storage slots 0 and 2 (slot 1 disabled): order is by freq.
    setXover(proc.apvts, 0, true, 200.0f);
    setXover(proc.apvts, 1, false, 999.0f);
    setXover(proc.apvts, 2, true, 1000.0f);
    REQUIRE(params::xoverSlotForOrderIndex(proc.apvts, 0) == 0);
    REQUIRE(params::xoverSlotForOrderIndex(proc.apvts, 1) == 2);
    REQUIRE(params::xoverSlotForOrderIndex(proc.apvts, 2) == -1);
    REQUIRE(params::xoverSlotForOrderIndex(proc.apvts, -1) == -1);
    // Empty set: every index misses.
    StubProcessor empty;
    REQUIRE(params::xoverSlotForOrderIndex(empty.apvts, 0) == -1);
    std::printf("4i-slots | order->slot first-match ok, out-of-range -1\n");
}

// ---------------------------------------------------------------------------
// Step 4E: dormant timing-flag toggle per slot (all six bands, band 0
// included). Persisted, non-automatable, UI-invisible; the frozen
// band_N_relax ID now means Aggressive when true (4M1: default false =
// the relaxed standard, no longer the 4D trajectory).
// Schema v3 -> v4 (new params, same convention as 4A/4D).
// ---------------------------------------------------------------------------

namespace {

bool getBandRelax(juce::AudioProcessorValueTreeState& apvts, int b) {
    return dynamic_cast<juce::AudioParameterBool*>(
        apvts.getParameter(params::ids::bandRelax(b)))->get();
}
void setBandRelax(juce::AudioProcessorValueTreeState& apvts, int b,
                  bool relax) {
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(params::ids::bandRelax(b))))
        p->setValueNotifyingHost(relax ? 1.0f : 0.0f);
}

} // namespace

TEST_CASE("4e relax dormant layout", "[params][4e]") {
    StubProcessor proc;
    REQUIRE(params::kSchemaVersion == 5); // bumped 4 -> 5 by 4H (spec overlap/window)
    for (int b = 0; b <= 5; ++b) {
        auto* r = dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::bandRelax(b)));
        REQUIRE(r != nullptr);
        REQUIRE(r->get() == false); // 4M1: default OFF = relaxed standard
        REQUIRE(!r->isAutomatable());
    }
}

TEST_CASE("4e relax persistence and upgrade", "[params][4e]") {
    StubProcessor src;
    setBandRelax(src.apvts, 0, true);
    setBandRelax(src.apvts, 3, true);
    setBandMuteSolo(src.apvts, 2, true, true);
    setBandAtkSus(src.apvts, 2, 6.0f, -6.0f);

    // v4 round-trip preserves the flag alongside everything else (values
    // ride the frozen ID verbatim — 4M1 changed the meaning, not the bits).
    juce::ValueTree tree = src.apvts.copyState();
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    REQUIRE(getBandRelax(dst.apvts, 0) == true);
    REQUIRE(getBandRelax(dst.apvts, 3) == true);
    REQUIRE(getBandRelax(dst.apvts, 1) == false);
    REQUIRE(getBandAtk(dst.apvts, 2) == 6.0f);

    // v3-session upgrade: strip every 4E key (band_*_relax) to mimic a
    // version-3 session, then load into a FRESH instance — missing keys
    // fall back to the 4M1 relaxed standard (false) while the rest
    // survives. Same JUCE replaceState semantics the 4A/4D upgrades rely on.
    juce::ValueTree oldTree = src.apvts.copyState();
    for (int i = oldTree.getNumChildren() - 1; i >= 0; --i) {
        const auto id = oldTree.getChild(i).getProperty("id").toString();
        if (id.endsWith("_relax"))
            oldTree.removeChild(i, nullptr);
    }
    StubProcessor upgraded;
    upgraded.apvts.replaceState(oldTree);
    for (int b = 0; b <= 5; ++b)
        REQUIRE(getBandRelax(upgraded.apvts, b) == false);
    REQUIRE(getBandAtk(upgraded.apvts, 2) == 6.0f); // the rest survives
}

TEST_CASE("4e relax rides with insert/remove slots", "[params][4e]") {
    StubProcessor proc;
    setXover(proc.apvts, 0, true, 200.0f);
    setXover(proc.apvts, 1, true, 1000.0f);
    setBandRelax(proc.apvts, 1, true);   // band 1 aggressive (4M1 meaning)
    setBandRelax(proc.apvts, 2, false);
    // Insert 450 Hz between bands 1 and 2: the new upper band starts flag
    // OFF (4N4); higher bands shift right with theirs.
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    REQUIRE(getBandRelax(proc.apvts, 1) == true);  // split band keeps flag
    REQUIRE(getBandRelax(proc.apvts, 2) == false); // 4N4: new band flags OFF
    REQUIRE(getBandRelax(proc.apvts, 3) == false); // shifted right
    // Remove the 450 Hz node (order index 1): merge keeps the LOWER
    // neighbour's flag; higher bands shift left.
    REQUIRE(params::removeCrossoverNode(proc.apvts, 1));
    REQUIRE(getBandRelax(proc.apvts, 1) == true);  // lower neighbour kept
    REQUIRE(getBandRelax(proc.apvts, 2) == false); // shifted left
}

// ---------------------------------------------------------------------------
// Step 4M1: timing-flag semantics. The ID is frozen (band_N_relax) but ON =
// Aggressive, OFF (default) = the relaxed standard. Pins the new contract:
// ID string unchanged, display name "Aggressive", OFF default, round-trip,
// census/schema untouched (no param added, none renamed).
// ---------------------------------------------------------------------------

TEST_CASE("4m1 aggressive flag layout and defaults", "[params][4m1]") {
    StubProcessor proc;
    REQUIRE(params::kSchemaVersion == 5);
    REQUIRE(proc.apvts.state.getNumChildren() == 58); // no ID added/renamed
    for (int b = 0; b <= 5; ++b) {
        REQUIRE(params::ids::bandRelax(b)
                == "band_" + juce::String(b) + "_relax"); // ID frozen
        auto* p = dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::bandRelax(b)));
        REQUIRE(p != nullptr);
        REQUIRE(p->get() == false); // OFF = relaxed standard
        REQUIRE(!p->isAutomatable());
        REQUIRE(p->getName(128) == "Band " + juce::String(b + 1) + " Aggressive");
    }
    // Round-trip both states through the frozen ID.
    setBandRelax(proc.apvts, 2, true);
    REQUIRE(getBandRelax(proc.apvts, 2) == true);
    setBandRelax(proc.apvts, 2, false);
    REQUIRE(getBandRelax(proc.apvts, 2) == false);
    juce::ValueTree tree = proc.apvts.copyState();
    setBandRelax(proc.apvts, 2, true);
    StubProcessor dst;
    dst.apvts.replaceState(tree); // saved OFF stays OFF (standard)
    REQUIRE(getBandRelax(dst.apvts, 2) == false);
    std::printf("4m1-params | ID frozen, display Aggressive, OFF default, census 58, schema 5\n");
}

// ---------------------------------------------------------------------------
// Step 4F (micro) + Step 4N22 Change B: percent-style labels for
// attack/sustain, DISPLAY ONLY. 4N22 re-normalization: the end of travel is
// 100 % — attack scales by |kAttackDbCeil| (15 dB), sustain by
// |kSustainDbCeil| (24 dB); the previous absolute "6 dB == 100 %" law
// (attack +250 % / sustain +400 % at full travel) is retired. Signed
// integer + explicit sign, zero never signs. Typed forms: sign/spacing
// optional ("+50 %", "50 %", "-37%"); bare dB was never supported.
// IDs, ranges, defaults, normalised mappings, automation, schema, DSP: all
// byte-identical (pinned below).
// ---------------------------------------------------------------------------

TEST_CASE("4f attack/sustain percent display", "[params][4f]") {
    // NOTE (JUCE 8.0.13): AudioParameterFloat::getText/getValueForText are
    // private overrides — text conversion is exercised through the public
    // RangedAudioParameter base (virtual dispatch reaches our lambdas).
    StubProcessor proc;
    // JUCE 8 getText takes the NORMALISED 0..1 value (hosts pass
    // getValue()); the float override denormalises before reaching our
    // lambda. Anchors below are on the 0.01 snap grid, so normalising is
    // exact here.
    auto textOf = [&](const juce::String& id, float denormalisedV) {
        auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(id));
        REQUIRE(p != nullptr);
        juce::RangedAudioParameter* base = p;
        const float norm =
            base->getNormalisableRange().convertTo0to1(denormalisedV);
        return base->getText(norm, 32);
    };
    auto valueOf = [&](const juce::String& id, const juce::String& t) {
        auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(id));
        REQUIRE(p != nullptr);
        juce::RangedAudioParameter* base = p;
        return base->getValueForText(t);
    };
    const auto& atk0id = params::ids::bandAttack(0);
    const auto& sus0id = params::ids::bandSustain(0);

    // Anchors (4N22 full travel = 100 %): 0 -> "0 %", +1.3 -> "+9 %"
    // (8.667), -6 -> "-40 %", +15 -> "+100 %", -24 sustain -> "-100 %",
    // +6 sustain -> "+25 %".
    REQUIRE(textOf(atk0id, 0.0f) == "0 %");
    REQUIRE(textOf(atk0id, 1.3f) == "+9 %");
    REQUIRE(textOf(atk0id, -6.0f) == "-40 %");
    REQUIRE(textOf(atk0id, 15.0f) == "+100 %");
    REQUIRE(textOf(atk0id, -15.0f) == "-100 %");
    REQUIRE(textOf(sus0id, 0.0f) == "0 %");
    REQUIRE(textOf(sus0id, 24.0f) == "+100 %");
    REQUIRE(textOf(sus0id, -24.0f) == "-100 %");
    REQUIRE(textOf(sus0id, 6.0f) == "+25 %");

    // Mid-travel proportionality (4N22): attack +50 % display == half of
    // the +/-15 dB travel == 7.5 dB; sustain +50 % == 12 dB.
    REQUIRE(textOf(atk0id, 7.5f) == "+50 %");
    REQUIRE(textOf(sus0id, 12.0f) == "+50 %");

    // Label "%" + identical rule on all 12 (public band_0 and dormant 1..5).
    for (int b = 0; b <= 5; ++b) {
        auto* a = proc.apvts.getParameter(params::ids::bandAttack(b));
        auto* s = proc.apvts.getParameter(params::ids::bandSustain(b));
        REQUIRE(a != nullptr);
        REQUIRE(s != nullptr);
        REQUIRE(a->getLabel() == "%");
        REQUIRE(s->getLabel() == "%");
        REQUIRE(textOf(params::ids::bandAttack(b), 1.3f) == "+9 %");
        REQUIRE(textOf(params::ids::bandSustain(b), -6.0f) == "-25 %");
    }

    // Textual round-trip within display resolution. JUCE 8 getValueForText
    // returns the NORMALISED value (hosts feed it to setValue), so the
    // round-trip compares normalised: 1 % display step = 0.15 units
    // (attack) / 0.24 units (sustain) = 0.005 normalised on both (0.15/30,
    // 0.24/48); rounding error <= half a step. Boundaries incl.
    auto normOf = [&](const juce::String& id, float denormalisedV) {
        auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(id));
        REQUIRE(p != nullptr);
        return p->getNormalisableRange().convertTo0to1(denormalisedV);
    };
    for (float v : { -15.0f, -6.0f, -1.3f, 0.0f, 1.3f, 6.0f, 15.0f }) {
        const float back = valueOf(atk0id, textOf(atk0id, v));
        REQUIRE(std::fabs(back - normOf(atk0id, v)) <= 0.003f);
    }
    for (float v : { -24.0f, -6.0f, 0.0f, 6.0f, 24.0f }) {
        const float back = valueOf(sus0id, textOf(sus0id, v));
        REQUIRE(std::fabs(back - normOf(sus0id, v)) <= 0.003f);
    }

    // 4N22 typed forms: explicit sign, sign-optional, spacing both ways.
    // "+50 %" lands exactly mid-travel (attack 7.5 dB, sustain 12 dB);
    // "-37 %" without whitespace parses the same.
    REQUIRE(std::fabs(valueOf(atk0id, "+50 %") - normOf(atk0id, 7.5f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(atk0id, "50 %") - normOf(atk0id, 7.5f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(atk0id, "50%") - normOf(atk0id, 7.5f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(atk0id, "-37 %") - normOf(atk0id, -5.55f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(atk0id, "-37%") - normOf(atk0id, -5.55f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(sus0id, "+50 %") - normOf(sus0id, 12.0f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(sus0id, "-100 %") - normOf(sus0id, -24.0f)) <= 1e-6f);

    // Compatibility pin (Step 4H: census 58, schema 5 — the only two
    // intentional moves; ranges/defaults/order otherwise untouched).
    // Order pinned at the layout seams (per-band sextets, xover block,
    // globals, spec block).
    REQUIRE(proc.apvts.state.getNumChildren() == 58);
    REQUIRE(params::kSchemaVersion == 5);
    for (int b = 0; b <= 5; ++b) {
        auto* a = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(params::ids::bandAttack(b)));
        auto* s = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(params::ids::bandSustain(b)));
        const auto& ra = a->getNormalisableRange();
        const auto& rs = s->getNormalisableRange();
        REQUIRE(ra.start == -15.0f);
        REQUIRE(ra.end == 15.0f);
        REQUIRE(rs.start == -24.0f);
        REQUIRE(rs.end == 24.0f);
        REQUIRE(a->get() == 0.0f);
        REQUIRE(s->get() == 0.0f);
    }
    auto childId = [&](int i) {
        return proc.apvts.state.getChild(i).getProperty("id").toString();
    };
    // Order pin: the APVTS state tree sorts children alphabetically by ID
    // (JUCE invariant — verified by dump 2026-09-29). Sortedness plus the
    // seam positions below pin the full 58-ID sequence without hardcoding
    // it; any ID/range/count change breaks census, seams, or sortedness.
    // (Step 4H: spec_overlap/spec_window sort into the spec block, pushing
    // the xover seams 46 -> 48 and the tail 55 -> 57.)
    for (int i = 1; i < proc.apvts.state.getNumChildren(); ++i)
        REQUIRE(childId(i - 1).compare(childId(i)) < 0);
    REQUIRE(childId(0) == params::ids::bandAttack(0));
    REQUIRE(childId(5) == params::ids::bandSustain(0));
    REQUIRE(childId(6) == params::ids::bandAttack(1));
    REQUIRE(childId(35) == params::ids::bandSustain(5));
    REQUIRE(childId(36) == params::ids::bypass);
    REQUIRE(childId(38) == params::ids::mix);
    REQUIRE(childId(42) == params::ids::specOverlap);
    REQUIRE(childId(47) == params::ids::specWindow);
    REQUIRE(childId(48) == params::ids::xoverEnabled(0));
    REQUIRE(childId(57) == params::ids::xoverHz(4));
    std::printf("4f-pct | anchors ok, label %%, round-trip <=0.002 norm, census 58, schema 5, ranges/order pinned\n");
}

// ---------------------------------------------------------------------------
// Step 4H: dormant analyzer quality params (spec_overlap, spec_window) +
// FFT size list gains 1024 with default 4096. Persisted, non-automatable,
// UI-invisible until the settings-panel step. Schema v4 -> v5.
// ---------------------------------------------------------------------------

namespace {

int specChoiceIndex(juce::AudioProcessorValueTreeState& apvts,
                    const juce::String& id) {
    auto* p = dynamic_cast<juce::AudioParameterChoice*>(
        apvts.getParameter(id));
    REQUIRE(p != nullptr);
    return p->getIndex();
}

} // namespace

TEST_CASE("4h analyzer dormant layout", "[params][4h]") {
    StubProcessor proc;
    REQUIRE(params::kSchemaVersion == 5);
    // FFT sizes: 1024 joins; default 4096 (index 2).
    REQUIRE(params::specFftSizeItems().size() == 5);
    REQUIRE(params::specFftSizeItems()[0] == "1024");
    REQUIRE(params::specFftSizeItems()[2] == "4096");
    REQUIRE(specChoiceIndex(proc.apvts, params::ids::specFftSize) == 2);
    // Overlap: 0/50/75/87.5 %, default 75 % (= previous fixed behaviour).
    REQUIRE(params::specOverlapItems().size() == 4);
    REQUIRE(specChoiceIndex(proc.apvts, params::ids::specOverlap) == 2);
    // Window: Hann/BH/Kaiser/Flat-top, default Hann (= previous behaviour).
    // Order matches dsp::SpecWindow by construction (pinned in DspCore).
    REQUIRE(params::specWindowItems().size() == 4);
    REQUIRE(specChoiceIndex(proc.apvts, params::ids::specWindow) == 0);
    for (const auto& id : { params::ids::specOverlap, params::ids::specWindow }) {
        auto* p = proc.apvts.getParameter(id);
        REQUIRE(p != nullptr);
        REQUIRE(!p->isAutomatable());
    }
    std::printf("4h-layout | fft 5 items def 4096, overlap def 75 %%, window def Hann, all dormant\n");
}

TEST_CASE("4h analyzer persistence and upgrade", "[params][4h]") {
    StubProcessor src;
    auto setChoice = [&](const juce::String& id, int idx) {
        auto* p = dynamic_cast<juce::AudioParameterChoice*>(
            src.apvts.getParameter(id));
        REQUIRE(p != nullptr);
        p->setValueNotifyingHost(
            (float)idx / (float)(p->choices.size() - 1));
    };
    setChoice(params::ids::specOverlap, 3); // 87.5 %
    setChoice(params::ids::specWindow, 3);  // Flat-top
    setChoice(params::ids::specFftSize, 0); // 1024

    // v5 round-trip preserves the new settings alongside everything else.
    juce::ValueTree tree = src.apvts.copyState();
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specOverlap) == 3);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specWindow) == 3);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specFftSize) == 0);

    // v4-session upgrade: strip the 4H keys to mimic a version-4 session,
    // load into a FRESH instance — missing keys fall back to previous
    // behaviour (75 % overlap, Hann window) while the rest survives.
    juce::ValueTree oldTree = src.apvts.copyState();
    for (int i = oldTree.getNumChildren() - 1; i >= 0; --i) {
        const auto id = oldTree.getChild(i).getProperty("id").toString();
        if (id == params::ids::specOverlap || id == params::ids::specWindow)
            oldTree.removeChild(i, nullptr);
    }
    StubProcessor upgraded;
    upgraded.apvts.replaceState(oldTree);
    REQUIRE(specChoiceIndex(upgraded.apvts, params::ids::specOverlap) == 2);
    REQUIRE(specChoiceIndex(upgraded.apvts, params::ids::specWindow) == 0);
    std::printf("4h-persist | v5 round-trip ok, v4 upgrade falls back to 75 %%/Hann\n");
}

// ---------------------------------------------------------------------------
// Step 4K: settings panel owns all eight spec_* + the lookahead toggle.
// Params already exist (4H + lookahead convention) — this pins the full
// panel contract: every valid choice round-trips, out-of-range inputs clamp
// (JUCE clamps both setValueNotifyingHost and state-load paths — verified by
// probe, no schema or code change needed), item lists match the shared
// helpers the panel binds, and a full panel configuration (all eight spec_*
// + lookahead OFF) survives save/load in one tree copy. 4H tests untouched.
// ---------------------------------------------------------------------------

namespace {

void setSpecChoice(juce::AudioProcessorValueTreeState& apvts,
                   const juce::String& id, int idx) {
    auto* p = dynamic_cast<juce::AudioParameterChoice*>(
        apvts.getParameter(id));
    REQUIRE(p != nullptr);
    REQUIRE(idx >= 0);
    REQUIRE(idx < p->choices.size());
    p->setValueNotifyingHost(
        (float)idx / (float)(p->choices.size() - 1));
    REQUIRE(p->getIndex() == idx);
}

} // namespace

TEST_CASE("4k panel round-trip and clamp of all eight spec params", "[params][4k]") {
    StubProcessor proc;
    REQUIRE(params::kSchemaVersion == 5);
    REQUIRE(proc.apvts.state.getNumChildren() == 58); // 4K touches nothing

    // Every valid choice index round-trips on all seven choice params.
    const juce::String choiceIds[] = {
        params::ids::specFftSize, params::ids::specOverlap,
        params::ids::specWindow, params::ids::specSmooth,
        params::ids::specTiltDb, params::ids::specTop,
        params::ids::specBottom,
    };
    for (const auto& id : choiceIds) {
        auto* p = dynamic_cast<juce::AudioParameterChoice*>(
            proc.apvts.getParameter(id));
        REQUIRE(p != nullptr);
        REQUIRE(!p->isAutomatable()); // panel settings never automate
        for (int i = 0; i < p->choices.size(); ++i)
            setSpecChoice(proc.apvts, id, i);
        // Out-of-range normalised values clamp to the ends (JUCE contract).
        p->setValueNotifyingHost(-0.5f);
        REQUIRE(p->getIndex() == 0);
        p->setValueNotifyingHost(1.5f);
        REQUIRE(p->getIndex() == p->choices.size() - 1);
    }

    // Speed float: extremes land, out-of-range clamps to the range ends.
    auto* speed = dynamic_cast<juce::AudioParameterFloat*>(
        proc.apvts.getParameter(params::ids::specSpeed));
    REQUIRE(speed != nullptr);
    REQUIRE(!speed->isAutomatable());
    REQUIRE(speed->getNormalisableRange().start == 50.0f);
    REQUIRE(speed->getNormalisableRange().end == 3000.0f);
    speed->setValueNotifyingHost(0.0f);
    REQUIRE(speed->get() == 50.0f);
    speed->setValueNotifyingHost(1.0f);
    REQUIRE(speed->get() == 3000.0f);
    speed->setValueNotifyingHost(-0.5f);
    REQUIRE(speed->get() == 50.0f);
    speed->setValueNotifyingHost(1.5f);
    REQUIRE(speed->get() == 3000.0f);

    // State-load path clamps too (corrupt/future DAW values can't escape).
    juce::ValueTree tree = proc.apvts.copyState();
    for (int i = 0; i < tree.getNumChildren(); ++i) {
        auto c = tree.getChild(i);
        if (c.getProperty("id").toString() == params::ids::specSpeed)
            c.setProperty("value", -100.0f, nullptr);
        if (c.getProperty("id").toString() == params::ids::specWindow)
            c.setProperty("value", 5.0f, nullptr);
    }
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    REQUIRE(dynamic_cast<juce::AudioParameterFloat*>(
        dst.apvts.getParameter(params::ids::specSpeed))->get() == 50.0f);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specWindow) == 3);
    std::printf("4k-roundtrip | 8 spec_* round-trip ok, both paths clamp\n");
}

TEST_CASE("4k panel choice lists and defaults", "[params][4k]") {
    // The panel binds these same shared helpers — lists can't drift.
    REQUIRE(params::specFftSizeItems() == juce::StringArray({ "1024", "2048", "4096", "8192", "16384" }));
    REQUIRE(params::specOverlapItems() == juce::StringArray({ "0 %", "50 %", "75 %", "87.5 %" }));
    REQUIRE(params::specWindowItems() == juce::StringArray({ "Hann", "Blackman-Harris", "Kaiser", "Flat-top" }));

    StubProcessor proc;
    REQUIRE(specChoiceIndex(proc.apvts, params::ids::specFftSize) == 2); // 4096
    REQUIRE(specChoiceIndex(proc.apvts, params::ids::specOverlap) == 2); // 75 %
    REQUIRE(specChoiceIndex(proc.apvts, params::ids::specWindow) == 0);  // Hann
    REQUIRE(dynamic_cast<juce::AudioParameterFloat*>(
        proc.apvts.getParameter(params::ids::specSpeed))->get() == 300.0f);
    REQUIRE(findLookahead(proc.apvts)->get() == true); // lookahead ON
    std::printf("4k-lists | fft/overlap/window lists pinned, defaults 4096/75 %/Hann/300 ms/ON\n");
}

TEST_CASE("4k full panel configuration survives save/load", "[params][4k]") {
    StubProcessor src;
    setSpecChoice(src.apvts, params::ids::specFftSize, 0); // 1024
    setSpecChoice(src.apvts, params::ids::specOverlap, 3); // 87.5 %
    setSpecChoice(src.apvts, params::ids::specWindow, 1);   // BH
    setSpecChoice(src.apvts, params::ids::specSmooth, 0);   // Off
    setSpecChoice(src.apvts, params::ids::specTiltDb, 0);   // 0
    setSpecChoice(src.apvts, params::ids::specTop, 0);      // 0
    setSpecChoice(src.apvts, params::ids::specBottom, 0);    // -60
    auto* speed = dynamic_cast<juce::AudioParameterFloat*>(
        src.apvts.getParameter(params::ids::specSpeed));
    speed->setValueNotifyingHost(1.0f); // 3000 ms
    findLookahead(src.apvts)->setValueNotifyingHost(0.0f); // OFF

    juce::ValueTree tree = src.apvts.copyState();
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specFftSize) == 0);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specOverlap) == 3);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specWindow) == 1);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specSmooth) == 0);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specTiltDb) == 0);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specTop) == 0);
    REQUIRE(specChoiceIndex(dst.apvts, params::ids::specBottom) == 0);
    REQUIRE(dynamic_cast<juce::AudioParameterFloat*>(
        dst.apvts.getParameter(params::ids::specSpeed))->get() == 3000.0f);
    REQUIRE(findLookahead(dst.apvts)->get() == false);
    std::printf("4k-persist | full panel config + lookahead OFF round-trips\n");
}

// ---------------------------------------------------------------------------
// Step 4N4: insert zeroes the new band (schema defaults), preserves old
// slots byte-for-byte; removal keeps lower-survives/shift-left with no
// resets. APVTS-safe writes only (no gestures opened).
// ---------------------------------------------------------------------------

namespace {

bool getBandEnabled(juce::AudioProcessorValueTreeState& apvts, int b) {
    return dynamic_cast<juce::AudioParameterBool*>(
        apvts.getParameter(params::ids::bandEnabled(b)))->get();
}
void setBandEnabled(juce::AudioProcessorValueTreeState& apvts, int b,
                    bool enabled) {
    if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
            apvts.getParameter(params::ids::bandEnabled(b))))
        p->setValueNotifyingHost(enabled ? 1.0f : 0.0f);
}

struct BandVals {
    float atk = 0.0f, sus = 0.0f;
    bool enabled = true, mute = false, solo = false, aggr = false;
};
BandVals readBand(juce::AudioProcessorValueTreeState& apvts, int b) {
    BandVals v;
    v.atk = getBandAtk(apvts, b);
    v.sus = getBandSus(apvts, b);
    v.enabled = getBandEnabled(apvts, b);
    v.mute = getBandMute(apvts, b);
    v.solo = getBandSolo(apvts, b);
    v.aggr = getBandRelax(apvts, b);
    return v;
}
void requireBand(juce::AudioProcessorValueTreeState& apvts, int b,
                 const BandVals& want) {
    const BandVals v = readBand(apvts, b);
    REQUIRE(v.atk == want.atk);
    REQUIRE(v.sus == want.sus);
    REQUIRE(v.enabled == want.enabled);
    REQUIRE(v.mute == want.mute);
    REQUIRE(v.solo == want.solo);
    REQUIRE(v.aggr == want.aggr);
}
// Schema-default band (what every fresh slot holds — the 4N4 new band).
BandVals zeroedBand() {
    BandVals v;
    v.atk = 0.0f; v.sus = 0.0f; v.enabled = true;
    v.mute = false; v.solo = false; v.aggr = false;
    return v;
}

struct GestureProbe : juce::AudioProcessorListener {
    int begins = 0, ends = 0;
    void audioProcessorParameterChanged(juce::AudioProcessor*, int, float) override {}
    void audioProcessorChanged(juce::AudioProcessor*, const ChangeDetails&) override {}
    void audioProcessorParameterChangeGestureBegin(juce::AudioProcessor*, int) override {
        ++begins;
    }
    void audioProcessorParameterChangeGestureEnd(juce::AudioProcessor*, int) override {
        ++ends;
    }
};

} // namespace

TEST_CASE("4n4 insert zeroes new band at low/mid/high positions", "[params][4n4]") {
    // Base: 2 nodes {200,1000} -> 3 bands, distinct values AND flags
    // everywhere (band 1 deliberately disabled+muted+aggressive, so
    // inheritance vs zeroing is distinguishable on every field).
    auto setupBase = [](StubProcessor& proc) {
        setXover(proc.apvts, 0, true, 200.0f);
        setXover(proc.apvts, 1, true, 1000.0f);
        setBandAtkSus(proc.apvts, 0, 1.0f, -1.0f);
        setBandAtkSus(proc.apvts, 1, 2.0f, -2.0f);
        setBandAtkSus(proc.apvts, 2, 3.0f, -3.0f);
        setBandEnabled(proc.apvts, 0, true);
        setBandEnabled(proc.apvts, 1, false);
        setBandEnabled(proc.apvts, 2, true);
        setBandMuteSolo(proc.apvts, 0, false, false);
        setBandMuteSolo(proc.apvts, 1, true, false);
        setBandMuteSolo(proc.apvts, 2, false, true);
        setBandRelax(proc.apvts, 0, false);
        setBandRelax(proc.apvts, 1, true);
        setBandRelax(proc.apvts, 2, false);
    };
    const BandVals b0{ 1.0f, -1.0f, true, false, false, false };
    const BandVals b1{ 2.0f, -2.0f, false, true, false, true };
    const BandVals b2{ 3.0f, -3.0f, true, false, true, false };
    const BandVals zero = zeroedBand();
    // LOW: insert 50 Hz (pos 0) -> new slot 1; slot 0 keeps band 0.
    {
        StubProcessor proc;
        setupBase(proc);
        GestureProbe probe;
        proc.addListener(&probe);
        REQUIRE(params::insertCrossoverNode(proc.apvts, 50.0f));
        REQUIRE(proc.apvts.state.getNumChildren() == 58); // census untouched
        requireBand(proc.apvts, 0, b0);
        requireBand(proc.apvts, 1, zero); // 4N4: zeroed, not inherited
        requireBand(proc.apvts, 2, b1);   // shifted right, values intact
        requireBand(proc.apvts, 3, b2);
        REQUIRE(probe.begins == 0); // APVTS-safe writes open no gestures...
        REQUIRE(probe.ends == 0);   // ...and leave none open
        proc.removeListener(&probe);
    }
    // MID: insert 450 Hz (pos 1) -> new slot 2.
    {
        StubProcessor proc;
        setupBase(proc);
        REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
        requireBand(proc.apvts, 0, b0);
        requireBand(proc.apvts, 1, b1); // split band keeps everything
        requireBand(proc.apvts, 2, zero);
        requireBand(proc.apvts, 3, b2);
    }
    // HIGH: insert 5000 Hz (pos 2, append) -> new slot 3.
    {
        StubProcessor proc;
        setupBase(proc);
        REQUIRE(params::insertCrossoverNode(proc.apvts, 5000.0f));
        requireBand(proc.apvts, 0, b0);
        requireBand(proc.apvts, 1, b1);
        requireBand(proc.apvts, 2, b2);
        requireBand(proc.apvts, 3, zero);
    }
    std::printf("4n4-insert | low/mid/high zero the new slot, old slots byte-identical\n");
}

TEST_CASE("4n4 add/remove preserves pre-existing values", "[params][4n4]") {
    StubProcessor proc;
    setXover(proc.apvts, 0, true, 200.0f);
    setXover(proc.apvts, 1, true, 1000.0f);
    setBandAtkSus(proc.apvts, 0, 1.0f, -1.0f);
    setBandAtkSus(proc.apvts, 1, 2.0f, -2.0f);
    setBandAtkSus(proc.apvts, 2, 3.0f, -3.0f);
    setBandMuteSolo(proc.apvts, 1, true, false);
    setBandRelax(proc.apvts, 1, true);
    const BandVals b0 = readBand(proc.apvts, 0);
    const BandVals b1 = readBand(proc.apvts, 1);
    const BandVals b2 = readBand(proc.apvts, 2);
    GestureProbe probe;
    proc.addListener(&probe);
    // Add 450 (new slot 2 zeroed), then remove it: the merge keeps the
    // LOWER band, higher shift left — pre-existing values round-trip
    // exactly, nothing reset, nothing stranded.
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    requireBand(proc.apvts, 2, zeroedBand());
    REQUIRE(params::removeCrossoverNode(proc.apvts, 1));
    requireBand(proc.apvts, 0, b0);
    requireBand(proc.apvts, 1, b1);
    requireBand(proc.apvts, 2, b2);
    // Removal alone never zeroes: drop node 200 (order 0) — lower (band 0)
    // survives, old band 2 shifts into slot 1.
    REQUIRE(params::removeCrossoverNode(proc.apvts, 0));
    requireBand(proc.apvts, 0, b0);
    requireBand(proc.apvts, 1, b2);
    REQUIRE(probe.begins == 0);
    REQUIRE(probe.ends == 0);
    proc.removeListener(&probe);
    std::printf("4n4-addremove | round-trip exact, removal never resets\n");
}
