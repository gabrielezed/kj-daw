#pragma once

#include <kj/project.hpp>

#include <string>
#include <vector>

// VARIANT-002 (ADR-136): what the versions of a part play, whether they sound or wait, and how two of them differ.
namespace kj {

// The content of the version that plays, read from its track or from the pattern row.
PartContent playing_content(const Project&, const Part&);
// The content of any version. Original where the part does not have the variant.
PartContent content_of(const Project&, const Part&, VariantId);

struct PlayedNote {
    std::uint64_t id{};
    TrackId track;
    Tick start, duration;
    int pitch{}, velocity{};
};
struct PlayedItem {
    TrackId track;
    AudioRegion item;
    Tick end;
};
struct PlayedPoint { // Of a MIDI control or of instrument automation.
    TrackId track;
    std::string lane;
    Tick at;
    int value{}, curve{};
    auto operator<=>(const PlayedPoint&) const = default;
};
// Everything that starts in a range, at song time. Patterns play the notes of their lanes on the tracks of those lanes.
struct PlayedMusic {
    std::vector<PlayedNote> notes;
    std::vector<PlayedItem> items;
    std::vector<PlayedPoint> controls, automation;
};
void collect_music(const Project&, TrackId, const PartContent&, Tick start, Tick end, PlayedMusic&);

struct MusicDifference {
    struct Count { std::size_t added{}, removed{}, changed{}; };
    Count notes, items;
    bool controls{}, automation{};
    bool none() const;
};
MusicDifference music_difference(PlayedMusic from, PlayedMusic to);
// "+6 notes, 2 notes changed, -1 recording, instrument automation". Empty when both play the same.
std::string in_words(const MusicDifference&);
// How one state of a song became another, for a list of moments: "+Bass, +6 notes, sound of 2 channels, tempo".
// Empty when nothing differs that a musician hears or sees.
std::string song_changes(const Project& before, const Project& after);

} // namespace kj
