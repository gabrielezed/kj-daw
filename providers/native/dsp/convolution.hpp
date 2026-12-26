#pragma once

#include "fft.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <vector>

namespace kj::native::dsp {

// An impulse response for a stereo sound: left to left and right to right. Without `right` both sides use `left`.
struct Taps {
    std::vector<float> left, right{};
    std::size_t size() const noexcept { return left.size(); }
    const std::vector<float>& side(std::size_t channel) const noexcept { return channel && !right.empty() ? right : left; }
};

// Convolution of one stereo sound with one or several long impulse responses, without latency. A direct filter computes the first
// 64 taps. The rest is divided into partitions of growing size, whose sound is ready before it is due (Gardner, "Efficient
// Convolution without Input-Output Delay", 1995). The responses share the spectra of the input.
//
// All work happens at fixed frames, in steps of about equal size, so the result does not depend on how a host divides its blocks and
// no block pays for a long transform. Only the constructor allocates.
class Convolution {
public:
    static constexpr std::size_t tick = 64;
    static constexpr std::size_t most = 2; // Responses.
    // Left and right of each response.
    using Output = std::array<std::array<std::array<float, tick>, 2>, most>;

    explicit Convolution(std::span<const Taps> responses) : count_(std::min(responses.size(), most)) {
        for (std::size_t r = 0; r < count_; ++r) {
            length_ = std::max(length_, responses[r].size());
            for (std::size_t c = 0; c < 2; ++c) {
                const auto& taps = responses[r].side(c);
                heads_[r] = std::max(heads_[r], std::min(taps.size(), tick));
                std::copy_n(taps.begin(), std::min(taps.size(), tick), head_[r][c].begin());
            }
        }
        // A partition starts two of its blocks into the response: one block collects the input and one is the time to compute.
        // The first size computes at once and starts after one block.
        constexpr std::array<std::size_t, 4> starts{tick, 16 * tick, 128 * tick, ~std::size_t{}};
        constexpr std::array<std::size_t, 3> blocks{tick, 8 * tick, 64 * tick};
        for (std::size_t i = 0; i < blocks.size(); ++i)
            if (length_ > starts[i]) tiers_.emplace_back(responses.first(count_), blocks[i], starts[i], starts[i + 1]);
    }
    std::size_t length() const noexcept { return length_; }

    void clear() noexcept {
        for (auto& line : recent_) line.fill(0);
        for (auto& tier : tiers_) tier.clear();
        at_ = 0;
    }
    // How many frames fit before the next step of the work.
    std::size_t room() const noexcept { return tick - at_; }

    // At most room() frames.
    void process(std::span<const float> left, std::span<const float> right, Output& output) noexcept {
        const auto frames = left.size();
        std::ranges::copy(left, recent_[0].begin() + static_cast<std::ptrdiff_t>(tick + at_));
        std::ranges::copy(right, recent_[1].begin() + static_cast<std::ptrdiff_t>(tick + at_));
        for (std::size_t r = 0; r < count_; ++r)
            for (std::size_t c = 0; c < 2; ++c) {
                auto* const __restrict sum = output[r][c].data();
                std::fill_n(sum, frames, 0.f);
                // The order of the additions of a frame never changes, so neither does its rounding.
                for (std::size_t k = 0; k < heads_[r]; ++k) {
                    const auto tap = head_[r][c][k];
                    const auto* const __restrict sound = recent_[c].data() + tick + at_ - k;
                    for (std::size_t i = 0; i < frames; ++i) sum[i] += tap * sound[i];
                }
                for (const auto& tier : tiers_) {
                    if (!tier.parts(r)) continue;
                    const auto* const __restrict sound = tier.ready(r, c);
                    for (std::size_t i = 0; i < frames; ++i) sum[i] += sound[i];
                }
            }
        for (auto& tier : tiers_) tier.collect(left, right);
        at_ += frames;
        if (at_ < tick) return;
        at_ = 0;
        for (auto& line : recent_) std::copy_n(line.begin() + tick, tick, line.begin());
        for (auto& tier : tiers_) tier.advance();
    }

private:
    // The partitions of one size.
    class Tier {
    public:
        Tier(std::span<const Taps> responses, std::size_t block, std::size_t start, std::size_t end)
            : block_(block), bins_(block + 1), count_(responses.size()), transform_(2 * block), re_(2 * block), im_(2 * block) {
            const auto scale = 1 / static_cast<float>(2 * block);
            for (std::size_t r = 0; r < count_; ++r) {
                const auto& taps = responses[r];
                parts_[r] = (std::max(std::min(taps.size(), end), start) - start + block - 1) / block;
                longest_ = std::max(longest_, parts_[r]);
                kernels_[r].resize(parts_[r] * part_values());
                for (std::size_t part = 0; part < parts_[r]; ++part) {
                    std::ranges::fill(re_, 0.f);
                    std::ranges::fill(im_, 0.f);
                    const auto from = start + part * block;
                    for (std::size_t i = from; i < std::min(taps.size(), from + block); ++i) {
                        re_[i - from] = scale * taps.side(0)[i];
                        im_[i - from] = scale * taps.side(1)[i];
                    }
                    transform_.forward(re_, im_);
                    split(kernels_[r].data() + part * part_values());
                }
                for (auto& side : sounds_) side[r].resize(2 * block);
                units_ += parts_[r] ? parts_[r] + 1 + transform_.steps() : 0;
            }
            units_ += transform_.steps() + 1;
            spectra_.resize(longest_ * part_values());
            sum_.resize(part_values());
            for (auto& line : input_) line.resize(2 * block);
            done_ = units_;
        }
        std::size_t parts(std::size_t response) const noexcept { return parts_[response]; }
        void clear() noexcept {
            std::ranges::fill(spectra_, 0.f);
            for (auto& line : input_) std::ranges::fill(line, 0.f);
            for (auto& side : sounds_) for (auto& sound : side) std::ranges::fill(sound, 0.f);
            at_ = newest_ = side_ = 0;
            done_ = units_;
        }
        const float* ready(std::size_t response, std::size_t channel) const noexcept { return sounds_[side_][response].data() + channel * block_ + at_; }
        void collect(std::span<const float> left, std::span<const float> right) noexcept {
            const auto place = static_cast<std::ptrdiff_t>(block_ + at_);
            std::ranges::copy(left, input_[0].begin() + place);
            std::ranges::copy(right, input_[1].begin() + place);
            at_ += left.size();
        }
        // After each tick.
        void advance() noexcept {
            if (block_ > tick) run((units_ * at_ + block_ - 1) / block_);
            if (at_ < block_) return;
            at_ = 0;
            if (block_ > tick) side_ = 1 - side_; // What was computed in this block is due in the next one.
            newest_ = newest_ ? newest_ - 1 : longest_ - 1;
            std::ranges::copy(input_[0], re_.begin());
            std::ranges::copy(input_[1], im_.begin());
            for (auto& line : input_) std::copy_n(line.begin() + static_cast<std::ptrdiff_t>(block_), block_, line.begin());
            done_ = 0;
            if (block_ > tick) return;
            run(units_);
            side_ = 1 - side_;
        }

    private:
        // Real and imaginary parts of the left and of the right side, from zero to half the rate.
        std::size_t part_values() const noexcept { return 4 * bins_; }

        void run(std::size_t until) noexcept { while (done_ < until) step(done_++); }
        void step(std::size_t unit) noexcept {
            const auto steps = transform_.steps();
            if (unit < steps) return transform_.step(unit, re_, im_);
            if (unit == steps) return split(spectra_.data() + newest_ * part_values());
            unit -= steps + 1;
            for (std::size_t r = 0; r < count_; ++r) {
                if (!parts_[r]) continue;
                const auto units = parts_[r] + 1 + steps;
                if (unit >= units) { unit -= units; continue; }
                if (unit < parts_[r]) return multiply(r, unit);
                unit -= parts_[r];
                if (unit == 0) return join();
                transform_.step(unit - 1, im_, re_); // The inverse: both parts exchanged.
                if (unit == steps) {
                    auto& sound = sounds_[1 - side_][r];
                    std::copy_n(re_.begin() + static_cast<std::ptrdiff_t>(block_), block_, sound.begin());
                    std::copy_n(im_.begin() + static_cast<std::ptrdiff_t>(block_), block_, sound.begin() + static_cast<std::ptrdiff_t>(block_));
                }
                return;
            }
        }
        // Left and right were transformed as the two parts of one complex signal.
        void split(float* values) const noexcept {
            auto *a = values, *b = a + bins_, *c = b + bins_, *d = c + bins_;
            const auto size = 2 * block_;
            for (std::size_t k = 0; k < bins_; ++k) {
                const auto mirrored = (size - k) % size;
                a[k] = (re_[k] + re_[mirrored]) / 2;
                b[k] = (im_[k] - im_[mirrored]) / 2;
                c[k] = (im_[k] + im_[mirrored]) / 2;
                d[k] = (re_[mirrored] - re_[k]) / 2;
            }
        }
        void join() noexcept {
            const auto *a = sum_.data(), *b = a + bins_, *c = b + bins_, *d = c + bins_;
            const auto size = 2 * block_;
            for (std::size_t k = 0; k < bins_; ++k) {
                const auto mirrored = (size - k) % size;
                re_[mirrored] = a[k] + d[k];
                im_[mirrored] = c[k] - b[k];
                re_[k] = a[k] - d[k];
                im_[k] = b[k] + c[k];
            }
        }
        void multiply(std::size_t response, std::size_t part) noexcept {
            if (part == 0) std::ranges::fill(sum_, 0.f);
            const auto* kernel = kernels_[response].data() + part * part_values();
            const auto* spectrum = spectra_.data() + (newest_ + part) % longest_ * part_values();
            for (std::size_t c = 0; c < 2; ++c) {
                const auto offset = 2 * c * bins_;
                auto *const __restrict re = sum_.data() + offset, *const __restrict im = re + bins_;
                const auto *const __restrict x = spectrum + offset, *const __restrict y = x + bins_;
                const auto *const __restrict a = kernel + offset, *const __restrict b = a + bins_;
                for (std::size_t k = 0; k < bins_; ++k) {
                    re[k] += a[k] * x[k] - b[k] * y[k];
                    im[k] += a[k] * y[k] + b[k] * x[k];
                }
            }
        }

        std::size_t block_, bins_, count_, longest_{}, units_{}, done_{}, at_{}, newest_{}, side_{};
        std::array<std::size_t, most> parts_{};
        Fourier<float> transform_;
        std::vector<float> re_, im_, spectra_, sum_;
        std::array<std::vector<float>, 2> input_;
        std::array<std::vector<float>, most> kernels_;
        std::array<std::array<std::vector<float>, most>, 2> sounds_; // One is played while the other is computed.
    };

    std::size_t count_, length_{}, at_{};
    std::array<std::size_t, most> heads_{};
    std::array<std::array<std::array<float, tick>, 2>, most> head_{};
    std::array<std::array<float, 2 * tick>, 2> recent_{};
    std::vector<Tier> tiers_;
};

} // namespace kj::native::dsp
