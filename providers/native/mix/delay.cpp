#include <kj/native/mix.hpp>

#include "../dsp/dynamics.hpp"
#include "../dsp/modulated_delay.hpp"
#include "scales.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <string_view>

// MIX-014 (#333). The extended native delay. Its first four controls keep the meaning and the exact arithmetic of
// the earlier delay when the new controls are at their neutral values, so older projects render sample-identically.
namespace kj::native {
namespace {
enum Id : std::size_t {
    mix, feedback, time, sync, link, time_right, sync_right, ping_pong, width, low_cut, high_cut,
    mod_rate, mod_depth, saturation, ducking, time_mode, count
};

constexpr std::int64_t note_ticks[]{0, 120, 160, 240, 320, 360, 480, 640, 720, 960, 1280, 1440, 1920};
constexpr ParameterChoice note_values[]{{0, "Off"}, {1, "1/32"}, {2, "1/16 T"}, {3, "1/16"}, {4, "1/8 T"},
    {5, "1/16 D"}, {6, "1/8"}, {7, "1/4 T"}, {8, "1/8 D"}, {9, "1/4"}, {10, "1/2 T"}, {11, "1/4 D"}, {12, "1/2"}};
constexpr ParameterChoice time_modes[]{{0, "Crossfade"}, {1, "Glide"}};
constexpr std::int32_t no_sync[]{0}, off[]{0};
constexpr ParameterCondition free_time[]{{"sync", no_sync}};
constexpr ParameterCondition free_right_time[]{{"link", off}, {"sync-right", no_sync}};
constexpr ParameterCondition unlinked[]{{"link", off}};
constexpr double sync_seconds = 2;

constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                     std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1,
        std::int32_t{0}, choices};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}
constexpr ParameterDescriptor toggle(std::string_view id, std::string_view label, bool initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::boolean, 0, 1, 1, initial};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}

constexpr auto parameters = [] {
    std::array<ParameterDescriptor, count> list{};
    list[mix] = quantity("mix", "Mix", "%", 0, 100, .1, 25., "Crossfade from dry to fully wet.");
    list[feedback] = quantity("feedback", "Feedback", "%", 0, 95, .1, 24.,
        "Level of each repeat against the previous one. The safe limit stays below oscillation.");
    list[time] = quantity("time", "Time", "ms", 1, 4001, .1, 251., "Left delay time while Sync is off.");
    list[time].active_when = free_time;
    list[sync] = choice("sync", "Sync", note_values,
        "Left delay time as a note value that follows the tempo. Above two seconds the time halves until it fits.");
    list[link] = toggle("link", "Link", true, "Right repeats follow the Left time and Sync.");
    list[time_right] = quantity("time-right", "Right Time", "ms", 1, 4001, .1, 251.,
        "Right delay time while Link is off and Right Sync is off.");
    list[time_right].active_when = free_right_time;
    list[sync_right] = choice("sync-right", "Right Sync", note_values,
        "Right delay time as a note value while Link is off.");
    list[sync_right].active_when = unlinked;
    list[ping_pong] = toggle("ping-pong", "Ping-Pong", false,
        "Feeds the repeats from left to right and back, instead of keeping the channels apart.");
    list[width] = quantity("width", "Width", "%", 0, 200, .1, 100.,
        "Width of the wet repeats. 100 % keeps the stereo image, 0 % makes the repeats mono.");
    list[low_cut] = quantity("low-cut", "Low Cut", "Hz", 20, 2000, .01, 20.,
        "Removes low frequencies from the repeats, 12 dB per octave. Off at 20 Hz.", ParameterScale::logarithmic);
    list[high_cut] = quantity("high-cut", "High Cut", "Hz", 500, 20'000, .01, 20'000.,
        "Removes high frequencies from each repeat, 12 dB per octave. Off at 20 kHz.", ParameterScale::logarithmic);
    list[mod_rate] = quantity("mod-rate", "Mod Rate", "Hz", .05, 10, .01, .5,
        "Speed of the delay time modulation.", ParameterScale::logarithmic);
    list[mod_depth] = quantity("mod-depth", "Mod Depth", "ms", 0, 20, .01, 0.,
        "How far the delay time moves, in milliseconds.");
    list[saturation] = quantity("saturation", "Saturation", "%", 0, 100, .1, 0.,
        "Gentle saturation in the feedback path. 0 % leaves the repeats unchanged.");
    list[ducking] = quantity("ducking", "Ducking", "%", 0, 100, .1, 0.,
        "Lowers the repeats by up to 24 dB while the dry sound plays. 0 % leaves them alone.");
    list[time_mode] = choice("time-mode", "Time Mode", time_modes,
        "How Time and Sync changes move to the new delay: crossfade between taps, or glide in pitch.");
    return list;
}();

// The schema 1 controls, before ADR-053 stored values in real units.
constexpr std::array earlier_parameters{
    quantity("mix", "Wet Mix", "%", 0, 100, .1, 25., ""),
    quantity("feedback", "Feedback", "%", 0, 60, .1, 24., ""),
    quantity("time", "Time", "ms", 1, 501, .1, 251., "")};

DeviceState migrate(const DeviceState& original) {
    auto state = original;
    if (state.schema == 1) state = migrate_positions<earlier_parameters>(state);
    if (state.schema != 2) throw Error(ErrorCode::missing, "Unsupported effect schema");
    state.schema = 3;
    const auto add = [&](std::string_view id, ParameterValue value) {
        if (!device_value(state, id)) state.parameters.push_back({std::string(id), std::move(value)});
    };
    const auto old_time = device_value(state, "time") ? std::optional<ParameterValue>(*device_value(state, "time")) : std::nullopt;
    for (const auto& parameter : parameters) add(parameter.id, parameter.initial);
    // An unlinked right time starts where the old single time was, so opening Link off does not jump.
    if (old_time)
        for (auto& entry : state.parameters)
            if (entry.id == "time-right") entry.value = *old_time;
    std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    return state;
}
int migrate_lane(const DeviceState& written, std::string_view id, int value) {
    return migrate_position<earlier_parameters>(written, id, value);
}

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

// Reads a synced delay from the project clock. Mirrors the earlier delay's grid rule.
double synced_delay(const ProcessorContext& context, std::uint64_t frame, std::int32_t choice_index, unsigned rate,
                    double limit) noexcept {
    const auto lag_of = [&](unsigned tempo, std::int64_t ticks) {
        return static_cast<double>(rate) * 60'000. * static_cast<double>(ticks) / (960. * static_cast<double>(tempo));
    };
    auto ticks = note_ticks[static_cast<std::size_t>(choice_index)];
    while (ticks > 0 && lag_of(context.milli_bpm, ticks) > limit) ticks /= 2;
    if (ticks <= 0) return 1.;
    auto lag = std::round(lag_of(context.milli_bpm, ticks));
    if (context.clock) {
        const auto line = context.clock->tick(frame).value / ticks * ticks;
        const auto begin = context.clock->frame({line}), end = context.clock->frame({line + ticks});
        const auto current = static_cast<double>(end - begin);
        const auto previous = line ? static_cast<double>(begin - context.clock->frame({line - ticks})) : current;
        if (std::abs(current - previous) > 1.5 && std::max(current, previous) <= limit) {
            lag = previous + static_cast<double>(frame - begin) * ((current - previous) / current);
        } else if (std::abs(current - lag) > 1.5) {
            lag = std::min(current, limit);
        }
    }
    return std::clamp(lag, 1., limit);
}

class DelayProcessor final : public RetainedProcessor {
public:
    DelayProcessor(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto* stored = device_value(state_, parameters[i].id);
            wanted_[i] = stored ? number(*stored) : number(parameters[i].initial);
            goal_[i] = taken_[i] = smoothing_[i] = legacy_values_[i] = wanted_[i];
        }
        legacy_broken_ = !neutral(goal_);
    }

    ProcessorTiming activate() override {
        const auto seconds = 4.001 + 0.020 + 0.050;
        const auto capacity = std::max<std::size_t>(static_cast<std::size_t>(std::ceil(static_cast<double>(rate_) * seconds)),
                                                    2 * static_cast<std::size_t>(rate_) + 8);
        for (auto& line : lines_) line.prepare(capacity);
        clear();
        return {0, 10 * static_cast<std::int64_t>(rate_)};
    }
    void reset() noexcept override { restart_ = true; }
    void clear() override {
        for (auto& line : lines_) line.clear();
        for (auto& channel : tone_) channel.clear();
        for (auto& mover : movers_) mover = {};
        envelope_ = 0;
        phase_ = 0;
        phase_initialised_ = false;
        started_ = false;
        restart_ = false;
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
        const auto attack = 1 - std::exp(-1 / (sample_rate * .005));
        const auto release = 1 - std::exp(-1 / (sample_rate * .12));
        const auto fade_step = 1 / (sample_rate * .030);
        std::size_t done = 0;
        while (done < left.size()) {
            for (const auto& point : context.parameters) {
                if (point.offset > done) break;
                if (point.index < count) goal_[point.index] = point.value;
            }
            auto count_now = left.size() - done;
            for (const auto& point : context.parameters)
                if (point.offset > done) { count_now = std::min(count_now, static_cast<std::size_t>(point.offset - done)); break; }

            bool was_legacy = false;
            if (!legacy_broken_) {
                was_legacy = true;
                bool same = true;
                for (std::size_t i = 0; i < count; ++i)
                    if (goal_[i] != legacy_values_[i]) { same = false; break; }
                if (!same || !neutral(goal_)) legacy_broken_ = true;
            }
            if (!legacy_broken_) {
                run_legacy(context, done, left.subspan(done, count_now), right.subspan(done, count_now));
            } else {
                if (!new_started_) {
                    if (was_legacy) {
                        const auto frame = context.frame + done;
                        const auto limit = static_cast<double>(lines_[0].capacity() - 8);
                        for (std::size_t c = 0; c < 2; ++c)
                            movers_[c].reset(base_delay(context, frame, c, legacy_values_, limit, true));
                        started_ = true;
                    }
                    new_started_ = true;
                }
                run_new(context, done, count_now, left.subspan(done, count_now), right.subspan(done, count_now),
                        param_keep, attack, release, fade_step);
            }
            done += count_now;
        }
    }

private:
    struct Mover {
        double current{};
        double from{};
        double to{};
        double fade{};
        bool fading{};
        void reset(double delay) noexcept {
            current = from = to = delay;
            fade = 0;
            fading = false;
        }
    };
    struct Tone {
        dsp::PassFilter low, high;
        void clear() noexcept { low.clear(); high.clear(); }
    };

    static bool neutral(const std::array<double, count>& p) noexcept {
        return p[link] > .5 && p[ping_pong] < .5 && std::abs(p[width] - 100.) < 1e-9 &&
               std::abs(p[low_cut] - 20.) < 1e-9 && std::abs(p[high_cut] - 20'000.) < 1e-9 &&
               std::abs(p[mod_depth]) < 1e-12 && std::abs(p[saturation]) < 1e-12 && std::abs(p[ducking]) < 1e-12;
    }

    DeviceState state_;
    unsigned rate_;
    std::array<dsp::ModulatedDelay, 2> lines_;
    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::uint64_t seen_{};
    std::array<double, count> goal_{}, taken_{}, smoothing_{}, legacy_values_{};
    std::array<Mover, 2> movers_{};
    std::array<Tone, 2> tone_{};
    double envelope_{};
    double phase_{};
    bool phase_initialised_{};
    bool legacy_broken_{};
    bool new_started_{};
    bool started_{};
    bool restart_{};
    bool settle_{true};
    unsigned tone_counter_{};

    static bool free_channel(std::size_t channel, const std::array<double, count>& p) noexcept {
        if (channel == 1 && p[link] > .5) return free_channel(0, p);
        if (channel == 1) return std::lround(p[sync_right]) == 0;
        return std::lround(p[sync]) == 0;
    }
    double base_delay(const ProcessorContext& context, std::uint64_t frame, std::size_t channel,
                      const std::array<double, count>& p, double limit, bool round_free) const noexcept {
        if (channel == 1 && p[link] > .5) return base_delay(context, frame, 0, p, limit, round_free);
        const auto sync_limit = std::min(limit, 2. * static_cast<double>(rate_));
        const auto free_frames = [&](double milliseconds) {
            const auto frames = std::max(1., milliseconds * static_cast<double>(rate_) / 1000);
            return round_free ? std::max(1., std::round(frames)) : frames;
        };
        if (channel == 1) {
            const auto sync_choice = static_cast<std::int32_t>(std::lround(p[sync_right]));
            if (sync_choice != 0) return synced_delay(context, frame, sync_choice, rate_, sync_limit);
            return free_frames(p[time_right]);
        }
        const auto sync_choice = static_cast<std::int32_t>(std::lround(p[sync]));
        if (sync_choice != 0) return synced_delay(context, frame, sync_choice, rate_, sync_limit);
        return free_frames(p[time]);
    }

    void legacy_config(double* p) const noexcept {
        for (std::size_t i = 0; i < count; ++i) p[i] = legacy_values_[i];
    }

    void run_legacy(const ProcessorContext& context, std::size_t offset, std::span<float> left,
                    std::span<float> right) noexcept {
        double p[count];
        legacy_config(p);
        const auto wet = static_cast<float>(p[mix] / 100);
        const auto feedback_gain = static_cast<float>(p[feedback] / 100);
        const auto sync_choice = static_cast<std::int32_t>(std::lround(p[sync]));
        if (sync_choice == 0) {
            const auto delay = static_cast<std::size_t>(std::round(static_cast<double>(rate_) * p[time] / 1000));
            for (std::size_t i = 0; i < left.size(); ++i) {
                const auto age = delay > 0 ? delay - 1 : 0;
                const auto yl = lines_[0].sample(age), yr = lines_[1].sample(age);
                const auto xl = left[i], xr = right[i];
                lines_[0].push(xl + feedback_gain * yl);
                lines_[1].push(xr + feedback_gain * yr);
                left[i] = xl + wet * (yl - xl);
                right[i] = xr + wet * (yr - xr);
            }
            return;
        }
        const auto capacity = 2. * static_cast<double>(rate_);
        const auto lag_of = [&](unsigned tempo, std::int64_t ticks) {
            return static_cast<double>(rate_) * 60'000. * static_cast<double>(ticks) / (960. * static_cast<double>(tempo));
        };
        for (std::size_t done = 0; done < left.size();) {
            const auto local = offset + done;
            auto frame = context.frame + local;
            auto ticks = note_ticks[static_cast<std::size_t>(sync_choice)];
            while (lag_of(context.milli_bpm, ticks) > capacity) ticks /= 2;
            auto count = left.size() - done;
            auto lag = std::round(lag_of(context.milli_bpm, ticks)), drift = 0.;
            if (context.clock) {
                const auto line = context.clock->tick(frame).value / ticks * ticks;
                const auto begin = context.clock->frame({line}), end = context.clock->frame({line + ticks});
                const auto previous = line ? static_cast<double>(begin - context.clock->frame({line - ticks}))
                                           : static_cast<double>(end - begin);
                const auto current = static_cast<double>(end - begin);
                if (end > frame) count = std::min(count, static_cast<std::size_t>(end - frame));
                if (std::abs(current - previous) > 1.5 && std::max(current, previous) <= capacity) {
                    drift = (current - previous) / current;
                    lag = previous + static_cast<double>(frame - begin) * drift;
                } else if (std::abs(current - lag) > 1.5) {
                    lag = std::min(current, capacity);
                }
            }
            for (std::size_t i = 0; i < count; ++i, lag += drift) {
                const auto whole = static_cast<std::size_t>(std::max(lag, 1.));
                const auto part = static_cast<float>(lag - static_cast<double>(whole));
                const auto yl = std::lerp(lines_[0].sample(whole - 1), lines_[0].sample(whole), part);
                const auto yr = std::lerp(lines_[1].sample(whole - 1), lines_[1].sample(whole), part);
                const auto at = done + i;
                const auto xl = left[at], xr = right[at];
                lines_[0].push(xl + feedback_gain * yl);
                lines_[1].push(xr + feedback_gain * yr);
                left[at] = xl + wet * (yl - xl);
                right[at] = xr + wet * (yr - xr);
            }
            done += count;
        }
    }

    void run_new(const ProcessorContext& context, std::size_t offset, std::size_t size, std::span<float> left,
                 std::span<float> right, double param_keep, double attack, double release, double fade_step) noexcept {
        (void)size;
        const auto capacity = static_cast<double>(lines_[0].capacity());
        const auto limit = std::max(8., capacity - 8.);
        const auto sample_rate = static_cast<double>(rate_);
        const auto time_mode_glide = goal_[time_mode] > .5;
        for (std::size_t n = 0; n < left.size(); ++n) {
            const auto frame = context.frame + offset + n;
            if (!started_) {
                for (std::size_t c = 0; c < 2; ++c)
                    movers_[c].reset(std::clamp(base_delay(context, frame, c, goal_, limit, smoothing_[mod_depth] <= 1e-9), 1., limit));
                started_ = true;
                new_started_ = true;
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (i == time || i == sync || i == link || i == time_right || i == sync_right || i == ping_pong || i == time_mode) continue;
                smoothing_[i] += (goal_[i] - smoothing_[i]) * param_keep;
            }
            const auto xl = left[n], xr = right[n];
            // Delay time targets; each channel moves independently unless linked.
            const auto round_free = smoothing_[mod_depth] <= 1e-9;
            std::array<double, 2> target{};
            for (std::size_t c = 0; c < 2; ++c)
                target[c] = std::clamp(base_delay(context, frame, c, goal_, limit, round_free), 1., limit);
            // Stereo modulation is shared phase with a quarter-cycle offset between left and right.
            const auto depth_frames = smoothing_[mod_depth] * sample_rate / 1000;
            const auto rate_hz = std::max(0., smoothing_[mod_rate]);
            if (!phase_initialised_) {
                phase_ = std::fmod(rate_hz * static_cast<double>(frame) / sample_rate, 1.);
                phase_initialised_ = true;
            }
            const auto off_l = depth_frames * std::sin(2 * std::numbers::pi * phase_);
            const auto off_r = depth_frames * std::sin(2 * std::numbers::pi * phase_ + std::numbers::pi / 2);
            phase_ += rate_hz / sample_rate;
            if (phase_ >= 1.) phase_ -= std::floor(phase_);

            std::array<double, 2> y{};
            for (std::size_t c = 0; c < 2; ++c) {
                auto& mover = movers_[c];
                const auto target_delay = target[c];
                double a = mover.current, b = mover.current, blend = 0.;
                if (time_mode_glide) {
                    const auto delta = target_delay - mover.current;
                    const auto max_step = .5;
                    if (std::abs(delta) <= max_step) mover.current = target_delay;
                    else mover.current += std::copysign(max_step, delta);
                    a = b = mover.current;
                } else {
                    const auto free = free_channel(c, goal_);
                    const auto change = free ? std::abs(target_delay - mover.current) > 1e-6
                                             : std::abs(target_delay - mover.current) > 4.;
                    if (!mover.fading && change) {
                        mover.from = mover.current;
                        mover.to = target_delay;
                        mover.fade = 0;
                        mover.fading = true;
                    }
                    if (mover.fading) {
                        // The target of a running fade stays fixed; a newer target starts another fade when it ends.
                        a = mover.from;
                        b = mover.to;
                        blend = mover.fade;
                        mover.fade += fade_step;
                        if (mover.fade >= 1.) {
                            mover.fade = 1.;
                            mover.current = mover.to;
                            mover.fading = false;
                        }
                    } else {
                        mover.current = target_delay;
                        a = b = mover.current;
                    }
                }
                const auto mod = c == 0 ? off_l : off_r;
                const auto age_a = std::clamp(a + mod - 1., 0., capacity - 3.);
                const auto age_b = std::clamp(b + mod - 1., 0., capacity - 3.);
                const auto va = lines_[c].tap_cubic(age_a);
                const auto vb = blend > 0. ? lines_[c].tap_cubic(age_b) : va;
                y[c] = va + (vb - va) * blend;
            }

            // Feedback path: gentle saturation, then the tone filters.
            const auto sat = smoothing_[saturation] / 100.;
            const auto sat_drive = 1. + sat * 3.;
            const auto colour_input_l = static_cast<float>(sat > 1e-9 ? std::tanh(sat_drive * static_cast<double>(y[0])) / sat_drive : y[0]);
            const auto colour_input_r = static_cast<float>(sat > 1e-9 ? std::tanh(sat_drive * static_cast<double>(y[1])) / sat_drive : y[1]);
            const auto low_mix = std::clamp((smoothing_[low_cut] - 20.) / 5., 0., 1.);
            const auto high_mix = std::clamp((20'000. - smoothing_[high_cut]) / 500., 0., 1.);
            if ((tone_counter_++ & 15u) == 0u) {
                for (std::size_t c = 0; c < 2; ++c) {
                    tone_[c].low.tune(sample_rate, std::clamp(smoothing_[low_cut], 20., sample_rate * .45));
                    tone_[c].high.tune(sample_rate, std::clamp(smoothing_[high_cut], 20., sample_rate * .45));
                }
            }
            std::array<float, 2> coloured{};
            const std::array<float, 2> colour_in{colour_input_l, colour_input_r};
            for (std::size_t c = 0; c < 2; ++c) {
                const auto hp = static_cast<float>(tone_[c].low.high(colour_in[c]));
                const auto a = low_mix > 0.f ? colour_in[c] + (hp - colour_in[c]) * static_cast<float>(low_mix) : colour_in[c];
                const auto lp = static_cast<float>(tone_[c].high.low(a));
                coloured[c] = high_mix > 0.f ? a + (lp - a) * static_cast<float>(high_mix) : a;
            }
            const auto fb_gain = static_cast<float>(smoothing_[feedback] / 100.);
            const auto ping = goal_[ping_pong] > .5;
            if (ping) {
                const auto mono = (xl + xr) * .5f;
                lines_[0].push(mono + fb_gain * coloured[1]);
                lines_[1].push(fb_gain * coloured[0]);
            } else {
                lines_[0].push(xl + fb_gain * coloured[0]);
                lines_[1].push(xr + fb_gain * coloured[1]);
            }
            auto wet_l = static_cast<float>(y[0]), wet_r = static_cast<float>(y[1]);
            const auto width_value = static_cast<float>(smoothing_[width] / 100.);
            if (std::abs(width_value - 1.f) > 1e-6f) {
                const auto mid = (wet_l + wet_r) * .5f, side = (wet_l - wet_r) * .5f;
                wet_l = mid + width_value * side;
                wet_r = mid - width_value * side;
            }
            const auto duck_amount = std::max(0., smoothing_[ducking] / 100.);
            const auto peak = std::max(std::abs(xl), std::abs(xr));
            envelope_ += (peak - envelope_) * (peak > envelope_ ? attack : release);
            if (duck_amount > 1e-9) {
                const auto gain = static_cast<float>(std::exp(-2.762 * duck_amount * envelope_));
                wet_l *= gain;
                wet_r *= gain;
            }
            const auto wet_amount = std::clamp(smoothing_[mix] / 100., 0., 1.);
            const auto wetf = static_cast<float>(wet_amount);
            left[n] = wetf == 0.f ? xl : xl + wetf * (wet_l - xl);
            right[n] = wetf == 0.f ? xr : xr + wetf * (wet_r - xr);
        }
    }
};

} // namespace

InstrumentProvider delay() {
    InstrumentProvider provider{};
    provider.id = "kj.delay";
    provider.name = "Delay";
    provider.schema = 3;
    provider.parameters = parameters;
    provider.migrate = migrate;
    provider.migrate_automation = migrate_lane;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) {
        return std::make_unique<DelayProcessor>(state, setup);
    };
    provider.in_place_changes = provider.timed_parameters = true;
    return provider;
}
} // namespace kj::native
