#pragma once

#include "kernels.hpp"

#if defined(__x86_64__) || defined(_M_X64)
#include "kernels_sse2.hpp"
#define KJ_WAVE_SYNTH_FAST_KERNELS sse2
#else
#define KJ_WAVE_SYNTH_FAST_KERNELS scalar
#endif

// The kernels that Engine runs: the fastest version for this processor family.
namespace kj::native::wave_synth_detail::kernels {

using KJ_WAVE_SYNTH_FAST_KERNELS::osc_one_tap_add;
using KJ_WAVE_SYNTH_FAST_KERNELS::osc_one_tap_pm_add;
using KJ_WAVE_SYNTH_FAST_KERNELS::osc_pulse_add;
using KJ_WAVE_SYNTH_FAST_KERNELS::osc_pulse_pm_add;
using KJ_WAVE_SYNTH_FAST_KERNELS::osc_morph_add;
using KJ_WAVE_SYNTH_FAST_KERNELS::osc_morph_pm_add;
using KJ_WAVE_SYNTH_FAST_KERNELS::apply_drive_channel;
using KJ_WAVE_SYNTH_FAST_KERNELS::svf_12_stereo;
using KJ_WAVE_SYNTH_FAST_KERNELS::svf_low24_stereo;
using KJ_WAVE_SYNTH_FAST_KERNELS::svf_12_two_voices;
using KJ_WAVE_SYNTH_FAST_KERNELS::svf_low24_two_voices;
// One channel, or ramps that depend on the sample before: SSE2 gains nothing.
using scalar::svf_12_channel;
using scalar::svf_low24_channel;
using scalar::amp_ramp_mix_add;

} // namespace kj::native::wave_synth_detail::kernels

#undef KJ_WAVE_SYNTH_FAST_KERNELS
