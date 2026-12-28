#pragma once

#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

namespace kj {

// ADR-058: how pitch and level move while notes sound. The host prepares one immutable table from pitch bend,
// controllers and automation. Notes read it at any frame, so they still start and seek anywhere with bounded work.
class Modulation {
public:
    static constexpr std::uint64_t cell_frames = 128;
    struct Point {
        double travel{}; // Source time passed since the first cell, in frames. Pitch bends make it run fast or slow.
        float ratio{1};  // Playback speed: 2 is one octave up.
        float gain{1};
    };

    // `cells` holds the ratio and gain at every cell boundary from `first`. Both hold outside.
    Modulation(std::uint64_t first, std::vector<Point> cells) : first_(first), cells_(std::move(cells)) {
        if (cells_.empty()) cells_.push_back({});
        for (std::size_t i = 1; i < cells_.size(); ++i)
            cells_[i].travel = cells_[i - 1].travel +
                (static_cast<double>(cells_[i - 1].ratio) + cells_[i].ratio) * 0.5 * static_cast<double>(cell_frames);
    }

    Point at(std::uint64_t frame) const noexcept {
        if (frame <= first_) {
            auto point = cells_.front();
            point.travel -= static_cast<double>(first_ - frame) * point.ratio;
            return point;
        }
        const auto distance = frame - first_;
        const auto index = distance / cell_frames;
        if (index + 1 >= cells_.size()) {
            auto point = cells_.back();
            point.travel += static_cast<double>(distance - (cells_.size() - 1) * cell_frames) * point.ratio;
            return point;
        }
        const auto& a = cells_[index];
        const auto& b = cells_[index + 1];
        const auto x = static_cast<double>(distance % cell_frames);
        const auto t = static_cast<float>(x / static_cast<double>(cell_frames));
        return {a.travel + x * (a.ratio + 0.5 * static_cast<double>(b.ratio - a.ratio) * t),
                a.ratio + (b.ratio - a.ratio) * t, a.gain + (b.gain - a.gain) * t};
    }

private:
    std::uint64_t first_;
    std::vector<Point> cells_;
};

// The modulation as one note hears it, from its start. Without a signal it changes nothing.
struct NoteModulation {
    std::shared_ptr<const Modulation> signal{};
    std::uint64_t begin{};

    // A monitor integrates pitch up to begin, then holds the ratio until the next event.
    const Modulation::Point* live{};
    explicit operator bool() const noexcept { return signal != nullptr; }
    // `travel` counts from the start of the note.
    Modulation::Point at(std::uint64_t offset) const noexcept {
        if (live) return {live->travel + (static_cast<double>(offset) - static_cast<double>(begin)) * live->ratio,
                          live->ratio, live->gain};
        if (!signal) return {static_cast<double>(offset), 1, 1};
        auto point = signal->at(begin + offset);
        point.travel -= signal->at(begin).travel;
        return point;
    }
    // The first offset at which `travel` frames of source time have passed, at most `limit`.
    std::uint64_t frames_for(double travel, std::uint64_t limit) const noexcept {
        std::uint64_t low = 0, high = limit;
        while (low < high) {
            const auto middle = low + (high - low) / 2;
            if (at(middle).travel < travel) low = middle + 1;
            else high = middle;
        }
        return low;
    }
};

} // namespace kj
