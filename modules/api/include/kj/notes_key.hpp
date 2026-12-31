#pragma once

#include <kj/devices.hpp>
#include <kj/project.hpp>
#include <kj/sample_analysis.hpp>
#include <kj/timing.hpp>

#include <cstddef>
#include <functional>
#include <iosfwd>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kj {

struct NotesKeyTrackIncluded {
    TrackId id;
    std::string name;
    std::size_t notes{};
    bool uncertain{};
};

struct NotesKeyTrackExcluded {
    TrackId id;
    std::string name;
    std::string reason;
};

struct NotesTickRange {
    Tick start{};
    Tick end{};
};

struct ProjectNotesKeyResult {
    NotesTickRange range{};
    std::string section_name{};
    NotesKeyAnalysis analysis{};
    std::vector<NotesKeyTrackIncluded> tracks_counted{};
    std::vector<NotesKeyTrackExcluded> tracks_excluded{};
    std::size_t total_notes{};
};

// Caches resolved PitchMapping per track, effective instrument state and bound audio so multi-section reads compute each track once.
struct TrackPitchMapCache {
    struct Entry {
        DeviceState instrument;
        std::vector<std::pair<AudioAssetId, std::shared_ptr<const AudioAssetContent>>> audio;
        PitchMapping mapping;
    };
    std::map<TrackId, Entry> entries;
};

// Derives key candidates, key changes and scales from written notes (clips and pattern placements) inside `section` or
// `range` (or the full arrangement when both are omitted), optionally filtered to `selected_tracks`.
// `admit`, when set, is called with `reads_audio` before reading bound audio assets.
ProjectNotesKeyResult analyze_project_notes_key(const Project& project, const DeviceCatalog& devices,
                                                std::optional<NotesTickRange> range = {}, std::string_view section = {},
                                                std::span<const TrackId> selected_tracks = {},
                                                const std::function<void(bool reads_audio)>& admit = {},
                                                TrackPitchMapCache* cache = nullptr);

// Serializes a ProjectNotesKeyResult as JSON.
void write_notes_key_json(std::ostream& out, const Project& project, const ProjectNotesKeyResult& result);

// Convenience entry point for queries: analyzes and writes JSON.
void write_notes_key(std::ostream& out, const Project& project, const DeviceCatalog& devices,
                     std::optional<NotesTickRange> range = {}, std::string_view section = {},
                     std::span<const TrackId> selected_tracks = {},
                     const std::function<void(bool reads_audio)>& admit = {},
                     TrackPitchMapCache* cache = nullptr);

} // namespace kj
