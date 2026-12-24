#include <kj/native/wave_synth.hpp>

#include "engine.hpp"
#include "patch.hpp"
#include "tables.hpp"
#include "user_waves.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace kj::native {
namespace {

using namespace wave_synth_detail;

bool is_valid_live_value(const ParameterDescriptor& desc, const ParameterValue& value) noexcept {
    switch (desc.kind) {
    case ParameterKind::boolean:
        return std::holds_alternative<bool>(value);
    case ParameterKind::integer: {
        const auto* v = std::get_if<std::int32_t>(&value);
        return v && static_cast<double>(*v) >= desc.minimum && static_cast<double>(*v) <= desc.maximum;
    }
    case ParameterKind::choice: {
        const auto* v = std::get_if<std::int32_t>(&value);
        if (!v || static_cast<double>(*v) < desc.minimum || static_cast<double>(*v) > desc.maximum) return false;
        return std::ranges::find(desc.choices, *v, &ParameterChoice::value) != desc.choices.end();
    }
    case ParameterKind::continuous: {
        const auto* v = std::get_if<double>(&value);
        return v && std::isfinite(*v) && *v >= desc.minimum && *v <= desc.maximum;
    }
    }
    return false;
}

double pack_value(const ParameterValue& value) noexcept {
    if (const auto* b = std::get_if<bool>(&value)) return *b ? 1.0 : 0.0;
    if (const auto* i = std::get_if<std::int32_t>(&value)) return static_cast<double>(*i);
    return std::get<double>(value);
}

ParameterValue unpack_value(ParameterKind kind, double raw) noexcept {
    switch (kind) {
    case ParameterKind::boolean: return raw >= 0.5;
    case ParameterKind::integer:
    case ParameterKind::choice: return static_cast<std::int32_t>(std::llround(raw));
    case ParameterKind::continuous: return raw;
    }
    return raw;
}

class WaveSynthProcessor final : public RetainedProcessor {
public:
    WaveSynthProcessor(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial),
          patch_(patch_from_state(initial)),
          rate_(setup.rate > 0u ? setup.rate : 48000u),
          amp_release_index_(find_parameter_index("amp-release")) {
        const auto desc = parameter_descriptors();
        for (std::size_t i = 0; i < desc.size(); ++i) {
            const auto* v = device_value(state_, desc[i].id);
            live_values_[i].store(pack_value(v ? *v : desc[i].initial), std::memory_order_relaxed);
        }
        dirty_mask_[0].store(0u, std::memory_order_relaxed);
        dirty_mask_[1].store(0u, std::memory_order_relaxed);
    }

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

    DeviceState capture() const override {
        DeviceState out = state_;
        const auto desc = parameter_descriptors();
        for (auto& entry : out.parameters) {
            const std::size_t idx = find_parameter_index(entry.id);
            if (idx < parameter_count)
                entry.value = unpack_value(desc[idx].kind, live_values_[idx].load(std::memory_order_acquire));
        }
        return out;
    }

    // Section 9: lock-free atomic values + atomic dirty mask, safe for two writer threads.
    // Accepts every parameter in physical units except `amp-release` (which changes reported tail).
    bool deliver(std::string_view id, ParameterValue value) override {
        const std::size_t idx = find_parameter_index(id);
        if (idx >= parameter_count || idx == amp_release_index_) return false;
        const auto desc = parameter_descriptors();
        if (!is_valid_live_value(desc[idx], value)) return false;
        live_values_[idx].store(pack_value(value), std::memory_order_relaxed);
        dirty_mask_[idx >> 6].fetch_or(std::uint64_t{1} << (idx & 63u), std::memory_order_release);
        return true;
    }

    void process(ProcessorContext ctx, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        drain_live_parameters();
        const auto points = ctx.parameters;
        if (points.empty()) {
            engine_.process(ctx, events, left, right);
            return;
        }
        // Splitting a block does not change the engine's output, so each group of points starts a part of its own.
        const std::uint64_t first = ctx.frame;
        std::size_t begin = 0, point = 0, event = 0;
        while (begin < left.size()) {
            bool changed = false;
            for (; point < points.size() && points[point].offset <= begin; ++point) changed |= apply_point(points[point]);
            if (changed) engine_.set_patch_live(patch_, static_cast<std::uint32_t>(parameter_point_frames));
            const auto end = point < points.size() ? std::min<std::size_t>(points[point].offset, left.size()) : left.size();
            auto last = event;
            while (last < events.size() && events[last].offset < end) ++last;
            ctx.frame = first + begin;
            engine_.process(ctx, events.subspan(event, last - event), left.subspan(begin, end - begin),
                            right.subspan(begin, end - begin), begin);
            event = last;
            begin = end;
        }
    }

private:
    bool apply_point(const ProcessorParameter& point) noexcept {
        const auto desc = parameter_descriptors();
        if (point.index >= parameter_count || point.index == amp_release_index_ || desc[point.index].kind != ParameterKind::continuous ||
            !std::isfinite(point.value)) return false;
        apply_parameter(patch_, point.index, std::clamp(point.value, desc[point.index].minimum, desc[point.index].maximum));
        return true;
    }

    void drain_live_parameters() noexcept {
        if ((dirty_mask_[0].load(std::memory_order_relaxed) |
             dirty_mask_[1].load(std::memory_order_relaxed)) == 0u) {
            return;
        }
        const std::array<std::uint64_t, 2> masks{
            dirty_mask_[0].exchange(0u, std::memory_order_acquire),
            dirty_mask_[1].exchange(0u, std::memory_order_acquire),
        };
        const auto desc = parameter_descriptors();
        bool changed = false;
        for (std::size_t word = 0; word < 2u; ++word) {
            std::uint64_t bits = masks[word];
            while (bits != 0u) {
                const auto bit = static_cast<unsigned>(std::countr_zero(bits));
                bits &= bits - 1u;
                const std::size_t idx = (word << 6) + bit;
                if (idx >= parameter_count) continue;
                const double raw = live_values_[idx].load(std::memory_order_relaxed);
                apply_parameter(patch_, idx, unpack_value(desc[idx].kind, raw));
                changed = true;
            }
        }
        if (changed) engine_.set_patch_live(patch_);
    }

    void ensure_prepared() {
        if (prepared_) return;
        factory_waves_ = factory_waves_for_rate(rate_);
        std::array<WaveTables, max_wave_slots> wave_tables{};
        wave_tables[0] = factory_waves_->sine->tables;
        wave_tables[1] = factory_waves_->triangle->tables;
        wave_tables[2] = factory_waves_->saw->tables;
        std::size_t total_waves = 3u;
        user_waves_.clear();
        if (state_.opaque.empty()) {
            // Empty opaque state keeps the built-in Sine and Saw user waves.
            wave_tables[3] = factory_waves_->sine->tables;
            wave_tables[4] = factory_waves_->saw->tables;
            total_waves = 5u;
        } else {
            const auto bank = decode_user_waves(state_.opaque);
            user_waves_.reserve(bank.count);
            for (std::size_t i = 0; i < bank.count; ++i) {
                auto built = build_user_wave_tables(rate_, bank.waves[i]);
                wave_tables[3u + i] = built->tables;
                user_waves_.push_back(std::move(built));
            }
            total_waves = 3u + bank.count;
        }
        engine_.prepare(rate_, std::span<const WaveTables>(wave_tables.data(), total_waves));
        engine_.set_patch(patch_);
        prepared_ = true;
    }

    DeviceState state_;
    Patch patch_;
    unsigned rate_{48000};
    std::size_t amp_release_index_{parameter_count};
    std::array<std::atomic<double>, parameter_count> live_values_{};
    std::array<std::atomic<std::uint64_t>, 2> dirty_mask_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::shared_ptr<const FactoryWaveBank> factory_waves_;
    std::vector<std::shared_ptr<const OwnedWave>> user_waves_;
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
        {},
        false,
        {},
        {},
        {},
        {},
        user_wave_operations(),
        false,
        1,
        nullptr,
        false,
        false,
        {},
        nullptr,
        true,
        true,
    };
    return provider;
}

} // namespace kj::native
