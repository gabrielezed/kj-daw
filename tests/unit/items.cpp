// AUDIO-002 item properties: gain, mute, reverse and colour.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/media_services.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <random>
#include <ranges>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

// Mono PCM16 at 8 kHz from explicit samples.
std::shared_ptr<const AudioAssetContent> wave(const std::vector<std::int16_t>& levels) {
    const auto frames = static_cast<std::uint32_t>(levels.size());
    const auto path = fs::current_path() / ("items-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(static_cast<std::uint16_t>(levels[n]));
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

DeviceCatalog empty() { return DeviceCatalog{std::span<const InstrumentProvider* const>{}, {}}; }

std::vector<float> mix_left(const Project& project, std::size_t frames) {
    const auto catalog = empty();
    const auto plan = prepare_playback(project, 8000, catalog);
    const auto mix = prepare_mix(project, plan, true);
    auto scratch = std::make_unique<MixScratch>();
    std::vector<float> out;
    std::array<float, 64> l{}, r{};
    for (std::uint64_t first = 0; first < frames; first += l.size()) {
        mix_stereo(plan, mix, first, l, r, *scratch);
        out.insert(out.end(), l.begin(), l.end());
    }
    return out;
}

// A rising ramp of 8000 frames at 8 kHz, 120 BPM: 960 ticks = 4000 frames.
Snapshot ramp(Session& session) {
    std::vector<std::int16_t> levels(8000);
    for (std::size_t i = 0; i < levels.size(); ++i) levels[i] = static_cast<std::int16_t>(i * 4);
    auto state = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Ramp", wave(levels)}, AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id;
    return session.commit(state.revision, std::array<Command, 1>{AddAudioRegion{track, {1}, {0}, 0, 8000}}).state;
}

TEST_CASE("Item gain, mute and reverse shape playback", "[unit][items][audio]") {
    const auto catalog = empty();
    Session session(Project{"Items", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    const auto plain = mix_left(*state.project, 8000);
    const auto set = [&](int gain, bool muted, bool reversed) {
        state = session.commit(state.revision, std::array<Command, 1>{SetRegionProperties{region, gain, muted, reversed, 0x336699}}).state;
        return mix_left(*state.project, 8000);
    };
    const auto quieter = set(-600, false, false);
    CHECK(quieter[4000] == Catch::Approx(plain[4000] * 0.501187f).epsilon(1e-3));
    const auto silent = set(0, true, false);
    CHECK(std::ranges::all_of(silent, [](float v) { return v == 0.0f; }));
    const auto backwards = set(0, false, true);
    CHECK(backwards[0] == Catch::Approx(plain[7999]).margin(1e-4));
    CHECK(backwards[7999] == Catch::Approx(plain[0]).margin(1e-4));
    CHECK(state.project->tracks[0].regions[0].colour == 0x336699);
    const Command bad = SetRegionProperties{region, max_gain + 1, false, false, 0};
    CHECK_THROWS_AS(session.commit(state.revision, std::span(&bad, 1)), Error);
}

TEST_CASE("Splitting a reversed item keeps the audible order", "[unit][items][audio]") {
    const auto catalog = empty();
    Session session(Project{"Split", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SetRegionProperties{region, 0, false, true, 0}}).state;
    const auto whole = mix_left(*state.project, 8000);
    state = session.commit(state.revision, std::array<Command, 1>{SplitAudioRegion{region, {960}}}).state;
    const auto& parts = state.project->tracks[0].regions;
    REQUIRE(parts.size() == 2);
    CHECK(parts[0].offset == 4000);
    CHECK(parts[1].offset == 0);
    CHECK(parts[1].reversed);
    const auto split = mix_left(*state.project, 8000);
    for (std::size_t i = 0; i < 8000; i += 97) CHECK(split[i] == Catch::Approx(whole[i]).margin(1e-4));
}

TEST_CASE("Item properties survive save, load and the edit API", "[unit][items]") {
    const auto catalog = empty();
    Session session(Project{"Persist", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id.value;
    std::istringstream edit("KJ-EDIT 1\naudio-regions.set-properties " + std::to_string(region) + " -350 1 1 16711680\n"
                            "audio-regions.set-group " + std::to_string(region) + " 7\n"
                            "audio-regions.set-take-gain " + std::to_string(region) + " 250\n");
    state = session.commit(state.revision, read_batch(edit)).state;
    const auto& item = state.project->tracks[0].regions[0];
    CHECK(item.gain == -350);
    CHECK(item.muted);
    CHECK(item.reversed);
    CHECK(item.colour == 0xff0000);
    CHECK(item.group == 7);
    CHECK(item.take_gain == 250);
    std::stringstream file;
    write_project(file, *state.project);
    unsigned format{};
    const auto loaded = read_project(file, &format);
    CHECK(format == project_format_version);
    CHECK(loaded.tracks[0].regions == state.project->tracks[0].regions);
}

TEST_CASE("Amended edits undo as one step", "[unit][items]") {
    const auto catalog = empty();
    Session session(Project{"Amend", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SplitAudioRegion{region, {960}}}).state;
    const auto tail = state.project->tracks[0].regions[1].id;
    state = session.amend(state.revision, std::array<Command, 1>{RemoveAudioRegion{tail}}).state;
    CHECK(state.project->tracks[0].regions.size() == 1);
    state = session.undo(state.revision);
    REQUIRE(state.project->tracks[0].regions.size() == 1);
    CHECK(state.project->tracks[0].regions[0].frames == 8000);
}

TEST_CASE("Split pieces stay in the item group", "[unit][items]") {
    const auto catalog = empty();
    Session session(Project{"Group", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 2>{SetRegionGroup{region, 3}, SplitAudioRegion{region, {960}}}).state;
    REQUIRE(state.project->tracks[0].regions.size() == 2);
    CHECK(state.project->tracks[0].regions[1].group == 3);
}

} // namespace

namespace {
using namespace kj;

TEST_CASE("Glue renders items into one asset that plays the same", "[unit][items]") {
    const auto catalog = empty();
    Session session(Project{"Glue", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 3>{SetRegionProperties{region, -600, false, true, 0},
                                                                  SetRegionFades{region, 400, 800},
                                                                  SplitAudioRegion{region, {960}}}).state;
    const auto before = mix_left(*state.project, 8000);
    const auto& parts = state.project->tracks[0].regions;
    const auto glued = glue_regions(*state.project, parts);
    CHECK(glued.rate == 8000);
    CHECK(glued.channels == 1);
    CHECK(glued.start == Tick{0});
    REQUIRE(glued.samples.size() == 8000);
    const auto content = AssetMedia::create(glued.rate, glued.channels, glued.samples);
    CHECK(content->metadata().frames == 8000);
    state = session.commit(state.revision, std::array<Command, 1>{AdmitAudioAsset{"Glued", content}}).state;
    const auto asset = state.project->assets.back().id;
    const auto track = state.project->tracks[0].id;
    std::vector<Command> swap{RemoveAudioRegion{parts[0].id}, RemoveAudioRegion{parts[1].id},
                              AddAudioRegion{track, asset, glued.start, 0, 8000}};
    state = session.commit(state.revision, swap).state;
    REQUIRE(state.project->tracks[0].regions.size() == 1);
    const auto after = mix_left(*state.project, 8000);
    for (std::size_t i = 0; i < 8000; i += 37) CHECK(after[i] == Catch::Approx(before[i]).margin(1e-4));
}

TEST_CASE("Normalization sets the take gain from the item's own peak", "[unit][items]") {
    const auto catalog = empty();
    Session session(Project{"Normalize", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SplitAudioRegion{region, {960}}}).state;
    const auto head = state.project->tracks[0].regions[0];
    const auto gain = normalized_take_gain(*state.project, head);
    // The first half peaks at 15996 / 32768, about -6.23 dBFS.
    CHECK(gain == 623);
    state = session.commit(state.revision, std::array<Command, 1>{SetTakeGain{head.id, gain}}).state;
    const auto mixed = mix_left(*state.project, 4000);
    const auto peak = std::ranges::max(mixed | std::views::transform([](float v) { return std::abs(v); }));
    CHECK(peak == Catch::Approx(1.0f).margin(0.02f));
    CHECK(state.project->tracks[0].regions[1].take_gain == 0);
}

TEST_CASE("Item and asset levels are readable as Normalize Items reads them", "[unit][items][coverage]") {
    const auto catalog = empty();
    Session session(Project{"Levels", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SplitAudioRegion{region, {960}}}).state;
    const auto& project = *state.project;
    const auto head = project.tracks[0].regions[0];
    const auto levels = measure_levels(*project.assets[0].content, head.offset, head.frames);
    // The first half of the ramp peaks at 15996 / 32768.
    CHECK(levels.peak == Catch::Approx(15996.0f / 32768.0f).epsilon(1e-6));
    REQUIRE(levels.channels.size() == 1);
    CHECK(levels.channels[0].low == 0.0f);
    CHECK(levels.rms == Catch::Approx(levels.channels[0].rms));
    CHECK(levels.rms > 0.25f);
    CHECK(levels.rms < levels.peak);
    CHECK(normalization_take_gain(levels.peak) == normalized_take_gain(project, head));
    CHECK(normalization_take_gain(levels.peak, -300) == normalized_take_gain(project, head, -300));
    CHECK(normalization_take_gain(0.0f) == 0);

    // The text API reports the same values and the take gain Normalize would set.
    std::ostringstream item;
    write_item_levels(item, project, head);
    CHECK(item.str().starts_with("{\"peak\":0.48815918,\"rms\":"));
    CHECK(item.str().find(",\"normalizeTakeGain\":623,\"channels\":[{\"low\":0,\"high\":0.48815918,") != std::string::npos);
    std::ostringstream all;
    write_project_item_levels(all, project);
    CHECK(all.str().starts_with("{\"items\":[{\"track\":\"" + std::to_string(project.tracks[0].id.value) + "\",\"region\":\"" +
                                std::to_string(head.id.value) + "\",\"levels\":" + item.str() + "},"));
    std::ostringstream asset;
    write_audio_asset(asset, project.assets[0]);
    CHECK(asset.str().find(",\"levels\":{\"peak\":0.97644043,") != std::string::npos);

    // Unavailable audio has no levels.
    auto missing = project;
    missing.assets[0].content = nullptr;
    std::ostringstream absent;
    write_item_levels(absent, missing, head);
    CHECK(absent.str() == "null");
    std::ostringstream absent_asset;
    write_audio_asset(absent_asset, missing.assets[0]);
    CHECK(absent_asset.str().ends_with(",\"levels\":null,\"tempo\":null}"));
}

TEST_CASE("Alternate takes swap, follow splits and persist", "[unit][items]") {
    const auto catalog = empty();
    Session session(Project{"Takes", 120'000, 1, {}}, catalog);
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    std::vector<std::int16_t> flat(9000, 1000);
    for (std::size_t i = 0; i < flat.size(); ++i) flat[i] = static_cast<std::int16_t>(i);
    state = session.commit(state.revision, std::array<Command, 1>{AdmitAudioAsset{"Second", wave(flat)}}).state;
    const auto second = state.project->assets.back().id;
    const auto original = mix_left(*state.project, 8000);
    std::istringstream edit("KJ-EDIT 1\naudio-regions.add-take " + std::to_string(region.value) + " " +
                            std::to_string(second.value) + " 1000 1\n");
    state = session.commit(state.revision, read_batch(edit)).state;
    auto item = state.project->tracks[0].regions[0];
    CHECK(item.asset == second);
    CHECK(item.offset == 1000);
    CHECK(item.take == 1);
    REQUIRE(item.takes.size() == 1);
    CHECK(item.takes[0].asset == AudioAssetId{1});
    const auto swapped = mix_left(*state.project, 8000);
    CHECK(swapped[100] == Catch::Approx(1100.0f / 32768.0f).margin(1e-4));
    // A split keeps every take aligned to the same timeline position.
    state = session.commit(state.revision, std::array<Command, 1>{SplitAudioRegion{region, {960}}}).state;
    const auto tail = state.project->tracks[0].regions[1];
    CHECK(tail.offset == 5000);
    CHECK(tail.takes[0].offset == 4000);
    state = session.commit(state.revision, std::array<Command, 1>{SelectTake{tail.id, 0}}).state;
    CHECK(state.project->tracks[0].regions[1].asset == AudioAssetId{1});
    CHECK(state.project->tracks[0].regions[1].offset == 4000);
    const auto comped = mix_left(*state.project, 8000);
    CHECK(comped[100] == Catch::Approx(swapped[100]).margin(1e-5));
    CHECK(comped[6000] == Catch::Approx(original[6000]).margin(1e-5));
    std::stringstream file;
    write_project(file, *state.project);
    unsigned format{};
    const auto loaded = read_project(file, &format);
    CHECK(format == project_format_version);
    CHECK(loaded.tracks[0].regions == state.project->tracks[0].regions);
    state = session.commit(state.revision, std::array<Command, 1>{RemoveTake{tail.id, 0, false}}).state;
    CHECK(state.project->tracks[0].regions[1].asset == second);
    CHECK(state.project->tracks[0].regions[1].takes.empty());
    CHECK_THROWS(session.commit(state.revision, std::array<Command, 1>{RemoveTake{tail.id, 0, false}}));
}

} // namespace

namespace {
using namespace kj;

std::vector<Command> text_batch(const std::string& text) {
    std::istringstream input("KJ-EDIT 1\n" + text);
    return read_batch(input);
}

std::string id_text(std::uint64_t value) { return std::to_string(value); }

TEST_CASE("Public glue renders, swaps and restores items in one transaction", "[unit][items][coverage]") {
    const auto catalog = empty();
    Session session(Project{"Glue API", 120'000, 1, {}}, catalog, application_media_services());
    auto state = ramp(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 4>{SetRegionProperties{region, -600, false, true, 0},
                                                                  SetRegionFades{region, 400, 800},
                                                                  SplitAudioRegion{region, {960}}, AddTrack{"B"}}).state;
    const auto other = state.project->tracks[1].id;
    state = session.commit(state.revision, std::array<Command, 1>{AddAudioRegion{other, {1}, {480}, 0, 2000}}).state;
    const auto before = state;
    const auto head = state.project->tracks[0].regions[0].id;
    const auto tail = state.project->tracks[0].regions[1].id;
    const auto lone = state.project->tracks[1].regions[0].id;
    const auto expected = mix_left(*state.project, 8000);
    // The desktop helper and the public command render the same audio.
    const auto reference = glue_regions(*state.project, state.project->tracks[0].regions);
    const auto glue = text_batch("audio-regions.glue " + id_text(head.value) + ',' + id_text(tail.value) + '\n');

    // Preview reports the outcome without changing the session.
    const auto previewed = session.preview(state.revision, glue);
    CHECK(previewed.created.size() == 1);
    CHECK(previewed.created_assets.size() == 1);
    CHECK(session.snapshot().project == before.project);
    CHECK(session.snapshot().revision == before.revision);

    const auto committed = session.commit(state.revision, glue);
    const auto& project = *committed.state.project;
    REQUIRE(project.tracks[0].regions.size() == 1);
    REQUIRE(project.tracks[1].regions.size() == 1);
    REQUIRE(committed.created.size() == 1);
    REQUIRE(committed.created_assets.size() == 1);
    const auto& glued = project.tracks[0].regions[0];
    CHECK(glued.id.value == committed.created.front());
    CHECK(glued.asset == committed.created_assets.front());
    CHECK(glued.start == Tick{0});
    CHECK(glued.offset == 0);
    CHECK(glued.frames == 8000);
    const auto* asset = find_asset(project, glued.asset);
    REQUIRE(asset);
    CHECK(asset->name == "Ramp (glued)");
    REQUIRE(asset->content);
    const auto samples = asset->content->samples();
    REQUIRE(samples.size() == reference.samples.size());
    for (std::size_t i = 0; i < samples.size(); i += 53) CHECK(samples[i] == Catch::Approx(reference.samples[i]).margin(1e-4));
    const auto after = mix_left(project, 8000);
    for (std::size_t i = 0; i < 8000; i += 37) CHECK(after[i] == Catch::Approx(expected[i]).margin(1e-4));

    // One undo step restores the items; the asset table keeps its allocator so identities are not reused.
    const auto undone = session.undo(committed.state.revision);
    CHECK(undone.project->tracks == before.project->tracks);
    CHECK(undone.project->assets.size() == before.project->assets.size());
    const auto redone = session.redo(undone.revision);
    CHECK(*redone.project == project);

    // Persisted glued audio reopens with the same sound.
    const auto directory = fs::current_path() / ("glue-" + std::to_string(std::random_device{}()));
    REQUIRE(fs::create_directory(directory));
    save_project(directory / "glued.kj", project);
    const auto reopened = load_project(directory / "glued.kj");
    REQUIRE(reopened.tracks[0].regions.size() == 1);
    REQUIRE(find_asset(reopened, reopened.tracks[0].regions[0].asset)->availability() == AssetAvailability::available);
    const auto restored = mix_left(reopened, 8000);
    for (std::size_t i = 0; i < 8000; i += 37) CHECK(restored[i] == Catch::Approx(expected[i]).margin(1e-4));
    std::error_code ignored;
    fs::remove_all(directory, ignored);

    // Rejections leave the session unchanged.
    const auto revision = redone.revision;
    const auto glued_id = id_text(glued.id.value);
    for (const auto& invalid : {"audio-regions.glue " + glued_id + ',' + id_text(lone.value) + '\n',
                                "audio-regions.glue " + glued_id + ',' + glued_id + '\n',
                                "audio-regions.glue " + id_text(head.value) + '\n'}) {
        const auto commands = text_batch(invalid);
        CHECK_THROWS_AS(session.commit(revision, commands), Error);
        CHECK(session.snapshot().revision == revision);
    }
    for (const auto* malformed : {"audio-regions.glue 0\n", "audio-regions.glue \n", "audio-regions.glue 5,,6\n"})
        CHECK_THROWS_AS(text_batch(malformed), Error);

    // A client without derived media cannot glue, and says so.
    Session bare(Project{project}, catalog);
    const auto bare_glue = text_batch("audio-regions.glue " + glued_id + '\n');
    CHECK_THROWS_AS(bare.preview(bare.snapshot().revision, bare_glue), Error);

    // Discovery publishes the item list with its bounds.
    std::ostringstream discovery;
    write_discovery(discovery, catalog, Discovery::routing);
    CHECK(discovery.str().find("\"name\":\"audio-regions.glue\",\"input\":\"regions:audioRegionIds\"") != std::string::npos);
    CHECK(discovery.str().find("{\"name\":\"regions\",\"type\":\"audioRegionIds\",\"required\":true,"
                               "\"encoding\":\"comma-separated IDs\",\"minItems\":1,\"maxItems\":1024}") != std::string::npos);
}

} // namespace
