#include <kj/native/step_gate.hpp>
#include "../mix/scales.hpp"

#include <array>
#include <atomic>

// #117: a rhythmic gate on the project grid. Every step has a level and a length, and the pattern starts at
// tick zero, so playback from any position, a loop and an export open and close at the same frames.
namespace kj::native {
namespace {
constexpr std::size_t steps = 32;
constexpr ParameterChoice counts[]{{16, "16"}, {32, "32"}};
constexpr ParameterChoice rates[]{{0, "1/4"}, {1, "1/8"}, {2, "1/8 T"}, {3, "1/16"}, {4, "1/16 T"}, {5, "1/32"}};
constexpr std::int64_t rate_ticks[]{960, 480, 320, 240, 160, 120};
constexpr std::int32_t all_steps[]{32};
constexpr ParameterCondition second_half[]{{"steps", all_steps}};

// "level-1" to "level-32", with the step number also used as the label.
struct Name {
    std::array<char, 12> text{};
    std::size_t size{}, digits{};
    constexpr std::string_view id() const { return {text.data(), size}; }
    constexpr std::string_view label() const { return {text.data() + digits, size - digits}; }
};
constexpr auto names = [] {
    std::array<Name, 2 * steps> result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        auto& name = result[i];
        for (const auto c : std::string_view(i < steps ? "level-" : "length-")) name.text[name.size++] = c;
        name.digits = name.size;
        const auto step = i % steps + 1;
        if (step >= 10) name.text[name.size++] = static_cast<char>('0' + step / 10);
        name.text[name.size++] = static_cast<char>('0' + step % 10);
    }
    return result;
}();

enum Index : std::size_t { count, rate, depth, attack, release, levels, lengths = levels + steps, total = lengths + steps };
constexpr auto params = [] {
    const auto choice = [](std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                           std::int32_t initial, std::string_view help) {
        ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, double(choices.front().value),
                                       double(choices.back().value), 1, initial, choices};
        descriptor.description = help;
        descriptor.automatable = false;
        return descriptor;
    };
    std::array<ParameterDescriptor, total> result{};
    result[count] = choice("steps", "Steps", counts, 16, "Steps before the pattern repeats.");
    result[rate] = choice("rate", "Rate", rates, 3, "Note value of one step.");
    result[depth] = quantity("depth", "Depth", "%", 0, 100, .1, 100., "How far a closed gate lowers the signal.");
    result[attack] = quantity("attack", "Attack", "ms", .1, 200, .1, 2., "Time to open fully.");
    result[release] = quantity("release", "Release", "ms", .1, 500, .1, 10., "Time to close fully.");
    for (std::size_t i = 0; i < 2 * steps; ++i) {
        const bool level = i < steps;
        auto& step = result[levels + i];
        step = quantity(names[i].id(), names[i].label(), "%", 0, 100, 1, level ? 100. : 50.,
                        level ? "Level of the open step." : "Part of the step that stays open. At 100 it joins the next step.");
        step.group = level ? "Level" : "Length";
        step.bank = step.group;
        step.automatable = false;
        if (i % steps >= 16) step.active_when = second_half;
    }
    return result;
}();

struct Processor final : RetainedProcessor {
    DeviceState state;
    double sample_rate;
    std::array<std::atomic<double>, total> values{};
    double gain{};
    bool settled{};

    Processor(const DeviceState& initial, ProcessorSetup setup) : state(initial), sample_rate(setup.rate) {
        for (std::size_t i = 0; i < total; ++i) {
            const auto* stored = device_value(state, params[i].id);
            values[i] = std::visit([](auto item) { return static_cast<double>(item); }, stored ? *stored : params[i].initial);
        }
    }
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override { settled = false; }
    void clear() override { settled = false; }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state; }
    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = std::visit([](auto item) { return static_cast<double>(item); }, value);
        for (std::size_t i = 0; i < total; ++i) {
            if (params[i].id != id) continue;
            if (!(x >= params[i].minimum && x <= params[i].maximum)) return false;
            values[i].store(x, std::memory_order_relaxed);
            return true;
        }
        return false;
    }
    double value(std::size_t index) const noexcept { return values[index].load(std::memory_order_relaxed); }

    void process(ProcessorContext time, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        if (!time.clock) return;
        const auto length = rate_ticks[static_cast<std::size_t>(value(rate))];
        const auto floor = 1 - value(depth) / 100;
        const auto rise = 1000 / (value(attack) * sample_rate), fall = 1000 / (value(release) * sample_rate);
        for (std::size_t done = 0; done < left.size();) {
            const auto frame = time.frame + done;
            const auto step = time.clock->tick(frame).value / length;
            const auto slot = static_cast<std::size_t>(step % static_cast<std::int64_t>(value(count)));
            const auto open = std::llround(static_cast<double>(length) * value(lengths + slot) / 100);
            const auto close = time.clock->frame({step * length + open}), next = time.clock->frame({(step + 1) * length});
            const bool opened = frame < close;
            const auto target = opened ? floor + (1 - floor) * value(levels + slot) / 100 : floor;
            // At the end of the timeline the clock stops, and the last step holds.
            const auto edge = opened ? close : next;
            const auto last = edge > frame ? std::min<std::uint64_t>(left.size(), done + (edge - frame)) : left.size();
            if (!settled) gain = target;
            settled = true;
            for (; done < last; ++done) {
                gain = gain < target ? std::min(target, gain + rise) : std::max(target, gain - fall);
                left[done] *= static_cast<float>(gain);
                right[done] *= static_cast<float>(gain);
            }
        }
    }
};
} // namespace

InstrumentProvider step_gate() {
    return {"kj.step-gate", "Step Gate", 1, params, nullptr, {}, {}, {}, {}, 0,
            [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Processor>(state, setup); }};
}
} // namespace kj::native
