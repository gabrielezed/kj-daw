#pragma once

#include <kj/analysis.hpp>
#include <kj/fit.hpp>
#include <kj/listening.hpp>
#include <kj/phase.hpp>
#include <kj/render_limits.hpp>
#include <kj/sample_analysis.hpp>

#include <chrono>
#include <memory>
#include <string>

namespace kj {

struct RenderSource {
    std::shared_ptr<const Project> project;
    std::string session;
    std::uint64_t base_revision;
    std::string candidate; // Only for an uncommitted transaction.
    std::string checkpoint{};
};

struct RenderTrack {
    TrackId id;
    std::string name;
};

struct RenderDescription {
    std::string session, candidate;
    std::uint64_t base_revision;
    TickRange ticks;
    std::uint64_t start_frame, frames, scheduled_note_frames, over_range_samples;
    unsigned sample_rate, milli_bpm, initial_milli_bpm;
    bool variable_tempo;
    unsigned channels{1};
    std::uint64_t left_over_range{}, right_over_range{};
    std::uint64_t compensation_frames{};
    std::uint64_t effect_tail_frames{};
    bool effect_tail_truncated{};
    std::string checkpoint{};
    std::vector<RenderTrack> tracks{};
};

// ANALYSIS-001 (ADR-040): listening analyzers for an analysis job. They measure the whole render, optionally per
// bar, and optionally compare it with a second completed render of the same owner and length.
struct ListeningStemSource {
    std::uint64_t track;
    std::string name;
    std::shared_ptr<const Project> project; // A validated candidate where only this track is soloed.
};

struct ListeningRequest {
    std::vector<const ListeningAnalyzer*> analyzers;
    bool bars{};
    std::string compare_render_id{};
    std::vector<ListeningStemSource> stems{}; // Rendered one at a time over the source render's tick range.
    bool events{}; // Adds the bounded event lists of the analyzers that report them (#79).
};

// One audio asset of an immutable project revision, analyzed as recorded and without a render.
struct SampleSource {
    std::string session;
    std::uint64_t base_revision;
    AudioAssetId asset;
    AudioRegionId region{}; // Set when the job compares an item with its base.
};

// Fails when the asset is unknown or its audio is offline.
std::shared_ptr<const AudioAssetContent> available_asset(const Project&, AudioAssetId);

enum class AudioJobKind { render, analysis };
enum class AudioJobState { queued, running, completed, failed, cancelled, expired };

struct AudioJobInfo {
    std::string id;
    AudioJobKind kind;
    AudioJobState state{AudioJobState::queued};
    std::string render_id;
    std::optional<RenderDescription> render;
    std::shared_ptr<const SignalAnalysis> analysis;
    std::shared_ptr<const SignalAnalysis> right_analysis{};
    std::shared_ptr<const std::string> listening{}; // JSON from write_listening, _comparison or _stems.
    std::string_view listening_key{"listening"};      // "listening", "comparison", "stems", "table", "sample" or "fit".
    std::shared_ptr<const PhaseResult> phase{}; // MIX-013 track phase analysis.
    bool phase_job{};
    std::uint64_t phase_revision{};
    unsigned progress_permille{}; // 0 to 1000 while a job runs and when it finishes.
    std::string compare_render_id{};
    std::optional<SampleSource> sample{}; // Set instead of `render` when the job analyzes an asset.
    std::string error;         // Stable code, empty unless the job failed.
    std::string error_message; // Reason for people and agents, never a file path.
    std::string error_limit, error_actual, error_maximum; // Set when a render budget refused the job.
    std::optional<RenderLimitError::Fit> error_fits{};    // The longest range that the budget admits.
    unsigned requested_bins{};
    std::uint64_t queue_us{}, run_us{};
};

// No room for another job. Finished jobs count as kept until they are released or expire.
struct AudioBusy {
    std::size_t active{}, kept{}; // Of every client. Active jobs run or wait.
};

class AudioJobs {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::size_t active_limit = 4;
    static constexpr std::size_t entry_limit = 12;
    static constexpr std::uint64_t pcm_limit = 96 * 1024 * 1024;
    static constexpr auto lifetime = std::chrono::minutes(2);
    static constexpr auto table_lifetime = std::chrono::minutes(15); // A whole song may take longer to measure.
    static constexpr auto expiry_notice = std::chrono::seconds(30);

    explicit AudioJobs(const DeviceCatalog&);
    ~AudioJobs();
    AudioJobs(const AudioJobs&) = delete;
    AudioJobs& operator=(const AudioJobs&) = delete;

    void check_capacity() const;
    AudioJobInfo submit_render(std::string owner, std::string id, RenderSource source, RenderConfig config);
    AudioJobInfo submit_analysis(std::string owner, std::string id, std::string render_id, AnalysisConfig config,
                                 ListeningRequest listening = {});
    // Measures tracks by sections in one streamed render of the source, without a prior render job.
    AudioJobInfo submit_table(std::string owner, std::string id, RenderSource source, RenderConfig config,
                              ListeningTableRequest request);
    // Analyzes an asset over a frame range, or the whole asset, without a prior render job.
    AudioJobInfo submit_sample(std::string owner, std::string id, const Project&, SampleSource source,
                               std::optional<FrameRange> range, std::optional<SamplePage> phrases = {},
                               std::optional<SamplePage> cuts = {});
    // Compares an audio item with what plays under it (ADR-063).
    AudioJobInfo submit_fit(std::string owner, std::string id, std::shared_ptr<const Project>, SampleSource source,
                            FitRequest request, ProcessorDomain* domain);
    // Compares several recordings at one place, rendering the base once (ADR-110).
    AudioJobInfo submit_fit_candidates(std::string owner, std::string id, std::shared_ptr<const Project>, SampleSource source,
                                       FitCandidatesRequest request, ProcessorDomain* domain);
    // MIX-013 (ADR-153): phase analysis of chosen tracks over a tick range. Reads the recordings without a render.
    AudioJobInfo submit_phase(std::string owner, std::string id, std::shared_ptr<const Project>, PhaseRequest request);
    // The immutable project a completed render of this owner was made from, to derive stem candidates.
    std::shared_ptr<const Project> render_project(const std::string& owner, const std::string& render_id) const;
    AudioJobInfo status(const std::string& owner, const std::string& id, AudioJobKind kind) const;
    std::vector<AudioJobInfo> list(const std::string& owner, AudioJobKind kind) const;
    AudioJobInfo cancel(const std::string& owner, const std::string& id, AudioJobKind kind);
    void release(const std::string& owner, const std::string& id, AudioJobKind kind);
    void discard(const std::string& owner);
    void clear();
    bool idle() const;
    void sweep(Clock::time_point now = Clock::now());

private:
    struct Impl;
    const DeviceCatalog& devices_;
    std::unique_ptr<Impl> impl_;
};

} // namespace kj
