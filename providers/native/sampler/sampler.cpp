#include <kj/native/sampler.hpp>

#include <cmath>

namespace kj::native {
namespace {

constexpr std::array modes{ParameterChoice{0, "One-shot"}, ParameterChoice{1, "Note-gated"}};
constexpr std::array parameters{
    ParameterDescriptor{"root", "Root MIDI Note", "", ParameterKind::integer, 0, 127, 1, std::int32_t{60}},
    ParameterDescriptor{"mode", "Playback Mode", "", ParameterKind::choice, 0, 1, 1, std::int32_t{0}, modes},
    ParameterDescriptor{"level", "Output Level", "dB", ParameterKind::continuous, -60, 12, 0.1, -6.0},
    ParameterDescriptor{"start", "Sample Start", "‰", ParameterKind::integer, 0, 999, 1, std::int32_t{0}},
    ParameterDescriptor{"end", "Sample End", "‰", ParameterKind::integer, 1, 1000, 1, std::int32_t{1000}},
    ParameterDescriptor{"release", "Release", "ms", ParameterKind::integer, 0, 2000, 1, std::int32_t{30}},
};
constexpr std::array audio{AudioBindingDescriptor{"sample", "Sample", true, 2}};

unsigned integral(const DeviceState& state, std::string_view id) {
    return static_cast<unsigned>(std::get<std::int32_t>(*device_value(state, id)));
}

void validate_bounds(const DeviceState& state) {
    if (integral(state, "start") >= integral(state, "end"))
        throw Error(ErrorCode::invalid, "Sample start must be before sample end");
}

struct Settings {
    std::shared_ptr<const void> owner;
    std::span<const float> samples;
    std::uint64_t begin, end;
    unsigned rate, channels, root, release_ms;
    float level;
    bool gated;
};

struct Voice {
    const float* samples;
    double step;
    std::uint64_t begin, end, held, release;
    float gain;
    unsigned channels;
};

void add_sample(const Voice& voice, const void*, std::uint64_t offset, std::span<float> output) noexcept {
    const auto mono = [&](std::uint64_t frame) {
        const auto i = static_cast<std::size_t>(frame) * voice.channels;
        if (voice.channels == 1) return voice.samples[i];
        return (voice.samples[i] + voice.samples[i + 1]) * 0.5f;
    };
    for (std::size_t i = 0; i < output.size(); ++i) {
        const auto at = offset + i;
        const auto position = static_cast<double>(at) * voice.step;
        if (position >= static_cast<double>(voice.end - voice.begin)) break;
        const auto first = static_cast<std::uint64_t>(position);
        const auto left = voice.begin + first;
        const auto right = std::min(voice.end - 1, left + 1);
        const auto fractional = static_cast<float>(position - static_cast<double>(first));
        float envelope = 1;
        if (at >= voice.held)
            envelope = static_cast<float>(voice.release - (at - voice.held)) / static_cast<float>(voice.release);
        output[i] += std::lerp(mono(left), mono(right), fractional) * voice.gain * envelope;
    }
}

PreparedInstrument prepare(const DeviceState& state, unsigned, std::span<const ResolvedAudioAsset> resources) {
    if (resources.size() != 1) throw Error(ErrorCode::missing, "Assign an available sample");
    const auto& resource = resources.front();
    const auto frames = resource.samples.size() / resource.channels;
    auto settings = std::make_shared<const Settings>(Settings{
        resource.owner, resource.samples, frames * integral(state, "start") / 1000,
        (frames * integral(state, "end") + 999) / 1000,
        resource.rate, resource.channels, integral(state, "root"), integral(state, "release"),
        static_cast<float>(std::pow(10.0, std::get<double>(*device_value(state, "level")) / 20)),
        integral(state, "mode") == 1,
    });
    // The prepared instrument owns a copy of the immutable media handle.
    // The note payload carries its numeric settings by value and pins that same media.
    return {std::move(settings), [](const void* prepared, NoteRequest request) {
        const auto& data = *static_cast<const Settings*>(prepared);
        const auto semitones = static_cast<int>(request.pitch) - static_cast<int>(data.root);
        const auto step = std::exp2(semitones / 12.0) * data.rate / request.rate;
        const auto natural = static_cast<std::uint64_t>(std::ceil(static_cast<double>(data.end - data.begin) / step));
        const auto release = static_cast<std::uint64_t>(request.rate) * data.release_ms / 1000;
        const auto frames = data.gated ? std::min(natural, request.held_frames + release) : natural;
        const auto held = data.gated ? request.held_frames : UINT64_MAX;
        return PreparedNote::make<Voice, add_sample>(frames, {data.samples.data(), step, data.begin, data.end,
            held, release, data.level * static_cast<float>(request.velocity) / 127.0f, data.channels}, data.owner);
    }};
}

} // namespace

const InstrumentProvider& sampler() {
    static const InstrumentProvider provider{"kj.sampler", "Sampler", 1, parameters, nullptr, validate_bounds, nullptr,
                                               audio, prepare, device_max_tail_seconds};
    return provider;
}

} // namespace kj::native
