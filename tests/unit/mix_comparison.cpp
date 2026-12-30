// VARIANT-004 (#287, ADR-129): two versions of a mix heard side by side.
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/mix_comparison.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/production_render.hpp"

#include <cmath>

using namespace kj;
using Catch::Matchers::WithinAbs;

namespace {
constexpr unsigned rate = 48'000;
constexpr TickRange song_range{{}, {7680}};

struct Mixes {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    TrackId voice, keys;

    Mixes() {
        voice = {edit({AddTrack{"Voice"}}).created.front()};
        keys = {edit({AddTrack{"Keys"}}).created.front()};
        for (const auto track : {voice, keys}) {
            const ClipId clip{edit({AddClip{track, "Part", {}, {7680}}}).created.front()};
            edit({AddNote{clip, {{0}, {7000}, track == voice ? 69U : 45U, 100}}});
        }
        edit({SetTrackPan{keys, -600}, SetTrackGain{voice, -600}, SetTrackGain{keys, -600}});
    }
    EditResult edit(std::vector<Command> commands) { return session.commit(session.snapshot().revision, commands); }
    const Project& project() const { return *session.snapshot().project; }
    ComparedMix compared(std::string name) const {
        auto mix = render_mix(project(), song_range, rate, devices);
        return {std::move(name), AssetMedia::create(rate, mix.audio.channels, mix.audio.samples), mix.lufs};
    }
};

std::vector<float> heard(const Project& project, const DeviceCatalog& devices) {
    const auto prepared = prepare_production_render(project, {rate, song_range, true}, devices, false, {});
    std::vector<float> out;
    process_production_mix(prepared, playback_block, {}, [&](std::span<const float> l, std::span<const float> r) {
        for (std::size_t i = 0; i < l.size(); ++i) {
            out.push_back(l[i]);
            out.push_back(r[i]);
        }
    });
    return out;
}

double difference(const std::vector<float>& a, const std::vector<float>& b, double scale = 1) {
    double worst{};
    REQUIRE(std::min(a.size(), b.size()) > rate);
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) worst = std::max(worst, std::abs(scale * double(a[i]) - double(b[i])));
    return worst;
}
}

TEST_CASE("VARIANT-004 each version plays exactly as in the song", "[audio][variants]") {
    Mixes song;
    song.edit({SetMasterGain{-150}, SetTempo{90'000}});
    const auto first = heard(song.project(), song.devices);
    ComparedMixes mixes{song.compared("Original")};
    song.edit({TrySound{{}, {}}, SetTrackGain{song.voice, 0}});
    const auto second = heard(song.project(), song.devices);
    mixes[1] = song.compared("Mix 2");
    CHECK(difference(first, heard(*listening_project(song.project(), {}, mixes, 0, false), song.devices)) < 1e-6);
    CHECK(difference(second, heard(*listening_project(song.project(), {}, mixes, 1, false), song.devices)) < 1e-6);
    CHECK(difference(first, second) > 1e-2);

    // The same schedule: a transport changes between them without a restart.
    const auto a = listening_project(song.project(), {}, mixes, 0, true), b = listening_project(song.project(), {}, mixes, 1, true);
    CHECK(a->tempos == song.project().tempos);
    for (std::size_t i = 0; i < 2; ++i) {
        CHECK(a->tracks[i].regions == b->tracks[i].regions);
        CHECK(a->tracks[i].mix.gain == b->tracks[i].mix.gain);
        CHECK(a->tracks[i].mix.mute != b->tracks[i].mix.mute);
    }
}

TEST_CASE("VARIANT-004 Level Match lowers the louder version by the difference in loudness", "[audio][variants]") {
    Mixes song;
    ComparedMixes mixes{song.compared("Original")};
    song.edit({SetMasterGain{400}});
    mixes[1] = song.compared("Louder");
    REQUIRE((mixes[0].lufs && mixes[1].lufs));
    CHECK_THAT(*mixes[1].lufs - *mixes[0].lufs, WithinAbs(4, .05));
    const auto levels = matched_levels(mixes);
    CHECK(levels[0] == 0);
    CHECK(std::abs(levels[1] + 400) <= 5);
    // The same mix at another level sounds the same.
    CHECK(difference(heard(*listening_project(song.project(), {}, mixes, 0, true), song.devices),
                     heard(*listening_project(song.project(), {}, mixes, 1, true), song.devices)) < 1e-2);
    std::swap(mixes[0], mixes[1]);
    CHECK(matched_levels(mixes) == std::array{levels[1], 0});

    // A mix above full scale is measured whole and not as it would clip.
    song.edit({SetMasterGain{1200}, SetTrackGain{song.voice, 600}, SetTrackGain{song.keys, 600}});
    const auto hot = song.compared("Hot");
    song.edit({SetMasterGain{0}});
    const auto cool = song.compared("Cool");
    REQUIRE((hot.lufs && cool.lufs));
    CHECK_THAT(*hot.lufs - *cool.lufs, WithinAbs(12, .05));

    mixes[0].lufs.reset();
    CHECK(matched_levels(mixes) == std::array{0, 0});
}
