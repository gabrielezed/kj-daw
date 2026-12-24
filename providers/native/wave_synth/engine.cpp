#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kj::native::wave_synth_detail {
namespace {

inline constexpr float inv_sqrt2 = 0.7071067811865475244f;
inline constexpr float sqrt2 = 1.4142135623730950488f;

inline float midi_note_to_hz(float note_st) noexcept {
    return 440.0f * std::exp2((note_st - 69.0f) * (1.0f / 12.0f));
}

inline void constant_power_pan(float pan, float& gain_l, float& gain_r) noexcept {
    const float clamped = std::clamp(pan, -1.0f, 1.0f);
    const float angle = (clamped + 1.0f) * (std::numbers::pi_v<float> * 0.25f);
    gain_l = std::cos(angle);
    gain_r = std::sin(angle);
}

inline float noise_color_coeff(float color, unsigned rate) noexcept {
    if (color <= 0.0f || rate == 0u) return 1.0f;
    const double fc = 20000.0 * std::pow(200.0 / 20000.0, static_cast<double>(std::clamp(color, 0.0f, 1.0f)));
    const double a = 1.0 - std::exp(-2.0 * std::numbers::pi * fc / static_cast<double>(rate));
    return static_cast<float>(std::clamp(a, 0.0001, 1.0));
}

} // namespace

kernels::SvfCoeffs Engine::compute_svf_coeffs(FilterType type, float cutoff_hz, float q, unsigned rate) noexcept {
    kernels::SvfCoeffs c{};
    if (type == FilterType::off || rate == 0u) {
        c.m0 = 1.0f;
        c.m1 = 0.0f;
        c.m2 = 0.0f;
        return c;
    }
    const float max_fc = 0.45f * static_cast<float>(rate);
    const float fc = std::clamp(cutoff_hz, 20.0f, max_fc);
    const float safe_q = std::clamp(q, 0.5f, 20.0f);
    const float g = std::tan(std::numbers::pi_v<float> * fc / static_cast<float>(rate));
    const float k = 1.0f / safe_q;
    const float a1 = 1.0f / (1.0f + g * (g + k));
    const float a2 = g * a1;
    const float a3 = g * a2;
    c.a1 = a1;
    c.a2 = a2;
    c.a3 = a3;
    switch (type) {
    case FilterType::off:
        c.m0 = 1.0f; c.m1 = 0.0f; c.m2 = 0.0f;
        break;
    case FilterType::low_12:
    case FilterType::low_24:
        c.m0 = 0.0f; c.m1 = 0.0f; c.m2 = 1.0f;
        break;
    case FilterType::band_12:
        c.m0 = 0.0f; c.m1 = k; c.m2 = 0.0f;
        break;
    case FilterType::high_12:
        c.m0 = 1.0f; c.m1 = -k; c.m2 = -1.0f;
        break;
    case FilterType::notch:
        c.m0 = 1.0f; c.m1 = -k; c.m2 = 0.0f;
        break;
    }
    return c;
}

void Engine::prepare(unsigned rate, std::span<const WaveTables> waves) {
    rate_ = rate > 0u ? rate : 48000u;
    wave_count_ = std::min(waves.size(), max_wave_slots);
    for (std::size_t i = 0; i < wave_count_; ++i) waves_[i] = waves[i];
    user_wave_count_ = wave_count_ > 3u ? (wave_count_ - 3u) : 0u;
    recompile();
    smooth_output_gain_.snap(patch_.output_gain);
    smooth_cutoff_hz_.snap(patch_.filter.cutoff_hz);
    for (std::size_t i = 0; i < osc_count; ++i) smooth_osc_pan_[i].snap(patch_.osc[i].pan);
    reset();
}

void Engine::recompile() noexcept {
    compile_patch(patch_, compiled_);
    ++patch_version_;
    shared_lfo_memo_.fill({});
}

void Engine::set_patch(const Patch& patch) noexcept {
    const bool mode_or_voices_changed =
        (patch.play_mode != patch_.play_mode) || (patch.voices != patch_.voices);
    patch_ = patch;
    recompile();
    smooth_output_gain_.snap(patch_.output_gain);
    smooth_cutoff_hz_.snap(patch_.filter.cutoff_hz);
    for (std::size_t i = 0; i < osc_count; ++i) smooth_osc_pan_[i].snap(patch_.osc[i].pan);
    patch_xfade_remaining_ = 0;
    if (mode_or_voices_changed) {
        const auto actions = allocator_.configure(patch_.play_mode, patch_.voices);
        apply_actions(actions, 0, 120000, control_tick_frames);
    }
}

void Engine::set_patch_live(const Patch& next, std::uint32_t ramp_frames) noexcept {
    if (active_count_ == 0u) {
        set_patch(next);
        return;
    }

    const Patch prev = patch_;
    const bool mode_or_voices_changed =
        (next.play_mode != prev.play_mode) || (next.voices != prev.voices);

    bool discrete_changed = (next.filter.type != prev.filter.type);
    for (std::size_t i = 0; i < osc_count; ++i) {
        if (next.osc[i].on != prev.osc[i].on || next.osc[i].wave != prev.osc[i].wave)
            discrete_changed = true;
    }

    if (discrete_changed) {
        xfade_old_patch_ = prev;
        xfade_old_compiled_ = compiled_;
        patch_xfade_remaining_ = patch_xfade_frames;
        for (std::size_t k = 0; k < active_count_; ++k) {
            Voice& v = voices_[active_list_[k]];
            v.xfade_svf1_l = v.svf1_l;
            v.xfade_svf1_r = v.svf1_r;
            v.xfade_svf2_l = v.svf2_l;
            v.xfade_svf2_r = v.svf2_r;
            if (next.filter.type != prev.filter.type) {
                v.svf1_l = {};
                v.svf1_r = {};
                v.svf2_l = {};
                v.svf2_r = {};
                v.filter_initialized = false;
            }
        }
    }

    const std::uint32_t smooth = ramp_frames > 0u ? ramp_frames : std::max<std::uint32_t>(
        16u, static_cast<std::uint32_t>(std::llround(0.005 * static_cast<double>(rate_))));
    if (next.output_gain != prev.output_gain) smooth_output_gain_.ramp_to(next.output_gain, smooth);
    if (next.filter.cutoff_hz != prev.filter.cutoff_hz) smooth_cutoff_hz_.ramp_to(next.filter.cutoff_hz, smooth);
    for (std::size_t i = 0; i < osc_count; ++i) {
        if (next.osc[i].pan != prev.osc[i].pan) smooth_osc_pan_[i].ramp_to(next.osc[i].pan, smooth);
    }

    patch_ = next;
    recompile();

    if (mode_or_voices_changed) {
        const auto actions = allocator_.configure(patch_.play_mode, patch_.voices);
        apply_actions(actions, expected_next_frame_, 120000, control_tick_frames);
    }
}

void Engine::reset() noexcept {
    allocator_.reset();
    allocator_.configure(patch_.play_mode, patch_.voices);
    for (auto& v : voices_) v = Voice{};
    active_count_ = 0;
    last_mono_pitch_st_ = 60.0f;
    has_last_mono_pitch_ = false;
    shared_lfo_[0].reset_shared(0u);
    shared_lfo_[1].reset_shared(1u);
    shared_lfo_rate_mod_.fill(0.0f);
    shared_lfo_anchored_ = false;
    expected_next_frame_ = 0;
    patch_xfade_remaining_ = 0;
    smooth_output_gain_.snap(patch_.output_gain);
    smooth_cutoff_hz_.snap(patch_.filter.cutoff_hz);
    for (std::size_t i = 0; i < osc_count; ++i) smooth_osc_pan_[i].snap(patch_.osc[i].pan);
    reset_controls();
}

void Engine::compile_patch(const Patch& src, CompiledPatch& cp) const noexcept {
    cp = CompiledPatch{};
    cp.all_sources_mono = true;

    int order_n = 0;
    for (int idx = static_cast<int>(osc_count) - 1; idx >= 0; --idx) {
        const auto u_idx = static_cast<std::size_t>(idx);
        const OscPatch& op = src.osc[u_idx];
        CompiledOsc& co = cp.osc[u_idx];
        co.enabled = op.on;
        if (!op.on) continue;

        cp.osc_order[static_cast<std::size_t>(order_n++)] = idx;
        co.wave = op.wave;
        co.unison = std::clamp(op.unison, 1, static_cast<int>(max_unison_copies));
        co.unison_norm = 1.0f / std::sqrt(static_cast<float>(co.unison));
        co.is_mono = true;

        for (int c = 0; c < co.unison; ++c) {
            const float pos = co.unison == 1
                ? 0.0f
                : (-1.0f + 2.0f * static_cast<float>(c) / static_cast<float>(co.unison - 1));
            co.copy_pos[static_cast<std::size_t>(c)] = pos;
            const float det_ct = pos * (op.detune * 0.5f);
            co.base_detune_ct[static_cast<std::size_t>(c)] = det_ct;
            co.base_detune_ratio[static_cast<std::size_t>(c)] = std::exp2(det_ct * (1.0f / 1200.0f));
            const float copy_pan = std::clamp(op.pan + pos * op.spread, -1.0f, 1.0f);
            float gl = 0.0f, gr = 0.0f;
            constant_power_pan(copy_pan, gl, gr);
            co.base_pan_l[static_cast<std::size_t>(c)] = gl;
            co.base_pan_r[static_cast<std::size_t>(c)] = gr;
            co.base_gain_l[static_cast<std::size_t>(c)] = op.level * co.unison_norm * gl;
            co.base_gain_r[static_cast<std::size_t>(c)] = op.level * co.unison_norm * gr;
            if (std::abs(gl - gr) > 1e-6f) co.is_mono = false;
        }
        if (!co.is_mono) cp.all_sources_mono = false;
    }
    cp.active_osc_count = order_n;

    cp.has_sub = src.sub.level > 0.0f;
    cp.sub_direct = src.sub.direct;
    cp.has_noise = src.noise.level > 0.0f;
    cp.noise_lp_coeff = noise_color_coeff(src.noise.color, rate_);
    cp.has_drive = src.filter.drive_db > 0.0f;
    cp.drive_gain = cp.has_drive ? std::pow(10.0f, src.filter.drive_db / 20.0f) : 1.0f;
    cp.filter_type = src.filter.type;
    cp.filter_q = resonance_to_q(src.filter.resonance);
    cp.hz_to_phase_inc = 4294967296.0 / static_cast<double>(rate_ > 0u ? rate_ : 48000u);
    cp.has_pm = (src.pm_3_2 > 0.0f || src.pm_3_1 > 0.0f || src.pm_2_1 > 0.0f);

    cp.route_count = 0;
    for (const auto& slot : src.mod) {
        if (slot.source == ModSource::off || slot.amount == 0.0f) continue;
        cp.routes[cp.route_count++] = CompiledRoute{slot.source, slot.target, slot.amount};
        switch (slot.target) {
        case ModTarget::osc1_level: cp.has_osc_level_mod[0] = true; break;
        case ModTarget::osc2_level: cp.has_osc_level_mod[1] = true; break;
        case ModTarget::osc3_level: cp.has_osc_level_mod[2] = true; break;
        case ModTarget::osc1_shape: cp.has_osc_shape_mod[0] = true; break;
        case ModTarget::osc2_shape: cp.has_osc_shape_mod[1] = true; break;
        case ModTarget::osc3_shape: cp.has_osc_shape_mod[2] = true; break;
        case ModTarget::all_detune: cp.has_detune_mod = true; break;
        case ModTarget::pm_3_2:
        case ModTarget::pm_3_1:
        case ModTarget::pm_2_1: cp.has_pm = true; break;
        case ModTarget::filter_resonance: cp.has_res_mod = true; break;
        case ModTarget::pan: cp.has_pan_mod = true; break;
        case ModTarget::amplitude: cp.has_amp_mod = true; break;
        case ModTarget::lfo1_rate: cp.has_lfo_rate_mod[0] = true; break;
        case ModTarget::lfo2_rate: cp.has_lfo_rate_mod[1] = true; break;
        default: break;
        }
    }
}

void Engine::rebuild_active_list() noexcept {
    active_count_ = 0;
    for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
        if (voices_[i].active) active_list_[active_count_++] = i;
    }
}

void Engine::begin_glide(Voice& v, unsigned next_pitch, bool glide) noexcept {
    v.target_pitch_st = static_cast<float>(next_pitch);
    const std::uint64_t glide_frames =
        (glide && patch_.glide_ms > 0.0f)
            ? static_cast<std::uint64_t>(std::llround(static_cast<double>(patch_.glide_ms) *
                                                      static_cast<double>(rate_) / 1000.0))
            : 0ull;
    if (glide_frames > 0u) {
        v.glide_start_st = v.current_pitch_st;
        v.glide_total_frames = glide_frames;
        v.glide_elapsed_frames = 0;
    } else {
        v.glide_start_st = v.target_pitch_st;
        v.current_pitch_st = v.target_pitch_st;
        v.glide_total_frames = 0;
        v.glide_elapsed_frames = 0;
    }
    last_mono_pitch_st_ = v.target_pitch_st;
    has_last_mono_pitch_ = true;
}

void Engine::advance_voice_glide(Voice& v, std::uint64_t frames) noexcept {
    if (v.glide_total_frames == 0u) return;
    v.glide_elapsed_frames += frames;
    if (v.glide_elapsed_frames >= v.glide_total_frames) {
        v.current_pitch_st = v.target_pitch_st;
        v.glide_total_frames = 0;
        v.glide_elapsed_frames = 0;
    } else {
        const float u = static_cast<float>(v.glide_elapsed_frames) / static_cast<float>(v.glide_total_frames);
        v.current_pitch_st = v.glide_start_st + (v.target_pitch_st - v.glide_start_st) * u;
    }
}

void Engine::start_voice(std::uint32_t slot, unsigned pitch, unsigned velocity,
                         std::uint64_t abs_frame, bool glide) noexcept {
    Voice& v = voices_[slot];
    v = Voice{};
    v.active = true;
    v.fading = false;
    v.pitch = pitch;
    v.velocity = velocity;
    const float s = patch_.amp_velocity;
    v.velocity_gain = 1.0f - s + s * (static_cast<float>(velocity) / 127.0f);
    v.note_random = SeededRandom::for_note(abs_frame, pitch, 1u).next_bipolar();

    v.current_pitch_st = (glide && has_last_mono_pitch_) ? last_mono_pitch_st_ : static_cast<float>(pitch);
    begin_glide(v, pitch, glide && has_last_mono_pitch_);

    for (std::size_t oi = 0; oi < osc_count; ++oi) {
        const OscPatch& op = patch_.osc[oi];
        const auto start_ph = static_cast<std::uint32_t>(std::llround(
            static_cast<double>(op.phase) * 4294967296.0));
        for (std::size_t c = 0; c < max_unison_copies; ++c) {
            if (op.free_phase) {
                v.osc_phase[oi][c] =
                    SeededRandom::for_note(abs_frame, pitch, 2u + oi * 16u + c).next_u32();
            } else {
                v.osc_phase[oi][c] = start_ph;
            }
        }
    }
    v.sub_phase = 0u;
    v.noise_rng = SeededRandom::for_note(abs_frame, pitch, 100u);
    v.noise_lp_state = 0.0f;

    v.amp_env.trigger(false, true);
    v.env2.trigger(false, false);
    v.env3.trigger(false, false);
    v.lfo[0].reset_per_note(abs_frame, pitch, 0u);
    v.lfo[1].reset_per_note(abs_frame, pitch, 1u);
    v.lfo_rate_mod.fill(0.0f);
    v.lfo_last_adv_age.fill(0u);
    v.filter_initialized = false;
    v.level_idx_initialized = false;
}

void Engine::apply_actions(const VoiceActionList& actions, std::uint64_t abs_frame,
                           unsigned milli_bpm, std::size_t frames_to_next_tick) noexcept {
    bool list_dirty = false;
    for (const auto& act : actions) {
        Voice& v = voices_[act.slot];
        switch (act.kind) {
        case VoiceActionKind::kill:
            v.active = false;
            v.fading = false;
            list_dirty = true;
            break;
        case VoiceActionKind::fade:
            if (v.active && !v.fading) {
                v.fading = true;
                v.fade_remaining = steal_fade_frames;
                v.fade_gain = 1.0f;
                v.fade_step = -1.0f / static_cast<float>(steal_fade_frames);
            }
            break;
        case VoiceActionKind::start:
            start_voice(act.slot, act.pitch, act.velocity, abs_frame, act.glide);
            compute_voice_control(v, abs_frame, frames_to_next_tick, milli_bpm, true);
            list_dirty = true;
            break;
        case VoiceActionKind::retrigger_mono:
            v.pitch = act.pitch;
            v.velocity = act.velocity;
            {
                const float s = patch_.amp_velocity;
                v.velocity_gain = 1.0f - s + s * (static_cast<float>(act.velocity) / 127.0f);
            }
            begin_glide(v, act.pitch, act.glide);
            v.amp_env.trigger(true, true);
            v.env2.trigger(true, false);
            v.env3.trigger(true, false);
            compute_voice_control(v, abs_frame, frames_to_next_tick, milli_bpm, false);
            break;
        case VoiceActionKind::change_pitch:
            v.pitch = act.pitch;
            v.velocity = act.velocity;
            begin_glide(v, act.pitch, act.glide);
            compute_voice_control(v, abs_frame, frames_to_next_tick, milli_bpm, false);
            break;
        case VoiceActionKind::release:
            if (v.active && !v.fading) {
                v.amp_env.release(patch_.amp, rate_);
                v.env2.release(patch_.env2, rate_);
                v.env3.release(patch_.env3, rate_);
                compute_voice_control(v, abs_frame, frames_to_next_tick, milli_bpm, false);
            }
            break;
        }
    }
    if (list_dirty) rebuild_active_list();
}

float Engine::shared_lfo_value(std::size_t index, std::uint64_t abs_frame) noexcept {
    SharedLfoMemo& memo = shared_lfo_memo_[index];
    if (!memo.valid || memo.frame != abs_frame) {
        const LfoPatch& lfo = patch_.lfo[index];
        const bool stateless = !compiled_.has_lfo_rate_mod[index] && !lfo.sync;
        memo = {true, abs_frame, stateless ? Lfo::evaluate_shared_stateless(abs_frame, 0, lfo, rate_, index)
                                           : shared_lfo_[index].value(lfo, rate_)};
    }
    return memo.value;
}

void Engine::compute_voice_control(Voice& v, std::uint64_t abs_frame, std::size_t span_frames,
                                   unsigned milli_bpm, bool snap_filter) noexcept {
    const std::size_t span = span_frames > 0u ? span_frames : control_tick_frames;
    const float inv_span = 1.0f / static_cast<float>(span);

    // Peek envelope values at the end of this tick window without mutating live envelopes.
    const float amp_start = v.amp_env.evaluate(patch_.amp, rate_);
    Envelope amp_peek = v.amp_env;
    const float amp_end = amp_peek.advance(span, patch_.amp, rate_);

    Envelope env2_peek = v.env2;
    const float env2_end = env2_peek.advance(span, patch_.env2, rate_);

    // Evaluate modulation matrix only when active routes exist.
    std::array<float, 20> mod{};
    if (compiled_.route_count > 0u) {
        Envelope env3_peek = v.env3;
        const float env3_end = env3_peek.advance(span, patch_.env3, rate_);

        // Update per-note LFOs deterministically using exact integer age_frames delta since last control update.
        std::array<float, lfo_count> lfo_val{};
        for (std::size_t li = 0; li < lfo_count; ++li) {
            const LfoPatch& lp = patch_.lfo[li];
            if (lp.scope == LfoScope::shared) {
                lfo_val[li] = shared_lfo_value(li, abs_frame);
            } else {
                const std::uint64_t delta = v.lfo[li].age_frames - v.lfo_last_adv_age[li];
                if (compiled_.has_lfo_rate_mod[li]) {
                    if (delta > 0u) {
                        const double hz = lfo_frequency_hz(lp, milli_bpm, v.lfo_rate_mod[li]);
                        v.lfo[li].cycles += (static_cast<double>(delta) / static_cast<double>(rate_)) * hz;
                        v.lfo_last_adv_age[li] = v.lfo[li].age_frames;
                    }
                } else {
                    const double hz = lfo_frequency_hz(lp, milli_bpm, 0.0f);
                    v.lfo[li].cycles = (static_cast<double>(v.lfo[li].age_frames) / static_cast<double>(rate_)) * hz;
                    v.lfo_last_adv_age[li] = v.lfo[li].age_frames;
                }
                lfo_val[li] = v.lfo[li].value(lp, rate_);
            }
        }

        const std::array<float, 10> src{
            0.0f,                                        // Off
            env2_end,                                    // Env 2 [0, 1]
            env3_end,                                    // Env 3 [0, 1]
            lfo_val[0],                                  // LFO 1 [-1, 1]
            lfo_val[1],                                  // LFO 2 [-1, 1]
            static_cast<float>(v.velocity) / 127.0f,     // Velocity [0, 1]
            (v.current_pitch_st - 60.0f) / 60.0f,        // Key = (pitch - 60) / 60
            v.note_random,                               // Random [-1, 1]
            ctrl_mod_wheel_.value(),                     // Mod Wheel [0, 1]
            ctrl_pressure_.value(),                      // Pressure [0, 1]
        };

        for (std::size_t r = 0; r < compiled_.route_count; ++r) {
            const auto& route = compiled_.routes[r];
            mod[static_cast<std::size_t>(route.target)] += src[static_cast<std::size_t>(route.source)] * route.amount;
        }

        v.lfo_rate_mod[0] = std::clamp(mod[static_cast<std::size_t>(ModTarget::lfo1_rate)] * 4.0f, -4.0f, 4.0f);
        v.lfo_rate_mod[1] = std::clamp(mod[static_cast<std::size_t>(ModTarget::lfo2_rate)] * 4.0f, -4.0f, 4.0f);
        shared_lfo_rate_mod_[0] = v.lfo_rate_mod[0];
        shared_lfo_rate_mod_[1] = v.lfo_rate_mod[1];
    }

    const float all_pitch_mod = std::clamp(mod[static_cast<std::size_t>(ModTarget::all_pitch)] * 24.0f, -24.0f, 24.0f);
    const float bend_st = ctrl_bend_.value() * static_cast<float>(patch_.bend_range);
    const float base_pitch_st = v.current_pitch_st + patch_.tune_ct * 0.01f + bend_st + all_pitch_mod;

    const auto pitch_hz = [&v](std::size_t source, float note) {
        auto& memo = v.memo.pitch[source];
        if (memo.note != note) memo = {note, midi_note_to_hz(note)};
        return memo.hz;
    };
    const auto table_level = [&v](std::size_t source, double hz) {
        auto& memo = v.memo.level[source];
        if (memo.hz != hz) memo = {hz, choose_table_level(hz)};
        return memo.index;
    };

    ControlFrame& cf = v.ctrl;
    const bool any_pan_smoothing =
        smooth_osc_pan_[0].active() || smooth_osc_pan_[1].active() || smooth_osc_pan_[2].active();
    cf.mono_voice = compiled_.all_sources_mono && !any_pan_smoothing;

    // Phase modulation depths (cycles peak in [0, 2])
    cf.pm_3_2 = std::clamp(patch_.pm_3_2 + mod[static_cast<std::size_t>(ModTarget::pm_3_2)] * 2.0f, 0.0f, 2.0f);
    cf.pm_3_1 = std::clamp(patch_.pm_3_1 + mod[static_cast<std::size_t>(ModTarget::pm_3_1)] * 2.0f, 0.0f, 2.0f);
    cf.pm_2_1 = std::clamp(patch_.pm_2_1 + mod[static_cast<std::size_t>(ModTarget::pm_2_1)] * 2.0f, 0.0f, 2.0f);

    // Oscillators in order 3, 2, 1 so modulator max_hz is known for carrier PM table level selection.
    const double hz_to_inc = compiled_.hz_to_phase_inc;
    std::array<float, osc_count> osc_max_hz{};
    const float detune_mod_ct = mod[static_cast<std::size_t>(ModTarget::all_detune)] * 100.0f;

    for (int k = 0; k < compiled_.active_osc_count; ++k) {
        const auto oi = static_cast<std::size_t>(compiled_.osc_order[static_cast<std::size_t>(k)]);
        const OscPatch& op = patch_.osc[oi];
        const CompiledOsc& co = compiled_.osc[oi];

        const float osc_pitch_mod = std::clamp(
            mod[static_cast<std::size_t>(ModTarget::osc1_pitch) + oi] * 24.0f, -24.0f, 24.0f);
        const float osc_center_hz = pitch_hz(oi,
            base_pitch_st + static_cast<float>(op.coarse) + op.fine * 0.01f + osc_pitch_mod);

        const bool use_mod_detune = compiled_.has_detune_mod && co.unison > 1 && detune_mod_ct != 0.0f;
        const float eff_detune_ct = use_mod_detune ? std::clamp(op.detune + detune_mod_ct, 0.0f, 100.0f) : op.detune;

        const float level_mod = mod[static_cast<std::size_t>(ModTarget::osc1_level) + oi];
        const bool use_mod_level = compiled_.has_osc_level_mod[oi] && level_mod != 0.0f;
        const float eff_level = use_mod_level ? std::clamp(op.level + level_mod, 0.0f, 1.0f) : op.level;
        const bool use_smooth_pan = smooth_osc_pan_[oi].active();

        auto& copies = v.memo.copies[oi];
        const bool plain = !use_mod_detune && !use_mod_level && !use_smooth_pan;
        const bool same = plain && copies.patch == patch_version_ && copies.centre_hz == osc_center_hz;
        float max_hz = same ? copies.max_hz : 20.0f;
        for (int c = 0; c < (same ? 0 : co.unison); ++c) {
            const auto uc = static_cast<std::size_t>(c);
            const float ratio = use_mod_detune
                ? std::exp2(co.copy_pos[uc] * eff_detune_ct * (0.5f / 1200.0f))
                : co.base_detune_ratio[uc];
            const float hz = osc_center_hz * ratio;
            cf.osc_inc[oi][uc] = static_cast<std::uint32_t>(static_cast<std::int64_t>(
                static_cast<double>(hz) * hz_to_inc + 0.5));
            if (use_smooth_pan) {
                const float copy_pan = std::clamp(smooth_osc_pan_[oi].value() + co.copy_pos[uc] * op.spread, -1.0f, 1.0f);
                float pl = 0.0f, pr = 0.0f;
                constant_power_pan(copy_pan, pl, pr);
                cf.osc_gain_l[oi][uc] = eff_level * co.unison_norm * pl;
                cf.osc_gain_r[oi][uc] = eff_level * co.unison_norm * pr;
            } else if (use_mod_level) {
                cf.osc_gain_l[oi][uc] = eff_level * co.unison_norm * co.base_pan_l[uc];
                cf.osc_gain_r[oi][uc] = eff_level * co.unison_norm * co.base_pan_r[uc];
            } else {
                cf.osc_gain_l[oi][uc] = co.base_gain_l[uc];
                cf.osc_gain_r[oi][uc] = co.base_gain_r[uc];
            }
            if (hz > max_hz) max_hz = hz;
        }
        copies = {plain ? patch_version_ : 0u, osc_center_hz, max_hz};
        osc_max_hz[oi] = max_hz;

        // Include phase modulation bandwidth in table level selection (section 6.1).
        double effective_hz = static_cast<double>(max_hz);
        if (oi == 1u && cf.pm_3_2 > 0.0f && compiled_.osc[2].enabled) {
            effective_hz = pm_effective_hz(effective_hz, static_cast<double>(cf.pm_3_2),
                                           static_cast<double>(osc_max_hz[2]));
        } else if (oi == 0u) {
            if (cf.pm_2_1 > 0.0f && compiled_.osc[1].enabled)
                effective_hz += 2.0 * std::numbers::pi * static_cast<double>(cf.pm_2_1) * static_cast<double>(osc_max_hz[1]);
            if (cf.pm_3_1 > 0.0f && compiled_.osc[2].enabled)
                effective_hz += 2.0 * std::numbers::pi * static_cast<double>(cf.pm_3_1) * static_cast<double>(osc_max_hz[2]);
        }

        const std::uint32_t new_lvl = table_level(oi, effective_hz);
        cf.osc_level_idx[oi] = new_lvl;
        if (!v.level_idx_initialized) {
            v.prev_osc_level_idx[oi] = new_lvl;
            v.osc_level_xfade[oi] = false;
        } else if (new_lvl != v.prev_osc_level_idx[oi]) {
            v.osc_level_xfade[oi] = true;
            v.osc_level_xfade_pos[oi] = 0;
            v.osc_level_xfade_len[oi] = static_cast<std::uint32_t>(span);
        }

        const float shape_mod = mod[static_cast<std::size_t>(ModTarget::osc1_shape) + oi];
        const float eff_width = std::clamp(op.width + shape_mod * 0.98f, 0.01f, 0.99f);
        const float eff_pos = std::clamp(op.position + shape_mod, 0.0f, 1.0f);
        cf.osc_width_off[oi] = static_cast<std::uint32_t>(static_cast<std::int64_t>(
            static_cast<double>(eff_width) * 4294967296.0 + 0.5));
        cf.osc_position[oi] = eff_pos;
    }
    v.level_idx_initialized = true;

    // Sub oscillator
    if (compiled_.has_sub) {
        const float sub_hz = pitch_hz(osc_count, base_pitch_st + static_cast<float>(patch_.sub.octave * 12));
        cf.sub_inc = static_cast<std::uint32_t>(static_cast<std::int64_t>(
            static_cast<double>(sub_hz) * hz_to_inc + 0.5));
        cf.sub_level_idx = table_level(osc_count, static_cast<double>(sub_hz));
        cf.sub_gain = patch_.sub.level * inv_sqrt2;
    } else {
        cf.sub_gain = 0.0f;
    }

    // Noise
    cf.noise_gain = compiled_.has_noise ? (patch_.noise.level * inv_sqrt2) : 0.0f;
    cf.noise_lp_coeff = compiled_.noise_lp_coeff;

    // Filter: key tracking around C4 (MIDI 60) + filter envelope + matrix cutoff mod in semitones
    if (compiled_.filter_type != FilterType::off) {
        const float key_st = patch_.filter.key_track * (v.current_pitch_st - 60.0f);
        const float env_st = patch_.filter.env_st * env2_end;
        const float mod_st = std::clamp(mod[static_cast<std::size_t>(ModTarget::filter_cutoff)] * 60.0f, -60.0f, 60.0f);
        const float base_fc = smooth_cutoff_hz_.value();
        const float fc = base_fc * std::exp2((key_st + env_st + mod_st) * (1.0f / 12.0f));
        const float res_mod = mod[static_cast<std::size_t>(ModTarget::filter_resonance)];
        const float q = (compiled_.has_res_mod && res_mod != 0.0f)
            ? resonance_to_q(std::clamp(patch_.filter.resonance + res_mod, 0.0f, 1.0f))
            : compiled_.filter_q;

        auto& last = v.memo.filter;
        if (last.patch != patch_version_ || last.cutoff_hz != fc || last.q != q) {
            if (compiled_.filter_type == FilterType::low_24) {
                cf.svf1_target = compute_svf_coeffs(FilterType::low_12, fc, 0.54f, rate_);
                cf.svf2_target = compute_svf_coeffs(FilterType::low_12, fc, q, rate_);
            } else {
                cf.svf1_target = compute_svf_coeffs(compiled_.filter_type, fc, q, rate_);
            }
            last = {patch_version_, fc, q};
        }

        if (snap_filter || !v.filter_initialized) {
            const float env2_start = v.env2.evaluate(patch_.env2, rate_);
            const float fc_start = base_fc * std::exp2((key_st + patch_.filter.env_st * env2_start + mod_st) * (1.0f / 12.0f));
            if (compiled_.filter_type == FilterType::low_24) {
                v.svf1_cur = compute_svf_coeffs(FilterType::low_12, fc_start, 0.54f, rate_);
                v.svf2_cur = compute_svf_coeffs(FilterType::low_12, fc_start, q, rate_);
            } else {
                v.svf1_cur = compute_svf_coeffs(compiled_.filter_type, fc_start, q, rate_);
            }
            v.filter_initialized = true;
        }
        v.svf1_step.a1 = (cf.svf1_target.a1 - v.svf1_cur.a1) * inv_span;
        v.svf1_step.a2 = (cf.svf1_target.a2 - v.svf1_cur.a2) * inv_span;
        v.svf1_step.a3 = (cf.svf1_target.a3 - v.svf1_cur.a3) * inv_span;
        v.svf1_step.m0 = (cf.svf1_target.m0 - v.svf1_cur.m0) * inv_span;
        v.svf1_step.m1 = (cf.svf1_target.m1 - v.svf1_cur.m1) * inv_span;
        v.svf1_step.m2 = (cf.svf1_target.m2 - v.svf1_cur.m2) * inv_span;

        if (compiled_.filter_type == FilterType::low_24) {
            v.svf2_step.a1 = (cf.svf2_target.a1 - v.svf2_cur.a1) * inv_span;
            v.svf2_step.a2 = (cf.svf2_target.a2 - v.svf2_cur.a2) * inv_span;
            v.svf2_step.a3 = (cf.svf2_target.a3 - v.svf2_cur.a3) * inv_span;
        }
    }

    // Amplitude ramp (envelope * velocity * master output_gain * CC7 * CC11 * amp matrix mod)
    const float amp_mod = compiled_.has_amp_mod
        ? std::clamp(1.0f + mod[static_cast<std::size_t>(ModTarget::amplitude)], 0.0f, 2.0f)
        : 1.0f;
    const float ctrl_gain_start = ctrl_volume_.value() * ctrl_expression_.value();
    const float ctrl_gain_end = ctrl_volume_.value_after(static_cast<std::uint32_t>(span)) *
                                ctrl_expression_.value_after(static_cast<std::uint32_t>(span));
    const float gain_start = smooth_output_gain_.value() * ctrl_gain_start;
    const float gain_end = smooth_output_gain_.value_after(static_cast<std::uint32_t>(span)) * ctrl_gain_end;

    const float a0 = (snap_filter ? (amp_start * v.velocity_gain * gain_start * amp_mod) : v.amp_cur);
    const float a1 = amp_end * v.velocity_gain * gain_end * amp_mod;
    v.amp_cur = a0;
    v.amp_step = (a1 - a0) * inv_span;

    // Voice-level pan modulation
    if (compiled_.has_pan_mod) {
        const float p_mod = std::clamp(mod[static_cast<std::size_t>(ModTarget::pan)], -1.0f, 1.0f);
        float pl = 0.0f, pr = 0.0f;
        constant_power_pan(p_mod, pl, pr);
        cf.pan_l_target = pl * sqrt2;
        cf.pan_r_target = pr * sqrt2;
        if (snap_filter) {
            v.pan_l_cur = cf.pan_l_target;
            v.pan_r_cur = cf.pan_r_target;
        }
        v.pan_l_step = (cf.pan_l_target - v.pan_l_cur) * inv_span;
        v.pan_r_step = (cf.pan_r_target - v.pan_r_cur) * inv_span;
    } else {
        v.pan_l_cur = 1.0f;
        v.pan_l_step = 0.0f;
        v.pan_r_cur = 1.0f;
        v.pan_r_step = 0.0f;
    }
}

void Engine::render_oscillator(const CompiledOsc& co, WaveShape wave, std::uint32_t lvl,
                               std::uint32_t* phases, const std::uint32_t* incs,
                               const float* gl, const float* gr, std::uint32_t width_off, float position,
                               const std::uint32_t* pm_offsets, float* out_l, float* out_r, float* out_mono,
                               std::size_t n) const noexcept {
    switch (wave) {
    case WaveShape::sine:
        if (pm_offsets)
            kernels::osc_one_tap_pm_add(waves_[0].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                        pm_offsets, out_l, out_r, out_mono, n);
        else
            kernels::osc_one_tap_add(waves_[0].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                     out_l, out_r, out_mono, n);
        break;
    case WaveShape::triangle:
        if (pm_offsets)
            kernels::osc_one_tap_pm_add(waves_[1].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                        pm_offsets, out_l, out_r, out_mono, n);
        else
            kernels::osc_one_tap_add(waves_[1].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                     out_l, out_r, out_mono, n);
        break;
    case WaveShape::saw:
        if (pm_offsets)
            kernels::osc_one_tap_pm_add(waves_[2].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                        pm_offsets, out_l, out_r, out_mono, n);
        else
            kernels::osc_one_tap_add(waves_[2].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                     out_l, out_r, out_mono, n);
        break;
    case WaveShape::pulse:
        if (pm_offsets)
            kernels::osc_pulse_pm_add(waves_[2].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                      width_off, pm_offsets, out_l, out_r, out_mono, n);
        else
            kernels::osc_pulse_add(waves_[2].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                   width_off, out_l, out_r, out_mono, n);
        break;
    case WaveShape::user:
        if (user_wave_count_ >= 2u) {
            const float scaled = position * static_cast<float>(user_wave_count_ - 1u);
            const auto idx_a = std::min<std::size_t>(static_cast<std::size_t>(scaled), user_wave_count_ - 2u);
            const float blend = scaled - static_cast<float>(idx_a);
            if (pm_offsets)
                kernels::osc_morph_pm_add(waves_[3u + idx_a].levels[lvl], waves_[4u + idx_a].levels[lvl], blend,
                                          phases, incs, gl, gr, co.unison, co.unison_norm,
                                          pm_offsets, out_l, out_r, out_mono, n);
            else
                kernels::osc_morph_add(waves_[3u + idx_a].levels[lvl], waves_[4u + idx_a].levels[lvl], blend,
                                       phases, incs, gl, gr, co.unison, co.unison_norm,
                                       out_l, out_r, out_mono, n);
        } else if (user_wave_count_ == 1u) {
            if (pm_offsets)
                kernels::osc_one_tap_pm_add(waves_[3].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                            pm_offsets, out_l, out_r, out_mono, n);
            else
                kernels::osc_one_tap_add(waves_[3].levels[lvl], phases, incs, gl, gr, co.unison, co.unison_norm,
                                         out_l, out_r, out_mono, n);
        }
        break;
    }
}

void Engine::render_sources(Voice& v, const Patch& p, const CompiledPatch& cp, bool advance_voice_state,
                            float* buf_l, float* buf_r, float* sub_direct_buf, std::size_t n) noexcept {
    for (std::size_t i = 0; i < n; ++i) { buf_l[i] = 0.0f; buf_r[i] = 0.0f; }

    const ControlFrame& cf = v.ctrl;
    // Zeroed because oscillator 1 sums both, also when only one modulates it: 0 times stale NaN bits is NaN.
    alignas(32) std::array<float, control_tick_frames> osc3_mono{};
    alignas(32) std::array<float, control_tick_frames> osc2_mono{};
    alignas(32) std::array<std::uint32_t, control_tick_frames> pm_offsets{};
    constexpr double cycles_to_u32 = 4294967296.0;

    const bool need_osc3_mono = cp.has_pm && (cf.pm_3_2 > 0.0f || cf.pm_3_1 > 0.0f) && cp.osc[2].enabled;
    const bool need_osc2_mono = cp.has_pm && (cf.pm_2_1 > 0.0f) && cp.osc[1].enabled;

    for (int k = 0; k < cp.active_osc_count; ++k) {
        const auto oi = static_cast<std::size_t>(cp.osc_order[static_cast<std::size_t>(k)]);
        const CompiledOsc& co = cp.osc[oi];

        float* mono_dst = nullptr;
        if (oi == 2u && need_osc3_mono) {
            for (std::size_t i = 0; i < n; ++i) osc3_mono[i] = 0.0f;
            mono_dst = osc3_mono.data();
        } else if (oi == 1u && need_osc2_mono) {
            for (std::size_t i = 0; i < n; ++i) osc2_mono[i] = 0.0f;
            mono_dst = osc2_mono.data();
        }

        const std::uint32_t* pm_src = nullptr;
        if (oi == 1u && cf.pm_3_2 > 0.0f && cp.osc[2].enabled) {
            const double scale = static_cast<double>(cf.pm_3_2) * cycles_to_u32;
            for (std::size_t i = 0; i < n; ++i)
                pm_offsets[i] = static_cast<std::uint32_t>(static_cast<std::int64_t>(
                    static_cast<double>(osc3_mono[i]) * scale));
            pm_src = pm_offsets.data();
        } else if (oi == 0u && ((cf.pm_3_1 > 0.0f && cp.osc[2].enabled) || (cf.pm_2_1 > 0.0f && cp.osc[1].enabled))) {
            const double s31 = cp.osc[2].enabled ? (static_cast<double>(cf.pm_3_1) * cycles_to_u32) : 0.0;
            const double s21 = cp.osc[1].enabled ? (static_cast<double>(cf.pm_2_1) * cycles_to_u32) : 0.0;
            for (std::size_t i = 0; i < n; ++i)
                pm_offsets[i] = static_cast<std::uint32_t>(static_cast<std::int64_t>(
                    static_cast<double>(osc3_mono[i]) * s31 + static_cast<double>(osc2_mono[i]) * s21));
            pm_src = pm_offsets.data();
        }

        std::array<std::uint32_t, max_unison_copies> phases_copy;
        std::uint32_t* phase_ptr = v.osc_phase[oi].data();
        if (!advance_voice_state) {
            phases_copy = v.osc_phase[oi];
            phase_ptr = phases_copy.data();
        }

        // Crossfade over one control tick when the band-limited table level changes (section 6.1).
        if (advance_voice_state && v.osc_level_xfade[oi]) {
            alignas(32) std::array<float, control_tick_frames> old_l{}, old_r{}, old_m{};
            alignas(32) std::array<float, control_tick_frames> new_l{}, new_r{}, new_m{};
            auto old_phases = v.osc_phase[oi];
            render_oscillator(co, co.wave, v.prev_osc_level_idx[oi], old_phases.data(), cf.osc_inc[oi].data(),
                              cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), cf.osc_width_off[oi], cf.osc_position[oi],
                              pm_src, old_l.data(), old_r.data(), mono_dst ? old_m.data() : nullptr, n);
            render_oscillator(co, co.wave, cf.osc_level_idx[oi], phase_ptr, cf.osc_inc[oi].data(),
                              cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), cf.osc_width_off[oi], cf.osc_position[oi],
                              pm_src, new_l.data(), new_r.data(), mono_dst ? new_m.data() : nullptr, n);
            const float inv_len = 1.0f / static_cast<float>(std::max<std::uint32_t>(1u, v.osc_level_xfade_len[oi]));
            for (std::size_t i = 0; i < n; ++i) {
                const float alpha = std::min(1.0f, static_cast<float>(v.osc_level_xfade_pos[oi] + i) * inv_len);
                const float inv_a = 1.0f - alpha;
                buf_l[i] += old_l[i] * inv_a + new_l[i] * alpha;
                buf_r[i] += old_r[i] * inv_a + new_r[i] * alpha;
                if (mono_dst) mono_dst[i] += old_m[i] * inv_a + new_m[i] * alpha;
            }
            v.osc_level_xfade_pos[oi] += static_cast<std::uint32_t>(n);
            if (v.osc_level_xfade_pos[oi] >= v.osc_level_xfade_len[oi]) {
                v.prev_osc_level_idx[oi] = cf.osc_level_idx[oi];
                v.osc_level_xfade[oi] = false;
            }
        } else {
            render_oscillator(co, co.wave, cf.osc_level_idx[oi], phase_ptr, cf.osc_inc[oi].data(),
                              cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), cf.osc_width_off[oi], cf.osc_position[oi],
                              pm_src, buf_l, buf_r, mono_dst, n);
        }
    }

    // Sub oscillator
    if (cp.has_sub) {
        std::uint32_t ph = v.sub_phase;
        const std::uint32_t inc = cf.sub_inc;
        const float g = cf.sub_gain;
        const TableLevel& tbl =
            p.sub.wave == SubWave::sine ? waves_[0].levels[cf.sub_level_idx] : waves_[2].levels[cf.sub_level_idx];
        const bool is_square = p.sub.wave == SubWave::square;
        if (cp.sub_direct) {
            if (is_square) {
                for (std::size_t i = 0; i < n; ++i) { sub_direct_buf[i] = read_pulse(tbl, ph, 0x80000000u) * g; ph += inc; }
            } else {
                for (std::size_t i = 0; i < n; ++i) { sub_direct_buf[i] = read_table(tbl, ph) * g; ph += inc; }
            }
        } else {
            if (is_square) {
                for (std::size_t i = 0; i < n; ++i) {
                    const float s = read_pulse(tbl, ph, 0x80000000u) * g;
                    buf_l[i] += s; buf_r[i] += s; ph += inc;
                }
            } else {
                for (std::size_t i = 0; i < n; ++i) {
                    const float s = read_table(tbl, ph) * g;
                    buf_l[i] += s; buf_r[i] += s; ph += inc;
                }
            }
        }
        if (advance_voice_state) v.sub_phase = ph;
    }

    // Mono centered noise
    if (cp.has_noise) {
        const float g = cf.noise_gain;
        const float a = cf.noise_lp_coeff;
        SeededRandom rng = v.noise_rng;
        float lp = v.noise_lp_state;
        if (a >= 1.0f) {
            for (std::size_t i = 0; i < n; ++i) {
                const float s = rng.next_bipolar() * g;
                buf_l[i] += s; buf_r[i] += s;
            }
        } else {
            for (std::size_t i = 0; i < n; ++i) {
                const float w = rng.next_bipolar();
                lp += a * (w - lp);
                const float s = lp * g;
                buf_l[i] += s; buf_r[i] += s;
            }
        }
        if (advance_voice_state) {
            v.noise_rng = rng;
            v.noise_lp_state = lp;
        }
    }

}

void Engine::filter_voice(Voice& v, const Patch& p, const CompiledPatch& cp,
                          kernels::SvfState& svf1_l, kernels::SvfState& svf1_r,
                          kernels::SvfState& svf2_l, kernels::SvfState& svf2_r,
                          bool advance_voice_state, float* buf_l, float* buf_r, std::size_t n) noexcept {
    const bool use_mono = v.ctrl.mono_voice && cp.all_sources_mono;
    if (advance_voice_state) {
        if (use_mono) {
            if (cp.has_drive) kernels::apply_drive_channel(buf_l, n, cp.drive_gain);
            if (cp.filter_type == FilterType::low_24) {
                kernels::svf_low24_channel(buf_l, n, svf1_l, svf2_l,
                                           v.svf1_cur, v.svf1_step, v.svf2_cur, v.svf2_step);
            } else if (cp.filter_type != FilterType::off) {
                kernels::svf_12_channel(buf_l, n, svf1_l, v.svf1_cur, v.svf1_step);
            }
            for (std::size_t i = 0; i < n; ++i) buf_r[i] = buf_l[i];
        } else {
            if (cp.has_drive) {
                kernels::apply_drive_channel(buf_l, n, cp.drive_gain);
                kernels::apply_drive_channel(buf_r, n, cp.drive_gain);
            }
            if (cp.filter_type == FilterType::low_24) {
                kernels::svf_low24_stereo(buf_l, buf_r, n, svf1_l, svf2_l, svf1_r, svf2_r,
                                          v.svf1_cur, v.svf1_step, v.svf2_cur, v.svf2_step);
            } else if (cp.filter_type != FilterType::off) {
                kernels::svf_12_stereo(buf_l, buf_r, n, svf1_l, svf1_r, v.svf1_cur, v.svf1_step);
            }
        }
    } else {
        // Shadow path during 64-frame discrete crossfade: use old patch filter coefficients cleanly.
        const kernels::SvfCoeffs zero_step{};
        if (cp.has_drive) {
            kernels::apply_drive_channel(buf_l, n, cp.drive_gain);
            kernels::apply_drive_channel(buf_r, n, cp.drive_gain);
        }
        if (cp.filter_type == FilterType::low_24) {
            auto c1 = compute_svf_coeffs(FilterType::low_12, p.filter.cutoff_hz, 0.54f, rate_);
            auto c2 = compute_svf_coeffs(FilterType::low_12, p.filter.cutoff_hz, cp.filter_q, rate_);
            kernels::svf_low24_stereo(buf_l, buf_r, n, svf1_l, svf2_l, svf1_r, svf2_r, c1, zero_step, c2, zero_step);
        } else if (cp.filter_type != FilterType::off) {
            auto c1 = compute_svf_coeffs(cp.filter_type, p.filter.cutoff_hz, cp.filter_q, rate_);
            kernels::svf_12_stereo(buf_l, buf_r, n, svf1_l, svf1_r, c1, zero_step);
        }
    }
}

void Engine::finish_voice(Voice& v, VoiceBuffers& audio, float* out_l, float* out_r, std::size_t n) noexcept {
    kernels::amp_ramp_mix_add(audio.left.data(), audio.right.data(), out_l, out_r, n,
                              v.amp_cur, v.amp_step,
                              v.pan_l_cur, v.pan_l_step, v.pan_r_cur, v.pan_r_step,
                              v.fading, v.fade_gain, v.fade_step);

    v.amp_env.advance(n, patch_.amp, rate_);
    v.env2.advance(n, patch_.env2, rate_);
    v.env3.advance(n, patch_.env3, rate_);
    v.lfo[0].age_frames += n;
    v.lfo[1].age_frames += n;
    advance_voice_glide(v, n);
    if (v.fading) {
        const auto nu = static_cast<std::uint32_t>(n);
        v.fade_remaining = nu >= v.fade_remaining ? 0u : (v.fade_remaining - nu);
    }
}

void Engine::render_voice_segment(Voice& v, float* out_l, float* out_r, std::size_t n) noexcept {
    VoiceBuffers audio;
    const auto render = [&](const Patch& p, const CompiledPatch& cp, kernels::SvfState& svf1_l, kernels::SvfState& svf1_r,
                            kernels::SvfState& svf2_l, kernels::SvfState& svf2_r, bool advance_voice_state, VoiceBuffers& to) {
        render_sources(v, p, cp, advance_voice_state, to.left.data(), to.right.data(), to.sub_direct.data(), n);
        filter_voice(v, p, cp, svf1_l, svf1_r, svf2_l, svf2_r, advance_voice_state, to.left.data(), to.right.data(), n);
        add_direct_sub(cp, to, n);
    };

    if (patch_xfade_remaining_ > 0u) {
        VoiceBuffers old;
        render(xfade_old_patch_, xfade_old_compiled_, v.xfade_svf1_l, v.xfade_svf1_r, v.xfade_svf2_l, v.xfade_svf2_r, false, old);
        render(patch_, compiled_, v.svf1_l, v.svf1_r, v.svf2_l, v.svf2_r, true, audio);
        const float inv = 1.0f / static_cast<float>(patch_xfade_frames);
        const std::uint32_t done_before = patch_xfade_frames - patch_xfade_remaining_;
        for (std::size_t i = 0; i < n; ++i) {
            const float alpha = std::min(1.0f, static_cast<float>(done_before + i) * inv);
            const float inv_a = 1.0f - alpha;
            audio.left[i] = old.left[i] * inv_a + audio.left[i] * alpha;
            audio.right[i] = old.right[i] * inv_a + audio.right[i] * alpha;
        }
    } else {
        render(patch_, compiled_, v.svf1_l, v.svf1_r, v.svf2_l, v.svf2_r, true, audio);
    }
    finish_voice(v, audio, out_l, out_r, n);
}

// The same result as one voice after the other, with both filters in one pass.
void Engine::render_two_voices(Voice& a, Voice& b, float* out_l, float* out_r, std::size_t n) noexcept {
    std::array<VoiceBuffers, 2> audio;
    const auto prepare = [&](Voice& v, VoiceBuffers& to) {
        render_sources(v, patch_, compiled_, true, to.left.data(), to.right.data(), to.sub_direct.data(), n);
        if (compiled_.has_drive) {
            kernels::apply_drive_channel(to.left.data(), n, compiled_.drive_gain);
            kernels::apply_drive_channel(to.right.data(), n, compiled_.drive_gain);
        }
        return kernels::VoiceFilter{to.left.data(), to.right.data(), {v.svf1_l, v.svf1_r, v.svf1_cur, v.svf1_step},
                                    {v.svf2_l, v.svf2_r, v.svf2_cur, v.svf2_step}};
    };
    const auto first = prepare(a, audio[0]), second = prepare(b, audio[1]);
    if (compiled_.filter_type == FilterType::low_24) kernels::svf_low24_two_voices(first, second, n);
    else kernels::svf_12_two_voices(first, second, n);
    add_direct_sub(compiled_, audio[0], n);
    add_direct_sub(compiled_, audio[1], n);
    finish_voice(a, audio[0], out_l, out_r, n);
    finish_voice(b, audio[1], out_l, out_r, n);
}

void Engine::add_direct_sub(const CompiledPatch& cp, VoiceBuffers& audio, std::size_t n) noexcept {
    if (!cp.has_sub || !cp.sub_direct) return;
    for (std::size_t i = 0; i < n; ++i) {
        audio.left[i] += audio.sub_direct[i];
        audio.right[i] += audio.sub_direct[i];
    }
}

void Engine::process(const ProcessorContext& ctx, std::span<const ProcessorEvent> events,
                     std::span<float> left, std::span<float> right, std::size_t event_base) noexcept {
    const std::size_t total_frames = left.size();
    std::ranges::fill(left, 0.0f);
    std::ranges::fill(right, 0.0f);
    shared_lfo_memo_.fill({}); // The patch or the place may have changed since the last block.

    const bool discontinuous = !shared_lfo_anchored_ || ctx.frame != expected_next_frame_;
    if (discontinuous) {
        shared_lfo_[0].anchor_shared(ctx.frame, ctx.tick.value, patch_.lfo[0], rate_);
        shared_lfo_[1].anchor_shared(ctx.frame, ctx.tick.value, patch_.lfo[1], rate_);
        shared_lfo_anchored_ = true;
    }
    expected_next_frame_ = ctx.frame + total_frames;

    if (active_count_ == 0u && events.empty()) {
        // Advance shared synced/modulated LFOs only on exact 16-frame tick crossings so splitting stays bit-identical.
        const std::uint64_t ticks_crossed =
            ((ctx.frame + total_frames) / control_tick_frames) - (ctx.frame / control_tick_frames);
        if (ticks_crossed > 0u) {
            for (std::size_t li = 0; li < lfo_count; ++li) {
                if (patch_.lfo[li].scope == LfoScope::shared &&
                    (patch_.lfo[li].sync || compiled_.has_lfo_rate_mod[li])) {
                    for (std::uint64_t t = 0; t < ticks_crossed; ++t) {
                        shared_lfo_[li].advance(control_tick_frames, patch_.lfo[li], rate_, ctx.milli_bpm, 0.0f);
                    }
                }
            }
        }
        advance_controls(total_frames);
        return;
    }
    if (wave_count_ < 3u) return;

    std::size_t pos = 0;
    std::size_t ev_idx = 0;

    while (pos < total_frames) {
        const std::uint64_t abs_frame = ctx.frame + pos;
        const std::size_t rem_in_tick =
            control_tick_frames - static_cast<std::size_t>(abs_frame % control_tick_frames);

        // Apply all events scheduled at `pos`.
        while (ev_idx < events.size() && events[ev_idx].offset <= event_base + pos) {
            const ProcessorEvent& ev = events[ev_idx++];
            if (ev.kind == ProcessorEventKind::pitch_bend) {
                const int signed_bend = std::clamp(static_cast<int>(ev.velocity) - 8192, -8192, 8191);
                const float norm = static_cast<float>(static_cast<double>(signed_bend) / 8192.0);
                ctrl_bend_.ramp_to(norm, control_ramp_frames);
                continue;
            }
            if (ev.kind == ProcessorEventKind::pressure) {
                const float norm = static_cast<float>(std::min(ev.velocity, 127u)) / 127.0f;
                ctrl_pressure_.ramp_to(norm, control_ramp_frames);
                continue;
            }
            if (ev.kind == ProcessorEventKind::controller) {
                const float norm = static_cast<float>(std::min(ev.velocity, 127u)) / 127.0f;
                if (ev.pitch == 1u) {
                    ctrl_mod_wheel_.ramp_to(norm, control_ramp_frames);
                } else if (ev.pitch == 7u) {
                    ctrl_volume_.ramp_to(norm * norm, control_ramp_frames);
                } else if (ev.pitch == 11u) {
                    ctrl_expression_.ramp_to(norm * norm, control_ramp_frames);
                } else if (ev.pitch == 64u) {
                    const auto actions = allocator_.set_sustain(ev.velocity >= 64u);
                    apply_actions(actions, abs_frame, ctx.milli_bpm, rem_in_tick);
                }
                continue;
            }
            if (ev.on) {
                for (std::size_t k = 0; k < active_count_; ++k) {
                    const std::uint32_t s = active_list_[k];
                    allocator_.set_amplitude(s, voices_[s].amp_env.current_value);
                }
            }
            const auto actions = ev.on ? allocator_.note_on(ev.pitch, ev.velocity, ev.occurrence)
                                       : allocator_.note_off(ev.pitch, ev.occurrence);
            apply_actions(actions, abs_frame, ctx.milli_bpm, rem_in_tick);
        }

        // Aligned 16-frame control tick.
        if ((abs_frame % control_tick_frames) == 0u) {
            for (std::size_t k = 0; k < active_count_; ++k) {
                const std::uint32_t s = active_list_[k];
                compute_voice_control(voices_[s], abs_frame, control_tick_frames, ctx.milli_bpm, false);
            }
        }

        // Next boundary: end of block, next 16-frame tick, next event, or exact end of steal/patch crossfades.
        std::size_t seg_end = std::min(total_frames, pos + rem_in_tick);
        if (ev_idx < events.size() && events[ev_idx].offset < event_base + seg_end)
            seg_end = events[ev_idx].offset - event_base;
        if (patch_xfade_remaining_ > 0u) {
            const std::size_t xfade_end = pos + static_cast<std::size_t>(patch_xfade_remaining_);
            if (xfade_end < seg_end) seg_end = xfade_end;
        }
        for (std::size_t k = 0; k < active_count_; ++k) {
            const Voice& v = voices_[active_list_[k]];
            if (v.fading && v.fade_remaining > 0u) {
                const std::size_t fade_end = pos + static_cast<std::size_t>(v.fade_remaining);
                if (fade_end < seg_end) seg_end = fade_end;
            }
        }
        const std::size_t seg_len = seg_end - pos;

        if (active_count_ > 0u && seg_len > 0u) {
            float* out_l = left.data() + pos;
            float* out_r = right.data() + pos;
            const bool pairs = patch_xfade_remaining_ == 0u && compiled_.filter_type != FilterType::off;
            const auto stereo = [&](std::size_t k) { return !(voices_[active_list_[k]].ctrl.mono_voice && compiled_.all_sources_mono); };
            for (std::size_t k = 0; k < active_count_; ++k) {
                Voice& v = voices_[active_list_[k]];
                if (pairs && k + 1u < active_count_ && stereo(k) && stereo(k + 1u))
                    render_two_voices(v, voices_[active_list_[++k]], out_l, out_r, seg_len);
                else
                    render_voice_segment(v, out_l, out_r, seg_len);
            }
            const auto seg_u32 = static_cast<std::uint32_t>(seg_len);
            allocator_.advance_fades(seg_u32);
            smooth_output_gain_.advance(seg_u32);
            smooth_cutoff_hz_.advance(seg_u32);
            for (std::size_t i = 0; i < osc_count; ++i) smooth_osc_pan_[i].advance(seg_u32);
            advance_controls(seg_len);
            if (patch_xfade_remaining_ > 0u) {
                patch_xfade_remaining_ = seg_u32 >= patch_xfade_remaining_ ? 0u : (patch_xfade_remaining_ - seg_u32);
            }

            const bool at_tick_end = ((abs_frame + seg_len) % control_tick_frames) == 0u;
            if (at_tick_end) {
                for (std::size_t li = 0; li < lfo_count; ++li) {
                    if (patch_.lfo[li].scope == LfoScope::shared &&
                        (patch_.lfo[li].sync || compiled_.has_lfo_rate_mod[li])) {
                        shared_lfo_[li].advance(control_tick_frames, patch_.lfo[li], rate_, ctx.milli_bpm,
                                                shared_lfo_rate_mod_[li]);
                    }
                }
            }

            bool retired = false;
            for (std::size_t k = 0; k < active_count_; ++k) {
                const std::uint32_t slot = active_list_[k];
                Voice& v = voices_[slot];
                const bool fade_done = v.fading && v.fade_remaining == 0u;
                const bool env_done = at_tick_end && !v.fading && v.amp_env.is_done();
                if (fade_done || env_done) {
                    v.active = false;
                    v.fading = false;
                    allocator_.finish_slot(slot);
                    retired = true;
                }
            }
            if (retired) rebuild_active_list();
        } else if (seg_len > 0u) {
            advance_controls(seg_len);
            const bool at_tick_end = ((abs_frame + seg_len) % control_tick_frames) == 0u;
            if (at_tick_end) {
                for (std::size_t li = 0; li < lfo_count; ++li) {
                    if (patch_.lfo[li].scope == LfoScope::shared &&
                        (patch_.lfo[li].sync || compiled_.has_lfo_rate_mod[li])) {
                        shared_lfo_[li].advance(control_tick_frames, patch_.lfo[li], rate_, ctx.milli_bpm, 0.0f);
                    }
                }
            }
        }

        pos = seg_end;
    }
}

} // namespace kj::native::wave_synth_detail
