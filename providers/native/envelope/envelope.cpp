#include <kj/native/envelope.hpp>

#include "../dsp/dynamics.hpp"
#include "../dsp/moving_filter.hpp"
#include "../mix/scales.hpp"
#include "shape.hpp"

#include <array>
#include <atomic>
#include <limits>
#include <memory>
#include <utility>

// MIX-009 (#209). Notes, a level, hits or the tempo start one envelope, which moves the volume and a filter:
//   output = gain(envelope) * filter(cutoff(envelope), delay(input))
namespace kj::native {
namespace {
using namespace envelope_detail;

enum Id : std::size_t {
    trigger, note_low, note_high, velocity, retrigger, threshold, sensitivity, key_low_cut, key_high_cut, hold_off, lookahead, rate, gate,
    shape, play, attack, hold, decay, sustain, release, attack_curve, decay_curve, release_curve, length, length_sync, loop,
    volume, filter, cutoff, resonance, filter_amount, count
};
enum class Trigger { notes, level, hits, tempo };
enum class Filter { off, low_12, low_24, band_12, high_12 };

constexpr ParameterChoice triggers[]{{0, "Notes"}, {1, "Level"}, {2, "Hits"}, {3, "Tempo"}};
constexpr ParameterChoice retriggers[]{{0, "Restart"}, {1, "Legato"}};
constexpr ParameterChoice lookaheads[]{{0, "Off"}, {1, "1 ms"}, {2, "2 ms"}, {3, "5 ms"}};
constexpr double lookahead_ms[]{0, 1, 2, 5};
constexpr ParameterChoice rates[]{{0, "1/32"}, {1, "1/16 T"}, {2, "1/16"}, {3, "1/8 T"}, {4, "1/16 D"}, {5, "1/8"}, {6, "1/4 T"}, {7, "1/8 D"},
    {8, "1/4"}, {9, "1/2 T"}, {10, "1/4 D"}, {11, "1/2"}, {12, "1/2 D"}, {13, "1/1"}};
constexpr std::int64_t rate_ticks[]{120, 160, 240, 320, 360, 480, 640, 720, 960, 1280, 1440, 1920, 2880, 3840, 7680, 15'360};
constexpr ParameterChoice lengths[]{{0, "Off"}, {1, "1/32"}, {2, "1/16 T"}, {3, "1/16"}, {4, "1/8 T"}, {5, "1/16 D"}, {6, "1/8"}, {7, "1/4 T"},
    {8, "1/8 D"}, {9, "1/4"}, {10, "1/2 T"}, {11, "1/4 D"}, {12, "1/2"}, {13, "1/2 D"}, {14, "1/1"}, {15, "2/1"}, {16, "4/1"}};
static_assert(std::size(rate_ticks) == std::size(lengths) - 1);
constexpr ParameterChoice shapes[]{{0, "ADSR"}, {1, "Drawn"}};
constexpr ParameterChoice plays[]{{0, "Sustain"}, {1, "One Shot"}};
constexpr ParameterChoice filters[]{{0, "Off"}, {1, "Low 12"}, {2, "Low 24"}, {3, "Band 12"}, {4, "High 12"}};

constexpr std::int32_t zero[]{0}, one[]{1}, two[]{2}, three[]{3}, keyed[]{1, 2}, filtering[]{1, 2, 3, 4};
constexpr ParameterCondition by_notes[]{{"trigger", zero}}, by_key[]{{"trigger", keyed}}, by_hits[]{{"trigger", two}}, by_tempo[]{{"trigger", three}},
    as_adsr[]{{"shape", zero}}, as_drawn[]{{"shape", one}}, in_time[]{{"shape", one}, {"length-sync", zero}}, with_filter[]{{"filter", filtering}};
constexpr ParameterConstraint below_high[]{{ParameterRelation::less_or_equal, "note-high"}};

constexpr double lowest_cut = 10, highest_cut = 30'000;
constexpr auto logarithmic = ParameterScale::logarithmic, quadratic = ParameterScale::quadratic;

constexpr ParameterDescriptor placed(ParameterDescriptor descriptor, std::string_view group, std::span<const ParameterCondition> conditions = {}) {
    descriptor.group = group;
    descriptor.active_when = conditions;
    return descriptor;
}
constexpr ParameterDescriptor fixed(ParameterDescriptor descriptor, std::string_view help) {
    descriptor.description = help;
    descriptor.automatable = false;
    return descriptor;
}
constexpr ParameterDescriptor choice(std::string_view id, std::string_view label, std::span<const ParameterChoice> choices, std::int32_t initial,
                                     std::string_view help) {
    return fixed({id, label, "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1, initial, choices}, help);
}
constexpr ParameterDescriptor note(std::string_view id, std::string_view label, std::int32_t initial, std::string_view help) {
    return fixed({id, label, "note", ParameterKind::integer, 0, 127, 1, initial}, help);
}

constexpr auto parameters = [] {
    std::array<ParameterDescriptor, count> list{};
    constexpr std::string_view start = "Trigger", stages = "Envelope", targets = "Targets";
    list[trigger] = placed(choice("trigger", "Trigger", triggers, 0,
        "What starts the envelope. Level and Hits listen to the sidechain, or to the input without one."), start);
    list[note_low] = placed(note("note-low", "Lowest Note", 0, "Notes below this one do not count."), start, by_notes);
    list[note_low].constraints = below_high;
    list[note_high] = placed(note("note-high", "Highest Note", 127, "Notes above this one do not count."), start, by_notes);
    list[velocity] = placed(quantity("velocity", "Velocity", "%", 0, 100, .1, 0., "How much soft notes shrink the envelope."), start, by_notes);
    list[retrigger] = placed(choice("retrigger", "Retrigger", retriggers, 0,
        "Restart starts the envelope with every note. Legato ignores a note while another is held."), start, by_notes);
    list[threshold] = placed(quantity("threshold", "Threshold", "dBFS", -60, 0, .01, -30., "Level that starts the envelope. Quieter hits do not count."), start, by_key);
    list[sensitivity] = placed(quantity("sensitivity", "Sensitivity", "%", 0, 100, .1, 50., "Higher values also catch hits that stand out less."), start, by_hits);
    list[key_low_cut] = placed(quantity("key-low-cut", "Key Low Cut", "Hz", lowest_cut, 2000, .01, lowest_cut,
        "Removes low frequencies from what the trigger hears, 12 dB per octave. Off at 10 Hz.", logarithmic), start, by_key);
    list[key_high_cut] = placed(quantity("key-high-cut", "Key High Cut", "Hz", 200, highest_cut, .01, highest_cut,
        "Removes high frequencies from what the trigger hears, 12 dB per octave. Off at 30 kHz.", logarithmic), start, by_key);
    list[hold_off] = placed(quantity("hold-off", "Hold-off", "ms", 0, 1000, .1, 50., "Shortest time between two triggers.", quadratic), start, by_key);
    list[lookahead] = placed(choice("lookahead", "Look-ahead", lookaheads, 0,
        "Starts this much before the hit. KJ compensates the delay."), start, by_key);
    list[lookahead].restarts = true;
    list[rate] = placed(choice("rate", "Rate", rates, 8, "Note value between two triggers, counted from the start of the project."), start, by_tempo);
    list[gate] = placed(quantity("gate", "Gate", "%", 1, 100, .1, 50., "Part of each interval that holds the envelope."), start, by_tempo);

    list[shape] = placed(choice("shape", "Shape", shapes, 0, "ADSR follows its knobs. Drawn follows the points of the drawn line."), stages);
    list[play] = placed(choice("play", "Play", plays, 0,
        "Sustain holds until the trigger ends. One Shot runs to its end, as Hits always do."), stages, as_adsr);
    list[attack] = placed(quantity("attack", "Attack", "ms", 0, 5000, .01, 5., "Time to the top, from the present value.", quadratic), stages, as_adsr);
    list[hold] = placed(quantity("hold", "Hold", "ms", 0, 5000, .01, 0., "Time at the top.", quadratic), stages, as_adsr);
    list[decay] = placed(quantity("decay", "Decay", "ms", 0, 10'000, .01, 200., "Time from the top to the sustain level.", quadratic), stages, as_adsr);
    list[sustain] = placed(quantity("sustain", "Sustain", "%", 0, 100, .1, 50., "Level while the trigger holds."), stages, as_adsr);
    list[release] = placed(quantity("release", "Release", "ms", 0, 10'000, .01, 150., "Time to rest after the trigger ends.", quadratic), stages, as_adsr);
    list[attack_curve] = placed(quantity("attack-curve", "Attack Curve", "", -100, 100, .1, -50., "Negative starts fast, positive starts slowly."), stages, as_adsr);
    list[decay_curve] = placed(quantity("decay-curve", "Decay Curve", "", -100, 100, .1, -50., "Negative starts fast, positive starts slowly."), stages, as_adsr);
    list[release_curve] = placed(quantity("release-curve", "Release Curve", "", -100, 100, .1, -50., "Negative starts fast, positive starts slowly."), stages, as_adsr);
    list[length] = placed(quantity("length", "Length", "ms", 10, 10'000, .1, 500., "Time that the drawn line takes.", logarithmic), stages, in_time);
    list[length_sync] = placed(choice("length-sync", "Length Sync", lengths, 0, "Length of the drawn line as a note value that follows the tempo."), stages, as_drawn);
    list[loop] = placed(fixed({"loop", "Loop", "", ParameterKind::boolean, 0, 1, 1, false}, "Repeats the drawn line while the trigger holds."), stages, as_drawn);

    list[volume] = placed(quantity("volume", "Volume", "%", -100, 100, .1, 100.,
        "Positive opens the volume with the envelope, negative ducks it. 0 leaves it alone."), targets);
    list[filter] = placed(choice("filter", "Filter", filters, 0, "Filter that the envelope moves."), targets);
    list[cutoff] = placed(quantity("cutoff", "Cutoff", "Hz", 20, 20'000, .01, 1000., "Filter frequency with the envelope at rest.", logarithmic), targets, with_filter);
    list[resonance] = placed(quantity("resonance", "Resonance", "Q", .5, 10, .01, .7, "Sharpness around the cutoff.", logarithmic), targets, with_filter);
    list[filter_amount] = placed(quantity("filter-amount", "Filter Amount", "st", -96, 96, .01, 48., "How far the top of the envelope moves the cutoff."), targets, with_filter);
    return list;
}();

enum Reading : std::size_t { read_envelope, read_key, read_trigger, read_count };
constexpr ReadingDescriptor readings[]{
    {"envelope", "Envelope", "%", 0, 100, "Value of the envelope."},
    {"key", "Key", "dBFS", -100, 20, "Level that the trigger hears, while it is Level or Hits."},
    {"trigger", "Trigger", "", 0, 1, "1 when the envelope started."}};
static_assert(std::size(readings) == read_count);

constexpr ParameterChoice listen_choices[]{{0, "Output"}, {1, "Key"}};
constexpr std::array listening{choice("listen", "Listen", listen_choices, 0, "Hear the result, or what the trigger hears after its filters.")};

double number(const ParameterValue& value) { return std::visit([](auto item) { return static_cast<double>(item); }, value); }
double stored(const DeviceState& state, std::size_t id) {
    const auto* value = device_value(state, parameters[id].id);
    return number(value ? *value : parameters[id].initial);
}

// Everything but the length of a drawn shape that follows the tempo.
Settings settings_from(const auto& value, double frames_per_ms) {
    Settings next;
    next.drawn = value(shape) != 0;
    next.one_shot = value(play) != 0 || static_cast<int>(value(trigger)) == static_cast<int>(Trigger::hits);
    next.loop = value(loop) != 0;
    next.attack = value(attack) * frames_per_ms;
    next.hold = value(hold) * frames_per_ms;
    next.decay = value(decay) * frames_per_ms;
    next.sustain = value(sustain) / 100;
    next.release = value(release) * frames_per_ms;
    next.attack_curve = value(attack_curve);
    next.decay_curve = value(decay_curve);
    next.release_curve = value(release_curve);
    next.length = value(length) * frames_per_ms;
    return next;
}

class Envelope final : public RetainedProcessor {
public:
    Envelope(const DeviceState& initial, ProcessorSetup setup) : state_(initial), rate_(setup.rate), points_(decode_points(initial.opaque)) {
        for (std::size_t i = 0; i < count; ++i) wanted_[i] = stored(state_, i);
        player_.points = points_;
    }

    ProcessorTiming activate() override {
        ahead_ = static_cast<std::size_t>(std::lround(lookahead_ms[static_cast<std::size_t>(wanted_[lookahead])] * rate_ / 1000));
        for (auto& line : input_) line.allocate(ahead_);
        timed_.allocate(ahead_);
        // Half a wave of 20 Hz, so that a low tone does not end between its crests.
        window_frames_ = rate_ / 40 + 1;
        window_.allocate(window_frames_);
        entry_frames_ = std::max(1u, rate_ / 100);
        clear();
        return {static_cast<unsigned>(ahead_), 0};
    }
    void reset() noexcept override { settle_ = true; }
    void clear() override {
        for (auto& line : input_) line.clear();
        for (auto& channel : cuts_) { channel.low.clear(); channel.high.clear(); }
        for (auto& stage : memory_) stage = {};
        meters_ = {};
        entry_ = 0;
        settle_ = true;
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }
    const ReadingFeed* readings() const noexcept override { return feed_.get(); }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto x = number(value);
        if (id == listening[0].id) {
            if (!(x >= 0 && x <= 1)) return false;
            listen_ = x != 0;
            return true;
        }
        const auto found = std::ranges::find(parameters, id, &ParameterDescriptor::id);
        if (found == parameters.end() || found->restarts || !(x >= found->minimum && x <= found->maximum)) return false;
        wanted_[static_cast<std::size_t>(found - parameters.begin())].store(x, std::memory_order_relaxed);
        changes_.fetch_add(1, std::memory_order_release);
        return true;
    }

    void process(ProcessorContext context, std::span<const ProcessorEvent> events, std::span<float> left, std::span<float> right) noexcept override {
        if (const auto changes = changes_.load(std::memory_order_acquire); changes != seen_ || settle_) {
            seen_ = changes;
            for (std::size_t i = 0; i < count; ++i)
                if (const auto value = wanted_[i].load(std::memory_order_relaxed); value != taken_[i] || settle_) goal_[i] = taken_[i] = value;
        }
        clock_ = context.clock;
        milli_bpm_ = context.milli_bpm;
        frame_ = context.frame;
        auto point = context.parameters.begin();
        const auto take_points = [&](std::size_t done) {
            for (; point != context.parameters.end() && point->offset <= done; ++point) goal_[point->index] = point->value;
        };
        take_points(0);
        const bool fresh = settle_;
        if (settle_) start();
        auto event = events.begin();
        if (context.history) {
            const auto past = std::ranges::find(events, std::uint64_t{0}, &ProcessorEvent::age);
            replay_notes({event, past}, fresh);
            event = past;
        }
        // Position zero repeats until a delayed signal arrives, so the grid is found again when the frame jumps.
        if (mode_ == Trigger::tempo && (fresh || frame_ != expected_)) replay_tempo(fresh);
        expected_ = context.frame + left.size();

        const bool external = !context.key_left.empty();
        for (std::size_t i = 0; i < left.size(); ++i, ++frame_) {
            take_points(i);
            if (ticks_ == tick_frames) {
                ticks_ = 0;
                update(false);
            }
            ++ticks_;
            for (; event != events.end() && event->offset <= i; ++event) play_note(*event);
            // One broken sample must not silence the track for good.
            const auto clean = [](float x) { return std::isfinite(x) ? x : 0.f; };
            const std::array<float, 2> in{clean(left[i]), clean(right[i])};
            const auto key = external ? std::array{clean(context.key_left[i]), clean(context.key_right[i])} : in;
            std::array<double, 2> ear{key[0], key[1]};
            if (mode_ == Trigger::level || mode_ == Trigger::hits || key_share_.value > 0) hear(ear);
            if (mode_ == Trigger::tempo) follow_grid();

            player_.settings.sustain = sustain_.next();
            const auto now = envelope();
            player_.advance(1);
            if (glide_left_) --glide_left_;
            // The sound waits for the look-ahead. Notes and the grid are known in advance and wait with it.
            const auto late = timed_.push(static_cast<float>(now));
            const auto e = ahead_ && (mode_ == Trigger::notes || mode_ == Trigger::tempo) ? static_cast<double>(late) : now;
            heard_ = e;
            const auto depth = depth_.next();
            const auto gain = depth >= 0 ? 1 - depth * (1 - e) : 1 + depth * e;
            const std::array<double, 2> dry{input_[0].push(in[0]), input_[1].push(in[1])};
            auto out = dry;
            if (wet_.value > 0 || wet_.step > 0) out = filtered(dry);
            const auto share = key_share_.next();
            for (std::size_t c = 0; c < 2; ++c) {
                out[c] *= gain;
                if (share > 0) out[c] += share * (ear[c] - out[c]);
            }
            left[i] = static_cast<float>(out[0]);
            right[i] = static_cast<float>(out[1]);
            meters_[read_envelope] = std::max(meters_[read_envelope], static_cast<float>(100 * e));
            if (++entry_ == entry_frames_) publish();
        }
    }

private:
    static constexpr std::size_t tick_frames = 16;
    static constexpr std::uint64_t never = std::numeric_limits<std::uint64_t>::max();
    using Smooth = dsp::Smooth<tick_frames>;
    struct Cuts { dsp::PassFilter low, high; };

    void start() noexcept {
        settle_ = false;
        ticks_ = 0;
        player_.clear();
        glide_left_ = 0;
        window_.clear();
        fast_ = slow_ = 0;
        body_ = {};
        open_ = false;
        armed_ = true;
        since_ = never / 2;
        next_on_ = next_off_ = never;
        held_notes_ = {};
        mode_ = static_cast<Trigger>(static_cast<int>(goal_[trigger]));
        update(true);
        timed_.clear(static_cast<float>(player_.value()));
    }

    // Sixteen frames of settings. `now` skips every transition.
    void update(bool now) noexcept {
        for (auto& channel : cuts_) { channel.low.rest(); channel.high.rest(); }
        for (auto& stage : memory_) stage.rest();
        for (auto* value : {&fast_, &slow_, &body_[0], &body_[1]}) if (std::abs(*value) < 1e-30) *value = 0;
        // Knobs and lanes arrive within about 5 ms, switches and choices at once.
        const auto share = 1 - dsp::keep(static_cast<double>(rate_) / tick_frames, .0015);
        const auto before = now_;
        for (std::size_t i = 0; i < count; ++i)
            now_[i] = now || parameters[i].kind != ParameterKind::continuous || std::abs(goal_[i] - now_[i]) < 1e-6 * (parameters[i].maximum - parameters[i].minimum)
                ? goal_[i] : now_[i] + (goal_[i] - now_[i]) * share;
        const auto changed = [&](Id id) { return now || now_[id] != before[id]; };

        const auto present = envelope();
        const auto drawn = player_.settings.drawn;
        const auto span = player_.settings.length;
        player_.settings = settings_from([&](Id id) { return now_[id]; }, rate_ / 1000.);
        sustain_.aim(player_.settings.sustain, now);
        player_.settings.sustain = sustain_.value;
        if (now_[length_sync] != 0) player_.settings.length = changed(length_sync) || changed(shape) ? synced_length() : span;
        if (!now && drawn != player_.settings.drawn) {
            player_.clear();
            glide(present);
        }
        if (const auto next = static_cast<Trigger>(static_cast<int>(now_[trigger])); next != mode_) {
            mode_ = next;
            player_.release(present);
            open_ = false;
            if (mode_ == Trigger::tempo) find_grid();
        } else if (mode_ == Trigger::tempo && !now && (changed(rate) || changed(gate))) find_grid();
        if (changed(note_low) || changed(note_high)) count_notes();

        low_cut_ = now_[key_low_cut] > lowest_cut;
        high_cut_ = now_[key_high_cut] < highest_cut;
        for (auto& channel : cuts_) {
            if (low_cut_) channel.low.tune(rate_, now_[key_low_cut]);
            if (high_cut_) channel.high.tune(rate_, now_[key_high_cut]);
        }
        limit_ = dsp::amplitude(now_[threshold]);
        contrast_ = dsp::amplitude(15 - .12 * now_[sensitivity]);
        pause_ = static_cast<std::uint64_t>(std::lround(now_[hold_off] * rate_ / 1000));

        depth_.aim(now_[volume] / 100, now);
        const auto fade = [&](Smooth& item, double goal) {
            const auto most = tick_frames / (.005 * rate_);
            item.aim(now ? goal : item.value + std::clamp(goal - item.value, -most, most), now);
        };
        fade(key_share_, listen_.load(std::memory_order_relaxed) ? 1 : 0);
        // Another response fades in after the old one is gone.
        const auto wanted = static_cast<Filter>(static_cast<int>(now_[filter]));
        if (now || wet_.value <= 0) {
            if (response_ != wanted) for (auto& stage : memory_) stage = {};
            response_ = wanted;
        }
        fade(wet_, response_ == wanted && wanted != Filter::off ? 1 : 0);
        tune(now || (wet_.value <= 0 && wet_.step <= 0));
    }

    void tune(bool now) noexcept {
        const auto frequency = std::clamp(now_[cutoff] * std::exp2(now_[filter_amount] * heard_ / 12), 20., .45 * rate_);
        const auto g = std::tan(std::numbers::pi * frequency / rate_);
        // Two sections of a Butterworth response, the second with the resonance.
        const bool steep = response_ == Filter::low_24;
        const std::array damping{steep ? 1.8477590650225735 : 1 / now_[resonance], .7653668647301796 / (now_[resonance] * std::numbers::sqrt2)};
        g_.aim(g, now);
        for (std::size_t i = 0; i < 2; ++i) k_[i].aim(damping[i], now);
    }
    std::array<double, 2> filtered(std::array<double, 2> in) noexcept {
        const auto share = wet_.next(), g = g_.next();
        const std::array k{k_[0].next(), k_[1].next()};
        const std::size_t sections = response_ == Filter::low_24 ? 2 : 1;
        auto out = in;
        for (std::size_t s = 0; s < sections; ++s) {
            const auto a1 = 1 / (1 + g * (g + k[s])), a2 = g * a1, a3 = g * a2;
            for (std::size_t c = 0; c < 2; ++c) {
                const auto [band, low] = dsp::step(memory_[2 * s + c], out[c], a1, a2, a3);
                out[c] = response_ == Filter::band_12 ? k[s] * band : response_ == Filter::high_12 ? out[c] - k[s] * band - low : low;
            }
        }
        for (std::size_t c = 0; c < 2; ++c) out[c] = in[c] + share * (out[c] - in[c]);
        return out;
    }

    // The value with what is left of a jump, which fades in 3 ms.
    double envelope() const noexcept {
        const auto value = player_.value();
        return glide_left_ ? std::clamp(value + glide_ * static_cast<double>(glide_left_) / glide_frames_, 0., 1.) : value;
    }
    void glide(double from) noexcept {
        glide_ = from - player_.value();
        glide_left_ = std::abs(glide_) > 1e-9 ? glide_frames_ : 0;
    }

    void fire(double level, bool held) noexcept {
        const auto present = envelope();
        if (now_[length_sync] != 0) player_.settings.length = synced_length();
        player_.trigger(level, present, held);
        glide_left_ = 0;
        if (player_.settings.drawn) glide(present);
        since_ = 0;
        meters_[read_trigger] = 1;
    }
    void let_go() noexcept {
        const auto present = envelope();
        const auto before = player_.stage();
        player_.release(present);
        if (player_.stage() != before) glide_left_ = 0;
    }

    double synced_length() const noexcept {
        const auto ticks = rate_ticks[static_cast<std::size_t>(std::max(1., now_[length_sync])) - 1];
        if (clock_) {
            const auto from = clock_->tick(frame_).value;
            const auto end = clock_->frame({from + ticks}), begin = clock_->frame({from});
            if (end > begin) return static_cast<double>(end - begin);
        }
        return milli_bpm_ ? rate_ * 60'000. * static_cast<double>(ticks) / (960. * milli_bpm_) : rate_ / 2.;
    }

    bool counts(unsigned pitch) const noexcept { return pitch >= now_[note_low] && pitch <= now_[note_high]; }
    void count_notes() noexcept {
        sounding_ = 0;
        for (unsigned pitch = 0; pitch < held_notes_.size(); ++pitch) if (counts(pitch)) sounding_ += held_notes_[pitch];
        if (mode_ == Trigger::notes && !sounding_ && player_.held()) let_go();
    }
    void play_note(const ProcessorEvent& event) noexcept {
        if (event.kind != ProcessorEventKind::note || event.pitch >= held_notes_.size()) return;
        auto& held = held_notes_[event.pitch];
        if (event.on) {
            ++held;
            if (!counts(event.pitch)) return;
            const bool first = sounding_++ == 0;
            if (mode_ == Trigger::notes && (first || now_[retrigger] == 0))
                fire(1 - now_[velocity] / 100 * (1 - std::min(event.velocity, 127u) / 127.), true);
        } else if (held) {
            --held;
            if (counts(event.pitch) && --sounding_ == 0 && mode_ == Trigger::notes) let_go();
        }
    }
    // Plays the recent notes without sound, so the envelope is where it would be had playback come this way.
    void replay_notes(std::span<const ProcessorEvent> past, bool fresh) noexcept {
        const auto present = envelope();
        held_notes_ = {};
        sounding_ = 0;
        const bool heard = mode_ == Trigger::notes;
        if (heard) {
            player_.clear();
            glide_left_ = 0;
        }
        for (std::size_t i = 0; i < past.size(); ++i) {
            play_note(past[i]);
            glide_left_ = 0;
            if (heard) player_.advance(static_cast<double>(past[i].age - (i + 1 < past.size() ? past[i + 1].age : 0)));
        }
        if (heard) finish_replay(present, fresh);
    }
    void finish_replay(double present, bool fresh) noexcept {
        meters_[read_trigger] = 0;
        if (fresh) {
            glide_left_ = 0;
            heard_ = player_.value();
            timed_.clear(static_cast<float>(heard_));
            tune(true);
        } else glide(present);
    }

    struct Interval { std::uint64_t on, off, next; };
    Interval interval(std::int64_t step) const noexcept {
        const auto ticks = rate_ticks[static_cast<std::size_t>(now_[rate])];
        const auto close = std::llround(static_cast<double>(ticks) * now_[gate] / 100);
        return {clock_->frame({step * ticks}), clock_->frame({step * ticks + close}), clock_->frame({(step + 1) * ticks})};
    }
    std::int64_t grid_step() const noexcept {
        const auto step = clock_->tick(frame_).value / rate_ticks[static_cast<std::size_t>(now_[rate])];
        // The frame of a tick is rounded, and the tick of that frame may lie just before it.
        const auto [on, off, next] = interval(step);
        return next > on && next <= frame_ ? step + 1 : step;
    }
    void find_grid() noexcept {
        next_on_ = next_off_ = never;
        if (!clock_) return;
        const auto [on, off, next] = interval(grid_step());
        if (on == frame_) next_on_ = on;
        else if (next > frame_) next_on_ = next; // At the end of the timeline the clock stops.
        // A full gate joins the next interval.
        if (off < next && off >= frame_) next_off_ = off;
        else if (off < frame_ && player_.held()) let_go();
    }
    void follow_grid() noexcept {
        if (frame_ == next_off_) {
            let_go();
            next_off_ = never;
        }
        if (frame_ == next_on_) {
            fire(1, true);
            const auto [on, off, next] = interval(grid_step());
            next_on_ = next > frame_ ? next : never;
            next_off_ = off < next ? off : never;
        }
    }
    void replay_tempo(bool fresh) noexcept {
        const auto present = envelope();
        player_.clear();
        glide_left_ = 0;
        if (clock_) {
            const auto step = grid_step();
            auto at = interval(std::max<std::int64_t>(0, step - 16)).on;
            const auto run_to = [&](std::uint64_t frame) {
                if (frame > at) player_.advance(static_cast<double>(frame - at));
                at = std::max(at, frame);
            };
            for (auto past = std::max<std::int64_t>(0, step - 16); past <= step; ++past) {
                const auto [on, off, next] = interval(past);
                if (on >= frame_) break;
                run_to(on);
                fire(1, true);
                glide_left_ = 0;
                if (off < next && off < frame_) {
                    run_to(off);
                    let_go();
                }
            }
            run_to(frame_);
        }
        finish_replay(present, fresh);
        find_grid();
    }

    // Filters what the trigger hears, and starts or ends the envelope with it.
    void hear(std::array<double, 2>& ear) noexcept {
        for (std::size_t c = 0; c < 2; ++c) {
            if (low_cut_) ear[c] = cuts_[c].low.high(ear[c]);
            if (high_cut_) ear[c] = cuts_[c].high.low(ear[c]);
        }
        const auto level = std::max(std::abs(ear[0]), std::abs(ear[1]));
        meters_[read_key] = std::max(meters_[read_key], static_cast<float>(level));
        const auto crest = static_cast<double>(window_.push(static_cast<float>(level), window_frames_));
        // The body of a kick or a bass hides the next hit, so what lies below 300 Hz counts less.
        double edge = 0;
        for (std::size_t c = 0; c < 2; ++c) {
            body_[c] += (ear[c] - body_[c]) * body_share_;
            edge = std::max(edge, std::abs(ear[c] - body_[c]));
        }
        fast_ = std::max(edge, fast_ * fast_keep_);
        ++since_;
        if (mode_ == Trigger::level) {
            if (!open_ && level >= limit_ && since_ >= pause_) {
                open_ = true;
                fire(1, true);
            } else if (open_ && crest < limit_ * .7079) {
                open_ = false;
                let_go();
            }
        } else if (mode_ == Trigger::hits) {
            // A hit rises above the recent average, whatever the loudness is.
            if (armed_ && level >= limit_ && fast_ > slow_ * contrast_ && since_ >= pause_) {
                armed_ = false;
                fire(1, false);
            } else if (!armed_ && fast_ < slow_ * std::sqrt(contrast_)) armed_ = true;
        }
        slow_ += (fast_ - slow_) * (fast_ > slow_ ? rise_ : fall_);
    }

    void publish() noexcept {
        entry_ = 0;
        auto values = std::exchange(meters_, {});
        values[read_key] = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, values[read_key])), -100., 20.));
        feed_->publish(values);
    }

    DeviceState state_;
    unsigned rate_, entry_frames_{1}, entry_{};
    Points points_;
    Player player_;
    std::size_t ahead_{}, window_frames_{1}, ticks_{};
    std::array<dsp::Delay, 2> input_;
    dsp::Delay timed_;
    std::unique_ptr<ReadingFeed> feed_{std::make_unique<ReadingFeed>()};
    std::array<float, read_count> meters_{};

    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::atomic<bool> listen_{};
    static_assert(std::atomic<double>::is_always_lock_free);
    std::uint64_t seen_{};
    std::array<double, count> taken_{}, goal_{}, now_{}; // Last delivered, aimed at, and in use.
    bool settle_{true};

    Trigger mode_{};
    const MusicalClock* clock_{}; // Only during process().
    unsigned milli_bpm_{};
    std::uint64_t frame_{}, expected_{}, next_on_{never}, next_off_{never};

    const unsigned glide_frames_{std::max(1u, rate_ * 3 / 1000)};
    unsigned glide_left_{};
    double glide_{}, heard_{};

    std::array<unsigned, 128> held_notes_{};
    unsigned sounding_{};

    std::array<Cuts, 2> cuts_{};
    bool low_cut_{}, high_cut_{}, open_{}, armed_{true};
    dsp::SlidingMaximum window_;
    double limit_{}, contrast_{}, fast_{}, slow_{};
    std::uint64_t pause_{}, since_{never / 2};
    const double fast_keep_{dsp::keep(rate_, .012)}, rise_{1 - dsp::keep(rate_, .02)}, fall_{1 - dsp::keep(rate_, .01)},
        body_share_{1 - std::exp(-2 * std::numbers::pi * 300 / rate_)};
    std::array<double, 2> body_{};

    Smooth sustain_, depth_, key_share_, wet_, g_;
    std::array<Smooth, 2> k_{};
    Filter response_{};
    std::array<dsp::Memory, 4> memory_{};
};

constexpr std::array curve_arguments{
    quantity("time", "Time", "ms", 0, 60'000, .01, 0., "Time after the trigger."),
    quantity("held", "Held", "ms", 0, 60'000, .01, 60'000., "How long the trigger holds."),
    quantity("bpm", "Tempo", "BPM", 20, 999, .001, 120., "Tempo for a drawn length that follows it.")};
constexpr std::array curve_results{quantity("value", "Value", "%", 0, 100, 0, 0., "Value of an envelope that started from rest.")};
std::vector<DeviceParameter> envelope_curve(const DeviceOperationContext& context) {
    constexpr double per_ms = 48;
    const auto points = decode_points(context.state.opaque);
    const auto argument = [&](std::size_t i) { return number(context.arguments[i].value); };
    Player player(settings_from([&](Id id) { return stored(context.state, id); }, per_ms), points);
    if (const auto sync = static_cast<std::size_t>(stored(context.state, length_sync)); sync && player.settings.drawn)
        player.settings.length = per_ms * 60'000 * static_cast<double>(rate_ticks[sync - 1]) / (960 * argument(2));
    const auto time = argument(0), held = argument(1);
    const bool hit = static_cast<int>(stored(context.state, trigger)) == static_cast<int>(Trigger::hits);
    player.trigger(1, player.value(), !hit);
    player.advance(std::min(time, held) * per_ms);
    if (time >= held) {
        player.release(player.value());
        player.advance((time - held) * per_ms);
    }
    return {{"value", std::clamp(100 * player.value(), 0., 100.)}};
}

constexpr ParameterChoice starters[]{{0, "Pump"}, {1, "Pluck"}, {2, "Swell"}, {3, "Stutter"}, {4, "Line"}};
constexpr ParameterDescriptor whole(std::string_view id, std::string_view label, double minimum, double maximum, std::string_view help) {
    return fixed({id, label, "", ParameterKind::integer, minimum, maximum, 1, static_cast<std::int32_t>(minimum > 0 ? minimum : 0)}, help);
}
constexpr auto point_index = whole("index", "Point", 0, max_points - 1, "Position of the point in the line, from 0.");
constexpr auto point_time = quantity("time", "Time", "%", 0, 100, .01, 50., "Place within the length.");
constexpr auto point_value = quantity("value", "Value", "%", 0, 100, .01, 50., "Height of the line.");
constexpr auto point_curve = whole("curve", "Curve", -100, 100, "Shape towards the next point. Negative starts fast, positive starts slowly.");
constexpr std::array load_arguments{choice("shape", "Shape", starters, 0, "Line to start from.")};
constexpr std::array add_arguments{point_time, point_value, point_curve};
constexpr std::array move_arguments{point_index, point_time, point_value, point_curve};
constexpr std::array remove_arguments{point_index};
constexpr std::array read_arguments{whole("first", "First Point", 0, max_points - 1, "First point to read.")};
constexpr std::size_t page = 5;
constexpr auto read_results = [] {
    constexpr std::array<std::array<std::string_view, 3>, page> names{{{"time0", "value0", "curve0"}, {"time1", "value1", "curve1"},
        {"time2", "value2", "curve2"}, {"time3", "value3", "curve3"}, {"time4", "value4", "curve4"}}};
    std::array<ParameterDescriptor, 1 + 3 * page> list{};
    list[0] = whole("points", "Points", 2, max_points, "Points in the line. The page repeats the last one after the end.");
    for (std::size_t i = 0; i < page; ++i)
        for (std::size_t part = 0; part < 3; ++part) {
            auto& item = list[1 + 3 * i + part] = part == 0 ? point_time : part == 1 ? point_value : point_curve;
            item.id = names[i][part];
        }
    return list;
}();

int hundredths(const DeviceParameter& argument) { return static_cast<int>(std::lround(number(argument.value) * 100)); }
DeviceState with_points(const DeviceOperationContext& context, const Points& points) {
    auto next = context.state;
    next.opaque = encode_points(points);
    return next;
}
std::size_t index_of(const DeviceOperationContext& context, const Points& points) {
    const auto index = static_cast<std::size_t>(std::get<std::int32_t>(context.arguments[0].value));
    if (index >= points.size()) throw Error(ErrorCode::invalid, "The line has no such point");
    return index;
}
DeviceState load_shape(const DeviceOperationContext& context) {
    return with_points(context, starter(static_cast<Starter>(std::get<std::int32_t>(context.arguments[0].value))));
}
DeviceState add_point(const DeviceOperationContext& context) {
    auto points = decode_points(context.state.opaque);
    if (points.size() == max_points) throw Error(ErrorCode::limit, "A line has at most 64 points");
    const Point point{hundredths(context.arguments[0]), hundredths(context.arguments[1]), std::get<std::int32_t>(context.arguments[2].value)};
    // After others at the same place, but never before the first or after the last point.
    auto at = std::ranges::upper_bound(points, point.time, {}, &Point::time);
    if (at == points.end()) --at;
    points.insert(at, point);
    return with_points(context, points);
}
DeviceState move_point(const DeviceOperationContext& context) {
    auto points = decode_points(context.state.opaque);
    const auto index = index_of(context, points);
    const Point point{hundredths(context.arguments[1]), hundredths(context.arguments[2]), std::get<std::int32_t>(context.arguments[3].value)};
    points[index] = point;
    if (!std::ranges::is_sorted(points, {}, &Point::time) || points.front().time != 0 || points.back().time != point_scale)
        throw Error(ErrorCode::invalid, "A point stays between its neighbors, the first at 0 % and the last at 100 %");
    return with_points(context, points);
}
DeviceState remove_point(const DeviceOperationContext& context) {
    auto points = decode_points(context.state.opaque);
    const auto index = index_of(context, points);
    if (index == 0 || index + 1 == points.size()) throw Error(ErrorCode::invalid, "The first and the last point stay");
    points.erase(points.begin() + static_cast<std::ptrdiff_t>(index));
    return with_points(context, points);
}
std::vector<DeviceParameter> read_points(const DeviceOperationContext& context) {
    const auto points = decode_points(context.state.opaque);
    const auto first = index_of(context, points);
    std::vector<DeviceParameter> result{{"points", static_cast<std::int32_t>(points.size())}};
    for (std::size_t i = 0; i < page; ++i) {
        const auto& point = points[std::min(first + i, points.size() - 1)];
        const std::array<ParameterValue, 3> values{point.time / 100., point.value / 100., std::int32_t{point.curve}};
        for (std::size_t part = 0; part < 3; ++part) result.push_back({std::string(read_results[1 + 3 * i + part].id), values[part]});
    }
    return result;
}

constexpr auto mutation = DeviceOperationKind::mutation, query = DeviceOperationKind::query;
constexpr DeviceOperation operations[]{
    {"envelope-curve", "Envelope Curve", "Returns the value of the envelope at a time after its trigger.", query, curve_arguments, curve_results, {},
     false, nullptr, envelope_curve},
    {"load-shape", "Load Shape", "Replaces the drawn line with a starting shape.", mutation, load_arguments, {}, {}, false, load_shape, nullptr},
    {"add-point", "Add Point", "Adds a point to the drawn line.", mutation, add_arguments, {}, "The line has fewer than 64 points", false, add_point, nullptr},
    {"move-point", "Move Point", "Sets the place, height and curve of a point of the drawn line.", mutation, move_arguments, {},
     "The point stays between its neighbors, the first at 0 % and the last at 100 %", false, move_point, nullptr},
    {"remove-point", "Remove Point", "Removes a point of the drawn line.", mutation, remove_arguments, {}, "Not the first or the last point", false,
     remove_point, nullptr},
    {"shape-points", "Shape Points", "Reads five points of the drawn line and their number.", query, read_arguments, read_results,
     "first is below the number of points", false, nullptr, read_points}};

void validate(const DeviceState& state) {
    if (stored(state, note_low) > stored(state, note_high)) throw Error(ErrorCode::invalid, "The lowest note lies above the highest");
    (void)decode_points(state.opaque);
}
} // namespace

InstrumentProvider envelope() {
    InstrumentProvider provider{};
    provider.id = "kj.envelope";
    provider.name = "Envelope";
    provider.schema = 1;
    provider.parameters = parameters;
    provider.validate = validate;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Envelope>(state, setup); };
    provider.operations = operations;
    provider.key_input = provider.note_input = provider.in_place_changes = provider.timed_parameters = true;
    provider.listening = listening;
    provider.readings = readings;
    return provider;
}
} // namespace kj::native
