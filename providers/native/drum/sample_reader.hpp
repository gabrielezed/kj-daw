#pragma once

#include <kj/devices.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <stop_token>
#include <vector>

// Reads a sample at any speed without folding its highs back into the audible band. Copies at half, a quarter and so on of the
// rate cover the octaves, and a windowed sinc with a moving cutoff covers the range between two of them.
namespace kj::native::drumming {

inline double kaiser(double x, double beta) noexcept { // x from -1 to 1
    const auto bessel = [](double v) {
        double sum = 1, term = 1;
        for (int k = 1; k < 40; ++k) { term *= v / (2 * k) * v / (2 * k); sum += term; }
        return sum;
    };
    return std::abs(x) >= 1 ? 0. : bessel(beta * std::sqrt(1 - x * x)) / bessel(beta);
}
inline double sinc(double x) noexcept { return std::abs(x) < 1e-12 ? 1. : std::sin(std::numbers::pi * x) / (std::numbers::pi * x); }

class SincBank {
public:
    static constexpr std::size_t taps = 48, phases = 128, cutoffs = 17;
    SincBank() : table_(cutoffs * (phases + 1) * taps) {
        for (std::size_t c = 0; c < cutoffs; ++c) {
            // Below the edge by half of the transition, except at normal speed, where whole positions read the source unchanged.
            const auto speed = std::exp2(static_cast<double>(c) / (cutoffs - 1));
            const auto cutoff = c ? 1 / speed - .08 : 1.;
            for (std::size_t p = 0; p <= phases; ++p) {
                auto* row = table_.data() + (c * (phases + 1) + p) * taps;
                double sum = 0;
                std::array<double, taps> exact{};
                for (std::size_t i = 0; i < taps; ++i) {
                    const auto x = static_cast<double>(i) - (taps / 2 - 1) - static_cast<double>(p) / phases;
                    sum += exact[i] = sinc(cutoff * x) * kaiser(x / (taps / 2), 7);
                }
                for (std::size_t i = 0; i < taps; ++i) row[i] = static_cast<float>(exact[i] / sum);
            }
        }
    }
    const float* row(std::size_t cutoff, std::size_t phase) const noexcept { return table_.data() + (cutoff * (phases + 1) + phase) * taps; }
    // The first cutoff that keeps a speed from 1 to 2 clean.
    static std::size_t cutoff_for(double speed) noexcept {
        return speed <= 1.0001 ? 0 : std::min(cutoffs - 1, static_cast<std::size_t>(std::ceil(std::log2(speed) * (cutoffs - 1))));
    }
private:
    std::vector<float> table_;
};
inline const SincBank& sinc_bank() { static const SincBank bank; return bank; }

class SampleReader {
public:
    static constexpr std::size_t most_levels = 7;

    SampleReader(const ResolvedAudioAsset& audio, std::stop_token stop)
        : owner_(audio.owner), bank_(&sinc_bank()), rate_(audio.rate), channels_(audio.channels) {
        levels_[0] = {audio.samples.data(), static_cast<std::int64_t>(audio.samples.size() / audio.channels)};
        constexpr int reach = 47;
        std::array<float, 2 * reach + 1> filter{};
        double sum = 0;
        std::array<double, 2 * reach + 1> exact{};
        for (int i = -reach; i <= reach; ++i) sum += exact[static_cast<std::size_t>(i + reach)] = sinc(.46 * i) * kaiser(i / (reach + 1.), 7);
        for (std::size_t i = 0; i < filter.size(); ++i) filter[i] = static_cast<float>(exact[i] / sum);
        while (count_ < most_levels && levels_[count_ - 1].frames > 256) {
            const auto from = levels_[count_ - 1];
            const auto frames = (from.frames + 1) / 2;
            auto& half = stored_[count_];
            half.resize(static_cast<std::size_t>(frames) * channels_);
            for (std::int64_t n = 0; n < frames; ++n) {
                if (n % 65'536 == 0 && stop.stop_requested()) return;
                for (unsigned c = 0; c < channels_; ++c) {
                    float value = 0;
                    const auto low = std::max<std::int64_t>(-reach, -2 * n), high = std::min<std::int64_t>(reach, from.frames - 1 - 2 * n);
                    for (auto i = low; i <= high; ++i)
                        value += filter[static_cast<std::size_t>(i + reach)] * from.data[static_cast<std::size_t>((2 * n + i) * channels_ + c)];
                    half[static_cast<std::size_t>(n * channels_ + c)] = value;
                }
            }
            levels_[count_++] = {half.data(), frames};
        }
    }
    unsigned rate() const noexcept { return rate_; }
    unsigned channels() const noexcept { return channels_; }
    std::int64_t frames() const noexcept { return levels_[0].frames; }

    struct Speed { std::size_t level, cutoff; double scale; };
    // How to read for a number of source frames per output frame.
    Speed speed(double step) const noexcept {
        Speed chosen{0, 0, 1};
        while (step >= 2 && chosen.level + 1 < count_) { step /= 2; chosen.scale /= 2; ++chosen.level; }
        chosen.cutoff = SincBank::cutoff_for(std::min(step, 2.));
        return chosen;
    }
    // One value for each channel; the second is zero for a mono sample.
    std::array<float, 2> read(const Speed& speed, double place) const noexcept {
        const auto& level = levels_[speed.level];
        const auto x = place * speed.scale, whole = std::floor(x);
        if (x == whole && !speed.cutoff && !speed.level) { // The usual case: a sample at its own speed.
            std::array<float, 2> exact{};
            for (unsigned c = 0; c < channels_; ++c) exact[c] = level.data[static_cast<std::size_t>(whole) * channels_ + c];
            return exact;
        }
        const auto phase = (x - whole) * SincBank::phases;
        const auto p = std::min(static_cast<std::size_t>(phase), SincBank::phases - 1);
        const auto mix = static_cast<float>(phase - static_cast<double>(p));
        const auto *a = bank_->row(speed.cutoff, p), *b = bank_->row(speed.cutoff, p + 1);
        const auto first = static_cast<std::int64_t>(whole) - static_cast<std::int64_t>(SincBank::taps / 2 - 1);
        std::array<float, SincBank::taps> weights;
        for (std::size_t i = 0; i < SincBank::taps; ++i) weights[i] = a[i] + mix * (b[i] - a[i]);
        std::array<std::array<float, SincBank::taps>, 2> near{};
        const auto low = std::max<std::int64_t>(0, -first);
        const auto high = std::min<std::int64_t>(SincBank::taps, level.frames - first);
        for (auto i = low; i < high; ++i)
            for (unsigned c = 0; c < channels_; ++c) near[c][static_cast<std::size_t>(i)] = level.data[static_cast<std::size_t>((first + i) * channels_ + c)];
        std::array<float, 2> out{};
        for (unsigned c = 0; c < channels_; ++c) {
            std::array<float, 4> lanes{}; // Four sums side by side let every compiler use its vector unit.
            for (std::size_t i = 0; i < SincBank::taps; i += 4)
                for (std::size_t k = 0; k < 4; ++k) lanes[k] += near[c][i + k] * weights[i + k];
            out[c] = lanes[0] + lanes[1] + lanes[2] + lanes[3];
        }
        return out;
    }

private:
    struct Level { const float* data{}; std::int64_t frames{}; };
    std::shared_ptr<const void> owner_;
    const SincBank* bank_;
    unsigned rate_, channels_;
    std::array<Level, most_levels> levels_{};
    std::array<std::vector<float>, most_levels> stored_{};
    std::size_t count_{1};
};

} // namespace kj::native::drumming
