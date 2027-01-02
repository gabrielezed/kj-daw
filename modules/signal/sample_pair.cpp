#include <kj/sample_pair.hpp>

#include "sample_correlation.hpp"
#include "sample_signal.hpp"

#include <algorithm>
#include <bit>

namespace kj {
void signal_fft(std::vector<std::complex<double>>&);

namespace sample_correlation {

std::size_t window_size(unsigned rate) noexcept {
    return std::bit_ceil(static_cast<std::size_t>(rate / 8)); // 8192 frames at 48 kHz.
}
std::size_t window_count(std::uint64_t frames, std::size_t window) noexcept {
    return std::clamp<std::uint64_t>(2 * frames / window, 1, most_windows);
}
std::vector<double> window(std::size_t size) { return sample::hann(size); }
void fft(std::vector<std::complex<double>>& values) { signal_fft(values); }

Accumulator::Accumulator(std::size_t window, bool keep_power) : cross(window / 2), size(window) {
    if (keep_power) {
        power_a.assign(window / 2, 0.0);
        power_b.assign(window / 2, 0.0);
    }
}

void Accumulator::add_packed(std::vector<std::complex<double>>& both) {
    fft(both);
    for (std::size_t bin = 4; bin < size / 2; ++bin) { // Below 24 Hz there is only rumble.
        const auto up = both[bin], down = std::conj(both[size - bin]);
        const auto of_a = 0.5 * (up + down);
        const auto of_b = std::complex<double>(0, -0.5) * (up - down);
        cross[bin] += of_b * std::conj(of_a);
        const auto norm_a = std::norm(of_a), norm_b = std::norm(of_b);
        energy_a += norm_a;
        energy_b += norm_b;
        if (!power_a.empty()) {
            power_a[bin] += norm_a;
            power_b[bin] += norm_b;
        }
    }
}

void Accumulator::add_spectra(const std::vector<std::complex<double>>& a, const std::vector<std::complex<double>>& b) {
    for (std::size_t bin = 4; bin < size / 2; ++bin) {
        cross[bin] += b[bin] * std::conj(a[bin]);
        const auto norm_a = std::norm(a[bin]), norm_b = std::norm(b[bin]);
        energy_a += norm_a;
        energy_b += norm_b;
        if (!power_a.empty()) {
            power_a[bin] += norm_a;
            power_b[bin] += norm_b;
        }
    }
}

SamplePair Accumulator::finish(double offset, double rate, double reach_seconds) const {
    SamplePair result{offset};
    // Sharing a transform leaves a trace of one recording in the other, far below what a file can hold.
    if (std::min(energy_a, energy_b) <= 1e-18 * std::max(energy_a, energy_b)) return result;
    std::vector<std::complex<double>> lags(size * fine);
    for (std::size_t bin = 0; bin < cross.size(); ++bin) lags[bin] = std::conj(cross[bin]);
    fft(lags);
    const auto reach = static_cast<std::ptrdiff_t>(rate * reach_seconds * fine);
    double best = 0, highest = 0, lowest = 0;
    std::ptrdiff_t place = 0;
    for (auto lag = -reach; lag <= reach; ++lag) {
        const auto value = lags[static_cast<std::size_t>(lag < 0 ? lag + static_cast<std::ptrdiff_t>(lags.size()) : lag)].real();
        highest = std::max(highest, value);
        lowest = std::min(lowest, value);
        if (std::abs(value) > std::abs(best)) best = value, place = lag;
    }
    result.delay += static_cast<double>(place) / fine;
    result.inverted = best < 0;
    result.strength = std::min(1.0, std::abs(best) / std::sqrt(energy_a * energy_b));
    if (best != 0) result.clarity = 1 - (best < 0 ? highest : -lowest) / std::abs(best);
    return result;
}

} // namespace sample_correlation

SamplePair compare_samples(const SampleView& a, const SampleView& b, double shift) {
    check_sample_range(a.range, a.interleaved.size() / a.channels, a.rate);
    if (a.rate != b.rate) throw Error(ErrorCode::invalid, "The two recordings need the same sample rate");
    const auto size = sample_correlation::window_size(a.rate);
    const auto window = sample_correlation::window(size);
    const auto offset = static_cast<std::int64_t>(std::llround(shift));
    const auto mono = [](const SampleView& view, std::int64_t frame) {
        const auto frames = static_cast<std::int64_t>(view.interleaved.size() / view.channels);
        if (frame < 0 || frame >= frames) return 0.0;
        double sum = 0;
        for (unsigned side = 0; side < view.channels; ++side)
            sum += view.interleaved[static_cast<std::size_t>(frame) * view.channels + side];
        return sum / view.channels;
    };
    const auto length = a.range.end - a.range.start;
    const auto count = sample_correlation::window_count(length, size);
    sample_correlation::Accumulator accumulator(size);
    std::vector<std::complex<double>> both(size);
    for (std::uint64_t index = 0; index < count; ++index) {
        const auto first = static_cast<std::int64_t>(a.range.start + (length > size ? (length - size) * index / std::max<std::uint64_t>(1, count - 1) : 0));
        // Both recordings travel in one transform, as its real and imaginary part.
        for (std::size_t i = 0; i < size; ++i) {
            const auto frame = first + static_cast<std::int64_t>(i);
            both[i] = {window[i] * mono(a, frame), window[i] * mono(b, frame + offset)};
        }
        accumulator.add_packed(both);
    }
    return accumulator.finish(static_cast<double>(offset), a.rate);
}

} // namespace kj
