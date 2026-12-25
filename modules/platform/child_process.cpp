#include <kj/child_process.hpp>
#include <kj/foundation.hpp>

#include <algorithm>
#include <array>
#include <cwchar>
#include <random>
#include <string>
#include <type_traits>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <userenv.h>
#elif defined(__linux__)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <mutex>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace kj {

#ifdef _WIN32
namespace {
[[noreturn]] void fail(const char* message) {
    throw Error(ErrorCode::io, std::string(message) + " (system error " + std::to_string(GetLastError()) + ")");
}

struct Handle {
    HANDLE value{};
    Handle() = default;
    ~Handle() { close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    void close() {
        if (value) CloseHandle(value);
        value = nullptr;
    }
};

std::wstring random_name() {
    std::random_device random;
    std::wstring name;
    for (int i = 0; i < 4; ++i) name += std::to_wstring(random()) + (i < 3 ? L"-" : L"");
    return name;
}

// Removes containers that a KJ process could not remove because it was killed.
void remove_abandoned_containers(const std::wstring& prefix) {
    std::wstring packages(32'768, L'\0');
    packages.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", packages.data(), static_cast<DWORD>(packages.size())));
    if (packages.empty()) return;
    WIN32_FIND_DATAW found{};
    const auto search = FindFirstFileW((packages + L"\\Packages\\" + prefix + L"*").c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        const auto owner = static_cast<DWORD>(std::wcstoul(found.cFileName + prefix.size(), nullptr, 10));
        Handle process;
        process.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner);
        if (!process.value && GetLastError() == ERROR_INVALID_PARAMETER) DeleteAppContainerProfile(found.cFileName);
    } while (FindNextFileW(search, &found));
    FindClose(search);
}

// The app container of one helper process. Windows starts no process in a container without a profile, and a profile
// has a folder and a registry key that the helper may write. Each helper therefore gets its own, which ends with it:
// nothing passes from one run to another, and two helpers cannot reach each other.
struct Container {
    Container() {
        const std::wstring prefix = L"KJ.Helper.";
        remove_abandoned_containers(prefix);
        name = (prefix + std::to_wstring(GetCurrentProcessId()) + L"." + random_name()).substr(0, 64);
        const auto result = CreateAppContainerProfile(name.c_str(), L"KJ helper", L"Confines one KJ helper process", nullptr, 0, &sid);
        if (FAILED(result)) {
            SetLastError(static_cast<DWORD>(result));
            fail("Could not isolate the helper process");
        }
    }
    ~Container() {
        FreeSid(sid);
        DeleteAppContainerProfile(name.c_str());
    }
    Container(const Container&) = delete;
    Container& operator=(const Container&) = delete;
    std::wstring name;
    PSID sid{};
};

// A pipe to the child. This end is never inheritable, and it is overlapped so that a kill releases it even when another
// program holds a copy of the other end. As the server end it also gives the child nothing to impersonate.
void connect(Handle& ours, Handle& theirs, bool child_reads) {
    constexpr DWORD bytes = 64 * 1024;
    const auto name = L"\\\\.\\pipe\\kj-helper-" + std::to_wstring(GetCurrentProcessId()) + L"-" + random_name();
    const auto server = CreateNamedPipeW(name.c_str(),
        (child_reads ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, bytes, bytes, 0, nullptr);
    if (server == INVALID_HANDLE_VALUE) fail("Could not connect the helper process");
    ours.value = server;
    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    const auto client = CreateFileW(name.c_str(), child_reads ? GENERIC_READ : GENERIC_WRITE, 0, &inheritable, OPEN_EXISTING, 0, nullptr);
    if (client == INVALID_HANDLE_VALUE) fail("Could not connect the helper process");
    theirs.value = client;
}

// What the system enforces on a helper from its first instruction. Every value outlives the process creation.
struct Confinement {
    Confinement(PSID container, HANDLE& job, std::span<HANDLE> inherited) {
        constexpr DWORD count = 6;
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, count, 0, &bytes);
        storage.resize(bytes);
        const auto created = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(created, count, 0, &bytes)) fail("Could not prepare the helper process");
        list.reset(created);
        capabilities.AppContainerSid = container; // No capability at all: no network and no files of the user.
        // The child belongs to the job from its creation, so no failure or crash of KJ can leave it behind.
        set(PROC_THREAD_ATTRIBUTE_JOB_LIST, &job, sizeof job);
        // Limits inheritance to the two pipe ends, whatever else in this process is inheritable.
        set(PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited.data(), inherited.size_bytes());
        set(PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &capabilities, sizeof capabilities);
        set(PROC_THREAD_ATTRIBUTE_ALL_APPLICATION_PACKAGES_POLICY, &packages, sizeof packages);
        set(PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY, &children, sizeof children);
        set(PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY, &mitigations, sizeof mitigations);
    }
    Confinement(const Confinement&) = delete;
    Confinement& operator=(const Confinement&) = delete;

    void set(DWORD_PTR attribute, void* value, SIZE_T bytes) {
        if (!UpdateProcThreadAttribute(list.get(), 0, attribute, value, bytes, nullptr, nullptr))
            fail("Could not isolate the helper process");
    }

    struct Delete { void operator()(LPPROC_THREAD_ATTRIBUTE_LIST value) const { DeleteProcThreadAttributeList(value); } };
    SECURITY_CAPABILITIES capabilities{};
    DWORD packages = PROCESS_CREATION_ALL_APPLICATION_PACKAGES_OPT_OUT; // Not even what every store app may read.
    DWORD children = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
    DWORD64 mitigations = PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
        PROCESS_CREATION_MITIGATION_POLICY_BLOCK_NON_MICROSOFT_BINARIES_ALWAYS_ON | // Libraries, not the program itself.
        PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON;
    std::vector<std::byte> storage;
    std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, Delete> list;
};
} // namespace

struct ChildProcess::State {
    // Moves some bytes and gives their number, or 0 when the child has ended or was killed.
    template<class Operation> DWORD transfer(HANDLE pipe, Operation operation) {
        OVERLAPPED progress{};
        progress.hEvent = moved.value;
        ResetEvent(moved.value);
        DWORD count{};
        if (WaitForSingleObject(killed.value, 0) == WAIT_OBJECT_0) return 0;
        if (operation(pipe, &progress)) return GetOverlappedResult(pipe, &progress, &count, FALSE) ? count : 0;
        if (GetLastError() != ERROR_IO_PENDING) return 0;
        // The first signalled handle counts, so bytes that arrived before the child ended are still read.
        const std::array<HANDLE, 3> events{moved.value, killed.value, process.value};
        if (WaitForMultipleObjects(static_cast<DWORD>(events.size()), events.data(), FALSE, INFINITE) != WAIT_OBJECT_0) CancelIoEx(pipe, &progress);
        return GetOverlappedResult(pipe, &progress, &count, TRUE) ? count : 0;
    }

    Container container; // First, so it is removed after every handle to the child is closed.
    Handle job, process, input, output, moved, killed;
};

ChildProcess::ChildProcess(const std::filesystem::path& program, std::size_t memory_limit) : state_(std::make_unique<State>()) {
    auto& state = *state_;
    state.moved.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state.killed.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!state.moved.value || !state.killed.value) fail("Could not prepare the helper process");
    state.job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS |
        JOB_OBJECT_LIMIT_PRIORITY_CLASS;
    limits.BasicLimitInformation.PriorityClass = NORMAL_PRIORITY_CLASS; // The child cannot raise it above the audio.
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = memory_limit;
    if (!state.job.value || !SetInformationJobObject(state.job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        fail("Could not limit the helper process");

    Handle child_input, child_output;
    connect(state.input, child_input, true);
    connect(state.output, child_output, false);

    HANDLE handles[]{child_input.value, child_output.value};
    Confinement confinement(state.container.sid, state.job.value, handles);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = child_input.value;
    startup.StartupInfo.hStdOutput = child_output.value;
    startup.lpAttributeList = confinement.list.get();
    auto command = L'"' + program.wstring() + L'"';
    // The container may not open the current folder of this process, and process creation wants this one variable.
    wchar_t system[MAX_PATH]{};
    if (const auto length = GetSystemDirectoryW(system, MAX_PATH); !length || length >= MAX_PATH) fail("Could not start the helper process");
    auto environment = L"LOCALAPPDATA=" + std::wstring(system) + L'\0';
    PROCESS_INFORMATION created{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE,
                        DETACHED_PROCESS | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                        environment.data(), system, &startup.StartupInfo, &created))
        fail("Could not start the helper process");
    state.process.value = created.hProcess;
    CloseHandle(created.hThread);
}

ChildProcess::~ChildProcess() {
    kill();
    WaitForSingleObject(state_->process.value, 5'000);
}

bool ChildProcess::read(std::span<char> data) {
    while (!data.empty()) {
        const auto wanted = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
        const auto count = state_->transfer(state_->output.value, [&](HANDLE pipe, OVERLAPPED* progress) {
            return ReadFile(pipe, data.data(), wanted, nullptr, progress);
        });
        if (!count) return false;
        data = data.subspan(count);
    }
    return true;
}

bool ChildProcess::write(std::string_view data) {
    while (!data.empty()) {
        const auto wanted = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
        const auto count = state_->transfer(state_->input.value, [&](HANDLE pipe, OVERLAPPED* progress) {
            return WriteFile(pipe, data.data(), wanted, nullptr, progress);
        });
        if (!count) return false;
        data.remove_prefix(count);
    }
    return true;
}

void ChildProcess::kill() noexcept {
    SetEvent(state_->killed.value);
    TerminateJobObject(state_->job.value, 1);
}

#elif defined(__linux__)

struct ChildProcess::State {
    std::mutex mutex; // Guards the process ID: after the child is collected, the system can reuse it.
    pid_t process{-1};
    int socket{-1};
    ~State() {
        if (socket >= 0) ::close(socket);
    }
};

ChildProcess::ChildProcess(const std::filesystem::path& program, std::size_t) : state_(std::make_unique<State>()) {
    int ends[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends)) throw Error(ErrorCode::io, "Could not connect the helper process");
    state_->socket = ends[0];

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attributes);
    int error = posix_spawn_file_actions_adddup2(&actions, ends[1], STDIN_FILENO);
    if (!error) error = posix_spawn_file_actions_adddup2(&actions, STDIN_FILENO, STDOUT_FILENO);
    if (!error) error = posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    if (!error) error = posix_spawn_file_actions_addclosefrom_np(&actions, STDERR_FILENO + 1);
    sigset_t signals;
    sigemptyset(&signals);
    if (!error) error = posix_spawnattr_setsigmask(&attributes, &signals);
    if (!error) error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK);
    auto name = program.string();
    char* arguments[]{name.data(), nullptr};
    char* environment[]{nullptr};
    if (!error) error = ::posix_spawn(&state_->process, name.c_str(), &actions, &attributes, arguments, environment);
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    ::close(ends[1]);
    if (error) {
        state_->process = -1;
        throw Error(ErrorCode::io, "Could not start the helper process");
    }
}

ChildProcess::~ChildProcess() {
    kill();
    const std::lock_guard lock(state_->mutex);
    while (::waitpid(state_->process, nullptr, 0) < 0 && errno == EINTR) {}
    state_->process = -1;
}

bool ChildProcess::read(std::span<char> data) {
    while (!data.empty()) {
        const auto count = ::recv(state_->socket, data.data(), data.size(), 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        data = data.subspan(static_cast<std::size_t>(count));
    }
    return true;
}

bool ChildProcess::write(std::string_view data) {
    while (!data.empty()) {
        const auto count = ::send(state_->socket, data.data(), data.size(), MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        data.remove_prefix(static_cast<std::size_t>(count));
    }
    return true;
}

void ChildProcess::kill() noexcept {
    const std::lock_guard lock(state_->mutex);
    if (state_->process > 0) ::kill(state_->process, SIGKILL);
}

#else

struct ChildProcess::State {};
ChildProcess::ChildProcess(const std::filesystem::path&, std::size_t) {
    throw Error(ErrorCode::io, "Helper processes are not available on this system");
}
ChildProcess::~ChildProcess() = default;
bool ChildProcess::read(std::span<char>) { return false; }
bool ChildProcess::write(std::string_view) { return false; }
void ChildProcess::kill() noexcept {}

#endif

std::filesystem::path program_beside(std::string_view name) {
#ifdef _WIN32
    std::wstring self(32'768, L'\0'); // The longest path that Windows has.
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    if (self.empty()) throw Error(ErrorCode::io, "Could not find the program folder");
    return std::filesystem::path(self).parent_path() / (std::string(name) + ".exe");
#elif defined(__linux__)
    return std::filesystem::read_symlink("/proc/self/exe").parent_path() / name;
#else
    static_cast<void>(name);
    throw Error(ErrorCode::io, "Helper processes are not available on this system");
#endif
}

} // namespace kj
