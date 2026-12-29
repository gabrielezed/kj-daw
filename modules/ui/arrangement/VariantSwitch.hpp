#pragma once

#include "../theme/Theme.hpp"

namespace kj::ui {

// The control that chooses between versions of one thing: an arrow on each side of the current one (VARIANT-002).
// It holds no state, so that a lane can draw many of them.
struct VariantSwitch {
    enum class Part { none, previous, name, next };
    static constexpr int width = 66, height = 14, arrow = 18;

    static Part part_at(juce::Rectangle<int> area, juce::Point<int> at) {
        if (!area.contains(at)) return Part::none;
        return at.x < area.getX() + arrow ? Part::previous : at.x >= area.getRight() - arrow ? Part::next : Part::name;
    }

    static void paint(juce::Graphics& g, const Palette& p, juce::Rectangle<int> area, const juce::String& name, Part hover, float opacity) {
        const auto body = area.toFloat();
        g.setColour(p.well.withAlpha(0.92f * opacity));
        g.fillRoundedRectangle(body, 3.0f);
        const auto lit = [&](Part part) { return (hover == part ? p.accent : p.ink).withAlpha(opacity); };
        const auto chevron = [&](Part part, float x, float direction) {
            const auto y = body.getCentreY();
            juce::Path path;
            path.startNewSubPath(x - 2.0f * direction, y - 3.5f);
            path.lineTo(x + 2.0f * direction, y);
            path.lineTo(x - 2.0f * direction, y + 3.5f);
            g.setColour(lit(part));
            g.strokePath(path, juce::PathStrokeType(1.6f));
        };
        chevron(Part::previous, body.getX() + static_cast<float>(arrow) / 2, -1.0f);
        chevron(Part::next, body.getRight() - static_cast<float>(arrow) / 2, 1.0f);
        text(g, name, area.reduced(arrow, 0), lit(Part::name), 11, true, juce::Justification::centred);
        g.setColour(p.line.withAlpha(opacity));
        g.drawRoundedRectangle(body.reduced(0.5f), 3.0f, 1.0f);
    }

    // With one version there is only this.
    static void paint_plus(juce::Graphics& g, const Palette& p, juce::Rectangle<int> area, bool hover) {
        const auto body = area.toFloat().reduced(0.5f);
        g.setColour(p.well);
        g.fillRoundedRectangle(body, 3.0f);
        g.setColour(hover ? p.accent : p.line);
        g.drawRoundedRectangle(body, 3.0f, 1.0f);
        g.setColour(hover ? p.accent : p.muted);
        g.fillRect(juce::Rectangle<float>(9.0f, 1.6f).withCentre(body.getCentre()));
        g.fillRect(juce::Rectangle<float>(1.6f, 9.0f).withCentre(body.getCentre()));
    }
};

} // namespace kj::ui
