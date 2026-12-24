#pragma once

#include "child_job.hpp"
#include "effect_host.hpp"
#include <atomic>
#include <tlhelp32.h>
#include <psapi.h>

namespace kj::vst3::isolation {
inline void check(bool ok, const char* message) {
    if (!ok) throw Error(ErrorCode::io, message);
}
inline std::int64_t now() noexcept {
    LARGE_INTEGER ticks{};
    QueryPerformanceCounter(&ticks);
    return ticks.QuadPart;
}
inline const auto frequency = [] {
    LARGE_INTEGER hz{};
    QueryPerformanceFrequency(&hz);
    return hz.QuadPart;
}();

struct Shared {
    Start start;
    Ready ready;
    U32 override_count;
    std::array<Override, device_max_parameters> overrides;
    Changes changes[2];
    Preset captured;
    Description description;
    Question question;
    Answer answer;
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

inline bool parent_matches(DWORD pid) {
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

inline constexpr int limit_exit = 78;
struct StartupExit : Error {
    explicit StartupExit(DWORD value) : Error(ErrorCode::io, "Plug-in child exited during startup (" + std::to_string(value) + ")"), exit_code(value) {}
    DWORD exit_code;
};

// Bound live children below the processor domain's capacity: a process costs far more than a
// native device (ADR-065). Reservations span construction, publication, overlap with retiring
// graphs, offline jobs and teardown. Each job caps its own commit. Before each launch the
// system must also have one full job ceiling of commit left.
class Reservation {
    inline static std::atomic<unsigned> used{};
public:
    static constexpr unsigned limit = 128;
    static unsigned count() noexcept { return used.load(); }
    Reservation() {
        if (used.fetch_add(1) >= limit) {
            --used;
            throw Error(ErrorCode::limit, "Plug-in host budget exhausted (" + std::to_string(limit) + " children)");
        }
        MEMORYSTATUSEX memory{};
        memory.dwLength = sizeof memory;
        if (!GlobalMemoryStatusEx(&memory) || memory.ullAvailPageFile < child_commit_limit) {
            --used;
            throw Error(ErrorCode::limit, "Not enough free memory to start another plug-in host");
        }
    }
    Reservation(const Reservation&) = delete;
    ~Reservation() { --used; }
};

struct Peer {
    Reservation reservation;
    std::unique_ptr<Changes> pending = std::make_unique<Changes>();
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
    using Clock = std::chrono::steady_clock;
    Clock::time_point deadline{};

    Peer(const ScanEntry& entry, const DeviceState& state, bool offline, bool editor = false)
        : Peer(entry, state, ProcessorSetup{48000, frames_limit, 2, offline}, false, true, editor) {}

    Peer(const ScanEntry& entry, const DeviceState& state, ProcessorSetup setup, bool admission,
         bool probe = false, bool editor = false, HANDLE presentation_mapping = nullptr, bool inspect = false) {
        check(setup.channels == 2 && state.type == entry.type && entry.fingerprint.size() == 64, "Invalid plug-in setup");
        const LockedBinary locked(juce::File(entry.description.fileOrIdentifier));
        check(entry.fingerprint == locked.digest, "Plug-in binary changed since discovery");
        constrain_job(job.value);
        std::array inherited{mapping.value, send0.value, send1.value, done0.value, done1.value, presentation_mapping};
        const auto handles = std::span(inherited).first(presentation_mapping ? 6u : 5u);
        ProcessAttributes attributes(handles);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.lpAttributeList = attributes.list;
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
        const auto role = presentation_mapping ? "--vst3-editor-child" : probe ? "--isolation-probe-child" : "--vst3-processor-child";
        auto command = "\"" + exe + "\" " + role + " \"" + entry.description.fileOrIdentifier + "\"";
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
            throw Error(ErrorCode::io, "Could not assign plug-in child to its job");
        }
        auto& start = view.data->start;
        start.head = header<Start>(Kind::start, 1);
        start.parent = GetCurrentProcessId();
        start.child = info.dwProcessId;
        start.rate = setup.rate;
        start.block = setup.max_block;
        start.offline = setup.offline;
        start.uid = entry.description.uniqueId;
        start.admission = admission;
        start.inspect = inspect;
        start.instrument = entry.description.isInstrument;
        start.editor = editor;
        check(state.type.size() == 37 && state.parameters.size() <= device_max_parameters && state.opaque.size() <= start.preset.size(), "state bound");
        std::copy_n(state.type.data() + 5, 32, start.class_id.data());
        start.preset_bytes = static_cast<U32>(state.opaque.size());
        if (admission) {
            start.preset_bytes = 64;
            std::ranges::copy(entry.fingerprint, start.preset.begin());
        } else {
            validate_device_state(state);
            std::ranges::copy(state.opaque.view(), start.preset.begin());
        }
        for (const auto& item : state.parameters) {
            auto& field = view.data->overrides[view.data->override_count++];
            std::ranges::copy(item.id, field.id.begin());
            field.value = std::visit([](auto x) {
                using T = decltype(x);
                const auto kind = std::is_same_v<T, bool> ? ParameterKind::boolean :
                    std::is_same_v<T, double> ? ParameterKind::continuous : ParameterKind::integer;
                return Value{static_cast<double>(x), static_cast<U32>(kind)};
            }, item.value);
        }
        local = std::make_unique<Start>(start);
        check(valid(*local) && ResumeThread(thread.value) != DWORD(-1), "start child");
        if (presentation_mapping) return;
        const auto signal = wait(0, 12000);
        if (signal == WAIT_OBJECT_0 + 1) {
            DWORD code{};
            check(GetExitCodeProcess(process.value, &code) != 0, "read child exit code");
            if (admission && code == limit_exit)
                throw Error(ErrorCode::limit, "Plug-in exceeds admission limits");
            throw StartupExit(code);
        }
        check(signal == WAIT_OBJECT_0, "child did not start");
        ready = view.data->ready;
        check(valid(ready, *local), "Invalid plug-in bus layout, timing or descriptor count");
        if (!probe) return;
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
        if (deadline == Clock::time_point{})
            deadline = Clock::now() + std::chrono::nanoseconds(std::int64_t{r.frames} * 750'000'000 / local->rate);
        pending_slot = static_cast<unsigned>(sequence++ % 2);
        auto& changes = view.data->changes[pending_slot];
        changes.count = pending->count;
        changes.clear = pending->clear;
        std::copy_n(pending->entries.begin(), pending->count, changes.entries.begin());
        pending->count = pending->clear = 0;
        view.data->requests[pending_slot] = r;
        return SetEvent(pending_slot ? send1.value : send0.value) != 0;
    }
    Signal read(Result& result, Wait mode) const noexcept {
        do {
            const auto code = wait(pending_slot, mode == Wait::offline ? 5000 : 0);
            if (code == WAIT_OBJECT_0 + 1) return Signal::exited;
            if (code == WAIT_OBJECT_0) {
                result = view.data->results[pending_slot];
                return mode == Wait::live && Clock::now() >= deadline ? Signal::late : Signal::ready;
            }
            if (code != WAIT_TIMEOUT) return Signal::failed;
            if (mode != Wait::live) break;
            YieldProcessor();
        } while (Clock::now() < deadline);
        return Signal::pending;
    }
    ~Peer() {
        // A signalled process has released its private commit before we return the reservation.
        if (process.value && WaitForSingleObject(process.value, 0) == WAIT_TIMEOUT) {
            TerminateJobObject(job.value, 1);
            WaitForSingleObject(process.value, 1000);
        }
    }
    void stop() {
        Request request{};
        submit(request, static_cast<unsigned>(sequence % 2), Kind::stop);
        DWORD code{};
        check(WaitForSingleObject(process.value, 5000) == WAIT_OBJECT_0 &&
            GetExitCodeProcess(process.value, &code) && !code, "child close failed");
    }
};
} // namespace kj::vst3::isolation
