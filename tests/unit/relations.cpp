// #233 (ADR-093): roles of tracks, and what is known about pairs of them.
#include <catch2/catch_test_macros.hpp>
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/media_services.hpp>
#include <kj/persistence.hpp>
#include <kj/project_plan.hpp>
#include <kj/queries.hpp>
#include <kj/sample_pair.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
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
        Session session{from, devices(), application_media_services()};
        return lines.empty() ? from : *edit(session, lines).state.project;
    };
    const auto combined = [&](const Project& from, const Project& ours, const Project& theirs) {
        const auto plan = combine_projects(from, ours, theirs, {}, devices(), application_media_services());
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
    has(R"("kind":"alternative","from":")" + take + R"(","to":")" + song.ids.at("LeftB") + R"(","state":"proposed","author":"agent","note":"","measured":null,"heard":null})");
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

namespace {
constexpr unsigned rate = 48000;

// A drum with a ringing body and a rattle that lasts `rattle` seconds, twice a second and never quite in time.
std::vector<float> drum(std::size_t frames, double tone, double rattle, unsigned seed) {
    std::vector<float> result(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<double> noise(-1, 1), late(-600, 600);
    for (double at = 2000; at < static_cast<double>(frames); at += rate / 2.0 + late(random))
        for (std::size_t i = 0; i < rate / 4 && static_cast<std::size_t>(at) + i < frames; ++i) {
            const auto t = static_cast<double>(i) / rate;
            result[static_cast<std::size_t>(at) + i] += static_cast<float>(0.4 * std::sin(2 * 3.14159265 * tone * t) * std::exp(-t / 0.06) +
                                                                          0.4 * noise(random) * std::exp(-t / rattle));
        }
    return result;
}

std::vector<float> heard(const std::vector<float>& sound, std::size_t delay, float gain) {
    std::vector<float> result(sound.size());
    for (std::size_t i = delay; i < sound.size(); ++i) result[i] = gain * sound[i - delay];
    return result;
}

std::vector<float> mixed(std::vector<float> a, const std::vector<float>& b) {
    for (std::size_t i = 0; i < a.size(); ++i) a[i] += b[i];
    return a;
}

SamplePair compared(const std::vector<float>& a, const std::vector<float>& b, double shift = 0) {
    return compare_samples({a, rate, 1, {0, a.size()}}, {b, rate, 1, {0, b.size()}}, shift);
}
} // namespace

TEST_CASE("ROUTE-005 two microphones give their delay and polarity", "[audio]") {
    const auto snare = drum(rate * 8, 195, 0.05, 1), kick = drum(rate * 8, 55, 0.003, 2);
    // The bottom microphone hears the drum turned over and later, and both hear the kick from another place.
    const auto top = mixed(heard(snare, 7, 1.0f), heard(kick, 115, 0.1f));
    const auto bottom = mixed(heard(snare, 22, -0.7f), heard(kick, 106, 0.12f));
    const auto pair = compared(top, bottom);
    CHECK(pair.delay == 15);
    CHECK(pair.inverted);
    CHECK(pair.strength > 0.9);
    CHECK(pair.clarity > 0.1);
    const auto swapped = compared(bottom, top);
    CHECK(swapped.delay == -15);
    CHECK(swapped.inverted);
    const auto room = compared(top, heard(snare, 7 + 580, 0.3f));
    CHECK(room.delay == 580);
    CHECK_FALSE(room.inverted);
    CHECK(compared(snare, kick).strength < 0.2);
    // A sound that only rings matches almost as well half a cycle away with the other polarity, and says so.
    const auto ring = drum(rate * 8, 195, 0.0005, 3);
    CHECK(compared(ring, heard(ring, 15, -1.0f)).clarity < 0.1);
    CHECK(compared(snare, std::vector<float>(snare.size())).strength == 0);
}

TEST_CASE("ROUTE-005 a measured relation says what is heard now", "[contract][persistence]") {
    const auto snare = drum(rate * 6, 195, 0.05, 1);
    Session session{Project{"Song", 120'000, 1, {}}, devices(), application_media_services()};
    const auto admit = [&](const char* name, const std::vector<float>& samples) {
        const std::array<Command, 1> command{AdmitAudioAsset{name, AssetMedia::create(rate, 1, samples)}};
        session.commit(session.snapshot().revision, command);
    };
    admit("Top", snare);
    admit("Bottom", heard(snare, 48, -0.7f));
    const auto id = [&](const std::string& line) { return std::to_string(edit(session, line).created.front()); };
    const auto top = id("tracks.add \"Top\""), bottom = id("tracks.add \"Bottom\"");
    const auto first = id("audio-regions.add " + top + " 1 0 0 " + std::to_string(snare.size()));
    // The second file starts 480 ticks later, half a beat or 250 ms, from the same moment of its recording.
    const auto second = id("audio-regions.add " + bottom + " 2 480 12000 200000");
    const auto relation = id("relations.add \"same-source\" " + top + ' ' + bottom + " \"proposed\" \"agent\" \"\"");
    edit(session, "relations.measure " + relation);
    const auto measured = [&] { return session.snapshot().project->relations.front().measured; };
    REQUIRE(measured());
    CHECK(measured()->delay_us == 1000);
    CHECK(measured()->inverted);
    CHECK(measured()->clear());
    CHECK(measured()->start == 12000);
    CHECK(measured()->frames == 200000);
    const auto now = [&] { return heard_pair(*session.snapshot().project, session.snapshot().project->relations.front()); };
    CHECK(now()->delay_us == 1000);
    CHECK(now()->inverted);

    const auto before = measured();
    edit(session, "tracks.set-polarity " + bottom + " 1\naudio-regions.split " + first + " 960");
    CHECK_FALSE(now()->inverted);
    CHECK(now()->delay_us == 1000);
    edit(session, "audio-regions.move " + second + ' ' + bottom + " 960");
    CHECK(now()->delay_us == 251'000);
    CHECK(measured() == before);

    std::istringstream stored(text_of(*session.snapshot().project));
    CHECK(read_project(stored) == *session.snapshot().project);
    edit(session, "audio-regions.remove " + second);
    CHECK_FALSE(now());
    CHECK_THROWS_AS(edit(session, "relations.measure " + relation), Error);
    CHECK(measured() == before);
    edit(session, "assets.remove 2");
    CHECK_FALSE(measured());

    const auto takes = id("relations.add \"alternative\" " + top + ' ' + bottom + " \"proposed\" \"agent\" \"\"");
    CHECK_THROWS_AS(edit(session, "relations.measure " + takes), Error);
}
