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
    std::vector<Note> notes;
    bool operator==(const MidiClip&) const = default;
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
    bool operator==(const Project&) const = default;
};

inline constexpr std::size_t max_entities = 100'000;
void validate(const Project& project);

} // namespace kj
