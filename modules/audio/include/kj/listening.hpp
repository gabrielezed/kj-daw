#pragma once

#include <kj/analysis.hpp>

#include <iosfwd>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace kj {

// ANALYSIS-001 (ADR-040): versioned listening analyzers over an immutable render. Generic code runs them by
// ID through this table and never names one. Values are flat named measures, so results compare field by field.
struct Measure {
    std::string name;
    std::optional<double> value; // Null when undefined, for example the loudness of silence.
};

struct MeasureInfo {
    std::string_view name, unit, description;
};

struct ListeningAnalyzer {
    std::string_view id;
    unsigned version;
    std::string_view description;
    std::span<const MeasureInfo> measures;
    bool needs_stereo;
    // Precomputes whatever every range shares, off the real-time thread, honoring the stop token.
    std::shared_ptr<const void> (*prepare)(const OfflineAudio&, std::stop_token);
    // Measures one half-open frame range of the prepared render; `whole` is the full render.
    std::vector<Measure> (*measure)(const void* prepared, const OfflineAudio&, FrameRange, bool whole);
};

std::span<const ListeningAnalyzer> listening_analyzers();
const ListeningAnalyzer& listening_analyzer(std::string_view id);

inline constexpr std::size_t listening_max_segments = 512;
inline constexpr std::size_t listening_max_analyzers = 8;

struct ListeningSegment {
    FrameRange frames;
    std::int64_t start_tick, end_tick, bar; // bar is 0 when the segment is not a bar.
};

// One segment per bar of a rendered signal, numbered from 1 as the meter map counts them. A partial first or
// last bar is kept; the effect tail beyond the tick range is not a bar.
std::vector<ListeningSegment> listening_bars(std::span<const TempoPoint>, std::span<const MeterPoint>, const ReferenceSignal&);
inline std::vector<ListeningSegment> listening_bars(const Project& project, const ReferenceSignal& signal) {
    return listening_bars(project.tempos, project.meters, signal);
}

struct ListeningResult {
    std::vector<std::string_view> analyzers;
    std::vector<Measure> whole;
    std::vector<std::vector<Measure>> segments;
};

// Parses "all" or a comma-separated list of analyzer IDs.
std::vector<const ListeningAnalyzer*> parse_listening_analyzers(std::string_view list);
ListeningResult listen(const OfflineAudio&, std::span<const ListeningAnalyzer* const>,
                       std::span<const ListeningSegment>, std::stop_token = {});
// Writes {"analyzers":[{id,version}],"whole":{measure:value},"segments":[{bar,startTick,endTick,startFrame,endFrame,measures}]}.
void write_listening(std::ostream&, const ListeningResult&, std::span<const ListeningSegment>);
// Writes the A/B comparison: both results and per-measure deltas (b - a); segment deltas only when both
// results have the same segments.
void write_listening_comparison(std::ostream&, const ListeningResult& a, std::span<const ListeningSegment>,
                                const ListeningResult& b, std::span<const ListeningSegment>);
inline constexpr std::size_t listening_max_stems = 8;

struct ListeningStem {
    std::uint64_t track;
    std::string name;
    ListeningResult result;
};

// Writes {"mix":<result>,"stems":[{track,name,listening,contributionDb}],"pairs":[{a,b,balanceDb}]}. A stem's
// contribution is its band level minus the mix's; a pair's balance is a's band level minus b's. Both need `bands`.
void write_listening_stems(std::ostream&, const ListeningResult& mix, std::span<const ListeningStem>,
                           std::span<const ListeningSegment>);
// Discovery: every analyzer with its version, description and measures.
void write_listening_analyzers(std::ostream&);

} // namespace kj
