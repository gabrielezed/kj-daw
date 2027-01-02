#include <kj/listening.hpp>
#include <kj/sample_analysis.hpp>
#include <kj/timing.hpp>

#include "production_render.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <iomanip>
#include <numbers>
#include <ostream>

namespace kj {
extern const ListeningAnalyzer transients_analyzer;
extern const ListeningAnalyzer onsets_analyzer;

void listening_fft(std::vector<std::complex<double>>& values) {
    signal_fft(values);
}

void ListeningAccumulator::feed_float(std::span<const float> interleaved) {
    std::vector<std::int16_t> pcm(interleaved.size());
    for (std::size_t i = 0; i < interleaved.size(); ++i) pcm[i] = quantize_pcm16(interleaved[i]);
    feed(pcm);
}

namespace {

double linear(std::int16_t sample) { return static_cast<double>(sample) / (sample < 0 ? 32768.0 : 32767.0); }

const std::vector<std::int16_t>& pcm(const OfflineAudio& audio) { return audio.is_stereo ? audio.stereo : audio.mono; }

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
        auto y = b0 * x + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        if (std::abs(y) < 1e-100) y = 0; // After a sound stops the state would decay into slow subnormal numbers.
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

// Streams frames into 100 ms blocks. True peak runs half a filter behind the input and is flushed with silence.
class LoudnessAccumulator final : public ListeningAccumulator {
public:
    LoudnessAccumulator(unsigned rate, unsigned channels) : channels_(channels) {
        data_->block = block_frames(rate);
        for (unsigned c = 0; c < channels; ++c) filters_.push_back(k_weighting(rate));
        history_.assign(channels, {});
        newest_.assign(channels, 0);
    }

    void feed(std::span<const std::int16_t> interleaved) override {
        feed_input(interleaved, [](std::int16_t sample) { return linear(sample); });
    }

    void feed_float(std::span<const float> interleaved) override {
        feed_input(interleaved, [](float sample) { return static_cast<double>(sample); });
    }

    std::shared_ptr<const void> finish() override {
        // Frames after the end are silent: flush the frames still waiting for their right-hand neighbors.
        auto pushed = fed_;
        for (auto frame = fed_ > half_taps ? fed_ - half_taps : 0; frame < fed_; ++frame) {
            for (; pushed <= frame + half_taps; ++pushed)
                for (unsigned c = 0; c < channels_; ++c) push(c, 0);
            peak(frame);
        }
        for (std::size_t i = 0; i < data_->energy.size(); ++i)
            data_->energy[i] /= static_cast<double>(data_->frames[i]);
        return std::move(data_);
    }

private:
    static constexpr std::size_t span = 2 * half_taps; // Samples j = -11 ... 12 around the measured frame.

    template<class Sample, class Convert>
    void feed_input(std::span<const Sample> interleaved, Convert convert) {
        for (std::size_t at = 0; at + channels_ <= interleaved.size(); at += channels_) {
            const auto index = static_cast<std::size_t>(fed_ / data_->block);
            if (index == data_->energy.size()) grow();
            for (unsigned c = 0; c < channels_; ++c) {
                const auto x = convert(interleaved[at + c]);
                const auto weighted = filters_[c][1](filters_[c][0](x));
                data_->energy[index] += weighted * weighted;
                data_->squares[index] += x * x / channels_;
                data_->sample_peak[index] = std::max(data_->sample_peak[index], std::abs(x));
                push(c, x);
            }
            ++data_->frames[index];
            ++fed_;
            // The window of frame f ends at sample f + half_taps.
            if (fed_ > half_taps) peak(fed_ - half_taps - 1);
        }
    }

    void grow() {
        data_->energy.push_back(0);
        data_->true_peak.push_back(0);
        data_->sample_peak.push_back(0);
        data_->squares.push_back(0);
        data_->frames.push_back(0);
    }

    void push(unsigned channel, double x) {
        // Every sample is written twice, so the last `span` samples are always contiguous.
        auto& h = history_[channel];
        h[newest_[channel]] = h[newest_[channel] + span] = x;
        newest_[channel] = (newest_[channel] + 1) % span;
    }

    // The history ends at frame + half_taps; earlier positions before frame 0 hold silence.
    void peak(std::uint64_t frame) {
        // Taps side by side per sample, so a compiler can evaluate the phases together. The fourth lane is padding.
        static const auto taps = [] {
            const auto phases = oversampling_phases();
            std::array<std::array<double, 4>, span> result{};
            for (std::size_t k = 0; k < span; ++k)
                for (std::size_t p = 0; p < phases.size(); ++p) result[k][p] = phases[p][k];
            return result;
        }();
        auto& slot = data_->true_peak[static_cast<std::size_t>(frame / data_->block)];
        for (unsigned c = 0; c < channels_; ++c) {
            const auto* const h = history_[c].data() + newest_[c];
            double peak = std::abs(h[half_taps - 1]);
            std::array<double, 4> values{};
            for (std::size_t k = 0; k < span; ++k)
                for (std::size_t p = 0; p < values.size(); ++p) values[p] += taps[k][p] * h[k];
            for (const auto value : values) peak = std::max(peak, std::abs(value));
            slot = std::max(slot, peak);
        }
    }

    unsigned channels_;
    std::shared_ptr<LoudnessData> data_ = std::make_shared<LoudnessData>();
    std::vector<std::array<Biquad, 2>> filters_;
    std::vector<std::array<double, 2 * span>> history_;
    std::vector<std::size_t> newest_; // Where the next sample goes, which is also where the oldest one is.
    std::uint64_t fed_{};
};

std::unique_ptr<ListeningAccumulator> begin_loudness(unsigned rate, unsigned channels) {
    return std::make_unique<LoudnessAccumulator>(rate, channels);
}

// Mean energy of `width` consecutive complete 100 ms blocks starting in [first, complete - width].
// Incomplete trailing blocks are excluded per ITU-R BS.1770-4 and EBU Tech 3341.
std::vector<double> windows(const LoudnessData& data, std::size_t first, std::size_t last, std::size_t width) {
    while (last > first && data.frames[last - 1] < data.block) --last;
    std::vector<double> result;
    for (auto start = first; start + width <= last; ++start) {
        double sum = 0;
        for (auto i = start; i < start + width; ++i) sum += data.energy[i];
        result.push_back(sum / static_cast<double>(width));
    }
    return result;
}

// Absolute gate at -70 LUFS, then a relative gate `relative` LU below the mean of the passing windows.
// ITU-R BS.1770-4 integrated loudness uses strictly greater (>); EBU Tech 3342 LRA uses >=.
std::vector<double> gated(const std::vector<double>& energies, double relative, bool inclusive = false) {
    std::vector<double> passing;
    for (const auto e : energies)
        if (e > 0 && lufs_of(e) > -70) passing.push_back(e);
    if (passing.empty()) return {};
    double mean = 0;
    for (const auto e : passing) mean += e;
    const auto threshold = lufs_of(mean / static_cast<double>(passing.size())) + relative;
    std::erase_if(passing, [&](double e) {
        const auto level = lufs_of(e);
        return inclusive ? level < threshold : level <= threshold;
    });
    return passing;
}

std::vector<Measure> measure_loudness(const void* prepared, FrameRange range, std::uint64_t) {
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
    // EBU Tech 3342: short-term loudness at 10 Hz, gated at -70 LUFS and >= 20 LU below, 10th to 95th percentile.
    if (auto passing = gated(short_term, -20, true); passing.size() >= 2) {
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

// Hann frames of the largest power of two up to 100 ms with half-frame hops, from a ring of recent input.
class SpectralAccumulator {
public:
    SpectralAccumulator(unsigned rate, unsigned channels) : window_(), ring_(channels) {
        data_->rate = rate;
        data_->channels = channels;
        std::size_t size = 1024;
        while (size * 2 <= static_cast<std::size_t>(rate / 10) && size < 16384) size *= 2;
        data_->size = size;
        window_.resize(size);
        double mean_square = 0;
        for (std::size_t i = 0; i < size; ++i) {
            window_[i] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(size));
            mean_square += window_[i] * window_[i];
        }
        mean_square /= static_cast<double>(size);
        // Band power is the mean square of the band's content: Parseval with the window's mean square.
        scale_ = 2.0 / (static_cast<double>(size) * static_cast<double>(size) * mean_square);
        for (auto& channel : ring_) channel.assign(size, 0);
        values_.resize(size);
    }

    void feed(std::span<const std::int16_t> interleaved) {
        const auto channels = data_->channels;
        const auto size = data_->size;
        for (std::size_t at = 0; at + channels <= interleaved.size(); at += channels) {
            for (unsigned c = 0; c < channels; ++c) ring_[c][fed_ % size] = linear(interleaved[at + c]);
            ++fed_;
            // A frame starting at a multiple of the hop is complete once its last sample arrived.
            if (fed_ >= size && (fed_ - size) % (size / 2) == 0) frame(fed_ - size, size);
        }
    }

    std::shared_ptr<const SpectralData> finish() {
        // A render shorter than one frame is measured as one zero-padded frame.
        if (data_->frames.empty() && fed_ > 0) frame(0, fed_);
        return std::move(data_);
    }

private:
    void frame(std::uint64_t start, std::uint64_t available) {
        const auto size = data_->size;
        const bool stereo = data_->channels == 2;
        // Both channels are real, so one transform carries left as its real part and right as its imaginary part.
        for (std::size_t i = 0; i < size; ++i) {
            const auto at = (start + i) % size;
            values_[i] = i < available ? std::complex(ring_[0][at] * window_[i], stereo ? ring_[1][at] * window_[i] : 0.0) : 0.0;
        }
        // Rounding must not leak one channel into the other when that one is silent.
        const auto silent = [&](const std::vector<double>& ring) { return std::ranges::all_of(ring, [](double x) { return x == 0; }); };
        const bool no_left = silent(ring_[0]), no_right = stereo && silent(ring_[1]);
        listening_fft(values_);
        const auto rate = data_->rate;
        const auto nyquist = rate / 2.0;
        SpectralFrame result{start + std::min<std::uint64_t>(size, available) / 2};
        for (std::size_t k = 1; k < size / 2; ++k) {
            const auto frequency = static_cast<double>(k) * rate / static_cast<double>(size);
            const auto a = values_[k], mirror = std::conj(values_[size - k]);
            const auto left = no_left ? 0.0 : (a + mirror) * 0.5;
            const auto right = no_right ? 0.0 : (a - mirror) * std::complex(0.0, -0.5);
            const auto pl = std::norm(left) * scale_;
            const auto pr = stereo ? std::norm(right) * scale_ : pl;
            const auto cross = stereo ? (left * std::conj(right)).real() * scale_ : pl;
            if (frequency >= 20 && frequency < std::min(20000.0, nyquist)) {
                result.weighted += frequency * (pl + pr);
                result.total += pl + pr;
            }
            for (std::size_t b = 0; b < bands.size(); ++b)
                if (frequency >= bands[b].low && frequency < bands[b].high) {
                    result.left[b] += pl;
                    result.right[b] += pr;
                    result.cross[b] += cross;
                }
        }
        data_->frames.push_back(result);
    }

    std::shared_ptr<SpectralData> data_ = std::make_shared<SpectralData>();
    std::vector<double> window_;
    std::vector<std::vector<double>> ring_;
    std::vector<std::complex<double>> values_;
    double scale_{};
    std::uint64_t fed_{};
};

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

class BandsAccumulator final : public ListeningAccumulator {
public:
    BandsAccumulator(unsigned rate, unsigned channels) : spectrum_(rate, channels) {}
    void feed(std::span<const std::int16_t> interleaved) override { spectrum_.feed(interleaved); }
    std::shared_ptr<const void> finish() override { return spectrum_.finish(); }

private:
    SpectralAccumulator spectrum_;
};

std::unique_ptr<ListeningAccumulator> begin_bands(unsigned rate, unsigned channels) {
    return std::make_unique<BandsAccumulator>(rate, channels);
}

std::vector<Measure> measure_bands(const void* prepared, FrameRange range, std::uint64_t) {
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

class StereoAccumulator final : public ListeningAccumulator {
public:
    StereoAccumulator(unsigned rate, unsigned channels)
        : left_(k_weighting(rate)), right_(k_weighting(rate)), spectrum_(rate, channels) {
        if (channels != 2) throw Error(ErrorCode::invalid, "Stereo analysis requires a stereo render");
        data_->block = block_frames(rate);
    }

    void feed(std::span<const std::int16_t> interleaved) override {
        for (std::size_t at = 0; at + 2 <= interleaved.size(); at += 2) {
            const auto index = static_cast<std::size_t>(fed_++ / data_->block);
            if (index == data_->sums.size()) data_->sums.push_back({});
            const auto l = linear(interleaved[at]), r = linear(interleaved[at + 1]);
            const auto kl = left_[1](left_[0](l)), kr = right_[1](right_[0](r));
            auto& sums = data_->sums[index];
            sums[0] += l * l, sums[1] += r * r, sums[2] += l * r;
            sums[3] += kl * kl, sums[4] += kr * kr, sums[5] += kl * kr;
        }
        spectrum_.feed(interleaved);
    }

    std::shared_ptr<const void> finish() override {
        data_->spectrum = spectrum_.finish();
        return std::move(data_);
    }

private:
    std::shared_ptr<StereoData> data_ = std::make_shared<StereoData>();
    std::array<Biquad, 2> left_, right_;
    SpectralAccumulator spectrum_;
    std::uint64_t fed_{};
};

std::unique_ptr<ListeningAccumulator> begin_stereo(unsigned rate, unsigned channels) {
    return std::make_unique<StereoAccumulator>(rate, channels);
}

std::vector<Measure> measure_stereo(const void* prepared, FrameRange range, std::uint64_t total) {
    const auto& data = *static_cast<const StereoData*>(prepared);
    const auto [first, last] = blocks_in(range, data.block, data.sums.size());
    std::array<double, 6> s{};
    std::uint64_t frames = 0;
    for (auto i = first; i < last; ++i) {
        for (std::size_t j = 0; j < s.size(); ++j) s[j] += data.sums[i][j];
        frames += std::min<std::uint64_t>(data.block, total - i * data.block);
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

const ListeningAnalyzer table[]{
    {"loudness", 1, "BS.1770-4 loudness, EBU loudness range, true peak and crest", loudness_measures, false,
     begin_loudness, measure_loudness},
    {"bands", 1, "Energy in ten named frequency bands, spectral centroid and tilt", band_measures, false,
     begin_bands, measure_bands},
    {"stereo", 1, "Correlation, mid and side, width and mono fold-down loss, overall and per band", stereo_measures,
     true, begin_stereo, measure_stereo},
    transients_analyzer,
    onsets_analyzer,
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

void write_events(std::ostream& out, const ListeningResult& result, const ListeningEventTiming& timing) {
    out << '{';
    for (std::size_t i = 0; i < result.events.size(); ++i) {
        const auto& group = result.events[i];
        out << (i ? "," : "") << std::quoted(group.analyzer) << ":{\"total\":" << group.total
            << ",\"truncated\":" << (group.truncated ? "true" : "false") << ",\"items\":[";
        for (std::size_t j = 0; j < group.frames.size(); ++j) {
            const auto frame = group.frames[j];
            const auto tick = timing.tempo->tick(SampleFrame{timing.start_frame + frame}).value;
            out << (j ? "," : "") << "{\"frame\":" << frame << ",\"tick\":" << tick << '}';
        }
        out << "]}";
    }
    out << '}';
}

void write_body(std::ostream& out, const ListeningResult& result, std::span<const ListeningSegment> segments,
                const ListeningEventTiming* events = nullptr) {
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
    out << ']';
    if (events && events->tempo) {
        out << ",\"events\":";
        write_events(out, result, *events);
    }
    out << '}';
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
    return listening_bars(tempos, meters, signal.ticks, signal.start_frame, signal.audio.frame_count(),
                          signal.audio.sample_rate);
}

std::vector<ListeningSegment> listening_bars(std::span<const TempoPoint> tempos, std::span<const MeterPoint> meters,
                                            TickRange ticks, std::uint64_t start_frame, std::uint64_t frames,
                                            unsigned rate) {
    const TempoIndex tempo(tempos, rate);
    const MeterIndex meter(meters);
    const auto frame_of = [&](Tick tick) {
        const auto absolute = tempo.frame(tick).value;
        return std::min(frames, absolute > start_frame ? absolute - start_frame : 0);
    };
    std::vector<ListeningSegment> result;
    for (auto start = ticks.start; start < ticks.end;) {
        const auto end = std::min(meter.next_bar(start), ticks.end);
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

ListeningStream::ListeningStream(std::span<const ListeningAnalyzer* const> analyzers, unsigned rate, unsigned channels)
    : analyzers_(analyzers.begin(), analyzers.end()), channels_(channels) {
    for (const auto* analyzer : analyzers_) {
        if (analyzer->needs_stereo && channels != 2)
            throw Error(ErrorCode::invalid, "The " + std::string(analyzer->id) + " analyzer requires a production-stereo render");
        accumulators_.push_back(analyzer->begin(rate, channels));
    }
}

ListeningStream::ListeningStream(ListeningStream&&) noexcept = default;
ListeningStream::~ListeningStream() = default;

void ListeningStream::feed(std::span<const std::int16_t> interleaved) {
    if (interleaved.size() % channels_) throw Error(ErrorCode::invalid, "Listening input must hold whole frames");
    for (auto& accumulator : accumulators_) accumulator->feed(interleaved);
    frames_ += interleaved.size() / channels_;
}

void ListeningStream::feed_float(std::span<const float> interleaved) {
    if (interleaved.size() % channels_) throw Error(ErrorCode::invalid, "Listening input must hold whole frames");
    for (auto& accumulator : accumulators_) accumulator->feed_float(interleaved);
    frames_ += interleaved.size() / channels_;
}

ListeningResult ListeningStream::finish(std::span<const ListeningSegment> segments) {
    if (frames_ == 0) throw Error(ErrorCode::invalid, "Listening analysis requires audio");
    if (segments.size() > listening_max_segments) throw Error(ErrorCode::limit, "Too many analysis segments");
    for (const auto& segment : segments)
        if (segment.frames.start >= segment.frames.end || segment.frames.end > frames_)
            throw Error(ErrorCode::invalid, "Analysis segments must be non-empty and inside the render");
    ListeningResult result;
    result.segments.resize(segments.size());
    const FrameRange whole{0, frames_};
    for (std::size_t a = 0; a < analyzers_.size(); ++a) {
        const auto* analyzer = analyzers_[a];
        const auto prepared = accumulators_[a]->finish();
        const auto prefix = std::string(analyzer->id) + '.';
        const auto append = [&](std::vector<Measure>& into, std::vector<Measure> measures) {
            for (auto& measure : measures) into.push_back({prefix + measure.name, measure.value});
        };
        append(result.whole, analyzer->measure(prepared.get(), whole, frames_));
        for (std::size_t i = 0; i < segments.size(); ++i)
            append(result.segments[i], analyzer->measure(prepared.get(), segments[i].frames, frames_));
        if (analyzer->events) {
            auto frames = analyzer->events(prepared.get(), whole, frames_);
            const auto total = frames.size();
            const bool truncated = total > listening_max_events;
            if (truncated) frames.resize(listening_max_events);
            result.events.push_back({analyzer->id, std::move(frames), total, truncated});
        }
        result.analyzers.push_back(analyzer->id);
    }
    accumulators_.clear();
    return result;
}

StreamedListening listen_production(const Project& project, RenderConfig config, const DeviceCatalog& devices,
                                    std::span<const ListeningAnalyzer* const> analyzers, bool bars,
                                    std::stop_token stop) {
    config.production_stereo = true;
    const auto render = prepare_production_render(project, config, devices, false, stop);
    ListeningStream stream(analyzers, config.sample_rate, 2);
    process_production_render(render, playback_block, stop, [&](std::span<const std::int16_t> pcm) {
        stream.feed(pcm);
    });
    StreamedListening result{config.sample_rate, render.ticks, render.start, stream.frames(), {}, {}};
    if (bars)
        result.segments = listening_bars(project.tempos, project.meters, render.ticks, render.start, result.frames,
                                         config.sample_rate);
    result.result = stream.finish(result.segments);
    return result;
}

ListeningResult listen(const OfflineAudio& audio, std::span<const ListeningAnalyzer* const> analyzers,
                       std::span<const ListeningSegment> segments, std::stop_token stop) {
    ListeningStream stream(analyzers, audio.sample_rate, audio.channels());
    const auto& samples = pcm(audio);
    const std::size_t chunk = 65536 * audio.channels();
    for (std::size_t at = 0; at < samples.size(); at += chunk) {
        check(stop);
        stream.feed(std::span(samples).subspan(at, std::min(chunk, samples.size() - at)));
    }
    return stream.finish(segments);
}

void write_listening(std::ostream& out, const ListeningResult& result, std::span<const ListeningSegment> segments,
                     const ListeningEventTiming* events) {
    write_body(out, result, segments, events);
}

void write_listening_comparison(std::ostream& out, const ListeningResult& a, std::span<const ListeningSegment> a_segments,
                                const ListeningResult& b, std::span<const ListeningSegment> b_segments,
                                const ListeningEventTiming* a_events, const ListeningEventTiming* b_events) {
    out << "{\"a\":";
    write_body(out, a, a_segments, a_events);
    out << ",\"b\":";
    write_body(out, b, b_segments, b_events);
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
                           std::span<const ListeningSegment> segments, const ListeningEventTiming* events) {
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
    write_body(out, mix, segments, events);
    out << ",\"stems\":[";
    for (std::size_t i = 0; i < stems.size(); ++i) {
        out << (i ? "," : "") << "{\"track\":" << stems[i].track << ",\"name\":" << std::quoted(stems[i].name)
            << ",\"listening\":";
        write_body(out, stems[i].result, segments, events);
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
            << ",\"requiresStereo\":" << (analyzer.needs_stereo ? "true" : "false")
            << ",\"reportsEvents\":" << (analyzer.events ? "true" : "false") << ",\"measures\":[";
        for (std::size_t j = 0; j < analyzer.measures.size(); ++j) {
            const auto& measure = analyzer.measures[j];
            out << (j ? "," : "") << "{\"name\":" << std::quoted(std::string(analyzer.id) + '.' + std::string(measure.name))
                << ",\"unit\":" << std::quoted(measure.unit);
            if (!measure.description.empty()) out << ",\"description\":" << std::quoted(measure.description);
            out << '}';
        }
        out << "]}";
    }
    out << "],\"maxSegments\":" << listening_max_segments << ",\"maxEvents\":" << listening_max_events << ",\"blockMilliseconds\":100}";
}

} // namespace kj
