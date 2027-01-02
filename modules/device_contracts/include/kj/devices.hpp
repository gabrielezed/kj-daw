#pragma once

#include <kj/foundation.hpp>
#include <kj/modulation.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <functional>
#include <span>
#include <stop_token>
#include <type_traits>
#include <variant>
#include <vector>

namespace kj {

using ParameterValue = std::variant<bool, std::int32_t, double>;
struct DeviceParameter {
    std::string id;
    ParameterValue value;
    bool operator==(const DeviceParameter&) const = default;
};
struct DeviceAudioBinding {
    std::string id;
    AudioAssetId asset;
    bool operator==(const DeviceAudioBinding&) const = default;
};
class DeviceBlob {
public:
    DeviceBlob() = default;
    DeviceBlob(std::initializer_list<std::uint8_t> bytes) : DeviceBlob(std::vector(bytes)) {}
    DeviceBlob(std::vector<std::uint8_t> bytes)
        : bytes_(bytes.empty() ? nullptr : std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes))) {}
    std::span<const std::uint8_t> view() const noexcept { return bytes_ ? std::span(*bytes_) : std::span<const std::uint8_t>{}; }
    std::size_t size() const noexcept { return view().size(); }
    bool empty() const noexcept { return !bytes_; }
    bool operator==(const DeviceBlob& other) const {
        return bytes_ == other.bytes_ || std::ranges::equal(view(), other.view());
    }
private:
    std::shared_ptr<const std::vector<std::uint8_t>> bytes_;
};

struct DeviceState {
    std::string type; // Fully qualified provider/device identifier. Empty selects the composition default.
    unsigned schema{};
    std::vector<DeviceParameter> parameters{};
    DeviceBlob opaque{};
    std::vector<DeviceAudioBinding> audio_bindings{};
    bool operator==(const DeviceState&) const = default;
};

inline constexpr std::size_t device_max_descriptors = 2048;
inline constexpr std::size_t device_max_parameters = 512;
// ADR-060: estimated descriptor bytes of one parameter or one provider's operations, of one provider, and of a session.
// Every plug-in inside the descriptor and choice bounds of the VST3 host fits its own allowance.
inline constexpr std::size_t device_max_descriptor_bytes = 256 * 1024;
inline constexpr std::size_t device_max_description_bytes = 16 * 1024 * 1024;
inline constexpr std::size_t device_session_description_bytes = 128 * 1024 * 1024;
inline constexpr std::size_t device_max_opaque = 256 * 1024;
inline constexpr std::size_t device_max_audio_bindings = 8;
inline constexpr unsigned device_max_tail_seconds = 120;
inline constexpr unsigned device_default_tail_seconds = 2;
inline constexpr std::size_t device_parameter_weight = 16;
bool valid_device_id(std::string_view) noexcept;
void validate_device_state(const DeviceState&);
std::string encode_parameter(const ParameterValue&);
ParameterValue decode_parameter(std::string_view);

enum class ParameterKind { boolean, integer, continuous, choice };
struct ParameterChoice {
    std::int32_t value;
    std::string_view label;
    std::string_view group{}; // Choices of a group stand together. Editors show a menu for each group.
};
// DEVICE-001 (ADR-039): published cross-parameter rules. The provider's validate() enforces them;
// discovery publishes them so clients can order interdependent edits.
enum class ParameterRelation { less, less_or_equal, greater, greater_or_equal };
struct ParameterConstraint { ParameterRelation relation; std::string_view parameter; };
// The parameter affects the sound only while `parameter` (boolean, integer or choice) holds one of
// `values`; booleans compare as 0 and 1. Every condition of a descriptor must hold.
struct ParameterCondition { std::string_view parameter; std::span<const std::int32_t> values; };
// ADR-053: how a numeric parameter divides its range, for knobs and for automation between two points.
// `normalized` parameters keep automation values in millionths of the range (hosted plug-ins). The other
// scales store thousandths of the parameter's own unit and move evenly, by equal ratios, or by the square of
// the position. `quadratic` gives fine control near the minimum and, unlike `logarithmic`, can start at zero.
enum class ParameterScale { normalized, linear, logarithmic, quadratic };
// ADR-058: what automation of an instrument parameter moves while a note sounds. `note` parameters are read once,
// when a note starts. The others name the quantity, so the host can prepare it for every sounding note.
// `bend_range` marks the parameter that holds how many semitones a full pitch bend covers.
enum class ParameterResponse { note, semitones, cents, decibels, amplitude, bend_range };
struct ParameterDescriptor {
    std::string_view id, label, unit;
    ParameterKind kind;
    double minimum, maximum, step;
    ParameterValue initial;
    std::span<const ParameterChoice> choices{};
    // Optional presentation hint: a numeric parameter that names one of the provider's audio
    // bindings is a position within that source, where minimum is its first frame and maximum
    // its end. Generic editors may draw it as a marker over the bound audio.
    std::string_view binding{};
    // Optional presentation hint: editors show parameters with the same group together, in
    // descriptor order. Two positions within one binding and group bound a region of the source.
    std::string_view group{};
    // DEVICE-001: what the parameter does, in one musical sentence.
    std::string_view description{};
    std::span<const ParameterCondition> active_when{};
    std::span<const ParameterConstraint> constraints{};
    // False when the provider cannot follow automation of this parameter. The host decides which device
    // roles and kinds it automates at all (AUTO-001); this flag only narrows that.
    bool automatable{true};
    ParameterScale scale{};
    // Optional presentation hint: numeric parameters with the same bank are the steps of one pattern, in
    // descriptor order. Generic editors draw a bank as one row of faders. `label` names the single step.
    std::string_view bank{};
    ParameterResponse response{};
    // ADR-067: a change needs a new instance, because it moves the latency or the memory of the device. Such a
    // parameter cannot be automated and is not heard before it commits.
    bool restarts{};
};
// A number with a unit, as a client writes it: "120hz", "-6db", "250ms", "4:1".
struct ParameterQuantity { double number{}; std::string unit; };
std::optional<ParameterQuantity> decode_quantity(std::string_view); // Empty when the text is not a quantity.
// The value of a quantity in the descriptor's unit. Accepts any letter case, kHz for Hz, s for ms and dB
// for dBFS or dBTP; rejects other units and values out of range.
ParameterValue resolve_quantity(const ParameterDescriptor&, const ParameterQuantity&);
// A value in words for a provider that states its units: "120 Hz", "On" or the label of a choice.
std::string parameter_text(const ParameterDescriptor&, const ParameterValue&);
// The value that such a text means. A number may omit the unit.
ParameterValue parameter_from_text(const ParameterDescriptor&, std::string_view);
// Position 0 to 1 of a value within a range, and back. Values outside the range extrapolate.
double scale_position(ParameterScale, double minimum, double maximum, double value) noexcept;
double scale_value(ParameterScale, double minimum, double maximum, double position) noexcept;
inline constexpr int automation_normalized = 1'000'000, automation_units = 1'000;
// Conversions between a parameter value and the integer an automation lane stores for it.
// Progress along an automation segment, from 0 to 1. A curve of 0 is a straight line. Up to 100 it starts
// slowly and ends fast, down to -100 it starts fast. Part of a curved segment is the same curve times its share.
inline constexpr int automation_curve_limit = 100;
double automation_progress(int curve, double position) noexcept;
int automation_encode(const ParameterDescriptor&, double value);
double automation_decode(const ParameterDescriptor&, int stored) noexcept;
void validate_parameter(const ParameterDescriptor&, const ParameterValue&);
// True when `value` and `other` satisfy the relation, for numeric parameter values.
bool satisfies(ParameterRelation, const ParameterValue& value, const ParameterValue& other);

// Each operation adds its block at the supplied absolute offset from note-on.
// A provider reconstructs at any offset with bounded work and owns its immutable resources.
// Per-invocation mutable DSP state is permitted; shared resources are read-only.
struct PreparedNote {
    std::uint64_t frames{};
    std::shared_ptr<const void> resource{};

    template<class Payload, void (*Add)(const Payload&, const void*, std::uint64_t, std::span<float>) noexcept>
    static PreparedNote make(std::uint64_t frames, const Payload& payload, std::shared_ptr<const void> resource = {}) {
        static_assert(std::is_trivially_copyable_v<Payload> && sizeof(Payload) <= 64);
        PreparedNote note;
        note.frames = frames;
        note.resource = std::move(resource);
        std::memcpy(note.data_.data(), &payload, sizeof payload);
        note.add_ = [](const PreparedNote& prepared, std::uint64_t offset, std::span<float> output) noexcept {
            Payload local{};
            std::memcpy(&local, prepared.data_.data(), sizeof local);
            Add(local, prepared.resource.get(), offset, output);
        };
        return note;
    }

    // A note with two channels. Add writes the mono sum when `right` is empty.
    template<class Payload, void (*Add)(const Payload&, const void*, std::uint64_t, std::span<float>, std::span<float>) noexcept>
    static PreparedNote make_stereo(std::uint64_t frames, const Payload& payload, std::shared_ptr<const void> resource = {}) {
        auto note = make<Payload, add_sum<Payload, Add>>(frames, payload, std::move(resource));
        note.add_stereo_ = [](const PreparedNote& prepared, std::uint64_t offset, std::span<float> left,
                              std::span<float> right) noexcept {
            Payload local{};
            std::memcpy(&local, prepared.data_.data(), sizeof local);
            Add(local, prepared.resource.get(), offset, left, right);
        };
        return note;
    }

    // A note that follows pitch and level while it sounds (ADR-058). Add writes the mono sum when `right` is empty.
    template<class Payload, void (*Add)(const Payload&, const void*, const NoteModulation&, std::uint64_t, std::span<float>,
                                        std::span<float>) noexcept>
    static PreparedNote make_modulated(std::uint64_t frames, const Payload& payload, std::shared_ptr<const void> resource,
                                       NoteModulation modulation, bool stereo) {
        static_assert(std::is_trivially_copyable_v<Payload> && sizeof(Payload) <= 64);
        PreparedNote note;
        note.frames = frames;
        note.resource = std::move(resource);
        note.modulation_ = std::move(modulation);
        std::memcpy(note.data_.data(), &payload, sizeof payload);
        note.add_ = add_modulated_mono<Payload, Add>;
        if (stereo) note.add_stereo_ = add_modulated<Payload, Add>;
        return note;
    }

    bool stereo() const noexcept { return add_stereo_ != nullptr; }
    // Equal-size outputs. A mono note adds the same signal to both.
    void add(std::uint64_t offset, std::span<float> left, std::span<float> right) const noexcept {
        if (!add_stereo_) {
            add(offset, left);
            add(offset, right);
        } else if (offset < frames) {
            const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(left.size(), frames - offset));
            add_stereo_(*this, offset, left.first(count), right.first(count));
        }
    }

    void add(std::uint64_t offset, std::span<float> output) const noexcept {
        if (add_ && offset < frames)
            add_(*this, offset, output.first(std::min<std::uint64_t>(output.size(), frames - offset)));
    }

private:
    // The mono form of a stereo Add. A named function, because MSVC rejects a lambda as this template argument.
    template<class Payload, void (*Add)(const Payload&, const void*, std::uint64_t, std::span<float>, std::span<float>) noexcept>
    static void add_sum(const Payload& payload, const void* owner, std::uint64_t offset, std::span<float> output) noexcept {
        Add(payload, owner, offset, output, {});
    }

    template<class Payload, void (*Add)(const Payload&, const void*, const NoteModulation&, std::uint64_t, std::span<float>,
                                        std::span<float>) noexcept>
    static void add_modulated(const PreparedNote& prepared, std::uint64_t offset, std::span<float> left,
                              std::span<float> right) noexcept {
        Payload local{};
        std::memcpy(&local, prepared.data_.data(), sizeof local);
        Add(local, prepared.resource.get(), prepared.modulation_, offset, left, right);
    }
    template<class Payload, void (*Add)(const Payload&, const void*, const NoteModulation&, std::uint64_t, std::span<float>,
                                        std::span<float>) noexcept>
    static void add_modulated_mono(const PreparedNote& prepared, std::uint64_t offset, std::span<float> output) noexcept {
        add_modulated<Payload, Add>(prepared, offset, output, {});
    }

    NoteModulation modulation_{};
    std::array<std::byte, 64> data_{};
    void (*add_)(const PreparedNote&, std::uint64_t, std::span<float>) noexcept{};
    void (*add_stereo_)(const PreparedNote&, std::uint64_t, std::span<float>, std::span<float>) noexcept{};
};

struct NoteRequest {
    unsigned rate, pitch, velocity;
    std::uint64_t held_frames;
    NoteModulation modulation{}; // Only for providers that declare `modulation`.
};
struct PreparedInstrument {
    std::shared_ptr<const void> state;
    PreparedNote (*prepare_note)(const void*, NoteRequest);
    PreparedNote note(NoteRequest request) const { return prepare_note(state.get(), request); }
};

struct AudioBindingDescriptor {
    std::string_view id, label;
    bool required{};
    unsigned max_channels{2};
    // ADR-124: the real parameter that sets how loud this audio is, when its default is silence. Clients that load a sound
    // for the musician raise it from its minimum.
    std::string_view level{};
};

struct ResolvedAudioAsset {
    std::string_view binding;
    unsigned rate, channels;
    std::span<const float> samples; // Interleaved native-rate samples.
    std::shared_ptr<const void> owner;
};

struct ProcessorSetup {
    unsigned rate, max_block, channels;
    bool offline;
    // The bound audio of a device with `audio_bindings` (ADR-088, ADR-096), valid during create_processor. A binding without audio
    // is left out. Keep `owner` to keep the samples.
    std::span<const ResolvedAudioAsset> audio{};
};
struct ProcessorTiming {
    unsigned latency;
    // Negative indicates an unknown or unbounded release.
    std::int64_t tail;
};
// A controller event carries its number in `pitch` and its value in `velocity`. A pitch bend carries 0 to 16383
// in `velocity`, with 8192 at rest. Pressure carries its value in `velocity`.
enum class ProcessorEventKind : std::uint8_t { note, controller, pitch_bend, pressure };
struct ProcessorEvent {
    unsigned offset, pitch, velocity;
    std::uint64_t occurrence;
    bool on;
    ProcessorEventKind kind{};
    // How many frames before the block it happened. Only in ProcessorContext::history events.
    std::uint64_t age{};
};
// A value of an automation lane at a frame of the block (ADR-066). `index` is the position in the provider's parameters.
struct ProcessorParameter {
    unsigned offset, index;
    double value;
};
// Lanes send a point at every multiple of this many frames of the arrangement, so results do not depend on host blocks.
inline constexpr std::uint64_t parameter_point_frames = 32;
// The project's tempo map in frames of the running configuration. Real-time safe.
struct MusicalClock {
    virtual std::uint64_t frame(Tick) const noexcept = 0; // Frame of the tick, rounded down.
    virtual Tick tick(std::uint64_t frame) const noexcept = 0; // Last tick whose frame is not later.
protected:
    ~MusicalClock() = default;
};
struct ProcessorContext {
    std::uint64_t frame;
    Tick tick;
    unsigned milli_bpm, numerator, denominator;
    bool looping;
    // One absolute wait budget across the entire live callback, including all sub-blocks.
    // Offline contexts have no live deadline.
    std::chrono::steady_clock::time_point deadline{};
    // Valid during process() only. Null where the host has no tempo map, such as an isolated plug-in process.
    const MusicalClock* clock{};
    // The signal that drives the detector of a `key_input` effect, aligned with its input and of equal
    // length. Empty when the effect listens to itself.
    std::span<const float> key_left{}, key_right{};
    // Only for devices with `timed_parameters`: ordered by offset, then index. Apply a point before the events at its offset.
    std::span<const ProcessorParameter> parameters{};
    // Only for effects with `note_input`: the device starts here, or its notes were edited. The events then begin with the
    // recent past, oldest first and each with its `age`, and replace every note that the device knew.
    bool history{};
};

// ADR-067: a value that a running device measures. The host keeps the largest value of an interval, so a reading must be
// one where the largest matters, such as a level or a gain reduction in positive decibels.
struct ReadingDescriptor {
    std::string_view id, label, unit;
    double minimum, maximum;
    std::string_view description{};
};
inline constexpr std::size_t device_max_readings = 24;
inline constexpr std::size_t device_max_listening = 8;

// The last measurements of a device, one entry every 10 ms of audio, in the order of its reading descriptors. One audio thread writes without waiting.
// Any thread can read. A reader that falls behind loses the oldest entries.
class ReadingFeed {
public:
    static constexpr std::size_t depth = 256;
    using Values = std::array<float, device_max_readings>;

    void publish(std::span<const float> values) noexcept {
        const auto entry = written_.load(std::memory_order_relaxed);
        claimed_.store(entry + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        auto& slot = slots_[entry % depth];
        for (std::size_t i = 0; i < std::min(values.size(), slot.size()); ++i) slot[i].store(values[i], std::memory_order_relaxed);
        written_.store(entry + 1, std::memory_order_release);
    }
    // Entries written since the device started.
    std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }
    // Empty when the entry is not written yet or is already replaced.
    std::optional<Values> read(std::uint64_t entry) const noexcept {
        if (entry >= written()) return {};
        Values values;
        const auto& slot = slots_[entry % depth];
        for (std::size_t i = 0; i < values.size(); ++i) values[i] = slot[i].load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (claimed_.load(std::memory_order_relaxed) > entry + depth) return {};
        return values;
    }

private:
    static_assert(std::atomic<float>::is_always_lock_free && std::atomic<std::uint64_t>::is_always_lock_free);
    std::array<std::array<std::atomic<float>, device_max_readings>, depth> slots_{};
    std::atomic<std::uint64_t> claimed_{}, written_{};
};

// ADR-072: a stereo sound inside a running device that analyzers can follow, such as its input before processing.
struct SignalDescriptor { std::string_view id, label, description{}; };
inline constexpr std::size_t device_max_signals = 4;

// The last quarter of a second or more of one or several stereo signals, frame by frame. One audio thread writes without
// waiting. Any thread can read. A reader that falls behind loses the oldest frames.
class SignalFeed {
public:
    // Only the constructor allocates.
    SignalFeed(std::size_t signals, unsigned rate)
        : signals_(signals), depth_(std::bit_ceil(static_cast<std::size_t>(rate) / 4)), rate_(rate), samples_(signals * 2 * depth_) {}
    std::size_t signals() const noexcept { return signals_; }
    std::size_t depth() const noexcept { return depth_; }
    unsigned rate() const noexcept { return rate_; }

    // Writer only. Appends equally long blocks of at most `depth()` frames: left and right of each signal in turn.
    // An empty block is silence.
    void publish(std::span<const std::span<const float>> channels, std::size_t frames) noexcept {
        const auto first = written_.load(std::memory_order_relaxed);
        claimed_.store(first + frames, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        for (std::size_t c = 0; c < std::min(channels.size(), signals_ * 2); ++c) {
            auto* line = samples_.data() + c * depth_;
            for (std::size_t i = 0; i < frames; ++i)
                line[(first + i) & (depth_ - 1)].store(channels[c].empty() ? 0.f : channels[c][i], std::memory_order_relaxed);
        }
        written_.store(first + frames, std::memory_order_release);
    }
    // Frames written since the device started.
    std::uint64_t written() const noexcept { return written_.load(std::memory_order_acquire); }
    // Copies frames that start at `first`. False when some are not written yet or are already replaced.
    bool read(std::size_t signal, std::uint64_t first, std::span<float> left, std::span<float> right) const noexcept {
        if (signal >= signals_ || first + left.size() > written()) return false;
        const auto* line = samples_.data() + signal * 2 * depth_;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto at = (first + i) & (depth_ - 1);
            left[i] = line[at].load(std::memory_order_relaxed);
            right[i] = line[depth_ + at].load(std::memory_order_relaxed);
        }
        std::atomic_thread_fence(std::memory_order_acquire);
        return claimed_.load(std::memory_order_relaxed) <= first + depth_;
    }

private:
    std::size_t signals_, depth_;
    unsigned rate_;
    std::vector<std::atomic<float>> samples_;
    std::atomic<std::uint64_t> claimed_{}, written_{};
};

// The factory restores configuration. Only reset and process are real-time operations.
// A failed activation must leave the instance safe to destroy without deactivation.
struct ProcessorAffinity {
    bool construct{}, activate{}, deactivate{}, destroy{}, capture{}; // true requires the host owner
    bool clear{}; // clear() requires the host owner
};
// Editor callbacks are owner-only. Delivery never borrows a processor across publications.
// An empty ID withdraws the outstanding transient preview. Owner thread only.
using ParameterSink = std::function<bool(std::string_view, ParameterValue)>;
enum class EditorPhase { opening, open, unresponsive, failed };
struct EditorSession {
    std::function<bool()> dirty;
    std::function<bool()> differs; // Conservative check at destructive or render boundaries.
    std::function<void()> checkpoint;
    std::function<void(const ParameterSink&)> service;
    std::function<void(const DeviceState&)> restore;
    // Optional. Feeds a copy of the live input of the edited effect so the editor's meters follow playback.
    // The editor processes it on the message thread and discards the output.
    std::function<void(std::span<const float>, std::span<const float>, unsigned rate)> monitor;
    std::function<EditorPhase()> phase{};
    std::function<void()> front{};
    std::function<bool()> take_close{};
    std::function<void()> end{};
    // Only a provider-verified inverse for the currently delivered single control.
    std::function<std::optional<DeviceParameter>()> preview_revert{};
};

// Fixed vocabulary. Never surface vendor diagnostics or paths on the callback.
enum class ProcessorFault { none, exited, timeout, invalid_reply, communication, startup, capacity, timing };
struct ProcessorHealth {
    ProcessorFault fault{};
    std::uint64_t underruns{};
};

struct RetainedProcessor {
    // Opt in only with a thread-safe handoff to process(). False requires reconstruction.
    virtual bool deliver(std::string_view, ParameterValue) { return false; }
    // The same for the bound audio of a provider with `in_place_audio`: everything that is bound now. Owner thread, and the
    // span is valid during the call only. The device prepares it on a thread of its own and changes over without a click.
    virtual bool deliver_audio(std::span<const ResolvedAudioAsset>) { return false; }
    virtual ~RetainedProcessor() = default;
    virtual void prepare(std::stop_token) {} // cooperative worker phase
    virtual ProcessorTiming activate() = 0;
    // Audio thread, bounded: end held notes before a discontinuous block.
    virtual void reset() noexcept = 0;
    // Discard all DSP history (reverb and delay tails, filters, look-ahead) before a transport
    // discontinuity. Never called on the audio thread or concurrently with process(). Runs on the
    // host owner when ProcessorAffinity::clear is set. The default keeps history: reset() alone
    // must then leave no audible state.
    virtual void clear() {}
    virtual void process(ProcessorContext, std::span<const ProcessorEvent>,
                         std::span<float> left, std::span<float> right) noexcept = 0;
    // Audio thread, bounded, after process(): true once the reported latency differs from the
    // value activate() returned. The plan that admitted this processor is then invalid.
    virtual bool timing_changed() const noexcept { return false; }
    // Bounded observation after process(). A failed offline block must never be published.
    virtual bool processing_failed() const noexcept { return false; }
    // Single audio consumer, after process(). The owner may poll disconnected()
    // concurrently, without touching DSP state or consuming a reply.
    virtual ProcessorHealth health() const noexcept { return {}; }
    virtual bool disconnected() const noexcept { return false; }
    // Any thread, for the lifetime of the processor. Null when the provider declares no readings.
    virtual const ReadingFeed* readings() const noexcept { return nullptr; }
    // The same for its signals (ADR-072).
    virtual const SignalFeed* signals() const noexcept { return nullptr; }
    virtual void deactivate() noexcept = 0;
    virtual DeviceState capture() const = 0; // Quiescent owner only.
};

// ADR-078: what a hosted device shows for one parameter of a state.
struct ParameterDisplay {
    ParameterValue value;
    std::string text, default_text, unit; // Valid names, or empty when the device gives nothing usable.
};
struct ParameterMatch {
    ParameterValue value;
    std::string text; // What the device shows for that value.
};
// Reads one state of a device whose values only its own code can put in words. Every call can block for seconds, so
// callers use a worker thread. A failure of the device throws, and the inspector is then of no further use, except
// for `invalid`, which only refuses the text.
struct DeviceInspector {
    virtual ~DeviceInspector() = default;
    virtual std::vector<ParameterDisplay> read() = 0; // In the order of the provider's parameters.
    virtual ParameterMatch match(std::size_t parameter, std::string_view text) = 0;
};

// ADR-080: the preset files that a kind of plug-in shares with other hosts. `read` and `write` can start a process and run
// on a worker thread. Both throw when the plug-in does not take the content.
struct DevicePresetFiles {
    static constexpr std::size_t header_bytes = 64;
    std::string_view extension; // With its dot.
    std::size_t max_bytes{};
    std::function<void(std::span<const std::uint8_t>)> check{}; // Throws when the first bytes belong to another format or device.
    std::function<DeviceState(std::span<const std::uint8_t>)> read{};
    std::function<std::vector<std::uint8_t>(const DeviceState&)> write{}; // Explicit values become part of the content.
};

// API-010 (ADR-036): provider-defined operations, published in discovery and invoked generically.
// A mutation returns a new state of the same device and runs inside a transaction; a query reads the
// device state and its bound audio and returns typed results. Both are pure and bounded: no I/O,
// no threads outliving the call, nothing outside the device's own state.
enum class DeviceOperationKind { mutation, query };
struct DeviceOperationContext {
    const DeviceState& state;                  // Effective state of the target device
    std::span<const ResolvedAudioAsset> audio; // Bound audio, when the operation reads it
    std::span<const DeviceParameter> arguments; // Every declared argument, in declaration order
};
struct DeviceOperation {
    std::string_view id, label, description;
    DeviceOperationKind kind;
    std::span<const ParameterDescriptor> arguments{};
    std::span<const ParameterDescriptor> results{}; // Queries only
    std::string_view preconditions{};
    bool reads_audio{};
    DeviceState (*mutate)(const DeviceOperationContext&){};
    std::vector<DeviceParameter> (*query)(const DeviceOperationContext&){};
    // Optional presentation hint: generic editors offer this mutation as a button, with a selector for each argument.
    // An instrument without a sample panel shows it in its heading: a button, or a menu when it has one argument.
    // Only for mutations whose arguments are all choices.
    bool offered{};
};
struct DeviceInvocation {
    std::string_view operation;
    std::vector<DeviceParameter> arguments;
};
// Optional presentation hint (ADR-062): how a provider divides one bound source, so generic editors can draw the
// divisions over it and edit them. Places are fractions of the whole source, in increasing order.
struct SourceDivisions {
    std::string_view binding, label;
    std::size_t maximum;
    std::vector<double> (*read)(const DeviceState&);
    // The declared operations that replace all divisions. Places the device cannot use are left out.
    std::vector<DeviceInvocation> (*write)(const DeviceState&, std::span<const double>);
};
inline constexpr std::size_t device_max_operations = 32;

// ADR-098: part of a recording as an audio item plays it, for an instrument that can play it from keys.
struct AudioSelection {
    ResolvedAudioAsset audio; // The whole recording.
    std::uint64_t offset{}, frames{}; // The source frames to play, exactly.
    bool reversed{};
    int cents{};              // Pitch change of the item.
    double decibels{};        // Gain of the item. `silent` replaces it.
    bool silent{};
    double length{1};         // Played length over source length.
    std::uint64_t fade_in{}, fade_out{}; // Played frames, at the rate of the recording.
    bool slices{};            // Gives each hit of the selection its own key.
};
struct AudioInstrument {
    DeviceState state;        // The host binds the recording.
    // The key that plays the selection as it sounds in the arrangement, or nothing without a stable pitch.
    std::optional<int> root{};
    // What the item does and the instrument cannot do, in a word and a sentence.
    struct LeftOut { std::string what, why; };
    std::vector<LeftOut> left_out{};
};
struct AudioInstrumentSupport {
    std::string_view binding;
    bool slices{};
    // Pure and bounded, like a device operation. `initial` is the default state.
    AudioInstrument (*make)(DeviceState initial, const AudioSelection&);
};

// How a provider maps written MIDI notes to heard MIDI pitch (in semitones from C-1, A4 = 69) for one effective state
// and its available bound audio. When `fixed` is false, `reason` explains why there is no single fixed pitch mapping
// (for example, slices mapped to keys or an unpitched sample).
struct PitchMapping {
    bool fixed{};
    bool follows_keyboard{true}; // True: heard = written + semitones; false: heard = semitones for every key.
    double semitones{};
    bool uncertain{};            // True when the mapping rests on an uncertain pitch estimate of bound audio.
    std::string reason{};
};

struct InstrumentProvider {
    std::string_view id, name;
    unsigned schema;
    std::span<const ParameterDescriptor> parameters;
    PreparedInstrument (*prepare)(const DeviceState&, unsigned);
    std::function<void(const DeviceState&)> validate{};
    DeviceState (*migrate)(const DeviceState&){};
    std::span<const AudioBindingDescriptor> audio_bindings{};
    PreparedInstrument (*prepare_with_audio)(const DeviceState&, unsigned, std::span<const ResolvedAudioAsset>){};
    unsigned post_note_seconds{device_default_tail_seconds};
    std::function<std::unique_ptr<RetainedProcessor>(const DeviceState&, ProcessorSetup)> create_processor{};
    ProcessorAffinity affinity{};
    // Sparse overrides let an opaque checkpoint own the baseline parameter values.
    bool sparse_parameters{};
    std::function<DeviceState()> initial_state{};
    std::string_view publisher{}, version{}, fingerprint{};
    std::span<const DeviceOperation> operations{};
    bool isolated_processing{};
    unsigned outputs{1}; // Most channels a prepared note can play. Retained processors are stereo.
    // Converts one automation value that belongs to `written`, a state of an older schema. Required when a migration changes
    // the meaning of a value.
    int (*migrate_automation)(const DeviceState& written, std::string_view parameter, int value){};
    bool key_input{}; // An effect whose detector can follow another channel through ProcessorContext.
    // An instrument whose prepared notes follow NoteRequest::modulation. The host then turns pitch bend, volume,
    // expression, the sustain pedal and automation of its pitch and level parameters into that signal (ADR-058).
    bool modulation{};
    std::optional<SourceDivisions> divisions{};
    // True when each written note sounds at its written pitch with this state, so analysis can read the notes instead
    // of the audio (ADR-063). Leave it unset when transposition, samples or oscillator tuning can move the pitch.
    bool (*written_pitch)(const DeviceState&){};
    // A retained device whose running instance takes parameter changes through deliver() from any thread (ADR-065,
    // ADR-067). The host then edits it in place: a parameter commit goes to the running instance. The notes of an
    // instrument must not depend on ProcessorEvent::occurrence, because a new schedule at the same position keeps the
    // notes that did not change.
    bool in_place_changes{};
    // A retained device that reads automation from ProcessorContext::parameters (ADR-066, ADR-067). The host then sends
    // the points of its lanes with the block instead of calling deliver() once per block. The result must not depend on
    // how the host splits its blocks.
    bool timed_parameters{};
    // ADR-067, effects edited in place only: switches and choices for the person who listens, such as hearing only what
    // the effect changes. They reach the running instance through deliver(), and no project, render or export has them.
    std::span<const ParameterDescriptor> listening{};
    // ADR-067: what RetainedProcessor::readings() publishes, in this order.
    std::span<const ReadingDescriptor> readings{};
    // ADR-072: what RetainedProcessor::signals() publishes, in this order.
    std::span<const SignalDescriptor> signals{};
    // ADR-072: the identifier that a parameter of an older state has now, for its automation lanes, or the same one. Required
    // when a migration renames an automatable parameter. `migrate_automation` still receives the old one.
    std::string_view (*migrate_parameter)(const DeviceState& written, std::string_view parameter){};
    // ADR-078: set when the parameter descriptors do not say what the values mean, as with hosted plug-ins. The state is an
    // effective one. Without it, clients read the values and units of the descriptors.
    std::function<std::unique_ptr<DeviceInspector>(const DeviceState&)> create_inspector{};
    // ADR-079: makes a preset that another build of the same device wrote usable with this one, or throws. Projects never
    // use it: they keep asking for the exact build. Unset when states do not depend on the build.
    std::function<DeviceState(const DeviceState&)> adopt{};
    std::optional<DevicePresetFiles> preset_files{};
    // ADR-089: an effect that notes can play. ProcessorContext::history and the events of the block carry those of one track.
    bool note_input{};
    // ADR-098: an instrument that can start from part of an audio item.
    std::optional<AudioInstrumentSupport> from_audio{};
    // ADR-096: a device edited in place whose running instance also takes other bound audio, through deliver_audio().
    bool in_place_audio{};
    // Optional: how written MIDI notes map to heard pitch for this effective state and its available bound audio.
    PitchMapping (*pitch_mapping)(const DeviceState&, std::span<const ResolvedAudioAsset>){};
    // A retained instrument whose notes do not depend on ProcessorEvent::occurrence. Its held notes go on when another
    // schedule at the same position takes over (ADR-123). Every instrument that is edited in place does this.
    bool keeps_notes{};
    // Hosted plug-ins name their format for display and discovery; empty for native providers.
    std::string_view format{};
};

// True when a track can automate this instrument parameter (ADR-058). Switches and choices cannot follow a lane,
// and running processors take continuous parameters only.
constexpr bool automatable_instrument_parameter(const InstrumentProvider& provider, const ParameterDescriptor& parameter) noexcept {
    return parameter.automatable && parameter.response != ParameterResponse::bend_range && parameter.minimum < parameter.maximum &&
           (parameter.kind == ParameterKind::continuous || (parameter.kind == ParameterKind::integer && !provider.create_processor));
}

// API-010: the declared operation, or an `invalid` error naming no internals.
const DeviceOperation& provider_operation(const InstrumentProvider&, std::string_view id);
// Decodes `none` or comma-separated `name=b:1|i:N|f:X` pairs into every declared argument, in
// declaration order, filling defaults and rejecting unknown, duplicate or invalid values.
std::vector<DeviceParameter> decode_operation_arguments(const DeviceOperation&, std::string_view encoded);
std::string encode_operation_arguments(std::span<const DeviceParameter>);
// Runs a declared operation and checks its output against the declaration: a mutation must return a
// valid state of the same type and schema, a query exactly its declared results.
DeviceState run_mutation(const InstrumentProvider&, const DeviceOperation&, const DeviceOperationContext&);
std::vector<DeviceParameter> run_query(const InstrumentProvider&, const DeviceOperation&, const DeviceOperationContext&);

// Explicit compatibility capability. Only the composition root installs one.
struct HistoricalInstrument {
    std::string_view type;
    float live_scale{1};
    PreparedNote (*mono_note)(NoteRequest){};
    PreparedNote (*audition_note)(NoteRequest){};
};

// Static stereo kernels are memoryless and preserve silence. No latency or tail.
struct StereoKernel {
    float coefficient{};
    void (*process)(float, std::span<float>, std::span<float>) noexcept;
};
struct EffectProvider {
    std::string_view id, name, control;
    int minimum, maximum, initial;
    StereoKernel (*prepare)(int) noexcept;
    StereoKernel checked_kernel(int value) const;
};

// ADR-121: the sound that a preset needs in one audio binding, by the digest that the sample library uses.
struct PresetSound {
    std::string binding, sound, name;
    bool operator==(const PresetSound&) const = default;
};
// ADR-079: a named device state in the user's library, for every project. `state` names no project audio.
struct DevicePreset {
    std::string id, name;
    bool effect{};
    DeviceState state{};
    std::string build{}; // InstrumentProvider::fingerprint when the preset was saved.
    std::vector<PresetSound> sounds{};
};
struct PresetInfo {
    std::string id, name, type; // The device type the preset belongs to.
    bool effect{};
    unsigned schema{};
    std::int64_t created{}; // Milliseconds since the Unix epoch, UTC.
    std::size_t parameters{}, opaque_bytes{};
    std::string build{}; // InstrumentProvider::fingerprint when the preset was saved, empty for native devices.
    std::vector<PresetSound> sounds{};
    bool operator==(const PresetInfo&) const = default;
};

bool valid_preset_id(std::string_view) noexcept; // 64 lowercase hexadecimal digits.

class DevicePresets {
public:
    virtual ~DevicePresets() = default;
    virtual DevicePreset find(std::string_view id) const = 0; // Throws `missing` when the library has no such preset.
};

class DeviceCatalog {
public:
    DeviceCatalog() = default;
    void register_effect(const EffectProvider&); // Static lifetime, before publishing the catalog.
    const EffectProvider* effect(std::string_view) const noexcept;
    const auto& effects() const noexcept { return effects_; }
    // Retained processor effects process a stereo insert in place and ignore events.
    // Registrations are immutable and append-only, like admitted instruments.
    void admit_effect(std::shared_ptr<const InstrumentProvider>);
    const InstrumentProvider* processor_effect(std::string_view type) const noexcept;
    std::vector<const InstrumentProvider*> processor_effects() const;
    DeviceState effect_defaults(std::string_view type) const;
    // DEVICE-002: `deferred` skips the provider's cross-field validate(); the caller must run the
    // complete check before the state is published, as a batch does once at its end.
    enum class Check { complete, deferred };
    DeviceState effective_effect(const DeviceState&, Check = Check::complete) const;
    const ParameterDescriptor& effect_parameter(const DeviceState&, std::string_view id) const;
    const AudioBindingDescriptor& effect_audio_binding(const DeviceState&, std::string_view id) const;
    // An automation value written against `state`, in the units of the registered provider's schema.
    int effective_automation(const DeviceState& state, std::string_view parameter, int value) const;
    // The identifier in the registered provider's schema of a parameter written against `state`.
    std::string_view effective_parameter(const DeviceState& state, std::string_view parameter) const;
    DeviceCatalog(std::initializer_list<const InstrumentProvider*> instruments, std::string_view default_type,
                  HistoricalInstrument historical = {})
        : DeviceCatalog(std::span(instruments.begin(), instruments.size()), default_type, historical) {}
    DeviceCatalog(std::span<const InstrumentProvider* const> instruments, std::string_view default_type,
                  HistoricalInstrument historical = {});
    DeviceCatalog(const DeviceCatalog&);
    DeviceCatalog& operator=(const DeviceCatalog&) = delete;
    std::vector<const InstrumentProvider*> instruments() const;
    // Registrations are immutable and append-only for the lifetime of the catalog.
    void admit(std::shared_ptr<const InstrumentProvider>);
    const InstrumentProvider* find(std::string_view type) const noexcept;
    const InstrumentProvider* resolve(const DeviceState&) const noexcept;
    DeviceState defaults(std::string_view type) const;
    DeviceState effective(const DeviceState&, Check = Check::complete) const;
    const ParameterDescriptor& parameter(const DeviceState&, std::string_view id) const;
    const AudioBindingDescriptor& audio_binding(const DeviceState&, std::string_view id) const;
    // Where edits look up presets. Without a library every preset is missing.
    void use_presets(std::shared_ptr<const DevicePresets>);
    DevicePreset preset(std::string_view id) const;
    const HistoricalInstrument& historical() const noexcept { return historical_; }
    std::string_view default_type() const noexcept { return default_; }

private:
    mutable std::shared_mutex mutex_;
    std::vector<const InstrumentProvider*> instruments_;
    std::vector<std::shared_ptr<const InstrumentProvider>> owned_;
    std::vector<const EffectProvider*> effects_;
    std::vector<const InstrumentProvider*> processor_effects_;
    std::vector<std::shared_ptr<const InstrumentProvider>> owned_effects_;
    std::string default_;
    HistoricalInstrument historical_;
    std::shared_ptr<const DevicePresets> presets_;
};

inline const DeviceCatalog empty_device_catalog;
const ParameterValue* device_value(const DeviceState&, std::string_view) noexcept;
AudioAssetId bound_audio_asset(const DeviceState&, std::string_view) noexcept;
std::string device_label(const DeviceCatalog&, const DeviceState&);

// A track with this reserved device type has no instrument: it plays only its audio items and inserts, and its
// MIDI clips stay silent. No provider may register it. Distinct from an empty type, which selects the default.
inline constexpr std::string_view audio_only_type = "kj.audio-only";
inline const DeviceState audio_only_device{std::string(audio_only_type), 1};
inline bool audio_only(const DeviceState& state) noexcept { return state.type == audio_only_type; }

} // namespace kj
