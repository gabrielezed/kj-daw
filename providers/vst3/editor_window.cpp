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
// indirectly via an owner. Only raise over KJ when KJ itself is foreground, with
// its main window or with a dialog (#238).
void follow(HWND main, HWND editor) {
    if (!main) return;
    if (IsIconic(main) || !IsWindowVisible(main)) {
        if (IsWindowVisible(editor)) ShowWindow(editor, SW_HIDE);
        return;
    }
    if (!IsWindowVisible(editor)) ShowWindow(editor, SW_SHOWNOACTIVATE);
    DWORD desktop{};
    GetWindowThreadProcessId(main, &desktop);
    if (has_foreground(desktop) && !is_above(editor, main)) {
        // Stay below a KJ dialog that is above the main window.
        const auto above = GetWindow(main, GW_HWNDPREV);
        const auto anchor = above && (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) ? HWND_TOP : above;
        SetWindowPos(editor, anchor, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
}

// Watches whether the musician uses the plug-in. The title bar does not count: moving or closing the window is no edit.
class Input {
    inline static thread_local Input* active{};
    HWND editor;
    std::function<void()> touch;
    HHOOK hook{};
    static bool is_input(const MSG& message) {
        switch (message.message) {
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL: case WM_POINTERDOWN: case WM_POINTERWHEEL: case WM_TOUCH:
        case WM_KEYDOWN: return true;
        case WM_SYSKEYDOWN: return message.wParam != VK_MENU && message.wParam != VK_F4 && message.wParam != VK_TAB;
        default: return false;
        }
    }
    // Sees the menus and dialogs of the plug-in too, which run message loops of their own.
    static LRESULT CALLBACK inspect(int code, WPARAM removed, LPARAM data) noexcept {
        if (active && code == HC_ACTION && removed == PM_REMOVE && is_input(*reinterpret_cast<const MSG*>(data)))
            active->touch();
        return CallNextHookEx(nullptr, code, removed, data);
    }
public:
    Input(HWND window, std::function<void()> action) : editor(window), touch(std::move(action)),
        hook(SetWindowsHookExW(WH_GETMESSAGE, inspect, nullptr, GetCurrentThreadId())) {
        active = this;
        if (!hook) touch(); // Nobody can tell, so every change counts.
    }
    Input(const Input&) = delete;
    ~Input() {
        active = nullptr;
        if (hook) UnhookWindowsHookEx(hook);
    }
    // What the hook cannot see: a file dragged in from another application, and views that live in another thread or
    // process, such as a web view. For those every change counts.
    void look() {
        if (!IsWindowVisible(editor)) return;
        bool foreign{};
        EnumChildWindows(editor, [](HWND child, LPARAM result) -> BOOL {
            if (GetWindowThreadProcessId(child, nullptr) == GetCurrentThreadId()) return TRUE;
            *reinterpret_cast<bool*>(result) = true;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&foreign));
        const auto held = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
        POINT at{};
        RECT area{};
        const bool pressed = (held(VK_LBUTTON) || held(VK_RBUTTON)) && GetCursorPos(&at) &&
            GetAncestor(WindowFromPoint(at), GA_ROOT) == editor && ScreenToClient(editor, &at) &&
            GetClientRect(editor, &area) && PtInRect(&area, at);
        if (foreign || pressed) touch();
    }
};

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
        KillTimer(hwnd, token);
        check(!failed, "Editor dispatch failed");
    }
    ~Pump() { active = nullptr; }
};
} // namespace

int run_window(Host& host, const juce::String& name, const DeviceState& state, const Start& start, Shared& startup,
               HANDLE mapping, HANDLE request, HANDLE reply) {
    Mapping view(mapping);
    auto& box = *view.data;
    const auto main = reinterpret_cast<HWND>(box.main_window);
    DWORD pid{};
    check(!main || (GetWindowThreadProcessId(main, &pid) && pid == start.parent), "Invalid desktop window");
    Window window(name);
    auto snapshot = std::make_unique<Capture>();
    Bridge bridge;
    bridge.capture = snapshot.get();
    auto content = host.make_editor(state, {}, start.instrument ? std::function<void()>([] {}) : nullptr,
        [&](auto) { snapshot->reply.failed = 1; }, &bridge);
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
    std::optional<Input> input(std::in_place, hwnd, bridge.touch);
    Pump pump;
    pump.request = request;
    pump.dispatch = [&] {
        const auto command = box.command;
        const auto action = action_of(command, bridge.epoch, ++serial);
        auto& result = snapshot->reply;
        result = {};
        input->look();
        bridge.begin(command);
        result.request = command.request;
        result.version = protocol;
        result.bytes = sizeof(Capture);
        if (action == Action::front) {
            shown = true;
            window.setVisible(true);
            window.toFront(true);
        } else if (action == Action::restore) {
            const auto update = std::make_unique<Restore>(box.restore);
            require_frame(update->bytes >= 120 && update->bytes <= update->preset.size() &&
                          update->count <= update->overrides.size());
            DeviceState next{state.type, state.schema};
            next.opaque = std::vector<std::uint8_t>(update->preset.begin(), update->preset.begin() + update->bytes);
            for (U32 i = 0; i < update->count; ++i) {
                const auto& item = update->overrides[i];
                next.parameters.push_back({std::string(read_text(item.id)), decode(item.value)});
            }
            validate_device_state(next);
            bridge.epoch = command.request.epoch;
            content.second.restore(next);
        } else {
            try {
                if (action == Action::differs) result.changed = content.second.differs();
                if (action == Action::checkpoint) content.second.checkpoint();
                if (action == Action::service) {
                    bridge.tick();
                    if (!start.instrument) box.monitor.drain(content.second);
                }
            } catch (const std::exception&) {
                if (result.proposal.serial) throw;
                result.failed = 1;
            }
        }
        if (shown) follow(main, hwnd);
        result.pending = bridge.pending();
        result.closing = std::exchange(window.closing, false);
        if (result.preset_bytes) std::copy_n(snapshot->preset.begin(), result.preset_bytes, box.capture.preset.begin());
        box.capture.reply = result;
        check(SetEvent(reply) != 0, "Editor response failed");
        return action == Action::close;
    };
    pump.run(hwnd);
    input.reset();
    window.clearContentComponent();
    return 0;
}
} // namespace kj::vst3::isolation::presentation
