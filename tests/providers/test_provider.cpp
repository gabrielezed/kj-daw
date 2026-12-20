#include "test_provider.hpp"
#include <thread>

namespace kj::test {
namespace {
constexpr ParameterChoice patterns[]{{7, "Quarter"}, {32, "Three quarters"}, {-4, "Half"}};
// DEVICE-001: an external provider publishes semantics and conditions without core changes.
constexpr std::int32_t sounding[]{0};
constexpr ParameterCondition unbypassed[]{{"bypass", sounding}};
constexpr ParameterDescriptor parameters[]{
    {"bypass", "Bypass pulse", "", ParameterKind::boolean, 0, 1, 1, false, {}, {}, {}, "Silences the pulse"},
    {"amplitude", "Amplitude", "linear", ParameterKind::continuous, 0, 0.75, 0.005, 0.25, {}, {}, {},
     "Peak level of the pulse", unbypassed},
    {"width", "Pulse width", "", ParameterKind::choice, -4, 32, 1, std::int32_t{7}, patterns, {}, {},
     "Share of each 32-sample cycle that is high", unbypassed}};

unsigned duty(std::int32_t width) { return width == 7 ? 8u : width == 32 ? 24u : 16u; }

struct Pulse { float amplitude; unsigned duty; };

void add(const Pulse& state, const void*, std::uint64_t offset, std::span<float> out) noexcept {
    for (auto& sample : out) sample += offset++ % 32 < state.duty ? state.amplitude : -state.amplitude;
}

PreparedInstrument prepare(const DeviceState& state, unsigned) {
    const auto bypass = std::get<bool>(*device_value(state, "bypass"));
    const auto width = std::get<std::int32_t>(*device_value(state, "width"));
    const auto amplitude = static_cast<float>(std::get<double>(*device_value(state, "amplitude")));
    auto pulse = std::make_shared<const Pulse>(Pulse{bypass ? 0.0f : amplitude, duty(width)});
    return {std::move(pulse), [](const void* configuration, NoteRequest note) {
        return PreparedNote::make<Pulse, add>(note.held_frames, *static_cast<const Pulse*>(configuration));
    }};
}


// API-010: an external provider declares a parameterized mutation and a query without core changes.
constexpr ParameterDescriptor scale_arguments[]{
    {"factor", "Factor", "", ParameterKind::continuous, 0, 4, 0.01, 0.5, {}, {}, {}, "Multiplies the amplitude"}};
constexpr ParameterDescriptor duty_results[]{
    {"high", "High samples", "samples", ParameterKind::integer, 0, 32, 1, std::int32_t{8}}};
DeviceState scale(const DeviceOperationContext& context) {
    auto state = context.state;
    const auto factor = std::get<double>(context.arguments.front().value);
    for (auto& parameter : state.parameters)
        if (parameter.id == "amplitude") parameter.value = std::min(0.75, std::get<double>(parameter.value) * factor);
    return state;
}
std::vector<DeviceParameter> high_samples(const DeviceOperationContext& context) {
    return {{"high", static_cast<std::int32_t>(duty(std::get<std::int32_t>(*device_value(context.state, "width"))))}};
}
constexpr DeviceOperation operations[]{
    {"scale", "Scale amplitude", "Multiplies the amplitude, limited to its maximum", DeviceOperationKind::mutation,
     scale_arguments, {}, {}, false, scale},
    {"duty", "Duty", "Reports how many samples of each cycle are high", DeviceOperationKind::query, {}, duty_results,
     {}, false, nullptr, high_samples}};
}

const InstrumentProvider& pulse_fixture() {
    static const InstrumentProvider provider{"test.pulse", "Test Pulse", 3, parameters, prepare, {}, {}, {}, {},
                                             device_default_tail_seconds, {}, {}, {}, {}, {}, {}, {}, operations};
    return provider;
}
}

namespace kj::test {
namespace {
struct Memory final : RetainedProcessor {
    DeviceState state;
    bool offline;
    float level, envelope{};
    int held{};
    std::array<float, 7> delay{};
    unsigned head{};
    std::thread::id processing;

    Memory(const DeviceState& config, ProcessorSetup setup)
        : state(config), offline(setup.offline),
          level(static_cast<float>(std::get<double>(*device_value(config, "level")))) {
        if (setup.channels != 2 || !setup.rate || setup.max_block > 256)
            throw Error(ErrorCode::invalid, "Invalid setup");
        ++created;
    }
    ProcessorTiming activate() override { return {latency.load(), tail.load()}; }
    void reset() noexcept override {
        ++resets;
        delay.fill(0);
        head = 0;
        held = 0;
        envelope = 0;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        processing = std::this_thread::get_id();
        for (std::size_t i = 0; i < left.size(); ++i) {
            while (!events.empty() && events.front().offset == i) {
                held = std::max(0, held + (events.front().on ? 1 : -1));
                events = events.subspan(1);
            }
            left[i] = delay[head];
            right[i] = -left[i] * 0.5f;
            envelope = held ? level * static_cast<float>(held) : std::max(0.0f, envelope - level / 8);
            delay[head] = envelope;
            head = (head + 1) % 7;
        }
    }
    void deactivate() noexcept override { ++released; }
    DeviceState capture() const override { return state; }
    ~Memory() override {
        if (!offline && processing == std::this_thread::get_id()) ++callback_destructions;
        ++destroyed;
    }
};

std::unique_ptr<RetainedProcessor> create_memory(const DeviceState& state, ProcessorSetup setup) {
    entered = true;
    while (stall.load()) std::this_thread::yield();
    return std::make_unique<Memory>(state, setup);
}
}

const InstrumentProvider& memory_fixture() {
    static constexpr ParameterDescriptor params[]{
        {"level", "Memory level", "", ParameterKind::continuous, 0.01, 0.5, 0.01, 0.25}};
    static const InstrumentProvider provider{"test.memory", "Memory", 1, params, nullptr,
        nullptr, nullptr, {}, nullptr, 1, create_memory};
    return provider;
}
}
