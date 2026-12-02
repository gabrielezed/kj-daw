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

} // namespace kj::platform
