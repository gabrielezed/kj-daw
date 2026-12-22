#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/devices.hpp>

#include <sstream>
#include <string>

namespace {

using kj::Error;
using kj::ErrorCode;
using kj::decode_parameter;
using kj::read_batch;

} // namespace

TEST_CASE("decode_parameter names accepted encodings and keeps rejecting b:true", "[unit][contract]") {
    CHECK(std::get<bool>(decode_parameter("b:0")) == false);
    CHECK(std::get<bool>(decode_parameter("b:1")) == true);
    CHECK(std::get<std::int32_t>(decode_parameter("i:-12")) == -12);
    CHECK(std::get<double>(decode_parameter("f:0.5")) == 0.5);

    for (const char* invalid : {"b:true", "b:false", "i:nope", "f:nan", "1"}) {
        CAPTURE(std::string(invalid));
        try {
            (void)decode_parameter(invalid);
            FAIL("Expected format error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::format);
            const std::string message(err.what());
            CHECK(message.find("b:0") != std::string::npos);
            CHECK(message.find("b:1") != std::string::npos);
            CHECK(message.find("i:<integer>") != std::string::npos);
            CHECK(message.find("f:<decimal>") != std::string::npos);
        }
    }
}

TEST_CASE("read_batch prefixes errors with command index and operation name while preserving ErrorCode", "[unit][contract]") {
    SECTION("devices.set-parameter with b:true names index, operation and accepted forms") {
        std::istringstream batch(
            "KJ-EDIT 1\n"
            "tracks.add \"Drums\"\n"
            "devices.set-parameter 1 \"reverse\" \"b:true\"\n");
        try {
            (void)read_batch(batch);
            FAIL("Expected format error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::format);
            const std::string message(err.what());
            CHECK(message.find("command 1") != std::string::npos);
            CHECK(message.find("devices.set-parameter") != std::string::npos);
            CHECK(message.find("b:0") != std::string::npos);
            CHECK(message.find("b:1") != std::string::npos);
            CHECK(message.find("i:<integer>") != std::string::npos);
            CHECK(message.find("f:<decimal>") != std::string::npos);
        }
    }

    SECTION("missing field in clips.move names index and operation") {
        std::istringstream batch(
            "KJ-EDIT 1\n"
            "tracks.add \"Keys\"\n"
            "clips.add 1 \"Clip\" 0 1920\n"
            "clips.move 2 960\n");
        try {
            (void)read_batch(batch);
            FAIL("Expected format error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::format);
            const std::string message(err.what());
            CHECK(message.find("command 2") != std::string::npos);
            CHECK(message.find("clips.move") != std::string::npos);
        }
    }

    SECTION("unknown command names index and operation with format code") {
        std::istringstream batch("KJ-EDIT 1\nclips.teleport 1\n");
        try {
            (void)read_batch(batch);
            FAIL("Expected format error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::format);
            const std::string message(err.what());
            CHECK(message.find("command 0") != std::string::npos);
            CHECK(message.find("clips.teleport") != std::string::npos);
        }
    }

    SECTION("non-format parse error preserves original ErrorCode") {
        std::istringstream batch(
            "KJ-EDIT 1\n"
            "tracks.add \"Lead\"\n"
            "sources.add-notes 1 none\n");
        try {
            (void)read_batch(batch);
            FAIL("Expected invalid error");
        } catch (const Error& err) {
            CHECK(err.code == ErrorCode::invalid);
            const std::string message(err.what());
            CHECK(message.find("command 1") != std::string::npos);
            CHECK(message.find("sources.add-notes") != std::string::npos);
        }
    }
}
