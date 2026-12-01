#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdlib>
#include <sstream>
#include <thread>

namespace {

kj::Project project() {
    kj::Note note{{3}, {{240}, {480}, 69, 100}};
    kj::MidiClip clip{{2}, "Study", {960}, {1920}, {note}};
    kj::Track track{{1}, "Piano", {clip}};
    return {"Counterpoint", 120'000, 4, {track}};
}

} // namespace

TEST_CASE("Tick conversion uses exact floor and validates the input domain", "[unit]") {
    CHECK(kj::frame_at({1}, 120'000, 44'100).value == 22);
    CHECK(kj::frame_at({960}, 120'000, 44'100).value == 22'050);
    CHECK(kj::frame_at({kj::max_tick}, 10'000, 192'000).value == 1'200'000'000'000);
    CHECK_THROWS_AS(kj::frame_at({-1}, 120'000, 44'100), kj::Error);
    CHECK_THROWS_AS(kj::frame_at({1}, 0, 44'100), kj::Error);
}

TEST_CASE("Names allow valid UTF-8 and reject overlong forms and controls", "[unit]") {
    CHECK(kj::valid_name("Étude 日本"));
    CHECK_FALSE(kj::valid_name("   "));
    CHECK_FALSE(kj::valid_name("\xc0\xaf"));
    CHECK_FALSE(kj::valid_name("\xed\xa0\x80"));
    CHECK_FALSE(kj::valid_name("bad\nname"));
}

TEST_CASE("A failed batch leaves the exact snapshot and history intact", "[contract]") {
    kj::Session session(project());
    const auto initial = session.snapshot();
    const kj::Command batch[] = {kj::AddTrack{"Bass"}, kj::EditNote{{3},{ {1919}, {2}, 60, 110}}};
    CHECK_THROWS_AS(session.commit(initial.revision, batch), kj::Error);
    CHECK(session.snapshot().project == initial.project);
    CHECK(session.snapshot().revision == initial.revision);
    CHECK_THROWS_AS(session.undo(initial.revision), kj::Error);
    const kj::Command valid[] = {kj::AddTrack{"Bass"}};
    CHECK(session.commit(initial.revision, valid).created == std::vector<std::uint64_t>{4});
}

TEST_CASE("Preview is isolated and committed IDs survive moves and history", "[contract]") {
    kj::Session session(project());
    const kj::Command batch[] = {kj::AddTrack{"Bass"}, kj::MoveClip{{2}, {4}, {480}}};
    const auto preview = session.preview(0, batch);
    CHECK(session.snapshot().project->tracks.size() == 1);
    const auto edited = session.commit(0, batch);
    CHECK(*preview.state.project == *edited.state.project);
    CHECK(edited.state.project->tracks.front().clips.empty());
    CHECK(edited.state.project->tracks.back().clips.front().notes.front().id.value == 3);
    const auto old = session.undo(1);
    CHECK(old.project->tracks.front().clips.front().id.value == 2);
    CHECK(*session.redo(2).project == *edited.state.project);
    session.undo(3);
    const kj::Command branch[] = {kj::RemoveTrack{{1}}, kj::AddTrack{"Drums"}};
    const auto replacement = session.commit(4, branch);
    CHECK(replacement.created == std::vector<std::uint64_t>{5});
    CHECK_THROWS_AS(session.redo(5), kj::Error);
}

TEST_CASE("Writers sharing a base cannot silently overwrite one another", "[contract]") {
    kj::Session session(project());
    std::barrier start(2);
    std::atomic<int> commits{0};
    std::atomic<int> conflicts{0};
    std::atomic<int> unexpected{0};
    const auto writer = [&](const char* name) {
        const kj::Command batch[] = {kj::RenameTrack{{1}, name}};
        start.arrive_and_wait();
        try {
            session.commit(0, batch);
            ++commits;
        } catch (const kj::Error& error) {
            if (error.code == kj::ErrorCode::conflict) ++conflicts;
            else ++unexpected;
        }
    };
    std::jthread a(writer, "A");
    std::jthread b(writer, "B");
    a.join();
    b.join();
    CHECK(commits.load() == 1);
    CHECK(conflicts.load() == 1);
    CHECK(unexpected.load() == 0);
    CHECK(session.snapshot().revision == 1);
}

TEST_CASE("All discoverable batch operations resolve to their typed contract", "[contract]") {
    std::istringstream input(
        "KJ-EDIT 1\n"
        "project.set-tempo 132500\n"
        "tracks.add \"Countermelody\"\n"
        "tracks.rename 4 \"Strings\"\n"
        "clips.add 4 \"Answer\" 2880 960\n"
        "midi.add-note 5 0 480 72 102\n"
        "midi.edit-note 6 120 360 74 105\n"
        "clips.move 5 1 3120\n"
        "midi.remove-note 3\n"
        "clips.remove 2\n"
        "tracks.remove 4\n");
    const auto commands = kj::read_batch(input);
    REQUIRE(commands.size() == std::variant_size_v<kj::Command>);
    kj::Session session(project());
    const auto result = session.commit(0, commands);
    const auto& state = *result.state.project;
    CHECK(state.milli_bpm == 132'500);
    CHECK(result.created == std::vector<std::uint64_t>{4, 5, 6});
    REQUIRE(state.tracks.size() == 1);
    REQUIRE(state.tracks.front().clips.size() == 1);
    const auto& clip = state.tracks.front().clips.front();
    CHECK(clip.id.value == 5);
    CHECK(clip.start.value == 3120);
    REQUIRE(clip.notes.size() == 1);
    CHECK(clip.notes.front().data == kj::NoteData{{120}, {360}, 74, 105});
}

TEST_CASE("Persistence round trips names, ordering, scoped IDs and allocator", "[persistence]") {
    auto before = project();
    before.name = "Étude \"B\" \\ Alternate";
    before.next_id = 90;
    std::ostringstream first;
    kj::write_project(first, before);
    std::istringstream input(first.str());
    const auto after = kj::read_project(input);
    CHECK(after == before);
    std::ostringstream second;
    kj::write_project(second, after);
    CHECK(first.str() == second.str());
}

TEST_CASE("Malformed and unsupported project inputs fail closed", "[persistence]") {
    for (const auto* broken : {
             "KJ-PROJECT 2\n",
             "KJ-PROJECT 1\nproject \"x\" 120000 3\ntrack 1 \"T\"\nclip 1 \"C\" 0 1\nend\n",
             "KJ-PROJECT 1\nproject \"x\" 120000 3\nclip 2 \"C\" 0 1\nend\n",
             "KJ-PROJECT 1\nproject \"x\" 120000 3\ntrack -1 \"T\"\nend\n",
             "KJ-PROJECT 1\nproject \"x\"120000 3\nend\n",
             "KJ-PROJECT 1\nproject \"\\q\" 120000 3\nend\n",
             "KJ-PROJECT 1\nproject \"x\" 120000 3\nend\nextra",
             "KJ-PROJECT 1\nproject \"x\" 120000 3\ntrack 1 \"T\"\n"}) {
        CAPTURE(broken);
        std::istringstream input(broken);
        CHECK_THROWS_AS(kj::read_project(input), kj::Error);
    }
    std::istringstream large(std::string(1025, 'x'));
    CHECK_THROWS_AS(kj::read_project(large), kj::Error);
}

TEST_CASE("The offline renderer aligns silence, notes and clip boundaries", "[audio]") {
    const auto source = project();
    const auto audio = kj::render_reference(source);
    REQUIRE(audio.mono.size() == 72'000);
    CHECK(std::ranges::all_of(audio.mono.begin(), audio.mono.begin() + 30'000, [](auto s) { return s == 0; }));
    CHECK(std::ranges::any_of(audio.mono.begin() + 30'000, audio.mono.begin() + 42'000, [](auto s) { return s > 1'000; }));
    CHECK(std::ranges::all_of(audio.mono.begin() + 42'000, audio.mono.end(), [](auto s) { return s == 0; }));
    CHECK(kj::render_reference(source).mono == audio.mono);
    auto large = source;
    large.tracks.front().clips.front().length = {kj::max_tick - 960};
    CHECK_THROWS_AS(kj::render_reference(large), kj::Error);
}

TEST_CASE("Velocity affects signal amplitude and simultaneous voices mix", "[audio]") {
    auto source = project();
    const auto loud = kj::render_reference(source);
    auto& notes = source.tracks.front().clips.front().notes;
    notes.front().data.velocity = 50;
    const auto soft = kj::render_reference(source);
    source.next_id++;
    notes.push_back({{4}, notes.front().data});
    const auto doubled = kj::render_reference(source);
    const auto peak = [](const kj::OfflineAudio& audio) { return std::ranges::max(audio.mono); };
    CHECK(std::abs(peak(soft) * 2 - peak(loud)) <= 1);
    CHECK(doubled.mono == loud.mono);
}
