#pragma once

#include <kj/devices.hpp>
#include <kj/project.hpp>

#include <algorithm>
#include <cmath>

namespace kj {

// The value of a curve at a tick, and the bend of the segment before it.
struct AutomationCut { AutomationPoint point; int before{}; };

inline AutomationCut cut_points(const std::vector<AutomationPoint>& points, Tick at,
                                 ParameterScale scale = ParameterScale::linear, double low = 0, double high = 1) {
    const auto next = std::ranges::upper_bound(points, at.value, {}, [](const AutomationPoint& p) { return p.at.value; });
    if (next == points.begin()) return {{at, points.front().value}};
    const auto& from = *std::prev(next);
    if (from.at == at) return {from};
    if (next == points.end()) return {{at, from.value}};
    const auto share = static_cast<double>(at.value - from.at.value) / static_cast<double>(next->at.value - from.at.value);
    const auto progress = automation_progress(from.curve, share);
    // Points interpolate along the scale, so a cut through a frequency sweep falls on it.
    const auto a = scale_position(scale, low, high, from.value), b = scale_position(scale, low, high, next->value);
    const auto value = static_cast<int>(std::lround(scale_value(scale, low, high, a + progress * (b - a))));
    return {{at, value, static_cast<int>(std::lround(from.curve * (1 - share)))},
            static_cast<int>(std::lround(from.curve * share))};
}

// Drops the control points past the end of a source and closes the cut segment on its last tick.
inline void fit_controls(MidiSource& source) {
    const Tick last{source.length.value - 1};
    for (auto& lane : source.controls) {
        if (last.value < 0 || lane.points.back().at <= last) continue;
        const auto cut = cut_points(lane.points, last);
        while (!lane.points.empty() && lane.points.back().at > last) lane.points.pop_back();
        if (!lane.points.empty() && lane.points.back().at == last) {
            lane.points.back().curve = 0;
            continue;
        }
        if (!lane.points.empty()) lane.points.back().curve = cut.before;
        lane.points.push_back({last, cut.point.value});
    }
}

} // namespace kj
