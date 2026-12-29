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
#include <optional>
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

bool user_wave_has_fundamental(const UserWave& wave) {
    const auto h = user_wave_as_harmonics(wave);
    double strongest = 0.0;
    for (const auto& harmonic : h) strongest = std::max(strongest, harmonic.amplitude);
    return strongest > 0.0 && h[0].amplitude >= 0.35 * strongest;
}

// ADR-063 / ADR-110: true only when the patch sounds the written MIDI note without pitch transposition,
// strong phase modulation, pitch modulation, glide or user waves lacking a clear fundamental.
// A subordinate -1 octave sub or -12 st layer alongside a stronger coarse=0 oscillator stays true
// (preserving the pitch class and avoiding false overtone clashes on bass patches); a solo or dominant
// octave-below layer returns false so the sounding octave is heard from audio instead.
bool wave_synth_written_pitch(const DeviceState& state) {
    const Patch patch = patch_from_state(state);
    if (patch.level_db <= -60.0f) return false;
    if (std::abs(patch.tune_ct) > 10.0f) return false;
    if (patch.play_mode != PlayMode::poly && patch.glide_ms > 0.0f) return false;

    std::array<bool, osc_count> osc_level_mod{};
    std::array<bool, osc_count> osc_shape_mod{};
    std::array<bool, osc_count> osc_pitch_bad{};
    std::array<float, osc_count> osc_vibrato_ct{};
    bool all_pitch_bad = false;
    float all_vibrato_ct = 0.0f;
    float detune_mod_ct = 0.0f;
    float pm_mod_32 = 0.0f, pm_mod_31 = 0.0f, pm_mod_21 = 0.0f;

    const auto symmetric_lfo = [&](ModSource src) {
        if (src != ModSource::lfo1 && src != ModSource::lfo2) return false;
        const auto w = patch.lfo[src == ModSource::lfo1 ? 0u : 1u].wave;
        return w == LfoWave::sine || w == LfoWave::triangle;
    };
    const auto check_pitch_slot = [&](ModSource src, float amount, bool& bad, float& vibrato_ct) {
        const float cents = std::abs(amount) * 2400.0f;
        if (symmetric_lfo(src)) {
            vibrato_ct += cents;
            if (vibrato_ct > 25.0f) bad = true;
        } else if (cents > 5.0f) {
            bad = true;
        }
    };

    for (const auto& slot : patch.mod) {
        if (slot.source == ModSource::off || slot.amount == 0.0f) continue;
        switch (slot.target) {
        case ModTarget::all_pitch:
            check_pitch_slot(slot.source, slot.amount, all_pitch_bad, all_vibrato_ct);
            break;
        case ModTarget::osc1_pitch:
            check_pitch_slot(slot.source, slot.amount, osc_pitch_bad[0], osc_vibrato_ct[0]);
            break;
        case ModTarget::osc2_pitch:
            check_pitch_slot(slot.source, slot.amount, osc_pitch_bad[1], osc_vibrato_ct[1]);
            break;
        case ModTarget::osc3_pitch:
            check_pitch_slot(slot.source, slot.amount, osc_pitch_bad[2], osc_vibrato_ct[2]);
            break;
        case ModTarget::osc1_level: osc_level_mod[0] = true; break;
        case ModTarget::osc2_level: osc_level_mod[1] = true; break;
        case ModTarget::osc3_level: osc_level_mod[2] = true; break;
        case ModTarget::osc1_shape: osc_shape_mod[0] = true; break;
        case ModTarget::osc2_shape: osc_shape_mod[1] = true; break;
        case ModTarget::osc3_shape: osc_shape_mod[2] = true; break;
        case ModTarget::all_detune: detune_mod_ct += std::abs(slot.amount) * 100.0f; break;
        case ModTarget::pm_3_2: pm_mod_32 += std::abs(slot.amount) * 2.0f; break;
        case ModTarget::pm_3_1: pm_mod_31 += std::abs(slot.amount) * 2.0f; break;
        case ModTarget::pm_2_1: pm_mod_21 += std::abs(slot.amount) * 2.0f; break;
        default: break;
        }
    }

    std::array<bool, osc_count> audible{};
    for (std::size_t i = 0; i < osc_count; ++i)
        audible[i] = patch.osc[i].on && (patch.osc[i].level > 0.0f || osc_level_mod[i]);

    // Check active phase modulation links (even level-0 modulators still modulate their carrier).
    constexpr float max_safe_pm_cycles = 0.05f;
    const auto pm_link_safe = [&](std::size_t mod_idx, bool carrier_used, float total_pm) {
        if (!carrier_used || !patch.osc[mod_idx].on || total_pm <= 0.0f) return true;
        if (total_pm > max_safe_pm_cycles) return false;
        const auto& mod_osc = patch.osc[mod_idx];
        if (mod_osc.coarse % 12 != 0 || std::abs(mod_osc.fine) > 15.0f) return false;
        if (all_pitch_bad || osc_pitch_bad[mod_idx] || (all_vibrato_ct + osc_vibrato_ct[mod_idx]) > 25.0f) return false;
        return true;
    };
    const float pm21 = patch.pm_2_1 + pm_mod_21;
    const float pm31 = patch.pm_3_1 + pm_mod_31;
    const float pm32 = patch.pm_3_2 + pm_mod_32;
    const bool osc2_used = audible[1] || (patch.osc[1].on && audible[0] && pm21 > 0.0f);
    if (!pm_link_safe(1, audible[0], pm21)) return false;
    if (!pm_link_safe(2, audible[0], pm31)) return false;
    if (!pm_link_safe(2, osc2_used, pm32)) return false;

    std::optional<UserWaveBank> decoded_bank;
    const auto get_bank = [&]() -> const UserWaveBank& {
        if (!decoded_bank)
            decoded_bank = state.opaque.empty() ? default_user_wave_bank() : decode_user_waves(state.opaque);
        return *decoded_bank;
    };

    float zero_level = 0.0f;
    float below_level = 0.0f;
    float above_level = 0.0f;
    for (std::size_t i = 0; i < osc_count; ++i) {
        if (!audible[i]) continue;
        const auto& op = patch.osc[i];
        if (all_pitch_bad || osc_pitch_bad[i] || (all_vibrato_ct + osc_vibrato_ct[i]) > 25.0f) return false;
        if (op.coarse % 12 != 0 || op.coarse < -12) return false;
        if (op.coarse != 0 && osc_level_mod[i]) return false;
        if (std::abs(patch.tune_ct + op.fine) > 15.0f) return false;
        if (op.unison > 1 && (op.detune + detune_mod_ct) > 50.0f) return false;
        if (op.wave == WaveShape::user) {
            const auto& bank = get_bank();
            if (bank.count == 0) return false;
            if (osc_shape_mod[i]) {
                for (std::size_t w = 0; w < bank.count; ++w)
                    if (!user_wave_has_fundamental(bank.waves[w])) return false;
            } else if (bank.count == 1) {
                if (!user_wave_has_fundamental(bank.waves[0])) return false;
            } else {
                const float scaled = std::clamp(op.position, 0.0f, 1.0f) * static_cast<float>(bank.count - 1);
                const auto lo = static_cast<std::size_t>(std::floor(scaled));
                const auto hi = std::min(bank.count - 1, lo + 1);
                if (!user_wave_has_fundamental(bank.waves[lo])) return false;
                if (hi != lo && scaled > static_cast<float>(lo) && !user_wave_has_fundamental(bank.waves[hi])) return false;
            }
        }
        if (op.coarse == 0) zero_level += op.level;
        else if (op.coarse < 0) below_level += op.level;
        else above_level += op.level;
    }

    if (patch.sub.level > 0.0f) {
        if (all_pitch_bad || patch.sub.octave < -1) return false;
        below_level += patch.sub.level;
    }

    if (!(zero_level > 0.0f)) return false;
    if (below_level > zero_level || above_level > zero_level) return false;
    if (patch.noise.level >= zero_level) return false;
    return true;
}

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
        wave_synth_written_pitch,
        true,
        true,
    };
    return provider;
}

} // namespace kj::native
