#pragma once

#include "../theme/Theme.hpp"
#include <kj/device_load.hpp>
#include <optional>

namespace kj::ui {

inline juce::String load_text(float share) {
    const auto percent = 100 * share;
    return (percent < 9.95f ? juce::String(percent, 1) : juce::String(static_cast<int>(std::lround(percent)))) + "%";
}
inline juce::String load_tooltip(const DeviceLoad& load) {
    return "CPU: " + load_text(load.average) + " of the time available, " + load_text(load.worst) + " at worst";
}
// Playback breaks up when all devices together need the whole time, so half of it for one device is a warning.
inline juce::Colour load_colour(const Palette& colors, float share) {
    return share >= 1 ? colors.danger : share >= 0.5f ? colors.focus : colors.meter;
}

// The CPU load of one device: a row of LEDs for the average, one lit LED for the worst moment, and the average in figures.
class LoadReadout final : public juce::Component, public juce::SettableTooltipClient {
public:
    LoadReadout() { setTitle("CPU load"); }
    void attach(const Theme& appearance) { theme = &appearance; }

    // Returns true when it appears or goes.
    bool show(const std::optional<DeviceLoad>& load) {
        const bool changed = isVisible() != load.has_value();
        setVisible(load.has_value());
        if (!load) return changed;
        const auto tip = load_tooltip(*load);
        if (!changed && tip == getTooltip()) return false;
        reading = *load;
        setTooltip(tip);
        setDescription(tip);
        repaint();
        return changed;
    }

    void paint(juce::Graphics& g) override {
        const auto& colors = theme->colors;
        const auto panel = getLocalBounds().toFloat().reduced(1.0f, 2.0f);
        g.setColour(colors.well);
        g.fillRoundedRectangle(panel, 4.0f);
        g.setColour(colors.line);
        g.drawRoundedRectangle(panel, 4.0f, 1.0f);
        auto area = getLocalBounds().reduced(6, 4);
        auto leds = area.removeFromLeft(static_cast<int>(count) * 6);
        const auto place = [](float share) { return static_cast<int>(std::ceil(std::clamp(share, 0.0f, 1.0f) * static_cast<float>(count))); };
        const auto lit = place(reading.average), high = place(reading.worst);
        for (int i = 0; i < static_cast<int>(count); ++i) {
            const auto share = static_cast<float>(i + 1) / static_cast<float>(count);
            const bool on = i < lit || i + 1 == high;
            g.setColour(load_colour(colors, i + 1 == high ? reading.worst : share).withMultipliedAlpha(on ? 1.0f : 0.16f));
            g.fillRoundedRectangle(leds.removeFromLeft(6).toFloat().withTrimmedRight(2.0f).reduced(0.0f, 2.0f), 1.0f);
        }
        text(g, load_text(reading.average), area, colors.ink, 11, true, juce::Justification::centredRight);
    }

private:
    static constexpr std::size_t count = 8;
    const Theme* theme{};
    DeviceLoad reading{};
};

} // namespace kj::ui
