#include <kj/timing.hpp>

#include <algorithm>
#include <numeric>

namespace kj {
namespace {

void require(bool valid, const char* message) {
    if (!valid) throw Error(ErrorCode::invalid, message);
}

void validate_points(const auto points) {
    if (points.size() > max_timing_points) throw Error(ErrorCode::limit, "Timing map point limit exceeded");
    require(!points.empty() && points.front().start.value == 0, "Timing map requires a point at tick zero");
    Tick prior{-1};
    for (const auto& point : points) {
        require(point.id.value > 0 && point.start > prior && point.start.value <= max_tick,
                "Timing points require positive IDs and unique ascending ticks in range");
        prior = point.start;
    }
}

// Unsigned little-endian limbs for exact preparation. All multipliers and divisors
// are small tempo denominators. No limb arithmetic is needed by a lookup.
class Natural {
public:
    explicit Natural(std::uint32_t value = 0) : limbs_{value} {}

    std::uint32_t divide(std::uint32_t divisor) {
        std::uint64_t remainder = 0;
        for (auto i = limbs_.size(); i-- > 0;) {
            const auto part = (remainder << 32) | limbs_[i];
            limbs_[i] = static_cast<std::uint32_t>(part / divisor);
            remainder = part % divisor;
        }
        trim();
        return static_cast<std::uint32_t>(remainder);
    }

    void multiply(std::uint32_t factor) {
        std::uint64_t carry = 0;
        for (auto& limb : limbs_) {
            const auto part = static_cast<std::uint64_t>(limb) * factor + carry;
            limb = static_cast<std::uint32_t>(part);
            carry = part >> 32;
        }
        if (carry != 0) limbs_.push_back(static_cast<std::uint32_t>(carry));
        trim();
    }

    void add(const Natural& other) {
        limbs_.resize(std::max(limbs_.size(), other.limbs_.size()));
        std::uint64_t carry = 0;
        for (std::size_t i = 0; i < limbs_.size(); ++i) {
            const auto part = static_cast<std::uint64_t>(limbs_[i]) + other.limb(i) + carry;
            limbs_[i] = static_cast<std::uint32_t>(part);
            carry = part >> 32;
        }
        if (carry != 0) limbs_.push_back(static_cast<std::uint32_t>(carry));
    }

    bool operator<(const Natural& other) const {
        if (limbs_.size() != other.limbs_.size()) return limbs_.size() < other.limbs_.size();
        return std::lexicographical_compare(limbs_.rbegin(), limbs_.rend(), other.limbs_.rbegin(), other.limbs_.rend());
    }

    void subtract(const Natural& other) {
        std::uint64_t borrow = 0;
        for (std::size_t i = 0; i < limbs_.size(); ++i) {
            const auto part = static_cast<std::uint64_t>(other.limb(i)) + borrow;
            borrow = limbs_[i] < part ? 1u : 0u;
            limbs_[i] = static_cast<std::uint32_t>(limbs_[i] - part);
        }
        trim();
    }

    std::uint32_t quotient(const Natural& divisor, std::uint32_t bound) const {
        if (*this < divisor) return 0;
        // The leading two divisor limbs bound the estimate tightly. Confirm it
        // with exact comparisons, using binary search if the estimate misses.
        const auto shift = divisor.limbs_.size() > 2 ? divisor.limbs_.size() - 2 : 0;
        const auto leading = [shift](const Natural& value) {
            double result = 0;
            for (auto i = value.limbs_.size(); i-- > shift;)
                result = result * 4294967296.0 + value.limbs_[i];
            return result;
        };
        const auto estimate = static_cast<std::uint32_t>(
            std::min(static_cast<double>(bound - 1), leading(*this) / leading(divisor)));
        const auto fits = [&](std::uint32_t value) {
            auto product = divisor;
            product.multiply(value);
            return !(*this < product);
        };
        auto low = 0u;
        auto high = bound;
        if (fits(estimate)) {
            if (!fits(estimate + 1)) return estimate;
            low = estimate + 1;
        } else {
            high = estimate;
        }
        while (high - low > 1) {
            const auto middle = low + (high - low) / 2;
            if (fits(middle)) low = middle;
            else high = middle;
        }
        return low;
    }

private:
    std::vector<std::uint32_t> limbs_;
    std::uint32_t limb(std::size_t index) const { return index < limbs_.size() ? limbs_[index] : 0; }
    void trim() {
        while (limbs_.size() > 1 && limbs_.back() == 0) limbs_.pop_back();
    }
};

Tick bounded(Tick tick) noexcept { return {std::clamp(tick.value, std::int64_t{}, max_tick)}; }

} // namespace

void validate_tempo_map(std::span<const TempoPoint> points) {
    validate_points(points);
    for (const auto& point : points)
        require(point.milli_bpm >= min_tempo && point.milli_bpm <= max_tempo, "Tempo out of range");
}

void validate_meter_map(std::span<const MeterPoint> points) {
    validate_points(points);
    auto prior = points.front();
    for (const auto& point : points) {
        const auto [numerator, denominator] = point.meter;
        require(numerator >= 1 && numerator <= 32 &&
                (denominator == 1 || denominator == 2 || denominator == 4 ||
                 denominator == 8 || denominator == 16 || denominator == 32),
                "Unsupported meter: use 1–32 beats and a denominator of 1, 2, 4, 8, 16 or 32");
        if ((point.start.value - prior.start.value) % prior.meter.bar_ticks() != 0)
            throw Error(ErrorCode::invalid, "Meter point at tick " + std::to_string(point.start.value) +
                        " is off a bar boundary; adjust the point or the preceding signature");
        prior = point;
    }
}

unsigned tempo_at(std::span<const TempoPoint> points, Tick tick) noexcept {
    return std::prev(std::ranges::upper_bound(points, bounded(tick), {}, &TempoPoint::start))->milli_bpm;
}

TempoIndex::TempoIndex(std::span<const TempoPoint> points, unsigned rate) : TempoIndex(points, rate, true) {}

TempoIndex TempoIndex::milliseconds(std::span<const TempoPoint> points) {
    return TempoIndex(points, 1000, false);
}

TempoIndex::TempoIndex(std::span<const TempoPoint> points, unsigned rate, bool sample_rate)
    : numerator_(125ull * rate) {
    require(!sample_rate || (rate >= 8000 && rate <= 192000), "Sample rate out of range");
    validate_tempo_map(points);
    segments_.reserve(points.size());

    // At rate R, one tick at tempo B lasts 125R/(2B) units.
    // Keep an exact common fractional denominator throughout preparation.
    Natural denominator{1};
    for (const auto& point : points) {
        const auto divisor = 2 * point.milli_bpm;
        auto copy = denominator;
        denominator.multiply(divisor / std::gcd(copy.divide(divisor), divisor));
    }
    Natural remainder;
    std::uint64_t whole = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto& point = points[i];
        const auto divisor = 2 * point.milli_bpm;
        auto unit = denominator;
        unit.divide(divisor);
        segments_.push_back({point.start, whole, remainder.quotient(unit, divisor), point.milli_bpm});
        if (i + 1 == points.size()) break;
        const auto length = static_cast<std::uint64_t>(points[i + 1].start.value - point.start.value);
        const auto duration = length * numerator_;
        whole += duration / divisor;
        unit.multiply(static_cast<std::uint32_t>(duration % divisor));
        remainder.add(unit);
        if (!(remainder < denominator)) {
            remainder.subtract(denominator);
            ++whole;
        }
    }
    max_frame_ = frame({max_tick});
}

const TempoIndex::Segment& TempoIndex::segment_at(Tick tick) const noexcept {
    return *std::prev(std::ranges::upper_bound(segments_, tick, {}, &Segment::start));
}

SampleFrame TempoIndex::frame(Tick tick) const noexcept {
    tick = bounded(tick);
    const auto& segment = segment_at(tick);
    const auto delta = static_cast<std::uint64_t>(tick.value - segment.start.value);
    return {segment.frame + (segment.fraction + delta * numerator_) / (2 * segment.milli_bpm)};
}

Tick TempoIndex::tick(SampleFrame frame) const noexcept {
    if (frame >= max_frame_) return {max_tick};
    const auto end = std::ranges::upper_bound(segments_, frame.value, {}, &Segment::frame);
    const auto& segment = *std::prev(end);
    const auto delta = (frame.value - segment.frame + 1) * (2 * segment.milli_bpm);
    const auto offset = (delta - 1 - segment.fraction) / numerator_;
    const auto last_tick = end != segments_.end() ? end->start.value - 1 : max_tick;
    return {std::min(last_tick, segment.start.value + static_cast<std::int64_t>(offset))};
}

unsigned TempoIndex::tempo_at(Tick tick) const noexcept { return segment_at(bounded(tick)).milli_bpm; }

MeterIndex::MeterIndex(std::span<const MeterPoint> points) {
    validate_meter_map(points);
    segments_.reserve(points.size());
    std::int64_t bar = 1;
    for (const auto& point : points) {
        if (!segments_.empty()) {
            const auto& prior = segments_.back();
            bar += (point.start.value - prior.start.value) / prior.meter.bar_ticks();
        }
        segments_.push_back({point.start, point.meter, bar});
    }
}

MusicalPosition MeterIndex::position(Tick tick) const noexcept {
    tick = bounded(tick);
    const auto& segment = *std::prev(std::ranges::upper_bound(segments_, tick, {}, &Segment::start));
    const auto offset = tick.value - segment.start.value;
    const auto length = segment.meter.bar_ticks();
    const auto beat = segment.meter.beat_ticks();
    const auto within = offset % length;
    const auto start = tick.value - within;
    return {segment.bar + offset / length, within / beat + 1, within % beat, {start}, {start + length}, segment.meter};
}

Tick MeterIndex::tick(std::int64_t bar, std::int64_t beat, std::int64_t beat_tick) const {
    require(bar >= 1 && bar <= max_tick, "Bar out of range");
    const auto& segment = *std::prev(std::ranges::upper_bound(segments_, bar, {}, &Segment::bar));
    require(beat >= 1 && beat <= segment.meter.numerator &&
            beat_tick >= 0 && beat_tick < segment.meter.beat_ticks(), "Beat or tick within beat out of range");
    const auto result = segment.start.value + (bar - segment.bar) * segment.meter.bar_ticks() +
                        (beat - 1) * segment.meter.beat_ticks() + beat_tick;
    require(result <= max_tick, "Musical position out of range");
    return {result};
}

Tick MeterIndex::previous_bar(Tick tick) const noexcept {
    return tick.value > 0 ? position({tick.value - 1}).bar_start : Tick{};
}

Tick MeterIndex::next_bar(Tick tick) const noexcept { return bounded(position(tick).bar_end); }

Tick MeterIndex::snap_bar(Tick tick) const noexcept {
    tick = bounded(tick);
    const auto location = position(tick);
    return location.bar_end.value <= max_tick &&
           location.bar_end.value - tick.value <= tick.value - location.bar_start.value ?
           location.bar_end : location.bar_start;
}

} // namespace kj
