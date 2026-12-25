#pragma once

#include <kj/script_frames.hpp>

#include <functional>
#include <string>
#include <string_view>

namespace kj::script {

struct Answer {
    FrameKind kind{};
    std::string payload;
};
// Sends a call and waits for its answer. Ends the process when the connection is gone.
using Exchange = std::function<Answer(std::string frame)>;

// Runs the program of a start frame and returns the final frame. The Lua state is deliberately never closed: closing it
// would run finalizers of the script after its time is over. The caller ends the process instead.
std::string run_program(std::string_view start_payload, const Exchange&);

} // namespace kj::script
