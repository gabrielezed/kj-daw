#include <kj/render.hpp>

#include <kj/atomic_file.hpp>
#include <kj/playback.hpp>

#include <algorithm>
#include <array>
#include <cmath>

namespace kj {
namespace {

struct Voice {
    std::uint64_t begin;
    std::uint64_t end;
    unsigned pitch;
    unsigned velocity;
};

void little(std::ostream& out, std::uint32_t value, unsigned bytes) {
    std::array<unsigned char, 4> encoded{};
    for (unsigned index = 0; index < bytes; ++index) {
        encoded[index] = static_cast<unsigned char>(value >> (index * 8));
    }
    out.write(reinterpret_cast<const char*>(encoded.data()), bytes);
}

} // namespace

std::uint64_t render_frame_budget(const RenderConfig& config, const TempoIndex& timing) {
    const auto limit = static_cast<std::uint64_t>(config.sample_rate) * render_max_seconds;
    if (!config.range) return limit;
    if (config.range->start.value < 0 || config.range->end.value > max_tick ||
        config.range->start >= config.range->end)
        throw Error(ErrorCode::invalid, "Invalid tick range");
    const auto start = timing.frame(config.range->start).value, end = timing.frame(config.range->end).value;
    if (start == end)
        throw Error(ErrorCode::invalid, "Render range must contain at least one frame");
    if (end - start > limit) throw Error(ErrorCode::limit, "Reference render exceeds 120 seconds");
    return end - start;
}

ReferenceSignal render_signal(const Project& project, const RenderConfig& config, const DeviceCatalog& devices,
                              std::stop_token stop) {
    if (config.production_stereo) return render_production_signal(project, config, devices, stop);
    const auto prepare = devices.historical().mono_note;
    if (!prepare) throw Error(ErrorCode::missing, "The historical mono instrument is unavailable");
    const auto sample_rate = config.sample_rate;
    const TempoIndex timing{project.tempos, sample_rate};
    const auto budget = render_frame_budget(config, timing);
    const auto frame = [&](Tick tick) { return timing.frame(tick).value; };
    Tick extent{};
    for (const auto& track : project.tracks) {
        for (const auto& clip : track.clips) {
            check_audio_stop(stop);
            extent.value = std::max(extent.value, clip.start.value + clip.length.value);
        }
    }
    const auto ticks = config.range.value_or(TickRange{{}, extent});
    if (ticks.end > extent) throw Error(ErrorCode::invalid, "Render range exceeds the project extent");
    const auto start = frame(ticks.start), end_frame = frame(ticks.end);
    if (end_frame - start > budget) throw Error(ErrorCode::limit, "Reference render exceeds 120 seconds");
    std::uint64_t work = 0;
    std::size_t occurrences = 0;
    std::vector<Voice> voices;
    for (const auto& track : project.tracks) {
        check_audio_stop(stop);
        for (const auto& clip : track.clips) {
            check_audio_stop(stop);
            if (clip.start >= ticks.end || clip.start.value + clip.length.value <= ticks.start.value) continue;
            const auto& notes = source_of(project, clip).notes;
            occurrences += notes.size();
            if (occurrences > 1'000'000)
                throw Error(ErrorCode::limit, "Reference render expands more than 1000000 MIDI note occurrences");
            for (const auto& note : notes) {
                check_audio_stop(stop);
                const auto& data = note.data;
                const Tick position{clip.start.value + data.start.value};
                const auto begin = frame(position);
                const auto end = frame({position.value + data.duration.value});
                const auto first = std::max(begin, start), last = std::min(end, end_frame);
                if (first >= last) continue;
                work += last - first;
                if (work > render_max_note_frames)
                    throw Error(ErrorCode::limit, "Reference render work exceeds budget");
                voices.push_back({begin, end, data.pitch, data.velocity});
            }
        }
    }

    std::vector<float> mix(static_cast<std::size_t>(end_frame - start), 0.0f);
    for (const auto& voice : voices) {
        check_audio_stop(stop);
        const auto note = prepare({sample_rate, voice.pitch, voice.velocity, voice.end - voice.begin});
        const auto first = std::max(start, voice.begin) - voice.begin;
        const auto last = std::min(end_frame, voice.end) - voice.begin;
        for (auto offset = first; offset < std::min(last, note.frames);) {
            check_audio_stop(stop);
            const auto count = std::min<std::uint64_t>(4096, std::min(last, note.frames) - offset);
            note.add(offset, std::span(mix).subspan(static_cast<std::size_t>(voice.begin + offset - start),
                                                   static_cast<std::size_t>(count)));
            offset += count;
        }
    }
    ReferenceSignal result{{sample_rate, {}}, ticks, start, work, 0};
    result.audio.mono.reserve(mix.size());
    for (std::size_t index = 0; index < mix.size(); ++index) {
        if (index % 4096 == 0) check_audio_stop(stop);
        const auto sample = mix[index];
        result.over_range_samples += sample < -1.0f || sample > 1.0f;
        result.audio.mono.push_back(static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767)));
    }
    return result;
}

OfflineAudio render_reference(const Project& project, const DeviceCatalog& devices, unsigned sample_rate) {
    validate(project);
    return render_signal(project, {sample_rate, {}}, devices).audio;
}

ReferenceSignal render_production_signal(const Project& project, const RenderConfig& config,
                                         const DeviceCatalog& devices, std::stop_token stop) {
    check_audio_stop(stop);
    const auto plan = prepare_playback(project, config.sample_rate, devices, stop);
    if (!plan.unavailable.empty())
        throw Error(ErrorCode::missing, "Production render requires unavailable instruments or audio assets on " +
                    std::to_string(plan.unavailable.size()) + " arranged track(s)");
    const auto mix = prepare_mix(project, plan, true);
    const auto budget = render_frame_budget(config, plan.timing);
    const auto ticks = config.range.value_or(TickRange{{}, plan.length});
    if (ticks.end > plan.length) throw Error(ErrorCode::invalid, "Render range exceeds the project extent");
    const auto start = plan.timing.frame(ticks.start).value;
    const auto end = config.range ? plan.timing.frame(ticks.end).value : plan.frames;
    if (end - start > budget) throw Error(ErrorCode::limit, "Production render exceeds 120 seconds");
    std::uint64_t work{};
    for (const auto& voice : plan.voices) {
        const auto first = std::max(start, voice.begin);
        const auto last = std::min(end, voice.tail_end);
        if (last > first) work += last - first;
    }
    if (work > render_max_note_frames) throw Error(ErrorCode::limit, "Production render work exceeds budget");
    ReferenceSignal signal{{config.sample_rate, {}, {}, true}, ticks, start, work, 0};
    signal.audio.stereo.reserve(static_cast<std::size_t>((end - start) * 2));
    MixScratch scratch;
    std::array<float, playback_block> left{}, right{};
    for (auto block = start; block < end;) {
        check_audio_stop(stop);
        const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(left.size(), end - block));
        mix_stereo(plan, mix, block, std::span(left).first(frames), std::span(right).first(frames), scratch);
        const auto append = [&](float sample, std::uint64_t& over) {
            over += sample < -1.0f || sample > 1.0f;
            signal.audio.stereo.push_back(
                static_cast<std::int16_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 32767)));
        };
        for (std::size_t i = 0; i < frames; ++i) {
            append(left[i], signal.left_over_range);
            append(right[i], signal.right_over_range);
        }
        block += frames;
    }
    signal.over_range_samples = signal.left_over_range + signal.right_over_range;
    return signal;
}

void save_wave(const std::filesystem::path& path, const OfflineAudio& audio) {
    const auto& samples = audio.is_stereo ? audio.stereo : audio.mono;
    if (audio.sample_rate < render_min_rate || audio.sample_rate > render_max_rate ||
        audio.frame_count() > static_cast<std::size_t>(audio.sample_rate) * render_max_seconds ||
        samples.size() % audio.channels() != 0 ||
        (audio.is_stereo ? !audio.mono.empty() : !audio.stereo.empty())) {
        throw Error(ErrorCode::limit, "Invalid wave size or sample rate");
    }
    AtomicFile file(path);
    auto& out = file.stream();
    const auto block = audio.channels() * 2;
    const auto bytes = static_cast<std::uint32_t>(samples.size() * 2);
    out.write("RIFF", 4);
    little(out, 36 + bytes, 4);
    out.write("WAVEfmt ", 8);
    little(out, 16, 4);
    little(out, 1, 2);
    little(out, audio.channels(), 2);
    little(out, audio.sample_rate, 4);
    little(out, audio.sample_rate * block, 4);
    little(out, block, 2);
    little(out, 16, 2);
    out.write("data", 4);
    little(out, bytes, 4);
    for (const auto sample : samples) little(out, static_cast<std::uint16_t>(sample), 2);
    file.publish();
}

} // namespace kj
