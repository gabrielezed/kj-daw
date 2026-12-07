#include "test_provider.hpp"

namespace kj::test {
namespace {
constexpr ParameterChoice patterns[]{{7, "Quarter"}, {32, "Three quarters"}, {-4, "Half"}};
constexpr ParameterDescriptor parameters[]{
    {"bypass", "Bypass pulse", "", ParameterKind::boolean, 0, 1, 1, false},
    {"amplitude", "Amplitude", "linear", ParameterKind::continuous, 0, 0.75, 0.005, 0.25},
    {"width", "Pulse width", "", ParameterKind::choice, -4, 32, 1, std::int32_t{7}, patterns}};

struct Pulse { float amplitude; unsigned duty; };

void add(const Pulse& state, const void*, std::uint64_t offset, std::span<float> out) noexcept {
    for (auto& sample : out) sample += offset++ % 32 < state.duty ? state.amplitude : -state.amplitude;
}

PreparedInstrument prepare(const DeviceState& state, unsigned) {
    const auto bypass = std::get<bool>(*device_value(state, "bypass"));
    const auto width = std::get<std::int32_t>(*device_value(state, "width"));
    const auto amplitude = static_cast<float>(std::get<double>(*device_value(state, "amplitude")));
    auto pulse = std::make_shared<const Pulse>(Pulse{bypass ? 0.0f : amplitude, width == 7 ? 8u : width == 32 ? 24u : 16u});
    return {std::move(pulse), [](const void* configuration, NoteRequest note) {
        return PreparedNote::make<Pulse, add>(note.held_frames, *static_cast<const Pulse*>(configuration));
    }};
}
}

const InstrumentProvider& pulse_fixture() {
    static constexpr InstrumentProvider provider{"test.pulse", "Test Pulse", 3, parameters, prepare};
    return provider;
}
}
