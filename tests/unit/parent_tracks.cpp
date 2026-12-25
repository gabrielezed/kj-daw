// #232 (ADR-091): a parent track carries the sound of its children.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/channel_render.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/mix_graph.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>
#include <kj/track_export.hpp>

#include "../../modules/audio/production_render.hpp"

#include <cmath>
#include <numeric>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 8000;
constexpr float unit = 1e-4f; // A few steps of 16 bits.

struct Late final : RetainedProcessor {
    explicit Late(unsigned frames) : left(frames), right(frames) {}
    ProcessorTiming activate() override { return {static_cast<unsigned>(left.size()), 0}; }
    void reset() noexcept override {}
    void clear() override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
        at = 0;
    }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i) {
            std::swap(l[i], left[at]);
            std::swap(r[i], right[at]);
            at = (at + 1) % left.size();
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
    std::vector<float> left, right;
    std::size_t at{};
};

const DeviceCatalog& devices() {
    static const auto catalog = [] {
        auto result = make_application_devices();
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = "test.late";
        provider->name = "Late";
        provider->schema = 1;
        provider->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(37u); };
        result.admit_effect(std::move(provider));
        return result;
    }();
    return catalog;
}

constexpr std::size_t hit = 50;

std::uint64_t id_of(const std::string& text) { return std::stoull(text); }

// Guitar > Take > two microphones, each with an impulse of 0.25 at frame 50, and one more track beside them.
struct Song {
    Song() {
        std::vector<float> samples(800);
        samples[hit] = 0.25f;
        const std::array<Command, 1> admit{AdmitAudioAsset{"Hit", AssetMedia::create(rate, 1, samples)}};
        session.commit(0, admit);
        guitar = run("tracks.add \"Guitar\"");
        take = run("tracks.add-child " + guitar + " \"Take\"");
        dynamic = run("tracks.add-child " + take + " \"Dynamic\"");
        ribbon = run("tracks.add-child " + take + " \"Ribbon\"");
        other = run("tracks.add \"Other\"");
        for (const auto& id : {dynamic, ribbon, other}) run("tracks.set-audio " + id + " 1 0");
    }
    std::string run(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? "" : std::to_string(result.created.front());
    }
    const Project& project() const { return *session.snapshot().project; }
    const Track& track(const std::string& id) const {
        return *std::ranges::find(project().tracks, TrackId{id_of(id)}, &Track::id);
    }
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    std::string guitar, take, dynamic, ribbon, other;
};

std::vector<float> render(const Project& project, std::size_t block = 64) {
    const auto prepared = prepare_production_render(project, {rate, {}, true}, devices(), true, {});
    std::vector<float> left;
    process_production_render(prepared, block, {}, [&](std::span<const std::int16_t> pcm) {
        for (std::size_t i = 0; i < pcm.size(); i += 2) left.push_back(pcm[i] / 32767.0f);
    });
    return left;
}

std::vector<float> play(const Project& project, std::size_t block = 48) {
    const auto plan = prepare_playback(project, rate, devices());
    const auto mix = prepare_mix(project, plan, true);
    const auto scratch = std::make_unique<MixScratch>();
    std::vector<float> result, left(block), right(block);
    for (std::size_t frame = 0; frame < plan.frames; frame += block) {
        mix_stereo(plan, mix, frame, left, right, *scratch);
        result.insert(result.end(), left.begin(), left.end());
    }
    result.resize(plan.frames);
    return result;
}

float at_hit(const Song& song) {
    const auto offline = render(song.project()), live = play(song.project());
    REQUIRE(live.size() > hit);
    CHECK_THAT(live[hit], WithinAbs(offline[hit], unit));
    return offline[hit];
}
} // namespace

TEST_CASE("ROUTE-004 new children play through their parents", "[audio]") {
    Song song;
    CHECK(plays_into_parent(song.track(song.take)));
    CHECK(plays_into_parent(song.track(song.ribbon)));
    CHECK_FALSE(plays_into_parent(song.track(song.guitar)));
    CHECK_THAT(at_hit(song), WithinAbs(0.75, unit));

    SECTION("mute") {
        song.run("tracks.set-mute " + song.take + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
        song.run("tracks.set-mute " + song.take + " 0\ntracks.set-mute " + song.guitar + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
    }
    SECTION("mute also silences the sends of the children") {
        const auto bus = song.run("groups.add \"Room\"");
        song.run("routing.add-send " + song.dynamic + ' ' + bus + " 0 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.75 + 0.25, unit));
        song.run("tracks.set-mute " + song.guitar + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
    }
    SECTION("fader and pan at two levels") {
        song.run("tracks.set-gain " + song.take + " -600\ntracks.set-gain " + song.guitar + " -600");
        CHECK_THAT(at_hit(song), WithinAbs(0.25 + 0.5 * std::pow(10.0, -12.0 / 20), unit));
        song.run("tracks.set-pan " + song.guitar + " 1000"); // The left side loses them.
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
    }
    SECTION("solo") {
        song.run("tracks.set-solo " + song.guitar + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.5, unit));
        song.run("tracks.set-solo " + song.guitar + " 0\ntracks.set-solo " + song.ribbon + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
        // The parent stays open for the child, without what it plays itself.
        song.run("tracks.set-audio " + song.take + " 1 0");
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
        song.run("tracks.set-solo " + song.take + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.75, unit));
    }
    SECTION("a child can leave the parent") {
        song.run("routing.output " + song.dynamic + " 0\ntracks.set-mute " + song.guitar + " 1");
        CHECK_THAT(at_hit(song), WithinAbs(0.5, unit));
        CHECK_THROWS_AS(song.run("routing.output " + song.dynamic + ' ' + song.guitar), Error); // Not its own parent.
        CHECK_THROWS_AS(song.run("routing.output " + song.dynamic + ' ' + song.ribbon), Error);
        song.run("routing.output " + song.dynamic + ' ' + song.take);
        CHECK_THAT(at_hit(song), WithinAbs(0.25, unit));
    }
}

TEST_CASE("ROUTE-004 moving a track between parents", "[audio]") {
    Song song;
    song.run("tracks.set-parent " + song.other + ' ' + song.guitar);
    CHECK(song.track(song.other).output.value == id_of(song.guitar));
    song.run("tracks.move " + song.other + ' ' + song.take + " 0");
    CHECK(song.track(song.other).output.value == id_of(song.take));
    song.run("tracks.set-parent " + song.other + " 0");
    CHECK(song.track(song.other).output.value == 0);
    // An output that a musician chose stays.
    const auto bus = song.run("groups.add \"Bus\"");
    song.run("routing.output " + song.other + ' ' + bus + "\ntracks.set-parent " + song.other + ' ' + song.guitar);
    CHECK(song.track(song.other).output.value == id_of(bus));
    song.run("routing.output " + song.other + " 0\ntracks.set-parent " + song.other + ' ' + song.take);
    CHECK(song.track(song.other).output.value == 0);
}

TEST_CASE("ROUTE-004 effects hear the children, in time at every level", "[audio]") {
    Song song;
    auto parent = song.guitar;
    // Guitar and seven levels below it, each with 37 frames of latency and an item of its own.
    song.run("tracks.set-audio " + song.guitar + " 1 0\ninserts.add " + song.guitar + " \"test.late\" 0");
    double expected = 0.75 + 0.25;
    for (int level = 2; level <= 8; ++level) {
        parent = song.run("tracks.add-child " + parent + " \"Level\"");
        song.run("tracks.set-audio " + parent + " 1 0\ninserts.add " + parent + " \"test.late\" 0");
        expected += 0.25;
    }
    song.run("master.set-gain -1200");
    expected *= std::pow(10.0, -12.0 / 20);
    const auto plan = prepare_playback(song.project(), rate, devices());
    CHECK(prepare_mix(song.project(), plan, true).latency == 8 * 37);
    const auto audio = render(song.project());
    CHECK_THAT(audio[hit], WithinAbs(expected, 2 * unit));
    CHECK_THAT(std::accumulate(audio.begin(), audio.end(), 0.0f, [](float sum, float x) { return sum + std::abs(x); }), WithinAbs(expected, 2e-3));
    CHECK(render(song.project(), 256) == audio);

    // The compiled graph has an edge for each step.
    const auto prepared = prepare_production_render(song.project(), {rate, {}, true}, devices(), true, {});
    const auto graph = build_mix_graph(song.project(), prepared.plan, prepared.mix);
    CHECK(graph.level_count > 16);
}

TEST_CASE("ROUTE-004 a key from a parent hears its children, and a loop is refused", "[audio]") {
    Song song;
    const auto slot = song.run("inserts.add " + song.other + " \"kj.compressor\" 0");
    song.run("inserts.set-key " + song.other + ' ' + slot + ' ' + song.guitar + " 1");
    CHECK_NOTHROW(render(song.project()));
    const auto child = song.run("inserts.add " + song.dynamic + " \"kj.compressor\" 0");
    CHECK_THROWS_AS(song.run("inserts.set-key " + song.dynamic + ' ' + child + ' ' + song.guitar + " 1"), Error);
}

TEST_CASE("ROUTE-004 exports and renders of a parent", "[audio]") {
    Song song;
    // The files of the children are enough for the mix, until a parent changes them.
    CHECK(default_export_channels(song.project()) == std::vector{id_of(song.ribbon), id_of(song.dynamic), id_of(song.other)});
    CHECK(plan_track_export(song.project(), {}).adds_up_to_mix);
    const std::vector parents{id_of(song.guitar), id_of(song.other)};
    CHECK(plan_track_export(song.project(), {.channels = parents}).adds_up_to_mix);
    CHECK_FALSE(plan_track_export(song.project(), {.channels = {id_of(song.guitar), id_of(song.ribbon), id_of(song.other)}}).adds_up_to_mix);
    song.run("tracks.set-gain " + song.take + " -600");
    CHECK_FALSE(plan_track_export(song.project(), {}).adds_up_to_mix);
    CHECK(plan_track_export(song.project(), {.channels = parents}).adds_up_to_mix);
    song.run("tracks.set-gain " + song.take + " 0");

    const auto heard = render_channel(song.project(), {.channel = id_of(song.guitar), .sample_rate = rate}, devices());
    CHECK_THAT(heard.samples[hit * heard.channels], WithinAbs(0.5, unit));
    song.run("tracks.set-mute " + song.guitar + " 1");
    const auto child = render_channel(song.project(), {.channel = id_of(song.ribbon), .sample_rate = rate}, devices());
    CHECK_THAT(child.samples[hit * child.channels], WithinAbs(0.25, unit));
    const auto skipped = plan_track_export(song.project(), {.channels = {id_of(song.ribbon), id_of(song.other)}}).skipped;
    REQUIRE(skipped.size() == 1);
    CHECK(std::string(skipped.front().reason) == "muted");
}

TEST_CASE("ROUTE-004 files, descriptions and combination keep the output", "[contract]") {
    Song song;
    song.run("routing.output " + song.dynamic + " 0");
    std::ostringstream saved;
    write_project(saved, song.project());
    std::istringstream again(saved.str());
    CHECK(read_project(again) == song.project());

    const auto edited = [&](const Project& from, const std::string& lines) {
        Session session{from, devices()};
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        return *session.commit(0, read_batch(input)).state.project;
    };
    const auto described = [&](const Project& from, const std::string& document) {
        const auto plan = plan_project(from, document, devices());
        Session session{from, devices()};
        const auto commands = plan_commands(plan);
        return commands.empty() ? from : *session.commit(0, commands).state.project;
    };
    const auto output_of = [](const Project& project, const std::string& id) {
        return std::ranges::find(project.tracks, TrackId{id_of(id)}, &Track::id)->output.value;
    };
    const auto back = described(song.project(), R"({"tracks":[{"name":"Dynamic","output":"Take"}]})");
    CHECK(output_of(back, song.dynamic) == id_of(song.take));
    CHECK(described(back, R"({"tracks":[{"name":"Dynamic","output":"Take"}]})") == back);
    CHECK(output_of(described(back, R"({"tracks":[{"name":"Dynamic","output":null}]})"), song.dynamic) == 0);

    const auto base = song.project();
    const auto combined = [&](const Project& ours, const Project& theirs) {
        const auto plan = combine_projects(base, ours, theirs, {}, devices());
        CHECK(plan.conflicts.empty());
        CHECK(plan.unsupported.empty());
        std::string batch;
        for (const auto& step : plan.steps) batch += (batch.empty() ? "" : "\n") + step.record;
        return batch.empty() ? ours : edited(ours, batch);
    };
    const auto louder = edited(base, "tracks.set-gain " + song.guitar + " -100");
    CHECK(output_of(combined(louder, back), song.dynamic) == id_of(song.take));
    CHECK(output_of(combined(louder, edited(base, "tracks.set-parent " + song.other + ' ' + song.take)), song.other) == id_of(song.take));
    CHECK(output_of(combined(louder, edited(base, "tracks.set-parent " + song.other + ' ' + song.take + "\nrouting.output " + song.other + " 0")), song.other) == 0);
}
