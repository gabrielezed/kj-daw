#pragma once

#include <kj/value.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The private protocol between KJ and one kj-script process. Both ends are built from the same source, but KJ treats the
// child as hostile: every read checks types, sizes and nesting.
namespace kj::script {

inline constexpr std::int64_t protocol_version = 3;

enum class FrameKind : std::uint8_t {
    ready = 1, // Child: the process started. Empty.
    start,     // KJ: protocol version, then the fields of Start.
    call,      // Child: function index and a list of arguments. Then it waits for one reply or fault.
    reply,     // KJ: a list of results.
    fault,     // KJ: a Failure. The script can catch it.
    finished,  // Child: the result value and the printed text.
    failed     // Child: a Failure and the printed text.
};

// A frame is a 32-bit little-endian payload size, one kind byte and the payload.
inline constexpr std::size_t frame_header_bytes = 5;
inline constexpr std::size_t max_frame_from_child = std::size_t{4} * 1024 * 1024;
inline constexpr std::size_t max_frame_to_child = std::size_t{32} * 1024 * 1024;
inline constexpr std::size_t max_result_frame = std::size_t{1} * 1024 * 1024;
inline constexpr std::size_t max_value_depth = 32;
inline constexpr std::size_t max_values_from_child = 200'000;

class ProtocolError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// An empty Lua table has no visible kind and arrives as an empty list. Unsigned integers arrive as signed ones.
using List = ValueList;
using Record = ValueMap;

struct Failure {
    std::string code{}, message{}, operation{}, field{}, expected{}, received{};
    std::int64_t line{}; // 0 when unknown.
    bool operator==(const Failure&) const = default;
};

enum class Tag : std::uint8_t { nil, no, yes, integer, number, text, list, record };

class Writer {
public:
    explicit Writer(FrameKind);
    void nil();
    void boolean(bool);
    void integer(std::int64_t);
    void number(double);
    void text(std::string_view);
    void list(std::size_t items);    // Followed by that many values.
    void record(std::size_t fields); // Followed by that many pairs of name (text) and value.
    void value(const Value&);
    void failure(const Failure&);
    std::size_t size() const noexcept { return bytes_.size() - frame_header_bytes; }
    std::string take(); // The complete frame, ready to send.

private:
    void tag(Tag);
    void length(std::size_t);
    std::string bytes_;
};

class Reader {
public:
    explicit Reader(std::string_view payload, std::size_t max_values = max_frame_to_child)
        : bytes_(payload), values_(max_values) {}
    Tag peek() const;
    void nil();
    bool boolean();
    std::int64_t integer();
    double number();
    std::string_view text();
    std::size_t list();
    std::size_t record();
    Value value(std::size_t depth = 0);
    Failure failure();
    void end() const; // Throws when bytes remain.

private:
    void take(Tag);
    std::size_t length();
    std::string_view raw(std::size_t);
    std::string_view bytes_;
    std::size_t values_;
};

struct FrameHeader {
    FrameKind kind{};
    std::size_t bytes{};
};
FrameHeader read_header(std::string_view header, std::size_t max_bytes);

struct Limits {
    std::int64_t script_ms{10'000}; // Without the time spent waiting for KJ.
    std::int64_t total_ms{30'000};  // Without the time spent listening.
    std::int64_t listen_ms{300'000}; // For all calls that listen, together.
    std::int64_t memory_bytes{std::int64_t{256} * 1024 * 1024};
    std::int64_t printed_bytes{64 * 1024};
};

struct Start {
    std::string source;
    Value args;
    Record constants; // Further fields of `kj`, such as the ticks of a quarter note.
    std::int64_t seed{};
    bool check_only{};                  // Compile without running.
    Limits limits;
    std::vector<std::string> functions; // Dotted names under `kj`, or require. A call names one by its index.
    std::size_t listening{};            // So many functions at the end render or measure audio, on a budget of their own.
};
void write_start(Writer&, const Start&);

} // namespace kj::script
