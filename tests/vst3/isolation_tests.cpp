#include "../../providers/vst3/block_link.hpp"
#include <catch2/catch_test_macros.hpp>
#include <kj/playback.hpp>

namespace {
using namespace kj;
using namespace kj::vst3::isolation;

std::unique_ptr<Start> setup() {
    auto s = std::make_unique<Start>();
    s->head = header<Start>(Kind::start, 1);
    s->parent = 1;
    s->child = 2;
    s->block = 256;
    s->rate = 48000;
    s->class_id.fill('a');
    s->preset.fill('b');
    s->preset_bytes = device_max_opaque;
    return s;
}
constexpr Ready ready{header<Ready>(Kind::ready, 1), 2, 2, 2048, 256, 48000 * 120};

TEST_CASE("Isolation control frames reject incompatible peers and impossible layouts", "[unit][contract][isolation]") {
    auto s = setup();
    REQUIRE(valid(*s));
    REQUIRE(valid(ready, *s));
    auto r = ready;
    SECTION("protocol") { ++s->head.protocol; }
    SECTION("kind") { ++s->head.kind; }
    SECTION("length") { --s->head.bytes; }
    SECTION("reserved") { ++s->head.reserved; }
    SECTION("sequence") { ++s->head.sequence; }
    SECTION("identity") { s->child = s->parent; }
    SECTION("class") { s->class_id.back() = 'x'; }
    SECTION("digest") { s->preset[63] = 0; }
    SECTION("oversize preset") { ++s->preset_bytes; }
    SECTION("short preset") { s->preset_bytes = 119; }
    SECTION("block limit") { ++s->block; }
    SECTION("zero rate") { s->rate = 0; }
    SECTION("admission size") { s->admission = 1; }
    SECTION("admission flag") { s->admission = 2; }
    SECTION("flag") { s->offline = 2; }
    SECTION("channels") { ++r.inputs; }
    SECTION("descriptors") { ++r.parameters; }
    SECTION("instrument priming") { s->instrument = 1; r.inputs = 0; ++r.latency; }
    SECTION("serial compensation") {
        static_assert(insert_delay_limit == playback_max_compensation_frames);
        r.latency = insert_delay_limit;
        REQUIRE(valid(r, *s));
        ++r.latency;
    }
    SECTION("excessive tail") { ++r.tail; }
    SECTION("negative tail") { r.tail = -1; }
    BlockLink link;
    CHECK_FALSE(link.activate(*s, r));
    CHECK(link.status().reason == Reason::protocol);
}

TEST_CASE("A stalled host leaves time for later instruments within the original period", "[unit][isolation]") {
    using namespace std::chrono_literals;
    const auto start = std::chrono::steady_clock::time_point{} + 1s;
    const auto deadline = start + 4ms;
    const auto first = wait_limit(start, deadline);
    CHECK(first == start + 2ms);
    CHECK(wait_limit(first, deadline) == start + 3ms);
    CHECK(wait_limit(deadline + 1ms, deadline) == deadline);
}

TEST_CASE("Instrument admission accepts only a digest and zero inputs", "[unit][isolation]") {
    auto s = setup();
    s->instrument = s->admission = 1;
    s->preset_bytes = 64;
    REQUIRE(valid(*s));
    auto r = ready;
    CHECK_FALSE(valid(r, *s));
    r.inputs = 0;
    CHECK(valid(r, *s));
    SECTION("offline") { s->offline = 1; }
    SECTION("editor") { s->editor = 1; }
    SECTION("state") { s->preset_bytes = 120; }
    CHECK_FALSE(valid(*s));
}

TEST_CASE("An inspection child is offline and never an editor or an admission", "[unit][isolation]") {
    auto s = setup();
    s->inspect = s->offline = 1;
    REQUIRE(valid(*s));
    SECTION("live") { s->offline = 0; }
    SECTION("editor") { s->editor = 1; }
    SECTION("admission") { s->admission = 1; s->preset_bytes = 64; }
    SECTION("flag") { s->inspect = 2; }
    CHECK_FALSE(valid(*s));
}

TEST_CASE("Isolation block validation bounds every event before indexing", "[unit][isolation]") {
    Request r{};
    r.head = header<Request>(Kind::process, 2);
    r.tempo = 120000;
    r.numerator = r.denominator = 4;
    r.frames = 256;
    r.count = event_limit;
    r.events.back() = {1, 255, 127, 127, 1};
    REQUIRE(valid(r, 2, 256, true));
    REQUIRE_FALSE(valid(r, 2, 256, false));
    SECTION("count") { ++r.count; }
    SECTION("frame count") { ++r.frames; }
    SECTION("empty") { r.frames = 0; }
    SECTION("velocity") { ++r.events.back().velocity; }
    SECTION("pitch") { ++r.events.back().pitch; }
    SECTION("offset") { ++r.events.back().offset; }
    SECTION("order") { r.events.front().offset = 1; }
    SECTION("invalid flag") { r.events[0].flags = 3; }
    SECTION("meter") { r.denominator = 3; }
    SECTION("tempo") { r.tempo = 0; }
    SECTION("frame overflow") { r.frame = UINT64_MAX; }
    SECTION("PCM") { r.pcm.right[255] = std::numeric_limits<float>::quiet_NaN(); }
    CHECK_FALSE(valid(r, 2, 256, true));
}

struct Fake {
    Signal signal{Signal::ready};
    unsigned sends{}, reads{}, polls{};
    Wait last{};
    bool broken{}, stale{}, timing{}, oversized{};
    Request sent{};
    bool send(const Request& r) noexcept {
        ++sends;
        sent = r;
        return !broken;
    }
    Signal read(Result& result, Wait wait) noexcept {
        ++reads;
        last = wait;
        if (wait == Wait::poll) ++polls;
        if (signal == Signal::ready || signal == Signal::late) {
            result.head = header<Result>(Kind::result, sent.head.sequence - (stale ? 1u : 0u));
            result.frames = sent.frames + (oversized ? 1u : 0u);
            result.timing_changed = timing;
            result.pcm = sent.pcm;
            result.pcm.left[0] = std::numeric_limits<float>::infinity();
            result.pcm.left[1] = -70;
            result.pcm.right[0] = std::numeric_limits<float>::quiet_NaN();
            result.pcm.right[1] = 100;
        }
        return signal;
    }
};

struct Run {
    BlockLink link;
    Fake child;
    std::array<float, 64> left{}, right{};
    bool block(float value = 1) {
        left.fill(value);
        right.fill(value);
        return link.process(child, {0, {}, 120000, 4, 4, false}, {}, left, right);
    }
    bool silent() const {
        return left == std::array<float, 64>{} && right == left;
    }
};

TEST_CASE("One hardware deadline covers serial inserts and every split", "[unit][isolation]") {
    Run upstream, downstream;
    REQUIRE(upstream.link.activate(*setup(), ready));
    REQUIRE(downstream.link.activate(*setup(), ready));
    upstream.child.signal = Signal::pending;
    ProcessorContext time{0, {}, 120000, 4, 4, false};
    for (unsigned callback = 1; callback <= 3; ++callback) {
        time.deadline += hang_after / 2;
        for (int split = 0; split < 4; ++split) {
            CHECK_FALSE(upstream.link.process(upstream.child, time, {}, upstream.left, upstream.right, split != 0));
            downstream.left.fill(1);
            CHECK_FALSE(downstream.link.process(downstream.child, time, {}, downstream.left, downstream.right, true));
            CHECK(downstream.silent());
        }
        CHECK(upstream.link.status().underruns == 1);
        CHECK(downstream.link.status().underruns == callback);
    }
    CHECK(upstream.child.sends == 1);
    CHECK(upstream.child.reads == 3);
    CHECK(upstream.link.status().phase == Phase::hung);
    CHECK(downstream.child.sends == 0);
    CHECK(downstream.link.status().phase == Phase::running);
    CHECK(downstream.block());
    CHECK(downstream.child.sent.reset == 1);
}

TEST_CASE("An expired slot is drained once and its samples never reach a later block", "[unit][audio][isolation]") {
    Run run;
    REQUIRE(run.link.activate(*setup(), ready));
    run.child.signal = Signal::pending;
    CHECK_FALSE(run.block());
    CHECK(run.silent());
    CHECK_FALSE(run.block());
    CHECK(run.child.sends == 1);
    CHECK(run.child.reads == 2);
    run.child.signal = Signal::ready;
    REQUIRE(run.block(2));
    CHECK(run.child.polls == 2);
    CHECK(run.child.sent.head.sequence == 3);
    CHECK(run.child.sent.reset == 1);
    CHECK(run.left[2] == 2.f);
    CHECK(run.left[0] == 0.f);
    CHECK(run.right[0] == 0.f);
    CHECK(run.left[1] == -64.f);
    CHECK(run.right[1] == 64.f);
    CHECK(run.link.status().underruns == 1);
    REQUIRE(run.block());
    CHECK(run.child.sent.reset == 0);
    run.link.reset();
    REQUIRE(run.block());
    CHECK(run.child.sent.reset == 1);
    run.child.signal = Signal::pending;
    CHECK_FALSE(run.block());
    CHECK(run.link.status().phase == Phase::running);
    CHECK(run.link.status().underruns == 2);
}

TEST_CASE("A brief stall across many callbacks recovers without latching a hang", "[unit][isolation]") {
    using namespace std::chrono_literals;
    Run run;
    REQUIRE(run.link.activate(*setup(), ready));
    ProcessorContext time{0, {}, 120000, 4, 4, false};
    time.deadline += 1s;
    const auto outage = time.deadline;
    const auto block = [&] {
        run.left.fill(1);
        run.right.fill(1);
        return run.link.process(run.child, time, {}, run.left, run.right);
    };
    run.child.signal = Signal::pending;
    for (; time.deadline < outage + hang_after; time.deadline += 1ms) {
        CHECK_FALSE(block());
        CHECK(run.silent());
    }
    CHECK(run.link.status().phase == Phase::running);
    CHECK(run.child.sends == 1);
    SECTION("late reply") {
        run.child.signal = Signal::ready;
        CHECK(block());
        CHECK(run.child.sent.reset == 1);
        CHECK(run.link.status().underruns == 1);
        CHECK(run.link.status().faults == 0);
        // A later outage gets a fresh window.
        run.child.signal = Signal::pending;
        for (int i = 0; i < 4; ++i) {
            time.deadline += 1ms;
            CHECK_FALSE(block());
        }
        CHECK(run.link.status().phase == Phase::running);
    }
    SECTION("hang") {
        CHECK_FALSE(block());
        CHECK(run.link.status().phase == Phase::hung);
        CHECK(run.link.status().faults == 1);
    }
}

TEST_CASE("A signal consumed past the deadline cannot play or require a second drain", "[unit][isolation]") {
    Run run;
    REQUIRE(run.link.activate(*setup(), ready));
    run.child.signal = Signal::late;
    CHECK_FALSE(run.block());
    CHECK(run.silent());
    CHECK(run.link.status().underruns == 1);
    run.child.signal = Signal::ready;
    CHECK(run.block(2));
    CHECK(run.left[2] == 2.f);
    CHECK(run.child.polls == 0);
}

TEST_CASE("Offline timeout is terminal and does not count as a dropped live block", "[unit][isolation]") {
    auto s = setup();
    s->offline = 1;
    Run run;
    REQUIRE(run.link.activate(*s, ready));
    run.child.signal = Signal::pending;
    CHECK_FALSE(run.block());
    CHECK(run.child.last == Wait::offline);
    CHECK(run.link.status().underruns == 0);
    CHECK(run.link.status().phase == Phase::hung);
    CHECK_FALSE(run.link.restart());
}

TEST_CASE("Terminal faults require an explicit fresh child and preserve counters", "[unit][isolation]") {
    Run run;
    CHECK_FALSE(run.block());
    CHECK(run.silent());
    REQUIRE(run.link.activate(*setup(), ready));
    CHECK_FALSE(run.link.restart());
    auto expected = Reason::protocol;
    SECTION("exit") { run.child.signal = Signal::exited; expected = Reason::exited; }
    SECTION("send failure") { run.child.broken = true; expected = Reason::io; }
    SECTION("wait failure") { run.child.signal = Signal::failed; expected = Reason::io; }
    SECTION("wrong sequence") { run.child.stale = true; }
    SECTION("bad length") { run.child.oversized = true; }
    SECTION("hang") {
        run.child.signal = Signal::pending;
        CHECK_FALSE(run.block());
        CHECK_FALSE(run.block());
        CHECK(run.link.status().phase == Phase::running);
        expected = Reason::deadline;
    }
    CHECK_FALSE(run.block());
    CHECK(run.silent());
    CHECK(run.link.status().reason == expected);
    CHECK(run.link.status().phase == (expected == Reason::deadline ? Phase::hung : Phase::faulted));
    const auto reads = run.child.reads;
    for (unsigned i = 0; i < 100; ++i) CHECK_FALSE(run.block());
    CHECK(run.child.reads == reads);
    CHECK(run.child.sends == 1);
    CHECK(run.link.status().faults == 1);
    CHECK_FALSE(run.link.activate(*setup(), ready));
    REQUIRE(run.link.restart());
    CHECK(run.link.status().phase == Phase::restarting);
    CHECK_FALSE(run.link.restart());
    run.child = Fake{};
    REQUIRE(run.link.activate(*setup(), ready));
    REQUIRE(run.block());
    CHECK(run.link.status().faults == 1);
    CHECK(run.link.status().reason == Reason::none);
    run.child.signal = Signal::exited;
    CHECK_FALSE(run.block());
    CHECK(run.link.status().faults == 2);
}

TEST_CASE("Timing changes invalidate the plan separately from faults", "[unit][isolation]") {
    Run run;
    REQUIRE(run.link.activate(*setup(), ready));
    run.child.timing = true;
    CHECK_FALSE(run.block());
    CHECK(run.silent());
    CHECK(run.link.timing_changed());
    CHECK(run.link.status().faults == 0);
}
} // namespace
