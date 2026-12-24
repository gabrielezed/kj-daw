#include <kj/project_diff.hpp>

#include <catch2/catch_test_macros.hpp>

#include <functional>
#include <sstream>

namespace {
using namespace kj;

Project base() {
    Project p;
    p.name = "Diff";
    p.sources.push_back({{1}, "Riff", {3840}, {{{2}, {{0}, {480}, 60, 100}}}});
    Track track{{10}, "Keys", {{{3}, "Riff", {0}, {3840}, {1}}}};
    track.instrument = {"test.synth", 1, {{"cutoff", 0.5}, {"voices", std::int32_t{4}}, {"mono", false}}};
    track.inserts.push_back({{4}, "test.knob", 0, false, {"test.knob", 1, {{"level", 0.25}}}});
    track.automation.push_back({{}, "gain", {{{0}, 0}, {{960}, -600}}});
    AudioRegion region{{5}, {6}, {0}};
    region.frames = 100;
    region.takes.push_back({{7}, 0, 0});
    track.regions.push_back(region);
    track.sends.push_back({{16}, {8}, -300});
    p.tracks.push_back(track);
    p.groups.push_back({{8}, "Bus", 0, {{{9}, "test.knob", 0}}, {}});
    p.master_inserts.push_back({{11}, "test.knob", 0});
    p.master_automation.push_back({{}, "gain", {{{0}, 0}}});
    p.patterns.push_back({{12}, "Beat", {960}, {{{13}, "Kick", {10}, {1}}}});
    p.pattern_placements.push_back({{14}, {12}, {0}});
    p.markers.push_back({{15}, "Drop A", {0}, {3840}});
    p.assets.push_back({{6}, "Take", {"sha256:00", "audio/wav", 10, 48'000, 2, 100}});
    return p;
}

const EntityChange* find(const ProjectDiff& diff, std::string_view key) {
    const auto found = std::ranges::find(diff.changes, key, &EntityChange::key);
    return found == diff.changes.end() ? nullptr : &*found;
}

} // namespace

TEST_CASE("Project diff keys changes by entity and field", "[unit]") {
    const auto a = base();
    CHECK(diff_projects(a, a).changes.empty());

    auto b = a;
    b.sources[0].notes[0].data.velocity = 90;
    b.sources[0].notes.push_back({{20}, {{960}, {240}, 64, 80}});
    b.tracks[0].clips.clear();
    b.tracks[0].automation[0].points[1].value = -1200;
    b.tracks[0].instrument.parameters[0].value = 0.75;
    const auto diff = diff_projects(a, b);
    REQUIRE(diff.changes.size() == 5);
    const auto* note = find(diff, "note:2");
    REQUIRE(note);
    CHECK(note->change == EntityChangeKind::changed);
    REQUIRE(note->fields.size() == 1);
    CHECK(note->fields[0].name == "velocity");
    CHECK(note->fields[0].before == "100");
    CHECK(note->fields[0].after == "90");
    CHECK(find(diff, "note:20")->change == EntityChangeKind::added);
    CHECK(find(diff, "clip:3")->change == EntityChangeKind::removed);
    const auto* lane = find(diff, "track:10/automation:0:gain");
    REQUIRE(lane);
    CHECK(lane->fields[0].name == "at.960");
    CHECK(find(diff, "track:10")->fields[0].name == "instrument.parameter.cutoff");

    std::ostringstream out;
    write_project_diff(out, diff);
    CHECK(out.str().starts_with("{\"changeCount\":5,\"summary\":{\"automation\":{\"added\":0,\"removed\":0,\"changed\":1},"));
    CHECK(out.str().find("\"note:20\",\"kind\":\"note\",\"change\":\"added\"") != std::string::npos);
}

TEST_CASE("Project diff sees every modeled field", "[unit]") {
    // Guard for ADR-041: a model field that the extractor misses fails here once it is listed.
    const std::vector<std::function<void(Project&)>> edits{
        [](Project& p) { p.name = "Other"; },
        [](Project& p) { p.master_gain = -100; },
        [](Project& p) { p.tempos[0].milli_bpm = 90'000; },
        [](Project& p) { p.tempos[0].ramp = true; },
        [](Project& p) { p.meters[0].meter.numerator = 3; },
        [](Project& p) { p.meters[0].meter.denominator = 8; },
        [](Project& p) { p.markers[0].name = "Drop B"; },
        [](Project& p) { p.markers[0].start = {960}; },
        [](Project& p) { p.markers[0].length = {0}; },
        [](Project& p) { p.assets[0].name = "Renamed"; },
        [](Project& p) { p.assets[0].metadata.digest = "sha256:01"; },
        [](Project& p) { p.sources[0].name = "Other"; },
        [](Project& p) { p.sources[0].length = {7680}; },
        [](Project& p) { p.sources[0].notes[0].data.start = {10}; },
        [](Project& p) { p.sources[0].notes[0].data.duration = {10}; },
        [](Project& p) { p.sources[0].notes[0].data.pitch = 61; },
        [](Project& p) { p.tracks[0].name = "Other"; },
        [](Project& p) { p.tracks[0].mix.gain = -300; },
        [](Project& p) { p.tracks[0].mix.pan = 100; },
        [](Project& p) { p.tracks[0].mix.mute = true; },
        [](Project& p) { p.tracks[0].output = {8}; },
        [](Project& p) { p.tracks[0].sends[0].destination = {9}; },
        [](Project& p) { p.tracks[0].sends[0].gain = -600; },
        [](Project& p) { p.tracks[0].sends[0].pre = true; },
        [](Project& p) { p.tracks[0].sends[0].enabled = false; },
        [](Project& p) { p.tracks[0].sends.push_back({{17}, {9}, -300}); },
        [](Project& p) { p.tracks[0].parent = {99}; },
        [](Project& p) { p.tracks[0].instrument.type = "test.other"; },
        [](Project& p) { p.tracks[0].instrument.schema = 2; },
        [](Project& p) { p.tracks[0].instrument.opaque = DeviceBlob{1, 2, 3}; },
        [](Project& p) { p.tracks[0].instrument.audio_bindings.push_back({"sample", {6}}); },
        [](Project& p) { p.tracks[0].clips[0].name = "Other"; },
        [](Project& p) { p.tracks[0].clips[0].start = {960}; },
        [](Project& p) { p.tracks[0].clips[0].length = {960}; },
        [](Project& p) { p.tracks[0].clips[0].source = {2}; },
        [](Project& p) { p.tracks[0].inserts[0].type = "test.other"; },
        [](Project& p) { p.tracks[0].inserts[0].value = 3; },
        [](Project& p) { p.tracks[0].inserts[0].bypass = true; },
        [](Project& p) { p.tracks[0].inserts[0].state.parameters[0].value = 0.5; },
        [](Project& p) { p.tracks[0].automation[0].points.push_back({{1920}, 0}); },
        [](Project& p) { p.tracks[0].automation[0].parameter = "pan"; },
        [](Project& p) { p.tracks[0].regions[0].asset = {7}; },
        [](Project& p) { p.tracks[0].regions[0].start = {5}; },
        [](Project& p) { p.tracks[0].regions[0].offset = 5; },
        [](Project& p) { p.tracks[0].regions[0].frames = 50; },
        [](Project& p) { p.tracks[0].regions[0].fade_in = 5; },
        [](Project& p) { p.tracks[0].regions[0].fade_out = 5; },
        [](Project& p) { p.tracks[0].regions[0].gain = -100; },
        [](Project& p) { p.tracks[0].regions[0].muted = true; },
        [](Project& p) { p.tracks[0].regions[0].reversed = true; },
        [](Project& p) { p.tracks[0].regions[0].colour = 0xff0000; },
        [](Project& p) { p.tracks[0].regions[0].group = 2; },
        [](Project& p) { p.tracks[0].regions[0].take_gain = 100; },
        [](Project& p) { p.tracks[0].regions[0].take = 1; },
        [](Project& p) { p.tracks[0].regions[0].takes[0].gain = 100; },
        [](Project& p) { p.groups[0].name = "Other"; },
        [](Project& p) { p.groups[0].gain = -100; },
        [](Project& p) { p.groups[0].inserts[0].bypass = true; },
        [](Project& p) { p.groups[0].automation.push_back({{}, "gain", {{{0}, 0}}}); },
        [](Project& p) { p.master_inserts[0].value = 1; },
        [](Project& p) { p.master_automation[0].points[0].value = -100; },
        [](Project& p) { p.patterns[0].name = "Other"; },
        [](Project& p) { p.patterns[0].length = {1920}; },
        [](Project& p) { p.patterns[0].lanes[0].name = "Other"; },
        [](Project& p) { p.patterns[0].lanes[0].track = {11}; },
        [](Project& p) { p.patterns[0].lanes[0].source = {2}; },
        [](Project& p) { p.pattern_placements[0].pattern = {15}; },
        [](Project& p) { p.pattern_placements[0].start = {960}; },
        [](Project& p) {
            p.tracks.push_back({{30}, "Second", {}});
            std::swap(p.tracks[0], p.tracks[1]);
        },
    };
    const auto a = base();
    for (std::size_t i = 0; i < edits.size(); ++i) {
        auto b = a;
        edits[i](b);
        INFO("edit " << i);
        CHECK_FALSE(diff_projects(a, b).changes.empty());
    }
}

TEST_CASE("Solo is no difference between two projects", "[unit]") {
    Project before{"Song", 120'000, 1, {}};
    before.tracks.emplace_back().id = {1};
    auto after = before;
    after.tracks[0].mix.solo = true;
    CHECK(diff_projects(before, after).changes.empty());
}

TEST_CASE("Revision changes are paged and bounded", "[contract]") {
    Project before{"Song", 120'000, 1, {}};
    for (std::uint64_t id = 1; id <= 3; ++id) {
        auto& track = before.tracks.emplace_back();
        track.id = {id};
        track.name = "Track";
    }
    auto after = before;
    after.tracks[0].mix.mute = true;
    after.tracks[1].mix = {-300, 100, true};
    after.tracks[2].name = "Bass";
    const auto text = [&](const Project* from, DiffPage page) {
        std::ostringstream out;
        write_revision_changes(out, 4, 7, from, after, page);
        return out.str();
    };
    CHECK(text(&before, {0, 2, 1}) ==
          R"({"since":"4","revision":"7","available":true,"changeCount":3,"summary":{"track":{"added":0,"removed":0,"changed":3}},"changes":[)"
          R"({"entity":"track:1","kind":"track","change":"changed","fields":{"mute":{"before":false,"after":true}}},)"
          R"({"entity":"track:2","kind":"track","change":"changed","fields":{"gain":{"before":0,"after":-300}},"omittedFields":2}],"nextOffset":2})");
    CHECK(text(&before, {2, 2, 8}).ends_with(R"("fields":{"name":{"before":"Track","after":"Bass"}}}],"nextOffset":null})"));
    CHECK_THROWS_AS(text(&before, {4, 2, 8}), Error);
    CHECK(text(nullptr, {0, 2, 8}).starts_with(R"({"since":"4","revision":"7","available":false,"reason":)"));
}
