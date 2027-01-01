#pragma once

#include <kj/disk_playback.hpp>
#include <kj/device_load.hpp>
#include <kj/frame_range.hpp>
#include <kj/mix_execution.hpp>
#include <kj/project.hpp>
#include <kj/processor_domain.hpp>
#include <kj/render_limits.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <utility>
#include <vector>

namespace kj {

inline constexpr std::size_t playback_max_tracks = 8192;
inline constexpr std::size_t playback_max_occurrences = 262'144;
inline constexpr std::size_t playback_max_simultaneous = 64;
inline constexpr std::size_t playback_block = 256;
inline constexpr std::size_t playback_max_effect_lanes = 64;
inline constexpr std::size_t playback_max_processor_tracks = 64;
// Reported effect tails beyond this bound do not extend the arrangement.
// A WAV export follows an audible tail further (ADR-070).
inline constexpr unsigned playback_effect_tail_seconds = 10;
// Plug-in delay compensation bounds (ADR-031). The total path delay and the summed length of
// all compensation delay lines in one mix are rejected above these limits.
inline constexpr std::uint64_t playback_max_compensation_frames = 65'536;
inline constexpr std::uint64_t playback_max_compensation_line_frames = 2'097'152;
// ADR-031: live delay rings of active, pending and retiring graphs share one budget.
inline constexpr std::uint64_t playback_compensation_pool_bytes = 48ULL * 1024 * 1024;

struct PlaybackVoice {
    std::uint64_t begin, end, tail_end;
    PreparedNote note;
    std::uint16_t channel{};
    float mono_scale{1};
};

// Shared across live graph replacements, never persisted.
struct LiveHealth {
    static_assert(std::atomic<ProcessorFault>::is_always_lock_free && std::atomic<bool>::is_always_lock_free &&
                  std::atomic<std::uint64_t>::is_always_lock_free);
    std::atomic<ProcessorFault> fault{};
    std::atomic<std::uint64_t> faults{}, underruns{};
    void latch(ProcessorFault reason) noexcept {
        auto expected = ProcessorFault::none;
        if (reason != ProcessorFault::none && fault.compare_exchange_strong(expected, reason)) ++faults;
    }
};

struct ProcessorLane;
struct MixWorkspace;

// A live slot keeps its terminal state across schedule replacement. Offline and
// audition plans do not borrow live health or influence its counters.
struct ProcessorBinding {
    std::uint64_t owner{};
    SlotId slot{};
    std::string type;
    std::shared_ptr<LiveHealth> health;
    ProcessorTiming timing{};
    std::uint64_t generation{};
    // A running lane that already matches the project. The new schedule adopts it
    // instead of starting another device.
    std::shared_ptr<ProcessorLane> lane{};
    // The audio that the running lane has now, when it took other audio after it was made (ADR-096).
    std::optional<std::vector<std::shared_ptr<const void>>> audio{};
};
// Shared by retained instruments and inserts. Only live schedules attach health.
// Successive live schedules may own the same lane. One callback renders one schedule
// at a time, so a lane never has two consumers, and the last schedule retires it.
struct ProcessorLane : ProcessorLease {
    // How this device reads automation (ADR-053). Fixed when the lane is created.
    struct AutomationRange { std::string parameter; ParameterScale scale; double minimum, maximum; };
    std::vector<AutomationRange> automation_ranges{}; // Only parameters with a scale.
    unsigned schema{};
    int (*migrate_automation)(const DeviceState&, std::string_view, int){};
    std::string_view (*migrate_parameter)(const DeviceState&, std::string_view){};
    // The parameter that a lane written against `written` drives now.
    std::string_view parameter_of(const DeviceState& written, std::string_view parameter) const {
        return written.schema != schema && migrate_parameter ? migrate_parameter(written, parameter) : parameter;
    }
    std::uint64_t owner{};
    SlotId slot{}; // Zero is the track instrument.
    std::shared_ptr<LiveHealth> monitor;
    std::vector<std::shared_ptr<const void>> audio{}; // The bound audio that the device was made with.
    std::vector<std::string> timed_parameters{}; // Of a provider that takes points, in descriptor order (ADR-066).
    std::int64_t tail{};
    std::uint64_t reported_underruns{};
    std::atomic<std::uint64_t> version{};
    std::atomic<bool> consuming{};
    bool startup_failed{};
    bool block_muted{}; // single audio consumer, sampled before automation
    void begin_block() noexcept {
        if (!monitor) return;
        consuming.store(true);
        block_muted = monitor->fault.load() != ProcessorFault::none;
    }
    void end_block() noexcept {
        if (monitor) consuming.store(false);
    }
    void observe() noexcept {
        if (!monitor) return;
        const auto status = instance->health();
        if (status.underruns > reported_underruns) {
            monitor->underruns.fetch_add(status.underruns - reported_underruns);
            reported_underruns = status.underruns;
        }
        monitor->latch(status.fault);
    }
    // Only the owner calls this on an already muted lane. Keep timing and
    // affinity immutable, even while the callback is skipping the device.
    bool exchange_muted(ProcessorLease& replacement) noexcept {
        if (!monitor || monitor->fault.load() == ProcessorFault::none || consuming.load()) return false;
        instance.swap(replacement.instance);
        std::swap(active, replacement.active);
        std::swap(domain, replacement.domain);
        replacement.affinity = affinity;
        reported_underruns = 0;
        ++version;
        return true;
    }
    unsigned latency{};
    std::uint64_t next{~std::uint64_t{}};
    std::uint64_t primed_version{};
    std::uint64_t primed_events{};       // The schedule whose control values or notes the device last received.
    bool note_input{};
    std::bitset<130> sent_controls{};    // Controls the device has received since it started.
    // ADR-065, ADR-123: the notes an instrument that keeps them holds, under numbers that outlive one schedule. Audio thread only.
    struct HeldNote { std::uint64_t token, occurrence, begin; unsigned pitch, velocity; };
    bool in_place{};
    bool keeps_notes{};
    std::chrono::microseconds startup{}; // How long the device took to start (ADR-123).
    std::array<HeldNote, playback_max_simultaneous> held{};
    std::size_t held_count{};
    std::uint64_t tokens{};
};
// The schedule of one retained instrument. Events change with every note edit, the lane does not.
struct ProcessorTrack {
    struct Event { std::uint64_t frame; ProcessorEvent message; std::uint64_t until{}; }; // `until` ends a note that starts here.
    std::shared_ptr<ProcessorLane> lane;
    std::vector<Event> events;
    std::uint64_t serial{}; // Distinguishes this schedule from the ones the device played before.
    std::uint16_t channel{};
    // Positions in `events` of the values of each MIDI control, so that playback can start anywhere with the right ones.
    struct Control { unsigned id; std::vector<std::uint32_t> events; };
    std::vector<Control> controls{};
};
// The notes of one track for the effects that they play (ADR-089), whatever its instrument, mute or solo is.
struct NoteFeed {
    // An effect that starts in the middle first gets at least this many earlier events, and the notes held before those.
    static constexpr std::size_t history = 64, held = 64;
    TrackId track;
    std::vector<ProcessorTrack::Event> events;
    std::vector<std::vector<std::uint32_t>> sounding{}; // Positions of the notes held at every `history`-th event.
    std::uint64_t serial{};
};
struct MusicalBoundary {
    std::uint64_t frame;
    unsigned tempo;
    Meter meter;
};

struct PreparedRegion {
    std::shared_ptr<const AudioAssetContent> content;
    std::uint64_t begin, end;
    std::uint16_t channel;
    std::uint64_t offset{}, frames{};
    std::uint64_t fade_in{}, fade_out{}; // Played frames from each end, equal-power.
    float gain{1.0f};                    // Item gain; zero when the item is muted.
    bool reversed{};
    // Audio prepared for a stretched or repitched region. The window then covers these samples instead of the asset's.
    std::shared_ptr<const std::vector<float>> prepared{};
    AudioRegionId id{};
    float take_gain{1.0f}; // Part of `gain`.
    bool muted{};
    std::uint64_t origin{}; // The frame where the window starts. Before `begin` in the later pieces of a cut item.
    std::shared_ptr<DiskStream> stream{}; // Of a recording on the disk, once a DiskReader follows the plan.
};

// A channel that plays inputs of the audio device (ADR-101).
struct LiveInput {
    std::uint16_t channel{};
    unsigned first{}, channels{1}; // Among the inputs of the block, from zero.
};

struct PlaybackPlan {
    unsigned rate;
    TempoIndex timing;
    Tick length;
    std::uint64_t frames;
    std::vector<PlaybackVoice> voices;
    std::vector<std::uint64_t> subtree_end;
    std::vector<TrackId> tracks;
    std::vector<TrackId> unavailable{};
    std::string historical_type{}, default_type{};
    float historical_scale{1};
    struct ExternalPart { TrackId id; ProcessorTrack sequence; std::uint64_t fingerprint{}; };
    std::vector<ExternalPart> external{};
    std::vector<ProcessorTrack> processors{};
    std::vector<MusicalBoundary> boundaries{};
    bool looping{};
    std::uint64_t clock_tempo_signature{};
    std::size_t processor_notes{}, control_events{};
    std::vector<const EffectProvider*> effects{};
    // Live schedules run the effects of a bypassed chain too, so that its switch neither restarts nor clicks (ADR-104).
    // Renders leave them out.
    bool runs_bypassed{};
    std::vector<PreparedRegion> regions{};
    std::vector<std::shared_ptr<ProcessorLane>> effect_lanes{};
    std::vector<NoteFeed> note_feeds{};
    // Arrangement extension for effect tails: the longest track, group and master path of summed
    // serial insert tails, capped at playback_effect_tail_seconds. True when a reported tail was
    // unknown or a path exceeded the cap.
    std::uint64_t effect_tail{};
    bool effect_tail_truncated{};
    std::vector<std::uint16_t> effect_channels{};
    std::vector<std::uint16_t> stereo_channels{}; // Channels with stereo notes or live inputs, ascending.
    std::vector<LiveInput> inputs{};              // Only of a monitoring plan.
    std::shared_ptr<DiskSchedule> disk{};         // What a DiskReader keeps ready for the audio thread.
};

// Lock-free single-producer, single-consumer copy of a stereo sound.
// The audio callback writes and drops audio when full. The message thread reads.
struct AudioTap {
    static constexpr std::size_t capacity = std::size_t{1} << 15;
    std::array<float, capacity> left{}, right{};
    std::atomic<std::size_t> head{}, tail{};
    void write(std::span<const float> l, std::span<const float> r) noexcept;
    std::size_t read(std::span<float> l, std::span<float> r) noexcept;
    void clear() noexcept { tail.store(head.load()); }
};
// What an open effect editor hears besides the readings and signals of its effect.
struct EffectTap : AudioTap { // The input of one processor insert.
    std::atomic<std::uint64_t> slot{}; // Slot IDs are unique within a project. Zero disables the tap.
    // ADR-072: another channel after its fader, to compare. Zero disables it.
    std::atomic<std::uint64_t> channel{};
    AudioTap other;
};

struct EffectStage {
    StereoKernel kernel{};
    ProcessorLane* lane{};
    // ADR-031: frames of compensated delay ahead of this stage. Its musical context trails the
    // mix frame by this amount.
    std::uint64_t upstream{};
    std::size_t key{~std::size_t{}}; // Index in MixPlan::keys, or none.
    std::size_t notes{~std::size_t{}}; // Index in PlaybackPlan::note_feeds, or none.
    SlotId slot{};
    LoadMeter* load{}; // One of MixPlan::loads, or none.
};

struct StereoLevel { float left{}, right{}; };

// A fixed stereo delay on one mix edge. Storage is allocated when the mix is prepared.
// Reset is constant time: samples written before it are never read, because the line
// outputs silence until it has been refilled with delay frames.
struct DelayLine {
    std::uint64_t delay{};
    std::vector<float> left{}, right{};
    std::size_t position{};
    std::uint64_t filled{};
    void reset() noexcept { position = 0; filled = 0; }
    void process(std::span<float> l, std::span<float> r) noexcept;
};

// Mutable delay state shared by the publications of one compensation layout.
// Only the audio callback (or a single offline consumer) processes it.
class CompensationPool {
public:
    explicit CompensationPool(std::uint64_t capacity) noexcept : limit(capacity) {}
    bool reserve(std::uint64_t bytes) noexcept {
        auto used = in_use.load(std::memory_order_relaxed);
        do {
            if (bytes > limit - used) return false;
        } while (!in_use.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed));
        return true;
    }
    void release(std::uint64_t bytes) noexcept { in_use.fetch_sub(bytes, std::memory_order_relaxed); }
    std::uint64_t used() const noexcept { return in_use.load(std::memory_order_relaxed); }
    std::uint64_t capacity() const noexcept { return limit; }

private:
    std::uint64_t limit;
    std::atomic<std::uint64_t> in_use{};
};
// The process-wide pool for live playback. Offline jobs are charged by job admission instead.
CompensationPool& live_compensation_pool() noexcept;

struct Compensation {
    std::vector<DelayLine> lines;
    CompensationPool* pool{};
    std::uint64_t reserved{}; // Bytes held in pool until the graph is destroyed.
    Compensation() = default;
    Compensation(const Compensation&) = delete;
    Compensation& operator=(const Compensation&) = delete;
    ~Compensation() { if (pool) pool->release(reserved); }
    void reset() noexcept { for (auto& line : lines) line.reset(); }
};

inline constexpr std::size_t no_delay_line = ~std::size_t{};

// AUTO-001: one automation lane resolved to mix frames. Straight or curved between points, held outside.
struct AutomationCurve {
    std::vector<std::uint64_t> frames;
    std::vector<float> values;
    std::vector<std::int8_t> bends{}; // Curve of the segment after each point; empty when all are straight.
    bool empty() const noexcept { return frames.empty(); }
    float at(std::uint64_t frame) const noexcept;
};

// A processor insert parameter driven by automation. Delivered once per mix block at the
// arrangement position the stage hears.
struct ParameterAutomation {
    ProcessorLane* lane{};
    std::string parameter;
    AutomationCurve curve; // Positions 0 to 1 along the parameter's scale.
    std::uint64_t upstream{}, ahead{};
    ParameterScale scale{};
    double minimum{}, maximum{1};
    mutable float delivered{-1}; // Position
    mutable std::uint64_t version{};
    unsigned index{}; // Of the parameter, when the device takes points.
};

// ADR-076: how much of a track's signal a send takes after the fader and before it. One of the two is zero, except
// while a ramp moves the send from one side to the other.
struct SendLevel { float post{}, pre{}; };

struct SendRoute {
    SendId id;
    std::size_t group{max_groups};
    SendLevel level{};
    int gain{};
    bool pre{}, enabled{true};
    std::uint64_t delay{}; // Compensation after the send's level.
    std::size_t line{no_delay_line};
};

inline constexpr std::size_t no_channel = ~std::size_t{};

// ADR-104: the switch of a whole chain. The dry signal waits as long as the chain takes, so nothing else moves in time.
struct ChainSwitch {
    bool bypass{};
    std::size_t line{no_delay_line};
};

struct ChannelRoute {
    std::size_t output{max_groups};
    std::size_t parent{no_channel}; // The channel that this one plays into, instead of `output` (ADR-091).
    std::size_t folder{no_channel}; // Where the children of this channel are summed.
    std::vector<SendRoute> sends{}; // In the order of the track.
    std::vector<EffectStage> chain{};
    ChainSwitch effects{};
    // How far the children trail the arrangement, and how far this channel does after its effects, children included.
    std::uint64_t input_latency{}, chain_latency{};
    std::size_t own_line{no_delay_line}; // Holds the channel's own material until its children arrive.
    // Compensation applied after the channel gain on its main output.
    std::uint64_t output_delay{};
    std::size_t output_line{no_delay_line};
    // Automation is a gain stage in series before the fader. A pan curve takes the place of the pan control.
    AutomationCurve gain_curve{}, pan_curve{}; // Centi-dB and permille.
    int static_gain{}, static_pan{};
    bool stereo{}, silent{};
    bool muted{}; // By its own switch or by a parent. `silent` also covers the solo of another track.
    bool inverted{}; // The polarity of its own material and its children, before the effects.
    bool passes{}; // Open for a soloed child, without the channel's own material.
    bool tapped{}; // Feeds a key, so it is processed even when it is silent.
    LoadMeter* load{}; // Of the instrument. One of MixPlan::loads, or none.
    bool delayed() const noexcept {
        return output_delay || std::ranges::any_of(sends, [](const SendRoute& send) { return send.delay != 0; });
    }
    bool automated() const noexcept { return !gain_curve.empty() || !pan_curve.empty(); }
};

struct GroupMix {
    GroupId id;
    float gain;
    std::vector<EffectStage> chain;
    std::uint64_t input_latency{}, chain_latency{}, output_delay{};
    std::size_t output_line{no_delay_line};
    AutomationCurve gain_curve{}; // Centi-dB.
    bool tapped{};
    ChainSwitch effects{};
};

struct StereoBlock { std::array<float, playback_block> left, right; };

// ROUTE-002 (ADR-055): one stage's key signal. The mix copies it from the key channel, which is processed
// first, and aligns it with the stage's input: the earlier of the two waits for the other.
struct KeyFeed {
    std::size_t source{~std::size_t{}}; // Track channel, or the number of channels plus the group index. None is silent.
    bool pre{};
    std::uint64_t delay{}, wait{}; // Frames the key waits for the input, and the input for the key.
    std::size_t delay_line{no_delay_line}, wait_line{no_delay_line};
    StereoBlock audio{}; // Scratch within one block.
};

struct MixPlan {
    std::vector<StereoLevel> tracks;
    float master{};
    std::vector<ChannelRoute> routes{};
    std::vector<GroupMix> groups{};
    std::vector<EffectStage> master_chain{}; // Before the master gain.
    ChainSwitch master_effects{};
    // Total plug-in delay D: mix_stereo at frame F presents the arrangement at F - D.
    std::uint64_t latency{}, master_input_latency{}, master_chain_latency{};
    std::shared_ptr<Compensation> compensation{};
    std::vector<std::uint16_t> compensated_channels{}; // Processed every block to advance their lines.
    AutomationCurve master_curve{}; // Centi-dB.
    std::vector<ParameterAutomation> parameters{}; // Delivered by name once per block.
    std::vector<ParameterAutomation> points{};     // Sent with the block, one device after the other and ordered by index.
    mutable std::vector<KeyFeed> keys{};
    // One per channel that others play into. Scratch within one block.
    struct Folder { std::uint16_t channel; StereoBlock audio{}; };
    mutable std::vector<Folder> folders{};
    // Channels and then groups, numbered as in KeyFeed::source, each after the ones it hears.
    // Empty without keys and folders: channels then run in order, followed by the groups.
    std::vector<std::size_t> order{};
    std::vector<std::shared_ptr<LoadMeter>> loads{}; // ADR-103: only of a live mix.
    // Compiled with the mix off the callback: dependencies, predecessor counts and ordered sums.
    std::shared_ptr<const MixExecution> execution{};
    // Plan-sized runtime arrays, sum blocks and per-worker scratch allocated in prepare_mix.
    std::shared_ptr<MixWorkspace> workspace{};
    // Cheap off-callback estimate of per-block work used by the parallel scheduling threshold (ADR-150).
    std::uint64_t schedule_work{};
};

// True when both mixes delay the same edges by the same amounts, so delay state can carry over.
bool same_compensation(const MixPlan&, const MixPlan&) noexcept;

struct MixScratch {
    // In the audio callback, recordings on the disk come from their streams. Elsewhere reading them may wait.
    bool realtime{};
    std::chrono::steady_clock::time_point deadline{};
    // ADR-103: a number for the running callback and the time that its audio lasts. Devices are measured while this is set.
    std::uint64_t callback{}, available_nanos{};
    // Every overlapping occurrence occupies at least one frame in this block.
    static constexpr auto block_occurrences = playback_max_simultaneous * playback_block;
    // Besides the events of the block: one value per control and one end per held note when a schedule takes over.
    static constexpr std::size_t event_capacity = 576, control_capacity = 128, held_capacity = playback_max_simultaneous;
    // Offline capture: when set, they receive every channel and then every group, numbered as in KeyFeed::source, and
    // the master in an optional last entry. Both are read before delay compensation. Live playback leaves them empty.
    // Monitor calls only. Supplied before inserts and the track fader.
    std::span<const float> live_left{}, live_right{};
    std::uint16_t live_channel{};
    std::span<StereoBlock> outputs{}; // After inserts, automation, fader and pan.
    // Before all of those, whether or not a mute, a solo or the fader silences the channel. A mono channel has two equal
    // sides. A group or the master holds the sum that arrives at it. Trails the arrangement by the delay of that sum.
    std::span<StereoBlock> sources{};
    // Monitoring: the inputs of the running callback, and how many of their frames earlier blocks took. A missing one is silent.
    std::span<const float* const> inputs{};
    std::size_t input_offset{};
};

// A level control being dragged. It replaces one committed mixer value until the gesture commits.
struct LevelPreview {
    enum class Target : std::uint8_t { none, track_gain, track_pan, send, group, master, item };
    Target target{};
    std::uint16_t index{}; // Track or group position in the mix, item position in the plan, or send_index().
    int value{};           // Centi-dB, or permille for pan.
};
// Fader coefficients of the mix, without automation. Safe on the audio thread.
StereoLevel track_level(const MixPlan&, std::size_t track, const LevelPreview& = {}) noexcept;
// The place of a send among those of every track, for previews and ramps.
constexpr std::size_t send_index(std::size_t track, std::size_t send) noexcept { return track * max_sends + send; }
static_assert(send_index(playback_max_tracks - 1, max_sends - 1) <= 0xffff);
inline float polarity_level(const ChannelRoute& route) noexcept { return route.inverted ? -1.0f : 1.0f; }
inline float effects_level(const ChainSwitch& effects) noexcept { return effects.bypass ? 0.0f : 1.0f; }
SendLevel send_level(const MixPlan&, std::size_t track, std::size_t send, const LevelPreview& = {}) noexcept;
float group_level(const MixPlan&, std::size_t group, const LevelPreview& = {}) noexcept;
float master_level(const MixPlan&, const LevelPreview& = {}) noexcept;
float item_level(const PreparedRegion&, const LevelPreview& = {}) noexcept;

// The one audio item whose gain moves without a new plan.
struct ItemRamp {
    std::size_t index{~std::size_t{}};
    float from{}, target{};
};

// Moves the fader coefficients from earlier values to the mix, or to the preview over it.
// Empty send and group spans start at their targets. Sends are placed by send_index().
struct MixRamp {
    std::span<const StereoLevel> from;
    float master_from{};
    unsigned elapsed{}, duration{};
    std::span<const SendLevel> sends_from{};
    std::span<const float> groups_from{};
    LevelPreview preview{};
    ItemRamp item{};
    std::span<const float> polarity_from{}; // By channel, so that a change of polarity does not click.
    // How much of its effects each channel, then each group, then the master has. Empty starts at the target.
    std::span<const float> effects_from{};
};

// With `until`, notes and audio items end there at the latest and later ones are left out. With `at_least`, the plan goes on in
// silence up to there, so that a recording can pass the end of the arrangement.
PlaybackPlan prepare_playback(const Project&, unsigned sample_rate, const DeviceCatalog&,
                              std::stop_token = {}, bool offline = false, ProcessorDomain* = nullptr,
                              std::span<const ProcessorBinding> = {}, std::optional<Tick> until = std::nullopt,
                              std::optional<Tick> at_least = std::nullopt, TrackId monitored = {});
// Plays the inputs of every track that has one, without end. For the projects that monitoring_project() makes.
PlaybackPlan prepare_live_inputs(const Project&, unsigned sample_rate, const DeviceCatalog&, std::stop_token = {},
                                 ProcessorDomain* = nullptr, std::span<const ProcessorBinding> = {});
PlaybackPlan prepare_retained_render(const Project&, unsigned sample_rate, const DeviceCatalog&,
                                     std::stop_token, ProcessorDomain* = nullptr,
                                     std::optional<std::pair<Tick, Tick>> window = std::nullopt);
// The one tempo and meter of a pattern loop, and where they come from (ADR-087). A chosen tempo is for listening only.
enum class LoopTempoSource { playhead, placement, initial, chosen };
struct LoopTempo {
    unsigned milli_bpm{};
    Meter meter{};
    LoopTempoSource source{};
    bool operator==(const LoopTempo&) const = default;
};
// The place is the arrangement playhead inside a placement of the pattern, else the first placement, else the start of
// the project. A place on a tempo ramp takes the tempo at the start of its placement.
LoopTempo pattern_loop_tempo(const Project&, PatternId, Tick playhead, std::optional<unsigned> chosen = {});
PlaybackPlan prepare_pattern_playback(const Project&, PatternId, const LoopTempo&, unsigned sample_rate, const DeviceCatalog&,
                                      std::stop_token = {}, ProcessorDomain* = nullptr, std::span<const ProcessorBinding> = {},
                                      TrackId monitored = {});
PreparedNote prepare_audition(const DeviceCatalog&, const DeviceState&, unsigned rate, unsigned pitch, unsigned velocity,
                              const Project* = nullptr);
// The recording as it is, or a part of it, on request with a click on each beat of a tempo (ADR-063).
struct AssetAudition {
    std::optional<FrameRange> part{};
    std::optional<AssetTempo> clicks{};
};
// Heard in the audio callback. A recording on the disk needs the stream of a schedule that follows it.
PreparedNote prepare_asset_audition(const AudioAsset&, unsigned rate, const AssetAudition& = {}, const std::shared_ptr<DiskStream>& = {});
bool same_audio_bindings(const Project&, const Project&) noexcept;
// True when both projects request the same retained effect processors, so prepared lanes can be reused.
// `settled`, when set, tells whether the running effect of a slot already plays the values of the current project.
bool same_effect_lanes(const Project&, const Project&, const std::function<bool(std::uint64_t, SlotId)>& settled = {});
// False when an instrument automation change needs new prepared notes. Running processors read theirs from the mix.
bool same_instrument_automation(const Track& earlier, const Track& current, const DeviceCatalog&);
// True when the project still automates every parameter the mix drives, on one lane or on all of them.
// A device keeps the last automated value, so dropping an automation needs a fresh instance.
bool keeps_automation(const MixPlan&, const Project&, const ProcessorLane* only = nullptr);
bool uses_processor_effects(const Project&, const DeviceCatalog&);
// Allocates compensation delay lines. Throws a limit error above the compensation bounds.
// With a pool, the delay rings are charged to it and a full pool rejects the mix with a limit error.
MixPlan prepare_mix(const Project&, const PlaybackPlan&, bool force_production, CompensationPool* pool = nullptr);
float linear_gain(int gain) noexcept;
Tick playback_extent(const Project&);

// AUDIO-002 glue: audio items mixed into one buffer at their shared asset rate, from the earliest item start.
// Gain, mute, reverse and fades are applied as in playback; a mono result is used only when every item is mono.
struct GluedAudio {
    unsigned rate{}, channels{};
    Tick start;
    std::vector<float> samples;
};
GluedAudio glue_regions(const Project&, std::span<const AudioRegion>);
// ADR-093: compares two recordings where they play together. Fails when the audio of one is offline.
PairMeasurement measure_pair(const Project&, const PlacedPair&);
// Take gain that brings the item's sample peak to the target in centi-dBFS, read from the asset's peak cache (ADR-034).
int normalized_take_gain(const Project&, const AudioRegion&, int target = 0);
void process_playback(const PlaybackPlan&, std::uint64_t first, std::span<float> output) noexcept;
// Equal-size output spans of at most playback_block frames. Track peaks accumulate at the post-pan tap.
// With mix.latency D the output at frame F presents the arrangement at F - D and processing
// continues until plan.frames + D. Callers that want the arrangement at T start from T and
// discard the first D frames. Returns false, with a silent block, when a processor reports a
// latency change; the plan's compensation is then invalid and the caller must stop or abort.
class MixPool;
bool mix_stereo(const PlaybackPlan&, const MixPlan&, std::uint64_t first, std::span<float> left,
                std::span<float> right, MixScratch&, std::span<StereoLevel> peaks = {},
                const MixRamp& ramp = {}, EffectTap* tap = nullptr, MixPool* pool = nullptr) noexcept;
// The original serial mix, kept in the build as the bit-exact reference for ENGINE-001 tests.
bool mix_stereo_reference(const PlaybackPlan&, const MixPlan&, std::uint64_t first, std::span<float> left,
                          std::span<float> right, MixScratch&, std::span<StereoLevel> peaks = {},
                          const MixRamp& ramp = {}, EffectTap* tap = nullptr) noexcept;
// Worker scratch in the workspace is sized for this many participants (calling thread included).
// Call off the audio callback before publishing or scheduling the mix.
void prepare_mix_workers(const MixPlan&, unsigned workers);
// Bytes allocated by the plan's workspace and its current worker scratches.
std::size_t mix_workspace_bytes(const MixPlan&) noexcept;
Tick playback_tick(const PlaybackPlan&, std::uint64_t frame) noexcept;

} // namespace kj
