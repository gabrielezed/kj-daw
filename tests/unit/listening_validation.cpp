// ANALYSIS-001: independent validation of the listening analyzers (`loudness`, `bands`, `stereo`).
// All reference expectations, conformance signals, K-weighting transfer checks, naive DFT and
// closed-form stereo formulas are constructed here without reusing modules/audio/listening.cpp.
#include <kj/listening.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>
#include <random>
#include <string_view>
#include <vector>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;

constexpr unsigned ref_rate = 48'000;

std::int16_t to_pcm16(double x) {
    return static_cast<std::int16_t>(std::lround(std::clamp(x, -1.0, 1.0) * 32767.0));
}

double from_pcm16(std::int16_t s) {
    return static_cast<double>(s) / (s < 0 ? 32768.0 : 32767.0);
}

double db_to_amp(double db) { return std::pow(10.0, db / 20.0); }

struct Segment {
    double seconds;
    double left_dbfs;
    double right_dbfs;
    double frequency = 1000.0;
    double phase = 0.0;
    bool invert_right = false;
};

OfflineAudio make_stereo(unsigned rate, std::initializer_list<Segment> parts) {
    OfflineAudio audio{rate, {}, {}, true};
    for (const auto& p : parts) {
        const auto frames = static_cast<std::size_t>(std::llround(p.seconds * static_cast<double>(rate)));
        const double al = p.left_dbfs <= -200.0 ? 0.0 : db_to_amp(p.left_dbfs);
        const double ar = p.right_dbfs <= -200.0 ? 0.0 : db_to_amp(p.right_dbfs);
        for (std::size_t i = 0; i < frames; ++i) {
            const double x = std::sin(2.0 * std::numbers::pi * p.frequency * static_cast<double>(i) /
                                      static_cast<double>(rate) + p.phase);
            audio.stereo.push_back(to_pcm16(al * x));
            audio.stereo.push_back(to_pcm16((p.invert_right ? -ar : ar) * x));
        }
    }
    return audio;
}

std::optional<double> measure(const ListeningResult& result, std::string_view name) {
    const auto found = std::ranges::find(result.whole, name, &Measure::name);
    REQUIRE(found != result.whole.end());
    return found->value;
}

ListeningResult analyze(const OfflineAudio& audio, std::string_view list) {
    return listen(audio, parse_listening_analyzers(list), {});
}

// Published ITU-R BS.1770-4 Table 1 and Table 2 exact 48 kHz K-weighting transfer function magnitude in dB.
double bs1770_48k_k_gain_db(double freq_hz) {
    constexpr std::array<double, 3> b1{1.53512485958697, -2.69169618940638, 1.19839281085285};
    constexpr std::array<double, 3> a1{1.0, -1.69065929318241, 0.73248077421585};
    constexpr std::array<double, 3> b2{1.0, -2.0, 1.0};
    constexpr std::array<double, 3> a2{1.0, -1.99004745483398, 0.99007225036621};
    const double w = -2.0 * std::numbers::pi * freq_hz / 48000.0;
    const std::complex<double> z(std::cos(w), std::sin(w));
    const auto z2 = z * z;
    const auto h1 = (b1[0] + b1[1] * z + b1[2] * z2) / (a1[0] + a1[1] * z + a1[2] * z2);
    const auto h2 = (b2[0] + b2[1] * z + b2[2] * z2) / (a2[0] + a2[1] * z + a2[2] * z2);
    return 20.0 * std::log10(std::abs(h1 * h2));
}

struct BandDef {
    std::string_view name;
    double low;
    double high;
};
constexpr std::array<BandDef, 10> ref_bands{{
    {"sub", 20, 60}, {"bass", 60, 120}, {"upperBass", 120, 250}, {"lowMid", 250, 500},
    {"mid", 500, 1000}, {"upperMid", 1000, 2000}, {"presence", 2000, 4000},
    {"brilliance", 4000, 8000}, {"air", 8000, 12000}, {"highAir", 12000, 20000},
}};

} // namespace

TEST_CASE("Independent validation: BS.1770-4 K-weighting curve and EBU Tech 3341 conformance", "[audio]") {
    // 1. K-weighting frequency response across 100 Hz .. 10 kHz against published BS.1770-4 48 kHz biquads.
    // Standard tolerance: EBU Tech 3341 requires +/-0.1 LU for loudness accuracy.
    for (const double freq : {100.0, 500.0, 1000.0, 2000.0, 4000.0, 10000.0}) {
        INFO("Frequency " << freq << " Hz");
        const auto result = analyze(make_stereo(ref_rate, {{5.0, -23.0, -23.0, freq}}), "loudness");
        const double expected_lufs = -23.0 - 0.691 + bs1770_48k_k_gain_db(freq);
        CHECK_THAT(*measure(result, "loudness.integratedLufs"), WithinAbs(expected_lufs, 0.05));
    }

    // 2. EBU Tech 3341 Case 1 (-23.0 LUFS, 1 kHz stereo sine, tolerance +/-0.1 LU) across sample rates.
    for (const unsigned rate : {8'000u, 44'100u, 48'000u, 96'000u}) {
        INFO("Sample rate " << rate << " Hz");
        const auto result = analyze(make_stereo(rate, {{10.0, -23.0, -23.0}}), "loudness");
        CHECK_THAT(*measure(result, "loudness.integratedLufs"), WithinAbs(-23.0, 0.1));
        CHECK_THAT(*measure(result, "loudness.momentaryMaxLufs"), WithinAbs(-23.0, 0.1));
        CHECK_THAT(*measure(result, "loudness.shortTermMaxLufs"), WithinAbs(-23.0, 0.1));
    }

    // 3. EBU Tech 3341 Case 2: -33.0 dBFS 1 kHz stereo sine -> -33.0 LUFS +/-0.1 LU.
    {
        const auto result = analyze(make_stereo(ref_rate, {{10.0, -33.0, -33.0}}), "loudness");
        CHECK_THAT(*measure(result, "loudness.integratedLufs"), WithinAbs(-33.0, 0.1));
    }

    // 4. EBU Tech 3341 Case 3: 10 s @ -36, 60 s @ -23, 10 s @ -36 -> -23.0 LUFS +/-0.1 LU (relative gate).
    {
        const auto result = analyze(make_stereo(ref_rate, {{10.0, -36.0, -36.0}, {60.0, -23.0, -23.0}, {10.0, -36.0, -36.0}}), "loudness");
        CHECK_THAT(*measure(result, "loudness.integratedLufs"), WithinAbs(-23.0, 0.1));
    }

    // 5. EBU Tech 3341 Case 4: -72 (below absolute gate), -36 (below relative gate), -23 -> -23.0 LUFS +/-0.1 LU.
    {
        const auto result = analyze(make_stereo(ref_rate, {
            {5.0, -72.0, -72.0}, {5.0, -36.0, -36.0}, {30.0, -23.0, -23.0}, {5.0, -36.0, -36.0}, {5.0, -72.0, -72.0}
        }), "loudness");
        CHECK_THAT(*measure(result, "loudness.integratedLufs"), WithinAbs(-23.0, 0.1));
    }

    // 6. EBU Tech 3341 Case 5: 20 s @ -26, 20.1 s @ -20, 20 s @ -26 (all pass relative gate) -> -23.0 LUFS +/-0.1 LU.
    {
        const auto result = analyze(make_stereo(ref_rate, {{20.0, -26.0, -26.0}, {20.1, -20.0, -20.0}, {20.0, -26.0, -26.0}}), "loudness");
        CHECK_THAT(*measure(result, "loudness.integratedLufs"), WithinAbs(-23.0, 0.1));
    }

    // 7. Single-channel stereo (-23 dBFS on L only -> -26.01 LUFS +/-0.1 LU) and mono.
    {
        const auto left_only = analyze(make_stereo(ref_rate, {{5.0, -23.0, -300.0}}), "loudness");
        CHECK_THAT(*measure(left_only, "loudness.integratedLufs"), WithinAbs(-26.0103, 0.1));

        OfflineAudio mono{ref_rate, {}, {}, false};
        const double amp = db_to_amp(-23.0);
        for (std::size_t i = 0; i < ref_rate * 5; ++i)
            mono.mono.push_back(to_pcm16(amp * std::sin(2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / ref_rate)));
        const auto mono_res = analyze(mono, "loudness");
        CHECK_THAT(*measure(mono_res, "loudness.integratedLufs"), WithinAbs(-26.0103, 0.1));
    }

    // 8. Below BS.1770-4 absolute gate (-70 LUFS): -71 dBFS stereo sine produces null integrated loudness.
    {
        const auto below_gate = analyze(make_stereo(ref_rate, {{5.0, -71.0, -71.0}}), "loudness");
        CHECK_FALSE(measure(below_gate, "loudness.integratedLufs"));
    }

    // 9. EBU Tech 3341 Momentary (400 ms) and Short-Term (3.0 s) max burst tests (tolerance +/-0.1 LU).
    for (const auto& [burst_sec, expected_m, expected_s] : std::array<std::tuple<double, double, double>, 4>{{
        {0.2, -18.0 + 10.0 * std::log10(0.2 / 0.4), -18.0 + 10.0 * std::log10(0.2 / 3.0)},
        {0.4, -18.0, -18.0 + 10.0 * std::log10(0.4 / 3.0)},
        {1.3, -18.0, -18.0 + 10.0 * std::log10(1.3 / 3.0)},
        {3.0, -18.0, -18.0},
    }}) {
        INFO("Burst " << burst_sec << " s");
        const auto result = analyze(make_stereo(ref_rate, {
            {1.0, -300.0, -300.0}, {burst_sec, -18.0, -18.0}, {3.0, -300.0, -300.0}
        }), "loudness");
        CHECK_THAT(*measure(result, "loudness.momentaryMaxLufs"), WithinAbs(expected_m, 0.1));
        CHECK_THAT(*measure(result, "loudness.shortTermMaxLufs"), WithinAbs(expected_s, 0.1));
    }
}

TEST_CASE("Independent validation: EBU Tech 3342 loudness range conformance", "[audio]") {
    // EBU Tech 3342 specifies tolerance +/-1.0 LU across all conformance cases.
    // Case 1: 20 s @ -20, 20 s @ -30 -> 10.0 LU.
    {
        const auto res = analyze(make_stereo(ref_rate, {{20.0, -20.0, -20.0}, {20.0, -30.0, -30.0}}), "loudness");
        CHECK_THAT(*measure(res, "loudness.loudnessRangeLu"), WithinAbs(10.0, 1.0));
    }
    // Case 2: 20 s @ -20, 20 s @ -15 -> 5.0 LU.
    {
        const auto res = analyze(make_stereo(ref_rate, {{20.0, -20.0, -20.0}, {20.0, -15.0, -15.0}}), "loudness");
        CHECK_THAT(*measure(res, "loudness.loudnessRangeLu"), WithinAbs(5.0, 1.0));
    }
    // Case 3: 20 s @ -40, 20 s @ -20 -> 20.0 LU.
    {
        const auto res = analyze(make_stereo(ref_rate, {{20.0, -40.0, -40.0}, {20.0, -20.0, -20.0}}), "loudness");
        CHECK_THAT(*measure(res, "loudness.loudnessRangeLu"), WithinAbs(20.0, 1.0));
    }
    // Case 4: 20 s each at -50, -35, -20, -35, -50 -> -50 is gated out (-20 LU relative gate) -> 15.0 LU.
    {
        const auto res = analyze(make_stereo(ref_rate, {
            {20.0, -50.0, -50.0}, {20.0, -35.0, -35.0}, {20.0, -20.0, -20.0},
            {20.0, -35.0, -35.0}, {20.0, -50.0, -50.0}
        }), "loudness");
        CHECK_THAT(*measure(res, "loudness.loudnessRangeLu"), WithinAbs(15.0, 1.0));
    }
    // Steady tone has 0.0 LU range.
    {
        const auto res = analyze(make_stereo(ref_rate, {{10.0, -23.0, -23.0}}), "loudness");
        CHECK_THAT(*measure(res, "loudness.loudnessRangeLu"), WithinAbs(0.0, 0.1));
    }
}

TEST_CASE("Independent validation: ITU-R BS.1770-4 Annex 2 and EBU Tech 3341 true peak", "[audio]") {
    // EBU Tech 3341 tolerance for 4x oversampled true peak: +0.2 / -0.4 dB relative to true analog peak.
    const auto check_ebu_tp = [](double measured, double expected) {
        CHECK(measured >= expected - 0.4);
        CHECK(measured <= expected + 0.2);
    };

    for (const auto& [label, freq, phase_rad, expected_sample_drop] : std::array<std::tuple<const char*, double, double, double>, 5>{{
        {"1 kHz @ 0 deg", 1000.0, 0.0, 0.0},
        {"fs/4 @ 45 deg", ref_rate / 4.0, std::numbers::pi / 4.0, -3.0103},
        {"fs/4 @ 0 deg", ref_rate / 4.0, 0.0, 0.0},
        {"fs/6 @ 30 deg", ref_rate / 6.0, std::numbers::pi / 6.0, 0.0},
        {"fs/8 @ 22.5 deg", ref_rate / 8.0, std::numbers::pi / 8.0, -0.6877},
    }}) {
        INFO(label);
        const double target_db = -6.0206;
        const auto res = analyze(make_stereo(ref_rate, {{1.0, target_db, target_db, freq, phase_rad}}), "loudness");
        CHECK_THAT(*measure(res, "loudness.samplePeakDbfs"), WithinAbs(target_db + expected_sample_drop, 0.05));
        check_ebu_tp(*measure(res, "loudness.truePeakDbtp"), target_db);
    }

    // Classic inter-sample overshoot: two consecutive +0.9 samples surrounded by zeros.
    // Ideal band-limited reconstruction at t = 0.5 between them is 0.9 * 2 * sinc(0.5) = 0.9 * 4 / pi = 1.1459 (+1.183 dBTP).
    OfflineAudio pulse{ref_rate, {}, std::vector<std::int16_t>(ref_rate * 2, 0), true};
    const auto mid = ref_rate / 2;
    const auto s = to_pcm16(0.9);
    pulse.stereo[2 * mid] = s;
    pulse.stereo[2 * mid + 1] = s;
    pulse.stereo[2 * (mid + 1)] = s;
    pulse.stereo[2 * (mid + 1) + 1] = s;
    const auto res = analyze(pulse, "loudness");
    const double ideal_dbtp = 20.0 * std::log10(0.9 * 4.0 / std::numbers::pi);
    CHECK_THAT(*measure(res, "loudness.samplePeakDbfs"), WithinAbs(20.0 * std::log10(0.9), 0.02));
    check_ebu_tp(*measure(res, "loudness.truePeakDbtp"), ideal_dbtp);
    CHECK(*measure(res, "loudness.truePeakDbtp") > *measure(res, "loudness.samplePeakDbfs") + 1.8);
}

TEST_CASE("Independent validation: FFT bands against naive DFT and analytic references", "[audio]") {
    // 1. Exact naive O(N^2) DFT on a single 4096-sample composite frame (zero shared FFT code).
    constexpr std::size_t n = 4096;
    OfflineAudio composite{ref_rate, {}, {}, true};
    composite.stereo.reserve(n * 2);
    std::mt19937 rng(42);
    std::normal_distribution<double> noise(0.0, 0.04);
    for (std::size_t i = 0; i < n; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(ref_rate);
        const double l = 0.25 * std::sin(2.0 * std::numbers::pi * 90.0 * t) +
                         0.20 * std::sin(2.0 * std::numbers::pi * 720.0 * t + 0.4) +
                         0.15 * std::sin(2.0 * std::numbers::pi * 5500.0 * t + 1.1) + noise(rng);
        const double r = 0.20 * std::sin(2.0 * std::numbers::pi * 180.0 * t + 0.2) +
                         0.18 * std::sin(2.0 * std::numbers::pi * 3100.0 * t + 0.7) +
                         0.12 * std::sin(2.0 * std::numbers::pi * 14000.0 * t + 2.0) + noise(rng);
        composite.stereo.push_back(to_pcm16(l));
        composite.stereo.push_back(to_pcm16(r));
    }

    // Independent Hann window and naive O(N^2) DFT on the exact quantized PCM16 samples.
    std::vector<double> wl(n), wr(n);
    double w_ms = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n));
        w_ms += w * w;
        wl[i] = from_pcm16(composite.stereo[2 * i]) * w;
        wr[i] = from_pcm16(composite.stereo[2 * i + 1]) * w;
    }
    w_ms /= static_cast<double>(n);
    const double parseval = 2.0 / (static_cast<double>(n) * static_cast<double>(n) * w_ms);

    std::array<double, ref_bands.size()> ref_power{};
    double ref_weighted = 0.0, ref_total = 0.0;
    for (std::size_t k = 1; k < n / 2; ++k) {
        const double freq = static_cast<double>(k) * static_cast<double>(ref_rate) / static_cast<double>(n);
        if (freq < 20.0 || freq >= 20000.0) continue;
        const double step = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n);
        const std::complex<double> rot(std::cos(step), std::sin(step));
        std::complex<double> e(1.0, 0.0), xl(0.0, 0.0), xr(0.0, 0.0);
        for (std::size_t i = 0; i < n; ++i) {
            xl += wl[i] * e;
            xr += wr[i] * e;
            e *= rot;
        }
        const double pl = std::norm(xl) * parseval;
        const double pr = std::norm(xr) * parseval;
        ref_weighted += freq * (pl + pr);
        ref_total += pl + pr;
        for (std::size_t b = 0; b < ref_bands.size(); ++b) {
            if (freq >= ref_bands[b].low && freq < ref_bands[b].high)
                ref_power[b] += 0.5 * (pl + pr);
        }
    }
    const auto dft_result = analyze(composite, "bands");
    double xs = 0, ys = 0, xx = 0, xy = 0;
    for (std::size_t b = 0; b < ref_bands.size(); ++b) {
        const double ref_db = 10.0 * std::log10(ref_power[b] / 0.5);
        const auto got = measure(dft_result, "bands." + std::string(ref_bands[b].name));
        INFO("Band " << ref_bands[b].name);
        REQUIRE(got.has_value());
        CHECK_THAT(*got, WithinAbs(ref_db, 1e-6));
        const double x = std::log2(std::sqrt(ref_bands[b].low * ref_bands[b].high));
        xs += x; ys += ref_db; xx += x * x; xy += x * ref_db;
    }
    CHECK_THAT(*measure(dft_result, "bands.centroidHz"), WithinAbs(ref_weighted / ref_total, 1e-5));
    const double ref_tilt = (10.0 * xy - xs * ys) / (10.0 * xx - xs * xs);
    CHECK_THAT(*measure(dft_result, "bands.tiltDbPerOctave"), WithinAbs(ref_tilt, 1e-6));

    // 2. Analytic single-tone validation across all ten named bands.
    constexpr std::array<double, 10> tone_hz{40, 90, 180, 350, 700, 1400, 3000, 6000, 10000, 16000};
    for (std::size_t b = 0; b < ref_bands.size(); ++b) {
        INFO("Single tone in " << ref_bands[b].name << " at " << tone_hz[b] << " Hz");
        const auto res = analyze(make_stereo(ref_rate, {{1.0, -12.0, -12.0, tone_hz[b]}}), "bands");
        CHECK_THAT(*measure(res, "bands." + std::string(ref_bands[b].name)), WithinAbs(-12.0, 0.15));
        CHECK_THAT(*measure(res, "bands.centroidHz"), WithinAbs(tone_hz[b], 15.0));
    }

    // 3. Analytic band-limited noise: 60 equal-amplitude random-phase sinusoids inside mid (560..940 Hz).
    // Exact mean-square power is M * (A^2 / 2); target -10.0 dB re full-scale sine => M * A^2 = 10^(-1).
    {
        constexpr int count = 60;
        const double amp = std::sqrt(std::pow(10.0, -10.0 / 10.0) / static_cast<double>(count));
        std::mt19937 phase_rng(123);
        std::uniform_real_distribution<double> phase_dist(0.0, 2.0 * std::numbers::pi);
        std::vector<double> phases(count);
        for (auto& ph : phases) ph = phase_dist(phase_rng);

        OfflineAudio bln{ref_rate, {}, {}, true};
        const std::size_t frames = ref_rate * 2;
        bln.stereo.reserve(frames * 2);
        for (std::size_t i = 0; i < frames; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(ref_rate);
            double sample = 0.0;
            for (int m = 0; m < count; ++m) {
                const double f = 560.0 + (380.0 * static_cast<double>(m)) / static_cast<double>(count - 1);
                sample += amp * std::sin(2.0 * std::numbers::pi * f * t + phases[static_cast<std::size_t>(m)]);
            }
            const auto q = to_pcm16(sample);
            bln.stereo.push_back(q);
            bln.stereo.push_back(q);
        }
        const auto res = analyze(bln, "bands");
        CHECK_THAT(*measure(res, "bands.mid"), WithinAbs(-10.0, 0.15));
        CHECK(*measure(res, "bands.bass") < -55.0);
        CHECK(*measure(res, "bands.presence") < -55.0);
        CHECK_THAT(*measure(res, "bands.centroidHz"), WithinAbs(750.0, 15.0));
    }

    // 4. Analytic spectral tilt: one tone at each band's geometric center with exact slope in dB/octave.
    for (const double slope : {-3.0, 2.0}) {
        INFO("Analytic tilt " << slope << " dB/oct");
        OfflineAudio tilted{ref_rate, {}, {}, true};
        const std::size_t frames = ref_rate * 2;
        tilted.stereo.reserve(frames * 2);
        std::array<double, 10> freqs{}, amps{};
        for (std::size_t b = 0; b < ref_bands.size(); ++b) {
            freqs[b] = std::sqrt(ref_bands[b].low * ref_bands[b].high);
            const double db = -24.0 + slope * std::log2(freqs[b] / 1000.0);
            amps[b] = db_to_amp(db);
        }
        for (std::size_t i = 0; i < frames; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(ref_rate);
            double x = 0.0;
            for (std::size_t b = 0; b < ref_bands.size(); ++b)
                x += amps[b] * std::sin(2.0 * std::numbers::pi * freqs[b] * t + static_cast<double>(b) * 0.7);
            const auto q = to_pcm16(x);
            tilted.stereo.push_back(q);
            tilted.stereo.push_back(q);
        }
        const auto res = analyze(tilted, "bands");
        CHECK_THAT(*measure(res, "bands.tiltDbPerOctave"), WithinAbs(slope, 0.15));
    }

    // 5. Nyquist availability at 8 kHz: bands at or above 4 kHz return null.
    {
        const auto res = analyze(make_stereo(8'000, {{1.0, -12.0, -12.0, 700.0}}), "bands");
        CHECK_THAT(*measure(res, "bands.mid"), WithinAbs(-12.0, 0.2));
        CHECK_FALSE(measure(res, "bands.brilliance"));
        CHECK_FALSE(measure(res, "bands.air"));
        CHECK_FALSE(measure(res, "bands.highAir"));
    }
}

TEST_CASE("Independent validation: stereo correlation, width and mono loss closed-form cases", "[audio]") {
    constexpr double level_db = -12.0;
    const double amp = db_to_amp(level_db);

    // 1. Identical channels (L = R): correlation = +1, width = 0, mid = -12 dB, side = null, monoLoss = 0.
    {
        const auto res = analyze(make_stereo(ref_rate, {{2.0, level_db, level_db, 1000.0}}), "stereo");
        CHECK_THAT(*measure(res, "stereo.correlation"), WithinAbs(1.0, 1e-4));
        CHECK_THAT(*measure(res, "stereo.width"), WithinAbs(0.0, 1e-4));
        CHECK_THAT(*measure(res, "stereo.midDb"), WithinAbs(level_db, 0.05));
        CHECK_FALSE(measure(res, "stereo.sideDb"));
        CHECK_THAT(*measure(res, "stereo.monoLossLu"), WithinAbs(0.0, 0.01));
        CHECK_THAT(*measure(res, "stereo.correlation.upperMid"), WithinAbs(1.0, 1e-3));
    }

    // 2. Inverted channels (R = -L): correlation = -1, width = 1, mid = null, side = -12 dB, monoLoss = null.
    {
        const auto res = analyze(make_stereo(ref_rate, {{2.0, level_db, level_db, 1000.0, 0.0, true}}), "stereo");
        CHECK_THAT(*measure(res, "stereo.correlation"), WithinAbs(-1.0, 1e-4));
        CHECK_THAT(*measure(res, "stereo.width"), WithinAbs(1.0, 1e-4));
        // Documented PCM16 normalization (+32767 / -32768) leaves ~-102.3 dB residual mid energy on exact -L.
        const auto mid = measure(res, "stereo.midDb");
        CHECK((!mid || *mid < level_db - 95.0));
        CHECK_THAT(*measure(res, "stereo.sideDb"), WithinAbs(level_db, 0.05));
        CHECK_FALSE(measure(res, "stereo.monoLossLu"));
        CHECK_THAT(*measure(res, "stereo.correlation.upperMid"), WithinAbs(-1.0, 1e-3));
    }

    // 3. Exact quadrature decorrelation (L = cos, R = sin at 1 kHz): zero variance closed form!
    // correlation = 0, width = 0.5, midDb = sideDb = level - 3.0103 dB, monoLoss = 10 log10(2) = 3.0103 LU.
    {
        OfflineAudio quad{ref_rate, {}, {}, true};
        for (std::size_t i = 0; i < ref_rate * 2; ++i) {
            const double angle = 2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / static_cast<double>(ref_rate);
            quad.stereo.push_back(to_pcm16(amp * std::cos(angle)));
            quad.stereo.push_back(to_pcm16(amp * std::sin(angle)));
        }
        const auto res = analyze(quad, "stereo");
        CHECK_THAT(*measure(res, "stereo.correlation"), WithinAbs(0.0, 1e-3));
        CHECK_THAT(*measure(res, "stereo.width"), WithinAbs(0.5, 1e-3));
        CHECK_THAT(*measure(res, "stereo.midDb"), WithinAbs(level_db - 3.0103, 0.05));
        CHECK_THAT(*measure(res, "stereo.sideDb"), WithinAbs(level_db - 3.0103, 0.05));
        CHECK_THAT(*measure(res, "stereo.monoLossLu"), WithinAbs(3.0103, 0.02));
        CHECK_THAT(*measure(res, "stereo.correlation.upperMid"), WithinAbs(0.0, 1e-3));
    }

    // 4. Hard-panned left (L = sine, R = 0) and hard-panned right (L = 0, R = sine):
    // correlation = null, width = 0.5, midDb = sideDb = level - 6.0206 dB, monoLoss = 3.0103 LU.
    for (const bool right_only : {false, true}) {
        INFO((right_only ? "Hard right" : "Hard left"));
        const auto res = analyze(make_stereo(ref_rate, {
            {2.0, right_only ? -300.0 : level_db, right_only ? level_db : -300.0, 1000.0}
        }), "stereo");
        CHECK_FALSE(measure(res, "stereo.correlation"));
        CHECK_THAT(*measure(res, "stereo.width"), WithinAbs(0.5, 1e-4));
        CHECK_THAT(*measure(res, "stereo.midDb"), WithinAbs(level_db - 6.0206, 0.05));
        CHECK_THAT(*measure(res, "stereo.sideDb"), WithinAbs(level_db - 6.0206, 0.05));
        CHECK_THAT(*measure(res, "stereo.monoLossLu"), WithinAbs(3.0103, 0.02));
    }

    // 5. Constant-power panned at arbitrary angles theta: L = A cos(theta) x, R = A sin(theta) x.
    for (const double theta : {std::numbers::pi / 8.0, std::numbers::pi / 6.0, std::numbers::pi / 3.0}) {
        INFO("Pan angle theta = " << theta);
        const double l_db = level_db + 20.0 * std::log10(std::cos(theta));
        const double r_db = level_db + 20.0 * std::log10(std::sin(theta));
        const auto res = analyze(make_stereo(ref_rate, {{2.0, l_db, r_db, 1000.0}}), "stereo");
        const double s2 = std::sin(2.0 * theta);
        const double expected_width = (1.0 - s2) / 2.0;
        const double expected_mid_db = level_db + 10.0 * std::log10((1.0 + s2) / 4.0);
        const double expected_side_db = level_db + 10.0 * std::log10((1.0 - s2) / 4.0);
        const double expected_loss = 10.0 * std::log10(2.0 / (1.0 + s2));
        CHECK_THAT(*measure(res, "stereo.correlation"), WithinAbs(1.0, 1e-3));
        CHECK_THAT(*measure(res, "stereo.width"), WithinAbs(expected_width, 1e-3));
        CHECK_THAT(*measure(res, "stereo.midDb"), WithinAbs(expected_mid_db, 0.05));
        CHECK_THAT(*measure(res, "stereo.sideDb"), WithinAbs(expected_side_db, 0.05));
        CHECK_THAT(*measure(res, "stereo.monoLossLu"), WithinAbs(expected_loss, 0.02));
    }

    // 6. Controlled partial correlation rho in {+0.5, -0.5} via orthogonal quadrature basis.
    for (const double rho : {0.5, -0.5}) {
        INFO("Partial correlation rho = " << rho);
        const double ortho = std::sqrt(1.0 - rho * rho);
        OfflineAudio partial{ref_rate, {}, {}, true};
        for (std::size_t i = 0; i < ref_rate * 2; ++i) {
            const double angle = 2.0 * std::numbers::pi * 1000.0 * static_cast<double>(i) / static_cast<double>(ref_rate);
            const double c = std::cos(angle), s = std::sin(angle);
            partial.stereo.push_back(to_pcm16(amp * c));
            partial.stereo.push_back(to_pcm16(amp * (rho * c + ortho * s)));
        }
        const auto res = analyze(partial, "stereo");
        CHECK_THAT(*measure(res, "stereo.correlation"), WithinAbs(rho, 1e-3));
        CHECK_THAT(*measure(res, "stereo.width"), WithinAbs((1.0 - rho) / 2.0, 1e-3));
        CHECK_THAT(*measure(res, "stereo.monoLossLu"), WithinAbs(10.0 * std::log10(2.0 / (1.0 + rho)), 0.02));
    }

    // 7. Split-band stereo: mono bass (90 Hz) + inverted upperMid (1400 Hz).
    {
        OfflineAudio split{ref_rate, {}, {}, true};
        for (std::size_t i = 0; i < ref_rate * 2; ++i) {
            const double t = static_cast<double>(i) / static_cast<double>(ref_rate);
            const double bass = 0.2 * std::sin(2.0 * std::numbers::pi * 90.0 * t);
            const double high = 0.2 * std::sin(2.0 * std::numbers::pi * 1400.0 * t);
            split.stereo.push_back(to_pcm16(bass + high));
            split.stereo.push_back(to_pcm16(bass - high));
        }
        const auto res = analyze(split, "stereo");
        CHECK_THAT(*measure(res, "stereo.correlation.bass"), WithinAbs(1.0, 1e-3));
        CHECK_THAT(*measure(res, "stereo.correlation.upperMid"), WithinAbs(-1.0, 1e-3));
    }
}
