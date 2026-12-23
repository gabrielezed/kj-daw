#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/devices.hpp>

#include <sstream>
#include <string>

namespace {

using kj::Error;
using kj::ErrorCode;
using kj::Project;
using kj::Session;
using kj::decode_parameter;
using kj::locate_error;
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
            REQUIRE(err.fault);
            CHECK(err.fault->index == 1);
            CHECK(err.fault->operation == "devices.set-parameter");
            CHECK(err.fault->field == "value");
            CHECK(err.fault->received == "b:true");
            CHECK(err.fault->expected == "b:0|b:1|i:<integer>|f:<decimal>|<number><unit>");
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
            REQUIRE(err.fault);
            // clips.move is `clip track start`, so two values leave the last one missing.
            CHECK(err.fault->field == "start");
            CHECK(err.fault->received.empty());
            CHECK(err.fault->expected == "tick");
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

TEST_CASE("read_batch faults never blame a field for a trailing value and cut long values", "[unit][contract]") {
    const auto fault = [](const std::string& record) {
        std::istringstream batch("KJ-EDIT 1\n" + record + "\n");
        try {
            (void)read_batch(batch);
        } catch (const Error& err) {
            return err.fault.value();
        }
        throw std::runtime_error("Expected an error");
    };
    CHECK(fault("clips.remove 1 2").field.empty());
    CHECK(fault("clips.teleport 1").field.empty());
    const auto cut = fault("clips.remove " + std::string(200, 'x'));
    CHECK(cut.field == "clip");
    CHECK(cut.received == std::string(77, 'x') + "...");
}

TEST_CASE("A command refused while applying a batch reports its index and operation", "[unit][contract]") {
    Session session(Project{"Faults", 120'000, 1, {}});
    std::istringstream batch("KJ-EDIT 1\ntracks.add \"Keys\"\nclips.move 99 1 960\n");
    const auto commands = read_batch(batch);
    try {
        (void)session.preview(0, commands);
        FAIL("Expected a missing clip");
    } catch (const Error& err) {
        CHECK(err.code == ErrorCode::missing);
        REQUIRE(err.fault);
        CHECK(err.fault->index == 1);
        // The model does not know operation names, and its message stays usable in the desktop.
        CHECK(std::string(err.what()).find("command") == std::string::npos);
        const auto located = locate_error(err, commands);
        CHECK(located.code == ErrorCode::missing);
        CHECK(located.fault->operation == "clips.move");
        CHECK(std::string(located.what()) == "command 1 (clips.move): " + std::string(err.what()));
        CHECK(std::string(locate_error(located, commands).what()) == located.what());
    }
    const Error plain(ErrorCode::conflict, "Working revision changed");
    CHECK(std::string(locate_error(plain, commands).what()) == plain.what());
}
