#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <fstream>
#include <random>
#include <sstream>

namespace {
using namespace kj;
namespace fs = std::filesystem;

// Mono PCM16 at 8 kHz whose sample n is n * step, so offsets are visible in the mix.
std::shared_ptr<const AudioAssetContent> ramp(std::uint32_t frames, std::int16_t step = 1) {
    const auto path = fs::current_path() / ("editing-ramp-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R','I','F','F'};
    const auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
    const auto u16 = [&](std::uint16_t v) { bytes.push_back(static_cast<std::uint8_t>(v)); bytes.push_back(static_cast<std::uint8_t>(v >> 8)); };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16); u16(1); u16(1); u32(8000); u32(16000); u16(2); u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(static_cast<std::uint16_t>(static_cast<std::int16_t>(n * static_cast<std::uint32_t>(step))));
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

std::vector<TrackId> order(const Project& project) {
    std::vector<TrackId> ids;
    for (const auto& track : project.tracks) ids.push_back(track.id);
    return ids;
}

TEST_CASE("Track moves reorder whole subtrees among siblings and reject cycles", "[contract]") {
    Session session(Project{"Order", 120'000, 1, {}});
    const Command setup[]{AddTrack{"A"}, AddTrack{"B"}, AddTrack{"C"}};
    session.commit(0, setup);
    const Command child[]{AddChildTrack{{2}, "B1"}, AddChildTrack{{2}, "B2"}};
    session.commit(1, child);
    // A B B2 B1 C: AddChildTrack inserts directly below the parent.
    REQUIRE(order(*session.snapshot().project) == std::vector<TrackId>{{1}, {2}, {5}, {4}, {3}});

    const Command first[]{MoveTrack{{3}, {}, 0}};
    auto state = session.commit(2, first).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{3}, {1}, {2}, {5}, {4}});

    const Command folder_last[]{MoveTrack{{2}, {}, 2}};
    state = session.commit(state.revision, folder_last).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{3}, {1}, {2}, {5}, {4}});

    const Command folder_first[]{MoveTrack{{2}, {}, 0}};
    state = session.commit(state.revision, folder_first).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{2}, {5}, {4}, {3}, {1}});

    const Command into[]{MoveTrack{{1}, {2}, 1}};
    state = session.commit(state.revision, into).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{2}, {5}, {1}, {4}, {3}});
    CHECK(state.project->tracks[2].parent == TrackId{2});

    const Command cycle[]{MoveTrack{{2}, {1}, 0}};
    CHECK_THROWS_AS(session.commit(state.revision, cycle), Error);
    const Command range[]{MoveTrack{{3}, {}, 3}};
    CHECK_THROWS_AS(session.commit(state.revision, range), Error);
    CHECK(session.snapshot().revision == state.revision);

    std::istringstream batch("KJ-EDIT 1\ntracks.move 4 0 0\n");
    state = session.commit(state.revision, read_batch(batch)).state;
    CHECK(order(*state.project) == std::vector<TrackId>{{4}, {2}, {5}, {1}, {3}});
    CHECK(state.project->tracks.front().parent.value == 0);
}

TEST_CASE("Splitting a clip keeps material and detaches linked sources", "[contract]") {
    Session session(Project{"Split", 120'000, 1, {}});
    const Command setup[]{AddTrack{"Keys"}, AddClip{{1}, "Riff", {960}, {3840}}};
    const auto created = session.commit(0, setup);
    const ClipId clip{created.created.at(1)};
    const Command notes[]{AddNote{clip, {{0}, {480}, 60, 100}}, AddNote{clip, {{1440}, {960}, 62, 90}},
                          AddNote{clip, {{2400}, {480}, 64, 80}}, DuplicateLinked{clip, {1}, {7680}}};
    auto state = session.commit(1, notes).state;
    const auto shared = state.project->tracks[0].clips[0].source;

    const Command bad[]{SplitClip{clip, {960}}};
    CHECK_THROWS_AS(session.commit(state.revision, bad), Error);
    std::istringstream batch("KJ-EDIT 1\nclips.split " + std::to_string(clip.value) + " 2880\n");
    const auto result = session.commit(state.revision, read_batch(batch));
    const auto& project = *result.state.project;
    const auto& clips = project.tracks[0].clips;
    REQUIRE(clips.size() == 3);
    const auto& left = clips[0];
    const auto& right = clips[2];
    CHECK(left.id == clip);
    CHECK(left.start.value == 960);
    CHECK(left.length.value == 1920);
    CHECK(right.start.value == 2880);
    CHECK(right.length.value == 1920);
    CHECK(left.source != shared);
    CHECK(clips[1].source == shared);
    const auto& head = source_of(project, left).notes;
    const auto& tail = source_of(project, right).notes;
    REQUIRE(head.size() == 2);
    CHECK(head[1].data.duration.value == 480);
    REQUIRE(tail.size() == 1);
    CHECK(tail[0].data.start.value == 480);
    CHECK(tail[0].data.pitch == 64);
    CHECK(source_of(project, clips[1]).notes.size() == 3);
}

TEST_CASE("Audio regions split, trim, move and play the selected asset frames", "[contract][audio][persistence]") {
    const auto content = ramp(8000, 3);
    Session session(Project{"Regions", 120'000, 1, {}});
    const Command setup[]{AdmitAudioAsset{"Ramp", content}, AddTrack{"Audio"}, AddTrack{"Other"}};
    session.commit(0, setup);
    const Command place[]{SetTrackAudio{{1}, {1}, {0}}};
    auto state = session.commit(1, place).state;
    REQUIRE(state.project->tracks[0].regions.size() == 1);
    const auto region = state.project->tracks[0].regions[0].id;
    CHECK(state.project->tracks[0].regions[0].frames == 8000);
    // 120 BPM: one quarter is 0.5 s, so tick 960 is frame 4000 at 8 kHz.
    std::istringstream split("KJ-EDIT 1\naudio-regions.split " + std::to_string(region.value) + " 960\n");
    state = session.commit(state.revision, read_batch(split)).state;
    const auto& halves = state.project->tracks[0].regions;
    REQUIRE(halves.size() == 2);
    CHECK(halves[0].frames == 4000);
    CHECK(halves[1].offset == 4000);
    CHECK(halves[1].frames == 4000);
    CHECK(halves[1].start.value == 960);
    CHECK(region_end(*state.project, halves[0]).value == 960);
    const auto tail = halves[1].id;

    const Command beyond[]{TrimAudioRegion{tail, {960}, 4000, 4001}};
    CHECK_THROWS_AS(session.commit(state.revision, beyond), Error);
    const Command trim[]{TrimAudioRegion{tail, {1440}, 6000, 1000}, MoveAudioRegion{region, {2}, {1920}}};
    state = session.commit(state.revision, trim).state;
    CHECK(state.project->tracks[0].regions.size() == 1);
    CHECK(state.project->tracks[1].regions.size() == 1);

    auto plan = prepare_playback(*state.project, 8000, empty_device_catalog);
    REQUIRE(plan.regions.size() == 2);
    auto scratch = std::make_unique<MixScratch>();
    std::array<float, 4> left{}, right{};
    // Tick 1440 is frame 6000. The trimmed region starts at asset frame 6000 and lasts 1000 frames.
    mix_stereo(plan, prepare_mix(*state.project, plan, true), 6000, left, right, *scratch);
    CHECK(std::abs(left[0] - 6000.0f * 3 / 32768) < 1e-4f);
    CHECK(std::abs(left[1] - 6001.0f * 3 / 32768) < 1e-4f);
    mix_stereo(plan, prepare_mix(*state.project, plan, true), 7000, left, right, *scratch);
    CHECK(left[0] == 0.0f);

    std::stringstream wire;
    write_project(wire, *state.project);
    unsigned format{};
    CHECK(read_project(wire, &format) == *state.project);
    CHECK(format == project_format_version);

    const Command remove[]{RemoveAudioRegion{tail}};
    state = session.commit(state.revision, remove).state;
    CHECK(state.project->tracks[0].regions.empty());
    const Command missing[]{RemoveAudioRegion{tail}};
    CHECK_THROWS_AS(session.commit(state.revision, missing), Error);
}

TEST_CASE("Format nine whole-file audio migrates to one full region", "[persistence]") {
    const auto content = ramp(100);
    const auto& media = content->metadata();
    std::ostringstream text;
    text << "KJ-PROJECT 9\nproject \"Old\" 2 1 3 0\nassets 1 2 1\naudio-asset 1 \"Ramp\" " << media.digest << ' '
         << media.media_type << ' ' << media.bytes << ' ' << media.rate << ' ' << media.channels << ' ' << media.frames
         << "\ntempo 1 0 120000\nmeter 2 0 4 4\ntrack 1 \"Old\" 0 0 0 0 \"kj.reference-sine\" 1 0 0\nlane 0 1 480\nend\n";
    std::istringstream input(text.str());
    unsigned version{};
    const auto old = read_project(input, &version);
    REQUIRE(version == 9);
    REQUIRE(old.tracks.front().regions.size() == 1);
    const auto& region = old.tracks.front().regions.front();
    CHECK(region.id.value == 2);
    CHECK(old.next_id == 3);
    CHECK(region.start.value == 480);
    CHECK(region.offset == 0);
    CHECK(region.frames == 100);
}

TEST_CASE("Peak summaries match a direct scan at every resolution", "[unit]") {
    const auto content = ramp(70'000, 1);
    const auto samples = content->samples();
    for (const auto& [first, last] : {std::pair<std::uint64_t, std::uint64_t>{0, 1}, {5, 70}, {63, 65}, {100, 9000},
                                     {1, 69'999}, {4096, 20'480}, {33'333, 66'666}}) {
        float low = 1, high = -1;
        double energy = 0;
        for (auto frame = first; frame < last; ++frame) {
            low = std::min(low, samples[frame]);
            high = std::max(high, samples[frame]);
            energy += static_cast<double>(samples[frame]) * samples[frame];
        }
        const auto summary = content->summarize(0, first, last);
        CHECK(summary.low == low);
        CHECK(summary.high == high);
        CHECK(std::abs(summary.rms - std::sqrt(energy / static_cast<double>(last - first))) < 1e-3);
    }
    CHECK(content->summarize(1, 0, 10) == WaveformSummary{});
    CHECK(content->peak_bytes() < samples.size_bytes() / 8);
}

} // namespace
