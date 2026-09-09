// HoverTooltip.h — general popup label shown on top of hovered control.
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

class HoverTooltip final : public juce::Component,
                           private juce::Label::Listener {
public:
    HoverTooltip();
    ~HoverTooltip() override;
    void paint(juce::Graphics& g) override;
    void showFor(juce::Component* target, const juce::String& text);
    // Two-line variant for Attack/Sustain: name + signed dB value. Same
    // component, font, style, and hover behavior; only the content differs.
    // The second line is directly editable (click it and type a new value).
    void showForLines(juce::Component* target, const juce::String& line1,
                      const juce::String& line2);
    void hideTip();
    bool isShowing() const { return showing_; }
    bool isShowingFor(juce::Component* target) const { return showing_ && target_ == target; }
    bool isEditingValue() const;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;

private:
    void layoutFor(juce::Component* target, const juce::StringArray& lines);
    void labelTextChanged(juce::Label* labelThatHasChanged) override;
    void editorShown(juce::Label* label, juce::TextEditor& editor) override;

    juce::StringArray lines_;
    juce::Component* target_ = nullptr;
    bool showing_ = false;
    // Editable second line (Attack/Sustain value). Transparent and borderless
    // so it looks identical to the painted text until clicked.
    std::unique_ptr<juce::Label> valueLabel_;
};

} // namespace accent::gui
