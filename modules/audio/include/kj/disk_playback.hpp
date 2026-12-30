#pragma once

#include <kj/assets.hpp>
#include <kj/foundation.hpp>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace kj {

struct PlaybackPlan;

// ADR-130: playback of recordings whose samples are on the disk. A reader thread keeps the seconds around the playhead in
// memory. The audio callback finds them there without a lock, and never waits for the disk.

// The parts of one recording that are in memory. Every plan that plays the recording shares them.
class DiskStream {
public:
    static constexpr std::size_t block_frames = 65'536;

    explicit DiskStream(std::shared_ptr<const AudioAssetContent>);
    ~DiskStream();
    DiskStream(const DiskStream&) = delete;
    DiskStream& operator=(const DiskStream&) = delete;

    const AudioAssetContent& content() const noexcept { return *content_; }
    // Audio thread, between DiskReader::enter and leave. Null while the block is not there.
    const float* block(std::uint64_t index) const noexcept { return blocks_[static_cast<std::size_t>(index)].load(); }
    // Audio thread: a block was not there in time.
    void missed() noexcept { missed_.store(true, std::memory_order_relaxed); }

private:
    friend class DiskReader;
    std::shared_ptr<const AudioAssetContent> content_;
    std::vector<std::atomic<const float*>> blocks_;
    std::vector<std::size_t> loaded_{}; // Reader thread only.
    std::atomic<bool> missed_{};
};

// Reads samples of a stream for one run of the audio thread. A missing block is silent.
class DiskSamples {
public:
    explicit DiskSamples(DiskStream& stream) noexcept : stream_(stream), channels_(stream.content().metadata().channels) {}
    float operator()(std::uint64_t frame, unsigned side) noexcept {
        const auto index = frame / DiskStream::block_frames;
        if (index != index_) {
            index_ = index;
            block_ = stream_.block(index);
            if (!block_) stream_.missed();
        }
        return block_ ? block_[static_cast<std::size_t>(frame % DiskStream::block_frames) * channels_ + side] : 0.0f;
    }

private:
    DiskStream& stream_;
    unsigned channels_;
    std::uint64_t index_{~std::uint64_t{}};
    const float* block_{};
};

// One item that plays from the disk, in frames of the output.
struct DiskSpan {
    std::shared_ptr<DiskStream> stream;
    std::uint64_t begin, end, origin;
    std::uint64_t offset, frames; // The window in the recording.
    bool reversed{};
};

// What a plan or a preview plays from the disk, and where it is.
struct DiskSchedule {
    unsigned rate{};
    std::vector<DiskSpan> spans; // Ordered by begin.
    std::atomic<std::uint64_t> frame{}; // The next one to render. Set by whoever moves the playhead.
    std::atomic<std::uint64_t> loop_start{}, loop_end{}; // An end of zero means no loop.

    // Whether the sound of the next frames is in memory. Any thread, because it only looks.
    bool ready(std::uint64_t from, std::uint64_t count) const noexcept;
    // For a worker: waits until the sound at `frame` is in memory, for a second at most.
    void wait(std::stop_token) const;
};

class DiskReader {
public:
    static constexpr double ahead_seconds = 4, start_seconds = 0.5; // What is kept ready, and what playback waits for.
    // Blocks in memory for all streams. Above this the farthest ones wait.
    static constexpr std::size_t memory_limit = std::size_t{512} * 1024 * 1024;

    DiskReader() = default;
    ~DiskReader();
    DiskReader(const DiskReader&) = delete;
    DiskReader& operator=(const DiskReader&) = delete;

    // Any thread but the audio thread. Gives the plan a schedule and its items their streams, when any play from the disk.
    // The reader follows the schedule for as long as the plan lives.
    void follow(PlaybackPlan&, Tick at);
    // The same for a whole recording that is heard alone. Null when it is in memory.
    std::shared_ptr<DiskSchedule> follow(const std::shared_ptr<const AudioAssetContent>&, unsigned rate, std::uint64_t first, std::uint64_t last);
    // After the playhead moved, so that reading starts at once.
    void wake();
    // Times that the disk was too slow since the last call.
    unsigned take_misses() noexcept { return misses_.exchange(0); }

    // Audio thread, around every use of a stream.
    void enter() noexcept { callback_.fetch_add(1); }
    void leave() noexcept { callback_.fetch_add(1); }

private:
    struct Wanted { double seconds; DiskStream* stream; std::size_t block; };
    struct Retired { std::unique_ptr<const float[]> samples; std::uint64_t callback; };

    std::shared_ptr<DiskStream> stream(const std::shared_ptr<const AudioAssetContent>&); // Under the lock.
    void start(const std::shared_ptr<DiskSchedule>&);                                   // Under the lock.
    void run(std::stop_token);
    bool pass(); // False when nothing plays from the disk.
    void release() noexcept;

    std::mutex mutex_;
    std::condition_variable_any changed_;
    bool woken_{};
    std::vector<std::weak_ptr<DiskStream>> streams_;
    std::vector<std::weak_ptr<DiskSchedule>> schedules_;
    std::vector<Retired> retired_; // Reader thread only.
    std::atomic<std::uint64_t> callback_{}; // Odd while the audio thread may hold a block.
    std::atomic<unsigned> misses_{};
    std::jthread worker_; // Last, so that it stops first.
};

} // namespace kj
