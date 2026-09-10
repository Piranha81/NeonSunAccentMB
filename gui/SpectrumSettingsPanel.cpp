// SpectrumSettingsPanel.cpp — modal card with APVTS-attached analyzer controls.
//
// All controls bind directly to the non-automatable spec_* parameters, so
// values persist through the existing DAW state save/restore with no extra
// plumbing. No DSP, audio, or analyzer-engine code is touched here.
#include "SpectrumSettingsPanel.h"
#include "AccentLookAndFeel.h"
#include "../plugin/AudioParameters.h"

namespace accent::gui {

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
    closeButton_.setWantsKeyboardFocus(false);
    closeButton_.onClick = [this] { hidePanel(); };
    addAndMakeVisible(closeButton_);

    auto setupLabel = [](juce::Label& l) {
        l.setJustificationType(juce::Justification::centredLeft);
        l.setColour(juce::Label::textColourId, Theme::textDim());
        l.setFont(juce::Font(juce::FontOptions(13.0f).withName("Inter")));
    };
    setupLabel(lfLabel_);
    setupLabel(hfLabel_);
    setupLabel(overlapLabel_);
    setupLabel(windowLabel_);
    setupLabel(attackLabel_);
    setupLabel(releaseLabel_);
    setupLabel(tiltLabel_);
    setupLabel(rangeLabel_);
    setupLabel(modeLabel_);
    setupLabel(fallLabel_);
    for (auto* l : { &lfLabel_, &hfLabel_, &overlapLabel_, &windowLabel_, &attackLabel_,
                     &releaseLabel_, &tiltLabel_, &rangeLabel_, &modeLabel_, &fallLabel_ })
        addAndMakeVisible(l);

    auto setupCombo = [](juce::ComboBox& c) {
        c.setColour(juce::ComboBox::backgroundColourId, Theme::surface0());
        c.setColour(juce::ComboBox::textColourId, Theme::text());
        c.setColour(juce::ComboBox::outlineColourId, Theme::hairline());
        c.setColour(juce::ComboBox::arrowColourId, Theme::textDim());
    };
    for (auto* c : { &lfBox_, &hfBox_, &overlapBox_, &windowBox_,
                     &tiltBox_, &rangeBox_, &modeBox_ }) {
        setupCombo(*c);
        addAndMakeVisible(c);
    }
    lfBox_.addItemList(params::specLfSizeItems(), 1);
    hfBox_.addItemList(params::specHfSizeItems(), 1);
    overlapBox_.addItemList(params::specOverlapItems(), 1);
    windowBox_.addItemList(params::specWindowItems(), 1);
    tiltBox_.addItemList(params::specTiltItems(), 1);
    rangeBox_.addItemList(params::specRangeItems(), 1);
    modeBox_.addItemList(params::specModeItems(), 1);

    auto setupSlider = [](juce::Slider& s, const juce::String& suffix) {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 72, 20);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::thumbColourId, Theme::accent());
        s.setColour(juce::Slider::trackColourId, Theme::hairline());
        s.setColour(juce::Slider::backgroundColourId, Theme::surface0());
        s.setColour(juce::Slider::textBoxTextColourId, Theme::text());
        s.setColour(juce::Slider::textBoxBackgroundColourId, Theme::surface0());
        s.setColour(juce::Slider::textBoxOutlineColourId, Theme::hairline());
    };
    setupSlider(attackSlider_, " ms");
    setupSlider(releaseSlider_, " ms");
    setupSlider(fallSlider_, " dB/s");
    addAndMakeVisible(attackSlider_);
    addAndMakeVisible(releaseSlider_);
    addAndMakeVisible(fallSlider_);

    lfAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specLfSize, lfBox_);
    hfAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specHfSize, hfBox_);
    overlapAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specOverlap, overlapBox_);
    windowAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specWindow, windowBox_);
    tiltAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specTilt, tiltBox_);
    rangeAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specRange, rangeBox_);
    modeAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment>(
        apvts_, params::ids::specMode, modeBox_);
    attackAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        apvts_, params::ids::specAttack, attackSlider_);
    releaseAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        apvts_, params::ids::specRelease, releaseSlider_);
    fallAtt_ = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment>(
        apvts_, params::ids::specPeakFall, fallSlider_);

    apvts_.addParameterListener(params::ids::specMode, this);
    updatePeakFallEnabled();
}

SpectrumSettingsOverlay::~SpectrumSettingsOverlay() {
    apvts_.removeParameterListener(params::ids::specMode, this);
}

void SpectrumSettingsOverlay::showPanel() {
    updatePeakFallEnabled();
    setVisible(true);
    toFront(true);
    grabKeyboardFocus();
}

void SpectrumSettingsOverlay::hidePanel() {
    setVisible(false);
}

void SpectrumSettingsOverlay::parameterChanged(const juce::String& id, float) {
    if (id == params::ids::specMode)
        juce::MessageManager::callAsync([this] { updatePeakFallEnabled(); });
}

void SpectrumSettingsOverlay::updatePeakFallEnabled() {
    int current = 0;
    if (auto* p = dynamic_cast<juce::AudioParameterChoice*>(
            apvts_.getParameter(params::ids::specMode)))
        current = p->getIndex();
    fallSlider_.setEnabled(current == 2); // RT Max only
    fallLabel_.setAlpha(current == 2 ? 1.0f : 0.4f);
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
    const int rows = 10;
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
    placeRow(lfLabel_, lfBox_);
    placeRow(hfLabel_, hfBox_);
    placeRow(overlapLabel_, overlapBox_);
    placeRow(windowLabel_, windowBox_);
    placeRow(attackLabel_, attackSlider_);
    placeRow(releaseLabel_, releaseSlider_);
    placeRow(tiltLabel_, tiltBox_);
    placeRow(rangeLabel_, rangeBox_);
    placeRow(modeLabel_, modeBox_);
    placeRow(fallLabel_, fallSlider_);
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
