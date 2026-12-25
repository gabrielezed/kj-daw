#pragma once

#include <kj/foundation.hpp>
#include <span>
#include <vector>

namespace kj {

using TempoPointId = Id<struct TempoPointTag>;
using MeterPointId = Id<struct MeterPointTag>;
inline constexpr std::size_t max_timing_points = 4096;

struct TempoPoint {
    TempoPointId id;
    Tick start;
    unsigned milli_bpm;
    bool ramp{false};
    bool operator==(const TempoPoint&) const = default;
};

struct Meter {
    unsigned numerator{4}, denominator{4};
    constexpr std::int64_t beat_ticks() const { return 4 * ticks_per_quarter / denominator; }
    constexpr std::int64_t bar_ticks() const { return numerator * beat_ticks(); }
    bool operator==(const Meter&) const = default;
};

struct MeterPoint {
    MeterPointId id;
    Tick start;
    Meter meter;
    bool operator==(const MeterPoint&) const = default;
};

struct MusicalPosition {
    std::int64_t bar, beat, beat_tick;
    Tick bar_start, bar_end;
    Meter meter;
};

// Prepared at the requested rate in the control domain. Lookup is allocation-free and lock-free.
class TempoIndex {
public:
    TempoIndex(std::span<const TempoPoint>, unsigned sample_rate);
    static TempoIndex milliseconds(std::span<const TempoPoint>);
    SampleFrame frame(Tick) const noexcept;
    Tick tick(SampleFrame) const noexcept;
    unsigned tempo_at(Tick) const noexcept;

private:
    struct Segment {
        Tick start;
        std::uint64_t frame, fraction;
        double frac;
        unsigned milli_bpm;
        unsigned end_milli_bpm;
        std::uint64_t length;
        bool ramped;
    };
    TempoIndex(std::span<const TempoPoint>, unsigned rate, bool sample_rate);
    std::size_t segment_index(Tick) const noexcept;
    std::uint64_t frame_at_offset(std::size_t index, std::uint64_t offset) const noexcept;
    std::vector<Segment> segments_;
    std::uint64_t numerator_;
    SampleFrame max_frame_{};
    bool has_ramps_{};
};

class MeterIndex {
public:
    explicit MeterIndex(std::span<const MeterPoint>);
    MusicalPosition position(Tick) const noexcept;
    Tick tick(std::int64_t bar, std::int64_t beat, std::int64_t beat_tick) const;
    Tick previous_bar(Tick) const noexcept;
    Tick next_bar(Tick) const noexcept;
    Tick snap_bar(Tick) const noexcept;

private:
    struct Segment { Tick start; Meter meter; std::int64_t bar; };
    std::vector<Segment> segments_;
};

unsigned tempo_at(std::span<const TempoPoint>, Tick) noexcept;
// Quarter-note based subdivisions, including triplets, use a project or source
// origin supplied by the caller. A zero step leaves the position unchanged.
inline std::int64_t snap_to(std::int64_t tick, std::int64_t step) {
    return step > 0 ? ((tick >= 0 ? tick + step / 2 : tick - step / 2) / step) * step : tick;
}
void validate_tempo_map(std::span<const TempoPoint>);
void validate_meter_map(std::span<const MeterPoint>);
// The points that do not start on a bar line, with the bar lines around them. Each point is measured from the last one
// before it that does, so a map without these points is aligned. Expects points in order.
struct MeterOffBar { MeterPoint point; Tick before, after; };
std::vector<MeterOffBar> meters_off_bar(std::span<const MeterPoint>);

} // namespace kj
