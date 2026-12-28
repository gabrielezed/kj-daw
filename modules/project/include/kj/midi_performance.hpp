#pragma once

#include <kj/project.hpp>

namespace kj {

struct MidiPerformance {
    Tick length{};
    std::vector<NoteData> notes;
    std::vector<ControlLane> controls;
    bool limited{};
    Tick covered{}; // A first partial loop covers less than the source length.
};

} // namespace kj
