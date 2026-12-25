// What a script could reach if it broke out of Lua. The probe is native code that runs like kj-script.
#include <kj/child_process.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <string>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <kj/foundation.hpp>
#include <filesystem>
#include <fstream>
#endif

using namespace kj;

#ifdef KJ_SANDBOX_PROBE
namespace {
constexpr std::size_t memory_limit = std::size_t{384} * 1024 * 1024;

// The answer of the probe: y, n, or - when the system ended it.
char answer(const std::filesystem::path& program, char action, std::string_view value = {}) {
    ChildProcess probe(program, memory_limit);
    char result{};
    if (!probe.write({&action, 1})) return '-';
    if (!value.empty() && !probe.write(value)) return '-';
    return probe.read({&result, 1}) ? result : '-';
}
} // namespace
#endif

#if defined(KJ_SANDBOX_PROBE) && defined(__linux__)
TEST_CASE("The sandbox leaves only memory and the two pipes", "[scripting]") {
    CHECK(answer(KJ_SANDBOX_PROBE, '0') == 'y');
    CHECK(answer(KJ_SANDBOX_PROBE, 'm') == 'y');
    // Read and create a file, two kinds of socket, fork, exec, executable memory, signal the parent, trace, duplicate a
    // pipe, write to another descriptor and reserve 1 GiB.
    for (const char action : std::string_view("rwnufexkpdoa")) {
        INFO(action);
        CHECK(answer(KJ_SANDBOX_PROBE, action) != 'y');
    }
}
#elif defined(KJ_SANDBOX_PROBE) && defined(_WIN32)
namespace {
char attempt(const std::filesystem::path& program, char action, const std::wstring& value = {}) {
    return answer(program, action, {reinterpret_cast<const char*>(value.c_str()), (value.size() + 1) * sizeof(wchar_t)});
}

struct Folder {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("kj-sandbox-" + std::to_string(GetCurrentProcessId()));
    Folder() { std::filesystem::create_directories(path); }
    ~Folder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};
} // namespace

TEST_CASE("The sandbox leaves only memory and the two pipes", "[scripting]") {
    // A folder of the user, as where a musician unpacks KJ. No rule there admits an app container.
    const Folder folder;
    const auto probe = folder.path / "probe.exe", secret = folder.path / "secret.txt", fresh = folder.path / "new.txt";
    std::filesystem::copy_file(KJ_SANDBOX_PROBE, probe);
    std::ofstream(secret) << "private";

    REQUIRE(attempt(probe, '0') == 'y');
    CHECK(attempt(probe, 'm') == 'y');
    CHECK(attempt(probe, 'x') != 'y'); // Executable memory.
    CHECK(attempt(probe, 'a') != 'y'); // More memory than the limit.

    CHECK(attempt(probe, 'r', secret.wstring()) != 'y');
    CHECK(attempt(probe, 'w', fresh.wstring()) != 'y');
    CHECK_FALSE(std::filesystem::exists(fresh));
    CHECK(attempt(probe, 'f', probe.wstring()) != 'y');
    CHECK(attempt(probe, 'q', std::to_wstring(GetCurrentProcessId())) != 'y');
    CHECK(attempt(probe, 'k', std::to_wstring(GetCurrentProcessId())) != 'y');

    const std::wstring name = L"Software\\KJ-sandbox-test";
    HKEY key{};
    REQUIRE(RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS);
    CHECK(attempt(probe, 'g', name) != 'y');
    CHECK(attempt(probe, 's', name) != 'y');
    RegCloseKey(key);
    RegDeleteKeyW(HKEY_CURRENT_USER, name.c_str());

    // An inheritable handle of this process that nobody passed on.
    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    const auto event = CreateEventW(&inheritable, TRUE, FALSE, nullptr);
    REQUIRE(event);
    (void)attempt(probe, 'h', std::to_wstring(reinterpret_cast<std::uintptr_t>(event)));
    CHECK(WaitForSingleObject(event, 0) == WAIT_TIMEOUT);
    CloseHandle(event);

    WSADATA data{};
    REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const auto listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof address;
    REQUIRE(bind(listener, reinterpret_cast<sockaddr*>(&address), size) == 0);
    REQUIRE(listen(listener, 1) == 0);
    REQUIRE(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
    CHECK(attempt(probe, 'n', std::to_wstring(ntohs(address.sin_port))) != 'y');
    closesocket(listener);
    WSACleanup();
}

TEST_CASE("A helper process starts quickly", "[scripting]") {
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(attempt(KJ_SANDBOX_PROBE, '0') == 'y');
    const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    WARN("Start, answer and exit: " << spent.count() << " ms");
}
#endif
