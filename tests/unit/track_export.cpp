// EXPORT-002 (#149, ADR-074): separate files of tracks and groups, before and after their effects.
#include <catch2/catch_test_macros.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/output_name.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>
#include <kj/track_export.hpp>

#include <bit>
#include <cmath>
#include <fstream>
#include <map>
#include <random>

using namespace kj;
namespace fs = std::filesystem;

namespace {
constexpr unsigned rate = 8000;
constexpr Tick second{1920}; // At 120 BPM.
constexpr WaveExportOptions floating{WaveSamples::float32};

struct Folder {
    fs::path path = fs::current_path() / ("track-export-" + std::to_string(std::random_device{}()));
    Folder() { fs::create_directory(path); }
    ~Folder() { fs::remove_all(path); }
    std::size_t entries() const { return static_cast<std::size_t>(std::distance(fs::directory_iterator(path), {})); }
};

// Delays its input by a latency that it reports, so compensation must bring it back in place.
struct Late final : RetainedProcessor {
    static constexpr unsigned frames = 300;
    std::array<StereoLevel, frames> held{};
    std::size_t at{};
    ProcessorTiming activate() override { return {frames, 0}; }
    void reset() noexcept override { held = {}; at = 0; }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept override {
        for (std::size_t i = 0; i < left.size(); ++i) {
            const StereoLevel in{left[i], right[i]};
            left[i] = held[at].left;
            right[i] = held[at].right;
            held[at] = in;
            at = (at + 1) % frames;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {"test.late", 1}; }
};

std::vector<float> tone(std::size_t frames, float level, double step = .3) {
    std::vector<float> samples(frames);
    for (std::size_t i = 0; i < frames; ++i) samples[i] = level * static_cast<float>(std::cos(static_cast<double>(i) * step));
    return samples;
}

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    Folder folder;
    Song() {
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "test.late";
        provider->name = "Late";
        provider->schema = 1;
        provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(); };
        devices.admit_effect(std::move(provider));
    }
    const Project& project() const { return *session.snapshot().project; }
    std::uint64_t edit(Command command) {
        const auto result = session.commit(session.snapshot().revision, std::span(&command, 1));
        return result.created.empty() ? 0 : result.created.front();
    }
    TrackId audio(const char* name, const std::vector<float>& mono, Tick start = {}) {
        edit(AdmitAudioAsset{"Audio", AssetMedia::create(rate, 1, mono)});
        const auto asset = project().assets.back().id;
        const TrackId track{edit(AddTrack{name})};
        edit(AddAudioRegion{track, asset, start, 0, mono.size()});
        return track;
    }
    TrackId notes(const char* name) {
        const TrackId track{edit(AddTrack{name})};
        const ClipId clip{edit(AddClip{track, "Clip", {0}, second})};
        edit(AddNote{clip, {{0}, {960}, 60, 100}});
        edit(AddNote{clip, {{960}, {960}, 67, 100}});
        return track;
    }
    GroupId group(const char* name) { return {edit(AddGroup{name})}; }
    void delay(std::uint64_t channel) {
        const SlotId slot{edit(AddInsert{channel, "kj.delay", 0})};
        edit(SetInsertParameter{channel, slot, "mix", 50.});
        edit(SetInsertParameter{channel, slot, "feedback", 50.});
    }
    TrackExportResult write(const char* name, TrackExportOptions options, std::optional<TickRange> range = {}) {
        ExportControl control;
        return export_tracks(project(), {rate, range, true}, devices, folder.path / name, control, options);
    }
    std::vector<float> mix(WaveExportOptions options = floating) {
        ExportControl control;
        const auto path = folder.path / "mix.wav";
        export_wave(project(), {rate, {}, true}, devices, select_wave_destination(path), true, control, {}, {}, options);
        return samples(path);
    }
    std::vector<float> samples(const fs::path& path) const {
        const auto content = AssetMedia::import(path);
        REQUIRE(content->metadata().channels == 2);
        return {content->samples().begin(), content->samples().end()};
    }
    std::vector<float> samples(const TrackExportResult& result, std::uint64_t channel, bool before = false) const {
        const auto file = std::ranges::find_if(result.plan.files, [&](const auto& item) { return item.channel == channel && item.before == before; });
        REQUIRE(file != result.plan.files.end());
        return samples(result.folder / file->file_name);
    }
};

double largest_difference(const std::vector<float>& a, const std::vector<float>& b) {
    double largest{};
    for (std::size_t i = 0; i < std::max(a.size(), b.size()); ++i)
        largest = std::max(largest, std::abs(double{i < a.size() ? a[i] : 0} - double{i < b.size() ? b[i] : 0}));
    return largest;
}

std::vector<float> sum(const Song& song, const TrackExportResult& result) {
    std::vector<float> total;
    for (const auto& file : result.plan.files) {
        if (file.before) continue;
        const auto part = song.samples(result.folder / file.file_name);
        total.resize(std::max(total.size(), part.size()));
        for (std::size_t i = 0; i < part.size(); ++i) total[i] += part[i];
    }
    return total;
}

std::vector<std::string> names(const TrackExportPlan& plan) {
    std::vector<std::string> result;
    for (const auto& file : plan.files) result.push_back(file.file_name);
    return result;
}
} // namespace

TEST_CASE("Files after effects add up to the mix", "[unit][audio][export]") {
    Song song;
    const auto drums = song.audio("Drums", tone(8000, .4f));
    const auto bass = song.notes("Bass");
    const auto vocal = song.audio("Vocal", tone(6000, .3f, .11), {480});
    const auto reverb = song.group("Reverb"), bus = song.group("Bus");
    song.edit(AddInsert{drums.value, "test.late", 0});
    song.edit(SetTrackPan{drums, -400});
    song.edit(SetTrackGain{bass, -300});
    song.edit(SetAutomation{vocal.value, {}, "gain", {{{0}, 0}, {{1920}, -2400}}});
    song.edit(SetSend{vocal, reverb, -600});
    song.edit(SetSend{drums, reverb, -1200});
    song.delay(reverb.value);
    song.edit(AddInsert{reverb.value, "test.late", 0});
    song.edit(SetOutput{bass, bus});

    const auto plain = song.write("Plain", {floating});
    // The bus only passes its track on, so the track stands for it. The reverb receives sends alone.
    REQUIRE(plain.plan.files.size() == 4);
    CHECK(plain.plan.files.back().channel == reverb.value);
    CHECK(plain.plan.adds_up_to_mix);
    const auto mix = song.mix();
    REQUIRE(mix.size() == 2 * plain.frames);
    CHECK(largest_difference(mix, sum(song, plain)) < 1e-5);

    SECTION("a processed bus stands for its tracks") {
        song.edit(SetGroupGain{bus, -700});
        CHECK_FALSE(plan_track_export(song.project(), {floating}).adds_up_to_mix);
        const auto parts = song.write("Parts", {floating, false, true, {drums.value, vocal.value, reverb.value, bus.value}});
        CHECK(parts.plan.adds_up_to_mix);
        CHECK(largest_difference(song.mix(), sum(song, parts)) < 1e-5);
        CHECK_FALSE(plan_track_export(song.project(), {floating, false, true, {drums.value, bass.value, vocal.value, reverb.value, bus.value}}).adds_up_to_mix);
    }
    SECTION("anything left out or done by the master breaks the sum") {
        CHECK_FALSE(plan_track_export(song.project(), {floating, false, true, {drums.value, bass.value, vocal.value}}).adds_up_to_mix);
        CHECK_FALSE(plan_track_export(song.project(), {floating, true, false}).adds_up_to_mix);
        song.edit(SetMasterGain{-100});
        CHECK_FALSE(plan_track_export(song.project(), {floating}).adds_up_to_mix);
    }
    SECTION("the master changes no file") {
        song.edit(SetMasterGain{-900});
        song.edit(AddInsert{0, "test.late", 0});
        const auto again = song.write("Master", {floating});
        for (const auto id : {drums.value, bass.value, vocal.value, reverb.value})
            CHECK(largest_difference(song.samples(plain, id), song.samples(again, id)) == 0);
    }
}

TEST_CASE("Groups fed by several sends add up to the mix", "[unit][audio][export]") {
    Song song;
    const auto vocal = song.audio("Vocal", tone(6000, .3f));
    const auto reverb = song.group("Reverb"), echo = song.group("Echo"), idle = song.group("Idle");
    song.edit(SetTrackGain{vocal, -900});
    song.edit(AddSend{vocal, reverb, -600, false});
    song.edit(AddSend{vocal, echo, -300, true});
    const SendId off{song.edit(AddSend{vocal, idle, 0, false})};
    song.edit(SetSendEnabled{off, false});
    song.edit(AddInsert{echo.value, "test.late", 0});
    CHECK(default_export_channels(song.project()) == std::vector<std::uint64_t>{vocal.value, reverb.value, echo.value});
    const auto result = song.write("Sends", {.wave = floating});
    CHECK(result.plan.files.size() == 3);
    CHECK(largest_difference(sum(song, result), song.mix()) < 1e-5);
}

TEST_CASE("A file before effects holds the source itself", "[unit][audio][export]") {
    Song song;
    const auto source = tone(8000, .4f);
    const auto drums = song.audio("Drums", source);
    const auto keys = song.notes("Keys");
    const auto first = song.write("First", {floating, true, true});
    const auto dry = song.samples(first, drums.value, true), dry_keys = song.samples(first, keys.value, true);
    bool same = true;
    for (std::size_t i = 0; i < source.size(); ++i)
        same = same && std::abs(dry[2 * i] - source[i]) < 1e-6f && std::abs(dry[2 * i + 1] - source[i]) < 1e-6f;
    CHECK(same);

    for (const auto id : {drums.value, keys.value}) {
        song.edit(AddInsert{id, "test.late", 0});
        song.delay(id);
    }
    song.edit(SetTrackGain{drums, silent_gain});
    song.edit(SetTrackGain{keys, silent_gain});
    song.edit(SetTrackPan{keys, 1000});
    // Alone and together with the files after effects, which make the set longer.
    for (const bool after : {false, true}) {
        const auto second_set = song.write(after ? "Both" : "Before", {floating, true, after});
        CHECK(largest_difference(dry, song.samples(second_set, drums.value, true)) == 0);
        CHECK(largest_difference(dry_keys, song.samples(second_set, keys.value, true)) == 0);
        if (!after) CHECK(second_set.frames == first.frames);
        for (const auto& file : second_set.plan.files) CHECK(song.samples(second_set.folder / file.file_name).size() == 2 * second_set.frames);
    }
}

TEST_CASE("Plug-in delay moves no file", "[unit][audio][export]") {
    Song song;
    const auto drums = song.audio("Drums", tone(8000, .4f)), other = song.audio("Other", tone(8000, .2f));
    song.edit(SetTrackPan{drums, 0});
    const auto plain = song.write("Plain", {floating});
    song.edit(AddInsert{drums.value, "test.late", 0});
    song.edit(AddInsert{drums.value, "test.late", 0});
    const auto late = song.write("Late", {floating});
    CHECK(largest_difference(song.samples(plain, drums.value), song.samples(late, drums.value)) == 0);
    CHECK(largest_difference(song.samples(plain, other.value), song.samples(late, other.value)) == 0);
    // Also from the middle of the arrangement.
    const TickRange range{{960}, second};
    const auto part = song.write("Part", {floating, true, true}, range);
    REQUIRE(part.frames == 4000);
    const auto whole = song.samples(late, drums.value), middle = song.samples(part, drums.value);
    CHECK(largest_difference({whole.begin() + 8000, whole.begin() + 16'000}, middle) == 0);
}

TEST_CASE("Muted and empty tracks are left out and solo is ignored", "[unit][audio][export]") {
    Song song;
    const auto drums = song.audio("Drums", tone(8000, .4f)), bass = song.audio("Bass", tone(8000, .3f)),
               muted = song.audio("Muted", tone(8000, .3f));
    const TrackId empty{song.edit(AddTrack{"Empty"})};
    const auto space = song.group("Space");
    song.edit(SetSend{muted, space, 0});
    const auto open = song.write("Open", {floating});
    song.edit(SetTrackMute{muted, true});
    song.edit(SetTrackSolo{bass, true});
    const auto result = song.write("Solo", {floating, true, true});
    REQUIRE(result.plan.files.size() == 4);
    CHECK(result.plan.adds_up_to_mix);
    CHECK(largest_difference(song.samples(open, drums.value), song.samples(result, drums.value)) == 0);
    std::map<std::uint64_t, std::string> skipped;
    for (const auto& skip : result.plan.skipped) skipped[skip.channel] = skip.reason;
    CHECK(skipped == std::map<std::uint64_t, std::string>{{muted.value, "muted"}, {empty.value, "empty"}, {space.value, "empty"}});
    CHECK_THROWS_AS(song.write("None", {floating, false, true, {muted.value, empty.value}}), Error);
    CHECK_THROWS_AS(song.write("None", {floating, false, true, {999}}), Error);
    CHECK_THROWS_AS(song.write("None", {floating, false, true, {bass.value, bass.value}}), Error);
    CHECK_THROWS_AS(song.write("None", {floating, false, false}), Error);
    song.edit(SetOutput{bass, space});
    // A group has no source of its own to give.
    CHECK_THROWS_AS(song.write("None", {floating, true, false, {space.value}}), Error);
    CHECK(song.folder.entries() == 2);
}

TEST_CASE("Every file has its own storable name", "[unit][audio][export]") {
    Song song;
    for (const auto* name : {"Bass", "bass", "Kick / Snare: \"A\"?", "CON", "...", "Perché no. "}) song.audio(name, tone(800, .2f));
    std::string letters;
    while (letters.size() < 120) letters += "è";
    song.audio(letters.c_str(), tone(800, .2f));
    const auto result = song.write("Names", {{}, true, true});
    CHECK(result.plan.files.size() == 14);
    const auto list = names(result.plan);
    CHECK(list[0] == "01 Bass (pre FX).wav");
    CHECK(list[1] == "01 Bass (post FX).wav");
    CHECK(list[2] == "02 bass (pre FX).wav");
    CHECK(list[4] == "03 Kick - Snare- -A-- (pre FX).wav");
    CHECK(list[6] == "04 CON (pre FX).wav");
    CHECK(list[8] == "05 (pre FX).wav");
    CHECK(list[10] == "06 Perché no (pre FX).wav");
    for (const auto& name : list) CHECK(output_file_name(name, ".wav") == name);
    CHECK(std::distance(fs::directory_iterator(result.folder), {}) == 14);
    // The number is the place in the project, whatever is chosen.
    CHECK(names(plan_track_export(song.project(), {{}, false, true, {song.project().tracks[3].id.value}})) == std::vector<std::string>{"04 CON (post FX).wav"});
    CHECK(file_name_part("a\nb", 10) == "a-b");
    CHECK(file_name_part("èèè", 3) == "è");
}

TEST_CASE("A set of tracks appears complete or not at all", "[unit][audio][export]") {
    Song song;
    song.audio("Drums", tone(8000, .4f));
    song.audio("Bass", tone(8000, .4f));
    for (const auto stage : {ExportStage::preparing, ExportStage::rendering, ExportStage::finalizing}) {
        ExportControl control;
        CHECK_THROWS_AS(export_tracks(song.project(), {rate, {}, true}, song.devices, song.folder.path / "Set", control, {},
            [&](ExportProgress progress) { if (progress.stage == stage) control.cancel(); }), AudioCancelled);
        CHECK(song.folder.entries() == 0);
    }
    // An existing folder or file is never joined or replaced, also when it appears during the render.
    fs::create_directory(song.folder.path / "Set");
    CHECK_THROWS_AS(song.write("Set", {}), Error);
    CHECK(fs::is_empty(song.folder.path / "Set"));
    CHECK(available_folder(song.folder.path, "Set") == song.folder.path / "Set 2");
    ExportControl control;
    CHECK_THROWS_AS(export_tracks(song.project(), {rate, {}, true}, song.devices, song.folder.path / "Late", control, {},
        [&](ExportProgress progress) { if (progress.stage == ExportStage::finalizing) std::ofstream(song.folder.path / "Late") << "mine"; }), Error);
    CHECK(fs::is_regular_file(song.folder.path / "Late"));
    CHECK(song.folder.entries() == 2);
    for (const auto* name : {"Song.kj", "Song.kj-assets", "."}) CHECK_THROWS_AS(song.write(name, {}), Error);
}

TEST_CASE("The longest file sets the length of a trimmed set", "[unit][audio][export]") {
    Song song;
    auto brief = tone(24'000, .5f);
    std::fill(brief.begin() + 4000, brief.end(), 0.0f);
    const auto drums = song.audio("Drums", brief);
    song.audio("Bass", tone(12'000, .5f));
    const auto hold = rate * wave_trim_hold_ms / 1000;
    const TrackExportOptions options{{.samples = WaveSamples::float32, .tail = WaveTail::trim}};
    const auto dry = song.write("Dry", options);
    CHECK(dry.frames == 12'000 + hold);
    CHECK(dry.trimmed_frames == 12'000 - hold);
    song.delay(drums.value);
    const auto wet = song.write("Wet", options);
    for (const auto& file : wet.plan.files) CHECK(song.samples(wet.folder / file.file_name).size() == 2 * wet.frames);
    CHECK(song.write("Cut", {{.tail = WaveTail::cut}}, TickRange{{0}, second}).frames == 8000);
}

TEST_CASE("Dither of separate files does not add up as one signal", "[unit][audio][export]") {
    Song song;
    const auto quiet = std::vector<float>(8000, 0.0f);
    const auto a = song.audio("A", quiet), b = song.audio("B", quiet);
    const auto first = song.write("First", {{.dither = true}}), again = song.write("Again", {{.dither = true}});
    CHECK(song.samples(first, a.value) == song.samples(again, a.value));
    CHECK(song.samples(first, a.value) != song.samples(first, b.value));
    CHECK(first.plan.files.front().peak == 0);
}

TEST_CASE("Loud sources are counted as clipped in integer files only", "[unit][audio][export]") {
    Song song;
    const auto track = song.audio("Loud", tone(8000, .9f));
    const auto region = song.project().tracks.front().regions.front().id;
    song.edit(SetRegionProperties{region, 600, false, false, 0});
    song.edit(SetTrackGain{track, -1200});
    const auto integer = song.write("Integer", {{}, true, true}), exact = song.write("Float", {floating, true, true});
    CHECK(integer.plan.files.front().peak > 1);
    CHECK(integer.plan.files.back().peak < 1);
    CHECK(integer.clipped_samples() > 0);
    CHECK(exact.clipped_samples() == 0);
}
