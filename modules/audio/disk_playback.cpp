#include <kj/disk_playback.hpp>

#include <kj/playback.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <new>
#include <ranges>
#include <utility>

namespace kj {
namespace {

constexpr auto period = std::chrono::milliseconds(20);
constexpr std::size_t reads_per_pass = 32; // Then the playhead is looked at again.

std::size_t block_count(const AudioAssetMetadata& media) {
    return static_cast<std::size_t>((media.frames + DiskStream::block_frames - 1) / DiskStream::block_frames);
}

std::size_t block_samples(const AudioAssetMetadata& media, std::size_t index) {
    const auto first = std::uint64_t{index} * DiskStream::block_frames;
    return static_cast<std::size_t>(std::min<std::uint64_t>(DiskStream::block_frames, media.frames - first)) * media.channels;
}

// Visits the blocks that a span reads between two output frames, in the order in which they sound, until `use` returns false.
bool visit_span(const DiskSpan& span, unsigned rate, std::uint64_t from, std::uint64_t to, auto&& use) noexcept {
    from = std::max(from, span.begin);
    to = std::min(to, span.end);
    if (from >= to || !span.frames) return true;
    const auto source_rate = span.stream->content().metadata().rate;
    const auto at = [&](std::uint64_t frame) { return (frame - span.origin) * source_rate / rate; };
    const auto first = at(from);
    if (first >= span.frames) return true;
    // The next source frame is read too, for the interpolation.
    const auto last = std::min(at(to - 1) + 1, span.frames - 1);
    const auto low = span.reversed ? span.offset + span.frames - 1 - last : span.offset + first;
    const auto high = span.reversed ? span.offset + span.frames - 1 - first : span.offset + last;
    const auto low_block = low / DiskStream::block_frames, high_block = high / DiskStream::block_frames;
    for (auto step = std::uint64_t{}; step <= high_block - low_block; ++step) {
        const auto block = span.reversed ? high_block - step : low_block + step;
        // Source frames from the first one that sounds until this block is reached.
        const auto edge = block * DiskStream::block_frames;
        const auto distance = step == 0 ? 0 : span.reversed ? high - (edge + DiskStream::block_frames - 1) : edge - low;
        if (!use(static_cast<std::size_t>(block), static_cast<double>(from) / rate + static_cast<double>(distance) / source_rate)) return false;
    }
    return true;
}

// The same for a schedule, over the end of a loop. `use` gets the stream, the block and the seconds from now.
bool visit(const DiskSchedule& schedule, std::uint64_t from, std::uint64_t count, auto&& use) noexcept {
    const auto loop_start = schedule.loop_start.load(), loop_end = schedule.loop_end.load();
    const bool loops = loop_end > loop_start;
    if (loops && from >= loop_end) from = loop_start;
    double passed{};
    while (count) {
        const auto to = loops ? std::min(loop_end, from + count) : from + count;
        const auto start = static_cast<double>(from) / schedule.rate;
        for (const auto& span : schedule.spans) {
            if (span.begin >= to) break;
            if (!visit_span(span, schedule.rate, from, to, [&](std::size_t block, double seconds) {
                    return use(*span.stream, block, passed + seconds - start);
                })) return false;
        }
        passed += static_cast<double>(to - from) / schedule.rate;
        count -= to - from;
        from = loop_start;
        // What a short loop repeats is already there.
        if (loops && passed * schedule.rate >= static_cast<double>(2 * (loop_end - loop_start))) break;
    }
    return true;
}

} // namespace

DiskStream::DiskStream(std::shared_ptr<const AudioAssetContent> content)
    : content_(std::move(content)), blocks_(block_count(content_->metadata())) {}

DiskStream::~DiskStream() {
    for (auto& block : blocks_) delete[] block.load();
}

bool DiskSchedule::ready(std::uint64_t from, std::uint64_t count) const noexcept {
    return visit(*this, from, count, [](const DiskStream& stream, std::size_t block, double) { return stream.block(block) != nullptr; });
}

void DiskSchedule::wait(std::stop_token stop) const {
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (!ready(frame.load(), rate) && !stop.stop_requested() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
}

DiskReader::~DiskReader() {
    worker_.request_stop();
    if (worker_.joinable()) worker_.join();
}

std::shared_ptr<DiskStream> DiskReader::stream(const std::shared_ptr<const AudioAssetContent>& content) {
    for (const auto& entry : streams_)
        if (auto found = entry.lock(); found && found->content_ == content) return found;
    auto made = std::make_shared<DiskStream>(content);
    streams_.push_back(made);
    return made;
}

void DiskReader::start(const std::shared_ptr<DiskSchedule>& schedule) {
    std::ranges::stable_sort(schedule->spans, {}, &DiskSpan::begin);
    schedules_.push_back(schedule);
    woken_ = true;
    if (!worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { run(stop); });
}

void DiskReader::follow(PlaybackPlan& plan, Tick at) {
    if (std::ranges::none_of(plan.regions, [](const PreparedRegion& item) { return !item.prepared && item.content->on_disk(); })) return;
    auto schedule = std::make_shared<DiskSchedule>();
    schedule->rate = plan.rate;
    schedule->frame.store(plan.timing.frame(std::min(at, plan.length)).value);
    {
        std::lock_guard lock(mutex_);
        std::map<const AudioAssetContent*, std::shared_ptr<DiskStream>> known;
        for (auto& item : plan.regions) {
            if (item.prepared || !item.content->on_disk()) continue;
            auto& entry = known[item.content.get()];
            if (!entry) entry = stream(item.content);
            item.stream = entry;
            schedule->spans.push_back({entry, item.begin, item.end, item.origin, item.offset, item.frames, item.reversed});
        }
        start(schedule);
    }
    plan.disk = std::move(schedule);
    changed_.notify_one();
}

std::shared_ptr<DiskSchedule> DiskReader::follow(const std::shared_ptr<const AudioAssetContent>& content, unsigned rate,
                                                 std::uint64_t first, std::uint64_t last) {
    if (!content->on_disk() || first >= last) return {};
    auto schedule = std::make_shared<DiskSchedule>();
    schedule->rate = rate;
    {
        std::lock_guard lock(mutex_);
        schedule->spans.push_back({stream(content), 0, ~std::uint64_t{} / max_audio_asset_rate / 2, 0, first, last - first});
        start(schedule);
    }
    changed_.notify_one();
    return schedule;
}

void DiskReader::wake() {
    {
        std::lock_guard lock(mutex_);
        woken_ = true;
    }
    changed_.notify_one();
}

void DiskReader::run(std::stop_token stop) {
    while (!stop.stop_requested()) {
        bool active = true;
        try { active = pass(); }
        catch (const std::bad_alloc&) {} // What is missing stays silent. The next pass tries again.
        std::unique_lock lock(mutex_);
        const auto woken = [this] { return woken_; };
        if (active) changed_.wait_for(lock, stop, period, woken);
        else changed_.wait(lock, stop, woken);
        woken_ = false;
    }
}

void DiskReader::release() noexcept {
    // Withdrawn while the callback was outside, or in a callback that has ended since: nothing holds the block.
    const auto now = callback_.load();
    std::erase_if(retired_, [now](const Retired& item) { return item.callback % 2 == 0 || item.callback != now; });
}

bool DiskReader::pass() {
    release();
    std::vector<std::shared_ptr<DiskStream>> streams;
    std::vector<std::shared_ptr<DiskSchedule>> schedules;
    {
        std::lock_guard lock(mutex_);
        const auto collect = [](auto& from, auto& into) {
            std::erase_if(from, [&](const auto& entry) {
                auto item = entry.lock();
                if (!item) return true;
                into.push_back(std::move(item));
                return false;
            });
        };
        collect(streams_, streams);
        collect(schedules_, schedules);
    }
    for (const auto& stream : streams)
        if (stream->missed_.exchange(false, std::memory_order_relaxed)) misses_.fetch_add(1);
    if (streams.empty() && retired_.empty()) return false;

    // Nearest first. One place can be wanted by two plans, and by an item more than once.
    std::map<std::pair<DiskStream*, std::size_t>, double> nearest;
    for (const auto& schedule : schedules)
        (void)visit(*schedule, schedule->frame.load(), static_cast<std::uint64_t>(ahead_seconds * schedule->rate),
                    [&](DiskStream& stream, std::size_t block, double seconds) {
                        const auto [entry, added] = nearest.try_emplace({&stream, block}, seconds);
                        if (!added) entry->second = std::min(entry->second, seconds);
                        return true;
                    });
    std::vector<Wanted> wanted;
    wanted.reserve(nearest.size());
    for (const auto& [place, seconds] : nearest) wanted.push_back({seconds, place.first, place.second});
    std::ranges::sort(wanted, {}, &Wanted::seconds);
    std::size_t bytes{}, kept{};
    while (kept < wanted.size()) {
        bytes += block_samples(wanted[kept].stream->content().metadata(), wanted[kept].block) * sizeof(float);
        if (bytes > memory_limit) break;
        ++kept;
    }
    for (const auto& item : wanted | std::views::drop(kept)) nearest.erase({item.stream, item.block});
    wanted.resize(kept);

    for (const auto& stream : streams) {
        const auto unused = [&](std::size_t block) { return !nearest.contains({stream.get(), block}); };
        retired_.reserve(retired_.size() + stream->loaded_.size());
        std::erase_if(stream->loaded_, [&](std::size_t block) {
            if (!unused(block)) return false;
            // Withdraw it first and look at the callback afterwards. A callback that enters later no longer finds it.
            std::unique_ptr<const float[]> samples(stream->blocks_[block].exchange(nullptr));
            retired_.push_back({std::move(samples), callback_.load()});
            return true;
        });
    }
    release();

    std::size_t reads{};
    for (const auto& item : wanted) {
        auto& place = item.stream->blocks_[item.block];
        if (place.load(std::memory_order_relaxed)) continue;
        if (reads++ == reads_per_pass) {
            std::lock_guard lock(mutex_);
            woken_ = true;
            break;
        }
        const auto& content = item.stream->content();
        const auto count = block_samples(content.metadata(), item.block);
        auto samples = std::make_unique_for_overwrite<float[]>(count);
        if (!content.read(std::uint64_t{item.block} * DiskStream::block_frames * content.metadata().channels, {samples.get(), count})) {
            misses_.fetch_add(1);
            continue;
        }
        item.stream->loaded_.push_back(item.block);
        place.store(samples.release());
    }
    return true;
}

} // namespace kj
