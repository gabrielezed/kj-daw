#pragma once

#include "../navigation/Timeline.hpp"
#include "../theme/Theme.hpp"
#include <kj/timing.hpp>

namespace kj::ui {

inline void draw_grid(juce::Graphics& g, const Palette& p, const Timeline& t, int width, int height,
                      const MeterIndex& meter, std::int64_t subdivision, std::int64_t length = max_tick) {
    const auto first = t.tick(0);
    const auto last = std::min(length, t.tick(width));
    if (subdivision > 0 && static_cast<double>(subdivision) * t.pixels_per_tick() >= 9.0) {
        g.setColour(p.grid.withMultipliedAlpha(0.65f));
        for (auto tick = ((first + subdivision - 1) / subdivision) * subdivision; tick <= last; tick += subdivision)
            g.drawVerticalLine(static_cast<int>(t.x(tick)), static_cast<float>(ruler_height), static_cast<float>(height));
    }
    float last_label = -60.0f;
    for (auto start = meter.position({first}).bar_start.value; start <= last;) {
        const auto location = meter.position({start});
        const auto x = t.x(start);
        const auto beat = location.meter.beat_ticks();
        if (static_cast<double>(beat) * t.pixels_per_tick() >= 9.0) {
            g.setColour(p.grid);
            for (auto tick = start + beat; tick < location.bar_end.value && tick <= last; tick += beat)
                if (tick >= first) g.drawVerticalLine(static_cast<int>(t.x(tick)), 13.0f, static_cast<float>(height));
        }
        if (start >= first) {
            g.setColour(p.line);
            g.drawVerticalLine(static_cast<int>(x), 0.0f, static_cast<float>(height));
            if (x >= last_label + 53.0f) {
                text(g, juce::String(location.bar), {static_cast<int>(x) + 5, 0, 49, ruler_height}, p.muted, 12, true);
                last_label = x;
            }
        }
        start = location.bar_end.value;
    }
    g.setColour(p.line);
    g.drawHorizontalLine(ruler_height - 1, 0.0f, static_cast<float>(width));
}

inline void draw_grid(juce::Graphics& g, const Palette& p, const Timeline& t, int width, int height,
                      std::int64_t length, std::int64_t subdivision) {
    constexpr std::array<MeterPoint, 1> source_meter{{{{1}, {}, {}}}};
    static const MeterIndex meter(source_meter);
    draw_grid(g, p, t, width, height, meter, subdivision, length);
}

inline void draw_playhead(juce::Graphics& g, const Palette& p, float x, int height) {
    g.setColour(p.accent);
    g.fillRect(x, 0.0f, 1.3f, static_cast<float>(height));
    juce::Path marker;
    marker.addTriangle(x - 5, 0, x + 6, 0, x, 7);
    g.fillPath(marker);
}

inline juce::String musical_position(const MusicalPosition& position) {
    const auto sub = position.beat_tick * 4 / position.meter.beat_ticks() + 1;
    return juce::String(position.bar) + "." + juce::String(position.beat) + "." + juce::String(sub);
}

inline juce::String pitch_name(int pitch) {
    constexpr std::array names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    return juce::String(names[static_cast<std::size_t>(pitch % 12)]) + juce::String(pitch / 12 - 1);
}

} // namespace kj::ui
