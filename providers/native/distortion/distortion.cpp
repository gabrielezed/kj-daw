#include <kj/native/distortion.hpp>

#include "../mix/scales.hpp"
#include "voices.hpp"

#include <atomic>
#include <memory>

// MIX-008 (#192). Everything between the two rate changes happens at the high rate:
//   lows   = input - high-pass(input)                      the part that stays clean
//   wet    = tone(steady(1/focus(style(drive * focus(input - lows))))) * automatic level
//   output = mix * (wet + clean-lows * lows) + (1 - mix) * input
// The curves delay by averages of neighbors, so the lows and the input pass the same averages and stay in time.
namespace kj::native {
namespace {
using namespace distorting;

enum Id : std::size_t {
    style, drive, hardness, bias, low_split, clean_lows, focus, tone, react, react_threshold, react_attack, react_release,
    target, auto_level, output, wet, oversampling, count
};
enum class Target { stereo, mid, side };
enum class Listen { output, difference, key };

constexpr ParameterChoice styles[]{{0, "Clip"}, {1, "Tube"}, {2, "Overdrive"}, {3, "Fuzz"}, {4, "High Gain"}, {5, "Octave"}, {6, "Fold"}};
static_assert(std::size(styles) == style_count);
constexpr ParameterChoice targets[]{{0, "Stereo"}, {1, "Mid"}, {2, "Side"}};
constexpr ParameterChoice factors[]{{0, "2x"}, {1, "4x"}, {2, "8x"}};
constexpr std::int32_t curved_styles[]{0, 1, 2, 3, 4, 5};
constexpr ParameterCondition curved[]{{"style", curved_styles}};

constexpr double lowest_split = 20, highest_tone = 20'000;
constexpr auto logarithmic = ParameterScale::logarithmic;

constexpr ParameterDescriptor grouped(ParameterDescriptor descriptor, std::string_view group) {
    descriptor.group = group;
    return descriptor;
}
constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                     std::int32_t initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1, initial, choices};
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
    list[style] = grouped(choice("style", "Style", styles, 0,
        "Clip: warmth to hard clipping. Tube: soft and warm. Overdrive keeps the attack. Fuzz is woolly. High Gain: metal. "
        "Octave: up. Fold: synths, best at 8x."), "Drive");
    list[drive] = grouped(quantity("drive", "Drive", "dB", 0, most_drive, .01, 12., "How hard the sound is pushed into the curve."), "Drive");
    list[hardness] = grouped(quantity("hardness", "Hardness", "%", 0, 100, .1, 25., "From round to square corners. Harder is brighter."), "Drive");
    list[hardness].active_when = curved;
    list[bias] = grouped(quantity("bias", "Bias", "%", -100, 100, .1, 0.,
        "Bends one side of the wave more than the other: even harmonics, then a broken, gated sound."), "Drive");
    list[low_split] = grouped(quantity("low-split", "Low Split", "Hz", lowest_split, 1'000, .01, lowest_split,
        "The sound below this frequency goes around the distortion, in phase. Off at 20 Hz.", logarithmic), "Tone");
    list[clean_lows] = grouped(quantity("clean-lows", "Clean Lows", "%", 0, 100, .1, 100.,
        "Level of the lows under Low Split. 100 keeps them clean, 0 removes them for a tight sound."), "Tone");
    list[focus] = grouped(quantity("focus", "Focus", "dB", -12, 12, .01, 0.,
        "Positive distorts the highs more, negative the lows. The balance of the sound stays the same."), "Tone");
    list[tone] = grouped(quantity("tone", "Tone", "Hz", 400, highest_tone, .01, highest_tone,
        "Darkens the distorted sound only, 12 dB per octave. Off at 20 kHz.", logarithmic), "Tone");
    list[react] = grouped(quantity("react", "React", "dB", -24, 24, .01, 0.,
        "How much the key raises or lowers the drive when it is 12 dB over the threshold. 0 is off."), "React");
    list[react_threshold] = grouped(quantity("react-threshold", "React Threshold", "dBFS", -60, 0, .01, -30., "Key level at which the drive starts to move."), "React");
    list[react_attack] = grouped(quantity("react-attack", "React Attack", "ms", .1, 100, .001, 5., "How fast the drive follows a rising key.", logarithmic), "React");
    list[react_release] = grouped(quantity("react-release", "React Release", "ms", 5, 1'000, .01, 100., "How fast the drive returns.", logarithmic), "React");
    list[target] = grouped(choice("target", "Target", targets, 0, "Which part of the stereo image is distorted."), "Output");
    list[auto_level] = grouped(toggle("auto-level", "Auto Level", true,
        "Keeps the loudness about the same at any drive and style. It follows the settings and never the sound, so it cannot pump."), "Output");
    list[output] = grouped(quantity("output", "Output Level", "dB", -36, 36, .01, 0., "Level after the distortion."), "Output");
    list[wet] = grouped(quantity("mix", "Mix", "%", 0, 100, .1, 100., "Crossfade from the input to the distorted sound, in phase."), "Output");
    list[oversampling] = grouped(choice("oversampling", "Oversampling", factors, 1,
        "Higher is cleaner on bright sounds and high drive, for more CPU. The short delay is compensated."), "Output");
    list[oversampling].restarts = true;
    return list;
}();

enum Reading : std::size_t { read_input, read_key, read_drive, read_output, read_count };
constexpr ReadingDescriptor readings[]{
    {"input", "Input", "dBFS", -100, 40, "Peak of the louder input channel."},
    {"key", "Key", "dBFS", -100, 40, "Peak of the key, or of the input without one, that React compares with its threshold."},
    {"drive", "Drive", "dB", 0, most_drive, "Drive in use, with the part that React adds or takes away."},
    {"output", "Output", "dBFS", -100, 40, "Peak of the louder output channel."}};
static_assert(std::size(readings) == read_count);

constexpr ParameterChoice listen_choices[]{{0, "Output"}, {1, "Difference"}, {2, "Key"}};
constexpr std::array listening{
    choice("listen", "Listen", listen_choices, 0, "Hear the result, only what the distortion changes, or the key."),
    toggle("equal-loudness", "Equal Loudness", false, "Plays the result as loud as the input, for a fair comparison.")};

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

// How far React moves for a key level, from 0 to 1.
double reach(double level, double threshold) noexcept { return std::clamp((level - threshold) / 12, 0., 1.); }

// Raises the highs and lowers the lows by the same amount around 1 kHz, and its exact inverse.
struct Tilt {
    double b0{1}, b1{}, a1{};
    void tune(double rate, double decibels) noexcept {
        const auto w = std::tan(std::numbers::pi * 1'000 / rate), gain = dsp::amplitude(decibels), scale = 1 / (1 + w * gain);
        b0 = (gain + w) * scale;
        b1 = (w - gain) * scale;
        a1 = (w * gain - 1) * scale;
    }
    double apply(double& state, double x) const noexcept {
        const auto y = b0 * x + state;
        state = b1 * x - a1 * y;
        return y;
    }
    double undo(double& state, double y) const noexcept {
        const auto x = (y - state) / b0;
        state = b1 * x - a1 * y;
        return x;
    }
};

class Distortion final : public RetainedProcessor {
public:
    Distortion(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate) {
        // Shared tables are ready before the audio thread needs them.
        (void)level_table();
        (void)soft_table();
        (void)Rates::filters();
        for (std::size_t i = 0; i < count; ++i) {
            const auto* stored = device_value(state_, parameters[i].id);
            wanted_[i] = number(stored ? *stored : parameters[i].initial);
        }
    }

    ProcessorTiming activate() override {
        factor_ = 2u << static_cast<unsigned>(wanted_[oversampling]);
        fast_ = static_cast<double>(rate_) * factor_;
        latency_ = Rates::latency(factor_) + static_cast<unsigned>(Treble::delay);
        entry_frames_ = std::max(1u, rate_ / 100);
        poles_ = Poles(fast_);
        rise_ = 1 - dsp::keep(rate_, .002);
        fall_ = 1 - dsp::keep(rate_, .060);
        window_frames_ = std::max(1u, rate_ / 100);
        window_.allocate(window_frames_);
        drives_.allocate(Rates::up_delay(factor_));
        for (auto& channel : channels_) {
            channel.dry.allocate(latency_);
            channel.key.allocate(latency_);
            channel.treble.design(factor_);
            channel.steady.tune(rate_);
        }
        clear();
        return {latency_, 0};
    }
    void reset() noexcept override { settle_ = true; }
    void clear() override {
        for (auto& channel : channels_) channel.clear();
        window_.clear();
        key_peak_ = -1;
        amount_ = 0;
        loud_in_ = loud_out_ = 0;
        match_ = 1;
        ticks_ = entry_ = 0;
        meters_ = {};
        settle_ = true;
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }
    const ReadingFeed* readings() const noexcept override { return feed_.get(); }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = number(value);
        if (id == listening[0].id) { if (!(x >= 0 && x <= 2)) return false; listen_ = static_cast<int>(x); return true; }
        if (id == listening[1].id) { equal_ = x != 0; return true; }
        const auto found = std::ranges::find(parameters, id, &ParameterDescriptor::id);
        if (found == parameters.end() || found->restarts || !(x >= found->minimum && x <= found->maximum)) return false;
        wanted_[static_cast<std::size_t>(found - parameters.begin())].store(x, std::memory_order_relaxed);
        changes_.fetch_add(1, std::memory_order_release);
        return true;
    }

    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept override {
        if (const auto changes = changes_.load(std::memory_order_acquire); changes != seen_ || settle_) {
            seen_ = changes;
            for (std::size_t i = 0; i < count; ++i)
                if (const auto value = wanted_[i].load(std::memory_order_relaxed); value != taken_[i] || settle_) goal_[i] = taken_[i] = value;
        }
        external_ = !context.key_left.empty();
        auto point = context.parameters.begin();
        const auto take = [&](std::size_t until) {
            for (; point != context.parameters.end() && point->offset <= until; ++point) goal_[point->index] = point->value;
        };
        for (std::size_t done = 0; done < left.size();) {
            if (settle_ || ticks_ == tick_frames) {
                take(done);
                ticks_ = 0;
                update(std::exchange(settle_, false));
            }
            const auto size = std::min(left.size() - done, tick_frames - ticks_);
            const auto part = [&](auto samples) { return samples.empty() ? samples : samples.subspan(done, size); };
            run(part(left), part(right), part(context.key_left), part(context.key_right));
            ticks_ += size;
            done += size;
        }
        take(left.size());
    }

private:
    static constexpr std::size_t tick_frames = Rates::limit, most = tick_frames * 8;

    // The constant part of a signal: everything under 2.5 Hz, so steep that it takes nothing from the audible range and
    // leaves the phase of the lows alone. A plain high-pass would cancel part of the bass beside the clean signal.
    struct Steady {
        dsp::PassFilter first, second;
        void tune(double rate) noexcept { first.tune(rate, 2.5); second.tune(rate, 2.5); }
        void clear() noexcept { first.clear(); second.clear(); }
        void rest() noexcept { first.rest(); second.rest(); }
        double push(double x) noexcept { return second.low(first.low(x)); }
    };
    struct Channel {
        Rates rates;
        dsp::PassFilter split, tone;
        std::array<Voice, 2> voices;
        Steady steady;
        Treble treble;
        dsp::Delay dry, key;
        double tilt{}, untilt{}, constant{};
        std::array<double, averages> before{};
        // Everything that the distorted sound passes.
        void clear_sound() noexcept {
            rates.clear();
            split.clear();
            tone.clear();
            for (auto& voice : voices) voice.clear();
            steady.clear();
            treble.clear();
            tilt = untilt = constant = 0;
            before = {};
        }
        void clear() noexcept {
            clear_sound();
            dry.clear();
            key.clear();
        }
    };
    // Values that a tick computes once and the frames follow in a straight line.
    struct Smooth {
        double value{}, step{};
        void aim(double goal, bool now) noexcept {
            if (now || std::abs(goal - value) < 1e-9) { value = goal; step = 0; }
            else step = (goal - value) / static_cast<double>(tick_frames);
        }
        double next() noexcept { return value += step; }
        bool used() const noexcept { return value != 0 || step != 0; }
    };
    struct Running {
        Style style{};
        LevelTable::Line before{}, line{};
        bool moving{};
        Control last{};
        double level{1}, drive{-1}; // Of the last frame.
    };

    // In silence every decaying value would become a denormal number, which processors compute many times slower.
    void rest() noexcept {
        const auto end = [](double& value) { if (std::abs(value) < 1e-30) value = 0; };
        for (auto& channel : channels_) {
            channel.split.rest();
            channel.tone.rest();
            channel.steady.rest();
            for (auto& voice : channel.voices) voice.rest();
            for (auto* value : {&channel.tilt, &channel.untilt, &channel.constant}) end(*value);
        }
        for (auto* value : {&amount_, &loud_in_, &loud_out_}) end(*value);
    }

    // Sixteen frames of settings. `now` skips every transition.
    void update(bool now) noexcept {
        rest();
        // Knobs and lanes arrive within about 5 ms, switches and choices at once.
        const auto share = 1 - dsp::keep(static_cast<double>(rate_) / tick_frames, .0015);
        for (std::size_t i = 0; i < count; ++i)
            now_[i] = now || parameters[i].kind != ParameterKind::continuous || std::abs(goal_[i] - now_[i]) < 1e-9
                ? goal_[i] : now_[i] + (goal_[i] - now_[i]) * share;

        // A new part of the image starts from silence, so the effect fades out before and back in after.
        const auto wanted = static_cast<Target>(static_cast<int>(now_[target]));
        if (now) {
            target_ = wanted;
            present_.aim(1, true);
            waiting_ = 0;
        } else if (wanted != target_ && present_.value <= 1e-9) {
            target_ = wanted;
            for (auto& channel : channels_) channel.clear_sound();
            waiting_ = 2 * latency_;
        }
        if (!now) {
            waiting_ -= std::min(waiting_, tick_frames);
            const auto step = 200. * tick_frames / rate_; // 5 ms
            present_.aim(wanted != target_ || waiting_ ? std::max(0., present_.value - step) : std::min(1., present_.value + step), false);
        }

        // A new style runs beside the old one while they blend.
        const auto chosen = static_cast<Style>(static_cast<int>(now_[style]));
        if (now) {
            running_[active_].style = chosen;
            blend_.aim(1, true);
        } else if (blend_.value >= 1 - 1e-9 && chosen != running_[active_].style) {
            active_ = 1 - active_;
            auto& next = running_[active_];
            next.style = chosen;
            next.before = next.line = level_table().line(chosen, now_[hardness] / 100, now_[bias] / 100);
            const auto current = running_[1 - active_].drive;
            next.last = {stage_gains(chosen, current), bias_.value};
            next.level = level_of(next, current);
            for (auto& channel : channels_) channel.voices[active_].clear();
            blend_.aim(0, true);
        }
        if (!now) blend_.aim(std::min(1., blend_.value + 50. * tick_frames / rate_), false); // 20 ms
        curve_ = Curve(now_[hardness] / 100);
        for (auto& voice : running_) {
            // The level moves from the old to the new line within the tick.
            voice.before = voice.line;
            voice.line = level_table().line(voice.style, now_[hardness] / 100, now_[bias] / 100);
            if (now) voice.before = voice.line;
            voice.moving = voice.before != voice.line;
            voice.drive = -1; // The level of the same drive may have changed.
        }

        // At the end of their ranges the split and the tone fade out completely, so they switch off without a step.
        split_.aim(std::min(1., (now_[low_split] - lowest_split) / 5), now);
        dark_.aim(std::min(1., (highest_tone - now_[tone]) / 2'000), now);
        tilted_ = now_[focus] != 0;
        tilt_.tune(fast_, now_[focus]);
        for (auto& channel : channels_) {
            if (split_.used()) channel.split.tune(fast_, now_[low_split]); else channel.split.clear();
            if (dark_.used()) channel.tone.tune(fast_, now_[tone]); else channel.tone.clear();
            if (!tilted_) channel.tilt = channel.untilt = 0;
        }

        drive_.aim(now_[drive], now);
        bias_.aim(offset(now_[bias] / 100), now);
        wet_.aim(now_[wet] / 100, now);
        lows_.aim(now_[clean_lows] / 100, now);
        gain_.aim(dsp::amplitude(now_[output]), now);
        react_.aim(now_[react], now);
        attack_ = 1 - dsp::keep(rate_, now_[react_attack] / 1000);
        release_ = 1 - dsp::keep(rate_, now_[react_release] / 1000);

        const bool fair = equal_.load(std::memory_order_relaxed);
        if (fair && loud_out_ > 1e-10 && loud_in_ > 1e-10) match_ = std::clamp(std::sqrt(loud_in_ / loud_out_), .016, 63.);
        else if (!fair) match_ = 1;
        // Listening controls and the automatic level fade over about 5 ms.
        const auto heard = static_cast<Listen>(listen_.load(std::memory_order_relaxed));
        const auto fade = [&](Smooth& item, double goal) { item.aim(now || std::abs(goal - item.value) < 1e-4 ? goal : item.value + (goal - item.value) * share, now); };
        fade(automatic_, now_[auto_level] != 0 ? 1 : 0);
        fade(hear_output_, heard == Listen::output ? match_ : 0);
        fade(hear_difference_, heard == Listen::difference ? 1 : 0);
        fade(hear_key_, heard == Listen::key ? 1 : 0);

        if (now) {
            drives_.clear(static_cast<float>(drive_.value));
            for (auto& voice : running_) {
                voice.last = {stage_gains(voice.style, drive_.value), bias_.value};
                voice.level = level_of(voice, drive_.value);
            }
        }
    }

    // `way` goes from 0 to 1 within a tick.
    double level_of(const Running& voice, double amount, double way = 1) const noexcept {
        if (automatic_.value == 0) return 1;
        auto decibels = LevelTable::correction(voice.line, amount);
        if (voice.moving) decibels = way * decibels + (1 - way) * LevelTable::correction(voice.before, amount);
        return dsp::amplitude(automatic_.value * decibels);
    }

    void run(std::span<float> left, std::span<float> right, std::span<const float> key_left, std::span<const float> key_right) noexcept {
        const auto frames = left.size(), samples = frames * factor_;
        std::array<std::array<float, tick_frames>, 2> input, dry, key, processed;
        std::array<std::array<Control, tick_frames>, 2> controls;
        std::array<std::array<double, tick_frames>, 2> levels;
        const std::array<std::size_t, 2> slots{active_, 1 - active_};
        const std::size_t voices = blend_.step == 0 && blend_.value == 1 ? 1 : 2;

        const bool split = split_.used(), dark = dark_.used();
        std::array<double, 2> levels_before{running_[0].level, running_[1].level};
        for (std::size_t i = 0; i < frames; ++i) {
            // One broken sample must not silence the track for good.
            const auto clean = [](float x) { return std::isfinite(x) ? std::clamp(x, -1e4f, 1e4f) : 0.f; };
            input[0][i] = clean(left[i]);
            input[1][i] = clean(right[i]);
            const std::array<float, 2> ear{external_ ? clean(key_left[i]) : input[0][i], external_ ? clean(key_right[i]) : input[1][i]};
            const auto loudest = std::max(std::abs(ear[0]), std::abs(ear[1]));
            meters_[read_input] = std::max(meters_[read_input], std::max(std::abs(input[0][i]), std::abs(input[1][i])));
            meters_[read_key] = std::max(meters_[read_key], loudest);
            for (std::size_t c = 0; c < 2; ++c) {
                dry[c][i] = channels_[c].dry.push(input[c][i]);
                key[c][i] = channels_[c].key.push(ear[c]);
            }

            // The peak of 10 ms holds the level of a tone down to 50 Hz still.
            const auto peak = window_.push(loudest, window_frames_);
            const auto depth = react_.next();
            if (depth == 0) {
                amount_ = 0;
                key_peak_ = -1;
            } else {
                if (peak != key_peak_) key_level_ = dsp::decibels(std::max(1e-9f, key_peak_ = peak));
                const auto wanted = reach(key_level_, now_[react_threshold]);
                amount_ += (wanted - amount_) * (wanted > amount_ ? attack_ : release_);
            }
            const auto base = drive_.next();
            // The drive waits for the sound on its way up, so a hit of the key meets the same moment of the input.
            const auto used = static_cast<double>(drives_.push(static_cast<float>(std::clamp(base + depth * amount_, 0., most_drive))));
            meters_[read_drive] = std::max(meters_[read_drive], static_cast<float>(used));
            bias_.next();
            automatic_.next();
            for (std::size_t v = 0; v < voices; ++v) {
                auto& voice = running_[slots[v]];
                if (used != voice.drive || automatic_.step != 0 || voice.moving) {
                    voice.level = level_of(voice, used, static_cast<double>(ticks_ + i + 1) / tick_frames);
                    gains_[slots[v]] = stage_gains(voice.style, used);
                    voice.drive = used;
                }
                controls[slots[v]][i] = {gains_[slots[v]], bias_.value};
                levels[slots[v]][i] = voice.level;
            }
            auto& mixing = mixing_[i];
            blend_.next();
            mixing = {split_.next(), dark_.next(), blend_.value, wet_.next(), lows_.next(), gain_.next(), present_.next(), hear_output_.next(), hear_difference_.next(), hear_key_.next()};
        }

        const bool part = target_ != Target::stereo;
        if (part) {
            const auto sign = target_ == Target::mid ? .5f : -.5f;
            for (std::size_t i = 0; i < frames; ++i) input[0][i] = .5f * input[0][i] + sign * input[1][i];
        }
        for (std::size_t c = 0; c < (part ? 1u : 2u); ++c) {
            auto& channel = channels_[c];
            std::array<float, most> raised;
            std::array<double, most> clean, highs, sum;
            channel.rates.up(factor_, std::span<const float>(input[c]).first(frames), std::span(raised).first(samples));
            for (std::size_t i = 0; i < frames; ++i) {
                const auto& mixing = mixing_[i];
                for (std::size_t n = i * factor_; n < (i + 1) * factor_; ++n) {
                    const double x = raised[n];
                    const auto lows = split ? mixing.split * (x - channel.split.high(x)) : 0.;
                    // The clean part passes the averages of the curves in one step: 1 4 6 4 1.
                    auto line = (1 - mixing.wet) * x + mixing.wet * mixing.lows * lows;
                    for (auto& before : channel.before) {
                        const auto mean = (line + before) / 2;
                        before = line;
                        line = mean;
                    }
                    clean[n] = line;
                    highs[n] = tilted_ ? tilt_.apply(channel.tilt, x - lows) : x - lows;
                }
            }
            std::ranges::fill(std::span(sum).first(samples), 0.);
            for (std::size_t v = 0; v < voices; ++v) {
                const auto slot = slots[v];
                std::array<double, most> bent;
                channel.voices[slot].run<true>(running_[slot].style, curve_, poles_, running_[slot].last, std::span<const Control>(controls[slot]).first(frames),
                                               rise_, fall_, std::span<const double>(highs).first(samples), std::span(bent).first(samples));
                auto level = levels_before[slot];
                for (std::size_t i = 0; i < frames; ++i) {
                    const auto step = (levels[slot][i] - level) / factor_, share = v ? 1 - mixing_[i].blend : mixing_[i].blend;
                    for (std::size_t n = i * factor_; n < (i + 1) * factor_; ++n) sum[n] += share * (level += step) * bent[n];
                    level = levels[slot][i];
                }
            }
            for (std::size_t i = 0; i < frames; ++i) {
                double total = 0;
                const auto constant = channel.constant;
                for (std::size_t n = i * factor_; n < (i + 1) * factor_; ++n) {
                    auto y = tilted_ ? tilt_.undo(channel.untilt, sum[n]) : sum[n];
                    total += y;
                    y -= constant;
                    if (dark) y += mixing_[i].dark * (channel.tone.low(y) - y);
                    raised[n] = static_cast<float>(clean[n] + mixing_[i].wet * y);
                }
                channel.constant = channel.steady.push(total / factor_);
            }
            channel.rates.down(factor_, std::span<const float>(raised).first(samples), std::span(processed[c]).first(frames));
            for (auto& sample : std::span(processed[c]).first(frames)) sample = channel.treble.push(sample);
        }
        for (std::size_t v = 0; v < voices; ++v) running_[slots[v]].last = controls[slots[v]][frames - 1];

        finish(left, right, dry, key, processed);
    }

    void finish(std::span<float> left, std::span<float> right, const auto& dry, const auto& key, const auto& processed) noexcept {
        const auto weight = 1 - keep_loud_;
        for (std::size_t i = 0; i < left.size(); ++i) {
            const auto& mixing = mixing_[i];
            const std::array<double, 2> in{dry[0][i], dry[1][i]};
            std::array<double, 2> out;
            if (target_ == Target::stereo) out = {mixing.gain * processed[0][i], mixing.gain * processed[1][i]};
            else {
                const auto sign = target_ == Target::mid ? 1. : -1.;
                const auto change = mixing.gain * processed[0][i] - (in[0] + sign * in[1]) / 2;
                out = {in[0] + change, in[1] + sign * change};
            }
            for (std::size_t c = 0; c < 2; ++c) if (mixing.present != 1) out[c] = in[c] + mixing.present * (out[c] - in[c]);
            loud_in_ += (in[0] * in[0] + in[1] * in[1] - loud_in_) * weight;
            loud_out_ += (out[0] * out[0] + out[1] * out[1] - loud_out_) * weight;
            const auto mixed = [&](std::size_t c) {
                return static_cast<float>(mixing.output * out[c] + mixing.difference * (out[c] - in[c]) + mixing.key * key[c][i]);
            };
            left[i] = mixed(0);
            right[i] = mixed(1);
            meters_[read_output] = std::max(meters_[read_output], static_cast<float>(std::max(std::abs(out[0]), std::abs(out[1]))));
            if (++entry_ == entry_frames_) publish();
        }
    }

    void publish() noexcept {
        entry_ = 0;
        auto values = std::exchange(meters_, {});
        for (const auto level : {read_input, read_key, read_output})
            values[level] = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, values[level])), -100., 40.));
        feed_->publish(values);
    }

    DeviceState state_;
    unsigned rate_, factor_{4}, latency_{}, entry_frames_{1}, entry_{};
    double fast_{}, rise_{}, fall_{};
    Poles poles_;
    std::array<Channel, 2> channels_{};
    std::unique_ptr<ReadingFeed> feed_{std::make_unique<ReadingFeed>()};
    std::array<float, read_count> meters_{};

    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::atomic<int> listen_{};
    std::atomic<bool> equal_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::uint64_t seen_{};
    std::array<double, count> taken_{}, goal_{}, now_{}; // Last delivered, aimed at, and in use.
    bool settle_{true}, external_{}, tilted_{};

    std::size_t ticks_{}, active_{}, waiting_{};
    Target target_{};
    Curve curve_;
    Tilt tilt_;
    std::array<Running, 2> running_{};
    std::array<Gains, 2> gains_{};
    Smooth split_, dark_; // How much of the split and of the tone filter is in use.
    Smooth drive_, bias_, wet_, lows_, gain_, react_, automatic_, present_, blend_, hear_output_, hear_difference_, hear_key_;
    struct Mixing { double split, dark, blend, wet, lows, gain, present, output, difference, key; };
    std::array<Mixing, tick_frames> mixing_{};

    dsp::SlidingMaximum window_;
    std::size_t window_frames_{1};
    dsp::Delay drives_;
    float key_peak_{-1};
    double key_level_{-180}, amount_{}, attack_{}, release_{};
    const double keep_loud_{dsp::keep(rate_, 1)};
    double loud_in_{}, loud_out_{}, match_{1};
};

// Schemas 1 and 2 had these parameters and the choice `curve`. Schema 1 stored them as positions (ADR-053).
constexpr std::array earlier{
    quantity("drive", "Drive", "dB", 0, 36, .01, 9., ""),
    quantity("tone", "Tone", "Hz", 400, 20'000, .01, 20'000., "", logarithmic),
    quantity("output", "Output Level", "dB", -24, 0, .01, 0., "")};

DeviceState migrate(const DeviceState& original) {
    auto state = original.schema == 1 ? migrate_positions<earlier>(original) : original;
    if (state.schema != 2) throw Error(ErrorCode::missing, "Unsupported effect schema");
    state.schema = 3;
    const auto* stored = device_value(state, "curve");
    const auto* curve = stored ? std::get_if<std::int32_t>(stored) : nullptr;
    const auto shape = curve ? *curve : 0; // Soft Clip, Hard Clip or Fold
    if ((stored && !curve) || shape < 0 || shape > 2) throw Error(ErrorCode::invalid, "Device parameter has an invalid type or value");
    std::erase_if(state.parameters, [](const DeviceParameter& item) { return item.id == "curve"; });
    const auto add = [&](std::string_view id, ParameterValue value) {
        if (!device_value(state, id)) state.parameters.push_back({std::string(id), std::move(value)});
    };
    // What the earlier distortion used where a value was left out.
    for (const auto& parameter : earlier) add(parameter.id, parameter.initial);
    add("style", static_cast<std::int32_t>(shape == 2 ? Style::fold : Style::clip));
    if (shape != 2) add("hardness", shape == 1 ? 100. : 0.);
    add("auto-level", false);
    std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    return state;
}

constexpr std::array curve_arguments{quantity("level", "Input Level", "dBFS", -100, 20, .01, -10., "Distance of the input from zero.")};
constexpr std::array curve_results{
    quantity("positive", "Positive", "", -1'000, 1'000, 0, 0., "Output for a positive input at this level, where 1 is full scale."),
    quantity("negative", "Negative", "", -1'000, 1'000, 0, 0., "Output for a negative input at this level. A mirror of the positive one without bias.")};
std::vector<DeviceParameter> static_curve(const DeviceOperationContext& context) {
    const auto value = [&](Id id) {
        const auto* stored = device_value(context.state, parameters[id].id);
        return number(stored ? *stored : parameters[id].initial);
    };
    const auto kind = static_cast<Style>(static_cast<int>(value(style)));
    const Curve curve(value(hardness) / 100);
    const auto gains = stage_gains(kind, value(drive));
    const auto level = value(auto_level) == 0 ? 1.
        : dsp::amplitude(LevelTable::correction(level_table().line(kind, value(hardness) / 100, value(bias) / 100), value(drive)));
    const auto share = value(wet) / 100, gain = dsp::amplitude(value(output)), size = dsp::amplitude(number(context.arguments.front().value));
    const auto out = [&](double x) {
        return std::clamp(gain * ((1 - share) * x + share * level * at_rest(kind, curve, offset(value(bias) / 100), gains, x)), -1'000., 1'000.);
    };
    return {{"positive", out(size)}, {"negative", out(-size)}};
}
constexpr DeviceOperation operations[]{{"static-curve", "Static Curve",
    "Returns the output for an input level at the current settings, without the filters and without React.",
    DeviceOperationKind::query, curve_arguments, curve_results, {}, false, nullptr, static_curve}};
} // namespace

InstrumentProvider distortion() {
    InstrumentProvider provider{};
    provider.id = "kj.distortion";
    provider.name = "Distortion";
    provider.schema = 3;
    provider.parameters = parameters;
    provider.migrate = migrate;
    provider.migrate_automation = migrate_position<earlier>;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Distortion>(state, setup); };
    provider.operations = operations;
    provider.key_input = provider.in_place_changes = provider.timed_parameters = true;
    provider.listening = listening;
    provider.readings = readings;
    return provider;
}
} // namespace kj::native
