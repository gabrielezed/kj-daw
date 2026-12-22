// #76: two-channel samples keep their stereo image, and earlier Sampler states keep the mono sum.
#include <kj/asset_media.hpp>
#include <kj/native/sampler.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <random>

namespace {
using namespace kj;

DeviceCatalog catalog() { return {{&native::sampler()}, native::sampler().id}; }

void set(DeviceState& state, std::string_view id, ParameterValue value) {
    const auto found = std::ranges::find(state.parameters, id, &DeviceParameter::id);
    REQUIRE(found != state.parameters.end());
    found->value = value;
}

PreparedNote note(const DeviceState& state, std::span<const float> samples, unsigned channels, std::uint64_t held = 1) {
    const auto data = std::make_shared<const std::vector<float>>(samples.begin(), samples.end());
    const std::array resources{ResolvedAudioAsset{"sample", 8000, channels, *data, data}};
    return native::sampler().prepare_with_audio(catalog().effective(state), 8000, resources).note({8000, 60, 127, held});
}

struct Pair { std::vector<float> left, right; };
Pair both(const PreparedNote& value, std::size_t count, std::uint64_t offset = 0) {
    Pair out{std::vector<float>(count), std::vector<float>(count)};
    value.add(offset, out.left, out.right);
    return out;
}

double correlation(std::span<const std::int16_t> stereo) {
    double lr = 0, ll = 0, rr = 0;
    for (std::size_t i = 0; i + 1 < stereo.size(); i += 2) {
        const double l = stereo[i], r = stereo[i + 1];
        lr += l * r, ll += l * l, rr += r * r;
    }
    return lr / std::sqrt(ll * rr);
}
} // namespace

TEST_CASE("Stereo samples keep separate channels through cuts, loops, slices and reverse", "[audio][sampler]") {
    const std::array samples{0.1f, 0.9f, 0.2f, 0.8f, 0.3f, 0.7f, 0.4f, 0.6f};
    auto state = catalog().defaults("kj.sampler");
    set(state, "level", 0.0);
    set(state, "interpolation", std::int32_t{0});
    const auto plain = note(state, samples, 2);
    REQUIRE(plain.stereo());
    CHECK(both(plain, 5).left == std::vector<float>{0.1f, 0.2f, 0.3f, 0.4f, 0});
    CHECK(both(plain, 5).right == std::vector<float>{0.9f, 0.8f, 0.7f, 0.6f, 0});
    CHECK(both(plain, 2, 3).right == std::vector<float>{0.6f, 0});
    // A mono reader of the same note hears the sum.
    std::vector<float> sum(4);
    plain.add(0, sum);
    CHECK(sum == std::vector<float>(4, 0.5f));

    SECTION("reverse") {
        set(state, "reverse", true);
        CHECK(both(note(state, samples, 2), 4).left == std::vector<float>{0.4f, 0.3f, 0.2f, 0.1f});
    }
    SECTION("slices") {
        set(state, "slices", std::int32_t{2});
        CHECK(both(note(state, samples, 2), 3).right == std::vector<float>{0.9f, 0.8f, 0});
    }
    SECTION("loop") {
        set(state, "mode", std::int32_t{2});
        set(state, "loop-start", 50.0);
        CHECK(both(note(state, samples, 2, 6), 6).left == std::vector<float>{0.1f, 0.2f, 0.3f, 0.4f, 0.3f, 0.4f});
    }
    SECTION("switched off") {
        set(state, "stereo", false);
        const auto mono = note(state, samples, 2);
        CHECK_FALSE(mono.stereo());
        CHECK(both(mono, 4).left == std::vector<float>(4, 0.5f));
        CHECK(both(mono, 4).right == std::vector<float>(4, 0.5f));
    }
    SECTION("mono sample") { CHECK_FALSE(note(state, samples, 1).stereo()); }
    SECTION("earlier schemas keep the mono sum") {
        for (const unsigned schema : {2u, 3u}) {
            auto old = state;
            old.schema = schema;
            std::erase_if(old.parameters, [](const auto& p) { return p.id == "stereo"; });
            CHECK_FALSE(note(old, samples, 2).stereo());
            CHECK(catalog().effective(old).schema == 4);
        }
    }
}

TEST_CASE("A stereo sample keeps its correlation through a production render", "[audio][sampler]") {
    const auto devices = catalog();
    std::mt19937 random{76};
    std::uniform_real_distribution<float> noise(-0.5f, 0.5f);
    std::vector<float> samples(16'000);
    for (auto& sample : samples) sample = noise(random);
    Session session(Project{"Stereo", 120'000, 1, {}}, devices);
    session.commit(0, std::array<Command, 2>{AdmitAudioAsset{"Noise", AssetMedia::create(8000, 2, samples)}, AddTrack{"Pad"}});
    const auto track = session.snapshot().project->tracks.front().id;
    const auto clip = session.commit(1, std::array<Command, 1>{AddClip{track, "Phrase", {}, {1920}}}).created.front();
    const auto state = session.commit(2, std::array<Command, 4>{AssignInstrument{track, "kj.sampler"},
        BindDeviceAudio{track, "sample", {1}}, SetDeviceParameter{track, "level", 0.0},
        AddNote{{clip}, {{0}, {960}, 60, 127}}}).state;
    const auto render = [&](const Project& project) {
        return render_production_signal(project, {8000, TickRange{{0}, {1920}}, true}, devices).audio.stereo;
    };
    const auto wide = render(*state.project);
    REQUIRE(wide.size() == samples.size());
    // Unity gain at centre: every frame matches the source within rounding.
    for (std::size_t i = 0; i < wide.size(); i += 997) CHECK(std::abs(wide[i] - samples[i] * 32767) <= 1.0f);
    CHECK(std::abs(correlation(wide)) < 0.05);

    const auto panned = session.commit(3, std::array<Command, 1>{SetTrackPan{track, -1000}}).state;
    const auto left = render(*panned.project);
    CHECK(left[0] == wide[0]);
    CHECK(left[1] == 0);

    const auto summed = session.commit(4, std::array<Command, 2>{SetTrackPan{track, 0}, SetDeviceParameter{track, "stereo", false}}).state;
    const auto mono = render(*summed.project);
    CHECK(correlation(mono) > 0.9999);
    // The earlier mono path keeps its constant-power centre.
    CHECK(mono[0] == Catch::Approx((samples[0] + samples[1]) * 0.5 * 32767 * std::sqrt(0.5)).margin(1.5));
}
