#include <kj/native/mix.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>

namespace kj::native {
namespace {
// Retained automation delivers normalized values. Publish the mapping in discovery.
constexpr ParameterDescriptor control(std::string_view id, std::string_view label, double initial, std::string_view help) {
    return {id, label, "", ParameterKind::continuous, 0, 1, 0.001, initial, {}, {}, {}, help};
}
constexpr auto threshold = control("threshold", "Threshold", 0.5, "Detection threshold, linear from -60 to 0 dBFS.");
constexpr auto release = control("release", "Release", 0.2, "Gain recovery time from 5 to 505 ms.");
constexpr auto frequency = control("frequency", "Frequency", 0.55, "20 Hz to 20 kHz logarithmic, limited to 45% of sample rate.");
constexpr auto resonance = control("resonance", "Resonance", 0.04, "Filter Q from 0.5 to 5.5.");
constexpr auto mix = control("mix", "Wet Mix", 0.25, "Crossfade from dry to fully wet.");

struct Gate {
    static constexpr std::array params{threshold, release};
    double gain{};
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto limit = std::pow(10., 3 * (p[0] - 1));
        const auto decay = std::exp(-1 / (rate * (.005 + .5 * p[1])));
        for (size_t i = 0; i < left.size(); ++i) {
            gain = std::max(std::abs(left[i]), std::abs(right[i])) >= limit ? 1 : gain * decay;
            left[i] *= static_cast<float>(gain);
            right[i] *= static_cast<float>(gain);
        }
    }
};
struct Compressor {
    static constexpr std::array params{threshold, release,
        control("ratio", "Ratio", .2, "Compression ratio from 1:1 to 16:1."),
        control("attack", "Attack", .1, "Gain attack time from 0.1 to 50.1 ms."),
        control("makeup", "Makeup Gain", 0., "Output makeup gain, linear from 0 to +24 dB (flat at 0).")};
    double gain{1};
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto limit = std::pow(10., 3 * (p[0] - 1));
        const auto attack = std::exp(-1 / (rate * (.0001 + .05 * p[3])));
        const auto decay = std::exp(-1 / (rate * (.005 + .5 * p[1])));
        const auto makeup = p[4] == 0. ? 1. : std::pow(10., 1.2 * p[4]);
        for (size_t i = 0; i < left.size(); ++i) {
            const auto peak = std::max(std::abs(left[i]), std::abs(right[i]));
            const auto target = peak <= limit ? 1 : std::pow(peak / limit, 1 / (1 + 15 * p[2]) - 1);
            gain = target + (gain - target) * (target < gain ? attack : decay);
            const auto scale = static_cast<float>(gain * makeup);
            left[i] *= scale;
            right[i] *= scale;
        }
    }
};

// Topology-preserving state variable filter. The two channels have independent integrators.
template<bool eq> struct Filter {
    static constexpr std::array params{frequency, resonance, eq ?
        control("gain", "Bell Gain", .5, "Bell gain from -18 to +18 dB, flat at 0.5.") :
        control("mode", "Response", 0, "Low-pass below 1/3, band-pass below 2/3, otherwise high-pass.")};
    double a[2]{}, b[2]{};
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto g = std::tan(std::numbers::pi * std::min(.45, 20 * std::pow(1000., p[0]) / rate));
        const auto k = 1 / (.5 + 5 * p[1]);
        const auto bell = k * (std::pow(10., 1.8 * (p[2] - .5)) - 1);
        unsigned c = 0;
        for (auto channel : {left, right}) {
            for (auto& x : channel) {
                const auto band = (a[c] + g * (x - b[c])) / (1 + g * (g + k));
                const auto low = b[c] + g * band;
                a[c] = 2 * band - a[c];
                b[c] = 2 * low - b[c];
                x = static_cast<float>(eq ? x + bell * band :
                    p[2] < 1./3 ? low : p[2] < 2./3 ? k * band : x - k * band - low);
            }
            ++c;
        }
    }
};

template<bool room> struct Echo {
    static constexpr std::array params{mix, room ?
        control("decay", "Decay", .6, "Room feedback from zero to 90%.") :
        control("feedback", "Feedback", .4, "Repeat feedback from zero to 60%."),
        room ? control("damping", "Damping", .4, "High frequency absorption from zero to 90%.") :
        control("time", "Time", .5, "Delay time from 1 to 501 ms.")};
    std::array<std::vector<float>, 2> buffer;
    size_t cursor{};
    std::array<std::array<float, 4>, 2> memory{};
    void allocate(unsigned rate) {
        for (auto& line : buffer) line.resize(rate / 2 + rate / 100 + 1);
    }
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto size = buffer[0].size();
        const auto time = static_cast<size_t>(std::round(rate * (.001 + .5 * p[2])));
        const auto wet = static_cast<float>(p[0]);
        for (size_t i = 0; i < left.size(); ++i) {
            unsigned c = 0;
            for (auto channel : {left, right}) {
                auto& line = buffer[c];
                auto& x = channel[i];
                float y = 0;
                if constexpr (room) {
                    // Four parallel damped combs with staggered stereo reflections.
                    constexpr double times[]{.0297, .0371, .0411, .0437};
                    const auto stride = size / 4;
                    for (size_t j = 0; j < 4; ++j) {
                        const auto lag = static_cast<size_t>(rate * (times[j] + c * .0013));
                        const auto pos = j * stride + cursor;
                        auto& m = memory[c][j];
                        const auto tap = line[j * stride + (cursor + stride - lag) % stride];
                        m = tap + static_cast<float>(.9 * p[2]) * (m - tap);
                        line[pos] = x + static_cast<float>(.9 * p[1]) * m;
                        y += tap * .25f;
                    }
                } else {
                    y = line[(cursor + size - time) % size];
                    line[cursor] = x + static_cast<float>(.6 * p[1]) * y;
                }
                x += wet * (y - x);
                ++c;
            }
            cursor = (cursor + 1) % (room ? size / 4 : size);
        }
    }
};

template<class Dsp> struct Processor final : RetainedProcessor {
    DeviceState state;
    unsigned rate;
    Dsp dsp;
    static constexpr auto count = Dsp::params.size();
    std::array<std::atomic<double>, count> values{};
    static_assert(std::atomic<double>::is_always_lock_free);
    Processor(const DeviceState& initial, ProcessorSetup setup) : state(initial), rate(setup.rate) {
        for (size_t i = 0; i < count; ++i) {
            const auto& param = Dsp::params[i];
            const auto* v = device_value(state, param.id);
            values[i] = std::get<double>(v ? *v : param.initial);
        }
    }
    ProcessorTiming activate() override {
        if constexpr (requires { dsp.allocate(rate); }) {
            dsp.allocate(rate);
            return {0, 10 * static_cast<std::int64_t>(rate)};
        } else {
            // `else` keeps MSVC from flagging the fallback as unreachable (C4702) in allocating effects.
            return {0, std::is_same_v<Dsp, Gate> || std::is_same_v<Dsp, Compressor> ? 0 : rate};
        }
    }
    void reset() noexcept override {}
    void clear() override {
        dsp = {};
        if constexpr (requires { dsp.allocate(rate); }) dsp.allocate(rate);
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state; }
    bool deliver(std::string_view id, ParameterValue v) override {
        const auto* x = std::get_if<double>(&v);
        if (!x || !(*x >= 0 && *x <= 1)) return false;
        for (size_t i = 0; i < count; ++i) {
            if (Dsp::params[i].id != id) continue;
            values[i].store(*x, std::memory_order_relaxed);
            return true;
        }
        return false;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        std::array<double, count> p;
        for (size_t i = 0; i < count; ++i) p[i] = values[i].load(std::memory_order_relaxed);
        dsp.run(rate, p, left, right);
    }
};
template<class Dsp> InstrumentProvider effect(std::string_view id, std::string_view name) {
    return {id, name, 1, Dsp::params, nullptr, {}, {}, {}, {}, 10,
        [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Processor<Dsp>>(state, setup); }};
}
}
InstrumentProvider gate() { return effect<Gate>("kj.gate", "Gate"); }
InstrumentProvider compressor() { return effect<Compressor>("kj.compressor", "Compressor"); }
InstrumentProvider filter() { return effect<Filter<false>>("kj.filter", "Filter"); }
InstrumentProvider equalizer() { return effect<Filter<true>>("kj.eq", "Bell EQ"); }
InstrumentProvider delay() { return effect<Echo<false>>("kj.delay", "Delay"); }
InstrumentProvider reverb() { return effect<Echo<true>>("kj.reverb", "Reverb"); }
}
