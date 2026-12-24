#include <kj/child_process.hpp>
#include <kj/foundation.hpp>

#include <algorithm>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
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
[[noreturn]] void fail(const char* message) { throw Error(ErrorCode::io, message); }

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

// Limits inheritance to the two pipe ends, whatever else in this process is inheritable.
struct InheritedHandles {
    explicit InheritedHandles(std::span<HANDLE> handles) {
        SIZE_T bytes{};
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        storage.resize(bytes);
        list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) fail("Could not prepare the helper process");
        if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles.data(), handles.size_bytes(), nullptr, nullptr)) {
            DeleteProcThreadAttributeList(list);
            fail("Could not restrict the handles of the helper process");
        }
    }
    ~InheritedHandles() { DeleteProcThreadAttributeList(list); }
    InheritedHandles(const InheritedHandles&) = delete;
    InheritedHandles& operator=(const InheritedHandles&) = delete;
    std::vector<std::byte> storage;
    LPPROC_THREAD_ATTRIBUTE_LIST list{};
};
} // namespace

struct ChildProcess::State {
    Handle job, process, input, output;
};

ChildProcess::ChildProcess(const std::filesystem::path& program, std::size_t memory_limit) : state_(std::make_unique<State>()) {
    auto& state = *state_;
    state.job.value = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_PROCESS_MEMORY | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    limits.BasicLimitInformation.ActiveProcessLimit = 1;
    limits.ProcessMemoryLimit = memory_limit;
    if (!state.job.value || !SetInformationJobObject(state.job.value, JobObjectExtendedLimitInformation, &limits, sizeof limits))
        fail("Could not limit the helper process");

    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    Handle child_input, child_output;
    constexpr DWORD pipe_bytes = 64 * 1024;
    if (!CreatePipe(&child_input.value, &state.input.value, &inheritable, pipe_bytes) ||
        !CreatePipe(&state.output.value, &child_output.value, &inheritable, pipe_bytes) ||
        !SetHandleInformation(state.input.value, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(state.output.value, HANDLE_FLAG_INHERIT, 0))
        fail("Could not connect the helper process");

    HANDLE handles[]{child_input.value, child_output.value};
    InheritedHandles inherited(handles);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof startup;
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = child_input.value;
    startup.StartupInfo.hStdOutput = child_output.value;
    startup.lpAttributeList = inherited.list;
    auto command = L'"' + program.wstring() + L'"';
    wchar_t environment[2]{};
    PROCESS_INFORMATION created{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT,
                        environment, nullptr, &startup.StartupInfo, &created))
        fail("Could not start the helper process");
    state.process.value = created.hProcess;
    Handle thread;
    thread.value = created.hThread;
    if (!AssignProcessToJobObject(state.job.value, created.hProcess) || ResumeThread(created.hThread) == static_cast<DWORD>(-1)) {
        TerminateProcess(created.hProcess, 1);
        fail("Could not limit the helper process");
    }
}

ChildProcess::~ChildProcess() {
    kill();
    WaitForSingleObject(state_->process.value, 5'000);
}

bool ChildProcess::read(std::span<char> data) {
    while (!data.empty()) {
        DWORD count{};
        const auto wanted = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
        if (!ReadFile(state_->output.value, data.data(), wanted, &count, nullptr) || !count) return false;
        data = data.subspan(count);
    }
    return true;
}

bool ChildProcess::write(std::string_view data) {
    while (!data.empty()) {
        DWORD count{};
        const auto wanted = static_cast<DWORD>(std::min<std::size_t>(data.size(), 1u << 20));
        if (!WriteFile(state_->input.value, data.data(), wanted, &count, nullptr) || !count) return false;
        data.remove_prefix(count);
    }
    return true;
}

void ChildProcess::kill() noexcept { TerminateJobObject(state_->job.value, 1); }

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
