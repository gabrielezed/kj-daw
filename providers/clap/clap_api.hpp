#pragma once

#include <kj/devices.hpp>
#include "../common/host_protocol.hpp"
#include <juce_core/juce_core.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace kj::clap {
namespace {
constexpr std::size_t digest_length = 64;
constexpr std::size_t state_header_bytes = 56;
constexpr std::size_t state_min_bytes = digest_length + state_header_bytes;
constexpr std::size_t state_max_payload = device_max_opaque - state_min_bytes;
}

inline std::string lowercase_hex(std::string text) {
    for (auto& c : text)
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c - 'A' + 'a');
    return text;
}

inline bool valid_clap_plugin_id(std::string_view id) noexcept {
    if (id.empty() || id.size() > 255) return false;
    for (const auto c : id)
        if (c < 0x20 || c >= 0x7f) return false;
    return true;
}

inline std::string clap_device_type(std::string_view plugin_id) {
    if (valid_clap_plugin_id(plugin_id)) {
        const auto direct = "clap." + std::string(plugin_id);
        bool reserved = false;
        if (plugin_id.size() == 66 && plugin_id.starts_with("h.")) {
            reserved = std::ranges::all_of(plugin_id.substr(2), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            });
        }
        if (!reserved && valid_device_id(direct)) return direct;
    }
    juce::MemoryInputStream stream(plugin_id.data(), plugin_id.size(), false);
    return "clap.h." + lowercase_hex(juce::SHA256(stream).toHexString().toStdString());
}

inline juce::File clap_binary_file(const juce::File& module) {
    if (!module.hasFileExtension("clap") || module.isDirectory())
        throw Error(ErrorCode::invalid, "Select a CLAP module");
    return module;
}

inline std::string sanitize_metadata_name(std::string_view text) {
    std::string out;
    out.reserve(std::min<std::size_t>(text.size(), 160));
    for (const auto c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7f) out += ' ';
        else out += c;
        if (out.size() >= 160) break;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    while (!out.empty() && !valid_name(out)) {
        if (static_cast<unsigned char>(out.back()) >= 0x80) {
            out.pop_back();
            while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xc0) == 0x80) out.pop_back();
        } else {
            break;
        }
    }
    return valid_name(out) ? out : std::string{};
}

inline std::string clean_metadata_name(std::string_view raw, std::string_view fallback) {
    auto result = sanitize_metadata_name(raw);
    if (result.empty()) result = sanitize_metadata_name(fallback);
    if (result.empty()) result = "CLAP plug-in";
    return result;
}

struct ScanEntry {
    std::string type, plugin_id, name, publisher, version, fingerprint, path;
    bool instrument{};
};

inline ::kj::hosting::PluginTarget target_of(const ScanEntry& entry) {
    ::kj::hosting::PluginTarget target;
    target.format = ::kj::hosting::PluginFormat::clap;
    target.type = entry.type;
    target.path = entry.path;
    target.binary = entry.path;
    target.fingerprint = entry.fingerprint;
    target.plugin_id = entry.plugin_id;
    target.instrument = entry.instrument;
    target.processor_role = "--clap-processor-child";
    target.editor_role = "--clap-editor-child";
    target.probe_role = "--clap-isolation-probe-child";
    return target;
}

inline void put_u32(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}
inline void put_u64(std::vector<std::uint8_t>& bytes, std::size_t at, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) bytes[at + i] = static_cast<std::uint8_t>(value >> (8 * i));
}
inline std::uint32_t get_u32(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::uint32_t value{};
    for (std::size_t i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(bytes[at + i]) << (8 * i);
    return value;
}
inline std::uint64_t get_u64(std::span<const std::uint8_t> bytes, std::size_t at) {
    std::uint64_t value{};
    for (std::size_t i = 0; i < 8; ++i) value |= static_cast<std::uint64_t>(bytes[at + i]) << (8 * i);
    return value;
}

inline std::vector<std::uint8_t> wrap_clap_state(std::string_view digest, std::span<const std::uint8_t> payload) {
    if (digest.size() != digest_length) throw Error(ErrorCode::invalid, "Invalid plug-in digest");
    if (payload.size() > state_max_payload)
        throw Error(ErrorCode::limit, "The CLAP plug-in state exceeds the bounded preset size");
    std::vector<std::uint8_t> opaque(state_min_bytes + payload.size());
    std::ranges::copy(digest, opaque.begin());
    std::ranges::copy(payload, opaque.begin() + static_cast<std::ptrdiff_t>(state_min_bytes));
    const auto header = opaque.begin() + static_cast<std::ptrdiff_t>(digest_length);
    const char magic[] = "KJCLAP01";
    std::ranges::copy(magic, magic + 8, header);
    put_u32(opaque, digest_length + 8, 1);
    put_u32(opaque, digest_length + 12, 0);
    put_u32(opaque, digest_length + 16, state_header_bytes);
    put_u32(opaque, digest_length + 20, 0);
    put_u64(opaque, digest_length + 24, payload.size());
    return opaque;
}

inline std::span<const std::uint8_t> clap_state_payload(std::span<const std::uint8_t> opaque) {
    if (opaque.size() < state_min_bytes || opaque.size() > device_max_opaque)
        throw Error(ErrorCode::format, "Invalid CLAP preset size");
    const auto header = opaque.subspan(digest_length);
    const char magic[] = "KJCLAP01";
    if (!std::equal(magic, magic + 8, header.begin()) || get_u32(opaque, digest_length + 8) != 1 ||
        get_u32(opaque, digest_length + 12) != 0 || get_u32(opaque, digest_length + 16) != state_header_bytes ||
        get_u32(opaque, digest_length + 20) != 0 ||
        get_u64(opaque, digest_length + 24) != opaque.size() - state_min_bytes)
        throw Error(ErrorCode::format, "Invalid CLAP preset header or length");
    for (std::size_t i = 32; i < state_header_bytes; ++i)
        if (header[i] != 0) throw Error(ErrorCode::format, "Invalid CLAP preset header");
    return opaque.subspan(state_min_bytes);
}

inline std::span<const std::uint8_t> validate_clap_state(std::span<const std::uint8_t> opaque,
                                                         std::string_view binary_digest) {
    if (opaque.size() <= digest_length)
        throw Error(ErrorCode::format, "The preset holds no CLAP state");
    if (!std::equal(binary_digest.begin(), binary_digest.end(), opaque.begin()))
        throw Error(ErrorCode::conflict, "The project requires a different CLAP binary. Admit the exact original version.");
    return clap_state_payload(opaque);
}
} // namespace kj::clap
