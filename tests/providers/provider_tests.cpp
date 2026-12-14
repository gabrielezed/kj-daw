#include "test_provider.hpp"

#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <sstream>

TEST_CASE("A separately registered device can use the whole canonical signal and edit path", "[architecture][audio][contract]") {
    using namespace kj;
    const auto catalog = test::provider_test_catalog();
    std::ostringstream declaration;
    write_discovery(declaration, catalog, Discovery::devices);
    CHECK(declaration.str().find("test.pulse") != std::string::npos);
    CHECK(declaration.str().find("Three quarters") != std::string::npos);

    Project project{"Provider test", 120'000, 4, {{{1}, "Pulses", {{{2}, "Clip", {}, {960}, {1}}}}},
        {{{1}, "Notes", {960}, {{{3}, {{}, {960}, 69, 100}}}}}, 2};
    Session session(project, catalog);
    std::istringstream edit("KJ-EDIT 1\ndevices.assign-instrument 1 \"test.pulse\"\n"
        "devices.set-parameter 1 \"amplitude\" \"f:0.375\"\n"
        "devices.set-parameter 1 \"width\" \"i:32\"\ntracks.set-pan 1 -1000\n");
    const auto commands = read_batch(edit);
    const auto candidate = session.preview(0, commands);
    CHECK(*session.snapshot().project == project);
    const auto committed = session.commit(0, commands);
    REQUIRE(*candidate.state.project == *committed.state.project);
    const auto audio = render_production_signal(*committed.state.project, {}, catalog).audio;
    REQUIRE(audio.is_stereo);
    REQUIRE(audio.stereo.size() == 48'000);
    CHECK(audio.stereo[0] == 12288);
    CHECK(audio.stereo[1] == 0);
    CHECK(audio.stereo[46] == 12288);
    CHECK(audio.stereo[48] == -12288);
    const std::array<Command, 1> invalid{SetDeviceParameter{{1}, "width", std::int32_t{8}}};
    CHECK_THROWS_AS(session.commit(1, invalid), Error);
    CHECK(session.snapshot().revision == 1);
    CHECK(*session.undo(1).project == project);
    CHECK(*session.redo(2).project == *committed.state.project);
    std::stringstream wire;
    auto opaque_project = *committed.state.project;
    opaque_project.tracks.front().instrument.opaque = std::vector<std::uint8_t>(500, 0xd5);
    write_project(wire, opaque_project);
    auto reopened = read_project(wire);
    CHECK(reopened == opaque_project);

    const DeviceCatalog no_provider;
    Session missing(reopened, no_provider);
    CHECK_THROWS_AS(missing.commit(0, invalid), Error);
    const std::array<Command, 1> mute{SetTrackMute{{1}, true}};
    CHECK(missing.commit(0, mute).state.project->tracks.front().instrument == reopened.tracks.front().instrument);
    CHECK(*missing.undo(1).project == reopened);
    CHECK(prepare_playback(reopened, 48'000, no_provider).unavailable == std::vector<TrackId>{{1}});
    CHECK_THROWS_AS(render_production_signal(reopened, {}, no_provider), Error);
    CHECK(render_production_signal(reopened, {}, catalog).audio.stereo == audio.stereo);
}
