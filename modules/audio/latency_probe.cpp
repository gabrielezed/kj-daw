#include <kj/latency_probe.hpp>

#include <kj/foundation.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

namespace kj {
namespace {

constexpr float level = 0.25f; // -12 dBFS: clear in the input and harmless when the cable is a loudspeaker after all.
constexpr double least_match = 0.2, least_lead = 1.5;

} // namespace

LatencyProbe::LatencyProbe(unsigned rate) {
    if (rate < 8000 || rate > 192'000) throw Error(ErrorCode::invalid, "This sample rate cannot be measured");
    // x^12 + x^11 + x^10 + x^4 + 1 repeats after 4095 steps, the longest that 12 bits allow.
    unsigned bits = 1;
    burst_.reserve(4095);
    for (int i = 0; i < 4095; ++i) {
        burst_.push_back(bits & 1u ? level : -level);
        const auto next = (bits ^ (bits >> 1) ^ (bits >> 2) ^ (bits >> 8)) & 1u;
        bits = (bits >> 1) | (next << 11);
    }
    longest_ = rate / 2;
    spacing_ = longest_ + 2 * burst_.size();
    heard_.resize(spacing_ * bursts);
}

bool LatencyProbe::process(const float* input, float* output, std::size_t frames) noexcept {
    const auto count = std::min(frames, heard_.size() - position_);
    for (std::size_t i = 0; i < count; ++i) {
        const auto at = (position_ + i) % spacing_;
        if (at < burst_.size()) output[i] += burst_[at];
        heard_[position_ + i] = input ? input[i] : 0.0f;
    }
    position_ += count;
    return !done();
}

MeasuredLatency LatencyProbe::measure() const {
    if (!done()) throw Error(ErrorCode::invalid, "The measurement has not finished");
    const auto length = burst_.size();
    std::array<double, bursts> found{};
    double match = 1;
    for (unsigned turn = 0; turn < bursts; ++turn) {
        const auto* heard = heard_.data() + turn * spacing_;
        std::vector<float> scores(longest_ + 1);
        for (std::size_t lag = 0; lag < scores.size(); ++lag) {
            // Eight sums, so that the compiler can use vector instructions without changing the order of a single one.
            std::array<float, 8> sums{};
            std::size_t i = 0;
            for (; i + sums.size() <= length; i += sums.size())
                for (std::size_t lane = 0; lane < sums.size(); ++lane) sums[lane] += burst_[i + lane] * heard[lag + i + lane];
            for (; i < length; ++i) sums[0] += burst_[i] * heard[lag + i];
            scores[lag] = std::abs(std::accumulate(sums.begin(), sums.end(), 0.0f)); // A cable or an input may invert.
        }
        const auto best = static_cast<std::size_t>(std::ranges::max_element(scores) - scores.begin());
        double energy{}, own{}, other{};
        for (std::size_t i = 0; i < length; ++i) {
            energy += double{heard[best + i]} * heard[best + i];
            own += double{burst_[i]} * burst_[i];
        }
        // Converters ring for a few samples around the peak. Anything further away is another arrival.
        for (std::size_t lag = 0; lag < scores.size(); ++lag)
            if (lag + 64 < best || lag > best + 64) other = std::max(other, double{scores[lag]});
        const auto peak = double{scores[best]};
        const auto part = energy > 0 ? peak / std::sqrt(energy * own) : 0;
        if (energy / static_cast<double>(length) < 1e-10 || part < least_match || peak < least_lead * other)
            throw Error(ErrorCode::missing, "The test sound did not come back. Connect the first output to the chosen input with a cable, "
                                            "raise the input level and switch off direct monitoring");
        match = std::min(match, part);
        auto exact = static_cast<double>(best);
        if (best > 0 && best + 1 < scores.size()) {
            const double before = scores[best - 1], after = scores[best + 1], bend = before - 2 * peak + after;
            if (bend < 0) exact += std::clamp(0.5 * (before - after) / bend, -0.5, 0.5);
        }
        found[turn] = exact;
    }
    std::ranges::sort(found);
    return {found[bursts / 2], found.back() - found.front(), std::min(match, 1.0)};
}

} // namespace kj
