#include <kj/mp3_gapless.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string_view>
#include <vector>

using namespace kj;

namespace {

struct Header {
    std::uint8_t version{0xfb}; // MPEG-1 Layer III.
    std::uint8_t mode{0x00};    // Stereo.
    std::size_t side_info{32};
    std::uint32_t flags{15}, frames{78}, delay{576}, padding{943};
    std::string_view name{"Info"}, writer{"LAME3.100"};
    std::size_t id3{};
};

std::vector<std::uint8_t> file(const Header& header) {
    std::vector<std::uint8_t> bytes;
    const auto text = [&](std::string_view value) { for (const char ch : value) bytes.push_back(static_cast<std::uint8_t>(ch)); };
    const auto big = [&](std::uint32_t value, int width) {
        while (width--) bytes.push_back(static_cast<std::uint8_t>(value >> (8 * width)));
    };
    if (header.id3) {
        text("ID3");
        big(4u << 16, 3);
        big(static_cast<std::uint32_t>((header.id3 >> 7) << 8 | (header.id3 & 0x7f)), 4);
        bytes.resize(bytes.size() + header.id3);
    }
    big(0xff009000u | static_cast<std::uint32_t>(header.version) << 16 | header.mode, 4);
    bytes.resize(bytes.size() + header.side_info);
    text(header.name);
    big(header.flags, 4);
    if (header.flags & 1) big(header.frames, 4);
    if (header.flags & 2) big(1000, 4);
    if (header.flags & 4) bytes.resize(bytes.size() + 100);
    if (header.flags & 8) big(50, 4);
    text(header.writer);
    bytes.resize(bytes.size() + 21 - header.writer.size());
    big(header.delay << 12 | header.padding, 3);
    bytes.resize(bytes.size() + 400);
    return bytes;
}

} // namespace

TEST_CASE("The LAME header of an MP3 gives the place of the music", "[unit][assets]") {
    const Mp3Extent expected{1105, 88337, 89856};
    CHECK(mp3_extent(file({})) == expected);
    CHECK(mp3_extent(file({.name = "Xing"})) == expected);
    CHECK(mp3_extent(file({.writer = "Lavc61.19"})) == expected);
    CHECK(mp3_extent(file({.id3 = 300})) == expected);
    CHECK(mp3_extent(file({.mode = 0xc0, .side_info = 17})) == expected);
    for (const std::uint32_t flags : {1, 3, 9}) CHECK(mp3_extent(file({.flags = flags})) == expected);
    // MPEG-2 and 2.5 have half the samples in a frame, and a shorter header.
    CHECK(mp3_extent(file({.version = 0xf3, .side_info = 17})) == Mp3Extent{1105, 78 * 576 - 1519, 78 * 576});
    CHECK(mp3_extent(file({.version = 0xe3, .mode = 0xc0, .side_info = 9})) == Mp3Extent{1105, 78 * 576 - 1519, 78 * 576});
}

TEST_CASE("An MP3 that does not state its delay keeps every sample", "[unit][assets]") {
    CHECK_FALSE(mp3_extent({}));
    CHECK_FALSE(mp3_extent(file({.name = "VBRI"})));
    CHECK_FALSE(mp3_extent(file({.writer = "Other"})));
    CHECK_FALSE(mp3_extent(file({.flags = 14})));
    CHECK_FALSE(mp3_extent(file({.delay = 0, .padding = 0})));
    CHECK_FALSE(mp3_extent(file({.frames = 1})));
    CHECK_FALSE(mp3_extent(file({.version = 0xfd}))); // Layer II.
    // Any cut of the header, also inside an ID3 tag, is only a missing header.
    const auto whole = file({.id3 = 300});
    for (std::size_t size = 0; size < 310 + 36 + 120 + 24; ++size)
        CHECK_FALSE(mp3_extent(std::span(whole).first(size)));
}
