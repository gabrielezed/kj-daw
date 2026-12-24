#pragma once

#include <array>
#include <complex>
#include <cstddef>
#include <span>
#include <vector>

namespace kj {

// Frequencies and levels of the newest frames of a stereo sound (ADR-072), for analyzers and readings. Not for the audio thread.
class Spectrum {
public:
    explicit Spectrum(unsigned rate, unsigned order = 13);

    std::size_t frames() const noexcept { return window_.size(); } // Of one measurement.
    unsigned rate() const noexcept { return rate_; }
    // Measures exactly `frames()` frames of both channels.
    void measure(std::span<const float> left, std::span<const float> right);
    // Power of each frequency from 0 to half the rate, as the mean of both channels. A sine at full scale reads 1.
    std::span<const float> power() const noexcept { return power_; }
    double frequency(std::size_t bin) const noexcept { return static_cast<double>(bin) * rate_ / static_cast<double>(frames()); }

    // The largest level between two frequencies in dBFS. Between two bins it follows a straight line. A tone reads its level.
    float peak(double from, double to) const noexcept;
    // The level of all sound between two frequencies in dBFS.
    float level(double from, double to) const noexcept;

    static constexpr float silence = -150;

private:
    unsigned rate_;
    std::vector<double> window_;
    std::vector<std::complex<double>> turns_, work_;
    std::vector<float> power_;
};

inline constexpr std::size_t third_octave_count = 31;
// The nominal centers of the third-octave bands from 20 Hz to 20 kHz (IEC 61260-1).
inline constexpr std::array<double, third_octave_count> third_octave_centers{20, 25, 31.5, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630,
    800, 1'000, 1'250, 1'600, 2'000, 2'500, 3'150, 4'000, 5'000, 6'300, 8'000, 10'000, 12'500, 16'000, 20'000};
// The level of each band in dBFS. Bands above half the sample rate are silent.
std::array<float, third_octave_count> third_octaves(const Spectrum&) noexcept;

} // namespace kj
