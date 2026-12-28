#include <kj/native/sampler.hpp>

#include "../dsp/pitch.hpp"
#include <kj/sample_analysis.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace kj::native {
namespace {

constexpr std::array modes{ParameterChoice{0, "One-shot"}, ParameterChoice{1, "Note-gated"},
                           ParameterChoice{2, "Sustain loop"}};
constexpr std::array interpolations{ParameterChoice{0, "Linear"}, ParameterChoice{1, "Cubic"}};
constexpr unsigned schema = 4;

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
constexpr ParameterDescriptor moves(ParameterDescriptor descriptor, ParameterResponse response) {
    descriptor.response = response;
    return descriptor;
}
constexpr ParameterDescriptor fixed(ParameterDescriptor descriptor) {
    descriptor.automatable = false;
    return descriptor;
}
// Automation of numeric parameters is written in their own units.
template<std::size_t N> constexpr std::array<ParameterDescriptor, N> in_units(std::array<ParameterDescriptor, N> list) {
    for (auto& item : list)
        if (item.kind == ParameterKind::integer || item.kind == ParameterKind::continuous) item.scale = ParameterScale::linear;
    return list;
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
constexpr std::array parameters = in_units(std::array{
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
    moves(describe({"tune", "Transpose", "st", ParameterKind::integer, -48, 48, 1, std::int32_t{0}, {}, {}, "Pitch"},
             "Pitch shift in semitones, applied to every note"), ParameterResponse::semitones),
    moves(describe({"fine", "Fine Tune", "ct", ParameterKind::integer, -100, 100, 1, std::int32_t{0}, {}, {}, "Pitch"},
             "Pitch shift in cents, added to Transpose"), ParameterResponse::cents),
    moves(describe({"bend-range", "Pitch Bend Range", "st", ParameterKind::integer, 0, 48, 1, std::int32_t{2}, {}, {}, "Pitch"},
             "Semitones that a full pitch bend moves the notes up or down"), ParameterResponse::bend_range),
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
    fixed(describe({"slices", "Slices", "", ParameterKind::integer, 1, 64, 1, std::int32_t{1}, {}, {}, "Playback"},
             "Divides the region equally unless custom markers are set. Clear markers before changing the count.")),
    describe({"velocity-slices", "Slice by Velocity", "", ParameterKind::boolean, 0, 1, 1, false, {}, {}, "Playback"},
             "Velocity spreads over slices: slice = floor((velocity - 1) * slices / 127); "
             "slice n from 0 starts at velocity ceil(127n/slices) + 1. Keys transpose from root."),
    describe({"attack", "Attack", "ms", ParameterKind::integer, 0, 10000, 1, std::int32_t{0}, {}, {}, "Envelope"},
             "Time to reach full level after note-on"),
    describe({"decay", "Decay", "ms", ParameterKind::integer, 0, 10000, 1, std::int32_t{0}, {}, {}, "Envelope"},
             "Time to fall from full level to the sustain level"),
    describe({"sustain", "Sustain", "%", ParameterKind::continuous, 0, 100, 0.1, 100.0, {}, {}, "Envelope"},
             "Level held after the decay, as a percentage of full level"),
    describe({"release", "Release", "ms", ParameterKind::integer, 0, 10000, 1, std::int32_t{30}, {}, {}, "Envelope"},
             "Time to fall to silence after note-off; one-shot notes ignore note-off", releasing),
    moves(describe({"level", "Output Level", "dB", ParameterKind::continuous, -60, 12, 0.1, -6.0, {}, {}, "Output"},
             "Overall output gain"), ParameterResponse::decibels),
    describe({"velocity", "Velocity Sensitivity", "%", ParameterKind::integer, 0, 100, 1, std::int32_t{100}, {}, {}, "Output"},
             "How much note velocity scales the level; 0 plays every note at full level"),
    describe({"interpolation", "Interpolation", "", ParameterKind::choice, 0, 1, 1, std::int32_t{1}, interpolations, {}, "Output"},
             "Resampling quality when the pitch changes: linear or cubic"),
    describe({"stereo", "Stereo", "", ParameterKind::boolean, 0, 1, 1, true, {}, {}, "Output"},
             "Plays a two-channel sample in stereo. When off, both channels are summed to mono as (L + R) / 2; "
             "mono samples play the same either way"),
});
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

// Schema 3 stores interior boundaries as little-endian billionths of the selected region.
// An empty blob retains exact integer division for historical equal slices.
constexpr std::uint32_t scale = 1'000'000'000;
constexpr std::size_t most_slices = 64;
using Cuts = std::vector<std::uint32_t>;
Cuts boundaries(const DeviceState& state) {
    const auto count = static_cast<unsigned>(integral(state, "slices"));
    const auto bytes = state.opaque.view();
    if (!bytes.empty() && bytes.size() != 4 * (count - 1))
        throw Error(ErrorCode::invalid, "Clear custom markers before changing the slice count: invoke \"clear-markers\" first");
    Cuts result{0};
    for (unsigned i = 1; i < count; ++i) {
        auto cut = static_cast<std::uint32_t>(std::uint64_t{scale} * i / count);
        if (!bytes.empty()) {
            cut = 0;
            for (unsigned j = 0; j < 4; ++j)
                cut |= std::uint32_t{bytes[(i - 1) * 4 + j]} << (8 * j);
        }
        if (cut <= result.back() || cut >= scale) throw Error(ErrorCode::invalid, "Slice markers must increase");
        result.push_back(cut);
    }
    result.push_back(scale);
    return result;
}
DeviceState marked(DeviceState state, const Cuts& cuts) {
    std::vector<std::uint8_t> bytes;
    for (size_t i = 1; i + 1 < cuts.size(); ++i)
        for (unsigned j = 0; j < 4; ++j)
            bytes.push_back(static_cast<std::uint8_t>(cuts[i] >> (8 * j)));
    state.opaque = std::move(bytes);
    for (auto& p : state.parameters)
        if (p.id == "slices") p.value = static_cast<std::int32_t>(cuts.size() - 1);
    (void)boundaries(state);
    return state;
}
size_t marker_index(const DeviceOperationContext& context) {
    const auto index = std::get<std::int32_t>(context.arguments[0].value);
    if (index < 1 || index >= integral(context.state, "slices"))
        throw Error(ErrorCode::invalid, "Marker must be between two existing slices");
    return static_cast<size_t>(index);
}
std::vector<DeviceParameter> read_marker(const DeviceOperationContext& context) {
    const auto index = marker_index(context);
    return {{"position", boundaries(context.state)[index] / 1e7}, {"custom", !context.state.opaque.empty()}};
}
DeviceState edit_marker(const DeviceOperationContext& context) {
    auto cuts = boundaries(context.state);
    cuts[marker_index(context)] = static_cast<std::uint32_t>(std::llround(std::get<double>(context.arguments[1].value) * 1e7));
    return marked(context.state, cuts);
}
DeviceState clear_markers(const DeviceOperationContext& context) {
    auto state = context.state;
    state.opaque = {};
    return state;
}
DeviceState add_marker(const DeviceOperationContext& context) {
    auto cuts = boundaries(context.state);
    if (cuts.size() > most_slices) throw Error(ErrorCode::limit, "The region already has 64 slices");
    const auto cut = static_cast<std::uint32_t>(std::llround(std::get<double>(context.arguments[0].value) * 1e7));
    const auto next = std::ranges::lower_bound(cuts, cut);
    if (next == cuts.end() || *next == cut) throw Error(ErrorCode::invalid, "A slice already starts or ends here");
    cuts.insert(next, cut);
    return marked(context.state, cuts);
}
DeviceState remove_marker(const DeviceOperationContext& context) {
    auto cuts = boundaries(context.state);
    cuts.erase(cuts.begin() + static_cast<std::ptrdiff_t>(marker_index(context)));
    return marked(context.state, cuts);
}
DeviceState join_slices(const DeviceOperationContext& context) { return marked(context.state, {0, scale}); }

// Slice boundaries as fractions of the whole sample, for editors that draw them over the waveform.
std::vector<double> read_divisions(const DeviceState& state) {
    const auto start = real(state, "start") / 100, length = real(state, "end") / 100 - start;
    std::vector<double> result;
    const auto cuts = boundaries(state);
    for (std::size_t i = 1; i + 1 < cuts.size(); ++i) result.push_back(start + length * cuts[i] / scale);
    return result;
}
std::vector<DeviceInvocation> write_divisions(const DeviceState& state, std::span<const double> divisions) {
    const auto start = real(state, "start") / 100, length = real(state, "end") / 100 - start;
    std::vector<DeviceInvocation> result{{"join-slices", {}}};
    std::vector<std::uint32_t> cuts;
    for (const auto division : divisions) {
        const auto place = (division - start) / length;
        if (!(place > 0 && place < 1)) continue; // Outside the played region.
        const auto cut = static_cast<std::uint32_t>(std::llround(place * scale));
        if (cut == 0 || cut == scale || std::ranges::find(cuts, cut) != cuts.end()) continue;
        cuts.push_back(cut);
        result.push_back({"add-marker", {{"position", cut / 1e7}}});
    }
    return result;
}
void validate_bounds(const DeviceState& state) {
    (void)boundaries(state);
    if (real(state, "start") >= real(state, "end"))
        throw Error(ErrorCode::invalid, "Sample start must be before sample end");
    if (real(state, "loop-start") >= real(state, "loop-end"))
        throw Error(ErrorCode::invalid, "Loop start must be before loop end");
}

// Schemas 1 to 3 always summed stereo samples to mono.
DeviceState keep_mono(DeviceState state) {
    state.schema = schema;
    const auto at = std::ranges::lower_bound(state.parameters, std::string_view("stereo"), {}, &DeviceParameter::id);
    if (at == state.parameters.end() || at->id != "stereo") state.parameters.insert(at, {"stereo", false});
    return state;
}

// Schema 1 stored start and end in whole permille and always interpolated linearly.
DeviceState migrate(const DeviceState& original) {
    if (original.schema == 2 || original.schema == 3) return keep_mono(original);
    if (original.schema != 1) throw Error(ErrorCode::invalid, "Unsupported sampler state schema");
    auto state = keep_mono(original);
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
    bool reverse, gated, looping, keytrack, cubic, velocity_slices, stereo;
    Cuts markers;
};

// Owns one prepared configuration; notes share it through shared_from_this().
struct Prepared : std::enable_shared_from_this<Prepared> {
    explicit Prepared(Settings value) : data(std::move(value)) {}
    Settings data;
};

constexpr std::uint64_t max_slowdown = 4096;

struct Voice {
    double step;
    std::uint64_t held, first, length;
    float gain;
    std::uint32_t attack, decay, release;
};
static_assert(sizeof(Voice) <= 64);

enum class Tap { sum, left, right };

float frame(const Settings& data, std::uint64_t index, Tap tap) noexcept {
    const auto source = data.begin + (data.reverse ? data.length - 1 - index : index);
    const auto i = static_cast<std::size_t>(source) * data.channels;
    if (data.channels == 1 || tap == Tap::left) return data.samples[i];
    if (tap == Tap::right) return data.samples[i + 1];
    return (data.samples[i] + data.samples[i + 1]) * 0.5f;
}

struct Reader {
    const Settings& data;
    const Voice& voice;
    std::uint64_t loop_begin, loop_end; // Voice-relative; empty when not looping.

    // Neighbours past the loop end wrap to the loop start, and the segment edges hold.
    float at(std::int64_t index, Tap tap) const noexcept {
        if (index < 0) index = 0;
        auto position = static_cast<std::uint64_t>(index);
        if (loop_end > loop_begin && position >= loop_end)
            position = loop_begin + (position - loop_begin) % (loop_end - loop_begin);
        position = std::min(position, voice.length - 1);
        return frame(data, voice.first + position, tap);
    }

    float sample(double position, Tap tap) const noexcept {
        const auto whole = static_cast<std::int64_t>(position);
        const auto t = static_cast<float>(position - static_cast<double>(whole));
        const auto y1 = at(whole, tap), y2 = at(whole + 1, tap);
        if (!data.cubic) return std::lerp(y1, y2, t);
        const auto y0 = at(whole - 1, tap), y3 = at(whole + 2, tap);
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

// Adds the mono sum to `output` when `right` is empty, otherwise one source channel to each side.
void add_sample(const Voice& voice, const void* prepared, const NoteModulation& modulation, std::uint64_t offset,
                std::span<float> output, std::span<float> right) noexcept {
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
        const auto moved = modulation.at(at);
        const auto unwrapped = moved.travel * voice.step;
        auto position = unwrapped;
        if (loop_end > loop_begin && position >= static_cast<double>(loop_end))
            position = static_cast<double>(loop_begin) + std::fmod(position - static_cast<double>(loop_begin), span);
        else if (loop_end == loop_begin && position >= length) break;
        const auto read = [&](Tap tap) {
            const auto value = reader.sample(position, tap);
            if (!(crossfade > 0 && position >= static_cast<double>(loop_end) - crossfade)) return value;
            // The loop tail blends into the material that precedes the loop start.
            const auto t = static_cast<float>((position - (static_cast<double>(loop_end) - crossfade)) / crossfade);
            return std::lerp(value, reader.sample(position - span, tap), t);
        };
        auto gain = voice.gain * moved.gain * envelope(data, voice, at);
        if (data.fade_in && unwrapped < static_cast<double>(data.fade_in))
            gain *= static_cast<float>(unwrapped / static_cast<double>(data.fade_in));
        if (data.fade_out && loop_end == loop_begin && length - position < static_cast<double>(data.fade_out))
            gain *= static_cast<float>((length - position) / static_cast<double>(data.fade_out));
        if (right.empty()) output[i] += read(Tap::sum) * gain;
        else {
            output[i] += read(Tap::left) * gain;
            right[i] += read(Tap::right) * gain;
        }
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
        reverse, mode != 0, mode == 2, flag(state, "keytrack"), integral(state, "interpolation") == 1, flag(state, "velocity-slices"),
        resource.channels == 2 && flag(state, "stereo"), state.opaque.empty() ? Cuts{} : boundaries(state),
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
            std::uint64_t index;
            if (data.velocity_slices) {
                if (!request.velocity || request.velocity > 127) return PreparedNote{};
                index = (request.velocity - 1u) * data.slices / 127u;
                semitones += offset;
            } else {
                if (offset < 0 || offset >= static_cast<int>(data.slices)) return PreparedNote{};
                index = static_cast<std::uint64_t>(offset);
            }
            const auto boundary = [&](std::uint64_t i) {
                if (data.markers.empty()) return data.length * i / data.slices;
                return data.length / scale * data.markers[i] +
                       ((data.length % scale) * data.markers[i] + scale / 2) / scale;
            };
            const auto lower = boundary(index), upper = boundary(index + 1);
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
        // The slowest modulation plays the material this many times longer.
        if (request.modulation.live) frames = request.held_frames + voice.release;
        if (request.modulation) frames = request.modulation.frames_for(static_cast<double>(length) / step, frames * max_slowdown);
        if (data.looping) frames = request.held_frames + voice.release;
        else if (data.gated) frames = std::min(frames, request.held_frames + voice.release);
        if (data.sustain == 0) {
            // The envelope reaches silence after the decay, whatever the note length.
            const auto audible = std::uint64_t{voice.attack} + voice.decay;
            frames = std::min(frames, data.gated ? std::min(request.held_frames, audible) + voice.release : audible);
        }
        // The note pins the settings, which pin the media.
        return PreparedNote::make_modulated<Voice, add_sample>(frames, voice, holder.shared_from_this(),
                                                               std::move(request.modulation), data.stereo);
    }};
}

// API-010 (ADR-036): root detection on the played region.
std::optional<dsp::PitchEstimate> detect_pitch_candidate(const DeviceState& state, const ResolvedAudioAsset& resource) {
    const auto frames = static_cast<std::uint64_t>(resource.samples.size() / resource.channels);
    if (frames == 0) return std::nullopt;
    const auto begin = std::min(frame_at(frames, real(state, "start"), false), frames - 1);
    return dsp::detect_pitch_estimate(resource, begin, std::clamp(frame_at(frames, real(state, "end"), true), begin + 1, frames));
}

struct Detected {
    std::int32_t note, cents;
    double frequency, confidence;
    bool uncertain{};
};
Detected detect_root(const DeviceOperationContext& context) {
    if (context.audio.size() != 1) throw Error(ErrorCode::missing, "Assign an available sample");
    const auto pitch = detect_pitch_candidate(context.state, context.audio.front());
    if (!pitch) throw Error(ErrorCode::invalid, "No stable pitch was found in the played region");
    const auto exact = 69 + 12 * std::log2(pitch->frequency / 440.0);
    const auto note = std::clamp(static_cast<std::int32_t>(std::lround(exact)), 0, 127);
    const auto cents = std::clamp(static_cast<std::int32_t>(std::lround((exact - note) * 100)), -100, 100);
    return {note, cents, std::clamp(pitch->frequency, 8.0, 20000.0), std::clamp(pitch->confidence * 100, 0.0, 100.0), pitch->uncertain};
}

std::vector<DeviceParameter> detect_root_query(const DeviceOperationContext& context) {
    const auto found = detect_root(context);
    return {{"note", found.note}, {"cents", found.cents}, {"frequency", found.frequency},
            {"confidence", found.confidence}, {"uncertain", found.uncertain}};
}

DeviceState match_root(const DeviceOperationContext& context) {
    const auto found = detect_root(context);
    const bool allow_uncertain = !context.arguments.empty() && std::get<std::int32_t>(context.arguments[0].value) != 0;
    if (found.uncertain && !allow_uncertain)
        throw Error(ErrorCode::invalid, "Detected pitch is uncertain; pass allow-uncertain=i:1 to apply it");
    auto state = context.state;
    for (auto& parameter : state.parameters) {
        if (parameter.id == "root") parameter.value = found.note;
        if (parameter.id == "fine") parameter.value = -found.cents;
    }
    return state;
}

PitchMapping sampler_pitch_mapping(const DeviceState& state, std::span<const ResolvedAudioAsset> bound_audio) {
    if (bound_audio.size() != 1) return {false, true, 0.0, false, "Assign an available sample"};
    if (integral(state, "slices") > 1) {
        if (flag(state, "velocity-slices"))
            return {false, true, 0.0, false, "Velocity selects different slices, which may have different pitches"};
        return {false, true, 0.0, false, "Slices are mapped to keys, so written notes do not share one fixed pitch mapping"};
    }
    const auto pitch = detect_pitch_candidate(state, bound_audio.front());
    if (!pitch) return {false, true, 0.0, false, "No pitch was found in the played region"};
    const double sample_midi = 69.0 + 12.0 * std::log2(pitch->frequency / 440.0);
    const double shift = static_cast<double>(integral(state, "tune")) + static_cast<double>(integral(state, "fine")) / 100.0;
    if (flag(state, "keytrack")) {
        const double root = static_cast<double>(integral(state, "root"));
        return {true, true, sample_midi - root + shift, pitch->uncertain, {}};
    }
    return {true, false, sample_midi + shift, pitch->uncertain, {}};
}

constexpr std::array detected{
    ParameterDescriptor{"note", "Detected Note", "note", ParameterKind::integer, 0, 127, 1, std::int32_t{60}},
    ParameterDescriptor{"cents", "Offset", "ct", ParameterKind::integer, -100, 100, 1, std::int32_t{0}},
    ParameterDescriptor{"frequency", "Frequency", "Hz", ParameterKind::continuous, 8, 20000, 0.01, 440.0},
    ParameterDescriptor{"confidence", "Confidence", "%", ParameterKind::continuous, 0, 100, 0.01, 0.0},
    ParameterDescriptor{"uncertain", "Uncertain", "", ParameterKind::boolean, 0, 1, 1, false, {}, {}, {},
                        "True when strict detection failed and this is the best uncertain pitch candidate"},
};
constexpr std::array match_root_modes{
    ParameterChoice{0, "Strict"},
    ParameterChoice{1, "Uncertain"},
};
constexpr std::array match_root_args{
    ParameterDescriptor{"allow-uncertain", "Certainty", "", ParameterKind::choice, 0, 1, 1, std::int32_t{0}, match_root_modes,
                        {}, {}, "When set to Uncertain (1), also applies an uncertain pitch estimate"},
};
constexpr std::string_view needs_pitch = "A sample is assigned and its played region holds a detectable pitch";
// The part of the bound sample that the operations below read.
SampleView played_region(const DeviceOperationContext& context) {
    if (context.audio.size() != 1) throw Error(ErrorCode::missing, "Assign an available sample");
    const auto& source = context.audio.front();
    const auto frames = static_cast<std::uint64_t>(source.samples.size() / source.channels);
    if (!frames) throw Error(ErrorCode::invalid, "Empty sample");
    const auto begin = std::min(frame_at(frames, real(context.state, "start"), false), frames - 1);
    const auto end = std::clamp(frame_at(frames, real(context.state, "end"), true), begin + 1, frames);
    if (end - begin > std::uint64_t{source.rate} * 120)
        throw Error(ErrorCode::limit, "Select at most 120 seconds of the sample");
    return {source.samples, source.rate, source.channels, {begin, end}};
}

// The boundaries of slices that start at these cuts. With more cuts than slices, the weakest stay inside a slice.
Cuts slice_at(FrameRange region, std::vector<SampleCut> found) {
    if (found.size() >= most_slices) {
        std::ranges::stable_sort(found, std::ranges::greater{}, &SampleCut::strength);
        found.resize(most_slices - 1);
        std::ranges::sort(found, {}, &SampleCut::frame);
    }
    const auto [begin, end] = region;
    Cuts cuts{0};
    for (const auto& cut : found)
        cuts.push_back(static_cast<std::uint32_t>(((cut.frame - begin) * scale + (end - begin) / 2) / (end - begin)));
    cuts.push_back(scale);
    return cuts;
}

DeviceState slice_phrases(const DeviceOperationContext& context) {
    const auto source = played_region(context);
    auto found = detect_sample_phrases(source, std::get<std::int32_t>(context.arguments[0].value) / 1000.0).cuts;
    if (found.empty()) throw Error(ErrorCode::invalid, "No pause of this length separates two phrases");
    return marked(context.state, slice_at(source.range, std::move(found)));
}

struct KeyMatch {
    SampleKeys keys;
    SampleTransposition move;
};
// Preview, commit and query of one operation read the same region, so the last few results are kept. They depend on
// nothing but the audio and the range, and do not keep the audio alive.
SampleKeys region_keys(const DeviceOperationContext& context) {
    struct Known {
        std::weak_ptr<const void> owner;
        const float* samples;
        FrameRange range;
        SampleKeys keys;
    };
    static std::mutex guard;
    static std::array<Known, 4> known;
    static std::size_t next;
    const auto region = played_region(context);
    const auto& owner = context.audio.front().owner;
    if (owner) {
        std::scoped_lock lock(guard);
        for (const auto& entry : known)
            if (entry.owner.lock() == owner && entry.samples == region.interleaved.data() && entry.range == region.range) return entry.keys;
    }
    auto keys = detect_sample_keys(region);
    if (owner) {
        std::scoped_lock lock(guard);
        known[next++ % known.size()] = {owner, region.interleaved.data(), region.range, keys};
    }
    return keys;
}
KeyMatch match_target(const DeviceOperationContext& context) {
    const auto keys = region_keys(context);
    const auto move = suggest_transposition(keys, std::get<std::int32_t>(context.arguments[0].value),
                                            static_cast<SampleScale>(std::get<std::int32_t>(context.arguments[1].value)));
    if (!move) throw Error(ErrorCode::invalid, "The played region has no clear key");
    return {keys, *move};
}
std::vector<DeviceParameter> suggest_transpose(const DeviceOperationContext& context) {
    const auto [keys, move] = match_target(context);
    const auto& key = keys.candidates.front();
    return {{"key", key.tonic}, {"scale", static_cast<std::int32_t>(key.scale)}, {"ambiguous", keys.ambiguous},
            {"semitones", move.semitones}, {"cents", static_cast<std::int32_t>(std::lround(move.cents))},
            {"score", move.score}, {"original", move.original}};
}
DeviceState match_key(const DeviceOperationContext& context) {
    const auto move = match_target(context).move;
    auto state = context.state;
    for (auto& parameter : state.parameters) {
        if (parameter.id == "tune") parameter.value = move.semitones;
        if (parameter.id == "fine") parameter.value = static_cast<std::int32_t>(std::lround(move.cents));
    }
    return state;
}

// The hits inside the played region that the sensitivity keeps, in order. The most sensitive setting keeps them all, and
// a lower one keeps the strongest of the same hits. The first slice already starts at the region.
std::vector<SampleCut> region_attacks(const DeviceOperationContext& context) {
    const auto source = played_region(context);
    const auto least = 100 - std::get<double>(context.arguments[0].value), quietest = std::get<double>(context.arguments[1].value);
    auto found = detect_sample_attacks(source);
    std::erase_if(found, [&](const SampleCut& cut) {
        if (cut.strength < least || cut.frame < source.range.start + source.rate / 40) return true;
        const auto last = std::min(source.range.end, cut.frame + source.rate / 20);
        const auto sound = source.interleaved.subspan(cut.frame * source.channels, (last - cut.frame) * source.channels);
        return std::ranges::none_of(sound, [&](float sample) { return std::abs(static_cast<double>(sample)) >= quietest; });
    });
    return found;
}
DeviceState detect_slices(const DeviceOperationContext& context) {
    auto found = region_attacks(context);
    if (found.empty()) throw Error(ErrorCode::invalid, "No distinct attacks were found inside the played region. Try a higher sensitivity");
    return marked(context.state, slice_at(played_region(context).range, std::move(found)));
}
std::vector<DeviceParameter> count_attacks(const DeviceOperationContext& context) {
    const auto found = region_attacks(context).size();
    return {{"attacks", static_cast<std::int32_t>(found)},
            {"slices", static_cast<std::int32_t>(std::min<std::size_t>(found + 1, most_slices))},
            {"limited", found + 1 > most_slices}};
}

// ADR-098: plays part of an audio item as the arrangement does, as far as the parameters reach.
AudioInstrument from_audio(DeviceState state, const AudioSelection& selection) {
    AudioInstrument result{std::move(state)};
    const auto& source = selection.audio;
    const auto total = static_cast<double>(source.samples.size() / source.channels);
    const auto set = [&](std::string_view id, ParameterValue value) {
        std::ranges::find(result.state.parameters, id, &DeviceParameter::id)->value = value;
    };
    const auto leave = [&](const char* what, std::string why) { result.left_out.push_back({what, std::move(why)}); };
    set("start", static_cast<double>(selection.offset) * 100 / total);
    set("end", static_cast<double>(selection.offset + selection.frames) * 100 / total);
    set("reverse", selection.reversed);
    set("tune", selection.cents / 100);
    set("fine", selection.cents % 100);
    const auto level = selection.silent ? -60.0 : std::clamp(selection.decibels, -60.0, 12.0);
    set("level", level);
    if (selection.silent || level != selection.decibels) leave("gain", "Output Level reaches from -60 to +12 dB");

    // A key plays faster when it plays higher. Any other length needs time stretching.
    const auto tape = std::exp2(-selection.cents / 1200.0);
    if (std::abs(selection.length / tape - 1) > 1e-5)
        leave("stretch", "The Sampler changes length only together with pitch, so the sound lasts " +
                             std::to_string(std::lround(100 * tape / selection.length)) + "% of its length in the item");
    const auto fade = [&](std::string_view id, std::uint64_t played) {
        const auto ms = static_cast<double>(played) / selection.length * 1000 / source.rate;
        set(id, static_cast<std::int32_t>(std::lround(std::min(ms, 1000.0))));
        return ms > 1000;
    };
    const bool longer = fade("fade-in", selection.fade_in) | fade("fade-out", selection.fade_out);
    if (selection.fade_in || selection.fade_out)
        leave("fade shape", longer ? "Sampler fades are straight lines of at most one second" : "Sampler fades are straight lines, the item's are curves");

    if (const auto pitch = dsp::detect_pitch(source, selection.offset, selection.offset + selection.frames)) {
        const auto note = std::lround(69 + 12 * std::log2(pitch->frequency / 440.0) + selection.cents / 100.0);
        if (note >= 0 && note <= 127) result.root = static_cast<int>(note);
    }
    if (selection.slices) {
        // Each key plays one slice from Root Note on, so the pitch of the sound does not choose the root.
        result.root.reset();
        const std::array bound{source};
        const std::array<DeviceParameter, 2> arguments{DeviceParameter{"sensitivity", 50.0}, DeviceParameter{"threshold", 0.001}};
        result.state = detect_slices({result.state, bound, arguments});
    } else if (result.root) {
        set("root", static_cast<std::int32_t>(*result.root));
    } else {
        leave("root note", "The selection has no stable pitch, so Root Note stays at its default");
    }
    return result;
}

constexpr ParameterDescriptor marker{"index", "Boundary", "", ParameterKind::integer, 1, 63, 1, std::int32_t{1}};
constexpr ParameterDescriptor position{"position", "Region Position", "%", ParameterKind::continuous, 0, 100, .0000001, 50.};
constexpr std::array marker_args{marker};
constexpr std::array edit_args{marker, position};
constexpr std::array marker_results{position, ParameterDescriptor{"custom", "Custom Markers", "", ParameterKind::boolean, 0, 1, 1, false}};
constexpr std::array detection_args{
    ParameterDescriptor{"sensitivity", "Sensitivity", "%", ParameterKind::continuous, 0, 100, .1, 50., {}, {}, {},
                        "How little a hit may stand out from the sound around it. More never finds fewer hits"},
    ParameterDescriptor{"threshold", "Minimum Peak", "", ParameterKind::continuous, .001, 1, .001, .001, {}, {}, {},
                        "Leaves out hits whose linear peak is lower"}};
constexpr std::array attack_results{ParameterDescriptor{"attacks", "Hits Found", "", ParameterKind::integer, 0, 10000, 1, std::int32_t{0}},
                                    ParameterDescriptor{"slices", "Slices", "", ParameterKind::integer, 1, 64, 1, std::int32_t{1}},
                                    ParameterDescriptor{"limited", "Weakest Hits Left Out", "", ParameterKind::boolean, 0, 1, 1, false}};
constexpr std::array place_args{position};
constexpr std::array phrase_args{ParameterDescriptor{"pause", "Shortest Pause", "ms", ParameterKind::integer, 30, 2000, 1, std::int32_t{150}}};
constexpr std::array tonics{ParameterChoice{0, "C"}, ParameterChoice{1, "C#"}, ParameterChoice{2, "D"}, ParameterChoice{3, "D#"},
                            ParameterChoice{4, "E"}, ParameterChoice{5, "F"}, ParameterChoice{6, "F#"}, ParameterChoice{7, "G"},
                            ParameterChoice{8, "G#"}, ParameterChoice{9, "A"}, ParameterChoice{10, "A#"}, ParameterChoice{11, "B"}};
constexpr std::array scales{ParameterChoice{0, "Major"}, ParameterChoice{1, "Minor"}};
constexpr ParameterDescriptor key_of(std::string_view label) {
    return {"key", label, "", ParameterKind::choice, 0, 11, 1, std::int32_t{0}, tonics};
}
constexpr ParameterDescriptor scale_of(std::string_view label) {
    return {"scale", label, "", ParameterKind::choice, 0, 1, 1, std::int32_t{0}, scales};
}
constexpr std::array key_args{key_of("Target Key"), scale_of("Target Scale")};
constexpr std::array key_results{
    key_of("Likely Key"), scale_of("Likely Scale"),
    ParameterDescriptor{"ambiguous", "Other Keys Fit", "", ParameterKind::boolean, 0, 1, 1, false},
    ParameterDescriptor{"semitones", "Transpose", "st", ParameterKind::integer, -6, 6, 1, std::int32_t{0}},
    ParameterDescriptor{"cents", "Fine Tune", "ct", ParameterKind::integer, -50, 50, 1, std::int32_t{0}},
    ParameterDescriptor{"score", "Fit After", "", ParameterKind::continuous, 0, 100, .01, 0.},
    ParameterDescriptor{"original", "Fit Before", "", ParameterKind::continuous, 0, 100, .01, 0.},
};
constexpr std::string_view needs_key = "A sample is assigned and its played region of at most 120 seconds has pitched sound";
constexpr std::array operations{
    DeviceOperation{"slice-marker", "Slice Marker", "Reads a boundary as percent of the selected region in source order",
                    DeviceOperationKind::query, marker_args, marker_results, "Index from 1 through Slices minus one", false, nullptr, read_marker},
    DeviceOperation{"set-marker", "Set Marker", "Moves a boundary between neighboring slices",
                    DeviceOperationKind::mutation, edit_args, {}, "Index from 1 through Slices minus one", false, edit_marker},
    DeviceOperation{"clear-markers", "Clear Markers", "Restores equal divisions with the same slice count",
                    DeviceOperationKind::mutation, {}, {}, {}, false, clear_markers},
    DeviceOperation{"add-marker", "Add Marker", "Splits the slice at a percent of the selected region in source order",
                    DeviceOperationKind::mutation, place_args, {}, "At most 64 slices", false, add_marker},
    DeviceOperation{"remove-marker", "Remove Marker", "Joins the two slices beside a boundary",
                    DeviceOperationKind::mutation, marker_args, {}, "Index from 1 through Slices minus one", false, remove_marker},
    DeviceOperation{"join-slices", "Join Slices", "Removes every boundary, so the region plays as one slice",
                    DeviceOperationKind::mutation, {}, {}, {}, false, join_slices},
    DeviceOperation{"slice-phrases", "Slice Phrases",
                    "Starts a slice at each phrase, after a pause at least this long. Slices play on consecutive keys from Root Note",
                    DeviceOperationKind::mutation, phrase_args, {}, "Assigned region of at most 120 seconds with a pause", true, slice_phrases},
    DeviceOperation{"detect-slices", "Detect Slices", "Starts a slice just before each drum hit or other attack. The strongest 63 win: Count Attacks tells whether some are left out",
                    DeviceOperationKind::mutation, detection_args, {}, "Assigned region of at most 120 seconds", true, detect_slices},
    DeviceOperation{"count-attacks", "Count Attacks", "Counts the hits that Detect Slices finds with the same arguments",
                    DeviceOperationKind::query, detection_args, attack_results, "Assigned region of at most 120 seconds", true, nullptr, count_attacks},
    DeviceOperation{"detect-root", "Detect Root", "Estimates the pitch of the played region as a note and cent offset",
                    DeviceOperationKind::query, {}, detected, needs_pitch, true, nullptr, detect_root_query},
    DeviceOperation{"match-root", "Match Root",
                    "Sets Root Note and Fine Tune so that the played region sounds at the key it was recorded at",
                    DeviceOperationKind::mutation, match_root_args, {}, needs_pitch, true, match_root, nullptr, true},
    DeviceOperation{"suggest-transpose", "Suggest Transpose",
                    "Finds the smallest pitch change that makes the played region fit a key. The likely key is an estimate",
                    DeviceOperationKind::query, key_args, key_results, needs_key, true, nullptr, suggest_transpose},
    DeviceOperation{"match-key", "Match Key", "Sets Transpose and Fine Tune to the change that Suggest Transpose finds",
                    DeviceOperationKind::mutation, key_args, {}, needs_key, true, match_key, nullptr, true},
};

} // namespace

const InstrumentProvider& sampler() {
    static const InstrumentProvider provider{"kj.sampler", "Sampler", schema, parameters, nullptr, validate_bounds,
                                             migrate, audio, prepare, device_max_tail_seconds, {}, {}, {}, {}, {}, {},
                                             {}, operations, false, 2, nullptr, false, true,
                                             SourceDivisions{"sample", "Slices", most_slices - 1, read_divisions, write_divisions},
                                             nullptr, false, false, {}, {}, {}, nullptr, {}, {}, {}, false,
                                             AudioInstrumentSupport{"sample", true, from_audio}, false,
                                             sampler_pitch_mapping};
    return provider;
}

} // namespace kj::native
