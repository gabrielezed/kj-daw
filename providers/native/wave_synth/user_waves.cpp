#include "patches.hpp"
#include "user_waves.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <vector>

namespace kj::native::wave_synth_detail {
namespace {

using Complex = std::complex<double>;

constexpr std::array<std::uint8_t, 4> state_magic{'K', 'J', 'W', 'S'};
constexpr std::size_t header_bytes = 6;
constexpr std::size_t points_payload_bytes = user_wave_points * sizeof(std::int16_t);
constexpr std::size_t harmonics_payload_bytes = user_wave_harmonics * 2u * sizeof(double);

void fft_radix2_local(std::span<Complex> data, bool inverse) noexcept {
    const std::size_t n = data.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[i], data[j]);
    }
    const double sign = inverse ? 1.0 : -1.0;
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double angle = sign * (2.0 * std::numbers::pi / static_cast<double>(len));
        const Complex wlen(std::cos(angle), std::sin(angle));
        const std::size_t half = len >> 1;
        for (std::size_t i = 0; i < n; i += len) {
            Complex w(1.0, 0.0);
            for (std::size_t j = 0; j < half; ++j) {
                const Complex u = data[i + j];
                const Complex v = data[i + j + half] * w;
                data[i + j] = u + v;
                data[i + j + half] = u - v;
                w *= wlen;
            }
        }
    }
}

void write_u16_le(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xffu));
    out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xffu));
}

void write_u64_le(std::vector<std::uint8_t>& out, std::uint64_t v) {
    for (unsigned shift = 0; shift < 64u; shift += 8u)
        out.push_back(static_cast<std::uint8_t>((v >> shift) & 0xffu));
}

std::uint16_t read_u16_le(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[offset]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[offset + 1u]) << 8u));
}

std::uint64_t read_u64_le(std::span<const std::uint8_t> bytes, std::size_t offset) noexcept {
    std::uint64_t v = 0;
    for (unsigned i = 0; i < 8u; ++i)
        v |= static_cast<std::uint64_t>(bytes[offset + i]) << (i * 8u);
    return v;
}

double clean_zero(double v) noexcept {
    return v == 0.0 ? 0.0 : v;
}

double wrap_degrees(double deg) noexcept {
    if (!std::isfinite(deg)) return 0.0;
    double wrapped = std::fmod(deg, 360.0);
    if (wrapped < 0.0) wrapped += 360.0;
    if (wrapped >= 360.0 || wrapped == 0.0) wrapped = 0.0;
    return wrapped;
}

// Extracts 128 unnormalized Fourier harmonics (in radians) from 256 cycle points, removing DC.
std::array<Harmonic, user_wave_harmonics> points_to_fft_harmonics(
    const std::array<std::int16_t, user_wave_points>& points) noexcept {
    std::array<Harmonic, user_wave_harmonics> out{};
    double sum = 0.0;
    for (const std::int16_t p : points) sum += static_cast<double>(p);
    const double mean = sum / static_cast<double>(user_wave_points);

    std::array<Complex, user_wave_points> buf{};
    double ac_peak = 0.0;
    for (std::size_t n = 0; n < user_wave_points; ++n) {
        const double centered = (static_cast<double>(points[n]) - mean) / static_cast<double>(user_wave_point_limit);
        ac_peak = std::max(ac_peak, std::abs(centered));
        buf[n] = Complex(centered, 0.0);
    }
    if (ac_peak <= 1e-12) return out;

    fft_radix2_local(buf, false);

    const double inv_n = 1.0 / static_cast<double>(user_wave_points);
    const double noise_floor = 1e-10 * ac_peak;
    for (std::size_t k = 1; k < user_wave_harmonics; ++k) {
        const double re = buf[k].real();
        const double im = buf[k].imag();
        const double amp = (2.0 * inv_n) * std::hypot(re, im);
        if (amp > noise_floor) {
            out[k - 1u] = Harmonic{amp, std::atan2(re, -im)};
        }
    }
    // Bin 128 is Nyquist: purely real cosine (-1)^n = sin(pi*n + pi/2).
    const double nyq_re = buf[user_wave_harmonics].real();
    const double nyq_amp = inv_n * std::abs(nyq_re);
    if (nyq_amp > noise_floor) {
        out[user_wave_harmonics - 1u] = Harmonic{
            nyq_amp, nyq_re >= 0.0 ? (0.5 * std::numbers::pi) : (1.5 * std::numbers::pi)};
    }
    return out;
}

constexpr std::array<ParameterChoice, 2> form_choices{{
    {0, "Points"},
    {1, "Harmonics"},
}};

constexpr std::array<ParameterChoice, 2> harmonics_part_choices{{
    {0, "Amplitudes"},
    {1, "Phases"},
}};

constexpr std::array<ParameterChoice, 5> copy_source_choices{{
    {0, "Sine"},
    {1, "Triangle"},
    {2, "Saw"},
    {3, "Square"},
    {4, "Wave"},
}};

constexpr ParameterDescriptor make_int_field(std::string_view id, std::string_view label, std::string_view unit,
                                             std::int32_t minimum, std::int32_t maximum, std::int32_t initial,
                                             std::string_view description = {}) {
    ParameterDescriptor d{};
    d.id = id;
    d.label = label;
    d.unit = unit;
    d.kind = ParameterKind::integer;
    d.minimum = static_cast<double>(minimum);
    d.maximum = static_cast<double>(maximum);
    d.step = 1.0;
    d.initial = initial;
    d.description = description;
    d.automatable = false;
    d.scale = ParameterScale::linear;
    return d;
}

constexpr ParameterDescriptor make_cont_field(std::string_view id, std::string_view label, std::string_view unit,
                                              double minimum, double maximum, double step, double initial,
                                              std::string_view description = {}) {
    ParameterDescriptor d{};
    d.id = id;
    d.label = label;
    d.unit = unit;
    d.kind = ParameterKind::continuous;
    d.minimum = minimum;
    d.maximum = maximum;
    d.step = step;
    d.initial = initial;
    d.description = description;
    d.automatable = false;
    d.scale = ParameterScale::linear;
    return d;
}

constexpr ParameterDescriptor make_choice_field(std::string_view id, std::string_view label,
                                                std::span<const ParameterChoice> choices, std::int32_t initial,
                                                std::string_view description = {}) {
    ParameterDescriptor d{};
    d.id = id;
    d.label = label;
    d.unit = "";
    d.kind = ParameterKind::choice;
    d.minimum = static_cast<double>(choices.front().value);
    d.maximum = static_cast<double>(choices.back().value);
    d.step = 1.0;
    d.initial = initial;
    d.choices = choices;
    d.description = description;
    d.automatable = false;
    d.scale = ParameterScale::normalized;
    return d;
}

constexpr std::array set_points_args{
    make_int_field("wave", "Wave", "", 0, 7, 0, "Zero-based user wave index"),
    make_int_field("first", "First Point", "", 0, 255, 0, "Zero-based index of the first point"),
    make_int_field("count", "Count", "", 1, 8, 1, "Number of points to write (1 to 8)"),
    make_int_field("p0", "Point 0", "", -1000, 1000, 0),
    make_int_field("p1", "Point 1", "", -1000, 1000, 0),
    make_int_field("p2", "Point 2", "", -1000, 1000, 0),
    make_int_field("p3", "Point 3", "", -1000, 1000, 0),
    make_int_field("p4", "Point 4", "", -1000, 1000, 0),
    make_int_field("p5", "Point 5", "", -1000, 1000, 0),
    make_int_field("p6", "Point 6", "", -1000, 1000, 0),
    make_int_field("p7", "Point 7", "", -1000, 1000, 0),
};

constexpr std::array set_harmonics_args{
    make_int_field("wave", "Wave", "", 0, 7, 0, "Zero-based user wave index"),
    make_int_field("first", "First Harmonic", "", 0, 127, 0, "Zero-based harmonic index (0 is the fundamental)"),
    make_int_field("count", "Count", "", 1, 8, 1, "Number of harmonics to write (1 to 8)"),
    make_cont_field("a0", "Amplitude 0", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a1", "Amplitude 1", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a2", "Amplitude 2", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a3", "Amplitude 3", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a4", "Amplitude 4", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a5", "Amplitude 5", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a6", "Amplitude 6", "", 0.0, 1.0, 0.0001, 0.0),
    make_cont_field("a7", "Amplitude 7", "", 0.0, 1.0, 0.0001, 0.0),
};

constexpr std::array set_phases_args{
    make_int_field("wave", "Wave", "", 0, 7, 0, "Zero-based user wave index"),
    make_int_field("first", "First Harmonic", "", 0, 127, 0, "Zero-based harmonic index (0 is the fundamental)"),
    make_int_field("count", "Count", "", 1, 8, 1, "Number of harmonic phases to write (1 to 8)"),
    make_cont_field("p0", "Phase 0", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p1", "Phase 1", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p2", "Phase 2", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p3", "Phase 3", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p4", "Phase 4", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p5", "Phase 5", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p6", "Phase 6", "deg", 0.0, 360.0, 0.01, 0.0),
    make_cont_field("p7", "Phase 7", "deg", 0.0, 360.0, 0.01, 0.0),
};

constexpr std::array copy_args{
    make_int_field("wave", "Destination Wave", "", 0, 7, 0, "Zero-based destination user wave index"),
    make_choice_field("source", "Source", copy_source_choices, 0, "Factory shape or another user wave"),
    make_int_field("from", "Source Wave", "", 0, 7, 0, "Zero-based source user wave index when source is Wave"),
};

constexpr std::array set_count_args{
    make_int_field("count", "Wave Count", "", 1, 8, 2, "Number of user waves in the wavetable bank (1 to 8)"),
};

constexpr std::array read_points_args{
    make_int_field("wave", "Wave", "", 0, 7, 0, "Zero-based user wave index"),
    make_int_field("first", "First Point", "", 0, 248, 0, "Zero-based starting index (0 to 248)"),
};

constexpr std::array read_points_results{
    make_choice_field("form", "Stored Form", form_choices, 0, "How this wave is stored internally"),
    make_int_field("waves", "Wave Count", "", 1, 8, 2, "Active user wave count"),
    make_int_field("p0", "Point 0", "", -1000, 1000, 0),
    make_int_field("p1", "Point 1", "", -1000, 1000, 0),
    make_int_field("p2", "Point 2", "", -1000, 1000, 0),
    make_int_field("p3", "Point 3", "", -1000, 1000, 0),
    make_int_field("p4", "Point 4", "", -1000, 1000, 0),
    make_int_field("p5", "Point 5", "", -1000, 1000, 0),
    make_int_field("p6", "Point 6", "", -1000, 1000, 0),
    make_int_field("p7", "Point 7", "", -1000, 1000, 0),
};

constexpr std::array read_harmonics_args{
    make_int_field("wave", "Wave", "", 0, 7, 0, "Zero-based user wave index"),
    make_int_field("first", "First Harmonic", "", 0, 120, 0, "Zero-based starting harmonic index (0 to 120)"),
    make_choice_field("part", "Component", harmonics_part_choices, 0,
                      "Selects harmonic amplitudes (0 to 1) or phases (0 to 360 deg)"),
};

constexpr std::array read_harmonics_results{
    make_choice_field("form", "Stored Form", form_choices, 1, "How this wave is stored internally"),
    make_int_field("waves", "Wave Count", "", 1, 8, 2, "Active user wave count"),
    make_cont_field("v0", "Value 0", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v1", "Value 1", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v2", "Value 2", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v3", "Value 3", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v4", "Value 4", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v5", "Value 5", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v6", "Value 6", "", 0.0, 360.0, 0.0001, 0.0),
    make_cont_field("v7", "Value 7", "", 0.0, 360.0, 0.0001, 0.0),
};

std::size_t checked_wave_index(const UserWaveBank& bank, std::int32_t raw) {
    if (raw < 0 || static_cast<std::size_t>(raw) >= bank.count)
        throw Error(ErrorCode::invalid, "Wave index exceeds the active user wave count");
    return static_cast<std::size_t>(raw);
}

DeviceState op_wave_set_points(const DeviceOperationContext& ctx) {
    auto bank = decode_user_waves(ctx.state.opaque);
    const std::size_t wave_idx = checked_wave_index(bank, std::get<std::int32_t>(ctx.arguments[0].value));
    const std::int32_t first = std::get<std::int32_t>(ctx.arguments[1].value);
    const std::int32_t count = std::get<std::int32_t>(ctx.arguments[2].value);
    if (first < 0 || count < 1 || count > 8 ||
        static_cast<std::size_t>(first) + static_cast<std::size_t>(count) > user_wave_points) {
        throw Error(ErrorCode::invalid, "Point range exceeds 256 points");
    }

    UserWave& wave = bank.waves[wave_idx];
    if (wave.form != UserWaveForm::points) convert_user_wave_to_points(wave);
    for (std::int32_t i = 0; i < count; ++i) {
        const std::int32_t val = std::get<std::int32_t>(ctx.arguments[3u + static_cast<std::size_t>(i)].value);
        wave.points[static_cast<std::size_t>(first + i)] = static_cast<std::int16_t>(val);
    }

    DeviceState next = ctx.state;
    next.opaque = encode_user_waves(bank);
    return next;
}

DeviceState op_wave_set_harmonics(const DeviceOperationContext& ctx) {
    auto bank = decode_user_waves(ctx.state.opaque);
    const std::size_t wave_idx = checked_wave_index(bank, std::get<std::int32_t>(ctx.arguments[0].value));
    const std::int32_t first = std::get<std::int32_t>(ctx.arguments[1].value);
    const std::int32_t count = std::get<std::int32_t>(ctx.arguments[2].value);
    if (first < 0 || count < 1 || count > 8 ||
        static_cast<std::size_t>(first) + static_cast<std::size_t>(count) > user_wave_harmonics) {
        throw Error(ErrorCode::invalid, "Harmonic range exceeds 128 harmonics");
    }

    UserWave& wave = bank.waves[wave_idx];
    if (wave.form != UserWaveForm::harmonics) convert_user_wave_to_harmonics(wave);
    for (std::int32_t i = 0; i < count; ++i) {
        const double val = std::get<double>(ctx.arguments[3u + static_cast<std::size_t>(i)].value);
        wave.harmonics[static_cast<std::size_t>(first + i)].amplitude = clean_zero(val);
    }

    DeviceState next = ctx.state;
    next.opaque = encode_user_waves(bank);
    return next;
}

DeviceState op_wave_set_phases(const DeviceOperationContext& ctx) {
    auto bank = decode_user_waves(ctx.state.opaque);
    const std::size_t wave_idx = checked_wave_index(bank, std::get<std::int32_t>(ctx.arguments[0].value));
    const std::int32_t first = std::get<std::int32_t>(ctx.arguments[1].value);
    const std::int32_t count = std::get<std::int32_t>(ctx.arguments[2].value);
    if (first < 0 || count < 1 || count > 8 ||
        static_cast<std::size_t>(first) + static_cast<std::size_t>(count) > user_wave_harmonics) {
        throw Error(ErrorCode::invalid, "Harmonic phase range exceeds 128 harmonics");
    }

    UserWave& wave = bank.waves[wave_idx];
    if (wave.form != UserWaveForm::harmonics) convert_user_wave_to_harmonics(wave);
    for (std::int32_t i = 0; i < count; ++i) {
        const double val = std::get<double>(ctx.arguments[3u + static_cast<std::size_t>(i)].value);
        wave.harmonics[static_cast<std::size_t>(first + i)].phase_deg = clean_zero(val);
    }

    DeviceState next = ctx.state;
    next.opaque = encode_user_waves(bank);
    return next;
}

DeviceState op_wave_copy(const DeviceOperationContext& ctx) {
    auto bank = decode_user_waves(ctx.state.opaque);
    const std::size_t dst_idx = checked_wave_index(bank, std::get<std::int32_t>(ctx.arguments[0].value));
    const std::int32_t source = std::get<std::int32_t>(ctx.arguments[1].value);
    const std::int32_t from = std::get<std::int32_t>(ctx.arguments[2].value);

    if (source == 4) {
        const std::size_t src_idx = checked_wave_index(bank, from);
        bank.waves[dst_idx] = bank.waves[src_idx];
    } else if (source >= 0 && source <= 3) {
        bank.waves[dst_idx] = make_factory_user_wave(source);
    } else {
        throw Error(ErrorCode::invalid, "Unknown wave copy source");
    }

    DeviceState next = ctx.state;
    next.opaque = encode_user_waves(bank);
    return next;
}

DeviceState op_wave_set_count(const DeviceOperationContext& ctx) {
    auto bank = decode_user_waves(ctx.state.opaque);
    const std::int32_t next_count_i = std::get<std::int32_t>(ctx.arguments[0].value);
    if (next_count_i < 1 || static_cast<std::size_t>(next_count_i) > max_user_waves)
        throw Error(ErrorCode::invalid, "User wave count must be between 1 and 8");
    const auto next_count = static_cast<std::size_t>(next_count_i);
    for (std::size_t i = bank.count; i < next_count; ++i)
        bank.waves[i] = make_factory_user_wave(0);
    bank.count = next_count;

    DeviceState next = ctx.state;
    next.opaque = encode_user_waves(bank);
    return next;
}

std::vector<DeviceParameter> op_wave_points(const DeviceOperationContext& ctx) {
    const auto bank = decode_user_waves(ctx.state.opaque);
    const std::size_t wave_idx = checked_wave_index(bank, std::get<std::int32_t>(ctx.arguments[0].value));
    const std::int32_t first = std::get<std::int32_t>(ctx.arguments[1].value);
    if (first < 0 || static_cast<std::size_t>(first) + 8u > user_wave_points)
        throw Error(ErrorCode::invalid, "Point read range exceeds 256 points");

    const UserWave& wave = bank.waves[wave_idx];
    const auto pts = user_wave_as_points(wave);

    std::vector<DeviceParameter> results;
    results.reserve(10);
    results.push_back({"form", static_cast<std::int32_t>(wave.form)});
    results.push_back({"waves", static_cast<std::int32_t>(bank.count)});
    for (std::size_t i = 0; i < 8u; ++i) {
        results.push_back({"p" + std::to_string(i),
                           static_cast<std::int32_t>(pts[static_cast<std::size_t>(first) + i])});
    }
    return results;
}

std::vector<DeviceParameter> op_wave_harmonics(const DeviceOperationContext& ctx) {
    const auto bank = decode_user_waves(ctx.state.opaque);
    const std::size_t wave_idx = checked_wave_index(bank, std::get<std::int32_t>(ctx.arguments[0].value));
    const std::int32_t first = std::get<std::int32_t>(ctx.arguments[1].value);
    const std::int32_t part = std::get<std::int32_t>(ctx.arguments[2].value);
    if (first < 0 || static_cast<std::size_t>(first) + 8u > user_wave_harmonics)
        throw Error(ErrorCode::invalid, "Harmonic read range exceeds 128 harmonics");

    const UserWave& wave = bank.waves[wave_idx];
    const auto harms = user_wave_as_harmonics(wave);

    std::vector<DeviceParameter> results;
    results.reserve(10);
    results.push_back({"form", static_cast<std::int32_t>(wave.form)});
    results.push_back({"waves", static_cast<std::int32_t>(bank.count)});
    for (std::size_t i = 0; i < 8u; ++i) {
        const auto& h = harms[static_cast<std::size_t>(first) + i];
        results.push_back({"v" + std::to_string(i), part == 1 ? h.phase_deg : h.amplitude});
    }
    return results;
}

const std::array operations{
    DeviceOperation{
        "wave-set-points",
        "Set Wave Points",
        "Sets up to eight waveform points in one user wave, converting it to points form if needed",
        DeviceOperationKind::mutation,
        set_points_args,
        {},
        "0 <= wave < wave count and first + count <= 256",
        false,
        op_wave_set_points,
        nullptr,
    },
    DeviceOperation{
        "wave-set-harmonics",
        "Set Wave Harmonics",
        "Sets up to eight harmonic amplitudes in one user wave, converting it to harmonics form if needed",
        DeviceOperationKind::mutation,
        set_harmonics_args,
        {},
        "0 <= wave < wave count and first + count <= 128",
        false,
        op_wave_set_harmonics,
        nullptr,
    },
    DeviceOperation{
        "wave-set-phases",
        "Set Wave Phases",
        "Sets up to eight harmonic phases in degrees, converting the wave to harmonics form if needed",
        DeviceOperationKind::mutation,
        set_phases_args,
        {},
        "0 <= wave < wave count and first + count <= 128",
        false,
        op_wave_set_phases,
        nullptr,
    },
    DeviceOperation{
        "wave-copy",
        "Copy Wave",
        "Fills a user wave from a factory shape or another user wave",
        DeviceOperationKind::mutation,
        copy_args,
        {},
        "0 <= wave < wave count; when source is Wave, 0 <= from < wave count",
        false,
        op_wave_copy,
        nullptr,
    },
    DeviceOperation{
        "wave-set-count",
        "Set Wave Count",
        "Sets the number of user waves in the wavetable bank from 1 to 8",
        DeviceOperationKind::mutation,
        set_count_args,
        {},
        "count from 1 to 8",
        false,
        op_wave_set_count,
        nullptr,
    },
    DeviceOperation{
        "wave-points",
        "Read Wave Points",
        "Reads eight cycle points, the stored form and the active user wave count",
        DeviceOperationKind::query,
        read_points_args,
        read_points_results,
        "0 <= wave < wave count and 0 <= first <= 248",
        false,
        nullptr,
        op_wave_points,
    },
    DeviceOperation{
        "wave-harmonics",
        "Read Wave Harmonics",
        "Reads eight harmonic amplitudes or phases, the stored form and the active user wave count",
        DeviceOperationKind::query,
        read_harmonics_args,
        read_harmonics_results,
        "0 <= wave < wave count and 0 <= first <= 120",
        false,
        nullptr,
        op_wave_harmonics,
    },
    DeviceOperation{
        "load-patch",
        "Load Patch",
        "Replaces all parameters and user waves with a factory patch",
        DeviceOperationKind::mutation,
        load_patch_arguments(),
        {},
        {},
        false,
        load_patch,
        nullptr,
        true,
    },
};

} // namespace

UserWave make_factory_user_wave(std::int32_t factory_shape) noexcept {
    UserWave wave{};
    wave.form = UserWaveForm::harmonics;
    switch (factory_shape) {
    case 0: // Sine
        wave.harmonics[0] = {1.0, 0.0};
        break;
    case 1: // Triangle
        for (std::size_t k = 1; k <= user_wave_harmonics; k += 2u) {
            const std::size_t m = (k - 1u) / 2u;
            wave.harmonics[k - 1u] = {1.0 / static_cast<double>(k * k), (m & 1u) ? 180.0 : 0.0};
        }
        break;
    case 2: // Saw
        for (std::size_t k = 1; k <= user_wave_harmonics; ++k)
            wave.harmonics[k - 1u] = {1.0 / static_cast<double>(k), 0.0};
        break;
    case 3: // Square
        for (std::size_t k = 1; k <= user_wave_harmonics; k += 2u)
            wave.harmonics[k - 1u] = {1.0 / static_cast<double>(k), 0.0};
        break;
    default:
        wave.harmonics[0] = {1.0, 0.0};
        break;
    }
    return wave;
}

UserWaveBank default_user_wave_bank() noexcept {
    UserWaveBank bank{};
    bank.count = 2;
    bank.waves[0] = make_factory_user_wave(0); // Sine
    bank.waves[1] = make_factory_user_wave(2); // Saw
    return bank;
}

std::array<std::int16_t, user_wave_points> user_wave_as_points(const UserWave& wave) {
    if (wave.form == UserWaveForm::points) return wave.points;

    std::array<Complex, user_wave_points> spectrum{};
    constexpr double deg_to_rad = std::numbers::pi / 180.0;
    for (std::size_t k = 1; k < user_wave_harmonics; ++k) {
        const double amp = wave.harmonics[k - 1u].amplitude;
        if (amp <= 0.0) continue;
        const double ph = wave.harmonics[k - 1u].phase_deg * deg_to_rad;
        const Complex coeff(0.5 * amp * std::sin(ph), -0.5 * amp * std::cos(ph));
        spectrum[k] = coeff;
        spectrum[user_wave_points - k] = std::conj(coeff);
    }
    {
        const double amp = wave.harmonics[user_wave_harmonics - 1u].amplitude;
        if (amp > 0.0) {
            const double ph = wave.harmonics[user_wave_harmonics - 1u].phase_deg * deg_to_rad;
            spectrum[user_wave_harmonics] = Complex(amp * std::sin(ph), 0.0);
        }
    }

    fft_radix2_local(spectrum, true);

    std::array<double, user_wave_points> raw{};
    double peak = 0.0;
    for (std::size_t n = 0; n < user_wave_points; ++n) {
        raw[n] = spectrum[n].real();
        peak = std::max(peak, std::abs(raw[n]));
    }

    std::array<std::int16_t, user_wave_points> pts{};
    if (peak <= 1e-12) return pts;

    const double scale = static_cast<double>(user_wave_point_limit) / peak;
    for (std::size_t n = 0; n < user_wave_points; ++n) {
        const auto rounded = std::llround(raw[n] * scale);
        pts[n] = static_cast<std::int16_t>(std::clamp<long long>(rounded, -user_wave_point_limit, user_wave_point_limit));
    }
    return pts;
}

std::array<UserWaveHarmonic, user_wave_harmonics> user_wave_as_harmonics(const UserWave& wave) {
    if (wave.form == UserWaveForm::harmonics) return wave.harmonics;

    const auto fft_harms = points_to_fft_harmonics(wave.points);
    double max_amp = 0.0;
    for (const auto& h : fft_harms) max_amp = std::max(max_amp, h.amplitude);

    std::array<UserWaveHarmonic, user_wave_harmonics> out{};
    if (max_amp <= 1e-12) return out;

    const double scale = max_amp > 1.0 ? (1.0 / max_amp) : 1.0;
    constexpr double rad_to_deg = 180.0 / std::numbers::pi;
    for (std::size_t k = 0; k < user_wave_harmonics; ++k) {
        const double amp = std::clamp(fft_harms[k].amplitude * scale, 0.0, 1.0);
        if (amp > 0.0) {
            out[k].amplitude = amp;
            out[k].phase_deg = wrap_degrees(fft_harms[k].phase * rad_to_deg);
        }
    }
    return out;
}

void convert_user_wave_to_points(UserWave& wave) {
    if (wave.form == UserWaveForm::points) return;
    wave.points = user_wave_as_points(wave);
    wave.harmonics = {};
    wave.form = UserWaveForm::points;
}

void convert_user_wave_to_harmonics(UserWave& wave) {
    if (wave.form == UserWaveForm::harmonics) return;
    wave.harmonics = user_wave_as_harmonics(wave);
    wave.points = {};
    wave.form = UserWaveForm::harmonics;
}

DeviceBlob encode_user_waves(const UserWaveBank& bank) {
    if (bank.count < 1u || bank.count > max_user_waves)
        throw Error(ErrorCode::invalid, "User wave count must be between 1 and 8");

    std::vector<std::uint8_t> out;
    out.reserve(header_bytes + bank.count * (1u + harmonics_payload_bytes));
    for (const std::uint8_t b : state_magic) out.push_back(b);
    out.push_back(user_wave_state_version);
    out.push_back(static_cast<std::uint8_t>(bank.count));

    for (std::size_t i = 0; i < bank.count; ++i) {
        const UserWave& w = bank.waves[i];
        out.push_back(static_cast<std::uint8_t>(w.form));
        if (w.form == UserWaveForm::points) {
            for (const std::int16_t p : w.points) {
                if (p < -user_wave_point_limit || p > user_wave_point_limit)
                    throw Error(ErrorCode::invalid, "User wave point out of range");
                write_u16_le(out, static_cast<std::uint16_t>(p));
            }
        } else if (w.form == UserWaveForm::harmonics) {
            for (const auto& h : w.harmonics) {
                if (!std::isfinite(h.amplitude) || h.amplitude < 0.0 || h.amplitude > 1.0 ||
                    !std::isfinite(h.phase_deg) || h.phase_deg < 0.0 || h.phase_deg > 360.0) {
                    throw Error(ErrorCode::invalid, "User wave harmonic out of range");
                }
                write_u64_le(out, std::bit_cast<std::uint64_t>(clean_zero(h.amplitude)));
                write_u64_le(out, std::bit_cast<std::uint64_t>(clean_zero(h.phase_deg)));
            }
        } else {
            throw Error(ErrorCode::invalid, "Invalid user wave form");
        }
    }
    return DeviceBlob(std::move(out));
}

UserWaveBank decode_user_waves(const DeviceBlob& blob) {
    if (blob.empty()) return default_user_wave_bank();

    const auto bytes = blob.view();
    if (bytes.size() < header_bytes)
        throw Error(ErrorCode::invalid, "Truncated Wave Synth user wave state");
    for (std::size_t i = 0; i < state_magic.size(); ++i) {
        if (bytes[i] != state_magic[i])
            throw Error(ErrorCode::invalid, "Invalid Wave Synth user wave state header");
    }
    if (bytes[4] != user_wave_state_version)
        throw Error(ErrorCode::invalid, "Unsupported Wave Synth user wave state version");
    const std::size_t count = bytes[5];
    if (count < 1u || count > max_user_waves)
        throw Error(ErrorCode::invalid, "Invalid Wave Synth user wave count");

    UserWaveBank bank{};
    bank.count = count;
    std::size_t offset = header_bytes;

    for (std::size_t i = 0; i < count; ++i) {
        if (offset >= bytes.size())
            throw Error(ErrorCode::invalid, "Truncated Wave Synth user wave record");
        const std::uint8_t form_byte = bytes[offset++];
        UserWave& w = bank.waves[i];
        if (form_byte == static_cast<std::uint8_t>(UserWaveForm::points)) {
            if (bytes.size() - offset < points_payload_bytes)
                throw Error(ErrorCode::invalid, "Truncated Wave Synth points payload");
            w.form = UserWaveForm::points;
            for (std::size_t n = 0; n < user_wave_points; ++n) {
                const auto p = static_cast<std::int16_t>(read_u16_le(bytes, offset));
                offset += 2u;
                if (p < -user_wave_point_limit || p > user_wave_point_limit)
                    throw Error(ErrorCode::invalid, "Wave Synth point out of range");
                w.points[n] = p;
            }
        } else if (form_byte == static_cast<std::uint8_t>(UserWaveForm::harmonics)) {
            if (bytes.size() - offset < harmonics_payload_bytes)
                throw Error(ErrorCode::invalid, "Truncated Wave Synth harmonics payload");
            w.form = UserWaveForm::harmonics;
            for (std::size_t k = 0; k < user_wave_harmonics; ++k) {
                const double amp = std::bit_cast<double>(read_u64_le(bytes, offset));
                offset += 8u;
                const double ph = std::bit_cast<double>(read_u64_le(bytes, offset));
                offset += 8u;
                if (!std::isfinite(amp) || amp < 0.0 || amp > 1.0 ||
                    !std::isfinite(ph) || ph < 0.0 || ph > 360.0) {
                    throw Error(ErrorCode::invalid, "Wave Synth harmonic out of range");
                }
                w.harmonics[k] = {clean_zero(amp), clean_zero(ph)};
            }
        } else {
            throw Error(ErrorCode::invalid, "Invalid Wave Synth user wave form");
        }
    }

    if (offset != bytes.size())
        throw Error(ErrorCode::invalid, "Unexpected trailing bytes in Wave Synth user wave state");

    return bank;
}

void validate_user_waves(const DeviceBlob& blob) {
    (void)decode_user_waves(blob);
}

std::shared_ptr<const OwnedWave> build_user_wave_tables(unsigned rate, const UserWave& wave) {
    std::array<Harmonic, user_wave_harmonics> harmonics{};
    if (wave.form == UserWaveForm::points) {
        harmonics = points_to_fft_harmonics(wave.points);
    } else {
        constexpr double deg_to_rad = std::numbers::pi / 180.0;
        for (std::size_t k = 0; k < user_wave_harmonics; ++k) {
            const double amp = wave.harmonics[k].amplitude;
            if (amp > 0.0) {
                harmonics[k] = Harmonic{amp, wave.harmonics[k].phase_deg * deg_to_rad};
            }
        }
    }
    return build_wave_tables(rate, harmonics, true);
}

std::span<const DeviceOperation> user_wave_operations() noexcept {
    return operations;
}

} // namespace kj::native::wave_synth_detail
