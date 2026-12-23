#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace kj::ui {

struct SystemNotifier {
    using Id = std::uint32_t;
    virtual ~SystemNotifier() = default;
    virtual void show(Id, std::wstring body) = 0;
    virtual void withdraw(Id) = 0;
    virtual std::optional<Id> clicked() = 0;
};

std::unique_ptr<SystemNotifier> make_system_notifier();

// The shell displays plain text. Omit path-like labels and formatting controls,
// and truncate only at complete Unicode characters (UTF-16 on Windows).
inline std::wstring notification_name(std::wstring_view input, std::wstring fallback) {
    if (input.find_first_of(L"/\\") != input.npos) return fallback;
    std::wstring result;
    for (std::size_t i = 0; i < input.size() && result.size() < 48; ++i) {
        const auto c = static_cast<std::uint32_t>(input[i]);
        if (c < 32 || (c >= 127 && c <= 159) || (c >= 0x200b && c <= 0x200f) ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x206f) ||
            c == 0xfeff || c == 0x061c || c == '<' || c == '>') continue;
        if (c >= 0xd800 && c <= 0xdfff) {
            if (c >= 0xdc00 || i + 1 == input.size() || input[i + 1] < 0xdc00 ||
                input[i + 1] > 0xdfff || result.size() + 2 > 48) continue;
            result += input[i++];
        }
        result += input[i];
    }
    return result.find_first_not_of(L' ') == result.npos ? fallback : result;
}

class RequestNotifications {
public:
    enum class Review { stale, connection, audio_import };
    explicit RequestNotifications(SystemNotifier& output) : notifier(output) {}

    void connection(std::string_view ticket, bool background, std::wstring_view client = {},
                    std::wstring_view project = {}) {
        if (update(access, ticket, background))
            notifier.show(access.id, notification_name(client, L"A client") + L" asks to connect to " +
                                     notification_name(project, L"this project"));
    }

    void audio_import(std::string_view id, bool background, std::wstring_view client = {}, std::size_t count = 0) {
        if (update(audio, id, background))
            notifier.show(audio.id, notification_name(client, L"A client") + L" asks to import " +
                std::to_wstring(count) + (count == 1 ? L" audio file" : L" audio files"));
    }

    void enable(bool value) {
        enabled = value;
        if (!enabled) {
            withdraw(access);
            withdraw(audio);
        }
    }

    bool is_enabled() const { return enabled; }

    // Poll after synchronising both slots with the session.
    std::optional<Review> clicked() {
        const auto id = notifier.clicked();
        if (!id) return {};
        if (*id && *id == access.id) return Review::connection;
        if (*id && *id == audio.id) return Review::audio_import;
        return Review::stale;
    }

private:
    struct Slot {
        std::string request;
        SystemNotifier::Id id{};
    };
    void withdraw(Slot& slot) {
        if (slot.id) notifier.withdraw(slot.id);
        slot.id = 0;
    }
    bool update(Slot& slot, std::string_view request, bool background) {
        if (slot.request == request) return false;
        withdraw(slot);
        slot.request = request;
        if (request.empty() || !background || !enabled) return false;
        slot.id = ++serial;
        return true;
    }

    SystemNotifier& notifier;
    Slot access, audio;
    SystemNotifier::Id serial{};
    bool enabled{true};
};

} // namespace kj::ui
