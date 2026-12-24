#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/sample_analysis.hpp>

#include "../test_devices.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <random>
#include <sstream>
#include <thread>
#include <tuple>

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

SampleView whole(const std::vector<float>& audio, unsigned rate) { return {audio, rate, 1, {0, audio.size()}}; }

SampleNotes detect(const std::vector<float>& audio, unsigned rate) { return detect_sample_notes(whole(audio, rate)); }

std::vector<SampleSegment> notes_in(const SampleNotes& result) {
    std::vector<SampleSegment> notes;
    for (const auto& segment : result.segments)
        if (segment.kind == SampleSegmentKind::note) notes.push_back(segment);
    return notes;
}

} // namespace

TEST_CASE("Sample notes match a known melody at every rate", "[audio][sample-analysis]") {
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

TEST_CASE("A vibrato stays one note and a selection keeps the frames of the asset", "[audio][sample-analysis]") {
    constexpr unsigned rate = 48'000;
    const auto audio = play({{0.1, 1.2, 62, 0.5}, {1.5, 0.4, 57}}, 2, rate);
    CHECK(notes_in(detect(audio, rate)).size() == 2);
    const auto part = detect_sample_notes({audio, rate, 1, {65'000, 96'000}});
    const auto notes = notes_in(part);
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].note == 57);
    CHECK_THAT(static_cast<double>(notes[0].frames.start), WithinAbs(72'000, 1'500));

    // The same audio on both channels reads the same.
    std::vector<float> stereo;
    for (const auto sample : audio) stereo.insert(stereo.end(), {sample, sample});
    CHECK(notes_in(detect_sample_notes({stereo, rate, 2, {0, audio.size()}})).size() == 2);
}

TEST_CASE("Chords, noise and silence report no notes", "[audio][sample-analysis]") {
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

TEST_CASE("Sample note ranges are bounded and cancellable", "[audio][sample-analysis]") {
    const std::vector<float> audio(8'000 * (sample_analysis_max_seconds + 1));
    CHECK_THROWS_AS(analyze_sample({audio, 8'000, 1, {5, 5}}), Error);
    CHECK_THROWS_AS(analyze_sample({audio, 8'000, 1, {0, audio.size() + 1}}), Error);
    CHECK_THROWS_AS(analyze_sample({audio, 8'000, 1, {0, audio.size()}}), Error);
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(analyze_sample({audio, 8'000, 1, {0, 8'000}}, stop.get_token()), AudioCancelled);
}

TEST_CASE("Known melodies rank their key first, with other candidates and a transposition", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    const std::vector<double> major{0, 0, 7, 7, 9, 9, 7, 5, 5, 4, 4, 2, 2, 0}, minor{0, 2, 3, 5, 7, 8, 7, 3, 0, -1, 0, 7, 3, 0};
    for (const int tonic : {0, 3, 10}) {
        for (const auto scale : {SampleScale::major, SampleScale::minor}) {
            CAPTURE(tonic, sample_key_name(tonic, scale));
            std::vector<Played> melody;
            for (const auto step : scale == SampleScale::major ? major : minor)
                melody.push_back({0.25 * static_cast<double>(melody.size()), 0.25, 60 + tonic + step + 0.2}); // 20 cents sharp
            const auto audio = play(melody, 3.6, rate);
            const auto keys = detect_sample_keys(whole(audio, rate));
            REQUIRE(keys.candidates.size() == 6);
            CHECK(keys.candidates[0].tonic == tonic);
            CHECK(keys.candidates[0].scale == scale);
            CHECK(keys.candidates[1].score <= keys.candidates[0].score);
            CHECK_THAT(keys.tuning, WithinAbs(20, 5));
            const auto shift = suggest_transposition(keys, (tonic + 2) % 12, scale);
            REQUIRE(shift);
            CHECK(shift->semitones == 2);
            CHECK_THAT(shift->cents, WithinAbs(-20, 5));
            CHECK(shift->score > shift->original);
            CHECK(suggest_transposition(keys, tonic, scale)->semitones == 0);
        }
    }
}

TEST_CASE("An ambiguous sample keeps several keys and an unpitched one has none", "[audio][sample-analysis]") {
    constexpr unsigned rate = 48'000;
    // Two notes fit many keys.
    const auto fifth = detect_sample_keys(whole(play({{0, 0.5, 60}, {0.5, 0.5, 67}, {1, 0.5, 60}, {1.5, 0.5, 67}}, 2, rate), rate));
    REQUIRE(fifth.candidates.size() == 6);
    CHECK(fifth.ambiguous);
    CHECK(fifth.candidates[0].score - fifth.candidates[1].score < 10);

    std::mt19937 random(7);
    std::uniform_real_distribution<float> level(-0.3f, 0.3f);
    std::vector<float> noise(2 * rate);
    for (auto& sample : noise) sample = level(random);
    const auto none = detect_sample_keys(whole(noise, rate));
    CHECK(none.candidates.empty());
    CHECK_FALSE(suggest_transposition(none, 0, SampleScale::major));
    CHECK(detect_sample_keys(whole(std::vector<float>(rate), rate)).candidates.empty());
}

TEST_CASE("Where a melody comes to rest decides between keys with the same notes", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    // The white keys, once settling on A and once on C.
    const std::vector<double> steps{64, 65, 67, 69, 71, 72, 71, 69, 67, 65, 64, 62};
    for (const auto& [rests, tonic, scale] : {std::tuple{std::array{69.0, 64.0}, 9, SampleScale::minor}, std::tuple{std::array{60.0, 67.0}, 0, SampleScale::major}}) {
        std::vector<Played> melody;
        double at = 0;
        const auto sing = [&](double pitch, double length) { melody.push_back({at, length, pitch}), at += length; };
        for (const auto step : steps) sing(step, 0.2);
        sing(rests[1], 0.7);
        at += 0.3;
        for (const auto step : steps) sing(step, 0.2);
        sing(rests[1], 0.3);
        sing(rests[0], 0.9);
        const auto audio = play(melody, at + 0.3, rate);
        const auto keys = detect_sample_keys(whole(audio, rate));
        REQUIRE_FALSE(keys.candidates.empty());
        CAPTURE(tonic, sample_key_name(keys.candidates[0].tonic, keys.candidates[0].scale));
        CHECK(keys.candidates[0].tonic == tonic);
        CHECK(keys.candidates[0].scale == scale);
        CHECK(keys.sections.size() == 1);
        CHECK(keys.sections[0].frames == FrameRange{0, audio.size()});
    }
}

TEST_CASE("A sample that changes key reports each stretch", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    const std::vector<double> steps{0, 4, 7, 9, 7, 5, 4, 2, 0, 5, 4, 2, 7, 0};
    std::vector<Played> melody;
    for (int part = 0; part < 2; ++part)
        for (const auto step : steps) melody.push_back({0.4 * static_cast<double>(melody.size()), 0.4, 60 + part + step});
    const auto audio = play(melody, 11.5, rate);
    const auto keys = detect_sample_keys({audio, rate, 1, {100, audio.size()}});
    REQUIRE(keys.sections.size() == 2);
    CHECK(keys.sections[0].key.tonic == 0);
    CHECK(keys.sections[1].key.tonic == 1);
    CHECK(keys.sections[0].frames.start == 100);
    CHECK(keys.sections[0].frames.end == keys.sections[1].frames.start);
    CHECK(keys.sections[1].frames.end == audio.size());
    CHECK_THAT(static_cast<double>(keys.sections[1].frames.start) / rate, WithinAbs(5.6, 0.5));
}

TEST_CASE("Phrases end at pauses and their cuts keep the attack", "[audio][sample-analysis]") {
    constexpr unsigned rate = 48'000;
    // Two phrases of three notes, a 90 ms gap inside the first one, and a 10 ms click in the pause.
    auto audio = play({{0.2, 0.3, 60}, {0.59, 0.3, 62}, {0.89, 0.3, 64}, {1.8, 0.3, 65}, {2.1, 0.3, 64}, {2.4, 0.4, 60}}, 3, rate);
    for (std::size_t i = 0; i < rate / 100; ++i) audio[static_cast<std::size_t>(1.5 * rate) + i] = 0.2f;
    const auto result = detect_sample_phrases(whole(audio, rate));
    REQUIRE(result.phrases.size() == 2);
    CHECK_THAT(static_cast<double>(result.phrases[0].start) / rate, WithinAbs(0.2, 0.01));
    CHECK_THAT(static_cast<double>(result.phrases[0].end) / rate, WithinAbs(1.19, 0.03));
    CHECK_THAT(static_cast<double>(result.phrases[1].start) / rate, WithinAbs(1.8, 0.01));
    REQUIRE(result.cuts.size() == 1);
    CHECK(result.cuts[0].kind == SampleCutKind::phrase);
    CHECK(result.cuts[0].frame == result.phrases[1].start);
    CHECK(std::abs(audio[result.cuts[0].frame]) < 0.02f);
    CHECK(detect_sample_phrases(whole(audio, rate), 0.05).phrases.size() == 3);

    // The full analysis adds the note starts, weaker than a phrase.
    const auto all = analyze_sample(whole(audio, rate));
    CHECK(all.cuts.phrases == result.phrases);
    CHECK(all.cuts.cuts.size() == 5);
    CHECK(all.cuts.total == 5);
    CHECK(std::ranges::is_sorted(all.cuts.cuts, {}, &SampleCut::frame));
    constexpr std::array starts{0.59, 0.89, 1.8, 2.1, 2.4};
    for (std::size_t i = 0; i < starts.size(); ++i)
        CHECK_THAT(static_cast<double>(all.cuts.cuts[i].frame) / rate, WithinAbs(starts[i], 0.008));
    for (const auto& cut : all.cuts.cuts) CHECK((cut.strength >= 50) == (cut.kind == SampleCutKind::phrase));
}

TEST_CASE("A loop reports its tempo, its length in beats and its first beat", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    for (const double bpm : {92.0, 120.0, 140.0}) {
        CAPTURE(bpm);
        const auto beat = 60 / bpm;
        std::vector<Played> hits;
        for (int i = 0; i < 16; ++i) hits.push_back({i * beat / 2, 0.08, i % 2 ? 60.0 : 72.0});
        const auto tempos = analyze_sample(whole(play(hits, 8 * beat, rate), rate)).tempos;
        REQUIRE_FALSE(tempos.empty());
        CHECK_THAT(tempos[0].bpm, WithinAbs(bpm, 0.01));
        CHECK(tempos[0].beats == 8);
        CHECK(tempos[0].first_beat == 0);
        CHECK(tempos[0].confidence > 40);
    }
    CHECK(analyze_sample(whole(play({{0, 1.5, 60}}, 3, rate), rate)).tempos.empty()); // One held note has no beat.
}

TEST_CASE("An asset job reads an asset of a revision and belongs to its owner", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    const auto content = AssetMedia::create(rate, 1, play({{0.1, 0.5, 69}}, 0.8, rate));
    Project project{"Notes", 120'000, 3, {}};
    project.assets.push_back({{1}, "Voice", content->metadata(), content});
    project.assets.push_back({{2}, "Lost", content->metadata()});
    AudioJobs jobs(kj::test::devices());
    CHECK_THROWS_AS(jobs.submit_sample("owner", "unknown", project, {"session", 4, {9}}, {}), Error);
    CHECK_THROWS_AS(jobs.submit_sample("owner", "lost", project, {"session", 4, {2}}, {}), Error);
    CHECK_THROWS_AS(jobs.submit_sample("owner", "range", project, {"session", 4, {1}}, FrameRange{0, 1'000'000}), Error);
    jobs.submit_sample("owner", "voice", project, {"session", 4, {1}}, {});
    CHECK_THROWS_AS(jobs.status("other", "voice", AudioJobKind::analysis), Error);
    auto job = jobs.status("owner", "voice", AudioJobKind::analysis);
    for (const auto deadline = AudioJobs::Clock::now() + std::chrono::seconds(20);
         (job.state == AudioJobState::queued || job.state == AudioJobState::running) && AudioJobs::Clock::now() < deadline;
         job = jobs.status("owner", "voice", AudioJobKind::analysis)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    REQUIRE(job.state == AudioJobState::completed);
    CHECK_FALSE(job.render);
    REQUIRE(job.sample);
    CHECK(job.sample->base_revision == 4);
    CHECK(job.sample->asset.value == 1);
    CHECK((job.listening_key == "sample")); // Catch2 on MSVC cannot print a string_view.
    REQUIRE(job.listening);
    CHECK(job.listening->starts_with("{\"algorithm\":\"sample-analysis\",\"version\":2,\"startFrame\":0,\"endFrame\":35280,"
                                     "\"sampleRateHz\":44100,\"notes\":{\"texture\":\"single\","));
    CHECK(job.listening->find("{\"kind\":\"note\",\"startFrame\":") != std::string::npos);
    CHECK(job.listening->find("\"note\":69,\"cents\":") != std::string::npos);
    CHECK(job.listening->ends_with("]}}"));
}

namespace {

// Noise bursts with a strong low hit on the first beat of each bar.
std::vector<float> beat_loop(double bpm, unsigned beats, unsigned per_bar, unsigned rate, double lead = 0) {
    const auto beat = 60 / bpm;
    std::vector<float> audio(static_cast<std::size_t>(std::llround((lead + beats * beat) * rate)));
    std::mt19937 random(7);
    std::uniform_real_distribution<double> noise(-1, 1);
    for (unsigned half = 0; half < 2 * beats; ++half) {
        const auto first = static_cast<std::size_t>((lead + half * beat / 2) * rate);
        const auto strong = half % (2 * per_bar) == 0, on_beat = half % 2 == 0;
        for (std::size_t i = 0; i < rate / 8 && first + i < audio.size(); ++i) {
            const auto t = static_cast<double>(i) / rate;
            audio[first + i] += static_cast<float>((on_beat ? 0.3 : 0.12) * noise(random) * std::exp(-60 * t) +
                                                   (strong ? 0.6 : on_beat ? 0.25 : 0) * std::sin(2 * std::numbers::pi * 60 * t) * std::exp(-18 * t));
        }
    }
    return audio;
}

unsigned notes_of(std::initializer_list<int> pitches) {
    unsigned set = 0;
    for (const auto pitch : pitches) set |= 1u << (pitch % 12);
    return set;
}

} // namespace

TEST_CASE("A loop that only holds whole bars of three reports them", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    const auto tempos = analyze_sample(whole(beat_loop(120, 18, 3, rate), rate)).tempos;
    REQUIRE(!tempos.empty());
    CHECK_THAT(tempos.front().bpm, WithinAbs(120, 0.5));
    CHECK(tempos.front().beats == 18);
    CHECK(tempos.front().beats_per_bar == 3);
}

TEST_CASE("File names and loop data suggest a tempo", "[audio][sample-analysis]") {
    CHECK(sample_tempo_hints("Vocal 92bpm.wav", {}) == std::vector<double>{92});
    CHECK(sample_tempo_hints("Vocal_174.5 BPM", {}) == std::vector<double>{174.5});
    CHECK(sample_tempo_hints("Take 3", {}).empty());
    CHECK(sample_tempo_hints("Loop 7000bpm", {}).empty());
    std::vector<std::uint8_t> broken{'R', 'I', 'F', 'F', 0xff, 0xff, 0xff, 0xff, 'W', 'A', 'V', 'E', 'a', 'c', 'i', 'd', 0xff, 0xff, 0xff, 0x7f, 1};
    CHECK(sample_tempo_hints("x", broken).empty());
}

TEST_CASE("A confirmed tempo turns frames into bars and beats", "[audio][sample-analysis]") {
    constexpr unsigned rate = 48'000;
    const SampleGrid grid{120, 12'000, 4}; // A beat lasts 24,000 frames.
    CHECK(sample_position(grid, 12'000, rate).bar == 1);
    CHECK_THAT(sample_position(grid, 12'000, rate).beat, WithinAbs(1, 0.001));
    CHECK(sample_position(grid, 12'000 + 4 * 24'000 + 12'000, rate).bar == 2);
    CHECK_THAT(sample_position(grid, 12'000 + 4 * 24'000 + 12'000, rate).beat, WithinAbs(1.5, 0.001));
    CHECK(sample_position(grid, 0, rate).bar == 0); // A pickup lies before bar 1.
    CHECK_THAT(sample_position(grid, 0, rate).beat, WithinAbs(4.5, 0.001));
}

TEST_CASE("Five notes list every scale that holds them", "[audio][sample-analysis]") {
    std::array<double, 12> heard{};
    for (const auto pitch : {9, 0, 2, 4, 7}) heard[static_cast<std::size_t>(pitch)] = 1; // A C D E G
    const auto scales = fit_sample_scales(heard);
    for (const int root : {0, 5, 7}) { // C, F and G major
        CAPTURE(root);
        const auto found = std::ranges::find_if(scales, [&](const auto& s) { return s.root == root && !s.harmonic_minor; });
        REQUIRE(found != scales.end());
        CHECK_THAT(found->inside, WithinAbs(100, 0.01));
        CHECK(found->outside == 0);
        CHECK(std::popcount(found->unused) == 2);
    }
    const auto c = std::ranges::find_if(scales, [](const auto& s) { return s.root == 0 && !s.harmonic_minor; });
    CHECK(c->unused == notes_of({5, 11}));
    CHECK(std::ranges::is_sorted(scales, std::ranges::greater{}, [](const auto& s) { return std::lround(s.inside); }));
    const auto names = sample_scale_names(0, false);
    CHECK(names.front() == "C major");
    CHECK(std::ranges::find(names, "A minor") != names.end());
    CHECK(std::ranges::find(names, "D dorian") != names.end());
    CHECK(fit_sample_scales({}).empty());
}

TEST_CASE("A summary gives phrases in bars and pages them", "[audio][sample-analysis]") {
    constexpr unsigned rate = 44'100;
    // Two phrases of a bar each at 120 BPM, two bars apart.
    const auto audio = play({{0.0, 0.5, 60}, {0.5, 0.5, 62}, {1.0, 0.8, 64}, {4.0, 0.5, 67}, {4.5, 1.3, 65}}, 7, rate);
    SampleContext context;
    context.grid = SampleGrid{120, 0, 4};
    const auto result = analyze_sample(whole(audio, rate), context);
    const auto phrases = summarize_phrases(result);
    REQUIRE(phrases.size() == 2);
    CHECK(phrases[0].lowest == 60);
    CHECK(phrases[0].highest == 64);
    REQUIRE(!phrases[1].bars.empty());
    CHECK(phrases[1].bars.front().bar == 3);
    CHECK(phrases[1].bars.front().notes.front().first == 65);
    std::ostringstream page, all;
    write_sample_analysis(page, result, SamplePage{0, 1});
    CHECK(page.str().find("\"summary\":{\"total\":2,\"offset\":0,\"nextOffset\":1,") != std::string::npos);
    CHECK(page.str().find("\"segments\":[]") != std::string::npos);
    write_sample_analysis(all, result);
    CHECK(all.str().size() > page.str().size());
    CHECK(all.str().find("\"confirmed\":{\"bpm\":120") != std::string::npos);
}
