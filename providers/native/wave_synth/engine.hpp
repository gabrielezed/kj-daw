#pragma once

#include "control.hpp"
#include "kernels_select.hpp"
#include "patch.hpp"
#include "tables.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

namespace kj::native::wave_synth_detail {

inline constexpr std::size_t control_tick_frames = 16;
inline constexpr std::size_t max_unison_copies = 8;
inline constexpr std::size_t max_wave_slots = 11; // 3 factory (sine, tri, saw) + up to 8 user waves
inline constexpr std::uint32_t patch_xfade_frames = 64;
inline constexpr std::uint32_t control_ramp_frames = 64; // 4 control ticks (>= 1 tick), split-invariant

struct ControlFrame {
    std::array<std::array<std::uint32_t, max_unison_copies>, osc_count> osc_inc{};
    std::array<std::array<float, max_unison_copies>, osc_count> osc_gain_l{};
    std::array<std::array<float, max_unison_copies>, osc_count> osc_gain_r{};
    std::array<std::uint32_t, osc_count> osc_level_idx{};
    std::array<std::uint32_t, osc_count> osc_width_off{};
    std::array<float, osc_count> osc_position{};
    std::uint32_t sub_inc{};
    std::uint32_t sub_level_idx{};
    float sub_gain{};
    float noise_gain{};
    float noise_lp_coeff{};
    kernels::SvfCoeffs svf1_target{};
    kernels::SvfCoeffs svf2_target{};
    float amp_target{};
    float pan_l_target{1.0f};
    float pan_r_target{1.0f};
    float pm_3_2{};
    float pm_3_1{};
    float pm_2_1{};
    bool mono_voice{false};
};

// Section 14 Engine boundary: no JUCE, project or catalog types.
class Engine {
public:
    void prepare(unsigned rate, std::span<const WaveTables> waves);
    void set_patch(const Patch& patch) noexcept;
    // Level, cutoff and pan reach their new values after `ramp_frames`, or after 5 ms when it is zero.
    void set_patch_live(const Patch& patch, std::uint32_t ramp_frames = 0) noexcept;
    void reset() noexcept;
    // Event offsets count from `event_base` frames before the block.
    void process(const ProcessorContext& ctx, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right, std::size_t event_base = 0) noexcept;

    std::size_t active_voices() const noexcept { return active_count_; }
    static kernels::SvfCoeffs compute_svf_coeffs(FilterType type, float cutoff_hz, float q, unsigned rate) noexcept;

private:
    struct CompiledOsc {
        bool enabled{false};
        WaveShape wave{WaveShape::saw};
        int unison{1};
        float unison_norm{1.0f};
        std::array<float, max_unison_copies> copy_pos{};
        std::array<float, max_unison_copies> base_detune_ct{};
        std::array<float, max_unison_copies> base_detune_ratio{};
        std::array<float, max_unison_copies> base_pan_l{};
        std::array<float, max_unison_copies> base_pan_r{};
        std::array<float, max_unison_copies> base_gain_l{};
        std::array<float, max_unison_copies> base_gain_r{};
        bool is_mono{true};
    };

    struct CompiledRoute {
        ModSource source{ModSource::off};
        ModTarget target{ModTarget::filter_cutoff};
        float amount{0.0f};
    };

    struct CompiledPatch {
        std::array<CompiledOsc, osc_count> osc{};
        int active_osc_count{0};
        std::array<int, osc_count> osc_order{};
        bool has_sub{false};
        bool sub_direct{false};
        bool has_noise{false};
        float noise_lp_coeff{1.0f};
        bool has_drive{false};
        float drive_gain{1.0f};
        FilterType filter_type{FilterType::low_12};
        float filter_q{0.723f};
        double hz_to_phase_inc{4294967296.0 / 48000.0};
        bool all_sources_mono{true};
        bool has_pm{false};
        bool has_detune_mod{false};
        bool has_res_mod{false};
        bool has_pan_mod{false};
        bool has_amp_mod{false};
        std::array<bool, osc_count> has_osc_level_mod{};
        std::array<bool, osc_count> has_osc_shape_mod{};
        std::array<bool, lfo_count> has_lfo_rate_mod{};
        std::array<CompiledRoute, mod_slot_count> routes{};
        std::size_t route_count{0};
    };

    // Results of the last control tick. A held note mostly repeats its inputs, and equal inputs give equal results, so
    // these save time without changing a bit. `patch` is the patch_version_ of the results; zero never matches.
    struct ControlMemo {
        struct Pitch { float note{std::numeric_limits<float>::quiet_NaN()}, hz{0.0f}; };
        struct Level { double hz{-1.0}; std::uint32_t index{0}; };
        struct Copies { std::uint64_t patch{0}; float centre_hz{0.0f}, max_hz{0.0f}; }; // Increments and gains
        struct Filter { std::uint64_t patch{0}; float cutoff_hz{0.0f}, q{0.0f}; };      // Both targets
        std::array<Pitch, osc_count + 1> pitch{}; // The last is the sub oscillator.
        std::array<Level, osc_count + 1> level{};
        std::array<Copies, osc_count> copies{};
        Filter filter{};
    };

    struct Voice {
        bool active{false};
        bool fading{false};
        std::uint32_t fade_remaining{0};
        float fade_gain{1.0f};
        float fade_step{0.0f};

        unsigned pitch{60};
        unsigned velocity{100};
        float velocity_gain{1.0f};
        float note_random{0.0f};

        float glide_start_st{60.0f};
        float current_pitch_st{60.0f};
        float target_pitch_st{60.0f};
        std::uint64_t glide_total_frames{0};
        std::uint64_t glide_elapsed_frames{0};

        std::array<std::array<std::uint32_t, max_unison_copies>, osc_count> osc_phase{};
        std::array<std::uint32_t, osc_count> prev_osc_level_idx{};
        std::array<bool, osc_count> osc_level_xfade{};
        std::array<std::uint32_t, osc_count> osc_level_xfade_pos{};
        std::array<std::uint32_t, osc_count> osc_level_xfade_len{};
        bool level_idx_initialized{false};

        std::uint32_t sub_phase{0};
        SeededRandom noise_rng{};
        float noise_lp_state{0.0f};

        Envelope amp_env{};
        Envelope env2{};
        Envelope env3{};
        std::array<Lfo, lfo_count> lfo{};
        std::array<float, lfo_count> lfo_rate_mod{};
        std::array<std::uint64_t, lfo_count> lfo_last_adv_age{};

        kernels::SvfState svf1_l{}, svf1_r{};
        kernels::SvfState svf2_l{}, svf2_r{};
        kernels::SvfCoeffs svf1_cur{}, svf1_step{};
        kernels::SvfCoeffs svf2_cur{}, svf2_step{};
        bool filter_initialized{false};

        // Shadow filter state for 64-frame discrete filter-type / wave crossfades
        kernels::SvfState xfade_svf1_l{}, xfade_svf1_r{};
        kernels::SvfState xfade_svf2_l{}, xfade_svf2_r{};

        float amp_cur{0.0f};
        float amp_step{0.0f};
        float pan_l_cur{1.0f};
        float pan_l_step{0.0f};
        float pan_r_cur{1.0f};
        float pan_r_step{0.0f};

        ControlFrame ctrl{};
        ControlMemo memo{};
    };

    void recompile() noexcept;
    float shared_lfo_value(std::size_t index, std::uint64_t abs_frame) noexcept;
    void compile_patch(const Patch& src, CompiledPatch& dst) const noexcept;
    void apply_actions(const VoiceActionList& actions, std::uint64_t abs_frame,
                       unsigned milli_bpm, std::size_t frames_to_next_tick) noexcept;
    void start_voice(std::uint32_t slot, unsigned pitch, unsigned velocity,
                     std::uint64_t abs_frame, bool glide) noexcept;
    void begin_glide(Voice& v, unsigned next_pitch, bool glide) noexcept;
    void advance_voice_glide(Voice& v, std::uint64_t frames) noexcept;
    void compute_voice_control(Voice& v, std::uint64_t abs_frame, std::size_t span_frames,
                               unsigned milli_bpm, bool snap_filter) noexcept;
    void render_oscillator(const CompiledOsc& co, WaveShape wave, std::uint32_t lvl,
                           std::uint32_t* phases, const std::uint32_t* incs,
                           const float* gl, const float* gr, std::uint32_t width_off, float position,
                           const std::uint32_t* pm_offsets, float* out_l, float* out_r, float* out_mono,
                           std::size_t n) const noexcept;
    // One tick of a voice. `sub_direct` skips the filter.
    struct VoiceBuffers {
        alignas(32) std::array<float, control_tick_frames> left{}, right{}, sub_direct{};
    };
    void render_sources(Voice& v, const Patch& p, const CompiledPatch& cp, bool advance_voice_state,
                        float* buf_l, float* buf_r, float* sub_direct_buf, std::size_t n) noexcept;
    void filter_voice(Voice& v, const Patch& p, const CompiledPatch& cp,
                      kernels::SvfState& svf1_l, kernels::SvfState& svf1_r,
                      kernels::SvfState& svf2_l, kernels::SvfState& svf2_r,
                      bool advance_voice_state, float* buf_l, float* buf_r, std::size_t n) noexcept;
    static void add_direct_sub(const CompiledPatch& cp, VoiceBuffers& audio, std::size_t n) noexcept;
    void finish_voice(Voice& v, VoiceBuffers& audio, float* out_l, float* out_r, std::size_t n) noexcept;
    void render_two_voices(Voice& a, Voice& b, float* out_l, float* out_r, std::size_t n) noexcept;
    void render_voice_segment(Voice& v, float* out_l, float* out_r, std::size_t n) noexcept;
    void rebuild_active_list() noexcept;

    unsigned rate_{48000};
    std::array<WaveTables, max_wave_slots> waves_{};
    std::size_t wave_count_{0};
    std::size_t user_wave_count_{0};

    Patch patch_{};
    CompiledPatch compiled_{};
    std::uint64_t patch_version_{0}; // Of `compiled_`
    VoiceAllocator allocator_{};

    std::array<Lfo, lfo_count> shared_lfo_{};
    std::array<float, lfo_count> shared_lfo_rate_mod_{};
    bool shared_lfo_anchored_{false};
    // The value of a shared LFO at one frame of the current block, the same for all voices.
    struct SharedLfoMemo { bool valid{false}; std::uint64_t frame{0}; float value{0.0f}; };
    std::array<SharedLfoMemo, lfo_count> shared_lfo_memo_{};
    std::uint64_t expected_next_frame_{0};

    // Exact integer elapsed/duration linear ramp so output is bit-identical across any block split.
    struct ControlRamp {
        float start{0.0f};
        float target{0.0f};
        std::uint32_t elapsed{0};
        std::uint32_t duration{0};

        void snap(float v) noexcept {
            start = v;
            target = v;
            elapsed = 0;
            duration = 0;
        }

        bool active() const noexcept { return duration > 0u; }

        float value() const noexcept {
            if (duration == 0u || elapsed >= duration) return target;
            const float t = static_cast<float>(elapsed) / static_cast<float>(duration);
            return start + (target - start) * t;
        }

        float value_after(std::uint32_t frames) const noexcept {
            if (duration == 0u) return target;
            const std::uint64_t next_el = static_cast<std::uint64_t>(elapsed) + frames;
            if (next_el >= duration) return target;
            const float t = static_cast<float>(next_el) / static_cast<float>(duration);
            return start + (target - start) * t;
        }

        void ramp_to(float next, std::uint32_t frames) noexcept {
            if (next == target) return; // The host repeats current values when a schedule changes.
            const float cur = value();
            if (frames == 0u || cur == next) {
                snap(next);
            } else {
                start = cur;
                target = next;
                elapsed = 0;
                duration = frames;
            }
        }

        void advance(std::uint64_t frames) noexcept {
            if (duration == 0u || frames == 0u) return;
            const std::uint64_t next_el = static_cast<std::uint64_t>(elapsed) + frames;
            if (next_el >= duration) snap(target);
            else elapsed = static_cast<std::uint32_t>(next_el);
        }
    };

    void reset_controls() noexcept {
        ctrl_bend_.snap(0.0f);
        ctrl_volume_.snap(1.0f);
        ctrl_expression_.snap(1.0f);
        ctrl_mod_wheel_.snap(0.0f);
        ctrl_pressure_.snap(0.0f);
    }

    void advance_controls(std::uint64_t frames) noexcept {
        ctrl_bend_.advance(frames);
        ctrl_volume_.advance(frames);
        ctrl_expression_.advance(frames);
        ctrl_mod_wheel_.advance(frames);
        ctrl_pressure_.advance(frames);
    }

    // 5 ms knob smoothing (section 9)
    ControlRamp smooth_output_gain_{};
    ControlRamp smooth_cutoff_hz_{};
    std::array<ControlRamp, osc_count> smooth_osc_pan_{};

    // MIDI controls (pitch bend [-1..+1], volume/expression (v/127)^2, mod wheel [0..1], pressure [0..1])
    ControlRamp ctrl_bend_{0.0f, 0.0f, 0, 0};
    ControlRamp ctrl_volume_{1.0f, 1.0f, 0, 0};
    ControlRamp ctrl_expression_{1.0f, 1.0f, 0, 0};
    ControlRamp ctrl_mod_wheel_{0.0f, 0.0f, 0, 0};
    ControlRamp ctrl_pressure_{0.0f, 0.0f, 0, 0};

    // 64-frame discrete wave / filter-type / osc-switch crossfade (section 9)
    Patch xfade_old_patch_{};
    CompiledPatch xfade_old_compiled_{};
    std::uint32_t patch_xfade_remaining_{0};

    std::array<Voice, total_voice_slots> voices_{};
    std::array<std::uint32_t, total_voice_slots> active_list_{};
    std::size_t active_count_{0};

    float last_mono_pitch_st_{60.0f};
    bool has_last_mono_pitch_{false};
};

} // namespace kj::native::wave_synth_detail
