#include <kj/playback.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <queue>

namespace kj {

Tick playback_extent(const Project& project) noexcept {
    Tick extent{};
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips)
            extent.value = std::max(extent.value, clip.start.value + clip.length.value);
    return extent;
}

PlaybackPlan prepare_playback(const Project& project, unsigned rate) {
    validate(project);
    PlaybackPlan plan{rate, project.milli_bpm, playback_extent(project), 0, {}};
    const auto frame = [&](Tick tick) { return frame_at(tick, plan.tempo, rate).value; };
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
                const auto hz = 440.0 * std::exp2((static_cast<double>(data.pitch) - 69) / 12);
                if (begin == end || hz >= rate / 2.0) continue;
                if (plan.voices.size() == 8192) throw Error(ErrorCode::limit, "Playback supports up to 8192 sounding notes");
                plan.voices.push_back({begin, end, 0, 2 * std::numbers::pi * hz / rate,
                                      0.13 * data.velocity / 127});
            }
        }
    }
    plan.frames = frame(plan.length);
    std::stable_sort(plan.voices.begin(), plan.voices.end(), [](const auto& a, const auto& b) {
        return a.begin < b.begin;
    });
    std::uint64_t through = 0;
    std::priority_queue<std::uint64_t, std::vector<std::uint64_t>, std::greater<>> active;
    for (auto& voice : plan.voices) {
        while (!active.empty() && active.top() <= voice.begin) active.pop();
        if (active.size() == 64) throw Error(ErrorCode::limit, "Playback supports up to 64 simultaneous voices");
        active.push(voice.end);
        voice.through = through = std::max(through, voice.end);
    }
    return plan;
}

void process_playback(const PlaybackPlan& plan, std::uint64_t first, std::span<float> output) noexcept {
    std::ranges::fill(output, 0.0f);
    if (first >= plan.frames) return;
    const auto last = first + std::min<std::uint64_t>(output.size(), plan.frames - first);
    const auto fade = std::max(1u, plan.rate / 200);
    auto voice = std::upper_bound(plan.voices.begin(), plan.voices.end(), first, [](auto point, const auto& v) {
        return point < v.through;
    });
    for (; voice != plan.voices.end() && voice->begin < last; ++voice) {
        for (auto sample = std::max(first, voice->begin); sample < std::min(last, voice->end); ++sample) {
            const auto offset = sample - voice->begin;
            const auto ramp = std::min<std::uint64_t>({offset, voice->end - sample - 1, fade});
            const auto envelope = static_cast<double>(ramp) / fade;
            output[static_cast<std::size_t>(sample - first)] += static_cast<float>(
                std::sin(voice->radians * static_cast<double>(offset)) * voice->level * envelope);
        }
    }
    for (auto& sample : output) sample = std::clamp(sample, -1.0f, 1.0f);
}

Tick playback_tick(const PlaybackPlan& plan, std::uint64_t frame) noexcept {
    if (frame >= plan.frames) return plan.length;
    return {static_cast<std::int64_t>(static_cast<double>(frame) * ticks_per_quarter * plan.tempo /
                                    (60'000.0 * plan.rate))};
}

} // namespace kj
