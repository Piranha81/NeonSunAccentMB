// BandStrip.h — one band's control card (Step 4M2 strips, 4M3 icons).
//
// Owns two fixed-band TransientBox lanes (attack + sustain) plus an icon
// column: speaker tri-state (solo/mute) on top, lightning (aggressive)
// below (hover-only tooltips, no visible captions — 4N1). All attachments
// are static: built once at
// construction, destroyed with the strip — no rebinding, ever. Strip k
// always addresses band k (slot == storage invariant); topology changes
// destroy and recreate strips instead of rebinding them.
#pragma once
#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "../plugin/SharedState.h"
#include "IconButtons.h"
#include "TransientBox.h"

namespace accent::gui {

class BandStrip final : public juce::Component,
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
    ListenButton& listenButton() noexcept { return listenButton_; }
    BoltButton& aggrButton() noexcept { return aggrButton_; }

    // Live decorative frame, strip-local coords: the union of both lane
    // bounds plus kFramePad. Computed on demand (always current — lanes
    // expand via updateGeometry on drags/commits). Painted by the OWNER
    // (BandArea::paintOverChildren): a strip cannot paint outside its own
    // bounds, so the owner draws it. Decoration only — computing it never
    // touches child bounds.
    [[nodiscard]] juce::Rectangle<int> frameBounds() const;

    // Displayed listen state, mirrored from the band's solo/mute params
    // (mute wins — same precedence as the DSP).
    [[nodiscard]] ListenButton::State listenState() const;
    // Tri-state cycle OFF -> SOLO -> MUTE -> OFF, writing only params that
    // change (both belong to this band only). The icon's onClick calls
    // this; tests drive it through the button (4J pattern).
    void clickListen();

    // Ends any open knob gesture on both lanes (owner calls this before
    // destroying the strip on topology rebuild — a begin must never lose
    // its end).
    void cancelDragForRebuild();

    void resized() override;

private:
    void parameterChanged(const juce::String& parameterID, float newValue) override;
    void refreshListenVisuals(); // button state + tooltips from params
    // Lane moved/resized (expansion): the owner-painted frame must follow
    // — repaint the parent (cheap: BandArea::paint is a no-op, frames only).
    void componentMovedOrResized(juce::Component&, bool, bool) override;

    juce::AudioProcessorValueTreeState& apvts_;
    const int band_;
    TransientBox attackBox_;
    TransientBox sustainBox_;
    // Icon column (drawn buttons only — 4N1 removed the visible captions;
    // state and action live in hover-only tooltips. Greyscale + reserved
    // red only — never band-tinted).
    // Declared before the attachment so teardown detaches first.
    ListenButton listenButton_;
    BoltButton aggrButton_;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> aggrAtt_;
};

} // namespace accent::gui
