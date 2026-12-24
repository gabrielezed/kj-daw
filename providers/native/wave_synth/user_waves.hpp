#pragma once

#include "tables.hpp"

#include <kj/devices.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace kj::native::wave_synth_detail {

inline constexpr std::size_t max_user_waves = 8;
inline constexpr std::size_t user_wave_points = 256;
inline constexpr std::size_t user_wave_harmonics = 128;
inline constexpr std::int16_t user_wave_point_limit = 1000;
inline constexpr std::uint8_t user_wave_state_version = 1;

enum class UserWaveForm : std::uint8_t {
    points = 0,
    harmonics = 1,
};

struct UserWaveHarmonic {
    double amplitude{0.0}; // 0..1
    double phase_deg{0.0}; // 0..360 deg
};

struct UserWave {
    UserWaveForm form{UserWaveForm::harmonics};
    std::array<std::int16_t, user_wave_points> points{};
    std::array<UserWaveHarmonic, user_wave_harmonics> harmonics{};
};

struct UserWaveBank {
    std::size_t count{2}; // 1..8
    std::array<UserWave, max_user_waves> waves{};
};

// Default bank matching an empty opaque state: 2 waves (Sine, Saw).
UserWaveBank default_user_wave_bank() noexcept;

// Factory shapes represented in harmonics form (128 harmonics).
UserWave make_factory_user_wave(std::int32_t factory_shape) noexcept;

// Lossless conversion helpers between stored forms.
void convert_user_wave_to_points(UserWave& wave);
void convert_user_wave_to_harmonics(UserWave& wave);
std::array<std::int16_t, user_wave_points> user_wave_as_points(const UserWave& wave);
std::array<UserWaveHarmonic, user_wave_harmonics> user_wave_as_harmonics(const UserWave& wave);

// Strict binary serialization/deserialization for DeviceState::opaque.
// Empty blob decodes to default_user_wave_bank(). Malformed bytes throw Error(ErrorCode::invalid, ...).
DeviceBlob encode_user_waves(const UserWaveBank& bank);
UserWaveBank decode_user_waves(const DeviceBlob& blob);
void validate_user_waves(const DeviceBlob& blob);

// Builds 24-level band-limited wavetables from a user wave (call only in prepare(), never in process()).
std::shared_ptr<const OwnedWave> build_user_wave_tables(unsigned rate, const UserWave& wave);

// Section 10 provider-defined operations for user waves.
std::span<const DeviceOperation> user_wave_operations() noexcept;

} // namespace kj::native::wave_synth_detail
