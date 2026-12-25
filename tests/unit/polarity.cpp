// #231 (ADR-092): the polarity of a track.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/channel_render.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/production_render.hpp"

#include <cmath>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 8000;

std::uint64_t id_of(const std::string& text) { return std::stoull(text); }

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}

// Two tracks with the same recording, and a bus.
struct Song {
    Song() {
        std::vector<float> samples(1600);
        for (std::size_t i = 0; i < samples.size(); ++i) samples[i] = 0.4f * std::sin(static_cast<float>(i) * 0.11f);
        const std::array<Command, 1> admit{AdmitAudioAsset{"Snare", AssetMedia::create(rate, 1, samples)}};
        session.commit(0, admit);
        top = run("tracks.add \"Top\"");
        bottom = run("tracks.add \"Bottom\"");
        bus = run("groups.add \"Bus\"");
        for (const auto& id : {top, bottom}) run("tracks.set-audio " + id + " 1 0");
    }
    std::string run(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? "" : std::to_string(result.created.front());
    }
    const Project& project() const { return *session.snapshot().project; }
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    std::string top, bottom, bus;
};

std::vector<float> render(const Project& project) {
    const auto prepared = prepare_production_render(project, {rate, {}, true}, devices(), true, {});
    std::vector<float> left;
    process_production_render(prepared, 64, {}, [&](std::span<const std::int16_t> pcm) {
        for (std::size_t i = 0; i < pcm.size(); i += 2) left.push_back(pcm[i] / 32767.0f);
    });
    return left;
}

float loudest(std::span<const float> audio) {
    float result = 0;
    for (const auto sample : audio) result = std::max(result, std::abs(sample));
    return result;
}
} // namespace

TEST_CASE("MIX-010 the same recording inverted on one track cancels", "[audio]") {
    Song song;
    const auto together = loudest(render(song.project()));
    CHECK(together > 0.5f);
    song.run("tracks.set-polarity " + song.bottom + " 1");
    CHECK(loudest(render(song.project())) == 0.0f);

    SECTION("before the effects and the sends") {
        for (const auto& id : {song.top, song.bottom}) {
            song.run("routing.output " + id + ' ' + song.bus);
            song.run("routing.add-send " + id + ' ' + song.bus + " 0 1");
        }
        CHECK(loudest(render(song.project())) == 0.0f);
        // A drive that hears the sum of both microphones hears nothing.
        song.run("inserts.add " + song.bus + " \"kj.drive\" 1200");
        CHECK(loudest(render(song.project())) == 0.0f);
        ChannelRenderRequest request{};
        request.channel = id_of(song.bottom);
        request.sample_rate = rate;
        request.before_effects = true;
        const auto inverted = render_channel(song.project(), request, devices());
        request.channel = id_of(song.top);
        const auto plain = render_channel(song.project(), request, devices());
        REQUIRE(inverted.samples.size() == plain.samples.size());
        CHECK(loudest(plain.samples) > 0.1f);
        for (std::size_t i = 0; i < plain.samples.size(); ++i) REQUIRE(inverted.samples[i] == -plain.samples[i]);
    }
    SECTION("undo") {
        song.session.undo(song.session.snapshot().revision);
        CHECK(loudest(render(song.project())) == together);
        song.session.redo(song.session.snapshot().revision);
        CHECK(song.project().tracks[1].mix.inverted);
    }
    SECTION("a parent inverts its children") {
        const auto kit = song.run("tracks.add \"Kit\"");
        song.run("tracks.set-parent " + song.bottom + ' ' + kit);
        CHECK(loudest(render(song.project())) == 0.0f);
        song.run("tracks.set-polarity " + kit + " 1");
        CHECK_THAT(loudest(render(song.project())), WithinAbs(together, 2e-4));
        song.run("tracks.set-polarity " + song.bottom + " 0");
        CHECK(loudest(render(song.project())) == 0.0f);
    }
}

TEST_CASE("MIX-010 a change of polarity while playing crosses zero without a step", "[audio]") {
    Song song;
    song.run("tracks.set-polarity " + song.top + " 1\ntracks.set-mute " + song.bottom + " 1");
    const auto plan = prepare_playback(song.project(), rate, devices());
    const auto mix = prepare_mix(song.project(), plan, true);
    const auto scratch = std::make_unique<MixScratch>();
    std::array<float, 64> left{}, right{};
    MixRamp ramp{mix.tracks, mix.master, 0, 64};
    const std::array<float, 2> before{1.0f, 1.0f};
    ramp.polarity_from = before;
    REQUIRE(mix_stereo(plan, mix, 0, left, right, *scratch, {}, ramp));
    std::array<float, 64> settled{}, unused{};
    REQUIRE(mix_stereo(plan, mix, 0, settled, unused, *scratch));
    for (std::size_t i = 1; i < 28; ++i) CHECK(left[i] * settled[i] <= 0.0f);
    for (std::size_t i = 36; i < 64; ++i) CHECK(left[i] * settled[i] >= 0.0f);
    CHECK(std::abs(left[32]) < 0.05f);
}

TEST_CASE("MIX-010 files, descriptions, comparison and combination keep the polarity", "[contract]") {
    Song song;
    const auto base = song.project();
    const auto stored = [](const Project& project) {
        std::ostringstream out;
        write_project(out, project);
        return out.str();
    };
    song.run("tracks.set-polarity " + song.bottom + " 1");
    const auto inverted = song.project();
    std::istringstream again(stored(inverted));
    CHECK(read_project(again) == inverted);
    auto older = stored(inverted);
    older.replace(older.find("KJ-PROJECT 28"), 13, "KJ-PROJECT 26");
    std::istringstream refused(older);
    CHECK_THROWS_AS(read_project(refused), Error);

    const auto applied = [&](const Project& from, std::span<const Command> commands) {
        Session session{from, devices()};
        return *session.commit(0, commands).state.project;
    };
    const auto plan = plan_project(base, R"({"tracks":[{"name":"Bottom","inverted":true}]})", devices());
    CHECK(plan.steps.size() == 1);
    CHECK(applied(base, plan_commands(plan)) == inverted);
    CHECK(plan_project(inverted, R"({"tracks":[{"name":"Bottom","inverted":true}]})", devices()).steps.empty());

    const std::array<Command, 1> louder{SetTrackGain{{id_of(song.bottom)}, -100}};
    const auto combined = combine_projects(base, applied(base, louder), inverted, {}, devices());
    CHECK(combined.conflicts.empty());
    CHECK(combined.unsupported.empty());
    REQUIRE(combined.steps.size() == 1);
    CHECK(combined.steps.front().record == "tracks.set-polarity " + song.bottom + " 1");
}
