#include <kj/child_process.hpp>
#include <kj/foundation.hpp>
#include <kj/script_run.hpp>

#include <array>
#include <atomic>
#include <charconv>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace kj::script {
namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr std::size_t process_memory = std::size_t{384} * 1024 * 1024;
constexpr std::chrono::seconds start_limit{10}; // An antivirus scan can hold back a program that never ran before.

// Kills the child when the current deadline passes. No hook inside Lua stops a long pattern match, so this must not
// depend on the child.
class Watchdog {
public:
    Watchdog(ChildProcess& child, Clock::time_point deadline)
        : deadline_(deadline), thread_([this, &child](std::stop_token stop) { watch(child, stop); }) {}
    void set(Clock::time_point deadline) {
        {
            const std::lock_guard lock(mutex_);
            deadline_ = deadline;
        }
        changed_.notify_all();
    }
    bool fired() const { return fired_; }

private:
    void watch(ChildProcess& child, const std::stop_token& stop) {
        std::unique_lock lock(mutex_);
        while (!stop.stop_requested()) {
            const auto deadline = deadline_;
            if (Clock::now() >= deadline) {
                fired_ = true;
                child.kill();
                return;
            }
            changed_.wait_until(lock, stop, deadline, [&] { return deadline_ != deadline; });
        }
    }
    std::mutex mutex_;
    std::condition_variable_any changed_;
    Clock::time_point deadline_;
    std::atomic<bool> fired_{};
    std::jthread thread_; // Last, so it ends before the members it uses.
};

struct Message {
    FrameKind kind{};
    std::string payload;
};

// The child ended or was killed. The caller knows why.
struct Disconnected {};

Message receive(ChildProcess& child) {
    std::array<char, frame_header_bytes> header{};
    if (!child.read(header)) throw Disconnected{};
    const auto [kind, bytes] = read_header({header.data(), header.size()}, max_frame_from_child);
    Message message{kind, std::string(bytes, '\0')};
    if (!child.read(message.payload)) throw Disconnected{};
    return message;
}

void send(ChildProcess& child, Writer frame) {
    if (!child.write(frame.take())) throw Disconnected{};
}

void validate(const Start& start) {
    const auto require = [](bool condition, const char* message) {
        if (!condition) throw Error(ErrorCode::limit, message);
    };
    require(start.source.size() <= max_source_bytes, "A script is limited to 64 KiB");
    if (!valid_utf8(start.source)) throw Error(ErrorCode::format, "A script must be UTF-8 text");
    require(json_text(start.args).size() <= max_json_bytes, "Script arguments are limited to 64 KiB");
    const auto within = [](std::int64_t value, std::int64_t most) { return value > 0 && value <= most; };
    require(within(start.limits.script_ms, max_limits.script_ms) && within(start.limits.total_ms, max_limits.total_ms) &&
                within(start.limits.memory_bytes, max_limits.memory_bytes) &&
                within(start.limits.printed_bytes, max_limits.printed_bytes),
            "A script limit is out of range");
}

Answer answer_call(const CallHandler& handler, Reader reader, std::size_t functions) {
    const auto function = reader.integer();
    if (function < 0 || static_cast<std::uint64_t>(function) >= functions) throw ProtocolError("Unknown function");
    auto arguments = reader.value();
    reader.end();
    const auto* list = std::get_if<List>(&arguments.data);
    if (!list) throw ProtocolError("A call needs a list of arguments");
    try {
        return handler(static_cast<std::size_t>(function), *list);
    } catch (const Error& error) {
        Failure failure{.code = std::string(code_name(error.code)), .message = error.what()};
        if (error.fault) {
            failure.operation = error.fault->operation;
            failure.field = error.fault->field;
            failure.expected = error.fault->expected;
            failure.received = error.fault->received;
        }
        return failure;
    }
}

Writer answer_frame(const Answer& answer) {
    try {
        if (const auto* results = std::get_if<List>(&answer)) {
            Writer frame(FrameKind::reply);
            frame.list(results->size());
            for (const auto& result : *results) frame.value(result);
            if (frame.size() <= max_frame_to_child) return frame;
        } else {
            Writer frame(FrameKind::fault);
            frame.failure(std::get<Failure>(answer));
            if (frame.size() <= max_frame_to_child) return frame;
        }
    } catch (const ProtocolError&) {} // One value alone is too large.
    Writer frame(FrameKind::fault);
    frame.failure({.code = "limit", .message = "The answer is too large for a script"});
    return frame;
}

void read_printed(Reader& reader, Outcome& outcome, std::size_t limit) {
    outcome.printed = reader.text();
    outcome.printed_cut = reader.boolean();
    reader.end();
    if (outcome.printed.size() > limit) throw ProtocolError("Too much printed text");
}

} // namespace

Outcome run_script(const std::filesystem::path& program, const Start& start, const CallHandler& handler, std::stop_token stop) {
    validate(start);
    const milliseconds script_limit(start.limits.script_ms), total_limit(start.limits.total_ms);

    ChildProcess child(program, process_memory);
    Watchdog watchdog(child, Clock::now() + start_limit);
    const std::stop_callback cancel(stop, [&] { child.kill(); });

    Outcome outcome;
    auto began = Clock::now();
    Clock::duration waited{};
    bool started{};
    const auto finish = [&](std::optional<Failure> failure) {
        const auto total = started ? Clock::now() - began : Clock::duration{};
        outcome.total_time = std::chrono::duration_cast<milliseconds>(total);
        outcome.script_time = std::chrono::duration_cast<milliseconds>(total - waited);
        outcome.failure = std::move(failure);
        if (outcome.failure) outcome.result = {};
        return std::move(outcome);
    };
    try {
        const auto ready = receive(child);
        if (ready.kind != FrameKind::ready || !ready.payload.empty()) throw ProtocolError("Unexpected first frame");
        Writer first(FrameKind::start);
        write_start(first, start);
        began = Clock::now();
        started = true;
        // Script time leaves out the waits, so each wait moves the deadline.
        const auto resume = [&] { watchdog.set(began + std::min<Clock::duration>(script_limit + waited, total_limit) + kill_grace); };
        resume();
        send(child, std::move(first));
        for (;;) {
            const auto message = receive(child);
            Reader reader(message.payload, max_values_from_child);
            if (message.kind == FrameKind::call) {
                const auto before = Clock::now();
                watchdog.set(began + total_limit + kill_grace);
                auto frame = answer_frame(answer_call(handler, reader, start.functions.size()));
                waited += Clock::now() - before;
                resume();
                send(child, std::move(frame));
            } else if (message.kind == FrameKind::finished) {
                outcome.result = reader.value();
                read_printed(reader, outcome, static_cast<std::size_t>(start.limits.printed_bytes));
                try {
                    if (json_text(outcome.result).size() <= max_json_bytes) return finish({});
                } catch (const Error& error) {
                    return finish(Failure{.code = "script_result", .message = error.what()});
                }
                return finish(Failure{.code = "script_result", .message = "The returned value is limited to 64 KiB"});
            } else if (message.kind == FrameKind::failed) {
                auto failure = reader.failure();
                read_printed(reader, outcome, static_cast<std::size_t>(start.limits.printed_bytes));
                return finish(std::move(failure));
            } else {
                throw ProtocolError("Unexpected frame");
            }
        }
    } catch (const Disconnected&) {
        if (stop.stop_requested()) return finish(Failure{.code = "script_cancelled", .message = "The script was stopped"});
        if (watchdog.fired() && started) return finish(Failure{.code = "script_time", .message = "The script ran out of time and was ended"});
        return finish(Failure{.code = "script_failed", .message = started ? "The script process ended unexpectedly" : "The script process did not start"});
    } catch (const RunAborted& aborted) {
        return finish(aborted.failure);
    } catch (const ProtocolError&) {
        return finish(Failure{.code = "script_failed", .message = "The script process sent an invalid answer"});
    }
}

std::string json_text(const Value& value) {
    struct {
        std::string text;
        void quote(const std::string& item) {
            if (!valid_utf8(item)) throw Error(ErrorCode::format, "Text that leaves or enters a script must be UTF-8");
            text += json_quote(item);
        }
        void operator()(std::monostate) { text += "null"; }
        void operator()(bool item) { text += item ? "true" : "false"; }
        void operator()(std::int64_t item) { text += std::to_string(item); }
        void operator()(std::uint64_t item) { text += std::to_string(item); }
        void operator()(double item) {
            if (!std::isfinite(item)) throw Error(ErrorCode::format, "JSON has no infinite or undefined numbers");
            std::array<char, 32> digits{};
            text.append(digits.data(), std::to_chars(digits.data(), digits.data() + digits.size(), item).ptr);
        }
        void operator()(const std::string& item) { quote(item); }
        void operator()(const List& items) {
            text += '[';
            for (const auto& item : items) {
                if (&item != items.data()) text += ',';
                std::visit(*this, item.data);
            }
            text += ']';
        }
        void operator()(const Record& fields) {
            text += '{';
            for (const auto& field : fields) {
                if (&field != fields.data()) text += ',';
                quote(field.first);
                text += ':';
                std::visit(*this, field.second.data);
            }
            text += '}';
        }
    } json;
    std::visit(json, value.data);
    return std::move(json.text);
}

} // namespace kj::script
