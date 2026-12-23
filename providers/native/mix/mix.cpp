#include <kj/native/mix.hpp>
#include "scales.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <numbers>

namespace kj::native {
namespace {
constexpr auto threshold = quantity("threshold", "Threshold", "dBFS", -60, 0, .01, -30., "Level at which the effect starts to act.");
constexpr auto release = quantity("release", "Release", "ms", 5, 505, .1, 105., "Gain recovery time.");
constexpr auto frequency = quantity("frequency", "Frequency", "Hz", 20, 20'000, .01, 1'000.,
    "Cutoff or center frequency, limited to 45% of the sample rate.", ParameterScale::logarithmic);
constexpr auto resonance = quantity("resonance", "Resonance", "Q", .5, 5.5, .01, .7, "Sharpness around the frequency.");
constexpr auto mix = quantity("mix", "Wet Mix", "%", 0, 100, .1, 25., "Crossfade from dry to fully wet.");

struct Gate {
    static constexpr std::array params{threshold, release};
    double gain{};
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto limit = std::pow(10., p[0] / 20);
        const auto decay = std::exp(-1 / (rate * p[1] / 1000));
        for (size_t i = 0; i < left.size(); ++i) {
            gain = std::max(std::abs(left[i]), std::abs(right[i])) >= limit ? 1 : gain * decay;
            left[i] *= static_cast<float>(gain);
            right[i] *= static_cast<float>(gain);
        }
    }
};
struct Compressor {
    static constexpr std::array params{threshold, release,
        quantity("ratio", "Ratio", ":1", 1, 16, .01, 4., "Compression ratio above the threshold."),
        quantity("attack", "Attack", "ms", .1, 50.1, .01, 5.1, "Gain reduction time."),
        quantity("makeup", "Makeup Gain", "dB", 0, 24, .01, 0., "Output gain after compression.")};
    double gain{1};
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto limit = std::pow(10., p[0] / 20);
        const auto attack = std::exp(-1 / (rate * p[3] / 1000));
        const auto decay = std::exp(-1 / (rate * p[1] / 1000));
        const auto makeup = p[4] == 0. ? 1. : std::pow(10., p[4] / 20);
        for (size_t i = 0; i < left.size(); ++i) {
            const auto peak = std::max(std::abs(left[i]), std::abs(right[i]));
            const auto target = peak <= limit ? 1 : std::pow(peak / limit, 1 / p[2] - 1);
            gain = target + (gain - target) * (target < gain ? attack : decay);
            const auto scale = static_cast<float>(gain * makeup);
            left[i] *= scale;
            right[i] *= scale;
        }
    }
};

constexpr ParameterChoice responses[]{{0, "Low-pass"}, {1, "Band-pass"}, {2, "High-pass"}};
constexpr ParameterChoice shapes[]{{0, "Bell"}, {1, "Low Shelf"}, {2, "High Shelf"}};
constexpr ParameterDescriptor selection(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                        std::string_view help, ParameterScale scale = {}) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, 0, 2, 1, std::int32_t{0}, choices};
    descriptor.description = help;
    descriptor.automatable = false;
    descriptor.scale = scale;
    return descriptor;
}

// Topology-preserving state variable filter. The two channels have independent integrators.
template<bool eq> struct Filter {
    // The filter response keeps a linear scale: schema 1 stored it as a position that lanes could sweep.
    static constexpr auto params = [] {
        if constexpr (eq)
            return std::array{frequency, resonance,
                quantity("gain", "Gain", "dB", -18, 18, .01, 0., "Boost or cut of the bell or shelf."),
                selection("shape", "Shape", shapes, "Bell around the frequency, or a shelf below or above it.")};
        else
            return std::array{frequency, resonance,
                selection("mode", "Response", responses, "Which side of the frequency passes.", ParameterScale::linear)};
    }();
    double a[2]{}, b[2]{};
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        auto g = std::tan(std::numbers::pi * std::min(.45, p[0] / rate));
        const auto k = 1 / p[1];
        double dry = 1, band_gain = 0, low_gain = 0;
        if constexpr (eq) {
            // Shelves follow A. Simper, "Linear Trapezoidal Integrated SVF"; half the gain lands at the frequency.
            const auto root = std::pow(10., p[2] / 40), power = root * root;
            if (p[3] < 1) {
                band_gain = k * (power - 1);
            } else if (p[3] < 2) {
                g /= std::sqrt(root);
                band_gain = k * (root - 1);
                low_gain = power - 1;
            } else {
                g *= std::sqrt(root);
                dry = power;
                band_gain = k * (1 - root) * root;
                low_gain = 1 - power;
            }
        } else if (p[2] < 1) {
            dry = 0;
            low_gain = 1;
        } else if (p[2] < 2) {
            dry = 0;
            band_gain = k;
        } else {
            band_gain = -k;
            low_gain = -1;
        }
        unsigned c = 0;
        for (auto channel : {left, right}) {
            for (auto& x : channel) {
                const auto band = (a[c] + g * (x - b[c])) / (1 + g * (g + k));
                const auto low = b[c] + g * band;
                a[c] = 2 * band - a[c];
                b[c] = 2 * low - b[c];
                x = static_cast<float>(dry * x + band_gain * band + low_gain * low);
            }
            ++c;
        }
    }
};

template<bool room> struct Echo {
    static constexpr std::array params{mix, room ?
        quantity("decay", "Decay", "%", 0, 90, .1, 54., "Room feedback.") :
        quantity("feedback", "Feedback", "%", 0, 60, .1, 24., "Level of each repeat against the previous one."),
        room ? quantity("damping", "Damping", "%", 0, 90, .1, 36., "High frequency absorption.") :
        quantity("time", "Time", "ms", 1, 501, .1, 251., "Time between repeats.")};
    std::array<std::vector<float>, 2> buffer;
    size_t cursor{};
    std::array<std::array<float, 4>, 2> memory{};
    void allocate(unsigned rate) {
        for (auto& line : buffer) line.resize(rate / 2 + rate / 100 + 1);
    }
    void run(double rate, const auto& p, auto left, auto right) noexcept {
        const auto size = buffer[0].size();
        const auto time = static_cast<size_t>(std::round(rate * p[2] / 1000));
        const auto wet = static_cast<float>(p[0] / 100);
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
                        m = tap + static_cast<float>(p[2] / 100) * (m - tap);
                        line[pos] = x + static_cast<float>(p[1] / 100) * m;
                        y += tap * .25f;
                    }
                } else {
                    y = line[(cursor + size - time) % size];
                    line[cursor] = x + static_cast<float>(p[1] / 100) * y;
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
            values[i] = std::visit([](auto item) { return static_cast<double>(item); }, v ? *v : param.initial);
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
        // A choice may arrive between two options from a lane saved when it was continuous.
        const auto x = std::visit([](auto item) { return static_cast<double>(item); }, v);
        for (size_t i = 0; i < count; ++i) {
            if (Dsp::params[i].id != id) continue;
            if (!(x >= Dsp::params[i].minimum && x <= Dsp::params[i].maximum)) return false;
            values[i].store(x, std::memory_order_relaxed);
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
// Schema 1 stored the filter response as a position: low-pass below a third, high-pass from two thirds.
template<class Dsp> DeviceState migrate_state(const DeviceState& original) {
    auto state = migrate_positions<Dsp::params>(original);
    if constexpr (std::is_same_v<Dsp, Filter<false>>)
        for (auto& entry : state.parameters)
            if (const auto* x = std::get_if<double>(&entry.value); x && entry.id == "mode")
                entry.value = std::int32_t{*x < 1. / 3 ? 0 : *x < 2. / 3 ? 1 : 2};
    return state;
}
template<class Dsp> int migrate_lane(unsigned schema, std::string_view id, int value) {
    if constexpr (std::is_same_v<Dsp, Filter<false>>)
        if (schema == 1 && id == "mode")
            return static_cast<int>(std::lround(3. * automation_units * value / automation_normalized));
    return migrate_position<Dsp::params>(schema, id, value);
}
template<class Dsp> InstrumentProvider effect(std::string_view id, std::string_view name) {
    InstrumentProvider provider{id, name, 2, Dsp::params, nullptr, {}, migrate_state<Dsp>, {}, {}, 10,
        [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Processor<Dsp>>(state, setup); }};
    provider.migrate_automation = migrate_lane<Dsp>;
    return provider;
}
}
InstrumentProvider gate() { return effect<Gate>("kj.gate", "Gate"); }
InstrumentProvider compressor() { return effect<Compressor>("kj.compressor", "Compressor"); }
InstrumentProvider filter() { return effect<Filter<false>>("kj.filter", "Filter"); }
InstrumentProvider equalizer() { return effect<Filter<true>>("kj.eq", "EQ"); }
InstrumentProvider delay() { return effect<Echo<false>>("kj.delay", "Delay"); }
InstrumentProvider reverb() { return effect<Echo<true>>("kj.reverb", "Reverb"); }
}
