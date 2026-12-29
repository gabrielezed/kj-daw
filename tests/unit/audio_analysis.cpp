#include "../test_devices.hpp"
#include "../../modules/audio/production_render.hpp"
#include "../providers/test_provider.hpp"
#include <kj/wave_export.hpp>
#include <kj/api.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/composition.hpp>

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
    CHECK_THROWS_AS(render_signal(project, {48'000, TickRange{{4100}, {4200}}}, kj::test::devices()), Error);
    CHECK_THROWS_AS(render_signal(project, {48'000, TickRange{{4099}, {render_extent(project).value + 1}}}, kj::test::devices()), Error);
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
        try {
            jobs.submit_render("owner", "busy", pinned, short_range);
        } catch (const AudioBusy& full) {
            CHECK(full.active == AudioJobs::active_limit);
            CHECK(full.kept >= full.active);
        }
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

TEST_CASE("Failed audio jobs keep the reason and the exceeded limit", "[audio]") {
    // 15 notes held for 120 s at 192 kHz exceed the 256,000,000 note-frame budget, which only the worker can measure.
    constexpr std::int64_t length = 60 * 4 * ticks_per_quarter;
    MidiSource dense{{1}, "Dense", {length}, {}};
    for (int i = 0; i < 15; ++i)
        dense.notes.push_back({{static_cast<std::uint64_t>(10 + i)}, {{0}, {length}, static_cast<unsigned>(48 + i), 100}});
    Project heavy{"Heavy", 120'000, 100, {{{1}, "T", {{{2}, "C", {0}, {length}, {1}}}}}, {std::move(dense)}, 2};
    validate(heavy);
    const auto source = std::make_shared<const Project>(std::move(heavy));
    AudioJobs jobs(kj::test::devices());
    jobs.submit_render("owner", "dense", {source, "session", 1, {}}, {192'000, {}});
    const auto failed = finished(jobs, "dense", AudioJobKind::render);
    REQUIRE(failed.state == AudioJobState::failed);
    CHECK(failed.error == "limit");
    CHECK(failed.error_limit == "noteFrames");
    CHECK(failed.error_maximum == "256000000");
    CHECK(failed.error_message == "noteFrames " + failed.error_actual + " > 256000000");

    // A range past the allowed render extent is refused at submission and names both ticks.
    const auto allowed = render_extent(*source);
    try {
        jobs.submit_render("owner", "late", {source, "session", 1, {}},
                           {48'000, TickRange{{length - 960}, {allowed.value + 960}}});
        FAIL("Expected a range error");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::invalid);
        const std::string message(error.what());
        CHECK(message.find(std::to_string(allowed.value + 960)) != std::string::npos);
        CHECK(message.find("extent at tick " + std::to_string(allowed.value)) != std::string::npos);
    }
    CHECK(jobs.list("owner", AudioJobKind::render).size() == 1);
}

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
    // #79: event lists are optional, and a comparison reports them for both renders.
    CHECK_THROWS_AS(jobs.submit_analysis("owner", "x", "base", {{}, 0}, {{}, false, {}, {}, true}), Error);
    const auto attacks = parse_listening_analyzers("loudness,onsets");
    jobs.submit_analysis("owner", "events", "base", {{}, 0}, {attacks, false, {}, {}, true});
    jobs.submit_analysis("owner", "ab-events", "base", {{}, 0}, {attacks, false, "quiet", {}, true});
    const auto events = finished(jobs, "events", AudioJobKind::analysis);
    REQUIRE(events.listening);
    INFO(*events.listening);
    const auto list = events.listening->find("\"events\":{\"onsets\":{\"total\":2,\"truncated\":false,\"items\":[");
    REQUIRE(list != std::string::npos);
    auto at = list;
    for (const long long written : {100, 300}) { // The clip starts at tick 100 and its second note 200 ticks later.
        at = events.listening->find("\"tick\":", at) + 7;
        CHECK(std::abs(std::stoll(events.listening->substr(at)) - written) <= 10);
    }
    const auto ab_events = finished(jobs, "ab-events", AudioJobKind::analysis);
    REQUIRE(ab_events.listening);
    const auto first_events = ab_events.listening->find("\"events\":{\"onsets\"");
    REQUIRE(first_events != std::string::npos);
    CHECK(ab_events.listening->find("\"events\":{\"onsets\"", first_events + 1) != std::string::npos);
    jobs.submit_analysis("owner", "ab", "base", {{}, 0}, {loudness, false, "quiet"});
    const auto bars = finished(jobs, "bars", AudioJobKind::analysis);
    REQUIRE(bars.state == AudioJobState::completed);
    REQUIRE(bars.listening);
    CHECK(std::string(bars.listening_key) == "listening"); // A std::string: Catch2 cannot print string_view on MSVC.
    CHECK(bars.analysis); // The time-domain measurements are unchanged.
    CHECK(bars.listening->find("\"bar\":1,") != std::string::npos);
    CHECK(bars.listening->find("\"bands.mid\"") != std::string::npos);
    CHECK(bars.listening->find("\"events\"") == std::string::npos);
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

namespace {

// Deterministic stereo feedback delay effect declaring a finite 2-second tail (decays < -60 dBFS in 2 s).
class TailDelay final : public RetainedProcessor {
public:
    TailDelay(unsigned rate, double delay_seconds, double feedback)
        : buf_l(static_cast<std::size_t>(std::max(1.0, rate * delay_seconds)), 0.0f),
          buf_r(buf_l.size(), 0.0f), rate_(rate), fb_(static_cast<float>(feedback)) {}
    ProcessorTiming activate() override { return {0, static_cast<std::int64_t>(rate_) * 2}; }
    void reset() noexcept override {
        std::ranges::fill(buf_l, 0.0f);
        std::ranges::fill(buf_r, 0.0f);
        pos_ = 0;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i) {
            const float dl = buf_l[pos_], dr = buf_r[pos_];
            const float in_l = l[i], in_r = r[i];
            buf_l[pos_] = in_l + dl * fb_;
            buf_r[pos_] = in_r + dr * fb_;
            l[i] = in_l * 0.6f + dl * 0.4f;
            r[i] = in_r * 0.6f + dr * 0.4f;
            if (++pos_ == buf_l.size()) pos_ = 0;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    std::vector<float> buf_l, buf_r;
    std::size_t pos_{};
    unsigned rate_;
    float fb_;
};

std::shared_ptr<const InstrumentProvider> tail_delay_provider(double delay_seconds = 0.25, double feedback = 0.35) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.tail-delay";
    provider->name = "Tail Delay";
    provider->schema = 1;
    provider->create_processor = [delay_seconds, feedback](const DeviceState&, ProcessorSetup setup) {
        return std::make_unique<TailDelay>(setup.rate, delay_seconds, feedback);
    };
    return provider;
}

double integrated_lufs(std::span<const std::int16_t> stereo, unsigned rate) {
    const auto analyzers = parse_listening_analyzers("loudness");
    ListeningStream stream(analyzers, rate, 2);
    stream.feed(stereo);
    const auto res = stream.finish({});
    const auto it = std::ranges::find(res.whole, "loudness.integratedLufs", &Measure::name);
    REQUIRE(it != res.whole.end());
    REQUIRE(it->value.has_value());
    return *it->value;
}

} // namespace

TEST_CASE("Windowed production renders bound pre-roll across a 160-second project with retained processors and tails",
          "[audio][unit]") {
    constexpr std::int64_t bar = 3840; // 4/4 at 120 BPM = 2.0 seconds per bar.
    constexpr std::int64_t total_bars = 80; // 160.0 seconds.
    constexpr std::int64_t total_ticks = bar * total_bars;
    constexpr unsigned rate = 48'000;

    // Catalog with retained instrument (test.memory) + non-retained (test.pulse) + retained tail effect.
    DeviceCatalog catalog{{&kj::test::memory_fixture(), &kj::test::pulse_fixture()}, "test.memory"};
    catalog.admit_effect(tail_delay_provider(0.25, 0.35));

    // Build a 160-second arrangement: 2 tracks (one retained instrument, one non-retained) + tail delay on track and master.
    MidiSource src1{{1}, "Retained", {bar}, {
        {{10}, {{0}, {960}, 60, 100}},
        {{11}, {{1920}, {960}, 67, 90}}}};
    MidiSource src2{{2}, "Pulse", {bar}, {
        {{12}, {{480}, {960}, 55, 95}},
        {{13}, {{2400}, {960}, 64, 85}}}};
    Project long_project{"Long160", 120'000, 1000,
        {{{1}, "RetainedTrack", {}, catalog.defaults("test.memory")},
         {{2}, "PulseTrack", {}, catalog.defaults("test.pulse")}},
        {src1, src2}, 3};
    std::uint64_t next_clip = 100;
    for (std::int64_t b = 0; b < total_bars; ++b) {
        long_project.tracks[0].clips.push_back({{next_clip++}, "R", {b * bar}, {bar}, {1}});
        long_project.tracks[1].clips.push_back({{next_clip++}, "P", {b * bar}, {bar}, {2}});
    }
    long_project.tracks[0].inserts.push_back({{500}, "test.tail-delay", 0, false, catalog.effect_defaults("test.tail-delay")});
    long_project.master_inserts.push_back({{501}, "test.tail-delay", 0, false, catalog.effect_defaults("test.tail-delay")});
    long_project.next_id = 1000;
    validate(long_project);

    // Every 8-bar window across the entire 160-second project renders cleanly at 48 kHz.
    for (std::int64_t b = 0; b < total_bars; b += 8) {
        CAPTURE(b);
        const RenderConfig cfg{rate, TickRange{{b * bar}, {(b + 8) * bar}}, true};
        const auto sig = render_production_signal(long_project, cfg, catalog);
        REQUIRE(sig.audio.frame_count() == 16ULL * rate);
        CHECK(std::ranges::any_of(sig.audio.stereo, [](std::int16_t s) { return s != 0; }));
    }

    // Native application catalog (Poly Synth + kj.delay with 10 s tail + kj.reverb) also renders the final 8-bar window at 48 kHz.
    {
        const auto app_devices = make_application_devices();
        Project native_long = long_project;
        native_long.tracks[0].instrument = app_devices.defaults("kj.poly-synth");
        native_long.tracks[1].instrument = app_devices.defaults("kj.reference-sine");
        native_long.tracks[0].inserts = {{{500}, "kj.delay", 0, false, app_devices.effect_defaults("kj.delay")}};
        native_long.master_inserts = {{{501}, "kj.reverb", 0, false, app_devices.effect_defaults("kj.reverb")}};
        validate(native_long);
        const RenderConfig last8{rate, TickRange{{(total_bars - 8) * bar}, {total_ticks}}, true};
        const auto sig = render_production_signal(native_long, last8, app_devices);
        REQUIRE(sig.audio.frame_count() == 16ULL * rate);
        CHECK(std::ranges::any_of(sig.audio.stereo, [](std::int16_t s) { return s != 0; }));
    }

    // Listening equivalence (ADR-047): windowed render after pre-roll matches a full render from zero within tolerance.
    {
        constexpr std::int64_t eq_bars = 15; // 30 seconds at 120 BPM.
        Project eq{"Equiv30", 120'000, 1000,
            {{{1}, "RetainedTrack", {}, catalog.defaults("test.memory")},
             {{2}, "PulseTrack", {}, catalog.defaults("test.pulse")}},
            {src1, src2}, 3};
        std::uint64_t cid = 100;
        for (std::int64_t b = 0; b < eq_bars; ++b) {
            eq.tracks[0].clips.push_back({{cid++}, "R", {b * bar}, {bar}, {1}});
            eq.tracks[1].clips.push_back({{cid++}, "P", {b * bar}, {bar}, {2}});
        }
        eq.tracks[0].inserts.push_back({{500}, "test.tail-delay", 0, false, catalog.effect_defaults("test.tail-delay")});
        eq.master_inserts.push_back({{501}, "test.tail-delay", 0, false, catalog.effect_defaults("test.tail-delay")});
        eq.next_id = 1000;
        validate(eq);

        const auto full = render_production_signal(eq, {rate, std::nullopt, true}, catalog);
        // Request bars 10..14 = [20 s, 28 s): starts well beyond max pre-roll (10 s), so warm_start > 0.
        const RenderConfig win_cfg{rate, TickRange{{10 * bar}, {14 * bar}}, true};
        const auto windowed = render_production_signal(eq, win_cfg, catalog);
        const std::size_t win_frames = static_cast<std::size_t>(8ULL * rate);
        REQUIRE(windowed.audio.frame_count() == win_frames);
        const auto full_slice = std::span(full.audio.stereo).subspan(static_cast<std::size_t>(20ULL * rate * 2), win_frames * 2);

        int max_diff_lsb = 0;
        for (std::size_t i = 0; i < full_slice.size(); ++i)
            max_diff_lsb = std::max(max_diff_lsb, std::abs(int{windowed.audio.stereo[i]} - int{full_slice[i]}));
        CHECK(max_diff_lsb <= 33); // <= 1e-3 full scale (ADR-047).
        const double lufs_full = integrated_lufs(full_slice, rate);
        const double lufs_win = integrated_lufs(windowed.audio.stereo, rate);
        CHECK(std::abs(lufs_win - lufs_full) <= 0.05); // <= 0.05 LU (ADR-047).
    }
}

TEST_CASE("Render limit errors name the limit, actual value and threshold", "[audio][unit]") {
    constexpr std::int64_t bar = 3840; // 2.0 s at 120 BPM.
    constexpr std::int64_t len_130s = 65 * bar;

    // 1. renderSeconds exceeded (both mono reference and stereo production).
    {
        Project p{"TooLong", 120'000, 10,
            {{{1}, "T", {{{2}, "C", {0}, {len_130s}, {1}}}}},
            {{{1}, "S", {len_130s}, {{{3}, {{0}, {960}, 60, 100}}}}}, 2};
        for (bool stereo : {false, true}) {
            CAPTURE(stereo);
            try {
                (void)render_signal(p, {48'000, TickRange{{0}, {len_130s}}, stereo}, kj::test::devices());
                FAIL("Expected renderSeconds limit error");
            } catch (const Error& err) {
                CHECK(err.code == ErrorCode::limit);
                const std::string msg(err.what());
                CHECK(msg.find("renderSeconds 130.0 > 120") != std::string::npos);
            }
        }
    }

    // 2. processorFrames exceeded (120 s at 192 kHz * 12 retained effect lanes = 276,480,000 > 256,000,000).
    {
        DeviceCatalog catalog{{&kj::test::pulse_fixture()}, "test.pulse"};
        catalog.admit_effect(tail_delay_provider(0.05, 0.1));
        constexpr std::int64_t len_120s = 60 * bar;
        Project p{"HeavyFx", 120'000, 100,
            {{{1}, "T", {{{2}, "C", {0}, {len_120s}, {1}}}, catalog.defaults("test.pulse")}},
            {{{1}, "S", {len_120s}, {{{3}, {{0}, {960}, 60, 100}}}}}, 2};
        for (int i = 0; i < 6; ++i) {
            p.tracks[0].inserts.push_back({{static_cast<std::uint64_t>(10 + i)}, "test.tail-delay", 0, false,
                                           catalog.effect_defaults("test.tail-delay")});
            p.master_inserts.push_back({{static_cast<std::uint64_t>(20 + i)}, "test.tail-delay", 0, false,
                                        catalog.effect_defaults("test.tail-delay")});
        }
        validate(p);
        try {
            (void)render_production_signal(p, {192'000, TickRange{{0}, {len_120s}}, true}, catalog);
            FAIL("Expected processorFrames limit error");
        } catch (const RenderLimitError& err) {
            CHECK(err.code == ErrorCode::limit);
            const std::string msg(err.what());
            CHECK(msg.find("processorFrames ") != std::string::npos);
            CHECK(msg.find(" > 256000000") != std::string::npos);
            CHECK(msg.find("kj_analyze_tracks") != std::string::npos);
            // #243: the range that the error offers renders, and nothing longer does.
            REQUIRE(err.fits);
            CHECK(err.fits->start == 0);
            CHECK(msg.find("ends at tick " + std::to_string(err.fits->end)) != std::string::npos);
            const auto fits = [&](std::int64_t end) {
                try { (void)prepare_production_render(p, {192'000, TickRange{{0}, {end}}, true}, catalog, true, {}); }
                catch (const RenderLimitError&) { return false; }
                return true;
            };
            CHECK(fits(err.fits->end));
            CHECK_FALSE(fits(err.fits->end + 1));
        }
    }

    // 3. noteFrames exceeded on mono reference render (> 256,000,000 note-frames in 120 s).
    {
        constexpr std::int64_t len_120s = 60 * bar;
        MidiSource src{{1}, "Dense", {len_120s}, {}};
        for (int i = 0; i < 15; ++i)
            src.notes.push_back({{static_cast<std::uint64_t>(10 + i)}, {{0}, {len_120s}, static_cast<unsigned>(48 + i), 100}});
        Project p{"HeavyNotes", 120'000, 100,
            {{{1}, "T", {{{2}, "C", {0}, {len_120s}, {1}}}}}, {std::move(src)}, 2};
        validate(p);
        try {
            (void)render_signal(p, {192'000, TickRange{{0}, {len_120s}}, false}, kj::test::devices());
            FAIL("Expected noteFrames limit error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::limit);
            const std::string msg(err.what());
            CHECK(msg.find("noteFrames ") != std::string::npos);
            CHECK(msg.find(" > 256000000") != std::string::npos);
        }
    }

    // 4. soundingOccurrences exceeded (> 8,192 occurrences in one retained window).
    {
        constexpr std::int64_t len = 10 * bar;
        MidiSource src{{1}, "Many", {len}, {}};
        for (int i = 0; i < 8200; ++i)
            src.notes.push_back({{static_cast<std::uint64_t>(10 + i)}, {{i * 4}, {2}, 60, 90}});
        Project p{"ManyNotes", 120'000, 9000,
            {{{1}, "T", {{{2}, "C", {0}, {len}, {1}}}}}, {std::move(src)}, 2};
        validate(p);
        try {
            (void)render_production_signal(p, {8'000, TickRange{{0}, {len}}, true}, kj::test::devices());
            FAIL("Expected soundingOccurrences limit error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::limit);
            const std::string msg(err.what());
            CHECK(msg.find("soundingOccurrences 8193 > 8192") != std::string::npos);
        }
    }
}

namespace {

struct TableBand {
    Project project;
    TrackId loud, quiet;
};

// Two instruments over 32 bars. The loud one plays bars 1 to 8 and the quiet one bars 1 to 32.
TableBand table_band() {
    constexpr std::int64_t bar = 960 * 4;
    TableBand band;
    band.project = {"Band", 120'000, 60,
        {{{1}, "Loud", {{{11}, "Loud", {0}, {bar * 8}, {21}}}}, {{2}, "Quiet", {{{12}, "Quiet", {0}, {bar * 32}, {22}}}}},
        {{{21}, "Loud", {bar * 8}, {{{31}, {{0}, {bar * 8}, 69, 100}}}}, {{22}, "Quiet", {bar * 32}, {{{32}, {{0}, {bar * 32}, 57, 100}}}}}, 40};
    band.loud = {1};
    band.quiet = {2};
    band.project.tracks[1].mix.gain = -1200;
    return band;
}

std::optional<double> cell(const ListeningTable& table, const std::vector<std::optional<double>>& values, std::string_view name) {
    const auto column = std::ranges::find(table.columns, name, &ListeningTable::Column::name);
    REQUIRE(column != table.columns.end());
    return values.at(static_cast<std::size_t>(column - table.columns.begin()));
}

} // namespace

TEST_CASE("ANALYSIS-001 one table measures every track in every section") {
    auto [project, loud, quiet] = table_band();
    RenderConfig config{8'000, {}};
    const ListeningTableRequest request{parse_listening_analyzers("loudness,bands")};
    const auto table = listen_to_tracks(project, config, kj::test::devices(), request);

    REQUIRE(table.rows.size() == 3);
    CHECK(std::string(table.rows[0].kind) == "mix"); // A std::string: Catch2 cannot print string_view on MSVC.
    CHECK(table.rows[1].id == loud.value);
    CHECK(table.rows[2].id == quiet.value);
    REQUIRE(table.sections.size() >= 4); // Runs of eight bars without named sections.
    CHECK(table.sections[1].segment.bar == 9);
    for (const auto& row : table.rows) {
        CHECK(row.sections.size() == table.sections.size());
        CHECK(row.whole.size() == table.columns.size());
    }
    // The first track is silent after its eight bars, and then the second is all there is to hear.
    CHECK(cell(table, table.rows[1].sections[0], "level"));
    CHECK_FALSE(cell(table, table.rows[1].sections[2], "level"));
    CHECK_THAT(*cell(table, table.rows[2].sections[2], "contribution"), Catch::Matchers::WithinAbs(0, 0.05));
    CHECK(*cell(table, table.rows[1].sections[0], "contribution") > *cell(table, table.rows[2].sections[0], "contribution") + 6);

    SECTION("a row says what the same track measures alone") {
        auto alone = project;
        std::erase_if(alone.tracks, [&](const Track& track) { return track.id != loud; });
        std::erase_if(alone.sources, [](const MidiSource& source) { return source.id.value == 22; });
        auto range = config;
        range.range = TickRange{{0}, {960 * 4 * 8}};
        range.production_stereo = true;
        const auto heard = listen_production(alone, range, kj::test::devices(), request.analyzers, false);
        for (const auto* name : {"integratedLufs", "samplePeakDbfs"}) {
            const auto full = std::string("loudness.") + name;
            const auto expected = std::ranges::find(heard.result.whole, full, &Measure::name);
            REQUIRE(expected != heard.result.whole.end());
            REQUIRE(expected->value);
            CHECK_THAT(*cell(table, table.rows[1].sections[0], full), Catch::Matchers::WithinAbs(*expected->value, 0.15));
        }
    }
    SECTION("named sections replace the runs of bars") {
        project.markers = {{{41}, "Verse", {0}, {960 * 4 * 8}}, {{42}, "Outro", {960 * 4 * 8}, {960 * 4 * 4}}};
        project.next_id = 60;
        const auto named = listen_to_tracks(project, config, kj::test::devices(), request);
        REQUIRE(named.sections.size() == 2);
        CHECK(named.sections[1].name == "Outro");
        CHECK(named.sections[1].segment.end_tick == 960 * 4 * 12);
        auto bars = request;
        bars.bars = 16;
        CHECK(listen_to_tracks(project, config, kj::test::devices(), bars).sections.front().segment.end_tick == 960 * 4 * 16);
    }
    SECTION("chosen tracks only, and unknown ones are refused") {
        auto chosen = request;
        chosen.tracks = {quiet};
        const auto one = listen_to_tracks(project, config, kj::test::devices(), chosen);
        REQUIRE(one.rows.size() == 2);
        CHECK(one.rows[1].whole == table.rows[2].whole);
        chosen.tracks = {{99}};
        CHECK_THROWS_AS(listen_to_tracks(project, config, kj::test::devices(), chosen), Error);
    }
    SECTION("a muted track keeps its row without values") {
        project.tracks[0].mix.mute = true;
        const auto muted = listen_to_tracks(project, config, kj::test::devices(), request);
        REQUIRE(muted.rows.size() == 3);
        CHECK_FALSE(cell(muted, muted.rows[1].whole, "level"));
        CHECK(cell(muted, muted.rows[2].whole, "level"));
    }
    SECTION("the limits hold before a long render") {
        auto fine = request;
        project.markers = {};
        project.sources[1].length = project.tracks[1].clips[0].length = {960 * 4 * 200};
        fine.bars = 1;
        CHECK_THROWS_AS(listen_to_tracks(project, config, kj::test::devices(), fine), Error);
    }
}

TEST_CASE("ANALYSIS-001 the table covers songs longer than a retained render and more tracks than stems") {
    auto [project, loud, quiet] = table_band();
    constexpr std::int64_t length = 960 * 4 * 70; // 140 seconds.
    for (auto& source : project.sources) source.length = {length};
    for (auto& track : project.tracks) track.clips[0].length = {length};
    for (std::uint64_t i = 0; i < 10; ++i) {
        auto copy = project.tracks[1];
        copy.id = {100 + i};
        copy.clips[0].id = {200 + i};
        project.tracks.push_back(std::move(copy));
    }
    project.next_id = 300;
    const auto table = listen_to_tracks(project, {8'000, {}}, kj::test::devices(), {parse_listening_analyzers("loudness")});
    CHECK(table.frames >= 140 * 8'000);
    CHECK(table.rows.size() == 13);
    CHECK(table.sections.size() >= 9);
}

TEST_CASE("ANALYSIS-004 the mix alone measures like the whole table and like an export") {
    auto [project, loud, quiet] = table_band();
    project.markers = {{{41}, "Verse", {0}, {960 * 4 * 8}}, {{42}, "Outro", {960 * 4 * 8}, {960 * 4 * 4}}};
    project.tracks[0].mix.gain = project.tracks[1].mix.gain = 1200;
    project.next_id = 60;
    ListeningTableRequest request{parse_listening_analyzers("loudness,bands")};
    const RenderConfig config{8'000, {}};
    const auto whole = listen_to_tracks(project, config, kj::test::devices(), request);
    request.mix_only = true;
    const auto mix = listen_to_tracks(project, config, kj::test::devices(), request);
    REQUIRE(mix.rows.size() == 1);
    CHECK(std::string(mix.rows[0].kind) == "mix");
    REQUIRE(mix.sections.size() == 2);
    CHECK(mix.sections[1].name == "Outro");
    const auto same = [&](const auto& left, const auto& right, std::string_view name, double within) {
        const auto a = cell(mix, left, name), b = cell(whole, right, name);
        REQUIRE((a && b));
        CHECK_THAT(*a, Catch::Matchers::WithinAbs(*b, within));
    };
    for (const auto* name : {"loudness.integratedLufs", "loudness.samplePeakDbfs"}) {
        same(mix.rows[0].whole, whole.rows[0].whole, name, 0.05);
        same(mix.rows[0].sections[1], whole.rows[0].sections[1], name, 0.05);
    }

    const auto path = std::filesystem::current_path() / "mix-only.wav";
    ExportControl control;
    WaveExportOptions options;
    options.samples = WaveSamples::float32, options.tail = WaveTail::cut, options.measure = true;
    const auto exported = export_wave(project, {8'000, {}, true}, kj::test::devices(), select_wave_destination(path), true, control, {}, {}, options);
    std::filesystem::remove(path);
    REQUIRE((exported.loudness_lufs && exported.true_peak_dbtp));
    CHECK_THAT(*cell(mix, mix.rows[0].whole, "loudness.integratedLufs"), Catch::Matchers::WithinAbs(*exported.loudness_lufs, 0.1));
    CHECK_THAT(*cell(mix, mix.rows[0].whole, "loudness.truePeakDbtp"), Catch::Matchers::WithinAbs(*exported.true_peak_dbtp, 0.1));

    std::stop_source stop;
    stop.request_stop();
    CHECK_THROWS(listen_to_tracks(project, config, kj::test::devices(), request, stop.get_token()));
    request.tracks = {quiet};
    CHECK_THROWS_AS(listen_to_tracks(project, config, kj::test::devices(), request), Error);
}

TEST_CASE("ANALYSIS-001 the written table is JSON in the order of its columns") {
    auto [project, loud, quiet] = table_band();
    project.tracks[0].name = "Lead \"A\"";
    std::ostringstream out;
    write_listening_table(out, listen_to_tracks(project, {8'000, {}}, kj::test::devices(), {parse_listening_analyzers("loudness"), 16}));
    const auto text = out.str();
    CHECK(text.starts_with("{\"analyzers\":[{\"id\":\"loudness\""));
    CHECK(text.find("\"name\":\"Lead \\\"A\\\"\"") != std::string::npos);
    CHECK(text.find("{\"kind\":\"mix\",\"name\":\"Mix\",\"whole\":[") != std::string::npos);
    CHECK_FALSE(text.find("nan") != std::string::npos);
}

namespace {

// Passes its input on unchanged but 3,000 frames later, and declares that latency.
class Late final : public RetainedProcessor {
public:
    ProcessorTiming activate() override { return {frames, 0}; }
    void reset() noexcept override {}
    void clear() override {
        std::ranges::fill(left_, 0.0f);
        std::ranges::fill(right_, 0.0f);
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i) {
            std::swap(l[i], left_[at_]);
            std::swap(r[i], right_[at_]);
            at_ = (at_ + 1) % frames;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }

private:
    static constexpr unsigned frames = 3'000;
    std::vector<float> left_ = std::vector<float>(frames), right_ = left_;
    std::size_t at_{};
};

} // namespace

TEST_CASE("ANALYSIS-001 the table measures groups and aligns rows behind effects with latency") {
    auto [project, loud, quiet] = table_band();
    auto devices = make_application_devices();
    auto late = std::make_shared<InstrumentProvider>();
    late->id = "test.late";
    late->name = "Late";
    late->schema = 1;
    late->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(); };
    devices.admit_effect(late);
    // The group holds only the loud track, so both rows describe the same signal.
    project.groups.push_back({{50}, "Bus"});
    project.tracks[0].output = {50};
    const ListeningTableRequest request{parse_listening_analyzers("loudness")};
    const auto plain = listen_to_tracks(project, {8'000, {}}, devices, request);
    REQUIRE(plain.rows.size() == 4);
    CHECK(std::string(plain.rows[3].kind) == "group");
    CHECK(plain.rows[3].id == 50);
    CHECK(plain.rows[3].whole == plain.rows[1].whole);
    REQUIRE(cell(plain, plain.rows[3].sections[0], "level"));

    const Insert delay{{51}, "test.late", 0, false, devices.effect_defaults("test.late")};
    const auto same = [&](const Project& delayed) {
        const auto table = listen_to_tracks(delayed, {8'000, {}}, devices, request);
        REQUIRE(table.rows.size() == plain.rows.size());
        for (std::size_t row = 0; row < plain.rows.size(); ++row)
            for (std::size_t section = 0; section < plain.sections.size(); ++section) {
                INFO("row " << row << ", section " << section);
                const auto expected = cell(plain, plain.rows[row].sections[section], "level");
                const auto level = cell(table, table.rows[row].sections[section], "level");
                // The loud track ends with the first section: a shift would spill it into the second.
                REQUIRE(level.has_value() == expected.has_value());
                if (level) CHECK_THAT(*level, Catch::Matchers::WithinAbs(*expected, 0.001));
            }
    };
    SECTION("on the track") {
        project.tracks[0].inserts.push_back(delay);
        same(project);
    }
    SECTION("on the group") {
        project.groups[0].inserts.push_back(delay);
        same(project);
    }
    SECTION("on another track") {
        project.tracks[1].inserts.push_back(delay);
        same(project);
    }
}
