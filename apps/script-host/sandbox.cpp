#include "sandbox.hpp"

#if defined(__linux__) && !defined(KJ_SCRIPT_UNCONFINED)
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <array>
#include <cstddef>
#endif

namespace kj::script {

#if defined(__linux__) && !defined(KJ_SCRIPT_UNCONFINED)
namespace {

#if defined(__x86_64__)
constexpr std::uint32_t architecture = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr std::uint32_t architecture = AUDIT_ARCH_AARCH64;
#else
constexpr std::uint32_t architecture = 0; // No filter is written for this processor, so scripts are refused.
#endif

bool limit(int resource, rlim_t most) {
    const rlimit value{most, most};
    return setrlimit(resource, &value) == 0;
}

constexpr sock_filter load(std::size_t offset) { return BPF_STMT(BPF_LD | BPF_W | BPF_ABS, static_cast<std::uint32_t>(offset)); }
constexpr sock_filter answer(std::uint32_t action) { return BPF_STMT(BPF_RET | BPF_K, action); }
// Continues when the loaded word equals the value, otherwise skips some instructions.
constexpr sock_filter unless_equal(std::uint32_t value, std::uint8_t skip) { return BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, value, 0, skip); }

constexpr std::size_t number_at = offsetof(seccomp_data, nr);
// The low word of an argument on the little-endian systems above. The kernel reads a descriptor from this word only.
constexpr std::size_t argument_at(std::size_t index) { return offsetof(seccomp_data, args) + index * sizeof(std::uint64_t); }

} // namespace

bool enter_sandbox() noexcept {
    if (!architecture) return false;
    constexpr rlim_t memory = rlim_t{384} * 1024 * 1024;
    if (!limit(RLIMIT_AS, memory) || !limit(RLIMIT_CORE, 0) || !limit(RLIMIT_FSIZE, 0) || !limit(RLIMIT_NPROC, 0) ||
        !limit(RLIMIT_NOFILE, 0) || !limit(RLIMIT_CPU, 130))
        return false;

#define KJ_ALLOW(call) unless_equal(__NR_##call, 1), answer(SECCOMP_RET_ALLOW)
    // Loads an argument, which replaces the call number. A mismatch ends in the final answer of this rule.
#define KJ_ALLOW_ON(call, descriptor) \
    unless_equal(__NR_##call, 4), load(argument_at(0)), unless_equal(descriptor, 1), answer(SECCOMP_RET_ALLOW), answer(SECCOMP_RET_KILL_PROCESS)
#define KJ_ALLOW_WITHOUT_EXECUTION(call)                                                                             \
    unless_equal(__NR_##call, 4), load(argument_at(2)), BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 1, 0),        \
        answer(SECCOMP_RET_ALLOW), answer(SECCOMP_RET_KILL_PROCESS)
    sock_filter rules[]{
        load(offsetof(seccomp_data, arch)),
        unless_equal(architecture, 1),
        BPF_JUMP(BPF_JMP | BPF_JA, 1, 0, 0),
        answer(SECCOMP_RET_KILL_PROCESS),
        load(number_at),
        KJ_ALLOW_ON(read, STDIN_FILENO),
        KJ_ALLOW_ON(write, STDOUT_FILENO),
        KJ_ALLOW_WITHOUT_EXECUTION(mmap),
        KJ_ALLOW_WITHOUT_EXECUTION(mprotect),
        KJ_ALLOW(munmap),
        KJ_ALLOW(mremap),
        KJ_ALLOW(madvise),
        KJ_ALLOW(brk),
        KJ_ALLOW(futex),
        KJ_ALLOW(getrandom), // The allocator asks once.
        KJ_ALLOW(clock_gettime), // Usually answered without a system call.
        KJ_ALLOW(gettimeofday),
        KJ_ALLOW(rt_sigreturn),
        KJ_ALLOW(exit),
        KJ_ALLOW(exit_group),
        answer(SECCOMP_RET_KILL_PROCESS),
    };
#undef KJ_ALLOW
#undef KJ_ALLOW_ON
#undef KJ_ALLOW_WITHOUT_EXECUTION
    const sock_fprog filter{static_cast<unsigned short>(std::size(rules)), rules};
    return prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 && prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &filter) == 0;
}
#elif defined(_WIN32)
// KJ confines this process before it starts. Without that, for example when somebody starts it by hand, no script runs.
bool enter_sandbox() noexcept {
    DWORD contained{}, size{};
    alignas(TOKEN_GROUPS) std::array<std::byte, 1024> capabilities{};
    return GetTokenInformation(GetCurrentProcessToken(), TokenIsAppContainer, &contained, sizeof contained, &size) && contained &&
        GetTokenInformation(GetCurrentProcessToken(), TokenCapabilities, capabilities.data(), static_cast<DWORD>(capabilities.size()), &size) &&
        reinterpret_cast<const TOKEN_GROUPS*>(capabilities.data())->GroupCount == 0;
}
#else
bool enter_sandbox() noexcept { return true; }
#endif

} // namespace kj::script
