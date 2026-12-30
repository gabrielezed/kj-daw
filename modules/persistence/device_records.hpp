#pragma once

// Records of one device state, shared by project documents and preset files.

#include <kj/project.hpp>
#include <kj/records.hpp>

#include <algorithm>

namespace kj {

inline Record next(std::istream& stream) {
    std::string line;
    if (!read_record(stream, line)) throw Error(ErrorCode::format, "Truncated file");
    return Record(std::move(line));
}

inline constexpr std::size_t blob_chunk = 480;
inline constexpr std::string_view hex = "0123456789abcdef";

inline DeviceState read_device(Record& track, std::istream& stream, std::size_t& total,
                               std::size_t limit = max_project_device_bytes) {
    DeviceState state{track.name(), track.integer<unsigned>()};
    const auto parameters = track.integer<std::size_t>(), bytes = track.integer<std::size_t>();
    if (parameters > device_max_parameters || bytes > device_max_opaque)
        throw Error(ErrorCode::limit, "Device state exceeds its limit");
    total += state.type.size() + bytes + parameters * device_parameter_weight;
    if (total > limit) throw Error(ErrorCode::limit, "Project device state exceeds its limit");
    for (std::size_t i = 0; i < parameters; ++i) {
        auto record = next(stream);
        if (record.word() != "parameter") throw Error(ErrorCode::format, "Expected device parameter");
        auto id = record.word();
        total += id.size();
        if (total > limit) throw Error(ErrorCode::limit, "Project device state exceeds its limit");
        state.parameters.push_back({std::move(id), decode_parameter(record.word())});
        record.end();
    }
    std::vector<std::uint8_t> opaque;
    opaque.reserve(bytes);
    for (std::size_t offset = 0; offset < bytes; offset += blob_chunk) {
        auto record = next(stream);
        if (record.word() != "device-blob") throw Error(ErrorCode::format, "Expected device state bytes");
        const auto token = record.word();
        if (token.size() != 2 * std::min(blob_chunk, bytes - offset))
            throw Error(ErrorCode::format, "Invalid device state byte count");
        for (std::size_t i = 0; i < token.size(); i += 2) {
            const auto upper = hex.find(token[i]), lower = hex.find(token[i + 1]);
            if (upper == hex.npos || lower == hex.npos) throw Error(ErrorCode::format, "Invalid device state hex");
            opaque.push_back(static_cast<std::uint8_t>(upper * 16 + lower));
        }
        record.end();
    }
    state.opaque = std::move(opaque);
    validate_device_state(state);
    return state;
}

// `emit` receives a function that writes one line.
template<class Emit> void write_device_body(const DeviceState& device, Emit&& emit) {
    for (const auto& parameter : device.parameters)
        emit([&](auto& line) { line << "parameter " << parameter.id << ' ' << encode_parameter(parameter.value) << '\n'; });
    for (std::size_t offset = 0; offset < device.opaque.size(); offset += blob_chunk)
        emit([&](auto& line) {
            line << "device-blob ";
            for (const auto byte : device.opaque.view().subspan(offset, std::min(blob_chunk, device.opaque.size() - offset)))
                line << hex[byte >> 4] << hex[byte & 15];
            line << '\n';
        });
}

} // namespace kj
