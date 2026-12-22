#pragma once

#include <kj/foundation.hpp>

#include <string>
#include <utility>

namespace kj {

// A render refused by a bounded budget. The message and the fields carry the same values.
struct RenderLimitError : Error {
    RenderLimitError(std::string limit_name, std::string actual_value, std::string maximum_value)
        : Error(ErrorCode::limit, limit_name + " " + actual_value + " > " + maximum_value),
          limit(std::move(limit_name)), actual(std::move(actual_value)), maximum(std::move(maximum_value)) {}
    std::string limit, actual, maximum;
};

} // namespace kj
