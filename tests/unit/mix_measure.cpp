// Hidden ENGINE-001 phase 2 measurement harness. Run with `kj-tests "[.mix-measure]" -s`.
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/mix_graph.hpp>
#include <kj/mix_pool.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>

#include "../../modules/audio/production_render.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace kj;
namespace fs = std::filesystem;

struct Ids {
    std::uint64_t next{1};
    std::uint64_t get() { return next++; }
};

Project make_poly_project(const DeviceCatalog& devices, int tracks, int voices, int ticks, int inserts,
                          const char* insert_a = "kj.drive", const char* insert_b = "kj.filter",
                          const char* instrument = "kj.poly-synth") {
    Ids ids;
    Project project{"Measure", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "Chord";
    source.length = Tick{ticks};
    for (int pitch = 0; pitch < voices; ++pitch) {
        Note note;
        note.id = NoteId{ids.get()};
        note.data = {Tick{0}, Tick{ticks}, 36u + static_cast<unsigned>((pitch * 5) % 48), 100};
        source.notes.push_back(note);
    }
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{ids.get()};
        track.name = "Track " + std::to_string(i + 1);
        track.instrument = devices.defaults(instrument);
        if (std::string_view(instrument) == "kj.wave-synth") {
            for (auto& parameter : track.instrument.parameters) {
                if (parameter.id == "osc2-on" || parameter.id == "osc3-on") parameter.value = true;
                if (parameter.id == "osc1-unison" || parameter.id == "osc2-unison" || parameter.id == "osc3-unison")
                    parameter.value = std::int32_t{6};
                if (parameter.id == "filter-type") parameter.value = std::int32_t{2};
            }
        }
        track.clips.push_back(MidiClip{ClipId{ids.get()}, "Clip", {0}, Tick{ticks}, {1}});
        for (int s = 0; s < inserts; ++s) {
            Insert insert;
            insert.id = SlotId{ids.get()};
            insert.type = (s % 2 == 0) ? insert_a : insert_b;
            if (insert.type == "kj.drive") insert.value = 600;
            else insert.state = devices.effect_defaults(insert.type);
            track.inserts.push_back(std::move(insert));
        }
        project.tracks.push_back(std::move(track));
    }
    project.next_id = ids.next;
    validate(project);
    return project;
}

Project make_heavy_convolver(const DeviceCatalog& devices, int tracks, int voices, int ticks, int ir_frames, int extras = 3) {
    auto project = make_poly_project(devices, tracks, voices, ticks, 0, "kj.drive", "kj.filter", "kj.wave-synth");
    std::vector<float> samples(static_cast<std::size_t>(ir_frames));
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const float fade = 1.0f - static_cast<float>(i) / static_cast<float>(samples.size());
        samples[i] = fade * 0.2f * std::sin(0.01f * static_cast<float>(i)) * ((i % 7) == 0 ? 1.0f : 0.35f);
    }
    auto content = AssetMedia::create(48'000, 1, samples);
    AudioAsset asset;
    asset.id = AudioAssetId{1};
    asset.name = "IR";
    asset.metadata = content->metadata();
    asset.content = content;
    asset.issue = AssetAvailability::available;
    project.assets.push_back(std::move(asset));
    project.next_asset_id = 2;
    auto next = project.next_id;
    for (auto& track : project.tracks) {
        Insert convolver;
        convolver.id = SlotId{next++};
        convolver.type = "kj.convolver";
        convolver.state = devices.effect_defaults("kj.convolver");
        convolver.state.audio_bindings.push_back({"ir-a", AudioAssetId{1}});
        track.inserts.push_back(std::move(convolver));
        const std::array<const char*, 3> extra_types{"kj.multiband", "kj.eq", "kj.compressor"};
        for (int extra_index = 0; extra_index < extras; ++extra_index) {
            Insert extra;
            extra.id = SlotId{next++};
            extra.type = extra_types[static_cast<std::size_t>(extra_index % extra_types.size())];
            extra.state = devices.effect_defaults(extra.type);
            track.inserts.push_back(std::move(extra));
        }
    }
    project.next_id = next;
    validate(project);
    return project;
}

Project make_uneven_project(const DeviceCatalog& devices, int light_tracks, int ticks) {
    Ids ids;
    Project project{"Uneven", 120'000, 1, {}};
    MidiSource heavy_source;
    heavy_source.id = SourceId{1};
    heavy_source.name = "Heavy chord";
    heavy_source.length = Tick{ticks};
    for (int pitch = 0; pitch < 8; ++pitch) {
        Note note;
        note.id = NoteId{ids.get()};
        note.data = {Tick{0}, Tick{ticks}, 36u + static_cast<unsigned>(pitch * 4), 100};
        heavy_source.notes.push_back(note);
    }
    MidiSource light_source;
    light_source.id = SourceId{2};
    light_source.name = "Light";
    light_source.length = Tick{ticks};
    {
        Note note;
        note.id = NoteId{ids.get()};
        note.data = {Tick{0}, Tick{ticks}, 60, 80};
        light_source.notes.push_back(note);
    }
    project.sources = {heavy_source, light_source};
    project.next_source_id = 3;
    for (int i = 0; i < light_tracks + 1; ++i) {
        Track track;
        track.id = TrackId{ids.get()};
        track.name = i == 0 ? "Very heavy" : "Light " + std::to_string(i);
        track.instrument = devices.defaults(i == 0 ? "kj.wave-synth" : "kj.reference-sine");
        track.clips.push_back(MidiClip{ClipId{ids.get()}, "Clip", {0}, Tick{ticks}, {i == 0 ? 1u : 2u}});
        if (i == 0) {
            for (const char* type : {"kj.eq", "kj.multiband", "kj.compressor"}) {
                Insert insert;
                insert.id = SlotId{ids.get()};
                insert.type = type;
                insert.state = devices.effect_defaults(type);
                track.inserts.push_back(std::move(insert));
            }
        }
        project.tracks.push_back(std::move(track));
    }
    project.next_id = ids.next;
    validate(project);
    return project;
}

Project make_routed_project(const DeviceCatalog& devices) {
    auto project = make_poly_project(devices, 8, 4, 1920, 2, "kj.eq", "kj.multiband");
    auto next = project.next_id;
    Group bus{GroupId{next++}, "Bus", 0, {}, {}, false};
    Insert group_effect;
    group_effect.id = SlotId{next++};
    group_effect.type = "kj.compressor";
    group_effect.state = devices.effect_defaults("kj.compressor");
    bus.inserts.push_back(std::move(group_effect));
    project.groups.push_back(std::move(bus));
    project.tracks[0].output = GroupId{project.groups.front().id.value};
    // Nested folder: 3 plays through 2 plays through 1.
    project.tracks[1].parent = project.tracks[0].id;
    project.tracks[1].output = GroupId{project.tracks[0].id.value};
    project.tracks[2].parent = project.tracks[1].id;
    project.tracks[2].output = GroupId{project.tracks[1].id.value};
    // Sends from two tracks to the bus.
    project.tracks[3].sends.push_back(Send{SendId{next++}, project.groups.front().id, -600, false, true});
    project.tracks[4].sends.push_back(Send{SendId{next++}, project.groups.front().id, -900, true, true});
    // Sidechain: track 6 keys track 5's compressor.
    Insert keyed;
    keyed.id = SlotId{next++};
    keyed.type = "kj.compressor";
    keyed.state = devices.effect_defaults("kj.compressor");
    keyed.key = {project.tracks[5].id.value, true};
    project.tracks[4].inserts.push_back(std::move(keyed));
    project.next_id = next;
    validate(project);
    return project;
}

Project make_light_project(const DeviceCatalog& devices, int tracks, int ticks, bool idle) {
    Ids ids;
    Project project{"Light", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "Note";
    source.length = Tick{ticks};
    if (!idle) {
        Note note;
        note.id = NoteId{ids.get()};
        note.data = {Tick{0}, Tick{ticks}, 60, 80};
        source.notes.push_back(note);
    }
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{ids.get()};
        track.name = "Track " + std::to_string(i + 1);
        track.instrument = devices.defaults(idle ? "kj.reference-sine" : "kj.poly-synth");
        track.clips.push_back(MidiClip{ClipId{ids.get()}, "Clip", {0}, Tick{ticks}, {1}});
        project.tracks.push_back(std::move(track));
    }
    project.next_id = ids.next;
    validate(project);
    return project;
}

// Emulates an isolated plug-in whose audio thread waits for a child process instead of computing.
class WaitingProcessor final : public RetainedProcessor {
public:
    explicit WaitingProcessor(unsigned microseconds) : wait(microseconds) {}
    ProcessorTiming activate() override { return {0, 0}; }
    void reset() noexcept override {}
    void clear() override {}
    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        std::this_thread::sleep_for(std::chrono::microseconds(wait));
        for (std::size_t i = 0; i < left.size(); ++i) {
            left[i] = 0.01f;
            right[i] = 0.01f;
        }
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return {}; }
private:
    unsigned wait{};
};

std::shared_ptr<const InstrumentProvider> waiting_provider(unsigned microseconds) {
    auto provider = std::make_shared<InstrumentProvider>();
    provider->id = "test.waiting";
    provider->name = "Waiting plug-in";
    provider->schema = 1;
    provider->post_note_seconds = 1;
    provider->isolated_processing = true;
    provider->create_processor = [microseconds](const DeviceState&, ProcessorSetup) {
        return std::make_unique<WaitingProcessor>(microseconds);
    };
    return provider;
}

Project make_waiting_project(int tracks, int ticks) {
    Ids ids;
    Project project{"Waiting", 120'000, 1, {}};
    MidiSource source;
    source.id = SourceId{1};
    source.name = "Note";
    source.length = Tick{ticks};
    for (int pitch = 0; pitch < 4; ++pitch) {
        Note note;
        note.id = NoteId{ids.get()};
        note.data = {Tick{0}, Tick{ticks}, 48u + static_cast<unsigned>(pitch * 4), 100};
        source.notes.push_back(note);
    }
    project.sources.push_back(std::move(source));
    project.next_source_id = 2;
    for (int i = 0; i < tracks; ++i) {
        Track track;
        track.id = TrackId{ids.get()};
        track.name = "Wait " + std::to_string(i + 1);
        track.instrument = DeviceState{"test.waiting", 1};
        track.clips.push_back(MidiClip{ClipId{ids.get()}, "Clip", {0}, Tick{ticks}, {1}});
        project.tracks.push_back(std::move(track));
    }
    project.next_id = ids.next;
    validate(project);
    return project;
}

template<class T>
T quantile(std::vector<T> values, double q) {
    if (values.empty()) return {};
    std::ranges::sort(values);
    const auto raw = static_cast<std::size_t>(std::ceil(q * static_cast<double>(values.size())));
    return values[std::clamp<std::size_t>(raw ? raw - 1 : 0, 0, values.size() - 1)];
}

struct Pass {
    std::vector<std::uint64_t> durations{};
    std::uint64_t wall{};
    std::uint64_t deadline_fallbacks{};
    std::uint64_t late{};
};

Pass run_pass(const Project& project, const DeviceCatalog& devices, unsigned block, unsigned workers,
              bool scheduled, bool use_deadline) {
    const auto config = RenderConfig{48'000, {}, true};
    auto render = prepare_production_render(project, config, devices, true, {});
    std::unique_ptr<MixPool> pool;
    if (scheduled) {
        prepare_mix_workers(render.mix, workers);
        MixPoolOptions options;
        options.workers = workers;
        options.active_spin = std::chrono::microseconds(250);
        options.realtime_priority = true;
        pool = std::make_unique<MixPool>(options);
    }
    MixScratch scratch;
    std::array<float, playback_block> left{}, right{};
    const auto start = render.start + render.mix.latency, end = render.end + render.mix.latency;
    const auto retained = !render.plan.processors.empty() || !render.plan.effect_lanes.empty();
    if (render.mix.compensation) render.mix.compensation->reset();
    const auto period = std::chrono::nanoseconds(std::uint64_t{block} * 1'000'000'000 / 48'000);
    Pass result;
    const auto wall_start = std::chrono::steady_clock::now();
    for (auto at = retained ? render.warm_start : start; at < end;) {
        const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(block, end - at));
        std::chrono::steady_clock::time_point deadline{};
        if (use_deadline)
            deadline = std::chrono::steady_clock::now() + std::chrono::duration_cast<std::chrono::steady_clock::duration>(period * 3 / 4);
        scratch.deadline = deadline;
        const auto block_start = std::chrono::steady_clock::now();
        const bool valid = mix_stereo(render.plan, render.mix, at, std::span(left).first(frames),
                           std::span(right).first(frames), scratch, {}, {}, nullptr, pool.get());
        const auto spent = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - block_start).count());
        result.durations.push_back(spent);
        if (!valid) FAIL("mix_stereo reported a timing change");
        if (use_deadline && spent > static_cast<std::uint64_t>(period.count())) ++result.late;
        at += frames;
    }
    result.wall = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wall_start).count());
    if (pool) result.deadline_fallbacks = pool->stats().deadlineFallbacks;
    return result;
}

// Device callback of 480 frames is 256 + 224 mix blocks in the transport.
Pass run_pair_pass(const Project& project, const DeviceCatalog& devices, unsigned workers, bool scheduled) {
    const auto config = RenderConfig{48'000, {}, true};
    auto render = prepare_production_render(project, config, devices, true, {});
    std::unique_ptr<MixPool> pool;
    if (scheduled) {
        prepare_mix_workers(render.mix, workers);
        MixPoolOptions options;
        options.workers = workers;
        options.active_spin = std::chrono::microseconds(250);
        options.realtime_priority = true;
        pool = std::make_unique<MixPool>(options);
    }
    MixScratch scratch;
    std::array<float, playback_block> left{}, right{};
    const auto start = render.start + render.mix.latency, end = render.end + render.mix.latency;
    const auto retained = !render.plan.processors.empty() || !render.plan.effect_lanes.empty();
    if (render.mix.compensation) render.mix.compensation->reset();
    const auto period = std::chrono::nanoseconds(std::uint64_t{480} * 1'000'000'000 / 48'000);
    const auto deadline_offset = std::chrono::duration_cast<std::chrono::steady_clock::duration>(period * 3 / 4);
    Pass result;
    const auto wall_start = std::chrono::steady_clock::now();
    for (auto at = retained ? render.warm_start : start; at < end;) {
        const auto callback_start = std::chrono::steady_clock::now();
        auto deadline = callback_start + deadline_offset;
        for (const std::size_t request : {std::size_t{256}, std::size_t{224}}) {
            if (at >= end) break;
            const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(request, end - at));
            scratch.deadline = deadline;
            const bool valid = mix_stereo(render.plan, render.mix, at, std::span(left).first(frames),
                               std::span(right).first(frames), scratch, {}, {}, nullptr, pool.get());
            if (!valid) FAIL("mix_stereo reported a timing change");
            at += frames;
        }
        const auto spent = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - callback_start).count());
        result.durations.push_back(spent);
        if (spent > static_cast<std::uint64_t>(period.count())) ++result.late;
    }
    result.wall = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wall_start).count());
    if (pool) result.deadline_fallbacks = pool->stats().deadlineFallbacks;
    return result;
}

void measure_row(const std::string& name, const Project& project, const DeviceCatalog& devices, unsigned block,
                 unsigned workers) {
    Pass serial, scheduled;
    if (block == 480) {
        serial = run_pair_pass(project, devices, workers, false);
        scheduled = run_pair_pass(project, devices, workers, true);
    } else {
        serial = run_pass(project, devices, block, workers, false, false);
        scheduled = run_pass(project, devices, block, workers, true, true);
    }
    const auto config = RenderConfig{48'000, {}, true};
    const auto probe = prepare_production_render(project, config, devices, true, {});
    const auto work = probe.mix.schedule_work;
    const auto bench = benchmark_mix(project, config, devices, false, {}, 1, 256);
    const auto theoretical = bench.theoretical_speedup;
    const auto real = static_cast<double>(serial.wall) / static_cast<double>(std::max<std::uint64_t>(1, scheduled.wall));
    const auto period_ns = std::uint64_t{block} * 1'000'000'000 / 48'000;
    const auto sp50 = quantile(serial.durations, 0.50), sp99 = quantile(serial.durations, 0.99);
    const auto p50 = quantile(scheduled.durations, 0.50), p99 = quantile(scheduled.durations, 0.99);
    const auto pmax = *std::ranges::max_element(scheduled.durations);
    const auto sp_tracks = project.tracks.size();
    std::printf("MEASURE %s tracks=%zu workers=%u block=%u work=%llu serialP50=%.1f serialP99=%.1f "
                "serialP99Period=%.2f p50=%.1f p99=%.1f max=%.1f late=%llu fallbacks=%llu "
                "theoretical=%.2f real=%.2f ratio=%.3f\n",
                name.c_str(), sp_tracks, workers, block, static_cast<unsigned long long>(work),
                static_cast<double>(sp50) / 1e3, static_cast<double>(sp99) / 1e3,
                static_cast<double>(sp99) / static_cast<double>(period_ns),
                static_cast<double>(p50) / 1e3, static_cast<double>(p99) / 1e3,
                static_cast<double>(pmax) / 1e3,
                static_cast<unsigned long long>(scheduled.late),
                static_cast<unsigned long long>(scheduled.deadline_fallbacks),
                theoretical, real, serial.wall ? static_cast<double>(scheduled.wall) / static_cast<double>(serial.wall) : 0.0);
    std::fflush(stdout);
}

} // namespace

TEST_CASE("Realistic multicore measurements at 48 kHz", "[.mix-measure]") {
    const auto devices = make_application_devices();
    const unsigned workers = std::clamp(std::thread::hardware_concurrency() / 2u, 1u, 8u);
    const auto fixture = [&](const char* name) {
        const fs::path dir = fs::path(KJ_FIXTURES_DIR);
        if (std::string(name) == "after-hours") return load_project(dir / "after-hours" / "after-hours.kj");
        if (std::string(name) == "yard-signal") return load_project(dir / "yard-signal" / "yard-signal.kj");
        return load_project(dir / (std::string(name) + ".kj"));
    };
    const std::array<const char*, 6> names{"evening-desktop", "after-hours", "yard-signal", "harbor-signals",
                                           "lantern-crossing", "copper-coast"};
    for (const auto* name : names) {
        const auto project = fixture(name);
        for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row(name, project, devices, block, workers);
    }
    const auto heavy = make_heavy_convolver(devices, 32, 2, 1920, 19200, 1);
    for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("heavy32conv", heavy, devices, block, workers);
    const auto uneven = make_uneven_project(devices, 15, 1920);
    for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("uneven", uneven, devices, block, workers);
    const auto routed = make_routed_project(devices);
    for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("routed", routed, devices, block, workers);
    auto waiting_devices = devices;
    waiting_devices.admit(waiting_provider(500));
    const auto waiting = make_waiting_project(4, 1920);
    for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("waiting4x500us", waiting, waiting_devices, block, workers);
    for (int tracks = 4; tracks <= 8; ++tracks) {
        const auto idle = make_light_project(devices, tracks, 1920, true);
        for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("idle" + std::to_string(tracks), idle, devices, block, workers);
        const auto light = make_light_project(devices, tracks, 1920, false);
        for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("light" + std::to_string(tracks), light, devices, block, workers);
    }
    const auto heavy3 = make_heavy_convolver(devices, 3, 4, 1920, 19200);
    for (const unsigned block : {64u, 128u, 256u, 480u}) measure_row("heavy3conv", heavy3, devices, block, workers);
}

TEST_CASE("Production export timing and checksum", "[.mix-export]") {
    const auto devices = make_application_devices();
    const auto project = make_poly_project(devices, 16, 4, 1920, 2, "kj.eq", "kj.multiband");
    const auto config = RenderConfig{48'000, {}, true};
    for (int run = 0; run < 3; ++run) {
        const auto started = std::chrono::steady_clock::now();
        auto render = prepare_production_render(project, config, devices, false, {});
        std::uint64_t hash = 1469598103934665603ull;
        std::uint64_t frames = 0;
        const auto levels = process_production_render(render, 256, {}, [&](std::span<const std::int16_t> pcm) {
            frames += pcm.size() / 2;
            for (const auto sample : pcm) {
                hash ^= static_cast<std::uint16_t>(sample);
                hash *= 1099511628211ull;
            }
        });
        const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        std::printf("EXPORT run=%d ms=%.2f frames=%llu hash=%016llx over=%llu,%llu\n", run, ms,
                    static_cast<unsigned long long>(frames), static_cast<unsigned long long>(hash),
                    static_cast<unsigned long long>(levels.left_over),
                    static_cast<unsigned long long>(levels.right_over));
    }
    std::fflush(stdout);
}

