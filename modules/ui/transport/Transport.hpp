#pragma once

#include <kj/playback.hpp>
#include <kj/transport_state.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <numbers>

namespace kj::ui {

class Transport final : private juce::AudioIODeviceCallback {
public:
    struct DeviceStatus {
        unsigned rate{}, block{}, outputs{};
        bool attempted{}, ready{};
        bool failed{};
    };

    explicit Transport(bool verify_silently = false) : silent(verify_silently) { manager.addAudioCallback(this); }
    ~Transport() override { manager.removeAudioCallback(this); }

    bool open() {
        attempted = true;
        if (has_output()) return true;
        last_error = manager.initialise(0, 2, nullptr, true);
        device_failed = last_error.isNotEmpty() || !has_output();
        if (device_failed && last_error.isEmpty()) last_error = "No active audio output";
        return !device_failed;
    }

    void update(std::shared_ptr<const Project> project) {
        if (observed_project != project) {
            observed_project = project;
            extent = playback_extent(*project);
            cursor.control([&](auto& p) {
                if (p.tick <= extent) return;
                p.tick = extent;
                p.processed = false;
                if (p.mode == TransportMode::playing)
                    p.mode = extent.value == 0 ? TransportMode::stopped : TransportMode::ended;
            });
        }
        const auto rate = device_rate.load();
        if (rate == 0 || (prepared == project && prepared_rate == rate)) return;
        try {
            auto next = std::make_unique<PlaybackPlan>(prepare_playback(*project, rate));
            publish(std::move(next));
            last_error.clear();
            plan_failed = false;
        } catch (const std::exception& e) {
            pause();
            publish({});
            last_error = e.what();
            plan_failed = true;
        }
        prepared = std::move(project);
        prepared_rate = rate;
    }

    void toggle(const std::shared_ptr<const Project>& project) {
        control({running() ? TransportAction::pause : TransportAction::play}, project);
    }

    TransportError control(RuntimeCommand command, const std::shared_ptr<const Project>& project) {
        switch (command.action) {
        case TransportAction::pause: pause(); return TransportError::none;
        case TransportAction::stop: stop(); return TransportError::none;
        case TransportAction::seek:
            if (command.position.value < 0 || command.position > extent) return TransportError::outside_extent;
            seek(command.position);
            return TransportError::none;
        case TransportAction::play:
            if (running()) return TransportError::none;
            update(project);
            if (extent.value == 0) return TransportError::empty;
            if (!open()) return TransportError::device;
            update(project);
            if (!plan_ready()) return TransportError::plan;
            return cursor.control([&](auto& p) {
                if (device_rate.load() == 0) return;
                if (p.tick >= extent) { p.tick = {}; p.processed = false; }
                p.mode = TransportMode::playing;
            }) ? TransportError::none : TransportError::device;
        }
        return TransportError::plan;
    }

    void pause() {
        cursor.control([](auto& p) { if (p.mode == TransportMode::playing) p.mode = TransportMode::paused; });
    }

    void stop() {
        cursor.control([](auto& p) { p.mode = TransportMode::stopped; p.tick = {}; p.processed = false; });
        cancel_audition();
    }

    bool audition(unsigned pitch, unsigned velocity, const Instrument& instrument = {}) {
        if (pitch > 127 || velocity == 0 || velocity > 127 || !open()) return false;
        const auto& synth = instrument.synth;
        preview_serial.fetch_add(1);
        preview_config.store(std::uint64_t(instrument.type) | (std::uint64_t(synth.waveform) << 1) |
            (std::uint64_t(synth.level) << 3) | (std::uint64_t(synth.sustain) << 13) |
            (std::uint64_t(synth.attack) << 23) | (std::uint64_t(synth.decay) << 34) |
            (std::uint64_t(synth.release) << 45));
        preview_note.store((pitch << 7) | velocity);
        preview_serial.fetch_add(1);
        return true;
    }

    void cancel_audition() {
        preview_serial.fetch_add(1);
        preview_note.store(0);
        preview_serial.fetch_add(1);
    }

    void seek(Tick position) {
        const auto target = Tick{std::clamp(position.value, std::int64_t{}, extent.value)};
        cursor.control([&](auto& p) {
            if (p.tick == target && p.mode != TransportMode::ended) return;
            p.tick = target;
            p.processed = false;
            if (p.mode == TransportMode::playing && p.tick == extent) p.mode = TransportMode::ended;
            else if (p.mode == TransportMode::ended) p.mode = TransportMode::paused;
        });
    }

    Tick position() const { return observation().tick; }
    TransportPosition observation() const { return cursor.read(); }
    Tick project_extent() const { return extent; }
    bool plan_ready() const { return current && current->frames != 0 && current->rate == device_rate.load() && has_output(); }
    bool playback_failed() const { return plan_failed; }
    DeviceStatus device_status() const {
        const auto info = device_info.load();
        const auto rate = static_cast<unsigned>(info & 0xfffffu);
        return {rate, static_cast<unsigned>((info >> 20) & 0xfffffu), static_cast<unsigned>(info >> 40),
                attempted || rate != 0, rate != 0 && plan_ready(), device_failed && (info >> 40) == 0};
    }
    bool observed_signal() const { return signal_seen.load(); }
    float observed_playback_peak() const { return playback_peak.load(); }
    bool observed_audition() const { return audition_seen.load(); }
    juce::String profile() const {
        const auto count = profile_count.load();
        if (!count) return {};
        std::array<std::uint64_t, 512> samples{};
        std::copy_n(durations.begin(), count, samples.begin());
        std::sort(samples.begin(), samples.begin() + count);
        const auto percentile = [&](std::size_t percent) { return samples[(count * percent + 99) / 100 - 1]; };
        return "Callback kernel, microseconds, n=" + juce::String(count) + ", p50=" + juce::String(percentile(50)) +
               ", p99=" + juce::String(percentile(99)) + ", max=" + juce::String(percentile(100)) +
               ", blocks over nominal deadline=" + juce::String(profile_late.load()) + ".";
    }
    bool running() const { return observation().mode == TransportMode::playing; }
    const juce::String& error() const { return last_error; }

    juce::String device_text() const {
        if (auto* device = manager.getCurrentAudioDevice())
            return device->getName() + "  /  " + juce::String(device->getCurrentSampleRate() / 1000.0, 1)
                  + " kHz  /  " + juce::String(device->getCurrentBufferSizeSamples()) + " smp";
        return "Audio inactive";
    }

    void collect() {
        const auto* protected_plan = hazard.load();
        std::erase_if(retired, [protected_plan](const auto& candidate) {
            return candidate.get() != protected_plan;
        });
    }

    juce::AudioDeviceManager manager;

private:
    static_assert(std::atomic<const PlaybackPlan*>::is_always_lock_free);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    std::shared_ptr<const Project> prepared, observed_project;
    Tick extent{};
    unsigned prepared_rate{};
    std::unique_ptr<PlaybackPlan> current;
    std::vector<std::unique_ptr<PlaybackPlan>> retired;
    std::atomic<const PlaybackPlan*> offered{nullptr}, hazard{nullptr};
    std::atomic<unsigned> device_rate{};
    std::atomic<bool> signal_seen{}, audition_seen{};
    std::atomic<std::uint64_t> device_info{};
    std::atomic<float> playback_peak{};
    const bool silent;
    std::array<std::uint64_t, 512> durations{};
    std::atomic<unsigned> profile_count{}, profile_late{};
    TransportCursor cursor;
    std::atomic<std::uint64_t> plan_id{};
    std::uint64_t used_request{~std::uint64_t{}}, used_plan{~std::uint64_t{}}, frame{};
    bool attempted{}, device_failed{}, plan_failed{};
    juce::String last_error;
    std::atomic<std::uint64_t> preview_serial{}, preview_config{};
    std::atomic<unsigned> preview_note{};
    std::uint64_t used_preview{};
    std::uint64_t preview_frame{};
    PlaybackVoice preview_voice{};

    bool has_output() const { return (device_info.load() >> 40) != 0; }

    void publish(std::unique_ptr<PlaybackPlan> plan) {
        // Reserve before transferring ownership. Publication and reclamation run on the message thread.
        if (current) retired.push_back(std::move(current));
        current = std::move(plan);
        plan_id.fetch_add(1);
        offered.store(current.get());
        cursor.control([](auto& p) { ++p.generation; p.processed = false; });
        plan_id.fetch_add(1);
        collect();
    }

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        const auto rate = static_cast<unsigned>(std::lround(device->getCurrentSampleRate()));
        device_rate.store(rate);
        device_info.store((std::uint64_t(device->getActiveOutputChannels().countNumberOfSetBits()) << 40) |
            (std::uint64_t(device->getCurrentBufferSizeSamples()) << 20) | rate);
        used_request = ~std::uint64_t{};
        used_plan = ~std::uint64_t{};
        used_preview = preview_serial.load();
        preview_voice = {};
    }

    void audioDeviceStopped() override {
        device_rate.store(0);
        device_info.store(0);
        pause();
    }

    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int channels,
                                          int count, const juce::AudioIODeviceCallbackContext&) override {
        using Clock = std::chrono::steady_clock;
        const auto started = silent ? Clock::now() : Clock::time_point{};
        for (int channel = 0; channel < channels; ++channel)
            if (outputs[channel]) std::fill_n(outputs[channel], count, 0.0f);
        int first = 0;
        while (first < channels && outputs[first] == nullptr) ++first;
        if (first == channels) return;
        std::span<float> output{outputs[first], static_cast<std::size_t>(count)};
        const auto position = cursor.read();
        if (position.mode == TransportMode::playing) {
            const auto serial = plan_id.load();
            if ((serial & 1u) == 0) {
                const auto* plan = offered.load();
                hazard.store(plan);
                if (plan && offered.load() == plan && plan_id.load() == serial && plan->rate == device_rate.load())
                    render_block(*plan, output, serial, position);
                hazard.store(nullptr);
            }
        }
        render_audition(output);
        if (silent) std::ranges::fill(output, 0.0f);
        for (int i = first + 1; i < channels; ++i)
            if (outputs[i]) std::ranges::copy(output, outputs[i]);
        if (silent && position.mode == TransportMode::playing) {
            const auto used = profile_count.load();
            if (used < durations.size()) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
                const auto rate = device_rate.load();
                if (rate && elapsed > std::int64_t{count} * 1'000'000'000 / rate) profile_late.fetch_add(1);
                durations[used] = static_cast<std::uint64_t>(elapsed / 1000);
                profile_count.store(used + 1);
            }
        }
    }

    void render_audition(std::span<float> output) noexcept {
        const auto rate = device_rate.load();
        if (rate == 0) return;
        const auto request = preview_serial.load();
        if ((request & 1u) != 0) return;
        if (request != used_preview) {
            const auto fields = preview_config.load();
            const auto note = preview_note.load();
            if (request != preview_serial.load()) return;
            used_preview = request;
            preview_voice = {};
            preview_frame = 0;
            if (!note) return;
            const Instrument instrument{static_cast<InstrumentType>(fields & 1u),
                {static_cast<Waveform>((fields >> 1) & 3u), int((fields >> 3) & 1023u),
                 int((fields >> 23) & 2047u), int((fields >> 34) & 2047u),
                 int((fields >> 13) & 1023u), int((fields >> 45) & 2047u)}};
            preview_voice = prepare_voice(instrument, rate, {{}, {}, note >> 7, note & 127u}, 0, rate / 6, false);
            if (preview_voice.cycles_per_frame >= 0.5) preview_voice = {};
        }
        if (preview_frame >= preview_voice.tail_end) return;
        bool nonzero = false;
        for (auto& sample : output) {
            if (preview_frame >= preview_voice.tail_end) break;
            const auto tone = voice_sample(preview_voice, rate, preview_frame);
            sample = std::clamp(sample + tone, -1.0f, 1.0f);
            nonzero |= std::abs(tone) > 0.001f;
            ++preview_frame;
        }
        if (silent && nonzero) audition_seen.store(true);
    }

    void render_block(const PlaybackPlan& plan, std::span<float> output, std::uint64_t serial,
                      TransportPosition position) noexcept {
        const auto request = position.generation;
        if (request != used_request || serial != used_plan) {
            frame = plan.timing.frame(std::min(position.tick, plan.length)).value;
            used_request = request;
            used_plan = serial;
        }
        process_playback(plan, frame, output);
        frame = std::min(plan.frames, frame + output.size());
        if (plan_id.load() != serial || !cursor.publish(position, playback_tick(plan, frame), frame == plan.frames)) {
            std::ranges::fill(output, 0.0f);
            return;
        }
        if (silent) {
            float peak = 0;
            for (float sample : output) peak = std::max(peak, std::abs(sample));
            playback_peak.store(peak);
            if (peak > 0.001f) signal_seen.store(true);
        }
    }
};

} // namespace kj::ui
