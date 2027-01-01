// Scripts on a project: every operation and query through Lua, the candidate, the report and the published result.
#include "project_fixture.hpp"

#include <kj/persistence.hpp>
#include <kj/script_project.hpp>

using namespace kj;
using namespace kj::test;

namespace {
script::Report run(const Fixture& fixture, std::string source, script::Mode mode = script::Mode::preview, Value args = {},
                   const script::Hooks& hooks = {}) {
    script::Request request;
    request.source = std::move(source);
    request.args = std::move(args);
    request.seed = 7;
    request.mode = mode;
    return script::run_on_project(KJ_SCRIPT_PROGRAM, fixture.session.snapshot(), fixture.devices, services_with_library(), request, hooks);
}

std::string result(const script::Report& report) {
    if (const auto& failure = report.outcome.failure) FAIL(failure->code + ": " + failure->operation + ' ' + failure->message + " line " + std::to_string(failure->line));
    return script::json_text(report.outcome.result);
}

// A Lua literal.
std::string literal(const Value& value) {
    struct {
        std::string operator()(std::monostate) const { return "nil"; }
        std::string operator()(bool item) const { return item ? "true" : "false"; }
        std::string operator()(std::int64_t item) const { return std::to_string(item); }
        std::string operator()(std::uint64_t item) const { return std::to_string(item); }
        std::string operator()(double item) const { return std::to_string(item); }
        std::string operator()(const std::string& item) const {
            std::string text = "\"";
            for (const auto c : item) text += c == '\n' ? "\\n" : c == '\t' ? "\\t" : c == '"' || c == '\\' ? std::string{'\\', c} : std::string{c};
            return text + '"';
        }
        std::string operator()(const ValueList& items) const {
            std::string text = "{";
            for (const auto& item : items) text += literal(item) + ',';
            return text + '}';
        }
        std::string operator()(const ValueMap& fields) const {
            std::string text = "{";
            for (const auto& [name, item] : fields) text += "['" + name + "']=" + literal(item) + ','; // `end` is a field and a keyword.
            return text + '}';
        }
    } text;
    return std::visit(text, value.data);
}

std::string call(std::string name, const Value& fields) {
    std::ranges::replace(name, '-', '_');
    return "kj." + name + literal(fields);
}
} // namespace

TEST_CASE("Every operation gives the same project from Lua and from a text batch", "[scripting]") {
    Fixture fixture;
    const auto base = fixture.session.snapshot();
    for (const auto& operation : operation_list()) {
        INFO(operation.name);
        const auto& [name, sample] = *samples.find(std::string(operation.name));
        std::string source, text;
        if (const auto before = preparation.find(name); before != preparation.end()) {
            std::istringstream lines(before->second);
            for (std::string line; std::getline(lines, line);) {
                const auto space = line.find(' ');
                const auto all = operation_list();
                const auto info = std::ranges::find_if(all, [&](const OperationInfo& item) { return item.name == line.substr(0, space); });
                source += call(line.substr(0, space), {typed_fields(info->input, filled(fixture, line.substr(space + 1)))}) + '\n';
                text += line + '\n';
            }
        }
        source += "local id, receipt = " + call(name, {typed_fields(operation.input, filled(fixture, sample))}) + "\nreturn { id = id, created = receipt.created }";
        text += name + ' ' + sample;
        const auto report = run(fixture, source);
        const auto answer = result(report);
        const auto expected = fixture.session.preview(base.revision, fixture.read(text));
        CHECK(*report.edit.state.project == *expected.state.project);
        CHECK(report.edit.created == expected.created);
        CHECK(report.edit.created_sources == expected.created_sources);
        if (!operation.creates.empty() && name != "routing.send") CHECK(answer.find("\"id\":") != std::string::npos);
    }
}

TEST_CASE("Every project query answers a script", "[scripting]") {
    Fixture fixture;
    const auto snapshot = fixture.session.snapshot();
    const auto id = [&](const char* name) { return fixture.ids.at(name); };
    const std::map<std::string_view, std::string> given{
        {"script_text", "script = " + id("script")}, {"script_results", "script = " + id("script")},
        {"ordinary_clips", "track = " + id("track")}, {"connections", "track = " + id("track")}, {"variant_content", "part = " + id("part")}, {"variant_sound_content", "sound = " + id("sound")}, {"variant_sound_differences", "sound = " + id("sound")}, {"notes", "clip = " + id("clip")}, {"source_notes", "source = " + id("source")},
        {"source_controls", "source = " + id("source")}, {"pattern_lanes", "pattern = " + id("pattern")}, {"timing", "tick = 960"},
        {"device_type", "type = 'kj.sampler'"}, {"instrument_from_item", "region = " + id("region") + ", type = 'kj.sampler'"}, {"device_operation", "channel = " + id("track") + ", slot = 0, operation = 'count-attacks', arguments = {}"},
        {"device_values", "channel = " + id("track") + ", slot = 0, filter = 'level'"},
        {"device_value_for_text", "channel = " + id("track") + ", slot = 0, parameter = 'level', text = '-6 dB'"},
        {"notes_outside_key", "track = " + id("track") + ", key = 'A', scale = 'minor'"},
        {"notes_key", "start = 0, ['end'] = 3840"}};
    fixture.run("sources.set-control {source} \"cc1\" 0:64");
    // The sampler needs audio for its query.
    fixture.run("devices.bind-audio {track} \"sample\" {asset}");
    for (const auto& query : project_queries()) {
        INFO(query.kind);
        const auto fields = given.contains(query.kind) ? given.at(query.kind) : std::string{};
        const auto report = run(fixture, "return kj.query." + std::string(query.kind) + "{" + fields + "}", script::Mode::read);
        if (query.kind == "clips") { // Needs a track, and this project has patterns.
            CHECK(report.outcome.failure);
            continue;
        }
        CHECK(result(report).size() > 2);
        CHECK(report.edit.state.revision == fixture.session.snapshot().revision);
    }
    CHECK(snapshot.project->name == "Ranges");
}

TEST_CASE("A script composes, reads its own changes and becomes one undo step", "[scripting]") {
    const DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices, application_media_services()};
    script::Request request;
    request.source = R"(
        local bar = 4 * kj.ppq
        local track = kj.tracks.add{ name = "Hats" }
        kj.devices.assign_instrument{ track = track, type = "kj.poly" .. "-synth" }
        local clip = kj.clips.add{ track = track, name = "Hats A", start = 0, length = 8 * bar }
        local notes = {}
        for step = 0, 8 * 16 - 1 do
            local accent = step % 4 == 0 and 24 or 0
            if step % 2 == 0 or math.random() < kj.args.density then
                notes[#notes + 1] = { step * bar // 16, 90, 42, 70 + accent + math.random(-6, 6) }
            end
        end
        kj.midi.add_notes{ clip = clip, notes = notes }
        for _, source in ipairs(kj.query.sources()) do
            local rows = kj.query.source_notes{ source = source.id }
            for _, n in ipairs(rows) do n.pitch = 84 - n.pitch end
            local copy = kj.sources.duplicate{ source = source.id, name = source.name .. " inverted" }
            kj.sources.replace_notes{ source = copy, notes = rows }
        end
        kj.check()
        return { notes = #notes, tick = kj.tick(3, 2, 10), bar = kj.position(bar * 2).bar, sources = #kj.query.sources() }
    )";
    request.args = {ValueMap{{"density", {0.3}}}};
    request.seed = 11;
    const auto base = session.snapshot();
    const auto execute = [&] { return script::run_on_project(KJ_SCRIPT_PROGRAM, base, devices, application_media_services(), request); };
    const auto report = execute();
    const auto answer = result(report);
    CHECK(answer.find(R"("bar":3)") != std::string::npos);
    CHECK(answer.find(R"("sources":2)") != std::string::npos);
    CHECK(answer.find("\"tick\":" + std::to_string(2 * 4 * ticks_per_quarter + ticks_per_quarter + 10)) != std::string::npos);
    CHECK(*session.snapshot().project == *base.project); // Nothing is published by the run itself.

    // The same input gives the same commands, and committing them gives the candidate, IDs included.
    const auto again = execute();
    CHECK(*again.edit.state.project == *report.edit.state.project);
    CHECK(again.commands.size() == report.commands.size());
    const auto committed = session.commit(base.revision, report.commands, {script::max_created, script::max_commands}, {1, "Hats"});
    CHECK(*committed.state.project == *report.edit.state.project);
    CHECK(committed.created == report.edit.created);
    CHECK(session.step_name(false) == "Hats");
    std::ostringstream saved;
    write_project(saved, *committed.state.project);
    CHECK_FALSE(saved.str().empty());
    session.undo(committed.state.revision);
    CHECK(session.snapshot().project->tracks.empty());
    CHECK_FALSE(session.can_undo());

    std::ostringstream json;
    script::write_report(json, report, base.revision);
    const auto document = read_json(json.str());
    const auto& fields = std::get<ValueMap>(document.data);
    CHECK(find_value(fields, "state")->data == Value{std::string("finished")}.data);
    CHECK(find_value(fields, "seed")->data == Value{std::string("11")}.data);
    CHECK(std::get<std::int64_t>(find_value(std::get<ValueMap>(find_value(fields, "operations")->data), "tracks.add")->data) == 1);
    CHECK(find_value(std::get<ValueMap>(find_value(fields, "created")->data), "note") == nullptr);
    CHECK(find_value(std::get<ValueMap>(find_value(fields, "created")->data), "track") != nullptr);
}

TEST_CASE("A caught error leaves the candidate as it was", "[scripting]") {
    Fixture fixture;
    const auto report = run(fixture, R"(
        local track = kj.tracks.add{ name = "Kept" }
        local ok, problem = pcall(kj.clips.add, { track = track, name = "Bad", start = 0.5, length = 960 })
        local again, second = pcall(kj.clips.duplicate, { clip = )" + fixture.ids.at("clip") + R"(, track = 99999, start = 0 })
        local third, wrong = pcall(kj.tracks.add, { name = "x", colour = 3 })
        return { ok, problem.field, problem.operation, again, second.code, second.operation, wrong.field, #kj.query.tracks() }
    )");
    const auto tracks = fixture.session.snapshot().project->tracks.size() + 1;
    CHECK(result(report) == R"([false,"start","clips.add",false,"missing","clips.duplicate","colour",)" + std::to_string(tracks) + "]");
    CHECK(report.commands.size() == 1);

    const auto failed = run(fixture, "kj.tracks.add{ name = 'Lost' }\nkj.tracks.add{}");
    REQUIRE(failed.outcome.failure);
    CHECK(failed.outcome.failure->line == 2);
    CHECK(failed.outcome.failure->field == "name");
    CHECK(failed.commands.empty());
    CHECK(failed.edit.state.project == fixture.session.snapshot().project);
    std::ostringstream json;
    script::write_report(json, failed, fixture.session.snapshot().revision);
    CHECK(json.str().find(R"("changed":false)") != std::string::npos);
    CHECK(json.str().find(R"("line":2)") != std::string::npos);
}

TEST_CASE("A field takes an ID as clients write it", "[scripting]") {
    Fixture fixture;
    const auto clip = fixture.ids.at("clip");
    const auto report = run(fixture, "local clip = '" + clip + R"('
        local before = #kj.query.notes{ clip = clip }
        kj.midi.add_notes{ clip = clip, notes = { { 0, 480, 60, 100 } } }
        local refused = {}
        for _, wrong in ipairs{ "", " 1", "-1", "0x1", "1.0", "99999999999999999999", "lead" } do
          local ok, problem = pcall(kj.query.notes, { clip = wrong })
          refused[#refused + 1] = not ok and problem.field
        end
        return { #kj.query.notes{ clip = clip } - before, math.tointeger(clip) == )" + clip + R"(, table.concat(refused, " ") }
    )");
    CHECK(result(report) == R"([1,true,"clip clip clip clip clip clip clip"])");
}

TEST_CASE("A run keeps its mode and its limits", "[scripting]") {
    Fixture fixture;
    const auto reading = run(fixture, "return pcall(kj.tracks.add, { name = 'x' })", script::Mode::read);
    CHECK(result(reading) == "false");
    CHECK_FALSE(run(fixture, "error('never runs')", script::Mode::check).outcome.failure);
    CHECK(run(fixture, "local = 1", script::Mode::check).outcome.failure->code == "script_syntax");

    const auto errors = run(fixture, "while true do pcall(kj.tracks.add, {}) end");
    REQUIRE(errors.outcome.failure);
    CHECK(errors.outcome.failure->code == "limit");
    const auto commands = run(fixture, "for i = 1, 20001 do kj.master.set_gain{ gain = -(i % 100) } end");
    REQUIRE(commands.outcome.failure);
    CHECK(commands.outcome.failure->code == "limit");
    CHECK(commands.commands.empty());

    // Rules that hold for the whole batch are checked at the end, and earlier on request.
    const auto slot = "kj.inserts.add{ channel = " + fixture.ids.at("track") + ", type = 'kj.multiband', value = 0 }";
    const auto invalid = run(fixture, "local slot = " + slot + "\nkj.inserts.set_parameter{ channel = " + fixture.ids.at("track") +
                                          ", slot = slot, parameter = 'b1-high', value = 50 }\nkj.inserts.set_parameter{ channel = " +
                                          fixture.ids.at("track") + ", slot = slot, parameter = 'b1-low', value = 2000 }\nreturn pcall(kj.check)");
    REQUIRE(invalid.outcome.failure);
    INFO(invalid.outcome.failure->message);
    CHECK(invalid.outcome.failure->message.starts_with("The project would not be valid"));
}

TEST_CASE("Clients add reads and hear about progress", "[scripting]") {
    Fixture fixture;
    std::vector<std::pair<double, std::string>> progress;
    std::size_t loaded = 0;
    script::Hooks hooks;
    hooks.progress = [&](double fraction, const std::string& text) { progress.emplace_back(fraction, text); };
    hooks.before = [&](const Command&) { ++loaded; };
    hooks.queries["selection"] = [](const ValueMap&) { return Value{ValueMap{{"notes", {ValueList{{std::uint64_t{5}}}}}}}; };
    const auto report = run(fixture, R"(
        kj.progress(0.5, "Half")
        kj.markers.add{ name = "Here", start = 0, length = 0 }
        local a, b, c = kj.random(3), kj.random(3), kj.random(4)
        local first = { a(100), a(100) }
        math.random()
        assert(first[1] == b(100) and first[2] == b(100) and pcall(kj.progress, 2) == false)
        return { kj.query.selection().notes[1], kj.ppq, kj.base, kj.seed, math.type(c()) }
    )", script::Mode::preview, {}, hooks);
    CHECK(result(report) == "[5," + std::to_string(ticks_per_quarter) + ',' + std::to_string(fixture.session.snapshot().revision) + R"(,7,"float"])");
    CHECK(progress == std::vector<std::pair<double, std::string>>{{0.5, "Half"}});
    CHECK(loaded == 1);
}

TEST_CASE("The type annotations name every operation and query", "[scripting]") {
    std::ostringstream text;
    script::write_annotations(text);
    for (const auto& operation : operation_list()) {
        std::string name(operation.name);
        std::ranges::replace(name, '-', '_');
        INFO(name);
        CHECK(text.str().find("function kj." + name + '(') != std::string::npos);
    }
    for (const auto& query : project_queries()) CHECK(text.str().find("function kj.query." + std::string(query.kind) + '(') != std::string::npos);
    // The file is valid Lua.
    Fixture fixture;
    if (text.str().size() <= script::max_source_bytes) CHECK_FALSE(run(fixture, text.str(), script::Mode::check).outcome.failure);
}
