// Scripts of an open project: one at a time, on a worker, published or dropped by the thread that owns the project.
#include "project_fixture.hpp"

#include <kj/persistence.hpp>
#include <kj/script_runs.hpp>

#include <sstream>
#include <thread>

using namespace kj;
using namespace kj::test;
using namespace std::chrono_literals;
using script::Run;
using State = script::Run::State;

namespace {
struct Desk {
    Fixture fixture;
    script::ScriptRuns runs{KJ_SCRIPT_PROGRAM, fixture.devices, application_media_services()};
    script::ScriptRuns::Commit publish = [this](const Run& run, std::span<const Command> commands) {
        return fixture.session.commit(run.base.revision, commands, {script::max_created, script::max_commands}, HistoryStep{1, run.step}).state.revision;
    };

    script::RunRequest request(std::string id, std::string source, bool commit = false) {
        script::RunRequest result;
        result.id = std::move(id);
        result.owner = "client";
        result.base = fixture.session.snapshot();
        result.request.source = std::move(source);
        result.request.seed = 3;
        result.publish = commit;
        return result;
    }
    Run finish(const std::string& id) {
        for (int i = 0; i < 2'000 && runs.active(); ++i) {
            runs.service(publish);
            std::this_thread::sleep_for(5ms);
        }
        REQUIRE_FALSE(runs.active());
        return runs.find(id, "client");
    }
    std::string describe(const std::string& id) {
        std::ostringstream out;
        script::write_run(out, runs.find(id, "client"));
        return out.str();
    }
};

constexpr auto song = "for i = 1, 3 do kj.tracks.add{ name = 'New ' .. i } end return #kj.query.tracks()";
constexpr auto endless = "kj.progress(0.25, 'Turning') while true do end";
} // namespace

TEST_CASE("A preview waits for its commit, which is one undo step", "[scripting]") {
    Desk desk;
    auto& session = desk.fixture.session;
    const auto before = session.snapshot();
    auto asked = desk.request("a", song);
    asked.step = "Hats variation";
    desk.runs.start(std::move(asked));
    const auto run = desk.finish("a");
    REQUIRE(run.state == State::finished);
    CHECK(session.snapshot().revision == before.revision);
    const auto candidate = run.report->edit.state.project;
    CHECK(desk.describe("a").find("\"candidateRevision\":") != std::string::npos);

    const auto committed = desk.runs.commit("a", "client", desk.publish);
    CHECK(committed.state == State::committed);
    CHECK(*session.snapshot().project == *candidate);
    CHECK(session.step_name(false) == "Hats variation");
    CHECK(desk.runs.commit("a", "client", desk.publish).revision == committed.revision); // Again, without effect.
    CHECK(session.snapshot().revision == *committed.revision);
    CHECK(desk.describe("a").find("\"state\":\"committed\"") != std::string::npos);
    const auto undone = session.undo(session.snapshot().revision);
    CHECK(undone.project->tracks == before.project->tracks);
    CHECK(session.redo(undone.revision).project->tracks == candidate->tracks);
}

TEST_CASE("A run in commit mode gives the same project as a preview and its commit", "[scripting]") {
    Desk first, second;
    first.runs.start(first.request("a", song, true));
    CHECK(first.finish("a").state == State::committed);
    second.runs.start(second.request("a", song));
    REQUIRE(second.finish("a").state == State::finished);
    second.runs.commit("a", "client", second.publish);
    CHECK(*first.fixture.session.snapshot().project == *second.fixture.session.snapshot().project);
}

TEST_CASE("Only one script runs at a time", "[scripting]") {
    Desk desk;
    desk.runs.start(desk.request("a", endless));
    try {
        desk.runs.start(desk.request("b", song));
        FAIL("The second run was accepted");
    } catch (const script::RunBusy& busy) {
        CHECK(busy.step == "Script");
    }
    for (int i = 0; i < 1'000 && desk.runs.active()->progress_text.empty(); ++i) std::this_thread::sleep_for(5ms);
    CHECK(desk.runs.active()->progress == 0.25);
    CHECK(desk.describe("a").find("\"progressText\":\"Turning\"") != std::string::npos);
    CHECK_THROWS_AS(desk.runs.cancel("a", "someone else"), Error);
    CHECK_THROWS_AS(desk.runs.commit("a", "client", desk.publish), Error);
    desk.runs.cancel("a", "client");
    const auto run = desk.finish("a");
    CHECK(run.state == State::cancelled);
    CHECK(run.report->outcome.failure->code == "script_cancelled");
    desk.runs.start(desk.request("b", song));
    CHECK(desk.finish("b").state == State::finished);
}

TEST_CASE("An edit during a run gives a conflict and changes nothing else", "[scripting]") {
    Desk desk;
    auto& session = desk.fixture.session;
    const auto stale = desk.request("a", song, true), waiting = desk.request("b", song);
    const std::vector<Command> edit{AddTrack{"By hand"}};
    const auto edited = session.commit(session.snapshot().revision, edit).state;
    desk.runs.start(stale);
    const auto run = desk.finish("a");
    CHECK(run.state == State::failed);
    CHECK(run.report->outcome.failure->code == "conflict");
    desk.runs.start(waiting);
    REQUIRE(desk.finish("b").state == State::finished);
    CHECK_THROWS_AS(desk.runs.commit("b", "client", desk.publish), Error);
    CHECK(session.snapshot().project == edited.project);
}

TEST_CASE("A failed or read-only run cannot be committed", "[scripting]") {
    Desk desk;
    desk.runs.start(desk.request("a", "kj.tracks.add{ name = 'Lost' }\nerror('stop')"));
    const auto failed = desk.finish("a");
    CHECK(failed.state == State::failed);
    CHECK(failed.report->outcome.failure->line == 2);
    CHECK_THROWS_AS(desk.runs.commit("a", "client", desk.publish), Error);
    auto reading = desk.request("b", "return #kj.query.tracks()");
    reading.request.mode = script::Mode::read;
    desk.runs.start(std::move(reading));
    CHECK(desk.finish("b").state == State::finished);
    CHECK_THROWS_AS(desk.runs.commit("b", "client", desk.publish), Error);
}

TEST_CASE("The owning thread prepares devices and answers live queries", "[scripting]") {
    Desk desk;
    const auto owner = std::this_thread::get_id();
    int prepared{};
    auto asked = desk.request("a", std::string("local first = kj.query.selection()\n") + song);
    asked.needs_preparation = [](const Command& command) { return std::get<AddTrack>(command).name == "New 2"; };
    asked.prepare = [&](const Command&) { prepared += std::this_thread::get_id() == owner ? 1 : 100; };
    asked.queries["selection"] = [&](const ValueMap&) {
        prepared += std::this_thread::get_id() == owner ? 10 : 100;
        return Value{ValueMap{{"trackId", {std::uint64_t{1}}}}};
    };
    desk.runs.start(asked);
    CHECK(desk.finish("a").state == State::finished);
    CHECK(prepared == 11);

    // An error of that work reaches the script as an ordinary one.
    asked.id = "b";
    asked.prepare = [](const Command&) { throw Error(ErrorCode::missing, "The plug-in could not load"); };
    desk.runs.start(asked);
    const auto run = desk.finish("b");
    CHECK(run.state == State::failed);
    CHECK(run.report->outcome.failure->message == "The plug-in could not load");
}

TEST_CASE("A run that waits for the owning thread can be dropped", "[scripting]") {
    Desk desk;
    auto asked = desk.request("a", "return kj.query.selection()");
    asked.queries["selection"] = [](const ValueMap&) { return Value{}; };
    desk.runs.start(asked);
    std::this_thread::sleep_for(100ms);
    SECTION("By its client") { desk.runs.release("a", "client"); }
    SECTION("With the grant") { desk.runs.drop("client"); }
    SECTION("With the project") { desk.runs.clear(); }
    SECTION("By the work itself") {
        asked.id = "b";
        asked.queries["selection"] = [&](const ValueMap&) { desk.runs.clear(); return Value{}; };
        desk.runs.clear();
        desk.runs.start(asked);
        for (int i = 0; i < 2'000 && desk.runs.active(); ++i) {
            desk.runs.service(desk.publish);
            std::this_thread::sleep_for(5ms);
        }
    }
    CHECK_FALSE(desk.runs.active());
    CHECK_THROWS_AS(desk.runs.find("a", "client"), Error);
}

TEST_CASE("Ended runs are kept for a while", "[scripting]") {
    Desk desk;
    for (const auto* id : {"a", "b", "c", "d", "e"}) {
        desk.runs.start(desk.request(id, "return 1"));
        CHECK(desk.finish(id).state == State::finished);
    }
    CHECK_THROWS_AS(desk.runs.find("a", "client"), Error);
    CHECK_THROWS_AS(desk.runs.find("b", "someone else"), Error);
    desk.runs.release("b", "client");
    CHECK_THROWS_AS(desk.runs.find("b", "client"), Error);
    CHECK(desk.runs.find("c", "client").state == State::finished);
    desk.runs.service(desk.publish, script::ScriptRuns::Clock::now() + script::ScriptRuns::lifetime);
    CHECK_THROWS_AS(desk.runs.find("c", "client"), Error);
}
