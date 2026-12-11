#pragma once

#include <kj/playback.hpp>
#include <kj/render.hpp>

#include <map>
#include <optional>

namespace kj {

struct SourceOccurrence {
    const MidiSource* source;
    Tick start;
};

inline auto source_occurrences(const Project& project, std::size_t limit, std::stop_token stop,
                               const Pattern* preview = nullptr, std::optional<TickRange> range = {}) {
    std::map<TrackId, std::vector<SourceOccurrence>> result;
    std::size_t occurrences = 0, placements = 0;
    const auto append = [&](TrackId track, const MidiSource& source, Tick start) {
        check_audio_stop(stop);
        if (range && (start >= range->end || start.value + source.length.value <= range->start.value)) return;
        if (++placements > limit || source.notes.size() > limit - occurrences)
            throw Error(ErrorCode::limit, "Expanded MIDI occurrences exceed the scheduling limit");
        occurrences += source.notes.size();
        result[track].push_back({&source, start});
    };
    const auto append_pattern = [&](const Pattern& pattern, Tick start) {
        check_audio_stop(stop);
        if (range && (start >= range->end || start.value + pattern.length.value <= range->start.value)) return;
        for (const auto& lane : pattern.lanes) {
            const auto* source = find_source(project, lane.source);
            if (!source) throw Error(ErrorCode::missing, "Pattern lane source is unavailable");
            append(lane.track, *source, start);
        }
    };
    if (preview) {
        append_pattern(*preview, {});
        return result;
    }
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips) append(track.id, source_of(project, clip), clip.start);
    for (const auto& placement : project.pattern_placements) {
        const auto* pattern = find_pattern(project, placement.pattern);
        if (!pattern) throw Error(ErrorCode::missing, "Placed pattern is unavailable");
        append_pattern(*pattern, placement.start);
    }
    return result;
}

} // namespace kj
