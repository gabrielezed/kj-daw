#include "RequestNotifications.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <deque>
#include <mutex>
#include <thread>

// The Do Not Disturb switch of Windows 11 is published only through this interface.
#if defined(_MSC_VER) && defined(NTDDI_WIN10_NI) && __has_include(<winrt/Windows.UI.Notifications.h>)
#pragma warning(push, 0)
#include <winrt/Windows.UI.Notifications.h>
#pragma warning(pop)
#pragma comment(lib, "windowsapp")
#define KJ_READS_DO_NOT_DISTURB
#endif

namespace kj::ui {
namespace {

class WindowsNotifier final : public SystemNotifier {
public:
    ~WindowsNotifier() override {
        if (worker.joinable()) {
            worker.request_stop();
            SetEvent(wake);
            worker.join();
        }
        if (wake) CloseHandle(wake);
    }

    void show(Id id, std::wstring body) override {
        if (!wake) {
            answer({id, Delivery::State::refused, 0, {}});
            return;
        }
        if (!worker.joinable()) {
            try { worker = std::jthread([this](std::stop_token stop) { run(stop); }); }
            catch (const std::system_error& error) {
                answer({id, Delivery::State::refused, static_cast<std::uint32_t>(error.code().value()), {}});
                return;
            }
        }
        post(id, std::move(body));
    }

    void withdraw(Id id) override {
        if (worker.joinable()) post(id, {});
    }

    std::optional<Id> clicked() override {
        const std::lock_guard lock(mutex);
        if (clicks.empty()) return {};
        const auto id = clicks.front();
        clicks.pop_front();
        return id;
    }

    std::optional<Delivery> delivered() override {
        const std::lock_guard lock(mutex);
        if (deliveries.empty()) return {};
        auto answer = std::move(deliveries.front());
        deliveries.pop_front();
        return answer;
    }

private:
    struct Command { Id id; std::wstring body; };
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::mutex mutex;
    std::deque<Command> commands;
    std::deque<Id> clicks;
    std::deque<Delivery> deliveries;
    std::jthread worker;
    static constexpr UINT callback = WM_APP + 1;

    void post(Id id, std::wstring body) {
        {
            const std::lock_guard lock(mutex);
            commands.push_back({id, std::move(body)});
        }
        SetEvent(wake);
    }

    void answer(Delivery delivery) {
        const std::lock_guard lock(mutex);
        deliveries.push_back(std::move(delivery));
    }

    static LRESULT CALLBACK receive(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<WindowsNotifier*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self && message == callback && (l == NIN_BALLOONUSERCLICK || l == WM_LBUTTONUP)) {
            const std::lock_guard lock(self->mutex);
            self->clicks.push_back(self->showing); // 0 when its request has ended.
            return 0;
        }
        return DefWindowProcW(hwnd, message, w, l);
    }

    // Why Windows would keep an alert out of sight, or nothing when it reports no reason.
    static std::string held_back() {
#ifdef KJ_READS_DO_NOT_DISTURB
        try {
            using namespace winrt::Windows::UI::Notifications;
            if (ToastNotificationManager::GetDefault().NotificationMode() != ToastNotificationMode::Unrestricted)
                return "Do Not Disturb is on";
        } catch (const winrt::hresult_error&) {} // Older systems do not publish it.
#endif
        QUERY_USER_NOTIFICATION_STATE state{};
        if (FAILED(SHQueryUserNotificationState(&state))) return {};
        switch (state) {
        case QUNS_NOT_PRESENT: return "the screen is locked";
        case QUNS_BUSY: return "a full-screen application is in front";
        case QUNS_RUNNING_D3D_FULL_SCREEN: return "a full-screen game is in front";
        case QUNS_PRESENTATION_MODE: return "presentation mode is on";
        case QUNS_QUIET_TIME: return "quiet time is on";
        default: return {};
        }
    }

    // One icon carries every alert of the session. Adding and deleting an icon per alert let Windows drop alerts.
    struct Icon {
        HWND hwnd;
        HICON picture{};
        bool owned{}, added{};

        explicit Icon(HWND window) : hwnd(window) {
            wchar_t program[MAX_PATH]{};
            const auto length = GetModuleFileNameW(nullptr, program, MAX_PATH);
            if (length && length < MAX_PATH) ExtractIconExW(program, 0, nullptr, &picture, 1);
            owned = picture != nullptr;
            if (!owned) picture = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
        }
        ~Icon() {
            auto data = blank();
            if (added) Shell_NotifyIconW(NIM_DELETE, &data);
            if (owned) DestroyIcon(picture);
        }
        Icon(const Icon&) = delete;
        Icon& operator=(const Icon&) = delete;

        NOTIFYICONDATAW blank() const {
            NOTIFYICONDATAW data{};
            data.cbSize = sizeof(data);
            data.hWnd = hwnd;
            data.uID = 1;
            return data;
        }
        // Empty text dismisses a queued or visible alert.
        bool say(const std::wstring& body, DWORD& error) {
            auto data = blank();
            data.uFlags = NIF_INFO;
            wcsncpy_s(data.szInfo, body.c_str(), _TRUNCATE);
            if (!body.empty()) {
                data.uFlags |= NIF_MESSAGE | NIF_ICON | NIF_TIP;
                data.uCallbackMessage = callback;
                data.hIcon = picture;
                wcscpy_s(data.szTip, L"KJ");
                wcscpy_s(data.szInfoTitle, L"KJ");
                data.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
            }
            if (added && Shell_NotifyIconW(NIM_MODIFY, &data)) return true;
            if (body.empty()) return false;
            // The first alert, or Explorer restarted and forgot the icon.
            Shell_NotifyIconW(NIM_DELETE, &data);
            SetLastError(0);
            added = Shell_NotifyIconW(NIM_ADD, &data) != FALSE;
            if (!added) error = GetLastError();
            return added;
        }
    };

    // Only the worker touches Explorer. Never hold the queue lock across a shell call.
    void run(std::stop_token stop) {
#ifdef KJ_READS_DO_NOT_DISTURB
        bool apartment = true;
        try { winrt::init_apartment(); }
        catch (const winrt::hresult_error&) { apartment = false; }
#endif
        WNDCLASSW cls{};
        cls.lpfnWndProc = receive;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"KJRequestNotifications";
        HWND hwnd{};
        DWORD broken{};
        if (RegisterClassW(&cls) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS)
            hwnd = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
        if (!hwnd) broken = GetLastError();
        else SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        {
            Icon icon(hwnd);
            while (!stop.stop_requested()) {
                if (MsgWaitForMultipleObjects(1, &wake, FALSE, INFINITE, QS_ALLINPUT) == WAIT_FAILED) break;
                MSG message{};
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
                std::deque<Command> batch;
                {
                    const std::lock_guard lock(mutex);
                    commands.swap(batch);
                }
                for (const auto& command : batch) {
                    if (stop.stop_requested()) break;
                    auto error = broken;
                    if (command.body.empty()) {
                        if (showing != command.id) continue; // A later alert has replaced it.
                        if (hwnd) icon.say({}, error);
                        showing = 0;
                        continue;
                    }
                    auto reason = held_back();
                    if (!hwnd || !icon.say(command.body, error)) {
                        answer({command.id, Delivery::State::refused, error, {}});
                        continue;
                    }
                    showing = command.id;
                    answer({command.id, reason.empty() ? Delivery::State::accepted : Delivery::State::held, 0, std::move(reason)});
                }
            }
        }
        if (hwnd) DestroyWindow(hwnd);
#ifdef KJ_READS_DO_NOT_DISTURB
        winrt::clear_factory_cache();
        if (apartment) winrt::uninit_apartment();
#endif
    }

    Id showing{}; // Worker only: the alert that the icon carries.
};

} // namespace

std::unique_ptr<SystemNotifier> make_system_notifier() {
    return std::make_unique<WindowsNotifier>();
}
} // namespace kj::ui
