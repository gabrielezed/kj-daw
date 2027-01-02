// HEADLESS-001 step 2 (ADR-156): mono fold-down, loudness and peak targets, and shared format support.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/mp3_gapless.hpp>
#include <kj/session.hpp>
#include <kj/song_versions.hpp>
#include <kj/track_export.hpp>
#include <kj/version_export.hpp>
#include <kj/wave_export.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <string>
#include <vector>

using namespace kj;
using Catch::Matchers::WithinAbs;
namespace fs = std::filesystem;

namespace {
constexpr unsigned rate = 8000;
constexpr Tick second{1920}; // At 120 BPM.

struct WavFile {
    std::vector<unsigned char> bytes;
    unsigned channels{}, sample_rate{}, tag{}, bits{}, width{};
    std::size_t data_offset{}, data_size{};

    explicit WavFile(const fs::path& path) {
        std::ifstream input(path, std::ios::binary);
        REQUIRE(input);
        bytes.assign(std::istreambuf_iterator<char>(input), {});
        REQUIRE(bytes.size() >= 44);
        REQUIRE(std::memcmp(bytes.data(), "RIFF", 4) == 0);
        REQUIRE(std::memcmp(bytes.data() + 8, "WAVE", 4) == 0);
        std::size_t at = 12;
        while (at + 8 <= bytes.size()) {
            const auto id = std::string(reinterpret_cast<const char*>(bytes.data() + at), 4);
            const auto size = little(at + 4, 4);
            if (id == "fmt ") {
                tag = little(at + 8, 2);
                channels = little(at + 10, 2);
                sample_rate = little(at + 12, 4);
                width = little(at + 8 + 14, 2) / 8;
                bits = width * 8;
            } else if (id == "data") {
                data_offset = at + 8;
                data_size = size;
            }
            at += 8 + size + (size & 1u);
        }
        REQUIRE(width != 0);
    }

    std::uint32_t little(std::size_t at, unsigned count) const {
        std::uint32_t value{};
        for (unsigned i = 0; i < count; ++i) value |= std::uint32_t{bytes.at(at + i)} << (8 * i);
        return value;
    }
    std::size_t frames() const { return data_size / (channels * width); }
    double sample(std::size_t frame, unsigned channel = 0) const {
        const auto at = data_offset + (frame * channels + channel) * width;
        if (tag == 3 && width == 4) return std::bit_cast<float>(little(at, 4));
        if (width == 2) return static_cast<double>(static_cast<std::int16_t>(little(at, 2)));
        std::uint32_t word = little(at, 3);
        if (word & 0x800000u) word |= 0xff000000u;
        return static_cast<double>(static_cast<std::int32_t>(word));
    }
};

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    unsigned rate;
    fs::path folder;

    explicit Song(unsigned sample_rate = 8000)
        : rate(sample_rate),
          folder(fs::temp_directory_path() / ("kj-delivery-" + std::to_string(std::random_device{}()))) {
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
    TrackId add_audio(const std::vector<float>& interleaved, unsigned channels) {
        edit(AdmitAudioAsset{"Audio", AssetMedia::create(rate, channels, interleaved)});
        const auto asset = project().assets.back().id;
        const TrackId track{edit(AddTrack{"Track"})};
        edit(AddAudioRegion{track, asset, {}, 0, interleaved.size() / channels});
        return track;
    }
    WaveExportResult render(const char* name, WaveExportOptions options, std::optional<TickRange> range = {}) {
        ExportControl control;
        return export_wave(project(), {rate, range, true}, devices, select_wave_destination(folder / name), true,
                           control, {}, {}, options);
    }
    std::size_t files() const {
        return static_cast<std::size_t>(std::distance(fs::directory_iterator(folder), {}));
    }
};

std::vector<float> stereo(uint64_t frames, float left, float right, double step = 0.15) {
    std::vector<float> samples(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        samples[2 * i] = left * static_cast<float>(std::sin(static_cast<double>(i) * step));
        samples[2 * i + 1] = right * static_cast<float>(std::cos(static_cast<double>(i) * step * 0.71 + 0.3));
    }
    return samples;
}
std::vector<float> stereo_equal(uint64_t frames, float level, double step = 0.15) {
    std::vector<float> samples(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto value = level * static_cast<float>(std::sin(static_cast<double>(i) * step));
        samples[2 * i] = value;
        samples[2 * i + 1] = value;
    }
    return samples;
}
std::vector<float> stereo_out_of_phase(uint64_t frames, float level) {
    std::vector<float> samples(frames * 2);
    for (std::size_t i = 0; i < frames; ++i) {
        const auto value = level * static_cast<float>(std::sin(static_cast<double>(i) * 0.15));
        samples[2 * i] = value;
        samples[2 * i + 1] = -value;
    }
    return samples;
}

}

TEST_CASE("Mono folds left and right by their average without changing an in-phase source", "[unit][audio][export][delivery]") {
    const auto range = TickRange{{0}, {3840}};
    {
        Song song;
        song.add_audio(stereo(16000, .45f, .25f), 2);
        const auto stereo_result = song.render("stereo.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut, .measure = true}, range);
        const auto mono_result = song.render("mono.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut, .measure = true, .mono = true}, range);
        CHECK(stereo_result.channels == 2);
        CHECK(mono_result.channels == 1);
        CHECK(mono_result.frames == stereo_result.frames);
        const WavFile stereo_file(song.folder / "stereo.wav"), mono_file(song.folder / "mono.wav");
        REQUIRE(stereo_file.channels == 2);
        REQUIRE(mono_file.channels == 1);
        REQUIRE(mono_file.frames() == stereo_file.frames());
        double largest{};
        for (std::size_t i = 0; i < stereo_file.frames(); ++i) {
            const auto expected = .5 * (stereo_file.sample(i, 0) + stereo_file.sample(i, 1));
            largest = std::max(largest, std::abs(mono_file.sample(i) - expected));
        }
        CHECK(largest < 1e-6);
        CHECK(mono_result.left_peak <= stereo_result.left_peak + 1e-6);
    }
    {
        Song song;
        song.add_audio(stereo_equal(16000, .4f), 2);
        const auto stereo_result = song.render("stereo.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut}, range);
        const auto mono_result = song.render("mono.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut, .mono = true}, range);
        const WavFile stereo_file(song.folder / "stereo.wav"), mono_file(song.folder / "mono.wav");
        bool same = true;
        for (std::size_t i = 0; i < mono_file.frames(); ++i)
            same = same && mono_file.sample(i) == stereo_file.sample(i, 0) && mono_file.sample(i) == stereo_file.sample(i, 1);
        CHECK(same);
        CHECK_THAT(mono_result.left_peak, WithinAbs(stereo_result.left_peak, 1e-6));
    }
}

TEST_CASE("Mono cancels a fully out-of-phase source and refuses a peak target on it", "[unit][audio][export][delivery]") {
    Song song;
    song.add_audio(stereo_out_of_phase(16000, .4f), 2);
    const auto range = TickRange{{0}, {3840}};
    const auto result = song.render("mono.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut, .measure = true, .mono = true}, range);
    CHECK(result.frames == 16000);
    CHECK(result.left_peak == 0);
    CHECK_FALSE(result.loudness_lufs);
    CHECK_FALSE(result.true_peak_dbtp);
    const WavFile mono_file(song.folder / "mono.wav");
    for (std::size_t i = 0; i < mono_file.frames(); ++i) REQUIRE(mono_file.sample(i) == 0);
    const auto before = song.files();
    CHECK_THROWS_WITH(song.render("target.wav", {.tail = WaveTail::cut, .mono = true, .target_peak = -6.0}, range), Catch::Matchers::ContainsSubstring("silent"));
    CHECK_THROWS_WITH(song.render("loud.wav", {.tail = WaveTail::cut, .mono = true, .target_lufs = -18.0}, range), Catch::Matchers::ContainsSubstring("silent"));
    CHECK(song.files() == before);
    CHECK_FALSE(fs::exists(song.folder / "target.wav"));
}

TEST_CASE("Mono WAV files pad an odd 24-bit data chunk and shorten to one", "[unit][audio][export][delivery]") {
    {
        Song song;
        song.add_audio(stereo(8000, .5f, .2f), 2);
        const auto result = song.render("odd.wav", {.samples = WaveSamples::pcm24, .tail = WaveTail::cut, .mono = true}, TickRange{{0}, {6}});
        REQUIRE(result.frames == 25);
        const WavFile file(song.folder / "odd.wav");
        CHECK(file.channels == 1);
        CHECK(file.width == 3);
        CHECK(file.frames() == 25);
        CHECK(file.data_size == 75);
        CHECK(file.bytes.size() == 44 + 75 + 1);
        CHECK(file.little(4, 4) == file.bytes.size() - 8);
        CHECK(file.bytes.back() == 0);
        const auto imported = AssetMedia::import(song.folder / "odd.wav");
        CHECK(imported->metadata().channels == 1);
        CHECK(imported->metadata().frames == 25);
    }
    {
        Song song;
        std::vector<float> samples(24000 * 2, 0.0f);
        for (std::size_t i = 0; i < 3; ++i) {
            samples[2 * i] = .5f;
            samples[2 * i + 1] = .5f;
        }
        song.add_audio(samples, 2);
        const auto result = song.render("trimmed.wav", {.samples = WaveSamples::pcm24, .tail = WaveTail::trim, .silence_db = -60, .mono = true});
        REQUIRE(result.frames == 3 + rate * wave_trim_hold_ms / 1000);
        REQUIRE((result.frames & 1u) == 1);
        const WavFile file(song.folder / "trimmed.wav");
        CHECK(file.channels == 1);
        CHECK(file.frames() == result.frames);
        CHECK(file.data_size == result.frames * 3);
        CHECK(file.bytes.size() == 44 + file.data_size + 1);
        CHECK(file.bytes.back() == 0);
        const auto imported = AssetMedia::import(song.folder / "trimmed.wav");
        CHECK(imported->metadata().channels == 1);
        CHECK(imported->metadata().frames == result.frames);
    }
}

TEST_CASE("Loudness and peak targets apply static gain within a true-peak ceiling", "[unit][audio][export][delivery]") {
    Song song;
    song.add_audio(stereo(16000, .25f, .2f), 2);
    const auto range = TickRange{{0}, {3840}};
    const WaveExportOptions base_options{.samples = WaveSamples::float32, .tail = WaveTail::cut, .measure = true};
    const auto base = song.render("base.wav", base_options, range);
    REQUIRE(base.loudness_lufs);
    REQUIRE(base.true_peak_dbtp);
    const auto base_peak = std::max(base.left_peak, base.right_peak);
    const auto base_file = [&] {
        std::ifstream input(song.folder / "base.wav", std::ios::binary);
        return std::vector<unsigned char>{std::istreambuf_iterator<char>(input), {}};
    }();

    {
        auto options = base_options;
        options.target_lufs = -20.0;
        const auto result = song.render("lufs.wav", options, range);
        REQUIRE(result.options.true_peak_ceiling);
        CHECK(*result.options.true_peak_ceiling == default_true_peak_ceiling_dbtp);
        CHECK_FALSE(result.target_capped);
        CHECK_THAT(result.gain_db, WithinAbs(-20.0 - *base.loudness_lufs, 0.02));
        REQUIRE(result.loudness_lufs);
        CHECK_THAT(*result.loudness_lufs, WithinAbs(-20.0, 0.03));
        REQUIRE(result.true_peak_dbtp);
        CHECK(*result.true_peak_dbtp <= default_true_peak_ceiling_dbtp + 0.01);
        const WavFile original(song.folder / "base.wav"), targeted(song.folder / "lufs.wav");
        const auto gain = std::pow(10.0, result.gain_db / 20.0);
        double largest{};
        for (std::size_t i = 0; i < original.frames(); ++i)
            for (unsigned c = 0; c < 2; ++c)
                largest = std::max(largest, std::abs(targeted.sample(i, c) - original.sample(i, c) * gain));
        CHECK(largest < 1e-5);
    }
    {
        auto options = base_options;
        options.target_peak = -6.0;
        const auto result = song.render("peak.wav", options, range);
        CHECK_FALSE(result.target_capped);
        CHECK_THAT(std::max(result.left_peak, result.right_peak), WithinAbs(std::pow(10.0, -6.0 / 20.0), 2e-4));
        CHECK_THAT(result.gain_db, WithinAbs(-6.0 - 20.0 * std::log10(base_peak), 0.02));
        REQUIRE(result.loudness_lufs);
        CHECK_THAT(*result.loudness_lufs, WithinAbs(*base.loudness_lufs + result.gain_db, 0.03));
    }
    {
        auto options = base_options;
        options.target_lufs = 0.0;
        options.true_peak_ceiling = -1.0;
        const auto result = song.render("capped.wav", options, range);
        CHECK(result.target_capped);
        CHECK(result.gain_db < 0.0 - *base.loudness_lufs);
        REQUIRE(result.true_peak_dbtp);
        CHECK_THAT(*result.true_peak_dbtp, WithinAbs(-1.0, 0.02));
        CHECK(result.clipped_samples() == 0);
        CHECK(result.left_over_range == 0);
        CHECK(result.right_over_range == 0);
    }
    {
        auto options = base_options;
        options.true_peak_ceiling = -20.0;
        const auto result = song.render("ceiling.wav", options, range);
        CHECK_FALSE(result.target_capped);
        CHECK(result.gain_db < 0.0);
        CHECK_THAT(result.gain_db, WithinAbs(-20.0 - *base.true_peak_dbtp, 0.02));
        REQUIRE(result.true_peak_dbtp);
        CHECK(*result.true_peak_dbtp <= -20.0 + 0.01);
    }
    {
        auto options = base_options;
        options.true_peak_ceiling = 0.0;
        const auto result = song.render("quiet.wav", options, range);
        CHECK(result.gain_db == 0.0);
        const WavFile quiet(song.folder / "quiet.wav");
        CHECK(quiet.bytes == base_file);
    }
    {
        const auto description = describe_wave_options({.samples = WaveSamples::pcm24, .mono = true, .target_lufs = -16.0});
        CHECK(description.find("mono") != std::string::npos);
        CHECK(description.find("LUFS") != std::string::npos);
        CHECK(description.find("dBTP") != std::string::npos);
    }
}

TEST_CASE("Targets measure the channel count of the file they write", "[unit][audio][export][delivery]") {
    Song song;
    song.add_audio(stereo_equal(16000, .25f), 2);
    const auto range = TickRange{{0}, {3840}};
    const WaveExportOptions options{.samples = WaveSamples::float32, .tail = WaveTail::cut, .measure = true, .mono = true, .target_lufs = -22.0};
    const auto result = song.render("mono.wav", options, range);
    CHECK(result.channels == 1);
    REQUIRE(result.loudness_lufs);
    CHECK_THAT(*result.loudness_lufs, WithinAbs(-22.0, 0.03));
    CHECK(std::max(result.left_peak, result.right_peak) <= 1.0);
    // A stereo render of the same source is about 3 LU louder at the same per-channel level.
    auto stereo_options = options;
    stereo_options.mono = false;
    stereo_options.target_lufs = -22.0;
    const auto stereo = song.render("stereo.wav", stereo_options, range);
    REQUIRE(stereo.loudness_lufs);
    CHECK_THAT(*stereo.loudness_lufs, WithinAbs(-22.0, 0.03));
    CHECK(stereo.channels == 2);
}

TEST_CASE("Invalid target and mono requests fail before writing", "[unit][audio][export][delivery]") {
    Song song;
    song.add_audio(stereo(16000, .25f, .2f), 2);
    const auto range = TickRange{{0}, {3840}};
    const auto kept = song.render("kept.wav", {.samples = WaveSamples::pcm24, .tail = WaveTail::cut, .measure = true}, range);
    std::ifstream input(song.folder / "kept.wav", std::ios::binary);
    const std::vector<unsigned char> before{std::istreambuf_iterator<char>(input), {}};
    const auto files = song.files();
    const auto refuses = [&](WaveExportOptions options) {
        CHECK_THROWS_AS(song.render("kept.wav", options, range), Error);
    };
    refuses({.tail = WaveTail::cut, .target_lufs = -18.0, .target_peak = -6.0});
    refuses({.tail = WaveTail::cut, .target_lufs = -71.0});
    refuses({.tail = WaveTail::cut, .target_lufs = 0.5});
    refuses({.tail = WaveTail::cut, .target_lufs = std::numeric_limits<double>::quiet_NaN()});
    refuses({.tail = WaveTail::cut, .target_peak = -97.0});
    refuses({.tail = WaveTail::cut, .target_peak = 1.0});
    refuses({.tail = WaveTail::cut, .true_peak_ceiling = -97.0});
    refuses({.tail = WaveTail::cut, .true_peak_ceiling = 0.5});
    refuses({.tail = WaveTail::cut, .true_peak_ceiling = std::numeric_limits<double>::infinity()});
    CHECK_THROWS_AS(validate_wave_options({.mono = true}, false), Error);
    CHECK_THROWS_AS(validate_wave_options({.target_lufs = -16.0}, false), Error);
    CHECK_THROWS_AS(validate_wave_options({.true_peak_ceiling = -1.0}, false), Error);
    {
        std::ifstream after_input(song.folder / "kept.wav", std::ios::binary);
        const std::vector<unsigned char> after{std::istreambuf_iterator<char>(after_input), {}};
        CHECK(after == before);
        CHECK(song.files() == files);
    }
    // Silent and too-short renders do not produce a misleading loudness file.
    {
        Song silent;
        silent.add_audio(std::vector<float>(16000 * 2, 0.0f), 2);
        CHECK_THROWS_WITH(silent.render("silent.wav", {.tail = WaveTail::cut, .target_peak = -6.0}, range),
                          Catch::Matchers::ContainsSubstring("silent"));
        CHECK_THROWS_WITH(silent.render("silent.wav", {.tail = WaveTail::cut, .target_lufs = -18.0}, range),
                          Catch::Matchers::ContainsSubstring("silent"));
        CHECK_FALSE(fs::exists(silent.folder / "silent.wav"));
    }
    {
        Song short_song;
        short_song.add_audio(stereo(800, .25f, .2f), 2);
        CHECK_THROWS_WITH(short_song.render("short.wav", {.tail = WaveTail::cut, .target_lufs = -18.0}),
                          Catch::Matchers::ContainsSubstring("too short"));
        const auto peak = short_song.render("short-peak.wav", {.samples = WaveSamples::float32, .tail = WaveTail::cut, .target_peak = -6.0});
        CHECK(peak.gain_db != 0.0);
        CHECK(std::max(peak.left_peak, peak.right_peak) <= std::pow(10.0, -6.0 / 20.0) + 1e-4);
    }
    // Collections refuse delivery options before a folder exists.
    CHECK_THROWS_AS(plan_track_export(song.project(), TrackExportOptions{.wave = {.mono = true}}), Error);
    CHECK_THROWS_AS(plan_track_export(song.project(), TrackExportOptions{.wave = {.target_lufs = -18.0}}), Error);
    CHECK_THROWS_AS(plan_track_export(song.project(), TrackExportOptions{.wave = {.true_peak_ceiling = -1.0}}), Error);
    {
        ExportControl control;
        const auto target = song.folder / "versions-refused";
        CHECK_THROWS_AS(export_versions({}, {rate, std::nullopt, true}, song.devices, target, "Song", control, {.mono = true}), Error);
        CHECK_THROWS_AS(export_versions({}, {rate, std::nullopt, true}, song.devices, target, "Song", control, {.target_peak = -6.0}), Error);
        CHECK_FALSE(fs::exists(target));
    }
    // Cancelling a target export preserves the earlier file and leaves no partial file.
    {
        ExportControl control;
        const auto destination = select_wave_destination(song.folder / "kept.wav");
        CHECK_THROWS_AS(export_wave(song.project(), {rate, range, true}, song.devices, destination, true, control,
                                    [&](ExportProgress progress) { if (progress.stage == ExportStage::rendering) control.cancel(); },
                                    {}, {.samples = WaveSamples::pcm24, .tail = WaveTail::cut, .target_lufs = -18.0}),
                        AudioCancelled);
        std::ifstream after_input(song.folder / "kept.wav", std::ios::binary);
        const std::vector<unsigned char> after{std::istreambuf_iterator<char>(after_input), {}};
        CHECK(after == before);
        CHECK(song.files() == files);
    }
}

TEST_CASE("Mono output works in every shared file format", "[unit][audio][export][delivery]") {
    Song song(48'000);
    song.add_audio(stereo(48'000, .3f, .2f), 2);
    const auto range = TickRange{{0}, {480}}; // 12,000 frames at 48 kHz.
    struct Case { const char* name; AudioFileFormat format; WaveSamples samples; };
    const std::array cases{
        Case{"mono.wav", AudioFileFormat::wav, WaveSamples::pcm16},
        Case{"mono24.wav", AudioFileFormat::wav, WaveSamples::pcm24},
        Case{"mono-f.wav", AudioFileFormat::wav, WaveSamples::float32},
        Case{"mono.flac", AudioFileFormat::flac, WaveSamples::pcm16},
        Case{"mono24.flac", AudioFileFormat::flac, WaveSamples::pcm24},
        Case{"mono.ogg", AudioFileFormat::ogg, WaveSamples::pcm16},
        Case{"mono.mp3", AudioFileFormat::mp3, WaveSamples::pcm16},
    };
    for (const auto& item : cases) {
        INFO(item.name);
        WaveExportOptions options{.samples = item.samples, .tail = WaveTail::cut, .format = item.format, .mono = true};
        if (item.format == AudioFileFormat::ogg) options.quality = 5;
        if (item.format == AudioFileFormat::mp3) options.bitrate_kbps = 192;
        const auto result = song.render(item.name, options, range);
        CHECK(result.channels == 1);
        CHECK(result.options.mono);
        CHECK(result.frames == 12'000);
        const auto path = song.folder / item.name;
        std::ifstream input(path, std::ios::binary);
        REQUIRE(input);
        const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(input), {}};
        if (item.format == AudioFileFormat::wav) {
            const WavFile file(path);
            CHECK(file.channels == 1);
            CHECK(file.frames() == 12'000);
            const auto imported = AssetMedia::import(path);
            CHECK(imported->metadata().channels == 1);
            CHECK(imported->metadata().rate == 48'000);
            CHECK(imported->metadata().frames == 12'000);
        } else if (item.format == AudioFileFormat::flac) {
            REQUIRE(bytes.size() > 26);
            REQUIRE(std::memcmp(bytes.data(), "fLaC", 4) == 0);
            std::uint64_t packed{};
            for (std::size_t i = 0; i < 8; ++i) packed = (packed << 8) | bytes[18 + i];
            CHECK(((packed >> 41) & 7u) + 1 == 1);
            CHECK((packed & ((std::uint64_t{1} << 36) - 1)) == 12'000);
        } else if (item.format == AudioFileFormat::ogg) {
            bool found{};
            for (std::size_t i = 0; i + 12 <= bytes.size(); ++i)
                if (bytes[i] == 1 && std::memcmp(bytes.data() + i + 1, "vorbis", 6) == 0) {
                    CHECK(bytes[i + 11] == 1);
                    found = true;
                    break;
                }
            CHECK(found);
        } else if (item.format == AudioFileFormat::mp3) {
            const auto extent = mp3_extent(bytes);
            REQUIRE(extent);
            CHECK(extent->frames == 12'000);
        }
    }
}
