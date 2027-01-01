// VARIANT-001 (ADR-137): combination of projects that have versions of parts and sounds.
#include "variant_song.hpp"

#include <kj/combine.hpp>
#include <kj/part_contents.hpp>
#include <kj/song_versions.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <set>
#include <sstream>

namespace {
using namespace kj;
using namespace kj::test;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}

Project edited(const Project& project, const std::string& lines) {
    INFO(lines);
    Session session(project, devices(), application_media_services());
    std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
    return *session.commit(session.snapshot().revision, read_batch(input)).state.project;
}

std::string shown(const CombinePlan& plan) {
    std::ostringstream out;
    write_combine_plan(out, plan);
    return out.str();
}

CombinePlan combined(const Project& base, const Project& ours, const Project& theirs, std::vector<std::string> take = {}) {
    return combine_projects(base, ours, theirs, take, devices(), application_media_services());
}

Project applied(const Project& ours, const CombinePlan& plan) {
    auto project = ours;
    INFO(shown(plan));
    for (const auto& step : plan.steps) project = edited(project, step.record);
    return project;
}

// What a project plays, in words without IDs. Tracks and groups go by name.
std::multiset<std::string> heard(const Project& project) {
    std::multiset<std::string> all;
    std::map<std::uint64_t, std::string> names{{0, "master"}};
    for (const auto& track : project.tracks) names[track.id.value] = track.name;
    for (const auto& group : project.groups) names[group.id.value] = group.name;
    const auto add = [&](const auto&... words) {
        std::ostringstream out;
        ((out << words << ' '), ...);
        all.insert(out.str());
    };
    const auto chain = [&](const std::string& owner, const std::vector<Insert>& inserts, const std::vector<Automation>& lanes) {
        for (std::size_t i = 0; i < inserts.size(); ++i) add(owner, "insert", i, inserts[i].type, inserts[i].value, inserts[i].bypass);
        for (const auto& lane : lanes) {
            const auto slot = std::ranges::find(inserts, lane.slot, &Insert::id) - inserts.begin();
            for (const auto& point : lane.points)
                add(owner, "lane", lane.slot.value ? slot : -1, lane.parameter, point.at.value, point.value, point.curve);
        }
    };
    const auto notes = [&](const std::string& owner, SourceId id, Tick at) {
        for (const auto& note : find_source(project, id)->notes)
            add(owner, "note", at.value + note.data.start.value, note.data.duration.value, note.data.pitch, note.data.velocity);
    };
    for (const auto& track : project.tracks) {
        add(track.name, "mix", track.mix.gain, track.mix.pan, track.mix.inverted, names[track.output.value], track.instrument.type);
        for (const auto& send : track.sends) add(track.name, "send", names[send.destination.value], send.gain, send.pre);
        chain(track.name, track.inserts, track.automation);
        for (const auto& clip : track.clips) {
            add(track.name, "clip", clip.start.value, clip.length.value, clip.name);
            notes(track.name, clip.source, clip.start);
        }
        for (const auto& item : track.regions) add(track.name, "item", item.start.value, item.offset, item.frames, item.gain);
    }
    for (const auto& group : project.groups) {
        add(group.name, "mix", group.gain);
        chain(group.name, group.inserts, group.automation);
    }
    add("master", project.master_gain);
    chain("master", project.master_inserts, project.master_automation);
    for (const auto& placement : project.pattern_placements) {
        const auto& pattern = *find_pattern(project, placement.pattern);
        add("pattern", pattern.name, placement.start.value);
        for (const auto& lane : pattern.lanes) notes(names[lane.track.value], lane.source, placement.start);
    }
    return all;
}

// The same for every version, by name, and for what plays now.
std::map<std::string, std::multiset<std::string>> versions(const Project& project) {
    std::map<std::string, std::multiset<std::string>> result{{"now", heard(project)}};
    if (project.part_variants.empty()) return result;
    for (const auto& version : song_versions(project)) {
        try {
            result.emplace(version.name, heard(song_with_version(project, version.variant, devices())));
        } catch (const Error&) {
        }
    }
    return result;
}

// A clip that crosses the edge of a new version is cut there, which nobody hears. Which side cut it can differ.
std::multiset<std::string> sounds(std::multiset<std::string> music) {
    std::erase_if(music, [](const std::string& line) { return line.find(" clip ") != std::string::npos; });
    return music;
}

std::uint64_t variant_named(const Project& project, const std::string& name) {
    const auto found = std::ranges::find(project.part_variants, name, &PartVariant::name);
    REQUIRE(found != project.part_variants.end());
    return found->id.value;
}
std::string s(std::uint64_t id) { return std::to_string(id); }

struct Riff {
    std::string track, bass, source, note, clip;
    Project project;
    Riff() {
        project.name = "Combine";
        project = edited(project, "tracks.add \"Keys\"\ntracks.add \"Bass\"\nsources.add \"Riff\" 1920");
        track = s(project.tracks[0].id.value);
        bass = s(project.tracks[1].id.value);
        source = s(project.sources[0].id.value);
        project = edited(project, "sources.add-note " + source + " 0 480 60 100\nclips.place-source " + source + " " + track + " \"Riff\" 0\n"
                                  "clips.place-source " + source + " " + track + " \"Riff\" 7680");
        note = s(project.sources[0].notes[0].id.value);
        clip = s(project.tracks[0].clips[0].id.value);
    }
};

} // namespace

TEST_CASE("Combination edits a version that waits", "[unit][variants][combine]") {
    Riff riff;
    const auto base = edited(edited(riff.project, "variants.try " + riff.track + " 0 3840 \"Second\""), "variants.select all 0 0 0");
    const auto second = s(variant_named(base, "Second"));
    // Theirs works on the second version, and ours on Original in the same place.
    const auto open = edited(base, "variants.select all 0 0 " + second);
    const auto source = std::ranges::find_if(open.tracks[0].clips, [](const MidiClip& clip) { return clip.start.value == 0; })->source;
    const auto theirs = edited(edited(open, "sources.add-note " + s(source.value) + " 960 240 72 90"), "variants.select all 0 0 0");
    const auto ours = edited(base, "midi.edit-note " + riff.note + " 0 480 55 100");

    const auto plan = combined(base, ours, theirs);
    INFO(shown(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    const auto result = applied(ours, plan);
    CHECK(versions(result).at("now") == versions(ours).at("now"));
    CHECK(versions(result).at("Original") == versions(ours).at("Original"));
    CHECK(result.parts.size() == ours.parts.size());
    const auto after = versions(result).at("Second"), expected = versions(theirs).at("Second");
    CHECK(after.contains("Keys note 960 240 72 90 "));
    CHECK(after.contains("Keys note 0 480 60 100 "));
    CHECK(expected.contains("Keys note 960 240 72 90 "));
    // Nothing to do gives no steps, also with versions that wait.
    CHECK(combined(base, ours, base).steps.empty());
    CHECK(combined(theirs, theirs, theirs).steps.empty());

    // The same note of that version, changed on both sides.
    const auto inner = std::ranges::find(open.sources, source, &MidiSource::id)->notes.front().id.value;
    const auto one = edited(open, "midi.edit-note " + s(inner) + " 0 480 61 100"), two = edited(open, "midi.edit-note " + s(inner) + " 0 480 62 100");
    const auto disputed = combined(open, one, two);
    REQUIRE(disputed.conflicts.size() == 1);
    CHECK(disputed.steps.empty());
    const auto key = "variant:" + second + "/note:" + s(inner);
    CHECK(disputed.conflicts[0].entity == key);
    CHECK(disputed.conflicts[0].field == "pitch");
    const auto taken = combined(open, one, two, {key});
    CHECK(taken.unused_take.empty());
    CHECK(versions(applied(one, taken)) == versions(two));
}

TEST_CASE("Combination brings a new version", "[unit][variants][combine]") {
    Riff riff;
    const auto& base = riff.project;
    const auto tried = edited(base, "variants.try " + riff.track + "," + riff.bass + " 0 3840 \"Second\"");
    const auto id = s(variant_named(tried, "Second"));
    const auto source = std::ranges::find_if(tried.tracks[0].clips, [](const MidiClip& clip) { return clip.start.value == 0; })->source;
    const auto theirs = edited(tried, "sources.add-note " + s(source.value) + " 960 240 72 90\nvariants.set-colour " + id + " 65280\n"
                                      "clips.add " + riff.bass + " \"Low\" 0 960");
    // Ours took the same IDs for other things.
    const auto ours = edited(base, "tracks.add \"Pad\"\nclips.add " + riff.bass + " \"Own\" 7680 960\nmarkers.add \"A\" 0 0");
    const auto plan = combined(base, ours, theirs);
    INFO(shown(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    const auto result = applied(ours, plan);
    CHECK(versions(result).at("Original") == heard(ours));
    CHECK(result.part_variants.front().colour == 65280);
    // Theirs plays its version, and ours chose nothing, so it plays.
    const auto now = versions(result).at("now");
    CHECK(now == versions(result).at("Second"));
    CHECK(now.contains("Keys note 960 240 72 90 "));
    CHECK(now.contains("Bass clip 0 960 Low "));
    CHECK(now.contains("Bass clip 7680 960 Own "));
    // No copy that nobody plays stays behind: the riff, its copy, and one source each for Low and Own.
    CHECK(result.sources.size() == 4);
    CHECK(combined(base, base, theirs).conflicts.empty());
    CHECK(versions(applied(base, combined(base, base, theirs))) == versions(theirs));
    // Both sides have it already.
    CHECK(combined(base, theirs, theirs).steps.empty());
}

TEST_CASE("Combination brings a section with its patterns", "[unit][variants][combine][sections]") {
    Riff riff;
    auto base = edited(riff.project, "patterns.add \"Beat\" 1920");
    const auto beat = s(base.patterns[0].id.value);
    base = edited(base, "pattern-lanes.add " + beat + " " + riff.bass + " \"Kick\" 0");
    const auto kick = s(base.patterns[0].lanes[0].source.value);
    base = edited(base, "sources.add-note " + kick + " 0 240 36 100\npattern-placements.add " + beat + " 0\npattern-placements.add " + beat + " 1920\n"
                        "pattern-placements.add " + beat + " 3840");
    auto theirs = edited(base, "variants.try all 0 3840 \"Drop 2\"");
    const auto copy = std::ranges::find(theirs.patterns, std::string("Beat (Drop 2)"), &Pattern::name);
    REQUIRE(copy != theirs.patterns.end());
    const auto copied = s(copy->id.value);
    theirs = edited(theirs, "sources.add-note " + s(copy->lanes[0].source.value) + " 960 240 38 100");
    const auto ours = edited(base, "tracks.add \"Pad\"\npatterns.add \"Fill\" 960");
    const auto plan = combined(base, ours, theirs);
    INFO(shown(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    const auto result = applied(ours, plan);
    CHECK(result.patterns.size() == 3);
    CHECK(versions(result).at("Original") == heard(ours));
    CHECK(versions(applied(base, combined(base, base, theirs))) == versions(theirs));
    CHECK(versions(result).at("now").contains("pattern Beat (Drop 2) 0 "));
    CHECK(versions(result).at("now").contains("pattern Beat 3840 "));

    // Theirs removes the section again: its patterns leave ours too.
    const auto without = edited(edited(theirs, "variants.select all 0 0 0"), "variants.remove " + s(variant_named(theirs, "Drop 2")) +
                                               "\npatterns.remove " + copied);
    const auto removal = combined(theirs, theirs, without);
    INFO(shown(removal));
    CHECK(removal.unsupported.empty());
    const auto cleaned = applied(theirs, removal);
    CHECK(cleaned.part_variants.empty());
    CHECK(cleaned.patterns.size() == 1);
    CHECK(heard(cleaned) == heard(without));
}

TEST_CASE("Combination carries the versions of a sound", "[unit][variants][combine][sound]") {
    Riff riff;
    const auto base = edited(edited(riff.project, "groups.add \"Bus\"\ninserts.add " + riff.track + " \"kj.delay\" 0"),
                             "variants.try-sound " + riff.track + ",0 \"Warm\"\nvariants.select-sound all 0");
    const auto warm = s(variant_named(base, "Warm")), bus = s(base.groups[0].id.value), slot = s(base.tracks[0].inserts[0].id.value);
    const auto theirs = edited(base, "variants.select-sound all " + warm + "\ntracks.set-gain " + riff.track + " -600\nmaster.set-gain -100\n"
                                     "inserts.bypass " + riff.track + " " + slot + " 1\nrouting.output " + riff.track + " " + bus + "\n"
                                     "automation.set " + riff.track + " 0 \"pan\" 0:-1000,960:1000\nvariants.select-sound all 0\n"
                                     "variants.rename " + warm + " \"Warmer\"");
    const auto ours = edited(base, "tracks.set-gain " + riff.track + " -50\nvariants.set-colour " + warm + " 255");
    const auto plan = combined(base, ours, theirs);
    INFO(shown(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    const auto result = applied(ours, plan);
    CHECK(versions(result).at("now") == heard(ours));
    CHECK(versions(result).at("Warmer") == versions(theirs).at("Warmer"));
    CHECK(result.part_variants[0].colour == 255);

    // A new sound, with an effect of its own and another instrument whose lane sleeps under Original.
    auto more = edited(base, "variants.try-sound " + riff.track + " \"Third\"");
    more = edited(more, "devices.assign-instrument " + riff.track + " \"kj.poly-synth\"\ninserts.add " + riff.track + " \"kj.compressor\" 0\n"
                        "routing.add-send " + riff.track + " " + bus + " -300 0\ninserts.remove " + riff.track + " " + slot);
    const auto grown = combined(base, ours, more);
    INFO(shown(grown));
    CHECK(grown.conflicts.empty());
    CHECK(grown.unsupported.empty());
    CHECK(versions(applied(base, combined(base, base, more))) == versions(more));
    const auto both = applied(ours, grown);
    CHECK(versions(both).at("Original") == heard(ours));
    CHECK(versions(both).at("now").contains("Keys send Bus -300 0 "));
}

TEST_CASE("Combination asks about versions that one side removed", "[unit][variants][combine]") {
    Riff riff;
    const auto base = edited(edited(riff.project, "variants.try " + riff.track + " 0 3840 \"Second\""), "variants.select all 0 0 0");
    const auto second = s(variant_named(base, "Second")), key = "variant:" + second;
    const auto removed = edited(base, "variants.remove " + second);
    const auto changed = edited(base, "variants.select all 0 0 " + second + "\nclips.add " + riff.track + " \"More\" 1920 960\nvariants.select all 0 0 0");
    CHECK(applied(base, combined(base, base, removed)).part_variants.empty());
    CHECK(combined(base, removed, base).steps.empty());

    const auto ours_changed = combined(base, changed, removed);
    REQUIRE(ours_changed.conflicts.size() == 1);
    CHECK(ours_changed.conflicts[0].entity == key);
    CHECK(ours_changed.steps.empty());
    CHECK(applied(changed, combined(base, changed, removed, {key})).part_variants.empty());

    const auto theirs_changed = combined(base, removed, changed);
    REQUIRE(theirs_changed.conflicts.size() == 1);
    CHECK(theirs_changed.conflicts[0].entity == key);
    CHECK(theirs_changed.steps.empty());
    CHECK(versions(applied(removed, combined(base, removed, changed, {key}))) == versions(changed));
}

TEST_CASE("Combination keeps the choice of what plays", "[unit][variants][combine]") {
    Riff riff;
    const auto two = edited(edited(riff.project, "variants.try " + riff.track + " 0 3840 \"Second\""), "variants.try " + riff.track + " 0 3840 \"Third\"");
    const auto base = edited(two, "variants.select all 0 0 0");
    const auto second = edited(base, "variants.select all 0 0 " + s(variant_named(base, "Second")));
    const auto third = edited(base, "variants.select all 0 0 " + s(variant_named(base, "Third")));
    CHECK(heard(applied(base, combined(base, base, second))) == heard(second));
    CHECK(combined(base, second, base).steps.empty());
    const auto disputed = combined(base, second, third);
    REQUIRE(disputed.conflicts.size() == 1);
    CHECK(disputed.conflicts[0].field == "active");
    CHECK(disputed.steps.empty());
    CHECK(heard(applied(second, combined(base, second, third, {disputed.conflicts[0].entity}))) == heard(third));
    // Work on Original does not change what ours hears elsewhere.
    const auto original = edited(base, "midi.edit-note " + riff.note + " 0 480 48 100");
    const auto result = applied(second, combined(base, second, original));
    CHECK(result.parts.front().active == second.parts.front().active);
    CHECK(versions(result).at("Original") == versions(original).at("Original"));
}

TEST_CASE("Combination of lanes keeps the points of both sides", "[unit][combine]") {
    Riff riff;
    const auto lane = "automation.set " + riff.track + " 0 \"gain\" ";
    const auto base = edited(riff.project, lane + "0:0,3840:-100");
    const auto merged = applied(edited(base, lane + "0:0,960:-500,3840:-100"), combined(base, edited(base, lane + "0:0,960:-500,3840:-100"), edited(base, lane + "0:0,1920:-200")));
    const auto points = [](const Project& project) {
        std::vector<std::pair<std::int64_t, int>> all;
        for (const auto& point : project.tracks[0].automation.at(0).points) all.emplace_back(point.at.value, point.value);
        return all;
    };
    CHECK(points(merged) == std::vector<std::pair<std::int64_t, int>>{{0, 0}, {960, -500}, {1920, -200}});
    // Written on both sides where base has no lane.
    const auto one = edited(riff.project, lane + "0:-100"), other = edited(riff.project, lane + "960:-200");
    CHECK(points(applied(one, combined(riff.project, one, other))) == std::vector<std::pair<std::int64_t, int>>{{0, -100}, {960, -200}});
    CHECK(combined(riff.project, one, edited(riff.project, lane + "0:-300")).conflicts.size() == 1);
}

TEST_CASE("Combination carries kept audio of a recording that ours has", "[unit][variants][combine]") {
    Song song;
    song.session.commit(song.session.snapshot().revision, std::array<Command, 1>{AdmitAudioAsset{"Kept", sweep(48'000, 4800)}});
    const auto track = song.add("tracks.add \"Keys\"");
    song.run("variants.try-sound " + track + " \"Warm\"");
    const auto base = song.project();
    const auto asset = s(base.assets[0].id.value), warm = s(variant_named(base, "Warm"));
    const auto theirs = edited(base, "variants.keep-audio " + warm + " " + asset + " 1700000000");
    const auto result = applied(base, combined(base, base, theirs));
    CHECK(result.kept_audio == theirs.kept_audio);
    CHECK(applied(theirs, combined(theirs, theirs, base)).kept_audio.empty());
}

TEST_CASE("Combination reproduces the versions of theirs", "[unit][variants][combine]") {
    for (unsigned seed = 0; seed < 200; ++seed) {
        std::mt19937 random(seed);
        Riff riff;
        auto base = edited(riff.project, "groups.add \"Bus\"\npatterns.add \"Beat\" 1920\ninserts.add " + riff.track + " \"kj.delay\" 0");
        base = edited(base, "pattern-lanes.add " + s(base.patterns[0].id.value) + " " + riff.bass + " \"Kick\" 0\npattern-placements.add " +
                            s(base.patterns[0].id.value) + " 960");
        const auto pick = [&](const auto& list) { return s(list[random() % list.size()].id.value); };
        const auto tick = [&] { return s(random() % 8 * 960); };
        unsigned names = 0;
        const auto scrambled = [&](Project project, int edits) {
            for (int edit = 0; edit < edits; ++edit) {
                const auto track = pick(project.tracks);
                std::string line;
                switch (random() % 18) {
                case 0: line = "variants.try " + track + " " + tick() + " 1920 \"V" + s(++names) + "\""; break;
                case 1: line = "variants.try all " + tick() + " 1920 \"V" + s(++names) + "\""; break;
                case 2: line = "variants.try-sound " + track + " \"V" + s(++names) + "\""; break;
                case 3: line = "variants.try-sound all \"V" + s(++names) + "\""; break;
                case 4: if (!project.part_variants.empty()) line = "variants.select all 0 0 " + pick(project.part_variants); break;
                case 5: line = "variants.select " + track + " " + tick() + " 960 0"; break;
                case 6: if (!project.part_variants.empty()) line = "variants.select-sound all " + pick(project.part_variants); break;
                case 7: if (!project.part_variants.empty()) line = "variants.remove " + pick(project.part_variants); break;
                case 8:
                case 9: line = "sources.add-note " + pick(project.sources) + " " + tick() + " 240 " + s(40 + random() % 40) + " 100";
                    for (const auto& source : project.sources)
                        if (random() % 4 == 0 && !source.notes.empty())
                            line = (random() % 2 ? "midi.remove-note " + pick(source.notes) : "midi.edit-note " + pick(source.notes) + " 0 120 " + s(30 + random() % 9) + " 90");
                    break;
                case 10: line = "clips.add " + track + " \"C\" " + tick() + " 960"; break;
                case 11: line = "clips.place-source " + pick(project.sources) + " " + track + " \"L\" " + tick(); break;
                case 12: for (const auto& item : project.tracks) if (s(item.id.value) == track && !item.clips.empty()) line = "clips.remove " + pick(item.clips); break;
                case 13: line = "tracks.set-gain " + track + " -" + s(random() % 600); break;
                case 14: line = random() % 2 ? "inserts.add " + track + " \"kj.delay\" 0" : "devices.assign-instrument " + track + " \"kj.poly-synth\""; break;
                case 15: line = "automation.set " + track + " 0 \"pan\" " + tick() + ":" + s(random() % 900); break;
                case 16: line = "pattern-placements.add " + pick(project.patterns) + " " + tick(); break;
                default: line = "routing.output " + track + " " + (random() % 2 ? s(project.groups[0].id.value) : "0"); break;
                }
                if (line.empty()) continue;
                try {
                    Session session(project, devices());
                    std::istringstream input("KJ-EDIT 1\n" + line + "\n");
                    project = *session.commit(session.snapshot().revision, read_batch(input)).state.project;
                } catch (const Error&) {
                }
            }
            return project;
        };
        base = scrambled(base, 8);
        const auto theirs = scrambled(base, 8);
        const auto plan = combined(base, base, theirs);
        INFO("seed " << seed << '\n' << shown(plan));
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        const auto result = applied(base, plan);
        const auto got = versions(result), want = versions(theirs);
        CHECK(got.size() == want.size());
        for (const auto& [name, music] : want) {
            INFO(name);
            REQUIRE(got.contains(name));
            CHECK(sounds(got.at(name)) == sounds(music));
        }
        CHECK(combined(base, base, base).steps.empty());
        CHECK(combined(base, theirs, theirs).steps.empty());
        // Whatever ours did, a plan applies and conflicts can all be taken.
        const auto ours = scrambled(base, 6);
        const auto three = combined(base, ours, theirs);
        const auto mixed = applied(ours, three);
        for (const auto& variant : ours.part_variants) {
            INFO(variant.name << '\n' << shown(three));
            const bool there = std::ranges::find(mixed.part_variants, variant.id, &PartVariant::id) != mixed.part_variants.end();
            const bool own = std::ranges::find(base.part_variants, variant.id, &PartVariant::id) == base.part_variants.end();
            // Theirs can remove one of base, or the tracks that a version was on.
            if (own && theirs.tracks.size() == base.tracks.size()) CHECK(there);
        }
        std::vector<std::string> keys;
        for (const auto& conflict : three.conflicts) keys.push_back(conflict.entity);
        std::ranges::sort(keys);
        keys.erase(std::ranges::unique(keys).begin(), keys.end());
        applied(ours, combined(base, ours, theirs, keys));
    }
}

TEST_CASE("Combination edits recordings and instrument lanes inside a version", "[unit][variants][combine]") {
    Song song;
    song.session.commit(song.session.snapshot().revision, std::array<Command, 1>{AdmitAudioAsset{"Take", sweep(48'000, 96'000)}});
    const auto track = song.add("tracks.add \"Voice\""), asset = s(song.project().assets[0].id.value);
    song.run("devices.assign-instrument " + track + " \"kj.poly-synth\"");
    const auto item = song.add("audio-regions.add " + track + " " + asset + " 0 0 96000");
    song.run("automation.set " + track + " 0 \"instrument:attack\" 0:5ms,3840:20ms");
    const auto second = song.add("variants.try " + track + " 0 1920 \"Second\"");
    song.run("variants.select all 0 0 0");
    const auto base = song.project();
    const auto theirs = edited(base, "variants.select all 0 0 " + second + "\naudio-regions.set-properties " + item + " -600 0 1 0\n"
                                     "audio-regions.add " + track + " " + asset + " 480 1000 2000\n"
                                     "automation.set " + track + " 0 \"instrument:attack\" 0:5ms,960:60ms,3840:20ms\nvariants.select all 0 0 0");
    const auto ours = edited(base, "audio-regions.set-properties " + item + " -100 0 0 0");
    const auto plan = combined(base, ours, theirs);
    INFO(shown(plan));
    CHECK(plan.conflicts.empty());
    CHECK(plan.unsupported.empty());
    const auto result = applied(ours, plan);
    CHECK(versions(result).at("now") == heard(ours));
    CHECK(versions(result).at("Second") == versions(theirs).at("Second"));
}
