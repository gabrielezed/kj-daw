#pragma once

#include "locked_binary.hpp"
#include "host_protocol.hpp"
#include "isolation.hpp"
#include "block_link.hpp"
#include "child_job.hpp"
#include <atomic>
#include <psapi.h>
#include <tlhelp32.h>

namespace kj::hosting {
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
// native device. Reservations span construction, publication, overlap with retiring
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

    Peer(const PluginTarget& target, const DeviceState& state, ProcessorSetup setup, bool admission,
         bool probe = false, bool editor = false, HANDLE presentation_mapping = nullptr, bool inspect = false) {
        check(setup.channels == 2 && state.type == target.type && target.fingerprint.size() == 64, "Invalid plug-in setup");
        const LockedBinary locked(juce::File(juce::String::fromUTF8(target.binary.empty() ? target.path.c_str() : target.binary.c_str())));
        check(target.fingerprint == locked.digest, "Plug-in binary changed since discovery");
        constrain_job(job.value);
        std::array inherited{mapping.value, send0.value, send1.value, done0.value, done1.value, presentation_mapping};
        const auto handles = std::span(inherited).first(presentation_mapping ? 6u : 5u);
        ProcessAttributes attributes(handles);
        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof startup;
        startup.lpAttributeList = attributes.list;
        const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
        const auto role = presentation_mapping ? target.editor_role
            : probe ? (target.probe_role.empty() ? target.processor_role : target.probe_role)
                    : target.processor_role;
        check(!role.empty(), "Missing plug-in child role");
        auto command = "\"" + exe + "\" " + juce::String(role) + " \"" +
            juce::String::fromUTF8(target.path.c_str()) + "\"";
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
        start.uid = static_cast<std::int32_t>(target.format_uid);
        start.admission = admission;
        start.inspect = inspect;
        start.instrument = target.instrument;
        start.editor = editor;
        start.format = static_cast<U32>(target.format);
        start.plugin_id_bytes = 0;
        start.plugin_id.fill(0);
        check(state.parameters.size() <= device_max_parameters && state.opaque.size() <= start.preset.size(), "state bound");
        if (target.format == PluginFormat::vst3) {
            check(state.type.size() == 37 && target.plugin_id.size() == 32, "state type bound");
            std::copy_n(target.plugin_id.data(), 32, start.class_id.data());
        } else {
            check(!target.plugin_id.empty() && target.plugin_id.size() < start.plugin_id.size(), "plug-in id bound");
            std::copy(target.plugin_id.begin(), target.plugin_id.end(), start.plugin_id.begin());
            start.plugin_id_bytes = static_cast<U32>(target.plugin_id.size());
        }
        start.preset_bytes = static_cast<U32>(state.opaque.size());
        if (admission) {
            start.preset_bytes = 64;
            std::ranges::copy(target.fingerprint, start.preset.begin());
        } else {
            validate_device_state(state);
            std::ranges::copy(state.opaque.view(), start.preset.begin());
        }
        for (const auto& item : state.parameters) {
            auto& field = view.data->overrides[view.data->override_count++];
            std::ranges::fill(field.id, 0);
            std::copy(item.id.begin(), item.id.end(), field.id.begin());
            field.value = encode_value(item.value);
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
} // namespace kj::hosting
