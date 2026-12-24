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
    std::vector<Delivery> answers;
    std::optional<Id> clicked() override { return std::exchange(click, std::nullopt); }
    std::optional<Delivery> delivered() override {
        if (answers.empty()) return {};
        auto first = answers.front();
        answers.erase(answers.begin());
        return first;
    }
};

TEST_CASE("Only new background requests notify, independently and once", "[unit][notifications]") {
    FakeNotifier fake;
    RequestNotifications requests(fake);
    REQUIRE(requests.is_enabled());
    requests.connection("front", false);
    requests.audio_import("visible", false);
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

TEST_CASE("A request left unanswered alerts once when KJ goes to the background", "[unit][notifications]") {
    FakeNotifier fake;
    RequestNotifications requests(fake);
    for (const bool background : {false, false, true, true, false, true}) requests.connection("a", background, L"Codex", L"Song");
    REQUIRE(fake.shown.size() == 1);
    CHECK(fake.shown[0].second == L"Codex asks to connect to Song");
}

TEST_CASE("Saves and exports alert without file names and open their own review", "[unit][notifications]") {
    FakeNotifier fake;
    RequestNotifications requests(fake);
    requests.file("save", true, L"Codex", L" asks to save a new file of ", L"Song");
    requests.file("export", true, L"Codex", L" asks to export audio from ", L"Song");
    REQUIRE(fake.shown.size() == 2);
    CHECK(fake.shown[0].second == L"Codex asks to save a new file of Song");
    CHECK(fake.shown[1].second == L"Codex asks to export audio from Song");
    CHECK(fake.withdrawn == std::vector<SystemNotifier::Id>{fake.shown[0].first});
    fake.click = fake.shown[1].first;
    CHECK(requests.clicked() == RequestNotifications::Review::file);
    fake.click = fake.shown[0].first;
    CHECK(requests.clicked() == RequestNotifications::Review::stale);
}

TEST_CASE("The musician can read what the system did with the last alert", "[unit][notifications]") {
    using Delivery = SystemNotifier::Delivery;
    FakeNotifier fake;
    RequestNotifications requests(fake);
    CHECK(requests.summary() == "No alert sent yet");
    for (int i = 1; i <= 10; ++i) {
        requests.connection(std::to_string(i), true);
        requests.connection({}, true);
        fake.answers.push_back({fake.shown.back().first});
        CHECK_FALSE(requests.refresh());
    }
    CHECK(requests.summary() == "Last alert accepted by Windows (10 of 10 accepted)");
    requests.connection("held", true);
    CHECK(requests.summary() == "Last alert is waiting for Windows (10 of 11 accepted)");
    fake.answers.push_back({fake.shown.back().first, Delivery::State::held, 0, "Do Not Disturb is on"});
    CHECK_FALSE(requests.refresh());
    CHECK(requests.summary() == "Windows holds alerts back: Do Not Disturb is on (11 of 11 accepted)");
    requests.connection("refused", true);
    fake.answers.push_back({fake.shown.back().first, Delivery::State::refused, 5, {}});
    CHECK(requests.refresh() == "Windows refused the last alert, error 5");
    CHECK(requests.summary() == "Windows refused the last alert, error 5 (11 of 12 accepted)");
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
