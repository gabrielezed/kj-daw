// SCRIPT-001 S6 (ADR-132): a script renders and measures its own candidate.
#include <kj/composition.hpp>
#include <kj/listening.hpp>
#include <kj/media_services.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>
#include <kj/script_project.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <iomanip>
#include <sstream>

using namespace kj;
using Catch::Approx;

namespace {
// Two tracks of four bars with held chords and a master fader, on native devices.
struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Listening", 120'000, 1, {}}, devices, application_media_services()};

    script::Report run(std::string source, script::Mode mode = script::Mode::preview, const script::Hooks& hooks = {}, script::Limits limits = {},
                       std::stop_token stop = {}) {
        script::Request request;
        request.source = std::move(source);
        request.seed = 1;
        request.mode = mode;
        request.limits = limits;
        return script::run_on_project(KJ_SCRIPT_PROGRAM, session.snapshot(), devices, application_media_services(), request, hooks, stop);
    }
    void publish(const script::Report& report) {
        session.commit(session.snapshot().revision, report.commands, {script::max_created, script::max_commands});
    }
    Song() {
        const auto report = run(R"(
            for _, part in ipairs{ { "Pad", 60 }, { "Bass", 36 } } do
                local track = kj.tracks.add{ name = part[1] }
                kj.devices.assign_instrument{ track = track, type = "kj.poly-synth" }
                local clip = kj.clips.add{ track = track, name = part[1], start = 0, length = 16 * kj.ppq }
                for bar = 0, 3 do kj.midi.add_note{ clip = clip, start = bar * 4 * kj.ppq, duration = 4 * kj.ppq, pitch = part[2] + bar, velocity = 90 } end
            end
            kj.markers.add{ name = "Verse", start = 0, length = 8 * kj.ppq }
        )");
        REQUIRE_FALSE(report.outcome.failure);
        publish(report);
    }
};

const Value& at(const Value& value, std::string_view name) {
    const auto* fields = std::get_if<ValueMap>(&value.data);
    REQUIRE(fields);
    const auto* found = find_value(*fields, name);
    INFO(name);
    REQUIRE(found);
    return *found;
}
double quarters(int count) { return static_cast<double>(count * ticks_per_quarter); }
// Lua sorts the names of a table, and the JSON of the other clients keeps the order of the columns.
Value sorted(Value value) {
    if (auto* fields = std::get_if<ValueMap>(&value.data)) {
        for (auto& [name, item] : *fields) item = sorted(std::move(item));
        std::ranges::sort(*fields, {}, &ValueMap::value_type::first);
    } else if (auto* items = std::get_if<ValueList>(&value.data)) {
        for (auto& item : *items) item = sorted(std::move(item));
    }
    return value;
}
double number(const Value& value) {
    if (const auto* whole = std::get_if<std::int64_t>(&value.data)) return static_cast<double>(*whole);
    REQUIRE(std::holds_alternative<double>(value.data));
    return std::get<double>(value.data);
}
const Value& finished(const script::Report& report) {
    if (const auto& failure = report.outcome.failure) FAIL(failure->code + ": " + failure->operation + ' ' + failure->message);
    return report.outcome.result;
}
} // namespace

TEST_CASE("A script hears what it changed", "[scripting]") {
    Song song;
    const auto report = song.run(R"(
        local before = kj.analyze{ analyzers = { "loudness" } }
        kj.master.set_gain{ gain = -600 }
        local after = kj.analyze{ analyzers = { "loudness" } }
        return { before = before, after = after }
    )", script::Mode::preview);
    const auto& result = finished(report);
    CHECK(report.renders == 2);
    CHECK(number(at(at(result, "before"), "endTick")) == quarters(16));
    CHECK(number(at(at(result, "before"), "seconds")) >= 8);

    // The same numbers as every other client gets, for the project before and after the commit.
    const auto measured = [&] {
        RenderConfig config;
        config.production_stereo = true;
        const auto analyzers = parse_listening_analyzers("loudness");
        const auto heard = listen_production(*song.session.snapshot().project, config, song.devices, analyzers, false, {});
        std::ostringstream out;
        out << std::setprecision(10);
        write_listening(out, heard.result, heard.segments, nullptr);
        return out.str();
    };
    const auto listening = [&](const char* name) {
        const auto& fields = std::get<ValueMap>(at(result, name).data);
        ValueMap rest(fields);
        std::erase_if(rest, [](const auto& field) {
            constexpr std::string_view place[]{"startTick", "endTick", "startFrame", "frames", "sampleRateHz", "seconds"};
            return std::ranges::find(place, field.first) != std::end(place);
        });
        return script::json_text(sorted({rest}));
    };
    CHECK(listening("before") == script::json_text(sorted(read_json(measured()))));
    song.publish(report);
    CHECK(listening("after") == script::json_text(sorted(read_json(measured()))));
    CHECK(listening("before") != listening("after"));

    std::ostringstream json;
    script::write_report(json, report, 1);
    CHECK(json.str().find("\"renders\":2") != std::string::npos);
    CHECK(json.str().find("\"listenMillis\":") != std::string::npos);
}

TEST_CASE("A script compares its renders", "[scripting]") {
    Song song;
    const auto report = song.run(R"(
        local first, about = kj.render{ section = "Verse" }
        kj.master.set_gain{ gain = -600 }
        local second = kj.render{ section = "Verse" }
        local short = kj.render{ start = 0, ["end"] = 4 * kj.ppq }
        local ok, problem = pcall(kj.analyze, { render = first, compare = short })
        local none, unknown = pcall(kj.analyze, { render = 99 })
        local kept, moved = pcall(kj.analyze, { render = first, start = 0, ["end"] = 960 })
        return { first = first, second = second, about = about, answer = kj.analyze{ render = first, compare = second, analyzers = "loudness", bars = true },
                 ok = ok, field = problem.field, none = none, code = unknown.code, kept = kept, moved = moved.field }
    )");
    const auto& result = finished(report);
    CHECK(number(at(result, "first")) == 1);
    CHECK(number(at(result, "second")) == 2);
    CHECK(number(at(at(result, "about"), "endTick")) == quarters(8));
    CHECK(number(at(at(result, "about"), "frames")) > 0);
    CHECK(script::json_text(at(result, "answer")).find("integratedLufs") != std::string::npos);
    CHECK(script::json_text(at(result, "field")) == "\"compare\"");
    CHECK(script::json_text(at(result, "code")) == "\"missing\"");
    CHECK(script::json_text(at(result, "moved")) == "\"start\"");
    CHECK(report.renders == 3);
}

TEST_CASE("A script measures its tracks and levels them", "[scripting]") {
    Song song;
    const auto report = song.run(R"(
        local function levels()
            local found = {}
            for _, row in ipairs(kj.analyze_tracks{ analyzers = { "loudness" }, bars = 2 }.rows) do
                if row.kind == "track" then found[#found + 1] = { id = row.id, name = row.name, level = row.whole["loudness.integratedLufs"], sections = #row.sections } end
            end
            return found
        end
        for _, track in ipairs(levels()) do
            kj.tracks.set_gain{ track = track.id, gain = math.floor((-30 - track.level) * 100 + 0.5) }
        end
        return levels()
    )");
    const auto& rows = std::get<ValueList>(finished(report).data);
    REQUIRE(rows.size() == 2);
    for (const auto& row : rows) {
        CHECK(number(at(row, "level")) == Approx(-30).margin(0.1));
        CHECK(number(at(row, "sections")) == 2);
    }
}

TEST_CASE("Listening keeps to the scopes and limits of a run", "[scripting]") {
    Song song;
    const std::string one_bar = "{ start = 0, ['end'] = 4 * kj.ppq }";
    // Listening changes nothing, so a run that only reads can do it.
    CHECK(number(finished(song.run("return kj.render" + one_bar, script::Mode::read))) == 1);

    script::Hooks hooks;
    std::vector<script::Listening> asked;
    hooks.admit_listening = [&](script::Listening what) {
        asked.push_back(what);
        if (what == script::Listening::measure) throw Error(ErrorCode::invalid, "This client cannot measure audio");
    };
    CHECK(script::json_text(finished(song.run("local first = kj.render" + one_bar + "\nreturn { first == 1, pcall(kj.analyze" + ", { render = first }) == false }",
                                              script::Mode::read, hooks))) == "[true,true]");
    CHECK(asked == std::vector{script::Listening::render, script::Listening::measure});

    const auto many = song.run("for i = 1, 16 do kj.render" + one_bar + " end\nreturn { pcall(kj.render, " + one_bar + ") == false, pcall(kj.analyze, {}) == false }");
    CHECK(script::json_text(finished(many)) == "[true,true]");
    CHECK(many.renders == script::max_renders);

    CHECK(script::json_text(finished(song.run(R"(
        local fields = {}
        for _, wrong in ipairs{ { start = 0 }, { ["end"] = 5, start = 5 }, { section = 3 }, { section = "Verse", start = 0 }, { tracks = {} }, { tracks = { "x" } },
                                { colour = 1 }, { analyzers = {} }, { bars = 1 }, { compare = 1 } } do
            local ok, problem = pcall(kj.analyze, wrong)
            fields[#fields + 1] = not ok and problem.field
        end
        return table.concat(fields, " ")
    )"))) == "\"end end section section tracks tracks colour analyzers bars compare\"");
}

TEST_CASE("A long render counts apart from the program and can be stopped", "[scripting]") {
    Song song;
    const auto listen = "return kj.analyze{ analyzers = { 'loudness' } }.frames > 0";
    // The render takes longer than the whole time of the program, which does not count it.
    script::Limits limits;
    limits.total_ms = 1'500;
    const auto twice = song.run("for i = 1, 8 do kj.analyze{ analyzers = 'all' } end return true", script::Mode::preview, {}, limits);
    CHECK(script::json_text(finished(twice)) == "true");
    CHECK(twice.outcome.listen_time.count() > 0);

    limits.listen_ms = 1;
    const auto late = song.run(listen, script::Mode::preview, {}, limits);
    REQUIRE(late.outcome.failure);
    CHECK(late.outcome.failure->code == "script_time");

    std::stop_source stop;
    script::Hooks hooks;
    hooks.admit_listening = [&](script::Listening) { stop.request_stop(); };
    const auto stopped = song.run(listen, script::Mode::preview, hooks, {}, stop.get_token());
    REQUIRE(stopped.outcome.failure);
    CHECK(stopped.outcome.failure->code == "script_cancelled");
    CHECK(stopped.commands.empty());
}
