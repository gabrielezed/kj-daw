#include "editor_channel.hpp"

namespace kj::vst3::isolation::presentation {
namespace {
class Window final : public juce::DocumentWindow {
public:
    explicit Window(juce::String name)
        : DocumentWindow(name, juce::Colours::lightgrey, closeButton) {
        setUsingNativeTitleBar(true);
        setResizable(true, true);
        setResizeLimits(400, 180, 8192, 8192);
    }
    void closeButtonPressed() override { closing = true; }
    bool closing{};
};

HWND native(Window& window) { return static_cast<HWND>(window.getWindowHandle()); }

// The editor manages its own Z order. Never attach the two input queues, even
// indirectly via an owner. Only raise over KJ when KJ itself is foreground.
void follow(HWND main, HWND editor) {
    if (!main) return;
    if (IsIconic(main) || !IsWindowVisible(main)) {
        if (IsWindowVisible(editor)) ShowWindow(editor, SW_HIDE);
        return;
    }
    if (!IsWindowVisible(editor)) ShowWindow(editor, SW_SHOWNOACTIVATE);
    if (GetForegroundWindow() == main && GetWindow(main, GW_HWNDPREV) != editor) {
        // Another editor or a KJ dialog may already be above the main window.
        for (auto h = GetWindow(main, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV))
            if (h == editor) return;
        SetWindowPos(editor, GetWindow(main, GW_HWNDPREV), 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
}

// The outer pump wakes on the request event. A window timer also dispatches
// in nested native menus and modal loops. Never enter a vendor call recursively.
class Pump {
    inline static thread_local Pump* active{};
    bool servicing{}, failed{}, done{};
    static void CALLBACK timer(HWND, UINT, UINT_PTR, DWORD) noexcept {
        if (active && !active->servicing && !active->done) {
            try { active->poll(); }
            catch (...) { active->failed = active->done = true; }
        }
    }
    void poll() {
        const juce::ScopedValueSetter guard(servicing, true);
        const auto signal = WaitForSingleObject(request, 0);
        if (signal == WAIT_TIMEOUT) return;
        check(signal == WAIT_OBJECT_0, "Editor control event failed");
        done = dispatch();
    }
public:
    HANDLE request{};
    std::function<bool()> dispatch;
    void run(HWND hwnd) {
        active = this;
        const auto token = SetTimer(hwnd, 0x4b4a, 15, timer);
        check(token != 0, "Cannot start editor control timer");
        while (!done) {
            const auto code = MsgWaitForMultipleObjectsEx(1, &request, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            check(code == WAIT_OBJECT_0 || code == WAIT_OBJECT_0 + 1, "Editor control wait failed");
            if (code == WAIT_OBJECT_0) {
                const juce::ScopedValueSetter guard(servicing, true);
                done = dispatch();
            }
            MSG message{};
            for (int i = 0; !done && i < 32 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
                check(message.message != WM_QUIT, "Editor interrupted");
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        check(!failed, "Editor dispatch failed");
    }
    ~Pump() { active = nullptr; }
};
} // namespace

int run_window(Host& host, const DeviceState& state, const Start& start, Shared& startup,
               HANDLE mapping, HANDLE request, HANDLE reply) {
    Mapping view(mapping);
    auto& box = *view.data;
    const auto main = reinterpret_cast<HWND>(box.main_window);
    DWORD pid{};
    check(!main || (GetWindowThreadProcessId(main, &pid) && pid == start.parent), "Invalid desktop window");
    Window window(juce::String(state.type));
    auto content = host.make_editor(state, [](auto, auto) {
        throw Error(ErrorCode::conflict, "Editor checkpoint unavailable");
    }, {}, [](auto) {});
    window.setContentOwned(content.first.release(), true);
    window.centreWithSize(window.getWidth(), window.getHeight());
    const auto hwnd = native(window);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE,
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & ~static_cast<LONG_PTR>(WS_EX_APPWINDOW)) | WS_EX_TOOLWINDOW);
    box.editor_window = reinterpret_cast<U64>(hwnd);
    startup.ready = {header<Ready>(Kind::ready, 1), start.instrument ? 0u : 2u, 2, 0, 0, 0};
    check(SetEvent(reply) != 0, "Editor ready signal failed");

    U64 serial{};
    bool shown{};
    Pump pump;
    pump.request = request;
    pump.dispatch = [&] {
        const auto command = box.command;
        const auto action = action_of(command, 1, ++serial);
        Reply result{};
        result.request = command.request;
        result.version = protocol;
        result.bytes = sizeof(Capture);
        if (action == Action::front) {
            shown = true;
            window.setVisible(true);
            window.toFront(true);
        } else if (action == Action::differs) {
            result.changed = content.second.differs();
        } else if (action != Action::service && action != Action::close) {
            result.failed = 1;
        }
        if (shown) follow(main, hwnd);
        result.pending = content.second.dirty();
        result.closing = window.closing;
        box.capture.reply = result;
        check(SetEvent(reply) != 0, "Editor response failed");
        return action == Action::close;
    };
    pump.run(hwnd);
    window.clearContentComponent();
    return 0;
}
} // namespace kj::vst3::isolation::presentation
