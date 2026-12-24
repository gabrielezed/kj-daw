// ROUTE-002 (#81, ADR-055): effects whose detector follows another channel.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/mix_graph.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/production_render.hpp"

#include <fstream>
#include <random>
#include <sstream>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 8000;

// Sounds only where its input and its key are both present, so it reveals a misalignment of one frame.
struct Coincidence final : RetainedProcessor {
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void clear() override {}
    void process(ProcessorContext time, std::span<const ProcessorEvent>, std::span<float> l, std::span<float> r) noexcept override {
        for (std::size_t i = 0; i < l.size(); ++i) {
            const auto key = time.key_left.size() == l.size() ? time.key_left[i] : 0.0f;
            l[i] = r[i] = std::abs(l[i]) > .01f && std::abs(key) > .01f ? .5f : 0.0f;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
};
struct Late final : RetainedProcessor {
    explicit Late(unsigned frames) : left(frames), right(frames) {}
    ProcessorTiming activate() override { return {static_cast<unsigned>(left.size()), 0}; }
    void reset() noexcept override {}
    void clear() override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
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

DeviceCatalog catalog() {
    auto devices = make_application_devices();
    const auto admit = [&](std::string_view id, bool key, auto create) {
        auto provider = std::make_shared<InstrumentProvider>();
        provider->id = id;
        provider->name = "Test effect";
        provider->schema = 1;
        provider->key_input = key;
        provider->create_processor = create;
        devices.admit_effect(std::move(provider));
    };
    admit("test.coincidence", true, [](const DeviceState&, ProcessorSetup) { return std::make_unique<Coincidence>(); });
    admit("test.d19", false, [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(19u); });
    admit("test.d300", false, [](const DeviceState&, ProcessorSetup) { return std::make_unique<Late>(300u); });
    return devices;
}

std::shared_ptr<const AudioAssetContent> wave(const std::vector<float>& samples) {
    const auto path = std::filesystem::current_path() / ("sidechain-" + std::to_string(std::random_device{}()) + ".wav");
    std::string bytes = "RIFF";
    const auto number = [&](std::uint32_t v, int size) { for (int i = 0; i < size; ++i) bytes += static_cast<char>(v >> (8 * i)); };
    const auto data = static_cast<std::uint32_t>(samples.size() * 2);
    number(36 + data, 4);
    bytes += "WAVEfmt ";
    number(16, 4); number(1, 2); number(1, 2); number(rate, 4); number(rate * 2, 4); number(2, 2); number(16, 2);
    bytes += "data";
    number(data, 4);
    for (const auto x : samples) number(static_cast<std::uint16_t>(std::lround(x * 32767)), 2);
    std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    auto content = AssetMedia::import(path);
    std::filesystem::remove(path);
    return content;
}

std::vector<float> render(const Project& project, const DeviceCatalog& devices, std::size_t block = playback_block) {
    const auto prepared = prepare_production_render(project, {rate, {}, true}, devices, true, {});
    std::vector<float> left;
    process_production_render(prepared, block, {}, [&](std::span<const std::int16_t> pcm) {
        for (std::size_t i = 0; i < pcm.size(); i += 2) left.push_back(pcm[i] / 32767.0f);
    });
    return left;
}

// A held bass and a kick that sounds from frame 2,000 to 3,000. The bass comes first unless `kick_first`.
struct Song {
    explicit Song(const DeviceCatalog& devices, bool kick_first = false) : session(Project{"Song", 120'000, 1, {}}, devices) {
        std::vector<float> held(8000, .5f), hit(8000);
        std::fill(hit.begin() + 2000, hit.begin() + 3000, .8f);
        edit(AdmitAudioAsset{"Bass", wave(held)});
        edit(AdmitAudioAsset{"Kick", wave(hit)});
        const auto first = edit(AddTrack{"First"}), second = edit(AddTrack{"Second"});
        bass = {kick_first ? second : first};
        kick = {kick_first ? first : second};
        edit(SetTrackAudio{bass, {1}, {0}});
        edit(SetTrackAudio{kick, {2}, {0}});
    }
    std::uint64_t edit(Command command) {
        const auto result = session.commit(session.snapshot().revision, std::span(&command, 1));
        return result.created.empty() ? 0 : result.created.front();
    }
    SlotId compressor(std::uint64_t channel) {
        const SlotId slot{edit(AddInsert{channel, "kj.compressor", 0})};
        edit(SetInsertParameter{channel, slot, "ratio", 16.});
        edit(SetInsertParameter{channel, slot, "attack", .1});
        edit(SetInsertParameter{channel, slot, "release", 5.});
        edit(SetInsertParameter{channel, slot, "threshold", -30.});
        edit(SetInsertParameter{channel, slot, "auto-release", false});
        return slot;
    }
    const Project& project() const { return *session.snapshot().project; }
    Session session;
    TrackId bass, kick;
};
}

TEST_CASE("ROUTE-002 a kick ducks a bass", "[audio]") {
    const auto devices = catalog();
    for (const bool kick_first : {false, true}) {
        INFO(kick_first);
        Song song(devices, kick_first);
        const auto slot = song.compressor(song.bass.value);
        const auto self = render(song.project(), devices);
        CHECK(self[1'900] < .1f); // Without a key the held bass compresses itself.

        song.edit(SetInsertKey{song.bass.value, slot, {song.kick.value, true}});
        song.edit(SetTrackMute{song.kick, true});
        const auto pre = render(song.project(), devices);
        CHECK_THAT(pre[1'999], WithinAbs(.5, 1e-3));
        CHECK(pre[2'100] < .05f);
        CHECK_THAT(pre[3'900], WithinAbs(.5, 1e-3));
        for (const std::size_t block : {1u, 7u, 64u}) CHECK(render(song.project(), devices, block) == pre);

        // After the fader a muted kick drives nothing.
        song.edit(SetInsertKey{song.bass.value, slot, {song.kick.value, false}});
        CHECK_THAT(render(song.project(), devices)[2'500], WithinAbs(.5, 1e-3));
        // The solo of the bass silences the kick in the mix, and the bass still ducks as it does in the song.
        song.edit(SetTrackMute{song.kick, false});
        song.edit(SetTrackSolo{song.bass, true});
        const auto solo = render(song.project(), devices);
        CHECK(solo[2'500] < .05f);
        CHECK_THAT(solo[1'999], WithinAbs(.5, 1e-3));
        // A lower fader drives the compressor less, only after the fader.
        song.edit(SetTrackGain{song.kick, -2'000});
        const auto quieter = render(song.project(), devices);
        CHECK(quieter[2'500] > solo[2'500] * 2);
        song.edit(SetInsertKey{song.bass.value, slot, {song.kick.value, true}});
        CHECK(render(song.project(), devices)[2'500] < .05f);
        // An unused key track is silence, not the effect's own input.
        const auto empty = song.edit(AddTrack{"Empty"});
        song.edit(SetInsertKey{song.bass.value, slot, {empty, true}});
        CHECK_THAT(render(song.project(), devices)[2'500], WithinAbs(.5, 1e-3));
    }
}

TEST_CASE("ROUTE-002 groups drive tracks, groups and the master", "[audio]") {
    const auto devices = catalog();
    Song song(devices);
    const auto drums = song.edit(AddGroup{"Drums"}), music = song.edit(AddGroup{"Music"});
    song.edit(SetOutput{song.kick, {drums}});
    song.edit(SetGroupGain{{drums}, silent_gain});
    for (const auto channel : {song.bass.value, music, std::uint64_t{0}}) {
        INFO(channel);
        song.edit(SetOutput{song.bass, {channel == music ? music : 0}});
        const auto slot = song.compressor(channel);
        song.edit(SetInsertKey{channel, slot, {drums, true}});
        const auto ducked = render(song.project(), devices);
        CHECK_THAT(ducked[1'900], WithinAbs(.5, 1e-3));
        CHECK(ducked[2'500] < .05f);
        song.edit(SetInsertKey{channel, slot, {drums, false}});
        CHECK_THAT(render(song.project(), devices)[2'500], WithinAbs(.5, 1e-3));
        song.edit(RemoveInsert{channel, slot});
    }
}

TEST_CASE("ROUTE-002 the key stays aligned when either side is late", "[audio]") {
    const auto devices = catalog();
    for (const auto& [on_bass, on_kick] : {std::pair{"", ""}, {"test.d19", ""}, {"", "test.d19"}, {"test.d300", "test.d19"},
                                           {"test.d19", "test.d300"}}) {
        INFO(on_bass << '/' << on_kick);
        Song song(devices);
        if (*on_bass) song.edit(AddInsert{song.bass.value, on_bass, 0});
        if (*on_kick) song.edit(AddInsert{song.kick.value, on_kick, 0});
        const SlotId slot{song.edit(AddInsert{song.bass.value, "test.coincidence", 0})};
        song.edit(SetInsertKey{song.bass.value, slot, {song.kick.value, true}});
        song.edit(SetTrackMute{song.kick, true});
        for (const std::size_t block : {7u, 256u}) {
            const auto output = render(song.project(), devices, block);
            CHECK(output[1'999] == 0.0f);
            CHECK(output[2'000] > .4f);
            CHECK(output[2'999] > .4f);
            CHECK(output[3'000] == 0.0f);
        }
        const auto plan = prepare_playback(song.project(), rate, devices);
        const auto mix = prepare_mix(song.project(), plan, true);
        CHECK(same_compensation(mix, prepare_mix(song.project(), plan, true)));
        const auto graph = build_mix_graph(song.project(), plan, mix);
        const auto key = std::ranges::find(graph.edges, "key", &MixGraphEdge::kind);
        REQUIRE(key != graph.edges.end());
        CHECK(graph.nodes[key->to].label == "test.coincidence");
        for (const auto& edge : graph.edges) CHECK(edge.from < edge.to);
    }
}

TEST_CASE("ROUTE-002 keys are validated, saved, undone, compared and combined", "[unit]") {
    const auto devices = catalog();
    Song song(devices);
    const auto group = song.edit(AddGroup{"Drums"});
    const auto slot = song.compressor(song.bass.value);
    const auto before = song.session.snapshot().project;
    const auto apply = [&](const std::string& records) {
        std::istringstream input("KJ-EDIT 1\n" + records);
        const auto commands = read_batch(input);
        return song.session.commit(song.session.snapshot().revision, commands);
    };
    const auto set = [&](std::uint64_t channel, SlotId effect, std::uint64_t source, int pre) {
        return "inserts.set-key " + std::to_string(channel) + ' ' + std::to_string(effect.value) + ' ' + std::to_string(source) +
               ' ' + std::to_string(pre) + '\n';
    };
    apply(set(song.bass.value, slot, song.kick.value, 1));
    const auto keyed = song.session.snapshot().project;
    CHECK(keyed->tracks[0].inserts[0].key == InsertKey{song.kick.value, true});
    std::stringstream file;
    write_project(file, *keyed);
    CHECK(read_project(file).tracks[0].inserts == keyed->tracks[0].inserts);

    // An effect cannot hear its own channel, a missing one, or one that already hears it.
    CHECK_THROWS_AS(apply(set(song.bass.value, slot, song.bass.value, 0)), Error);
    CHECK_THROWS_AS(apply(set(song.bass.value, slot, 9'999, 0)), Error);
    const auto back = song.compressor(song.kick.value);
    CHECK_THROWS_AS(apply(set(song.kick.value, back, song.bass.value, 0)), Error);
    song.edit(SetOutput{song.bass, {group}});
    CHECK_THROWS_AS(apply(set(song.bass.value, slot, group, 1)), Error);
    const SlotId equalizer{song.edit(AddInsert{0, "kj.eq", 0})};
    CHECK_THROWS_AS(apply(set(0, equalizer, song.kick.value, 0)), Error);

    song.session.undo(song.session.snapshot().revision);
    const auto combined = combine_projects(*before, *before, *keyed, {}, devices);
    REQUIRE(combined.conflicts.empty());
    REQUIRE(combined.unsupported.empty());
    REQUIRE(combined.steps.size() == 1);
    CHECK(combined.steps[0].record == set(song.bass.value, slot, song.kick.value, 1).substr(0, combined.steps[0].record.size()));

    // Removing the source returns the effect to its own input.
    song.edit(RemoveTrack{song.kick});
    CHECK(song.project().tracks[0].inserts[0].key == InsertKey{});
}
