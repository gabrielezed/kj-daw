#include <kj/listening.hpp>
#include <algorithm>
#include <cmath>

namespace kj {
namespace {
struct Attacks {
    unsigned rate;
    std::vector<std::uint64_t> frames;
};

// Keep incomplete 5 ms windows across block boundaries and tag each rise at its peak frame.
class Detector final : public ListeningAccumulator {
    std::shared_ptr<Attacks> data = std::make_shared<Attacks>();
    unsigned channels, window, used{};
    std::uint64_t frame{}, at{};
    int peak{};
    double envelope{};

    void flush() {
        auto& hits = data->frames;
        if (peak >= 328 && peak > 2 * envelope &&
            (hits.empty() || at - hits.back() >= data->rate / 40))
            hits.push_back(at);
        envelope = std::max(static_cast<double>(peak), .9 * envelope);
        peak = 0;
        used = 0;
    }
public:
    Detector(unsigned rate, unsigned count) : channels(count), window(std::max(1u, rate / 200)) {
        data->rate = rate;
    }
    void feed(std::span<const std::int16_t> pcm) override {
        for (size_t i = 0; i < pcm.size(); i += channels, ++frame) {
            for (unsigned c = 0; c < channels; ++c) {
                const auto magnitude = std::abs(static_cast<int>(pcm[i + c]));
                if (magnitude > peak) {
                    peak = magnitude;
                    at = frame;
                }
            }
            if (++used == window) flush();
        }
    }
    std::shared_ptr<const void> finish() override {
        if (used) flush();
        return data;
    }
};
std::unique_ptr<ListeningAccumulator> begin_attacks(unsigned rate, unsigned channels) {
    return std::make_unique<Detector>(rate, channels);
}
std::vector<Measure> measure_attacks(const void* prepared, FrameRange range, std::uint64_t) {
    const auto& data = *static_cast<const Attacks*>(prepared);
    const auto& attacks = data.frames;
    const auto first = std::ranges::lower_bound(attacks, range.start);
    const auto end = std::ranges::lower_bound(attacks, range.end);
    const auto count = static_cast<double>(end - first);
    const auto seconds = static_cast<double>(range.end - range.start) / data.rate;
    return {{"count", count}, {"perSecond", seconds > 0 ? count / seconds : 0},
            {"firstFrame", first == end ? std::optional<double>{} : static_cast<double>(*first)}};
}
std::vector<std::uint64_t> events_attacks(const void* prepared, FrameRange range, std::uint64_t) {
    const auto& data = *static_cast<const Attacks*>(prepared);
    const auto& attacks = data.frames;
    const auto first = std::ranges::lower_bound(attacks, range.start);
    const auto end = std::ranges::lower_bound(attacks, range.end);
    return {first, end};
}
constexpr MeasureInfo fields[]{
    {"firstFrame", "frames", "First attack in this range from the start of the render, null for none"},
    {"count", "", "Estimated attacks whose peak falls in the range, a lower bound on limited material"},
    {"perSecond", "Hz", "Estimated attack count divided by range duration"},
};
}
extern constexpr ListeningAnalyzer transients_analyzer{
    "transients", 1, "Linked peak rises above -40 dBFS with at least 25 ms between attacks. Each must double the recent peak, so dense or "
    "heavily limited mixes report few or none: a low count there does not mean missing drums. "
    "Prefer onsets for such material",
    fields, false, begin_attacks, measure_attacks, events_attacks};
}
