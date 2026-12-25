#include "test_provider.hpp"

#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <catch2/catch_test_macros.hpp>
#include <algorithm>
#include <array>
#include <memory>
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

namespace {
// Stands in for a large plug-in. The provider only views its text, so the fixture owns it.
struct GeneratedPlugin {
    std::string id, name;
    std::vector<std::string> ids;
    std::vector<kj::ParameterDescriptor> fields;
    GeneratedPlugin(std::string type, std::size_t count, std::string_view text, std::span<const kj::ParameterChoice> choices = {})
        : id("test." + type), name("Large " + type) {
        ids.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            ids.push_back("p" + std::to_string(10'000 + i));
            fields.push_back({ids.back(), text, "", kj::ParameterKind::continuous, 0, 1, 0, 0.0});
            fields.back().description = text;
            if (choices.empty()) continue;
            fields.back().kind = kj::ParameterKind::choice;
            fields.back().initial = choices.front().value;
            fields.back().maximum = static_cast<double>(choices.size() - 1);
            fields.back().choices = choices;
        }
    }
    std::shared_ptr<kj::InstrumentProvider> provider() const {
        auto result = std::make_shared<kj::InstrumentProvider>(kj::test::pulse_fixture());
        result->id = id;
        result->name = name;
        result->sparse_parameters = true;
        result->parameters = fields;
        result->operations = {};
        return result;
    }
};

std::size_t occurrences(std::string_view text, std::string_view part) {
    std::size_t count = 0;
    for (auto at = text.find(part); at != std::string_view::npos; at = text.find(part, at + part.size())) ++count;
    return count;
}

std::string refusal(auto&& action) {
    try { action(); }
    catch (const kj::Error& error) {
        CHECK(error.code == kj::ErrorCode::limit);
        return error.what();
    }
    return {};
}
}

TEST_CASE("Large plug-ins load in any order and discovery stays within its budget", "[architecture][contract]") {
    using namespace kj;
    const std::string escaped(160, '"');
    std::vector<GeneratedPlugin> plugins;
    for (const auto& [type, count] : {std::pair{"huge", 2048u}, {"large", 1288u}, {"middle", 950u}, {"small", 20u}})
        plugins.emplace_back(type, count, escaped);
    std::vector<std::size_t> order{0, 1, 2, 3};
    constexpr std::size_t budget = 1536 * 1024;
    do {
        DeviceCatalog catalog;
        for (const auto index : order) REQUIRE_NOTHROW(catalog.admit(plugins[index].provider()));
        std::ostringstream full, wire;
        write_discovery(full, catalog, Discovery::devices);
        write_discovery(wire, catalog, Discovery::devices, budget);
        CHECK(full.str().size() > budget);
        CHECK(occurrences(full.str(), "parametersOmitted") == 0);
        CHECK(wire.str().size() < 2 * 1024 * 1024);
        for (const auto& plugin : plugins) CHECK(occurrences(wire.str(), "{\"id\":\"" + plugin.id + "\"") == 1);
        // The largest devices lose their parameters, whatever the loading order.
        CHECK(occurrences(wire.str(), "\"parametersOmitted\":true") == 2);
        CHECK(wire.str().find("\"parameterCount\":2048") != std::string::npos);
        CHECK(wire.str().find("\"parameterCount\":1288") != std::string::npos);
        std::ostringstream types;
        write_instrument_types(types, catalog, false, true, budget);
        CHECK(types.str().size() < budget);
        CHECK(occurrences(types.str(), "\"parametersOmitted\":true") == 2);
    } while (std::ranges::next_permutation(order).found);
}

TEST_CASE("Every parameter of a device can be read in pages and by name", "[architecture][contract]") {
    using namespace kj;
    std::vector<std::string> names;
    std::vector<ParameterChoice> choices;
    for (int i = 0; i < 300; ++i) names.push_back(std::string(150, '"') + std::to_string(1000 + i));
    for (int i = 0; i < 300; ++i) choices.push_back({i, names[static_cast<std::size_t>(i)]});
    // Choices this long end a page before 128 parameters.
    const GeneratedPlugin wide("wide", 100, "Shape", choices), plain("plain", 300, "Cutoff");
    DeviceCatalog catalog;
    catalog.admit(wide.provider());
    catalog.admit(plain.provider());
    for (const auto* plugin : {&wide, &plain}) {
        std::size_t offset = 0, seen = 0, pages = 0;
        for (;;) {
            std::ostringstream out;
            write_device_description(out, catalog, plugin->id, offset);
            const auto page = out.str();
            REQUIRE(page.size() < 1536 * 1024);
            const auto count = occurrences(page, "\"automatable\":");
            REQUIRE(count > 0);
            for (auto i = seen; i < seen + count; ++i) CHECK(page.find('"' + plugin->ids[i] + '"') != std::string::npos);
            seen += count;
            ++pages;
            const std::string_view key = "\"nextOffset\":";
            const auto next = page.substr(page.rfind(key) + key.size());
            if (next == "null}") break;
            offset = std::stoul(next);
            CHECK(offset == seen);
        }
        CHECK(seen == plugin->ids.size());
        CHECK(pages > (plugin == &wide ? 2u : 1u));
    }
    std::ostringstream found, named, none;
    write_device_description(found, catalog, "test.plain", 0, 128, "P10007");
    CHECK(found.str().find("\"role\":\"instrument\"") != std::string::npos);
    CHECK(found.str().ends_with("\"total\":1,\"offset\":0,\"nextOffset\":null}"));
    write_device_description(named, catalog, "test.plain", 0, 1, "cutoff");
    CHECK(named.str().ends_with("\"total\":300,\"offset\":0,\"nextOffset\":1}"));
    write_device_description(none, catalog, "test.plain", 0, 128, "resonance");
    CHECK(none.str().find("\"parameters\":[]") != std::string::npos);
    CHECK_THROWS_AS(write_device_description(none, catalog, "test.absent"), Error);
    CHECK_THROWS_AS(write_device_description(none, catalog, "test.plain", 301), Error);
    CHECK_THROWS_AS(write_device_description(none, catalog, "test.plain", 0, 129), Error);

    const auto native = test::provider_test_catalog();
    std::ostringstream operations;
    write_device_description(operations, native, "test.pulse");
    CHECK(operations.str().find("\"name\":\"device:test.pulse/scale\"") != std::string::npos);
}

TEST_CASE("A refused plug-in is named with the used and available amounts", "[architecture][contract]") {
    using namespace kj;
    const std::string label(160, 'x');
    const std::vector<ParameterChoice> most(16, ParameterChoice{0, label}), excess(24, ParameterChoice{0, label});
    // The most a VST3 plug-in can describe through the host fits one plug-in's allowance.
    DeviceCatalog catalog;
    std::vector<GeneratedPlugin> plugins;
    for (int i = 0; i < 12; ++i) plugins.emplace_back("full" + std::to_string(i), device_max_descriptors, label, most);
    std::string message;
    std::size_t loaded = 0;
    for (; loaded < plugins.size() && message.empty(); ++loaded)
        message = refusal([&] { catalog.admit(plugins[loaded].provider()); });
    INFO(message);
    CHECK(loaded > 8);
    CHECK(message.find("Large full" + std::to_string(loaded - 1)) != std::string::npos);
    CHECK(message.find("131072 KiB") != std::string::npos);
    CHECK(message.find("are available") != std::string::npos);
    CHECK_FALSE(catalog.find("test.full" + std::to_string(loaded - 1)));

    const GeneratedPlugin huge("excess", device_max_descriptors, label, excess);
    message = refusal([&] { DeviceCatalog{}.admit(huge.provider()); });
    INFO(message);
    CHECK(message.find("The plug-in \"Large excess\" needs") != std::string::npos);
    CHECK(message.find("16384 KiB") != std::string::npos);
}

TEST_CASE("A separately registered device declares semantic operations without core changes", "[architecture][contract]") {
    using namespace kj;
    const auto catalog = test::provider_test_catalog();
    std::ostringstream declaration;
    write_discovery(declaration, catalog, Discovery::devices);
    CHECK(declaration.str().find("\"name\":\"device:test.pulse/scale\"") != std::string::npos);
    CHECK(declaration.str().find("\"name\":\"device:test.pulse/duty\"") != std::string::npos);

    Project project{"Operations", 120'000, 4, {}};
    project.tracks.push_back({});
    project.tracks.back().id = {1};
    project.tracks.back().name = "Pulses";
    Session session(project, catalog);
    const auto edit = [](std::string text) {
        std::istringstream input("KJ-EDIT 1\n" + text);
        return read_batch(input);
    };
    const auto assigned = session.commit(0, edit("devices.assign-instrument 1 \"test.pulse\"\n")).state;
    const auto amplitude = [](const Project& project) {
        return std::get<double>(*device_value(project.tracks.front().instrument, "amplitude"));
    };
    // Defaults fill omitted arguments; arguments are typed, bounded and named.
    auto state = session.preview(1, edit("devices.invoke 1 \"scale\" \"none\"\n")).state;
    CHECK(amplitude(*state.project) == 0.125);
    // A number without a type tag takes the kind of the argument.
    CHECK(amplitude(*session.preview(1, edit("devices.invoke 1 \"scale\" \"factor=1\"\n")).state.project) ==
          amplitude(*session.preview(1, edit("devices.invoke 1 \"scale\" \"factor=f:1\"\n")).state.project));
    for (const auto* bad : {"\"factor=f:5\"", "\"factor=i:2\"", "\"gain=f:1\"", "\"factor=f:1,factor=f:1\"", "\"factor\"", "\"factor=5\"", "\"factor=nan\"", "\"factor=\"",
                            "\"\""}) {
        INFO(bad);
        CHECK_THROWS_AS(session.preview(1, edit(std::string("devices.invoke 1 \"scale\" ") + bad + '\n')), Error);
    }
    CHECK_THROWS_AS(session.preview(1, edit("devices.invoke 1 \"missing\" \"none\"\n")), Error);
    // A mutation composes with ordinary edits in one transaction and shares undo.
    const auto committed = session.commit(1, edit("devices.invoke 1 \"scale\" \"factor=f:2\"\n"
                                                  "devices.set-parameter 1 \"width\" \"i:32\"\n")).state;
    CHECK(amplitude(*committed.project) == 0.5);
    CHECK(*session.undo(committed.revision).project == *assigned.project);

    std::ostringstream duty;
    write_device_query(duty, *committed.project, catalog, 1, 0, "duty", "none");
    CHECK(duty.str() == "{\"operation\":\"duty\",\"results\":{\"high\":24}}");
    CHECK_THROWS_AS(write_device_query(duty, *committed.project, catalog, 1, 0, "scale", "none"), Error);
    CHECK_THROWS_AS(write_device_query(duty, *committed.project, catalog, 1, 0, "duty", "factor=f:1"), Error);
    CHECK_THROWS_AS(write_device_query(duty, *committed.project, catalog, 2, 0, "duty", "none"), Error);
}

TEST_CASE("Catalogs reject malformed operation declarations", "[architecture][contract]") {
    using namespace kj;
    const auto& pulse = test::pulse_fixture();
    const auto admit = [&](std::span<const DeviceOperation> operations) {
        auto provider = pulse;
        provider.operations = operations;
        const InstrumentProvider* providers[]{&provider};
        return DeviceCatalog(providers, {});
    };
    const auto query = [](const DeviceOperationContext&) { return std::vector<DeviceParameter>{}; };
    const auto mutate = [](const DeviceOperationContext& context) { return context.state; };
    static constexpr ParameterDescriptor result[]{{"high", "High", "", ParameterKind::integer, 0, 32, 1, std::int32_t{8}}};
    const DeviceOperation valid{"probe", "Probe", "Reports a value", DeviceOperationKind::query, {}, result, {}, false,
                                nullptr, query};
    CHECK_NOTHROW(admit(std::array{valid}));
    auto bad = valid;
    bad.id = "Probe!";
    CHECK_THROWS_AS(admit(std::array{bad}), Error);
    bad = valid;
    bad.description = {};
    CHECK_THROWS_AS(admit(std::array{bad}), Error);
    bad = valid;
    bad.mutate = mutate; // A query with a mutation function.
    CHECK_THROWS_AS(admit(std::array{bad}), Error);
    bad = valid;
    bad.reads_audio = true; // The pulse has no audio bindings.
    CHECK_THROWS_AS(admit(std::array{bad}), Error);
    CHECK_THROWS_AS(admit(std::array{valid, valid}), Error);
    bad = valid;
    bad.kind = DeviceOperationKind::mutation;
    bad.query = nullptr;
    bad.mutate = mutate;
    CHECK_THROWS_AS(admit(std::array{bad}), Error); // A mutation declares no results.
}
