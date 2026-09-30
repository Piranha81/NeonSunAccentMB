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

    // Layout census via the state tree (Step 4E): 6 bands x (attack +
    // sustain + enabled + mute + solo + relax) + mix + output + bypass +
    // lookahead + 6 spec_* + 5 xover (enabled + hz) = 56. Automatable:
    // band_0 x3 + mix/output/bypass + 5 xover_hz = 11 (bands 1..5 +
    // xover_enabled + mute/solo/relax dormant).
    REQUIRE(proc.apvts.state.getNumChildren() == 56);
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
    // Known 3-node set with distinct per-slot band params.
    setXover(proc.apvts, 0, true, 200.0f);
    setXover(proc.apvts, 1, true, 1000.0f);
    setXover(proc.apvts, 2, true, 5000.0f);
    setBandAtkSus(proc.apvts, 0, 1.0f, -1.0f);
    setBandAtkSus(proc.apvts, 1, 2.0f, -2.0f);
    setBandAtkSus(proc.apvts, 2, 3.0f, -3.0f);
    setBandAtkSus(proc.apvts, 3, 4.0f, -4.0f);
    float f[5]{};
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 3);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 1000.0f);
    REQUIRE(f[2] == 5000.0f);

    // Insert 450 Hz between bands 1 and 2 (the feasible window between 200
    // and 1000 Hz under the 2.0 ratio rule is [400, 500]): bands above shift
    // one slot right, the new upper band inherits the split band's params.
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 4);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 4);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 450.0f);
    REQUIRE(f[2] == 1000.0f);
    REQUIRE(f[3] == 5000.0f);
    REQUIRE(getBandAtk(proc.apvts, 0) == 1.0f);
    REQUIRE(getBandAtk(proc.apvts, 1) == 2.0f);
    REQUIRE(getBandAtk(proc.apvts, 2) == 2.0f); // inherited from split band 1
    REQUIRE(getBandAtk(proc.apvts, 3) == 3.0f); // shifted right
    REQUIRE(getBandAtk(proc.apvts, 4) == 4.0f); // shifted right
    REQUIRE(getBandSus(proc.apvts, 2) == -2.0f);
    REQUIRE(getBandSus(proc.apvts, 3) == -3.0f);

    // Remove the 1000 Hz node (order index 2): merged band keeps the LOWER
    // neighbour's params (band 2 == 2.0 dB), higher bands shift left.
    REQUIRE(params::removeCrossoverNode(proc.apvts, 2));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);
    REQUIRE(params::orderedXoverFreqs(proc.apvts, f) == 3);
    REQUIRE(f[0] == 200.0f);
    REQUIRE(f[1] == 450.0f);
    REQUIRE(f[2] == 5000.0f);
    REQUIRE(getBandAtk(proc.apvts, 2) == 2.0f); // lower neighbour kept
    REQUIRE(getBandAtk(proc.apvts, 3) == 4.0f); // shifted left
    REQUIRE(getBandSus(proc.apvts, 2) == -2.0f);
    REQUIRE(getBandSus(proc.apvts, 3) == -4.0f);

    // Removal never errors: out-of-range indices are no-ops.
    REQUIRE(!params::removeCrossoverNode(proc.apvts, 3));
    REQUIRE(!params::removeCrossoverNode(proc.apvts, -1));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 3);

    // Insertion at the 5-node maximum is a no-op.
    REQUIRE(params::insertCrossoverNode(proc.apvts, 8000.0f));
    REQUIRE(params::insertCrossoverNode(proc.apvts, 9000.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 5);
    REQUIRE(!params::insertCrossoverNode(proc.apvts, 10000.0f));
    REQUIRE(params::enabledXoverCount(proc.apvts) == 5);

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
    REQUIRE(params::kSchemaVersion == 4); // bumped 3 -> 4 by 4E (band relax)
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
    // their routing flags; the new upper band inherits the split band's.
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    REQUIRE(getBandMute(proc.apvts, 1) == true);  // split band keeps mute
    REQUIRE(getBandMute(proc.apvts, 2) == true);  // inherited from band 1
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
// Step 4E: dormant Relax toggle per slot (all six bands, band 0 included).
// Persisted, non-automatable, UI-invisible; default false = 4D trajectory.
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
    REQUIRE(params::kSchemaVersion == 4);
    for (int b = 0; b <= 5; ++b) {
        auto* r = dynamic_cast<juce::AudioParameterBool*>(
            proc.apvts.getParameter(params::ids::bandRelax(b)));
        REQUIRE(r != nullptr);
        REQUIRE(r->get() == false); // neutral default: 4D trajectory
        REQUIRE(!r->isAutomatable());
    }
}

TEST_CASE("4e relax persistence and upgrade", "[params][4e]") {
    StubProcessor src;
    setBandRelax(src.apvts, 0, true);
    setBandRelax(src.apvts, 3, true);
    setBandMuteSolo(src.apvts, 2, true, true);
    setBandAtkSus(src.apvts, 2, 6.0f, -6.0f);

    // v4 round-trip preserves relax alongside everything else.
    juce::ValueTree tree = src.apvts.copyState();
    StubProcessor dst;
    dst.apvts.replaceState(tree);
    REQUIRE(getBandRelax(dst.apvts, 0) == true);
    REQUIRE(getBandRelax(dst.apvts, 3) == true);
    REQUIRE(getBandRelax(dst.apvts, 1) == false);
    REQUIRE(getBandAtk(dst.apvts, 2) == 6.0f);

    // v3-session upgrade: strip every 4E key (band_*_relax) to mimic a
    // version-3 session, then load into a FRESH instance — missing keys
    // fall back to neutral (false = 4D trajectory) while the rest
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
    setBandRelax(proc.apvts, 1, true);   // band 1 relaxed
    setBandRelax(proc.apvts, 2, false);
    // Insert 450 Hz between bands 1 and 2: the new upper band inherits the
    // split band's relax; higher bands shift right with theirs.
    REQUIRE(params::insertCrossoverNode(proc.apvts, 450.0f));
    REQUIRE(getBandRelax(proc.apvts, 1) == true);  // split band keeps relax
    REQUIRE(getBandRelax(proc.apvts, 2) == true);  // inherited from band 1
    REQUIRE(getBandRelax(proc.apvts, 3) == false); // shifted right
    // Remove the 450 Hz node (order index 1): merge keeps the LOWER
    // neighbour's relax; higher bands shift left.
    REQUIRE(params::removeCrossoverNode(proc.apvts, 1));
    REQUIRE(getBandRelax(proc.apvts, 1) == true);  // lower neighbour kept
    REQUIRE(getBandRelax(proc.apvts, 2) == false); // shifted left
}

// ---------------------------------------------------------------------------
// Step 4F (micro): percent-style labels for attack/sustain. DISPLAY ONLY:
// parameter label "%" + exponent-percent text (value/6*100, signed integer
// + " %" suffix). IDs, ranges, defaults, normalised mappings, automation,
// schema, DSP: all byte-identical (pinned below).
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

    // Anchors: 0 -> "0 %", +1.3 -> "+22 %" (21.67), -6 -> "-100 %",
    // +15 -> "+250 %", -24 sustain -> "-400 %".
    REQUIRE(textOf(atk0id, 0.0f) == "0 %");
    REQUIRE(textOf(atk0id, 1.3f) == "+22 %");
    REQUIRE(textOf(atk0id, -6.0f) == "-100 %");
    REQUIRE(textOf(atk0id, 15.0f) == "+250 %");
    REQUIRE(textOf(atk0id, -15.0f) == "-250 %");
    REQUIRE(textOf(sus0id, 0.0f) == "0 %");
    REQUIRE(textOf(sus0id, 24.0f) == "+400 %");
    REQUIRE(textOf(sus0id, -24.0f) == "-400 %");
    REQUIRE(textOf(sus0id, 6.0f) == "+100 %");

    // Label "%" + identical rule on all 12 (public band_0 and dormant 1..5).
    for (int b = 0; b <= 5; ++b) {
        auto* a = proc.apvts.getParameter(params::ids::bandAttack(b));
        auto* s = proc.apvts.getParameter(params::ids::bandSustain(b));
        REQUIRE(a != nullptr);
        REQUIRE(s != nullptr);
        REQUIRE(a->getLabel() == "%");
        REQUIRE(s->getLabel() == "%");
        REQUIRE(textOf(params::ids::bandAttack(b), 1.3f) == "+22 %");
        REQUIRE(textOf(params::ids::bandSustain(b), -6.0f) == "-100 %");
    }

    // Textual round-trip within display resolution. JUCE 8 getValueForText
    // returns the NORMALISED value (hosts feed it to setValue), so the
    // round-trip compares normalised: 1 % display step = 0.06 units =
    // 0.002 normalised (attack) / 0.00125 (sustain); rounding error <=
    // half a step. Boundaries incl.
    auto normOf = [&](const juce::String& id, float denormalisedV) {
        auto* p = dynamic_cast<juce::AudioParameterFloat*>(
            proc.apvts.getParameter(id));
        REQUIRE(p != nullptr);
        return p->getNormalisableRange().convertTo0to1(denormalisedV);
    };
    for (float v : { -15.0f, -6.0f, -1.3f, 0.0f, 1.3f, 6.0f, 15.0f }) {
        const float back = valueOf(atk0id, textOf(atk0id, v));
        REQUIRE(std::fabs(back - normOf(atk0id, v)) <= 0.002f);
    }
    for (float v : { -24.0f, -6.0f, 0.0f, 6.0f, 24.0f }) {
        const float back = valueOf(sus0id, textOf(sus0id, v));
        REQUIRE(std::fabs(back - normOf(sus0id, v)) <= 0.002f);
    }
    // Generic-editor spellings parse back with the same rule ("+20 %" ->
    // 1.2 units -> normalised; "20%" and "-100 %" likewise).
    REQUIRE(std::fabs(valueOf(atk0id, "+20 %") - normOf(atk0id, 1.2f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(atk0id, "20%") - normOf(atk0id, 1.2f)) <= 1e-6f);
    REQUIRE(std::fabs(valueOf(sus0id, "-100 %") - normOf(sus0id, -6.0f)) <= 1e-6f);

    // Compatibility pin (byte-identical to pre-change): census 56,
    // schema 4, ranges/defaults/order untouched. Order pinned at the
    // layout seams (per-band sextets, xover block, globals, spec block).
    REQUIRE(proc.apvts.state.getNumChildren() == 56);
    REQUIRE(params::kSchemaVersion == 4);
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
    // seam positions below pin the full 56-ID sequence without hardcoding
    // it; any ID/range/count change breaks census, seams, or sortedness.
    for (int i = 1; i < proc.apvts.state.getNumChildren(); ++i)
        REQUIRE(childId(i - 1).compare(childId(i)) < 0);
    REQUIRE(childId(0) == params::ids::bandAttack(0));
    REQUIRE(childId(5) == params::ids::bandSustain(0));
    REQUIRE(childId(6) == params::ids::bandAttack(1));
    REQUIRE(childId(35) == params::ids::bandSustain(5));
    REQUIRE(childId(36) == params::ids::bypass);
    REQUIRE(childId(38) == params::ids::mix);
    REQUIRE(childId(46) == params::ids::xoverEnabled(0));
    REQUIRE(childId(55) == params::ids::xoverHz(4));
    std::printf("4f-pct | anchors ok, label %%, round-trip <=0.002 norm, census 56, schema 4, ranges/order pinned\n");
}
