#pragma once

#include <kj/playback.hpp>
#include <kj/render.hpp>
#include "MidiPorts.hpp"
#include "DeviceHosting.hpp"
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
        : devices(catalog), silent(verify_silently) { manager.addAudioCallback(this); }
    ~Transport() override { begin_shutdown(); }

    ProcessorDomain& domain() noexcept { return processors; }
    // Copies the live input of one processor insert for its open editor. Read on the message thread.
    EffectTap& effect_tap() noexcept { return *tap; }
    unsigned output_rate() const noexcept { return device_rate.load(); }

    MidiPorts midi;
    // Prepares the selected instrument before the first typed key.
    void arm_typing() noexcept { typing_active = true; }
    void play_key(unsigned pitch, unsigned velocity, const std::shared_ptr<const Project>& project, TrackId selected) {
        typing_active = true;
        service_midi(project, selected);
        if (!midi.inputs.queues[0].push({midi_time(), 1, {0, pitch, velocity, 0, velocity != 0}}))
            midi.inputs.overload.store(true);
    }

    void service_midi(const std::shared_ptr<const Project>& project, TrackId selected) {
        if (closing) return;
        const auto found = std::ranges::find(project->tracks, selected, &Track::id);
        const auto valid = found != project->tracks.end() && !audio_only(found->instrument);
        const auto& route = found != project->tracks.end() ? found->midi : MidiRoute{};
        const auto enabled = midi.sync(route);
        if (!enabled && !typing_active && !monitor) return;
        if ((enabled || typing_active) && !has_output() && !attempted) open();
        const auto epoch = device_epoch.load();
        const auto rate = device_rate.load();
        if (played != selected || played_route != route || monitor_epoch != epoch ||
            played_type != (valid ? found->instrument.type : std::string{})) {
            midi.inputs.reset();
            played = selected;
            played_route = route;
            played_type = valid ? found->instrument.type : std::string{};
            monitor_epoch = epoch;
            if (monitor) {
                monitor->retire.store(true);
                monitor->worker.request_stop();
            }
        }
        // Rebuild edited settings at the next key gap. Unrelated commits,
        // including new notes and clips, leave the monitor running.
        if (valid && monitor && !monitor->retire.load() && monitor->source != project) {
            const auto& prior = *monitor->source;
            const auto old = std::ranges::find(prior.tracks, selected, &Track::id);
            if (old == prior.tracks.end() || old->instrument != found->instrument || prior.groups != project->groups ||
                prior.master_gain != project->master_gain || prior.master_inserts != project->master_inserts ||
                !std::ranges::equal(prior.tracks, project->tracks, [](const Track& a, const Track& b) {
                    return a.id == b.id && a.mix == b.mix && a.parent == b.parent && a.output == b.output &&
                           a.sends == b.sends && a.inserts == b.inserts && a.automation == b.automation;
                })) {
                if (monitor->reported) monitor->retire.store(true);
                else monitor->refresh.store(true);
            }
            monitor->source = project;
        }
        if (monitor && monitor->done.load()) {
            if (monitor->retire.load()) {
                if (!rate || monitor->epoch != epoch || offered_monitor.load() == nullptr) {
                    offered_monitor.store(nullptr);
                    if (monitor_hazard.load() != monitor.get()) monitor.reset();
                }
            } else if (monitor->result) {
                offered_monitor.store(monitor.get());
            } else if (!monitor->reported) {
                monitor->reported = true;
                midi.inputs.missing.store(true);
            }
        }
        if (!monitor && rate && valid && (enabled || typing_active))
            monitor = std::make_unique<MonitorJob>(project, selected, rate, devices, processors, epoch);
        discard_midi.store(!valid || (monitor && monitor->reported));
    }
    void begin_shutdown() {
        if (closing) return;
        closing = true;
        hosts.clear();
        stop();
        if (pending) pending->worker.request_stop();
        if (monitor) monitor->worker.request_stop();
        manager.removeAudioCallback(this);
        offered_monitor.store(nullptr);
        if (monitor && monitor->done.load()) monitor.reset();
        publish({});
        collect();
    }

    bool drained() {
        service_clear();
        processors.service();
        collect();
        if (pending && pending->done.load()) pending.reset();
        if (preview_job && preview_job->done.load()) preview_job.reset();
        if (closing && monitor && monitor->done.load()) monitor.reset();
        if (closing && monitor) return false;
        return closing && hosts.drained() && !pending && !preview_job && !processors.outstanding();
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
        last_error = manager.initialise(0, 2, device_state.get(), true);
        device_failed = last_error.isNotEmpty() || !has_output();
        if (device_failed && last_error.isEmpty()) last_error = "No active audio output";
        return !device_failed;
    }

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
        if (monitor) {
            monitor->retire.store(true);
            monitor->worker.request_stop();
        }
        hosts.clear();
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

    void update(std::shared_ptr<const Project> project) {
        if (closing) return;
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
            ++requested;
            if (observed_project && (preview_job || queued_preview || (current_preview && current_preview->schedule)))
                cancel_audition();
            observed_project = project;
            hosts.observe(*project, devices);
            extent = pattern ? pattern->length : playback_extent(*project);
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
        if (pending && (pending->generation != requested || pending->source != project ||
                        pending->pattern != preview_pattern || pending->rate != rate))
            pending->worker.request_stop();
        if (pending && pending->worker.get_stop_token().stop_requested() && pending->done.load())
            pending.reset();
        processors.service();
        finish_preview(epoch);
        if (rate == 0 || (prepared == project && prepared_rate == rate && prepared_epoch == epoch &&
                          (!current || current->generation == requested))) return;
        try {
            const auto same_output = current && !timing_rebuild && rate == prepared_rate && prepared;
            if (same_output) hosts.settle(*project, *current->schedule, current->mix, devices);
            const auto reuse = same_output && current->loop == loop &&
                std::ranges::equal(prepared->tracks, project->tracks, [&](const Track& a, const Track& b) {
                    // Automation of the instrument shapes prepared notes, so it belongs to the schedule.
                    return a.id == b.id && a.clips == b.clips && a.parent == b.parent && plays_into_parent(a) == plays_into_parent(b) &&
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
            if (!reuse && previewing) cancel_parameter_preview();
            std::shared_ptr<const PlaybackPlan> schedule;
            if (reuse) schedule = current->schedule;
            else if (uses_processor_effects(*project, devices) || std::ranges::any_of(project->tracks, [this](const Track& track) {
                const auto* provider = devices.resolve(track.instrument);
                return provider && provider->create_processor;
            })) {
                if (!pending) {
                    hosts.observe(*project, devices);
                    // Unchanged devices keep running and move to the new schedule. A timing change needs fresh ones.
                    auto bindings = hosts.prepare(*project, current && !timing_rebuild ? &current->mix : nullptr, rate);
                    // Continue the last admitted schedule until its replacement is complete. While stopped it
                    // stays only to keep the devices the replacement adopts.
                    if (current && !running() && std::ranges::none_of(bindings, [](const auto& b) { return b.lane != nullptr; })) {
                        publish({});
                        prepared.reset();
                    }
                    pending = std::make_unique<Preparation>(project, preview_pattern, loop, rate, devices, processors, requested,
                                                            std::move(bindings));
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
                    prepare_pattern_playback(*project, pattern->id, *loop, rate, devices) : prepare_playback(*project, rate, devices));
            }
            if (device_epoch.load() != epoch) return;
            const auto loop_frames = pattern ? schedule->timing.frame(pattern->length).value : 0;
            if (pattern && loop_frames == 0) throw Error(ErrorCode::invalid, "Pattern is shorter than one audio frame");
            auto mix = prepare_mix(*project, *schedule, pattern != nullptr, &live_compensation_pool());
            // ADR-065: a schedule with the same clock that keeps an instrument edited in place takes over without a restart.
            const auto continues = reuse || (same_output && current->loop_frames == loop_frames && current->pattern == preview_pattern && current->loop == loop &&
                prepared->tempos == project->tempos && prepared->meters == project->meters &&
                std::ranges::any_of(schedule->processors, [&](const ProcessorTrack& track) {
                    return track.lane->in_place && std::ranges::find(current->schedule->processors, track.lane, &ProcessorTrack::lane) !=
                                                   current->schedule->processors.end();
                }));
            // Same channels and delay layout: keep the running delay lines so the change stays continuous.
            if (continues && mix.compensation && schedule->tracks == current->schedule->tracks && same_compensation(current->mix, mix))
                mix.compensation = current->mix.compensation;
            auto next = std::make_unique<LivePlan>(LivePlan{std::move(schedule), std::move(mix),
                reuse ? current->schedule_id : ++schedule_generation, loop_frames, requested, epoch, source_revision,
                continues ? current->clock : ++clock_generation, preview_pattern, loop});
            if (device_epoch.load() != epoch || observed_project != project || next->generation != requested) return;
            editing = false;
            publish(std::move(next), reuse, project.get(), continues);
            last_error = std::exchange(timing_rebuild, false)
                ? "A plug-in changed its latency. Playback stopped and delay compensation was rebuilt." : "";
            plan_failed = false;
        } catch (const std::exception& e) {
            pause();
            publish({});
            last_error = error_text(e);
            plan_failed = true;
        }
        prepared = std::move(project);
        prepared_rate = rate;
        prepared_epoch = epoch;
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
            if (command.position.value < 0 || command.position > extent) return TransportError::outside_extent;
            seek(command.position);
            return TransportError::none;
        case TransportAction::play:
            if (running() || pending_play()) return TransportError::none;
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
        midi.inputs.reset();
        cancel_intent();
        cursor.control([](auto& p) { if (p.mode == TransportMode::playing) p.mode = TransportMode::paused; });
    }

    void stop() {
        midi.inputs.reset();
        cancel_intent();
        cursor.control([](auto& p) { p.mode = TransportMode::stopped; p.tick = {}; p.processed = false; });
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
        if (pitch > 127 || velocity == 0 || velocity > 127 || !open()) return false;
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
        if (!open()) return false;
        try {
            const auto rate = device_rate.load();
            cancel_audition();
            auto note = prepare_asset_audition(asset, rate, request);
            if (note.frames == 0) return false;
            publish_preview(std::make_unique<Audition>(Audition{std::move(note), rate}));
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
        if (range.start >= range.end || !open()) return false;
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
    std::unique_ptr<juce::XmlElement> device_state; // Saved device setup applied by open().

#ifdef KJ_ENABLE_DESKTOP_VERIFICATION
    // Deterministic device fakes: start an output at a rate and drive the callback directly.
    void verify_device(unsigned rate, unsigned block) {
        device_epoch.fetch_add(1);
        device_rate.store(rate);
        device_info.store((std::uint64_t{2} << 40) | (std::uint64_t{block} << 20) | rate);
        used_request = ~std::uint64_t{};
        used_plan = ~std::uint64_t{};
        used_schedule = used_clock = 0;
        discarded_preview = preview_serial.load();
    }
    void verify_callback(std::span<float> left, std::span<float> right) {
        float* outputs[]{left.data(), right.data()};
        audioDeviceIOCallbackWithContext(nullptr, 0, outputs, 2, static_cast<int>(left.size()), {});
    }
#endif

private:
    ProcessorDomain processors;
    struct MonitorJob {
        std::uint64_t epoch;
        std::unique_ptr<LiveMonitor> result;
        std::atomic<bool> done{}, retire{}, refresh{};
        std::shared_ptr<const Project> source;
        bool reported{};
        std::jthread worker;
        MonitorJob(std::shared_ptr<const Project> snapshot, TrackId selected, unsigned rate,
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
    std::uint64_t monitor_epoch{};
    std::unique_ptr<MonitorJob> monitor;
    std::atomic<MonitorJob*> offered_monitor{}, monitor_hazard{};
    std::atomic<bool> discard_midi{};

    bool render_midi(std::uint64_t time, unsigned rate, std::span<float> left, std::span<float> right,
                     const PlaybackPlan* schedule = nullptr) noexcept {
        auto* job = offered_monitor.load();
        monitor_hazard.store(job);
        if (job && offered_monitor.load() == job && job->epoch == device_epoch.load()) {
            if (schedule) {
                const auto found = std::ranges::find(schedule->tracks, job->result->target());
                if (found == schedule->tracks.end() || left.size() > mixer->live_l.size()) {
                    monitor_hazard.store(nullptr);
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
            if (retire) offered_monitor.store(nullptr);
        } else if (!job && discard_midi.load()) {
            for (auto& queue : midi.inputs.queues)
                queue.drain(time, rate, static_cast<unsigned>(left.size()), [] {}, [this](const MidiInputEvent& event) {
                    if (event.message.on) midi.inputs.missing.store(true);
                    return true;
                });
        }
        monitor_hazard.store(nullptr);
        return true;
    }

    DeviceHosting hosts;
    std::atomic<std::uint64_t> device_epoch{};
    std::uint64_t requested{}, observed_epoch{}, prepared_epoch{}, intent_epoch{};
    bool intent{}, closing{};
    std::string intent_grant;
    bool previewing{}, editing{}; // A preview that is withdrawn with its schedule, and one that is taken back in place.
    std::uint64_t source_revision{};

    // One in-flight snapshot. The message timer polls completion and coalesces newer requests.
    struct Preparation {
        std::shared_ptr<const Project> source;
        PatternId pattern;
        std::optional<LoopTempo> loop;
        unsigned rate;
        std::uint64_t generation;
        std::shared_ptr<const PlaybackPlan> result;
        std::exception_ptr failure;
        std::atomic<bool> done{};
        std::jthread worker; // Stop and join before destroying any borrowed fields.

        Preparation(std::shared_ptr<const Project> snapshot, PatternId id, std::optional<LoopTempo> tempo, unsigned hz,
                    const DeviceCatalog& catalog, ProcessorDomain& domain, std::uint64_t serial, std::vector<ProcessorBinding> bindings = {})
            : source(std::move(snapshot)), pattern(id), loop(tempo), rate(hz), generation(serial),
              worker([this, catalog, &domain, bindings = std::move(bindings)](std::stop_token token) {
                try {
                    result = std::make_shared<const PlaybackPlan>(pattern.value ?
                        prepare_pattern_playback(*source, pattern, *loop, rate, catalog, token, &domain, bindings) :
                        prepare_playback(*source, rate, catalog, token, false, &domain, bindings));
                } catch (...) { failure = std::current_exception(); }
                done.store(true);
            }) {}
    };
    std::unique_ptr<Preparation> pending;

    struct LivePlan {
        std::shared_ptr<const PlaybackPlan> schedule;
        MixPlan mix;
        std::uint64_t schedule_id;
        std::uint64_t loop_frames, generation, epoch, revision;
        std::uint64_t clock; // Schedules with the same clock place every frame alike, so one can continue another.
        PatternId pattern;
        std::optional<LoopTempo> loop{};
        std::uint64_t serial{}; // Of the publication, set before it is offered.
    };
    struct Audition {
        PreparedNote note;
        unsigned rate;
        std::shared_ptr<const PlaybackPlan> schedule{};
        MixPlan mix{};
        std::uint64_t start{}; // Of the schedule, in frames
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
                                                            devices, processors, epoch);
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

    void publish(std::unique_ptr<LivePlan> plan, bool reuse = false, const Project* source = nullptr, bool continues = false) {
        // Reserve before transferring ownership. Publication and reclamation run on the message thread.
        if (current) retired.push_back(std::move(current));
        if (!reuse) previewing = false;
        current = std::move(plan);
        if (current && !reuse && source) hosts.published(*current->schedule, *source, devices);
        const auto serial = plan_id.load() + 1;
        if (current) current->serial = serial;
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
        used_request = ~std::uint64_t{};
        used_plan = ~std::uint64_t{};
        used_schedule = used_clock = 0;
        discarded_preview = preview_serial.load();
    }

    void audioDeviceStopped() override {
        // JUCE serializes this with the last I/O callback, including on removal.
        // Consume a final panic before invalidating the old rate and instance.
        auto* job = offered_monitor.load();
        monitor_hazard.store(job);
        if (job && offered_monitor.load() == job && job->epoch == device_epoch.load()) {
            std::array<float, 1> l{}, r{};
            mixer->scratch.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
            job->result->render(midi.inputs, midi_time(), mixer->scratch, l, r, true, true);
            job->retire.store(true);
            offered_monitor.store(nullptr);
        }
        monitor_hazard.store(nullptr);
        midi.inputs.reset();
        device_epoch.fetch_add(1);
        device_rate.store(0);
        device_info.store(0);
        cursor.control([](auto& p) { if (p.mode == TransportMode::playing) p.mode = TransportMode::paused; });
    }

    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int channels,
                                          int count, const juce::AudioIODeviceCallbackContext&) override {
        using Clock = std::chrono::steady_clock;
        const auto started = Clock::now();
        // Keep the final quarter of the hardware period for mixing and publication.
        const auto callback_rate = device_rate.load();
        mixer->scratch.deadline = started + std::chrono::nanoseconds(
            callback_rate ? std::int64_t{count} * 750'000'000 / callback_rate : 0);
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
        bool midi_done = false;
        mixer->shared_input = false;
        bool rendered = false;
        if (position.mode == TransportMode::playing) {
            // The hazard protects the plan once it is still offered afterwards. Each new attempt means a new publication.
            const auto* plan = offered.load();
            hazard.store(plan);
            for (int attempt = 0; attempt < 8 && offered.load() != plan; ++attempt) hazard.store(plan = offered.load());
            if (plan && offered.load() == plan && plan->epoch == device_epoch.load() && plan->schedule->rate == device_rate.load()) {
                midi_done = render_midi(midi_time(started), callback_rate, output, right, plan->schedule.get());
                render_block(*plan, output, right, plan->serial, position);
                rendered = true;
            }
            hazard.store(nullptr);
        }
        // A callback without playback breaks continuity: the next play starts a new epoch.
        if (!rendered) {
            continuous = false;
            compensation_state.store(0, std::memory_order_relaxed);
        }
        if (!midi_done) render_midi(midi_time(started), callback_rate, output, right);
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
            used_audition_level = audition_level.load(std::memory_order_relaxed);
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
        // Only instruments edited in place can carry their notes into another schedule.
        if (!discontinuous && !same_schedule)
            for (const auto& track : plan.processors) if (!track.lane->in_place) track.lane->next = ~std::uint64_t{};
        if (discontinuous) {
            frame = plan.timing.frame(std::min(position.tick, plan.length)).value;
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
        const auto latency = live.mix.latency;
        compensation_state.store(warmup ? 2 : 0, std::memory_order_relaxed);
        auto peaks = std::span(work.peaks).first(channels + live.mix.groups.size() + 1);
        std::ranges::fill(peaks, StereoLevel{});
        std::array<float, playback_block> mono_right{};
        auto next_frame = frame;
        for (std::size_t offset = 0; offset < output.size();) {
            if (live.loop_frames && next_frame >= live.loop_frames) next_frame = 0;
            auto count = std::min(playback_block, output.size() - offset);
            if (live.loop_frames) count = static_cast<std::size_t>(std::min<std::uint64_t>(count, live.loop_frames - next_frame));
            auto l = output.subspan(offset, count);
            auto r = right.empty() ? std::span(mono_right).first(count) : right.subspan(offset, count);
            if (work.shared_input) {
                work.scratch.live_left = std::span(work.live_l).subspan(offset, count);
                work.scratch.live_right = std::span(work.live_r).subspan(offset, count);
            }
            const bool valid_timing = mix_stereo(plan, live.mix, next_frame, l, r, work.scratch, peaks,
                    {std::span(work.from).first(channels), work.master_from, work.ramp_elapsed, work.ramp_frames,
                     std::span<const SendLevel>(work.sends_from).first(channels * max_sends),
                     std::span(work.groups_from).first(live.mix.groups.size()), level, work.item,
                     std::span<const float>(work.polarity_from).first(channels)}, tap.get());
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
            if (warmup) {
                // The first D frames after a discontinuity precede the presented position.
                const auto silent = static_cast<std::size_t>(std::min<std::uint64_t>(warmup, count));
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
            offset += count;
            next_frame += count;
        }
        const auto end = plan.frames + latency;
        next_frame = live.loop_frames ? next_frame % live.loop_frames : std::min(end, next_frame);
        // The presented position trails the processed sources by D and holds during warm-up.
        const auto presented = warmup ? origin : live.loop_frames
            ? (next_frame + live.loop_frames - latency % live.loop_frames) % live.loop_frames
            : std::max(origin, next_frame - std::min(next_frame, latency));
        if (!live.loop_frames && next_frame == end) midi.inputs.reset();
        if (!cursor.publish(position, playback_tick(plan, presented), !live.loop_frames && next_frame == end)) {
            // A stale block is silent, but retained DSP already consumed its input.
            // A seek or schedule change explicitly resets the cursor on the next block.
            if (!plan.processors.empty() || !plan.effect_lanes.empty()) frame = next_frame;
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
