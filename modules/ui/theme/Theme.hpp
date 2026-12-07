#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>

namespace kj::ui {

inline juce::Colour rgb(unsigned hex) { return juce::Colour(0xff000000u | hex); }

struct Palette {
    juce::Colour backdrop, panel, well, alternate, line, grid, ink, muted, accent, focus, danger;
};

inline Palette palette(bool dark) {
    if (dark) return {rgb(0x171b22), rgb(0x232933), rgb(0x1c212a), rgb(0x202630),
        rgb(0x3c4656), rgb(0x2d3747), rgb(0xe9edf5), rgb(0xa6b3c5), rgb(0x89bfff),
        rgb(0xffc478), rgb(0xff8493)};
    return {rgb(0xe5eaf0), rgb(0xf3f6fa), rgb(0xfcfdff), rgb(0xf1f5f9),
        rgb(0xc9d3e0), rgb(0xe2e8ef), rgb(0x202e41), rgb(0x4c5d73), rgb(0x1b60ad),
        rgb(0x9a5900), rgb(0xa02c45)};
}

inline juce::Colour track_colour(std::uint64_t id) {
    constexpr std::array<unsigned, 6> shades{0x367dad, 0x3b8c76, 0x8b66a8, 0xbb7646, 0xa65572, 0x5279bf};
    return rgb(shades[static_cast<std::size_t>((id == 0 ? 0 : id - 1) % shades.size())]);
}

inline juce::Font font(float size, bool bold = false) {
    return juce::Font(juce::FontOptions(size, bold ? juce::Font::bold : juce::Font::plain));
}

inline void text(juce::Graphics& g, const juce::String& value, juce::Rectangle<int> r,
                 juce::Colour colour, float size = 13, bool bold = false,
                 juce::Justification align = juce::Justification::centredLeft) {
    g.setColour(colour);
    g.setFont(font(size, bold));
    g.drawFittedText(value, r, align, 1, 0.9f);
}

class Theme final : public juce::LookAndFeel_V4 {
public:
    Theme() { apply(false); }
    void apply(bool dark) {
        colors = palette(dark);
        setColour(juce::TextButton::buttonColourId, colors.well);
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
        g.setColour(base.interpolatedWith(colors.ink, down ? 0.16f : hover ? 0.08f : 0.0f));
        g.fillRoundedRectangle(bounds, 3.0f);
        g.setColour(button.hasKeyboardFocus(false) ? colors.focus : colors.line);
        g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
    }
    juce::Font getTextButtonFont(juce::TextButton&, int) override { return font(13, true); }
    void drawCallOutBoxBackground(juce::CallOutBox&, juce::Graphics& g, const juce::Path& outline,
                                  juce::Image&) override {
        g.setColour(colors.panel);
        g.fillPath(outline);
        g.setColour(colors.muted);
        g.strokePath(outline, juce::PathStrokeType(1.0f));
    }
    Palette colors;
};

} // namespace kj::ui
