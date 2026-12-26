#pragma once

#include <kj/foundation.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace kj {

// A render refused by a bounded budget. The message and the fields carry the same values.
struct RenderLimitError : Error {
    RenderLimitError(std::string limit_name, std::string actual_value, std::string maximum_value)
        : Error(ErrorCode::limit, limit_name + " " + actual_value + " > " + maximum_value),
          limit(std::move(limit_name)), actual(std::move(actual_value)), maximum(std::move(maximum_value)) {}
    std::string limit, actual, maximum;

    // The longest tick range from the same start that this budget admits.
    struct Fit { std::int64_t start, end; };
    std::optional<Fit> fits{};
    RenderLimitError(const RenderLimitError& refused, std::optional<Fit> longest)
        : Error(ErrorCode::limit, std::string(refused.what()) +
                (longest ? ". From tick " + std::to_string(longest->start) + ", the longest range that fits ends at tick " + std::to_string(longest->end)
                         : std::string()) +
                ". To measure any length without keeping its audio, use analysis.tracks (kj_analyze_tracks)"),
          limit(refused.limit), actual(refused.actual), maximum(refused.maximum), fits(longest) {}
};

} // namespace kj
