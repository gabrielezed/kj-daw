// The factory patches of Wave Synth: `load-patch` replaces a whole sound. factory_levels.cpp measures their loudness.
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>
#include <kj/wave_export.hpp>
#include <wave_synth/patches.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
using namespace kj::native::wave_synth_detail;
namespace fs = std::filesystem;

struct Played { int start, duration, pitch, velocity; }; // In sixteenths, percent of a sixteenth, MIDI values

std::vector<Played> chords(std::size_t patch) {
    const int root = patch < 4 ? 36 : patch < 8 ? 60 : 48;
    std::vector<Played> notes;
    for (const int k : {0, 1})
        for (const int above : {0, 7, 12, 15, 19, 24}) notes.push_back({k * 8, 700, root + above + k * 5, 100});
    return notes;
}

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Patches", 110'000, 1, {}}, devices};
    std::string track, source;

    Snapshot edit(const std::string& lines) {
        std::istringstream in("KJ-EDIT 1\n" + lines);
        return session.commit(session.snapshot().revision, read_batch(in)).state;
    }
    explicit Song(const std::vector<Played>& notes) {
        edit("tracks.add \"Synth\"\nsources.add \"Phrase\" 7680\n");
        track = std::to_string(session.snapshot().project->tracks.front().id.value);
        source = std::to_string(session.snapshot().project->sources.front().id.value);
        std::string lines = "devices.assign-instrument " + track + " \"kj.wave-synth\"\n";
        for (const auto& [start, duration, pitch, velocity] : notes)
            lines += "sources.add-note " + source + " " + std::to_string(start * 240) + " " +
                     std::to_string(std::min(duration * 240 / 100, 7680 - start * 240)) + " " + std::to_string(pitch) + " " +
                     std::to_string(velocity) + "\n";
        edit(lines + "clips.place-source " + source + " " + track + " \"Phrase\" 0\n");
    }
    Snapshot load(std::size_t patch) { return edit("devices.invoke " + track + " \"load-patch\" \"patch=i:" + std::to_string(patch) + "\"\n"); }
    const DeviceState& instrument() const { return session.snapshot().project->tracks.front().instrument; }
    std::vector<std::int16_t> render() const {
        return render_production_signal(*session.snapshot().project, {48'000, std::nullopt, true, nullptr}, devices).audio.stereo;
    }
};

struct Folder {
    fs::path path = fs::temp_directory_path() / ("kj-patches-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directory(path); }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
};

WaveExportResult measure(const Song& song, const Folder& folder, const std::string& name) {
    ExportControl control;
    WaveExportOptions options{};
    options.measure = true;
    return export_wave(*song.session.snapshot().project, {48'000, std::nullopt, true}, song.devices,
                       select_wave_destination(folder.path / (name + ".wav"), {}), false, control, {}, {}, options);
}
} // namespace

TEST_CASE("Loading a Wave Synth patch replaces the whole sound in one step", "[unit][wave-synth][patches]") {
    REQUIRE(factory_patches().size() == 16);
    std::set<std::string> names;
    for (const auto& patch : factory_patches()) {
        INFO("patch " << std::string(patch.name));
        CHECK(names.insert(std::string(patch.name)).second);
        std::set<std::string_view> ids;
        for (const auto& value : patch.values) CHECK(ids.insert(value.id).second);
    }

    Song song({{0, 800, 60, 100}});
    // Values and waves of an earlier sound must not survive.
    song.edit("devices.set-parameter " + song.track + " \"tune\" \"f:35\"\ndevices.set-parameter " + song.track + " \"mod8-source\" \"i:3\"\n" +
              "devices.invoke " + song.track + " \"wave-set-count\" \"count=i:5\"\n");
    const auto edited = song.instrument();
    const auto before = song.render();
    std::set<std::vector<std::int16_t>> sounds;
    for (std::size_t i = 0; i < factory_patches().size(); ++i) {
        const auto& patch = factory_patches()[i];
        INFO("patch " << std::string(patch.name));
        song.load(i);
        const auto loaded = song.instrument();
        CHECK(loaded == factory_patch_state(song.devices.defaults("kj.wave-synth"), patch));
        CHECK(loaded.parameters.size() == song.devices.find("kj.wave-synth")->parameters.size());
        CHECK(loaded.opaque.empty() == !patch.waves);
        const auto audio = song.render();
        CHECK(sounds.insert(audio).second);
        CHECK(audio == song.render());

        std::stringstream file;
        write_project(file, *song.session.snapshot().project);
        CHECK(read_project(file) == *song.session.snapshot().project);
        song.session.undo(song.session.snapshot().revision);
        CHECK(song.instrument() == edited);
    }
    CHECK(song.render() == before);
}

TEST_CASE("Wave Synth patches leave headroom for chords and the wheel", "[unit][wave-synth][patches]") {
    const Folder folder;
    for (std::size_t i = 0; i < factory_patches().size(); ++i) {
        const std::string name(factory_patches()[i].name);
        // Six notes at once, at rest and with the wheel all the way up.
        for (const bool wheel : {false, true}) {
            Song full(chords(i));
            full.load(i);
            if (wheel) full.edit("sources.set-control " + full.source + " \"cc1\" 0:127\n");
            const auto peak = measure(full, folder, name + (wheel ? " wheel" : " chord"));
            REQUIRE(peak.true_peak_dbtp);
            INFO("chord " << *peak.true_peak_dbtp << " dBTP, wheel " << wheel);
            CHECK(*peak.true_peak_dbtp < (wheel ? -1.0 : -3.0));
        }
    }
}
