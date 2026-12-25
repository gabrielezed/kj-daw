#pragma once

#include <kj/devices.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace kj::native::dsp {

// YIN (de Cheveigné and Kawahara, 2002) on a mono mix of up to
// eight windows spread over the played region; the median of the confident windows wins. The work
// is bounded by the window count and size, whatever the sample length.
struct Pitch {
    double frequency, confidence;
};
inline std::optional<Pitch> detect_pitch(const ResolvedAudioAsset& resource, std::uint64_t begin, std::uint64_t end) {
    constexpr std::size_t window = 2048, windows = 8;
    constexpr double threshold = 0.15, lowest = 30, highest = 4000;
    const auto lag_max = std::min<std::size_t>(window, static_cast<std::size_t>(resource.rate / lowest));
    const auto lag_min = std::max<std::size_t>(2, static_cast<std::size_t>(resource.rate / highest));
    const auto span = window + lag_max + 1;
    if (end - begin < span || lag_min >= lag_max) return std::nullopt;
    std::vector<float> mono(span);
    std::vector<double> difference(lag_max + 1);
    std::vector<Pitch> found;
    for (std::size_t w = 0; w < windows; ++w) {
        const auto first = begin + (end - begin - span) * (2 * w + 1) / (2 * windows);
        double energy = 0;
        for (std::size_t i = 0; i < span; ++i) {
            float sum = 0;
            for (unsigned c = 0; c < resource.channels; ++c) sum += resource.samples[(first + i) * resource.channels + c];
            mono[i] = sum / static_cast<float>(resource.channels);
            energy += static_cast<double>(mono[i]) * mono[i];
        }
        if (energy / static_cast<double>(span) < 1e-8) continue; // Silence carries no pitch.
        for (std::size_t lag = 1; lag <= lag_max; ++lag) {
            double sum = 0;
            for (std::size_t i = 0; i < window; ++i) {
                const double delta = static_cast<double>(mono[i]) - mono[i + lag];
                sum += delta * delta;
            }
            difference[lag] = sum;
        }
        // Cumulative mean normalized difference, then the first dip under the threshold.
        double running = 0;
        difference[0] = 1;
        for (std::size_t lag = 1; lag <= lag_max; ++lag) {
            running += difference[lag];
            difference[lag] = running > 0 ? difference[lag] * static_cast<double>(lag) / running : 1;
        }
        std::size_t chosen = 0;
        for (auto lag = lag_min; lag < lag_max; ++lag) {
            if (difference[lag] >= threshold) continue;
            while (lag + 1 < lag_max && difference[lag + 1] < difference[lag]) ++lag;
            chosen = lag;
            break;
        }
        if (chosen == 0) continue;
        // Parabolic interpolation refines the lag between samples.
        const auto a = difference[chosen - 1], b = difference[chosen], c = difference[chosen + 1];
        const auto curve = a - 2 * b + c;
        const auto refined = static_cast<double>(chosen) + (curve > 0 ? 0.5 * (a - c) / curve : 0.0);
        found.push_back({resource.rate / refined, 1 - b});
    }
    // At least half of the windows must agree that the region is pitched.
    if (found.size() * 2 < windows) return std::nullopt;
    std::ranges::sort(found, {}, &Pitch::frequency);
    auto median = found[found.size() / 2];
    // Confidence is the mean clarity over all windows, so unpitched windows lower it.
    double clarity = 0;
    for (const auto& pitch : found) clarity += pitch.confidence;
    median.confidence = clarity / windows;
    return median;
}

} // namespace kj::native::dsp
