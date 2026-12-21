#include <kj/native/drive.hpp>
#include <algorithm>
#include <cmath>

namespace kj::native {
namespace {
void apply(float gain, std::span<float> left, std::span<float> right) noexcept {
    for (auto channel : {left, right})
        for (auto& sample : channel) sample = std::clamp(sample * gain, -1.0f, 1.0f);
}
StereoKernel prepare(int value) noexcept {
    return {std::pow(10.0f, static_cast<float>(value) / 2000.0f), apply};
}
}
const EffectProvider& drive() {
    static constexpr EffectProvider descriptor{"kj.drive", "Drive", "Gain into hard clip at 0 dBFS (centi-dB)", -2400, 2400, 600, prepare};
    return descriptor;
}
}
