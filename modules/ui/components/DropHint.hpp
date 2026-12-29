#pragma once

#include "../theme/Theme.hpp"

namespace kj::ui {

// Shows where audio files that are over the window will go (#249). It lies above everything and lets the mouse through.
class DropHint final : public juce::Component {
public:
    explicit DropHint(Theme& appearance) : theme(appearance) {
        setInterceptsMouseClicks(false, false);
        setAlwaysOnTop(true);
    }

    // `target` in the coordinates of the parent. A `line` marks the start of a new item over the whole height given.
    void show(juce::Rectangle<int> target, const juce::String& words, bool possible, juce::Range<int> line = {}) {
        const auto label = juce::GlyphArrangement::getStringWidthInt(font(12, true), words) + 20;
        auto all = target.withWidth(std::max(target.getWidth(), label));
        all = all.withX(std::max(0, std::min(all.getX(), getParentWidth() - all.getWidth())));
        if (!line.isEmpty()) all = all.getUnion({target.getX(), line.getStart(), 1, line.getLength()});
        if (all == getBounds() && target == place && words == text && possible == allowed && isVisible()) return;
        place = target;
        text = words;
        allowed = possible;
        marked = !line.isEmpty();
        setTitle(words);
        setBounds(all);
        setVisible(true);
        repaint();
    }
    const juce::String& words() const noexcept { return text; }

    void paint(juce::Graphics& g) override {
        const auto& p = theme.colors;
        const auto colour = allowed ? p.accent : p.danger;
        const auto area = place.translated(-getX(), -getY());
        g.setColour(colour.withAlpha(0.22f));
        g.fillRoundedRectangle(area.toFloat(), 4.0f);
        g.setColour(colour);
        g.drawRoundedRectangle(area.toFloat().reduced(1.0f), 4.0f, 2.0f);
        if (marked) g.fillRect(area.getX(), 0, 2, getHeight());
        const auto width = juce::GlyphArrangement::getStringWidthInt(font(12, true), text) + 20;
        const auto label = juce::Rectangle<int>(std::max(0, std::min(area.getX(), getWidth() - width)), area.getY(), width, std::min(22, area.getHeight()));
        g.setColour(p.panel);
        g.fillRoundedRectangle(label.toFloat().reduced(2.0f), 3.0f);
        ui::text(g, text, label, allowed ? p.ink : p.danger, 12, true, juce::Justification::centred);
    }

private:
    Theme& theme;
    juce::Rectangle<int> place;
    juce::String text;
    bool allowed{}, marked{};
};

} // namespace kj::ui
