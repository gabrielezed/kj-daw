// VARIANT-001 (ADR-118): variants of a track or of a range of a track.
#include "variant_song.hpp"
#include <kj/part_contents.hpp>

#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

using namespace kj;
using namespace kj::test;

namespace {

// The audible project without the versions that wait.
std::size_t audible_notes(const Project& project) {
    std::size_t notes = 0;
    for (const auto& track : project.tracks)
        for (const auto& clip : track.clips) notes += find_source(project, clip.source)->notes.size();
    return notes;
}

} // namespace

TEST_CASE("Trying a variant of a range changes no sample and undo is exact", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Bass\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 7680");
    // The second note crosses the edge at 1920 and the last one starts exactly on the edge at 3840.
    song.run("midi.add-notes " + clip + " 0,480,40,100;1500,900,47,90;2400,480,43,100;3840,1200,40,100;6000,480,45,80");
    song.run("automation.set " + track + " 0 \"gain\" 0:0,7000:-900");
    const auto before = song.session.snapshot();
    const auto sound = song.render();

    const auto tried = song.run("variants.try " + track + " 1920 1920 \"\"");
    const auto& project = song.project();
    REQUIRE(project.part_variants.size() == 1);
    CHECK(project.part_variants.front().id.value == tried.created.front());
    CHECK(project.part_variants.front().name == "Variant 2");
    REQUIRE(project.parts.size() == 1);
    CHECK(project.parts.front().start == Tick{1920});
    CHECK(project.parts.front().length == Tick{1920});
    CHECK(project.tracks.front().clips.size() == 3);
    CHECK(audible_notes(project) == 5);
    CHECK(song.render() == sound);

    const auto variant = std::to_string(tried.created.front());
    song.run("variants.select " + track + " 1920 1920 0");
    CHECK(song.render() == sound);
    song.run("variants.select " + track + " 1920 1920 " + variant);
    CHECK(song.render() == sound);

    for (int i = 0; i < 3; ++i) song.session.undo(song.session.snapshot().revision);
    auto undone = song.project(); // Undo keeps the ID watermarks.
    undone.next_id = before.project->next_id;
    undone.next_source_id = before.project->next_source_id;
    CHECK(undone == *before.project);
    song.session.redo(song.session.snapshot().revision);
    CHECK(song.project().parts.size() == 1);
}

TEST_CASE("A version that wakes stays apart from what another version placed elsewhere", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Lead\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 1920");
    song.run("midi.add-notes " + clip + " 0,480,60,100");
    const auto variant = song.add("variants.try " + track + " 0 1920 \"Heavy\"");
    // The new version plays the same notes still, and places them once more after the part.
    song.run("clips.place-source " + std::to_string(song.project().tracks.front().clips.front().source.value) + " " + track + " \"Again\" 3840");
    song.run("variants.select " + track + " 0 1920 0");
    const auto source_at = [&](std::int64_t start) {
        const auto& clips = song.project().tracks.front().clips;
        return *find_source(song.project(), std::ranges::find_if(clips, [&](const MidiClip& item) { return item.start.value == start; })->source);
    };
    song.run("midi.edit-note " + std::to_string(source_at(0).notes.front().id.value) + " 0 480 72 100");
    CHECK(source_at(0).notes.front().data.pitch == 72);
    CHECK(source_at(3840).notes.front().data.pitch == 60);
    song.run("variants.select " + track + " 0 1920 " + variant);
    CHECK(source_at(0).notes.front().data.pitch == 60);
    CHECK(source_at(0).id == source_at(3840).id);
}

TEST_CASE("Each version keeps its own notes, items and instrument automation", "[unit][variants]") {
    Song song;
    const std::array<Command, 1> admit{AdmitAudioAsset{"Take", sweep(48'000, 96'000)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    const auto track = song.add("tracks.add \"Lead\"");
    song.run("devices.assign-instrument " + track + " \"kj.poly-synth\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 1920");
    song.run("midi.add-notes " + clip + " 0,480,60,100;960,480,64,100");
    const auto item = song.add("audio-regions.add " + track + " " + asset + " 0 0 48000");
    song.run("automation.set " + track + " 0 \"instrument:attack\" 0:5ms,960:60ms,3840:20ms");
    const auto original = song.render();

    const auto variant = song.add("variants.try " + track + " 0 1920 \"Heavy\"");
    const auto notes = song.project().tracks.front().clips.front().source;
    song.run("clips.remove " + clip + "\naudio-regions.set-properties " + item + " -600 0 0 0\n"
             "automation.remove-range " + track + " 0 \"instrument:attack\" 0 1920");
    const auto& project = song.project();
    CHECK(project.tracks.front().clips.empty());
    CHECK(project.tracks.front().automation.front().points.size() == 1); // The point after the part is of the song.
    REQUIRE(project.parts.front().versions.size() == 1);
    CHECK(project.parts.front().versions.front().content.automation.front().points.size() == 2);
    const auto heavy = song.render();
    CHECK(heavy != original);

    song.run("variants.select " + track + " 0 1920 0");
    CHECK(song.render() == original);
    CHECK(song.project().tracks.front().clips.front().id.value == std::stoull(clip)); // IDs are the same in every version.
    CHECK(song.project().tracks.front().clips.front().source == notes);
    song.run("variants.select " + track + " 0 1920 " + variant);
    CHECK(song.render() == heavy);

    // An object that waits is refused by the name of its variant.
    song.run("variants.select " + track + " 0 1920 0");
    song.run("variants.select " + track + " 0 1920 " + variant);
    try {
        song.run("clips.rename " + clip + " \"New\"");
        FAIL("A clip of a version that waits was renamed");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::missing);
        CHECK(std::string(error.what()).find("Original") != std::string::npos);
    }
}

TEST_CASE("A variant cuts audio items without a sound", "[unit][variants]") {
    const auto rate = GENERATE(48'000u, 44'100u);
    CAPTURE(rate);
    Song song;
    const std::array<Command, 1> admit{AdmitAudioAsset{"Take", sweep(rate, rate * 4)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    const auto track = song.add("tracks.add \"Guitar\"");
    const auto item = song.add("audio-regions.add " + track + " " + asset + " 100 500 " + std::to_string(rate * 3));
    song.run("audio-regions.set-fades " + item + " 2000 3000");
    SECTION("forward") {}
    SECTION("reversed") { song.run("audio-regions.set-properties " + item + " 0 0 1 0"); }
    const auto before = song.render();
    song.run("variants.try " + track + " 1921 1000 \"\"");
    CHECK(song.project().tracks.front().regions.size() == 3);
    const auto after = song.render();
    REQUIRE(after.size() == before.size());
    float difference = 0;
    for (std::size_t i = 0; i < after.size(); ++i) difference = std::max(difference, std::abs(after[i] - before[i]));
    CHECK(difference == 0.0f);
}

TEST_CASE("Audio that cannot be cut without a sound stays whole where it starts", "[unit][variants]") {
    Song song;
    const std::array<Command, 1> admit{AdmitAudioAsset{"Take", sweep(48'000, 192'000)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    const auto track = song.add("tracks.add \"Guitar\"");
    const auto item = song.add("audio-regions.add " + track + " " + asset + " 0 0 144000");
    SECTION("stretched") { song.run("audio-regions.set-time-pitch " + item + " 1100000 0"); }
    SECTION("fading") { song.run("audio-regions.set-fades " + item + " 72000 0"); }
    song.run("variants.try " + track + " 0 1920 \"\"");
    CHECK(song.project().tracks.front().regions.size() == 1);
}

TEST_CASE("Moving controls and a held pedal sound the same after a try", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Keys\"");
    song.run("devices.assign-instrument " + track + " \"kj.wave-synth\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 7680");
    song.run("midi.add-notes " + clip + " 0,960,60,100;1200,1500,64,90;2400,960,67,100");
    const auto source = std::to_string(song.project().sources.front().id.value);
    // A pedal as a recording writes it, held across the edge.
    song.run("sources.set-control " + source + " \"cc64\" 0:0,999:0,1000:127,2999:127,3000:0");
    auto exact = true;
    SECTION("resting") { song.run("sources.set-control " + source + " \"pitch-bend\" 0:0,1500:2000,1920:2000,3000:0"); }
    SECTION("moving") {
        // The edge falls between two MIDI values, so the later half starts from the nearest one: a pitch
        // that differs by less than a thousandth of a cent, which moves the phase of the waves.
        song.run("sources.set-control " + source + " \"pitch-bend\" 0:0,1500:2000,3001:0");
        exact = false;
    }
    const auto before = song.render();
    song.run("variants.try " + track + " 1920 0 \"\"");
    const auto after = song.render();
    REQUIRE(after.size() == before.size());
    float difference = 0;
    for (std::size_t i = 0; i < after.size(); ++i) difference = std::max(difference, std::abs(after[i] - before[i]));
    CHECK(difference <= (exact ? 0.0f : 2e-2f));
    CHECK(song.project().parts.front().end().value == max_tick);
    // The first half still rings into the part. Trying again divides nothing more.
    const auto clips = song.project().tracks.front().clips.size();
    song.run("variants.try " + track + " 1920 0 \"\"");
    CHECK(song.project().tracks.front().clips.size() == clips);
    CHECK(song.project().part_variants.back().name == "Variant 3");
    CHECK(song.project().parts.front().versions.size() == 2);
}

TEST_CASE("A range that crosses parts divides them in every version", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Bass\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 7680");
    song.run("midi.add-notes " + clip + " 0,480,40,100;1920,480,41,100;3840,480,42,100;5760,480,43,100");
    const auto whole = song.add("variants.try " + track + " 0 0 \"Whole\"");
    song.run("midi.replace-notes " + clip + " 0,480,60,100;1920,480,61,100;3840,480,62,100;5760,480,63,100");
    const auto sound = song.render();
    const auto middle = song.add("variants.try " + track + " 1920 1920 \"Middle\"");
    CHECK(song.render() == sound);
    const auto& parts = song.project().parts;
    REQUIRE(parts.size() == 3);
    CHECK(parts[0].versions.size() == 1);
    CHECK(parts[1].versions.size() == 2);
    CHECK(parts[2].versions.size() == 1);
    CHECK(parts[2].end().value == max_tick);
    for (const auto& part : parts) CHECK(part.versions.front().variant.value == 0);
    CHECK(parts[1].versions.front().content.sources.front().notes.size() == 1);

    // Original on the whole track, from every part.
    song.run("variants.select " + track + " 0 0 0");
    std::vector<unsigned> pitches;
    for (const auto& placed : song.project().tracks.front().clips)
        for (const auto& note : find_source(song.project(), placed.source)->notes) pitches.push_back(note.data.pitch);
    std::ranges::sort(pitches);
    CHECK(pitches == std::vector<unsigned>{40, 41, 42, 43});
    // The variant of the whole track reaches the three parts, the other one only its own.
    song.run("variants.select " + track + " 0 0 " + whole);
    CHECK(song.render() == sound);
    song.run("variants.select " + track + " 0 0 " + middle);
    CHECK(song.project().parts[0].active.value == std::stoull(whole));
    CHECK(song.project().parts[1].active.value == std::stoull(middle));
    CHECK_THROWS_AS(song.run("variants.select " + track + " 0 1920 " + middle), Error);
    // A smaller scope divides the part.
    song.run("variants.select " + track + " 0 960 0");
    CHECK(song.project().parts.size() == 4);
    CHECK(song.project().parts[0].active.value == 0);
    CHECK(song.project().parts[1].active.value == std::stoull(whole));
}

TEST_CASE("Linked clips stay linked to Original and the variant gets its own notes", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Bass\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 1920");
    song.run("midi.add-note " + clip + " 0 480 40 100");
    const auto twin = song.add("clips.duplicate-linked " + clip + " " + track + " 3840");
    const auto shared = song.project().sources.front().id;
    const auto variant = song.add("variants.try " + track + " 0 1920 \"\"");
    const auto find_clip = [&](const std::string& id) { return *std::ranges::find(song.project().tracks.front().clips, ClipId{std::stoull(id)}, &MidiClip::id); };
    CHECK(find_clip(clip).source != shared);
    CHECK(find_clip(twin).source == shared);
    song.run("midi.add-note " + clip + " 960 480 50 100");
    CHECK(find_source(song.project(), shared)->notes.size() == 1);
    // The shared source cannot go away while Original needs it, and a new length reaches the clip that waits.
    song.run("clips.remove " + twin);
    CHECK_THROWS_AS(song.run("sources.remove " + std::to_string(shared.value)), Error);
    song.run("sources.remove-unused");
    CHECK(song.read("sources").find("\"variantUses\":1") != std::string::npos);
    song.run("sources.resize " + std::to_string(shared.value) + " 1440");
    song.run("variants.select " + track + " 0 1920 0");
    CHECK(find_clip(clip).source == shared);
    CHECK(find_clip(clip).length == Tick{1440});
    song.run("variants.select " + track + " 0 1920 " + variant);
    CHECK(find_source(song.project(), find_clip(clip).source)->notes.size() == 2);
}

TEST_CASE("Objects that moved out of a part never clash with the versions that wait", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Bass\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 1920");
    song.run("midi.add-note " + clip + " 0 480 40 100");
    song.run("variants.try " + track + " 0 1920 \"\"");
    song.run("clips.move " + clip + " " + track + " 3840\nmidi.add-note " + clip + " 960 480 50 100");
    song.run("variants.select " + track + " 0 1920 0");
    const auto& clips = song.project().tracks.front().clips;
    REQUIRE(clips.size() == 2);
    CHECK(clips[0].id != clips[1].id);
    CHECK(clips[0].source != clips[1].source);
    CHECK(find_source(song.project(), clips[1].source)->notes.size() == 1);
    CHECK(loaded(saved(song.project())) == song.project());
}

TEST_CASE("Variants have names, colours and an end", "[unit][variants]") {
    Song song;
    const auto a = song.add("tracks.add \"A\""), b = song.add("tracks.add \"B\"");
    const auto variant = song.add("variants.try " + a + "," + b + " 0 1920 \"Heavy\"");
    CHECK(song.project().parts.size() == 2);
    song.run("variants.rename " + variant + " \"Loud\"\nvariants.set-colour " + variant + " 16711680\nvariants.put-away " + variant + " 1");
    CHECK(song.project().part_variants.front() == PartVariant{{std::stoull(variant)}, "Loud", 0xff0000, true});
    CHECK_THROWS_AS(song.run("variants.remove " + variant), Error); // It plays.
    song.run("variants.select " + a + " 0 1920 0");
    CHECK_THROWS_AS(song.run("variants.remove " + variant), Error); // It still plays on B.
    song.run("variants.select " + b + " 0 1920 0\nvariants.remove " + variant);
    CHECK(song.project().parts.empty());
    CHECK(song.project().part_variants.empty());
    CHECK_THROWS_AS(song.run("variants.select " + a + " 0 0 0"), Error);

    song.run("variants.try " + a + " 0 0 \"\"");
    song.run("tracks.remove " + a);
    CHECK(song.project().parts.empty());
    CHECK(song.project().part_variants.empty());
    const auto before = song.session.snapshot();
    CHECK_THROWS_AS(song.run("variants.try " + b + "," + b + " 0 0 \"\""), Error);
    CHECK_THROWS_AS(song.run("variants.try " + a + " 0 0 \"\""), Error);
    CHECK_THROWS_AS(song.run("variants.try " + b + " -1 960 \"\""), Error);
    CHECK_THROWS_AS(song.run("variants.try " + b + " 960 " + std::to_string(max_tick) + " \"\""), Error);
    CHECK(song.session.snapshot().project == before.project);
}

TEST_CASE("A recording that a waiting version uses cannot be removed", "[unit][variants]") {
    Song song;
    const std::array<Command, 1> admit{AdmitAudioAsset{"Take", sweep(48'000, 48'000)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    const auto track = song.add("tracks.add \"Guitar\"");
    const auto item = song.add("audio-regions.add " + track + " " + asset + " 0 0 48000");
    const auto variant = song.add("variants.try " + track + " 0 0 \"\"");
    song.run("audio-regions.remove " + item);
    CHECK_THROWS_AS(song.run("assets.remove " + asset), Error);
    CHECK_THROWS_AS(song.run("audio-regions.set-snap " + item + " 0"), Error);
    song.run("variants.select " + track + " 0 0 0");
    CHECK(song.project().tracks.front().regions.size() == 1);
    CHECK_FALSE(variant.empty());
}

TEST_CASE("Limits of variants refuse the whole edit", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"A\"");
    for (int i = 1; i < 32; ++i) song.run("variants.try " + track + " 0 960 \"\"");
    CHECK(song.project().part_variants.back().name == "Variant 32");
    const auto before = song.session.snapshot();
    try {
        song.run("variants.try " + track + " 0 960 \"\"");
        FAIL("A part took 33 versions");
    } catch (const Error& error) { CHECK(error.code == ErrorCode::limit); }
    CHECK(song.session.snapshot().project == before.project);
}

TEST_CASE("Format 36 keeps variants and refuses damaged ones", "[persistence][variants]") {
    Song song;
    const std::array<Command, 1> admit{AdmitAudioAsset{"Take", sweep(48'000, 96'000)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    const auto track = song.add("tracks.add \"Lead\"");
    song.run("devices.assign-instrument " + track + " \"kj.poly-synth\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 3840");
    song.run("midi.add-notes " + clip + " 0,480,60,100;2400,480,64,100");
    song.run("sources.set-control " + std::to_string(song.project().sources.front().id.value) + " \"cc1\" 0:10~20,2000:90");
    const auto item = song.add("audio-regions.add " + track + " " + asset + " 0 0 72000");
    song.run("audio-regions.add-take " + item + " " + asset + " 100 0");
    song.run("automation.set " + track + " 0 \"instrument:attack\" 0:5ms,960:60ms");
    song.run("patterns.add \"P\" 960\ngroups.add \"Bus\"");
    song.run("variants.try " + track + " 0 1920 \"Heavy \\\"2\\\"\"");
    song.run("variants.try " + track + " 960 0 \"Third\"");
    const auto text = saved(song.project());
    CHECK(text.starts_with("KJ-PROJECT 40\n"));
    const auto again = loaded(text);
    CHECK(again == song.project());
    CHECK(saved(again) == text);

    const auto damaged = [&](const std::string& from, const std::string& to) {
        auto copy = text;
        const auto at = copy.find(from);
        REQUIRE(at != std::string::npos);
        copy.replace(at, from.size(), to);
        return copy;
    };
    CHECK_THROWS_AS(loaded(damaged("KJ-PROJECT 40", "KJ-PROJECT 35")), Error);
    CHECK_THROWS_AS(loaded(damaged("\npart-version 0\n", "\npart-version 9999\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\npart-version 0\n", "\npart-version 0\ntrack 9999 \"X\" 0 0 0 0 \"\" 0 0 0\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\npart-version 0\n", "\npart-version 0\npart-version 0\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nend\n", "\npart-variant 9999 \"X\" 0 0\nend\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nend\n", "\nmarker 9999 \"X\" 0 0\nend\n")), Error);
}

TEST_CASE("Reads and comparison cover the versions that wait", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Lead\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 1920");
    song.run("midi.add-notes " + clip + " 0,480,60,100;960,480,64,100");
    const auto before = song.session.snapshot().project;
    const auto variant = song.add("variants.try " + track + " 0 1920 \"Heavy\"");
    const auto part = song.project().parts.front().id.value;
    const auto id = song.project().sources.front().notes.front().id.value;
    song.run("midi.edit-note " + std::to_string(id) + " 0 480 72 100");
    CHECK(song.read("variants") == "[{\"id\":\"" + variant + "\",\"name\":\"Heavy\",\"colour\":0,\"away\":false,\"partCount\":1,\"playingPartCount\":1,\"soundCount\":0,\"playingSoundCount\":0}]");
    const auto parts = song.read("variant_parts");
    CHECK(parts.find("\"name\":\"Original\",\"playing\":false,\"clipCount\":1,\"noteCount\":2") != std::string::npos);
    const auto content = song.read("variant_content", {{"part", {part}}});
    CHECK(content.find("\"pitch\":60") != std::string::npos);
    CHECK(content.find("\"pitch\":72") != std::string::npos);
    CHECK_THROWS_AS(song.read("variant_content", {{"part", {std::uint64_t{9999}}}}), Error);

    const auto tried = song.session.snapshot().project;
    song.run("variants.select " + track + " 0 1920 0");
    const auto diff = diff_projects(*tried, song.project());
    const auto kinds = [&](std::string_view kind) { return std::ranges::count(diff.changes, kind, &EntityChange::kind); };
    CHECK(kinds("note") == 1);
    CHECK(kinds("variantPart") == 1);
    CHECK(kinds("clip") == 0); // The clip is the same one in both versions.
    CHECK(std::ranges::count(diff_projects(*before, *tried).changes, "variant", &EntityChange::kind) == 1);
}

// VARIANT-001 (ADR-135): every track and the pattern row over one range.
TEST_CASE("A section variant covers every track and the pattern row", "[unit][variants][sections]") {
    Song song;
    const auto bass = song.add("tracks.add \"Bass\""), drums = song.add("tracks.add \"Drums\"");
    const auto line = song.add("clips.add " + bass + " \"Line\" 0 7680");
    song.run("midi.add-notes " + line + " 0,480,40,100;1920,480,43,100;3840,480,45,100");
    const auto beat = song.add("patterns.add \"Beat\" 1920");
    song.run("pattern-lanes.add " + beat + " " + drums + " \"Kick\" 0");
    const auto kick = song.project().patterns.front().lanes.front().source;
    const auto add_kick = [&](SourceId source, int at) {
        song.run("sources.add-notes " + std::to_string(source.value) + " " + std::to_string(at) + ",240,36,100");
    };
    add_kick(kick, 0);
    for (const auto* at : {"0", "1920", "3840"}) song.run("pattern-placements.add " + beat + " " + at);
    const auto sound = song.render();
    const auto starts = [&](PatternId pattern) {
        std::vector<std::int64_t> list;
        for (const auto& placement : song.project().pattern_placements)
            if (placement.pattern == pattern) list.push_back(placement.start.value);
        std::ranges::sort(list);
        return list;
    };

    const auto drop = song.add("variants.try all 1920 1920 \"Drop 2\"");
    REQUIRE(song.project().parts.size() == 3);
    CHECK(song.project().parts.front().track == pattern_row);
    CHECK(song.render() == sound);
    // The variant plays a copy of the pattern, so that its notes can change without touching Original.
    REQUIRE(song.project().patterns.size() == 2);
    const auto copy = song.project().patterns.back();
    CHECK(copy.name == "Beat (Drop 2)");
    CHECK(starts({std::stoull(beat)}) == std::vector<std::int64_t>{0, 3840});
    CHECK(starts(copy.id) == std::vector<std::int64_t>{1920});
    add_kick(copy.lanes.front().source, 960);
    const auto placement = std::ranges::find(song.project().pattern_placements, copy.id, &PatternPlacement::pattern)->id;
    CHECK(song.render() != sound);

    song.run("variants.select all 1920 1920 0");
    CHECK(song.render() == sound);
    CHECK(starts({std::stoull(beat)}) == std::vector<std::int64_t>{0, 1920, 3840});
    CHECK_THROWS_WITH(song.run("patterns.remove " + std::to_string(copy.id.value)), Catch::Matchers::ContainsSubstring("not playing uses this pattern"));
    // The placement keeps its ID in both versions, so this one is the placement of Original now.
    song.run("pattern-placements.remove " + std::to_string(placement.value));
    CHECK_THROWS_WITH(song.run("pattern-placements.remove " + std::to_string(placement.value)), Catch::Matchers::ContainsSubstring("Drop 2"));
    song.session.undo(song.session.snapshot().revision);

    // One track or the row alone, by their IDs.
    song.run("variants.select 0 1920 1920 " + drop);
    CHECK(starts(copy.id) == std::vector<std::int64_t>{1920});
    CHECK(std::ranges::count(song.project().parts, VariantId{std::stoull(drop)}, &Part::active) == 1);
    song.run("variants.select all 1920 1920 " + drop);
    // A part of the row divides like the others. Each half keeps its placements.
    song.run("variants.try 0 2880 960 \"Fill\"");
    CHECK(std::ranges::count(song.project().parts, pattern_row, &Part::track) == 2);
    song.run("variants.select all 1920 1920 0");
    CHECK(song.render() == sound);

    const auto text = saved(song.project());
    CHECK(loaded(text) == song.project());
    CHECK(text.find("\npattern-placement ", text.find("\npart-version ")) != std::string::npos);
    auto older = text;
    older.replace(older.find("KJ-PROJECT 40"), 13, "KJ-PROJECT 39");
    CHECK_THROWS_AS(loaded(older), Error);

    // A removed variant leaves its patterns in the list, like a placement that is removed.
    song.run("variants.remove " + drop);
    song.run("patterns.remove " + std::to_string(copy.id.value));
    CHECK(song.render() == sound);
    CHECK_THROWS_AS(song.run("variants.try 0,0 0 1920 \"\""), Error);
}

TEST_CASE("Reads and comparison cover the pattern row", "[unit][variants][sections]") {
    Song song;
    const auto drums = song.add("tracks.add \"Drums\"");
    const auto beat = song.add("patterns.add \"Beat\" 1920");
    song.run("pattern-lanes.add " + beat + " " + drums + " \"Kick\" 0\npattern-placements.add " + beat + " 0");
    song.run("variants.try all 0 1920 \"Drop 2\"");
    const auto before = song.session.snapshot().project;
    const auto row = before->parts.front().id.value;
    CHECK(song.read("variant_parts").find("\"patternCount\":1") != std::string::npos);
    CHECK(song.read("variant_content", {{"part", {row}}}).find("\"kind\":\"patternPlacement\"") != std::string::npos);
    song.run("pattern-placements.move " + std::to_string(before->pattern_placements.front().id.value) + " 960");
    song.run("variants.select all 0 1920 0");
    const auto moved = diff_projects(*before, song.project());
    CHECK(std::ranges::any_of(moved.changes, [&](const EntityChange& change) { return change.key == "variantPart:" + std::to_string(row); }));
}

TEST_CASE("The difference from Original is told in words", "[unit][variants][tray]") {
    Song song;
    const std::array<Command, 1> admit{AdmitAudioAsset{"Take", sweep(48'000, 48'000)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    const auto track = song.add("tracks.add \"Lead\""), drums = song.add("tracks.add \"Drums\"");
    const auto clip = song.add("clips.add " + track + " \"Line\" 0 3840");
    song.run("midi.add-notes " + clip + " 0,480,60,100;480,480,62,100;960,480,64,100;1920,480,65,100");
    const auto twin = song.add("clips.duplicate-linked " + clip + " " + track + " 7680");
    const auto beat = song.add("patterns.add \"Beat\" 1920");
    song.run("pattern-lanes.add " + beat + " " + drums + " \"Kick\" 0\npattern-placements.add " + beat + " 0");
    const auto words = [&](TrackId row) {
        const auto& project = song.project();
        const auto& part = *std::ranges::find(project.parts, row, &Part::track);
        PlayedMusic original, now;
        collect_music(project, row, content_of(project, part, {}), part.start, part.end(), original);
        collect_music(project, row, content_of(project, part, part.active), part.start, part.end(), now);
        return in_words(music_difference(original, now));
    };
    const TrackId lead{std::stoull(track)};
    song.run("variants.try all 0 3840 \"Two\"");
    // The linked clip and the pattern are copies with notes of their own, and they still play the same.
    CHECK(words(lead).empty());
    CHECK(words(pattern_row).empty());
    const auto source = std::ranges::find(song.project().tracks.front().clips, ClipId{std::stoull(clip)}, &MidiClip::id)->source;
    const auto notes = find_source(song.project(), source)->notes;
    song.run("midi.edit-note " + std::to_string(notes[0].id.value) + " 0 480 72 100\nmidi.edit-note " + std::to_string(notes[1].id.value) +
             " 480 480 62 50\nmidi.remove-note " + std::to_string(notes[2].id.value));
    song.run("midi.add-notes " + clip + " 2400,240,67,90;2640,240,69,90;2880,240,71,90");
    CHECK(words(lead) == "+3 notes, -1 note, 2 notes changed");
    song.add("audio-regions.add " + track + " " + asset + " 0 0 48000");
    song.run("sources.add-notes " + std::to_string(song.project().patterns.back().lanes.front().source.value) + " 0,240,36,100");
    CHECK(words(lead).find(", +1 recording") != std::string::npos);
    CHECK(words(pattern_row) == "+1 note");
    CHECK(song.read("variant_parts").find("\"fromOriginal\":\"+1 note\"") != std::string::npos);
    CHECK_FALSE(twin.empty());
}
