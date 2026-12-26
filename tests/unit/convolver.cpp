// MIX-011 (#237): the IR Loader, its convolution, and audio on effects (ADR-096).
#include <kj/api.hpp>
#include <kj/combine.hpp>
#include <kj/composition.hpp>
#include <kj/asset_media.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/project_plan.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include "convolver/parameters.hpp"
#include "transport/DeviceHosting.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <random>
#include <sstream>
#include <thread>

// Defined with the replaced operator new in wave_synth_engine.cpp.
void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

using namespace kj;
using namespace kj::native;
using Catch::Approx;

namespace {
constexpr unsigned rate = 48'000;

struct Sound {
    std::vector<float> left, right;
    explicit Sound(std::size_t frames) : left(frames), right(frames) {}
    std::size_t size() const { return left.size(); }
};
Sound noise(std::size_t frames, unsigned seed = 1) {
    Sound sound(frames);
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> value(-.5f, .5f);
    for (auto* side : {&sound.left, &sound.right}) for (auto& x : *side) x = value(random);
    return sound;
}
std::vector<float> decaying(std::size_t frames, unsigned seed) {
    auto taps = noise(frames, seed).left;
    for (std::size_t i = 0; i < frames; ++i) taps[i] *= static_cast<float>(std::exp(-6. * static_cast<double>(i) / static_cast<double>(frames)));
    return taps;
}
double decibels(double value) { return 20 * std::log10(std::max(1e-12, value)); }
double loudest(std::span<const float> values) {
    double peak = 0;
    for (const auto x : values) peak = std::max(peak, std::abs(static_cast<double>(x)));
    return peak;
}
double distance(const Sound& a, const Sound& b) {
    double peak = 0;
    for (std::size_t i = 0; i < a.size(); ++i)
        peak = std::max({peak, std::abs(static_cast<double>(a.left[i] - b.left[i])), std::abs(static_cast<double>(a.right[i] - b.right[i]))});
    return peak;
}

// Files for the two slots and the device that plays them.
struct File {
    unsigned rate, channels;
    std::shared_ptr<const std::vector<float>> samples;
    File(unsigned at, unsigned sides, std::vector<float> data) : rate(at), channels(sides), samples(std::make_shared<const std::vector<float>>(std::move(data))) {}
    ResolvedAudioAsset as(std::string_view binding) const { return {binding, rate, channels, *samples, samples}; }
};
using Settings = std::vector<std::pair<std::string, ParameterValue>>;
DeviceState state_with(const Settings& settings) {
    const auto devices = make_application_devices();
    auto state = devices.effect_defaults("kj.convolver");
    for (const auto& [id, value] : settings) std::ranges::find(state.parameters, id, &DeviceParameter::id)->value = value;
    return devices.effective_effect(state);
}
const InstrumentProvider& loader() {
    static const auto devices = make_application_devices();
    return *devices.processor_effect("kj.convolver");
}
struct Device {
    Device(const Settings& settings, std::vector<ResolvedAudioAsset> audio, unsigned at = rate)
        : processor(loader().create_processor(state_with(settings), {at, 256, 2, false, audio})), timing(processor->activate()) {}
    void run(Sound& sound, std::size_t from, std::size_t to, std::size_t block, std::span<const ProcessorParameter> points = {}) {
        for (auto at = from; at < to;) {
            const auto frames = std::min(block, to - at);
            std::vector<ProcessorParameter> due;
            for (auto point : points)
                if (point.offset >= at && point.offset < at + frames) { point.offset -= static_cast<unsigned>(at); due.push_back(point); }
            ProcessorContext context{at, {}, 120'000, 4, 4, false};
            context.parameters = due;
            processor->process(context, {}, std::span(sound.left).subspan(at, frames), std::span(sound.right).subspan(at, frames));
            at += frames;
        }
    }
    Sound play(Sound sound, std::size_t block = 256) { run(sound, 0, sound.size(), block); return sound; }
    std::unique_ptr<RetainedProcessor> processor;
    ProcessorTiming timing;
};
const Settings raw{{"auto-level", false}};
} // namespace

TEST_CASE("The convolution equals the direct sum at every length", "[audio][convolver]") {
    for (const std::size_t length : {1u, 63u, 64u, 65u, 1'023u, 1'025u, 8'191u, 8'193u, 30'001u, 480'000u}) {
        CAPTURE(length);
        const std::array responses{dsp::Taps{decaying(length, 7), decaying(length, 8)}, dsp::Taps{decaying(std::min<std::size_t>(length, 5'000), 9)}};
        dsp::Convolution convolution(responses);
        CHECK(convolution.length() == length);
        // Few hits, so that the direct sum stays cheap.
        const auto frames = length + 9'000;
        Sound sound(frames), direct(frames), other(frames);
        std::mt19937 random(3);
        for (int i = 0; i < 40; ++i) {
            const auto at = random() % 9'000;
            const auto left = static_cast<float>(random() % 1000) / 2000, right = static_cast<float>(random() % 1000) / -2000;
            sound.left[at] += left;
            sound.right[at] += right;
            for (std::size_t k = 0; k < length; ++k) {
                direct.left[at + k] += left * responses[0].left[k];
                direct.right[at + k] += right * responses[0].right[k];
            }
            for (std::size_t k = 0; k < responses[1].size(); ++k) {
                other.left[at + k] += left * responses[1].left[k];
                other.right[at + k] += right * responses[1].left[k];
            }
        }
        dsp::Convolution::Output output;
        double worst = 0;
        for (std::size_t at = 0; at < frames;) {
            const auto size = std::min({std::size_t{37}, convolution.room(), frames - at});
            convolution.process(std::span(sound.left).subspan(at, size), std::span(sound.right).subspan(at, size), output);
            for (std::size_t i = 0; i < size; ++i)
                worst = std::max({worst, std::abs(static_cast<double>(output[0][0][i] - direct.left[at + i])), std::abs(static_cast<double>(output[0][1][i] - direct.right[at + i])),
                                  std::abs(static_cast<double>(output[1][0][i] - other.left[at + i])), std::abs(static_cast<double>(output[1][1][i] - other.right[at + i]))});
            at += size;
        }
        CHECK(decibels(worst) < -100);
    }
}

TEST_CASE("A single sample is a wire without latency, and so is an empty loader", "[audio][convolver]") {
    const auto input = noise(5'000);
    const File one(rate, 1, {1.f});
    Device wire(raw, {one.as("ir-a")});
    CHECK(wire.timing.latency == 0);
    CHECK(decibels(distance(wire.play(input), input)) < -100);
    Device empty({}, {});
    CHECK(empty.timing.tail == 0);
    const auto same = empty.play(input);
    CHECK(same.left == input.left);
    CHECK(same.right == input.right);
}

TEST_CASE("The loader gives the same samples for every block split", "[audio][convolver]") {
    const auto input = noise(20'000);
    std::vector<float> stereo;
    for (std::size_t i = 0; i < 12'000; ++i) for (const auto side : {1u, 2u}) stereo.push_back(static_cast<float>(std::sin(static_cast<double>(i * side))) / static_cast<float>(1 + i));
    const File a(rate, 2, stereo), b(rate, 1, decaying(900, 5));
    // Points lie on the grid of the host.
    const std::vector<ProcessorParameter> points{{3'200, convolving::blend, 100.}, {6'400, convolving::mix, 30.}, {9'600, convolving::level, -6.}};
    std::vector<Sound> results;
    for (const std::size_t block : {256u, 64u, 32u, 96u, 160u}) {
        Device device({{"blend", 30.}, {"mix", 80.}}, {a.as("ir-a"), b.as("ir-b")});
        results.push_back(input);
        device.run(results.back(), 0, input.size(), block, points);
        CHECK(results.back().left == results.front().left);
        CHECK(results.back().right == results.front().right);
    }
}

TEST_CASE("Blend, delay and polarity combine two responses", "[audio][convolver]") {
    const auto input = noise(4'000);
    const File one(rate, 1, {1.f});
    const std::vector<ResolvedAudioAsset> both{one.as("ir-a"), one.as("ir-b")};
    const auto with = [&](Settings settings) {
        settings.emplace_back("auto-level", false);
        return Device(settings, both).play(input);
    };
    CHECK(loudest(with({{"blend", 50.}, {"invert-b", true}}).left) < 1e-6);
    const auto late = with({{"blend", 100.}, {"delay-b", 1.}}), early = with({{"blend", 0.}, {"delay-b", -1.}});
    for (const auto* sound : {&late, &early}) {
        CHECK(std::abs(sound->left[47]) < 1e-6f);
        CHECK(sound->left[48 + 100] == Approx(input.left[100]).margin(1e-6));
    }
    // A slot that is alone ignores Blend and Delay B.
    Device alone({{"auto-level", false}, {"blend", 0.}, {"delay-b", 5.}}, {one.as("ir-b")});
    CHECK(decibels(distance(alone.play(input), input)) < -100);
}

TEST_CASE("Start, length and the limit of ten seconds shape a response", "[audio][convolver]") {
    std::vector<float> late(4'800);
    late[2'400] = 1;
    const File file(rate, 1, late);
    const auto skipped = convolving::prepare(file.as("ir-a"), rate, {50, 10'000, false});
    CHECK(skipped.taps.size() == 1);
    CHECK_FALSE(skipped.shortened);
    const File steady(rate, 1, std::vector<float>(12 * rate, .1f));
    const auto cut = convolving::prepare(steady.as("ir-a"), rate, {0, 100, false});
    CHECK(cut.shortened);
    CHECK(cut.taps.size() > 4'780); // The last samples of the fade are silent.
    CHECK(cut.taps.size() <= 4'800);
    CHECK(cut.taps.left[3'000] == .1f);
    CHECK(cut.taps.left.back() < .001f);
    const auto longest = convolving::prepare(steady.as("ir-a"), rate, {});
    CHECK(longest.shortened);
    CHECK(longest.taps.size() > 10 * rate - 100);
    CHECK(longest.taps.size() <= 10 * rate);
    Device device({{"length", 100.}}, {steady.as("ir-a")});
    CHECK(device.timing.tail == static_cast<std::int64_t>(cut.taps.size()));
}

TEST_CASE("One response sounds the same from files at every rate", "[audio][convolver]") {
    // A cabinet of a few resonances that starts at once, sampled at three rates.
    const auto cabinet = [](unsigned at) {
        std::vector<float> taps(at / 5);
        for (std::size_t i = 0; i < taps.size(); ++i) {
            const auto t = static_cast<double>(i) / at;
            double value = 0;
            for (const auto& [frequency, decay] : {std::pair{110., 60.}, {900., 400.}, {2'700., 900.}, {6'000., 2'500.}})
                value += std::exp(-decay * t) * std::sin(2 * std::numbers::pi * frequency * t);
            taps[i] = static_cast<float>(value * 1'000 / at);
        }
        return File(at, 1, taps);
    };
    for (const bool automatic : {false, true})
        for (const unsigned at : {44'100u, 48'000u, 96'000u}) {
            const auto own = cabinet(at);
            const auto reference = convolving::prepare(own.as("ir-a"), at, {0, 10'000, automatic});
            for (const unsigned session : {44'100u, 48'000u, 96'000u}) {
                const auto converted = convolving::prepare(own.as("ir-a"), session, {0, 10'000, automatic});
                double worst = 0;
                for (double frequency = 20; frequency <= 18'000; frequency *= 1.09) {
                    const auto level = [&](const convolving::Response& response, double at_rate) {
                        return decibels(std::abs(convolving::spectrum(response.taps.left, at_rate, frequency)));
                    };
                    worst = std::max(worst, std::abs(level(converted, session) - level(reference, at)));
                }
                CAPTURE(automatic, at, session);
                CHECK(worst < .1);
            }
        }
}

TEST_CASE("Automatic level evens out quiet, loud, short and long files", "[audio][convolver]") {
    const auto level = [](const File& file) {
        // Pink enough: noise through a slow filter.
        auto input = noise(3 * rate, 11);
        for (auto* side : {&input.left, &input.right}) {
            float slow = 0;
            for (auto& x : *side) x = slow += (x - slow) * .1f;
        }
        const auto output = Device({}, {file.as("ir-a")}).play(input);
        double in = 0, out = 0;
        for (std::size_t i = rate; i < input.size(); ++i) {
            in += static_cast<double>(input.left[i]) * static_cast<double>(input.left[i]);
            out += static_cast<double>(output.left[i]) * static_cast<double>(output.left[i]);
        }
        return 10 * std::log10(out / in);
    };
    auto quiet = decaying(9'600, 5);
    for (auto& x : quiet) x *= .01f;
    for (const auto& file : {File(rate, 1, decaying(9'600, 5)), File(rate, 1, quiet), File(rate, 1, decaying(rate, 6)), File(rate, 1, {.2f})})
        CHECK(std::abs(level(file)) < 2);
}

TEST_CASE("Another response comes in without a click while a tone plays", "[audio][convolver]") {
    const auto tone = [] {
        Sound sound(2 * rate);
        for (std::size_t i = 0; i < sound.size(); ++i) sound.left[i] = sound.right[i] = .5f * static_cast<float>(std::sin(2 * std::numbers::pi * 100 * static_cast<double>(i) / rate));
        return sound;
    };
    const File first(rate, 1, decaying(9'600, 5)), second(rate, 1, decaying(4'800, 6));
    // The second difference of a slow tone is small, and that of a click is as high as the click.
    const auto edge = [](const Sound& sound, std::size_t from, std::size_t to) {
        double peak = 0;
        for (auto i = from; i + 2 < to; ++i) peak = std::max(peak, std::abs(static_cast<double>(sound.left[i]) - 2 * static_cast<double>(sound.left[i + 1]) + static_cast<double>(sound.left[i + 2])));
        return peak;
    };
    auto sound = tone();
    Device device({}, {first.as("ir-a")});
    device.run(sound, 0, rate, 256);
    const auto calm = edge(sound, rate / 2, rate);
    auto at = static_cast<std::size_t>(rate);
    const auto change = [&](auto deliver) {
        deliver();
        std::this_thread::sleep_for(std::chrono::milliseconds(150)); // The worker prepares it.
        device.run(sound, at, at + rate / 8, 256);
        at += rate / 8;
    };
    const std::vector other{second.as("ir-a")};
    change([&] { CHECK(device.processor->deliver_audio(other)); });
    change([&] { CHECK(device.processor->deliver_audio({})); });
    change([&] { CHECK(device.processor->deliver_audio(other)); });
    change([&] { for (const auto length : {20., 40., 60.}) CHECK(device.processor->deliver("length", length)); });
    CHECK_FALSE(device.processor->deliver("length", 1.));
    device.run(sound, at, sound.size(), 256);
    CHECK(edge(sound, rate - 10, sound.size()) < 4 * calm + 2e-4);
    // In the end it equals a loader that started this way.
    const auto fresh = Device({{"length", 60.}}, {second.as("ir-a")}).play(tone());
    for (auto i = sound.size() - 1'000; i < sound.size(); ++i) CHECK(sound.left[i] == Approx(fresh.left[i]).margin(1e-4));
    // clear() leaves nothing of the past.
    device.processor->clear();
    Sound silence(1'000);
    device.run(silence, 0, silence.size(), 256);
    CHECK(loudest(silence.left) == 0);
}

TEST_CASE("The audio thread neither allocates nor frees while responses change", "[audio][convolver]") {
    const File first(rate, 2, decaying(60'000, 5)), second(rate, 1, decaying(30'000, 6));
    const std::vector other{second.as("ir-a"), first.as("ir-b")};
    Device device({}, {first.as("ir-a")});
    auto sound = noise(3 * rate / 2);
    for (int change = 0; change < 3; ++change) {
        CHECK(device.processor->deliver_audio(change % 2 ? std::span<const ResolvedAudioAsset>() : std::span(other)));
        CHECK(device.processor->deliver("blend", 10. * change));
        std::this_thread::sleep_for(std::chrono::milliseconds(200)); // The worker prepares it and then rests.
        const auto from = static_cast<std::size_t>(change) * rate / 2;
        ProcessorContext context{0, {}, 120'000, 4, 4, false};
        begin_allocation_count();
        for (auto at = from; at + 256 <= from + rate / 2; at += 256) {
            context.frame = at;
            device.processor->process(context, {}, std::span(sound.left).subspan(at, 256), std::span(sound.right).subspan(at, 256));
        }
        CHECK(end_allocation_count() == 0);
    }
}

namespace {
struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Song", 120'000, 1, {}}, devices};
    std::string track, group;
    Song() {
        std::vector<float> loud(4'800, .25f), stereo(9'600, .1f);
        const Command admit[]{AdmitAudioAsset{"Riff", AssetMedia::create(rate, 1, noise(2 * rate).left)},
                              AdmitAudioAsset{"Cab \"A\"", AssetMedia::create(rate, 1, loud)}, AdmitAudioAsset{"Room", AssetMedia::create(44'100, 2, stereo)}};
        session.commit(0, admit);
        track = id("tracks.add \"Guitar\"");
        run("devices.remove-instrument " + track + "\naudio-regions.add " + track + " 1 0 0 96000");
        group = id("groups.add \"Bus\"");
    }
    EditResult run(const std::string& records) {
        INFO(records);
        std::istringstream input("KJ-EDIT 1\n" + records + '\n');
        return session.commit(session.snapshot().revision, read_batch(input));
    }
    std::string id(const std::string& records) { return std::to_string(run(records).created.front()); }
    const Project& project() const { return *session.snapshot().project; }
    std::vector<std::int16_t> render(const Project& source) const { return render_production_signal(source, {rate, std::nullopt, true, nullptr}, devices).audio.stereo; }
};
Project reopened(const Project& project, std::string* text = nullptr) {
    std::stringstream file;
    write_project(file, project);
    if (text) *text = file.str();
    auto copy = read_project(file);
    for (std::size_t i = 0; i < copy.assets.size(); ++i) copy.assets[i].content = project.assets[i].content;
    return copy;
}
} // namespace

TEST_CASE("Effects take project audio on tracks, groups and the master", "[contract][convolver]") {
    Song song;
    const auto dry = song.render(song.project());
    for (const auto& channel : {song.track, song.group, std::string("0")}) {
        CAPTURE(channel);
        const auto slot = song.id("inserts.add " + channel + " \"kj.convolver\" 0");
        const auto before = song.session.snapshot().project;
        song.run("inserts.bind-audio " + channel + ' ' + slot + " \"ir-b\" 3\ninserts.bind-audio " + channel + ' ' + slot + " \"ir-a\" 2");
        CHECK(uses_audio_asset(song.project(), {2}));
        CHECK_THROWS_AS(song.run("assets.remove 2"), Error);
        std::ostringstream discovery;
        std::string text;
        const auto copy = reopened(song.project(), &text);
        CHECK(copy == song.project());
        CHECK(text.find("insert-audio ir-a 2\ninsert-audio ir-b 3\n") != std::string::npos);
        if (channel != song.group) CHECK(song.render(copy) != dry);
        CHECK(song.render(copy) == song.render(song.project()));
        CHECK_THROWS_AS(song.run("inserts.bind-audio " + channel + ' ' + slot + " \"ir-c\" 2"), Error);
        CHECK_THROWS_AS(song.run("inserts.bind-audio " + channel + ' ' + slot + " \"ir-a\" 9"), Error);
        song.run("inserts.bind-audio " + channel + ' ' + slot + " \"ir-b\" 0");
        song.session.undo(song.session.snapshot().revision);
        song.session.undo(song.session.snapshot().revision);
        CHECK(song.project() == *before);
        song.run("inserts.remove " + channel + ' ' + slot);
        CHECK_FALSE(uses_audio_asset(song.project(), {2}));
    }
    CHECK(song.render(song.project()) == dry);
    const auto gate = song.id("inserts.add " + song.track + " \"kj.gate\" 0");
    CHECK_THROWS_AS(song.run("inserts.bind-audio " + song.track + ' ' + gate + " \"ir-a\" 2"), Error);
}

TEST_CASE("Playback goes on without a missing response and an export names it", "[contract][convolver]") {
    Song song;
    const auto dry = song.render(song.project());
    const auto slot = song.id("inserts.add " + song.track + " \"kj.convolver\" 0");
    CHECK(song.render(song.project()) == dry);
    song.run("inserts.bind-audio " + song.track + ' ' + slot + " \"ir-a\" 2");
    auto lost = song.project();
    lost.assets[1].content.reset();
    const auto plan = prepare_playback(lost, rate, song.devices);
    REQUIRE(plan.effect_lanes.size() == 1);
    CHECK(plan.effect_lanes.front()->tail == 0);
    CHECK(plan.unavailable.empty());
    try {
        (void)song.render(lost);
        FAIL("The export was not refused");
    } catch (const Error& error) {
        CHECK(error.code == ErrorCode::missing);
        CHECK(std::string(error.what()).find("IR A in IR Loader on track \"Guitar\"") != std::string::npos);
    }
    lost.tracks.front().inserts.front().bypass = true;
    CHECK(song.render(lost) == dry);
}

TEST_CASE("A running loader takes another file, and keeps running", "[contract][convolver]") {
    Song song;
    const auto slot = song.id("inserts.add " + song.track + " \"kj.convolver\" 0");
    ui::DeviceHosting hosts;
    std::shared_ptr<const PlaybackPlan> plan;
    MixPlan mix;
    Project last{"", 120'000, 1, {}};
    const auto publish = [&](const Project& project) {
        if (plan) {
            hosts.settle(project, *plan, mix, song.devices);
            CHECK(same_effect_lanes(last, project, [&](std::uint64_t channel, SlotId id) { return hosts.settled(project, channel, id, *plan).value_or(false); }));
        }
        hosts.observe(project, song.devices);
        auto next = std::make_shared<const PlaybackPlan>(
            prepare_playback(project, rate, song.devices, {}, false, nullptr, hosts.prepare(project, plan ? &mix : nullptr, rate)));
        mix = prepare_mix(project, *next, true);
        plan = std::move(next);
        hosts.published(*plan, project, song.devices);
        last = project;
        return plan->effect_lanes.front();
    };
    const auto first = publish(song.project());
    song.run("inserts.bind-audio " + song.track + ' ' + slot + " \"ir-a\" 2");
    CHECK(publish(song.project()) == first);
    song.run("inserts.set-parameter " + song.track + ' ' + slot + " \"length\" \"f:80\"");
    CHECK(publish(song.project()) == first);
    // The same binding, with its file lost and restored.
    auto lost = song.project();
    lost.assets[1].content.reset();
    CHECK_FALSE(same_effect_lanes(song.project(), lost));
    CHECK(publish(lost) == first);
    CHECK(publish(song.project()) == first);
}

TEST_CASE("Agents read, plan, compare and combine the audio of an effect", "[contract][convolver]") {
    Song song;
    const auto base = song.session.snapshot().project;
    std::ostringstream discovery;
    write_device_description(discovery, song.devices, "kj.convolver", 0, 16, "");
    CHECK(discovery.str().find("\"audioBindings\":[{\"id\":\"ir-a\"") != std::string::npos);

    const auto plan = plan_project(*base, R"({"tracks":[{"name":"Guitar","inserts":[{"type":"kj.convolver","audio":{"ir-a":"Room"},"parameters":{"mix":40}}]}]})", song.devices);
    std::string records;
    for (const auto& step : plan.steps) records += step.record + '\n';
    CHECK(records.find("inserts.bind-audio") != std::string::npos);
    song.run(records.substr(0, records.size() - 1));
    const auto& insert = song.project().tracks.front().inserts.front();
    CHECK(bound_audio_asset(insert.state, "ir-a") == AudioAssetId{3});

    std::ostringstream routing;
    write_effect_state(routing, insert.state, true);
    CHECK(routing.str().find("\"audioBindings\":{\"ir-a\":\"3\"}") != std::string::npos);

    const auto combined = combine_projects(*base, *base, song.project(), {}, song.devices);
    CHECK(combined.conflicts.empty());
    CHECK(combined.unsupported.empty());
    // One side adds an effect with audio, then another branch clears it.
    const auto with = song.session.snapshot().project;
    song.run("inserts.bind-audio " + song.track + ' ' + std::to_string(insert.id.value) + " \"ir-a\" 0");
    const auto cleared = combine_projects(*with, *with, song.project(), {}, song.devices);
    REQUIRE(cleared.steps.size() == 1);
    CHECK(cleared.steps.front().operation == "inserts.bind-audio");
}

TEST_CASE("Queries describe a file and its frequency response", "[contract][convolver]") {
    Song song;
    const auto slot = song.id("inserts.add " + song.track + " \"kj.convolver\" 0");
    song.run("inserts.bind-audio " + song.track + ' ' + slot + " \"ir-a\" 3");
    const auto ask = [&](std::string_view operation, std::string_view arguments) {
        std::ostringstream out;
        write_device_query(out, song.project(), song.devices, std::stoull(song.track), std::stoull(slot), operation, arguments, {});
        return out.str();
    };
    const auto info = ask("ir-info", "slot=i:0");
    CHECK(info.find("\"loaded\":true") != std::string::npos);
    CHECK(info.find("\"channels\":2") != std::string::npos);
    CHECK(info.find("\"rate\":44100") != std::string::npos);
    CHECK(ask("ir-info", "slot=i:1").find("\"loaded\":false") != std::string::npos);
    CHECK(ask("response", "none").find("\"l1\":") != std::string::npos);
    CHECK_THROWS_AS(ask("response", "slot=i:1"), Error);

    // A single sample is flat, whatever Auto Level does.
    const auto state = state_with({});
    const File one(rate, 1, {.5f});
    const std::vector audio{one.as("ir-a")};
    const auto& response = loader().operations[1];
    const auto arguments = decode_operation_arguments(response, "none");
    for (const auto& level : run_query(loader(), response, {state, audio, arguments})) CHECK(std::get<double>(level.value) == Approx(0).margin(.01));
}
