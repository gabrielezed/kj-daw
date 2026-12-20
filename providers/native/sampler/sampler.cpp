#include <kj/native/sampler.hpp>

#include <algorithm>
#include <cmath>

namespace kj::native {
namespace {

constexpr std::array modes{ParameterChoice{0, "One-shot"}, ParameterChoice{1, "Note-gated"},
                           ParameterChoice{2, "Sustain loop"}};
constexpr std::array interpolations{ParameterChoice{0, "Linear"}, ParameterChoice{1, "Cubic"}};
constexpr unsigned schema = 2;

// DEVICE-001 (ADR-039): semantics, the conditions under which a parameter acts, and the published
// form of validate_bounds() below.
constexpr ParameterDescriptor describe(ParameterDescriptor descriptor, std::string_view text,
                                       std::span<const ParameterCondition> when = {},
                                       std::span<const ParameterConstraint> rules = {}) {
    descriptor.description = text;
    descriptor.active_when = when;
    descriptor.constraints = rules;
    return descriptor;
}
constexpr std::int32_t sustain_loop[]{2}, held_modes[]{1, 2}, unlooped_modes[]{0, 1}, one_slice[]{1};
constexpr ParameterCondition looping[]{{"mode", sustain_loop}, {"slices", one_slice}};
constexpr ParameterCondition releasing[]{{"mode", held_modes}};
constexpr ParameterCondition unlooped[]{{"mode", unlooped_modes}};
constexpr ParameterCondition unsliced[]{{"slices", one_slice}};
constexpr ParameterConstraint before_end[]{{ParameterRelation::less, "end"}};
constexpr ParameterConstraint after_start[]{{ParameterRelation::greater, "start"}};
constexpr ParameterConstraint before_loop_end[]{{ParameterRelation::less, "loop-end"}};
constexpr ParameterConstraint after_loop_start[]{{ParameterRelation::greater, "loop-start"}};

// Positions are percentages of the source frames, so they stay valid for any sample length.
// The `binding` hint lets generic editors draw them as markers over the bound sample.
constexpr std::array parameters{
    describe({"start", "Sample Start", "%", ParameterKind::continuous, 0, 100, 0.0001, 0.0, {}, "sample", "Sample"},
             "Where playback begins in the sample, as a percentage of its length", {}, before_end),
    describe({"end", "Sample End", "%", ParameterKind::continuous, 0, 100, 0.0001, 100.0, {}, "sample", "Sample"},
             "Where playback ends in the sample, as a percentage of its length", {}, after_start),
    describe({"fade-in", "Fade In", "ms", ParameterKind::integer, 0, 1000, 1, std::int32_t{0}, {}, {}, "Sample"},
             "Linear fade from silence at the start of each note"),
    describe({"fade-out", "Fade Out", "ms", ParameterKind::integer, 0, 1000, 1, std::int32_t{0}, {}, {}, "Sample"},
             "Linear fade to silence before the end of the played region; not used while looping", unlooped),
    describe({"reverse", "Reverse", "", ParameterKind::boolean, 0, 1, 1, false, {}, {}, "Sample"},
             "Plays the region between start and end backwards"),
    describe({"root", "Root Note", "note", ParameterKind::integer, 0, 127, 1, std::int32_t{60}, {}, {}, "Pitch"},
             "MIDI note that plays the sample at its original pitch, or the first slice"),
    describe({"tune", "Transpose", "st", ParameterKind::integer, -48, 48, 1, std::int32_t{0}, {}, {}, "Pitch"},
             "Pitch shift in semitones, applied to every note"),
    describe({"fine", "Fine Tune", "ct", ParameterKind::integer, -100, 100, 1, std::int32_t{0}, {}, {}, "Pitch"},
             "Pitch shift in cents, added to Transpose"),
    describe({"keytrack", "Follow Keyboard", "", ParameterKind::boolean, 0, 1, 1, true, {}, {}, "Pitch"},
             "When on, notes above and below the root play the sample higher and lower", unsliced),
    describe({"mode", "Playback Mode", "", ParameterKind::choice, 0, 2, 1, std::int32_t{0}, modes, {}, "Playback"},
             "One-shot plays the whole region; note-gated stops at note-off; sustain loop repeats the loop while held"),
    describe({"loop-start", "Loop Start", "%", ParameterKind::continuous, 0, 100, 0.0001, 0.0, {}, "sample", "Playback"},
             "Start of the sustain loop, as a percentage of the sample length", looping, before_loop_end),
    describe({"loop-end", "Loop End", "%", ParameterKind::continuous, 0, 100, 0.0001, 100.0, {}, "sample", "Playback"},
             "End of the sustain loop, as a percentage of the sample length", looping, after_loop_start),
    describe({"crossfade", "Loop Crossfade", "ms", ParameterKind::integer, 0, 1000, 1, std::int32_t{0}, {}, {}, "Playback"},
             "Blends the loop end into the audio before the loop start to hide the seam", looping),
    describe({"slices", "Slices", "", ParameterKind::integer, 1, 64, 1, std::int32_t{1}, {}, {}, "Playback"},
             "Splits the region into equal slices played by consecutive keys from the root; 1 plays it whole"),
    describe({"attack", "Attack", "ms", ParameterKind::integer, 0, 10000, 1, std::int32_t{0}, {}, {}, "Envelope"},
             "Time to reach full level after note-on"),
    describe({"decay", "Decay", "ms", ParameterKind::integer, 0, 10000, 1, std::int32_t{0}, {}, {}, "Envelope"},
             "Time to fall from full level to the sustain level"),
    describe({"sustain", "Sustain", "%", ParameterKind::continuous, 0, 100, 0.1, 100.0, {}, {}, "Envelope"},
             "Level held after the decay, as a percentage of full level"),
    describe({"release", "Release", "ms", ParameterKind::integer, 0, 10000, 1, std::int32_t{30}, {}, {}, "Envelope"},
             "Time to fall to silence after note-off; one-shot notes ignore note-off", releasing),
    describe({"level", "Output Level", "dB", ParameterKind::continuous, -60, 12, 0.1, -6.0, {}, {}, "Output"},
             "Overall output gain"),
    describe({"velocity", "Velocity Sensitivity", "%", ParameterKind::integer, 0, 100, 1, std::int32_t{100}, {}, {}, "Output"},
             "How much note velocity scales the level; 0 plays every note at full level"),
    describe({"interpolation", "Interpolation", "", ParameterKind::choice, 0, 1, 1, std::int32_t{1}, interpolations, {}, "Output"},
             "Resampling quality when the pitch changes: linear or cubic"),
};
constexpr std::array audio{AudioBindingDescriptor{"sample", "Sample", true, 2}};

std::int32_t integral(const DeviceState& state, std::string_view id) {
    return std::get<std::int32_t>(*device_value(state, id));
}
double real(const DeviceState& state, std::string_view id) {
    return std::get<double>(*device_value(state, id));
}
bool flag(const DeviceState& state, std::string_view id) {
    return std::get<bool>(*device_value(state, id));
}

void validate_bounds(const DeviceState& state) {
    if (real(state, "start") >= real(state, "end"))
        throw Error(ErrorCode::invalid, "Sample start must be before sample end");
    if (real(state, "loop-start") >= real(state, "loop-end"))
        throw Error(ErrorCode::invalid, "Loop start must be before loop end");
}

// Schema 1 stored start and end in whole permille and always interpolated linearly.
DeviceState migrate(const DeviceState& original) {
    if (original.schema != 1) throw Error(ErrorCode::invalid, "Unsupported sampler state schema");
    auto state = original;
    state.schema = schema;
    for (auto& parameter : state.parameters) {
        if (parameter.id != "start" && parameter.id != "end") continue;
        const auto* permille = std::get_if<std::int32_t>(&parameter.value);
        if (!permille) throw Error(ErrorCode::invalid, "Invalid sampler bound");
        parameter.value = *permille / 10.0;
    }
    if (!device_value(state, "interpolation")) {
        const auto at = std::ranges::lower_bound(state.parameters, std::string_view("interpolation"), {},
                                                 &DeviceParameter::id);
        state.parameters.insert(at, {"interpolation", std::int32_t{0}});
    }
    return state;
}

// Rounds a percentage of `frames` to a whole frame. Values within a millionth of a frame of an
// integer snap to it, so migrated permille bounds select exactly the frames they used to.
std::uint64_t frame_at(std::uint64_t frames, double percent, bool up) {
    const auto exact = static_cast<double>(frames) * percent / 100.0;
    const auto nearest = std::round(exact);
    if (std::abs(exact - nearest) < 1e-6) return static_cast<std::uint64_t>(nearest);
    return static_cast<std::uint64_t>(up ? std::ceil(exact) : std::floor(exact));
}

struct Settings {
    std::shared_ptr<const void> owner;
    const float* samples;
    unsigned channels, rate, root, slices;
    // Played region in source frames. All other positions are virtual: frame 0 is the first played
    // frame, which is the region end when reversed.
    std::uint64_t begin, length;
    std::uint64_t loop_begin, loop_length, crossfade;
    std::uint64_t fade_in, fade_out;
    double transpose;
    float level, velocity, sustain;
    unsigned attack_ms, decay_ms, release_ms;
    bool reverse, gated, looping, keytrack, cubic;
};

// Owns one prepared configuration; notes share it through shared_from_this().
struct Prepared : std::enable_shared_from_this<Prepared> {
    explicit Prepared(Settings value) : data(std::move(value)) {}
    Settings data;
};

struct Voice {
    double step;
    std::uint64_t held, first, length;
    float gain;
    std::uint32_t attack, decay, release;
};
static_assert(sizeof(Voice) <= 64);

float frame(const Settings& data, std::uint64_t index) noexcept {
    const auto source = data.begin + (data.reverse ? data.length - 1 - index : index);
    const auto i = static_cast<std::size_t>(source) * data.channels;
    if (data.channels == 1) return data.samples[i];
    return (data.samples[i] + data.samples[i + 1]) * 0.5f;
}

struct Reader {
    const Settings& data;
    const Voice& voice;
    std::uint64_t loop_begin, loop_end; // Voice-relative; empty when not looping.

    // Neighbours past the loop end wrap to the loop start, and the segment edges hold.
    float at(std::int64_t index) const noexcept {
        if (index < 0) index = 0;
        auto position = static_cast<std::uint64_t>(index);
        if (loop_end > loop_begin && position >= loop_end)
            position = loop_begin + (position - loop_begin) % (loop_end - loop_begin);
        position = std::min(position, voice.length - 1);
        return frame(data, voice.first + position);
    }

    float sample(double position) const noexcept {
        const auto whole = static_cast<std::int64_t>(position);
        const auto t = static_cast<float>(position - static_cast<double>(whole));
        const auto y1 = at(whole), y2 = at(whole + 1);
        if (!data.cubic) return std::lerp(y1, y2, t);
        const auto y0 = at(whole - 1), y3 = at(whole + 2);
        // Catmull-Rom spline through the four neighbouring frames.
        const auto c1 = 0.5f * (y2 - y0);
        const auto c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const auto c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * t + c2) * t + c1) * t + y1;
    }
};

float envelope(const Settings& data, const Voice& voice, std::uint64_t at) noexcept {
    const auto shape = [&](std::uint64_t n) {
        if (n < voice.attack) return static_cast<float>(n) / static_cast<float>(voice.attack);
        n -= voice.attack;
        if (n < voice.decay)
            return 1.0f - (1.0f - data.sustain) * static_cast<float>(n) / static_cast<float>(voice.decay);
        return data.sustain;
    };
    if (at < voice.held) return shape(at);
    if (voice.release == 0) return 0;
    const auto elapsed = at - voice.held;
    if (elapsed >= voice.release) return 0;
    return shape(voice.held) * static_cast<float>(voice.release - elapsed) / static_cast<float>(voice.release);
}

void add_sample(const Voice& voice, const void* prepared, std::uint64_t offset, std::span<float> output) noexcept {
    const auto& data = static_cast<const Prepared*>(prepared)->data;
    std::uint64_t loop_begin = 0, loop_end = 0;
    if (data.looping) {
        if (data.slices > 1) loop_end = voice.length;
        else loop_begin = data.loop_begin, loop_end = data.loop_begin + data.loop_length;
    }
    const Reader reader{data, voice, loop_begin, loop_end};
    const auto span = static_cast<double>(loop_end - loop_begin);
    const auto crossfade = static_cast<double>(std::min(data.crossfade, loop_begin));
    const auto length = static_cast<double>(voice.length);
    for (std::size_t i = 0; i < output.size(); ++i) {
        const auto at = offset + i;
        const auto unwrapped = static_cast<double>(at) * voice.step;
        auto position = unwrapped;
        if (loop_end > loop_begin && position >= static_cast<double>(loop_end))
            position = static_cast<double>(loop_begin) + std::fmod(position - static_cast<double>(loop_begin), span);
        else if (loop_end == loop_begin && position >= length) break;
        auto value = reader.sample(position);
        if (crossfade > 0 && position >= static_cast<double>(loop_end) - crossfade) {
            // The loop tail blends into the material that precedes the loop start.
            const auto t = static_cast<float>((position - (static_cast<double>(loop_end) - crossfade)) / crossfade);
            value = std::lerp(value, reader.sample(position - span), t);
        }
        auto gain = voice.gain * envelope(data, voice, at);
        if (data.fade_in && unwrapped < static_cast<double>(data.fade_in))
            gain *= static_cast<float>(unwrapped / static_cast<double>(data.fade_in));
        if (data.fade_out && loop_end == loop_begin && length - position < static_cast<double>(data.fade_out))
            gain *= static_cast<float>((length - position) / static_cast<double>(data.fade_out));
        output[i] += value * gain;
    }
}

PreparedInstrument prepare(const DeviceState& state, unsigned, std::span<const ResolvedAudioAsset> resources) {
    if (resources.size() != 1) throw Error(ErrorCode::missing, "Assign an available sample");
    const auto& resource = resources.front();
    const auto frames = static_cast<std::uint64_t>(resource.samples.size() / resource.channels);
    if (frames == 0) throw Error(ErrorCode::invalid, "The assigned sample is empty");
    auto begin = std::min(frame_at(frames, real(state, "start"), false), frames - 1);
    auto end = std::clamp(frame_at(frames, real(state, "end"), true), begin + 1, frames);
    const auto length = end - begin;
    const bool reverse = flag(state, "reverse");
    // The loop is clipped to the played region; an empty intersection loops the whole region.
    auto loop_first = std::clamp(frame_at(frames, real(state, "loop-start"), false), begin, end);
    auto loop_last = std::clamp(frame_at(frames, real(state, "loop-end"), true), begin, end);
    if (loop_first >= loop_last) loop_first = begin, loop_last = end;
    const auto loop_begin = reverse ? end - loop_last : loop_first - begin;
    const auto milliseconds = [&](std::string_view id) {
        return static_cast<std::uint64_t>(resource.rate) * static_cast<std::uint64_t>(integral(state, id)) / 1000;
    };
    const auto mode = integral(state, "mode");
    auto settings = std::make_shared<Prepared>(Settings{
        resource.owner, resource.samples.data(), resource.channels, resource.rate,
        static_cast<unsigned>(integral(state, "root")), static_cast<unsigned>(integral(state, "slices")),
        begin, length, loop_begin, loop_last - loop_first, milliseconds("crossfade"),
        milliseconds("fade-in"), milliseconds("fade-out"),
        integral(state, "tune") + integral(state, "fine") / 100.0,
        static_cast<float>(std::pow(10.0, real(state, "level") / 20)),
        static_cast<float>(integral(state, "velocity")) / 100.0f,
        static_cast<float>(real(state, "sustain") / 100.0),
        static_cast<unsigned>(integral(state, "attack")), static_cast<unsigned>(integral(state, "decay")),
        static_cast<unsigned>(integral(state, "release")),
        reverse, mode != 0, mode == 2, flag(state, "keytrack"), integral(state, "interpolation") == 1,
    });
    // The prepared instrument owns the settings, which own a copy of the immutable media handle.
    // Each note pins the same settings and carries its per-note values by value.
    return {std::move(settings), [](const void* prepared, NoteRequest request) {
        const auto& holder = *static_cast<const Prepared*>(prepared);
        const auto& data = holder.data;
        const auto offset = static_cast<int>(request.pitch) - static_cast<int>(data.root);
        std::uint64_t first = 0, length = data.length;
        double semitones = data.transpose;
        if (data.slices > 1) {
            // Consecutive keys from the root play consecutive slices in source order.
            if (offset < 0 || offset >= static_cast<int>(data.slices)) return PreparedNote{};
            const auto index = static_cast<std::uint64_t>(offset);
            const auto lower = data.length * index / data.slices, upper = data.length * (index + 1) / data.slices;
            if (upper == lower) return PreparedNote{};
            first = data.reverse ? data.length - upper : lower;
            length = upper - lower;
        } else if (data.keytrack) {
            semitones += offset;
        }
        const auto step = std::exp2(semitones / 12.0) * data.rate / request.rate;
        const auto frames_for = [&](unsigned ms) { return static_cast<std::uint64_t>(request.rate) * ms / 1000; };
        const Voice voice{step, data.gated ? request.held_frames : UINT64_MAX, first, length,
            data.level * (1.0f - data.velocity + data.velocity * static_cast<float>(request.velocity) / 127.0f),
            static_cast<std::uint32_t>(frames_for(data.attack_ms)), static_cast<std::uint32_t>(frames_for(data.decay_ms)),
            static_cast<std::uint32_t>(frames_for(data.release_ms))};
        auto frames = static_cast<std::uint64_t>(std::ceil(static_cast<double>(length) / step));
        if (data.looping) frames = request.held_frames + voice.release;
        else if (data.gated) frames = std::min(frames, request.held_frames + voice.release);
        if (data.sustain == 0) {
            // The envelope reaches silence after the decay, whatever the note length.
            const auto audible = std::uint64_t{voice.attack} + voice.decay;
            frames = std::min(frames, data.gated ? std::min(request.held_frames, audible) + voice.release : audible);
        }
        // The note pins the settings, which pin the media.
        return PreparedNote::make<Voice, add_sample>(frames, voice, holder.shared_from_this());
    }};
}

} // namespace

const InstrumentProvider& sampler() {
    static const InstrumentProvider provider{"kj.sampler", "Sampler", schema, parameters, nullptr, validate_bounds,
                                             migrate, audio, prepare, device_max_tail_seconds};
    return provider;
}

} // namespace kj::native
