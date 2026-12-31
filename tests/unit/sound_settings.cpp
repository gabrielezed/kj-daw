// VARIANT-004 (ADR-133): a change of one version of a sound is sent to the others.
#include "variant_song.hpp"

#include <kj/sound_settings.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>

using namespace kj;
using namespace kj::test;

namespace {

// A main mix and "Vocal Up", which has a louder voice.
struct Mixes : Song {
    std::string voice, bus, equalizer, vocal_up;

    Mixes() {
        voice = add("tracks.add \"Voice\"");
        bus = add("groups.add \"Bus\"");
        run("devices.assign-instrument " + voice + " \"kj.wave-synth\"");
        run("midi.add-notes " + add("clips.add " + voice + " \"Line\" 0 3840") + " 0,1800,60,100;1920,960,67,90");
        equalizer = add("inserts.add " + voice + " \"kj.eq\" 0");
        run("automation.set " + voice + " 0 \"gain\" 0:0,3000:-300");
        vocal_up = add("variants.try-sound all \"Vocal Up\"");
        run("tracks.set-gain " + voice + " 200");
        run("variants.select-sound all 0");
    }
    std::uint64_t voice_id() const { return std::stoull(voice); }
    VariantId up() const { return {std::stoull(vocal_up)}; }
    std::vector<std::string> differing() const {
        std::vector<std::string> names;
        for (const auto& each : sound_differences(*sound_in_version(project(), voice_id(), {}), *sound_in_version(project(), voice_id(), up()), devices))
            names.push_back(each.setting);
        return names;
    }
    void send(const std::string& settings) { run("variants.send-settings " + voice + ' ' + vocal_up + " \"" + settings + '"'); }
    std::vector<SoundChange> changes() const {
        const auto channels = std::vector<std::uint64_t>{0, voice_id(), std::stoull(bus)};
        return sound_changes(project(), session.history().undo, channels, devices);
    }
};

const SoundChange& named(const std::vector<SoundChange>& list, std::string_view setting) {
    const auto found = std::ranges::find_if(list, [&](const SoundChange& each) { return each.difference.setting == setting; });
    REQUIRE(found != list.end());
    return *found;
}

} // namespace

TEST_CASE("VARIANT-004 one change goes to another mix and the rest of it stays", "[unit][variants]") {
    Mixes song;
    const auto quiet = song.render();
    const auto waiting = *sound_in_version(song.project(), song.voice_id(), song.up());
    song.run("inserts.set-parameter " + song.voice + " " + song.equalizer + " \"b1-gain\" \"-8db\"");
    song.run("tracks.set-pan " + song.voice + " -250");
    const auto parameter = "insert/" + song.equalizer + "/parameter/b1-gain";
    CHECK(song.differing() == std::vector<std::string>{"gain", "pan", parameter});
    const auto before = song.session.snapshot().project;
    const auto playing = song.render();
    REQUIRE(playing != quiet);

    song.send(parameter);
    CHECK(song.differing() == std::vector<std::string>{"gain", "pan"});
    CHECK(song.render() == playing); // What plays does not change.
    CHECK(song.project().tracks == before->tracks);
    const auto now = *sound_in_version(song.project(), song.voice_id(), song.up());
    CHECK(now.gain == waiting.gain);
    CHECK(now.pan == waiting.pan);
    CHECK(now.inserts.front().state == before->tracks.front().inserts.front().state);
    CHECK(loaded(saved(song.project())) == song.project());

    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project() == *before);
}

TEST_CASE("VARIANT-004 effects, sends, order and automation can be sent whole", "[unit][variants]") {
    Mixes song;
    const auto reverb = song.add("inserts.add " + song.voice + " \"kj.reverb\" 0");
    const auto first = song.add("inserts.add " + song.voice + " \"kj.compressor\" 0");
    song.run("inserts.move " + song.voice + " " + first + " 0");
    song.run("automation.set " + song.voice + " " + reverb + " \"mix\" 0:10000,960:40000");
    song.run("routing.add-send " + song.voice + " " + song.bus + " -600 1");
    song.run("automation.set " + song.voice + " 0 \"gain\" 0:0,3000:-900\ntracks.set-polarity " + song.voice + " 1\ninserts.bypass-all " + song.voice + " 1");
    CHECK(song.differing() == std::vector<std::string>{"gain", "polarity", "effects-bypass", "send/" + song.bus, "insert/" + first, "insert/" + reverb, "automation/0/gain"});
    song.send("polarity effects-bypass send/" + song.bus + " insert/" + reverb + " insert/" + first + " automation/0/gain");
    CHECK(song.differing() == std::vector<std::string>{"gain"});
    const auto up = [&] { return *sound_in_version(song.project(), song.voice_id(), song.up()); };
    const auto& track = song.project().tracks.front();
    CHECK(std::ranges::equal(up().inserts, track.inserts, {}, &Insert::id, &Insert::id));
    CHECK(up().sends == track.sends);
    CHECK(up().automation.size() == track.automation.size());
    CHECK(loaded(saved(song.project())) == song.project());

    // Another order, and what was removed here goes there too.
    song.run("inserts.move " + song.voice + " " + reverb + " 0");
    CHECK(song.differing() == std::vector<std::string>{"gain", "insert-order"});
    song.send("insert-order");
    CHECK(std::ranges::equal(up().inserts, song.project().tracks.front().inserts, {}, &Insert::id, &Insert::id));
    song.run("inserts.remove " + song.voice + " " + reverb + "\nrouting.remove-send " + std::to_string(song.project().tracks.front().sends.front().id.value) + "\nautomation.set " + song.voice + " 0 \"gain\" none");
    song.send("insert/" + reverb + " send/" + song.bus + " automation/0/gain");
    CHECK(song.differing() == std::vector<std::string>{"gain"});
    CHECK(up().automation.empty());
    CHECK(up().sends.empty());
    CHECK(loaded(saved(song.project())) == song.project());
}

TEST_CASE("VARIANT-004 a changed instrument goes to another mix", "[unit][variants]") {
    Mixes song;
    song.run("automation.set " + song.voice + " 0 \"instrument:amp-attack\" 0:10,960:20");
    song.run("devices.set-parameter " + song.voice + " \"amp-attack\" \"20ms\"");
    CHECK(song.differing() == std::vector<std::string>{"gain", "instrument/parameter/amp-attack"});
    song.send("instrument/parameter/amp-attack");
    CHECK(song.differing() == std::vector<std::string>{"gain"});

    song.run("devices.assign-instrument " + song.voice + " \"kj.poly-synth\"");
    CHECK(song.project().tracks.front().asleep.size() == 1);
    CHECK(song.differing() == std::vector<std::string>{"gain", "instrument"});
    song.send("instrument");
    CHECK(song.differing() == std::vector<std::string>{"gain"});
    CHECK(song.project().tracks.front().asleep.empty()); // No version has that instrument any longer.
    CHECK(loaded(saved(song.project())) == song.project());
}

TEST_CASE("VARIANT-004 the undo steps tell a new change from a value that was chosen there", "[unit][variants]") {
    Mixes song;
    CHECK(named(song.changes(), "gain").steps == std::nullopt); // Main never moved this fader. Vocal Up did.
    CHECK_FALSE(named(song.changes(), "gain").behind);

    song.run("tracks.set-pan " + song.voice + " -100");
    song.run("inserts.set-parameter " + song.voice + " " + song.equalizer + " \"b1-gain\" \"-4db\"");
    song.run("tracks.set-gain " + song.voice + " -100");
    song.run("groups.set-gain " + song.bus + " -100");
    const auto parameter = "insert/" + song.equalizer + "/parameter/b1-gain";
    auto list = song.changes();
    REQUIRE(list.size() == 4);
    CHECK(list.front().channel == song.voice_id());
    CHECK(list.back().channel == std::stoull(song.bus));
    CHECK(list.back().steps == 1);
    CHECK(list.back().behind);
    CHECK(named(list, "pan").steps == 4);
    CHECK(named(list, "pan").behind);
    CHECK(named(list, parameter).steps == 3);
    CHECK(named(list, parameter).behind);
    CHECK(named(list, "gain").steps == 2);
    CHECK_FALSE(named(list, "gain").behind); // The other mix has its own value.

    // Seen from the other mix, its louder voice is the change and Main is behind.
    song.run("variants.select-sound all " + song.vocal_up);
    list = song.changes();
    CHECK(list.size() == 4);
    CHECK_FALSE(named(list, "pan").steps);
    CHECK_FALSE(named(list, "pan").behind);

    // A project that is opened without its steps lists every difference and claims nothing.
    list = sound_changes(song.project(), {}, std::vector<std::uint64_t>{song.voice_id()}, song.devices);
    CHECK(list.size() == 3);
    CHECK(std::ranges::none_of(list, [](const SoundChange& each) { return each.behind || each.steps; }));
}

TEST_CASE("VARIANT-004 settings that cannot be sent are refused and nothing changes", "[unit][variants]") {
    Mixes song;
    const auto delay = song.add("inserts.add " + song.voice + " \"kj.delay\" 0");
    const auto before = song.session.snapshot();
    for (const auto& refused : {std::string("volume"), std::string("insert/x"), std::string("insert/9999"), "insert/" + delay + "/bypass",
                                       std::string("send/9999"), std::string("automation/0/pan"), "insert/" + song.equalizer + "/parameter/none", std::string("pan ")}) {
    if (refused == "pan ") CHECK_THROWS_AS(song.run("variants.send-settings " + song.voice + " 0 \"pan\""), Error); // It plays now.
    else CHECK_THROWS_AS(song.send("pan " + refused), Error);
    CHECK(song.session.snapshot().revision == before.revision);
    CHECK(song.project() == *before.project);
    }
}

TEST_CASE("VARIANT-004 differences are read with the names that an operation takes", "[unit][variants]") {
    Mixes song;
    song.run("tracks.set-pan " + song.voice + " -100");
    const auto sound = std::ranges::find(song.project().sounds, song.voice_id(), &SoundPart::channel)->id.value;
    const auto text = song.read("variant_sound_differences", {{"sound", {sound}}});
    CHECK(text.find("{\"variant\":\"" + song.vocal_up + "\",\"setting\":\"gain\",\"here\":0,\"there\":200}") != std::string::npos);
    CHECK(text.find("\"setting\":\"pan\",\"here\":-100,\"there\":0}") != std::string::npos);
}
