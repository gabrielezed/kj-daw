// SCRIPT-001 S7 (ADR-132): scripts that a project keeps, only when somebody asks, and the modules made of them.
#include "project_fixture.hpp"

#include <kj/combine.hpp>
#include <kj/persistence.hpp>
#include <kj/script_project.hpp>

using namespace kj;
using namespace kj::test;

namespace {
struct Desk {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Saving", 120'000, 1, {}}, devices, application_media_services()};

    script::Report run(script::Request request) {
        return script::run_on_project(KJ_SCRIPT_PROGRAM, session.snapshot(), devices, application_media_services(), request);
    }
    void publish(const script::Report& report) {
        if (const auto& failure = report.outcome.failure) FAIL(failure->code + ": " + failure->message);
        session.commit(session.snapshot().revision, report.commands, {script::max_created, script::max_commands}, {++steps, "Script"});
    }
    const Project& project() { return *(held = session.snapshot().project); }
    std::string text() {
        std::ostringstream out;
        write_project(out, project());
        return out.str();
    }
    std::shared_ptr<const Project> held;
    unsigned steps{}; // Equal numbers join into one undo step.
};

script::Request request(std::string source, std::string save = {}) {
    script::Request result;
    result.source = std::move(source);
    result.save = std::move(save);
    return result;
}
script::Request saved(std::string name) {
    script::Request result;
    result.saved = std::move(name);
    return result;
}
constexpr auto hats = R"(-- "Hats", with a \ and a tab:	è
local track = kj.tracks.add{ name = kj.args.name }
local clip = kj.clips.add{ track = track, name = "Hats", start = 0, length = 4 * kj.ppq }
kj.midi.add_note{ clip = clip, start = 0, duration = 240, pitch = 42, velocity = math.random(1, 127) }
return kj.args.name .. " " .. kj.seed
)";

Project read(const std::string& text) {
    std::istringstream in(text);
    return read_project(in);
}
std::string refusal(auto work) {
    try {
        work();
    } catch (const Error& error) { return error.what(); }
    return {};
}
} // namespace

TEST_CASE("A project keeps a script only on request", "[scripting]") {
    Desk desk;
    auto asked = request(hats);
    asked.args = {ValueMap{{"name", {std::string("Closed")}}}};
    asked.seed = 5;
    desk.publish(desk.run(asked));
    CHECK(desk.project().scripts.empty());
    CHECK(desk.text().find("\nscript") == std::string::npos);

    asked.save = "Hat maker";
    const auto report = desk.run(asked);
    desk.publish(report);
    REQUIRE(desk.project().scripts.size() == 1);
    const auto kept = desk.project().scripts.front();
    CHECK(kept.id == report.saved);
    CHECK(kept.source == hats);
    CHECK(kept.arguments == R"({"name":"Closed"})");
    CHECK(kept.seed == 5);
    CHECK(kept.runtime == std::string(script_runtime));
    std::ostringstream json;
    script::write_report(json, report, 1);
    CHECK(json.str().find("\"savedScript\":\"" + std::to_string(kept.id.value) + '"') != std::string::npos);

    // What the last run made is listed while it exists.
    const auto rows = script::json_text(read_project("script_results", desk.project(), desk.devices, {{"script", {kept.id.value}}}));
    CHECK(rows.find("\"kind\":\"track\"") != std::string::npos);
    CHECK(rows.find("\"kind\":\"clip\"") != std::string::npos);
    CHECK(rows.find("\"kind\":\"source\"") != std::string::npos);
    CHECK(rows.find("\"name\":\"Closed\"") != std::string::npos);

    // By name, with the saved arguments and seed unless given: the same music again.
    const auto notes = [](const Project& project) { return project.sources.back().notes.front().data.velocity; };
    const auto velocity = notes(desk.project());
    auto again = desk.run(saved("Hat maker"));
    CHECK(script::json_text(again.outcome.result) == "\"Closed 5\"");
    CHECK(notes(*again.edit.state.project) == velocity);
    auto other = saved("Hat maker");
    other.args = {ValueMap{{"name", {std::string("Open")}}}};
    other.seed = 6;
    CHECK(script::json_text(desk.run(other).outcome.result) == "\"Open 6\"");
    CHECK(desk.project().scripts.front() == kept);

    // Saving under the same name replaces the program and keeps its identity.
    other.save = "Hat maker";
    desk.publish(desk.run(other));
    REQUIRE(desk.project().scripts.size() == 1);
    CHECK(desk.project().scripts.front().id == kept.id);
    CHECK(desk.project().scripts.front().seed == 6);
    CHECK(desk.project().scripts.front().source == hats);
    CHECK(desk.project().scripts.front().results.first >= kept.results.end);

    // One undo step for the music and its script.
    desk.session.undo(desk.session.snapshot().revision);
    CHECK(desk.project().scripts.front() == kept);
    desk.session.undo(desk.session.snapshot().revision);
    CHECK(desk.project().scripts.empty());
    CHECK(desk.project().tracks.size() == 1);

    CHECK_FALSE(refusal([&] { desk.run(saved("Hat maker")); }).empty());
    auto both = request("return 1");
    both.saved = "x";
    CHECK_FALSE(refusal([&] { desk.run(both); }).empty());
    auto reading = request("return 1", "Reader");
    reading.mode = script::Mode::read;
    CHECK_FALSE(refusal([&] { desk.run(reading); }).empty());
    CHECK_FALSE(refusal([&] { desk.run(request("return 1", "Two\nlines")); }).empty());
    auto negative = request("return 1", "Negative");
    negative.seed = -1;
    CHECK_FALSE(refusal([&] { desk.run(negative); }).empty());
}

TEST_CASE("A failed run keeps no script", "[scripting]") {
    Desk desk;
    const auto report = desk.run(request("kj.tracks.add{ name = 'x' }\nerror('stop')", "Broken"));
    REQUIRE(report.outcome.failure);
    CHECK(report.commands.empty());
    CHECK(report.edit.state.project->scripts.empty());
    CHECK(report.saved.value == 0);
}

TEST_CASE("Saved scripts are modules", "[scripting]") {
    Desk desk;
    // A module returns functions, so it is added as text and not saved by a run of its own.
    desk.session.commit(desk.session.snapshot().revision, std::vector<Command>{
        AddScript{"Counter", "local counter = { value = 0 }\nfunction counter.next() counter.value = counter.value + 1 return counter.value end\nreturn counter", {}, 0},
        AddScript{"Math", "local counter = require('Counter')\ncounter.next()\nreturn { twice = function(x) return 2 * x end }", {}, 0}});
    // Once per run, whoever asks first.
    const auto report = desk.run(request("local a, b = require 'Math', require 'Counter'\nreturn { a.twice(4), b.next(), require 'Counter' == b }"));
    REQUIRE_FALSE(report.outcome.failure);
    CHECK(script::json_text(report.outcome.result) == "[8,2,true]");

    const auto failure = [&](std::string source) {
        const auto outcome = desk.run(request(std::move(source))).outcome;
        REQUIRE(outcome.failure);
        return *outcome.failure;
    };
    CHECK(failure("\nrequire 'Missing'").line == 2);
    CHECK(failure("\nrequire 'Missing'").code == "missing");
    const std::vector<Command> scripts{AddScript{"Self", "return require 'Self'", {}, 0}, AddScript{"Bad", "local x = 1\nerror('inside')", {}, 0},
                                       AddScript{"Syntax", "local = 3", {}, 0}};
    desk.session.commit(desk.session.snapshot().revision, scripts);
    CHECK(failure("require 'Self'").message.find("requires itself") != std::string::npos);
    const auto inside = failure("\n\nrequire 'Bad'");
    CHECK(inside.line == 3);
    CHECK(inside.message.find("Bad") != std::string::npos);
    CHECK(inside.message.find("2") != std::string::npos);
    CHECK(failure("require 'Syntax'").message.find("Syntax") != std::string::npos);
    CHECK_FALSE(failure("require()").message.empty());
}

TEST_CASE("Saved scripts survive the file and refuse a damaged one", "[scripting][persistence]") {
    Desk desk;
    std::string source;
    while (source.size() < 5'000) source += "-- \"quoted\" \\ è\t\r\n";
    const std::vector<Command> commands{AddScript{"Long", source, R"({"a":"\\n"})", 9}, AddScript{"Empty arguments", "return 1", {}, 0}};
    desk.session.commit(desk.session.snapshot().revision, commands);
    const auto text = desk.text();
    CHECK(text.starts_with("KJ-PROJECT 40\n"));
    CHECK(read(text) == desk.project());
    for (std::istringstream lines(text); lines;) {
        std::string line;
        std::getline(lines, line);
        CHECK(line.size() <= 1'024);
    }
    const auto damaged = [&](std::string_view from, std::string_view to) {
        auto changed = text;
        const auto place = changed.find(from);
        REQUIRE(place != std::string::npos);
        changed.replace(place, from.size(), to);
        INFO(from);
        CHECK_THROWS_AS(read(changed), Error);
    };
    damaged("KJ-PROJECT 40", "KJ-PROJECT 37");
    damaged("\"Empty arguments\"", "\"Long\"");
    damaged("return 1\"", "return \\\\q1\"");
    damaged("\"Long\" \"Lua 5.5\" 9 0 0 0 0", "\"Long\" \"Lua 5.5\" 9 5 2 0 0");

    // A script of another runtime stays in the file and does not run.
    auto future = text;
    future.replace(future.find("\"Empty arguments\" \"Lua 5.5\""), 27, "\"Empty arguments\" \"Lua 6.0\"");
    const Session later(read(future), desk.devices);
    CHECK(refusal([&] {
        script::run_on_project(KJ_SCRIPT_PROGRAM, later.snapshot(), desk.devices, application_media_services(), saved("Empty arguments"));
    }).find("Lua 6.0") != std::string::npos);
}

TEST_CASE("Combining versions takes a long script", "[scripting]") {
    Desk desk;
    desk.session.commit(desk.session.snapshot().revision, std::vector<Command>{AddScript{"Old", "return 1", {}, 1}});
    const auto ancestor = desk.project();
    Session right(ancestor, desk.devices), left(ancestor, desk.devices);
    std::string source;
    while (source.size() < 3'000) source += "-- \"line\" \\ è\n";
    const auto old = ancestor.scripts.front().id;
    right.commit(right.snapshot().revision, std::vector<Command>{AddScript{"New", source, "{\"bars\":4}", 3}, SetScriptSource{old, "return 2"}, SetScriptArguments{old, "{}", 8}});
    left.commit(left.snapshot().revision, std::vector<Command>{AddTrack{"Left"}});
    const auto plan = combine_projects(ancestor, *left.snapshot().project, *right.snapshot().project, {}, desk.devices);
    REQUIRE(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    std::string records = "KJ-EDIT 1\n";
    for (const auto& step : plan.steps) {
        CHECK(step.record.size() <= 1'024);
        records += step.record + '\n';
    }
    std::istringstream batch(records);
    left.commit(left.snapshot().revision, read_batch(batch));
    const auto& result = *left.snapshot().project;
    REQUIRE(result.scripts.size() == 2);
    CHECK(result.tracks.size() == 1);
    CHECK(result.scripts[0].source == "return 2");
    CHECK(result.scripts[0].seed == 8);
    CHECK(result.scripts[1].source == source);
    CHECK(result.scripts[1].arguments == "{\"bars\":4}");
}
