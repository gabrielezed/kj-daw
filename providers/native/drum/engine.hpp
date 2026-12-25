#pragma once

#include "../dsp/soft_curve.hpp"
#include "parameters.hpp"
#include "sample_reader.hpp"
#include "squares.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace kj::native::drumming {

inline constexpr std::uint64_t tick_frames = 16; // Settings move on multiples of this many frames of the arrangement.

// A trapezoidal state variable filter (A. Simper). It stays stable while its settings move.
struct Filter {
    double a1{1}, a2{}, a3{}, k{1};
    void tune(double rate, double frequency, double q) noexcept {
        const auto g = std::tan(std::numbers::pi * std::clamp(frequency / rate, 1e-5, .45));
        k = 1 / q;
        a1 = 1 / (1 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
};
struct FilterMemory {
    double a{}, b{};
    struct Bands { double low, band, high; };
    Bands step(const Filter& f, double x) noexcept {
        const auto rest = x - b, band = f.a1 * a + f.a2 * rest, low = b + f.a2 * a + f.a3 * rest;
        a = 2 * band - a;
        b = 2 * low - b;
        return {low, f.k * band, x - f.k * band - low};
    }
};

// The sound of one track: hits that share the settings. No JUCE, project or catalog types.
class Engine {
public:
    // Not real-time. A null reader leaves the sample silent.
    void prepare(unsigned rate, const Values& values, std::shared_ptr<const SampleReader> sample);
    void reset() noexcept;
    // Continuous settings arrive after `frames`, the others at once. Hits read some of them only when they start.
    void set(std::size_t index, double value, std::uint32_t frames) noexcept;
    std::uint32_t knob_frames() const noexcept { return knob_frames_; }
    // Adds to the output. Event offsets count from `base` frames before it.
    void process(std::uint64_t frame, std::span<const ProcessorEvent> events, std::size_t base, std::span<float> left, std::span<float> right) noexcept;
    std::size_t sounding() const noexcept;

    // The longest time a hit can sound after its note ends, in seconds.
    static double longest(const Values& values, const SampleReader* sample) noexcept;

private:
    static constexpr std::size_t most_hits = 8, slots = 24; // The rest fade out.
    static constexpr std::size_t squares = 6;
    struct Ramp { double value{}, goal{}; std::uint32_t left{}; };
    // A level that moves in a straight line within a tick.
    struct Line { double from{}, step{}; double at(std::size_t i) const noexcept { return from + step * static_cast<double>(i); } };
    enum Gain : std::size_t { tone_gain, second_gain, noise_gain, metal_gain, sample_gain, output_gain, gains };

    struct Hit {
        bool active{}, held{}, stereo{};
        std::uint64_t token{}, begin{};
        unsigned pitch{};
        std::uint32_t age{}, fade{}, fade_length{}; // Counts down once the hit is cut.
        double strength{1}, soft{};
        std::array<double, 5> chance{};             // Level, pitch, decay, noise and metal brightness, from -1 to 1.
        double release{1}, release_keep{1};
        // Tone
        double phase{}, second_phase{}, body{1}, body_keep{}, sweep{1}, sweep_keep{}, frequency{}, sweep_octaves{}, ratio{}, click{};
        // Noise
        std::uint64_t random{};
        double hiss{1}, hiss_keep{}, burst_keep{};
        std::uint32_t bursts_left{}, spacing{}, until_burst{};
        int band{};
        Filter noise{};
        FilterMemory noise_memory{};
        // Metal
        std::array<double, squares> square_phase{}, square_step{};
        std::array<const float*, squares> square{};
        double ring{1}, ring_keep{};
        bool rings{true};
        Filter metal{};
        std::array<FilterMemory, 2> metal_memory{};
        // Sample
        double place{}, step{}, length{}, first{}, fall{1}, fall_keep{1};
        bool backwards{}, playing{};
        SampleReader::Speed speed{};
        // Shape
        double driven{}, makeup{1};
        std::array<double, 2> last{}, last_sum{};
        Filter low{}, high{};
        bool cuts_low{}, cuts_high{};
        std::array<FilterMemory, 2> low_memory{}, high_memory{};
    };

    double now(std::size_t index) const noexcept { return ramps_[index].value; }
    void tick() noexcept;
    void snap() noexcept;
    void lines(const std::array<double, gains>& before) noexcept;
    std::array<double, gains> levels() const noexcept;
    void start(const ProcessorEvent& event, std::uint64_t frame) noexcept;
    void end(std::uint64_t token) noexcept;
    void cut(Hit& hit) noexcept;
    void tune(Hit& hit) noexcept;
    void render(Hit& hit, std::size_t place, std::span<float> left, std::span<float> right) noexcept;
    bool audible(const Hit& hit) const noexcept;
    double keep(double milliseconds) const noexcept;

    double rate_{48'000};
    std::uint32_t knob_frames_{240}, cut_frames_{240};
    std::array<Ramp, count> ramps_{};
    Ramp volume_{1, 1, 0}, expression_{1, 1, 0}, bend_{};
    std::array<Line, gains> lines_{};
    std::array<Hit, slots> hits_{};
    bool moved_{};
    std::shared_ptr<const SquareTables> tables_;
    std::shared_ptr<const SampleReader> sample_;
    const dsp::SoftTable* curve_{};
};

} // namespace kj::native::drumming
