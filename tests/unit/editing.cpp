#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

// Mono PCM16 at 8 kHz whose sample n is n * step, so offsets are visible in the mix.
std::shared_ptr<const AudioAssetContent> ramp(std::uint32_t frames, std::int16_t step = 1) {
    const auto path = fs::current_path() / ("editing-ramp-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(n * static_cast<std::uint32_t>(step))));
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

std::vector<TrackId> order(const Project& project) {
    std::vector<TrackId> ids;
    for (const auto& track : project.tracks) ids.push_back(track.id);
    return ids;
}

TEST_CASE("Track moves reorder whole subtrees among siblings and reject cycles", "[contract]") {
    Session session(Project{"Order", 120'000, 1, {}});
    const Command setup[]{AddTrack{"A"}, AddTrack{"B"}, AddTrack{"C"}};
    session.commit(0, setup);
    const Command child[]{AddChildTrack{{2}, "B1"}, AddChildTrack{{2}, "B2"}};
    session.commit(1, child);
    // A B B2 B1 C: AddChildTrack inserts directly below the parent.
    REQUIRE(order(*session.snapshot().project) == std::vector<TrackId>{{1}, {2}, {5}, {4}, {3}});

    const Command first[]{MoveTrack{{3}, {}, 0}};
    auto state = session.commit(2, first).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{3}, {1}, {2}, {5}, {4}});

    const Command folder_last[]{MoveTrack{{2}, {}, 2}};
    state = session.commit(state.revision, folder_last).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{3}, {1}, {2}, {5}, {4}});

    const Command folder_first[]{MoveTrack{{2}, {}, 0}};
    state = session.commit(state.revision, folder_first).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{2}, {5}, {4}, {3}, {1}});

    const Command into[]{MoveTrack{{1}, {2}, 1}};
    state = session.commit(state.revision, into).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{2}, {5}, {1}, {4}, {3}});
    CHECK(state.project->tracks[2].parent == TrackId{2});

    const Command cycle[]{MoveTrack{{2}, {1}, 0}};
    CHECK_THROWS_AS(session.commit(state.revision, cycle), Error);
    const Command range[]{MoveTrack{{3}, {}, 3}};
    CHECK_THROWS_AS(session.commit(state.revision, range), Error);
    CHECK(session.snapshot().revision == state.revision);

    std::istringstream batch("KJ-EDIT 1\ntracks.move 4 0 0\n");
    state = session.commit(state.revision, read_batch(batch)).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{4}, {2}, {5}, {1}, {3}});
    CHECK(state.project->tracks.front().parent.value == 0);
}

TEST_CASE("Splitting a clip keeps material and detaches linked sources", "[contract]") {
    Session session(Project{"Split", 120'000, 1, {}});
    const Command setup[]{AddTrack{"Keys"}, AddClip{{1}, "Riff", {960}, {3840}}};
    const auto created = session.commit(0, setup);
    const ClipId clip{created.created.at(1)};
    const Command notes[]{AddNote{clip, {{0}, {480}, 60, 100}}, AddNote{clip, {{1440}, {960}, 62, 90}},
                          AddNote{clip, {{2400}, {480}, 64, 80}}, DuplicateLinked{clip, {1}, {7680}}};
    auto state = session.commit(1, notes).state;
    const auto shared = state.project->tracks[0].clips[0].source;

    const Command bad[]{SplitClip{clip, {960}}};
    CHECK_THROWS_AS(session.commit(state.revision, bad), Error);
    std::istringstream batch("KJ-EDIT 1\nclips.split " + std::to_string(clip.value) + " 2880\n");
    const auto result = session.commit(state.revision, read_batch(batch));
    const auto& project = *result.state.project;
    const auto& clips = project.tracks[0].clips;
    REQUIRE(clips.size() == 3);
    const auto& left = clips[0];
    const auto& right = clips[2];
    CHECK(left.id == clip);
    CHECK(left.start.value == 960);
    CHECK(left.length.value == 1920);
    CHECK(right.start.value == 2880);
    CHECK(right.length.value == 1920);
    CHECK(left.source != shared);
    CHECK(clips[1].source == shared);
    const auto& head = source_of(project, left).notes;
    const auto& tail = source_of(project, right).notes;
    REQUIRE(head.size() == 2);
    CHECK(head[1].data.duration.value == 480);
    REQUIRE(tail.size() == 1);
    CHECK(tail[0].data.start.value == 480);
    CHECK(tail[0].data.pitch == 64);
    CHECK(source_of(project, clips[1]).notes.size() == 3);
}

TEST_CASE("Audio regions split, trim, move and play the selected asset frames", "[contract][audio][persistence]") {
    const auto content = ramp(8000, 3);
    Session session(Project{"Regions", 120'000, 1, {}});
    const Command setup[]{AdmitAudioAsset{"Ramp", content}, AddTrack{"Audio"}, AddTrack{"Other"}};
    session.commit(0, setup);
    const Command place[]{SetTrackAudio{{1}, {1}, {0}}};
    auto state = session.commit(1, place).state;
    REQUIRE(state.project->tracks[0].regions.size() == 1);
    const auto region = state.project->tracks[0].regions[0].id;
    CHECK(state.project->tracks[0].regions[0].frames == 8000);
    // 120 BPM: one quarter is 0.5 s, so tick 960 is frame 4000 at 8 kHz.
    std::istringstream split("KJ-EDIT 1\naudio-regions.split " + std::to_string(region.value) + " 960\n");
    state = session.commit(state.revision, read_batch(split)).state;
    const auto& halves = state.project->tracks[0].regions;
    REQUIRE(halves.size() == 2);
    CHECK(halves[0].frames == 4000);
    CHECK(halves[1].offset == 4000);
    CHECK(halves[1].frames == 4000);
    CHECK(halves[1].start.value == 960);
    CHECK(region_end(*state.project, halves[0]).value == 960);
    const auto tail = halves[1].id;

    const Command beyond[]{TrimAudioRegion{tail, {960}, 4000, 4001}};
    CHECK_THROWS_AS(session.commit(state.revision, beyond), Error);
    const Command trim[]{TrimAudioRegion{tail, {1440}, 6000, 1000}, MoveAudioRegion{region, {2}, {1920}}};
    state = session.commit(state.revision, trim).state;
    CHECK(state.project->tracks[0].regions.size() == 1);
    CHECK(state.project->tracks[1].regions.size() == 1);

    auto plan = prepare_playback(*state.project, 8000, empty_device_catalog);
    REQUIRE(plan.regions.size() == 2);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 4> left{}, right{};
    // Tick 1440 is frame 6000. The trimmed region starts at asset frame 6000 and lasts 1000 frames.
    mix_stereo(plan, prepare_mix(*state.project, plan, true), 6000, left, right, *scratch);
    CHECK(std::abs(left[0] - 6000.0f * 3 / 32768) < 1e-4f);
    CHECK(std::abs(left[1] - 6001.0f * 3 / 32768) < 1e-4f);
    mix_stereo(plan, prepare_mix(*state.project, plan, true), 7000, left, right, *scratch);
    CHECK(left[0] == 0.0f);

    std::stringstream wire;
    write_project(wire, *state.project);
    unsigned format{};
    CHECK(read_project(wire, &format) == *state.project);
    CHECK(format == project_format_version);

    const Command remove[]{RemoveAudioRegion{tail}};
    state = session.commit(state.revision, remove).state;
    CHECK(state.project->tracks[0].regions.empty());
    const Command missing[]{RemoveAudioRegion{tail}};
    CHECK_THROWS_AS(session.commit(state.revision, missing), Error);
}

TEST_CASE("Format nine whole-file audio migrates to one full region", "[persistence]") {
    const auto content = ramp(100);
    const auto& media = content->metadata();
    std::ostringstream text;
    text << "KJ-PROJECT 9\nproject \"Old\" 2 1 3 0\nassets 1 2 1\naudio-asset 1 \"Ramp\" " << media.digest << ' '
         << media.media_type << ' ' << media.bytes << ' ' << media.rate << ' ' << media.channels << ' ' << media.frames
         << "\ntempo 1 0 120000\nmeter 2 0 4 4\ntrack 1 \"Old\" 0 0 0 0 \"kj.reference-sine\" 1 0 0\nlane 0 1 480\nend\n";
    std::istringstream input(text.str());
    unsigned version{};
    const auto old = read_project(input, &version);
    REQUIRE(version == 9);
    REQUIRE(old.tracks.front().regions.size() == 1);
    const auto& region = old.tracks.front().regions.front();
    CHECK(region.id.value == 2);
    CHECK(old.next_id == 3);
    CHECK(region.start.value == 480);
    CHECK(region.offset == 0);
    CHECK(region.frames == 100);
}

TEST_CASE("Peak summaries match a direct scan at every resolution", "[unit]") {
    const auto content = ramp(70'000, 1);
    const auto samples = content->samples();
    for (const auto& [first, last] : {std::pair<std::uint64_t, std::uint64_t>{0, 1}, {5, 70}, {63, 65}, {100, 9000},
                                     {1, 69'999}, {4096, 20'480}, {33'333, 66'666}}) {
        float low = 1, high = -1;
        double energy = 0;
        for (auto frame = first; frame < last; ++frame) {
            low = std::min(low, samples[frame]);
            high = std::max(high, samples[frame]);
            energy += static_cast<double>(samples[frame]) * samples[frame];
        }
        const auto summary = content->summarize(0, first, last);
        CHECK(summary.low == low);
        CHECK(summary.high == high);
        CHECK(std::abs(summary.rms - std::sqrt(energy / static_cast<double>(last - first))) < 1e-3);
    }
    CHECK(content->summarize(1, 0, 10) == WaveformSummary{});
    CHECK(content->peak_bytes() < samples.size_bytes() / 8);
}

TEST_CASE("Bulk MIDI note operations validate atomically, preserve order and match single-note semantics",
          "[unit][contract][persistence]") {
    Session session(Project{"Bulk", 120'000, 1, {}});
    const Command setup[]{AddTrack{"Piano"}, AddClip{{1}, "Phrase", {0}, {3840}}};
    const auto init = session.commit(0, setup);
    const ClipId clip{init.created.at(1)};
    const SourceId source = init.state.project->tracks[0].clips[0].source;
    const auto notes_of = [&](const Project& project) -> const std::vector<Note>& {
        const auto* found = find_source(project, source);
        REQUIRE(found != nullptr);
        return found->notes;
    };

    // Discovery publishes the 4 operations with noteList bounds and example in the routing profile only.
    {
        std::ostringstream routing, legacy, devices;
        write_discovery(routing, empty_device_catalog, Discovery::routing);
        write_discovery(legacy, empty_device_catalog, Discovery::legacy);
        write_discovery(devices, empty_device_catalog, Discovery::devices);
        const auto pub = routing.str();
        for (const char* name : {"midi.add-notes", "midi.replace-notes", "sources.add-notes", "sources.replace-notes"}) {
            CHECK(pub.find(std::string("\"name\":\"") + name + "\"") != std::string::npos);
            CHECK(legacy.str().find(name) == std::string::npos);
            CHECK(devices.str().find(name) == std::string::npos);
        }
        CHECK(pub.find("\"type\":\"noteList\"") != std::string::npos);
        CHECK(pub.find("\"maxTransactionNotes\":8192") != std::string::npos);
        CHECK(pub.find("\"example\":\"0,480,60,100;480,480,64,90\"") != std::string::npos);
    }

    // Add notes (including duplicates and non-monotonic starts) via sources.add-notes and midi.add-notes; IDs follow input order.
    std::istringstream add_batch(
        "KJ-EDIT 1\n"
        "sources.add-notes " + std::to_string(source.value) + " 960,240,64,90;0,480,60,100;0,480,60,100\n"
        "midi.add-notes " + std::to_string(clip.value) + " 1440,480,67,85;1920,240,72,110\n");
    const auto add_cmds = read_batch(add_batch);
    const auto preview = session.preview(init.state.revision, add_cmds);
    const auto added = session.commit(init.state.revision, add_cmds);
    CHECK(preview.created == added.created);
    CHECK(preview.state.project->sources == added.state.project->sources);
    REQUIRE(added.created.size() == 5);
    const auto& added_notes = notes_of(*added.state.project);
    REQUIRE(added_notes.size() == 5);
    CHECK(added_notes[0].id.value == added.created[0]);
    CHECK(added_notes[0].data == NoteData{{960}, {240}, 64, 90});
    CHECK(added_notes[1].id.value == added.created[1]);
    CHECK(added_notes[1].data == NoteData{{0}, {480}, 60, 100});
    CHECK(added_notes[2].id.value == added.created[2]);
    CHECK(added_notes[2].data == NoteData{{0}, {480}, 60, 100});
    CHECK(added_notes[3].id.value == added.created[3]);
    CHECK(added_notes[3].data == NoteData{{1440}, {480}, 67, 85});
    CHECK(added_notes[4].id.value == added.created[4]);
    CHECK(added_notes[4].data == NoteData{{1920}, {240}, 72, 110});

    // Persistence round-trip preserves exact state.
    {
        std::stringstream wire;
        write_project(wire, *added.state.project);
        CHECK(read_project(wire) == *added.state.project);
    }

    // Undo/redo restores prior state in one step.
    const auto undone_add = session.undo(added.state.revision);
    CHECK(notes_of(*undone_add.project).empty());
    const auto redone_add = session.redo(undone_add.revision);
    CHECK(notes_of(*redone_add.project) == added_notes);

    // Replace notes via midi.replace-notes and clear via sources.replace-notes ... none.
    std::istringstream replace_batch(
        "KJ-EDIT 1\n"
        "midi.replace-notes " + std::to_string(clip.value) + " 0,960,55,70;960,960,62,80\n");
    const auto replaced = session.commit(redone_add.revision, read_batch(replace_batch));
    REQUIRE(replaced.created.size() == 2);
    const auto& rep_notes = notes_of(*replaced.state.project);
    REQUIRE(rep_notes.size() == 2);
    CHECK(rep_notes[0].id.value == replaced.created[0]);
    CHECK(rep_notes[0].data == NoteData{{0}, {960}, 55, 70});
    CHECK(rep_notes[1].id.value == replaced.created[1]);
    CHECK(rep_notes[1].data == NoteData{{960}, {960}, 62, 80});

    std::istringstream clear_batch("KJ-EDIT 1\nsources.replace-notes " + std::to_string(source.value) + " none\n");
    const auto cleared = session.commit(replaced.state.revision, read_batch(clear_batch));
    CHECK(cleared.state.revision == replaced.state.revision + 1);
    CHECK(cleared.created.empty());
    CHECK(notes_of(*cleared.state.project).empty());
    // Clearing an already-empty source is a no-op.
    std::istringstream clear_again("KJ-EDIT 1\nsources.replace-notes " + std::to_string(source.value) + " none\n");
    const auto noop = session.commit(cleared.state.revision, read_batch(clear_again));
    CHECK(noop.state.revision == cleared.state.revision);

    // Undo clear -> replaced notes -> undo replace -> original 5 notes.
    const auto undo_clear = session.undo(cleared.state.revision);
    CHECK(notes_of(*undo_clear.project) == rep_notes);
    const auto undo_rep = session.undo(undo_clear.revision);
    CHECK(notes_of(*undo_rep.project) == added_notes);
    const auto rev = undo_rep.revision;

    // Malformed text lists fail with ErrorCode::format and name the bad 0-based index.
    const std::pair<std::string, std::string> malformed[]{
        {"0,480,60", "index 0"},
        {"0,480,60,100;480,480,64", "index 1"},
        {"0,480,60,100;480,480,64,90,1", "index 1"},
        {"0,480,60,100;480,abc,64,90", "index 1"},
        {"0,480,60,100;", "index 1"},
        {"0,480,60,100;;480,480,64,90", "index 1"},
        {"0,480,60,100;480,480,-1,90", "index 1"},
    };
    for (const auto& [payload, expected_index] : malformed) {
        CAPTURE(payload);
        std::istringstream bad("KJ-EDIT 1\nsources.add-notes " + std::to_string(source.value) + " " + payload + "\n");
        try {
            (void)read_batch(bad);
            FAIL("Expected format error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::format);
            CHECK(std::string(err.what()).find(expected_index) != std::string::npos);
        }
    }

    // Empty add-notes rejected in both text ("none") and C++.
    {
        std::istringstream empty_text("KJ-EDIT 1\nsources.add-notes " + std::to_string(source.value) + " none\n");
        try {
            (void)read_batch(empty_text);
            FAIL("Expected invalid error for none in add-notes");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::invalid);
        }
        const Command empty_cpp[]{AddSourceNotes{source, {}}};
        CHECK_THROWS_AS(session.commit(rev, empty_cpp), Error);
    }

    // Out-of-range notes reject atomically, name the bad 0-based index, and preserve project state.
    const std::pair<NoteData, const char*> bad_notes[]{
        {NoteData{{0}, {480}, 128, 100}, "pitch > 127"},
        {NoteData{{0}, {480}, 60, 0}, "velocity 0"},
        {NoteData{{0}, {480}, 60, 128}, "velocity > 127"},
        {NoteData{{-1}, {480}, 60, 100}, "negative start"},
        {NoteData{{0}, {0}, 60, 100}, "zero duration"},
        {NoteData{{3600}, {480}, 60, 100}, "past source length"},
    };
    for (const auto& [bad_note, label] : bad_notes) {
        CAPTURE(std::string(label));
        const Command cmds[]{AddSourceNotes{source, {NoteData{{0}, {240}, 60, 100}, NoteData{{240}, {240}, 62, 90}, bad_note}}};
        try {
            (void)session.commit(rev, cmds);
            FAIL("Expected invalid error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::invalid);
            CHECK(std::string(err.what()).find("index 2") != std::string::npos);
        }
        CHECK(session.snapshot().revision == rev);
        CHECK(notes_of(*session.snapshot().project) == added_notes);
    }

    // Oversized lists fail with ErrorCode::limit: >128 in one text record, >1024-byte record, and >8192 in C++.
    {
        std::string too_many;
        for (int i = 0; i < 129; ++i) {
            if (i > 0) too_many += ';';
            too_many += "0,1,60,90";
        }
        std::istringstream over_record("KJ-EDIT 1\nsources.add-notes " + std::to_string(source.value) + " " + too_many + "\n");
        try {
            (void)read_batch(over_record);
            FAIL("Expected limit error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::limit);
        }

        std::vector<NoteData> over_tx(max_bulk_notes + 1, NoteData{{0}, {60}, 60, 90});
        const Command huge[]{AddSourceNotes{source, std::move(over_tx)}};
        try {
            (void)session.commit(rev, huge);
            FAIL("Expected limit error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::limit);
        }
        CHECK(session.snapshot().revision == rev);
    }

    // A 4,000-note phrase writes in 2 live-sized (<=64 command) transactions with one undo step each.
    const auto resized = session.commit(rev, std::array<Command, 1>{ResizeSource{source, {480'000}}});
    auto cur_rev = resized.state.revision;
    std::vector<std::uint64_t> all_ids;
    for (int tx = 0; tx < 2; ++tx) {
        std::ostringstream batch_text;
        batch_text << "KJ-EDIT 1\n";
        std::string line;
        int cmds_in_tx = 0;
        const int base_idx = tx * 2000;
        for (int i = 0; i < 2000; ++i) {
            const auto item = std::to_string((base_idx + i) * 60) + ",45," + std::to_string(36 + ((base_idx + i) % 48)) + ",96";
            if (line.empty()) {
                line = "sources.add-notes " + std::to_string(source.value) + " " + item;
            } else if (line.size() + 1 + item.size() > 960) {
                batch_text << line << '\n';
                ++cmds_in_tx;
                line = "sources.add-notes " + std::to_string(source.value) + " " + item;
            } else {
                line += ';';
                line += item;
            }
        }
        if (!line.empty()) {
            batch_text << line << '\n';
            ++cmds_in_tx;
        }
        REQUIRE(cmds_in_tx <= 64);
        std::istringstream in(batch_text.str());
        const auto committed = session.commit(cur_rev, read_batch(in));
        REQUIRE(committed.created.size() == 2000);
        all_ids.insert(all_ids.end(), committed.created.begin(), committed.created.end());
        cur_rev = committed.state.revision;
    }
    CHECK(all_ids.size() == 4000);
    CHECK(notes_of(*session.snapshot().project).size() == 4005);
    const auto back1 = session.undo(cur_rev);
    CHECK(notes_of(*back1.project).size() == 2005);
    const auto back2 = session.undo(back1.revision);
    CHECK(notes_of(*back2.project).size() == 5);
}

} // namespace
