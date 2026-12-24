#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace kj::ui {

struct SystemNotifier {
    using Id = std::uint32_t;
    // What the system said about one alert.
    struct Delivery {
        enum class State { accepted, held, refused };
        Id id{};
        State state{State::accepted};
        std::uint32_t error{};  // System error code of a refusal, 0 when it gave none.
        std::string reason{};   // Why the system holds alerts back.
    };
    virtual ~SystemNotifier() = default;
    virtual void show(Id, std::wstring body) = 0;
    virtual void withdraw(Id) = 0;
    virtual std::optional<Id> clicked() = 0;
    virtual std::optional<Delivery> delivered() = 0; // One per show, in order.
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
    enum class Review { stale, connection, audio_import, file };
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

    // A Save As, an export or a preset file. The proposed file name and folder stay in KJ.
    void file(std::string_view id, bool background, std::wstring_view client = {},
              std::wstring_view request = L" asks to save a new file of ",
              std::wstring_view project = {}) {
        if (update(files, id, background))
            notifier.show(files.id, notification_name(client, L"A client") +
                std::wstring(request) +
                notification_name(project, L"this project"));
    }

    void enable(bool value) {
        enabled = value;
        if (!enabled)
            for (auto* slot : {&access, &audio, &files}) withdraw(*slot);
    }

    bool is_enabled() const { return enabled; }

    // Poll after synchronising both slots with the session.
    std::optional<Review> clicked() {
        const auto id = notifier.clicked();
        if (!id) return {};
        if (*id && *id == access.id) return Review::connection;
        if (*id && *id == audio.id) return Review::audio_import;
        if (*id && *id == files.id) return Review::file;
        return Review::stale;
    }

    // Collects what the system answered. Returns the text for the musician when it refused an alert.
    std::optional<std::string> refresh() {
        std::optional<std::string> refusal;
        while (auto answer = notifier.delivered()) {
            using State = SystemNotifier::Delivery::State;
            accepted += answer->state != State::refused;
            if (answer->id == serial) last = answer;
            if (answer->state == State::refused) refusal = refused(*answer);
        }
        return refusal;
    }

    // The last alert and what the system did with it, so that a missing one can be explained.
    std::string summary() const {
        if (!serial) return "No alert sent yet";
        const auto total = " (" + std::to_string(accepted) + " of " + std::to_string(serial) + " accepted)";
        if (!last || last->id != serial) return "Last alert is waiting for Windows" + total;
        switch (last->state) {
        case SystemNotifier::Delivery::State::refused: return refused(*last) + total;
        case SystemNotifier::Delivery::State::held: return "Windows holds alerts back: " + last->reason + total;
        case SystemNotifier::Delivery::State::accepted: break;
        }
        return "Last alert accepted by Windows" + total;
    }

private:
    struct Slot {
        std::string request;
        SystemNotifier::Id id{};
        bool settled{}; // Alerted already, or arrived while alerts were off.
    };
    static std::string refused(const SystemNotifier::Delivery& answer) {
        return "Windows refused the last alert" + (answer.error ? ", error " + std::to_string(answer.error) : std::string{});
    }
    void withdraw(Slot& slot) {
        if (slot.id) notifier.withdraw(slot.id);
        slot.id = 0;
    }
    bool update(Slot& slot, std::string_view request, bool background) {
        if (slot.request != request) {
            withdraw(slot);
            slot.request = request;
            slot.settled = false;
        }
        if (request.empty() || slot.settled) return false;
        if (!enabled) slot.settled = true;
        // A request seen in front still alerts when KJ goes to the background before the answer.
        if (!enabled || !background) return false;
        slot.settled = true;
        slot.id = ++serial;
        return true;
    }

    SystemNotifier& notifier;
    Slot access, audio, files;
    SystemNotifier::Id serial{};
    std::uint32_t accepted{};
    std::optional<SystemNotifier::Delivery> last;
    bool enabled{true};
};

} // namespace kj::ui
