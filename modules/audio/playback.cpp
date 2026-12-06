#include <kj/playback.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <queue>

namespace kj {
namespace {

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

double oscillator(Waveform waveform, double cycles, double step) noexcept {
    const auto phase = cycles - std::floor(cycles);
    switch (waveform) {
    case Waveform::sine: return std::sin(2 * std::numbers::pi * phase);
    case Waveform::triangle:
        return 4.0 * std::abs(phase - 0.5) - 1.0
            - triangle_corner(std::min(phase, 1.0 - phase), step)
            + triangle_corner(std::abs(phase - 0.5), step);
    case Waveform::saw: return 2.0 * phase - 1.0 - poly_blep(phase, step);
    case Waveform::square:
        return (phase < 0.5 ? 1.0 : -1.0) + poly_blep(phase, step)
            - poly_blep(phase < 0.5 ? phase + 0.5 : phase - 0.5, step);
    }
    return 0.0;
}

double held_level(const PlaybackVoice& voice, std::uint64_t age) noexcept {
    if (age < voice.attack) return static_cast<double>(age) / voice.attack;
    const auto decay_age = age - voice.attack;
    if (decay_age < voice.decay)
        return std::lerp(1.0, voice.sustain, static_cast<double>(decay_age) / voice.decay);
    return voice.sustain;
}

} // namespace

PlaybackVoice prepare_voice(const Instrument& instrument, unsigned rate, const NoteData& note,
                            std::uint64_t begin, std::uint64_t end, bool production) noexcept {
    const auto hz = 440.0 * std::exp2((static_cast<double>(note.pitch) - 69) / 12);
    const auto velocity = static_cast<double>(note.velocity) / 127;
    PlaybackVoice voice{begin, end, end, hz / rate, 2 * std::numbers::pi * hz / rate,
                        (production ? 0.18 : 0.13) * note.velocity / 127};
    if (instrument.type == InstrumentType::poly_synth) {
        const auto& synth = instrument.synth;
        const auto frames = [rate](int ms) { return static_cast<unsigned>(ms) * rate / 1000; };
        voice.tail_end += frames(synth.release);
        voice.level = synth.level * velocity / 1000;
        voice.waveform = synth.waveform;
        voice.attack = frames(synth.attack);
        voice.decay = frames(synth.decay);
        voice.sustain = synth.sustain / 1000.0;
        voice.reference = false;
    }
    return voice;
}

float voice_sample(const PlaybackVoice& voice, unsigned rate, std::uint64_t frame) noexcept {
    const auto age = frame - voice.begin;
    const auto cycles = voice.cycles_per_frame * static_cast<double>(age);
    if (voice.reference) {
        const auto fade = std::max(1u, rate / 200);
        const auto ramp = std::min<std::uint64_t>({age, voice.end - frame - 1, fade});
        return static_cast<float>(std::sin(voice.radians_per_frame * static_cast<double>(age)) * voice.level
                                  * (static_cast<double>(ramp) / fade));
    }
    const auto envelope = frame < voice.end ? held_level(voice, age) :
        held_level(voice, voice.end - voice.begin) *
        (static_cast<double>(voice.tail_end - frame) / static_cast<double>(voice.tail_end - voice.end));
    return static_cast<float>(oscillator(voice.waveform, cycles, voice.cycles_per_frame)
                              * voice.level * envelope);
}

Tick playback_extent(const Project& project) noexcept {
    Tick extent{};
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips)
            extent.value = std::max(extent.value, clip.start.value + clip.length.value);
    return extent;
}

PlaybackPlan prepare_playback(const Project& project, unsigned rate, bool production) {
    validate(project);
    PlaybackPlan plan{rate, TempoIndex{project.tempos, rate}, playback_extent(project), 0, {}, {}};
    const auto frame = [&](Tick tick) { return plan.timing.frame(tick).value; };
    plan.frames = frame(plan.length);
    std::size_t occurrences = 0;
    for (const auto& track : project.tracks) {
        for (const auto& clip : track.clips) {
            const auto& notes = source_of(project, clip).notes;
            occurrences += notes.size();
            if (occurrences > 262'144)
                throw Error(ErrorCode::limit, "Playback expands more than 262144 MIDI note occurrences");
            for (const auto& note : notes) {
                const auto& data = note.data;
                const auto begin = frame({clip.start.value + data.start.value});
                const auto end = frame({clip.start.value + data.start.value + data.duration.value});
                const auto voice = prepare_voice(track.instrument, rate, data, begin, end, production);
                if (begin == end || voice.cycles_per_frame >= 0.5) continue;
                if (plan.voices.size() == 8192) throw Error(ErrorCode::limit, "Playback supports up to 8192 sounding notes");
                plan.frames = std::max(plan.frames, voice.tail_end);
                plan.voices.push_back(voice);
            }
        }
    }
    std::stable_sort(plan.voices.begin(), plan.voices.end(), [](const auto& a, const auto& b) {
        return a.begin < b.begin;
    });
    std::priority_queue<std::uint64_t, std::vector<std::uint64_t>, std::greater<>> active;
    for (const auto& voice : plan.voices) {
        while (!active.empty() && active.top() <= voice.begin) active.pop();
        if (active.size() == 64) throw Error(ErrorCode::limit, "Playback supports up to 64 simultaneous voices");
        active.push(voice.tail_end);
    }
    plan.subtree_end.resize(2 * std::bit_ceil(plan.voices.size()), 0);
    const auto leaf = plan.subtree_end.size() / 2;
    for (std::size_t index = 0; index < plan.voices.size(); ++index)
        plan.subtree_end[leaf + index] = plan.voices[index].tail_end;
    for (auto node = leaf - 1; node > 0; --node)
        plan.subtree_end[node] = std::max(plan.subtree_end[node * 2], plan.subtree_end[node * 2 + 1]);
    return plan;
}

void mix_playback(const PlaybackPlan& plan, std::uint64_t first, std::span<float> output) noexcept {
    std::ranges::fill(output, 0.0f);
    if (first >= plan.frames || plan.voices.empty() || output.empty()) return;
    const auto last = first + std::min<std::uint64_t>(output.size(), plan.frames - first);
    const auto mix = [&](auto&& visit, std::size_t node, std::size_t start, std::size_t count) -> void {
        if (plan.subtree_end[node] <= first || start >= plan.voices.size() || plan.voices[start].begin >= last) return;
        if (count > 1) {
            const auto half = count / 2;
            visit(visit, node * 2, start, half);
            visit(visit, node * 2 + 1, start + half, half);
            return;
        }
        const auto& voice = plan.voices[start];
        for (auto frame = std::max(first, voice.begin); frame < std::min(last, voice.tail_end); ++frame)
            output[static_cast<std::size_t>(frame - first)] += voice_sample(voice, plan.rate, frame);
    };
    mix(mix, 1, 0, plan.subtree_end.size() / 2);
}

void process_playback(const PlaybackPlan& plan, std::uint64_t first, std::span<float> output) noexcept {
    mix_playback(plan, first, output);
    for (auto& sample : output) sample = std::clamp(sample, -1.0f, 1.0f);
}

Tick playback_tick(const PlaybackPlan& plan, std::uint64_t frame) noexcept {
    if (frame >= plan.frames) return plan.length;
    return std::min(plan.length, plan.timing.tick({frame}));
}

} // namespace kj
