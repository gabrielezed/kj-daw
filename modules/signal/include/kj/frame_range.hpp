#pragma once

#include <cstdint>
#include <stop_token>

namespace kj {

// Half-open, in frames of the audio it refers to.
struct FrameRange {
    std::uint64_t start, end;
    bool operator==(const FrameRange&) const = default;
};

struct AudioCancelled {};

inline void check_audio_stop(const std::stop_token& stop) {
    if (stop.stop_requested()) throw AudioCancelled{};
}

} // namespace kj
