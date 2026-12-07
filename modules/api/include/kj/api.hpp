#pragma once

#include <kj/session.hpp>

#include <iosfwd>

namespace kj {

inline constexpr unsigned api_version = 1;

std::vector<Command> read_batch(std::istream& stream);
enum class Discovery { legacy, timing, production, devices };
void write_discovery(std::ostream&, const DeviceCatalog& = empty_device_catalog, Discovery = Discovery::timing);
void write_instrument_types(std::ostream&, const DeviceCatalog&, bool legacy = false);
void write_instrument_state(std::ostream&, const DeviceCatalog&, const DeviceState&, bool legacy = false);

} // namespace kj
