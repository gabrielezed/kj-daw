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
#include <sddl.h>
#include <userenv.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <utility>
#include <vector>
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

struct Closing {
    HANDLE value{};
    ~Closing() { if (value) CloseHandle(value); }
};

// Starts the probe like any program of the user, with the given pipe ends.
Closing start_outside(const std::filesystem::path& program, HANDLE input, HANDLE output) {
    auto command = L'"' + program.wstring() + L"\" outside";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = input;
    startup.hStdOutput = output;
    PROCESS_INFORMATION created{};
    if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &created)) return {};
    CloseHandle(created.hThread);
    return {created.hProcess};
}

// The same attempt without the sandbox.
char outside(const std::filesystem::path& program, char action, const std::wstring& value = {}) {
    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    Closing child_input, input, output, child_output;
    if (!CreatePipe(&child_input.value, &input.value, &inheritable, 0) || !CreatePipe(&output.value, &child_output.value, &inheritable, 0)) return '-';
    SetHandleInformation(input.value, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(output.value, HANDLE_FLAG_INHERIT, 0);
    const auto process = start_outside(program, child_input.value, child_output.value);
    CloseHandle(std::exchange(child_output.value, nullptr));
    DWORD count{};
    char result{};
    WriteFile(input.value, &action, 1, &count, nullptr);
    WriteFile(input.value, value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)), &count, nullptr);
    return process.value && ReadFile(output.value, &result, 1, &count, nullptr) && count ? result : '-';
}

// Lets one group of containers read a file: AC for every container, S-1-15-2-2 also for the less privileged ones.
void admit(const std::filesystem::path& file, const std::wstring& group) {
    PSECURITY_DESCRIPTOR rules{};
    REQUIRE(ConvertStringSecurityDescriptorToSecurityDescriptorW((L"D:P(A;;FA;;;WD)(A;;GRGX;;;" + group + L")").c_str(), SDDL_REVISION_1, &rules, nullptr));
    const auto set = SetFileSecurityW(file.c_str(), DACL_SECURITY_INFORMATION, rules);
    LocalFree(rules);
    REQUIRE(set);
}

std::filesystem::path containers() {
    std::wstring local(32'768, L'\0');
    local.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(), static_cast<DWORD>(local.size())));
    return std::filesystem::path(local) / "Packages";
}

// The folders that Windows keeps for the helpers of one KJ process.
std::vector<std::filesystem::path> helper_folders(const std::wstring& owner) {
    std::vector<std::filesystem::path> folders;
    WIN32_FIND_DATAW found{};
    const auto search = FindFirstFileW((containers() / (L"KJ.Helper." + owner + L".*")).c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return folders;
    do folders.push_back(containers() / found.cFileName); while (FindNextFileW(search, &found));
    FindClose(search);
    return folders;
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
    // Possible for a program of the user, and refused in the sandbox. A crash or a failed start is not a refusal.
    const auto refused = [&](char action, const std::wstring& value = {}) {
        INFO(action);
        CHECK(outside(probe, action, value) == 'y');
        CHECK(attempt(probe, action, value) == 'n');
    };

    REQUIRE(attempt(probe, '0') == 'y');
    CHECK(attempt(probe, 'm') == 'y');
    CHECK(attempt(probe, 'p') == 'y'); // Every policy is in force.
    CHECK(outside(probe, 'p') == '1');
    refused('x'); // Executable memory.
    refused('a'); // More memory than the limit.

    refused('r', secret.wstring());
    refused('w', fresh.wstring());
    const auto self = std::to_wstring(GetCurrentProcessId());
    refused('q', self);
    refused('k', self);

    // Files that admit containers show which kind this is, and that a refusal above comes from the rules of the file.
    const auto common = folder.path / "common.txt", restricted = folder.path / "restricted.txt", library = folder.path / "library.dll";
    std::ofstream(common) << "for every container";
    std::ofstream(restricted) << "also for the less privileged";
    std::filesystem::copy_file(KJ_SANDBOX_PROBE, library);
    admit(common, L"AC");
    admit(restricted, L"S-1-15-2-2");
    admit(library, L"S-1-15-2-2");
    refused('r', common.wstring());
    CHECK(attempt(probe, 'r', restricted.wstring()) == 'y');
    // The sandbox may read these two, but not load a library that Microsoft did not sign or start a program.
    CHECK(attempt(probe, 'r', library.wstring()) == 'y');
    refused('l', library.wstring());
    wchar_t system[MAX_PATH]{};
    REQUIRE(GetSystemDirectoryW(system, MAX_PATH));
    const auto program = std::wstring(system) + L"\\hostname.exe";
    CHECK(attempt(probe, 'r', program) == 'y');
    refused('f', program);

    const std::wstring name = L"Software\\KJ-sandbox-test";
    HKEY key{};
    REQUIRE(RegCreateKeyExW(HKEY_CURRENT_USER, name.c_str(), 0, nullptr, REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS);
    refused('g', name);
    refused('s', name);
    RegCloseKey(key);
    RegDeleteKeyW(HKEY_CURRENT_USER, name.c_str());

    // An inheritable handle of this process that nobody passed on.
    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    const auto event = CreateEventW(&inheritable, TRUE, FALSE, nullptr);
    REQUIRE(event);
    const auto number = std::to_wstring(reinterpret_cast<std::uintptr_t>(event));
    (void)attempt(probe, 'h', number);
    CHECK(WaitForSingleObject(event, 0) == WAIT_TIMEOUT);
    CHECK(outside(probe, 'h', number) == 'y');
    CHECK(WaitForSingleObject(event, 0) == WAIT_OBJECT_0);
    CloseHandle(event);

    WSADATA data{};
    REQUIRE(WSAStartup(MAKEWORD(2, 2), &data) == 0);
    const auto listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof address;
    REQUIRE(bind(listener, reinterpret_cast<sockaddr*>(&address), size) == 0);
    REQUIRE(listen(listener, 4) == 0);
    REQUIRE(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
    const auto port = std::to_wstring(ntohs(address.sin_port));
    CHECK(outside(probe, 'n', port) == 'y');
    // Windows may refuse the socket library itself. The probe enters only without a network capability, and local
    // addresses are closed to every container.
    const auto network = attempt(probe, 'n', port);
    INFO(network);
    CHECK((network == 'n' || network == 'e'));
    closesocket(listener);
    WSACleanup();
}

TEST_CASE("Helper processes share nothing", "[scripting]") {
    const auto self = std::to_wstring(GetCurrentProcessId());
    {
        ChildProcess waiting(KJ_SANDBOX_PROBE, memory_limit);
        REQUIRE(waiting.write({"i\0\0", 3}));
        DWORD id{};
        REQUIRE(waiting.read({reinterpret_cast<char*>(&id), sizeof id}));
        CHECK(outside(KJ_SANDBOX_PROBE, 'd', std::to_wstring(id)) == 'y');
        CHECK(attempt(KJ_SANDBOX_PROBE, 'd', std::to_wstring(id)) == 'n');
        CHECK(helper_folders(self).size() == 1);
    }
    CHECK(helper_folders(self).empty());

    // What broken-out code could leave in its own folder goes with the helper.
    char wrote{};
    {
        ChildProcess writing(KJ_SANDBOX_PROBE, memory_limit);
        const auto folders = helper_folders(self);
        REQUIRE(folders.size() == 1);
        const auto message = (folders.front() / "AC" / "left.txt").wstring();
        REQUIRE(writing.write("w"));
        REQUIRE(writing.write({reinterpret_cast<const char*>(message.c_str()), (message.size() + 1) * sizeof(wchar_t)}));
        REQUIRE(writing.read({&wrote, 1}));
        CHECK(std::filesystem::exists(message) == (wrote == 'y'));
    }
    WARN("Writing into the folder of its own container: " << wrote);
    CHECK(helper_folders(self).empty());

    // A container whose KJ was killed. No process has this ID.
    const std::wstring dead = L"4294967292", abandoned = L"KJ.Helper." + dead + L".1";
    PSID sid{};
    REQUIRE(SUCCEEDED(CreateAppContainerProfile(abandoned.c_str(), L"KJ test", L"KJ test", nullptr, 0, &sid)));
    FreeSid(sid);
    REQUIRE(helper_folders(dead).size() == 1);
    CHECK(attempt(KJ_SANDBOX_PROBE, '0') == 'y');
    CHECK(helper_folders(dead).empty());
}

TEST_CASE("A killed helper releases its reader while other programs start", "[scripting]") {
    // Other code in this process may start programs that inherit every inheritable handle, and so an end of a pipe.
    const auto job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    REQUIRE(SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits));
    SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
    Closing input, writer;
    REQUIRE(CreatePipe(&input.value, &writer.value, &inheritable, 0));
    std::jthread other([&](std::stop_token stop) {
        for (int i = 0; i < 60 && !stop.stop_requested(); ++i) {
            const auto process = start_outside(KJ_SANDBOX_PROBE, input.value, nullptr);
            if (process.value) AssignProcessToJobObject(job, process.value);
        }
    });
    for (int i = 0; i < 20; ++i) {
        ChildProcess helper(KJ_SANDBOX_PROBE, memory_limit);
        std::jthread stopper([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            helper.kill();
        });
        const auto start = std::chrono::steady_clock::now();
        char byte{};
        CHECK_FALSE(helper.read({&byte, 1}));
        CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    }
    other.request_stop();
    other.join();
    CloseHandle(job);
}

TEST_CASE("A helper process starts quickly", "[scripting]") {
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(attempt(KJ_SANDBOX_PROBE, '0') == 'y');
    const auto spent = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    WARN("Start, answer and exit: " << spent.count() << " ms");
}
#endif
