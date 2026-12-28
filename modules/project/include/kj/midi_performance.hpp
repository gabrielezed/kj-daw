#pragma once

#include <kj/project.hpp>

namespace kj {

struct MidiPerformance {
    Tick length{};
    std::vector<NoteData> notes;
    std::vector<ControlLane> controls;
    bool limited{};
};

} // namespace kj
