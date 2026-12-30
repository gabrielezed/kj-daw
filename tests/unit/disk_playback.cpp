#include <catch2/catch_test_macros.hpp>

#include <kj/composition.hpp>
#include <kj/asset_media.hpp>
#include <kj/disk_playback.hpp>
#include <kj/memory_budget.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/scratch_file.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <random>
#include <thread>

using namespace kj;

namespace {

struct BudgetOverride {
    explicit BudgetOverride(std::uint64_t bytes) { override_audio_memory_budget(bytes); }
    ~BudgetOverride() { override_audio_memory_budget(0); }
};

std::vector<float> noise(std::uint64_t frames, unsigned channels, unsigned seed) {
    std::vector<float> samples(static_cast<std::size_t>(frames * channels));
    std::minstd_rand random(seed);
    for (auto& sample : samples) sample = static_cast<float>(random() % 20'001) / 100'000.0f - 0.1f;
    return samples;
}

// Too small for the samples and large enough for the peak cache.
constexpr std::uint64_t small_budget = 1024 * 1024;

// `held` is what the caller knows to be in memory. The smallest budget that takes the recording beside what other tests still hold sends it to the disk.
std::shared_ptr<const AudioAssetContent> on_disk(unsigned rate, unsigned channels, const std::vector<float>& samples,
                                                 std::uint64_t held = 0) {
    for (std::uint64_t bytes = small_budget + held;; bytes += small_budget / 4) {
        const BudgetOverride budget(bytes);
        try {
            auto content = AssetMedia::create(rate, channels, samples);
            REQUIRE(content->on_disk());
            return content;
        } catch (const Error&) {
            if (bytes > std::uint64_t{1} << 32) throw;
        }
    }
}

std::uint64_t only_id(Session& session, const Command& command) {
    const Command commands[]{command};
    const auto result = session.commit(session.snapshot().revision, commands);
    if (!result.created_assets.empty()) return result.created_assets.front().value;
    return result.created.empty() ? 0 : result.created.front();
}

bool wait_ready(const DiskSchedule& schedule, std::uint64_t frame, std::uint64_t count) {
    for (int i = 0; i < 5000; ++i) {
        if (schedule.ready(frame, count)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// A song with a whole stereo recording at another rate, pieces of it, one of them backwards, and a mono one with fades.
Project song(const std::shared_ptr<const AudioAssetContent>& stereo, const std::shared_ptr<const AudioAssetContent>& mono) {
    Session session(Project{"Disk", 120'000, 1, {}});
    const AudioAssetId first{only_id(session, AdmitAudioAsset{"Stereo", stereo})}, second{only_id(session, AdmitAudioAsset{"Mono", mono})};
    const TrackId one{only_id(session, AddTrack{"One"})}, two{only_id(session, AddTrack{"Two"})};
    const auto half = stereo->metadata().frames / 2;
    only_id(session, AddAudioRegion{one, first, {}, 0, half});
    const AudioRegionId back{only_id(session, AddAudioRegion{one, first, {960 * 24}, half - 1000, half})};
    only_id(session, SetRegionProperties{back, 0, false, true, 0});
    only_id(session, AddAudioRegion{two, second, {480}, 12'345, mono->metadata().frames - 12'345});
    return *session.snapshot().project;
}

} // namespace

TEST_CASE("ADR-130 a recording that does not fit in memory is the same on the disk", "[disk][assets]") {
    const auto samples = noise(500'001, 2, 3);
    const auto memory = AssetMedia::create(48'000, 2, samples);
    REQUIRE_FALSE(memory->on_disk());
    const auto bytes = memory->encoded();
    // Other samples, because a recording that is in memory already is not loaded again.
    auto changed = samples;
    changed.back() = 0.5f;
    const auto disk = on_disk(48'000, 2, changed);
    CHECK(std::ranges::equal(disk->samples(), changed));
    auto expected = bytes;
    const auto last = std::bit_cast<std::uint32_t>(0.5f);
    for (unsigned i = 0; i < 4; ++i) expected[expected.size() - 4 + i] = static_cast<std::uint8_t>(last >> (8 * i));
    CHECK(disk->encoded() == expected);
    CHECK(disk->summarize(1, 100, 400'000) == memory->summarize(1, 100, 400'000));
    CHECK(disk->memory_bytes() < memory->memory_bytes() / 8);

    std::vector<float> part(1000);
    REQUIRE(disk->read(777, part));
    CHECK(std::ranges::equal(part, std::span(changed).subspan(777, 1000)));
    CHECK_FALSE(disk->read(changed.size() - 10, part));

    // A device gets a copy that never waits.
    const auto held = disk->resident_samples();
    CHECK(held.data() != disk->samples().data());
    CHECK(std::ranges::equal(held, changed));
    CHECK(disk->resident_samples().data() == held.data());
    CHECK(disk->memory_bytes() > held.size_bytes());
    CHECK(memory->resident_samples().data() == memory->samples().data());
}

TEST_CASE("ADR-130 without room in memory and on the disk a recording is refused", "[disk][assets]") {
    const BudgetOverride budget(small_budget);
    struct Folder {
        Folder() { override_scratch_folder(std::filesystem::temp_directory_path() / "kj-missing-scratch-folder"); }
        ~Folder() { override_scratch_folder({}); }
    } folder;
    try {
        (void)AssetMedia::create(48'000, 1, noise(500'000, 1, 5));
        FAIL("The recording was admitted");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::limit);
        CHECK(std::string(error.what()).find("disk for temporary files") != std::string::npos);
    }
}

TEST_CASE("ADR-130 playback from the disk equals playback from memory", "[disk][audio]") {
    const auto project = song(on_disk(44'100, 2, noise(1'000'000, 2, 7)), on_disk(48'000, 1, noise(700'000, 1, 8)));
    const auto catalog = make_application_devices();
    DiskReader reader;
    auto plan = prepare_playback(project, 48'000, catalog);
    REQUIRE(plan.regions.size() == 3);
    reader.follow(plan, {});
    REQUIRE(plan.disk);
    const auto mix = prepare_mix(project, plan, false);
    const auto waits = std::make_unique<MixScratch>(), live = std::make_unique<MixScratch>();
    live->realtime = true;
    std::array<float, playback_block> a{}, b{}, c{}, d{};
    double heard{};
    bool same = true;
    const auto compare = [&](std::uint64_t frame, std::size_t count) {
        plan.disk->frame.store(frame);
        REQUIRE(wait_ready(*plan.disk, frame, count));
        const auto of = [count](auto& block) { return std::span(block).first(count); };
        std::ranges::fill(a, 0.0f); std::ranges::fill(b, 0.0f); std::ranges::fill(c, 0.0f); std::ranges::fill(d, 0.0f);
        (void)mix_stereo(plan, mix, frame, of(a), of(b), *waits);
        reader.enter();
        (void)mix_stereo(plan, mix, frame, of(c), of(d), *live);
        reader.leave();
        same = same && a == c && b == d;
        for (const auto value : a) heard += std::abs(static_cast<double>(value));
    };
    for (std::uint64_t frame = 0; frame < plan.frames; frame += playback_block) compare(frame, playback_block);
    CHECK(same);
    CHECK(heard > 1000);
    // Jumps, also backwards.
    std::minstd_rand random(4);
    for (int i = 0; i < 100; ++i) compare(random() % plan.frames, 1 + random() % playback_block);
    CHECK(same);
    CHECK(reader.take_misses() == 0);
}

TEST_CASE("ADR-130 a loop is ready before it wraps, and a late disk leaves silence", "[disk][audio]") {
    const auto project = song(on_disk(48'000, 2, noise(1'600'000, 2, 17)), on_disk(48'000, 1, noise(1'500'000, 1, 18)));
    const auto catalog = make_application_devices();
    DiskReader reader;
    auto plan = prepare_playback(project, 48'000, catalog);
    reader.follow(plan, {});
    auto& disk = *plan.disk;
    disk.loop_start.store(200'000);
    disk.loop_end.store(900'000);
    disk.frame.store(890'000);
    reader.wake();
    REQUIRE(wait_ready(disk, 890'000, 60'000));
    CHECK(wait_ready(disk, 200'000, 48'000));

    // Nothing is read for a place that nobody announced.
    const auto mix = prepare_mix(project, plan, false);
    const auto live = std::make_unique<MixScratch>();
    live->realtime = true;
    std::array<float, playback_block> left{}, right{};
    REQUIRE_FALSE(disk.ready(500'000, playback_block));
    reader.enter();
    (void)mix_stereo(plan, mix, 500'000, left, right, *live);
    reader.leave();
    CHECK(std::ranges::all_of(left, [](float value) { return value == 0.0f; }));
    unsigned misses{};
    for (int i = 0; i < 1000 && !misses; ++i) {
        misses = reader.take_misses();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(misses > 0);
}

TEST_CASE("ADR-130 blocks leave memory while the audio thread jumps and plans change", "[disk][audio]") {
    const auto project = song(on_disk(48'000, 2, noise(1'600'000, 2, 27)), on_disk(48'000, 1, noise(1'500'000, 1, 28)));
    const auto catalog = make_application_devices();
    DiskReader reader;
    auto first = std::make_shared<PlaybackPlan>(prepare_playback(project, 48'000, catalog));
    reader.follow(*first, {});
    const auto mix = prepare_mix(project, *first, false);
    std::atomic<bool> finished{};
    std::jthread audio([&] {
        const auto live = std::make_unique<MixScratch>();
        live->realtime = true;
        std::minstd_rand random(9);
        std::array<float, playback_block> left{}, right{};
        for (int jump = 0; jump < 60; ++jump) {
            auto frame = random() % first->frames;
            for (int i = 0; i < 40; ++i, frame += playback_block) {
                reader.enter();
                first->disk->frame.store(frame);
                (void)mix_stereo(*first, mix, frame, left, right, *live);
                reader.leave();
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
        finished.store(true);
    });
    while (!finished.load()) {
        auto other = prepare_playback(project, 48'000, catalog);
        reader.follow(other, {960 * 8});
        CHECK(other.regions.front().stream == first->regions.front().stream);
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
}

TEST_CASE("ADR-130 a recording on the disk is heard alone", "[disk][audio]") {
    const auto samples = noise(400'000, 2, 37);
    const AudioAsset asset{{1}, "Long", {}, on_disk(48'000, 2, samples)};
    auto listed = asset;
    listed.metadata = asset.content->metadata();
    DiskReader reader;
    CHECK_FALSE(reader.follow(AssetMedia::create(48'000, 2, noise(1000, 2, 38)), 48'000, 0, 1000));
    AssetAudition part;
    part.part = FrameRange{100'000, 300'000};
    const auto disk = reader.follow(listed.content, 48'000, 100'000, 300'000);
    REQUIRE(disk);
    const auto live = prepare_asset_audition(listed, 48'000, part, disk->spans.front().stream), waits = prepare_asset_audition(listed, 48'000, part);
    REQUIRE(live.frames == waits.frames);
    bool same = true;
    for (std::uint64_t frame = 0; frame < live.frames; frame += 5000) {
        disk->frame.store(frame);
        REQUIRE(wait_ready(*disk, frame, 5000));
        std::vector<float> a(5000), b(5000);
        reader.enter();
        live.add(frame, a);
        reader.leave();
        waits.add(frame, b);
        same = same && a == b;
    }
    CHECK(same);
}

// Not in CI: 1.4 GB on the disk, and as long as it sounds. On Linux, KJ_COLD_CACHE names a command
// that empties the file cache.
TEST_CASE("ADR-130 a large session plays in real time from the disk", "[.][disk-long]") {
    constexpr unsigned rate = 48'000, tracks = 24, block = 128;
    constexpr std::uint64_t frames = std::uint64_t{rate} * 300;
    Session session(Project{"Large", 120'000, 1, {}});
    for (unsigned i = 0; i < tracks; ++i) {
        const AudioAssetId asset{only_id(session, AdmitAudioAsset{"Take", on_disk(rate, 1, noise(frames, 1, 100 + i), i * frames / 3)})};
        only_id(session, AddAudioRegion{TrackId{only_id(session, AddTrack{"Track"})}, asset, {}, 0, frames});
    }
    const auto& project = *session.snapshot().project;
    const auto catalog = make_application_devices();
    DiskReader reader;
    auto plan = prepare_playback(project, rate, catalog);
#ifndef _WIN32
    if (const auto* empty = std::getenv("KJ_COLD_CACHE")) REQUIRE(std::system(empty) == 0);
#endif
    reader.follow(plan, {});
    const auto mix = prepare_mix(project, plan, false);
    const auto live = std::make_unique<MixScratch>();
    live->realtime = true;
    std::array<float, block> left{}, right{};
    using Clock = std::chrono::steady_clock;
    std::chrono::duration<double, std::milli> slowest{}, longest_start{};
    std::minstd_rand random(3);
    for (int part = 0; part < 6; ++part) {
        auto frame = part ? random() % (frames - 10 * rate) : 0;
        plan.disk->frame.store(frame);
        reader.wake();
        const auto pressed = Clock::now();
        while (!plan.disk->ready(frame, rate / 2)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        longest_start = std::max<std::chrono::duration<double, std::milli>>(longest_start, Clock::now() - pressed);
        auto due = Clock::now();
        for (unsigned i = 0; i < 8 * rate / block; ++i, frame += block) {
            const auto began = Clock::now();
            reader.enter();
            plan.disk->frame.store(frame);
            (void)mix_stereo(plan, mix, frame, left, right, *live);
            reader.leave();
            slowest = std::max<std::chrono::duration<double, std::milli>>(slowest, Clock::now() - began);
            due += std::chrono::nanoseconds(std::uint64_t{block} * 1'000'000'000 / rate);
            std::this_thread::sleep_until(due);
        }
    }
    const auto misses = reader.take_misses();
    WARN("Longest start " << longest_start.count() << " ms, slowest block " << slowest.count() << " ms of " << 1000.0 * block / rate << ", late blocks " << misses);
    CHECK(misses == 0);
}
