// HoverTooltip.h — general popup label shown on top of hovered control.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

class HoverTooltip final : public juce::Component {
public:
    HoverTooltip();
    void paint(juce::Graphics& g) override;
    void showFor(juce::Component* target, const juce::String& text);
    void hideTip();
    bool isShowing() const { return showing_; }

private:
    juce::String text_;
    juce::Component* target_ = nullptr;
    bool showing_ = false;
};

} // namespace accent::gui
