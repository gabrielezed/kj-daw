#include "parameters.hpp"

#include "../dsp/moving_filter.hpp"

#include <array>
#include <atomic>
#include <memory>
#include <utility>
#include <vector>

// MIX-007 (#175). The signal is never split. Each band is a pair of shelves that move with its gain, so a band at 0 dB
// changes neither level nor phase:
//   detector:  key -> band-pass with the edges of the band -> level -> curves -> attack and release -> decibels
//   sound:     delay(input) -> shelves of band 1 -> ... -> shelves of band 6 -> output gain
namespace kj::native::multiband_detail {
namespace {

constexpr std::size_t tick_frames = 16; // Settings and filters change on this grid of the stream, in straight lines between.
constexpr std::size_t beat_frames = 4;  // The detector takes the largest value of a beat.
constexpr std::size_t most_sections = 4;
constexpr double loudest = 1e6;

using Pair = std::array<double, 2>; // Left and right, or middle and side.
using Line = std::array<Pair, tick_frames>;

// One second-order filter for two channels, as a trapezoidal state variable filter (A. Simper):
//   band = a1 * s1 + a2 * (x - s2),  low = s2 + a2 * s1 + a3 * (x - s2),  y = high * x + mid * band + bottom * low
// The weights move in straight lines. The state update depends linearly on a1, a2 and a3, and for every tuning it is a
// contraction in the same norm, as the Cayley transform of a dissipative matrix. A mean of contractions is one too, so
// the filter stays stable however its weights move.
struct Weights { Pair a1{1, 1}, a2{}, a3{}, high{1, 1}, mid{}, bottom{}; };
class Section {
public:
    void clear() noexcept { s1_ = s2_ = {}; }
    void rest() noexcept {
        for (std::size_t c = 0; c < 2; ++c)
            if (std::abs(s1_[c]) + std::abs(s2_[c]) < 1e-30) s1_[c] = s2_[c] = 0;
    }
    void aim(const Weights& goal, bool now) noexcept {
        moving_ = false;
        const auto line = [&](Pair Weights::* field) {
            for (std::size_t c = 0; c < 2; ++c) {
                const auto change = (goal.*field)[c] - (goal_.*field)[c];
                (step_.*field)[c] = now ? 0. : change / static_cast<double>(tick_frames);
                if (!now && change != 0) moving_ = true;
            }
        };
        for (auto field : {&Weights::a1, &Weights::a2, &Weights::a3, &Weights::high, &Weights::mid, &Weights::bottom}) line(field);
        // The end of the last line, without the rounding of its steps.
        now_ = now ? goal : goal_;
        goal_ = goal;
    }
    void run(std::span<Pair> samples) noexcept {
        if (moving_) advance<true>(samples); else advance<false>(samples);
    }

private:
    template<bool moving> void advance(std::span<Pair> samples) noexcept {
        auto w = now_;
        auto s1 = s1_, s2 = s2_;
        for (auto& x : samples) {
            for (std::size_t c = 0; c < 2; ++c) {
                if constexpr (moving) {
                    w.a1[c] += step_.a1[c];
                    w.a2[c] += step_.a2[c];
                    w.a3[c] += step_.a3[c];
                    w.high[c] += step_.high[c];
                    w.mid[c] += step_.mid[c];
                    w.bottom[c] += step_.bottom[c];
                }
                const auto rest = x[c] - s2[c];
                const auto band = w.a1[c] * s1[c] + w.a2[c] * rest;
                const auto low = s2[c] + w.a2[c] * s1[c] + w.a3[c] * rest;
                s1[c] = 2 * band - s1[c];
                s2[c] = 2 * low - s2[c];
                x[c] = w.high[c] * x[c] + w.mid[c] * band + w.bottom[c] * low;
            }
        }
        if constexpr (moving) now_ = w;
        s1_ = s1;
        s2_ = s2;
    }
    Weights now_{}, step_{}, goal_{};
    Pair s1_{}, s2_{};
    bool moving_{};
};

struct Tuning { double a1, a2, a3; };
Tuning tune(double g, double k) noexcept {
    const auto a1 = 1 / (1 + g * (g + k));
    return {a1, g * a1, g * g * a1};
}
void set_tuning(Weights& weights, std::size_t c, const Tuning& tuning) noexcept {
    weights.a1[c] = tuning.a1;
    weights.a2[c] = tuning.a2;
    weights.a3[c] = tuning.a3;
}

// A band-pass with the edges and the slope of a band, with Butterworth sections.
class BandPass {
public:
    void clear() noexcept { for (auto& side : sections_) for (auto& section : side) section.clear(); }
    void rest() noexcept { for (auto& side : sections_) for (auto& section : side) section.rest(); }
    void aim(std::size_t order, double low, double high, bool low_open, bool high_open, bool now) noexcept {
        used_ = order / 2;
        const auto side = [&](std::size_t which, double g, bool open) {
            for (std::size_t i = 0; i < used_; ++i) {
                const auto k = damping(order, i);
                const auto tuning = tune(g, k);
                Weights goal;
                for (std::size_t c = 0; c < 2; ++c) {
                    set_tuning(goal, c, tuning);
                    goal.high[c] = open || which == 0 ? 1 : 0;
                    goal.mid[c] = !open && which == 0 ? -k : 0;
                    goal.bottom[c] = open ? 0 : which == 0 ? -1 : 1;
                }
                sections_[which][i].aim(goal, now);
            }
            run_[which] = !open || !was_open_[which];
            was_open_[which] = open;
        };
        side(0, low, low_open);
        side(1, high, high_open);
    }
    void run(std::span<Pair> samples) noexcept {
        for (std::size_t which = 0; which < 2; ++which)
            if (run_[which]) for (std::size_t i = 0; i < used_; ++i) sections_[which][i].run(samples);
    }

private:
    std::array<std::array<Section, most_sections>, 2> sections_{};
    std::array<bool, 2> run_{true, true}, was_open_{};
    std::size_t used_{1};
};

// Finds a strong low tone in a key. The detector then holds each half wave until the next one, or the gain would follow
// the wave and distort it.
class LowTone {
public:
    void prepare(double rate) noexcept {
        rate_ = rate;
        keep_ = dsp::keep(rate, .2);
        filter_.tune(rate, highest);
    }
    void clear() noexcept { filter_.clear(); was_ = mean_ = low_mean_ = crossing_ = period_ = 0; }
    void rest() noexcept {
        filter_.rest();
        if (mean_ < 1e-30) mean_ = 0;
        if (low_mean_ < 1e-30) low_mean_ = 0;
    }
    void push(double left, double right) noexcept {
        const auto x = (left + right) / 2, low = filter_.low(x);
        mean_ += (std::max(left * left, right * right) - mean_) * (1 - keep_);
        low_mean_ += (low * low - low_mean_) * (1 - keep_);
        ++crossing_;
        if (low > 0 && was_ <= 0) {
            period_ = std::exchange(crossing_, 0.) / rate_;
        }
        was_ = low;
    }
    // The longest wave in seconds that a band must bridge. Its lower edge bounds it, and 20 Hz.
    double period(double edge) const noexcept {
        const auto shortest = 1 / std::max(edge, highest), longest = 1 / std::max(edge, 20.);
        return low_mean_ > .1 * mean_ && mean_ > 1e-14 ? std::clamp(period_, shortest, longest) : shortest;
    }

private:
    static constexpr double highest = 160;
    dsp::PassFilter filter_;
    double rate_{48'000}, keep_{}, was_{}, mean_{}, low_mean_{}, crossing_{}, period_{};
};

class Multiband final : public RetainedProcessor {
public:
    Multiband(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate) {
        const auto values = numbers(state_);
        for (std::size_t i = 0; i < count; ++i) wanted_[i] = values[i];
    }

    ProcessorTiming activate() override {
        order_ = order_of(wanted_[slope]);
        ahead_ = static_cast<std::size_t>(std::lround(lookahead_ms[static_cast<std::size_t>(wanted_[lookahead])] * rate_ / 1000));
        // The gain of a peak arrives up to two ticks after it, so the look-ahead gives the attack less than its full time.
        ahead_beats_ = (ahead_ + beat_frames - 1) / beat_frames;
        entry_frames_ = std::max(1u, rate_ / 100);
        beat_rate_ = static_cast<double>(rate_) / beat_frames;
        tick_rate_ = static_cast<double>(rate_) / tick_frames;
        for (auto& line : dry_) line.allocate(ahead_);
        const auto longest = ahead_beats_ + static_cast<std::size_t>(beat_rate_ / 20) + 4;
        for (auto& band : bands_)
            for (auto& lane : band.lanes) lane.window.allocate(longest);
        for (auto& tone : tones_) tone.prepare(rate_);
        clear();
        return {static_cast<unsigned>(ahead_), 0};
    }
    void reset() noexcept override { settle_ = true; }
    void clear() override {
        for (auto& line : dry_) line.clear();
        for (auto& band : bands_) {
            band.clear();
            band.active = false;
        }
        for (auto& tone : tones_) tone.clear();
        solo_filter_.clear();
        solo_band_ = 0;
        smooth_ = {};
        loud_in_ = loud_out_ = 0;
        match_ = 1;
        ticks_ = entry_ = 0;
        meters_ = {};
        settle_ = true;
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }
    const ReadingFeed* readings() const noexcept override { return feed_.get(); }
    const SignalFeed* signals() const noexcept override { return signals_.get(); }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = number(value);
        const auto controls = listening();
        for (std::size_t i = 0; i < listen_count; ++i)
            if (controls[i].id == id) {
                if (!(x >= controls[i].minimum && x <= controls[i].maximum)) return false;
                listen_[i] = static_cast<int>(x);
                return true;
            }
        const auto list = parameters();
        const auto found = std::ranges::find(list, id, &ParameterDescriptor::id);
        if (found == list.end() || found->restarts || !(x >= found->minimum && x <= found->maximum)) return false;
        wanted_[static_cast<std::size_t>(found - list.begin())].store(x, std::memory_order_relaxed);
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
                settle_ = false;
                ticks_ = 0;
                update(true);
            } else if (ticks_ == tick_frames) {
                ticks_ = 0;
                update(false);
            }
            auto size = std::min(left.size() - done, tick_frames - ticks_);
            if (point != context.parameters.end()) size = std::min(size, point->offset - done);
            const auto part = [&](auto samples) { return samples.empty() ? samples : samples.subspan(done, size); };
            run(part(left), part(right), part(context.key_left), part(context.key_right));
            ticks_ += size;
            done += size;
        }
    }

private:
    struct Lane {
        dsp::SlidingMaximum window;
        double peak{};                    // Of the current beat.
        double envelope{};                // Level that decides whether upward compression would raise noise.
        double above_slow{}, below_slow{}; // After the release.
        double above{}, below{};          // After the attack: the gain change in decibels.
        void clear() noexcept {
            window.clear();
            peak = envelope = above_slow = below_slow = above = below = 0;
        }
    };
    struct Band {
        BandPass detector;
        std::array<std::array<Section, most_sections>, 2> shelves;
        std::array<Lane, 2> lanes;
        Curve curve;
        Target target{};
        bool active{}, both{}, low_open{}, high_open{}, own{true};
        double low{}, high{}; // The edges as filter tunings.
        double presence{};    // 0 while the band enters or leaves, 1 when it acts in full.
        std::size_t warming{}, hold{1};
        double rise{}, fall{}, envelope_fall{};
        Pair change{};        // Gain change of the dynamics, after `mix`.
        void clear() noexcept {
            detector.clear();
            for (auto& side : shelves) for (auto& section : side) section.clear();
            for (auto& lane : lanes) lane.clear();
        }
    };
    using Smooth = dsp::Smooth<tick_frames>;
    struct Mixing { Smooth gain, output, difference, key, solo; };

    double now_of(std::size_t band, Field field) const noexcept { return now_[at(band, field)]; }

    // Sixteen frames of settings. `now` skips every transition.
    void update(bool now) noexcept {
        for (auto& tone : tones_) tone.rest();
        // Knobs and lanes arrive within about 5 ms, switches and choices at once.
        const auto share = 1 - dsp::keep(tick_rate_, .0015);
        const auto list = parameters();
        for (std::size_t i = 0; i < count; ++i) {
            if (now_[i] == goal_[i]) continue;
            const auto& parameter = list[i];
            const bool ratio = parameter.scale == ParameterScale::logarithmic;
            if (now || parameter.kind != ParameterKind::continuous || std::abs(goal_[i] - now_[i]) < 1e-6 * (ratio ? goal_[i] : 1)) now_[i] = goal_[i];
            else if (ratio) now_[i] *= std::pow(goal_[i] / now_[i], share);
            else now_[i] += (goal_[i] - now_[i]) * share;
        }
        const auto mixed = now_[wet] / 100;
        for (std::size_t b = 0; b < bands; ++b) update_band(b, bands_[b], share, mixed, now);

        if (listen_[listen_equal].load(std::memory_order_relaxed)) {
            if (loud_out_ > 1e-10 && loud_in_ > 1e-10) match_ = std::clamp(std::sqrt(loud_in_ / loud_out_), .016, 63.);
        } else match_ = 1;
        // Listening controls fade over about 5 ms.
        const auto fade = [&](Smooth& item, double goal) { item.aim(now || std::abs(goal - item.value) < 1e-4 ? goal : item.value + (goal - item.value) * share, now); };
        const auto key_band = listen_[listen_key].load(std::memory_order_relaxed), solo = listen_[listen_solo].load(std::memory_order_relaxed);
        const bool difference = listen_[listen_difference].load(std::memory_order_relaxed) != 0;
        heard_key_ = key_band ? static_cast<std::size_t>(key_band - 1) : heard_key_;
        smooth_.gain.aim(dsp::amplitude(now_[output]), now);
        fade(smooth_.output, key_band || difference ? 0 : match_);
        fade(smooth_.difference, !key_band && difference ? 1 : 0);
        fade(smooth_.key, key_band ? 1 : 0);
        fade(smooth_.solo, solo && !key_band ? 1 : 0);
        if (solo) {
            const auto& band = edges(static_cast<std::size_t>(solo - 1));
            const bool jump = now || solo_band_ == 0;
            if (jump) solo_filter_.clear();
            solo_filter_.aim(order_, band.low, band.high, band.low_open, band.high_open, jump);
            solo_filter_.rest();
            solo_band_ = solo;
        } else if (smooth_.solo.value == 0 && smooth_.solo.step == 0) solo_band_ = 0;
        for (auto* value : {&loud_in_, &loud_out_}) if (*value < 1e-30) *value = 0;
    }

    struct Edges { double low, high; bool low_open, high_open; };
    Edges edges(std::size_t b) const noexcept {
        const auto lower = now_of(b, low);
        // A lane can push the edges past each other. The band then becomes very narrow.
        const auto upper = std::max(now_of(b, high), lower * 1.001);
        const auto place = [&](double frequency) { return std::tan(std::numbers::pi * std::min(.49, frequency / rate_)); };
        return {place(lower), place(upper), lower <= lowest_edge * (1 + 1e-9), upper >= highest_edge * (1 - 1e-9) || upper >= .49 * rate_};
    }

    void update_band(std::size_t b, Band& band, double share, double mixed, bool now) noexcept {
        const bool wanted = now_of(b, on) != 0;
        const auto target_wanted = static_cast<Target>(static_cast<int>(now_of(b, target)));
        bool jump = now;
        if (now && band.active && band.target != target_wanted) band.active = false;
        // A band enters at 0 dB. Its filters first hear about two waves of its lower edge, or they would start with a jolt.
        const bool leaving = band.active && (!wanted || band.target != target_wanted);
        if (leaving && (now || band.presence == 0)) {
            band.active = false;
            band.change = {};
        }
        if (!band.active) {
            if (!wanted) return;
            band.clear();
            band.active = jump = true;
            band.target = target_wanted;
            band.warming = now ? 0 : static_cast<std::size_t>(std::ceil(tick_rate_ * std::clamp(2 / now_of(b, low), .005, .05)));
            band.presence = now ? 1 : 0;
        } else if (leaving) {
            band.presence = band.presence < .01 ? 0 : band.presence * (1 - share);
        } else if (band.warming) {
            --band.warming;
        } else band.presence = band.presence > .9999 ? 1 : band.presence + (1 - band.presence) * share;

        band.detector.rest();
        for (auto& side : band.shelves) for (auto& section : side) section.rest();
        for (auto& lane : band.lanes)
            for (auto* value : {&lane.envelope, &lane.above_slow, &lane.below_slow, &lane.above, &lane.below})
                if (std::abs(*value) < 1e-15) *value = 0;

        const auto place = edges(b);
        band.detector.aim(order_, place.low, place.high, place.low_open, place.high_open, jump);
        band.curve = curve_of(now_, b);
        band.own = !external_ || now_of(b, key) == 0;
        band.both = band.target == Target::stereo && now_[channel_link] < 100;
        const auto period = tones_[band.own ? 0 : 1].period(now_of(b, low));
        band.hold = ahead_beats_ + static_cast<std::size_t>(std::ceil(period * .55 * beat_rate_)) + 1;
        band.rise = 1 - dsp::keep(beat_rate_, now_of(b, attack) / 1000);
        const auto seconds = std::max(now_of(b, release) / 1000, 2 * period);
        band.fall = dsp::keep(beat_rate_, seconds);
        band.envelope_fall = dsp::keep(beat_rate_, std::max(seconds, .05));

        // The shelves of the whole gain. The lower edge raises everything above it, the upper edge takes it back.
        Pair decibels{};
        for (std::size_t c = 0; c < 2; ++c) {
            const bool acts = band.target == Target::stereo || c == (band.target == Target::mid ? 0u : 1u);
            const auto& lane = band.lanes[band.both ? c : 0];
            band.change[c] = acts ? (lane.above + lane.below) * mixed : 0;
            decibels[c] = acts ? band.presence * total_change(lane.above + lane.below, now_of(b, band_output), mixed) : 0;
        }
        for (std::size_t side = 0; side < 2; ++side) {
            const auto edge = side == 0 ? place.low : place.high;
            const bool open = side == 0 ? place.low_open : place.high_open;
            for (std::size_t c = 0; c < 2; ++c) roots_[c] = root(order_, side == 0 ? decibels[c] : -decibels[c]);
            for (std::size_t i = 0; i < order_ / 2; ++i) {
                const auto k = damping_[i];
                Weights goal;
                for (std::size_t c = 0; c < 2; ++c) {
                    const auto r = roots_[c], r2 = r * r, r4 = r2 * r2;
                    set_tuning(goal, c, tune(edge * r, k));
                    // Past an open edge there is nothing: the lower one raises all, the upper one takes nothing back.
                    goal.high[c] = open && side == 1 ? 1 : r4;
                    goal.mid[c] = open ? 0 : k * (r2 - r4);
                    goal.bottom[c] = open ? 0 : 1 - r4;
                }
                band.shelves[side][i].aim(goal, jump);
            }
        }
    }

    void run(std::span<float> left, std::span<float> right, std::span<const float> key_left, std::span<const float> key_right) noexcept {
        const auto frames = left.size();
        Line own, external, sound, dry, heard{};
        std::array<std::array<float, tick_frames>, 4> shown;
        const auto clean = [](float x) { return std::isfinite(x) ? std::clamp(static_cast<double>(x), -loudest, loudest) : 0.; };
        for (std::size_t i = 0; i < frames; ++i) {
            // One broken sample must not silence the track for good.
            own[i] = {clean(left[i]), clean(right[i])};
            meters_[read_input] = std::max(meters_[read_input], static_cast<float>(std::max(std::abs(own[i][0]), std::abs(own[i][1]))));
            for (std::size_t c = 0; c < 2; ++c) {
                shown[c][i] = dry_[c].push(static_cast<float>(own[i][c]));
                sound[i][c] = dry[i][c] = shown[c][i];
            }
            tones_[0].push(own[i][0], own[i][1]);
            if (external_) {
                external[i] = {clean(key_left[i]), clean(key_right[i])};
                tones_[1].push(external[i][0], external[i][1]);
            }
        }
        for (std::size_t b = 0; b < bands; ++b) {
            auto& band = bands_[b];
            if (!band.active) continue;
            // Every band listens to the input of the device, so no band depends on the work of another.
            auto ear = band.own ? own : external;
            if (band.own && band.target != Target::stereo) {
                const auto sign = band.target == Target::mid ? .5 : -.5;
                for (std::size_t i = 0; i < frames; ++i) ear[i][0] = ear[i][1] = .5 * ear[i][0] + sign * ear[i][1];
            }
            band.detector.run(std::span(ear).first(frames));
            if (b == heard_key_) heard = ear;
            detect(b, band, std::span<const Pair>(ear).first(frames));

            const auto samples = std::span(sound).first(frames);
            const bool split = band.target != Target::stereo;
            if (split) for (auto& x : samples) x = {.5 * (x[0] + x[1]), .5 * (x[0] - x[1])};
            for (auto& side : band.shelves)
                for (std::size_t i = 0; i < order_ / 2; ++i) side[i].run(samples);
            if (split) for (auto& x : samples) x = {x[0] + x[1], x[0] - x[1]};
        }
        const auto gain = smooth_.gain.value;
        for (std::size_t i = 0; i < frames; ++i)
            for (std::size_t c = 0; c < 2; ++c) shown[2 + c][i] = static_cast<float>(sound[i][c] * gain);
        std::array<std::span<const float>, 4> channels;
        for (std::size_t c = 0; c < 4; ++c) channels[c] = std::span<const float>(shown[c]).first(frames);
        signals_->publish(channels, frames);
        finish(left, right, std::span<const Pair>(dry).first(frames), std::span(sound).first(frames), std::span<const Pair>(heard).first(frames));
    }

    void detect(std::size_t b, Band& band, std::span<const Pair> ear) noexcept {
        auto place = ticks_ % beat_frames;
        for (const auto& x : ear) {
            for (std::size_t c = 0; c < 2; ++c) band.lanes[c].peak = std::max(band.lanes[c].peak, std::abs(x[c]));
            if (++place == beat_frames) {
                place = 0;
                beat(b, band);
            }
        }
    }

    void beat(std::size_t b, Band& band) noexcept {
        auto& [first, second] = band.lanes;
        std::array<double, 2> level{std::exchange(first.peak, 0.), std::exchange(second.peak, 0.)};
        if (!band.both) level[0] = std::max(level[0], level[1]);
        const std::size_t lanes = band.both ? 2 : 1;
        for (std::size_t c = 0; c < lanes; ++c) {
            auto& lane = band.lanes[c];
            level[c] = static_cast<double>(lane.window.push(static_cast<float>(level[c]), band.hold));
            lane.envelope = std::max(level[c], lane.envelope * band.envelope_fall);
        }
        const auto loud = lanes == 2 ? std::max(level[0], level[1]) : level[0];
        const auto both = want(band, loud);
        const auto link = now_[channel_link] / 100;
        const auto envelope = std::max(first.envelope, lanes == 2 ? second.envelope : 0.);
        const auto fade = band.curve.below_range > 0 ? band.curve.fade(dsp::decibels(std::max(envelope, 1e-9))) : 1.;
        for (std::size_t c = 0; c < lanes; ++c) {
            auto [above, below] = both;
            if (lanes == 2) {
                const auto own = want(band, level[c]);
                above = link * both.above + (1 - link) * own.above;
                below = link * both.below + (1 - link) * own.below;
            }
            below *= fade;
            auto& lane = band.lanes[c];
            // A rising level acts at once and then passes the attack. That is more change above, and less below.
            const auto released = [&](double wanted, double slow) { return wanted + (slow - wanted) * band.fall; };
            const auto same = [](double a, double x) { return a * x >= 0; };
            lane.above_slow = same(above, lane.above_slow) && std::abs(above) >= std::abs(lane.above_slow) ? above : released(above, lane.above_slow);
            lane.below_slow = same(below, lane.below_slow) && std::abs(below) <= std::abs(lane.below_slow) ? below : released(below, lane.below_slow);
            lane.above += (lane.above_slow - lane.above) * band.rise;
            lane.below += (lane.below_slow - lane.below) * band.rise;
        }
        if (lanes == 1) {
            // A linked channel keeps the state of the other, so unlinking later does not jump.
            second.envelope = first.envelope;
            second.above_slow = first.above_slow;
            second.below_slow = first.below_slow;
            second.above = first.above;
            second.below = first.below;
        }
        auto* meter = &meters_[b * per_band];
        meter[read_level] = std::max(meter[read_level], static_cast<float>(loud));
        for (const auto change : band.change) {
            meter[read_cut] = std::max(meter[read_cut], static_cast<float>(-change));
            meter[read_boost] = std::max(meter[read_boost], static_cast<float>(change));
        }
    }
    struct Wanted { double above, below; };
    static Wanted want(const Band& band, double level) noexcept {
        const auto x = dsp::decibels(std::max(level, 1e-9));
        return {band.curve.above(x), band.curve.below(x)};
    }

    void finish(std::span<float> left, std::span<float> right, std::span<const Pair> dry, std::span<Pair> sound, std::span<const Pair> key) noexcept {
        Line result{};
        for (std::size_t i = 0; i < sound.size(); ++i) {
            const auto gain = smooth_.gain.next(), direct = smooth_.output.next(), difference = smooth_.difference.next(), hear = smooth_.key.next();
            const auto& in = dry[i];
            const Pair out{sound[i][0] * gain, sound[i][1] * gain};
            loud_in_ += (in[0] * in[0] + in[1] * in[1] - loud_in_) * loud_share_;
            loud_out_ += (out[0] * out[0] + out[1] * out[1] - loud_out_) * loud_share_;
            meters_[read_output] = std::max(meters_[read_output], static_cast<float>(std::max(std::abs(out[0]), std::abs(out[1]))));
            for (std::size_t c = 0; c < 2; ++c)
                result[i][c] = direct == 1 && difference == 0 && hear == 0 ? out[c]
                    : direct * out[c] + difference * (sound[i][c] - in[c]) + hear * key[i][c];
            if (++entry_ == entry_frames_) publish();
        }
        if (solo_band_) {
            auto alone = result;
            solo_filter_.run(std::span(alone).first(sound.size()));
            for (std::size_t i = 0; i < sound.size(); ++i) {
                const auto share = smooth_.solo.next();
                for (std::size_t c = 0; c < 2; ++c) result[i][c] += (alone[i][c] - result[i][c]) * share;
            }
        }
        for (std::size_t i = 0; i < sound.size(); ++i) {
            left[i] = static_cast<float>(result[i][0]);
            right[i] = static_cast<float>(result[i][1]);
        }
    }

    void publish() noexcept {
        entry_ = 0;
        auto values = std::exchange(meters_, {});
        const auto level = [&](std::size_t index) {
            values[index] = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, values[index])), -100., 20.));
        };
        for (std::size_t b = 0; b < bands; ++b) level(b * per_band + read_level);
        level(read_input);
        level(read_output);
        feed_->publish(values);
    }

    DeviceState state_;
    unsigned rate_, entry_frames_{1}, entry_{};
    std::size_t order_{4}, ahead_{}, ahead_beats_{};
    double beat_rate_{}, tick_rate_{};
    std::array<dsp::Delay, 2> dry_;
    std::array<Band, bands> bands_;
    std::array<LowTone, 2> tones_; // Of the input and of the external key.
    const std::array<double, most_sections> damping_{[this] {
        std::array<double, most_sections> values{};
        const auto order = order_of(numbers(state_)[slope]);
        for (std::size_t i = 0; i < order / 2; ++i) values[i] = damping(order, i);
        return values;
    }()};
    Pair roots_{};
    BandPass solo_filter_;
    int solo_band_{};
    std::size_t heard_key_{};
    std::unique_ptr<ReadingFeed> feed_{std::make_unique<ReadingFeed>()};
    std::array<float, read_count> meters_{};
    std::unique_ptr<SignalFeed> signals_{std::make_unique<SignalFeed>(multiband_detail::signals().size(), rate_)};

    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::array<std::atomic<int>, listen_count> listen_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::uint64_t seen_{};
    std::array<double, count> taken_{}, goal_{}, now_{}; // Last delivered, aimed at, and in use.
    bool settle_{true}, external_{};
    std::size_t ticks_{};
    Mixing smooth_{};
    const double loud_share_{1 - dsp::keep(rate_, 1)};
    double loud_in_{}, loud_out_{}, match_{1};
};
} // namespace

std::unique_ptr<RetainedProcessor> make_engine(const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Multiband>(state, setup); }

} // namespace kj::native::multiband_detail
