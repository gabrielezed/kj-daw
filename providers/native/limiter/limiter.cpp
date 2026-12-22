#include <kj/native/limiter.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

namespace kj::native {
namespace {

constexpr ParameterDescriptor control(std::string_view id, std::string_view label, double initial, std::string_view help) {
    return {id, label, "", ParameterKind::continuous, 0, 1, 0.001, initial, {}, {}, {}, help};
}

constexpr std::array<ParameterDescriptor, 2> limiter_params{
    control("ceiling", "Ceiling", 0.95, "True-peak output ceiling, linear from -20 to 0 dBTP (default 0.95 = -1 dBTP)."),
    control("release", "Release", 0.2, "Gain recovery time from 5 to 505 ms."),
};

// 4x oversampling true-peak estimator: 24-tap Hann-windowed sinc per fractional phase (matches BS.1770-4 / listening.cpp).
constexpr int half_taps = 12;
constexpr std::size_t fir_span = 2 * half_taps;
using Phase = std::array<double, fir_span>;

std::array<Phase, 3> make_phases() {
    std::array<Phase, 3> phases{};
    for (int p = 1; p <= 3; ++p) {
        double sum = 0.0;
        for (int j = -half_taps + 1; j <= half_taps; ++j) {
            const double t = p / 4.0 - j;
            const double sinc = t == 0.0 ? 1.0 : std::sin(std::numbers::pi * t) / (std::numbers::pi * t);
            const double window = 0.5 * (1.0 + std::cos(std::numbers::pi * t / (half_taps + 0.5)));
            phases[static_cast<std::size_t>(p - 1)][static_cast<std::size_t>(j + half_taps - 1)] = sinc * window;
            sum += sinc * window;
        }
        for (auto& tap : phases[static_cast<std::size_t>(p - 1)]) tap /= sum;
    }
    return phases;
}

class LimiterProcessor final : public RetainedProcessor {
public:
    LimiterProcessor(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial), rate_(setup.rate), phases_(make_phases()) {
        for (std::size_t i = 0; i < limiter_params.size(); ++i) {
            const auto& param = limiter_params[i];
            const auto* v = device_value(state_, param.id);
            values_[i].store(std::get<double>(v ? *v : param.initial), std::memory_order_relaxed);
        }
    }

    ProcessorTiming activate() override {
        // Attack ramp A (~3 ms) smoothed by a moving average; sliding minimum window M = A + 2*half_taps
        // guarantees gain stays <= ceiling/tp across the entire 24-tap true-peak reconstruction neighborhood.
        avg_len_ = std::max<std::size_t>(16, (std::size_t{rate_} * 3 + 500) / 1000);
        hold_len_ = avg_len_ + 2 * static_cast<std::size_t>(half_taps);
        const std::size_t lookahead = (avg_len_ - 1) + static_cast<std::size_t>(half_taps);
        delay_len_ = static_cast<std::size_t>(half_taps) + lookahead;

        delay_l_.assign(delay_len_, 0.0f);
        delay_r_.assign(delay_len_, 0.0f);
        avg_ring_.assign(avg_len_, 1.0);
        deque_cap_ = hold_len_ + 1;
        deque_idx_.assign(deque_cap_, 0);
        deque_val_.assign(deque_cap_, 1.0);
        reset_state();
        return {static_cast<unsigned>(delay_len_), 0};
    }

    void reset() noexcept override {}

    void clear() override { reset_state(); }

    void deactivate() noexcept override {}

    DeviceState capture() const override { return state_; }

    bool deliver(std::string_view id, ParameterValue v) override {
        const auto* x = std::get_if<double>(&v);
        if (!x || !(*x >= 0.0 && *x <= 1.0)) return false;
        for (std::size_t i = 0; i < limiter_params.size(); ++i) {
            if (limiter_params[i].id != id) continue;
            values_[i].store(*x, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        if (delay_len_ == 0) return;
        const double ceil_p = values_[0].load(std::memory_order_relaxed);
        const double rel_p = values_[1].load(std::memory_order_relaxed);
        const double ceiling = std::pow(10.0, ceil_p - 1.0); // -20 to 0 dBTP
        const double rel_coeff = std::exp(-1.0 / (static_cast<double>(rate_) * (0.005 + 0.5 * rel_p)));

        for (std::size_t i = 0; i < left.size(); ++i) {
            const float in_l = left[i];
            const float in_r = right[i];

            // Push current input into 24-tap true-peak FIR history (ring buffer).
            fir_l_[fir_pos_] = static_cast<double>(in_l);
            fir_r_[fir_pos_] = static_cast<double>(in_r);
            fir_pos_ = (fir_pos_ + 1) % fir_span;

            // Compute stereo-linked 4x true peak at frame (t - half_taps).
            const double tp = std::max(channel_true_peak(fir_l_), channel_true_peak(fir_r_));
            const double g_req = tp > ceiling ? (ceiling / tp) : 1.0;

            // O(1) sliding minimum over the last hold_len_ samples using a fixed-capacity ring deque.
            while (deque_head_ != deque_tail_) {
                const std::size_t last = (deque_tail_ + deque_cap_ - 1) % deque_cap_;
                if (deque_val_[last] >= g_req) deque_tail_ = last;
                else break;
            }
            deque_idx_[deque_tail_] = sample_index_;
            deque_val_[deque_tail_] = g_req;
            deque_tail_ = (deque_tail_ + 1) % deque_cap_;
            while (deque_head_ != deque_tail_ &&
                   sample_index_ >= hold_len_ &&
                   deque_idx_[deque_head_] <= sample_index_ - hold_len_) {
                deque_head_ = (deque_head_ + 1) % deque_cap_;
            }
            const double g_min = deque_val_[deque_head_];
            ++sample_index_;

            // Instant drop into the hold plateau, smooth exponential release after the plateau.
            if (g_min <= g_rel_) g_rel_ = g_min;
            else g_rel_ = g_min + (g_rel_ - g_min) * rel_coeff;

            // Boxcar moving average of length avg_len_ for click-free look-ahead gain transitions.
            avg_sum_ += g_rel_ - avg_ring_[avg_pos_];
            avg_ring_[avg_pos_] = g_rel_;
            avg_pos_ = (avg_pos_ + 1) % avg_len_;
            if (avg_pos_ == 0) {
                double exact = 0.0;
                for (const double v : avg_ring_) exact += v;
                avg_sum_ = exact;
            }
            const double g_out = avg_sum_ / static_cast<double>(avg_len_);

            // Read audio delayed by delay_len_ samples and write current input into the delay line.
            const float delayed_l = delay_l_[delay_pos_];
            const float delayed_r = delay_r_[delay_pos_];
            delay_l_[delay_pos_] = in_l;
            delay_r_[delay_pos_] = in_r;
            delay_pos_ = (delay_pos_ + 1) % delay_len_;

            const float scale = static_cast<float>(g_out);
            left[i] = delayed_l * scale;
            right[i] = delayed_r * scale;
        }
    }

private:
    void reset_state() noexcept {
        std::ranges::fill(delay_l_, 0.0f);
        std::ranges::fill(delay_r_, 0.0f);
        delay_pos_ = 0;
        fir_l_.fill(0.0);
        fir_r_.fill(0.0);
        fir_pos_ = 0;
        std::ranges::fill(avg_ring_, 1.0);
        avg_pos_ = 0;
        avg_sum_ = static_cast<double>(avg_len_);
        deque_head_ = 0;
        deque_tail_ = 0;
        sample_index_ = 0;
        g_rel_ = 1.0;
    }

    double channel_true_peak(const std::array<double, fir_span>& ring) const noexcept {
        // Oldest sample is at fir_pos_; center sample j=0 is at offset (half_taps - 1).
        const std::size_t center = (fir_pos_ + static_cast<std::size_t>(half_taps - 1)) % fir_span;
        double peak = std::abs(ring[center]);
        for (const auto& phase : phases_) {
            double acc = 0.0;
            std::size_t idx = fir_pos_;
            for (std::size_t k = 0; k < fir_span; ++k) {
                acc += phase[k] * ring[idx];
                if (++idx == fir_span) idx = 0;
            }
            peak = std::max(peak, std::abs(acc));
        }
        return peak;
    }

    DeviceState state_;
    unsigned rate_;
    std::array<Phase, 3> phases_;
    std::array<std::atomic<double>, limiter_params.size()> values_{};
    static_assert(std::atomic<double>::is_always_lock_free);

    std::size_t avg_len_{};
    std::size_t hold_len_{};
    std::size_t delay_len_{};

    std::vector<float> delay_l_, delay_r_;
    std::size_t delay_pos_{};

    std::array<double, fir_span> fir_l_{}, fir_r_{};
    std::size_t fir_pos_{};

    std::vector<double> avg_ring_;
    std::size_t avg_pos_{};
    double avg_sum_{};

    std::vector<std::uint64_t> deque_idx_;
    std::vector<double> deque_val_;
    std::size_t deque_cap_{};
    std::size_t deque_head_{};
    std::size_t deque_tail_{};
    std::uint64_t sample_index_{};

    double g_rel_{1.0};
};

} // namespace

InstrumentProvider limiter() {
    return {"kj.limiter", "True-Peak Limiter", 1, limiter_params, nullptr, {}, {}, {}, {}, 1,
            [](const DeviceState& state, ProcessorSetup setup) {
                return std::make_unique<LimiterProcessor>(state, setup);
            }};
}

} // namespace kj::native
