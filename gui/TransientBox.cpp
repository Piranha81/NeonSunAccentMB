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
    param_ = apvts.getParameter(id);
    enabledParam_ = apvts.getParameter("band_0_enabled");
    setRepaintsOnMouseActivity(true);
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

void TransientBox::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    const bool enabled = isEnabled();
    const float db = getDb();
    const float floor = dbRangeFloor();
    const float ceil  = dbRangeCeil();
    const float norm = (db - floor) / (ceil - floor); // 0..1

    // background panel — must be partially transparent (opacity < 1)
    const float corner = 6.0f;
    juce::Colour bg = hovering_ ? Theme::panelHover() : Theme::panel();
    bg = bg.withAlpha(enabled ? 0.78f : 0.45f);
    g.setColour(bg);
    g.fillRoundedRectangle(bounds, corner);

    // border
    g.setColour(juce::Colour(0xFF3A3A40));
    g.drawRoundedRectangle(bounds.reduced(0.5f), corner, 1.0f);

    // value fill height (center zero)
    const float zeroNorm = (0.0f - floor) / (ceil - floor);
    float zeroY = bounds.getBottom() - zeroNorm * bounds.getHeight();
    float dbY   = bounds.getBottom() - norm * bounds.getHeight();
    juce::Rectangle<float> fill;
    if (dbY < zeroY) {
        fill = { bounds.getX(), dbY, bounds.getWidth(), zeroY - dbY };
        g.setColour(Theme::accent().withAlpha(enabled ? 0.68f : 0.35f));
    } else if (dbY > zeroY) {
        fill = { bounds.getX(), zeroY, bounds.getWidth(), dbY - zeroY };
        g.setColour(Theme::meterDown().withAlpha(enabled ? 0.68f : 0.35f));
    } else {
        fill = {};
    }
    if (fill.getHeight() > 0.5f) {
        g.fillRoundedRectangle(fill, corner);
        // clip top/bottom rounding artifacts — redraw border
        g.setColour(juce::Colour(0xFF3A3A40));
        g.drawRoundedRectangle(bounds.reduced(0.5f), corner, 1.0f);
    }
    // zero line
    g.setColour(juce::Colour(0xFF55555A));
    g.fillRect(juce::Rectangle<float>(bounds.getX(), zeroY - 0.5f, bounds.getWidth(), 1.0f));

    // meter vertical bar on right edge (4px)
    const float meter = getMeter();
    const float meterDb = 20.0f * std::log10(std::max(meter, 1e-6f)); // -inf..+15
    // map -12..+12 to height for visual
    float meterNorm = juce::jlimit(0.0f, 1.0f, (meterDb + 12.0f) / 24.0f);
    float meterH = 0;
    juce::Colour meterCol;
    if (meter > 1.005f) { // boost
        meterH = (meterNorm - 0.5f) * bounds.getHeight() * 0.9f;
        meterCol = Theme::meterUp();
    } else if (meter < 0.995f) { // cut
        meterH = (0.5f - meterNorm) * bounds.getHeight() * 0.9f;
        meterCol = Theme::meterDown();
    }
    if (meterH > 1.0f && enabled) {
        float mx = bounds.getRight() - 6.0f;
        float my = (meter > 1 ? zeroY - meterH : zeroY);
        g.setColour(meterCol.withAlpha(0.68f));
        g.fillRoundedRectangle(juce::Rectangle<float>(mx, my, 3.0f, meterH), 1.5f);
    }

    // label A/S centered — 28.0 -> 45.0 hard-coded (60 pct increase)
    g.setColour(Theme::text().withAlpha(enabled ? 1.0f : 0.5f));
    g.setFont(juce::FontOptions(45.0f, juce::Font::bold));
    g.drawText(getLabel(), bounds, juce::Justification::centred);

    // dB readout at bottom — 10.0 -> 16.0 hard-coded
    g.setFont(juce::FontOptions(16.0f));
    g.setColour(Theme::textDim());
    auto readArea = bounds.removeFromBottom(16).reduced(4, 0);
    juce::String txt = (db > -0.05f && db < 0.05f) ? "0.0 dB" : juce::String(db, 1) + " dB";
    if (!enabled) txt = "--";
    g.drawText(txt, readArea, juce::Justification::centredBottom);
}

void TransientBox::resized() {}
void TransientBox::mouseEnter(const juce::MouseEvent&) {
    hovering_ = true; repaint();
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) {
            tip->showFor(this, kind_ == Kind::Attack ? "Attack" : "Sustain");
        }
    }
}
void TransientBox::mouseExit(const juce::MouseEvent&) {
    hovering_ = false; repaint();
    if (auto* ed = findParentComponentOfClass<AccentEditor>()) {
        if (auto* tip = ed->getHoverTooltip()) tip->hideTip();
    }
}

void TransientBox::mouseDown(const juce::MouseEvent& e) {
    dragging_ = true;
    dragStart_ = e.getPosition();
    dbAtDragStart_ = getDb();
}

void TransientBox::mouseDrag(const juce::MouseEvent& e) {
    if (!dragging_) return;
    int dy = dragStart_.y - e.getPosition().y; // up = increase
    float span = dbRangeCeil() - dbRangeFloor();
    // 250 pixels covers full span
    float delta = (float)dy / 250.0f * span;
    setDb(dbAtDragStart_ + delta);
    repaint();
}
void TransientBox::mouseUp(const juce::MouseEvent&) { dragging_ = false; repaint(); }

void TransientBox::mouseDoubleClick(const juce::MouseEvent&) {
    // Bug fix: double-click resets only this control to 0 dB, no bypass/disable of either
    if (param_) {
        auto& r = param_->getNormalisableRange();
        param_->setValueNotifyingHost(r.convertTo0to1(0.0f));
    }
    repaint();
}

void TransientBox::timerCallback() { repaint(); }

} // namespace accent::gui
