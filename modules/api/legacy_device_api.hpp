#pragma once
#include <kj/api.hpp>
#include <kj/records.hpp>

namespace kj::legacy {
struct Operation {
    std::string_view name, fields;
    Command (*read)(Record&);
};
std::span<const Operation> device_operations();
void write_device_fields(std::ostream&, std::string_view operation);
void write_instruments(std::ostream&, const DeviceCatalog&);
std::optional<unsigned> legacy_type(const DeviceCatalog&, const DeviceState&) noexcept;
}
