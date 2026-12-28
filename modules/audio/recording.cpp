#include <kj/recording.hpp>

#include "wave_writer.hpp"

#include <kj/assets.hpp>
#include <kj/project_file.hpp>

#include <algorithm>
#include <chrono>
#include <random>

namespace kj {
namespace fs = std::filesystem;
namespace {

constexpr auto disk_period = std::chrono::milliseconds(20);
constexpr auto header_period = std::chrono::seconds(1);
constexpr std::size_t write_frames = 8192;

std::string random_id() {
    std::random_device random;
    std::string id;
    while (id.size() < 32) {
        auto bits = random();
        for (int i = 0; i < 8; ++i, bits >>= 4) id += "0123456789abcdef"[bits & 15];
    }
    return id;
}

} // namespace

std::uint64_t longest_take_frames(unsigned channels) noexcept {
    return (max_audio_asset_bytes - header_bytes(WaveSamples::float32)) / (std::uint64_t{channels} * sizeof(float));
}

struct TakeRecorder::File {
    fs::path path;
    unsigned rate, channels;
    std::size_t first; // Its place in a frame of the queue.
    std::ofstream stream{};
    std::vector<float> block{};

    void open() {
        std::error_code error;
        if (fs::exists(path, error)) throw Error(ErrorCode::conflict, "A recording with this name exists already");
        stream.open(path, std::ios::binary);
        if (!stream) throw Error(ErrorCode::io, "Cannot create the recording. Check free space and access to its folder");
        header(0);
        stream.flush();
        if (!stream) throw Error(ErrorCode::io, "Cannot write the recording. Check free space");
    }
    void header(std::uint64_t frames) {
        const auto bytes = wave_header(WaveSamples::float32, rate, channels, frames * channels * sizeof(float));
        stream.seekp(0);
        stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        stream.seekp(0, std::ios::end);
    }
    void append(std::span<const float> samples) {
        static_assert(std::endian::native == std::endian::little);
        stream.write(reinterpret_cast<const char*>(samples.data()), static_cast<std::streamsize>(samples.size_bytes()));
        stream.flush(); // A full disk shows here, not after more audio was counted as kept.
        if (!stream) throw Error(ErrorCode::io, "The disk stopped accepting the recording. Check free space");
    }
};

TakeRecorder::TakeRecorder(Options options) : options_(std::move(options)) {
    const auto& sources = options_.sources;
    if (sources.empty() || sources.size() > 64) throw Error(ErrorCode::invalid, "Arm 1 to 64 tracks to record");
    if (options_.rate < min_audio_asset_rate || options_.rate > max_audio_asset_rate)
        throw Error(ErrorCode::invalid, "This sample rate cannot be recorded");
    for (const auto& source : sources) {
        if (source.channels < 1 || source.channels > max_audio_asset_channels)
            throw Error(ErrorCode::invalid, "A track records one or two inputs");
        options_.limit = std::min(options_.limit, longest_take_frames(source.channels));
        stride_ += source.channels;
    }
    capacity_ = std::max<std::size_t>(write_frames, static_cast<std::size_t>(options_.queue_seconds * options_.rate));
    queue_.resize(capacity_ * stride_);
    std::size_t first{};
    try {
        for (std::size_t i = 0; i < sources.size(); ++i) {
            const auto path = options_.folder / (options_.stem + "-" + std::to_string(i + 1) + ".wav");
            auto file = std::make_unique<File>(File{path, options_.rate, sources[i].channels, first});
            file->block.reserve(write_frames * sources[i].channels);
            file->open();
            files_.push_back(std::move(file));
            takes_.push_back({sources[i], path});
            first += sources[i].channels;
        }
    } catch (...) {
        for (auto& file : files_) {
            file->stream.close();
            std::error_code ignored;
            fs::remove(file->path, ignored);
        }
        throw;
    }
    worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

TakeRecorder::~TakeRecorder() {
    worker_.request_stop();
    if (worker_.joinable()) worker_.join();
}

void TakeRecorder::capture(const float* const* inputs, std::size_t count, std::size_t frames) noexcept {
    if (ended_.load(std::memory_order_relaxed)) return;
    const auto received = received_.load(std::memory_order_relaxed);
    auto wanted = static_cast<std::size_t>(std::min<std::uint64_t>({frames, tail_, options_.limit - received}));
    const auto head = queued_.load(std::memory_order_relaxed);
    const auto room = capacity_ - static_cast<std::size_t>(head - taken_.load(std::memory_order_acquire));
    auto gap_open = pending_gap_ == 0;
    if (!gap_open && room >= wanted) {
        const auto added = gaps_added_.load(std::memory_order_relaxed);
        if (added - gaps_taken_.load(std::memory_order_acquire) < gap_capacity) {
            gaps_[added % gap_capacity] = {head, pending_gap_};
            // The gap is visible before the samples that follow it.
            gaps_added_.store(added + 1, std::memory_order_release);
            pending_gap_ = 0;
            missing_.store(0, std::memory_order_relaxed);
            gap_open = true;
        }
    }
    if (room < wanted || !gap_open) {
        pending_gap_ += wanted;
        missing_.store(pending_gap_, std::memory_order_relaxed);
    } else {
        std::size_t place{};
        for (const auto& source : options_.sources)
            for (unsigned side = 0; side < source.channels; ++side, ++place) {
                const auto input = std::size_t{source.first} + side;
                const auto* from = inputs && input < count ? inputs[input] : nullptr;
                auto at = static_cast<std::size_t>(head % capacity_);
                for (std::size_t i = 0; i < wanted; ++i) {
                    queue_[at * stride_ + place] = from ? from[i] : 0.0f;
                    if (++at == capacity_) at = 0;
                }
            }
        queued_.store(head + wanted, std::memory_order_release);
    }
    received_.store(received + wanted, std::memory_order_relaxed);
    if (tail_ != ~std::uint64_t{}) tail_ -= wanted;
    if (received + wanted == options_.limit) full_.store(true, std::memory_order_relaxed);
    if (tail_ == 0 || received + wanted == options_.limit) ended_.store(true, std::memory_order_release);
}

void TakeRecorder::conclude(std::uint64_t tail) noexcept {
    if (tail_ != ~std::uint64_t{} && tail != 0) return;
    tail_ = std::min(tail, tail_);
    if (tail_ == 0) ended_.store(true, std::memory_order_release);
}

void TakeRecorder::write_audio(std::uint64_t frames) {
    auto from = taken_.load(std::memory_order_relaxed);
    while (frames) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(frames, write_frames));
        if (failure_.empty()) try {
            if (options_.before_write) options_.before_write();
            for (auto& file : files_) {
                file->block.clear();
                for (std::size_t i = 0; i < count; ++i) {
                    const auto at = static_cast<std::size_t>((from + i) % capacity_) * stride_ + file->first;
                    for (unsigned side = 0; side < file->channels; ++side) file->block.push_back(queue_[at + side]);
                }
                file->append(file->block);
            }
            written_ += count;
        } catch (const std::exception& error) {
            failure_ = error.what();
            failed_.store(true, std::memory_order_release);
        }
        from += count;
        frames -= count;
        taken_.store(from, std::memory_order_release);
    }
}

std::uint64_t TakeRecorder::write_silence(std::uint64_t frames) {
    std::uint64_t done{};
    while (frames && failure_.empty()) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(frames, write_frames));
        try {
            for (auto& file : files_) {
                file->block.assign(count * file->channels, 0.0f);
                file->append(file->block);
            }
            written_ += count;
            done += count;
        } catch (const std::exception& error) {
            failure_ = error.what();
            failed_.store(true, std::memory_order_release);
        }
        frames -= count;
    }
    return done;
}

void TakeRecorder::complete_pass() {
    const auto& [delay, length, least] = options_.passes;
    const auto played = static_cast<std::int64_t>(written_) - delay;
    if (!length || played < static_cast<std::int64_t>(length)) return;
    const auto rest = static_cast<std::uint64_t>(played) % length;
    if (rest && rest >= least && length - rest <= options_.limit - std::min(options_.limit, written_)) completed_ = write_silence(length - rest);
}

void TakeRecorder::run(std::stop_token stop) {
    auto next_header = std::chrono::steady_clock::now() + header_period;
    for (;;) {
        // Read before the queue, so that nothing queued before the end can be missed.
        const bool last = ended_.load(std::memory_order_acquire) || stop.stop_requested();
        const auto head = queued_.load(std::memory_order_acquire);
        for (;;) {
            const auto taken = taken_.load(std::memory_order_relaxed);
            const auto gap = gaps_taken_.load(std::memory_order_relaxed);
            if (gap != gaps_added_.load(std::memory_order_acquire)) {
                const auto next = gaps_[gap % gap_capacity];
                if (next.at <= head) {
                    write_audio(next.at - taken);
                    lost_ += write_silence(next.frames);
                    gaps_taken_.store(gap + 1, std::memory_order_release);
                    continue;
                }
            }
            write_audio(head - taken);
            break;
        }
        if (last) break;
        if (const auto now = std::chrono::steady_clock::now(); now >= next_header && failure_.empty()) {
            // What is on the disk stays readable if this process ends here.
            for (auto& file : files_) {
                file->header(written_);
                file->stream.flush();
            }
            next_header = now + header_period;
        }
        std::this_thread::sleep_for(disk_period);
    }
    lost_ += write_silence(missing_.load(std::memory_order_relaxed));
    complete_pass();
    for (auto& file : files_) {
        std::error_code error;
        file->stream.clear();
        file->stream.close();
        // A refused write can leave the files with different lengths.
        fs::resize_file(file->path, header_bytes(WaveSamples::float32) + written_ * file->channels * sizeof(float), error);
        try {
            repair_take(file->path);
            flush_project_file(file->path);
        } catch (const std::exception& reason) {
            if (failure_.empty()) failure_ = reason.what();
            failed_.store(true, std::memory_order_release);
        }
    }
    ready_.store(true, std::memory_order_release);
}

bool repair_take(const fs::path& path) {
    std::array<char, 58> head{};
    static_assert(sizeof(head) == 58);
    std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
    if (!file.read(head.data(), static_cast<std::streamsize>(head.size()))) return false;
    const auto little = [&](std::size_t at, unsigned count) {
        std::uint64_t value{};
        for (unsigned i = 0; i < count; ++i) value |= std::uint64_t{static_cast<unsigned char>(head[at + i])} << (8 * i);
        return value;
    };
    const auto channels = static_cast<unsigned>(little(22, 2)), rate = static_cast<unsigned>(little(24, 4));
    if (channels < 1 || channels > max_audio_asset_channels || rate < min_audio_asset_rate || rate > max_audio_asset_rate) return false;
    // Only a file that a TakeRecorder wrote: its header equals one made from its own layout.
    const auto expected = wave_header(WaveSamples::float32, rate, channels, little(54, 4));
    if (!std::equal(expected.begin(), expected.end(), head.begin(), head.end())) return false;
    const auto stride = std::uint64_t{channels} * sizeof(float);
    const auto frames = std::min((fs::file_size(path) - head.size()) / stride, longest_take_frames(channels));
    const auto complete = wave_header(WaveSamples::float32, rate, channels, frames * stride);
    file.seekp(0);
    if (!file.write(complete.data(), static_cast<std::streamsize>(complete.size())).flush())
        throw Error(ErrorCode::io, "Cannot complete the recording. Check free space and access to its folder");
    file.close();
    fs::resize_file(path, head.size() + frames * stride);
    return frames != 0;
}

std::optional<TakePlacement> place_take(const TempoIndex& timing, Tick origin, std::int64_t delay, std::uint64_t frames) {
    return place_take(timing, origin, {max_tick}, timing.frame(origin).value, delay, frames);
}

std::optional<TakePlacement> place_take(const TempoIndex& timing, Tick from, Tick to, std::uint64_t began, std::int64_t delay,
                                        std::uint64_t frames) {
    // The arrangement frame that the first sample answers. It can lie before the start of the song.
    const auto first = static_cast<std::int64_t>(began) - delay;
    const auto end = std::min(first + static_cast<std::int64_t>(frames), static_cast<std::int64_t>(timing.frame(to).value));
    auto start = from;
    if (static_cast<std::int64_t>(timing.frame(from).value) < first) {
        // The take starts later, usually between two ticks. It begins at the next tick and leaves out what comes before.
        start = timing.tick({static_cast<std::uint64_t>(first)});
        while (static_cast<std::int64_t>(timing.frame(start).value) < first && start.value < max_tick) ++start.value;
    }
    const auto at = static_cast<std::int64_t>(timing.frame(start).value);
    if (at < first || at >= end) return {};
    return TakePlacement{start, static_cast<std::uint64_t>(at - first), static_cast<std::uint64_t>(end - at)};
}

LoopTakes loop_takes(std::int64_t delay, std::uint64_t length, std::uint64_t frames, std::uint64_t completed, std::size_t most) {
    LoopTakes result;
    if (!length || !most) return result;
    const auto size = static_cast<std::int64_t>(length), end = static_cast<std::int64_t>(frames);
    // A negative delay leaves the first pass without its beginning.
    auto at = delay;
    while (at < 0) at += size;
    for (; at + size <= end; at += size) result.offsets.push_back(static_cast<std::uint64_t>(at));
    result.passes = result.offsets.size();
    if (result.passes > most) result.offsets.erase(result.offsets.begin(), result.offsets.end() - static_cast<std::ptrdiff_t>(most));
    if (!result.offsets.empty())
        result.chosen = static_cast<std::uint32_t>(result.offsets.size() - (completed && result.offsets.size() > 1 ? 2 : 1));
    return result;
}

struct RecordingStore::Impl {
    fs::path folder;
    std::optional<ProjectWriterLock> lock;
    std::vector<fs::path> recovered;
};

RecordingStore::RecordingStore(const fs::path& root) : impl_(std::make_unique<Impl>()) {
    if (root.empty()) throw Error(ErrorCode::io, "The folder of the user's application data is unknown");
    try {
        fs::create_directories(root);
        std::vector<fs::path> earlier;
        for (const auto& entry : fs::directory_iterator(root))
            if (entry.is_directory() && !entry.is_symlink() && entry.path().filename().string().size() == 32) earlier.push_back(entry.path());
        impl_->folder = root / random_id();
        fs::create_directory(impl_->folder);
        validate_recovery_directory(impl_->folder);
        impl_->lock.emplace(impl_->folder / "writer");
        for (const auto& folder : earlier) {
            std::vector<fs::path> files;
            {
                std::optional<ProjectWriterLock> owner;
                try { owner.emplace(folder / "writer"); }
                catch (const Error&) { continue; } // Its KJ is still running.
                for (const auto& entry : fs::directory_iterator(folder)) {
                    if (!entry.is_regular_file() || entry.is_symlink() || entry.path().extension() != ".wav") continue;
                    files.push_back(entry.path());
                }
                for (const auto& file : files) {
                    std::error_code error;
                    bool sound{};
                    try { sound = repair_take(file); }
                    catch (const std::exception&) { continue; } // Stays where it is.
                    if (!sound) {
                        // An armed track that never received audio has a header and nothing else.
                        if (fs::file_size(file, error) == header_bytes(WaveSamples::float32) && !error) fs::remove(file, error);
                        continue;
                    }
                    const auto target = impl_->folder / file.filename();
                    if (fs::exists(target, error)) continue;
                    fs::rename(file, target, error);
                    if (!error) impl_->recovered.push_back(target);
                }
            }
            bool empty = true;
            std::error_code error;
            for (const auto& entry : fs::directory_iterator(folder, error)) empty &= entry.path().extension() != ".wav";
            if (empty) fs::remove_all(folder, error);
        }
    } catch (const fs::filesystem_error& error) {
        throw Error(ErrorCode::io, "Cannot use the recordings folder: " + error.code().message());
    }
    std::ranges::sort(impl_->recovered, {}, [](const fs::path& path) { return path.filename(); });
}

RecordingStore::~RecordingStore() {
    std::error_code error;
    bool empty = true;
    for (const auto& entry : fs::directory_iterator(impl_->folder, error)) empty &= entry.path().extension() != ".wav";
    impl_->lock.reset();
    if (empty && !error) fs::remove_all(impl_->folder, error);
}

const fs::path& RecordingStore::folder() const noexcept { return impl_->folder; }
const std::vector<fs::path>& RecordingStore::recovered() const noexcept { return impl_->recovered; }

} // namespace kj
