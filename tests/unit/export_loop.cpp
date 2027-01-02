// HEADLESS-001 step 2 stage 3 (ADR-156): seamless loop export, WAV loop points and steady-state checks.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/session.hpp>
#include <kj/track_export.hpp>
#include <kj/version_export.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

using namespace kj;
namespace fs = std::filesystem;

namespace {
constexpr unsigned base_rate = 8000;

struct WavData {
    unsigned channels{}, rate{}, bits{}, tag{};
    std::vector<unsigned char> data;
    std::uint32_t loop_count{}, loop_type{}, loop_start{}, loop_end{};
    bool has_smpl{};

    explicit WavData(const fs::path& path) {
        std::ifstream input(path, std::ios::binary);
        REQUIRE(input);
        std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(input), {}};
        REQUIRE(bytes.size() >= 12);
        const auto little = [&](std::size_t at, unsigned width) {
            std::uint32_t value{};
            for (unsigned i = 0; i < width; ++i) value |= std::uint32_t{bytes.at(at + i)} << (8 * i);
            return value;
        };
        std::size_t at = 12;
        while (at + 8 <= bytes.size()) {
            const std::string id(reinterpret_cast<const char*>(bytes.data() + at), 4);
            const auto size = little(at + 4, 4);
            const auto body = at + 8;
            REQUIRE(body + size <= bytes.size());
            if (id == "fmt ") {
                tag = little(body, 2);
                channels = little(body + 2, 2);
                rate = little(body + 4, 4);
                bits = little(body + 14, 2);
            } else if (id == "data") {
                data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(body),
                            bytes.begin() + static_cast<std::ptrdiff_t>(body + size));
            } else if (id == "smpl") {
                has_smpl = true;
                loop_count = little(body + 28, 4);
                loop_type = little(body + 40, 4);
                loop_start = little(body + 44, 4);
                loop_end = little(body + 48, 4);
            }
            at = body + size + (size & 1u);
        }
        REQUIRE(!data.empty());
    }
};

std::vector<float> tone(std::size_t frames, double frequency = 0.07) {
    std::vector<float> samples(frames);
    for (std::size_t i = 0; i < frames; ++i)
        samples[i] = .28f * static_cast<float>(std::sin(static_cast<double>(i) * frequency)) +
                     .14f * static_cast<float>(std::cos(static_cast<double>(i) * frequency * 0.37));
    return samples;
}

struct Song {
    DeviceCatalog devices = make_application_devices();
    unsigned rate_hz;
    unsigned tempo;
    Session session;
    fs::path folder;

    explicit Song(unsigned sample_rate = base_rate, unsigned milli_bpm = 120'000)
        : rate_hz(sample_rate), tempo(milli_bpm), session(Project{"Song", milli_bpm, 1, {}}, devices),
          folder(fs::temp_directory_path() / ("kj-loop-" + std::to_string(std::random_device{}()))) {
        fs::create_directory(folder);
    }
    ~Song() {
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }
    std::uint64_t edit(Command command) {
        const auto result = session.commit(session.snapshot().revision, std::span(&command, 1));
        return result.created.empty() ? 0 : result.created.front();
    }
    const Project& project() const { return *session.snapshot().project; }
    AudioAssetId asset(const std::vector<float>& samples) {
        edit(AdmitAudioAsset{"Loop source", AssetMedia::create(rate_hz, 1, samples)});
        return project().assets.back().id;
    }
    TrackId audio_track(AudioAssetId source, std::uint64_t frames, const std::vector<Tick>& starts) {
        const TrackId track{edit(AddTrack{"Audio"})};
        for (const auto start : starts) edit(AddAudioRegion{track, source, start, 0, frames});
        return track;
    }
    void marker(Tick start, Tick length) { edit(AddMarker{"Loop", start, length}); }
    SlotId reverb(TrackId track) {
        const SlotId slot{edit(AddInsert{track.value, "kj.reverb", 0})};
        edit(SetInsertParameter{track.value, slot, "mix", 30.});
        edit(SetInsertParameter{track.value, slot, "decay", 60.});
        edit(SetInsertParameter{track.value, slot, "damping", 45.});
        return slot;
    }
    SlotId delay(TrackId track) {
        const SlotId slot{edit(AddInsert{track.value, "kj.delay", 0})};
        edit(SetInsertParameter{track.value, slot, "mix", 50.});
        edit(SetInsertParameter{track.value, slot, "feedback", 50.});
        edit(SetInsertParameter{track.value, slot, "sync", std::int32_t{3}});
        return slot;
    }
    SlotId compressor(TrackId track, TrackId key) {
        const SlotId slot{edit(AddInsert{track.value, "kj.compressor", 0})};
        edit(SetInsertParameter{track.value, slot, "ratio", 16.});
        edit(SetInsertParameter{track.value, slot, "attack", .5});
        edit(SetInsertParameter{track.value, slot, "release", 40.});
        edit(SetInsertParameter{track.value, slot, "threshold", -30.});
        edit(SetInsertParameter{track.value, slot, "auto-release", false});
        edit(SetInsertKey{track.value, slot, {key.value, false}});
        return slot;
    }
    WaveExportResult render(const char* name, WaveExportOptions options, std::optional<TickRange> range = {}) {
        ExportControl control;
        return export_wave(project(), {rate_hz, range, true}, devices, select_wave_destination(folder / name),
                           true, control, {}, {}, options);
    }
};

std::vector<Tick> passes(Tick loop_ticks, std::size_t count) {
    std::vector<Tick> starts;
    for (std::size_t i = 0; i < count; ++i) starts.push_back({static_cast<std::int64_t>(i) * loop_ticks.value});
    return starts;
}

std::uint64_t frame_length(unsigned rate, unsigned tempo, std::int64_t ticks) {
    const std::array<TempoPoint, 1> points{TempoPoint{TempoPointId{1}, Tick{0}, tempo, false}};
    const TempoIndex clock(points, rate);
    return clock.frame(Tick{ticks}).value;
}

void compare_loop_to_manual(Song& loop_song, Song& manual_song, std::int64_t loop_ticks, std::uint64_t loop_frames,
                            std::int64_t manual_start_tick, double tolerance = 0.0) {
    const auto loop_result = loop_song.render("loop.wav", {.samples = WaveSamples::float32, .loop = true}, TickRange{{0}, {loop_ticks}});
    const auto manual_result = manual_song.render("manual.wav",
        {.samples = WaveSamples::float32, .tail = WaveTail::cut},
        TickRange{{manual_start_tick}, {manual_start_tick + loop_ticks}});
    CHECK(loop_result.loop_frames == loop_frames);
    CHECK(loop_result.frames == loop_frames);
    CHECK(manual_result.frames == loop_frames);
    const WavData loop_file(loop_song.folder / "loop.wav");
    const WavData manual_file(manual_song.folder / "manual.wav");
    REQUIRE(loop_file.data.size() == manual_file.data.size());
    if (tolerance == 0.0) {
        CHECK(loop_file.data == manual_file.data);
    } else {
        double largest{};
        const auto floats = [](const std::vector<unsigned char>& bytes) {
            REQUIRE(bytes.size() % sizeof(float) == 0);
            std::vector<float> result(bytes.size() / sizeof(float));
            std::memcpy(result.data(), bytes.data(), bytes.size());
            return result;
        };
        const auto a = floats(loop_file.data), b = floats(manual_file.data);
        for (std::size_t i = 0; i < a.size(); ++i) largest = std::max(largest, std::abs(static_cast<double>(a[i]) - b[i]));
        INFO("largest difference " << largest);
        CHECK(largest <= tolerance);
    }
}

const std::uint64_t loop_frames = frame_length(base_rate, 120'000, 3840);
const std::int64_t loop_ticks = 3840;
constexpr std::size_t history_passes = 6; // loop_frames = 16000; 10 s pre-roll = 5 passes, plus the written one.
}

TEST_CASE("Dry loop writes WAV loop points and equals the steady manual pass", "[unit][audio][export][loop]") {
    const auto starts = passes({loop_ticks}, history_passes);
    Song loop_song, manual_song;
    const auto source = tone(loop_frames);
    const auto loop_asset = loop_song.asset(source), manual_asset = manual_song.asset(source);
    loop_song.audio_track(loop_asset, loop_frames, {Tick{0}});
    loop_song.marker({0}, {loop_ticks});
    manual_song.audio_track(manual_asset, loop_frames, starts);
    const auto result = loop_song.render("loop.wav", {.samples = WaveSamples::pcm16, .loop = true}, TickRange{{0}, {loop_ticks}});
    CHECK(result.loop_frames == loop_frames);
    CHECK(result.loop_boundary_step >= 0.0);
    CHECK(result.loop_pass_difference == 0.0);
    CHECK(result.loop_warnings.empty());
    const WavData file(loop_song.folder / "loop.wav");
    CHECK(file.tag == 1);
    CHECK(file.channels == 2);
    CHECK(file.bits == 16);
    CHECK(file.data.size() == loop_frames * 2 * 2);
    REQUIRE(file.has_smpl);
    CHECK(file.loop_count == 1);
    CHECK(file.loop_type == 0);
    CHECK(file.loop_start == 0);
    CHECK(file.loop_end == loop_frames - 1);
    const auto imported = AssetMedia::import(loop_song.folder / "loop.wav");
    CHECK(imported->metadata().frames == loop_frames);
    compare_loop_to_manual(loop_song, manual_song, loop_ticks, loop_frames, static_cast<std::int64_t>(history_passes - 1) * loop_ticks);
}

TEST_CASE("Mono loop folds and keeps one channel with loop points", "[unit][audio][export][loop]") {
    Song song;
    const auto source = song.asset(tone(loop_frames));
    song.audio_track(source, loop_frames, {Tick{0}});
    const auto result = song.render("mono.wav", {.samples = WaveSamples::pcm24, .mono = true, .loop = true}, TickRange{{0}, {loop_ticks}});
    CHECK(result.channels == 1);
    CHECK(result.loop_frames == loop_frames);
    const WavData file(song.folder / "mono.wav");
    CHECK(file.channels == 1);
    CHECK(file.bits == 24);
    CHECK(file.data.size() == loop_frames * 3);
    REQUIRE(file.has_smpl);
    CHECK(file.loop_start == 0);
    CHECK(file.loop_end == loop_frames - 1);
}

TEST_CASE("Reverb, synced delay and sidechain loops equal the steady manual pass", "[unit][audio][export][loop]") {
    SECTION("reverb") {
        Song loop_song, manual_song;
        const auto source = tone(loop_frames);
        const auto l = loop_song.audio_track(loop_song.asset(source), loop_frames, {Tick{0}});
        loop_song.reverb(l);
        const auto m = manual_song.audio_track(manual_song.asset(source), loop_frames, passes({loop_ticks}, history_passes));
        manual_song.reverb(m);
        compare_loop_to_manual(loop_song, manual_song, loop_ticks, loop_frames, static_cast<std::int64_t>(history_passes - 1) * loop_ticks, 1e-5);
    }
    SECTION("synced delay") {
        Song loop_song, manual_song;
        const auto source = tone(loop_frames, 0.11);
        const auto l = loop_song.audio_track(loop_song.asset(source), loop_frames, {Tick{0}});
        loop_song.delay(l);
        const auto m = manual_song.audio_track(manual_song.asset(source), loop_frames, passes({loop_ticks}, history_passes));
        manual_song.delay(m);
        compare_loop_to_manual(loop_song, manual_song, loop_ticks, loop_frames, static_cast<std::int64_t>(history_passes - 1) * loop_ticks, 1e-5);
    }
    SECTION("sidechain") {
        const auto starts_loop = std::vector<Tick>{Tick{0}};
        const auto starts_manual = passes({loop_ticks}, history_passes);
        Song loop_song, manual_song;
        const auto key_source = tone(loop_frames, 0.05), pad_source = tone(loop_frames, 0.13);
        const auto lk = loop_song.asset(key_source), lp = loop_song.asset(pad_source);
        const auto key_loop = loop_song.audio_track(lk, loop_frames, starts_loop);
        const auto pad_loop = loop_song.audio_track(lp, loop_frames, starts_loop);
        loop_song.compressor(pad_loop, key_loop);
        const auto mk = manual_song.asset(key_source), mp = manual_song.asset(pad_source);
        const auto key_manual = manual_song.audio_track(mk, loop_frames, starts_manual);
        const auto pad_manual = manual_song.audio_track(mp, loop_frames, starts_manual);
        manual_song.compressor(pad_manual, key_manual);
        compare_loop_to_manual(loop_song, manual_song, loop_ticks, loop_frames, static_cast<std::int64_t>(history_passes - 1) * loop_ticks, 1e-5);
    }
}

TEST_CASE("A loop longer than ten seconds renders and matches the steady pass", "[unit][audio][export][loop]") {
    constexpr std::int64_t long_ticks = 23040; // 12 s at 120 BPM.
    const auto long_frames = frame_length(base_rate, 120'000, long_ticks);
    REQUIRE(long_frames == 96'000);
    Song loop_song, manual_song;
    const auto source = tone(long_frames, 0.03);
    loop_song.audio_track(loop_song.asset(source), long_frames, {Tick{0}});
    manual_song.audio_track(manual_song.asset(source), long_frames, passes({long_ticks}, 2));
    compare_loop_to_manual(loop_song, manual_song, long_ticks, long_frames, long_ticks);
}

TEST_CASE("44.1 kHz loop at an odd tempo keeps exact frames and matches the steady pass", "[unit][audio][export][loop]") {
    constexpr unsigned odd_rate = 44'100, odd_tempo = 105'000;
    constexpr std::int64_t odd_ticks = 7680; // 8 beats at 105 BPM.
    const auto odd_frames = frame_length(odd_rate, odd_tempo, odd_ticks);
    REQUIRE(odd_frames == 201'600);
    Song loop_song(odd_rate, odd_tempo), manual_song(odd_rate, odd_tempo);
    const auto source = tone(odd_frames, 0.021);
    loop_song.audio_track(loop_song.asset(source), odd_frames, {Tick{0}});
    manual_song.audio_track(manual_song.asset(source), odd_frames, passes({odd_ticks}, 4));
    const auto result = loop_song.render("loop.wav", {.samples = WaveSamples::float32, .loop = true}, TickRange{{0}, {odd_ticks}});
    CHECK(result.frames == odd_frames);
    CHECK(result.loop_frames == odd_frames);
    CHECK(result.loop_warnings.empty());
    const auto manual = manual_song.render("manual.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut},
                                           TickRange{{3 * odd_ticks}, {4 * odd_ticks}});
    CHECK(manual.frames == odd_frames);
    const WavData a(loop_song.folder / "loop.wav"), b(manual_song.folder / "manual.wav");
    CHECK(a.data == b.data);
}

TEST_CASE("Free modulation is reported as a loop warning", "[unit][audio][export][loop]") {
    Song song;
    const TrackId track{static_cast<std::uint64_t>(song.edit(AddTrack{"Lead"}))};
    song.edit(AssignInstrument{track, "kj.wave-synth"});
    song.edit(SetDeviceParameter{track, "osc1-free", false});
    song.edit(SetDeviceParameter{track, "lfo1-scope", std::int32_t{1}});
    song.edit(SetDeviceParameter{track, "lfo1-rate", 0.7});
    song.edit(SetDeviceParameter{track, "mod1-source", std::int32_t{3}});
    song.edit(SetDeviceParameter{track, "mod1-target", std::int32_t{14}});
    song.edit(SetDeviceParameter{track, "mod1-amount", 50.0});
    const ClipId clip{song.edit(AddClip{track, "Loop", {0}, {1920}})};
    song.edit(AddNote{clip, {{0}, {240}, 60, 100}});
    song.edit(AddNote{clip, {{480}, {240}, 67, 100}});
    const auto result = song.render("free.wav", {.samples = WaveSamples::float32, .loop = true}, TickRange{{0}, {1920}});
    CHECK(result.loop_pass_difference > 1e-5);
    REQUIRE_FALSE(result.loop_warnings.empty());
    bool mentions_free{};
    for (const auto& warning : result.loop_warnings)
        mentions_free = mentions_free || warning.find("free-running") != std::string::npos;
    CHECK(mentions_free);
}

TEST_CASE("Loop requests validate their range, format and collection rules", "[unit][audio][export][loop]") {
    Song song;
    const auto source = song.asset(tone(loop_frames));
    song.audio_track(source, loop_frames, {Tick{0}});
    const auto range = TickRange{{0}, {loop_ticks}};
    CHECK_THROWS_WITH(song.render("none.wav", {.loop = true}), Catch::Matchers::ContainsSubstring("range or section"));
    CHECK_THROWS_AS(song.render("flac.flac", {.format = AudioFileFormat::flac, .loop = true}, range), Error);
    CHECK_THROWS_AS(song.render("trim.wav", {.tail = WaveTail::trim, .loop = true}, range), Error);
    CHECK_THROWS_AS(validate_wave_options({.loop = true}, false), Error);
    CHECK_THROWS_AS(plan_track_export(song.project(), TrackExportOptions{.wave = {.loop = true}}), Error);
    ExportControl control;
    CHECK_THROWS_AS(export_versions({}, {base_rate, std::nullopt, true}, song.devices, song.folder / "versions",
                                    "Song", control, {.loop = true}), Error);
    CHECK_FALSE(fs::exists(song.folder / "versions"));
    // A loop with a target still owns exactly the range length.
    const auto targeted = song.render("target.wav", {.samples = WaveSamples::float32, .target_lufs = -20.0, .loop = true}, range);
    CHECK(targeted.frames == loop_frames);
    CHECK(targeted.loop_frames == loop_frames);
    CHECK(targeted.loop_boundary_step >= 0.0);
    CHECK(targeted.loop_pass_difference == 0.0);
}

TEST_CASE("Long clips and pattern placements repeat the events inside the loop window", "[unit][audio][export][loop]") {
    const auto lead = [](Song& song) {
        const TrackId track{static_cast<std::uint64_t>(song.edit(AddTrack{"Lead"}))};
        song.edit(AssignInstrument{track, "kj.wave-synth"});
        song.edit(SetDeviceParameter{track, "osc1-free", false});
        return track;
    };
    SECTION("long clip") {
        const auto write = [&](Song& song, int cycles) {
            const auto track = lead(song);
            const ClipId clip{song.edit(AddClip{track, "Line", {0}, {cycles * loop_ticks + 1920}})};
            for (int cycle = 0; cycle < cycles; ++cycle) {
                const auto origin = cycle * loop_ticks;
                song.edit(AddNote{clip, {{origin}, {240}, 60, 100}});
                song.edit(AddNote{clip, {{origin + loop_ticks - 960}, {1920}, 67, 100}});
            }
        };
        Song loop_song, manual_song;
        write(loop_song, 3);
        write(manual_song, 7);
        const auto loop_result = loop_song.render("clip-loop.wav", {.samples = WaveSamples::float32, .loop = true},
                                                  TickRange{{loop_ticks}, {2 * loop_ticks}});
        const auto manual_result = manual_song.render("clip-manual.wav",
            {.samples = WaveSamples::float32, .tail = WaveTail::cut},
            TickRange{{5 * loop_ticks}, {6 * loop_ticks}});
        CHECK(loop_result.frames == loop_frames);
        CHECK(loop_result.loop_warnings.empty());
        CHECK(manual_result.frames == loop_frames);
        const WavData a(loop_song.folder / "clip-loop.wav"), b(manual_song.folder / "clip-manual.wav");
        CHECK(a.data == b.data);
    }
    SECTION("pattern placement") {
        Song pattern_song, clip_song;
        const auto pattern_track = lead(pattern_song);
        const auto clip_track = lead(clip_song);
        const PatternId pattern{static_cast<std::uint64_t>(pattern_song.edit(AddPattern{"Loop", {loop_ticks}}))};
        Command lane_command = AddPatternLane{pattern, pattern_track, "Lane"};
        const auto lane = pattern_song.session.commit(pattern_song.session.snapshot().revision, std::span(&lane_command, 1));
        const auto source = lane.created_sources.front();
        pattern_song.edit(AddSourceNote{source, {{0}, {240}, 60, 100}});
        pattern_song.edit(AddSourceNote{source, {{1920}, {240}, 67, 100}});
        pattern_song.edit(PlacePattern{pattern, {0}});
        const ClipId clip{clip_song.edit(AddClip{clip_track, "Loop", {0}, {loop_ticks}})};
        clip_song.edit(AddNote{clip, {{0}, {240}, 60, 100}});
        clip_song.edit(AddNote{clip, {{1920}, {240}, 67, 100}});
        const auto pattern_result = pattern_song.render("pattern.wav", {.samples = WaveSamples::float32, .loop = true},
                                                        TickRange{{0}, {loop_ticks}});
        const auto clip_result = clip_song.render("clip.wav", {.samples = WaveSamples::float32, .loop = true},
                                                  TickRange{{0}, {loop_ticks}});
        CHECK(pattern_result.loop_warnings.empty());
        CHECK(clip_result.loop_warnings.empty());
        const WavData a(pattern_song.folder / "pattern.wav"), b(clip_song.folder / "clip.wav");
        CHECK(a.data == b.data);
    }
}
