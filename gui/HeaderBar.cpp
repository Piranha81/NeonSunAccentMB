// HeaderBar.cpp — intruding compact panel at top-left, reusing Meier Crossfeed brand style as-is.
#include "HeaderBar.h"
#include "AccentLookAndFeel.h"
#include "BinaryData.h"

namespace accent::gui {

HeaderBar::HeaderBar() {
    setOpaque(false);
    // Load NS logo from BinaryData (embedded via juce_add_binary_data AccentResources)
    logo_ = juce::Drawable::createFromImageData(BinaryData::NS_logo_svg, BinaryData::NS_logo_svgSize);
}

void HeaderBar::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds().toFloat();
    // Title box flush top+left — even wider internal lower-right angle per spec
    const float r = 24.0f; // was 18 — even wider
    g.setColour(Theme::surface1());
    juce::Path p;
    p.addRoundedRectangle(bounds.getX(), bounds.getY(), bounds.getWidth(), bounds.getHeight(),
                          r, r, false, false, false, true);
    g.fillPath(p);
    g.setColour(Theme::hairline());
    g.strokePath(p, juce::PathStrokeType(1.0f));

    // Content insets: padX 0.65*H, padY ~8
    const float pad = 10.0f;
    auto area = getLocalBounds().reduced((int)pad, 6);

    // Exact Meier geometry: logo 31*1.2 = 37.2, gap 4, title 21.6 bold/plain, sub 12.6
    const int logoSize = static_cast<int>(31 * 1.2f); // 37
    const int gap = 4;
    const int textPullUp = 5;
    const float titleFontSize = 21.6f;
    const float subFontSize = 12.6f;

    auto leftArea = area;
    // Row 1 area: logo + NEONSUN + Accent
    juce::Rectangle<int> logoRect;
    if (logo_ != nullptr) {
        logoRect = leftArea.removeFromLeft(logoSize).withSizeKeepingCentre(logoSize, logoSize);
        logo_->drawWithin(g, logoRect.toFloat(), juce::RectanglePlacement::centred, 1.0f);
        leftArea.removeFromLeft(gap);
    }

    // NEON (bold) + SUN (plain) + " Accent"
    // Measure NEON width for precise placement (Meier style)
    auto neonFont = juce::Font(juce::FontOptions(titleFontSize, juce::Font::bold));
    // Use FontOptions with name fallback to system if Inter not available — Meier uses default white bold/plain
    const auto neonW = std::ceil(juce::GlyphArrangement::getStringWidth(neonFont, "NEON"));
    g.setColour(juce::Colours::white);
    {
        auto r = leftArea.removeFromLeft(static_cast<int>(neonW));
        r.setHeight(r.getHeight() - textPullUp * 2);
        g.setFont(neonFont);
        g.drawText("NEON", r, juce::Justification::centredLeft);
    }
    auto sunFont = juce::Font(juce::FontOptions(titleFontSize, juce::Font::plain));
    g.setFont(sunFont);
    {
        // SUN width
        const auto sunW = std::ceil(juce::GlyphArrangement::getStringWidth(sunFont, "SUN"));
        auto r = leftArea.removeFromLeft(static_cast<int>(sunW));
        r.setHeight(r.getHeight() - textPullUp * 2);
        g.drawText("SUN", r, juce::Justification::centredLeft);
        leftArea.removeFromLeft(6);
    }
    // Plugin name "Accent" after NEONSUN, same baseline
    {
        auto r = leftArea;
        r.setHeight(r.getHeight() - textPullUp * 2);
        g.setFont(juce::Font(juce::FontOptions(titleFontSize, juce::Font::bold)));
        g.drawText("Accent", r, juce::Justification::centredLeft);
    }

    // Row 2: "multi-band transient shaper" — inline after logo, same as Meier second row
    auto row2 = getLocalBounds().reduced((int)pad, 6);
    // remove top row height (logoSize + gap) then draw subtitle starting at logoRight+gap
    row2.removeFromTop(logoSize + 2);
    // Step 4N5: keep the pre-4M subtitle row visible in the compact box.
    // At 49 px the removeFromTop above leaves a negative height, and
    // drawText skips empty rects — silently deleting the subtitle (that is
    // the entire 4N5 regression; strings/fonts/colours never changed).
    // Clamping to the pre-4M 3 px restores the identical rect (y + centred
    // glyphs), so placement is pixel-equal to before. No-op at 54 px.
    if (row2.getHeight() < 3)
        row2.setHeight(3);
    row2.setY(row2.getY() - textPullUp);
    g.setFont(juce::Font(juce::FontOptions(subFontSize, juce::Font::plain)));
    g.setColour(juce::Colour(0xFFAAAAAA)); // Meier sub colour, equals textMuted with slight mute
    int textStartX = logoRect.getRight() > 0 ? logoRect.getRight() + gap : row2.getX();
    g.drawText("multi-band transient shaper",
               row2.withLeft(textStartX),
               juce::Justification::centredLeft);
}

} // namespace accent::gui
