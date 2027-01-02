#pragma once

#include <kj/sample_pair.hpp>

#include <complex>
#include <cstdint>
#include <vector>

// The correlation behind compare_samples and the phase analysis (ADR-153). Shared so that both give the same
// delay and polarity on the same material.
namespace kj::sample_correlation {

inline constexpr std::size_t fine = 4;
inline constexpr std::size_t most_windows = 240;

std::size_t window_size(unsigned rate) noexcept;
std::size_t window_count(std::uint64_t frames, std::size_t window) noexcept;
std::vector<double> window(std::size_t size);

// Same transform as the rest of the signal module.
void fft(std::vector<std::complex<double>>& values);

struct Accumulator {
    std::vector<std::complex<double>> cross; // Bins 4 .. size/2 - 1, indexed by bin.
    std::vector<double> power_a, power_b;    // Per-bin power sums, kept only when band levels are requested.
    double energy_a{}, energy_b{};
    std::size_t size{};

    explicit Accumulator(std::size_t window, bool keep_power = false);
    // Adds one window whose real part is `a` and imaginary part is `b`, already windowed and packed.
    void add_packed(std::vector<std::complex<double>>& both);
    // Adds one window from the one-sided spectra of `a` and `b` (bins 0 .. size/2 - 1 of the full transform).
    void add_spectra(const std::vector<std::complex<double>>& a, const std::vector<std::complex<double>>& b);
    // Turns the accumulated cross spectrum into a delay, polarity, strength and clarity around `offset`.
    SamplePair finish(double offset, double rate, double reach_seconds = sample_pair_reach_seconds) const;
};

} // namespace kj::sample_correlation
