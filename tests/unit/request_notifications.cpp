#include "core/RequestNotifications.hpp"
#include <catch2/catch_test_macros.hpp>
#include <utility>
#include <vector>

namespace {
using namespace kj::ui;

struct FakeNotifier final : SystemNotifier {
    std::vector<std::pair<Id, std::wstring>> shown;
    std::vector<Id> withdrawn;
    std::optional<Id> click;
    void show(Id id, std::wstring body) override { shown.emplace_back(id, std::move(body)); }
    void withdraw(Id id) override { withdrawn.push_back(id); }
    std::optional<Id> clicked() override { return std::exchange(click, std::nullopt); }
};

TEST_CASE("Only new background requests notify, independently and once", "[unit][notifications]") {
    FakeNotifier fake;
    RequestNotifications requests(fake);
    REQUIRE(requests.is_enabled());
    requests.connection("front", false);
    requests.audio_import("visible", false);
    requests.connection("front", true);
    requests.audio_import("visible", true);
    CHECK(fake.shown.empty());
    for (int i = 0; i < 3; ++i) {
        requests.connection("ticket", true, L"Codex", L"Untitled");
        requests.audio_import("files", true, L"Agent", 12);
    }
    REQUIRE(fake.shown.size() == 2);
    CHECK(fake.shown[0].second == L"Codex asks to connect to Untitled");
    CHECK(fake.shown[1].second == L"Agent asks to import 12 audio files");
    const auto connection = fake.shown[0].first;
    const auto audio = fake.shown[1].first;
    fake.click = connection;
    CHECK(requests.clicked() == RequestNotifications::Review::connection);
    requests.connection({}, false);
    requests.connection({}, false);
    REQUIRE(fake.withdrawn == std::vector<SystemNotifier::Id>{connection});
    fake.click = audio;
    CHECK(requests.clicked() == RequestNotifications::Review::audio_import);
    requests.audio_import("next", true, L"Agent", 1);
    CHECK(fake.shown.back().second == L"Agent asks to import 1 audio file");
    fake.click = audio;
    CHECK(requests.clicked() == RequestNotifications::Review::stale);
    CHECK_FALSE(requests.clicked());
    requests.audio_import({}, true);
    CHECK(fake.withdrawn == std::vector<SystemNotifier::Id>{connection, audio, fake.shown.back().first});
}

TEST_CASE("Disabling withdraws alerts and does not replay pending requests", "[unit][notifications]") {
    FakeNotifier fake;
    RequestNotifications requests(fake);
    requests.connection("a", true);
    requests.audio_import("b", true);
    requests.enable(false);
    REQUIRE(fake.withdrawn.size() == 2);
    requests.connection("c", true);
    requests.audio_import("d", true);
    requests.enable(true);
    requests.connection("c", true);
    requests.audio_import("d", true);
    CHECK(fake.shown.size() == 2);
}

TEST_CASE("Notification text is bounded plain text without paths", "[unit][notifications]") {
    FakeNotifier fake;
    RequestNotifications requests(fake);
    requests.connection("a", true, L"<Co\n\tdex>\u202e&", L"C:\\Private\\song");
    requests.audio_import("b", true, std::wstring(200, L'x'), 1);
    requests.connection("c", true, L"\n\r", L"Album");
    REQUIRE(fake.shown.size() == 3);
    CHECK(fake.shown[0].second == L"Codex& asks to connect to this project");
    CHECK(fake.shown[1].second == std::wstring(48, L'x') + L" asks to import 1 audio file");
    CHECK(fake.shown[2].second == L"A client asks to connect to Album");
}
} // namespace
