// #252 (ADR-104): one switch for all the effects of a channel.
#include <catch2/catch_test_macros.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/channel_render.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_plan.hpp>
#include <kj/session.hpp>
#include <kj/track_export.hpp>

#include "../../modules/audio/production_render.hpp"

#include <cmath>
#include <sstream>

using namespace kj;

namespace {
constexpr unsigned rate = 8000;

const DeviceCatalog& devices() {
    static const auto catalog = make_application_devices();
    return catalog;
}

// A recording on a track that plays into a bus.
struct Song {
    Song() {
        std::vector<float> samples(3200);
        for (std::size_t i = 0; i < samples.size(); ++i) samples[i] = 0.4f * std::sin(static_cast<float>(i) * 0.11f);
        const std::array<Command, 1> admit{AdmitAudioAsset{"Tone", AssetMedia::create(rate, 1, samples)}};
        session.commit(0, admit);
        track = run("tracks.add \"Lead\"");
        bus = run("groups.add \"Bus\"");
        run("tracks.set-audio " + track + " 1 0");
        run("routing.output " + track + ' ' + bus);
    }
    std::string run(const std::string& lines) {
        std::istringstream input("KJ-EDIT 1\n" + lines + "\n");
        const auto result = session.commit(session.snapshot().revision, read_batch(input));
        return result.created.empty() ? "" : std::to_string(result.created.front());
    }
    // A drive, a delay that is off, and a compressor that looks ahead and so has latency.
    std::vector<std::string> fill(const std::string& channel) {
        std::vector<std::string> slots{run("inserts.add " + channel + " \"kj.drive\" 1200"), run("inserts.add " + channel + " \"kj.delay\" 0"),
                                       run("inserts.add " + channel + " \"kj.compressor\" 0")};
        run("inserts.bypass " + channel + ' ' + slots[1] + " 1");
        run("inserts.set-parameter " + channel + ' ' + slots[2] + " \"threshold\" \"f:-40\"\n"
            "inserts.set-parameter " + channel + ' ' + slots[2] + " \"lookahead\" \"i:2\"");
        return slots;
    }
    const Project& project() const { return *session.snapshot().project; }
    Session session{Project{"Song", 120'000, 1, {}}, devices()};
    std::string track, bus;
};

std::vector<std::int16_t> render(const Project& project) {
    const auto prepared = prepare_production_render(project, {rate, {}, true}, devices(), true, {});
    std::vector<std::int16_t> result;
    process_production_render(prepared, 64, {}, [&](std::span<const std::int16_t> pcm) { result.insert(result.end(), pcm.begin(), pcm.end()); });
    return result;
}

std::string stored(const Project& project) {
    std::ostringstream out;
    write_project(out, project);
    return out.str();
}

const std::vector<Insert>& chain(const Project& project, const std::string& channel) {
    if (channel == "0") return project.master_inserts;
    return std::to_string(project.tracks.front().id.value) == channel ? project.tracks.front().inserts : project.groups.front().inserts;
}
} // namespace

TEST_CASE("MIX-012 one switch silences a whole chain and brings it back as it was", "[audio][contract]") {
    Song song;
    const std::array channels{song.track, song.bus, std::string("0")};
    for (const auto& channel : channels) {
        INFO("Channel " << channel);
        const auto slots = song.fill(channel);
        const auto playing = song.project();
        const auto wet = render(playing);

        song.run("inserts.bypass-all " + channel + " 1");
        const auto off = song.project();
        CHECK(chain(off, channel) == chain(playing, channel));
        const auto dry = render(off);
        CHECK(dry != wet);
        // The same as every effect off by itself, down to the length of the tail.
        song.run("inserts.bypass-all " + channel + " 0");
        CHECK(song.project() == playing);
        song.run("inserts.bypass " + channel + ' ' + slots[0] + " 1\ninserts.bypass " + channel + ' ' + slots[2] + " 1");
        CHECK(render(song.project()) == dry);

        // One step of undo each.
        song.session.undo(song.session.snapshot().revision);
        CHECK(song.project() == playing);
        song.session.undo(song.session.snapshot().revision);
        CHECK(song.project() == off);
        song.session.redo(song.session.snapshot().revision);
        CHECK(render(song.project()) == wet);
        for (const auto& slot : slots) song.run("inserts.remove " + channel + ' ' + slot);
    }
}

TEST_CASE("MIX-012 effects edited in a bypassed chain wait for the switch", "[audio]") {
    Song song;
    const auto plain = render(song.project());
    song.run("inserts.bypass-all " + song.track + " 1");
    const auto slots = song.fill(song.track);
    song.run("inserts.move " + song.track + ' ' + slots[2] + " 0");
    CHECK(render(song.project()) == plain);

    Song direct;
    const auto same = direct.fill(direct.track);
    direct.run("inserts.move " + direct.track + ' ' + same[2] + " 0");
    song.run("inserts.bypass-all " + song.track + " 0");
    CHECK(render(song.project()) == render(direct.project()));
}

TEST_CASE("MIX-012 files of one channel follow the switch", "[audio]") {
    Song song;
    song.fill(song.track);
    ChannelRenderRequest request{};
    request.channel = std::stoull(song.track);
    request.sample_rate = rate;
    const auto wet = render_channel(song.project(), request, devices());
    song.run("inserts.bypass-all " + song.track + " 1");
    const auto dry = render_channel(song.project(), request, devices());
    request.before_effects = true;
    const auto before = render_channel(song.project(), request, devices());
    CHECK(wet.samples != dry.samples);
    CHECK(dry.samples == before.samples);

    TrackExportOptions options{};
    options.channels = {std::stoull(song.track)};
    CHECK(plan_track_export(song.project(), options).adds_up_to_mix);
    song.run("inserts.bypass-all " + song.bus + " 1");
    song.fill(song.bus);
    CHECK(plan_track_export(song.project(), options).adds_up_to_mix);
    song.run("inserts.bypass-all " + song.bus + " 0");
    CHECK_FALSE(plan_track_export(song.project(), options).adds_up_to_mix);
}

TEST_CASE("MIX-012 the switch fades while playing and keeps every delay", "[audio]") {
    Song song;
    song.run("tracks.add \"Beside\"\nmaster.set-gain -100");
    for (const auto& channel : {song.track, song.bus, std::string("0")}) song.fill(channel);
    const auto on = song.project();
    for (const auto& channel : {song.track, song.bus, std::string("0")}) song.run("inserts.bypass-all " + channel + " 1");
    const auto off = song.project();
    REQUIRE(same_effect_lanes(on, off)); // The running schedule stays.

    const auto play = [&](const Project& project, std::size_t blocks) {
        const auto plan = prepare_playback(project, rate, devices());
        const auto mix = prepare_mix(project, plan, true);
        const auto scratch = std::make_unique<MixScratch>();
        std::vector<float> result;
        for (std::size_t i = 0; i < blocks; ++i) {
            std::array<float, 64> left{}, right{};
            REQUIRE(mix_stereo(plan, mix, i * 64, left, right, *scratch));
            result.insert(result.end(), left.begin(), left.end());
        }
        return std::pair{result, mix.latency};
    };
    // Live, a bypassed chain still takes its time, so the dry signal arrives where the wet one does.
    const auto [wet, latency] = play(on, 40);
    const auto [dry, waited] = play(off, 40);
    CHECK(latency == 3 * 16);
    CHECK(waited == latency);
    auto bare = off;
    for (auto* inserts : {&bare.tracks.front().inserts, &bare.groups.front().inserts, &bare.master_inserts}) inserts->clear();
    const auto [plain, none] = play(bare, 40);
    CHECK(none == 0);
    for (std::size_t i = 0; i < dry.size(); ++i) REQUIRE(dry[i] == (i < latency ? 0.0f : plain[i - latency]));

    // The change itself: one plan, one delay state, and a ramp between the two.
    const auto plan = prepare_playback(on, rate, devices());
    auto before = prepare_mix(on, plan, true), after = prepare_mix(off, plan, true);
    REQUIRE(same_compensation(before, after));
    after.compensation = before.compensation;
    const auto scratch = std::make_unique<MixScratch>();
    std::vector<float> heard;
    const std::vector<float> from(plan.tracks.size() + 2, 1.0f);
    for (std::size_t i = 0; i < 40; ++i) {
        std::array<float, 64> left{}, right{};
        MixRamp ramp{after.tracks, after.master, 0, i == 20 ? 64u : 0u};
        ramp.effects_from = from;
        REQUIRE(mix_stereo(plan, i < 20 ? before : after, i * 64, left, right, *scratch, {}, ramp));
        heard.insert(heard.end(), left.begin(), left.end());
    }
    const auto step = [](std::span<const float> audio) {
        float result = 0;
        for (std::size_t i = 1; i < audio.size(); ++i) result = std::max(result, std::abs(audio[i] - audio[i - 1]));
        return result;
    };
    for (std::size_t i = 0; i < 20 * 64; ++i) REQUIRE(heard[i] == wet[i]);
    for (std::size_t i = 21 * 64 + latency; i < heard.size(); ++i) REQUIRE(heard[i] == dry[i]);
    CHECK(step(std::span(heard).subspan(19 * 64, 3 * 64)) <
          1.1f * std::max(step(std::span(wet).subspan(640)), step(std::span(dry).subspan(640))));
}

TEST_CASE("MIX-012 reads, files, descriptions and combination keep the switch", "[contract]") {
    Song song;
    song.fill(song.track);
    const auto base = song.project();
    song.run("inserts.bypass-all " + song.track + " 1\ninserts.bypass-all " + song.bus + " 1\ninserts.bypass-all 0 1");
    const auto off = song.project();
    CHECK(off.tracks.front().effects_bypass);
    CHECK(off.groups.front().effects_bypass);
    CHECK(off.master_effects_bypass); // Also without an effect.
    CHECK_THROWS_AS(song.run("inserts.bypass-all 99 1"), Error);

    std::istringstream again(stored(off));
    CHECK(read_project(again) == off);
    auto text = stored(off);
    text.replace(text.find("KJ-PROJECT 37"), 13, "KJ-PROJECT 31");
    std::istringstream refused(text);
    CHECK_THROWS_AS(read_project(refused), Error);
    text = stored(off);
    text.insert(text.find("effects-bypass\n"), "effects-bypass\n");
    std::istringstream repeated(text);
    CHECK_THROWS_AS(read_project(repeated), Error);
    CHECK(stored(base).find("effects-bypass") == std::string::npos);

    const auto applied = [&](const Project& from, std::span<const Command> commands) {
        Session session{from, devices()};
        return *session.commit(0, commands).state.project;
    };
    const auto* wanted = R"({"groups":[{"name":"Bus","effectsBypass":true}],"tracks":[{"name":"Lead","effectsBypass":true}],"master":{"effectsBypass":true}})";
    const auto plan = plan_project(base, wanted, devices());
    CHECK(plan.steps.size() == 3);
    CHECK(applied(base, plan_commands(plan)) == off);
    CHECK(plan_project(off, wanted, devices()).steps.empty());

    const std::array<Command, 1> louder{SetTrackGain{base.tracks.front().id, -100}};
    const auto ours = applied(base, louder);
    const auto combined = combine_projects(base, ours, off, {}, devices());
    CHECK(combined.conflicts.empty());
    CHECK(combined.unsupported.empty());
    CHECK(combined.steps.size() == 3);
}
