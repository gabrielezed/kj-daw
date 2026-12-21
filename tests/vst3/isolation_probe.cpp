// Verification executable only. No user project or discovery cache is opened.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "child_job.hpp"
#include "block_link.hpp"
#include <kj/api.hpp>
#include <kj/composition.hpp>
#include <kj/persistence.hpp>
#include <kj/processor_domain.hpp>
#include <kj/render.hpp>
#include <tlhelp32.h>
#include <psapi.h>
#include <filesystem>
#include <fstream>
#include <iomanip>

namespace {
using namespace kj;
using namespace kj::vst3;
using namespace kj::vst3::isolation;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
std::int64_t now() noexcept {
    LARGE_INTEGER ticks{};
    QueryPerformanceCounter(&ticks);
    return ticks.QuadPart;
}
const auto frequency = [] {
    LARGE_INTEGER hz{};
    QueryPerformanceFrequency(&hz);
    return hz.QuadPart;
}();

struct Shared {
    Start start;
    Ready ready;
    Request requests[2];
    Result results[2];
};
struct View {
    explicit View(HANDLE mapping) : data(static_cast<Shared*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)))) {
        check(data != nullptr, "mapping failed");
    }
    ~View() { UnmapViewOfFile(data); }
    Shared* data;
};

bool parent_matches(DWORD pid) {
    BOOL constrained{};
    if (!IsProcessInJob(GetCurrentProcess(), nullptr, &constrained) || !constrained) return false;
    Handle parent(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!parent.value || !Process32FirstW(snapshot.value, &entry)) return false;
    do {
        if (entry.th32ProcessID != GetCurrentProcessId()) continue;
        wchar_t path[32768];
        DWORD size = static_cast<DWORD>(std::size(path));
        return entry.th32ParentProcessID == pid && WaitForSingleObject(parent.value, 0) == WAIT_TIMEOUT &&
            QueryFullProcessImageNameW(parent.value, 0, path, &size) &&
            juce::File(path) == juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    } while (Process32NextW(snapshot.value, &entry));
    return false;
}

int child_main(const juce::StringArray& args) {
    check(args.size() == 7, "invalid handle list");
    const auto inherited = [&](int index) {
        return reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(args[index].getLargeIntValue()));
    };
    View view(inherited(2));
    const HANDLE request[]{inherited(3), inherited(4)};
    const HANDLE reply[]{inherited(5), inherited(6)};
    const auto s = std::make_unique<Start>(view.data->start);
    check(valid(*s) && s->child == GetCurrentProcessId() && parent_matches(s->parent), "invalid start");
    const juce::File path(args[1]);
    const LockedBinary binary(path);
    check(std::equal(binary.digest.begin(), binary.digest.end(), s->preset.begin()), "binary changed");
    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> descriptions;
    format.findAllTypesForFile(descriptions, path.getFullPathName());
    check(descriptions.size() == 1 && descriptions[0]->isInstrument == (s->instrument != 0), "fixture class");
    auto description = *descriptions[0];
    description.fileOrIdentifier = path.getFullPathName();
    DeviceCatalog catalog;
    Host host(catalog);
    const auto id = host.admit({description, "vst3." + std::string(s->class_id.begin(), s->class_id.end()), binary.digest});
    const auto* provider = s->instrument ? catalog.find(id) : catalog.processor_effect(id);
    check(provider != nullptr, "missing provider");
    DeviceState state{id, 1};
    state.opaque = std::vector<std::uint8_t>(s->preset.begin(), s->preset.begin() + s->preset_bytes);
    if (s->editor) {
        auto editor = host.make_editor(state, [](DeviceState, auto) {}, [] {}, [](auto) {});
        return editor.first ? 0 : 1;
    }
    auto instance = provider->create_processor(state, {s->rate, s->block, 2, s->offline != 0});
    const auto timing = instance->activate();
    const Ready ready{header<Ready>(Kind::ready, 1), s->instrument ? 0u : 2u, 2,
                      static_cast<U32>(provider->parameters.size()), timing.latency, timing.tail};
    check(valid(ready, *s), "bad timing");
    view.data->ready = ready;
    check(SetEvent(reply[0]) != 0, "ready signal");
    std::array<ProcessorEvent, event_limit> events{};
    for (U64 sequence = 2;; ++sequence) {
        const auto slot = sequence % 2;
        check(WaitForSingleObject(request[slot], 15000) == WAIT_OBJECT_0, "request timeout");
        const auto r = view.data->requests[slot];
        if (framed(r, Kind::stop, sequence)) break;
        check(valid(r, sequence, s->block, s->instrument != 0), "bad request");
        for (U32 i = 0; i < r.count; ++i) {
            const auto& e = r.events[i];
            events[i] = {e.offset, e.pitch, e.velocity, e.occurrence, e.on != 0};
        }
        Result output{header<Result>(Kind::result, sequence), r.frames, 0, 0, r.pcm};
        if (r.reset) instance->reset();
        instance->process({r.frame, {r.tick}, r.tempo, r.numerator, r.denominator, r.loop != 0},
                          {events.data(), r.count}, {output.pcm.left.data(), r.frames},
                          {output.pcm.right.data(), r.frames});
        output.timing_changed = instance->timing_changed();
        view.data->results[slot] = output;
        view.data->results[slot].completed = now();
        check(SetEvent(reply[slot]) != 0, "result signal");
    }
    instance->deactivate();
    return 0;
}

struct StartupExit : std::runtime_error {
    explicit StartupExit(DWORD value) : std::runtime_error("child exited during startup"), code(value) {}
    DWORD code;
};

struct Peer {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(Shared), nullptr)};
    View view{mapping.value};
    Handle send0{CreateEventW(&security, FALSE, FALSE, nullptr)}, send1{CreateEventW(&security, FALSE, FALSE, nullptr)};
    Handle done0{CreateEventW(&security, FALSE, FALSE, nullptr)}, done1{CreateEventW(&security, FALSE, FALSE, nullptr)};
    Handle process, job{CreateJobObjectW(nullptr, nullptr)};
    U64 sequence{2};
    SIZE_T private_bytes{};

    std::unique_ptr<Start> local;
    Ready ready{};
    unsigned pending_slot{};
    std::int64_t deadline{};

    Peer(const ScanEntry& entry, const DeviceState& state, bool offline, bool editor = false) {
        constrain_job(job.value);
        std::array handles{mapping.value, send0.value, send1.value, done0.value, done1.value};
        ProcessAttributes attributes(handles);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.lpAttributeList = attributes.list;
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
        auto command = "\"" + exe + "\" --isolation-probe-child \"" + entry.description.fileOrIdentifier + "\"";
        for (const auto handle : handles)
            command << " " << juce::String(static_cast<juce::int64>(reinterpret_cast<std::uintptr_t>(handle)));
        std::wstring line(command.toWideCharPointer());
        PROCESS_INFORMATION info{};
        check(CreateProcessW(exe.toWideCharPointer(), line.data(), nullptr, nullptr, TRUE,
              CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
              &startup.StartupInfo, &info) != 0, "create child");
        process.value = info.hProcess;
        const Handle thread(info.hThread);
        if (!AssignProcessToJobObject(job.value, process.value)) {
            TerminateProcess(process.value, 1);
            throw std::runtime_error("assign child job");
        }
        auto& start = view.data->start;
        start.head = header<Start>(Kind::start, 1);
        start.parent = GetCurrentProcessId();
        start.child = info.dwProcessId;
        start.rate = 48000;
        start.block = frames_limit;
        start.offline = offline;
        start.instrument = entry.description.isInstrument;
        start.editor = editor;
        check(state.type.size() == 37 && state.parameters.empty() && state.opaque.size() <= start.preset.size(), "state bound");
        std::copy_n(state.type.data() + 5, 32, start.class_id.data());
        start.preset_bytes = static_cast<U32>(state.opaque.size());
        std::ranges::copy(state.opaque.view(), start.preset.begin());
        local = std::make_unique<Start>(start);
        check(valid(*local) && ResumeThread(thread.value) != DWORD(-1), "start child");
        const auto signal = wait(0, 12000);
        if (signal == WAIT_OBJECT_0 + 1) {
            DWORD code{};
            check(GetExitCodeProcess(process.value, &code) != 0, "read child exit code");
            throw StartupExit(code);
        }
        check(signal == WAIT_OBJECT_0, "child did not start");
        ready = view.data->ready;
        check(valid(ready, *local) && !ready.latency && !ready.tail, "child setup");
        PROCESS_MEMORY_COUNTERS_EX counters{};
        check(GetProcessMemoryInfo(process.value, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                   sizeof counters) != 0, "memory counters");
        private_bytes = counters.PrivateUsage;
    }
    DWORD wait(unsigned slot, DWORD timeout) const noexcept {
        const HANDLE handles[]{slot ? done1.value : done0.value, process.value};
        return WaitForMultipleObjects(2, handles, FALSE, timeout);
    }
    void submit(Request& request, unsigned slot, Kind kind = Kind::process) {
        request.head = header<Request>(kind, sequence++);
        view.data->requests[slot] = request;
        check(SetEvent(slot ? send1.value : send0.value) != 0, "wake failed");
    }
    bool send(const Request& r) noexcept {
        if (r.head.sequence != sequence) return false;
        deadline = now() + frequency * r.frames / local->rate;
        pending_slot = static_cast<unsigned>(sequence++ % 2);
        view.data->requests[pending_slot] = r;
        return SetEvent(pending_slot ? send1.value : send0.value) != 0;
    }
    Signal read(Result& result, Wait mode) const noexcept {
        do {
            const auto code = wait(pending_slot, mode == Wait::offline ? 5000 : 0);
            if (code == WAIT_OBJECT_0 + 1) return Signal::exited;
            if (code == WAIT_OBJECT_0) {
                result = view.data->results[pending_slot];
                return mode == Wait::live && now() >= deadline ? Signal::late : Signal::ready;
            }
            if (code != WAIT_TIMEOUT) return Signal::failed;
            if (mode != Wait::live) break;
            YieldProcessor();
        } while (now() < deadline);
        return Signal::pending;
    }
    void stop() {
        Request request{};
        submit(request, static_cast<unsigned>(sequence % 2), Kind::stop);
        DWORD code{};
        check(WaitForSingleObject(process.value, 5000) == WAIT_OBJECT_0 &&
            GetExitCodeProcess(process.value, &code) && !code, "child close failed");
    }
};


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
                check(!run(peer) && link.status().reason == Reason::exited, "missed child exit");
            } else if (mode == 2) {
                check(!run(peer) && !run(peer) && link.status().phase == Phase::hung &&
                      link.status().underruns == 3, "hung child");
            } else {
                check(link.status().underruns == 1 && link.status().phase == Phase::running, "slow child");
                // Wait outside the link for the late result, restoring its auto-reset signal.
                check(peer.wait(0, 5000) == WAIT_OBJECT_0 && SetEvent(peer.done0.value), "late result");
                check(run(peer) && std::abs(left[0] - 0.03f) < 0.00001f && link.status().faults == 0, "slow recovery");
                peer.stop();
                continue;
            }
        } catch (const StartupExit& exit) {
            check(mode >= 4 && exit.code == static_cast<DWORD>(70 + mode), "unexpected startup exit");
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

void project_probe(const std::array<ScanEntry, 2>& entries, const juce::File& directory) {
    auto local = make_application_devices();
    Host host(local);
    auto isolated = make_application_devices();
    bool failed = false;
    for (const auto& entry : entries) {
        const auto id = host.admit(entry);
        const auto* source = entry.description.isInstrument ? local.find(id) : local.processor_effect(id);
        auto provider = std::make_shared<InstrumentProvider>(*source);
        provider->create_processor = [entry, &failed](const DeviceState& state, ProcessorSetup setup) {
            check(setup.rate == 48000 && setup.offline && setup.max_block == 256 && setup.channels == 2, "setup");
            return std::make_unique<OfflineFixture>(entry, state, failed);
        };
        if (entry.description.isInstrument) isolated.admit(provider);
        else isolated.admit_effect(provider);
    }
    Session session(Project{"Isolation", 120000, 1, {}}, local);
    const auto track = TrackId{session.commit(0, std::array<Command, 1>{AddTrack{"Instrument"}}).created.front()};
    session.commit(1, std::array<Command, 1>{AssignInstrument{track, entries[0].type}});
    const auto clip = ClipId{session.commit(2, std::array<Command, 1>{AddClip{track, "Phrase", {}, {1920}}}).created.front()};
    session.commit(3, std::array<Command, 1>{AddNote{clip, {{201}, {960}, 60, 100}}});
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
    const auto reference = render_production_signal(reopened, config, local).audio;
    const auto result = render_production_signal(reopened, config, isolated).audio;
    check(!failed && std::ranges::any_of(reference.stereo, [](auto v) { return v != 0; }) &&
          reference.stereo == result.stereo, "isolated project PCM16 mismatch");
}

} // namespace

int verify_isolation(const juce::StringArray& args) {
    std::ofstream out;
    try {
        if (args[0] == "--isolation-probe-child") return child_main(args);
        if (args.size() != 4 && (args.size() != 5 || args[4] != "--faults")) return 1;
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
            vst3::Host host(catalog);
            const auto id = host.admit(entry);
            const auto* provider = i == 1 ? catalog.find(id) : catalog.processor_effect(id);
            const auto state = i == 1 ? catalog.defaults(id) : catalog.effect_defaults(id);
            for (const auto frames : {64u, 128u, 256u})
                for (const auto mode : {Mode::local, Mode::synchronous, Mode::pipeline, Mode::offline})
                    measure(out, entry, *provider, state, frames, mode);
        }
        if (args.size() == 5) {
            project_probe(entries, juce::File(args[3]).getParentDirectory());
            out << "PASS five effect faults, restart, save and project PCM16 parity" << std::endl;
        }
        return out ? 0 : 1;
    } catch (const std::exception& error) {
        if (out.is_open()) out << "FAIL " << error.what() << std::endl;
        return 1;
    }
}
