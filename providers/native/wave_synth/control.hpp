#pragma once

#include "patch.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

namespace kj::native::wave_synth_detail {

inline constexpr std::uint32_t max_active_voices = 32;
inline constexpr std::uint32_t spare_voice_slots = 8;
inline constexpr std::uint32_t total_voice_slots = max_active_voices + spare_voice_slots; // 40
inline constexpr std::uint32_t steal_fade_frames = 64;
inline constexpr std::uint32_t min_envelope_segment_frames = 16;

// ============================================================================
// 1. Seeded integer random generator (SplitMix64)
// Seeded from absolute start frame and MIDI pitch, never ProcessorEvent::occurrence.
// ============================================================================
struct SeededRandom {
    std::uint64_t state{0x9e3779b97f4a7c15ull};

    static constexpr std::uint64_t mix64(std::uint64_t z) noexcept {
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31);
    }

    static constexpr std::uint64_t make_seed(std::uint64_t abs_start_frame, unsigned pitch,
                                             std::uint64_t salt = 0u) noexcept {
        const std::uint64_t mixed =
            mix64(abs_start_frame ^ 0x9e3779b97f4a7c15ull) ^
            mix64((static_cast<std::uint64_t>(pitch) << 32) | salt);
        return mixed == 0u ? 0x9e3779b97f4a7c15ull : mixed;
    }

    constexpr explicit SeededRandom(std::uint64_t seed = 0x9e3779b97f4a7c15ull) noexcept
        : state(seed) {}

    static constexpr SeededRandom for_note(std::uint64_t abs_start_frame, unsigned pitch,
                                           std::uint64_t salt = 0u) noexcept {
        return SeededRandom(make_seed(abs_start_frame, pitch, salt));
    }

    constexpr std::uint64_t next_u64() noexcept {
        state += 0x9e3779b97f4a7c15ull;
        return mix64(state);
    }

    constexpr std::uint32_t next_u32() noexcept {
        return static_cast<std::uint32_t>(next_u64() >> 32);
    }

    constexpr float next_unit() noexcept {
        return static_cast<float>(next_u64() >> 40) * (1.0f / 16777216.0f);
    }

    constexpr float next_bipolar() noexcept {
        return next_unit() * 2.0f - 1.0f;
    }

    static constexpr float hash_bipolar(std::uint64_t seed, std::uint64_t index) noexcept {
        const std::uint64_t h = mix64(seed ^ mix64(index + 0x9e3779b97f4a7c15ull));
        return static_cast<float>(h >> 40) * (1.0f / 8388608.0f) - 1.0f;
    }
};

// ============================================================================
// 2. Closed-form exponential ADSR envelope (section 6.3)
// Exact segment duration >= 16 frames; value independent of time subdivision;
// release starts from current value and reaches exact 0.0f at segment end.
// ============================================================================
struct Envelope {
    enum class Stage : std::uint8_t { idle = 0, attack, decay, sustain, release, done };

    Stage stage{Stage::idle};
    std::uint64_t stage_frame{0};
    float start_value{0.0f};
    float current_value{0.0f};
    bool end_on_zero_sustain{false};

    static std::uint64_t segment_frames(float ms, unsigned rate) noexcept {
        const double raw = std::round(static_cast<double>(ms) * static_cast<double>(rate) / 1000.0);
        const auto frames = raw > 0.0 ? static_cast<std::uint64_t>(raw) : 0ull;
        return std::max<std::uint64_t>(min_envelope_segment_frames, frames);
    }

    static float exp_segment(float v0, float v1, std::uint64_t frame, std::uint64_t duration, double alpha) noexcept {
        if (frame == 0u) return v0;
        if (frame >= duration) return v1;
        const double u = static_cast<double>(frame) / static_cast<double>(duration);
        const double denom = 1.0 - std::exp(-alpha);
        const double curve = (1.0 - std::exp(-alpha * u)) / denom;
        return static_cast<float>(static_cast<double>(v0) + (static_cast<double>(v1) - static_cast<double>(v0)) * curve);
    }

    void reset() noexcept {
        stage = Stage::idle;
        stage_frame = 0;
        start_value = 0.0f;
        current_value = 0.0f;
    }

    void trigger(bool from_current = false, bool finish_on_zero_sustain = false) noexcept {
        end_on_zero_sustain = finish_on_zero_sustain;
        start_value = from_current ? current_value : 0.0f;
        current_value = start_value;
        stage = Stage::attack;
        stage_frame = 0;
    }

    void release(const EnvPatch& params, unsigned rate) noexcept {
        if (stage == Stage::idle || stage == Stage::done) return;
        current_value = evaluate(params, rate);
        start_value = current_value;
        stage = Stage::release;
        stage_frame = 0;
    }

    float evaluate(const EnvPatch& params, unsigned rate) const noexcept {
        constexpr double attack_alpha = 4.0;
        constexpr double decay_alpha = 6.907755278982137; // ln(1000) -> -60 dB curvature
        switch (stage) {
        case Stage::idle:
        case Stage::done:
            return 0.0f;
        case Stage::attack:
            return exp_segment(start_value, 1.0f, stage_frame, segment_frames(params.attack_ms, rate), attack_alpha);
        case Stage::decay:
            return exp_segment(start_value, params.sustain, stage_frame, segment_frames(params.decay_ms, rate), decay_alpha);
        case Stage::sustain:
            return params.sustain;
        case Stage::release:
            return exp_segment(start_value, 0.0f, stage_frame, segment_frames(params.release_ms, rate), decay_alpha);
        }
        return 0.0f;
    }

    float advance(std::uint64_t frames, const EnvPatch& params, unsigned rate) noexcept {
        std::uint64_t remaining = frames;
        while (remaining > 0u) {
            if (stage == Stage::idle || stage == Stage::done) {
                current_value = 0.0f;
                return 0.0f;
            }
            if (stage == Stage::sustain) {
                stage_frame += remaining;
                remaining = 0;
                current_value = params.sustain;
                return current_value;
            }
            const std::uint64_t dur =
                stage == Stage::attack ? segment_frames(params.attack_ms, rate)
                : stage == Stage::decay ? segment_frames(params.decay_ms, rate)
                : segment_frames(params.release_ms, rate);
            const std::uint64_t left_in_stage = stage_frame < dur ? (dur - stage_frame) : 0u;
            if (remaining < left_in_stage) {
                stage_frame += remaining;
                remaining = 0;
                break;
            }
            remaining -= left_in_stage;
            stage_frame = 0;
            if (stage == Stage::attack) {
                start_value = 1.0f;
                stage = Stage::decay;
            } else if (stage == Stage::decay) {
                if (end_on_zero_sustain && params.sustain <= 0.0f) {
                    stage = Stage::done;
                    start_value = 0.0f;
                    current_value = 0.0f;
                    return 0.0f;
                }
                start_value = params.sustain;
                stage = Stage::sustain;
            } else if (stage == Stage::release) {
                stage = Stage::done;
                start_value = 0.0f;
                current_value = 0.0f;
                return 0.0f;
            }
        }
        current_value = evaluate(params, rate);
        return current_value;
    }

    bool is_done() const noexcept { return stage == Stage::done || stage == Stage::idle; }
};

// ============================================================================
// 3. LFO (section 5 & 6.3)
// Six shapes, per-note or shared phase, fade-in (per-note), free rate or tempo division.
// ============================================================================
inline constexpr std::array<std::uint32_t, 18> lfo_division_ticks{
    15360u, // 4 bars
    7680u,  // 2 bars
    3840u,  // 1 bar
    2880u,  // 1/2.
    1920u,  // 1/2
    1440u,  // 1/4.
    1280u,  // 1/2T
    960u,   // 1/4
    720u,   // 1/8.
    640u,   // 1/4T
    480u,   // 1/8
    360u,   // 1/16.
    320u,   // 1/8T
    240u,   // 1/16
    180u,   // 1/32.
    160u,   // 1/16T
    120u,   // 1/32
    80u,    // 1/32T
};

inline double lfo_frequency_hz(const LfoPatch& params, unsigned milli_bpm, float rate_mod_octaves = 0.0f) noexcept {
    double base_hz = 0.0;
    if (params.sync) {
        const auto idx = static_cast<std::size_t>(params.division);
        const double div_ticks = static_cast<double>(lfo_division_ticks[idx < lfo_division_ticks.size() ? idx : 7u]);
        // ticks_per_second = (milli_bpm / 60000) * 960 = milli_bpm * 0.016
        const double ticks_per_sec = static_cast<double>(milli_bpm) * (960.0 / 60000.0);
        base_hz = ticks_per_sec / div_ticks;
    } else {
        base_hz = static_cast<double>(params.rate_hz);
    }
    if (rate_mod_octaves != 0.0f) {
        const double clamped = std::clamp(static_cast<double>(rate_mod_octaves), -4.0, 4.0);
        base_hz *= std::exp2(clamped);
    }
    return base_hz;
}

inline float lfo_shape_value(LfoWave wave, double unwrapped_cycles, std::uint64_t random_seed) noexcept {
    const double cycle_floor = std::floor(unwrapped_cycles);
    const double p = unwrapped_cycles - cycle_floor; // [0, 1)
    switch (wave) {
    case LfoWave::sine:
        return static_cast<float>(std::sin(2.0 * std::numbers::pi * p));
    case LfoWave::triangle:
        if (p < 0.25) return static_cast<float>(4.0 * p);
        if (p < 0.75) return static_cast<float>(2.0 - 4.0 * p);
        return static_cast<float>(4.0 * p - 4.0);
    case LfoWave::ramp_up:
        return static_cast<float>(2.0 * p - 1.0);
    case LfoWave::ramp_down:
        return static_cast<float>(1.0 - 2.0 * p);
    case LfoWave::square:
        return p < 0.5 ? 1.0f : -1.0f;
    case LfoWave::random: {
        const auto cycle_index = static_cast<std::uint64_t>(static_cast<std::int64_t>(cycle_floor));
        return SeededRandom::hash_bipolar(random_seed, cycle_index);
    }
    }
    return 0.0f;
}

struct Lfo {
    double cycles{0.0};
    std::uint64_t age_frames{0};
    std::uint64_t random_seed{0x9e3779b97f4a7c15ull};

    void reset_per_note(std::uint64_t abs_start_frame, unsigned pitch, std::uint64_t lfo_index) noexcept {
        cycles = 0.0;
        age_frames = 0;
        random_seed = SeededRandom::make_seed(abs_start_frame, pitch, 0x100u + lfo_index);
    }

    void reset_shared(std::uint64_t lfo_index) noexcept {
        cycles = 0.0;
        age_frames = 0;
        random_seed = SeededRandom::mix64(0x5a170000ull + lfo_index);
    }

    void anchor_shared(std::uint64_t abs_frame, std::int64_t tick_value, const LfoPatch& params, unsigned rate) noexcept {
        if (params.sync) {
            const auto idx = static_cast<std::size_t>(params.division);
            const double div_ticks = static_cast<double>(lfo_division_ticks[idx < lfo_division_ticks.size() ? idx : 7u]);
            cycles = static_cast<double>(tick_value) / div_ticks;
        } else {
            cycles = (static_cast<double>(abs_frame) / static_cast<double>(rate)) * static_cast<double>(params.rate_hz);
        }
    }

    // Stateless shared evaluation directly from absolute frame (free) or musical tick (synced).
    static float evaluate_shared_stateless(std::uint64_t abs_frame, std::int64_t tick_value,
                                           const LfoPatch& params, unsigned rate, std::uint64_t lfo_index) noexcept {
        double c = 0.0;
        if (params.sync) {
            const auto idx = static_cast<std::size_t>(params.division);
            const double div_ticks = static_cast<double>(lfo_division_ticks[idx < lfo_division_ticks.size() ? idx : 7u]);
            c = static_cast<double>(tick_value) / div_ticks;
        } else {
            c = (static_cast<double>(abs_frame) / static_cast<double>(rate)) * static_cast<double>(params.rate_hz);
        }
        const std::uint64_t seed = SeededRandom::mix64(0x5a170000ull + lfo_index);
        return lfo_shape_value(params.wave, c + static_cast<double>(params.phase), seed);
    }

    float fade_gain(const LfoPatch& params, unsigned rate) const noexcept {
        if (params.scope == LfoScope::shared || params.fade_ms <= 0.0f) return 1.0f;
        const double fade_frames = static_cast<double>(params.fade_ms) * static_cast<double>(rate) / 1000.0;
        if (fade_frames <= 0.0) return 1.0f;
        const double ratio = static_cast<double>(age_frames) / fade_frames;
        return ratio >= 1.0 ? 1.0f : static_cast<float>(ratio);
    }

    float value(const LfoPatch& params, unsigned rate) const noexcept {
        const float raw = lfo_shape_value(params.wave, cycles + static_cast<double>(params.phase), random_seed);
        return raw * fade_gain(params, rate);
    }

    void advance(std::uint64_t frames, const LfoPatch& params, unsigned rate, unsigned milli_bpm,
                 float rate_mod_octaves = 0.0f) noexcept {
        const double hz = lfo_frequency_hz(params, milli_bpm, rate_mod_octaves);
        cycles += (static_cast<double>(frames) / static_cast<double>(rate)) * hz;
        age_frames += frames;
    }
};

// ============================================================================
// 4. Voice Allocator pure state machine (section 8)
// 32 active voices + 8 spare fading slots = 40 slots total.
// ============================================================================
enum class VoiceActionKind : std::uint8_t {
    start,          // Start a fresh voice in `slot`
    retrigger_mono, // Mono retrigger in `slot`: keep voice, restart envelopes from current value, glide if `glide`
    change_pitch,   // Legato pitch change in `slot`: keep envelopes and phase, glide if `glide`
    release,        // Enter release stage on `slot`
    fade,           // Enter 64-frame steal/excess fade on `slot`
    kill,           // Immediately free a fading spare slot when all 8 spares are full
};

struct VoiceAction {
    VoiceActionKind kind{VoiceActionKind::start};
    std::uint32_t slot{0};
    unsigned pitch{60};
    unsigned velocity{100};
    std::uint64_t occurrence{0};
    bool glide{false};
};

struct VoiceActionList {
    std::array<VoiceAction, total_voice_slots * 2> items{};
    std::size_t count{0};

    void push(const VoiceAction& a) noexcept {
        if (count < items.size()) items[count++] = a;
    }

    const VoiceAction* begin() const noexcept { return items.data(); }
    const VoiceAction* end() const noexcept { return items.data() + count; }
    bool empty() const noexcept { return count == 0u; }
    std::size_t size() const noexcept { return count; }
    const VoiceAction& operator[](std::size_t i) const noexcept { return items[i]; }
};

class VoiceAllocator {
public:
    enum class SlotState : std::uint8_t { free = 0, held, sustained, released, fading };

    struct SlotInfo {
        SlotState state{SlotState::free};
        unsigned pitch{0};
        unsigned velocity{0};
        std::uint64_t occurrence{0};
        std::uint64_t start_seq{0};
        float amplitude{0.0f};
        std::uint32_t fade_remaining{0};
    };

    void reset() noexcept;
    VoiceActionList configure(PlayMode mode, std::int32_t voice_limit) noexcept;
    VoiceActionList note_on(unsigned pitch, unsigned velocity, std::uint64_t occurrence) noexcept;
    VoiceActionList note_off(unsigned pitch, std::uint64_t occurrence) noexcept;
    VoiceActionList set_sustain(bool down) noexcept;

    void set_amplitude(std::uint32_t slot, float amplitude) noexcept;
    void finish_slot(std::uint32_t slot) noexcept;
    void advance_fades(std::uint32_t frames) noexcept;

    std::uint32_t active_count() const noexcept;  // held + sustained + released (<= effective limit <= 32)
    std::uint32_t fading_count() const noexcept;  // fading spares (<= 8)
    std::uint32_t occupied_count() const noexcept; // active + fading (<= 40)
    const SlotInfo& slot(std::uint32_t index) const noexcept { return slots_[index]; }
    PlayMode play_mode() const noexcept { return mode_; }
    std::int32_t voice_limit() const noexcept { return voice_limit_; }
    bool sustain_down() const noexcept { return sustain_down_; }

private:
    struct HeldKey {
        unsigned pitch{0};
        unsigned velocity{0};
        std::uint64_t occurrence{0};
    };

    std::uint32_t lowest_free_slot() const noexcept;
    std::uint32_t pick_poly_victim() const noexcept;
    std::uint32_t pick_fading_spare_to_kill() const noexcept;
    std::uint32_t find_mono_slot() const noexcept;
    void transition_to_fade(std::uint32_t victim, VoiceActionList& out) noexcept;
    void push_held_key(unsigned pitch, unsigned velocity, std::uint64_t occurrence) noexcept;
    bool remove_held_key(std::uint64_t occurrence) noexcept;

    std::array<SlotInfo, total_voice_slots> slots_{};
    std::array<HeldKey, 64> held_stack_{};
    std::size_t held_stack_size_{0};
    PlayMode mode_{PlayMode::poly};
    std::int32_t voice_limit_{16};
    std::uint64_t next_seq_{1};
    bool has_last_mono_pitch_{false};
    bool sustain_down_{false};
};

} // namespace kj::native::wave_synth_detail
