#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/memory_budget.hpp>
#include <kj/scratch_file.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include "../../modules/audio/production_render.hpp"

#include <array>
#include <bit>
#include <fstream>
#include <future>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

struct TestDirectory {
    fs::path path = fs::current_path() / ("audio-asset-test-" + std::to_string(std::random_device{}()));
    TestDirectory() { REQUIRE(fs::create_directory(path)); }
    ~TestDirectory() {
        std::error_code ignored;
        fs::remove(path / "input.wav", ignored);
        fs::remove(path / "second.wav", ignored);
        for (const auto* name : {"first.kj", "copied.kj"}) {
            const auto project = path / name;
            auto recovery = project;
            recovery += ".kj-recovery";
            fs::remove(recovery / "writer", ignored);
            fs::remove(recovery, ignored);
            auto media = project;
            media += ".kj-assets";
            if (fs::exists(media, ignored)) {
                for (const auto& entry : fs::directory_iterator(media, ignored))
                    if (entry.is_regular_file(ignored)) fs::remove(entry.path(), ignored);
                fs::remove(media, ignored);
            }
            fs::remove(project, ignored);
        }
        fs::remove(path, ignored);
    }
};

constexpr std::array<std::uint8_t, 48> wave{
    'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,
    64,31,0,0,128,62,0,0,2,0,16,0,'d','a','t','a',4,0,0,0,0,128,0,64
};

void put(const fs::path& path, std::span<const std::uint8_t> bytes) {
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    REQUIRE(out.good());
}

void append(std::vector<std::uint8_t>& bytes, std::uint32_t value, unsigned width) {
    for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

void append(std::vector<std::uint8_t>& bytes, std::string_view text) { bytes.insert(bytes.end(), text.begin(), text.end()); }

struct WaveFile {
    unsigned encoding{1}, channels{1}, width{2};
    std::size_t format_bytes{16}; // Past 16 the chunk is filled with nonzero bytes.
    std::vector<std::uint8_t> samples;
    std::string_view before{}, after{}; // The data of a JUNK chunk before the samples and of a LIST chunk after them.
    std::uint8_t padding{};

    std::vector<std::uint8_t> bytes() const {
        std::vector<std::uint8_t> out;
        append(out, "RIFF"); append(out, 0, 4); append(out, "WAVE");
        const auto chunk = [&](std::string_view name, std::string_view data) {
            append(out, name); append(out, static_cast<std::uint32_t>(data.size()), 4); append(out, data);
            if (data.size() % 2) out.push_back(0);
        };
        if (!before.empty()) chunk("JUNK", before);
        append(out, "fmt "); append(out, static_cast<std::uint32_t>(format_bytes), 4);
        append(out, encoding, 2); append(out, channels, 2); append(out, 48'000, 4); append(out, 48'000 * channels * width, 4);
        append(out, channels * width, 2); append(out, 8 * width, 2);
        out.resize(out.size() + format_bytes - 16, 0x5a);
        append(out, "data"); append(out, static_cast<std::uint32_t>(samples.size()), 4);
        out.insert(out.end(), samples.begin(), samples.end());
        if (samples.size() % 2) out.push_back(padding);
        if (!after.empty()) chunk("LIST", after);
        const auto size = out.size() - 8;
        for (unsigned i = 0; i < 4; ++i) out[4 + i] = static_cast<std::uint8_t>(size >> (8 * i));
        return out;
    }
};

struct BudgetOverride {
    explicit BudgetOverride(std::uint64_t bytes) { override_audio_memory_budget(bytes); }
    ~BudgetOverride() { override_audio_memory_budget(0); }
};

TEST_CASE("Both SHA-256 implementations agree on every length around a block", "[unit][assets]") {
    std::mt19937 random(7);
    std::vector<std::uint8_t> bytes(100'003);
    for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
    for (std::size_t size = 0; size <= 200; ++size) {
        CAPTURE(size);
        REQUIRE(sha256(std::span(bytes).first(size)) == sha256_portable(std::span(bytes).first(size)));
    }
    CHECK(sha256(bytes) == sha256_portable(bytes));
}

TEST_CASE("A recording keeps its samples once and still returns its exact file", "[unit][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    const auto check = [&](const WaveFile& file, bool once) {
        const auto bytes = file.bytes();
        put(source, bytes);
        const auto content = AssetMedia::import(source);
        CHECK(content->encoded() == bytes);
        CHECK((content->container().size() < file.samples.size()) == once);
        CHECK(content->memory_bytes() >= content->samples().size_bytes());
        CHECK(content->memory_bytes() <= audio_asset_memory(content->metadata()) + (once ? 256 : bytes.size()));
    };
    // Every value of 8, 16 and 24 bits.
    WaveFile every;
    for (unsigned width = 1; width <= 3; ++width) {
        CAPTURE(width);
        every.width = width;
        every.samples.clear();
        const auto count = std::uint32_t{1} << (8 * width);
        every.samples.reserve(std::size_t{count} * width);
        for (std::uint32_t value = 0; value < count; ++value) append(every.samples, value, width);
        check(every, true);
    }
    std::mt19937 random(11);
    WaveFile floats{.encoding = 3, .channels = 2, .width = 4, .samples = {}};
    for (int i = 0; i < 4096; ++i) append(floats.samples, std::bit_cast<std::uint32_t>(static_cast<float>(random()) / 1e9f - 2.0f), 4);
    append(floats.samples, 0x80000000u, 4); // Negative zero.
    append(floats.samples, 1, 4);           // The smallest subnormal number.
    check(floats, true);
    // Floats cannot return 32-bit integers, so the whole file stays.
    WaveFile integers{.width = 4, .samples = {}};
    for (int i = 0; i < 4096; ++i) append(integers.samples, static_cast<std::uint32_t>(random()), 4);
    check(integers, false);
    // Other chunks, and a padding byte that is not zero after an odd number of bytes.
    WaveFile odd{.width = 3, .samples = std::vector<std::uint8_t>(3 * 1001, 0x81), .before = "recorder", .after = "take one", .padding = 0x7f};
    check(odd, true);
}

TEST_CASE("Format chunks of PCM and float files may carry more bytes than they need", "[unit][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    for (const auto width : {2u, 3u, 4u})
        for (const std::size_t size : {16, 18, 40}) {
            CAPTURE(width, size);
            WaveFile file{.encoding = width == 4 ? 3u : 1u, .width = width, .format_bytes = size, .samples = {}};
            for (int i = 0; i < 64; ++i)
                append(file.samples, width == 4 ? std::bit_cast<std::uint32_t>(static_cast<float>(i) / 64) : static_cast<std::uint32_t>(i) << (8 * width - 7), width);
            const auto bytes = file.bytes();
            put(source, bytes);
            const auto content = AssetMedia::import(source);
            CHECK(content->encoded() == bytes);
            for (int i = 0; i < 64; ++i) REQUIRE(content->samples()[static_cast<std::size_t>(i)] == static_cast<float>(i) / 64);
        }
    WaveFile extensible{.encoding = 0xfffe, .format_bytes = 40, .samples = {0, 0}};
    put(source, extensible.bytes());
    CHECK_THROWS_AS(AssetMedia::import(source), Error); // Its extra bytes have a meaning, and these are not valid.
}

TEST_CASE("PCM decoding and SHA-256 are checked against known values", "[unit][assets]") {
    constexpr std::array<std::uint8_t, 3> abc{'a', 'b', 'c'};
    CHECK(sha256(abc) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const std::string two_blocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(sha256(std::span(reinterpret_cast<const std::uint8_t*>(two_blocks.data()), two_blocks.size())) ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    put(source, wave);
    const auto content = AssetMedia::import(source);
    CHECK(content->metadata().rate == 8000);
    CHECK(content->metadata().channels == 1);
    CHECK(content->metadata().frames == 2);
    CHECK(content->metadata().digest == sha256(wave));
    CHECK(std::ranges::equal(content->encoded(), wave));
    CHECK(content->samples()[0] == -1.0f);
    CHECK(content->samples()[1] == 0.5f);
    put(source, std::span(wave).first<47>());
    CHECK_THROWS_AS(AssetMedia::import(source), Error);
    auto invalid = wave;
    invalid[20] = 3; // 16-bit IEEE float is invalid.
    put(source, invalid);
    CHECK_THROWS_AS(AssetMedia::import(source), Error);
    invalid = wave;
    invalid[32] = 1;
    put(source, invalid);
    CHECK_THROWS_AS(AssetMedia::import(source), Error);
    // Test the size guard without allocating or writing gigabytes.
    std::filesystem::resize_file(source, max_audio_asset_bytes + 1);
    try {
        (void)AssetMedia::import(source);
        FAIL("Oversized input was admitted");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::limit);
    }
}

TEST_CASE("Float WAV preserves headroom and rejects nonfinite samples", "[unit][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    auto bytes = wave;
    bytes[20] = 3;
    bytes[28] = 0; bytes[29] = 125;
    bytes[32] = 4; bytes[34] = 32;
    bytes[44] = 0; bytes[45] = 0; bytes[46] = 192; bytes[47] = 63;
    put(source, bytes);
    CHECK(AssetMedia::import(source)->samples()[0] == 1.5f);
    bytes[47] = 127;
    put(source, bytes);
    CHECK_THROWS_AS(AssetMedia::import(source), Error);
}

TEST_CASE("PCM widths and the extensible stereo layout preserve source samples", "[unit][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    for (const auto width : {1u, 2u, 3u, 4u}) {
        std::vector<std::uint8_t> bytes(wave.begin(), wave.begin() + 44);
        bytes.resize(44 + width * 2);
        bytes[4] = static_cast<std::uint8_t>(bytes.size() - 8);
        bytes[28] = static_cast<std::uint8_t>(8000 * width);
        bytes[29] = static_cast<std::uint8_t>(8000 * width >> 8);
        bytes[32] = static_cast<std::uint8_t>(width);
        bytes[34] = static_cast<std::uint8_t>(width * 8);
        bytes[40] = static_cast<std::uint8_t>(width * 2);
        bytes[43 + width] = width == 1 ? 0 : 128;
        bytes[43 + 2 * width] = width == 1 ? 192 : 64;
        put(source, bytes);
        const auto imported = AssetMedia::import(source);
        REQUIRE(imported->samples().size() == 2);
        CHECK(imported->samples()[0] == -1.0f);
        CHECK(imported->samples()[1] == 0.5f);
    }
    std::vector<std::uint8_t> extended(wave.begin(), wave.begin() + 36);
    extended[4] = 64;
    extended[16] = 40;
    extended[20] = 0xfe;
    extended[21] = 0xff;
    extended[22] = 2;
    extended[28] = 0;
    extended[29] = 125;
    extended[32] = 4;
    constexpr std::array<std::uint8_t, 24> pcm_stereo{
        22, 0, 16, 0, 3, 0, 0, 0, 1, 0, 0, 0, 0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113,
    };
    extended.insert(extended.end(), pcm_stereo.begin(), pcm_stereo.end());
    extended.insert(extended.end(), wave.begin() + 36, wave.end());
    put(source, extended);
    const auto stereo = AssetMedia::import(source);
    CHECK(stereo->metadata().channels == 2);
    CHECK(stereo->metadata().frames == 1);
    CHECK(stereo->samples()[0] == -1.0f);
    CHECK(stereo->samples()[1] == 0.5f);
}

TEST_CASE("Concurrent imports either share verified backing or return a bounded busy error", "[unit][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    put(source, wave);
    std::promise<void> start;
    auto ready = start.get_future().share();
    const auto load = [&] {
        ready.wait();
        try {
            return AssetMedia::import(source);
        } catch (const Error& error) {
            if (error.code != ErrorCode::conflict) throw;
            return std::shared_ptr<const AudioAssetContent>{};
        }
    };
    auto first = std::async(std::launch::async, load);
    auto second = std::async(std::launch::async, load);
    start.set_value();
    const auto a = first.get();
    const auto b = second.get();
    REQUIRE((a || b));
    if (a && b) CHECK(a == b);
    CHECK((a ? a : b)->metadata().digest == sha256(wave));
}

TEST_CASE("Asset snapshots survive undo, duplicate names, first save and portable copy", "[persistence][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    const auto second = dir.path / "second.wav";
    const auto first_project = dir.path / "first.kj";
    const auto copy = dir.path / "copied.kj";
    put(source, wave);
    put(second, wave);
    const auto content = AssetMedia::import(source);
    REQUIRE(AssetMedia::import(second) == content);
    Session session(Project{"Audio test", 120'000, 1, {}});
    const Command imports[]{AdmitAudioAsset{"Original", content}, AdmitAudioAsset{"Alias", content}};
    const auto candidate = session.preview(0, imports);
    REQUIRE(candidate.created_assets == std::vector<AudioAssetId>{{1}, {2}});
    CHECK(session.snapshot().project->assets.empty());
    const auto committed = session.commit(0, imports);
    CHECK_THROWS_AS(session.commit(0, imports), Error);
    const auto undone = session.undo(1);
    CHECK(undone.project->assets.empty());
    CHECK(undone.project->next_asset_id == 3);
    const auto redone = session.redo(2);
    CHECK(redone.project->assets[0].content == candidate.state.project->assets[0].content);
    CHECK(fs::remove(source));
    save_project(first_project, *redone.project);
    const auto reopen = load_project(first_project);
    CHECK(reopen == *committed.state.project);
    REQUIRE(reopen.assets[0].content);
    CHECK(reopen.assets[0].content == reopen.assets[1].content);
    CHECK(std::distance(fs::directory_iterator(first_project.string() + ".kj-assets"),
                        fs::directory_iterator()) == 1);
    save_project(copy, reopen);
    const auto managed = fs::path(first_project.string() + ".kj-assets") / content->metadata().digest;
    CHECK(fs::remove(managed));
    CHECK(load_project(first_project).assets[0].availability() == AssetAvailability::missing);
    CHECK(load_project(copy).assets[0].availability() == AssetAvailability::available);
    auto damaged = wave;
    damaged.back() = 0;
    put(managed, damaged);
    CHECK(load_project(first_project).assets[0].availability() == AssetAvailability::corrupt);
    put(source, damaged);
    {
        ProjectStorage store(first_project);
        CHECK_THROWS_AS(store.restore_asset({1}, AssetMedia::import(source)), Error);
        store.restore_asset({2}, AssetMedia::import(second));
    }
    CHECK(load_project(first_project).assets[0].availability() == AssetAvailability::available);
    std::istringstream edit("KJ-EDIT 1\nassets.rename 1 \"Renamed\"\nassets.remove 2\n");
    const auto changed = session.commit(3, read_batch(edit));
    CHECK(changed.state.project->assets[0].name == "Renamed");
    CHECK(changed.state.project->assets.size() == 1);
    CHECK(committed.state.project->assets[1].content == content);
    std::ostringstream page;
    write_asset_page(page, committed.state, {}, 1);
    CHECK(page.str().find("\"nextAfter\":1") != std::string::npos);
}

TEST_CASE("A session over the memory budget plays the rest from the disk", "[persistence][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav", file = dir.path / "first.kj";
    constexpr int recordings = 12;
    constexpr std::uint32_t frames = 48'000;
    std::vector<std::vector<std::uint8_t>> originals;
    {
        Session session(Project{"Large", 120'000, 1, {}});
        for (int i = 0; i < recordings; ++i) {
            WaveFile wave_file{.width = 3, .samples = {}};
            for (std::uint32_t frame = 0; frame < frames; ++frame) append(wave_file.samples, frame * static_cast<std::uint32_t>(i + 1), 3);
            originals.push_back(wave_file.bytes());
            put(source, originals.back());
            const Command commands[]{AdmitAudioAsset{"Take " + std::to_string(i), AssetMedia::import(source)}};
            session.commit(session.snapshot().revision, commands);
        }
        const auto last = session.snapshot().project->assets.back().id;
        const Command track[]{AddTrack{"Voice"}};
        const auto voice = TrackId{session.commit(session.snapshot().revision, track).created.front()};
        const Command region[]{AddAudioRegion{voice, last, {}, 0, frames}};
        session.commit(session.snapshot().revision, region);
        save_project(file, *session.snapshot().project);
    }
    // Loaded by several threads, each recording is the right one.
    {
        const auto project = load_project(file);
        REQUIRE(project.assets.size() == recordings);
        for (std::size_t i = 0; i < recordings; ++i) {
            REQUIRE(project.assets[i].content);
            CHECK(project.assets[i].content->encoded() == originals[i]);
        }
    }
    const auto one = audio_asset_memory(load_project(file).assets.front().metadata);
    const BudgetOverride budget(5 * (one + 1000)); // With the headers of the files.
    const auto project = load_project(file);
    for (std::size_t i = 0; i < recordings; ++i) {
        REQUIRE(project.assets[i].content);
        CHECK(project.assets[i].content->on_disk() == (i >= 5));
        CHECK(project.assets[i].content->encoded() == originals[i]);
    }
    RenderConfig config;
    config.sample_rate = 48'000;
    CHECK_NOTHROW(prepare_production_render(project, config, make_application_devices(), false, {}));
    // The five in memory fill the budget, so an import goes to the disk too.
    originals.back()[100] ^= 1;
    put(source, originals.back());
    CHECK(AssetMedia::import(source)->on_disk());
}

TEST_CASE("A session without room in memory or on the disk says what it needs", "[persistence][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav", file = dir.path / "first.kj";
    std::uint64_t one{};
    {
        Session session(Project{"Large", 120'000, 1, {}});
        for (int i = 0; i < 2; ++i) {
            WaveFile wave_file{.width = 3, .samples = {}};
            for (std::uint32_t frame = 0; frame < 48'000; ++frame) append(wave_file.samples, frame * static_cast<std::uint32_t>(i + 21), 3);
            put(source, wave_file.bytes());
            const auto content = AssetMedia::import(source);
            one = audio_asset_memory(content->metadata());
            const Command commands[]{AdmitAudioAsset{"Take " + std::to_string(i), content}};
            session.commit(session.snapshot().revision, commands);
        }
        const auto last = session.snapshot().project->assets.back().id;
        const Command track[]{AddTrack{"Voice"}};
        const auto voice = TrackId{session.commit(session.snapshot().revision, track).created.front()};
        const Command region[]{AddAudioRegion{voice, last, {}, 0, 48'000}};
        session.commit(session.snapshot().revision, region);
        save_project(file, *session.snapshot().project);
    }
    struct NoFolder {
        explicit NoFolder(const std::filesystem::path& path) { override_scratch_folder(path); }
        ~NoFolder() { override_scratch_folder({}); }
    } folder(dir.path / "missing");
    const BudgetOverride budget(one + 1000); // With the header of its file.
    const auto project = load_project(file);
    CHECK(project.assets[0].availability() == AssetAvailability::available);
    CHECK(project.assets[1].availability() == AssetAvailability::resource_limit);
    RenderConfig config;
    config.sample_rate = 48'000;
    try {
        (void)prepare_production_render(project, config, make_application_devices(), false, {});
        FAIL("The export left out a recording");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::limit);
        CHECK(std::string(error.what()).find("need " + memory_text(2 * one) + ". " + memory_text(one) + " of memory") != std::string::npos);
    }
}

void add_resource_probe(const float& value, const void*, std::uint64_t, std::span<float> output) noexcept {
    for (auto& sample : output) sample += value;
}

PreparedInstrument prepare_resource_probe(const DeviceState&, unsigned, std::span<const ResolvedAudioAsset> inputs) {
    return {std::make_shared<const float>(inputs.front().samples.front()), [](const void* input, NoteRequest request) {
        return PreparedNote::make<float, add_resource_probe>(request.held_frames, *static_cast<const float*>(input));
    }};
}

TEST_CASE("An independent provider receives only its declared immutable resources", "[architecture][audio][assets]") {
    TestDirectory dir;
    const auto source = dir.path / "input.wav";
    put(source, wave);
    constexpr std::array bindings{AudioBindingDescriptor{"in", "Input", true, 1}};
    const InstrumentProvider probe{"test.asset-probe", "Asset Probe", 1, {}, nullptr, nullptr, nullptr,
                                   bindings, prepare_resource_probe};
    const DeviceCatalog catalog{{&probe}, probe.id};
    Session session(Project{"Bindings", 120'000, 1, {}}, catalog);
    const Command setup[]{AdmitAudioAsset{"PCM", AssetMedia::import(source)}, AddTrack{"Track"},
                          BindDeviceAudio{{1}, "in", {1}}, AddClip{{1}, "Pattern", {}, {960}},
                          AddNote{{2}, {{}, {960}, 60, 127}}};
    const auto project = session.commit(0, setup).state.project;
    auto plan = prepare_playback(*project, 8000, catalog);
    REQUIRE(plan.voices.size() == 1);
    std::array<float, 2> block{};
    process_playback(plan, 3, block);
    CHECK(block[0] == -1.0f);
    const Command remove = RemoveAudioAsset{{1}};
    CHECK_THROWS_AS(session.commit(1, std::span{&remove, 1u}), Error);
    CHECK(session.snapshot().project == project);
    std::stringstream wire;
    write_project(wire, *project);
    const auto restored = read_project(wire);
    CHECK(restored == *project);
    CHECK(prepare_playback(restored, 8000, catalog).unavailable == std::vector<TrackId>{{1}});
    CHECK(prepare_playback(restored, 8000, empty_device_catalog).unavailable == std::vector<TrackId>{{1}});
    const Command clear[]{BindDeviceAudio{{1}, "in", {}}, remove};
    CHECK(session.commit(1, clear).state.project->assets.empty());
}
TEST_CASE("Reparenting moves a contiguous subtree in either direction and rejects cycles", "[unit][assets]") {
    Session session(Project{"Tree", 120'000, 1, {}});
    const Command setup[]{AddTrack{"A"}, AddChildTrack{{1}, "B"}, AddChildTrack{{2}, "C"},
                          AddTrack{"D"}, AddChildTrack{{4}, "E"}};
    const auto original = session.commit(0, setup).state.project;
    std::istringstream batch("KJ-EDIT 1\ntracks.set-parent 2 4\n");
    const auto moved = session.commit(1, read_batch(batch)).state.project;
    REQUIRE(moved->tracks[1].id == TrackId{4});
    CHECK(moved->tracks[2].parent == TrackId{4});
    CHECK(moved->tracks[3].parent == TrackId{2});
    CHECK(moved->tracks[4].id == TrackId{5});
    const Command cycle[]{RenameTrack{{1}, "Changed"}, SetTrackParent{{4}, {3}}};
    CHECK_THROWS_AS(session.commit(2, cycle), Error);
    const Command self[]{SetTrackParent{{2}, {2}}};
    CHECK_THROWS_AS(session.commit(2, self), Error);
    CHECK(session.snapshot().project == moved);
    const Command back[]{SetTrackParent{{2}, {1}}};
    CHECK_THROWS_AS(session.commit(1, back), Error);
    CHECK(*session.commit(2, back).state.project == *original);
    CHECK(*session.undo(3).project == *moved);
    CHECK(*session.redo(4).project == *original);
    std::istringstream root("KJ-EDIT 1\ntracks.set-parent 2 0\n");
    const auto detached = session.commit(5, read_batch(root)).state.project;
    CHECK(detached->tracks[3].parent == TrackId{});
    CHECK(detached->tracks[4].parent == TrackId{2});
    std::stringstream wire;
    write_project(wire, *detached);
    CHECK(read_project(wire) == *detached);
}

TEST_CASE("Reparenting respects the depth of every descendant", "[unit][assets]") {
    Session session(Project{"Deep", 120'000, 1, {}});
    std::vector<Command> setup{AddTrack{"Root"}};
    for (std::uint64_t id = 1; id < 7; ++id) setup.emplace_back(AddChildTrack{{id}, "Folder"});
    setup.emplace_back(AddTrack{"Band"});
    setup.emplace_back(AddChildTrack{{8}, "Voice"});
    const auto original = session.commit(0, setup).state.project;
    const Command deep[]{SetTrackParent{{8}, {7}}};
    CHECK_THROWS_AS(session.commit(1, deep), Error);
    CHECK(session.snapshot().project == original);
    const Command allowed[]{SetTrackParent{{8}, {6}}};
    CHECK(session.commit(1, allowed).state.project->tracks[7].parent == TrackId{8});
}

TEST_CASE("Version eight tracks migrate without implied media or ancestry", "[unit][assets]") {
    std::istringstream input("KJ-PROJECT 8\nproject \"Old\" 2 1 3 0\nassets 1 1 0\n"
                             "tempo 1 0 120000\nmeter 2 0 4 4\ntrack 1 \"Old\" 0 0 0 0 \"kj.reference-sine\" 1 0 0\nend\n");
    unsigned version{};
    const auto old = read_project(input, &version);
    REQUIRE(version == 8);
    CHECK(old.tracks.front().parent.value == 0);
    CHECK(old.tracks.front().regions.empty());
}

TEST_CASE("Nested tracks and stereo timeline media use one history and round trip", "[unit][assets]") {
    TestDirectory dir;
    auto stereo = wave;
    stereo[22] = 2;
    stereo[28] = 0;
    stereo[29] = 125;
    stereo[32] = 4;
    put(dir.path / "input.wav", stereo);
    Session session(Project{"Timeline", 120'000, 1, {}});
    const Command setup[]{AdmitAudioAsset{"Stereo", AssetMedia::import(dir.path / "input.wav")}, AddTrack{"Band"}};
    session.commit(0, setup);
    std::istringstream batch("KJ-EDIT 1\ntracks.add-child 1 \"Drums\"\ntracks.set-audio 2 1 960\n");
    const auto project = session.commit(1, read_batch(batch)).state.project;
    REQUIRE(project->tracks.back().parent == TrackId{1});
    auto plan = prepare_playback(*project, 8000, empty_device_catalog);
    REQUIRE(plan.regions.size() == 1);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 3> left{}, right{};
    mix_stereo(plan, prepare_mix(*project, plan, true), 3999, left, right, *scratch);
    CHECK(left[0] == 0.0f);
    CHECK(left[1] == -1.0f);
    CHECK(right[1] == 0.5f);
    CHECK(right[2] == 0.0f);
    std::stringstream wire;
    write_project(wire, *project);
    CHECK(read_project(wire) == *project);
    const Command remove[]{RemoveTrack{{1}}};
    CHECK_THROWS_AS(session.commit(2, remove), Error);
    const Command erase[]{RemoveAudioAsset{{1}}};
    CHECK_THROWS_AS(session.commit(2, erase), Error);
    CHECK(session.snapshot().project == project);
}

TEST_CASE("A refused recording names the one value that is wrong", "[unit][assets]") {
    const auto reason = [](unsigned channels, double rate) -> std::string {
        try {
            require_audio_layout(channels, rate, ErrorCode::format);
        } catch (const Error& error) {
            CHECK(error.code == ErrorCode::format);
            return error.what();
        }
        return {};
    };
    CHECK(reason(2, 48'000).empty());
    CHECK(reason(1, 8'000).empty());
    CHECK(reason(6, 48'000) == "6 channels, at most 2");
    CHECK(reason(0, 48'000) == "0 channels, at most 2");
    CHECK(reason(2, 6'000) == "Sample rate 6000 Hz, expected a whole number from 8000 to 192000");
    CHECK(reason(2, 384'000).starts_with("Sample rate 384000 Hz"));
    CHECK(reason(2, 44'100.5).starts_with("Sample rate 44100.5"));
}

TEST_CASE("StagedAudioImport validates path, format, size and pins the handle against TOCTOU", "[unit][assets]") {
    TestDirectory dir;
    const auto wav = dir.path / "input.wav";
    put(wav, wave);

    auto check_code = [](const auto& fn, ErrorCode expected) {
        try {
            fn();
            FAIL("Expected an error");
        } catch (const Error& error) {
            CHECK(error.code == expected);
        }
    };

    // Valid absolute WAV inspects without decoding, then admits cleanly.
    {
        auto staged = StagedAudioImport::inspect(wav, true, false);
        CHECK(staged.info().format == "WAV");
        CHECK(staged.info().bytes == wave.size());
        CHECK(staged.info().absolute_path == fs::absolute(wav));
        const auto content = staged.admit().content;
        CHECK(content->metadata().rate == 8000);
        CHECK(content->metadata().channels == 1);
        CHECK(content->metadata().frames == 2);
        CHECK(content->metadata().digest == sha256(wave));
    }

    // Reject missing file, directory, relative path, traversal, URLs, globs, non-audio and oversized files.
    check_code([&] { (void)StagedAudioImport::inspect(dir.path / "missing.wav", true, true); }, ErrorCode::missing);
    check_code([&] { (void)StagedAudioImport::inspect(dir.path, true, true); }, ErrorCode::invalid);
    check_code([&] { (void)StagedAudioImport::inspect("relative.wav", true, true); }, ErrorCode::invalid);
    check_code([&] { (void)StagedAudioImport::inspect(dir.path / ".." / "input.wav", true, true); }, ErrorCode::io);
    check_code([&] { (void)StagedAudioImport::inspect("https://example.invalid/a.wav", true, true); }, ErrorCode::invalid);
    check_code([&] { (void)StagedAudioImport::inspect("file:///tmp/a.wav", true, true); }, ErrorCode::invalid);
    check_code([&] { (void)StagedAudioImport::inspect(dir.path / "*.wav", true, true); }, ErrorCode::invalid);
    check_code([&] { (void)StagedAudioImport::inspect(dir.path / "a?.wav", true, true); }, ErrorCode::invalid);

    const auto text = dir.path / "second.wav";
    constexpr std::array<std::uint8_t, 12> plain{'h','e','l','l','o',' ','w','o','r','l','d','\n'};
    put(text, plain);
    check_code([&] { (void)StagedAudioImport::inspect(text, true, true); }, ErrorCode::format);

    // Desktop format sniffing accepts FLAC, Ogg, AIFF and MP3 headers only when allow_desktop_formats is set.
    constexpr std::array<std::uint8_t, 8> flac{'f','L','a','C',0,0,0,34};
    put(text, flac);
    check_code([&] { (void)StagedAudioImport::inspect(text, true, false); }, ErrorCode::format);
    {
        auto staged = StagedAudioImport::inspect(text, true, true);
        CHECK(staged.info().format == "FLAC");
    }
    constexpr std::array<std::uint8_t, 8> ogg{'O','g','g','S',0,2,0,0};
    put(text, ogg);
    CHECK(StagedAudioImport::inspect(text, true, true).info().format == "Ogg Vorbis");
    constexpr std::array<std::uint8_t, 12> aiff{'F','O','R','M',0,0,0,4,'A','I','F','F'};
    put(text, aiff);
    CHECK(StagedAudioImport::inspect(text, true, true).info().format == "AIFF");
    constexpr std::array<std::uint8_t, 10> mp3{'I','D','3',3,0,0,0,0,0,0};
    put(text, mp3);
    CHECK(StagedAudioImport::inspect(text, true, true).info().format == "MP3");

    // Oversized file fails before reading.
    put(text, wave);
    fs::resize_file(text, max_audio_asset_bytes + 1);
    check_code([&] { (void)StagedAudioImport::inspect(text, true, true); }, ErrorCode::limit);

#ifndef _WIN32
    // Symlinks are rejected and a pinned handle detects unlink+replace and in-place resize TOCTOU.
    const auto link = dir.path / "second.wav";
    fs::remove(link);
    fs::create_symlink(wav, link);
    check_code([&] { (void)StagedAudioImport::inspect(link, true, true); }, ErrorCode::io);
    fs::remove(link);

    {
        auto staged = StagedAudioImport::inspect(wav, true, false);
        fs::remove(wav);
        put(wav, plain);
        check_code([&] { (void)staged.admit(); }, ErrorCode::io);
    }
    put(wav, wave);
    {
        auto staged = StagedAudioImport::inspect(wav, true, false);
        fs::resize_file(wav, wave.size() - 4);
        check_code([&] { (void)staged.admit(); }, ErrorCode::format);
    }
#endif
}
} // namespace
