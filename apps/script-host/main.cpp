// kj-script runs one Lua program for KJ and exits. Its input and output are private pipes: it has no arguments, opens
// no file and prints nothing.
#include "runtime.hpp"
#include "sandbox.hpp"

#include <cstdlib>
#include <exception>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <cerrno>
#include <unistd.h>
#ifdef __linux__
#include <csignal>
#include <sys/prctl.h>
#endif
#endif

namespace {
using namespace kj::script;

#ifdef _WIN32
std::size_t read_some(char* data, std::size_t size) {
    DWORD count{};
    return ReadFile(GetStdHandle(STD_INPUT_HANDLE), data, static_cast<DWORD>(size), &count, nullptr) ? count : 0;
}
std::size_t write_some(const char* data, std::size_t size) {
    DWORD count{};
    return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), data, static_cast<DWORD>(size), &count, nullptr) ? count : 0;
}
#else
template<class Transfer>
std::size_t transfer(Transfer&& once) {
    for (;;) {
        const auto count = once();
        if (count >= 0) return static_cast<std::size_t>(count);
        if (errno != EINTR) return 0;
    }
}
std::size_t read_some(char* data, std::size_t size) { return transfer([&] { return ::read(STDIN_FILENO, data, size); }); }
std::size_t write_some(const char* data, std::size_t size) { return transfer([&] { return ::write(STDOUT_FILENO, data, size); }); }
#endif

[[noreturn]] void leave(int code) { std::_Exit(code); }

void receive(char* data, std::size_t size) {
    while (size) {
        const auto count = read_some(data, size);
        if (!count) leave(2); // KJ is gone.
        data += count, size -= count;
    }
}

void send(std::string_view bytes) {
    while (!bytes.empty()) {
        const auto count = write_some(bytes.data(), bytes.size());
        if (!count) leave(2);
        bytes.remove_prefix(count);
    }
}

Answer next_frame() {
    std::string header(frame_header_bytes, '\0');
    receive(header.data(), header.size());
    const auto [kind, bytes] = read_header(header, max_frame_to_child);
    Answer answer{kind, std::string(bytes, '\0')};
    receive(answer.payload.data(), bytes);
    return answer;
}

} // namespace

int main() {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#ifdef _MSC_VER
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#elif defined(__linux__)
    prctl(PR_SET_PDEATHSIG, SIGKILL); // Never outlive KJ, not even inside a pattern match that no hook can stop.
#endif
    if (!enter_sandbox()) leave(4);
    try {
        send(Writer(FrameKind::ready).take());
        const auto start = next_frame();
        if (start.kind != FrameKind::start) leave(3);
        send(run_program(start.payload, [](std::string frame) {
            send(frame);
            return next_frame();
        }));
    } catch (const std::exception&) {
        leave(3); // KJ reports a run that ended without a final frame.
    }
    leave(0);
}
