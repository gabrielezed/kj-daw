#pragma once

#include "../theme/Theme.hpp"

namespace kj::ui {

// One position of a hardware-style selector, with its lamp.
struct LampButton final : juce::Button {
    LampButton(Theme& appearance, const juce::String& label, const juce::String& help) : Button(label), theme(appearance) {
        setTooltip(help);
        setWantsKeyboardFocus(true);
    }
    void paintButton(juce::Graphics& g, bool hover, bool) override {
        const auto area = getLocalBounds().toFloat().reduced(0.5f);
        const bool narrow = getWidth() < 40; // One letter beside the lamp.
        const auto lit = getToggleState();
        g.setColour(theme.colors.panel.interpolatedWith(theme.colors.ink, hover && isEnabled() ? 0.18f : 0.08f));
        g.fillRoundedRectangle(area, 3.0f);
        g.setColour(hasKeyboardFocus(false) ? theme.colors.focus : theme.colors.line);
        g.drawRoundedRectangle(area, 3.0f, 1.0f);
        const auto lamp = juce::Rectangle<float>(7.0f, 7.0f).withCentre({area.getX() + (narrow ? 7.0f : 12.0f), area.getCentreY()});
        if (lit) {
            g.setColour(theme.colors.accent.withAlpha(0.3f));
            g.fillEllipse(lamp.expanded(3.0f));
        }
        g.setColour(lit ? theme.colors.accent.brighter(0.3f) : theme.colors.backdrop);
        g.fillEllipse(lamp);
        ui::text(g, getName(), getLocalBounds().withTrimmedLeft(narrow ? 14 : 21), isEnabled() ? theme.colors.ink : theme.colors.muted.withAlpha(0.5f),
             11, true);
    }
    Theme& theme;
};

} // namespace kj::ui
