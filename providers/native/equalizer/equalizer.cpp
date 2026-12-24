#include <kj/native/equalizer.hpp>

#include "../dsp/dynamics.hpp"
#include "../dsp/moving_filter.hpp"
#include "../mix/scales.hpp"
#include "linear_phase.hpp"
#include "settings.hpp"

#include <atomic>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <utility>

// MIX-006 (#174). Sixteen bands in series, each a chain of state variable filters that can move while they sound. A band with a
// range listens to the input or the key around its frequency and moves its gain. The linear-phase mode replaces the filters with
// one impulse response of the same magnitude (linear_phase.hpp).
namespace kj::native {
namespace {
using namespace eq;

constexpr ParameterChoice shapes[]{{0, "Bell"}, {1, "Low Shelf"}, {2, "High Shelf"}, {3, "Low Cut"}, {4, "High Cut"}, {5, "Notch"}, {6, "Tilt"}};
constexpr ParameterChoice slopes[]{{0, "6 dB/oct"}, {1, "12 dB/oct"}, {2, "24 dB/oct"}, {3, "48 dB/oct"}, {4, "96 dB/oct"}};
constexpr ParameterChoice placements[]{{0, "Stereo"}, {1, "Left"}, {2, "Right"}, {3, "Mid"}, {4, "Side"}};
constexpr ParameterChoice keys[]{{0, "Own Input"}, {1, "External"}};
constexpr ParameterChoice phases[]{{0, "Zero Latency"}, {1, "Linear"}};
constexpr ParameterChoice resolutions[]{{0, "Medium"}, {1, "High"}, {2, "Very High"}};
constexpr std::int32_t with_gain[]{0, 1, 2, 6}, with_q[]{0, 1, 2, 3, 4, 5}, with_slope[]{1, 2, 3, 4}, with_range[]{0, 1, 2}, yes[]{1};
constexpr ParameterCondition linear_only[]{{"phase", yes}};
constexpr auto logarithmic = ParameterScale::logarithmic;

constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices,
                                     std::int32_t initial, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1, initial, choices};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}
constexpr ParameterDescriptor toggle(std::string_view id, std::string_view label, std::string_view help) {
    ParameterDescriptor descriptor{id, label, "", ParameterKind::boolean, 0, 1, 1, false};
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}

constexpr auto frequency_field = quantity("frequency", "Frequency", "Hz", 10, 30'000, .01, 1'000., "Center of a bell, notch or tilt, corner of a cut, middle of a shelf.", logarithmic);
constexpr auto gain_field = quantity("gain", "Gain", "dB", -30, 30, .01, 0., "Boost or cut. A tilt reaches it five octaves above the frequency, and the opposite five octaves below.");
constexpr auto q_field = quantity("q", "Q", "", .025, 40, .001, 1., "Higher is narrower. For cuts and shelves 1 is the flattest curve, and more adds a resonance.", logarithmic);

// One band, as descriptors whose names still need the number of the band.
std::array<ParameterDescriptor, field_count> band_fields() {
    std::array<ParameterDescriptor, field_count> list{};
    list[on] = toggle("on", "On", "A band that is off changes nothing and costs nothing.");
    list[shape] = choice("shape", "Shape", shapes, 0, "Bell, shelves and tilt boost or cut. Cuts remove one end of the spectrum, a notch removes one frequency.");
    list[frequency] = frequency_field;
    list[gain] = gain_field;
    list[q] = q_field;
    list[slope] = choice("slope", "Slope", slopes, 1, "Steepness of cuts and shelves.");
    list[placement] = choice("placement", "Placement", placements, 0, "The part of the stereo sound that the band changes.");
    list[range] = quantity("range", "Range", "dB", -30, 30, .01, 0.,
        "0 is a static band. Otherwise the gain moves by up to this much while the sound around the frequency is above the threshold.");
    list[threshold] = quantity("threshold", "Threshold", "dBFS", -80, 0, .01, -30., "Level around the frequency from which a band with a range moves.");
    list[key] = choice("key", "Key", keys, 0, "What a band with a range listens to. External is the key channel of the insert.");
    return list;
}

// The descriptors refer to texts and conditions inside the table, so it is built in place and never moves.
struct Table {
    std::deque<std::string> texts;
    std::array<std::array<ParameterCondition, 2>, band_count * field_count> conditions{};
    std::array<ParameterDescriptor, parameter_count> parameters{};
    std::array<ReadingDescriptor, band_count + 2> readings{};
    std::array<ParameterChoice, band_count> bands{};
    std::array<ParameterChoice, band_count + 1> bands_or_all{};

    std::string_view keep(std::string text) { return texts.emplace_back(std::move(text)); }
    Table() {
        const auto fields = band_fields();
        constexpr std::span<const std::int32_t> any{};
        constexpr std::array<std::span<const std::int32_t>, field_count> needs{any, any, any, with_gain, with_q, with_slope, any, with_range, with_range, with_range};
        for (std::size_t band = 0; band < band_count; ++band) {
            const auto number = std::to_string(band + 1), prefix = "b" + number + "-", name = "Band " + number;
            const auto group = keep(name), on_id = keep(prefix + "on"), shape_id = keep(prefix + "shape");
            for (std::size_t field = 0; field < field_count; ++field) {
                const auto at = band * field_count + field;
                auto& parameter = parameters[at] = fields[field];
                parameter.id = field == on ? on_id : field == shape ? shape_id : keep(prefix + std::string(fields[field].id));
                parameter.label = keep(name + " " + std::string(fields[field].label));
                parameter.group = group;
                if (field == on) continue;
                conditions[at] = {ParameterCondition{on_id, yes}, ParameterCondition{shape_id, needs[field]}};
                parameter.active_when = std::span(conditions[at]).first(needs[field].empty() ? 1 : 2);
            }
            readings[band] = {keep(prefix + "movement"), keep(name + " Movement"), "dB", 0, 60, "How far the range moves the gain now, towards the sign of the range."};
            bands[band] = bands_or_all[band + 1] = {static_cast<std::int32_t>(band + 1), group};
        }
        bands_or_all[0] = {0, "All Bands"};
        parameters[phase] = choice("phase", "Phase", phases, 0,
            "Zero Latency suits most sounds. Linear keeps the shape of the wave, for parallel tracks and masters, but adds latency and a faint sound before hard hits.");
        parameters[resolution] = choice("resolution", "Resolution", resolutions, 1,
            "Accuracy of low frequencies in Linear against latency: about 107, 192 or 363 ms. In Very High the ranges of the bands do not act.");
        parameters[phase].restarts = parameters[resolution].restarts = true;
        parameters[resolution].active_when = linear_only;
        parameters[amount] = quantity("amount", "Amount", "%", 0, 200, .1, 100., "Scales the gain and the range of every band.");
        parameters[output] = quantity("output", "Output", "dB", -36, 36, .01, 0., "Level after all bands.");
        for (const auto global : {phase, resolution, amount, output}) parameters[global].group = "Output";
        readings[band_count] = {"input", "Input", "dBFS", -100, 20, "Peak of the louder channel before the bands."};
        readings[band_count + 1] = {"output", "Output", "dBFS", -100, 60, "Peak of the louder channel after the bands."};
    }
    Table(const Table&) = delete;
    Table& operator=(const Table&) = delete;
};
const Table& table() {
    static const Table made;
    return made;
}

constexpr SignalDescriptor signal_list[]{
    {"input", "Input", "The sound before the bands, aligned with the output."},
    {"output", "Output", "The sound after the bands."},
    {"key", "Key", "The key channel. Silent without one."}};

const std::array<ParameterDescriptor, 3>& listening() {
    static const auto list = [] {
        std::array<ParameterDescriptor, 3> made{
            ParameterDescriptor{"solo", "Solo Band", "", ParameterKind::integer, 0, static_cast<double>(band_count), 1, std::int32_t{0}},
            toggle("difference", "Difference", "Hear only what the equalizer changes."),
            toggle("equal-loudness", "Equal Loudness", "Plays the result as loud as the input, for a fair comparison.")};
        made[0].description = "Hear only the region around one band. 0 hears everything.";
        made[0].automatable = false;
        return made;
    }();
    return list;
}

using Frames = LinearPhase::Frames;
constexpr std::size_t tick_frames = LinearPhase::tick;
using dsp::Coefficients;
using dsp::Memory;
using Smooth = dsp::Smooth<tick_frames>;

// The part of the stereo sound that a band works on, as one or two lanes, and back.
constexpr std::size_t lanes_of(Placement placement) noexcept { return placement == Placement::stereo ? 2 : 1; }
inline std::array<double, 2> take(Placement placement, double left, double right) noexcept {
    switch (placement) {
    case Placement::stereo: return {left, right};
    case Placement::left: return {left, 0};
    case Placement::right: return {right, 0};
    case Placement::mid: return {(left + right) / 2, 0};
    case Placement::side: return {(left - right) / 2, 0};
    }
    return {};
}

// Hears the region that a band works on: around a bell or notch, and the side that a shelf or cut changes.
class Region {
public:
    void clear() noexcept { memory_ = {}; }
    void tune(const Band& band, double rate) noexcept {
        kind_ = band.shape == Shape::bell || band.shape == Shape::notch ? Kind::around
              : band.shape == Shape::low_shelf || band.shape == Shape::low_cut ? Kind::below
              : band.shape == Shape::tilt ? Kind::all : Kind::above;
        const auto g = std::tan(std::numbers::pi * std::min(.49, band.frequency / rate));
        k_ = kind_ == Kind::around ? 1 / std::max(band.q, .1) : std::numbers::sqrt2;
        a1_ = 1 / (1 + g * (g + k_));
        a2_ = g * a1_;
        a3_ = g * a2_;
    }
    double hear(std::size_t lane, double x) noexcept {
        const auto [band, low] = dsp::step(memory_[lane], x, a1_, a2_, a3_);
        return kind_ == Kind::all ? x : kind_ == Kind::around ? k_ * band : kind_ == Kind::below ? low : x - k_ * band - low;
    }
    // The square of the level. Around a band the three outputs of the filter are a quarter of a turn apart, so a steady tone
    // reads its exact peak at every sample and a low one needs no slow follower.
    double power(std::size_t lane, double x) noexcept {
        const auto [band, low] = dsp::step(memory_[lane], x, a1_, a2_, a3_);
        const auto high = x - k_ * band - low;
        switch (kind_) {
        case Kind::around: return std::max(0., k_ * k_ * (band * band - low * high));
        case Kind::below: return low * low;
        case Kind::above: return high * high;
        case Kind::all: return x * x;
        }
        return 0;
    }
    void rest() noexcept {
        for (auto& lane : memory_) lane.rest();
    }

private:
    enum class Kind { around, below, above, all };
    Kind kind_{};
    double k_{1}, a1_{1}, a2_{}, a3_{};
    std::array<Memory, 2> memory_{};
};

// How far a band with a range moves, in positive decibels. Each tick takes the loudest moment of its frames.
class Movement {
public:
    static constexpr double share = .6, knee = 6;
    void clear() noexcept {
        region_.clear();
        fast_ = slow_ = value = loudest_ = 0;
    }
    void hear(std::size_t lanes, std::array<double, 2> x) noexcept {
        for (std::size_t lane = 0; lane < lanes; ++lane) loudest_ = std::max(loudest_, region_.power(lane, x[lane]));
    }
    void update(const BandSettings& band, double rate) noexcept {
        if (!(band.band == tuned_) || rate != rate_) {
            region_.tune(tuned_ = band.band, rate);
            rate_ = rate;
            // Low bands move slowly, because a fast gain would follow the wave itself.
            const auto ticks = rate / static_cast<double>(tick_frames), f = band.band.frequency;
            const auto recovery = .04 + 25 / f;
            rise_ = 1 - dsp::keep(ticks, std::clamp(1.5 / f, .001, .02));
            fall_ = dsp::keep(ticks, recovery);
            settle_ = 1 - dsp::keep(ticks, .4);
            leave_ = 1 - dsp::keep(ticks, 4 * recovery);
        }
        const auto power = std::exchange(loudest_, 0.);
        const auto over = power > 1e-10 ? dsp::compression(10 * std::log10(power), band.threshold, std::numeric_limits<double>::infinity(), knee) : 0.;
        const auto wanted = std::min(std::abs(band.range), over * share);
        // A single peak only reaches the fast follower. A sustained level also fills the slow one, which then holds the gain.
        fast_ = std::max(wanted, fast_ * fall_);
        slow_ += (wanted - slow_) * (wanted > slow_ ? settle_ : leave_);
        value += (std::max(fast_, slow_) - value) * rise_;
        for (auto* item : {&fast_, &slow_, &value}) if (*item < 1e-9) *item = 0;
        region_.rest();
    }
    double value{};

private:
    Region region_;
    Band tuned_{Shape::tilt, 0, 0, 0, 0};
    double rate_{}, rise_{}, fall_{}, settle_{}, leave_{}, fast_{}, slow_{}, loudest_{};
};

// The filters of one band in the zero-latency mode.
class Filters {
public:
    void clear() noexcept {
        share_ = from_ = 0;
        memory_ = {};
        placed_ = false;
    }
    bool sounding() const noexcept { return share_ > 0 || from_ > 0; }

    // The next sixteen frames. A new gain, frequency or Q moves the filters. A new kind of filter fades in after the old one has
    // faded out, over about 5 ms each.
    void update(const BandSettings& wanted, double rate, bool now) noexcept {
        const auto same = [&] {
            return placed_ && wanted.band.shape == band_.shape && wanted.band.order == band_.order && wanted.placement == placement_;
        };
        if (std::exchange(moving_, false)) aim(now_);
        if (wanted.on && (share_ == 0 || (now && !same()))) {
            memory_ = {};
            placement_ = wanted.placement;
            band_ = wanted.band;
            sections_ = design(band_, rate);
            aim(now_);
            placed_ = true;
        }
        const bool stays = wanted.on && same();
        if (stays && !(wanted.band == band_)) {
            band_ = wanted.band;
            sections_ = design(band_, rate);
            if (now) aim(now_);
            else {
                std::array<Coefficients, most_sections> goal;
                aim(goal);
                for (std::size_t i = 0; i < sections_.count; ++i) step_[i] = now_[i].towards(goal[i], tick_frames);
                moving_ = true;
            }
        }
        const auto pace = static_cast<double>(tick_frames) / (rate * .005);
        from_ = share_;
        share_ = std::clamp(share_ + (stays ? pace : -pace), 0., 1.);
        if (now) from_ = share_ = stays ? 1 : 0;
        for (auto& section : memory_)
            for (auto& lane : section) lane.rest();
    }
    // `first` counts from the start of the tick.
    void process(std::span<std::array<double, 2>> sound, std::size_t first) noexcept {
        if (from_ == 0 && share_ == 0) return;
        if (placement_ == Placement::stereo) lanes<2>(sound, first);
        else lanes<1>(sound, first);
    }

private:
    void aim(std::array<Coefficients, most_sections>& into) const noexcept {
        for (std::size_t i = 0; i < sections_.count; ++i) into[i] = Coefficients::from(sections_.list[i]);
    }
    template<std::size_t Lanes> void lanes(std::span<std::array<double, 2>> sound, std::size_t first) noexcept {
        std::array<std::array<double, Lanes>, tick_frames> x;
        const auto count = sound.size();
        for (std::size_t i = 0; i < count; ++i) {
            const auto part = take(placement_, sound[i][0], sound[i][1]);
            for (std::size_t c = 0; c < Lanes; ++c) x[i][c] = part[c];
        }
        for (std::size_t s = 0; s < sections_.count; ++s) {
            auto c = now_[s];
            const auto& d = step_[s];
            auto memory = memory_[s];
            auto a1 = 1 / (1 + c.g * (c.g + c.k)), a2 = c.g * a1, a3 = c.g * a2;
            for (std::size_t i = 0; i < count; ++i) {
                if (moving_) {
                    c = now_[s].moved(d, static_cast<double>(first + i + 1));
                    a1 = 1 / (1 + c.g * (c.g + c.k));
                    a2 = c.g * a1;
                    a3 = c.g * a2;
                }
                for (std::size_t lane = 0; lane < Lanes; ++lane) {
                    const auto [band, low] = dsp::step(memory[lane], x[i][lane], a1, a2, a3);
                    x[i][lane] = c.high * x[i][lane] + c.band * band + c.low * low;
                }
            }
            memory_[s] = memory;
        }
        const bool whole = from_ == 1 && share_ == 1;
        for (std::size_t i = 0; i < count; ++i) {
            const auto share = whole ? 1. : from_ + (share_ - from_) * static_cast<double>(first + i + 1) / static_cast<double>(tick_frames);
            auto& [left, right] = sound[i];
            if constexpr (Lanes == 2) {
                left = whole ? x[i][0] : left + share * (x[i][0] - left);
                right = whole ? x[i][1] : right + share * (x[i][1] - right);
            } else {
                // Only the difference is added, so the other part of the sound stays as it is.
                const auto change = share * (x[i][0] - take(placement_, left, right)[0]);
                if (placement_ != Placement::right) left += change;
                if (placement_ == Placement::right || placement_ == Placement::mid) right += change;
                else if (placement_ == Placement::side) right -= change;
            }
        }
    }

    Band band_{};
    Placement placement_{};
    Sections sections_{};
    std::array<Coefficients, most_sections> now_{}, step_{};
    std::array<std::array<Memory, 2>, most_sections> memory_{};
    double share_{}, from_{};
    bool moving_{}, placed_{};
};

struct Size { std::size_t half_length, block; };
std::optional<Size> linear_size(std::span<const double> values, unsigned rate) noexcept {
    if (values[phase] == 0) return {};
    const std::size_t times = rate > 100'000 ? 4 : rate > 50'000 ? 2 : 1;
    return Size{(std::size_t{4'096} << static_cast<int>(values[resolution])) * times, 512 * times};
}
// The largest latency that KJ compensates in one path (ADR-031).
constexpr std::size_t most_latency = 65'536;

class Equalizer final : public RetainedProcessor {
public:
    Equalizer(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial), rate_(setup.rate), taken_(values_of(state_, table().parameters)), goal_(taken_), now_(taken_),
          sounds_(std::size(signal_list), setup.rate) {
        for (std::size_t i = 0; i < parameter_count; ++i) wanted_[i] = taken_[i];
        if (const auto size = linear_size(taken_, rate_)) {
            latency_ = LinearPhase::latency(size->half_length, size->block);
            if (latency_ > most_latency)
                throw Error(ErrorCode::limit, "The Very High resolution of the EQ needs a sample rate of 96 kHz or less. Choose High or Zero Latency");
            ranges_act_ = taken_[resolution] < 2;
            linear_ = std::make_unique<LinearPhase>(rate_, size->half_length, size->block, ranges_act_);
            // Kernels need a few blocks. A layout waits so that they change when the sound that entered with it leaves.
            waiting_.resize(latency_ / size->block - LinearPhase::reaction);
            late_.resize(latency_ / tick_frames);
            for (auto* pair : {&dry_, &late_key_})
                for (auto& lane : *pair) lane.allocate(latency_);
        }
    }

    ProcessorTiming activate() override {
        entry_frames_ = std::max(1u, rate_ / 100);
        clear();
        return {static_cast<unsigned>(latency_), linear_ ? static_cast<std::int64_t>(latency_) : static_cast<std::int64_t>(rate_)};
    }
    void reset() noexcept override { restart_ = settle_ = true; }
    void clear() override {
        for (auto& band : filters_) band.clear();
        for (auto& movement : movements_) movement.clear();
        for (auto* pair : {&dry_, &late_key_})
            for (auto& lane : *pair) lane.clear();
        if (linear_) {
            take_goals();
            for (std::size_t i = 0; i < parameter_count; ++i) now_[i] = goal_[i];
            read_settings();
            linear_->start(layout());
            linear_->clear();
        }
        region_.clear();
        amounts_ = {};
        loud_in_ = loud_out_ = 0;
        match_ = 1;
        position_ = entry_ = 0;
        meters_ = {};
        restart_ = settle_ = true;
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }
    const ReadingFeed* readings() const noexcept override { return &feed_; }
    const SignalFeed* signals() const noexcept override { return &sounds_; }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = plain(value);
        if (const auto& list = listening(); id == list[0].id) {
            if (!(x >= 0 && x <= static_cast<double>(band_count))) return false;
            solo_.store(static_cast<unsigned>(x), std::memory_order_relaxed);
            return true;
        } else if (id == list[1].id) { difference_ = x != 0; return true; }
        else if (id == list[2].id) { equal_ = x != 0; return true; }
        const auto& parameters = table().parameters;
        const auto found = std::ranges::find(parameters, id, &ParameterDescriptor::id);
        if (found == parameters.end() || found->restarts || !(x >= found->minimum && x <= found->maximum)) return false;
        wanted_[static_cast<std::size_t>(found - parameters.begin())].store(x, std::memory_order_relaxed);
        changes_.fetch_add(1, std::memory_order_release);
        return true;
    }

    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept override {
        if (const auto changes = changes_.load(std::memory_order_acquire); changes != seen_ || restart_) {
            seen_ = changes;
            take_goals();
        }
        auto point = context.parameters.begin();
        for (std::size_t done = 0; done < left.size();) {
            for (; point != context.parameters.end() && point->offset <= done; ++point) {
                goal_[point->index] = point->value;
                restless_ = true;
            }
            if (position_ == 0) update(std::exchange(settle_, false));
            auto size = std::min(left.size() - done, tick_frames - position_);
            if (point != context.parameters.end()) size = std::min(size, point->offset - done);
            const auto part = [&](auto samples) { return samples.empty() ? samples : samples.subspan(done, size); };
            run(part(left), part(right), part(context.key_left), part(context.key_right));
            done += size;
        }
    }

private:
    static constexpr double loudest = 1e6;
    using Pair = std::array<double, 2>;

    // What the sound needs when it leaves the linear-phase filter.
    struct Late { LinearPhase::Amounts amounts{}; double output{1}; };

    void take_goals() noexcept {
        for (std::size_t i = 0; i < parameter_count; ++i)
            if (const auto value = wanted_[i].load(std::memory_order_relaxed); value != taken_[i] || restart_) goal_[i] = taken_[i] = value;
        restart_ = false;
        restless_ = true;
    }
    void read_settings() noexcept {
        for (std::size_t i = 0; i < band_count; ++i) {
            auto& band = settings_[i] = band_settings(now_, i);
            // A band without effect costs nothing, and all of them together leave every sample as it is.
            if (has_gain(band.band.shape) && band.band.gain == 0 && band.range == 0) band.on = false;
        }
    }
    Layout layout() const noexcept {
        Layout made;
        for (std::size_t i = 0; i < band_count; ++i)
            if (const auto& band = settings_[i]; band.on) made.bands[i] = {true, band.band, band.placement, ranges_act_ ? band.range : 0};
        return made;
    }

    // Before each sixteen frames. `now` skips every transition.
    void update(bool now) noexcept {
        // Knobs and lanes arrive within about 5 ms.
        const auto share = 1 - dsp::keep(static_cast<double>(rate_) / tick_frames, .0015);
        if (restless_ || now) {
            restless_ = false;
            const auto& parameters = table().parameters;
            for (std::size_t i = 0; i < parameter_count; ++i) {
                if (now_[i] == goal_[i]) continue;
                const bool ratio = parameters[i].scale == logarithmic;
                const auto rest = ratio ? std::abs(goal_[i] / now_[i] - 1) : std::abs(goal_[i] - now_[i]);
                if (now || parameters[i].kind != ParameterKind::continuous || rest < 1e-5) { now_[i] = goal_[i]; continue; }
                now_[i] = ratio ? now_[i] * std::pow(goal_[i] / now_[i], share) : now_[i] + (goal_[i] - now_[i]) * share;
                restless_ = true;
            }
            read_settings();
        }
        LinearPhase::Amounts amounts{};
        for (std::size_t i = 0; i < band_count; ++i) {
            auto band = settings_[i];
            moves_[i] = band.on && band.range != 0 && (!linear_ || ranges_act_);
            if (moves_[i]) {
                movements_[i].update(band, rate_);
                // Steps of a thousandth of a decibel, so a filter whose gain has come to rest is not designed again.
                const auto moved = std::copysign(std::round(movements_[i].value * 1024) / 1024, band.range);
                band.band.gain += moved;
                amounts[i] = (dsp::amplitude(moved) - 1) / (dsp::amplitude(band.range) - 1);
                meters_[i] = std::max(meters_[i], static_cast<float>(movements_[i].value));
            } else if (movements_[i].value != 0) movements_[i].clear();
            if (!linear_ && (band.on || filters_[i].sounding())) filters_[i].update(band, rate_, now);
        }
        const auto level = dsp::amplitude(now_[output]);
        if (linear_) {
            Late late{amounts, level};
            if (now) {
                for (auto& entry : late_) entry.output = level;
                std::ranges::fill(waiting_, layout());
                sudden_ = true;
            }
            if (linear_->boundary()) {
                auto next = layout();
                std::swap(next, waiting_[waits_]);
                waits_ = waits_ + 1 == waiting_.size() ? 0 : waits_ + 1;
                linear_->aim(next, std::exchange(sudden_, false));
            }
            std::swap(late, late_[lates_]);
            lates_ = lates_ + 1 == late_.size() ? 0 : lates_ + 1;
            linear_->pull(ready_, amounts_, late.amounts);
            amounts_ = late.amounts;
            output_.aim(late.output, now);
        } else output_.aim(level, now);

        // What the listener hears.
        const bool changes_only = difference_.load(std::memory_order_relaxed);
        if (!equal_.load(std::memory_order_relaxed)) match_ = 1;
        else if (loud_out_ > 1e-10 && loud_in_ > 1e-10) match_ = std::clamp(std::sqrt(loud_in_ / loud_out_), .016, 63.);
        const auto fade = [&](Smooth& item, double goal) { item.aim(now || std::abs(goal - item.value) < 1e-4 ? goal : item.value + (goal - item.value) * share, now); };
        fade(heard_, changes_only ? 0 : match_);
        fade(changed_, changes_only ? 1 : 0);
        const auto solo = solo_.load(std::memory_order_relaxed);
        if (solo) {
            const auto& band = settings_[solo - 1];
            if (alone_.value == 0) region_.clear();
            // Its settings count even while the band is off or flat, so a listener can look for a place first.
            region_.tune(band.band, rate_);
            region_part_ = band.placement;
        }
        fade(alone_, solo ? 1 : 0);
        region_.rest();
        for (auto* value : {&loud_in_, &loud_out_}) if (*value < 1e-30) *value = 0;
    }

    void run(std::span<float> left, std::span<float> right, std::span<const float> key_left, std::span<const float> key_right) noexcept {
        const auto frames = left.size();
        const std::array<std::span<float>, 2> io{left, right};
        const std::array<std::span<const float>, 2> key_io{key_left, key_right};
        const auto clean = [](float sample) { return std::isfinite(sample) ? std::clamp(static_cast<double>(sample), -loudest, loudest) : 0.; };
        std::array<Pair, tick_frames> in, keys{};
        std::array<std::array<float, tick_frames>, 6> shown{};
        for (std::size_t i = 0; i < frames; ++i)
            for (std::size_t c = 0; c < 2; ++c) {
                in[i][c] = clean(io[c][i]); // One broken sample must not silence the track for good.
                if (!key_left.empty()) keys[i][c] = clean(key_io[c][i]);
                shown[4 + c][i] = late_key_[c].push(static_cast<float>(keys[i][c]));
            }
        for (std::size_t b = 0; b < band_count; ++b) {
            if (!moves_[b]) continue;
            const auto& band = settings_[b];
            const auto& source = band.external && !key_left.empty() ? keys : in;
            for (std::size_t i = 0; i < frames; ++i) movements_[b].hear(lanes_of(band.placement), take(band.placement, source[i][0], source[i][1]));
        }

        std::array<Pair, tick_frames> sound = in;
        if (linear_) {
            for (std::size_t i = 0; i < frames; ++i) {
                entering_[position_ + i] = in[i];
                sound[i] = ready_[position_ + i];
            }
        } else for (auto& band : filters_) band.process(std::span(sound).first(frames), position_);

        for (std::size_t i = 0; i < frames; ++i) {
            const auto level = output_.next(), heard = heard_.next(), changed = changed_.next(), alone = alone_.next();
            Pair out{sound[i][0] * level, sound[i][1] * level}, dry;
            for (std::size_t c = 0; c < 2; ++c) {
                dry[c] = linear_ ? dry_[c].push(static_cast<float>(in[i][c])) : in[i][c];
                shown[c][i] = static_cast<float>(dry[c]);
                shown[2 + c][i] = static_cast<float>(out[c]);
                meters_[band_count] = std::max(meters_[band_count], std::abs(shown[c][i]));
                meters_[band_count + 1] = std::max(meters_[band_count + 1], std::abs(shown[2 + c][i]));
            }
            loud_in_ += (dry[0] * dry[0] + dry[1] * dry[1] - loud_in_) * loud_share_;
            loud_out_ += (out[0] * out[0] + out[1] * out[1] - loud_out_) * loud_share_;
            if (heard != 1 || changed != 0) for (std::size_t c = 0; c < 2; ++c) out[c] = heard * out[c] + changed * (out[c] - dry[c]);
            if (alone != 0) {
                const auto part = take(region_part_, out[0], out[1]);
                const auto first = region_.hear(0, part[0]), second = region_part_ == Placement::stereo ? region_.hear(1, part[1]) : 0;
                const auto only = region_part_ == Placement::stereo ? Pair{first, second} : region_part_ == Placement::left ? Pair{first, 0}
                                : region_part_ == Placement::right ? Pair{0, first} : region_part_ == Placement::mid ? Pair{first, first} : Pair{first, -first};
                for (std::size_t c = 0; c < 2; ++c) out[c] += alone * (only[c] - out[c]);
            }
            for (std::size_t c = 0; c < 2; ++c) io[c][i] = static_cast<float>(out[c]);
            if (++entry_ == entry_frames_) publish();
        }
        std::array<std::span<const float>, 6> lanes;
        for (std::size_t c = 0; c < lanes.size(); ++c) lanes[c] = std::span<const float>(shown[c]).first(frames);
        sounds_.publish(lanes, frames);
        position_ += frames;
        if (position_ == tick_frames) {
            position_ = 0;
            if (linear_) linear_->push(entering_);
        }
    }

    void publish() noexcept {
        entry_ = 0;
        auto values = std::exchange(meters_, {});
        for (std::size_t i = 0; i < band_count; ++i) values[i] = std::min(values[i], 60.f);
        for (const auto i : {band_count, band_count + 1})
            values[i] = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, values[i])), -100., table().readings[i].maximum));
        feed_.publish(values);
    }

    DeviceState state_;
    unsigned rate_, entry_frames_{1}, entry_{};
    std::size_t latency_{};
    std::vector<double> taken_, goal_, now_; // Last delivered, aimed at, and in use.
    std::array<std::atomic<double>, parameter_count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::atomic<unsigned> solo_{};
    std::atomic<bool> difference_{}, equal_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::uint64_t seen_{};
    bool restart_{true}, settle_{true}, restless_{}, ranges_act_{true}, sudden_{};
    std::size_t position_{};

    std::array<BandSettings, band_count> settings_{};
    std::array<Filters, band_count> filters_{};
    std::array<Movement, band_count> movements_{};
    std::array<bool, band_count> moves_{};

    std::unique_ptr<LinearPhase> linear_;
    Frames entering_{}, ready_{};
    LinearPhase::Amounts amounts_{};
    std::vector<Layout> waiting_;
    std::vector<Late> late_;
    std::size_t waits_{}, lates_{};
    std::array<dsp::Delay, 2> dry_, late_key_;

    Smooth output_, heard_, changed_, alone_;
    Region region_;
    Placement region_part_{};
    const double loud_share_{1 - dsp::keep(rate_, 1)};
    double loud_in_{}, loud_out_{}, match_{1};
    std::array<float, band_count + 2> meters_{};
    ReadingFeed feed_;
    SignalFeed sounds_;
};

// --- Earlier projects ---

// Schemas 1 and 2 had one band. Schema 1 stored the first three parameters as positions (ADR-053).
constexpr std::array earlier{
    quantity("frequency", "Frequency", "Hz", 20, 20'000, .01, 1'000., "", logarithmic), quantity("resonance", "Resonance", "Q", .5, 5.5, .01, .7, ""),
    quantity("gain", "Gain", "dB", -18, 18, .01, 0., "")};
struct Renamed { std::string_view before, now; };
constexpr Renamed renamed[]{{"frequency", "b1-frequency"}, {"resonance", "b1-q"}, {"gain", "b1-gain"}};

// The band that sounded with a state of the old equalizer.
struct Earlier { double frequency, resonance, gain; int shape; };
Earlier earlier_band(const DeviceState& written) {
    const auto state = written.schema == 1 ? migrate_positions<earlier>(written) : written;
    if (state.schema != 2) throw Error(ErrorCode::missing, "Unsupported effect schema");
    const auto value = [&](std::string_view id, const ParameterValue& fallback) {
        const auto* stored = device_value(state, id);
        return plain(stored ? *stored : fallback);
    };
    return {value(earlier[0].id, earlier[0].initial), value(earlier[1].id, earlier[1].initial), value(earlier[2].id, earlier[2].initial),
            static_cast<int>(value("shape", std::int32_t{0}))};
}
// The Q of the same curve. The old bell measured it on its poles, and the old shelves had their flattest curve at .71.
double new_q(const Earlier& band, double resonance) {
    return std::clamp(band.shape == 0 ? resonance * std::pow(10., -band.gain / 40) : resonance * std::numbers::sqrt2, q_field.minimum, q_field.maximum);
}

DeviceState migrate(const DeviceState& written) {
    const auto band = earlier_band(written);
    auto state = written;
    state.schema = 3;
    state.parameters = {{"b1-on", true}, {"b1-shape", std::int32_t{band.shape}}, {"b1-frequency", band.frequency}, {"b1-gain", band.gain},
                        {"b1-q", new_q(band, band.resonance)}};
    std::ranges::sort(state.parameters, {}, &DeviceParameter::id);
    return state;
}
std::string_view migrate_parameter(const DeviceState&, std::string_view id) {
    const auto found = std::ranges::find(renamed, id, &Renamed::before);
    return found == std::end(renamed) ? id : found->now;
}
int migrate_automation(const DeviceState& written, std::string_view id, int value) {
    const auto units = migrate_position<earlier>(written, id, value);
    if (id != "resonance") return units;
    return automation_encode(q_field, new_q(earlier_band(written), automation_decode(earlier[1], units)));
}

// --- Operations ---

void store(DeviceState& state, std::string_view id, ParameterValue value) {
    const auto place = std::ranges::lower_bound(state.parameters, id, {}, &DeviceParameter::id);
    if (place != state.parameters.end() && place->id == id) place->value = std::move(value);
    else state.parameters.insert(place, {std::string(id), std::move(value)});
}
const std::array<ParameterDescriptor, field_count>& fields() {
    static const auto list = band_fields();
    return list;
}
std::span<const ParameterDescriptor> new_band() { return std::span(fields()).subspan(shape); }

DeviceState add_band(const DeviceOperationContext& context) {
    const auto& parameters = table().parameters;
    const auto values = values_of(context.state, parameters);
    for (std::size_t band = 0; band < band_count; ++band) {
        // A band that is off may still hold settings that someone wants back. Only an untouched one is free.
        bool free = true;
        for (std::size_t field = 0; field < field_count; ++field) {
            const auto at = band * field_count + field;
            free = free && values[at] == plain(parameters[at].initial);
        }
        if (!free) continue;
        auto state = context.state;
        store(state, parameters[index(band, on)].id, true);
        for (std::size_t field = shape; field < field_count; ++field)
            store(state, parameters[band * field_count + field].id, context.arguments[field - shape].value);
        return state;
    }
    throw Error(ErrorCode::limit, "All 16 bands have settings. Remove one first");
}

constexpr ParameterDescriptor numbered(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices, std::int32_t first,
                                       std::string_view help) {
    auto descriptor = choice(id, label, choices, first, help);
    descriptor.minimum = first;
    descriptor.maximum = first + static_cast<double>(choices.size() - 1);
    return descriptor;
}
DeviceState remove_band(const DeviceOperationContext& context) {
    auto state = context.state;
    const auto band = static_cast<std::size_t>(plain(context.arguments[0].value)) - 1;
    for (std::size_t field = 0; field < field_count; ++field) {
        const auto& parameter = table().parameters[band * field_count + field];
        store(state, parameter.id, parameter.initial);
    }
    return state;
}

std::vector<DeviceParameter> response(const DeviceOperationContext& context) {
    const auto values = values_of(context.state, table().parameters);
    const auto at = plain(context.arguments[0].value), rate = plain(context.arguments[3].value);
    const auto only = static_cast<std::size_t>(plain(context.arguments[1].value));
    const auto part = static_cast<Placement>(static_cast<int>(plain(context.arguments[2].value)));
    std::complex<double> sum = 1;
    double degrees = 0;
    for (std::size_t i = 0; i < band_count; ++i) {
        const auto band = band_settings(values, i);
        if (!band.on || (only ? only != i + 1 : band.placement != Placement::stereo && band.placement != part)) continue;
        const auto sections = design(band.band, rate);
        for (const auto& section : sections.view()) {
            const auto one = section.response(place(at, rate));
            sum *= std::abs(one);
            degrees += std::arg(one) * 180 / std::numbers::pi;
        }
    }
    const auto level = only ? 0. : values[output];
    const bool straight = values[phase] != 0;
    return {{"gain", std::clamp(dsp::decibels(std::max(1e-15, std::abs(sum))) + level, -300., 1000.)},
            {"phase", straight ? 0. : std::remainder(degrees, 360.)}};
}

std::span<const DeviceOperation> operations() {
    static const std::array removed{numbered("band", "Band", table().bands, 1, "The band to reset.")};
    static const std::array asked{
        quantity("frequency", "Frequency", "Hz", 1, 96'000, .01, 1'000., "Where to read the curve.", logarithmic),
        numbered("band", "Band", table().bands_or_all, 0, "One band, or all that are on together with the output level."),
        choice("part", "Part", placements, 0, "For all bands: the stereo ones count, and those placed on this part."),
        quantity("rate", "Sample Rate", "Hz", 8'000, 384'000, 1, 48'000., "The rate that the project plays at.")};
    static constexpr std::array answered{
        quantity("gain", "Gain", "dB", -300, 1000, 0, 0., "Gain at the frequency while no range moves."),
        quantity("phase", "Phase", "deg", -180, 180, 0, 0., "Phase shift at the frequency. 0 in Linear, whose latency KJ compensates.")};
    static const std::array list{
        DeviceOperation{"add-band", "Add Band", "Switches on the first unused band with these settings.", DeviceOperationKind::mutation, new_band(), {},
                        "One of the 16 bands still has its default settings.", false, add_band, nullptr},
        DeviceOperation{"remove-band", "Remove Band", "Switches a band off and resets its settings.", DeviceOperationKind::mutation, removed, {}, {}, false, remove_band, nullptr},
        DeviceOperation{"response", "Response", "Returns the gain and phase of the equalizer at a frequency.", DeviceOperationKind::query, asked, answered, {}, false,
                        nullptr, response}};
    return list;
}
} // namespace

InstrumentProvider equalizer() {
    InstrumentProvider provider{};
    provider.id = "kj.eq";
    provider.name = "EQ";
    provider.schema = 3;
    provider.parameters = table().parameters;
    provider.migrate = migrate;
    provider.migrate_automation = migrate_automation;
    provider.migrate_parameter = migrate_parameter;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Equalizer>(state, setup); };
    provider.operations = operations();
    provider.key_input = provider.in_place_changes = provider.timed_parameters = true;
    provider.listening = listening();
    provider.readings = table().readings;
    provider.signals = signal_list;
    return provider;
}
} // namespace kj::native
