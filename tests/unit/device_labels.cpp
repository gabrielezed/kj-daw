// #244 (ADR-103): labels and preset names say what a device holds, and whether that may have changed.
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/preset_library.hpp>
#include <kj/project_diff.hpp>
#include <kj/project_plan.hpp>
#include <kj/queries.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <random>
#include <sstream>

namespace {
using namespace kj;
using Catch::Matchers::ContainsSubstring;

// Saves presets in a folder that goes away with the test.
struct Folder {
    std::filesystem::path path = std::filesystem::current_path() / ("labels-" + std::to_string(std::random_device{}()));
    ~Folder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};

std::string json(const Value& value) {
    std::ostringstream out;
    write_client_json(out, value);
    return out.str();
}

// The built-in devices and an amplifier that keeps its cabinet where KJ cannot read it, as hosted plug-ins do.
DeviceCatalog catalog() {
    static constexpr ParameterDescriptor parameters[]{{"gain", "Gain", "", ParameterKind::continuous, 0.0, 1.0, 0.5}};
    auto devices = make_application_devices();
    auto provider = std::make_shared<InstrumentProvider>(InstrumentProvider{"test.amplifier", "Amplifier", 1, parameters, nullptr});
    provider->sparse_parameters = true;
    provider->initial_state = [] { return DeviceState{"test.amplifier", 1, {}, {1}}; };
    provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::unique_ptr<RetainedProcessor>{}; };
    devices.admit_effect(std::move(provider));
    return devices;
}

// A guitar track with the amplifier and a compressor, and a track with a synthesizer.
struct Song {
    Folder folder;
    DeviceCatalog devices = catalog();
    std::shared_ptr<PresetLibrary> library = std::make_shared<PresetLibrary>(folder.path);
    std::unique_ptr<Session> session;
    std::string guitar, keys, amplifier, compressor;

    Song() {
        devices.use_presets(library);
        session = std::make_unique<Session>(Project{"Song", 120'000, 1, {}}, devices);
        guitar = run("tracks.add \"Guitar\"");
        keys = run("tracks.add \"Keys\"");
        run("devices.assign-instrument " + keys + " \"kj.poly-synth\"");
        amplifier = run("inserts.add " + guitar + " \"test.amplifier\" 0");
        compressor = run("inserts.add " + guitar + " \"kj.compressor\" 0");
    }
    static std::vector<Command> read(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        return read_batch(input);
    }
    std::string run(const std::string& lines) { return commit(read(lines)); }
    std::string commit(std::span<const Command> commands) {
        const auto result = session->commit(session->snapshot().revision, commands);
        return result.created.empty() ? "" : std::to_string(result.created.front());
    }
    const Project& project() const { return *session->snapshot().project; }
    const Insert& insert(std::size_t index = 0) const { return project().tracks[0].inserts[index]; }
    // Whether the musician described the amplifier as it is now.
    bool current() const { return insert().tags.label.mark == settings_mark(insert().state, insert().value); }
    // What an open plug-in window writes after the musician loaded something.
    void load(std::uint8_t cabinet) {
        const std::array<Command, 1> change{CheckpointInsertState{std::stoull(guitar), insert().id, {"test.amplifier", 1, {}, {cabinet}}}};
        commit(change);
    }
    std::string query(std::string_view kind) const { return json(read_project(kind, project(), devices)); }
    std::string values(const std::string& channel, const std::string& slot) const {
        std::ostringstream out;
        write_device_values(out, find_device(project(), devices, std::stoull(channel), std::stoull(slot)), {});
        return out.str();
    }
};

std::string stored(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}
Project loaded(const std::string& text) {
    std::istringstream input(text);
    return read_project(input);
}
// The fields of one entity that differ, as "name=after".
std::string changes(const Project& before, const Project& after) {
    std::string result;
    for (const auto& entity : diff_projects(before, after).changes)
        for (const auto& field : entity.fields) result += field.name + '=' + field.after.value_or("absent") + ';';
    return result;
}

TEST_CASE("DEV-LABEL a label follows the settings that KJ cannot read", "[contract][labels]") {
    Song song;
    const auto label = "inserts.set-label " + song.guitar + ' ' + song.amplifier;
    CHECK_THAT(song.query("routing"), !ContainsSubstring("\"label\""));
    CHECK_THAT(song.values(song.guitar, song.amplifier), ContainsSubstring("\"hiddenSettings\":true") && ContainsSubstring("ask the musician"));
    CHECK_THAT(song.values(song.guitar, song.compressor), ContainsSubstring("\"hiddenSettings\":false") && !ContainsSubstring("ask the musician"));

    song.load(7);
    song.run(label + " \"Open Back 2x12 \xc3\xa8\"");
    CHECK(song.current());
    const std::string fresh = "\"label\":{\"text\":\"Open Back 2x12 \xc3\xa8\",\"current\":true}";
    for (const auto kind : {"routing", "inserts"}) CHECK_THAT(song.query(kind), ContainsSubstring(fresh));
    CHECK_THAT(song.values(song.guitar, song.amplifier), ContainsSubstring(fresh));

    song.load(9);
    CHECK(song.insert().tags.label.text == "Open Back 2x12 \xc3\xa8");
    const std::string old = "\"label\":{\"text\":\"Open Back 2x12 \xc3\xa8\",\"current\":false,\"changed\":\"hidden\"}";
    for (const auto kind : {"routing", "inserts"}) CHECK_THAT(song.query(kind), ContainsSubstring(old));
    CHECK_THAT(song.values(song.guitar, song.amplifier), ContainsSubstring(old));
    song.session->undo(song.session->snapshot().revision);
    CHECK(song.current());

    // A knob is not the cabinet, and the read says so.
    song.run("inserts.set-parameter " + song.guitar + ' ' + song.amplifier + " \"gain\" \"f:0.25\"");
    CHECK_THAT(song.query("routing"), ContainsSubstring("\"current\":false,\"changed\":\"readable\""));
    song.run(label + " \"Open Back 2x12 \xc3\xa8\""); // The same words again confirm them.
    CHECK(song.current());

    // Bypass, order and other effects do not matter.
    song.run("inserts.bypass " + song.guitar + ' ' + song.amplifier + " 1\ninserts.move " + song.guitar + ' ' + song.compressor + " 0");
    CHECK_THAT(song.query("routing"), ContainsSubstring(fresh));
}

TEST_CASE("DEV-LABEL labels are written, removed and undone in one step", "[contract][labels]") {
    Song song;
    const auto label = "inserts.set-label " + song.guitar + ' ' + song.amplifier;
    const auto before = song.project();
    const auto revision = song.session->snapshot().revision;
    song.run(label + " \"Cabinet\"");
    CHECK(song.session->snapshot().revision == revision + 1);
    song.session->undo(revision + 1);
    CHECK(song.project() == before);
    song.session->redo(revision + 2);
    CHECK(song.insert().tags.label.text == "Cabinet");
    song.run(label + " \"\"");
    CHECK(song.project() == before);
    song.run(label + " \"Cabinet\" 1");
    CHECK_FALSE(song.current());

    CHECK_THROWS_AS(song.run(label + " \"" + std::string(161, 'x') + '"'), Error);
    CHECK_THROWS_AS(song.run("inserts.set-label " + song.guitar + " 999 \"Cabinet\""), Error);
    CHECK_THROWS_AS(song.run("devices.set-label " + song.guitar + " \"Piano\""), Error); // No instrument on that track.
    CHECK(song.insert().tags.label.text == "Cabinet");
}

TEST_CASE("DEV-LABEL an instrument has a label until another one takes its place", "[contract][labels]") {
    Song song;
    const auto instrument = [&]() -> const Track& { return song.project().tracks[1]; };
    song.run("devices.set-label " + song.keys + " \"Verse pad\"");
    for (const auto kind : {"instruments", "resources"})
        CHECK_THAT(song.query(kind), ContainsSubstring("\"label\":{\"text\":\"Verse pad\",\"current\":true}"));
    CHECK_THAT(song.values(song.keys, "0"), ContainsSubstring("\"label\":{\"text\":\"Verse pad\",\"current\":true}"));
    song.run("devices.assign-instrument " + song.keys + " \"kj.poly-synth\""); // The same one keeps its settings.
    CHECK(instrument().instrument_tags.label.text == "Verse pad");
    song.run("devices.set-parameter " + song.keys + " \"decay\" \"333ms\"");
    CHECK_THAT(song.query("instruments"), ContainsSubstring("\"label\":{\"text\":\"Verse pad\",\"current\":false,\"changed\":\"readable\"}"));
    song.run("devices.assign-instrument " + song.keys + " \"kj.sampler\"");
    CHECK(instrument().instrument_tags.empty());
    song.run("devices.set-label " + song.keys + " \"Felt piano\"\ndevices.remove-instrument " + song.keys);
    CHECK(instrument().instrument_tags.empty());
}

TEST_CASE("DEV-LABEL a device remembers the name of the preset applied last", "[contract][labels]") {
    Song song;
    const auto lead = song.library->save("Bright \"Lead\"", true, {"test.amplifier", 1, {}, {5}});
    const auto pad = song.library->save("Pad", false, song.devices.effective(song.project().tracks[1].instrument));
    song.run("inserts.apply-preset " + song.guitar + ' ' + song.amplifier + ' ' + lead.id);
    song.run("devices.apply-preset " + song.keys + ' ' + pad.id);
    CHECK_THAT(song.query("routing"), ContainsSubstring(R"("preset":{"name":"Bright \"Lead\"","current":true})"));
    CHECK_THAT(song.query("instruments"), ContainsSubstring(R"("preset":{"name":"Pad","current":true})"));
    song.library->rename(lead.id, "Other"); // The project keeps the name it saw.
    song.load(6);
    CHECK_THAT(song.query("routing"), ContainsSubstring(R"("preset":{"name":"Bright \"Lead\"","current":false,"changed":"hidden"})"));
    CHECK(loaded(stored(song.project())) == song.project());
}

TEST_CASE("DEV-LABEL files keep labels and older files have none", "[contract][persistence][labels]") {
    Song song;
    const auto plain = song.project();
    song.load(7);
    song.run("inserts.set-label " + song.guitar + ' ' + song.amplifier + " \"Cab \\\"A\\\"\"\ninserts.set-label " + song.guitar + ' ' +
             song.compressor + " \"Vocal\" 1\ndevices.set-label " + song.keys + " \"Pad\"");
    const auto text = stored(song.project());
    CHECK(loaded(text) == song.project());
    Session reopened(loaded(text), song.devices);
    CHECK(json(read_project("routing", *reopened.snapshot().project, song.devices)) == song.query("routing"));

    const auto as_31 = [](std::string file) { return file.replace(0, 13, "KJ-PROJECT 31"); };
    CHECK(loaded(as_31(stored(plain))) == plain);
    CHECK_THROWS_AS(loaded(as_31(text)), Error);
    // One label for each device, right after it.
    const auto at = text.find("insert-label "), end = text.find('\n', at) + 1;
    auto twice = text;
    twice.insert(end, text.substr(at, end - at));
    CHECK_THROWS_AS(loaded(twice), Error);
    auto stray = text;
    stray.insert(text.find("track "), text.substr(at, end - at));
    CHECK_THROWS_AS(loaded(stray), Error);
}

TEST_CASE("DEV-LABEL comparisons show the label and whether it is out of date", "[contract][labels]") {
    Song song;
    const auto first = song.project();
    song.run("inserts.set-label " + song.guitar + ' ' + song.amplifier + " \"Closed 4x12\"");
    const auto labelled = song.project();
    CHECK(changes(first, labelled) == "label=\"Closed 4x12\";");
    song.load(9);
    CHECK_THAT(changes(labelled, song.project()), ContainsSubstring("labelOutdated=true;") && !ContainsSubstring("label="));
    song.run("devices.set-label " + song.keys + " \"Pad\"");
    CHECK_THAT(changes(labelled, song.project()), ContainsSubstring("instrument.label=\"Pad\";"));
}

TEST_CASE("DEV-LABEL combining two versions brings a label over", "[contract][labels]") {
    Song song;
    const auto base = song.project();
    const auto from_base = [&](const std::string& lines) {
        Session other(base, song.devices);
        return *other.commit(0, Song::read(lines)).state.project;
    };
    const auto applied = [&](const Project& ours, const CombinePlan& plan) {
        std::string lines;
        for (const auto& step : plan.steps) lines += step.record + '\n';
        Session other(ours, song.devices);
        return *other.commit(0, Song::read(lines)).state.project;
    };
    const auto tag = [](const Project& project) { return project.tracks[0].inserts[1].tags.label; };
    const auto mark = [](const Project& project) { return settings_mark(project.tracks[0].inserts[1].state, 0); };
    const auto target = song.guitar + ' ' + song.compressor;
    const auto louder = from_base("tracks.set-gain " + song.guitar + " -100");
    const auto label = "inserts.set-label " + target + " \"Vocal\"";

    const auto theirs = from_base("inserts.set-parameter " + target + " \"threshold\" \"f:-30\"\n" + label);
    auto plan = combine_projects(base, louder, theirs, {}, song.devices);
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    auto result = applied(louder, plan);
    CHECK(tag(result).text == "Vocal");
    CHECK(tag(result).mark == mark(result));

    // The merged settings are not the ones that the label describes.
    const auto ours = from_base("inserts.set-parameter " + target + " \"ratio\" \"f:8\"");
    plan = combine_projects(base, ours, theirs, {}, song.devices);
    CHECK(plan.conflicts.empty());
    result = applied(ours, plan);
    CHECK(tag(result).text == "Vocal");
    CHECK(tag(result).mark != mark(result));

    // Two different labels are a conflict.
    plan = combine_projects(base, from_base("inserts.set-label " + target + " \"Bass\""), theirs, {}, song.devices);
    REQUIRE(plan.conflicts.size() == 1);
    CHECK(plan.conflicts[0].field == "label");

    // Removing one is a change too.
    const auto labelled = from_base(label);
    Session cleared(labelled, song.devices);
    const auto without = *cleared.commit(0, Song::read("inserts.set-label " + target + " \"\"")).state.project;
    plan = combine_projects(labelled, labelled, without, {}, song.devices);
    CHECK(tag(applied(labelled, plan)).text.empty());

    // A track that only the other version has brings its labels.
    const auto added = from_base("devices.set-label " + song.keys + " \"Pad\"");
    result = applied(louder, combine_projects(base, louder, added, {}, song.devices));
    CHECK(result.tracks[1].instrument_tags.label.text == "Pad");
    CHECK(result.tracks[1].instrument_tags.label.mark == settings_mark(result.tracks[1].instrument));
}

TEST_CASE("DEV-LABEL a project description writes labels after the settings", "[contract][labels]") {
    Song song;
    const auto described = R"({"tracks":[{"name":"Guitar","inserts":[{"type":"kj.compressor","parameters":{"threshold":-30},"label":"Rhythm"}]},
                                       {"name":"Keys","instrument":{"type":"kj.poly-synth","label":"Pad"}}]})";
    const auto plan = plan_project(song.project(), described, song.devices);
    song.commit(plan_commands(plan));
    CHECK(song.insert(1).tags.label.text == "Rhythm");
    CHECK(song.insert(1).tags.label.mark == settings_mark(song.insert(1).state));
    CHECK(song.project().tracks[1].instrument_tags.label.text == "Pad");
    CHECK(plan_project(song.project(), described, song.devices).steps.empty());
}

TEST_CASE("DEV-LABEL a newer parameter schema keeps the label current", "[contract][persistence][labels]") {
    Song song;
    song.run("devices.assign-instrument " + song.keys + " \"kj.sampler\"\ndevices.set-parameter " + song.keys + " \"level\" \"f:-3.5\"");
    auto project = song.project();
    auto& track = project.tracks[1];
    track.instrument = {"kj.sampler", 1, {{"level", std::int64_t{-35}}}, {}};
    track.instrument_tags.label = {"Kick", settings_mark(track.instrument)};
    Session session(project, song.devices);
    const auto state = session.commit(0, Song::read("devices.set-parameter " + song.keys + " \"level\" \"f:-3.5\"")).state;
    CHECK(state.project->tracks[1].instrument.schema > 1);
    CHECK_THAT(json(read_project("instruments", *state.project, song.devices)), ContainsSubstring("\"text\":\"Kick\""));
}
} // namespace
