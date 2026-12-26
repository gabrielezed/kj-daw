#pragma once

#include "../dsp/convolution.hpp"
#include "../dsp/dynamics.hpp"

#include <kj/devices.hpp>

#include <complex>
#include <cstdint>

// How kj.convolver turns an audio file into the impulse response that it plays. The device, its queries and its panel share this,
// so all of them tell the same story.
namespace kj::native::convolving {

constexpr double longest_seconds = 10; // As far back as a windowed render starts (ADR-047), and the longest tail of an effect.

struct Shape {
    double start{};                  // ms
    double length{longest_seconds * 1000}; // ms
    bool automatic{true};
};
struct Response {
    dsp::Taps taps;
    double gain{1};    // Of the automatic level.
    bool shortened{};  // The file goes on after the part in use.
};

// The kernel that converts between sample rates: flat up to 0.41 of the lower rate and 100 dB down from 0.59. Its phase is
// minimal, because an impulse response often starts at its very first sample. A symmetric kernel would ring before that,
// where a device without latency has no room.
class RateKernel {
public:
    static constexpr std::size_t reach = 40, density = 512; // Samples of the lower rate, and points for each.
    static const RateKernel& get() {
        static const RateKernel kernel;
        return kernel;
    }
    double at(double position) const noexcept {
        if (position < 0 || position >= static_cast<double>(reach)) return 0;
        const auto place = position * static_cast<double>(density);
        const auto index = static_cast<std::size_t>(place);
        return values_[index] + (values_[index + 1] - values_[index]) * (place - static_cast<double>(index));
    }

private:
    RateKernel() : values_(reach * density + 1) {
        constexpr std::size_t size = std::size_t{1} << 18, half = 20 * density;
        const dsp::Fourier<double> transform(size);
        std::vector<double> re(size), im(size);
        const auto bessel = [](double x) {
            double sum = 1, term = 1;
            for (int k = 1; k < 40; ++k) sum += term *= x * x / (4. * k * k);
            return sum;
        };
        constexpr double beta = 10.06;
        for (std::size_t i = 0; i <= 2 * half; ++i) {
            const auto t = (static_cast<double>(i) - static_cast<double>(half)) / static_cast<double>(density), edge = t / 20;
            const auto sinc = t == 0 ? 1 : std::sin(std::numbers::pi * t) / (std::numbers::pi * t);
            re[i] = sinc * bessel(beta * std::sqrt(std::max(0., 1 - edge * edge))) / bessel(beta);
        }
        // The minimum phase follows from the logarithm of the magnitude, by its folded cepstrum.
        transform.forward(re, im);
        const auto total = std::hypot(re[0], im[0]);
        for (std::size_t k = 0; k < size; ++k) {
            re[k] = std::log(std::max(1e-5, std::hypot(re[k], im[k]) / total)) / static_cast<double>(size);
            im[k] = 0;
        }
        transform.inverse(re, im);
        for (std::size_t i = 0; i < size; ++i) {
            re[i] *= i == 0 || i == size / 2 ? 1 : i < size / 2 ? 2 : 0;
            im[i] = 0;
        }
        transform.forward(re, im);
        for (std::size_t k = 0; k < size; ++k) {
            const auto value = std::polar(std::exp(re[k]) / static_cast<double>(size), im[k]);
            re[k] = value.real();
            im[k] = value.imag();
        }
        transform.inverse(re, im);
        double sum = 0;
        for (std::size_t i = 0; i < values_.size(); ++i) {
            const auto left = static_cast<double>(values_.size() - 1 - i) / static_cast<double>(4 * density);
            values_[i] = re[i] * (left < 1 ? .5 - .5 * std::cos(std::numbers::pi * left) : 1);
            sum += values_[i];
        }
        for (auto& value : values_) value *= static_cast<double>(density) / sum;
    }
    std::vector<double> values_;
};

// One channel of interleaved sound from frame `first`, at another rate. The gain keeps the frequency response the same.
inline std::vector<float> convert(std::span<const float> samples, std::size_t channels, std::size_t channel, std::size_t first,
                                  double from, double to, std::size_t frames) {
    const auto available = samples.size() / channels;
    std::vector<float> result(frames);
    if (from == to) {
        for (std::size_t i = 0; i < std::min(frames, available - first); ++i) result[i] = samples[(first + i) * channels + channel];
        return result;
    }
    const auto& kernel = RateKernel::get();
    const auto low = std::min(from, to), gain = low / to, step = low / from;
    for (std::size_t n = 0; n < frames; ++n) {
        const auto place = static_cast<double>(n) * from / to; // In samples of the file.
        double sum = 0;
        for (auto k = static_cast<std::int64_t>(std::floor(place)); k >= 0; --k) {
            const auto distance = (place - static_cast<double>(k)) * step;
            if (distance >= static_cast<double>(RateKernel::reach)) break;
            if (const auto at = first + static_cast<std::size_t>(k); at < available)
                sum += kernel.at(distance) * static_cast<double>(samples[at * channels + channel]);
        }
        result[n] = static_cast<float>(gain * sum);
    }
    return result;
}

// The gain that makes music through a response about as loud as before. The weight falls 3 dB per octave between 40 Hz and 10 kHz.
// It works on the spectrum, where the same response weighs the same at every rate.
inline double level_gain(const dsp::Taps& taps, double rate) {
    std::size_t size = 8'192;
    while (size < taps.size()) size *= 2;
    const dsp::Fourier<double> transform(size);
    std::vector<double> re(size), im(size);
    std::ranges::copy(taps.side(0), re.begin());
    std::ranges::copy(taps.side(1), im.begin()); // Both sides at once: the mirrored bins hold their sum.
    transform.forward(re, im);
    double heard = 0, flat = 0;
    for (std::size_t k = 1; k < size / 2; ++k) {
        const auto frequency = static_cast<double>(k) * rate / static_cast<double>(size);
        const auto weight = frequency / (frequency * frequency + 40. * 40) / (1 + std::pow(frequency / 10'000, 4));
        const auto m = size - k;
        flat += weight;
        heard += weight * (re[k] * re[k] + im[k] * im[k] + re[m] * re[m] + im[m] * im[m]) / 4;
    }
    return heard > 0 ? std::clamp(std::sqrt(flat / heard), .001, 1000.) : 1;
}

// The part of the file in use at the rate of the session, with its fade and its level.
inline Response prepare(const ResolvedAudioAsset& audio, double rate, const Shape& shape) {
    Response response;
    const auto available = audio.samples.size() / audio.channels;
    if (!available) return response;
    const auto from = static_cast<double>(audio.rate);
    const auto first = std::min(available - 1, static_cast<std::size_t>(std::llround(shape.start / 1000 * from)));
    const auto extra = from == rate ? 0. : static_cast<double>(RateKernel::reach) * rate / std::min(from, rate);
    const auto whole = static_cast<std::size_t>(std::ceil(static_cast<double>(available - first) * rate / from + extra));
    const auto wanted = std::max<std::size_t>(1, static_cast<std::size_t>(std::llround(std::min(shape.length / 1000, longest_seconds) * rate)));
    response.shortened = wanted < static_cast<std::size_t>(static_cast<double>(available - first) * rate / from);
    const auto frames = std::min(whole, wanted);
    response.taps.left = convert(audio.samples, audio.channels, 0, first, from, rate, frames);
    if (audio.channels > 1) response.taps.right = convert(audio.samples, audio.channels, 1, first, from, rate, frames);

    std::array<std::vector<float>*, 2> sides{&response.taps.left, &response.taps.right};
    const std::size_t count = audio.channels > 1 ? 2 : 1;
    if (response.shortened) {
        const auto fade = std::min(frames / 4, static_cast<std::size_t>(rate / 20));
        for (std::size_t c = 0; c < count; ++c)
            for (std::size_t i = 0; i < fade; ++i)
                (*sides[c])[frames - 1 - i] *= static_cast<float>(.5 - .5 * std::cos(std::numbers::pi * (static_cast<double>(i) + .5) / static_cast<double>(fade)));
    }
    // An end more than 120 dB below the whole only costs time.
    double total = 0;
    for (std::size_t c = 0; c < count; ++c) for (const auto x : *sides[c]) total += static_cast<double>(x) * static_cast<double>(x);
    auto used = frames;
    for (double rest = 0; used > 1; --used) {
        for (std::size_t c = 0; c < count; ++c) rest += static_cast<double>((*sides[c])[used - 1]) * static_cast<double>((*sides[c])[used - 1]);
        if (rest > total * 1e-12) break;
    }
    for (std::size_t c = 0; c < count; ++c) sides[c]->resize(used);

    if (shape.automatic && total > 0) {
        response.gain = level_gain(response.taps, rate);
        for (std::size_t c = 0; c < count; ++c) for (auto& x : *sides[c]) x = static_cast<float>(static_cast<double>(x) * response.gain);
    }
    return response;
}

inline void delay(dsp::Taps& taps, std::size_t frames) {
    taps.left.insert(taps.left.begin(), frames, 0.f);
    if (!taps.right.empty()) taps.right.insert(taps.right.begin(), frames, 0.f);
}

// The two responses as the device blends them. A slot without audio stays empty.
struct Pair {
    std::array<Response, 2> slots;
    bool has(std::size_t slot) const noexcept { return slots[slot].taps.size() != 0; }
    // The share of B: a slot that is alone plays in full.
    double share(double blend) const noexcept { return !has(0) ? 1. : !has(1) ? 0. : blend; }
};
inline Pair prepare_pair(std::span<const ResolvedAudioAsset> audio, double rate, const Shape& shape, double delay_b, bool invert_b) {
    Pair pair;
    for (const auto& item : audio) pair.slots[item.binding == "ir-b" ? 1 : 0] = prepare(item, rate, shape);
    if (invert_b)
        for (auto* side : {&pair.slots[1].taps.left, &pair.slots[1].taps.right}) for (auto& x : *side) x = -x;
    // A device without latency cannot play B early, so a negative delay holds A back.
    if (pair.has(0) && pair.has(1) && delay_b != 0)
        delay(pair.slots[delay_b > 0 ? 1 : 0].taps, static_cast<std::size_t>(std::llround(std::abs(delay_b) / 1000 * rate)));
    for (auto& slot : pair.slots) { // The delay must not reach past the declared limit.
        const auto limit = static_cast<std::size_t>(longest_seconds * rate);
        if (slot.taps.left.size() > limit) slot.taps.left.resize(limit);
        if (slot.taps.right.size() > limit) slot.taps.right.resize(limit);
    }
    return pair;
}

// The frequency response at one frequency.
inline std::complex<double> spectrum(std::span<const float> taps, double rate, double frequency) {
    const auto turn = std::polar(1., -2 * std::numbers::pi * frequency / rate);
    std::complex<double> phase{1}, sum{};
    for (std::size_t i = 0; i < taps.size(); ++i) {
        if (i % 1024 == 0) phase = std::polar(1., -2 * std::numbers::pi * std::fmod(frequency / rate * static_cast<double>(i), 1.));
        sum += static_cast<double>(taps[i]) * phase;
        phase *= turn;
    }
    return sum;
}

} // namespace kj::native::convolving
