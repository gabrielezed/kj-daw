#pragma once

#include <kj/timing.hpp>
#include <vector>

namespace kj {

struct NoteData {
    Tick start;
    Tick duration;
    unsigned pitch{};
    unsigned velocity{};
    bool operator==(const NoteData&) const = default;
};

struct Note {
    NoteId id;
    NoteData data;
    bool operator==(const Note&) const = default;
};

struct MidiClip {
    ClipId id;
    std::string name;
    Tick start;
    Tick length;
    SourceId source;
    bool operator==(const MidiClip&) const = default;
};

struct MidiSource {
    SourceId id;
    std::string name;
    Tick length;
    std::vector<Note> notes;
    bool operator==(const MidiSource&) const = default;
};

struct Track {
    TrackId id;
    std::string name;
    std::vector<MidiClip> clips;
    bool operator==(const Track&) const = default;
};

struct Project {
    std::string name;
    std::uint64_t next_id{1};
    std::vector<Track> tracks;
    std::vector<MidiSource> sources{};
    std::uint64_t next_source_id{1};
    std::vector<TempoPoint> tempos{{{1}, {}, 120'000}};
    std::vector<MeterPoint> meters{{{2}, {}, {}}};
    std::uint64_t next_timing_id{3};

    Project() = default;
    Project(std::string name, unsigned initial_tempo, std::uint64_t next_id,
            std::vector<Track> tracks, std::vector<MidiSource> sources = {},
            std::uint64_t next_source_id = 1);
    unsigned initial_tempo() const noexcept { return tempos.front().milli_bpm; }
    bool operator==(const Project&) const = default;
};

inline constexpr std::size_t max_entities = 100'000;
void validate(const Project& project);
const MidiSource* find_source(const Project&, SourceId);
MidiSource* find_source(Project&, SourceId);
const MidiSource& source_of(const Project&, const MidiClip&);
std::size_t source_uses(const Project&, SourceId);

} // namespace kj
