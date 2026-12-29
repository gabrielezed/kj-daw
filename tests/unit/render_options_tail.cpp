#include <kj/asset_media.hpp>
#include <kj/audio_jobs.hpp>
#include <kj/composition.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>
#include <kj/wave_export.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <thread>
#include <vector>

namespace {

using namespace kj;

constexpr unsigned test_rate = 8'000;

std::vector<float> make_sine(std::size_t frames, double hz, float amp = 0.5f) {
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i)
        out[i] = amp * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / test_rate));
    return out;
}

AudioJobInfo wait_job(AudioJobs& jobs, const std::string& id, AudioJobKind kind) {
    auto info = jobs.status("owner", id, kind);
    for (const auto deadline = AudioJobs::Clock::now() + std::chrono::seconds(30);
         (info.state == AudioJobState::queued || info.state == AudioJobState::running) && AudioJobs::Clock::now() < deadline;
         info = jobs.status("owner", id, kind))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return info;
}

// Synthetic ringing effect: outputs a decaying/sustained tone for `sounds_seconds` after any non-zero input,
// and declares `declares_seconds` (-1 for unknown/unbounded) as its processor tail.
class RingingEffect final : public RetainedProcessor {
public:
    RingingEffect(unsigned rate, double sounds_seconds, double declares_seconds)
        : rate_(rate),
          ring_limit_(static_cast<std::uint64_t>(std::max(0.0, sounds_seconds) * rate)),
          declared_(declares_seconds < 0 ? -1 : static_cast<std::int64_t>(declares_seconds * rate)) {}

    ProcessorTiming activate() override { return {0, declared_}; }
    void reset() noexcept override { remaining_ = 0; phase_ = 0; }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept override {
        for (std::size_t i = 0; i < left.size(); ++i) {
            const bool excited = std::abs(left[i]) > 1e-5f || std::abs(right[i]) > 1e-5f;
            if (excited) remaining_ = ring_limit_;
            else if (remaining_ > 0) {
                const float tail = 0.2f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 330.0 * static_cast<double>(phase_++) / rate_));
                left[i] += tail;
                right[i] += tail;
                --remaining_;
            }
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {"test.tail-ring", 1}; }

private:
    unsigned rate_;
    std::uint64_t ring_limit_, remaining_{}, phase_{};
    std::int64_t declared_;
};

DeviceCatalog catalog_with_ringing(double sounds_seconds, double declares_seconds) {
    static double ring_sounds, ring_declares;
    ring_sounds = sounds_seconds;
    ring_declares = declares_seconds;
    auto devices = make_application_devices();
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.tail-ring";
    provider->name = "Test Tail Ring";
    provider->schema = 1;
    provider->create_processor = [](const DeviceState&, ProcessorSetup setup) {
        return std::make_unique<RingingEffect>(setup.rate, ring_sounds, ring_declares);
    };
    devices.admit_effect(std::move(provider));
    return devices;
}

} // namespace

TEST_CASE("Choosing tracks in a render matches a soloed candidate sample-for-sample and keeps sidechain keys",
          "[unit][audio]") {
    const auto devices = make_application_devices();
    Session session(Project{"TrackSubset", 120'000, 1, {}}, devices);
    const auto edit = [&](Command cmd) { return session.commit(session.snapshot().revision, std::span(&cmd, 1)).created; };

    // Build 6 tracks (Kick, Bass, Pad, Lead, Vox, Fx) + a return group fed by Bass.
    std::vector<TrackId> tracks;
    const std::array names{"Kick", "Bass", "Pad", "Lead", "Vox", "Fx"};
    for (std::size_t i = 0; i < names.size(); ++i) {
        const TrackId id{edit(AddTrack{names[i]}).front()};
        tracks.push_back(id);
        edit(RemoveInstrument{id});
        const auto media = AssetMedia::create(test_rate, 1, make_sine(test_rate, 110.0 * static_cast<double>(i + 1), 0.35f));
        edit(AdmitAudioAsset{names[i], media});
        const AudioAssetId asset = session.snapshot().project->assets.back().id;
        edit(AddAudioRegion{id, asset, {0}, 0, test_rate});
    }
    const TrackId kick = tracks[0], bass = tracks[1], lead = tracks[3];

    // Add a Compressor on Bass keyed by Kick (which will NOT be in our chosen subset {Bass, Lead}).
    const SlotId comp{edit(AddInsert{bass.value, "kj.compressor", 0}).front()};
    edit(SetInsertParameter{bass.value, comp, "ratio", 16.0});
    edit(SetInsertParameter{bass.value, comp, "attack", 0.1});
    edit(SetInsertParameter{bass.value, comp, "release", 5.0});
    edit(SetInsertParameter{bass.value, comp, "threshold", -30.0});
    edit(SetInsertParameter{bass.value, comp, "auto-release", false});
    edit(SetInsertKey{bass.value, comp, {kick.value, true}});

    const auto base_revision = session.snapshot().revision;
    const auto base_project = session.snapshot().project;

    // 1) Rendering {bass, lead} via RenderConfig::tracks equals a candidate that solos {bass, lead} sample-for-sample.
    const std::vector<Command> solo_cmds{SetTrackSolo{bass, true}, SetTrackSolo{lead, true}};
    const auto solo_candidate = session.preview(base_revision, solo_cmds).state.project;

    RenderConfig chosen_cfg{test_rate, std::nullopt, true};
    chosen_cfg.tracks = {bass, lead};
    const auto chosen_signal = render_signal(*base_project, chosen_cfg, devices);
    const auto soloed_signal = render_signal(*solo_candidate, {test_rate, std::nullopt, true}, devices);
    REQUIRE(chosen_signal.audio.stereo == soloed_signal.audio.stereo);
    CHECK(session.snapshot().revision == base_revision);

    // 2) Kick (not in chosen tracks) still drives Bass's sidechain compressor!
    RenderConfig bass_only_cfg{test_rate, std::nullopt, true};
    bass_only_cfg.tracks = {bass};
    const auto ducked = render_signal(*base_project, bass_only_cfg, devices);

    // Compare against removing the sidechain key and bypassing the compressor: ducked must be much quieter.
    const std::vector<Command> bypass_cmd{BypassInsert{bass.value, comp, true}};
    const auto uncomp_project = session.preview(base_revision, bypass_cmd).state.project;
    const auto dry_bass = render_signal(*uncomp_project, bass_only_cfg, devices);
    const auto rms = [](const std::vector<std::int16_t>& pcm) {
        double sum = 0.0;
        for (const auto s : pcm) sum += static_cast<double>(s) * s;
        return std::sqrt(sum / static_cast<double>(std::max<std::size_t>(1, pcm.size())));
    };
    CHECK(rms(ducked.audio.stereo) < rms(dry_bass.audio.stereo) * 0.5);

    // 3) AudioJobs::submit_render validates tracks, leaves revision untouched, and names chosen tracks in description.
    AudioJobs jobs(devices);
    jobs.submit_render("owner", "pair", {base_project, "session", base_revision, {}}, chosen_cfg);
    const auto done = wait_job(jobs, "pair", AudioJobKind::render);
    REQUIRE(done.state == AudioJobState::completed);
    REQUIRE(done.render.has_value());
    REQUIRE(done.render->tracks.size() == 2);
    CHECK(done.render->tracks[0].id == bass);
    CHECK(done.render->tracks[0].name == "Bass");
    CHECK(done.render->tracks[1].id == lead);
    CHECK(done.render->tracks[1].name == "Lead");

    // Unknown or duplicate tracks are refused immediately at submission.
    RenderConfig bad_unknown{test_rate, std::nullopt, true};
    bad_unknown.tracks = {TrackId{9999}};
    CHECK_THROWS_AS(jobs.submit_render("owner", "bad1", {base_project, "session", base_revision, {}}, bad_unknown), Error);
    RenderConfig bad_dup{test_rate, std::nullopt, true};
    bad_dup.tracks = {bass, bass};
    CHECK_THROWS_AS(jobs.submit_render("owner", "bad2", {base_project, "session", base_revision, {}}, bad_dup), Error);
}

TEST_CASE("Retained renders report effectTailTruncated only when audible sound reaches the tail limit",
          "[unit][audio]") {
    // Effect declares an unbounded tail (-1) so plan.effect_tail_truncated is true.
    // Case A: Track is muted (silent render) -> effect_tail_truncated must be false!
    {
        const auto devices = catalog_with_ringing(30.0, -1.0);
        Session session(Project{"SilentTail", 120'000, 1, {}}, devices);
        const auto edit = [&](Command cmd) { return session.commit(session.snapshot().revision, std::span(&cmd, 1)).created; };
        const TrackId tr{edit(AddTrack{"Muted"}).front()};
        edit(RemoveInstrument{tr});
        const auto media = AssetMedia::create(test_rate, 1, make_sine(test_rate, 440.0, 0.5f));
        edit(AdmitAudioAsset{"Tone", media});
        const AudioAssetId asset = session.snapshot().project->assets.back().id;
        edit(AddAudioRegion{tr, asset, {0}, 0, test_rate});
        edit(AddInsert{tr.value, "test.tail-ring", 0});
        edit(SetTrackMute{tr, true});

        const auto full = render_signal(*session.snapshot().project, {test_rate, std::nullopt, true}, devices);
        CHECK_FALSE(full.effect_tail_truncated);
    }

    // Case B: Effect sounds for only 2 seconds (well inside the 10 s cap, > 5 s silence before limit) -> false!
    {
        const auto devices = catalog_with_ringing(2.0, -1.0);
        Session session(Project{"ShortRing", 120'000, 1, {}}, devices);
        const auto edit = [&](Command cmd) { return session.commit(session.snapshot().revision, std::span(&cmd, 1)).created; };
        const TrackId tr{edit(AddTrack{"Lead"}).front()};
        edit(RemoveInstrument{tr});
        const auto media = AssetMedia::create(test_rate, 1, make_sine(test_rate, 440.0, 0.5f));
        edit(AdmitAudioAsset{"Tone", media});
        const AudioAssetId asset = session.snapshot().project->assets.back().id;
        edit(AddAudioRegion{tr, asset, {0}, 0, test_rate});
        edit(AddInsert{tr.value, "test.tail-ring", 0});

        const auto full = render_signal(*session.snapshot().project, {test_rate, std::nullopt, true}, devices);
        CHECK_FALSE(full.effect_tail_truncated);
    }

    // Case C: Effect rings for 30 seconds (still audible at the 10 s cap):
    // - Full render reports effect_tail_truncated == true.
    // - Intentional range cut reports effect_tail_truncated == false!
    {
        const auto devices = catalog_with_ringing(30.0, -1.0);
        Session session(Project{"LongRing", 120'000, 1, {}}, devices);
        const auto edit = [&](Command cmd) { return session.commit(session.snapshot().revision, std::span(&cmd, 1)).created; };
        const TrackId tr{edit(AddTrack{"Reverb"}).front()};
        edit(RemoveInstrument{tr});
        const auto media = AssetMedia::create(test_rate, 1, make_sine(test_rate, 440.0, 0.5f));
        edit(AdmitAudioAsset{"Tone", media});
        const AudioAssetId asset = session.snapshot().project->assets.back().id;
        edit(AddAudioRegion{tr, asset, {0}, 0, test_rate});
        edit(AddInsert{tr.value, "test.tail-ring", 0});

        const auto full = render_signal(*session.snapshot().project, {test_rate, std::nullopt, true}, devices);
        CHECK(full.effect_tail_truncated);

        const auto cut = render_signal(*session.snapshot().project, {test_rate, TickRange{{0}, {1920}}, true}, devices);
        CHECK_FALSE(cut.effect_tail_truncated);
    }
}

TEST_CASE("Eight-bar section whose last note ends early renders and exports to exact eight bars",
          "[unit][audio][export]") {
    const auto devices = make_application_devices();
    Session session(Project{"WholeBars", 120'000, 1, {}}, devices);
    const auto edit = [&](Command cmd) { return session.commit(session.snapshot().revision, std::span(&cmd, 1)).created; };

    // 4/4 at 120 BPM: 1 bar = 3840 ticks = 2.0 seconds = 16000 frames at 8000 Hz.
    // 8 bars = 30720 ticks = 16.0 seconds = 128000 frames at 8000 Hz.
    const TrackId tr{edit(AddTrack{"Piano"}).front()};
    const ClipId clip{edit(AddClip{tr, "Intro", {0}, {7680}}).front()};
    edit(AddNote{clip, {{0}, {1920}, 60, 100}}); // Ends halfway through bar 1 (tick 1920).
    edit(AddMarker{"EightBars", {0}, {8 * 3840}});
    edit(AddMarker{"PastEnd", {4 * 3840}, {3840}});

    const auto& project = *session.snapshot().project;
    REQUIRE(playback_extent(project) == Tick{7680}); // Clip ends at bar 2 (7680), note ends at tick 1920.

    // Section keeps its full 8-bar length.
    const auto sec = section_range(project, "EightBars");
    CHECK(sec.start == Tick{0});
    CHECK(sec.end == Tick{8 * 3840});

    // A section starting after arrangement end is still refused.
    CHECK_THROWS_AS(section_range(project, "PastEnd"), Error);

    // Retained stereo render over the 8-bar section produces exact 8 bars (128,000 frames at 8 kHz).
    const auto signal = render_signal(project, {test_rate, sec, true}, devices);
    CHECK(signal.ticks.start == Tick{0});
    CHECK(signal.ticks.end == Tick{8 * 3840});
    CHECK(signal.audio.frame_count() == 16 * test_rate);

    // WAV export over the 8-bar section produces exact 8 bars too.
    const auto temp = std::filesystem::temp_directory_path() / "kj-test-eight-bars.wav";
    std::error_code ignored;
    std::filesystem::remove(temp, ignored);
    ExportControl control;
    const auto dest = select_wave_destination(temp, {});
    const auto exported = export_wave(project, {test_rate, sec, true}, devices, dest, true, control);
    std::filesystem::remove(temp, ignored);
    CHECK(exported.frames == 16 * test_rate);

    // A range starting at or after arrangement end is refused.
    CHECK_THROWS_AS(render_signal(project, {test_rate, TickRange{{7680}, {7680 + 3840}}, true}, devices), Error);
    // A range ending past render_extent(project) is refused.
    const auto limit = render_extent(project);
    CHECK_THROWS_AS(render_signal(project, {test_rate, TickRange{{0}, {limit.value + 960}}, true}, devices), Error);

    // Renders without the new options and inside the arrangement remain deterministic and exact.
    const auto inside_a = render_signal(project, {test_rate, TickRange{{0}, {3840}}, true}, devices);
    const auto inside_b = render_signal(project, {test_rate, TickRange{{0}, {3840}}, true}, devices);
    CHECK(inside_a.audio.frame_count() == 2 * test_rate);
    CHECK(inside_a.audio.stereo == inside_b.audio.stereo);
}
