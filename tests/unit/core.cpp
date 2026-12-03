#include <kj/api.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>
#include <kj/playback.hpp>
#include <kj/transport_state.hpp>
#include <navigation/Timeline.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <barrier>
#include <cstdlib>
#include <sstream>
#include <thread>

TEST_CASE("Stale callback publication cannot override seek, pause or stop", "[audio]") {
    kj::TransportCursor cursor;
    cursor.control([](auto& p) { p.mode = kj::TransportMode::playing; });
    const auto first = cursor.read();
    CHECK(cursor.publish(first, {120}, false));
    const auto callback = cursor.read();
    cursor.control([](auto& p) { p.tick = {480}; p.processed = false; });
    CHECK_FALSE(cursor.publish(callback, {240}, true));
    CHECK(cursor.read().tick.value == 480);
    CHECK(cursor.read().mode == kj::TransportMode::playing);
    const auto after_seek = cursor.read();
    cursor.control([](auto& p) { p.mode = kj::TransportMode::paused; });
    CHECK_FALSE(cursor.publish(after_seek, {600}, false));
    const auto after_pause = cursor.read();
    cursor.control([](auto& p) { p.mode = kj::TransportMode::stopped; p.tick = {}; });
    CHECK_FALSE(cursor.publish(after_pause, {720}, true));
    CHECK(cursor.read().tick.value == 0);
    CHECK(cursor.read().mode == kj::TransportMode::stopped);
}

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

TEST_CASE("Transaction creation budgets fail atomically in preview and commit", "[contract]") {
    kj::Session session(kj::Project{"Budget", 120'000, 1, {}});
    const auto initial = session.snapshot();
    const std::array<kj::Command, 2> batch{kj::AddTrack{"First"}, kj::AddTrack{"Second"}};
    CHECK_THROWS_AS(session.preview(0, batch, 1), kj::Error);
    CHECK_THROWS_AS(session.commit(0, batch, 1), kj::Error);
    CHECK(session.snapshot().project == initial.project);
    CHECK(session.snapshot().revision == initial.revision);
    CHECK_FALSE(session.can_undo());
    CHECK(session.commit(0, batch, 2).created == std::vector<std::uint64_t>{1, 2});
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
        "tracks.remove 4\n"
        "clips.rename 5 \"Answer B\"\n"
        "clips.resize 5 1200\n"
        "clips.duplicate 5 1 5400\n"
        "clips.remove 7\n"
        "midi.move-notes 5 120 2 6\n"
        "midi.quantize-notes 5 480 6\n"
        "midi.duplicate-notes 5 6\n");
    const auto commands = kj::read_batch(input);
    REQUIRE(commands.size() == std::variant_size_v<kj::Command> + 1);
    kj::Session session(project());
    const auto result = session.commit(0, commands);
    const auto& state = *result.state.project;
    CHECK(state.milli_bpm == 132'500);
    CHECK(result.created == std::vector<std::uint64_t>{4, 5, 6, 7, 8, 9});
    REQUIRE(state.tracks.size() == 1);
    REQUIRE(state.tracks.front().clips.size() == 1);
    const auto& clip = state.tracks.front().clips.front();
    CHECK(clip.id.value == 5);
    CHECK(clip.start.value == 3120);
    CHECK(clip.name == "Answer B");
    CHECK(clip.length.value == 1200);
    REQUIRE(clip.notes.size() == 2);
    CHECK(clip.notes.front().data == kj::NoteData{{480}, {360}, 76, 105});
    CHECK(clip.notes.back().id.value == 9);
    CHECK(clip.notes.back().data == kj::NoteData{{840}, {360}, 76, 105});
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

TEST_CASE("Clip resize refuses note loss and duplication allocates fresh IDs", "[contract]") {
    kj::Session session(project());
    const std::array<kj::Command, 1> truncate{kj::ResizeClip{{2}, {700}}};
    CHECK_THROWS_AS(session.commit(0, truncate), kj::Error);
    CHECK_FALSE(session.can_undo());
    const std::array<kj::Command, 1> duplicate{kj::DuplicateClip{{2}, {1}, {3840}}};
    const auto result = session.commit(0, duplicate);
    REQUIRE(result.created == std::vector<std::uint64_t>{4, 5});
    const auto& clips = result.state.project->tracks.front().clips;
    REQUIRE(clips.size() == 2);
    CHECK(clips.back().notes.front().id.value == 5);
    CHECK(clips.back().notes.front().data == clips.front().notes.front().data);
    CHECK(session.can_undo());
    session.undo(1);
    CHECK(session.can_redo());
}

TEST_CASE("Group MIDI edits preserve intervals and reject invalid batches atomically", "[contract]") {
    auto source = project();
    source.tracks.front().clips.front().notes.push_back({{4}, {{365}, {240}, 74, 80}});
    source.next_id = 5;
    kj::Session session(source);
    const std::array<kj::Command, 1> move{kj::MoveNotes{{2}, {240}, -2, {{3}, {4}}}};
    const auto preview = session.preview(0, move);
    CHECK(session.snapshot().revision == 0);
    const auto changed = session.commit(0, move);
    CHECK(*changed.state.project == *preview.state.project);
    const auto& notes = changed.state.project->tracks.front().clips.front().notes;
    CHECK(notes[1].data.start.value - notes[0].data.start.value == 125);
    CHECK(notes[1].data.pitch - notes[0].data.pitch == 5);
    CHECK(notes[0].data.velocity == 100);
    CHECK_THROWS_AS(session.commit(0, move), kj::Error);

    const std::array<kj::Command, 2> invalid{kj::SetTempo{160'000}, kj::MoveNotes{{2}, {0}, 57, {{3}, {4}}}};
    CHECK_THROWS_AS(session.commit(1, invalid), kj::Error);
    CHECK(session.snapshot().project == changed.state.project);
    const std::array<kj::Command, 1> repeated{kj::DuplicateNotes{{2}, {{3}, {3}}}};
    CHECK_THROWS_AS(session.commit(1, repeated), kj::Error);
    const std::array<kj::Command, 1> unknown{kj::QuantizeNotes{{2}, {240}, {{3}, {500}}}};
    CHECK_THROWS_AS(session.commit(1, unknown), kj::Error);

    const std::array<kj::Command, 1> duplicate{kj::DuplicateNotes{{2}, {{4}, {3}}}};
    CHECK(session.commit(1, duplicate).created == std::vector<std::uint64_t>{5, 6});
    const auto undone = session.undo(2);
    const std::array<kj::Command, 1> no_op{kj::QuantizeNotes{{2}, {240}, {{3}}}};
    CHECK(session.commit(undone.revision, no_op).state.project == undone.project);
    CHECK(session.snapshot().revision == undone.revision);
    CHECK(session.can_redo());
    CHECK(session.redo(undone.revision).project->tracks.front().clips.front().notes.size() == 4);
}

TEST_CASE("MIDI viewport preserves time anchors and snaps signed deltas", "[unit]") {
    kj::ui::Timeline t;
    t.scroll(100);
    CHECK(t.tick(t.x(7680)) == 7680);
    const auto at = t.tick(183);
    t.zoom(1.7, 183);
    CHECK(t.tick(183) == at);
    CHECK(kj::ui::snap_to(239, 240) == 240);
    CHECK(kj::ui::snap_to(-121, 240) == -240);
    CHECK(kj::ui::snap_to(119, 0) == 119);
    CHECK(kj::ui::black_key(61));
    CHECK_FALSE(kj::ui::black_key(60));
}

TEST_CASE("Playback uses half-open timing and reconstructs phases after seek", "[audio]") {
    auto composition = project();
    auto& clip = composition.tracks.front().clips.front();
    clip.notes.push_back({{4}, {{240}, {480}, 72, 90}});
    composition.next_id = 5;
    const auto plan = kj::prepare_playback(composition, 48000);
    REQUIRE(plan.voices.size() == 2);
    REQUIRE(plan.voices[0].begin == 30000);
    REQUIRE(plan.voices[0].end == 42000);
    std::array<float, 700> full{};
    std::array<float, 256> after_seek{};
    kj::process_playback(plan, 29900, full);
    CHECK(std::ranges::all_of(full.begin(), full.begin() + 100, [](float s) { return s == 0; }));
    CHECK(std::ranges::any_of(full.begin() + 101, full.end(), [](float s) { return s != 0; }));
    kj::process_playback(plan, 30200, after_seek);
    CHECK(std::ranges::equal(after_seek, std::span(full).subspan(300, 256)));
    kj::process_playback(plan, 42000, after_seek);
    CHECK(std::ranges::all_of(after_seek, [](float s) { return s == 0; }));
    CHECK(kj::playback_tick(plan, 42000).value == 1680);
    CHECK_THROWS_AS(kj::prepare_playback(composition, 441), kj::Error);
}
