#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/sample_notes.hpp>

#include "../test_devices.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <numbers>
#include <random>
#include <sstream>
#include <thread>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;

struct Played {
    double start, length, pitch; // Seconds and MIDI pitch.
    double vibrato = 0;          // Semitones each way at 5.5 Hz.
    double glide = 0;            // Semitones reached at the end.
};

// Tones with six harmonics, a 5 ms attack, a slow decay and a 10 ms release.
std::vector<float> play(const std::vector<Played>& notes, double seconds, unsigned rate) {
    std::vector<float> audio(static_cast<std::size_t>(seconds * rate));
    for (const auto& note : notes) {
        double phase = 0;
        const auto first = static_cast<std::size_t>(note.start * rate), count = static_cast<std::size_t>(note.length * rate);
        for (std::size_t i = 0; i < count && first + i < audio.size(); ++i) {
            const auto t = static_cast<double>(i) / rate;
            const auto pitch = note.pitch + note.vibrato * std::sin(2 * std::numbers::pi * 5.5 * t) + note.glide * t / note.length;
            const auto hz = 440 * std::exp2((pitch - 69) / 12);
            phase += 2 * std::numbers::pi * hz / rate;
            double sum = 0;
            for (int h = 1; h <= 6 && h * hz < rate * 0.45; ++h) sum += std::sin(h * phase) / h;
            const auto envelope = std::min({1.0, t / 0.005, (note.length - t) / 0.010}) * std::exp(-2 * t);
            audio[first + i] += static_cast<float>(0.25 * envelope * sum);
        }
    }
    return audio;
}

SampleNotes detect(const std::vector<float>& audio, unsigned rate) { return detect_sample_notes(audio, rate, 1, {0, audio.size()}); }

std::vector<SampleSegment> notes_in(const SampleNotes& result) {
    std::vector<SampleSegment> notes;
    for (const auto& segment : result.segments)
        if (segment.kind == SampleSegmentKind::note) notes.push_back(segment);
    return notes;
}

} // namespace

TEST_CASE("Sample notes match a known melody at every rate", "[audio][sample-notes]") {
    // Bass to soprano, leaps, a semitone step, a repeated key and a detuned note.
    const std::vector<Played> melody{{0.20, 0.30, 40}, {0.50, 0.30, 52}, {0.80, 0.20, 53}, {1.00, 0.10, 60},
                                     {1.10, 0.40, 67}, {1.80, 0.30, 67}, {2.10, 0.30, 67}, {2.40, 0.40, 84.3}};
    for (const unsigned rate : {8'000u, 44'100u, 48'000u, 96'000u}) {
        CAPTURE(rate);
        const auto result = detect(play(melody, 3, rate), rate);
        CHECK(result.texture == SampleTexture::single);
        CHECK(result.pitched > 90);
        const auto notes = notes_in(result);
        REQUIRE(notes.size() == melody.size());
        for (std::size_t i = 0; i < notes.size(); ++i) {
            CAPTURE(i);
            CHECK_THAT(notes[i].note + notes[i].cents / 100, WithinAbs(melody[i].pitch, 0.1));
            CHECK_THAT(static_cast<double>(notes[i].frames.start) / rate, WithinAbs(melody[i].start, 0.05));
            CHECK_THAT(static_cast<double>(notes[i].frames.end) / rate, WithinAbs(melody[i].start + melody[i].length, 0.05));
            CHECK(notes[i].confidence > 80);
        }
        // The segments cover the range without gaps, and the pause is marked.
        CHECK(result.segments.front().kind == SampleSegmentKind::silent);
        CHECK(result.segments.front().frames.start == 0);
        CHECK(result.segments.back().frames.end == 3 * rate);
        for (std::size_t i = 1; i < result.segments.size(); ++i)
            CHECK(result.segments[i].frames.start == result.segments[i - 1].frames.end);
        CHECK(result.total == result.segments.size());
    }
}

TEST_CASE("A vibrato stays one note and a selection keeps the frames of the asset", "[audio][sample-notes]") {
    constexpr unsigned rate = 48'000;
    const auto audio = play({{0.1, 1.2, 62, 0.5}, {1.5, 0.4, 57}}, 2, rate);
    CHECK(notes_in(detect(audio, rate)).size() == 2);
    const auto part = detect_sample_notes(audio, rate, 1, {65'000, 96'000});
    const auto notes = notes_in(part);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].note == 57);
    CHECK_THAT(static_cast<double>(notes[0].frames.start), WithinAbs(72'000, 1'500));

    // The same audio on both channels reads the same.
    std::vector<float> stereo;
    for (const auto sample : audio) stereo.insert(stereo.end(), {sample, sample});
    CHECK(notes_in(detect_sample_notes(stereo, rate, 2, {0, audio.size()})).size() == 2);
}

TEST_CASE("Chords, noise and silence report no notes", "[audio][sample-notes]") {
    constexpr unsigned rate = 48'000;
    for (const auto& chord : {std::vector<double>{60, 64, 67}, {57, 60, 64}, {48, 55}, {60, 64, 67, 70}}) {
        std::vector<Played> notes;
        for (const auto pitch : chord) notes.push_back({0.1, 1.5, pitch});
        const auto result = detect(play(notes, 1.8, rate), rate);
        CAPTURE(chord.size(), chord[1], result.pitched);
        CHECK(result.texture == SampleTexture::unclear);
        CHECK(result.segments.empty());
    }
    std::mt19937 random(7);
    std::uniform_real_distribution<float> level(-0.3f, 0.3f);
    std::vector<float> noise(rate);
    for (auto& sample : noise) sample = level(random);
    CHECK(detect(noise, rate).texture == SampleTexture::unclear);

    const auto silence = detect(std::vector<float>(rate), rate);
    CHECK(silence.texture == SampleTexture::silent);
    REQUIRE(silence.segments.size() == 1);
    CHECK(silence.segments[0].kind == SampleSegmentKind::silent);
    CHECK(silence.segments[0].frames.end == rate);
    CHECK(detect(std::vector<float>(3, 0.5f), rate).total == 1); // Shorter than one analysis step.
}

TEST_CASE("Sample note ranges are bounded and cancellable", "[audio][sample-notes]") {
    const std::vector<float> audio(8'000 * (sample_notes_max_seconds + 1));
    CHECK_THROWS_AS(detect_sample_notes(audio, 8'000, 1, {5, 5}), Error);
    CHECK_THROWS_AS(detect_sample_notes(audio, 8'000, 1, {0, audio.size() + 1}), Error);
    CHECK_THROWS_AS(detect_sample_notes(audio, 8'000, 1, {0, audio.size()}), Error);
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(detect_sample_notes(audio, 8'000, 1, {0, 8'000}, stop.get_token()), AudioCancelled);
}

TEST_CASE("A notes job reads an asset of a revision and belongs to its owner", "[audio][sample-notes]") {
    constexpr unsigned rate = 44'100;
    const auto content = AssetMedia::create(rate, 1, play({{0.1, 0.5, 69}}, 0.8, rate));
    Project project{"Notes", 120'000, 3, {}};
    project.assets.push_back({{1}, "Voice", content->metadata(), content});
    project.assets.push_back({{2}, "Lost", content->metadata()});
    AudioJobs jobs(kj::test::devices());
    CHECK_THROWS_AS(jobs.submit_notes("owner", "unknown", project, {"session", 4, {9}}, {}), Error);
    CHECK_THROWS_AS(jobs.submit_notes("owner", "lost", project, {"session", 4, {2}}, {}), Error);
    CHECK_THROWS_AS(jobs.submit_notes("owner", "range", project, {"session", 4, {1}}, FrameRange{0, 1'000'000}), Error);
    jobs.submit_notes("owner", "notes", project, {"session", 4, {1}}, {});
    CHECK_THROWS_AS(jobs.status("other", "notes", AudioJobKind::analysis), Error);
    auto job = jobs.status("owner", "notes", AudioJobKind::analysis);
    for (const auto deadline = AudioJobs::Clock::now() + std::chrono::seconds(20);
         (job.state == AudioJobState::queued || job.state == AudioJobState::running) && AudioJobs::Clock::now() < deadline;
         job = jobs.status("owner", "notes", AudioJobKind::analysis)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(job.state == AudioJobState::completed);
    CHECK_FALSE(job.render);
    REQUIRE(job.sample);
    CHECK(job.sample->base_revision == 4);
    CHECK(job.sample->asset.value == 1);
    CHECK((job.listening_key == "notes")); // Catch2 on MSVC cannot print a string_view.
    REQUIRE(job.listening);
    CHECK(job.listening->starts_with("{\"algorithm\":\"sample-notes\",\"version\":1,\"startFrame\":0,\"endFrame\":35280,"
                                     "\"sampleRateHz\":44100,\"texture\":\"single\","));
    CHECK(job.listening->find("{\"kind\":\"note\",\"startFrame\":") != std::string::npos);
    CHECK(job.listening->find("\"note\":69,\"cents\":") != std::string::npos);
    CHECK(job.listening->ends_with("}]}"));
}
