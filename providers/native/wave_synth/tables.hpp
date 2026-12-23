#pragma once

#include "patch.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

namespace kj::native::wave_synth_detail {

struct Harmonic {
    double amplitude{};
    double phase{}; // radians: amplitude * sin(2 * pi * k * t + phase)
};

struct OwnedWave {
    std::vector<float> storage;
    WaveTables tables{};

    std::size_t memory_bytes() const noexcept { return storage.size() * sizeof(float); }
};

struct FactoryWaveBank {
    unsigned rate{};
    std::shared_ptr<const OwnedWave> sine;
    std::shared_ptr<const OwnedWave> triangle;
    std::shared_ptr<const OwnedWave> saw;
};

inline double table_edge_hz(unsigned rate) noexcept {
    const double r = static_cast<double>(rate);
    return std::min(28000.0, std::max(r * 0.5, r - 20000.0));
}

inline double level_top_hz(std::size_t level) noexcept {
    return 20.0 * std::exp2(0.5 * static_cast<double>(level));
}

inline std::uint32_t choose_table_level(double max_hz) noexcept {
    if (max_hz <= 20.0) return 0u;
    const double exact = 2.0 * std::log2(max_hz / 20.0);
    const int level = static_cast<int>(std::ceil(exact));
    if (level <= 0) return 0u;
    if (level >= static_cast<int>(table_level_count))
        return static_cast<std::uint32_t>(table_level_count - 1);
    return static_cast<std::uint32_t>(level);
}

inline double pm_effective_hz(double carrier_hz, double pm_index_cycles, double modulator_hz) noexcept {
    return carrier_hz + 2.0 * std::numbers::pi * std::abs(pm_index_cycles) * std::abs(modulator_hz);
}

inline std::uint32_t phase_increment(double freq_hz, unsigned rate) noexcept {
    if (freq_hz <= 0.0 || rate == 0u) return 0u;
    const double cycles_per_sample = freq_hz / static_cast<double>(rate);
    const double wrapped = cycles_per_sample - std::floor(cycles_per_sample);
    return static_cast<std::uint32_t>(std::llround(wrapped * 4294967296.0));
}

inline float read_table(const TableLevel& level, std::uint32_t phase) noexcept {
    const std::uint32_t shift = 32u - level.log2_size;
    const std::uint32_t index = phase >> shift;
    const std::uint32_t mask = (1u << shift) - 1u;
    const float inv_scale = 1.0f / static_cast<float>(1u << shift);
    const float frac = static_cast<float>(phase & mask) * inv_scale;
    const float s0 = level.samples[index];
    const float s1 = level.samples[index + 1u];
    return s0 + (s1 - s0) * frac;
}

inline float read_pulse(const TableLevel& saw_level, std::uint32_t phase, std::uint32_t width_offset) noexcept {
    return read_table(saw_level, phase) - read_table(saw_level, phase + width_offset);
}

std::shared_ptr<const OwnedWave> build_wave_tables(unsigned rate, std::span<const Harmonic> harmonics,
                                                   bool user_wave = false);
std::shared_ptr<const OwnedWave> build_sine_wave(unsigned rate);
std::shared_ptr<const OwnedWave> build_triangle_wave(unsigned rate);
std::shared_ptr<const OwnedWave> build_saw_wave(unsigned rate);

// Thread-safe immutable cache of factory waves per sample rate.
// Call only from prepare() or worker/test setup, never from the audio callback.
std::shared_ptr<const FactoryWaveBank> factory_waves_for_rate(unsigned rate);

} // namespace kj::native::wave_synth_detail
