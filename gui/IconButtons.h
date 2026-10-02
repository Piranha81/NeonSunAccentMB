// IconButtons.h — speaker tri-state + lightning toggle (Step 4M3).
//
// Drawn icon buttons (Drawable paths / Path strokes, no image assets).
// Greyscale + reserved red ONLY: the listen states (solo/mute) are the
// only red on screen; nothing here is ever band-tinted (neutral rule).
// Strokes scale to the button bounds (correct at 6-band strip sizes).
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

// Listen tri-state, mirrored from the band's solo/mute params (mute wins).
// The owner cycles the params; the button only displays + forwards clicks.
class ListenButton final : public juce::Button {
public:
    enum class State { Off, Solo, Mute };

    ListenButton();
    ~ListenButton() override = default;

    ListenButton(const ListenButton&) = delete;
    ListenButton& operator=(const ListenButton&) = delete;

    void setListenState(State s);
    [[nodiscard]] State listenState() const noexcept { return state_; }

protected:
    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted,
                     bool shouldDrawButtonAsDown) override;

private:
    State state_ = State::Off;
};

// Aggressive toggle: OFF = relaxed (dark icon on dark), ON = inverted
// (light background, dark bolt). Toggle state drives the paint; the owner
// binds a static ButtonAttachment (4M2 discipline, unchanged).
class BoltButton final : public juce::ToggleButton {
public:
    BoltButton();
    ~BoltButton() override = default;

    BoltButton(const BoltButton&) = delete;
    BoltButton& operator=(const BoltButton&) = delete;

protected:
    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted,
                     bool shouldDrawButtonAsDown) override;
};

} // namespace accent::gui
