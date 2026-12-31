#include <kj/foundation.hpp>

#include <array>
#include <cstdio>

namespace kj {

std::string_view code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::invalid: return "invalid";
        case ErrorCode::missing: return "missing";
        case ErrorCode::conflict: return "conflict";
        case ErrorCode::limit: return "limit";
        case ErrorCode::format: return "format";
        case ErrorCode::version: return "version";
        case ErrorCode::io: return "io";
        case ErrorCode::history: return "history";
    }
    return "internal";
}

SampleFrame frame_at(Tick tick, unsigned milli_bpm, unsigned sample_rate) {
    if (tick.value < 0 || tick.value > max_tick || milli_bpm < min_tempo ||
        milli_bpm > max_tempo || sample_rate < 8'000 || sample_rate > 192'000) {
        throw Error(ErrorCode::invalid, "Invalid tick, tempo or sample rate");
    }
    const auto numerator = static_cast<std::uint64_t>(tick.value) * 60'000 * sample_rate;
    const auto denominator = static_cast<std::uint64_t>(ticks_per_quarter) * milli_bpm;
    return {numerator / denominator};
}

namespace {
// Reads the character at the offset and moves past it. Empty when the text is not valid UTF-8 there.
std::optional<unsigned> next_character(std::string_view text, std::size_t& offset) noexcept {
    const auto first = static_cast<unsigned char>(text[offset++]);
    if (first < 0x80) return first;
    const unsigned width = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
    if (first < 0xc2 || first > 0xf4 || width - 1 > text.size() - offset) return {};
    unsigned point = first & (0x7fu >> width);
    for (unsigned index = 1; index < width; ++index) {
        const auto next = static_cast<unsigned char>(text[offset++]);
        if ((next & 0xc0) != 0x80) return {};
        point = (point << 6) | (next & 0x3f);
    }
    if (point < (width == 2 ? 0x80u : width == 3 ? 0x800u : 0x10000u) || point > 0x10ffff ||
        (point >= 0xd800 && point <= 0xdfff)) return {};
    return point;
}
} // namespace

bool valid_utf8(std::string_view text) noexcept {
    for (std::size_t offset = 0; offset < text.size();)
        if (!next_character(text, offset)) return false;
    return true;
}

bool valid_name(std::string_view text) noexcept {
    if (text.empty() || text.size() > 160) return false;
    bool visible = false;
    for (std::size_t offset = 0; offset < text.size();) {
        const auto point = next_character(text, offset);
        if (!point || *point < 0x20 || (*point >= 0x7f && *point <= 0x9f)) return false;
        visible |= *point != ' ';
    }
    return visible;
}

std::string json_quote(std::string_view text) {
    std::string out = "\"";
    for (const auto c : text) {
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if (static_cast<unsigned char>(c) < 0x20) {
            std::array<char, 8> code{};
            std::snprintf(code.data(), code.size(), "\\u%04x", static_cast<unsigned>(c));
            out += code.data();
        } else out += c;
    }
    return out + '"';
}

std::string escape_lines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const auto c : text) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out += c;
    }
    return out;
}

std::string unescape_lines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '\\') {
            out += text[i];
            continue;
        }
        const char next = ++i < text.size() ? text[i] : ' ';
        if (next != '\\' && next != 'n' && next != 'r' && next != 't') throw Error(ErrorCode::format, "Expected \\\\, \\n, \\r or \\t after a backslash");
        out += next == 'n' ? '\n' : next == 'r' ? '\r' : next == 't' ? '\t' : '\\';
    }
    return out;
}

std::vector<std::string_view> text_pieces(std::string_view text, std::size_t bytes) {
    std::vector<std::string_view> pieces;
    while (!text.empty()) {
        auto size = std::min(text.size(), bytes);
        if (size < text.size())
            while (size > 1 && (static_cast<unsigned char>(text[size]) & 0xc0) == 0x80) --size;
        pieces.push_back(text.substr(0, size));
        text.remove_prefix(size);
    }
    return pieces;
}

} // namespace kj
