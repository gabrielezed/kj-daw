#pragma once

#include <kj/spectrum.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace kj::native::eq {

// What the screen shows of one sound: the level of each column, rising fast and falling slowly.
class Trace {
public:
    static constexpr float floor = -150;

    void hear(std::span<const float> left, std::span<const float> right, unsigned rate) {
        if (!spectrum || spectrum->rate() != rate) {
            spectrum.emplace(rate, rate > 100'000 ? 15u : rate > 50'000 ? 14u : 13u);
            for (auto& line : recent) line.assign(spectrum->frames(), 0.f);
        }
        const std::span<const float> sides[]{left, right};
        for (std::size_t c = 0; c < 2; ++c) {
            const auto count = std::min(sides[c].size(), recent[c].size());
            std::shift_left(recent[c].begin(), recent[c].end(), static_cast<std::ptrdiff_t>(count));
            std::ranges::copy(sides[c].last(count), recent[c].end() - static_cast<std::ptrdiff_t>(count));
        }
        fresh = true;
    }
    // One picture later. `edges` are the frequencies between the columns, one more than there are columns.
    void advance(std::span<const double> edges, float seconds) {
        const auto columns = edges.size() - 1;
        if (levels.size() != columns) levels.assign(columns, floor);
        const auto fall = 26 * seconds;
        const bool heard = std::exchange(fresh, false);
        if (heard) spectrum->measure(recent[0], recent[1]);
        for (std::size_t i = 0; i < columns; ++i) {
            const auto level = heard ? spectrum->peak(edges[i], edges[i + 1]) : floor;
            auto& shown = levels[i];
            shown = level > shown ? shown + (level - shown) * .7f : std::max(level, shown - fall);
        }
    }
    void clear() { levels.clear(); fresh = false; }
    bool visible() const { return std::ranges::any_of(levels, [](float level) { return level > -120; }); }
    unsigned rate() const { return spectrum ? spectrum->rate() : 48'000; }

    std::vector<float> levels;

private:
    std::optional<Spectrum> spectrum;
    std::vector<float> recent[2];
    bool fresh{};
};

} // namespace kj::native::eq
