#include "../test_devices.hpp"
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
    kj::MidiClip clip{{2}, "Study", {960}, {1920}, {1}};
    kj::Track track{{1}, "Piano", {clip}};
    return {"Counterpoint", 120'000, 4, {track}, {{{1}, "Study", {1920}, {note}}}, 2};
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
    CHECK(kj::source_of(*edited.state.project, edited.state.project->tracks.back().clips.front())
              .notes.front().id.value == 3);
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

TEST_CASE("Legacy batch operations retain identities and ordering", "[contract]") {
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
    REQUIRE(commands.size() == 17);
    kj::Session session(project());
    const auto result = session.commit(0, commands);
    const auto& state = *result.state.project;
    CHECK(state.initial_tempo() == 132'500);
    CHECK(result.created == std::vector<std::uint64_t>{4, 5, 6, 7, 8, 9});
    REQUIRE(state.tracks.size() == 1);
    REQUIRE(state.tracks.front().clips.size() == 1);
    const auto& clip = state.tracks.front().clips.front();
    CHECK(clip.id.value == 5);
    CHECK(clip.start.value == 3120);
    CHECK(clip.name == "Answer B");
    CHECK(clip.length.value == 1200);
    const auto& notes = kj::source_of(state, clip).notes;
    REQUIRE(notes.size() == 2);
    CHECK(notes.front().data == kj::NoteData{{480}, {360}, 76, 105});
    CHECK(notes.back().id.value == 9);
    CHECK(notes.back().data == kj::NoteData{{840}, {360}, 76, 105});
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
             "KJ-PROJECT 99\n",
             "KJ-PROJECT 2\nproject \"x\" 120000 3 2\ntrack 1 \"T\"\nclip 2 \"C\" 0 1 1\nend\n",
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
    const auto audio = kj::render_reference(source, kj::test::devices());
    REQUIRE(audio.mono.size() == 72'000);
    CHECK(std::ranges::all_of(audio.mono.begin(), audio.mono.begin() + 30'000, [](auto s) { return s == 0; }));
    CHECK(std::ranges::any_of(audio.mono.begin() + 30'000, audio.mono.begin() + 42'000, [](auto s) { return s > 1'000; }));
    CHECK(std::ranges::all_of(audio.mono.begin() + 42'000, audio.mono.end(), [](auto s) { return s == 0; }));
    CHECK(kj::render_reference(source, kj::test::devices()).mono == audio.mono);
    auto large = source;
    large.tracks.front().clips.front().length = {kj::max_tick - 960};
    large.sources.front().length = {kj::max_tick - 960};
    CHECK_THROWS_AS(kj::render_reference(large, kj::test::devices()), kj::Error);
}

TEST_CASE("Velocity affects signal amplitude and simultaneous voices mix", "[audio]") {
    auto source = project();
    const auto loud = kj::render_reference(source, kj::test::devices());
    auto& notes = source.sources.front().notes;
    notes.front().data.velocity = 50;
    const auto soft = kj::render_reference(source, kj::test::devices());
    source.next_id++;
    notes.push_back({{4}, notes.front().data});
    const auto doubled = kj::render_reference(source, kj::test::devices());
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
    const auto& copy = kj::source_of(*result.state.project, clips.back());
    CHECK(copy.notes.front().id.value == 5);
    CHECK(copy.notes.front().data == kj::source_of(*result.state.project, clips.front()).notes.front().data);
    CHECK(session.can_undo());
    session.undo(1);
    CHECK(session.can_redo());
}

TEST_CASE("Group MIDI edits preserve intervals and reject invalid batches atomically", "[contract]") {
    auto source = project();
    source.sources.front().notes.push_back({{4}, {{365}, {240}, 74, 80}});
    source.next_id = 5;
    kj::Session session(source);
    const std::array<kj::Command, 1> move{kj::MoveNotes{{2}, {240}, -2, {{3}, {4}}}};
    const auto preview = session.preview(0, move);
    CHECK(session.snapshot().revision == 0);
    const auto changed = session.commit(0, move);
    CHECK(*changed.state.project == *preview.state.project);
    const auto& notes = changed.state.project->sources.front().notes;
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
    CHECK(session.redo(undone.revision).project->sources.front().notes.size() == 4);
}

TEST_CASE("Linked placements share one source and Make Unique detaches its notes", "[contract][audio][persistence]") {
    using namespace kj;
    Session session(project());
    const Command link[]{
        DuplicateLinked{{2}, {1}, {2880}}, AddTrack{"Bass"},
        DuplicateLinked{{2}, {5}, {960}}, MoveClip{{6}, {5}, {4800}}};
    const auto linked = session.commit(0, link);
    CHECK(linked.created == std::vector<std::uint64_t>{4, 5, 6});
    CHECK(linked.created_sources.empty());
    CHECK(linked.state.project->sources.size() == 1);
    REQUIRE(prepare_playback(*linked.state.project, 48'000, kj::test::devices()).voices.size() == 3);
    const auto& original_notes = linked.state.project->sources.front().notes;
    REQUIRE(original_notes.size() == 1);

    const Command shared_edit[]{MoveNotes{{4}, {240}, 0, {{3}}}};
    const auto shared = session.commit(1, shared_edit);
    const auto placed = prepare_playback(*shared.state.project, 48'000, kj::test::devices());
    REQUIRE(placed.voices.size() == 3);
    CHECK(placed.voices[0].begin == frame_at({1440}, 120'000, 48'000).value);
    CHECK(placed.voices[1].begin == frame_at({3360}, 120'000, 48'000).value);
    CHECK(placed.voices[2].begin == frame_at({5280}, 120'000, 48'000).value);

    const Command overlap[]{MoveClip{{4}, {1}, {960}}};
    const auto overlapping = session.preview(2, overlap);
    const auto plan = prepare_playback(*overlapping.state.project, 48'000, kj::test::devices());
    CHECK(plan.voices[0].begin == plan.voices[1].begin);
    CHECK(render_reference(*overlapping.state.project, kj::test::devices()).mono != render_reference(*shared.state.project, kj::test::devices()).mono);

    const Command reject[]{ResizeClip{{4}, {3840}}};
    CHECK_THROWS_AS(session.commit(2, reject), Error);
    const Command blocked_remove[]{RemoveSource{{1}}};
    CHECK_THROWS_AS(session.commit(2, blocked_remove), Error);
    const Command bad_reference[]{AddSource{"Transient", {1920}}, RebindClip{{4}, {999}}};
    CHECK_THROWS_AS(session.commit(2, bad_reference), Error);
    CHECK(session.snapshot().project == shared.state.project);

    const Command detach[]{MakeUnique{{6}}, EditNote{{7}, {{480}, {480}, 69, 25}}};
    const auto candidate = session.preview(2, detach);
    CHECK(session.snapshot().project == shared.state.project);
    const auto edited = session.commit(2, detach);
    CHECK(candidate.created_sources == std::vector<SourceId>{{2}});
    CHECK(candidate.created == std::vector<std::uint64_t>{7});
    CHECK(*candidate.state.project == *edited.state.project);
    CHECK(render_reference(*candidate.state.project, kj::test::devices()).mono == render_reference(*edited.state.project, kj::test::devices()).mono);
    const auto& clip = edited.state.project->tracks.back().clips.front();
    CHECK(clip.id.value == 6);
    CHECK(clip.start.value == 4800);
    CHECK(source_of(*edited.state.project, clip).notes.front().data.velocity == 25);
    CHECK(source_of(*edited.state.project, edited.state.project->tracks.front().clips.front())
              .notes.front().data.velocity == 100);

    const auto undone = session.undo(3);
    CHECK(undone.project->next_source_id == 3);
    CHECK(undone.project->tracks.back().clips.front().source == SourceId{1});
    CHECK(*session.redo(4).project == *edited.state.project);
    const Command remove_uses[]{RemoveClip{{4}}, RemoveTrack{{1}}, RemoveTrack{{5}}};
    const auto unused = session.commit(5, remove_uses);
    CHECK(unused.state.project->sources.size() == 2);
    CHECK(source_uses(*unused.state.project, {1}) == 0);
    const auto removed = session.commit(6, blocked_remove);
    CHECK(removed.state.project->sources.size() == 1);
    CHECK(session.undo(7).project->sources.size() == 2);
    CHECK(session.undo(8).project->tracks.back().clips.front().source == SourceId{2});

    std::ostringstream bytes;
    write_project(bytes, *edited.state.project);
    std::istringstream input(bytes.str());
    CHECK(read_project(input) == *edited.state.project);
}

TEST_CASE("Removing unused sources keeps referenced sources and undoes in one step", "[contract]") {
    using namespace kj;
    Session session(project());
    const Command setup[]{AddTrack{"Bass"}, AddSource{"Spare", {1920}}};
    const auto prepared = session.commit(0, setup);
    const auto bass = TrackId{prepared.created.front()};
    const Command duplicate[]{DuplicateLinked{{2}, bass, {0}}};
    session.commit(1, duplicate);
    REQUIRE(session.snapshot().project->sources.size() == 2);

    // The linked clip on Bass keeps source 1; the never-placed source goes.
    const Command first[]{RemoveTrack{{1}}, RemoveUnusedSources{}};
    const auto kept = session.commit(2, first);
    REQUIRE(kept.state.project->sources.size() == 1);
    CHECK(source_uses(*kept.state.project, kept.state.project->sources.front().id) == 1);

    // Without the cleanup a removed track leaves its source; with it the source goes in the same step.
    const Command last[]{RemoveTrack{bass}};
    CHECK(session.preview(3, last).state.project->sources.size() == 1);
    const Command cleaned[]{RemoveTrack{bass}, RemoveUnusedSources{}};
    const auto removed = session.commit(3, cleaned);
    CHECK(removed.state.project->sources.empty());
    CHECK(*session.undo(4).project == *kept.state.project);

    std::istringstream batch("KJ-EDIT 1\nsources.remove-unused\n");
    const auto parsed = read_batch(batch);
    REQUIRE(parsed.size() == 1);
    CHECK(std::holds_alternative<RemoveUnusedSources>(parsed.front()));
}

TEST_CASE("Repeated source notes are bounded as runtime work", "[audio]") {
    using namespace kj;
    auto score = project();
    auto& clips = score.tracks.front().clips;
    auto& source = score.sources.front();
    clips.front().length = source.length = {1000};
    clips.front().start = {};
    source.notes.clear();
    for (int i = 0; i < 1000; ++i) {
        source.notes.push_back({{score.next_id++}, {{i}, {1}, 69, 80}});
    }
    for (int i = 0; i < 1000; ++i)
        clips.push_back({{score.next_id++}, "Repeat", {1000}, {1000}, source.id});
    validate(score);
    CHECK_THROWS_AS(prepare_playback(score, 48'000, kj::test::devices()), Error);
    CHECK_THROWS_AS(render_reference(score, kj::test::devices()), Error);
    CHECK(render_signal(score, {48'000, TickRange{{0}, {1000}}}, kj::test::devices()).scheduled_note_frames == 25'000);
}

TEST_CASE("Format 1 clips with identical content migrate independently", "[persistence]") {
    using namespace kj;
    std::istringstream input(
        "KJ-PROJECT 1\nproject \"Legacy\" 120000 50\ntrack 1 \"T\"\n"
        "clip 2 \"A\" 0 960\nnote 3 0 480 69 100\n"
        "clip 4 \"B\" 960 960\nnote 5 0 480 69 100\nend\n");
    const auto score = read_project(input);
    CHECK(score.next_id == 50);
    REQUIRE(score.sources.size() == 2);
    CHECK(score.tracks.front().clips[0].source != score.tracks.front().clips[1].source);
    CHECK(score.sources.front().notes.front().id.value == 3);
    CHECK(score.sources.back().notes.front().id.value == 5);
    auto corrupt = score;
    corrupt.sources.back().id = corrupt.sources.front().id;
    CHECK_THROWS_AS(validate(corrupt), Error);
    corrupt = score;
    corrupt.sources.back().notes.front().id = corrupt.sources.front().notes.front().id;
    CHECK_THROWS_AS(validate(corrupt), Error);
    corrupt = score;
    corrupt.tracks.front().clips.back().length = {1000};
    CHECK_THROWS_AS(validate(corrupt), Error);
}

TEST_CASE("MIDI viewport preserves time anchors and snaps signed deltas", "[unit]") {
    kj::ui::Timeline t;
    t.scroll(100);
    CHECK(t.tick(t.x(7680)) == 7680);
    const auto at = t.tick(183);
    t.zoom(1.7, 183);
    CHECK(t.tick(183) == at);
    // Zooming around the playhead keeps it in place, or centres it when it was off screen.
    const auto cursor_x = t.x(7680);
    t.zoom_at_tick(2.0, 7680, 2000);
    CHECK(std::abs(t.x(7680) - cursor_x) < 1.0f);
    t.zoom_at_tick(0.5, 200'000, 1000);
    CHECK(std::abs(t.x(200'000) - 500.0f) < 1.0f);
    t.offset = 300'000;
    t.zoom_at_tick(1.3, 250'000, 1000);
    CHECK(std::abs(t.x(250'000) - 500.0f) < 1.0f);
    // At the widest zoom an hour-long position keeps its pixel through repeated steps.
    kj::ui::Timeline deep;
    deep.pixels_per_beat = 20'000;
    const std::int64_t late = 7'200 * kj::ticks_per_quarter + 37;
    deep.offset = static_cast<double>(late) - 400 / deep.pixels_per_tick();
    for (int i = 0; i < 8; ++i) deep.zoom_at_tick(1.5, late, 1200);
    CHECK(deep.pixels_per_beat == deep.maximum);
    CHECK(std::abs((static_cast<double>(late) - deep.offset) * deep.pixels_per_tick() - 400.0) < 0.01);
    CHECK(kj::snap_to(239, 240) == 240);
    CHECK(kj::snap_to(-121, 240) == -240);
    CHECK(kj::snap_to(119, 0) == 119);
    CHECK(kj::ui::black_key(61));
    CHECK_FALSE(kj::ui::black_key(60));
}

TEST_CASE("Playback uses half-open timing and reconstructs phases after seek", "[audio]") {
    auto composition = project();
    composition.sources.front().notes.push_back({{4}, {{240}, {480}, 72, 90}});
    composition.next_id = 5;
    const auto plan = kj::prepare_playback(composition, 48000, kj::test::devices());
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
    CHECK_THROWS_AS(kj::prepare_playback(composition, 441, kj::test::devices()), kj::Error);
}
