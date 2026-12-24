#include <kj/native/compressor.hpp>

#include "../dsp/dynamics.hpp"
#include "../dsp/oversampler.hpp"
#include "../mix/scales.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <utility>

// MIX-004 (#172). The effect adds only what it changes, so a signal without reduction passes untouched:
//   output = delay(input) * makeup + downsample((gain - 1) * upsample(input))
namespace kj::native {
namespace {
enum Id : std::size_t {
    style, threshold, ratio, knee, range, attack, release, auto_release, hold, lookahead, key_low_cut, key_high_cut,
    channel_link, target, makeup, auto_makeup, wet, oversampling, count
};
enum class Style { clean, punch, glue, opto, variable_mu };
enum class Target { stereo, mid, side };
enum class Listen { output, difference, key, input };

constexpr ParameterChoice styles[]{{0, "Clean"}, {1, "Punch"}, {2, "Glue"}, {3, "Opto"}, {4, "Variable-Mu"}};
constexpr ParameterChoice targets[]{{0, "Stereo"}, {1, "Mid"}, {2, "Side"}};
constexpr ParameterChoice lookaheads[]{{0, "Off"}, {1, "1 ms"}, {2, "2 ms"}, {3, "5 ms"}, {4, "10 ms"}};
constexpr ParameterChoice factors[]{{0, "Off"}, {1, "2x"}, {2, "4x"}};
constexpr double lookahead_ms[]{0, 1, 2, 5, 10};
constexpr std::int32_t stereo_only[]{0};
constexpr ParameterCondition linked[]{{"target", stereo_only}};

constexpr double lowest_cut = 10, highest_cut = 30'000;
constexpr auto logarithmic = ParameterScale::logarithmic;

constexpr ParameterDescriptor grouped(ParameterDescriptor descriptor, std::string_view group) {
    descriptor.group = group;
    return descriptor;
}
constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                     std::string_view help, bool restarts = false) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1, std::int32_t{0}, choices};
    descriptor.description = help;
    descriptor.automatable = false;
    descriptor.restarts = restarts;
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
    list[style] = grouped(choice("style", "Style", styles,
        "Clean suits any source. Punch lets the start of a hit pass. Glue suits buses. Opto and Variable-Mu level voices and bass."), "Level");
    list[threshold] = grouped(quantity("threshold", "Threshold", "dBFS", -60, 0, .01, -18., "Level at which the reduction starts."), "Level");
    list[ratio] = grouped(quantity("ratio", "Ratio", ":1", 1, 100, .01, 4.,
        "How much the level above the threshold shrinks. 100 holds it at the threshold.", logarithmic), "Level");
    list[knee] = grouped(quantity("knee", "Knee", "dB", 0, 72, .01, 12., "Width of the soft transition around the threshold."), "Level");
    list[range] = grouped(quantity("range", "Range", "dB", 0, 60, .01, 60., "Largest reduction."), "Level");
    list[attack] = grouped(quantity("attack", "Attack", "ms", .005, 250, .001, 10., "How fast the reduction grows.", logarithmic), "Time");
    list[release] = grouped(quantity("release", "Release", "ms", 1, 2500, .01, 100., "How fast the reduction ends.", logarithmic), "Time");
    list[auto_release] = grouped(toggle("auto-release", "Auto Release", true,
        "Recovers fast after single peaks and slowly from a sustained level. Release scales both."), "Time");
    list[hold] = grouped(quantity("hold", "Hold", "ms", 0, 500, .01, 0., "How long the reduction stays before it ends.",
                                  ParameterScale::quadratic), "Time");
    list[lookahead] = grouped(choice("lookahead", "Look-ahead", lookaheads,
        "Reacts this much before the sound. Delays the track by the same time, which KJ compensates.", true), "Time");
    list[key_low_cut] = grouped(quantity("key-low-cut", "Key Low Cut", "Hz", lowest_cut, 2000, .01, lowest_cut,
        "Removes low frequencies from what the detector hears, 12 dB per octave. Off at 10 Hz.", logarithmic), "Key");
    list[key_high_cut] = grouped(quantity("key-high-cut", "Key High Cut", "Hz", 200, highest_cut, .01, highest_cut,
        "Removes high frequencies from what the detector hears, 12 dB per octave. Off at 30 kHz.", logarithmic), "Key");
    list[channel_link] = grouped(quantity("link", "Link", "%", 0, 100, .1, 100., "At 100 % both channels get the reduction of the louder one."), "Output");
    list[channel_link].active_when = linked;
    list[target] = grouped(choice("target", "Target", targets, "Which part of the stereo image is compressed."), "Output");
    list[makeup] = grouped(quantity("makeup", "Makeup Gain", "dB", -36, 36, .01, 0., "Output gain after compression."), "Output");
    list[auto_makeup] = grouped(toggle("auto-makeup", "Auto Makeup", false,
        "Adds half of the reduction that a full-scale signal gets with these settings."), "Output");
    list[wet] = grouped(quantity("mix", "Mix", "%", 0, 100, .1, 100., "Crossfade from the input to the compressed sound."), "Output");
    list[oversampling] = grouped(choice("oversampling", "Oversampling", factors,
        "Cleaner fast reductions on bright sounds, for more CPU and a short delay that KJ compensates.", true), "Output");
    return list;
}();

enum Reading : std::size_t { read_input, read_key, read_left, read_right, read_output, read_count };
constexpr ReadingDescriptor readings[]{
    {"input", "Input", "dBFS", -100, 20, "Peak of the louder input channel."},
    {"key", "Key", "dBFS", -100, 20, "Level that the detector compares with the threshold."},
    {"reduction-left", "Reduction Left", "dB", 0, 60, "Gain reduction of the left or of the only processed channel."},
    {"reduction-right", "Reduction Right", "dB", 0, 60, "Gain reduction of the right or of the only processed channel."},
    {"output", "Output", "dBFS", -100, 20, "Peak of the louder output channel."}};
static_assert(std::size(readings) == read_count);

constexpr ParameterChoice listen_choices[]{{0, "Output"}, {1, "Difference"}, {2, "Key"}, {3, "Input"}};
constexpr std::array listening{
    choice("listen", "Listen", listen_choices, "Hear the result, only what the compressor changes, what the detector hears, or the input."),
    toggle("equal-loudness", "Equal Loudness", false, "Plays the result as loud as the input, for a fair comparison.")};

// The static behavior, shared by the audio thread and by the `static-curve` query.
struct Curve {
    Style style{};
    double threshold{}, ratio{}, knee{}, range{};

    // Level where the reduction starts.
    double start() const noexcept { return threshold - width() / 2; }
    double reduction(double level) const noexcept {
        if (style != Style::variable_mu) return std::min(range, dsp::compression(level, threshold, ratio, width()));
        // A detector behind the gain stage: the reduction r answers the output o = over - r with r = steep * o^2 / (o + bend),
        // so the ratio grows with the level as in a variable-mu valve. This is the point where the loop rests.
        const auto over = level - start(), bend = 6 + knee / 2, steep = std::min(ratio, 20.) - 1;
        if (over <= 0) return 0;
        const auto side = over - bend;
        const auto output = (side + std::sqrt(side * side + 4 * (steep + 1) * over * bend)) / (2 * (steep + 1));
        return std::clamp(over - output, 0., range);
    }

private:
    double width() const noexcept { return style == Style::opto ? knee + 18 : knee; }
};
double makeup_decibels(const Curve& curve, double gain, bool automatic) noexcept {
    return gain + (automatic ? curve.reduction(0) / 2 : 0.);
}

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

class Compressor final : public RetainedProcessor {
public:
    Compressor(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate) {
        for (std::size_t i = 0; i < count; ++i) {
            const auto* stored = device_value(state_, parameters[i].id);
            wanted_[i] = number(stored ? *stored : parameters[i].initial);
        }
    }

    ProcessorTiming activate() override {
        factor_ = 1u << static_cast<unsigned>(wanted_[oversampling]);
        ahead_ = static_cast<std::size_t>(std::lround(lookahead_ms[static_cast<std::size_t>(wanted_[lookahead])] * rate_ / 1000));
        latency_ = static_cast<unsigned>(ahead_) + dsp::Oversampler::latency(factor_);
        fast_ = static_cast<double>(rate_) * factor_;
        low_.tune(rate_, 160);
        entry_frames_ = std::max(1u, rate_ / 100);
        for (auto& channel : channels_) {
            channel.dry.allocate(latency_);
            channel.sound.allocate(ahead_ * factor_);
            channel.window.allocate(ahead_ + static_cast<std::size_t>(parameters[hold].maximum * rate_ / 1000) + 2);
        }
        clear();
        return {latency_, 0};
    }
    void reset() noexcept override { settle_ = true; }
    void clear() override {
        for (auto& channel : channels_) channel.clear();
        smooth_ = {};
        crest_peak_ = crest_mean_ = low_mean_ = memory_ = 0;
        crossing_ = period_ = 0;
        low_.clear();
        low_was_ = 0;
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
        if (id == listening[0].id) { if (!(x >= 0 && x <= 3)) return false; listen_ = static_cast<int>(x); return true; }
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
        for (std::size_t done = 0; done < left.size();) {
            for (; point != context.parameters.end() && point->offset <= done; ++point) goal_[point->index] = point->value;
            if (settle_) {
                ticks_ = 0;
                settle_ = false;
                update(true);
            }
            auto size = std::min(left.size() - done, block);
            if (point != context.parameters.end()) size = std::min(size, point->offset - done);
            const auto part = [&](auto samples) { return samples.empty() ? samples : samples.subspan(done, size); };
            run(part(left), part(right), part(context.key_left), part(context.key_right));
            done += size;
        }
    }

private:
    static constexpr std::size_t block = 64, tick_frames = 16, most = block * 4;
    static_assert(block <= dsp::Oversampler::limit);

    struct Channel {
        dsp::Oversampler audio, side;
        dsp::PassFilter low_cut, high_cut;
        dsp::Delay dry, sound;
        dsp::SlidingMaximum window;
        double mean{}, slow{}, onset{}, reduction{};
        void clear() noexcept {
            audio.clear();
            side.clear();
            low_cut.clear();
            high_cut.clear();
            dry.clear();
            sound.clear();
            window.clear();
            mean = slow = onset = reduction = 0;
        }
    };
    // Values that a tick computes once and the samples follow in a straight line.
    struct Smooth {
        double value{}, step{};
        void aim(double goal, bool now) noexcept {
            if (now || std::abs(goal - value) < 1e-9) { value = goal; step = 0; }
            else step = (goal - value) / static_cast<double>(tick_frames);
        }
        double next() noexcept { return value += step; }
    };
    struct Mixing { Smooth gain, wet, output, difference, key, input; };

    // In silence every decaying value would become a denormal number, which processors compute many times slower.
    void rest() noexcept {
        const auto end = [](double& value) { if (std::abs(value) < 1e-30) value = 0; };
        for (auto& channel : channels_) {
            for (auto* value : {&channel.mean, &channel.slow, &channel.onset, &channel.reduction}) end(*value);
            channel.low_cut.rest();
            channel.high_cut.rest();
        }
        low_.rest();
        for (auto* value : {&low_mean_, &crest_peak_, &crest_mean_, &memory_, &loud_in_, &loud_out_}) end(*value);
    }

    // Sixteen frames of settings. `now` skips every transition.
    void update(bool now) noexcept {
        rest();
        // Knobs and lanes arrive within about 5 ms, switches and choices at once.
        const auto share = 1 - dsp::keep(static_cast<double>(rate_) / tick_frames, .0015);
        for (std::size_t i = 0; i < count; ++i)
            now_[i] = now || parameters[i].kind != ParameterKind::continuous || std::abs(goal_[i] - now_[i]) < 1e-9
                ? goal_[i] : now_[i] + (goal_[i] - now_[i]) * share;
        curve_ = {static_cast<Style>(static_cast<int>(now_[style])), now_[threshold], now_[ratio], now_[knee], now_[range]};
        target_ = static_cast<Target>(static_cast<int>(now_[target]));
        lanes_ = target_ == Target::stereo && now_[channel_link] < 100 ? 2 : 1;
        link_ = target_ == Target::stereo ? now_[channel_link] / 100 : 0;
        frames_held_ = ahead_ + static_cast<std::size_t>(std::lround(now_[hold] * rate_ / 1000)) + 1;

        low_cut_ = now_[key_low_cut] > lowest_cut;
        high_cut_ = now_[key_high_cut] < highest_cut;
        for (auto& channel : channels_) {
            if (low_cut_) channel.low_cut.tune(fast_, now_[key_low_cut]);
            if (high_cut_) channel.high_cut.tune(fast_, now_[key_high_cut]);
        }

        const bool average = curve_.style == Style::glue || curve_.style == Style::opto;
        mean_share_ = average ? 1 - dsp::keep(fast_, curve_.style == Style::glue ? .010 : .020) : 0;
        // Below this level the curve gives no reduction, so the logarithm is not needed.
        quiet_ = dsp::amplitude(curve_.start());

        auto rise = now_[attack] / 1000, fall = now_[release] / 1000;
        const auto reduced = std::max(channels_[0].reduction, channels_[1].reduction);
        switch (curve_.style) {
        case Style::punch: rise /= 2.146; break; // Two equal filters reach 63 % after 2.146 of their time constants.
        case Style::glue: rise *= 1 + 2 * std::exp(-reduced / 2); break; // A slow onset while the reduction is small.
        case Style::opto:
            // The cell remembers how long and how deep the light was.
            memory_ += (reduced - memory_) * (1 - dsp::keep(static_cast<double>(rate_) / tick_frames, 2));
            fall *= 1 + 4 * memory_ / (memory_ + 6);
            break;
        case Style::variable_mu: fall *= 1 + 2 * std::exp(-reduced / 4); break; // Fast from a deep reduction, then slower.
        case Style::clean: break;
        }
        if (now_[auto_release] != 0) fall *= recovery(fall);
        rise_ = 1 - dsp::keep(fast_, rise);
        fall_ = dsp::keep(rate_, fall);

        const auto gain = dsp::amplitude(makeup_decibels(curve_, now_[makeup], now_[auto_makeup] != 0));
        const auto heard = static_cast<Listen>(listen_.load(std::memory_order_relaxed));
        if (equal_.load(std::memory_order_relaxed) && loud_out_ > 1e-10 && loud_in_ > 1e-10) match_ = std::clamp(std::sqrt(loud_in_ / loud_out_), .016, 63.);
        else if (!equal_.load(std::memory_order_relaxed)) match_ = 1;
        // Listening controls fade over about 5 ms.
        const auto fade = [&](Smooth& item, double goal) { item.aim(now || std::abs(goal - item.value) < 1e-4 ? goal : item.value + (goal - item.value) * share, now); };
        smooth_.gain.aim(gain, now);
        smooth_.wet.aim(now_[wet] / 100, now);
        fade(smooth_.output, heard == Listen::output ? match_ : 0);
        fade(smooth_.difference, heard == Listen::difference ? 1 : 0);
        fade(smooth_.key, heard == Listen::key ? 1 : 0);
        fade(smooth_.input, heard == Listen::input ? 1 : 0);
    }

    // How much slower or faster than its knob the automatic release is. The crest factor separates single peaks from a
    // sustained level. A release never ends within two periods of a strong low tone, because it would follow the wave.
    double recovery(double seconds) const noexcept {
        const auto crest = crest_mean_ > 1e-12 ? crest_peak_ / crest_mean_ : 2.;
        const auto peaks = std::clamp(std::log2(std::max(crest, 2.) / 2) / 3, 0., 1.);
        const auto factor = 3 * std::pow(1. / 12, peaks);
        const auto floor = low_mean_ > .1 * crest_mean_ ? 2 * period_ / rate_ : 0.;
        return std::max(seconds * factor, floor) / seconds;
    }

    // Follows what the automatic release needs to know about the key: the louder channel and the sum of both.
    void observe_key(double left, double right) noexcept {
        const auto power = std::max(left * left, right * right);
        crest_peak_ = std::max(power, crest_peak_ * crest_keep_);
        crest_mean_ += (power - crest_mean_) * (1 - crest_keep_);
        const auto low = low_.low((left + right) / 2);
        low_mean_ += (low * low - low_mean_) * (1 - crest_keep_);
        ++crossing_;
        if (low > 0 && low_was_ <= 0) {
            period_ = std::min(crossing_, rate_ / 20.);
            crossing_ = 0;
        }
        low_was_ = low;
    }

    void run(std::span<float> left, std::span<float> right, std::span<const float> key_left, std::span<const float> key_right) noexcept {
        const auto frames = left.size(), samples = frames * factor_;
        std::array<std::array<float, block>, 2> input, dry, difference;
        std::array<std::array<float, most>, 2> sound, side;
        for (std::size_t i = 0; i < frames; ++i) {
            // One broken sample must not silence the track for good.
            input[0][i] = std::isfinite(left[i]) ? left[i] : 0.f;
            input[1][i] = std::isfinite(right[i]) ? right[i] : 0.f;
            meters_[read_input] = std::max(meters_[read_input], std::max(std::abs(input[0][i]), std::abs(input[1][i])));
            for (std::size_t c = 0; c < 2; ++c) dry[c][i] = channels_[c].dry.push(input[c][i]);
        }
        const bool split = target_ != Target::stereo;
        if (split) {
            const auto sign = target_ == Target::mid ? .5f : -.5f;
            for (std::size_t i = 0; i < frames; ++i) input[0][i] = .5f * input[0][i] + sign * input[1][i];
        }
        const std::size_t parts = split ? 1 : 2; // Signals to reduce.
        for (std::size_t c = 0; c < parts; ++c) channels_[c].audio.up(factor_, std::span(input[c]).first(frames), sound[c]);
        // The detector hears both channels of an external key, whatever the target is.
        const std::size_t ears = external_ ? 2 : parts;
        if (external_) {
            channels_[0].side.up(factor_, key_left, side[0]);
            channels_[1].side.up(factor_, key_right, side[1]);
        } else {
            for (std::size_t c = 0; c < ears; ++c) std::copy_n(sound[c].begin(), samples, side[c].begin());
        }

        for (std::size_t i = 0; i < frames; ++i) {
            if (ticks_ == tick_frames) {
                ticks_ = 0;
                update(false);
            }
            ++ticks_;
            const auto depth = smooth_.wet.next() * smooth_.gain.next();
            double loudest = 0;
            for (std::size_t f = 0; f < factor_; ++f) {
                const auto n = i * factor_ + f;
                std::array<double, 2> level{};
                for (std::size_t c = 0; c < ears; ++c) {
                    auto& channel = channels_[c];
                    auto x = static_cast<double>(side[c][n]);
                    if (!std::isfinite(x)) x = 0;
                    if (low_cut_) x = channel.low_cut.high(x);
                    if (high_cut_) x = channel.high_cut.low(x);
                    side[c][n] = static_cast<float>(x);
                    level[c] = std::abs(x);
                    if (mean_share_ > 0) {
                        // Scaled so that a sine reads its peak, like the other styles.
                        channel.mean += (x * x - channel.mean) * mean_share_;
                        level[c] = std::sqrt(2 * channel.mean);
                    }
                }
                if (ears == 1) level[1] = level[0];
                const auto both = std::max(level[0], level[1]);
                loudest = std::max(loudest, both);
                for (std::size_t c = 0; c < lanes_; ++c) {
                    const auto wanted = lanes_ == 1 ? want(both) : link_ * want(both) + (1 - link_) * want(level[c]);
                    // The window and the release work at the frame rate. The attack smooths every sample.
                    peak_[c] = std::max(peak_[c], wanted);
                    if (f + 1 == factor_) {
                        const auto held = static_cast<double>(channels_[c].window.push(static_cast<float>(std::exchange(peak_[c], 0.)), frames_held_));
                        channels_[c].slow = std::max(held, held + fall_ * (channels_[c].slow - held));
                    }
                    rise(channels_[c], std::max(channels_[c].slow, wanted));
                }
                if (lanes_ == 1) follow(channels_[1], channels_[0]);
                for (std::size_t c = 0; c < parts; ++c) {
                    const auto delayed = channels_[c].sound.push(sound[c][n]);
                    const auto y = channels_[c].reduction;
                    sound[c][n] = y < 1e-7 ? 0.f : static_cast<float>(depth * std::expm1(-y * (std::numbers::ln10 / 20)) * delayed);
                }
            }
            observe_key(side[0][i * factor_], side[ears - 1][i * factor_]);
            meters_[read_key] = std::max(meters_[read_key], static_cast<float>(loudest));
            for (std::size_t c = 0; c < 2; ++c)
                meters_[read_left + c] = std::max(meters_[read_left + c], static_cast<float>(channels_[c].reduction));
            amounts_[i] = {smooth_.wet.value * (smooth_.gain.value - 1), smooth_.output.next(), smooth_.difference.next(),
                           smooth_.key.next(), smooth_.input.next()};
        }
        for (std::size_t c = 0; c < parts; ++c)
            channels_[c].audio.down(factor_, std::span<const float>(sound[c]).first(samples), std::span(difference[c]).first(frames));
        finish(left, right, dry, difference, side, ears);
    }

    double want(double level) const noexcept { return level <= quiet_ ? 0. : curve_.reduction(dsp::decibels(level)); }
    void rise(Channel& channel, double wanted) const noexcept {
        if (curve_.style == Style::punch) {
            channel.onset += (wanted - channel.onset) * rise_;
            channel.reduction += (channel.onset - channel.reduction) * rise_;
        } else channel.onset = channel.reduction += (wanted - channel.reduction) * rise_;
    }
    // A linked channel keeps the state of the other, so unlinking later does not jump.
    static void follow(Channel& channel, const Channel& from) noexcept {
        channel.slow = from.slow;
        channel.onset = from.onset;
        channel.reduction = from.reduction;
    }

    void finish(std::span<float> left, std::span<float> right, const auto& dry, const auto& difference, const auto& side, std::size_t ears) noexcept {
        const auto frames = left.size();
        const auto weight = 1 - keep_loud_;
        for (std::size_t i = 0; i < frames; ++i) {
            const auto& amount = amounts_[i];
            const std::array<double, 2> in{dry[0][i], dry[1][i]};
            std::array<double, 2> changed{}, lifted{};
            if (target_ == Target::stereo) {
                changed = {difference[0][i], difference[1][i]};
                lifted = {amount.lift * in[0], amount.lift * in[1]};
            } else {
                const auto sign = target_ == Target::mid ? 1. : -1.;
                const auto part = amount.lift * (in[0] + sign * in[1]) / 2;
                changed = {difference[0][i], sign * difference[0][i]};
                lifted = {part, sign * part};
            }
            const std::array<double, 2> out{in[0] + lifted[0] + changed[0], in[1] + lifted[1] + changed[1]};
            loud_in_ += (in[0] * in[0] + in[1] * in[1] - loud_in_) * weight;
            loud_out_ += (out[0] * out[0] + out[1] * out[1] - loud_out_) * weight;
            const std::array<double, 2> key{side[0][i * factor_], side[ears - 1][i * factor_]};
            const auto mixed = [&](std::size_t c) {
                return amount.output == 1 ? static_cast<float>(out[c])
                    : static_cast<float>(amount.output * out[c] + amount.difference * changed[c] + amount.key * key[c] + amount.input * in[c]);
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
            values[level] = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, values[level])), -100., 20.));
        feed_->publish(values);
    }

    DeviceState state_;
    unsigned rate_, factor_{1}, latency_{}, entry_frames_{1}, entry_{};
    double fast_{};
    std::size_t ahead_{};
    std::array<Channel, 2> channels_{};
    std::array<double, 2> peak_{};
    std::unique_ptr<ReadingFeed> feed_{std::make_unique<ReadingFeed>()};
    std::array<float, read_count> meters_{};

    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::atomic<int> listen_{};
    std::atomic<bool> equal_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::uint64_t seen_{};
    std::array<double, count> taken_{}, goal_{}, now_{}; // Last delivered, aimed at, and in use.
    bool settle_{true}, external_{};

    Curve curve_{};
    Target target_{};
    bool low_cut_{}, high_cut_{};
    std::size_t lanes_{1}, frames_held_{1}, ticks_{};
    double link_{}, mean_share_{}, quiet_{}, rise_{}, fall_{};
    Mixing smooth_{};
    struct Amounts { double lift, output, difference, key, input; };
    std::array<Amounts, block> amounts_{};

    dsp::PassFilter low_;
    double low_was_{}, low_mean_{}, crest_peak_{}, crest_mean_{}, crossing_{}, period_{}, memory_{};
    const double crest_keep_{dsp::keep(rate_, .2)}, keep_loud_{dsp::keep(rate_, 1)};
    double loud_in_{}, loud_out_{}, match_{1};
};

// Schemas 1 and 2 had these five parameters. Schema 1 stored them as positions (ADR-053).
constexpr std::array earlier{
    quantity("threshold", "Threshold", "dBFS", -60, 0, .01, -30., ""), quantity("release", "Release", "ms", 5, 505, .1, 105., ""),
    quantity("ratio", "Ratio", ":1", 1, 16, .01, 4., ""), quantity("attack", "Attack", "ms", .1, 50.1, .01, 5.1, ""),
    quantity("makeup", "Makeup Gain", "dB", 0, 24, .01, 0., "")};

DeviceState migrate(const DeviceState& original) {
    auto state = original.schema == 1 ? migrate_positions<earlier>(original) : original;
    if (state.schema != 2) throw Error(ErrorCode::missing, "Unsupported effect schema");
    state.schema = 3;
    const auto add = [&](std::string_view id, ParameterValue value) {
        if (!device_value(state, id)) state.parameters.push_back({std::string(id), std::move(value)});
    };
    // What the earlier compressor used where a value was left out, and its hard knee and plain release.
    for (const auto& parameter : earlier) add(parameter.id, parameter.initial);
    add("knee", 0.);
    add("auto-release", false);
    std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    return state;
}

constexpr std::array curve_arguments{quantity("level", "Input Level", "dBFS", -100, 20, .01, -10., "Peak level of a steady sine.")};
constexpr std::array curve_results{quantity("output", "Output Level", "dBFS", -200, 60, 0, 0., "Level at rest after the reduction, mix and makeup."),
                                   quantity("reduction", "Reduction", "dB", 0, 60, 0, 0., "Gain reduction at rest.")};
std::vector<DeviceParameter> static_curve(const DeviceOperationContext& context) {
    const auto value = [&](Id id) {
        const auto* stored = device_value(context.state, parameters[id].id);
        return number(stored ? *stored : parameters[id].initial);
    };
    const Curve curve{static_cast<Style>(static_cast<int>(value(style))), value(threshold), value(ratio), value(knee), value(range)};
    const auto level = number(context.arguments.front().value), reduction = curve.reduction(level), share = value(wet) / 100;
    const auto gain = makeup_decibels(curve, value(makeup), value(auto_makeup) != 0);
    return {{"output", std::max(-200., level + dsp::decibels(std::max(1e-10, 1 - share + share * dsp::amplitude(gain - reduction))))},
            {"reduction", reduction}};
}
constexpr DeviceOperation operations[]{{"static-curve", "Static Curve", "Returns the output level and the reduction for an input level.",
    DeviceOperationKind::query, curve_arguments, curve_results, {}, false, nullptr, static_curve}};
} // namespace

InstrumentProvider compressor() {
    InstrumentProvider provider{};
    provider.id = "kj.compressor";
    provider.name = "Compressor";
    provider.schema = 3;
    provider.parameters = parameters;
    provider.migrate = migrate;
    provider.migrate_automation = migrate_position<earlier>;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Compressor>(state, setup); };
    provider.operations = operations;
    provider.key_input = provider.in_place_changes = provider.timed_parameters = true;
    provider.listening = listening;
    provider.readings = readings;
    return provider;
}
} // namespace kj::native
