#pragma once

#include <kj/foundation.hpp>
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
    unsigned milli_bpm{120'000};
    std::uint64_t next_id{1};
    std::vector<Track> tracks;
    std::vector<MidiSource> sources{};
    std::uint64_t next_source_id{1};
    bool operator==(const Project&) const = default;
};

inline constexpr std::size_t max_entities = 100'000;
void validate(const Project& project);
const MidiSource* find_source(const Project&, SourceId);
MidiSource* find_source(Project&, SourceId);
const MidiSource& source_of(const Project&, const MidiClip&);
std::size_t source_uses(const Project&, SourceId);

} // namespace kj
