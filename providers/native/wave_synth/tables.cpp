#include "tables.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <mutex>
#include <numbers>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kj::native::wave_synth_detail {
namespace {

using Complex = std::complex<double>;

// In-place radix-2 Cooley-Tukey FFT. When inverse == true, computes sum_k X[k] * exp(+i * 2*pi*k*n / N)
// without dividing by N (harmonic bins already carry their exact Fourier coefficients).
void fft_radix2(std::vector<Complex>& data, bool inverse) {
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

std::uint32_t log2_size_for_harmonics(std::size_t harmonic_count, bool user_wave) noexcept {
    if (user_wave) {
        if (harmonic_count > 40u) return 12u; // 4,096: extra linear-interpolation headroom for bright user spectra
        if (harmonic_count > 16u) return 11u; // 2,048
        return 10u;                           // 1,024
    }
    if (harmonic_count > 160u) return 12u; // 4,096
    if (harmonic_count > 40u) return 11u;  // 2,048
    return 10u;                            // 1,024
}

std::size_t max_harmonics_for_rate(unsigned rate) noexcept {
    const double edge = table_edge_hz(rate);
    const double max_h = std::floor(edge / level_top_hz(0));
    return max_h > 0.0 ? static_cast<std::size_t>(max_h) : 0u;
}

} // namespace

std::shared_ptr<const OwnedWave> build_wave_tables(unsigned rate, std::span<const Harmonic> harmonics, bool user_wave) {
    const double edge = table_edge_hz(rate);

    struct LevelDraft {
        std::uint32_t log2_size{};
        std::vector<double> samples;
    };
    std::array<LevelDraft, table_level_count> drafts{};
    std::vector<Complex> spectrum;
    double max_peak = 0.0;
    std::size_t total_floats = 0;

    for (std::size_t level = 0; level < table_level_count; ++level) {
        const double top = level_top_hz(level);
        const double allowed_d = std::floor(edge / top);
        const std::size_t allowed = allowed_d > 0.0 ? static_cast<std::size_t>(allowed_d) : 0u;
        const std::size_t count = std::min(allowed, harmonics.size());

        std::size_t highest_active = 0;
        for (std::size_t h = count; h > 0; --h) {
            if (harmonics[h - 1].amplitude != 0.0) {
                highest_active = h;
                break;
            }
        }

        const std::uint32_t log2_sz = log2_size_for_harmonics(highest_active, user_wave);
        const std::size_t size = std::size_t{1} << log2_sz;
        const std::size_t limit = std::min(highest_active, (size / 2u) - 1u);

        drafts[level].log2_size = log2_sz;
        drafts[level].samples.assign(size, 0.0);
        total_floats += size + 1u; // +1 guard sample

        if (limit == 0u) continue;

        spectrum.assign(size, Complex(0.0, 0.0));
        // Bin 0 remains zero to guarantee zero DC.
        for (std::size_t k = 1; k <= limit; ++k) {
            const double amp = harmonics[k - 1].amplitude;
            if (amp == 0.0) continue;
            const double ph = harmonics[k - 1].phase;
            // X[k] = (A_k / 2) * (sin(ph) - i * cos(ph)) produces A_k * sin(2*pi*k*t + ph)
            const Complex coeff(0.5 * amp * std::sin(ph), -0.5 * amp * std::cos(ph));
            spectrum[k] = coeff;
            spectrum[size - k] = std::conj(coeff);
        }

        fft_radix2(spectrum, true);
        for (std::size_t n = 0; n < size; ++n) {
            const double v = spectrum[n].real();
            drafts[level].samples[n] = v;
            const double av = std::abs(v);
            if (av > max_peak) max_peak = av;
        }
    }

    auto wave = std::make_shared<OwnedWave>();
    wave->storage.resize(total_floats, 0.0f);
    // One shared normalization gain across all 24 levels so pitch sweeps keep constant volume.
    const double common_gain = max_peak > 1e-12 ? (1.0 / max_peak) : 0.0;

    std::size_t offset = 0;
    for (std::size_t level = 0; level < table_level_count; ++level) {
        const std::size_t size = drafts[level].samples.size();
        float* dst = wave->storage.data() + offset;
        for (std::size_t n = 0; n < size; ++n)
            dst[n] = static_cast<float>(drafts[level].samples[n] * common_gain);
        dst[size] = dst[0]; // guard sample for branchless linear interpolation
        wave->tables.levels[level] = TableLevel{dst, drafts[level].log2_size};
        offset += size + 1u;
    }

    return wave;
}

std::shared_ptr<const OwnedWave> build_sine_wave(unsigned rate) {
    const std::array<Harmonic, 1> harmonics{{{1.0, 0.0}}};
    return build_wave_tables(rate, harmonics);
}

std::shared_ptr<const OwnedWave> build_triangle_wave(unsigned rate) {
    const std::size_t count = max_harmonics_for_rate(rate);
    std::vector<Harmonic> harmonics(count);
    for (std::size_t k = 1; k <= count; k += 2) {
        const std::size_t m = (k - 1) / 2;
        const double inv = 1.0 / static_cast<double>(k * k);
        harmonics[k - 1] = Harmonic{inv, (m & 1u) ? std::numbers::pi : 0.0};
    }
    return build_wave_tables(rate, harmonics);
}

std::shared_ptr<const OwnedWave> build_saw_wave(unsigned rate) {
    const std::size_t count = max_harmonics_for_rate(rate);
    std::vector<Harmonic> harmonics(count);
    for (std::size_t k = 1; k <= count; ++k) {
        harmonics[k - 1] = Harmonic{1.0 / static_cast<double>(k), 0.0};
    }
    return build_wave_tables(rate, harmonics);
}

std::shared_ptr<const FactoryWaveBank> factory_waves_for_rate(unsigned rate) {
    static std::mutex cache_mutex;
    static std::unordered_map<unsigned, std::shared_ptr<const FactoryWaveBank>> cache;

    {
        std::scoped_lock lock(cache_mutex);
        if (const auto it = cache.find(rate); it != cache.end()) return it->second;
    }

    auto bank = std::make_shared<FactoryWaveBank>();
    bank->rate = rate;
    bank->sine = build_sine_wave(rate);
    bank->triangle = build_triangle_wave(rate);
    bank->saw = build_saw_wave(rate);

    std::scoped_lock lock(cache_mutex);
    const auto [it, inserted] = cache.emplace(rate, std::move(bank));
    return it->second;
}

} // namespace kj::native::wave_synth_detail
