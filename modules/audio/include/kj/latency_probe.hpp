#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace kj {

// The round trip that a cable from an output to an input shows: the frames between the callback that hands a sample to the
// device and the one that receives it back.
struct MeasuredLatency {
    double frames{};    // The median of the bursts, with a fraction from the shape of the peak.
    double spread{};    // Between the earliest and the latest burst. More than one frame means that the delay is not stable.
    double match{};     // 0 to 1: how much of what arrived is the burst.
};

// AUDIO-005: plays bursts of a maximum length sequence and finds them in the input by correlation. The sequence looks like noise
// and matches itself in one place only, so hum, noise and a level that is wrong by a lot do not move the result.
class LatencyProbe {
public:
    static constexpr unsigned bursts = 3;
    // All memory is taken here.
    explicit LatencyProbe(unsigned rate);

    // Audio thread. Adds the bursts to `output` and keeps `input`, which may be null. Returns false once it has everything.
    bool process(const float* input, float* output, std::size_t frames) noexcept;
    bool done() const noexcept { return position_ == heard_.size(); }

    // After done(), on any other thread. Takes a fraction of a second. Throws when the bursts did not arrive.
    MeasuredLatency measure() const;
    std::size_t longest() const noexcept { return longest_; } // The longest delay that it can find, in frames.

private:
    std::vector<float> burst_, heard_;
    std::size_t spacing_{}, longest_{}, position_{};
};

} // namespace kj
