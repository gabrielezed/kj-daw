// AUDIO-005 (ADR-101): takes, their place in the arrangement, the round trip, live monitoring and the metronome.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/latency_probe.hpp>
#include <kj/metronome.hpp>
#include <kj/monitoring.hpp>
#include <kj/persistence.hpp>
#include <kj/project_plan.hpp>
#include <kj/recording.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/wave_writer.hpp"

#include <atomic>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;
namespace fs = std::filesystem;

namespace {

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}

struct Folder {
    Folder() {
        static std::atomic<unsigned> count{};
        path = fs::temp_directory_path() / ("kj-recording-" + std::to_string(std::random_device{}()) + "-" + std::to_string(++count));
        fs::create_directories(path);
    }
    ~Folder() { std::error_code ignored; fs::remove_all(path, ignored); }
    fs::path path;
};

void wait_for(const TakeRecorder& recorder) {
    for (int i = 0; i < 1000 && !recorder.ready(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(recorder.ready());
}

// Sample n of input k. Exact in float.
float sent(std::size_t input, std::uint64_t n) { return static_cast<float>(n % 4096 + 1) / 8192.0f * (input % 2 ? -1.0f : 1.0f); }

void feed(TakeRecorder& recorder, std::uint64_t& at, std::size_t frames, std::size_t inputs = 3) {
    std::vector<std::vector<float>> audio(inputs, std::vector<float>(frames));
    std::vector<const float*> pointers;
    for (std::size_t k = 0; k < inputs; ++k) {
        for (std::size_t i = 0; i < frames; ++i) audio[k][i] = sent(k, at + i);
        pointers.push_back(audio[k].data());
    }
    recorder.capture(pointers.data(), pointers.size(), frames);
    at += frames;
}

std::string run(Session& session, const std::string& lines) {
    std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
    const auto result = session.commit(session.snapshot().revision, read_batch(input));
    return result.created.empty() ? "" : std::to_string(result.created.front());
}

} // namespace

TEST_CASE("AUDIO-005 a take holds exactly the samples that arrived", "[recording]") {
    const Folder folder;
    TakeRecorder recorder({folder.path, "Take", 48'000, {{7, 0, 1}, {8, 1, 2}}});
    std::uint64_t at{};
    for (const auto block : {64u, 1u, 480u, 127u, 2048u}) feed(recorder, at, block);
    CHECK(recorder.started());
    recorder.conclude(100);
    recorder.conclude(5000); // A second stop changes nothing.
    feed(recorder, at, 64);
    CHECK_FALSE(recorder.ended());
    feed(recorder, at, 64); // 36 of these belong to the take.
    CHECK(recorder.ended());
    feed(recorder, at, 64);
    wait_for(recorder);
    const std::uint64_t total = 64 + 1 + 480 + 127 + 2048 + 100;
    CHECK(recorder.frames() == total);
    CHECK(recorder.written() == total);
    CHECK(recorder.lost() == 0);
    CHECK(recorder.failure().empty());
    REQUIRE(recorder.takes().size() == 2);
    CHECK(recorder.takes()[1].source.track == 8);
    const auto mono = AssetMedia::import(recorder.takes()[0].file), stereo = AssetMedia::import(recorder.takes()[1].file);
    REQUIRE(mono->metadata().frames == total);
    REQUIRE(stereo->metadata().frames == total);
    CHECK(stereo->metadata().channels == 2);
    bool same = true;
    for (std::uint64_t i = 0; i < total; ++i)
        same &= mono->samples()[i] == sent(0, i) && stereo->samples()[2 * i] == sent(1, i) && stereo->samples()[2 * i + 1] == sent(2, i);
    CHECK(same);
}

TEST_CASE("AUDIO-005 a disk that stalls loses audio but never the time", "[recording]") {
    const Folder folder;
    std::atomic<bool> blocked{true}, waiting{false};
    TakeRecorder::Options options{folder.path, "Take", 8000, {{1, 0, 1}}};
    options.queue_seconds = 0.1; // The smallest queue is 8192 frames.
    options.before_write = [&] {
        waiting = true;
        while (blocked) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    TakeRecorder recorder(options);
    std::uint64_t at{};
    feed(recorder, at, 1000);
    while (!waiting) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    for (int i = 0; i < 20; ++i) feed(recorder, at, 1000);
    blocked = false;
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    feed(recorder, at, 1000);
    recorder.conclude(0);
    wait_for(recorder);
    CHECK(recorder.written() == 22'000);
    CHECK(recorder.lost() > 0);
    const auto audio = AssetMedia::import(recorder.takes()[0].file);
    REQUIRE(audio->metadata().frames == 22'000);
    std::uint64_t silent{}, wrong{};
    for (std::uint64_t i = 0; i < 22'000; ++i) {
        if (audio->samples()[i] == 0) ++silent;
        else wrong += audio->samples()[i] != sent(0, i);
    }
    CHECK(silent == recorder.lost());
    CHECK(wrong == 0);
}

TEST_CASE("AUDIO-005 a full disk keeps what came before it, and a take has a longest length", "[recording]") {
    const Folder folder;
    SECTION("disk") {
        TakeRecorder::Options options{folder.path, "Take", 48'000, {{1, 0, 1}, {2, 1, 1}}};
        std::atomic<int> writes{};
        options.before_write = [&] { if (++writes == 2) throw Error(ErrorCode::io, "The disk is full"); };
        TakeRecorder recorder(options);
        std::uint64_t at{};
        feed(recorder, at, 500);
        while (writes == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        while (!recorder.failed()) { feed(recorder, at, 500); std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        recorder.conclude(0);
        wait_for(recorder);
        CHECK(recorder.failure() == "The disk is full");
        CHECK(recorder.written() >= 500);
        CHECK(recorder.written() < at);
        for (const auto& take : recorder.takes()) CHECK(AssetMedia::import(take.file)->metadata().frames == recorder.written());
    }
    SECTION("length") {
        TakeRecorder::Options options{folder.path, "Take", 48'000, {{1, 0, 1}}};
        options.limit = 700;
        TakeRecorder recorder(options);
        std::uint64_t at{};
        feed(recorder, at, 512);
        CHECK_FALSE(recorder.ended());
        feed(recorder, at, 512);
        CHECK(recorder.ended());
        CHECK(recorder.reached_limit());
        wait_for(recorder);
        CHECK(recorder.written() == 700);
    }
    SECTION("missing inputs are silent") {
        TakeRecorder recorder({folder.path, "Take", 48'000, {{1, 5, 1}}});
        std::uint64_t at{};
        feed(recorder, at, 512);
        recorder.capture(nullptr, 0, 512);
        recorder.conclude(0);
        wait_for(recorder);
        const auto audio = AssetMedia::import(recorder.takes()[0].file);
        CHECK(audio->metadata().frames == 1024);
        CHECK(std::ranges::all_of(audio->samples(), [](float sample) { return sample == 0; }));
    }
}

TEST_CASE("AUDIO-005 takes of a KJ that ended early come back", "[recording]") {
    const Folder folder;
    const auto abandoned = folder.path / std::string(32, 'a');
    fs::create_directories(abandoned);
    fs::path file;
    {
        TakeRecorder recorder({abandoned, "Take", 48'000, {{1, 0, 1}}});
        std::uint64_t at{};
        feed(recorder, at, 3000);
        recorder.conclude(0);
        wait_for(recorder);
        file = recorder.takes()[0].file;
    }
    {
        // The header of a writer that was killed, and half a sample.
        std::fstream edit(file, std::ios::binary | std::ios::in | std::ios::out);
        const auto header = wave_header(WaveSamples::float32, 48'000, 1, 0);
        edit.write(header.data(), static_cast<std::streamsize>(header.size()));
        edit.seekp(0, std::ios::end);
        edit.write("ab", 2);
    }
    std::ofstream(abandoned / "Other.wav") << "not a recording";
    {
        const RecordingStore store(folder.path);
        CHECK(fs::is_directory(store.folder()));
        CHECK(store.folder() != abandoned);
        REQUIRE(store.recovered().size() == 1);
        CHECK(AssetMedia::import(store.recovered().front())->metadata().frames == 3000);
        // Another KJ leaves the recordings of a running one alone.
        const RecordingStore second(folder.path);
        CHECK(second.recovered().empty());
        CHECK(fs::exists(abandoned / "Other.wav"));
    }
    const RecordingStore later(folder.path);
    REQUIRE(later.recovered().size() == 1);
    CHECK(AssetMedia::import(later.recovered().front())->metadata().frames == 3000);
}

TEST_CASE("AUDIO-005 a take starts where the musician heard the music", "[recording]") {
    const Project project("Song", 120'000, 1, {});
    const TempoIndex timing(project.tempos, 48'000);
    CHECK(place_take(timing, {960}, 300, 10'000) == TakePlacement{{960}, 300, 9700});
    CHECK(place_take(timing, {960}, 0, 10) == TakePlacement{{960}, 0, 10});
    CHECK_FALSE(place_take(timing, {960}, 300, 300));
    // A manual offset can be larger than the round trip. The place stays exact, and only samples before the next tick are lost.
    const auto late = place_take(timing, {960}, -30, 10'000);
    REQUIRE(late);
    CHECK(late->start > Tick{960});
    CHECK(timing.frame(late->start).value == timing.frame({960}).value + 30 + late->offset);
    CHECK(late->frames == 10'000 - late->offset);
}

TEST_CASE("AUDIO-007 a punch keeps only what answers its range", "[recording]") {
    const Project project("Song", 120'000, 1, {});
    const TempoIndex timing(project.tempos, 48'000);
    const Tick from{960}, to{1920};
    const auto first = timing.frame(from).value, last = timing.frame(to).value;
    // Recorded from 1000 frames before the range until 500 frames after it, with a round trip of 300.
    const auto whole = place_take(timing, from, to, first - 700, 300, last - first + 1500);
    CHECK(whole == TakePlacement{from, 1000, last - first});
    // Stopped inside the range.
    CHECK(place_take(timing, from, to, first - 700, 300, 1000 + 2000) == TakePlacement{from, 1000, 2000});
    // Stopped before it.
    CHECK_FALSE(place_take(timing, from, to, first - 700, 300, 1000));
    // At the start of the song nothing was recorded early, and a negative delay loses the first samples.
    CHECK(place_take(timing, {}, to, 0, 300, 90'000) == TakePlacement{{}, 300, last});
    const auto late = place_take(timing, {}, to, 0, -30, 90'000);
    REQUIRE(late);
    CHECK(timing.frame(late->start).value == 30 + late->offset);
    CHECK(timing.frame(late->start).value + late->frames == last);
}

TEST_CASE("AUDIO-007 every whole pass of a loop is a take", "[recording]") {
    using Offsets = std::vector<std::uint64_t>;
    auto takes = loop_takes(300, 1000, 3300, 0, 16);
    CHECK(takes.offsets == Offsets{300, 1300, 2300});
    CHECK(takes.chosen == 2);
    // The last one ended early and was completed, so the one before it is chosen.
    takes = loop_takes(300, 1000, 3300, 400, 16);
    CHECK(takes.chosen == 1);
    CHECK(loop_takes(300, 1000, 3299, 0, 16).offsets == Offsets{300, 1300});
    CHECK(loop_takes(300, 1000, 1299, 0, 16).offsets.empty());
    CHECK(loop_takes(-200, 1000, 2800, 0, 16).offsets == Offsets{800, 1800});
    takes = loop_takes(0, 1000, 20'000, 0, 16);
    CHECK(takes.passes == 20);
    CHECK(takes.offsets.size() == 16);
    CHECK(takes.offsets.front() == 4000);
    CHECK(takes.chosen == 15);
}

TEST_CASE("AUDIO-007 silence completes the last pass of a loop", "[recording]") {
    const auto record = [](std::uint64_t frames) {
        const Folder folder;
        TakeRecorder::Options options{folder.path, "Take", 48'000, {{7, 0, 1}}};
        options.passes = {300, 1000, 100};
        TakeRecorder recorder(std::move(options));
        std::uint64_t at{};
        feed(recorder, at, frames);
        recorder.conclude(0);
        wait_for(recorder);
        CHECK(recorder.lost() == 0);
        const auto content = AssetMedia::import(recorder.takes()[0].file);
        CHECK(content->metadata().frames == recorder.written());
        CHECK(content->samples()[frames - 1] == sent(0, frames - 1));
        if (recorder.completed()) CHECK(content->samples()[frames] == 0.0f);
        return std::pair{recorder.written(), recorder.completed()};
    };
    CHECK(record(2700) == std::pair<std::uint64_t, std::uint64_t>{3300, 600});
    CHECK(record(2399) == std::pair<std::uint64_t, std::uint64_t>{2399, 0}); // Too short to be meant.
    CHECK(record(2300) == std::pair<std::uint64_t, std::uint64_t>{2300, 0}); // It ends with a pass.
    CHECK(record(1200) == std::pair<std::uint64_t, std::uint64_t>{1200, 0}); // The first pass is no loop yet.
}

TEST_CASE("AUDIO-005 the test sound finds the round trip", "[recording]") {
    constexpr unsigned rate = 48'000;
    std::mt19937 random(5);
    const auto measure = [&](std::size_t delay, float gain, float noise, std::size_t block) {
        LatencyProbe probe(rate);
        std::vector<float> wire(delay + (probe.longest() + 9000) * LatencyProbe::bursts + 10'000);
        std::normal_distribution<float> hiss(0, 1);
        for (std::size_t at = 0;; at += block) {
            std::vector<float> output(block), input(block);
            for (std::size_t i = 0; i < block; ++i)
                input[i] = wire[at + i] + noise * hiss(random) + noise * std::sin(static_cast<float>(at + i) * 0.0065f);
            const bool more = probe.process(input.data(), output.data(), block);
            for (std::size_t i = 0; i < block; ++i) wire[at + i + delay] += gain * output[i];
            if (!more) return probe.measure();
        }
    };
    const auto clean = measure(411, 1, 0, 64);
    CHECK_THAT(clean.frames, WithinAbs(411, 0.05));
    CHECK(clean.spread < 0.05);
    CHECK(clean.match > 0.99);
    // A weak and inverted signal in noise and hum.
    CHECK_THAT(measure(2050, -0.05f, 0.005f, 128).frames, WithinAbs(2050, 0.6));
    CHECK_THROWS_AS(measure(411, 0, 0, 512), Error);
    CHECK_THROWS_AS(measure(411, 0, 0.01f, 512), Error);
}

TEST_CASE("AUDIO-005 the metronome follows tempo and meter", "[recording]") {
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    run(session, "meter.add-point 3840 3 4"); // After one bar of 4/4.
    const auto& project = *session.snapshot().project;
    const TempoIndex timing(project.tempos, 48'000);
    const auto clicks = metronome_clicks(timing, MeterIndex(project.meters), {3840 + 2880 + 1});
    REQUIRE(clicks.size() == 8);
    std::vector<bool> accents;
    for (std::size_t i = 0; i < clicks.size(); ++i) {
        CHECK(clicks[i].frame == i * 24'000);
        accents.push_back(clicks[i].accent);
    }
    CHECK(accents == std::vector<bool>{true, false, false, false, true, false, false, true});

    // The block size does not change the sound.
    const auto play = [&](std::size_t block) {
        ClickSound sound(48'000);
        std::vector<float> audio(60'000);
        for (std::size_t at = 0; at < audio.size(); at += block)
            sound.render(clicks, at, std::span(audio).subspan(at, std::min(block, audio.size() - at)), {});
        return audio;
    };
    const auto audio = play(480);
    CHECK(audio == play(37));
    CHECK(*std::ranges::max_element(audio) > 0.2f);
    CHECK(audio[23'999] == 0.0f);
    CHECK(audio[24'010] != 0.0f);

    // A started device replaces the sound object. The copy must not use the one that it came from.
    ClickSound source(48'000), copy(8000);
    copy = source;
    source = ClickSound(8000);
    std::vector<float> copied(60'000);
    copy.render(clicks, 0, copied, {});
    CHECK(copied == audio);
    copy = ClickSound(48'000);
    std::vector<float> rest(480);
    copy.render(clicks, 1, rest, {}); // Before the first click, which reads the sound that is not playing.
    CHECK(std::ranges::all_of(rest, [](float sample) { return sample == 0.0f; }));
}

TEST_CASE("AUDIO-005 monitoring stays within its delay", "[recording]") {
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    const auto voice = run(session, "tracks.add \"Voice\""), guitar = run(session, "tracks.add \"Guitar\"");
    run(session, "tracks.set-input " + voice + " 2 1 0 1");
    run(session, "tracks.set-input " + guitar + " 3 2 1 0"); // Armed, not monitored.
    run(session, "tracks.set-gain " + voice + " -600");
    run(session, "tracks.set-polarity " + voice + " 1");
    const auto hear = [&](std::vector<LatentInsert>* skipped = nullptr) {
        const auto heard = monitoring_project(*session.snapshot().project);
        const auto plan = prepare_live_inputs(heard, 48'000, devices());
        const auto mix = prepare_monitoring_mix(heard, plan, skipped);
        CHECK(mix.latency == 0);
        std::array<std::vector<float>, 4> inputs;
        std::array<const float*, 4> pointers{};
        for (std::size_t k = 0; k < inputs.size(); ++k) {
            for (std::size_t i = 0; i < 512; ++i) inputs[k].push_back(sent(k, i));
            pointers[k] = inputs[k].data();
        }
        auto work = std::make_unique<MixScratch>();
        work->inputs = pointers;
        std::vector<float> left(512), right(512);
        for (std::size_t at = 0; at < 512; at += 128) {
            work->input_offset = at;
            REQUIRE(mix_stereo(plan, mix, 1'000'000'000 + at, std::span(left).subspan(at, 128), std::span(right).subspan(at, 128), *work));
        }
        return left;
    };
    CHECK(monitors(*session.snapshot().project));
    const auto left = hear();
    const auto level = linear_gain(-600);
    for (std::size_t i = 0; i < left.size(); ++i) REQUIRE_THAT(left[i], WithinAbs(-level * sent(1, i), 1e-6));

    // Drive has no delay and the distortion 61 frames, which fits. The look-ahead does not, so the track is heard without it.
    run(session, "inserts.add " + voice + " \"kj.drive\" 600");
    const auto driven = hear();
    CHECK(driven != left);
    run(session, "inserts.add " + voice + " \"kj.distortion\" 0");
    const auto distorted = hear();
    CHECK(distorted != driven);
    const auto late = run(session, "inserts.add " + voice + " \"kj.compressor\" 0");
    run(session, "inserts.set-parameter " + voice + ' ' + late + " \"lookahead\" \"i:3\"");
    std::vector<LatentInsert> skipped;
    CHECK(hear(&skipped) == distorted);
    REQUIRE(skipped.size() == 1);
    CHECK(skipped[0].latency == 240);

    // With the whole chain bypassed the player hears the dry input at once, and no effect is reported as left out (ADR-104).
    run(session, "inserts.bypass-all " + voice + " 1");
    skipped.clear();
    CHECK(hear(&skipped) == left);
    CHECK(skipped.empty());
    run(session, "inserts.bypass-all " + voice + " 0");
    CHECK(hear() == distorted);

    run(session, "tracks.set-mute " + voice + " 1");
    CHECK(std::ranges::all_of(hear(), [](float sample) { return sample == 0; }));
    run(session, "tracks.set-input " + voice + " 0 1 0 0");
    CHECK_FALSE(monitors(*session.snapshot().project));
    CHECK(monitoring_project(*session.snapshot().project).tracks.empty());
}

TEST_CASE("AUDIO-005 playback can go on past the arrangement", "[recording]") {
    const Project empty("Song", 120'000, 1, {});
    const auto plan = prepare_playback(empty, 48'000, devices(), {}, false, nullptr, {}, {}, Tick{9600});
    CHECK(plan.length == Tick{9600});
    CHECK(plan.frames == 240'000);
    const auto mix = prepare_mix(empty, plan, false);
    auto work = std::make_unique<MixScratch>();
    std::vector<float> left(256, 1), right(256, 1);
    CHECK(mix_stereo(plan, mix, 100'000, left, right, *work));
    CHECK(left == std::vector<float>(256));
}

TEST_CASE("AUDIO-005 the recording input of a track is part of the project", "[recording]") {
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    const auto track = run(session, "tracks.add \"Voice\"");
    const auto base = *session.snapshot().project;
    run(session, "tracks.set-input " + track + " 3 2 1 0");
    const auto armed = *session.snapshot().project;
    CHECK(armed.tracks[0].input == TrackInput{3, 2, true, false});
    for (const auto* wrong : {" 0 1 1 0", " 0 1 0 1", " 0 2 0 0", " 1 3 0 0", " 1 0 0 0", " 256 2 0 0", " 257 1 0 0"})
        CHECK_THROWS_AS(run(session, "tracks.set-input " + track + wrong), Error);

    std::ostringstream out;
    write_project(out, armed);
    CHECK(out.str().find("\ninput 3 2 1 0\n") != std::string::npos);
    std::istringstream again(out.str());
    CHECK(read_project(again) == armed);
    auto older = out.str();
    older.replace(older.find("KJ-PROJECT 39"), 13, "KJ-PROJECT 30");
    std::istringstream refused(older);
    CHECK_THROWS_AS(read_project(refused), Error);

    const auto described = plan_project(base, R"({"tracks":[{"name":"Voice","recording":{"input":3,"channels":2,"armed":true}}]})", devices());
    REQUIRE(described.steps.size() == 1);
    Session applied{base, devices()};
    CHECK(*applied.commit(0, plan_commands(described)).state.project == armed);
    const auto off = plan_project(armed, R"({"tracks":[{"name":"Voice","recording":{"input":0}}]})", devices());
    CHECK(*session.commit(session.snapshot().revision, plan_commands(off)).state.project == base);

    const std::array<Command, 1> louder{SetTrackGain{base.tracks[0].id, -100}};
    Session other{base, devices()};
    const auto combined = combine_projects(base, *other.commit(0, louder).state.project, armed, {}, devices());
    CHECK(combined.conflicts.empty());
    CHECK(combined.unsupported.empty());
    REQUIRE(combined.steps.size() == 1);
    CHECK(combined.steps.front().record == "tracks.set-input " + track + " 3 2 1 0");
}

// Writes 700 MB, so it runs only by name: kj-tests "[recording-long]".
TEST_CASE("AUDIO-005 a stereo take of thirty minutes holds every sample", "[.][recording-long]") {
    const Folder folder;
    TakeRecorder recorder({folder.path, "Long", 48'000, {{1, 0, 2}}});
    std::uint64_t at{};
    while (at < std::uint64_t{48'000} * 60 * 30) {
        feed(recorder, at, 2048);
        std::this_thread::sleep_for(std::chrono::milliseconds(1)); // About forty times as fast as a device.
    }
    recorder.conclude(0);
    while (!recorder.ready()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(recorder.lost() == 0);
    REQUIRE(recorder.written() == at);
    const auto take = AssetMedia::import(recorder.takes()[0].file);
    REQUIRE(take->metadata().frames == at);
    bool same = true;
    for (std::uint64_t i = 0; i < at; ++i) same &= take->samples()[2 * i] == sent(0, i) && take->samples()[2 * i + 1] == sent(1, i);
    CHECK(same);
}
