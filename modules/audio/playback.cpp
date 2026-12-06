#include <kj/playback.hpp>
#include <kj/render.hpp>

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
                            std::uint64_t begin, std::uint64_t end) noexcept {
    const auto hz = 440.0 * std::exp2((static_cast<double>(note.pitch) - 69) / 12);
    const auto velocity = static_cast<double>(note.velocity) / 127;
    PlaybackVoice voice{begin, end, end, hz / rate, 2 * std::numbers::pi * hz / rate,
                        0.13 * note.velocity / 127, 0.18 * note.velocity / 127};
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

float voice_sample(const PlaybackVoice& voice, unsigned rate, std::uint64_t frame, bool production) noexcept {
    const auto age = frame - voice.begin;
    const auto cycles = voice.cycles_per_frame * static_cast<double>(age);
    if (voice.reference) {
        const auto fade = std::max(1u, rate / 200);
        const auto ramp = std::min<std::uint64_t>({age, voice.end - frame - 1, fade});
        const auto level = production ? voice.production_level : voice.level;
        return static_cast<float>(std::sin(voice.radians_per_frame * static_cast<double>(age)) * level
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

PlaybackPlan prepare_playback(const Project& project, unsigned rate, std::stop_token stop) {
    validate(project);
    PlaybackPlan plan{rate, TempoIndex{project.tempos, rate}, playback_extent(project), 0, {}, {}, {}};
    const auto frame = [&](Tick tick) { return plan.timing.frame(tick).value; };
    plan.frames = frame(plan.length);
    std::size_t occurrences = 0;
    for (const auto& track : project.tracks) {
        check_audio_stop(stop);
        const auto initial = plan.voices.size();
        for (const auto& clip : track.clips) {
            check_audio_stop(stop);
            const auto& notes = source_of(project, clip).notes;
            occurrences += notes.size();
            if (occurrences > 262'144)
                throw Error(ErrorCode::limit, "Playback expands more than 262144 MIDI note occurrences");
            for (const auto& note : notes) {
                check_audio_stop(stop);
                const auto& data = note.data;
                const auto begin = frame({clip.start.value + data.start.value});
                const auto end = frame({clip.start.value + data.start.value + data.duration.value});
                auto voice = prepare_voice(track.instrument, rate, data, begin, end);
                if (begin == end || voice.cycles_per_frame >= 0.5) continue;
                if (plan.voices.size() == playback_max_voices)
                    throw Error(ErrorCode::limit, "Playback supports up to 8192 sounding notes");
                voice.channel = static_cast<std::uint16_t>(plan.tracks.size());
                plan.frames = std::max(plan.frames, voice.tail_end);
                plan.voices.push_back(voice);
            }
        }
        if (plan.voices.size() != initial) plan.tracks.push_back(track.id);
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

namespace {

void visit_voices(const PlaybackPlan& plan, std::uint64_t first, std::uint64_t last, bool reverse, auto&& use) noexcept {
    if (first >= last || plan.voices.empty()) return;
    const auto mix = [&](auto&& visit, std::size_t node, std::size_t start, std::size_t count) -> void {
        if (plan.subtree_end[node] <= first || start >= plan.voices.size() || plan.voices[start].begin >= last) return;
        if (count > 1) {
            const auto half = count / 2;
            if (reverse) {
                visit(visit, node * 2 + 1, start + half, half);
                visit(visit, node * 2, start, half);
            } else {
                visit(visit, node * 2, start, half);
                visit(visit, node * 2 + 1, start + half, half);
            }
            return;
        }
        use(start);
    };
    mix(mix, 1, 0, plan.subtree_end.size() / 2);
}

} // namespace

void process_playback(const PlaybackPlan& plan, std::uint64_t first, std::span<float> output) noexcept {
    std::ranges::fill(output, 0.0f);
    if (first >= plan.frames) return;
    const auto last = first + std::min<std::uint64_t>(output.size(), plan.frames - first);
    visit_voices(plan, first, last, false, [&](std::size_t index) {
        const auto& voice = plan.voices[index];
        for (auto frame = std::max(first, voice.begin); frame < std::min(last, voice.tail_end); ++frame)
            output[static_cast<std::size_t>(frame - first)] += voice_sample(voice, plan.rate, frame);
    });
    for (auto& sample : output) sample = std::clamp(sample, -1.0f, 1.0f);
}

float linear_gain(int gain) noexcept {
    return gain == silent_gain ? 0.0f : std::pow(10.0f, static_cast<float>(gain) / 2000.0f);
}

bool uses_production_mix(const Project& project) noexcept {
    return project.master_gain != 0 || std::ranges::any_of(project.tracks, [](const Track& track) {
        return track.mix != TrackMix{} || track.instrument.type != InstrumentType::reference_sine;
    });
}

MixPlan prepare_mix(const Project& project, const PlaybackPlan& plan, bool force_production) {
    MixPlan mix{{}, linear_gain(project.master_gain)};
    const auto production = force_production || uses_production_mix(project);
    mix.tracks.reserve(plan.tracks.size());
    const bool solo = std::ranges::any_of(project.tracks, [](const Track& track) { return track.mix.solo; });
    for (const auto& track : project.tracks) {
        if (mix.tracks.size() == plan.tracks.size()) break;
        if (track.id != plan.tracks[mix.tracks.size()]) continue;
        if (!production) {
            // Express the historical live level in the same coefficient domain as production
            // so the first mix edit can interpolate from the actual previous output.
            constexpr auto legacy_scale = 13.0f / 18.0f;
            mix.tracks.push_back({legacy_scale, legacy_scale});
            continue;
        }
        const auto gain = track.mix.mute || (solo && !track.mix.solo) ? 0.0f : linear_gain(track.mix.gain);
        const auto angle = std::numbers::pi * (track.mix.pan + pan_limit) / (4 * pan_limit);
        mix.tracks.push_back({track.mix.pan == pan_limit ? 0.0f : gain * static_cast<float>(std::cos(angle)),
                              track.mix.pan == -pan_limit ? 0.0f : gain * static_cast<float>(std::sin(angle))});
    }
    return mix;
}

void mix_stereo(const PlaybackPlan& plan, const MixPlan& mix, std::uint64_t first, std::span<float> left,
                std::span<float> right, MixScratch& work, std::span<StereoLevel> peaks, const MixRamp& ramp) noexcept {
    std::ranges::fill(left, 0.0f);
    std::ranges::fill(right, 0.0f);
    if (first >= plan.frames) return;
    const auto last = first + std::min<std::uint64_t>(left.size(), plan.frames - first);
    constexpr auto none = std::numeric_limits<std::uint16_t>::max();
    std::fill_n(work.first.begin(), plan.tracks.size(), none);
    std::size_t channels = 0;
    visit_voices(plan, first, last, true, [&](std::size_t index) {
        const auto channel = plan.voices[index].channel;
        if (work.first[channel] == none) work.active[channels++] = channel;
        work.next[index] = work.first[channel];
        work.first[channel] = static_cast<std::uint16_t>(index);
    });
    std::sort(work.active.begin(), work.active.begin() + channels);
    const auto smoothing = ramp.elapsed < ramp.duration;
    const auto position = [&ramp](std::size_t sample) {
        return static_cast<float>(std::min<std::size_t>(ramp.elapsed + sample, ramp.duration)) /
               static_cast<float>(ramp.duration);
    };
    for (std::size_t i = 0; i < channels; ++i) {
        const auto channel = work.active[i];
        const auto gain = mix.tracks[channel];
        const auto initial = smoothing ? ramp.from[channel] : gain;
        if (gain.left == 0 && gain.right == 0 && initial.left == 0 && initial.right == 0) continue;
        auto mono = std::span(work.mono).first(left.size());
        std::ranges::fill(mono, 0.0f);
        for (auto index = work.first[channel]; index != none; index = work.next[index]) {
            const auto& voice = plan.voices[index];
            for (auto frame = std::max(first, voice.begin); frame < std::min(last, voice.tail_end); ++frame)
                mono[static_cast<std::size_t>(frame - first)] += voice_sample(voice, plan.rate, frame, true);
        }
        StereoLevel peak;
        for (std::size_t j = 0; j < mono.size(); ++j) {
            const auto fraction = smoothing ? position(j) : 1.0f;
            const auto l = mono[j] * std::lerp(initial.left, gain.left, fraction);
            const auto r = mono[j] * std::lerp(initial.right, gain.right, fraction);
            left[j] += l;
            right[j] += r;
            peak.left = std::max(peak.left, std::abs(l));
            peak.right = std::max(peak.right, std::abs(r));
        }
        if (!peaks.empty()) {
            peaks[channel].left = std::max(peaks[channel].left, peak.left);
            peaks[channel].right = std::max(peaks[channel].right, peak.right);
        }
    }
    for (std::size_t i = 0; i < left.size(); ++i) {
        const auto gain = smoothing ? std::lerp(ramp.master_from, mix.master, position(i)) : mix.master;
        left[i] *= gain;
        right[i] *= gain;
    }
}

Tick playback_tick(const PlaybackPlan& plan, std::uint64_t frame) noexcept {
    if (frame >= plan.frames) return plan.length;
    return std::min(plan.length, plan.timing.tick({frame}));
}

} // namespace kj
