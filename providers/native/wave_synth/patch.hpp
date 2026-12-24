#pragma once

#include <kj/devices.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

namespace kj::native::wave_synth_detail {

inline constexpr std::size_t parameter_count = 111;
inline constexpr std::size_t table_level_count = 24;
inline constexpr std::size_t osc_count = 3;
inline constexpr std::size_t lfo_count = 2;
inline constexpr std::size_t mod_slot_count = 8;

struct TableLevel {
    const float* samples{};
    std::uint32_t log2_size{};
};

struct WaveTables {
    std::array<TableLevel, table_level_count> levels{};
};

enum class WaveShape : std::uint8_t {
    sine = 0,
    triangle = 1,
    saw = 2,
    pulse = 3,
    user = 4,
};

enum class SubWave : std::uint8_t {
    sine = 0,
    square = 1,
};

enum class FilterType : std::uint8_t {
    off = 0,
    low_12 = 1,
    low_24 = 2,
    band_12 = 3,
    high_12 = 4,
    notch = 5,
};

enum class LfoWave : std::uint8_t {
    sine = 0,
    triangle = 1,
    ramp_up = 2,
    ramp_down = 3,
    square = 4,
    random = 5,
};

enum class LfoScope : std::uint8_t {
    per_note = 0,
    shared = 1,
};

enum class LfoDivision : std::uint8_t {
    bars_4 = 0,
    bars_2 = 1,
    bar_1 = 2,
    half_dotted = 3,
    half = 4,
    quarter_dotted = 5,
    half_triplet = 6,
    quarter = 7,
    eighth_dotted = 8,
    quarter_triplet = 9,
    eighth = 10,
    sixteenth_dotted = 11,
    eighth_triplet = 12,
    sixteenth = 13,
    thirtysecond_dotted = 14,
    sixteenth_triplet = 15,
    thirtysecond = 16,
    thirtysecond_triplet = 17,
};

enum class ModSource : std::uint8_t {
    off = 0,
    env2 = 1,
    env3 = 2,
    lfo1 = 3,
    lfo2 = 4,
    velocity = 5,
    key = 6,
    random = 7,
    mod_wheel = 8,
    pressure = 9,
};

enum class ModTarget : std::uint8_t {
    all_pitch = 0,
    osc1_pitch = 1,
    osc2_pitch = 2,
    osc3_pitch = 3,
    osc1_level = 4,
    osc2_level = 5,
    osc3_level = 6,
    osc1_shape = 7,
    osc2_shape = 8,
    osc3_shape = 9,
    all_detune = 10,
    pm_3_2 = 11,
    pm_3_1 = 12,
    pm_2_1 = 13,
    filter_cutoff = 14,
    filter_resonance = 15,
    pan = 16,
    amplitude = 17,
    lfo1_rate = 18,
    lfo2_rate = 19,
};

enum class PlayMode : std::uint8_t {
    poly = 0,
    mono = 1,
    legato = 2,
};

struct OscPatch {
    bool on{false};
    WaveShape wave{WaveShape::saw};
    float width{0.5f};       // 0.01..0.99 (duty cycle fraction)
    float position{0.0f};    // 0..1 (morph position across user waves)
    std::int32_t coarse{0};  // -48..48 st
    float fine{0.0f};        // -100..100 ct
    float level{0.64f};      // (percent / 100)^2 amplitude
    float pan{0.0f};         // -1..1
    std::int32_t unison{1};  // 1..8
    float detune{12.0f};     // 0..100 ct
    float spread{0.5f};      // 0..1
    float phase{0.0f};       // 0..1 cycles
    bool free_phase{false};
};

struct SubPatch {
    float level{0.0f};       // (percent / 100)^2 amplitude
    SubWave wave{SubWave::sine};
    std::int32_t octave{-1}; // -1 or -2
    bool direct{false};
};

struct NoisePatch {
    float level{0.0f};       // (percent / 100)^2 amplitude
    float color{0.0f};       // 0..1 (white to dark)
};

struct FilterPatch {
    FilterType type{FilterType::low_12};
    float cutoff_hz{20000.0f}; // 20..20000 Hz
    float resonance{0.1f};     // 0..1 (maps logarithmically to Q 0.5..20)
    float drive_db{0.0f};      // 0..24 dB
    float key_track{0.0f};     // 0..1
    float env_st{0.0f};        // -96..96 st
};

struct EnvPatch {
    float attack_ms{2.0f};     // 0..10000 ms
    float decay_ms{300.0f};    // 0..10000 ms
    float sustain{0.8f};       // 0..1
    float release_ms{200.0f};  // 0..10000 ms
};

struct LfoPatch {
    LfoWave wave{LfoWave::sine};
    bool sync{false};
    float rate_hz{2.0f};       // 0.01..40 Hz
    LfoDivision division{LfoDivision::quarter};
    LfoScope scope{LfoScope::per_note};
    float phase{0.0f};         // 0..1 cycles
    float fade_ms{0.0f};       // 0..5000 ms
};

struct ModSlotPatch {
    ModSource source{ModSource::off};
    ModTarget target{ModTarget::filter_cutoff};
    float amount{0.0f};        // -1..1
};

struct Patch {
    std::array<OscPatch, osc_count> osc{};
    float pm_3_2{0.0f};        // 2 * (percent / 100)^2 cycles peak
    float pm_3_1{0.0f};
    float pm_2_1{0.0f};
    SubPatch sub{};
    NoisePatch noise{};
    FilterPatch filter{};
    EnvPatch amp{};
    EnvPatch env2{};
    EnvPatch env3{};
    float amp_velocity{0.6f};  // 0..1
    std::array<LfoPatch, lfo_count> lfo{};
    std::array<ModSlotPatch, mod_slot_count> mod{};
    PlayMode play_mode{PlayMode::poly};
    std::int32_t voices{16};   // 1..32
    float glide_ms{0.0f};      // 0..2000 ms
    float tune_ct{0.0f};       // -100..100 ct
    float level_db{-12.0f};    // -60..12 dB
    float output_gain{0.25118864f};
    std::int32_t bend_range{2}; // 0..48 st
};

static_assert(std::is_trivially_copyable_v<Patch>);

inline float resonance_to_q(float normalized) noexcept {
    const float clamped = normalized < 0.0f ? 0.0f : (normalized > 1.0f ? 1.0f : normalized);
    return 0.5f * std::pow(40.0f, clamped);
}

inline float level_db_to_gain(float db) noexcept {
    return db <= -60.0f ? 0.0f : std::pow(10.0f, db / 20.0f);
}

inline float percent_to_amplitude(double percent) noexcept {
    const float norm = static_cast<float>(percent / 100.0);
    return norm * norm;
}

inline float percent_to_pm_cycles(double percent) noexcept {
    const float norm = static_cast<float>(percent / 100.0);
    return 2.0f * norm * norm;
}

std::span<const ParameterDescriptor> parameter_descriptors() noexcept;
Patch patch_from_state(const DeviceState& state);
bool apply_parameter(Patch& patch, std::size_t index, const ParameterValue& value) noexcept;
std::size_t find_parameter_index(std::string_view id) noexcept; // parameter_count if not found
void validate_state(const DeviceState& state);

} // namespace kj::native::wave_synth_detail
