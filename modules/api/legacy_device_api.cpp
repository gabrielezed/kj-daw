#include "legacy_device_api.hpp"
#include <kj/legacy_instruments.hpp>
#include <iomanip>

namespace kj::legacy {
namespace {
Command assign(Record& record) {
    return AssignInstrument{{record.integer<std::uint64_t>()}, std::string(instrument_id(record.integer<unsigned>()))};
}

Command parameter(Record& record) {
    return SetDeviceParameter{{record.integer<std::uint64_t>()}, std::string(parameter_id(record.integer<unsigned>())),
        record.integer<std::int32_t>(), std::string(instrument_id(1))};
}
}

std::span<const Operation> device_operations() {
    static constexpr Operation operations[]{
        {"tracks.set-instrument", "track:trackId instrument:u32", assign},
        {"instruments.set-parameter", "track:trackId parameter:u32 value:i32", parameter}};
    return operations;
}

void write_device_fields(std::ostream& out, std::string_view operation) {
    out << "[{\"name\":\"track\",\"type\":\"trackId\",\"required\":true,\"minimum\":1,\"maximum\":"
        << max_entity_id << "},";
    if (operation == device_operations().front().name)
        out << "{\"name\":\"instrument\",\"type\":\"u32\",\"required\":true,\"minimum\":0,\"maximum\":1}";
    else
        out << "{\"name\":\"parameter\",\"type\":\"u32\",\"required\":true,\"minimum\":0,\"maximum\":5},"
               "{\"name\":\"value\",\"type\":\"i32\",\"required\":true,\"minimum\":0,\"maximum\":2000}";
    out << ']';
}

void write_instruments(std::ostream& out, const DeviceCatalog& devices) {
    out << '[';
    bool first = true;
    for (unsigned ordinal = 0; ordinal < 2; ++ordinal) {
        const auto id = instrument_id(ordinal);
        const auto* provider = devices.find(id);
        if (!provider) continue;
        if (!first) out << ',';
        first = false;
        out << "{\"id\":" << ordinal << ",\"name\":" << std::quoted(id.substr(3)) << ",\"parameters\":[";
        for (unsigned index = 0; ordinal == 1 && index < 6; ++index) {
            const auto stable = parameter_id(index);
            const auto& parameter = devices.parameter(devices.defaults(id), stable);
            if (index) out << ',';
            out << "{\"id\":" << index << ",\"name\":" << std::quoted(stable)
                << ",\"type\":\"integer\",\"unit\":" << std::quoted(parameter.unit)
                << ",\"minimum\":" << parameter.minimum << ",\"maximum\":" << parameter.maximum
                << ",\"default\":" << std::get<std::int32_t>(parameter.initial);
            if (!parameter.choices.empty()) {
                out << ",\"choices\":[";
                bool first_choice = true;
                for (const auto& choice : parameter.choices) {
                    if (!first_choice) out << ',';
                    first_choice = false;
                    auto label = std::string(choice.label);
                    for (auto& ch : label) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                    out << std::quoted(label);
                }
                out << ']';
            }
            out << '}';
        }
        out << "]}";
    }
    out << ']';
}

std::optional<unsigned> legacy_type(const DeviceCatalog& catalog, const DeviceState& state) noexcept {
    return instrument_ordinal(state.type.empty() ? catalog.default_type() : std::string_view(state.type));
}
}
