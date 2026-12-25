#include <kj/mp3_gapless.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>

namespace kj {
namespace {

using Bytes = std::span<const std::uint8_t>;
constexpr std::uint64_t decoder_delay = 529; // 528 samples of the polyphase and MDCT overlap, and one more.

bool text_at(Bytes bytes, std::string_view text) {
    return bytes.size() >= text.size() && std::ranges::equal(bytes.first(text.size()), text);
}

std::uint32_t big(Bytes bytes) {
    std::uint32_t result{};
    for (const auto byte : bytes) result = (result << 8) | byte;
    return result;
}

Bytes without_id3(Bytes file) {
    if (file.size() < 10 || !text_at(file, "ID3")) return file;
    std::size_t length{};
    for (const auto byte : file.subspan(6, 4)) {
        if (byte & 0x80u) return file;
        length = (length << 7) | byte;
    }
    return file.subspan(std::min(file.size(), length + 10));
}

} // namespace

std::optional<Mp3Extent> mp3_extent(Bytes file) {
    const auto frame = without_id3(file);
    if (frame.size() < 4 || frame[0] != 0xff || (frame[1] & 0xe0u) != 0xe0u) return {};
    const auto version = (frame[1] >> 3) & 3u; // 3 is MPEG-1, 2 is MPEG-2, 0 is MPEG-2.5.
    if (version == 1 || ((frame[1] >> 1) & 3u) != 1u) return {}; // Layer III only.
    const bool full = version == 3, mono = (frame[3] >> 6) == 3;
    const std::size_t side_info = full ? (mono ? 17 : 32) : (mono ? 9 : 17);

    // The header, its flags, and then only the fields that the flags name.
    constexpr std::size_t before_extension = 4 + 4 + 4 + 4 + 100 + 4;
    if (frame.size() < 4 + side_info + before_extension + 24) return {};
    auto tag = frame.subspan(4 + side_info);
    if (!text_at(tag, "Xing") && !text_at(tag, "Info")) return {};
    const auto flags = big(tag.subspan(4, 4));
    if (!(flags & 1u)) return {};
    const std::uint64_t frames = big(tag.subspan(8, 4));
    tag = tag.subspan(12 + (flags & 2u ? 4 : 0) + (flags & 4u ? 100 : 0) + (flags & 8u ? 4 : 0));

    // Other encoders leave this space empty or use it differently.
    constexpr std::array<std::string_view, 4> writers{"LAME", "L3.9", "Lavf", "Lavc"};
    if (std::ranges::none_of(writers, [&](auto name) { return text_at(tag, name); })) return {};
    const auto packed = big(tag.subspan(21, 3));
    const std::uint64_t delay = packed >> 12, padding = packed & 0xfffu;
    const auto decoded = frames * (full ? 1152u : 576u);
    if (delay + padding == 0 || delay + padding >= decoded) return {};
    return Mp3Extent{delay + decoder_delay, decoded - delay - padding, decoded};
}

} // namespace kj
