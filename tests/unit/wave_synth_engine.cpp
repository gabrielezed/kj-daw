#include <kj/native/wave_synth.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <wave_synth/engine.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numbers>
#include <random>
#include <vector>

#if defined(__SANITIZE_ADDRESS__)
#define KJ_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KJ_HAS_ASAN 1
#else
#define KJ_HAS_ASAN 0
#endif
#else
#define KJ_HAS_ASAN 0
#endif

#if !KJ_HAS_ASAN
namespace {
// Global so allocations made on scheduler helper threads are counted too.
std::atomic<bool> g_count_allocs{false};
std::atomic<std::size_t> g_alloc_count{0};
} // namespace

#if defined(__GNUC__) || defined(__clang__)
#define KJ_TEST_NOINLINE [[gnu::noinline]]
#else
#define KJ_TEST_NOINLINE
#endif

KJ_TEST_NOINLINE void* operator new(std::size_t size) {
    if (g_count_allocs.load(std::memory_order_relaxed))
        g_alloc_count.fetch_add(1, std::memory_order_relaxed);
    void* ptr = std::malloc(size == 0 ? 1 : size);
    if (!ptr) throw std::bad_alloc{};
    return ptr;
}

KJ_TEST_NOINLINE void operator delete(void* ptr) noexcept { std::free(ptr); }
KJ_TEST_NOINLINE void operator delete(void* ptr, std::size_t) noexcept { std::free(ptr); }
#endif

// For the allocation checks of other test files. Sanitizer builds count nothing.
void begin_allocation_count() noexcept {
#if !KJ_HAS_ASAN
    g_alloc_count.store(0, std::memory_order_relaxed);
    g_count_allocs.store(true, std::memory_order_relaxed);
#endif
}
std::size_t end_allocation_count() noexcept {
#if !KJ_HAS_ASAN
    g_count_allocs.store(false, std::memory_order_relaxed);
    return g_alloc_count.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

namespace {
using namespace kj;
using namespace kj::native::wave_synth_detail;

void set_param(DeviceState& state, std::string_view id, ParameterValue v) {
    for (auto& p : state.parameters) {
        if (p.id == id) {
            p.value = std::move(v);
            return;
        }
    }
    FAIL("Unknown parameter: " << std::string(id));
}

struct ScheduledEvent {
    std::uint64_t frame;
    unsigned pitch;
    unsigned velocity;
    std::uint64_t occurrence;
    bool on;
};

std::pair<std::vector<float>, std::vector<float>> render_chunked(
    const DeviceCatalog& catalog, const DeviceState& state, unsigned rate,
    std::uint64_t total_frames, const std::vector<ScheduledEvent>& schedule,
    const std::vector<std::size_t>& chunk_sizes) {
    const auto& provider = native::wave_synth();
    auto proc = provider.create_processor(catalog.effective(state), {rate, 256, 2, true});
    proc->prepare({});
    proc->activate();

    std::vector<float> out_l(total_frames, 0.0f);
    std::vector<float> out_r(total_frames, 0.0f);
    std::uint64_t pos = 0;
    std::size_t ci = 0;
    std::vector<ProcessorEvent> block_events;

    while (pos < total_frames) {
        const std::size_t n = static_cast<std::size_t>(
            std::min<std::uint64_t>(chunk_sizes[ci++ % chunk_sizes.size()], total_frames - pos));
        block_events.clear();
        for (const auto& ev : schedule) {
            if (ev.frame >= pos && ev.frame < pos + n) {
                block_events.push_back(ProcessorEvent{
                    static_cast<unsigned>(ev.frame - pos), ev.pitch, ev.velocity, ev.occurrence, ev.on});
            }
        }
        const Tick tick{static_cast<std::int64_t>(pos * 1920ull / rate)};
        proc->process({pos, tick, 120000, 4, 4, false, {}}, block_events,
                      std::span<float>(out_l.data() + pos, n),
                      std::span<float>(out_r.data() + pos, n));
        pos += n;
    }
    proc->deactivate();
    return {out_l, out_r};
}

// Compute steady-state magnitude response of the SVF at frequency f_hz using a long sine probe.
double measure_svf_gain_db(FilterType type, float cutoff_hz, float q, double probe_hz, unsigned rate) {
    const std::size_t settle = 4096;
    const std::size_t measure = 4096;
    const std::size_t total = settle + measure;

    std::vector<float> buf(total);
    for (std::size_t i = 0; i < total; ++i) {
        buf[i] = static_cast<float>(std::sin(2.0 * std::numbers::pi * probe_hz * static_cast<double>(i) /
                                             static_cast<double>(rate)));
    }

    kernels::SvfState st1{}, st2{};
    kernels::SvfCoeffs zero_step{};
    if (type == FilterType::low_24) {
        auto c1 = Engine::compute_svf_coeffs(FilterType::low_12, cutoff_hz, 0.54f, rate);
        auto c2 = Engine::compute_svf_coeffs(FilterType::low_12, cutoff_hz, q, rate);
        kernels::svf_low24_channel(buf.data(), total, st1, st2, c1, zero_step, c2, zero_step);
    } else {
        auto c1 = Engine::compute_svf_coeffs(type, cutoff_hz, q, rate);
        kernels::svf_12_channel(buf.data(), total, st1, c1, zero_step);
    }

    double sin_acc = 0.0, cos_acc = 0.0;
    for (std::size_t i = settle; i < total; ++i) {
        const double ang = 2.0 * std::numbers::pi * probe_hz * static_cast<double>(i) / static_cast<double>(rate);
        sin_acc += static_cast<double>(buf[i]) * std::sin(ang);
        cos_acc += static_cast<double>(buf[i]) * std::cos(ang);
    }
    const double amp = 2.0 * std::hypot(sin_acc, cos_acc) / static_cast<double>(measure);
    return 20.0 * std::log10(std::max(amp, 1e-12));
}

// Analytic bilinear-warped SVF transfer function magnitude in dB.
double analytic_svf_gain_db(FilterType type, double cutoff_hz, double q, double probe_hz, unsigned rate) {
    const double wc = std::tan(std::numbers::pi * cutoff_hz / static_cast<double>(rate));
    const double w = std::tan(std::numbers::pi * probe_hz / static_cast<double>(rate));
    const std::complex<double> s(0.0, w / wc);
    const auto stage = [](FilterType t, std::complex<double> sn, double qv) -> std::complex<double> {
        const double k = 1.0 / qv;
        const std::complex<double> denom = sn * sn + k * sn + 1.0;
        switch (t) {
        case FilterType::low_12: return 1.0 / denom;
        case FilterType::high_12: return (sn * sn) / denom;
        case FilterType::band_12: return (k * sn) / denom; // unity gain at peak
        case FilterType::notch: return (sn * sn + 1.0) / denom;
        default: return 1.0;
        }
    };
    std::complex<double> h(1.0, 0.0);
    if (type == FilterType::low_24) h = stage(FilterType::low_12, s, 0.54) * stage(FilterType::low_12, s, q);
    else h = stage(type, s, q);
    return 20.0 * std::log10(std::max(std::abs(h), 1e-12));
}

TEST_CASE("Wave Synth Engine splitting is bit-identical across block sizes 1, 7, 16, 64, 256 and random",
          "[unit][audio][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};
    auto state = catalog.defaults(provider.id);
    set_param(state, "osc1-unison", std::int32_t{4});
    set_param(state, "osc1-detune", 25.0);
    set_param(state, "osc1-spread", 75.0);
    set_param(state, "osc1-free", true);
    set_param(state, "osc2-on", true);
    set_param(state, "osc2-wave", std::int32_t{3}); // Pulse
    set_param(state, "osc2-width", 35.0);
    set_param(state, "sub-level", 40.0);
    set_param(state, "noise-level", 25.0);
    set_param(state, "noise-color", 45.0);
    set_param(state, "filter-type", std::int32_t{2}); // Low 24
    set_param(state, "filter-cutoff", 1600.0);
    set_param(state, "filter-resonance", 45.0);
    set_param(state, "filter-drive", 6.0);
    set_param(state, "filter-envelope", 36.0);
    set_param(state, "amp-attack", 5.0);
    set_param(state, "amp-decay", 40.0);
    set_param(state, "amp-sustain", 60.0);
    set_param(state, "amp-release", 35.0);
    set_param(state, "voices", std::int32_t{3}); // trigger voice stealing too!

    const std::vector<ScheduledEvent> schedule{
        {5, 60, 110, 1, true},
        {37, 64, 95, 2, true},
        {71, 67, 100, 3, true},
        {130, 72, 120, 4, true}, // steals a voice at non-tick-aligned offset!
        {210, 64, 0, 2, false},
        {350, 67, 0, 3, false},
        {500, 72, 0, 4, false},
        {600, 60, 0, 1, false},
    };
    constexpr std::uint64_t total_frames = 4096;
    const auto [ref_l, ref_r] = render_chunked(catalog, state, 48000, total_frames, schedule, {256});

    // Verify non-silent stereo output
    float peak_l = 0.0f, peak_r = 0.0f;
    for (std::size_t i = 0; i < total_frames; ++i) {
        REQUIRE(std::isfinite(ref_l[i]));
        REQUIRE(std::isfinite(ref_r[i]));
        peak_l = std::max(peak_l, std::abs(ref_l[i]));
        peak_r = std::max(peak_r, std::abs(ref_r[i]));
    }
    REQUIRE(peak_l > 0.01f);
    REQUIRE(peak_r > 0.01f);

    // Random chunk sizes
    std::mt19937 rng(0x12345678u);
    std::vector<std::size_t> rand_chunks;
    for (int i = 0; i < 64; ++i) rand_chunks.push_back(1u + static_cast<std::size_t>(rng() % 113u));

    for (const auto& sizes : {std::vector<std::size_t>{1},
                              std::vector<std::size_t>{7},
                              std::vector<std::size_t>{16},
                              std::vector<std::size_t>{64},
                              rand_chunks}) {
        const auto [got_l, got_r] = render_chunked(catalog, state, 48000, total_frames, schedule, sizes);
        CHECK(got_l == ref_l);
        CHECK(got_r == ref_r);
    }
}

TEST_CASE("Wave Synth SVF matches analytic curve within 0.5 dB and stays stable at max resonance",
          "[unit][audio][wave-synth]") {
    constexpr unsigned rate = 48000;
    constexpr float cutoff = 1200.0f;
    constexpr float q = 2.0f;

    for (const FilterType type : {FilterType::low_12, FilterType::low_24, FilterType::band_12,
                                  FilterType::high_12, FilterType::notch}) {
        for (const double probe : {200.0, 600.0, 1200.0, 2400.0, 6000.0}) {
            if (type == FilterType::notch && std::abs(probe - cutoff) < 1.0) {
                // At exact notch frequency gain should be deeply attenuated (< -40 dB)
                const double measured = measure_svf_gain_db(type, cutoff, q, probe, rate);
                CHECK(measured < -40.0);
                continue;
            }
            const double measured = measure_svf_gain_db(type, cutoff, q, probe, rate);
            const double expected = analytic_svf_gain_db(type, cutoff, q, probe, rate);
            INFO("type=" << static_cast<int>(type) << " probe=" << probe
                 << " measured=" << measured << " expected=" << expected);
            CHECK(std::abs(measured - expected) < 0.5);
        }
    }

    // Band-pass has unity gain (0 dB) at its peak even at high Q (Q = 10)
    CHECK(std::abs(measure_svf_gain_db(FilterType::band_12, 1500.0f, 10.0f, 1500.0, rate)) < 0.5);

    // Stability under rapid full-range cutoff modulation (20 Hz <-> 20 kHz) at maximum resonance (Q = 20)
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};
    auto state = catalog.defaults(provider.id);
    set_param(state, "filter-type", std::int32_t{2}); // Low 24
    set_param(state, "filter-cutoff", 20.0);
    set_param(state, "filter-resonance", 100.0); // Q = 20
    set_param(state, "filter-envelope", 96.0);   // +8 octaves rapid sweep
    set_param(state, "env2-attack", 0.0);        // 16 frames (fastest possible sweep!)
    set_param(state, "env2-decay", 5.0);
    set_param(state, "env2-sustain", 0.0);
    set_param(state, "level", 0.0);

    const std::vector<ScheduledEvent> ev{{0, 60, 127, 1, true}, {2000, 60, 0, 1, false}};
    const auto [l, r] = render_chunked(catalog, state, rate, 4096, ev, {64});
    float max_abs = 0.0f;
    for (std::size_t i = 0; i < l.size(); ++i) {
        REQUIRE(std::isfinite(l[i]));
        REQUIRE(std::isfinite(r[i]));
        max_abs = std::max(max_abs, std::max(std::abs(l[i]), std::abs(r[i])));
    }
    CHECK(max_abs > 0.01f);
    CHECK(max_abs < 50.0f); // bounded, no blow-up
}

TEST_CASE("Wave Synth voice stealing fades cleanly without click steps", "[unit][audio][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};
    auto state = catalog.defaults(provider.id);
    set_param(state, "osc1-wave", std::int32_t{0}); // Sine (smooth signal so clicks stand out clearly!)
    set_param(state, "voices", std::int32_t{1});
    set_param(state, "amp-attack", 2.0);
    set_param(state, "amp-sustain", 100.0);
    set_param(state, "level", 0.0);

    // Hold a 220 Hz sine, then steal it mid-cycle at frame 1000
    const std::vector<ScheduledEvent> ev{
        {0, 57, 127, 1, true},
        {1000, 64, 127, 2, true}, // steals voice 1 with 64-frame fade
    };
    const auto [l, r] = render_chunked(catalog, state, 48000, 2048, ev, {64});
    float max_step_around_steal = 0.0f;
    for (std::size_t i = 995; i < 1080; ++i) {
        max_step_around_steal = std::max(max_step_around_steal, std::abs(l[i] - l[i - 1]));
    }
    // Without a 64-frame fade, killing a peak sine creates a ~0.6+ sample jump; with fade + 2ms attack it's tiny (< 0.1).
    CHECK(max_step_around_steal < 0.1f);
}

TEST_CASE("Wave Synth Engine performs zero heap allocations in process() and reset()", "[unit][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};
    auto state = catalog.defaults(provider.id);
    set_param(state, "osc1-unison", std::int32_t{4});
    set_param(state, "osc2-on", true);
    set_param(state, "sub-level", 50.0);
    set_param(state, "noise-level", 30.0);
    set_param(state, "filter-type", std::int32_t{2});
    set_param(state, "voices", std::int32_t{4});

    auto proc = provider.create_processor(catalog.effective(state), {48000, 256, 2, true});
    proc->prepare({});
    proc->activate();

    std::array<float, 64> left{};
    std::array<float, 64> right{};
    const std::array<ProcessorEvent, 5> ons{{
        {0, 60, 100, 1, true},
        {4, 64, 100, 2, true},
        {8, 67, 100, 3, true},
        {12, 71, 100, 4, true},
        {16, 74, 100, 5, true}, // triggers voice stealing
    }};
    const std::array<ProcessorEvent, 1> off{{{10, 64, 0, 2, false}}};

#if !KJ_HAS_ASAN
    g_alloc_count = 0;
    g_count_allocs = true;
#endif
    proc->process({0, {0}, 120000, 4, 4, false, {}}, ons, left, right);
    proc->process({64, {2}, 120000, 4, 4, false, {}}, off, left, right);
    proc->process({128, {5}, 120000, 4, 4, false, {}}, {}, left, right);
    proc->reset();
    proc->process({0, {0}, 120000, 4, 4, false, {}}, {}, left, right);
#if !KJ_HAS_ASAN
    g_count_allocs = false;
    const std::size_t allocs = g_alloc_count;
    CHECK(allocs == 0u);
#endif
    proc->deactivate();
}

TEST_CASE("Wave Synth full render and pre-rolled excerpt are identical, including free-phase and noise",
          "[unit][audio][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};
    auto state = catalog.defaults(provider.id);
    set_param(state, "osc1-free", true);
    set_param(state, "noise-level", 40.0);
    set_param(state, "noise-color", 50.0);
    set_param(state, "amp-release", 250.0);

    Project project{"Excerpt Check", 120'000, 1, {}};
    std::vector<Note> notes{
        Note{NoteId{3}, {{0}, {480}, 60, 100}},       // beat 0..0.5
        Note{NoteId{4}, {{960}, {480}, 64, 110}},     // beat 1..1.5
        Note{NoteId{5}, {{5760}, {960}, 67, 105}},    // beat 6..7 (3.0 s .. 3.5 s at 120 BPM)
        Note{NoteId{6}, {{6720}, {960}, 72, 100}},    // beat 7..8 (3.5 s .. 4.0 s)
    };
    project.next_id = 10;
    project.next_source_id = 2;
    project.sources.push_back(MidiSource{SourceId{1}, "Phrase", {9600}, std::move(notes)});
    Track track{TrackId{1}, "Wave Synth", {}, catalog.effective(state)};
    track.clips.push_back(MidiClip{ClipId{2}, "Clip", {0}, {9600}, SourceId{1}});
    project.tracks.push_back(std::move(track));

    const auto full_a = render_production_signal(project, {48000, std::nullopt, true, nullptr}, catalog);
    const auto full_b = render_production_signal(project, {48000, std::nullopt, true, nullptr}, catalog);
    CHECK(full_a.audio.stereo == full_b.audio.stereo);

    // Excerpt from tick 5760 to 7680 (3.0 s to 4.0 s, well inside pre-roll)
    const auto excerpt = render_production_signal(project, {48000, TickRange{{5760}, {7680}}, true, nullptr}, catalog);
    REQUIRE(excerpt.audio.frame_count() > 0u);
    const std::size_t start_sample = static_cast<std::size_t>(excerpt.start_frame) * 2u;
    REQUIRE(start_sample + excerpt.audio.stereo.size() <= full_a.audio.stereo.size());

    std::int32_t peak = 0;
    for (std::size_t i = 0; i < excerpt.audio.stereo.size(); ++i) {
        peak = std::max(peak, std::abs(static_cast<int>(excerpt.audio.stereo[i])));
        REQUIRE(excerpt.audio.stereo[i] == full_a.audio.stereo[start_sample + i]);
    }
    CHECK(peak > 1000);
}

TEST_CASE("Wave Synth open conventions: pan 0, velocity scaling, sub direct, and -60 dB silence",
          "[unit][wave-synth]") {
    const auto& provider = native::wave_synth();
    DeviceCatalog catalog{{&provider}, provider.id};

    // Pan 0 gives identical L and R equal to 1/sqrt(2) * osc_level * amp * output_gain
    {
        auto state = catalog.defaults(provider.id);
        set_param(state, "osc1-wave", std::int32_t{0}); // Sine peak = 1.0
        set_param(state, "osc1-level", 100.0);          // amplitude = 1.0
        set_param(state, "osc1-pan", 0.0);
        set_param(state, "filter-type", std::int32_t{0}); // Off
        set_param(state, "amp-attack", 0.0);
        set_param(state, "amp-sustain", 100.0);
        set_param(state, "amp-velocity", 0.0); // velocity independent (1.0)
        set_param(state, "level", 0.0);        // unity gain (1.0)
        const auto [l, r] = render_chunked(catalog, state, 48000, 2048, {{0, 69, 64, 1, true}}, {64});
        CHECK(l == r);
        float peak = 0.0f;
        for (std::size_t i = 256; i < 2048; ++i) peak = std::max(peak, std::abs(l[i]));
        CHECK(peak == Catch::Approx(0.70710678f).margin(0.01f));
    }

    // amp-velocity scales amplitude by 1 - s + s * vel / 127
    {
        auto state = catalog.defaults(provider.id);
        set_param(state, "osc1-wave", std::int32_t{0});
        set_param(state, "osc1-level", 100.0);
        set_param(state, "filter-type", std::int32_t{0});
        set_param(state, "amp-attack", 0.0);
        set_param(state, "amp-sustain", 100.0);
        set_param(state, "amp-velocity", 80.0); // s = 0.8
        set_param(state, "level", 0.0);
        const auto [l_full, r_full] = render_chunked(catalog, state, 48000, 1024, {{0, 69, 127, 1, true}}, {64});
        const auto [l_half, r_half] = render_chunked(catalog, state, 48000, 1024, {{0, 69, 64, 1, true}}, {64});
        const float expected_ratio = 1.0f - 0.8f + 0.8f * (64.0f / 127.0f);
        float peak_full = 0.0f, peak_half = 0.0f;
        for (std::size_t i = 256; i < 1024; ++i) {
            peak_full = std::max(peak_full, std::abs(l_full[i]));
            peak_half = std::max(peak_half, std::abs(l_half[i]));
        }
        CHECK((peak_half / peak_full) == Catch::Approx(expected_ratio).margin(0.005f));
    }

    // Sub direct bypasses low-pass filter
    {
        auto base = catalog.defaults(provider.id);
        set_param(base, "osc1-on", false);
        set_param(base, "sub-level", 100.0);
        set_param(base, "sub-wave", std::int32_t{1}); // Square
        set_param(base, "filter-type", std::int32_t{2}); // Low 24
        set_param(base, "filter-cutoff", 40.0); // heavily attenuates C5/C4 sub
        set_param(base, "level", 0.0);
        auto direct = base;
        set_param(direct, "sub-direct", true);
        const auto [l_filt, r_filt] = render_chunked(catalog, base, 48000, 2048, {{0, 72, 127, 1, true}}, {64});
        const auto [l_dir, r_dir] = render_chunked(catalog, direct, 48000, 2048, {{0, 72, 127, 1, true}}, {64});
        float peak_filt = 0.0f, peak_dir = 0.0f;
        for (std::size_t i = 256; i < 2048; ++i) {
            peak_filt = std::max(peak_filt, std::abs(l_filt[i]));
            peak_dir = std::max(peak_dir, std::abs(l_dir[i]));
        }
        CHECK(peak_dir > peak_filt * 3.0f);
    }

    // -60 dB master level is exact silence
    {
        auto state = catalog.defaults(provider.id);
        set_param(state, "level", -60.0);
        const auto [l, r] = render_chunked(catalog, state, 48000, 1024, {{0, 60, 127, 1, true}}, {64});
        CHECK(std::ranges::all_of(l, [](float x) { return x == 0.0f; }));
        CHECK(std::ranges::all_of(r, [](float x) { return x == 0.0f; }));
    }
}

} // namespace
