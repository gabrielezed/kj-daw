#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// A delay line whose read position can move continuously. Shared by the native delay (MIX-014) and the native
// modulation effect (MIX-015). Storage is allocated once by prepare() off the audio thread; push, sample and the
// interpolated taps are real-time operations.
namespace kj::native::dsp {

class ModulatedDelay {
public:
    // Allocates the ring. Call off the audio thread, before clear() or push().
    void prepare(std::size_t capacity) {
        capacity_ = std::max<std::size_t>(capacity, 4);
        line_.assign(capacity_, 0.f);
        cursor_ = 0;
    }
    std::size_t capacity() const noexcept { return capacity_; }
    bool prepared() const noexcept { return capacity_ != 0; }

    void clear() noexcept {
        std::fill(line_.begin(), line_.end(), 0.f);
        cursor_ = 0;
    }

    // Writes one sample at the cursor and advances it.
    void push(float value) noexcept {
        if (!capacity_) return;
        line_[cursor_] = value;
        if (++cursor_ == capacity_) cursor_ = 0;
    }

    // Sample at an integer age in frames. Age zero is the most recently pushed sample; age one is the previous.
    // Out-of-range ages return silence rather than wrapping into newer history.
    float sample(std::size_t age) const noexcept {
        if (!capacity_ || age >= capacity_) return 0.f;
        auto index = cursor_ + capacity_ - 1 - age;
        if (index >= capacity_) index -= capacity_;
        return line_[index];
    }

    // Linear interpolation at a fractional age.
    float tap_linear(double age) const noexcept {
        if (!capacity_) return 0.f;
        if (!(age > 0.)) return sample(0);
        const auto whole = static_cast<std::size_t>(age);
        if (whole >= capacity_) return 0.f;
        const auto frac = static_cast<float>(age - static_cast<double>(whole));
        const auto next = sample(whole + 1);
        return std::lerp(sample(whole), next, frac);
    }

    // Catmull-Rom cubic interpolation at a fractional age. Smoother and brighter than linear interpolation when
    // the read position moves, and exact on whole frames.
    float tap_cubic(double age) const noexcept {
        if (!capacity_) return 0.f;
        if (!(age > 0.)) return sample(0);
        const auto whole = static_cast<std::size_t>(age);
        if (whole >= capacity_) return 0.f;
        const auto t = static_cast<float>(age - static_cast<double>(whole));
        const auto x1 = sample(whole);
        if (t == 0.f) return x1;
        const auto x0 = whole == 0 ? x1 : sample(whole - 1);
        const auto x2 = sample(whole + 1);
        const auto x3 = sample(whole + 2);
        const auto c0 = x1;
        const auto c1 = .5f * (x2 - x0);
        const auto c2 = x0 - 2.5f * x1 + 2.f * x2 - .5f * x3;
        const auto c3 = .5f * (x3 - x0) + 1.5f * (x1 - x2);
        return ((c3 * t + c2) * t + c1) * t + c0;
    }

private:
    std::vector<float> line_;
    std::size_t cursor_{};
    std::size_t capacity_{};
};

} // namespace kj::native::dsp
