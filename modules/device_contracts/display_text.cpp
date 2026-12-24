#include <kj/display_text.hpp>

#include <kj/foundation.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <vector>

namespace kj {
namespace {
constexpr int number_samples = 256, word_samples = 1024, bisections = 40;
constexpr std::size_t listed_words = 12;

std::string plain(std::string_view text) {
    const auto first = text.find_first_not_of(" \t"), last = text.find_last_not_of(" \t");
    std::string result(first == std::string_view::npos ? std::string_view{} : text.substr(first, last - first + 1));
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}

struct Quantity {
    double number{};
    std::string unit; // Base unit: hz, ms and db, or the text as written.
};

// Scales a number to its base unit. A lone "k" multiplies the unit the device states separately.
Quantity scaled(double number, std::string unit, const std::string& fallback) {
    if (unit == "k") {
        number *= 1000;
        unit = fallback == "khz" ? "hz" : fallback;
        return {number, unit};
    }
    if (unit.empty()) unit = fallback;
    if (unit == "khz") return {number * 1000, "hz"};
    if (unit == "s" || unit == "sec") return {number * 1000, "ms"};
    if (unit == "us" || unit == "\xc2\xb5s" || unit == "\xce\xbcs") return {number / 1000, "ms"};
    if (unit.starts_with("db")) unit = "db";
    return {number, std::move(unit)};
}

std::optional<Quantity> quantity(std::string_view source, const std::string& fallback) {
    auto text = plain(source);
    if (text.starts_with('+')) text.erase(0, 1);
    if (text.starts_with("\xe2\x88\x92")) text.replace(0, 3, "-"); // The typographic minus sign.
    const bool negative = text.starts_with('-');
    const auto digits = text.substr(negative ? 1 : 0);
    for (const std::string_view endless : {"infinity", "inf", "\xe2\x88\x9e", "oo"})
        if (digits.starts_with(endless)) {
            const auto infinite = std::numeric_limits<double>::infinity();
            return scaled(negative ? -infinite : infinite, plain(std::string_view(digits).substr(endless.size())), fallback);
        }
    if (digits.empty() || ((digits.front() < '0' || digits.front() > '9') && digits.front() != '.')) return {};
    double number{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), number);
    if (parsed.ec != std::errc{} || !std::isfinite(number)) return {};
    return scaled(number, plain(std::string_view(parsed.ptr, static_cast<std::size_t>(text.data() + text.size() - parsed.ptr))), fallback);
}

struct Search {
    const DisplayText& display;
    std::string wanted, unit;

    int last(int samples) const { return display.steps > 0 ? std::min(display.steps, samples) : samples; }
    double position(int index, int samples) const {
        const auto count = last(samples);
        return display.steps > 0 ? std::round(double(index) * display.steps / count) / display.steps : double(index) / count;
    }
    std::optional<double> number(double at, const Quantity& target) const {
        const auto shown = quantity(display.show(at), unit);
        if (!shown || (!target.unit.empty() && !shown->unit.empty() && shown->unit != target.unit)) return {};
        return shown->number;
    }

    // The first position after `low`, up to `high`, where `reached` holds.
    template<class Reached> double edge(double low, double high, Reached reached) const {
        for (int i = 0; i < bisections; ++i) {
            auto middle = (low + high) / 2;
            if (display.steps > 0) {
                middle = std::floor(middle * display.steps + 1e-9) / display.steps;
                if (middle <= low) break;
            }
            (reached(middle) ? high : low) = middle;
        }
        return high;
    }

    std::optional<double> nearest_number(const Quantity& target) const {
        std::vector<std::optional<double>> values;
        const auto count = last(number_samples);
        for (int i = 0; i <= count; ++i) values.push_back(number(position(i, number_samples), target));
        const auto error = [&](double at) {
            const auto shown = number(at, target);
            return !shown ? std::numeric_limits<double>::infinity() : *shown == target.number ? 0 : std::abs(*shown - target.number);
        };
        for (int i = 0; i <= count; ++i) {
            const auto& from = values[static_cast<std::size_t>(i)];
            if (!from) continue;
            if (i == count || !values[static_cast<std::size_t>(i) + 1]) {
                if (*from == target.number) return position(i, number_samples);
                continue;
            }
            const auto to = *values[static_cast<std::size_t>(i) + 1];
            if (std::min(*from, to) > target.number || std::max(*from, to) < target.number) continue;
            // A rounded text covers a span of positions. Take its middle, where the number is most likely exact.
            const auto rising = to >= *from;
            const auto passes = [&](double at, bool beyond) {
                const auto shown = number(at, target);
                if (!shown) return true;
                if (*shown == target.number) return !beyond;
                return rising ? *shown > target.number : *shown < target.number;
            };
            auto end = i + 1;
            while (end < count && values[static_cast<std::size_t>(end)] == target.number) ++end;
            const auto low = position(i, number_samples), high = position(end, number_samples);
            const auto start = passes(low, false) ? low : edge(low, position(i + 1, number_samples), [&](double at) { return passes(at, false); });
            const auto stop = passes(high, true) ? edge(position(end - 1, number_samples), high, [&](double at) { return passes(at, true); }) : high;
            const auto before = display.steps > 0 ? std::max(0., start - 1. / display.steps) : std::max(low, start - 1e-9);
            auto middle = (start + stop) / 2;
            if (display.steps > 0) middle = std::floor(middle * display.steps + 1e-9) / display.steps;
            auto best = middle;
            for (const auto candidate : {start, before, stop}) if (error(candidate) < error(best)) best = candidate;
            return best;
        }
        return {};
    }

    std::optional<double> word() const {
        const auto count = last(word_samples);
        for (int i = 0; i <= count; ++i) {
            if (plain(display.show(position(i, word_samples))) != wanted) continue;
            auto end = i;
            while (display.steps <= 0 && end < count && plain(display.show(position(end + 1, word_samples))) == wanted) ++end;
            // A word at one end of the range is reached fully there, such as "Off" or "Max".
            if (i == 0) return position(i, word_samples);
            return position(end == count ? count : (i + end) / 2, word_samples);
        }
        return {};
    }

    [[noreturn]] void refuse() const {
        std::vector<std::string> words;
        const auto count = last(word_samples);
        for (int i = 0; i <= count && words.size() <= listed_words; ++i) {
            auto shown = display.show(position(i, word_samples));
            if (std::ranges::find(words, shown) == words.end()) words.push_back(std::move(shown));
        }
        std::string message = "No value of this parameter shows that text. It shows ";
        if (words.size() > listed_words) message += display.show(0) + " to " + display.show(1);
        else for (std::size_t i = 0; i < words.size(); ++i) message += (i ? ", " : "") + words[i];
        if (!display.unit.empty()) message += " (" + display.unit + ")";
        throw Error(ErrorCode::invalid, message);
    }
};
} // namespace

DisplayMatch match_display_text(const DisplayText& display, std::string_view text) {
    const Search search{display, plain(text), plain(display.unit)};
    if (search.wanted.empty()) throw Error(ErrorCode::invalid, "Give the text that the parameter should show");
    const auto target = quantity(text, {});
    std::optional<double> found;
    if (target) {
        found = search.nearest_number(*target);
        if (found && target->unit.empty())
            if (const auto shown = quantity(display.show(*found), search.unit); shown && !shown->unit.empty())
                throw Error(ErrorCode::invalid, "Give the number with its unit. This parameter shows " + display.show(*found) +
                                                    (display.unit.empty() ? "" : " (" + display.unit + ")"));
    }
    if (!found) found = search.word();
    // The device's own reading can be finer than the text it shows.
    if (const auto read = display.parse ? display.parse(std::string(text)) : std::nullopt; read && *read >= 0 && *read <= 1) {
        const auto at = display.steps > 0 ? std::round(*read * display.steps) / display.steps : *read;
        if (plain(display.show(at)) == search.wanted) found = at;
        else if (target && found) {
            const auto mine = search.number(*found, *target), theirs = search.number(at, *target);
            if (mine && theirs && std::abs(*theirs - target->number) <= std::abs(*mine - target->number)) found = at;
        }
    }
    if (!found) search.refuse();
    return {*found, display.show(*found)};
}

} // namespace kj
