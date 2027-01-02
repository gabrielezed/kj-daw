#pragma once

#include <kj/render.hpp>
#include <kj/sample_phase.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <iosfwd>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// MIX-013 (ADR-153): phase analysis of tracks over a tick range, above the signal measurement. It reads the recordings
// as they are placed: before item gain, take gain, faders, pans and effects; track polarity switches are applied as heard.
// Channels of a stereo recording are summed to mono, and a recording whose sides cancel that way is marked, not judged.
namespace kj {

inline constexpr std::size_t phase_max_tracks = 64, phase_max_curves = 64, phase_max_measurements = 1024;
// A clear pair is offered as needing correction when its measured sum level is at least this much below the power sum,
// or when its heard polarity is opposite.
inline constexpr double phase_loss_threshold_db = -1.0;

enum class PhaseReason : unsigned char {
    muted,
    stretched,
    pitched,
    reversed,
    overlapping,
    offline,
    no_audio,
    single_sided,
    sample_rate,
    stereo_cancel,
    time_limit
};

inline constexpr std::array<std::string_view, 11> phase_reason_names{
    "muted", "stretched", "pitched", "reversed", "overlapping", "offline",
    "no_audio", "single_sided", "sample_rate", "stereo_cancel", "time_limit"};

constexpr std::string_view name_of(PhaseReason reason) noexcept {
    return phase_reason_names[static_cast<std::size_t>(reason)];
}

struct PhaseOmission {
    PhaseReason reason{};
    Tick start{}, end{}; // Clipped to the requested range.
    bool operator==(const PhaseOmission&) const = default;
};

struct PhaseRequest {
    std::vector<TrackId> tracks; // Pair order follows this list.
    TrackId reference{};         // Optional; when set it must be one of the tracks.
    TickRange range{};
    std::uint64_t revision{};
    // Pairs for which the frequency curve is wanted, in either order.
    std::vector<std::pair<TrackId, TrackId>> curves{};
};

struct PhaseMeasurement {
    AudioAssetId from{}, to{}; // Active recordings of the two tracks
    unsigned rate{};
    std::int64_t shift{}; // Frames that `to`'s file starts later in the project than `from`'s file.
    std::vector<TickRange> covered; // Tick ranges where this pair of recordings plays together.
    std::vector<FrameRange> spans; // The same in timeline frames relative to the range start at `rate`.
    std::uint64_t covered_frames{};
    // Positive delay means that the sound is later in the second recording, as in ADR-093.
    double heard_delay_frames{};
    std::int64_t heard_delay_us{};
    double recorded_delay_frames{};
    std::int64_t recorded_delay_us{}; // The same as relations.measure stores for this span and shift.
    bool inverted{}; // As recorded
    bool heard_inverted{}; // Including the polarity switches of both tracks and their parents
    double strength{}, clarity{}; // As in compare_samples
    bool clear{}; // As in PairMeasurement::clear()
    std::size_t windows{}; // Correlation windows used
    bool stereo_cancels{}; // One recording's channels cancel when summed to mono
    // Energy-weighted measured sum level over assessable bands, relative to the power sum. Lower means more loss.
    double sum_level_db{sample_phase_db_floor};
    bool has_level{};
    std::vector<PhaseBandLevel> bands; // All 31 bands, even when a detailed curve was not requested.
    bool curve_requested{};
    PhaseCurve curve{};
};

struct PhasePairResult {
    TrackId from{}, to{};
    std::vector<PhaseMeasurement> measurements; // Never averages different takes or placements
    std::vector<PhaseOmission> omitted{}; // Parts of the requested range this pair cannot judge, with reasons
};

struct PhaseTrackResult {
    TrackId id{};
    std::string name;
    bool inverted{}; // As heard, including parents
    bool stereo{};
    bool stereo_cancels{};
    std::vector<PhaseOmission> omitted{};
};

struct PhaseResult {
    unsigned algorithm_version{sample_phase_version};
    std::uint64_t revision{};
    TickRange range{}; // Requested
    TickRange analysed_range{}; // After the ten-minute limit
    bool limited{};
    unsigned max_seconds{sample_analysis_max_seconds};
    std::string levels{"recorded"};
    std::string channels{"mono-sum"};
    std::vector<PhaseOmission> omitted{}; // Global omissions, such as time_limit
    std::vector<PhaseTrackResult> tracks{};
    std::vector<PhasePairResult> pairs{};
};

void validate_phase_request(const Project&, const PhaseRequest&);
PhaseResult analyze_phase(const Project&, const PhaseRequest&, std::stop_token stop = {},
                          const std::function<void(double)>& progress = {});
// The energy-weighted measured sum level over assessable bands for one reliable measurement. Null when the
// measurement is not clear or has no assessable band.
std::optional<double> phase_worst_level_db(const PhaseMeasurement&);
std::optional<double> phase_pair_worst_level_db(const PhasePairResult&);
bool phase_measurement_needs_correction(const PhaseMeasurement&);
bool phase_pair_needs_correction(const PhasePairResult&);
// True when an edit touched the analyzed tracks, their ancestors, their recordings or the tempo map. Edits elsewhere
// and Solo leave the result current.
bool phase_result_stale(const Project& current, const Project& analysed, const PhaseResult&);
// The JSON result shared by the headless command, the live gateway and MCP. Pairs are sorted worst first.
void write_phase_result(std::ostream&, const PhaseResult&);

} // namespace kj
