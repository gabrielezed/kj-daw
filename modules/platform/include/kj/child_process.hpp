#pragma once

#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <string_view>

namespace kj {

// One helper program whose input and output are private pipes. It gets no arguments, nothing of this environment and no
// other handle of this process. Its error output is discarded. On Windows it runs in an app container of its own
// without any capability, cannot start a process, load a foreign library or make code executable, and is not started when
// that setup fails. On Linux the
// program confines itself.
class ChildProcess {
public:
    // The memory limit is enforced on Windows only, with a job object that also forbids further processes.
    ChildProcess(const std::filesystem::path& program, std::size_t memory_limit);
    ~ChildProcess(); // Kills a child that is still running.
    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    // Both block until everything is transferred, and belong to one thread. They return false when the child has ended.
    bool read(std::span<char>);
    bool write(std::string_view);
    // Safe from any thread and more than once. It releases a blocked read or write.
    void kill() noexcept;

private:
    struct State;
    std::unique_ptr<State> state_;
};

// The absolute path of a program in the folder of this one. `name` has no extension.
std::filesystem::path program_beside(std::string_view name);

} // namespace kj
