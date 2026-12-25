// RENDER-001 (#152, ADR-075): a track, a group or the master rendered into a new asset of the same project.
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/asset_media.hpp>
#include <kj/channel_render.hpp>
#include <kj/composition.hpp>
#include <kj/memory_budget.hpp>
#include <kj/playback.hpp>
#include <kj/rendered_audio.hpp>

#include "../../modules/audio/production_render.hpp"

#include <cmath>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 8000;
constexpr Tick beat{960}, bar{3840}; // Half a second and two seconds at 120 BPM.

struct BudgetOverride {
    explicit BudgetOverride(std::uint64_t bytes) { override_audio_memory_budget(bytes); }
    ~BudgetOverride() { override_audio_memory_budget(0); }
};

struct Late final : RetainedProcessor {
    static constexpr std::size_t frames = 37;
    std::array<float, frames> left{}, right{};
    std::size_t at{};
    ProcessorTiming activate() override { return {static_cast<unsigned>(frames), 0}; }
    void reset() noexcept override {}
    void clear() override { left = right = {}; }
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i, at = (at + 1) % frames) {
            std::swap(l[i], left[at]);
            std::swap(r[i], right[at]);
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};

struct Song {
    DeviceCatalog devices = [] {
        auto catalog = make_application_devices();
        auto late = std::make_shared<InstrumentProvider>();
        late->id = "test.late";
        late->name = "Late";
        late->schema = 1;
        late->create_processor = [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(); };
        catalog.admit_effect(std::move(late));
        return catalog;
    }();
    Session session{Project{"Song", 120'000, 1, {}}, devices};

    const Project& project() const { return *session.snapshot().project; }
    EditResult edit(std::vector<Command> commands) { return session.commit(session.snapshot().revision, commands); }
    std::uint64_t make(Command command) { return edit({std::move(command)}).created.front(); }
    TrackId synth(Tick start = {}, unsigned pitch = 57) {
        const TrackId track{make(AddTrack{"Keys"})};
        note(track, start, pitch);
        return track;
    }
    ClipId note(TrackId track, Tick start, unsigned pitch) {
        const ClipId clip{make(AddClip{track, "Part", start, bar})};
        edit({AddNote{clip, {{0}, beat, pitch, 100}}, AddNote{clip, {beat, {beat.value * 2}, pitch + 7, 90}}});
        return clip;
    }
    TrackId audio(const std::vector<float>& samples, unsigned channels = 1) {
        const auto asset = edit({AdmitAudioAsset{"Audio", AssetMedia::create(rate, channels, samples)}}).created_assets.front();
        const TrackId track{make(AddTrack{"Loop"})};
        edit({SetTrackAudio{track, asset, {}}});
        return track;
    }
    ChannelRender render(ChannelRenderRequest request) const {
        request.sample_rate = rate;
        return render_channel(project(), request, devices);
    }
    // Renders and places the audio as every client does.
    EditResult bounce(ChannelRenderRequest request, RenderPlacement placement) {
        const auto heard = render(request);
        placement.channel = request.channel;
        placement.before_effects = request.before_effects;
        placement = checked_placement(project(), placement);
        return edit(placement_commands(project(), project(), placement, heard.ticks.start,
                                       AssetMedia::create(heard.sample_rate, heard.channels, heard.samples)));
    }
};

std::vector<float> mix(const Project& project, const DeviceCatalog& devices) {
    const auto prepared = prepare_production_render(project, {rate, {}, true}, devices, false, {});
    std::vector<float> out;
    process_production_mix(prepared, playback_block, {}, [&](std::span<const float> l, std::span<const float> r) {
        for (std::size_t i = 0; i < l.size(); ++i) {
            out.push_back(l[i]);
            out.push_back(r[i]);
        }
    });
    return out;
}

double largest_difference(const std::vector<float>& a, const std::vector<float>& b) {
    double worst{};
    for (std::size_t i = 0; i < std::max(a.size(), b.size()); ++i)
        worst = std::max(worst, std::abs(double(i < a.size() ? a[i] : 0) - (i < b.size() ? b[i] : 0)));
    return worst;
}

std::vector<float> tone(std::size_t frames, double step = .05, float level = .4f) {
    std::vector<float> samples(frames);
    for (std::size_t i = 0; i < frames; ++i) samples[i] = level * static_cast<float>(std::sin(static_cast<double>(i) * step));
    return samples;
}
}

TEST_CASE("RENDER-001 a rendered track replaces the original in the mix", "[audio]") {
    Song song;
    const auto keys = song.synth(beat);
    const auto loop = song.audio(tone(12'000));
    const auto bus = song.make(AddGroup{"Bus"}), room = song.make(AddGroup{"Room"});
    song.edit({SetTrackGain{keys, -430}, SetTrackPan{keys, 350}, SetOutput{keys, {bus}}, SetSend{keys, {room}, -900},
               SetGroupGain{{bus}, -200}, AddInsert{keys.value, "test.late", 0}, AddInsert{keys.value, "kj.drive", 300},
               AddInsert{bus, "kj.drive", 200}, SetAutomation{keys.value, {}, "gain", {{{0}, 0}, {{4000}, -1200}}}});
    const auto before = mix(song.project(), song.devices);
    const auto unrelated = song.project().tracks.back();

    const auto edit = song.bounce({keys.value}, {.mute_original = true});
    CHECK(largest_difference(before, mix(song.project(), song.devices)) < 1e-5);

    const auto& tracks = song.project().tracks;
    REQUIRE(tracks.size() == 3);
    CHECK(tracks[0].mix.mute);
    CHECK(tracks[1].id.value == edit.created.at(0));
    CHECK(tracks[1].name == "Keys (rendered)");
    CHECK(audio_only(tracks[1].instrument));
    CHECK(tracks[1].regions.at(0).id.value == edit.created.at(1));
    CHECK(tracks[1].regions[0].start == beat);
    CHECK(tracks[2] == unrelated);
    CHECK(tracks[2].id == loop);

    // One undo removes the asset, the item, the track and the mute.
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project().tracks.size() == 2);
    CHECK_FALSE(song.project().tracks[0].mix.mute);
    CHECK(song.project().assets.size() == 1);
}

TEST_CASE("RENDER-001 a rendered track keeps all its sends", "[audio]") {
    Song song;
    const auto loop = song.audio(tone(9'000));
    const auto room = song.make(AddGroup{"Room"}), echo = song.make(AddGroup{"Echo"}), idle = song.make(AddGroup{"Idle"});
    song.edit({SetTrackGain{loop, -600}, AddSend{loop, {room}, -900, false}, AddSend{loop, {echo}, -300, true}});
    const SendId off{song.make(AddSend{loop, {idle}, 0, false})};
    song.edit({SetSendEnabled{off, false}});
    const auto before = mix(song.project(), song.devices);
    song.bounce({loop.value}, {.mute_original = true});
    CHECK(largest_difference(before, mix(song.project(), song.devices)) < 1e-5);
    const auto& copied = song.project().tracks.at(1).sends;
    REQUIRE(copied.size() == 3);
    CHECK(copied[0].destination.value == room);
    CHECK(copied[1].pre);
    CHECK(copied[1].gain == 300);
    CHECK_FALSE(copied[2].enabled);
}

TEST_CASE("RENDER-001 a rendered group replaces the group", "[audio]") {
    Song song;
    const auto keys = song.synth(), loop = song.audio(tone(9'000));
    const auto bus = song.make(AddGroup{"Bus"});
    song.edit({SetOutput{keys, {bus}}, SetSend{loop, {bus}, -600}, AddInsert{bus, "test.late", 0},
               AddInsert{bus, "kj.drive", 400}, SetGroupGain{{bus}, -300}});
    const auto before = mix(song.project(), song.devices);
    song.bounce({bus}, {.mute_original = true});
    CHECK(song.project().groups[0].gain == silent_gain);
    CHECK(largest_difference(before, mix(song.project(), song.devices)) < 1e-5);
}

TEST_CASE("RENDER-001 the master renders what is heard", "[audio]") {
    Song song;
    const auto keys = song.synth();
    song.audio(tone(9'000));
    song.edit({AddInsert{0, "kj.drive", 500}, SetMasterGain{-250}, AddInsert{keys.value, "test.late", 0}});
    const auto heard = song.render({});
    auto samples = heard.samples;
    if (heard.channels == 1) {
        samples.clear();
        for (const auto x : heard.samples) samples.insert(samples.end(), {x, x});
    }
    auto expected = mix(song.project(), song.devices);
    expected.resize(std::min(samples.size(), expected.size()));
    samples.resize(expected.size());
    CHECK(largest_difference(expected, samples) < 1e-6);
    CHECK_THROWS_AS(checked_placement(song.project(), {.mute_original = true}), Error);
}

TEST_CASE("RENDER-001 before effects ignores the channel strip", "[audio]") {
    Song song;
    const auto samples = tone(8'000);
    const auto loop = song.audio(samples);
    song.edit({AddInsert{loop.value, "kj.drive", 900}, SetTrackGain{loop, -2'000}, SetTrackPan{loop, -1'000}, SetTrackMute{loop, true}});
    const auto dry = song.render({.channel = loop.value, .before_effects = true});
    CHECK(dry.channels == 1); // Equal sides are stored once.
    REQUIRE(dry.frames() >= samples.size());
    for (std::size_t i = 0; i < samples.size(); ++i) REQUIRE_THAT(dry.samples[i], WithinAbs(samples[i], 1e-6));
    // The mute of the track itself never silences its render, and neither does the solo of another one.
    song.edit({SetTrackSolo{song.synth(), true}});
    const auto wet = song.render({.channel = loop.value});
    CHECK(wet.channels == 2);
    CHECK(wet.peak > .01);
}

TEST_CASE("RENDER-001 only what the track needs is rendered", "[audio]") {
    Song song;
    const auto keys = song.synth();
    const auto alone = song.render({.channel = keys.value});
    // Another track's instrument is missing and its audio would be far louder. Neither matters.
    const auto broken = song.synth({}, 40);
    auto project = song.project();
    std::ranges::find(project.tracks, broken, &Track::id)->instrument = {"absent.synth", 1};
    const auto heard = render_channel(project, {.channel = keys.value, .sample_rate = rate}, song.devices);
    CHECK(heard.samples == alone.samples);
    CHECK_THROWS_AS(render_channel(project, {.channel = broken.value, .sample_rate = rate}, song.devices), Error);
}

TEST_CASE("RENDER-001 a sidechain keeps its key and follows the rendered one", "[audio]") {
    Song song;
    const auto bass = song.audio(tone(16'000)), kick = song.audio(tone(4'000, .3, .9f));
    const SlotId slot{song.make(AddInsert{bass.value, "kj.compressor", 0})};
    song.edit({SetInsertParameter{bass.value, slot, "threshold", -40.}, SetInsertParameter{bass.value, slot, "ratio", 10.},
               SetInsertKey{bass.value, slot, {kick.value, false}}});
    const auto before = mix(song.project(), song.devices);
    SECTION("the compressed track") { song.bounce({bass.value}, {.mute_original = true}); }
    SECTION("the track that drives it") {
        const auto edit = song.bounce({kick.value}, {.mute_original = true});
        CHECK(song.project().tracks[0].inserts[0].key == InsertKey{edit.created.front(), false});
    }
    CHECK(largest_difference(before, mix(song.project(), song.devices)) < 1e-5);
}

TEST_CASE("RENDER-001 ranges, chosen clips and tails", "[audio]") {
    Song song;
    const auto keys = song.synth();
    const auto later = song.note(keys, bar, 69);
    const auto echo = song.make(AddInsert{keys.value, "kj.delay", 0});
    (void)echo;

    // A range that ends inside the first clip: with its tail, nothing of the second clip sounds.
    const TickRange range{{0}, bar};
    const auto cut = song.render({.channel = keys.value, .range = range, .tail = false});
    CHECK(cut.frames() == 2 * rate);
    CHECK(cut.tail_frames == 0);
    const auto rung = song.render({.channel = keys.value, .range = range});
    CHECK(rung.tail_frames > 0);
    CHECK(rung.frames() == 2 * rate + rung.tail_frames);
    CHECK(rung.channels == cut.channels);
    song.edit({RemoveClip{later}});
    CHECK(song.render({.channel = keys.value, .range = range}).samples == rung.samples);
    song.session.undo(song.session.snapshot().revision);

    // The clip on its own starts where it is and has nothing of the echo of the first one.
    const auto chosen = song.render({.channel = keys.value, .items = {later.value}});
    CHECK(chosen.ticks.start == bar);
    CHECK(chosen.ticks.end == Tick{2 * bar.value});
    const auto everything = song.render({.channel = keys.value, .range = TickRange{bar, {2 * bar.value}}});
    CHECK(chosen.samples != everything.samples);
    CHECK_THROWS_AS(song.render({.channel = keys.value, .items = {9'999}}), Error);

    // A range past the track's own material is silence that the song still has.
    const auto loop = song.audio(tone(4 * 2 * rate + rate));
    (void)loop;
    const auto wide = song.render({.channel = keys.value, .range = TickRange{{0}, {4 * bar.value}}, .tail = false});
    CHECK(wide.frames() == 4 * 2 * rate);
    CHECK_THROWS_AS(song.render({.channel = keys.value, .range = TickRange{{0}, {400 * bar.value}}}), Error);
}

TEST_CASE("RENDER-001 refuses what cannot become an asset", "[audio]") {
    Song song;
    const TrackId empty{song.make(AddTrack{"Empty"})};
    CHECK_THROWS_AS(song.render({.channel = empty.value}), Error);
    CHECK_THROWS_AS(song.render({.channel = 777}), Error);
    const auto quiet = song.audio(std::vector<float>(800));
    CHECK_THROWS_AS(song.render({.channel = quiet.value}), Error);

    // Ten minutes in stereo take 230 MB at 48 kHz, which must fit in the memory for recordings. Refused before rendering.
    song.edit({AddClip{empty, "Long", {}, {300 * bar.value}}});
    CHECK_NOTHROW(channel_render_range(song.project(), {.channel = empty.value}));
    const BudgetOverride budget(200'000'000);
    try {
        (void)channel_render_range(song.project(), {.channel = empty.value});
        FAIL("the range was accepted");
    } catch (const Error& error) { CHECK(error.code == ErrorCode::limit); }

    std::stop_source stop;
    stop.request_stop();
    const auto keys = song.synth();
    CHECK_THROWS_AS(render_channel(song.project(), {.channel = keys.value, .sample_rate = rate}, song.devices, stop.get_token()), AudioCancelled);
}

TEST_CASE("RENDER-001 a project that changed during the render", "[audio]") {
    Song song;
    const auto keys = song.synth();
    const auto start = song.session.snapshot().project;
    const auto heard = song.render({.channel = keys.value});
    const auto content = AssetMedia::create(heard.sample_rate, heard.channels, heard.samples);
    const auto placement = checked_placement(*start, {.channel = keys.value});
    // Edits elsewhere do not matter.
    song.synth({}, 40);
    CHECK_NOTHROW(song.edit(placement_commands(song.project(), *start, placement, {}, content)));
    const auto refused = [&] {
        try { (void)placement_commands(song.project(), *start, placement, {}, content); }
        catch (const Error& error) { return error.code == ErrorCode::conflict; }
        return false;
    };
    song.edit({SetTempo{90'000}});
    CHECK(refused());
    song.session.undo(song.session.snapshot().revision);
    CHECK_FALSE(refused());
    song.edit({RemoveTrack{keys}});
    CHECK(refused());
}
