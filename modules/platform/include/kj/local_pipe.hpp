#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace kj::platform {

// Windows adapter. One bounded, length-prefixed request per connection.
class LocalPipe {
public:
    using Cancelled = std::function<bool()>;
    using Reply = std::function<std::string(std::string, std::uint32_t, const Cancelled&)>;

    explicit LocalPipe(Reply reply);
    ~LocalPipe();

    LocalPipe(const LocalPipe&) = delete;
    LocalPipe& operator=(const LocalPipe&) = delete;

    static std::string endpoint();
    static std::string random_id();

private:
    struct Server;
    std::unique_ptr<Server> server;
};

// Follows one local process. The open handle keeps Windows from giving its PID to another process.
class ProcessWatch {
public:
    // Null when the process is gone or cannot be observed.
    static std::shared_ptr<const ProcessWatch> open(std::uint32_t pid);
    ~ProcessWatch();

    ProcessWatch(const ProcessWatch&) = delete;
    ProcessWatch& operator=(const ProcessWatch&) = delete;

    bool running() const;

private:
    explicit ProcessWatch(void* process) : handle(process) {}
    void* handle;
};

} // namespace kj::platform
