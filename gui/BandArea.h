// BandArea.h — central canvas: spectrum + per-band strips + circled + hover.
#pragma once
#include <atomic>
#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include "../plugin/SharedState.h"

namespace accent::gui {
class SpectrumAnalyzer;
class BandStrip;
class TransientBox;

// BypassVeil — editor-level translucent overlay (Step 4N13): dims the
// full-height frequency segment of each bypassed (Enabled=false) band so
// bypass reads at a glance. Paint-only: never intercepts mouse (hit-tests
// pass through to the controls underneath). Reads the same authority as
// the cards (orderedXoverFreqs + dsp::freqToNorm over fullscreen bounds)
// — no second mapper, no cache: regions are always live, so add/remove/
// drag can never go stale. Off-thread changes request a repaint via a
// coalesced flag consumed on the message thread.
class BypassVeil final : public juce::Component,
                        private juce::Timer,
                         private juce::AudioProcessorValueTreeState::Listener {
public:
    explicit BypassVeil(juce::AudioProcessorValueTreeState& apvts);
    ~BypassVeil() override;

    BypassVeil(const BypassVeil&) = delete;
    BypassVeil& operator=(const BypassVeil&) = delete;

    void paint(juce::Graphics& g) override;

    // Sounding bands = enabled nodes + 1, clamped (same rule as the row).
    [[nodiscard]] int bandCount() const;
    // Bypass display: true = processing bypassed (Enabled false).
    [[nodiscard]] bool isBypassed(int band) const;
    // Bypassed band's x-interval, full height (empty when sounding or
    // unmapped — fail open, never crash).
    [[nodiscard]] juce::Rectangle<int> bandRect(int band) const;

private:
    void timerCallback() override;
    std::atomic<bool> repaintPending_{false};
    void parameterChanged(const juce::String& parameterID, float newValue) override;

    juce::AudioProcessorValueTreeState& apvts_;
};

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
    [[nodiscard]] SpectrumAnalyzer* spectrum() noexcept { return spectrum_.get(); }

    // Step 4N16 live body hit-routing: the lane whose CURRENT expanded
    // body (value-driven bounds, strip coords -> area coords) contains
    // the point, or nullptr. Expanded lanes overflow their fixed strip
    // cards, so JUCE delivers those points to the fullscreen spectrum
    // behind — the analyzer consults this before its add/remove path so
    // the body keeps priority (reset once, consumed). Frontmost strip
    // first (reverse add order = z-order); attack before sustain
    // (disjoint columns — order never matters). Body == lane bounds
    // (the filled panel); halo spill, frame pads and gaps are NOT
    // bodies. Live only: shrunk regions instantly stop matching.
    [[nodiscard]] TransientBox* transientBoxAt(juce::Point<int> areaPos) noexcept;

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
