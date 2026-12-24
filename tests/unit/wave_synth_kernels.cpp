#include <catch2/catch_test_macros.hpp>

#include <wave_synth/kernels_select.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

// The kernels that Engine runs against the scalar reference. They must agree in every bit, for each length and split.
namespace {
using namespace kj::native::wave_synth_detail;
namespace scalar = kernels::scalar;

constexpr std::array<std::size_t, 12> lengths{0, 1, 2, 3, 4, 5, 7, 8, 11, 13, 15, 16};
using Audio = std::array<float, 16>;

template <class T> bool same_bits(const T& a, const T& b) { return std::memcmp(&a, &b, sizeof(T)) == 0; }

struct Fixture {
    std::mt19937 random{7};
    std::vector<float> table_a, table_b;
    TableLevel a{}, b{};
    std::array<std::uint32_t, 8> phases{}, incs{};
    std::array<float, 8> left{}, right{};
    std::array<std::uint32_t, 16> offsets{};
    std::array<Audio, 3> audio{};

    Fixture() {
        const auto table = [&](std::vector<float>& samples, std::uint32_t log2_size) {
            samples.resize((std::size_t{1} << log2_size) + 1u);
            for (auto& sample : samples) sample = value();
            samples.back() = samples.front();
            return TableLevel{samples.data(), log2_size};
        };
        a = table(table_a, 11);
        b = table(table_b, 7);
        for (auto& phase : phases) phase = static_cast<std::uint32_t>(random());
        for (auto& inc : incs) inc = static_cast<std::uint32_t>(random()) >> 3;
        for (auto& gain : left) gain = value();
        for (auto& gain : right) gain = value();
        for (auto& offset : offsets) offset = static_cast<std::uint32_t>(random());
        for (auto& channel : audio)
            for (auto& sample : channel) sample = value();
    }
    float value() { return std::uniform_real_distribution<float>(-1.0f, 1.0f)(random); }
};

// Runs `kernel(phases, left, right, mono)` in both versions on copies of the fixture.
template <class Fast, class Reference> void compare(const Fixture& f, Fast fast, Reference reference) {
    auto phases_a = f.phases, phases_b = f.phases;
    auto audio_a = f.audio, audio_b = f.audio;
    fast(phases_a.data(), audio_a[0].data(), audio_a[1].data(), audio_a[2].data());
    reference(phases_b.data(), audio_b[0].data(), audio_b[1].data(), audio_b[2].data());
    CHECK(same_bits(phases_a, phases_b));
    CHECK(same_bits(audio_a, audio_b));
}
} // namespace

TEST_CASE("Wave Synth oscillator kernels match the scalar reference in every bit", "[unit][wave-synth]") {
    const Fixture f;
    const auto* pm = f.offsets.data();
    const auto *incs = f.incs.data();
    const auto *gl = f.left.data(), *gr = f.right.data();
    for (const auto n : lengths)
        for (int copies = 1; copies <= 8; ++copies)
            for (const bool with_mono : {false, true}) {
                CAPTURE(n, copies, with_mono);
                const auto both = [&](auto fast, auto reference) {
                    const auto run = [&](auto kernel) {
                        return [=](std::uint32_t* phases, float* l, float* r, float* mono) { kernel(phases, l, r, with_mono ? mono : nullptr); };
                    };
                    compare(f, run(fast), run(reference));
                };
                both([&](auto* p, float* l, float* r, float* m) { kernels::osc_one_tap_add(f.a, p, incs, gl, gr, copies, 0.3f, l, r, m, n); },
                     [&](auto* p, float* l, float* r, float* m) { scalar::osc_one_tap_add(f.a, p, incs, gl, gr, copies, 0.3f, l, r, m, n); });
                both([&](auto* p, float* l, float* r, float* m) { kernels::osc_one_tap_pm_add(f.a, p, incs, gl, gr, copies, 0.3f, pm, l, r, m, n); },
                     [&](auto* p, float* l, float* r, float* m) { scalar::osc_one_tap_pm_add(f.a, p, incs, gl, gr, copies, 0.3f, pm, l, r, m, n); });
                both([&](auto* p, float* l, float* r, float* m) { kernels::osc_pulse_add(f.b, p, incs, gl, gr, copies, 0.3f, 0x51234567u, l, r, m, n); },
                     [&](auto* p, float* l, float* r, float* m) { scalar::osc_pulse_add(f.b, p, incs, gl, gr, copies, 0.3f, 0x51234567u, l, r, m, n); });
                both([&](auto* p, float* l, float* r, float* m) { kernels::osc_pulse_pm_add(f.b, p, incs, gl, gr, copies, 0.3f, 0xe1234567u, pm, l, r, m, n); },
                     [&](auto* p, float* l, float* r, float* m) { scalar::osc_pulse_pm_add(f.b, p, incs, gl, gr, copies, 0.3f, 0xe1234567u, pm, l, r, m, n); });
                both([&](auto* p, float* l, float* r, float* m) { kernels::osc_morph_add(f.a, f.b, 0.37f, p, incs, gl, gr, copies, 0.3f, l, r, m, n); },
                     [&](auto* p, float* l, float* r, float* m) { scalar::osc_morph_add(f.a, f.b, 0.37f, p, incs, gl, gr, copies, 0.3f, l, r, m, n); });
                both([&](auto* p, float* l, float* r, float* m) { kernels::osc_morph_pm_add(f.a, f.b, 0.37f, p, incs, gl, gr, copies, 0.3f, pm, l, r, m, n); },
                     [&](auto* p, float* l, float* r, float* m) { scalar::osc_morph_pm_add(f.a, f.b, 0.37f, p, incs, gl, gr, copies, 0.3f, pm, l, r, m, n); });
            }
}

TEST_CASE("Wave Synth drive and filter kernels match the scalar reference in every bit", "[unit][wave-synth]") {
    struct Channel { kernels::SvfState first, second; };
    struct Voice {
        Audio left, right;
        Channel l, r;
        kernels::SvfCoeffs c1, s1, c2, s2;
        kernels::VoiceFilter view() { return {left.data(), right.data(), {l.first, r.first, c1, s1}, {l.second, r.second, c2, s2}}; }
    };
    Fixture f;
    const auto voice = [&] {
        const auto stage = [&](float scale) {
            return kernels::SvfCoeffs{f.value() * scale, f.value() * scale, f.value() * scale, f.value() * scale, f.value() * scale, f.value() * scale};
        };
        Voice v{};
        for (auto* channel : {&v.left, &v.right})
            for (auto& sample : *channel) sample = f.value();
        for (auto* channel : {&v.l, &v.r}) *channel = {{f.value(), f.value()}, {f.value(), f.value()}};
        v.c1 = stage(0.5f);
        v.s1 = stage(0.001f);
        v.c2 = stage(0.5f);
        v.s2 = stage(0.001f);
        return v;
    };
    for (const auto n : lengths) {
        CAPTURE(n);
        auto drive_a = f.audio[0], drive_b = f.audio[0];
        kernels::apply_drive_channel(drive_a.data(), n, 7.5f);
        scalar::apply_drive_channel(drive_b.data(), n, 7.5f);
        CHECK(same_bits(drive_a, drive_b));

        const std::array start{voice(), voice()};
        auto fast = start, reference = start;
        const auto matches = [&] {
            CHECK(same_bits(fast, reference));
            fast = reference = start;
        };
        for (auto* set : {&fast, &reference}) {
            auto& v = (*set)[0];
            (set == &fast ? kernels::svf_12_stereo : scalar::svf_12_stereo)(v.left.data(), v.right.data(), n, v.l.first, v.r.first, v.c1, v.s1);
        }
        matches();
        for (auto* set : {&fast, &reference}) {
            auto& v = (*set)[0];
            (set == &fast ? kernels::svf_low24_stereo : scalar::svf_low24_stereo)(v.left.data(), v.right.data(), n, v.l.first, v.l.second,
                                                                                v.r.first, v.r.second, v.c1, v.s1, v.c2, v.s2);
        }
        matches();
        kernels::svf_12_two_voices(fast[0].view(), fast[1].view(), n);
        scalar::svf_12_two_voices(reference[0].view(), reference[1].view(), n);
        matches();
        kernels::svf_low24_two_voices(fast[0].view(), fast[1].view(), n);
        scalar::svf_low24_two_voices(reference[0].view(), reference[1].view(), n);
        matches();
    }
}
