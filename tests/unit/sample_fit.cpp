#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/combine.hpp>
#include <kj/fit.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_diff.hpp>

#include "../test_devices.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <sstream>
#include <thread>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
constexpr unsigned rate = 44'100;

// A voice-like line: one note per beat, with harmonics and a soft edge.
std::vector<float> sing(const std::vector<double>& pitches, double beat) {
    std::vector<float> audio(static_cast<std::size_t>(static_cast<double>(pitches.size()) * beat * rate));
    for (std::size_t n = 0; n < pitches.size(); ++n) {
        const auto first = static_cast<std::size_t>(static_cast<double>(n) * beat * rate), count = static_cast<std::size_t>(beat * 0.92 * rate);
        const auto hz = 440 * std::exp2((pitches[n] - 69) / 12);
        for (std::size_t i = 0; i < count && first + i < audio.size(); ++i) {
            const auto t = static_cast<double>(i) / rate;
            double sum = 0;
            for (int h = 1; h <= 6; ++h) sum += std::sin(2 * std::numbers::pi * h * hz * t) / h;
            audio[first + i] = static_cast<float>(0.2 * sum * std::min({1.0, t / 0.02, (beat * 0.92 - t) / 0.03}));
        }
    }
    return audio;
}

// C, A minor, F, G as chords of one bar at 120 BPM under an audio item on the second track.
struct Scene {
    std::unique_ptr<Session> session;
    AudioAssetId asset;
    TrackId keys, voice;
    AudioRegionId item;
    const Project& project() const { return *session->snapshot().project; }
    void commit(std::vector<Command> commands) { session->commit(session->snapshot().revision, commands); }
};
Scene scene(std::vector<float> audio) {
    Scene s;
    s.session = std::make_unique<Session>(Project{"Fit", 120'000, 1, {}}, test::devices());
    const auto run = [&](std::vector<Command> commands) { return s.session->commit(s.session->snapshot().revision, commands).created; };
    s.keys = {run({AddTrack{"Keys"}}).front()};
    s.voice = {run({AddTrack{"Voice"}}).front()};
    run({AssignInstrument{s.keys, "kj.poly-synth"}});
    std::ostringstream batch;
    batch << "KJ-EDIT 1\nsources.add \"Chords\" 15360\n";
    std::istringstream in(batch.str());
    s.session->commit(s.session->snapshot().revision, read_batch(in));
    const auto source = std::to_string(s.project().sources.back().id.value);
    std::ostringstream notes;
    notes << "KJ-EDIT 1\n";
    int bar = 0;
    for (const auto& chord : {std::array{48, 60, 64, 67}, std::array{45, 57, 60, 64}, std::array{41, 57, 60, 65}, std::array{43, 59, 62, 67}}) {
        for (const auto pitch : chord) notes << "sources.add-note " << source << ' ' << bar * 3840 << " 3800 " << pitch << " 90\n";
        ++bar;
    }
    notes << "clips.place-source " << source << ' ' << s.keys.value << " \"Chords\" 0\n";
    std::istringstream more(notes.str());
    s.session->commit(s.session->snapshot().revision, read_batch(more));
    const auto content = AssetMedia::create(rate, 1, std::move(audio));
    run({AdmitAudioAsset{"Voice", content}});
    s.asset = s.project().assets.back().id;
    s.item = {run({AddAudioRegion{s.voice, s.asset, {}, 0, content->metadata().frames}}).front()};
    return s;
}
const std::vector<double> melody{67, 64, 72, 67, 69, 64, 60, 69, 65, 69, 72, 65, 67, 71, 74, 67};
std::vector<float> shifted(double semitones, double beat = 0.5) {
    auto notes = melody;
    for (auto& note : notes) note += semitones;
    return sing(notes, beat);
}
FitReport fit(const Scene& s, FitRequest request = {}) {
    request.region = s.item;
    return fit_item(s.project(), request, test::devices());
}

} // namespace

TEST_CASE("A confirmed tempo is one undo step and survives file and merge", "[unit]") {
    auto s = scene(shifted(0));
    const auto before = s.project();
    const auto id = std::to_string(s.asset.value);
    std::istringstream batch("KJ-EDIT 1\nassets.set-tempo " + id + " 92500 1200 3\n");
    s.session->commit(s.session->snapshot().revision, read_batch(batch));
    const AssetTempo expected{92'500, 1'200, 3};
    REQUIRE(s.project().assets.back().tempo == expected);
    const auto diff = diff_projects(before, s.project());
    REQUIRE(diff.changes.size() == 1);
    REQUIRE(diff.changes[0].fields.size() == 1);
    CHECK(diff.changes[0].fields[0].name == "tempo");
    CHECK(diff.changes[0].fields[0].after == "\"92500:1200:3\"");
    std::stringstream file;
    write_project(file, s.project());
    CHECK(read_project(file).assets.back().tempo == expected);
    // Theirs confirmed a tempo, ours did something else: both stay.
    auto ours = before;
    ours.tracks[0].name = "Piano";
    const auto plan = combine_projects(before, ours, s.project(), {});
    CHECK(plan.conflicts.empty());
    REQUIRE(plan.steps.size() == 1);
    CHECK(plan.steps[0].record == "assets.set-tempo " + id + " 92500 1200 3");
    s.session->undo(s.session->snapshot().revision);
    CHECK(!s.project().assets.back().tempo);
    s.commit({SetAssetTempo{s.asset, expected}});
    s.commit({ClearAssetTempo{s.asset}});
    CHECK(!s.project().assets.back().tempo);
    CHECK_THROWS_AS(s.commit({SetAssetTempo{s.asset, {92'500, 100'000'000, 4}}}), Error);
    CHECK_THROWS_AS(s.commit({SetAssetTempo{s.asset, {0, 0, 4}}}), Error);
    CHECK_THROWS_AS(s.commit({SetAssetTempo{s.asset, {92'500, 0, 0}}}), Error);
    CHECK_THROWS_AS(s.commit({SetAssetTempo{{999}, expected}}), Error);
}

TEST_CASE("Fit leaves alone what already fits and never changes the project", "[audio][sample-fit]") {
    const auto s = scene(shifted(0));
    const auto before = s.project();
    const auto report = fit(s);
    CHECK((report.notes.answer == FitAnswer::fits));
    CHECK(report.notes.proposals.empty());
    CHECK(report.change(0) == report.current);
    CHECK(report.tracks == std::vector<std::uint64_t>{s.keys.value});
    CHECK(s.project() == before);
}

TEST_CASE("Fit finds the transposition, shows the clashes and applies in one step", "[audio][sample-fit]") {
    auto s = scene(shifted(-2));
    const auto report = fit(s);
    CHECK((report.notes.answer == FitAnswer::some_clashes || report.notes.answer == FitAnswer::many_clashes));
    REQUIRE(!report.notes.proposals.empty());
    CHECK(report.notes.proposals.size() <= 3);
    CHECK(report.notes.proposals.front() == 2);
    REQUIRE(!report.notes.clashes.empty());
    CHECK(report.clash_ticks.size() == 2 * report.notes.clashes.size());
    CHECK(report.notes.clashes.front().track == s.keys.value);
    std::size_t left{};
    find_clashes(report.sample, report.base, 2, report.accent, &left);
    CHECK(left < report.notes.total_clashes);
    std::ostringstream out;
    write_fit(out, s.project(), report);
    CHECK(out.str().starts_with("{\"algorithm\":\"sample-fit\",\"version\":1,\"region\":\"" + std::to_string(s.item.value) + "\""));
    CHECK(out.str().find("\"code\":\"clashes\"") != std::string::npos);
    CHECK(out.str().find("error") == std::string::npos);
    // The advice after applying it: nothing more to do.
    const auto change = report.change(2);
    const auto before = s.project();
    const auto heard = fit_preview(before, s.item, change, {});
    CHECK(find_region(heard, s.item)->pitch == change.pitch);
    CHECK(s.project() == before);
    s.commit({SetRegionTimePitch{s.item, change.stretch, change.pitch}});
    CHECK((fit(s).notes.answer == FitAnswer::fits));
    s.session->undo(s.session->snapshot().revision);
    CHECK(find_region(s.project(), s.item)->pitch == 0);
}

TEST_CASE("Fit corrects the tuning apart from the transposition", "[audio][sample-fit]") {
    const auto report = fit(scene(shifted(-0.35)));
    REQUIRE(report.notes.cents);
    CHECK_THAT(*report.notes.cents, WithinAbs(35, 6));
    CHECK(std::abs(report.change(0).pitch - 35) <= 6);
}

TEST_CASE("Fit follows a confirmed tempo and only mentions a proposed one", "[audio][sample-fit]") {
    auto s = scene(shifted(0, 0.6)); // 100 BPM in a project at 120
    const auto unknown = fit(s);
    CHECK(!unknown.tempo.applied);
    CHECK(unknown.change(0).stretch == unit_stretch);
    const auto asked = fit(s, {{}, {}, 100'000});
    CHECK(asked.tempo.applied);
    REQUIRE(asked.tempo.stretch);
    CHECK_THAT(*asked.tempo.stretch / double(unit_stretch), WithinAbs(100.0 / 120, 0.001));
    s.commit({SetAssetTempo{s.asset, {100'000, 0, 4}}});
    const auto report = fit(s);
    CHECK((report.tempo.basis == FitTempoBasis::confirmed));
    CHECK(report.change(0).stretch == *asked.tempo.stretch);
    CHECK(report.change(0).start.value == 0);
    CHECK((report.notes.answer == FitAnswer::fits));
}

TEST_CASE("Fit cannot tell about noise, an empty base or an unknown track", "[audio][sample-fit]") {
    std::mt19937 random(3);
    std::uniform_real_distribution<float> noise(-0.4f, 0.4f);
    std::vector<float> hiss(4 * rate);
    for (auto& sample : hiss) sample = noise(random);
    const auto drums = scene(hiss);
    const auto report = fit(drums);
    CHECK((report.notes.answer == FitAnswer::not_assessable));
    CHECK((report.notes.gap == FitGap::sample_unpitched));
    CHECK(report.notes.proposals.empty());
    auto alone = scene(shifted(0));
    CHECK_THROWS_AS(fit(alone, {{}, {TrackId{999}}, 0}), Error);
    alone.commit({SetTrackMute{alone.keys, true}});
    CHECK((fit(alone).notes.gap == FitGap::base_unpitched));
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(fit_item(alone.project(), {alone.item}, test::devices(), nullptr, stop.get_token()), AudioCancelled);
}

TEST_CASE("A fit job reads an item of a revision", "[audio][sample-fit]") {
    const auto s = scene(shifted(-2));
    AudioJobs jobs(test::devices());
    jobs.submit_fit("owner", "fit", s.session->snapshot().project, {"session", 4, s.asset, s.item}, {s.item}, nullptr);
    auto job = jobs.status("owner", "fit", AudioJobKind::analysis);
    for (const auto deadline = AudioJobs::Clock::now() + std::chrono::seconds(30);
         (job.state == AudioJobState::queued || job.state == AudioJobState::running) && AudioJobs::Clock::now() < deadline;
         job = jobs.status("owner", "fit", AudioJobKind::analysis)) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    REQUIRE(job.state == AudioJobState::completed);
    CHECK((job.listening_key == "fit"));
    REQUIRE(job.listening);
    CHECK(job.listening->find("\"proposals\":[{\"semitones\":2,") != std::string::npos);
}

TEST_CASE("A recording plays with a click on each beat of its tempo", "[audio][sample-fit]") {
    const auto content = AssetMedia::create(rate, 1, std::vector<float>(2 * rate));
    AudioAsset asset{{1}, "Silence", content->metadata(), content};
    const auto note = prepare_asset_audition(asset, rate, {FrameRange{rate / 2, 2 * rate}, AssetTempo{120'000, 0, 4}});
    REQUIRE(note.frames == 3 * rate / 2);
    std::vector<float> heard(static_cast<std::size_t>(note.frames));
    note.add(0, heard);
    const auto peak = [&](double from, double to) {
        float most = 0;
        for (auto i = static_cast<std::size_t>(from * rate); i < static_cast<std::size_t>(to * rate); ++i) most = std::max(most, std::abs(heard[i]));
        return most;
    };
    for (const double beat : {0.0, 0.5, 1.0}) {
        CHECK(peak(beat, beat + 0.02) > 0.15f);
        CHECK(peak(beat + 0.05, beat + 0.45) == 0.0f);
    }
    CHECK_THROWS_AS(prepare_asset_audition(asset, rate, {FrameRange{5, 5}, {}}), Error);
}
