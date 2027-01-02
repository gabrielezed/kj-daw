#pragma once

#include <kj/sample_pair.hpp>

#include <cstddef>
#include <functional>
#include <span>
#include <stop_token>
#include <vector>

// ADR-153: phase analysis of recordings placed on one timeline. It depends only on `foundation` (through the signal
// headers). Never call it from the audio thread.
namespace kj {

inline constexpr unsigned sample_phase_version = 2;
inline constexpr std::size_t sample_phase_max_curve_windows = 1024;
inline constexpr std::size_t sample_phase_min_curve_windows = 4;
inline constexpr double sample_phase_min_coherence = 0.3;
inline constexpr double sample_phase_band_energy_fraction = 1e-7;
inline constexpr double sample_phase_energy_floor = 1e-12; // Normalized mean power; below this a band has no energy.
inline constexpr double sample_phase_db_floor = -120.0;

// One piece of a mono-summed placed signal on a common frame timeline. Pieces of one signal are sorted, non-overlapping
// and share a sample rate.
struct PhasePiece {
    std::span<const float> interleaved;
    unsigned channels{1};
    std::uint64_t source{}; // Source frame at timeline frame `start`.
    std::uint64_t start{}, length{}; // Half-open timeline frames [start, start + length).
};

struct PlacedSignal {
    std::vector<PhasePiece> pieces;
    bool inverted{}; // The track's polarity switch including parents (ADR-092, ADR-091).
    bool stereo() const noexcept;
};

struct PhaseBand {
    double low{}, high{}; // Hz, half-open; high is clamped to half the sample rate.
    bool assessable{};
    double now_db{sample_phase_db_floor}; // Mean level of A+B relative to the power sum, as heard now.
    double now_min_db{sample_phase_db_floor}; // Deepest narrow bin inside the band.
    double corrected_db{sample_phase_db_floor}; // After the suggested polarity and time correction.
    double corrected_min_db{sample_phase_db_floor};
    double coherence{}; // Weighted mean coherence of the band with the delay removed.
};

struct PhaseCurve {
    std::vector<PhaseBand> bands; // The 31 third-octave bands from 20 Hz to 20 kHz.
    std::size_t windows{};
    double window_seconds{};
    double resolution_hz{};
    bool coherence_available{};
};

// The mean level of A+B relative to the power sum in one third-octave band, without curve details. Computed for
// every measurement so the summary can show how much sound a pair actually loses.
struct PhaseBandLevel {
    double low{}, high{};
    bool assessable{};
    double now_db{sample_phase_db_floor};
    double corrected_db{sample_phase_db_floor};
    double coherence{};
    bool operator==(const PhaseBandLevel&) const = default;
};

struct PhaseSummary {
    double delay_frames{}; // The same sound is this much later in the second signal on the placed timeline.
    bool inverted{}; // As recorded: the raw samples of the second signal are opposite to the first.
    bool heard_inverted{}; // Including both signals' polarity switches.
    double strength{}, clarity{};
    bool clear{};
    std::size_t windows{};
    bool first_stereo_cancels{}, second_stereo_cancels{};
    std::vector<PhaseBandLevel> bands; // The 31 third-octave bands, always present.
    // Energy-weighted mean level of A+B over the assessable bands, relative to the power sum. Lower means more loss.
    double sum_db{sample_phase_db_floor};
    bool has_sum{};
};

// Intervals are half-open timeline frame ranges in ascending order, relative to the common timeline origin.
// For one interval of at least a window the windows match compare_samples on the same span, so the delay, polarity,
// strength and clarity are those of relations.measure. Shorter intervals are zero padded outside their bounds.
PhaseSummary measure_phase_summary(const PlacedSignal& first, const PlacedSignal& second, unsigned rate,
                                   std::span<const FrameRange> intervals, std::stop_token stop = {});

// The curve uses windows aligned to the measured delay so coherence is not lost when the microphones are far apart.
// `first` and `second` are the same placed signals used for `summary`.
PhaseCurve measure_phase_curve(const PlacedSignal& first, const PlacedSignal& second, unsigned rate,
                               std::span<const FrameRange> intervals, const PhaseSummary& summary,
                               std::stop_token stop = {}, const std::function<void(double)>& progress = {});

// One pair to summarize from a set of signals. The set is transformed once per window position and shared by pairs.
struct PhasePairPlan {
    std::size_t first{}, second{};
    std::vector<FrameRange> intervals;
};

std::vector<PhaseSummary> measure_phase_summaries(std::span<const PlacedSignal> signals, unsigned rate,
                                                  std::span<const PhasePairPlan> pairs, std::stop_token stop = {},
                                                  const std::function<void(double)>& progress = {});

} // namespace kj
