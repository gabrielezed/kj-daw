// VARIANT-004 (#287 D, ADR-134): the render of a version, kept to hear it when its plug-ins are gone.
#include <catch2/catch_test_macros.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/mix_comparison.hpp>
#include <kj/persistence.hpp>
#include <kj/project_diff.hpp>
#include <kj/rendered_audio.hpp>
#include <kj/song_versions.hpp>

#include <cmath>
#include <sstream>

using namespace kj;

namespace {
constexpr unsigned rate = 8000;

std::shared_ptr<const AudioAssetContent> tone(float level, AssetMedia::Encoding encoding = AssetMedia::Encoding::pcm24) {
    std::vector<float> samples(rate * 2);
    for (std::size_t i = 0; i < samples.size(); ++i) samples[i] = level * static_cast<float>(std::sin(0.3 * static_cast<double>(i)));
    return AssetMedia::create(rate, 1, samples, encoding);
}

struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    Song() {
        const TrackId voice{edit({AddTrack{"Voice"}}).front()};
        const ClipId clip{edit({AddClip{voice, "Part", {}, {3840}}}).front()};
        edit({AddNote{clip, {{0}, {3600}, 69U, 100}}});
        edit({TrySound{{}, "Loud"}, SetTrackGain{voice, 300}});
    }
    std::vector<std::uint64_t> edit(std::vector<Command> commands) { return session.commit(session.snapshot().revision, commands).created; }
    const Project& project() const { return *session.snapshot().project; }
    VariantId loud() const { return project().part_variants.front().id; }
    void keep(VariantId variant, std::shared_ptr<const AudioAssetContent> audio, std::uint64_t time) {
        RenderPlacement placement;
        placement.keep = variant;
        placement.time = time;
        edit(placement_commands(project(), project(), checked_placement(project(), placement), {}, std::move(audio)));
    }
};

Project read(const std::string& text) {
    std::istringstream stream(text);
    return read_project(stream);
}
std::string write(const Project& project) {
    std::ostringstream stream;
    write_project(stream, project);
    return stream.str();
}
}

TEST_CASE("VARIANT-004 a version keeps one audio and gives it back with undo", "[variants][kept-audio]") {
    Song song;
    const auto before = song.project();
    song.keep(song.loud(), tone(0.5F), 100);
    REQUIRE(song.project().kept_audio.size() == 1);
    const auto first = song.project().kept_audio.front();
    CHECK(first.time == 100);
    CHECK(find_asset(song.project(), first.asset)->name == "Loud (kept)");
    CHECK(uses_audio_asset(song.project(), first.asset));
    CHECK_THROWS_AS(song.edit({RemoveAudioAsset{first.asset}}), Error);
    CHECK(song.project().tracks == before.tracks);

    // Keeping it again takes the place of the first one, and its asset goes when nothing else uses it.
    song.keep(song.loud(), tone(0.25F), 200);
    REQUIRE(song.project().kept_audio.size() == 1);
    CHECK(song.project().kept_audio.front().time == 200);
    CHECK(song.project().assets.size() == 1);
    song.keep({}, tone(0.5F), 300);
    REQUIRE(song.project().kept_audio.size() == 2);
    CHECK(song.project().kept_audio.front().variant == VariantId{});

    // An item that plays the asset keeps it in the project.
    const auto asset = song.project().kept_audio.back().asset;
    const TrackId track{song.edit({AddTrack{"Reference"}}).front()};
    song.edit({RemoveInstrument{track}, AddAudioRegion{track, asset, {}, 0, rate}});
    song.edit(forget_commands(song.project(), song.loud()));
    CHECK(find_asset(song.project(), asset) != nullptr);
    song.edit(forget_commands(song.project(), {}));
    CHECK(song.project().kept_audio.empty());
    CHECK(song.project().assets.size() == 1);
    CHECK_THROWS_AS(forget_commands(song.project(), {}), Error);
    CHECK_THROWS_AS(song.edit({ForgetAudio{{}}}), Error);
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project().kept_audio.size() == 1);
}

TEST_CASE("VARIANT-004 the kept audio goes with its variant and is refused for one that went", "[variants][kept-audio]") {
    Song song;
    const auto loud = song.loud();
    song.keep(loud, tone(0.5F), 100);
    RenderPlacement placement;
    placement.keep = loud;
    const auto rendered = song.project();
    song.edit({SelectSound{{}, {}}});
    song.edit({RemoveVariant{loud}});
    CHECK(song.project().kept_audio.empty());
    CHECK_THROWS_AS(placement_commands(song.project(), rendered, placement, {}, tone(0.5F)), Error);
    CHECK_THROWS_AS(checked_placement(song.project(), placement), Error);
    placement.keep = VariantId{};
    placement.channel = song.project().tracks.front().id.value;
    CHECK_THROWS_AS(checked_placement(song.project(), placement), Error);
    CHECK_THROWS_AS(song.edit({KeepAudio{{}, {99}, 0}}), Error);
}

TEST_CASE("VARIANT-004 kept audio is saved, read and compared", "[variants][kept-audio][persistence]") {
    Song song;
    const auto without = song.project();
    song.keep({}, tone(0.5F), 100);
    song.keep(song.loud(), tone(0.25F), 200);
    const auto text = write(song.project());
    CHECK(text.find("\nkept-audio 0 1 100\nkept-audio ") != std::string::npos);
    CHECK(read(text).kept_audio == song.project().kept_audio);
    CHECK(write(read(text)) == text);
    const auto count = [](const Project& project) {
        const auto entities = project_entities(project);
        return std::ranges::count(entities, "variantAudio", &ProjectEntity::kind);
    };
    CHECK(count(song.project()) == 2);
    CHECK(count(without) == 0);
    for (const auto& [from, to] : {std::pair{"KJ-PROJECT 40", "KJ-PROJECT 38"}, {"kept-audio 0 1 100", "kept-audio 0 9 100"},
                                   {"kept-audio 0 1 100", "kept-audio 77 1 100"}, {"kept-audio 0 1 100", "kept-audio 0 1"}}) {
        auto damaged = text;
        damaged.replace(damaged.find(from), std::string_view(from).size(), to);
        INFO(to);
        CHECK_THROWS_AS(read(damaged), Error);
    }
}

TEST_CASE("VARIANT-004 a kept mix takes 24 bits and sounds the same", "[variants][kept-audio][audio]") {
    const auto exact = tone(0.5F, AssetMedia::Encoding::float32), small = tone(0.5F);
    CHECK(small->metadata().bytes == 44 + rate * 2 * 3);
    CHECK(exact->metadata().bytes == 44 + rate * 2 * 4);
    REQUIRE(small->samples().size() == exact->samples().size());
    float apart{};
    for (std::size_t i = 0; i < exact->samples().size(); ++i) apart = std::max(apart, std::abs(exact->samples()[i] - small->samples()[i]));
    CHECK(apart <= 1.0F / 8'388'608);
    const auto loud = integrated_loudness(*small), softer = integrated_loudness(*tone(0.25F));
    REQUIRE((loud && softer));
    CHECK(std::abs(*loud - *softer - 6.02) < 0.05);
    // Odd sizes end on an even byte.
    CHECK(AssetMedia::create(rate, 1, std::vector<float>(3, 0.5F), AssetMedia::Encoding::pcm24)->metadata().frames == 3);
}

TEST_CASE("VARIANT-004 one kept mix is heard alone", "[variants][kept-audio][audio]") {
    Song song;
    ComparedMixes mixes;
    mixes[1] = {"Loud", tone(0.5F), {}};
    const auto heard = listening_project(song.project(), {}, mixes, 1, true);
    REQUIRE(heard->tracks.size() == 1);
    CHECK_FALSE(heard->tracks.front().mix.mute);
    CHECK(heard->tracks.front().mix.gain == 0);
    CHECK_THROWS_AS(listening_project(song.project(), {}, mixes, 0, true), Error);
    // A song without variants is its own Original.
    const Project plain{"Plain", 120'000, 1, {}};
    CHECK(song_to_keep(plain, {}, song.devices) == plain);
}
