// #332 (ADR-154): align for real recordings, lost-material rule, stereo, takes, cuts and crossfades.
#include "../test_devices.hpp"

#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/asset_media.hpp>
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

std::vector<float> room_noise(std::size_t frames, double dbfs, unsigned seed = 5) {
    std::mt19937 random(seed);
    const auto amplitude = static_cast<float>(std::pow(10.0, dbfs / 20.0));
    std::uniform_real_distribution<float> uniform(-amplitude, amplitude);
    std::vector<float> samples(frames);
    for (auto& sample : samples) sample = uniform(random);
    return samples;
}

std::vector<float> tone(std::size_t frames, float amplitude = 0.5f) {
    std::vector<float> samples(frames);
    for (std::size_t i = 0; i < frames; ++i)
        samples[i] = static_cast<float>(amplitude * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / 48'000.0));
    return samples;
}

std::vector<float> quiet_with_middle(std::size_t frames, unsigned seed = 7) {
    auto samples = room_noise(frames, -65.0, seed);
    for (std::size_t i = frames / 4; i < frames / 2; ++i)
        samples[i] += static_cast<float>(0.3 * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / 48'000.0));
    return samples;
}

struct Work {
    Session session{Project{"Align review", 120'000, 1, {}}, test::devices()};

    std::string edit(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? std::string{} : std::to_string(result.created.front());
    }
    std::string admit(const std::string& name, unsigned rate, unsigned channels, const std::vector<float>& samples) {
        const std::array<Command, 1> command{AdmitAudioAsset{name, AssetMedia::create(rate, channels, samples)}};
        session.commit(session.snapshot().revision, command);
        return std::to_string(session.snapshot().project->assets.back().id.value);
    }
    EditResult align(std::initializer_list<Command> commands) {
        const std::vector<Command> list(commands);
        return session.commit(session.snapshot().revision, std::span<const Command>(list));
    }
    void undo() { session.undo(session.snapshot().revision); }
    const Project& project() const { return *session.snapshot().project; }
    const Track& track(const std::string& id) const {
        return *std::ranges::find(project().tracks, TrackId{std::stoull(id)}, &Track::id);
    }
};

} // namespace

TEST_CASE("ALIGN-004 whole files at tick zero move in both directions and report lost material", "[contract]") {
    Work work;
    const auto asset = work.admit("Whole", 48'000, 1, quiet_with_middle(24'000));
    const auto reference = work.edit("tracks.add \"Reference\"");
    const auto target = work.edit("tracks.add \"Target\"");
    work.edit("audio-regions.place " + target + " " + asset + " 0 0 24000 0 1000000 0 0 0 0 0");
    // 300 frames is exactly 12 ticks at 120 BPM: the whole item moves later with no loss.
    const auto later = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                   Tick{3840}, 300}});
    REQUIRE(later.alignments.size() == 1);
    CHECK(later.alignments.front().lost_start_frames == 0);
    CHECK(later.alignments.front().lost_end_frames == 0);
    const auto& moved_later = work.track(target).regions.front();
    CHECK(moved_later.start == Tick{12});
    CHECK(moved_later.offset == 0);
    CHECK(moved_later.frames == 24'000);
    work.undo();

    // Moving earlier from tick zero cannot move the start before the song: the beginning is dropped and the item shortens.
    const auto earlier = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                     Tick{3840}, -300}});
    REQUIRE(earlier.alignments.size() == 1);
    CHECK(earlier.alignments.front().lost_start_frames == 300);
    CHECK(earlier.alignments.front().lost_end_frames == 0);
    CHECK(earlier.alignments.front().lost_peak_dbfs > -85.0);
    CHECK(earlier.alignments.front().lost_peak_dbfs <= -50.0);
    const auto& moved_earlier = work.track(target).regions.front();
    CHECK(moved_earlier.start == Tick{0});
    CHECK(moved_earlier.offset == 300);
    CHECK(moved_earlier.frames == 23'700);
    work.undo();

    // A fractional tick keeps the loss below half a tick.
    const auto fractional = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                        Tick{3840}, 13}});
    REQUIRE(fractional.alignments.size() == 1);
    CHECK(fractional.alignments.front().lost_start_frames == 12);
    const auto& moved_fractional = work.track(target).regions.front();
    CHECK(moved_fractional.start == Tick{1});
    CHECK(moved_fractional.offset == 12);
    CHECK(moved_fractional.frames == 23'988);
    work.undo();

    const auto fractional_earlier = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)},
                                                                Tick{0}, Tick{3840}, -13}});
    REQUIRE(fractional_earlier.alignments.size() == 1);
    CHECK(fractional_earlier.alignments.front().lost_start_frames == 13);
    CHECK(work.track(target).regions.front().offset == 13);
    CHECK(work.track(target).regions.front().frames == 23'987);
}

TEST_CASE("ALIGN-004 noise floors pass, attacks at an edge refuse, and the peak is readable", "[contract]") {
    for (const auto dbfs : {-75.0, -65.0, -50.0}) {
        Work work;
        const auto asset = work.admit("Noise", 48'000, 1, room_noise(5000, dbfs));
        const auto reference = work.edit("tracks.add \"Reference\"");
        const auto target = work.edit("tracks.add \"Target\"");
        work.edit("audio-regions.place " + target + " " + asset + " 0 0 5000 0 1000000 0 0 0 0 0");
        INFO("noise floor " << dbfs);
        const auto result = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                        Tick{960}, -200}});
        REQUIRE(result.alignments.size() == 1);
        CHECK(result.alignments.front().lost_start_frames == 200);
        CHECK(result.alignments.front().lost_peak_dbfs > dbfs - 7.0);
        CHECK(result.alignments.front().lost_peak_dbfs <= dbfs + 0.1);
        CHECK(work.track(target).regions.front().offset == 200);
        CHECK(work.track(target).regions.front().frames == 4800);
    }

    Work work;
    const auto sharp = work.admit("Attack", 48'000, 1, tone(4000));
    const auto reference = work.edit("tracks.add \"Reference\"");
    const auto target = work.edit("tracks.add \"Target\"");
    work.edit("audio-regions.place " + target + " " + sharp + " 0 0 2000 0 1000000 0 0 0 0 0");
    const auto before = work.project();
    try {
        work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0}, Tick{960}, -100}});
        FAIL("An attack at the start was dropped");
    } catch (const Error& error) {
        const std::string message = error.what();
        CHECK(message.find("start of the recording") != std::string::npos);
        CHECK(message.find("peak") != std::string::npos);
        CHECK(message.find("-40") != std::string::npos);
    }
    CHECK(work.project() == before);
}

TEST_CASE("ALIGN-004 trimmed items in continuous sound move without loss only when the tick grid allows", "[contract]") {
    Work work;
    const auto asset = work.admit("Continuous", 48'000, 1, tone(20'000));
    const auto reference = work.edit("tracks.add \"Reference\"");
    const auto target = work.edit("tracks.add \"Target\"");
    work.edit("audio-regions.place " + target + " " + asset + " 100 1000 10000 0 1000000 0 0 0 0 0");
    // Exact 12-tick moves keep both edges: the start tick moves and the source window stays.
    work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0}, Tick{3840}, 300}});
    CHECK(work.track(target).regions.front().start == Tick{112});
    CHECK(work.track(target).regions.front().offset == 1000);
    CHECK(work.track(target).regions.front().frames == 10'000);
    work.undo();
    work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0}, Tick{3840}, -300}});
    CHECK(work.track(target).regions.front().start == Tick{88});
    CHECK(work.track(target).regions.front().offset == 1000);
    CHECK(work.track(target).regions.front().frames == 10'000);
    work.undo();
    // A fractional tick with both edges in continuous sound loses an attack on either edge and refuses.
    const auto before = work.project();
    CHECK_THROWS_AS(work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                Tick{3840}, 13}}), Error);
    CHECK(work.project() == before);
}

TEST_CASE("ALIGN-004 punched takes move together and any noisy take at the edge refuses", "[contract]") {
    Work quiet;
    const auto quiet_asset = quiet.admit("Quiet", 48'000, 1, room_noise(6000, -65.0));
    const auto quiet_take = quiet.admit("QuietTake", 48'000, 1, room_noise(6000, -65.0, 9));
    const auto ref = quiet.edit("tracks.add \"Reference\"");
    const auto target = quiet.edit("tracks.add \"Target\"");
    const auto region = quiet.edit("audio-regions.place " + target + " " + quiet_asset + " 0 0 5000 0 1000000 0 0 0 0 0");
    quiet.edit("audio-regions.add-take " + region + " " + quiet_take + " 100 0");
    const auto result = quiet.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(ref)}, Tick{0},
                                                     Tick{960}, -200}});
    REQUIRE(result.alignments.size() == 1);
    CHECK(result.alignments.front().lost_start_frames == 200);
    const auto& moved = quiet.track(target).regions.front();
    CHECK(moved.offset == 200);
    CHECK(moved.frames == 4800);
    REQUIRE(moved.takes.size() == 1);
    CHECK(moved.takes.front().offset == 300);

    Work loud;
    const auto loud_asset = loud.admit("LoudTake", 48'000, 1, tone(6000));
    const auto loud_ref = loud.edit("tracks.add \"Reference\"");
    const auto loud_target = loud.edit("tracks.add \"Target\"");
    const auto loud_region = loud.edit("audio-regions.place " + loud_target + " " + quiet_asset + " 0 0 5000 0 1000000 0 0 0 0 0");
    loud.edit("audio-regions.add-take " + loud_region + " " + loud_asset + " 0 0");
    const auto before = loud.project();
    CHECK_THROWS_AS(loud.align({AlignTrackPhase{TrackId{std::stoull(loud_target)}, TrackId{std::stoull(loud_ref)}, Tick{0},
                                                Tick{960}, -200}}), Error);
    CHECK(loud.project() == before);
}

TEST_CASE("ALIGN-004 cuts from one recording stay continuous and cover their internal boundary", "[contract]") {
    Work work;
    auto samples = room_noise(5000, -70.0);
    for (std::size_t i = 1000; i < 1020; ++i) samples[i] = 0.5f; // Loud on the old second-cut boundary.
    const auto asset = work.admit("Cut", 48'000, 1, samples);
    const auto reference = work.edit("tracks.add \"Reference\"");
    const auto target = work.edit("tracks.add \"Target\"");
    work.edit("audio-regions.add " + target + " " + asset + " 0 0 1000");
    work.edit("audio-regions.add " + target + " " + asset + " 40 1000 1000");
    const auto result = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                    Tick{1920}, 5}});
    REQUIRE(result.alignments.size() == 1);
    CHECK(result.alignments.front().lost_start_frames == 20);
    const auto& regions = work.track(target).regions;
    REQUIRE(regions.size() == 2);
    CHECK(regions[0].offset == 20);
    CHECK(regions[1].offset == 1020);
    CHECK(regions[0].frames == 1000);
    CHECK(regions[1].frames == 1000);
    const TempoIndex clock(work.project().tempos, 48'000);
    CHECK(clock.frame(regions[1].start).value == clock.frame(regions[0].start).value + 1000);
}

TEST_CASE("ALIGN-004 crossfades keep their overlap and fades", "[contract]") {
    Work work;
    auto samples = room_noise(6000, -70.0);
    for (std::size_t i = 500; i < 1600; ++i) samples[i] += 0.3f;
    for (std::size_t i = 2500; i < 3500; ++i) samples[i] += 0.25f;
    const auto asset = work.admit("Cross", 48'000, 1, samples);
    const auto reference = work.edit("tracks.add \"Reference\"");
    const auto target = work.edit("tracks.add \"Target\"");
    work.edit("audio-regions.place " + target + " " + asset + " 0 0 2000 0 1000000 0 0 200 0");
    work.edit("audio-regions.place " + target + " " + asset + " 72 2000 2000 0 1000000 0 200 0 0");
    const auto before = work.project();
    const auto result = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                    Tick{1920}, 13}});
    REQUIRE(result.alignments.size() == 1);
    const auto& regions = work.track(target).regions;
    REQUIRE(regions.size() == 2);
    CHECK(regions[0].fade_out == 200);
    CHECK(regions[1].fade_in == 200);
    const TempoIndex clock(work.project().tempos, 48'000);
    const auto overlap_of = [&](const Project& project) {
        const auto& list = project.tracks[1].regions;
        const auto firstStart = clock.frame(list[0].start).value;
        const auto secondStart = clock.frame(list[1].start).value;
        return std::min(firstStart + list[0].frames, secondStart + list[1].frames) - std::max(firstStart, secondStart);
    };
    CHECK(overlap_of(work.project()) == overlap_of(before));
    CHECK(overlap_of(work.project()) == 200);
    CHECK(regions[1].offset - regions[0].offset == 2000);
    work.undo();
    CHECK(work.project() == before);
}

TEST_CASE("ALIGN-004 candidate ticks prefer the least lost material at 44.1 kHz and under a tempo ramp", "[contract]") {
    {
        Work work;
        const auto samples = room_noise(12'000, -64.0, 21);
        const auto asset = work.admit("FortyOne", 44'100, 1, samples);
        const auto reference = work.edit("tracks.add \"Reference\"");
        const auto target = work.edit("tracks.add \"Target\"");
        work.edit("audio-regions.place " + target + " " + asset + " 0 0 12000 0 1000000 0 0 0 0 0");
        const auto before = work.project();
        const auto result = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)},
                                                        Tick{0}, Tick{960}, 400}});
        REQUIRE(result.alignments.size() == 1);
        const auto& report = result.alignments.front();
        CHECK(report.lost_start_frames <= 23);
        CHECK(report.lost_end_frames == 0);
        CHECK(report.lost_start_frames + report.lost_end_frames > 0);
        CHECK(report.lost_peak_dbfs <= -40.0);
        const auto& region = work.track(target).regions.front();
        const TempoIndex clock(work.project().tempos, 44'100);
        const auto oldStart = static_cast<std::int64_t>(TempoIndex(before.tempos, 44'100).frame(before.tracks[1].regions.front().start).value);
        const auto newStart = static_cast<std::int64_t>(clock.frame(region.start).value);
        const auto oldOffset = static_cast<std::int64_t>(before.tracks[1].regions.front().offset);
        const auto newOffset = static_cast<std::int64_t>(region.offset);
        CHECK((newStart - oldStart) - (newOffset - oldOffset) == 400);
        CHECK(region.frames == 12'000 - report.lost_start_frames);
    }
    {
        Work work;
        const auto samples = room_noise(12'000, -64.0, 22);
        const auto asset = work.admit("Ramped", 48'000, 1, samples);
        const auto reference = work.edit("tracks.add \"Reference\"");
        const auto target = work.edit("tracks.add \"Target\"");
        work.edit("tempo.add-point 7680 90000");
        work.edit("tempo.set-ramp 1 1");
        work.edit("audio-regions.place " + target + " " + asset + " 1920 1000 10000 0 1000000 0 0 0 0 0");
        const auto before = work.project();
        const auto result = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)},
                                                        Tick{1500}, Tick{4000}, 137}});
        REQUIRE(result.alignments.size() == 1);
        const auto loss = result.alignments.front().lost_start_frames + result.alignments.front().lost_end_frames;
        CHECK(loss <= 25);
        const auto& region = work.track(target).regions.front();
        const auto oldStart = static_cast<std::int64_t>(TempoIndex(before.tempos, 48'000).frame(before.tracks[1].regions.front().start).value);
        const auto newStart = static_cast<std::int64_t>(TempoIndex(work.project().tempos, 48'000).frame(region.start).value);
        const auto oldOffset = static_cast<std::int64_t>(before.tracks[1].regions.front().offset);
        const auto newOffset = static_cast<std::int64_t>(region.offset);
        CHECK((newStart - oldStart) - (newOffset - oldOffset) == 137);
    }
    {
        // Minimal lost frames first: 12 at the next tick beats 13 at the same tick, even though the tick moves.
        Work work;
        const auto asset = work.admit("Prefer", 48'000, 1, room_noise(20'000, -64.0, 23));
        const auto reference = work.edit("tracks.add \"Reference\"");
        const auto target = work.edit("tracks.add \"Target\"");
        work.edit("audio-regions.place " + target + " " + asset + " 100 1000 10000 0 1000000 0 0 0 0 0");
        const auto result = work.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)},
                                                        Tick{0}, Tick{3840}, 13}});
        REQUIRE(result.alignments.size() == 1);
        CHECK(result.alignments.front().lost_start_frames == 12);
        CHECK(result.alignments.front().lost_end_frames == 0);
        const auto& region = work.track(target).regions.front();
        CHECK(region.start == Tick{101});
        CHECK(region.offset == 1012);
        CHECK(region.frames == 9988);
    }
}

TEST_CASE("ALIGN-004 stereo edges check every channel", "[contract]") {
    Work stereo;
    std::vector<float> channels(6000 * 2, 0.0f);
    // Right channel only: the edge check must not look at the left channel alone.
    for (std::size_t i = 0; i < 200; ++i) channels[i * 2 + 1] = 0.5f;
    const auto asset = stereo.admit("Stereo", 48'000, 2, channels);
    const auto reference = stereo.edit("tracks.add \"Reference\"");
    const auto target = stereo.edit("tracks.add \"Target\"");
    stereo.edit("audio-regions.place " + target + " " + asset + " 0 0 5000 0 1000000 0 0 0 0 0");
    CHECK_THROWS_AS(stereo.align({AlignTrackPhase{TrackId{std::stoull(target)}, TrackId{std::stoull(reference)}, Tick{0},
                                                    Tick{960}, -200}}), Error);

    Work quiet;
    std::vector<float> quietChannels(6000 * 2, 0.0f);
    const auto quietSamples = room_noise(6000, -65.0, 13);
    for (std::size_t i = 0; i < 6000; ++i) {
        quietChannels[i * 2] = quietSamples[i];
        quietChannels[i * 2 + 1] = quietSamples[i];
    }
    const auto quietAsset = quiet.admit("StereoQuiet", 48'000, 2, quietChannels);
    const auto quietRef = quiet.edit("tracks.add \"Reference\"");
    const auto quietTarget = quiet.edit("tracks.add \"Target\"");
    quiet.edit("audio-regions.place " + quietTarget + " " + quietAsset + " 0 0 5000 0 1000000 0 0 0 0 0");
    const auto result = quiet.align({AlignTrackPhase{TrackId{std::stoull(quietTarget)}, TrackId{std::stoull(quietRef)},
                                                     Tick{0}, Tick{960}, -200}});
    REQUIRE(result.alignments.size() == 1);
    CHECK(result.alignments.front().lost_start_frames == 200);
    CHECK(result.alignments.front().lost_peak_dbfs <= -50.0);
}
