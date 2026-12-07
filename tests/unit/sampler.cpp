#include <kj/native/sampler.hpp>
#include <kj/playback.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

namespace {
using namespace kj;

struct Sample {
    const InstrumentProvider& provider = native::sampler();
    DeviceCatalog catalog{{&provider}, provider.id};
    DeviceState settings = catalog.defaults(provider.id);
    std::shared_ptr<const std::vector<float>> data;
    unsigned rate = 8000, channels = 1;

    explicit Sample(std::initializer_list<float> values)
        : data(std::make_shared<const std::vector<float>>(values)) {
        set("level", 0.0);
    }

    void set(std::string_view key, ParameterValue value) {
        const auto found = std::ranges::find(settings.parameters, key, &DeviceParameter::id);
        REQUIRE(found != settings.parameters.end());
        found->value = value;
    }

    PreparedNote note(unsigned pitch = 60, unsigned at = 8000, std::uint64_t held = 1, unsigned velocity = 127) const {
        const std::array resources{ResolvedAudioAsset{"sample", rate, channels, *data, data}};
        return provider.prepare_with_audio(catalog.effective(settings), at, resources).note({at, pitch, velocity, held});
    }
};

std::vector<float> signal(const PreparedNote& note, std::size_t count, std::uint64_t offset = 0) {
    std::vector<float> output(count);
    note.add(offset, output);
    return output;
}

TEST_CASE("Sample pitch, source rate, interpolation and velocity operate on the source frame domain", "[audio][sampler]") {
    Sample sample{0, 0.5f, 1, -0.5f};
    const auto root = sample.note();
    CHECK(root.frames == 4);
    CHECK(signal(root, 5) == std::vector<float>{0, 0.5f, 1, -0.5f, 0});
    CHECK(signal(sample.note(72), 4) == std::vector<float>{0, 1, 0, 0});
    const auto octave_down = signal(sample.note(48), 9);
    CHECK(octave_down == std::vector<float>{0, 0.25f, 0.5f, 0.75f, 1, 0.25f, -0.5f, -0.5f, 0});
    CHECK(signal(sample.note(60, 16'000), 9) == octave_down);
    CHECK(signal(sample.note(60, 8000, 1, 64), 4)[2] == Catch::Approx(64.0 / 127.0));
    CHECK(signal(root, 3, 2) == std::vector<float>{1, -0.5f, 0});
    CHECK(signal(sample.note(48), 3, 3) == std::vector<float>(octave_down.begin() + 3, octave_down.begin() + 6));
    CHECK(sample.note(65).resource == sample.data);
    CHECK(root.resource == sample.data);
}

TEST_CASE("Sample bounds, stereo downmix and independent release are deterministic", "[audio][sampler]") {
    Sample sample{0, 0, 1, 0, -0.5f, -0.5f, 0, 1};
    sample.channels = 2;
    CHECK(signal(sample.note(), 4) == std::vector<float>{0, 0.5f, -0.5f, 0.5f});
    sample.set("start", std::int32_t{250});
    sample.set("end", std::int32_t{750});
    CHECK(signal(sample.note(), 3) == std::vector<float>{0.5f, -0.5f, 0});
    sample.set("end", std::int32_t{250});
    CHECK_THROWS_AS(sample.note(), Error);
    Sample tiny{-0.75f};
    CHECK(signal(tiny.note(48), 3) == std::vector<float>{-0.75f, -0.75f, 0});

    Sample held{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    held.set("mode", std::int32_t{1});
    held.set("release", std::int32_t{1});
    const auto first = held.note(60, 8000, 1);
    const auto second = held.note(60, 8000, 3);
    CHECK(first.frames == 9);
    CHECK(second.frames == 11);
    CHECK(signal(first, 4, 7) == std::vector<float>{0.25f, 0.125f, 0, 0});
    auto overlap = signal(first, 4, 7);
    second.add(7, overlap);
    CHECK(overlap == std::vector<float>{0.75f, 0.5f, 0.25f, 0.125f});
    held.set("release", std::int32_t{0});
    CHECK(signal(held.note(), 3) == std::vector<float>{1, 0, 0});
}
} // namespace
