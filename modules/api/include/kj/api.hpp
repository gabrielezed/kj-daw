#pragma once

#include <kj/session.hpp>

#include <iosfwd>

namespace kj {

inline constexpr unsigned api_version = 1;

std::vector<Command> read_batch(std::istream& stream);
void write_discovery(std::ostream& stream, bool timing = true, bool production = false);
void write_instrument_types(std::ostream&);

} // namespace kj
