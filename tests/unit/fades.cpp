// AUDIO-002 region fades and crossfades: commands, persistence, API and playback.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <numbers>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

// Mono PCM16 at 8 kHz holding one level.
std::shared_ptr<const AudioAssetContent> constant(std::uint32_t frames, std::int16_t level) {
    const auto path = fs::current_path() / ("automation-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(static_cast<std::uint16_t>(level));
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

// One track with a constant 0.5 region of 8000 frames at 8 kHz, 120 BPM (960 ticks = 4000 frames).
Snapshot faded(Session& session) {
    auto state = session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Hold", constant(8000, 16384)}, AddTrack{"A"}}).state;
    const auto track = state.project->tracks[0].id;
    return session.commit(state.revision, std::array<Command, 1>{AddAudioRegion{track, {1}, {0}, 0, 8000}}).state;
}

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

TEST_CASE("Region fades follow edits and validate their lengths", "[unit][fades]") {
    const auto catalog = empty();
    Session session(Project{"Fades", 120'000, 1, {}}, catalog);
    auto state = faded(session);
    const auto region = state.project->tracks[0].regions[0].id;
    const auto rejects = [&](Command command) {
        CHECK_THROWS_AS(session.commit(state.revision, std::span(&command, 1)), Error);
    };
    rejects(SetRegionFades{region, 8001, 0});
    rejects(SetRegionFades{region, 5000, 4000});
    state = session.commit(state.revision, std::array<Command, 1>{SetRegionFades{region, 1000, 2000}}).state;
    CHECK(state.project->tracks[0].regions[0].fade_in == 1000);

    // Trimming 600 frames off the start shortens the fade-in by the same amount.
    state = session.commit(state.revision, std::array<Command, 1>{TrimAudioRegion{region, {144}, 600, 7400}}).state;
    CHECK(state.project->tracks[0].regions[0].fade_in == 400);
    CHECK(state.project->tracks[0].regions[0].fade_out == 2000);

    // A split gives the head the fade-in and the tail the fade-out.
    state = session.commit(state.revision, std::array<Command, 1>{SplitAudioRegion{region, {960}}}).state;
    const auto& parts = state.project->tracks[0].regions;
    REQUIRE(parts.size() == 2);
    CHECK(parts[0].fade_in == 400);
    CHECK(parts[0].fade_out == 0);
    CHECK(parts[1].fade_in == 0);
    CHECK(parts[1].fade_out == 2000);
}

TEST_CASE("Region fades survive save, load and the edit API", "[unit][fades]") {
    const auto catalog = empty();
    Session session(Project{"Persist", 120'000, 1, {}}, catalog);
    auto state = faded(session);
    const auto region = state.project->tracks[0].regions[0].id.value;
    std::istringstream edit("KJ-EDIT 1\naudio-regions.set-fades " + std::to_string(region) + " 250 750\n");
    state = session.commit(state.revision, read_batch(edit)).state;
    CHECK(state.project->tracks[0].regions[0].fade_in == 250);
    CHECK(state.project->tracks[0].regions[0].fade_out == 750);
    std::stringstream file;
    write_project(file, *state.project);
    unsigned format{};
    const auto loaded = read_project(file, &format);
    CHECK(format == project_format_version);
    CHECK(loaded.tracks[0].regions == state.project->tracks[0].regions);
}

TEST_CASE("Fades shape the region with an equal-power curve", "[unit][fades][audio]") {
    const auto catalog = empty();
    Session session(Project{"Shape", 120'000, 1, {}}, catalog);
    auto state = faded(session);
    const auto region = state.project->tracks[0].regions[0].id;
    state = session.commit(state.revision, std::array<Command, 1>{SetRegionFades{region, 1000, 1000}}).state;
    const auto out = mix_left(*state.project, 8064);
    const auto full = 16384.0f / 32768.0f;
    CHECK(out[0] == 0.0f);
    CHECK(std::abs(out[500] - full * std::sin(std::numbers::pi_v<float> / 4)) < 1e-3f);
    CHECK(std::abs(out[4000] - full) < 1e-4f);
    CHECK(std::abs(out[7500] - full * std::sin(std::numbers::pi_v<float> / 4)) < 2e-3f);
    CHECK(out[7999] < 0.002f);
    for (std::size_t i = 1; i < 1000; ++i) REQUIRE(out[i] >= out[i - 1]);
}

TEST_CASE("Overlapping fades crossfade at constant power", "[unit][fades][audio]") {
    const auto catalog = empty();
    Session session(Project{"Cross", 120'000, 1, {}}, catalog);
    auto state = faded(session);
    const auto track = state.project->tracks[0].id;
    const auto first = state.project->tracks[0].regions[0].id;
    // A: frames 0..4000 fading out over its last 1000. B starts at frame 3000 (tick 720) and fades in over 1000.
    state = session.commit(state.revision, std::array<Command, 3>{TrimAudioRegion{first, {0}, 0, 4000},
        AddAudioRegion{track, {1}, {720}, 0, 4000}, SetRegionFades{first, 0, 1000}}).state;
    const auto second = state.project->tracks[0].regions[1].id;
    state = session.commit(state.revision, std::array<Command, 1>{SetRegionFades{second, 1000, 0}}).state;
    const auto out = mix_left(*state.project, 7040);
    const auto full = 16384.0f / 32768.0f;
    // The same material summed with sin and cos gains peaks at sqrt(2) mid-overlap and is full at both ends.
    CHECK(std::abs(out[2999] - full) < 3e-3f);
    CHECK(std::abs(out[3500] - full * std::numbers::sqrt2_v<float>) < 3e-3f);
    CHECK(std::abs(out[4000] - full) < 3e-3f);
}

} // namespace
