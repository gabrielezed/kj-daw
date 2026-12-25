#include <catch2/catch_test_macros.hpp>

#include <kj/api.hpp>
#include <kj/devices.hpp>
#include <kj/session.hpp>

#include <sstream>
#include <string>
#include <string_view>
#include <vector>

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

namespace {

std::vector<kj::Command> records(const std::string& text) {
    std::istringstream batch("KJ-EDIT 1\n" + text);
    return read_batch(batch);
}

// The error of a batch as clients see it. A script's candidate has to report the same one.
Error refused(const Session& session, const std::string& text) {
    const auto commands = records(text);
    const auto base = session.snapshot();
    try {
        (void)session.preview(base.revision, commands);
    } catch (const Error& error) {
        const auto located = locate_error(error, commands);
        kj::Candidate candidate(base, kj::empty_device_catalog);
        try {
            for (const auto& command : commands) (void)candidate.apply(command);
            candidate.check();
            FAIL("The candidate accepted what the session refused");
        } catch (const Error& same) {
            CHECK(std::string(same.what()) == error.what());
        }
        return located;
    }
    throw std::runtime_error("Expected an error");
}

bool says(const Error& error, std::string_view text) { return std::string_view(error.what()).find(text) != std::string_view::npos; }

} // namespace

// #187
TEST_CASE("A meter error names the change that left points off a bar line", "[unit][contract]") {
    Session session(Project{"Meters", 120'000, 1, {}});
    const auto added = session.commit(0, records("meter.add-point 3840 4 4\nmeter.add-point 7680 4 4\nmeter.add-point 23040 4 4\n"));
    const auto a = std::to_string(added.created_timing.at(0)), b = std::to_string(added.created_timing.at(1)),
               c = std::to_string(added.created_timing.at(2));

    // 3/4 from 3840 puts bar lines at 6720 and 9600. The last point falls on one, once the point at 7680 is gone.
    const auto edit = refused(session, "tracks.add \"Lead\"\nmeter.edit-point " + a + " 3 4\ntracks.add \"Bass\"\n");
    CHECK(edit.code == ErrorCode::invalid);
    REQUIRE(edit.fault);
    CHECK(edit.fault->index == 1);
    CHECK(edit.fault->operation == "meter.edit-point");
    CHECK(edit.fault->field == "point");
    CHECK(says(edit, "command 1 (meter.edit-point): "));
    CHECK(says(edit, "point " + b + " at tick 7680 (bar lines at 6720 and 9600)"));
    CHECK(says(edit, "point " + c + " at tick 23040") == ((23040 - 3840) % 2880 != 0));

    // Every point it names can go, and then the change is accepted.
    std::string repair = "meter.edit-point " + a + " 3 4\nmeter.remove-point " + b + "\n";
    if (says(edit, "point " + c + " ")) repair += "meter.remove-point " + c + "\n";
    CHECK_NOTHROW(session.preview(session.snapshot().revision, records(repair)));

    const auto move = refused(session, "meter.move-point " + b + " 7000\n");
    REQUIRE(move.fault);
    CHECK(move.fault->operation == "meter.move-point");
    CHECK(move.fault->field == "start");
    CHECK(says(move, "point " + b + " at tick 7000 (bar lines at 3840 and 7680)"));

    // A command that repairs one point and breaks another is the cause of the second.
    const auto second = refused(session, "meter.move-point " + b + " 7000\nmeter.move-point " + b + " 7680\nmeter.move-point " + c + " 23041\n");
    REQUIRE(second.fault);
    CHECK(second.fault->index == 2);
    CHECK(says(second, "point " + c + " at tick 23041"));
    CHECK(!says(second, "point " + b + " "));
}

TEST_CASE("Removing a group in use names the group and its tracks", "[unit][contract]") {
    Session session(Project{"Groups", 120'000, 1, {}});
    const auto made = session.commit(0, records("groups.add \"Drums\"\ntracks.add \"Kick\"\ntracks.add \"Snare\"\ntracks.add \"Lead\"\n"));
    const auto id = [&](std::size_t i) { return std::to_string(made.created.at(i)); };
    const auto group = id(0), kick = id(1), snare = id(2);
    (void)session.commit(1, records("routing.output " + kick + " " + group + "\nrouting.add-send " + snare + " " + group + " -600 0\n"));

    const auto error = refused(session, "tracks.add \"Pad\"\ngroups.remove " + group + "\n");
    CHECK(error.code == ErrorCode::invalid);
    REQUIRE(error.fault);
    CHECK(error.fault->index == 1);
    CHECK(error.fault->operation == "groups.remove");
    CHECK(error.fault->field == "group");
    CHECK(says(error, "Group " + group + " \"Drums\" is still in use by track " + kick + " \"Kick\" (output), track " + snare + " \"Snare\" (send)"));
    CHECK(!says(error, "Lead"));

    // The tracks can move away later in the same batch.
    const auto send = std::to_string(session.snapshot().project->tracks[1].sends.at(0).id.value);
    CHECK_NOTHROW(session.preview(session.snapshot().revision, records("groups.remove " + group + "\nrouting.output " + kick +
                                                                      " 0\nrouting.remove-send " + send + "\n")));
}

TEST_CASE("A refused note names its field and its place in the list", "[unit][contract]") {
    Session session(Project{"Notes", 120'000, 1, {}});
    const auto source = std::to_string(session.commit(0, records("sources.add \"Riff\" 1920\n")).created_sources.at(0).value);
    const auto error = refused(session, "sources.add-notes " + source + " 0,480,60,100;1800,480,64,90\n");
    REQUIRE(error.fault);
    CHECK(error.fault->operation == "sources.add-notes");
    CHECK(error.fault->field == "notes");
    CHECK(says(error, "Note at index 1: note does not fit"));
}
