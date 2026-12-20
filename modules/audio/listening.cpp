#include <kj/listening.hpp>
#include <kj/timing.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <iomanip>
#include <numbers>
#include <ostream>

namespace kj {
namespace {

double linear(std::int16_t sample) { return static_cast<double>(sample) / (sample < 0 ? 32768.0 : 32767.0); }

const std::vector<std::int16_t>& pcm(const OfflineAudio& audio) { return audio.is_stereo ? audio.stereo : audio.mono; }

double sample(const OfflineAudio& audio, std::uint64_t frame, unsigned channel) {
    return linear(pcm(audio)[static_cast<std::size_t>(frame * audio.channels() + channel)]);
}

std::optional<double> decibels(double power, double reference = 1.0) {
    if (!(power > 0) || !std::isfinite(power)) return std::nullopt;
    return 10 * std::log10(power / reference);
}

void check(std::stop_token stop) {
    if (stop.stop_requested()) throw Error(ErrorCode::conflict, "Analysis was cancelled");
}

// --- Blocks -------------------------------------------------------------------------------------------------
// Loudness and stereo measures work on 100 ms blocks. A range covers the blocks that start inside it.

std::uint64_t block_frames(unsigned rate) { return std::max<std::uint64_t>(1, (rate + 5) / 10); }

std::pair<std::size_t, std::size_t> blocks_in(FrameRange range, std::uint64_t size, std::size_t count) {
    const auto first = static_cast<std::size_t>((range.start + size - 1) / size);
    const auto last = static_cast<std::size_t>(std::min<std::uint64_t>(count, (range.end + size - 1) / size));
    return {std::min(first, last), last};
}

// --- K-weighting (ITU-R BS.1770-4), coefficients derived for any sample rate --------------------------------

struct Biquad {
    double b0, b1, b2, a1, a2, x1{}, x2{}, y1{}, y2{};
    double operator()(double x) {
        const auto y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        x2 = x1, x1 = x, y2 = y1, y1 = y;
        return y;
    }
};

std::array<Biquad, 2> k_weighting(unsigned rate) {
    const double fs = rate;
    double k = std::tan(std::numbers::pi * 1681.974450955533 / fs);
    const double vh = std::pow(10.0, 3.999843853973347 / 20), vb = std::pow(vh, 0.4996667741545416);
    double q = 0.7071752369554196, a0 = 1 + k / q + k * k;
    Biquad shelf{(vh + vb * k / q + k * k) / a0, 2 * (k * k - vh) / a0, (vh - vb * k / q + k * k) / a0,
                 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
    k = std::tan(std::numbers::pi * 38.13547087602444 / fs);
    q = 0.5003270373238773;
    a0 = 1 + k / q + k * k;
    Biquad high_pass{1, -2, 1, 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
    return {shelf, high_pass};
}

double lufs_of(double energy) { return -0.691 + 10 * std::log10(energy); }

// --- True peak: 4x oversampling with a 24-tap Hann-windowed sinc per phase ---------------------------------

constexpr int half_taps = 12;
using Phase = std::array<double, 2 * half_taps>;

std::array<Phase, 3> oversampling_phases() {
    std::array<Phase, 3> phases{};
    for (int p = 1; p <= 3; ++p) {
        double sum = 0;
        for (int j = -half_taps + 1; j <= half_taps; ++j) {
            const double t = p / 4.0 - j;
            const double sinc = t == 0 ? 1 : std::sin(std::numbers::pi * t) / (std::numbers::pi * t);
            const double window = 0.5 * (1 + std::cos(std::numbers::pi * t / (half_taps + 0.5)));
            phases[p - 1][j + half_taps - 1] = sinc * window;
            sum += sinc * window;
        }
        for (auto& tap : phases[p - 1]) tap /= sum;
    }
    return phases;
}

struct LoudnessData {
    std::uint64_t block;
    std::vector<double> energy;      // Channel-summed mean K-weighted square per block.
    std::vector<double> true_peak;   // Largest oversampled magnitude per block.
    std::vector<double> sample_peak; // Largest sample magnitude per block.
    std::vector<double> squares;     // Channel-averaged sum of squared samples per block.
    std::vector<std::uint64_t> frames;
};

std::shared_ptr<const void> prepare_loudness(const OfflineAudio& audio, std::stop_token stop) {
    auto data = std::make_shared<LoudnessData>();
    const auto frames = audio.frame_count(), size = block_frames(audio.sample_rate);
    const auto count = static_cast<std::size_t>((frames + size - 1) / size);
    data->block = size;
    data->energy.assign(count, 0);
    data->true_peak.assign(count, 0);
    data->sample_peak.assign(count, 0);
    data->squares.assign(count, 0);
    data->frames.assign(count, 0);
    static const auto phases = oversampling_phases();
    for (unsigned channel = 0; channel < audio.channels(); ++channel) {
        auto filters = k_weighting(audio.sample_rate);
        for (std::uint64_t frame = 0; frame < frames; ++frame) {
            if (frame % 65536 == 0) check(stop);
            const auto index = static_cast<std::size_t>(frame / size);
            const auto x = sample(audio, frame, channel);
            const auto weighted = filters[1](filters[0](x));
            data->energy[index] += weighted * weighted;
            data->squares[index] += x * x / audio.channels();
            data->sample_peak[index] = std::max(data->sample_peak[index], std::abs(x));
            double peak = std::abs(x);
            for (const auto& phase : phases) {
                double value = 0;
                for (int j = -half_taps + 1; j <= half_taps; ++j) {
                    const auto at = static_cast<std::int64_t>(frame) + j;
                    if (at >= 0 && at < static_cast<std::int64_t>(frames))
                        value += phase[j + half_taps - 1] * sample(audio, static_cast<std::uint64_t>(at), channel);
                }
                peak = std::max(peak, std::abs(value));
            }
            data->true_peak[index] = std::max(data->true_peak[index], peak);
            if (channel == 0) ++data->frames[index];
        }
    }
    for (std::size_t i = 0; i < count; ++i) data->energy[i] /= static_cast<double>(data->frames[i]);
    return data;
}

// Mean energy of `width` consecutive blocks starting at each block in [first, last - width].
std::vector<double> windows(const LoudnessData& data, std::size_t first, std::size_t last, std::size_t width) {
    std::vector<double> result;
    for (auto start = first; start + width <= last; ++start) {
        double sum = 0;
        for (auto i = start; i < start + width; ++i) sum += data.energy[i];
        result.push_back(sum / static_cast<double>(width));
    }
    return result;
}

// Absolute gate at -70 LUFS, then a relative gate `relative` LU below the mean of the passing windows.
std::vector<double> gated(const std::vector<double>& energies, double relative) {
    std::vector<double> passing;
    for (const auto e : energies)
        if (e > 0 && lufs_of(e) > -70) passing.push_back(e);
    if (passing.empty()) return {};
    double mean = 0;
    for (const auto e : passing) mean += e;
    const auto threshold = lufs_of(mean / static_cast<double>(passing.size())) + relative;
    std::erase_if(passing, [&](double e) { return lufs_of(e) <= threshold; });
    return passing;
}

std::vector<Measure> measure_loudness(const void* prepared, const OfflineAudio&, FrameRange range, bool) {
    const auto& data = *static_cast<const LoudnessData*>(prepared);
    const auto [first, last] = blocks_in(range, data.block, data.energy.size());
    const auto momentary = windows(data, first, last, 4), short_term = windows(data, first, last, 30);
    std::optional<double> integrated, momentary_max, short_max, range_lu, true_peak, sample_peak, rms;
    if (const auto passing = gated(momentary, -10); !passing.empty()) {
        double mean = 0;
        for (const auto e : passing) mean += e;
        integrated = lufs_of(mean / static_cast<double>(passing.size()));
    }
    const auto loudest = [](const std::vector<double>& values) -> std::optional<double> {
        const auto top = std::ranges::max_element(values);
        return top == values.end() || !(*top > 0) ? std::nullopt : std::optional{lufs_of(*top)};
    };
    momentary_max = loudest(momentary);
    short_max = loudest(short_term);
    // EBU Tech 3342: short-term loudness at 10 Hz, gated at -70 LUFS and 20 LU below, 10th to 95th percentile.
    if (auto passing = gated(short_term, -20); passing.size() >= 2) {
        std::vector<double> levels;
        for (const auto e : passing) levels.push_back(lufs_of(e));
        std::ranges::sort(levels);
        const auto at = [&](double p) { return levels[static_cast<std::size_t>(std::lround(p * static_cast<double>(levels.size() - 1)))]; };
        range_lu = at(0.95) - at(0.10);
    }
    double peak = 0, sampled = 0, squares = 0;
    std::uint64_t frames = 0;
    for (auto i = first; i < last; ++i) {
        peak = std::max(peak, data.true_peak[i]);
        sampled = std::max(sampled, data.sample_peak[i]);
        squares += data.squares[i];
        frames += data.frames[i];
    }
    if (first < last) {
        true_peak = decibels(peak * peak);
        sample_peak = decibels(sampled * sampled);
        rms = decibels(squares / static_cast<double>(frames));
    }
    const auto difference = [](std::optional<double> a, std::optional<double> b) {
        return a && b ? std::optional{*a - *b} : std::nullopt;
    };
    return {{"integratedLufs", integrated}, {"momentaryMaxLufs", momentary_max}, {"shortTermMaxLufs", short_max},
            {"loudnessRangeLu", range_lu}, {"truePeakDbtp", true_peak}, {"samplePeakDbfs", sample_peak},
            {"rmsDbfs", rms}, {"crestDb", difference(sample_peak, rms)}, {"plrLu", difference(true_peak, integrated)}};
}

// --- Spectral frames ----------------------------------------------------------------------------------------

struct Band {
    std::string_view name;
    double low, high;
};
constexpr std::array<Band, 10> bands{{{"sub", 20, 60}, {"bass", 60, 120}, {"upperBass", 120, 250},
    {"lowMid", 250, 500}, {"mid", 500, 1000}, {"upperMid", 1000, 2000}, {"presence", 2000, 4000},
    {"brilliance", 4000, 8000}, {"air", 8000, 12000}, {"highAir", 12000, 20000}}};

void fft(std::vector<std::complex<double>>& values) {
    const auto n = values.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        auto bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(values[i], values[j]);
    }
    for (std::size_t length = 2; length <= n; length <<= 1) {
        const auto angle = -2 * std::numbers::pi / static_cast<double>(length);
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        for (std::size_t i = 0; i < n; i += length) {
            std::complex<double> w(1);
            for (std::size_t k = 0; k < length / 2; ++k, w *= step) {
                const auto u = values[i + k], v = values[i + k + length / 2] * w;
                values[i + k] = u + v;
                values[i + k + length / 2] = u - v;
            }
        }
    }
}

struct SpectralFrame {
    std::uint64_t center;
    std::array<double, bands.size()> left{}, right{}, cross{};
    double weighted{}, total{}; // Centroid numerator and denominator.
};

struct SpectralData {
    unsigned rate, channels;
    std::size_t size;
    std::vector<SpectralFrame> frames;
};

std::shared_ptr<const SpectralData> spectral_frames(const OfflineAudio& audio, std::stop_token stop) {
    auto data = std::make_shared<SpectralData>();
    data->rate = audio.sample_rate;
    data->channels = audio.channels();
    std::size_t size = 1024;
    while (size * 2 <= static_cast<std::size_t>(audio.sample_rate / 10) && size < 16384) size *= 2;
    data->size = size;
    const auto hop = size / 2;
    const auto total = audio.frame_count();
    std::vector<double> window(size);
    double mean_square = 0;
    for (std::size_t i = 0; i < size; ++i) {
        window[i] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(size));
        mean_square += window[i] * window[i];
    }
    mean_square /= static_cast<double>(size);
    // Band power is the mean square of the band's content: Parseval with the window's mean square.
    const auto scale = 2.0 / (static_cast<double>(size) * static_cast<double>(size) * mean_square);
    const auto nyquist = audio.sample_rate / 2.0;
    std::vector<std::complex<double>> left(size), right(size);
    for (std::uint64_t start = 0; start == 0 || start + size <= total; start += hop) {
        check(stop);
        for (unsigned channel = 0; channel < data->channels; ++channel) {
            auto& values = channel == 0 ? left : right;
            for (std::size_t i = 0; i < size; ++i)
                values[i] = start + i < total ? sample(audio, start + i, channel) * window[i] : 0.0;
            fft(values);
        }
        SpectralFrame frame{start + std::min<std::uint64_t>(size, total) / 2};
        for (std::size_t k = 1; k < size / 2; ++k) {
            const auto frequency = static_cast<double>(k) * audio.sample_rate / static_cast<double>(size);
            const auto pl = std::norm(left[k]) * scale;
            const auto pr = data->channels == 2 ? std::norm(right[k]) * scale : pl;
            const auto cross = data->channels == 2 ? (left[k] * std::conj(right[k])).real() * scale : pl;
            if (frequency >= 20 && frequency < std::min(20000.0, nyquist)) {
                frame.weighted += frequency * (pl + pr);
                frame.total += pl + pr;
            }
            for (std::size_t b = 0; b < bands.size(); ++b)
                if (frequency >= bands[b].low && frequency < bands[b].high) {
                    frame.left[b] += pl;
                    frame.right[b] += pr;
                    frame.cross[b] += cross;
                }
        }
        data->frames.push_back(frame);
        if (total < size) break;
    }
    return data;
}

struct BandSums {
    std::array<double, bands.size()> left{}, right{}, cross{};
    double weighted{}, total{};
    std::size_t frames{};
};

BandSums sum_frames(const SpectralData& data, FrameRange range) {
    BandSums sums;
    for (const auto& frame : data.frames) {
        if (frame.center < range.start || frame.center >= range.end) continue;
        for (std::size_t b = 0; b < bands.size(); ++b) {
            sums.left[b] += frame.left[b];
            sums.right[b] += frame.right[b];
            sums.cross[b] += frame.cross[b];
        }
        sums.weighted += frame.weighted;
        sums.total += frame.total;
        ++sums.frames;
    }
    return sums;
}

bool band_available(const SpectralData& data, const Band& band) {
    return band.low < data.rate / 2.0 && band.high - band.low >= 2.0 * data.rate / static_cast<double>(data.size);
}

std::shared_ptr<const void> prepare_bands(const OfflineAudio& audio, std::stop_token stop) {
    return spectral_frames(audio, stop);
}

std::vector<Measure> measure_bands(const void* prepared, const OfflineAudio&, FrameRange range, bool) {
    const auto& data = *static_cast<const SpectralData*>(prepared);
    const auto sums = sum_frames(data, range);
    std::vector<Measure> result;
    double xs = 0, ys = 0, xx = 0, xy = 0;
    int points = 0;
    for (std::size_t b = 0; b < bands.size(); ++b) {
        std::optional<double> level;
        if (sums.frames && band_available(data, bands[b]))
            // Average power of both channels, in dB relative to a full-scale sine.
            level = decibels((sums.left[b] + sums.right[b]) / 2 / static_cast<double>(sums.frames), 0.5);
        result.push_back({std::string(bands[b].name), level});
        if (level) {
            const auto x = std::log2(std::sqrt(bands[b].low * bands[b].high));
            xs += x, ys += *level, xx += x * x, xy += x * *level, ++points;
        }
    }
    std::optional<double> centroid, tilt;
    if (sums.total > 0) centroid = sums.weighted / sums.total;
    if (points >= 2 && points * xx - xs * xs > 0) tilt = (points * xy - xs * ys) / (points * xx - xs * xs);
    result.push_back({"centroidHz", centroid});
    result.push_back({"tiltDbPerOctave", tilt});
    return result;
}

// --- Stereo -------------------------------------------------------------------------------------------------

struct StereoData {
    std::uint64_t block;
    std::vector<std::array<double, 6>> sums; // Per block: L², R², LR, then K-weighted kL², kR², kLkR.
    std::shared_ptr<const SpectralData> spectrum;
};

std::shared_ptr<const void> prepare_stereo(const OfflineAudio& audio, std::stop_token stop) {
    if (audio.channels() != 2) throw Error(ErrorCode::invalid, "Stereo analysis requires a stereo render");
    auto data = std::make_shared<StereoData>();
    data->block = block_frames(audio.sample_rate);
    const auto frames = audio.frame_count();
    data->sums.assign(static_cast<std::size_t>((frames + data->block - 1) / data->block), {});
    auto left_filters = k_weighting(audio.sample_rate), right_filters = k_weighting(audio.sample_rate);
    for (std::uint64_t frame = 0; frame < frames; ++frame) {
        if (frame % 65536 == 0) check(stop);
        const auto l = sample(audio, frame, 0), r = sample(audio, frame, 1);
        const auto kl = left_filters[1](left_filters[0](l)), kr = right_filters[1](right_filters[0](r));
        auto& sums = data->sums[static_cast<std::size_t>(frame / data->block)];
        sums[0] += l * l, sums[1] += r * r, sums[2] += l * r;
        sums[3] += kl * kl, sums[4] += kr * kr, sums[5] += kl * kr;
    }
    data->spectrum = spectral_frames(audio, stop);
    return data;
}

std::vector<Measure> measure_stereo(const void* prepared, const OfflineAudio& audio, FrameRange range, bool) {
    const auto& data = *static_cast<const StereoData*>(prepared);
    const auto [first, last] = blocks_in(range, data.block, data.sums.size());
    std::array<double, 6> s{};
    std::uint64_t frames = 0;
    for (auto i = first; i < last; ++i) {
        for (std::size_t j = 0; j < s.size(); ++j) s[j] += data.sums[i][j];
        frames += std::min<std::uint64_t>(data.block, audio.frame_count() - i * data.block);
    }
    std::optional<double> correlation, mid, side, width, mono_loss;
    if (frames) {
        if (s[0] > 0 && s[1] > 0) correlation = s[2] / std::sqrt(s[0] * s[1]);
        const auto n = static_cast<double>(frames);
        const auto m = (s[0] + 2 * s[2] + s[1]) / 4 / n, d = (s[0] - 2 * s[2] + s[1]) / 4 / n;
        mid = decibels(m, 0.5);
        side = decibels(d, 0.5);
        if (m + d > 0) width = d / (m + d);
        // Loudness of the stereo mix over a fold-down that plays (L + R) / 2 on both channels.
        const auto stereo = s[3] + s[4], mono = (s[3] + 2 * s[5] + s[4]) / 2;
        // Null when the fold-down cancels (more than 100 dB down), because the loss is then unbounded.
        if (stereo > 0 && mono > stereo * 1e-10) mono_loss = 10 * std::log10(stereo / mono);
    }
    std::vector<Measure> result{{"correlation", correlation}, {"midDb", mid}, {"sideDb", side}, {"width", width},
                                {"monoLossLu", mono_loss}};
    const auto sums = sum_frames(*data.spectrum, range);
    for (std::size_t b = 0; b < bands.size(); ++b) {
        std::optional<double> value;
        if (sums.frames && band_available(*data.spectrum, bands[b]) && sums.left[b] > 0 && sums.right[b] > 0)
            value = sums.cross[b] / std::sqrt(sums.left[b] * sums.right[b]);
        result.push_back({"correlation." + std::string(bands[b].name), value});
    }
    return result;
}

// --- Table --------------------------------------------------------------------------------------------------

constexpr MeasureInfo loudness_measures[]{
    {"integratedLufs", "LUFS", "Gated integrated loudness (ITU-R BS.1770-4)"},
    {"momentaryMaxLufs", "LUFS", "Loudest 400 ms window"},
    {"shortTermMaxLufs", "LUFS", "Loudest 3 s window"},
    {"loudnessRangeLu", "LU", "Loudness range (EBU Tech 3342); needs at least 3.2 s"},
    {"truePeakDbtp", "dBTP", "Largest 4x oversampled magnitude"},
    {"samplePeakDbfs", "dBFS", "Largest sample magnitude"},
    {"rmsDbfs", "dBFS", "Unweighted RMS of all channels"},
    {"crestDb", "dB", "Sample peak minus RMS"},
    {"plrLu", "LU", "True peak minus integrated loudness"},
};
constexpr MeasureInfo band_measures[]{
    {"sub", "dB", "20-60 Hz, average power of both channels relative to a full-scale sine"},
    {"bass", "dB", "60-120 Hz"}, {"upperBass", "dB", "120-250 Hz"}, {"lowMid", "dB", "250-500 Hz"},
    {"mid", "dB", "500-1000 Hz"}, {"upperMid", "dB", "1-2 kHz"}, {"presence", "dB", "2-4 kHz"},
    {"brilliance", "dB", "4-8 kHz"}, {"air", "dB", "8-12 kHz"}, {"highAir", "dB", "12-20 kHz"},
    {"centroidHz", "Hz", "Power-weighted mean frequency from 20 Hz to 20 kHz"},
    {"tiltDbPerOctave", "dB/octave", "Least-squares slope of the band levels"},
};
constexpr MeasureInfo stereo_measures[]{
    {"correlation", "", "Left-right correlation from -1 (opposite) to 1 (mono)"},
    {"midDb", "dB", "(L+R)/2 power relative to a full-scale sine"},
    {"sideDb", "dB", "(L-R)/2 power relative to a full-scale sine"},
    {"width", "", "Side share of mid plus side power, 0 for mono"},
    {"monoLossLu", "LU", "Ungated K-weighted loudness lost when folded to mono"},
    {"correlation.sub", "", "Per-band correlation, likewise for every band of the bands analyzer"},
    {"correlation.bass", "", ""}, {"correlation.upperBass", "", ""}, {"correlation.lowMid", "", ""},
    {"correlation.mid", "", ""}, {"correlation.upperMid", "", ""}, {"correlation.presence", "", ""},
    {"correlation.brilliance", "", ""}, {"correlation.air", "", ""}, {"correlation.highAir", "", ""},
};

constexpr ListeningAnalyzer table[]{
    {"loudness", 1, "BS.1770-4 loudness, EBU loudness range, true peak and crest", loudness_measures, false,
     prepare_loudness, measure_loudness},
    {"bands", 1, "Energy in ten named frequency bands, spectral centroid and tilt", band_measures, false,
     prepare_bands, measure_bands},
    {"stereo", 1, "Correlation, mid and side, width and mono fold-down loss, overall and per band", stereo_measures,
     true, prepare_stereo, measure_stereo},
};

void write_number(std::ostream& out, const std::optional<double>& value) {
    if (!value || !std::isfinite(*value)) out << "null";
    else out << std::round(*value * 1e4) / 1e4 + 0.0; // + 0.0 turns -0 into 0.
}

void write_measures(std::ostream& out, const std::vector<Measure>& measures) {
    out << '{';
    for (std::size_t i = 0; i < measures.size(); ++i) {
        out << (i ? "," : "") << std::quoted(measures[i].name) << ':';
        write_number(out, measures[i].value);
    }
    out << '}';
}

std::vector<Measure> deltas(const std::vector<Measure>& a, const std::vector<Measure>& b) {
    std::vector<Measure> result;
    for (const auto& after : b) {
        const auto before = std::ranges::find(a, after.name, &Measure::name);
        if (before == a.end()) continue;
        result.push_back({after.name, before->value && after.value ? std::optional{*after.value - *before->value}
                                                                    : std::nullopt});
    }
    return result;
}

void write_segment(std::ostream& out, const ListeningSegment& segment) {
    out << "{\"startTick\":" << segment.start_tick << ",\"endTick\":" << segment.end_tick;
    if (segment.bar) out << ",\"bar\":" << segment.bar;
    out << ",\"startFrame\":\"" << segment.frames.start << "\",\"endFrame\":\"" << segment.frames.end << "\",\"measures\":";
}

void write_body(std::ostream& out, const ListeningResult& result, std::span<const ListeningSegment> segments) {
    out << "{\"analyzers\":[";
    for (std::size_t i = 0; i < result.analyzers.size(); ++i)
        out << (i ? "," : "") << "{\"id\":" << std::quoted(result.analyzers[i])
            << ",\"version\":" << listening_analyzer(result.analyzers[i]).version << '}';
    out << "],\"whole\":";
    write_measures(out, result.whole);
    out << ",\"segments\":[";
    for (std::size_t i = 0; i < segments.size(); ++i) {
        out << (i ? "," : "");
        write_segment(out, segments[i]);
        write_measures(out, result.segments[i]);
        out << '}';
    }
    out << "]}";
}

} // namespace

std::span<const ListeningAnalyzer> listening_analyzers() { return table; }

const ListeningAnalyzer& listening_analyzer(std::string_view id) {
    const auto found = std::ranges::find(table, id, &ListeningAnalyzer::id);
    if (found == std::end(table)) throw Error(ErrorCode::invalid, "Unknown analyzer");
    return *found;
}

std::vector<ListeningSegment> listening_bars(std::span<const TempoPoint> tempos, std::span<const MeterPoint> meters,
                                            const ReferenceSignal& signal) {
    const TempoIndex tempo(tempos, signal.audio.sample_rate);
    const MeterIndex meter(meters);
    const auto frames = signal.audio.frame_count();
    const auto frame_of = [&](Tick tick) {
        const auto absolute = tempo.frame(tick).value;
        return std::min(frames, absolute > signal.start_frame ? absolute - signal.start_frame : 0);
    };
    std::vector<ListeningSegment> result;
    for (auto start = signal.ticks.start; start < signal.ticks.end;) {
        const auto end = std::min(meter.next_bar(start), signal.ticks.end);
        if (end <= start) break;
        const FrameRange range{frame_of(start), frame_of(end)};
        if (range.start < range.end) {
            if (result.size() == listening_max_segments) throw Error(ErrorCode::limit, "Too many bars to analyze");
            result.push_back({range, start.value, end.value, meter.position(start).bar});
        }
        start = end;
    }
    return result;
}

std::vector<const ListeningAnalyzer*> parse_listening_analyzers(std::string_view list) {
    std::vector<const ListeningAnalyzer*> result;
    if (list == "all") {
        for (const auto& analyzer : table) result.push_back(&analyzer);
        return result;
    }
    for (;;) {
        const auto comma = list.find(',');
        const auto* analyzer = &listening_analyzer(list.substr(0, comma));
        if (std::ranges::find(result, analyzer) != result.end()) throw Error(ErrorCode::invalid, "Duplicate analyzer");
        if (result.size() == listening_max_analyzers) throw Error(ErrorCode::limit, "Too many analyzers");
        result.push_back(analyzer);
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
    }
    return result;
}

ListeningResult listen(const OfflineAudio& audio, std::span<const ListeningAnalyzer* const> analyzers,
                       std::span<const ListeningSegment> segments, std::stop_token stop) {
    if (audio.frame_count() == 0) throw Error(ErrorCode::invalid, "Listening analysis requires audio");
    if (segments.size() > listening_max_segments) throw Error(ErrorCode::limit, "Too many analysis segments");
    for (const auto& segment : segments)
        if (segment.frames.start >= segment.frames.end || segment.frames.end > audio.frame_count())
            throw Error(ErrorCode::invalid, "Analysis segments must be non-empty and inside the render");
    ListeningResult result;
    result.segments.resize(segments.size());
    const FrameRange whole{0, audio.frame_count()};
    for (const auto* analyzer : analyzers) {
        if (analyzer->needs_stereo && audio.channels() != 2)
            throw Error(ErrorCode::invalid, "The " + std::string(analyzer->id) + " analyzer requires a production-stereo render");
        const auto prepared = analyzer->prepare(audio, stop);
        const auto prefix = std::string(analyzer->id) + '.';
        const auto append = [&](std::vector<Measure>& into, std::vector<Measure> measures) {
            for (auto& measure : measures) into.push_back({prefix + measure.name, measure.value});
        };
        append(result.whole, analyzer->measure(prepared.get(), audio, whole, true));
        for (std::size_t i = 0; i < segments.size(); ++i)
            append(result.segments[i], analyzer->measure(prepared.get(), audio, segments[i].frames, false));
        result.analyzers.push_back(analyzer->id);
    }
    return result;
}

void write_listening(std::ostream& out, const ListeningResult& result, std::span<const ListeningSegment> segments) {
    write_body(out, result, segments);
}

void write_listening_comparison(std::ostream& out, const ListeningResult& a, std::span<const ListeningSegment> a_segments,
                                const ListeningResult& b, std::span<const ListeningSegment> b_segments) {
    out << "{\"a\":";
    write_body(out, a, a_segments);
    out << ",\"b\":";
    write_body(out, b, b_segments);
    out << ",\"delta\":{\"whole\":";
    write_measures(out, deltas(a.whole, b.whole));
    const bool aligned = a_segments.size() == b_segments.size() &&
        std::ranges::equal(a_segments, b_segments, [](const ListeningSegment& x, const ListeningSegment& y) {
            return x.start_tick == y.start_tick && x.end_tick == y.end_tick;
        });
    out << ",\"segmentsAligned\":" << (aligned ? "true" : "false") << ",\"segments\":[";
    if (aligned)
        for (std::size_t i = 0; i < a_segments.size(); ++i) {
            out << (i ? "," : "");
            write_segment(out, b_segments[i]);
            write_measures(out, deltas(a.segments[i], b.segments[i]));
            out << '}';
        }
    out << "]}}";
}

void write_listening_stems(std::ostream& out, const ListeningResult& mix, std::span<const ListeningStem> stems,
                           std::span<const ListeningSegment> segments) {
    const auto level = [](const ListeningResult& result, const Band& band) -> std::optional<double> {
        const auto name = "bands." + std::string(band.name);
        const auto found = std::ranges::find(result.whole, name, &Measure::name);
        return found == result.whole.end() ? std::nullopt : found->value;
    };
    const bool has_bands = std::ranges::find(mix.analyzers, std::string_view("bands")) != mix.analyzers.end();
    const auto write_difference = [&](const ListeningResult& a, const ListeningResult& b) {
        out << '{';
        for (std::size_t i = 0; i < bands.size(); ++i) {
            const auto x = level(a, bands[i]), y = level(b, bands[i]);
            out << (i ? "," : "") << std::quoted(bands[i].name) << ':';
            write_number(out, x && y ? std::optional{*x - *y} : std::nullopt);
        }
        out << '}';
    };
    out << "{\"mix\":";
    write_body(out, mix, segments);
    out << ",\"stems\":[";
    for (std::size_t i = 0; i < stems.size(); ++i) {
        out << (i ? "," : "") << "{\"track\":" << stems[i].track << ",\"name\":" << std::quoted(stems[i].name)
            << ",\"listening\":";
        write_body(out, stems[i].result, segments);
        if (has_bands) {
            out << ",\"contributionDb\":";
            write_difference(stems[i].result, mix);
        }
        out << '}';
    }
    out << "],\"pairs\":[";
    bool first = true;
    if (has_bands)
        for (std::size_t i = 0; i < stems.size(); ++i)
            for (auto j = i + 1; j < stems.size(); ++j) {
                out << (first ? "" : ",") << "{\"a\":" << stems[i].track << ",\"b\":" << stems[j].track
                    << ",\"balanceDb\":";
                write_difference(stems[i].result, stems[j].result);
                out << '}';
                first = false;
            }
    out << "]}";
}

void write_listening_analyzers(std::ostream& out) {
    out << "{\"analyzers\":[";
    for (std::size_t i = 0; i < std::size(table); ++i) {
        const auto& analyzer = table[i];
        out << (i ? "," : "") << "{\"id\":" << std::quoted(analyzer.id) << ",\"version\":" << analyzer.version
            << ",\"description\":" << std::quoted(analyzer.description)
            << ",\"requiresStereo\":" << (analyzer.needs_stereo ? "true" : "false") << ",\"measures\":[";
        for (std::size_t j = 0; j < analyzer.measures.size(); ++j) {
            const auto& measure = analyzer.measures[j];
            out << (j ? "," : "") << "{\"name\":" << std::quoted(std::string(analyzer.id) + '.' + std::string(measure.name))
                << ",\"unit\":" << std::quoted(measure.unit);
            if (!measure.description.empty()) out << ",\"description\":" << std::quoted(measure.description);
            out << '}';
        }
        out << "]}";
    }
    out << "],\"maxSegments\":" << listening_max_segments << ",\"blockMilliseconds\":100}";
}

} // namespace kj
