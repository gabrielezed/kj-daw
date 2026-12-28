#pragma once

#include <kj/timing.hpp>

#include <span>
#include <vector>

namespace kj {

struct Click {
    std::uint64_t frame;
    bool accent; // The first beat of a bar.
};
// One click on every beat from the start to `end`, in order.
std::vector<Click> metronome_clicks(const TempoIndex&, const MeterIndex&, Tick end);

// The sound of the metronome. It belongs to the audio device and never to a mix, so no render or export can contain it.
class ClickSound {
public:
    explicit ClickSound(unsigned rate = 48'000);
    // Audio thread. Adds the clicks that start in this block, and the rest of an earlier one. The block presents the arrangement
    // from `first`. `right` may be empty.
    void render(std::span<const Click>, std::uint64_t first, std::span<float> left, std::span<float> right) noexcept;
    void stop() noexcept { place_ = sound_.size(); }

private:
    std::vector<float> sound_, accent_; // Of equal length.
    bool accented_{}; // Which of the two plays. Not a pointer, because the object is copied when a device starts.
    std::size_t place_{};
};

} // namespace kj
