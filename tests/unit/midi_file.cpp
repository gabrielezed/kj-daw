#include <catch2/catch_test_macros.hpp>

#include <kj/midi_file.hpp>
#include <kj/persistence.hpp>

#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

void push_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void push_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
    out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
}

void push_vlq(std::vector<std::uint8_t>& out, std::uint32_t v) {
    std::uint8_t buf[4]{};
    std::size_t n = 0;
    buf[n++] = static_cast<std::uint8_t>(v & 0x7Fu);
    v >>= 7u;
    while (v > 0) {
        buf[n++] = static_cast<std::uint8_t>((v & 0x7Fu) | 0x80u);
        v >>= 7u;
    }
    while (n-- > 0) out.push_back(buf[n]);
}

void push_chunk(std::vector<std::uint8_t>& out, const char (&tag)[5], const std::vector<std::uint8_t>& body) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<std::uint8_t>(tag[i]));
    push_u32(out, static_cast<std::uint32_t>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
}

std::vector<std::uint8_t> make_smf(std::uint16_t format, std::uint16_t division,
                                   const std::vector<std::vector<std::uint8_t>>& tracks) {
    std::vector<std::uint8_t> file;
    std::vector<std::uint8_t> header;
    push_u16(header, format);
    push_u16(header, static_cast<std::uint16_t>(tracks.size()));
    push_u16(header, division);
    push_chunk(file, "MThd", header);
    for (const auto& t : tracks) push_chunk(file, "MTrk", t);
    return file;
}

void push_eot(std::vector<std::uint8_t>& tr, std::uint32_t delta = 0) {
    push_vlq(tr, delta);
    tr.push_back(0xFFu);
    tr.push_back(0x2Fu);
    tr.push_back(0x00u);
}

void push_track_name(std::vector<std::uint8_t>& tr, const std::string& name) {
    push_vlq(tr, 0);
    tr.push_back(0xFFu);
    tr.push_back(0x03u);
    push_vlq(tr, static_cast<std::uint32_t>(name.size()));
    for (const char c : name) tr.push_back(static_cast<std::uint8_t>(c));
}

void push_tempo(std::vector<std::uint8_t>& tr, std::uint32_t delta, std::uint32_t us) {
    push_vlq(tr, delta);
    tr.push_back(0xFFu);
    tr.push_back(0x51u);
    tr.push_back(0x03u);
    tr.push_back(static_cast<std::uint8_t>((us >> 16u) & 0xFFu));
    tr.push_back(static_cast<std::uint8_t>((us >> 8u) & 0xFFu));
    tr.push_back(static_cast<std::uint8_t>(us & 0xFFu));
}

void push_meter(std::vector<std::uint8_t>& tr, std::uint32_t delta, std::uint8_t num, std::uint8_t dd) {
    push_vlq(tr, delta);
    tr.push_back(0xFFu);
    tr.push_back(0x58u);
    tr.push_back(0x04u);
    tr.push_back(num);
    tr.push_back(dd);
    tr.push_back(24u);
    tr.push_back(8u);
}

void push_note_on(std::vector<std::uint8_t>& tr, std::uint32_t delta, std::uint8_t ch, std::uint8_t pitch,
                  std::uint8_t vel) {
    push_vlq(tr, delta);
    tr.push_back(static_cast<std::uint8_t>(0x90u | (ch & 0x0Fu)));
    tr.push_back(pitch);
    tr.push_back(vel);
}

void push_note_off(std::vector<std::uint8_t>& tr, std::uint32_t delta, std::uint8_t ch, std::uint8_t pitch,
                   std::uint8_t vel = 0) {
    push_vlq(tr, delta);
    tr.push_back(static_cast<std::uint8_t>(0x80u | (ch & 0x0Fu)));
    tr.push_back(pitch);
    tr.push_back(vel);
}

template <class Fn>
kj::ErrorCode expect_error(Fn&& fn) {
    try {
        fn();
    } catch (const kj::Error& err) {
        return err.code;
    }
    FAIL("Expected kj::Error to be thrown");
    return kj::ErrorCode::invalid;
}

} // namespace

TEST_CASE("SMF export and import round-trip preserves notes, stepped tempos and meters", "[unit][contract]") {
    kj::Session src_session(kj::Project{"Round Trip", 120'000, 1, {}});

    // Add stepped tempos: 120 BPM at 0, 140 BPM at 3840, 90 BPM at 6720
    // Add meters: 4/4 at 0 (bar 3840), 3/4 at 3840 (bar 2880), 6/8 at 6720
    const std::vector<kj::Command> timing_cmds{
        kj::AddTempoPoint{kj::Tick{3840}, 140'000},
        kj::AddTempoPoint{kj::Tick{6720}, 90'000},
        kj::AddMeterPoint{kj::Tick{3840}, kj::Meter{3, 4}},
        kj::AddMeterPoint{kj::Tick{6720}, kj::Meter{6, 8}},
    };
    (void)src_session.commit(src_session.snapshot().revision, timing_cmds);

    // Track 1: two clips (at 0 and 1920), including overlapping same-pitch notes with different velocities & durations
    // and touching adjacent same-pitch notes.
    const std::vector<kj::Command> track_cmds{kj::AddTrack{"Piano"}, kj::AddTrack{"Pattern Lead"}};
    const auto track_res = src_session.commit(src_session.snapshot().revision, track_cmds);
    const kj::TrackId t1{track_res.created.at(0)};
    const kj::TrackId t2{track_res.created.at(1)};

    const std::vector<kj::Command> clip_cmds{
        kj::AddClip{t1, "Part A", kj::Tick{0}, kj::Tick{1920}},
        kj::AddClip{t1, "Part B", kj::Tick{1920}, kj::Tick{1920}},
        kj::AddPattern{"Motif", kj::Tick{960}},
    };
    const auto clip_res = src_session.commit(src_session.snapshot().revision, clip_cmds);
    const kj::SourceId s1a = clip_res.created_sources.at(0);
    const kj::SourceId s1b = clip_res.created_sources.at(1);
    const kj::PatternId pat{clip_res.created.at(2)};

    const std::vector<kj::Command> lane_cmds{
        kj::AddPatternLane{pat, t2, "Lead Lane"},
        kj::PlacePattern{pat, kj::Tick{3840}},
    };
    const auto lane_res = src_session.commit(src_session.snapshot().revision, lane_cmds);
    const kj::SourceId pat_src = lane_res.created_sources.at(0);

    const std::vector<kj::Command> note_cmds{
        kj::AddSourceNotes{s1a, {
            {kj::Tick{0}, kj::Tick{480}, 60, 100},
            {kj::Tick{0}, kj::Tick{960}, 60, 80},
            {kj::Tick{480}, kj::Tick{480}, 64, 95},
        }},
        kj::AddSourceNotes{s1b, {
            {kj::Tick{0}, kj::Tick{480}, 67, 110},
            {kj::Tick{480}, kj::Tick{480}, 67, 90},
        }},
        kj::AddSourceNotes{pat_src, {
            {kj::Tick{0}, kj::Tick{240}, 72, 120},
            {kj::Tick{480}, kj::Tick{480}, 76, 85},
        }},
    };
    (void)src_session.commit(src_session.snapshot().revision, note_cmds);

    const auto exported = kj::write_midi_file(*src_session.snapshot().project);
    REQUIRE(exported.size() > 22);

    kj::Session dst_session(kj::Project{"Imported", 100'000, 1, {}});
    const auto report = kj::import_midi_file(dst_session, exported);

    CHECK(report.format == 1);
    CHECK(report.ppq == 960);
    CHECK(report.imported_tracks == 2);
    CHECK(report.imported_notes == 7);
    CHECK(report.imported_tempos == 3);
    CHECK(report.imported_meters == 3);
    CHECK(report.zero_length_notes_clamped == 0);
    CHECK(report.unterminated_notes_closed == 0);
    CHECK(report.dropped == kj::MidiDroppedCounts{});

    const auto& dst = *dst_session.snapshot().project;
    REQUIRE(dst.tempos.size() == 3);
    CHECK(dst.tempos[0].start == kj::Tick{0});
    CHECK(dst.tempos[0].milli_bpm == 120'000);
    CHECK(dst.tempos[1].start == kj::Tick{3840});
    CHECK(dst.tempos[1].milli_bpm == 140'000);
    CHECK(dst.tempos[2].start == kj::Tick{6720});
    CHECK(dst.tempos[2].milli_bpm == 90'000);

    REQUIRE(dst.meters.size() == 3);
    CHECK(dst.meters[0].start == kj::Tick{0});
    CHECK(dst.meters[0].meter == kj::Meter{4, 4});
    CHECK(dst.meters[1].start == kj::Tick{3840});
    CHECK(dst.meters[1].meter == kj::Meter{3, 4});
    CHECK(dst.meters[2].start == kj::Tick{6720});
    CHECK(dst.meters[2].meter == kj::Meter{6, 8});

    REQUIRE(dst.tracks.size() == 2);
    CHECK(dst.tracks[0].name == "Piano");
    REQUIRE(dst.tracks[0].clips.size() == 1);
    const auto& dst_piano_notes = kj::source_of(dst, dst.tracks[0].clips[0]).notes;
    REQUIRE(dst_piano_notes.size() == 5);
    CHECK(dst_piano_notes[0].data == kj::NoteData{kj::Tick{0}, kj::Tick{480}, 60, 100});
    CHECK(dst_piano_notes[1].data == kj::NoteData{kj::Tick{0}, kj::Tick{960}, 60, 80});
    CHECK(dst_piano_notes[2].data == kj::NoteData{kj::Tick{480}, kj::Tick{480}, 64, 95});
    CHECK(dst_piano_notes[3].data == kj::NoteData{kj::Tick{1920}, kj::Tick{480}, 67, 110});
    CHECK(dst_piano_notes[4].data == kj::NoteData{kj::Tick{2400}, kj::Tick{480}, 67, 90});

    CHECK(dst.tracks[1].name == "Pattern Lead");
    REQUIRE(dst.tracks[1].clips.size() == 1);
    const auto& dst_lead_notes = kj::source_of(dst, dst.tracks[1].clips[0]).notes;
    REQUIRE(dst_lead_notes.size() == 2);
    CHECK(dst_lead_notes[0].data == kj::NoteData{kj::Tick{3840}, kj::Tick{240}, 72, 120});
    CHECK(dst_lead_notes[1].data == kj::NoteData{kj::Tick{4320}, kj::Tick{480}, 76, 85});
}

TEST_CASE("SMF format 0 splits channels into separate KJ tracks", "[unit]") {
    std::vector<std::uint8_t> tr;
    push_track_name(tr, "Combo");
    push_tempo(tr, 0, 500'000);
    push_note_on(tr, 0, 0, 60, 100);
    push_note_on(tr, 0, 2, 48, 90);
    push_note_on(tr, 0, 9, 36, 127);
    push_note_off(tr, 240, 9, 36);
    push_note_off(tr, 240, 0, 60);
    push_note_off(tr, 480, 2, 48);
    push_eot(tr);

    const auto bytes = make_smf(0, 480, {tr});
    kj::Session session(kj::Project{"F0", 120'000, 1, {}});
    const auto report = kj::import_midi_file(session, bytes);

    CHECK(report.format == 0);
    CHECK(report.ppq == 480);
    CHECK(report.imported_tracks == 3);
    CHECK(report.imported_notes == 3);

    const auto& project = *session.snapshot().project;
    REQUIRE(project.tracks.size() == 3);
    CHECK(project.tracks[0].name == "Combo Ch 1");
    CHECK(project.tracks[1].name == "Combo Ch 3");
    CHECK(project.tracks[2].name == "Combo Ch 10");

    CHECK(kj::source_of(project, project.tracks[0].clips[0]).notes.at(0).data ==
          kj::NoteData{kj::Tick{0}, kj::Tick{960}, 60, 100});
    CHECK(kj::source_of(project, project.tracks[1].clips[0]).notes.at(0).data ==
          kj::NoteData{kj::Tick{0}, kj::Tick{1920}, 48, 90});
    CHECK(kj::source_of(project, project.tracks[2].clips[0]).notes.at(0).data ==
          kj::NoteData{kj::Tick{0}, kj::Tick{480}, 36, 127});
}

TEST_CASE("SMF import exceeding 8192 notes splits cleanly across commits", "[unit]") {
    constexpr std::size_t note_count = 9000;
    std::vector<std::uint8_t> tr;
    push_track_name(tr, "Dense");
    for (std::size_t i = 0; i < note_count; ++i) {
        const auto pitch = static_cast<std::uint8_t>(36u + (i % 48u));
        push_note_on(tr, i == 0 ? 0u : 10u, 0, pitch, 100);
        push_note_off(tr, 20u, 0, pitch);
    }
    push_eot(tr);

    const auto bytes = make_smf(1, 960, {tr});
    kj::Session session(kj::Project{"Large", 120'000, 1, {}});
    const auto report = kj::import_midi_file(session, bytes);

    CHECK(report.imported_tracks == 1);
    CHECK(report.imported_notes == note_count);
    CHECK(report.commits >= 4); // tracks, clips, and >=2 note commits for 9000 > 8192
    const auto& project = *session.snapshot().project;
    REQUIRE(project.tracks.size() == 1);
    const auto& notes = kj::source_of(project, project.tracks[0].clips[0]).notes;
    REQUIRE(notes.size() == note_count);
    CHECK(notes.front().data == kj::NoteData{kj::Tick{0}, kj::Tick{20}, 36, 100});
    CHECK(notes.back().data == kj::NoteData{kj::Tick{static_cast<std::int64_t>((note_count - 1) * 30)},
                                            kj::Tick{20}, static_cast<unsigned>(36u + ((note_count - 1) % 48u)), 100});
}

TEST_CASE("SMF edge cases: running status, velocity 0, overlap, unterminated, zero-length, non-dividing PPQ and drops",
          "[unit]") {
    SECTION("Running status, velocity 0, overlap, unterminated and zero-length notes") {
        std::vector<std::uint8_t> tr;
        // Invalid UTF-8 + control chars in track name should sanitize cleanly
        push_track_name(tr, std::string("\x01\xFF\xFE\t   ", 7));
        // Running status: Note-On ch 0 pitch 60 vel 110 at tick 0
        push_note_on(tr, 0, 0, 60, 110);
        // Running status omitted status byte: overlapping pitch 60 vel 70 at tick 480
        push_vlq(tr, 480);
        tr.push_back(60u);
        tr.push_back(70u);
        // Running status Note-On vel 0 closes first pitch 60 at tick 960
        push_vlq(tr, 480);
        tr.push_back(60u);
        tr.push_back(0u);
        // Running status Note-On vel 0 closes second pitch 60 at tick 1440
        push_vlq(tr, 480);
        tr.push_back(60u);
        tr.push_back(0u);
        // Zero-length note: pitch 64 on and off at same tick 1440
        push_vlq(tr, 0);
        tr.push_back(64u);
        tr.push_back(90u);
        push_vlq(tr, 0);
        tr.push_back(64u);
        tr.push_back(0u);
        // Unterminated note: pitch 67 on at tick 1440, never turned off before EOT at tick 1920
        push_vlq(tr, 0);
        tr.push_back(67u);
        tr.push_back(85u);
        push_eot(tr, 480);

        const auto bytes = make_smf(1, 960, {tr});
        kj::Session session(kj::Project{"Edges", 120'000, 1, {}});
        const auto report = kj::import_midi_file(session, bytes);

        CHECK(report.imported_tracks == 1);
        CHECK(report.imported_notes == 4);
        CHECK(report.zero_length_notes_clamped == 1);
        CHECK(report.unterminated_notes_closed == 1);

        const auto& project = *session.snapshot().project;
        CHECK(project.tracks[0].name == "Track 1");
        const auto& notes = kj::source_of(project, project.tracks[0].clips[0]).notes;
        REQUIRE(notes.size() == 4);
        CHECK(notes[0].data == kj::NoteData{kj::Tick{0}, kj::Tick{960}, 60, 110});
        CHECK(notes[1].data == kj::NoteData{kj::Tick{480}, kj::Tick{960}, 60, 70});
        CHECK(notes[2].data == kj::NoteData{kj::Tick{1440}, kj::Tick{1}, 64, 90});
        CHECK(notes[3].data == kj::NoteData{kj::Tick{1440}, kj::Tick{480}, 67, 85});
    }

    SECTION("Meta event cancels running status") {
        std::vector<std::uint8_t> tr;
        push_note_on(tr, 0, 0, 60, 100);
        // Meta text event cancels running status
        push_vlq(tr, 10);
        tr.insert(tr.end(), {0xFFu, 0x01u, 0x01u, 'x'});
        // Bare data byte after meta must fail
        push_vlq(tr, 10);
        tr.push_back(60u);
        tr.push_back(0u);
        push_eot(tr);
        const auto bytes = make_smf(1, 960, {tr});
        CHECK(expect_error([&] { (void)kj::parse_midi_file(bytes); }) == kj::ErrorCode::format);
    }

    SECTION("Non-dividing PPQ values convert with exact rounding") {
        std::vector<std::uint8_t> tr;
        push_note_on(tr, 33, 0, 60, 100);  // 33/100 * 960 = 316.8 -> 317
        push_note_off(tr, 67, 0, 60);      // 100/100 * 960 = 960 -> duration 643
        push_eot(tr);
        const auto parsed100 = kj::parse_midi_file(make_smf(1, 100, {tr}));
        REQUIRE(parsed100.tracks.size() == 1);
        CHECK(parsed100.tracks[0].notes.at(0) == kj::NoteData{kj::Tick{317}, kj::Tick{643}, 60, 100});

        std::vector<std::uint8_t> tr384;
        push_note_on(tr384, 128, 0, 62, 90); // 128/384 * 960 = 320
        push_note_off(tr384, 256, 0, 62);    // 384/384 * 960 = 960 -> duration 640
        push_eot(tr384);
        const auto parsed384 = kj::parse_midi_file(make_smf(1, 384, {tr384}));
        REQUIRE(parsed384.tracks.size() == 1);
        CHECK(parsed384.tracks[0].notes.at(0) == kj::NoteData{kj::Tick{320}, kj::Tick{640}, 62, 90});
    }

    SECTION("Dropped events are explicitly counted by kind and serialized to report JSON") {
        std::vector<std::uint8_t> tr;
        push_note_on(tr, 0, 0, 60, 100);
        // 3 Control Changes (0xB0)
        for (int i = 0; i < 3; ++i) {
            push_vlq(tr, 0);
            tr.insert(tr.end(), {0xB0u, 0x07u, 0x64u});
        }
        // Channel mode messages (controllers 120 to 127) have no lane.
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xB0u, 0x7Bu, 0x00u});
        // 2 Pitch Bends (0xE0)
        for (int i = 0; i < 2; ++i) {
            push_vlq(tr, 0);
            tr.insert(tr.end(), {0xE0u, 0x00u, 0x40u});
        }
        // 1 Program Change (0xC0)
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xC0u, 0x05u});
        // 1 Poly Aftertouch (0xA0) + 2 Channel Pressure (0xD0) = 3 aftertouch
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xA0u, 60u, 50u});
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xD0u, 40u});
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xD0u, 45u});
        // 2 SysEx (0xF0 and 0xF7)
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xF0u, 0x02u, 0x7Eu, 0xF7u});
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xF7u, 0x01u, 0xF7u});
        // 2 other meta events (text 0x01 and key signature 0x59)
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xFFu, 0x01u, 0x02u, 'h', 'i'});
        push_vlq(tr, 0);
        tr.insert(tr.end(), {0xFFu, 0x59u, 0x02u, 0x00u, 0x00u});
        push_note_off(tr, 480, 0, 60);
        // Reset after the last note.
        push_vlq(tr, 10);
        tr.insert(tr.end(), {0xE0u, 0x00u, 0x40u});
        push_eot(tr);

        kj::Session session(kj::Project{"Drops", 120'000, 1, {}});
        const auto report = kj::import_midi_file(session, make_smf(1, 960, {tr}));
        CHECK(report.imported_controls == 7); // Every volume, bend and channel pressure under the note.
        CHECK(report.dropped.controllers == 1);
        CHECK(report.dropped.pitch_bend == 1);
        CHECK(report.dropped.program_changes == 1);
        CHECK(report.dropped.aftertouch == 1);
        CHECK(report.dropped.sysex == 2);
        CHECK(report.dropped.other_meta == 2);

        std::ostringstream json;
        kj::write_midi_import_report(json, report);
        const auto text = json.str();
        CHECK(text.find("\"controllers\":1") != std::string::npos);
        CHECK(text.find("\"pitchBend\":1") != std::string::npos);
        CHECK(text.find("\"importedControls\":7") != std::string::npos);
        CHECK(text.find("\"programChanges\":1") != std::string::npos);
        CHECK(text.find("\"aftertouch\":1") != std::string::npos);
        CHECK(text.find("\"sysex\":2") != std::string::npos);
        CHECK(text.find("\"otherMeta\":2") != std::string::npos);
    }
}

TEST_CASE("SMF keeps controllers, pitch bend and pressure in the source", "[unit][contract]") {
    const auto event = [](std::vector<std::uint8_t>& tr, std::uint32_t delta, std::initializer_list<std::uint8_t> bytes) {
        push_vlq(tr, delta);
        tr.insert(tr.end(), bytes);
    };
    std::vector<std::uint8_t> tr;
    push_note_on(tr, 0, 0, 60, 100);
    event(tr, 0, {0xB0u, 7u, 100u});
    event(tr, 480, {0xE0u, 0x00u, 0x50u}); // 2048, after a rest: a step.
    event(tr, 30, {0xE0u, 0x00u, 0x60u});  // 4096, close behind: a glide.
    event(tr, 10, {0xB0u, 64u, 127u});
    event(tr, 20, {0xB0u, 64u, 0u}); // A switch never glides.
    event(tr, 100, {0xD0u, 50u});
    push_note_off(tr, 1280, 0, 60);
    push_eot(tr);
    const auto bytes = make_smf(1, 960, {tr});
    kj::Session session(kj::Project{"Controls", 120'000, 1, {}});
    const auto report = kj::import_midi_file(session, bytes);
    CHECK(report.imported_controls == 6);
    CHECK(report.dropped == kj::MidiDroppedCounts{});
    using Points = std::vector<kj::AutomationPoint>;
    const auto project = session.snapshot().project;
    const auto& controls = project->sources.front().controls;
    REQUIRE(controls.size() == 4);
    CHECK((controls[0].control == 7 && controls[0].points == Points{{{0}, 100}}));
    CHECK((controls[1].control == 64 && controls[1].points == Points{{{0}, 0}, {{519}, 0}, {{520}, 127}, {{539}, 127}, {{540}, 0}}));
    CHECK((controls[2].control == kj::control_pitch_bend && controls[2].points == Points{{{0}, 0}, {{479}, 0}, {{480}, 2048}, {{510}, 4096}}));
    CHECK((controls[3].control == kj::control_pressure && controls[3].points == Points{{{0}, 0}, {{639}, 0}, {{640}, 50}}));

    // What KJ writes, it reads back: the same values at the same ticks, within one export step on glides.
    kj::Session copy(kj::Project{"Copy", 120'000, 1, {}});
    const auto written = kj::write_midi_file(*project);
    (void)kj::import_midi_file(copy, written);
    const auto returned = copy.snapshot().project;
    const auto& again = returned->sources.front().controls;
    REQUIRE(again.size() == 4);
    for (std::size_t i = 0; i < 4; ++i) {
        INFO(kj::control_name(controls[i].control));
        for (const std::int64_t tick : {0, 300, 479, 480, 495, 510, 520, 539, 540, 640, 1900}) {
            const auto a = kj::automation_value({{}, {}, controls[i].points}, {tick}), b = kj::automation_value({{}, {}, again[i].points}, {tick});
            CHECK(std::abs(a - b) <= (controls[i].control == kj::control_pitch_bend ? 700 : 0));
        }
    }

    // A second clip of another source starts without the bend of the first one.
    const auto parsed = kj::parse_midi_file(written);
    CHECK(parsed.dropped.pitch_bend == 1); // The return to rest after the last note.
}

TEST_CASE("SMF rejects SMPTE, format 2, out-of-range tempo/meter and continuous tempo ramps on export", "[unit]") {
    std::vector<std::uint8_t> empty_tr;
    push_eot(empty_tr);

    // SMPTE division (bit 15 set: -25 fps, 40 ticks/frame = 0xE728)
    CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 0xE728u, {empty_tr})); }) == kj::ErrorCode::format);

    // Format 2
    CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(2, 960, {empty_tr})); }) == kj::ErrorCode::format);

    // Tempo below 10 BPM (7,000,000 us ~= 8.57 BPM)
    {
        std::vector<std::uint8_t> tr;
        push_tempo(tr, 0, 7'000'000u);
        push_eot(tr);
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {tr})); }) == kj::ErrorCode::invalid);
    }

    // Tempo above 999 BPM (50,000 us = 1200 BPM)
    {
        std::vector<std::uint8_t> tr;
        push_tempo(tr, 0, 50'000u);
        push_eot(tr);
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {tr})); }) == kj::ErrorCode::invalid);
    }

    // Meter denominator 64 (dd = 6 > 5)
    {
        std::vector<std::uint8_t> tr;
        push_meter(tr, 0, 4, 6);
        push_eot(tr);
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {tr})); }) == kj::ErrorCode::invalid);
    }

    // Meter numerator 0 and 33
    {
        std::vector<std::uint8_t> tr0;
        push_meter(tr0, 0, 0, 2);
        push_eot(tr0);
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {tr0})); }) == kj::ErrorCode::invalid);

        std::vector<std::uint8_t> tr33;
        push_meter(tr33, 0, 33, 2);
        push_eot(tr33);
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {tr33})); }) == kj::ErrorCode::invalid);
    }

    // Meter off bar boundary (4/4 at 0, 3/4 at 1920 = half bar)
    {
        std::vector<std::uint8_t> tr;
        push_meter(tr, 0, 4, 2);
        push_meter(tr, 1920, 3, 2);
        push_eot(tr);
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {tr})); }) == kj::ErrorCode::invalid);
    }

    // Export refuses continuous tempo ramp
    {
        kj::Session ramp_session(kj::Project{"Ramp", 120'000, 1, {}});
        const std::vector<kj::Command> cmds{
            kj::AddTempoPoint{kj::Tick{3840}, 150'000},
            kj::SetTempoRamp{kj::TempoPointId{1}, true},
        };
        (void)ramp_session.commit(ramp_session.snapshot().revision, cmds);
        CHECK(expect_error([&] { (void)kj::write_midi_file(*ramp_session.snapshot().project); }) ==
              kj::ErrorCode::invalid);
    }

    // Export at 999 BPM boundary re-imports cleanly
    {
        kj::Session max_tempo_session(kj::Project{"Fast", 999'000, 1, {}});
        const auto bytes = kj::write_midi_file(*max_tempo_session.snapshot().project);
        const auto parsed = kj::parse_midi_file(bytes);
        REQUIRE(parsed.tempos.size() == 1);
        CHECK(parsed.tempos[0].milli_bpm <= kj::max_tempo);
        CHECK(parsed.tempos[0].milli_bpm >= kj::max_tempo - 50u);
    }
}

TEST_CASE("SMF parser safely rejects truncated and randomly mutated inputs", "[unit]") {
    std::vector<std::uint8_t> tr;
    push_track_name(tr, "FuzzSeed");
    push_tempo(tr, 0, 500'000);
    push_meter(tr, 0, 4, 2);
    push_note_on(tr, 0, 0, 60, 100);
    push_vlq(tr, 120);
    tr.insert(tr.end(), {0xB0u, 0x01u, 0x40u});
    push_note_off(tr, 360, 0, 60);
    push_eot(tr);

    const auto valid_f1 = make_smf(1, 480, {tr});
    const auto valid_f0 = make_smf(0, 480, {tr});

    // Every single prefix truncation must throw kj::Error cleanly.
    for (const auto& seed : {valid_f0, valid_f1}) {
        for (std::size_t len = 0; len < seed.size(); ++len) {
            CHECK_THROWS_AS(kj::parse_midi_file(std::span<const std::uint8_t>(seed.data(), len)), kj::Error);
        }
    }

    // 5-byte VLQ overflow must be rejected cleanly.
    {
        std::vector<std::uint8_t> bad_vlq = {0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x7Fu, 0xFFu, 0x2Fu, 0x00u};
        CHECK(expect_error([&] { (void)kj::parse_midi_file(make_smf(1, 960, {bad_vlq})); }) == kj::ErrorCode::format);
    }

    // Deterministic random byte mutations and random buffers must never crash or trigger UB.
    std::mt19937 rng(0xC0FFEE42u);
    std::size_t errors = 0;
    for (int iter = 0; iter < 500; ++iter) {
        std::vector<std::uint8_t> buf = (iter % 3 == 0) ? valid_f0 : valid_f1;
        if (iter % 5 == 0) {
            // Pure random garbage buffer
            buf.resize(static_cast<std::size_t>(rng() % 128u));
            for (auto& b : buf) b = static_cast<std::uint8_t>(rng() & 0xFFu);
        } else {
            const std::size_t flips = 1u + static_cast<std::size_t>(rng() % 6u);
            for (std::size_t f = 0; f < flips && !buf.empty(); ++f) {
                const auto idx = static_cast<std::size_t>(rng() % buf.size());
                buf[idx] = static_cast<std::uint8_t>(rng() & 0xFFu);
            }
            if ((rng() % 4u) == 0u && buf.size() > 1u) {
                buf.resize(static_cast<std::size_t>(rng() % buf.size()));
            }
        }
        try {
            (void)kj::parse_midi_file(buf);
        } catch (const kj::Error&) {
            ++errors;
        }
    }
    CHECK(errors > 400);
}
