#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// Typed data between KJ and its clients: fields of an operation, rows of a query, values of a script. Header only, so
// that kj-script can use it without linking a KJ library.
namespace kj {

struct Value;
using ValueList = std::vector<Value>;
using ValueMap = std::vector<std::pair<std::string, Value>>; // Unique names, in a meaningful order.

struct Value {
    // Unsigned values are IDs and exact counts. JSON clients read them as text, because their numbers are not exact.
    std::variant<std::monostate, bool, std::int64_t, std::uint64_t, double, std::string, ValueList, ValueMap> data;
    bool operator==(const Value&) const = default;
};

inline const Value* find_value(const ValueMap& fields, std::string_view name) noexcept {
    for (const auto& field : fields)
        if (field.first == name) return &field.second;
    return nullptr;
}

} // namespace kj
