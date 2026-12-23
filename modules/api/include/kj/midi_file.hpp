#pragma once

#include <kj/session.hpp>

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <span>
#include <string>
#include <vector>

namespace kj {

inline constexpr std::size_t midi_max_file_bytes = 16u * 1024u * 1024u;
inline constexpr std::size_t midi_max_tracks = 256u;
inline constexpr std::size_t midi_max_events = 500'000u;

// Events that KJ has no place for: program changes, key pressure, channel mode messages (controllers 120 to 127), and
// controls that come after the last note of their track.
struct MidiDroppedCounts {
    std::size_t controllers{};
    std::size_t pitch_bend{};
    std::size_t program_changes{};
    std::size_t aftertouch{};
    std::size_t sysex{};
    std::size_t other_meta{};
    bool operator==(const MidiDroppedCounts&) const = default;
};

struct MidiTempoEvent {
    Tick start;
    unsigned milli_bpm{};
    bool operator==(const MidiTempoEvent&) const = default;
};

struct MidiMeterEvent {
    Tick start;
    Meter meter{};
    bool operator==(const MidiMeterEvent&) const = default;
};

struct MidiTrackData {
    std::string name;
    Tick length;
    std::vector<NoteData> notes;
    std::vector<ControlLane> controls{};
    bool operator==(const MidiTrackData&) const = default;
};

struct ParsedMidiFile {
    std::uint16_t format{};
    std::uint16_t ppq{};
    std::vector<MidiTempoEvent> tempos;
    std::vector<MidiMeterEvent> meters;
    std::vector<MidiTrackData> tracks;
    std::size_t controls{}; // Controller, pitch bend and channel pressure events kept in the tracks.
    std::size_t zero_length_notes_clamped{};
    std::size_t unterminated_notes_closed{};
    MidiDroppedCounts dropped{};
};

struct MidiImportReport {
    std::uint16_t format{};
    std::uint16_t ppq{};
    std::size_t imported_tracks{};
    std::size_t imported_notes{};
    std::size_t imported_controls{};
    std::size_t imported_tempos{};
    std::size_t imported_meters{};
    std::size_t commits{};
    std::size_t zero_length_notes_clamped{};
    std::size_t unterminated_notes_closed{};
    MidiDroppedCounts dropped{};
    bool operator==(const MidiImportReport&) const = default;
};

// Parses untrusted Standard MIDI File bytes (formats 0 and 1, PPQ timing) into KJ-normalized data.
ParsedMidiFile parse_midi_file(std::span<const std::uint8_t> bytes);

// Imports a Standard MIDI File into a Session using only existing commands across bounded commits.
MidiImportReport import_midi_file(Session& session, std::span<const std::uint8_t> bytes);

// Serializes a KJ Project into a Standard MIDI File (format 1, 960 PPQ).
std::vector<std::uint8_t> write_midi_file(const Project& project);

// Writes a JSON representation of MidiImportReport.
void write_midi_import_report(std::ostream& out, const MidiImportReport& report);

} // namespace kj
