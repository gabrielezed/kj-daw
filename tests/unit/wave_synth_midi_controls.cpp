#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/native/wave_synth.hpp>
#include <kj/render.hpp>
#include <kj/session.hpp>
#include <kj/wave_export.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <random>
#include <span>
#include <sstream>
#include <string>
#include <vector>

namespace {
using namespace kj;
namespace fs = std::filesystem;

void set_param(DeviceState& state, std::string_view id, ParameterValue v) {
    for (auto& p : state.parameters) {
        if (p.id == id) {
            p.value = std::move(v);
            return;
        }
    }
    FAIL("Unknown parameter: " << std::string(id));
}

struct EventItem {
    std::uint64_t frame;
    ProcessorEvent event;
};

ProcessorEvent note_on(unsigned pitch, unsigned velocity, std::uint64_t occ) {
    return {0, pitch, velocity, occ, true, ProcessorEventKind::note};
}

ProcessorEvent note_off(unsigned pitch, std::uint64_t occ) {
    return {0, pitch, 0, occ, false, ProcessorEventKind::note};
}

ProcessorEvent cc_ev(unsigned cc, unsigned val) {
    return {0, cc, val, 0, false, ProcessorEventKind::controller};
}

ProcessorEvent bend_ev(unsigned raw_14bit) {
    return {0, 0, raw_14bit, 0, false, ProcessorEventKind::pitch_bend};
}

ProcessorEvent pressure_ev(unsigned val) {
    return {0, 0, val, 0, false, ProcessorEventKind::pressure};
}

std::pair<std::vector<float>, std::vector<float>> render_schedule(
    const DeviceCatalog& catalog, const DeviceState& state, unsigned rate,
    std::uint64_t total_frames, const std::vector<EventItem>& schedule,
    std::span<const std::size_t> block_sizes) {
    const auto& provider = native::wave_synth();
    auto proc = provider.create_processor(catalog.effective(state), {rate, 512, 2, true});
    proc->prepare({});
    proc->activate();

    std::vector<float> out_l(total_frames, 0.0f);
    std::vector<float> out_r(total_frames, 0.0f);
    std::vector<ProcessorEvent> evs;
    std::size_t bi = 0;
    for (std::uint64_t pos = 0; pos < total_frames;) {
        const std::size_t req = block_sizes[bi % block_sizes.size()];
        ++bi;
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(req, total_frames - pos));
        evs.clear();
        for (const auto& item : schedule) {
            if (item.frame >= pos && item.frame < pos + n) {
                ProcessorEvent e = item.event;
                e.offset = static_cast<unsigned>(item.frame - pos);
                evs.push_back(e);
            }
        }
        const Tick tick{static_cast<std::int64_t>(pos * 1920ull / rate)};
        proc->process({pos, tick, 120000, 4, 4, false, {}}, evs,
                      std::span<float>(out_l.data() + pos, n),
                      std::span<float>(out_r.data() + pos, n));
        pos += n;
    }
    proc->deactivate();
    return {out_l, out_r};
}

std::pair<std::vector<float>, std::vector<float>> render_schedule_fixed(
    const DeviceCatalog& catalog, const DeviceState& state, unsigned rate,
    std::uint64_t total_frames, const std::vector<EventItem>& schedule,
    std::size_t block = 64) {
    const std::array<std::size_t, 1> sizes{block};
    return render_schedule(catalog, state, rate, total_frames, schedule, sizes);
}

// Accurate frequency measurement for a pure sine via rising zero-crossing linear interpolation.
double measure_sine_hz(std::span<const float> signal, unsigned rate) {
    std::vector<double> crossings;
    for (std::size_t i = 1; i < signal.size(); ++i) {
        if (signal[i - 1] <= 0.0f && signal[i] > 0.0f) {
            const double denom = static_cast<double>(signal[i]) - static_cast<double>(signal[i - 1]);
            const double frac = (denom > 0.0) ? (-static_cast<double>(signal[i - 1]) / denom) : 0.0;
            crossings.push_back(static_cast<double>(i - 1) + frac);
        }
    }
    REQUIRE(crossings.size() >= 4u);
    const double cycles = static_cast<double>(crossings.size() - 1u);
    const double span = crossings.back() - crossings.front();
    REQUIRE(span > 0.0);
    return cycles * static_cast<double>(rate) / span;
}

double rms_window(std::span<const float> signal, std::size_t from, std::size_t to) {
    REQUIRE(to > from);
    REQUIRE(to <= signal.size());
    double sum = 0.0;
    for (std::size_t i = from; i < to; ++i) sum += static_cast<double>(signal[i]) * static_cast<double>(signal[i]);
    return std::sqrt(sum / static_cast<double>(to - from));
}

double max_abs_window(std::span<const float> signal, std::size_t from, std::size_t to) {
    REQUIRE(to <= signal.size());
    double peak = 0.0;
    for (std::size_t i = from; i < to; ++i) peak = std::max(peak, static_cast<double>(std::abs(signal[i])));
    return peak;
}

double dft_magnitude_at(std::span<const float> signal, unsigned rate, double freq_hz) {
    double re = 0.0;
    double im = 0.0;
    const double step = 2.0 * std::numbers::pi * freq_hz / static_cast<double>(rate);
    for (std::size_t i = 0; i < signal.size(); ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) /
                                              static_cast<double>(signal.size() - 1u));
        const double x = static_cast<double>(signal[i]) * w;
        const double a = step * static_cast<double>(i);
        re += x * std::cos(a);
        im -= x * std::sin(a);
    }
    return std::hypot(re, im) / static_cast<double>(signal.size());
}

TEST_CASE("Wave Synth pitch bend lands within 1 cent and moves every sounding voice", "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();
    constexpr unsigned rate = 48000;

    auto make_sine = [&](std::int32_t bend_range) {
        auto st = catalog.defaults(provider.id);
        set_param(st, "osc1-wave", std::int32_t{0}); // Sine
        set_param(st, "filter-type", std::int32_t{0}); // Off
        set_param(st, "amp-attack", 0.0);
        set_param(st, "amp-sustain", 100.0);
        set_param(st, "level", 0.0);
        set_param(st, "bend-range", bend_range);
        return st;
    };

    // Full bend up and down within 1 cent for ranges 2, 12, and 48 st (from A3 = MIDI 57 = 220 Hz).
    for (const std::int32_t range : {2, 12, 48}) {
        const auto st = make_sine(range);
        // Full up: 16383 -> +8191/8192 * range semitones (~ -0.012% * range from exact +range, well under 1 cent for <= 48 st)
        {
            const std::vector<EventItem> ev{
                {0, note_on(57, 127, 1)},
                {100, bend_ev(16383)},
            };
            const auto [l, r] = render_schedule_fixed(catalog, st, rate, 12000, ev);
            const double measured = measure_sine_hz(std::span<const float>(l).subspan(2000, 9000), rate);
            const double expected = 220.0 * std::pow(2.0, static_cast<double>(range) / 12.0);
            const double cents = std::abs(1200.0 * std::log2(measured / expected));
            INFO("bend-range=" << range << " up measured=" << measured << " expected=" << expected << " cents=" << cents);
            CHECK(cents < 1.0);
        }
        // Full down: 0 -> -range semitones (use A5 = MIDI 81 = 880 Hz so -48 st = 55 Hz has plenty of cycles)
        {
            const std::vector<EventItem> ev{
                {0, note_on(81, 127, 1)},
                {100, bend_ev(0)},
            };
            const auto [l, r] = render_schedule_fixed(catalog, st, rate, 20000, ev);
            const double measured = measure_sine_hz(std::span<const float>(l).subspan(2000, 17000), rate);
            const double expected = 880.0 * std::pow(2.0, -static_cast<double>(range) / 12.0);
            const double cents = std::abs(1200.0 * std::log2(measured / expected));
            INFO("bend-range=" << range << " down measured=" << measured << " expected=" << expected << " cents=" << cents);
            CHECK(cents < 1.0);
        }
    }

    // bend-range = 0 ignores pitch bend completely.
    {
        const auto st = make_sine(0);
        const auto plain = render_schedule_fixed(catalog, st, rate, 4096, {{0, note_on(60, 127, 1)}});
        const auto bent = render_schedule_fixed(catalog, st, rate, 4096,
                                                {{0, note_on(60, 127, 1)}, {100, bend_ev(16383)}});
        CHECK(plain.first == bent.first);
        CHECK(plain.second == bent.second);
    }

    // Polyphonic chord: a single bend moves every sounding voice simultaneously.
    {
        const auto st = make_sine(12);
        const std::vector<EventItem> ev{
            {0, note_on(57, 127, 1)}, // A3 (220 Hz) -> A4 (440 Hz)
            {0, note_on(64, 127, 2)}, // E4 (329.63 Hz) -> E5 (659.26 Hz)
            {0, note_on(69, 127, 3)}, // A4 (440 Hz) -> A5 (880 Hz)
            {128, bend_ev(16383)},
        };
        const auto [l, r] = render_schedule_fixed(catalog, st, rate, 12000, ev);
        const auto steady = std::span<const float>(l).subspan(2000, 8192);
        const double at_220 = dft_magnitude_at(steady, rate, 220.0);
        const double at_330 = dft_magnitude_at(steady, rate, 329.6275569);
        const double at_440 = dft_magnitude_at(steady, rate, 440.0);
        const double at_659 = dft_magnitude_at(steady, rate, 659.2551138);
        const double at_880 = dft_magnitude_at(steady, rate, 880.0);
        CHECK(at_440 > 0.05);
        CHECK(at_659 > 0.05);
        CHECK(at_880 > 0.05);
        CHECK(at_220 < 0.005);
        CHECK(at_330 < 0.005);
    }
}

TEST_CASE("Wave Synth sustain pedal holds, re-strikes, obeys Mono/Legato priority, and survives 10000 random events",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();
    constexpr unsigned rate = 48000;

    auto make_patch = [&](std::int32_t play_mode) {
        auto st = catalog.defaults(provider.id);
        set_param(st, "osc1-wave", std::int32_t{0}); // Sine
        set_param(st, "filter-type", std::int32_t{0});
        set_param(st, "amp-attack", 0.0);
        set_param(st, "amp-sustain", 100.0);
        set_param(st, "amp-release", 10.0); // ~480 frames
        set_param(st, "level", 0.0);
        set_param(st, "play-mode", play_mode);
        return st;
    };

    // Threshold: 63 is up, 64 is down.
    {
        const auto st = make_patch(0); // Poly
        const auto up = render_schedule_fixed(catalog, st, rate, 8000, {
            {0, cc_ev(64, 63)},
            {0, note_on(60, 127, 1)},
            {1000, note_off(60, 1)},
        });
        const auto down = render_schedule_fixed(catalog, st, rate, 8000, {
            {0, cc_ev(64, 64)},
            {0, note_on(60, 127, 1)},
            {1000, note_off(60, 1)},
            {5000, cc_ev(64, 63)},
        });
        // With pedal at 63, note is silent well before frame 3000.
        CHECK(max_abs_window(up.first, 3000, 4500) < 1e-4);
        // With pedal at 64, note still rings strongly at 3000..4500 and decays after pedal rises at 5000.
        CHECK(rms_window(down.first, 3000, 4500) > 0.2);
        CHECK(max_abs_window(down.first, 7000, 8000) < 1e-4);
    }

    // Re-striking the same pitch while waiting on pedal releases the waiting voice cleanly.
    {
        auto st = make_patch(0); // Poly
        set_param(st, "voices", std::int32_t{2});
        const std::vector<EventItem> ev{
            {0, cc_ev(64, 127)},
            {0, note_on(60, 127, 1)},
            {500, note_off(60, 1)},
            {1000, note_on(60, 127, 2)}, // Releases waiting voice 1, starts voice 2
            {1500, note_off(60, 2)},
            {2000, note_on(60, 127, 3)}, // Releases waiting voice 2, starts voice 3
            {2500, note_off(60, 3)},
            {3000, cc_ev(64, 0)},
        };
        const auto [l, r] = render_schedule_fixed(catalog, st, rate, 7000, ev);
        CHECK(rms_window(l, 2100, 2900) > 0.2);
        // After pedal rises at 3000, the release finishes well before 5500 (no double-stacked stuck voice).
        CHECK(max_abs_window(l, 5500, 7000) < 1e-4);
    }

    // Mono & Legato: a waiting key does NOT take the pitch back from a held key.
    for (const std::int32_t mode : {1, 2}) {
        const auto st = make_patch(mode);
        const std::vector<EventItem> ev{
            {0, cc_ev(64, 127)},
            {0, note_on(57, 127, 1)},      // A3 = 220 Hz
            {1000, note_off(57, 1)},       // Now waiting on sustain
            {1500, note_on(69, 127, 2)},   // A4 = 440 Hz held
            {2500, cc_ev(64, 0)},          // Pedal rises while A4 is held: must stay at 440 Hz!
            {7000, note_off(69, 2)},
        };
        const auto [l, r] = render_schedule_fixed(catalog, st, rate, 10000, ev);
        const double hz_after_pedal_up = measure_sine_hz(std::span<const float>(l).subspan(3000, 3500), rate);
        INFO("mode=" << mode << " hz=" << hz_after_pedal_up);
        CHECK(std::abs(1200.0 * std::log2(hz_after_pedal_up / 440.0)) < 2.0);
        // After releasing A4 at 7000, voice decays to silence.
        CHECK(max_abs_window(l, 9000, 10000) < 1e-4);
    }

    // 10,000 random note and pedal events leave zero stuck voices across Poly, Mono, and Legato.
    for (const std::int32_t mode : {0, 1, 2}) {
        const auto st = make_patch(mode);
        auto proc = provider.create_processor(catalog.effective(st), {rate, 128, 2, true});
        proc->prepare({});
        proc->activate();

        std::mt19937 rng(0x5A17u + static_cast<unsigned>(mode));
        std::array<std::uint64_t, 128> held_occ{};
        std::uint64_t next_occ = 1;
        std::uint64_t frame = 0;
        std::array<float, 64> l{}, r{};
        std::vector<ProcessorEvent> evs;

        for (int step = 0; step < 10000; ++step) {
            evs.clear();
            const auto action = static_cast<unsigned>(rng() % 100u);
            if (action < 15u) {
                // Pedal event
                evs.push_back(cc_ev(64, (rng() % 2u) ? 127u : 0u));
            } else {
                const unsigned pitch = 36u + static_cast<unsigned>(rng() % 48u);
                if (held_occ[pitch] == 0) {
                    const std::uint64_t occ = next_occ++;
                    held_occ[pitch] = occ;
                    evs.push_back(note_on(pitch, 40u + static_cast<unsigned>(rng() % 88u), occ));
                } else {
                    evs.push_back(note_off(pitch, held_occ[pitch]));
                    held_occ[pitch] = 0;
                }
            }
            // Advance 16 frames per event (10,000 events = 160,000 frames = ~3.3 s of dense torture).
            proc->process({frame, Tick{0}, 120000, 4, 4, false, {}}, evs,
                          std::span<float>(l.data(), 16), std::span<float>(r.data(), 16));
            frame += 16;
            for (std::size_t i = 0; i < 16; ++i) {
                REQUIRE(std::isfinite(l[i]));
                REQUIRE(std::isfinite(r[i]));
            }
        }
        // Release all still-held notes and lift sustain pedal.
        evs.clear();
        for (unsigned pitch = 0; pitch < 128u; ++pitch) {
            if (held_occ[pitch] != 0) {
                evs.push_back(note_off(pitch, held_occ[pitch]));
                held_occ[pitch] = 0;
            }
        }
        evs.push_back(cc_ev(64, 0));
        proc->process({frame, Tick{0}, 120000, 4, 4, false, {}}, evs, l, r);
        frame += 64;
        // Let 10 ms release decay fully (~100 ms = 4800 frames).
        for (int b = 0; b < 80; ++b) {
            proc->process({frame, Tick{0}, 120000, 4, 4, false, {}}, {}, l, r);
            frame += 64;
        }
        // Final block must be exact silence (no stuck voice).
        proc->process({frame, Tick{0}, 120000, 4, 4, false, {}}, {}, l, r);
        double peak = 0.0;
        for (std::size_t i = 0; i < 64; ++i) {
            peak = std::max(peak, static_cast<double>(std::abs(l[i])));
            peak = std::max(peak, static_cast<double>(std::abs(r[i])));
        }
        INFO("mode=" << mode << " residual peak after 10000 random events=" << peak);
        CHECK(peak == 0.0);
        proc->deactivate();
    }
}

TEST_CASE("Wave Synth CC 7 volume, CC 11 expression, CC 1 mod wheel, pressure and reset()",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();
    constexpr unsigned rate = 48000;

    auto base = catalog.defaults(provider.id);
    set_param(base, "osc1-wave", std::int32_t{0}); // Sine
    set_param(base, "filter-type", std::int32_t{0});
    set_param(base, "amp-attack", 0.0);
    set_param(base, "amp-sustain", 100.0);
    set_param(base, "level", 0.0);

    // CC 7 and CC 11 multiply level by (value / 127)^2 each, with smooth ramping.
    const auto full = render_schedule_fixed(catalog, base, rate, 4096, {{0, note_on(60, 127, 1)}});
    const double ref_rms = rms_window(full.first, 1000, 3500);
    REQUIRE(ref_rms > 0.3);

    auto measure_cc_gain = [&](unsigned cc7, unsigned cc11) {
        const auto out = render_schedule_fixed(catalog, base, rate, 4096, {
            {0, note_on(60, 127, 1)},
            {128, cc_ev(7, cc7)},
            {128, cc_ev(11, cc11)},
        });
        // Check click-free transition across the ramp at frame 128..256
        float max_step = 0.0f;
        for (std::size_t i = 128; i < 256; ++i) max_step = std::max(max_step, std::abs(out.first[i] - out.first[i - 1]));
        CHECK(max_step < 0.08f);
        return rms_window(out.first, 1000, 3500) / ref_rms;
    };

    const double q = std::pow(64.0 / 127.0, 2.0);
    CHECK(measure_cc_gain(127, 127) == Catch::Approx(1.0).margin(1e-3));
    CHECK(measure_cc_gain(64, 127) == Catch::Approx(q).margin(2e-3));
    CHECK(measure_cc_gain(127, 64) == Catch::Approx(q).margin(2e-3));
    CHECK(measure_cc_gain(64, 64) == Catch::Approx(q * q).margin(2e-3));
    CHECK(measure_cc_gain(0, 127) == Catch::Approx(0.0).margin(1e-6));
    CHECK(measure_cc_gain(127, 0) == Catch::Approx(0.0).margin(1e-6));

    // Mod wheel (source 8) and Pressure (source 9) modulate matrix targets from 0 to 1.
    for (const int src : {8, 9}) {
        auto st = base;
        set_param(st, "mod1-source", std::int32_t{src});
        set_param(st, "mod1-target", std::int32_t{0}); // All pitch (+12 st at amount 50% -> +24 st at 100%)
        set_param(st, "mod1-amount", 50.0); // 0.5 * 24 st = +12 st = +1 octave
        const ProcessorEvent ctrl = (src == 8) ? cc_ev(1, 127) : pressure_ev(127);
        const auto [l, r] = render_schedule_fixed(catalog, st, rate, 12000, {
            {0, note_on(57, 127, 1)}, // A3 = 220 Hz
            {128, ctrl},
        });
        const double hz = measure_sine_hz(std::span<const float>(l).subspan(2000, 9000), rate);
        INFO("source=" << src << " measured_hz=" << hz);
        CHECK(std::abs(1200.0 * std::log2(hz / 440.0)) < 1.0);
    }

    // reset() returns all controls to rest (matches a fresh processor).
    {
        auto st = base;
        set_param(st, "bend-range", std::int32_t{12});
        set_param(st, "mod1-source", std::int32_t{8});
        set_param(st, "mod1-target", std::int32_t{0});
        set_param(st, "mod1-amount", 50.0);
        set_param(st, "mod2-source", std::int32_t{9});
        set_param(st, "mod2-target", std::int32_t{19}); // Amp
        set_param(st, "mod2-amount", -50.0);

        auto fresh = provider.create_processor(catalog.effective(st), {rate, 256, 2, true});
        fresh->prepare({});
        fresh->activate();
        auto dirty = provider.create_processor(catalog.effective(st), {rate, 256, 2, true});
        dirty->prepare({});
        dirty->activate();

        std::array<float, 256> dl{}, dr{};
        const std::array<ProcessorEvent, 7> disturb{{
            note_on(60, 127, 1),
            bend_ev(16000),
            cc_ev(64, 127),
            cc_ev(7, 30),
            cc_ev(11, 40),
            cc_ev(1, 120),
            pressure_ev(110),
        }};
        dirty->process({0, Tick{0}, 120000, 4, 4, false, {}}, disturb, dl, dr);
        dirty->reset();

        std::vector<float> fl(1024), fr(1024), rl(1024), rr(1024);
        const std::array<ProcessorEvent, 1> on{{note_on(64, 110, 2)}};
        fresh->process({0, Tick{0}, 120000, 4, 4, false, {}}, on, std::span(fl).first(256), std::span(fr).first(256));
        dirty->process({0, Tick{0}, 120000, 4, 4, false, {}}, on, std::span(rl).first(256), std::span(rr).first(256));
        for (std::size_t off = 256; off < 1024; off += 256) {
            fresh->process({off, Tick{0}, 120000, 4, 4, false, {}}, {}, std::span(fl).subspan(off, 256), std::span(fr).subspan(off, 256));
            dirty->process({off, Tick{0}, 120000, 4, 4, false, {}}, {}, std::span(rl).subspan(off, 256), std::span(rr).subspan(off, 256));
        }
        CHECK(fl == rl);
        CHECK(fr == rr);
        fresh->deactivate();
        dirty->deactivate();
    }
}

TEST_CASE("Wave Synth with moving MIDI controls is bit-identical across call sizes 1, 7, 16, 64, 256 and random",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();
    constexpr unsigned rate = 48000;
    constexpr std::uint64_t total = 3200;

    auto st = catalog.defaults(provider.id);
    set_param(st, "osc1-wave", std::int32_t{2}); // Saw
    set_param(st, "osc2-on", true);
    set_param(st, "pm-2-1", 35.0);
    set_param(st, "filter-cutoff", 1800.0);
    set_param(st, "bend-range", std::int32_t{7});
    set_param(st, "mod1-source", std::int32_t{8}); // Mod Wheel
    set_param(st, "mod1-target", std::int32_t{14}); // Cutoff
    set_param(st, "mod1-amount", 65.0);
    set_param(st, "mod2-source", std::int32_t{9}); // Pressure
    set_param(st, "mod2-target", std::int32_t{15}); // Resonance
    set_param(st, "mod2-amount", 55.0);

    const std::vector<EventItem> schedule{
        {0, cc_ev(64, 127)},
        {3, note_on(55, 115, 1)},
        {17, bend_ev(11200)},
        {59, cc_ev(7, 90)},
        {73, cc_ev(11, 105)},
        {111, cc_ev(1, 80)},
        {137, pressure_ev(70)},
        {401, note_on(62, 100, 2)},
        {509, note_off(55, 1)},       // Held by sustain
        {719, bend_ev(3000)},
        {997, cc_ev(1, 127)},
        {1103, pressure_ev(127)},
        {1301, note_off(62, 2)},      // Held by sustain
        {1511, cc_ev(7, 120)},
        {1607, cc_ev(11, 64)},
        {1823, cc_ev(64, 0)},         // Releases both sustained notes
        {2111, bend_ev(8192)},
    };

    const auto ref = render_schedule_fixed(catalog, st, rate, total, schedule, 256);
    CHECK(rms_window(ref.first, 100, 1800) > 0.01);

    for (const std::size_t blk : {std::size_t{1}, std::size_t{7}, std::size_t{16}, std::size_t{64}}) {
        const auto got = render_schedule_fixed(catalog, st, rate, total, schedule, blk);
        INFO("block_size=" << blk);
        CHECK(got.first == ref.first);
        CHECK(got.second == ref.second);
    }

    // Random call sizes
    std::mt19937 rng(0xC0DE1234u);
    std::vector<std::size_t> rand_sizes;
    for (int i = 0; i < 200; ++i) rand_sizes.push_back(1u + (rng() % 137u));
    const auto got_rand = render_schedule(catalog, st, rate, total, schedule, rand_sizes);
    CHECK(got_rand.first == ref.first);
    CHECK(got_rand.second == ref.second);
}

TEST_CASE("Wave Synth excerpt render matches full render and sustain pedal release tail is included in render and WAV export",
          "[contract][audio][export][wave-synth]") {
    const auto catalog = make_application_devices();
    constexpr unsigned rate = 48000;

    // 1. Mid-song excerpt render with moving controllers and sustained note matches full render inside pre-roll.
    {
        Session session(Project{"Wave Synth Excerpt", 120'000, 1, {}}, catalog);
        const auto edit = [&](const std::string& text) {
            std::istringstream in("KJ-EDIT 1\n" + text);
            return session.commit(session.snapshot().revision, read_batch(in));
        };
        const auto added = edit("tracks.add \"Synth\"\nsources.add \"Phrase\" 7680\n");
        const auto track = std::to_string(added.created.front());
        const auto source = std::to_string(added.created_sources.front().value);
        edit("devices.assign-instrument " + track + " \"kj.wave-synth\"\n"
             "devices.set-parameter " + track + " \"filter-cutoff\" \"1200hz\"\n"
             "devices.set-parameter " + track + " \"bend-range\" \"i:7\"\n"
             "devices.set-parameter " + track + " \"mod1-source\" \"i:8\"\n"
             "devices.set-parameter " + track + " \"mod1-target\" \"i:14\"\n"
             "devices.set-parameter " + track + " \"mod1-amount\" \"f:60\"\n"
             "sources.add-note " + source + " 0 960 55 110\n"
             "sources.add-note " + source + " 2880 1920 62 110\n"
             "sources.set-control " + source + " \"cc64\" 0:127,4799:127,4800:0\n"
             "sources.set-control " + source + " \"pitch-bend\" 0:0,2400:4096,5760:-4096\n"
             "sources.set-control " + source + " \"cc1\" 0:20,3840:120\n"
             "sources.set-control " + source + " \"cc7\" 0:127,3840:96\n"
             "clips.place-source " + source + " " + track + " \"Phrase\" 0\n");

        const auto full = render_production_signal(*session.snapshot().project, {rate, std::nullopt, true, nullptr}, catalog);
        // Excerpt starts at tick 3840 (2.0 s), while the note from tick 0..960 is STILL held by sustain pedal (0..4800)!
        const TickRange range{Tick{3840}, Tick{5760}};
        const auto excerpt = render_production_signal(*session.snapshot().project, {rate, range, true, nullptr}, catalog);

        const std::size_t start_frame = 2u * rate;
        const std::size_t count_frames = rate;
        REQUIRE(full.audio.stereo.size() >= 2u * (start_frame + count_frames));
        REQUIRE(excerpt.audio.stereo.size() == 2u * count_frames);

        double max_diff = 0.0;
        for (std::size_t i = 0; i < 2u * count_frames; ++i) {
            max_diff = std::max(max_diff, std::abs(static_cast<double>(excerpt.audio.stereo[i]) -
                                                   static_cast<double>(full.audio.stereo[2u * start_frame + i])));
        }
        INFO("excerpt vs full max_diff=" << max_diff);
        CHECK(max_diff < 1e-5);
    }

    // 2. Sustain pedal holding a note past its written end: render and WAV export include sustained sound + release tail.
    {
        Session session(Project{"Wave Synth Sustain Tail", 120'000, 1, {}}, catalog);
        const auto edit = [&](const std::string& text) {
            std::istringstream in("KJ-EDIT 1\n" + text);
            return session.commit(session.snapshot().revision, read_batch(in));
        };
        // Source is 4 seconds long (7680 ticks at 120 BPM).
        // Short note from 0..480 ticks (0.25 s). Sustain held down until 3840 ticks (2.0 s).
        // amp-release is 1000 ms (1.0 s), so audio should ring strongly through 2.0 s and decay past 2.5 s (~3.0 s total).
        const auto added = edit("tracks.add \"Synth\"\nsources.add \"Held\" 7680\n");
        const auto track = std::to_string(added.created.front());
        const auto source = std::to_string(added.created_sources.front().value);
        edit("devices.assign-instrument " + track + " \"kj.wave-synth\"\n"
             "devices.set-parameter " + track + " \"osc1-wave\" \"i:0\"\n"
             "devices.set-parameter " + track + " \"filter-type\" \"i:0\"\n"
             "devices.set-parameter " + track + " \"amp-attack\" \"f:0\"\n"
             "devices.set-parameter " + track + " \"amp-sustain\" \"f:100\"\n"
             "devices.set-parameter " + track + " \"amp-release\" \"f:1000\"\n"
             "devices.set-parameter " + track + " \"level\" \"f:0\"\n"
             "sources.add-note " + source + " 0 480 60 127\n"
             "sources.set-control " + source + " \"cc64\" 0:127,3839:127,3840:0\n"
             "clips.place-source " + source + " " + track + " \"Held\" 0\n");

        const auto rendered = render_production_signal(*session.snapshot().project, {rate, std::nullopt, true, nullptr}, catalog);
        const std::size_t rendered_frames = rendered.audio.stereo.size() / 2u;
        // Must extend beyond pedal lift (2.0 s) + 1.0 s release tail = >= 3.0 s!
        REQUIRE(rendered_frames >= 3u * rate);

        // Extract left channel to verify audio during sustain (1.5..1.9 s) and during release tail (2.2..2.5 s).
        std::vector<float> left(rendered_frames);
        for (std::size_t i = 0; i < rendered_frames; ++i) left[i] = rendered.audio.stereo[2u * i];
        CHECK(rms_window(left, static_cast<std::size_t>(1.5 * rate), static_cast<std::size_t>(1.9 * rate)) > 0.25);
        CHECK(rms_window(left, static_cast<std::size_t>(2.2 * rate), static_cast<std::size_t>(2.5 * rate)) > 0.02);

        // Export to WAV and verify exported length and tail match.
        const fs::path dir = fs::current_path() / ("wave-synth-sustain-export-" + std::to_string(std::random_device{}()));
        REQUIRE(fs::create_directory(dir));
        struct Cleanup {
            fs::path p;
            ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); }
        } cleanup{dir};

        ExportControl control;
        const auto exported = export_wave(*session.snapshot().project, {rate, std::nullopt, true}, catalog,
                                          select_wave_destination(dir / "sustain.wav"), true, control, {}, {},
                                          {WaveSamples::float32});
        CHECK(exported.frames == rendered_frames);

        // Also test pedal held all the way to the end of the source (synthetic lift at source end 4.0 s + 1.0 s release).
        edit("sources.set-control " + source + " \"cc64\" 0:127\n");
        const auto rendered_end = render_production_signal(*session.snapshot().project, {rate, std::nullopt, true, nullptr}, catalog);
        const std::size_t end_frames = rendered_end.audio.stereo.size() / 2u;
        REQUIRE(end_frames >= 5u * rate);
        std::vector<float> left_end(end_frames);
        for (std::size_t i = 0; i < end_frames; ++i) left_end[i] = rendered_end.audio.stereo[2u * i];
        CHECK(rms_window(left_end, static_cast<std::size_t>(3.5 * rate), static_cast<std::size_t>(3.9 * rate)) > 0.25);
        CHECK(rms_window(left_end, static_cast<std::size_t>(4.2 * rate), static_cast<std::size_t>(4.5 * rate)) > 0.02);
    }
}

} // namespace
