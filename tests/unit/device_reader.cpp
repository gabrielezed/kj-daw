// ADR-078 (#111): the desktop asks devices about their values without waiting for them.
#include <core/DeviceReader.hpp>

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <mutex>

namespace {
using namespace kj;
using namespace std::chrono_literals;

struct Counters {
    std::atomic<int> created{}, reads{}, matches{}, alive{};
    std::atomic<bool> hold{}, broken{};
};
struct Inspector final : DeviceInspector {
    Counters& count;
    double level;
    Inspector(Counters& counters, const DeviceState& state) : count(counters), level(static_cast<double>(state.opaque.view()[0])) {
        ++count.created;
        ++count.alive;
    }
    ~Inspector() override { --count.alive; }
    std::vector<ParameterDisplay> read() override {
        while (count.hold) std::this_thread::sleep_for(1ms);
        ++count.reads;
        if (count.broken) throw Error(ErrorCode::io, "The plug-in stopped");
        return {{level, std::to_string(static_cast<int>(level)), "0", "dB"}};
    }
    ParameterMatch match(std::size_t, std::string_view text) override {
        ++count.matches;
        if (text == "bad") throw Error(ErrorCode::invalid, "No such text");
        return {level, std::string(text)};
    }
};
struct Fixture {
    Counters count;
    InstrumentProvider provider{};
    kj::ui::DeviceReader reader; // Joins its worker before the counters go away.
    Fixture() { provider.create_inspector = [this](const DeviceState& state) { return std::make_unique<Inspector>(count, state); }; }
    static DeviceState state(std::uint8_t level) { return {"test.hosted", 1, {}, {level}, {}}; }
    template<class Ask> static auto wait(Ask ask) {
        for (int i = 0; i < 5000; ++i) {
            if (const auto* answer = ask()) return *answer;
            std::this_thread::sleep_for(1ms);
        }
        throw std::runtime_error("The reader did not answer");
    }
    auto values(std::uint8_t level) { return wait([&] { return reader.values(provider, state(level)); }); }
    auto match(std::uint8_t level, std::string_view text) { return wait([&] { return reader.match(provider, state(level), 0, text); }); }
};

TEST_CASE("Device values arrive later, once per state", "[unit]") {
    Fixture f;
    f.count.hold = true;
    CHECK(f.reader.values(f.provider, Fixture::state(1)) == nullptr);
    CHECK(f.reader.values(f.provider, Fixture::state(1)) == nullptr);
    CHECK(f.reader.match(f.provider, Fixture::state(1), 0, "a") == nullptr);
    f.count.hold = false;
    CHECK(f.values(1)[0].text == "1");
    CHECK(f.match(1, "a").text == "a");
    CHECK(f.match(1, "b").text == "b");
    CHECK(f.values(1)[0].text == "1");
    CHECK(f.count.created == 1);
    CHECK(f.count.reads == 1);
    CHECK(f.count.matches == 2);
    CHECK(f.values(2)[0].text == "2");
    CHECK(f.count.created == 2);
    CHECK(f.count.alive == 1);
}

TEST_CASE("A refused text keeps the device, a failed device starts again", "[unit]") {
    Fixture f;
    CHECK_THROWS_AS(f.match(1, "bad"), Error);
    CHECK(f.match(1, "good").text == "good");
    CHECK(f.count.created == 1);
    f.count.broken = true;
    CHECK_THROWS_AS(f.values(1), Error);
    f.count.broken = false;
    CHECK(f.values(1)[0].text == "1");
    CHECK(f.count.created == 2);
}

TEST_CASE("Many states and texts stay bounded", "[unit]") {
    Fixture f;
    f.count.hold = true;
    for (std::uint8_t i = 0; i < kj::ui::DeviceReader::remembered_states; ++i) CHECK(f.reader.values(f.provider, Fixture::state(i)) == nullptr);
    CHECK_THROWS_AS(f.reader.values(f.provider, Fixture::state(100)), Error);
    f.count.hold = false;
    for (std::uint8_t i = 0; i < 20; ++i) {
        CHECK(f.values(i)[0].text == std::to_string(i));
        CHECK(f.match(i, "t").text == "t");
    }
    for (int i = 0; i < 600; ++i) CHECK(f.match(3, std::to_string(i)).text == std::to_string(i));
    CHECK(f.count.alive == 1);
}
} // namespace
