#pragma once

#include <kj/playback.hpp>
#include <kj/transport_state.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <numbers>
#include <thread>

namespace kj::ui {

class Transport final : private juce::AudioIODeviceCallback {
public:
    struct DeviceStatus {
        unsigned rate{}, block{}, outputs{};
        bool attempted{}, ready{};
        bool failed{};
    };

    explicit Transport(const DeviceCatalog& catalog, bool verify_silently = false)
        : devices(catalog), silent(verify_silently) { manager.addAudioCallback(this); }
    ~Transport() override { manager.removeAudioCallback(this); }

    bool open() {
        attempted = true;
        if (has_output()) return true;
        last_error = manager.initialise(0, 2, nullptr, true);
        device_failed = last_error.isNotEmpty() || !has_output();
        if (device_failed && last_error.isEmpty()) last_error = "No active audio output";
        return !device_failed;
    }

    void replace_workspace() {
        stop();
        if (pending) pending->worker.request_stop();
        prepared.reset();
        observed_project.reset();
        if (current) publish({});
    }

    void update(std::shared_ptr<const Project> project) {
        const auto* pattern = find_pattern(*project, preview_pattern);
        if (!pattern && preview_pattern.value != 0) stop();
        if (observed_project != project) {
            observed_project = project;
            extent = pattern ? pattern->length : playback_extent(*project);
            cursor.control([&](auto& p) {
                if (p.tick <= extent) return;
                p.tick = extent;
                p.processed = false;
                if (p.mode == TransportMode::playing)
                    p.mode = extent.value == 0 ? TransportMode::stopped : TransportMode::ended;
            });
        }
        const auto rate = device_rate.load();
        if (pending && (pending->source != project || pending->pattern != preview_pattern || pending->rate != rate))
            pending->worker.request_stop();
        if (pending && pending->worker.get_stop_token().stop_requested() && pending->done.load())
            pending.reset();
        if (rate == 0 || (prepared == project && prepared_rate == rate)) return;
        try {
            const auto reuse = current && rate == prepared_rate && prepared &&
                std::ranges::equal(prepared->tracks, project->tracks, [](const Track& a, const Track& b) {
                    return a.id == b.id && a.instrument == b.instrument && a.clips == b.clips;
                }) && prepared->tempos == project->tempos && prepared->meters == project->meters &&
                prepared->sources == project->sources &&
                prepared->patterns == project->patterns && prepared->pattern_placements == project->pattern_placements &&
                same_audio_bindings(*prepared, *project);
            std::shared_ptr<const PlaybackPlan> schedule;
            if (reuse) schedule = current->schedule;
            else if (std::ranges::any_of(project->tracks, [this](const Track& track) {
                const auto* provider = devices.resolve(track.instrument);
                return provider && provider->create_processor;
            })) {
                if (!pending) {
                    // Continue the last admitted schedule until its replacement is complete.
                    if (current && !running()) { publish({}); prepared.reset(); }
                    pending = std::make_unique<Preparation>(project, preview_pattern, rate, devices);
                    last_error = "Preparing instrument playback";
                    plan_failed = false;
                    return;
                }
                if (!pending->done.load() || pending->worker.get_stop_token().stop_requested()) return;
                auto ready = std::move(pending);
                if (ready->failure) std::rethrow_exception(ready->failure);
                schedule = std::move(ready->result);
            } else {
                schedule = std::make_shared<const PlaybackPlan>(pattern ?
                    prepare_pattern_playback(*project, pattern->id, rate, devices) : prepare_playback(*project, rate, devices));
            }
            const auto loop_frames = pattern ? schedule->timing.frame(pattern->length).value : 0;
            if (pattern && loop_frames == 0) throw Error(ErrorCode::invalid, "Pattern is shorter than one audio frame");
            auto mix = prepare_mix(*project, *schedule, pattern != nullptr);
            auto next = std::make_unique<LivePlan>(LivePlan{std::move(schedule), std::move(mix),
                reuse ? current->schedule_id : ++schedule_generation, loop_frames});
            publish(std::move(next), reuse);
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

    TransportError loop_pattern(PatternId id, const std::shared_ptr<const Project>& project) {
        if (!find_pattern(*project, id)) return TransportError::empty;
        stop();
        preview_pattern = id;
        observed_project.reset();
        prepared.reset();
        return control({TransportAction::play}, project);
    }

    PatternId pattern_context() const { return preview_pattern; }

    TransportError control(RuntimeCommand command, const std::shared_ptr<const Project>& project) {
        switch (command.action) {
        case TransportAction::pause: pause(); return TransportError::none;
        case TransportAction::stop: stop(); update(project); return TransportError::none;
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
        if (preview_pattern.value != 0) {
            preview_pattern = {};
            observed_project.reset();
            prepared.reset();
        }
    }

    bool audition(unsigned pitch, unsigned velocity, const DeviceState& instrument = {}, const Project* project = nullptr) {
        if (pitch > 127 || velocity == 0 || velocity > 127 || !open()) return false;
        try {
            const auto rate = device_rate.load();
            auto note = prepare_audition(devices, instrument, rate, pitch, velocity, project);
            if (!note.frames) {
                last_error = "No playable audition for this instrument and note.";
                cancel_audition();
                return false;
            }
            publish_preview(std::make_unique<Audition>(Audition{std::move(note), rate}));
            last_error.clear();
            return true;
        } catch (const std::exception& e) {
            cancel_audition();
            last_error = e.what();
            return false;
        }
    }

    bool audition_asset(const AudioAsset& asset) {
        if (!open()) return false;
        try {
            const auto rate = device_rate.load();
            auto note = prepare_asset_audition(asset, rate);
            if (note.frames == 0) return false;
            publish_preview(std::make_unique<Audition>(Audition{std::move(note), rate}));
            last_error.clear();
            return true;
        } catch (const std::exception& e) {
            cancel_audition();
            last_error = e.what();
            return false;
        }
    }

    void cancel_audition() { publish_preview({}); }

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
    bool plan_ready() const {
        return prepared == observed_project && current && current->schedule->frames != 0 && current->schedule->rate == device_rate.load() && has_output();
    }
    bool playback_failed() const { return plan_failed; }
    std::size_t unavailable_tracks() const {
        return current ? current->schedule->unavailable.size() : 0;
    }
    DeviceStatus device_status() const {
        const auto info = device_info.load();
        const auto rate = static_cast<unsigned>(info & 0xfffffu);
        return {rate, static_cast<unsigned>((info >> 20) & 0xfffffu), static_cast<unsigned>(info >> 40),
                attempted || rate != 0, rate != 0 && plan_ready(), device_failed && (info >> 40) == 0};
    }
    bool observed_signal() const { return signal_seen.load(); }
    float observed_playback_peak() const { return playback_peak.load(); }
    bool observed_audition() const { return audition_seen.load(); }
    struct MeterReading { StereoLevel peak; bool clipping{}; };

    MeterReading meter(TrackId track = {}) const {
        if (!current || !running()) return {};
        auto index = current->schedule->tracks.size();
        if (track.value != 0) {
            const auto& tracks = current->schedule->tracks;
            const auto found = std::ranges::find(tracks, track);
            if (found == tracks.end()) return {};
            index = static_cast<std::size_t>(found - tracks.begin());
        }
        const auto generation = cursor.read().generation;
        const auto stamp = meter_serial.load();
        if ((stamp & 1u) || meter_plan.load() != plan_id.load() || meter_generation.load() != generation)
            return {};
        const auto packed = meters->values[index].load();
        const auto master_clipped = master_clip.load();
        if (meter_serial.load() != stamp || cursor.read().generation != generation) return {};
        const StereoLevel peak{std::bit_cast<float>(static_cast<std::uint32_t>(packed)),
                               std::bit_cast<float>(static_cast<std::uint32_t>(packed >> 32))};
        return {peak, track.value == 0 ? master_clipped : peak.left > 1 || peak.right > 1};
    }
    juce::String profile() const {
        const auto count = profile_count.load();
        if (!count) return {};
        std::vector<std::uint64_t> samples(count);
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
        const auto* protected_audition = preview_hazard.load();
        std::erase_if(retired_previews, [protected_audition](const auto& candidate) {
            return candidate.get() != protected_audition;
        });
    }

    juce::AudioDeviceManager manager;

private:
    // One in-flight snapshot. The message timer polls completion and coalesces newer requests.
    struct Preparation {
        std::shared_ptr<const Project> source;
        PatternId pattern;
        unsigned rate;
        std::shared_ptr<const PlaybackPlan> result;
        std::exception_ptr failure;
        std::atomic<bool> done{};
        std::jthread worker; // Stop and join before destroying any borrowed fields.

        Preparation(std::shared_ptr<const Project> snapshot, PatternId id, unsigned hz, const DeviceCatalog& catalog)
            : source(std::move(snapshot)), pattern(id), rate(hz), worker([this, &catalog](std::stop_token token) {
                try {
                    result = std::make_shared<const PlaybackPlan>(pattern.value ?
                        prepare_pattern_playback(*source, pattern, rate, catalog, token) :
                        prepare_playback(*source, rate, catalog, token));
                } catch (...) { failure = std::current_exception(); }
                done.store(true);
            }) {}
    };
    std::unique_ptr<Preparation> pending;

    struct LivePlan {
        std::shared_ptr<const PlaybackPlan> schedule;
        MixPlan mix;
        std::uint64_t schedule_id;
        std::uint64_t loop_frames;
    };
    struct Audition { PreparedNote note; unsigned rate; };
    struct MixerRuntime {
        MixScratch scratch;
        std::array<StereoLevel, playback_max_tracks + 1> peaks{};
        std::array<StereoLevel, playback_max_tracks> from{}, target{};
        float master_from{}, master_target{};
        unsigned ramp_elapsed{}, ramp_frames{}, clip_frames{};
    };
    struct MeterStorage {
        std::array<std::atomic<std::uint64_t>, playback_max_tracks + 1> values{};
    };
    static_assert(std::atomic<const LivePlan*>::is_always_lock_free);
    static_assert(std::atomic<const Audition*>::is_always_lock_free);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::unique_ptr<MixerRuntime> mixer = std::make_unique<MixerRuntime>();
    std::unique_ptr<MeterStorage> meters = std::make_unique<MeterStorage>();
    std::atomic<std::uint64_t> meter_serial{}, meter_generation{~std::uint64_t{}}, meter_plan{~std::uint64_t{}};
    std::atomic<bool> master_clip{};
    std::shared_ptr<const Project> prepared, observed_project;
    Tick extent{};
    PatternId preview_pattern;
    unsigned prepared_rate{};
    std::unique_ptr<LivePlan> current;
    std::vector<std::unique_ptr<LivePlan>> retired;
    std::atomic<const LivePlan*> offered{nullptr}, hazard{nullptr};
    std::atomic<unsigned> device_rate{};
    std::atomic<bool> signal_seen{}, audition_seen{};
    std::atomic<std::uint64_t> device_info{};
    std::atomic<float> playback_peak{};
    const DeviceCatalog& devices;
    const bool silent;
    std::array<std::uint64_t, 4096> durations{};
    std::atomic<unsigned> profile_count{}, profile_late{};
    TransportCursor cursor;
    std::atomic<std::uint64_t> plan_id{};
    std::uint64_t used_request{~std::uint64_t{}}, used_plan{~std::uint64_t{}}, used_schedule{}, schedule_generation{}, frame{};
    bool attempted{}, device_failed{}, plan_failed{};
    juce::String last_error;
    std::unique_ptr<Audition> current_preview;
    std::vector<std::unique_ptr<Audition>> retired_previews;
    std::atomic<const Audition*> offered_preview{}, preview_hazard{};
    std::atomic<std::uint64_t> preview_serial{};
    std::uint64_t used_preview{}, discarded_preview{};
    std::uint64_t preview_frame{};

    bool has_output() const { return (device_info.load() >> 40) != 0; }

    void publish_preview(std::unique_ptr<Audition> preview) {
        if (current_preview) retired_previews.push_back(std::move(current_preview));
        current_preview = std::move(preview);
        preview_serial.fetch_add(1);
        offered_preview.store(current_preview.get());
        preview_serial.fetch_add(1);
        collect();
    }

    void publish(std::unique_ptr<LivePlan> plan, bool reuse = false) {
        // Reserve before transferring ownership. Publication and reclamation run on the message thread.
        if (current) retired.push_back(std::move(current));
        current = std::move(plan);
        plan_id.fetch_add(1);
        offered.store(current.get());
        cursor.control([reuse](auto& p) { ++p.generation; if (!reuse) p.processed = false; });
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
        used_schedule = 0;
        discarded_preview = preview_serial.load();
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
        int second = first + 1;
        while (second < channels && outputs[second] == nullptr) ++second;
        std::span<float> right = second < channels ? std::span(outputs[second], output.size()) : std::span<float>{};
        const auto position = cursor.read();
        if (position.mode == TransportMode::playing) {
            const auto serial = plan_id.load();
            if ((serial & 1u) == 0) {
                const auto* plan = offered.load();
                hazard.store(plan);
                if (plan && offered.load() == plan && plan_id.load() == serial && plan->schedule->rate == device_rate.load())
                    render_block(*plan, output, right, serial, position);
                hazard.store(nullptr);
            }
        }
        render_audition(output, right);
        for (auto channel : {output, right})
            for (auto& sample : channel) sample = silent ? 0.0f : std::clamp(sample, -1.0f, 1.0f);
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

    void render_audition(std::span<float> output, std::span<float> right) noexcept {
        const auto rate = device_rate.load();
        if (rate == 0) return;
        const auto request = preview_serial.load();
        if ((request & 1u) != 0 || request == discarded_preview) return;
        const auto* preview = offered_preview.load();
        if (!preview) return;
        preview_hazard.store(preview);
        if (offered_preview.load() != preview || preview_serial.load() != request || preview->rate != rate) {
            preview_hazard.store(nullptr);
            return;
        }
        if (request != used_preview) {
            used_preview = request;
            preview_frame = 0;
        }
        bool nonzero = false;
        std::array<float, playback_block> scratch;
        for (std::size_t offset = 0; offset < output.size() && preview_frame < preview->note.frames;) {
            const auto count = std::min({output.size() - offset, scratch.size(),
                                         static_cast<std::size_t>(preview->note.frames - preview_frame)});
            auto block = std::span(scratch).first(count);
            std::ranges::fill(block, 0.0f);
            preview->note.add(preview_frame, block);
            if (preview_serial.load() != request) break;
            for (std::size_t i = 0; i < count; ++i) {
                output[offset + i] += block[i];
                if (!right.empty()) right[offset + i] += block[i];
                nonzero |= std::abs(block[i]) > 0.001f;
            }
            preview_frame += count;
            offset += count;
        }
        preview_hazard.store(nullptr);
        if (silent && nonzero) audition_seen.store(true);
    }

    void render_block(const LivePlan& live, std::span<float> output, std::span<float> right, std::uint64_t serial,
                      TransportPosition position) noexcept {
        const auto& plan = *live.schedule;
        const auto channels = plan.tracks.size();
        auto& work = *mixer;
        const auto request = position.generation;
        const auto same_schedule = used_schedule == live.schedule_id;
        if (request != used_request || serial != used_plan) {
            if (!same_schedule || !position.processed) {
                frame = plan.timing.frame(std::min(position.tick, plan.length)).value;
                for (auto& lane : plan.processors) lane->next = ~std::uint64_t{};
            }
            used_request = request;
        }
        if (serial != used_plan) {
            const auto t = work.ramp_frames != 0
                ? static_cast<float>(work.ramp_elapsed) / static_cast<float>(work.ramp_frames) : 1.0f;
            for (std::size_t i = 0; i < channels; ++i) {
                work.from[i] = same_schedule ?
                    StereoLevel{std::lerp(work.from[i].left, work.target[i].left, t),
                                std::lerp(work.from[i].right, work.target[i].right, t)} : live.mix.tracks[i];
                work.target[i] = live.mix.tracks[i];
            }
            work.master_from = same_schedule ? std::lerp(work.master_from, work.master_target, t) : live.mix.master;
            work.master_target = live.mix.master;
            work.ramp_frames = same_schedule ? std::max(1u, plan.rate / 200) : 0;
            work.ramp_elapsed = 0;
            used_plan = serial;
            used_schedule = live.schedule_id;
        }
        auto peaks = std::span(work.peaks).first(channels + 1);
        std::ranges::fill(peaks, StereoLevel{});
        std::array<float, playback_block> mono_right{};
        auto next_frame = frame;
        for (std::size_t offset = 0; offset < output.size();) {
            if (live.loop_frames && next_frame >= live.loop_frames) next_frame = 0;
            auto count = std::min(playback_block, output.size() - offset);
            if (live.loop_frames) count = static_cast<std::size_t>(std::min<std::uint64_t>(count, live.loop_frames - next_frame));
            auto l = output.subspan(offset, count);
            auto r = right.empty() ? std::span(mono_right).first(count) : right.subspan(offset, count);
            mix_stereo(plan, live.mix, next_frame, l, r, work.scratch, peaks,
                {std::span(work.from).first(channels), work.master_from, work.ramp_elapsed, work.ramp_frames});
            work.ramp_elapsed = std::min(work.ramp_frames, work.ramp_elapsed + static_cast<unsigned>(count));
            for (std::size_t i = 0; i < count; ++i) {
                peaks.back().left = std::max(peaks.back().left, std::abs(l[i]));
                peaks.back().right = std::max(peaks.back().right, std::abs(r[i]));
                if (right.empty()) l[i] = (l[i] + r[i]) * 0.5f;
            }
            offset += count;
            next_frame += count;
        }
        next_frame = live.loop_frames ? next_frame % live.loop_frames : std::min(plan.frames, next_frame);
        if (plan_id.load() != serial ||
            !cursor.publish(position, playback_tick(plan, next_frame), !live.loop_frames && next_frame == plan.frames)) {
            // A stale block is silent, but retained DSP already consumed its input.
            // A seek or schedule change explicitly resets the cursor on the next block.
            if (!plan.processors.empty()) frame = next_frame;
            std::ranges::fill(output, 0.0f);
            std::ranges::fill(right, 0.0f);
            return;
        }
        frame = next_frame;
        meter_serial.fetch_add(1);
        const auto same_reading = meter_plan.load() == serial && meter_generation.load() == request;
        const auto decay = same_reading ?
            std::exp(-static_cast<float>(output.size()) / (0.25f * static_cast<float>(plan.rate))) : 0.0f;
        if (!same_reading) work.clip_frames = 0;
        if (peaks.back().left > 1.0f || peaks.back().right > 1.0f) work.clip_frames = plan.rate;
        else work.clip_frames -= static_cast<unsigned>(std::min<std::size_t>(work.clip_frames, output.size()));
        master_clip.store(work.clip_frames != 0, std::memory_order_relaxed);
        for (std::size_t i = 0; i < peaks.size(); ++i) {
            const auto prior = meters->values[i].load(std::memory_order_relaxed);
            const auto envelope = [decay](float peak, std::uint32_t bits) {
                const auto falling = decay * std::bit_cast<float>(bits);
                return std::max(peak, falling >= 0.001f ? falling : 0.0f);
            };
            const auto l = envelope(peaks[i].left, static_cast<std::uint32_t>(prior));
            const auto r = envelope(peaks[i].right, static_cast<std::uint32_t>(prior >> 32));
            meters->values[i].store(std::bit_cast<std::uint32_t>(l) |
                (std::uint64_t(std::bit_cast<std::uint32_t>(r)) << 32), std::memory_order_relaxed);
        }
        meter_plan.store(serial);
        meter_generation.store(request);
        meter_serial.fetch_add(1);
        if (silent) {
            const auto peak = std::min(1.0f, std::max(peaks.back().left, peaks.back().right));
            playback_peak.store(peak);
            if (peak > 0.001f) signal_seen.store(true);
        }
    }
};

} // namespace kj::ui
