// MIX-003 (#81): verification of compressor makeup gain, kj.limiter (stereo-linked true-peak
// look-ahead limiter with PDC latency), and kj.distortion (4x oversampled shaped distortion).
#include <kj/api.hpp>
#include <kj/asset_media.hpp>
#include <kj/composition.hpp>
#include <kj/listening.hpp>
#include <kj/persistence.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>

#include "../../modules/audio/production_render.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
using Catch::Matchers::WithinAbs;
namespace fs = std::filesystem;

std::int16_t to_pcm16(float x) {
    return static_cast<std::int16_t>(std::lround(std::clamp(static_cast<double>(x), -1.0, 1.0) * 32767.0));
}

double true_peak_dbtp(unsigned rate, const std::vector<float>& left, const std::vector<float>& right) {
    REQUIRE(left.size() == right.size());
    OfflineAudio audio{rate, {}, {}, true};
    audio.stereo.reserve(left.size() * 2);
    for (std::size_t i = 0; i < left.size(); ++i) {
        audio.stereo.push_back(to_pcm16(left[i]));
        audio.stereo.push_back(to_pcm16(right[i]));
    }
    const auto res = listen(audio, parse_listening_analyzers("loudness"), {});
    const auto found = std::ranges::find(res.whole, std::string_view("loudness.truePeakDbtp"), &Measure::name);
    REQUIRE(found != res.whole.end());
    REQUIRE(found->value.has_value());
    return *found->value;
}

std::pair<std::vector<float>, std::vector<float>> run_blocks(
    const InstrumentProvider& provider, const DeviceState& state, unsigned rate,
    const std::vector<float>& in_l, const std::vector<float>& in_r, std::size_t block,
    unsigned* out_latency = nullptr) {
    auto fx = provider.create_processor(state, {rate, static_cast<unsigned>(std::max<std::size_t>(block, 64)), 2, true});
    const auto timing = fx->activate();
    if (out_latency) *out_latency = timing.latency;
    auto l = in_l;
    auto r = in_r;
    for (std::size_t at = 0; at < l.size(); at += block) {
        const auto n = std::min(block, l.size() - at);
        fx->process({}, {}, std::span(l).subspan(at, n), std::span(r).subspan(at, n));
    }
    fx->deactivate();
    return {std::move(l), std::move(r)};
}

std::shared_ptr<const AudioAssetContent> make_impulse_wav(unsigned rate, std::uint32_t frames, std::uint32_t at) {
    const auto path = fs::current_path() / ("dynamics-impulse-" + std::to_string(std::random_device{}()) + ".wav");
    const std::uint32_t data = frames * 2;
    std::vector<std::uint8_t> bytes{'R', 'I', 'F', 'F'};
    const auto u32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
    };
    const auto u16 = [&](std::uint16_t v) {
        bytes.push_back(static_cast<std::uint8_t>(v));
        bytes.push_back(static_cast<std::uint8_t>(v >> 8));
    };
    u32(36 + data);
    for (char c : std::string("WAVEfmt ")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(16);
    u16(1);
    u16(1);
    u32(rate);
    u32(rate * 2);
    u16(2);
    u16(16);
    for (char c : std::string("data")) bytes.push_back(static_cast<std::uint8_t>(c));
    u32(data);
    for (std::uint32_t n = 0; n < frames; ++n) u16(n == at ? std::uint16_t{12000} : std::uint16_t{0});
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    auto content = AssetMedia::import(path);
    std::error_code ignored;
    fs::remove(path, ignored);
    return content;
}

double fold_formula(double x) {
    double t = std::fmod(x + 1.0, 4.0);
    if (t < 0.0) t += 4.0;
    return t <= 2.0 ? (t - 1.0) : (3.0 - t);
}

} // namespace

TEST_CASE("Compressor makeup gain preserves legacy projects sample-identically and applies 0..+24 dB", "[unit][audio][contract]") {
    const auto devices = make_application_devices();
    const auto* comp = devices.processor_effect("kj.compressor");
    REQUIRE(comp != nullptr);

    // Legacy project state stored before makeup existed (4 parameters only).
    DeviceState legacy{"kj.compressor", 1, {{"attack", 0.1}, {"ratio", 0.5}, {"release", 0.2}, {"threshold", 0.4}}};
    const auto effective = devices.effective_effect(legacy);
    const auto* makeup_val = device_value(effective, "makeup");
    REQUIRE(makeup_val != nullptr);
    CHECK(std::get<double>(*makeup_val) == 0.0);

    // Prepare test signal and compare legacy state against explicit makeup=0 and against exact un-boosted reference.
    constexpr unsigned rate = 48'000;
    std::vector<float> in_l(4096), in_r(4096);
    for (std::size_t i = 0; i < in_l.size(); ++i) {
        in_l[i] = 0.6f * std::sin(2.0f * std::numbers::pi_v<float> * 220.0f * static_cast<float>(i) / rate);
        in_r[i] = 0.4f * std::cos(2.0f * std::numbers::pi_v<float> * 330.0f * static_cast<float>(i) / rate);
    }

    CHECK(effective.schema == 2);
    CHECK(std::get<double>(*device_value(effective, "ratio")) == 8.5);
    auto explicit_zero = effective;
    for (auto& p : explicit_zero.parameters) if (p.id == "makeup") p.value = 0.0;
    const auto [leg_l, leg_r] = run_blocks(*comp, explicit_zero, rate, in_l, in_r, 256);
    const auto [eff_l, eff_r] = run_blocks(*comp, effective, rate, in_l, in_r, 256);
    CHECK(leg_l == eff_l);
    CHECK(leg_r == eff_r);

    // Independent reference without makeup must match sample-identically.
    {
        const double limit = std::pow(10.0, 3.0 * (0.4 - 1.0));
        const double attack = std::exp(-1.0 / (rate * (0.0001 + 0.05 * 0.1)));
        const double decay = std::exp(-1.0 / (rate * (0.005 + 0.5 * 0.2)));
        double g = 1.0;
        for (std::size_t i = 0; i < in_l.size(); ++i) {
            const double peak = std::max(std::abs(in_l[i]), std::abs(in_r[i]));
            const double target = peak <= limit ? 1.0 : std::pow(peak / limit, 1.0 / (1.0 + 15.0 * 0.5) - 1.0);
            g = target + (g - target) * (target < g ? attack : decay);
            CHECK_THAT(leg_l[i], WithinAbs(in_l[i] * static_cast<float>(g), 1e-6));
            CHECK_THAT(leg_r[i], WithinAbs(in_r[i] * static_cast<float>(g), 1e-6));
        }
    }

    // +12 dB and +24 dB of makeup scale output accurately.
    auto boosted = effective;
    for (auto& p : boosted.parameters)
        if (p.id == "makeup") p.value = 12.0;
    const auto [b12_l, b12_r] = run_blocks(*comp, boosted, rate, in_l, in_r, 256);
    const double expected_12 = std::pow(10.0, 12.0 / 20.0);
    for (std::size_t i = 100; i < in_l.size(); i += 17) {
        CHECK_THAT(b12_l[i], WithinAbs(leg_l[i] * expected_12, 1e-4));
        CHECK_THAT(b12_r[i], WithinAbs(leg_r[i] * expected_12, 1e-4));
    }

    for (auto& p : boosted.parameters)
        if (p.id == "makeup") p.value = 24.0;
    const auto [b24_l, b24_r] = run_blocks(*comp, boosted, rate, in_l, in_r, 256);
    const double expected_24 = std::pow(10.0, 24.0 / 20.0);
    for (std::size_t i = 100; i < in_l.size(); i += 17) {
        CHECK_THAT(b24_l[i], WithinAbs(leg_l[i] * expected_24, 5e-4));
    }
}

TEST_CASE("kj.limiter enforces true-peak ceiling on quarter-rate sine, inter-sample pulse and loud noise", "[audio][contract]") {
    const auto devices = make_application_devices();
    const auto* lim = devices.processor_effect("kj.limiter");
    REQUIRE(lim != nullptr);
    constexpr unsigned rate = 48'000;

    for (const double ceiling_db : {-1.0, -3.0, -6.0}) {
        CAPTURE(ceiling_db);
        auto state = devices.effect_defaults("kj.limiter");
        for (auto& p : state.parameters)
            if (p.id == "ceiling") p.value = ceiling_db;

        // 1. Quarter-rate sine at 45 degrees (sample peaks sit 3 dB below true peak),
        // followed by trailing silence so the limiter processes both the abrupt start and end.
        {
            const std::size_t n = rate; // 1.0 s
            const std::size_t active = (rate * 19) / 20;
            std::vector<float> l(n, 0.0f), r(n, 0.0f);
            for (std::size_t i = 0; i < active; ++i) {
                const float x = 1.5f * std::sin(2.0f * std::numbers::pi_v<float> * (rate / 4.0f) * static_cast<float>(i) / rate +
                                                std::numbers::pi_v<float> / 4.0f);
                l[i] = x;
                r[i] = x;
            }
            const auto [ol, or_] = run_blocks(*lim, state, rate, l, r, 256);
            const double tp = true_peak_dbtp(rate, ol, or_);
            CAPTURE(tp);
            CHECK(tp <= ceiling_db + 0.2);
            CHECK(tp >= ceiling_db - 1.0);
        }

        // 2. Two-sample inter-sample overshoot pulse ([+1.5, +1.5] surrounded by silence).
        {
            const std::size_t n = rate / 2;
            std::vector<float> l(n, 0.0f), r(n, 0.0f);
            l[4000] = 1.5f;
            l[4001] = 1.5f;
            r[8000] = -1.5f;
            r[8001] = -1.5f;
            const auto [ol, or_] = run_blocks(*lim, state, rate, l, r, 256);
            const double tp = true_peak_dbtp(rate, ol, or_);
            CAPTURE(tp);
            CHECK(tp <= ceiling_db + 0.2);
            CHECK(tp >= ceiling_db - 1.5);
        }

        // 3. Loud stereo white noise (peak ~1.5).
        {
            const std::size_t n = rate;
            std::vector<float> l(n), r(n);
            std::mt19937 rng(12345);
            std::uniform_real_distribution<float> dist(-1.5f, 1.5f);
            for (std::size_t i = 0; i < n; ++i) {
                l[i] = dist(rng);
                r[i] = dist(rng);
            }
            const auto [ol, or_] = run_blocks(*lim, state, rate, l, r, 256);
            const double tp = true_peak_dbtp(rate, ol, or_);
            CAPTURE(tp);
            CHECK(tp <= ceiling_db + 0.2);
            CHECK(tp >= ceiling_db - 1.5);
        }
    }
}

TEST_CASE("kj.limiter only delays below ceiling and stays phase-aligned with a dry track in a render", "[audio][contract]") {
    const auto devices = make_application_devices();
    const auto* lim = devices.processor_effect("kj.limiter");
    REQUIRE(lim != nullptr);
    constexpr unsigned rate = 48'000;

    // 1. Below ceiling: output is exact pure delay by timing.latency frames.
    {
        auto state = devices.effect_defaults("kj.limiter"); // ceiling = -1 dBTP (~0.891)
        const std::size_t n = 4096;
        std::vector<float> l(n), r(n);
        for (std::size_t i = 0; i < n; ++i) {
            l[i] = 0.25f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * static_cast<float>(i) / rate);
            r[i] = 0.20f * std::cos(2.0f * std::numbers::pi_v<float> * 660.0f * static_cast<float>(i) / rate);
        }
        unsigned latency = 0;
        const auto [ol, or_] = run_blocks(*lim, state, rate, l, r, 256, &latency);
        REQUIRE(latency > 0);
        for (std::size_t i = 0; i < latency; ++i) {
            CHECK(ol[i] == 0.0f);
            CHECK(or_[i] == 0.0f);
        }
        for (std::size_t i = latency; i < n; ++i) {
            CHECK(ol[i] == l[i - latency]);
            CHECK(or_[i] == r[i - latency]);
        }
    }

    // 2. Render alignment: dry track and limited track hit the exact same sample frame under PDC.
    {
        constexpr unsigned render_rate = 8'000;
        Session session(Project{"Align", 120'000, 1, {}}, devices);
        auto state = session.commit(0, std::array<Command, 3>{
            AdmitAudioAsset{"Click", make_impulse_wav(render_rate, 800, 100)},
            AddTrack{"Limited"},
            AddTrack{"Dry"},
        }).state;
        const auto limited_track = state.project->tracks[0].id;
        const auto dry_track = state.project->tracks[1].id;
        state = session.commit(state.revision, std::array<Command, 3>{
            SetTrackAudio{limited_track, {1}, {0}},
            SetTrackAudio{dry_track, {1}, {0}},
            AddInsert{limited_track.value, "kj.limiter", 0},
        }).state;

        const auto render_left = [&](const Project& proj) {
            RenderConfig cfg{render_rate, {}, true};
            const auto prepared = prepare_production_render(proj, cfg, devices, true, {});
            std::vector<float> out;
            process_production_render(prepared, 256, {}, [&](std::span<const std::int16_t> pcm) {
                for (std::size_t i = 0; i < pcm.size(); i += 2) out.push_back(pcm[i] / 32767.0f);
            });
            return out;
        };

        auto solo_limited = *state.project;
        solo_limited.tracks[0].mix.solo = true;
        auto solo_dry = *state.project;
        solo_dry.tracks[1].mix.solo = true;

        const auto limited_out = render_left(solo_limited);
        const auto dry_out = render_left(solo_dry);
        const auto both_out = render_left(*state.project);

        const auto peak_index = [](const std::vector<float>& v) {
            return static_cast<std::size_t>(std::ranges::max_element(v, {}, [](float x) { return std::abs(x); }) - v.begin());
        };
        const auto idx_lim = peak_index(limited_out);
        const auto idx_dry = peak_index(dry_out);
        const auto idx_both = peak_index(both_out);
        CHECK(idx_lim == idx_dry);
        CHECK(idx_both == idx_dry);
        CHECK(both_out[idx_both] > 1.8f * dry_out[idx_dry]); // Coherent constructive sum, no comb/double-hit.
    }
}

TEST_CASE("kj.distortion curves match formulas at low frequency, tone/output work and curve is non-automatable", "[audio][contract]") {
    const auto devices = make_application_devices();
    const auto* dist = devices.processor_effect("kj.distortion");
    REQUIRE(dist != nullptr);
    constexpr unsigned rate = 48'000;

    // 1. Curve choice parameter is non-automatable; drive, tone, output are automatable.
    {
        Session session(Project{"Auto", 120'000, 1, {}}, devices);
        auto st = session.commit(0, std::array<Command, 2>{AddTrack{"Lead"}, AddInsert{1, "kj.distortion", 0}}).state;
        const auto slot = st.project->tracks[0].inserts[0].id;
        CHECK_THROWS_AS(session.commit(st.revision, std::array<Command, 1>{
            SetAutomation{1, slot, "curve", {{Tick{0}, 0}, {Tick{960}, 1000000}}}}), Error);
        CHECK_NOTHROW(session.commit(st.revision, std::array<Command, 3>{
            SetAutomation{1, slot, "drive", {{Tick{0}, 0}, {Tick{960}, 18'000}}},
            SetAutomation{1, slot, "tone", {{Tick{0}, 1'000'000}, {Tick{960}, 20'000'000}}},
            SetAutomation{1, slot, "output", {{Tick{0}, -12'000}, {Tick{960}, 0}}},
        }));
    }

    // 2. All three curves match their exact formulas on a low-frequency 40 Hz sine.
    const double drive_db = 12.6;
    const double drive_gain = std::pow(10.0, drive_db / 20.0);
    const std::size_t n = 4800; // 4 full cycles of 40 Hz at 48 kHz
    std::vector<float> in_l(n), in_r(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float x = 0.6f * std::sin(2.0f * std::numbers::pi_v<float> * 40.0f * static_cast<float>(i) / rate);
        in_l[i] = x;
        in_r[i] = -x;
    }

    for (std::int32_t curve : {0, 1, 2}) {
        CAPTURE(curve);
        auto state = devices.effect_defaults("kj.distortion");
        for (auto& p : state.parameters) {
            if (p.id == "drive") p.value = drive_db;
            else if (p.id == "curve") p.value = curve;
            else if (p.id == "tone") p.value = 20'000.0;
            else if (p.id == "output") p.value = 0.0;
        }
        unsigned latency = 0;
        const auto [ol, or_] = run_blocks(*dist, state, rate, in_l, in_r, 256, &latency);
        REQUIRE(latency == 12);

        double max_err = 0.0;
        double sum_sq_err = 0.0;
        std::size_t samples = 0;
        // Measure over steady cycles after filter warm-up.
        for (std::size_t i = 1200; i + latency < n; ++i) {
            const double driven = static_cast<double>(in_l[i]) * drive_gain;
            const double expected = curve == 0 ? std::tanh(driven)
                                  : curve == 1 ? std::clamp(driven, -1.0, 1.0)
                                               : fold_formula(driven);
            const double err = std::abs(static_cast<double>(ol[i + latency]) - expected);
            max_err = std::max(max_err, err);
            sum_sq_err += err * err;
            ++samples;
            // Odd symmetry check on inverted right channel.
            CHECK_THAT(or_[i + latency], WithinAbs(-ol[i + latency], 1e-5));
        }
        const double rms_err = std::sqrt(sum_sq_err / static_cast<double>(samples));
        CAPTURE(max_err, rms_err);
        CHECK(rms_err < 0.01);
        if (curve == 0) CHECK(max_err < 1e-3);
    }

    // 3. Tone rolls off highs and output trims level by 12 dB.
    {
        std::vector<float> hi_l(4800), hi_r(4800);
        for (std::size_t i = 0; i < hi_l.size(); ++i) {
            const float x = 0.3f * std::sin(2.0f * std::numbers::pi_v<float> * 6000.0f * static_cast<float>(i) / rate);
            hi_l[i] = x;
            hi_r[i] = x;
        }
        auto open = devices.effect_defaults("kj.distortion");
        auto dark = open;
        for (auto& p : dark.parameters)
            if (p.id == "tone") p.value = 400.0;
        auto quiet = open;
        for (auto& p : quiet.parameters)
            if (p.id == "output") p.value = -12.0;

        const auto rms = [](const std::vector<float>& v) {
            double s = 0.0;
            for (std::size_t i = 1000; i < v.size(); ++i) s += static_cast<double>(v[i]) * v[i];
            return std::sqrt(s / static_cast<double>(v.size() - 1000));
        };
        const double rms_open = rms(run_blocks(*dist, open, rate, hi_l, hi_r, 256).first);
        const double rms_dark = rms(run_blocks(*dist, dark, rate, hi_l, hi_r, 256).first);
        const double rms_quiet = rms(run_blocks(*dist, quiet, rate, hi_l, hi_r, 256).first);
        CHECK(rms_dark < rms_open * 0.2); // 400 Hz LPF attenuates 6 kHz by >14 dB.
        CHECK_THAT(rms_quiet / rms_open, WithinAbs(std::pow(10.0, -12.0 / 20.0), 1e-3));
    }
}

TEST_CASE("kj.limiter, kj.distortion and kj.compressor clear history and are block-size independent", "[audio][contract]") {
    const auto devices = make_application_devices();
    constexpr unsigned rate = 48'000;
    const std::size_t n = 2048;
    std::vector<float> in_l(n), in_r(n);
    std::mt19937 rng(99);
    std::uniform_real_distribution<float> dist(-1.4f, 1.4f);
    for (std::size_t i = 0; i < n; ++i) {
        in_l[i] = dist(rng);
        in_r[i] = dist(rng);
    }

    for (std::string_view id : {"kj.compressor", "kj.limiter", "kj.distortion"}) {
        CAPTURE(std::string(id));
        const auto* provider = devices.processor_effect(id);
        REQUIRE(provider != nullptr);
        auto state = devices.effect_defaults(id);
        if (id == "kj.compressor") {
            for (auto& p : state.parameters)
                if (p.id == "makeup") p.value = 6.0;
        }
        if (id == "kj.distortion") {
            for (auto& p : state.parameters) {
                if (p.id == "curve") p.value = std::int32_t{2};
                if (p.id == "tone") p.value = 3'000.0;
            }
        }

        // 1. Block-size independence across 1, 7, 64, 256, 1024 and whole buffer.
        const auto [ref_l, ref_r] = run_blocks(*provider, state, rate, in_l, in_r, n);
        for (const std::size_t block : {std::size_t{1}, std::size_t{7}, std::size_t{64}, std::size_t{256}, std::size_t{1024}}) {
            CAPTURE(block);
            const auto [bl, br] = run_blocks(*provider, state, rate, in_l, in_r, block);
            REQUIRE(bl.size() == ref_l.size());
            for (std::size_t i = 0; i < n; ++i) {
                CHECK(bl[i] == ref_l[i]);
                CHECK(br[i] == ref_r[i]);
            }
        }

        // 2. clear() removes all history: silence after clear() yields exact zeros, and re-running matches a fresh instance.
        auto fx = provider->create_processor(state, {rate, 256, 2, true});
        fx->activate();
        auto dirty_l = in_l, dirty_r = in_r;
        fx->process({}, {}, dirty_l, dirty_r);
        fx->clear();
        std::vector<float> zero_l(512, 0.0f), zero_r(512, 0.0f);
        fx->process({}, {}, zero_l, zero_r);
        CHECK(std::ranges::all_of(zero_l, [](float x) { return x == 0.0f; }));
        CHECK(std::ranges::all_of(zero_r, [](float x) { return x == 0.0f; }));

        auto replay_l = in_l, replay_r = in_r;
        fx->process({}, {}, replay_l, replay_r);
        CHECK(replay_l == ref_l);
        CHECK(replay_r == ref_r);
        fx->deactivate();
    }
}
