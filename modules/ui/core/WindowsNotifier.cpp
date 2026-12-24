#include "RequestNotifications.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <deque>
#include <mutex>
#include <set>
#include <thread>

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
        if (!wake) return;
        if (!worker.joinable()) {
            try { worker = std::jthread([this](std::stop_token stop) { run(stop); }); }
            catch (const std::system_error&) { return; }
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

private:
    struct Command { Id id; std::wstring body; };
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::mutex mutex;
    std::deque<Command> commands;
    std::deque<Id> clicks;
    std::jthread worker;
    static constexpr UINT callback = WM_APP + 1;

    void post(Id id, std::wstring body) {
        {
            const std::lock_guard lock(mutex);
            commands.push_back({id, std::move(body)});
        }
        SetEvent(wake);
    }

    static LRESULT CALLBACK receive(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<WindowsNotifier*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        // Default notification icon version uses the full wParam as the icon ID.
        if (self && message == callback && l == NIN_BALLOONUSERCLICK) {
            const std::lock_guard lock(self->mutex);
            self->clicks.push_back(static_cast<Id>(w));
            return 0;
        }
        return DefWindowProcW(hwnd, message, w, l);
    }

    static void remove(HWND hwnd, Id id) {
        NOTIFYICONDATAW data{};
        data.cbSize = sizeof(data);
        data.hWnd = hwnd;
        data.uID = id;
        data.uFlags = NIF_INFO; // Empty text dismisses a queued or visible balloon.
        Shell_NotifyIconW(NIM_MODIFY, &data);
        Shell_NotifyIconW(NIM_DELETE, &data);
    }

    // Only the worker touches Explorer. Never hold the queue lock across a shell call.
    void run(std::stop_token stop) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = receive;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"KJRequestNotifications";
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
        const auto hwnd = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0,
                                          HWND_MESSAGE, nullptr, cls.hInstance, nullptr);
        if (!hwnd) return;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        std::set<Id> active;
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
                if (command.body.empty()) {
                    if (active.erase(command.id)) remove(hwnd, command.id);
                    continue;
                }
                NOTIFYICONDATAW data{};
                data.cbSize = sizeof(data);
                data.hWnd = hwnd;
                data.uID = command.id;
                data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_INFO;
                data.uCallbackMessage = callback;
                data.hIcon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
                wcscpy_s(data.szTip, L"KJ");
                wcscpy_s(data.szInfoTitle, L"KJ");
                wcsncpy_s(data.szInfo, command.body.c_str(), _TRUNCATE);
                data.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
                if (Shell_NotifyIconW(NIM_ADD, &data)) active.insert(command.id);
            }
        }
        for (auto id : active) remove(hwnd, id);
        DestroyWindow(hwnd);
    }
};

} // namespace

std::unique_ptr<SystemNotifier> make_system_notifier() {
    return std::make_unique<WindowsNotifier>();
}
} // namespace kj::ui
