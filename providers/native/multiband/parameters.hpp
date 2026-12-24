#pragma once

#include "curves.hpp"

#include <kj/devices.hpp>

#include <array>
#include <span>

namespace kj::native::multiband_detail {

// The parameters of one band, in the order of the table. Band b starts at b * fields.
enum Field : std::size_t {
    on, low, high, above_threshold, above_range, above_ratio, below_threshold, below_range, below_ratio, attack, release, key,
    target, band_output, fields
};
enum Global : std::size_t { slope = bands * fields, knee, channel_link, lookahead, wet, output, count };
constexpr std::size_t at(std::size_t band, Field field) noexcept { return band * fields + field; }

enum class Target { stereo, mid, side };
inline constexpr double lookahead_ms[]{0, 1, 2, 5, 10, 20};

std::span<const ParameterDescriptor> parameters();

enum Reading : std::size_t { read_level, read_cut, read_boost, per_band, read_input = bands * per_band, read_output, read_count };
std::span<const ReadingDescriptor> readings();
std::span<const SignalDescriptor> signals(); // The sound before and after the bands.

enum Listening : std::size_t { listen_difference, listen_solo, listen_key, listen_equal, listen_count };
std::span<const ParameterDescriptor> listening();

double number(const ParameterValue& value);
// Every parameter as a number, with the default where the state has none.
std::array<double, count> numbers(const DeviceState& state);
inline Curve curve_of(std::span<const double, count> values, std::size_t band) noexcept {
    const auto value = [&](Field field) { return values[at(band, field)]; };
    return {value(above_threshold), value(above_range), value(above_ratio), value(below_threshold), value(below_range),
            value(below_ratio), values[knee]};
}
inline std::size_t order_of(double slope_choice) noexcept { return std::size_t{2} << static_cast<unsigned>(slope_choice); }

std::unique_ptr<RetainedProcessor> make_engine(const DeviceState& state, ProcessorSetup setup);
// The declared operations: bands and crossovers as whole musical steps.
std::span<const DeviceOperation> operations();
void validate(const DeviceState& state);

} // namespace kj::native::multiband_detail
