#include <kj/native/limiter.hpp>

#include "../dsp/dynamics.hpp"
#include "../dsp/oversampler.hpp"
#include "../mix/scales.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <utility>

// MIX-005 (#173). One detector and one multiplication:
//   output = downsample(gain * delay(upsample(low-pass(input * drive))))
// The gain is computed once per frame and moves in a straight line between frames. Every step below keeps it at or under
// ceiling / level for the whole neighborhood of a peak, so no oversampled value can pass the ceiling.
namespace kj::native {
namespace {
enum Id : std::size_t { drive, ceiling, style, lookahead, release, auto_release, channel_link, oversampling, count };

constexpr ParameterChoice styles[]{{0, "Transparent"}, {1, "Balanced"}, {2, "Loud"}};
constexpr ParameterChoice factors[]{{0, "4x"}, {1, "8x"}, {2, "16x"}};
constexpr double longest_lookahead = 5;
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
    list[drive] = grouped(quantity("gain", "Gain", "dB", 0, 30, .01, 0., "Pushes the sound into the ceiling. More gain is louder and denser."), "Level");
    list[ceiling] = grouped(quantity("ceiling", "Ceiling", "dBTP", -20, 0, .01, -1., "The output never rises above this true-peak level."), "Level");
    list[style] = grouped(choice("style", "Style", styles, 1,
        "Transparent distorts least and suits delicate masters. Balanced suits most mixes. Loud recovers fastest, for drums and dense music."), "Level");
    list[lookahead] = grouped(quantity("lookahead", "Look-ahead", "ms", .1, longest_lookahead, .01, 1.,
        "How early the reduction starts before a peak. Longer is smoother, shorter is louder. The latency stays the same.", logarithmic), "Time");
    list[release] = grouped(quantity("release", "Release", "ms", 1, 2000, .01, 200., "How fast the level recovers after a peak.", logarithmic), "Time");
    list[auto_release] = grouped(toggle("auto-release", "Auto Release", true,
        "Recovers fast after single peaks and slowly from a sustained level. Release scales both."), "Time");
    list[channel_link] = grouped(quantity("link", "Link", "%", 0, 100, .1, 75.,
        "At 100 % a short peak in one channel lowers both. Automatic release always links the sustained reduction."), "Output");
    list[oversampling] = grouped(choice("oversampling", "Oversampling", factors, 0,
        "Cleaner fast reductions, for more CPU. Peaks are always measured at 8x or more."), "Output");
    list[oversampling].restarts = true;
    return list;
}();

enum Reading : std::size_t { read_input, read_left, read_right, read_output, read_count };
constexpr ReadingDescriptor readings[]{
    {"input", "Input", "dBTP", -100, 60, "True peak of the louder channel after Gain, before the reduction."},
    {"reduction-left", "Reduction Left", "dB", 0, 60, "Gain reduction of the left channel."},
    {"reduction-right", "Reduction Right", "dB", 0, 60, "Gain reduction of the right channel."},
    {"output", "Output", "dBTP", -100, 20, "True peak of the louder channel after the reduction."}};
static_assert(std::size(readings) == read_count);

constexpr ParameterChoice listen_choices[]{{0, "Output"}, {1, "Difference"}};
constexpr std::array listening{
    choice("listen", "Listen", listen_choices, 0, "Hear the result, or only what the limiter takes away."),
    toggle("equal-loudness", "Equal Loudness", false, "Plays the result as loud as the input, for a fair comparison.")};

struct Character {
    double smoothing;             // Share of the look-ahead that the gain uses to move.
    double fast;                  // Automatic release: recovery after a single peak, as a share of `release`.
    double slow_rise, slow_fall;  // Automatic release: how fast the sustained reduction builds up and ends.
};
constexpr Character characters[]{{1, .1, .4, 3}, {.75, .06, .75, 1.5}, {.5, .03, 1.5, .75}};

// The gain computer works in whole numbers, so its running sums are exact and never drift.
constexpr double fixed = 1 << 24;

// The mean of the last values as a running sum.
class Box {
public:
    void allocate(std::size_t longest) { line_.assign(longest, 0); }
    void configure(std::size_t size) noexcept {
        size_ = size;
        std::fill_n(line_.begin(), size, 0);
        at_ = 0;
        sum_ = 0;
    }
    std::int64_t push(std::int64_t value) noexcept {
        sum_ += value - std::exchange(line_[at_], value);
        at_ = at_ + 1 == size_ ? 0 : at_ + 1;
        return sum_;
    }

private:
    std::vector<std::int64_t> line_;
    std::size_t size_{1}, at_{};
    std::int64_t sum_{};
};

// From the reduction that each frame needs to a smooth reduction that is never smaller, for one look-ahead and one style.
// The sliding maximum holds a need over the whole length of the smoothing. The smoothing is a weighted mean whose weights
// sum to one, and a mean of values that are all large enough is large enough.
class Path {
public:
    void allocate(std::size_t longest, std::size_t held) {
        longest_ = longest;
        held_ = held;
        for (auto& lane : lanes_) {
            lane.window.allocate(longest + held);
            lane.first.allocate(longest);
            lane.second.allocate(longest);
        }
    }
    void configure(std::size_t smoothing) noexcept {
        smoothing_ = smoothing;
        const auto first = smoothing / 2 + 1, second = smoothing - first + 1;
        scale_ = 1 / (fixed * static_cast<double>(first) * static_cast<double>(second));
        for (auto& lane : lanes_) {
            lane.window.clear();
            lane.first.configure(first);
            lane.second.configure(second);
            lane.fast = 0;
        }
    }
    void follow(const Path& other) noexcept { for (std::size_t c = 0; c < 2; ++c) lanes_[c].fast = other.lanes_[c].fast; }
    // Frames until every value inside belongs to this configuration.
    std::size_t warm() const noexcept { return 2 * smoothing_ + held_; }
    // How many frames old the needs must be that enter now.
    std::size_t wait() const noexcept { return longest_ - smoothing_; }
    std::size_t smoothing() const noexcept { return smoothing_; }

    double push(std::size_t channel, double need, double slow, double keep) noexcept {
        auto& lane = lanes_[channel];
        const auto held = static_cast<double>(lane.window.push(static_cast<float>(need), smoothing_ + held_));
        lane.fast = std::max(held, lane.fast * keep);
        if (lane.fast < 1e-9) lane.fast = 0;
        const auto wanted = static_cast<std::int64_t>(std::ceil(std::max(lane.fast, slow) * fixed));
        return static_cast<double>(lane.second.push(lane.first.push(wanted))) * scale_;
    }

private:
    struct Lane {
        dsp::SlidingMaximum window;
        double fast{};
        Box first, second;
    };
    std::array<Lane, 2> lanes_;
    std::size_t longest_{}, held_{}, smoothing_{1};
    double scale_{1};
};

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }

class Limiter final : public RetainedProcessor {
public:
    Limiter(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate) {
        (void)stages(); // Computes the shared filters before the audio thread needs them.
        for (std::size_t i = 0; i < count; ++i) {
            const auto* stored = device_value(state_, parameters[i].id);
            wanted_[i] = number(stored ? *stored : parameters[i].initial);
        }
    }

    ProcessorTiming activate() override {
        stage_ = static_cast<unsigned>(wanted_[oversampling]);
        factor_ = 4u << stage_;
        entry_frames_ = std::max(1u, rate_ / 100);
        const auto longest = frames_of(longest_lookahead);
        // The audio waits for the longest look-ahead, the guard after a peak and the detector, which is up to two frames late.
        ahead_ = longest + guard + late;
        constexpr std::array<std::size_t, 3> padding{2, 6, 10}; // Completes the filter delays to whole frames.
        latency_ = static_cast<unsigned>(Band::delay + round_trip[stage_] + ahead_);
        for (auto& channel : channels_) {
            channel.dry.allocate(latency_ - Band::delay);
            channel.sound.allocate(ahead_ * factor_ + padding[stage_]);
            channel.levels.allocate(ahead_);
        }
        ceilings_.allocate(Band::delay + round_trip[0] / 2);
        for (auto& path : paths_) path.allocate(longest, 2 * guard + late + 1);
        needs_.assign(longest + 1, {});
        sustain_frames_ = frames_of(sustain_ms);
        recent_.allocate(sustain_frames_);
        lasting_.allocate(2 * sustain_frames_);
        clear();
        return {latency_, 0};
    }
    void reset() noexcept override { settle_ = true; }
    void clear() override {
        for (auto& channel : channels_) channel.clear();
        for (auto& need : needs_) need = {};
        recent_.clear();
        lasting_.clear();
        needed_at_ = age_ = 0;
        slow_ = 0;
        smooth_ = {};
        last_ = {1, 1};
        loud_in_ = loud_out_ = 0;
        match_ = 1;
        ticks_ = entry_ = 0;
        meters_ = {};
        settle_ = empty_ = true;
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }
    const ReadingFeed* readings() const noexcept override { return feed_.get(); }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = number(value);
        if (id == listening[0].id) { if (!(x >= 0 && x <= 1)) return false; difference_ = x != 0; return true; }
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
            run(left.subspan(done, size), right.subspan(done, size));
            done += size;
        }
    }

private:
    static constexpr std::size_t block = 64, tick_frames = 16, most = block * 16;
    // Frames that a need lasts before and after its peak. The last filter mixes neighbors, so a gain that is steady around
    // a peak keeps it under the ceiling.
    static constexpr std::size_t guard = 12, late = 2;
    // What the last filter can still add to a peak, from the worst case of the tests.
    static constexpr double margin = .1;
    static constexpr double sustain_ms = 30; // Longer than half a period of the lowest bass note.
    static constexpr double loudest = 1e6;

    // The filter before the gain leaves nothing near half the sample rate. The filters after it would remove that part and
    // so change the shape of peaks that already fit under the ceiling. Flat to 20 kHz at 44.1 kHz, like the first doubling.
    using Band = dsp::LowPass<80>;
    struct Stages {
        dsp::HalfBand<40> first{dsp::kaiser_113};
        dsp::HalfBand<8> second{dsp::kaiser_113};
        dsp::HalfBand<8> third{dsp::kaiser_113};
        dsp::HalfBand<5> fourth{dsp::kaiser_113};
    };
    static const Stages& stages() noexcept { static const Stages filters; return filters; }
    static constexpr std::array<std::size_t, 3> round_trip{87, 91, 92}; // Frames of all doublings, up and down.

    struct Channel {
        Band band{.47676, dsp::kaiser_113};
        dsp::Doubler<40> first;
        dsp::Doubler<8> second;
        dsp::Doubler<8> third;
        dsp::Doubler<5> fourth;
        dsp::Delay dry, sound, levels;
        std::array<float, 2> before{}; // The last two magnitudes of the detector.
        void clear() noexcept {
            band.clear();
            first.clear();
            second.clear();
            third.clear();
            fourth.clear();
            dry.clear();
            sound.clear();
            levels.clear();
            before = {};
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
    struct Mixing { Smooth gain, ceiling, output, difference; };

    std::size_t frames_of(double milliseconds) const noexcept {
        return std::max<std::size_t>(2, static_cast<std::size_t>(std::lround(milliseconds * rate_ / 1000)));
    }

    // Sixteen frames of settings. `now` skips every transition.
    void update(bool now) noexcept {
        // Knobs and lanes arrive within about 5 ms.
        const auto share = 1 - dsp::keep(static_cast<double>(rate_) / tick_frames, .0015);
        for (std::size_t i = 0; i < count; ++i)
            now_[i] = now || parameters[i].kind != ParameterKind::continuous || std::abs(goal_[i] - now_[i]) < 1e-9
                ? goal_[i] : now_[i] + (goal_[i] - now_[i]) * share;
        const auto& character = characters[static_cast<std::size_t>(now_[style])];
        link_ = now_[channel_link] / 100;
        automatic_ = now_[auto_release] != 0;
        const auto seconds = now_[release] / 1000;
        fast_keep_ = dsp::keep(rate_, automatic_ ? seconds * character.fast : seconds);
        slow_rise_ = 1 - dsp::keep(rate_, seconds * character.slow_rise);
        slow_fall_ = 1 - dsp::keep(rate_, seconds * character.slow_fall);

        smoothing_ = std::clamp<std::size_t>(static_cast<std::size_t>(std::lround(now_[lookahead] * character.smoothing * rate_ / 1000)),
                                             2, needs_.size() - 1);

        if (equal_.load(std::memory_order_relaxed) && loud_out_ > 1e-10 && loud_in_ > 1e-10) match_ = std::clamp(std::sqrt(loud_in_ / loud_out_), .016, 63.);
        else if (!equal_.load(std::memory_order_relaxed)) match_ = 1;
        const auto fade = [&](Smooth& item, double goal) { item.aim(now || std::abs(goal - item.value) < 1e-4 ? goal : item.value + (goal - item.value) * share, now); };
        const bool changes_only = difference_.load(std::memory_order_relaxed);
        smooth_.gain.aim(dsp::amplitude(now_[drive]), now);
        smooth_.ceiling.aim(now_[ceiling] - margin, now);
        if (now) ceilings_.clear(static_cast<float>(smooth_.ceiling.value));
        fade(smooth_.output, changes_only ? 0 : match_);
        fade(smooth_.difference, changes_only ? 1 : 0);
        for (auto* value : {&loud_in_, &loud_out_}) if (*value < 1e-30) *value = 0;
    }

    // The largest magnitude of one frame of the detector. Around a local maximum, a parabola through three samples finds
    // the peak between them.
    static float peak(Channel& channel, std::span<const float> samples) noexcept {
        float largest = 0;
        auto [older, old] = channel.before;
        for (const auto sample : samples) {
            const auto next = std::abs(sample);
            largest = std::max(largest, old);
            if (old >= older && old > next) {
                const auto slope = next - older;
                largest = std::max(largest, old + slope * slope / (8 * (2 * old - older - next)));
            }
            older = std::exchange(old, next);
        }
        channel.before = {older, old};
        return largest;
    }

    void run(std::span<float> left, std::span<float> right) noexcept {
        const auto frames = left.size(), samples = frames * factor_;
        const auto& filters = stages();
        const std::array<std::span<float>, 2> io{left, right};
        std::array<std::array<float, block>, 2> dry;
        std::array<std::array<float, most>, 2> sound, detector;
        std::array<float, block * 2> twice;
        std::array<float, block * 4> four;
        std::array<float, block * 8> eight;

        for (std::size_t i = 0; i < frames; ++i) {
            if (ticks_ == tick_frames) {
                ticks_ = 0;
                update(false);
            }
            ++ticks_;
            const auto amount = smooth_.gain.next();
            ceiling_now_[i] = ceilings_.push(static_cast<float>(smooth_.ceiling.next()));
            settings_[i] = {fast_keep_, slow_rise_, slow_fall_, link_, smooth_.output.next(), smooth_.difference.next(), smoothing_, automatic_};
            double power = 0;
            for (std::size_t c = 0; c < 2; ++c) {
                // One broken sample must not silence the track for good.
                const auto x = std::isfinite(io[c][i]) ? std::clamp(static_cast<double>(io[c][i]), -loudest, loudest) : 0.;
                power += x * x;
                const auto pushed = channels_[c].band.push(static_cast<float>(x * amount));
                sound[c][i] = pushed;
                dry[c][i] = channels_[c].dry.push(pushed);
            }
            loud_in_ += (power - loud_in_) * loud_share_;
        }
        const auto detected = std::max<std::size_t>(8, factor_);
        for (std::size_t c = 0; c < 2; ++c) {
            auto& channel = channels_[c];
            const auto part = [&](auto& line, std::size_t times) { return std::span(line).first(frames * times); };
            channel.first.up(filters.first, part(sound[c], 1), part(twice, 2));
            channel.second.up(filters.second, part(twice, 2), part(four, 4));
            channel.third.up(filters.third, part(four, 4), part(eight, 8));
            if (factor_ == 16) channel.fourth.up(filters.fourth, part(eight, 8), part(detector[c], 16));
            else std::ranges::copy(part(eight, 8), detector[c].begin());
            if (factor_ == 4) std::ranges::copy(part(four, 4), sound[c].begin());
            else std::copy_n(detector[c].begin(), samples, sound[c].begin());
        }

        for (std::size_t i = 0; i < frames; ++i) {
            std::array<float, 2> level;
            for (std::size_t c = 0; c < 2; ++c) level[c] = peak(channels_[c], std::span<const float>(detector[c]).subspan(i * detected, detected));
            meters_[read_input] = std::max(meters_[read_input], std::max(level[0], level[1]));
            const auto gain = reduce(level, ceiling_now_[i], settings_[i]);
            for (std::size_t c = 0; c < 2; ++c) {
                const auto step = (gain[c] - last_[c]) / static_cast<double>(factor_);
                for (std::size_t f = 0; f < factor_; ++f) {
                    auto& sample = sound[c][i * factor_ + f];
                    sample = static_cast<float>((last_[c] + step * static_cast<double>(f + 1)) * channels_[c].sound.push(sample));
                }
                const auto before = channels_[c].levels.push(level[c]);
                meters_[read_output] = std::max(meters_[read_output], before * static_cast<float>(std::max(gain[c], last_[c])));
                last_[c] = gain[c];
            }
        }

        for (std::size_t c = 0; c < 2; ++c) {
            auto& channel = channels_[c];
            const auto part = [&](auto& line, std::size_t times) { return std::span(line).first(frames * times); };
            if (factor_ == 16) channel.fourth.down(filters.fourth, part(sound[c], 16), part(eight, 8));
            else if (factor_ == 8) std::ranges::copy(part(sound[c], 8), eight.begin());
            if (factor_ >= 8) channel.third.down(filters.third, part(eight, 8), part(four, 4));
            else std::ranges::copy(part(sound[c], 4), four.begin());
            channel.second.down(filters.second, part(four, 4), part(twice, 2));
            channel.first.down(filters.first, part(twice, 2), io[c]);
        }
        for (std::size_t i = 0; i < frames; ++i) {
            const auto& now = settings_[i];
            const std::array<double, 2> out{left[i], right[i]};
            loud_out_ += (out[0] * out[0] + out[1] * out[1] - loud_out_) * loud_share_;
            if (now.output != 1 || now.difference != 0)
                for (std::size_t c = 0; c < 2; ++c) io[c][i] = static_cast<float>(now.output * out[c] + now.difference * (out[c] - dry[c][i]));
            if (++entry_ == entry_frames_) publish();
        }
    }

    struct Settings { double fast_keep, slow_rise, slow_fall, link, output, difference; std::size_t smoothing; bool automatic; };

    // The gain of both channels for one frame of the delayed sound, from the levels of the newest frame.
    std::array<double, 2> reduce(std::array<float, 2> level, float limit, const Settings& now) noexcept {
        std::array<double, 2> need;
        for (std::size_t c = 0; c < 2; ++c) {
            if (level[c] != loudness_[c].level) loudness_[c] = {level[c], level[c] > 1e-3f ? dsp::decibels(level[c]) : -60};
            need[c] = std::max(0., loudness_[c].decibels - limit);
        }
        const auto both = std::max(need[0], need[1]);

        // Sustained reduction: what remains when every gap shorter than 30 ms is closed and then every part shorter than
        // 60 ms is left out. A bass note leaves its full reduction. A single hit leaves nothing.
        const auto closed = recent_.push(static_cast<float>(both), sustain_frames_);
        const auto opened = -static_cast<double>(lasting_.push(-closed, 2 * sustain_frames_));
        if (age_ < 2 * sustain_frames_) ++age_;
        const auto sustained = now.automatic && age_ == 2 * sustain_frames_ ? opened : 0.;
        slow_ += (sustained - slow_) * (sustained > slow_ ? now.slow_rise : now.slow_fall);
        if (slow_ < 1e-9) slow_ = 0;

        // A new look-ahead needs a gain computer that has seen all of it. It warms up beside the old one, then they blend:
        // both are large enough, so every blend is.
        if (std::exchange(empty_, false)) {
            paths_[active_].configure(now.smoothing);
            moving_ = false;
        } else if (!moving_ && now.smoothing != paths_[active_].smoothing()) {
            paths_[1 - active_].configure(now.smoothing);
            paths_[1 - active_].follow(paths_[active_]);
            moving_ = true;
            moved_ = 0;
        }

        needed_at_ = needed_at_ + 1 == needs_.size() ? 0 : needed_at_ + 1;
        needs_[needed_at_] = {now.link * both + (1 - now.link) * need[0], now.link * both + (1 - now.link) * need[1]};
        const auto run_path = [&](Path& path) {
            const auto wait = path.wait();
            const auto& entering = needs_[needed_at_ >= wait ? needed_at_ - wait : needed_at_ + needs_.size() - wait];
            return std::array{path.push(0, entering[0], slow_, now.fast_keep), path.push(1, entering[1], slow_, now.fast_keep)};
        };
        auto reduction = run_path(paths_[active_]);
        if (moving_) {
            const auto next = run_path(paths_[1 - active_]);
            const auto warm = paths_[1 - active_].warm(), blend = static_cast<std::size_t>(entry_frames_);
            if (++moved_ > warm) {
                const auto share = static_cast<double>(moved_ - warm) / static_cast<double>(blend);
                for (std::size_t c = 0; c < 2; ++c) reduction[c] += (next[c] - reduction[c]) * share;
                if (moved_ == warm + blend) {
                    active_ = 1 - active_;
                    moving_ = false;
                }
            }
        }
        std::array<double, 2> gain;
        for (std::size_t c = 0; c < 2; ++c) {
            meters_[read_left + c] = std::max(meters_[read_left + c], static_cast<float>(reduction[c]));
            gain[c] = reduction[c] > 0 ? std::exp(-reduction[c] * (std::numbers::ln10 / 20)) : 1.;
        }
        return gain;
    }

    void publish() noexcept {
        entry_ = 0;
        auto values = std::exchange(meters_, {});
        for (const auto level : {read_input, read_output})
            values[level] = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, values[level])), -100., native::readings[level].maximum));
        for (const auto amount : {read_left, read_right}) values[amount] = std::min(values[amount], 60.f);
        feed_->publish(values);
    }

    DeviceState state_;
    unsigned rate_, stage_{}, factor_{4}, latency_{}, entry_frames_{1}, entry_{};
    std::size_t ahead_{};
    std::array<Channel, 2> channels_{};
    dsp::Delay ceilings_;
    std::unique_ptr<ReadingFeed> feed_{std::make_unique<ReadingFeed>()};
    std::array<float, read_count> meters_{};

    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::atomic<bool> difference_{}, equal_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::uint64_t seen_{};
    std::array<double, count> taken_{}, goal_{}, now_{}; // Last delivered, aimed at, and in use.
    bool settle_{true}, empty_{true}, automatic_{};
    std::size_t ticks_{}, smoothing_{2};
    double fast_keep_{}, slow_rise_{}, slow_fall_{}, link_{};
    Mixing smooth_{};
    std::array<float, block> ceiling_now_{};
    std::array<Settings, block> settings_{};

    struct Loudness { float level{}; double decibels{-60}; };
    std::array<Loudness, 2> loudness_{};
    std::vector<std::array<double, 2>> needs_;
    std::size_t needed_at_{}, sustain_frames_{1}, age_{};
    dsp::SlidingMaximum recent_, lasting_;
    double slow_{};
    std::array<Path, 2> paths_;
    std::size_t active_{}, moved_{};
    bool moving_{};
    std::array<double, 2> last_{1, 1};
    const double loud_share_{1 - dsp::keep(rate_, 1)};
    double loud_in_{}, loud_out_{}, match_{1};
};

// Schemas 1 and 2 had these two parameters. Schema 1 stored them as positions (ADR-053).
constexpr std::array earlier{quantity("ceiling", "Ceiling", "dBTP", -20, 0, .01, -1., ""), quantity("release", "Release", "ms", 5, 505, .1, 105., "")};

DeviceState migrate(const DeviceState& original) {
    auto state = original.schema == 1 ? migrate_positions<earlier>(original) : original;
    if (state.schema != 2) throw Error(ErrorCode::missing, "Unsupported effect schema");
    state.schema = 3;
    const auto add = [&](std::string_view id, ParameterValue value) {
        if (!device_value(state, id)) state.parameters.push_back({std::string(id), std::move(value)});
    };
    // What the earlier limiter used where a value was left out, and its full link and plain release.
    for (const auto& parameter : earlier) add(parameter.id, parameter.initial);
    add("link", 100.);
    add("auto-release", false);
    std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    return state;
}
} // namespace

InstrumentProvider limiter() {
    InstrumentProvider provider{};
    provider.id = "kj.limiter";
    provider.name = "Limiter";
    provider.schema = 3;
    provider.parameters = parameters;
    provider.migrate = migrate;
    provider.migrate_automation = migrate_position<earlier>;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Limiter>(state, setup); };
    provider.in_place_changes = provider.timed_parameters = true;
    provider.listening = listening;
    provider.readings = readings;
    return provider;
}
} // namespace kj::native
