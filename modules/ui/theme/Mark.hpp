#pragma once

#include "Theme.hpp"

namespace kj::ui {

// The KJ letters without the tile. apps/desktop/assets/kj-icon.svg holds the same outlines for the executable icon.
inline void draw_mark(juce::Graphics& g, juce::Rectangle<float> area, juce::Colour ink, juce::Colour accent) {
    juce::Path letters, chevron;
    letters.addRectangle(50.0f, 76.0f, 24.0f, 104.0f);
    letters.startNewSubPath(182, 76);
    letters.lineTo(206, 76);
    letters.lineTo(206, 144);
    letters.addArc(134, 108, 72, 72, juce::MathConstants<float>::halfPi, juce::MathConstants<float>::pi);
    letters.lineTo(152, 180);
    letters.lineTo(152, 156);
    letters.lineTo(170, 156);
    letters.addArc(158, 132, 24, 24, juce::MathConstants<float>::pi, juce::MathConstants<float>::halfPi);
    letters.closeSubPath();
    chevron.startNewSubPath(112, 76);
    for (const auto point : {juce::Point<float>{142, 76}, {110, 128}, {142, 180}, {112, 180}, {80, 128}})
        chevron.lineTo(point);
    chevron.closeSubPath();
    const auto fit = juce::RectanglePlacement(juce::RectanglePlacement::xLeft | juce::RectanglePlacement::yMid)
        .getTransformToFit({50, 76, 156, 104}, area);
    g.setColour(ink);
    g.fillPath(letters, fit);
    g.setColour(accent);
    g.fillPath(chevron, fit);
}

} // namespace kj::ui
