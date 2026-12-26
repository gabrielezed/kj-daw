#pragma once

#include <kj/devices.hpp>
#include <kj/records.hpp>
#include <kj/value.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>
#include <utility>

// Reads the declared fields of an operation or a query, from a text record or from typed values.
namespace kj::typed_input {

[[noreturn]] inline void reject_field(std::string_view name, std::string expected, const std::string& received) {
    const auto message = "The field " + std::string(name) + " needs " + expected;
    throw Error(ErrorCode::format, message, {0, {}, std::string(name), received, std::move(expected)});
}

// Short text of a received value for an error.
inline std::string shown(const Value& value) {
    struct {
        std::string operator()(std::monostate) const { return "nothing"; }
        std::string operator()(bool item) const { return item ? "true" : "false"; }
        std::string operator()(std::int64_t item) const { return std::to_string(item); }
        std::string operator()(std::uint64_t item) const { return std::to_string(item); }
        std::string operator()(double item) const {
            std::ostringstream text;
            text.imbue(std::locale::classic());
            text << std::setprecision(15) << item;
            return text.str();
        }
        std::string operator()(const std::string& item) const { return item.size() > 80 ? "a long text" : '"' + item + '"'; }
        std::string operator()(const ValueList& items) const { return "a list of " + std::to_string(items.size()); }
        std::string operator()(const ValueMap&) const { return "a table"; }
    } text;
    return std::visit(text, value.data);
}

// The exact integer of a value. A float counts only when it has one. Text counts only for 64-bit IDs, which discovery,
// queries and receipts give to clients as decimal strings.
template<class Integer>
std::optional<Integer> exact_integer(const Value& value) {
    if (const auto* whole = std::get_if<std::int64_t>(&value.data)) return std::in_range<Integer>(*whole) ? std::optional(static_cast<Integer>(*whole)) : std::nullopt;
    if (const auto* whole = std::get_if<std::uint64_t>(&value.data)) return std::in_range<Integer>(*whole) ? std::optional(static_cast<Integer>(*whole)) : std::nullopt;
    constexpr double exact = 9'007'199'254'740'992.0; // Above 2^53 a float no longer names one integer.
    if (const auto* number = std::get_if<double>(&value.data); number && std::abs(*number) <= exact && *number == std::trunc(*number))
        return exact_integer<Integer>({static_cast<std::int64_t>(*number)});
    if constexpr (std::is_same_v<Integer, std::uint64_t>)
        if (const auto* text = std::get_if<std::string>(&value.data)) {
            Integer whole{};
            const auto end = text->data() + text->size();
            if (const auto [last, error] = std::from_chars(text->data(), end, whole); error == std::errc{} && last == end) return whole;
        }
    return {};
}

// The type of a declared field without the mark that makes it optional, and whether it had one.
inline std::pair<std::string_view, bool> declared_type(std::string_view field) {
    auto type = field.substr(std::min(field.find(':'), field.size() - 1) + 1);
    const bool optional = type.ends_with('?');
    if (optional) type.remove_suffix(1);
    return {type, optional};
}

// The fields of one operation in the order of its declaration, from a text record or from typed values. Every operation
// has one parser for both.
class Input {
public:
    explicit Input(Record& record) : record_(&record) {}
    Input(std::string_view declaration, const ValueMap& values) : declaration_(declaration), values_(&values) {}

    Record* record() const { return record_; }
    // The next typed value and its field name.
    std::pair<std::string_view, const Value&> next() {
        const auto field = declaration_.substr(0, declaration_.find(' '));
        declaration_.remove_prefix(std::min(field.size() + 1, declaration_.size()));
        const auto colon = field.find(':');
        const auto name = field.substr(0, colon);
        const auto* value = find_value(*values_, name);
        if (!value || std::holds_alternative<std::monostate>(value->data))
            reject_field(name, "a value of type " + std::string(declared_type(field).first), "nothing");
        return {name, *value};
    }

    // True when the next optional field was given. Leaves out the field otherwise. Optional fields come last.
    bool given() {
        if (record_) return record_->more();
        const auto field = declaration_.substr(0, declaration_.find(' '));
        const auto* value = find_value(*values_, field.substr(0, field.find(':')));
        if (value && !std::holds_alternative<std::monostate>(value->data)) return true;
        declaration_.remove_prefix(std::min(field.size() + 1, declaration_.size()));
        return false;
    }
    template<class Integer> Integer integer_or(Integer initial) { return given() ? integer<Integer>() : initial; }
    bool flag_or(bool initial) { return given() ? flag() : initial; }

    template<class Integer> Integer integer() {
        if (record_) return record_->integer<Integer>();
        const auto [name, value] = next();
        if (const auto number = exact_integer<Integer>(value)) return *number;
        reject_field(name, std::is_unsigned_v<Integer> ? "a whole number, zero or more" : "a whole number", shown(value));
    }
    bool flag() {
        if (record_) {
            const auto value = record_->integer<unsigned>();
            if (value > 1) throw Error(ErrorCode::format, "Expected 0 or 1");
            return value == 1;
        }
        const auto [name, value] = next();
        if (const auto* on = std::get_if<bool>(&value.data)) return *on;
        if (const auto number = exact_integer<unsigned>(value); number && *number <= 1) return *number == 1;
        reject_field(name, "true, false, 1 or 0", shown(value));
    }
    std::string name() { return record_ ? record_->name() : text(); }
    std::string word() { return record_ ? record_->word() : text(); }

private:
    std::string text() {
        const auto [name, value] = next();
        if (const auto* item = std::get_if<std::string>(&value.data)) return *item;
        reject_field(name, "text", shown(value));
    }
    Record* record_{};
    std::string_view declaration_;
    const ValueMap* values_{};
};

// Reads one row such as a note, given by position or by name. Rows of a query also carry an `id`, which is ignored.
template<std::size_t count>
std::array<const Value*, count> row_values(const Value& row, const std::array<const char*, count>& names, std::size_t required,
                                           std::string_view field, std::size_t index) {
    std::array<const Value*, count> values{};
    const auto refuse = [&] {
        std::string expected = "rows of {";
        for (std::size_t i = 0; i < count; ++i) expected += std::string(i ? ", " : "") + names[i] + (i < required ? "" : " (optional)");
        reject_field(field, expected + "}", shown(row) + " at position " + std::to_string(index + 1));
    };
    if (const auto* items = std::get_if<ValueList>(&row.data)) {
        if (items->size() < required || items->size() > count) refuse();
        for (std::size_t i = 0; i < items->size(); ++i) values[i] = &(*items)[i];
    } else if (const auto* fields = std::get_if<ValueMap>(&row.data)) {
        for (const auto& [name, value] : *fields) {
            const auto known = std::ranges::find(names, std::string_view(name));
            if (known != names.end()) values[static_cast<std::size_t>(known - names.begin())] = &value;
            else if (name != "id") refuse();
        }
        for (std::size_t i = 0; i < required; ++i) if (!values[i]) refuse();
    } else {
        refuse();
    }
    return values;
}

template<class Integer>
Integer row_integer(const Value& value, std::string_view field, const char* name, std::size_t index) {
    if (const auto number = exact_integer<Integer>(value)) return *number;
    reject_field(field, std::string("a whole number for ") + name, shown(value) + " at position " + std::to_string(index + 1));
}

inline const ValueList& rows(std::string_view name, const Value& value, std::size_t least, std::size_t most) {
    static const ValueList none;
    const auto* items = std::get_if<ValueList>(&value.data);
    if (const auto* fields = std::get_if<ValueMap>(&value.data); fields && fields->empty()) items = &none;
    if (!items || items->size() < least) reject_field(name, least ? "a list with at least one entry" : "a list", shown(value));
    if (items->size() > most) throw Error(ErrorCode::limit, "The field " + std::string(name) + " takes at most " + std::to_string(most) + " entries");
    return *items;
}

// Text such as `none` or `amount=f:0.5`, or a table of argument names and values.
inline std::string operation_arguments(Input& input) {
    if (input.record()) return input.name();
    const auto [name, value] = input.next();
    if (const auto* text = std::get_if<std::string>(&value.data)) return *text;
    const auto* fields = std::get_if<ValueMap>(&value.data);
    const auto* empty = std::get_if<ValueList>(&value.data);
    if (!fields && !(empty && empty->empty())) reject_field(name, "a table of argument names and values", shown(value));
    if (!fields || fields->empty()) return "none";
    std::string text;
    for (const auto& [argument, item] : *fields) {
        if (argument.find_first_of(",=") != std::string::npos) reject_field(name, "argument names from discovery", '"' + argument + '"');
        text += (text.empty() ? "" : ",") + argument + '=';
        // Numbers go without a type tag: only the operation knows whether the argument is whole or continuous.
        if (const auto* on = std::get_if<bool>(&item.data)) text += encode_parameter(*on);
        else if (const auto whole = exact_integer<std::int64_t>(item)) text += std::to_string(*whole);
        else if (const auto* number = std::get_if<double>(&item.data); number && std::isfinite(*number)) text += encode_parameter(*number).substr(2);
        else reject_field(name, "numbers, true or false as arguments", shown(item) + " for " + argument);
    }
    return text;
}

// Refuses names that the declaration does not have.
inline void only_known(std::string_view declaration, const ValueMap& fields) {
    std::vector<std::string_view> names;
    for (auto rest = declaration; !rest.empty();) {
        names.push_back(rest.substr(0, rest.find(':')));
        const auto space = rest.find(' ');
        rest = space == std::string_view::npos ? std::string_view{} : rest.substr(space + 1);
    }
    for (const auto& field : fields) {
        if (std::ranges::find(names, std::string_view(field.first)) != names.end()) continue;
        std::string known;
        for (const auto name : names) known += (known.empty() ? "" : ", ") + std::string(name);
        throw Error(ErrorCode::format, "Unknown field " + field.first, {0, {}, field.first, shown(field.second), known.empty() ? "no fields" : known});
    }
}

} // namespace kj::typed_input
