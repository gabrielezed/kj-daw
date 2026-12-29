#include <kj/native/drum.hpp>

#include "../dsp/pitch.hpp"
#include "engine.hpp"
#include "sounds.hpp"
#include "tuning.hpp"

#include <atomic>
#include <bit>
#include <cmath>
#include <optional>

// INST-004 (#210): one drum or percussion sound per track, made of tone, noise, metal and a sample.
namespace kj::native {
namespace {

using namespace drumming;

constexpr std::array audio{AudioBindingDescriptor{sample_binding, "Sample", false, 2, "sample-level"}};
constexpr unsigned longest_tail = 120; // Seconds

class Drum final : public RetainedProcessor {
public:
    Drum(const DeviceState& state, const ProcessorSetup& setup) : state_(state), values_(values_of(state)), rate_(setup.rate) {
        if (!setup.audio.empty()) audio_ = setup.audio.front();
        for (std::size_t i = 0; i < count; ++i) live_[i].store(values_[i], std::memory_order_relaxed);
    }
    void prepare(std::stop_token stop) override {
        std::shared_ptr<const SampleReader> sample;
        if (audio_ && !audio_->samples.empty()) sample = std::make_shared<const SampleReader>(*audio_, stop);
        engine_.prepare(rate_, values_, sample);
        const auto seconds = std::clamp(Engine::longest(values_, sample.get()) + .02, 1., static_cast<double>(longest_tail));
        tail_ = static_cast<std::int64_t>(std::floor(seconds * rate_));
    }
    ProcessorTiming activate() override {
        engine_.reset();
        return {0, tail_};
    }
    void reset() noexcept override { engine_.reset(); }
    void clear() override { engine_.reset(); }
    void deactivate() noexcept override {}
    DeviceState capture() const override {
        auto state = state_;
        for (auto& entry : state.parameters)
            if (const auto index = find_parameter(entry.id); index < count) entry.value = value_of(index, live_[index].load(std::memory_order_acquire));
        return state;
    }
    bool deliver(std::string_view id, ParameterValue value) override {
        const auto index = find_parameter(id);
        if (index == count) return false;
        const auto& descriptor = parameters[index];
        const bool right_kind = descriptor.kind == ParameterKind::boolean ? std::holds_alternative<bool>(value)
                              : descriptor.kind == ParameterKind::continuous ? std::holds_alternative<double>(value) : std::holds_alternative<std::int32_t>(value);
        if (!right_kind) return false;
        const auto raw = number(value);
        if (!(raw >= descriptor.minimum && raw <= descriptor.maximum)) return false;
        live_[index].store(raw, std::memory_order_relaxed);
        changed_.fetch_or(std::uint64_t{1} << index, std::memory_order_release);
        return true;
    }
    void process(ProcessorContext context, std::span<const ProcessorEvent> events, std::span<float> left, std::span<float> right) noexcept override {
        std::ranges::fill(left, 0.f);
        std::ranges::fill(right, 0.f);
        for (auto bits = changed_.exchange(0, std::memory_order_acquire); bits; bits &= bits - 1) {
            const auto index = static_cast<std::size_t>(std::countr_zero(bits));
            engine_.set(index, live_[index].load(std::memory_order_relaxed), engine_.knob_frames());
        }
        const auto points = context.parameters;
        std::size_t point = 0, event = 0;
        for (std::size_t begin = 0; begin < left.size();) {
            for (; point < points.size() && points[point].offset <= begin; ++point) {
                const auto& [offset, index, value] = points[point];
                if (index < count && parameters[index].automatable && std::isfinite(value))
                    engine_.set(index, std::clamp(value, parameters[index].minimum, parameters[index].maximum), static_cast<std::uint32_t>(parameter_point_frames));
            }
            const auto end = point < points.size() ? std::min<std::size_t>(points[point].offset, left.size()) : left.size();
            auto last = event;
            while (last < events.size() && events[last].offset < end) ++last;
            engine_.process(context.frame + begin, events.subspan(event, last - event), begin, left.subspan(begin, end - begin), right.subspan(begin, end - begin));
            event = last;
            begin = end;
        }
    }

private:
    static_assert(count <= 64);
    DeviceState state_;
    Values values_;
    unsigned rate_;
    std::optional<ResolvedAudioAsset> audio_;
    std::int64_t tail_{};
    std::array<std::atomic<double>, count> live_{};
    std::atomic<std::uint64_t> changed_{};
    Engine engine_;
};

void check(const DeviceState& state) {
    if (!state.opaque.empty()) throw Error(ErrorCode::invalid, "The drum has no other data than its parameters");
    const auto values = values_of(state);
    if (values[sample_start] >= values[sample_end]) throw Error(ErrorCode::invalid, "The sample must start before it ends");
}

std::vector<DeviceParameter> detect_pitch(const DeviceOperationContext& context) {
    if (context.audio.size() != 1) throw Error(ErrorCode::missing, "Assign an available sample");
    const auto& sample = context.audio.front();
    const auto frames = static_cast<std::uint64_t>(sample.samples.size() / sample.channels);
    const auto values = values_of(context.state);
    const auto begin = static_cast<std::uint64_t>(values[sample_start] / 100 * static_cast<double>(frames));
    const auto end = std::min(frames, static_cast<std::uint64_t>(std::ceil(values[sample_end] / 100 * static_cast<double>(frames))));
    const auto pitch = begin < end ? dsp::detect_pitch(sample, begin, end) : std::nullopt;
    if (!pitch) throw Error(ErrorCode::invalid, "No stable pitch was found in the played region");
    const auto heard = pitch->frequency * std::exp2(values[sample_pitch] / 12);
    const auto exact = 69 + 12 * std::log2(heard / 440);
    const auto note = std::clamp(static_cast<std::int32_t>(std::lround(exact)), 0, 127);
    return {{"note", note}, {"cents", std::clamp(static_cast<std::int32_t>(std::lround((exact - note) * 100)), -100, 100)},
            {"frequency", std::clamp(heard, 1., 100'000.)}, {"confidence", std::clamp(pitch->confidence * 100, 0., 100.)}};
}

constexpr std::array detected{
    ParameterDescriptor{"note", "Detected Note", "note", ParameterKind::integer, 0, 127, 1, std::int32_t{60}},
    ParameterDescriptor{"cents", "Offset", "ct", ParameterKind::integer, -100, 100, 1, std::int32_t{0}},
    ParameterDescriptor{"frequency", "Frequency", "Hz", ParameterKind::continuous, 1, 100'000, .01, 440.},
    ParameterDescriptor{"confidence", "Confidence", "%", ParameterKind::continuous, 0, 100, .01, 0.},
};

constexpr std::string_view clear_tone_needed = "The tone is on, not much quieter than the other sources, and settles on its pitch while it sounds";

const std::array operations{
    DeviceOperation{"load-sound", "Load Sound", "Replaces every setting with a factory sound. An assigned sample stays, at level zero",
                    DeviceOperationKind::mutation, load_sound_arguments(), {}, {}, false, load_sound, nullptr, true},
    DeviceOperation{"detect-pitch", "Detect Pitch",
                    "Estimates the pitch of the played part of the sample at its present Pitch, to tune the tone to it",
                    DeviceOperationKind::query, {}, detected, "A sample is assigned and its played part holds a stable pitch", true, nullptr, detect_pitch},
    DeviceOperation{"tune-to-key", "Tune to Key", "Moves the tone to the nearest root or fifth of a key. Noise, metal and sample stay as they are",
                    DeviceOperationKind::mutation, key_arguments(), {}, clear_tone_needed, false, tune_to_key},
    DeviceOperation{"key-tuning", "Key Tuning", "Tells where Tune to Key would move the tone, and by how many cents",
                    DeviceOperationKind::query, key_arguments(), tuning_results(), clear_tone_needed, false, nullptr, key_tuning},
};

} // namespace

const InstrumentProvider& drum() {
    static const InstrumentProvider provider = [] {
        InstrumentProvider drum{"kj.drum", "Drum", 1, parameters, nullptr, check};
        drum.audio_bindings = audio;
        drum.post_note_seconds = longest_tail;
        drum.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Drum>(state, setup); };
        drum.operations = operations;
        drum.in_place_changes = true;
        drum.timed_parameters = true;
        return drum;
    }();
    return provider;
}

} // namespace kj::native
