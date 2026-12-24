#pragma once

#include "../dsp/fft.hpp"
#include "bands.hpp"

#include <bit>
#include <cstdint>

namespace kj::native::eq {

// What the kernels are made of.
struct Layout {
    struct Entry {
        bool on{};
        Band band{};
        Placement placement{};
        double range{}; // Zero for a static band.
        bool operator==(const Entry&) const = default;
    };
    std::array<Entry, band_count> bands{};
    bool operator==(const Layout&) const = default;
};

// The linear-phase mode: the magnitude of all bands as one symmetric impulse response, by partitioned convolution. All work runs
// on the thread that processes the sound, in small steps at fixed frames. So a result depends neither on a worker nor on how
// the host divides its blocks, a render equals playback, and no single block has to pay for a long transform.
//
// Left and right travel as the two parts of one complex signal z. Any mix of stereo, left, right, mid and side bands is then
// a * z + b * conj(z), so all placements share one convolution and one latency.
class LinearPhase {
public:
    static constexpr std::size_t tick = 16; // Frames of one call.
    static constexpr std::size_t build_blocks = 2, fade_blocks = 2; // For the kernels of static bands, and for a crossfade.
    using Frames = std::array<std::array<double, 2>, tick>;
    using Amounts = std::array<double, band_count>; // How much of its range each band uses, from 0 to 1.

    // `half_length` is the delay of the impulse response. `dynamic` reserves the memory for bands with a range.
    LinearPhase(double rate, std::size_t half_length, std::size_t block, bool dynamic)
        : rate_(rate), block_(block), length_(2 * half_length), parts_(length_ / block), sets_(dynamic ? band_count + 1 : 1),
          long_(length_), short_(2 * block), tangent_(half_length + 1), window_(length_), power_(half_length + 1) {
        for (std::size_t i = 0; i <= half_length; ++i) tangent_[i] = place(static_cast<double>(i) / static_cast<double>(length_), 1);
        // The middle half stays as it is and both ends fade out, so only a response longer than the kernel changes.
        for (std::size_t i = 0; i < length_; ++i) {
            const auto edge = 4 * std::min(static_cast<double>(i), static_cast<double>(length_ - i)) / static_cast<double>(length_);
            window_[i] = edge >= 1 ? 1 : .5 - .5 * std::cos(std::numbers::pi * edge);
        }
        for (auto* matrix : {&matrix_, &still_}) for (auto& row : *matrix) row.resize(half_length + 1);
        for (auto* line : {&re_, &im_}) line->resize(length_);
        for (auto& bundle : bundles_) bundle.values.resize(sets_ * 2 * part_values());
        spectra_.resize(2 * part_values());
        for (auto& line : input_) line.resize(2 * block);
        for (auto* line : {&fast_re_, &fast_im_}) line->resize(2 * block);
        for (auto& side : outputs_) side.resize(2 * sets_ * 2 * block);
        pace_ = steps_of_set(false);
    }

    // Frames from input to output: one block is collected, one computed, and then the middle of the impulse response is due.
    static constexpr std::size_t latency(std::size_t half_length, std::size_t block) noexcept { return half_length + 2 * block; }
    // Blocks from a new layout to the middle of its crossfade, while no band is dynamic.
    static constexpr std::size_t reaction = build_blocks + 1 + fade_blocks / 2 + 1;

    // Computes the kernels at once. Not for the audio thread.
    void start(const Layout& layout) noexcept {
        begin(layout);
        while (building_) build();
        std::swap(active_, next_);
        ready_ = fading_ = false;
    }
    void clear() noexcept {
        std::ranges::fill(spectra_, 0.f);
        for (auto& line : input_) std::ranges::fill(line, 0.f);
        for (auto& side : outputs_) std::ranges::fill(side, 0.f);
        if (std::exchange(fading_, false)) std::swap(active_, next_);
        at_ = newest_ = 0;
        computing_ = playing_ = {};
    }
    // True at the frames where a new layout can be taken.
    bool boundary() const noexcept { return at_ == 0; }
    // The kernels follow this layout as soon as they are computed. `now` leaves out the crossfade, for a start from silence.
    void aim(const Layout& layout, bool now) noexcept {
        if (building_ || ready_ || fading_ || layout == bundles_[active_].layout) return;
        begin(layout);
        sudden_ = now;
    }
    // Each tick calls pull() before its first frame and push() after its last one. The sound that leaves never depends on the
    // sound that enters in the same tick, so the host may divide a tick over two blocks.
    // `from` and `to` are the amounts for the sound that leaves, at the start and at the end of these frames.
    void pull(Frames& sound, const Amounts& from, const Amounts& to) noexcept {
        if (at_ == 0) turn();
        // The units of a block are spread evenly over its frames.
        const auto due = (computing_.units * (at_ + tick) + block_ - 1) / block_;
        while (computing_.done < due) convolve(computing_.done++);
        if (building_)
            for (progress_ += pace_ * tick; building_ && progress_ >= build_blocks * block_; progress_ -= build_blocks * block_) build();

        sound = {};
        for (std::size_t version = 0; version < playing_.versions; ++version)
            for (std::size_t set = 0; set < sets_; ++set) {
                if (!(playing_.sets[version] >> set & 1)) continue;
                const auto begin = set ? from[set - 1] : 1., step = ((set ? to[set - 1] : 1.) - begin) / static_cast<double>(tick);
                if (begin == 0 && step == 0) continue;
                const auto* left = output(side_, version, set) + at_;
                const auto* right = left + block_;
                for (std::size_t i = 0; i < tick; ++i) {
                    auto gain = begin + step * static_cast<double>(i + 1);
                    if (playing_.versions == 2) {
                        const auto share = (static_cast<double>(playing_.fade * block_ + at_ + i) + .5) / static_cast<double>(fade_blocks * block_);
                        gain *= version ? share : 1 - share;
                    }
                    sound[i][0] += gain * static_cast<double>(left[i]);
                    sound[i][1] += gain * static_cast<double>(right[i]);
                }
            }
    }
    void push(const Frames& sound) noexcept {
        for (std::size_t i = 0; i < tick; ++i)
            for (std::size_t c = 0; c < 2; ++c) input_[c][block_ + at_ + i] = static_cast<float>(sound[i][c]);
        at_ = at_ + tick == block_ ? 0 : at_ + tick;
    }

private:
    static constexpr std::size_t slices = 16, group = 4;

    // Kernels of one layout: for each set, a and b of each part, as spectra. The first set is the sound of the static bands. Each
    // other one is what a dynamic band adds at its full range.
    struct Bundle {
        Layout layout{};
        std::uint32_t sets{1};
        bool mixed{}; // b is not zero.
        std::vector<float> values{};
    };
    // The work of one block.
    struct Job {
        std::size_t units{}, done{}, versions{}, fade{};
        std::array<std::size_t, 2> bundles{};
        std::array<std::uint32_t, 2> sets{};
    };

    std::size_t part_values() const noexcept { return parts_ * 4 * block_; } // Real and imaginary parts of all spectra of one kernel.
    float* kernel(Bundle& bundle, std::size_t set, bool second, std::size_t part) noexcept {
        return bundle.values.data() + (2 * set + (second ? 1 : 0)) * part_values() + part * 4 * block_;
    }
    float* spectrum(bool second, std::size_t part) noexcept { return spectra_.data() + (second ? part_values() : 0) + part * 4 * block_; }
    float* output(std::size_t side, std::size_t version, std::size_t set) noexcept { return outputs_[side].data() + (version * sets_ + set) * 2 * block_; }

    // --- Convolution ---

    void turn() noexcept {
        side_ = 1 - side_;
        playing_ = computing_;
        if (ready_) {
            ready_ = false;
            if (sudden_) std::swap(active_, next_);
            else { fading_ = true; fade_ = 0; }
        }
        computing_ = {1, 0, 1, fade_, {active_, next_}, {bundles_[active_].sets, bundles_[next_].sets}};
        if (fading_) {
            computing_.versions = 2;
            // The next layout waits until this block is computed, so the old kernels stay in place.
            if (++fade_ == fade_blocks) {
                fading_ = false;
                std::swap(active_, next_);
            }
        }
        for (std::size_t version = 0; version < computing_.versions; ++version)
            computing_.units += static_cast<std::size_t>(std::popcount(computing_.sets[version])) * units_of_set();
        newest_ = newest_ == 0 ? parts_ - 1 : newest_ - 1;
        for (std::size_t c = 0; c < 2; ++c) {
            std::ranges::copy(input_[c], spectrum(false, newest_) + c * 2 * block_);
            std::copy_n(input_[c].begin() + static_cast<std::ptrdiff_t>(block_), block_, input_[c].begin());
        }
    }
    std::size_t units_of_set() const noexcept { return (parts_ + group - 1) / group + 1; }

    void convolve(std::size_t unit) noexcept {
        const auto size = 2 * block_;
        if (unit == 0) {
            auto *re = spectrum(false, newest_), *im = re + size;
            short_.forward({re, size}, {im, size});
            // The spectrum of conj(z).
            auto *mirrored = spectrum(true, newest_), *other = mirrored + size;
            for (std::size_t k = 0; k < size; ++k) {
                mirrored[k] = re[(size - k) % size];
                other[k] = -im[(size - k) % size];
            }
            return;
        }
        auto index = (unit - 1) / units_of_set();
        const auto step = (unit - 1) % units_of_set();
        std::size_t version = 0;
        if (const auto first = static_cast<std::size_t>(std::popcount(computing_.sets[0])); index >= first) {
            index -= first;
            version = 1;
        }
        auto left_out = computing_.sets[version];
        for (; index; --index) left_out &= left_out - 1;
        const auto set = static_cast<std::size_t>(std::countr_zero(left_out));
        auto& bundle = bundles_[computing_.bundles[version]];
        if (step + 1 < units_of_set()) {
            if (step == 0) for (auto* line : {&fast_re_, &fast_im_}) std::ranges::fill(*line, 0.f);
            for (auto part = step * group; part < std::min(parts_, (step + 1) * group); ++part)
                for (const bool second : {false, true}) {
                    if (second && !bundle.mixed) break;
                    const auto *a = kernel(bundle, set, second, part), *b = a + size;
                    const auto *x = spectrum(second, (newest_ + part) % parts_), *y = x + size;
                    auto *re = fast_re_.data(), *im = fast_im_.data();
                    for (std::size_t k = 0; k < size; ++k) {
                        re[k] += a[k] * x[k] - b[k] * y[k];
                        im[k] += a[k] * y[k] + b[k] * x[k];
                    }
                }
            return;
        }
        short_.inverse(fast_re_, fast_im_);
        auto* result = output(1 - side_, version, set);
        std::copy_n(fast_re_.begin() + static_cast<std::ptrdiff_t>(block_), block_, result);
        std::copy_n(fast_im_.begin() + static_cast<std::ptrdiff_t>(block_), block_, result + block_);
    }

    // --- Kernels ---

    std::size_t steps_of_set(bool mixed) const noexcept { return 1 + slices + (mixed ? 2 : 1) * (1 + long_.steps() + parts_); }

    void begin(const Layout& layout) noexcept {
        auto& bundle = bundles_[next_];
        bundle.layout = layout;
        bundle.sets = 1;
        bundle.mixed = false;
        for (std::size_t i = 0; i < band_count; ++i) {
            const auto& entry = layout.bands[i];
            if (!entry.on) continue;
            if (entry.placement != Placement::stereo) bundle.mixed = true;
            if (entry.range != 0 && sets_ > 1) bundle.sets |= 2u << i;
        }
        set_ = step_ = 0;
        progress_ = 0;
        building_ = true;
    }
    void build() noexcept {
        auto& bundle = bundles_[next_];
        const auto set = set_;
        auto step = step_++;
        if (step_ == steps_of_set(bundle.mixed)) {
            step_ = 0;
            do ++set_; while (set_ < sets_ && !(bundle.sets >> set_ & 1));
            ready_ = set_ == sets_;
            building_ = !ready_;
        }
        if (step == 0) return prepare(bundle, set);
        if (--step < slices) return magnitude(bundle, set, step);
        step -= slices;
        const auto each = 1 + long_.steps() + parts_;
        const bool second = step >= each;
        if (second) step -= each;
        if (step == 0) return fill(bundle.mixed, second);
        if (--step < long_.steps()) return long_.step(step, im_, re_); // The inverse: both parts exchanged.
        split(kernel(bundle, set, second, step - long_.steps()), step - long_.steps());
    }
    void prepare(const Bundle& bundle, std::size_t set) noexcept {
        for (std::size_t i = 0; i < band_count; ++i) {
            const auto& entry = bundle.layout.bands[i];
            if (!entry.on || (set && !(changed_ >> i & 1) && i + 1 != set)) continue;
            auto band = entry.band;
            if (i + 1 == set) band.gain += entry.range;
            designs_[i] = design(band, rate_);
        }
        changed_ = set ? 1u << (set - 1) : 0;
    }
    // One slice of the two by two matrix that all bands make at each frequency, in their order.
    void magnitude(const Bundle& bundle, std::size_t set, std::size_t slice) noexcept {
        const auto total = tangent_.size(), first = total * slice / slices, last = total * (slice + 1) / slices;
        const std::size_t rows = bundle.mixed ? 4 : 1;
        for (std::size_t r = 0; r < rows; ++r)
            std::fill(matrix_[r].begin() + static_cast<std::ptrdiff_t>(first), matrix_[r].begin() + static_cast<std::ptrdiff_t>(last), r == 0 || r == 3 ? 1. : 0.);
        for (std::size_t i = 0; i < band_count; ++i) {
            const auto& entry = bundle.layout.bands[i];
            if (!entry.on) continue;
            for (auto k = first; k < last; ++k) power_[k] = 1;
            for (const auto& section : designs_[i].view()) {
                const auto z = section.zeros, p = section.poles;
                for (auto k = first; k < last; ++k) {
                    const auto t = tangent_[k] * tangent_[k], x = z.low - z.high * t, y = p.low - p.high * t;
                    power_[k] *= (x * x + 4 * z.middle * z.middle * t) / (y * y + 4 * p.middle * p.middle * t);
                }
            }
            for (auto k = first; k < last; ++k) {
                const auto m = std::sqrt(power_[k]);
                if (rows == 1) { matrix_[0][k] *= m; continue; }
                auto &ll = matrix_[0][k], &lr = matrix_[1][k], &rl = matrix_[2][k], &rr = matrix_[3][k];
                const auto cross = [&](double same, double other) {
                    const auto a = same * ll + other * rl, b = same * lr + other * rr;
                    rl = other * ll + same * rl;
                    rr = other * lr + same * rr;
                    ll = a;
                    lr = b;
                };
                switch (entry.placement) {
                case Placement::stereo: ll *= m; lr *= m; rl *= m; rr *= m; break;
                case Placement::left: ll *= m; lr *= m; break;
                case Placement::right: rl *= m; rr *= m; break;
                case Placement::mid: cross((m + 1) / 2, (m - 1) / 2); break;
                case Placement::side: cross((m + 1) / 2, (1 - m) / 2); break;
                }
            }
        }
        for (std::size_t r = 0; r < rows; ++r)
            for (auto k = first; k < last; ++k) {
                if (set == 0) still_[r][k] = matrix_[r][k];
                else matrix_[r][k] -= still_[r][k];
            }
    }
    // The spectrum of a or b. Every second value changes its sign, which moves the middle of the response to half the length.
    void fill(bool mixed, bool second) noexcept {
        const auto half = length_ / 2;
        for (std::size_t k = 0; k <= half; ++k) {
            const auto sign = (k % 2 ? -1. : 1.) / static_cast<double>(length_);
            const auto &ll = matrix_[0][k], &lr = matrix_[1][k], &rl = matrix_[2][k], &rr = matrix_[3][k];
            const auto x = !mixed ? ll : second ? (ll - rr) / 2 : (ll + rr) / 2, y = !mixed ? 0. : second ? (rl + lr) / 2 : (rl - lr) / 2;
            re_[k] = re_[(length_ - k) % length_] = sign * x;
            im_[k] = im_[(length_ - k) % length_] = sign * y;
        }
    }
    void split(float* values, std::size_t part) noexcept {
        const auto size = 2 * block_, from = part * block_;
        const auto scale = 1 / static_cast<double>(size);
        std::fill_n(values, 2 * size, 0.f);
        for (std::size_t i = 0; i < block_; ++i) {
            values[i] = static_cast<float>(scale * window_[from + i] * re_[from + i]);
            values[size + i] = static_cast<float>(scale * window_[from + i] * im_[from + i]);
        }
        short_.forward({values, size}, {values + size, size});
    }

    double rate_;
    std::size_t block_, length_, parts_, sets_;
    dsp::Fourier<double> long_;
    dsp::Fourier<float> short_;
    std::vector<double> tangent_, window_, power_, re_, im_;
    std::array<std::vector<double>, 4> matrix_, still_;
    std::array<Sections, band_count> designs_{};
    std::uint32_t changed_{};

    std::array<Bundle, 2> bundles_{};
    std::size_t active_{}, next_{1}, set_{}, step_{}, pace_{}, progress_{}, fade_{};
    bool building_{}, ready_{}, fading_{}, sudden_{};

    std::vector<float> spectra_;
    std::array<std::vector<float>, 2> input_, outputs_;
    std::vector<float> fast_re_, fast_im_;
    std::size_t at_{}, newest_{}, side_{};
    Job computing_{}, playing_{};
};

} // namespace kj::native::eq
