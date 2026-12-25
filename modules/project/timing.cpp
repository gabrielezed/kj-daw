#include <kj/timing.hpp>

#include <algorithm>
#include <cmath>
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

unsigned interpolated_tempo(unsigned start_bpm, unsigned end_bpm, std::uint64_t offset,
                            std::uint64_t length) noexcept {
    if (offset == 0 || start_bpm == end_bpm || length == 0) return start_bpm;
    const auto delta = static_cast<std::int64_t>(end_bpm) - static_cast<std::int64_t>(start_bpm);
    const auto num = delta * static_cast<std::int64_t>(offset);
    const auto len = static_cast<std::int64_t>(length);
    const auto half = len / 2;
    const auto shift = num >= 0 ? (num + half) / len : -((-num + half) / len);
    return static_cast<unsigned>(static_cast<std::int64_t>(start_bpm) + shift);
}

// Closed-form integral of 125*R / (2*B(x)) over x in [0, offset], where B(x) = B0 + (B1 - B0) * x / L.
double ramp_duration(std::uint64_t offset, std::uint64_t length, unsigned start_bpm, unsigned end_bpm,
                     std::uint64_t numerator) noexcept {
    if (offset == 0) return 0.0;
    const double u = static_cast<double>(offset);
    const double len = static_cast<double>(length);
    const double b0 = static_cast<double>(start_bpm);
    const double db = static_cast<double>(end_bpm) - b0;
    const double r = (db * u) / (b0 * len);
    if (std::abs(r) < 1e-12) {
        const double base = (static_cast<double>(numerator) * u) / (2.0 * b0);
        return base * (1.0 - r * (0.5 - r / 3.0));
    }
    return ((static_cast<double>(numerator) * len) / (2.0 * db)) * std::log1p(r);
}

void add_duration(std::uint64_t& whole, double& frac, double duration) noexcept {
    const double w = std::floor(duration);
    whole += static_cast<std::uint64_t>(w);
    frac += duration - w;
    if (frac >= 1.0) {
        const double carry = std::floor(frac);
        whole += static_cast<std::uint64_t>(carry);
        frac -= carry;
    }
    if (frac < 0.0) frac = 0.0;
}

} // namespace

void validate_tempo_map(std::span<const TempoPoint> points) {
    validate_points(points);
    for (const auto& point : points)
        require(point.milli_bpm >= min_tempo && point.milli_bpm <= max_tempo, "Tempo out of range");
}

void validate_meter_map(std::span<const MeterPoint> points) {
    validate_points(points);
    for (const auto& point : points) {
        const auto [numerator, denominator] = point.meter;
        require(numerator >= 1 && numerator <= 32 &&
                (denominator == 1 || denominator == 2 || denominator == 4 ||
                 denominator == 8 || denominator == 16 || denominator == 32),
                "Unsupported meter: use 1 to 32 beats and a denominator of 1, 2, 4, 8, 16 or 32");
    }
    if (const auto off = meters_off_bar(points); !off.empty())
        throw Error(ErrorCode::invalid, "Meter point at tick " + std::to_string(off.front().point.start.value) +
                    " is off a bar boundary; adjust the point or the preceding signature");
}

std::vector<MeterOffBar> meters_off_bar(std::span<const MeterPoint> points) {
    std::vector<MeterOffBar> off;
    if (points.empty()) return off;
    auto prior = points.front();
    for (const auto& point : points) {
        const auto bar = prior.meter.denominator ? prior.meter.bar_ticks() : 0;
        if (bar <= 0) break; // An unsupported signature is an error of its own.
        const auto past = (point.start.value - prior.start.value) % bar;
        if (past != 0) off.push_back({point, {point.start.value - past}, {point.start.value - past + bar}});
        else prior = point;
    }
    return off;
}

unsigned tempo_at(std::span<const TempoPoint> points, Tick tick) noexcept {
    tick = bounded(tick);
    const auto next = std::ranges::upper_bound(points, tick, {}, &TempoPoint::start);
    const auto current = std::prev(next);
    if (!current->ramp || next == points.end() || current->milli_bpm == next->milli_bpm)
        return current->milli_bpm;
    const auto offset = static_cast<std::uint64_t>(tick.value - current->start.value);
    const auto length = static_cast<std::uint64_t>(next->start.value - current->start.value);
    return interpolated_tempo(current->milli_bpm, next->milli_bpm, offset, length);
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

    for (std::size_t i = 0; i + 1 < points.size(); ++i) {
        if (points[i].ramp && points[i].milli_bpm != points[i + 1].milli_bpm) {
            has_ramps_ = true;
            break;
        }
    }

    if (!has_ramps_) {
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
            const bool has_next = i + 1 < points.size();
            const auto length = has_next ? static_cast<std::uint64_t>(points[i + 1].start.value - point.start.value) : 0;
            segments_.push_back({point.start, whole, remainder.quotient(unit, divisor), 0.0,
                                 point.milli_bpm, point.milli_bpm, length, false});
            if (!has_next) break;
            const auto duration = length * numerator_;
            whole += duration / divisor;
            unit.multiply(static_cast<std::uint32_t>(duration % divisor));
            remainder.add(unit);
            if (!(remainder < denominator)) {
                remainder.subtract(denominator);
                ++whole;
            }
        }
    } else {
        std::uint64_t whole = 0;
        double frac = 0.0;
        for (std::size_t i = 0; i < points.size(); ++i) {
            const auto& point = points[i];
            const bool has_next = i + 1 < points.size();
            const auto length = has_next ? static_cast<std::uint64_t>(points[i + 1].start.value - point.start.value) : 0;
            const auto end_bpm = has_next ? points[i + 1].milli_bpm : point.milli_bpm;
            const bool ramped = has_next && point.ramp && end_bpm != point.milli_bpm;
            segments_.push_back({point.start, whole, 0, frac, point.milli_bpm, end_bpm, length, ramped});
            if (!has_next) break;
            if (ramped) {
                add_duration(whole, frac, ramp_duration(length, length, point.milli_bpm, end_bpm, numerator_));
            } else {
                const auto divisor = 2ull * point.milli_bpm;
                const auto duration = length * numerator_;
                whole += duration / divisor;
                frac += static_cast<double>(duration % divisor) / static_cast<double>(divisor);
                if (frac >= 1.0) {
                    ++whole;
                    frac -= 1.0;
                }
            }
        }
    }
    max_frame_ = frame({max_tick});
}

std::size_t TempoIndex::segment_index(Tick tick) const noexcept {
    return static_cast<std::size_t>(std::prev(std::ranges::upper_bound(segments_, tick, {}, &Segment::start)) -
                                    segments_.begin());
}

std::uint64_t TempoIndex::frame_at_offset(std::size_t index, std::uint64_t offset) const noexcept {
    const auto& segment = segments_[index];
    if (!has_ramps_) {
        return segment.frame + (segment.fraction + offset * numerator_) / (2 * segment.milli_bpm);
    }
    if (offset == 0) return segment.frame;
    std::uint64_t whole = segment.frame;
    double frac = segment.frac;
    if (segment.ramped) {
        add_duration(whole, frac,
                     ramp_duration(offset, segment.length, segment.milli_bpm, segment.end_milli_bpm, numerator_));
    } else {
        const auto divisor = 2ull * segment.milli_bpm;
        const auto duration = offset * numerator_;
        whole += duration / divisor;
        frac += static_cast<double>(duration % divisor) / static_cast<double>(divisor);
        if (frac >= 1.0) ++whole;
    }
    if (index + 1 < segments_.size() && whole > segments_[index + 1].frame) return segments_[index + 1].frame;
    return whole;
}

SampleFrame TempoIndex::frame(Tick tick) const noexcept {
    tick = bounded(tick);
    const auto index = segment_index(tick);
    const auto delta = static_cast<std::uint64_t>(tick.value - segments_[index].start.value);
    return {frame_at_offset(index, delta)};
}

Tick TempoIndex::tick(SampleFrame frame) const noexcept {
    if (frame >= max_frame_) return {max_tick};
    const auto end = std::ranges::upper_bound(segments_, frame.value, {}, &Segment::frame);
    const auto index = static_cast<std::size_t>(std::prev(end) - segments_.begin());
    const auto& segment = segments_[index];
    const auto last_tick = end != segments_.end() ? end->start.value - 1 : max_tick;
    if (!has_ramps_) {
        const auto delta = (frame.value - segment.frame + 1) * (2 * segment.milli_bpm);
        const auto offset = (delta - 1 - segment.fraction) / numerator_;
        return {std::min(last_tick, segment.start.value + static_cast<std::int64_t>(offset))};
    }
    const auto max_offset = static_cast<std::uint64_t>(last_tick - segment.start.value);
    const double target = static_cast<double>(frame.value - segment.frame + 1) - segment.frac;
    std::uint64_t offset = 0;
    if (!segment.ramped) {
        const double est = std::floor(target * (2.0 * static_cast<double>(segment.milli_bpm)) /
                                      static_cast<double>(numerator_));
        offset = est <= 0.0 ? 0 : static_cast<std::uint64_t>(std::min(est, static_cast<double>(max_offset)));
    } else {
        const double b0 = static_cast<double>(segment.milli_bpm);
        const double db = static_cast<double>(segment.end_milli_bpm) - b0;
        const double len = static_cast<double>(segment.length);
        const double alpha = (2.0 * db * target) / (static_cast<double>(numerator_) * len);
        double est{};
        if (std::abs(alpha) < 1e-12) {
            est = (2.0 * b0 * target / static_cast<double>(numerator_)) * (1.0 + alpha * (0.5 + alpha / 6.0));
        } else {
            est = (b0 * len / db) * std::expm1(alpha);
        }
        offset = est <= 0.0 ? 0 : static_cast<std::uint64_t>(std::min(std::floor(est), static_cast<double>(max_offset)));
    }
    // Refine closed-form estimate against frame_at_offset so frame(tick(F)) <= F < frame(tick(F) + 1).
    if (frame_at_offset(index, offset) <= frame.value) {
        std::uint64_t step = 1;
        while (offset < max_offset) {
            const auto probe = offset + std::min(step, max_offset - offset);
            if (frame_at_offset(index, probe) > frame.value) break;
            offset = probe;
            if (step <= max_offset / 2) step *= 2;
        }
        std::uint64_t lo = offset, hi = offset + std::min(step, max_offset - offset);
        while (lo < hi) {
            const auto mid = lo + (hi - lo + 1) / 2;
            if (frame_at_offset(index, mid) <= frame.value) lo = mid;
            else hi = mid - 1;
        }
        offset = lo;
    } else {
        std::uint64_t step = 1;
        while (offset > 0) {
            const auto probe = offset > step ? offset - step : 0;
            if (frame_at_offset(index, probe) <= frame.value) break;
            offset = probe;
            if (step <= max_offset / 2) step *= 2;
        }
        std::uint64_t hi = offset, lo = offset > step ? offset - step : 0;
        while (lo < hi) {
            const auto mid = lo + (hi - lo + 1) / 2;
            if (frame_at_offset(index, mid) <= frame.value) lo = mid;
            else hi = mid - 1;
        }
        offset = lo;
    }
    return {segment.start.value + static_cast<std::int64_t>(offset)};
}

unsigned TempoIndex::tempo_at(Tick tick) const noexcept {
    tick = bounded(tick);
    const auto& segment = segments_[segment_index(tick)];
    if (!segment.ramped) return segment.milli_bpm;
    const auto offset = static_cast<std::uint64_t>(tick.value - segment.start.value);
    return interpolated_tempo(segment.milli_bpm, segment.end_milli_bpm, offset, segment.length);
}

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
