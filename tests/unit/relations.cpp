// #233 (ADR-093): roles of tracks, and what is known about pairs of them.
#include <catch2/catch_test_macros.hpp>
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/project_plan.hpp>
#include <kj/queries.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <map>
#include <sstream>

using namespace kj;

namespace {
const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}

std::uint64_t id_of(const std::string& text) { return std::stoull(text); }

EditResult edit(Session& session, const std::string& lines) {
    std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
    return session.commit(session.snapshot().revision, read_batch(input));
}

std::string text_of(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}

std::string json(const Value& value) {
    std::ostringstream out;
    write_client_json(out, value);
    return out.str();
}

// Two guitars with two takes of three microphones each.
struct Song {
    Song() {
        for (const std::string guitar : {"Left", "Right"}) {
            const auto root = add("tracks.add \"" + guitar + '"', guitar, "instrument");
            for (const std::string take : {"A", "B"}) {
                const auto parent = add("tracks.add-child " + root + " \"" + guitar + take + '"', guitar + take, "take");
                for (const std::string source : {"SM57", "Condenser", "DI"})
                    add("tracks.add-child " + parent + " \"" + source + '"', guitar + take + source, source == "DI" ? "direct" : "microphone");
            }
        }
    }
    std::string add(const std::string& line, const std::string& name, const std::string& role) {
        ids[name] = std::to_string(edit(session, line).created.front());
        edit(session, "tracks.set-role " + ids[name] + " \"" + role + '"');
        return ids[name];
    }
    std::string relate(const std::string& kind, const std::string& from, const std::string& to, const std::string& state = "proposed") {
        return std::to_string(edit(session, "relations.add \"" + kind + "\" " + ids.at(from) + ' ' + ids.at(to) + " \"" + state +
                                                "\" \"agent\" \"\"").created.front());
    }
    void relate_all() {
        for (const std::string guitar : {"Left", "Right"}) {
            relate("alternative", guitar + "A", guitar + "B");
            for (const std::string take : {"A", "B"})
                for (const std::string source : {"Condenser", "DI"}) relate("same-source", guitar + take + "SM57", guitar + take + source);
        }
        relate("double", "LeftA", "RightA", "confirmed");
    }
    const Project& project() const { return *session.snapshot().project; }
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    std::map<std::string, std::string> ids;
};
} // namespace

TEST_CASE("ROUTE-005 roles and relations survive save, undo and combination", "[contract][persistence]") {
    Song song;
    const auto base = song.project();
    song.relate_all();
    const auto full = song.project();
    CHECK(full.relations.size() == 11);
    std::istringstream stored(text_of(full));
    CHECK(read_project(stored) == full);

    for (int i = 0; i < 11; ++i) song.session.undo(song.session.snapshot().revision);
    CHECK(song.project().relations.empty());
    CHECK(song.project().tracks == full.tracks);
    for (int i = 0; i < 11; ++i) song.session.redo(song.session.snapshot().revision);
    CHECK(song.project().relations == full.relations);

    const auto apply = [](const Project& from, const std::string& lines) {
        Session session{from, devices()};
        return lines.empty() ? from : *edit(session, lines).state.project;
    };
    const auto combined = [&](const Project& from, const Project& ours, const Project& theirs) {
        const auto plan = combine_projects(from, ours, theirs, {}, devices());
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        std::string batch;
        for (const auto& step : plan.steps) batch += (batch.empty() ? "" : "\n") + step.record;
        return apply(ours, batch);
    };
    const auto louder = apply(base, "tracks.set-gain " + song.ids.at("Left") + " -200");
    CHECK(combined(base, louder, full).relations == full.relations);
    const auto first = std::to_string(full.relations.front().id.value);
    const auto judged = apply(full, "relations.set-state " + first + " \"rejected\"\nrelations.set-note " + first + " \"Different songs\"\ntracks.set-role " +
                                        song.ids.at("LeftADI") + " \"room\"");
    const auto merged = combined(full, apply(full, "tracks.set-gain " + song.ids.at("Left") + " -200"), judged);
    CHECK(merged.relations == judged.relations);
    CHECK(merged.relations.front().note == "Different songs");
    CHECK(find_relation(merged, RelationKind::alternative, {id_of(song.ids.at("LeftB"))}, {id_of(song.ids.at("LeftA"))})->state == RelationState::rejected);
    CHECK(std::ranges::find(merged.tracks, TrackId{id_of(song.ids.at("LeftADI"))}, &Track::id)->role == TrackRole::room);
}

TEST_CASE("ROUTE-005 a removed track takes its relations with it", "[contract]") {
    Song song;
    song.relate_all();
    const auto before = song.project();
    edit(song.session, "tracks.remove " + song.ids.at("LeftASM57"));
    CHECK(song.project().relations.size() == 9);
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project() == before);
}

TEST_CASE("ROUTE-005 a rejected relation is not proposed again", "[contract]") {
    Song song;
    const auto id = song.relate("double", "LeftA", "RightA");
    edit(song.session, "relations.set-state " + id + " \"rejected\"");
    try {
        song.relate("double", "RightA", "LeftA");
        FAIL("The same relation was added twice");
    } catch (const Error& error) {
        CHECK(std::string(error.what()).find(id + ", rejected") != std::string::npos);
    }
    CHECK_NOTHROW(song.relate("bleed", "RightA", "LeftA"));
    CHECK_THROWS_AS(song.relate("double", "LeftA", "LeftA"), Error);
    CHECK_THROWS_AS(song.relate("phase", "LeftA", "RightB"), Error);
    CHECK_THROWS_AS(edit(song.session, "tracks.set-role " + song.ids.at("Left") + " \"vocal\""), Error);
    edit(song.session, "relations.remove " + id);
    CHECK_NOTHROW(song.relate("double", "RightA", "LeftA"));
}

TEST_CASE("ROUTE-005 one read gives everything connected to a track", "[contract][coverage]") {
    Song song;
    song.relate_all();
    const auto take = song.ids.at("LeftA"), other = song.ids.at("RightA");
    const auto bus = std::to_string(edit(song.session, "groups.add \"Reverb\"").created.front());
    edit(song.session, "routing.add-send " + take + ' ' + bus + " -600 0");
    const auto slot = std::to_string(edit(song.session, "inserts.add " + other + " \"kj.compressor\" 0").created.front());
    edit(song.session, "inserts.set-key " + other + ' ' + slot + ' ' + take + " 1");
    const auto rows = json(read_project("connections", song.project(), devices(), {{"track", {id_of(take)}}}));
    const auto has = [&](const std::string& part) {
        INFO(part);
        INFO(rows);
        CHECK(rows.find(part) != std::string::npos);
    };
    has(R"({"connection":"relation","track":")" + song.ids.at("LeftB") + R"(","id":)");
    has(R"("kind":"alternative","from":")" + take + R"(","to":")" + song.ids.at("LeftB") + R"(","state":"proposed","author":"agent","note":""})");
    has(R"("kind":"double")");
    has(R"({"connection":"parent","track":")" + song.ids.at("Left") + R"("})");
    has(R"({"connection":"child","track":")" + song.ids.at("LeftASM57") + R"("})");
    has(R"({"connection":"send","group":")" + bus + R"("})");
    has(R"({"connection":"key","channel":")" + other + R"(","slot":")" + slot + R"(","direction":"to"})");
    CHECK(rows.find("\"output\"") == std::string::npos);
    CHECK(json(read_project("connections", song.project(), devices(), {{"track", {id_of(other)}}})).find(
              R"({"connection":"key","channel":")" + take + R"(","slot":")" + slot + R"(","direction":"from"})") != std::string::npos);
    CHECK_THROWS_AS(read_project("connections", song.project(), devices(), {{"track", {std::uint64_t{9999}}}}), Error);
}
