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

namespace {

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

    // Layout census via the state tree: 4 bands x (attack + sustain +
    // enabled) + mix + output + bypass + lookahead + 6 spec_* = 22.
    REQUIRE(proc.apvts.state.getNumChildren() == 22);
    int automatable = 0;
    for (int i = 0; i < proc.apvts.state.getNumChildren(); ++i) {
        const auto id = proc.apvts.state.getChild(i).getProperty("id").toString();
        if (auto* q = proc.apvts.getParameter(id))
            if (q->isAutomatable())
                ++automatable;
    }
    // Everything except the 6 spec_* display settings and lookahead.
    REQUIRE(automatable == 15);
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
