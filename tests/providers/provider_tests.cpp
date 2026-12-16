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

TEST_CASE("Sparse inventory and persisted state have independent budgets", "[architecture][contract]") {
    using namespace kj;
    auto provider = test::pulse_fixture();
    provider.sparse_parameters = true;
    std::vector<std::string> ids;
    std::vector<ParameterDescriptor> fields;
    ids.reserve(device_max_descriptors + 1);
    for (std::size_t i = 0; i <= device_max_descriptors; ++i) {
        ids.push_back("p" + std::to_string(10000 + i));
        fields.push_back({ids.back(), "Control", "", ParameterKind::continuous, 0, 1, 0, 0.0});
    }
    provider.parameters = std::span(fields).first(device_max_descriptors);
    DeviceCatalog catalog({&provider}, {});
    auto state = catalog.defaults(provider.id);
    CHECK(state.parameters.empty());
    CHECK((catalog.parameter(state, ids[device_max_descriptors - 1]).id == ids[device_max_descriptors - 1]));
    provider.parameters = fields;
    CHECK_THROWS_AS((DeviceCatalog({&provider}, {})), Error);
    for (std::size_t i = 0; i < device_max_parameters; ++i) state.parameters.push_back({ids[i], 0.75});
    state.opaque = std::vector<std::uint8_t>(device_max_opaque, 0xff);
    CHECK_NOTHROW(validate_device_state(state));
    Project project{"Sparse", 120'000, 2, {{{1}, "Instrument", {}}}};
    project.tracks.front().instrument = state;
    std::stringstream storage;
    write_project(storage, project);
    CHECK(read_project(storage) == project);
    state.parameters.push_back({ids[device_max_parameters], 0.25});
    CHECK_THROWS_AS(validate_device_state(state), Error);
    state.parameters.pop_back();
    state.opaque = std::vector<std::uint8_t>(device_max_opaque + 1, 0);
    CHECK_THROWS_AS(validate_device_state(state), Error);
}

TEST_CASE("Dynamic catalog admission bounds escaped wire discovery", "[architecture][contract]") {
    using namespace kj;
    const std::string escaped(160, '"');
    std::vector<std::string> ids;
    std::vector<ParameterDescriptor> fields;
    ids.reserve(512);
    for (int i = 0; i < 512; ++i) {
        ids.push_back("parameter" + std::to_string(i));
        fields.push_back({ids.back(), escaped, escaped, ParameterKind::continuous, 0, 1, 0, 0.0});
    }
    DeviceCatalog catalog;
    for (const auto id : {"test.first", "test.second", "test.third"}) {
        auto instrument = std::make_shared<InstrumentProvider>(test::pulse_fixture());
        instrument->id = id;
        instrument->sparse_parameters = true;
        instrument->parameters = fields;
        catalog.admit(instrument);
    }
    auto excess = std::make_shared<InstrumentProvider>(test::pulse_fixture());
    excess->id = "test.excess";
    excess->sparse_parameters = true;
    excess->parameters = fields;
    CHECK_THROWS_AS(catalog.admit(excess), Error);
    std::ostringstream wire;
    write_discovery(wire, catalog, Discovery::devices);
    CHECK(wire.str().size() > 1024 * 1024);
    CHECK(wire.str().size() < 2 * 1024 * 1024);
    CHECK(wire.str().find("test.third") != std::string::npos);
    CHECK_FALSE(catalog.find("test.excess"));
}
