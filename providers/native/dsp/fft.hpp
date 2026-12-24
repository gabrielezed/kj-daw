#pragma once

#include <cmath>
#include <cstddef>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace kj::native::dsp {

// A complex Fourier transform of a power of two, with real and imaginary parts in separate arrays. It is divided into stages of
// equal work, so an audio thread can spread a long one over many blocks. Only the constructor allocates.
template<class Real> class Fourier {
public:
    explicit Fourier(std::size_t size) : size_(size), order_(size), cosines_(size), sines_(size) {
        while ((std::size_t{1} << stages_) < size) ++stages_;
        for (std::size_t i = 0; i < size; ++i)
            for (std::size_t bit = 0; bit < stages_; ++bit)
                if (i >> bit & 1) order_[i] |= std::size_t{1} << (stages_ - 1 - bit);
        // The factors of each stage lie next to each other, from position `half`.
        for (std::size_t half = 1; half < size; half *= 2)
            for (std::size_t k = 0; k < half; ++k) {
                const auto angle = -std::numbers::pi * static_cast<double>(k) / static_cast<double>(half);
                cosines_[half + k] = static_cast<Real>(std::cos(angle));
                sines_[half + k] = static_cast<Real>(std::sin(angle));
            }
        for (std::size_t i = 0; i < size; ++i) order_[i] = i < order_[i] ? order_[i] : i; // Each pair is exchanged once.
    }
    std::size_t size() const noexcept { return size_; }
    // Steps of one transform: the reordering and then the stages.
    std::size_t steps() const noexcept { return stages_ + 1; }
    void step(std::size_t index, std::span<Real> re, std::span<Real> im) const noexcept {
        if (index == 0) {
            for (std::size_t i = 0; i < size_; ++i)
                if (order_[i] != i) {
                    std::swap(re[i], re[order_[i]]);
                    std::swap(im[i], im[order_[i]]);
                }
            return;
        }
        const auto half = std::size_t{1} << (index - 1);
        const auto *c = cosines_.data() + half, *s = sines_.data() + half;
        for (std::size_t start = 0; start < size_; start += 2 * half) {
            auto *ar = re.data() + start, *ai = im.data() + start, *br = ar + half, *bi = ai + half;
            for (std::size_t k = 0; k < half; ++k) {
                const auto x = br[k] * c[k] - bi[k] * s[k], y = br[k] * s[k] + bi[k] * c[k];
                br[k] = ar[k] - x;
                bi[k] = ai[k] - y;
                ar[k] += x;
                ai[k] += y;
            }
        }
    }
    void forward(std::span<Real> re, std::span<Real> im) const noexcept { for (std::size_t i = 0; i < steps(); ++i) step(i, re, im); }
    // Without the division by the size. The inverse is the forward transform with both parts exchanged.
    void inverse(std::span<Real> re, std::span<Real> im) const noexcept { forward(im, re); }

private:
    std::size_t size_, stages_{};
    std::vector<std::size_t> order_;
    std::vector<Real> cosines_, sines_;
};

} // namespace kj::native::dsp
