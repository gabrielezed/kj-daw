#pragma once

#include "control.hpp"
#include "kernels.hpp"
#include "patch.hpp"
#include "tables.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace kj::native::wave_synth_detail {

inline constexpr std::size_t control_tick_frames = 16;
inline constexpr std::size_t max_unison_copies = 8;
inline constexpr std::size_t max_wave_slots = 11; // 3 factory (sine, tri, saw) + up to 8 user waves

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
    void reset() noexcept;
    void process(const ProcessorContext& ctx, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept;

    // Helpers for Task 4/5 verification and inspection.
    std::size_t active_voices() const noexcept { return active_count_; }
    static kernels::SvfCoeffs compute_svf_coeffs(FilterType type, float cutoff_hz, float q, unsigned rate) noexcept;

private:
    struct CompiledOsc {
        bool enabled{false};
        WaveShape wave{WaveShape::saw};
        int unison{1};
        float unison_norm{1.0f};
        std::array<float, max_unison_copies> copy_pos{}; // -1..+1 evenly spaced
        std::array<float, max_unison_copies> base_detune_ct{};
        std::array<float, max_unison_copies> base_detune_ratio{};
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
        std::array<int, osc_count> osc_order{}; // rendered in order 2, 1, 0 (osc 3, 2, 1)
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
        std::array<CompiledRoute, mod_slot_count> routes{};
        std::size_t route_count{0};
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
        float current_pitch_st{60.0f};
        float target_pitch_st{60.0f};
        float glide_step_per_tick{0.0f};

        std::array<std::array<std::uint32_t, max_unison_copies>, osc_count> osc_phase{};
        std::uint32_t sub_phase{0};
        SeededRandom noise_rng{};
        float noise_lp_state{0.0f};

        Envelope amp_env{};
        Envelope env2{};
        Envelope env3{};
        std::array<Lfo, lfo_count> lfo{};

        kernels::SvfState svf1_l{}, svf1_r{};
        kernels::SvfState svf2_l{}, svf2_r{};
        kernels::SvfCoeffs svf1_cur{}, svf1_step{};
        kernels::SvfCoeffs svf2_cur{}, svf2_step{};
        bool filter_initialized{false};

        float amp_cur{0.0f};
        float amp_step{0.0f};
        float pan_l_cur{1.0f};
        float pan_l_step{0.0f};
        float pan_r_cur{1.0f};
        float pan_r_step{0.0f};

        ControlFrame ctrl{};
    };

    void compile_patch() noexcept;
    void apply_actions(const VoiceActionList& actions, std::uint64_t abs_frame,
                       unsigned milli_bpm, std::size_t frames_to_next_tick) noexcept;
    void start_voice(std::uint32_t slot, unsigned pitch, unsigned velocity,
                     std::uint64_t abs_frame, bool glide) noexcept;
    void compute_voice_control(Voice& v, std::size_t span_frames, unsigned milli_bpm, bool snap_filter) noexcept;
    void render_voice_segment(Voice& v, float* out_l, float* out_r, std::size_t n) noexcept;
    void rebuild_active_list() noexcept;
    void retire_finished_voices() noexcept;

    unsigned rate_{48000};
    std::array<WaveTables, max_wave_slots> waves_{};
    std::size_t wave_count_{0};
    std::size_t user_wave_count_{0};

    Patch patch_{};
    CompiledPatch compiled_{};
    VoiceAllocator allocator_{};

    std::array<Voice, total_voice_slots> voices_{};
    std::array<std::uint32_t, total_voice_slots> active_list_{};
    std::size_t active_count_{0};

    float last_mono_pitch_st_{60.0f};
    bool has_last_mono_pitch_{false};
};

} // namespace kj::native::wave_synth_detail
