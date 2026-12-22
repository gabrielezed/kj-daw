#pragma once

#include <kj/analysis.hpp>
#include <kj/timing.hpp>

#include <complex>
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

// Consumes interleaved PCM16 in order, in chunks of any size, and keeps only compact per-block or per-frame data,
// so a render of any length can stream through it.
class ListeningAccumulator {
public:
    virtual ~ListeningAccumulator() = default;
    virtual void feed(std::span<const std::int16_t> interleaved) = 0;
    virtual std::shared_ptr<const void> finish() = 0;
};

struct ListeningAnalyzer {
    std::string_view id;
    unsigned version;
    std::string_view description;
    std::span<const MeasureInfo> measures;
    bool needs_stereo;
    // Starts an accumulator for a render of this rate and channel count, off the real-time thread.
    std::unique_ptr<ListeningAccumulator> (*begin)(unsigned rate, unsigned channels);
    // Measures one half-open frame range of the finished data; `total` is the render's frame count.
    std::vector<Measure> (*measure)(const void* prepared, FrameRange, std::uint64_t total);
    // Optional: returns event frames in [range.start, range.end) from the start of the render.
    // Null for analyzers that only produce summary measures.
    std::vector<std::uint64_t> (*events)(const void* prepared, FrameRange, std::uint64_t total) = nullptr;
};

// In-place transform for analyzers. The size must be a power of two.
void listening_fft(std::vector<std::complex<double>>&);

std::span<const ListeningAnalyzer> listening_analyzers();
const ListeningAnalyzer& listening_analyzer(std::string_view id);

inline constexpr std::size_t listening_max_segments = 512;
inline constexpr std::size_t listening_max_analyzers = 8;
inline constexpr std::size_t listening_max_events = 4096;

struct AnalyzerEvents {
    std::string_view analyzer;
    std::vector<std::uint64_t> frames; // Render-relative frames from render start, capped at listening_max_events.
    std::size_t total{};               // Total events detected before capping.
    bool truncated{};                  // True when total > frames.size().
};

struct ListeningEventTiming {
    const TempoIndex* tempo{};
    std::uint64_t start_frame{};
};

struct ListeningSegment {
    FrameRange frames;
    std::int64_t start_tick, end_tick, bar; // bar is 0 when the segment is not a bar.
};

// One segment per bar of a rendered signal, numbered from 1 as the meter map counts them. A partial first or
// last bar is kept; the effect tail beyond the tick range is not a bar.
std::vector<ListeningSegment> listening_bars(std::span<const TempoPoint>, std::span<const MeterPoint>, const ReferenceSignal&);
std::vector<ListeningSegment> listening_bars(std::span<const TempoPoint>, std::span<const MeterPoint>, TickRange,
                                            std::uint64_t start_frame, std::uint64_t frames, unsigned rate);
inline std::vector<ListeningSegment> listening_bars(const Project& project, const ReferenceSignal& signal) {
    return listening_bars(project.tempos, project.meters, signal);
}

struct ListeningResult {
    std::vector<std::string_view> analyzers;
    std::vector<Measure> whole;
    std::vector<std::vector<Measure>> segments;
    std::vector<AnalyzerEvents> events; // Populated only for analyzers declaring an events callback.
};

// Runs analyzers over PCM fed in order, for renders too long to retain. finish() may be called once.
class ListeningStream {
public:
    ListeningStream(std::span<const ListeningAnalyzer* const>, unsigned rate, unsigned channels);
    ~ListeningStream();
    void feed(std::span<const std::int16_t> interleaved);
    std::uint64_t frames() const noexcept { return frames_; }
    ListeningResult finish(std::span<const ListeningSegment>);

private:
    std::vector<const ListeningAnalyzer*> analyzers_;
    std::vector<std::unique_ptr<ListeningAccumulator>> accumulators_;
    unsigned channels_;
    std::uint64_t frames_{};
};

struct StreamedListening {
    unsigned sample_rate;
    TickRange ticks;
    std::uint64_t start_frame, frames;
    std::vector<ListeningSegment> segments;
    ListeningResult result;
};

// Streams a production-stereo render block by block into the analyzers without retaining its PCM, so the
// local export length limit applies instead of the retained 120-second cap.
StreamedListening listen_production(const Project&, RenderConfig, const DeviceCatalog&,
                                    std::span<const ListeningAnalyzer* const>, bool bars, std::stop_token = {});

// Parses "all" or a comma-separated list of analyzer IDs.
std::vector<const ListeningAnalyzer*> parse_listening_analyzers(std::string_view list);
ListeningResult listen(const OfflineAudio&, std::span<const ListeningAnalyzer* const>,
                       std::span<const ListeningSegment>, std::stop_token = {});
// Writes {"analyzers":[{id,version}],"whole":{measure:value},"segments":[{bar,startTick,endTick,startFrame,endFrame,measures}]}.
// When events is non-null, appends "events":{analyzer:{total,truncated,items:[{frame,tick}]}}.
void write_listening(std::ostream&, const ListeningResult&, std::span<const ListeningSegment>,
                     const ListeningEventTiming* events = nullptr);
// Writes the A/B comparison: both results and per-measure deltas (b - a); segment deltas only when both
// results have the same segments.
void write_listening_comparison(std::ostream&, const ListeningResult& a, std::span<const ListeningSegment>,
                                const ListeningResult& b, std::span<const ListeningSegment>,
                                const ListeningEventTiming* a_events = nullptr,
                                const ListeningEventTiming* b_events = nullptr);
inline constexpr std::size_t listening_max_stems = 8;

struct ListeningStem {
    std::uint64_t track;
    std::string name;
    ListeningResult result;
};

// Writes {"mix":<result>,"stems":[{track,name,listening,contributionDb}],"pairs":[{a,b,balanceDb}]}. A stem's
// contribution is its band level minus the mix's; a pair's balance is a's band level minus b's. Both need `bands`.
void write_listening_stems(std::ostream&, const ListeningResult& mix, std::span<const ListeningStem>,
                           std::span<const ListeningSegment>, const ListeningEventTiming* events = nullptr);
// Discovery: every analyzer with its version, description and measures.
void write_listening_analyzers(std::ostream&);

} // namespace kj
