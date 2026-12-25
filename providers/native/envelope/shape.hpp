#pragma once

#include <kj/devices.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

// What the Envelope plays after a trigger: an ADSR or a drawn line. Free of audio, so the device, its query and its panel
// share it.
namespace kj::native::envelope_detail {

// The shape of an automation segment (ADR-054), for a curve that moves.
inline double bend(double curve, double position) noexcept {
    const auto k = .08 * curve;
    return std::abs(k) < 1e-6 ? position : std::expm1(k * position) / std::expm1(k);
}

// Place and height in hundredths of a percent, and the curve towards the next point.
struct Point {
    int time{}, value{}, curve{};
    bool operator==(const Point&) const = default;
};
inline constexpr int point_scale = 10'000;
inline constexpr std::size_t max_points = 64;
using Points = std::vector<Point>; // Two or more in order of time, the first at 0 and the last at `point_scale`.

enum class Starter { pump, pluck, swell, stutter, line };
inline Points starter(Starter kind) {
    switch (kind) {
    case Starter::pluck: return {{0, 10'000, -70}, {10'000, 0, 0}};
    case Starter::swell: return {{0, 0, 40}, {8'500, 10'000, -40}, {10'000, 0, 0}};
    case Starter::stutter: return {{0, 10'000, 0}, {1'400, 10'000, 0}, {1'500, 0, 0}, {2'500, 0, 0}, {2'500, 10'000, 0}, {3'900, 10'000, 0},
        {4'000, 0, 0}, {5'000, 0, 0}, {5'000, 10'000, 0}, {6'400, 10'000, 0}, {6'500, 0, 0}, {7'500, 0, 0}, {7'500, 10'000, 0},
        {8'900, 10'000, 0}, {9'000, 0, 0}, {10'000, 0, 0}};
    case Starter::line: return {{0, 10'000, 0}, {10'000, 0, 0}};
    case Starter::pump: break;
    }
    return {{0, 0, 0}, {800, 0, 35}, {7'000, 10'000, 0}, {10'000, 10'000, 0}};
}

inline void check_points(const Points& points) {
    const auto valid = [](const Point& point) {
        return point.time >= 0 && point.time <= point_scale && point.value >= 0 && point.value <= point_scale &&
               std::abs(point.curve) <= automation_curve_limit;
    };
    if (points.size() < 2 || points.size() > max_points || points.front().time != 0 || points.back().time != point_scale ||
        !std::ranges::all_of(points, valid) || !std::ranges::is_sorted(points, {}, &Point::time))
        throw Error(ErrorCode::invalid, "Invalid drawn envelope");
}

// "KJEV", a version, the number of points, then five bytes for each. No bytes are the pump.
inline constexpr std::array<std::uint8_t, 5> shape_header{'K', 'J', 'E', 'V', 1};
inline DeviceBlob encode_points(const Points& points) {
    check_points(points);
    std::vector<std::uint8_t> bytes(shape_header.begin(), shape_header.end());
    bytes.push_back(static_cast<std::uint8_t>(points.size()));
    for (const auto& point : points) {
        for (const auto number : {point.time, point.value}) {
            bytes.push_back(static_cast<std::uint8_t>(number & 255));
            bytes.push_back(static_cast<std::uint8_t>(number >> 8));
        }
        bytes.push_back(static_cast<std::uint8_t>(point.curve + automation_curve_limit));
    }
    return bytes;
}
inline Points decode_points(const DeviceBlob& blob) {
    if (blob.empty()) return starter(Starter::pump);
    const auto bytes = blob.view();
    constexpr auto head = shape_header.size() + 1;
    if (bytes.size() < head || !std::ranges::equal(bytes.first(shape_header.size()), shape_header) || bytes.size() != head + std::size_t{5} * bytes[head - 1])
        throw Error(ErrorCode::invalid, "Invalid drawn envelope");
    Points points;
    for (auto at = head; at < bytes.size(); at += 5)
        points.push_back({bytes[at] | bytes[at + 1] << 8, bytes[at + 2] | bytes[at + 3] << 8, bytes[at + 4] - automation_curve_limit});
    check_points(points);
    return points;
}
// The height at a place from 0 to 1. Of two points at one place the later counts.
inline double height(std::span<const Point> points, double place) noexcept {
    const auto at = place * point_scale;
    const auto next = std::ranges::upper_bound(points, at, {}, [](const Point& point) { return static_cast<double>(point.time); });
    if (next == points.end()) return points.back().value / static_cast<double>(point_scale);
    const auto& from = *std::prev(next);
    const auto share = bend(from.curve, (at - from.time) / (next->time - from.time));
    return (from.value + (next->value - from.value) * share) / point_scale;
}

// Times in frames, levels from 0 to 1.
struct Settings {
    bool drawn{}, one_shot{}, loop{};
    double attack{}, hold{}, decay{}, sustain{}, release{}, length{1};
    double attack_curve{}, decay_curve{}, release_curve{};
};

// The position moves by shares of a stage, so a time that changes bends the speed and never the value.
class Player {
public:
    enum class Stage { rest, attack, hold, decay, sustain, release, drawn };
    static constexpr double shortest = 16;

    Player() = default;
    Player(const Settings& next, std::span<const Point> line) : settings(next), points(line) {}

    Settings settings;
    std::span<const Point> points{};

    Stage stage() const noexcept { return stage_; }
    bool held() const noexcept { return held_; }
    void clear() noexcept { *this = Player{settings, points}; }

    double value() const noexcept {
        switch (stage_) {
        case Stage::attack: return from_ + (peak_ - from_) * bend(settings.attack_curve, place_);
        case Stage::hold: return peak_;
        case Stage::decay: return peak_ * (1 + (settings.sustain - 1) * bend(settings.decay_curve, place_));
        case Stage::sustain: return peak_ * settings.sustain;
        case Stage::release: return from_ * (1 - bend(settings.release_curve, place_));
        case Stage::drawn: return end() + peak_ * (height(points, place_) - end());
        case Stage::rest: break;
        }
        return settings.drawn ? end() : 0;
    }
    // An ADSR leaves from the present value, which the caller hears. A drawn shape starts at its first point.
    void trigger(double peak, double present, bool held) noexcept {
        from_ = present;
        peak_ = peak;
        place_ = 0;
        held_ = held;
        stage_ = settings.drawn ? Stage::drawn : Stage::attack;
    }
    void release(double present) noexcept {
        held_ = false;
        if (stage_ == Stage::drawn || stage_ == Stage::rest || stage_ == Stage::release || settings.one_shot) return;
        fall(present);
    }
    void advance(double frames) noexcept {
        while (stage_ != Stage::rest && stage_ != Stage::sustain) {
            const auto whole = duration(), left = (1 - place_) * whole;
            if (frames < left - 1e-7) {
                place_ += frames / whole;
                return;
            }
            frames = std::max(0., frames - left);
            place_ = 0;
            switch (stage_) {
            case Stage::attack: stage_ = Stage::hold; break;
            case Stage::hold: stage_ = Stage::decay; break;
            case Stage::decay:
                if (settings.one_shot) fall(peak_ * settings.sustain);
                else stage_ = Stage::sustain;
                break;
            case Stage::drawn:
                if (settings.loop && held_) frames = std::fmod(frames, whole);
                else stage_ = Stage::rest;
                break;
            default: stage_ = Stage::rest;
            }
        }
        // A held ADSR that became a one shot, or a drawn shape that became an ADSR, must not stay for ever.
        if (stage_ == Stage::sustain && (settings.one_shot || settings.drawn)) fall(value());
    }

private:
    Stage stage_{Stage::rest};
    double from_{}, peak_{1}, place_{};
    bool held_{};

    double end() const noexcept { return points.back().value / static_cast<double>(point_scale); }
    void fall(double present) noexcept {
        from_ = present;
        place_ = 0;
        stage_ = Stage::release;
    }
    double duration() const noexcept {
        switch (stage_) {
        case Stage::attack: return std::max(shortest, settings.attack);
        case Stage::hold: return std::max(1e-3, settings.hold);
        case Stage::decay: return std::max(shortest, settings.decay);
        case Stage::drawn: return std::max(shortest, settings.length);
        default: return std::max(shortest, settings.release);
        }
    }
};

} // namespace kj::native::envelope_detail
