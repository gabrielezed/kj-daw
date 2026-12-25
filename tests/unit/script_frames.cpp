#include <kj/foundation.hpp>
#include <kj/script_frames.hpp>
#include <kj/script_run.hpp>

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <random>

using namespace kj;
using namespace kj::script;

namespace {
std::string payload(Writer writer) { return writer.take().substr(frame_header_bytes); }

Value sample() {
    return {Record{{"empty", {List{}}},
                   {"flags", {List{{true}, {false}, {}}}},
                   {"nested", {Record{{"città", {std::string("a\0b", 3)}}}}},
                   {"number", {0.1}},
                   {"ticks", {std::numeric_limits<std::int64_t>::min()}}}};
}
} // namespace

TEST_CASE("Script values survive a frame unchanged", "[unit]") {
    Writer writer(FrameKind::reply);
    writer.value(sample());
    const auto frame = writer.take();
    const auto header = read_header(std::string_view(frame).substr(0, frame_header_bytes), 1000);
    CHECK(header.kind == FrameKind::reply);
    REQUIRE(header.bytes == frame.size() - frame_header_bytes);
    Reader reader(std::string_view(frame).substr(frame_header_bytes));
    CHECK(reader.value() == sample());
    CHECK_NOTHROW(reader.end());
}

TEST_CASE("Script frames reject false headers, counts, nesting and names", "[unit]") {
    const auto header = [](std::uint32_t bytes, char kind) {
        std::string text;
        for (int index = 0; index < 4; ++index) text += static_cast<char>(bytes >> (8 * index));
        return text + kind;
    };
    CHECK_THROWS_AS(read_header(header(101, 3), 100), ProtocolError);
    CHECK_THROWS_AS(read_header(header(1, 0), 100), ProtocolError);
    CHECK_THROWS_AS(read_header(header(1, 8), 100), ProtocolError);
    CHECK_THROWS_AS(read_header("abc", 100), ProtocolError);

    Writer list(FrameKind::call);
    list.list(1'000'000);
    CHECK_THROWS_AS(Reader(payload(std::move(list))).value(), ProtocolError);

    Writer record(FrameKind::call);
    record.record(2);
    for (int index = 0; index < 2; ++index) record.text("same"), record.nil();
    CHECK_THROWS_AS(Reader(payload(std::move(record))).value(), ProtocolError);

    Writer nested(FrameKind::call);
    for (std::size_t depth = 0; depth <= max_value_depth; ++depth) nested.list(1);
    nested.nil();
    CHECK_THROWS_AS(Reader(payload(std::move(nested))).value(), ProtocolError);

    Writer many(FrameKind::call);
    many.list(10);
    for (int index = 0; index < 10; ++index) many.nil();
    CHECK_THROWS_AS(Reader(payload(std::move(many)), 10).value(), ProtocolError);
}

TEST_CASE("Damaged script frames never do more than throw", "[unit]") {
    Writer writer(FrameKind::call);
    writer.value({List{sample(), sample()}});
    const auto valid = payload(std::move(writer));
    std::mt19937 random(1);
    for (int round = 0; round < 20'000; ++round) {
        auto bytes = valid;
        for (auto edits = random() % 4 + 1; edits; --edits) bytes[random() % bytes.size()] = static_cast<char>(random());
        if (random() % 4 == 0) bytes.resize(random() % bytes.size());
        try {
            Reader reader(bytes, 1000);
            const auto value = reader.value();
            reader.end();
        } catch (const ProtocolError&) {}
    }
    SUCCEED();
}

TEST_CASE("Script results become JSON", "[unit]") {
    CHECK(json_text(sample()) ==
          R"({"empty":[],"flags":[true,false,null],"nested":{"città":"a\u0000b"},"number":0.1,"ticks":-9223372036854775808})");
    CHECK_THROWS_AS(json_text({std::numeric_limits<double>::infinity()}), Error);
    CHECK_THROWS_AS(json_text({std::string("\xff")}), Error);
}
