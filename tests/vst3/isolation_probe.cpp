// Verification executable only. No user project or discovery cache is opened.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "effect_channel.hpp"
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/processor_domain.hpp>
#include <kj/render.hpp>
#include <kj/live_monitor.hpp>
#include <kj/playback.hpp>
#include <kj/wave_export.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>

namespace {
using namespace kj;
using namespace kj::vst3;
using namespace kj::vst3::isolation;

enum class Mode { local, synchronous, pipeline, offline };

constexpr unsigned samples = 512;
using Times = std::array<std::int64_t, samples>;
double micros(std::int64_t ticks) {
    return static_cast<double>(ticks) * 1e6 / static_cast<double>(frequency);
}
void report_times(std::ostream& out, Times values) {
    std::ranges::sort(values);
    out << '\t' << micros(values[samples / 2]) << '\t' << micros(values[samples * 99 / 100])
        << '\t' << micros(values.back());
}

void measure(std::ostream& out, const ScanEntry& entry, const InstrumentProvider& provider,
             const DeviceState& state, unsigned frames, Mode mode) {
    const bool instrument = entry.description.isInstrument;
    const bool offline = mode == Mode::offline;
    const bool pipeline = mode == Mode::pipeline;
    const auto period = frequency * frames / 48000;
    auto reference = provider.create_processor(state, {48000, frames_limit, 2, offline});
    reference->activate();
    const auto before = now();
    std::unique_ptr<Peer> peer;
    if (mode != Mode::local) peer = std::make_unique<Peer>(entry, state, offline);
    const auto start_cost = now() - before;

    Times service{}, callback{};
    unsigned misses{};
    bool audible{};
    Request request{};
    request.frames = frames;
    request.tempo = 120000;
    request.numerator = request.denominator = 4;
    std::array<Stereo, 2> expected{};
    std::int64_t previous_start{};
    auto collect = [&](unsigned index, std::int64_t began) {
        const auto slot = index % 2;
        DWORD signalled{};
        if (offline) signalled = peer->wait(slot, 5000);
        else {
            // Never use a millisecond timeout for a sub-millisecond live budget.
            do {
                signalled = peer->wait(slot, 0);
                if (signalled != WAIT_TIMEOUT || pipeline) break;
                YieldProcessor();
            } while (now() - began < period);
        }
        const bool late = signalled == WAIT_TIMEOUT;
        // Test harness only. Drain a missed response for parity and timing evidence.
        if (late) signalled = peer->wait(slot, 5000);
        check(signalled == WAIT_OBJECT_0, "missing response");
        const auto result = peer->view.data->results[slot];
        Stereo actual{};
        check(receive(result, index + 2, {actual.left.data(), frames}, {actual.right.data(), frames}) &&
              !result.timing_changed, "invalid response");
        const auto end = now();
        check(result.completed >= began && result.completed <= end, "invalid clock");
        service[index] = result.completed - began;
        if (!pipeline) callback[index] = end - began;
        if (!offline && (late || (pipeline ? service[index] : callback[index]) >= period)) ++misses;
        const auto& wanted = expected[index % 2];
        check(!std::memcmp(actual.left.data(), wanted.left.data(), frames * sizeof(float)) &&
              !std::memcmp(actual.right.data(), wanted.right.data(), frames * sizeof(float)), "PCM mismatch");
    };
    for (unsigned i = 0; i < samples; ++i) {
        request.frame = i * frames;
        request.tick = static_cast<std::int64_t>(request.frame / 25);
        request.reset = i == 0;
        request.count = instrument ? 2u : 0u;
        request.events[0] = {i + 1, i % 16, 60, 100, 1};
        request.events[1] = {i + 1, frames - 1, 60, 0, 0};
        const ProcessorEvent notes[]{{i % 16, 60, 100, i + 1, true}, {frames - 1, 60, 0, i + 1, false}};
        request.pcm.left.fill(static_cast<float>(i + 1) / 512.f);
        request.pcm.right.fill(-0.25f);
        auto& wanted = expected[i % 2];
        wanted = request.pcm;
        if (!i) reference->reset();
        const auto local_start = now();
        reference->process({request.frame, {request.tick}, request.tempo, 4, 4, false},
                           {notes, request.count}, {wanted.left.data(), frames}, {wanted.right.data(), frames});
        const auto elapsed = now() - local_start;
        audible |= wanted.left[24] != 0;
        if (!peer) {
            service[i] = callback[i] = elapsed;
            if (elapsed >= period) ++misses;
            continue;
        }
        if (!offline && i) while (now() - previous_start < period) YieldProcessor();
        const auto began = now();
        peer->submit(request, i % 2);
        if (pipeline) {
            if (i) collect(i - 1, previous_start);
            callback[i] = now() - began;
        } else collect(i, began);
        previous_start = began;
    }
    if (pipeline) {
        while (now() - previous_start < period) YieldProcessor();
        collect(samples - 1, previous_start);
    }
    check(audible, "silent reference");
    if (peer) peer->stop();
    reference->deactivate();
    out << (instrument ? "instrument" : "effect") << '\t' << frames << '\t'
        << (offline ? "offline" : pipeline ? "pipeline" : peer ? "sync" : "local")
        << '\t' << samples << '\t' << micros(start_cost) << '\t' << (peer ? peer->private_bytes : 0);
    report_times(out, service);
    report_times(out, callback);
    out << '\t' << misses << std::endl;
}

// Test composition only. No fallback to a local processor on failure.
struct OfflineFixture final : RetainedProcessor {
    Peer peer;
    BlockLink link;
    bool& failed;
    OfflineFixture(const ScanEntry& entry, const DeviceState& state, bool& failure)
        : peer(entry, state, true), failed(failure) {}
    ProcessorTiming activate() override {
        check(link.activate(*peer.local, peer.ready), "activate offline");
        return {peer.ready.latency, peer.ready.tail};
    }
    void reset() noexcept override { link.reset(); }
    void process(ProcessorContext time, std::span<const ProcessorEvent> events,
                 std::span<float> left, std::span<float> right) noexcept override {
        if (!link.process(peer, time, events, left, right)) failed = true;
    }
    bool timing_changed() const noexcept override { return link.timing_changed(); }
    void deactivate() noexcept override {
        try { peer.stop(); }
        catch (...) { failed = true; }
    }
    DeviceState capture() const override { throw std::logic_error("offline fixture has no editor"); }
};

DeviceState fault_preset(const InstrumentProvider& effect, int mode) {
    auto state = effect.initial_state();
    const auto gain = std::ranges::find(effect.parameters, "Gain", &ParameterDescriptor::label);
    check(gain != effect.parameters.end(), "fixture gain missing");
    state.parameters.push_back({std::string(gain->id), mode / 100.0});
    auto processor = effect.create_processor(state, {48000, 256, 2, false});
    processor->activate();
    std::array<float, 1> l{}, r{};
    processor->process({0, {}, 120000, 4, 4, false}, {}, l, r);
    auto preset = processor->capture();
    processor->deactivate();
    return preset;
}

void faults(const ScanEntry& entry, const InstrumentProvider& effect, const DeviceState& committed) {
    for (int mode = 1; mode <= 5; ++mode) {
        BlockLink link;
        std::array<float, 256> left{}, right{};
        const auto run = [&](Peer& peer) {
            peer.deadline = {};
            left.fill(1);
            right.fill(-1);
            const auto ok = link.process(peer, {0, {}, 120000, 4, 4, false}, {}, left, right);
            if (!ok) check(left == std::array<float, 256>{} && left == right, "fault leaked PCM");
            return ok;
        };
        try {
            Peer peer(entry, fault_preset(effect, mode), false, mode == 5);
            check(mode < 4, "startup crash not observed");
            check(link.activate(*peer.local, peer.ready), "start fault fixture");
            if (run(peer)) throw std::runtime_error("Missed fault " + std::to_string(mode) +
                                                   ", received gain " + std::to_string(left[0]));
            if (mode == 1) {
                DWORD code{};
                check(WaitForSingleObject(peer.process.value, 5000) == WAIT_OBJECT_0 &&
                      GetExitCodeProcess(peer.process.value, &code) && code == 71, "process crash");
                check(!run(peer) && link.status().reason == Reason::exited && link.status().underruns == 1,
                      "missed child exit");
            } else if (mode == 2) {
                check(!run(peer) && !run(peer) && link.status().phase == Phase::hung &&
                      link.status().underruns == 1, "hung child");
            } else {
                check(link.status().underruns == 1 && link.status().phase == Phase::running, "slow child");
                // Wait outside the link for the late result, restoring its auto-reset signal.
                check(peer.wait(0, 5000) == WAIT_OBJECT_0 && SetEvent(peer.done0.value), "late result");
                check(run(peer) && std::abs(left[0] - 0.03f) < 0.00001f && link.status().faults == 0, "slow recovery");
                peer.stop();
                continue;
            }
        } catch (const StartupExit& exit) {
            check(mode >= 4 && exit.exit_code == static_cast<DWORD>(70 + mode), "unexpected startup exit");
            link.fail(Reason::exited);
        }
        // Closing the job reaps even a child stuck in processBlock.
        check(link.status().faults == 1 && link.restart(), "explicit restart");
        Peer replacement(entry, committed, false);
        check(link.activate(*replacement.local, replacement.ready) && run(replacement) &&
              left[0] == 0.5f && right[0] == -0.5f && link.status().faults == 1, "restore after fault");
        replacement.stop();
    }
}

void production_checks(const Project& project, const DeviceCatalog& local, const DeviceCatalog& production,
                       const std::filesystem::path& path) {
    const auto& original = project.tracks.front().inserts.front().state;
    const auto& effect = *production.processor_effect(original.type);
    const auto& reference = *local.processor_effect(original.type);
    const auto gain = std::ranges::find(effect.parameters, "Gain", &ParameterDescriptor::label);
    check(gain != effect.parameters.end(), "Missing remote parameter");
    {
        auto processor = effect.create_processor(original, {48000, 256, 2, true});
        check(processor->activate().latency == 0, "Unexpected IPC latency");
        processor->clear();
        check(processor->deliver(gain->id, 0.25), "Automation delivery");
        std::array<float, 64> left{}, right{};
        left.fill(1);
        processor->process({0, {}, 120000, 4, 4, false}, {}, left, right);
        check(!processor->processing_failed() && left[0] == 0.25f, "Effect automation");
        const auto checkpoint = processor->capture();
        processor->deactivate();
        auto restored = reference.create_processor(checkpoint, {48000, 256, 2, true});
        restored->activate();
        left.fill(1);
        restored->process({0, {}, 120000, 4, 4, false}, {}, left, right);
        check(left[0] == 0.25f, "Captured gain");
        restored->deactivate();
    }
    {
        // Two overlapping graphs of six inserts, as after an edit during playback.
        // Start in pairs. Twelve Debug children launched together can exceed the startup
        // deadline on a small runner, and playback preparation launches them in series.
        std::vector<std::unique_ptr<RetainedProcessor>> graph;
        const auto launch = [&] { return effect.create_processor(original, {48000, 256, 2, true}); };
        while (graph.size() < 12) {
            auto sibling = std::async(std::launch::async, launch);
            graph.push_back(launch());
            graph.push_back(sibling.get());
        }
        for (const auto& processor : graph) {
            processor->activate();
            std::array<float, 64> left{}, right{};
            left.fill(1);
            processor->process({0, {}, 120000, 4, 4, false}, {}, left, right);
            check(!processor->processing_failed() && left[0] == 0.5f, "Concurrent effect instances");
        }
    }
    {
        std::array<std::unique_ptr<Reservation>, Reservation::limit> held;
        for (auto& item : held) item = std::make_unique<Reservation>();
        bool refused = false;
        try { effect.create_processor(original, {48000, 256, 2, true}); }
        catch (const Error& e) { refused = e.code == ErrorCode::limit; }
        check(refused, "Global effect budget");
        held.back().reset();
        check(effect.create_processor(original, {48000, 256, 2, true}) != nullptr, "Effect reservation leaked");
    }
    ProcessorDomain domain;
    const RenderConfig config{48000, {}, true, &domain};
    const auto write = [&](const DeviceCatalog& catalog, const Project& source, const char* suffix) {
        auto output_path = path;
        output_path += suffix;
        const auto output = select_wave_destination(output_path);
        ExportControl control;
        export_wave(source, config, catalog, output, false, control);
        std::ifstream input(output.path(), std::ios::binary);
        return std::vector<char>(std::istreambuf_iterator<char>(input), {});
    };
    check(production.find(project.tracks.front().instrument.type)->isolated_processing &&
          effect.isolated_processing, "Production chain must isolate both devices");
    {
        auto instrument_only = project;
        auto& target = instrument_only.tracks.front();
        target.inserts.clear();
        target.clips.clear();
        LiveMonitor monitor(instrument_only, target.id, 48000, production, &domain);
        auto bus = std::make_unique<LiveInputs>();
        auto work = std::make_unique<MixScratch>();
        const auto hear = [&] {
            std::array<float, 256> l{}, r{};
            work->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
            monitor.render(*bus, 100000, *work, l, r);
            return l.back() != 0;
        };
        check(bus->queues[1].push({0, 1, {0, 60, 110, 0, true}}), "Live fixture attack");
        for (int i = 0; i < 4; ++i) hear();
        check(hear(), "The isolated instrument did not receive live notes");
        Session editing(project, production);
        editing.commit(0, std::array<Command, 1>{RenameTrack{target.id, "Changed"}});
        check(hear(), "An unrelated commit ended a live note");
        bus->queues[1].reset();
        for (int i = 0; i < 4; ++i) hear();
        check(!hear(), "The isolated instrument missed the disconnect");
    }
    const auto bytes = write(local, project, ".local.wav");
    check(bytes.size() > 44 && bytes == write(production, project, ".remote.wav"), "Export bytes differ");
    const auto prefix = juce::String("Local\\KJExportTest") + juce::String::toHexString(GetCurrentProcessId());
    for (int mode : {1, 2}) {
        Session active(project, production);
        const auto dry = TrackId{active.commit(0, std::array<Command, 1>{AddTrack{"Unaffected"}}).created.front()};
        active.commit(1, std::array<Command, 1>{AssignInstrument{dry, project.tracks.front().instrument.type}});
        const auto clip = ClipId{active.commit(2, std::array<Command, 1>{AddClip{dry, "Dry", {}, {1920}}}).created.front()};
        const auto channel = project.tracks.front().id.value;
        const auto slot = project.tracks.front().inserts.front().id;
        const auto state = active.commit(3, std::array<Command, 2>{AddNote{clip, {{0}, {960}, 62, 100}},
            CheckpointInsertState{channel, slot, fault_preset(reference, mode)}}).state;
        const auto history = active.history();
        const auto& bad = *state.project;
        // Drain both comparison graphs before opening the independent export.
        // The two dry instruments and the three wet lanes share the job cap.
        {
            ProcessorDomain playback_domain;
            auto solo = bad;
            solo.tracks.front().mix.mute = true;
            solo.tracks.front().inserts.front().bypass = true;
            const auto clean_plan = prepare_playback(solo, 48000, production, {}, false, &playback_domain);
            const auto clean_mix = prepare_mix(solo, clean_plan, true);
            auto clean_work = std::make_unique<MixScratch>();
            const auto trigger = prefix + (mode == 1 ? "SynthCrash" : "SynthHang");
            const Handle event(CreateEventW(nullptr, FALSE, FALSE, trigger.toWideCharPointer()));
            check(event.value && SetEnvironmentVariableW(L"KJ_TEST_FX_EVENT", prefix.toWideCharPointer()),
                  "Could not arm live instrument fault");
            const auto plan = prepare_playback(bad, 48000, production, {}, false, &playback_domain);
            SetEnvironmentVariableW(L"KJ_TEST_FX_EVENT", nullptr);
            const auto mix = prepare_mix(bad, plan, true);
            auto scratch = std::make_unique<MixScratch>();
            std::array<float, 256> left{}, right{}, dry_left{}, dry_right{};
            for (unsigned block = 0; block < 16; ++block) {
                // Both children have the event, but the first scheduled instrument
                // consumes it before the sibling runs. The reference has no event.
                if (block == 8) {
                    check(plan.effect_lanes.front()->instance->processing_failed(), "Effect did not latch");
                    check(SetEvent(event.value) != 0, "Instrument trigger failed");
                }
                check(mix_stereo(clean_plan, clean_mix, block * 256, dry_left, dry_right, *clean_work), "Dry timing");
                scratch->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(block < 2 ? 100 : 4);
                check(mix_stereo(plan, mix, block * 256, left, right, *scratch), "Fault changed graph timing");
                check(dry_left[128] != 0 && dry_right[128] != 0, "Inaudible dry track");
                if (block < 2) check(left != dry_left, "Effect was silent before fault");
                else check(left == dry_left && right == dry_right, "Fault changed the dry track");
                Sleep(120); // Six blocks outlast hang_after.
            }
            check(plan.processors.size() == 2 && plan.processors.front().lane->instance->processing_failed() &&
                  !plan.processors.back().lane->instance->processing_failed(), "Fault escaped the first instrument");
        }
        check(active.snapshot().revision == state.revision && active.history().undo == history.undo &&
              active.history().redo == history.redo, "Fault changed history");
        auto saved = path;
        saved += mode == 1 ? ".crash.kj" : ".hang.kj";
        ProjectStorage(saved).save(*active.snapshot().project);
        const auto restored = load_project(saved);
        check(restored == bad, "Fault changed saved edits");
        Session recovered(restored, production);
        const auto bypass = recovered.commit(0, std::array<Command, 1>{BypassInsert{channel, slot, true}}).state;
        check(bypass.project->tracks.front().inserts.front().state == bad.tracks.front().inserts.front().state &&
              prepare_playback(*bypass.project, 48000, production, {}, false, &domain).effect_lanes.empty(),
              "Bypass lost state or relaunched child");
        bool aborted = false;
        try { write(production, bad, ".failed.wav"); }
        catch (const Error& e) { aborted = e.code == ErrorCode::io; }
        auto failed_path = path;
        failed_path += ".failed.wav";
        check(aborted && !std::filesystem::exists(failed_path), "Failed render published");
    }

    // Only the test synthesizer consumes these auto-reset events. Arm after
    // admission, while the independent render owns the only playing instance.
    check(SetEnvironmentVariableW(L"KJ_TEST_FX_EVENT", prefix.toWideCharPointer()) != 0, "Test events unavailable");
    for (const auto* suffix : {"SynthCrash", "SynthHang"}) {
        const Handle event(CreateEventW(nullptr, FALSE, TRUE, (prefix + suffix).toWideCharPointer()));
        check(event.value != nullptr, "Could not arm instrument fault");
        bool aborted = false;
        try { write(production, project, ".instrument-failed.wav"); }
        catch (const Error& e) { aborted = e.code == ErrorCode::io; }
        auto failed_path = path;
        failed_path += ".instrument-failed.wav";
        check(aborted && WaitForSingleObject(event.value, 0) == WAIT_TIMEOUT &&
              !std::filesystem::exists(failed_path), "Instrument fault did not abort export");
    }
    SetEnvironmentVariableW(L"KJ_TEST_FX_EVENT", nullptr);
}

void project_probe(const std::array<ScanEntry, 2>& entries, const juce::File& directory) {
    auto local = make_application_devices();
    Host host(local, {}, true);
    auto isolated = make_application_devices();
    auto production = make_application_devices();
    Host desktop(production);
    Host remote(isolated);
    bool failed = false;
    for (const auto& entry : entries) {
        const auto id = host.admit(entry);
        desktop.admit(entry);
        if (!entry.description.isInstrument) {
            remote.admit(entry);
            continue;
        }
        const auto* source = local.find(id);
        auto provider = std::make_shared<InstrumentProvider>(*source);
        provider->create_processor = [entry, &failed](const DeviceState& state, ProcessorSetup setup) {
            check(setup.rate == 48000 && setup.offline && setup.max_block == 256 && setup.channels == 2, "setup");
            return std::make_unique<OfflineFixture>(entry, state, failed);
        };
        isolated.admit(provider);
    }
    Session session(Project{"Isolation", 120000, 1, {}}, local);
    const auto track = TrackId{session.commit(0, std::array<Command, 1>{AddTrack{"Instrument"}}).created.front()};
    session.commit(1, std::array<Command, 1>{AssignInstrument{track, entries[0].type}});
    const auto clip = ClipId{session.commit(2, std::array<Command, 1>{AddClip{track, "Phrase", {}, {1920}}}).created.front()};
    session.commit(3, std::array<Command, 1>{AddNote{clip, {{0}, {960}, 60, 100}}});
    const auto state = session.commit(4, std::array<Command, 1>{AddInsert{track.value, entries[1].type, 0}}).state;
    const auto history = session.history();
    faults(entries[1], *local.processor_effect(entries[1].type), state.project->tracks.front().inserts.front().state);
    check(session.snapshot().revision == state.revision && session.history().undo == history.undo &&
          session.history().redo == history.redo, "session changed");
    const auto file = directory.getNonexistentChildFile("isolation", ".kj");
    const auto path = std::filesystem::path(file.getFullPathName().toWideCharPointer());
    ProjectStorage(path).save(*session.snapshot().project);
    const auto reopened = load_project(path);
    check(reopened == *state.project, "save changed project");
    ProcessorDomain domain;
    const RenderConfig config{48000, {}, true, &domain};
    production_checks(reopened, local, production, path);
    const auto reference = render_production_signal(reopened, config, local).audio;
    const auto result = render_production_signal(reopened, config, isolated).audio;
    check(!failed && std::ranges::any_of(reference.stereo, [](auto v) { return v != 0; }) &&
          reference.stereo == result.stereo, "isolated project PCM16 mismatch");
}

} // namespace

void verify_editor_windows(std::ostream&, const std::array<kj::vst3::ScanEntry, 2>&);
int run_outsider(const juce::String& name);

int verify_isolation(const juce::StringArray& args) {
    std::ofstream out;
    try {
        if (args[0] == "--isolation-probe-child") return vst3::processor_child(args);
        if (args[0] == "--isolation-outsider") return args.size() == 2 ? run_outsider(args[1]) : 1;
        if (args.size() != 4 && (args.size() != 5 || (args[4] != "--faults" && args[4] != "--editors"))) return 1;
        out.open(std::filesystem::path(args[3].toWideCharPointer()));
        if (args.size() == 4) out << std::fixed << std::setprecision(2)
            << "fixture\tframes\tmode\tblocks\tstartup_us\tprivate_bytes\tservice_p50_us\tservice_p99_us\tservice_max_us"
               "\tcallback_p50_us\tcallback_p99_us\tcallback_max_us\tmisses" << std::endl;
        std::array<ScanEntry, 2> entries;
        for (int i = 1; i <= 2; ++i) {
            const auto classes = vst3::scan_isolated(juce::File(args[i]), {});
            check(classes.size() == 1 && classes[0].description.isInstrument == (i == 1), "fixture scan");
            auto& entry = entries[static_cast<std::size_t>(i - 1)];
            entry = classes[0];
            if (args.size() == 5) continue;
            DeviceCatalog catalog;
            vst3::Host host(catalog, {}, true);
            const auto id = host.admit(entry);
            const auto* provider = i == 1 ? catalog.find(id) : catalog.processor_effect(id);
            const auto state = i == 1 ? catalog.defaults(id) : catalog.effect_defaults(id);
            for (const auto frames : {64u, 128u, 256u})
                for (const auto mode : {Mode::local, Mode::synchronous, Mode::pipeline, Mode::offline})
                    measure(out, entry, *provider, state, frames, mode);
        }
        if (args.size() == 5 && args[4] == "--editors") {
            verify_editor_windows(out, entries);
        } else if (args.size() == 5) {
            project_probe(entries, juce::File(args[3]).getParentDirectory());
            out << "PASS probe faults and restart, production gain, capture, limit, crash, hang, export abort and PCM16 parity" << std::endl;
        }
        return out ? 0 : 1;
    } catch (const std::exception& error) {
        if (out.is_open()) out << "FAIL " << error.what() << std::endl;
        return 1;
    }
}
