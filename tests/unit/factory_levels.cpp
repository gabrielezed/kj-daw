// #229: the factory sounds of Drum and Wave Synth make a first balance with every fader at 0 dB. Each sound plays the
// phrase of its role and stays near the target of that role. `kj-tests "[levels-table]"` prints the table of
// docs/engineering/factory-levels.md.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/listening.hpp>
#include <kj/render.hpp>
#include <drum/sounds.hpp>
#include <wave_synth/patches.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
namespace drumming = kj::native::drumming;
namespace synth = kj::native::wave_synth_detail;

struct Hit { int start, length, pitch, velocity; }; // In sixteenths.
struct Role {
    const char* name;
    double loudness; // Target: the loudest 3 s, in LUFS.
    double range;    // How far a sound may be from it, in LU.
    std::vector<Hit> phrase;
};

std::vector<Hit> on(std::initializer_list<int> places, int length = 1, int velocity = 100) {
    std::vector<Hit> hits;
    for (const int bar : {0, 16})
        for (const int place : places) hits.push_back({bar + place, length, 60, velocity});
    return hits;
}
std::vector<Hit> chords(std::initializer_list<std::initializer_list<int>> list, int length) {
    std::vector<Hit> hits;
    int start = 0;
    for (const auto& chord : list) {
        for (const int pitch : chord) hits.push_back({start, length, pitch, 100});
        start += 32 / static_cast<int>(list.size());
    }
    return hits;
}
std::vector<Hit> line(std::initializer_list<int> pitches) {
    std::vector<Hit> hits;
    for (const int pitch : pitches) hits.push_back({static_cast<int>(hits.size()) * 2, 2, pitch, 100});
    return hits;
}

enum : std::size_t { kick, snare, hat, open_hat, ride, crash, tom, percussion, bass, lead, pad, keys };
const std::vector<Role>& roles() {
    static const std::vector<Role> list{
        {"Kick", -26, 2, on({0, 4, 8, 12})},
        {"Snare", -31, 2, on({4, 12})},
        {"Hat", -36, 2, on({0, 2, 4, 6, 8, 10, 12, 14})},
        {"Open hat", -34, 2, on({2, 6, 10, 14}, 2)},
        {"Ride", -34, 2, on({0, 4, 8, 12}, 4)},
        {"Crash", -32, 2, on({0}, 16)},
        {"Tom", -28, 2, on({0, 3, 6, 10, 12, 14})},
        {"Percussion", -32, 2, on({0, 3, 6, 10, 12, 14})},
        {"Bass", -24, 1, line({36, 36, 48, 43, 39, 39, 46, 41, 36, 36, 48, 51, 43, 41, 36, 36})},
        {"Lead", -27, 1, line({67, 67, 70, 72, 75, 75, 74, 72, 72, 70, 67, 67, 72, 74, 72, 72})},
        {"Pad", -31, 1, chords({{48, 55, 63, 67, 70}, {44, 51, 60, 63, 67}}, 16)},
        {"Keys", -29, 1, chords({{48, 63, 67, 70, 74}, {44, 60, 63, 67, 70}, {51, 58, 62, 65, 70}, {46, 58, 62, 65, 69}}, 8)},
    };
    return list;
}

struct Entry { std::string name; std::size_t role; std::string device, load; };
std::vector<Entry> drum_sounds() {
    constexpr std::size_t of[8][8]{
        {kick, kick, snare, snare, percussion, hat, open_hat, percussion}, {kick, snare, snare, tom, hat, open_hat, ride, crash},
        {kick, kick, snare, snare, hat, open_hat, percussion, tom}, {kick, kick, snare, snare, hat, open_hat, ride, percussion},
        {kick, kick, kick, snare, snare, hat, open_hat, crash}, {kick, snare, snare, percussion, hat, open_hat, ride, percussion},
        {kick, snare, percussion, percussion, percussion, percussion, hat, percussion},
        {percussion, percussion, tom, percussion, percussion, percussion, percussion, percussion}};
    std::vector<Entry> list;
    const auto families = drumming::families();
    for (std::size_t f = 0; f < families.size(); ++f)
        for (std::size_t s = 0; s < families[f].sounds.size(); ++s)
            list.push_back({std::string(families[f].sounds[s].name), of[f][s], "kj.drum",
                            "\"load-sound\" \"sound=i:" + std::to_string(f * drumming::family_size + s) + "\""});
    return list;
}
std::vector<Entry> patches() {
    std::vector<Entry> list;
    for (const auto& patch : synth::factory_patches())
        list.push_back({std::string(patch.name), bass + list.size() / 4, "kj.wave-synth", "\"load-patch\" \"patch=i:" + std::to_string(list.size()) + "\""});
    return list;
}

struct Levels { double peak, loudness, low, middle, high; }; // dBFS, LUFS and dB below 250 Hz, up to 4 kHz and above.
// Two bars at 120 BPM of all sounds together, with every fader at 0 dB.
Levels measure(std::span<const Entry> sounds) {
    const auto devices = make_application_devices();
    Session session{Project{"Levels", 120'000, 1, {}}, devices};
    const auto edit = [&](const std::string& lines) {
        std::istringstream in("KJ-EDIT 1\n" + lines);
        session.commit(session.snapshot().revision, read_batch(in));
    };
    for (const auto& sound : sounds) {
        edit("tracks.add \"Sound\"\nsources.add \"Phrase\" 7680\n");
        const auto track = std::to_string(session.snapshot().project->tracks.back().id.value);
        const auto phrase = std::to_string(session.snapshot().project->sources.back().id.value);
        auto lines = "devices.assign-instrument " + track + " \"" + sound.device + "\"\ndevices.invoke " + track + " " + sound.load + "\n";
        for (const auto& [start, length, pitch, velocity] : roles()[sound.role].phrase)
            lines += "sources.add-note " + phrase + " " + std::to_string(start * 240) + " " + std::to_string(length * 240) + " " +
                     std::to_string(pitch) + " " + std::to_string(velocity) + "\n";
        edit(lines + "clips.place-source " + phrase + " " + track + " \"Phrase\" 0\n");
    }
    const auto signal = render_production_signal(*session.snapshot().project, {48'000, std::nullopt, true, nullptr}, devices);
    const auto analyzers = parse_listening_analyzers("loudness,bands");
    const auto result = listen(signal.audio, analyzers, {});
    const auto of = [&](const std::string& name) { return std::ranges::find(result.whole, name, &Measure::name)->value.value_or(-150); };
    const auto sum = [&](std::initializer_list<const char*> bands) {
        double power = 0;
        for (const auto* band : bands) power += std::pow(10., of("bands." + std::string(band)) / 10);
        return 10 * std::log10(power);
    };
    return {of("loudness.truePeakDbtp"), of("loudness.shortTermMaxLufs"), sum({"sub", "bass", "upperBass"}), sum({"lowMid", "mid", "upperMid", "presence"}),
            sum({"brilliance", "air", "highAir"})};
}
} // namespace

TEST_CASE("The table of factory levels", "[.][levels-table]") {
    auto sounds = drum_sounds();
    std::ranges::move(patches(), std::back_inserter(sounds));
    std::puts("| Sound | Role | Peak | Loudness | Low | Middle | High |\n| --- | --- | --- | --- | --- | --- | --- |");
    for (const auto& sound : sounds) {
        const auto m = measure({&sound, 1});
        std::printf("| %s | %s | %.1f | %.1f | %.1f | %.1f | %.1f |\n", sound.name.c_str(), roles()[sound.role].name, m.peak, m.loudness, m.low, m.middle, m.high);
    }
}

TEST_CASE("Factory drum sounds stay near the level of their role", "[unit][drum][levels]") {
    for (const auto& sound : drum_sounds()) {
        const auto& role = roles()[sound.role];
        INFO(sound.name << ", " << role.name);
        CHECK(std::abs(measure({&sound, 1}).loudness - role.loudness) <= role.range);
    }
}

TEST_CASE("Wave Synth patches stay near the level of their role", "[unit][wave-synth][levels]") {
    for (const auto& patch : patches()) {
        const auto& role = roles()[patch.role];
        INFO(patch.name << ", " << role.name);
        CHECK(std::abs(measure({&patch, 1}).loudness - role.loudness) <= role.range);
    }
}

TEST_CASE("Kick, snare, hats, bass, lead and pad leave headroom with every fader at 0 dB", "[unit][drum][levels]") {
    const auto drums = drum_sounds();
    const auto synths = patches();
    for (std::size_t family = 0; family < 7; ++family) {
        std::vector<Entry> band{synths[2], synths[4], synths[8]};
        const auto sounds = std::span(drums).subspan(family * 8, 8);
        for (const auto role : {kick, snare, hat, open_hat}) // Industrial has no open hat.
            if (const auto found = std::ranges::find(sounds, role, &Entry::role); found != sounds.end()) band.push_back(*found);
        const auto together = measure(band);
        INFO(band[3].name << ": " << together.peak << " dBTP, " << together.loudness << " LUFS");
        CHECK(together.peak < -1);
    }
}
