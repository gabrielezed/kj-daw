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

enum class InstrumentType : unsigned { reference_sine = 0, poly_synth = 1 };
enum class Waveform : unsigned { sine = 0, triangle = 1, saw = 2, square = 3 };
enum class SynthParameter : unsigned { waveform = 0, level, attack, decay, sustain, release };

struct SynthParameterInfo {
    SynthParameter id;
    std::string_view name, unit;
    int minimum, maximum, initial;
};

inline constexpr SynthParameterInfo synth_parameters[]{
    {SynthParameter::waveform, "waveform", "enum", 0, 3, 1},
    {SynthParameter::level, "level", "permille", 0, 1000, 180},
    {SynthParameter::attack, "attack", "ms", 0, 2000, 8},
    {SynthParameter::decay, "decay", "ms", 0, 2000, 120},
    {SynthParameter::sustain, "sustain", "permille", 0, 1000, 650},
    {SynthParameter::release, "release", "ms", 0, 2000, 160},
};

struct SynthConfig {
    Waveform waveform{Waveform::triangle};
    int level{180}, attack{8}, decay{120}, sustain{650}, release{160};
    int get(SynthParameter) const;
    void set(SynthParameter, int);
    bool operator==(const SynthConfig&) const = default;
};

struct Instrument {
    InstrumentType type{InstrumentType::reference_sine};
    SynthConfig synth{};
    bool operator==(const Instrument&) const = default;
};

inline constexpr int silent_gain = -6001;
inline constexpr int min_gain = -6000;
inline constexpr int max_gain = 1200;
inline constexpr int pan_limit = 1000;

struct TrackMix {
    int gain{}, pan{};
    bool mute{}, solo{};
    bool operator==(const TrackMix&) const = default;
};

struct Track {
    TrackId id;
    std::string name;
    std::vector<MidiClip> clips;
    Instrument instrument{};
    TrackMix mix{};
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
    int master_gain{};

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
