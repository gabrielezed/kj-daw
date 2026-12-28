#pragma once

#include <kj/timing.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace kj {

// AUDIO-005, ADR-101: audio recording without a device dependency. The audio callback only copies samples to a fixed
// queue. One worker writes them to disk while the take is running.

// One recorded track. Inputs are numbered from zero among those that the callback receives.
struct TakeSource {
    std::uint64_t track{};
    unsigned first{}, channels{1};
};

// The longest take that one project recording can hold (2 GiB of decoded samples).
std::uint64_t longest_take_frames(unsigned channels) noexcept;

class TakeRecorder {
public:
    // A take that runs through a loop (ADR-117). The first pass begins `delay` frames after the first sample, which may be negative.
    // When the take ends inside a later pass that has lasted for `least` frames, silence completes that pass.
    struct Passes { std::int64_t delay{}; std::uint64_t length{}, least{}; };
    struct Options {
        std::filesystem::path folder;    // Exists, on a local disk.
        std::string stem;                // Of the file names, plain ASCII. The recorder adds the position of the source.
        unsigned rate{};
        std::vector<TakeSource> sources; // 1 to 64, each mono or stereo.
        std::uint64_t limit{~std::uint64_t{}}; // Frames. Never more than longest_take_frames().
        double queue_seconds{10};        // How long the disk may stall before audio is lost.
        Passes passes{};                 // A length of zero means that the take has none.
        std::function<void()> before_write{}; // Runs on the worker before each write. It may throw, as a full disk does.
    };
    struct Take { TakeSource source; std::filesystem::path file; };

    // Creates the files and allocates the queue. Throws when a file cannot be created.
    explicit TakeRecorder(Options);
    ~TakeRecorder(); // Ends the take and keeps the files.
    TakeRecorder(const TakeRecorder&) = delete;
    TakeRecorder& operator=(const TakeRecorder&) = delete;

    // Audio thread. Neither allocates, locks nor waits. A null or missing input records silence.
    void capture(const float* const* inputs, std::size_t count, std::size_t frames) noexcept;
    // Audio thread, or any thread once the callback has stopped. Keeps the next `tail` frames and then ends the take. Those frames
    // hold what was played before the stop and is still on its way through the converters. Later calls change nothing.
    void conclude(std::uint64_t tail) noexcept;
    bool started() const noexcept { return received_.load(std::memory_order_relaxed) != 0; }
    bool ended() const noexcept { return ended_.load(std::memory_order_acquire); }
    // Frames received so far, lost ones included.
    std::uint64_t frames() const noexcept { return received_.load(std::memory_order_relaxed); }
    // The disk refused a write. The take should stop. Everything before it is kept.
    bool failed() const noexcept { return failed_.load(std::memory_order_acquire); }

    // The files are complete and closed. Only then the results below are valid.
    bool ready() const noexcept { return ready_.load(std::memory_order_acquire); }
    const std::vector<Take>& takes() const noexcept { return takes_; }
    std::uint64_t written() const noexcept { return written_; } // Frames in each file.
    std::uint64_t lost() const noexcept { return lost_; }       // Of those, replaced by silence because the queue was full.
    std::uint64_t completed() const noexcept { return completed_; } // Of those, silence that completes the last pass.
    bool reached_limit() const noexcept { return full_.load(std::memory_order_relaxed); }
    const std::string& failure() const noexcept { return failure_; }

private:
    struct Gap { std::uint64_t at, frames; }; // `at` counts queued frames, so the gap stands before that one.
    static constexpr std::size_t gap_capacity = 256;
    struct File;

    void run(std::stop_token);
    void write_audio(std::uint64_t frames);
    std::uint64_t write_silence(std::uint64_t frames); // How many the disk took.
    void complete_pass();

    Options options_;
    std::vector<Take> takes_;
    std::vector<std::unique_ptr<File>> files_;
    std::size_t stride_{}, capacity_{}; // Samples per frame, and frames in the queue.
    std::vector<float> queue_;
    std::array<Gap, gap_capacity> gaps_{};
    std::atomic<std::uint64_t> queued_{}, taken_{};         // Frames.
    std::atomic<std::uint64_t> gaps_added_{}, gaps_taken_{};
    std::atomic<std::uint64_t> received_{}, missing_{};     // `missing_` is the gap that still waits at the end.
    std::atomic<bool> ended_{}, failed_{}, ready_{}, full_{};
    std::uint64_t pending_gap_{}, tail_{~std::uint64_t{}};  // Audio thread.
    std::uint64_t written_{}, lost_{}, completed_{};                      // Worker.
    std::string failure_;
    std::jthread worker_;
};

// Where a take belongs. The first sample arrived together with the output block that starts at `origin`. What the musician heard
// and answered to is `delay` frames older than that: the round trip of the device and the plug-in compensation. A negative delay
// comes from a manual offset. Nothing when the take is shorter than its delay.
struct TakePlacement {
    Tick start;
    std::uint64_t offset{}, frames{}; // Of the recording.
    bool operator==(const TakePlacement&) const = default;
};
std::optional<TakePlacement> place_take(const TempoIndex& timing, Tick origin, std::int64_t delay, std::uint64_t frames);

// ADR-117: how much of the arrangement a take covers. It covers everything that is played, a range with music before and after it,
// or a range that repeats, where every pass becomes a take of one item.
enum class RecordingMode { free, punch, loop };

// The part of a take that answers `from` to `to`. Its first sample arrived with the arrangement frame `began`.
std::optional<TakePlacement> place_take(const TempoIndex& timing, Tick from, Tick to, std::uint64_t began, std::int64_t delay,
                                        std::uint64_t frames);

// Where the whole passes of a loop begin in a recording of `frames`, the newest `most` of them, in the order they were played.
// The last pass that was played to its end is the chosen one. Empty when no pass is whole.
struct LoopTakes {
    std::vector<std::uint64_t> offsets;
    std::uint32_t chosen{};
    std::uint64_t passes{}; // Whole ones, with those that `most` leaves out.
};
LoopTakes loop_takes(std::int64_t delay, std::uint64_t length, std::uint64_t frames, std::uint64_t completed, std::size_t most);

// The recordings of this process, in a folder of its own that stays locked while it runs. Recordings of a KJ that ended
// before their project was saved move here when the store opens.
class RecordingStore {
public:
    explicit RecordingStore(const std::filesystem::path& root);
    ~RecordingStore(); // Keeps the files. An empty folder is removed.
    RecordingStore(const RecordingStore&) = delete;
    RecordingStore& operator=(const RecordingStore&) = delete;

    const std::filesystem::path& folder() const noexcept;
    // Repaired, so that any program reads them. The oldest first.
    const std::vector<std::filesystem::path>& recovered() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Completes the header of a take whose writer ended early, and drops a partial last frame. False when it holds no audio.
bool repair_take(const std::filesystem::path&);

} // namespace kj
