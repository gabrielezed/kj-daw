#include <kj/native/poly_synth.hpp>
#include <cmath>
#include <numbers>

namespace kj::native {
namespace {
enum class Shape : std::int32_t { sine, triangle, saw, square };
using enum ParameterKind;
constexpr ParameterChoice waveform_options[]{{0, "Sine"}, {1, "Triangle"}, {2, "Saw"}, {3, "Square"}};
constexpr ParameterDescriptor parameters[]{
    {"waveform", "Oscillator waveform", "enum", choice, 0, 3, 1, std::int32_t{1}, waveform_options, {}, {},
     "Oscillator shape: sine, triangle, saw or square"},
    {"level", "Level", "permille", integer, 0, 1000, 1, std::int32_t{180}, {}, {}, {}, "Output level of each voice"},
    {"attack", "Attack", "ms", integer, 0, 2000, 1, std::int32_t{8}, {}, {}, {}, "Time to reach full level after note-on"},
    {"decay", "Decay", "ms", integer, 0, 2000, 1, std::int32_t{120}, {}, {}, {}, "Time to fall from full level to the sustain level"},
    {"sustain", "Sustain", "permille", integer, 0, 1000, 1, std::int32_t{650}, {}, {}, {}, "Level held while the note is down"},
    {"release", "Release", "ms", integer, 0, 2000, 1, std::int32_t{160}, {}, {}, {}, "Time to fall to silence after note-off"},
};

struct Patch { Shape waveform; unsigned attack, decay, release; int level; double sustain; };
struct Tone { Patch patch; std::uint64_t held; double step, level; };

double poly_blep(double phase, double step) noexcept {
    if (phase < step) {
        const auto x = phase / step;
        return x + x - x * x - 1.0;
    }
    if (phase > 1.0 - step) {
        const auto x = (phase - 1.0) / step;
        return x * x + x + x + 1.0;
    }
    return 0.0;
}

double triangle_corner(double distance, double step) noexcept {
    const auto weight = std::max(0.0, 1.0 - distance / step);
    return step * (4.0 / 3.0) * weight * weight * weight;
}

double oscillator(Shape waveform, double cycles, double step) noexcept {
    const auto phase = cycles - std::floor(cycles);
    switch (waveform) {
    case Shape::sine: return std::sin(2 * std::numbers::pi * phase);
    case Shape::triangle:
        return 4.0 * std::abs(phase - 0.5) - 1.0
            - triangle_corner(std::min(phase, 1.0 - phase), step)
            + triangle_corner(std::abs(phase - 0.5), step);
    case Shape::saw: return 2.0 * phase - 1.0 - poly_blep(phase, step);
    case Shape::square:
        return (phase < 0.5 ? 1.0 : -1.0) + poly_blep(phase, step)
            - poly_blep(phase < 0.5 ? phase + 0.5 : phase - 0.5, step);
    }
    return 0.0;
}

double held_level(const Patch& patch, std::uint64_t age) noexcept {
    if (age < patch.attack) return static_cast<double>(age) / patch.attack;
    const auto decay_age = age - patch.attack;
    if (decay_age < patch.decay)
        return std::lerp(1.0, patch.sustain, static_cast<double>(decay_age) / patch.decay);
    return patch.sustain;
}

void add(const Tone& tone, const void*, std::uint64_t age, std::span<float> output) noexcept {
    const auto& patch = tone.patch;
    const auto end = tone.held + patch.release;
    for (auto& sample : output) {
        const auto envelope = age < tone.held ? held_level(patch, age) :
            held_level(patch, tone.held) * (static_cast<double>(end - age) / patch.release);
        sample += static_cast<float>(oscillator(patch.waveform, tone.step * static_cast<double>(age), tone.step)
                                      * tone.level * envelope);
        ++age;
    }
}

PreparedNote prepare_note(const void* context, NoteRequest request) {
    const auto& patch = *static_cast<const Patch*>(context);
    const auto hz = 440.0 * std::exp2((static_cast<double>(request.pitch) - 69) / 12);
    if (hz >= request.rate / 2.0) return {};
    const auto velocity = static_cast<double>(request.velocity) / 127;
    return PreparedNote::make<Tone, add>(request.held_frames + patch.release,
        {patch, request.held_frames, hz / request.rate, patch.level * velocity / 1000});
}

PreparedInstrument prepare(const DeviceState& state, unsigned rate) {
    const auto value = [&state](std::string_view id) { return std::get<std::int32_t>(*device_value(state, id)); };
    const auto frames = [&](std::string_view id) { return static_cast<unsigned>(value(id)) * rate / 1000; };
    return {std::make_shared<const Patch>(Patch{static_cast<Shape>(value("waveform")), frames("attack"), frames("decay"),
        frames("release"), value("level"), value("sustain") / 1000.0}), prepare_note};
}

void validate(const DeviceState& state) {
    if (!state.opaque.empty()) throw Error(ErrorCode::invalid, "Poly Synth has no opaque state");
}
}

const InstrumentProvider& poly_synth() {
    static const InstrumentProvider provider{"kj.poly-synth", "Poly Synth", 1, parameters, prepare, validate};
    return provider;
}
}
