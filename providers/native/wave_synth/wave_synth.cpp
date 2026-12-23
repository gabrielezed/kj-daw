#include <kj/native/wave_synth.hpp>

#include "patch.hpp"
#include "tables.hpp"

#include <algorithm>
#include <memory>

namespace kj::native {
namespace {

using namespace wave_synth_detail;

class SilentWaveSynthProcessor final : public RetainedProcessor {
public:
    SilentWaveSynthProcessor(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial), patch_(patch_from_state(initial)), rate_(setup.rate) {}

    void prepare(std::stop_token) override {
        if (!factory_waves_) factory_waves_ = factory_waves_for_rate(rate_);
    }

    ProcessorTiming activate() override {
        if (!factory_waves_) factory_waves_ = factory_waves_for_rate(rate_);
        return {0, 0};
    }

    void reset() noexcept override {}

    void clear() override {}

    void deactivate() noexcept override {}

    DeviceState capture() const override { return state_; }

    void process(ProcessorContext, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        std::ranges::fill(left, 0.0f);
        std::ranges::fill(right, 0.0f);
    }

private:
    DeviceState state_;
    Patch patch_;
    unsigned rate_{};
    std::shared_ptr<const FactoryWaveBank> factory_waves_;
};

} // namespace

const InstrumentProvider& wave_synth() {
    static const InstrumentProvider provider{
        "kj.wave-synth",
        "Wave Synth",
        1,
        parameter_descriptors(),
        nullptr,
        validate_state,
        nullptr,
        {},
        nullptr,
        11,
        [](const DeviceState& state, ProcessorSetup setup) {
            return std::make_unique<SilentWaveSynthProcessor>(state, setup);
        },
    };
    return provider;
}

} // namespace kj::native
