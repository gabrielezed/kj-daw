#pragma once

#include <kj/mix_pool.hpp>
#include <kj/playback.hpp>
#include <kj/render.hpp>
#include "MidiPorts.hpp"
#include "DeviceHosting.hpp"
#include "LiveInput.hpp"
#include "../core/Text.hpp"
#include <kj/session.hpp>
#include <kj/spectrum.hpp>
#include <kj/transport_state.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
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
        : devices(catalog), silent(verify_silently) {
        mixer->scratch.realtime = true;
        midi.inputs.context = &midi.outputs;
        midi.inputs.forward = [](void* context, TrackId id, ProcessorEvent event) noexcept {
            static_cast<MidiOutputs*>(context)->live(id, event);
        };
        manager.addAudioCallback(this);
    }
    ~Transport() override {
        begin_shutdown();
        pending.reset(); // Its worker reads the cursor.
        preview_job.reset(); // Its worker uses the disk reader.
    }

    ProcessorDomain& domain() noexcept { return processors; }
    // Copies the live input of one processor insert for its open editor. Read on the message thread.
    EffectTap& effect_tap() noexcept { return *tap; }
    unsigned output_rate() const noexcept { return device_rate.load(); }

    // ENGINE-001 phase 2: opt-in live multicore playback (ADR-150). Computer setting, off by default.
    struct MulticoreStatus {
        bool enabled{};
        unsigned workers{};
        std::uint64_t scheduledBlocks{}, serialBlocks{}, deadlineFallbacks{}, deadlineMisses{};
        std::uint64_t helperNodes{}, callerNodes{};
        unsigned priorityFailures{};
    };
    bool multicore_enabled() const noexcept { return multicore_live.load(std::memory_order_acquire); }
    void set_multicore_enabled(bool enabled) {
        if (closing) return;
        if (enabled) {
            if (!live_pool) {
                MixPoolOptions options;
                options.workers = live_worker_count();
                options.realtime_priority = true;
                options.active_spin = std::chrono::microseconds{250};
                live_pool = std::make_unique<MixPool>(options);
                live_pool_pointer.store(live_pool.get(), std::memory_order_release);
            }
            if (!multicore_live.exchange(true, std::memory_order_acq_rel) && prepared) ++requested;
        } else {
            multicore_live.store(false, std::memory_order_release);
        }
    }
    MulticoreStatus multicore_status() const noexcept {
        MulticoreStatus result;
        result.enabled = multicore_live.load(std::memory_order_acquire);
        const auto* pool = live_pool_pointer.load(std::memory_order_acquire);
        result.serialBlocks = live_serial_blocks.load(std::memory_order_relaxed);
        if (pool) {
            const auto values = pool->stats();
            if (result.enabled) result.workers = pool->workers();
            result.scheduledBlocks = values.scheduledBlocks;
            result.deadlineFallbacks = values.deadlineFallbacks;
            result.helperNodes = values.helperNodes;
            result.callerNodes = values.callerNodes;
            result.priorityFailures = values.priorityFailures;
            // MixPool serialBlocks counts blocks that took its direct serial path (threshold or
            // insufficient workspace); Transport counts blocks rendered with no pool at all.
            result.serialBlocks += values.serialBlocks;
        }
        result.deadlineMisses = profile_late.load(std::memory_order_relaxed);
        return result;
    }

    MidiPorts midi;
    // Prepares the selected instrument before the first typed key.
    void arm_typing() noexcept { typing_active = true; }
    void play_key(unsigned pitch, unsigned velocity, const std::shared_ptr<const Project>& project, TrackId selected) {
        typing_active = true;
        service_midi(project, selected);
        auto stamp = midi_time();
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
        if (verify_stamp) stamp = verify_stamp;
#endif
        if (!midi.inputs.queues[0].push({stamp, 1, {0, pitch, velocity, 0, velocity != 0}}))
            midi.inputs.overload.store(true);
    }

    void service_midi(const std::shared_ptr<const Project>& project, TrackId selected) {
        if (closing) return;
        const auto found = std::ranges::find(project->tracks, selected, &Track::id);
        const auto valid = found != project->tracks.end() && (!audio_only(found->instrument) || !found->midi_output.device.empty());
        const auto& route = found != project->tracks.end() ? found->midi : MidiRoute{};
        const bool sending = midi.outputs.sync(project);
        if (sending && !has_output() && !attempted) open();
        const auto enabled = midi.sync(route);
        if (!enabled && !typing_active && !live_monitor) return;
        if ((enabled || typing_active) && !has_output() && !attempted) open();
        const auto epoch = device_epoch.load();
        const auto rate = device_rate.load();
        if (played != selected || played_route != route || live_monitor_epoch != epoch ||
            played_type != (valid ? found->instrument.type : std::string{})) {
            midi.inputs.reset();
            played = selected;
            played_route = route;
            played_type = valid ? found->instrument.type : std::string{};
            live_monitor_epoch = epoch;
            if (live_monitor) {
                live_monitor->retire.store(true);
                live_monitor->worker.request_stop();
            }
        }
        // Rebuild edited settings at the next key gap. Unrelated commits,
        // including new notes and clips, leave the live_monitor running.
        if (valid && live_monitor && !live_monitor->retire.load() && live_monitor->source != project) {
            const auto& prior = *live_monitor->source;
            const auto old = std::ranges::find(prior.tracks, selected, &Track::id);
            if (old == prior.tracks.end() || old->instrument != found->instrument || prior.groups != project->groups ||
                prior.master_gain != project->master_gain || prior.master_inserts != project->master_inserts ||
                !std::ranges::equal(prior.tracks, project->tracks, [](const Track& a, const Track& b) {
                    return a.id == b.id && a.mix == b.mix && a.parent == b.parent && a.output == b.output &&
                           a.sends == b.sends && a.inserts == b.inserts && a.automation == b.automation;
                })) {
                if (live_monitor->reported) live_monitor->retire.store(true);
                else live_monitor->refresh.store(true);
            }
            live_monitor->source = project;
        }
        if (live_monitor && live_monitor->done.load()) {
            if (live_monitor->retire.load()) {
                if (!rate || live_monitor->epoch != epoch || offered_live_monitor.load() == nullptr) {
                    offered_live_monitor.store(nullptr);
                    if (live_monitor_hazard.load() != live_monitor.get()) live_monitor.reset();
                }
            } else if (live_monitor->result) {
                offered_live_monitor.store(live_monitor.get());
            } else if (!live_monitor->reported) {
                live_monitor->reported = true;
                midi.inputs.missing.store(true);
            }
        }
        if (!live_monitor && rate && valid && (enabled || typing_active))
            live_monitor = std::make_unique<LiveMonitorJob>(project, selected, rate, devices, processors, epoch);
        discard_midi.store(!valid || (live_monitor && live_monitor->reported));
    }
    // Times that the disk did not deliver a recording in time since the last call.
    unsigned take_disk_misses() noexcept { return disk.take_misses(); }

    void begin_shutdown() {
        if (closing) return;
        closing = true;
        hosts.clear();
        monitor_hosts.clear();
        stop();
        if (pending) pending->worker.request_stop();
        if (live_monitor) live_monitor->worker.request_stop();
        if (monitor_job) monitor_job->worker.request_stop();
        manager.removeAudioCallback(this);
        if (live_pool) {
            multicore_live.store(false, std::memory_order_release);
            live_pool_pointer.store(nullptr, std::memory_order_release);
            live_pool->request_stop();
            live_pool.reset();
        }
        offered_live_monitor.store(nullptr);
        if (live_monitor && live_monitor->done.load()) live_monitor.reset();
        end_take_now();
        probe.publish({});
        monitor.publish({});
        publish({});
        collect();
    }

    bool drained() {
        service_clear();
        processors.service();
        collect();
        if (pending && pending->done.load()) pending.reset();
        if (preview_job && preview_job->done.load()) preview_job.reset();
        if (closing && live_monitor && live_monitor->done.load()) live_monitor.reset();
        if (monitor_job && monitor_job->done.load()) monitor_job.reset();
        return closing && hosts.drained() && monitor_hosts.drained() && !live_monitor && !pending && !monitor_job && !preview_job && !processors.outstanding();
    }

    bool pending_play() const { return intent && intent_epoch == device_epoch.load(); }
    void cancel_intent() { intent = false; intent_grant.clear(); }
    void bind_intent(std::string grant) { intent_grant = std::move(grant); }
    void revoke_intent(std::string_view grant) { if (intent_grant == grant) cancel_intent(); }
    void revision(std::uint64_t value) {
        if (value != source_revision) {
            source_revision = value;
            ++requested;
        }
    }
    std::uint64_t active_revision() const { return current && !parameter_preview() ? current->revision : 0; }
    bool parameter_preview() const { return previewing || editing; }
    std::uint64_t requested_generation() const { return requested; }
    std::uint64_t active_generation() const { return current ? current->generation : 0; }
    std::uint64_t output_generation() const { return device_epoch.load(); }
    const char* preparation_status() const {
        // #116: the device opens on demand, so an idle session has not tried yet and nothing is wrong.
        if (!device_rate.load()) return attempted ? "device-unavailable" : "device-not-opened";
        if (plan_failed) return "failed";
        if (prepared != observed_project || prepared_epoch != device_epoch.load() ||
            (current && current->generation != requested)) return "preparing";
        return unavailable_tracks() ? "unavailable" : plan_ready() ? "ready" : "empty";
    }

    // Message thread only. Inspect immutable activation metadata, never the running plug-in.
    struct EffectTiming { std::uint64_t insert{}, chain{}; };
    std::optional<EffectTiming> effect_timing(const Project& project, std::uint64_t owner, SlotId slot) const {
        if (!plan_ready() || prepared.get() != &project) return {};
        EffectTiming result;
        bool found = false;
        for (const auto& lane : current->schedule->effect_lanes) {
            if (lane->owner != owner) continue;
            result.chain += lane->latency;
            if (lane->slot == slot) {
                result.insert = lane->latency;
                found = true;
            }
        }
        if (!found) return {};
        return result;
    }

    // Withdraw the whole schedule. The last publication handle transfers the request
    // to retirement only after the callback hazard has cleared.
    std::shared_ptr<const ProcessorCapture> capture(TrackId track) {
        if (!plan_ready() || parameter_preview()) return {};
        const auto& schedule = *current->schedule;
        for (const auto& item : schedule.processors) {
            if (schedule.tracks[item.channel] != track) continue;
            const auto& lane = item.lane;
            if (!lane->instance || (lane->monitor && lane->monitor->fault.load() != ProcessorFault::none)) return {};
            auto receipt = std::make_shared<ProcessorCapture>();
            receipt->generation = ++requested;
            lane->capture = receipt;
            pause();
            prepared.reset();
            publish({});
            return receipt;
        }
        return {};
    }
    std::shared_ptr<const DeviceState> captured(const ProcessorCapture& receipt) const {
        return receipt.complete.load() && receipt.generation == requested && !closing &&
               observed_epoch == device_epoch.load() ? receipt.state : nullptr;
    }

    bool attempted_open() const { return attempted; }
    bool open() {
        if (closing) return false;
        attempted = true;
        if (has_output()) return true;
        // The last chosen audio system, device, channels, rate and buffer, falling back to the default device.
        auto chosen = device_state ? std::make_unique<juce::XmlElement>(*device_state) : nullptr;
        if (chosen && !want_inputs) {
            // The inputs wait until the musician asks for them.
            chosen->removeAttribute("audioInputDeviceName");
            chosen->removeAttribute("audioDeviceInChans");
        }
        last_error = manager.initialise(want_inputs ? static_cast<int>(max_recording_input) : 0, 2, chosen.get(), true);
        device_failed = last_error.isNotEmpty() || !has_output();
        if (device_failed && last_error.isEmpty()) last_error = "No active audio output";
        return !device_failed;
    }

    // --- Recording and live input (AUDIO-005, ADR-101). Message thread.

    // Opens the inputs beside the output, all of them, so that the numbers of a project mean the same inputs everywhere.
    bool open_inputs() {
        want_inputs = true;
        if (!open()) return false;
        if (input_count()) return true;
        auto* type = manager.getCurrentDeviceTypeObject();
        auto setup = manager.getAudioDeviceSetup();
        const auto before = setup;
        if (type && setup.inputDeviceName.isEmpty()) {
            const auto chosen = chosen_input();
            setup.inputDeviceName = type->getDeviceNames(true).contains(chosen) ? chosen : input_beside(*type, setup.outputDeviceName);
        }
        if (setup.inputDeviceName.isEmpty()) {
            last_error = "This audio system has no input";
            return false;
        }
        setup.useDefaultInputChannels = false;
        setup.inputChannels.clear();
        setup.inputChannels.setRange(0, static_cast<int>(max_recording_input), true);
        // An input that KJ finds by itself is not a choice, so KJ goes on following the default device.
        last_error = manager.setAudioDeviceSetup(setup, false);
        if (last_error.isEmpty() && input_count()) return true;
        const auto reason = last_error.isNotEmpty() ? last_error : juce::String("The input did not open");
        manager.setAudioDeviceSetup(before, false);
        last_error = reason;
        return false;
    }
    // Whether the inputs open together with the output from now on.
    void use_inputs(bool value) { want_inputs = value; }
    bool uses_inputs() const { return want_inputs; }
    // The device that the musician chose, with the input that waits when only the output is open.
    void remember_device() {
        auto next = manager.createStateXml();
        if (const auto input = chosen_input(); next && !want_inputs && input.isNotEmpty() &&
            next->getStringAttribute("deviceType") == device_state->getStringAttribute("deviceType") &&
            next->getStringAttribute("audioOutputDeviceName") == device_state->getStringAttribute("audioOutputDeviceName"))
            next->setAttribute("audioInputDeviceName", input);
        device_state = std::move(next);
    }
    juce::String chosen_input() const { return device_state ? device_state->getStringAttribute("audioInputDeviceName") : juce::String(); }
    // The input that shares its clock with an output: the same device where there is one.
    static juce::String input_beside(juce::AudioIODeviceType& type, const juce::String& output) {
        if (!type.hasSeparateInputsAndOutputs()) return output;
        const auto names = type.getDeviceNames(true);
        if (names.contains(output)) return output;
        return names[std::max(0, type.getDefaultDeviceIndex(true))];
    }
    unsigned input_count() const { return device_inputs.load(); }
    juce::StringArray input_names() const {
        auto* active = manager.getCurrentAudioDevice();
        return active ? active->getInputChannelNames() : juce::StringArray{};
    }
    float input_level(unsigned input) const { return input && input <= input_count() ? input_levels.at(input - 1) : 0.0f; }

    // From handing a sample to the device until the answer arrives. A driver only reports what it knows, so a value measured
    // through a cable takes its place.
    std::int64_t round_trip() const { return measured_round_trip ? *measured_round_trip : device_round_trip.load(); }
    std::int64_t reported_round_trip() const { return device_round_trip.load(); }
    std::optional<std::int64_t> measured_round_trip;
    juce::String probe_message; // What the last measurement said.
    std::int64_t recording_offset{}; // Frames, added to the round trip by the musician.
    std::atomic<bool> metronome{};

    // Names the device, rate and buffer that a measurement belongs to. Empty without a device.
    juce::String device_key() const {
        auto* active = manager.getCurrentAudioDevice();
        if (!active) return {};
        const auto setup = manager.getAudioDeviceSetup();
        return manager.getCurrentAudioDeviceType() + "|" + setup.inputDeviceName + "|" + setup.outputDeviceName + "|" +
               juce::String(active->getCurrentSampleRate(), 0) + "|" + juce::String(active->getCurrentBufferSizeSamples());
    }

    struct MidiPass {
        MidiCapture capture;
        TrackId track;
        PatternId pattern;
        Tick start, length;
        TempoIndex timing;
        std::uint64_t epoch;
        bool started{};
        std::atomic<std::uint64_t> cutoff{};
        std::atomic<bool> drained{};
    };
    bool count_in{};
    RecordingMode recording_mode{}; // Of the next audio take.
    bool counting() const { return lead.current() && !lead.current()->done.load(); }
    const MidiPass* midi_pass() const { return pass.get(); }

    void record_midi(const std::shared_ptr<const Project>& project, TrackId selected) {
        if (closing || recording()) return;
        const auto track = std::ranges::find(project->tracks, selected, &Track::id);
        if (track == project->tracks.end() || (audio_only(track->instrument) && track->midi_output.device.empty()))
            throw Error(ErrorCode::invalid, "Choose an instrument or MIDI output to record MIDI.");
        if (!open()) throw Error(ErrorCode::io, "No audio output for MIDI recording. Choose an output in Settings > Audio.");
        pause();
        cancel_audition();
        typing_active = true;
        service_midi(project, selected);
        const auto rate = device_rate.load();
        const auto* pattern = find_pattern(*project, preview_pattern);
        if (pattern) seek({});
        const auto start = position();
        const TempoPoint tempo{{1}, {}, loop ? loop->milli_bpm : 120000};
        auto timing = pattern ? TempoIndex({&tempo, 1}, rate) : TempoIndex(project->tempos, rate);
        pass.reset(new MidiPass{MidiCapture{}, selected, preview_pattern, start, pattern ? pattern->length : Tick{},
                                std::move(timing), device_epoch.load()});
        if (!pattern) extension = pass->timing.tick({pass->timing.frame(start).value + longest_take_frames(1)});
        observed_project.reset();
        prepared.reset();
        update(project);
    }

    std::shared_ptr<MidiPass> finished_midi() {
        if (!pass || !pass->started || running()) return {};
        if (pass->cutoff.load() && !pass->drained.load()) {
            if (pass->epoch == device_epoch.load() && midi_time() < drain_deadline) return {};
            midi.inputs.reset();
        }
        if (writing.current()) writing.publish({});
        writing.collect();
        if (writing.busy()) return {};
        lead.publish({});
        drop_request();
        return std::exchange(pass, {});
    }

    enum class RecordingState { idle, preparing, recording, finishing };
    RecordingState recording_state() const {
        if (pass) return !pass->started ? RecordingState::preparing :
            running() ? RecordingState::recording : RecordingState::finishing;
        if (recording_request) return RecordingState::preparing;
        if (!take.current()) return RecordingState::idle;
        return running() ? RecordingState::recording : RecordingState::finishing;
    }
    bool recording() const { return recording_state() != RecordingState::idle; }
    // Of the take that runs or waits for playback.
    RecordingPlan recording_plan() const { return take.current() || recording_request ? recording_scope : RecordingPlan{}; }
    // Which pass of a loop the musician plays now, from 1. Zero without one.
    std::uint64_t recording_pass() const {
        const auto* running_take = take.current();
        if (!running_take || !running_take->loop || !running_take->recorder.started()) return 0;
        const auto played = static_cast<std::int64_t>(running_take->recorder.frames()) - running_take->delay;
        return 1 + static_cast<std::uint64_t>(std::max<std::int64_t>(0, played)) / running_take->loop;
    }
    std::uint64_t recorded_frames() const { return pass ? pass->capture.end.load() : take.current() ? take.current()->recorder.frames() : 0; }
    Tick recording_origin() const { return pass ? pass->start : take.current() ? take.current()->origin : recording_request ? recording_request->origin : Tick{}; }

    // Records every armed track while the arrangement plays. Throws when it cannot start. A free take begins at the playhead with
    // the first sound of the arrangement, as soon as playback is prepared. A punch plays up to one bar before its range and one
    // second after it. A loop repeats its range until the musician stops.
    void record(const std::shared_ptr<const Project>& project, const std::filesystem::path& folder, const std::string& stem,
                RecordingPlan scope = {}) {
        if (closing || recording()) return;
        TakeRecorder::Options options{folder, stem, 0, {}};
        unsigned widest = 1;
        for (const auto& track : project->tracks) {
            if (!track.input.first || !track.input.armed) continue;
            options.sources.push_back({track.id.value, track.input.first - 1, track.input.channels});
            widest = std::max(widest, track.input.channels);
        }
        if (options.sources.empty()) throw Error(ErrorCode::invalid, "Arm a track to record: choose its input and light its R lamp.");
        if (!open_inputs()) throw Error(ErrorCode::io, last_error.toStdString());
        for (const auto& source : options.sources)
            if (source.first + source.channels > input_count())
                throw Error(ErrorCode::invalid, "The audio device has " + std::to_string(input_count()) + " inputs. An armed track uses input " +
                                                    std::to_string(source.first + source.channels));
        if (preview_pattern.value) stop();
        else pause();
        cancel_audition();
        options.rate = device_rate.load();
        auto start = position();
        const TempoIndex timing(project->tempos, options.rate);
        if (scope.mode == RecordingMode::free) {
            // Playback goes on for as long as the longest take, over the end of the arrangement.
            extension = timing.tick({timing.frame(start).value + longest_take_frames(widest)});
        } else {
            const auto first = timing.frame(scope.from).value, last = timing.frame(scope.to).value;
            if (scope.mode == RecordingMode::loop) {
                if (last - first < options.rate / 2) throw Error(ErrorCode::invalid, "A loop needs at least half a second. Select more on the ruler.");
                extension = scope.to;
                start = scope.from;
            } else {
                if (last - first > longest_take_frames(widest)) throw Error(ErrorCode::invalid, "The range is longer than the longest take. Select a shorter range on the ruler.");
                const auto late = static_cast<std::uint64_t>(std::max<std::int64_t>(0, round_trip() + recording_offset));
                extension = timing.tick({last + late + 2 * std::uint64_t{options.rate}});
                if (start >= scope.from) start = {std::max<std::int64_t>(0, scope.from.value - MeterIndex(project->meters).position(scope.from).meter.bar_ticks())};
            }
        }
        // Playback may begin where the arrangement ends.
        extent = std::max(extent, *extension);
        seek(start);
        recording_scope = std::move(scope);
        heard_source = project;
        recording_request = std::make_unique<Request>(Request{std::move(options), start, device_epoch.load()});
        prepared.reset();
        ++requested;
        update(project);
        if (plan_failed) {
            const auto reason = last_error.toStdString();
            drop_request();
            recording_failure.clear();
            throw Error(ErrorCode::invalid, reason.empty() ? "Playback could not be prepared" : reason);
        }
    }

    // The files of a take that ended. The project can then play it. Call it with every service.
    std::optional<FinishedTake> finished_take() {
        auto* running_take = take.current();
        if (!running_take || !running_take->recorder.ready()) return {};
        if (running()) pause();
        const auto& recorder = running_take->recorder;
        FinishedTake result{recorder.takes(), running_take->origin, running_take->delay, running_take->rate, recorder.written(), recorder.lost(),
                            0, recorder.reached_limit(), recorder.failure(), recording_scope, running_take->began.load(), running_take->loop,
                            recorder.completed()};
        if (const auto now = device_dropouts(); now >= 0 && running_take->dropouts >= 0) result.dropouts = std::max(0, now - running_take->dropouts);
        take.publish({});
        drop_request();
        return result;
    }
    // Ends a take without waiting for the audio thread, before a project closes. The files are complete afterwards.
    void end_take_now() {
        drop_request();
        auto* running_take = take.current();
        if (!running_take) return;
        pause();
        take_paused.store(true);
        // The callback that may hold the take ends within one block. A stopped device holds nothing.
        for (int i = 0; i < 2000 && take_used.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        running_take->recorder.conclude(0);
        for (int i = 0; i < 10'000 && !running_take->recorder.ready(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        take_paused.store(false);
    }

    // Plays the test sound on the first output and listens on one input.
    bool measure_round_trip(unsigned input) {
        if (recording() || !open_inputs() || !input || input > input_count()) return false;
        stop();
        probe.publish(std::make_unique<RunningProbe>(device_rate.load(), input - 1));
        probe_epoch = device_epoch.load();
        return true;
    }
    bool measuring() const { return probe.current() != nullptr; }
    struct ProbeResult { std::optional<MeasuredLatency> latency; juce::String failure; };
    std::optional<ProbeResult> probe_result() {
        auto* job = probe.current();
        if (!job) return {};
        if (!job->heard.load()) {
            if (probe_epoch == device_epoch.load()) return {};
            probe.publish({});
            return ProbeResult{{}, "The audio device changed during the measurement"};
        }
        if (!job->worker.joinable()) {
            job->worker = std::jthread([job] {
                try { job->result = job->probe.measure(); }
                catch (const std::exception& error) { job->failure = error_text(error); }
                job->done.store(true);
            });
            return {};
        }
        if (!job->done.load()) return {};
        ProbeResult result{job->result, job->failure};
        probe.publish({});
        return result;
    }

    // Effects that a monitored track is heard without, because they are too slow to play through.
    const std::vector<LatentInsert>& monitoring_skipped() const { return monitor_skipped; }
    bool monitoring() const { return monitor.current() != nullptr; }

    std::uint64_t schedule_count() const { return schedule_generation; }

    bool deliver(TrackId track, const Project& source, std::string_view id, ParameterValue value) {
        if (id.empty()) { cancel_parameter_preview(); return false; }
        if (!plan_ready() || prepared.get() != &source || closing) return false;
        const auto& schedule = *current->schedule;
        if (const auto heard = hosts.preview(track.value, {}, schedule, current->mix, id, value)) {
            editing |= *heard;
            return *heard;
        }
        for (const auto& item : schedule.processors)
            if (schedule.tracks[item.channel] == track) {
                const auto& lane = item.lane;
                if (!lane->instance || (lane->monitor && lane->monitor->fault.load() != ProcessorFault::none)) return false;
                // Even a rejected delivery may already have touched the controller.
                previewing = true;
                if (lane->instance->deliver(id, value)) return true;
                cancel_parameter_preview();
                return false;
            }
        return false;
    }

    // ADR-067: plays a value of an effect that is edited in place before it commits. An empty ID takes the values back.
    bool deliver(std::uint64_t channel, SlotId slot, const Project& source, std::string_view id, const ParameterValue& value) {
        if (id.empty()) { cancel_parameter_preview(); return false; }
        if (auto* live = monitor.current(); live && slot.value && monitor_source.get() == &source && !closing)
            if (const auto heard = monitor_hosts.preview(channel, slot, *live->schedule, live->mix, id, value); heard && *heard) monitor_editing = true;
        if (!slot.value || !plan_ready() || prepared.get() != &source || closing) return false;
        const auto heard = hosts.preview(channel, slot, *current->schedule, current->mix, id, value).value_or(false);
        editing |= heard;
        return heard;
    }
    // ADR-067: a control for the listener. It changes no project, render or export.
    bool listen(std::uint64_t channel, SlotId slot, const ParameterDescriptor& control, const ParameterValue& value) {
        return hosts.listen(channel, slot, current ? current->schedule.get() : nullptr, control, value);
    }
    std::vector<DeviceParameter> listening(std::uint64_t channel, SlotId slot) const { return hosts.listening(channel, slot); }
    // The running effects. Hold them only while their readings are copied.
    std::span<const std::shared_ptr<ProcessorLane>> effect_lanes() const {
        return current && current->schedule ? std::span<const std::shared_ptr<ProcessorLane>>(current->schedule->effect_lanes)
                                            : std::span<const std::shared_ptr<ProcessorLane>>{};
    }
    // ADR-072: the third-octave levels of each signal of a running effect over its last frames, about a sixth of a second at 48 kHz.
    // Empty while the effect does not run or has no signals.
    std::vector<std::array<float, third_octave_count>> spectra(const ProcessorLane& lane) const {
        std::vector<std::array<float, third_octave_count>> found;
        const auto* sounds = lane.instance ? lane.instance->signals() : nullptr;
        if (!sounds) return found;
        // Half of the ring, so the audio thread does not overtake the copy.
        Spectrum spectrum(sounds->rate(), static_cast<unsigned>(std::bit_width(sounds->depth())) - 2);
        std::vector<float> left(spectrum.frames()), right(spectrum.frames());
        for (std::size_t signal = 0; signal < sounds->signals(); ++signal) {
            const auto written = sounds->written();
            if (written < left.size() || !sounds->read(signal, written - left.size(), left, right)) return {};
            spectrum.measure(left, right);
            found.push_back(third_octaves(spectrum));
        }
        return found;
    }
    // The largest values of the last tenth of a second. Empty while the effect does not run or measures nothing.
    static std::optional<ReadingFeed::Values> recent_readings(const ProcessorLane& lane) {
        const auto* feed = lane.instance ? lane.instance->readings() : nullptr;
        std::optional<ReadingFeed::Values> result;
        if (!feed) return result;
        const auto end = feed->written();
        for (auto entry = end - std::min<std::uint64_t>(end, 10); entry < end; ++entry)
            if (const auto values = feed->read(entry)) {
                if (!result) result = values;
                else for (std::size_t i = 0; i < values->size(); ++i) (*result)[i] = std::max((*result)[i], (*values)[i]);
            }
        return result;
    }

    // Lets a level control be heard while it is dragged, before its one command commits. The audio
    // thread ramps to the previewed value; the project, the plan and the revision stay untouched.
    void preview_level(const Command& command) {
        using Target = LevelPreview::Target;
        if (closing || !current) return;
        const auto& mix = current->mix;
        const auto& tracks = current->schedule->tracks;
        const auto store = [&](Target target, std::size_t index, int value) {
            level_release = false;
            if (target == Target::master) {
                dragged_master = value;
                set_audition_level();
            }
            level_preview.store(pack_level(current->schedule_id, {target, static_cast<std::uint16_t>(index), value}));
        };
        const auto on_track = [&](TrackId id, Target target, int value) {
            const auto found = std::ranges::find(tracks, id);
            if (found != tracks.end()) store(target, static_cast<std::size_t>(found - tracks.begin()), value);
        };
        const auto group = [&](GroupId id) {
            return static_cast<std::size_t>(std::ranges::find(mix.groups, id, &GroupMix::id) - mix.groups.begin());
        };
        if (const auto* gain = std::get_if<SetTrackGain>(&command)) on_track(gain->track, Target::track_gain, gain->gain);
        else if (const auto* pan = std::get_if<SetTrackPan>(&command)) on_track(pan->track, Target::track_pan, pan->pan);
        else if (const auto* bus = std::get_if<SetGroupGain>(&command)) {
            if (const auto index = group(bus->group); index < mix.groups.size()) store(Target::group, index, bus->gain);
        } else if (const auto* master = std::get_if<SetMasterGain>(&command)) store(Target::master, 0, master->gain);
        else if (const auto* send = std::get_if<SetSendGain>(&command)) {
            for (std::size_t i = 0; i < mix.routes.size() && i < tracks.size(); ++i) {
                const auto& sends = mix.routes[i].sends;
                const auto found = std::ranges::find(sends, send->send, &SendRoute::id);
                if (found != sends.end()) store(Target::send, send_index(i, static_cast<std::size_t>(found - sends.begin())), send->gain);
            }
        } else if (const auto* item = std::get_if<SetRegionProperties>(&command)) {
            // Only the gain. Mute, reverse and colour wait for the commit.
            const auto& items = current->schedule->regions;
            const auto found = std::ranges::find(items, item->region, &PreparedRegion::id);
            if (found != items.end()) store(Target::item, static_cast<std::size_t>(found - items.begin()), item->gain);
        }
    }

    // Ends the gesture. The preview holds until the committed mix is published, so the level never jumps back.
    void end_level_preview() {
        level_release = true;
        settle_level_preview();
    }

    void cancel_parameter_preview() {
        if (std::exchange(monitor_editing, false) && monitor.current() && monitored)
            monitor_hosts.settle(*monitored, *monitor.current()->schedule, monitor.current()->mix, devices);
        // A device edited in place takes its committed values back and keeps playing.
        if (std::exchange(editing, false) && current && observed_project) hosts.settle(*observed_project, *current->schedule, current->mix, devices);
        if (!previewing) return;
        invalidate_schedule();
        publish({});
    }

    // Only for a single verified editor checkpoint. No publication or cursor change:
    // generation and revision are owner-only bookkeeping, never read by render_block.
    bool acknowledge_edit(const Project* prior, TrackId track, const DeviceParameter& edit,
                          std::shared_ptr<const Project> next, std::uint64_t revision_id) {
        if (!prior || prepared.get() != prior || !deliver(track, *prior, edit.id, edit.value)) return false;
        previewing = editing = false;
        hosts.acknowledge(*next, track);
        if (preview_job || queued_preview || (current_preview && current_preview->schedule)) cancel_audition();
        revision(revision_id);
        prepared = observed_project = std::move(next);
        current->generation = requested;
        current->revision = revision_id;
        return true;
    }

    void invalidate_schedule() {
        prepared.reset();
        ++requested;
    }

    std::vector<HostingRecord> hosting(const Project& project) const {
        if (observed_project.get() != &project) return {};
        const bool stable = current && prepared.get() == &project && current->generation == requested && !pending;
        return hosts.read(project, current ? current->schedule.get() : nullptr, pending != nullptr,
                            stable, current ? current->schedule_id : 0);
    }

    // ADR-103: how much of the callback the devices of the playing mix use. Message thread.
    std::optional<CpuLoad> load(std::uint64_t channel, SlotId slot) const { return hosts.load(channel, slot); }
    std::vector<LoadRecord> loads(const Project& project) const { return hosts.measured(project); }

    // Public runtime action shared by the workspace and the authorized live gateway.
    bool restart_device(const std::shared_ptr<const Project>& project, std::uint64_t channel, SlotId slot,
                        std::string_view type, std::uint64_t generation) {
        if (closing || !current || pending || project != prepared || current->generation != requested ||
            current->epoch != device_epoch.load()) return false;
        hosts.service(current->schedule.get(), project.get(), true);
        return hosts.restart(project, *current->schedule, devices, processors, channel, slot, type, generation);
    }

    void replace_workspace() {
        played = {};
        if (live_monitor) {
            live_monitor->retire.store(true);
            live_monitor->worker.request_stop();
        }
        end_take_now();
        take.publish({});
        hosts.clear();
        monitor_hosts.clear();
        if (monitor_job) monitor_job->worker.request_stop();
        monitor.publish({});
        monitored.reset();
        monitor_source.reset();
        ++requested;
        stop();
        if (pending) pending->worker.request_stop();
        prepared.reset();
        observed_project.reset();
        if (current) publish({});
    }

    // Message thread. Clears retained DSP history while the audio thread holds after a discontinuity.
    void service_clear() {
        const auto wanted = clear_wanted.load(std::memory_order_acquire);
        if (wanted == clear_done.load(std::memory_order_relaxed)) return;
        const auto* schedule = clear_schedule.load(std::memory_order_relaxed);
        // Only a plan this thread still owns can be in use. A reclaimed plan needs no clearing.
        const auto owned = [schedule](const std::unique_ptr<LivePlan>& plan) { return plan && plan->schedule.get() == schedule; };
        if (owned(current) || std::ranges::any_of(retired, owned)) {
            for (const auto& track : schedule->processors) try { track.lane->clear(); } catch (...) {}
            for (const auto& lane : schedule->effect_lanes) try { lane->clear(); } catch (...) {}
            clear_count.fetch_add(1, std::memory_order_relaxed);
        }
        clear_done.store(wanted, std::memory_order_release);
    }

    // Plug-in delay compensation of the published mix. Message thread.
    struct LatencyStatus {
        std::uint64_t latency{};
        const char* state{"idle"};
        std::uint64_t clears{}, timing_faults{};
    };
    LatencyStatus latency_status() const {
        const auto ready = plan_ready();
        constexpr std::array states{"presenting", "clearing", "warming"};
        const auto playing = observation().mode == TransportMode::playing;
        return {ready ? current->mix.latency : 0, ready && playing ? states[std::min(2u, compensation_state.load())] : "idle",
                clear_count.load(), timing_faults.load()};
    }

    // The applied compensation of the published schedule and mix. Message thread.
    struct LatencyReport {
        struct Send { std::uint64_t id, delay; };
        struct Track { std::uint64_t id, input, chain, output_delay; std::vector<Send> sends; };
        struct Group { std::uint64_t id, input, chain, output_delay; };
        struct Insert { std::uint64_t owner, slot, latency; };
        bool available{};
        unsigned rate{};
        std::uint64_t latency{}, master_input{}, master_chain{};
        std::vector<Track> tracks;
        std::vector<Group> groups;
        std::vector<Insert> inserts;
    };
    LatencyReport latency_report() const {
        LatencyReport report;
        if (!plan_ready()) return report;
        const auto& plan = *current->schedule;
        const auto& mix = current->mix;
        report = {true, plan.rate, mix.latency, mix.master_input_latency, mix.master_chain_latency, {}, {}, {}};
        for (std::size_t i = 0; i < mix.routes.size() && i < plan.tracks.size(); ++i) {
            const auto& route = mix.routes[i];
            report.tracks.push_back({plan.tracks[i].value, route.input_latency, route.chain_latency - route.input_latency, route.output_delay, {}});
            for (const auto& send : route.sends) report.tracks.back().sends.push_back({send.id.value, send.delay});
        }
        for (const auto& group : mix.groups)
            report.groups.push_back({group.id.value, group.input_latency, group.chain_latency, group.output_delay});
        for (const auto& lane : plan.effect_lanes) report.inserts.push_back({lane->owner, lane->slot.value, lane->latency});
        return report;
    }

    // ADR-122: the next project is another version of the song. When it is played, it takes over with the notes that
    // already sound. Off again when the version did not change after all.
    void expect_version(bool value = true) { version_expected = value; }
    // Time to start devices again that the plain handoff would keep. Beyond it, waiting costs more than a cut note.
    std::chrono::microseconds warm_startup{std::chrono::seconds(2)};

    void update(std::shared_ptr<const Project> project) {
        if (closing) return;
        if (current && current->changeover && current->changeover->done.load()) current->changeover->previous.reset();
        settle_level_preview();
        service_clear();
        hosts.service(current ? current->schedule.get() : nullptr, project.get(),
                        current && !pending && prepared == project && current->generation == requested &&
                        current->epoch == device_epoch.load());
        if (timing_halt.load(std::memory_order_acquire)) {
            // ADR-031: a processor changed its latency. Stop, rebuild the compensation from freshly
            // activated processors and report it. The audio thread stays silent until then.
            stop();
            timing_rebuild = true;
            prepared.reset();
            ++requested;
            timing_halt.store(false, std::memory_order_release);
        }
        const auto epoch = device_epoch.load();
        if (pass && (pass->epoch != epoch || played != pass->track || discard_midi.load() ||
                     pass->capture.full.load() || (pass->started && prepared != project))) pause();
        if (recording_request && recording_request->epoch != epoch) drop_request();
        if (auto* running_take = take.current(); running_take && running() && (running_take->recorder.ended() || running_take->recorder.failed()))
            pause();
        if (epoch != observed_epoch) {
            observed_epoch = epoch;
            ++requested;
            cancel_intent();
            if (preview_epoch != epoch && (preview_job || queued_preview || (current_preview && current_preview->schedule)))
                cancel_audition();
            prepared.reset();
            if (current) publish({});
        }
        const auto* pattern = find_pattern(*project, preview_pattern);
        if (!pattern && preview_pattern.value != 0) stop();
        if (observed_project != project) {
            if (version_expected) midi.outputs.reopen(plan_id.load());
            ++requested;
            if (observed_project && (preview_job || queued_preview || (current_preview && current_preview->schedule)))
                cancel_audition();
            observed_project = project;
            hosts.observe(*project, devices);
            extent = pattern ? pattern->length : playback_extent(*project);
            if (extension) extent = std::max(extent, *extension);
            if (pattern) loop = pattern_loop_tempo(*project, pattern->id, loop_playhead, chosen_tempo);
            cursor.control([&](auto& p) {
                if (p.tick <= extent) return;
                p.tick = extent;
                p.processed = false;
                if (p.mode == TransportMode::playing)
                    p.mode = extent.value == 0 ? TransportMode::stopped : TransportMode::ended;
            });
        }
        set_audition_level();
        const auto rate = device_rate.load();
        if (pending && (pending->generation != requested || pending->project != project ||
                        pending->pattern != preview_pattern || pending->rate != rate))
            pending->worker.request_stop();
        if (pending && pending->worker.get_stop_token().stop_requested() && pending->done.load())
            pending.reset();
        processors.service();
        finish_preview(epoch);
        service_monitor(project, rate, epoch);
        begin_requested_take();
        if (rate == 0 || (prepared == project && prepared_rate == rate && prepared_epoch == epoch &&
                          (!current || current->generation == requested))) return;
        // A version that is about to take over is heard first. Later edits follow it.
        if (current && current->changeover && !current->changeover->done.load() && running()) return;
        try {
            const auto same_output = current && !timing_rebuild && rate == prepared_rate && prepared;
            if (same_output) hosts.settle(*project, *current->schedule, current->mix, devices);
            // Another version of the project can sound while a take replaces some of its items. The take keeps the one it began with.
            const auto audible = recording_scope.heard && heard_source == project ? recording_scope.heard : project;
            const auto substitute = audible == project ? nullptr : audible;
            const auto reuse = same_output && current->loop == loop && planned_extension == extension &&
                (take.current() || prepared_substitute == substitute) &&
                std::ranges::equal(prepared->tracks, project->tracks, [&](const Track& a, const Track& b) {
                    // Automation of the instrument shapes prepared notes, so it belongs to the schedule.
                    return a.id == b.id && a.midi_output.device.empty() == b.midi_output.device.empty() &&
                           a.clips == b.clips && a.parent == b.parent && plays_into_parent(a) == plays_into_parent(b) &&
                           hosts.settled(*project, b.id.value, {}, *current->schedule).value_or(a.instrument == b.instrument) &&
                           a.regions == b.regions && same_instrument_automation(a, b, devices);
                }) && prepared->tempos == project->tempos && prepared->meters == project->meters &&
                prepared->sources == project->sources &&
                prepared->patterns == project->patterns && prepared->pattern_placements == project->pattern_placements &&
                same_audio_bindings(*prepared, *project) &&
                same_effect_lanes(*prepared, *project, [&](std::uint64_t channel, SlotId slot) {
                    return hosts.settled(*project, channel, slot, *current->schedule).value_or(false);
                }) &&
                keeps_automation(current->mix, *project) &&
                prepared->groups.size() == project->groups.size();
            // A take needs one unbroken schedule. Edits that would replace it are heard once the take has ended.
            if (take.current() && !reuse) return;
            if (!reuse && previewing) cancel_parameter_preview();
            const auto recording_track = pass ? pass->track : TrackId{};
            std::shared_ptr<const PlaybackPlan> schedule;
            std::optional<MixPlan> warmed;
            std::unique_ptr<Changeover> changeover;
            const auto warm = version_expected && !reuse && same_output && running() && !pattern && !extension && !substitute &&
                !recording_request && !take.current() && !pass && !counting() &&
                can_warm(*project, prepared->tempos == project->tempos && prepared->meters == project->meters);
            if (reuse) schedule = current->schedule;
            else if (warm || uses_processor_effects(*project, devices) || std::ranges::any_of(project->tracks, [this](const Track& track) {
                const auto* provider = devices.resolve(track.instrument);
                return provider && provider->create_processor;
            })) {
                if (!pending) {
                    hosts.observe(*project, devices);
                    // Unchanged devices keep running and move to the new schedule. A timing change needs fresh ones.
                    auto bindings = hosts.prepare(*project, current && !timing_rebuild ? &current->mix : nullptr, rate);
                    // A version starts devices of its own, because the running ones play until it takes over.
                    const auto ahead = warm && std::accumulate(bindings.begin(), bindings.end(), std::chrono::microseconds{},
                        [](auto sum, const ProcessorBinding& b) { return sum + (b.health && b.lane ? b.lane->startup : decltype(sum){}); }) <= warm_startup;
                    if (ahead) for (auto& binding : bindings) binding.lane.reset();
                    // Continue the last admitted schedule until its replacement is complete. While stopped it
                    // stays only to keep the devices the replacement adopts.
                    if (current && !running() && std::ranges::none_of(bindings, [](const auto& b) { return b.lane != nullptr; })) {
                        publish({});
                        prepared.reset();
                    }
                    pending = std::make_unique<Preparation>(audible, preview_pattern, loop, rate, devices, processors, requested,
                                                            std::move(bindings), extension, false, recording_track, ahead ? &cursor : nullptr,
                                                            &disk, position(), live_mix_workers());
                    pending->project = project;
                    last_error = "Preparing instrument playback";
                    plan_failed = false;
                    return;
                }
                if (!pending->done.load() || pending->worker.get_stop_token().stop_requested()) return;
                if (pending->failure && pending->playing) {
                    // Both versions together may not fit where one does. The plain handoff needs fewer devices.
                    pending.reset();
                    version_expected = false;
                    return;
                }
                if (warm && pending->warm && pending->warm->ready) {
                    auto& start = *pending->warm;
                    const auto from = current->schedule->timing.frame(start.at).value;
                    const auto now = current->schedule->timing.frame(position()).value;
                    const auto block = device_info.load() >> 20 & 0xfffff;
                    if (from < now + 2 * block) {
                        // The song went past the place before this thread got here. Catch up once more.
                        if (pending->chase()) return;
                    } else if (from + start.fade < current->schedule->frames) {
                        changeover = std::make_unique<Changeover>();
                        changeover->from = from + current->mix.latency;
                        changeover->resume = start.resume;
                        changeover->left = std::move(start.left);
                        changeover->right = std::move(start.right);
                    }
                }
                if (pending->warm) warmed = std::move(pending->warm->mix);
                auto ready = std::move(pending);
                if (ready->failure) std::rethrow_exception(ready->failure);
                schedule = std::move(ready->result);
            } else {
                auto plan = std::make_shared<PlaybackPlan>(pattern ?
                    prepare_pattern_playback(*project, pattern->id, *loop, rate, devices, {}, nullptr, {}, recording_track) :
                    prepare_playback(*audible, rate, devices, {}, false, nullptr, {}, {}, extension, recording_track));
                disk.follow(*plan, position());
                schedule = std::move(plan);
            }
            if (device_epoch.load() != epoch) return;
            const bool repeats = !pattern && recording_scope.mode == RecordingMode::loop && extension;
            const auto loop_start = repeats ? schedule->timing.frame(recording_scope.from).value : 0;
            const auto loop_frames = pattern ? schedule->timing.frame(pattern->length).value :
                repeats ? schedule->timing.frame(recording_scope.to).value - loop_start : 0;
            if (pattern && loop_frames == 0) throw Error(ErrorCode::invalid, "The pattern is shorter than one audio frame. Use a longer pattern.");
            auto mix = warmed ? std::move(*warmed) : prepare_mix(*project, *schedule, pattern != nullptr, &live_compensation_pool());
            if (live_pool) prepare_mix_workers(mix, live_pool->workers());
            // ADR-065: a schedule with the same clock that keeps such an instrument takes over without a restart.
            const auto continues = reuse || (same_output && current->loop_frames == loop_frames && current->loop_start == loop_start && current->pattern == preview_pattern && current->loop == loop &&
                prepared->tempos == project->tempos && prepared->meters == project->meters &&
                std::ranges::any_of(schedule->processors, [&](const ProcessorTrack& track) {
                    return track.lane->keeps_notes && std::ranges::find(current->schedule->processors, track.lane, &ProcessorTrack::lane) !=
                                                   current->schedule->processors.end();
                }));
            // Same channels and delay layout: keep the running delay lines so the change stays continuous.
            if (continues && mix.compensation && schedule->tracks == current->schedule->tracks && same_compensation(current->mix, mix))
                mix.compensation = current->mix.compensation;
            else if (take.current() && (mix.latency || current->mix.latency)) return; // Another delay would break the take.
            const MeterPoint loop_meter{{1}, {}, loop ? loop->meter : Meter{}};
            auto clicks = reuse ? current->clicks :
                std::make_shared<const std::vector<Click>>(metronome_clicks(schedule->timing, pattern ? MeterIndex({&loop_meter, 1}) : MeterIndex(project->meters), schedule->length));
            auto next = std::make_unique<LivePlan>(LivePlan{std::move(schedule), std::move(mix),
                reuse ? current->schedule_id : ++schedule_generation, loop_frames, requested, epoch, source_revision,
                continues ? current->clock : ++clock_generation, preview_pattern, loop, 0, std::move(clicks), loop_start});
            planned_extension = extension;
            if (!reuse) prepared_substitute = substitute;
            if (device_epoch.load() != epoch || observed_project != project || next->generation != requested) return;
            hosts.measure(next->mix, *next->schedule, *project);
            editing = false;
            next->changeover = std::move(changeover);
            version_expected = false;
            publish(std::move(next), reuse, project.get(), continues);
            last_error = std::exchange(timing_rebuild, false)
                ? "A plug-in changed its latency. Playback stopped and delay compensation was rebuilt." : "";
            plan_failed = false;
        } catch (const std::exception& e) {
            const bool awaited = recording_request != nullptr || pass != nullptr;
            pause();
            publish({});
            last_error = error_text(e);
            plan_failed = true;
            if (awaited) recording_failure = last_error;
        }
        prepared = std::move(project);
        prepared_rate = rate;
        prepared_epoch = epoch;
        begin_requested_take();
        if (intent) {
            const bool start = pending_play() && plan_ready();
            cancel_intent();
            if (start) start_playback();
        }
    }

    void toggle(const std::shared_ptr<const Project>& project) {
        control({running() || pending_play() ? TransportAction::pause : TransportAction::play}, project);
    }

    // Loops a pattern from its start at the tempo where it is used (ADR-087). A tempo given for the pattern that already
    // loops takes over at the current place; zero follows the song again. Without one a restart keeps the chosen tempo.
    TransportError loop_pattern(PatternId id, const std::shared_ptr<const Project>& project, std::optional<unsigned> tempo = {}) {
        if (!find_pattern(*project, id)) return TransportError::empty;
        if (recording()) return TransportError::recording;
        const auto again = preview_pattern == id;
        const auto playhead = arrangement_position();
        const auto chosen = !tempo ? again ? chosen_tempo : std::nullopt : *tempo ? tempo : std::nullopt;
        if (again && tempo) {
            chosen_tempo = chosen;
            if (const auto next = pattern_loop_tempo(*project, id, loop_playhead, chosen); loop != next) {
                loop = next;
                ++requested;
                update(project);
            }
            return control({TransportAction::play}, project);
        }
        stop();
        loop_playhead = playhead;
        chosen_tempo = chosen;
        preview_pattern = id;
        observed_project.reset();
        prepared.reset();
        return control({TransportAction::play}, project);
    }

    PatternId pattern_context() const { return preview_pattern; }
    const std::optional<LoopTempo>& loop_tempo() const { return loop; }
    // Where the arrangement stood when the loop began, or stands now.
    Tick arrangement_position() const { return preview_pattern.value ? loop_playhead : position(); }

    // What a clock shows at the playhead. A loop counts its own bars and time at its one tempo.
    struct ClockReading { unsigned milli_bpm; MusicalPosition location; std::uint64_t milliseconds; };
    ClockReading clock(const TempoIndex& elapsed, const MeterIndex& meter) const {
        const auto now = position();
        if (!loop) return {elapsed.tempo_at(now), meter.position(now), elapsed.frame(now).value};
        const TempoPoint tempo{{1}, {}, loop->milli_bpm};
        const MeterPoint bars{{1}, {}, loop->meter};
        return {loop->milli_bpm, MeterIndex({&bars, 1}).position(now), TempoIndex::milliseconds({&tempo, 1}).frame(now).value};
    }

    TransportError control(RuntimeCommand command, const std::shared_ptr<const Project>& project) {
        if (closing) return TransportError::device;
        switch (command.action) {
        case TransportAction::pause: pause(); return TransportError::none;
        case TransportAction::stop: stop(); update(project); return TransportError::none;
        case TransportAction::seek:
            if (recording()) return TransportError::recording;
            if (command.position.value < 0 || command.position > extent) return TransportError::outside_extent;
            seek(command.position);
            return TransportError::none;
        case TransportAction::play:
            if (running() || pending_play() || recording()) return TransportError::none;
            if (plan_failed) { prepared.reset(); ++requested; }
            update(project);
            if (extent.value == 0) return TransportError::empty;
            if (!open()) return TransportError::device;
            update(project);
            if (plan_ready()) return start_playback();
            if (!pending || plan_failed || !has_output()) return TransportError::plan;
            intent_epoch = observed_epoch;
            intent_grant.clear();
            intent = true;
            return TransportError::none;
        }
        return TransportError::plan;
    }

    TransportError start_playback() {
        return cursor.control([&](auto& p) {
            if (device_rate.load() == 0 || prepared_epoch != device_epoch.load()) return;
            if (p.tick >= extent) { p.tick = {}; p.processed = false; }
            p.mode = TransportMode::playing;
        }) ? TransportError::none : TransportError::device;
    }

    void pause() {
        midi.outputs.cancel_now();
        end_input();
        cancel_intent();
        if (recording_request) drop_request();
        cursor.control([](auto& p) { if (p.mode == TransportMode::playing) p.mode = TransportMode::paused; });
        midi.outputs.resume();
    }

    void stop() {
        midi.outputs.cancel_now();
        end_input();
        cancel_intent();
        if (recording_request) drop_request();
        cursor.control([](auto& p) { p.mode = TransportMode::stopped; p.tick = {}; p.processed = false; });
        follow_playhead();
        midi.outputs.resume();
        cancel_audition();
        if (preview_pattern.value != 0) {
            preview_pattern = {};
            loop.reset();
            chosen_tempo.reset();
            observed_project.reset();
            prepared.reset();
        }
    }

    bool auditions_follow_automation() const { return audition_automation; }
    void follow_automation(bool value) {
        audition_automation = value;
        set_audition_level();
    }

    // The track names the automation that the audition follows on request.
    bool audition(unsigned pitch, unsigned velocity, const DeviceState& instrument = {}, const Project* project = nullptr,
                  TrackId track = {}) {
        audition_track = track;
        set_audition_level();
        if (recording() || pitch > 127 || velocity == 0 || velocity > 127 || !open()) return false;
        try {
            const auto rate = device_rate.load();
            cancel_audition();
            const auto* provider = devices.resolve(instrument);
            if (provider && provider->create_processor) {
                // One extra tick delivers the note-off even for zero-tail processors.
                Project preview("Audition", 120'000, 4,
                    std::vector<Track>{{{1}, "Preview", {{{2}, "Preview", {}, {321}, {1}}}, instrument}},
                    std::vector<MidiSource>{{{1}, "Preview", {321}, {{{3}, {{}, {320}, pitch, velocity}}}}}, 2);
                if (project && !instrument.audio_bindings.empty()) {
                    preview.assets = project->assets;
                    preview.next_asset_id = project->next_asset_id;
                }
                queued_preview = std::make_shared<const Project>(std::move(preview));
                preview_epoch = device_epoch.load();
                finish_preview(preview_epoch);
                last_error.clear();
                return true;
            }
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
            last_error = error_text(e);
            return false;
        }
    }

    bool audition_asset(const AudioAsset& asset, const AssetAudition& request = {}) {
        audition_track = {};
        set_audition_level();
        if (recording() || !open()) return false;
        try {
            const auto rate = device_rate.load();
            cancel_audition();
            std::shared_ptr<DiskSchedule> streamed;
            if (asset.content) {
                const auto part = request.part.value_or(FrameRange{0, asset.metadata.frames});
                streamed = disk.follow(asset.content, rate, part.start, std::min(part.end, asset.metadata.frames));
            }
            auto note = prepare_asset_audition(asset, rate, request, streamed ? streamed->spans.front().stream : nullptr);
            if (note.frames == 0) return false;
            publish_preview(std::make_unique<Audition>(Audition{std::move(note), rate, {}, {}, 0, std::move(streamed)}));
            last_error.clear();
            return true;
        } catch (const std::exception& e) {
            cancel_audition();
            last_error = error_text(e);
            return false;
        }
    }

    // Plays part of another version of the project once, without touching the open one: a change to hear before it is
    // made (ADR-063). Playback pauses meanwhile.
    bool audition_project(std::shared_ptr<const Project> version, TickRange range) {
        audition_track = {};
        set_audition_level();
        if (recording() || range.start >= range.end || !open()) return false;
        pause();
        cancel_audition();
        queued_preview = std::move(version);
        preview_range = range;
        preview_epoch = device_epoch.load();
        finish_preview(preview_epoch);
        last_error.clear();
        return true;
    }
    bool auditioning() const { return current_preview || queued_preview || (preview_job && !preview_job->worker.get_stop_token().stop_requested()); }

    void cancel_audition() {
        queued_preview.reset();
        preview_range.reset();
        if (preview_job) preview_job->worker.request_stop();
        publish_preview({});
    }

    void seek(Tick position) {
        if (recording()) return;
        midi.outputs.cancel_now();
        const auto target = Tick{std::clamp(position.value, std::int64_t{}, extent.value)};
        cursor.control([&](auto& p) {
            if (p.tick == target && p.mode != TransportMode::ended) return;
            p.tick = target;
            p.processed = false;
            if (p.mode == TransportMode::playing && p.tick == extent) p.mode = TransportMode::ended;
            else if (p.mode == TransportMode::ended) p.mode = TransportMode::paused;
        });
        follow_playhead();
        midi.outputs.resume();
    }

    Tick position() const { return observation().tick; }
    TransportPosition observation() const { return cursor.read(); }
    Tick project_extent() const { return extent; }
    bool plan_ready() const {
        return prepared_epoch == device_epoch.load() && prepared == observed_project && current &&
               current->generation == requested && current->schedule->frames != 0 &&
               current->schedule->rate == device_rate.load() && has_output();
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

    MeterReading meter(TrackId track = {}, GroupId group = {}) const {
        if (!current || !running()) return {};
        auto index = current->schedule->tracks.size();
        if (group.value) {
            const auto& groups = current->mix.groups;
            const auto found = std::ranges::find(groups, group, &GroupMix::id);
            if (found == groups.end()) return {};
            index += static_cast<std::size_t>(found - groups.begin());
        } else if (track.value == 0) index += current->mix.groups.size();
        else {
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
        return {peak, !track.value && !group.value ? master_clipped : peak.left > 1 || peak.right > 1};
    }
    unsigned late_blocks() const { return profile_late.load(); }
    struct CallbackProfile {
        unsigned count{};
        std::uint64_t p50Micros{}, p99Micros{}, maxMicros{}, lateBlocks{};
    };
    CallbackProfile callback_profile() const {
        const auto count = profile_count.load();
        if (!count) return {0, 0, 0, 0, profile_late.load()};
        std::vector<std::uint64_t> samples(count);
        std::copy_n(durations.begin(), count, samples.begin());
        std::sort(samples.begin(), samples.begin() + count);
        const auto percentile = [&](std::size_t percent) { return samples[(count * percent + 99) / 100 - 1]; };
        return {count, percentile(50), percentile(99), percentile(100), profile_late.load()};
    }
    void reset_profile() noexcept {
        profile_count.store(0);
        profile_late.store(0);
    }
    juce::String profile() const {
        const auto values = callback_profile();
        if (!values.count) return {};
        return "Callback kernel, microseconds, n=" + juce::String(values.count) + ", p50=" + juce::String(values.p50Micros) +
               ", p99=" + juce::String(values.p99Micros) + ", max=" + juce::String(values.maxMicros) +
               ", blocks over nominal deadline=" + juce::String(values.lateBlocks) + ".";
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
        take.collect();
        probe.collect();
        monitor.collect();
    }

    juce::AudioDeviceManager manager;
    std::unique_ptr<juce::XmlElement> device_state; // Saved device setup applied by open().

#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    // Deterministic device fakes: start an output at a rate and drive the callback directly.
    std::uint64_t verify_stamp{};
    void verify_device(unsigned rate, unsigned block, unsigned inputs = 0, int latency = 0) {
        device_epoch.fetch_add(1);
        device_rate.store(rate);
        device_info.store((std::uint64_t{2} << 40) | (std::uint64_t{block} << 20) | rate);
        device_inputs.store(inputs);
        device_round_trip.store(latency);
        reset_audio_state(rate);
    }
    void verify_callback(std::span<float> left, std::span<float> right, std::span<const float* const> inputs = {}) {
        float* outputs[]{left.data(), right.data()};
        audioDeviceIOCallbackWithContext(inputs.data(), static_cast<int>(inputs.size()), outputs, 2, static_cast<int>(left.size()), {});
    }
    void verify_device_stop() { audioDeviceStopped(); }
#endif

private:
    static unsigned live_worker_count() noexcept {
        const auto count = std::thread::hardware_concurrency();
        return std::clamp(count / 2u, 1u, 8u);
    }
    unsigned live_mix_workers() const noexcept { return live_pool ? live_pool->workers() : 1u; }
    std::unique_ptr<MixPool> live_pool;
    std::atomic<MixPool*> live_pool_pointer{};
    std::atomic<bool> multicore_live{};
    std::atomic<std::uint64_t> live_serial_blocks{};

    struct Lead {
        std::vector<Click> clicks;
        std::uint64_t length{}, frame{};
        std::atomic<bool> done{};
    };
    Handover<Lead> lead;
    std::shared_ptr<MidiPass> pass;
    Handover<std::shared_ptr<MidiPass>> writing;
    std::atomic<unsigned> output_delay{};

    std::uint64_t drain_deadline{};
    void end_input() {
        if (pass && pass->started && running() && !counting() && !pass->cutoff.load()) {
            auto stop_time = midi_time();
            drain_deadline = stop_time + 500000;
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
            if (verify_stamp) stop_time = verify_stamp;
#endif
            pass->cutoff.store(stop_time);
        } else if (!pass || !pass->cutoff.load()) midi.inputs.reset();
        if (pass) pass->started = true;
        // Without a first sample nothing in the callback would end the take.
        if (auto* running_take = take.current(); running_take && !running_take->recorder.started()) running_take->abandoned.store(true);
        if (lead.current()) lead.publish({});
    }

    void prepare_lead(Tick start) {
        if (!count_in) return;
        const auto meter = loop ? loop->meter : MeterIndex(prepared->meters).position(start).meter;
        const TempoPoint tempo{{1}, {}, current->schedule->timing.tempo_at(start)};
        const MeterPoint signature{{1}, {}, meter};
        const TempoIndex timing({&tempo, 1}, device_rate.load());
        const Tick length{meter.bar_ticks()};
        auto item = std::make_unique<Lead>();
        item->clicks = metronome_clicks(timing, MeterIndex({&signature, 1}), length);
        const auto block = std::max(1u, device_status().block);
        const auto duration = timing.frame(length).value;
        // Put the padding before the first beat so the downbeat lands on a block boundary.
        item->length = (duration + block - 1) / block * block;
        for (auto& beat : item->clicks) beat.frame += item->length - duration;
        lead.publish(std::move(item));
    }

    struct Request { TakeRecorder::Options options; Tick origin; std::uint64_t epoch; };
    std::unique_ptr<Request> recording_request; // Waits for the plan that the take plays along with.
    std::optional<Tick> extension, planned_extension;
    RecordingPlan recording_scope; // Holds until the take has ended.
    std::shared_ptr<const Project> heard_source, prepared_substitute; // The project that `heard` stands for, and what the plan plays in its place.
    bool want_inputs{};

    void drop_request() {
        recording_request.reset();
        if (!extension || take.current()) return;
        extension.reset();
        recording_scope = {};
        heard_source.reset();
        // The next update prepares the arrangement at its own length again.
        observed_project.reset();
        prepared.reset();
        ++requested;
    }
    int device_dropouts() const {
        auto* active = manager.getCurrentAudioDevice();
        return active ? active->getXRunCount() : -1;
    }
    void begin_requested_take() {
        if (pass && !pass->started && plan_ready() && planned_extension == extension && offered_live_monitor.load()) {
            prepare_lead(pass->start);
            writing.publish(std::make_unique<std::shared_ptr<MidiPass>>(pass));
            pass->started = true;
            if (start_playback() != TransportError::none) recording_failure = "Audio device stopped";
        }
        if (!recording_request || !plan_ready() || planned_extension != extension) return;
        auto request = std::move(recording_request);
        const auto rate = request->options.rate;
        try {
            const auto delay = round_trip() + recording_offset;
            const auto placed = delay + static_cast<std::int64_t>(current->mix.latency);
            std::uint64_t from{}, until = ~std::uint64_t{}, repeat{};
            if (recording_scope.mode == RecordingMode::loop) {
                repeat = current->loop_frames;
                request->options.passes = {placed, repeat, std::min<std::uint64_t>(rate, repeat / 2)};
            } else if (recording_scope.mode == RecordingMode::punch) {
                // One second more on both sides stays in the recording, so that the edges of the item can move later.
                const auto& timing = current->schedule->timing;
                const auto frame_of = [&](Tick at, std::int64_t margin) {
                    return static_cast<std::uint64_t>(std::max<std::int64_t>(0, static_cast<std::int64_t>(timing.frame(at).value) + placed + margin));
                };
                from = frame_of(recording_scope.from, -static_cast<std::int64_t>(rate));
                until = frame_of(recording_scope.to, rate);
            }
            auto next = std::unique_ptr<RunningTake>(new RunningTake{
                .recorder = TakeRecorder(std::move(request->options)), .origin = request->origin, .delay = placed,
                .tail = static_cast<std::uint64_t>(std::max<std::int64_t>(0, delay)), .rate = rate, .dropouts = device_dropouts(),
                .from = from, .until = until, .loop = repeat});
            prepare_lead(request->origin);
            take.publish(std::move(next));
            if (start_playback() != TransportError::none) throw Error(ErrorCode::io, "The audio device stopped. Choose an output in Settings > Audio and try again.");
            last_error.clear();
        } catch (const std::exception& error) {
            take.publish({});
            drop_request();
            last_error = error_text(error);
            recording_failure = last_error;
        }
    }

    // Keeps the plan of the monitored tracks up to date. New effects start on a worker, and running ones move to the next plan.
    void service_monitor(const std::shared_ptr<const Project>& project, unsigned rate, std::uint64_t epoch) {
        if (monitor_halt.exchange(false)) monitored.reset(); // An effect changed its latency.
        if (monitor.current()) monitor_hosts.service(monitor.current()->schedule.get(), monitored.get(), !monitor_job);
        const bool wanted = rate && input_count() && monitors(*project);
        if (!wanted) {
            if (monitor_job) monitor_job->worker.request_stop();
            if (monitor_job && monitor_job->done.load()) monitor_job.reset();
            if (monitor.current()) monitor.publish({});
            monitored.reset();
            monitor_source.reset();
            monitor_skipped.clear();
            return;
        }
        if (monitor_job && monitor_job->done.load()) {
            auto ready = std::move(monitor_job);
            if (!ready->worker.get_stop_token().stop_requested() && ready->source == monitored && epoch == monitor_epoch) {
                try {
                    if (ready->failure) std::rethrow_exception(ready->failure);
                    std::vector<LatentInsert> skipped;
                    auto mix = prepare_monitoring_mix(*ready->source, *ready->result, &skipped);
                    monitor_skipped = std::move(skipped);
                    const auto serial = ++monitor_serial;
                    monitor.publish(std::make_unique<MonitorPlan>(MonitorPlan{std::move(ready->result), std::move(mix), epoch, serial}));
                    monitor_hosts.published(*monitor.current()->schedule, *ready->source, devices);
                } catch (const std::exception& error) {
                    last_error = "Monitoring: " + error_text(error);
                }
            }
        }
        // The tempo of the playhead when it does not run. While it plays, the effects keep the one they started with.
        const auto place = running() ? monitor_place : position();
        if (monitored && monitor_source == project && monitor_epoch == epoch && place == monitor_place) return;
        auto next = std::make_shared<const Project>(monitoring_project(*project, place));
        monitor_source = project;
        monitor_place = place;
        if (monitored && monitor_epoch == epoch && *next == *monitored) return;
        if (monitor_job) {
            // One preparation at a time. The next service starts the newest.
            monitor_job->worker.request_stop();
            monitored.reset();
            return;
        }
        const auto* live = monitor.current();
        if (live && monitor_epoch != epoch) {
            monitor.publish({});
            live = nullptr;
        }
        monitor_epoch = epoch;
        monitored = std::move(next);
        monitor_hosts.observe(*monitored, devices);
        if (live) monitor_hosts.settle(*monitored, *live->schedule, live->mix, devices);
        monitor_job = std::make_unique<Preparation>(monitored, PatternId{}, std::nullopt, rate, devices, processors, ++monitor_serial,
                                                    monitor_hosts.prepare(*monitored, live ? &live->mix : nullptr, rate), std::nullopt, true);
    }

    struct MonitorPlan {
        std::shared_ptr<const PlaybackPlan> schedule;
        MixPlan mix;
        std::uint64_t epoch, serial;
    };
    DeviceHosting monitor_hosts;
    Handover<MonitorPlan> monitor;
    std::shared_ptr<const Project> monitored, monitor_source; // The tracks that are heard, and the project they come from.
    Tick monitor_place{};
    std::uint64_t monitor_epoch{}, monitor_serial{};
    std::vector<LatentInsert> monitor_skipped;
    std::atomic<bool> monitor_halt{};
    bool monitor_editing{};
    Handover<RunningTake> take;
    std::atomic<bool> take_paused{}, take_used{};
    Handover<RunningProbe> probe;
    std::uint64_t probe_epoch{};
    std::atomic<unsigned> device_inputs{};
    std::atomic<std::int64_t> device_round_trip{};
    InputLevels input_levels;
    // Audio thread.
    std::uint64_t monitor_frame{}, monitor_used{};
    std::vector<StereoLevel> monitor_levels = std::vector<StereoLevel>(max_recording_input);
    std::vector<float> monitor_effects = std::vector<float>(max_recording_input); // As MixRamp::effects_from.
    std::vector<TrackId> monitor_tracks = std::vector<TrackId>(max_recording_input);
    struct Rendered { bool advanced{}; std::uint64_t first{}, next{}; } rendered_block;
    ClickSound click_sound;

    void reset_audio_state(unsigned rate) {
        used_request = ~std::uint64_t{};
        used_plan = ~std::uint64_t{};
        used_schedule = used_clock = 0;
        discarded_preview = preview_serial.load();
        input_levels.clear();
        click_sound = ClickSound(rate);
    }

    void capture_take(const float* const* inputs, std::size_t count, std::size_t frames) noexcept {
        take_used.store(true);
        if (take_paused.load()) { take_used.store(false); return; }
        if (auto* item = take.acquire()) {
            auto& recorder = item->recorder;
            const auto [advanced, first, next] = rendered_block;
            // The take needs a sound to begin with. It ends when the arrangement stops or jumps, and then keeps the answer to
            // what was already on its way.
            if (recorder.started()) {
                if (!advanced || first != item->next) recorder.conclude(item->tail);
            }
            else if (item->abandoned.load()) recorder.conclude(0);
            if (!recorder.started() && advanced && first + frames > item->from) {
                item->began.store(first);
                recorder.capture(inputs, count, frames);
            } else if (recorder.started()) recorder.capture(inputs, count, frames);
            if (advanced && first + frames >= item->until) recorder.conclude(0);
            item->next = next;
            take.release();
        }
        take_used.store(false);
    }

    // The inputs go to the output in the same callback, so this adds nothing to the latency of the device.
    void render_monitor(const float* const* inputs, std::size_t count, std::span<float> output, std::span<float> right) noexcept {
        auto* live = monitor.acquire();
        if (!live) return;
        const auto& plan = *live->schedule;
        const auto channels = plan.tracks.size();
        if (live->epoch == device_epoch.load() && plan.rate == device_rate.load() && channels <= monitor_levels.size()) {
            auto& work = mixer->scratch;
            work.inputs = {inputs, count};
            std::array<float, playback_block> l{}, r{};
            std::array<StereoLevel, max_recording_input> from{};
            std::array<float, max_recording_input> effects_from{};
            // A new plan moves the faders over its first part. A track that was not heard before fades in.
            bool moves = monitor_used != live->serial;
            if (moves)
                for (std::size_t i = 0; i < channels; ++i) {
                    const auto earlier = std::ranges::find(monitor_tracks, plan.tracks[i]);
                    effects_from[i] = effects_level(live->mix.routes[i].effects);
                    if (earlier == monitor_tracks.end()) continue;
                    const auto index = static_cast<std::size_t>(earlier - monitor_tracks.begin());
                    from[i] = monitor_levels[index];
                    effects_from[i] = monitor_effects[index];
                }
            for (std::size_t offset = 0; offset < output.size();) {
                const auto length = std::min(playback_block, output.size() - offset);
                work.input_offset = offset;
                MixRamp ramp;
                if (std::exchange(moves, false)) {
                    ramp = {std::span<const StereoLevel>(from).first(channels), live->mix.master, 0, static_cast<unsigned>(length)};
                    ramp.effects_from = std::span<const float>(effects_from).first(channels);
                    std::ranges::fill(monitor_tracks, TrackId{});
                    for (std::size_t i = 0; i < channels; ++i) {
                        monitor_tracks[i] = plan.tracks[i];
                        monitor_levels[i] = track_level(live->mix, i);
                        monitor_effects[i] = effects_level(live->mix.routes[i].effects);
                    }
                    monitor_used = live->serial;
                }
                if (!mix_stereo(plan, live->mix, monitor_frame, std::span(l).first(length), std::span(r).first(length), work, {}, ramp)) {
                    monitor_halt.store(true);
                    break;
                }
                for (std::size_t i = 0; i < length; ++i) {
                    output[offset + i] += right.empty() ? (l[i] + r[i]) * 0.5f : l[i];
                    if (!right.empty()) right[offset + i] += r[i];
                }
                offset += length;
                monitor_frame += length;
            }
            work.inputs = {};
        }
        monitor.release();
    }

    // True while the test sound has the outputs for itself.
    bool render_probe(const float* const* inputs, std::size_t count, std::span<float> output) noexcept {
        auto* job = probe.acquire();
        if (!job) return false;
        if (!job->heard.load(std::memory_order_relaxed) &&
            !job->probe.process(job->input < count ? inputs[job->input] : nullptr, output.data(), output.size()))
            job->heard.store(true);
        probe.release();
        return true;
    }

public:
    juce::String recording_failure; // Why a take that waited for playback did not start. The owner reports and clears it.

private:
    ProcessorDomain processors;
    struct LiveMonitorJob {
        std::uint64_t epoch;
        std::unique_ptr<LiveMonitor> result;
        std::atomic<bool> done{}, retire{}, refresh{};
        std::shared_ptr<const Project> source;
        bool reported{};
        std::jthread worker;
        LiveMonitorJob(std::shared_ptr<const Project> snapshot, TrackId selected, unsigned rate,
                   const DeviceCatalog& catalog, ProcessorDomain& domain, std::uint64_t generation)
            : epoch(generation), source(snapshot), worker([this, snapshot, selected, rate, catalog, &domain](std::stop_token token) {
                try { result = std::make_unique<LiveMonitor>(*snapshot, selected, rate, catalog, &domain, token); }
                catch (...) { result.reset(); }
                done.store(true);
            }) {}
    };
    bool typing_active{};
    TrackId played{};
    MidiRoute played_route;
    std::string played_type;
    std::uint64_t live_monitor_epoch{};
    std::unique_ptr<LiveMonitorJob> live_monitor;
    std::atomic<LiveMonitorJob*> offered_live_monitor{}, live_monitor_hazard{};
    std::atomic<bool> discard_midi{};

    bool render_midi(std::uint64_t time, unsigned rate, std::span<float> left, std::span<float> right,
                     const PlaybackPlan* schedule = nullptr) noexcept {
        auto* job = offered_live_monitor.load();
        live_monitor_hazard.store(job);
        if (job && offered_live_monitor.load() == job && job->epoch == device_epoch.load()) {
            if (schedule && !job->result->external_only()) {
                const auto found = std::ranges::find(schedule->tracks, job->result->target());
                if (found == schedule->tracks.end() || left.size() > mixer->live_l.size()) {
                    live_monitor_hazard.store(nullptr);
                    return false;
                }
                mixer->scratch.live_channel = static_cast<std::uint16_t>(found - schedule->tracks.begin());
                left = std::span(mixer->live_l).first(left.size());
                right = std::span(mixer->live_r).first(left.size());
                std::ranges::fill(left, 0.f);
                std::ranges::fill(right, 0.f);
                mixer->shared_input = true;
            }
            if (job->refresh.load() && !job->result->held()) job->retire.store(true);
            const bool retire = job->retire.load();
            job->result->render(midi.inputs, time, mixer->scratch, left, right, retire, schedule != nullptr);
            if (retire) offered_live_monitor.store(nullptr);
        } else if (!job && discard_midi.load()) {
            for (auto& queue : midi.inputs.queues)
                queue.drain(time, rate, static_cast<unsigned>(left.size()), [] {}, [this](const MidiInputEvent& event) {
                    if (event.message.on) midi.inputs.missing.store(true);
                    return true;
                });
        }
        live_monitor_hazard.store(nullptr);
        return true;
    }

    DeviceHosting hosts;
    std::atomic<std::uint64_t> device_epoch{};
    std::uint64_t requested{}, observed_epoch{}, prepared_epoch{}, intent_epoch{};
    bool intent{}, closing{};
    std::string intent_grant;
    bool previewing{}, editing{}; // A preview that is withdrawn with its schedule, and one that is taken back in place.
    std::uint64_t source_revision{};

    // ADR-122: the start of another version of the song. A worker ran its devices up to `resume` and kept the last frames,
    // so the audio thread only fades to them and then plays on from there. The version before sounds until then.
    struct LivePlan;
    struct Changeover {
        std::unique_ptr<LivePlan> previous;
        std::uint64_t from{}, resume{}; // Where the fade starts in the version before, and where the new one goes on.
        std::vector<float> left, right; // The fade.
        bool awaited{};                 // Audio thread: the version before reached its last blocks in time.
        std::atomic<bool> done{};       // Raised by the audio thread. It no longer reads the rest.
    };
    // What the worker leaves for a changeover.
    struct Warm {
        MixPlan mix;
        std::unique_ptr<MixScratch> scratch = std::make_unique<MixScratch>();
        std::uint64_t frame{}, resume{};
        Tick at{}; // The place where the fade starts.
        unsigned fade{}, attempts{};
        std::vector<float> left, right;
        bool started{}, ready{};
    };

    // One in-flight snapshot. The message timer polls completion and coalesces newer requests.
    struct Preparation {
        std::shared_ptr<const Project> source;
        std::shared_ptr<const Project> project{}; // The one that `source` stands for in arrangement playback.
        PatternId pattern;
        std::optional<LoopTempo> loop;
        unsigned rate;
        std::uint64_t generation;
        std::optional<Tick> at_least;
        bool live;
        std::shared_ptr<const PlaybackPlan> result;
        std::exception_ptr failure;
        std::atomic<bool> done{};
        const TransportCursor* playing{}; // Of the version that sounds, when this one takes over from it.
        std::optional<Warm> warm{};
        std::jthread worker; // Stop and join before destroying any borrowed fields.

        Preparation(std::shared_ptr<const Project> snapshot, PatternId id, std::optional<LoopTempo> tempo, unsigned hz,
                    const DeviceCatalog& catalog, ProcessorDomain& domain, std::uint64_t serial, std::vector<ProcessorBinding> bindings = {},
                    std::optional<Tick> until = {}, bool inputs = false, TrackId recording_track = {}, const TransportCursor* now = nullptr,
                    DiskReader* reader = nullptr, Tick place = {}, unsigned mix_workers = 1)
            : source(std::move(snapshot)), pattern(id), loop(tempo), rate(hz), generation(serial), at_least(until), live(inputs), playing(now),
              worker([this, catalog, &domain, recording_track, reader, place, mix_workers, bindings = std::move(bindings)](std::stop_token token) {
                try {
                    auto plan = std::make_shared<PlaybackPlan>(live ? prepare_live_inputs(*source, rate, catalog, token, &domain, bindings) :
                        pattern.value ?
                        prepare_pattern_playback(*source, pattern, *loop, rate, catalog, token, &domain, bindings, recording_track) :
                        prepare_playback(*source, rate, catalog, token, false, &domain, bindings, {}, at_least, recording_track));
                    if (reader) reader->follow(*plan, place);
                    if (plan->disk) plan->disk->wait(token);
                    result = std::move(plan);
                    if (playing) {
                        warm.emplace();
                        warm->mix = prepare_mix(*source, *result, false, &live_compensation_pool());
                        prepare_mix_workers(warm->mix, mix_workers);
                        catch_up(token);
                    }
                } catch (...) { failure = std::current_exception(); }
                done.store(true);
            }) {}

        // Runs on from where the last attempt ended. False when enough was tried.
        bool chase() {
            if (++warm->attempts > 3) return false;
            warm->ready = false;
            done.store(false);
            worker = std::jthread([this](std::stop_token token) { catch_up(token); done.store(true); });
            return true;
        }

    private:
        // The first frame from which the notes that sound at `now` and the tails of effects are complete.
        static std::uint64_t first_sounding(const PlaybackPlan& plan, std::uint64_t now, bool isolated) {
            const auto tail = std::clamp<std::uint64_t>(plan.effect_tail, plan.rate / 2,
                std::uint64_t{plan.rate} * (isolated ? 2 : playback_effect_tail_seconds)); // Plug-ins often report an endless tail.
            auto first = now - std::min(now, tail);
            const auto note = [&](std::uint64_t begin, std::uint64_t end) { if (begin <= now && end > now) first = std::min(first, begin); };
            for (const auto& voice : plan.voices) note(voice.begin, voice.tail_end);
            for (const auto& track : plan.processors)
                for (const auto& event : track.events) if (event.until) note(event.frame, event.until);
            for (const auto& feed : plan.note_feeds)
                for (const auto& event : feed.events) if (event.until) note(event.frame, event.until);
            // A drone of many minutes is not worth the wait.
            const auto limit = std::uint64_t{plan.rate} * 30;
            return std::max(first, now - std::min(now, limit));
        }

        // Runs the new version silently, faster than it plays, until it is ahead of the version that sounds.
        void catch_up(std::stop_token token) {
            const auto& plan = *result;
            auto& start = *warm;
            const auto latency = start.mix.latency;
            const auto started = std::chrono::steady_clock::now();
            const auto margin = std::uint64_t{rate} / 8 << start.attempts;
            const auto now = [&] { return plan.timing.frame(std::min(playing->read().tick, plan.length)).value; };
            std::vector<const ProcessorLane*> isolated;
            const auto add = [&](const ProcessorLane& lane) {
                if (lane.monitor) isolated.push_back(&lane);
                return lane.instance != nullptr;
            };
            for (const auto& track : plan.processors) if (!add(*track.lane)) return;
            for (const auto& lane : plan.effect_lanes) if (!add(*lane)) return;
            const auto misses = [&] {
                std::uint64_t sum = 0;
                for (const auto* lane : isolated) sum += lane->instance->health().underruns + lane->instance->processing_failed();
                return sum;
            };
            const auto missed = misses();
            const auto render = [&](std::span<float> left, std::span<float> right) {
                // There is no callback to keep up with. A plug-in that needs longer than this does not catch up.
                start.scratch->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
                std::ranges::fill(left, 0.0f);
                std::ranges::fill(right, 0.0f);
                const bool valid = mix_stereo(plan, start.mix, start.frame, left, right, *start.scratch);
                start.frame += left.size();
                return valid && misses() == missed;
            };
            std::array<float, playback_block> left, right;
            if (!start.started) {
                start.started = true;
                start.frame = first_sounding(plan, now(), !isolated.empty());
                if (start.mix.compensation) start.mix.compensation->reset();
            }
            // Gives up early when the pace so far cannot reach the playhead in time.
            const auto began = start.frame;
            const auto late = [&](std::uint64_t goal) {
                const std::chrono::duration<double> spent = std::chrono::steady_clock::now() - started;
                if (spent.count() < 0.25) return false;
                const auto pace = static_cast<double>(start.frame - began) / spent.count() - rate;
                return pace <= 0 || spent.count() + static_cast<double>(goal - std::min(goal, start.frame)) / pace > 3;
            };
            for (;;) {
                const auto goal = now() + latency + margin;
                if (start.frame >= goal) break;
                if (goal + rate >= plan.frames) return;
                while (start.frame < goal) {
                    if (token.stop_requested() || playing->read().mode != TransportMode::playing) return;
                    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(playback_block, goal - start.frame));
                    if (!render(std::span(left).first(count), std::span(right).first(count))) return;
                    if (late(goal)) return;
                }
            }
            // Both versions place a tick on a frame, so the fade starts on one.
            start.at = {playback_tick(plan, start.frame - latency).value + 1};
            const auto target = plan.timing.frame(start.at).value + latency;
            while (start.frame < target)
                if (const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(playback_block, target - start.frame));
                    !render(std::span(left).first(count), std::span(right).first(count))) return;
            start.fade = rate / 50;
            start.left.assign(start.fade, 0.0f);
            start.right.assign(start.fade, 0.0f);
            for (std::size_t offset = 0; offset < start.fade; offset += playback_block) {
                const auto count = std::min<std::size_t>(playback_block, start.fade - offset);
                if (!render(std::span(start.left).subspan(offset, count), std::span(start.right).subspan(offset, count))) return;
            }
            start.resume = start.frame;
            start.ready = true;
        }
    public:
    };
    std::unique_ptr<Preparation> pending, monitor_job;
    bool version_expected{};

    // ADR-123: a plug-in in a process of its own is started again only when it cannot keep its notes, at another tempo.
    bool can_warm(const Project& project, bool same_clock) const {
        const auto fits = [&](const InstrumentProvider* provider) {
            return !provider || (provider->isolated_processing ? !same_clock : !provider->affinity.clear);
        };
        const auto inserts = [&](const std::vector<Insert>& items) {
            return std::ranges::none_of(items, [&](const Insert& item) {
                return !fits(devices.processor_effect(item.state.type));
            });
        };
        return inserts(project.master_inserts) &&
            std::ranges::all_of(project.groups, [&](const Group& group) { return inserts(group.inserts); }) &&
            std::ranges::all_of(project.tracks, [&](const Track& track) {
                return inserts(track.inserts) && fits(devices.resolve(track.instrument));
            });
    }

    struct LivePlan {
        std::shared_ptr<const PlaybackPlan> schedule;
        MixPlan mix;
        std::uint64_t schedule_id;
        std::uint64_t loop_frames, generation, epoch, revision;
        std::uint64_t clock; // Schedules with the same clock place every frame alike, so one can continue another.
        PatternId pattern;
        std::optional<LoopTempo> loop{};
        std::uint64_t serial{}; // Of the publication, set before it is offered.
        std::shared_ptr<const std::vector<Click>> clicks{}; // Of the metronome.
        std::uint64_t loop_start{};
        std::unique_ptr<Changeover> changeover{};
    };
    struct Audition {
        PreparedNote note;
        unsigned rate;
        std::shared_ptr<const PlaybackPlan> schedule{};
        MixPlan mix{};
        std::uint64_t start{}; // Of the schedule, in frames
        std::shared_ptr<DiskSchedule> disk{}; // Of a recording heard alone. A schedule has its own.
    };
    std::shared_ptr<const Project> queued_preview;
    std::optional<TickRange> preview_range; // Of a project version. Notes play from the start.
    std::unique_ptr<Preparation> preview_job;
    std::uint64_t preview_epoch{};
    std::atomic<std::uint64_t> completed_preview{};

    void finish_preview(std::uint64_t epoch) {
        if (current_preview && completed_preview.load() == preview_serial.load()) publish_preview({});
        try {
            if (preview_job && preview_job->done.load()) {
                auto ready = std::move(preview_job);
                if (!ready->worker.get_stop_token().stop_requested() && epoch == preview_epoch) {
                    if (ready->failure) std::rethrow_exception(ready->failure);
                    auto mix = prepare_mix(*ready->source, *ready->result, !preview_range, &live_compensation_pool());
                    auto preview = std::make_unique<Audition>(Audition{{}, ready->rate, ready->result, std::move(mix)});
                    auto length = std::min<std::uint64_t>(ready->result->frames, 2ULL * ready->rate);
                    if (preview_range) {
                        const auto& timing = ready->result->timing;
                        preview->start = std::min(timing.frame(preview_range->start).value, ready->result->frames);
                        length = std::min(timing.frame(preview_range->end).value, ready->result->frames) - preview->start;
                    }
                    preview->note.frames = length + preview->mix.latency;
                    publish_preview(std::move(preview));
                }
            }
            if (!preview_job && queued_preview && epoch == preview_epoch)
                preview_job = std::make_unique<Preparation>(std::move(queued_preview), PatternId{}, std::nullopt, device_rate.load(),
                                                            devices, processors, epoch, std::vector<ProcessorBinding>{}, std::nullopt,
                                                            false, TrackId{}, nullptr, &disk, preview_range ? preview_range->start : Tick{});
        } catch (const std::exception& e) { last_error = error_text(e); }
    }
    // One word, so the audio thread never sees half a preview. The schedule scopes the positions.
    static_assert(playback_max_tracks <= 0x10000 && max_groups <= 0x10000);
    static constexpr std::uint64_t level_schedule_mask = 0xffffff;
    static std::uint64_t pack_level(std::uint64_t schedule, LevelPreview level) noexcept {
        return (schedule & level_schedule_mask) << 40 | std::uint64_t{static_cast<std::uint8_t>(level.target)} << 32 |
               std::uint64_t{level.index} << 16 | static_cast<std::uint16_t>(static_cast<std::int16_t>(level.value));
    }
    static LevelPreview unpack_level(std::uint64_t word, std::uint64_t schedule) noexcept {
        if (word >> 40 != (schedule & level_schedule_mask)) return {};
        return {static_cast<LevelPreview::Target>(word >> 32 & 0xff), static_cast<std::uint16_t>(word >> 16 & 0xffff),
                static_cast<std::int16_t>(static_cast<std::uint16_t>(word & 0xffff))};
    }
    std::atomic<std::uint64_t> level_preview{};
    bool level_release{}; // Message thread.
    std::optional<int> dragged_master;
    // Auditions play through the master fader. The message thread follows the fader and, on request, the
    // volume automation at the playhead; the audio thread ramps to it.
    bool audition_automation{};
    TrackId audition_track;
    std::atomic<float> audition_level{1.0f};
    float used_audition_level{1.0f}; // Audio thread.

    void set_audition_level() {
        if (!observed_project) return;
        const auto& project = *observed_project;
        auto level = linear_gain(dragged_master.value_or(project.master_gain));
        if (audition_automation) {
            const auto at = position();
            const auto lane = [&](const std::vector<Automation>& lanes) {
                const auto found = std::ranges::find_if(lanes, [](const Automation& item) {
                    return item.slot.value == 0 && item.parameter == "gain";
                });
                if (found != lanes.end()) level *= linear_gain(static_cast<int>(std::lround(automation_value(*found, at))));
            };
            lane(project.master_automation);
            if (const auto track = std::ranges::find(project.tracks, audition_track, &Track::id); track != project.tracks.end()) {
                lane(track->automation);
                if (const auto group = std::ranges::find(project.groups, track->output, &Group::id); group != project.groups.end())
                    lane(group->automation);
            }
        }
        audition_level.store(level, std::memory_order_relaxed);
    }
    std::uint64_t used_level{}; // Audio thread.

    void settle_level_preview() {
        if (!level_release || (current && !plan_ready() && !plan_failed)) return;
        level_release = false;
        dragged_master.reset();
        level_preview.store(0);
    }

    struct MixerRuntime {
        std::array<float, 8192> live_l{}, live_r{};
        bool shared_input{};
        MixScratch scratch;
        std::array<StereoLevel, playback_max_tracks + max_groups + 1> peaks{};
        std::array<StereoLevel, playback_max_tracks> from{}, target{};
        std::array<SendLevel, playback_max_tracks * max_sends> sends_from{}, sends_target{}; // By send_index().
        std::array<std::pair<SendId, std::size_t>, playback_max_tracks * max_sends> sends{}; // And its group.
        std::array<float, max_groups> groups_from{}, groups_target{};
        std::array<float, playback_max_tracks> polarity_from{}, polarity_target{};
        std::array<float, playback_max_tracks + max_groups + 1> effects_from{}, effects_target{}; // As MixRamp::effects_from.
        float master_from{}, master_target{};
        ItemRamp item{};
        unsigned ramp_elapsed{}, ramp_frames{}, clip_frames{};
    };
    struct MeterStorage {
        std::array<std::atomic<std::uint64_t>, playback_max_tracks + max_groups + 1> values{};
    };
    static_assert(std::atomic<const LivePlan*>::is_always_lock_free);
    static_assert(std::atomic<const Audition*>::is_always_lock_free);
    static_assert(std::atomic<std::int64_t>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::unique_ptr<MixerRuntime> mixer = std::make_unique<MixerRuntime>();
    std::unique_ptr<EffectTap> tap = std::make_unique<EffectTap>();
    std::unique_ptr<MeterStorage> meters = std::make_unique<MeterStorage>();
    std::atomic<std::uint64_t> meter_serial{}, meter_generation{~std::uint64_t{}}, meter_plan{~std::uint64_t{}};
    std::atomic<bool> master_clip{};
    std::shared_ptr<const Project> prepared, observed_project;
    Tick extent{};
    PatternId preview_pattern;
    std::optional<LoopTempo> loop; // Of the preview pattern.
    std::optional<unsigned> chosen_tempo;
    Tick loop_playhead{};
    unsigned prepared_rate{};
    DiskReader disk;
    std::uint64_t disk_wait{}, preview_disk_wait{}; // Audio thread: frames left to wait for the disk before playback starts anyway.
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
    std::uint64_t used_clock{}, clock_generation{};
    // Audio thread only: discontinuity tracking, presented origin and compensation warm-up.
    bool continuous{};
    bool entering{};           // The next schedule was run up to `frame` by a worker.
    std::size_t live_offset{}; // Of the running part of the block in the live input.
    const Compensation* used_compensation{};
    std::uint64_t origin{}, warmup{}, clear_epoch{};
    // Audio thread requests, owner acknowledges. Unequal values hold the processors.
    std::atomic<std::uint64_t> clear_wanted{}, clear_done{};
    std::atomic<const PlaybackPlan*> clear_schedule{};
    std::atomic<std::uint64_t> clear_count{};
    std::atomic<unsigned> compensation_state{}; // 0 presenting or idle, 1 clearing, 2 warming up
    // Audio thread raises after a processor timing change; the message thread stops and rebuilds.
    std::atomic<bool> timing_halt{};
    std::atomic<std::uint64_t> timing_faults{};
    bool timing_rebuild{};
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

    // The reader looks where playback goes next. While it plays, the audio thread says so with every block.
    void follow_playhead() {
        if (!current || !current->schedule->disk) return;
        const auto& schedule = *current->schedule;
        schedule.disk->frame.store(schedule.timing.frame(std::min(position(), schedule.length)).value);
        disk.wake();
    }

    void publish(std::unique_ptr<LivePlan> plan, bool reuse = false, const Project* source = nullptr, bool continues = false) {
        // Reserve before transferring ownership. Publication and reclamation run on the message thread.
        if (current && plan && plan->changeover) plan->changeover->previous = std::move(current);
        else if (current) retired.push_back(std::move(current));
        if (!reuse) previewing = false;
        current = std::move(plan);
        continues |= current && current->changeover;
        if (current && !reuse && source) hosts.published(*current->schedule, *source, devices);
        const auto serial = plan_id.load() + 1;
        if (current) current->serial = serial;
        if (current && current->schedule->disk) {
            auto& streamed = *current->schedule->disk;
            streamed.loop_start.store(current->loop_start);
            streamed.loop_end.store(current->loop_frames ? current->loop_start + current->loop_frames : 0);
            follow_playhead();
        }
        offered.store(current.get());
        // A block that is being rendered stays valid when the new plan continues the old one.
        if (!continues) cursor.control([](auto& p) { ++p.generation; p.processed = false; });
        plan_id.store(serial);
        collect();
    }

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override {
        const auto rate = static_cast<unsigned>(std::lround(device->getCurrentSampleRate()));
        device_epoch.fetch_add(1);
        device_rate.store(rate);
        device_info.store((std::uint64_t(device->getActiveOutputChannels().countNumberOfSetBits()) << 40) |
            (std::uint64_t(device->getCurrentBufferSizeSamples()) << 20) | rate);
        device_inputs.store(static_cast<unsigned>(device->getActiveInputChannels().countNumberOfSetBits()));
        output_delay.store(static_cast<unsigned>(std::max(0, device->getOutputLatencyInSamples())));
        device_round_trip.store(device->getInputLatencyInSamples() + device->getOutputLatencyInSamples());
        reset_audio_state(rate);
    }

    void audioDeviceStopped() override {
        midi.outputs.cancel();
        midi.outputs.begin(midi_time(), 0, 0, false);
        midi.outputs.finish();
        // JUCE serializes this with the last I/O callback, including on removal.
        // Consume a final panic before invalidating the old rate and instance.
        auto* job = offered_live_monitor.load();
        live_monitor_hazard.store(job);
        if (job && offered_live_monitor.load() == job && job->epoch == device_epoch.load()) {
            std::array<float, 1> l{}, r{};
            mixer->scratch.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
            job->result->render(midi.inputs, midi_time(), mixer->scratch, l, r, true, true);
            job->retire.store(true);
            offered_live_monitor.store(nullptr);
        }
        live_monitor_hazard.store(nullptr);
        midi.inputs.reset();
        device_epoch.fetch_add(1);
        device_rate.store(0);
        device_info.store(0);
        device_inputs.store(0);
        input_levels.clear();
        // Nothing more arrives. No callback runs here, so this may stand in for the audio thread.
        if (auto* item = take.acquire()) {
            item->recorder.conclude(0);
            take.release();
        }
        cursor.control([](auto& p) { if (p.mode == TransportMode::playing) p.mode = TransportMode::paused; });
    }

    void audioDeviceIOCallbackWithContext(const float* const* inputs, int received, float* const* outputs, int channels,
                                          int count, const juce::AudioIODeviceCallbackContext&) override {
        using Clock = std::chrono::steady_clock;
        const auto started = Clock::now();
        const struct Streaming {
            DiskReader& reader;
            explicit Streaming(DiskReader& used) noexcept : reader(used) { reader.enter(); }
            ~Streaming() { reader.leave(); }
        } streaming{disk};
        // Keep the final quarter of the hardware period for mixing and publication.
        const auto callback_rate = device_rate.load();
        mixer->scratch.deadline = started + std::chrono::nanoseconds(
            callback_rate ? std::int64_t{count} * 750'000'000 / callback_rate : 0);
        mixer->scratch.available_nanos = callback_rate ? static_cast<std::uint64_t>(count) * 1'000'000'000 / callback_rate : 0;
        ++mixer->scratch.callback;
        for (int channel = 0; channel < channels; ++channel)
            if (outputs[channel]) std::fill_n(outputs[channel], count, 0.0f);
        const auto heard = static_cast<std::size_t>(std::max(0, received));
        const auto frames = static_cast<std::size_t>(count);
        rendered_block = {};
        input_levels.update(inputs, heard, frames, callback_rate);
        int first = 0;
        while (first < channels && outputs[first] == nullptr) ++first;
        if (first == channels) return;
        std::span<float> output{outputs[first], static_cast<std::size_t>(count)};
        int second = first + 1;
        while (second < channels && outputs[second] == nullptr) ++second;
        std::span<float> right = second < channels ? std::span(outputs[second], output.size()) : std::span<float>{};
        const auto position = cursor.read();
        bool midi_done = false;
        mixer->shared_input = false;
        bool rendered = false;
        if (render_probe(inputs, heard, output)) {
            continuous = false;
            if (silent) std::ranges::fill(output, 0.0f);
            return;
        }
        midi.outputs.begin(midi_time(started), static_cast<unsigned>(count), callback_rate,
                           position.mode == TransportMode::playing, position.mode == TransportMode::ended);
        if (position.mode == TransportMode::playing) {
            // The hazard protects the plan once it is still offered afterwards. Each new attempt means a new publication.
            const auto* plan = offered.load();
            hazard.store(plan);
            for (int attempt = 0; attempt < 8 && offered.load() != plan; ++attempt) hazard.store(plan = offered.load());
            if (plan && offered.load() == plan && plan->epoch == device_epoch.load() && plan->schedule->rate == device_rate.load()) {
                auto* count_down = lead.acquire();
                if (count_down && !count_down->done.load()) {
                    continuous = false;
                    if (!count_down->frame) click_sound.stop();
                    click_sound.render(count_down->clicks, count_down->frame, output, right);
                    count_down->frame += frames;
                    if (count_down->frame >= count_down->length) count_down->done.store(true);
                } else {
                    auto* holder = writing.acquire();
                    auto* recorded = holder ? &(*holder)->capture : nullptr;
                    auto now = midi_time(started);
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
                    if (verify_stamp) now = verify_stamp;
#endif
                    if (recorded) recorded->begin(now, callback_rate, output_delay.load() + plan->mix.latency);
                    midi.inputs.capture = recorded;
                    midi_done = render_midi(now, callback_rate, output, right, plan->schedule.get());
                    midi.inputs.capture = nullptr;
                    if (plan->changeover && !plan->changeover->done.load()) render_changeover(*plan, output, right, position);
                    else render_block(*plan, output, right, plan->serial, position);
                    if (recorded && rendered_block.advanced) recorded->advance(frames);
                    writing.release();
                }
                lead.release();
                rendered = true;
            }
            hazard.store(nullptr);
        }
        // A callback without playback breaks continuity: the next play starts a new epoch.
        if (!rendered) {
            continuous = false;
            compensation_state.store(0, std::memory_order_relaxed);
            click_sound.stop();
        }
        if (!midi_done) {
            auto now = midi_time(started);
#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
            if (verify_stamp) now = verify_stamp;
#endif
            auto* holder = writing.acquire();
            auto* final_pass = holder ? holder->get() : nullptr;
            const auto cutoff = final_pass ? final_pass->cutoff.load() : 0;
            if (cutoff && !final_pass->drained.load()) {
                final_pass->capture.finish(now, cutoff);
                midi.inputs.capture = &final_pass->capture;
                render_midi(now, callback_rate, output, right);
                midi.inputs.capture = nullptr;
                final_pass->capture.advance(0);
                midi.inputs.reset();
                final_pass->drained.store(true);
            } else render_midi(now, callback_rate, output, right);
            writing.release();
        }
        midi.outputs.finish();
        capture_take(inputs, heard, frames);
        render_monitor(inputs, heard, output, right);
        render_audition(output, right);
        for (auto channel : {output, right})
            for (auto& sample : channel) sample = silent ? 0.0f : std::clamp(sample, -1.0f, 1.0f);
        if (position.mode == TransportMode::playing) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - started).count();
            const auto rate = device_rate.load();
            if (rate && elapsed > std::int64_t{count} * 1'000'000'000 / rate)
                profile_late.fetch_add(1, std::memory_order_relaxed);
            if (silent) {
                const auto used = profile_count.load();
                if (used < durations.size()) {
                    durations[used] = static_cast<std::uint64_t>(elapsed / 1000);
                    profile_count.store(used + 1);
                }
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
            used_audition_level = audition_level.load(std::memory_order_relaxed);
            preview_disk_wait = std::uint64_t{rate} * 5;
        }
        if (auto* streamed = preview->schedule ? preview->schedule->disk.get() : preview->disk.get()) {
            const auto at = preview->start + preview_frame;
            streamed->frame.store(at);
            if (preview_disk_wait && !streamed->ready(at, rate / 2)) {
                preview_disk_wait -= std::min<std::uint64_t>(preview_disk_wait, output.size());
                preview_hazard.store(nullptr);
                return;
            }
            preview_disk_wait = 0;
        }
        const auto level_from = used_audition_level;
        const auto level_to = audition_level.load(std::memory_order_relaxed);
        used_audition_level = level_to;
        bool nonzero = false;
        std::array<float, playback_block> scratch;
        for (std::size_t offset = 0; offset < output.size() && preview_frame < preview->note.frames;) {
            const auto count = std::min({output.size() - offset, scratch.size(),
                                         static_cast<std::size_t>(preview->note.frames - preview_frame)});
            auto block = std::span(scratch).first(count);
            std::ranges::fill(block, 0.0f);
            std::array<float, playback_block> stereo{};
            auto other = preview->schedule || preview->note.stereo() ? std::span(stereo).first(count) : block;
            if (preview->schedule)
                mix_stereo(*preview->schedule, preview->mix, preview->start + preview_frame, block, other, mixer->scratch);
            else if (preview->note.stereo()) preview->note.add(preview_frame, block, other);
            else preview->note.add(preview_frame, block);
            if (preview_serial.load() != request) break;
            for (std::size_t i = 0; i < count; ++i) {
                const auto level = std::lerp(level_from, level_to, static_cast<float>(offset + i) / static_cast<float>(output.size()));
                output[offset + i] += level * (right.empty() ? (block[i] + other[i]) * 0.5f : block[i]);
                if (!right.empty()) right[offset + i] += level * other[i];
                nonzero |= std::max(std::abs(block[i]), std::abs(other[i])) > 0.001f;
            }
            preview_frame += count;
            offset += count;
        }
        if (preview_frame >= preview->note.frames) completed_preview.store(request);
        preview_hazard.store(nullptr);
        if (silent && nonzero) audition_seen.store(true);
    }

    void render_changeover(const LivePlan& live, std::span<float> output, std::span<float> right, TransportPosition position) noexcept {
        auto& change = *live.changeover;
        const auto& before = *change.previous;
        // After a seek, a stop or a late start the new version begins like any other schedule.
        if (!continuous || position.generation != used_request || used_schedule != before.schedule_id || warmup || (!change.awaited && frame > change.from) ||
            clear_done.load() != clear_wanted.load()) {
            change.done.store(true);
            render_block(live, output, right, live.serial, position);
            return;
        }
        change.awaited = true;
        const auto first = frame;
        const auto length = static_cast<std::uint64_t>(change.left.size());
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(output.size(), change.from + length - first));
        render_block(before, output.first(count), right.empty() ? right : right.first(count), before.serial, position);
        if (frame != first + count) return; // Control intervened or the song ended.
        for (std::size_t i = 0; i < count; ++i) {
            if (first + i < change.from) continue;
            const auto at = static_cast<std::size_t>(first + i - change.from);
            const auto part = (static_cast<float>(at) + 0.5f) / static_cast<float>(length);
            const auto level = part * part * (3.0f - 2.0f * part);
            output[i] = std::lerp(output[i], right.empty() ? (change.left[at] + change.right[at]) * 0.5f : change.left[at], level);
            if (!right.empty()) right[i] = std::lerp(right[i], change.right[at], level);
        }
        if (first + count < change.from + length) return;
        frame = change.resume;
        origin = frame - live.mix.latency;
        used_clock = live.clock;
        used_compensation = live.mix.compensation.get();
        entering = true;
        change.done.store(true);
        if (count == output.size()) return;
        const auto next = cursor.read();
        if (next.generation != position.generation || next.mode != TransportMode::playing) return;
        live_offset = count;
        render_block(live, output.subspan(count), right.empty() ? right : right.subspan(count), live.serial, next);
        live_offset = 0;
    }

    void render_block(const LivePlan& live, std::span<float> output, std::span<float> right, std::uint64_t serial,
                      TransportPosition position) noexcept {
        const auto& plan = *live.schedule;
        const auto channels = plan.tracks.size();
        auto& work = *mixer;
        if (timing_halt.load(std::memory_order_acquire)) {
            std::ranges::fill(output, 0.0f);
            std::ranges::fill(right, 0.0f);
            return;
        }
        const auto request = position.generation;
        const auto same_schedule = used_schedule == live.schedule_id;
        const auto continues = same_schedule || used_clock == live.clock;
        // ADR-031 transport epoch: play, seek, restart, schedule replacement and a changed
        // compensation layout restart every retained processor and delay line from the
        // presented position. Continuous blocks, scalar mix changes and schedules that
        // continue the one before (ADR-065) keep their state.
        auto discontinuous = !continuous || live.mix.compensation.get() != used_compensation;
        if (request != used_request || serial != used_plan) {
            discontinuous |= !continues || !position.processed;
            used_request = request;
        }
        continuous = true;
        used_clock = live.clock;
        // Only instruments that keep their notes can carry their notes into another schedule.
        if (!discontinuous && !same_schedule && !std::exchange(entering, false))
            for (const auto& track : plan.processors) if (!track.lane->keeps_notes) track.lane->next = ~std::uint64_t{};
        if (discontinuous) {
            entering = false;
            frame = plan.timing.frame(std::min(position.tick, plan.length)).value;
            disk_wait = std::uint64_t{plan.rate} * 5;
            origin = frame;
            warmup = live.mix.latency;
            used_compensation = live.mix.compensation.get();
            if (live.mix.compensation) live.mix.compensation->reset();
            bool owner_clear = false;
            for (const auto& track : plan.processors) { track.lane->next = ~std::uint64_t{}; owner_clear |= track.lane->affinity.clear; }
            for (const auto& lane : plan.effect_lanes) { lane->next = ~std::uint64_t{}; owner_clear |= lane->affinity.clear; }
            if (owner_clear) {
                // The owner clears history on its next service. Until then nothing touches the
                // processors, the output is explicitly silent and the cursor holds.
                clear_schedule.store(&plan, std::memory_order_relaxed);
                clear_wanted.store(++clear_epoch, std::memory_order_release);
            }
        }

        const auto level_word = level_preview.load();
        const auto level = unpack_level(level_word, live.schedule_id);
        if (serial != used_plan || level_word != used_level) {
            const auto t = work.ramp_frames != 0
                ? static_cast<float>(work.ramp_elapsed) / static_cast<float>(work.ramp_frames) : 1.0f;
            const auto retarget = [&](float& from, float& target, float next) {
                from = same_schedule ? std::lerp(from, target, t) : next;
                target = next;
            };
            for (std::size_t i = 0; i < channels; ++i) {
                const auto next = track_level(live.mix, i, level);
                retarget(work.from[i].left, work.target[i].left, next.left);
                retarget(work.from[i].right, work.target[i].right, next.right);
                retarget(work.polarity_from[i], work.polarity_target[i], polarity_level(live.mix.routes[i]));
                const auto& sends = live.mix.routes[i].sends;
                for (std::size_t k = 0; k < sends.size(); ++k) {
                    const auto at = send_index(i, k);
                    const auto to = send_level(live.mix, i, k, level);
                    auto& from = work.sends_from[at];
                    auto& target = work.sends_target[at];
                    // Another send, or one that moved to another group, fades in.
                    if (const std::pair feeds{sends[k].id, sends[k].group}; std::exchange(work.sends[at], feeds) != feeds) from = target = {};
                    retarget(from.post, target.post, to.post);
                    retarget(from.pre, target.pre, to.pre);
                }
                std::fill_n(work.sends.begin() + static_cast<std::ptrdiff_t>(send_index(i, sends.size())), max_sends - sends.size(),
                            std::pair<SendId, std::size_t>{});
            }
            for (std::size_t i = 0; i < live.mix.groups.size(); ++i)
                retarget(work.groups_from[i], work.groups_target[i], group_level(live.mix, i, level));
            retarget(work.master_from, work.master_target, master_level(live.mix, level));
            const auto effects = [&](std::size_t node, const ChainSwitch& chain) {
                retarget(work.effects_from[node], work.effects_target[node], effects_level(chain));
            };
            for (std::size_t i = 0; i < channels; ++i) effects(i, live.mix.routes[i].effects);
            for (std::size_t i = 0; i < live.mix.groups.size(); ++i) effects(channels + i, live.mix.groups[i].effects);
            effects(channels + live.mix.groups.size(), live.mix.master_effects);
            // The moving item keeps its place after the gesture, until it has returned to its own gain.
            if (!same_schedule) work.item = {};
            if (level.target == LevelPreview::Target::item && level.index < plan.regions.size() && work.item.index != level.index) {
                const auto own = item_level(plan.regions[level.index]);
                work.item = {level.index, own, own};
            }
            if (work.item.index < plan.regions.size())
                retarget(work.item.from, work.item.target, item_level(plan.regions[work.item.index], level));
            work.ramp_frames = same_schedule ? std::max(1u, plan.rate / 200) : 0;
            work.ramp_elapsed = 0;
            used_plan = serial;
            used_level = level_word;
            used_schedule = live.schedule_id;
        }
        if (clear_done.load(std::memory_order_acquire) != clear_wanted.load(std::memory_order_relaxed)) {
            compensation_state.store(1, std::memory_order_relaxed);
            std::ranges::fill(output, 0.0f);
            std::ranges::fill(right, 0.0f);
            return;
        }
        if (plan.disk) {
            plan.disk->frame.store(frame);
            // Playback starts once its first sounds are in memory. A disk that takes longer than this leaves gaps instead.
            if (disk_wait && !plan.disk->ready(frame, static_cast<std::uint64_t>(DiskReader::start_seconds * plan.rate))) {
                disk_wait -= std::min<std::uint64_t>(disk_wait, output.size());
                compensation_state.store(1, std::memory_order_relaxed);
                std::ranges::fill(output, 0.0f);
                std::ranges::fill(right, 0.0f);
                return;
            }
        }
        disk_wait = 0;
        const auto latency = live.mix.latency;
        compensation_state.store(warmup ? 2 : 0, std::memory_order_relaxed);
        auto peaks = std::span(work.peaks).first(channels + live.mix.groups.size() + 1);
        std::ranges::fill(peaks, StereoLevel{});
        std::array<float, playback_block> mono_right{};
        auto next_frame = frame;
        const auto loop_end = live.loop_start + live.loop_frames;
        // The place in the loop that is heard when `at` is processed, behind the compensation.
        const auto behind = [&](std::uint64_t at) {
            return live.loop_start + (at - live.loop_start + live.loop_frames - latency % live.loop_frames) % live.loop_frames;
        };
        const auto block_start = frame;
        const bool click = live.clicks && metronome.load(std::memory_order_relaxed);
        if (!click) click_sound.stop();
        MixPool* pool = multicore_live.load(std::memory_order_acquire)
            ? live_pool_pointer.load(std::memory_order_acquire) : nullptr;
        for (std::size_t offset = 0; offset < output.size();) {
            if (live.loop_frames && next_frame >= loop_end) next_frame = live.loop_start;
            auto count = std::min(playback_block, output.size() - offset);
            if (live.loop_frames) count = static_cast<std::size_t>(std::min<std::uint64_t>(count, loop_end - next_frame));
            midi.outputs.render(plan, next_frame, count, live_offset + offset, latency, output_delay.load(),
                                live.loop_frames ? loop_end : plan.frames, discontinuous && offset == 0, live.loop_frames, serial,
                                !live.loop_frames ? MidiClockLoop::none : live.pattern.value ? MidiClockLoop::pattern : MidiClockLoop::recording,
                                live.loop_start);
            auto l = output.subspan(offset, count);
            auto r = right.empty() ? std::span(mono_right).first(count) : right.subspan(offset, count);
            if (work.shared_input) {
                work.scratch.live_left = std::span(work.live_l).subspan(live_offset + offset, count);
                work.scratch.live_right = std::span(work.live_r).subspan(live_offset + offset, count);
            }
            const bool valid_timing = mix_stereo(plan, live.mix, next_frame, l, r, work.scratch, peaks,
                    {std::span(work.from).first(channels), work.master_from, work.ramp_elapsed, work.ramp_frames,
                     std::span<const SendLevel>(work.sends_from).first(channels * max_sends),
                     std::span(work.groups_from).first(live.mix.groups.size()), level, work.item,
                     std::span<const float>(work.polarity_from).first(channels),
                     std::span<const float>(work.effects_from).first(channels + live.mix.groups.size() + 1)}, tap.get(), pool);
            if (!pool) live_serial_blocks.fetch_add(1, std::memory_order_relaxed);
            work.scratch.live_left = {};
            work.scratch.live_right = {};
            if (!valid_timing) {
                // The compensation no longer matches the processors. Suppress the callback, hold the
                // cursor and invalidate the epoch.
                continuous = false;
                timing_faults.fetch_add(1, std::memory_order_relaxed);
                timing_halt.store(true, std::memory_order_release);
                std::ranges::fill(output, 0.0f);
                std::ranges::fill(right, 0.0f);
                return;
            }
            std::size_t held{};
            if (warmup) {
                // The first D frames after a discontinuity precede the presented position.
                const auto silent = held = static_cast<std::size_t>(std::min<std::uint64_t>(warmup, count));
                std::fill_n(l.begin(), silent, 0.0f);
                std::fill_n(r.begin(), silent, 0.0f);
                warmup -= silent;
            }
            work.ramp_elapsed = std::min(work.ramp_frames, work.ramp_elapsed + static_cast<unsigned>(count));
            for (std::size_t i = 0; i < count; ++i) {
                peaks.back().left = std::max(peaks.back().left, std::abs(l[i]));
                peaks.back().right = std::max(peaks.back().right, std::abs(r[i]));
                if (right.empty()) l[i] = (l[i] + r[i]) * 0.5f;
            }
            // After the meters, so that they show the music alone. The clicks sit where the music does, behind the compensation.
            if (click && held < count) {
                auto from = live.loop_frames ? behind(next_frame + held) : next_frame + held - latency;
                for (auto place = held; place < count; from = live.loop_start) {
                    const auto size = live.loop_frames ? std::min<std::size_t>(count - place, loop_end - from) : count - place;
                    click_sound.render(*live.clicks, from, l.subspan(place, size),
                                       right.empty() ? std::span<float>{} : r.subspan(place, size));
                    place += size;
                }
            }
            offset += count;
            next_frame += count;
        }
        const auto end = plan.frames + latency;
        next_frame = live.loop_frames ? (next_frame >= loop_end ? live.loop_start : next_frame) : std::min(end, next_frame);
        // The presented position trails the processed sources by D and holds during warm-up.
        const auto presented = warmup ? origin : live.loop_frames
            ? behind(next_frame)
            : std::max(origin, next_frame - std::min(next_frame, latency));
        if (!live.loop_frames && next_frame == end) midi.inputs.reset();
        if (!cursor.publish(position, playback_tick(plan, presented), !live.loop_frames && next_frame == end)) {
            // An edit that replaces the schedule keeps the place, and the clock runs on.
            const auto now = cursor.read();
            if (now.tick == position.tick && now.mode == position.mode) midi.outputs.cancel_notes();
            else midi.outputs.cancel();
            // A stale block is silent, but retained DSP already consumed its input.
            // A seek or schedule change explicitly resets the cursor on the next block.
            if (!plan.processors.empty() || !plan.effect_lanes.empty()) frame = next_frame;
            std::ranges::fill(output, 0.0f);
            std::ranges::fill(right, 0.0f);
            return;
        }
        frame = next_frame;
        rendered_block = {true, block_start, next_frame};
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
