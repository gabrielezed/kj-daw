#pragma once

#include "patch.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace kj::native::wave_synth_detail::kernels {

struct SvfState {
    float ic1eq{0.0f};
    float ic2eq{0.0f};
};

struct SvfCoeffs {
    float a1{0.0f}, a2{0.0f}, a3{0.0f};
    float m0{0.0f}, m1{0.0f}, m2{0.0f};
};

// One filter stage of a stereo voice, and the audio of a voice with its two stages. Low 12 uses only the first.
struct StageView {
    SvfState &left, &right;
    SvfCoeffs& coeffs;
    const SvfCoeffs& step;
};
struct VoiceFilter {
    float *left, *right;
    StageView first, second;
};

// Plain scalar per-sample kernels over flat arrays: the reference for every other implementation, and the one that runs
// where none exists. Engine calls the names in `kernels`, chosen in kernels_select.hpp.
namespace scalar {

inline void osc_one_tap_add(const TableLevel& level, std::uint32_t* phases, const std::uint32_t* incs,
                            const float* gain_l, const float* gain_r, int copies, float mono_norm,
                            float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const float* samples = level.samples;
    const std::uint32_t shift = 32u - level.log2_size;
    const std::uint32_t mask = (1u << shift) - 1u;
    const float inv_scale = 1.0f / static_cast<float>(1u << shift);

    for (int c = 0; c < copies; ++c) {
        std::uint32_t ph = phases[c];
        const std::uint32_t inc = incs[c];
        const float gl = gain_l[c];
        const float gr = gain_r[c];
        if (out_mono) {
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t idx = ph >> shift;
                const float frac = static_cast<float>(ph & mask) * inv_scale;
                const float s = samples[idx] + (samples[idx + 1u] - samples[idx]) * frac;
                out_l[i] += s * gl;
                out_r[i] += s * gr;
                out_mono[i] += s * mono_norm;
                ph += inc;
            }
        } else {
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t idx = ph >> shift;
                const float frac = static_cast<float>(ph & mask) * inv_scale;
                const float s = samples[idx] + (samples[idx + 1u] - samples[idx]) * frac;
                out_l[i] += s * gl;
                out_r[i] += s * gr;
                ph += inc;
            }
        }
        phases[c] = ph;
    }
}

inline void osc_one_tap_pm_add(const TableLevel& level, std::uint32_t* phases, const std::uint32_t* incs,
                               const float* gain_l, const float* gain_r, int copies, float mono_norm,
                               const std::uint32_t* pm_offsets, float* out_l, float* out_r, float* out_mono,
                               std::size_t n) noexcept {
    const float* samples = level.samples;
    const std::uint32_t shift = 32u - level.log2_size;
    const std::uint32_t mask = (1u << shift) - 1u;
    const float inv_scale = 1.0f / static_cast<float>(1u << shift);

    for (int c = 0; c < copies; ++c) {
        std::uint32_t ph = phases[c];
        const std::uint32_t inc = incs[c];
        const float gl = gain_l[c];
        const float gr = gain_r[c];
        if (out_mono) {
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t p = ph + pm_offsets[i];
                const std::uint32_t idx = p >> shift;
                const float frac = static_cast<float>(p & mask) * inv_scale;
                const float s = samples[idx] + (samples[idx + 1u] - samples[idx]) * frac;
                out_l[i] += s * gl;
                out_r[i] += s * gr;
                out_mono[i] += s * mono_norm;
                ph += inc;
            }
        } else {
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t p = ph + pm_offsets[i];
                const std::uint32_t idx = p >> shift;
                const float frac = static_cast<float>(p & mask) * inv_scale;
                const float s = samples[idx] + (samples[idx + 1u] - samples[idx]) * frac;
                out_l[i] += s * gl;
                out_r[i] += s * gr;
                ph += inc;
            }
        }
        phases[c] = ph;
    }
}

inline void osc_pulse_add(const TableLevel& saw_level, std::uint32_t* phases, const std::uint32_t* incs,
                          const float* gain_l, const float* gain_r, int copies, float mono_norm,
                          std::uint32_t width_offset, float* out_l, float* out_r, float* out_mono,
                          std::size_t n) noexcept {
    const float* samples = saw_level.samples;
    const std::uint32_t shift = 32u - saw_level.log2_size;
    const std::uint32_t mask = (1u << shift) - 1u;
    const float inv_scale = 1.0f / static_cast<float>(1u << shift);

    for (int c = 0; c < copies; ++c) {
        std::uint32_t ph = phases[c];
        const std::uint32_t inc = incs[c];
        const float gl = gain_l[c];
        const float gr = gain_r[c];
        if (out_mono) {
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t idx0 = ph >> shift;
                const float frac0 = static_cast<float>(ph & mask) * inv_scale;
                const float s0 = samples[idx0] + (samples[idx0 + 1u] - samples[idx0]) * frac0;

                const std::uint32_t ph1 = ph + width_offset;
                const std::uint32_t idx1 = ph1 >> shift;
                const float frac1 = static_cast<float>(ph1 & mask) * inv_scale;
                const float s1 = samples[idx1] + (samples[idx1 + 1u] - samples[idx1]) * frac1;

                const float s = s0 - s1;
                out_l[i] += s * gl;
                out_r[i] += s * gr;
                out_mono[i] += s * mono_norm;
                ph += inc;
            }
        } else {
            for (std::size_t i = 0; i < n; ++i) {
                const std::uint32_t idx0 = ph >> shift;
                const float frac0 = static_cast<float>(ph & mask) * inv_scale;
                const float s0 = samples[idx0] + (samples[idx0 + 1u] - samples[idx0]) * frac0;

                const std::uint32_t ph1 = ph + width_offset;
                const std::uint32_t idx1 = ph1 >> shift;
                const float frac1 = static_cast<float>(ph1 & mask) * inv_scale;
                const float s1 = samples[idx1] + (samples[idx1 + 1u] - samples[idx1]) * frac1;

                const float s = s0 - s1;
                out_l[i] += s * gl;
                out_r[i] += s * gr;
                ph += inc;
            }
        }
        phases[c] = ph;
    }
}

inline void osc_pulse_pm_add(const TableLevel& saw_level, std::uint32_t* phases, const std::uint32_t* incs,
                             const float* gain_l, const float* gain_r, int copies, float mono_norm,
                             std::uint32_t width_offset, const std::uint32_t* pm_offsets,
                             float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const float* samples = saw_level.samples;
    const std::uint32_t shift = 32u - saw_level.log2_size;
    const std::uint32_t mask = (1u << shift) - 1u;
    const float inv_scale = 1.0f / static_cast<float>(1u << shift);

    for (int c = 0; c < copies; ++c) {
        std::uint32_t ph = phases[c];
        const std::uint32_t inc = incs[c];
        const float gl = gain_l[c];
        const float gr = gain_r[c];
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t p0 = ph + pm_offsets[i];
            const std::uint32_t idx0 = p0 >> shift;
            const float frac0 = static_cast<float>(p0 & mask) * inv_scale;
            const float s0 = samples[idx0] + (samples[idx0 + 1u] - samples[idx0]) * frac0;

            const std::uint32_t p1 = p0 + width_offset;
            const std::uint32_t idx1 = p1 >> shift;
            const float frac1 = static_cast<float>(p1 & mask) * inv_scale;
            const float s1 = samples[idx1] + (samples[idx1 + 1u] - samples[idx1]) * frac1;

            const float s = s0 - s1;
            out_l[i] += s * gl;
            out_r[i] += s * gr;
            if (out_mono) out_mono[i] += s * mono_norm;
            ph += inc;
        }
        phases[c] = ph;
    }
}

inline void osc_morph_add(const TableLevel& level_a, const TableLevel& level_b, float blend,
                          std::uint32_t* phases, const std::uint32_t* incs,
                          const float* gain_l, const float* gain_r, int copies, float mono_norm,
                          float* out_l, float* out_r, float* out_mono, std::size_t n) noexcept {
    const float* sa = level_a.samples;
    const float* sb = level_b.samples;
    const std::uint32_t shift_a = 32u - level_a.log2_size;
    const std::uint32_t mask_a = (1u << shift_a) - 1u;
    const float inv_a = 1.0f / static_cast<float>(1u << shift_a);
    const std::uint32_t shift_b = 32u - level_b.log2_size;
    const std::uint32_t mask_b = (1u << shift_b) - 1u;
    const float inv_b = 1.0f / static_cast<float>(1u << shift_b);
    const float wa = 1.0f - blend;
    const float wb = blend;

    for (int c = 0; c < copies; ++c) {
        std::uint32_t ph = phases[c];
        const std::uint32_t inc = incs[c];
        const float gl = gain_l[c];
        const float gr = gain_r[c];
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t ia = ph >> shift_a;
            const float fa = static_cast<float>(ph & mask_a) * inv_a;
            const float va = sa[ia] + (sa[ia + 1u] - sa[ia]) * fa;

            const std::uint32_t ib = ph >> shift_b;
            const float fb = static_cast<float>(ph & mask_b) * inv_b;
            const float vb = sb[ib] + (sb[ib + 1u] - sb[ib]) * fb;

            const float s = va * wa + vb * wb;
            out_l[i] += s * gl;
            out_r[i] += s * gr;
            if (out_mono) out_mono[i] += s * mono_norm;
            ph += inc;
        }
        phases[c] = ph;
    }
}

inline void osc_morph_pm_add(const TableLevel& level_a, const TableLevel& level_b, float blend,
                             std::uint32_t* phases, const std::uint32_t* incs,
                             const float* gain_l, const float* gain_r, int copies, float mono_norm,
                             const std::uint32_t* pm_offsets, float* out_l, float* out_r, float* out_mono,
                             std::size_t n) noexcept {
    const float* sa = level_a.samples;
    const float* sb = level_b.samples;
    const std::uint32_t shift_a = 32u - level_a.log2_size;
    const std::uint32_t mask_a = (1u << shift_a) - 1u;
    const float inv_a = 1.0f / static_cast<float>(1u << shift_a);
    const std::uint32_t shift_b = 32u - level_b.log2_size;
    const std::uint32_t mask_b = (1u << shift_b) - 1u;
    const float inv_b = 1.0f / static_cast<float>(1u << shift_b);
    const float wa = 1.0f - blend;
    const float wb = blend;

    for (int c = 0; c < copies; ++c) {
        std::uint32_t ph = phases[c];
        const std::uint32_t inc = incs[c];
        const float gl = gain_l[c];
        const float gr = gain_r[c];
        for (std::size_t i = 0; i < n; ++i) {
            const std::uint32_t p = ph + pm_offsets[i];
            const std::uint32_t ia = p >> shift_a;
            const float fa = static_cast<float>(p & mask_a) * inv_a;
            const float va = sa[ia] + (sa[ia + 1u] - sa[ia]) * fa;

            const std::uint32_t ib = p >> shift_b;
            const float fb = static_cast<float>(p & mask_b) * inv_b;
            const float vb = sb[ib] + (sb[ib + 1u] - sb[ib]) * fb;

            const float s = va * wa + vb * wb;
            out_l[i] += s * gl;
            out_r[i] += s * gr;
            if (out_mono) out_mono[i] += s * mono_norm;
            ph += inc;
        }
        phases[c] = ph;
    }
}

inline void apply_drive_channel(float* buf, std::size_t n, float gain) noexcept {
    for (std::size_t i = 0; i < n; ++i) {
        const float x = std::clamp(buf[i] * gain, -3.0f, 3.0f);
        const float x2 = x * x;
        buf[i] = x * (27.0f + x2) / (27.0f + 9.0f * x2);
    }
}

inline void svf_12_channel(float* buf, std::size_t n, SvfState& st,
                           SvfCoeffs& c, const SvfCoeffs& step) noexcept {
    float ic1 = st.ic1eq;
    float ic2 = st.ic2eq;
    float a1 = c.a1, a2 = c.a2, a3 = c.a3;
    float m0 = c.m0, m1 = c.m1, m2 = c.m2;
    const float da1 = step.a1, da2 = step.a2, da3 = step.a3;
    const float dm0 = step.m0, dm1 = step.m1, dm2 = step.m2;
    for (std::size_t i = 0; i < n; ++i) {
        const float v0 = buf[i];
        const float v3 = v0 - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        buf[i] = m0 * v0 + m1 * v1 + m2 * v2;
        a1 += da1; a2 += da2; a3 += da3;
        m0 += dm0; m1 += dm1; m2 += dm2;
    }
    st.ic1eq = ic1;
    st.ic2eq = ic2;
    c.a1 = a1; c.a2 = a2; c.a3 = a3;
    c.m0 = m0; c.m1 = m1; c.m2 = m2;
}

inline void svf_12_stereo(float* left, float* right, std::size_t n,
                          SvfState& st_l, SvfState& st_r,
                          SvfCoeffs& c, const SvfCoeffs& step) noexcept {
    float ic1_l = st_l.ic1eq, ic2_l = st_l.ic2eq;
    float ic1_r = st_r.ic1eq, ic2_r = st_r.ic2eq;
    float a1 = c.a1, a2 = c.a2, a3 = c.a3;
    float m0 = c.m0, m1 = c.m1, m2 = c.m2;
    const float da1 = step.a1, da2 = step.a2, da3 = step.a3;
    const float dm0 = step.m0, dm1 = step.m1, dm2 = step.m2;
    for (std::size_t i = 0; i < n; ++i) {
        const float v0_l = left[i];
        const float v3_l = v0_l - ic2_l;
        const float v1_l = a1 * ic1_l + a2 * v3_l;
        const float v2_l = ic2_l + a2 * ic1_l + a3 * v3_l;
        ic1_l = 2.0f * v1_l - ic1_l;
        ic2_l = 2.0f * v2_l - ic2_l;
        left[i] = m0 * v0_l + m1 * v1_l + m2 * v2_l;

        const float v0_r = right[i];
        const float v3_r = v0_r - ic2_r;
        const float v1_r = a1 * ic1_r + a2 * v3_r;
        const float v2_r = ic2_r + a2 * ic1_r + a3 * v3_r;
        ic1_r = 2.0f * v1_r - ic1_r;
        ic2_r = 2.0f * v2_r - ic2_r;
        right[i] = m0 * v0_r + m1 * v1_r + m2 * v2_r;

        a1 += da1; a2 += da2; a3 += da3;
        m0 += dm0; m1 += dm1; m2 += dm2;
    }
    st_l.ic1eq = ic1_l; st_l.ic2eq = ic2_l;
    st_r.ic1eq = ic1_r; st_r.ic2eq = ic2_r;
    c.a1 = a1; c.a2 = a2; c.a3 = a3;
    c.m0 = m0; c.m1 = m1; c.m2 = m2;
}

inline void svf_low24_channel(float* buf, std::size_t n,
                              SvfState& st1, SvfState& st2,
                              SvfCoeffs& c1, const SvfCoeffs& s1,
                              SvfCoeffs& c2, const SvfCoeffs& s2) noexcept {
    float ic1_1 = st1.ic1eq, ic2_1 = st1.ic2eq;
    float ic1_2 = st2.ic1eq, ic2_2 = st2.ic2eq;
    float a1_1 = c1.a1, a2_1 = c1.a2, a3_1 = c1.a3;
    float a1_2 = c2.a1, a2_2 = c2.a2, a3_2 = c2.a3;
    for (std::size_t i = 0; i < n; ++i) {
        const float v3_1 = buf[i] - ic2_1;
        const float v1_1 = a1_1 * ic1_1 + a2_1 * v3_1;
        const float v2_1 = ic2_1 + a2_1 * ic1_1 + a3_1 * v3_1;
        ic1_1 = 2.0f * v1_1 - ic1_1;
        ic2_1 = 2.0f * v2_1 - ic2_1;

        const float v3_2 = v2_1 - ic2_2;
        const float v1_2 = a1_2 * ic1_2 + a2_2 * v3_2;
        const float v2_2 = ic2_2 + a2_2 * ic1_2 + a3_2 * v3_2;
        ic1_2 = 2.0f * v1_2 - ic1_2;
        ic2_2 = 2.0f * v2_2 - ic2_2;

        buf[i] = v2_2;
        a1_1 += s1.a1; a2_1 += s1.a2; a3_1 += s1.a3;
        a1_2 += s2.a1; a2_2 += s2.a2; a3_2 += s2.a3;
    }
    st1.ic1eq = ic1_1; st1.ic2eq = ic2_1;
    st2.ic1eq = ic1_2; st2.ic2eq = ic2_2;
    c1.a1 = a1_1; c1.a2 = a2_1; c1.a3 = a3_1;
    c2.a1 = a1_2; c2.a2 = a2_2; c2.a3 = a3_2;
}

inline void svf_low24_stereo(float* left, float* right, std::size_t n,
                             SvfState& st1_l, SvfState& st2_l,
                             SvfState& st1_r, SvfState& st2_r,
                             SvfCoeffs& c1, const SvfCoeffs& s1,
                             SvfCoeffs& c2, const SvfCoeffs& s2) noexcept {
    float ic1_1l = st1_l.ic1eq, ic2_1l = st1_l.ic2eq;
    float ic1_2l = st2_l.ic1eq, ic2_2l = st2_l.ic2eq;
    float ic1_1r = st1_r.ic1eq, ic2_1r = st1_r.ic2eq;
    float ic1_2r = st2_r.ic1eq, ic2_2r = st2_r.ic2eq;
    float a1_1 = c1.a1, a2_1 = c1.a2, a3_1 = c1.a3;
    float a1_2 = c2.a1, a2_2 = c2.a2, a3_2 = c2.a3;
    for (std::size_t i = 0; i < n; ++i) {
        const float v3_1l = left[i] - ic2_1l;
        const float v1_1l = a1_1 * ic1_1l + a2_1 * v3_1l;
        const float v2_1l = ic2_1l + a2_1 * ic1_1l + a3_1 * v3_1l;
        ic1_1l = 2.0f * v1_1l - ic1_1l;
        ic2_1l = 2.0f * v2_1l - ic2_1l;

        const float v3_2l = v2_1l - ic2_2l;
        const float v1_2l = a1_2 * ic1_2l + a2_2 * v3_2l;
        const float v2_2l = ic2_2l + a2_2 * ic1_2l + a3_2 * v3_2l;
        ic1_2l = 2.0f * v1_2l - ic1_2l;
        ic2_2l = 2.0f * v2_2l - ic2_2l;
        left[i] = v2_2l;

        const float v3_1r = right[i] - ic2_1r;
        const float v1_1r = a1_1 * ic1_1r + a2_1 * v3_1r;
        const float v2_1r = ic2_1r + a2_1 * ic1_1r + a3_1 * v3_1r;
        ic1_1r = 2.0f * v1_1r - ic1_1r;
        ic2_1r = 2.0f * v2_1r - ic2_1r;

        const float v3_2r = v2_1r - ic2_2r;
        const float v1_2r = a1_2 * ic1_2r + a2_2 * v3_2r;
        const float v2_2r = ic2_2r + a2_2 * ic1_2r + a3_2 * v3_2r;
        ic1_2r = 2.0f * v1_2r - ic1_2r;
        ic2_2r = 2.0f * v2_2r - ic2_2r;
        right[i] = v2_2r;

        a1_1 += s1.a1; a2_1 += s1.a2; a3_1 += s1.a3;
        a1_2 += s2.a1; a2_2 += s2.a2; a3_2 += s2.a3;
    }
    st1_l.ic1eq = ic1_1l; st1_l.ic2eq = ic2_1l;
    st2_l.ic1eq = ic1_2l; st2_l.ic2eq = ic2_2l;
    st1_r.ic1eq = ic1_1r; st1_r.ic2eq = ic2_1r;
    st2_r.ic1eq = ic1_2r; st2_r.ic2eq = ic2_2r;
    c1.a1 = a1_1; c1.a2 = a2_1; c1.a3 = a3_1;
    c2.a1 = a1_2; c2.a2 = a2_2; c2.a3 = a3_2;
}

inline void svf_12_two_voices(const VoiceFilter& a, const VoiceFilter& b, std::size_t n) noexcept {
    for (const auto* v : {&a, &b})
        svf_12_stereo(v->left, v->right, n, v->first.left, v->first.right, v->first.coeffs, v->first.step);
}

inline void svf_low24_two_voices(const VoiceFilter& a, const VoiceFilter& b, std::size_t n) noexcept {
    for (const auto* v : {&a, &b})
        svf_low24_stereo(v->left, v->right, n, v->first.left, v->second.left, v->first.right, v->second.right,
                         v->first.coeffs, v->first.step, v->second.coeffs, v->second.step);
}

inline void amp_ramp_mix_add(const float* in_l, const float* in_r, float* out_l, float* out_r,
                             std::size_t n, float& amp, float amp_step,
                             float& pan_l, float pan_l_step, float& pan_r, float pan_r_step,
                             bool fading, float& fade, float fade_step) noexcept {
    float a = amp;
    float pl = pan_l;
    float pr = pan_r;
    if (fading) {
        float f = fade;
        for (std::size_t i = 0; i < n; ++i) {
            const float g = a * (f > 0.0f ? f : 0.0f);
            out_l[i] += in_l[i] * g * pl;
            out_r[i] += in_r[i] * g * pr;
            a += amp_step;
            pl += pan_l_step;
            pr += pan_r_step;
            f += fade_step;
        }
        fade = f;
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            out_l[i] += in_l[i] * a * pl;
            out_r[i] += in_r[i] * a * pr;
            a += amp_step;
            pl += pan_l_step;
            pr += pan_r_step;
        }
    }
    amp = a;
    pan_l = pl;
    pan_r = pr;
}

} // namespace scalar
} // namespace kj::native::wave_synth_detail::kernels
