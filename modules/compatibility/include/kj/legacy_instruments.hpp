#pragma once
#include <kj/devices.hpp>
#include <kj/records.hpp>

namespace kj::legacy {
// Frozen format 1–4 and production discovery v1 mappings.
std::string_view instrument_id(unsigned ordinal);
std::string_view parameter_id(unsigned ordinal);
std::optional<unsigned> instrument_ordinal(std::string_view id) noexcept;
DeviceState read_instrument(Record&);
}
