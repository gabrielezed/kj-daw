// VARIANT-001 (ADR-128): variants of the sound of a track, a group, the master and the whole mix.
#include "variant_song.hpp"

#include <catch2/generators/catch_generators.hpp>

#include <algorithm>

using namespace kj;
using namespace kj::test;

namespace {

std::string id_of(auto id) { return std::to_string(id.value); }

struct Mix : Song {
    std::string track, other, group, delay;

    Mix() {
        track = add("tracks.add \"Lead\"");
        other = add("tracks.add \"Pad\"");
        group = add("groups.add \"Bus\"");
        for (const auto& owner : {track, other}) {
            run("devices.assign-instrument " + owner + " \"kj.wave-synth\"");
            const auto clip = add("clips.add " + owner + " \"Line\" 0 3840");
            run("midi.add-notes " + clip + " 0,1800,60,100;1920,960,67,90");
        }
        delay = add("inserts.add " + track + " \"kj.delay\" 0");
        add("inserts.add " + group + " \"kj.compressor\" 0");
        add("inserts.add 0 \"kj.limiter\" 0");
        run("routing.output " + other + " " + group + "\nrouting.add-send " + track + " " + group + " -600 0");
        run("automation.set " + track + " 0 \"gain\" 0:0,3000:-900\nautomation.set 0 0 \"gain\" 0:0,3800:-300");
    }
    const Track& lead() const { return project().tracks.front(); }
};

void check_undo(Song& song, const std::shared_ptr<const Project>& before) {
    song.session.undo(song.session.snapshot().revision);
    auto now = song.project();
    now.next_id = before->next_id; // Undo keeps the high-water marks of IDs.
    CHECK(now == *before);
}

} // namespace

TEST_CASE("Trying a sound or a mix changes no sample and undo is exact", "[unit][variants]") {
    Mix song;
    const auto before = song.session.snapshot().project;
    const auto sound = song.render();
    const auto channels = GENERATE(as<std::string>{}, "track", "master", "all");
    song.run("variants.try-sound " + (channels == "track" ? song.track : channels == "master" ? "0" : "all") + " \"\"");
    CHECK(song.render() == sound);
    const auto& project = song.project();
    CHECK(project.part_variants.front().name == (channels == "all" ? "Mix 2" : "Sound 2"));
    CHECK(project.sounds.size() == (channels == "all" ? 4 : 1));
    CHECK(project.parts.empty());
    CHECK(project.tracks == before->tracks);
    check_undo(song, before);
}

TEST_CASE("Each sound keeps the complete mixer, effects, instrument and automation", "[unit][variants]") {
    Mix song;
    const auto original = song.render();
    const auto before = song.lead();
    const auto variant = song.add("variants.try-sound " + song.track + " \"Wide\"");
    song.run("tracks.set-gain " + song.track + " -300\ntracks.set-pan " + song.track + " 400\ntracks.set-polarity " + song.track + " 1\n"
             "routing.output " + song.track + " " + song.group + "\nrouting.send " + song.track + " " + song.group + " -1200\n"
             "inserts.bypass-all " + song.track + " 1\ndevices.set-parameter " + song.track + " \"amp-attack\" \"20ms\"\n"
             "automation.set " + song.track + " 0 \"gain\" none\nautomation.set " + song.track + " 0 \"pan\" 0:-200,960:200");
    const auto wide = song.lead();
    const auto changed = song.render();
    REQUIRE(changed != original);

    song.run("variants.select-sound " + song.track + " 0");
    CHECK(song.lead() == before);
    CHECK(song.render() == original);
    song.run("variants.select-sound " + song.track + " " + variant);
    CHECK(song.lead() == wide);
    CHECK(song.render() == changed);

    // Mute says whether the track plays. No sound changes it.
    song.run("tracks.set-mute " + song.track + " 1\nvariants.select-sound " + song.track + " 0");
    CHECK(song.lead().mix.mute);
}

TEST_CASE("Sounds and takes are chosen independently", "[unit][variants]") {
    Mix song;
    const auto take = song.add("variants.try " + song.track + " 0 0 \"Take\"");
    song.run("midi.replace-notes " + id_of(song.lead().clips.front().id) + " 0,480,72,100");
    const auto sound = song.add("variants.try-sound " + song.track + " \"Loud\"");
    song.run("tracks.set-gain " + song.track + " 600");
    song.run("variants.select " + song.track + " 0 0 0");
    CHECK(song.lead().mix.gain == 600);
    song.run("variants.select-sound " + song.track + " 0\nvariants.select " + song.track + " 0 0 " + take);
    CHECK(song.lead().mix.gain == 0);
    CHECK(find_source(song.project(), song.lead().clips.front().source)->notes.size() == 1);
    // One does not have the variants of the other.
    CHECK_THROWS_AS(song.run("variants.select-sound " + song.track + " " + take), Error);
    CHECK_THROWS_AS(song.run("variants.select " + song.track + " 0 0 " + sound), Error);
}

TEST_CASE("Instrument automation sleeps while the sound has another instrument", "[unit][variants]") {
    Mix song;
    song.run("devices.assign-instrument " + song.track + " \"kj.poly-synth\"");
    song.run("automation.set " + song.track + " 0 \"instrument:attack\" 0:5ms,960:60ms,2880:10ms");
    song.run("variants.try " + song.track + " 1920 1920 \"Later\"");
    const auto original = song.render();
    const auto before = song.project();
    const auto variant = song.add("variants.try-sound " + song.track + " \"Other\"");
    song.run("devices.assign-instrument " + song.track + " \"kj.sampler\"");
    const auto driven = [&] { return std::ranges::count_if(song.lead().automation, [](const Automation& lane) { return !instrument_parameter(lane).empty(); }); };
    CHECK(driven() == 0);
    REQUIRE(song.lead().asleep.size() == 1);
    CHECK(song.lead().asleep.front().instrument == "kj.poly-synth");
    CHECK(song.project().parts.front().versions.front().content.automation.front().instrument == "kj.poly-synth");
    CHECK(song.read("automation", {{"channel", {std::stoull(song.track)}}}).find("\"asleep\":\"kj.poly-synth\"") != std::string::npos);
    CHECK(loaded(saved(song.project())) == song.project());

    // The take changes while the lanes sleep. Each one keeps its own.
    song.run("variants.select " + song.track + " 1920 1920 0");
    song.run("variants.select " + song.track + " 1920 1920 " + id_of(song.project().part_variants.front().id));
    song.run("variants.select-sound " + song.track + " 0");
    CHECK(song.lead().asleep.empty());
    // The order of the lanes of a track means nothing.
    CHECK(song.lead().automation.size() == before.tracks.front().automation.size());
    CHECK(song.project().parts == before.parts);
    CHECK(song.render() == original);

    // Without a sound that has the instrument, its lanes are gone, as before.
    song.run("variants.remove " + variant);
    CHECK(song.project().sounds.empty());
    song.run("devices.assign-instrument " + song.track + " \"kj.sampler\"");
    CHECK(song.lead().asleep.empty());
    CHECK(song.project().parts.front().versions.front().content.automation.empty());
}

TEST_CASE("Removing what a waiting sound uses leaves it valid", "[unit][variants]") {
    Mix song;
    song.run("inserts.add " + song.track + " \"kj.compressor\" 0");
    const auto keyed = id_of(song.lead().inserts.back().id);
    song.run("inserts.set-key " + song.track + " " + keyed + " " + song.other + " 0\nrouting.output " + song.track + " " + song.group);
    const auto variant = song.add("variants.try-sound all \"Dry\"");
    song.run("inserts.remove " + song.track + " " + keyed + "\nrouting.output " + song.track + " 0\nrouting.output " + song.other + " 0");
    song.run("routing.remove-send " + id_of(song.lead().sends.front().id));

    // The error names the sound that has the effect.
    try {
        song.run("inserts.bypass " + song.track + " " + keyed + " 1");
        FAIL("The effect waits");
    } catch (const Error& error) {
        CHECK(std::string(error.what()).find("sound of Original") != std::string::npos);
    }
    CHECK_THROWS_AS(song.run("variants.remove " + variant), Error);

    song.run("groups.remove " + song.group + "\ntracks.remove " + song.other);
    CHECK(song.project().sounds.size() == 2);
    song.run("variants.select-sound all 0");
    CHECK(song.lead().output == GroupId{});
    CHECK(song.lead().sends.empty());
    REQUIRE(song.lead().inserts.size() == 2);
    CHECK(song.lead().inserts.back().key == InsertKey{});

    // A track that moves into a folder takes the routing of every sound with it.
    const auto folder = song.add("tracks.add \"Folder\"");
    song.run("tracks.move " + song.track + " " + folder + " 0");
    song.run("variants.select-sound " + song.track + " " + variant);
    CHECK(song.project().tracks.back().output.value == std::stoull(folder));
    song.run("tracks.remove " + song.track + "\ntracks.remove " + folder);
    song.run("variants.select-sound 0 0\nvariants.remove " + variant);
    CHECK(song.project().sounds.empty());
    CHECK(song.project().part_variants.empty());
}

TEST_CASE("Invalid channels and variants change nothing", "[unit][variants]") {
    Mix song;
    const auto variant = song.add("variants.try-sound " + song.track + " \"A\"");
    const auto before = song.session.snapshot();
    for (const auto& line : {std::string("variants.try-sound 9999 \"X\""), "variants.try-sound " + song.track + "," + song.track + " \"X\"",
                             std::string("variants.try-sound none \"X\""), "variants.select-sound " + song.other + " " + variant,
                             std::string("variants.select-sound all 9999")})
        CHECK_THROWS_AS(song.run(line), Error);
    CHECK(song.session.snapshot().project == before.project);
    for (int i = 0; i < 30; ++i) song.run("variants.try-sound " + song.track + " \"\"");
    CHECK_THROWS_AS(song.run("variants.try-sound " + song.track + " \"\""), Error);
}

TEST_CASE("Sounds that wait survive a save and share what is equal", "[unit][variants]") {
    Mix song;
    song.run("inserts.set-label " + song.track + " " + song.delay + " \"Slap\"");
    song.run("inserts.set-parameter " + song.track + " " + song.delay + " \"mix\" \"30%\"");
    const auto plain = saved(song.project()).size();
    song.run("variants.try-sound all \"Loud \\\"2\\\"\"");
    const auto equal = saved(song.project());
    // Names of what is equal, and no settings twice.
    CHECK(equal.size() < plain + 1200);
    CHECK(equal.find("sound-instrument \"kj") == std::string::npos);
    song.run("inserts.set-parameter " + song.track + " " + song.delay + " \"mix\" \"60%\"\ntracks.set-pan " + song.track + " -100\n"
             "devices.assign-instrument " + song.other + " \"kj.sampler\"\ninserts.bypass-all 0 1");
    song.run("variants.try-sound " + song.track + " \"Third\"");
    song.run("automation.set " + song.track + " " + song.delay + " \"mix\" 0:10%,960:50%");
    const auto text = saved(song.project());
    CHECK(text.starts_with("KJ-PROJECT 38\n"));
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
    CHECK_THROWS_AS(loaded(damaged("KJ-PROJECT 38", "KJ-PROJECT 36")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nsound-version 0\n", "\nsound-version 9999\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nsound-version 0\n", "\nsound-version 0\nsame-insert 9999 0\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nsound-mixer ", "\nsound-mixer 0 0 0 0\nsound-mixer ")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nsound-version 0\n", "\nsound-version 0\nclip 9999 \"X\" 0 1 1\n")), Error);
    CHECK_THROWS_AS(loaded(damaged("\nend\n", "\npart 9999 1 0 1 0\nend\n")), Error);
}

TEST_CASE("Reads and comparison cover the sounds that wait", "[unit][variants]") {
    Mix song;
    const auto before = song.session.snapshot().project;
    const auto variant = song.add("variants.try-sound " + song.track + " \"Loud\"");
    song.run("tracks.set-gain " + song.track + " 300");
    CHECK(song.read("variants").find("\"soundCount\":1,\"playingSoundCount\":1") != std::string::npos);
    const auto sounds = song.read("variant_sounds");
    CHECK(sounds.find("\"channelId\":\"" + song.track + "\",\"channelKind\":\"track\"") != std::string::npos);
    CHECK(sounds.find("\"name\":\"Original\",\"playing\":false,\"gain\":0,\"effectCount\":1,\"automationPointCount\":2") != std::string::npos);
    const auto sound = song.project().sounds.front().id.value;
    const auto content = song.read("variant_sound_content", {{"sound", {sound}}});
    for (const auto* part : {"\"kind\":\"mixer\",\"gain\":300", "\"kind\":\"mixer\",\"gain\":0", "\"kind\":\"instrument\",\"device\":{\"deviceType\":\"kj.wave-synth\"",
                             "\"kind\":\"send\"", "\"kind\":\"insert\"", "\"kind\":\"automation\",\"slotId\":\"0\",\"parameter\":\"gain\",\"tick\":3000"})
        CHECK(content.find(part) != std::string::npos);
    CHECK_THROWS_AS(song.read("variant_sound_content", {{"sound", {std::uint64_t{9999}}}}), Error);

    const auto diff = diff_projects(*before, song.project());
    const auto kinds = [&](std::string_view kind) { return std::ranges::count(diff.changes, kind, &EntityChange::kind); };
    CHECK(kinds("variantSound") == 1);
    CHECK(kinds("variant") == 1);
    CHECK(kinds("track") == 1);
}

TEST_CASE("An edit does not copy the sounds that wait", "[unit][variants]") {
    Mix song;
    song.run("variants.try-sound all \"Mix\"");
    const auto before = song.session.snapshot().project;
    song.run("tracks.set-gain " + song.track + " 100");
    for (std::size_t i = 0; i < before->sounds.size(); ++i)
        CHECK(&*before->sounds[i].versions.front().content == &*song.project().sounds[i].versions.front().content);
}

TEST_CASE("Bound audio of a waiting sound keeps its file", "[unit][variants]") {
    Song song;
    const auto track = song.add("tracks.add \"Keys\"");
    song.run("devices.assign-instrument " + track + " \"kj.sampler\"");
    const std::vector<Command> admit{AdmitAudioAsset{"Tone", sweep(48'000, 4800)}};
    const auto asset = std::to_string(song.session.commit(song.session.snapshot().revision, admit).created_assets.front().value);
    song.run("devices.bind-audio " + track + " \"sample\" " + asset);
    song.run("variants.try-sound " + track + " \"Empty\"\ndevices.assign-instrument " + track + " \"kj.wave-synth\"");
    CHECK(uses_audio_asset(song.project(), {std::stoull(asset)}));
    CHECK_THROWS_AS(song.run("assets.remove " + asset), Error);
}

TEST_CASE("Settings that a file cannot hold are refused before the save", "[unit][variants]") {
    Project project{"Large", 120'000, 1, {}};
    std::uint64_t next = 1;
    for (int t = 0; t < 9; ++t) {
        auto& track = project.tracks.emplace_back(Track{{next++}, "Track", {}});
        for (std::size_t i = 0; i < max_chain; ++i) {
            Insert insert{{next++}, "test.large"};
            insert.state = {"test.large", 1, {}, std::vector<std::uint8_t>(device_max_opaque, static_cast<std::uint8_t>(next))};
            track.inserts.push_back(std::move(insert));
        }
    }
    project.next_id = next;
    CHECK_THROWS_AS(validate(project), Error);
    project.tracks.resize(7);
    CHECK_NOTHROW(validate(project));
    CHECK(loaded(saved(project)) == project);
}
