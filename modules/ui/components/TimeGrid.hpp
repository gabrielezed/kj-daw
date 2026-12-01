#pragma once

#include "../navigation/Timeline.hpp"
#include "../theme/Theme.hpp"

namespace kj::ui {

inline void draw_grid(juce::Graphics& g, const Palette& p, const Timeline& t, int width, int height,
                      std::int64_t length = max_tick) {
    const auto subdivision = t.pixels_per_beat >= 88 ? ticks_per_quarter / 4
        : t.pixels_per_beat >= 36 ? ticks_per_quarter : bar;
    const auto first = (t.tick(0) / subdivision) * subdivision;
    const auto last = std::min(length, t.tick(width));
    const auto label_every = t.pixels_per_beat >= 25 ? 1 : 2;
    for (auto tick = first; tick <= last; tick += subdivision) {
        const float x = t.x(tick);
        const bool major = tick % bar == 0;
        g.setColour(major ? p.line : p.grid);
        g.drawVerticalLine(static_cast<int>(x), major ? 0.0f : 13.0f, static_cast<float>(height));
        if (major && (tick / bar) % label_every == 0) {
            text(g, juce::String(tick / bar + 1), {static_cast<int>(x) + 5, 0, 40, ruler_height},
                 p.muted, 12, true);
        }
    }
    g.setColour(p.line);
    g.drawHorizontalLine(ruler_height - 1, 0.0f, static_cast<float>(width));
}

inline void draw_playhead(juce::Graphics& g, const Palette& p, float x, int height) {
    g.setColour(p.accent);
    g.fillRect(x, 0.0f, 1.3f, static_cast<float>(height));
    juce::Path marker;
    marker.addTriangle(x - 5, 0, x + 6, 0, x, 7);
    g.fillPath(marker);
}

inline juce::String musical_position(std::int64_t tick) {
    const auto measure = tick / bar + 1;
    const auto beat = (tick % bar) / ticks_per_quarter + 1;
    const auto sub = ((tick % ticks_per_quarter) * 4) / ticks_per_quarter + 1;
    return juce::String(measure) + "." + juce::String(beat) + "." + juce::String(sub);
}

inline juce::String pitch_name(int pitch) {
    constexpr std::array names{"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    return juce::String(names[static_cast<std::size_t>(pitch % 12)]) + juce::String(pitch / 12 - 1);
}

} // namespace kj::ui
