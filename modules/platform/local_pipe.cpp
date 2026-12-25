#include <kj/local_pipe.hpp>
#include <kj/foundation.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include <sddl.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <thread>
#include <vector>

namespace kj::platform {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr DWORD max_request = 136 * 1024; // Of a script. The gateway holds every other request to less.
constexpr DWORD max_response = 2 * 1024 * 1024;
constexpr char limit_response[] = R"({"protocol":1,"id":null,"ok":false,"error":{"code":"limit","message":"Frame exceeds the protocol size limit"}})";

struct Handle {
    explicit Handle(HANDLE handle) : value(handle) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    HANDLE value;
};

struct LocalMemory {
    HLOCAL value{};
    ~LocalMemory() { LocalFree(value); }
};

HANDLE make_pipe() {
    HANDLE raw_token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw_token))
        throw Error(ErrorCode::io, "Cannot identify the Windows user");
    const Handle token(raw_token);
    DWORD size{};
    GetTokenInformation(token.value, TokenUser, nullptr, 0, &size);
    std::vector<std::byte> user(size);
    if (!GetTokenInformation(token.value, TokenUser, user.data(), size, &size))
        throw Error(ErrorCode::io, "Cannot read the Windows user SID");
    LPWSTR sid{};
    if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid, &sid))
        throw Error(ErrorCode::io, "Cannot encode the Windows user SID");
    const LocalMemory sid_memory{sid};
    // Exactly one SID. The single-instance, first-instance pipe stays open for
    // the entire endpoint lifetime. Remote access is rejected by the pipe mode.
    const auto sddl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
    LocalMemory descriptor;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                               &descriptor.value, nullptr))
        throw Error(ErrorCode::io, "Cannot secure the local session endpoint");
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor.value, FALSE};
    const auto name = LocalPipe::endpoint();
    const auto path = L"\\\\.\\pipe\\" + std::wstring(name.begin(), name.end());
    const auto pipe = CreateNamedPipeW(path.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 16 * 1024, 16 * 1024, 0, &security);
    if (pipe == INVALID_HANDLE_VALUE) throw Error(ErrorCode::io, "Cannot open the local session endpoint");
    return pipe;
}

bool complete(HANDLE pipe, OVERLAPPED& op, DWORD& done, std::stop_token stop, Clock::time_point deadline) {
    while (!stop.stop_requested() && Clock::now() < deadline) {
        const auto result = WaitForSingleObject(op.hEvent, 20);
        if (result == WAIT_OBJECT_0) return GetOverlappedResult(pipe, &op, &done, FALSE) != FALSE;
        if (result != WAIT_TIMEOUT) break;
    }
    CancelIoEx(pipe, &op);
    GetOverlappedResult(pipe, &op, &done, TRUE);
    return false;
}
} // namespace

struct LocalPipe::Server {
    explicit Server(Reply callback) : pipe(make_pipe()), event(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
        reply(std::move(callback)) {
        if (!event.value) throw Error(ErrorCode::io, "Cannot create the pipe completion event");
        worker = std::jthread([this](std::stop_token stop) { serve(stop); });
    }

    template<class Buffer, class Transfer>
    bool transfer(Buffer* bytes, DWORD size, Transfer io, std::stop_token stop, Clock::time_point deadline) {
        while (size && !stop.stop_requested() && Clock::now() < deadline) {
            OVERLAPPED op{};
            op.hEvent = event.value;
            ResetEvent(event.value);
            DWORD done{};
            if (!io(pipe.value, bytes, size, &done, &op) &&
                (GetLastError() != ERROR_IO_PENDING || !complete(pipe.value, op, done, stop, deadline)))
                return false;
            if (!done) return false;
            bytes += done;
            size -= done;
        }
        return size == 0;
    }

    void exchange(std::stop_token stop) {
        const auto deadline = Clock::now() + 2s;
        DWORD length{};
        if (!transfer(reinterpret_cast<char*>(&length), sizeof(length), ReadFile, stop, deadline)) return;
        std::string response;
        if (length > max_request) {
            response = limit_response;
        } else {
            std::string request(length, '\0');
            if (!transfer(request.data(), length, ReadFile, stop, deadline)) return;
            ULONG client_pid{};
            if (!GetNamedPipeClientProcessId(pipe.value, &client_pid)) return;
            response = reply(std::move(request), client_pid, [&] {
                return stop.stop_requested() || !PeekNamedPipe(pipe.value, nullptr, 0, nullptr, nullptr, nullptr);
            });
        }
        if (response.empty()) return;
        if (response.size() > max_response) response = limit_response;
        length = static_cast<DWORD>(response.size());
        const auto write_by = Clock::now() + 2s;
        if (!transfer(reinterpret_cast<const char*>(&length), sizeof(length), WriteFile, stop, write_by) ||
            !transfer(response.data(), length, WriteFile, stop, write_by)) return;
        // Keep unread output alive until the client acknowledges or closes.
        char acknowledgement{};
        transfer(&acknowledgement, 1, ReadFile, stop, write_by);
    }

    void serve(std::stop_token stop) {
        while (!stop.stop_requested()) {
            OVERLAPPED op{};
            op.hEvent = event.value;
            ResetEvent(event.value);
            if (!ConnectNamedPipe(pipe.value, &op)) {
                const auto error = GetLastError();
                DWORD done{};
                if (error != ERROR_PIPE_CONNECTED &&
                    (error != ERROR_IO_PENDING || !complete(pipe.value, op, done, stop, Clock::time_point::max())))
                    return;
            }
            try { exchange(stop); } catch (const std::exception&) {}
            DisconnectNamedPipe(pipe.value);
        }
    }

    Handle pipe, event;
    Reply reply;
    std::jthread worker;
};

LocalPipe::LocalPipe(Reply reply) : server(std::make_unique<Server>(std::move(reply))) {}
LocalPipe::~LocalPipe() = default;

std::string LocalPipe::endpoint() { return "kj-live-v1-" + std::to_string(GetCurrentProcessId()); }

std::string LocalPipe::random_id() {
    std::array<unsigned char, 32> bytes{};
    if (BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        throw Error(ErrorCode::io, "The operating system could not generate a session credential");
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

std::shared_ptr<const ProcessWatch> ProcessWatch::open(std::uint32_t pid) {
    const auto process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return {};
    return std::shared_ptr<const ProcessWatch>(new ProcessWatch(process));
}

ProcessWatch::~ProcessWatch() { CloseHandle(handle); }

bool ProcessWatch::running() const { return WaitForSingleObject(handle, 0) == WAIT_TIMEOUT; }

} // namespace kj::platform
