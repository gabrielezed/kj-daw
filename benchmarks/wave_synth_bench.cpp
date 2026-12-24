#include <kj/devices.hpp>
#include <kj/native/poly_synth.hpp>
#include <kj/native/wave_synth.hpp>
#include <wave_synth/patch.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace {
using namespace kj;

struct ScopedFtzDaz {
#if defined(__x86_64__) || defined(_M_X64)
    unsigned prev_;
    ScopedFtzDaz() noexcept : prev_(_mm_getcsr()) { _mm_setcsr(prev_ | 0x8040u); }
    ~ScopedFtzDaz() noexcept { _mm_setcsr(prev_); }
#else
    ScopedFtzDaz() noexcept = default;
    ~ScopedFtzDaz() noexcept = default;
#endif
};

void set_param(DeviceState& state, std::string_view id, ParameterValue v) {
    for (auto& p : state.parameters) {
        if (p.id == id) {
            p.value = std::move(v);
            return;
        }
    }
}

struct BenchResult {
    double core_percent{};
    double us_per_block{};
    double p999_64_us{};
    double max_64_us{};
    float sink{};
};

BenchResult run_wave_synth_fixture(const DeviceCatalog& catalog, const DeviceState& state,
                                   int num_notes, bool measure_release = false) {
    constexpr unsigned rate = 48000;
    constexpr std::size_t block = 256;
    constexpr std::size_t warmup_blocks = 32;
    constexpr std::size_t bench_blocks = 750; // 4.0 seconds of audio at 48 kHz
    const double block_real_us = static_cast<double>(block) * 1e6 / static_cast<double>(rate);

    const auto& provider = native::wave_synth();
    const auto eff = catalog.effective(state);
    auto proc = provider.create_processor(eff, {rate, block, 2, true});
    proc->prepare({});
    proc->activate();

    std::vector<ProcessorEvent> note_ons;
    std::vector<ProcessorEvent> note_offs;
    for (int i = 0; i < num_notes; ++i) {
        const unsigned pitch = static_cast<unsigned>(36 + (i * 3) % 48);
        note_ons.push_back(ProcessorEvent{0u, pitch, 100u, static_cast<std::uint64_t>(i + 1), true});
        note_offs.push_back(ProcessorEvent{0u, pitch, 0u, static_cast<std::uint64_t>(i + 1), false});
    }

    std::array<float, block> left{};
    std::array<float, block> right{};
    std::uint64_t frame = 0;
    float sink = 0.0f;

    // Warmup with notes held
    for (std::size_t b = 0; b < warmup_blocks; ++b) {
        const std::span<const ProcessorEvent> ev = (b == 0 && num_notes > 0) ? std::span<const ProcessorEvent>(note_ons)
                                                                             : std::span<const ProcessorEvent>{};
        proc->process({frame, {0}, 120000, 4, 4, false, {}}, ev, left, right);
        frame += block;
        sink += left[0];
    }

    // Best of 3 repetitions for stable timing
    double best_ns = 1e30;
    for (int rep = 0; rep < 3; ++rep) {
        if (measure_release) {
            proc->reset();
            frame = 0;
            proc->process({frame, {0}, 120000, 4, 4, false, {}}, note_ons, left, right);
            frame += block;
            for (int w = 0; w < 8; ++w) {
                proc->process({frame, {0}, 120000, 4, 4, false, {}}, {}, left, right);
                frame += block;
            }
            proc->process({frame, {0}, 120000, 4, 4, false, {}}, note_offs, left, right);
            frame += block;
        }
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t b = 0; b < bench_blocks; ++b) {
            proc->process({frame, {0}, 120000, 4, 4, false, {}}, {}, left, right);
            frame += block;
            sink += left[0] + right[block - 1];
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        best_ns = std::min(best_ns, ns);
    }

    // 64-frame block latency distribution (p99.9 and worst)
    constexpr std::size_t small_block = 64;
    constexpr std::size_t small_count = 2000;
    std::vector<double> small_us(small_count);
    std::array<float, small_block> sl{};
    std::array<float, small_block> sr{};
    if (measure_release) {
        proc->reset();
        frame = 0;
        proc->process({frame, {0}, 120000, 4, 4, false, {}}, note_ons, sl, sr);
        frame += small_block;
        proc->process({frame, {0}, 120000, 4, 4, false, {}}, note_offs, sl, sr);
        frame += small_block;
    }
    for (std::size_t b = 0; b < small_count; ++b) {
        const auto t0 = std::chrono::steady_clock::now();
        proc->process({frame, {0}, 120000, 4, 4, false, {}}, {}, sl, sr);
        const auto t1 = std::chrono::steady_clock::now();
        small_us[b] = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count()) / 1000.0;
        frame += small_block;
        sink += sl[0];
    }
    std::ranges::sort(small_us);

    proc->deactivate();

    const double us_per_block = (best_ns / static_cast<double>(bench_blocks)) / 1000.0;
    const double core_pct = 100.0 * us_per_block / block_real_us;
    return BenchResult{
        core_pct,
        us_per_block,
        small_us[small_count * 999 / 1000],
        small_us.back(),
        sink,
    };
}

BenchResult run_poly_synth_reference() {
    constexpr unsigned rate = 48000;
    constexpr std::size_t block = 256;
    constexpr std::size_t bench_blocks = 750;
    constexpr int num_notes = 16;
    const double block_real_us = static_cast<double>(block) * 1e6 / static_cast<double>(rate);

    const auto& provider = native::poly_synth();
    DeviceCatalog catalog{{&provider}, provider.id};
    auto state = catalog.defaults(provider.id);
    set_param(state, "waveform", std::int32_t{2}); // Saw
    const auto prepared = provider.prepare(catalog.effective(state), rate);

    std::vector<PreparedNote> notes;
    notes.reserve(num_notes);
    for (int i = 0; i < num_notes; ++i) {
        const unsigned pitch = static_cast<unsigned>(36 + (i * 3) % 48);
        notes.push_back(prepared.note({rate, pitch, 100u, rate * 20u}));
    }

    std::array<float, block> out{};
    float sink = 0.0f;
    double best_ns = 1e30;
    for (int rep = 0; rep < 3; ++rep) {
        std::uint64_t offset = block * 32;
        const auto t0 = std::chrono::steady_clock::now();
        for (std::size_t b = 0; b < bench_blocks; ++b) {
            out.fill(0.0f);
            for (const auto& note : notes) note.add(offset, out);
            offset += block;
            sink += out[0] + out[block - 1];
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double ns = static_cast<double>(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
        best_ns = std::min(best_ns, ns);
    }

    const double us_per_block = (best_ns / static_cast<double>(bench_blocks)) / 1000.0;
    return BenchResult{100.0 * us_per_block / block_real_us, us_per_block, 0.0, 0.0, sink};
}

} // namespace

// Prints the budgets table of the specification. With `--check LIMIT` it only fails when B3 costs more than LIMIT times
// the Poly Synth reference, which does not depend on the speed of the machine.
int main(int argc, char** argv) {
    ScopedFtzDaz guard;
    const auto& ws = native::wave_synth();
    DeviceCatalog catalog{{&ws}, ws.id};

    // B0: Loaded, no notes
    const auto b0_state = catalog.defaults(ws.id);

    // B1: 1 note, 1 saw, Low 12
    auto b1_state = catalog.defaults(ws.id);
    set_param(b1_state, "filter-cutoff", 2400.0);
    set_param(b1_state, "filter-resonance", 25.0);

    // B2: 16 notes, 2 oscillators x 4, Low 12, env2, 1 LFO
    auto b2_state = catalog.defaults(ws.id);
    set_param(b2_state, "osc1-unison", std::int32_t{4});
    set_param(b2_state, "osc2-on", true);
    set_param(b2_state, "osc2-unison", std::int32_t{4});
    set_param(b2_state, "filter-type", std::int32_t{1});
    set_param(b2_state, "filter-cutoff", 2200.0);
    set_param(b2_state, "filter-envelope", 24.0);
    set_param(b2_state, "mod1-source", std::int32_t{3}); // LFO 1
    set_param(b2_state, "mod1-target", std::int32_t{14}); // Filter cutoff
    set_param(b2_state, "mod1-amount", 30.0);

    // B3: 16 notes, 3 oscillators x 8, Low 24, drive, 2 LFOs, 8 routes
    auto b3_state = catalog.defaults(ws.id);
    set_param(b3_state, "voices", std::int32_t{32});
    for (const char* osc : {"osc1", "osc2", "osc3"}) {
        set_param(b3_state, std::string(osc) + "-on", true);
        set_param(b3_state, std::string(osc) + "-unison", std::int32_t{8});
        set_param(b3_state, std::string(osc) + "-detune", 25.0);
        set_param(b3_state, std::string(osc) + "-spread", 80.0);
    }
    set_param(b3_state, "filter-type", std::int32_t{2}); // Low 24
    set_param(b3_state, "filter-cutoff", 1800.0);
    set_param(b3_state, "filter-resonance", 35.0);
    set_param(b3_state, "filter-drive", 6.0);
    set_param(b3_state, "filter-envelope", 36.0);
    set_param(b3_state, "amp-release", 1500.0);
    for (int m = 1; m <= 8; ++m) {
        const std::string p = "mod" + std::to_string(m) + "-";
        set_param(b3_state, p + "source", std::int32_t{1 + (m % 4)}); // Env2, Env3, LFO1, LFO2
        set_param(b3_state, p + "target", std::int32_t{m});
        set_param(b3_state, p + "amount", 20.0);
    }

    // B5: B3 with all phase modulation
    auto b5_state = b3_state;
    set_param(b5_state, "pm-3-2", 40.0);
    set_param(b5_state, "pm-3-1", 30.0);
    set_param(b5_state, "pm-2-1", 35.0);

    if (argc == 3 && std::string(argv[1]) == "--check") {
        const double limit = std::stod(argv[2]);
        double reference = 1e30, heavy = 1e30;
        for (int i = 0; i < 5; ++i) {
            reference = std::min(reference, run_poly_synth_reference().us_per_block);
            heavy = std::min(heavy, run_wave_synth_fixture(catalog, b3_state, 16).us_per_block);
        }
        std::cout << "B3 costs " << heavy / reference << " times Poly Synth, limit " << limit << "\n";
        return heavy / reference <= limit ? 0 : 1;
    }

    const auto poly = run_poly_synth_reference();
    const auto b0 = run_wave_synth_fixture(catalog, b0_state, 0);
    const auto b1 = run_wave_synth_fixture(catalog, b1_state, 1);
    const auto b2 = run_wave_synth_fixture(catalog, b2_state, 16);
    const auto b3 = run_wave_synth_fixture(catalog, b3_state, 16);
    const auto b4 = run_wave_synth_fixture(catalog, b3_state, 32);
    const auto b5 = run_wave_synth_fixture(catalog, b5_state, 16);
    const auto b6 = run_wave_synth_fixture(catalog, b3_state, 16, true);

    std::cout << std::fixed << std::setprecision(3);
    std::cout << "Wave Synth benchmark (48 kHz, 256-frame blocks = 5333.3 us real time)\n";
    std::cout << "Fixture             | Core %  | us/256  | p99.9/64 (us) | max/64 (us)\n";
    std::cout << "--------------------+---------+---------+---------------+------------\n";
    auto row = [](const char* name, const BenchResult& r) {
        std::cout << std::left << std::setw(20) << name
                  << "| " << std::right << std::setw(6) << r.core_percent << "% "
                  << "| " << std::setw(7) << r.us_per_block << " "
                  << "| " << std::setw(13) << r.p999_64_us << " "
                  << "| " << std::setw(10) << r.max_64_us << "\n";
    };
    row("Poly Synth (16 saw)", poly);
    row("B0 (idle)", b0);
    row("B1 (1v 1osc LP12)", b1);
    row("B2 (16v 2x4 LP12)", b2);
    row("B3 (16v 3x8 LP24)", b3);
    row("B4 (32v 3x8 LP24)", b4);
    row("B5 (B3 + all PM)", b5);
    row("B6 (B3 release)", b6);

    const float total_sink = poly.sink + b0.sink + b1.sink + b2.sink + b3.sink + b4.sink + b5.sink + b6.sink;
    if (!std::isfinite(total_sink)) return 1;
    return 0;
}
