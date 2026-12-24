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
        set("interpolation", std::int32_t{0});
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
    CHECK(sample.note(65).resource != nullptr);
    CHECK(root.resource != nullptr);
}

TEST_CASE("Sample bounds, stereo downmix and independent release are deterministic", "[audio][sampler]") {
    Sample sample{0, 0, 1, 0, -0.5f, -0.5f, 0, 1};
    sample.channels = 2;
    CHECK(signal(sample.note(), 4) == std::vector<float>{0, 0.5f, -0.5f, 0.5f});
    sample.set("start", 25.0);
    sample.set("end", 75.0);
    CHECK(signal(sample.note(), 3) == std::vector<float>{0.5f, -0.5f, 0});
    sample.set("end", 25.0);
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

TEST_CASE("Schema 1 sampler state migrates to identical playback", "[audio][sampler]") {
    const auto& provider = native::sampler();
    DeviceCatalog catalog{{&provider}, provider.id};
    DeviceState old{"kj.sampler", 1, {{"end", std::int32_t{333}}, {"level", 0.0}, {"mode", std::int32_t{1}},
        {"release", std::int32_t{30}}, {"root", std::int32_t{60}}, {"start", std::int32_t{250}}}};
    const auto state = catalog.effective(old);
    CHECK(state.schema == 4);
    CHECK_FALSE(std::get<bool>(*device_value(state, "stereo")));
    CHECK(std::get<double>(*device_value(state, "start")) == 25.0);
    CHECK(std::get<double>(*device_value(state, "end")) == Catch::Approx(33.3));
    CHECK(std::get<std::int32_t>(*device_value(state, "interpolation")) == 0);
    CHECK(std::get<bool>(*device_value(state, "keytrack")));
    // 333 permille of 1000 frames ends exactly at frame 333, as schema 1 did.
    std::vector<float> ramp(1000);
    for (std::size_t i = 0; i < ramp.size(); ++i) ramp[i] = static_cast<float>(i) / 1000.0f;
    const auto data = std::make_shared<const std::vector<float>>(ramp);
    const std::array resources{ResolvedAudioAsset{"sample", 8000, 1, *data, data}};
    const auto note = provider.prepare_with_audio(state, 8000, resources).note({8000, 60, 127, 100'000});
    CHECK(note.frames == 83);
    std::vector<float> out(1);
    note.add(0, out);
    CHECK(out[0] == Catch::Approx(0.25f));
}

TEST_CASE("Sample transposition, fine tune and keyboard tracking set the playback rate", "[audio][sampler]") {
    Sample sample{0, 0.25f, 0.5f, 0.75f, 1, 1, 1, 1};
    sample.set("tune", std::int32_t{12});
    CHECK(signal(sample.note(), 4) == std::vector<float>{0, 0.5f, 1, 1});
    CHECK(sample.note().frames == 4);
    sample.set("keytrack", false);
    CHECK(signal(sample.note(48), 4) == std::vector<float>{0, 0.5f, 1, 1});
    sample.set("tune", std::int32_t{-12});
    sample.set("fine", std::int32_t{0});
    CHECK(sample.note(84).frames == 16);
    sample.set("tune", std::int32_t{0});
    sample.set("fine", std::int32_t{100});
    CHECK(sample.note().frames == Sample{0, 0.25f, 0.5f, 0.75f, 1, 1, 1, 1}.note(61).frames);
}

TEST_CASE("Sample reverse, fades and velocity sensitivity", "[audio][sampler]") {
    Sample sample{0.25f, 0.5f, 0.75f, 1};
    sample.set("reverse", true);
    CHECK(signal(sample.note(), 4) == std::vector<float>{1, 0.75f, 0.5f, 0.25f});
    sample.set("start", 50.0);
    CHECK(signal(sample.note(), 3) == std::vector<float>{1, 0.75f, 0});
    sample.set("start", 0.0);
    sample.set("reverse", false);

    Sample flat{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    flat.rate = 1000;
    flat.set("fade-in", std::int32_t{4});
    flat.set("fade-out", std::int32_t{2});
    const auto faded = signal(flat.note(60, 1000), 16);
    CHECK(faded[0] == 0.0f);
    CHECK(faded[2] == Catch::Approx(0.5f));
    CHECK(faded[8] == 1.0f);
    CHECK(faded[15] == Catch::Approx(0.5f));

    flat.set("fade-in", std::int32_t{0});
    flat.set("fade-out", std::int32_t{0});
    flat.set("velocity", std::int32_t{0});
    CHECK(signal(flat.note(60, 1000, 1, 1), 1)[0] == 1.0f);
    flat.set("velocity", std::int32_t{50});
    CHECK(signal(flat.note(60, 1000, 1, 0), 1)[0] == Catch::Approx(0.5f));
}

TEST_CASE("Sample ADSR envelope shapes held and released notes", "[audio][sampler]") {
    std::initializer_list<float> ones{1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    Sample sample{ones};
    sample.rate = 1000;
    sample.set("mode", std::int32_t{1});
    sample.set("attack", std::int32_t{4});
    sample.set("decay", std::int32_t{4});
    sample.set("sustain", 50.0);
    sample.set("release", std::int32_t{4});
    const auto note = sample.note(60, 1000, 10);
    CHECK(note.frames == 14);
    const auto out = signal(note, 16);
    CHECK(out[0] == 0.0f);
    CHECK(out[2] == Catch::Approx(0.5f));
    CHECK(out[4] == 1.0f);
    CHECK(out[6] == Catch::Approx(0.75f));
    CHECK(out[9] == Catch::Approx(0.5f));
    CHECK(out[12] == Catch::Approx(0.25f));
    CHECK(out[14] == 0.0f);

    sample.set("sustain", 0.0);
    sample.set("mode", std::int32_t{0});
    CHECK(sample.note(60, 1000, 1).frames == 8);
}

TEST_CASE("Sustain loops repeat the loop region while held and cross-fade", "[audio][sampler]") {
    Sample sample{0, 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f};
    sample.set("mode", std::int32_t{2});
    sample.set("release", std::int32_t{0});
    sample.set("loop-start", 50.0);
    sample.set("loop-end", 75.0);
    const auto note = sample.note(60, 8000, 10);
    CHECK(note.frames == 10);
    const auto out = signal(note, 10);
    const std::vector<float> expected{0, 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.4f, 0.5f, 0.4f, 0.5f};
    for (std::size_t i = 0; i < out.size(); ++i) CHECK(out[i] == Catch::Approx(expected[i]));
    // Reconstruction at an offset matches continuous playback.
    CHECK(signal(note, 3, 7) == std::vector<float>(out.begin() + 7, out.end()));

    // A loop outside the played region falls back to the whole region.
    sample.set("start", 0.0);
    sample.set("end", 25.0);
    const auto whole = signal(sample.note(60, 8000, 6), 6);
    CHECK(whole[2] == Catch::Approx(0.0f));
    CHECK(whole[3] == Catch::Approx(0.1f));

    Sample fade{0, 0, 0, 0, 1, 1, 1, 1};
    fade.rate = 1000;
    fade.set("mode", std::int32_t{2});
    fade.set("release", std::int32_t{0});
    fade.set("loop-start", 50.0);
    fade.set("crossfade", std::int32_t{2});
    const auto blended = signal(fade.note(60, 1000, 12), 12);
    CHECK(blended[5] == 1.0f);
    CHECK(blended[6] == Catch::Approx(1.0f));
    CHECK(blended[7] == Catch::Approx(0.5f));
    CHECK(blended[8] == Catch::Approx(1.0f));
}

TEST_CASE("Slices map consecutive keys from the root to equal source segments", "[audio][sampler]") {
    Sample sample{0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f, 0.7f, 0.8f};
    sample.set("slices", std::int32_t{4});
    CHECK(signal(sample.note(60), 3) == std::vector<float>{0.1f, 0.2f, 0});
    CHECK(signal(sample.note(62), 3) == std::vector<float>{0.5f, 0.6f, 0});
    CHECK(sample.note(64).frames == 0);
    CHECK(sample.note(59).frames == 0);
    sample.set("reverse", true);
    CHECK(signal(sample.note(60), 2) == std::vector<float>{0.2f, 0.1f});
    sample.set("reverse", false);
    sample.set("tune", std::int32_t{12});
    CHECK(sample.note(63).frames == 1);
}

TEST_CASE("Cubic interpolation passes through source frames and stays smooth", "[audio][sampler]") {
    Sample sample{0, 1, 0, -1, 0, 1, 0, -1};
    sample.set("interpolation", std::int32_t{1});
    const auto out = signal(sample.note(48), 16);
    for (std::size_t i = 0; i < 8; ++i) CHECK(out[2 * i] == Catch::Approx(std::array{0.0, 1.0, 0.0, -1.0, 0.0, 1.0, 0.0, -1.0}[i]));
    CHECK(out[1] > 0.5f);
    CHECK(out[1] < 0.75f);
}

TEST_CASE("Sampler descriptors expose positions within the sample binding", "[audio][sampler]") {
    const auto& provider = native::sampler();
    const auto marked = std::ranges::count(provider.parameters, std::string_view("sample"), &ParameterDescriptor::binding);
    CHECK(marked == 4);
    Sample sample{0, 1};
    sample.set("loop-start", 50.0);
    sample.set("loop-end", 50.0);
    CHECK_THROWS_AS(sample.note(), Error);
}
} // namespace

TEST_CASE("Velocity selects a slice independently of pitch and schema 2 retains key slices", "[audio][sampler]") {
    Sample sample{1, 2, 3, 4, 5, 6, 7, 8};
    sample.set("slices", std::int32_t{2});
    sample.set("velocity", std::int32_t{0});
    sample.settings.schema = 2;
    std::erase_if(sample.settings.parameters, [](const auto& p) { return p.id == "velocity-slices"; });
    CHECK(signal(sample.note(61), 2) == std::vector<float>{5, 6});
    sample.settings = sample.catalog.effective(sample.settings);
    sample.set("velocity-slices", true);
    CHECK(signal(sample.note(72, 8000, 1, 1), 2) == std::vector<float>{1, 3});
    CHECK(signal(sample.note(72), 2) == std::vector<float>{5, 7});
    CHECK(signal(sample.note(60), 2) == std::vector<float>{5, 6});
}

TEST_CASE("Slice by Velocity spreads velocity evenly across slices", "[audio][sampler]") {
    // Pins the mapping stated in the velocity-slices description: slice = (velocity - 1) * slices / 127,
    // so slice n of N starts at velocity ceil(127 * n / N) + 1.
    Sample sample{1, 2, 3, 4, 5, 6, 7, 8};
    sample.set("slices", std::int32_t{4});
    sample.set("velocity", std::int32_t{0});
    sample.set("velocity-slices", true);
    const auto first = [&](unsigned velocity) { return signal(sample.note(60, 8000, 1, velocity), 1).front(); };
    for (const auto& [velocity, value] : std::array<std::pair<unsigned, float>, 8>{
             {{1, 1.f}, {32, 1.f}, {33, 3.f}, {64, 3.f}, {65, 5.f}, {96, 5.f}, {97, 7.f}, {127, 7.f}}})
        CHECK(first(velocity) == value);
    const auto& description = std::ranges::find(native::sampler().parameters, std::string_view("velocity-slices"),
                                                &ParameterDescriptor::id)->description;
    CHECK(description.find("floor((velocity - 1) * slices / 127)") != std::string_view::npos);
}

TEST_CASE("Custom and detected sampler markers round trip through provider operations", "[audio][contract][sampler]") {
    Sample sample{1, 2, 3, 4, 5, 6, 7, 8};
    sample.set("slices", std::int32_t{2});
    const auto invoke = [&](std::string_view id, std::string_view args) {
        const auto& op = provider_operation(sample.provider, id);
        const auto values = decode_operation_arguments(op, args);
        const std::array resources{ResolvedAudioAsset{"sample", sample.rate, 1, *sample.data, sample.data}};
        sample.settings = run_mutation(sample.provider, op, {sample.settings, resources, values});
    };
    invoke("set-marker", "index=i:1,position=f:25");
    CHECK(signal(sample.note(61), 2) == std::vector<float>{3, 4});
    CHECK_THROWS_AS(invoke("set-marker", "index=i:1,position=f:100"), Error);
    const auto& read = provider_operation(sample.provider, "slice-marker");
    const auto args = decode_operation_arguments(read, "index=i:1");
    const auto result = run_query(sample.provider, read, {sample.settings, {}, args});
    CHECK(std::get<double>(result[0].value) == 25.);
    CHECK(std::get<bool>(result[1].value));
    invoke("clear-markers", "none");
    CHECK(signal(sample.note(61), 2) == std::vector<float>{5, 6});
    std::vector<float> hits(8000);
    hits[0] = hits[3000] = hits[6000] = 1;
    sample.data = std::make_shared<const std::vector<float>>(hits);
    invoke("detect-slices", "none");
    // Each slice starts less than 5 ms before its hit.
    const auto near = [](std::uint64_t frames, std::uint64_t expected) { return frames <= expected && frames + 40 > expected; };
    CHECK(near(sample.note(60).frames, 3000));
    CHECK(near(sample.note(60).frames + sample.note(61).frames, 6000));
    CHECK(std::ranges::max(signal(sample.note(61), 40)) == 1.0f);
}
