// VARIANT-004 (#287 B, ADR-131): several versions of a song delivered in one render.
#include <catch2/catch_test_macros.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/song_versions.hpp>
#include <kj/version_export.hpp>

#include <cmath>
#include <fstream>
#include <iterator>
#include <random>

using namespace kj;
namespace fs = std::filesystem;

namespace {
constexpr unsigned rate = 8000;

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    fs::path folder = fs::current_path() / ("version-export-" + std::to_string(std::random_device{}()));
    TrackId voice, keys;
    Song() {
        fs::create_directory(folder);
        voice = {edit({AddTrack{"Voice"}}).front()};
        keys = {edit({AddTrack{"Keys"}}).front()};
        for (const auto track : {voice, keys}) {
            const ClipId clip{edit({AddClip{track, "Part", {}, {3840}}}).front()};
            edit({AddNote{clip, {{0}, {3600}, track == voice ? 69U : 45U, 100}}});
        }
    }
    ~Song() { fs::remove_all(folder); }
    std::vector<std::uint64_t> edit(std::vector<Command> commands) { return session.commit(session.snapshot().revision, commands).created; }
    const Project& project() const { return *session.snapshot().project; }
    VariantId named(const std::string& name) const {
        const auto found = std::ranges::find(project().part_variants, name, &PartVariant::name);
        REQUIRE(found != project().part_variants.end());
        return found->id;
    }
    std::vector<ExportVersion> versions(const std::vector<VariantId>& chosen) const {
        return versions_to_export(project(), chosen, devices);
    }
    std::string alone(const Project& source, const WaveExportOptions& options) {
        ExportControl control;
        const auto path = folder / "alone.wav";
        export_wave(source, {rate, {}, true}, devices, select_wave_destination(path), true, control, {}, {}, options);
        return bytes(path);
    }
    static std::string bytes(const fs::path& path) {
        std::ifstream file(path, std::ios::binary);
        REQUIRE(file);
        return {std::istreambuf_iterator<char>(file), {}};
    }
};
}

TEST_CASE("VARIANT-004 every chosen version is the file its own render would write", "[audio][variants]") {
    Song song;
    CHECK(song_versions(song.project()).empty());
    CHECK_THROWS_AS(song_with_version(song.project(), {}, song.devices), Error);
    const WaveExportOptions options{.dither = true, .tail = WaveTail::trim, .measure = true};
    const auto original = song.alone(song.project(), options);
    song.edit({TrySound{{}, "Vocal Up"}, SetTrackGain{song.voice, 300}});
    const auto up = song.alone(song.project(), options);
    song.edit({TrySound{{}, "Instrumental"}, SetTrackGain{song.voice, min_gain}});
    const auto instrumental = song.alone(song.project(), options);
    REQUIRE((original != up && up != instrumental));

    const auto offered = song_versions(song.project());
    REQUIRE(offered.size() == 3);
    CHECK((offered[0].name == "Original" && offered[1].name == "Vocal Up" && offered[2].name == "Instrumental"));
    CHECK(std::ranges::all_of(offered, &SongVersion::mix));
    const auto chosen = suggested_versions(offered);
    REQUIRE(chosen.size() == 3);

    const auto before = song.session.snapshot();
    ExportControl control;
    std::vector<ExportProgress> steps;
    const auto result = export_versions(song.versions(chosen), {rate, {}, true}, song.devices, song.folder / "Mixes", "Song", control, options,
                                        [&](ExportProgress step) { steps.push_back(step); });
    CHECK(song.session.snapshot().project == before.project);
    REQUIRE(result.files.size() == 3);
    CHECK(result.files[1].file_name == "Song - Vocal Up.wav");
    CHECK(Song::bytes(result.folder / result.files[0].file_name) == original);
    CHECK(Song::bytes(result.folder / result.files[1].file_name) == up);
    CHECK(Song::bytes(result.folder / result.files[2].file_name) == instrumental);
    CHECK(std::distance(fs::directory_iterator(result.folder), {}) == 3); // No staging file stays behind.
    REQUIRE((result.files[1].result.loudness_lufs && result.files[2].result.loudness_lufs));
    CHECK(*result.files[1].result.loudness_lufs > *result.files[2].result.loudness_lufs);

    // Progress goes forward over all of the files and ends complete.
    REQUIRE(steps.size() > 4);
    double last = 0;
    for (const auto& step : steps) {
        if (step.stage != ExportStage::rendering || !step.total_frames) continue;
        const auto at = static_cast<double>(step.completed_frames) / static_cast<double>(step.total_frames);
        CHECK(at >= last - 0.02); // The length of a tail is known only at its end.
        CHECK(at <= 1);
        last = at;
    }
    CHECK(steps.back().stage == ExportStage::finalizing);
    CHECK(steps.back().completed_frames == steps.back().total_frames);
}

TEST_CASE("VARIANT-004 a version changes only what has it", "[commands][variants]") {
    Song song;
    song.edit({TrySound{{}, "Mix 2"}, SetTrackGain{song.voice, 300}});
    song.edit({TrySound{{0}, "Loud master"}, SetMasterGain{200}});
    song.edit({TryVariant{{song.keys}, {}, {}, "No keys"}});
    song.edit({RemoveClip{song.project().tracks[1].clips.front().id}});
    const auto offered = song_versions(song.project());
    REQUIRE(offered.size() == 4);
    CHECK((offered[1].mix && !offered[2].mix && !offered[3].mix));
    CHECK(suggested_versions(offered) == std::vector{VariantId{}, song.named("Mix 2")});

    // Original is the mix. The part without keys keeps playing, because the musician chose it apart from the mix.
    const auto original = song_with_version(song.project(), {}, song.devices);
    CHECK((original.tracks[0].mix.gain == 0 && original.master_gain == 0 && original.tracks[1].clips.empty()));
    const auto mix = song_with_version(song.project(), song.named("Mix 2"), song.devices);
    CHECK((mix.tracks[0].mix.gain == 300 && mix.master_gain == 0));
    const auto master = song_with_version(original, song.named("Loud master"), song.devices);
    CHECK((master.tracks[0].mix.gain == 0 && master.master_gain == 200));
    CHECK_THROWS_AS(song_with_version(song.project(), {99'999}, song.devices), Error);
    CHECK_THROWS_AS(song.versions({VariantId{99'999}}), Error);
    CHECK_THROWS_AS(song.versions({VariantId{}, VariantId{}}), Error);
    const auto listed = song.versions({song.named("Loud master"), VariantId{}});
    CHECK((listed.size() == 2 && listed[0].name == "Original" && listed[1].name == "Loud master"));
    CHECK(song.versions({}).size() == 2);

    // A variant that was put away is still there for whoever asks for it.
    song.edit({SelectSound{{}, {}}, PutAwayVariant{song.named("Mix 2"), true}});
    const auto left = suggested_versions(song_versions(song.project()));
    CHECK(std::ranges::find(left, song.named("Mix 2")) == left.end());

    // With variants of parts alone, Original is what the parts had first.
    Song parts;
    parts.edit({TryVariant{{parts.keys}, {}, {}, "No keys"}});
    parts.edit({RemoveClip{parts.project().tracks[1].clips.front().id}});
    CHECK(song_with_version(parts.project(), {}, parts.devices).tracks[1].clips.size() == 1);
    CHECK(suggested_versions(song_versions(parts.project())).size() == 2);
}

TEST_CASE("VARIANT-004 an export of versions is complete or absent", "[audio][variants]") {
    Song song;
    song.edit({TrySound{{}, "Mix 2"}, SetTrackGain{song.voice, 300}});
    const auto versions = song.versions(suggested_versions(song_versions(song.project())));
    const auto entries = [&] { return std::distance(fs::directory_iterator(song.folder), {}); };
    const auto write = [&](std::span<const ExportVersion> chosen, const char* name, std::optional<TickRange> range = {},
                           const std::function<void(ExportControl&, ExportProgress)>& watch = {}) {
        ExportControl control;
        return export_versions(chosen, {rate, range, true}, song.devices, song.folder / name, "Song", control, {},
                               [&](ExportProgress step) { if (watch) watch(control, step); });
    };
    CHECK_THROWS_AS(write({}, "None"), Error);
    CHECK_THROWS_AS(write(versions, "Late", TickRange{{90'000}, {99'000}}), Error);
    std::size_t second{};
    CHECK_THROWS_AS(write(versions, "Cancelled", {}, [&](ExportControl& control, ExportProgress step) {
        if (step.completed_frames > 20'000 && !second++) control.cancel(); // In the second file.
    }), AudioCancelled);
    CHECK(second > 0);
    CHECK(entries() == 0);
    write(versions, "Taken");
    CHECK_THROWS_AS(write(versions, "Taken"), Error);
    CHECK(entries() == 1);

    const std::vector<std::string> names{"Mix", "mix", "A/B: 1", "", "Mix (2)"};
    const auto files = version_file_names(names, "My Song", AudioFileFormat::flac);
    CHECK(files[0] == "My Song - Mix.flac");
    CHECK(files[1] == "My Song - mix (2).flac");
    CHECK(files[2].find('/') == std::string::npos);
    CHECK(files[3] == "My Song - Version 4.flac");
    CHECK(files[4] == "My Song - Mix (2) (2).flac");
}
