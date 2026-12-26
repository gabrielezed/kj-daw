#include <kj/native/convolver.hpp>

#include "parameters.hpp"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

// MIX-011 (#237). A new response never replaces a running one. The input fades from the old convolution to the new one, and the old
// one rings out. Their sum is exact, so nothing clicks and no room is cut off.
namespace kj::native {
namespace {
using namespace convolving;

enum Reading : std::size_t { read_input, read_output, read_count };
constexpr ReadingDescriptor readings[]{{"input", "Input", "dBFS", -100, 40, "Peak of the louder input channel."},
                                       {"output", "Output", "dBFS", -100, 40, "Peak of the louder output channel."}};
static_assert(std::size(readings) == read_count);

// The prepared responses with their running state. Without audio it is a wire.
struct Engine {
    explicit Engine(Pair&& pair) {
        std::vector<dsp::Taps> taps;
        for (std::size_t slot = 0; slot < 2; ++slot)
            if (pair.has(slot)) {
                places[slot] = taps.size();
                taps.push_back(std::move(pair.slots[slot].taps));
            }
        if (!taps.empty()) convolution = std::make_unique<dsp::Convolution>(taps);
    }
    std::size_t length() const noexcept { return convolution ? convolution->length() : 0; }
    std::array<std::size_t, 2> places{none, none};
    std::unique_ptr<dsp::Convolution> convolution;
    static constexpr std::size_t none = ~std::size_t{};
};

class Convolver final : public RetainedProcessor {
public:
    Convolver(const DeviceState& initial, ProcessorSetup setup)
        : state_(initial), rate_(setup.rate), wanted_audio_(setup.audio.begin(), setup.audio.end()), wanted_shape_(values_of(initial)) {
        for (std::size_t i = 0; i < count; ++i) wanted_[i] = wanted_shape_[i];
        engine_ = make(wanted_audio_, wanted_shape_);
        fade_frames_ = std::max(1u, rate_ / 50);
        entry_frames_ = std::max(1u, rate_ / 100);
    }
    ~Convolver() override {
        if (worker_.joinable()) {
            worker_.request_stop();
            changed_.notify_all();
            worker_.join();
        }
        delete incoming_.load();
        for (auto& item : retired_) delete item.load();
    }

    ProcessorTiming activate() override {
        clear();
        return {0, static_cast<std::int64_t>(engine_->length())};
    }
    void reset() noexcept override { settle_ = true; }
    void clear() override {
        if (auto* next = incoming_.exchange(nullptr)) engine_.reset(next);
        previous_.reset();
        if (engine_->convolution) engine_->convolution->clear();
        ticks_ = entry_ = 0;
        meters_ = {};
        settle_ = true;
    }
    void deactivate() noexcept override {}
    DeviceState capture() const override { return state_; }
    const ReadingFeed* readings() const noexcept override { return feed_.get(); }

    bool deliver(std::string_view id, ParameterValue value) override {
        const auto found = std::ranges::find(parameters, id, &ParameterDescriptor::id);
        const auto x = number(value);
        if (found == parameters.end() || !(x >= found->minimum && x <= found->maximum)) return false;
        const auto index = static_cast<std::size_t>(found - parameters.begin());
        if (!shapes_response(index)) {
            wanted_[index].store(x, std::memory_order_relaxed);
            changes_.fetch_add(1, std::memory_order_release);
            return true;
        }
        return order([&] { wanted_shape_[index] = x; });
    }
    bool deliver_audio(std::span<const ResolvedAudioAsset> audio) override {
        return order([&] { wanted_audio_.assign(audio.begin(), audio.end()); });
    }

    void process(ProcessorContext context, std::span<const ProcessorEvent>, std::span<float> left, std::span<float> right) noexcept override {
        if (const auto changes = changes_.load(std::memory_order_acquire); changes != seen_ || settle_) {
            seen_ = changes;
            for (const auto i : {blend, mix, level})
                if (const auto value = wanted_[i].load(std::memory_order_relaxed); value != taken_[i] || settle_) goal_[i] = taken_[i] = value;
        }
        exchange();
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
            auto size = std::min(left.size() - done, tick_frames - ticks_);
            for (const auto* engine : {engine_.get(), previous_.get()})
                if (engine && engine->convolution) size = std::min(size, engine->convolution->room());
            run(left.subspan(done, size), right.subspan(done, size));
            ticks_ += size;
            done += size;
        }
        take(left.size());
    }

private:
    static constexpr std::size_t tick_frames = 16;
    struct Smooth {
        double value{}, step{};
        void aim(double goal, bool now) noexcept {
            if (now || std::abs(goal - value) < 1e-9) { value = goal; step = 0; }
            else step = (goal - value) / static_cast<double>(tick_frames);
        }
        double next() noexcept { return value += step; }
    };

    std::unique_ptr<Engine> make(std::span<const ResolvedAudioAsset> audio, const Values& shape) const {
        return std::make_unique<Engine>(prepare_pair(audio, rate_, shape));
    }

    // --- Any thread but the audio thread ---

    bool order(auto change) {
        {
            const std::lock_guard lock(mutex_);
            change();
            ++orders_;
            if (!worker_.joinable()) worker_ = std::jthread([this](std::stop_token stop) { work(stop); });
        }
        changed_.notify_all();
        return true;
    }
    // Only the last order counts, so a moving knob does not queue responses that nobody hears.
    void work(std::stop_token stop) {
        std::uint64_t served = 0;
        std::unique_lock lock(mutex_);
        while (changed_.wait(lock, stop, [&] { return orders_ != served; })) {
            served = orders_;
            const auto audio = wanted_audio_;
            const auto shape = wanted_shape_;
            lock.unlock();
            for (auto& item : retired_) delete item.exchange(nullptr);
            try {
                delete incoming_.exchange(make(audio, shape).release());
            } catch (const std::bad_alloc&) {} // The current response stays.
            lock.lock();
        }
    }

    // --- Audio thread ---

    void exchange() noexcept {
        if (previous_) {
            // Another change waits until the old sound has faded. Memory goes back to the worker.
            if (incoming_.load(std::memory_order_relaxed) && !leaving_ && entered_ >= fade_frames_) leaving_ = fade_frames_;
            if (ringing_ && !(leaving_ == 1)) return;
            for (auto& item : retired_) {
                Engine* empty = nullptr;
                if (!item.compare_exchange_strong(empty, previous_.get())) continue;
                (void)previous_.release();
                leaving_ = 0;
                break;
            }
            if (previous_) return;
        }
        if (auto* next = incoming_.exchange(nullptr)) {
            previous_ = std::move(engine_);
            engine_.reset(next);
            entered_ = 0;
            ringing_ = fade_frames_ + previous_->length();
        }
    }
    void update(bool now) noexcept {
        const auto share = 1 - dsp::keep(static_cast<double>(rate_) / tick_frames, .0015); // Knobs and lanes arrive within about 5 ms.
        for (const auto i : {blend, mix, level})
            now_[i] = now || std::abs(goal_[i] - now_[i]) < 1e-9 ? goal_[i] : now_[i] + (goal_[i] - now_[i]) * share;
        blend_.aim(now_[blend] / 100, now);
        mix_.aim(now_[mix] / 100, now);
        level_.aim(dsp::amplitude(now_[level]), now);
    }

    using Sound = std::array<std::array<float, tick_frames>, 2>;
    // Adds what an engine makes of the sound.
    void play(Engine& engine, const Sound& sound, std::size_t frames, std::array<std::array<double, tick_frames>, 2>& sum, double from, double step) noexcept {
        if (!engine.convolution) {
            for (std::size_t c = 0; c < 2; ++c)
                for (std::size_t i = 0; i < frames; ++i) sum[c][i] += (from + step * static_cast<double>(i)) * static_cast<double>(sound[c][i]);
            return;
        }
        engine.convolution->process(std::span(sound[0]).first(frames), std::span(sound[1]).first(frames), output_);
        const auto [a, b] = engine.places;
        const bool both = a != Engine::none && b != Engine::none;
        for (std::size_t c = 0; c < 2; ++c)
            for (std::size_t i = 0; i < frames; ++i) {
                const auto wet = both ? (1 - blends_[i]) * static_cast<double>(output_[a][c][i]) + blends_[i] * static_cast<double>(output_[b][c][i])
                                      : static_cast<double>(output_[0][c][i]);
                sum[c][i] += (from + step * static_cast<double>(i)) * wet;
            }
    }
    void run(std::span<float> left, std::span<float> right) noexcept {
        const auto frames = left.size();
        // One broken sample must not silence the track for good.
        const auto clean = [](float x) { return std::isfinite(x) ? std::clamp(x, -1e4f, 1e4f) : 0.f; };
        Sound input{};
        for (std::size_t i = 0; i < frames; ++i) {
            input[0][i] = clean(left[i]);
            input[1][i] = clean(right[i]);
            blends_[i] = blend_.next();
            meters_[read_input] = std::max(meters_[read_input], std::max(std::abs(input[0][i]), std::abs(input[1][i])));
        }
        std::array<std::array<double, tick_frames>, 2> wet{};
        if (previous_) {
            Sound entering = input, fading{};
            if (entered_ < fade_frames_)
                for (std::size_t i = 0; i < frames; ++i) {
                    const auto way = std::min(1., (static_cast<double>(entered_ + i) + .5) / fade_frames_);
                    const auto share = static_cast<float>(.5 - .5 * std::cos(std::numbers::pi * way));
                    for (std::size_t c = 0; c < 2; ++c) {
                        entering[c][i] = share * input[c][i];
                        fading[c][i] = input[c][i] - entering[c][i];
                    }
                }
            entered_ = std::min<std::size_t>(fade_frames_, entered_ + frames);
            play(*engine_, entering, frames, wet, 1, 0);
            // `leaving_` counts down to one, where the old sound has ended before its time.
            const auto from = leaving_ ? static_cast<double>(leaving_ - 1) / fade_frames_ : 1.;
            const auto step = leaving_ > 1 ? -static_cast<double>(std::min(leaving_ - 1, frames)) / static_cast<double>(frames) / fade_frames_ : 0.;
            play(*previous_, fading, frames, wet, from, step);
            if (leaving_ > 1) leaving_ -= std::min(leaving_ - 1, frames);
            ringing_ -= std::min(ringing_, frames);
        } else {
            play(*engine_, input, frames, wet, 1, 0);
        }
        for (std::size_t i = 0; i < frames; ++i) {
            const auto share = mix_.next(), gain = level_.next();
            left[i] = static_cast<float>(gain * ((1 - share) * static_cast<double>(input[0][i]) + share * wet[0][i]));
            right[i] = static_cast<float>(gain * ((1 - share) * static_cast<double>(input[1][i]) + share * wet[1][i]));
            meters_[read_output] = std::max(meters_[read_output], std::max(std::abs(left[i]), std::abs(right[i])));
            if (++entry_ == entry_frames_) {
                entry_ = 0;
                auto values = std::exchange(meters_, {});
                for (auto& value : values) value = static_cast<float>(std::clamp(dsp::decibels(std::max(1e-9f, value)), -100., 40.));
                feed_->publish(values);
            }
        }
    }

    DeviceState state_;
    unsigned rate_, fade_frames_{1}, entry_frames_{1}, entry_{};
    std::unique_ptr<ReadingFeed> feed_{std::make_unique<ReadingFeed>()};
    std::array<float, read_count> meters_{};

    std::array<std::atomic<double>, count> wanted_{};
    std::atomic<std::uint64_t> changes_{};
    std::uint64_t seen_{};
    std::array<double, count> taken_{}, goal_{}, now_{}; // Last delivered, aimed at, and in use.
    Smooth blend_, mix_, level_;
    std::array<double, tick_frames> blends_{};
    bool settle_{true};
    std::size_t ticks_{};

    std::unique_ptr<Engine> engine_, previous_;
    dsp::Convolution::Output output_{};
    std::size_t entered_{}, ringing_{}, leaving_{};

    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::uint64_t orders_{};
    std::vector<ResolvedAudioAsset> wanted_audio_;
    Values wanted_shape_;
    std::atomic<Engine*> incoming_{};
    std::array<std::atomic<Engine*>, 2> retired_{};
    static_assert(std::atomic<Engine*>::is_always_lock_free && std::atomic<double>::is_always_lock_free);
    std::jthread worker_;
};

constexpr ParameterChoice slots[]{{0, "A"}, {1, "B"}}, sums[]{{0, "A"}, {1, "B"}, {2, "Blend"}};
constexpr ParameterDescriptor slot_choice(std::string_view id, std::span<const ParameterChoice> choices, std::int32_t initial, std::string_view help) {
    ParameterDescriptor descriptor{id, "Slot", "", ParameterKind::choice, 0, static_cast<double>(choices.size() - 1), 1, initial, choices};
    descriptor.description = help;
    return descriptor;
}
constexpr ParameterDescriptor flag(std::string_view id, std::string_view label, std::string_view help) { return toggle(id, label, false, help); }

constexpr std::array info_arguments{slot_choice("slot", slots, 0, "Which IR to read.")};
constexpr std::array info_results{
    flag("loaded", "Loaded", "False when the slot is empty. The other values are then zero."),
    quantity("duration", "Duration", "ms", 0, 1e9, 0, 0., "Length of the file."),
    quantity("channels", "Channels", "", 0, 2, 1, 0., "1 is used for both sides."),
    quantity("rate", "Sample Rate", "Hz", 0, 1e6, 1, 0., "Rate of the file. KJ converts it to the rate of the session."),
    quantity("silence", "Silence", "ms", 0, 1e9, 0, 0., "Time before the sound reaches 1 % of its peak. Start can skip it."),
    quantity("used", "Used", "ms", 0, 1e9, 0, 0., "Length in use after Start and Length, without an end that is silent."),
    flag("shortened", "Shortened", "True when Length or the limit of 10 s cuts the file."),
    quantity("gain", "Automatic Gain", "dB", -60, 60, 0, 0., "What Auto Level adds. 0 when it is off.")};
std::vector<DeviceParameter> ir_info(const DeviceOperationContext& context) {
    const auto& binding = bindings[static_cast<std::size_t>(number(context.arguments.front().value))].id;
    const auto audio = std::ranges::find(context.audio, binding, &ResolvedAudioAsset::binding);
    if (audio == context.audio.end())
        return {{"loaded", false}, {"duration", 0.}, {"channels", 0.}, {"rate", 0.}, {"silence", 0.}, {"used", 0.}, {"shortened", false}, {"gain", 0.}};
    const auto values = values_of(context.state);
    const auto rate = static_cast<double>(audio->rate);
    const auto response = prepare(*audio, rate, {values[start], values[length], values[auto_level] != 0});
    float peak = 0;
    for (const auto x : audio->samples) peak = std::max(peak, std::abs(x));
    const auto sounding = std::ranges::find_if(audio->samples, [&](float x) { return peak > 0 && std::abs(x) >= peak / 100; });
    const auto frames = [&](std::size_t samples) { return static_cast<double>(samples / audio->channels) / rate * 1000; };
    return {{"loaded", true}, {"duration", frames(audio->samples.size())}, {"channels", static_cast<double>(audio->channels)}, {"rate", rate},
            {"silence", frames(static_cast<std::size_t>(sounding - audio->samples.begin()))},
            {"used", static_cast<double>(response.taps.size()) / rate * 1000}, {"shortened", response.shortened},
            {"gain", std::clamp(dsp::decibels(response.gain), -60., 60.)}};
}

constexpr auto frequencies = [] {
    constexpr std::array<std::string_view, 8> ids{"f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8"};
    constexpr std::array<std::string_view, 8> labels{"Frequency 1", "Frequency 2", "Frequency 3", "Frequency 4", "Frequency 5", "Frequency 6", "Frequency 7", "Frequency 8"};
    constexpr std::array<double, 8> defaults{80, 160, 315, 630, 1'250, 2'500, 5'000, 10'000};
    std::array<ParameterDescriptor, 9> list{};
    list[0] = slot_choice("slot", sums, 2, "One IR, or both at the current Blend.");
    for (std::size_t i = 0; i < ids.size(); ++i)
        list[i + 1] = quantity(ids[i], labels[i], "Hz", 10, 20'000, .01, defaults[i], "Where to read the level.", ParameterScale::logarithmic);
    return list;
}();
constexpr auto levels = [] {
    constexpr std::array<std::string_view, 8> ids{"l1", "l2", "l3", "l4", "l5", "l6", "l7", "l8"};
    constexpr std::array<std::string_view, 8> labels{"Level 1", "Level 2", "Level 3", "Level 4", "Level 5", "Level 6", "Level 7", "Level 8"};
    std::array<ParameterDescriptor, 8> list{};
    for (std::size_t i = 0; i < ids.size(); ++i)
        list[i] = quantity(ids[i], labels[i], "dB", -200, 200, 0, 0., "Level around this frequency, averaged over a third of an octave.");
    return list;
}();
std::vector<DeviceParameter> response(const DeviceOperationContext& context) {
    const auto chosen = static_cast<std::size_t>(number(context.arguments.front().value));
    const auto values = values_of(context.state);
    // One rate for both files, high enough for 20 kHz.
    double rate = 44'100;
    for (const auto& audio : context.audio) rate = std::max(rate, static_cast<double>(audio.rate));
    rate = std::min(rate, 96'000.);
    const auto pair = prepare_pair(context.audio, rate, values);
    if (chosen < 2 && !pair.has(chosen)) throw Error(ErrorCode::missing, "This slot has no IR");
    const auto share = chosen < 2 ? static_cast<double>(chosen) : pair.share(values[blend] / 100);
    const bool any = pair.has(0) || pair.has(1);
    std::vector<DeviceParameter> result;
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const auto center = number(context.arguments[i + 1].value);
        double power = 0;
        constexpr int points = 9;
        for (int p = 0; p < points && any; ++p) {
            const auto frequency = center * std::exp2((static_cast<double>(p) / (points - 1) - .5) / 3);
            for (std::size_t c = 0; c < 2; ++c) {
                const auto part = [&](std::size_t slot) { return pair.has(slot) ? spectrum(pair.slots[slot].taps.side(c), rate, frequency) : 0.; };
                power += std::norm((1 - share) * part(0) + share * part(1)) / (2 * points);
            }
        }
        result.push_back({std::string(levels[i].id), any ? std::clamp(10 * std::log10(std::max(1e-20, power)), -200., 200.) : 0.});
    }
    return result;
}
constexpr DeviceOperation operations[]{
    {"ir-info", "IR Info", "Describes the file in a slot: length, channels, silence before the sound, part in use and automatic gain.",
     DeviceOperationKind::query, info_arguments, info_results, {}, true, nullptr, ir_info},
    {"response", "Response", "Returns the level at eight frequencies, for one IR or for both at the current Blend, before Mix and Output Level.",
     DeviceOperationKind::query, frequencies, levels, "Slot A or B needs an IR. With both slots empty the blend is 0 dB everywhere.", true, nullptr, response}};
} // namespace

InstrumentProvider convolver() {
    InstrumentProvider provider{};
    provider.id = "kj.convolver";
    provider.name = "IR Loader";
    provider.schema = 1;
    provider.parameters = parameters;
    provider.audio_bindings = bindings;
    provider.create_processor = [](const DeviceState& state, ProcessorSetup setup) { return std::make_unique<Convolver>(state, setup); };
    provider.operations = operations;
    provider.in_place_changes = provider.in_place_audio = provider.timed_parameters = true;
    provider.readings = readings;
    return provider;
}
} // namespace kj::native
