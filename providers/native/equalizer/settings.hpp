#pragma once

#include "bands.hpp"

#include <kj/devices.hpp>

#include <optional>
#include <vector>

// The parameters of the equalizer in their order, and what they mean for the bands. The panel reads the same.
namespace kj::native::eq {

enum Field : std::size_t { on, shape, frequency, gain, q, slope, placement, range, threshold, key, field_count };
enum Global : std::size_t { phase = band_count * field_count, resolution, amount, output, parameter_count };
constexpr std::size_t index(std::size_t band, Field field) noexcept { return band * field_count + field; }

// 6, 12, 24, 48 and 96 dB per octave.
constexpr int order_of(double choice) noexcept { return 1 << static_cast<int>(choice); }

struct BandSettings {
    bool on{}, external{};
    Band band{};
    Placement placement{};
    double range{}, threshold{-30};
};

inline BandSettings band_settings(std::span<const double> values, std::size_t band) noexcept {
    const auto value = [&](Field field) { return values[index(band, field)]; };
    BandSettings result;
    result.on = value(on) != 0;
    result.external = value(key) != 0;
    result.placement = static_cast<Placement>(static_cast<int>(value(placement)));
    result.threshold = value(threshold);
    const auto kind = static_cast<Shape>(static_cast<int>(value(shape)));
    const auto scale = values[amount] / 100;
    result.band = {kind, value(frequency), has_gain(kind) ? value(gain) * scale : 0, value(q), order_of(value(slope))};
    result.range = has_range(kind) ? value(range) * scale : 0;
    return result;
}

inline double plain(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }
inline std::vector<double> values_of(const DeviceState& state, std::span<const ParameterDescriptor> parameters) {
    std::vector<double> values;
    values.reserve(parameters.size());
    for (const auto& parameter : parameters) {
        const auto* stored = device_value(state, parameter.id);
        values.push_back(plain(stored ? *stored : parameter.initial));
    }
    return values;
}

// The first band that still has all its default settings. A band that is only off may hold settings that someone wants back.
inline std::optional<std::size_t> free_band(std::span<const double> values, std::span<const ParameterDescriptor> parameters) {
    for (std::size_t band = 0; band < band_count; ++band) {
        bool free = true;
        for (std::size_t at = band * field_count; at < (band + 1) * field_count; ++at) free = free && values[at] == plain(parameters[at].initial);
        if (free) return band;
    }
    return {};
}

} // namespace kj::native::eq
