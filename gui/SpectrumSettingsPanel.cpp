// SpectrumSettingsPanel.cpp — modal card with APVTS-attached controls.
//
// All controls bind directly to persisted non-automatable params (spec_*
// analyzer settings + the lookahead toggle), so values persist through the
// existing DAW state save/restore with no extra plumbing. No DSP, audio, or
// analyzer-engine code is touched here.
#include "SpectrumSettingsPanel.h"
#include "AccentLookAndFeel.h"
#include "../plugin/AudioParameters.h"

namespace accent::gui {

LookaheadSwitch::LookaheadSwitch() : juce::ToggleButton("") {
    setClickingTogglesState(true);
    setWantsKeyboardFocus(false); // never steal DAW keys
}

void LookaheadSwitch::paintButton(juce::Graphics& g, bool isOver, bool isDown) {
    // Compact track + thumb, fixed 48x24 left-aligned in the row (the row
    // label carries the name; empty caption). ON = accent track (theme
    // toggle-ON convention — never listen-red), OFF = neutral track.
    // Greyscale + theme accent only; state comes from getToggleState().
    constexpr float sw = 48.0f, sh = 24.0f;
    const float x = 0.0f;
    const float y = juce::jmax(0.0f, ((float)getHeight() - sh) * 0.5f);
    const bool on = getToggleState();
    juce::Colour track = on ? Theme::accent() : Theme::surface0();
    if (isDown)
        track = track.withMultipliedLightness(0.9f);
    else if (isOver)
        track = track.withMultipliedLightness(1.1f);
    g.setColour(track);
    g.fillRoundedRectangle(x, y, sw, sh, sh * 0.5f);
    g.setColour(on ? Theme::accentEdge() : Theme::hairline());
    g.drawRoundedRectangle(x + 0.5f, y + 0.5f, sw - 1.0f, sh - 1.0f,
                           sh * 0.5f, 1.0f);
    constexpr float td = 18.0f; // thumb diameter
    const float tx = on ? (x + sw - 3.0f - td) : (x + 3.0f);
    const float ty = y + (sh - td) * 0.5f;
    juce::Colour thumb = on ? juce::Colour(0xFFF5F5F5) : Theme::textDim();
    if (!on) {
        if (isDown)
            thumb = thumb.withMultipliedLightness(0.85f);
        else if (isOver)
            thumb = thumb.withMultipliedLightness(1.2f);
    }
    g.setColour(thumb);
    g.fillEllipse(tx, ty, td, td);
}

SpectrumSettingsOverlay::SpectrumSettingsOverlay(juce::AudioProcessorValueTreeState& apvts)
    : apvts_(apvts) {
    setVisible(false);
    setWantsKeyboardFocus(true);
    setInterceptsMouseClicks(true, true);

    titleLabel_.setJustificationType(juce::Justification::centredLeft);
    titleLabel_.setColour(juce::Label::textColourId, Theme::text());
    titleLabel_.setFont(juce::Font(juce::FontOptions(15.0f).withName("Inter").withStyle("Medium")));
    addAndMakeVisible(titleLabel_);

    closeButton_.setButtonText(juce::String::fromUTF8(u8"\u00d7"));
    closeButton_.getProperties().set("textXOffsetPx", 1.0);
    closeButton_.getProperties().set("textYOffsetPx", -1.5); // "x" glyph sits low
    closeButton_.setWantsKeyboardFocus(false);
    closeButton_.onClick = [this] { hidePanel(); };
    addAndMakeVisible(closeButton_);

    auto setupLabel = [](juce::Label& l) {
        l.setJustificationType(juce::Justification::centredLeft);
        l.setColour(juce::Label::textColourId, Theme::textDim());
        l.setFont(juce::Font(juce::FontOptions(13.0f).withName("Inter")));
    };
    setupLabel(fftLabel_);
    setupLabel(speedLabel_);
    setupLabel(smoothLabel_);
    setupLabel(tiltLabel_);
    setupLabel(rangeLabel_);
    setupLabel(topLabel_);
    setupLabel(bottomLabel_);
    setupLabel(overlapLabel_);
    setupLabel(windowLabel_);
    setupLabel(lookaheadLabel_);
    rangeLabel_.setColour(juce::Label::textColourId, Theme::text());
    for (auto* l : { &fftLabel_, &speedLabel_, &smoothLabel_, &tiltLabel_,
                       &rangeLabel_, &topLabel_, &bottomLabel_,
                       &overlapLabel_, &windowLabel_, &lookaheadLabel_ })
        addAndMakeVisible(l);

    auto setupCombo = [](juce::ComboBox& c) {
        c.setColour(juce::ComboBox::backgroundColourId, Theme::surface0());
        c.setColour(juce::ComboBox::textColourId, Theme::text());
        c.setColour(juce::ComboBox::outlineColourId, Theme::hairline());
        c.setColour(juce::ComboBox::arrowColourId, Theme::textDim());
    };
    for (auto* c : { &fftBox_, &smoothBox_, &tiltBox_, &topBox_, &bottomBox_,
                       &overlapBox_, &windowBox_ }) {
        setupCombo(*c);
        addAndMakeVisible(c);
    }
    fftBox_.addItemList(params::specFftSizeItems(), 1);
    smoothBox_.addItemList(params::specSmoothItems(), 1);
    tiltBox_.addItemList(params::specTiltDbItems(), 1);
    topBox_.addItemList(params::specTopItems(), 1);
    bottomBox_.addItemList(params::specBottomItems(), 1);
    overlapBox_.addItemList(params::specOverlapItems(), 1);
    windowBox_.addItemList(params::specWindowItems(), 1);

    // Lookahead renders as a compact on/off switch (row label names it,
    // empty caption). Hosts re-read the reported latency on playback
    // restart — expected behaviour, not a bug (see handoff 4K).
    lookaheadButton_.setWantsKeyboardFocus(false); // never steal DAW keys
    lookaheadButton_.setTooltip(
        "2 ms detector lookahead. Hosts apply the new latency on playback restart.");
    addAndMakeVisible(lookaheadButton_);

    // Average Time stays in milliseconds at all values ("1000 ms", never "1 s").
    speedSlider_.setSliderStyle(juce::Slider::LinearHorizontal);
    speedSlider_.setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 20);
    speedSlider_.setTextValueSuffix(" ms");
    speedSlider_.setNumDecimalPlacesToDisplay(0);
    speedSlider_.setColour(juce::Slider::thumbColourId, Theme::accent());
    speedSlider_.setColour(juce::Slider::trackColourId, Theme::hairline());
    speedSlider_.setColour(juce::Slider::backgroundColourId, Theme::surface0());
    speedSlider_.setColour(juce::Slider::textBoxTextColourId, Theme::text());
    speedSlider_.setColour(juce::Slider::textBoxBackgroundColourId, Theme::surface0());
    speedSlider_.setColour(juce::Slider::textBoxOutlineColourId, Theme::hairline());
    addAndMakeVisible(speedSlider_);

    resetButton_.setButtonText("Reset");
    resetButton_.getProperties().set("labelFont", true); // 13 px like panel labels
    resetButton_.setWantsKeyboardFocus(false);
    resetButton_.onClick = [this] { resetAnalyzerSettings(); };
    addAndMakeVisible(resetButton_);

    fftAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specFftSize, fftBox_);
    speedAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        apvts_, params::ids::specSpeed, speedSlider_);
    smoothAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specSmooth, smoothBox_);
    tiltAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specTiltDb, tiltBox_);
    topAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specTop, topBox_);
    bottomAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specBottom, bottomBox_);
    overlapAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specOverlap, overlapBox_);
    windowAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specWindow, windowBox_);
    lookaheadAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment>(
        apvts_, params::ids::lookaheadEnabled, lookaheadButton_);
}

void SpectrumSettingsOverlay::resetAnalyzerSettings() {
    // Analyzer display/analysis settings only — no DSP, mix, plugin state,
    // and deliberately NOT lookahead (a latency/processing setting whose
    // toggle must never flip as a side effect of an analyzer reset).
    static const juce::String ids[] = {
        params::ids::specFftSize, params::ids::specSpeed, params::ids::specSmooth,
        params::ids::specTiltDb, params::ids::specTop, params::ids::specBottom,
        params::ids::specOverlap, params::ids::specWindow,
    };
    for (const auto& id : ids)
        if (auto* p = apvts_.getParameter(id))
            p->setValueNotifyingHost(p->getDefaultValue());
}

void SpectrumSettingsOverlay::showPanel() {
    setVisible(true);
    toFront(true);
    grabKeyboardFocus();
}

void SpectrumSettingsOverlay::hidePanel() {
    setVisible(false);
}

void SpectrumSettingsOverlay::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colours::black.withAlpha(0.55f));
    g.fillRect(bounds);
    g.setColour(Theme::surface1());
    g.fillRoundedRectangle(cardBounds_.toFloat(), 10.0f);
    g.setColour(Theme::hairline());
    g.drawRoundedRectangle(cardBounds_.toFloat().reduced(0.5f), 10.0f, 1.0f);
}

void SpectrumSettingsOverlay::resized() {
    const int cardW = 400;
    const int rowH = 26;
    const int gap = 8;
    const int pad = 18;
    const int titleH = 30;
    const int rows = 11; // fft, speed, smooth, tilt, range section, top,
                         // bottom, overlap, window, lookahead, reset
    const int cardH = pad * 2 + titleH + 4 + rows * (rowH + gap) - gap;
    cardBounds_ = juce::Rectangle<int>(0, 0, cardW, cardH);
    cardBounds_.setCentre(getLocalBounds().getCentre());

    const int labelW = 120;
    const int ctlX = cardBounds_.getX() + pad + labelW;
    const int ctlW = cardW - pad * 2 - labelW;
    int y = cardBounds_.getY() + pad;
    titleLabel_.setBounds(cardBounds_.getX() + pad, y, cardW - pad * 2 - 30, titleH);
    closeButton_.setBounds(cardBounds_.getRight() - pad - 26, y + 2, 26, 26);
    y += titleH + 4;

    auto placeRow = [&](juce::Label& l, juce::Component& c) {
        l.setBounds(cardBounds_.getX() + pad, y, labelW, rowH);
        c.setBounds(ctlX, y, ctlW, rowH);
        y += rowH + gap;
    };
    placeRow(fftLabel_, fftBox_);
    placeRow(speedLabel_, speedSlider_);
    placeRow(smoothLabel_, smoothBox_);
    placeRow(tiltLabel_, tiltBox_);
    rangeLabel_.setBounds(cardBounds_.getX() + pad, y, cardW - pad * 2, rowH);
    y += rowH + gap;
    placeRow(topLabel_, topBox_);
    placeRow(bottomLabel_, bottomBox_);
    placeRow(overlapLabel_, overlapBox_);
    placeRow(windowLabel_, windowBox_);
    placeRow(lookaheadLabel_, lookaheadButton_);
    resetButton_.setBounds(ctlX, y, ctlW, rowH);
}

void SpectrumSettingsOverlay::mouseDown(const juce::MouseEvent& e) {
    if (!cardBounds_.contains(e.getPosition()))
        hidePanel(); // click outside the card
}

bool SpectrumSettingsOverlay::keyPressed(const juce::KeyPress& key) {
    if (key.isKeyCode(juce::KeyPress::escapeKey)) {
        hidePanel();
        return true;
    }
    return false;
}

} // namespace accent::gui
