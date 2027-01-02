// EXPORT-001 (#148, ADR-061): sample formats, dither, tails and closing measurements of a WAV export.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/session.hpp>
#include <kj/wave_export.hpp>

#include <bit>
#include <cmath>
#include <fstream>
#include <random>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 8000;
constexpr Tick second{1920}; // At 120 BPM.

struct Folder {
    std::filesystem::path path = std::filesystem::current_path() / ("wave-export-" + std::to_string(std::random_device{}()));
    Folder() { std::filesystem::create_directory(path); }
    ~Folder() { std::filesystem::remove_all(path); }
};

struct File {
    std::vector<unsigned char> bytes;
    std::uint32_t little(std::size_t at, unsigned size) const {
        std::uint32_t value{};
        for (unsigned i = 0; i < size; ++i) value |= std::uint32_t{bytes.at(at + i)} << (8 * i);
        return value;
    }
    unsigned width() const { return little(34, 2) / 8; }
    std::size_t data() const { return width() == 4 ? 58 : 44; }
    std::size_t frames() const { return (bytes.size() - data()) / (2 * width()); }
    // Left and right samples in integer steps, or as stored for a float file.
    double sample(std::size_t index) const {
        const auto word = little(data() + index * width(), width());
        if (width() == 4) return std::bit_cast<float>(word);
        const auto shift = 32 - 8 * width();
        return static_cast<std::int32_t>(word << shift) >> shift;
    }
};

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    Folder folder;
    std::uint64_t edit(Command command) {
        const auto result = session.commit(session.snapshot().revision, std::span(&command, 1));
        return result.created.empty() ? 0 : result.created.front();
    }
    TrackId audio(const std::vector<float>& mono, Tick start = {}, TrackId track = {}) {
        edit(AdmitAudioAsset{"Audio", AssetMedia::create(rate, 1, mono)});
        const auto asset = session.snapshot().project->assets.back().id;
        if (!track.value) track = {edit(AddTrack{"Track"})};
        edit(AddAudioRegion{track, asset, start, 0, mono.size()});
        return track;
    }
    void delay(TrackId track) {
        const SlotId slot{edit(AddInsert{track.value, "kj.delay", 0})};
        edit(SetInsertParameter{track.value, slot, "mix", 50.});
        edit(SetInsertParameter{track.value, slot, "feedback", 50.});
    }
    WaveExportResult render(const char* name, WaveExportOptions options, std::optional<TickRange> range = {},
                            ExportBuffering buffering = {}) {
        ExportControl control;
        return export_wave(*session.snapshot().project, {rate, range, true}, devices,
                           select_wave_destination(folder.path / name), true, control, {}, buffering, options);
    }
    File read(const char* name) const {
        std::ifstream input(folder.path / name, std::ios::binary);
        return {{std::istreambuf_iterator<char>(input), {}}};
    }
};

std::vector<float> tone(std::size_t frames, float level) {
    std::vector<float> samples(frames);
    for (std::size_t i = 0; i < frames; ++i) samples[i] = level * static_cast<float>(std::sin(static_cast<double>(i) * .3));
    return samples;
}
} // namespace

TEST_CASE("WAV sample formats write matching headers and samples", "[unit][audio][export]") {
    Song song;
    song.audio(tone(8000, .5f));
    song.edit(SetMasterGain{600});
    song.audio(tone(8000, .5f));
    const auto reference = song.render("float.wav", {WaveSamples::float32});
    const auto exact = song.read("float.wav");
    REQUIRE(exact.little(20, 2) == 3);
    REQUIRE(exact.little(4, 4) == exact.bytes.size() - 8);
    CHECK(exact.little(46, 4) == exact.frames());
    CHECK(exact.little(54, 4) == exact.frames() * 8);
    // A float file keeps what an integer file has to clamp.
    CHECK(reference.left_peak > 1.0);
    CHECK(reference.left_over_range > 0);
    CHECK(reference.clipped_samples() == 0);
    CHECK_NOTHROW(AssetMedia::import(song.folder.path / "float.wav"));
    for (const auto samples : {WaveSamples::pcm16, WaveSamples::pcm24}) {
        const auto result = song.render("integer.wav", {samples});
        const auto file = song.read("integer.wav");
        const auto width = samples == WaveSamples::pcm16 ? 2u : 3u;
        const auto scale = width == 2 ? 32767.0 : 8388607.0;
        REQUIRE(file.little(20, 2) == 1);
        REQUIRE(file.little(24, 4) == rate);
        REQUIRE(file.little(28, 4) == rate * 2 * width);
        REQUIRE(file.width() == width);
        REQUIRE(file.little(40, 4) == result.frames * 2 * width);
        REQUIRE(file.frames() == exact.frames());
        CHECK(result.clipped_samples() == reference.left_over_range + reference.right_over_range);
        bool same = true;
        for (std::size_t i = 0; i < 2 * file.frames(); ++i)
            same = same && std::abs(file.sample(i) - std::clamp(exact.sample(i), -1.0, 1.0) * scale) <= 0.502; // PCM16 scales in single precision.
        CHECK(same);
        const auto imported = AssetMedia::import(song.folder.path / "integer.wav");
        CHECK(imported->metadata().rate == rate);
    }
}

TEST_CASE("Dither is repeatable, small and independent of block size", "[unit][audio][export]") {
    Song song;
    song.audio(tone(8000, .25f));
    song.render("float.wav", {WaveSamples::float32});
    const auto exact = song.read("float.wav");
    for (const auto samples : {WaveSamples::pcm16, WaveSamples::pcm24}) {
        song.render("plain.wav", {samples});
        song.render("first.wav", {samples, true});
        song.render("second.wav", {samples, true}, {}, {97, 4094});
        const auto plain = song.read("plain.wav"), first = song.read("first.wav");
        CHECK(first.bytes == song.read("second.wav").bytes);
        CHECK(first.bytes != plain.bytes);
        const auto scale = samples == WaveSamples::pcm16 ? 32767.0 : 8388607.0;
        double sum{}, largest{};
        for (std::size_t i = 0; i < 2 * first.frames(); ++i) {
            const auto error = first.sample(i) - exact.sample(i) * scale;
            sum += error;
            largest = std::max(largest, std::abs(error));
        }
        CHECK(largest <= 1.5001);
        CHECK_THAT(sum / static_cast<double>(2 * first.frames()), WithinAbs(0, .03));
    }
}

TEST_CASE("Trimming ends the file after the sound and keeps an audible decay", "[unit][audio][export]") {
    Song song;
    auto samples = tone(24'000, .5f);
    std::fill(samples.begin() + 4000, samples.end(), 0.0f);
    const auto track = song.audio(samples);
    const auto hold = rate * wave_trim_hold_ms / 1000;
    const auto whole = song.render("full.wav", {});
    const auto dry = song.render("trim.wav", {.tail = WaveTail::trim});
    CHECK(whole.frames == 24'000);
    CHECK(dry.frames == 4000 + hold);
    CHECK(dry.trimmed_frames == whole.frames - dry.frames);
    const auto full = song.read("full.wav"), trimmed = song.read("trim.wav");
    REQUIRE(trimmed.frames() == dry.frames);
    CHECK(trimmed.little(4, 4) == trimmed.bytes.size() - 8);
    CHECK(trimmed.little(40, 4) == dry.frames * 4);
    CHECK(std::equal(trimmed.bytes.begin() + 44, trimmed.bytes.end(), full.bytes.begin() + 44));

    song.delay(track);
    const auto echoes = song.render("echo-full.wav", {.samples = WaveSamples::float32, .tail = WaveTail::full});
    const auto cut = song.render("echo-cut.wav", {.tail = WaveTail::cut});
    const auto wet = song.render("echo-trim.wav", {.samples = WaveSamples::float32, .tail = WaveTail::trim, .silence_db = -60});
    CHECK(echoes.frames > 24'000);
    CHECK(cut.frames == 24'000);
    CHECK(wet.frames > dry.frames);
    CHECK(wet.frames < echoes.frames);
    // Nothing above the threshold was removed.
    const auto complete = song.read("echo-full.wav");
    double removed{};
    for (std::size_t i = 2 * wet.frames; i < 2 * complete.frames(); ++i) removed = std::max(removed, std::abs(complete.sample(i)));
    CHECK(removed < .001);
}

TEST_CASE("A silent render keeps the length of its range when trimmed", "[unit][audio][export]") {
    Song song;
    song.audio(std::vector<float>(8000));
    const auto result = song.render("silent.wav", {.tail = WaveTail::trim, .measure = true});
    CHECK(result.frames == 8000);
    CHECK(result.left_peak == 0);
    CHECK_FALSE(result.loudness_lufs);
    CHECK_FALSE(result.true_peak_dbtp);
}

TEST_CASE("The tail of a range holds no later material", "[unit][audio][export]") {
    const TickRange first{{0}, second};
    Song alone, both;
    alone.delay(alone.audio(tone(8000, .5f)));
    const auto track = both.audio(tone(8000, .5f));
    both.audio(tone(8000, .9f), second, track);
    both.delay(track);
    for (const auto& options : {WaveExportOptions{.tail = WaveTail::full}, WaveExportOptions{.tail = WaveTail::trim}}) {
        const auto expected = alone.render("range.wav", options, first), actual = both.render("range.wav", options, first);
        CHECK(actual.frames > 8000);
        CHECK(actual.frames == expected.frames);
        CHECK(alone.read("range.wav").bytes == both.read("range.wav").bytes);
    }
    for (const auto tail : {WaveTail::automatic, WaveTail::cut})
        CHECK(both.render("cut.wav", {.tail = tail}, first).frames == 8000);
    // An item that continues past the range stops at its end.
    Song longer;
    auto held = tone(8000, .5f);
    held.resize(16'000, .7f);
    longer.delay(longer.audio(held));
    longer.render("range.wav", {.tail = WaveTail::full}, first);
    CHECK(longer.read("range.wav").bytes == [&] { alone.render("range.wav", {.tail = WaveTail::full}, first); return alone.read("range.wav").bytes; }());
}

TEST_CASE("Notes held past a range are released at its end when the tail is kept", "[unit][audio][export]") {
    const auto notes = [](Song& song, Tick length, bool later) {
        const TrackId track{song.edit(AddTrack{"Keys"})};
        const ClipId clip{song.edit(AddClip{track, "Clip", {0}, {2 * second.value}})};
        song.edit(AddNote{clip, {{0}, length, 60, 100}});
        if (later) song.edit(AddNote{clip, {second, {480}, 72, 100}});
    };
    Song held, exact;
    notes(held, {2 * second.value}, true);
    notes(exact, second, false);
    const TickRange first{{0}, second};
    const auto a = held.render("range.wav", {.tail = WaveTail::full}, first);
    const auto b = exact.render("range.wav", {.tail = WaveTail::full}, first);
    CHECK(a.frames == b.frames);
    CHECK(a.frames >= rate);
    CHECK(held.read("range.wav").bytes == exact.read("range.wav").bytes);
}

TEST_CASE("Export measures peak, loudness and the expected size", "[unit][audio][export]") {
    Song song;
    song.audio(tone(16'000, .5f));
    const auto result = song.render("measured.wav", {.samples = WaveSamples::pcm24, .measure = true});
    CHECK_THAT(std::max(result.left_peak, result.right_peak), WithinAbs(.5, .15));
    REQUIRE(result.loudness_lufs);
    REQUIRE(result.true_peak_dbtp);
    CHECK(*result.true_peak_dbtp >= 20 * std::log10(std::max(result.left_peak, result.right_peak)) - 1e-3);
    CHECK(*result.loudness_lufs < *result.true_peak_dbtp);
    const auto estimate = estimate_wave(*song.session.snapshot().project, {rate, {}, true}, {WaveSamples::pcm24});
    CHECK(estimate.frames == result.frames);
    CHECK(estimate.bytes == song.read("measured.wav").bytes.size());
    CHECK(estimate.may_have_tail);
    CHECK_FALSE(estimate_wave(*song.session.snapshot().project, {rate, TickRange{{0}, second}, true}, {}).may_have_tail);
}

TEST_CASE("Unusable export options fail before the destination changes", "[unit][audio][export]") {
    Song song;
    song.audio(tone(8000, .5f));
    song.render("kept.wav", {});
    const auto before = song.read("kept.wav").bytes;
    for (const auto& options : {WaveExportOptions{.samples = WaveSamples::float32, .dither = true},
                               WaveExportOptions{.tail = WaveTail::trim, .silence_db = -20},
                               WaveExportOptions{.tail = WaveTail::trim, .silence_db = -120}})
        CHECK_THROWS_AS(song.render("kept.wav", options), Error);
    CHECK_THROWS_AS(validate_wave_options({.samples = WaveSamples::pcm24}, false), Error);
    CHECK_THROWS_AS(validate_wave_options({.tail = WaveTail::trim}, false), Error);
    CHECK_NOTHROW(validate_wave_options({}, false));
    CHECK_THROWS_AS(parse_wave_samples("pcm8"), Error);
    CHECK_THROWS_AS(parse_wave_tail("long"), Error);
    // Cancelling while a trimmed export finishes keeps the earlier file and leaves nothing else behind.
    ExportControl control;
    CHECK_THROWS_AS(export_wave(*song.session.snapshot().project, {rate, {}, true}, song.devices,
        select_wave_destination(song.folder.path / "kept.wav"), true, control,
        [&](ExportProgress progress) { if (progress.stage == ExportStage::finalizing) control.cancel(); }, {},
        {.tail = WaveTail::trim}), AudioCancelled);
    CHECK(song.read("kept.wav").bytes == before);
    CHECK(std::distance(std::filesystem::directory_iterator(song.folder.path), {}) == 1);
}
// Holds a quiet tone for some seconds after the first sound, whatever tail it declares.
struct Ringing final : RetainedProcessor {
    std::uint64_t length, left_frames{};
    std::int64_t declared;
    Ringing(unsigned frames_per_second, double seconds, double tail)
        : length(static_cast<std::uint64_t>(seconds * frames_per_second)),
          declared(tail < 0 ? -1 : static_cast<std::int64_t>(tail * frames_per_second)) {}
    ProcessorTiming activate() override { return {0, declared}; }
    void reset() noexcept override { left_frames = 0; }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept override {
        for (std::size_t i = 0; i < left.size(); ++i) {
            if (left[i] != 0) left_frames = length;
            else if (left_frames) left[i] = right[i] = --left_frames % 2 ? .01f : -.01f;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {"test.ringing", 1}; }
};
struct RingingSong : Song {
    RingingSong(double seconds, double tail) {
        static double sounds, declares; // The factory takes no context.
        sounds = seconds, declares = tail;
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "test.ringing";
        provider->name = "Ringing";
        provider->schema = 1;
        provider->create_processor = [](const DeviceState&, ProcessorSetup setup) { return std::make_unique<Ringing>(setup.rate, sounds, declares); };
        devices.admit_effect(std::move(provider));
        const auto track = audio(tone(8000, .5f));
        edit(AddInsert{track.value, "test.ringing", 0});
    }
};

TEST_CASE("An audible tail is exported past ten seconds", "[unit][audio][export]") {
    for (const double declared : {-1., 20.}) {
        RingingSong song(20, declared);
        for (const auto tail : {WaveTail::automatic, WaveTail::full, WaveTail::trim}) {
            const auto result = song.render("ring.wav", {.tail = tail});
            const auto file = song.read("ring.wav");
            REQUIRE(file.frames() == result.frames);
            CHECK(file.little(40, 4) == result.frames * 4);
            CHECK(result.frames >= 21 * rate);
            CHECK(result.frames <= 21 * rate + rate * wave_trim_hold_ms / 1000);
            CHECK(std::abs(file.sample(2 * (21 * rate - 8))) > 300);
            CHECK_FALSE(result.effect_tail_truncated);
            CHECK(result.trimmed_frames == 0);
        }
        CHECK(song.render("cut.wav", {.tail = WaveTail::cut}).frames == 8000);
    }
}

TEST_CASE("An effect that never fades stops at the longest tail and says so", "[unit][audio][export]") {
    RingingSong song(1000, -1);
    for (const auto tail : {WaveTail::full, WaveTail::trim}) {
        const auto result = song.render("endless.wav", {.tail = tail});
        CHECK(result.frames == rate * (1 + wave_tail_max_seconds));
        CHECK(result.effect_tail_truncated);
        CHECK(result.effect_tail_frames == rate * wave_tail_max_seconds);
    }
    CHECK_FALSE(song.render("cut.wav", {.tail = WaveTail::cut}).effect_tail_truncated);
}

TEST_CASE("Silence after ten seconds of tail is not exported", "[unit][audio][export]") {
    RingingSong quick(1, -1), exact(1, 10);
    const auto result = quick.render("quick.wav", {.tail = WaveTail::full});
    CHECK(result.frames == 11 * rate);
    CHECK_FALSE(result.effect_tail_truncated);
    CHECK(exact.render("quick.wav", {.tail = WaveTail::full}).frames == result.frames);
    CHECK(quick.read("quick.wav").bytes == exact.read("quick.wav").bytes);
    // Shorter tails do not look any further.
    RingingSong brief(30, 2);
    CHECK(brief.render("brief.wav", {.tail = WaveTail::full}).frames == 3 * rate);
}


TEST_CASE("An export ignores Solo unless asked", "[unit][audio][export]") {
    Song song;
    const auto loud = song.audio(tone(8000, .5f));
    const auto quiet = song.audio(tone(8000, .1f));
    REQUIRE(loud != quiet);
    const auto whole = song.render("whole.wav", {});
    song.edit(SetTrackSolo{quiet, true});
    song.render("ignored.wav", {});
    CHECK(song.read("ignored.wav").bytes == song.read("whole.wav").bytes);
    const auto applied = song.render("solo.wav", {.solo = true});
    CHECK(applied.left_peak < whole.left_peak / 3);
    CHECK_THROWS_AS(validate_wave_options({.solo = true}, false), Error);
}
