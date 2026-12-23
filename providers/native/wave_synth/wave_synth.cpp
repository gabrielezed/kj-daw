#include <kj/native/wave_synth.hpp>

#include "engine.hpp"
#include "patch.hpp"
#include "tables.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>

namespace kj::native {
namespace {

using namespace wave_synth_detail;

class WaveSynthProcessor final : public RetainedProcessor {
public:
    WaveSynthProcessor(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial), patch_(patch_from_state(initial)), rate_(setup.rate > 0u ? setup.rate : 48000u) {}

    void prepare(std::stop_token) override {
        ensure_prepared();
    }

    ProcessorTiming activate() override {
        ensure_prepared();
        engine_.set_patch(patch_);
        engine_.reset();
        const auto release_frames = Envelope::segment_frames(patch_.amp.release_ms, rate_);
        const auto max_tail = std::uint64_t{rate_} * 11u;
        const auto tail = static_cast<std::int64_t>(std::min<std::uint64_t>(release_frames, max_tail));
        return {0u, tail};
    }

    void reset() noexcept override {
        engine_.reset();
    }

    void clear() override {
        engine_.reset();
    }

    void deactivate() noexcept override {}

    DeviceState capture() const override { return state_; }

    void process(ProcessorContext ctx, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        engine_.process(ctx, events, left, right);
    }

private:
    void ensure_prepared() {
        if (prepared_) return;
        factory_waves_ = factory_waves_for_rate(rate_);
        // Slots 0..2: factory Sine, Triangle, Saw; slots 3..4: default User waves (Sine, Saw) until Task 6.
        const std::array<WaveTables, 5> wave_tables{
            factory_waves_->sine->tables,
            factory_waves_->triangle->tables,
            factory_waves_->saw->tables,
            factory_waves_->sine->tables,
            factory_waves_->saw->tables,
        };
        engine_.prepare(rate_, wave_tables);
        engine_.set_patch(patch_);
        prepared_ = true;
    }

    DeviceState state_;
    Patch patch_;
    unsigned rate_{48000};
    std::shared_ptr<const FactoryWaveBank> factory_waves_;
    Engine engine_;
    bool prepared_{false};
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
            return std::make_unique<WaveSynthProcessor>(state, setup);
        },
    };
    return provider;
}

} // namespace kj::native
