#pragma once

#include <cstdint>
#include <optional>
#include <span>

namespace kj {

// The part of a decoded MP3 that holds the music, in frames of the file's own rate. Encoders and decoders add silence
// around it, and only the encoder knows how much.
struct Mp3Extent {
    std::uint64_t start{};   // Encoder delay plus the delay of every Layer III decoder.
    std::uint64_t frames{};  // Length of the source.
    std::uint64_t decoded{}; // Everything that the file decodes to.
    bool operator==(const Mp3Extent&) const = default;
};

// Reads the Xing or Info header with the LAME extension. Empty when the file does not state its delay.
std::optional<Mp3Extent> mp3_extent(std::span<const std::uint8_t> file);

} // namespace kj
