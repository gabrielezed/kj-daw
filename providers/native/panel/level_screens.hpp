#pragma once

#include "theme/Theme.hpp"

#include <array>
#include <limits>
#include <span>
#include <tuple>
#include <utility>

// What the panels of the level effects draw in the same way. Header-only and compiled only into the desktop.
namespace kj::native {

inline void well(juce::Graphics& g, const ui::Theme& theme, juce::Rectangle<float> area) {
    g.setColour(theme.colors.well);
    g.fillRoundedRectangle(area, 3.0f);
}
inline void rim(juce::Graphics& g, const ui::Theme& theme, juce::Rectangle<float> area) {
    g.setColour(theme.colors.line);
    g.drawRoundedRectangle(area.reduced(0.5f), 3.0f, 1.0f);
}

// One published interval: levels in decibels and the reduction of each channel in positive decibels.
struct LevelEntry { float input{-100}, left{}, right{}, output{-100}; };
// The levels at the top and the bottom of a screen, the distance of its lines, and the input level that is shown as too loud.
struct LevelScale {
    float top, floor;
    int step;
    float loud_input{0};
    float share(float level) const noexcept { return (level - floor) / (top - floor); }
};

// The last seconds: input as an area, output as a line, and the reduction hanging from the top on the same scale.
class LevelHistory final : public juce::Component {
public:
    LevelHistory(ui::Theme& appearance, LevelScale levels) : theme(appearance), scale(levels) { setInterceptsMouseClicks(false, false); }

    void add(std::span<const LevelEntry> next) {
        for (const auto& values : next) {
            entries[end] = values;
            end = (end + 1) % entries.size();
        }
        repaint();
    }
    // A dashed line at the level that the effect works with.
    void show_line(float level) {
        if (std::exchange(line, level) != level) repaint();
    }
    void paint(juce::Graphics& g) override {
        const auto area = getLocalBounds().toFloat();
        well(g, theme, area);
        const auto y = [&](float level) { return juce::jlimit(1.0f, area.getBottom() - 1, area.getHeight() * (1 - scale.share(level))); };
        const auto lines = [&](auto draw) {
            for (auto level = static_cast<int>(scale.top) - scale.step; level > static_cast<int>(scale.floor); level -= scale.step)
                draw(level, y(static_cast<float>(level)));
        };
        lines([&](int, float at) {
            g.setColour(theme.colors.grid);
            g.drawHorizontalLine(juce::roundToInt(at), 1, area.getRight() - 1);
        });
        juce::Path input, output, reduction;
        const auto step = (area.getWidth() - 2) / static_cast<float>(entries.size() - 1);
        input.startNewSubPath(1, area.getBottom() - 1);
        reduction.startNewSubPath(1, 1);
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& entry = entries[(end + i) % entries.size()];
            const auto x = 1 + step * static_cast<float>(i);
            input.lineTo(x, y(entry.input));
            reduction.lineTo(x, y(scale.top - std::max(entry.left, entry.right)));
            if (i) output.lineTo(x, y(entry.output)); else output.startNewSubPath(x, y(entry.output));
        }
        input.lineTo(area.getRight() - 1, area.getBottom() - 1);
        input.closeSubPath();
        reduction.lineTo(area.getRight() - 1, 1);
        reduction.closeSubPath();
        g.setColour(theme.colors.muted.withAlpha(0.3f));
        g.fillPath(input);
        g.setColour(theme.colors.accent);
        g.strokePath(output, juce::PathStrokeType(1.4f));
        g.setColour(theme.colors.focus.withAlpha(0.22f));
        g.fillPath(reduction);
        g.setColour(theme.colors.focus);
        g.strokePath(reduction, juce::PathStrokeType(1.4f));
        if (line > scale.floor) {
            constexpr std::array dashes{5.0f, 4.0f};
            g.setColour(theme.colors.ink.withAlpha(0.7f));
            g.drawDashedLine({1, y(line), area.getRight() - 1, y(line)}, dashes.data(), 2);
        }
        lines([&](int level, float at) {
            ui::text(g, juce::String(level), {5, juce::roundToInt(at) + 1, 30, 12}, theme.colors.ink.withAlpha(0.75f), 9);
        });
        int x = getWidth() - 186;
        g.setColour(theme.colors.well.withAlpha(0.75f));
        g.fillRoundedRectangle(static_cast<float>(x - 6), static_cast<float>(getHeight() - 20), 186, 18, 3.0f);
        for (const auto& [name, colour, width] : {std::tuple{"Input", theme.colors.muted, 50}, {"Output", theme.colors.accent, 58},
                                                  {"Reduction", theme.colors.focus, 74}}) {
            g.setColour(colour);
            g.fillEllipse(static_cast<float>(x), static_cast<float>(getHeight() - 14), 6, 6);
            ui::text(g, name, {x + 10, getHeight() - 18, width - 8, 14}, theme.colors.muted, 10);
            x += width;
        }
        rim(g, theme, area);
    }

private:
    ui::Theme& theme;
    LevelScale scale;
    std::array<LevelEntry, 500> entries{}; // Five seconds
    std::size_t end{};
    float line{-std::numeric_limits<float>::infinity()};
};

// Input and output levels, and the reduction of each channel from the top down. The number is the peak of the last second.
class LevelMeters final : public juce::Component {
public:
    LevelMeters(ui::Theme& appearance, LevelScale levels) : theme(appearance), scale(levels) { setInterceptsMouseClicks(false, false); }

    void add(std::span<const LevelEntry> next) {
        for (const auto& now : next) {
            const auto fall = [](float& shown, float level) { shown = std::max(level, shown - 0.4f); }; // 40 dB per second
            fall(shown_.input, now.input);
            fall(shown_.output, now.output);
            fall(shown_.left, now.left);
            fall(shown_.right, now.right);
            recent[end] = now;
            end = (end + 1) % recent.size();
        }
        repaint();
    }
    void paint(juce::Graphics& g) override {
        constexpr int top = 16, foot = 18;
        const auto column = getWidth() / 3;
        const auto height = static_cast<float>(getHeight() - top - foot);
        LevelEntry peak;
        for (const auto& entry : recent) {
            peak.input = std::max(peak.input, entry.input);
            peak.output = std::max(peak.output, entry.output);
            peak.left = std::max({peak.left, entry.left, entry.right});
        }
        const auto bar = [&](juce::Rectangle<float> area, float share, bool down, juce::Colour colour) {
            well(g, theme, area);
            const auto length = juce::jlimit(0.0f, 1.0f, share) * area.getHeight();
            g.setColour(colour);
            g.fillRect(down ? area.withHeight(length) : area.withTop(area.getBottom() - length));
            rim(g, theme, area);
        };
        const auto level = [&](int index, const char* name, float shown, float held, float loud) {
            const auto x = index * column;
            ui::text(g, name, {x, 0, column, 14}, theme.colors.muted, 10.5f, true, juce::Justification::centred);
            bar({static_cast<float>(x + column / 2 - 8), top, 16, height}, scale.share(shown), false, shown > loud - 0.05f ? theme.colors.danger : theme.colors.meter);
            ui::text(g, held <= -99 ? "-inf" : juce::String(held, 1), {x, getHeight() - 15, column, 14},
                     held > loud ? theme.colors.danger : theme.colors.ink, 10.5f, false, juce::Justification::centred);
        };
        level(0, "IN", shown_.input, peak.input, scale.loud_input);
        level(2, "OUT", shown_.output, peak.output, 0);
        ui::text(g, "GR", {column, 0, column, 14}, theme.colors.muted, 10.5f, true, juce::Justification::centred);
        const auto centre = static_cast<float>(column + column / 2);
        bar({centre - 13, top, 12, height}, shown_.left / 24, true, theme.colors.focus);
        bar({centre + 1, top, 12, height}, shown_.right / 24, true, theme.colors.focus);
        ui::text(g, juce::String(peak.left, 1), {column, getHeight() - 15, column, 14}, theme.colors.ink, 10.5f, false, juce::Justification::centred);
    }

private:
    ui::Theme& theme;
    LevelScale scale;
    LevelEntry shown_;
    std::array<LevelEntry, 100> recent{};
    std::size_t end{};
};

} // namespace kj::native
