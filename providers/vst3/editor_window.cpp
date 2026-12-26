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
// its main window or with a dialog. KJ grants the permission (#238).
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
    Pump pump;
    pump.request = request;
    pump.dispatch = [&] {
        const auto command = box.command;
        const auto action = action_of(command, bridge.epoch, ++serial);
        auto& result = snapshot->reply;
        result = {};
        bridge.begin(command);
        result.request = command.request;
        result.version = protocol;
        result.bytes = sizeof(Capture);
        if (action == Action::front) {
            shown = true;
            window.setVisible(true);
            window.toFront(true);
            SetPropW(hwnd, L"KJ-first", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1 + (GetForegroundWindow() == hwnd))));
            SetPropW(hwnd, L"KJ-second", reinterpret_cast<HANDLE>(static_cast<INT_PTR>(1 + (SetForegroundWindow(hwnd) != 0) + 2 * (GetForegroundWindow() == hwnd))));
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
    window.clearContentComponent();
    return 0;
}
} // namespace kj::vst3::isolation::presentation
