#include "../../providers/common/editor_protocol.hpp"
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>

namespace {
using namespace kj;
using namespace kj::hosting;

presentation::Reply reply_for(presentation::Command command) {
    presentation::Reply reply{};
    reply.request = command.request;
    reply.version = presentation::protocol;
    reply.bytes = sizeof(presentation::Capture);
    return reply;
}

presentation::Command service_command() {
    presentation::Link link;
    return link.begin(presentation::Action::service);
}
} // namespace

TEST_CASE("Editor replies carry typed plain parameter values", "[unit][isolation][clap]") {
    const auto command = service_command();
    auto reply = reply_for(command);
    reply.proposal = command.request;
    reply.preset_bytes = 120;
    reply.pending = 1;
    reply.parameter_bytes = 2;
    reply.parameter[0] = 'p';
    reply.parameter[1] = '1';
    reply.value_kind = static_cast<U32>(ParameterKind::continuous);
    reply.value = 20'000.0;
    reply.revert_present = 1;
    reply.revert_kind = static_cast<U32>(ParameterKind::continuous);
    reply.revert = -60.0;
    REQUIRE_NOTHROW(presentation::validate(reply, command, true));

    reply.value_kind = static_cast<U32>(ParameterKind::boolean);
    reply.value = 1;
    reply.revert_present = 0;
    reply.revert_kind = 0;
    reply.revert = 0;
    REQUIRE_NOTHROW(presentation::validate(reply, command, true));
    REQUIRE(std::get<bool>(presentation::decode_editor_value(1.0, reply.value_kind)));

    reply.value_kind = static_cast<U32>(ParameterKind::integer);
    reply.value = -42;
    REQUIRE_NOTHROW(presentation::validate(reply, command, true));
    REQUIRE(std::get<std::int32_t>(presentation::decode_editor_value(-42.0, reply.value_kind)) == -42);

    reply.value = 1.5;
    REQUIRE_THROWS(presentation::validate(reply, command, true));
    reply.value_kind = static_cast<U32>(ParameterKind::continuous);
    reply.value = std::numeric_limits<double>::infinity();
    REQUIRE_THROWS(presentation::validate(reply, command, true));

    reply.value = 1000;
    reply.revert_present = 1;
    reply.revert_kind = static_cast<U32>(ParameterKind::continuous);
    reply.revert = 999;
    reply.parameter_bytes = 0;
    REQUIRE_THROWS(presentation::validate(reply, command, true));
    reply.parameter_bytes = 2;
    reply.revert_kind = 9;
    REQUIRE_THROWS(presentation::validate(reply, command, true));
    reply.revert_kind = static_cast<U32>(ParameterKind::continuous);
    reply.value_kind = 9;
    REQUIRE_THROWS(presentation::validate(reply, command, true));
    REQUIRE_THROWS(presentation::decode_editor_value(2.0, static_cast<U32>(ParameterKind::boolean)));
}
