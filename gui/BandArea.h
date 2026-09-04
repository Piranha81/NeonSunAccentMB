// BandArea.h — central canvas: spectrum + A/S boxes + circled + hover.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include "../plugin/SharedState.h"

namespace accent::gui {
class SpectrumAnalyzer;
class TransientBox;

class BandArea final : public juce::Component, private juce::Timer {
public:
    BandArea(juce::AudioProcessorValueTreeState& apvts, plugin::SharedState& shared);
    ~BandArea() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;

private:
    void timerCallback() override;

    juce::AudioProcessorValueTreeState& apvts_;
    plugin::SharedState& shared_;
    std::unique_ptr<SpectrumAnalyzer> spectrum_;
    std::unique_ptr<TransientBox> attackBox_;
    std::unique_ptr<TransientBox> sustainBox_;
    juce::Point<int> hoverPos_;
    bool showPlus_ = false;
};

} // namespace accent::gui
