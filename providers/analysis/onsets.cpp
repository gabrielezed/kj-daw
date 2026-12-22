#include <kj/listening.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

namespace kj {
namespace {
// Third-octave-like bands: a kick under a bass and a hat over a pad each move only some of them.
constexpr std::array edges{30.0, 60.0, 100.0, 150.0, 200.0, 300.0, 400.0, 510.0, 630.0, 770.0, 920.0, 1080.0, 1270.0,
    1480.0, 1720.0, 2000.0, 2320.0, 2700.0, 3150.0, 3700.0, 4400.0, 5300.0, 6400.0, 7700.0, 9500.0, 12000.0, 15500.0};
constexpr std::size_t band_count = edges.size() - 1;
using Levels = std::array<double, band_count>;
constexpr double floor_level = 1e-3; // -60 dBFS: quieter changes do not count.
constexpr double threshold = 2.5;    // Mean band rise in dB over the local median.
constexpr std::size_t lag = 3;       // Frames between the compared spectra.

struct Onsets {
    unsigned rate;
    std::vector<std::uint64_t> frames;
};

// Log spectral flux: the mean rise of the band levels over three hops. A limiter holds the peak level, but a new
// attack still changes the spectrum.
class Detector final : public ListeningAccumulator {
    std::shared_ptr<Onsets> data = std::make_shared<Onsets>();
    unsigned channels;
    std::size_t size{256}, hop;
    std::uint64_t fed{};
    std::vector<double> window;
    std::vector<std::complex<double>> ring, bins; // Starts silent, so an attack on the first frame is found.
    std::array<Levels, lag> recent;
    std::vector<double> flux;

    void measure() {
        for (std::size_t i = 0; i < size; ++i) bins[i] = ring[(fed + i) % size] * window[i];
        listening_fft(bins);
        Levels power{};
        std::size_t band = 0, available = 0;
        for (std::size_t k = 1; k < size / 2; ++k) {
            const auto frequency = static_cast<double>(k) * data->rate / static_cast<double>(size);
            while (band < band_count && frequency >= edges[band + 1]) ++band;
            if (band == band_count) break;
            // Left and right travel as one complex signal; the mirrored bins together hold both powers.
            if (frequency >= edges[0]) power[band] += (std::norm(bins[k]) + std::norm(bins[size - k])) / 2;
        }
        const auto scale = 4.0 / static_cast<double>(size);
        const auto slot = flux.size() % lag;
        double rise = 0;
        for (std::size_t b = 0; b < band_count && edges[b] < data->rate / 2.0; ++b, ++available) {
            const auto level = 20 * std::log10(scale * std::sqrt(power[b] / channels) + floor_level);
            rise += std::max(0.0, level - recent[slot][b]);
            recent[slot][b] = level;
        }
        flux.push_back(rise / static_cast<double>(available));
    }
public:
    Detector(unsigned rate, unsigned count) : channels(count) {
        data->rate = rate;
        while (size < rate / 50) size *= 2; // At least 20 ms.
        hop = size / 4;
        window.resize(size);
        for (std::size_t i = 0; i < size; ++i)
            window[i] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(size));
        ring.resize(size);
        bins.resize(size);
        for (auto& levels : recent) levels.fill(20 * std::log10(floor_level));
    }
    void feed(std::span<const std::int16_t> pcm) override {
        for (std::size_t i = 0; i < pcm.size(); i += channels) {
            ring[fed % size] = {pcm[i] / 32768.0, channels == 2 ? pcm[i + 1] / 32768.0 : 0.0};
            if (++fed % hop == 0) measure();
        }
    }
    std::shared_ptr<const void> finish() override {
        std::vector<double> nearby;
        for (std::size_t i = 0; i < flux.size(); ++i) {
            const auto begin = i < 3 ? 0 : i - 3, end = std::min(i + 4, flux.size());
            if (flux[i] <= threshold || flux[i] < *std::max_element(flux.begin() + static_cast<std::ptrdiff_t>(begin),
                                                                    flux.begin() + static_cast<std::ptrdiff_t>(end))) continue;
            nearby.assign(flux.begin() + static_cast<std::ptrdiff_t>(i < 40 ? 0 : i - 40),
                          flux.begin() + static_cast<std::ptrdiff_t>(std::min(i + 20, flux.size())));
            const auto middle = nearby.begin() + static_cast<std::ptrdiff_t>(nearby.size() / 2);
            std::ranges::nth_element(nearby, middle);
            if (flux[i] <= threshold + *middle) continue;
            // The rise peaks once the attack has reached the middle of the newest frame.
            const auto last = (i + 1) * hop, back = size / 2 + hop;
            const auto at = static_cast<std::uint64_t>(last > back ? last - back : 0);
            if (data->frames.empty() || at - data->frames.back() >= data->rate / 25) data->frames.push_back(at);
        }
        return data;
    }
};

std::unique_ptr<ListeningAccumulator> begin_onsets(unsigned rate, unsigned channels) {
    return std::make_unique<Detector>(rate, channels);
}
std::vector<std::uint64_t> events_onsets(const void* prepared, FrameRange range, std::uint64_t) {
    const auto& onsets = static_cast<const Onsets*>(prepared)->frames;
    return {std::ranges::lower_bound(onsets, range.start), std::ranges::lower_bound(onsets, range.end)};
}
std::vector<Measure> measure_onsets(const void* prepared, FrameRange range, std::uint64_t total) {
    const auto found = events_onsets(prepared, range, total);
    const auto count = static_cast<double>(found.size());
    const auto seconds = static_cast<double>(range.end - range.start) / static_cast<const Onsets*>(prepared)->rate;
    return {{"count", count}, {"perSecond", seconds > 0 ? count / seconds : 0},
            {"firstFrame", found.empty() ? std::optional<double>{} : static_cast<double>(found.front())}};
}
constexpr MeasureInfo fields[]{
    {"count", "", "Estimated sound onsets in the range"},
    {"perSecond", "Hz", "Estimated onset count divided by range duration"},
    {"firstFrame", "frames", "First onset in this range from the start of the render, null for none"},
};
}
extern constexpr ListeningAnalyzer onsets_analyzer{
    "onsets", 1, "Attacks found by spectral change, at least 40 ms apart, also in dense or limited mixes. Simultaneous "
    "sounds count once, soft entries can be missed and positions are within 15 ms",
    fields, false, begin_onsets, measure_onsets, events_onsets};
}
