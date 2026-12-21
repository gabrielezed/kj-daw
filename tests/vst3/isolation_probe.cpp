// Verification executable only. No user project or discovery cache is opened.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "child_job.hpp"
#include "isolation.hpp"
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

struct Peer {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    Handle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(Shared), nullptr)};
    View view{mapping.value};
    Handle send0{CreateEventW(&security, FALSE, FALSE, nullptr)}, send1{CreateEventW(&security, FALSE, FALSE, nullptr)};
    Handle done0{CreateEventW(&security, FALSE, FALSE, nullptr)}, done1{CreateEventW(&security, FALSE, FALSE, nullptr)};
    Handle process, job{CreateJobObjectW(nullptr, nullptr)};
    U64 sequence{2};
    SIZE_T private_bytes{};

    Peer(const ScanEntry& entry, const DeviceState& state, bool offline) {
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
        check(state.type.size() == 37 && state.parameters.empty() && state.opaque.size() <= start.preset.size(), "state bound");
        std::copy_n(state.type.data() + 5, 32, start.class_id.data());
        start.preset_bytes = static_cast<U32>(state.opaque.size());
        std::ranges::copy(state.opaque.view(), start.preset.begin());
        const auto local = std::make_unique<Start>(start);
        check(valid(*local) && ResumeThread(thread.value) != DWORD(-1), "start child");
        check(wait(0, 12000) == WAIT_OBJECT_0, "child did not start");
        const auto ready = view.data->ready;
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
} // namespace

int verify_isolation(const juce::StringArray& args) {
    std::ofstream out;
    try {
        if (args[0] == "--isolation-probe-child") return child_main(args);
        if (args.size() != 4) return 1;
        out.open(std::filesystem::path(args[3].toWideCharPointer()));
        out << std::fixed << std::setprecision(2)
            << "fixture\tframes\tmode\tblocks\tstartup_us\tprivate_bytes\tservice_p50_us\tservice_p99_us\tservice_max_us"
               "\tcallback_p50_us\tcallback_p99_us\tcallback_max_us\tmisses" << std::endl;
        for (int i = 1; i <= 2; ++i) {
            const auto classes = vst3::scan_isolated(juce::File(args[i]), {});
            check(classes.size() == 1 && classes[0].description.isInstrument == (i == 1), "fixture scan");
            const auto& entry = classes[0];
            DeviceCatalog catalog;
            vst3::Host host(catalog);
            const auto id = host.admit(entry);
            const auto* provider = i == 1 ? catalog.find(id) : catalog.processor_effect(id);
            const auto state = i == 1 ? catalog.defaults(id) : catalog.effect_defaults(id);
            for (const auto frames : {64u, 128u, 256u})
                for (const auto mode : {Mode::local, Mode::synchronous, Mode::pipeline, Mode::offline})
                    measure(out, entry, *provider, state, frames, mode);
        }
        return out ? 0 : 1;
    } catch (const std::exception& error) {
        if (out.is_open()) out << "FAIL " << error.what() << std::endl;
        return 1;
    }
}
