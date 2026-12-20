#include "../test_devices.hpp"
#include <kj/api.hpp>
#include <kj/audio_jobs.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <numbers>
#include <thread>

namespace {
using namespace kj;
using namespace std::chrono_literals;
using Catch::Matchers::WithinAbs;

Project score() {
    MidiClip clip{{2}, "Tone", {100}, {4000}, {1}};
    MidiSource source{{1}, "Tone", {4000}, {
        {{3}, {{0}, {3000}, 69, 100}},
        {{4}, {{200}, {500}, 57, 78}}}};
    return {"Tones", 120'000, 6, {{{1}, "Instrument", {std::move(clip)}}}, {std::move(source)}, 2};
}

TEST_CASE("Stereo PCM counts frames and measures independent aligned channels", "[audio]") {
    const OfflineAudio audio{48'000, {}, {32767, 0, 0, -32768, 0, 0, 0, 0}, true};
    REQUIRE(audio.frame_count() == 4);
    const AnalysisConfig request{{}, 2};
    const auto l = analyze_signal(audio, request, {}, 0);
    const auto r = analyze_signal(audio, request, {}, 1);
    CHECK(l.peak == 1);
    CHECK(r.peak == 1);
    CHECK(l.rms == 0.5);
    CHECK(r.rms == 0.5);
    CHECK(l.peak_frame == 0);
    CHECK(r.peak_frame == 1);
    CHECK(l.saturation_samples == 1);
    CHECK(r.saturation_samples == 1);
    REQUIRE(l.waveform.size() == 2);
    REQUIRE(r.waveform.size() == 2);
    CHECK(l.waveform[0].maximum == 1);
    CHECK(r.waveform[0].minimum == -1);
    CHECK(l.waveform[0].frames.end == r.waveform[0].frames.end);
    CHECK_THROWS_AS(analyze_signal(audio, request, {}, 2), Error);
}

AudioJobInfo finished(AudioJobs& jobs, const std::string& id, AudioJobKind kind) {
    const auto deadline = AudioJobs::Clock::now() + 5s;
    while (AudioJobs::Clock::now() < deadline) {
        auto state = jobs.status("owner", id, kind);
        if (state.state != AudioJobState::queued && state.state != AudioJobState::running) return state;
        std::this_thread::sleep_for(1ms);
    }
    FAIL("Job timed out");
    return {};
}

TEST_CASE("PCM16 analysis measures linear amplitude over exact half-open frames", "[audio]") {
    const OfflineAudio audio{48'000, {0, 0, -32768, 0, 32767, 0, 0, 0}};
    const auto silence = analyze_signal(audio, {FrameRange{0, 2}, 12});
    CHECK(silence.peak == 0);
    CHECK(silence.rms == 0);
    CHECK_FALSE(silence.peak_dbfs);
    CHECK_FALSE(silence.rms_dbfs);
    CHECK(silence.waveform.size() == 2);
    const auto impulse = analyze_signal(audio, {FrameRange{0, 4}, 2});
    CHECK(impulse.peak == 1);
    CHECK(impulse.peak_frame == 2);
    CHECK(impulse.rms == 0.5);
    CHECK_THAT(*impulse.rms_dbfs, WithinAbs(-6.020599913279624, 1e-12));
    CHECK(impulse.waveform[0].minimum == 0);
    CHECK(impulse.waveform[0].frames.end == 2);
    CHECK(impulse.waveform[1].minimum == -1);
    CHECK(impulse.waveform[1].maximum == 0);
    CHECK(analyze_signal(audio).saturation_samples == 2);
    const auto positive = analyze_signal(audio, {FrameRange{4, 5}, 0});
    CHECK(positive.peak == 1);
    CHECK(positive.rms == 1);
    CHECK(positive.waveform.empty());
    CHECK_NOTHROW(analyze_signal(audio, {FrameRange{7, 8}, 0}));
    CHECK_THROWS_AS(analyze_signal(audio, {FrameRange{7, 7}, 0}), Error);
    CHECK_THROWS_AS(analyze_signal(audio, {FrameRange{7, 9}, 0}), Error);
    CHECK_THROWS_AS(analyze_signal(audio, {{}, 257}), Error);
    CHECK_THROWS_AS(analyze_signal({48'000, {}}), Error);
}

TEST_CASE("Known constant, calibrated sine and orthogonal tone mix have expected RMS", "[audio]") {
    constexpr double tolerance = 0.00004; // PCM16 quantization and negative normalization.
    const auto constant = analyze_signal({48'000, {8192, 8192, 8192}});
    CHECK_THAT(constant.rms, WithinAbs(8192.0 / 32767, 1e-14));
    CHECK(constant.rms == constant.peak);
    OfflineAudio sine{48'000, {}}, mix{48'000, {}};
    for (unsigned i = 0; i < 480; ++i) {
        const auto phase = 2 * std::numbers::pi * i / 48;
        sine.mono.push_back(static_cast<std::int16_t>(std::lround(32767 * 0.5 * std::sin(phase))));
        mix.mono.push_back(static_cast<std::int16_t>(std::lround(32767 *
            (0.5 * std::sin(phase) + 0.25 * std::sin(2 * phase)))));
    }
    const auto tone = analyze_signal(sine, {{}, 10});
    CHECK_THAT(tone.peak, WithinAbs(0.5, tolerance));
    CHECK_THAT(tone.rms, WithinAbs(0.5 / std::sqrt(2.0), tolerance));
    CHECK_THAT(tone.waveform[3].minimum, WithinAbs(-0.5, tolerance));
    CHECK_THAT(tone.waveform[3].maximum, WithinAbs(0.5, tolerance));
    CHECK_THAT(analyze_signal(mix).rms, WithinAbs(std::sqrt((0.25 + 0.0625) / 2), tolerance));
}

TEST_CASE("Reference excerpts preserve overlap, phase, envelopes and saturation", "[audio]") {
    auto project = score();
    auto& notes = project.sources.front().notes;
    for (std::uint64_t id = 6; id < 16; ++id) {
        auto tone = notes.front();
        tone.id = {id};
        notes.push_back(tone);
    }
    project.next_id = 16;
    validate(project);
    const auto full = render_signal(project, {}, kj::test::devices());
    const auto cut = render_signal(project, {48'000, TickRange{{310}, {850}}}, kj::test::devices());
    REQUIRE(cut.start_frame + cut.audio.mono.size() < full.audio.mono.size());
    CHECK(std::ranges::equal(cut.audio.mono,
        std::span(full.audio.mono).subspan(cut.start_frame, cut.audio.mono.size())));
    CHECK(cut.scheduled_note_frames < full.scheduled_note_frames);
    CHECK(cut.over_range_samples > 0);
    CHECK(analyze_signal(cut.audio).saturation_samples >= cut.over_range_samples);
    CHECK(analyze_signal({48'000, {-32767, 32767}}).saturation_samples == 2);
    CHECK_THROWS_AS(render_signal(project, {48'000, TickRange{{4099}, {4101}}}, kj::test::devices()), Error);
    auto long_score = score();
    long_score.tracks.front().clips.front().length = {kj::max_tick - 100};
    long_score.sources.front().length = {kj::max_tick - 100};
    CHECK_THROWS_AS(render_signal(long_score, {}, kj::test::devices()), Error);
    const auto silent_excerpt = render_signal(long_score, {48'000, TickRange{{kj::max_tick - 200}, {kj::max_tick}}}, kj::test::devices());
    CHECK(analyze_signal(silent_excerpt.audio).peak == 0);
    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS_AS(render_signal(project, {}, kj::test::devices(), stop.get_token()), AudioCancelled);
    CHECK_THROWS_AS(analyze_signal(full.audio, {}, stop.get_token()), AudioCancelled);
}

TEST_CASE("Pinned jobs retain a candidate and the original source through a commit", "[audio]") {
    Session session(score());
    const auto base = session.snapshot();
    const std::vector<Command> edit{EditNote{{3}, {{0}, {3000}, 69, 25}}, AddTrack{"Provisional"}};
    const auto candidate = session.preview(base.revision, edit);
    REQUIRE(candidate.state.project->next_id > base.project->next_id);
    CHECK(session.snapshot().project == base.project);
    CHECK_FALSE(session.can_undo());
    CHECK_FALSE(session.can_redo());

    AudioJobs jobs(kj::test::devices());
    const RenderConfig range{48'000, TickRange{{100}, {300}}};
    jobs.submit_render("owner", "baseline", {base.project, "session", base.revision, {}}, range);
    jobs.submit_render("owner", "candidate", {candidate.state.project, "session", base.revision, "proposal"}, range);
    const auto committed = session.commit(base.revision, edit);
    CHECK_THROWS_AS(session.preview(base.revision, edit), Error);
    jobs.submit_render("owner", "committed", {committed.state.project, "session", committed.state.revision, {}}, range);
    CHECK_THROWS_AS(jobs.status("unrelated", "baseline", AudioJobKind::render), Error);
    for (const auto* id : {"baseline", "candidate", "committed"}) {
        const auto rendered = finished(jobs, id, AudioJobKind::render);
        REQUIRE(rendered.state == AudioJobState::completed);
        if (std::string_view(id) == "candidate") {
            CHECK(rendered.render->base_revision == base.revision);
            CHECK(rendered.render->candidate == "proposal");
        }
        CHECK(jobs.cancel("owner", id, AudioJobKind::render).state == AudioJobState::completed);
        jobs.submit_analysis("owner", std::string(id) + "-stats", id, {{}, 4});
        jobs.release("owner", id, AudioJobKind::render);
        CHECK(finished(jobs, std::string(id) + "-stats", AudioJobKind::analysis).state == AudioJobState::completed);
    }
    const auto baseline = jobs.status("owner", "baseline-stats", AudioJobKind::analysis).analysis;
    const auto proposal = jobs.status("owner", "candidate-stats", AudioJobKind::analysis).analysis;
    const auto actual = jobs.status("owner", "committed-stats", AudioJobKind::analysis).analysis;
    CHECK_THAT(proposal->peak / baseline->peak, WithinAbs(0.25, 0.001));
    CHECK_THAT(proposal->rms / baseline->rms, WithinAbs(0.25, 0.001));
    CHECK(actual->peak == proposal->peak);
    CHECK(actual->rms == proposal->rms);

    const auto expiry = AudioJobs::Clock::now() + AudioJobs::lifetime;
    jobs.sweep(expiry);
    const auto expired = jobs.status("owner", "candidate-stats", AudioJobKind::analysis);
    CHECK(expired.state == AudioJobState::expired);
    CHECK_FALSE(expired.analysis);
    jobs.sweep(expiry + AudioJobs::expiry_notice);
    CHECK_THROWS_AS(jobs.status("owner", "candidate-stats", AudioJobKind::analysis), Error);
}

TEST_CASE("Audio worker enforces aggregate reservations and cancels queued or running work", "[audio]") {
    auto dense = score();
    auto& clip = dense.tracks.front().clips.front();
    clip.start = {};
    clip.length = {230400};
    dense.sources.front().length = clip.length;
    dense.sources.front().notes = {{{3}, {{0}, {230400}, 69, 120}}, {{4}, {{0}, {230400}, 57, 90}}};
    const auto source = std::make_shared<const Project>(dense);
    const RenderSource pinned{source, "session", 1, {}};
    {
        AudioJobs stereo(kj::test::devices());
        const RenderConfig full{192'000, {}, true};
        stereo.submit_render("owner", "stereo", pinned, full);
        CHECK_THROWS_AS(stereo.submit_render("owner", "cannot-fit", pinned, full), Error);
        stereo.cancel("owner", "stereo", AudioJobKind::render);
    }
    {
        AudioJobs jobs(kj::test::devices());
        jobs.submit_render("owner", "big", pinned, {192'000, {}});
        jobs.submit_render("owner", "second", pinned, {192'000, {}});
        CHECK_THROWS_AS(jobs.submit_render("owner", "memory", pinned, {192'000, {}}), Error);
        const RenderConfig short_range{192'000, TickRange{{0}, {100}}};
        jobs.submit_render("owner", "small", pinned, short_range);
        jobs.submit_render("owner", "fourth", pinned, short_range);
        CHECK_THROWS_AS(jobs.submit_render("owner", "busy", pinned, short_range), AudioBusy);
        CHECK(jobs.cancel("owner", "second", AudioJobKind::render).state == AudioJobState::cancelled);
        const auto deadline = AudioJobs::Clock::now() + 3s;
        while (jobs.status("owner", "big", AudioJobKind::render).state == AudioJobState::queued &&
               AudioJobs::Clock::now() < deadline) std::this_thread::yield();
        REQUIRE(jobs.status("owner", "big", AudioJobKind::render).state == AudioJobState::running);
        CHECK(jobs.cancel("owner", "big", AudioJobKind::render).state == AudioJobState::cancelled);
        CHECK(finished(jobs, "fourth", AudioJobKind::render).state == AudioJobState::completed);
        CHECK_FALSE(jobs.status("owner", "big", AudioJobKind::render).render);
        jobs.discard("owner");
        CHECK(jobs.list("owner", AudioJobKind::render).empty());
        jobs.submit_render("owner", "shutdown", pinned, {192'000, {}});
        // Destruction cancels and joins even with work queued or running.
    }
}
} // namespace

TEST_CASE("Analysis jobs run listening analyzers per bar and compare two renders", "[audio]") {
    Session session(score());
    const auto base = session.snapshot();
    const std::vector<Command> edit{EditNote{{3}, {{0}, {3000}, 69, 25}}};
    const auto quiet = session.preview(base.revision, edit);
    AudioJobs jobs(kj::test::devices());
    const RenderConfig full{48'000, {}};
    jobs.submit_render("owner", "base", {base.project, "session", base.revision, {}}, full);
    jobs.submit_render("owner", "quiet", {quiet.state.project, "session", base.revision, "proposal"}, full);
    jobs.submit_render("owner", "short", {base.project, "session", base.revision, {}}, {48'000, TickRange{{0}, {960}}});
    for (const auto* id : {"base", "quiet", "short"})
        REQUIRE(finished(jobs, id, AudioJobKind::render).state == AudioJobState::completed);

    const auto loudness = parse_listening_analyzers("loudness,bands");
    CHECK_THROWS_AS(jobs.submit_analysis("owner", "x", "base", {{}, 0}, {parse_listening_analyzers("stereo")}), Error);
    CHECK_THROWS_AS(jobs.submit_analysis("owner", "x", "base", {FrameRange{0, 10}, 0}, {loudness}), Error);
    CHECK_THROWS_AS(jobs.submit_analysis("owner", "x", "base", {{}, 0}, {{}, true}), Error);
    CHECK_THROWS_AS(jobs.submit_analysis("owner", "x", "base", {{}, 0}, {loudness, false, "short"}), Error);
    CHECK_THROWS_AS(jobs.submit_analysis("unrelated", "x", "base", {{}, 0}, {loudness, false, "quiet"}), Error);

    jobs.submit_analysis("owner", "bars", "base", {{}, 0}, {loudness, true});
    jobs.submit_analysis("owner", "ab", "base", {{}, 0}, {loudness, false, "quiet"});
    const auto bars = finished(jobs, "bars", AudioJobKind::analysis);
    REQUIRE(bars.state == AudioJobState::completed);
    REQUIRE(bars.listening);
    CHECK(std::string(bars.listening_key) == "listening"); // A std::string: Catch2 cannot print string_view on MSVC.
    CHECK(bars.analysis); // The time-domain measurements are unchanged.
    CHECK(bars.listening->find("\"bar\":1,") != std::string::npos);
    CHECK(bars.listening->find("\"bands.mid\"") != std::string::npos);
    const auto ab = finished(jobs, "ab", AudioJobKind::analysis);
    REQUIRE(ab.state == AudioJobState::completed);
    REQUIRE(ab.listening);
    CHECK(std::string(ab.listening_key) == "comparison"); // A std::string: Catch2 cannot print string_view on MSVC.
    CHECK(ab.compare_render_id == "quiet");
    CHECK_THROWS_AS(jobs.submit_analysis("owner", "x", "base", {{}, 0},
        {loudness, false, "quiet", {{1, "Instrument", base.project}}}), Error);
    const auto source = jobs.render_project("owner", "base");
    REQUIRE(source == base.project);
    jobs.submit_analysis("owner", "stems", "base", {{}, 0}, {loudness, true, {}, {{1, "Instrument", source}}});
    const auto stems = finished(jobs, "stems", AudioJobKind::analysis);
    REQUIRE(stems.state == AudioJobState::completed);
    CHECK(std::string(stems.listening_key) == "stems"); // A std::string: Catch2 cannot print string_view on MSVC.
    // The only track is the whole mix: its contribution is 0 dB wherever the mix has energy.
    CHECK(stems.listening->find("\"track\":1,\"name\":\"Instrument\"") != std::string::npos);
    CHECK(stems.listening->find("\"contributionDb\":{\"sub\":") != std::string::npos);
    CHECK(stems.listening->find("\"lowMid\":0,") != std::string::npos);

    // The edited 440 Hz note drops from velocity 100 to 25, a quarter of the amplitude: -12 dB in its band.
    const auto delta = ab.listening->substr(ab.listening->find("\"delta\""));
    CHECK(delta.find("\"bands.lowMid\":-12.0") != std::string::npos);
}

TEST_CASE("Listening streams production renders beyond the retained cap", "[audio]") {
    // 130 seconds at 120 BPM: longer than a retained analysis render may be.
    constexpr std::int64_t length = 960 * 2 * 130;
    MidiClip clip{{2}, "Tone", {0}, {length}, {1}};
    MidiSource source{{1}, "Tone", {length}, {{{3}, {{0}, {3000}, 69, 100}}, {{4}, {{length - 4000}, {3000}, 57, 90}}}};
    const Project project{"Long", 120'000, 6, {{{1}, "Instrument", {std::move(clip)}}}, {std::move(source)}, 2};
    RenderConfig config{8'000, TickRange{{0}, {length}}}; // A low rate keeps the test fast.
    config.production_stereo = true;
    CHECK_THROWS_AS(render_signal(project, config, kj::test::devices()), Error);
    const auto analyzers = parse_listening_analyzers("loudness,bands");
    const auto streamed = listen_production(project, config, kj::test::devices(), analyzers, true);
    CHECK(streamed.frames == 130 * 8'000);
    CHECK(streamed.segments.size() == 65);
    CHECK(streamed.segments.back().bar == 65);
    const auto peak = std::ranges::find(streamed.result.whole, "loudness.samplePeakDbfs", &Measure::name);
    REQUIRE(peak != streamed.result.whole.end());
    REQUIRE(peak->value);
    // Only the first and last bars sound.
    const auto& middle = streamed.result.segments[30];
    CHECK_FALSE(std::ranges::find(middle, "loudness.integratedLufs", &Measure::name)->value);
    CHECK(std::ranges::find(streamed.result.segments.back(), "loudness.integratedLufs", &Measure::name)->value);
}
