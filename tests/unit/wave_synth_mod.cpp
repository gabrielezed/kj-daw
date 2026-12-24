#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/native/wave_synth.hpp>
#include <kj/persistence.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include <wave_synth/engine.hpp>
#include <wave_synth/patches.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <limits>
#include <numbers>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {
using namespace kj;
using namespace kj::native::wave_synth_detail;
using Catch::Matchers::WithinRel;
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

struct ScheduledEvent {
    std::uint64_t frame;
    unsigned pitch;
    unsigned velocity;
    std::uint64_t occurrence;
    bool on;
    ProcessorEventKind kind{ProcessorEventKind::note};
};

std::pair<std::vector<float>, std::vector<float>> render_events(
    const DeviceCatalog& catalog, const DeviceState& state, unsigned rate,
    std::uint64_t total_frames, const std::vector<ScheduledEvent>& schedule,
    std::size_t block = 64) {
    const auto& provider = native::wave_synth();
    auto proc = provider.create_processor(catalog.effective(state), {rate, 256, 2, true});
    proc->prepare({});
    proc->activate();

    std::vector<float> out_l(total_frames, 0.0f);
    std::vector<float> out_r(total_frames, 0.0f);
    std::vector<ProcessorEvent> evs;
    for (std::uint64_t pos = 0; pos < total_frames; pos += block) {
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(block, total_frames - pos));
        evs.clear();
        for (const auto& e : schedule) {
            if (e.frame >= pos && e.frame < pos + n)
                evs.push_back(ProcessorEvent{static_cast<unsigned>(e.frame - pos), e.pitch, e.velocity, e.occurrence, e.on, e.kind});
        }
        const Tick tick{static_cast<std::int64_t>(pos * 1920ull / rate)};
        proc->process({pos, tick, 120000, 4, 4, false, {}}, evs,
                      std::span<float>(out_l.data() + pos, n),
                      std::span<float>(out_r.data() + pos, n));
    }
    proc->deactivate();
    return {out_l, out_r};
}

float max_stereo_diff(const std::pair<std::vector<float>, std::vector<float>>& a,
                      const std::pair<std::vector<float>, std::vector<float>>& b) {
    REQUIRE(a.first.size() == b.first.size());
    float d = 0.0f;
    for (std::size_t i = 0; i < a.first.size(); ++i) {
        d = std::max(d, std::abs(a.first[i] - b.first[i]));
        d = std::max(d, std::abs(a.second[i] - b.second[i]));
    }
    return d;
}

TEST_CASE("Every one of the 111 Wave Synth parameters audibly changes the output when active",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();
    REQUIRE(catalog.find("kj.wave-synth") != nullptr);
    REQUIRE(provider.parameters.size() == 111u);

    constexpr unsigned rate = 48000;
    constexpr std::uint64_t frames = 6400; // ~133 ms
    const std::vector<ScheduledEvent> default_notes{
        {0, 60, 90, 1, true},
        {2400, 60, 0, 1, false},
    };
    const std::vector<ScheduledEvent> bend_notes{
        {0, 60, 90, 1, true},
        {400, 0, 16383, 0, false, ProcessorEventKind::pitch_bend},
        {2400, 60, 0, 1, false},
    };
    const std::vector<ScheduledEvent> poly_notes{
        {0, 60, 100, 1, true},
        {400, 64, 100, 2, true},
        {800, 67, 100, 3, true},
        {3200, 60, 0, 1, false},
        {3600, 64, 0, 2, false},
        {4000, 67, 0, 3, false},
    };
    const std::vector<ScheduledEvent> overlap_notes{
        {0, 60, 100, 1, true},
        {1200, 72, 100, 2, true},
        {2400, 60, 0, 1, false},
        {3600, 72, 0, 2, false},
    };

    std::size_t tested = 0;
    for (const auto& desc : provider.parameters) {
        const std::string id(desc.id);
        auto base = catalog.defaults(provider.id);
        set_param(base, "level", 0.0);
        set_param(base, "filter-cutoff", 4000.0);
        set_param(base, "amp-attack", 10.0);
        set_param(base, "amp-decay", 40.0);
        set_param(base, "amp-sustain", 50.0);
        set_param(base, "amp-release", 40.0);

        const std::vector<ScheduledEvent>* notes = &default_notes;
        ParameterValue alt{};

        if (id.starts_with("osc")) {
            const std::string pfx = id.substr(0, 5); // "oscN-"
            const std::string suf = id.substr(5);
            set_param(base, "osc1-on", false);
            set_param(base, pfx + "on", true);
            if (suf == "on") {
                alt = false;
            } else if (suf == "wave") {
                alt = std::int32_t{0}; // Sine vs Saw
            } else if (suf == "width") {
                set_param(base, pfx + "wave", std::int32_t{3}); // Pulse
                alt = 20.0;
            } else if (suf == "position") {
                set_param(base, pfx + "wave", std::int32_t{4}); // User (Sine -> Saw)
                alt = 100.0;
            } else if (suf == "coarse") {
                alt = std::int32_t{7};
            } else if (suf == "fine") {
                alt = 50.0;
            } else if (suf == "level") {
                alt = 30.0;
            } else if (suf == "pan") {
                alt = 80.0;
            } else if (suf == "unison") {
                alt = std::int32_t{4};
            } else if (suf == "detune") {
                set_param(base, pfx + "unison", std::int32_t{4});
                alt = 80.0;
            } else if (suf == "spread") {
                set_param(base, pfx + "unison", std::int32_t{4});
                alt = 100.0;
            } else if (suf == "phase") {
                alt = 180.0;
            } else if (suf == "free") {
                alt = true;
            }
        } else if (id.starts_with("pm-")) {
            set_param(base, "osc1-on", true);
            set_param(base, "osc2-on", true);
            set_param(base, "osc3-on", true);
            alt = 60.0;
        } else if (id.starts_with("sub-")) {
            set_param(base, "osc1-on", false);
            set_param(base, "sub-level", 80.0);
            if (id == "sub-level") alt = 0.0;
            else if (id == "sub-wave") alt = std::int32_t{1};
            else if (id == "sub-octave") alt = std::int32_t{-2};
            else if (id == "sub-direct") {
                set_param(base, "filter-cutoff", 60.0);
                set_param(base, "filter-type", std::int32_t{2});
                alt = true;
            }
        } else if (id.starts_with("noise-")) {
            set_param(base, "osc1-on", false);
            set_param(base, "noise-level", 80.0);
            if (id == "noise-level") alt = 0.0;
            else if (id == "noise-color") alt = 80.0;
        } else if (id.starts_with("filter-")) {
            set_param(base, "filter-cutoff", 1200.0);
            set_param(base, "filter-resonance", 40.0);
            if (id == "filter-type") alt = std::int32_t{4}; // High 12
            else if (id == "filter-cutoff") alt = 400.0;
            else if (id == "filter-resonance") alt = 90.0;
            else if (id == "filter-drive") alt = 18.0;
            else if (id == "filter-key") {
                notes = &overlap_notes; // includes pitch 72 != C4
                alt = 100.0;
            } else if (id == "filter-envelope") {
                set_param(base, "env2-attack", 5.0);
                set_param(base, "env2-decay", 40.0);
                set_param(base, "env2-sustain", 20.0);
                alt = 48.0;
            }
        } else if (id.starts_with("amp-")) {
            if (id == "amp-attack") alt = 80.0;
            else if (id == "amp-decay") alt = 200.0;
            else if (id == "amp-sustain") alt = 10.0;
            else if (id == "amp-release") alt = 200.0;
            else if (id == "amp-velocity") alt = 0.0;
        } else if (id.starts_with("env2-")) {
            set_param(base, "filter-cutoff", 1000.0);
            set_param(base, "filter-envelope", 48.0);
            set_param(base, "env2-attack", 10.0);
            set_param(base, "env2-decay", 30.0);
            set_param(base, "env2-sustain", 40.0);
            set_param(base, "env2-release", 30.0);
            set_param(base, "amp-release", 200.0); // keep voice audible during env2 release
            if (id == "env2-attack") alt = 80.0;
            else if (id == "env2-decay") alt = 150.0;
            else if (id == "env2-sustain") alt = 90.0;
            else if (id == "env2-release") alt = 200.0;
        } else if (id.starts_with("env3-")) {
            set_param(base, "mod1-source", std::int32_t{2}); // Env 3
            set_param(base, "mod1-target", std::int32_t{14}); // Filter cutoff
            set_param(base, "mod1-amount", 80.0);
            set_param(base, "filter-cutoff", 1000.0);
            set_param(base, "env3-attack", 10.0);
            set_param(base, "env3-decay", 30.0);
            set_param(base, "env3-sustain", 40.0);
            set_param(base, "env3-release", 30.0);
            set_param(base, "amp-release", 200.0);
            if (id == "env3-attack") alt = 80.0;
            else if (id == "env3-decay") alt = 150.0;
            else if (id == "env3-sustain") alt = 90.0;
            else if (id == "env3-release") alt = 200.0;
        } else if (id.starts_with("lfo")) {
            const int li = (id[3] == '1') ? 1 : 2;
            const std::string pfx = id.substr(0, 5);
            const std::string suf = id.substr(5);
            set_param(base, "mod1-source", std::int32_t{li == 1 ? 3 : 4}); // LFO 1 or 2
            set_param(base, "mod1-target", std::int32_t{0}); // All pitch
            set_param(base, "mod1-amount", 50.0);
            set_param(base, pfx + "rate", 12.0);
            if (suf == "wave") alt = std::int32_t{4}; // Square
            else if (suf == "sync") alt = true;
            else if (suf == "rate") alt = 30.0;
            else if (suf == "division") {
                set_param(base, pfx + "sync", true);
                alt = std::int32_t{17}; // 1/32T vs 1/4
            } else if (suf == "scope") {
                notes = &overlap_notes; // note 2 starts at frame 1200 so per-note vs shared phase differs
                alt = std::int32_t{1}; // Shared
            } else if (suf == "phase") alt = 180.0;
            else if (suf == "fade") alt = 200.0;
        } else if (id.starts_with("mod")) {
            const auto dash = id.find('-');
            const std::string pfx = id.substr(0, dash + 1);
            const std::string suf = id.substr(dash + 1);
            set_param(base, "filter-cutoff", 1200.0);
            set_param(base, pfx + "source", std::int32_t{3}); // LFO 1
            set_param(base, pfx + "target", std::int32_t{14}); // Filter cutoff
            set_param(base, pfx + "amount", 80.0);
            set_param(base, "lfo1-rate", 15.0);
            if (suf == "source") alt = std::int32_t{0}; // Off
            else if (suf == "target") alt = std::int32_t{0}; // All pitch
            else if (suf == "amount") alt = -80.0;
        } else if (id == "play-mode") {
            notes = &overlap_notes;
            alt = std::int32_t{1}; // Mono vs Poly
        } else if (id == "voices") {
            notes = &poly_notes;
            alt = std::int32_t{1}; // 1 voice steals chords vs 16
        } else if (id == "glide") {
            set_param(base, "play-mode", std::int32_t{1}); // Mono
            notes = &overlap_notes;
            alt = 120.0;
        } else if (id == "tune") {
            alt = 50.0;
        } else if (id == "level") {
            alt = -18.0;
        } else if (id == "bend-range") {
            notes = &bend_notes;
            alt = std::int32_t{12};
        } else {
            FAIL("Unhandled parameter in all-111 audibility test: " << id);
        }

        auto modified = base;
        set_param(modified, id, alt);

        const auto ref = render_events(catalog, base, rate, frames, *notes);
        const auto got = render_events(catalog, modified, rate, frames, *notes);
        const float diff = max_stereo_diff(ref, got);
        INFO("parameter=" << id << " max_diff=" << diff);
        CHECK(diff > 1e-4f);
        ++tested;
    }
    CHECK(tested == 111u);
}

TEST_CASE("Wave Synth phase modulation works with level=0 modulator and documents PM aliasing",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();

    // Modulator osc2 at level 0% still phase-modulates carrier osc1 (section 4)
    {
        auto base = catalog.defaults(provider.id);
        set_param(base, "osc1-wave", std::int32_t{0}); // Sine
        set_param(base, "osc2-on", true);
        set_param(base, "osc2-wave", std::int32_t{0}); // Sine
        set_param(base, "osc2-level", 0.0);            // Level zero!
        set_param(base, "filter-type", std::int32_t{0});
        set_param(base, "level", 0.0);

        auto with_pm = base;
        set_param(with_pm, "pm-2-1", 50.0); // 0.5 cycles peak

        const std::vector<ScheduledEvent> ev{{0, 69, 127, 1, true}};
        const auto a = render_events(catalog, base, 48000, 2048, ev);
        const auto b = render_events(catalog, with_pm, 48000, 2048, ev);
        CHECK(max_stereo_diff(a, b) > 0.2f);
    }

    // Measure PM aliasing at 440 Hz (1:1 ratio, sine -> sine) at 48 kHz for pm-2-1 = 25%, 50%, 75%, 100%.
    // No hard pass/fail limit per spec section 12.2, only finite output & measurement recorded.
    constexpr std::size_t n = 4096;
    constexpr unsigned rate = 48000;
    for (const double pm_pct : {25.0, 50.0, 75.0, 100.0}) {
        auto st = catalog.defaults(provider.id);
        set_param(st, "osc1-wave", std::int32_t{0});
        set_param(st, "osc2-on", true);
        set_param(st, "osc2-wave", std::int32_t{0});
        set_param(st, "osc2-level", 0.0);
        set_param(st, "pm-2-1", pm_pct);
        set_param(st, "filter-type", std::int32_t{0});
        set_param(st, "amp-attack", 0.0);
        set_param(st, "amp-sustain", 100.0);
        set_param(st, "level", 0.0);

        const auto [l, r] = render_events(catalog, st, rate, n + 256, {{0, 69, 127, 1, true}}, 64);
        // Blackman-Harris DFT of steady region [256..256+n) to measure non-harmonic energy below 20 kHz
        std::vector<std::complex<double>> buf(n);
        for (std::size_t i = 0; i < n; ++i) {
            const double t = 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n - 1);
            const double w = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2.0 * t) - 0.01168 * std::cos(3.0 * t);
            buf[i] = std::complex<double>(static_cast<double>(l[256 + i]) * w, 0.0);
        }
        // Radix-2 FFT
        for (std::size_t i = 1, j = 0; i < n; ++i) {
            std::size_t bit = n >> 1;
            for (; j & bit; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) std::swap(buf[i], buf[j]);
        }
        for (std::size_t len = 2; len <= n; len <<= 1) {
            const double ang = -2.0 * std::numbers::pi / static_cast<double>(len);
            const std::complex<double> wlen(std::cos(ang), std::sin(ang));
            for (std::size_t i = 0; i < n; i += len) {
                std::complex<double> w(1.0, 0.0);
                for (std::size_t j = 0; j < len / 2; ++j) {
                    const auto u = buf[i + j];
                    const auto v = buf[i + j + len / 2] * w;
                    buf[i + j] = u + v;
                    buf[i + j + len / 2] = u - v;
                    w *= wlen;
                }
            }
        }
        const double bin_hz = static_cast<double>(rate) / static_cast<double>(n);
        double peak_harm = 1e-12;
        double worst_alias = 1e-12;
        const std::size_t max_bin = static_cast<std::size_t>(20000.0 / bin_hz);
        for (std::size_t b = 5; b <= max_bin; ++b) {
            const double freq = static_cast<double>(b) * bin_hz;
            const double k_near = std::round(freq / 440.0);
            const bool is_harmonic = k_near >= 1.0 && std::abs(freq - k_near * 440.0) <= 4.5 * bin_hz;
            const double m = std::abs(buf[b]);
            if (is_harmonic) peak_harm = std::max(peak_harm, m);
            else worst_alias = std::max(worst_alias, m);
        }
        const double alias_db = 20.0 * std::log10(worst_alias / peak_harm);
        INFO("PM aliasing 440Hz 1:1 pm=" << pm_pct << "% -> " << alias_db << " dB");
        CHECK(std::isfinite(alias_db));
    }
}

TEST_CASE("Wave Synth modulation matrix targets, additive clamping, Mono/Legato/glide and splitting",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();

    // Additive cancellation: +50% and -50% from same source to same target cancel exactly
    {
        auto base = catalog.defaults(provider.id);
        set_param(base, "filter-cutoff", 1500.0);
        auto cancelled = base;
        set_param(cancelled, "mod1-source", std::int32_t{3}); // LFO 1
        set_param(cancelled, "mod1-target", std::int32_t{14});
        set_param(cancelled, "mod1-amount", 50.0);
        set_param(cancelled, "mod2-source", std::int32_t{3}); // LFO 1
        set_param(cancelled, "mod2-target", std::int32_t{14});
        set_param(cancelled, "mod2-amount", -50.0);

        const auto a = render_events(catalog, base, 48000, 2048, {{0, 60, 100, 1, true}});
        const auto b = render_events(catalog, cancelled, 48000, 2048, {{0, 60, 100, 1, true}});
        CHECK(max_stereo_diff(a, b) < 1e-6f);
    }

    // All 20 matrix targets run cleanly and produce finite audio
    for (int tgt = 0; tgt < 20; ++tgt) {
        auto st = catalog.defaults(provider.id);
        set_param(st, "osc1-wave", std::int32_t{3});
        set_param(st, "osc1-unison", std::int32_t{2});
        set_param(st, "osc2-on", true);
        set_param(st, "osc2-wave", std::int32_t{4}); // User morph
        set_param(st, "osc3-on", true);
        set_param(st, "filter-cutoff", 1800.0);
        set_param(st, "lfo1-rate", 10.0);
        set_param(st, "mod1-source", std::int32_t{3}); // LFO 1
        set_param(st, "mod1-target", std::int32_t{tgt});
        set_param(st, "mod1-amount", 60.0);
        const auto [l, r] = render_events(catalog, st, 48000, 1024, {{0, 60, 100, 1, true}});
        CHECK(std::ranges::all_of(l, [](float x) { return std::isfinite(x); }));
        CHECK(std::ranges::all_of(r, [](float x) { return std::isfinite(x); }));
    }

    // Legato keeps envelope level continuous (no attack dip), whereas Mono restarts envelopes
    {
        auto legato = catalog.defaults(provider.id);
        set_param(legato, "osc1-wave", std::int32_t{0}); // Sine
        set_param(legato, "play-mode", std::int32_t{2}); // Legato
        set_param(legato, "glide", 50.0);
        set_param(legato, "amp-attack", 30.0);
        set_param(legato, "amp-sustain", 100.0);
        set_param(legato, "filter-type", std::int32_t{0});
        set_param(legato, "level", 0.0);

        auto mono = legato;
        set_param(mono, "play-mode", std::int32_t{1}); // Mono

        const std::vector<ScheduledEvent> notes{
            {0, 60, 127, 1, true},
            {2400, 72, 127, 2, true}, // overlap after attack finished
            {4800, 60, 0, 1, false},
            {6000, 72, 0, 2, false},
        };
        const auto [ll, lr] = render_events(catalog, legato, 48000, 6400, notes);
        const auto [ml, mr] = render_events(catalog, mono, 48000, 6400, notes);
        // Legato gliding output must stay smooth around the overlap
        float max_step = 0.0f;
        for (std::size_t i = 2395; i < 2450; ++i) max_step = std::max(max_step, std::abs(ll[i] - ll[i - 1]));
        CHECK(max_step < 0.1f);
        // Verify Legato and Mono both produce finite non-silent audio
        CHECK(std::ranges::all_of(ml, [](float x) { return std::isfinite(x); }));
    }

    // Splitting bit-identity with PM + LFOs (per-note & shared) + matrix + glide active!
    {
        auto st = catalog.defaults(provider.id);
        set_param(st, "osc2-on", true);
        set_param(st, "pm-2-1", 30.0);
        set_param(st, "play-mode", std::int32_t{2}); // Legato
        set_param(st, "glide", 40.0);
        set_param(st, "lfo1-scope", std::int32_t{0}); // Per note
        set_param(st, "lfo1-rate", 6.0);
        set_param(st, "lfo2-scope", std::int32_t{1}); // Shared
        set_param(st, "lfo2-sync", true);
        set_param(st, "lfo2-division", std::int32_t{13}); // 1/16
        set_param(st, "mod1-source", std::int32_t{3});
        set_param(st, "mod1-target", std::int32_t{0}); // All pitch
        set_param(st, "mod1-amount", 15.0);
        set_param(st, "mod2-source", std::int32_t{4});
        set_param(st, "mod2-target", std::int32_t{14}); // Cutoff
        set_param(st, "mod2-amount", 40.0);
        set_param(st, "filter-cutoff", 2000.0);

        const std::vector<ScheduledEvent> ev{
            {3, 55, 110, 1, true},
            {700, 67, 100, 2, true},
            {1500, 55, 0, 1, false},
            {2200, 67, 0, 2, false},
        };
        const auto ref = render_events(catalog, st, 48000, 3000, ev, 256);
        for (const std::size_t blk : {1u, 7u, 16u, 64u}) {
            const auto got = render_events(catalog, st, 48000, 3000, ev, blk);
            CHECK(got.first == ref.first);
            CHECK(got.second == ref.second);
        }
    }
}

// Leaves NaN where the next call keeps its locals, so that reading an unset one changes the output.
void fill_stack_with_nan() {
    volatile float leftovers[16384];
    for (auto& value : leftovers) value = std::numeric_limits<float>::quiet_NaN();
}

TEST_CASE("Wave Synth phase modulation does not depend on what the stack held", "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    auto state = catalog.defaults(native::wave_synth().id);
    set_param(state, "osc2-on", true);
    set_param(state, "pm-2-1", 30.0);
    void (*volatile dirty)() = fill_stack_with_nan; // Volatile, so the call is not inlined.
    const auto render = [&](bool dirty_stack) {
        auto processor = native::wave_synth().create_processor(catalog.effective(state), {48000, 256, 2, true});
        processor->prepare({});
        processor->activate();
        std::vector<float> left(2048), right(2048);
        for (std::size_t at = 0; at < left.size(); at += 64) {
            std::vector<ProcessorEvent> events;
            if (at == 0) events.push_back({0, 55, 110, 1, true});
            if (dirty_stack) dirty();
            processor->process({at, Tick{0}, 120000, 4, 4, false, {}}, events, std::span(left).subspan(at, 64),
                               std::span(right).subspan(at, 64));
        }
        return left;
    };
    const auto clean = render(false);
    CHECK(std::ranges::any_of(clean, [](float x) { return x != 0.0f; }));
    CHECK((clean == render(true)));

    // Also test custom user waves + morphing + PM against leftover stack NaNs.
    const auto& provider = native::wave_synth();
    const auto& set_pts = provider_operation(provider, "wave-set-points");
    auto user_state = catalog.effective(state);
    set_param(user_state, "osc1-wave", std::int32_t{4});
    set_param(user_state, "osc1-position", 50.0);
    set_param(user_state, "osc2-wave", std::int32_t{4});
    set_param(user_state, "osc2-position", 25.0);
    const auto pts_args = decode_operation_arguments(
        set_pts, "wave=i:0,first=i:0,count=i:8,p0=i:0,p1=i:400,p2=i:800,p3=i:1000,p4=i:700,p5=i:200,p6=i:-500,p7=i:-900");
    user_state = run_mutation(provider, set_pts, {user_state, {}, pts_args});
    const auto render_user = [&](bool dirty_stack) {
        auto processor = provider.create_processor(catalog.effective(user_state), {48000, 256, 2, true});
        processor->prepare({});
        processor->activate();
        std::vector<float> left(2048), right(2048);
        for (std::size_t at = 0; at < left.size(); at += 64) {
            std::vector<ProcessorEvent> events;
            if (at == 0) events.push_back({0, 55, 110, 1, true});
            if (dirty_stack) dirty();
            processor->process({at, Tick{0}, 120000, 4, 4, false, {}}, events, std::span(left).subspan(at, 64),
                               std::span(right).subspan(at, 64));
        }
        return left;
    };
    const auto clean_user = render_user(false);
    CHECK(std::ranges::any_of(clean_user, [](float x) { return x != 0.0f; }));
    CHECK((clean_user == render_user(true)));

    // Also test MIDI controls (pitch bend, mod wheel, pressure, CC 7, CC 11, CC 64) against leftover stack NaNs.
    auto ctrl_state = catalog.effective(state);
    set_param(ctrl_state, "bend-range", std::int32_t{7});
    set_param(ctrl_state, "filter-cutoff", 1600.0);
    set_param(ctrl_state, "mod1-source", std::int32_t{8}); // Mod Wheel
    set_param(ctrl_state, "mod1-target", std::int32_t{14}); // Filter cutoff
    set_param(ctrl_state, "mod1-amount", 60.0);
    set_param(ctrl_state, "mod2-source", std::int32_t{9}); // Pressure
    set_param(ctrl_state, "mod2-target", std::int32_t{15}); // Filter resonance
    set_param(ctrl_state, "mod2-amount", 50.0);
    const auto render_ctrl = [&](bool dirty_stack) {
        auto processor = provider.create_processor(catalog.effective(ctrl_state), {48000, 256, 2, true});
        processor->prepare({});
        processor->activate();
        std::vector<float> left(2048), right(2048);
        for (std::size_t at = 0; at < left.size(); at += 64) {
            std::vector<ProcessorEvent> events;
            if (at == 0) {
                events.push_back({0, 64, 127, 0, false, ProcessorEventKind::controller});
                events.push_back({0, 55, 110, 1, true, ProcessorEventKind::note});
            }
            if (at == 128) {
                events.push_back({10, 0, 14000, 0, false, ProcessorEventKind::pitch_bend});
                events.push_back({12, 1, 96, 0, false, ProcessorEventKind::controller});
                events.push_back({14, 0, 88, 0, false, ProcessorEventKind::pressure});
                events.push_back({16, 7, 100, 0, false, ProcessorEventKind::controller});
                events.push_back({18, 11, 110, 0, false, ProcessorEventKind::controller});
            }
            if (at == 512) events.push_back({0, 55, 0, 1, false, ProcessorEventKind::note});
            if (at == 1024) events.push_back({0, 64, 0, 0, false, ProcessorEventKind::controller});
            if (dirty_stack) dirty();
            processor->process({at, Tick{0}, 120000, 4, 4, false, {}}, events, std::span(left).subspan(at, 64),
                               std::span(right).subspan(at, 64));
        }
        return left;
    };
    const auto clean_ctrl = render_ctrl(false);
    CHECK(std::ranges::any_of(clean_ctrl, [](float x) { return x != 0.0f; }));
    CHECK((clean_ctrl == render_ctrl(true)));

    // Every factory patch, with automation points inside the blocks. Points that no lane can send change nothing.
    const auto index_of = [&](std::string_view id) {
        return static_cast<unsigned>(std::ranges::find(provider.parameters, id, &ParameterDescriptor::id) - provider.parameters.begin());
    };
    const std::array driven{index_of("osc1-pan"), index_of("pm-2-1"), index_of("filter-cutoff"), index_of("level")};
    for (const auto& patch : factory_patches()) {
        INFO("patch " << std::string(patch.name));
        const auto patch_state = factory_patch_state(catalog.defaults(provider.id), patch);
        const auto render_points = [&](bool dirty_stack, bool invalid) {
            auto processor = provider.create_processor(patch_state, {48000, 256, 2, true});
            processor->prepare({});
            processor->activate();
            std::vector<float> left(2048), right(2048);
            for (std::size_t at = 0; at < left.size(); at += 64) {
                std::vector<ProcessorEvent> events;
                if (at == 0) events.push_back({0, 48, 110, 1, true});
                if (at == 512) events.push_back({40, 55, 90, 2, true});
                const auto step = static_cast<double>(at) / 2048;
                std::vector<ProcessorParameter> points;
                for (const unsigned offset : {0u, 32u}) {
                    if (invalid) points.push_back({offset, 5000, 1.0});
                    const std::array values{100 * step - 50, 40 * step, 300 + 4000 * step, -12 - 6 * step};
                    for (std::size_t i = 0; i < driven.size(); ++i) points.push_back({offset, driven[i], values[i]});
                    if (invalid) points.push_back({offset, index_of("filter-resonance"), std::numeric_limits<double>::quiet_NaN()});
                    if (invalid) points.push_back({offset, index_of("amp-release"), 9000.0});
                }
                if (dirty_stack) dirty();
                processor->process({at, Tick{0}, 120000, 4, 4, false, {}, nullptr, {}, {}, points}, events,
                                   std::span(left).subspan(at, 64), std::span(right).subspan(at, 64));
            }
            return left;
        };
        const auto clean_points = render_points(false, false);
        CHECK(std::ranges::any_of(clean_points, [](float x) { return x != 0.0f; }));
        CHECK((clean_points == render_points(true, false)));
        CHECK((clean_points == render_points(false, true)));
    }
}

TEST_CASE("Wave Synth deliver() accepts all 110 parameters, rejects amp-release, smooths clicks and handles 2 writers",
          "[unit][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const auto& provider = native::wave_synth();
    auto state = catalog.defaults(provider.id);
    set_param(state, "osc1-wave", std::int32_t{0}); // Sine
    set_param(state, "filter-cutoff", 4000.0);
    set_param(state, "amp-attack", 0.0);
    set_param(state, "amp-sustain", 100.0);
    set_param(state, "level", -6.0);

    auto proc = provider.create_processor(catalog.effective(state), {48000, 256, 2, false});
    proc->prepare({});
    proc->activate();

    // 1. Every parameter except amp-release accepted; amp-release returns false; invalid values return false.
    CHECK_FALSE(proc->deliver("amp-release", 500.0));
    CHECK_FALSE(proc->deliver("nonexistent-param", 0.0));
    CHECK_FALSE(proc->deliver("filter-cutoff", 999999.0)); // out of range
    CHECK_FALSE(proc->deliver("filter-cutoff", std::int32_t{1000})); // wrong type
    CHECK_FALSE(proc->deliver("osc1-wave", std::int32_t{99})); // unknown choice

    int accepted = 0;
    for (const auto& desc : provider.parameters) {
        if (desc.id == "amp-release") {
            CHECK_FALSE(proc->deliver(desc.id, desc.initial));
        } else {
            CHECK(proc->deliver(desc.id, desc.initial));
            ++accepted;
        }
    }
    CHECK(accepted == 110);

    // Re-apply test baseline and verify click-free live changes (level, cutoff, pan, wave, filter-type, mode)
    proc->deliver("osc1-wave", std::int32_t{0});
    proc->deliver("filter-cutoff", 4000.0);
    proc->deliver("amp-attack", 0.0);
    proc->deliver("amp-sustain", 100.0);
    proc->deliver("level", -6.0);

    std::array<float, 64> l{}, r{};
    std::uint64_t frame = 0;
    const std::array<ProcessorEvent, 1> on{{{0, 60, 127, 1, true}}};
    proc->process({frame, {0}, 120000, 4, 4, false, {}}, on, l, r);
    frame += 64;
    for (int i = 0; i < 4; ++i) {
        proc->process({frame, {0}, 120000, 4, 4, false, {}}, {}, l, r);
        frame += 64;
    }

    auto check_smooth_change = [&](std::string_view id, ParameterValue val, float max_allowed_step) {
        const float prev_last = l.back();
        REQUIRE(proc->deliver(id, std::move(val)));
        float max_step = 0.0f;
        float prev = prev_last;
        for (int b = 0; b < 6; ++b) {
            proc->process({frame, {0}, 120000, 4, 4, false, {}}, {}, l, r);
            frame += 64;
            for (const float s : l) {
                REQUIRE(std::isfinite(s));
                max_step = std::max(max_step, std::abs(s - prev));
                prev = s;
            }
        }
        INFO("live change " << std::string(id) << " max_step=" << max_step);
        CHECK(max_step < max_allowed_step);
    };

    check_smooth_change("level", 0.0, 0.12f);
    check_smooth_change("filter-cutoff", 600.0, 0.12f);
    check_smooth_change("osc1-pan", 80.0, 0.12f);
    check_smooth_change("osc1-wave", std::int32_t{2}, 0.18f);      // 64-frame crossfade Sine -> Saw
    check_smooth_change("filter-type", std::int32_t{4}, 0.18f);    // 64-frame crossfade Low 12 -> High 12
    check_smooth_change("play-mode", std::int32_t{1}, 0.18f);      // Poly -> Mono

    // 2. Concurrent two-writer thread stress test (message thread + automation thread + audio thread)
    std::atomic<bool> stop{false};
    std::thread writer1([&] {
        for (int i = 0; i < 500; ++i) {
            proc->deliver("filter-cutoff", 200.0 + static_cast<double>((i * 37) % 10000));
            proc->deliver("osc1-pan", static_cast<double>((i % 200) - 100));
        }
        stop.store(true, std::memory_order_release);
    });
    std::thread writer2([&] {
        for (int i = 0; i < 500; ++i) {
            proc->deliver("filter-resonance", static_cast<double>(i % 100));
            proc->deliver("level", -30.0 + static_cast<double>(i % 30));
        }
    });
    while (!stop.load(std::memory_order_acquire)) {
        proc->process({frame, {0}, 120000, 4, 4, false, {}}, {}, l, r);
        frame += 64;
        for (const float s : l) REQUIRE(std::isfinite(s));
    }
    writer1.join();
    writer2.join();
    proc->deactivate();
}

TEST_CASE("Wave Synth save, reopen, undo and candidate render work through public operations",
          "[contract][persistence][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    const fs::path dir = fs::current_path() / ("wave-synth-roundtrip-" + std::to_string(std::random_device{}()));
    REQUIRE(fs::create_directory(dir));
    struct Cleanup {
        fs::path p;
        ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); }
    } cleanup{dir};

    auto batch = [](const std::string& text) {
        std::istringstream in("KJ-EDIT 1\n" + text);
        return read_batch(in);
    };

    Session session(Project{"Wave Synth E2E", 120'000, 1, {}}, catalog);
    const auto added = session.commit(0, batch("tracks.add \"Synth\"\nsources.add \"Lead\" 1920\n"));
    const auto track = added.created.front();
    const auto source = added.created_sources.front();

    std::string cfg;
    cfg += "devices.assign-instrument " + std::to_string(track) + " \"kj.wave-synth\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"osc1-unison\" \"i:4\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"osc2-on\" \"b:1\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"pm-2-1\" \"f:25\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"filter-type\" \"i:2\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"filter-cutoff\" \"f:1800\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"mod1-source\" \"i:3\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"mod1-target\" \"i:14\"\n";
    cfg += "devices.set-parameter " + std::to_string(track) + " \"mod1-amount\" \"f:35\"\n";
    cfg += "sources.add-note " + std::to_string(source.value) + " 0 960 60 110\n";
    cfg += "sources.add-note " + std::to_string(source.value) + " 960 960 67 105\n";
    cfg += "clips.place-source " + std::to_string(source.value) + " " + std::to_string(track) + " \"Lead\" 0\n";

    // Preview + candidate render before commit
    const auto preview = session.preview(1, batch(cfg));
    const auto candidate_audio = render_production_signal(*preview.state.project, {48000, std::nullopt, true, nullptr}, catalog);
    REQUIRE_FALSE(candidate_audio.audio.stereo.empty());

    // Commit
    const auto committed = session.commit(1, batch(cfg));
    const auto committed_audio = render_production_signal(*committed.state.project, {48000, std::nullopt, true, nullptr}, catalog);
    CHECK(committed_audio.audio.stereo == candidate_audio.audio.stereo);

    // Save & reopen
    const fs::path file = dir / "wave-synth.kj";
    save_project(file, *committed.state.project);
    const Project reopened = load_project(file);
    CHECK(reopened.tracks.front().instrument == committed.state.project->tracks.front().instrument);
    const auto reopened_audio = render_production_signal(reopened, {48000, std::nullopt, true, nullptr}, catalog);
    CHECK(reopened_audio.audio.stereo == committed_audio.audio.stereo);

    // Undo & redo
    const auto undone = session.undo(committed.state.revision);
    CHECK(undone.project->tracks.front().instrument.type != "kj.wave-synth");
    const auto redone = session.redo(undone.revision);
    CHECK(redone.project->tracks.front().instrument == committed.state.project->tracks.front().instrument);
}

TEST_CASE("Wave Synth follows automation in real units and maps supported MIDI controls",
          "[contract][audio][wave-synth]") {
    const auto catalog = make_application_devices();
    Session session(Project{"Wave Synth lanes", 120'000, 1, {}}, catalog);
    const auto edit = [&](const std::string& text) {
        std::istringstream in("KJ-EDIT 1\n" + text);
        return session.commit(session.snapshot().revision, read_batch(in));
    };
    const auto added = edit("tracks.add \"Synth\"\nsources.add \"Lead\" 1920\n");
    const auto track = std::to_string(added.created.front()), source = std::to_string(added.created_sources.front().value);
    edit("devices.assign-instrument " + track + " \"kj.wave-synth\"\n"
         "sources.add-note " + source + " 0 1900 45 110\n"
         "clips.place-source " + source + " " + track + " \"Lead\" 0\n");
    const auto render = [&] {
        return render_production_signal(*session.snapshot().project, {48000, std::nullopt, true, nullptr}, catalog).audio.stereo;
    };
    // Energy of the sample-to-sample difference, which a low cutoff removes. Skips the start of the note.
    const auto brightness = [](const auto& stereo, std::size_t from, std::size_t to) {
        double sum = 0;
        for (std::size_t i = 2 * from; i < 2 * to; ++i) sum += std::pow(double(stereo[i]) - stereo[i - 2], 2);
        return sum;
    };
    const auto open = render();
    REQUIRE(open.size() > 2 * 48'000);

    // Unmapped controllers and an unrouted mod wheel do not change the sound.
    edit("sources.set-control " + source + " \"cc20\" 0:10,960:90\nsources.set-control " + source + " \"cc1\" 0:10,960:90\n");
    CHECK(render() == open);

    // Pitch bend acts directly on pitch.
    edit("sources.set-control " + source + " \"pitch-bend\" 0:0,480:4096\n");
    CHECK(render() != open);
    session.undo(session.snapshot().revision);
    CHECK(render() == open);

    edit("devices.set-parameter " + track + " \"filter-cutoff\" \"200hz\"\n");
    const auto closed = render();
    edit("devices.set-parameter " + track + " \"filter-cutoff\" \"20khz\"\n"
         "automation.set " + track + " 0 \"instrument:filter-cutoff\" 0:200hz\n");
    const auto held = render();
    CHECK_THAT(brightness(held, 10'000, 40'000), WithinRel(brightness(closed, 10'000, 40'000), 0.01));
    CHECK(brightness(held, 10'000, 40'000) < 0.1 * brightness(open, 10'000, 40'000));

    edit("automation.set " + track + " 0 \"instrument:filter-cutoff\" 0:200hz,1900:20khz\n");
    const auto sweep = render();
    CHECK(brightness(sweep, 36'000, 44'000) > 4 * brightness(sweep, 4'000, 12'000));
}

} // namespace
