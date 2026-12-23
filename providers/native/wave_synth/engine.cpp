#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kj::native::wave_synth_detail {
namespace {

inline constexpr float inv_sqrt2 = 0.7071067811865475244f;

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
    // Log sweep from 20 kHz (white) down to 200 Hz (dark)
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
        // Unity gain at peak: k * v1 has |H(j*wc)| = 1.0 for every Q.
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
    compile_patch();
    reset();
}

void Engine::set_patch(const Patch& patch) noexcept {
    const bool mode_or_voices_changed =
        (patch.play_mode != patch_.play_mode) || (patch.voices != patch_.voices);
    patch_ = patch;
    compile_patch();
    if (mode_or_voices_changed) {
        const auto actions = allocator_.configure(patch_.play_mode, patch_.voices);
        apply_actions(actions, 0, 120000, control_tick_frames);
    }
}

void Engine::reset() noexcept {
    allocator_.reset();
    allocator_.configure(patch_.play_mode, patch_.voices);
    for (auto& v : voices_) v = Voice{};
    active_count_ = 0;
    last_mono_pitch_st_ = 60.0f;
    has_last_mono_pitch_ = false;
}

void Engine::compile_patch() noexcept {
    CompiledPatch cp{};
    cp.all_sources_mono = true;

    // Render order is 3, 2, 1 (indices 2, 1, 0) so modulators precede carriers.
    int order_n = 0;
    for (int idx = static_cast<int>(osc_count) - 1; idx >= 0; --idx) {
        const auto u_idx = static_cast<std::size_t>(idx);
        const OscPatch& op = patch_.osc[u_idx];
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
            co.base_gain_l[static_cast<std::size_t>(c)] = op.level * co.unison_norm * gl;
            co.base_gain_r[static_cast<std::size_t>(c)] = op.level * co.unison_norm * gr;
            if (std::abs(gl - gr) > 1e-6f) co.is_mono = false;
        }
        if (!co.is_mono) cp.all_sources_mono = false;
    }
    cp.active_osc_count = order_n;

    cp.has_sub = patch_.sub.level > 0.0f;
    cp.sub_direct = patch_.sub.direct;
    cp.has_noise = patch_.noise.level > 0.0f;
    cp.noise_lp_coeff = noise_color_coeff(patch_.noise.color, rate_);
    cp.has_drive = patch_.filter.drive_db > 0.0f;
    cp.drive_gain = cp.has_drive ? std::pow(10.0f, patch_.filter.drive_db / 20.0f) : 1.0f;
    cp.filter_type = patch_.filter.type;
    cp.filter_q = resonance_to_q(patch_.filter.resonance);
    cp.hz_to_phase_inc = 4294967296.0 / static_cast<double>(rate_ > 0u ? rate_ : 48000u);

    cp.route_count = 0;
    for (const auto& slot : patch_.mod) {
        if (slot.source != ModSource::off && slot.amount != 0.0f) {
            cp.routes[cp.route_count++] = CompiledRoute{slot.source, slot.target, slot.amount};
        }
    }

    compiled_ = cp;
}

void Engine::rebuild_active_list() noexcept {
    active_count_ = 0;
    for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
        if (voices_[i].active) active_list_[active_count_++] = i;
    }
}

void Engine::retire_finished_voices() noexcept {
    // Kept for helper parity; process() calls retire_finished_voices_at(bool tick_boundary).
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
    v.target_pitch_st = static_cast<float>(pitch);
    v.current_pitch_st = (glide && has_last_mono_pitch_) ? last_mono_pitch_st_ : v.target_pitch_st;
    last_mono_pitch_st_ = v.target_pitch_st;
    has_last_mono_pitch_ = true;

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

    v.filter_initialized = false;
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
            compute_voice_control(v, frames_to_next_tick, milli_bpm, true);
            list_dirty = true;
            break;
        case VoiceActionKind::retrigger_mono:
            v.pitch = act.pitch;
            v.velocity = act.velocity;
            {
                const float s = patch_.amp_velocity;
                v.velocity_gain = 1.0f - s + s * (static_cast<float>(act.velocity) / 127.0f);
            }
            v.target_pitch_st = static_cast<float>(act.pitch);
            if (!act.glide) v.current_pitch_st = v.target_pitch_st;
            last_mono_pitch_st_ = v.target_pitch_st;
            has_last_mono_pitch_ = true;
            v.amp_env.trigger(true, true);
            v.env2.trigger(true, false);
            v.env3.trigger(true, false);
            compute_voice_control(v, frames_to_next_tick, milli_bpm, false);
            break;
        case VoiceActionKind::change_pitch:
            v.pitch = act.pitch;
            v.velocity = act.velocity;
            v.target_pitch_st = static_cast<float>(act.pitch);
            if (!act.glide) v.current_pitch_st = v.target_pitch_st;
            last_mono_pitch_st_ = v.target_pitch_st;
            has_last_mono_pitch_ = true;
            compute_voice_control(v, frames_to_next_tick, milli_bpm, false);
            break;
        case VoiceActionKind::release:
            if (v.active && !v.fading) {
                v.amp_env.release(patch_.amp, rate_);
                v.env2.release(patch_.env2, rate_);
                v.env3.release(patch_.env3, rate_);
                compute_voice_control(v, frames_to_next_tick, milli_bpm, false);
            }
            break;
        }
    }
    if (list_dirty) rebuild_active_list();
}

void Engine::compute_voice_control(Voice& v, std::size_t span_frames, unsigned /*milli_bpm*/, bool snap_filter) noexcept {
    const std::size_t span = span_frames > 0u ? span_frames : control_tick_frames;
    const float inv_span = 1.0f / static_cast<float>(span);

    // Peek envelope values at the end of this tick window without mutating the voice's live envelopes.
    const float amp_start = v.amp_env.evaluate(patch_.amp, rate_);
    Envelope amp_peek = v.amp_env;
    const float amp_end = amp_peek.advance(span, patch_.amp, rate_);

    Envelope env2_peek = v.env2;
    const float env2_end = env2_peek.advance(span, patch_.env2, rate_);

    const float base_pitch_st = v.current_pitch_st + patch_.tune_ct * 0.01f;

    ControlFrame& cf = v.ctrl;
    cf.mono_voice = compiled_.all_sources_mono;

    // Oscillators (rendered in compiled_.osc_order)
    const double hz_to_inc = compiled_.hz_to_phase_inc;
    for (int k = 0; k < compiled_.active_osc_count; ++k) {
        const auto oi = static_cast<std::size_t>(compiled_.osc_order[static_cast<std::size_t>(k)]);
        const OscPatch& op = patch_.osc[oi];
        const CompiledOsc& co = compiled_.osc[oi];

        const float osc_center_hz = midi_note_to_hz(base_pitch_st + static_cast<float>(op.coarse) + op.fine * 0.01f);
        float max_hz = 20.0f;
        for (int c = 0; c < co.unison; ++c) {
            const auto uc = static_cast<std::size_t>(c);
            const float hz = osc_center_hz * co.base_detune_ratio[uc];
            cf.osc_inc[oi][uc] = static_cast<std::uint32_t>(static_cast<std::int64_t>(
                static_cast<double>(hz) * hz_to_inc + 0.5));
            cf.osc_gain_l[oi][uc] = co.base_gain_l[uc];
            cf.osc_gain_r[oi][uc] = co.base_gain_r[uc];
            if (hz > max_hz) max_hz = hz;
        }
        cf.osc_level_idx[oi] = choose_table_level(static_cast<double>(max_hz));
        cf.osc_width_off[oi] = static_cast<std::uint32_t>(static_cast<std::int64_t>(
            static_cast<double>(std::clamp(op.width, 0.01f, 0.99f)) * 4294967296.0 + 0.5));
        cf.osc_position[oi] = std::clamp(op.position, 0.0f, 1.0f);
    }

    // Sub oscillator
    if (compiled_.has_sub) {
        const float sub_hz = midi_note_to_hz(base_pitch_st + static_cast<float>(patch_.sub.octave * 12));
        cf.sub_inc = static_cast<std::uint32_t>(static_cast<std::int64_t>(
            static_cast<double>(sub_hz) * hz_to_inc + 0.5));
        cf.sub_level_idx = choose_table_level(static_cast<double>(sub_hz));
        cf.sub_gain = patch_.sub.level * inv_sqrt2;
    } else {
        cf.sub_gain = 0.0f;
    }

    // Noise
    cf.noise_gain = compiled_.has_noise ? (patch_.noise.level * inv_sqrt2) : 0.0f;
    cf.noise_lp_coeff = compiled_.noise_lp_coeff;

    // Filter: key tracking around C4 (MIDI 60) + filter envelope in semitones
    if (compiled_.filter_type != FilterType::off) {
        const float key_st = patch_.filter.key_track * (v.current_pitch_st - 60.0f);
        const float env_st = patch_.filter.env_st * env2_end;
        const float fc = patch_.filter.cutoff_hz * std::exp2((key_st + env_st) * (1.0f / 12.0f));
        const float q = compiled_.filter_q;
        if (compiled_.filter_type == FilterType::low_24) {
            cf.svf1_target = compute_svf_coeffs(FilterType::low_12, fc, 0.54f, rate_);
            cf.svf2_target = compute_svf_coeffs(FilterType::low_12, fc, q, rate_);
        } else {
            cf.svf1_target = compute_svf_coeffs(compiled_.filter_type, fc, q, rate_);
        }

        if (snap_filter || !v.filter_initialized) {
            // Snap initial cutoff at voice start (using env2 start value) to avoid startup chirp.
            const float env2_start = v.env2.evaluate(patch_.env2, rate_);
            const float fc_start = patch_.filter.cutoff_hz *
                                   std::exp2((key_st + patch_.filter.env_st * env2_start) * (1.0f / 12.0f));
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

    // Amplitude ramp (envelope * velocity * master output_gain)
    const float scale = v.velocity_gain * patch_.output_gain;
    const float a0 = amp_start * scale;
    const float a1 = amp_end * scale;
    v.amp_cur = a0;
    v.amp_step = (a1 - a0) * inv_span;
    v.pan_l_cur = 1.0f;
    v.pan_l_step = 0.0f;
    v.pan_r_cur = 1.0f;
    v.pan_r_step = 0.0f;
}

void Engine::render_voice_segment(Voice& v, float* out_l, float* out_r, std::size_t n) noexcept {
    alignas(32) std::array<float, control_tick_frames> buf_l{};
    alignas(32) std::array<float, control_tick_frames> buf_r{};
    const ControlFrame& cf = v.ctrl;

    // 1. Oscillators (in compiled order 3, 2, 1)
    for (int k = 0; k < compiled_.active_osc_count; ++k) {
        const auto oi = static_cast<std::size_t>(compiled_.osc_order[static_cast<std::size_t>(k)]);
        const CompiledOsc& co = compiled_.osc[oi];
        const std::uint32_t lvl = cf.osc_level_idx[oi];

        switch (co.wave) {
        case WaveShape::sine:
            kernels::osc_one_tap_add(waves_[0].levels[lvl], v.osc_phase[oi].data(), cf.osc_inc[oi].data(),
                                     cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), co.unison, co.unison_norm,
                                     buf_l.data(), buf_r.data(), nullptr, n);
            break;
        case WaveShape::triangle:
            kernels::osc_one_tap_add(waves_[1].levels[lvl], v.osc_phase[oi].data(), cf.osc_inc[oi].data(),
                                     cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), co.unison, co.unison_norm,
                                     buf_l.data(), buf_r.data(), nullptr, n);
            break;
        case WaveShape::saw:
            kernels::osc_one_tap_add(waves_[2].levels[lvl], v.osc_phase[oi].data(), cf.osc_inc[oi].data(),
                                     cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), co.unison, co.unison_norm,
                                     buf_l.data(), buf_r.data(), nullptr, n);
            break;
        case WaveShape::pulse:
            kernels::osc_pulse_add(waves_[2].levels[lvl], v.osc_phase[oi].data(), cf.osc_inc[oi].data(),
                                   cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), co.unison, co.unison_norm,
                                   cf.osc_width_off[oi], buf_l.data(), buf_r.data(), nullptr, n);
            break;
        case WaveShape::user:
            if (user_wave_count_ >= 2u) {
                const float scaled = cf.osc_position[oi] * static_cast<float>(user_wave_count_ - 1u);
                const auto idx_a = std::min<std::size_t>(static_cast<std::size_t>(scaled), user_wave_count_ - 2u);
                const float blend = scaled - static_cast<float>(idx_a);
                kernels::osc_morph_add(waves_[3u + idx_a].levels[lvl], waves_[4u + idx_a].levels[lvl], blend,
                                       v.osc_phase[oi].data(), cf.osc_inc[oi].data(),
                                       cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), co.unison, co.unison_norm,
                                       buf_l.data(), buf_r.data(), nullptr, n);
            } else if (user_wave_count_ == 1u) {
                kernels::osc_one_tap_add(waves_[3].levels[lvl], v.osc_phase[oi].data(), cf.osc_inc[oi].data(),
                                         cf.osc_gain_l[oi].data(), cf.osc_gain_r[oi].data(), co.unison, co.unison_norm,
                                         buf_l.data(), buf_r.data(), nullptr, n);
            }
            break;
        }
    }

    // 2. Sub oscillator (if routed through filter)
    alignas(32) std::array<float, control_tick_frames> sub_direct_buf{};
    if (compiled_.has_sub) {
        std::uint32_t ph = v.sub_phase;
        const std::uint32_t inc = cf.sub_inc;
        const float g = cf.sub_gain;
        const TableLevel& tbl =
            patch_.sub.wave == SubWave::sine ? waves_[0].levels[cf.sub_level_idx] : waves_[2].levels[cf.sub_level_idx];
        const bool is_square = patch_.sub.wave == SubWave::square;
        if (compiled_.sub_direct) {
            if (is_square) {
                for (std::size_t i = 0; i < n; ++i) {
                    sub_direct_buf[i] = read_pulse(tbl, ph, 0x80000000u) * g;
                    ph += inc;
                }
            } else {
                for (std::size_t i = 0; i < n; ++i) {
                    sub_direct_buf[i] = read_table(tbl, ph) * g;
                    ph += inc;
                }
            }
        } else {
            if (is_square) {
                for (std::size_t i = 0; i < n; ++i) {
                    const float s = read_pulse(tbl, ph, 0x80000000u) * g;
                    buf_l[i] += s;
                    buf_r[i] += s;
                    ph += inc;
                }
            } else {
                for (std::size_t i = 0; i < n; ++i) {
                    const float s = read_table(tbl, ph) * g;
                    buf_l[i] += s;
                    buf_r[i] += s;
                    ph += inc;
                }
            }
        }
        v.sub_phase = ph;
    }

    // 3. Mono centered noise with one-pole color filter
    if (compiled_.has_noise) {
        const float g = cf.noise_gain;
        const float a = cf.noise_lp_coeff;
        float lp = v.noise_lp_state;
        if (a >= 1.0f) {
            for (std::size_t i = 0; i < n; ++i) {
                const float s = v.noise_rng.next_bipolar() * g;
                buf_l[i] += s;
                buf_r[i] += s;
            }
        } else {
            for (std::size_t i = 0; i < n; ++i) {
                const float w = v.noise_rng.next_bipolar();
                lp += a * (w - lp);
                const float s = lp * g;
                buf_l[i] += s;
                buf_r[i] += s;
            }
        }
        v.noise_lp_state = lp;
    }

    // 4. Drive + Filter (using mono fast-path when voice is centered mono)
    if (cf.mono_voice) {
        if (compiled_.has_drive) kernels::apply_drive_channel(buf_l.data(), n, compiled_.drive_gain);
        if (compiled_.filter_type == FilterType::low_24) {
            kernels::svf_low24_channel(buf_l.data(), n, v.svf1_l, v.svf2_l,
                                       v.svf1_cur, v.svf1_step, v.svf2_cur, v.svf2_step);
        } else if (compiled_.filter_type != FilterType::off) {
            kernels::svf_12_channel(buf_l.data(), n, v.svf1_l, v.svf1_cur, v.svf1_step);
        }
        for (std::size_t i = 0; i < n; ++i) buf_r[i] = buf_l[i];
    } else {
        if (compiled_.has_drive) {
            kernels::apply_drive_channel(buf_l.data(), n, compiled_.drive_gain);
            kernels::apply_drive_channel(buf_r.data(), n, compiled_.drive_gain);
        }
        if (compiled_.filter_type == FilterType::low_24) {
            kernels::svf_low24_stereo(buf_l.data(), buf_r.data(), n,
                                      v.svf1_l, v.svf2_l, v.svf1_r, v.svf2_r,
                                      v.svf1_cur, v.svf1_step, v.svf2_cur, v.svf2_step);
        } else if (compiled_.filter_type != FilterType::off) {
            kernels::svf_12_stereo(buf_l.data(), buf_r.data(), n,
                                   v.svf1_l, v.svf1_r, v.svf1_cur, v.svf1_step);
        }
    }

    // 5. Direct sub (post-filter, pre-amp envelope)
    if (compiled_.has_sub && compiled_.sub_direct) {
        for (std::size_t i = 0; i < n; ++i) {
            buf_l[i] += sub_direct_buf[i];
            buf_r[i] += sub_direct_buf[i];
        }
    }

    // 6. Amplitude envelope ramp + steal fade + accumulate to output
    kernels::amp_ramp_mix_add(buf_l.data(), buf_r.data(), out_l, out_r, n,
                              v.amp_cur, v.amp_step,
                              v.pan_l_cur, v.pan_l_step, v.pan_r_cur, v.pan_r_step,
                              v.fading, v.fade_gain, v.fade_step);

    // 7. Advance exact closed-form envelopes and fade countdown
    v.amp_env.advance(n, patch_.amp, rate_);
    v.env2.advance(n, patch_.env2, rate_);
    v.env3.advance(n, patch_.env3, rate_);
    if (v.fading) {
        const auto nu = static_cast<std::uint32_t>(n);
        v.fade_remaining = nu >= v.fade_remaining ? 0u : (v.fade_remaining - nu);
    }
}

void Engine::process(const ProcessorContext& ctx, std::span<const ProcessorEvent> events,
                     std::span<float> left, std::span<float> right) noexcept {
    const std::size_t total_frames = left.size();
    std::ranges::fill(left, 0.0f);
    std::ranges::fill(right, 0.0f);

    // Early return when idle and no incoming events.
    if (active_count_ == 0u && events.empty()) return;
    if (wave_count_ < 3u) return;

    std::size_t pos = 0;
    std::size_t ev_idx = 0;

    while (pos < total_frames) {
        const std::uint64_t abs_frame = ctx.frame + pos;
        const std::size_t rem_in_tick =
            control_tick_frames - static_cast<std::size_t>(abs_frame % control_tick_frames);

        // Apply all events scheduled at `pos` (host orders note-offs before note-ons at the same frame).
        while (ev_idx < events.size() && events[ev_idx].offset <= pos) {
            const ProcessorEvent& ev = events[ev_idx++];
            // Update allocator amplitudes right before note-on stealing decisions.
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

        // Control tick on exact 16-frame absolute alignment.
        if ((abs_frame % control_tick_frames) == 0u) {
            for (std::size_t k = 0; k < active_count_; ++k) {
                const std::uint32_t s = active_list_[k];
                compute_voice_control(voices_[s], control_tick_frames, ctx.milli_bpm, false);
            }
        }

        // Next boundary: end of block, next 16-frame control tick, next event, or exact end of any 64-frame fade.
        std::size_t seg_end = std::min(total_frames, pos + rem_in_tick);
        if (ev_idx < events.size() && events[ev_idx].offset < seg_end)
            seg_end = events[ev_idx].offset;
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
            for (std::size_t k = 0; k < active_count_; ++k) {
                render_voice_segment(voices_[active_list_[k]], out_l, out_r, seg_len);
            }
            allocator_.advance_fades(static_cast<std::uint32_t>(seg_len));
            const bool at_tick_end = ((abs_frame + seg_len) % control_tick_frames) == 0u;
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
        }

        pos = seg_end;
    }
}

} // namespace kj::native::wave_synth_detail
