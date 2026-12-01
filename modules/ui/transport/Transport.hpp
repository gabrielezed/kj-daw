#pragma once

#include <kj/playback.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <atomic>
#include <memory>

namespace kj::ui {

class Transport final : private juce::AudioIODeviceCallback {
public:
    explicit Transport(bool verify_silently = false) : silent(verify_silently) { manager.addAudioCallback(this); }
    ~Transport() override { manager.removeAudioCallback(this); }

    bool open() {
        if (manager.getCurrentAudioDevice()) return true;
        last_error = manager.initialise(0, 2, nullptr, true);
        return last_error.isEmpty() && manager.getCurrentAudioDevice();
    }

    void update(std::shared_ptr<const Project> project) {
        const auto rate = device_rate.load();
        if (rate == 0 || (prepared == project && prepared_rate == rate)) return;
        try {
            auto next = std::make_unique<PlaybackPlan>(prepare_playback(*project, rate));
            publish(std::move(next));
            last_error.clear();
        } catch (const std::exception& e) {
            playing.store(false);
            publish({});
            last_error = e.what();
        }
        prepared = std::move(project);
        prepared_rate = rate;
    }

    void toggle(const std::shared_ptr<const Project>& project) {
        if (playing.exchange(false)) return;
        if (!open()) return;
        update(project);
        const auto* plan = offered.load();
        if (!plan || plan->frames == 0) return;
        if (cursor.load() >= plan->length.value) seek({0});
        playing.store(true);
    }

    void stop() { playing.store(false); seek({0}); }

    void seek(Tick position) {
        cursor.store(position.value);
        requested.store(position.value);
        request_id.fetch_add(1);
    }

    Tick position() const {
        return {applied_request.load() == request_id.load() ? cursor.load() : requested.load()};
    }
    bool observed_signal() const { return signal_seen.load(); }
    bool running() const { return playing.load(); }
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
    std::shared_ptr<const Project> prepared;
    unsigned prepared_rate{};
    std::unique_ptr<PlaybackPlan> current;
    std::vector<std::unique_ptr<PlaybackPlan>> retired;
    std::atomic<const PlaybackPlan*> offered{nullptr}, hazard{nullptr};
    std::atomic<unsigned> device_rate{};
    std::atomic<bool> playing{}, signal_seen{};
    const bool silent;
    std::atomic<std::int64_t> cursor{}, requested{};
    std::atomic<std::uint64_t> request_id{}, plan_id{}, applied_request{};
    std::uint64_t used_request{~std::uint64_t{}}, used_plan{~std::uint64_t{}}, frame{};
    juce::String last_error;

    void publish(std::unique_ptr<PlaybackPlan> plan) {
        // Reserve before transferring ownership. Publication and reclamation run on the message thread.
        if (current) retired.push_back(std::move(current));
        current = std::move(plan);
        plan_id.fetch_add(1);
        offered.store(current.get());
        plan_id.fetch_add(1);
        collect();
    }

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        device_rate.store(static_cast<unsigned>(std::lround(device->getCurrentSampleRate())));
        used_request = ~std::uint64_t{};
        used_plan = ~std::uint64_t{};
    }

    void audioDeviceStopped() override {
        playing.store(false);
        device_rate.store(0);
    }

    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int channels,
                                          int count, const juce::AudioIODeviceCallbackContext&) override {
        for (int channel = 0; channel < channels; ++channel)
            if (outputs[channel]) std::fill_n(outputs[channel], count, 0.0f);
        if (!playing.load() || channels == 0) return;
        const auto serial = plan_id.load();
        if ((serial & 1u) != 0) return;
        const auto* plan = offered.load();
        hazard.store(plan);
        if (plan && offered.load() == plan && plan_id.load() == serial && plan->rate == device_rate.load()) {
            render_block(*plan, outputs, channels, count, serial);
        }
        hazard.store(nullptr);
    }

    void render_block(const PlaybackPlan& plan, float* const* outputs, int channels, int count,
                      std::uint64_t serial) noexcept {
        const auto request = request_id.load();
        if (request != used_request || serial != used_plan) {
            const auto tick = std::clamp(request != used_request ? requested.load() : cursor.load(),
                                         std::int64_t{}, plan.length.value);
            frame = static_cast<std::uint64_t>(tick) * 60'000 * plan.rate /
                    (static_cast<std::uint64_t>(ticks_per_quarter) * plan.tempo);
            used_request = request;
            used_plan = serial;
        }
        int first = 0;
        while (first < channels && outputs[first] == nullptr) ++first;
        if (first < channels) {
            process_playback(plan, frame, {outputs[first], static_cast<std::size_t>(count)});
            if (silent) {
                if (std::any_of(outputs[first], outputs[first] + count, [](float sample) {
                    return std::abs(sample) > 0.001f;
                })) signal_seen.store(true);
                std::fill_n(outputs[first], count, 0.0f);
            }
            for (int i = first + 1; i < channels; ++i)
                if (outputs[i]) std::copy_n(outputs[first], count, outputs[i]);
        }
        frame = std::min(plan.frames, frame + static_cast<std::uint64_t>(count));
        if (request_id.load() != request || !playing.load()) return;
        cursor.store(playback_tick(plan, frame).value);
        applied_request.store(request);
        if (frame == plan.frames) playing.store(false);
    }
};

} // namespace kj::ui
