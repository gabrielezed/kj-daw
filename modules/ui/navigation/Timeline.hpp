#pragma once

#include <kj/foundation.hpp>
#include <algorithm>
#include <array>
#include <cmath>

namespace kj::ui {

inline constexpr std::int64_t bar = 4 * ticks_per_quarter;
inline constexpr int ruler_height = 26;
inline constexpr int header_width = 152;
inline constexpr int keyboard_width = 78;
inline constexpr int velocity_height = 70;

inline std::int64_t snap_to(std::int64_t tick, std::int64_t step) {
    return step > 0 ? ((tick >= 0 ? tick + step / 2 : tick - step / 2) / step) * step : tick;
}

struct Timeline {
    double offset{};
    double pixels_per_beat{56};
    double minimum{18};

    double pixels_per_tick() const { return pixels_per_beat / ticks_per_quarter; }
    float x(std::int64_t tick) const {
        return static_cast<float>((static_cast<double>(tick) - offset) * pixels_per_tick());
    }
    double tick_at(double pixel) const { return offset + pixel / pixels_per_tick(); }
    std::int64_t tick(double pixel) const {
        return std::clamp<std::int64_t>(std::llround(tick_at(pixel)), 0, max_tick);
    }
    void scroll(double pixels) {
        offset = std::clamp(tick_at(pixels), 0.0, static_cast<double>(max_tick));
    }
    void zoom(double factor, double at) {
        const auto anchor = tick_at(at);
        pixels_per_beat = std::clamp(pixels_per_beat * factor, minimum, 600.0);
        offset = std::clamp(anchor - at / pixels_per_tick(), 0.0, static_cast<double>(max_tick));
    }
};

inline bool black_key(int pitch) {
    constexpr std::array keys{false, true, false, true, false, false, true, false, true, false, true, false};
    return keys[static_cast<std::size_t>(pitch % 12)];
}

} // namespace kj::ui
