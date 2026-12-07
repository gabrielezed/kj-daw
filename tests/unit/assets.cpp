#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <fstream>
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
    invalid[20] = 3; // IEEE float is outside this decoder's contract.
    put(source, invalid);
    CHECK_THROWS_AS(AssetMedia::import(source), Error);
    invalid = wave;
    invalid[32] = 1;
    put(source, invalid);
    CHECK_THROWS_AS(AssetMedia::import(source), Error);
    const std::vector<std::uint8_t> oversized(max_audio_asset_bytes + 1);
    put(source, oversized);
    try {
        (void)AssetMedia::import(source);
        FAIL("Oversized input was admitted");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::limit);
    }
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
} // namespace
