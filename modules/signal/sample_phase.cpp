#include <kj/sample_phase.hpp>

#include "sample_correlation.hpp"

#include <kj/spectrum.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <map>
#include <numbers>
#include <optional>

namespace kj {
namespace {

using sample_correlation::Accumulator;
using sample_correlation::fft;
using sample_correlation::window;
using sample_correlation::window_count;
using sample_correlation::window_size;

constexpr double stereo_cancel_ratio = 1e-6;
constexpr double pi = std::numbers::pi;

struct StereoMeter {
    double mid{}, channels{};
};

struct SummaryWindow {
    std::uint64_t start{};
    FrameRange clip{};
};

struct CurveWindow {
    std::int64_t start{};
    FrameRange clip{};
};

std::vector<CurveWindow> curve_windows(std::span<const FrameRange> intervals, std::int64_t shift, std::size_t size);

unsigned permille(double value) {
    return static_cast<unsigned>(std::lround(std::clamp(value, 0.0, 1.0) * 1000));
}

bool stereo_cancelled(bool stereo, const StereoMeter& meter) {
    return stereo && meter.channels > 0 && meter.mid <= stereo_cancel_ratio * meter.channels;
}

void fill_signal(const PlacedSignal& signal, std::uint64_t first, std::size_t size, FrameRange clip, std::span<double> out,
                 StereoMeter* meter) {
    std::fill(out.begin(), out.end(), 0.0);
    const auto window_end = first + size;
    for (const auto& piece : signal.pieces) {
        if (!piece.start && !piece.length) continue;
        const auto piece_end = piece.start + piece.length;
        const auto lo = std::max({first, piece.start, clip.start});
        const auto hi = std::min({window_end, piece_end, clip.end});
        if (lo >= hi) continue;
        const auto channels = static_cast<std::size_t>(piece.channels);
        const auto frames = piece.interleaved.size() / channels;
        for (auto frame = lo; frame < hi; ++frame) {
            const auto source = piece.source + (frame - piece.start);
            if (source >= frames) break;
            const auto base = static_cast<std::size_t>(source) * channels;
            double sum = 0;
            for (std::size_t channel = 0; channel < channels; ++channel)
                sum += piece.interleaved[base + channel];
            const auto value = sum / static_cast<double>(channels);
            out[static_cast<std::size_t>(frame - first)] = value;
            if (meter) {
                meter->mid += value * value;
                double squares = 0;
                for (std::size_t channel = 0; channel < channels; ++channel) {
                    const auto sample = static_cast<double>(piece.interleaved[base + channel]);
                    squares += sample * sample;
                }
                meter->channels += squares / static_cast<double>(channels);
            }
        }
    }
}

// The windows of compare_samples for one interval: identical formula so the shared correlation sees the same frames.
std::vector<SummaryWindow> summary_windows(std::span<const FrameRange> intervals, std::size_t size) {
    std::vector<FrameRange> valid;
    for (const auto& interval : intervals)
        if (interval.end > interval.start) valid.push_back(interval);
    std::vector<SummaryWindow> result;
    if (valid.empty()) return result;
    if (valid.size() == 1) {
        const auto start = valid.front().start, end = valid.front().end;
        const auto length = end - start;
        const auto count = window_count(length, size);
        for (std::uint64_t index = 0; index < count; ++index) {
            const auto first = start + (length > size ? (length - size) * index / std::max<std::uint64_t>(1, count - 1) : 0);
            result.push_back({first, {start, end}});
        }
        return result;
    }
    // Several disjoint intervals: split a bounded budget between them, at least one window each.
    struct Part {
        FrameRange range;
        std::uint64_t length{}, count{1};
        double remainder{};
    };
    std::vector<Part> parts;
    std::uint64_t total_length = 0;
    for (const auto& interval : valid) {
        if (parts.size() == sample_correlation::most_windows) break;
        const auto length = interval.end - interval.start;
        parts.push_back({interval, length, 1, 0});
        total_length += length;
    }
    const auto budget = sample_correlation::most_windows;
    if (parts.size() >= budget) {
        for (const auto& part : parts)
            if (result.size() < budget) result.push_back({part.range.start, part.range});
        return result;
    }
    std::uint64_t used = parts.size();
    const auto extra = budget - used;
    for (auto& part : parts) {
        const auto share = static_cast<double>(extra) * static_cast<double>(part.length) / static_cast<double>(total_length);
        const auto whole = static_cast<std::uint64_t>(std::floor(share));
        part.count += whole;
        part.remainder = share - static_cast<double>(whole);
    }
    used = 0;
    for (const auto& part : parts) used += part.count;
    std::vector<std::size_t> order(parts.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return parts[a].remainder > parts[b].remainder; });
    for (std::size_t i = 0; used < budget && i < order.size(); ++i, ++used) ++parts[order[i]].count;
    for (const auto& part : parts) {
        const auto length = part.length;
        for (std::uint64_t index = 0; index < part.count; ++index) {
            const auto first = part.range.start +
                               (length > size ? (length - size) * index / std::max<std::uint64_t>(1, part.count - 1) : 0);
            result.push_back({first, part.range});
        }
    }
    return result;
}

PhaseSummary summarize(const SamplePair& found, const PlacedSignal& first, const PlacedSignal& second,
                       const StereoMeter& first_meter, const StereoMeter& second_meter, std::size_t windows) {
    PhaseSummary result;
    result.delay_frames = found.delay;
    result.inverted = found.inverted;
    result.heard_inverted = (found.inverted != first.inverted) != second.inverted;
    result.strength = found.strength;
    result.clarity = found.clarity;
    result.windows = windows;
    result.first_stereo_cancels = stereo_cancelled(first.stereo(), first_meter);
    result.second_stereo_cancels = stereo_cancelled(second.stereo(), second_meter);
    result.clear = permille(found.strength) >= 200 && permille(found.clarity) >= 100 && !result.first_stereo_cancels &&
                   !result.second_stereo_cancels;
    return result;
}

std::vector<std::pair<double, double>> band_edges(unsigned rate) {
    constexpr double edge = 1.1220184543019633; // 10^0.05
    std::vector<std::pair<double, double>> result;
    result.reserve(third_octave_count);
    for (std::size_t i = 0; i < third_octave_count; ++i) {
        const auto center = 1000.0 * std::pow(10.0, (static_cast<double>(i) - 17.0) / 10.0);
        const auto low = center / edge;
        const auto high = std::min(center * edge, static_cast<double>(rate) / 2.0);
        result.emplace_back(low, std::max(low, high));
    }
    return result;
}

double to_db(double ratio) {
    return std::max(sample_phase_db_floor, 10.0 * std::log10(std::max(ratio, 1e-12)));
}

// Window starts for the curve, aligned by `shift` samples so both windows hold the same musical moments.
std::vector<CurveWindow> curve_windows(std::span<const FrameRange> intervals, std::int64_t shift, std::size_t size) {
    struct Part {
        FrameRange interval;
        std::int64_t low{}, high{}; // Lowest and highest valid window starts.
        std::uint64_t length{}, count{1};
        double remainder{};
    };
    std::vector<Part> parts;
    for (const auto& interval : intervals) {
        if (interval.end <= interval.start) continue;
        const auto start = static_cast<std::int64_t>(interval.start), end = static_cast<std::int64_t>(interval.end);
        const auto width = static_cast<std::int64_t>(size);
        const auto low = start + (shift < 0 ? -shift : 0);
        const auto high = end - width - (shift > 0 ? shift : 0);
        if (high < low) continue;
        const auto length = static_cast<std::uint64_t>(high - low) + static_cast<std::uint64_t>(size);
        const auto count = std::clamp<std::uint64_t>(length / size, 1, sample_phase_max_curve_windows);
        parts.push_back({interval, low, high, length, count, 0.0});
    }
    std::vector<CurveWindow> result;
    if (parts.empty()) return result;
    auto total = std::uint64_t{0};
    for (const auto& part : parts) total += part.count;
    if (parts.size() >= sample_phase_max_curve_windows) {
        parts.resize(sample_phase_max_curve_windows);
        for (auto& part : parts) part.count = 1;
    } else if (total > sample_phase_max_curve_windows) {
        const auto extra = static_cast<double>(sample_phase_max_curve_windows - parts.size());
        double total_length = 0;
        for (const auto& part : parts) total_length += static_cast<double>(part.length);
        std::uint64_t used = parts.size();
        for (auto& part : parts) {
            const auto share = extra * static_cast<double>(part.length) / total_length;
            const auto whole = static_cast<std::uint64_t>(std::floor(share));
            part.count = 1 + whole;
            part.remainder = share - static_cast<double>(whole);
            used += whole;
        }
        std::vector<std::size_t> order(parts.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::ranges::sort(order, [&](std::size_t a, std::size_t b) { return parts[a].remainder > parts[b].remainder; });
        for (std::size_t i = 0; used < sample_phase_max_curve_windows && i < order.size(); ++i, ++used)
            ++parts[order[i]].count;
    }
    for (const auto& part : parts) {
        for (std::uint64_t index = 0; index < part.count; ++index) {
            const auto start = part.count == 1
                                   ? part.low + (part.high - part.low) / 2
                                   : part.low + (part.high - part.low) * static_cast<std::int64_t>(index) /
                                                     static_cast<std::int64_t>(part.count - 1);
            result.push_back({start, part.interval});
        }
    }
    return result;
}

std::complex<double> rotate(double cycles, double samples) {
    const auto angle = 2.0 * pi * cycles * samples;
    return {std::cos(angle), std::sin(angle)};
}

void compute_track_spectrum(const PlacedSignal& signal, std::uint64_t first, std::size_t size, FrameRange clip,
                            std::span<const double> hann, std::vector<std::complex<double>>& spectrum,
                            std::span<double> samples, StereoMeter* meter) {
    fill_signal(signal, first, size, clip, samples, meter);
    std::vector<std::complex<double>> work(size);
    for (std::size_t i = 0; i < size; ++i) work[i] = {hann[i] * samples[i], 0.0};
    fft(work);
    spectrum.assign(size / 2, {});
    for (std::size_t bin = 0; bin < size / 2; ++bin) {
        const auto up = work[bin];
        const auto down = std::conj(work[(size - bin) % size]);
        spectrum[bin] = 0.5 * (up + down);
    }
}

void fill_summary_bands(PhaseSummary& summary, const Accumulator& accumulator, unsigned rate, std::size_t windows,
                        double window_squares, bool track_sign) {
    const auto edges = band_edges(rate);
    summary.bands.clear();
    summary.bands.resize(edges.size());
    for (std::size_t i = 0; i < edges.size(); ++i) {
        summary.bands[i].low = edges[i].first;
        summary.bands[i].high = edges[i].second;
    }
    summary.has_sum = false;
    summary.sum_db = sample_phase_db_floor;
    const auto size = accumulator.size;
    const auto bins = size / 2;
    if (!bins || accumulator.power_a.empty() || accumulator.power_b.empty() || windows == 0 || window_squares <= 0) return;
    const auto df = static_cast<double>(rate) / static_cast<double>(size);
    const auto power_scale = 1.0 / (static_cast<double>(windows) * window_squares);
    double total_a = 0, total_b = 0;
    for (std::size_t bin = 4; bin < bins; ++bin) {
        total_a += accumulator.power_a[bin] * power_scale;
        total_b += accumulator.power_b[bin] * power_scale;
    }
    const bool coherence_available = windows >= sample_phase_min_curve_windows;
    const auto now_sign = track_sign ? -1.0 : 1.0;
    const auto correction_sign = summary.heard_inverted ? -1.0 : 1.0;
    double overall_num = 0, overall_den = 0;
    for (auto& out : summary.bands) {
        if (out.high <= out.low) continue;
        double weight_den = 0, now_num = 0, corr_num = 0;
        double band_a = 0, band_b = 0;
        double coherence_weight = 0, coherence_sum = 0;
        bool has_bins = false;
        const auto first_bin = std::max<std::size_t>(4, static_cast<std::size_t>(std::floor(out.low / df - 0.5)));
        for (auto bin = first_bin; bin < bins; ++bin) {
            const auto low = (static_cast<double>(bin) - 0.5) * df, high = low + df;
            if (low >= out.high) break;
            const auto weight = std::max(0.0, std::min(high, out.high) - std::max(low, out.low)) / df;
            if (weight <= 0) continue;
            has_bins = true;
            const auto pa = accumulator.power_a[bin], pb = accumulator.power_b[bin];
            const auto sum = pa + pb;
            band_a += weight * pa;
            band_b += weight * pb;
            if (sum <= 0) continue;
            const auto cyc = static_cast<double>(bin) / static_cast<double>(size);
            const auto now_ratio = std::max(1e-12, (sum + 2.0 * now_sign * accumulator.cross[bin].real()) / sum);
            const auto corrected_cross = correction_sign * now_sign * accumulator.cross[bin] * rotate(cyc, summary.delay_frames);
            const auto corr_ratio = std::max(1e-12, (sum + 2.0 * corrected_cross.real()) / sum);
            weight_den += weight * sum;
            now_num += weight * sum * now_ratio;
            corr_num += weight * sum * corr_ratio;
            if (pa > 0 && pb > 0) {
                const auto bin_coherence = std::clamp(std::norm(accumulator.cross[bin]) / (pa * pb), 0.0, 1.0);
                coherence_weight += weight * sum;
                coherence_sum += weight * sum * bin_coherence;
            }
        }
        if (!has_bins || weight_den <= 0) continue;
        out.now_db = to_db(now_num / weight_den);
        out.corrected_db = to_db(corr_num / weight_den);
        out.coherence = coherence_weight > 0 ? coherence_sum / coherence_weight : 0;
        const auto normal_a = band_a * power_scale, normal_b = band_b * power_scale;
        out.assessable = coherence_available && total_a >= sample_phase_energy_floor &&
                         total_b >= sample_phase_energy_floor && out.high - out.low >= df &&
                         normal_a >= std::max(sample_phase_band_energy_fraction * total_a, sample_phase_energy_floor) &&
                         normal_b >= std::max(sample_phase_band_energy_fraction * total_b, sample_phase_energy_floor) &&
                         out.coherence >= sample_phase_min_coherence;
        if (out.assessable) {
            overall_num += now_num;
            overall_den += weight_den;
        }
    }
    if (overall_den > 0) {
        summary.has_sum = true;
        summary.sum_db = to_db(overall_num / overall_den);
    }
}

} // namespace

bool PlacedSignal::stereo() const noexcept {
    for (const auto& piece : pieces)
        if (piece.channels > 1) return true;
    return false;
}

PhaseSummary measure_phase_summary(const PlacedSignal& first, const PlacedSignal& second, unsigned rate,
                                   std::span<const FrameRange> intervals, std::stop_token stop) {
    const auto size = window_size(rate);
    const auto hann = window(size);
    const auto windows = summary_windows(intervals, size);
    double window_squares = 0;
    for (const auto value : hann) window_squares += value * value;
    Accumulator accumulator(size, true);
    StereoMeter first_meter, second_meter;
    std::vector<double> first_samples(size), second_samples(size);
    std::vector<std::complex<double>> both(size);
    for (const auto& entry : windows) {
        check_audio_stop(stop);
        fill_signal(first, entry.start, size, entry.clip, first_samples, &first_meter);
        fill_signal(second, entry.start, size, entry.clip, second_samples, &second_meter);
        for (std::size_t i = 0; i < size; ++i)
            both[i] = {hann[i] * first_samples[i], hann[i] * second_samples[i]};
        accumulator.add_packed(both);
    }
    auto result = summarize(accumulator.finish(0.0, static_cast<double>(rate)), first, second, first_meter, second_meter,
                            windows.size());
    fill_summary_bands(result, accumulator, rate, windows.size(), window_squares, first.inverted != second.inverted);
    return result;
}

PhaseCurve measure_phase_curve(const PlacedSignal& first, const PlacedSignal& second, unsigned rate,
                               std::span<const FrameRange> intervals, const PhaseSummary& summary, std::stop_token stop,
                               const std::function<void(double)>& progress) {
    const auto size = window_size(rate);
    const auto hann = window(size);
    double window_squares = 0;
    for (const auto value : hann) window_squares += value * value;
    const auto edges = band_edges(rate);
    PhaseCurve result;
    result.bands.resize(edges.size());
    for (std::size_t i = 0; i < edges.size(); ++i) {
        result.bands[i].low = edges[i].first;
        result.bands[i].high = edges[i].second;
    }
    result.window_seconds = static_cast<double>(size) / static_cast<double>(rate);
    result.resolution_hz = static_cast<double>(rate) / static_cast<double>(size);
    if (summary.first_stereo_cancels || summary.second_stereo_cancels) return result;
    const auto shift = static_cast<std::int64_t>(std::llround(summary.delay_frames));
    const auto residual = summary.delay_frames - static_cast<double>(shift);
    const auto windows = curve_windows(intervals, shift, size);
    if (windows.empty()) return result;
    const auto bins = size / 2;
    std::vector<double> pa(bins), pb(bins);
    std::vector<std::complex<double>> cross(bins);
    std::vector<double> first_samples(size), second_samples(size);
    std::vector<std::complex<double>> both(size);
    for (const auto& entry : windows) {
        check_audio_stop(stop);
        const auto start = static_cast<std::uint64_t>(entry.start);
        const auto shifted = static_cast<std::uint64_t>(entry.start + shift);
        fill_signal(first, start, size, entry.clip, first_samples, nullptr);
        fill_signal(second, shifted, size, entry.clip, second_samples, nullptr);
        for (std::size_t i = 0; i < size; ++i)
            both[i] = {hann[i] * first_samples[i], hann[i] * second_samples[i]};
        fft(both);
        for (std::size_t bin = 4; bin < bins; ++bin) {
            const auto up = both[bin], down = std::conj(both[size - bin]);
            const auto of_a = 0.5 * (up + down);
            const auto of_b = std::complex<double>(0.0, -0.5) * (up - down);
            pa[bin] += std::norm(of_a);
            pb[bin] += std::norm(of_b);
            cross[bin] += of_b * std::conj(of_a);
        }
        ++result.windows;
        if (progress) progress(static_cast<double>(result.windows) / static_cast<double>(windows.size()));
    }
    result.coherence_available = result.windows >= sample_phase_min_curve_windows;
    const auto power_scale = 1.0 / (static_cast<double>(result.windows) * window_squares);
    double total_a = 0, total_b = 0;
    for (std::size_t bin = 4; bin < bins; ++bin) {
        total_a += pa[bin] * power_scale;
        total_b += pb[bin] * power_scale;
    }
    const auto track_sign = first.inverted != second.inverted ? -1.0 : 1.0;
    const auto correct_sign = summary.heard_inverted ? -1.0 : 1.0;
    std::vector<double> denom(bins), now_ratio(bins, 1.0), corr_ratio(bins, 1.0), coherence(bins);
    for (std::size_t bin = 4; bin < bins; ++bin) {
        const auto sum = pa[bin] + pb[bin];
        denom[bin] = sum;
        if (sum <= 0) continue;
        const auto cycles = static_cast<double>(bin) / static_cast<double>(size);
        const auto aligned = cross[bin] * rotate(cycles, residual);
        const auto tracked = track_sign * aligned;
        const auto now = tracked * rotate(cycles, -summary.delay_frames);
        const auto corrected = correct_sign * tracked;
        now_ratio[bin] = std::max(1e-12, (sum + 2.0 * now.real()) / sum);
        corr_ratio[bin] = std::max(1e-12, (sum + 2.0 * corrected.real()) / sum);
        if (pa[bin] > 0 && pb[bin] > 0)
            coherence[bin] = std::clamp(std::norm(aligned) / (pa[bin] * pb[bin]), 0.0, 1.0);
    }
    const auto df = result.resolution_hz;
    for (std::size_t band = 0; band < result.bands.size(); ++band) {
        auto& out = result.bands[band];
        if (out.high <= out.low) continue;
        double weight_den = 0, now_num = 0, corr_num = 0;
        double band_a = 0, band_b = 0;
        double min_now = sample_phase_db_floor, min_corr = sample_phase_db_floor;
        bool has_min_now = false, has_min_corr = false;
        double coherence_weight = 0, coherence_sum = 0;
        bool has_bins = false;
        const auto first_bin = std::max<std::size_t>(4, static_cast<std::size_t>(std::floor(out.low / df - 0.5)));
        for (auto bin = first_bin; bin < bins; ++bin) {
            const auto low = (static_cast<double>(bin) - 0.5) * df, high = low + df;
            if (low >= out.high) break;
            const auto weight = std::max(0.0, std::min(high, out.high) - std::max(low, out.low)) / df;
            if (weight <= 0) continue;
            has_bins = true;
            band_a += weight * pa[bin];
            band_b += weight * pb[bin];
            weight_den += weight * denom[bin];
            now_num += weight * denom[bin] * now_ratio[bin];
            corr_num += weight * denom[bin] * corr_ratio[bin];
            if (denom[bin] > 0) {
                const auto now_db = to_db(now_ratio[bin]);
                const auto corr_db = to_db(corr_ratio[bin]);
                if (!has_min_now || now_db < min_now) min_now = now_db, has_min_now = true;
                if (!has_min_corr || corr_db < min_corr) min_corr = corr_db, has_min_corr = true;
                coherence_weight += weight * denom[bin];
                coherence_sum += weight * denom[bin] * coherence[bin];
            }
        }
        if (!has_bins || weight_den <= 0) continue;
        out.now_db = to_db(now_num / weight_den);
        out.corrected_db = to_db(corr_num / weight_den);
        out.now_min_db = has_min_now ? min_now : sample_phase_db_floor;
        out.corrected_min_db = has_min_corr ? min_corr : sample_phase_db_floor;
        out.coherence = coherence_weight > 0 ? coherence_sum / coherence_weight : 0;
        const auto normal_a = band_a * power_scale, normal_b = band_b * power_scale;
        // A band narrower than one FFT bin cannot be judged at this resolution.
        out.assessable = result.coherence_available && total_a >= sample_phase_energy_floor &&
                         total_b >= sample_phase_energy_floor && out.high - out.low >= df &&
                         normal_a >= std::max(sample_phase_band_energy_fraction * total_a, sample_phase_energy_floor) &&
                         normal_b >= std::max(sample_phase_band_energy_fraction * total_b, sample_phase_energy_floor) &&
                         out.coherence >= sample_phase_min_coherence;
    }
    return result;
}

std::vector<PhaseSummary> measure_phase_summaries(std::span<const PlacedSignal> signals, unsigned rate,
                                                  std::span<const PhasePairPlan> pairs, std::stop_token stop,
                                                  const std::function<void(double)>& progress) {
    std::vector<PhaseSummary> results(pairs.size());
    for (const auto& plan : pairs)
        if (plan.first >= signals.size() || plan.second >= signals.size())
            throw Error(ErrorCode::invalid, "A pair names a signal that does not exist");
    const auto size = window_size(rate);
    const auto hann = window(size);
    double window_squares = 0;
    for (const auto value : hann) window_squares += value * value;
    struct Shared {
        std::optional<Accumulator> accumulator;
        std::size_t windows{};
        StereoMeter first_meter, second_meter;
    };
    struct WindowKey {
        std::uint64_t start{};
        FrameRange clip{};
        bool operator<(const WindowKey& other) const {
            if (start != other.start) return start < other.start;
            if (clip.start != other.clip.start) return clip.start < other.clip.start;
            return clip.end < other.clip.end;
        }
    };
    std::vector<Shared> shared(pairs.size());
    std::map<WindowKey, std::vector<std::size_t>> starts;
    for (std::size_t index = 0; index < pairs.size(); ++index) {
        const auto& plan = pairs[index];
        shared[index].accumulator.emplace(size, true);
        for (const auto& entry : summary_windows(plan.intervals, size))
            starts[{entry.start, entry.clip}].push_back(index);
    }
    std::vector<double> samples(size);
    std::vector<bool> used(signals.size());
    std::vector<std::vector<std::complex<double>>> spectra(signals.size());
    const auto total_starts = starts.size();
    std::size_t processed = 0;
    for (const auto& [key, indices] : starts) {
        check_audio_stop(stop);
        std::fill(used.begin(), used.end(), false);
        for (const auto index : indices) {
            used[pairs[index].first] = true;
            used[pairs[index].second] = true;
        }
        std::vector<StereoMeter> window_meters(signals.size());
        for (std::size_t signal = 0; signal < signals.size(); ++signal) {
            if (!used[signal]) continue;
            check_audio_stop(stop);
            compute_track_spectrum(signals[signal], key.start, size, key.clip, hann, spectra[signal], samples,
                                   &window_meters[signal]);
        }
        for (const auto index : indices) {
            check_audio_stop(stop);
            const auto& plan = pairs[index];
            shared[index].accumulator->add_spectra(spectra[plan.first], spectra[plan.second]);
            shared[index].first_meter.mid += window_meters[plan.first].mid;
            shared[index].first_meter.channels += window_meters[plan.first].channels;
            shared[index].second_meter.mid += window_meters[plan.second].mid;
            shared[index].second_meter.channels += window_meters[plan.second].channels;
            ++shared[index].windows;
        }
        ++processed;
        if (progress) progress(static_cast<double>(processed) / static_cast<double>(total_starts));
    }
    for (std::size_t index = 0; index < pairs.size(); ++index) {
        const auto& plan = pairs[index];
        auto& acc = *shared[index].accumulator;
        auto summary = summarize(acc.finish(0.0, static_cast<double>(rate)), signals[plan.first], signals[plan.second],
                                 shared[index].first_meter, shared[index].second_meter, shared[index].windows);
        fill_summary_bands(summary, acc, rate, shared[index].windows, window_squares,
                           signals[plan.first].inverted != signals[plan.second].inverted);
        results[index] = std::move(summary);
    }
    if (progress) progress(1.0);
    return results;
}

} // namespace kj
