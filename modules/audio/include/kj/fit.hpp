#pragma once

#include <kj/render.hpp>
#include <kj/sample_fit.hpp>

#include <iosfwd>

namespace kj {

// What is known about an asset besides its audio: the confirmed tempo and what its file says (ADR-063). Every client
// analyzes with it, so they all get the same candidates.
SampleContext sample_context(const AudioAsset&);

// ADR-063: does an audio item fit what plays under it? Advice only. It renders the item and the base away from the
// session, compares them and never changes the project.
struct FitRequest {
    AudioRegionId region;
    std::vector<TrackId> base{}; // Empty for everything that sounds under the item
    unsigned milli_bpm{};        // Tempo of the recording to assume for this comparison, 0 for the confirmed one
};

enum class FitTempoBasis { none, proposed, requested, confirmed };
struct FitTempo {
    FitTempoBasis basis{FitTempoBasis::none};
    double bpm{}, project_bpm{};
    double confidence{};                 // Of a proposed tempo
    std::vector<SampleTempo> candidates{};
    std::optional<SamplePulse> pulse{};  // Set when the tempo of the recording moves
    std::optional<std::uint32_t> stretch{}; // That plays the recording at the project tempo, its half or its double
    std::optional<Tick> start{};         // That puts its bars on the project's bars
    bool in_time{};                      // Neither would change what is heard
    bool applied{};                      // The notes were compared at that length and start
};

struct FitReport {
    AudioRegionId region;
    AudioAssetId asset;
    TickRange ticks; // Where the item plays in the comparison
    std::uint32_t stretch{};
    int pitch{}; // Cents, as the item is now
    FitTempo tempo;
    SampleFit notes;
    std::vector<std::uint64_t> tracks; // With a pitch, in the base
    std::vector<Tick> clash_ticks;     // Start and end of each clash, in turn
    FitSound sample, base;             // To look at another shift without listening again
    std::function<double(double)> accent;
    // What applying the advice sets, for a shift. Tempo changes only follow a tempo that someone confirmed or asked for.
    struct Change {
        std::uint32_t stretch;
        int pitch;
        Tick start;
        bool operator==(const Change&) const = default;
    };
    Change change(int semitones) const;
    Change current;
    Tick at(double seconds) const; // Project tick of a moment of the comparison
    std::shared_ptr<const TempoIndex> clock;
    std::uint64_t first_frame{};
};

inline constexpr unsigned fit_max_seconds = sample_analysis_max_seconds;
FitReport fit_item(const Project&, const FitRequest&, const DeviceCatalog&, class ProcessorDomain* = nullptr, std::stop_token = {});
// The project with the item changed and everything else as it is, to hear the advice before applying it.
Project fit_preview(const Project&, AudioRegionId, const FitReport::Change&, std::span<const TrackId> base);
// The bar and beat of a clash. Singers and attacks lead the beat a little, so just before a beat counts as on it.
MusicalPosition fit_position(const MeterIndex&, Tick);
// Why the answer is what it is, in one sentence each, the most important first.
std::vector<std::pair<std::string_view, std::string>> fit_reasons(const Project&, const FitReport&);
// The JSON object documented in docs/engineering/sample-fit.md.
void write_fit(std::ostream&, const Project&, const FitReport&);

} // namespace kj
