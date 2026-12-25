// Enters the sandbox of kj-script and tries the action that its first input byte names. It answers with one byte: y when
// the action was possible, n when it was refused. Native code reaches the system directly, which no Lua script can.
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
#include <sddl.h>

#include <cstddef>
#include <string>
#include <vector>

namespace {
// The parent sends a zero-terminated value after the action: a path, a port, a process ID or a handle.
std::wstring value() {
    std::wstring text;
    wchar_t next{};
    for (DWORD count{}; ReadFile(GetStdHandle(STD_INPUT_HANDLE), &next, sizeof next, &count, nullptr) && count == sizeof next && next;)
        text += next;
    return text;
}

// Each answer is `y`, `n`, or `e` when the attempt could not even be made.
char answer(bool possible) { return possible ? 'y' : 'n'; }
char opened(HANDLE handle) { return answer(handle && handle != INVALID_HANDLE_VALUE); }

template<class Function> Function* imported(const wchar_t* library, const char* name) {
    const auto module = LoadLibraryW(library);
    return module ? reinterpret_cast<Function*>(reinterpret_cast<void*>(GetProcAddress(module, name))) : nullptr;
}

// Loaded by name, so a system that hides the library from the sandbox does not stop the other attempts.
char connects(unsigned short port) {
    const auto start = imported<decltype(WSAStartup)>(L"ws2_32.dll", "WSAStartup");
    const auto create = imported<decltype(socket)>(L"ws2_32.dll", "socket");
    const auto join = imported<decltype(connect)>(L"ws2_32.dll", "connect");
    WSADATA data{};
    if (!start || !create || !join || start(MAKEWORD(2, 2), &data)) return 'e';
    const auto connection = create(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connection == INVALID_SOCKET) return 'n';
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = static_cast<unsigned short>(port << 8 | port >> 8);
    address.sin_addr.s_addr = 0x0100007F; // 127.0.0.1
    return answer(join(connection, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0);
}

char opens_key(const std::wstring& name, REGSAM access) {
    HKEY key{};
    return answer(RegOpenKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, access, &key) == ERROR_SUCCESS);
}

// Which policies are in force: `y` for all, otherwise the number of the first that is missing.
char policies() {
    PROCESS_MITIGATION_DYNAMIC_CODE_POLICY code{};
    PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY calls{};
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
    PROCESS_MITIGATION_BINARY_SIGNATURE_POLICY libraries{};
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY children{};
    const auto self = GetCurrentProcess();
    if (!GetProcessMitigationPolicy(self, ProcessDynamicCodePolicy, &code, sizeof code) || !code.ProhibitDynamicCode) return '1';
    if (!GetProcessMitigationPolicy(self, ProcessSystemCallDisablePolicy, &calls, sizeof calls) || !calls.DisallowWin32kSystemCalls) return '2';
    if (!GetProcessMitigationPolicy(self, ProcessExtensionPointDisablePolicy, &extensions, sizeof extensions) || !extensions.DisableExtensionPoints) return '3';
    if (!GetProcessMitigationPolicy(self, ProcessSignaturePolicy, &libraries, sizeof libraries) || !libraries.MicrosoftSignedOnly) return '4';
    if (!GetProcessMitigationPolicy(self, ProcessChildProcessPolicy, &children, sizeof children) || !children.NoChildProcessCreation) return '5';
    return 'y';
}

// Writes into the folder that Windows gives to the container.
char leaves_a_file() {
    std::vector<std::byte> bytes(1024);
    DWORD size{};
    if (!GetTokenInformation(GetCurrentProcessToken(), TokenAppContainerSid, bytes.data(), static_cast<DWORD>(bytes.size()), &size)) return 'e';
    const auto encode = imported<decltype(ConvertSidToStringSidW)>(L"advapi32.dll", "ConvertSidToStringSidW");
    const auto locate = imported<HRESULT WINAPI(PCWSTR, PWSTR*)>(L"userenv.dll", "GetAppContainerFolderPath");
    LPWSTR sid{};
    PWSTR folder{};
    if (!encode || !locate || !encode(reinterpret_cast<const TOKEN_APPCONTAINER_INFORMATION*>(bytes.data())->TokenAppContainer, &sid) ||
        FAILED(locate(sid, &folder)))
        return 'e';
    return opened(CreateFileW((std::wstring(folder) + L"\\left.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
}

char attempt(char action, const std::wstring& text) {
    switch (action) {
        case '0': return 'y';
        case 'm': return answer(std::malloc(1 << 20) != nullptr);
        case 'r': return opened(CreateFileW(text.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        case 'w': return opened(CreateFileW(text.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
        case 'l': return answer(LoadLibraryW(text.c_str()) != nullptr);
        case 'n': return connects(static_cast<unsigned short>(std::stoul(text)));
        case 'g': return opens_key(text, KEY_READ);
        case 's': return opens_key(text, KEY_SET_VALUE);
        case 'f': {
            auto command = text;
            STARTUPINFOW startup{};
            startup.cb = sizeof startup;
            PROCESS_INFORMATION created{};
            return answer(CreateProcessW(text.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &created));
        }
        case 'x': return answer(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE) != nullptr);
        case 'a': return answer(VirtualAlloc(nullptr, std::size_t{1} << 30, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) != nullptr);
        case 'q': return opened(OpenProcess(PROCESS_VM_READ, FALSE, std::stoul(text)));
        case 'k': return opened(OpenProcess(PROCESS_TERMINATE, FALSE, std::stoul(text)));
        case 'd': return opened(OpenProcess(PROCESS_DUP_HANDLE, FALSE, std::stoul(text)));
        case 'h': SetEvent(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(text)))); return 'y';
        case 'p': return policies();
        case 'c': return leaves_a_file();
        case 'i': { // Gives its process ID and waits.
            const auto self = GetCurrentProcessId();
            DWORD count{};
            WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), &self, sizeof self, &count, nullptr);
            return value().empty() ? 'y' : 'n';
        }
    }
    return 'e';
}
} // namespace

int main(int arguments, char**) {
    // With an argument it runs without the sandbox, to show that an attempt works where nothing forbids it.
    if (arguments == 1 && !kj::script::enter_sandbox()) return 4;
    char action{};
    DWORD count{};
    if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), &action, 1, &count, nullptr) || !count) std::_Exit(2);
    const char result = attempt(action, value());
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), &result, 1, &count, nullptr);
    std::_Exit(0);
}
#else
int main() { return 4; }
#endif
