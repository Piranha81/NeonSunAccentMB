// HeaderBar.h — top-left intruding compact panel: logo + NEONSUN (Meier style) + Accent + subtitle.
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

class HeaderBar final : public juce::Component {
public:
    HeaderBar();
    ~HeaderBar() override = default;
private:
    void paint(juce::Graphics&) override;
    std::unique_ptr<juce::Drawable> logo_;
};

} // namespace accent::gui
