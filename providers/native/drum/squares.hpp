#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <mutex>
#include <numbers>
#include <vector>

// Square waves without the harmonics that would fold back into the audible band. One table per half octave: the highest
// harmonic of each stays below 28 kHz, or below the frequency that folds to 20 kHz.
namespace kj::native::drumming {

class SquareTables {
public:
    static constexpr std::size_t size = 4096, levels = 19;
    static constexpr double lowest_top = 40;

    explicit SquareTables(double rate) : table_(levels * (size + 1)) {
        const auto edge = std::min(28'000., std::max(rate / 2, rate - 20'000));
        std::vector<double> sine(size);
        for (std::size_t i = 0; i < size; ++i) sine[i] = std::sin(2 * std::numbers::pi * static_cast<double>(i) / size);
        for (std::size_t l = 0; l < levels; ++l) {
            const auto harmonics = static_cast<std::size_t>(edge / top(l));
            std::vector<double> wave(size);
            for (std::size_t k = 1; k <= harmonics; k += 2)
                for (std::size_t i = 0; i < size; ++i) wave[i] += sine[i * k % size] / static_cast<double>(k);
            auto* row = table_.data() + l * (size + 1);
            for (std::size_t i = 0; i <= size; ++i) row[i] = static_cast<float>(wave[i % size] * 4 / std::numbers::pi);
        }
    }
    static double top(std::size_t level) noexcept { return lowest_top * std::exp2(static_cast<double>(level) / 2); }
    // The table for a frequency. The last one has at most one harmonic.
    const float* row(double frequency) const noexcept {
        const auto level = frequency <= lowest_top ? 0. : std::ceil(2 * std::log2(frequency / lowest_top) - 1e-9);
        return table_.data() + static_cast<std::size_t>(std::min(level, static_cast<double>(levels - 1))) * (size + 1);
    }
    static double read(const float* row, double phase) noexcept { // Phase from 0 to 1
        const auto x = phase * size;
        const auto i = static_cast<std::size_t>(x);
        const double a = row[i];
        return a + (x - static_cast<double>(i)) * (row[i + 1] - a);
    }

private:
    std::vector<float> table_;
};

inline std::shared_ptr<const SquareTables> square_tables(unsigned rate) {
    static std::mutex mutex;
    static std::array<std::pair<unsigned, std::shared_ptr<const SquareTables>>, 4> kept;
    static std::size_t next = 0;
    const std::scoped_lock lock(mutex);
    for (const auto& [known, tables] : kept)
        if (tables && known == rate) return tables;
    auto& slot = kept[next++ % kept.size()];
    slot = {rate, std::make_shared<const SquareTables>(rate)};
    return slot.second;
}

} // namespace kj::native::drumming
