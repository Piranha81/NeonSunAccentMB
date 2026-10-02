// BandArea.h — central canvas: spectrum + per-band strips + circled + hover.
#pragma once
#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include "../plugin/SharedState.h"

namespace accent::gui {
class SpectrumAnalyzer;
class BandStrip;

class BandArea final : public juce::Component, private juce::Timer {
public:
    BandArea(juce::AudioProcessorValueTreeState& apvts, plugin::SharedState& shared);
    ~BandArea() override;

    BandArea(const BandArea&) = delete;
    BandArea& operator=(const BandArea&) = delete;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;

    // Message-thread topology sync: strip count follows the enabled node
    // count (bands = nodes + 1, clamped 1..6) — the same node add/remove
    // path the analyzer observes (poll, no listeners). Always relayouts
    // too (node drags move frequencies without changing the count).
    // Called by the 30 Hz timer on change; public so tests drive rebuilds
    // deterministically.
    void pollBandTopology();
    [[nodiscard]] int stripCount() const noexcept { return (int)strips_.size(); }
    [[nodiscard]] BandStrip* strip(int k) noexcept {
        return (k >= 0 && k < (int)strips_.size()) ? strips_[(std::size_t)k].get()
                                                   : nullptr;
    }

private:
    void timerCallback() override;
    void rebuildStrips(int bands);
    void layoutStrips();

    juce::AudioProcessorValueTreeState& apvts_;
    plugin::SharedState& shared_;
    std::unique_ptr<SpectrumAnalyzer> spectrum_;
    std::vector<std::unique_ptr<BandStrip>> strips_;
    juce::Point<int> hoverPos_;
    bool showPlus_ = false;
    // Cached sounding-node frequencies for change detection (count +
    // positions — a drag moves frequencies with no count change).
    int lastNodes_ = -1; // -1 = never synced (forces first layout)
    float lastHz_[5] = {};
};

} // namespace accent::gui
