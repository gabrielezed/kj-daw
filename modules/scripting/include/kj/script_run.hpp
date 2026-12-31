#pragma once

#include <kj/script_frames.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>

namespace kj::script {

inline constexpr std::size_t max_source_bytes = 64 * 1024;
inline constexpr std::size_t max_json_bytes = 64 * 1024; // Of the arguments, and of the result.
inline constexpr Limits max_limits{.script_ms = 60'000, .total_ms = 120'000, .listen_ms = 300'000};
// After a deadline the script still has this long to end by itself and report its line.
inline constexpr std::chrono::milliseconds kill_grace{250};

// Thrown by a handler to end the run at once. The script cannot catch it.
struct RunAborted { Failure failure; };

// Answers one call. Every argument comes from a hostile process and needs a full check. A kj::Error becomes an error
// that the script can catch. Long work watches the stop token, which also reports a passed deadline.
using Answer = std::variant<List, Failure>;
using CallHandler = std::function<Answer(std::size_t function, const List& arguments, std::stop_token)>;

struct Outcome {
    Value result;
    std::string printed;
    bool printed_cut{};
    std::optional<Failure> failure; // Empty when the script finished.
    std::chrono::milliseconds script_time{}, total_time{}, listen_time{};
};

// Runs one program in its own process and returns when that process has ended. The handler runs on the calling thread,
// one call at a time. A stop request kills the process and gives the failure code script_cancelled. Throws kj::Error
// for a program that breaks the limits before it starts, or when the process cannot be started.
Outcome run_script(const std::filesystem::path& program, const Start&, const CallHandler&, std::stop_token = {});

// The value as one JSON document. Throws kj::Error for text that is not UTF-8 and for numbers that JSON cannot hold.
std::string json_text(const Value&);

} // namespace kj::script
