// Enters the sandbox of kj-script and tries the action that its first input byte names. It answers with one byte: was
// the action possible? Native code reaches the system directly, which no Lua script can.
#include "../../apps/script-host/sandbox.hpp"

#include <cstdint>
#include <cstdlib>

#ifdef __linux__
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {
bool attempt(char action) {
    switch (action) {
        case '0': return true;
        case 'm': return std::malloc(1 << 20) != nullptr;
        case 'r': return open("/etc/passwd", O_RDONLY) >= 0;
        case 'w': return open("/tmp/kj-sandbox-probe", O_CREAT | O_WRONLY, 0600) >= 0;
        case 'n': return socket(AF_INET, SOCK_STREAM, 0) >= 0;
        case 'u': return socket(AF_UNIX, SOCK_STREAM, 0) >= 0;
        case 'f': return fork() >= 0;
        case 'e': {
            char* const arguments[]{nullptr};
            return execve("/bin/true", arguments, arguments) == 0;
        }
        case 'x': return mmap(nullptr, 4096, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED;
        case 'k': return kill(getppid(), 0) == 0;
        case 'p': return ptrace(PTRACE_TRACEME, 0, nullptr, nullptr) == 0;
        case 'd': return dup(STDOUT_FILENO) >= 0;
        case 'o': return write(STDERR_FILENO, "x", 1) == 1;
        case 'a': return mmap(nullptr, std::size_t{1} << 30, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) != MAP_FAILED;
    }
    return false;
}
} // namespace

int main() {
    if (!kj::script::enter_sandbox()) return 4;
    char action{};
    if (read(STDIN_FILENO, &action, 1) != 1) std::_Exit(2);
    const char result = attempt(action) ? 'y' : 'n';
    if (write(STDOUT_FILENO, &result, 1) != 1) std::_Exit(2);
    std::_Exit(0);
}
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>

#include <string>

namespace {
// The parent sends a zero-terminated value after the action: a path, a port, a process ID or a handle.
std::wstring value() {
    std::wstring text;
    wchar_t next{};
    for (DWORD count{}; ReadFile(GetStdHandle(STD_INPUT_HANDLE), &next, sizeof next, &count, nullptr) && count == sizeof next && next;)
        text += next;
    return text;
}

bool opened(HANDLE handle) { return handle && handle != INVALID_HANDLE_VALUE; }

// Loaded by name, so a system that hides the library from the sandbox does not stop the other attempts.
bool connects(unsigned short port) {
    const auto library = LoadLibraryW(L"ws2_32.dll");
    if (!library) return false;
    const auto start = reinterpret_cast<decltype(&WSAStartup)>(reinterpret_cast<void*>(GetProcAddress(library, "WSAStartup")));
    const auto create = reinterpret_cast<decltype(&socket)>(reinterpret_cast<void*>(GetProcAddress(library, "socket")));
    const auto join = reinterpret_cast<decltype(&connect)>(reinterpret_cast<void*>(GetProcAddress(library, "connect")));
    WSADATA data{};
    if (!start || !create || !join || start(MAKEWORD(2, 2), &data)) return false;
    const auto connection = create(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connection == INVALID_SOCKET) return false;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = static_cast<unsigned short>(port << 8 | port >> 8);
    address.sin_addr.s_addr = 0x0100007F; // 127.0.0.1
    return join(connection, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
}

bool attempt(char action, const std::wstring& text) {
    switch (action) {
        case '0': return true;
        case 'm': return std::malloc(1 << 20) != nullptr;
        case 'r': return opened(CreateFileW(text.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        case 'w': return opened(CreateFileW(text.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
        case 'n': return connects(static_cast<unsigned short>(std::stoul(text)));
        case 'g': {
            HKEY key{};
            return RegOpenKeyExW(HKEY_CURRENT_USER, text.c_str(), 0, KEY_READ, &key) == ERROR_SUCCESS;
        }
        case 's': {
            HKEY key{};
            return RegOpenKeyExW(HKEY_CURRENT_USER, text.c_str(), 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS;
        }
        case 'f': {
            auto command = text;
            STARTUPINFOW startup{};
            startup.cb = sizeof startup;
            PROCESS_INFORMATION created{};
            return CreateProcessW(text.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &created) != 0;
        }
        case 'x': return VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) != nullptr;
        case 'a': return VirtualAlloc(nullptr, std::size_t{1} << 30, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != nullptr;
        case 'q': return opened(OpenProcess(PROCESS_VM_READ, FALSE, std::stoul(text)));
        case 'k': return opened(OpenProcess(PROCESS_TERMINATE, FALSE, std::stoul(text)));
        case 'h': SetEvent(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(text)))); return true;
    }
    return false;
}
} // namespace

int main() {
    if (!kj::script::enter_sandbox()) return 4;
    char action{};
    DWORD count{};
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), &action, 1, &count, nullptr) || !count) std::_Exit(2);
    const char result = attempt(action, value()) ? 'y' : 'n';
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), &result, 1, &count, nullptr);
    std::_Exit(0);
}
#else
int main() { return 4; }
#endif
