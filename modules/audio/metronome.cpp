#include <kj/metronome.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kj {

std::vector<Click> metronome_clicks(const TempoIndex& timing, const MeterIndex& meters, Tick end) {
    std::vector<Click> clicks;
    for (Tick at{}; at < end;) {
        const auto place = meters.position(at);
        clicks.push_back({timing.frame(at).value, at == place.bar_start});
        // A meter change can cut a bar short. The next beat is then the first one of the new bar.
        at = std::min(Tick{at.value + place.meter.beat_ticks()}, meters.next_bar(at));
    }
    return clicks;
}

ClickSound::ClickSound(unsigned rate) {
    const auto tone = [rate](double hertz) {
        std::vector<float> samples(rate / 25); // 40 ms
        for (std::size_t i = 0; i < samples.size(); ++i) {
            const auto time = static_cast<double>(i) / rate;
            samples[i] = static_cast<float>(0.35 * std::sin(2 * std::numbers::pi * hertz * time) * std::exp(-time * 110) *
                                            (1 - static_cast<double>(i) / static_cast<double>(samples.size())));
        }
        return samples;
    };
    sound_ = tone(1000);
    accent_ = tone(1600);
    stop();
}

void ClickSound::render(std::span<const Click> clicks, std::uint64_t first, std::span<float> left, std::span<float> right) noexcept {
    auto next = std::ranges::lower_bound(clicks, first, {}, &Click::frame);
    for (std::size_t i = 0; i < left.size(); ++i) {
        if (next != clicks.end() && next->frame == first + i) {
            accented_ = next->accent;
            place_ = 0;
            while (next != clicks.end() && next->frame <= first + i) ++next;
        }
        if (place_ >= sound_.size()) continue;
        const auto sample = (accented_ ? accent_ : sound_)[place_];
        left[i] += sample;
        if (!right.empty()) right[i] += sample;
        ++place_;
    }
}

} // namespace kj
