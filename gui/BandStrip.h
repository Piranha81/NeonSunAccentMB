// BandStrip.h — one band's control card (Steps 4M2 strips, 4M3/4N9 icons).
//
// Owns two fixed-band TransientBox lanes (attack + sustain) plus an icon
// column, top to bottom: Bypass, speaker tri-state (solo/mute), lightning
// (aggressive) — hover-only tooltips, no visible captions (4N1). All
// attachments are static: built once at construction, destroyed with the
// strip — no rebinding, ever. Strip k always addresses band k (slot ==
// storage invariant); topology changes destroy and recreate strips instead
// of rebinding them.
#pragma once
#include <atomic>
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "../plugin/SharedState.h"
#include "IconButtons.h"
#include "TransientBox.h"

namespace accent::gui {

class BandStrip final : public juce::Component,
                        private juce::Timer,
                        private juce::AudioProcessorValueTreeState::Listener,
                        private juce::ComponentListener {
public:
    // Explicit frame padding (strip-local pixels each side).
    static constexpr int kFramePad = 3;

    BandStrip(juce::AudioProcessorValueTreeState& apvts,
              plugin::SharedState& shared,
              int band);
    ~BandStrip() override;

    BandStrip(const BandStrip&) = delete;
    BandStrip& operator=(const BandStrip&) = delete;

    [[nodiscard]] int band() const noexcept { return band_; }
    TransientBox& attackBox() noexcept { return attackBox_; }
    TransientBox& sustainBox() noexcept { return sustainBox_; }
    BypassButton& bypassButton() noexcept { return bypassButton_; }
    ListenButton& listenButton() noexcept { return listenButton_; }
    BoltButton& aggrButton() noexcept { return aggrButton_; }

    // Live decorative outlines, strip-local coords (Step 4N11): one
    // rounded rect per lane plus a narrow connector around the icon
    // buttons — each follows ONLY its own part (attack grows up without
    // moving the sustain outline and vice versa). No union rect: the
    // union would expand both sides when one lane grows. Computed on
    // demand (always current). Painted by the OWNER
    // (BandArea::paintOverChildren): a strip cannot paint outside its own
    // bounds. Decoration only — computing them never touches child
    // bounds, and no outline ever divides a control or button.
    [[nodiscard]] juce::Rectangle<int> attackFrame() const;
    [[nodiscard]] juce::Rectangle<int> sustainFrame() const;
    [[nodiscard]] juce::Rectangle<int> iconFrame() const;

    // Displayed listen state, mirrored from the band's solo/mute params
    // (mute wins — same precedence as the DSP).
    [[nodiscard]] ListenButton::State listenState() const;
    // Tri-state cycle OFF -> SOLO -> MUTE -> OFF, writing only params that
    // change (both belong to this band only). The icon's onClick calls
    // this; tests drive it through the button (4J pattern).
    void clickListen();

    // Bypass display: true = processing bypassed (bandEnabled false —
    // inverted UI mapping, verified 4N9: disabled bands pass dry through
    // the crossover sum). Values stored untouched; unbypass restores them.
    [[nodiscard]] bool isBypassed() const;
    // Bypass toggle, writing only on change (this band's flag only). The
    // icon's onClick calls this; tests drive it through the button.
    void clickBypass();

    // Ends any open knob gesture on both lanes (owner calls this before
    // destroying the strip on topology rebuild — a begin must never lose
    // its end).
    void cancelDragForRebuild();

    void resized() override;

private:
    void timerCallback() override;
    std::atomic<bool> iconsPending_{false};
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void refreshIconVisuals(); // icon states + tooltips from params
    // Lane moved/resized (expansion): the owner-painted frame must follow
    // — repaint the parent (cheap: BandArea::paint is a no-op, frames only).
    void componentMovedOrResized(juce::Component&, bool, bool) override;

    juce::AudioProcessorValueTreeState& apvts_;
    const int band_;
    TransientBox attackBox_;
    TransientBox sustainBox_;
    // Icon column, top to bottom: Bypass, Listen, Aggressive (drawn buttons
    // only — 4N1 removed the visible captions; state and action live in
    // hover-only tooltips. Greyscale + reserved red only — never
    // band-tinted).
    // Declared before the attachment so teardown detaches first.
    BypassButton bypassButton_;
    ListenButton listenButton_;
    BoltButton aggrButton_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> aggrAtt_;
};

} // namespace accent::gui
