#include <wave_synth/tables.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <barrier>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iostream>
#include <numbers>
#include <thread>
#include <vector>

namespace {
using namespace kj::native::wave_synth_detail;

double midi_to_hz(int midi_note) noexcept {
    return 440.0 * std::exp2((static_cast<double>(midi_note) - 69.0) / 12.0);
}

// Independent analysis FFT (separate from tables.cpp) for spectral verification.
struct SpectralAnalyzer {
    std::size_t size{};
    std::vector<double> window;
    std::vector<std::size_t> bit_rev;
    std::vector<std::complex<double>> twiddles;

    explicit SpectralAnalyzer(std::size_t n) : size(n), window(n), bit_rev(n), twiddles(n / 2) {
        // 4-term Blackman-Harris window (sidelobes <= -92 dB).
        constexpr double a0 = 0.35875;
        constexpr double a1 = 0.48829;
        constexpr double a2 = 0.14128;
        constexpr double a3 = 0.01168;
        const double inv_nm1 = 1.0 / static_cast<double>(n - 1);
        for (std::size_t i = 0; i < n; ++i) {
            const double t = 2.0 * std::numbers::pi * static_cast<double>(i) * inv_nm1;
            window[i] = a0 - a1 * std::cos(t) + a2 * std::cos(2.0 * t) - a3 * std::cos(3.0 * t);
        }
        unsigned bits = 0;
        while ((std::size_t{1} << bits) < n) ++bits;
        for (std::size_t i = 0; i < n; ++i) {
            std::size_t r = 0;
            for (unsigned b = 0; b < bits; ++b)
                if ((i >> b) & 1u) r |= std::size_t{1} << (bits - 1u - b);
            bit_rev[i] = r;
        }
        for (std::size_t k = 0; k < n / 2; ++k) {
            const double angle = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n);
            twiddles[k] = std::complex<double>(std::cos(angle), std::sin(angle));
        }
    }

    std::vector<double> magnitude_spectrum(const std::vector<float>& samples) const {
        std::vector<std::complex<double>> buf(size);
        for (std::size_t i = 0; i < size; ++i)
            buf[bit_rev[i]] = std::complex<double>(static_cast<double>(samples[i]) * window[i], 0.0);

        for (std::size_t len = 2; len <= size; len <<= 1) {
            const std::size_t half = len >> 1;
            const std::size_t step = size / len;
            for (std::size_t i = 0; i < size; i += len) {
                for (std::size_t j = 0; j < half; ++j) {
                    const auto u = buf[i + j];
                    const auto v = buf[i + j + half] * twiddles[j * step];
                    buf[i + j] = u + v;
                    buf[i + j + half] = u - v;
                }
            }
        }

        std::vector<double> mag(size / 2 + 1);
        for (std::size_t k = 0; k <= size / 2; ++k) mag[k] = std::abs(buf[k]);
        return mag;
    }
};

// Measures worst-case non-harmonic energy below 20 kHz relative to the fundamental (in dB).
double measure_aliasing_db(const SpectralAnalyzer& analyzer, const std::vector<float>& samples,
                           double f0, unsigned rate) {
    const auto mag = analyzer.magnitude_spectrum(samples);
    const double bin_hz = static_cast<double>(rate) / static_cast<double>(analyzer.size);
    const double nyquist = 0.5 * static_cast<double>(rate);
    constexpr double lobe_bins = 4.5;

    const auto bin_lo = [&](double freq) -> std::size_t {
        const double b = freq / bin_hz - lobe_bins;
        return b <= 0.0 ? 0u : static_cast<std::size_t>(std::floor(b));
    };
    const auto bin_hi = [&](double freq) -> std::size_t {
        const double b = freq / bin_hz + lobe_bins;
        return std::min(mag.size() - 1u, static_cast<std::size_t>(std::ceil(b)));
    };

    double fundamental = 0.0;
    for (std::size_t b = bin_lo(f0); b <= bin_hi(f0); ++b) fundamental = std::max(fundamental, mag[b]);
    if (fundamental <= 0.0) return 0.0;

    std::vector<bool> harmonic_mask(mag.size(), false);
    // Exclude DC bin lobe and every true harmonic below Nyquist.
    for (std::size_t b = 0; b <= std::min<std::size_t>(5u, mag.size() - 1u); ++b) harmonic_mask[b] = true;
    for (int k = 1;; ++k) {
        const double hf = f0 * static_cast<double>(k);
        if (hf >= nyquist) break;
        for (std::size_t b = bin_lo(hf); b <= bin_hi(hf); ++b) harmonic_mask[b] = true;
    }

    const std::size_t max_bin = std::min(mag.size() - 1u, static_cast<std::size_t>(std::floor(20000.0 / bin_hz)));
    double worst_alias = 1e-12;
    for (std::size_t b = 0; b <= max_bin; ++b) {
        if (!harmonic_mask[b]) worst_alias = std::max(worst_alias, mag[b]);
    }
    return 20.0 * std::log10(worst_alias / fundamental);
}

double measure_pitch_cents_error(const TableLevel& level, double target_hz, unsigned rate) {
    const std::uint32_t inc = phase_increment(target_hz, rate);
    const std::size_t total_samples = static_cast<std::size_t>(std::max(static_cast<double>(rate) * 0.5, 4096.0));
    std::uint32_t phase = 0;
    float prev = read_table(level, phase);
    phase += inc;

    double first_crossing = -1.0;
    double last_crossing = -1.0;
    std::size_t crossings = 0;

    for (std::size_t i = 1; i < total_samples; ++i) {
        const float cur = read_table(level, phase);
        phase += inc;
        if (prev <= 0.0f && cur > 0.0f) {
            const double frac = static_cast<double>(-prev) / static_cast<double>(cur - prev);
            const double t = static_cast<double>(i - 1) + frac;
            if (crossings == 0u) first_crossing = t;
            last_crossing = t;
            ++crossings;
        }
        prev = cur;
    }
    REQUIRE(crossings >= 4u);
    const double measured_hz = static_cast<double>(crossings - 1u) * static_cast<double>(rate) /
                               (last_crossing - first_crossing);
    return 1200.0 * std::abs(std::log2(measured_hz / target_hz));
}

TEST_CASE("Wave Synth band-limited tables meet aliasing limits from A0 to G8", "[unit][audio][wave-synth]") {
    const SpectralAnalyzer fft_16k(16384);
    const SpectralAnalyzer fft_8k(8192);
    const SpectralAnalyzer fft_4k(4096);

    const auto& pick_fft = [&](double hz) -> const SpectralAnalyzer& {
        if (hz < 55.0) return fft_16k;
        if (hz < 110.0) return fft_8k;
        return fft_4k;
    };

    for (const unsigned rate : {44100u, 48000u}) {
        const auto bank = factory_waves_for_rate(rate);
        REQUIRE(bank != nullptr);

        double worst_saw = -200.0;
        double worst_tri = -200.0;
        double worst_pulse50 = -200.0;
        double worst_pulse25 = -200.0;

        // MIDI 21 (A0 = 27.5 Hz) through MIDI 115 (G8 = 6271.93 Hz)
        for (int note = 21; note <= 115; ++note) {
            const double hz = midi_to_hz(note);
            const auto& fft = pick_fft(hz);
            const std::uint32_t lvl = choose_table_level(hz);
            const std::uint32_t inc = phase_increment(hz, rate);

            std::vector<float> buf(fft.size);

            // Saw
            {
                std::uint32_t ph = 0;
                const auto& tbl = bank->saw->tables.levels[lvl];
                for (auto& s : buf) { s = read_table(tbl, ph); ph += inc; }
                const double db = measure_aliasing_db(fft, buf, hz, rate);
                worst_saw = std::max(worst_saw, db);
                INFO("rate=" << rate << " saw note=" << note << " hz=" << hz << " alias=" << db << " dB");
                CHECK(db < -78.0);
            }
            // Triangle
            {
                std::uint32_t ph = 0;
                const auto& tbl = bank->triangle->tables.levels[lvl];
                for (auto& s : buf) { s = read_table(tbl, ph); ph += inc; }
                const double db = measure_aliasing_db(fft, buf, hz, rate);
                worst_tri = std::max(worst_tri, db);
                INFO("rate=" << rate << " triangle note=" << note << " hz=" << hz << " alias=" << db << " dB");
                CHECK(db < -78.0);
            }
            // Pulse 50%
            {
                std::uint32_t ph = 0;
                const auto& tbl = bank->saw->tables.levels[lvl];
                constexpr std::uint32_t half = 0x80000000u;
                for (auto& s : buf) { s = read_pulse(tbl, ph, half); ph += inc; }
                const double db = measure_aliasing_db(fft, buf, hz, rate);
                worst_pulse50 = std::max(worst_pulse50, db);
                INFO("rate=" << rate << " pulse50 note=" << note << " hz=" << hz << " alias=" << db << " dB");
                CHECK(db < -78.0);
            }
            // Pulse 25%
            {
                std::uint32_t ph = 0;
                const auto& tbl = bank->saw->tables.levels[lvl];
                constexpr std::uint32_t quarter = 0x40000000u;
                for (auto& s : buf) { s = read_pulse(tbl, ph, quarter); ph += inc; }
                const double db = measure_aliasing_db(fft, buf, hz, rate);
                worst_pulse25 = std::max(worst_pulse25, db);
                INFO("rate=" << rate << " pulse25 note=" << note << " hz=" << hz << " alias=" << db << " dB");
                CHECK(db < -78.0);
            }
        }

        INFO("rate=" << rate << " worst alias dB: saw=" << worst_saw << " tri=" << worst_tri
             << " pulse50=" << worst_pulse50 << " pulse25=" << worst_pulse25);
        CHECK(worst_saw < -78.0);
        CHECK(worst_tri < -78.0);
        CHECK(worst_pulse50 < -78.0);
        CHECK(worst_pulse25 < -78.0);
    }
}

TEST_CASE("Wave Synth band-limited tables meet pitch accuracy across sample rates", "[unit][wave-synth]") {
    for (const unsigned rate : {44100u, 48000u, 96000u, 192000u}) {
        const auto bank = factory_waves_for_rate(rate);
        REQUIRE(bank != nullptr);
        // MIDI 21 (A0) to MIDI 108 (C8), checking every octave plus edge notes
        for (const int note : {21, 24, 33, 45, 57, 60, 69, 81, 93, 105, 108}) {
            const double hz = midi_to_hz(note);
            const std::uint32_t lvl = choose_table_level(hz);
            const double cents = measure_pitch_cents_error(bank->sine->tables.levels[lvl], hz, rate);
            INFO("rate=" << rate << " note=" << note << " hz=" << hz << " err=" << cents << " ct");
            CHECK(cents < 0.1);
        }
    }
}

TEST_CASE("Wave Synth table guard samples, common gain, PM level choice and thread-safe cache", "[unit][wave-synth]") {
    const auto t0 = std::chrono::steady_clock::now();
    const auto saw = build_saw_wave(48000);
    const auto t1 = std::chrono::steady_clock::now();
    const double build_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const std::size_t mem_bytes = saw->memory_bytes();

    INFO("One saw wave at 48 kHz: " << mem_bytes << " bytes (" << (static_cast<double>(mem_bytes) / 1024.0)
         << " KiB), build time=" << build_ms << " ms");
    // Expected: 7*4096 + 4*2048 + 13*1024 + 24 guards = 50200 floats = 200800 bytes (~196.1 KiB)
    CHECK(mem_bytes == 200800u);

    const auto bank = factory_waves_for_rate(48000);
    for (const auto& wave : {bank->sine, bank->triangle, bank->saw}) {
        for (std::size_t lvl = 0; lvl < table_level_count; ++lvl) {
            const auto& t = wave->tables.levels[lvl];
            const std::size_t sz = std::size_t{1} << t.log2_size;
            REQUIRE(t.samples != nullptr);
            CHECK(t.samples[sz] == t.samples[0]); // continuous guard sample
            // Check smooth interpolation across wrap boundary
            const float at_end = read_table(t, 0xFFFFFFFFu);
            const float at_zero = read_table(t, 0u);
            const float step_max = std::abs(t.samples[0] - t.samples[sz - 1]) + 1e-5f;
            CHECK(std::abs(at_end - at_zero) <= step_max);
            // Zero DC
            double sum = 0.0;
            for (std::size_t i = 0; i < sz; ++i) sum += static_cast<double>(t.samples[i]);
            CHECK(std::abs(sum / static_cast<double>(sz)) < 1e-5);
        }
    }

    // Common gain across all active levels of saw: fundamental amplitude must stay constant across levels.
    double ref_fundamental = 0.0;
    for (std::size_t lvl = 0; lvl < 20; ++lvl) {
        const auto& t = bank->saw->tables.levels[lvl];
        const std::size_t sz = std::size_t{1} << t.log2_size;
        double sin_acc = 0.0;
        double cos_acc = 0.0;
        for (std::size_t i = 0; i < sz; ++i) {
            const double angle = 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(sz);
            sin_acc += static_cast<double>(t.samples[i]) * std::sin(angle);
            cos_acc += static_cast<double>(t.samples[i]) * std::cos(angle);
        }
        const double amp = 2.0 * std::hypot(sin_acc, cos_acc) / static_cast<double>(sz);
        if (lvl == 0) ref_fundamental = amp;
        else CHECK(amp == Catch::Approx(ref_fundamental).epsilon(1e-5));
    }

    // PM bandwidth raises effective frequency and chooses a higher (more band-limited) level.
    const double carrier = 440.0;
    const std::uint32_t base_lvl = choose_table_level(carrier);
    const double pm_hz = pm_effective_hz(carrier, 1.5, 440.0);
    const std::uint32_t pm_lvl = choose_table_level(pm_hz);
    CHECK(pm_hz > carrier);
    CHECK(pm_lvl > base_lvl);

    // Concurrent requests for the same fresh sample rate from two threads return identical shared data.
    constexpr unsigned concurrent_rate = 88200u;
    std::barrier sync_point(2);
    std::shared_ptr<const FactoryWaveBank> a;
    std::shared_ptr<const FactoryWaveBank> b;
    std::thread t_a([&] {
        sync_point.arrive_and_wait();
        a = factory_waves_for_rate(concurrent_rate);
    });
    std::thread t_b([&] {
        sync_point.arrive_and_wait();
        b = factory_waves_for_rate(concurrent_rate);
    });
    t_a.join();
    t_b.join();
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    CHECK(a.get() == b.get());
    CHECK(a->rate == concurrent_rate);
    CHECK(a->saw->storage == b->saw->storage);
}

} // namespace
