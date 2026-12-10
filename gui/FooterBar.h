#pragma once
#include <atomic>
#include <functional>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "CustomKnob.h"

namespace accent::gui {

class FooterBar final : public juce::Component, private juce::Timer, private juce::AudioProcessorValueTreeState::Listener {
public:
    FooterBar(juce::AudioProcessorValueTreeState& apvts);
    ~FooterBar() override;

    // Wired by the editor: opens the spectrum settings panel.
    std::function<void()> onSettingsClicked;
    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseMove(const juce::MouseEvent& e) override;
private:
    void timerCallback() override;
    std::atomic<bool> bypassPending_{false};
    void parameterChanged(const juce::String& id, float) override;
    void updateBypassButtonFromParam();
    void updateChildOpacity();

    juce::AudioProcessorValueTreeState& apvts_;
    bool isHovered_ = false;
    juce::TextButton powerButton_{ "power" };
    juce::TextButton settingsButton_{ "settings" };
    std::unique_ptr<CustomKnob> mixKnob_;
    std::unique_ptr<CustomKnob> outputKnob_;
};

} // namespace accent::gui
