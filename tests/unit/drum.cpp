// INST-004: the drum (ADR-088). Formulas, exact timing, equal output for every block split, samples and factory sounds.
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/native/drum.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <drum/engine.hpp>
#include <drum/sounds.hpp>
#include <drum/tuning.hpp>
#include <transport/DeviceHosting.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>
#include <set>
#include <sstream>

void begin_allocation_count() noexcept;
std::size_t end_allocation_count() noexcept;

namespace {
using namespace kj;
namespace drumming = kj::native::drumming;
using Par = drumming::Id;
using Catch::Approx;
constexpr unsigned rate = 48'000;
constexpr double turn = 2 * std::numbers::pi;

struct Setting { Par id; double value; };
drumming::Values with(std::initializer_list<Setting> settings) {
    drumming::Values values{};
    for (std::size_t i = 0; i < values.size(); ++i) values[i] = drumming::number(drumming::parameters[i].initial);
    for (const auto& [id, value] : settings) values[id] = value;
    return values;
}
DeviceState state_of(const drumming::Values& values) {
    auto state = make_application_devices().defaults("kj.drum");
    for (auto& entry : state.parameters) {
        const auto index = drumming::find_parameter(entry.id);
        entry.value = drumming::value_of(index, values[index]);
    }
    return state;
}
ProcessorEvent hit(unsigned offset, std::uint64_t token = 1, unsigned pitch = 60, unsigned velocity = 127) { return {offset, pitch, velocity, token, true}; }
ProcessorEvent end(unsigned offset, std::uint64_t token = 1) { return {offset, 60, 0, token, false}; }

struct Sample {
    std::shared_ptr<std::vector<float>> data = std::make_shared<std::vector<float>>();
    unsigned channels{1}, frequency{rate};
    ResolvedAudioAsset resolved() const { return {"sample", frequency, channels, *data, data}; }
};
Sample tone(double frequency, std::size_t frames) {
    Sample sample;
    for (std::size_t i = 0; i < frames; ++i) sample.data->push_back(static_cast<float>(.5 * std::sin(turn * frequency * static_cast<double>(i) / rate)));
    return sample;
}

struct Sound {
    std::vector<float> left, right;
    double peak() const { return std::abs(*std::ranges::max_element(left, {}, [](float x) { return std::abs(x); })); }
};
// Runs the device as the host does. Offsets count from the first frame.
Sound play(const drumming::Values& values, std::vector<ProcessorEvent> events, std::size_t frames, const Sample* sample = nullptr,
           std::vector<ProcessorParameter> points = {}, const std::function<std::size_t()>& block = [] { return std::size_t{512}; },
           std::uint64_t first = 0, unsigned output_rate = rate) {
    std::vector<ResolvedAudioAsset> audio;
    if (sample) audio.push_back(sample->resolved());
    const auto device = native::drum().create_processor(state_of(values), {output_rate, 512, 2, true, audio});
    device->prepare({});
    device->activate();
    Sound out{std::vector<float>(frames, 9.f), std::vector<float>(frames, 9.f)};
    std::vector<ProcessorEvent> due;
    std::vector<ProcessorParameter> moves;
    for (std::size_t begin = 0; begin < frames;) {
        const auto count = std::min(block(), frames - begin);
        due.clear();
        moves.clear();
        for (auto event : events)
            if (event.offset >= begin && event.offset < begin + count) { event.offset -= static_cast<unsigned>(begin); due.push_back(event); }
        for (auto point : points)
            if (point.offset >= begin && point.offset < begin + count) { point.offset -= static_cast<unsigned>(begin); moves.push_back(point); }
        ProcessorContext context{first + begin, {}, 120'000, 4, 4, false};
        context.parameters = moves;
        device->process(context, due, std::span(out.left).subspan(begin, count), std::span(out.right).subspan(begin, count));
        begin += count;
    }
    return out;
}
double energy(std::span<const float> sound) {
    double sum = 0;
    for (const double x : sound) sum += x * x;
    return sum / static_cast<double>(sound.size());
}
// The strength of one frequency.
double strength(std::span<const float> sound, double frequency) {
    double a = 0, b = 0, weight = 0;
    for (std::size_t i = 0; i < sound.size(); ++i) {
        const auto w = .5 - .5 * std::cos(turn * (static_cast<double>(i) + .5) / static_cast<double>(sound.size()));
        a += w * sound[i] * std::cos(turn * frequency * static_cast<double>(i) / rate);
        b += w * sound[i] * std::sin(turn * frequency * static_cast<double>(i) / rate);
        weight += w;
    }
    return 2 * std::hypot(a, b) / weight;
}
const auto flat = {Setting{Par::tone_click, 0}, Setting{Par::level, 0}, Setting{Par::tone_sweep, 0}};
drumming::Values plain(std::initializer_list<Setting> settings) {
    auto values = with(flat);
    for (const auto& [id, value] : settings) values[id] = value;
    return values;
}
} // namespace

TEST_CASE("The tone of the drum follows its formulas at every rate", "[unit][drum]") {
    for (const unsigned output : {44'100u, 48'000u, 192'000u}) {
        INFO(output);
        const auto sound = play(plain({{Par::tone_pitch, 110}, {Par::tone_sweep, 24}, {Par::tone_sweep_time, 80}, {Par::tone_decay, 300}}), {hit(0)}, output / 4,
                                nullptr, {}, [] { return std::size_t{512}; }, 0, output);
        double phase = 0, worst = 0;
        for (std::size_t i = 0; i < sound.left.size(); ++i) {
            const auto t = static_cast<double>(i) / output;
            const auto body = std::pow(10., -3 * t / .3) * std::sin(turn * phase);
            worst = std::max(worst, std::abs(body - sound.left[i]));
            phase += 110 * std::exp2(2 * std::pow(10., -3 * t / .08)) / output;
        }
        CHECK(worst < .002);
        CHECK((sound.left == sound.right));
    }
}

TEST_CASE("Metal, noise and sample fall by 60 dB in their decay time", "[unit][drum]") {
    const auto sample = tone(1'000, rate);
    const std::array decays{std::pair{Par::metal_level, Par::metal_decay}, std::pair{Par::noise_level, Par::noise_decay}, std::pair{Par::sample_level, Par::sample_decay}};
    for (const auto& [source, decay] : decays) {
        INFO(drumming::parameters[source].id);
        const auto sound = play(plain({{Par::tone_level, 0}, {source, 100}, {decay, 600}}), {hit(0)}, rate / 2, &sample);
        const std::span all(sound.left);
        const auto fallen = 10 * std::log10(energy(all.subspan(2'400, 9'600)) / energy(all.subspan(12'000, 9'600)));
        CHECK(fallen == Approx(60. * 9'600 / rate / .6).margin(.6));
    }
}

TEST_CASE("Drum hits start on their exact frame, and cuts do not click", "[unit][drum]") {
    for (const unsigned at : {0u, 1u, 17u, 1'023u}) {
        const auto sound = play(with({{Par::tone_click, 100}}), {hit(at)}, 2'048);
        CHECK(std::ranges::all_of(std::span(sound.left).first(at + 1), [](float x) { return x == 0; })); // A sine starts at zero.
        CHECK(sound.left[at + 1] != 0.f);
    }
    // A roll of a loud 40 Hz kick: no step may be larger than the steepest sine by more than the 5 ms fade adds.
    const auto kick = plain({{Par::tone_pitch, 40}, {Par::tone_decay, 2'000}});
    std::vector<ProcessorEvent> roll;
    for (unsigned i = 0; i < 40; ++i) roll.push_back(hit(i * 947, i + 1));
    for (const double overlap : {0., 1.}) {
        auto values = kick;
        values[Par::overlap] = overlap;
        const auto sound = play(values, roll, 48'000);
        double step = 0;
        for (std::size_t i = 1; i < sound.left.size(); ++i) step = std::max(step, std::abs(static_cast<double>(sound.left[i]) - sound.left[i - 1]));
        CHECK(step < (overlap ? 9 : 2) * (turn * 40 / rate) + (overlap ? 2 : 1) / 240.);
    }
    // Notes of one chord do not cut each other.
    const auto one = play(kick, {hit(0)}, 4'800), two = play(kick, {hit(0), hit(0, 2)}, 4'800);
    CHECK(two.peak() == Approx(2 * one.peak()).epsilon(1e-6));
}

TEST_CASE("A gated drum plays closed and open hats from note lengths", "[unit][drum]") {
    const auto hat = plain({{Par::tone_level, 0}, {Par::metal_level, 100}, {Par::metal_decay, 600}, {Par::release, 30}, {Par::play, 1}});
    const auto closed = play(hat, {hit(0), end(960)}, rate / 2), open = play(hat, {hit(0), end(14'400)}, rate / 2);
    CHECK(energy(std::span(closed.left).subspan(4'800, 4'800)) < 1e-6 * energy(std::span(open.left).subspan(4'800, 4'800)));
    CHECK(std::ranges::all_of(std::span(closed.left).subspan(4'800), [](float x) { return std::abs(x) < 1e-3f; }));
    auto once = hat;
    once[Par::play] = 0;
    CHECK((play(once, {hit(0), end(960)}, rate / 2).left == play(once, {hit(0)}, rate / 2).left));
}

TEST_CASE("Every block split of the drum gives the same bytes", "[unit][drum]") {
    auto sample = tone(700, 30'000);
    sample.channels = 2;
    sample.frequency = 44'100;
    auto values = with({{Par::tone_second, 60}, {Par::noise_level, 70}, {Par::noise_bursts, 4}, {Par::metal_level, 60}, {Par::sample_level, 80}, {Par::sample_pitch, 7},
                        {Par::vary, 100}, {Par::velocity_tone, 60}, {Par::drive, 12}, {Par::low_cut, 60}, {Par::high_cut, 9'000}, {Par::follow_keyboard, 1}, {Par::overlap, 1}});
    std::vector<ProcessorEvent> events;
    std::vector<ProcessorParameter> points;
    for (unsigned i = 0; i < 12; ++i) {
        events.push_back(hit(i * 1'777 + 5, i + 1, 55 + i, 40 + i * 7));
        events.push_back(end(i * 1'777 + 900, i + 1));
    }
    events.push_back({6'000, 0, 12'000, 0, false, ProcessorEventKind::pitch_bend});
    events.push_back({9'000, 7, 80, 0, false, ProcessorEventKind::controller});
    std::ranges::stable_sort(events, {}, &ProcessorEvent::offset);
    for (unsigned at = 0; at < 24'000; at += 32)
        points.push_back({at, static_cast<unsigned>(Par::tone_pitch), 60 + at / 200.});
    const auto whole = play(values, events, 24'000, &sample, points);
    CHECK((whole.left != whole.right));
    std::mt19937 random(7);
    CHECK((play(values, events, 24'000, &sample, points, [&] { return std::size_t{1} + random() % 512; }).left == whole.left));
    CHECK((play(values, events, 24'000, &sample, points, [] { return std::size_t{1}; }).right == whole.right));
    // The seed is the place in the song, so equal hits at other places differ when Vary is up, and only then.
    const auto still = plain({{Par::vary, 0}});
    CHECK((play(still, {hit(0)}, 4'800).left == play(still, {hit(0)}, 4'800, nullptr, {}, [] { return std::size_t{512}; }, 48'000).left));
    const auto varied = plain({{Par::vary, 100}});
    CHECK((play(varied, {hit(0)}, 4'800).left != play(varied, {hit(0)}, 4'800, nullptr, {}, [] { return std::size_t{512}; }, 48'000).left));
}

TEST_CASE("The drum reads a sample unchanged at its own speed, and cleanly at others", "[unit][drum]") {
    Sample noise;
    std::mt19937 random(3);
    for (int i = 0; i < 4'000; ++i) noise.data->push_back(static_cast<float>(std::uniform_real_distribution(-.5, .5)(random)));
    const auto as_it_is = plain({{Par::tone_level, 0}, {Par::sample_level, 100}, {Par::sample_start, 25}, {Par::sample_end, 75}});
    const auto sound = play(as_it_is, {hit(0)}, 4'000, &noise);
    double worst = 0;
    for (std::size_t i = 0; i < 1'900; ++i) worst = std::max<double>(worst, std::abs(sound.left[i] - (*noise.data)[1'000 + i]));
    CHECK(worst < 1e-6);
    CHECK(std::ranges::all_of(std::span(sound.left).subspan(2'000), [](float x) { return x == 0; }));
    auto backwards = as_it_is;
    backwards[Par::sample_reverse] = 1;
    CHECK(play(backwards, {hit(0)}, 4'000, &noise).left.front() == Approx((*noise.data)[2'999]).margin(1e-6));

    // Pitched up by an octave and a half, 9 kHz leaves the audible band and must not fold back. 3 kHz moves to 8.5 kHz.
    const auto up = plain({{Par::tone_level, 0}, {Par::sample_level, 100}, {Par::sample_pitch, 18}});
    const auto kept = tone(3'000, 200'000), gone = tone(9'000, 200'000);
    const auto heard = play(up, {hit(0)}, 48'000, &kept), silent = play(up, {hit(0)}, 48'000, &gone);
    CHECK(strength(std::span(heard.left).subspan(4'800, 38'400), 3'000 * std::exp2(1.5)) == Approx(.5).epsilon(.01));
    CHECK(10 * std::log10(energy(std::span(silent.left).subspan(4'800, 38'400)) / .125) < -60);
}

TEST_CASE("The metal of the drum has no folded harmonics", "[unit][drum]") {
    // At +36 semitones the square at 6,400 Hz has its fifth harmonic at 32 kHz, which a plain square folds to 16 kHz.
    const auto metal = plain({{Par::tone_level, 0}, {Par::metal_level, 100}, {Par::metal_pitch, 36}, {Par::metal_decay, 8'000}, {Par::metal_cutoff, 500}});
    const auto sound = play(metal, {hit(0)}, rate);
    const auto steady = std::span(sound.left).subspan(4'800, 38'400);
    CHECK(20 * std::log10(strength(steady, 16'000) / strength(steady, 6'400)) < -60);
}

TEST_CASE("The running drum takes every parameter live without allocating", "[unit][drum]") {
    const auto sample = tone(300, rate);
    const std::array audio{sample.resolved()};
    const auto device = native::drum().create_processor(state_of(with({})), {rate, 512, 2, false, audio});
    device->prepare({});
    CHECK(device->activate().tail == rate); // Never less than a second.
    for (const auto& parameter : drumming::parameters) {
        INFO(parameter.id);
        const auto index = drumming::find_parameter(parameter.id);
        CHECK(device->deliver(parameter.id, drumming::value_of(index, parameter.maximum)));
        CHECK_FALSE(device->deliver(parameter.id, std::string_view(parameter.id) == "play" ? ParameterValue{true} : ParameterValue{std::int32_t{-1'000}}));
    }
    CHECK_FALSE(device->deliver("missing", 1.0));
    auto values = with({});
    for (std::size_t i = 0; i < values.size(); ++i) values[i] = drumming::parameters[i].maximum;
    CHECK(device->capture() == state_of(values));
    std::array<float, 512> left{}, right{};
    std::vector<ProcessorEvent> events;
    for (unsigned i = 0; i < 64; ++i) events.push_back(hit(i * 8, i + 1, i));
    ProcessorContext context{0, {}, 120'000, 4, 4, false};
    begin_allocation_count();
    for (int i = 0; i < 20; ++i) {
        device->process(context, i % 4 ? std::span<const ProcessorEvent>{} : events, left, right);
        context.frame += 512;
    }
    CHECK(end_allocation_count() == 0);
    CHECK(std::ranges::all_of(left, [](float x) { return std::isfinite(x); }));
    // A knob that jumps from silence to full does not click.
    const auto quiet = native::drum().create_processor(state_of(plain({{Par::tone_pitch, 40}, {Par::tone_decay, 8'000}, {Par::level, -60}})), {rate, 512, 2, false});
    quiet->prepare({});
    quiet->activate();
    context.frame = 0;
    const std::array start{hit(0)};
    quiet->process(context, start, left, right);
    CHECK(std::ranges::all_of(left, [](float x) { return x == 0; }));
    CHECK(quiet->deliver("level", 0.0));
    context.frame = 512;
    quiet->process(context, {}, left, right);
    for (std::size_t i = 1; i < left.size(); ++i) CHECK(std::abs(left[i] - left[i - 1]) < .03f);
}

TEST_CASE("Drum factory sounds are complete and distinct", "[unit][drum]") {
    const auto devices = make_application_devices();
    std::set<std::string_view> names;
    REQUIRE(drumming::families().size() == 8);
    for (const auto& family : drumming::families()) {
        CHECK(family.sounds.size() == 8);
        for (const auto& sound : family.sounds) {
            INFO(sound.name);
            CHECK(names.insert(sound.name).second);
            std::set<std::size_t> used;
            for (const auto& setting : sound.settings) CHECK(used.insert(setting.id).second);
            const auto state = drumming::with_sound(devices.defaults("kj.drum"), sound);
            CHECK_NOTHROW(devices.effective(state));
            const auto values = drumming::values_of(state);
            const auto root = static_cast<unsigned>(values[Par::root]);
            const auto played = play(values, {hit(0, 1, root)}, rate);
            const auto peak = 20 * std::log10(played.peak());
            CHECK(peak < -3); // At full velocity. factory_levels.cpp measures the loudness.
        }
    }
}

namespace {
struct Song {
    DeviceCatalog devices = make_application_devices();
    Session session{Project{"Drums", 120'000, 1, {}}, devices};
    AudioAssetId asset{};
    explicit Song(const Sample& sample) {
        const Command admit[]{AdmitAudioAsset{"Tone", AssetMedia::create(sample.frequency, sample.channels, *sample.data)}};
        asset = session.commit(0, admit).created_assets.front();
        edit("tracks.add \"Kick\"\nsources.add \"Beat\" 3840\n");
        edit("devices.assign-instrument 1 \"kj.drum\"\nsources.add-note 1 0 240 60 127\nsources.add-note 1 1920 240 60 90\nclips.place-source 1 1 \"Beat\" 0\n");
    }
    const Project& edit(const std::string& lines) {
        std::istringstream in("KJ-EDIT 1\n" + lines);
        session.commit(session.snapshot().revision, read_batch(in));
        return project();
    }
    const Project& project() const { return *session.snapshot().project; }
    std::vector<std::int16_t> render() const { return render_production_signal(project(), {rate, std::nullopt, true, nullptr}, devices).audio.stereo; }
};
} // namespace

TEST_CASE("A drum plays its bound sample through public operations", "[contract][drum]") {
    Song song(tone(440, 24'000));
    const auto synthetic = song.render();
    CHECK(synthetic == song.render());
    song.edit("devices.bind-audio 1 \"sample\" 1\n");
    CHECK(song.render() == synthetic); // At level zero.
    song.edit("devices.set-parameter 1 \"sample-level\" \"f:80\"\n");
    const auto hybrid = song.render();
    CHECK(hybrid != synthetic);

    const auto& provider = *song.devices.resolve(song.project().tracks.front().instrument);
    const auto& state = song.project().tracks.front().instrument;
    const auto audio = resolve_device_audio(song.project(), provider, state);
    const auto found = provider.operations[1].query({state, audio, {}});
    CHECK(std::get<std::int32_t>(found[0].value) == 69);
    CHECK(std::get<double>(found[2].value) == Approx(440).epsilon(.01));

    // A factory sound keeps the sample, silent.
    song.edit("devices.invoke 1 \"load-sound\" \"sound=i:403\"\n");
    const auto& loaded = song.project().tracks.front().instrument;
    CHECK(loaded.audio_bindings.size() == 1);
    CHECK(drumming::values_of(loaded)[Par::sample_level] == 0);
    CHECK(drumming::values_of(loaded)[Par::drive] > 10);
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.render() == hybrid);

    // Without its audio the drum still plays what it makes itself, and the plan and exports name the problem.
    auto lost = song.project();
    lost.assets.front().content.reset();
    const auto plan = prepare_playback(lost, rate, song.devices);
    CHECK(plan.unavailable == std::vector<TrackId>{{1}});
    REQUIRE(plan.processors.size() == 1);
    CHECK_THROWS_AS(render_production_signal(lost, {rate, std::nullopt, true, nullptr}, song.devices), Error);
}

TEST_CASE("Tune to Key moves a clear tone to the nearest root or fifth in one step", "[contract][drum]") {
    Song song(tone(440, 24'000));
    const auto query = [&](int key) {
        const auto state = song.devices.effective(song.project().tracks.front().instrument);
        const std::array arguments{DeviceParameter{"key", std::int32_t{key}}};
        return song.devices.find("kj.drum")->operations[3].query({state, {}, arguments});
    };
    song.edit("devices.invoke 1 \"load-sound\" \"sound=i:200\"\n"); // House Kick at 51.9 Hz
    const auto before = song.project();
    const auto found = query(6);
    CHECK(std::get<std::int32_t>(found[0].value) == 30); // F#1
    CHECK(std::get<std::int32_t>(found[1].value) == 0);
    CHECK(std::get<double>(found[2].value) == Approx(46.25).margin(.01));
    CHECK(std::get<double>(found[3].value) == Approx(-199.7).margin(.2));

    song.edit("devices.invoke 1 \"tune-to-key\" \"key=i:6\"\n");
    auto expected = drumming::values_of(before.tracks.front().instrument);
    expected[Par::tone_pitch] = std::get<double>(found[2].value);
    CHECK(drumming::values_of(song.project().tracks.front().instrument) == expected); // Nothing else moves.
    CHECK(std::get<double>(query(6)[3].value) == Approx(0).margin(1e-9));
    song.session.undo(song.session.snapshot().revision);
    CHECK(song.project().tracks.front().instrument == before.tracks.front().instrument);

    // In C the fifth G1 is nearer than C1 or C2.
    const auto in_c = query(0);
    CHECK(std::get<std::int32_t>(in_c[0].value) == 31);
    CHECK(std::get<std::int32_t>(in_c[1].value) == 1);
    CHECK(std::get<double>(in_c[3].value) == Approx(-99.7).margin(.2));

    // Every factory kick has a tone. Hats, claps and a sweep that never settles have none, and nothing changes.
    for (const auto sound : {0, 1, 100, 200, 201, 300, 400, 401, 402, 500, 600, 702})
        CHECK(drumming::tuning_for(drumming::values_of(drumming::with_sound(song.devices.defaults("kj.drum"),
            drumming::families()[static_cast<std::size_t>(sound / 100)].sounds[static_cast<std::size_t>(sound % 100)])), 0));
    for (const auto sound : {3, 5, 106, 204, 507}) {
        INFO(sound);
        song.edit("devices.invoke 1 \"load-sound\" \"sound=i:" + std::to_string(sound) + "\"\n");
        const auto revision = song.session.snapshot().revision;
        CHECK_THROWS_AS(song.edit("devices.invoke 1 \"tune-to-key\" \"key=i:6\"\n"), Error);
        CHECK(song.session.snapshot().revision == revision);
    }
}

TEST_CASE("A running drum adopts edits, and a changed sample starts a new one", "[contract][drum]") {
    Song song(tone(440, 24'000));
    song.edit("devices.bind-audio 1 \"sample\" 1\ndevices.set-parameter 1 \"sample-level\" \"f:80\"\n");
    ui::DeviceHosting hosts;
    std::shared_ptr<const PlaybackPlan> plan;
    MixPlan mix;
    const auto publish = [&](const Project& project) {
        if (plan) hosts.settle(project, *plan, mix, song.devices);
        hosts.observe(project, song.devices);
        auto next = std::make_shared<const PlaybackPlan>(
            prepare_playback(project, rate, song.devices, {}, false, nullptr, hosts.prepare(project, plan ? &mix : nullptr, rate)));
        mix = prepare_mix(project, *next, true);
        plan = std::move(next);
        hosts.published(*plan, project, song.devices);
        return plan->processors.front().lane;
    };
    const auto first = publish(song.project());
    CHECK(publish(song.edit("devices.set-parameter 1 \"tone-pitch\" \"f:60\"\n")) == first);
    CHECK(publish(song.edit("devices.set-parameter 1 \"play\" \"i:1\"\n")) == first);
    auto replaced = song.project();
    replaced.assets.front().content = AssetMedia::create(rate, 1, std::vector<float>(100, .1f));
    replaced.assets.front().metadata = replaced.assets.front().content->metadata();
    const auto second = publish(replaced);
    CHECK(second != first);
    CHECK(publish(song.edit("devices.bind-audio 1 \"sample\" 0\n")) != second);
}
