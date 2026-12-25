#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

// The soft curve that the native distortion and the drums share.
namespace kj::native::dsp {

// ln cosh and its slope tanh, as cubic pieces between exact values.
class SoftTable {
public:
    SoftTable() {
        for (std::size_t i = 0; i < nodes_.size(); ++i) {
            const auto x = static_cast<double>(i) / density;
            nodes_[i] = {x + std::log1p(std::exp(-2 * x)) - std::numbers::ln2, std::tanh(x)};
        }
    }
    double integral(double size) const noexcept {
        const auto inside = std::min(size, end), place = inside * density; // A straight line follows the last piece.
        const auto i = static_cast<std::size_t>(static_cast<std::int64_t>(place));
        const auto t = place - static_cast<double>(i);
        const auto &a = nodes_[i], &b = nodes_[i + 1];
        const auto rise = b.sum - a.sum, from = a.slope / density - rise, to = rise - b.slope / density;
        return a.sum + t * (rise + (1 - t) * (from * (1 - t) + to * t)) + (size - inside);
    }

    // The exact slope of the pieces, so means over a short and a long step agree.
    double value(double x) const noexcept {
        const auto size = std::abs(x);
        if (size >= reach) return x < 0 ? -1 : 1;
        const auto place = size * density;
        const auto i = static_cast<std::size_t>(static_cast<std::int64_t>(place));
        const auto t = place - static_cast<double>(i);
        const auto &a = nodes_[i], &b = nodes_[i + 1];
        const auto rise = b.sum - a.sum, from = a.slope / density - rise, to = rise - b.slope / density;
        const auto slope = density * (rise + (1 - 2 * t) * (from * (1 - t) + to * t) + t * (1 - t) * (to - from));
        return x < 0 ? -slope : slope;
    }

private:
    static constexpr int reach = 19, density = 32;
    static constexpr double end = reach - 1e-9;
    struct Node { double sum, slope; };
    std::array<Node, reach * density + 1> nodes_;
};
inline const SoftTable& soft_table() noexcept { static const SoftTable table; return table; }

} // namespace kj::native::dsp
