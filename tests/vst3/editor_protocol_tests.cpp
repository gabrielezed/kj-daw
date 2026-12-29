#include "../../providers/vst3/editor_protocol.hpp"
#include <catch2/catch_test_macros.hpp>

namespace {
namespace p = kj::vst3::isolation::presentation;
using kj::vst3::isolation::U32;
using kj::vst3::isolation::U64;

kj::DeviceState preset(std::uint8_t value) {
    kj::DeviceState state{"fixture.editor", 1};
    state.opaque = std::vector<std::uint8_t>(120, value);
    return state;
}

struct FakeWindow {
    p::Baseline baseline{preset(0)};
    U64 epoch{1}, serial{}, edits{};
    std::unique_ptr<p::Capture> snapshot = std::make_unique<p::Capture>();
    void run(const p::Command& request) {
        const auto action = p::action_of(request, epoch, ++serial);
        baseline.settle(request.decision);
        auto& r = snapshot->reply;
        r = {};
        r.request = request.request;
        r.version = p::protocol;
        r.bytes = sizeof(p::Capture);
        if (action == p::Action::restore) {
            epoch = request.request.epoch;
            baseline.restore(epoch, edits, preset(9));
        } else if (action == p::Action::service || action == p::Action::checkpoint) {
            r.proposal = r.request;
            r.preset_bytes = 120;
            snapshot->preset.fill(1);
            baseline.propose(r.proposal, edits, preset(1));
        }
    }
};

TEST_CASE("A state change without a cause is the plug-in's own", "[unit][isolation]") {
    p::Edits edits;
    const auto project = preset(0);
    CHECK_FALSE(edits.changed(project, project));
    CHECK_FALSE(edits.changed(preset(1), project)); // It opened and wrote its own data.
    SECTION("using it brings along only what changes afterwards") {
        edits.touch();
        CHECK_FALSE(edits.changed(preset(1), project));
        CHECK(edits.changed(preset(2), project));
        CHECK_FALSE(edits.changed(project, project));
        CHECK(edits.changed(preset(1), project));
    }
    SECTION("an unseen change counts once somebody used the window") {
        edits.restart(false);
        edits.touch();
        CHECK(edits.changed(preset(1), project));
    }
    SECTION("a restored state starts over") {
        edits.touch();
        edits.saved();
        CHECK(edits.changed(preset(2), preset(1)));
        edits.restart(false);
        CHECK_FALSE(edits.changed(preset(2), preset(1)));
    }
}

TEST_CASE("Only the accepted editor snapshot becomes the baseline", "[unit][isolation]") {
    FakeWindow window;
    p::Link link;
    int commits{};
    const auto publish = [&](auto bytes) {
        REQUIRE(bytes.size() == 120);
        ++commits;
    };
    ++window.edits;
    window.run(link.begin(p::Action::service));
    REQUIRE(window.baseline.dirty(window.edits));
    REQUIRE_THROWS(link.begin(p::Action::service));
    SECTION("a second gesture precedes the first answer") {
        ++window.edits;
        REQUIRE(link.receive(*window.snapshot, true, publish));
        REQUIRE(window.baseline.committed() == preset(0));
        window.run(link.begin(p::Action::differs));
        CHECK(window.baseline.committed() == preset(1));
        CHECK(window.baseline.dirty(window.edits));
        CHECK(commits == 1);
    }
    SECTION("undo and redo overtake gesture release") {
        link.invalidate();
        link.invalidate();
        CHECK_FALSE(link.receive(*window.snapshot, false, publish));
        REQUIRE(link.needs_restore());
        auto restore = link.begin(p::Action::restore);
        CHECK(restore.decision.verdict == static_cast<U32>(p::Verdict::refuse));
        window.run(restore);
        CHECK(link.receive(*window.snapshot, false, publish));
        CHECK_FALSE(window.baseline.dirty(window.edits));
        CHECK(window.baseline.committed() == preset(9));
        CHECK(commits == 0);
    }
    SECTION("a late barrier cannot publish") {
        link.timeout();
        CHECK_FALSE(link.receive(*window.snapshot, true, publish));
        CHECK(link.dirty());
        window.run(link.begin(p::Action::differs));
        CHECK(window.baseline.committed() == preset(0));
        CHECK(window.baseline.dirty(window.edits));
        CHECK(commits == 0);
    }
    SECTION("conflict then explicit retry") {
        REQUIRE_THROWS(link.receive(*window.snapshot, true, [](auto) { throw kj::Error(kj::ErrorCode::conflict, "revision"); }));
        REQUIRE(link.dirty());
        window.run(link.begin(p::Action::checkpoint));
        CHECK(window.baseline.committed() == preset(0));
        CHECK(link.receive(*window.snapshot, true, publish));
        window.run(link.begin(p::Action::differs));
        CHECK_FALSE(window.baseline.dirty(window.edits));
        CHECK(window.baseline.committed() == preset(1));
        CHECK(commits == 1);
    }
}

TEST_CASE("A refused silent edit stays pending and stale answers cannot settle it", "[unit][isolation]") {
    FakeWindow window;
    p::Link link;
    window.run(link.begin(p::Action::checkpoint));
    const auto ticket = window.snapshot->reply.proposal;
    p::Decision answer{ticket, static_cast<U32>(p::Verdict::accept), 0};
    ++answer.proposal.serial;
    CHECK_THROWS(window.baseline.settle(answer));
    window.baseline.settle({ticket, static_cast<U32>(p::Verdict::refuse), 0});
    CHECK(window.baseline.dirty(0));
    window.baseline.restore(2, 0, preset(9));
    CHECK_THROWS(window.baseline.settle({ticket, static_cast<U32>(p::Verdict::accept), 0}));
    CHECK(window.baseline.committed() == preset(9));
}

TEST_CASE("Malformed editor exchanges cannot reach a project command", "[unit][contract][isolation]") {
    FakeWindow window;
    p::Link link;
    auto request = link.begin(p::Action::service);
    SECTION("unknown command") { request.action = 100; CHECK_THROWS(window.run(request)); return; }
    SECTION("wrong epoch") { ++request.request.epoch; CHECK_THROWS(window.run(request)); return; }
    SECTION("unknown verdict") { request.decision.verdict = 3; CHECK_THROWS(window.run(request)); return; }
    window.run(request);
    auto& r = window.snapshot->reply;
    bool instrument = true;
    SECTION("protocol") { ++r.version; }
    SECTION("truncated") { --r.bytes; }
    SECTION("stale") { --r.request.serial; }
    SECTION("forged proposal") { ++r.proposal.epoch; }
    SECTION("oversize preset") { r.preset_bytes = kj::device_max_opaque + 1; }
    SECTION("short preset") { --r.preset_bytes; }
    SECTION("bad id") { r.parameter_bytes = 1; }
    SECTION("oversize id") { r.parameter_bytes = 97; }
    SECTION("malformed rollback") { r.revert = -0.5; }
    SECTION("nonfinite") { r.parameter_bytes = 1; r.parameter[0] = 'a'; r.value = std::numeric_limits<double>::infinity(); }
    SECTION("effect preview") { instrument = false; r.parameter_bytes = 1; r.parameter[0] = 'a'; }
    SECTION("failure with capture") { r.failed = 1; }
    SECTION("invalid flags") { r.pending = 2; }
    bool committed{};
    CHECK_THROWS(link.receive(*window.snapshot, instrument, [&](auto) { committed = true; }));
    CHECK_FALSE(committed);
}
} // namespace
