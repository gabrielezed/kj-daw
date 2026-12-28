#pragma once

#include "../core/FloatingWindow.hpp"
#include <juce_gui_basics/juce_gui_basics.h>
#include <array>

namespace kj::ui {

inline juce::Colour rgb(unsigned hex) { return juce::Colour(0xff000000u | hex); }

struct Palette {
    juce::Colour backdrop, panel, well, alternate, line, grid, ink, muted, accent, focus, danger, meter;
};

inline Palette palette(bool dark) {
    if (dark) return {rgb(0x101215), rgb(0x202428), rgb(0x14171a), rgb(0x181c20),
        rgb(0x41494e), rgb(0x2a3035), rgb(0xeff4f5), rgb(0xa6b2b8), rgb(0x50e1c4),
        rgb(0xffc362), rgb(0xff746d), rgb(0x50d790)};
    return {rgb(0xd1d7da), rgb(0xe6ebed), rgb(0xfafcfc), rgb(0xf1f4f5),
        rgb(0xb1bfc5), rgb(0xd5dfe2), rgb(0x18272d), rgb(0x435962), rgb(0x006f64),
        rgb(0x905000), rgb(0xa52a37), rgb(0x008556)};
}

inline juce::Colour track_colour(std::uint64_t id) {
    constexpr std::array<unsigned, 6> shades{0x438ede, 0x1eb69e, 0xab80df, 0xe59a50, 0xe16985, 0x6d92e1};
    return rgb(shades[static_cast<std::size_t>((id == 0 ? 0 : id - 1) % shades.size())]);
}

inline juce::Font font(float size, bool bold = false) {
    return juce::Font(juce::FontOptions("Segoe UI", size + 1.0f, bold ? juce::Font::bold : juce::Font::plain));
}

inline void text(juce::Graphics& g, const juce::String& value, juce::Rectangle<int> r,
                 juce::Colour colour, float size = 13, bool bold = false,
                 juce::Justification align = juce::Justification::centredLeft) {
    g.setColour(colour);
    g.setFont(font(size, bold));
    g.drawFittedText(value, r, align, 1, 0.9f);
}

class Theme final : public SecondaryAlerts<> {
public:
    Theme() { apply(false); }
    void apply(bool dark) {
        colors = palette(dark);
        setColour(juce::ListBox::backgroundColourId, colors.panel);
        setColour(juce::TextButton::buttonColourId, colors.grid);
        setColour(juce::TextButton::buttonOnColourId, colors.accent);
        setColour(juce::TextButton::textColourOffId, colors.ink);
        setColour(juce::TextButton::textColourOnId, colors.well);
        setColour(juce::ToggleButton::tickColourId, colors.accent);
        setColour(juce::ToggleButton::tickDisabledColourId, colors.muted);
        setColour(juce::ComboBox::backgroundColourId, colors.well);
        setColour(juce::ComboBox::outlineColourId, colors.line);
        setColour(juce::ComboBox::textColourId, colors.ink);
        setColour(juce::ComboBox::arrowColourId, colors.muted);
        setColour(juce::TextEditor::backgroundColourId, colors.well);
        setColour(juce::TextEditor::textColourId, colors.ink);
        setColour(juce::TextEditor::outlineColourId, colors.line);
        setColour(juce::TextEditor::focusedOutlineColourId, colors.focus);
        setColour(juce::TextEditor::highlightColourId, colors.accent.withAlpha(0.35f));
        setColour(juce::Label::textColourId, colors.ink);
        setColour(juce::Slider::trackColourId, colors.accent);
        setColour(juce::Slider::thumbColourId, colors.accent);
        setColour(juce::Slider::backgroundColourId, colors.grid);
        setColour(juce::Slider::textBoxTextColourId, colors.ink);
        setColour(juce::Slider::textBoxBackgroundColourId, colors.well);
        setColour(juce::Slider::textBoxOutlineColourId, colors.line);
        setColour(juce::ScrollBar::thumbColourId, colors.muted.withAlpha(0.65f));
        setColour(juce::PopupMenu::backgroundColourId, colors.panel);
        setColour(juce::PopupMenu::textColourId, colors.ink);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, colors.accent);
        setColour(juce::PopupMenu::highlightedTextColourId, colors.well);
        setColour(juce::ResizableWindow::backgroundColourId, colors.backdrop);
    }
    void drawButtonBackground(juce::Graphics& g, juce::Button& button, const juce::Colour& base,
                              bool hover, bool down) override {
        const auto bounds = button.getLocalBounds().toFloat().reduced(0.5f);
        if (button.getComponentID().startsWith("transport-")) {
            const auto face = bounds.withSizeKeepingCentre(35.0f, 35.0f);
            g.setColour(colors.backdrop);
            g.fillEllipse(face.expanded(1.0f));
            const auto surface = button.getToggleState() ? button.getButtonText() == "Record" ? colors.danger : colors.accent : colors.panel.interpolatedWith(colors.ink, hover ? 0.21f : 0.1f);
            g.setGradientFill(juce::ColourGradient(surface.brighter(down ? 0.0f : 0.14f), 0, face.getY(),
                surface.darker(0.18f), 0, face.getBottom(), false));
            g.fillEllipse(face);
            g.setColour(button.hasKeyboardFocus(false) ? colors.focus : colors.line);
            g.drawEllipse(face, 1.3f);
            return;
        }
        const auto tone = button.getToggleState() && (button.getButtonText() == "Mute" || button.getButtonText() == "M") ? colors.danger :
                          button.getToggleState() && (button.getButtonText() == "Solo" || button.getButtonText() == "S" || button.getButtonText() == "Bypass")
                              ? colors.focus : base;
        g.setColour(tone.interpolatedWith(colors.ink, down ? 0.22f : hover ? 0.13f : 0.0f)
                        .withMultipliedAlpha(button.isEnabled() ? 1.0f : 0.42f));
        g.fillRoundedRectangle(bounds, 4.0f);
        g.setColour(button.hasKeyboardFocus(false) ? colors.focus : colors.line);
        if (button.hasKeyboardFocus(false) || hover || down)
            g.drawRoundedRectangle(bounds, 4.0f, button.hasKeyboardFocus(false) ? 2.0f : 1.0f);
    }
    void drawButtonText(juce::Graphics& g, juce::TextButton& button, bool hover, bool down) override {
        if (!button.getComponentID().startsWith("transport-")) {
            LookAndFeel_V4::drawButtonText(g, button, hover, down);
            return;
        }
        const auto centre = button.getLocalBounds().getCentre().toFloat();
        const auto x = centre.x, y = centre.y + (down ? 1.0f : 0.0f);
        const auto action = button.getButtonText();
        g.setColour(button.getToggleState() ? colors.well : action == "Play" ? colors.meter : colors.ink);
        if (action == "Play") {
            juce::Path triangle;
            triangle.addTriangle(x - 5, y - 9, x + 9, y, x - 5, y + 9);
            g.fillPath(triangle);
        } else if (action == "Pause") {
            for (float dx : {-6.0f, 2.0f}) g.fillRoundedRectangle(x + dx, y - 8, 4, 16, 1);
        } else if (action == "Start" || action == "End") {
            // Skip to the project start or end: a bar beside a double triangle.
            const auto dir = action == "Start" ? -1.0f : 1.0f;
            juce::Path arrows;
            for (float offset : {0.0f, 6.0f}) {
                const auto tip = x + dir * (offset + 1.0f);
                arrows.addTriangle(tip, y, tip - dir * 7.0f, y - 7, tip - dir * 7.0f, y + 7);
            }
            g.fillPath(arrows);
            g.fillRect(dir < 0 ? x - 8.5f : x + 7.5f, y - 7, 2.0f, 14.0f);
        } else if (action == "Record") {
            g.setColour(button.getToggleState() ? colors.well : colors.danger);
            g.fillEllipse(juce::Rectangle<float>(15, 15).withCentre({x, y}));
        } else if (action == "Click") {
            // A metronome: the case and the pendulum.
            juce::Path shape;
            shape.addTriangle(x - 7, y + 8, x + 7, y + 8, x, y - 9);
            g.strokePath(shape, juce::PathStrokeType(1.6f));
            g.drawLine(x, y + 4, x + 6, y - 6, 1.6f);
        } else if (action == "Cancel") {
            g.drawLine(x - 6, y - 6, x + 6, y + 6, 2);
            g.drawLine(x - 6, y + 6, x + 6, y - 6, 2);
        } else g.fillRoundedRectangle(x - 7, y - 7, 14, 14, 1.5f);
    }
    // A console knob: a raised face, an arc from the neutral position to the value and a pointer.
    void drawRotarySlider(juce::Graphics& g, int x, int y, int w, int h, float position, float start, float end,
                          juce::Slider& slider) override {
        const auto bounds = juce::Rectangle<int>(x, y, w, h).toFloat().reduced(2.0f);
        const auto radius = std::min(bounds.getWidth(), bounds.getHeight()) / 2.0f;
        const auto centre = bounds.getCentre();
        const auto angle = start + position * (end - start);
        const auto range = slider.getRange();
        const auto neutral = range.getStart() < 0 && range.getEnd() > 0
            ? start + static_cast<float>((0 - range.getStart()) / range.getLength()) * (end - start) : start;
        juce::Path track, value;
        track.addCentredArc(centre.x, centre.y, radius - 1.5f, radius - 1.5f, 0, start, end, true);
        g.setColour(colors.grid);
        g.strokePath(track, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        if (std::abs(angle - neutral) > 0.01f) {
            value.addCentredArc(centre.x, centre.y, radius - 1.5f, radius - 1.5f, 0, std::min(neutral, angle), std::max(neutral, angle), true);
            g.setColour(colors.accent);
            g.strokePath(value, juce::PathStrokeType(3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
        // The range that modulation reaches, on an arc of its own outside the value.
        if (const auto& low = slider.getProperties()[modulation_low], &high = slider.getProperties()[modulation_high]; !low.isVoid() && !high.isVoid()) {
            juce::Path reach;
            reach.addCentredArc(centre.x, centre.y, radius + 1.5f, radius + 1.5f, 0, start + static_cast<float>(low) * (end - start),
                                start + static_cast<float>(high) * (end - start), true);
            g.setColour(colors.focus);
            g.strokePath(reach, juce::PathStrokeType(1.6f));
        }
        const auto face = juce::Rectangle<float>(radius * 1.3f, radius * 1.3f).withCentre(centre);
        g.setGradientFill(juce::ColourGradient(colors.panel.interpolatedWith(colors.ink, 0.22f), 0, face.getY(),
                                               colors.panel.interpolatedWith(colors.ink, 0.06f), 0, face.getBottom(), false));
        g.fillEllipse(face);
        g.setColour(slider.hasKeyboardFocus(false) ? colors.focus : colors.line);
        g.drawEllipse(face, 1.0f);
        const auto tip = centre.getPointOnCircumference(radius * 0.6f, angle);
        g.setColour(colors.ink);
        g.drawLine({centre.getPointOnCircumference(radius * 0.15f, angle), tip}, 2.0f);
    }
    juce::Font getTextButtonFont(juce::TextButton&, int) override { return font(13, true); }
    juce::Font getComboBoxFont(juce::ComboBox&) override { return font(13); }
    juce::Font getPopupMenuFont() override { return font(14); }
    juce::Slider::SliderLayout getSliderLayout(juce::Slider& slider) override {
        auto layout = LookAndFeel_V4::getSliderLayout(slider);
        if (slider.getSliderStyle() == juce::Slider::LinearVertical && slider.getTitle().endsWith(" gain"))
            layout.sliderBounds = layout.sliderBounds.withWidth(38);
        return layout;
    }
    void drawLinearSlider(juce::Graphics& g, int x, int y, int w, int h, float pos, float low, float high,
                          juce::Slider::SliderStyle style, juce::Slider& slider) override {
        if (style == juce::Slider::LinearVertical && slider.getComponentID() == compact_fader) {
            const auto well = juce::Rectangle<int>(x + w / 2 - 3, y, 6, h).toFloat();
            g.setColour(colors.backdrop);
            g.fillRoundedRectangle(well, 2.0f);
            g.setColour(colors.accent.withAlpha(0.45f));
            g.fillRoundedRectangle(well.withTop(pos), 2.0f);
            for (int tick = 0; tick <= 4; ++tick) {
                g.setColour(colors.line);
                const auto line = static_cast<float>(y) + static_cast<float>(tick * (h - 1)) / 4.0f;
                g.drawHorizontalLine(juce::roundToInt(line), well.getX() - 6, well.getX() - 2);
                g.drawHorizontalLine(juce::roundToInt(line), well.getRight() + 2, well.getRight() + 6);
            }
            const auto cap = juce::Rectangle<float>(20, 11).withCentre({well.getCentreX(), pos});
            g.setGradientFill(juce::ColourGradient(colors.panel.interpolatedWith(colors.ink, 0.42f), 0, cap.getY(),
                                                   colors.panel.interpolatedWith(colors.ink, 0.18f), 0, cap.getBottom(), false));
            g.fillRoundedRectangle(cap, 2.0f);
            g.setColour(slider.hasKeyboardFocus(false) ? colors.focus : colors.line);
            g.drawRoundedRectangle(cap, 2.0f, 1.0f);
            g.setColour(colors.accent);
            g.fillRect(cap.withSizeKeepingCentre(16, 1.5f));
            return;
        }
        if (style != juce::Slider::LinearVertical || !slider.getTitle().endsWith(" gain")) {
            LookAndFeel_V4::drawLinearSlider(g, x, y, w, h, pos, low, high, style, slider);
            return;
        }
        const int centre = x + w / 2;
        g.setColour(colors.backdrop);
        g.fillRect(centre - 3, y, 6, h);
        for (int db = -60; db <= 12; db += 3) {
            const int tick = y + juce::roundToInt((1.0 - slider.valueToProportionOfLength(db)) * h);
            g.setColour(db == 0 ? colors.accent : colors.line);
            g.fillRect(centre - 16, tick, db % 12 == 0 ? 11 : 6, 1);
            g.fillRect(centre + 6, tick, db % 12 == 0 ? 11 : 6, 1);
        }
        const int thumb = juce::roundToInt(pos);
        g.setColour(slider.hasKeyboardFocus(true) ? colors.focus : colors.ink);
        g.setGradientFill(juce::ColourGradient(colors.ink.darker(0.28f), 0, static_cast<float>(thumb - 11),
            colors.ink.brighter(0.15f), 0, static_cast<float>(thumb + 11), false));
        g.fillRoundedRectangle(static_cast<float>(centre - 14), static_cast<float>(thumb - 10), 28, 20, 3);
        g.setColour(colors.panel);
        g.fillRect(centre - 14, thumb - 1, 28, 2);
    }
    void drawCallOutBoxBackground(juce::CallOutBox&, juce::Graphics& g, const juce::Path& outline,
                                  juce::Image&) override {
        g.setColour(colors.panel);
        g.fillPath(outline);
        g.setColour(colors.muted);
        g.strokePath(outline, juce::PathStrokeType(1.0f));
    }
    // Slider properties, positions from 0 to 1 along the knob, and the component ID of a small fader.
    static constexpr const char *modulation_low = "modulationLow", *modulation_high = "modulationHigh", *compact_fader = "compact-fader";
    Palette colors;
};

} // namespace kj::ui
