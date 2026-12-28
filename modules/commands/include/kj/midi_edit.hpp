#pragma once

#include <kj/midi_performance.hpp>
#include <kj/session.hpp>

namespace kj {

struct MidiDestination {
    TrackId track;
    Tick start;
    PatternId pattern{};
    bool replace{}, fresh{};
};
struct MidiEdit {
    std::vector<Command> commands;
    std::size_t skipped_notes{}, skipped_points{};
};

MidiEdit midi_edit(const Project&, MidiDestination, const MidiPerformance&);

} // namespace kj
