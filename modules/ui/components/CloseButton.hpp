#pragma once

#include "../theme/Theme.hpp"

namespace kj::ui {

// The X at the top right of every panel that KJ draws (#240).
class CloseButton final : public juce::Button {
public:
    static constexpr int size = 24;
    explicit CloseButton(Theme& appearance) : Button("Close"), theme(appearance) {
        setTitle("Close panel");
        setTooltip("Close  (Esc)");
        setWantsKeyboardFocus(true);
    }
    void paintButton(juce::Graphics& g, bool hover, bool down) override {
        const auto area = getLocalBounds().toFloat().reduced(1.0f);
        const auto& colors = theme.colors;
        g.setColour(hover ? colors.danger.withAlpha(down ? 0.55f : 0.35f) : colors.panel.interpolatedWith(colors.ink, 0.08f));
        g.fillRoundedRectangle(area, 4.0f);
        g.setColour(hasKeyboardFocus(false) ? colors.focus : hover ? colors.danger : colors.line);
        g.drawRoundedRectangle(area, 4.0f, hasKeyboardFocus(false) ? 2.0f : 1.0f);
        const auto cross = area.withSizeKeepingCentre(9.0f, 9.0f);
        g.setColour(colors.ink);
        g.drawLine({cross.getTopLeft(), cross.getBottomRight()}, 1.8f);
        g.drawLine({cross.getTopRight(), cross.getBottomLeft()}, 1.8f);
    }

private:
    Theme& theme;
};

} // namespace kj::ui
