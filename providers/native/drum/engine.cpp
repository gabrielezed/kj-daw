#include "engine.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace kj::native::drumming {
namespace {

constexpr double sixty = 6.907755278982137; // ln 1000
// The first four are nominal values of the TR-808 cymbal circuit (Werner, Abel and Smith, ICMC 2014), the others lie in the
// range of its two trimmers.
constexpr std::array metal_frequencies{205.3, 304.4, 369.6, 522.7, 540., 800.};
constexpr double metal_makeup = 2;
constexpr double click_seconds = .001, bend_range = 2;

double percent(double value) noexcept { return value / 100; }
double squared(double value) noexcept { return value * value / 10'000; }

// sin(2 pi x) for x from 0 to 1, within 1e-8.
double sine(double x) noexcept {
    x -= .5;                                             // Now -sin(2 pi x)
    if (x > .25) x = .5 - x;
    else if (x < -.25) x = -.5 - x;
    const auto y = 2 * std::numbers::pi * x, s = y * y;
    return -y * (1 + s * (-1. / 6 + s * (1. / 120 + s * (-1. / 5'040 + s * (1. / 362'880 + s * (-1. / 39'916'800 + s / 6'227'020'800.))))));
}

std::uint64_t scramble(std::uint64_t x) noexcept { // SplitMix64
    x += 0x9e3779b97f4a7c15;
    x = (x ^ x >> 30) * 0xbf58476d1ce4e5b9;
    x = (x ^ x >> 27) * 0x94d049bb133111eb;
    return x ^ x >> 31;
}
double signed_unit(std::uint64_t bits) noexcept { return static_cast<double>(static_cast<std::int64_t>(bits)) / 9'223'372'036'854'775'808.; }

double drive_amount(double decibels) noexcept { return std::pow(10., decibels / 20) - 1; }
// Hits stop when they are this quiet. Drive raises quiet sounds.
double floor_of(double driven) noexcept { return 3e-5 / (1 + driven); }

} // namespace

double Engine::keep(double milliseconds) const noexcept { return std::exp(-sixty * 1'000 / (rate_ * milliseconds)); }

double Engine::longest(const Values& v, const SampleReader* sample) noexcept {
    double most = click_seconds;
    const auto fall = -std::log(floor_of(drive_amount(v[drive]))) / sixty * (1 + .1 * percent(v[vary]));
    if (v[tone_level] > 0) most = std::max(most, v[tone_decay] / 1'000 * fall);
    if (v[noise_level] > 0) most = std::max(most, (v[noise_bursts] - 1) * v[noise_spacing] / 1'000 + v[noise_decay] / 1'000 * fall);
    if (v[metal_level] > 0) most = std::max(most, v[metal_decay] / 1'000 * fall);
    if (v[sample_level] > 0 && sample) {
        const auto share = std::max(0., v[sample_end] - v[sample_start]) / 100;
        // An octave of room for lower keys.
        auto length = static_cast<double>(sample->frames()) * share / sample->rate() * std::exp2(-v[sample_pitch] / 12 + (v[follow_keyboard] > 0 ? 1 : 0) + .03);
        if (v[sample_decay] < whole_sample) length = std::min(length, v[sample_decay] / 1'000 * fall);
        most = std::max(most, length);
    }
    return v[play] > 0 ? std::min(most, v[release] / 1'000 * fall) : most;
}

void Engine::prepare(unsigned rate, const Values& values, std::shared_ptr<const SampleReader> sample) {
    rate_ = rate;
    knob_frames_ = cut_frames_ = std::max(16u, rate / 200);
    tables_ = square_tables(rate);
    curve_ = &dsp::soft_table();
    sample_ = std::move(sample);
    for (std::size_t i = 0; i < count; ++i) ramps_[i] = {values[i], values[i], 0};
    reset();
}

void Engine::reset() noexcept {
    for (auto& hit : hits_) hit.active = false;
    volume_ = expression_ = {1, 1, 0};
    bend_ = {};
    snap();
}

void Engine::set(std::size_t index, double value, std::uint32_t frames) noexcept {
    auto& ramp = ramps_[index];
    ramp.goal = value;
    ramp.left = std::max(1u, frames / static_cast<std::uint32_t>(tick_frames));
    if (parameters[index].kind != ParameterKind::continuous) {
        ramp.value = value;
        ramp.left = 0;
        moved_ = true;
    }
}

std::size_t Engine::sounding() const noexcept {
    return static_cast<std::size_t>(std::ranges::count_if(hits_, [](const Hit& hit) { return hit.active; }));
}

std::array<double, Engine::gains> Engine::levels() const noexcept {
    const auto decibels = now(level);
    return {squared(now(tone_level)), squared(now(tone_second)), squared(now(noise_level)), squared(now(metal_level)), squared(now(sample_level)),
            decibels <= silent_level ? 0. : std::pow(10., decibels / 20) * volume_.value * expression_.value};
}
void Engine::lines(const std::array<double, gains>& before) noexcept {
    const auto after = levels();
    for (std::size_t i = 0; i < gains; ++i) lines_[i] = {before[i], (after[i] - before[i]) / static_cast<double>(tick_frames)};
}
void Engine::snap() noexcept {
    const auto arrive = [](Ramp& ramp) { ramp.value = ramp.goal; ramp.left = 0; };
    for (auto& ramp : ramps_) arrive(ramp);
    arrive(volume_);
    arrive(expression_);
    arrive(bend_);
    lines(levels());
    moved_ = false;
}

void Engine::tick() noexcept {
    if (std::ranges::none_of(hits_, &Hit::active)) { snap(); return; }
    const auto before = levels();
    bool moved = std::exchange(moved_, false);
    const auto advance = [&](Ramp& ramp) {
        if (!ramp.left) return;
        ramp.value = ramp.left == 1 ? ramp.goal : ramp.value + (ramp.goal - ramp.value) / ramp.left;
        --ramp.left;
        moved = true;
    };
    for (auto& ramp : ramps_) advance(ramp);
    advance(volume_);
    advance(expression_);
    advance(bend_);
    lines(before);
    if (!moved) return;
    for (auto& hit : hits_)
        if (hit.active) tune(hit);
}

void Engine::cut(Hit& hit) noexcept {
    if (!hit.fade) hit.fade = hit.fade_length = cut_frames_;
}

void Engine::start(const ProcessorEvent& event, std::uint64_t frame) noexcept {
    if (std::ranges::none_of(hits_, &Hit::active)) snap();
    Hit* free = nullptr;
    Hit* oldest = nullptr;
    std::size_t ringing = 0;
    for (auto& hit : hits_) {
        if (!hit.active) { if (!free) free = &hit; continue; }
        if (hit.fade) continue;
        if (now(overlap) < .5 && hit.begin != frame) { cut(hit); continue; } // Notes of one chord sound together.
        ++ringing;
        if (!oldest || hit.begin < oldest->begin) oldest = &hit;
    }
    if (ringing >= most_hits) cut(*oldest);
    if (!free) free = &*std::ranges::min_element(hits_, {}, [](const Hit& hit) { return hit.fade ? hit.fade : ~0u; });

    auto& hit = *free;
    hit = {};
    hit.active = hit.held = true;
    hit.token = event.occurrence;
    hit.begin = frame;
    hit.pitch = event.pitch;
    const auto force = std::min(event.velocity, 127u) / 127., share = percent(now(velocity));
    hit.strength = 1 - share + share * force;
    hit.soft = percent(now(velocity_tone)) * (1 - force);
    auto seed = scramble(frame * 128 + event.pitch);
    hit.random = seed | 1;
    for (auto& chance : hit.chance) chance = signed_unit(seed = scramble(seed));
    hit.click = squared(now(tone_click));
    hit.band = static_cast<int>(now(noise_filter));
    hit.bursts_left = static_cast<std::uint32_t>(now(noise_bursts)) - 1;
    hit.spacing = hit.until_burst = static_cast<std::uint32_t>(now(noise_spacing) * rate_ / 1'000);
    if (sample_) {
        const auto frames = static_cast<double>(sample_->frames());
        const auto first = std::min(std::floor(now(sample_start) / 100 * frames + 1e-6), frames - 1);
        const auto last = std::clamp(std::ceil(now(sample_end) / 100 * frames - 1e-6), first + 1, frames);
        hit.first = first;
        hit.length = last - first;
        hit.backwards = now(sample_reverse) >= .5;
        hit.playing = true;
        hit.stereo = sample_->channels() == 2;
    }
    tune(hit);
}

void Engine::end(std::uint64_t token) noexcept {
    for (auto& hit : hits_)
        if (hit.active && hit.held && hit.token == token) hit.held = now(play) < .5;
}

// Everything that follows from the settings and stays the same for a tick.
void Engine::tune(Hit& hit) noexcept {
    const auto varied = percent(now(vary));
    const auto stretch = 1 + .1 * varied * hit.chance[2];
    const auto keys = now(follow_keyboard) >= .5 ? static_cast<double>(hit.pitch) - now(root) + bend_.value * bend_range : 0.;
    const auto shift = keys + .3 * varied * hit.chance[1];
    hit.release_keep = keep(now(release));

    hit.frequency = now(tone_pitch) * std::exp2(shift / 12);
    hit.sweep_octaves = now(tone_sweep) / 12 * (1 - .5 * hit.soft);
    hit.sweep_keep = keep(now(tone_sweep_time));
    hit.body_keep = keep(now(tone_decay) * stretch);
    hit.ratio = now(tone_ratio);

    hit.hiss_keep = keep(now(noise_decay) * stretch);
    hit.burst_keep = std::exp(-5. / std::max(1u, hit.spacing));
    hit.noise.tune(rate_, now(noise_cutoff) * (1 + .1 * varied * hit.chance[3]), now(noise_resonance));

    hit.ring_keep = keep(now(metal_decay) * stretch);
    hit.metal.tune(rate_, now(metal_cutoff) * (1 + .1 * varied * hit.chance[4]), .9);
    const auto metal = std::exp2((now(metal_pitch) + keys) / 12);
    for (std::size_t i = 0; i < squares; ++i) {
        const auto frequency = std::min(metal_frequencies[i] * metal, .45 * rate_);
        hit.square_step[i] = frequency / rate_;
        hit.square[i] = tables_->row(frequency);
    }

    if (sample_) {
        hit.step = std::min(std::exp2((now(sample_pitch) + shift) / 12) * sample_->rate() / rate_, 256.);
        hit.speed = sample_->speed(hit.step);
        hit.fall_keep = now(sample_decay) >= whole_sample ? 1. : keep(now(sample_decay) * stretch);
    }

    const auto driven = drive_amount(now(drive));
    if (driven != hit.driven) {
        hit.driven = driven;
        hit.makeup = driven > 1e-6 ? 1 / std::tanh(driven) : 1;
        for (std::size_t c = 0; c < 2; ++c) hit.last_sum[c] = curve_->integral(std::abs(driven * hit.last[c]));
    }
    const auto low = now(low_cut), high = now(high_cut) * std::exp2(-4 * hit.soft);
    hit.cuts_low = low > lowest_cut;
    hit.cuts_high = high < highest_cut;
    if (hit.cuts_low) hit.low.tune(rate_, low, std::numbers::sqrt2 / 2);
    if (hit.cuts_high) hit.high.tune(rate_, high, std::numbers::sqrt2 / 2);
}

bool Engine::audible(const Hit& hit) const noexcept {
    const auto quiet = floor_of(hit.driven);
    const auto open = [&](std::size_t index) { return ramps_[index].value > 0 || ramps_[index].goal > 0; };
    if (hit.release < quiet || (hit.fade_length && !hit.fade)) return false;
    if (hit.click > 0 && hit.age < click_seconds * rate_) return true;
    return (open(tone_level) && hit.body > quiet) || (open(noise_level) && (hit.bursts_left || hit.hiss > quiet)) ||
           (open(metal_level) && hit.ring > quiet) || (open(sample_level) && hit.playing && hit.fall > quiet);
}

void Engine::render(Hit& hit, std::size_t place, std::span<float> left, std::span<float> right) noexcept {
    const auto frames = left.size();
    std::array<double, tick_frames> body{}, side{}; // `side` is the right channel of a stereo hit.
    const auto silent = [&](Gain gain) { return lines_[gain].from == 0 && lines_[gain].step == 0; };

    if (const bool tone = !silent(tone_gain); tone || hit.click > 0) {
        const auto highest = .45 * rate_;
        const auto pulse = click_seconds * rate_;
        const bool second = !silent(second_gain);
        for (std::size_t i = 0; i < frames; ++i) {
            if (tone) {
                auto frequency = hit.frequency;
                if (hit.sweep > 1e-5) {
                    frequency *= std::exp2(hit.sweep_octaves * hit.sweep);
                    hit.sweep *= hit.sweep_keep;
                }
                auto value = sine(hit.phase);
                if (second) {
                    value += lines_[second_gain].at(place + i) * hit.body * sine(hit.second_phase);
                    hit.second_phase += std::min(frequency * hit.ratio, highest) / rate_;
                    hit.second_phase -= hit.second_phase >= 1 ? 1. : 0.;
                }
                hit.phase += std::min(frequency, highest) / rate_;
                hit.phase -= hit.phase >= 1 ? 1. : 0.;
                body[i] += value * hit.body * lines_[tone_gain].at(place + i);
                hit.body *= hit.body_keep;
            }
            if (const auto at = (static_cast<double>(hit.age) + static_cast<double>(i)) / pulse; hit.click > 0 && at < 1)
                body[i] += hit.click * (1 - at) * sine(at);
        }
    }
    if (!silent(noise_gain))
        for (std::size_t i = 0; i < frames; ++i) {
            if (hit.bursts_left && hit.until_burst == 0) {
                hit.hiss = 1;
                hit.until_burst = hit.spacing;
                --hit.bursts_left;
            }
            hit.random ^= hit.random << 13;
            hit.random ^= hit.random >> 7;
            hit.random ^= hit.random << 17;
            const auto bands = hit.noise_memory.step(hit.noise, signed_unit(hit.random));
            body[i] += (hit.band == 0 ? bands.low : hit.band == 1 ? bands.band : bands.high) * hit.hiss * lines_[noise_gain].at(place + i);
            hit.hiss *= hit.bursts_left ? hit.burst_keep : hit.hiss_keep;
            if (hit.bursts_left) --hit.until_burst;
        }
    if (!silent(metal_gain) && hit.rings)
        for (std::size_t i = 0; i < frames; ++i) {
            double sum = 0;
            for (std::size_t s = 0; s < squares; ++s) {
                sum += SquareTables::read(hit.square[s], hit.square_phase[s]);
                hit.square_phase[s] += hit.square_step[s];
                hit.square_phase[s] -= hit.square_phase[s] >= 1 ? 1. : 0.;
            }
            const auto once = hit.metal_memory[0].step(hit.metal, sum / squares).high;
            body[i] += metal_makeup * hit.metal_memory[1].step(hit.metal, once).high * hit.ring * lines_[metal_gain].at(place + i);
            hit.ring *= hit.ring_keep;
        }
    if (hit.stereo) side = body;
    if (hit.playing && !silent(sample_gain)) {
        const auto ending = .001 * rate_ * hit.step; // The last millisecond fades, so a cut cannot click.
        for (std::size_t i = 0; i < frames && hit.playing; ++i) {
            const auto at = hit.backwards ? hit.first + hit.length - 1 - hit.place : hit.first + hit.place;
            const auto gain = hit.fall * lines_[sample_gain].at(place + i) * std::min(1., (hit.length - hit.place) / ending);
            const auto value = sample_->read(hit.speed, at);
            body[i] += gain * value[0];
            if (hit.stereo) side[i] += gain * value[1];
            hit.fall *= hit.fall_keep;
            hit.place += hit.step;
            hit.playing = hit.place < hit.length;
        }
    }

    const auto channels = hit.stereo ? 2u : 1u;
    for (std::size_t c = 0; c < channels; ++c) {
        auto& sound = c ? side : body;
        for (std::size_t i = 0; i < frames; ++i) {
            auto x = sound[i];
            if (hit.driven > 1e-6) {
                // tanh(d x) / tanh(d), as its mean between two samples, which folds back far less.
                const auto sum = curve_->integral(std::abs(hit.driven * x)), change = hit.driven * (x - hit.last[c]);
                const auto y = std::abs(change) > 1e-5 ? (sum - hit.last_sum[c]) / change : curve_->value(hit.driven * (x + hit.last[c]) / 2);
                hit.last[c] = x;
                hit.last_sum[c] = sum;
                x = y * hit.makeup;
            } else hit.last[c] = x;
            if (hit.cuts_low) x = hit.low_memory[c].step(hit.low, x).high;
            if (hit.cuts_high) x = hit.high_memory[c].step(hit.high, x).low;
            sound[i] = x;
        }
    }
    const auto strength = hit.strength * std::pow(10., 2 * percent(now(vary)) * hit.chance[0] / 20);
    for (std::size_t i = 0; i < frames; ++i) {
        auto gain = strength * hit.release * lines_[output_gain].at(place + i);
        if (hit.fade_length) {
            gain *= static_cast<double>(hit.fade) / hit.fade_length;
            if (hit.fade) --hit.fade;
        }
        if (!hit.held) hit.release *= hit.release_keep;
        left[i] += static_cast<float>(body[i] * gain);
        right[i] += static_cast<float>((hit.stereo ? side[i] : body[i]) * gain);
    }
    hit.age += static_cast<std::uint32_t>(frames);
}

void Engine::process(std::uint64_t frame, std::span<const ProcessorEvent> events, std::size_t base, std::span<float> left, std::span<float> right) noexcept {
    std::size_t event = 0;
    for (std::size_t begin = 0; begin < left.size();) {
        const auto place = static_cast<std::size_t>((frame + begin) % tick_frames);
        if (place == 0) tick();
        for (; event < events.size() && events[event].offset <= base + begin; ++event) {
            const auto& message = events[event];
            const auto ramp = [](Ramp& control, double goal) { control.goal = goal; control.left = 4; };
            switch (message.kind) {
            case ProcessorEventKind::note:
                if (message.on) start(message, frame + begin);
                else end(message.occurrence);
                break;
            case ProcessorEventKind::controller: {
                const auto share = std::min(message.velocity, 127u) / 127.;
                if (message.pitch == 7) ramp(volume_, share * share);
                if (message.pitch == 11) ramp(expression_, share * share);
                break;
            }
            case ProcessorEventKind::pitch_bend: ramp(bend_, (static_cast<double>(message.velocity) - 8'192) / 8'192); break;
            case ProcessorEventKind::pressure: break;
            }
        }
        auto end = std::min(left.size(), begin + static_cast<std::size_t>(tick_frames) - place);
        if (event < events.size()) end = std::min(end, static_cast<std::size_t>(events[event].offset) - base);
        for (auto& hit : hits_) {
            if (!hit.active) continue;
            render(hit, place, left.subspan(begin, end - begin), right.subspan(begin, end - begin));
            // Only at a tick, so that nothing ends earlier when the host splits its blocks.
            if ((frame + end) % tick_frames) continue;
            hit.active = audible(hit);
            hit.rings = hit.ring > floor_of(hit.driven);
        }
        begin = end;
    }
}

} // namespace kj::native::drumming
