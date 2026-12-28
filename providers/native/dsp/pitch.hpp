#pragma once

#include <kj/devices.hpp>

#include <algorithm>
#include <cmath>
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

struct PitchEstimate {
    double frequency, confidence;
    bool uncertain{};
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
    // At least half of the windows must agree on the same pitch (within half a semitone).
    if (found.size() * 2 < windows) return std::nullopt;
    std::ranges::sort(found, {}, &Pitch::frequency);
    auto median = found[found.size() / 2];
    std::size_t agreeing = 0;
    double clarity = 0;
    for (const auto& pitch : found) {
        if (std::abs(std::log2(pitch.frequency / median.frequency)) <= 0.5 / 12.0) {
            ++agreeing;
            clarity += pitch.confidence;
        }
    }
    if (agreeing * 2 < windows) return std::nullopt;
    // Confidence is the mean clarity over all windows, so unpitched or disagreeing windows lower it.
    median.confidence = clarity / windows;
    return median;
}

// Strict YIN first; when that fails (e.g. thick detuned unison sounds where beating pushes CMNDF above 0.15),
// falls back to averaged CMNDF and normalized autocorrelation (McLeod NSDF) across sounding windows.
// Noise and silence still return std::nullopt.
inline std::optional<PitchEstimate> detect_pitch_estimate(const ResolvedAudioAsset& resource, std::uint64_t begin,
                                                          std::uint64_t end) {
    if (const auto strict = detect_pitch(resource, begin, end))
        return PitchEstimate{strict->frequency, strict->confidence, false};

    constexpr std::size_t window = 2048, windows = 8;
    constexpr double lowest = 30, highest = 4000;
    const auto lag_max = std::min<std::size_t>(window, static_cast<std::size_t>(resource.rate / lowest));
    const auto lag_min = std::max<std::size_t>(2, static_cast<std::size_t>(resource.rate / highest));
    const auto span = window + lag_max + 1;
    if (end - begin < span || lag_min >= lag_max) return std::nullopt;

    std::vector<float> mono(span);
    std::vector<double> prefix_sq(span + 1), diff(lag_max + 1), cmndf_sum(lag_max + 1), nsdf_sum(lag_max + 1);
    std::size_t sounding = 0;

    for (std::size_t w = 0; w < windows; ++w) {
        const auto first = begin + (end - begin - span) * (2 * w + 1) / (2 * windows);
        double mean = 0;
        for (std::size_t i = 0; i < span; ++i) {
            float sum = 0;
            for (unsigned c = 0; c < resource.channels; ++c) sum += resource.samples[(first + i) * resource.channels + c];
            mono[i] = sum / static_cast<float>(resource.channels);
            mean += mono[i];
        }
        mean /= static_cast<double>(span);
        prefix_sq[0] = 0;
        for (std::size_t i = 0; i < span; ++i) {
            mono[i] -= static_cast<float>(mean);
            prefix_sq[i + 1] = prefix_sq[i] + static_cast<double>(mono[i]) * mono[i];
        }
        if (prefix_sq[span] / static_cast<double>(span) < 1e-8) continue;
        ++sounding;

        const double e0 = prefix_sq[window];
        double running = 0;
        for (std::size_t lag = 1; lag <= lag_max; ++lag) {
            double sum = 0;
            for (std::size_t i = 0; i < window; ++i) {
                const double delta = static_cast<double>(mono[i]) - mono[i + lag];
                sum += delta * delta;
            }
            diff[lag] = sum;
            running += sum;
            cmndf_sum[lag] += running > 0 ? sum * static_cast<double>(lag) / running : 1.0;
            const double denom = e0 + (prefix_sq[lag + window] - prefix_sq[lag]);
            nsdf_sum[lag] += denom > 0 ? 1.0 - sum / denom : 0.0;
        }
    }
    if (sounding == 0) return std::nullopt;

    const double inv = 1.0 / static_cast<double>(sounding);
    for (std::size_t lag = 1; lag <= lag_max; ++lag) {
        cmndf_sum[lag] *= inv;
        nsdf_sum[lag] *= inv;
    }

    // Require the averaged NSDF to cross zero before accepting a peak so low-pass / brown noise cannot lock onto lag 0.
    std::size_t search_start = lag_min;
    bool crossed_zero = false;
    for (std::size_t lag = 1; lag < lag_max; ++lag) {
        if (nsdf_sum[lag] <= 0.0) {
            crossed_zero = true;
            if (lag >= lag_min) {
                search_start = lag;
                break;
            }
        }
    }
    if (!crossed_zero) return std::nullopt;

    // Require stricter clarity when only one window sounded (prevents a brief noisy transient from passing).
    const double max_cmndf = sounding >= 2 ? 0.55 : 0.35;
    const double min_nsdf = sounding >= 2 ? 0.40 : 0.55;

    // Collect local maxima of NSDF (which correspond to dips of CMNDF) after the first zero-crossing.
    double best_nsdf = -1.0;
    double best_cmndf = 2.0;
    struct Peak {
        std::size_t lag;
        double cmndf, nsdf;
    };
    std::vector<Peak> peaks;
    for (auto lag = std::max(search_start, lag_min); lag < lag_max; ++lag) {
        if (nsdf_sum[lag] < min_nsdf || cmndf_sum[lag] > max_cmndf) continue;
        if (nsdf_sum[lag] >= nsdf_sum[lag - 1] && nsdf_sum[lag] >= nsdf_sum[lag + 1]) {
            peaks.push_back({lag, cmndf_sum[lag], nsdf_sum[lag]});
            best_nsdf = std::max(best_nsdf, nsdf_sum[lag]);
            best_cmndf = std::min(best_cmndf, cmndf_sum[lag]);
        }
    }
    if (peaks.empty()) return std::nullopt;

    // Pick the shortest-lag (highest fundamental) peak near the best correlation, avoiding octave-down subharmonics.
    std::size_t chosen = 0;
    for (const auto& peak : peaks) {
        if (peak.nsdf >= 0.85 * best_nsdf && peak.cmndf <= best_cmndf + 0.12) {
            chosen = peak.lag;
            break;
        }
    }
    if (chosen == 0) chosen = std::ranges::max_element(peaks, {}, &Peak::nsdf)->lag;

    const auto a = nsdf_sum[chosen - 1], b = nsdf_sum[chosen], c = nsdf_sum[chosen + 1];
    const auto curve = a - 2 * b + c;
    const auto refined = static_cast<double>(chosen) + (curve < 0 ? 0.5 * (a - c) / curve : 0.0);
    const double freq = resource.rate / refined;
    // Uncertain candidates always carry low confidence (< 0.50), scaled by clarity and sounding coverage.
    const double clarity = std::clamp(0.5 * (b + (1.0 - cmndf_sum[chosen])), 0.0, 1.0);
    const double coverage = static_cast<double>(sounding) / static_cast<double>(windows);
    const double confidence = std::clamp(0.45 * clarity * (0.5 + 0.5 * coverage), 0.05, 0.45);
    return PitchEstimate{freq, confidence, true};
}

} // namespace kj::native::dsp
