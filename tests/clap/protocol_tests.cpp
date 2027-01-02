#include "../../providers/common/block_link.hpp"
#include <catch2/catch_test_macros.hpp>
#include <array>
#include <memory>
#include <vector>

namespace {
using namespace kj;
using namespace kj::hosting;

std::unique_ptr<Start> setup() {
    auto s = std::make_unique<Start>();
    s->head = header<Start>(Kind::start, 1);
    s->parent = 1;
    s->child = 2;
    s->rate = 48000;
    s->block = 256;
    s->class_id.fill('a');
    s->preset.fill('b');
    s->preset_bytes = device_max_opaque;
    return s;
}

TEST_CASE("Process requests validate and carry timed parameter points", "[unit][isolation][clap]") {
    Request r{};
    r.head = header<Request>(Kind::process, 2);
    r.tempo = 120000;
    r.numerator = r.denominator = 4;
    r.frames = 256;
    r.parameter_count = 2;
    r.parameters[0] = {0, 3, 0.75};
    r.parameters[1] = {32, 1, 0.2};
    REQUIRE(valid(r, 2, 256, true));
    SECTION("count") { r.parameter_count = parameter_point_limit + 1; }
    SECTION("offset") { r.parameters[1].offset = 256; }
    SECTION("index") { r.parameters[1].index = device_max_descriptors; }
    SECTION("value") { r.parameters[1].value = std::numeric_limits<double>::quiet_NaN(); }
    SECTION("order") { r.parameters[0].offset = 32; r.parameters[1].offset = 0; }
    CHECK_FALSE(valid(r, 2, 256, true));
}

struct FakePort {
    Request sent{};
    Result reply{};
    bool send(const Request& r) noexcept {
        sent = r;
        return true;
    }
    Signal read(Result& out, Wait) noexcept {
        reply.head = header<Result>(Kind::result, sent.head.sequence);
        reply.frames = sent.frames;
        reply.timing_changed = 0;
        reply.completed = 1;
        reply.pcm = sent.pcm;
        out = reply;
        return Signal::ready;
    }
};

TEST_CASE("The block link forwards timed parameter points and rejects overflow", "[unit][isolation][clap]") {
    auto start = setup();
    const Ready ready{header<Ready>(Kind::ready, 1), 2, 2, 0, 0, 0};
    BlockLink link;
    REQUIRE(link.activate(*start, ready));
    const std::array<ProcessorParameter, 2> points{{{0, 3, 0.75}, {32, 1, 0.2}}};
    ProcessorContext context{0, {}, 120000, 4, 4, false};
    context.parameters = points;
    std::array<float, 64> left{}, right{};
    left.fill(1.f);
    FakePort port;
    REQUIRE(link.process(port, context, {}, left, right));
    REQUIRE(port.sent.parameter_count == 2);
    CHECK(port.sent.parameters[0].offset == 0);
    CHECK(port.sent.parameters[0].index == 3);
    CHECK(port.sent.parameters[0].value == 0.75);
    CHECK(port.sent.parameters[1].offset == 32);
    CHECK(port.sent.parameters[1].index == 1);
    CHECK(port.sent.parameters[1].value == 0.2);
    CHECK(port.sent.pcm.left[0] == 1.f);

    BlockLink overflowing;
    REQUIRE(overflowing.activate(*start, ready));
    const std::vector<ProcessorParameter> tooMany(parameter_point_limit + 1, {0, 0, 0.5});
    context.parameters = tooMany;
    left.fill(1.f);
    CHECK_FALSE(overflowing.process(port, context, {}, left, right));
    CHECK(overflowing.status().reason == Reason::protocol);
    CHECK(left == std::array<float, 64>{});
}
} // namespace
