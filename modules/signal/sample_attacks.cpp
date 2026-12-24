#include "sample_music.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace kj {

using namespace sample;

namespace {

// Roughly third-octave bands, so that a hat over a ringing cymbal or a kick under a bass still moves some of them.
constexpr double lowest_hz = 40, bands_per_octave = 3;
constexpr double hop = 0.005, frame = 0.023; // Seconds
constexpr std::size_t lag = 3;               // Hops between the compared spectra
constexpr double nearest = 0.030;            // Seconds between two cuts
// A rise of this many dB over its surroundings, averaged over the bands, is the least and the most that counts.
constexpr double most_sensitive = 0.8, least_sensitive = 12.5;

struct Peak {
    double seconds, rise;
};

// Peaks of the mean rise of the band levels over the last three hops, above the median of their surroundings. The
// levels are logarithmic, so a hit counts for how much it stands out and not for how loud the recording is.
std::vector<Peak> peaks(const Signal& signal, std::stop_token stop) {
    std::size_t size = 256;
    while (static_cast<double>(size) < signal.rate * frame) size *= 2;
    const auto window = hann(size);
    const auto count = static_cast<std::size_t>(static_cast<double>(signal.size()) / signal.rate / hop) + 1;
    const auto bin_hz = signal.rate / static_cast<double>(size);
    std::vector<std::size_t> edges;
    for (auto hz = lowest_hz; hz < signal.rate / 2; hz *= std::exp2(1 / bands_per_octave)) {
        const auto bin = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(hz / bin_hz)));
        if (edges.empty() || bin > edges.back()) edges.push_back(bin);
    }
    edges.push_back(size / 2);
    const auto bands = edges.size() - 1;
    std::vector<std::vector<double>> powers(count, std::vector<double>(bands));
    std::vector<std::complex<double>> spectrum(size);
    double loudest = 0;
    for (std::size_t f = 0; f < count; ++f) {
        if (f % 64 == 0) check_audio_stop(stop);
        const auto first = static_cast<std::ptrdiff_t>(static_cast<double>(f) * hop * signal.rate) - static_cast<std::ptrdiff_t>(size / 2);
        for (std::size_t i = 0; i < size; ++i) {
            // Mirrored past the end, where a sound that stops in the middle of a wave would look like a click.
            const auto at = first + static_cast<std::ptrdiff_t>(i);
            spectrum[i] = window[i] * signal.at(at < signal.size() ? at : 2 * signal.size() - 1 - at);
        }
        signal_fft(spectrum);
        for (std::size_t b = 0; b < bands; ++b) {
            for (auto bin = edges[b]; bin < edges[b + 1]; ++bin) powers[f][b] += std::norm(spectrum[bin]);
            loudest = std::max(loudest, powers[f][b]);
        }
    }
    if (!(loudest > 0)) return {};
    // What lies 60 dB under the loudest band is background: its changes are not hits.
    const auto floor = loudest * 1e-6;
    std::vector<double> rises(count);
    for (std::size_t f = 0; f < count; ++f)
        for (std::size_t b = 0; b < bands; ++b) {
            const auto before = f < lag ? 0 : powers[f - lag][b];
            rises[f] += std::max(0.0, decibels(powers[f][b] + floor) - decibels(before + floor)) / static_cast<double>(bands);
        }
    std::vector<Peak> result;
    std::vector<double> around;
    const auto near = [&](std::size_t f, std::size_t back, std::size_t ahead) {
        const auto first = f > back ? f - back : 0;
        return std::span(rises).subspan(first, std::min(count, f + ahead + 1) - first);
    };
    for (std::size_t f = 0; f < count; ++f) {
        if (rises[f] <= 0 || rises[f] < std::ranges::max(near(f, 3, 3)) || (f && rises[f] == rises[f - 1])) continue;
        const auto surroundings = near(f, 40, 20);
        around.assign(surroundings.begin(), surroundings.end());
        const auto middle = around.begin() + static_cast<std::ptrdiff_t>(around.size() / 2);
        std::ranges::nth_element(around, middle);
        result.push_back({static_cast<double>(f) * hop, rises[f] - *middle});
    }
    return result;
}

// The last moment before the sound near `seconds` rises, moved back to a zero crossing when one is close. It follows
// the energy, where a kick stands out, and the energy of the slope, where a hat does over the waves of a decaying bass.
std::ptrdiff_t onset(const Signal& signal, double seconds) {
    const auto width = std::max<std::ptrdiff_t>(1, std::lround(0.001 * signal.rate));
    const auto center = static_cast<std::ptrdiff_t>(std::lround(seconds * signal.rate));
    const auto first = std::max<std::ptrdiff_t>(0, center - 21 * width), last = std::min(signal.size(), center + 9 * width);
    std::array<std::vector<double>, 2> energies;
    for (auto at = first; at + width <= last; at += width) {
        std::array<double, 2> sums{};
        for (auto i = at; i < at + width; ++i) {
            const double value = signal.at(i), slope = value - signal.at(i - 1);
            sums[0] += value * value;
            sums[1] += slope * slope;
        }
        for (std::size_t kind = 0; kind < sums.size(); ++kind) energies[kind].push_back(sums[kind]);
    }
    const auto steps = energies[0].size();
    if (steps == 0) return std::clamp<std::ptrdiff_t>(center, 0, signal.size());
    // The steepest step: the 4 ms after a point against the 4 ms before it.
    constexpr std::size_t reach = 4;
    std::vector<double> growth(steps);
    for (auto& energy : energies) {
        const auto highest = *std::ranges::max_element(energy);
        if (!(highest > 0)) continue;
        for (auto& value : energy) value /= highest;
        for (std::size_t i = first == 0 ? 0 : reach; i < steps; ++i) {
            double before = 0, after = 0;
            for (std::size_t n = 1; n <= reach; ++n) before += i >= n ? energy[i - n] : 0; // Nothing sounds before the range.
            for (std::size_t n = 0; n < reach; ++n) after += i + n < steps ? energy[i + n] : 0;
            growth[i] += std::max(0.0, after - before) / (before + 0.4);
        }
    }
    auto best = static_cast<std::size_t>(std::ranges::max_element(growth) - growth.begin());
    // A slower attack began a little earlier.
    const auto level = [&](std::size_t i) { return energies[0][i] + energies[1][i]; };
    while (best > 0 && level(best - 1) < level(best) && level(best - 1) > 0.02) --best;
    const auto start = first + static_cast<std::ptrdiff_t>(best) * width;
    for (auto at = start; at > std::max<std::ptrdiff_t>(0, start - 2 * width); --at)
        if ((signal.at(at - 1) < 0) != (signal.at(at) < 0)) return at;
    return start;
}

} // namespace

std::vector<SampleCut> detect_sample_attacks(const SampleView& view, std::stop_token stop) {
    const auto signal = prepare(view, stop);
    auto found = peaks(signal, stop);
    std::ranges::stable_sort(found, std::ranges::greater{}, &Peak::rise);
    // The stronger of two close hits stays. It does not depend on how many the caller keeps, so asking for more never
    // loses one.
    std::vector<SampleCut> result;
    const auto gap = static_cast<std::uint64_t>(nearest * signal.source_rate);
    for (const auto& peak : found) {
        const auto strength = 100 * std::log(peak.rise / most_sensitive) / std::log(least_sensitive / most_sensitive);
        if (!(peak.rise >= most_sensitive)) break;
        const auto at = signal.source_frame(static_cast<double>(onset(signal, peak.seconds)) / signal.rate);
        if (at + gap > signal.end) continue; // No room for a slice.
        if (std::ranges::any_of(result, [&](const auto& cut) { return (cut.frame > at ? cut.frame - at : at - cut.frame) < gap; })) continue;
        result.push_back({at, SampleCutKind::note, std::min(100.0, strength)});
    }
    std::ranges::sort(result, {}, &SampleCut::frame);
    return result;
}

} // namespace kj
