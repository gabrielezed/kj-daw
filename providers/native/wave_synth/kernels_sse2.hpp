#pragma once

#include "kernels.hpp"

#include <array>
#include <emmintrin.h>

// SSE2 versions of the scalar kernels. Every x86-64 processor has SSE2, so nothing is detected at run time. They do the
// same operations in the same order for each sample and give the same bits, so a block may be split anywhere.
namespace kj::native::wave_synth_detail::kernels::sse2 {

// Four samples of a table with linear interpolation. The two neighbours of a sample are loaded together.
struct Tap {
    const float* samples;
    std::uint64_t padding{}; // The registers need 16-byte alignment, and MSVC warns about padding that is not written out.
    __m128i shift, mask;
    __m128 scale;

    explicit Tap(const TableLevel& level) noexcept
        : samples(level.samples), shift(_mm_cvtsi32_si128(static_cast<int>(32u - level.log2_size))),
          mask(_mm_set1_epi32(static_cast<int>((1u << (32u - level.log2_size)) - 1u))),
          scale(_mm_set1_ps(1.0f / static_cast<float>(1u << (32u - level.log2_size)))) {}

    __m128 operator()(__m128i phase) const noexcept {
        const __m128i index = _mm_srl_epi32(phase, shift);
        const auto low = static_cast<std::uint64_t>(_mm_cvtsi128_si64(index));
        const auto high = static_cast<std::uint64_t>(_mm_cvtsi128_si64(_mm_unpackhi_epi64(index, index)));
        const __m128 pair01 = pairs(low & 0xffffffffu, low >> 32);
        const __m128 pair23 = pairs(high & 0xffffffffu, high >> 32);
        const __m128 first = _mm_shuffle_ps(pair01, pair23, _MM_SHUFFLE(2, 0, 2, 0));
        const __m128 second = _mm_shuffle_ps(pair01, pair23, _MM_SHUFFLE(3, 1, 3, 1));
        const __m128 fraction = _mm_mul_ps(_mm_cvtepi32_ps(_mm_and_si128(phase, mask)), scale);
        return _mm_add_ps(first, _mm_mul_ps(_mm_sub_ps(second, first), fraction));
    }

private:
    __m128 pairs(std::uint64_t a, std::uint64_t b) const noexcept {
        // Load two floats at any 4-byte offset; loading them through a double pointer required
        // 8-byte alignment and was undefined for odd sample indices.
        const auto low = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(samples + a));
        const auto high = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(samples + b));
        return _mm_castsi128_ps(_mm_unpacklo_epi64(low, high));
    }
};

// The shared loop of all oscillators. It keeps four output samples in registers while it adds all copies. `read` gives
// four samples for four phases. Returns how many samples it wrote; the scalar kernel does the rest.
template <class Read>
inline std::size_t add_copies(const Read& read, std::uint32_t* phases, const std::uint32_t* incs, const float* gain_l,
                              const float* gain_r, int copies, float mono_norm, const std::uint32_t* pm_offsets,
                              float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const std::size_t whole = n & ~std::size_t{3};
    if (whole == 0u) return 0u;
    struct Copy { __m128i phase, step; __m128 left, right; };
    std::array<Copy, 8> state; // At most eight unison copies
    const auto count = static_cast<std::size_t>(copies);
    for (std::size_t c = 0; c < count; ++c) {
        const std::uint32_t ph = phases[c], inc = incs[c];
        state[c] = {_mm_setr_epi32(static_cast<int>(ph), static_cast<int>(ph + inc), static_cast<int>(ph + 2u * inc), static_cast<int>(ph + 3u * inc)),
                    _mm_set1_epi32(static_cast<int>(4u * inc)), _mm_set1_ps(gain_l[c]), _mm_set1_ps(gain_r[c])};
        phases[c] = ph + static_cast<std::uint32_t>(whole) * inc;
    }
    const __m128 norm = _mm_set1_ps(mono_norm);
    for (std::size_t i = 0; i < whole; i += 4) {
        __m128 left = _mm_loadu_ps(out_l + i), right = _mm_loadu_ps(out_r + i);
        __m128 mono = out_mono ? _mm_loadu_ps(out_mono + i) : _mm_setzero_ps();
        const __m128i offset = pm_offsets ? _mm_loadu_si128(reinterpret_cast<const __m128i*>(pm_offsets + i)) : _mm_setzero_si128();
        for (std::size_t c = 0; c < count; ++c) {
            auto& copy = state[c];
            const __m128 s = read(_mm_add_epi32(copy.phase, offset));
            copy.phase = _mm_add_epi32(copy.phase, copy.step);
            left = _mm_add_ps(left, _mm_mul_ps(s, copy.left));
            right = _mm_add_ps(right, _mm_mul_ps(s, copy.right));
            if (out_mono) mono = _mm_add_ps(mono, _mm_mul_ps(s, norm));
        }
        _mm_storeu_ps(out_l + i, left);
        _mm_storeu_ps(out_r + i, right);
        if (out_mono) _mm_storeu_ps(out_mono + i, mono);
    }
    return whole;
}

inline float* after(float* out, std::size_t done) noexcept { return out ? out + done : nullptr; }

inline void osc_one_tap_add(const TableLevel& level, std::uint32_t* phases, const std::uint32_t* incs,
                            const float* gain_l, const float* gain_r, int copies, float mono_norm,
                            float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const auto done = add_copies(Tap(level), phases, incs, gain_l, gain_r, copies, mono_norm, nullptr, out_l, out_r, out_mono, n);
    if (done < n)
        scalar::osc_one_tap_add(level, phases, incs, gain_l, gain_r, copies, mono_norm,
                                out_l + done, out_r + done, after(out_mono, done), n - done);
}

inline void osc_one_tap_pm_add(const TableLevel& level, std::uint32_t* phases, const std::uint32_t* incs,
                               const float* gain_l, const float* gain_r, int copies, float mono_norm,
                               const std::uint32_t* pm_offsets, float* out_l, float* out_r, float* out_mono,
                               std::size_t n) noexcept {
    const auto done = add_copies(Tap(level), phases, incs, gain_l, gain_r, copies, mono_norm, pm_offsets, out_l, out_r, out_mono, n);
    if (done < n)
        scalar::osc_one_tap_pm_add(level, phases, incs, gain_l, gain_r, copies, mono_norm, pm_offsets + done,
                                   out_l + done, out_r + done, after(out_mono, done), n - done);
}

// A pulse is a saw minus the same saw shifted by the width.
struct PulseRead {
    Tap saw;
    __m128i width;
    PulseRead(const TableLevel& level, std::uint32_t width_offset) noexcept
        : saw(level), width(_mm_set1_epi32(static_cast<int>(width_offset))) {}
    __m128 operator()(__m128i phase) const noexcept { return _mm_sub_ps(saw(phase), saw(_mm_add_epi32(phase, width))); }
};

inline void osc_pulse_add(const TableLevel& saw_level, std::uint32_t* phases, const std::uint32_t* incs,
                          const float* gain_l, const float* gain_r, int copies, float mono_norm,
                          std::uint32_t width_offset, float* out_l, float* out_r, float* out_mono,
                          std::size_t n) noexcept {
    const auto done = add_copies(PulseRead(saw_level, width_offset), phases, incs, gain_l, gain_r, copies, mono_norm,
                                 nullptr, out_l, out_r, out_mono, n);
    if (done < n)
        scalar::osc_pulse_add(saw_level, phases, incs, gain_l, gain_r, copies, mono_norm, width_offset,
                              out_l + done, out_r + done, after(out_mono, done), n - done);
}

inline void osc_pulse_pm_add(const TableLevel& saw_level, std::uint32_t* phases, const std::uint32_t* incs,
                             const float* gain_l, const float* gain_r, int copies, float mono_norm,
                             std::uint32_t width_offset, const std::uint32_t* pm_offsets,
                             float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const auto done = add_copies(PulseRead(saw_level, width_offset), phases, incs, gain_l, gain_r, copies, mono_norm,
                                 pm_offsets, out_l, out_r, out_mono, n);
    if (done < n)
        scalar::osc_pulse_pm_add(saw_level, phases, incs, gain_l, gain_r, copies, mono_norm, width_offset,
                                 pm_offsets + done, out_l + done, out_r + done, after(out_mono, done), n - done);
}

struct MorphRead {
    Tap a, b;
    __m128 weight_a, weight_b;
    MorphRead(const TableLevel& level_a, const TableLevel& level_b, float blend) noexcept
        : a(level_a), b(level_b), weight_a(_mm_set1_ps(1.0f - blend)), weight_b(_mm_set1_ps(blend)) {}
    __m128 operator()(__m128i phase) const noexcept {
        return _mm_add_ps(_mm_mul_ps(a(phase), weight_a), _mm_mul_ps(b(phase), weight_b));
    }
};

inline void osc_morph_add(const TableLevel& level_a, const TableLevel& level_b, float blend,
                          std::uint32_t* phases, const std::uint32_t* incs,
                          const float* gain_l, const float* gain_r, int copies, float mono_norm,
                          float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const auto done = add_copies(MorphRead(level_a, level_b, blend), phases, incs, gain_l, gain_r, copies, mono_norm,
                                 nullptr, out_l, out_r, out_mono, n);
    if (done < n)
        scalar::osc_morph_add(level_a, level_b, blend, phases, incs, gain_l, gain_r, copies, mono_norm,
                              out_l + done, out_r + done, after(out_mono, done), n - done);
}

inline void osc_morph_pm_add(const TableLevel& level_a, const TableLevel& level_b, float blend,
                             std::uint32_t* phases, const std::uint32_t* incs,
                             const float* gain_l, const float* gain_r, int copies, float mono_norm,
                             const std::uint32_t* pm_offsets, float* out_l, float* out_r, float* out_mono,
                             std::size_t n) noexcept {
    const auto done = add_copies(MorphRead(level_a, level_b, blend), phases, incs, gain_l, gain_r, copies, mono_norm,
                                 pm_offsets, out_l, out_r, out_mono, n);
    if (done < n)
        scalar::osc_morph_pm_add(level_a, level_b, blend, phases, incs, gain_l, gain_r, copies, mono_norm,
                                 pm_offsets + done, out_l + done, out_r + done, after(out_mono, done), n - done);
}

inline void apply_drive_channel(float* buf, std::size_t n, float gain) noexcept {
    const __m128 amount = _mm_set1_ps(gain), low = _mm_set1_ps(-3.0f), high = _mm_set1_ps(3.0f);
    const __m128 c27 = _mm_set1_ps(27.0f), c9 = _mm_set1_ps(9.0f);
    std::size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128 x = _mm_min_ps(_mm_max_ps(_mm_mul_ps(_mm_loadu_ps(buf + i), amount), low), high);
        const __m128 x2 = _mm_mul_ps(x, x);
        _mm_storeu_ps(buf + i, _mm_div_ps(_mm_mul_ps(x, _mm_add_ps(c27, x2)), _mm_add_ps(c27, _mm_mul_ps(c9, x2))));
    }
    if (i < n) scalar::apply_drive_channel(buf + i, n - i, gain);
}

// The channels of two voices, in the order left and right of the first, left and right of the second. A filter waits for
// its last sample, so four at once take as long as one. A single voice leaves the upper half unused.
struct Lanes {
    float *left_a, *right_a, *left_b, *right_b;
    __m128 load(std::size_t i) const noexcept {
        const __m128 a = _mm_unpacklo_ps(_mm_load_ss(left_a + i), _mm_load_ss(right_a + i));
        return left_b ? _mm_movelh_ps(a, _mm_unpacklo_ps(_mm_load_ss(left_b + i), _mm_load_ss(right_b + i))) : a;
    }
    void store(std::size_t i, __m128 value) const noexcept {
        _mm_store_ss(left_a + i, value);
        _mm_store_ss(right_a + i, _mm_shuffle_ps(value, value, _MM_SHUFFLE(1, 1, 1, 1)));
        if (!left_b) return;
        _mm_store_ss(left_b + i, _mm_movehl_ps(value, value));
        _mm_store_ss(right_b + i, _mm_shuffle_ps(value, value, _MM_SHUFFLE(3, 3, 3, 3)));
    }
};

inline __m128 per_voice(float a, float b) noexcept { return _mm_setr_ps(a, a, b, b); }
inline void read_back(__m128 value, float& a, float& b) noexcept {
    _mm_store_ss(&a, value);
    _mm_store_ss(&b, _mm_movehl_ps(value, value));
}

// One state-variable stage.
struct Stage {
    __m128 ic1, ic2, a1, a2, a3, da1, da2, da3;
    Stage(const StageView& a, const StageView& b) noexcept
        : ic1(_mm_setr_ps(a.left.ic1eq, a.right.ic1eq, b.left.ic1eq, b.right.ic1eq)),
          ic2(_mm_setr_ps(a.left.ic2eq, a.right.ic2eq, b.left.ic2eq, b.right.ic2eq)),
          a1(per_voice(a.coeffs.a1, b.coeffs.a1)), a2(per_voice(a.coeffs.a2, b.coeffs.a2)), a3(per_voice(a.coeffs.a3, b.coeffs.a3)),
          da1(per_voice(a.step.a1, b.step.a1)), da2(per_voice(a.step.a2, b.step.a2)), da3(per_voice(a.step.a3, b.step.a3)) {}
    struct Outputs { __m128 band, low; };
    Outputs next(__m128 input) noexcept {
        const __m128 v3 = _mm_sub_ps(input, ic2);
        const __m128 v1 = _mm_add_ps(_mm_mul_ps(a1, ic1), _mm_mul_ps(a2, v3));
        const __m128 v2 = _mm_add_ps(_mm_add_ps(ic2, _mm_mul_ps(a2, ic1)), _mm_mul_ps(a3, v3));
        ic1 = _mm_sub_ps(_mm_add_ps(v1, v1), ic1);
        ic2 = _mm_sub_ps(_mm_add_ps(v2, v2), ic2);
        a1 = _mm_add_ps(a1, da1);
        a2 = _mm_add_ps(a2, da2);
        a3 = _mm_add_ps(a3, da3);
        return {v1, v2};
    }
    // `b` first: for a single voice both views are the same one, and `a` holds the result.
    void finish(const StageView& a, const StageView& b) const noexcept {
        alignas(16) std::array<float, 4> one, two;
        _mm_store_ps(one.data(), ic1);
        _mm_store_ps(two.data(), ic2);
        b.left = {one[2], two[2]};
        b.right = {one[3], two[3]};
        a.left = {one[0], two[0]};
        a.right = {one[1], two[1]};
        float unused_a1, unused_a2, unused_a3;
        const bool single = &a.coeffs == &b.coeffs;
        read_back(a1, a.coeffs.a1, single ? unused_a1 : b.coeffs.a1);
        read_back(a2, a.coeffs.a2, single ? unused_a2 : b.coeffs.a2);
        read_back(a3, a.coeffs.a3, single ? unused_a3 : b.coeffs.a3);
    }
};

inline void filter_12(const Lanes& lanes, std::size_t n, const StageView& a, const StageView& b) noexcept {
    Stage stage(a, b);
    __m128 m0 = per_voice(a.coeffs.m0, b.coeffs.m0), m1 = per_voice(a.coeffs.m1, b.coeffs.m1), m2 = per_voice(a.coeffs.m2, b.coeffs.m2);
    const __m128 dm0 = per_voice(a.step.m0, b.step.m0), dm1 = per_voice(a.step.m1, b.step.m1), dm2 = per_voice(a.step.m2, b.step.m2);
    for (std::size_t i = 0; i < n; ++i) {
        const __m128 v0 = lanes.load(i);
        const auto v = stage.next(v0);
        lanes.store(i, _mm_add_ps(_mm_add_ps(_mm_mul_ps(m0, v0), _mm_mul_ps(m1, v.band)), _mm_mul_ps(m2, v.low)));
        m0 = _mm_add_ps(m0, dm0);
        m1 = _mm_add_ps(m1, dm1);
        m2 = _mm_add_ps(m2, dm2);
    }
    stage.finish(a, b);
    float unused_m0, unused_m1, unused_m2;
    const bool single = &a.coeffs == &b.coeffs;
    read_back(m0, a.coeffs.m0, single ? unused_m0 : b.coeffs.m0);
    read_back(m1, a.coeffs.m1, single ? unused_m1 : b.coeffs.m1);
    read_back(m2, a.coeffs.m2, single ? unused_m2 : b.coeffs.m2);
}

inline void filter_24(const Lanes& lanes, std::size_t n, const StageView& a1, const StageView& a2, const StageView& b1,
                      const StageView& b2) noexcept {
    Stage first(a1, b1), second(a2, b2);
    for (std::size_t i = 0; i < n; ++i) lanes.store(i, second.next(first.next(lanes.load(i)).low).low);
    first.finish(a1, b1);
    second.finish(a2, b2);
}

inline void svf_12_stereo(float* left, float* right, std::size_t n, SvfState& st_l, SvfState& st_r,
                          SvfCoeffs& c, const SvfCoeffs& step) noexcept {
    const StageView stage{st_l, st_r, c, step};
    filter_12({left, right, nullptr, nullptr}, n, stage, stage);
}

inline void svf_low24_stereo(float* left, float* right, std::size_t n, SvfState& st1_l, SvfState& st2_l,
                             SvfState& st1_r, SvfState& st2_r, SvfCoeffs& c1, const SvfCoeffs& s1,
                             SvfCoeffs& c2, const SvfCoeffs& s2) noexcept {
    const StageView first{st1_l, st1_r, c1, s1}, second{st2_l, st2_r, c2, s2};
    filter_24({left, right, nullptr, nullptr}, n, first, second, first, second);
}

inline void svf_12_two_voices(const VoiceFilter& a, const VoiceFilter& b, std::size_t n) noexcept {
    filter_12({a.left, a.right, b.left, b.right}, n, a.first, b.first);
}

inline void svf_low24_two_voices(const VoiceFilter& a, const VoiceFilter& b, std::size_t n) noexcept {
    filter_24({a.left, a.right, b.left, b.right}, n, a.first, a.second, b.first, b.second);
}

} // namespace kj::native::wave_synth_detail::kernels::sse2
