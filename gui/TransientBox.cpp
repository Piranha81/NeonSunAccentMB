// TransientBox.cpp
#include "TransientBox.h"
#include "AccentLookAndFeel.h"
#include "AccentEditor.h"
#include "HoverTooltip.h"
#include "../dsp/TransientShaper.h"

namespace accent::gui {

TransientBox::TransientBox(juce::AudioProcessorValueTreeState& apvts,
                           plugin::SharedState& shared,
                           Kind kind)
    : apvts_(apvts), shared_(shared), kind_(kind) {
    const juce::String id = kind == Kind::Attack ? "band_0_attack" : "band_0_sustain";
    paramId_ = id;
    param_ = apvts.getParameter(id);
    enabledParam_ = apvts.getParameter("band_0_enabled");
    setRepaintsOnMouseActivity(true);
    apvts_.addParameterListener(paramId_, this);

    // Editable numeric field — subtle dark style, hover-only, alternative input
    // to the same APVTS parameter. Not a duplicate.
    editField_ = std::make_unique<juce::Label>("edit", "0.0 dB");
    editField_->setEditable(true, true, false);
    editField_->setJustificationType(juce::Justification::centred);
    editField_->setColour(juce::Label::backgroundColourId,
                          juce::Colour(0xFF1A1C22).withAlpha(0.85f));
    editField_->setColour(juce::Label::textColourId, Theme::textDim());
    editField_->setColour(juce::Label::outlineColourId, juce::Colours::transparentBlack);
    editField_->setColour(juce::Label::outlineWhenEditingColourId, juce::Colours::transparentBlack);
    editField_->setFont(juce::Font(juce::FontOptions(16.0f).withName("Inter").withStyle("Medium")));
    editField_->setVisible(false);
    editField_->addListener(this);
    addChildComponent(*editField_);
}

TransientBox::~TransientBox() {
    if (editField_) editField_->removeListener(this);
    apvts_.removeParameterListener(paramId_, this);
}

void TransientBox::syncEditFieldText() {
    if (!editField_) return;
    if (editField_->isBeingEdited()) return; // never overwrite user input
    if (!isEnabled()) {
        editField_->setText("--", juce::dontSendNotification);
        return;
    }
    float db = getDb();
    juce::String txt = (db > -0.05f && db < 0.05f) ? "0.0 dB" : juce::String(db, 1) + " dB";
    editField_->setText(txt, juce::dontSendNotification);
}

void TransientBox::setNeutralBounds(juce::Rectangle<int> r) {
    neutralBounds_ = r;
    hasNeutral_ = true;
    updateGeometry();
}

void TransientBox::parameterChanged(const juce::String& parameterID, float) {
    if (parameterID != paramId_)
        return;
    // Geometry must update immediately on param change, on message thread (no timers/smoothing).
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr
        && !juce::MessageManager::getInstance()->isThisTheMessageThread()) {
        juce::MessageManager::callAsync([this] { updateGeometry(); });
        return;
    }
    updateGeometry();
}

void TransientBox::updateGeometry() {
    if (!hasNeutral_)
        return;
    // Max expansion: 2/3 of center-to-edge, calculated in code, symmetrical for Attack/Sustain.
    int winH = 0;
    if (auto* editor = findParentComponentOfClass<AccentEditor>())
        winH = editor->getHeight();
    if (winH <= 0)
        winH = getParentHeight();
    if (winH <= 0)
        winH = neutralBounds_.getHeight() * 4;
    const int centerY = winH / 2;
    const int maxUp = (centerY * 2) / 3;
    const int maxDown = ((winH - centerY) * 2) / 3;

    const int baseX = neutralBounds_.getX();
    const int baseY = neutralBounds_.getY();
    const int baseW = neutralBounds_.getWidth();
    const int baseH = neutralBounds_.getHeight();

    const float db = getDb();
    int extraUp = 0, extraDown = 0;
    if (db > 0.05f) {
        const float norm = juce::jlimit(0.0f, 1.0f, db / dbRangeCeil());
        extraUp = (int)(norm * (float)maxUp);
    } else if (db < -0.05f) {
        const float norm = juce::jlimit(0.0f, 1.0f, (-db) / (-dbRangeFloor()));
        extraDown = (int)(norm * (float)maxDown);
    }
    // Positive expands only upper (bottom fixed), negative only lower (top fixed).
    // 0 dB restores neutral.
    const int newH = baseH + extraUp + extraDown;
    const int newY = baseY - extraUp;
    juce::Rectangle<int> newBounds(baseX, newY, baseW, newH);
    if (newBounds != getBounds())
        setBounds(newBounds);
}

float TransientBox::dbRangeFloor() const {
    return kind_ == Kind::Attack ? dsp::kAttackDbFloor : dsp::kSustainDbFloor;
}
float TransientBox::dbRangeCeil() const {
    return kind_ == Kind::Attack ? dsp::kAttackDbCeil : dsp::kSustainDbCeil;
}

float TransientBox::getDb() const {
    if (auto* v = apvts_.getRawParameterValue(kind_ == Kind::Attack ? "band_0_attack" : "band_0_sustain"))
        return v->load();
    return 0.0f;
}
void TransientBox::setDb(float db) {
    if (!param_) return;
    auto& r = param_->getNormalisableRange();
    db = juce::jlimit(r.start, r.end, db);
    param_->setValueNotifyingHost(r.convertTo0to1(db));
    // re-enable on drag
    if (enabledParam_) {
        enabledParam_->setValueNotifyingHost(1.0f);
    }
    updateGeometry();
    syncEditFieldText();
}
bool TransientBox::isEnabled() const {
    if (auto* v = apvts_.getRawParameterValue("band_0_enabled"))
        return v->load() >= 0.5f;
    return true;
}
float TransientBox::getMeter() const {
    float lin = kind_ == Kind::Attack ? shared_.attackMeter.load(std::memory_order_acquire)
                                      : shared_.sustainMeter.load(std::memory_order_acquire);
    if (!isEnabled()) return 1.0f;
    return lin;
}
float TransientBox::getProcDb() const {
    // Future-meter read only: actual DSP processing dB, 0 = none.
    // Box geometry uses getDb() (user param); paint does not call this yet.
    float db = kind_ == Kind::Attack ? shared_.attackProcDb.load(std::memory_order_acquire)
                                     : shared_.sustainProcDb.load(std::memory_order_acquire);
    if (!isEnabled()) return 0.0f;
    return db;
}

void TransientBox::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    const bool enabled = isEnabled();
    const float db = getDb();
    const float floor = dbRangeFloor();
    const float ceil  = dbRangeCeil();
    const float norm = (db - floor) / (ceil - floor); // 0..1
    juce::ignoreUnused(norm);
    juce::ignoreUnused(db);

    // background panel — keep base background, borders, existing opacity behavior
    const float corner = 6.0f;
    juce::Colour bg = hovering_ ? Theme::panelHover() : Theme::panel();
    bg = bg.withAlpha(enabled ? 0.78f : 0.45f);
    g.setColour(bg);
    g.fillRoundedRectangle(bounds, corner);

    // border
    g.setColour(juce::Colour(0xFF3A3A40));
    g.drawRoundedRectangle(bounds.reduced(0.5f), corner, 1.0f);

    const float zeroNorm = (0.0f - floor) / (ceil - floor);
    juce::ignoreUnused(zeroNorm);
    // Fixed curve baseline: anchored to neutral center so size/shape/position do not scale with expansion.
    // Uses neutral dimensions only; current bounds height is ignored for curve geometry.
    float curveBaseY;
    float curveW;
    if (hasNeutral_) {
        const int neutralCenterParentY = neutralBounds_.getCentreY();
        const int currentTopParentY = getBounds().getY();
        curveBaseY = (float)(neutralCenterParentY - currentTopParentY);
        curveW = (float)neutralBounds_.getWidth();
    } else {
        curveBaseY = bounds.getHeight() * 0.5f;
        curveW = bounds.getWidth();
    }
    float curveLeft = bounds.getX() + (bounds.getWidth() - curveW) * 0.5f;
    float curveRight = curveLeft + curveW;

    // static Attack envelope — starts at sustain-end height, even higher peak, still inside
    if (kind_ == Kind::Attack) {
        float left = curveLeft;
        float right = curveRight;
        float w = curveW;
        float zeroY = curveBaseY;
        const float envH = 28.0f;
        const float startY = zeroY + envH * 0.84f; // same height where sustain curve ends
        float peakX = left + w * 0.36f;
        float peakY = juce::jmax(bounds.getY() + 4.0f, zeroY - 34.2f);
        juce::Path env;
        env.startNewSubPath(left, startY);
        env.cubicTo(left + w * 0.26f, startY,
                    peakX - 16.0f, peakY + 1.2f,
                    peakX, peakY);
        env.cubicTo(peakX + 16.0f, peakY + 1.2f,
                    right - w * 0.34f, zeroY - 1.4f,
                    right, zeroY - 0.8f);
        g.setColour(juce::Colour(0xFF35363B));
        g.strokePath(env, juce::PathStrokeType(4.9f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    } else {
        // static Sustain envelope — straight until midpoint, more abrupt 30deg steeper
        {
            float left = curveLeft;
            float right = curveRight;
            float w = curveW;
            float zeroY = curveBaseY;
            const float envH = 28.0f;
            juce::Path env;
            env.startNewSubPath(left, zeroY);
            env.lineTo(left + w * 0.60f, zeroY);
            env.cubicTo(left + w * 0.64f, zeroY + envH * 0.02f,
                        right - w * 0.12f, zeroY + envH * 0.60f,
                        right, zeroY + envH * 0.84f);
            g.setColour(juce::Colour(0xFF35363B));
            g.strokePath(env, juce::PathStrokeType(4.9f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }
    // (Lower static dB readout removed — value is shown in the hover-only
    // editable editField_ at 16pt, Theme::textDim(), matching this style.)
}

void TransientBox::resized() {
    // Editable field: lower portion, below vertical center, hover-only.
    if (editField_) {
        const int fieldW = juce::jlimit(72, 108, getWidth() - 12);
        const int fieldH = 16;
        const int fieldX = (getWidth() - fieldW) / 2;
        // Place below neutral center if known, otherwise below box center.
        int centerYLocal = getHeight() / 2;
        if (hasNeutral_) {
            // Neutral center is in parent coords; convert to current local
            const int neutralCenterParentY = neutralBounds_.getCentreY();
            const int currentTopParentY = getBounds().getY();
            centerYLocal = neutralCenterParentY - currentTopParentY;
        }
        int fieldY = centerYLocal + 8;
        // Keep inside the current box bounds
        fieldY = juce::jlimit(0, getHeight() - fieldH, fieldY);
        editField_->setBounds(fieldX, fieldY, fieldW, fieldH);
    }
}
void TransientBox::mouseEnter(const juce::MouseEvent&) {
    hovering_ = true; repaint();
    if (editField_) {
        syncEditFieldText();
        editField_->setVisible(true);
    }
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) {
            tip->showFor(this, kind_ == Kind::Attack ? "Attack" : "Sustain");
        }
    }
}
void TransientBox::mouseExit(const juce::MouseEvent&) {
    hovering_ = false; repaint();
    if (editField_ && !editField_->isBeingEdited()) {
        editField_->setVisible(false);
    }
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) tip->hideTip();
    }
}

void TransientBox::mouseDown(const juce::MouseEvent& e) {
    dragging_ = true;
    // Capture in stable screen space so updateGeometry() resizing the box
    // does not shift the drag origin mid-drag.
    dragStartScreen_ = e.getScreenPosition();
    dbAtDragStart_ = getDb();
}

void TransientBox::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging_) return;
    // Always derive from original drag-start, never accumulate and never
    // depend on local TransientBox coordinates (which shift during resize).
    int dy = dragStartScreen_.y - e.getScreenPosition().y; // up = increase
    float span = dbRangeCeil() - dbRangeFloor();
    // 250 pixels covers full span
    float delta = (float)dy / 250.0f * span;
    setDb(dbAtDragStart_ + delta);
}
void TransientBox::mouseUp(const juce::MouseEvent&) { dragging_ = false; repaint(); }

void TransientBox::mouseDoubleClick(const juce::MouseEvent&) {
    // Bug fix: double-click resets only this control to 0 dB, no bypass/disable of either
    if (param_) {
        auto& r = param_->getNormalisableRange();
        param_->setValueNotifyingHost(r.convertTo0to1(0.0f));
    }
    updateGeometry();
    syncEditFieldText();
    repaint();
}

void TransientBox::labelTextChanged(juce::Label* labelThatHasChanged) {
    if (labelThatHasChanged != editField_.get() || !editField_) return;
    // Commit on Enter: Label commits the editor via setText (sendNotification),
    // while syncEditFieldText() uses dontSendNotification so no feedback loop.
    if (editField_->isBeingEdited()) return;

    if (!hovering_) editField_->setVisible(false);

    juce::String txt = labelThatHasChanged->getText().trim();
    txt = txt.replace("db", "").replace("DB", "").replace("dB", "").trim();
    if (txt.isEmpty()) {
        syncEditFieldText();
        return;
    }
    double parsed = txt.getDoubleValue();
    // Reject non-numeric input (getDoubleValue returns 0 for garbage without '0')
    if (juce::approximatelyEqual(parsed, 0.0) && !txt.containsChar('0')) {
        syncEditFieldText();
        return;
    }
    float db = juce::jlimit(dbRangeFloor(), dbRangeCeil(), (float)parsed);
    setDb(db); // single source of truth: jlimit + APVTS + updateGeometry + syncEditFieldText
}

void TransientBox::editorShown(juce::Label* label, juce::TextEditor& editor) {
    if (label != editField_.get()) return;
    // Keep the popup editor borderless and dark to match the box.
    editor.setColour(juce::TextEditor::backgroundColourId,
                     juce::Colour(0xFF1A1C22).withAlpha(0.95f));
    editor.setColour(juce::TextEditor::textColourId, Theme::textDim());
    editor.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    editor.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    editor.setColour(juce::TextEditor::highlightColourId, Theme::textDim().withAlpha(0.25f));
    editor.setJustification(juce::Justification::centred);
    editor.selectAll();
}

void TransientBox::timerCallback() { repaint(); }

} // namespace accent::gui
