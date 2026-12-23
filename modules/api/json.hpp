#pragma once

#include <kj/foundation.hpp>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kj {

// A parsed JSON value. Numbers keep their text, so integers stay exact and encodings stay the caller's choice.
struct Json {
    enum class Kind { null, boolean, number, string, array, object };
    Kind kind{};
    bool flag{};
    std::string text; // The number as written, or the decoded string.
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> members; // In document order, without duplicates.

    const Json* find(std::string_view name) const noexcept;
};

inline constexpr std::size_t max_json_depth = 16;

// One complete RFC 8259 document. Errors name the byte offset.
Json parse_json(std::string_view);

} // namespace kj
