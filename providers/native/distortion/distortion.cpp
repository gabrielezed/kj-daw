#include <kj/native/distortion.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace kj::native {
namespace {

constexpr ParameterChoice curve_choices[]{
    {0, "Soft Clip"},
    {1, "Hard Clip"},
    {2, "Fold"},
};

constexpr ParameterDescriptor continuous_control(std::string_view id, std::string_view label, double initial,
                                                 std::string_view help) {
    return {id, label, "", ParameterKind::continuous, 0, 1, 0.001, initial, {}, {}, {}, help, {}, {}, true};
}

constexpr std::array<ParameterDescriptor, 4> distortion_params{
    continuous_control("drive", "Drive", 0.25, "Input drive gain before waveshaping, linear from 0 to +36 dB."),
    ParameterDescriptor{
        "curve", "Curve", "", ParameterKind::choice, 0, 2, 1, std::int32_t{0}, curve_choices, {}, {},
        "Waveshaping curve: 0 Soft Clip (tanh), 1 Hard Clip (clamp to -1..1), 2 Fold (triangle wavefolder reflecting at +/-1).",
        {}, {}, false},
    continuous_control("tone", "Tone", 1.0, "Post-shaper low-pass tone cutoff, logarithmic from 400 Hz to 20 kHz (open at 1)."),
    continuous_control("output", "Output Level", 1.0, "Output level trim, linear from -24 to 0 dB (unity at 1)."),
};

// 4x linear-phase Blackman-windowed sinc oversampling (49 taps at 4x rate -> 6 base samples up + 6 down = 12 latency).
constexpr std::size_t os_factor = 4;
constexpr std::size_t half_len = 24; // Must be a multiple of os_factor.
constexpr std::size_t fir_len = 2 * half_len + 1; // 49
constexpr std::size_t up_buf_len = (fir_len + os_factor - 1) / os_factor; // 13
constexpr unsigned distortion_latency = static_cast<unsigned>((2 * half_len) / os_factor); // 12

struct OversamplingKernel {
    std::array<std::array<double, up_buf_len>, os_factor> up{};
    std::array<double, fir_len> down{};
};

OversamplingKernel make_kernel() {
    OversamplingKernel k{};
    constexpr double cutoff = 0.45 / static_cast<double>(os_factor); // 0.45 * base Nyquist
    std::array<double, fir_len> proto{};
    double total = 0.0;
    for (std::size_t i = 0; i < fir_len; ++i) {
        const double n = static_cast<double>(i) - static_cast<double>(half_len);
        const double sinc = n == 0.0 ? 2.0 * cutoff : std::sin(2.0 * std::numbers::pi * cutoff * n) / (std::numbers::pi * n);
        const double w = 0.42 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(fir_len - 1)) +
                         0.08 * std::cos(4.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(fir_len - 1));
        proto[i] = sinc * w;
        total += proto[i];
    }
    for (std::size_t i = 0; i < fir_len; ++i) k.down[i] = proto[i] / total;
    for (std::size_t p = 0; p < os_factor; ++p) {
        double phase_sum = 0.0;
        for (std::size_t j = 0; j < up_buf_len; ++j) {
            const std::size_t tap = p + j * os_factor;
            const double v = tap < fir_len ? proto[tap] : 0.0;
            k.up[p][j] = v;
            phase_sum += v;
        }
        for (std::size_t j = 0; j < up_buf_len; ++j) k.up[p][j] /= phase_sum;
    }
    return k;
}

double shape_sample(double x, std::int32_t curve) noexcept {
    switch (curve) {
    case 0:
        return std::tanh(x);
    case 1:
        return std::clamp(x, -1.0, 1.0);
    case 2: {
        double t = std::fmod(x + 1.0, 4.0);
        if (t < 0.0) t += 4.0;
        return t <= 2.0 ? (t - 1.0) : (3.0 - t);
    }
    default:
        return std::tanh(x);
    }
}

class DistortionProcessor final : public RetainedProcessor {
public:
    DistortionProcessor(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial), rate_(setup.rate), kernel_(make_kernel()) {
        const auto get_double = [&](std::string_view id, double fallback) {
            const auto* v = device_value(state_, id);
            return v ? std::get<double>(*v) : fallback;
        };
        drive_.store(get_double("drive", 0.25), std::memory_order_relaxed);
        tone_.store(get_double("tone", 1.0), std::memory_order_relaxed);
        output_.store(get_double("output", 1.0), std::memory_order_relaxed);
        const auto* c = device_value(state_, "curve");
        curve_.store(c ? std::get<std::int32_t>(*c) : std::int32_t{0}, std::memory_order_relaxed);
    }

    ProcessorTiming activate() override {
        reset_state();
        return {distortion_latency, 0};
    }

    void reset() noexcept override {}

    void clear() override { reset_state(); }

    void deactivate() noexcept override {}

    DeviceState capture() const override { return state_; }

    bool deliver(std::string_view id, ParameterValue v) override {
        if (id == "curve") {
            const auto* choice = std::get_if<std::int32_t>(&v);
            if (!choice || *choice < 0 || *choice > 2) return false;
            curve_.store(*choice, std::memory_order_relaxed);
            return true;
        }
        const auto* x = std::get_if<double>(&v);
        if (!x || !(*x >= 0.0 && *x <= 1.0)) return false;
        if (id == "drive") {
            drive_.store(*x, std::memory_order_relaxed);
            return true;
        }
        if (id == "tone") {
            tone_.store(*x, std::memory_order_relaxed);
            return true;
        }
        if (id == "output") {
            output_.store(*x, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        const double drive_p = drive_.load(std::memory_order_relaxed);
        const std::int32_t curve = curve_.load(std::memory_order_relaxed);
        const double tone_p = tone_.load(std::memory_order_relaxed);
        const double out_p = output_.load(std::memory_order_relaxed);

        const double drive_gain = std::pow(10.0, 1.8 * drive_p);   // 0 to +36 dB
        const double out_gain = std::pow(10.0, 1.2 * (out_p - 1.0)); // -24 to 0 dB
        const bool apply_tone = tone_p < 1.0;
        const double cutoff = std::min(0.45 * static_cast<double>(rate_), 400.0 * std::pow(50.0, tone_p));
        const double alpha = 1.0 - std::exp(-2.0 * std::numbers::pi * cutoff / static_cast<double>(rate_));

        for (std::size_t i = 0; i < left.size(); ++i) {
            left[i] = static_cast<float>(process_channel(channels_[0], left[i], drive_gain, curve, apply_tone, alpha, out_gain));
            right[i] = static_cast<float>(process_channel(channels_[1], right[i], drive_gain, curve, apply_tone, alpha, out_gain));
        }
    }

private:
    struct Channel {
        std::array<double, up_buf_len> up_ring{};
        std::size_t up_pos{};
        std::array<double, fir_len> dn_ring{};
        std::size_t dn_pos{};
        double tone_state{};
    };

    void reset_state() noexcept {
        for (auto& ch : channels_) ch = {};
    }

    double process_channel(Channel& ch, float input, double drive_gain, std::int32_t curve,
                           bool apply_tone, double alpha, double out_gain) const noexcept {
        ch.up_ring[ch.up_pos] = static_cast<double>(input);
        const std::size_t newest = ch.up_pos;
        if (++ch.up_pos == up_buf_len) ch.up_pos = 0;

        double decimated = 0.0;
        for (std::size_t p = 0; p < os_factor; ++p) {
            double up_sample = 0.0;
            std::size_t idx = newest;
            for (std::size_t j = 0; j < up_buf_len; ++j) {
                up_sample += kernel_.up[p][j] * ch.up_ring[idx];
                idx = idx == 0 ? up_buf_len - 1 : idx - 1;
            }
            const double shaped = shape_sample(up_sample * drive_gain, curve);
            ch.dn_ring[ch.dn_pos] = shaped;
            const std::size_t dn_newest = ch.dn_pos;
            if (++ch.dn_pos == fir_len) ch.dn_pos = 0;

            if (p == 0) {
                double acc = 0.0;
                std::size_t d = dn_newest;
                for (std::size_t k = 0; k < fir_len; ++k) {
                    acc += kernel_.down[k] * ch.dn_ring[d];
                    d = d == 0 ? fir_len - 1 : d - 1;
                }
                decimated = acc;
            }
        }
        ch.tone_state += alpha * (decimated - ch.tone_state);
        const double toned = apply_tone ? ch.tone_state : decimated;
        return toned * out_gain;
    }

    DeviceState state_;
    unsigned rate_;
    OversamplingKernel kernel_;
    std::array<Channel, 2> channels_{};
    std::atomic<double> drive_{0.25}, tone_{1.0}, output_{1.0};
    std::atomic<std::int32_t> curve_{0};
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<std::int32_t>::is_always_lock_free);
};

} // namespace

InstrumentProvider distortion() {
    return {"kj.distortion", "Distortion", 1, distortion_params, nullptr, {}, {}, {}, {}, 1,
            [](const DeviceState& state, ProcessorSetup setup) {
                return std::make_unique<DistortionProcessor>(state, setup);
            }};
}

} // namespace kj::native
