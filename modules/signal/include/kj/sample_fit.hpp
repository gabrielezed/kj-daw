#pragma once

#include <kj/sample_analysis.hpp>

#include <functional>

// ADR-063: how well one sound sits over another, as advice. It compares notes, scales and roughness, never decides, and
// always says what it heard. Like the rest of `signal` it depends only on `foundation`.
namespace kj {

inline constexpr unsigned sample_fit_version = 1;
inline constexpr int fit_reach = 6; // Semitones each way
inline constexpr std::size_t fit_shifts = 2 * fit_reach + 1, fit_max_clashes = 64;

struct FitNote {
    double start, end;    // Seconds
    double pitch;         // MIDI, with cents
    double strength{1};   // From 0 to 1, relative to the loudest sound of its side
    std::uint64_t track{}; // Which track plays it, 0 when unknown
};
struct FitPartial {
    double hz, amplitude;
};

// One side of the comparison. Several parts can be added to it, in any order.
struct FitSound {
    std::vector<FitNote> notes;
    std::vector<std::vector<FitPartial>> spectra; // The strongest partials, `fit_spectra_per_second` times a second
    double tuning_x{}, tuning_y{};                // How far the notes lie from A4 = 440 Hz, as a sum of directions

    double tuning() const;     // Cents, from -50 to 50
    bool tuned() const;        // The notes agree on that offset
};
inline constexpr double fit_spectra_per_second = 8;

// Notes and partials of one stretch of audio that starts `at` seconds into the comparison. A clear single voice is read
// note by note, chords and layers from their spectrum. Drums and noise add nothing. Returns whether it has a pitch.
bool hear_fit(FitSound&, const SampleView&, double at, bool single_voice, std::uint64_t track, double strength, std::stop_token = {});
// The partials alone, for a mix whose notes are known from elsewhere.
void hear_fit_partials(FitSound&, const SampleView&, double at, std::stop_token = {});

struct FitClash {
    double start, end;        // Seconds
    int sample, base;         // MIDI notes as they sound, after the tuning correction
    std::uint64_t track;
    double strength;          // From 0 to 100
};
struct FitShift {
    int semitones;
    double score;     // From 0 to 100, for comparing the shifts with each other
    double clashes;   // Percent of the sample's sounding time that lies a semitone from the base
    double inside;    // Percent of the sample's notes inside a scale of the base
    double roughness; // Percent, relative to the roughest shift
};

enum class FitAnswer { fits, some_clashes, many_clashes, not_assessable };
enum class FitGap { none, sample_unpitched, base_unpitched, apart }; // Why there is no answer
struct SampleFit {
    FitAnswer answer{FitAnswer::not_assessable};
    FitGap gap{FitGap::none};
    double sample_tuning{}, base_tuning{};
    std::optional<double> cents;               // Brings the sample to the base's tuning. Unset when either is unclear.
    std::array<FitShift, fit_shifts> shifts{}; // From -6 to +6, relative to how the sample sounds now
    std::vector<int> proposals;                // Better shifts, best first, up to three. Empty when it already fits.
    bool close{};                              // The first two proposals are about as good.
    std::vector<FitClash> clashes;             // As it sounds now, in order of time
    std::size_t total_clashes{};
    std::vector<SampleScaleFit> base_scales;
};
// `accent` weighs a moment in seconds: clashes on the first beat of a bar are heard more than passing ones.
SampleFit compare_fit(const FitSound& sample, const FitSound& base, const std::function<double(double)>& accent, std::stop_token = {});
// The clashes after moving the sample by a number of semitones.
std::vector<FitClash> find_clashes(const FitSound& sample, const FitSound& base, int semitones, const std::function<double(double)>& accent,
                                   std::size_t* total = nullptr);

// ADR-110: rhythm comparison for material without pitch (hit alignment, swing and frequency-range crowding).
enum class RhythmFitAnswer { sits_well, crowded, off_groove, not_assessable };
enum class RhythmSubdivision { none, eighth, sixteenth };
enum class RhythmBand { none, low, mid, high };

struct RhythmBandCrowding {
    double low{};  // 20-200 Hz, share of sample activity overlapping base in this range
    double mid{};  // 200-2500 Hz
    double high{}; // 2500 Hz and above
};

struct RhythmFit {
    RhythmFitAnswer answer{RhythmFitAnswer::not_assessable};
    double score{};                   // 0 to 100, for comparing rhythmic candidates with each other
    double alignment{};               // 0 to 100, how tightly hits line up with the base and pulse
    RhythmSubdivision subdivision{RhythmSubdivision::none};
    std::optional<double> sample_swing{};     // 50 = straight, ~66.7 = triplet swing
    std::optional<double> base_swing{};       // 50 = straight, ~66.7 = triplet swing
    std::optional<double> swing_difference{}; // Absolute percentage-point difference when comparable
    double crowding{};                // 0 to 100, simultaneous energy in the same frequency range
    RhythmBand crowded_band{RhythmBand::none};
    RhythmBandCrowding bands{};
    std::size_t sample_hits{};
    std::size_t base_hits{};
};

// `beat_at` maps seconds from the start of the comparison window to project beats (1.0 per quarter note).
RhythmFit compare_rhythm_fit(const SampleView& sample, const SampleView& base,
                             const std::function<double(double)>& beat_at, std::stop_token = {});

} // namespace kj
