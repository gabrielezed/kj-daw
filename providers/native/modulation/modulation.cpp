#include <kj/native/modulation.hpp>

#include "../dsp/dynamics.hpp"
#include "../dsp/modulated_delay.hpp"
#include "../mix/scales.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <string_view>

// MIX-015 (#334). One native modulation effect with Chorus and Flanger modes, built on the shared moving delay line.
namespace kj::native {
namespace {
enum Id : std::size_t { mode, rate, sync, depth, delay, feedback, mix, voices, stereo_phase, low_cut, lfo_shape, count };

constexpr ParameterChoice modes[]{{0, "Chorus"}, {1, "Flanger"}};
constexpr ParameterChoice shapes[]{{0, "Sine"}, {1, "Triangle"}};
constexpr ParameterChoice note_values[]{{0, "Off"}, {1, "1/32"}, {2, "1/16 T"}, {3, "1/16"}, {4, "1/8 T"},
    {5, "1/16 D"}, {6, "1/8"}, {7, "1/4 T"}, {8, "1/8 D"}, {9, "1/4"}, {10, "1/2 T"}, {11, "1/4 D"}, {12, "1/2"}};
constexpr std::int64_t note_ticks[]{0, 120, 160, 240, 320, 360, 480, 640, 720, 960, 1280, 1440, 1920};
constexpr std::int32_t chorus_only[]{0}, no_sync[]{0};
constexpr ParameterCondition in_chorus[]{{"mode", chorus_only}};
constexpr ParameterCondition free_rate[]{{"sync", no_sync}};

constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                     std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1,
        std::int32_t{0}, choices};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}

constexpr auto parameters = [] {
    std::array<ParameterDescriptor, count> list{};
    list[mode] = choice("mode", "Mode", modes, "Chorus thickens with several voices; Flanger sweeps one short delay.");
    list[rate] = quantity("rate", "Rate", "Hz", .02, 10, .01, .5, "LFO speed while Sync is off.", ParameterScale::logarithmic);
    list[rate].active_when = free_rate;
    list[sync] = choice("sync", "Sync", note_values,
        "LFO cycle as a note value that follows the tempo, from the song position. Off uses Rate.");
    list[depth] = quantity("depth", "Depth", "ms", 0, 20, .01, 2.,
        "How far the moving delay travels, in milliseconds. At 0 the delay stays at Base Delay.");
    list[delay] = quantity("delay", "Base Delay", "ms", .1, 40, .01, 6.,
        "Centre delay of the voices or flanger, in milliseconds.", ParameterScale::logarithmic);
    list[feedback] = quantity("feedback", "Feedback", "%", -95, 95, .1, 0.,
        "Feedback around the delay. Positive adds, negative inverts the comb; at 0 none.");
    list[mix] = quantity("mix", "Mix", "%", 0, 100, .1, 50., "Crossfade from dry to fully wet.");
    list[voices] = [] {
        ParameterDescriptor descriptor{"voices", "Voices", "", ParameterKind::integer, 1, 8, 1, std::int32_t{3}};
        descriptor.description = "Number of chorus voices. Flanger uses one voice.";
        descriptor.automatable = false;
        descriptor.active_when = in_chorus;
        return descriptor;
    }();
    list[stereo_phase] = quantity("stereo-phase", "Stereo Phase", "deg", -180, 180, 1, 90.,
        "Phase offset of the right channel's LFO, for stereo width.");
    list[low_cut] = quantity("low-cut", "Low Cut", "Hz", 20, 2'000, .01, 20.,
        "Removes low frequencies from the wet signal, 12 dB per octave. Off at 20 Hz.", ParameterScale::logarithmic);
    list[lfo_shape] = choice("lfo-shape", "LFO Shape", shapes, "Shape of the low-frequency oscillator.");
    return list;
}();

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

double wave(double cycles, bool triangle) noexcept {
    const auto p = cycles - std::floor(cycles);
    if (!triangle) return std::sin(2 * std::numbers::pi * p);
    const auto t = std::fmod(p + .75, 1.);
    return 4. * std::abs(t - .5) - 1.;
}

// Keeps normal levels linear for the comb response but bounds feedback runaway at the maximum settings.
float bounded(float value) noexcept {
    if (value > 1.5f) return 1.5f + .5f * std::tanh(value - 1.5f);
    if (value < -1.5f) return -1.5f + .5f * std::tanh(value + 1.5f);
    return value;
}

struct Discrete {
    int mode{}, voices{}, shape{}, sync{};
    bool operator==(const Discrete&) const = default;
};

class ModulationProcessor final : public RetainedProcessor {
public:
    ModulationProcessor(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto* stored = device_value(state_, parameters[i].id);
            wanted_[i] = stored ? number(*stored) : number(parameters[i].initial);
            goal_[i] = taken_[i] = smoothing_[i] = wanted_[i];
        }
    }

    ProcessorTiming activate() override {
        const auto capacity = std::max<std::size_t>(
            static_cast<std::size_t>(std::ceil(static_cast<double>(rate_) * .100)), 64);
        for (auto& line : lines_) line.prepare(capacity);
        clear();
        return {0, 10 * static_cast<std::int64_t>(rate_)};
    }
    void reset() noexcept override { phase_initialised_ = false; }
    void clear() override {
        for (auto& line : lines_) line.clear();
        for (auto& filter : filters_) filter.clear();
        free_phase_ = 0;
        phase_initialised_ = false;
        started_ = false;
        discrete_started_ = false;
        fading_ = false;
        fade_ = 0;
        settle_ = true;
        for (std::size_t i = 0; i < count; ++i) smoothing_[i] = goal_[i];
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = number(value);
        for (std::size_t i = 0; i < count; ++i) {
            if (parameters[i].id != id) continue;
            if (!(x >= parameters[i].minimum && x <= parameters[i].maximum)) return false;
            wanted_[i].store(x, std::memory_order_relaxed);
            changes_.fetch_add(1, std::memory_order_release);
            return true;
        }
        return false;
    }

    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> left,
                 std::span<float> right) noexcept override {
        const auto changed = changes_.load(std::memory_order_acquire);
        if (changed != seen_ || settle_) {
            seen_ = changed;
            for (std::size_t i = 0; i < count; ++i) {
                const auto value = wanted_[i].load(std::memory_order_relaxed);
                if (settle_ || value != taken_[i]) {
                    goal_[i] = value;
                    taken_[i] = value;
                }
            }
            settle_ = false;
        }
        const auto sample_rate = static_cast<double>(rate_);
        const auto param_keep = 1 - std::exp(-1 / (sample_rate * .005));
        std::size_t done = 0;
        while (done < left.size()) {
            for (const auto& point : context.parameters) {
                if (point.offset > done) break;
                if (point.index < count) goal_[point.index] = point.value;
            }
            auto count_now = left.size() - done;
            for (const auto& point : context.parameters)
                if (point.offset > done) { count_now = std::min(count_now, static_cast<std::size_t>(point.offset - done)); break; }
            run(context, done, left.subspan(done, count_now), right.subspan(done, count_now), param_keep);
            done += count_now;
        }
    }

private:
    struct Filter {
        dsp::PassFilter high;
        void clear() noexcept { high.clear(); }
    };

    DeviceState state_;
    unsigned rate_;
    std::array<dsp::ModulatedDelay, 2> lines_;
    std::array<Filter, 2> filters_;
    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::uint64_t seen_{};
    std::array<double, count> goal_{}, taken_{}, smoothing_{};
    double free_phase_{};
    Discrete active_{}, old_{};
    bool phase_initialised_{}, started_{}, discrete_started_{}, fading_{}, settle_{true};
    double fade_{};
    unsigned filter_counter_{};

    Discrete discrete_now() const noexcept {
        return {static_cast<int>(std::lround(goal_[mode])), static_cast<int>(std::lround(goal_[voices])),
                static_cast<int>(std::lround(goal_[lfo_shape])), static_cast<int>(std::lround(goal_[sync]))};
    }

    double synced_phase(const ProcessorContext& context, std::uint64_t frame, int sync_choice) const noexcept {
        if (sync_choice <= 0) return free_phase_;
        const auto ticks = note_ticks[static_cast<std::size_t>(std::clamp(sync_choice, 0, 12))];
        if (ticks <= 0) return free_phase_;
        if (context.clock) {
            const auto line = context.clock->tick(frame).value / ticks * ticks;
            const auto begin = context.clock->frame({line});
            const auto end = context.clock->frame({line + ticks});
            if (end > begin) return std::fmod(static_cast<double>(frame - begin) / static_cast<double>(end - begin), 1.);
        }
        const auto tempo = context.milli_bpm ? context.milli_bpm : 120'000u;
        const auto period = static_cast<double>(rate_) * 60'000. * static_cast<double>(ticks) /
                            (960. * static_cast<double>(tempo));
        return period > 0 ? std::fmod(static_cast<double>(frame) / period, 1.) : 0.;
    }

    struct Wet {
        float out{};
        float feedback{};
    };
    Wet read_wet(const Discrete& d, std::size_t channel, const ProcessorContext& context, std::uint64_t frame) const noexcept {
        const auto capacity = static_cast<double>(lines_[channel].capacity());
        const auto phase_offset = channel ? smoothing_[stereo_phase] / 360. : 0.;
        const auto base_phase = synced_phase(context, frame, d.sync);
        const auto depth_frames = std::max(0., smoothing_[depth]) * static_cast<double>(rate_) / 1000;
        const auto base_frames = std::max(.1, smoothing_[delay]) * static_cast<double>(rate_) / 1000;
        const auto& line = lines_[channel];
        const auto tap = [&](double delay_frames) {
            const auto age = std::clamp(delay_frames - 1., 0., capacity - 3.);
            return line.tap_cubic(age);
        };
        const auto shape = d.shape != 0;
        if (d.mode != 0 || d.voices <= 1) {
            const auto lfo = wave(base_phase + phase_offset, shape);
            const auto value = tap(std::max(1., base_frames + depth_frames * lfo));
            return {value, value};
        }
        const auto n = std::clamp(d.voices, 1, 8);
        double total = 0;
        for (int v = 0; v < n; ++v) {
            const auto factor = n > 1 ? .75 + .5 * static_cast<double>(v) / static_cast<double>(n - 1) : 1.;
            const auto voice_phase = base_phase + phase_offset + static_cast<double>(v) / static_cast<double>(n);
            const auto lfo = wave(voice_phase, shape);
            total += tap(std::max(1., base_frames * factor + depth_frames * lfo));
        }
        // Keep the wet sum about as loud as one voice; the feedback path keeps the average so its loop gain is unchanged.
        return {static_cast<float>(total / std::sqrt(static_cast<double>(n))), static_cast<float>(total / static_cast<double>(n))};
    }

    void run(const ProcessorContext& context, std::size_t offset, std::span<float> left, std::span<float> right,
             double param_keep) noexcept {
        const auto sample_rate = static_cast<double>(rate_);
        for (std::size_t n = 0; n < left.size(); ++n) {
            const auto frame = context.frame + offset + n;
            for (std::size_t i = 0; i < count; ++i) {
                if (i == mode || i == voices || i == lfo_shape || i == sync) continue;
                smoothing_[i] += (goal_[i] - smoothing_[i]) * param_keep;
            }
            if (!phase_initialised_) {
                free_phase_ = std::fmod(std::max(0., smoothing_[rate]) * static_cast<double>(frame) / sample_rate, 1.);
                phase_initialised_ = true;
            }
            if (!started_) {
                active_ = discrete_now();
                old_ = active_;
                discrete_started_ = true;
                started_ = true;
            } else {
                const auto now = discrete_now();
                if (!discrete_started_) {
                    active_ = old_ = now;
                    discrete_started_ = true;
                } else if (!fading_ && !(now == active_)) {
                    old_ = active_;
                    active_ = now;
                    fade_ = 0;
                    fading_ = true;
                }
            }
            Wet old_l{}, old_r{};
            if (fading_) {
                old_l = read_wet(old_, 0, context, frame);
                old_r = read_wet(old_, 1, context, frame);
            }
            const auto new_l = read_wet(active_, 0, context, frame);
            const auto new_r = read_wet(active_, 1, context, frame);
            const auto blend = static_cast<float>(fading_ ? fade_ : 1.);
            const auto wet_l = fading_ ? old_l.out + (new_l.out - old_l.out) * blend : new_l.out;
            const auto wet_r = fading_ ? old_r.out + (new_r.out - old_r.out) * blend : new_r.out;
            const auto feedback_l = fading_ ? old_l.feedback + (new_l.feedback - old_l.feedback) * blend : new_l.feedback;
            const auto feedback_r = fading_ ? old_r.feedback + (new_r.feedback - old_r.feedback) * blend : new_r.feedback;
            if (fading_) {
                fade_ += 1. / (sample_rate * .020);
                if (fade_ >= 1.) { fade_ = 1.; fading_ = false; }
            }
            const auto xl = left[n], xr = right[n];
            const auto fb = static_cast<float>(smoothing_[feedback] / 100.);
            lines_[0].push(fb == 0.f ? xl : xl + fb * bounded(feedback_l));
            lines_[1].push(fb == 0.f ? xr : xr + fb * bounded(feedback_r));
            // Low cut on the wet signal, with the filter kept warm while bypassed.
            const auto low_mix = static_cast<float>(std::clamp((smoothing_[low_cut] - 20.) / 5., 0., 1.));
            if ((filter_counter_++ & 15u) == 0u) {
                for (auto& filter : filters_)
                    filter.high.tune(sample_rate, std::clamp(smoothing_[low_cut], 20., sample_rate * .45));
            }
            const auto out_l = wet_l + (static_cast<float>(filters_[0].high.high(wet_l)) - wet_l) * low_mix;
            const auto out_r = wet_r + (static_cast<float>(filters_[1].high.high(wet_r)) - wet_r) * low_mix;
            const auto wet = static_cast<float>(std::clamp(smoothing_[mix] / 100., 0., 1.));
            left[n] = wet == 0.f ? xl : xl + wet * (out_l - xl);
            right[n] = wet == 0.f ? xr : xr + wet * (out_r - xr);
            free_phase_ += std::max(0., smoothing_[rate]) / sample_rate;
            if (free_phase_ >= 1.) free_phase_ -= std::floor(free_phase_);
        }
    }
};

} // namespace

InstrumentProvider modulation() {
    InstrumentProvider provider{};
    provider.id = "kj.modulation";
    provider.name = "Modulation";
    provider.schema = 1;
    provider.parameters = parameters;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) {
        return std::make_unique<ModulationProcessor>(state, setup);
    };
    provider.in_place_changes = provider.timed_parameters = true;
    return provider;
}
} // namespace kj::native
