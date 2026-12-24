#include <kj/spectrum.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kj {
namespace {
float decibels(double power) { return power > 1e-15 ? static_cast<float>(10 * std::log10(power)) : Spectrum::silence; }
// The bins that one tone fills under a Hann window add up to this many times its power.
constexpr double noise_bandwidth = 1.5;
}

Spectrum::Spectrum(unsigned rate, unsigned order)
    : rate_(rate), window_(std::size_t{1} << order), turns_(window_.size() / 2), work_(window_.size()), power_(window_.size() / 2 + 1) {
    const auto size = static_cast<double>(window_.size());
    // Scaled so that a sine at full scale has a power of one: half of it lies at the negative frequency, and the mean of the window is a half.
    for (std::size_t i = 0; i < window_.size(); ++i) window_[i] = (.5 - .5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / size)) * 4 / size;
    for (std::size_t i = 0; i < turns_.size(); ++i) turns_[i] = std::polar(1., -2 * std::numbers::pi * static_cast<double>(i) / size);
}

void Spectrum::measure(std::span<const float> left, std::span<const float> right) {
    const auto size = window_.size();
    // Both channels travel in one transform, as its real and imaginary part.
    for (std::size_t i = 0, reversed = 0; i < size; ++i) {
        work_[reversed] = {window_[i] * static_cast<double>(left[i]), window_[i] * static_cast<double>(right[i])};
        for (auto bit = size / 2; bit; bit /= 2)
            if ((reversed ^= bit) & bit) break;
    }
    for (std::size_t half = 1; half < size; half *= 2)
        for (std::size_t start = 0; start < size; start += 2 * half)
            for (std::size_t k = 0; k < half; ++k) {
                const auto other = work_[start + half + k] * turns_[k * (size / (2 * half))], base = work_[start + k];
                work_[start + k] = base + other;
                work_[start + half + k] = base - other;
            }
    for (std::size_t k = 0; k < power_.size(); ++k)
        power_[k] = static_cast<float>((std::norm(work_[k]) + std::norm(work_[(size - k) % size])) / 4);
}

float Spectrum::peak(double from, double to) const noexcept {
    const auto place = [&](double frequency) {
        return std::clamp(frequency * static_cast<double>(frames()) / rate_, 0., static_cast<double>(power_.size() - 1));
    };
    const auto at = [&](double bin) {
        const auto below = static_cast<std::size_t>(bin), above = std::min(below + 1, power_.size() - 1);
        return std::lerp(static_cast<double>(power_[below]), static_cast<double>(power_[above]), bin - static_cast<double>(below));
    };
    const auto first = place(from), last = place(to);
    auto largest = std::max(at(first), at(last));
    for (auto bin = static_cast<std::size_t>(std::ceil(first)); static_cast<double>(bin) <= last; ++bin) largest = std::max(largest, static_cast<double>(power_[bin]));
    return decibels(largest);
}

float Spectrum::level(double from, double to) const noexcept {
    // Each bin covers the frequencies half a bin around it.
    const auto width = static_cast<double>(rate_) / static_cast<double>(frames());
    double sum = 0;
    const auto first = static_cast<std::size_t>(std::max(0., std::floor(from / width - .5)));
    for (auto bin = first; bin < power_.size(); ++bin) {
        const auto low = (static_cast<double>(bin) - .5) * width, high = low + width;
        if (low >= to) break;
        sum += static_cast<double>(power_[bin]) * std::max(0., std::min(high, to) - std::max(low, from)) / width;
    }
    return decibels(sum / noise_bandwidth);
}

std::array<float, third_octave_count> third_octaves(const Spectrum& spectrum) noexcept {
    std::array<float, third_octave_count> levels{};
    for (std::size_t i = 0; i < levels.size(); ++i) {
        // The exact centers are tenths of a decade around 1 kHz.
        const auto center = 1'000 * std::pow(10., (static_cast<double>(i) - 17) / 10), edge = std::pow(10., .05);
        levels[i] = spectrum.level(center / edge, std::min(center * edge, spectrum.rate() / 2.));
        if (center / edge >= spectrum.rate() / 2.) levels[i] = Spectrum::silence;
    }
    return levels;
}

} // namespace kj
