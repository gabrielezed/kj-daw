#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace kj {

// How a hosted parameter writes its values. `show` gives the text of a position from 0 to 1. `parse` is the device's own
// reading of a text and may be wrong or missing, so its answer counts only when `show` confirms it.
struct DisplayText {
    std::function<std::string(double)> show;
    std::function<std::optional<double>(const std::string&)> parse{};
    std::string unit{}; // Used when the text itself carries no unit.
    int steps{};        // Positions of a stepped parameter minus one, or 0 for a continuous one.
};
struct DisplayMatch {
    double position{};
    std::string text; // What the device shows there. It can differ from the wanted text by the device's rounding.
};
// The position whose text is `wanted`, or the nearest one when both are numbers of the same kind: "120 Hz", "0.12 kHz",
// "-6 dB", "Low Cut". Rejects a number outside the range of the parameter, another unit, a missing unit and unknown words.
DisplayMatch match_display_text(const DisplayText&, std::string_view wanted);

} // namespace kj
