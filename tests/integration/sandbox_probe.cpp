// Enters the sandbox of kj-script and tries the action that its first input byte names. It answers with one byte when
// the action was possible. Native code reaches the system directly, which no Lua script can.
#include "../../apps/script-host/sandbox.hpp"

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
#else
int main() { return 4; }
#endif
