#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kj {

enum class ErrorCode { invalid, missing, conflict, limit, format, version, io, history };
std::string_view code_name(ErrorCode code) noexcept;

// Where a batch failed, so a client can correct one command instead of resending blindly.
struct CommandFault {
    std::size_t index{};
    std::string operation; // Empty until the API layer names the command.
    std::string field, received, expected; // Set when one field could not be read.
};

class Error : public std::runtime_error {
public:
    Error(ErrorCode code, const std::string& message) : std::runtime_error(message), code(code) {}
    Error(ErrorCode code, const std::string& message, CommandFault where)
        : std::runtime_error(message), code(code), fault(std::move(where)) {}
    const ErrorCode code;
    std::optional<CommandFault> fault;
};

template<class Tag>
struct Id {
    std::uint64_t value{};
    auto operator<=>(const Id&) const = default;
};

using TrackId = Id<struct TrackTag>;
using ClipId = Id<struct ClipTag>;
using NoteId = Id<struct NoteTag>;
using SourceId = Id<struct SourceTag>;
using AudioAssetId = Id<struct AudioAssetTag>;
using GroupId = Id<struct GroupTag>;
using SlotId = Id<struct SlotTag>;
using SendId = Id<struct SendTag>;
using PatternId = Id<struct PatternTag>;
using PatternLaneId = Id<struct PatternLaneTag>;
using PatternPlacementId = Id<struct PatternPlacementTag>;
using MarkerId = Id<struct MarkerTag>;
using RelationId = Id<struct RelationTag>;
using ScriptId = Id<struct ScriptTag>;
using AudioRegionId = Id<struct AudioRegionTag>;
using VariantId = Id<struct VariantTag>;
using PartId = Id<struct PartTag>;

struct Tick {
    std::int64_t value{};
    auto operator<=>(const Tick&) const = default;
};

struct SampleFrame {
    std::uint64_t value{};
    auto operator<=>(const SampleFrame&) const = default;
};

inline constexpr std::int64_t ticks_per_quarter = 960;
inline constexpr std::int64_t max_tick = 1'000'000'000;
inline constexpr std::uint64_t max_entity_id = 9'007'199'254'740'991;
inline constexpr unsigned min_tempo = 10'000;
inline constexpr unsigned max_tempo = 999'000;

SampleFrame frame_at(Tick tick, unsigned milli_bpm, unsigned sample_rate);
bool valid_utf8(std::string_view text) noexcept;
// Text of several lines as one line: \\ for a backslash and \n, \r and \t for those characters. unescape_lines throws for
// any other escape.
std::string escape_lines(std::string_view text);
std::string unescape_lines(std::string_view text);
// Pieces of at most `bytes` bytes, cut between characters. Empty text has none.
std::vector<std::string_view> text_pieces(std::string_view text, std::size_t bytes);
bool valid_name(std::string_view text) noexcept;
// A JSON string literal, escaping quotes, backslashes and every control character.
std::string json_quote(std::string_view text);

} // namespace kj
