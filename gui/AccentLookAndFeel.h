// AccentLookAndFeel.h — Lit Accent dark theme (B.1-B.7)
#pragma once

#include <unordered_map>
#include <juce_gui_basics/juce_gui_basics.h>

namespace accent::gui {

// Lit Accent tokens — dark plugin UI, single configurable accent hue.
// B.1 Neutral ramp, B.2 Accent ramp derived from hue H.
struct Theme {
    // --- Configurable accent hue (0-360). S/L fixed inside valid window 55-75% / 45-55% per spec.
    static int accentHue() noexcept { return accentHue_; }
    static void setAccentHue(int h) noexcept { accentHue_ = ((h % 360) + 360) % 360; }

    // --- B.1 Neutral ramp (dark theme)
    static juce::Colour surface0()      { return juce::Colour(0xFF0E0F12); } // L 5-8%
    static juce::Colour surface1()      { return juce::Colour(0xFF17191F); } // surface0 + 4-6%L
    static juce::Colour hairline()      { return juce::Colour(0xFF272B34); } // +10-14%L 1px
    static juce::Colour textMuted()     { return juce::Colour(0xFF9BA1AD); } // 60-65%L
    static juce::Colour textOnAccent()  {
        // >=4.5:1 on accent — pick near-black or near-white based on accent luminance
        auto accent = accentBase();
        return accent.getPerceivedBrightness() > 0.55f ? juce::Colour(0xFF0C0D10) : juce::Colour(0xFFF5F5F5);
    }

    // --- B.2 Accent ramp (param hue H, S 62%, L 52% — inside 55-75%/45-55% window, default H=38 gold)
    static juce::Colour accentBase()    {
        float h = (float)accentHue_ / 360.0f;
        // S 0.62, L 0.52 gives warm gold #C8A24B at H=38; green example H=140 => #31A85B approx
        return juce::Colour::fromHSL(h, 0.62f, 0.52f, 1.0f);
    }
    static juce::Colour accent()        { return accentBase(); }
    static juce::Colour accentHover()   { return accentBase().withMultipliedLightness(1.08f); } // +4-6%L
    static juce::Colour accentPressed() { return accentBase().withMultipliedLightness(0.92f); } // -4-6%L
    static juce::Colour accentEdge()    { return accentBase().withMultipliedLightness(0.82f); } // -12-18%L
    static juce::Colour accentGlow()    { return accentBase().withAlpha(0.14f); } // 10-18% alpha
    static juce::Colour accentHi()      { return accentBase().withMultipliedLightness(1.10f).withAlpha(0.30f); }

    // --- Legacy aliases used by older components (mapped to new tokens)
    static juce::Colour backgroundTop()    { return surface0(); }
    static juce::Colour backgroundBottom() { return juce::Colour(0xFF0A0B0E); }
    static juce::Colour canvas()           { return juce::Colour(0xFF0E0F12); }
    static juce::Colour grid()             { return juce::Colour(0xFF1E222B); }
    static juce::Colour panel()            { return surface1(); }
    static juce::Colour panelHover()       { return juce::Colour(0xFF1D1F27); }
    static juce::Colour text()             { return juce::Colour(0xFFE6E6E6); }
    static juce::Colour textDim()          { return textMuted(); }
    static juce::Colour accentSoft()       { return accentBase().withAlpha(0.35f); }
    static juce::Colour spectrumLine()     { return juce::Colour(0xFFCFCFCF); }
    static juce::Colour spectrumFill()     { return juce::Colour(0xFF9A9A9A); }
    static juce::Colour meterUp()          { return accentBase(); }
    static juce::Colour meterDown()        { return juce::Colour(0xFF7FB0D6); }

    // --- Step 3E: mouse-wheel editing — the single shared step for the four
    // parameter-bound controls (Attack/Sustain/Mix/Output), as a fraction of
    // each parameter's own range (per-parameter custom steps stay out).
    // Wheel-up increases, Shift+wheel is fine (x0.1, JUCE convention).
    static constexpr float kWheelStepSpan = 1.0f / 60.0f;

    // --- B.3 Geometry — actual numbers per latest spec (20% bigger, 30% closer)
    static constexpr float kButtonH = 36.0f; // 20% bigger
    static constexpr float kRadius  = 10.8f;
    static constexpr float kPadX    = 23.4f;
    static constexpr float kGap     = 3.0f;  // 30% less — was 4, now 3 (70% of now, actual 3)
    static constexpr float kLabelSize = 26.0f; // was 15.8 -> 26.0 hard-coded
    static constexpr float kPowerVisual = 36.0f; // Power same as Mix/Output knobs (36px)

private:
    static inline int accentHue_ = 38; // warm gold default; example green would be 140
};

class AccentLookAndFeel final : public juce::LookAndFeel_V4, private juce::Timer {
public:
    AccentLookAndFeel();
    ~AccentLookAndFeel() override;
    juce::Font getTextButtonFont(juce::TextButton&, int) override;
    juce::Font getPopupMenuFont() override;

    void drawButtonBackground(juce::Graphics& g, juce::Button& button,
                              const juce::Colour& backgroundColour,
                              bool shouldDrawButtonAsHighlighted,
                              bool shouldDrawButtonAsDown) override;
    void drawButtonText(juce::Graphics& g, juce::TextButton& button,
                        bool shouldDrawButtonAsHighlighted,
                        bool shouldDrawButtonAsDown) override;
    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                          bool shouldDrawButtonAsHighlighted,
                          bool shouldDrawButtonAsDown) override;
    void drawCornerResizer(juce::Graphics& g, int w, int h, bool isMouseOver, bool isMouseDragging) override;
    void drawResizableFrame(juce::Graphics& g, int w, int h, const juce::BorderSize<int>& border) override;

private:
    void timerCallback() override;
    float getAnimatedT(juce::Button* b, float target) const;
    juce::Colour getLitFill(juce::Button& b, bool isOn, bool isOver, bool isDown, float t) const;
    juce::Colour getLitBorder(juce::Button& b, bool isOn, float t) const;
    juce::Colour getLitText(juce::Button& b, bool isOn, bool isOver, float t) const;

    mutable std::unordered_map<juce::Button*, float> animT_;
    mutable std::unordered_map<juce::Button*, float> targetT_;
};

} // namespace accent::gui
