// #332 (ADR-154): align a track in time with frame precision without a format change.
#include "../test_devices.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/channel_render.hpp>
#include <kj/phase.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace kj;

namespace {

std::vector<float> tones(std::size_t frames, std::size_t silent_start = 0, std::size_t silent_end = 0, unsigned seed = 1) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> noise(-0.2f, 0.2f);
    std::vector<float> result(frames, 0.0f);
    for (std::size_t i = silent_start; i + silent_end < frames && i < frames - silent_end; ++i)
        result[i] = static_cast<float>(0.45 * std::sin(2 * std::numbers::pi * 220.0 * static_cast<double>(i) / 48000.0)) +
                    noise(random);
    return result;
}

struct Work {
    Session session{Project{"Align", 120'000, 1, {}}, test::devices()};

    std::string edit(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? std::string{} : std::to_string(result.created.front());
    }
    std::string admit(const std::string& name, unsigned rate, const std::vector<float>& samples) {
        const std::array<Command, 1> command{AdmitAudioAsset{name, AssetMedia::create(rate, 1, samples)}};
        session.commit(session.snapshot().revision, command);
        return std::to_string(session.snapshot().project->assets.back().id.value);
    }
    void align(std::span<const Command> commands) { session.commit(session.snapshot().revision, commands); }
    void align(std::initializer_list<Command> commands) {
        const std::vector<Command> list(commands);
        align(std::span<const Command>(list));
    }
    template<std::size_t N>
    void align(const std::array<Command, N>& commands) {
        align(std::span<const Command>(commands));
    }
    const Project& project() const { return *session.snapshot().project; }
    const Track& track(const std::string& id) const {
        return *std::ranges::find(project().tracks, TrackId{std::stoull(id)}, &Track::id);
    }
};

} // namespace

TEST_CASE("ALIGN-001 moves the source window with preview, anchors and undo", "[contract]") {
    Work work;
    const auto samples = tones(4000, 1210, 1010);
    const auto first = work.admit("First", 48'000, samples);
    const auto second = work.admit("Second", 48'000, samples);
    const auto a = work.edit("tracks.add \"Reference\"");
    const auto b = work.edit("tracks.add \"Later\"");
    // track asset at offset frames snap stretch pitch fadeIn fadeOut gain reversed
    const auto region = work.edit("audio-regions.place " + b + " " + first + " 960 1000 2000 500 1000000 0 100 200 0 0");
    work.edit("audio-regions.add-take " + region + " " + second + " 1200 0");
    const auto before = work.project();
    const std::array<Command, 1> command{AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{3840}, 10}};
    const auto start_tick = before.tracks[1].regions.front().start;
    const auto preview = work.session.preview(work.session.snapshot().revision, command);
    CHECK(work.project() == before);
    auto candidate = *preview.state.project;
    const auto& previewed = std::ranges::find(candidate.tracks, TrackId{std::stoull(b)}, &Track::id)->regions.front();
    CHECK(previewed.start == start_tick);
    CHECK(previewed.offset == 990);
    CHECK(previewed.snap == 510);
    CHECK(previewed.fade_in == 100);
    CHECK(previewed.fade_out == 200);
    REQUIRE(previewed.takes.size() == 1);
    CHECK(previewed.takes[0].offset == 1190);

    work.align(command);
    const auto& moved = work.track(b).regions.front();
    CHECK(moved.start == start_tick);
    CHECK(moved.offset == 990);
    CHECK(moved.frames == 2000);
    CHECK(moved.snap == 510);
    CHECK(moved.fade_in == 100);
    CHECK(moved.fade_out == 200);
    CHECK(moved.takes[0].offset == 1190);
    work.session.undo(work.session.snapshot().revision);
    CHECK(work.project() == before);

    // Earlier by 7 frames: larger offset, snap follows the same source frame.
    const std::array<Command, 1> earlier{AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{3840}, -7}};
    work.align(earlier);
    const auto& back = work.track(b).regions.front();
    CHECK(back.offset == 1007);
    CHECK(back.snap == 493);
    CHECK(back.takes[0].offset == 1207);
    work.session.undo(work.session.snapshot().revision);
    CHECK(work.project() == before);
}

TEST_CASE("ALIGN-001 moves the start tick when the window has no material before it and refuses lost sound", "[contract]") {
    Work work;
    const auto quiet_then_sound = tones(3000, 100, 200);
    const auto sound_from_start = tones(3000, 0, 200);
    const auto quiet = work.admit("QuietStart", 48'000, quiet_then_sound);
    const auto loud = work.admit("LoudStart", 48'000, sound_from_start);
    const auto a = work.edit("tracks.add \"Reference\"");
    const auto b = work.edit("tracks.add \"Quiet\"");
    const auto c = work.edit("tracks.add \"Loud\"");
    const auto quiet_region = work.edit("audio-regions.place " + b + " " + quiet + " 100 0 2000 100 1000000 0 0 0 0 0");
    work.edit("audio-regions.place " + c + " " + loud + " 100 0 2000 0 1000000 0 0 0 0 0");
    (void) quiet_region;
    // At 48 kHz and 120 BPM one tick is 25 frames. Offset 0 cannot go smaller by 5 frames, so the start moves one tick
    // later (25 frames) and the offset grows by 25 - 5 = 20 frames; the first 20 quiet frames are dropped and the item
    // shortens by 20 frames.
    const std::array<Command, 1> later{AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{3840}, 5}};
    work.align(later);
    const auto& moved = work.track(b).regions.front();
    CHECK(moved.start == Tick{97}); // Placed at tick 100 with a snap point 4 ticks before the start.
    CHECK(moved.offset == 20);
    CHECK(moved.frames == 1980);
    CHECK(moved.snap == 80); // Source frame 100 stays the accent.
    work.session.undo(work.session.snapshot().revision);

    // The loud start holds sound, so the same alignment is refused and the project is unchanged.
    const auto before = work.project();
    const std::array<Command, 1> refused{AlignTrackPhase{TrackId{std::stoull(c)}, TrackId{std::stoull(a)}, Tick{0}, Tick{3840}, 5}};
    try {
        work.align(refused);
        FAIL("Aligning cut sound at the start");
    } catch (const Error& error) {
        CHECK(std::string(error.what()).find("start of the recording") != std::string::npos);
    }
    CHECK(work.project() == before);

    // Dropping sound at the end or start without a fallback tick move is refused too.
    const auto d = work.edit("tracks.add \"Edges\"");
    work.edit("audio-regions.place " + d + " " + loud + " 500 100 2000 0 1000000 0 0 0 0 0");
    const auto edges_before = work.project();
    try {
        work.align({AlignTrackPhase{TrackId{std::stoull(d)}, TrackId{std::stoull(a)}, Tick{0}, Tick{3840}, 5}});
        FAIL("Aligning cut sound at the end");
    } catch (const Error& error) {
        CHECK(std::string(error.what()).find("end of the recording") != std::string::npos);
    }
    try {
        work.align({AlignTrackPhase{TrackId{std::stoull(d)}, TrackId{std::stoull(a)}, Tick{0}, Tick{3840}, -5}});
        FAIL("Aligning cut sound at the start");
    } catch (const Error& error) {
        CHECK(std::string(error.what()).find("start of the recording") != std::string::npos);
    }
    CHECK(work.project() == edges_before);
}

TEST_CASE("ALIGN-001 refuses stretched items, bad cuts, overlaps, groups and mixed rates", "[contract]") {
    Work work;
    const auto samples = tones(5000, 100, 100);
    const auto one = work.admit("One", 48'000, samples);
    const auto two = work.admit("Two", 48'000, samples);
    const auto other = work.admit("OtherRate", 44'100, std::vector<float>(6000, 0.0f));
    const auto a = work.edit("tracks.add \"Reference\"");
    const auto b = work.edit("tracks.add \"Target\"");
    const auto region = work.edit("audio-regions.place " + b + " " + one + " 0 0 2000 0 1000000 0 0 0 0 0");
    const auto before = work.project();

    // Stretched item.
    work.edit("audio-regions.set-time-pitch " + region + " 1500000 0");
    CHECK_THROWS_AS(work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{1920}, 5}}), Error);
    work.edit("audio-regions.set-time-pitch " + region + " 1000000 0");

    // Two continuous cuts: moving only one is refused; both move and stay continuous.
    work.edit("audio-regions.trim " + region + " 0 0 1000");
    const auto second = work.edit("audio-regions.add " + b + " " + one + " 40 1000 1000");
    (void) second;
    const auto cuts_before = work.project();
    CHECK_THROWS_AS(work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{20}, 5}}), Error);
    work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{1920}, 5}});
    {
        const auto& regions = work.track(b).regions;
        REQUIRE(regions.size() == 2);
        CHECK(regions[0].offset + regions[0].frames == regions[1].offset);
        const TempoIndex clock(work.project().tempos, 48'000);
        CHECK(clock.frame(regions[1].start).value == clock.frame(regions[0].start).value + regions[0].frames);
    }
    work.session.undo(work.session.snapshot().revision);
    CHECK(work.project() == cuts_before);

    // Mixed sample rate in the range.
    work.edit("audio-regions.add " + b + " " + other + " 100 0 1000");
    CHECK_THROWS_AS(work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{1920}, 5}}), Error);
    work.edit("audio-regions.remove " + std::to_string(work.track(b).regions.back().id.value));

    // Grouped with an item on another track: refused.
    work.edit("audio-regions.set-group " + std::to_string(work.track(b).regions.front().id.value) + " 7");
    const auto grouped = work.edit("audio-regions.place " + a + " " + two + " 0 0 1000 0 1000000 0 0 0 0 0");
    work.edit("audio-regions.set-group " + grouped + " 7");
    CHECK_THROWS_AS(work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{1920}, 5}}), Error);
    work.edit("audio-regions.set-group " + std::to_string(work.track(b).regions.front().id.value) + " 0");
    work.edit("audio-regions.set-group " + grouped + " 0");
    work.edit("audio-regions.remove " + grouped);

    // Overlap with an item outside the range: refused.
    const auto outside = work.edit("audio-regions.place " + b + " " + two + " 50 0 500 0 1000000 0 0 0 0 0");
    (void) outside;
    CHECK_THROWS_AS(work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{20}, 5}}), Error);
    CHECK(work.project() != before);
}

namespace {
std::vector<float> pulse_signal(std::size_t frames) {
    std::vector<float> samples(frames, 0.0f);
    std::mt19937 random(9);
    std::uniform_real_distribution<float> noise(-0.45f, 0.45f);
    for (std::size_t i = 0; i < frames; ++i)
        samples[i] = noise(random) * std::exp(-static_cast<float>(i % 12'000) / 3'000.0f);
    return samples;
}
} // namespace

TEST_CASE("ALIGN-002 align, analyze again, undo and rendered audio match the moved track", "[contract][audio]") {
    Work work;
    constexpr std::size_t padding = 500, content = 24'000, delay = 48;
    const auto base = pulse_signal(content);
    std::vector<float> file_a(padding + content + padding, 0.0f);
    std::vector<float> file_b(padding + delay + content + padding, 0.0f);
    std::copy(base.begin(), base.end(), file_a.begin() + padding);
    std::copy(base.begin(), base.end(), file_b.begin() + padding + delay);
    const auto asset_a = work.admit("Reference", 48'000, file_a);
    const auto asset_b = work.admit("Later", 48'000, file_b);
    const auto a = work.edit("tracks.add \"Reference\"");
    const auto b = work.edit("tracks.add \"Later\"");
    work.edit("audio-regions.place " + a + " " + asset_a + " 0 " + std::to_string(padding) + " " + std::to_string(content));
    const auto region = work.edit("audio-regions.place " + b + " " + asset_b + " 0 " + std::to_string(padding) + " " + std::to_string(content));
    (void) region;
    PhaseRequest request;
    request.tracks = {TrackId{std::stoull(a)}, TrackId{std::stoull(b)}};
    request.range = {Tick{0}, Tick{1920}};
    const auto before = analyze_phase(work.project(), request);
    REQUIRE(before.pairs.size() == 1);
    REQUIRE(before.pairs[0].measurements.size() == 1);
    const auto heard = before.pairs[0].measurements[0].heard_delay_frames;
    CHECK(std::abs(heard - static_cast<double>(delay)) <= 1.0);
    const auto wanted = -static_cast<int>(std::llround(heard));

    const auto project_before = work.project();
    const auto rendered_before = render_channel(project_before, {.channel = TrackId{std::stoull(b)}.value, .before_effects = true, .range = TickRange{Tick{0}, Tick{1920}}, .tail = false, .sample_rate = 48'000},
                                                 test::devices());
    const std::array<Command, 1> command{AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{0}, Tick{1920}, wanted}};
    const auto preview = work.session.preview(work.session.snapshot().revision, command);
    CHECK(work.project() == project_before);
    REQUIRE(preview.state.project->tracks[1].regions.front().offset == padding + static_cast<std::uint64_t>(-wanted));
    work.align(command);
    const auto after = analyze_phase(work.project(), request);
    REQUIRE(after.pairs.size() == 1);
    REQUIRE(after.pairs[0].measurements.size() == 1);
    INFO("heard " << heard << " wanted " << wanted << " after delay " << after.pairs[0].measurements[0].heard_delay_frames
                  << " strength " << after.pairs[0].measurements[0].strength << " clarity " << after.pairs[0].measurements[0].clarity
                  << " offset " << work.track(b).regions.front().offset);
    CHECK(std::abs(after.pairs[0].measurements[0].heard_delay_frames) <= 1.0);
    REQUIRE(after.pairs[0].measurements[0].clear);

    const auto rendered_after = render_channel(work.project(), {.channel = TrackId{std::stoull(b)}.value, .before_effects = true, .range = TickRange{Tick{0}, Tick{1920}}, .tail = false, .sample_rate = 48'000},
                                                test::devices());
    REQUIRE(rendered_before.channels == rendered_after.channels);
    const auto channels = rendered_before.channels;
    const auto shift = -wanted;
    for (std::size_t frame = 0; frame + static_cast<std::size_t>(shift) + 100 < content; ++frame) {
        for (unsigned channel = 0; channel < channels; ++channel) {
            const auto old_value = rendered_before.samples[(frame + static_cast<std::size_t>(shift)) * channels + channel];
            const auto new_value = rendered_after.samples[frame * channels + channel];
            if (std::abs(old_value - new_value) > 1e-5f) {
                INFO("frame " << frame << " channel " << channel << " old " << old_value << " new " << new_value);
                REQUIRE(std::abs(old_value - new_value) <= 1e-5f);
            }
        }
    }
    work.session.undo(work.session.snapshot().revision);
    CHECK(work.project() == project_before);
}

TEST_CASE("ALIGN-003 44.1 kHz recordings align within one frame in 48 kHz playback and under tempo ramps", "[contract][audio]") {
    Work work;
    constexpr unsigned file_rate = 44'100;
    const std::size_t frames = 26'460; // 0.6 s at 44.1 kHz
    std::vector<float> samples = tones(frames, 500, 500, 4);
    const auto asset = work.admit("FortyFour", file_rate, samples);
    const auto a = work.edit("tracks.add \"Reference\"");
    const auto b = work.edit("tracks.add \"Target\"");
    // A ramp: 120 BPM falls to 90 BPM over the first 8 beats.
    const auto tempo1 = work.edit("tempo.add-point 7680 90000");
    (void) tempo1;
    work.edit("tempo.set-ramp 1 1");
    work.edit("audio-regions.place " + b + " " + asset + " 1920 400 12000 0 1000000 0 0 0 0 0");
    const auto shift = -13; // Move earlier by 13 frames at 44.1 kHz; offset grows by 13.
    const auto before = work.project();
    work.align({AlignTrackPhase{TrackId{std::stoull(b)}, TrackId{std::stoull(a)}, Tick{1500}, Tick{4000}, shift}});
    CHECK(work.track(b).regions.front().offset == 413);
    CHECK(work.track(b).regions.front().start == Tick{1920});
    // Rendered at 48 kHz, the content is 13 / 44100 seconds earlier: 14.15 frames, within one 48 kHz frame.
    const auto old_render = render_channel(before, {.channel = TrackId{std::stoull(b)}.value, .before_effects = true, .tail = false, .sample_rate = 48'000}, test::devices());
    const auto new_render = render_channel(work.project(), {.channel = TrackId{std::stoull(b)}.value, .before_effects = true, .tail = false, .sample_rate = 48'000}, test::devices());
    const auto first_loud = [](const ChannelRender& render) {
        for (std::size_t i = 0; i < render.frames(); ++i)
            for (unsigned c = 0; c < render.channels; ++c)
                if (std::abs(render.samples[i * render.channels + c]) > 0.05f) return static_cast<std::int64_t>(i);
        return std::int64_t{-1};
    };
    const auto old_frame = first_loud(old_render), new_frame = first_loud(new_render);
    REQUIRE(old_frame >= 0);
    REQUIRE(new_frame >= 0);
    const auto expected = static_cast<double>(shift) * 48'000.0 / 44'100.0;
    INFO("old " << old_frame << " new " << new_frame << " expected " << expected);
    CHECK(std::abs(static_cast<double>(new_frame - old_frame) - expected) <= 1.5);
}
